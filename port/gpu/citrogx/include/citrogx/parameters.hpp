#ifndef CITROGX_PARAMETERS_HPP
#define CITROGX_PARAMETERS_HPP

#include "citrogx/native_format.h"

namespace citrogx::native {

// RGBA registers for a surface.
struct Registers {
    std::int16_t color[3][4]; // C0, C1, C2
    std::uint8_t konst[4][4]; // K0 to K3
    std::uint8_t fog[4], material[4], ambient[4];
};

constexpr std::uint8_t clampByte(int v) {
    return std::uint8_t(v < 0 ? 0 : v > 255 ? 255 : v);
}

// Set unused or invalid derived results to zero.
inline void parametersOf(const Look& look, const Registers& c, std::uint8_t (&v)[P_Count]) {
    v[P_Zero] = 0;
    v[P_One] = 255;
    for (unsigned n = 1; n < 8; ++n) {
        v[P_Eighth + n] = std::uint8_t(32 * n);
    }
    v[9] = v[10] = v[11] = 0;
    for (unsigned r = 0; r < 3; ++r) {
        for (unsigned i = 0; i < 4; ++i) {
            v[P_Color + 4 * r + i] = std::uint8_t(c.color[r][i]);
            v[P_Sum + 4 * r + i] = clampByte(c.color[r][i]);
        }
    }
    for (unsigned r = 0; r < 4; ++r) {
        for (unsigned i = 0; i < 4; ++i) {
            v[P_Konst + 4 * r + i] = c.konst[r][i];
        }
    }
    for (unsigned i = 0; i < 4; ++i) {
        v[P_Fog + i] = i < 3 ? c.fog[i] : 255;
        v[P_Material + i] = c.material[i];
        v[P_Ambient + i] = c.ambient[i];
    }
    for (unsigned i = P_Derived; i < P_Sum; ++i) {
        v[i] = 0;
    }
    for (unsigned i = 0; i < look.derivedCount && i < P_Sum - P_Derived; ++i) {
        const Derived& d = look.derived[i];
        const auto valid = [i](unsigned p) { return p < P_Derived + i || (p >= P_Sum && p < P_Count); };
        if (!valid(d.a) || !valid(d.b) || !valid(d.c) || !valid(d.d) || d.scale > 2) {
            continue;
        }
        const int w = v[d.c] + (v[d.c] >> 7), m = (v[d.a] * (256 - w) + v[d.b] * w + 128) >> 8;
        const int r = (v[d.d] + (d.subtract ? -m : m)) * (1 << d.scale);
        v[P_Derived + i] = d.wrap ? std::uint8_t(r) : clampByte(r);
    }
}

} // namespace citrogx::native

#endif // CITROGX_PARAMETERS_HPP
