/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * ctr_pica.h - UAPI for the Nintendo 3DS PICA200 bring-up driver (/dev/pica)
 *
 * Shared verbatim between the kernel driver and the pica-smoke userspace
 * tool, so the struct layouts cannot drift.
 */
#ifndef _LINUX_CTR_PICA_H
#define _LINUX_CTR_PICA_H

#include <linux/types.h>
#include <linux/ioctl.h>

#define PICA_ABI_VERSION	2

struct pica_info {
	__u32	abi;
	__u32	cmdbuf_size;	/* kernel command bounce buffer at arena start */
	__u64	arena_phys;	/* physical base of the GPU arena */
	__u32	arena_size;	/* total arena size */
	__u32	user_off;	/* arena offset userspace may mmap (>= cmdbuf_size) */
	__u32	user_size;	/* bytes userspace may mmap */
	__u32	vram_size;
	__u64	vram_phys;
	__u32	gpu_phys;
	__u32	pdn_gpu_cnt;
	__u32	gpuprot;
	__u32	wedged;
	__u32	irq_p3d;
	__u32	irq_ppf;
	__u32	irq_psc0;
	__u32	irq_psc1;
	__u32	pad;
	__u64	n_fill;
	__u64	n_copy;
	__u64	n_submit;
	__u64	n_irq;
	__u64	n_timeout;
};

/* Memory fill: addresses are physical, both must be 16-byte aligned. */
struct pica_fill {
	__u64	dst_phys;
	__u32	size;
	__u32	value;
	__u32	bits;		/* 16, 24 or 32 */
	__u32	engine;		/* 0 = PSC0, 1 = PSC1 */
};

/* Display transfer (PPF). dims are (height << 16) | width, libctru style. */
struct pica_copy {
	__u64	src_phys;
	__u64	dst_phys;
	__u32	src_dim;
	__u32	dst_dim;
	__u32	src_size;	/* bytes the GPU may read from src_phys */
	__u32	dst_size;	/* bytes the GPU may write at dst_phys */
	__u32	flags;		/* PPF_* flags (libctru gx.h numbering) */
	__u32	pad;
};

/* Raw P3D command list submission. The kernel appends FINALIZE if missing. */
struct pica_submit {
	__u64	cmd_ptr;	/* userspace pointer to the command words */
	__u32	cmd_size;	/* bytes, multiple of 8 */
	__u32	seq;		/* out: words submitted including FINALIZE */
};

/* Texture copy (PPF TEXCOPY mode). Addresses are physical, 16-byte aligned. */
struct pica_texcopy {
	__u64	src_phys;
	__u64	dst_phys;
	__u32	size;		/* total bytes to transfer */
	__u32	in_dim;		/* GX_PPF_TC_INDIM: (gap << 16) | width (16-byte units, 0 = linear) */
	__u32	out_dim;	/* GX_PPF_TC_OUTDIM: (gap << 16) | width (16-byte units, 0 = linear) */
	__u32	src_size;	/* bytes GPU may read from src_phys (0 => size) */
	__u32	dst_size;	/* bytes GPU may write at dst_phys (0 => size) */
	__u32	flags;		/* extra PPF flags; kernel forces PPF_TEXCOPY (BIT(3)) */
};

#define PICA_SUBMIT_ARENA_PHYS	(1U << 0)
struct pica_submit_ex {
	__u64	cmd_addr;
	__u32	cmd_size;
	__u32	flags;
	__u32	seq;
	__u32	pad;
};

/* Register snapshot; offsets are relative to 0x10400000. */
#define PICA_REGS_MAX	64

struct pica_regs {
	__u32	n;
	__u32	off[PICA_REGS_MAX];
	__u32	val[PICA_REGS_MAX];
	__u32	pdn_gpu_cnt;
	__u32	gpuprot;
};

#define PICA_IOC_MAGIC		'P'

#define PICA_IOC_INFO		_IOR(PICA_IOC_MAGIC, 0x01, struct pica_info)
#define PICA_IOC_REGS		_IOR(PICA_IOC_MAGIC, 0x02, struct pica_regs)
#define PICA_IOC_FILL		_IOW(PICA_IOC_MAGIC, 0x03, struct pica_fill)
#define PICA_IOC_COPY		_IOW(PICA_IOC_MAGIC, 0x04, struct pica_copy)
#define PICA_IOC_SUBMIT		_IOWR(PICA_IOC_MAGIC, 0x05, struct pica_submit)
#define PICA_IOC_ACK		_IO(PICA_IOC_MAGIC, 0x06)
/* Program GPU_CLK / VRAM banks / PPF+PSC IRQ state / P3D IRQ compare. */
#define PICA_IOC_INIT		_IO(PICA_IOC_MAGIC, 0x07)
#define PICA_IOC_TEXCOPY	_IOW(PICA_IOC_MAGIC, 0x08, struct pica_texcopy)
#define PICA_IOC_SUBMIT_EX	_IOWR(PICA_IOC_MAGIC, 0x09, struct pica_submit_ex)

#endif /* _LINUX_CTR_PICA_H */
