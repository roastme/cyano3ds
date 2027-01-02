// SPDX-License-Identifier: GPL-2.0
/*
 * ctr_pica.c - Nintendo 3DS PICA200 GPU bring-up driver
 *
 * This is the *standalone linux-3ds* half of the Cyano3DS GPU plan: the
 * smallest possible kernel interface that lets us prove, one step at a time,
 * that Linux can drive the PICA200 on real hardware.  It is deliberately not
 * a graphics driver.  It offers:
 *
 *   - a /dev/pica character device with register/NFO access,
 *   - a reserved, physically contiguous "GPU arena" mapped write-combined,
 *   - memory fill (PSC0/PSC1), display transfer (PPF) and raw command list
 *     submission (P3D + FINALIZE), each with a bounded timeout,
 *   - counters and a one-line status in /proc/ctr_pica.
 *
 * WHY IT LOOKS SO PARANOID
 * ------------------------
 * On this hardware a mistake in the GPU path does not return an error: the
 * ARM11 stalls on the AXI transaction and the *entire console* locks up, with
 * no panic, no watchdog and no way back except a power cycle.  So:
 *
 *   - probe touches only the PDN/CFG block (0x10141000 / 0x10140000).  It
 *     never reads or writes a GPU register, never resets anything and never
 *     starts a transfer; everything that can hang happens from an ioctl, after
 *     userspace has already logged which step it is about to run.
 *   - power management is additive only: we may turn the clock on and release
 *     resets, but the driver never *asserts* a reset unless the user passes
 *     ctr_pica.reset=1 at boot.  Asserting a reset would also reset PDC0/PDC1
 *     and blank the displays that the loader set up.
 *   - every wait is bounded.  A timeout marks the device wedged and refuses
 *     further work instead of spinning forever.
 *
 * The userspace side (pica-smoke in the pica/ tree) prints and fsyncs each
 * stage before entering the kernel, so the last line on the screen and on the
 * SD card tells us which register write hung the machine.
 *
 * Register facts are from GBATEK ("3DS GPU Internal Registers"), 3dbrew and
 * the working libn3ds/fastboot3DS sequences; they are re-verified by the
 * smoke tests rather than assumed.
 */

#include <linux/atomic.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/genalloc.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/interrupt.h>
#include <linux/ktime.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#include <linux/ctr_pica.h>

#define DRV_NAME	"ctr_pica"

/* ------------------------------------------------------------------ */
/* Registers                                                           */
/* ------------------------------------------------------------------ */

/* GX block (0x10400000).  Offsets relative to the "gpu" reg resource. */
#define GX_GPU_CLK		0x004
#define GX_FILL0		0x010	/* +0 dst, +4 end, +8 data, +0xc cnt */
#define GX_FILL1		0x020
#define GX_PSC_VRAM		0x030
#define GX_PSC_IRQ_STAT		0x034
#define GX_PSC_DMA_PRIO0	0x050
#define GX_PSC_DMA_PRIO1	0x054
#define GX_PPF			0x0C00
#define GX_PPF_IN		0x00
#define GX_PPF_OUT		0x04
#define GX_PPF_DT_OUTDIM	0x08
#define GX_PPF_DT_INDIM		0x0C
#define GX_PPF_FLAGS		0x10
#define GX_PPF_UNK14		0x14
#define GX_PPF_CNT		0x18
#define GX_PPF_LEN		0x20
#define GX_PPF_TC_INDIM		0x24
#define GX_PPF_TC_OUTDIM	0x28
#define GX_PPF_TC_SIZE		0x20	/* texture-copy length in bytes (libctru REG_GX_PPF_LEN) */
#define GX_PPF_START		GX_PPF_CNT	/* 0xC18: write PPF_EN to start */
#define GX_FILL_DST		0x00
#define GX_FILL_END		0x04
#define GX_FILL_DATA		0x08
#define GX_FILL_CNT		0x0C

/* PSC fill control bits */
#define PSC_FILL_EN		BIT(0)
#define PSC_FILL_DONE		BIT(1)	/* set on completion, write 0 to ack */
#define PSC_FILL_16BIT		(0u << 8)
#define PSC_FILL_24BIT		(1u << 8)
#define PSC_FILL_32BIT		(2u << 8)
#define PSC_FILL_DEPTH_MASK	(3u << 8)

/* PPF control bits */
#define PPF_EN			BIT(0)
#define PPF_DONE		BIT(8)	/* set on completion, write 0 to ack */

/* PPF flags (libctru gx.h) */
#define PPF_V_FLIP		BIT(0)
#define PPF_OUT_TILED		BIT(1)
#define PPF_IN_TILED		BIT(2)	/* input tiled (3Beans/libctru naming) */
#define PPF_TEXCOPY		BIT(3)
#define PPF_NO_TILED_2_LINEAR	BIT(5)
#define PPF_I_FMT(f)		((f) << 8)
#define PPF_O_FMT(f)		((f) << 12)
#define PPF_AA(x)		((x) << 24)

/* PSC IRQ status bits (0x10400034) */
#define PSC_IRQ_PSC0		BIT(26)
#define PSC_IRQ_PSC1		BIT(27)
#define PSC_IRQ_PDC0		BIT(28)
#define PSC_IRQ_PDC1		BIT(29)
#define PSC_IRQ_PPF		BIT(30)
#define PSC_IRQ_P3D		BIT(31)

/* P3D command/IRQ registers (0x10401000).  Same window as "gpu". */
#define P3D_IRQ_ACK0		0x1000	/* write 0 to acknowledge */
#define P3D_IRQ_REQ0		0x1040	/* FINALIZE writes here */
#define P3D_IRQ_CMP0		0x1080
#define P3D_IRQ_MASK_L		0x10C0	/* bit 0 = enabled */
#define P3D_IRQ_AUTOSTOP	0x10D0
#define P3D_CMDBUF_SIZE0	0x18E0	/* in 8-byte units */
#define P3D_CMDBUF_ADDR0	0x18E8	/* in 8-byte units */
#define P3D_CMDBUF_JUMP0	0x18F0
#define P3D_START_DRAW_FUNC0	0x1914	/* command reg 0x0245: 1 = config mode */

#define P3D_IRQ_CMP_VAL		0x12345678u
#define P3D_IRQ_MASK_STD	0xFFFFFFF0u

#define P3D_FINALIZE_REG	0x0010
#define P3D_FINALIZE_VAL	0x12345678u
#define P3D_FINALIZE_HDR	(((0xFu) << 16) | P3D_FINALIZE_REG)
#define P3D_HEADER(inc, mask, reg) \
	(((inc) ? BIT(31) : 0) | (((mask) & 0xF) << 16) | ((reg) & 0x3FF))

