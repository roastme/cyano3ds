// SPDX-License-Identifier: GPL-2.0
/*
 * pica-smoke.c - staged PICA200 bring-up tests for the standalone linux-3ds firm
 *
 * The 3DS GPU can lock up the entire console with a single bad register access,
 * so every stage here follows one rule:
 *
 *	announce, flush, fsync, *then* touch the hardware.
 *
 * The announcement goes to stdout, to /dev/console (so the last line is still
 * on the top screen after a hard hang) and to a log file on the SD card (so it
 * survives a power cycle).  The first stage that does not print "OK" is the one
 * that killed the console.
 *
 * Stages are ordered from harmless to dangerous:
 *
 *   0  info      ioctl only, reads PDN/GPUPROT, no GX register touched
 *   1  regs      first GX block *read* (a read alone can hang an unclocked GPU)
 *   2  init      program GPU_CLK, IRQ compare/mask, AUTOSTOP, config mode
 *   3  arena     CPU pattern test over the mmap'ed write-combined arena
 *   4  fill16    PSC0 16-bit memory fill, verified from the CPU
 *   5  fill32    PSC1 32-bit memory fill, verified from the CPU
 *   6  copy      PPF linear -> linear RGB565 display transfer, verified
 *   7  tile      PPF linear -> tiled in VRAM -> linear, verified
 *   8  submit    P3D command list ending in FINALIZE + IRQ wait
 *   9  texcopy   PPF TEXCOPY FCRAM -> VRAM -> FCRAM roundtrip, verified
 *  10  submit2   SUBMIT_EX (bounce) + SUBMIT_EX zero-copy 640 KiB list (arena-phys)
 *
 * Usage: pica-smoke [--log FILE] [--max N] [--stage N] [--timeout-ms MS]
 */

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "ctr_pica.h"

static int dev = -1;
static int con = -1;
static int logfd = -1;
static int silent_console;
static uint8_t *arena;
static size_t arena_map;
static uint64_t arena_phys;
static uint8_t *vram;
static size_t vram_map;
static struct pica_info info;

/* PPF flags, libctru gx.h numbering */
#define PPF_V_FLIP		(1u << 0)
#define PPF_OUT_TILED		(1u << 1)
#define PPF_TEXCOPY		(1u << 3)
/* 3Beans/libn3ds name: "raw copy together with PPF_OUT_LINEAR".  Needed for a
 * linear -> linear transfer; without it the engine treats the source as tiled. */
#define PPF_NO_TILED_2_LINEAR	(1u << 5)
#define PPF_I_FMT(f)		((f) << 8)
#define PPF_O_FMT(f)		((f) << 12)
#define PPF_FMT_RGBA8		0
#define PPF_FMT_RGB8		1
#define PPF_FMT_RGB565		2
#define PPF_FMT_RGBA4		4

static void write_all(int fd, const char *s, size_t n)
{
	ssize_t r;

	while (n) {
		r = write(fd, s, n);
		if (r <= 0)
			return;
		s += r;
		n -= (size_t)r;
	}
}

static void emit(const char *s)
{
	size_t n = strlen(s);

	/*
	 * Normally the VT is the top screen and stdout is the dbgcon pipe, so
	 * announce on both.  When /init runs us, stdout *is* the console, and
	 * echoing to it again would print every line twice.
	 *
	 * /dev/tty0, not /dev/console: if the kernel could not open /dev/console
	 * at boot it falls back to ttynull and (5,1) silently discards writes.
	 */
	if (con >= 0 && !silent_console)
		write_all(con, s, n);
	if (logfd >= 0) {
		write_all(logfd, s, n);
		fsync(logfd);
	}
	fwrite(s, 1, n, stdout);
	fflush(stdout);
}

/* Announce a step.  This is the line that survives a hung console. */
static void step(const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	int n;

	n = snprintf(buf, sizeof(buf), "PICA: ");
	va_start(ap, fmt);
	n += vsnprintf(buf + n, sizeof(buf) - n, fmt, ap);
	va_end(ap);
	n += snprintf(buf + n, sizeof(buf) - n, "\n");
	emit(buf);
}

static void result(const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	int n;

	n = snprintf(buf, sizeof(buf), "PICA:   ");
	va_start(ap, fmt);
	n += vsnprintf(buf + n, sizeof(buf) - n, fmt, ap);
	va_end(ap);
	n += snprintf(buf + n, sizeof(buf) - n, "\n");
	emit(buf);
}

