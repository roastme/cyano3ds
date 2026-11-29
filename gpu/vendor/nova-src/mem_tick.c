/* mem_tick.c - the real nova_mem_tick().
 *
 * The public checkout ships no mem.c: shim/nova_stubs.c used to stub this
 * symbol out as {}, which left the whole LRU residency framework in
 * texture.c (nova_tex_evict_pass / nova_tex_spill_pass / the disk-backed
 * evictability gate) call-disabled - every upload stayed resident until
 * process exit and a texture-arena OOM could only fail (the 32 MiB Angry
 * Birds run: 66 of 490 texture uploads failed OOM).
 *
 * Called once per frame from novaSwapBuffers AFTER the tex/FBO/ring/VBO
 * GCs (so deferred frees are already visible) and BEFORE the ring repoint
 * (NovaGL.c) - that ordering is part of the contract in context.h; do not
 * move the call site or this file's assumptions break. Eviction itself is
 * deferred one more frame through the tex GC (nova_tex_evict_slot ->
 * nova_tex_gc_push), which is exactly why the tick has to run after the
 * GCs.
 *
 * BALANCED policy (NOVA_MEM_BALANCED - the only mode the stubbed
 * nova_mem_mode() reports): gauge pressure with linearSpaceFree(); below
 * the low-water mark run, in the order the framework expects:
 *   1. nova_tex_spill_pass  - enqueue SD stores for cold textures that are
 *      NOT disk-backed yet, so they BECOME evictable;
 *   2. nova_tex_evict_pass  - release disk-backed cold textures until free
 *      space is back above low-water + slack.
 * Eligibility is decided entirely by texture.c's gates (disk-backed only,
 * age >= min_age, not bound to an active unit, not an FBO attachment, the
 * async store committed, backing file verified). Nothing in here widens
 * them; with no cache directory set both passes are (harmless) no-ops, so
 * a process that never opted into the cache keeps the historical
 * never-evict behaviour.
 */
#include <stdio.h>
#include "context.h"

/* Free space below this triggers a policy pass. Sized against the 32 MiB
 * arena (33,488,896 B user heap): ~4 MiB of headroom for non-texture
 * growth, well above the ~589 KiB gap in which the first upload failed. */
#define NOVA_MEM_LOW_WATER   (4u * 1024u * 1024u)
/* Pass target: climb back to low-water + slack so one pass absorbs the next
 * few big uploads instead of re-evicting every single frame. */
#define NOVA_MEM_SLACK       (2u * 1024u * 1024u)
/* Cold = no draw sampled the texture for 60 frames (~1 s at 60 Hz). */
#define NOVA_MEM_MIN_AGE     60u
/* Spill stores enqueued per pass; the store queue's own inflight cap
 * (texture.c) bounds the real work anyway. */
#define NOVA_MEM_SPILL_MAX   4

void nova_mem_tick(void)
{
	unsigned int free_bytes = linearSpaceFree();
	unsigned int want, freed;

	if (free_bytes >= NOVA_MEM_LOW_WATER)
		return;

	/* Backing first: the evict pass can only free textures that already
	 * sit on disk, so give cold un-backed ones the chance to become
	 * evictable. No-op while g_tex_cache_dir is unset (gate inside). */
	nova_tex_spill_pass(NOVA_MEM_MIN_AGE, NOVA_MEM_SPILL_MAX);

	want = (NOVA_MEM_LOW_WATER + NOVA_MEM_SLACK) - free_bytes;
	freed = nova_tex_evict_pass(want, NOVA_MEM_MIN_AGE);
	if (freed) {
		/* Exactly one line per eviction pass that actually freed something -
		 * passes that free nothing stay silent, so a busy frame under a
		 * non-evictable workload cannot flood the log. Same [NOVA] LRU evict
		 * prefix as texture.c's own (throttled) sweep log - which the
		 * default NOVAGL_SPEEDHACKS/NOVAGL_NO_DEBUG build compiles out. */
		printf("[NOVA] LRU evict: %u KB released by mem_tick (linearFree %u KB, target %u KB)\n",
		       freed / 1024, linearSpaceFree() / 1024,
		       (NOVA_MEM_LOW_WATER + NOVA_MEM_SLACK) / 1024);
	}
}