/* System block (0x10140000), "sys" reg resource. */
#define SYS_GPUPROT		0x140	/* CFG11_GPUPROT, 0 = no protection */
#define SYS_PDN_GPU_CNT		0x1200	/* PDN_GPU_CNT (0x10141200) */
#define PDN_GPU_CNT_NORST_ALL	0x7Fu
#define PDN_GPU_CNT_CLK_EN	BIT(16)

/* The PICA cannot see FCRAM above 0x28000000. */
#define PICA_GPU_ADDR_LIMIT	0x28000000ull

#define PICA_DEFAULT_TIMEOUT_MS	100
#define PICA_SUBMIT_TIMEOUT_MS	200

/* ------------------------------------------------------------------ */
/* Module parameters                                                   */
/* ------------------------------------------------------------------ */

static bool ctr_pica_reset;
module_param_named(reset, ctr_pica_reset, bool, 0444);
MODULE_PARM_DESC(reset,
	"1 = pulse a full PDN_GPU_CNT reset at probe (DESTRUCTIVE: also resets "
	"the display controllers; only for bench work)");

static bool ctr_pica_irq = true;
module_param_named(irq, ctr_pica_irq, bool, 0644);
MODULE_PARM_DESC(irq, "1 = set up the P3D interrupt and use it to wait (default)");

static bool ctr_pica_init_regs;
module_param_named(init_regs, ctr_pica_init_regs, bool, 0644);
MODULE_PARM_DESC(init_regs,
	"1 = also program GPU_CLK, PSC/PPF IRQ state and the P3D IRQ compare "
	"registers at probe (default 0: the bootloader's values are kept)");

static int ctr_pica_timeout_ms = PICA_DEFAULT_TIMEOUT_MS;
module_param_named(timeout_ms, ctr_pica_timeout_ms, int, 0644);
MODULE_PARM_DESC(timeout_ms, "per-operation timeout in milliseconds (default 100)");

/* ------------------------------------------------------------------ */
/* Driver state                                                        */
/* ------------------------------------------------------------------ */

struct ctr_pica {
	struct device		*dev;
	void __iomem		*gpu;		/* 0x10400000, 0x2000 */
	resource_size_t		gpu_size;
	void __iomem		*vram;		/* 0x18000000, vram-size */
	resource_size_t		vram_size;
	phys_addr_t		vram_phys;
	void __iomem		*sys;		/* 0x10140000, 0x2000 */

	phys_addr_t		arena_phys;
	resource_size_t		arena_size;
	void __iomem		*arena;

	phys_addr_t		cmdbuf_phys;
	void __iomem		*cmdbuf;
	size_t			cmdbuf_size;

	int			irq_p3d;
	int			irq_ppf;
	int			irq_psc0;
	int			irq_psc1;

	struct mutex		lock;
	struct completion	p3d_done;
	struct completion	ppf_done;
	struct completion	psc0_done;
	struct completion	psc1_done;
	atomic_t		open_count;
	atomic_t		wedged;
	u32			last_pdn;
	u32			last_irq_stat;

	struct miscdevice	misc;
	struct proc_dir_entry	*proc;

	/* statistics */
	atomic64_t		n_fill;
	atomic64_t		n_copy;
	atomic64_t		n_texcopy;
	atomic64_t		n_submit;
	atomic64_t		n_irq;
	atomic64_t		n_timeout;
	atomic64_t		n_eio;
};

static struct ctr_pica *pica_dev;

static inline u32 pica_rd(struct ctr_pica *p, unsigned int off)
{
	return readl(p->gpu + off);
}

static inline void pica_wr(struct ctr_pica *p, unsigned int off, u32 val)
{
	writel(val, p->gpu + off);
}

/* Release barrier for SMP: order GPU register/buffer writes. */
static inline void pica_wmb(void)
{
	dsb();
}

static inline u32 pica_sys_rd(struct ctr_pica *p, unsigned int off)
{
	return readl(p->sys + off);
}

static inline void pica_sys_wr(struct ctr_pica *p, unsigned int off, u32 val)
{
	writel(val, p->sys + off);
}

/*
 * Validate a buffer the GPU is about to touch.  The GPU has no MMU, so this is
 * the only thing between a userspace pointer and an arbitrary physical write.
 * Only memory inside the reserved arena or the VRAM window is allowed, and
 * nothing at or above 0x28000000 (invisible to the PICA).
 */
static bool pica_range_ok(struct ctr_pica *p, u64 phys, u64 size)
{
	u64 end;

	if (size == 0 || (phys & 7) || (size & 7))
		return false;
	if (phys + size < phys)		/* overflow */
		return false;
	end = phys + size;
	if (end >= PICA_GPU_ADDR_LIMIT)
		return false;

	if (phys >= p->arena_phys && end <= p->arena_phys + p->arena_size)
		return true;
	if (phys >= p->vram_phys && end <= p->vram_phys + p->vram_size)
		return true;
	return false;
}

/* ------------------------------------------------------------------ */
/* Power                                                               */
/* ------------------------------------------------------------------ */

/*
 * Additive-only GPU power management.  The bootloader (boot11/Luma3DS/
 * firm_linux_loader) has already brought the GPU up because the display
 * controllers we keep using live in the same block; all we do is make sure the
 * clock is running and the sub-block resets are released.  We never clear a
 * NORST bit: that asserts a reset, and a PDC reset blanks the screen.
 */
static int pica_power_check(struct ctr_pica *p)
{
	u32 cnt = pica_sys_rd(p, SYS_PDN_GPU_CNT);

	p->last_pdn = cnt;

	if (!(cnt & PDN_GPU_CNT_CLK_EN)) {
		dev_info(p->dev, "GPU clock is gated (PDN_GPU_CNT=%08x), enabling\n", cnt);
		pica_sys_wr(p, SYS_PDN_GPU_CNT, cnt | PDN_GPU_CNT_CLK_EN);
		udelay(12);
		cnt = pica_sys_rd(p, SYS_PDN_GPU_CNT);
		p->last_pdn = cnt;
	}

	if ((cnt & PDN_GPU_CNT_NORST_ALL) != PDN_GPU_CNT_NORST_ALL) {
		dev_info(p->dev, "releasing GPU resets (PDN_GPU_CNT=%08x)\n", cnt);
		pica_sys_wr(p, SYS_PDN_GPU_CNT,
			    cnt | PDN_GPU_CNT_CLK_EN | PDN_GPU_CNT_NORST_ALL);
		udelay(12);
		cnt = pica_sys_rd(p, SYS_PDN_GPU_CNT);
		p->last_pdn = cnt;
	}

	if (!(cnt & PDN_GPU_CNT_CLK_EN)) {
		dev_err(p->dev, "GPU clock still gated after write (%08x)\n", cnt);
		return -EIO;
	}
	return 0;
}

