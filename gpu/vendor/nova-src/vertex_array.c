//
// created by efimandreev0 on 05.04.2026.
//

#include <stdio.h>

#include "NovaGL.h"
#include "utils.h"

// bad size/type/stride -> error and dont touch the array. GL_INT we let pass
// becouse some desktop ports give it and draw path can eat it
static int va_validate(GLint size, GLint min_size, GLint max_size, GLsizei stride) {
    if (size < min_size || size > max_size || stride < 0) {
        gl_set_error(GL_INVALID_VALUE);
        return 0;
    }
    return 1;
}

void glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer) {
    if (!va_validate(size, 2, 4, stride)) return;
    if (type != GL_BYTE && type != GL_SHORT && type != GL_FIXED && type != GL_FLOAT &&
        type != GL_INT) { /* GL_INT: desktop-GL leniency */
        gl_set_error(GL_INVALID_ENUM);
        return;
    }
    g.va_vertex.size = size;
    g.va_vertex.type = type;
    g.va_vertex.stride = stride;
    g.va_vertex.pointer = pointer;
    g.va_vertex.vbo_id = g.bound_array_buffer;
}

void glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer) {
    if (!va_validate(size, 2, 4, stride)) return;
    if (type != GL_BYTE && type != GL_SHORT && type != GL_FIXED && type != GL_FLOAT &&
        type != GL_INT) {
        gl_set_error(GL_INVALID_ENUM);
        return;
    }
    /* Per-unit routing (see va_texcoord_aux in context.h): unit 0 keeps the
     * legacy array every draw path reads; units 1+ get their own slot so a
     * second UV set (lightmaps) can never clobber the base UVs. */
    NovaVertArray *va = &g.va_texcoord;
    int unit = g.client_active_texture_unit;
    if (unit > 0 && unit < NOVA_MAX_TEXTURE_UNITS)
        va = &g.va_texcoord_aux[unit - 1];
    va->size = size;
    va->type = type;
    va->stride = stride;
    va->pointer = pointer;
    va->vbo_id = g.bound_array_buffer;
}

void glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer) {
    // spec want 4 but we also take 3 (draw path put alpha=255), other is error
    if (size != 3 && size != 4) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
    if (stride < 0) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
    /* All GL colour-array types are accepted; the draw path normalizes each per
     * the GL fixed->float rules (signed -> [-1,1], unsigned -> [0,1]). */
    if (type != GL_BYTE && type != GL_UNSIGNED_BYTE && type != GL_SHORT &&
        type != GL_UNSIGNED_SHORT && type != GL_INT && type != GL_UNSIGNED_INT &&
        type != GL_FIXED && type != GL_FLOAT) {
        gl_set_error(GL_INVALID_ENUM);
        return;
    }
    g.va_color.size = size;
    g.va_color.type = type;
    g.va_color.stride = stride;
    g.va_color.pointer = pointer;
    g.va_color.vbo_id = g.bound_array_buffer;
}

void glNormalPointer(GLenum type, GLsizei stride, const GLvoid *pointer) {
    if (stride < 0) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
    if (type != GL_BYTE && type != GL_SHORT && type != GL_FIXED && type != GL_FLOAT) {
        gl_set_error(GL_INVALID_ENUM);
        return;
    }
    g.va_normal.size = 3;
    g.va_normal.type = type;
    g.va_normal.stride = stride;
    g.va_normal.pointer = pointer;
    g.va_normal.vbo_id = g.bound_array_buffer;
}

/* GL_TEXTURE_COORD_ARRAY is scoped to the CLIENT active texture unit (GLES1
 * §2.8 / glClientActiveTexture) — exactly like glTexCoordPointer above, which
 * already routes into va_texcoord_aux. Without this the enable always landed on
 * unit 0: a lightmap pass doing
 *     glClientActiveTexture(GL_TEXTURE1); glTexCoordPointer(...);
 *     glEnableClientState(GL_TEXTURE_COORD_ARRAY);
 * stored the unit-1 pointer but marked unit 0 enabled, so apply_gpu_state's
 * second-UV-set drop rule never fired and unit 1 sampled with unit 0's UVs.
 * glEnable/glDisable(GL_TEXTURE_COORD_ARRAY) in state.c has always done this;
 * glEnableClientState is the entry point apps actually use. */
