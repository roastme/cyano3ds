/*
 * nova_stubs.c - the parts of NovaGL whose sources are missing from the
 * public checkout (mem.c, pvrtc.c) plus the libctru thread/event bits it
 * needs on Linux.
 */
#define _GNU_SOURCE
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <3ds.h>

/* ---- NovaGL memory-mode layer (mem.c) ---- */
int nova_mem_mode(void) { return 1; }       /* NOVA_MEM_BALANCED */
void nova_mem_reapply_mode(void) {}
/* nova_mem_tick() is no longer stubbed here: the real BALANCED LRU policy
 * lives in vendor/nova-src/mem_tick.c (auto-globbed by Makefile and
 * android/build.sh). */
int nova_mem_staging_cap = 4 * 1024 * 1024;
int nova_mem_staging_floor = 512 * 1024;
int nova_mem_staging_shrink_frames = 240;

/* PVRTC decompression lives in shim/pvrtc.c (port of the PowerVR reference
 * decoder); it used to be stubbed out here as "nothing uploads PVRTC". */

/* ---- libctru LightEvent on pthreads ---- */
struct event_impl {
	pthread_mutex_t m;
	pthread_cond_t c;
	int signaled;
	int sticky;
};

void LightEvent_Init(LightEvent *event, ResetType reset_type)
{
	struct event_impl *e;
	if (!event)
		return;
	e = calloc(1, sizeof(*e));
	pthread_mutex_init(&e->m, NULL);
	pthread_cond_init(&e->c, NULL);
	e->sticky = (reset_type == RESET_STICKY);
	e->signaled = e->sticky ? 1 : 0;
	event->state = (s32)(intptr_t)e;
}

void LightEvent_Clear(LightEvent *event)
{
	struct event_impl *e = (void *)(intptr_t)event->state;
	if (!e)
		return;
	pthread_mutex_lock(&e->m);
	e->signaled = 0;
	pthread_mutex_unlock(&e->m);
}

void LightEvent_Pulse(LightEvent *event)
{
	struct event_impl *e = (void *)(intptr_t)event->state;
	if (!e)
		return;
	pthread_mutex_lock(&e->m);
	pthread_cond_broadcast(&e->c);
	pthread_mutex_unlock(&e->m);
}

void LightEvent_Signal(LightEvent *event)
{
	struct event_impl *e = (void *)(intptr_t)event->state;
	if (!e)
		return;
	pthread_mutex_lock(&e->m);
	e->signaled = 1;
	pthread_cond_broadcast(&e->c);
	pthread_mutex_unlock(&e->m);
}

int LightEvent_TryWait(LightEvent *event)
{
	struct event_impl *e = (void *)(intptr_t)event->state;
	int got;
	if (!e)
		return 0;
	pthread_mutex_lock(&e->m);
	got = e->signaled;
	if (got && !e->sticky)
		e->signaled = 0;
	pthread_mutex_unlock(&e->m);
	return got;
}

void LightEvent_Wait(LightEvent *event)
{
	struct event_impl *e = (void *)(intptr_t)event->state;
	if (!e)
		return;
	pthread_mutex_lock(&e->m);
	while (!e->signaled)
		pthread_cond_wait(&e->c, &e->m);
	if (!e->sticky)
		e->signaled = 0;
	pthread_mutex_unlock(&e->m);
}

int LightEvent_WaitTimeout(LightEvent *event, s64 timeout_ns)
{
	struct event_impl *e = (void *)(intptr_t)event->state;
	struct timespec ts;
	int got;
	if (!e)
		return 0;
	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += timeout_ns / 1000000000ll;
	ts.tv_nsec += timeout_ns % 1000000000ll;
	if (ts.tv_nsec >= 1000000000ll) {
		ts.tv_sec++;
		ts.tv_nsec -= 1000000000ll;
	}
	pthread_mutex_lock(&e->m);
	while (!e->signaled) {
		if (pthread_cond_timedwait(&e->c, &e->m, &ts) != 0)
			break;
	}
	got = e->signaled;
	if (got && !e->sticky)
		e->signaled = 0;
	pthread_mutex_unlock(&e->m);
	return got;
}

/* ---- libctru threads on pthreads ---- */
struct thread_impl {
	pthread_t t;
	ThreadFunc entry;
	void *arg;
	int detached;
};

static void *thread_trampoline(void *p)
{
	struct thread_impl *ti = p;
	ti->entry(ti->arg);
	if (ti->detached)
		free(ti);
	return NULL;
}

Thread threadCreate(ThreadFunc entrypoint, void *arg, size_t stack_size,
		    int prio, int core_id, bool detached)
{
	struct thread_impl *ti = calloc(1, sizeof(*ti));
	pthread_attr_t attr;
	if (!ti)
		return NULL;
	ti->entry = entrypoint;
	ti->arg = arg;
	ti->detached = detached;
	pthread_attr_init(&attr);
	if (stack_size)
		pthread_attr_setstacksize(&attr, stack_size < 32 * 1024 ? 32 * 1024 : stack_size);
	if (pthread_create(&ti->t, &attr, thread_trampoline, ti) != 0) {
		free(ti);
		return NULL;
	}
	if (detached)
		pthread_detach(ti->t);
	return (Thread)ti;
}

void threadFree(Thread thread) { (void)thread; }

Result threadJoin(Thread thread, u64 timeout_ns)
{
	struct thread_impl *ti = (struct thread_impl *)thread;
	(void)timeout_ns;
	if (ti)
		pthread_join(ti->t, NULL);
	return 0;
}

/* ---- GPU hardware register access (profiling only) ---- */
Result GSPGPU_ReadHWRegs(u32 regAddr, u32 *data, u8 size)
{
	(void)regAddr;
	if (data && size)
		memset(data, 0, size);
	return 0;
}

Result GSPGPU_WriteHWRegs(u32 regAddr, const u32 *data, u8 size)
{
	(void)regAddr; (void)data; (void)size;
	return 0;
}

Result GSPGPU_WriteHWRegsWithMask(u32 regAddr, const u32 *data, u8 datasize,
				  const u32 *maskdata, u8 masksize)
{
	(void)regAddr; (void)data; (void)datasize; (void)maskdata; (void)masksize;
	return 0;
}
