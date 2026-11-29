//
// created by efimandreev0 on 05.04.2026.
//

#include <stdio.h>
#include <stdlib.h>

#include "NovaGL.h"
#include "utils.h"

#define NOVA_VBO_STORAGE_RAW 0
#define NOVA_VBO_STORAGE_PACKED_PTC 1
#define NOVA_VBO_PTC_RAW_STRIDE 24
#define NOVA_VBO_PTC_PACKED_STRIDE 14
#define NOVA_VBO_PTC_PACK_THRESHOLD (NOVA_VBO_PTC_RAW_STRIDE * 128)

static float half_bits_to_float(uint16_t value) {
    uint32_t sign = ((uint32_t) value & 0x8000u) << 16;
    uint32_t exponent = ((uint32_t) value >> 10) & 0x1Fu;
    uint32_t mantissa = (uint32_t) value & 0x03FFu;
    uint32_t bits;

    if (exponent == 0) {
        if (mantissa == 0) {
            bits = sign;
        } else {
            exponent = 1;
            while ((mantissa & 0x0400u) == 0) {
                mantissa <<= 1;
                exponent--;
            }
            mantissa &= 0x03FFu;
            bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13);
        }
    } else if (exponent == 0x1Fu) {
        bits = sign | 0x7F800000u | (mantissa << 13);
    } else {
        bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13);
    }

    union {
        uint32_t u;
        float f;
    } conv;
    conv.u = bits;
    return conv.f;
}

static void free_vbo_storage(VBOSlot *slot) {
    if (slot->allocated && slot->data) {
        /* Deferred: this frame's queued draws may still read the block
         * (glDeleteBuffers right after a draw is common in streaming engines).
         * Freed by nova_vbo_gc_collect K frames later, like textures/rings. */
        nova_vbo_defer_free(slot->data, slot->mem_kind);
    }
    slot->data = NULL;
    slot->allocated = 0;
    slot->capacity = 0;
    slot->size = 0;
    slot->storage_kind = NOVA_VBO_STORAGE_RAW;
    slot->storage_stride = 0;
    slot->mem_kind = NOVA_VBO_MEM_LINEAR;
}

/* Throttled memory-pressure diagnostics: aggregate and print AT MOST once per
 * 60 frames, and only in debug builds (NOVAGL_NO_DEBUG strips them — the
 * printf itself is measurable, and the old unthrottled FAILED spam could eat
 * more frame time than the allocation). */
#if !(defined(NOVAGL_NO_DEBUG) && NOVAGL_NO_DEBUG)
static void vbo_log_heap_fallback(int bytes, int hard_fail) {
    static int s_last_frame = -1000000;
    static int s_falls, s_fails;
    static long long s_bytes;
    if (hard_fail) s_fails++;
    else { s_falls++; s_bytes += bytes; }
    if (g.frame_index - s_last_frame >= 60) {
        printf("[NOVA] linear exhausted: %d VBO alloc(s) (%lld KB) -> heap fallback (CPU-gather), %d hard OOM. linearFree=%u\n",
               s_falls, s_bytes / 1024, s_fails, (unsigned) linearSpaceFree());
        s_last_frame = g.frame_index;
        s_falls = s_fails = 0;
        s_bytes = 0;
    }
}
#else
#define vbo_log_heap_fallback(bytes, hard_fail) ((void) 0)
#endif

/* VBO storage allocation chain:
 *   1. linearAlloc — GPU-fetchable, zero-copy draw paths available.
 *   2. On failure: nova_emergency_reclaim() (retire GPU, collect ALL deferred
 *      frees — returns bytes and defragments), retry linearAlloc.
 *   3. Still failing: regular heap. PICA cannot fetch from it, so
 *      vbo_gpu_readable() gates every zero-copy path and such VBOs draw
 *      through the CPU-gather ring — slower, but nothing disappears.
 * The DMP driver's equivalent knob is GL_COPY_FCRAM_DMP vs NO_COPY: they too
 * treat "where the buffer lives" as a per-buffer property, not a global. */
