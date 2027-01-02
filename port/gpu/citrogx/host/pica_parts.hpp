// Registers, number formats and arithmetic rules shared by the files of the model.
#ifndef CITROGX_HOST_PICA_PARTS_HPP
#define CITROGX_HOST_PICA_PARTS_HPP

#include "pica.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pica {

// Register numbers as in 3dbrew's "GPU/Internal Registers".
enum : unsigned {
    CullMode = 0x040,
    ViewportHalfWidth = 0x041,
    ViewportHalfHeight = 0x043,
    ClipEnable = 0x047,
    ClipPlane = 0x048,
    DepthScale = 0x04D,
    DepthOffset = 0x04E,
    OutputCount = 0x04F,
    OutputMap = 0x050,
    FlatColor = 0x058,
    PixelMask = 0x060,
    ScissorMode = 0x065,
    ScissorStart = 0x066,
    ScissorEnd = 0x067,
    ViewportOrigin = 0x068,
    DepthMode = 0x06D,
    TextureUnits = 0x080,
    Lighting0 = 0x08F,
    CombinerUpdate = 0x0E0,
    FogColor = 0x0E1,
    FogIndex = 0x0E6,
    FogData = 0x0E8,
    CombinerBuffer = 0x0FD,
    ColorOperation = 0x100,
    BlendFunction = 0x101,
    LogicOperation = 0x102,
    BlendColor = 0x103,
    AlphaTest = 0x104,
    StencilTest = 0x105,
    StencilOperation = 0x106,
    DepthColorMask = 0x107,
    FlushPixels = 0x111,
    ColorWrite = 0x113,
    DepthWrite = 0x115,
    DepthFormat = 0x116,
    ColorFormat = 0x117,
    Block32 = 0x11B,
    DepthAddress = 0x11C,
    ColorAddress = 0x11D,
    TargetSize = 0x11E,
    VertexBase = 0x200,
    VertexFormatLow = 0x201,
    VertexFormatHigh = 0x202,
    VertexBuffers = 0x203,
    IndexConfig = 0x227,
    VertexCount = 0x228,
    GeometryStage = 0x229,
    FirstVertex = 0x22A,
    DrawArrays = 0x22E,
    DrawElements = 0x22F,
    FixedIndex = 0x232,
    FixedData = 0x233,
    AttributeCount = 0x242,
    PrimitiveConfig = 0x25E,
    PrimitiveRestart = 0x25F,
    Bools = 0x2B0,
    Integers = 0x2B1,
    VertexEntry = 0x2BA,
    VertexOrder = 0x2BB,
    OutputMask = 0x2BD,
    UniformIndex = 0x2C0,
    UniformData = 0x2C1,
    CodeIndex = 0x2CB,
    CodeData = 0x2CC,
    DescriptorIndex = 0x2D5,
    DescriptorData = 0x2D6,
};
constexpr unsigned kStage[6]{0x0C0, 0x0C8, 0x0D0, 0x0D8, 0x0F0, 0x0F8};

inline float fromBits(u32 bits) {
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}
inline u32 toBits(float f) {
    u32 bits;
    std::memcpy(&bits, &f, 4);
    return bits;
}
inline float float24(u32 v) {
    const u32 rest = v & 0x7FFFFF;
    return rest ? fromBits((v >> 23 & 1) << 31 | ((rest >> 16) + 64) << 23 | (rest & 0xFFFF) << 7)
                : 0.f;
}
// Vertex programs keep 16 fraction bits.
inline float shorten(float f) {
    return fromBits(toBits(f) & ~127u);
}
// Zero times any value is zero, also for infinity.
inline float multiply(float a, float b) {
    return a == 0 || b == 0 ? 0.f : shorten(a * b);
}
inline int signExtend(u32 v, unsigned bits) {
    return int(v << (32 - bits)) >> (32 - bits);
}

inline bool passes(unsigned function, u32 a, u32 b) {
    switch (function & 7) {
    case 0:
        return false;
    case 1:
        return true;
    case 2:
        return a == b;
    case 3:
        return a != b;
    case 4:
        return a < b;
    case 5:
        return a <= b;
    case 6:
        return a > b;
    default:
        return a >= b;
    }
}

