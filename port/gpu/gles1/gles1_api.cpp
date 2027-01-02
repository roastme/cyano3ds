#include "gles1_emit.hpp"
#include "gles1_tex.hpp"
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <new>
extern "C" int nova_pvrtc_decompress(const void*, int, unsigned int, unsigned int, unsigned char*);

namespace {
using namespace gles1;
Context* Ctx() { return currentContext(); }
Emitter* Em() {
    Emitter* e = currentEmitter();
    if (e) return e;
    Context* c = Ctx();
    static Emitter fallback;
    static bool tried = false;
    if (!tried && c && c->backend) { tried = true; if (fallback.init(c->backend, c)) { setCurrentEmitter(&fallback); return &fallback; } }
    return e;
}
void err(GLenum e) { if (Context* c = Ctx()) c->setError(e); }
void ident(float m[16]) { for (int i = 0; i < 16; ++i) m[i] = 0; m[0] = m[5] = m[10] = m[15] = 1; }
void mulm(const float* a, const float* b, float* o) {
    float r[16];
    for (int c = 0; c < 4; ++c) for (int w = 0; w < 4; ++w) { float s = 0; for (int k = 0; k < 4; ++k) s += a[k * 4 + w] * b[c * 4 + k]; r[c * 4 + w] = s; }
    std::memcpy(o, r, 64);
}
void mulInto(float* dst, const float* m) { float t[16]; std::memcpy(t, dst, 64); mulm(t, m, dst); }
void trans(float* m, float x, float y, float z) { float t[16]; ident(t); t[12] = x; t[13] = y; t[14] = z; mulInto(m, t); }
bool validCap(GLenum cap) {
    switch (cap) { case GL_DEPTH_TEST: case GL_BLEND: case GL_SCISSOR_TEST: case GL_CULL_FACE: case GL_DITHER:
        case GL_POLYGON_OFFSET_FILL: case GL_LIGHTING: case GL_TEXTURE_2D: case GL_ALPHA_TEST: case GL_FOG:
        case GL_LOGIC_OP: case GL_STENCIL_TEST: case GL_DEPTH_WRITEMASK: case GL_COLOR_WRITEMASK: case GL_MULTISAMPLE:
        case GL_POINT_SPRITE_OES: case GL_COLOR_MATERIAL: return true; default: return false; }
}
bool isLightCap(GLenum cap, unsigned* n) { if (cap >= GL_LIGHT0 && cap <= GL_LIGHT7) { *n = cap - GL_LIGHT0; return true; } return false; }
void touchTex(Context* c) { if (c) c->texDirty = true; }
void setTexParamsHelper(Texture* t, GLenum pname, GLint v) {
    if (!t) return;
    switch (pname) { case GL_TEXTURE_MAG_FILTER: t->magFilter = v; break; case GL_TEXTURE_MIN_FILTER: t->minFilter = v; break;
        case GL_TEXTURE_WRAP_S: t->wrapS = v; break; case GL_TEXTURE_WRAP_T: t->wrapT = v; break;
        case GL_TEXTURE_BASE_LEVEL: t->baseLevel = v; break; case GL_TEXTURE_MAX_LEVEL: t->maxLevel = v; break;
        case GL_GENERATE_MIPMAP_OES: t->generateMipmap = v != 0; break; default: break; }
    t->dirty = true;
}
GLenum picaFormatFor(GLenum fmt, GLenum type) {
    switch (fmt) {
    case GL_RGBA: return type == GL_UNSIGNED_SHORT_5_5_5_1 ? 2 : type == GL_UNSIGNED_SHORT_4_4_4_4 ? 4 : 0;
    case GL_RGB: return type == GL_UNSIGNED_SHORT ? 3 : 1;
    case GL_BGRA_EXT: return 0;
    case GL_LUMINANCE_ALPHA: return 5;
    case GL_LUMINANCE: return 7;
    case GL_ALPHA: return 8;
    default: return 0;
    }
}
} // namespace

