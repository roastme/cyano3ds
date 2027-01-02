#include "gles1_emit.hpp"
#include "../citrogx/src/words.hpp"
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <array>
using namespace citrogx;

namespace gles1 {
namespace {
Emitter* gCurE = nullptr;
typedef float Row4[4];

void identM(float m[16]) { for (int i = 0; i < 16; ++i) m[i] = 0; m[0] = m[5] = m[10] = m[15] = 1; }
void mulm(const float* a, const float* b, float* o) { // column-major a*b
    float r[16];
    for (int c = 0; c < 4; ++c) for (int w = 0; w < 4; ++w) {
        float s = 0; for (int k = 0; k < 4; ++k) s += a[k * 4 + w] * b[c * 4 + k]; r[c * 4 + w] = s;
    }
    std::memcpy(o, r, 64);
}
void rowOf(const float* m, int r, Row4 o) { o[0] = m[r]; o[1] = m[r + 4]; o[2] = m[r + 8]; o[3] = m[r + 12]; }
float clampf1(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
u32 packC(const float c[4]) {
    auto b = [](float v) { return u32(long(clampf1(v) * 255.f + 0.5f)); };
    return b(c[0]) | b(c[1]) << 8 | b(c[2]) << 16 | b(c[3]) << 24;
}
unsigned pcmp(GLenum f) {
    switch (f) { case GL_NEVER: return 0; case GL_ALWAYS: return 1; case GL_EQUAL: return 2;
        case GL_NOTEQUAL: return 3; case GL_LESS: return 4; case GL_LEQUAL: return 5;
        case GL_GREATER: return 6; case GL_GEQUAL: return 7; default: return 1; }
}
unsigned pact(GLenum a) {
    switch (a) { case GL_KEEP: return 0; case GL_ZERO: return 1; case GL_REPLACE: return 2;
        case GL_INCR: return 3; case GL_DECR: return 4; case GL_INVERT: return 5; default: return 0; }
}
unsigned pfac(GLenum f) { // Factor: Zero0 One1 Src2 1-Src3 Dst4 1-Dst5 SrcA6 1-SrcA7 DstA8 1-DstA9
    switch (f) { case GL_ZERO: return 0; case GL_ONE: return 1; case GL_SRC_COLOR: return 2;
        case GL_ONE_MINUS_SRC_COLOR: return 3; case GL_DST_COLOR: return 4;
        case GL_ONE_MINUS_DST_COLOR: return 5; case GL_SRC_ALPHA: return 6;
        case GL_ONE_MINUS_SRC_ALPHA: return 7; case GL_DST_ALPHA: return 8;
        case GL_ONE_MINUS_DST_ALPHA: return 9; case GL_SRC_ALPHA_SATURATE: return 6;
        case GL_CONSTANT_COLOR: return 1; default: return 1; } // constants approximated (see header note)
}
float len3(const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
[[maybe_unused]] float len3u(const float* v) { return len3(v); }
unsigned morton(unsigned x, unsigned y) {
    auto sp = [](unsigned v) { return (v & 1) | (v & 2) << 1 | (v & 4) << 2; };
    return sp(x) | sp(y) << 1;
}
struct PackedVertex { // memory order = attribute order 0..4 (see emitDrawArraysWords)
    float pos[3]; std::uint8_t col[4]; float tc0[2]; float tc1[2]; float nrm[3];
};
static_assert(sizeof(PackedVertex) == 44, "packed vertex layout");
void nmatOf(const float* mv, Row4 rows[3]) { // inverse-transpose of upper 3x3
    const float a[3][3] = {{mv[0], mv[4], mv[8]}, {mv[1], mv[5], mv[9]}, {mv[2], mv[6], mv[10]}};
    float cof[3][3] = {
        {a[1][1] * a[2][2] - a[1][2] * a[2][1], a[1][2] * a[2][0] - a[1][0] * a[2][2], a[1][0] * a[2][1] - a[1][1] * a[2][0]},
        {a[0][2] * a[2][1] - a[0][1] * a[2][2], a[0][0] * a[2][2] - a[0][2] * a[2][0], a[0][1] * a[2][0] - a[0][0] * a[2][1]},
        {a[0][1] * a[1][2] - a[0][2] * a[1][1], a[0][2] * a[1][0] - a[0][0] * a[1][2], a[0][0] * a[1][1] - a[0][1] * a[1][0]}};
    const float det = a[0][0] * cof[0][0] + a[0][1] * cof[0][1] + a[0][2] * cof[0][2];
    const float inv = det != 0 ? 1.f / det : 0.f;
    for (int r = 0; r < 3; ++r) { for (int c = 0; c < 3; ++c) rows[r][c] = (det ? cof[r][c] * inv : a[r][c]); rows[r][3] = 0; }
    if (!det) for (int r = 0; r < 3; ++r) rowOf(mv, r, rows[r]);
}
} // namespace

Emitter* currentEmitter() { return gCurE; }
void setCurrentEmitter(Emitter* e) { gCurE = e; }

bool Emitter::init(GpuBackend* b, Context* c) {
    be = b; ctx = c; listCap = 1 << 18;
    list = new (std::nothrow) u32[listCap];
    if (!list) return false;
    ownList = true;
    std::memset(uniMask, 0, sizeof uniMask);
    cachedEntry = 0xFFFFFFFFu; cachedTargetColor = 0xFFFFFFFFu; texCacheDirty = true;
    return true;
}
void Emitter::shutdown() { if (ownList) delete[] list; list = nullptr; delete[] progFast; delete[] progLit; }

bool Emitter::ensureProgram(bool lit) {
    if (!be || !ctx) return false;
    if (progLoaded && ((lit && progLit) || (!lit && progFast))) return true;
    static const unsigned char* blobs[2]; static std::size_t sizes[2]; static bool once = false;
    if (!once) { once = true;
#include "shaders/gles1_fast.inc"
#include "shaders/gles1_lit.inc"
        blobs[0] = gles1_fast_shbin; sizes[0] = sizeof(gles1_fast_shbin);
        blobs[1] = gles1_lit_shbin; sizes[1] = sizeof(gles1_lit_shbin); }
    const unsigned cap = 1 << 14;
    u32* buf = new (std::nothrow) u32[cap]; if (!buf) return false;
    u32 entry = 0;
    unsigned n = be->loadVertexProgram(lit ? blobs[1] : blobs[0], lit ? sizes[1] : sizes[0], 0, buf, cap, &entry);
    if (!n) { delete[] buf; return false; }
    if (lit) { delete[] progLit; progLit = buf; progLitWords = n; progLitEntry = entry; }
    else { delete[] progFast; progFast = buf; progFastWords = n; progFastEntry = entry; }
    progLoaded = true; return true;
}

bool Emitter::beginList() {
    if (!list || !ctx || !be) return false;
    ctx->stateRev++;
    std::memset(uniMask, 0, sizeof uniMask);
    cacheBlend = cacheAlpha = cacheDepth = 0xFFFFFFFFu; cacheScissorNone = 0xFFFFFFFFu;
    cacheCull = cacheLogic = cacheColorOp = 0xFFFFFFFFu;
    cacheStencilTest = cacheStencilOp = 0xFFFFFFFFu;
    cacheUnitCfg = 0xFFFFFFFFu; cachedEntry = 0xFFFFFFFFu;
    cacheAccess = cacheBools = 0xFFFFFFFFu;
    cachedTargetColor = cachedTargetDepth = 0xFFFFFFFFu;
    cachedTexAddr[0] = cachedTexAddr[1] = 0xFFFFFFFFu;
    cachedTexFmt[0] = cachedTexFmt[1] = 0xFFFFFFFFu;
    texCacheDirty = true; overflowDraws = 0;
    return true;
}
Target Emitter::currentTarget() const {
    if (!ctx) return Target{};
    if (ctx->boundFramebuffer && ctx->framebuffers[ctx->boundFramebuffer & 63].hasTarget &&
        (ctx->boundFramebuffer & 63) == ctx->boundFramebuffer)
        return ctx->framebuffers[ctx->boundFramebuffer].target;
    if (!ctx->screenInit && ctx->backend) {
        const_cast<Context*>(ctx)->screenTarget = ctx->backend->defaultTarget();
        const_cast<Context*>(ctx)->screenInit = true;
    }
    return ctx->screenTarget;
}
u32 Emitter::targetFormatWord() const { return currentTarget().format << 16; }
void Emitter::bindTargetFromFBO() { /* currentTarget() resolves dynamically */ }
void Emitter::flushTarget() {
    if (!list) return;
    Words w(list + listWords, list + listCap);
    w.one(reg::PictureFlush, 1);
    listWords += w.size();
}
void Emitter::invalidateTexCache() {
    if (!list) return;
    Words w(list + listWords, list + listCap);
    w.one(reg::UnitConfig, 1u << 16, 4);
    listWords += w.size();
    texCacheDirty = false;
}
void Emitter::finishListImpl() {
    if (!list || !be) return;
    Words w(list + listWords, list + listCap);
    w.one(reg::PictureFlush, 1);
    w.one(reg::PictureInvalidate, 1);
    w.finish();
    listWords += w.size();
    lastSeq = be->submitList(list, listWords);
    if (be->isSynchronous()) be->waitCompletion(lastSeq);
    listWords = 0;
}
void Emitter::finishList() { finishListImpl(); }
void Emitter::flushFinish() { if (be) be->waitCompletion(lastSeq); }
void Emitter::emitFramePrologue() {
    if (!list || !ctx || !be) return;
    Target t = currentTarget();
    Words w(list + listWords, list + listCap);
    if (t.color != cachedTargetColor || t.depth != cachedTargetDepth) {
        const u32 size = 0x01000000u | u32(t.height - 1) << 12 | t.width;
        w.one(reg::PictureInvalidate, 1);
        const u32 place[3]{t.depth >> 3, t.color >> 3, size};
        w.run(reg::DepthPlace, place, 3); // DepthPlace=0x11C, ColorPlace=0x11D, RenderSize=0x11E (run covers it)
        w.one(reg::ColorFormat, targetFormatWord());
        w.one(reg::DepthFormat, 3);
        w.one(reg::PictureBlock32, 0);
        cachedTargetColor = t.color; cachedTargetDepth = t.depth;
    }
    // Access map: painter start uses {15,15,3,3}; keep color read/write always.
    const u32 access[4]{15, 15, 3, 3};
    if (cacheAccess != 0x03030F0Fu) {
        w.one(reg::PictureFlush, 1);
        w.one(reg::PictureInvalidate, 1);
        w.run(reg::ColorRead, access, 4);
        // Hardware colour/depth write enables (0x113/0x115): the host model
        // gates every fragment write on them and they reset to 0, so without
        // these nothing renders at all. Mask 1: only bit0 is the enable.
        w.one(0x113, 1, 1); // PixelWriteEnable
        w.one(0x115, 1, 1); // DepthWriteEnable
        cacheAccess = 0x03030F0F;
    }
    w.one(reg::ClipPlane, 0);
    w.one(reg::DepthMapEnable, 1);
    const u32 dm[2]{float24(-1.f), 0};
    w.run(reg::DepthMapScale, dm, 2);
    w.one(reg::FogColor, packC(ctx->fogColor));
    const float vpW = ctx->vpW > 0 ? float(ctx->vpW) : 400.f;
    const float vpH = ctx->vpH > 0 ? float(ctx->vpH) : 240.f;
    const float hw = t.rotated ? vpH : vpW, hh = t.rotated ? vpW : vpH;
    const u32 vp[4]{float24(hw / 2), float31(2.f / hw) << 1, float24(hh / 2), float31(2.f / hh) << 1};
    w.run(reg::ViewportWidth, vp, 4);
    int placeX = ctx->vpX, placeY = ctx->vpY;
    if (t.rotated) { int lx = int(vpH) - (placeY + int(vpH)); int ly = int(vpW) - (placeX + int(vpW)); placeX = lx; placeY = ly; }
    w.one(reg::ViewportPlace, u32(placeY & 0x3FF) << 16 | u32(placeX & 0x3FF));
    listWords += w.size();
    emitState(); emitTextures(); emitUniforms();
}
void Emitter::emitState() {
    if (!list || !ctx) return;
    Words w(list + listWords, list + listCap);
    Target t = currentTarget();
    // Cull
    u32 cull = 0;
    if (ctx->enCull) cull = (ctx->cullFace == GL_FRONT) ? 2 : (ctx->cullFace == GL_FRONT_AND_BACK) ? 3 : 1;
    if (ctx->frontFace == GL_CW) cull ^= 3;
    if (cull != cacheCull) { w.one(reg::FaceCulling, cull); cacheCull = cull; }
    // Blend / logic
    const u32 blend = u32(pfac(ctx->blendSrc)) << 16 | u32(pfac(ctx->blendDst)) << 20 |
                      u32(pfac(ctx->blendSrc)) << 24 | u32(pfac(ctx->blendDst)) << 28;
    if (!ctx->enBlend) { if (cacheBlend != 0x01010000u) { w.one(reg::BlendFunction, 0x01010000u); cacheBlend = 0x01010000u; } }
    else if (blend != cacheBlend) { w.one(reg::BlendFunction, blend); cacheBlend = blend; }
    w.one(reg::BlendColor, packC(ctx->blendColor));
    const unsigned lop = ctx->logicOp == GL_COPY ? 0 : 2;
    u32 cop = ctx->enLogicOp ? (0x00E40200u | lop) : 0x00E40100u; // BLEND_FUNC select vs LOGIC_OP
    if (cop != cacheColorOp) { w.one(reg::ColorOperation, cop, 7); cacheColorOp = cop; }
    if (ctx->enLogicOp && lop != cacheLogic) { w.one(reg::LogicOperation, lop); cacheLogic = lop; }
    // Alpha test (depth-word style: enable bit + func + ref<<8)
    u32 at = ctx->enAlphaTest ? (1u | pcmp(ctx->alphaFunc) << 4 | u32(clampf1(ctx->alphaRef) * 255.f + 0.5f) << 8) : 0x10u;
    if (at != cacheAlpha) { w.one(reg::AlphaTest, at); cacheAlpha = at; }
    // DepthColorMask: bit0 enable, func<<4, color mask>>8 (R=1,G=2,B=4,A=8 careful order), depth write bit12
    u32 cm = 0; if (ctx->colorMask[0]) cm |= 1; if (ctx->colorMask[1]) cm |= 2;
    if (ctx->colorMask[2]) cm |= 4;
    if (ctx->colorMask[3]) cm |= 8;
    u32 dw = 1u | pcmp(ctx->depthFunc) << 4 | cm << 8 | (ctx->depthMask ? 0x1000u : 0);
    if (!ctx->enDepthTest) dw = cm << 8 | (ctx->depthMask ? 0x1000u : 0);
    if (dw != cacheDepth) { w.one(reg::DepthColorMask, dw); cacheDepth = dw; }
    // Stencil
    if (ctx->enStencil) {
        u32 st = 1u | pcmp(ctx->stencilFunc) << 4 | u32(ctx->stencilWriteMask & 255) << 8 |
                 u32(ctx->stencilRef & 255) << 16 | u32(ctx->stencilMask & 255) << 24;
        u32 so = pact(ctx->stencilFail) << 4 | pact(ctx->stencilPassZFail) << 8 | pact(ctx->stencilPassZPass) << 16;
        if (st != cacheStencilTest) { w.one(reg::StencilTest, st); cacheStencilTest = st; }
        if (so != cacheStencilOp) { w.one(reg::StencilOperation, so); cacheStencilOp = so; }
    } else if (cacheStencilTest != 0) { w.one(reg::StencilTest, 0); cacheStencilTest = 0; }
    // Scissor
    if (ctx->enScissor) {
        int sx = ctx->scX, sy = ctx->scY, sw = ctx->scW, sh = ctx->scH;
        if (t.rotated) {
            int lx = ctx->vpY + sy;
            int ly = int(t.height) - 1 - (ctx->vpX + sx + sw - 1);
            const u32 words2[3]{3, u32(ly & 0x3FF) << 16 | u32(lx & 0x3FF),
                                u32((ly + sw - 1) & 0x3FF) << 16 | u32((lx + sh - 1) & 0x3FF)};
            w.run(reg::ScissorMode, words2, 3);
        } else {
            const u32 words2[3]{3, u32(sx & 0x3FF) << 16 | u32(sy & 0x3FF),
                                u32((sx + sw - 1) & 0x3FF) << 16 | u32((sy + sh - 1) & 0x3FF)};
            w.run(reg::ScissorMode, words2, 3);
        }
    } else {
        w.one(reg::ScissorMode, 0);
    }
    listWords += w.size(); (void)0;
}
void Emitter::emitTextures() {
    if (!list || !ctx || !be) return;
    bool any = false;
    for (unsigned u = 0; u < 2; ++u) if (ctx->texEnabled[u]) any = true;
    TevProgram prog = compileTexEnv(ctx->texEnv, ctx->texEnabled, 2);
    Words w(list + listWords, list + listCap);
    bool changed = texCacheDirty;
    for (unsigned u = 0; u < 2; ++u) {
        if (!ctx->texEnabled[u]) continue;
        Texture* tex = ctx->getTexture(ctx->boundTexture[u], false);
        if (!tex) continue;
        const unsigned wlog = tex->storedW >= 8 ? unsigned(__builtin_ctz(tex->storedW)) : 3;
        const unsigned hlog = tex->storedH >= 8 ? unsigned(__builtin_ctz(tex->storedH)) : 3;
        const unsigned levels = tex->complete ? tex->levels : 1;
        const unsigned mips = levels > 1 ? std::min(levels - 1, (unsigned(tex->baseLevel) + 7) / 8) : 0;
        auto wrapOf = [](GLint v) -> unsigned {
            if (v == GL_REPEAT) return 2;
            if (v == GL_MIRRORED_REPEAT) return 3;
            return 0; };
        const u32 v[6]{packC(tex->border),
            1u << (16 + wlog) | 1u << hlog,
            u32(tex->magFilter == GL_LINEAR) << 1 | u32(tex->minFilter == GL_LINEAR || tex->minFilter == GL_LINEAR_MIPMAP_LINEAR || tex->minFilter == GL_LINEAR_MIPMAP_NEAREST) << 2 |
                (tex->picaFormat == 12 || tex->picaFormat == 13 ? 1u << 5 : 0u) |
                wrapOf(tex->wrapT) << 8 | wrapOf(tex->wrapS) << 12, // divided/projective bit28=0
            levels ? u32(mips) << 16 : 0,
            tex->gpuAddr >> 3, tex->picaFormat};
        const unsigned base = reg::kUnitBorder[u];
        u32* kept = unitKept + 6 * u;
        unsigned first = 6, last = 0;
        for (unsigned i = 0; i < 5; ++i) if (v[i] != kept[i]) { first = std::min(first, i); last = i; }
        if (first <= last) w.run(base + first, v + first, last - first + 1);
        if (v[5] != kept[5]) w.one(reg::kUnitType[u], v[5]);
        if (v[4] != cachedTexAddr[u] || v[5] != cachedTexFmt[u]) {
            if (v[4] == cachedTexAddr[u] && cachedTexAddr[u] != 0xFFFFFFFFu) changed = true;
            if (cachedTexAddr[u] != 0xFFFFFFFFu) changed = true;
            cachedTexAddr[u] = v[4]; cachedTexFmt[u] = v[5];
        }
        std::memcpy(kept, v, sizeof v);
    }
    u32 unitsMask = prog.unitsMask;
    u32 cfg = unitsMask | (unitsMask ? 1u << 12 : 0);
    if (cfg != cacheUnitCfg) { w.one(reg::UnitConfig, cfg, 0xB); cacheUnitCfg = cfg; }
    // TEV stages
    for (unsigned i = 0; i < 6; ++i) {
        const u32 x[5]{prog.stage[i].source, prog.stage[i].operand, prog.stage[i].combiner,
                       prog.stage[i].constant, prog.stage[i].scale};
        u32* kept = stageKept + 5 * i;
        unsigned first = 5, last = 0;
        for (unsigned k = 0; k < 5; ++k) if (x[k] != kept[k]) { first = std::min(first, k); last = k; }
        if (first <= last) w.run(reg::kStage[i] + first, x + first, last - first + 1);
        std::memcpy(kept, x, sizeof x);
    }
    w.one(reg::CombinerBuffer, u32(prog.bufferUpdate & 15) << 8 | u32((prog.bufferUpdate >> 4) & 15) << 12 | (ctx->enFog ? 5u : 0u), 7);
    w.one(reg::CombinerBufferColor, prog.bufferColor);
    if (ctx->enFog) { // Hardware fog table (CombinerUpdate mode 5): entry/2047 = share of fragment color kept.
        w.one(0x0E6, 0); // FogIndex
        for (unsigned i = 0; i < 128; ++i) {
            const float d = float(i) / 128.f;
            float share = 1.f;
            if (ctx->fogMode == GL_LINEAR_FOG) share = ctx->fogEnd > ctx->fogStart ? (ctx->fogEnd - d) / (ctx->fogEnd - ctx->fogStart) : 1.f;
            else if (ctx->fogMode == GL_EXP2) { const float e = ctx->fogDensity * d; share = std::exp(-e * e); }
            else share = std::exp(-ctx->fogDensity * d);
            share = share < 0 ? 0 : share > 1 ? 1 : share;
            w.one(0x0E8, u32(share * 2047.f + 0.5f) << 13); // FogData: start<<13, step 0
        }
    }
    if (changed) {
        w.one(reg::PictureFlush, 1);
        w.one(reg::UnitConfig, 1u << 16, 4);
        texCacheDirty = false;
    }
    listWords += w.size(); (void)any;
}
void Emitter::emitUniforms() {
    if (!list || !ctx) return;
    Target t = currentTarget();
    const Mat4& mv = ctx->stacks[0][0][ctx->stackDepth[0]];
    const Mat4& pr = ctx->stacks[1][0][ctx->stackDepth[1]];
    float mvp[16]; mulm(pr.m, mv.m, mvp);
    // Map GL clip Z in [-w, +w] (near=-w, far=+w) to PICA200 clip Z in [-w, 0] (near=0, far=-w): z' = -0.5*(z + w).
    for (int c = 0; c < 4; ++c) mvp[2 + 4 * c] = -0.5f * (mvp[2 + 4 * c] + mvp[3 + 4 * c]);
    if (t.rotated) { // Swap MVP rows 0/1 like Painter::sendProjection (row-major proj): new0=old1, new1=-old0. mvp is column-major, row r={mvp[r],mvp[4+r],mvp[8+r],mvp[12+r]}.
        float r0[4], r1[4]; rowOf(mvp, 0, r0); rowOf(mvp, 1, r1);
        for (int c = 0; c < 4; ++c) { mvp[0 + 4 * c] = r1[c]; mvp[1 + 4 * c] = -r0[c]; } } // row r slots are {r,4+r,8+r,12+r}
    Row4 rows[80]{}; unsigned nrows = 0;
    auto pushRow = [&](const float r[4]) { std::memcpy(rows[nrows++], r, 16); };
    auto pushMat = [&](const float* m, bool rotTop) {
        Row4 r; rowOf(m, 0, r); if (rotTop && t.rotated) { float row1[4]; rowOf(m, 1, row1); pushRow(row1); float neg[4] = {-r[0], -r[1], -r[2], -r[3]}; pushRow(neg); }
        else pushRow(r);
        rowOf(m, 1, r); if (!rotTop || !t.rotated) pushRow(r);
        rowOf(m, 2, r); pushRow(r); rowOf(m, 3, r); pushRow(r); };
    const bool lit = ctx->enLighting;
    // Rows 0..3 MVP, 4..6 tex0(mat3), 7..9 tex1
    pushMat(mvp, false);
    for (unsigned u = 0; u < 2; ++u) {
        const Mat4& tm = ctx->texMat(u);
        Texture* tex = ctx->boundTexture[u] ? ctx->getTexture(ctx->boundTexture[u], false) : nullptr;
        const float sx = tex && tex->width ? float(tex->width) / float(tex->storedW) : 1.f;
        const float sy = tex && tex->height ? float(tex->height) / float(tex->storedH) : 1.f;
        for (int r = 0; r < 3; ++r) { Row4 rr; rowOf(tm.m, r, rr); rr[0] *= sx; rr[1] *= sy; pushRow(rr); }
    }
    if (!lit) {
        float fog[4]{0, 0, 0, 0};
        if (ctx->enFog && ctx->fogEnd > ctx->fogStart) {
            const float by = 1.f / (ctx->fogEnd - ctx->fogStart);
            fog[0] = -by; fog[1] = -ctx->fogStart * by; fog[2] = 0; fog[3] = -by;
        }
        pushRow(fog); float z[4]{0, 0, 0, 0}; pushRow(z);
        // upload rows 0..11 contiguous (fast shader expects c0..c11)
        uploadRows(0, rows, nrows);
        if (ensureProgram(false)) {
            Words w(list + listWords, list + listCap);
            w.copy(progFast, progFastWords);
            u32 bools = 0x7FFF0000u;
            if (bools != cacheBools) { w.one(reg::Bools, bools); cacheBools = bools; }
            if (progFastEntry != cachedEntry) { w.one(reg::VertexEntry, progFastEntry); cachedEntry = progFastEntry; }
            listWords += w.size();
        }
        return;
    }
    // Lit layout: c0-3 MVP, c4-6 MV3, c7-9 Nmat3, c10-12 tex0, c13-15 tex1, c16 fog, c17 amb, c18/19 L0, c20/21 L1, c22/23 L2, c24/25 L3, c26 matDiff, c27 matSpec, c28 emis
    // nrows currently has MVP(4)+tex(6)=10 in rows[0..9]. Rebuild:
    nrows = 0;
    float effAmb[4], effDiff[4];
    for (int c = 0; c < 4; ++c) { effAmb[c] = ctx->matAmbient[c]; effDiff[c] = ctx->matDiffuse[c]; }
    if (ctx->colorMaterial) {
        if (ctx->colorMaterialMode == GL_AMBIENT || ctx->colorMaterialMode == GL_AMBIENT_AND_DIFFUSE) for (int c = 0; c < 4; ++c) effAmb[c] = ctx->curColor[c];
        if (ctx->colorMaterialMode == GL_DIFFUSE || ctx->colorMaterialMode == GL_AMBIENT_AND_DIFFUSE) for (int c = 0; c < 4; ++c) effDiff[c] = ctx->curColor[c];
    }
    pushMat(mvp, false);
    for (int r = 0; r < 3; ++r) { Row4 rr; rowOf(mv.m, r, rr); rr[3] = 0; pushRow(rr); }
    { Row4 nm[3]; nmatOf(mv.m, nm); for (int r = 0; r < 3; ++r) pushRow(nm[r]); }
    for (unsigned u = 0; u < 2; ++u) {
        const Mat4& tm = ctx->texMat(u);
        Texture* tex = ctx->boundTexture[u] ? ctx->getTexture(ctx->boundTexture[u], false) : nullptr;
        const float sx = tex && tex->width ? float(tex->width) / float(tex->storedW) : 1.f;
        const float sy = tex && tex->height ? float(tex->height) / float(tex->storedH) : 1.f;
        for (int r = 0; r < 3; ++r) { Row4 rr; rowOf(tm.m, r, rr); rr[0] *= sx; rr[1] *= sy; pushRow(rr); }
    }
    { float fog[4]{0, 0, 0, 0};
      if (ctx->fogEnd > ctx->fogStart) { const float by = 1.f / (ctx->fogEnd - ctx->fogStart); fog[0] = -by; fog[1] = -ctx->fogStart * by; fog[3] = fog[0]; }
      pushRow(fog); }
    { float amb[4]; for (int c = 0; c < 4; ++c) amb[c] = ctx->lightModelAmbient[c] * effAmb[c]; pushRow(amb); }
    bool anySpec = false;
    for (unsigned li = 0; li < 4; ++li) {
        const Light& L = ctx->lights[li];
        float place[4]{0, 1, 0, 0}, col[4]{0, 0, 0, 0};
        if (L.enabled) {
            place[0] = L.position[0]; place[1] = L.position[1]; place[2] = L.position[2];
            place[3] = L.position[3] != 0.f ? 1.f : 0.f;
            for (int c = 0; c < 4; ++c) col[c] = L.diffuse[c];
            if (ctx->matSpecular[0] || ctx->matSpecular[1] || ctx->matSpecular[2]) anySpec = true;
        }
        pushRow(place); pushRow(col);
    }
    { float md[4];
      for (int c = 0; c < 4; ++c) md[c] = effDiff[c] / 255.f; // shader: matDiff*tint(0..255) -> 0..1
      pushRow(md); }
    { float ms[4]{ctx->matSpecular[0], ctx->matSpecular[1], ctx->matSpecular[2], ctx->matShininess}; pushRow(ms); } // w=shininess exponent (shader ex2(lg2(NdotH)*w))
    pushRow(ctx->matEmission);
    uploadRows(0, rows, nrows);
    if (ensureProgram(true)) {
        Words w(list + listWords, list + listCap);
        w.copy(progLit, progLitWords);
        u32 bools = 0x7FFF0000u;
        if (ctx->enLighting) bools |= 1u;              // bit0 lit
        if (ctx->lights[1].enabled) bools |= 2u;       // bit1 l1on
        if (ctx->lights[2].enabled) bools |= 4u;       // bit2 l2on
        if (ctx->lights[3].enabled) bools |= 8u;       // bit3 l3on
        // fog via hardware fog table (mode 5), not fogInAlpha
        if (anySpec) bools |= 32u;                     // bit5 specOn
        if (bools != cacheBools) { w.one(reg::Bools, bools); cacheBools = bools; }
        if (progLitEntry != cachedEntry) { w.one(reg::VertexEntry, progLitEntry); cachedEntry = progLitEntry; }
        listWords += w.size();
    }
}
void Emitter::uploadRows(unsigned first, const Row4* rows, unsigned count) {
    if (!count) return;
    unsigned start = count, end = 0;
    for (unsigned i = 0; i < count; ++i) {
        const unsigned idx = first + i; if (idx >= 96) break;
        if ((uniMask[idx >> 3] >> (idx & 7) & 1) && !std::memcmp(uniCache[idx], rows[i], 16)) continue;
        uniMask[idx >> 3] |= std::uint8_t(1u << (idx & 7));
        std::memcpy(uniCache[idx], rows[i], 16);
        start = std::min(start, i); end = i + 1;
    }
    if (start < end) {
        Words w(list + listWords, list + listCap);
        w.rows(first + start, end - start, reinterpret_cast<const float (*)[4]>(rows + start));
        listWords += w.size();
    }
}
bool Emitter::fetchVertex(unsigned index, EmitVertex& v, GLenum /*arrayKind*/) {
    if (!ctx) return false;
    for (int c = 0; c < 4; ++c) v.col[c] = (ctx->enLighting && !ctx->colorMaterial) ? 1.f : ctx->curColor[c]; // lit shader multiplies tint by material; ignore current color unless COLOR_MATERIAL
    v.tc0[0] = ctx->curTex[0][0]; v.tc0[1] = ctx->curTex[0][1];
    v.tc1[0] = ctx->curTex[1][0]; v.tc1[1] = ctx->curTex[1][1];
    for (int c = 0; c < 3; ++c) v.nrm[c] = ctx->curNormal[c];
    auto readVal = [&](const ClientArray& a, unsigned idx, float* out, unsigned want, bool normalize = false) -> bool {
        if (a.buffer) {
            Buffer* b = ctx->getBuffer(a.buffer, false); if (!b || !b->cpu) return false;
            const std::uint8_t* base = b->cpu + a.offset;
            const unsigned stride = a.stride ? a.stride : 0;
            const std::uint8_t* p = base + std::size_t(idx) * stride;
            return readFrom(p, a.type, out, want, normalize);
        }
        if (!a.ptr) return false;
        const unsigned stride = a.stride ? a.stride : elemBytes(a.type) * unsigned(a.size);
        const std::uint8_t* p = static_cast<const std::uint8_t*>(a.ptr) + std::size_t(idx) * stride;
        return readFrom(p, a.type, out, want, normalize);
    };
    if (ctx->arrays[0].enabled) { float t[4]{0, 0, 0, 1}; readVal(ctx->arrays[0], index, t, 4); v.pos[0] = t[0]; v.pos[1] = t[1]; v.pos[2] = t[2]; }
    if (ctx->arrays[1].enabled) { float t[4]{0, 0, 1, 1}; readVal(ctx->arrays[1], index, t, 4, true); v.nrm[0] = t[0]; v.nrm[1] = t[1]; v.nrm[2] = t[2]; } // normals normalized
    if (ctx->arrays[2].enabled) { float t[4]{1, 1, 1, 1}; readVal(ctx->arrays[2], index, t, 4, true); for (int c = 0; c < 4; ++c) v.col[c] = t[c]; } // colors normalized
    if (ctx->arrays[3].enabled) { float t[4]{0, 0, 0, 1}; readVal(ctx->arrays[3], index, t, 4); v.tc0[0] = t[0]; v.tc0[1] = t[1]; }
    if (ctx->texArray1Enabled) { float t[4]{0, 0, 0, 1}; readVal(ctx->texArray1, index, t, 4); v.tc1[0] = t[0]; v.tc1[1] = t[1]; }
    return true;
}
unsigned Emitter::elemBytes(GLenum type) {
    switch (type) { case GL_BYTE: case GL_UNSIGNED_BYTE: return 1; case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
        case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: return 4; default: return 4; }
}
bool Emitter::readFrom(const std::uint8_t* p, GLenum type, float* out, unsigned want, bool normalize) {
    for (unsigned c = 0; c < want; ++c) {
        switch (type) {
        case GL_BYTE: out[c] = float(int8_t(p[c])) / (normalize ? 127.f : 1.f); break;
        case GL_UNSIGNED_BYTE: out[c] = float(p[c]) / 255.f; break;
        case GL_SHORT: { std::int16_t v; std::memcpy(&v, p + c * 2, 2); out[c] = float(v) / (normalize ? 32767.f : 1.f); break; }
        case GL_UNSIGNED_SHORT: { std::uint16_t v; std::memcpy(&v, p + c * 2, 2); out[c] = float(v) / (normalize ? 65535.f : 1.f); break; }
        case GL_INT: { std::int32_t v; std::memcpy(&v, p + c * 4, 4); out[c] = float(v) / (normalize ? 2147483647.f : 1.f); break; }
        case GL_FIXED: { std::int32_t v; std::memcpy(&v, p + c * 4, 4); out[c] = float(v) / 65536.f; break; }
        case GL_FLOAT: default: std::memcpy(&out[c], p + c * 4, 4); break;
        }
    }
    return true;
}
bool Emitter::uploadVertexBuffer(const EmitVertex* verts, unsigned n, u32* outAddr, unsigned* outStride) {
    if (!be || !verts || !n) return false;
    const std::size_t bytes = std::size_t(n) * sizeof(PackedVertex);
    if (scratchAddr) be->freeGpuMemory(scratchAddr, scratchBytes);
    void* host = nullptr;
    scratchAddr = be->allocGpuMemory(bytes, 128, &host); scratchBytes = bytes;
    if (!scratchAddr || !host) { scratchAddr = 0; return false; }
    PackedVertex* dst = static_cast<PackedVertex*>(host);
    for (unsigned i = 0; i < n; ++i) {
        for (int c = 0; c < 3; ++c) dst[i].pos[c] = verts[i].pos[c];
        for (int c = 0; c < 4; ++c) dst[i].col[c] = std::uint8_t(clampf1(verts[i].col[c]) * 255.f + 0.5f);
        dst[i].tc0[0] = verts[i].tc0[0]; dst[i].tc0[1] = verts[i].tc0[1];
        dst[i].tc1[0] = verts[i].tc1[0]; dst[i].tc1[1] = verts[i].tc1[1];
        for (int c = 0; c < 3; ++c) dst[i].nrm[c] = verts[i].nrm[c];
    }
    be->flushCpuWrites(host, bytes);
    *outAddr = scratchAddr; *outStride = unsigned(sizeof(PackedVertex));
    return true;
}
void Emitter::setupVertexFormat(citrogx::Words& w) {
    w.one(reg::VertexBase, 0x18000000u >> 3);
    w.one(reg::VertexInput, 0xA0000000u | 4u, 0xB);
    // format low/high: attr0 float3, attr1 byte4, attr2 float2, attr3 float2, attr4 float3
    u32 formats = 3 | (2 << 2); // attr0: type3(float) size3
    formats |= (3 | (3 << 2)) << 4;   // attr1: type3? no: byte=1 size4 -> (1|3<<2)<<4
    formats &= ~(0xFu << 4); formats |= (1 | (3 << 2)) << 4;
    formats |= (3 | (1 << 2)) << 8;   // attr2 float2
    formats |= (3 | (1 << 2)) << 12;  // attr3 float2
    formats |= (3 | (2 << 2)) << 16;  // attr4 float3
    const u32 fmt[2]{formats, 0u << 16 | 4u << 28}; // high: missing mask 0, attributes-1=4 (host: (>>28)+1 = 5 attrs)
    w.run(reg::VertexFormatLow, fmt, 2);
    const u32 order[2]{0x00043210u, 0};
    w.run(reg::VertexPermutation, order, 2);
    w.one(reg::AttributeCount, 4); // (reg&15)+1 = 5 attributes
}
void Emitter::emitDrawArraysWords(GLenum primWord, u32 vaddr, u32 stride, u32 first, u32 count) {
    if (!list || !count) return;
    Words w(list + listWords, list + listCap);
    setupVertexFormat(w);
    u32 buffer[3]{vaddr - 0x18000000u, 0x00004321u, stride << 16 | 5u << 28}; // buffer0 word2: parts=5<<28 (host: parts=high>>28)
    // order parts: low word packs attr ids in memory order: attr0,1,2,3,4 -> 0x43210 reversed nibbles per painter: bits p*4 = attr id at position p => value 0x00043210
    buffer[1] = 0x00043210u;
    w.run(reg::VertexBuffer0, buffer, 3);
    const u32 words[]{ // Painter::arrays: head = mask<<16|reg, further=0
        primWord, citrogx::commandHead(reg::PrimitiveConfig, 2, 0, false), 1, citrogx::commandHead(reg::PrimitiveRestart, 15, 0, false),
        0x80000000u, citrogx::commandHead(reg::IndexBuffer, 15, 0, false), count, citrogx::commandHead(reg::VertexCount, 15, 0, false),
        first, citrogx::commandHead(reg::FirstVertex, 15, 0, false),
        1, citrogx::commandHead(reg::GeometryConfig2, 1, 0, false),
        0, citrogx::commandHead(reg::StartDraw, 1, 0, false),
        1, citrogx::commandHead(reg::DrawArrays, 15, 0, false),
        1, citrogx::commandHead(reg::StartDraw, 1, 0, false),
        0, citrogx::commandHead(reg::GeometryConfig2, 1, 0, false),
        1, citrogx::commandHead(reg::VertexFunction, 15, 0, false)};
    w.copy(words, (sizeof(words)/sizeof(words[0])));
    listWords += w.size();
}
void Emitter::emitDrawElementsWords(u32 primWord, u32 vaddr, u32 iaddr, u32 stride, u32 count, bool index32) {
    if (!list || !count) return;
    Words w(list + listWords, list + listCap);
    setupVertexFormat(w);
    const u32 buffer[3]{vaddr - 0x18000000u, 0x00043210u, stride << 16 | 5u << 28};
    w.run(reg::VertexBuffer0, buffer, 3);
    const bool strip = (primWord == 0x100u);
    const u32 geom = strip ? 0u : 0x100u;
    const u32 words[]{ // Painter::indexed
        strip ? 0x100u : 0x300u, citrogx::commandHead(reg::PrimitiveConfig, 2, 0, false), 1, citrogx::commandHead(reg::PrimitiveRestart, 15, 0, false),
        (iaddr - 0x18000000u) | (index32 ? 0u : 0x80000000u), citrogx::commandHead(reg::IndexBuffer, 15, 0, false), // host: bit31=1 -> 16-bit indices (painter indexed() u16 convention)
        count, citrogx::commandHead(reg::VertexCount, 15, 0, false),
        0, citrogx::commandHead(reg::FirstVertex, 15, 0, false),
        geom, citrogx::commandHead(reg::GeometryConfig, 2, 0, false),
        geom, citrogx::commandHead(reg::GeometryConfig2, 2, 0, false),
        0, citrogx::commandHead(reg::StartDraw, 1, 0, false),
        1, citrogx::commandHead(reg::DrawElements, 15, 0, false),
        1, citrogx::commandHead(reg::StartDraw, 1, 0, false),
        0, citrogx::commandHead(reg::GeometryConfig, 2, 0, false),
        0, citrogx::commandHead(reg::GeometryConfig2, 2, 0, false),
        1, citrogx::commandHead(reg::VertexFunction, 15, 0, false),
        0, citrogx::commandHead(reg::PrimitiveConfig, 8, 0, false),
        0, citrogx::commandHead(reg::PrimitiveConfig, 8, 0, false)};
    w.copy(words, (sizeof(words)/sizeof(words[0])));
    listWords += w.size();
}
void Emitter::emitExpanded(GLenum mode, const EmitVertex* verts, unsigned n) {
    if (!verts || !n) return;
    EmitVertex* exp = nullptr; unsigned en = 0;
    auto push = [&](const EmitVertex& v) {
        exp = static_cast<EmitVertex*>(std::realloc(exp, (en + 1) * sizeof(EmitVertex)));
        if (exp) exp[en++] = v; };
    auto quad = [&](const EmitVertex& a, const EmitVertex& b, float grow) {
        EmitVertex v0 = a, v1 = b;
        const float dx = b.pos[0] - a.pos[0], dy = b.pos[1] - a.pos[1];
        const float len = std::sqrt(dx * dx + dy * dy);
        float nx = 0, ny = 1;
        if (len > 1e-9f) { nx = -dy / len; ny = dx / len; }
        const float w2 = grow * 0.5f;
        EmitVertex q[4]{a, b, b, a};
        q[0].pos[0] -= nx * w2; q[0].pos[1] -= ny * w2;
        q[1].pos[0] -= nx * w2; q[1].pos[1] -= ny * w2;
        q[2].pos[0] += nx * w2; q[2].pos[1] += ny * w2;
        q[3].pos[0] += nx * w2; q[3].pos[1] += ny * w2;
        (void)v0; (void)v1;
        push(q[0]); push(q[1]); push(q[2]); push(q[0]); push(q[2]); push(q[3]);
    };
    if (mode == GL_POINTS) {
        const float sz = std::max(1.f, ctx ? ctx->pointSize : 1.f);
        for (unsigned i = 0; i < n; ++i) {
            const EmitVertex& c = verts[i];
            EmitVertex q[4]; for (int k = 0; k < 4; ++k) q[k] = c;
            const float h = sz * 0.5f;
            q[0].pos[0] -= h; q[0].pos[1] -= h; q[1].pos[0] += h; q[1].pos[1] -= h;
            q[2].pos[0] += h; q[2].pos[1] += h; q[3].pos[0] -= h; q[3].pos[1] += h;
            push(q[0]); push(q[1]); push(q[2]); push(q[0]); push(q[2]); push(q[3]);
        }
    } else if (mode == GL_LINES) {
        for (unsigned i = 0; i + 1 < n; i += 2) quad(verts[i], verts[i + 1], ctx ? ctx->lineWidth : 1.f);
    } else if (mode == GL_LINE_STRIP) {
        for (unsigned i = 0; i + 1 < n; ++i) quad(verts[i], verts[i + 1], ctx ? ctx->lineWidth : 1.f);
    } else if (mode == GL_LINE_LOOP) {
        for (unsigned i = 0; i < n; ++i) quad(verts[i], verts[(i + 1) % n], ctx ? ctx->lineWidth : 1.f);
    }
    if (en && exp) {
        u32 addr = 0; unsigned stride = 0;
        if (uploadVertexBuffer(exp, en, &addr, &stride)) emitDrawArraysWords(0, addr, stride, 0, en);
    }
    std::free(exp);
}
static bool primWordFor(GLenum mode, u32* out) {
    switch (mode) { case GL_TRIANGLES: *out = 0; return true; case GL_TRIANGLE_STRIP: *out = 0x100; return true;
        case GL_TRIANGLE_FAN: *out = 0x200; return true; default: return false; }
}
void Emitter::drawArrays(GLenum mode, GLint first, GLsizei count) {
    if (!ctx || count <= 0 || first < 0) return;
    if (!beginList()) return;
    flushTarget(); // safety: pixels of previous draws visible before any texture sampling in this list (flush emitted pre-state)
    emitFramePrologue();
    u32 pw = 0;
    if (primWordFor(mode, &pw)) {
        EmitVertex* verts = static_cast<EmitVertex*>(std::malloc(std::size_t(count) * sizeof(EmitVertex)));
        if (!verts) return;
        for (GLsizei i = 0; i < count; ++i) fetchVertex(unsigned(first + i), verts[i], 0);
        u32 addr = 0; unsigned stride = 0;
        if (uploadVertexBuffer(verts, unsigned(count), &addr, &stride))
            emitDrawArraysWords(pw, addr, stride, 0, unsigned(count));
        std::free(verts);
    } else if (mode == GL_POINTS || mode == GL_LINES || mode == GL_LINE_STRIP || mode == GL_LINE_LOOP) {
        EmitVertex* verts = static_cast<EmitVertex*>(std::malloc(std::size_t(count) * sizeof(EmitVertex)));
        if (!verts) return;
        for (GLsizei i = 0; i < count; ++i) fetchVertex(unsigned(first + i), verts[i], 0);
        emitExpanded(mode, verts, unsigned(count));
        std::free(verts);
    } else { ctx->setError(GL_INVALID_ENUM); return; }
    finishList();
}
void Emitter::drawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid* indices) {
    if (!ctx || count <= 0 || !indices || !be) return;
    if (!beginList()) return;
    flushTarget();
    emitFramePrologue();
    const bool is32 = (type == GL_UNSIGNED_INT);
    unsigned mx = 0;
    for (GLsizei i = 0; i < count; ++i) {
        unsigned v = is32 ? reinterpret_cast<const std::uint32_t*>(indices)[i] : reinterpret_cast<const std::uint16_t*>(indices)[i];
        mx = std::max(mx, v);
    }
    u32 pw = 0;
    const bool expanded = (mode == GL_POINTS || mode == GL_LINES || mode == GL_LINE_STRIP || mode == GL_LINE_LOOP);
    if (!expanded && !primWordFor(mode, &pw)) { ctx->setError(GL_INVALID_ENUM); return; }
    EmitVertex* verts = static_cast<EmitVertex*>(std::malloc((mx + 1) * sizeof(EmitVertex)));
    if (!verts) return;
    for (unsigned i = 0; i <= mx; ++i) fetchVertex(i, verts[i], 0);
    if (expanded) {
        EmitVertex* expIn = static_cast<EmitVertex*>(std::malloc(std::size_t(count) * sizeof(EmitVertex)));
        if (!expIn) { std::free(verts); return; }
        for (GLsizei i = 0; i < count; ++i) {
            unsigned v = is32 ? reinterpret_cast<const std::uint32_t*>(indices)[i] : reinterpret_cast<const std::uint16_t*>(indices)[i];
            expIn[i] = verts[v];
        }
        std::free(verts);
        emitExpanded(mode, expIn, unsigned(count)); // uploads its own scratch, appends to this list
        std::free(expIn);
        finishList();
        return;
    }
    u32 vaddr = 0; unsigned stride = 0;
    if (!uploadVertexBuffer(verts, mx + 1, &vaddr, &stride)) { std::free(verts); return; }
    std::free(verts);
    const std::size_t ibytes = std::size_t(count) * (is32 ? 4 : 2);
    const std::size_t ialloc = (ibytes + 127) & ~std::size_t(127);
    void* ihost = nullptr;
    u32 iaddr = be->allocGpuMemory(ialloc, 128, &ihost);
    if (!iaddr || !ihost) return;
    if (scratchIdxAddr) be->freeGpuMemory(scratchIdxAddr, scratchIdxBytes);
    scratchIdxAddr = iaddr; scratchIdxBytes = ialloc;
    std::memcpy(ihost, indices, ibytes);
    be->flushCpuWrites(ihost, ibytes);
    emitDrawElementsWords(pw, vaddr, iaddr, stride, unsigned(count), is32);
    finishList();
}
void Emitter::drawTex(GLfloat x, GLfloat y, GLfloat z, GLfloat w, GLfloat h) {
    if (!ctx) return;
    const Mat4& pr = ctx->stacks[1][0][ctx->stackDepth[1]];
    const Mat4& mv = ctx->stacks[0][0][ctx->stackDepth[0]];
    const int vw = ctx->vpW > 0 ? ctx->vpW : 400, vh = ctx->vpH > 0 ? ctx->vpH : 240;
    EmitVertex v[4];
    auto mk = [&](int i, float px, float py, float s, float t) {
        v[i].pos[0] = px; v[i].pos[1] = py; v[i].pos[2] = z;
        for (int c = 0; c < 4; ++c) v[i].col[c] = ctx->curColor[c];
        v[i].tc0[0] = s; v[i].tc0[1] = t; v[i].tc1[0] = 0; v[i].tc1[1] = 0;
        for (int c = 0; c < 3; ++c) v[i].nrm[c] = ctx->curNormal[c];
    };
    (void)w; (void)h;
    mk(0, -1, -1, 0, 0); mk(1, 1, -1, 1, 0); mk(2, 1, 1, 1, 1); mk(3, -1, 1, 0, 1);
    // Transform pixel rect to clip via inverse-free approach: place in window space then convert to NDC using proj/mv inverse approx:
    // Build verts in eye space by unprojecting with proj* mv: use ortho-like mapping when proj is perspective from glFrustum/glOrtho is complex.
    // Practical path used by CM7 guests: render state is identity MV + ortho/perspective set for 2D; we map pixel->NDC directly and
    // draw with identity MVP override by temporarily swapping stacks.
    Mat4 saveMV = mv, savePR = pr;
    float ident[16]; identM(ident);
    // Convert pixel coords: x,y in pixels from bottom-left (GL_OES_draw_texture: y from bottom? spec: x,y lower-left in window coords)
    float x0 = x, x1 = x + w, y0 = y, y1 = y + h;
    (void)vw; (void)vh;
    float ndc[4][2] = {{2 * x0 / float(vw) - 1, 2 * y0 / float(vh) - 1}, {2 * x1 / float(vw) - 1, 2 * y0 / float(vh) - 1},
                       {2 * x1 / float(vw) - 1, 2 * y1 / float(vh) - 1}, {2 * x0 / float(vw) - 1, 2 * y1 / float(vh) - 1}};
    for (int i = 0; i < 4; ++i) { v[i].pos[0] = ndc[i][0]; v[i].pos[1] = ndc[i][1]; }
    std::memcpy(const_cast<float*>(ctx->stacks[0][0][ctx->stackDepth[0]].m), ident, 64);
    std::memcpy(const_cast<float*>(ctx->stacks[1][0][ctx->stackDepth[1]].m), ident, 64);
    if (!beginList()) { std::memcpy(const_cast<float*>(ctx->stacks[0][0][ctx->stackDepth[0]].m), saveMV.m, 64);
        std::memcpy(const_cast<float*>(ctx->stacks[1][0][ctx->stackDepth[1]].m), savePR.m, 64); return; }
    flushTarget();
    emitFramePrologue();
    u32 addr = 0; unsigned stride = 0;
    EmitVertex tris[6]{v[0], v[1], v[2], v[0], v[2], v[3]};
    if (uploadVertexBuffer(tris, 6, &addr, &stride)) emitDrawArraysWords(0, addr, stride, 0, 6);
    finishList();
    std::memcpy(const_cast<float*>(ctx->stacks[0][0][ctx->stackDepth[0]].m), saveMV.m, 64);
    std::memcpy(const_cast<float*>(ctx->stacks[1][0][ctx->stackDepth[1]].m), savePR.m, 64);
}
void Emitter::clear(GLbitfield mask) {
    if (!ctx || !be) return;
    if (!(mask & (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT))) return;
    // Save state we must override for the clear quad.
    const bool svDepthTest = ctx->enDepthTest, svDepthMask = ctx->depthMask, svStencil = ctx->enStencil;
    const bool svMask[4]{ctx->colorMask[0], ctx->colorMask[1], ctx->colorMask[2], ctx->colorMask[3]};
    const GLenum svSFail = ctx->stencilFail, svSZFail = ctx->stencilPassZFail, svSPass = ctx->stencilPassZPass, svSFunc = ctx->stencilFunc;
    const GLint svSRef = ctx->stencilRef;
    const bool svScissor = ctx->enScissor, svBlend = ctx->enBlend, svAlpha = ctx->enAlphaTest;
    const float svCur[4]{ctx->curColor[0], ctx->curColor[1], ctx->curColor[2], ctx->curColor[3]};
    if (!(mask & GL_COLOR_BUFFER_BIT)) for (int c = 0; c < 4; ++c) ctx->colorMask[c] = false;
    ctx->enDepthTest = false; ctx->depthMask = (mask & (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) != 0; // clip z=-clearDepth below maps to clearDepth under DepthMapScale(-1,0)
    ctx->enBlend = false; ctx->enAlphaTest = false; ctx->enStencil = false; // scissor left as-is: glClear honors it
    if (mask & GL_STENCIL_BUFFER_BIT) {
        ctx->enStencil = true; ctx->stencilFunc = GL_ALWAYS;
        ctx->stencilFail = ctx->stencilPassZFail = ctx->stencilPassZPass = GL_REPLACE;
        ctx->stencilRef = ctx->clearStencil;
    }
    cacheDepth = 0xFFFFFFFFu; cacheStencilTest = cacheStencilOp = 0xFFFFFFFFu; cacheColorOp = 0xFFFFFFFFu;
    const Mat4 svMV = ctx->stacks[0][0][ctx->stackDepth[0]], svPR = ctx->stacks[1][0][ctx->stackDepth[1]];
    { float ident[16]; identM(ident);
      std::memcpy(const_cast<float*>(ctx->stacks[0][0][ctx->stackDepth[0]].m), ident, 64);
      std::memcpy(const_cast<float*>(ctx->stacks[1][0][ctx->stackDepth[1]].m), ident, 64); } // clear quad is in clip space; bypass user MVP like drawTex
    if (!beginList()) {
        std::memcpy(const_cast<float*>(ctx->stacks[0][0][ctx->stackDepth[0]].m), svMV.m, 64);
        std::memcpy(const_cast<float*>(ctx->stacks[1][0][ctx->stackDepth[1]].m), svPR.m, 64);
        ctx->enDepthTest = svDepthTest; ctx->depthMask = svDepthMask; ctx->enStencil = svStencil;
        for (int c = 0; c < 4; ++c) ctx->colorMask[c] = svMask[c];
        ctx->stencilFail = svSFail; ctx->stencilPassZFail = svSZFail; ctx->stencilPassZPass = svSPass; ctx->stencilFunc = svSFunc; ctx->stencilRef = svSRef;
        ctx->enScissor = svScissor; ctx->enBlend = svBlend; ctx->enAlphaTest = svAlpha; return;
    }
    flushTarget();
    emitFramePrologue();
    EmitVertex v[6];
    const float corners[6][2]{{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
    for (int i = 0; i < 6; ++i) {
        v[i].pos[0] = corners[i][0]; v[i].pos[1] = corners[i][1]; v[i].pos[2] = 2.f * ctx->clearDepth - 1.f;
        for (int c = 0; c < 4; ++c) v[i].col[c] = ctx->clearColor[c];
        v[i].tc0[0] = v[i].tc0[1] = v[i].tc1[0] = v[i].tc1[1] = 0;
        v[i].nrm[0] = v[i].nrm[1] = 0; v[i].nrm[2] = 1;
    }
    uploadAndDrawClear(v, 6);
    finishList();
    std::memcpy(const_cast<float*>(ctx->stacks[0][0][ctx->stackDepth[0]].m), svMV.m, 64);
    std::memcpy(const_cast<float*>(ctx->stacks[1][0][ctx->stackDepth[1]].m), svPR.m, 64);
    ctx->enDepthTest = svDepthTest; ctx->depthMask = svDepthMask; ctx->enStencil = svStencil;
    for (int c = 0; c < 4; ++c) ctx->colorMask[c] = svMask[c];
    ctx->stencilFail = svSFail; ctx->stencilPassZFail = svSZFail; ctx->stencilPassZPass = svSPass; ctx->stencilFunc = svSFunc; ctx->stencilRef = svSRef;
    ctx->enScissor = svScissor; ctx->enBlend = svBlend; ctx->enAlphaTest = svAlpha;
    for (int c = 0; c < 4; ++c) ctx->curColor[c] = svCur[c];
}
void Emitter::uploadAndDrawClear(const EmitVertex* v, unsigned n) {
    u32 addr = 0; unsigned stride = 0;
    if (!uploadVertexBuffer(v, n, &addr, &stride)) return;
    Words w(list + listWords, list + listCap);
    setupVertexFormat(w);
    const u32 buffer[3]{addr - 0x18000000u, 0x00043210u, stride << 16 | 5u << 28};
    w.run(reg::VertexBuffer0, buffer, 3);
    const u32 words[]{0u, citrogx::commandHead(reg::PrimitiveConfig, 2, 0, false), 1,
        citrogx::commandHead(reg::PrimitiveRestart, 15, 0, false), 0x80000000u,
        citrogx::commandHead(reg::IndexBuffer, 15, 0, false), n, citrogx::commandHead(reg::VertexCount, 15, 0, false),
        0, citrogx::commandHead(reg::FirstVertex, 15, 0, false), 1,
        citrogx::commandHead(reg::GeometryConfig2, 1, 0, false), 0,
        citrogx::commandHead(reg::StartDraw, 1, 0, false), 1,
        citrogx::commandHead(reg::DrawArrays, 15, 0, false), 1,
        citrogx::commandHead(reg::StartDraw, 1, 0, false), 0,
        citrogx::commandHead(reg::GeometryConfig2, 1, 0, false), 1,
        citrogx::commandHead(reg::VertexFunction, 15, 0, false)};
    w.copy(words, (sizeof(words)/sizeof(words[0])));
    listWords += w.size();
}
bool Emitter::readPixels(GLint x, GLint y, GLsizei wdt, GLsizei hgt, GLenum format, GLenum type, GLvoid* out) {
    if (!ctx || !be || !out || wdt <= 0 || hgt <= 0) return false;
    flushFinish();
    Target t = currentTarget();
    const void* host = be->hostPtr(t.color);
    if (!host) return false;
    const unsigned tw = t.width, th = t.height;
    const unsigned fmt = t.format & 7; // internal: 0 RGBA8,1 RGB8,2 RGBA5551,3 RGB565,4 RGBA4 (host unpack). Backend defaultTarget format is ALREADY internal per backend.hpp Target comment; allocateTarget(picaFormat) must use same numbering.
    auto unpackPx = [&](unsigned px, unsigned py, std::uint8_t rgba[4]) {
        // tiled 8x8 Morton, row0 = top in memory
        const unsigned row = th - 1 - py;
        const unsigned idx = ((row >> 3) * (tw >> 3) + (px >> 3)) * 64 + morton(px & 7, row & 7);
        const std::uint8_t* b = static_cast<const std::uint8_t*>(host);
        rgba[3] = 255; rgba[0] = rgba[1] = rgba[2] = 0;
        switch (fmt) { // internal numbering (host unpack()): 0=RGBA8,1=RGB8,2=RGBA5551,3=RGB565,4=RGBA4
        case 0: { const std::uint8_t* p = b + idx * 4; rgba[0] = p[3]; rgba[1] = p[2]; rgba[2] = p[1]; rgba[3] = p[0]; break; }
        case 1: { const std::uint8_t* p = b + idx * 3; rgba[0] = p[2]; rgba[1] = p[1]; rgba[2] = p[0]; break; }
        case 2: { unsigned v = b[idx * 2] | b[idx * 2 + 1] << 8;
            auto w5 = [](unsigned vv) { return std::uint8_t((vv << 3) | (vv >> 2)); };
            rgba[0] = w5(v >> 11); rgba[1] = w5(v >> 6 & 31); rgba[2] = w5(v >> 1 & 31); rgba[3] = v & 1 ? 255 : 0; break; }
        case 3: { unsigned v = b[idx * 2] | b[idx * 2 + 1] << 8;
            auto w5 = [](unsigned vv) { return std::uint8_t((vv << 3) | (vv >> 2)); };
            auto w6 = [](unsigned vv) { return std::uint8_t((vv << 2) | (vv >> 4)); };
            rgba[0] = w5(v >> 11); rgba[1] = w6(v >> 5 & 63); rgba[2] = w5(v & 31); break; }
        default: { unsigned v = b[idx * 2] | b[idx * 2 + 1] << 8; auto w4 = [](unsigned vv) { return std::uint8_t((vv << 4) | vv); };
            rgba[0] = w4(v >> 12); rgba[1] = w4(v >> 8 & 15); rgba[2] = w4(v >> 4 & 15); rgba[3] = w4(v & 15); break; }
        }
    };
    auto storePx = [&](std::uint8_t* dst, const std::uint8_t rgba[4]) {
        if (type == GL_UNSIGNED_SHORT_5_6_5) { unsigned v = (rgba[0] >> 3) << 11 | (rgba[1] >> 2) << 5 | (rgba[2] >> 3);
            std::memcpy(dst, &v, 2); return; }
        if (type == GL_UNSIGNED_SHORT_4_4_4_4) { unsigned v = (rgba[0] >> 4) << 12 | (rgba[1] >> 4) << 8 | (rgba[2] >> 4) << 4 | (rgba[3] >> 4);
            std::memcpy(dst, &v, 2); return; }
        if (type == GL_UNSIGNED_SHORT_5_5_5_1) { unsigned v = (rgba[0] >> 3) << 11 | (rgba[1] >> 3) << 6 | (rgba[2] >> 3) << 1 | (rgba[3] >> 7);
            std::memcpy(dst, &v, 2); return; }
        if (type == GL_UNSIGNED_BYTE_3_3_2) { dst[0] = (rgba[0] & 0xE0) | ((rgba[1] & 0xE0) >> 3) | (rgba[2] >> 6); return; }
        if (type == GL_UNSIGNED_SHORT) {
            unsigned v = (rgba[0] >> 3) << 11 | (rgba[1] >> 2) << 5 | (rgba[2] >> 3);
            if (format == GL_RGBA) v = (rgba[0] >> 4) << 12 | (rgba[1] >> 4) << 8 | (rgba[2] >> 4) << 4 | (rgba[3] >> 4);
            std::memcpy(dst, &v, 2); return; }
        if (type == GL_FLOAT) {
            float* f = reinterpret_cast<float*>(dst);
            if (format == GL_RGBA) { f[0] = rgba[0] / 255.f; f[1] = rgba[1] / 255.f; f[2] = rgba[2] / 255.f; f[3] = rgba[3] / 255.f; }
            else if (format == GL_RGB) { f[0] = rgba[0] / 255.f; f[1] = rgba[1] / 255.f; f[2] = rgba[2] / 255.f; }
            else if (format == GL_LUMINANCE) f[0] = rgba[0] / 255.f;
            else if (format == GL_ALPHA) f[0] = rgba[3] / 255.f;
            else if (format == GL_LUMINANCE_ALPHA) { f[0] = rgba[0] / 255.f; f[1] = rgba[3] / 255.f; }
            return; }
        std::uint8_t* p = dst;
        switch (format) {
        case GL_RGBA: p[0] = rgba[0]; p[1] = rgba[1]; p[2] = rgba[2]; p[3] = rgba[3]; break;
        case GL_RGB: p[0] = rgba[0]; p[1] = rgba[1]; p[2] = rgba[2]; break;
        case GL_BGRA_EXT: p[0] = rgba[2]; p[1] = rgba[1]; p[2] = rgba[0]; p[3] = rgba[3]; break;
        case GL_LUMINANCE: p[0] = rgba[0]; break;
        case GL_ALPHA: p[0] = rgba[3]; break;
        case GL_LUMINANCE_ALPHA: p[0] = rgba[0]; p[1] = rgba[3]; break;
        default: p[0] = rgba[0]; p[1] = rgba[1]; p[2] = rgba[2]; p[3] = rgba[3]; break;
        }
    };
    unsigned chans = 4;
    if (format == GL_RGB || format == GL_BGR) chans = 3;
    else if (format == GL_LUMINANCE || format == GL_ALPHA) chans = 1;
    else if (format == GL_LUMINANCE_ALPHA) chans = 2;
    unsigned bpp = chans;
    if (type == GL_UNSIGNED_SHORT || type == GL_UNSIGNED_SHORT_5_6_5 || type == GL_UNSIGNED_SHORT_4_4_4_4 || type == GL_UNSIGNED_SHORT_5_5_5_1) bpp = 2;
    else if (type == GL_FLOAT) bpp = chans * 4;
    else if (type == GL_UNSIGNED_BYTE_3_3_2) bpp = 1;
    auto* dst0 = static_cast<std::uint8_t*>(out);
    const bool rotated = t.rotated;
    for (GLsizei row = 0; row < hgt; ++row) {
        for (GLsizei col = 0; col < wdt; ++col) {
            std::uint8_t rgba[4];
            if (rotated) {
                // GL window coords are y-up (bottom-left origin); the rotated
                // placement (Painter convention) maps logical top-down (x,y) to
                // hardware px=(tw-1)-y, py=(th-1)-x (see HostBackend::readPixel).
                // Convert: y_td = vpH-1-(vpY+gy).
                const int gx = x + col, gy = y + row;
                const int ytd = (ctx->vpH - 1) - (ctx->vpY + gy);
                const unsigned hx = unsigned(tw - 1 - ytd);
                const unsigned hy = unsigned(th - 1 - gx);
                if (hx >= tw || hy >= th || gx < 0 || gy < 0 || ytd < 0) { rgba[0] = rgba[1] = rgba[2] = 0; rgba[3] = 255; }
                else unpackPx(hx, hy, rgba);
            } else {
                const int gx = x + col, gy = y + row;
                if (gx < 0 || gy < 0 || unsigned(gx) >= tw || unsigned(gy) >= th) { rgba[0] = rgba[1] = rgba[2] = 0; rgba[3] = 255; }
                else unpackPx(unsigned(gx), unsigned(gy), rgba);
            }
            storePx(dst0 + (std::size_t(row) * wdt + col) * bpp, rgba);
        }
    }
    return true;
}
} // namespace gles1
