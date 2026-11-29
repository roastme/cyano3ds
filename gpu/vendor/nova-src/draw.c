//
// created by efimandreev0 on 05.04.2026.
//

#include "NovaGL.h"
#include "utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// === [DIAG] dump first N draw calls to stdout to compare against expected geometry ===
// Set NOVA_DIAG_DRAW_LIMIT=N (compile-time) to re-enable; off by default because
// even the dedup compare on every glDraw* call is measurable on 268 MHz ARM11,
// and the printf path through Citra's stdout is brutal.
#ifndef NOVA_DIAG_DRAW_LIMIT
#define NOVA_DIAG_DRAW_LIMIT 0
#endif

#if NOVA_DIAG_DRAW_LIMIT > 0
static int s_diag_draw_count = 0;

static const uint8_t *diag_resolve_attr_base(const void *raw_pointer, GLuint vbo_id) {
    if (vbo_id == 0) {
        return (const uint8_t *)raw_pointer;
    }
    if (vbo_id >= NOVA_MAX_VBOS) return NULL;
    VBOSlot *slot = &g.vbos[vbo_id];
    if (!slot->allocated || !slot->data) return NULL;
    // packed PTC case is hard to inline; warn and bail.
    if (vbo_is_packed_ptc(slot)) return NULL;
    return (const uint8_t *)slot->data + (uintptr_t)raw_pointer;
}

static void diag_read_attr_floats(const void *raw_pointer, GLuint vbo_id, GLsizei stride,
                                  GLint size, GLenum type, int vertex_idx, float out[4]) {
    out[0] = out[1] = out[2] = out[3] = 0.0f;
    const uint8_t *base = diag_resolve_attr_base(raw_pointer, vbo_id);
    if (!base) return;
    int eff_stride = stride;
    if (eff_stride == 0) {
        int comp_size = (type == GL_FLOAT) ? 4 : (type == GL_SHORT || type == GL_UNSIGNED_SHORT) ? 2 : 1;
        eff_stride = size * comp_size;
    }
    const uint8_t *p = base + (size_t)vertex_idx * (size_t)eff_stride;
    for (int c = 0; c < size && c < 4; c++) {
        if (type == GL_FLOAT) {
            float v;
            memcpy(&v, p + c * 4, sizeof(float));
            out[c] = v;
        } else if (type == GL_SHORT) {
            short v;
            memcpy(&v, p + c * 2, sizeof(short));
            out[c] = (float)v;
        } else if (type == GL_UNSIGNED_SHORT) {
            unsigned short v;
            memcpy(&v, p + c * 2, sizeof(unsigned short));
            out[c] = (float)v;
        } else if (type == GL_UNSIGNED_BYTE) {
            out[c] = (float)p[c];
        }
    }
}

static void diag_log_matrix(const char *tag, const C3D_Mtx *m) {
    if (!m) return;
    printf("[NovaDiag]   %s row0=(%.4f %.4f %.4f %.4f)\n", tag, m->r[0].x, m->r[0].y, m->r[0].z, m->r[0].w);
    printf("[NovaDiag]   %s row1=(%.4f %.4f %.4f %.4f)\n", tag, m->r[1].x, m->r[1].y, m->r[1].z, m->r[1].w);
    printf("[NovaDiag]   %s row2=(%.4f %.4f %.4f %.4f)\n", tag, m->r[2].x, m->r[2].y, m->r[2].z, m->r[2].w);
    printf("[NovaDiag]   %s row3=(%.4f %.4f %.4f %.4f)\n", tag, m->r[3].x, m->r[3].y, m->r[3].z, m->r[3].w);
}

