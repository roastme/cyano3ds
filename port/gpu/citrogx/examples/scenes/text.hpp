// Letters, boxes and buttons from one page image. The engine joins them into one draw.
#ifndef CITROGX_SCENES_TEXT_HPP
#define CITROGX_SCENES_TEXT_HPP

#include "kit.hpp"

namespace scenes {

// ---- The page ----

// Characters 32 to 126. A letter has 9 rows of 5 points. Bit 0 is the top left point.
constexpr std::uint64_t kLetters[]{
    0x0,           0x40108421,  0xa5,          0x295f57d4a,    0x11f0707c4, 0x462222231,
    0x593511526,   0x21,        0x104108444,   0x44421041,     0x9575480,   0x84f9080,
    0x11080000000, 0x38000,     0x40000000,    0x42222210,     0x3a318c62e, 0x1c4210862,
    0x7c444422e,   0x3a306422e, 0x211f4a988,   0x3a3083c3f,    0x3a317844c, 0x10842221f,
    0x3a317462e,   0x1910f462e, 0x40000400,    0x11080000800,  0x208208888, 0x1f07c00,
    0x44441041,    0x10044422e, 0x783daf62e,   0x4631fc62e,    0x3e317c62f, 0x3a210862e,
    0x3e318c62f,   0x7c217843f, 0x4217843f,    0x3a31e862e,    0x4631fc631, 0x1c4210847,
    0x19284211c,   0x452519531, 0x7c2108421,   0x46318d771,    0x4631cd671, 0x3a318c62e,
    0x4217c62f,    0x59358c62e, 0x45257c62f,   0x3a307062e,    0x10842109f, 0x3a318c631,
    0x11518c631,   0x47758c631, 0x462a22a31,   0x108422a31,    0x7c222221f, 0x1c2108427,
    0x420820821,   0x1c8421087, 0x4544,        0xf800000000,   0x41,        0x7a3e83800,
    0x3e318bc21,   0x3a218b800, 0x7a318fa10,   0x383f8b800,    0x8423884c,  0xe87a318f800,
    0x46318bc21,   0x42108401,  0x32108421004, 0x24a32a421,    0x82108421,  0x56b5abc00,
    0x46318bc00,   0x3a318b800, 0x10be318bc00, 0x1087a318f800, 0x42119400,  0x3e0e0f800,
    0x304211c42,   0x7a318c400, 0x11518c400,   0x7ab5ad400,    0x454454400, 0xe87a318c400,
    0x7c4447c00,   0x30420884c, 0x42108421,    0xc8441083,     0x6c800,
};
constexpr float kPoint = 1.5f; // Texels between two points.

// Distance from a place to a letter in points. The letter is the lines between its near points.
inline float toLetter(std::uint64_t letter, float x, float y) {
    const auto on = [&](int i, int j) {
        return i >= 0 && i < 5 && j >= 0 && j < 9 && (letter >> (5 * j + i) & 1);
    };
    constexpr int right[]{0, 1, -1, 0, 1}, below[]{0, 0, 1, 1, 1};
    const int column = int(std::floor(x)), row = int(std::floor(y));
    float nearest = 9;
    for (int j = row - 1; j <= row + 2; ++j) {
        for (int i = column - 1; i <= column + 2; ++i) {
            for (unsigned k = 0; k < 5; ++k) {
                const int a = i + right[k], b = j + below[k];
                // Two points at right angles already join a corner. It has no diagonal.
                if (!on(i, j) || !on(a, b) || (a != i && b != j && (on(a, j) || on(i, b)))) {
                    continue;
                }
                const V3 line{float(a - i), float(b - j)}, to{x - float(i), y - float(j)};
                const float part = std::clamp(dot(to, line) / std::max(dot(line, line), 1.f), 0.f, 1.f);
                nearest = std::min(nearest, std::hypot(to.x - line.x * part, to.y - line.y * part));
            }
        }
    }
    return nearest;
}

// The part of a texel inside a shape. away is the distance to its edge. It is negative inside.
constexpr float inside(float away) {
    return std::clamp(0.5f - away, 0.f, 1.f);
}
// Red is the letter. Alpha is the letter and a border of one texel.
inline Texel letterTexel(std::uint64_t letter, float x, float y) {
    const float away = kPoint * toLetter(letter, (x - 2.25f) / kPoint, (y - 2.25f) / kPoint);
    const float red = inside(away - 0.75f);
    return {{red, red, red}, inside(away - 1.75f)};
}
// A square of 30 texels with round corners. The box has a light edge and the disc a dark one.
inline Texel boxTexel(bool disc, float x, float y) {
    const float radius = disc ? 15.f : 8.f;
    const float a = std::fabs(x - 16) - 15 + radius, b = std::fabs(y - 16) - 15 + radius;
    const float away =
        std::hypot(std::max(a, 0.f), std::max(b, 0.f)) + std::min(std::max(a, b), 0.f) - radius;
    const float red = disc ? inside(away + 1.5f) : inside(-1.5f - away);
    return {{red, red, red}, inside(away) * (disc ? 1 : blend(0.80f, 1, red))};
}

// ---- The window ----

// Red of the page mixes the dark color C0 with the vertex color.
constexpr native::Look kPage = look({{mix(Fixed, Raster, redOf(Image0)), times(Image0, Raster), C0}});

// Use pixels from the top left of the 400 x 240 screen.
class Page {
public:
    // Compute the page: 16 x 6 letters of 16 texels, then a box and a disc of 32 texels.
    bool make() {
        image_ = texture(
            8, 7, Clamped,
            [](float u, float v) {
                const float x = 256 * u, y = 128 * (1 - v);
                const unsigned n = 16 * unsigned(y / 16) + unsigned(x / 16);
                if (n < std::size(kLetters)) {
                    return letterTexel(kLetters[n], std::fmod(x, 16.f), std::fmod(y, 16.f));
                }
                return y > 96 && x < 64 ? boxTexel(x > 32, std::fmod(x, 32.f), y - 96) : Texel{{}, 0};
            },
            false);
        return image_;
    }