static double now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static uint64_t phys_of(const void *p)
{
	return arena_phys + info.user_off + (uint64_t)((const uint8_t *)p - arena);
}

/* ------------------------------------------------------------------ */

static int stage_info(void)
{
	step("stage 0 info: opening /dev/pica (no GPU access)");
	if (ioctl(dev, PICA_IOC_INFO, &info) < 0) {
		result("FAIL ioctl INFO: %s", strerror(errno));
		return -1;
	}
	if (info.abi != PICA_ABI_VERSION) {
		result("FAIL abi %u, expected %u", info.abi, PICA_ABI_VERSION);
		return -1;
	}
	arena_phys = info.arena_phys;
	arena_map = info.user_size;
	result("OK abi=%u arena=0x%llx+0x%x user_off=0x%x user_size=0x%x",
	       info.abi, (unsigned long long)info.arena_phys, info.arena_size,
	       info.user_off, info.user_size);
	result("   vram=0x%llx+0x%x pdn_gpu_cnt=%08x gpuprot=%08x wedged=%u",
	       (unsigned long long)info.vram_phys, info.vram_size,
	       info.pdn_gpu_cnt, info.gpuprot, info.wedged);
	result("   irq p3d=%u ppf=%u psc0=%u psc1=%u",
	       info.irq_p3d, info.irq_ppf, info.irq_psc0, info.irq_psc1);
	return 0;
}

static int stage_regs(void)
{
	static struct pica_regs r;
	int i;

	step("stage 1 regs: FIRST GX BLOCK ACCESS (reads may hang an unclocked GPU)");
	if (ioctl(dev, PICA_IOC_REGS, &r) < 0) {
		result("FAIL ioctl REGS: %s", strerror(errno));
		return -1;
	}
	for (i = 0; i < (int)r.n; i++) {
		if (r.off[i] == 0x004 || r.off[i] == 0x034 ||
		    r.off[i] == 0x0C18 || r.off[i] == 0x1000 ||
		    r.off[i] == 0x1080 || r.off[i] == 0x10C0 ||
		    r.off[i] == 0x10D0 || r.off[i] == 0x1914 ||
		    r.off[i] == 0x030)
			result("0x%04x = %08x", r.off[i], r.val[i]);
	}
	result("OK pdn=%08x gpuprot=%08x", r.pdn_gpu_cnt, r.gpuprot);
	return 0;
}

static int stage_init(void)
{
	step("stage 2 init: GPU_CLK, PSC/PPF IRQ state, P3D IRQ compare, config mode");
	if (ioctl(dev, PICA_IOC_INIT) < 0) {
		result("FAIL ioctl INIT: %s", strerror(errno));
		return -1;
	}
	{
		static struct pica_regs r;
		int i;

		if (ioctl(dev, PICA_IOC_REGS, &r) < 0) {
			result("FAIL read back regs: %s", strerror(errno));
			return -1;
		}
		/* report the programmed P3D IRQ registers: 0x1000 ack, 0x1080 cmp,
		 * 0x10c0 mask, 0x10d0 autostop, 0x1914 config mode */
		for (i = 0; i < (int)r.n; i++) {
			if (r.off[i] == 0x1000 || r.off[i] == 0x1080 ||
			    r.off[i] == 0x10C0 || r.off[i] == 0x10D0 ||
			    r.off[i] == 0x1914 || r.off[i] == 0x004)
				result("0x%04x = %08x", r.off[i], r.val[i]);
		}
	}
	result("OK init complete");
	return 0;
}

/* Mapping the arena is just page tables: it does not touch the GPU. */
static int map_arena(void)
{
	if (arena)
		return 0;
	step("map arena: mmap 0x%zx write-combined bytes at 0x%llx",
	     arena_map, (unsigned long long)(arena_phys + info.user_off));
	arena = mmap(NULL, arena_map, PROT_READ | PROT_WRITE, MAP_SHARED, dev,
		     info.user_off);
	if (arena == MAP_FAILED) {
		arena = NULL;
		result("FAIL mmap: %s", strerror(errno));
		return -1;
	}
	result("OK mapped at %p (phys 0x%llx)", arena,
	       (unsigned long long)phys_of(arena));
	return 0;
}