static void vbo_storage_release_now(void *p, uint8_t kind) {
    if (kind == NOVA_VBO_MEM_HEAP) free(p);
    else linearFree(p);
}

static void *vbo_alloc_storage(int size, uint8_t *out_kind) {
    void *p = linearAlloc((size_t) size);
    if (!p) {
        nova_emergency_reclaim();
        p = linearAlloc((size_t) size);
    }
    if (p) {
        *out_kind = NOVA_VBO_MEM_LINEAR;
        return p;
    }
    p = malloc((size_t) size);
    if (p) {
        *out_kind = NOVA_VBO_MEM_HEAP;
        vbo_log_heap_fallback(size, 0);
    } else {
        vbo_log_heap_fallback(size, 1);
    }
    return p;
}

// half-float PTC packing never got turned on (this always return 0). pack code
// was dead so i droped it, unpack stay so old packed slots still readable.
// to turn on later: put a real heuristic here, glBufferData already check the flag
static int can_pack_ptc_vbo(GLsizeiptr size, const GLvoid *data, GLenum usage) {
    (void) size; (void) data; (void) usage;
    return 0;
}

int vbo_is_packed_ptc(const VBOSlot *slot) {
    return slot &&
           slot->allocated &&
           slot->data &&
           slot->storage_kind == NOVA_VBO_STORAGE_PACKED_PTC &&
           slot->storage_stride == NOVA_VBO_PTC_PACKED_STRIDE &&
           slot->size >= NOVA_VBO_PTC_RAW_STRIDE;
}

void vbo_decode_packed_ptc_vertex(const VBOSlot *slot, int vertex_index, uint8_t *out_vertex) {
    const uint8_t *src = (const uint8_t *) slot->data + vertex_index * NOVA_VBO_PTC_PACKED_STRIDE;
    uint16_t hx, hy, hz, hu, hv;
    float x, y, z, u, v;

    memcpy(&hx, src + 0, sizeof(uint16_t));
    memcpy(&hy, src + 2, sizeof(uint16_t));
    memcpy(&hz, src + 4, sizeof(uint16_t));
    memcpy(&hu, src + 6, sizeof(uint16_t));
    memcpy(&hv, src + 8, sizeof(uint16_t));

    x = half_bits_to_float(hx);
    y = half_bits_to_float(hy);
    z = half_bits_to_float(hz);
    u = half_bits_to_float(hu);
    v = half_bits_to_float(hv);

    memcpy(out_vertex + 0, &x, sizeof(float));
    memcpy(out_vertex + 4, &y, sizeof(float));
    memcpy(out_vertex + 8, &z, sizeof(float));
    memcpy(out_vertex + 12, &u, sizeof(float));
    memcpy(out_vertex + 16, &v, sizeof(float));
    memcpy(out_vertex + 20, src + 10, 4);
}

void vbo_decode_packed_ptc_span(const VBOSlot *slot, int first_vertex, int vertex_count, uint8_t *dst) {
    for (int i = 0; i < vertex_count; i++) {
        vbo_decode_packed_ptc_vertex(slot, first_vertex + i, dst + i * NOVA_VBO_PTC_RAW_STRIDE);
    }
}

void vbo_convert_slot_to_raw(VBOSlot *slot) {
    if (!vbo_is_packed_ptc(slot)) {
        return;
    }

    uint8_t new_kind = NOVA_VBO_MEM_LINEAR;
    void *decoded = vbo_alloc_storage(slot->size, &new_kind);
    if (!decoded) {
        gl_set_error(GL_OUT_OF_MEMORY);
        return;
    }

    vbo_decode_packed_ptc_span(slot, 0, slot->size / NOVA_VBO_PTC_RAW_STRIDE, (uint8_t *) decoded);
    nova_vbo_defer_free(slot->data, slot->mem_kind); /* GPU may still read the packed block */
    slot->data = decoded;
    slot->capacity = slot->size;
    slot->storage_kind = NOVA_VBO_STORAGE_RAW;
    slot->storage_stride = 0;
    slot->allocated = 1;
    slot->mem_kind = new_kind;
    if (vbo_gpu_readable(slot))
        GSPGPU_FlushDataCache(slot->data, (u32) slot->size);
}