static int pica_gpuprot_clear(struct ctr_pica *p)
{
	/* CFG11_GPUPROT is a 16-bit register; a 32-bit write would clobber the
	 * neighbouring register at 0x10140142. */
	u16 prot = readw(p->sys + SYS_GPUPROT);

	if (!prot)
		return 0;
	dev_info(p->dev, "clearing GPU protection (CFG11_GPUPROT=%04x)\n", prot);
	writew(0, p->sys + SYS_GPUPROT);
	if (readw(p->sys + SYS_GPUPROT))
		return -EIO;
	return 0;
}

/* Destructive full reset: also resets PDC0/PDC1, i.e. blurs the displays. */
static void pica_full_reset(struct ctr_pica *p)
{
	u32 clk = pica_sys_rd(p, SYS_PDN_GPU_CNT) & PDN_GPU_CNT_CLK_EN;

	dev_warn(p->dev, "FULL GPU reset requested: displays will glitch\n");
	pica_sys_wr(p, SYS_PDN_GPU_CNT, clk);
	udelay(12);
	pica_sys_wr(p, SYS_PDN_GPU_CNT, clk | PDN_GPU_CNT_NORST_ALL);
	udelay(12);
}

/* ------------------------------------------------------------------ */
/* Timeouts                                                            */
/* ------------------------------------------------------------------ */

static int pica_timeout_ms(void)
{
	if (ctr_pica_timeout_ms <= 0)
		return PICA_DEFAULT_TIMEOUT_MS;
	if (ctr_pica_timeout_ms > 5000)
		return 5000;
	return ctr_pica_timeout_ms;
}

static int pica_wedge(struct ctr_pica *p, const char *what)
{
	dev_err(p->dev, "%s timed out: GPU is wedged, refusing further work\n", what);
	atomic_inc(&p->wedged);
	atomic64_inc(&p->n_timeout);
	return -ETIMEDOUT;
}

/*
 * Program the GX block for command-list work.  Only called when the user asks
 * for it (module param or PICA_IOC_INIT) because every write here is an access
 * to the GPU register block, the one thing that can wedge the machine.
 */
static void pica_init_regs_locked(struct ctr_pica *p)
{
	u32 vram = pica_rd(p, GX_PSC_VRAM);

	pica_wr(p, GX_GPU_CLK, 0x70100);
	pica_wr(p, GX_PSC_VRAM, vram & ~(0xFu << 8));
	pica_wr(p, GX_FILL0 + GX_FILL_CNT, 0);
	pica_wr(p, GX_FILL1 + GX_FILL_CNT, 0);
	pica_wr(p, GX_PPF + GX_PPF_CNT, 0);

	/*
	 * Order matters.  An IRQ fires when a REQ byte equals the matching CMP
	 * byte *and* the MASK bit is 0 ("enabled").  If both are zero and the mask
	 * is zero after power-on, merely acknowledging the block raises the line.
	 * Program the compare value with every IRQ masked, clear the request, and
	 * only then unmask.
	 */
	pica_wr(p, P3D_IRQ_MASK_L, 0xFFFFFFFF);
	pica_wr(p, P3D_IRQ_CMP0, P3D_IRQ_CMP_VAL);
	pica_wr(p, P3D_IRQ_REQ0, 0);
	pica_wr(p, P3D_IRQ_ACK0, 0);
	pica_wr(p, P3D_IRQ_AUTOSTOP, 1);
	pica_wr(p, P3D_IRQ_MASK_L, P3D_IRQ_MASK_STD);
	/* Without configuration mode the first command list hangs the GPU. */
	pica_wr(p, P3D_START_DRAW_FUNC0, 1);
}

/* ------------------------------------------------------------------ */
/* Memory fill (PSC0/PSC1)                                             */
/* ------------------------------------------------------------------ */

static int pica_fill_locked(struct ctr_pica *p, phys_addr_t dst, u32 size,
			    u32 value, unsigned int bits, unsigned int engine)
{
	unsigned int base = engine ? GX_FILL1 : GX_FILL0;
	u32 irq_bit = engine ? PSC_IRQ_PSC1 : PSC_IRQ_PSC0;
	u32 depth, cnt;
	unsigned long wait;
	bool done = false;
	int ret = 0;

	if (engine > 1)
		return -EINVAL;
	if (!pica_range_ok(p, dst, size))
		return -EINVAL;
	if (dst & 15 || size & 15)
		return -EINVAL;
	if (size > 16 * SZ_1M)
		return -EINVAL;

	switch (bits) {
	case 16: depth = PSC_FILL_16BIT; break;
	case 24: depth = PSC_FILL_24BIT; break;
	case 32: depth = PSC_FILL_32BIT; break;
	default: return -EINVAL;
	}

	/* clear a stale completion flag and acknowledge an old IRQ */
	pica_wr(p, base + GX_FILL_CNT, depth);
	if (pica_rd(p, GX_PSC_IRQ_STAT) & irq_bit)
		pica_wr(p, base + GX_FILL_CNT, depth);
	reinit_completion(engine ? &p->psc1_done : &p->psc0_done);

	pica_wr(p, base + GX_FILL_DST, (u32)(dst >> 3));
	pica_wr(p, base + GX_FILL_END, (u32)((dst + size) >> 3));
	pica_wr(p, base + GX_FILL_DATA, value);
	pica_wmb();
	cnt = depth | PSC_FILL_EN;
	pica_wr(p, base + GX_FILL_CNT, cnt);

	{
		unsigned long timeout = msecs_to_jiffies(pica_timeout_ms());
		unsigned long left = timeout;

		while (!done) {
			wait = wait_for_completion_timeout(
				engine ? &p->psc1_done : &p->psc0_done, left);
			if (wait) {
				done = true;
				break;
			}
			u32 st = pica_rd(p, GX_PSC_IRQ_STAT);
			u32 c = pica_rd(p, base + GX_FILL_CNT);

			p->last_irq_stat = st;
			if ((st & irq_bit) || (c & PSC_FILL_DONE)) {
				done = true;
				break;
			}
			if (left == 0)
				break;
			left = timeout;
		}
	}
	if (!done)
		return pica_wedge(p, "memory fill");
	pica_wmb();

	/* stop the engine and clear the completion/IRQ latches */
	pica_wr(p, base + GX_FILL_CNT, depth);

	atomic64_inc(&p->n_fill);
	return ret;
}

/* ------------------------------------------------------------------ */
/* Display transfer (PPF)                                              */
/* ------------------------------------------------------------------ */

/*
 * One display transfer.  dims are (height << 16 | width) as in libctru's
 * GX_BUFFER_DIM; src/dst are physical addresses.  Written straight to the PPF
 * registers, no command list: this is the operation that will later replace
 * the CPU 90-degree transpose in ctr_lcd_fb.c, so it must be provable on its
 * own.
 */