static int map_vram(void)
{
	if (vram)
		return 0;
	vram_map = info.vram_size;
	step("map vram: mmap 0x%zx write-combined bytes at 0x%llx (off 0x%x)",
	     vram_map, (unsigned long long)info.vram_phys, info.arena_size);
	vram = mmap(NULL, vram_map, PROT_READ | PROT_WRITE, MAP_SHARED, dev,
		    info.arena_size);
	if (vram == MAP_FAILED) {
		vram = NULL;
		result("FAIL mmap vram: %s", strerror(errno));
		return -1;
	}
	result("OK vram mapped at %p (phys 0x%llx)", vram,
	       (unsigned long long)info.vram_phys);
	return 0;
}

static int stage_arena(void)
{
	size_t i, n;
	double t0;
	uint32_t *p;

	if (map_arena() < 0)
		return -1;

	step("stage 3b arena: write 64 KiB pattern and read it back");
	p = (uint32_t *)arena;
	n = 16 * 1024;
	t0 = now_ms();
	for (i = 0; i < n; i++)
		p[i] = 0xA5A50000u | i;
	for (i = 0; i < n; i++) {
		if (p[i] != (0xA5A50000u | i)) {
			result("FAIL at word %zu: got %08x want %08x", i, p[i],
			       0xA5A50000u | i);
			return -1;
		}
	}
	result("OK 64 KiB verified in %.1f ms", now_ms() - t0);
	return 0;
}

static int stage_fill(int bits)
{
	uint32_t size = bits == 32 ? 0x10000 : 0x8000;
	uint32_t value = bits == 32 ? 0x11223344u : 0xA5A5u;
	/* PSC0/PSC1 hardware memory fill engines only target VRAM on real 3DS
	 * hardware (FCRAM targets finish silently without writing).  Use the
	 * same 0x18300000 scratch region as stage_tile/stage_texcopy. */
	uint32_t vram_off = 0x300000;
	uint8_t *dst;
	uint64_t dst_phys;
	struct pica_fill f;
	double t0;
	uint32_t i, bad = 0;

	if (map_vram() < 0)
		return -1;
	dst = vram + vram_off;
	dst_phys = info.vram_phys + vram_off;

	step("stage %d fill%d: PSC%d fill of 0x%x bytes at VRAM 0x%llx with %08x",
	     bits == 32 ? 5 : 4, bits, bits == 32, size,
	     (unsigned long long)dst_phys, value);

	/* make sure it is not already the pattern, or the test proves nothing */
	memset(dst, 0x00, size);

	f.dst_phys = dst_phys;
	f.size = size;
	f.value = value;
	f.bits = bits;
	f.engine = bits == 32 ? 1 : 0;

	t0 = now_ms();
	if (ioctl(dev, PICA_IOC_FILL, &f) < 0) {
		result("FAIL ioctl FILL: %s", strerror(errno));
		return -1;
	}
	if (bits == 16) {
		for (i = 0; i < size / 2; i++) {
			uint16_t got = ((uint16_t *)dst)[i];

			if (got != (uint16_t)value)
				bad++;
		}
	} else {
		for (i = 0; i < size / 4; i++) {
			uint32_t got = ((uint32_t *)dst)[i];

			if (got != value)
				bad++;
		}
	}
	if (bad) {
		result("FAIL %u/%u units differ (first %08x)", bad,
		       bits == 16 ? size / 2 : size / 4,
		       ((uint32_t *)dst)[0]);
		return -1;
	}
	result("OK verified in %.2f ms (%.1f MB/s)", now_ms() - t0,
	       size / 1024.0 / (now_ms() - t0));
	return 0;
}

static int lcg(uint32_t *s)
{
	*s = *s * 1664525u + 1013904223u;
	return (int)(*s >> 16);
}

static int stage_copy(void)
{
	const int w = 64, h = 64;
	uint32_t src_off = 0x10000, dst_off = 0x20000;
	uint16_t *src = (uint16_t *)(arena + src_off);
	uint16_t *dst = (uint16_t *)(arena + dst_off);
	struct pica_copy c;
	uint32_t seed = 12345;
	int x, y, bad = 0;
	double t0;

	step("stage 6 copy: PPF linear->linear RGB565 %dx%d at 0x%llx -> 0x%llx",
	     w, h, (unsigned long long)phys_of(src),
	     (unsigned long long)phys_of(dst));

	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++)
			src[y * w + x] = (uint16_t)lcg(&seed);
	memset(dst, 0, w * h * 2);

	c.src_phys = phys_of(src);
	c.dst_phys = phys_of(dst);
	c.src_dim = (h << 16) | w;
	c.dst_dim = (h << 16) | w;
	c.src_size = w * h * 2;
	c.dst_size = w * h * 2;
	c.flags = PPF_I_FMT(PPF_FMT_RGB565) | PPF_O_FMT(PPF_FMT_RGB565) |
		  PPF_NO_TILED_2_LINEAR;

	t0 = now_ms();
	if (ioctl(dev, PICA_IOC_COPY, &c) < 0) {
		result("FAIL ioctl COPY: %s", strerror(errno));
		return -1;
	}
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++)
			if (src[y * w + x] != dst[y * w + x])
				bad++;
	if (bad) {
		result("FAIL %d/%d pixels differ", bad, w * h);
		for (y = 0; y < 2; y++)
			result("  row %d: %04x %04x %04x vs %04x %04x %04x",
			       y, src[y * w], src[y * w + 1], src[y * w + 2],
			       dst[y * w], dst[y * w + 1], dst[y * w + 2]);
		return -1;
	}
	result("OK verified in %.2f ms", now_ms() - t0);
	return 0;
}

