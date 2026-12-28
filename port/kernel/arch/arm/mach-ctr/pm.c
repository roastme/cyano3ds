// SPDX-License-Identifier: GPL-2.0
/*
 * Nintendo 3DS sleep mode: CPU hotplug and PDN suspend-to-RAM
 *
 * Part of the Android port to the Nintendo 3DS.
 *
 * The sequence follows open_agb_firm's lid sleep (Dominik Leicht's libn3ds
 * "deep sleep" support, profi200/open_agb_firm PR 295 and libn3ds PR 9):
 *
 *   - every core but the boot core parks: it marks itself DORMANT in the SCU
 *     CPU status register and waits for interrupt;
 *   - the graphics hardware is quiesced (display controllers stopped, VRAM
 *     banks disabled, GPU clock gated), because the whole-system PDN sleep
 *     powers VRAM down and resets the graphics blocks;
 *   - the boot core enables the PDN wake sources "shell opened" and "MCU
 *     interrupt" (GPIO3 pin 9), marks itself DORMANT, sets PDN_CNT.SLEEP and
 *     waits for interrupt;
 *   - PDN wake resumes execution right after that WFI, in the same context, so
 *     no resume trampoline is needed; the graphics state is then rebuilt.
 *
 * The MCU side (LCD/backlight power, the "entering sleep" notification and
 * the power LED) needs I2C and is done by the lid driver's suspend/resume
 * callbacks (drivers/platform/nintendo3ds/ctr_lid.c), which run before this
 * with interrupts still on.  The actual panel rails and PWM are owned by
 * ctr_backlight.c; its display_off/display_on helpers are idempotent, so
 * both the lid callback and the platform .enter may call them.
 *
 * Linux has no way to keep a secondary core "idle but online" through a
 * system suspend, so secondaries go through CPU hotplug.  The 3DS cannot
 * power a single core off and reset it, so a dead core parks in a WFI loop
 * with SMP coherency and its data cache off (like the ARM development
 * platforms' "immitation" hotplug) and is released by ctr_smp_boot_secondary()
 * when it is brought back online.
 */

#include <linux/delay.h>
#include <linux/device.h>	/* pulls in pm_wakeup.h: pm_wakelocks_active() */
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/moduleparam.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/smp.h>
#include <linux/spinlock.h>
#include <linux/suspend.h>
#include <linux/workqueue.h>
#include <linux/vmalloc.h>

#include <asm/cacheflush.h>
#include <asm/cp15.h>
#include <asm/proc-fns.h>
#include <asm/smp_plat.h>
#include <asm/smp_scu.h>

#include <mach/platsmp.h>

/* PDN (power down controller) */
#define PDN_BASE			0x10141000
#define PDN_CNT				0x000
#define  PDN_CNT_SLEEP			BIT(0)
#define  PDN_CNT_VRAM_OFF		BIT(15)	/* status: VRAM powered down */
#define PDN_WAKE_ENABLE			0x008
#define PDN_WAKE_REASON			0x00C	/* write 1 to acknowledge */
#define  PDN_WAKE_SHELL_OPENED		BIT(3)
#define  PDN_WAKE_GPIO_3_9		BIT(26)	/* the MCU interrupt line */
#define PDN_GPU_CNT			0x200
#define  PDN_GPU_CNT_NORST_ALL		0x7F
#define  PDN_GPU_CNT_CLK_EN		BIT(16)

/* GX: PSC/PDC register block */
#define GX_BASE				0x10400000
#define GX_GPU_CLK			0x004
#define GX_PSC_VRAM			0x030
#define  GX_PSC_VRAM_BANK_DIS_ALL	(0xF << 8)
#define GX_PSC_DMA_PRIO0		0x050
#define GX_PSC_DMA_PRIO1		0x054
#define GX_PDC(n)			(0x400 + (n) * 0x100)
#define  PDC_CNT			0x74
#define   PDC_CNT_EN			BIT(0)
#define   PDC_CNT_NO_IRQ_ALL		(BIT(8) | BIT(9) | BIT(10))
#define  PDC_SWAP			0x78
#define   PDC_SWAP_NEXT			BIT(0)
#define   PDC_SWAP_RST_FIFO		BIT(8)
#define   PDC_SWAP_IRQ_ACK_ALL		(BIT(16) | BIT(17) | BIT(18))
#define  PDC_COLOR_LUT_IDX		0x80
#define  PDC_COLOR_LUT_DATA		0x84
#define  PDC_LUT_SIZE			256

/* GPIO3 data: pin 9 is the active-low MCU interrupt line */
#define GPIO3_DATA			0x10147020
#define  GPIO3_MCU_IRQ			BIT(9)

/*
 * LCD block (0x10202000).  Offsets and bit meanings are from the public
 * register documentation (3dbrew I2C registers / libn3ds register names);
 * this is an independent implementation, not copied GPL code.
 *   signal_cnt 0x00C: bit0/BIT(16) stop top/bottom H+V sync
 *   rst        0x014: active-low reset for the external panel controllers
 */
#define CTR_LCD_BASE			0x10202000
#define  LCD_SIGNAL_CNT		0x00C
#define   LCD_SIGNAL_DIS		(BIT(0) | BIT(16))
#define  LCD_RST			0x014
#define   LCD_RST_ASSERT		0
#define   LCD_RST_RELEASE		1