static void set_client_array_enabled(GLenum cap, int on) {
    switch (cap) {
        case GL_VERTEX_ARRAY:  g.va_vertex.enabled = on;  break;
        case GL_COLOR_ARRAY:   g.va_color.enabled = on;   break;
        case GL_NORMAL_ARRAY:  g.va_normal.enabled = on;  break;
        case GL_TEXTURE_COORD_ARRAY: {
            int unit = g.client_active_texture_unit;
            if (unit > 0 && unit < NOVA_MAX_TEXTURE_UNITS) {
                if (g.va_texcoord_aux[unit - 1].enabled != on) {
                    g.va_texcoord_aux[unit - 1].enabled = on;
                    g.tev_dirty = 1; /* unit drop-rule input changed */
                }
            } else {
                g.va_texcoord.enabled = on;
            }
            break;
        }
        default:
            gl_set_error(GL_INVALID_ENUM);
            break;
    }
}

void glEnableClientState(GLenum cap) { set_client_array_enabled(cap, 1); }

void glDisableClientState(GLenum cap) { set_client_array_enabled(cap, 0); }

// ---- VAO ----
// real now, not a lie. a VAO just hold the 4 client arrays + index buffer.
// live state always sit in g.va_* , bind = save old slot, load new slot.

// copy the live arrays into a slot (and the element buffer binding too)
static void vao_save_live(VAOSlot *slot) {
    slot->vertex   = g.va_vertex;
    slot->texcoord = g.va_texcoord;
    slot->color    = g.va_color;
    slot->normal   = g.va_normal;
    slot->element_buffer = g.bound_element_array_buffer;
}

// load slot back into live state
static void vao_load_live(const VAOSlot *slot) {
    g.va_vertex   = slot->vertex;
    g.va_texcoord = slot->texcoord;
    g.va_color    = slot->color;
    g.va_normal   = slot->normal;
    g.bound_element_array_buffer = slot->element_buffer;
}

void glGenVertexArrays(GLsizei n, GLuint *arrays) {
    if (n < 0 || !arrays) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        GLuint id = 1; // 0 is reserved for default VAO
        while (id < NOVA_MAX_VAOS && g.vaos[id].in_use) id++;
        if (id == NOVA_MAX_VAOS) {
            gl_set_error(GL_OUT_OF_MEMORY);
            arrays[i] = 0;
            break;
        }
        memset(&g.vaos[id], 0, sizeof(g.vaos[id]));
        g.vaos[id].in_use = 1;
        arrays[i] = id;
    }
}

void glBindVertexArray(GLuint array) {
    /* Spec: glBindVertexArray takes the default VAO (0) or a name returned by
     * glGenVertexArrays and not since deleted; anything else (out of range OR a
     * never-generated name) is GL_INVALID_OPERATION. */
    if (array != 0 && (array >= NOVA_MAX_VAOS || !g.vaos[array].in_use)) {
        gl_set_error(GL_INVALID_OPERATION);
        return;
    }
    if (array == g.bound_vao) return; // already there, dont thrash
    // stash what we have now, then bring the new one in
    vao_save_live(&g.vaos[g.bound_vao]);
    g.bound_vao = array;
    vao_load_live(&g.vaos[array]);
}

void glDeleteVertexArrays(GLsizei n, const GLuint *arrays) {
    if (n < 0 || !arrays) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        GLuint id = arrays[i];
        if (id == 0 || id >= NOVA_MAX_VAOS || !g.vaos[id].in_use) continue;
        // killing the bound one -> spec say go back to default (0)
        if (id == g.bound_vao) {
            g.bound_vao = 0;
            vao_load_live(&g.vaos[0]);
        }
        memset(&g.vaos[id], 0, sizeof(g.vaos[id]));
    }
}

// ---- generic vertex attribs (GL2 style) ----
// PICA have no generic attrib slots, BUT we can still make the common apps work
// by aliasing the classic ARB_vertex_program index layout onto the fixed-function
// arrays: 0=position, 2=normal, 3=color, 8=texcoord0. apps that use weird custom
// indexes (from glGetAttribLocation, wich we return -1 anyway) fall trough to the
// warn. not perfect but cover the typical case.
/* Generic-attribute query tokens (values fixed by the spec). */
#ifndef GL_VERTEX_ATTRIB_ARRAY_ENABLED
#define GL_VERTEX_ATTRIB_ARRAY_ENABLED        0x8622
#define GL_VERTEX_ATTRIB_ARRAY_SIZE           0x8623
#define GL_VERTEX_ATTRIB_ARRAY_STRIDE         0x8624
#define GL_VERTEX_ATTRIB_ARRAY_TYPE           0x8625
#define GL_CURRENT_VERTEX_ATTRIB              0x8626
#define GL_VERTEX_ATTRIB_ARRAY_POINTER        0x8645
#define GL_VERTEX_ATTRIB_ARRAY_NORMALIZED     0x886A
#define GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING 0x889F
#endif