/* Grow the dynamic VBO table (see context.h). New slots are zeroed, so every
 * `in_use`/`allocated` probe on them reads false. Doubling keeps realloc
 * count logarithmic even for MinecraftPE's 26k-buffer startup burst. */
int nova_vbo_table_ensure(int need) {
    if (need <= g.vbo_capacity) return 1;
    if (need > NOVA_VBO_HARD_MAX) return 0;
    int newcap = g.vbo_capacity > 0 ? g.vbo_capacity : 1024;
    while (newcap < need) newcap <<= 1;
    if (newcap > NOVA_VBO_HARD_MAX) newcap = NOVA_VBO_HARD_MAX;
    VBOSlot *nt = (VBOSlot *) realloc(g.vbos, (size_t) newcap * sizeof(VBOSlot));
    if (!nt) return 0;
    memset(nt + g.vbo_capacity, 0, (size_t) (newcap - g.vbo_capacity) * sizeof(VBOSlot));
    g.vbos = nt;
    g.vbo_capacity = newcap;
    return 1;
}

void glGenBuffers(GLsizei n, GLuint *buffers) {
    if (n < 0) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
    if (!buffers) return;
    for (GLsizei i = 0; i < n; i++) {
        GLuint id = 0;
        int cap = NOVA_MAX_VBOS; /* = live capacity */
        /* Scan from the hint (last handed-out id + 1) — mass creation is then
         * O(1) per name instead of the old always-from-1 O(n^2) full scan
         * (26k names used to cost ~340M probes at MinecraftPE startup). */
        int start = (g.vbo_next_hint >= 1 && g.vbo_next_hint < cap) ? g.vbo_next_hint : 1;
        for (int probe = start; probe < cap; probe++) {
            if (!g.vbos[probe].in_use) { id = (GLuint) probe; break; }
        }
        if (!id) {
            /* Wrap: reuse ids freed below the hint. */
            for (int probe = 1; probe < start; probe++) {
                if (!g.vbos[probe].in_use) { id = (GLuint) probe; break; }
            }
        }
        if (!id) {
            /* Table full — grow it (first grow allocates the initial table). */
            int old_cap = cap;
            if (nova_vbo_table_ensure(cap > 0 ? cap * 2 : 1024)) {
                id = (GLuint) (old_cap > 0 ? old_cap : 1);
                printf("[NOVA] VBO table grew to %d slots\n", g.vbo_capacity);
            }
        }
        if (!id) {
            gl_set_error(GL_OUT_OF_MEMORY);
            /* Zero the WHOLE remainder — the old `break` left buffers[i+1..]
             * uninitialized and callers read garbage names out of them. */
            for (; i < n; i++) buffers[i] = 0;
            return;
        }

        memset(&g.vbos[id], 0, sizeof(g.vbos[id]));
        g.vbos[id].in_use = 1;
        g.vbo_next_hint = (int) id + 1;
        buffers[i] = id;
    }
}

/* GLES 1.1: true only for a name returned by glGenBuffers and not since
 * deleted. NovaGL marks a slot in_use at gen time, so a reserved-but-unbound
 * name still counts as a buffer object. */
GLboolean glIsBuffer(GLuint buffer) {
    if (buffer > 0 && (int) buffer < NOVA_MAX_VBOS && g.vbos[buffer].in_use) return GL_TRUE;
    return GL_FALSE;
}