/* panel controllers on I2C bus 2, 8-bit write addresses */
#define CTR_I2C_LCD_TOP			0x16
#define CTR_I2C_LCD_BOTTOM		0x17
#define  LCD_I2C_REG_POWER		0x01
#define   LCD_REG_POWER_OFF		0x00
#define   LCD_REG_POWER_ON		0x10
#define  LCD_I2C_REG_UNK11		0x11
#define  LCD_I2C_REG_STATUS		0x60
#define  LCD_I2C_REG_RST_STATUS		0xFE
#define  LCD_I2C_REG_REVISION		0xFF

/* ctr_i2c.c (inline patch in apply-kernel-port.sh): bus-2 register write */
int ctr_i2c_write_reg(u8 addr, u8 reg, u8 val);

/* ctr_lid.c: current shell state for arming the PDN "shell opened" wake. */
#ifdef CONFIG_CTR_LID
bool ctr_lid_is_closed(void);
#else
static inline bool ctr_lid_is_closed(void) { return false; }
#endif
/*
 * The LCD helpers below are exported for ctr_lid.c, NOT for .enter():
 * platform_suspend_ops.enter() runs with IRQs disabled after
 * dpm_suspend_noirq(), so it must never do I2C/regmap or any sleeping call.
 * ctr_lid's suspend/resume callbacks run with IRQs on and own the ordering
 * against the MCU display-power helpers.
 */

/* ARM11 MPCore private timer (TWD, PPI 29) and the GIC's pending-clear */
#define TWD_BASE			0x17E00600
#define TWD_LOAD			0x00
#define TWD_COUNTER			0x04
#define TWD_CTRL			0x08
#define  TWD_CTRL_EN			BIT(0)
#define  TWD_CTRL_AUTO_RELOAD		BIT(1)
#define  TWD_CTRL_IRQ_EN		BIT(2)
#define TWD_INTSTAT			0x0C
#define GIC_DIST_PENDING_CLEAR		0x17E01280
#define  GIC_PPI_TWD			BIT(29)
/* screen-off sleep heartbeat: 4M PERIPHCLK ticks, 10-30 ms at 134-402 MHz */
#define CTR_LIGHT_SLEEP_TICK		4000000

static void __iomem *ctr_scu_base;

/*
 * Lid sleep comes in two kinds:
 *
 *   deep PDN sleep (opt-in, ctr_deep_sleep=1): whole-system PDN sleep, as
 *   open_agb_firm does it.  VRAM and the graphics blocks lose power; the LCD
 *   block and its panel controllers are quiesced/re-initialised around it.
 *   UNSAFE on hardware for now: Kernel11 puts FCRAM into self-refresh via
 *   PDN_FCRAM_CNT before PDN sleep (and clears it on wake), but this path does
 *   not -- and cannot do so from code/stack living in FCRAM without a
 *   trampoline in non-FCRAM memory.  Entering PDN with FCRAM not in
 *   self-refresh corrupts RAM after wake (bad page maps / random SIGSEGVs),
 *   and deep PDN was observed to wake ~10 ms after entry on the MCU line.
 *   Hence the default is the light fallback.
 *
 *   screen-off/light (default): the display helpers turn the panels
 *   and backlights off over the MCU, and the CPU waits in WFI until the MCU
 *   interrupt line is asserted.  Nothing is powered down, so nothing has to
 *   be rebuilt.
 *
 * NOTE: the deep PDN path is unverified on real hardware.  The LCD
 * block/panel reset sequence below follows the publicly documented register
 * layout (3dbrew I2C registers, libn3ds register names) but is implemented
 * independently and is marked unverified where it cannot be checked here.
 * 3Beans does not model VRAM/LCD/SD/Wi-Fi power loss.
 */
static bool ctr_deep_sleep = false;
core_param(ctr_deep_sleep, ctr_deep_sleep, bool, 0644);

bool ctr_pm_sleep_is_deep(void)
{
	return ctr_deep_sleep;
}

/* ---------------------------------------------------------------------- */
/* Android wakelock suspend retry                                         */
/* ---------------------------------------------------------------------- */

/*
 * CM7's power HAL writes "mem" once when the screen turns off.  If a partial
 * wakelock is still held at that instant the platform .enter refuses with
 * -EBUSY and nobody comes back once the last lock is released.  Record the
 * request here and retry from a delayed work (polling every two seconds, no
 * busy loop).  Writing "on" to /sys/power/state (power HAL screen-on) calls
 * ctr_pm_cancel_suspend_request() so a stale request cannot suspend an awake
 * console; a completed suspend clears it on wake.
 */
static struct delayed_work ctr_suspend_retry;
static bool ctr_suspend_requested;
static DEFINE_SPINLOCK(ctr_suspend_lock);
static unsigned int ctr_suspend_gen;
static int ctr_suspend_ebusy_retries;

/* Clear the request and invalidate in-flight work from IRQ/threaded-IRQ
 * context.  cancel_delayed_work() does not wait, so this is safe even when
 * the retry work itself is currently in pm_suspend(). */
void ctr_pm_cancel_suspend_request_async(void)
{
	unsigned long flags;

	spin_lock_irqsave(&ctr_suspend_lock, flags);
	WRITE_ONCE(ctr_suspend_requested, false);
	ctr_suspend_gen++;
	ctr_suspend_ebusy_retries = 0;
	spin_unlock_irqrestore(&ctr_suspend_lock, flags);
	cancel_delayed_work(&ctr_suspend_retry);
}
EXPORT_SYMBOL_GPL(ctr_pm_cancel_suspend_request_async);