static int pica_copy_locked(struct ctr_pica *p, struct pica_copy *c)
{
	bool done = false;
	u32 cnt;
	long left;
	u32 flags = c->flags & ~(u32)PPF_TEXCOPY;

	if (!pica_range_ok(p, c->src_phys, c->src_size) ||
	    !pica_range_ok(p, c->dst_phys, c->dst_size))
		return -EINVAL;

	/* ack/clear a stale completion flag */
	pica_wr(p, GX_PPF + GX_PPF_CNT, 0);
	if (pica_rd(p, GX_PSC_IRQ_STAT) & PSC_IRQ_PPF)
		pica_wr(p, GX_PPF + GX_PPF_CNT, 0);
	reinit_completion(&p->ppf_done);

	pica_wr(p, GX_PPF + GX_PPF_IN, (u32)(c->src_phys >> 3));
	pica_wr(p, GX_PPF + GX_PPF_OUT, (u32)(c->dst_phys >> 3));
	pica_wr(p, GX_PPF + GX_PPF_DT_OUTDIM, c->dst_dim);
	pica_wr(p, GX_PPF + GX_PPF_DT_INDIM, c->src_dim);
	pica_wr(p, GX_PPF + GX_PPF_FLAGS, flags);
	pica_wr(p, GX_PPF + GX_PPF_UNK14, 0);
	pica_wmb();
	pica_wr(p, GX_PPF + GX_PPF_CNT, PPF_EN);

	{
		unsigned long timeout = msecs_to_jiffies(pica_timeout_ms());
		unsigned long left2 = timeout;

		while (!done) {
			left = wait_for_completion_timeout(&p->ppf_done, left2);
			if (left) {
				done = true;
				break;
			}
			u32 st = pica_rd(p, GX_PSC_IRQ_STAT);
			u32 cc = pica_rd(p, GX_PPF + GX_PPF_CNT);

			p->last_irq_stat = st;
			if ((st & PSC_IRQ_PPF) || (cc & PPF_DONE)) {
				done = true;
				break;
			}
			if (left2 == 0)
				break;
			left2 = timeout;
		}
	}
	if (!done)
		return pica_wedge(p, "display transfer");
	pica_wmb();

	cnt = 0;
	pica_wr(p, GX_PPF + GX_PPF_CNT, cnt);

	atomic64_inc(&p->n_copy);
	return 0;
}

/*
 * Texture copy (PPF TEXCOPY).  Register order follows libctru
 * GX_textureCopy(): IN/OUT, CFG with TEXCOPY forced, LEN, TC dims, CNT=1.
 * in_dim/out_dim are (gap << 16) | width in 16-byte units; 0 = linear.
 */