void glDeleteBuffers(GLsizei n, const GLuint *buffers) {
    if (n < 0) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
    if (!buffers) return;
    for (GLsizei i = 0; i < n; i++) {
        GLuint id = buffers[i];
        if (id > 0 && (int) id < NOVA_MAX_VBOS && g.vbos[id].in_use) {
            VBOSlot *slot = &g.vbos[id];
            free_vbo_storage(slot);
            slot->in_use = 0;
            /* Freed a low id — let glGenBuffers find it again. */
            if ((int) id < g.vbo_next_hint) g.vbo_next_hint = (int) id;

            if (g.bound_array_buffer == id) g.bound_array_buffer = 0;
            if (g.bound_element_array_buffer == id) g.bound_element_array_buffer = 0;
        }
    }
}


void glBindBuffer(GLenum target, GLuint buffer) {
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) {
        gl_set_error(GL_INVALID_ENUM); /* spec: binding unchanged */
        return;
    }
    /* GLES 1.1 / compat: binding an unused non-zero name CREATES the buffer
     * object (so glGenBuffers, glIsBuffer and glBufferData all agree, and
     * glGenBuffers can no longer hand out a name already in use here).
     * Arbitrary app-chosen names may land beyond the current table — grow it
     * (silently no-op past the hard cap; glBufferData then reports OOM). */
    if (buffer != 0 && buffer < NOVA_VBO_HARD_MAX &&
        ((int) buffer < NOVA_MAX_VBOS || nova_vbo_table_ensure((int) buffer + 1)) &&
        !g.vbos[buffer].in_use) {
        memset(&g.vbos[buffer], 0, sizeof(g.vbos[buffer]));
        g.vbos[buffer].in_use = 1;
    }
    if (target == GL_ARRAY_BUFFER) g.bound_array_buffer = buffer;
    else g.bound_element_array_buffer = buffer;
}

