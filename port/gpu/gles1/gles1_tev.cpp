#include "gles1_tev.hpp"
#include <cstring>

namespace gles1 {
namespace {
constexpr std::uint32_t kIdle[5] = {0x000F000Fu, 0, 0, 0xFFFFFFFFu, 0};

std::uint32_t packConstant(const float c[4]) {
    auto b = [](float v) { long i = long(v * 255.f + 0.5f); return std::uint32_t(i < 0 ? 0 : i > 255 ? 255 : i); };
    return b(c[0]) | b(c[1]) << 8 | b(c[2]) << 16 | b(c[3]) << 24;
}
unsigned picaSource(GLenum s, unsigned unit) {
    switch (s) {
    case GL_TEXTURE: return 3 + unit;
    case GL_CONSTANT: return 14;
    case GL_PRIMARY_COLOR: return 0;
    case GL_PREVIOUS: return 15;
    default: return 15;
    }
}
unsigned colorOperand(GLenum op) {
    switch (op) {
    case GL_SRC_COLOR: return 0;
    case GL_ONE_MINUS_SRC_COLOR: return 1;
    case GL_SRC_ALPHA: return 2;
    case GL_ONE_MINUS_SRC_ALPHA: return 3;
    default: return 0; // channel operands handled by caller remapping below
    }
}
// GLES operand enums for a single channel are expressed via SRC_COLOR with
// the channel selected by... (ES1.1 has no per-channel operand) - apps use
// SRC_ALPHA etc. only. Keep mapping total.
unsigned alphaOperand(GLenum op) { return op == GL_ONE_MINUS_SRC_ALPHA ? 1 : 0; }
unsigned scaleBits(float s) { return s >= 3.5f ? 2 : s >= 1.75f ? 1 : 0; }
unsigned combineFunc(GLenum fn, bool& three) {
    three = false;
    switch (fn) {
    case GL_REPLACE: return 0;
    case GL_MODULATE: return 1;
    case GL_ADD: return 2;
    case GL_ADD_SIGNED: return 3;
    case GL_SUBTRACT: return 5;
    case GL_INTERPOLATE: three = true; return 4;
    case GL_DOT3_RGB: case GL_DOT3_RGBA: return 6;
    default: return 1;
    }
}

} // namespace

// Direct stage writer (keeps the encoding in one place).
struct Emit {
    TevProgram& p; unsigned n = 0;
    void add(const unsigned src[3], const unsigned cop[3], const unsigned aop[3],
             unsigned cfn, unsigned afn, const float* cst, float cs, float as) {
        if (n >= 6) return;
        TevStage& t = p.stage[n++];
        t.source = t.operand = t.combiner = t.scale = 0;
        for (unsigned i = 0; i < 3; ++i) {
            t.source |= src[i] << (4 * i) | src[i] << (16 + 4 * i);
            t.operand |= cop[i] << (4 * i) | aop[i] << (12 + 4 * i);
        }
        t.combiner = cfn | afn << 16;
        t.scale = scaleBits(cs) | scaleBits(as) << 16;
        t.constant = packConstant(cst);
    }
    void keep(unsigned s, const float* cst) {
        static const float kOne[4] = {0, 0, 0, 1};
        unsigned src[3] = {s, s, s}, o[3] = {0, 0, 0};
        add(src, o, o, 0, 0, cst ? cst : kOne, 1, 1);
    }
};

TevProgram compileTexEnv(const TexEnvState* env, const bool* enabled, unsigned units) {
    TevProgram prog{};
    Emit e{prog};
    const float one[4] = {0, 0, 0, 1};
    bool any = false;
    for (unsigned u = 0; u < units; ++u) if (enabled[u]) any = true;
    if (!any) { e.keep(0, one); prog.stageCount = e.n; return prog; }

    for (unsigned u = 0; u < units && e.n < 6; ++u) {
        if (!enabled[u]) continue;
        prog.unitsMask |= 1u << u;
        const TexEnvState& s = env[u];
        const unsigned tex = 3 + u;
        const unsigned prev = e.n == 0 ? 0u : 15u; // stage0 PREVIOUS reads primary slot
        unsigned src0 = tex, src1 = prev, src2 = 14;
        unsigned cop[3] = {0, 0, 0}, aop[3] = {0, 0, 0};
        switch (s.mode) {
        case GL_REPLACE:
            e.keep(tex, s.color); break;
        case GL_DECAL: { // rgb = tex, a = prev
            unsigned src[3] = {tex, tex, tex};
            unsigned asrc[3] = {prev, prev, prev};
            unsigned z[3] = {0, 0, 0};
            e.add(src, z, z, 0, 0, s.color, 1, 1);
            // patch alpha sources to prev
            if (e.n) { TevStage& t = prog.stage[e.n - 1];
            for (unsigned i = 0; i < 3; ++i) t.source = (t.source & ~(15u << (16 + 4 * i))) | asrc[i] << (16 + 4 * i); }
            (void)src0; (void)src1; (void)src2;
            break; }
        case GL_MODULATE: {
            unsigned src[3] = {tex, prev, prev};
            e.add(src, cop, aop, 1, 1, s.color, 1, 1);
            break; }
        case GL_BLEND: {
            // rgb = tex*prev + const*(1-texA); buffer holds const*(1-texA) (stage0)
            if (e.n + 3 <= 6) {
                unsigned src[3] = {14, tex, tex};
                unsigned invA[3] = {0, 3, 3}; // multiply const by (1-texA): operand of tex = inv alpha
                unsigned z[3] = {0, 0, 0};
                e.add(src, z, invA, 1, 0, s.color, 1, 1);
                prog.bufferUpdate |= 0x11; // stages 0 rgb+a -> buffer
                TevStage& t0 = prog.stage[e.n - 1];
                t0.source = (t0.source & ~(7u << 16)) | (14u << 16); // alpha sources harmless
                // stage1: prev * texA  (rgb), alpha = prev
                unsigned s1[3] = {prev, tex, tex};
                unsigned aRgb[3] = {0, 2, 2};
                e.add(s1, aRgb, z, 1, 0, s.color, 1, 1);
                TevStage& t1 = prog.stage[e.n - 1];
                (void)t1;
                // stage2: result + buffer
                unsigned s2[3] = {15, 13, 13};
                e.add(s2, z, z, 2, 0, s.color, 1, 1);
            } else {
                unsigned src[3] = {tex, prev, prev};
                e.add(src, cop, aop, 1, 1, s.color, 1, 1);
            }
            break; }
        case GL_COMBINE:
        default: {
            unsigned src[3], asrc[3];
            for (unsigned i = 0; i < 3; ++i) {
                src[i] = picaSource(s.srcRGB[i], u);
                if (src[i] == 15 && e.n == 0) src[i] = 0;
                asrc[i] = picaSource(s.srcAlpha[i], u);
                if (asrc[i] == 15 && e.n == 0) asrc[i] = 0;
                cop[i] = colorOperand(s.opRGB[i]);
                aop[i] = alphaOperand(s.opAlpha[i]);
            }
            bool three; unsigned cfn = combineFunc(s.combineRGB, three);
            bool th2; unsigned afn = combineFunc(s.combineAlpha, th2);
            if (s.combineRGB == GL_DOT3_RGB) afn = 0;
            if (s.combineRGB == GL_DOT3_RGBA) afn = 7;
            e.add(src, cop, aop, cfn, afn, s.color, s.rgbScale, s.alphaScale);
            if (e.n) { TevStage& t = prog.stage[e.n - 1];
            for (unsigned i = 0; i < 3; ++i)
                t.source = (t.source & ~(15u << (16 + 4 * i))) | asrc[i] << (16 + 4 * i); }
            break; }
        }
    }
    if (e.n == 0) e.keep(0, one);
    for (unsigned i = e.n; i < 6; ++i) {
        TevStage& t = prog.stage[i];
        t.source = kIdle[0]; t.operand = kIdle[1]; t.combiner = kIdle[2];
        t.constant = kIdle[3]; t.scale = kIdle[4];
    }
    prog.stageCount = e.n;
    prog.bufferColor = packConstant(one);
    return prog;
}
} // namespace gles1