extern "C" {

GLenum glGetError(void) { Context* c = Ctx(); if (!c) return GL_NO_ERROR; GLenum e = c->error; c->error = 0; return e; }
const GLubyte* glGetString(GLenum name) {
    switch (name) {
    case GL_VENDOR: return reinterpret_cast<const GLubyte*>("Cyano3DS");
    case GL_RENDERER: return reinterpret_cast<const GLubyte*>("PICA200 (CitroGX)");
    case GL_VERSION: return reinterpret_cast<const GLubyte*>("OpenGL ES 1.1");
    case GL_EXTENSIONS: return reinterpret_cast<const GLubyte*>("GL_OES_texture_3d GL_OES_framebuffer_object GL_OES_draw_texture GL_OES_matrix_palette GL_OES_point_sprite GL_OES_texture_mirrored_repeat GL_OES_EGL_image GL_OES_compressed_ETC1_RGB8_texture GL_IMG_texture_compression_pvrtc");
    default: err(GL_INVALID_ENUM); return nullptr;
    }
}
void glFinish(void) { if (Emitter* e = Em()) e->flushFinish(); }
void glFlush(void) { glFinish(); }
void glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) { Context* c = Ctx(); if (!c) return; c->clearColor[0] = r; c->clearColor[1] = g; c->clearColor[2] = b; c->clearColor[3] = a; }
void glClearDepthf(GLclampf d) { Context* c = Ctx(); if (c) c->clearDepth = d; }
void glClearDepth(GLclampf d) { glClearDepthf(d); }
void glClearStencil(GLint s) { Context* c = Ctx(); if (c) c->clearStencil = s; }
void glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) { Context* c = Ctx(); if (!c) return; c->colorMask[0] = r; c->colorMask[1] = g; c->colorMask[2] = b; c->colorMask[3] = a; }
void glDepthMask(GLboolean f) { Context* c = Ctx(); if (c) c->depthMask = f != 0; }
void glClear(GLbitfield mask) { Emitter* e = Em(); if (e) e->clear(mask); else err(GL_INVALID_OPERATION); }
void glEnable(GLenum cap) {
    Context* c = Ctx(); if (!c) return; unsigned ln;
    if (!validCap(cap) && !isLightCap(cap, &ln)) { err(GL_INVALID_ENUM); return; }
    if (isLightCap(cap, &ln)) c->lights[ln].enabled = true;
    switch (cap) { case GL_DEPTH_TEST: c->enDepthTest = true; break; case GL_BLEND: c->enBlend = true; break;
        case GL_SCISSOR_TEST: c->enScissor = true; break; case GL_CULL_FACE: c->enCull = true; break;
        case GL_DITHER: c->enDither = true; break; case GL_POLYGON_OFFSET_FILL: c->enPolyOffset = true; break;
        case GL_LIGHTING: c->enLighting = true; break; case GL_TEXTURE_2D: { c->texEnabled[c->activeUnit] = true; c->enTexture2D = true; } break;
        case GL_ALPHA_TEST: c->enAlphaTest = true; break; case GL_COLOR_MATERIAL: c->colorMaterial = true; break; case GL_FOG: c->enFog = true; break;
        case GL_LOGIC_OP: c->enLogicOp = true; break; case GL_STENCIL_TEST: c->enStencil = true; break;
        case GL_MULTISAMPLE: case GL_POINT_SPRITE_OES: break; default: break; }
}
void glDisable(GLenum cap) {
    Context* c = Ctx(); if (!c) return; unsigned ln;
    if (!validCap(cap) && !isLightCap(cap, &ln)) { err(GL_INVALID_ENUM); return; }
    if (isLightCap(cap, &ln)) c->lights[ln].enabled = false;
    switch (cap) { case GL_DEPTH_TEST: c->enDepthTest = false; break; case GL_BLEND: c->enBlend = false; break;
        case GL_SCISSOR_TEST: c->enScissor = false; break; case GL_CULL_FACE: c->enCull = false; break;
        case GL_DITHER: c->enDither = false; break; case GL_POLYGON_OFFSET_FILL: c->enPolyOffset = false; break;
        case GL_LIGHTING: c->enLighting = false; break; case GL_TEXTURE_2D: c->texEnabled[c->activeUnit] = false; break;
        case GL_ALPHA_TEST: c->enAlphaTest = false; break; case GL_COLOR_MATERIAL: c->colorMaterial = false; break; case GL_FOG: c->enFog = false; break;
        case GL_LOGIC_OP: c->enLogicOp = false; break; case GL_STENCIL_TEST: c->enStencil = false; break;
        case GL_MULTISAMPLE: case GL_POINT_SPRITE_OES: break; default: break; }
}
GLboolean glIsEnabled(GLenum cap) {
    Context* c = Ctx(); if (!c) return GL_FALSE; unsigned ln;
    if (isLightCap(cap, &ln)) return c->lights[ln].enabled ? GL_TRUE : GL_FALSE;
    switch (cap) { case GL_DEPTH_TEST: return c->enDepthTest; case GL_BLEND: return c->enBlend;
        case GL_SCISSOR_TEST: return c->enScissor; case GL_CULL_FACE: return c->enCull; case GL_DITHER: return c->enDither;
        case GL_POLYGON_OFFSET_FILL: return c->enPolyOffset; case GL_LIGHTING: return c->enLighting;
        case GL_TEXTURE_2D: return c->texEnabled[c->activeUnit] ? GL_TRUE : GL_FALSE; case GL_ALPHA_TEST: return c->enAlphaTest;
        case GL_COLOR_MATERIAL: return c->colorMaterial; case GL_FOG: return c->enFog; case GL_LOGIC_OP: return c->enLogicOp; case GL_STENCIL_TEST: return c->enStencil;
        case GL_DEPTH_WRITEMASK: return c->depthMask; case GL_COLOR_WRITEMASK: return GL_TRUE;
        case GL_PROGRAM_POINT_SIZE_OES: return GL_FALSE; default: err(GL_INVALID_ENUM); return GL_FALSE; }
}
void glViewport(GLint x, GLint y, GLsizei w, GLsizei h) { Context* c = Ctx(); if (!c) return; if (w < 0 || h < 0) { err(GL_INVALID_VALUE); return; } c->vpX = x; c->vpY = y; c->vpW = w; c->vpH = h; c->viewportDirty = true; }
void glScissor(GLint x, GLint y, GLsizei w, GLsizei h) { Context* c = Ctx(); if (!c) return; c->scX = x; c->scY = y; c->scW = w; c->scH = h; c->scissorDirty = true; }
void glDepthRangef(GLclampf n, GLclampf f) { Context* c = Ctx(); if (c) { c->depthRange[0] = n; c->depthRange[1] = f; } }
void glDepthFunc(GLenum f) { Context* c = Ctx(); if (c) c->depthFunc = f; }
void glBlendFunc(GLenum s, GLenum d) { Context* c = Ctx(); if (!c) return; c->blendSrc = s; c->blendDst = d; }
void glBlendEquation(GLenum m) { Context* c = Ctx(); if (c) c->blendEq = m; }
void glLogicOp(GLenum op) { Context* c = Ctx(); if (c) c->logicOp = op; }
void glFrontFace(GLenum m) { Context* c = Ctx(); if (c) c->frontFace = m; }
void glCullFace(GLenum m) { Context* c = Ctx(); if (c) c->cullFace = m; }
void glPolygonOffset(GLfloat f, GLfloat u) { Context* c = Ctx(); if (c) { c->polygonOffsetFactor = f; c->polygonOffsetUnits = u; } }
void glAlphaFunc(GLenum f, GLclampf r) { Context* c = Ctx(); if (!c) return; c->alphaFunc = f; c->alphaRef = r; }
void glLineWidth(GLfloat w_) { Context* c = Ctx(); if (c) c->lineWidth = w_; }
void glPointSize(GLfloat s) { Context* c = Ctx(); if (c) c->pointSize = s; }
void glHint(GLenum, GLenum) {}
void glMatrixMode(GLenum mode) { Context* c = Ctx(); if (!c) return; if (mode == GL_MODELVIEW) c->matrixMode = Context::MV; else if (mode == GL_PROJECTION) c->matrixMode = Context::PROJ; else if (mode == GL_TEXTURE) c->matrixMode = Context::TEXM; else err(GL_INVALID_ENUM); }
void glLoadIdentity(void) { Context* c = Ctx(); if (!c) return; ident(c->curMat().m); }
void glLoadMatrixf(const GLfloat* m) { Context* c = Ctx(); if (!c || !m) { err(GL_INVALID_VALUE); return; } std::memcpy(c->curMat().m, m, 64); }
void glMultMatrixf(const GLfloat* m) { Context* c = Ctx(); if (!c || !m) { err(GL_INVALID_VALUE); return; } mulInto(c->curMat().m, m); }
void glPushMatrix(void) {
    Context* c = Ctx(); if (!c) return;
    unsigned mi = c->matrixMode; unsigned& d = c->stackDepth[mi];
    unsigned limit = mi == Context::PROJ ? 2 : mi == Context::TEXM ? 8 : 24;
    if (d + 1 >= limit) { err(GL_STACK_OVERFLOW); return; }
    unsigned slot = mi == Context::TEXM ? (c->activeUnit ? 3 : 1) : 0;
    c->stacks[mi][slot][d + 1] = c->stacks[mi][slot][d]; ++d;
}
void glPopMatrix(void) {
    Context* c = Ctx(); if (!c) return;
    unsigned mi = c->matrixMode; unsigned& d = c->stackDepth[mi];
    if (!d) { err(GL_STACK_UNDERFLOW); return; }
    --d;
}
void glTranslatef(GLfloat x, GLfloat y, GLfloat z) { Context* c = Ctx(); if (c) trans(c->curMat().m, x, y, z); }
void glRotatef(GLfloat ang, GLfloat x, GLfloat y, GLfloat z) {
    Context* c = Ctx(); if (!c) return;
    float l = std::sqrt(x * x + y * y + z * z); if (l < 1e-9f) return; x /= l; y /= l; z /= l;
    const float a = ang * 0.017453292519943295f, cs = std::cos(a), sn = std::sin(a), t = 1 - cs;
    float m[16]; ident(m);
    m[0] = t * x * x + cs; m[1] = t * x * y + sn * z; m[2] = t * x * z - sn * y;
    m[4] = t * x * y - sn * z; m[5] = t * y * y + cs; m[6] = t * y * z + sn * x;
    m[8] = t * x * z + sn * y; m[9] = t * y * z - sn * x; m[10] = t * z * z + cs;
    mulInto(c->curMat().m, m);
}
void glScalef(GLfloat x, GLfloat y, GLfloat z) { Context* c = Ctx(); if (!c) return; float m[16]; ident(m); m[0] = x; m[5] = y; m[10] = z; mulInto(c->curMat().m, m); }
void glFrustumf(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f) {
    Context* c = Ctx(); if (!c) return; if (n <= 0 || f <= 0 || l == r || b == t) { err(GL_INVALID_VALUE); return; }
    float m[16]{}; ident(m);
    m[0] = 2 * n / (r - l); m[5] = 2 * n / (t - b); m[8] = (r + l) / (r - l); m[9] = (t + b) / (t - b);
    m[10] = -(f + n) / (f - n); m[11] = -1; m[14] = -2 * f * n / (f - n); m[15] = 0;
    mulInto(c->curMat().m, m);
}
void glOrtho(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f) {
    Context* c = Ctx(); if (!c) return; if (l == r || b == t || n == f) { err(GL_INVALID_VALUE); return; }
    float m[16]; ident(m);
    m[0] = 2 / (r - l); m[5] = 2 / (t - b); m[10] = -2 / (f - n);
    m[12] = -(r + l) / (r - l); m[13] = -(t + b) / (t - b); m[14] = -(f + n) / (f - n);
    mulInto(c->curMat().m, m);
}
void glGetFloatv(GLenum pname, GLfloat* params) {
    Context* c = Ctx(); if (!c || !params) return;
    switch (pname) {
    case GL_MODELVIEW_MATRIX: std::memcpy(params, c->stacks[0][0][c->stackDepth[0]].m, 64); break;
    case GL_PROJECTION_MATRIX: std::memcpy(params, c->stacks[1][0][c->stackDepth[1]].m, 64); break;
    case GL_TEXTURE_MATRIX: std::memcpy(params, c->texMat(c->activeUnit).m, 64); break;
    case GL_CURRENT_COLOR: std::memcpy(params, c->curColor, 16); break;
    case GL_CURRENT_NORMAL: std::memcpy(params, c->curNormal, 12); break;
    case GL_CURRENT_TEXTURE_COORDS: std::memcpy(params, c->curTex[c->activeUnit], 16); break;
    case GL_DEPTH_RANGE: params[0] = c->depthRange[0]; params[1] = c->depthRange[1]; params[2] = 1; break;
    case GL_VIEWPORT: params[0] = float(c->vpX); params[1] = float(c->vpY); params[2] = float(c->vpW); params[3] = float(c->vpH); break;
    case GL_SCISSOR_BOX: params[0] = float(c->scX); params[1] = float(c->scY); params[2] = float(c->scW); params[3] = float(c->scH); break;
    case GL_COLOR_CLEAR_VALUE: std::memcpy(params, c->clearColor, 16); break;
    case GL_DEPTH_CLEAR_VALUE: params[0] = c->clearDepth; break;
    case GL_STENCIL_CLEAR_VALUE: params[0] = float(c->clearStencil); break;
    case GL_BLEND_COLOR: std::memcpy(params, c->blendColor, 16); break;
    case GL_ALPHA_REF: params[0] = c->alphaRef; break;
    case GL_POINT_SIZE: params[0] = c->pointSize; break;
    case GL_MODELVIEW_MATRIX + 0x10000: break;
    default: {
        // No mutual recursion with glGetIntegerv (would loop on unknown pname): only int-valued pnames handled there also arrive here via deliberate fallthrough cases above. Unknown -> INVALID_ENUM.
        err(GL_INVALID_ENUM);
        break; }
    }
}
void glGetIntegerv(GLenum pname, GLint* params) {
    Context* c = Ctx(); if (!c || !params) return;
    switch (pname) {
    case GL_MAX_TEXTURE_SIZE: params[0] = 1024; break;
    case GL_MAX_TEXTURE_UNITS: params[0] = 2; break;
    case GL_ACTIVE_TEXTURE: params[0] = int(GL_TEXTURE0 + c->activeUnit); break;
    case GL_TEXTURE_BINDING_2D: params[0] = int(c->boundTexture[c->activeUnit]); break;
    case GL_TEXTURE_2D_BINDING_OES: params[0] = int(c->boundTexture[c->activeUnit]); break;
    case GL_FRAMEBUFFER_BINDING_OES: params[0] = int(c->boundFramebuffer); break;
    case GL_RENDERBUFFER_BINDING_OES: params[0] = int(c->boundRenderbuffer); break;
    case GL_ARRAY_BUFFER_BINDING: params[0] = int(c->boundArrayBuffer); break;
    case GL_ELEMENT_ARRAY_BUFFER_BINDING: params[0] = int(c->boundElementBuffer); break;
    case GL_VIEWPORT: params[0] = c->vpX; params[1] = c->vpY; params[2] = c->vpW; params[3] = c->vpH; break;
    case GL_SCISSOR_BOX: params[0] = c->scX; params[1] = c->scY; params[2] = c->scW; params[3] = c->scH; break;
    case GL_BLEND_SRC: params[0] = int(c->blendSrc); break;
    case GL_BLEND_DST: params[0] = int(c->blendDst); break;
    case GL_BLEND_EQUATION: params[0] = int(c->blendEq); break;
    case GL_DEPTH_FUNC: params[0] = int(c->depthFunc); break;
    case GL_MATRIX_MODE: params[0] = c->matrixMode == 0 ? GL_MODELVIEW : c->matrixMode == 1 ? GL_PROJECTION : GL_TEXTURE; break;
    case GL_MAX_MODELVIEW_STACK_DEPTH: params[0] = 24; break;
    case GL_MAX_PROJECTION_STACK_DEPTH: params[0] = 2; break;
    case GL_MAX_TEXTURE_STACK_DEPTH: params[0] = 8; break;
    case GL_IMPLEMENTATION_COLOR_READ_FORMAT: params[0] = GL_RGBA; break;
    case GL_IMPLEMENTATION_COLOR_READ_TYPE: params[0] = GL_UNSIGNED_BYTE; break;
    case GL_ALPHA_REF: params[0] = int(c->alphaRef * 255); break;
    case GL_POINT_SIZE: params[0] = int(c->pointSize); break;
    case GL_ALIASED_POINT_SIZE_RANGE: params[0] = 1; params[1] = 16; break;
    case GL_ALIASED_LINE_WIDTH_RANGE: params[0] = 1; params[1] = 16; break;
    case GL_SMOOTH_POINT_SIZE_RANGE: params[0] = 1; params[1] = 16; break;
    case GL_SMOOTH_LINE_WIDTH_RANGE: params[0] = 1; params[1] = 16; break;
    case GL_MAX_RENDERBUFFER_SIZE_OES: params[0] = 1024; break;
    case GL_MAX_COLOR_ATTACHMENTS_OES: params[0] = 1; break;
    case GL_VERTEX_ARRAY_SIZE: params[0] = c->arrays[0].size; break;
    case GL_VERTEX_ARRAY_TYPE: params[0] = int(c->arrays[0].type); break;
    case GL_VERTEX_ARRAY_STRIDE: params[0] = c->arrays[0].stride; break;
    case GL_NORMAL_ARRAY_TYPE: params[0] = int(c->arrays[1].type); break;
    case GL_NORMAL_ARRAY_STRIDE: params[0] = c->arrays[1].stride; break;
    case GL_COLOR_ARRAY_SIZE: params[0] = c->arrays[2].size; break;
    case GL_COLOR_ARRAY_TYPE: params[0] = int(c->arrays[2].type); break;
    case GL_COLOR_ARRAY_STRIDE: params[0] = c->arrays[2].stride; break;
    case GL_TEXTURE_COORD_ARRAY_SIZE: params[0] = c->arrays[3].size; break;
    case GL_TEXTURE_COORD_ARRAY_TYPE: params[0] = int(c->arrays[3].type); break;
    case GL_TEXTURE_COORD_ARRAY_STRIDE: params[0] = c->arrays[3].stride; break;
    case GL_DEPTH_CLEAR_VALUE: params[0] = int(c->clearDepth * 1000000.f); break;
    case GL_STENCIL_CLEAR_VALUE: params[0] = c->clearStencil; break;
    case GL_STENCIL_FUNC: params[0] = int(c->stencilFunc); break;
    case GL_STENCIL_REF: params[0] = c->stencilRef; break;
    case GL_STENCIL_VALUE_MASK: params[0] = c->stencilMask; break;
    case GL_STENCIL_WRITEMASK: params[0] = c->stencilWriteMask; break;
    case GL_STENCIL_FAIL: params[0] = int(c->stencilFail); break;
    case GL_STENCIL_PASS_DEPTH_FAIL: params[0] = int(c->stencilPassZFail); break;
    case GL_STENCIL_PASS_DEPTH_PASS: params[0] = int(c->stencilPassZPass); break;
    default: err(GL_INVALID_ENUM); break;
    }
}
void glGetBooleanv(GLenum pname, GLboolean* params) {
    Context* c = Ctx(); if (!c || !params) return;
    switch (pname) {
    case GL_DEPTH_WRITEMASK: params[0] = c->depthMask ? GL_TRUE : GL_FALSE; break;
    case GL_COLOR_WRITEMASK: params[0] = c->colorMask[0]; params[1] = c->colorMask[1]; params[2] = c->colorMask[2]; params[3] = c->colorMask[3]; break;
    case GL_DEPTH_TEST: case GL_BLEND: case GL_SCISSOR_TEST: case GL_CULL_FACE: case GL_DITHER: case GL_LIGHTING:
    case GL_TEXTURE_2D: case GL_ALPHA_TEST: case GL_FOG: case GL_LOGIC_OP: case GL_STENCIL_TEST:
        params[0] = glIsEnabled(pname); break;
    case GL_VERTEX_ARRAY: params[0] = c->arrays[0].enabled; break;
    case GL_NORMAL_ARRAY: params[0] = c->arrays[1].enabled; break;
    case GL_COLOR_ARRAY: params[0] = c->arrays[2].enabled; break;
    case GL_TEXTURE_COORD_ARRAY: params[0] = c->arrays[3].enabled; break;
    default: { GLint iv[4]{}; GLenum save = c->error; c->error = 0; glGetIntegerv(pname, iv); if (c->error) { c->error = save; return; } c->error = save; for (int i = 0; i < 4; ++i) params[i] = iv[i] != 0; break; }
    }
}
void glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { Context* c = Ctx(); if (!c) return; c->curColor[0] = r; c->curColor[1] = g; c->curColor[2] = b; c->curColor[3] = a; }
void glColor4x(GLint r, GLint g, GLint b, GLint a) { glColor4f(r / 65536.f, g / 65536.f, b / 65536.f, a / 65536.f); }
void glColor3f(GLfloat r, GLfloat g, GLfloat b) { glColor4f(r, g, b, 1); }
void glColor3x(GLint r, GLint g, GLint b) { glColor4x(r, g, b, 0x10000); }
void glTexCoord2f(GLfloat s, GLfloat t) { Context* c = Ctx(); if (!c) return; c->curTex[c->activeUnit][0] = s; c->curTex[c->activeUnit][1] = t; }
void glTexCoord1f(GLfloat s) { Context* c = Ctx(); if (!c) return; c->curTex[c->activeUnit][0] = s; }
void glTexCoord3f(GLfloat s, GLfloat t, GLfloat r) { Context* c = Ctx(); if (!c) return; c->curTex[c->activeUnit][0] = s; c->curTex[c->activeUnit][1] = t; c->curTex[c->activeUnit][2] = r; }
void glTexCoord4f(GLfloat s, GLfloat t, GLfloat r, GLfloat q) { Context* c = Ctx(); if (!c) return; c->curTex[c->activeUnit][0] = s; c->curTex[c->activeUnit][1] = t; c->curTex[c->activeUnit][2] = r; c->curTex[c->activeUnit][3] = q; }
void glNormal3f(GLfloat x, GLfloat y, GLfloat z) { Context* c = Ctx(); if (!c) return; c->curNormal[0] = x; c->curNormal[1] = y; c->curNormal[2] = z; }
void glNormal3x(GLint x, GLint y, GLint z) { glNormal3f(x / 65536.f, y / 65536.f, z / 65536.f); }
void glEnableClientState(GLenum array) {
    Context* c = Ctx(); if (!c) return;
    switch (array) { case GL_VERTEX_ARRAY: c->arrays[0].enabled = true; break;
        case GL_NORMAL_ARRAY: c->arrays[1].enabled = true; break;
        case GL_COLOR_ARRAY: c->arrays[2].enabled = true; break;
        case GL_TEXTURE_COORD_ARRAY: if (c->activeUnit) c->texArray1Enabled = true; else c->arrays[3].enabled = true; break;
        case GL_POINT_SPRITE_OES: break; default: err(GL_INVALID_ENUM); return; }
}
void glDisableClientState(GLenum array) {
    Context* c = Ctx(); if (!c) return;
    switch (array) { case GL_VERTEX_ARRAY: c->arrays[0].enabled = false; break;
        case GL_NORMAL_ARRAY: c->arrays[1].enabled = false; break;
        case GL_COLOR_ARRAY: c->arrays[2].enabled = false; break;
        case GL_TEXTURE_COORD_ARRAY: if (c->activeUnit) c->texArray1Enabled = false; else c->arrays[3].enabled = false; break;
        case GL_POINT_SPRITE_OES: break; default: err(GL_INVALID_ENUM); return; }
}
static void setPtr(ClientArray& a, GLint size, GLenum type, GLsizei stride, const GLvoid* ptr, Context* c) {
    a.size = size; a.type = type; a.stride = stride;
    if (c->boundArrayBuffer) { a.buffer = c->boundArrayBuffer; a.offset = reinterpret_cast<GLsizeiptr>(ptr); a.ptr = nullptr; }
    else { a.buffer = 0; a.offset = 0; a.ptr = ptr; }
}
void glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid* ptr) { Context* c = Ctx(); if (!c) return; if (size < 2 || size > 4) { err(GL_INVALID_VALUE); return; } setPtr(c->arrays[0], size, type, stride, ptr, c); }
void glNormalPointer(GLenum type, GLsizei stride, const GLvoid* ptr) { Context* c = Ctx(); if (!c) return; setPtr(c->arrays[1], 3, type, stride, ptr, c); }
void glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid* ptr) { Context* c = Ctx(); if (!c) return; if (size < 3 || size > 4) { err(GL_INVALID_VALUE); return; } setPtr(c->arrays[2], size, type, stride, ptr, c); }
void glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid* ptr) {
    Context* c = Ctx(); if (!c) return; if (size < 2 || size > 4) { err(GL_INVALID_VALUE); return; }
    if (c->activeUnit) setPtr(c->texArray1, size, type, stride, ptr, c); else setPtr(c->arrays[3], size, type, stride, ptr, c);
}
void glDrawArrays(GLenum mode, GLint first, GLsizei count) { Emitter* e = Em(); if (!e) { err(GL_INVALID_OPERATION); return; } e->drawArrays(mode, first, count); }
void glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid* indices) {
    Context* c = Ctx(); Emitter* e = Em(); if (!c || !e) { err(GL_INVALID_OPERATION); return; }
    const GLvoid* idx = indices;
    if (c->boundElementBuffer) {
        Buffer* b = c->getBuffer(c->boundElementBuffer, false);
        if (!b || !b->cpu) { err(GL_INVALID_OPERATION); return; }
        idx = b->cpu + reinterpret_cast<std::size_t>(indices);
    }
    e->drawElements(mode, count, type, idx);
}
void glDrawTexiOES(GLint x, GLint y, GLint z, GLint w, GLint h) { Emitter* e = Em(); if (e) e->drawTex(float(x), float(y), float(z), float(w), float(h)); }
void glDrawTexfOES(GLfloat x, GLfloat y, GLfloat z, GLfloat w, GLfloat h) { Emitter* e = Em(); if (e) e->drawTex(x, y, z, w, h); }
void glDrawTexxOES(GLint x, GLint y, GLint z, GLint w, GLint h) { glDrawTexfOES(x / 65536.f, y / 65536.f, z / 65536.f, w / 65536.f, h / 65536.f); }
void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, GLvoid* pixels) {
    Emitter* e = Em(); if (!e) { err(GL_INVALID_OPERATION); return; }
    if (!e->readPixels(x, y, w, h, format, type, pixels)) err(GL_INVALID_OPERATION);
}
void glActiveTexture(GLenum tex) {
    Context* c = Ctx(); if (!c) return;
    if (tex == GL_TEXTURE0) c->activeUnit = 0; else if (tex == GL_TEXTURE1) c->activeUnit = 1;
    else if (tex >= GL_TEXTURE0 && tex <= GL_TEXTURE0 + 1) c->activeUnit = tex - GL_TEXTURE0; else err(GL_INVALID_ENUM);
}
void glClientActiveTexture(GLenum tex) { glActiveTexture(tex); }
GLboolean glIsTexture(GLuint texture) { Context* c = Ctx(); if (!c || !texture || texture >= 1024) return GL_FALSE; return c->textures[texture] && c->textures[texture]->complete ? GL_TRUE : GL_FALSE; }
void glGenTextures(GLsizei n, GLuint* textures) {
    Context* c = Ctx(); if (!c || n < 0) return;
    for (GLsizei i = 0; i < n; ++i) {
        GLuint id = 0;
        for (GLuint cand = 1; cand < 1024; ++cand) if (!c->textures[cand]) { id = cand; break; }
        if (!id) { textures[i] = 0; err(GL_OUT_OF_MEMORY); continue; }
        c->getTexture(id, true); textures[i] = id;
    }
}
void glDeleteTextures(GLsizei n, const GLuint* textures) {
    Context* c = Ctx(); if (!c || n < 0 || !textures) return;
    for (GLsizei i = 0; i < n; ++i) {
        GLuint id = textures[i]; if (!id || id >= 1024 || !c->textures[id]) continue;
        Texture* t = c->textures[id];
        if (c->backend && t->gpuAddr) c->backend->freeGpuMemory(t->gpuAddr, t->gpuBytes);
        for (unsigned u = 0; u < 2; ++u) if (c->boundTexture[u] == id) c->boundTexture[u] = 0;
        delete t; c->textures[id] = nullptr;
    }
    touchTex(c);
}
void glBindTexture(GLenum target, GLuint texture) {
    Context* c = Ctx(); if (!c) return;
    if (target != GL_TEXTURE_2D) { err(GL_INVALID_ENUM); return; }
    if (texture) { if (texture >= 1024) { err(GL_INVALID_VALUE); return; } c->getTexture(texture, true); }
    c->boundTexture[c->activeUnit] = texture; touchTex(c);
}
void glTexParameteri(GLenum target, GLenum pname, GLint param) {
    Context* c = Ctx(); if (!c) return; if (target != GL_TEXTURE_2D) { err(GL_INVALID_ENUM); return; }
    Texture* t = c->getTexture(c->boundTexture[c->activeUnit], true); setTexParamsHelper(t, pname, param); touchTex(c);
}
void glTexParameterf(GLenum target, GLenum pname, GLfloat param) { glTexParameteri(target, pname, int(param)); }
void glTexParameterfv(GLenum target, GLenum pname, const GLfloat* params) { if (params) glTexParameterf(target, pname, params[0]); }
void glTexParameteriv(GLenum target, GLenum pname, const GLint* params) { if (params) glTexParameteri(target, pname, params[0]); }
void glGetTexParameteriv(GLenum target, GLenum pname, GLint* params) {
    Context* c = Ctx(); if (!c || !params) return; (void)target;
    Texture* t = c->getTexture(c->boundTexture[c->activeUnit], false);
    if (!t) { params[0] = 0; return; }
    switch (pname) { case GL_TEXTURE_MAG_FILTER: params[0] = t->magFilter; break; case GL_TEXTURE_MIN_FILTER: params[0] = t->minFilter; break;
        case GL_TEXTURE_WRAP_S: params[0] = t->wrapS; break; case GL_TEXTURE_WRAP_T: params[0] = t->wrapT; break;
        case GL_TEXTURE_BASE_LEVEL: params[0] = t->baseLevel; break; case GL_TEXTURE_MAX_LEVEL: params[0] = t->maxLevel; break;
        case GL_GENERATE_MIPMAP_OES: params[0] = t->generateMipmap ? GL_TRUE : GL_FALSE; break;
        default: params[0] = 0; break; }
}
void glGetTexParameterfv(GLenum target, GLenum pname, GLfloat* params) { GLint v = 0; glGetTexParameteriv(target, pname, &v); if (params) params[0] = float(v); }
bool setupLevel(Context* c, Texture* t, GLint level, GLsizei w, GLsizei h, GLenum format, GLenum type, const GLvoid* pixels, bool sub, GLint xo, GLint yo) {
    if (!t || level < 0 || level >= 12 || w <= 0 || h <= 0) { err(GL_INVALID_VALUE); return false; }
    if (!sub) {
        t->width = unsigned(w); t->height = unsigned(h);
        t->storedW = potNeeded(t->width); t->storedH = potNeeded(t->height);
        t->picaFormat = picaFormatFor(format, type);
        t->bitsPerPixel = picaBits(t->picaFormat);
        t->levels = 1;
        for (auto& l : t->level) { std::free(l.rgba); std::free(l.etc); l.rgba = nullptr; l.etc = nullptr; l.w = l.h = 0; l.isEtc = false; }
    }
    unsigned lw = sub ? t->level[level].w : unsigned(w), lh = sub ? t->level[level].h : unsigned(h);
    if (sub) {
        if (!lw || !lh) { err(GL_INVALID_OPERATION); return false; }
        if (xo < 0 || yo < 0 || xo + w > GLint(lw) || yo + h > GLint(lh)) { err(GL_INVALID_VALUE); return false; }
    }
    if (t->picaFormat == 12 || t->picaFormat == 13) {
        if (sub) { err(GL_INVALID_OPERATION); return false; } // ETC1 blocks are 4x4-tiled; byte-offset subimage would corrupt. Guests use full TexImage for ETC1.
        // ETC1: caller bytes are GL-linear 4x4 blocks; the PICA sampler expects
        // 8x8-tile order (host texel(): tile=(y>>3)*(across>>3)+(x>>3), block in
        // tile = (y>>2&1)*2+(x>>2&1), y flipped). Retile here at stored dims.
        std::size_t bytes = levelSizeBytes(t->storedW >> level, t->storedH >> level, t->picaFormat);
        if (!sub) { t->level[level].etc = static_cast<std::uint8_t*>(std::malloc(bytes)); if (!t->level[level].etc) { err(GL_OUT_OF_MEMORY); return false; } std::memset(t->level[level].etc, 0, bytes); }
        if (pixels) {
            if (sub) { std::memcpy(t->level[level].etc + (std::size_t(yo) * t->level[level].w + xo) * (t->picaFormat == 13 ? 2 : 1), pixels, std::size_t(w) * h * (t->picaFormat == 13 ? 2 : 1)); }
            else {
                const unsigned W = t->storedW >> level, H = t->storedH >> level;
                const unsigned across = W < 8 ? 8 : W;
                const unsigned blk = t->picaFormat == 13 ? 16 : 8;
                const unsigned nbX = unsigned(w) / 4, nbY = unsigned(h) / 4;
                const std::uint8_t* src = static_cast<const std::uint8_t*>(pixels);
                for (unsigned by = 0; by < nbY; ++by) for (unsigned bx = 0; bx < nbX; ++bx) {
                    const unsigned mx = 4 * bx, my = H - 1 - 4 * by;
                    const unsigned tile = (my >> 3) * (across >> 3) + (mx >> 3);
                    const unsigned block = (my >> 2 & 1) * 2 + (mx >> 2 & 1);
                    std::memcpy(t->level[level].etc + std::size_t(tile * 4 + block) * blk,
                                src + std::size_t(by * nbX + bx) * blk, blk);
                }
            }
        }
        t->level[level].w = t->storedW >> level; t->level[level].h = t->storedH >> level; t->level[level].isEtc = true; t->level[level].etcBytes = bytes;
        t->complete = true; t->dirty = true; touchTex(c); return true;
    }
    std::uint8_t* rgba = static_cast<std::uint8_t*>(std::malloc(std::size_t(lw) * lh * 4));
    if (!rgba) { err(GL_OUT_OF_MEMORY); return false; }
    if (sub && t->level[level].rgba) std::memcpy(rgba, t->level[level].rgba, std::size_t(lw) * lh * 4);
    else if (sub) std::memset(rgba, 0, std::size_t(lw) * lh * 4);
    if (!pixels) { std::memset(rgba, 0, std::size_t(lw) * lh * 4); }
    if (pixels) {
        std::uint8_t* tmp = static_cast<std::uint8_t*>(std::malloc(std::size_t(w) * h * 4));
        if (!tmp) { std::free(rgba); err(GL_OUT_OF_MEMORY); return false; }
        if (!convertToRGBA(format, type, unsigned(w), unsigned(h), pixels, tmp)) { std::free(tmp); std::free(rgba); err(GL_INVALID_ENUM); return false; }
        for (GLsizei y = 0; y < h; ++y) std::memcpy(rgba + (std::size_t(yo + y) * lw + xo) * 4, tmp + std::size_t(y) * w * 4, std::size_t(w) * 4);
        std::free(tmp);
    }
    std::free(t->level[level].rgba); t->level[level].rgba = rgba; t->level[level].w = lw; t->level[level].h = lh;
    t->level[level].isEtc = false;
    t->complete = true; t->dirty = true;
    if (!sub && t->generateMipmap) { /* deferred to upload */ }
    touchTex(c); return true;
}
void glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei w, GLsizei h, GLint border, GLenum format, GLenum type, const GLvoid* pixels) {
    Context* c = Ctx(); if (!c) return; if (target != GL_TEXTURE_2D) { err(GL_INVALID_ENUM); return; }
    Texture* t = c->getTexture(c->boundTexture[c->activeUnit], true);
    if (!setupLevel(c, t, level, w, h, format, type, pixels, false, 0, 0)) return;
    (void)internalformat; (void)border;
    if (c->backend) uploadTexture(*c->backend, *t);
    if (Emitter* e = Em()) e->texCacheDirty = true;
}
void glTexSubImage2D(GLenum target, GLint level, GLint xo, GLint yo, GLsizei w, GLsizei h, GLenum format, GLenum type, const GLvoid* pixels) {
    Context* c = Ctx(); if (!c) return; if (target != GL_TEXTURE_2D) { err(GL_INVALID_ENUM); return; }
    Texture* t = c->getTexture(c->boundTexture[c->activeUnit], false);
    if (!t) { err(GL_INVALID_OPERATION); return; }
    if (!setupLevel(c, t, level, w, h, format, type, pixels, true, xo, yo)) return;
    if (c->backend) uploadTexture(*c->backend, *t);
    if (Emitter* e = Em()) e->texCacheDirty = true;
}
void glCopyTexImage2D(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei w, GLsizei h, GLint border) {
    Context* c = Ctx(); if (!c) return; (void)internalformat; (void)border;
    std::uint8_t* buf = static_cast<std::uint8_t*>(std::malloc(std::size_t(w) * h * 4));
    if (!buf) { err(GL_OUT_OF_MEMORY); return; }
    Emitter* e = Em();
    if (!e || !e->readPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, buf)) { std::free(buf); err(GL_INVALID_OPERATION); return; }
    glTexImage2D(target, level, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
    std::free(buf);
}
void glCopyTexSubImage2D(GLenum target, GLint level, GLint xo, GLint yo, GLint x, GLint y, GLsizei w, GLsizei h) {
    Context* c = Ctx(); if (!c) return;
    std::uint8_t* buf = static_cast<std::uint8_t*>(std::malloc(std::size_t(w) * h * 4));
    if (!buf) { err(GL_OUT_OF_MEMORY); return; }
    Emitter* e = Em();
    if (!e || !e->readPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, buf)) { std::free(buf); err(GL_INVALID_OPERATION); return; }
    glTexSubImage2D(target, level, xo, yo, w, h, GL_RGBA, GL_UNSIGNED_BYTE, buf);
    std::free(buf);
}
void glCompressedTexImage2D(GLenum target, GLint level, GLenum internalformat, GLsizei w, GLsizei h, GLint border, GLsizei imageSize, const GLvoid* data) {
    Context* c = Ctx(); if (!c || !data) return;
    if (internalformat == GL_ETC1_RGB8_OES) {
        Texture* t = c->getTexture(c->boundTexture[c->activeUnit], true);
        t->width = unsigned(w); t->height = unsigned(h); t->storedW = potNeeded(unsigned(w)); t->storedH = potNeeded(unsigned(h));
        t->picaFormat = 12; t->bitsPerPixel = 4; t->levels = 1;
        const std::size_t bytes = levelSizeBytes(t->storedW, t->storedH, 12);
        std::free(t->level[0].etc);
        t->level[0].isEtc = true; t->level[0].etcBytes = bytes;
        t->level[0].etc = static_cast<std::uint8_t*>(std::calloc(1, bytes));
        if (!t->level[0].etc) { err(GL_OUT_OF_MEMORY); return; }
        const unsigned across = t->storedW < 8 ? 8 : t->storedW;
        const unsigned nbX = unsigned(w) / 4, nbY = unsigned(h) / 4;
        const auto* src = static_cast<const std::uint8_t*>(data);
        for (unsigned by = 0; by < nbY; ++by) for (unsigned bx = 0; bx < nbX; ++bx) {
            const unsigned mx = 4 * bx, my = t->storedH - 1 - 4 * by;
            const unsigned tile = (my >> 3) * (across >> 3) + (mx >> 3);
            const unsigned block = (my >> 2 & 1) * 2 + (mx >> 2 & 1);
            std::memcpy(t->level[0].etc + std::size_t(tile * 4 + block) * 8,
                        src + std::size_t(by * nbX + bx) * 8, 8);
        }
        t->level[0].w = t->storedW; t->level[0].h = t->storedH; t->complete = true; t->dirty = true;
        if (c->backend) uploadTexture(*c->backend, *t);
        if (Emitter* e = Em()) e->texCacheDirty = true;
        return;
    }
    const bool pvrtc4 = internalformat == GL_COMPRESSED_RGB_PVRTC_4BPPV1_IMG || internalformat == GL_COMPRESSED_RGBA_PVRTC_4BPPV1_IMG;
    const bool pvrtc2 = internalformat == GL_COMPRESSED_RGB_PVRTC_2BPPV1_IMG || internalformat == GL_COMPRESSED_RGBA_PVRTC_2BPPV1_IMG;
    if (!pvrtc4 && !pvrtc2) { err(GL_INVALID_ENUM); return; }
    std::uint8_t* rgba = static_cast<std::uint8_t*>(std::malloc(std::size_t(w) * h * 4));
    if (!rgba) { err(GL_OUT_OF_MEMORY); return; }
    int rc = nova_pvrtc_decompress(data, pvrtc2 ? 1 : 0, unsigned(w), unsigned(h), rgba);
    if (!rc) { std::free(rgba); err(GL_INVALID_OPERATION); return; }
    glTexImage2D(target, level, GL_RGBA, w, h, border, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    std::free(rgba);
}
void glCompressedTexSubImage2D(GLenum target, GLint level, GLint xo, GLint yo, GLsizei w, GLsizei h, GLenum format, GLsizei imageSize, const GLvoid* data) {
    (void)target; (void)level; (void)xo; (void)yo; (void)w; (void)h; (void)format; (void)imageSize; (void)data;
    err(GL_INVALID_OPERATION); // PVRTC subimages not used by CM7 guests; decode+subimage would need full-surface readback.
}
void glGenerateMipmapOES(GLenum target) {
    Context* c = Ctx(); if (!c) return; (void)target;
    Texture* t = c->getTexture(c->boundTexture[c->activeUnit], false); if (!t) { err(GL_INVALID_OPERATION); return; }
    t->generateMipmap = true;
    if (c->backend) uploadTexture(*c->backend, *t);
    if (Emitter* e = Em()) e->texCacheDirty = true;
}
void glTexEnvf(GLenum target, GLenum pname, GLfloat param) {
    GLfloat v[4]{param, 0, 0, 0};
    glTexEnvfv(target, pname, v);
}
void glTexEnvfv(GLenum target, GLenum pname, const GLfloat* params) {
    Context* c = Ctx(); if (!c || !params) return; (void)target;
    TexEnvState& s = c->texEnv[c->activeUnit];
    switch (pname) { case GL_TEXTURE_ENV_MODE: s.mode = GLenum(params[0]); break;
        case GL_TEXTURE_ENV_COLOR: std::memcpy(s.color, params, 16); break;
        case GL_COMBINE_RGB: s.combineRGB = GLenum(params[0]); break;
        case GL_COMBINE_ALPHA: s.combineAlpha = GLenum(params[0]); break;
        case GL_RGB_SCALE: s.rgbScale = params[0]; break; case GL_ALPHA_SCALE: s.alphaScale = params[0]; break;
        case GL_SRC0_RGB: s.srcRGB[0] = GLenum(params[0]); break; case GL_SRC1_RGB: s.srcRGB[1] = GLenum(params[0]); break; case GL_SRC2_RGB: s.srcRGB[2] = GLenum(params[0]); break;
        case GL_SRC0_ALPHA: s.srcAlpha[0] = GLenum(params[0]); break; case GL_SRC1_ALPHA: s.srcAlpha[1] = GLenum(params[0]); break; case GL_SRC2_ALPHA: s.srcAlpha[2] = GLenum(params[0]); break;
        case GL_OPERAND0_RGB: s.opRGB[0] = GLenum(params[0]); break; case GL_OPERAND1_RGB: s.opRGB[1] = GLenum(params[0]); break; case GL_OPERAND2_RGB: s.opRGB[2] = GLenum(params[0]); break;
        case GL_OPERAND0_ALPHA: s.opAlpha[0] = GLenum(params[0]); break; case GL_OPERAND1_ALPHA: s.opAlpha[1] = GLenum(params[0]); break; case GL_OPERAND2_ALPHA: s.opAlpha[2] = GLenum(params[0]); break;
        default: break; }
}
void glTexEnvi(GLenum target, GLenum pname, GLint param) {
    Context* c = Ctx(); if (!c) return; (void)target;
    TexEnvState& s = c->texEnv[c->activeUnit];
    GLfloat f = float(param);
    auto scaleOf = [](GLint p) -> GLfloat { return p == 2 || p == 131072 ? 2.f : p == 4 || p == 262144 ? 4.f : 1.f; };
    switch (pname) { case GL_TEXTURE_ENV_MODE: s.mode = GLenum(param); break;
        case GL_COMBINE_RGB: s.combineRGB = GLenum(param); break; case GL_COMBINE_ALPHA: s.combineAlpha = GLenum(param); break;
        case GL_RGB_SCALE: s.rgbScale = scaleOf(param); break;
        case GL_ALPHA_SCALE: s.alphaScale = scaleOf(param); break;
        case GL_SRC0_RGB: s.srcRGB[0] = GLenum(param); break; case GL_SRC1_RGB: s.srcRGB[1] = GLenum(param); break; case GL_SRC2_RGB: s.srcRGB[2] = GLenum(param); break;
        case GL_SRC0_ALPHA: s.srcAlpha[0] = GLenum(param); break; case GL_SRC1_ALPHA: s.srcAlpha[1] = GLenum(param); break; case GL_SRC2_ALPHA: s.srcAlpha[2] = GLenum(param); break;
        case GL_OPERAND0_RGB: s.opRGB[0] = GLenum(param); break; case GL_OPERAND1_RGB: s.opRGB[1] = GLenum(param); break; case GL_OPERAND2_RGB: s.opRGB[2] = GLenum(param); break;
        case GL_OPERAND0_ALPHA: s.opAlpha[0] = GLenum(param); break; case GL_OPERAND1_ALPHA: s.opAlpha[1] = GLenum(param); break; case GL_OPERAND2_ALPHA: s.opAlpha[2] = GLenum(param); break;
        default: glTexEnvfv(target, pname, &f); break; }
}
void glTexEnviv(GLenum target, GLenum pname, const GLint* params) { if (params) glTexEnvi(target, pname, params[0]); }
void glGetTexEnvfv(GLenum target, GLenum pname, GLfloat* params) {
    Context* c = Ctx(); if (!c || !params) return; (void)target;
    const TexEnvState& s = c->texEnv[c->activeUnit];
    switch (pname) { case GL_TEXTURE_ENV_MODE: params[0] = float(s.mode); break;
        case GL_TEXTURE_ENV_COLOR: std::memcpy(params, s.color, 16); break;
        case GL_COMBINE_RGB: params[0] = float(s.combineRGB); break; case GL_COMBINE_ALPHA: params[0] = float(s.combineAlpha); break;
        default: params[0] = 0; break; }
}
void glGenBuffers(GLsizei n, GLuint* buffers) {
    Context* c = Ctx(); if (!c || n < 0) return;
    for (GLsizei i = 0; i < n; ++i) {
        GLuint id = 0; for (GLuint cand = 1; cand < 256; ++cand) if (!c->buffers[cand]) { id = cand; break; }
        if (!id) { buffers[i] = 0; err(GL_OUT_OF_MEMORY); continue; }
        c->getBuffer(id, true); buffers[i] = id;
    }
}
void glDeleteBuffers(GLsizei n, const GLuint* buffers) {
    Context* c = Ctx(); if (!c || n < 0 || !buffers) return;
    for (GLsizei i = 0; i < n; ++i) {
        GLuint id = buffers[i]; if (!id || id >= 256 || !c->buffers[id]) continue;
        Buffer* b = c->buffers[id];
        if (c->backend && b->gpuAddr) c->backend->freeGpuMemory(b->gpuAddr, b->gpuBytes ? b->gpuBytes : b->bytes);
        if (c->boundArrayBuffer == id) c->boundArrayBuffer = 0;
        if (c->boundElementBuffer == id) c->boundElementBuffer = 0;
        delete b; c->buffers[id] = nullptr;
    }
}
GLboolean glIsBuffer(GLuint buffer) { Context* c = Ctx(); return c && buffer && buffer < 256 && c->buffers[buffer] ? GL_TRUE : GL_FALSE; }
void glBindBuffer(GLenum target, GLuint buffer) {
    Context* c = Ctx(); if (!c) return;
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) { err(GL_INVALID_ENUM); return; }
    if (buffer) { if (buffer >= 256) { err(GL_INVALID_VALUE); return; } c->getBuffer(buffer, true); }
    if (target == GL_ARRAY_BUFFER) c->boundArrayBuffer = buffer; else c->boundElementBuffer = buffer;
}
void glBufferData(GLenum target, GLsizeiptr size, const GLvoid* data, GLenum usage) {
    Context* c = Ctx(); if (!c || size < 0) return;
    GLuint id = target == GL_ARRAY_BUFFER ? c->boundArrayBuffer : c->boundElementBuffer;
    if (!id) { err(GL_INVALID_OPERATION); return; }
    Buffer* b = c->getBuffer(id, true); if (!b) return;
    if (b->gpuAddr && c->backend) c->backend->freeGpuMemory(b->gpuAddr, b->gpuBytes);
    b->gpuAddr = 0; b->bytes = std::size_t(size); b->gpuBytes = std::size_t(size) ? std::size_t(size) : 128; b->usage = usage;
    delete[] b->cpu; b->cpu = new (std::nothrow) std::uint8_t[std::size_t(size) ? std::size_t(size) : 1];
    if (!b->cpu) { err(GL_OUT_OF_MEMORY); return; }
    if (data && size) std::memcpy(b->cpu, data, std::size_t(size));
    else if (size) std::memset(b->cpu, 0, std::size_t(size));
    if (c->backend) {
        void* host = nullptr; b->gpuAddr = c->backend->allocGpuMemory(b->gpuBytes, 128, &host);
        if (b->gpuAddr && host && size) { std::memcpy(host, b->cpu, std::size_t(size)); c->backend->flushCpuWrites(host, std::size_t(size)); }
    }
}
void glBufferSubData(GLenum target, GLsizeiptr offset, GLsizeiptr size, const GLvoid* data) {
    Context* c = Ctx(); if (!c || !data) return;
    GLuint id = target == GL_ARRAY_BUFFER ? c->boundArrayBuffer : c->boundElementBuffer;
    Buffer* b = id ? c->getBuffer(id, false) : nullptr;
    if (!b || !b->cpu || offset < 0 || size < 0 || std::size_t(offset + size) > b->bytes) { err(GL_INVALID_VALUE); return; }
    std::memcpy(b->cpu + offset, data, std::size_t(size));
    if (c->backend && b->gpuAddr) { void* host = c->backend->hostPtr(b->gpuAddr); if (host) { std::memcpy(static_cast<std::uint8_t*>(host) + offset, data, std::size_t(size)); c->backend->flushCpuWrites(static_cast<std::uint8_t*>(host) + offset, std::size_t(size)); } }
}
GLvoid* glMapBufferOES(GLenum target, GLenum access) {
    Context* c = Ctx(); if (!c) return nullptr; (void)access;
    GLuint id = target == GL_ARRAY_BUFFER ? c->boundArrayBuffer : c->boundElementBuffer;
    Buffer* b = id ? c->getBuffer(id, false) : nullptr;
    return b ? b->cpu : nullptr;
}
GLboolean glUnmapBufferOES(GLenum target) {
    Context* c = Ctx(); if (!c) return GL_FALSE;
    GLuint id = target == GL_ARRAY_BUFFER ? c->boundArrayBuffer : c->boundElementBuffer;
    Buffer* b = id ? c->getBuffer(id, false) : nullptr;
    if (!b || !b->cpu) return GL_FALSE;
    if (c->backend && b->gpuAddr) { void* host = c->backend->hostPtr(b->gpuAddr); if (host) { std::memcpy(host, b->cpu, b->bytes); c->backend->flushCpuWrites(host, b->bytes); } }
    return GL_TRUE;
}
void glGetBufferParameteriv(GLenum target, GLenum pname, GLint* params) {
    Context* c = Ctx(); if (!c || !params) return;
    GLuint id = target == GL_ARRAY_BUFFER ? c->boundArrayBuffer : c->boundElementBuffer;
    Buffer* b = id ? c->getBuffer(id, false) : nullptr;
    if (pname == GL_BUFFER_SIZE) params[0] = b ? int(b->bytes) : 0;
    else if (pname == GL_BUFFER_USAGE) params[0] = b ? int(b->usage) : 0;
    else params[0] = 0;
}
static void rebuildFbo(Context* c, Framebuffer& fb) {
    if (!c || !c->backend) return;
    if (fb.hasTarget) { /* keep alloc; freed on reattach/destroy below */ }
    Target t{}; bool have = false;
    if (fb.colorTex) {
        Texture* tx = c->getTexture(fb.colorTex, false);
        if (tx && tx->complete) { t.color = tx->gpuAddr ? tx->gpuAddr : 0; t.width = u16(tx->storedW); t.height = u16(tx->storedH);
            t.format = tx->picaFormat; // texture picaFormat and target format share host unpack() numbering (0,1,2,3,4)
            t.rotated = false; have = true; }
    }
    const unsigned dw = have ? t.width : 0, dh = have ? t.height : 0;
    Target newOwned{}; bool haveOwned = false;
    auto depthFor = [&](unsigned w, unsigned h) -> u32 {
        if (!w) return 0;
        if (fb.ownedAllocated && fb.ownedDepth.width == w && fb.ownedDepth.height == h) {
            newOwned = fb.ownedDepth; haveOwned = true; return newOwned.depth;
        }
        newOwned = c->backend->allocateTarget(u16(w), u16(h), 0); haveOwned = true;
        return newOwned.depth;
    };
    if (fb.depthTex) {
        Texture* tx = c->getTexture(fb.depthTex, false);
        if (tx && tx->complete) t.depth = tx->gpuAddr;
    }
    if (fb.colorRb) {
        Renderbuffer& rb = c->renderbuffers[fb.colorRb & 63];
        if (rb.allocated && rb.id == fb.colorRb && !have) { t.color = rb.target.color; t.width = u16(rb.w); t.height = u16(rb.h); t.format = rb.target.format; t.rotated = false; have = true; }
    }
    if (fb.depthRb) {
        Renderbuffer& rb = c->renderbuffers[fb.depthRb & 63];
        if (rb.allocated && rb.id == fb.depthRb) t.depth = rb.target.color;
    }
    if (!have && fb.depthRb) {
        Renderbuffer& rb = c->renderbuffers[fb.depthRb & 63];
        if (rb.allocated && rb.id == fb.depthRb) { t.width = u16(rb.w); t.height = u16(rb.h); t.format = 0; t.rotated = false; have = true; }
    }
    if (!have && !t.depth) { if (fb.ownedAllocated) { c->backend->freeTarget(fb.ownedDepth); fb.ownedAllocated = false; } fb.hasTarget = false; return; }
    if (!t.depth && dw) t.depth = depthFor(dw, dh);
    if (!have) { t.width = t.width ? t.width : 256; t.height = t.height ? t.height : 256; }
    if (fb.ownedAllocated && (!haveOwned || newOwned.color != fb.ownedDepth.color))
        c->backend->freeTarget(fb.ownedDepth);
    fb.ownedDepth = newOwned; fb.ownedAllocated = haveOwned;
    fb.target = t; fb.hasTarget = true;
}
void glGenFramebuffersOES(GLsizei n, GLuint* framebuffers) {
    Context* c = Ctx(); if (!c || n < 0) return;
    for (GLsizei i = 0; i < n; ++i) {
        GLuint id = 0; for (GLuint cand = 1; cand < 64; ++cand) if (!c->framebuffers[cand].id) { id = cand; break; }
        if (!id) { framebuffers[i] = 0; err(GL_OUT_OF_MEMORY); continue; }
        c->framebuffers[id] = Framebuffer{}; c->framebuffers[id].id = id; framebuffers[i] = id;
    }
}
void glDeleteFramebuffersOES(GLsizei n, const GLuint* framebuffers) {
    Context* c = Ctx(); if (!c || n < 0 || !framebuffers) return;
    for (GLsizei i = 0; i < n; ++i) {
        GLuint id = framebuffers[i]; if (!id || id >= 64) continue;
        Framebuffer& fb = c->framebuffers[id];
        if (c->backend && fb.ownedAllocated) c->backend->freeTarget(fb.ownedDepth);
        fb = Framebuffer{};
        if (c->boundFramebuffer == id) c->boundFramebuffer = 0;
    }
}
GLboolean glIsFramebufferOES(GLuint framebuffer) { Context* c = Ctx(); return c && framebuffer && framebuffer < 64 && c->framebuffers[framebuffer].id ? GL_TRUE : GL_FALSE; }
void glBindFramebufferOES(GLenum target, GLuint framebuffer) {
    Context* c = Ctx(); if (!c) return;
    if (target != GL_FRAMEBUFFER_OES && target != GL_DRAW_FRAMEBUFFER_OES && target != GL_READ_FRAMEBUFFER_OES) { err(GL_INVALID_ENUM); return; }
    if (framebuffer && framebuffer >= 64) { err(GL_INVALID_VALUE); return; }
    c->boundFramebuffer = framebuffer; c->fbBindingTarget = target;
    if (Emitter* e = Em()) { Target t = e->currentTarget(); (void)t; }
}
void glGenRenderbuffersOES(GLsizei n, GLuint* renderbuffers) {
    Context* c = Ctx(); if (!c || n < 0) return;
    for (GLsizei i = 0; i < n; ++i) {
        GLuint id = 0; for (GLuint cand = 1; cand < 64; ++cand) if (!c->renderbuffers[cand].id) { id = cand; break; }
        if (!id) { renderbuffers[i] = 0; err(GL_OUT_OF_MEMORY); continue; }
        c->renderbuffers[id] = Renderbuffer{}; c->renderbuffers[id].id = id; renderbuffers[i] = id;
    }
}
void glDeleteRenderbuffersOES(GLsizei n, const GLuint* renderbuffers) {
    Context* c = Ctx(); if (!c || n < 0 || !renderbuffers) return;
    for (GLsizei i = 0; i < n; ++i) {
        GLuint id = renderbuffers[i]; if (!id || id >= 64) continue;
        Renderbuffer& rb = c->renderbuffers[id];
        if (c->backend && rb.allocated) c->backend->freeTarget(rb.target);
        rb = Renderbuffer{};
        if (c->boundRenderbuffer == id) c->boundRenderbuffer = 0;
    }
}
GLboolean glIsRenderbufferOES(GLuint renderbuffer) { Context* c = Ctx(); return c && renderbuffer && renderbuffer < 64 && c->renderbuffers[renderbuffer].id ? GL_TRUE : GL_FALSE; }
void glBindRenderbufferOES(GLenum target, GLuint renderbuffer) {
    Context* c = Ctx(); if (!c) return;
    if (target != GL_RENDERBUFFER_OES) { err(GL_INVALID_ENUM); return; }
    if (renderbuffer && renderbuffer >= 64) { err(GL_INVALID_VALUE); return; }
    c->boundRenderbuffer = renderbuffer;
}
void glRenderbufferStorageOES(GLenum target, GLenum internalformat, GLsizei w, GLsizei h) {
    Context* c = Ctx(); if (!c) return; (void)target;
    if (!c->boundRenderbuffer) { err(GL_INVALID_OPERATION); return; }
    Renderbuffer& rb = c->renderbuffers[c->boundRenderbuffer & 63];
    if (rb.allocated && c->backend) c->backend->freeTarget(rb.target);
    rb.w = unsigned(w); rb.h = unsigned(h); rb.internal = internalformat;
    u32 pfmt = 0; // internal numbering (see backend.hpp Target.format)
    if (internalformat == GL_RGB565_OES) pfmt = 3; else if (internalformat == GL_RGBA4_OES) pfmt = 4;
    else if (internalformat == GL_RGB5_A1_OES) pfmt = 2;
    else if (internalformat == GL_RGB8_OES) pfmt = 1;
    if (w > 0 && h > 0 && c->backend) {
        rb.target = c->backend->allocateTarget(u16(potNeeded(unsigned(w))), u16(potNeeded(unsigned(h))), pfmt);
        rb.allocated = true;
    }
}
void glFramebufferTexture2DOES(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level) {
    Context* c = Ctx(); if (!c) return; (void)target;
    if (textarget != GL_TEXTURE_2D && textarget != 0) { err(GL_INVALID_ENUM); return; }
    if (!c->boundFramebuffer) { err(GL_INVALID_OPERATION); return; }
    Framebuffer& fb = c->framebuffers[c->boundFramebuffer & 63];
    if (attachment == GL_COLOR_ATTACHMENT0_OES) { fb.colorTex = texture; fb.colorLevel = level; }
    else if (attachment == GL_DEPTH_ATTACHMENT_OES) fb.depthTex = texture;
    else if (attachment == GL_STENCIL_ATTACHMENT_OES) fb.stencilTex = texture;
    else { err(GL_INVALID_ENUM); return; }
    rebuildFbo(c, fb);
}
void glFramebufferRenderbufferOES(GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer) {
    Context* c = Ctx(); if (!c) return; (void)target; (void)renderbuffertarget;
    if (!c->boundFramebuffer) { err(GL_INVALID_OPERATION); return; }
    Framebuffer& fb = c->framebuffers[c->boundFramebuffer & 63];
    if (attachment == GL_COLOR_ATTACHMENT0_OES) { fb.colorRb = renderbuffer; }
    else if (attachment == GL_DEPTH_ATTACHMENT_OES) fb.depthRb = renderbuffer;
    else if (attachment == GL_STENCIL_ATTACHMENT_OES) fb.stencilRb = renderbuffer;
    else { err(GL_INVALID_ENUM); return; }
    rebuildFbo(c, fb);
}
GLenum glCheckFramebufferStatusOES(GLenum target) {
    Context* c = Ctx(); if (!c) return GL_FRAMEBUFFER_UNSUPPORTED_OES; (void)target;
    if (!c->boundFramebuffer) return GL_FRAMEBUFFER_COMPLETE_OES;
    const Framebuffer& fb = c->framebuffers[c->boundFramebuffer & 63];
    if (!fb.hasTarget) return GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT_OES;
    if (!fb.target.color && !fb.depthRb && !fb.colorTex && !fb.colorRb) return GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT_OES;
    if (fb.colorTex && !c->getTexture(fb.colorTex, false)) return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_OES;
    return GL_FRAMEBUFFER_COMPLETE_OES;
}
void glGetFramebufferAttachmentParameterivOES(GLenum target, GLenum attachment, GLenum pname, GLint* params) {
    Context* c = Ctx(); if (!c || !params) return; (void)target;
    const Framebuffer& fb = c->boundFramebuffer ? c->framebuffers[c->boundFramebuffer & 63] : Framebuffer{};
    switch (pname) { case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE_OES: params[0] = (attachment == GL_COLOR_ATTACHMENT0_OES && (fb.colorTex || fb.colorRb)) ? (fb.colorTex ? GL_TEXTURE : GL_RENDERBUFFER_OES) : attachment == GL_DEPTH_ATTACHMENT_OES && fb.depthRb ? GL_RENDERBUFFER_OES : GL_NONE; break;
        case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME_OES: params[0] = attachment == GL_COLOR_ATTACHMENT0_OES ? int(fb.colorTex ? fb.colorTex : fb.colorRb) : attachment == GL_DEPTH_ATTACHMENT_OES ? int(fb.depthTex ? fb.depthTex : fb.depthRb) : 0; break;
        case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL_OES: params[0] = int(fb.colorLevel); break;
        default: params[0] = 0; break; }
}
void glGetRenderbufferParameterivOES(GLenum target, GLenum pname, GLint* params) {
    Context* c = Ctx(); if (!c || !params) return; (void)target;
    const Renderbuffer& rb = c->boundRenderbuffer ? c->renderbuffers[c->boundRenderbuffer & 63] : Renderbuffer{};
    switch (pname) { case GL_RENDERBUFFER_WIDTH_OES: params[0] = int(rb.w); break; case GL_RENDERBUFFER_HEIGHT_OES: params[0] = int(rb.h); break;
        case GL_RENDERBUFFER_INTERNAL_FORMAT_OES: params[0] = int(rb.internal); break;
        case GL_RENDERBUFFER_RED_SIZE_OES: params[0] = 8; break; case GL_RENDERBUFFER_GREEN_SIZE_OES: params[0] = 8; break;
        case GL_RENDERBUFFER_BLUE_SIZE_OES: params[0] = 8; break; case GL_RENDERBUFFER_ALPHA_SIZE_OES: params[0] = 8; break;
        case GL_RENDERBUFFER_DEPTH_SIZE_OES: params[0] = 24; break; case GL_RENDERBUFFER_STENCIL_SIZE_OES: params[0] = 8; break;
        default: params[0] = 0; break; }
}
void glClipPlanef(GLenum plane, const GLfloat* equation) { (void)plane; (void)equation; }
void glClipPlane(GLenum plane, const GLdouble* equation) { (void)plane; (void)equation; }
void glFogf(GLenum pname, GLfloat param) {
    Context* c = Ctx(); if (!c) return;
    switch (pname) { case GL_FOG_DENSITY: c->fogDensity = param; break; case GL_FOG_START: c->fogStart = param; break; case GL_FOG_END: c->fogEnd = param; break;
        case GL_FOG_MODE: c->fogMode = GLenum(param); break; default: err(GL_INVALID_ENUM); return; }
}
void glFogfv(GLenum pname, const GLfloat* params) {
    Context* c = Ctx(); if (!c || !params) return;
    if (pname == GL_FOG_COLOR) std::memcpy(c->fogColor, params, 16);
    else glFogf(pname, params[0]);
}
void glFogx(GLenum pname, GLint param) { glFogf(pname, param / 65536.f); }
void glFogxv(GLenum pname, const GLint* params) {
    if (!params) return;
    if (pname == GL_FOG_COLOR) {
        GLfloat c[4]{params[0] / 65536.f, params[1] / 65536.f, params[2] / 65536.f, params[3] / 65536.f};
        glFogfv(pname, c);
    } else {
        GLfloat v[4]{params[0] / 65536.f, 0, 0, 0};
        glFogfv(pname, v);
    }
}
void glLightf(GLenum light, GLenum pname, GLfloat param) {
    Context* c = Ctx(); if (!c || light < GL_LIGHT0 || light > GL_LIGHT7) { err(GL_INVALID_ENUM); return; }
    Light& L = c->lights[light - GL_LIGHT0];
    switch (pname) { case GL_SPOT_EXPONENT: L.spotExp = param; break; case GL_SPOT_CUTOFF: L.spotCut = param; break;
        case GL_CONSTANT_ATTENUATION: L.atten[0] = param; break; case GL_LINEAR_ATTENUATION: L.atten[1] = param; break; case GL_QUADRATIC_ATTENUATION: L.atten[2] = param; break;
        default: err(GL_INVALID_ENUM); return; }
}
void glLightfv(GLenum light, GLenum pname, const GLfloat* params) {
    Context* c = Ctx(); if (!c || !params || light < GL_LIGHT0 || light > GL_LIGHT7) { err(GL_INVALID_ENUM); return; }
    Light& L = c->lights[light - GL_LIGHT0];
    switch (pname) { case GL_AMBIENT: std::memcpy(L.ambient, params, 16); break; case GL_DIFFUSE: std::memcpy(L.diffuse, params, 16); break;
        case GL_SPECULAR: std::memcpy(L.specular, params, 16); break; case GL_POSITION: std::memcpy(L.position, params, 16); break;
        case GL_SPOT_DIRECTION: L.spotDir[0] = params[0]; L.spotDir[1] = params[1]; L.spotDir[2] = params[2]; break;
        default: glLightf(light, pname, params[0]); return; }
}
void glLightx(GLenum light, GLenum pname, GLint param) { glLightf(light, pname, param / 65536.f); }
void glLightxv(GLenum light, GLenum pname, const GLint* params) { if (params) { GLfloat f[4]; for (int i = 0; i < 4; ++i) f[i] = params[i] / 65536.f; glLightfv(light, pname, f); } }
void glLightModelf(GLenum pname, GLfloat param) { (void)pname; (void)param; }
void glLightModelfv(GLenum pname, const GLfloat* params) {
    Context* c = Ctx(); if (!c || !params) return;
    if (pname == GL_LIGHT_MODEL_AMBIENT) std::memcpy(c->lightModelAmbient, params, 16);
}
void glLightModelx(GLenum pname, GLint param) { glLightModelf(pname, param / 65536.f); }
void glLightModelxv(GLenum pname, const GLint* params) { if (params) { GLfloat f[4]; for (int i = 0; i < 4; ++i) f[i] = params[i] / 65536.f; glLightModelfv(pname, f); } }
void glMaterialf(GLenum face, GLenum pname, GLfloat param) {
    Context* c = Ctx(); if (!c) return; (void)face;
    if (pname == GL_SHININESS) c->matShininess = param;
    else err(GL_INVALID_ENUM);
}
void glMaterialfv(GLenum face, GLenum pname, const GLfloat* params) {
    Context* c = Ctx(); if (!c || !params) return; (void)face;
    switch (pname) { case GL_AMBIENT: std::memcpy(c->matAmbient, params, 16); break; case GL_DIFFUSE: std::memcpy(c->matDiffuse, params, 16); break;
        case GL_SPECULAR: std::memcpy(c->matSpecular, params, 16); break; case GL_EMISSION: std::memcpy(c->matEmission, params, 16); break;
        case GL_AMBIENT_AND_DIFFUSE: std::memcpy(c->matAmbient, params, 16); std::memcpy(c->matDiffuse, params, 16); break;
        case GL_SHININESS: c->matShininess = params[0]; break; default: err(GL_INVALID_ENUM); return; }
}
void glMaterialx(GLenum face, GLenum pname, GLint param) { glMaterialf(face, pname, param / 65536.f); }
void glMaterialxv(GLenum face, GLenum pname, const GLint* params) { if (params) { GLfloat f[4]; for (int i = 0; i < 4; ++i) f[i] = params[i] / 65536.f; glMaterialfv(face, pname, f); } }
void glColorMaterial(GLenum face, GLenum mode) {
    Context* c = Ctx(); if (!c) return; c->colorMaterial = true; c->colorMaterialFace = face; c->colorMaterialMode = mode;
}
void glShadeModel(GLenum mode) { Context* c = Ctx(); if (c) c->shadeModel = mode; }
void glStencilFunc(GLenum f, GLint ref, GLuint mask) { Context* c = Ctx(); if (!c) return; c->stencilFunc = f; c->stencilRef = ref; c->stencilMask = GLint(mask); }
void glStencilOp(GLenum fail, GLenum zfail, GLenum zpass) { Context* c = Ctx(); if (!c) return; c->stencilFail = fail; c->stencilPassZFail = zfail; c->stencilPassZPass = zpass; }
void glStencilMask(GLuint mask) { Context* c = Ctx(); if (c) c->stencilWriteMask = GLint(mask); }
void glPointParameterf(GLenum pname, GLfloat param) { Context* c = Ctx(); if (c && pname == GL_POINT_SIZE) c->pointSize = param; }
void glPointParameterfv(GLenum pname, const GLfloat* params) { if (params) glPointParameterf(pname, params[0]); }
void glPointParameterx(GLenum pname, GLint param) { glPointParameterf(pname, param / 65536.f); }
void glPointParameterxv(GLenum pname, const GLint* params) { if (params) glPointParameterf(pname, params[0] / 65536.f); }
// Extension no-ops / stubs used by guests
void glEGLImageTargetTexture2DOES(GLenum target, GLeglImageOES image) { (void)target; (void)image; err(GL_INVALID_OPERATION); }
void glEGLImageTargetRenderbufferStorageOES(GLenum target, GLeglImageOES image) { (void)target; (void)image; err(GL_INVALID_OPERATION); }
void glTexStorage2DEXT(GLenum target, GLsizei levels, GLenum internalformat, GLsizei w, GLsizei h) {
    Context* c = Ctx(); if (!c) return; (void)target; (void)levels;
    if (w <= 0 || h <= 0) { err(GL_INVALID_VALUE); return; }
    Texture* t = c->getTexture(c->boundTexture[c->activeUnit], true); if (!t) return;
    // Allocate immutable storage as zeroed RGBA8 (levels>0 mipmaps generated on upload when generateMipmap). ETC storage via glCompressedTexImage2D remains the path for compressed data.
    (void)internalformat;
    setupLevel(c, t, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, nullptr, false, 0, 0);
    t->complete = true; t->dirty = true;
    if (c->backend) uploadTexture(*c->backend, *t);
    if (Emitter* e = Em()) e->texCacheDirty = true;
}
void glTexStorage2D(GLenum target, GLsizei levels, GLenum internalformat, GLsizei w, GLsizei h) { glTexStorage2DEXT(target, levels, internalformat, w, h); }
void glDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei instancecount) { (void)instancecount; glDrawArrays(mode, first, count); }
void glDrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, const GLvoid* indices, GLsizei instancecount) { (void)instancecount; glDrawElements(mode, count, type, indices); }
// init helpers (not GL entry points)
} // extern "C"
namespace gles1 {
// One-call bring-up used by the Android EGL shim / host tests: creates a
// Context wired to the backend and a static Emitter registered as current.
// Returns the Emitter (owned by this TU, lives until gles1Shutdown()).
Emitter* gles1Init(GpuBackend* be) {
    if (!be) return nullptr;
    Context* c = createContext(be); if (!c) return nullptr;
    setCurrentContext(c);
    static Emitter em; static bool haveEm = false;
    if (haveEm) em.shutdown();
    if (!em.init(be, c)) { destroyContext(c); setCurrentContext(nullptr); return nullptr; }
    haveEm = true;
    setCurrentEmitter(&em);
    return &em;
}
void gles1Shutdown() {
    Emitter* e = currentEmitter();
    if (e) { e->shutdown(); setCurrentEmitter(nullptr); }
    Context* c = currentContext();
    if (c) { destroyContext(c); setCurrentContext(nullptr); }
}
} // namespace gles1