static void diag_log_draw(const char *tag, GLenum mode, GLint first, GLsizei count) {
    if (s_diag_draw_count >= NOVA_DIAG_DRAW_LIMIT) return;

    GLuint bound = g.bound_texture[g.active_texture_unit];

    // Dedup: collapse runs of identical draws (same texture + first uv + first pos)
    // into a single line so we don't flood the log when Arx draws many overlay layers.
    static GLuint  prev_tex = (GLuint)-1;
    static GLenum  prev_mode = 0;
    static GLsizei prev_count = -1;
    static float   prev_uv0[2] = {0, 0};
    static float   prev_pos0[4] = {0, 0, 0, 0};
    static int     dup_run = 0;

    float uv0[4] = {0}, pos0[4] = {0};
    if (g.va_texcoord.enabled) {
        diag_read_attr_floats(g.va_texcoord.pointer, g.va_texcoord.vbo_id,
                              g.va_texcoord.stride, g.va_texcoord.size,
                              g.va_texcoord.type, first, uv0);
    }
    if (g.va_vertex.enabled) {
        diag_read_attr_floats(g.va_vertex.pointer, g.va_vertex.vbo_id,
                              g.va_vertex.stride, g.va_vertex.size,
                              g.va_vertex.type, first, pos0);
    }
    int is_dup = (bound == prev_tex && mode == prev_mode && count == prev_count
                  && uv0[0] == prev_uv0[0] && uv0[1] == prev_uv0[1]
                  && pos0[0] == prev_pos0[0] && pos0[1] == prev_pos0[1]);
    if (is_dup) {
        dup_run++;
        return; // skip flooding; we'll print a "xN" line when the run ends
    }
    if (dup_run > 0) {
        printf("[NovaDiag] (above draw repeated %d more time(s))\n", dup_run);
        dup_run = 0;
    }
    prev_tex = bound; prev_mode = mode; prev_count = count;
    prev_uv0[0] = uv0[0]; prev_uv0[1] = uv0[1];
    prev_pos0[0] = pos0[0]; prev_pos0[1] = pos0[1];

    int idx = s_diag_draw_count++;

    TexSlot *slot = (bound > 0 && bound < NOVA_MAX_TEXTURES) ? &g.textures[bound] : NULL;

    printf("[NovaDiag] draw#%d %s mode=0x%X first=%d count=%d tex_id=%u",
           idx, tag, (unsigned)mode, (int)first, (int)count, (unsigned)bound);
    if (slot && slot->allocated) {
        printf(" slot={w=%d h=%d orig=%dx%d pot=%dx%d fmt=%d solid=%d wrap=(0x%X,0x%X)}",
               slot->width, slot->height, slot->orig_width, slot->orig_height,
               slot->pot_w, slot->pot_h, (int)slot->fmt, slot->is_solid_optimized,
               (unsigned)slot->wrap_s, (unsigned)slot->wrap_t);
    } else {
        printf(" slot=<unallocated>");
    }
    printf(" va_vertex={en=%d size=%d type=0x%X stride=%d ptr=%p vbo=%u}",
           g.va_vertex.enabled, g.va_vertex.size, (unsigned)g.va_vertex.type,
           (int)g.va_vertex.stride, g.va_vertex.pointer, (unsigned)g.va_vertex.vbo_id);
    printf(" va_texcoord={en=%d size=%d type=0x%X stride=%d ptr=%p vbo=%u}\n",
           g.va_texcoord.enabled, g.va_texcoord.size, (unsigned)g.va_texcoord.type,
           (int)g.va_texcoord.stride, g.va_texcoord.pointer, (unsigned)g.va_texcoord.vbo_id);

    printf("[NovaDiag]   viewport=(%d,%d %dx%d) matrix_mode=0x%X proj_sp=%d mv_sp=%d cur_color=(%.2f,%.2f,%.2f,%.2f)\n",
           (int)g.vp_x, (int)g.vp_y, (int)g.vp_w, (int)g.vp_h,
           (unsigned)g.matrix_mode, g.proj_sp, g.mv_sp,
           g.cur_color[0], g.cur_color[1], g.cur_color[2], g.cur_color[3]);

    // Current matrices (top of stack).
    if (g.proj_sp >= 0 && g.proj_sp < NOVA_MATRIX_STACK) {
        diag_log_matrix("proj", &g.proj_stack[g.proj_sp]);
    }
    if (g.mv_sp >= 0 && g.mv_sp < NOVA_MATRIX_STACK) {
        diag_log_matrix("mv  ", &g.mv_stack[g.mv_sp]);
    }
    if (g.tex_sp >= 0 && g.tex_sp < NOVA_MATRIX_STACK) {
        diag_log_matrix("texm", &g.tex_stack[g.tex_sp]);
    }
    printf("[NovaDiag]   uLoc texmtx=%d (>=0 means uniform actually bound)\n",
           g.uLoc_texmtx);

    int verts_to_print = count < 4 ? count : 4;
    if (g.va_texcoord.enabled) {
        VBOSlot *t_slot = (g.va_texcoord.vbo_id > 0 && g.va_texcoord.vbo_id < NOVA_MAX_VBOS)
                          ? &g.vbos[g.va_texcoord.vbo_id] : NULL;
        if (t_slot && vbo_is_packed_ptc(t_slot)) {
            printf("[NovaDiag]   uv array in VBO %u is PACKED_PTC (half-floats), not dumped\n",
                   (unsigned)g.va_texcoord.vbo_id);
        } else {
            for (int v = 0; v < verts_to_print; v++) {
                float uv[4];
                diag_read_attr_floats(g.va_texcoord.pointer, g.va_texcoord.vbo_id,
                                      g.va_texcoord.stride, g.va_texcoord.size,
                                      g.va_texcoord.type, first + v, uv);
                printf("[NovaDiag]   vert[%d] uv=(%.6f, %.6f)\n", v, uv[0], uv[1]);
            }
        }
    }
    if (g.va_vertex.enabled) {
        VBOSlot *v_slot = (g.va_vertex.vbo_id > 0 && g.va_vertex.vbo_id < NOVA_MAX_VBOS)
                          ? &g.vbos[g.va_vertex.vbo_id] : NULL;
        if (v_slot && vbo_is_packed_ptc(v_slot)) {
            printf("[NovaDiag]   pos array in VBO %u is PACKED_PTC (half-floats), not dumped\n",
                   (unsigned)g.va_vertex.vbo_id);
        } else {
            for (int v = 0; v < verts_to_print; v++) {
                float xyz[4];
                diag_read_attr_floats(g.va_vertex.pointer, g.va_vertex.vbo_id,
                                      g.va_vertex.stride, g.va_vertex.size,
                                      g.va_vertex.type, first + v, xyz);
                printf("[NovaDiag]   vert[%d] pos=(%.4f, %.4f, %.4f, %.4f)\n",
                       v, xyz[0], xyz[1], xyz[2], xyz[3]);
            }
        }
    }
    fflush(stdout);
}
#else
/* Diagnostic logging compiled out — zero overhead on every glDrawArrays. */
static inline void diag_log_draw(const char *tag, GLenum mode, GLint first, GLsizei count) {
    (void)tag; (void)mode; (void)first; (void)count;
}
#endif

void glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    diag_log_draw("DrawArrays", mode, first, count);
    nova_draw_internal(mode, first, count, 0, 0, NULL);
}

void glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices) {
    diag_log_draw("DrawElements", mode, 0, count);
    nova_draw_internal(mode, 0, count, 1, type, indices);
}

void glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type,
                         const GLvoid *indices) {
    /* start/end are an optimization hint about which vertices the indices reference.
     * NovaGL's draw path doesn't pre-transform vertices, so the hint isn't actionable —
     * but end < start is still GL_INVALID_VALUE (spec). count<0 / bad mode|type are
     * validated inside nova_draw_internal. */
#if !(defined(NOVAGL_NO_DEBUG) && NOVAGL_NO_DEBUG)
    if (end < start) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
#endif
    (void) start;
    (void) end;
    nova_draw_internal(mode, 0, count, 1, type, indices);
}

/* ------------------------------------------------------------------------
 * Base-vertex draw helpers
 * ------------------------------------------------------------------------
 * Desktop GL lets the driver fold `basevertex` into the vertex fetch unit so
 * the index buffer doesn't have to be touched. PICA200 has no such offset, so
 * for basevertex != 0 we materialize a shifted index buffer on the heap and
 * draw out of that. Tiny one-frame allocations — fine for the cases Arx
 * actually hits (low-poly meshes with stitched submeshes), but if profiling
 * later shows a hot path here, switching to a per-frame scratch arena makes
 * sense. */

