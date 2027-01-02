// Constants that the parts of the painter share with the vertex programs.
#ifndef CITROGX_PAINTER_PARTS_HPP
#define CITROGX_PAINTER_PARTS_HPP

#include "painter.hpp"

namespace citrogx {

// Uniform rows of scene.v.pica and hand.v.pica. Keep them in sync with both programs.
enum Row : unsigned {
    R_Palette = 0,
    R_Projection = 60,
    R_Texture = 64,
    R_Fog = 73,
    R_Low,
    R_Slope,
    R_MaterialFixed,
    R_MaterialVertex,
    R_Ambient,
    R_LightPlace0,
    R_LightColor0,
    R_LightPlace1,
    R_LightColor1,
    R_Pick,
    R_Movement = R_Pick + 4
};
static_assert(R_Palette + 3 * native::kGroupMatrices == R_Projection);

// Boolean uniforms of scene.v.pica. Each texture unit has three more bits from S_Unit0.
enum Switch : u32 {
    S_Lit = 1,
    S_SecondLight = 2,
    S_Picks = 4,
    S_FogInAlpha = 8,
    S_Normals = 16,
    S_Stretched = 32,
    S_Unit0 = 64
};
// Boolean uniforms of hand.v.pica.
enum HandSwitch : u32 { H_Behind = 1, H_More = 2 };

constexpr u32 kVideoMemory = 0x18000000; // Base address for vertex and index offsets.

} // namespace citrogx

#endif // CITROGX_PAINTER_PARTS_HPP
