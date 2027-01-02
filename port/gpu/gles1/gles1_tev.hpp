#ifndef GLES1_TEV_HPP
#define GLES1_TEV_HPP
/* GLES 1.1 TexEnv (REPLACE/MODULATE/DECAL/BLEND + GL_COMBINE/DOT3) -> PICA200
 * 6-stage TEV. Encoding follows citrogx/include/citrogx/hand.hpp exactly:
 *  stage words = {source, operand, combiner, constant(RGBA u32), scale}
 *  at reg::kStage[i] (words.hpp). Sources: 0 primary, 3/4/5 tex0/1/2,
 *  13 buffer, 14 constant, 15 previous. Colour operands: 0 RGB,1 invRGB,
 *  2 A,3 invA,4 R,5 invR,8 G,9 invG,12 B,13 invB. Alpha operand (3 bit):
 *  0 A,1 invA,2 R,3 invR,4 G,5 invG,6 B,7 invB.
 *  Functions: 0 pass-through(a),1 a*b,2 a+b,3 a+b-1/2,4 mix,5 a-b,
 *  6 DOT3(rgb),7 DOT3(rgba),8 a*b+c,9 (a+b)*c. */
#include <cstdint>
#include "backend.hpp"
#include "gles1_types.hpp"

namespace gles1 {

struct TevStage { std::uint32_t source = 0, operand = 0, combiner = 0, constant = 0, scale = 0; };

struct TexEnvState {
    GLenum mode = GL_MODULATE;        // REPLACE/MODULATE/DECAL/BLEND/COMBINE
    GLenum combineRGB = GL_MODULATE, combineAlpha = GL_MODULATE;
    GLenum srcRGB[3] = {GL_TEXTURE, GL_PREVIOUS, GL_CONSTANT};
    GLenum srcAlpha[3] = {GL_TEXTURE, GL_PREVIOUS, GL_CONSTANT};
    GLenum opRGB[3] = {GL_SRC_COLOR, GL_SRC_COLOR, GL_SRC_COLOR};
    GLenum opAlpha[3] = {GL_SRC_ALPHA, GL_SRC_ALPHA, GL_SRC_ALPHA};
    float color[4] = {0, 0, 0, 1};
    float rgbScale = 1, alphaScale = 1;
};

struct TevProgram {
    TevStage stage[6];
    unsigned stageCount = 0;
    std::uint8_t bufferUpdate = 0; // bits0-3 RGB, 4-7 A (stages 0-3 -> buffer)
    std::uint32_t bufferColor = 0;
    unsigned unitsMask = 0;        // texture units actually sampled
};

// Compile env[0..units) (unit0 first) into <=6 PICA stages. Previous chains
// across units; unit u samples PICA tex unit u. textureEnabled[u]=false units
// are skipped (their TexEnv does not apply).
TevProgram compileTexEnv(const TexEnvState* env, const bool* textureEnabled, unsigned units);

} // namespace gles1
#endif