void glBufferData(GLenum target, GLsizeiptr size, const GLvoid *data, GLenum usage) {
    GLuint id = 0;
    if (target == GL_ARRAY_BUFFER) id = g.bound_array_buffer;
    else if (target == GL_ELEMENT_ARRAY_BUFFER) id = g.bound_element_array_buffer;
    else {
        gl_set_error(GL_INVALID_ENUM);
        return;
    }

    if (size < 0) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
    /* Spec: usage must be one of the nine STREAM/STATIC/DYNAMIC _DRAW/_READ/_COPY
     * tokens; an unknown value is GL_INVALID_ENUM. NovaGL only distinguishes
     * stream vs static, but it must still reject garbage. */
    switch (usage) {
        case GL_STREAM_DRAW: case GL_STATIC_DRAW: case GL_DYNAMIC_DRAW:
        case 0x88E1 /*STREAM_READ*/: case 0x88E2 /*STREAM_COPY*/:
        case 0x88E5 /*STATIC_READ*/: case 0x88E6 /*STATIC_COPY*/:
        case 0x88E9 /*DYNAMIC_READ*/: case 0x88EA /*DYNAMIC_COPY*/:
            break;
        default:
            gl_set_error(GL_INVALID_ENUM);
            return;
    }
    if (id == 0) {
        /* Spec: no buffer object bound to target. */
        gl_set_error(GL_INVALID_OPERATION);
        return;
    }
    if (id >= NOVA_MAX_VBOS) {
        /* Id outside NovaGL's table capacity — closest spec error. */
        gl_set_error(GL_OUT_OF_MEMORY);
        return;
    }

    VBOSlot *slot = &g.vbos[id];
    /* Spec: it is GL_INVALID_OPERATION to (re)specify data for a mapped buffer. */
    if (slot->mapped) {
        gl_set_error(GL_INVALID_OPERATION);
        return;
    }
    int pack_ptc = (target == GL_ARRAY_BUFFER) && can_pack_ptc_vbo(size, data, usage);
    int desired_kind = pack_ptc ? NOVA_VBO_STORAGE_PACKED_PTC : NOVA_VBO_STORAGE_RAW;
    int desired_stride = pack_ptc ? NOVA_VBO_PTC_PACKED_STRIDE : 0;
    int desired_bytes = pack_ptc ? ((size / NOVA_VBO_PTC_RAW_STRIDE) * NOVA_VBO_PTC_PACKED_STRIDE) : (int) size;

    if (slot->allocated &&
        (slot->storage_kind != desired_kind || slot->storage_stride != desired_stride)) {
        free_vbo_storage(slot);
    }

    int is_stream = (usage == GL_STREAM_DRAW || usage == GL_DYNAMIC_DRAW);
    int reuse_existing = slot->allocated &&
                         slot->capacity >= desired_bytes &&
                         // for STREAM/DYNAMIC dont shrink, app grow back next
                         // frame anyway and we just thrash linearAlloc
                         (is_stream || slot->capacity <= desired_bytes * 4);

    if (!reuse_existing) {
        /* Capacity quantization, two regimes:
         *  - >= 4KB: next power of two. The infinite-world chunk renderer
         *    re-tessellates a sliding window of static VBOs constantly, each
         *    time at a slightly different size; exact-size allocs shred the
         *    linear heap into unusable fragments. Pow2 makes nearby sizes land
         *    on the same capacity so the reuse path above takes over.
         *  - < 4KB: 64-byte granularity. OSG-style engines create THOUSANDS of
         *    tiny VBOs (the id counter passes 2000 in OpenMW); pow2-rounding
         *    those wasted up to ~2x per buffer (1025->2048), megabytes across
         *    the fleet, for no anti-churn benefit (small re-tessellations are
         *    cheap anyway). */
        int new_capacity;
        if (desired_bytes >= 4096) {
            int p = 4096;
            while (p < desired_bytes) p <<= 1;
            new_capacity = p;
        } else {
            new_capacity = (desired_bytes + 63) & ~63;
            if (new_capacity < 64) new_capacity = 64;
        }

        // Alloc-before-free: a mid-frame exhaustion must NOT leave the slot
        // empty (an empty VBO wedges the draw path). vbo_alloc_storage already
        // chains linear -> emergency reclaim -> linear -> HEAP, so a NULL here
        // means even the heap is gone:
        //   1. Try the chain while old_buf is still held.
        //   2. On total failure with an old_buf: release it immediately and
        //      retry the chain once (the freed block may be exactly what the
        //      allocator needs).
        //   3. Still failing: keep the previous (stale but drawable) contents,
        //      set GL_OUT_OF_MEMORY, return.
        void *old_buf = slot->data;
        uint8_t old_kind = slot->mem_kind;
        uint8_t new_kind = NOVA_VBO_MEM_LINEAR;

        void *new_buf = vbo_alloc_storage(new_capacity, &new_kind);
        if (!new_buf && old_buf) {
            vbo_storage_release_now(old_buf, old_kind);
            old_buf = NULL;
            slot->data = NULL;
            slot->allocated = 0;
            slot->capacity = 0;
            new_buf = vbo_alloc_storage(new_capacity, &new_kind);
        }
        if (!new_buf) {
            gl_set_error(GL_OUT_OF_MEMORY);
            // old_buf != NULL here means we never freed it: the VBO stays
            // drawable with stale contents. Return WITHOUT touching size.
            return;
        }

        // New alloc succeeded — release the old block DEFERRED: draws issued
        // earlier this frame may still read it (respecify-after-draw), so it
        // parks in the frame-slot GC instead of going back to the allocator now.
        if (old_buf)
            nova_vbo_defer_free(old_buf, old_kind);

        slot->data = new_buf;
        slot->capacity = new_capacity;
        slot->allocated = 1;
        slot->mem_kind = new_kind;
    }

    slot->size = size;
    slot->is_stream = is_stream;
    slot->usage = usage;
    slot->storage_kind = desired_kind;
    slot->storage_stride = (uint8_t) desired_stride;

    if (data && slot->data) {
        memcpy(slot->data, data, size);
        // flush only size, not the rounded-up capacity, else we pay double for
        // big stream VBO for no reason. Heap-backed stores are never read by
        // the GPU (CPU-gather only) — no flush needed at all.
        if (vbo_gpu_readable(slot))
            GSPGPU_FlushDataCache(slot->data, (u32) size);
    }
}

void glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const GLvoid *data) {
    GLuint id = 0;
    if (target == GL_ARRAY_BUFFER) id = g.bound_array_buffer;
    else if (target == GL_ELEMENT_ARRAY_BUFFER) id = g.bound_element_array_buffer;
    else {
        gl_set_error(GL_INVALID_ENUM);
        return;
    }

    if (offset < 0 || size < 0) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
    if (id == 0) {
        gl_set_error(GL_INVALID_OPERATION);
        return;
    }
    if (id >= NOVA_MAX_VBOS) return;
    if (size == 0 || !data) return;

    VBOSlot *slot = &g.vbos[id];
    /* Spec: GL_INVALID_OPERATION to update a currently-mapped buffer. */
    if (slot->mapped) {
        gl_set_error(GL_INVALID_OPERATION);
        return;
    }

#ifdef NOVAGL_STRICT_BUFFERSUBDATA
    /* Strict spec behaviour (opt-in): writing past the buffer's data store is
     * GL_INVALID_VALUE with no effect. The DEFAULT keeps the lenient auto-grow
     * below — several ports issue a glBufferSubData slightly past the current
     * size and rely on it extending the store rather than failing (a failed
     * sub-update would leave stale geometry). */
    if (!slot->allocated || (GLsizeiptr)(offset + size) > slot->size) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
#endif

    if (vbo_is_packed_ptc(slot)) {
        vbo_convert_slot_to_raw(slot);
        if (vbo_is_packed_ptc(slot)) {
            return;
        }
    }

    int required = offset + size;

    if (!slot->allocated || slot->capacity < required) {
        /* Growth must make progress from ANY starting point. The old seed of
         * 1 with a *3/2 integer step locked up forever: (1*3)/2 == 1, so a
         * sub-update against a VBO whose glBufferData had failed its
         * linearAlloc (capacity 0 — exactly the low-linear situation) spun
         * the render traversal for good. This WAS the floating in-game
         * renderTrav hang (RSP dump: main thread parked in this loop from
         * osg::GLBufferObject::compileBuffer). */
        int new_capacity = slot->capacity > 0 ? slot->capacity : required;

        while (new_capacity < required)
            new_capacity += new_capacity / 2 + 1;

        uint8_t new_kind = NOVA_VBO_MEM_LINEAR;
        void *new_buf = vbo_alloc_storage(new_capacity, &new_kind);
        if (!new_buf) {
            gl_set_error(GL_OUT_OF_MEMORY);
            return;
        }

        if (slot->data && slot->capacity > 0) {
            memcpy(new_buf, slot->data, (size_t) slot->capacity);
            nova_vbo_defer_free(slot->data, slot->mem_kind); /* may still be read by this frame's draws */
        }

        slot->data = new_buf;
        slot->capacity = new_capacity;
        slot->allocated = 1;
        slot->mem_kind = new_kind;
    }

    memcpy((uint8_t *) slot->data + offset, data, size);

    if (required > slot->size)
        slot->size = required;

    // flush only the range we wrote. ARM11 cache line is 32 byte so round to it.
    // streaming app call this many times a frame, full flush kill cpu on big VBO.
    // heap-backed stores skip it entirely (GPU never fetches them).
    if (vbo_gpu_readable(slot)) {
        uintptr_t start = (uintptr_t) slot->data + (uintptr_t) offset;
        uintptr_t end = start + (uintptr_t) size;
        start &= ~(uintptr_t) 31;
        end = (end + 31) & ~(uintptr_t) 31;
        GSPGPU_FlushDataCache((const void *) start, (u32) (end - start));
    }
}