void ctr_pm_cancel_suspend_request(void)
{
	unsigned long flags;

	spin_lock_irqsave(&ctr_suspend_lock, flags);
	WRITE_ONCE(ctr_suspend_requested, false);
	ctr_suspend_gen++;
	ctr_suspend_ebusy_retries = 0;
	spin_unlock_irqrestore(&ctr_suspend_lock, flags);
	cancel_delayed_work_sync(&ctr_suspend_retry);
}
EXPORT_SYMBOL_GPL(ctr_pm_cancel_suspend_request);

/*
 * An open-lid (timeout) suspend arms the MCU shell-close edge so closing the
 * lid wakes the console.  When the screen was already off Android's lid close
 * handler has no screen-on->off transition to trigger the power HAL, so
 * schedule a retry: with the lid now shut it re-enters suspend with shell-open
 * armed, and opening the lid wakes normally.
 */
void ctr_pm_schedule_suspend_retry(void)
{
	unsigned long flags;

	spin_lock_irqsave(&ctr_suspend_lock, flags);
	WRITE_ONCE(ctr_suspend_requested, true);
	ctr_suspend_ebusy_retries = 0;
	spin_unlock_irqrestore(&ctr_suspend_lock, flags);
	schedule_delayed_work(&ctr_suspend_retry, 2 * HZ);
}
EXPORT_SYMBOL_GPL(ctr_pm_schedule_suspend_retry);

/*
 * Called before pm_suspend(): suspend_prepare() freezes userspace before the
 * platform .begin() can refuse a suspend, so letting "mem" reach it while a
 * wakelock is held freezes Android for ~0.4 s on every screen-off/retry and
 * starves input dispatch.  Record the request and let the delayed work poll
 * instead, returning true when the caller must skip pm_suspend().
 */
bool ctr_pm_defer_if_wakelock(void)
{
	unsigned long flags;
	bool defer;

	if (!pm_wakelocks_active())
		return false;

	spin_lock_irqsave(&ctr_suspend_lock, flags);
	defer = READ_ONCE(ctr_suspend_requested);
	if (!defer) {
		pr_info("ctr-pm: Android wakelock held, suspend deferred (will retry)\n");
		WRITE_ONCE(ctr_suspend_requested, true);
		ctr_suspend_ebusy_retries = 0;
	}
	spin_unlock_irqrestore(&ctr_suspend_lock, flags);
	schedule_delayed_work(&ctr_suspend_retry, 2 * HZ);
	return true;
}
EXPORT_SYMBOL_GPL(ctr_pm_defer_if_wakelock);

static void ctr_suspend_retry_work(struct work_struct *work)
{
	unsigned int gen;
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&ctr_suspend_lock, flags);
	if (!READ_ONCE(ctr_suspend_requested)) {
		spin_unlock_irqrestore(&ctr_suspend_lock, flags);
		return;
	}
	gen = ctr_suspend_gen;
	spin_unlock_irqrestore(&ctr_suspend_lock, flags);

	if (ctr_pm_defer_if_wakelock())
		return;

	while (1) {
		spin_lock_irqsave(&ctr_suspend_lock, flags);
		if (!READ_ONCE(ctr_suspend_requested) || ctr_suspend_gen != gen) {
			spin_unlock_irqrestore(&ctr_suspend_lock, flags);
			return;
		}
		spin_unlock_irqrestore(&ctr_suspend_lock, flags);

		ret = pm_suspend(PM_SUSPEND_MEM);
		if (!ret)
			return;
		if (ret != -EBUSY) {
			pr_info("ctr-pm: retried suspend refused (%d), giving up\n",
				ret);
			return;
		}

		spin_lock_irqsave(&ctr_suspend_lock, flags);
		if (!READ_ONCE(ctr_suspend_requested) || ctr_suspend_gen != gen) {
			spin_unlock_irqrestore(&ctr_suspend_lock, flags);
			return;
		}
		if (++ctr_suspend_ebusy_retries > 5) {
			WRITE_ONCE(ctr_suspend_requested, false);
			spin_unlock_irqrestore(&ctr_suspend_lock, flags);
			pr_info("ctr-pm: retried suspend -EBUSY 5 times, giving up\n");
			return;
		}
		spin_unlock_irqrestore(&ctr_suspend_lock, flags);
		msleep(2000);
	}
}

/*
 * Last pre-freeze guard: a wakelock acquired between the caller's check and
 * suspend_prepare() is refused here (NOTIFY_BAD aborts the chain before tasks
 * are frozen; kernel/power/suspend.c rolls the chain back).
 */
static int ctr_pm_notify(struct notifier_block *nb, unsigned long event,
			 void *unused)
{
	if (event == PM_SUSPEND_PREPARE && ctr_pm_defer_if_wakelock()) {
		pr_info("ctr-pm: Android wakelock held at prepare, aborting suspend\n");
		return NOTIFY_BAD;
	}
	return NOTIFY_DONE;
}

static struct notifier_block ctr_pm_nb = {
	.notifier_call = ctr_pm_notify,
	/* run before the presuspend hook and fb-wait notifiers */
	.priority = 1,
};