static void draw_elements_basevertex_impl(GLenum mode, GLsizei count, GLenum type,
                                          const GLvoid *indices, GLint basevertex) {
    if (basevertex == 0 || count <= 0) {
        nova_draw_internal(mode, 0, count, 1, type, indices);
        return;
    }

    size_t element_size;
    switch (type) {
        case GL_UNSIGNED_BYTE:  element_size = 1; break;
        case GL_UNSIGNED_SHORT: element_size = 2; break;
        case GL_UNSIGNED_INT:   element_size = 4; break;
        default:
            /* Unknown index type — fall back to no-offset draw rather than corrupt memory. */
            nova_draw_internal(mode, 0, count, 1, type, indices);
            return;
    }

    /* Use the linear index ring buffer instead of malloc/free per call —
     * malloc on 3DS fragments heap and stalls hot draw loops. The ring is
     * already aligned/cache-flushed by linear_alloc_ring + the GSPGPU flush
     * below. nova_draw_internal will see the staged pointer and (because it's
     * not a VBO-backed index buffer) memcpy it again into its own index ring
     * for the GPU — that second copy is unavoidable given the current draw
     * path, but we no longer hit the heap. */
    int bytes = count * (int) element_size;
    if (bytes > g.index_buf_size) {
        /* Too big for the ring — fall back to the per-call malloc path. */
        void *scratch = malloc((size_t) bytes);
        if (!scratch) return;
        memcpy(scratch, indices, (size_t) bytes);
        if (type == GL_UNSIGNED_BYTE) {
            uint8_t *p = (uint8_t *) scratch;
            for (GLsizei i = 0; i < count; i++) p[i] = (uint8_t) (p[i] + basevertex);
        } else if (type == GL_UNSIGNED_SHORT) {
            uint16_t *p = (uint16_t *) scratch;
            for (GLsizei i = 0; i < count; i++) p[i] = (uint16_t) (p[i] + basevertex);
        } else {
            uint32_t *p = (uint32_t *) scratch;
            for (GLsizei i = 0; i < count; i++) p[i] = p[i] + (uint32_t) basevertex;
        }
        nova_draw_internal(mode, 0, count, 1, type, scratch);
        free(scratch);
        return;
    }

    uint8_t *staged = (uint8_t *) linear_alloc_ring(g.index_buf,
                                                    &g.index_buf_offset,
                                                    bytes,
                                                    g.index_buf_size);
    if (!staged) {
        /* Ring couldn't fit the aligned request (128B round-up can push a
         * just-under-capacity `bytes` over the edge). Fall back to the per-call
         * malloc path rather than deref NULL. */
        void *scratch = malloc((size_t) bytes);
        if (!scratch) return;
        memcpy(scratch, indices, (size_t) bytes);
        if (type == GL_UNSIGNED_BYTE) {
            uint8_t *p = (uint8_t *) scratch;
            for (GLsizei i = 0; i < count; i++) p[i] = (uint8_t) (p[i] + basevertex);
        } else if (type == GL_UNSIGNED_SHORT) {
            uint16_t *p = (uint16_t *) scratch;
            for (GLsizei i = 0; i < count; i++) p[i] = (uint16_t) (p[i] + basevertex);
        } else {
            uint32_t *p = (uint32_t *) scratch;
            for (GLsizei i = 0; i < count; i++) p[i] = p[i] + (uint32_t) basevertex;
        }
        nova_draw_internal(mode, 0, count, 1, type, scratch);
        free(scratch);
        return;
    }
    memcpy(staged, indices, (size_t) bytes);
    if (type == GL_UNSIGNED_BYTE) {
        uint8_t *p = staged;
        for (GLsizei i = 0; i < count; i++) p[i] = (uint8_t) (p[i] + basevertex);
    } else if (type == GL_UNSIGNED_SHORT) {
        uint16_t *p = (uint16_t *) staged;
        for (GLsizei i = 0; i < count; i++) p[i] = (uint16_t) (p[i] + basevertex);
    } else {
        uint32_t *p = (uint32_t *) staged;
        for (GLsizei i = 0; i < count; i++) p[i] = p[i] + (uint32_t) basevertex;
    }
    GSPGPU_FlushDataCache(staged, bytes);
    nova_draw_internal(mode, 0, count, 1, type, staged);
}

void glDrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type,
                              const GLvoid *indices, GLint basevertex) {
    draw_elements_basevertex_impl(mode, count, type, indices, basevertex);
}

void glDrawRangeElementsBaseVertex(GLenum mode, GLuint start, GLuint end, GLsizei count,
                                   GLenum type, const GLvoid *indices, GLint basevertex) {
    (void) start;
    (void) end;
    draw_elements_basevertex_impl(mode, count, type, indices, basevertex);
}

/* ------------------------------------------------------------------------
 * NovaGL fast-path extensions (vitaGL-inspired)
 * ------------------------------------------------------------------------
 * vitaGL exposes vglDrawObjects + vglXxxPointer to short-circuit the GL
 * compatibility layer when the caller knows it's already in the optimized
 * layout. We do the same: bind a VBO + offset once via novaVertexPointerFast,
 * optionally bind indices via novaIndexPointerFast, then call novaDrawObjects.
 * No per-vertex interleaving, no per-attribute slot lookups, no slot-allocated
 * check (verified once at bind time).
 *
 * Contract reminder — the VBO must be a 24-byte PTC interleave:
 *   pos[3f] @0, uv[2f] @12, color[4ub] @20. */
void novaVertexPointerFast(GLuint vbo, GLuint offset) {
    g.fast_vbo_id = vbo;
    g.fast_vbo_offset = offset;
}

void novaIndexPointerFast(GLuint vbo, GLenum type) {
    g.fast_idx_vbo_id = vbo;
    g.fast_idx_type = type;
}

/* Resolve a fast-path VBO span to a GPU-fetchable base pointer. Heap-backed
 * fallback storage (linear exhaustion, see vbo.c) can't be fetched by PICA —
 * stage the span through the client ring instead. Returns NULL = skip draw. */
static uint8_t *fast_vbo_gpu_base(VBOSlot *vbo, GLuint offset, int bytes) {
    uint8_t *base = (uint8_t *) vbo->data + offset;
    if (vbo_gpu_readable(vbo)) return base;
    if (bytes <= 0 || bytes > g.client_array_buf_size) return NULL;
    uint8_t *staged = (uint8_t *) linear_alloc_ring(g.client_array_buf,
                                                    &g.client_array_buf_offset,
                                                    bytes, g.client_array_buf_size);
    if (!staged) return NULL;
    memcpy(staged, base, (size_t) bytes);
    GSPGPU_FlushDataCache(staged, (u32) bytes);
    return staged;
}