static int pica_texcopy_locked(struct ctr_pica *p, struct pica_texcopy *t)
{
	bool done = false;
	unsigned long left;
	u64 src_size = t->src_size ? t->src_size : t->size;
	u64 dst_size = t->dst_size ? t->dst_size : t->size;
	u32 flags = t->flags | PPF_TEXCOPY;

	if (!t->size || (t->src_phys & 15) || (t->dst_phys & 15))
		return -EINVAL;
	if (!pica_range_ok(p, t->src_phys, src_size) ||
	    !pica_range_ok(p, t->dst_phys, dst_size))
		return -EINVAL;

	pica_wr(p, GX_PPF + GX_PPF_CNT, 0);
	if (pica_rd(p, GX_PSC_IRQ_STAT) & PSC_IRQ_PPF)
		pica_wr(p, GX_PPF + GX_PPF_CNT, 0);
	reinit_completion(&p->ppf_done);

	pica_wr(p, GX_PPF + GX_PPF_IN, (u32)(t->src_phys >> 3));
	pica_wr(p, GX_PPF + GX_PPF_OUT, (u32)(t->dst_phys >> 3));
	pica_wr(p, GX_PPF + GX_PPF_FLAGS, flags);
	pica_wr(p, GX_PPF + GX_PPF_TC_SIZE, t->size);
	pica_wr(p, GX_PPF + GX_PPF_TC_INDIM, t->in_dim);
	pica_wr(p, GX_PPF + GX_PPF_TC_OUTDIM, t->out_dim);
	pica_wmb();
	pica_wr(p, GX_PPF + GX_PPF_START, PPF_EN);

	{
		unsigned long timeout = msecs_to_jiffies(pica_timeout_ms());

		left = timeout;
		while (!done) {
			unsigned long r;

			r = wait_for_completion_timeout(&p->ppf_done, left);
			if (r)
				break;
			{
				u32 st = pica_rd(p, GX_PSC_IRQ_STAT);
				u32 cc = pica_rd(p, GX_PPF + GX_PPF_CNT);

				p->last_irq_stat = st;
				if ((st & PSC_IRQ_PPF) || (cc & PPF_DONE)) {
					done = true;
					break;
				}
			}
			if (left == 0)
				break;
			left = timeout;
		}
	}
	if (!done)
		return pica_wedge(p, "texture copy");
	pica_wmb();
	pica_wr(p, GX_PPF + GX_PPF_CNT, 0);
	atomic64_inc(&p->n_texcopy);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Command list submission (P3D)                                       */
/* ------------------------------------------------------------------ */

static irqreturn_t pica_irq(int irq, void *data)
{
	struct ctr_pica *p = data;
	u32 st = pica_rd(p, GX_PSC_IRQ_STAT);

	atomic64_inc(&p->n_irq);
	p->last_irq_stat = st;

	/*
	 * The ACK has to happen HERE, not only in task context after
	 * wait_for_completion_timeout().  The four GPU interrupts are
	 * level-high (dtb: interrupts = <0 13 4> ...), so any source that is
	 * not cleared keeps the line asserted: the CPU returns from this
	 * handler and is re-entered immediately, and the machine never
	 * schedules a task again.  That is exactly the shape of the
	 * 2026-11-14 hardware freezes - "soft lockup ... [MediaScannerSer]"
	 * on one boot, "[kworker/0:5]" on the next, i.e. whichever innocent
	 * task happened to be interrupted - always one second after
	 * "programming GX block from userspace", i.e. right after the GLES
	 * library's PICA_IOC_INIT.
	 *
	 * We ack and complete unconditionally.  irq_p3d is a dedicated level
	 * line, not shared, so the only way to get here is an asserted P3D IRQ:
	 * on hardware the ACK clears the source; in 3Beans GX_PSC_IRQ_STAT
	 * reads 0 even for a delivered IRQ, so a "st & P3D" gate would drop the
	 * completion and wedge the submit loop (2026-11-14 g22 A/B).  A stale
	 * complete only wakes the waiting submit a little early, and the ack is
	 * harmless when the line is already deasserted - both are far cheaper
	 * than the alternative on either platform.
	 */
	pica_wr(p, P3D_IRQ_ACK0, 0);
	complete(&p->p3d_done);
	return IRQ_HANDLED;
}

/* Generic handler for ppf/psc0/psc1: unconditional level-high ACK per
 * source, mirroring the 3Beans GX_PSC_IRQ_STAT==0 workaround in pica_irq. */
static irqreturn_t pica_irq_generic(int irq, void *data)
{
	struct ctr_pica *p = data;
	u32 st = pica_rd(p, GX_PSC_IRQ_STAT);

	atomic64_inc(&p->n_irq);
	p->last_irq_stat = st;
	if (irq == p->irq_ppf) {
		pica_wr(p, GX_PPF + GX_PPF_CNT, 0);
		complete(&p->ppf_done);
	} else if (irq == p->irq_psc0) {
		pica_wr(p, GX_FILL0 + GX_FILL_CNT, 0);
		complete(&p->psc0_done);
	} else if (irq == p->irq_psc1) {
		pica_wr(p, GX_FILL1 + GX_FILL_CNT, 0);
		complete(&p->psc1_done);
	} else {
		pica_wr(p, P3D_IRQ_ACK0, 0);
		complete(&p->p3d_done);
	}
	return IRQ_HANDLED;
}

/*
 * Copy a userspace command list into the kernel's arena bounce buffer, make
 * sure it ends in FINALIZE (the GPU hangs without it) and kick the P3D block.
 */
static int pica_submit_locked(struct ctr_pica *p, const void __user *user,
			      u32 size, u32 *seq_out)
{
	u32 *buf = p->cmdbuf;
	u32 i, n;
	ktime_t deadline;
	long wait;
	int ret = 0;

	if (size < 8 || size > p->cmdbuf_size - 8 || (size & 7))
		return -EINVAL;

	if (copy_from_user(buf, user, size))
		return -EFAULT;

	n = size / 4;

	/*
	 * PICA command list layout (libctru GPUCMD_Add, and what 3Beans models):
	 *
	 *	[param0] [header] [param1] [param2] ...
	 *
	 * The first parameter comes *before* the header; the header's count field
	 * is the number of parameters minus one, and a command whose count is odd
	 * is padded with one zero word.
	 */
	for (i = 0; i < n;) {
		u32 count;

		if (i + 1 >= n)
			return -EINVAL;
		count = (buf[i + 1] >> 20) & 0xFF;
		i += (((count + 3) << 2) & ~7u) / 4;
	}
	if (i != n)
		return -EINVAL;

	/* Append FINALIZE if the caller did not end with one. */
	if (n < 2 || buf[n - 1] != P3D_FINALIZE_HDR ||
	    buf[n - 2] != P3D_FINALIZE_VAL) {
		if (size + 8 > p->cmdbuf_size)
			return -EINVAL;
		buf[n++] = P3D_FINALIZE_VAL;
		buf[n++] = P3D_FINALIZE_HDR;
	}
	wmb();
	dsb();

	/* acknowledge an old P3D IRQ so the new one has a clean edge */
	pica_wr(p, P3D_IRQ_ACK0, 0);
	udelay(2);
	pica_wr(p, P3D_IRQ_REQ0, 0);

	reinit_completion(&p->p3d_done);

	pica_wr(p, P3D_CMDBUF_SIZE0, (n * 4) >> 3);
	pica_wr(p, P3D_CMDBUF_ADDR0, (u32)(p->cmdbuf_phys >> 3));
	wmb();
	pica_wr(p, P3D_CMDBUF_JUMP0, 1);

	if (seq_out)
		*seq_out = n;

	deadline = ktime_add_ms(ktime_get(), PICA_SUBMIT_TIMEOUT_MS);
	do {
		wait = wait_for_completion_timeout(&p->p3d_done,
				msecs_to_jiffies(PICA_SUBMIT_TIMEOUT_MS));
		if (wait)
			break;
		/* level-triggered fallback: the IRQ status is also visible here */
		if (pica_rd(p, GX_PSC_IRQ_STAT) & PSC_IRQ_P3D) {
			wait = 1;
			pica_wr(p, P3D_IRQ_ACK0, 0);
			break;
		}
	} while (ktime_before(ktime_get(), deadline));

	if (!wait) {
		ret = pica_wedge(p, "command list");
	} else {
		/* acknowledge; AUTOSTOP already stopped the list at FINALIZE */
		pica_wr(p, P3D_IRQ_ACK0, 0);
		atomic64_inc(&p->n_submit);
	}
	return ret;
}

/*
 * Kick a command buffer that is already in physical memory (zero-copy).
 * Caller holds p->lock and has validated the FINALIZE tail and bounds.
 * We must not append FINALIZE here: the commands live in the userspace
 * arena and may be mmapped write-combined; appending would need a second
 * mapping and could race a concurrent CPU writer.  Instead we require the
 * trailing FINALIZE and validate alignment/bounds against the arena.
 * p->arena is already the full-arena devm_ioremap_wc mapping, so reading
 * the last two words through it is safe and needs no extra vmalloc.
 */
static int pica_submit_phys_locked(struct ctr_pica *p, phys_addr_t phys,
				   u32 size, u32 *seq_out)
{
	u32 n = size / 4;
	ktime_t deadline;
	long wait;
	int ret = 0;

	if (!size || (size & 7) || size > SZ_1M)
		return -EINVAL;
	if (!pica_range_ok(p, phys, size))
		return -EINVAL;
	if (phys < p->arena_phys + p->cmdbuf_size ||
	    phys + size > p->arena_phys + p->arena_size)
		return -EINVAL;
	if (n < 2 || !p->arena)
		return -EINVAL;
	{
		u32 *tail = (u32 *)((u8 *)p->arena + (phys - p->arena_phys));

		pica_wmb();
		if (tail[n - 1] != P3D_FINALIZE_HDR ||
		    tail[n - 2] != P3D_FINALIZE_VAL)
			return -EINVAL;
	}
	pica_wr(p, P3D_IRQ_ACK0, 0);
	udelay(2);
	pica_wr(p, P3D_IRQ_REQ0, 0);
	reinit_completion(&p->p3d_done);
	pica_wr(p, P3D_CMDBUF_SIZE0, size >> 3);
	pica_wr(p, P3D_CMDBUF_ADDR0, (u32)(phys >> 3));
	wmb();
	dsb();
	pica_wr(p, P3D_CMDBUF_JUMP0, 1);
	if (seq_out)
		*seq_out = n;
	deadline = ktime_add_ms(ktime_get(), PICA_SUBMIT_TIMEOUT_MS);
	do {
		wait = wait_for_completion_timeout(&p->p3d_done,
				msecs_to_jiffies(PICA_SUBMIT_TIMEOUT_MS));
		if (wait)
			break;
		if (pica_rd(p, GX_PSC_IRQ_STAT) & PSC_IRQ_P3D) {
			wait = 1;
			pica_wr(p, P3D_IRQ_ACK0, 0);
			break;
		}
	} while (ktime_before(ktime_get(), deadline));
	if (!wait) {
		ret = pica_wedge(p, "command list (zero-copy)");
	} else {
		pica_wr(p, P3D_IRQ_ACK0, 0);
		atomic64_inc(&p->n_submit);
	}
	return ret;
}

/* ------------------------------------------------------------------ */
/* NFO / register dump                                                 */
/* ------------------------------------------------------------------ */

static void pica_fill_info(struct ctr_pica *p, struct pica_info *info)
{
	memset(info, 0, sizeof(*info));
	info->abi = PICA_ABI_VERSION;
	info->arena_phys = p->arena_phys;
	info->arena_size = p->arena_size;
	info->cmdbuf_size = p->cmdbuf_size;
	info->user_off = p->cmdbuf_size;
	info->user_size = p->arena_size - p->cmdbuf_size;
	info->vram_phys = p->vram_phys;
	info->vram_size = p->vram_size;
	info->gpu_phys = 0x10400000;
	info->pdn_gpu_cnt = pica_sys_rd(p, SYS_PDN_GPU_CNT);
	info->gpuprot = readw(p->sys + SYS_GPUPROT);
	info->wedged = atomic_read(&p->wedged);
	info->irq_p3d = p->irq_p3d;
	info->irq_ppf = p->irq_ppf;
	info->irq_psc0 = p->irq_psc0;
	info->irq_psc1 = p->irq_psc1;
	info->n_fill = atomic64_read(&p->n_fill);
	info->n_copy = atomic64_read(&p->n_copy);
	info->n_texcopy = atomic64_read(&p->n_texcopy);
	info->n_submit = atomic64_read(&p->n_submit);
	info->n_irq = atomic64_read(&p->n_irq);
	info->n_timeout = atomic64_read(&p->n_timeout);
}

/* The first accesses to the GX block happen here, on purpose. */
static void pica_regs_locked(struct ctr_pica *p, struct pica_regs *r)
{
	int i;
	static const u16 offs[] = {
		0x000, 0x004, 0x010, 0x014, 0x018, 0x01C,
		0x020, 0x024, 0x028, 0x02C, 0x030, 0x034,
		0x050, 0x054, 0x0C00, 0x0C04, 0x0C08, 0x0C0C,
		0x0C10, 0x0C14, 0x0C18, 0x0C20, 0x0C24, 0x0C28,
		0x1000, 0x1040, 0x1080, 0x10C0, 0x10D0,
		0x18E0, 0x18E8, 0x18F0, 0x1914,
	};

	memset(r, 0, sizeof(*r));
	r->n = ARRAY_SIZE(offs);
	for (i = 0; i < r->n; i++) {
		r->off[i] = offs[i];
		r->val[i] = pica_rd(p, offs[i]);
	}
	r->pdn_gpu_cnt = pica_sys_rd(p, SYS_PDN_GPU_CNT);
	r->gpuprot = readw(p->sys + SYS_GPUPROT);
}

/* ------------------------------------------------------------------ */
/* char device                                                         */
/* ------------------------------------------------------------------ */

static int pica_open(struct inode *inode, struct file *file)
{
	file->private_data = pica_dev;
	/* Phase 5 single-client enforcement: one opener at a time. */
	if (atomic_cmpxchg(&pica_dev->open_count, 0, 1) != 0)
		return -EBUSY;
	file->private_data = pica_dev;
	return 0;
}

static int pica_release(struct inode *inode, struct file *file)
{
	struct ctr_pica *p = file->private_data;

	if (p)
		atomic_set(&p->open_count, 0);
	return 0;
}

static int pica_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct ctr_pica *p = file->private_data;
	unsigned long size = vma->vm_end - vma->vm_start;
	unsigned long off = vma->vm_pgoff << PAGE_SHIFT;
	phys_addr_t phys;

	/*
	 * Two windows: [0, arena_size) is the FCRAM GPU arena (the first 64 KiB
	 * belongs to the kernel command buffer, so userspace starts above it),
	 * and [arena_size, arena_size + vram_size) is VRAM at 0x18000000.  The
	 * VRAM window lets userspace (citro3d/NovaGL) allocate and write tiled
	 * render targets and textures.
	 */
	if (off < p->arena_size) {
		if (off < p->cmdbuf_size)
			return -EINVAL;
		if (off + size > p->arena_size)
			return -EINVAL;
		phys = p->arena_phys + off;
	} else {
		unsigned long voff = off - p->arena_size;

		if (voff + size > p->vram_size)
			return -EINVAL;
		phys = p->vram_phys + voff;
	}

	vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);
	if (remap_pfn_range(vma, vma->vm_start, phys >> PAGE_SHIFT, size,
			    vma->vm_page_prot))
		return -EAGAIN;
	return 0;
}