inline u8 byte(int v) {
    return u8(std::clamp(v, 0, 255));
}
// These rules come from the memory of a New 3DS. With them, the bright pass and the blur pass of
// five recorded pictures give the same bytes as the console. In the composite, 0.3 % of the
// bytes with glow differ. There the sample lies exactly between two filter weights.
inline int product(int a, int b) { // Nearest
    return (a * b + 127) / 255;
}
inline int interpolate(int a, int b, int part) { // Nearest up from b, but always down below b.
    const int step = (a - b) * part;
    return b + (step >= 0 ? (step + 127) / 255 : -((254 - step) / 255));
}
// The weights u and v have 6 bits. Each of the three terms loses its fraction separately.
inline int filter(int low, int right, int up, int corner, int u, int v) {
    const int both = u * v >> 6;
    return std::clamp(low + ((right - low) * u >> 6) - ((low - up) * v >> 6) +
                          ((low - right - up + corner) * both >> 6),
                      0, 255);
}
inline u8 wide(unsigned v, unsigned bits) { // Repeat the high bits in the low bits.
    switch (bits) {
    case 1:
        return v ? 255 : 0;
    case 4:
        return u8(v << 4 | v);
    case 5:
        return u8(v << 3 | v >> 2);
    default:
        return u8(v << 2 | v >> 4);
    }
}

constexpr unsigned kTargetBytes[]{4, 3, 2, 2, 2};
// Target and transfer formats: RGBA8, RGB8, RGB565, RGBA5551, RGBA4 in the transfer order.
inline Color unpack(unsigned textureFormat, const u8* p) {
    const unsigned half = p[0] | p[1] << 8;
    switch (textureFormat) {
    case 0:
        return {p[3], p[2], p[1], p[0]};
    case 1:
        return {p[2], p[1], p[0], 255};
    case 2:
        return {wide(half >> 11, 5), wide(half >> 6 & 31, 5), wide(half >> 1 & 31, 5),
                wide(half & 1, 1)};
    case 3:
        return {wide(half >> 11, 5), wide(half >> 5 & 63, 6), wide(half & 31, 5), 255};
    case 4:
        return {wide(half >> 12, 4), wide(half >> 8 & 15, 4), wide(half >> 4 & 15, 4),
                wide(half & 15, 4)};
    case 5:
        return {p[1], p[1], p[1], p[0]};
    case 6:
        return {p[1], p[0], 0, 255};
    case 7:
        return {p[0], p[0], p[0], 255};
    case 8:
        return {0, 0, 0, p[0]};
    case 9:
        return {wide(p[0] >> 4, 4), wide(p[0] >> 4, 4), wide(p[0] >> 4, 4), wide(p[0] & 15, 4)};
    default:
        return {255, 0, 255, 255};
    }
}
inline void pack(unsigned targetFormat, Color c, u8* p) {
    unsigned half = 0;
    switch (targetFormat) {
    case 0:
        p[0] = c.a, p[1] = c.b, p[2] = c.g, p[3] = c.r;
        return;
    case 1:
        p[0] = c.b, p[1] = c.g, p[2] = c.r;
        return;
    case 2:
        half = c.r >> 3 << 11 | c.g >> 3 << 6 | c.b >> 3 << 1 | c.a >> 7;
        break;
    case 3:
        half = c.r >> 3 << 11 | c.g >> 2 << 5 | c.b >> 3;
        break;
    default:
        half = c.r >> 4 << 12 | c.g >> 4 << 8 | c.b >> 4 << 4 | c.a >> 4;
        break;
    }
    p[0] = u8(half), p[1] = u8(half >> 8);
}
// Display transfers number the 16-bit formats in another order.
constexpr unsigned kTransferFormat[8]{0, 1, 3, 2, 4, 0, 0, 0};

inline u32 tiledPixel(u32 x, u32 row, u32 width) {
    return ((row >> 3) * (width >> 3) + (x >> 3)) * 64 + mortonIndex(x & 7, row & 7);
}

inline Color etc(const u8* block, unsigned x, unsigned y) {
    std::uint64_t v = 0;
    std::memcpy(&v, block, 8);
    const bool flip = v >> 32 & 1, differential = v >> 33 & 1;
    const bool second = (flip ? y : x) >= 2;
    int base[3];
    for (unsigned c = 0; c < 3; ++c) {
        const unsigned shift = 56 - 8 * c, field = unsigned(v >> shift) & 255;
        if (differential) {
            int part = int(field >> 3);
            if (second) {
                part = (part + signExtend(field & 7, 3)) & 31;
            }
            base[c] = wide(unsigned(part), 5);
        } else {
            base[c] = wide(second ? field & 15 : field >> 4, 4);
        }
    }
    static constexpr int kSteps[8][2]{{2, 8},   {5, 17},  {9, 29},   {13, 42},
                                      {18, 60}, {24, 80}, {33, 106}, {47, 183}};
    const unsigned table = unsigned(v >> (second ? 34 : 37)) & 7, n = x * 4 + y;
    int step = kSteps[table][v >> n & 1];
    if (v >> (n + 16) & 1) {
        step = -step;
    }
    return {byte(base[0] + step), byte(base[1] + step), byte(base[2] + step), 255};
}

} // namespace pica

#endif // CITROGX_HOST_PICA_PARTS_HPP