void novaDrawObjects(GLenum mode, GLsizei count) {
    if (count <= 0) return;
    if (!nova_draw_target_complete()) {
        gl_set_error(GL_INVALID_FRAMEBUFFER_OPERATION);
        return;
    }
    if (g.fast_vbo_id == 0 || g.fast_vbo_id >= NOVA_MAX_VBOS) return;

    VBOSlot *vbo = &g.vbos[g.fast_vbo_id];
    if (!vbo->allocated || !vbo->data) return;
    if (vbo_is_packed_ptc(vbo)) return; /* fast path assumes raw 24-byte layout */

    uint8_t *base = fast_vbo_gpu_base(vbo, g.fast_vbo_offset, count * 24);
    if (!base) return;

    apply_gpu_state();
    /* novaDrawObjects PTC contract = 3-float position */
    nova_setup_attr_info(3);
    nova_setup_buf_info(base, 24);

    if (mode == GL_QUADS) {
        draw_emulated_quads(count);
    } else {
        C3D_DrawArrays(gl_to_gpu_primitive(mode), 0, count);
    }
}

void novaDrawObjectsIndexed(GLenum mode, GLsizei count, const GLvoid *indices) {
    if (count <= 0) return;
    if (!nova_draw_target_complete()) {
        gl_set_error(GL_INVALID_FRAMEBUFFER_OPERATION);
        return;
    }
    if (g.fast_vbo_id == 0 || g.fast_vbo_id >= NOVA_MAX_VBOS) return;

    VBOSlot *vbo = &g.vbos[g.fast_vbo_id];
    if (!vbo->allocated || !vbo->data) return;
    if (vbo_is_packed_ptc(vbo)) return;

    GLenum t = g.fast_idx_type ? g.fast_idx_type : GL_UNSIGNED_SHORT;
    int c3d_type = (t == GL_UNSIGNED_BYTE) ? C3D_UNSIGNED_BYTE : C3D_UNSIGNED_SHORT;
    int esz = (t == GL_UNSIGNED_BYTE) ? 1 : 2;

    const void *gpu_indices = NULL;
    if (g.fast_idx_vbo_id > 0 && g.fast_idx_vbo_id < NOVA_MAX_VBOS) {
        VBOSlot *ivbo = &g.vbos[g.fast_idx_vbo_id];
        if (!ivbo->allocated || !ivbo->data) return;
        gpu_indices = (const uint8_t *)ivbo->data + (uintptr_t)indices;
        if (!vbo_gpu_readable(ivbo)) {
            /* Heap-backed index store — stage through the index ring. */
            int ibytes = count * esz;
            if (ibytes > g.index_buf_size) return;
            uint8_t *staged = (uint8_t *) linear_alloc_ring(g.index_buf, &g.index_buf_offset,
                                                            ibytes, g.index_buf_size);
            if (!staged) return;
            memcpy(staged, gpu_indices, (size_t) ibytes);
            GSPGPU_FlushDataCache(staged, (u32) ibytes);
            gpu_indices = staged;
        }
    } else {
        gpu_indices = indices;
    }
    if (!gpu_indices) return;

    /* Indexed draw can reference any vertex up to the VBO's end — stage the
     * whole remaining span when the store isn't GPU-fetchable. */
    uint8_t *base = fast_vbo_gpu_base(vbo, g.fast_vbo_offset,
                                      vbo->size - (int) g.fast_vbo_offset);
    if (!base) return;

    apply_gpu_state();
    /* novaDrawObjectsIndexed PTC contract = 3-float position */
    nova_setup_attr_info(3);
    nova_setup_buf_info(base, 24);
    C3D_DrawElements(gl_to_gpu_primitive(mode), count, c3d_type, gpu_indices);
}

void novaInvalidateStateCache(void) {
    nova_invalidate_state_cache();
}

void novaBeginClipSpace2D(void) {
    g.clipspace_mode_enabled = 1;
    /* The selector compares active_shader to the desired value; bumping by
     * -1 here would also work, but the selector itself fires on the next
     * apply_gpu_state, so no immediate bind is needed. */
}

void novaEndClipSpace2D(void) {
    g.clipspace_mode_enabled = 0;
}