static void __init ctr_suspend_retry_init(void)
{
	INIT_DELAYED_WORK(&ctr_suspend_retry, ctr_suspend_retry_work);
}

/* ---------------------------------------------------------------------- */
/* CPU hotplug                                                            */
/* ---------------------------------------------------------------------- */

void ctr_pm_set_scu_base(void __iomem *scu_base)
{
	ctr_scu_base = scu_base;
}

#ifdef CONFIG_HOTPLUG_CPU
static bool ctr_cpu_parked[NR_CPUS];
static volatile int ctr_cpu_release = -1;

/*
 * Runs on a live core once the dying one has reported its death, so the
 * flag is set before any later ctr_smp_boot_secondary() for that core.
 */
int ctr_cpu_kill(unsigned int cpu)
{
	ctr_cpu_parked[cpu] = true;
	return 1;
}

/*
 * Called from ctr_smp_boot_secondary(): true if the core is parked in
 * ctr_cpu_die() (not in the boot ROM's wait loop) and has been released.
 */
bool ctr_cpu_unpark(unsigned int cpu)
{
	if (!ctr_cpu_parked[cpu])
		return false;
	ctr_cpu_parked[cpu] = false;

	/* the parked core runs with its data cache off: write to memory */
	ctr_cpu_release = cpu_logical_map(cpu);
	sync_cache_w(&ctr_cpu_release);
	arch_send_wakeup_ipi_mask(cpumask_of(cpu));
	return true;
}

void ctr_cpu_die(unsigned int cpu)
{
	unsigned int v, spurious = 0;

	if (ctr_scu_base)
		scu_power_mode(ctr_scu_base, SCU_PM_DORMANT);

	/* Clean dirty D-cache lines to memory before leaving SMP coherency
	 * and turning the D-cache off, so parked-core writes stay visible. */
	flush_cache_all();

	/* invalidate the I-cache, leave SMP coherency, turn the D-cache off */
	asm volatile(
		"mcr	p15, 0, %1, c7, c5, 0\n"
	"	mcr	p15, 0, %1, c7, c10, 4\n"
	"	mrc	p15, 0, %0, c1, c0, 1\n"
	"	bic	%0, %0, #0x20\n"
	"	mcr	p15, 0, %0, c1, c0, 1\n"
	"	mrc	p15, 0, %0, c1, c0, 0\n"
	"	bic	%0, %0, %2\n"
	"	mcr	p15, 0, %0, c1, c0, 0\n"
	  : "=&r" (v)
	  : "r" (0), "Ir" (CR_C)
	  : "cc");

	for (;;) {
		cpu_do_idle();
		if (ctr_cpu_release == cpu_logical_map(cpu))
			break;
		spurious++;
	}

	/* Discard stale D-cache lines before re-enabling CR_C and
	 * ACTLR.SMP, then DSB so the invalidate completes first. */
	asm volatile(
		"mcr	p15, 0, %1, c7, c6, 0\n"
	"	mcr	p15, 0, %1, c7, c10, 4\n"
	"	mrc	p15, 0, %0, c1, c0, 0\n"
	"	orr	%0, %0, %2\n"
	"	mcr	p15, 0, %0, c1, c0, 0\n"
	"	mrc	p15, 0, %0, c1, c0, 1\n"
	"	orr	%0, %0, #0x20\n"
	"	mcr	p15, 0, %0, c1, c0, 1\n"
	  : "=&r" (v)
	  : "r" (0), "Ir" (CR_C)
	  : "cc");

	if (ctr_scu_base)
		scu_power_mode(ctr_scu_base, SCU_PM_NORMAL);
	ctr_cpu_release = -1;
	sync_cache_w(&ctr_cpu_release);

	if (spurious)
		pr_debug("CPU%u: %u spurious wakeups while parked\n", cpu, spurious);
	/* returning makes arch_cpu_idle_dead() restart secondary_start_kernel */
}
#endif /* CONFIG_HOTPLUG_CPU */

/* ---------------------------------------------------------------------- */
/* PDN suspend                                                            */
/* ---------------------------------------------------------------------- */

#ifdef CONFIG_SUSPEND
static void __iomem *ctr_pdn;
static void __iomem *ctr_gx;
static void __iomem *ctr_gpio3;
static void __iomem *ctr_twd;
static void __iomem *ctr_gic_pending_clear;
static void __iomem *ctr_lcd;
static u32 ctr_lcd_rst_saved, ctr_lcd_signal_saved;

/*
 * LCD_deinit / LCD_init around a deep PDN sleep.  Called by the ctr_lid
 * suspend/resume callbacks, which run with IRQs enabled: ctr_i2c_write_reg()
 * sleeps.  The backlight helper must have blanked the backlights and stopped
 * the PWM before deinit, and the panel I2C power-off below must land before
 * the MCU LCD_PWR_OFF write; resume does the reverse.
 *
 * UNVERIFIED on hardware: the exact reset timing and the panel controller
 * init depend on the controller revision (0x01/0xC3/0xC7/0xE1/0x10) and on
 * boot11 having left a particular state.  We save and restore the LCD block
 * registers rather than inventing values, and only write the documented
 * "normal operation" values to the panels.  A failed I2C write is logged,
 * never fatal: a blank screen on wake is easier to diagnose than a kernel
 * that refuses to sleep because a panel did not answer.
 */