void glReadBuffer(GLenum mode) {
    // one color buffer per target on PICA, so nothing to pick. warn one time,
    // some engines spam this every frame
    (void) mode;
    static int warned = 0;
    if (!warned) {
        printf("[Nova]: glReadBuffer not supported\n");
        warned = 1;
    }
}

// ---- buffer mapping ----
// every VBO live in a linearAlloc block so "map" is just give back slot->data.
// GPU read VBO past the cpu cache, so on unmap we must flush the range or GPU
// see old garbage. packed-PTC cant be mapped (wrong layout) so convert to raw first.

/* Resolve target -> bound id, distinguishing "bad target" from "nothing bound"
 * so the map entry points can raise the correct GL error. Returns the slot or
 * NULL, writing *err with the error to raise (GL_NO_ERROR if the slot is fine). */
static VBOSlot *map_resolve_slot_err(GLenum target, GLenum *err) {
    *err = GL_NO_ERROR;
    GLuint id = 0;
    if (target == GL_ARRAY_BUFFER) id = g.bound_array_buffer;
    else if (target == GL_ELEMENT_ARRAY_BUFFER) id = g.bound_element_array_buffer;
    else { *err = GL_INVALID_ENUM; return NULL; }
    if (id == 0 || id >= NOVA_MAX_VBOS) { *err = GL_INVALID_OPERATION; return NULL; }
    VBOSlot *slot = &g.vbos[id];
    if (!slot->in_use || !slot->allocated || !slot->data) { *err = GL_INVALID_OPERATION; return NULL; }
    return slot;
}

void *glMapBuffer(GLenum target, GLenum access) {
    if (access != GL_READ_ONLY && access != GL_WRITE_ONLY && access != GL_READ_WRITE) {
        gl_set_error(GL_INVALID_ENUM);
        return NULL;
    }
    GLenum err; VBOSlot *slot = map_resolve_slot_err(target, &err);
    if (!slot) { gl_set_error(err); return NULL; }
    if (slot->mapped) { gl_set_error(GL_INVALID_OPERATION); return NULL; } /* already mapped */
    if (slot->storage_kind != NOVA_VBO_STORAGE_RAW) {
        vbo_convert_slot_to_raw(slot);
    }
    slot->mapped = 1;
    return slot->data;
}

void *glMapBufferRange(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access) {
    (void) access; // INVALIDATE_/UNSYNCHRONIZED_ we just ignore, no discard buffer.
    GLenum err; VBOSlot *slot = map_resolve_slot_err(target, &err);
    if (!slot) { gl_set_error(err); return NULL; }
    if (slot->mapped) { gl_set_error(GL_INVALID_OPERATION); return NULL; }
    /* offset>=0, length>=0, and the range must fit the allocated store. Check
     * against CAPACITY (not the logical size) so ports that map a region beyond
     * the last glBufferData size — common with streaming ring buffers — still
     * get a valid pointer rather than a spurious GL_INVALID_VALUE. */
    if (offset < 0 || length < 0 || offset + length > slot->capacity) {
        gl_set_error(GL_INVALID_VALUE);
        return NULL;
    }
    if (slot->storage_kind != NOVA_VBO_STORAGE_RAW) {
        vbo_convert_slot_to_raw(slot);
    }
    slot->mapped = 1;
    return (uint8_t *) slot->data + offset;
}

GLboolean glUnmapBuffer(GLenum target) {
    GLenum err; VBOSlot *slot = map_resolve_slot_err(target, &err);
    if (!slot) { gl_set_error(err); return GL_FALSE; }
    if (!slot->mapped) { gl_set_error(GL_INVALID_OPERATION); return GL_FALSE; } /* not mapped */
    slot->mapped = 0;
    // just flush the whole buffer, we dont track the mapped range. cheap enough.
    // heap-backed stores are CPU-gathered — no flush needed.
    if (vbo_gpu_readable(slot))
        GSPGPU_FlushDataCache(slot->data, (u32) slot->size);
    return GL_TRUE;
}