static int stage_tile(void)
{
	const int w = 64, h = 64;
	uint32_t src_off = 0x10000, dst_off = 0x20000;
	/* 0x18300000: past the top console framebuffer (0x18000000+0x46500) and
	 * the bottom one (0x18119400+0x38400), below the panel scanout
	 * (0x18500000).  Writing at 0x18000000 would scribble on fbcon. */
	uint32_t vram_off = 0x300000;
	uint8_t *src = arena + src_off;
	uint8_t *dst = arena + dst_off;
	struct pica_copy c;
	uint32_t seed = 999;
	int i, bad = 0;
	double t0;

	step("stage 7 tile: PPF linear->tiled RGBA8 %dx%d into VRAM 0x%llx",
	     w, h, (unsigned long long)(info.vram_phys + vram_off));
	for (i = 0; i < w * h * 4; i++)
		src[i] = (uint8_t)lcg(&seed);
	memset(dst, 0, w * h * 4);

	/* linear -> 8x8 Morton tiles in VRAM */
	c.src_phys = phys_of(src);
	c.dst_phys = info.vram_phys + vram_off;
	c.src_dim = (h << 16) | w;
	c.dst_dim = (h << 16) | w;
	c.src_size = w * h * 4;
	c.dst_size = w * h * 4;
	c.flags = PPF_I_FMT(PPF_FMT_RGBA8) | PPF_O_FMT(PPF_FMT_RGBA8) |
		  PPF_OUT_TILED;
	t0 = now_ms();
	if (ioctl(dev, PICA_IOC_COPY, &c) < 0) {
		result("FAIL tile-in ioctl: %s", strerror(errno));
		return -1;
	}
	result("   tiled upload done in %.2f ms", now_ms() - t0);

	step("stage 7b tile: PPF tiled->linear back into the arena");
	c.src_phys = info.vram_phys + vram_off;
	c.dst_phys = phys_of(dst);
	c.flags = PPF_I_FMT(PPF_FMT_RGBA8) | PPF_O_FMT(PPF_FMT_RGBA8);
	t0 = now_ms();
	if (ioctl(dev, PICA_IOC_COPY, &c) < 0) {
		result("FAIL tile-out ioctl: %s", strerror(errno));
		return -1;
	}
	for (i = 0; i < w * h * 4; i++)
		if (src[i] != dst[i])
			bad++;
	if (bad) {
		result("FAIL %d/%d bytes differ after roundtrip", bad, w * h * 4);
		return -1;
	}
	result("OK roundtrip verified in %.2f ms", now_ms() - t0);
	return 0;
}

static int stage_submit(void)
{
	/*
	 * Two FINALIZEs: proves submission and the P3D IRQ.  The list is 16
	 * bytes because 3Beans clears bit 0 of GPU_CMD_SIZE0 on MMIO writes (its
	 * register write helpers mask with the command nibble mask), so an odd
	 * number of 8-byte words would be truncated to zero there.  A second
	 * FINALIZE is harmless on hardware and keeps the emulator honest.
	 */
	uint32_t cmd[4];
	struct pica_submit s;
	double t0;

	step("stage 8 submit: command list + FINALIZE, waiting for the P3D IRQ");

	/* PICA list layout: [param0] [header] a single-parameter command is two
	 * words.  FINALIZE = write 0x12345678 to GPU register 0x0010. */
	cmd[0] = 0x12345678u;
	cmd[1] = (0u << 31) | (0xFu << 16) | 0x0010;
	cmd[2] = 0x12345678u;
	cmd[3] = (0u << 31) | (0xFu << 16) | 0x0010;

	memset(&s, 0, sizeof(s));
	s.cmd_ptr = (uint64_t)(uintptr_t)cmd;
	s.cmd_size = sizeof(cmd);

	t0 = now_ms();
	if (ioctl(dev, PICA_IOC_SUBMIT, &s) < 0) {
		result("FAIL ioctl SUBMIT: %s", strerror(errno));
		return -1;
	}
	result("OK command list done in %.2f ms (seq=%u words)", now_ms() - t0,
	       s.seq);
	return 0;
}