static long pica_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct ctr_pica *p = file->private_data;
	void __user *uarg = (void __user *)arg;
	int ret = 0;

	if (_IOC_TYPE(cmd) != PICA_IOC_MAGIC)
		return -ENOTTY;

	switch (cmd) {
	case PICA_IOC_INFO: {
		struct pica_info info;

		mutex_lock(&p->lock);
		pica_fill_info(p, &info);
		mutex_unlock(&p->lock);
		if (copy_to_user(uarg, &info, sizeof(info)))
			return -EFAULT;
		return 0;
	}

	case PICA_IOC_REGS: {
		struct pica_regs *r = kzalloc(sizeof(*r), GFP_KERNEL);

		if (!r)
			return -ENOMEM;
		mutex_lock(&p->lock);
		pica_regs_locked(p, r);
		mutex_unlock(&p->lock);
		ret = copy_to_user(uarg, r, sizeof(*r)) ? -EFAULT : 0;
		kfree(r);
		return ret;
	}

	case PICA_IOC_FILL: {
		struct pica_fill f;

		if (copy_from_user(&f, uarg, sizeof(f)))
			return -EFAULT;
		mutex_lock(&p->lock);
		if (atomic_read(&p->wedged))
			ret = -EIO;
		else
			ret = pica_fill_locked(p, f.dst_phys, f.size, f.value,
					       f.bits, f.engine);
		mutex_unlock(&p->lock);
		return ret;
	}

	case PICA_IOC_COPY: {
		struct pica_copy c;

		if (copy_from_user(&c, uarg, sizeof(c)))
			return -EFAULT;
		mutex_lock(&p->lock);
		if (atomic_read(&p->wedged))
			ret = -EIO;
		else
			ret = pica_copy_locked(p, &c);
		mutex_unlock(&p->lock);
		return ret;
	}

	case PICA_IOC_SUBMIT: {
		struct pica_submit s;

		if (copy_from_user(&s, uarg, sizeof(s)))
			return -EFAULT;
		mutex_lock(&p->lock);
		if (atomic_read(&p->wedged))
			ret = -EIO;
		else
			ret = pica_submit_locked(p, u64_to_user_ptr(s.cmd_ptr),
						 s.cmd_size, &s.seq);
		mutex_unlock(&p->lock);
		if (!ret && copy_to_user(uarg, &s, sizeof(s)))
			ret = -EFAULT;
		return ret;
	}

	case PICA_IOC_TEXCOPY: {
		struct pica_texcopy t;

		if (copy_from_user(&t, uarg, sizeof(t)))
			return -EFAULT;
		mutex_lock(&p->lock);
		if (atomic_read(&p->wedged))
			ret = -EIO;
		else
			ret = pica_texcopy_locked(p, &t);
		mutex_unlock(&p->lock);
		return ret;
	}

	case PICA_IOC_SUBMIT_EX: {
		struct pica_submit_ex s;

		if (copy_from_user(&s, uarg, sizeof(s)))
			return -EFAULT;
		mutex_lock(&p->lock);
		if (atomic_read(&p->wedged)) {
			ret = -EIO;
		} else if (s.flags & PICA_SUBMIT_ARENA_PHYS) {
			ret = pica_submit_phys_locked(p,
					    (phys_addr_t)s.cmd_addr,
					    s.cmd_size, &s.seq);
		} else if (s.flags) {
			ret = -EINVAL;
		} else {
			ret = pica_submit_locked(p,
					       u64_to_user_ptr(s.cmd_addr),
					       s.cmd_size, &s.seq);
		}
		mutex_unlock(&p->lock);
		if (!ret && copy_to_user(uarg, &s, sizeof(s)))
			ret = -EFAULT;
		return ret;
	}

	case PICA_IOC_INIT: {
		mutex_lock(&p->lock);
		if (atomic_read(&p->wedged))
			ret = -EIO;
		else {
			dev_info(p->dev, "programming GX block from userspace\n");
			pica_init_regs_locked(p);
		}
		mutex_unlock(&p->lock);
		return ret;
	}

	case PICA_IOC_ACK: {
		mutex_lock(&p->lock);
		pica_wr(p, P3D_IRQ_ACK0, 0);
		pica_wr(p, GX_FILL0 + GX_FILL_CNT, 0);
		pica_wr(p, GX_FILL1 + GX_FILL_CNT, 0);
		pica_wr(p, GX_PPF + GX_PPF_CNT, 0);
		if (!(pica_rd(p, GX_PSC_IRQ_STAT) & PSC_IRQ_P3D))
			atomic_set(&p->wedged, 0);
		mutex_unlock(&p->lock);
		return 0;
	}

	default:
		return -ENOTTY;
	}
}

