/*
 * shim.c - a Linux (/dev/pica) implementation of the slice of libctru that
 * citro3d and NovaGL use.
 *
 * Everything GPU-visible lives in the driver's reserved arena (FCRAM below the
 * PICA's 0x28000000 window) or in VRAM. Virtual pointers handed to the GPU are
 * translated with osConvertVirtToPhys(); command lists are submitted with
 * PICA_IOC_SUBMIT and memory fills / display transfers with PICA_IOC_FILL and
 * PICA_IOC_COPY.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <3ds.h>
#include <3ds/gpu/gx.h>
#include <3ds/services/gspgpu.h>

#include "ctr_pica.h"

/* ------------------------------------------------------------------ */
/* device + arena                                                      */
/* ------------------------------------------------------------------ */

static int pica_fd = -1;
static struct pica_info pi;
static u8 *arena;
static u8 *arena_end;
static u64 arena_phys_base;
static u8 *vram;
static u8 *vram_end;
static u64 vram_phys_base;

/* screen framebuffers the present path transfers into (BGR8, 3 bytes/px) */
static u8 *screen_fb[2];

/* Linear heap bookkeeping. Blocks are 0x1000-aligned; the table is sorted by
 * payload address so the allocator can first-fit into the gaps. */
#define NHANDLES 8192
struct handle { void *p; size_t size; };
static struct handle handles[NHANDLES];
static int nhandles;
static u8 *heap_lo, *heap_hi;

static void shim_init(void);
static void vram_reserve(u32 phys, size_t size);

/* Lazy: the Android EGL loader dlopens the vendor library inside every process
 * that initialises EGL, including SurfaceFlinger and zygote.  Doing GPU setup
 * from a library constructor there is both wasteful and dangerous, so the
 * library only touches /dev/pica when something actually needs the GPU. */
static void shim_ensure(void)
{
	if (pica_fd < 0)
		shim_init();
}

static void fatal(const char *what)
{
	fprintf(stderr, "pica-shim: %s: %s\n", what, strerror(errno));
	abort();
}