#define NOVA_ATTR_POSITION 0
#define NOVA_ATTR_NORMAL   2
#define NOVA_ATTR_COLOR    3
#define NOVA_ATTR_TEXCOORD 8

static void warn_unknown_attrib(GLuint index) {
    static int warned = 0;
    if (!warned) {
        printf("[Nova]: generic vertex attrib %u has no fixed-function slot, ignored\n", (unsigned) index);
        warned = 1;
    }
}

// turn a generic index into the matching GL client-state cap. 0 = no match.
static GLenum generic_attrib_cap(GLuint index) {
    switch (index) {
        case NOVA_ATTR_POSITION: return GL_VERTEX_ARRAY;
        case NOVA_ATTR_NORMAL:   return GL_NORMAL_ARRAY;
        case NOVA_ATTR_COLOR:    return GL_COLOR_ARRAY;
        case NOVA_ATTR_TEXCOORD: return GL_TEXTURE_COORD_ARRAY;
        default:                 return 0;
    }
}

void glVertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride,
                           const GLvoid *pointer) {
    if (index >= 16 || size < 1 || size > 4 || stride < 0) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
    /* PICA's attribute fetch requires element-aligned bases; the DMP CTR driver
     * raises GL_INVALID_VALUE for a misaligned float/short pointer
     * (vertarraystate.c). Only meaningful for client-side arrays — with a VBO
     * bound `pointer` is an offset, and the zero-copy path checks the resolved
     * address itself (ms_resolve_attr) before deciding to fetch in hardware. */
    if (g.bound_array_buffer == 0 &&
        ((type == GL_FLOAT && ((uintptr_t) pointer & 3)) ||
         ((type == GL_SHORT || type == GL_UNSIGNED_SHORT) && ((uintptr_t) pointer & 1)))) {
        gl_set_error(GL_INVALID_VALUE);
        return;
    }
    /* `normalized` is deliberately NOT enforced. NovaGL's fixed-function
     * aliases have a fixed interpretation (the colour array is always treated
     * as normalized, position/texcoord/normal never are), and the DMP driver
     * rejects any normalized attribute outright — but raising an error here
     * would make the whole glVertexAttribPointer call a no-op, dropping the
     * array and with it the geometry. Engines that pass GL_FALSE for a
     * ubyte colour array (common) would break for a flag we cannot act on
     * either way. Accepting is the lesser evil. */
    (void) normalized;
    switch (index) {
        case NOVA_ATTR_POSITION: glVertexPointer(size, type, stride, pointer);   break;
        case NOVA_ATTR_NORMAL:   glNormalPointer(type, stride, pointer);         break;
        case NOVA_ATTR_COLOR:    glColorPointer(size, type, stride, pointer);    break;
        case NOVA_ATTR_TEXCOORD: glTexCoordPointer(size, type, stride, pointer); break;
        default:                 warn_unknown_attrib(index);                     break;
    }
}

void glEnableVertexAttribArray(GLuint index) {
    GLenum cap = generic_attrib_cap(index);
    if (cap) glEnableClientState(cap);
    else warn_unknown_attrib(index);
}

void glDisableVertexAttribArray(GLuint index) {
    GLenum cap = generic_attrib_cap(index);
    if (cap) glDisableClientState(cap);
}

GLboolean glIsVertexArray(GLuint array) {
    return (array > 0 && array < NOVA_MAX_VAOS && g.vaos[array].in_use) ? GL_TRUE : GL_FALSE;
}

/* ---- current generic vertex attributes ----
 * The GL2 way of setting a constant attribute. Routed onto the same
 * fixed-function aliases as glVertexAttribPointer (0=position, 2=normal,
 * 3=colour, 8=texcoord) — only the ones that HAVE a current-value equivalent do
 * anything: colour and normal. Missing components default to (0,0,0,1), exactly
 * as the DMP CTR driver fills them (vertcurrstate.c). */
void glVertexAttrib4fv(GLuint index, const GLfloat *v) {
    if (!v) return;
    switch (index) {
        case NOVA_ATTR_COLOR:  glColor4f(v[0], v[1], v[2], v[3]); break;
        case NOVA_ATTR_NORMAL: glNormal3f(v[0], v[1], v[2]);      break;
        default: warn_unknown_attrib(index); break;
    }
}

void glVertexAttrib4f(GLuint index, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3) {
    GLfloat v[4] = {v0, v1, v2, v3};
    glVertexAttrib4fv(index, v);
}

void glVertexAttrib3f(GLuint index, GLfloat v0, GLfloat v1, GLfloat v2) {
    GLfloat v[4] = {v0, v1, v2, 1.0f};
    glVertexAttrib4fv(index, v);
}