void ctr_pm_lcd_deinit(void)
{
	int i;

	if (!ctr_lcd)
		return;
	ctr_lcd_rst_saved = readl(ctr_lcd + LCD_RST);
	ctr_lcd_signal_saved = readl(ctr_lcd + LCD_SIGNAL_CNT);
	/* Power the panel controllers off over I2C *before* holding them in
	 * reset: a controller held in reset NAKs its address (the earlier
	 * order failed with EIO on every boot).  Then stop H/V sync. */
	for (i = 0; i < 2; i++) {
		int ret = ctr_i2c_write_reg(i ? CTR_I2C_LCD_BOTTOM : CTR_I2C_LCD_TOP,
					    LCD_I2C_REG_POWER, LCD_REG_POWER_OFF);
		if (ret)
			pr_warn("ctr-pm: panel %d power-off I2C write failed: %d\n",
				i, ret);
	}
	writel(ctr_lcd_signal_saved | LCD_SIGNAL_DIS, ctr_lcd + LCD_SIGNAL_CNT);
	udelay(50);
	writel(LCD_RST_ASSERT, ctr_lcd + LCD_RST);
}
EXPORT_SYMBOL_GPL(ctr_pm_lcd_deinit);

void ctr_pm_lcd_init(void)
{
	int i, ret;

	if (!ctr_lcd)
		return;
	/* libn3ds LCD_init order: release reset, route H/V sync, wait 10 ms
	 * for the panel supply and controllers to finish resetting, then the
	 * controller register init; ctr_lid's resume callback calls
	 * ctr_backlight_display_on() after this to restore the MCU rails. */
	writel(LCD_RST_RELEASE, ctr_lcd + LCD_RST);
	writel(ctr_lcd_signal_saved & ~LCD_SIGNAL_DIS,
	       ctr_lcd + LCD_SIGNAL_CNT);
	msleep(10);

	for (i = 0; i < 2; i++) {
		u8 addr = i ? CTR_I2C_LCD_BOTTOM : CTR_I2C_LCD_TOP;

		/* Controller rev is 0xC3/0xC7/0xE1/0x10/0x01 on retail
		 * hardware: write 0xFE=0xAA, status 0, display enable 0x10.
		 * 0x11=0x10/0x50=0x01 is only for a controller reporting
		 * revision 0 (dead panel), so do not overwrite image config. */
		ret = ctr_i2c_write_reg(addr, LCD_I2C_REG_RST_STATUS, 0xAA);
		if (ret) {
			pr_warn("ctr-pm: panel %d reset-status I2C write failed: %d\n",
				i, ret);
			continue;
		}
		ret = ctr_i2c_write_reg(addr, LCD_I2C_REG_STATUS, 0x00);
		if (ret)
			pr_warn("ctr-pm: panel %d status I2C write failed: %d\n",
				i, ret);
		ret = ctr_i2c_write_reg(addr, LCD_I2C_REG_POWER, LCD_REG_POWER_ON);
		if (ret)
			pr_warn("ctr-pm: panel %d power-on I2C write failed: %d\n",
				i, ret);
		pr_info("ctr-pm: panel %d re-init done\n", i);
	}
}
EXPORT_SYMBOL_GPL(ctr_pm_lcd_init);

/* registers lost when the graphics blocks are reset across PDN sleep */
static const u16 ctr_pdc_regs[] = {
	0x00, 0x04, 0x08, 0x0C, 0x10, 0x14, 0x18, 0x1C, 0x20,	/* H timing */
	0x24, 0x28, 0x2C, 0x30, 0x34, 0x38, 0x3C, 0x40, 0x44,	/* V timing */
	0x48, 0x4C, 0x5C, 0x60, 0x64,	/* polarity, border, picture */
	0x68, 0x6C, 0x70, 0x90, 0x94, 0x98, 0x9C, /* buffers, format, stride */
};

static struct {
	u32 gpu_cnt, gpu_clk, psc_vram, dma_prio0, dma_prio1;
	u32 pdc[2][ARRAY_SIZE(ctr_pdc_regs)];
	u32 pdc_cnt[2], pdc_swap[2];
	u32 lut[2][PDC_LUT_SIZE];
} ctr_gfx;

/*
 * VRAM is powered down during PDN sleep.  Keep a copy of the scanout buffers
 * the kernel knows about (the top-screen console framebuffer and the bottom
 * screen's private VRAM window) so both screens come back as they were.
 */
#define CTR_MAX_VRAM_SAVE	4
static struct {
	void __iomem *io;
	void *save;
	size_t size;
} ctr_vram[CTR_MAX_VRAM_SAVE];
static int ctr_vram_count;
static bool ctr_vram_inited;

static void ctr_vram_add(phys_addr_t start, resource_size_t size)
{
	if (ctr_vram_count == CTR_MAX_VRAM_SAVE ||
	    start < 0x18000000 || start + size > 0x18600000)
		return;
	ctr_vram[ctr_vram_count].io = ioremap_wc(start, size);
	ctr_vram[ctr_vram_count].save = vmalloc(size);
	if (!ctr_vram[ctr_vram_count].io || !ctr_vram[ctr_vram_count].save) {
		if (ctr_vram[ctr_vram_count].io)
			iounmap(ctr_vram[ctr_vram_count].io);
		vfree(ctr_vram[ctr_vram_count].save);
		pr_warn("ctr-pm: cannot keep VRAM %pa across sleep\n", &start);
		return;
	}
	ctr_vram[ctr_vram_count++].size = size;
}