    // Call after the scene, one time in each step.
    void begin(Color dark) {
        constexpr float screen[4][4]{{2.f / 400, 0, 0, -1}, {0, -2.f / 240, 0, 1}, {}, {0, 0, 0, 1}};
        gx::flat(screen);
        gx::Surface s = surface(kPage, pixels(Over, NoDepth));
        s.image[0] = image_;
        put(s.colors.color[0], dark);
        surface_ = gx::keepSurface(s);
    }

    // Write a line and return its right end. y is the top of the capital letters.
    float text(const char* line, float x, float y, Color color) const {
        for (; *line; ++line) {
            const unsigned n = unsigned(*line) - 32;
            if (n == 0 || n >= std::size(kLetters)) {
                x += 5;
                continue;
            }
            const float last = lastColumn(kLetters[n]), width = std::ceil(4 + kPoint * last);
            const float s = float(n % 16 * 16), t = float(n / 16 * 16);
            quad(x - 2, y - 2, width, 16, s, t, width, 16, color);
            x += std::ceil(kPoint * (last + 2));
        }
        return x;
    }

    // Nine rectangles from one image. The corners keep their size.
    void box(float x, float y, float width, float height, Color edge) const {
        constexpr float cut[]{0, 10, 22, 32};
        const float across[]{0, 10, width - 10, width}, down[]{0, 10, height - 10, height};
        for (unsigned j = 0; j < 3; ++j) {
            for (unsigned i = 0; i < 3; ++i) {
                quad(x + across[i], y + down[j], across[i + 1] - across[i], down[j + 1] - down[j],
                     cut[i], 96 + cut[j], cut[i + 1] - cut[i], cut[j + 1] - cut[j], edge);
            }
        }
    }

    // A disc of 20 pixels with a letter.
    void button(char letter, float x, float y, Color color) const {
        const char line[]{letter, 0};
        quad(x, y, 20, 20, 32, 96, 32, 32, color);
        text(line, x + 6, y + 5, {1, 1, 1});
    }

    const native::Image* image() const { return image_; }

private:
    static float lastColumn(std::uint64_t letter) {
        unsigned c = 4;
        while (c && !(letter >> c & 0x10842108421u)) {
            --c;
        }
        return float(c);
    }
    // s, t, w and h select the texels from the top left of the page.
    void quad(float x, float y, float width, float height, float s, float t, float w, float h,
              Color color) const {
        auto* v = gx::quads<gx::Vertex>(surface_, gx::eye());
        for (unsigned k = 0; k < 4; ++k) {
            const float right = k == 1 || k == 2 ? 1.f : 0.f, low = k >= 2 ? 1.f : 0.f;
            v[k] = {x + right * width,
                    y + low * height,
                    0,
                    (s + right * w) / 256,
                    1 - (t + low * h) / 128,
                    {byteOf(color.x), byteOf(color.y), byteOf(color.z), 255}};
        }
    }
    const native::Image* image_{};
    const gx::Surface* surface_{};
};

} // namespace scenes

#endif // CITROGX_SCENES_TEXT_HPP