void glVertexAttrib2f(GLuint index, GLfloat v0, GLfloat v1) {
    GLfloat v[4] = {v0, v1, 0.0f, 1.0f};
    glVertexAttrib4fv(index, v);
}

void glVertexAttrib1f(GLuint index, GLfloat v0) {
    GLfloat v[4] = {v0, 0.0f, 0.0f, 1.0f};
    glVertexAttrib4fv(index, v);
}

void glVertexAttrib3fv(GLuint index, const GLfloat *v) {
    if (v) glVertexAttrib3f(index, v[0], v[1], v[2]);
}

void glVertexAttrib2fv(GLuint index, const GLfloat *v) {
    if (v) glVertexAttrib2f(index, v[0], v[1]);
}

void glVertexAttrib1fv(GLuint index, const GLfloat *v) {
    if (v) glVertexAttrib1f(index, v[0]);
}

/* ---- generic attribute queries ----
 * Report the state of whichever fixed-function array the index aliases. An
 * index with no alias reads back as a disabled, unbound array rather than an
 * error, so introspection loops (`for i < GL_MAX_VERTEX_ATTRIBS`) terminate
 * cleanly. */
static const NovaVertArray *generic_attrib_array(GLuint index) {
    switch (index) {
        case NOVA_ATTR_POSITION: return &g.va_vertex;
        case NOVA_ATTR_NORMAL:   return &g.va_normal;
        case NOVA_ATTR_COLOR:    return &g.va_color;
        case NOVA_ATTR_TEXCOORD: return &g.va_texcoord;
        default:                 return NULL;
    }
}

void glGetVertexAttribiv(GLuint index, GLenum pname, GLint *params) {
    if (!params) return;
    if (index >= 16) { gl_set_error(GL_INVALID_VALUE); return; }
    const NovaVertArray *va = generic_attrib_array(index);
    switch (pname) {
        case GL_VERTEX_ATTRIB_ARRAY_ENABLED:        params[0] = va ? va->enabled : 0; return;
        case GL_VERTEX_ATTRIB_ARRAY_SIZE:           params[0] = va ? va->size : 4; return;
        case GL_VERTEX_ATTRIB_ARRAY_STRIDE:         params[0] = va ? va->stride : 0; return;
        case GL_VERTEX_ATTRIB_ARRAY_TYPE:           params[0] = va ? (GLint) va->type : GL_FLOAT; return;
        case GL_VERTEX_ATTRIB_ARRAY_NORMALIZED:     params[0] = 0; return;
        case GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING: params[0] = va ? (GLint) va->vbo_id : 0; return;
        case GL_CURRENT_VERTEX_ATTRIB:
            if (index == NOVA_ATTR_COLOR) {
                for (int i = 0; i < 4; i++) params[i] = (GLint) g.cur_color[i];
            } else if (index == NOVA_ATTR_NORMAL) {
                params[0] = (GLint) g.cur_normal[0]; params[1] = (GLint) g.cur_normal[1];
                params[2] = (GLint) g.cur_normal[2]; params[3] = 1;
            } else {
                params[0] = params[1] = params[2] = 0; params[3] = 1;
            }
            return;
        default:
            gl_set_error(GL_INVALID_ENUM);
            return;
    }
}

void glGetVertexAttribfv(GLuint index, GLenum pname, GLfloat *params) {
    if (!params) return;
    if (index >= 16) { gl_set_error(GL_INVALID_VALUE); return; }
    if (pname == GL_CURRENT_VERTEX_ATTRIB) {
        if (index == NOVA_ATTR_COLOR) {
            for (int i = 0; i < 4; i++) params[i] = g.cur_color[i];
        } else if (index == NOVA_ATTR_NORMAL) {
            params[0] = g.cur_normal[0]; params[1] = g.cur_normal[1];
            params[2] = g.cur_normal[2]; params[3] = 1.0f;
        } else {
            params[0] = params[1] = params[2] = 0.0f; params[3] = 1.0f;
        }
        return;
    }
    GLint iv[4] = {0, 0, 0, 0};
    glGetVertexAttribiv(index, pname, iv);
    params[0] = (GLfloat) iv[0];
}

void glGetVertexAttribPointerv(GLuint index, GLenum pname, GLvoid **pointer) {
    if (!pointer) return;
    if (index >= 16) { gl_set_error(GL_INVALID_VALUE); return; }
    if (pname != GL_VERTEX_ATTRIB_ARRAY_POINTER) { gl_set_error(GL_INVALID_ENUM); return; }
    const NovaVertArray *va = generic_attrib_array(index);
    pointer[0] = va ? (GLvoid *) va->pointer : NULL;
}