static void ctr_vram_init(void)
{
	struct device_node *np;
	struct resource res;

	for_each_compatible_node(np, NULL, "simple-framebuffer")
		if (!of_address_to_resource(np, 0, &res))
			ctr_vram_add(res.start, resource_size(&res));
	for_each_compatible_node(np, NULL, "nintendo,3ds-lcd")
		if (!of_address_to_resource(np, 1, &res))
			ctr_vram_add(res.start, resource_size(&res));
	ctr_vram_inited = true;
}

static void ctr_gfx_sleep(void)
{
	int i, n;

	ctr_gfx.gpu_cnt = readl(ctr_pdn + PDN_GPU_CNT);
	ctr_gfx.gpu_clk = readl(ctr_gx + GX_GPU_CLK);
	ctr_gfx.psc_vram = readl(ctr_gx + GX_PSC_VRAM);
	ctr_gfx.dma_prio0 = readl(ctr_gx + GX_PSC_DMA_PRIO0);
	ctr_gfx.dma_prio1 = readl(ctr_gx + GX_PSC_DMA_PRIO1);

	for (n = 0; n < 2; n++) {
		void __iomem *pdc = ctr_gx + GX_PDC(n);

		for (i = 0; i < ARRAY_SIZE(ctr_pdc_regs); i++)
			ctr_gfx.pdc[n][i] = readl(pdc + ctr_pdc_regs[i]);
		ctr_gfx.pdc_cnt[n] = readl(pdc + PDC_CNT);
		ctr_gfx.pdc_swap[n] = readl(pdc + PDC_SWAP);
		writel(0, pdc + PDC_COLOR_LUT_IDX);
		for (i = 0; i < PDC_LUT_SIZE; i++)
			ctr_gfx.lut[n][i] = readl(pdc + PDC_COLOR_LUT_DATA);

		/* stop the display controller */
		writel(PDC_CNT_NO_IRQ_ALL, pdc + PDC_CNT);
		writel(PDC_SWAP_IRQ_ACK_ALL | PDC_SWAP_RST_FIFO, pdc + PDC_SWAP);
	}
	/* at least one scanline (~40 us) for the PDC DMA to stop */
	udelay(50);

	for (i = 0; i < ctr_vram_count; i++)
		memcpy_fromio(ctr_vram[i].save, ctr_vram[i].io, ctr_vram[i].size);

	/* disable the VRAM banks (required for PDN sleep) and gate the GPU clock */
	writel(ctr_gfx.psc_vram | GX_PSC_VRAM_BANK_DIS_ALL, ctr_gx + GX_PSC_VRAM);
	writel(ctr_gfx.gpu_cnt & ~PDN_GPU_CNT_CLK_EN, ctr_pdn + PDN_GPU_CNT);
}

static void ctr_gfx_wake(void)
{
	int i, n;

	/* the graphics blocks come back reset: clock on, pulse every reset */
	writel(PDN_GPU_CNT_CLK_EN, ctr_pdn + PDN_GPU_CNT);
	udelay(1);
	writel(ctr_gfx.gpu_cnt | PDN_GPU_CNT_CLK_EN | PDN_GPU_CNT_NORST_ALL,
	       ctr_pdn + PDN_GPU_CNT);

	writel(ctr_gfx.gpu_clk, ctr_gx + GX_GPU_CLK);
	writel(ctr_gfx.psc_vram & ~GX_PSC_VRAM_BANK_DIS_ALL, ctr_gx + GX_PSC_VRAM);
	writel(ctr_gfx.dma_prio0, ctr_gx + GX_PSC_DMA_PRIO0);
	writel(ctr_gfx.dma_prio1, ctr_gx + GX_PSC_DMA_PRIO1);

	for (i = 0; i < ctr_vram_count; i++)
		memcpy_toio(ctr_vram[i].io, ctr_vram[i].save, ctr_vram[i].size);
	wmb();

	for (n = 0; n < 2; n++) {
		void __iomem *pdc = ctr_gx + GX_PDC(n);

		for (i = 0; i < ARRAY_SIZE(ctr_pdc_regs); i++)
			writel(ctr_gfx.pdc[n][i], pdc + ctr_pdc_regs[i]);
		writel(0, pdc + PDC_COLOR_LUT_IDX);
		for (i = 0; i < PDC_LUT_SIZE; i++)
			writel(ctr_gfx.lut[n][i], pdc + PDC_COLOR_LUT_DATA);
		writel((ctr_gfx.pdc_swap[n] & PDC_SWAP_NEXT) | PDC_SWAP_IRQ_ACK_ALL,
		       pdc + PDC_SWAP);
		writel(ctr_gfx.pdc_cnt[n], pdc + PDC_CNT);
	}
}

/*
 * Screen-off sleep: wait in WFI until the MCU interrupt line is asserted
 * (the lid driver has masked every MCU interrupt but "shell opened").
 *
 * WFI only returns for an interrupt that reaches the CPU interface, and by
 * now every device interrupt is suspended: the MCU's GPIO interrupt may be
 * masked already if it fired during the suspend.  So the private timer runs
 * as a heartbeat (per-CPU interrupts are never suspended) and the line is
 * checked by reading the pin after every wake-up, not by its interrupt.
 */