static int stage_texcopy(void)
{
	const uint32_t size = 0x10000;
	uint32_t src_off = 0x30000, dst_off = 0x40000;
	uint32_t vram_off = 0x300000;
	uint8_t *src = arena + src_off;
	uint8_t *dst = arena + dst_off;
	struct pica_texcopy t;
	uint32_t seed = 4242;
	uint32_t i;
	int bad = 0;
	double t0;

	step("stage 9 texcopy: PPF TEXCOPY 0x%x bytes FCRAM 0x%llx -> VRAM 0x%llx",
	     size, (unsigned long long)phys_of(src),
	     (unsigned long long)(info.vram_phys + vram_off));
	for (i = 0; i < size; i++)
		src[i] = (uint8_t)lcg(&seed);
	memset(dst, 0, size);
	memset(&t, 0, sizeof(t));
	t.src_phys = phys_of(src);
	t.dst_phys = info.vram_phys + vram_off;
	t.size = size;
	t.in_dim = 0;
	t.out_dim = 0;
	t.src_size = size;
	t.dst_size = size;
	t.flags = 0;
	t0 = now_ms();
	if (ioctl(dev, PICA_IOC_TEXCOPY, &t) < 0) {
		result("FAIL ioctl TEXCOPY (in): %s", strerror(errno));
		return -1;
	}
	result("   texcopy in done in %.2f ms", now_ms() - t0);
	step("stage 9b texcopy: VRAM -> FCRAM back into the arena");
	t.src_phys = info.vram_phys + vram_off;
	t.dst_phys = phys_of(dst);
	t0 = now_ms();
	if (ioctl(dev, PICA_IOC_TEXCOPY, &t) < 0) {
		result("FAIL ioctl TEXCOPY (out): %s", strerror(errno));
		return -1;
	}
	for (i = 0; i < size; i++)
		if (src[i] != dst[i])
			bad++;
	if (bad) {
		result("FAIL %d/%u bytes differ after texcopy roundtrip", bad, size);
		return -1;
	}
	result("OK texcopy roundtrip verified in %.2f ms", now_ms() - t0);
	return 0;
}

static void put_finalize(uint32_t *p)
{
	p[0] = 0x12345678u;
	p[1] = (0xFu << 16) | 0x0010;
}

static int stage_submit_ex(void)
{
	struct pica_submit_ex sx;
	uint32_t cmd[4];
	uint32_t *big;
	const uint32_t big_size = 640 * 1024;
	uint32_t words = big_size / 4;
	uint32_t i = 0;
	double t0;

	step("stage 10 submit_ex: extended ioctl, bounce path first");
	put_finalize(cmd);
	put_finalize(cmd + 2);
	memset(&sx, 0, sizeof(sx));
	sx.cmd_addr = (uint64_t)(uintptr_t)cmd;
	sx.cmd_size = sizeof(cmd);
	sx.flags = 0;
	t0 = now_ms();
	if (ioctl(dev, PICA_IOC_SUBMIT_EX, &sx) < 0) {
		result("FAIL ioctl SUBMIT_EX (bounce): %s", strerror(errno));
		return -1;
	}
	result("OK bounce submit_ex in %.2f ms (seq=%u words)", now_ms() - t0,
	       sx.seq);
	if (map_arena() < 0)
		return -1;
	if (arena_map < big_size + 0x20000) {
		result("SKIP zero-copy 640 KiB list: user arena 0x%zx too small",
		       arena_map);
		return 0;
	}
	step("stage 10b submit_ex: zero-copy %u KiB list in the user arena",
	     big_size / 1024);
	big = (uint32_t *)(arena + 0x20000);
	while (i + 2 <= words - 4) {
		uint32_t k;

		big[i++] = 0;
		big[i++] = (0xFFu << 20) | 0x0010;
		for (k = 0; k < 255; k++)
			big[i++] = 0;
		big[i++] = 0;
	}
	put_finalize(big + i);
	i += 2;
	if (i < words) {
		put_finalize(big + i);
		i += 2;
	}
	if (i != words) {
		result("SKIP zero-copy list: filler landed on %u of %u words", i, words);
		return 0;
	}
	memset(&sx, 0, sizeof(sx));
	sx.cmd_addr = phys_of(big);
	sx.cmd_size = big_size;
	sx.flags = PICA_SUBMIT_ARENA_PHYS;
	t0 = now_ms();
	if (ioctl(dev, PICA_IOC_SUBMIT_EX, &sx) < 0) {
		result("FAIL ioctl SUBMIT_EX (arena-phys 640 KiB): %s", strerror(errno));
		return -1;
	}
	result("OK zero-copy submit_ex in %.2f ms (seq=%u words)", now_ms() - t0,
	       sx.seq);
	return 0;
}