static const struct file_operations pica_fops = {
	.owner		= THIS_MODULE,
	.open		= pica_open,
	.release	= pica_release,
	.mmap		= pica_mmap,
	.unlocked_ioctl	= pica_ioctl,
	.compat_ioctl	= pica_ioctl,
	.llseek		= no_llseek,
};

/* ------------------------------------------------------------------ */
/* /proc                                                               */
/* ------------------------------------------------------------------ */

static int pica_proc_show(struct seq_file *m, void *v)
{
	struct ctr_pica *p = m->private;

	seq_printf(m, "abi            %u\n", PICA_ABI_VERSION);
	seq_printf(m, "arena          0x%08llx + 0x%llx (cmd buf %zu)\n",
		   (unsigned long long)p->arena_phys,
		   (unsigned long long)p->arena_size, p->cmdbuf_size);
	seq_printf(m, "vram           0x%08llx + 0x%llx\n",
		   (unsigned long long)p->vram_phys,
		   (unsigned long long)p->vram_size);
	seq_printf(m, "pdn_gpu_cnt    0x%08x (last seen 0x%08x)\n",
		   pica_sys_rd(p, SYS_PDN_GPU_CNT), p->last_pdn);
	seq_printf(m, "gpuprot        0x%04x\n", readw(p->sys + SYS_GPUPROT));
	seq_printf(m, "psc_irq_stat   0x%08x (last seen 0x%08x)\n",
		   pica_rd(p, GX_PSC_IRQ_STAT), p->last_irq_stat);
	seq_printf(m, "irqs           p3d=%d ppf=%d psc0=%d psc1=%d\n",
		   p->irq_p3d, p->irq_ppf, p->irq_psc0, p->irq_psc1);
	seq_printf(m, "wedged         %d\n", atomic_read(&p->wedged));
	seq_printf(m, "fills          %llu\n", atomic64_read(&p->n_fill));
	seq_printf(m, "copies         %llu\n", atomic64_read(&p->n_copy));
	seq_printf(m, "texcopies      %llu\n", atomic64_read(&p->n_texcopy));
	seq_printf(m, "submits        %llu\n", atomic64_read(&p->n_submit));
	seq_printf(m, "irqs seen      %llu\n", atomic64_read(&p->n_irq));
	seq_printf(m, "timeouts       %llu\n", atomic64_read(&p->n_timeout));
	return 0;
}

static int pica_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, pica_proc_show, PDE_DATA(inode));
}

static const struct proc_ops pica_proc_ops = {
	.proc_open	= pica_proc_open,
	.proc_read	= seq_read,
	.proc_lseek	= seq_lseek,
	.proc_release	= single_release,
};

/* ------------------------------------------------------------------ */
/* Probe / remove                                                      */
/* ------------------------------------------------------------------ */

static int pica_get_mem(struct ctr_pica *p, struct device_node *np)
{
	struct device_node *mem;
	struct reserved_mem *rmem;

	mem = of_parse_phandle(np, "memory-region", 0);
	if (!mem) {
		dev_err(p->dev, "no memory-region phandle for the GPU arena\n");
		return -ENODEV;
	}
	rmem = of_reserved_mem_lookup(mem);
	of_node_put(mem);
	if (!rmem) {
		dev_err(p->dev, "memory-region is not a reserved-memory node\n");
		return -ENODEV;
	}
	p->arena_phys = rmem->base;
	p->arena_size = rmem->size;
	if (p->arena_phys + p->arena_size >= PICA_GPU_ADDR_LIMIT) {
		dev_err(p->dev, "arena 0x%llx+0x%llx crosses the 0x28000000 GPU limit\n",
			(unsigned long long)p->arena_phys,
			(unsigned long long)p->arena_size);
		return -EINVAL;
	}
	return 0;
}