static int ctr_pm_enter_light(void)
{
	u32 load = readl(ctr_twd + TWD_LOAD);
	u32 ctrl = readl(ctr_twd + TWD_CTRL);
	unsigned long wakeups = 0;

	writel(0, ctr_twd + TWD_CTRL);
	writel(1, ctr_twd + TWD_INTSTAT);
	writel(CTR_LIGHT_SLEEP_TICK, ctr_twd + TWD_LOAD);
	writel(CTR_LIGHT_SLEEP_TICK, ctr_twd + TWD_COUNTER);
	writel(TWD_CTRL_EN | TWD_CTRL_AUTO_RELOAD | TWD_CTRL_IRQ_EN,
	       ctr_twd + TWD_CTRL);

	while (readw(ctr_gpio3) & GPIO3_MCU_IRQ) {
		dsb();
		cpu_do_idle();
		writel(1, ctr_twd + TWD_INTSTAT);
		writel(GIC_PPI_TWD, ctr_gic_pending_clear);
		wakeups++;
	}

	/* timekeeping_resume() reprograms the clockevent; leave it as found */
	writel(0, ctr_twd + TWD_CTRL);
	writel(1, ctr_twd + TWD_INTSTAT);
	writel(GIC_PPI_TWD, ctr_gic_pending_clear);
	writel(load, ctr_twd + TWD_LOAD);
	writel(ctrl, ctr_twd + TWD_CTRL);

	pr_info("ctr-pm: woke up (screen-off sleep, MCU line after %lu heartbeats)\n",
		wakeups);
	return 0;
}

/*
 * .begin runs before devices are suspended and, crucially, before the PM core
 * offlines the secondary CPUs.  Refusing here (wakelock held, or an MCU event
 * already pending) avoids a pointless device-suspend + CPU-hotplug round trip.
 * The CPU-hotplug round trip is not free: it parks and restarts every core.
 */
static int ctr_pm_begin(suspend_state_t state)
{
	if (pm_wakelocks_active()) {
		pr_info("ctr-pm: Android wakelock held, not sleeping (will retry)\n");
		ctr_pm_defer_if_wakelock();
		return -EBUSY;
	}

	/* an MCU event (lid opened, button) is already waiting: stay up */
	if (!(readw(ctr_gpio3) & GPIO3_MCU_IRQ)) {
		pr_info("ctr-pm: MCU interrupt pending, not sleeping\n");
		WRITE_ONCE(ctr_suspend_requested, false);
		return -EBUSY;
	}
	return 0;
}

static int ctr_pm_prepare(void)
{
	/* VRAM save buffers are only needed for deep PDN sleep; set them up
	 * lazily here in sleepable context rather than at late_initcall. */
	if (ctr_deep_sleep && !ctr_vram_inited)
		ctr_vram_init();
	return 0;
}

static int ctr_pm_enter(suspend_state_t state)
{
	u32 wake_enable, wake_src, reason;

	/*
	 * SMP sleep invariant: the suspend core offlines every non-boot CPU
	 * (ctr_cpu_die parks it dormant) before calling .enter, and both entry
	 * paths below are written for the boot CPU alone - the light path
	 * reprograms CPU0's private TWD as its heartbeat and the deep path
	 * drops the SCU to dormant.  If a secondary is somehow still online,
	 * refuse rather than entering WFI/PDN sleep with it running.
	 */
	if (num_online_cpus() > 1) {
		pr_warn("ctr-pm: %u CPUs online, not sleeping\n",
			num_online_cpus());
		return -EBUSY;
	}

	/*
	 * Last-moment MCU check: an event (lid opened, button) can arrive
	 * between .begin() and .enter(); with IRQs off we can only read the
	 * line here, so stay up and let the MCU's still-pending interrupt
	 * resume userspace.
	 */
	if (!(readw(ctr_gpio3) & GPIO3_MCU_IRQ)) {
		pr_info("ctr-pm: MCU interrupt pending, not sleeping\n");
		return -EBUSY;
	}

	/*
	 * No MCU/I2C/display calls here: .enter() runs after
	 * dpm_suspend_noirq() with IRQs disabled.  ctr_lid's suspend callback
	 * has already blanked the panels (and, for deep sleep, quiesced the
	 * LCD controllers) with IRQs on.  This function is MMIO-only.
	 */
	if (!ctr_deep_sleep) {
		int ret = ctr_pm_enter_light();

		if (!ret)
			WRITE_ONCE(ctr_suspend_requested, false);
		return ret;
	}

	/* GX sleep disables the VRAM banks; PDN_CNT_VRAM_OFF is the resulting
	 * hardware status bit, so the check belongs AFTER ctr_gfx_sleep() --
	 * libn3ds' power_sleep() refuses to enter PDN when it is not set.
	 */
	ctr_gfx_sleep();
	if (!(readw(ctr_pdn + PDN_CNT) & PDN_CNT_VRAM_OFF)) {
		pr_warn("ctr-pm: PDN_CNT_VRAM_OFF still clear after GX sleep; refusing deep sleep\n");
		ctr_gfx_wake();	/* restore saved PDC/VRAM before unwinding */
		return -EBUSY;
	}

	/* clear stale wake reasons, then arm the MCU line and - only while
	 * the lid is actually closed - the shell-opened wake.  With the lid
	 * already open the shell-open input is asserted, so enabling it makes
	 * the very next PDN sleep wake immediately (reason bit 3).  Buttons,
	 * charger and RTC alarm wake through the MCU line. */
	reason = readl(ctr_pdn + PDN_WAKE_REASON);
	if (reason)
		writel(reason, ctr_pdn + PDN_WAKE_REASON);
	wake_enable = readl(ctr_pdn + PDN_WAKE_ENABLE);
	wake_src = PDN_WAKE_GPIO_3_9;
	if (ctr_lid_is_closed())
		wake_src |= PDN_WAKE_SHELL_OPENED;
	writel(wake_src, ctr_pdn + PDN_WAKE_ENABLE);

	flush_cache_all();
	if (ctr_scu_base)
		scu_power_mode(ctr_scu_base, SCU_PM_DORMANT);

	/* keep the VRAM-off status bit, assert only SLEEP */
	writew((readw(ctr_pdn + PDN_CNT) & PDN_CNT_VRAM_OFF) | PDN_CNT_SLEEP,
	       ctr_pdn + PDN_CNT);
	dsb();
	isb();
	cpu_do_idle();

	/* PDN wake: execution continues here; rejoin coherency first */
	if (ctr_scu_base)
		scu_power_mode(ctr_scu_base, SCU_PM_NORMAL);

	reason = readl(ctr_pdn + PDN_WAKE_REASON);
	if (reason)
		writel(reason, ctr_pdn + PDN_WAKE_REASON);
	writel(wake_enable, ctr_pdn + PDN_WAKE_ENABLE);

	ctr_gfx_wake();
	/* The lid resume callback restores the LCD controllers and MCU rails
	 * after this returns, with IRQs on. */
	WRITE_ONCE(ctr_suspend_requested, false);

	/*
	 * Deliver pending wake keys/lid state: the MCU interrupt controller
	 * resumes after this and reports the still-pending events to Android.
	 * The lid driver re-reads reg 0x0F and emits SW_LID in its resume.
	 */
	pr_info("ctr-pm: woke up (PDN wake reason %#x%s%s%s)\n", reason,
		(reason & PDN_WAKE_SHELL_OPENED) ? ", shell opened" : "",
		(reason & PDN_WAKE_GPIO_3_9) ? ", MCU" : "",
		reason ? "" : " (reason unavailable; unverified on hardware)");
	return 0;
}