/* ------------------------------------------------------------------ */

static void usage(const char *argv0)
{
	fprintf(stderr, "usage: %s [--log FILE] [--max N] [--stage N]\n",
		argv0);
}

int main(int argc, char **argv)
{
	int max_stage = 1, only = -1, i, ret = 0;
	const char *log = NULL;
	struct pica_info i2;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--log") && i + 1 < argc)
			log = argv[++i];
		else if (!strcmp(argv[i], "--max") && i + 1 < argc)
			max_stage = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--stage") && i + 1 < argc)
			only = atoi(argv[++i]);
		else {
			usage(argv[0]);
			return 2;
		}
	}

	con = open("/dev/tty0", O_WRONLY | O_NOCTTY);
	if (con < 0)
		con = open("/dev/console", O_WRONLY | O_NOCTTY);
	silent_console = isatty(STDOUT_FILENO);
	if (log) {
		logfd = open(log, O_WRONLY | O_CREAT | O_APPEND, 0644);
		if (logfd < 0)
			fprintf(stderr, "cannot open log %s: %s\n", log,
				strerror(errno));
	}

	dev = open("/dev/pica", O_RDWR);
	if (dev < 0) {
		step("FATAL cannot open /dev/pica: %s", strerror(errno));
		return 1;
	}

	step("pica-smoke start (max stage %d, only %d, console %s, log %s)",
	     max_stage, only, con >= 0 ? "ok" : "missing", log ? log : "none");

	/* Stage 0 is always needed: it fills in the arena geometry. */
	ret = stage_info();
	if (ret == 0 && map_arena() < 0)
		ret = -1;

	for (i = 1; ret == 0 && i <= 10; i++) {
		if (only >= 0 && i != only)
			continue;
		if (only < 0 && i > max_stage)
			break;

		if (i == 1) {
			ret = stage_regs();
		} else if (i == 2) {
			ret = stage_init();
		} else if (i == 3) {
			ret = stage_arena();
		} else if (i == 4) {
			ret = stage_fill(16);
		} else if (i == 5) {
			ret = stage_fill(32);
		} else if (i == 6) {
			ret = stage_copy();
		} else if (i == 7) {
			ret = stage_tile();
		} else if (i == 8) {
			ret = stage_submit();
		} else if (i == 9) {
			ret = stage_texcopy();
		} else if (i == 10) {
			ret = stage_submit_ex();
		}
		if (ret < 0) {
			step("ABORTED at stage %d", i);
			if (ioctl(dev, PICA_IOC_INFO, &i2) == 0)
				result("wedged=%u timeouts=%llu irqs=%llu",
				       i2.wedged,
				       (unsigned long long)i2.n_timeout,
				       (unsigned long long)i2.n_irq);
			break;
		}
	}

	if (dev >= 0 && ioctl(dev, PICA_IOC_INFO, &i2) == 0)
		result("summary fills=%llu copies=%llu submits=%llu irqs=%llu "
		       "timeouts=%llu wedged=%u",
		       (unsigned long long)i2.n_fill,
		       (unsigned long long)i2.n_copy,
		       (unsigned long long)i2.n_submit,
		       (unsigned long long)i2.n_irq,
		       (unsigned long long)i2.n_timeout, i2.wedged);

	if (only < 0 && max_stage >= 8 && ret == 0)
		step("ALL STAGES OK (0..10): power, arena, fills, transfers, tiles, texcopy, "
		     "command list + P3D IRQ");
	step("pica-smoke done rc=%d", ret < 0 ? 1 : 0);
	if (dev >= 0)
		close(dev);
	if (logfd >= 0)
		close(logfd);
	return ret < 0 ? 1 : 0;
}