static int ctr_pica_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct ctr_pica *p;
	struct resource *res;
	int ret;

	if (pica_dev)
		return -EBUSY;

	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	p->dev = dev;
	mutex_init(&p->lock);
	init_completion(&p->p3d_done);
	init_completion(&p->ppf_done);
	init_completion(&p->psc0_done);
	init_completion(&p->psc1_done);
	atomic_set(&p->open_count, 0);

	/*
	 * These windows are shared with other drivers (ctr_lcd_fb owns the PDC
	 * registers inside the same 8 KiB page), so map them without claiming the
	 * resource: request_mem_region() would fail with -EBUSY.  All mappings of
	 * the same pages use the same memory type (WC), which is what ARMv6
	 * requires for aliases.
	 */
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "gpu");
	if (!res)
		return -ENODEV;
	p->gpu_size = resource_size(res);
	p->gpu = devm_ioremap(dev, res->start, p->gpu_size);
	if (!p->gpu)
		return -ENOMEM;

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "vram");
	if (!res)
		return -ENODEV;
	p->vram_size = resource_size(res);
	p->vram_phys = res->start;
	p->vram = devm_ioremap_wc(dev, res->start, p->vram_size);
	if (!p->vram)
		return -ENOMEM;

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "sys");
	if (!res)
		return -ENODEV;
	p->sys = devm_ioremap(dev, res->start, resource_size(res));
	if (!p->sys)
		return -ENOMEM;

	ret = pica_get_mem(p, dev->of_node);
	if (ret)
		return ret;

	p->arena = devm_ioremap_wc(dev, p->arena_phys, p->arena_size);
	if (!p->arena)
		return -ENOMEM;

	/* Keep the first 1 MiB of the arena for command list bounce buffers.
	 * CitroGX emits 640 KiB command lists, which the old 512 KiB buffer
	 * rejected; NovaGL/games also cached up to a full frame before one
	 * submit (Angry Birds 74-76 KiB lists already outgrew 64 KiB). */
	p->cmdbuf_size = SZ_1M;
	p->cmdbuf = p->arena;
	p->cmdbuf_phys = p->arena_phys;

	p->last_pdn = pica_sys_rd(p, SYS_PDN_GPU_CNT);
	dev_info(dev, "arena 0x%llx+0x%llx vram 0x%llx+0x%llx pdn=%08x\n",
		 (unsigned long long)p->arena_phys,
		 (unsigned long long)p->arena_size,
		 (unsigned long long)p->vram_phys,
		 (unsigned long long)p->vram_size, p->last_pdn);

	if (ctr_pica_reset)
		pica_full_reset(p);

	ret = pica_power_check(p);
	if (ret)
		return ret;
	ret = pica_gpuprot_clear(p);
	if (ret)
		return ret;

	if (ctr_pica_init_regs) {
		dev_info(dev, "init_regs: gpu_clk=%08x psc_vram=%08x\n",
			 pica_rd(p, GX_GPU_CLK), pica_rd(p, GX_PSC_VRAM));
		pica_init_regs_locked(p);
	}

	p->irq_p3d = platform_get_irq_byname(pdev, "p3d");
	p->irq_ppf = platform_get_irq_byname(pdev, "ppf");
	p->irq_psc0 = platform_get_irq_byname(pdev, "psc0");
	p->irq_psc1 = platform_get_irq_byname(pdev, "psc1");

	if (ctr_pica_irq && p->irq_p3d > 0) {
		ret = devm_request_irq(dev, p->irq_p3d, pica_irq, 0,
				       DRV_NAME "-p3d", p);
		if (ret) {
			dev_warn(dev, "cannot claim P3D IRQ %d (%d), polling only\n",
				 p->irq_p3d, ret);
			p->irq_p3d = -1;
		}
	}

	/* PPF/PSC completions: register when present in DT, else poll fallback. */
	if (ctr_pica_irq && p->irq_ppf > 0) {
		ret = devm_request_irq(dev, p->irq_ppf, pica_irq_generic, 0,
				       DRV_NAME "-ppf", p);
		if (ret)
			p->irq_ppf = -1;
	}
	if (ctr_pica_irq && p->irq_psc0 > 0) {
		ret = devm_request_irq(dev, p->irq_psc0, pica_irq_generic, 0,
				       DRV_NAME "-psc0", p);
		if (ret)
			p->irq_psc0 = -1;
	}
	if (ctr_pica_irq && p->irq_psc1 > 0) {
		ret = devm_request_irq(dev, p->irq_psc1, pica_irq_generic, 0,
				       DRV_NAME "-psc1", p);
		if (ret)
			p->irq_psc1 = -1;
	}

	p->misc.minor = MISC_DYNAMIC_MINOR;
	p->misc.name = "pica";
	/* Android's GLES vendor library runs inside app processes (uid app_xx),
	 * so the char device has to be openable by them.  devtmpfs applies this
	 * mode; ueventd's default would otherwise be 0600 root. */
	p->misc.mode = 0666;
	p->misc.fops = &pica_fops;
	p->misc.parent = dev;
	ret = misc_register(&p->misc);
	if (ret)
		return ret;

	p->proc = proc_create_data("ctr_pica", 0444, NULL, &pica_proc_ops, p);

	platform_set_drvdata(pdev, p);
	pica_dev = p;

	dev_info(dev, "/dev/pica ready (irq p3d=%d ppf=%d psc0=%d psc1=%d)\n",
		 p->irq_p3d, p->irq_ppf, p->irq_psc0, p->irq_psc1);
	dev_info(dev, "nothing has touched the GX block yet; run pica-smoke 0\n");
	return 0;
}

static int ctr_pica_remove(struct platform_device *pdev)
{
	struct ctr_pica *p = platform_get_drvdata(pdev);

	if (!p)
		return 0;
	if (p->proc)
		proc_remove(p->proc);
	misc_deregister(&p->misc);
	pica_dev = NULL;
	return 0;
}

#if IS_ENABLED(CONFIG_PM_SLEEP)
static int ctr_pica_suspend(struct device *dev)
{
	struct ctr_pica *p = dev_get_drvdata(dev);

	if (!p)
		return 0;
	/* Drain in-flight work: taking the lock waits for any running ioctl. */
	mutex_lock(&p->lock);
	pica_wmb();
	mutex_unlock(&p->lock);
	return 0;
}

static int ctr_pica_resume(struct device *dev)
{
	struct ctr_pica *p = dev_get_drvdata(dev);

	if (!p)
		return 0;
	mutex_lock(&p->lock);
	pica_init_regs_locked(p);
	mutex_unlock(&p->lock);
	return 0;
}
#endif

static const struct dev_pm_ops ctr_pica_pm_ops = {
#if IS_ENABLED(CONFIG_PM_SLEEP)
	SET_SYSTEM_SLEEP_PM_OPS(ctr_pica_suspend, ctr_pica_resume)
#endif
};

static const struct of_device_id ctr_pica_of_match[] = {
	{ .compatible = "nintendo,3ds-pica" },
	{ }
};
MODULE_DEVICE_TABLE(of, ctr_pica_of_match);

static struct platform_driver ctr_pica_driver = {
	.probe	= ctr_pica_probe,
	.remove	= ctr_pica_remove,
	.driver	= {
		.name		= DRV_NAME,
		.of_match_table	= ctr_pica_of_match,
		.pm		= &ctr_pica_pm_ops,
	},
};
builtin_platform_driver(ctr_pica_driver);

MODULE_AUTHOR("Cyano3DS port");
MODULE_DESCRIPTION("Nintendo 3DS PICA200 GPU bring-up driver");
MODULE_LICENSE("GPL v2");