static void shim_init(void)
{
	int i;

	pica_fd = open("/dev/pica", O_RDWR);
	if (pica_fd < 0)
		fatal("open /dev/pica");
	if (ioctl(pica_fd, PICA_IOC_INFO, &pi))
		fatal("PICA_IOC_INFO");
	/* Program GPU_CLK / VRAM banks / P3D IRQ compare + autostop and put the
	 * command processor in configuration mode.  Without this the FINALIZE
	 * value never matches, so every submission times out and wedges. */
	if (ioctl(pica_fd, PICA_IOC_INIT))
		fatal("PICA_IOC_INIT");

	arena = mmap(NULL, pi.user_size, PROT_READ | PROT_WRITE, MAP_SHARED,
		     pica_fd, pi.user_off);
	if (arena == MAP_FAILED)
		fatal("mmap arena");
	arena_end = arena + pi.user_size;
	arena_phys_base = pi.arena_phys + pi.user_off;
	heap_lo = (u8 *)(((uintptr_t)arena + 0xFFF) & ~(uintptr_t)0xFFF);
	heap_hi = (u8 *)((uintptr_t)arena_end & ~(uintptr_t)0xFFF);

	/* VRAM is mapped at libctru's virtual address (0x1F000000) so that
	 * citro3d's addrIsVRAM()/addrGetVRAMBank() helpers work unmodified. */
	vram = MAP_FAILED;
	{
		u8 *p = mmap((void *)0x1F000000, pi.vram_size, PROT_READ | PROT_WRITE,
			     MAP_SHARED | MAP_FIXED_NOREPLACE, pica_fd, pi.arena_size);
		if (p == MAP_FAILED)
			p = mmap((void *)0x1F000000, pi.vram_size, PROT_READ | PROT_WRITE,
				 MAP_SHARED | MAP_FIXED, pica_fd, pi.arena_size);
		if (p == MAP_FAILED) {
			int fd = open("/dev/mem", O_RDWR | O_SYNC);
			if (fd >= 0) {
				p = mmap((void *)0x1F000000, pi.vram_size,
					 PROT_READ | PROT_WRITE,
					 MAP_SHARED | MAP_FIXED, fd, 0x18000000);
				close(fd);
			}
		}
		if (p != MAP_FAILED)
			vram = p;
	}
	if (vram == MAP_FAILED)
		vram = NULL;
	vram_end = vram ? vram + pi.vram_size : NULL;
	vram_phys_base = pi.vram_phys;

	/* The VRAM window is shared with the firmware and the kernel.  The
	 * top-screen fbcon console is the simple-framebuffer at 0x18000000 (the
	 * firmware's own buffers run up to 0x18192000) and the ctr-lcd driver's
	 * private scanout buffers sit at 0x18500000 (512 KiB).  citro3d's
	 * vramAlloc() starts at physical 0x18000000, so without this the GPU
	 * paints its render targets straight over the live console - that is
	 * what turned the top screen into noise as soon as Angry Birds created
	 * one.  Reserve both regions before the first allocation. */
	vram_reserve(0x18000000, 0x192000);	/* fbcon console + firmware */
	vram_reserve(0x18500000, 0x80000);	/* ctr-lcd scanout buffers */
	fprintf(stderr, "pica-shim: vram phys=%08x size=%u (console+firmware and lcd reserved)\n",
		(u32)vram_phys_base, pi.vram_size);

	/* top of the linear heap is the first free handle slot */
	for (i = 0; i < NHANDLES; i++)
		handles[i].p = NULL;
	nhandles = 0;

	/* libctru exposes the shared system configuration page as a fixed
	 * virtual address (OS_SharedConfig); osGet3DSliderState() and friends are
	 * inline reads from it.  Map a zero page there so they work. */
	{
		void *sp = mmap((void *)0x1FF81000, 0x1000, PROT_READ | PROT_WRITE,
				MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
		(void)sp;
	}

	/* Two GPU-visible screen buffers the present path can transfer into. */
	screen_fb[0] = linearAlloc(400 * 240 * 4);
	screen_fb[1] = linearAlloc(400 * 240 * 4);
	if (screen_fb[0]) memset(screen_fb[0], 0, 400 * 240 * 4);
	if (screen_fb[1]) memset(screen_fb[1], 0, 400 * 240 * 4);
}

/* ------------------------------------------------------------------ */
/* phys translation + allocators                                       */
/* ------------------------------------------------------------------ */

u32 osConvertVirtToPhys(const void *vaddr)
{
	uintptr_t v = (uintptr_t)vaddr;

	shim_ensure();

	if (arena && v >= (uintptr_t)arena && v < (uintptr_t)arena_end)
		return (u32)(arena_phys_base + (v - (uintptr_t)arena));
	if (vram && v >= (uintptr_t)vram && v < (uintptr_t)vram_end)
		return (u32)(vram_phys_base + (v - (uintptr_t)vram));
	/* Already a physical/uncached address (citro3d sometimes hands us the
	 * result of a previous conversion). */
	if (v >= 0x18000000 && v < 0x30000000)
		return (u32)v;
	return 0;
}

static void handle_insert(void *p, size_t size)
{
	int i;
	if (nhandles >= NHANDLES) {
		fprintf(stderr, "pica-shim: handle table full\n");
		abort();
	}
	for (i = nhandles; i > 0 && handles[i - 1].p > p; i--)
		handles[i] = handles[i - 1];
	handles[i].p = p;
	handles[i].size = size;
	nhandles++;
}

static int handle_find(void *p)
{
	int i;
	for (i = 0; i < nhandles; i++)
		if (handles[i].p == p)
			return i;
	return -1;
}

/* First fit between 0x1000-aligned blocks. */
static void *heap_alloc(size_t size, size_t align)
{
	u8 *lo, *hi;
	int i;

	if (!size)
		return NULL;
	/* The arena is created lazily on the first libctru entry point.  A caller
	 * that reaches linearAlloc() first (citro3d's C3D_Init does, from NovaGL's
	 * nova_init) used to get NULL here, which made C3D_Init fail and silently
	 * skipped C3Di_RenderQueueInit -- no GX queue bound, no vblank callbacks,
	 * every C3D_FrameSync spinning forever. */
	shim_ensure();
	lo = heap_lo;
	hi = heap_hi;
	if (align < 0x1000)
		align = 0x1000;
	size = (size + 0xFFF) & ~(size_t)0xFFF;

	for (i = 0; i < nhandles; i++) {
		u8 *start = (u8 *)(((uintptr_t)lo + align - 1) & ~(uintptr_t)(align - 1));
		if (start + size <= (u8 *)handles[i].p)
			break;
		lo = (u8 *)handles[i].p + handles[i].size;
	}
	{
		u8 *start = (u8 *)(((uintptr_t)lo + align - 1) & ~(uintptr_t)(align - 1));
		if (start + size > hi) {
			fprintf(stderr, "pica-shim: OOM alloc %u bytes (handles=%d lo=%p hi=%p)\n",
				(unsigned)size, nhandles, (void *)lo, (void *)hi);
			return NULL;
		}
		handle_insert(start, size);
		return start;
	}
}

void *linearMemAlign(size_t size, size_t alignment)
{
	shim_ensure();
	return heap_alloc(size, alignment);
}

void *linearAlloc(size_t size)
{
	return heap_alloc(size, 0x80);
}

void linearFree(void *mem)
{
	int i;
	if (!mem)
		return;
	i = handle_find(mem);
	if (i < 0)
		return;
	memmove(&handles[i], &handles[i + 1], (nhandles - i - 1) * sizeof(handles[0]));
	nhandles--;
}

size_t linearGetSize(void *mem)
{
	int i = handle_find(mem);
	return i < 0 ? 0 : handles[i].size;
}

u32 linearSpaceFree(void)
{
	size_t used = 0;
	int i;
	for (i = 0; i < nhandles; i++)
		used += handles[i].size;
	return (u32)((heap_hi - heap_lo) - used);
}

/* VRAM allocator: one bitmap per bank, 4 KiB pages. libctru's VRAM is two
 * 3 MiB banks (A = first half, B = second half) and citro3d uses the bank an
 * address falls into to place the matching depth buffer. */
#define VRAM_PAGE 0x1000u
static u8 vram_pages[0x600000 / 0x1000 / 8];

/* Mark a physical VRAM range as in use.  Used to keep the GPU from
 * scribbling over the kernel console / firmware buffers / LCD scanout. */
static void vram_reserve(u32 phys, size_t size)
{
	size_t off, first, last, pg, npages = sizeof(vram_pages) * 8;

	if (!vram || !size || (u64)phys < vram_phys_base)
		return;
	off = (size_t)((u64)phys - vram_phys_base);
	if (off >= (size_t)pi.vram_size)
		return;
	if (off + size > (size_t)pi.vram_size)
		size = (size_t)pi.vram_size - off;
	first = off / VRAM_PAGE;
	last = (off + size + VRAM_PAGE - 1) / VRAM_PAGE;
	if (last > npages)
		last = npages;
	for (pg = first; pg < last; pg++)
		vram_pages[pg / 8] |= (1u << (pg % 8));
}

static u8 *vram_alloc_pages(size_t size, int half)
{
	size_t pages = (size + VRAM_PAGE - 1) / VRAM_PAGE;
	size_t base = half * (pi.vram_size / 2);
	size_t n = pi.vram_size / 2 / VRAM_PAGE;
	size_t i, run = 0;

	if (!pages)
		pages = 1;
	for (i = 0; i < n; i++) {
		size_t pg = base / VRAM_PAGE + i;
		if (vram_pages[pg / 8] & (1u << (pg % 8))) {
			run = 0;
			continue;
		}
		if (++run == pages) {
			size_t j;
			for (j = 0; j < pages; j++) {
				size_t q = pg - j;
				vram_pages[q / 8] |= (1u << (q % 8));
			}
			{
				static unsigned nalloc;
				u8 *p = vram + (pg - pages + 1) * VRAM_PAGE;
				memset(p, 0, pages * VRAM_PAGE);
				if (nalloc++ < 8)
					fprintf(stderr, "pica-shim: vram alloc %p phys=%08x size=%u\n",
						(void *)p, (u32)(vram_phys_base + (p - vram)), (unsigned)size);
				return p;
			}
		}
	}
	return NULL;
}

static void vram_free_pages(void *ptr, size_t size)
{
	size_t off = (u8 *)ptr - vram;
	size_t pages = (size + VRAM_PAGE - 1) / VRAM_PAGE;
	size_t i;
	for (i = 0; i < pages; i++) {
		size_t pg = off / VRAM_PAGE + i;
		vram_pages[pg / 8] &= ~(1u << (pg % 8));
	}
}

struct vhandle { void *p; size_t size; };
static struct vhandle vhandles[256];
static int nvhandles;

void *vramMemAlignAt(size_t size, size_t alignment, vramAllocPos pos)
{
	u8 *p = NULL;
	shim_ensure();
	if (!vram)
		return NULL;
	size = (size + VRAM_PAGE - 1) & ~(size_t)(VRAM_PAGE - 1);
	if (pos & VRAM_ALLOC_A)
		p = vram_alloc_pages(size, 0);
	if (!p && (pos & VRAM_ALLOC_B))
		p = vram_alloc_pages(size, 1);
	if (!p && pos == VRAM_ALLOC_ANY)
		p = vram_alloc_pages(size, 0);
	if (!p)
		return NULL;
	if (nvhandles < 256) {
		vhandles[nvhandles].p = p;
		vhandles[nvhandles].size = size;
		nvhandles++;
	}
	return p;
}

void *vramMemAlign(size_t size, size_t alignment)
{
	return vramMemAlignAt(size, alignment, VRAM_ALLOC_ANY);
}

void *vramAlloc(size_t size) { return vramMemAlign(size, 0x80); }
void *vramAllocAt(size_t size, vramAllocPos pos) { return vramMemAlignAt(size, 0x80, pos); }

size_t vramGetSize(void *mem)
{
	int i;
	for (i = 0; i < nvhandles; i++)
		if (vhandles[i].p == mem)
			return vhandles[i].size;
	return 0;
}

void vramFree(void *mem)
{
	int i;
	for (i = 0; i < nvhandles; i++) {
		if (vhandles[i].p == mem) {
			vram_free_pages(vhandles[i].p, vhandles[i].size);
			memmove(&vhandles[i], &vhandles[i + 1],
				(nvhandles - i - 1) * sizeof(vhandles[0]));
			nvhandles--;
			return;
		}
	}
}

u32 vramSpaceFree(void)
{
	size_t used = 0;
	int i;
	for (i = 0; i < nvhandles; i++)
		used += vhandles[i].size;
	return (u32)(pi.vram_size - used);
}

/* citro3d flushes the whole linear heap before submitting; on Linux the arena
 * is mapped write-combined so there is nothing to do. */
u32 __ctru_linear_heap;
u32 __ctru_linear_heap_size;

/* ------------------------------------------------------------------ */
/* time, locks, stubs                                                  */
/* ------------------------------------------------------------------ */

static u64 now_ticks(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (u64)ts.tv_sec * 268111856ull + (u64)ts.tv_nsec * 268111856ull / 1000000000ull;
}

u64 svcGetSystemTick(void) { return now_ticks(); }

u64 osGetTime(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return (u64)ts.tv_sec * 1000ull + (u64)ts.tv_nsec / 1000000ull;
}

double osTickCounterRead(const TickCounter *cnt)
{
	return (double)cnt->elapsed / 268111.856;
}

void svcBreak(u32 id) { (void)id; abort(); }

void LightLock_Init(LightLock *l) { pthread_mutex_init(&l->m, NULL); }
void LightLock_Lock(LightLock *l) { pthread_mutex_lock(&l->m); }
void LightLock_Unlock(LightLock *l) { pthread_mutex_unlock(&l->m); }
int LightLock_TryLock(LightLock *l) { return pthread_mutex_trylock(&l->m); }

Result GSPGPU_FlushDataCache(const void *adr, u32 size) { (void)adr; (void)size; return 0; }
Result svcFlushProcessDataCache(Handle process, u32 addr, u32 size)
{
	(void)process; (void)addr; (void)size;
	return 0;
}

void aptHook(aptHookCookie *cookie, aptHookFn cb, void *param)
{
	if (cookie) {
		cookie->next = NULL;
		cookie->callback = cb;
		cookie->param = param;
	}
}
void aptUnhook(aptHookCookie *cookie) { (void)cookie; }
bool aptMainLoop(void) { return true; }

/* ------------------------------------------------------------------ */
/* GPU command submission (GX_*, gxCmdQueue_*, gsp*)                   */
/* ------------------------------------------------------------------ */

static gxCmdQueue_s *boundQueue;

static void submit_command_list(u32 *buf, u32 size)
{
	struct pica_submit s;
	shim_ensure();
	memset(&s, 0, sizeof(s));
	s.cmd_ptr = (u64)(uintptr_t)buf;
	s.cmd_size = size;
	if (ioctl(pica_fd, PICA_IOC_SUBMIT, &s))
		fprintf(stderr, "pica-shim: submit %u bytes failed: %s\n", size, strerror(errno));
}

static u32 dim_w(u32 dim) { return dim & 0xFFFF; }
static u32 dim_h(u32 dim) { return dim >> 16; }

static int do_fill(const u32 *c)
{
	struct pica_fill f;
	shim_ensure();
	u32 dst = (u32)osConvertVirtToPhys((void *)(uintptr_t)c[1]);
	u32 end = (u32)osConvertVirtToPhys((void *)(uintptr_t)c[3]);
	unsigned bits;

	switch ((c[7] >> 8) & 0x3) {
	case 0: bits = 16; break;
	case 1: bits = 24; break;
	default: bits = 32; break;
	}
	if (!dst || end <= dst)
		return -1;
	memset(&f, 0, sizeof(f));
	f.dst_phys = dst;
	f.size = end - dst;
	f.value = c[2];
	f.bits = bits;
	f.engine = 0;
	if (ioctl(pica_fd, PICA_IOC_FILL, &f)) {
		fprintf(stderr, "pica-shim: fill 0x%x+0x%x failed: %s\n", dst, end - dst, strerror(errno));
		return -1;
	}
	/* second buffer (depth clear) */
	if (c[4]) {
		dst = (u32)osConvertVirtToPhys((void *)(uintptr_t)c[4]);
		end = (u32)osConvertVirtToPhys((void *)(uintptr_t)c[6]);
		if (dst && end > dst) {
			memset(&f, 0, sizeof(f));
			f.dst_phys = dst;
			f.size = end - dst;
			f.value = c[5];
			switch ((c[7] >> 24) & 0x3) {
			case 0: f.bits = 16; break;
			case 1: f.bits = 24; break;
			default: f.bits = 32; break;
			}
			f.engine = 1;
			if (ioctl(pica_fd, PICA_IOC_FILL, &f))
				fprintf(stderr, "pica-shim: depth fill failed\n");
		}
	}
	return 0;
}

static int do_copy(const u32 *c)
{
	struct pica_copy p;
	shim_ensure();
	u32 src = (u32)osConvertVirtToPhys((void *)(uintptr_t)c[1]);
	u32 dst = (u32)osConvertVirtToPhys((void *)(uintptr_t)c[2]);
	u32 indim = c[3], outdim = c[4];
	u32 src_bytes = dim_w(indim) * dim_h(indim) * 4;
	u32 dst_bytes = dim_w(outdim) * dim_h(outdim) * 4;

	if (!src || !dst)
		return -1;
	memset(&p, 0, sizeof(p));
	p.src_phys = src;
	p.dst_phys = dst;
	p.src_dim = indim;
	p.dst_dim = outdim;
	p.src_size = src_bytes;
	p.dst_size = dst_bytes;
	p.flags = c[5];
	if (ioctl(pica_fd, PICA_IOC_COPY, &p)) {
		fprintf(stderr, "pica-shim: display transfer 0x%x->0x%x failed: %s\n",
			src, dst, strerror(errno));
		return -1;
	}
	return 0;
}

static void exec_entry(const u32 *c)
{
	static unsigned cmdlists;

	if ((c[0] & 0xFF) == 0x01 && (cmdlists < 4 || (cmdlists % 100) == 0))
		fprintf(stderr, "pica-shim: cmdlist #%u buf=%08x size=%u flags=%08x\n",
			cmdlists, c[1], c[2], c[3]);
	switch (c[0] & 0xFF) {
	case 0x00: /* request DMA - not used by citro3d/NovaGL */
		fprintf(stderr, "pica-shim: GX DMA request ignored\n");
		break;
	case 0x01:
		cmdlists++;
		submit_command_list((u32 *)(uintptr_t)c[1], c[2]);
		break;
	case 0x02:
		do_fill(c);
		break;
	case 0x03:
		do_copy(c);
		break;
	case 0x04: /* texture copy: linear <-> tiled DMA */
		do_copy(c);
		break;
	case 0x05:
		break;
	default:
		break;
	}
}

Result gspSubmitGxCommand(const u32 gxCommand[0x8])
{
	exec_entry(gxCommand);
	return 0;
}

void GX_BindQueue(gxCmdQueue_s *queue) { boundQueue = queue; }

static Result submitGxCommand(u32 gxCommand[0x8])
{
	if (boundQueue) {
		gxCmdQueueAdd(boundQueue, (const gxCmdEntry_s *)gxCommand);
		return 0;
	}
	return gspSubmitGxCommand(gxCommand);
}

Result GX_ProcessCommandList(u32 *buf0a, u32 buf0s, u8 flags)
{
	u32 c[8] = { 0x01000100 | 0x01, (u32)(uintptr_t)buf0a, buf0s, flags & 1, 0, 0, 0, (flags >> 1) & 1 };
	return submitGxCommand(c);
}

Result GX_MemoryFill(u32 *buf0a, u32 buf0v, u32 *buf0e, u16 control0,
		     u32 *buf1a, u32 buf1v, u32 *buf1e, u16 control1)
{
	u32 c[8] = { 0x01000100 | 0x02, (u32)(uintptr_t)buf0a, buf0v, (u32)(uintptr_t)buf0e,
		     (u32)(uintptr_t)buf1a, buf1v, (u32)(uintptr_t)buf1e,
		     (u32)control0 | ((u32)control1 << 16) };
	return submitGxCommand(c);
}

Result GX_DisplayTransfer(u32 *inadr, u32 indim, u32 *outadr, u32 outdim, u32 flags)
{
	u32 c[8] = { 0x01000100 | 0x03, (u32)(uintptr_t)inadr, (u32)(uintptr_t)outadr,
		     indim, outdim, flags, 0, 0 };
	return submitGxCommand(c);
}

Result GX_TextureCopy(u32 *inadr, u32 indim, u32 *outadr, u32 outdim, u32 size, u32 flags)
{
	u32 c[8] = { 0x01000100 | 0x04, (u32)(uintptr_t)inadr, (u32)(uintptr_t)outadr,
		     size, indim, outdim, flags, 0 };
	return submitGxCommand(c);
}

Result GX_FlushCacheRegions(u32 *buf0a, u32 buf0s, u32 *buf1a, u32 buf1s,
			    u32 *buf2a, u32 buf2s)
{
	u32 c[8] = { 0x00000100 | 0x05, (u32)(uintptr_t)buf0a, buf0s,
		     (u32)(uintptr_t)buf1a, buf1s, (u32)(uintptr_t)buf2a, buf2s, 0 };
	return submitGxCommand(c);
}

/* Command queue: submissions are synchronous, so Run drains the queue and
 * calls the completion callback immediately. */
static gxCmdQueue_s *curQueue;
static bool queueActive;

void gxCmdQueueClear(gxCmdQueue_s *queue)
{
	if (!queue)
		return;
	queue->numEntries = queue->curEntry = queue->lastEntry = 0;
}

void gxCmdQueueAdd(gxCmdQueue_s *queue, const gxCmdEntry_s *entry)
{
	if (!queue)
		return;
	if (queue->numEntries >= queue->maxEntries) {
		fprintf(stderr, "pica-shim: GX queue overflow (%u)\n", queue->numEntries);
		abort();
	}
	memcpy(&queue->entries[queue->numEntries], entry, sizeof(gxCmdEntry_s));
	queue->numEntries++;
	if (queue == curQueue && queueActive)
		gxCmdQueueRun(queue);
}

void gxCmdQueueRun(gxCmdQueue_s *queue)
{
	if (!queue || queueActive)
		return;
	curQueue = queue;
	queueActive = true;
	while (queue->curEntry < queue->numEntries) {
		gxCmdEntry_s *e = &queue->entries[queue->curEntry++];
		exec_entry(e->data);
		queue->lastEntry = queue->curEntry;
	}
	queueActive = false;
	if (queue->callback)
		queue->callback(queue);
}

void gxCmdQueueStop(gxCmdQueue_s *queue)
{
	(void)queue;
	curQueue = NULL;
	queueActive = false;
}

bool gxCmdQueueWait(gxCmdQueue_s *queue, s64 timeout)
{
	(void)queue; (void)timeout;
	return true;
}

/* A 60 Hz "vblank" timer drives the GSP event callbacks and the waiters, so
 * citro3d's frame sync and NovaGL's swap pacing have something to wait for. */
static pthread_mutex_t vb_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t vb_cond = PTHREAD_COND_INITIALIZER;
static unsigned vb_count;
static ThreadFunc vb_cb[2];
static void *vb_data[2];
static pthread_once_t vb_once = PTHREAD_ONCE_INIT;

/* One vblank tick: count it, wake the waiters, then run the GSP callbacks.
 * Also used as the synchronous fallback when the timer thread could not be
 * created (Android/bionic takes it from here if pthread_create fails). */
static void vblank_tick(void)
{
	ThreadFunc cb0, cb1;
	void *d0, *d1;
	unsigned count;

	pthread_mutex_lock(&vb_lock);
	vb_count++;
	count = vb_count;
	cb0 = vb_cb[0]; d0 = vb_data[0];
	cb1 = vb_cb[1]; d1 = vb_data[1];
	/* Run the GSP vblank callbacks BEFORE waking the waiters.  citro3d bumps
	 * its frameCounter in these callbacks and C3D_FrameSync tests that counter
	 * right after gspWaitForAnyEvent() returns; broadcasting first let the woken
	 * thread observe the STALE counter, so it missed the vblank and had to wait
	 * for the next one — the reason C3D_FrameSync carried a "++iters < 4" cap
	 * that let it never wedge.  The callbacks only touch counters, so running
	 * them under vb_lock cannot re-enter the shim. */
	if (cb0) cb0(d0);
	if (cb1) cb1(d1);
	pthread_cond_broadcast(&vb_cond);
	pthread_mutex_unlock(&vb_lock);
	if (count <= 10)
		fprintf(stderr, "pica-shim: tick %u cb0=%p cb1=%p\n", count, (void*)cb0, (void*)cb1);
}

static int vb_thread_ok = -1;	/* -1: not tried, 0: no thread, 1: running */

static void *vblank_thread(void *arg)
{
	struct timespec next, now, rel;
	(void)arg;
	fprintf(stderr, "pica-shim: vblank thread running (pid %d tid %d)\n",
		(int)getpid(), (int)syscall(SYS_gettid));
	clock_gettime(CLOCK_MONOTONIC, &next);
	for (;;) {
		next.tv_nsec += 16666667;
		while (next.tv_nsec >= 1000000000) {
			next.tv_nsec -= 1000000000;
			next.tv_sec++;
		}
		/* Relative sleep, not clock_nanosleep(TIMER_ABSTIME): bionic's
		 * clock_nanosleep ignores TIMER_ABSTIME and would turn the absolute
		 * deadline (~uptime) into a ~1000 s relative sleep, which wedges
		 * citro3d's C3D_FrameSync forever. */
		clock_gettime(CLOCK_MONOTONIC, &now);
		rel.tv_sec = next.tv_sec - now.tv_sec;
		rel.tv_nsec = next.tv_nsec - now.tv_nsec;
		if (rel.tv_nsec < 0) {
			rel.tv_nsec += 1000000000;
			rel.tv_sec--;
		}
		if (rel.tv_sec < 0)
			rel.tv_sec = rel.tv_nsec = 0;
		nanosleep(&rel, NULL);
		vblank_tick();
		if (vb_count <= 5 || (vb_count % 300) == 0)
			fprintf(stderr, "pica-shim: vblank tick %u\n", vb_count);
	}
	return NULL;
}

static void vblank_start(void)
{
	pthread_t t;
	int rc = pthread_create(&t, NULL, vblank_thread, NULL);
	vb_thread_ok = (rc == 0);
	fprintf(stderr, "pica-shim: vblank thread create rc=%d\n", rc);
}

void gspSetEventCallback(GSPGPU_Event id, ThreadFunc cb, void *data, bool oneShot)
{
	(void)oneShot;
	shim_ensure();
	pthread_once(&vb_once, vblank_start);
	if (id == GSPGPU_EVENT_VBlank0 || id == GSPGPU_EVENT_VBlank1) {
		int i = (id == GSPGPU_EVENT_VBlank0) ? 0 : 1;
		pthread_mutex_lock(&vb_lock);
		vb_cb[i] = cb;
		vb_data[i] = data;
		pthread_mutex_unlock(&vb_lock);
	}
}

void gspWaitForEvent(GSPGPU_Event id, bool nextEvent)
{
	static unsigned calls;
	unsigned target;
	(void)nextEvent;
	if (id != GSPGPU_EVENT_VBlank0 && id != GSPGPU_EVENT_VBlank1)
		return;
	pthread_once(&vb_once, vblank_start);
	if (vb_thread_ok == 0) {
		/* No timer thread (bionic refused the create): synthesise the tick so
		 * citro3d's frame sync still makes progress instead of wedging. */
		vblank_tick();
		return;
	}
	if (calls++ < 8)
		fprintf(stderr, "pica-shim: wait vblank #%u (count %u)\n", calls, vb_count);
	pthread_mutex_lock(&vb_lock);
	target = vb_count + 1;
	while (vb_count < target)
		pthread_cond_wait(&vb_cond, &vb_lock);
	pthread_mutex_unlock(&vb_lock);
	if (calls <= 8)
		fprintf(stderr, "pica-shim: wait vblank #%u done (count %u)\n", calls, vb_count);
}

GSPGPU_Event gspWaitForAnyEvent(void)
{
	gspWaitForEvent(GSPGPU_EVENT_VBlank0, true);
	return GSPGPU_EVENT_VBlank0;
}

/* ------------------------------------------------------------------ */
/* gfx / input stubs (the Android EGL layer supplies the real thing)   */
/* ------------------------------------------------------------------ */

static u8 *screen_fb[2];
static GSPGPU_FramebufferFormat savedFmt = GSP_BGR8_OES;

void gfxInitDefault(void) {}
void gfxExit(void) {}
void gfxSet3D(bool enable) { (void)enable; }
void gfxSetScreenFormat(gfxScreen_t screen, GSPGPU_FramebufferFormat format)
{
	(void)screen;
	savedFmt = format;
}
GSPGPU_FramebufferFormat gfxGetScreenFormat(gfxScreen_t screen)
{
	(void)screen;
	return savedFmt;
}
u8 *gfxGetFramebuffer(gfxScreen_t screen, gfx3dSide_t side, u16 *width, u16 *height)
{
	(void)side;
	/* Match libctru: both framebuffers are stored 240 px wide.  The top
	 * screen is 240x400 in memory (the panel shows it 400x240), the bottom
	 * 240x320.  The old 400x240/320x240 answer described the visible screen,
	 * not the buffer, and was wrong for any caller that trusts w/h. */
	if (width)
		*width = 240;
	if (height)
		*height = (screen == GFX_TOP) ? 400 : 320;
	if (screen == GFX_TOP)
		return screen_fb[0];
	return screen_fb[1];
}
void gfxScreenSwapBuffers(gfxScreen_t scr, bool hasStereo) { (void)scr; (void)hasStereo; }
void gfxFlushBuffers(void) {}
void gfxConfigScreen(gfxScreen_t scr, bool enable3D) { (void)scr; (void)enable3D; }
void gfxSwapBuffers(void) {}

void hidScanInput(void) {}
u32 hidKeysHeld(void) { return 0; }
u32 hidKeysDown(void) { return 0; }
u32 hidKeysUp(void) { return 0; }
void hidTouchRead(touchPosition *pos) { if (pos) memset(pos, 0, sizeof(*pos)); }
void hidCircleRead(circlePosition *pos) { if (pos) memset(pos, 0, sizeof(*pos)); }
void hidCstickRead(circlePosition *pos) { if (pos) memset(pos, 0, sizeof(*pos)); }