static const struct platform_suspend_ops ctr_pm_ops = {
	.valid	= suspend_valid_only_mem,
	.begin	= ctr_pm_begin,
	.prepare = ctr_pm_prepare,
	.enter	= ctr_pm_enter,
};

static int __init ctr_pm_init(void)
{
	struct device_node *np;

	if (!of_machine_is_compatible("nintendo,3ds"))
		return 0;

	if (!ctr_scu_base) {
		np = of_find_compatible_node(NULL, NULL, "arm,arm11mp-scu");
		if (np) {
			ctr_scu_base = of_iomap(np, 0);
			of_node_put(np);
		}
	}

	ctr_pdn = ioremap(PDN_BASE, 0x400);
	ctr_gx = ioremap(GX_BASE, 0x600);
	ctr_gpio3 = ioremap(GPIO3_DATA, 2);
	ctr_twd = ioremap(TWD_BASE, 0x20);
	ctr_gic_pending_clear = ioremap(GIC_DIST_PENDING_CLEAR, 4);
	ctr_lcd = ioremap(CTR_LCD_BASE, 0x20);
	if (!ctr_pdn || !ctr_gx || !ctr_gpio3 || !ctr_twd ||
	    !ctr_gic_pending_clear || !ctr_lcd) {
		pr_err("ctr-pm: cannot map PDN/GX/GPIO/LCD registers, no sleep mode\n");
		if (ctr_pdn)
			iounmap(ctr_pdn);
		if (ctr_gx)
			iounmap(ctr_gx);
		if (ctr_gpio3)
			iounmap(ctr_gpio3);
		if (ctr_twd)
			iounmap(ctr_twd);
		if (ctr_gic_pending_clear)
			iounmap(ctr_gic_pending_clear);
		if (ctr_lcd)
			iounmap(ctr_lcd);
		ctr_pdn = NULL;
		ctr_gx = NULL;
		ctr_gpio3 = NULL;
		ctr_twd = NULL;
		ctr_gic_pending_clear = NULL;
		ctr_lcd = NULL;
		return -ENOMEM;
	}
	if (ctr_deep_sleep)
		ctr_vram_init();
	ctr_suspend_retry_init();

	if (register_pm_notifier(&ctr_pm_nb))
		pr_warn("ctr-pm: cannot register PM notifier; wakelock refusal stays in .begin\n");
	suspend_set_ops(&ctr_pm_ops);
	pr_info("ctr-pm: sleep mode ready: %s (%d VRAM buffer%s kept for deep sleep)\n",
		ctr_deep_sleep ? "deep PDN sleep (ctr_deep_sleep=0 for light fallback; WARNING: no FCRAM self-refresh, corrupts RAM)"
			       : "light screen-off sleep (ctr_deep_sleep=1 for unvalidated PDN sleep)",
		ctr_vram_count, ctr_vram_count == 1 ? "" : "s");
	return 0;
}
late_initcall(ctr_pm_init);
#endif /* CONFIG_SUSPEND */
