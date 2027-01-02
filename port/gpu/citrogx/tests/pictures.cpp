// Draw with the whole engine on the software PICA200. Check the pixels of the pictures.
#include <citrogx/hand.hpp>
#include <citrogx/post.hpp>
#include <citrogx/render.hpp>

#include "device.hpp"
#include "picture.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

namespace {
namespace gx = citrogx;
namespace host = citrogx::host;
namespace native = citrogx::native;
using namespace citrogx::hand;

#define CHECK(condition)                                                                               \
    do {                                                                                               \
        if (!(condition)) {                                                                            \
            std::fprintf(stderr, "%s:%d: %s failed\n", __func__, __LINE__, #condition);                \
            return false;                                                                              \
        }                                                                                              \
    } while (false)

using Rgba = std::array<std::uint8_t, 4>;

Rgba at(const host::Picture& p, unsigned x, unsigned y) {
    const auto* c = p.at(x, y);
    return {c[0], c[1], c[2], c[3]};
}
// The buffer that the draws write. It has alpha, unlike the LCD.
host::Picture screen() {
    return host::buffer(gx::device::screen().color, 400, 240, 0, 256);
}

// ---- Scenes ----

constexpr native::Look kFlat = look({{keep(Raster), keep(Raster)}});

void whole() {
    gx::viewport(0, 0, 400, 240);
    gx::scissor(0, 0, 400, 240);
}
// Use pixels from the top left. Depth goes from 0 (far) to 1 (near).
void pixelView() {
    static constexpr float projection[4][4]{
        {2 / 400.f, 0, 0, -1}, {0, -2 / 240.f, 0, 1}, {0, 0, -1, 0}, {0, 0, 0, 1}};
    whole();
    gx::flat(projection);
}
// Look along negative Z from the origin. The near distance is 1.
void eyeView(float focal = 1.5f) {
    constexpr float nearest = 1, farthest = 4096, k = nearest / (nearest - farthest);
    const float projection[4][4]{
        {focal * 240 / 400, 0, 0, 0}, {0, focal, 0, 0}, {0, 0, k, k * farthest}, {0, 0, -1, 0}};
    whole();
    gx::camera(gx::Slot::Scene, {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}}, projection);
}

void rectangle(const gx::Surface& s, float x, float y, float width, float height, float depth,
               Rgba color, float s0 = 0, float t0 = 0, float s1 = 1, float t1 = 1) {
    auto* v = gx::quads(gx::keepSurface(s), gx::eye());
    if (!v) {
        return;
    }
    v[0] = {x, y, depth, s0, t0, {}};
    v[1] = {x + width, y, depth, s1, t0, {}};
    v[2] = {x + width, y + height, depth, s1, t1, {}};
    v[3] = {x, y + height, depth, s0, t1, {}};
    for (unsigned i = 0; i < 4; ++i) {
        std::copy(color.begin(), color.end(), v[i].color);
    }
}

struct Point {
    float x, y, z;
};
void face(const gx::Surface& s, Point a, Point b, Point c, Point d, Rgba color) {
    auto* v = gx::quads<gx::PlainVertex>(gx::keepSurface(s), gx::eye());
    if (!v) {
        return;
    }
    const Point points[4]{a, b, c, d};
    for (unsigned i = 0; i < 4; ++i) {
        v[i] = {points[i].x, points[i].y, points[i].z, {color[0], color[1], color[2], color[3]}};
    }
}

// ---- Numbers ----

// Draw one cell for each pair of bytes. The material reads them from C0 and C1, or from raster red and green.
template <class Expected> bool combines(const native::Look& material, Expected&& expected) {
    constexpr unsigned kCell = 8, kAcross = 400 / kCell, kDown = 240 / kCell;
    const auto one = [](unsigned i) { return std::uint8_t(i * 37 % 256); };
    const auto two = [](unsigned i) { return std::uint8_t(i * 101 % 256); };
    const auto p = host::draw([&] {
        pixelView();
        for (unsigned i = 0; i < kAcross * kDown; ++i) {
            gx::Surface s = surface(material, pixels(Opaque, NoDepth));
            std::fill_n(s.colors.color[0], 4, std::int16_t(one(i)));
            std::fill_n(s.colors.color[1], 4, std::int16_t(two(i)));
            rectangle(s, float(i % kAcross * kCell), float(i / kAcross * kCell), kCell, kCell, 0.5f,
                      {one(i), two(i), 0, 255});
        }
    });
    CHECK(p && gx::numbers().lost == 0);
    for (unsigned i = 0; i < kAcross * kDown; ++i) {
        const auto c = at(p, i % kAcross * kCell + 1, i / kAcross * kCell + 1);
        const unsigned e = expected(one(i), two(i));
        if (c[0] != e || c[2] != e) {
            std::fprintf(stderr, "%u and %u give %u, not %u\n", one(i), two(i), c[0], e);
            return false;
        }
    }
    return true;
}

bool combinerRoundsEachProductToNearest() {
    static constexpr auto product = look({{keep(Fixed), keep(Fixed), C0}, //
                                          {times(Before, Fixed), keep(Fixed), C1}});
    CHECK(combines(product, [](unsigned a, unsigned b) { return (a * b + 127) / 255; }));
    static constexpr auto doubledProduct =
        look({{keep(Fixed), keep(Fixed), C0}, {doubled(times(Before, Fixed)), keep(Fixed), C1}});
    CHECK(combines(doubledProduct,
                   [](unsigned a, unsigned b) { return std::min(2 * ((a * b + 127) / 255), 255u); }));
    static constexpr auto sum =
        look({{keep(Fixed), keep(Fixed), C0}, {timesAdd(Before, Fixed, Before), keep(Fixed), C1}});
    CHECK(
        combines(sum, [](unsigned a, unsigned b) { return std::min((a * b + 127) / 255 + a, 255u); }));
    return true;
}

bool combinerClampsAfterEachStage() {
    // 255 + b clamps to 255 before the subtraction.
    static constexpr auto clamped = look({{keep(Fixed), keep(Fixed), Full},
                                          {add(Before, Fixed), keep(Fixed), C1},
                                          {subtract(Before, Fixed), keep(Fixed), C0}});
    CHECK(combines(clamped, [](unsigned a, unsigned) { return 255 - a; }));
    static constexpr auto negative =
        look({{keep(Fixed), keep(Fixed), C0}, {subtract(Before, Fixed), keep(Fixed), C1}});
    CHECK(combines(negative, [](unsigned a, unsigned b) { return a > b ? a - b : 0; }));
    return true;
}

// The calculations in Appendix B of the manual.
bool stagesGiveOtherOperations() {
    constexpr Arg a = redOf(Raster), b = greenOf(Raster);
    constexpr Half alpha = keep(Fixed), again = fourfold(keep(Before));
    using u = unsigned;
    static constexpr auto lower = look({{subtract(a, b), alpha}, {subtract(a, Before), alpha}});
    CHECK(combines(lower, [](u x, u y) { return std::min(x, y); }));
    static constexpr auto higher = look({{subtract(a, b), alpha}, {add(Before, b), alpha}});
    CHECK(combines(higher, [](u x, u y) { return std::max(x, y); }));
    static constexpr auto difference = keeping(
        look({{subtract(a, b), alpha}, {subtract(b, a), alpha}, {add(Before, Kept), alpha}}), 0);
    CHECK(combines(difference, [](u x, u y) { return x > y ? x - y : y - x; }));
    static constexpr auto above =
        look({{fourfold(subtract(a, b)), alpha}, {again, alpha}, {again, alpha}, {again, alpha}});
    CHECK(combines(above, [](u x, u y) { return x > y ? 255 : 0; }));
    static constexpr auto sum = look({{subtract(a, inverse(b)), alpha}});
    CHECK(combines(sum, [](u x, u y) { return x + y > 255 ? x + y - 255 : 0; }));
    static constexpr auto screened =
        look({{times(inverse(a), inverse(b)), alpha}, {keep(inverse(Before)), alpha}});
    CHECK(combines(screened, [](u x, u y) { return 255 - ((255 - x) * (255 - y) + 127) / 255; }));
    static constexpr auto lamps = look({{addTimes(a, b, Fixed), alpha, all(native::P_Eighth + 4)}});
    CHECK(combines(lamps, [](u x, u y) { return (std::min(x + y, 255u) * 128 + 127) / 255; }));
    return true;
}

// look() rejects this stage, so change the registers of a correct one.
bool combinerReadsTwoOutsideOperands() {
    static constexpr auto wrong = [] {
        native::Look l =
            look({{keep(Fixed), keep(Fixed), C0}, {mix(Raster, Image0, Fixed), keep(Before)}});
        l.stage[1].source &= ~0xF00u;                                // The third source is the raster.
        l.stage[1].operand = (l.stage[1].operand & ~0xF00u) | 0x200; // Its operand is alpha.
        return l;
    }();
    const auto p = host::draw([] {
        pixelView();
        auto* image = gx::keepImage(native::PixelFormat::L8, 3, 3);
        if (!image) {
            return;
        }
        std::fill_n(static_cast<std::uint8_t*>(gx::pixelsOf(image)), 64, std::uint8_t(100));
        gx::Surface s = surface(wrong, pixels(Opaque, NoDepth));
        s.image[0] = image;
        std::fill_n(s.colors.color[0], 4, std::int16_t(64));
        rectangle(s, 0, 0, 16, 16, 0.5f, {200, 200, 200, 255});
    });
    CHECK(p);
    // With the alpha of the raster the result is 100. The GPU uses the 64 of the stage before.
    CHECK(at(p, 8, 8)[0] == 174);
    return true;
}

// Stage 0 has no stage before it. 3dbrew gives this rule.
bool firstStageReadsItsThirdOperand() {
    static constexpr auto first = [] {
        native::Look l = look({{keep(Fixed), keep(Fixed), C0}});
        l.stage[0].source = (l.stage[0].source & ~0xF0Fu) | 0x00F; // The stage before, -, the raster.
        return l;
    }();
    const auto p = host::draw([] {
        pixelView();
        rectangle(surface(first, pixels(Opaque, NoDepth)), 0, 0, 16, 16, 0.5f, {200, 100, 50, 255});
    });
    CHECK(p);
    const auto c = at(p, 8, 8);
    CHECK(c[0] == 200 && c[1] == 100 && c[2] == 50);
    return true;
}

bool filterUsesSixBitWeights() {
    // Two texels across 128 pixels: 0 on the left, 255 on the right.
    const auto p = host::draw([] {
        pixelView();
        auto* image = gx::keepImage(native::PixelFormat::L8, 3, 3);
        if (!image) {
            return;
        }
        image->minFilter = image->magFilter = 1;
        auto* texels = static_cast<std::uint8_t*>(gx::pixelsOf(image));
        for (unsigned y = 0; y < 8; ++y) {
            for (unsigned x = 0; x < 8; ++x) {
                texels[native::texelIndex(x, y, 8)] = x < 4 ? 0 : 255;
            }
        }
        static constexpr auto material = look({{keep(Image0), keep(Image0)}});
        gx::Surface s = surface(material, pixels(Opaque, NoDepth));
        s.image[0] = image;
        // One texel covers 128 pixels. The edge between the texel centers starts at pixel 64.
        rectangle(s, 0, 0, 256, 16, 0.5f, {}, 3 / 8.f, 0, 5 / 8.f, 1);
    });
    CHECK(p);
    for (unsigned x = 0; x < 256; ++x) {
        const float place = (float(x) + 0.5f) / 128 - 0.5f; // Texel centers at 0 and 1.
        const int part = std::clamp(int(std::floor(place * 64)), 0, 64);
        const int expected = part < 64 ? 255 * part >> 6 : 255;
        CHECK(std::abs(int(at(p, x, 8)[0]) - expected) <= 4); // One step of the weight.
        if (x) {
            CHECK(at(p, x, 8)[0] >= at(p, x - 1, 8)[0]);
        }
    }
    CHECK(at(p, 10, 8)[0] == 0 && at(p, 250, 8)[0] == 255);
    CHECK(at(p, 128, 8)[0] == 255 * 32 >> 6);
    return true;
}

// The chip counts texels with 16 bits. An image of 256 texels can repeat 128 times.
bool texelCounterStopsAtItsEnd() {
    const auto p = host::draw([] {
        pixelView();
        auto* image = gx::keepImage(native::PixelFormat::L8, 8, 3);
        if (!image) {
            return;
        }
        image->wrapS = 1; // Repeat
        auto* texels = static_cast<std::uint8_t*>(gx::pixelsOf(image));
        for (unsigned y = 0; y < 8; ++y) {
            for (unsigned x = 0; x < 256; ++x) {
                texels[native::texelIndex(x, y, 256)] = std::uint8_t(x);
            }
        }
        static constexpr auto material = look({{keep(Image0), keep(Image0)}});
        gx::Surface s = surface(material, pixels(Opaque, NoDepth));
        s.image[0] = image;
        rectangle(s, 0, 0, 128, 16, 0.5f, {}, 127, 0, 129, 1); // One pixel covers four texels.
    });
    CHECK(p);
    for (unsigned x = 0; x < 128; ++x) {
        const int expected = x < 64 ? int(4 * x + 2) : 255;
        CHECK(std::abs(int(at(p, x, 8)[0]) - expected) <= 2);
    }
    return true;
}

// The light and the quarter that the engine adds give 26.9 to the left corners and 27.9 to the right
// corners. The chip cuts them to 26 and 27 before it mixes them.
bool cornersLoseTheirFraction() {
    const auto p = host::draw([] {
        pixelView();
        gx::Surface s = surface(kFlat, pixels(Opaque, NoDepth));
        s.channel[0] |= native::ChannelLit;
        std::fill_n(s.colors.ambient, 3, 252);
        auto* v = gx::quads<gx::PlainVertex>(gx::keepSurface(s), gx::eye());
        if (!v) {
            return;
        }
        v[0] = {0, 0, 0.5f, {27, 27, 27, 255}};
        v[1] = {200, 0, 0.5f, {28, 28, 28, 255}};
        v[2] = {200, 8, 0.5f, {28, 28, 28, 255}};
        v[3] = {0, 8, 0.5f, {27, 27, 27, 255}};
    });
    CHECK(p);
    for (unsigned x = 0; x < 200; ++x) {
        CHECK(at(p, x, 4)[0] == 26);
    }
    return true;
}

// Draw an image of 64 x 64 texels with four levels: gray 40, 100, 160 and 220. The image is on its
// corner. From one pixel to the next, s and t both change by the same number of texels.
unsigned levelGray(float texels, std::int16_t bias = 0, bool mix = false) {
    const auto p = host::draw([&] {
        pixelView();
        // The memory of 64 x 128 texels holds all levels.
        auto* image = gx::keepImage(native::PixelFormat::L8, 6, 7);
        auto* v = gx::vertices<gx::Vertex>(4);
        if (!image || !v) {
            return;
        }
        image->height = 64, image->heightLog2 = 6;
        image->levels = 4, image->maxLevel = 3 * 8, image->levelBias = bias;
        if (mix) {
            image->minFilter = 5, image->flags |= native::ImageBlended;
        }
        image->wrapS = image->wrapT = 1; // Repeat
        auto* to = static_cast<std::uint8_t*>(gx::pixelsOf(image));
        for (unsigned level = 0; level < 4; ++level) {
            const unsigned size = 64u >> level;
            std::fill_n(to, size * size, std::uint8_t(40 + 60 * level));
            to += size * size;
        }
        static constexpr auto material = look({{keep(Image0), keep(Image0)}});
        gx::Surface s = surface(material, pixels(Opaque, NoDepth));
        s.image[0] = image;
        const float k = texels / 64;
        for (unsigned i = 0; i < 4; ++i) {
            const float x = i == 1 || i == 2 ? 40 : 0, y = i < 2 ? 0 : 40;
            v[i] = {x, y, 0.5f, k * (x + y), k * (x - y), {}};
        }
        gx::batch(gx::keepSurface(s), gx::eye(), gx::Primitive::Quads, v, 4);
    });
    return at(p, 20, 20)[0];
}

bool levelComesFromTheLargestChange() {
    // The change of s and t together is 1.7 texels. Its length would select level 1.
    CHECK(levelGray(0.9f) == 40 && levelGray(1.2f) == 40);
    CHECK(levelGray(1.6f) == 100 && levelGray(2.5f) == 100);
    CHECK(levelGray(3.2f) == 160);
    return true;
}

bool levelBiasHasALimit() {
    CHECK(levelGray(0.9f, 100) == 100 && levelGray(0.9f, 1500) == 220);
    CHECK(levelGray(0.9f, 1600) == 220 && levelGray(7, -3000) == 40);
    return true;
}

// Between two levels, the weights have a sum of 63 parts of 64.
bool levelMixLosesLight() {
    const auto mixed = [](int near, int far, int part) {
        return unsigned(near * (63 - part) + far * part + 32) >> 6;
    };
    // The change is one texel and a small part. Thus the bias selects the level.
    const auto gray = [](int bias) { return levelGray(1.003f, std::int16_t(bias), true); };
    CHECK(gray(0) == 40 && gray(100) == 100 && gray(300) == 220);
    CHECK(gray(150) == mixed(100, 160, 32) && gray(125) == mixed(100, 160, 16));
    return true;
}

// Fill one 8 x 8 texture with the same block of bytes. Return the color that the screen gets.
Rgba sampled(native::PixelFormat format, std::initializer_list<std::uint8_t> block) {
    host::draw([&] {
        pixelView();
        auto* image = gx::keepImage(format, 3, 3);
        if (!image) {
            return;
        }
        auto* bytes = static_cast<std::uint8_t*>(gx::pixelsOf(image));
        for (std::size_t i = 0; i < 8 * native::bitsPerPixel(format); ++i) {
            bytes[i] = block.begin()[i % block.size()];
        }
        static constexpr auto material = look({{keep(Image0), keep(Image0)}});
        gx::Surface s = surface(material, pixels(Opaque, Opaque, NoDepth));
        s.image[0] = image;
        rectangle(s, 0, 0, 8, 8, 0.5f, {});
    });
    return at(screen(), 4, 4);
}

bool everyTextureFormatDecodes() {
    using F = native::PixelFormat;
    CHECK(sampled(F::RGBA8, {0x11, 0x22, 0x33, 0x44}) == (Rgba{0x44, 0x33, 0x22, 0x11}));
    CHECK(sampled(F::RGB8, {0x22, 0x33, 0x44}) == (Rgba{0x44, 0x33, 0x22, 255}));
    // Short channels repeat their high bits: 5-bit 16 is 132 and 6-bit 32 is 130.
    CHECK(sampled(F::RGBA5551, {0x21, 0x84}) == (Rgba{132, 132, 132, 255}));
    CHECK(sampled(F::RGB565, {0x10, 0x84}) == (Rgba{132, 130, 132, 255}));
    CHECK(sampled(F::RGBA4, {0x21, 0x43}) == (Rgba{0x44, 0x33, 0x22, 0x11}));
    CHECK(sampled(F::LA8, {0x55, 0x66}) == (Rgba{0x66, 0x66, 0x66, 0x55}));
    CHECK(sampled(F::HILO8, {0x55, 0x66}) == (Rgba{0x66, 0x55, 0, 255}));
    CHECK(sampled(F::L8, {0x77}) == (Rgba{0x77, 0x77, 0x77, 0x77})); // The engine reads L as alpha.
    CHECK(sampled(F::A8, {0x77}) == (Rgba{0, 0, 0, 0x77}));
    CHECK(sampled(F::LA4, {0x95}) == (Rgba{0x99, 0x99, 0x99, 0x55}));
    CHECK(sampled(F::L4, {0x99}) == (Rgba{0x99, 0x99, 0x99, 0x99}));
    CHECK(sampled(F::A4, {0x99}) == (Rgba{0, 0, 0, 0x99}));
    // ETC1: both halves use color (8, 4, 2) * 17 and table 0. Index 0 of each texel adds 2.
    CHECK(sampled(F::ETC1, {0, 0, 0, 0, 0, 0x22, 0x44, 0x88}) == (Rgba{138, 70, 36, 255}));
    CHECK(sampled(F::ETC1A4, {0xBB, 0xBB, 0xBB, 0xBB, 0xBB, 0xBB, 0xBB, 0xBB, 0, 0, 0, 0, 0, 0x22, 0x44,
                              0x88}) == (Rgba{138, 70, 36, 0xBB}));
    return true;
}

// ---- Tests of a pixel ----

bool nearSurfacesHideFarSurfaces() {
    const gx::Surface s = surface(kFlat, pixels(Opaque, DepthWritten));
    const auto p = host::draw([&] {
        pixelView();
        rectangle(s, 0, 0, 100, 100, 0.8f, {255, 0, 0, 255});
        rectangle(s, 50, 0, 100, 100, 0.4f, {0, 255, 0, 255});
        rectangle(s, 0, 50, 200, 20, 0.9f, {0, 0, 255, 255});
    });
    CHECK(p && at(p, 25, 25) == (Rgba{255, 0, 0, 255}) && at(p, 75, 25) == (Rgba{255, 0, 0, 255}));
    CHECK(at(p, 125, 25) == (Rgba{0, 255, 0, 255}) && at(p, 75, 60) == (Rgba{0, 0, 255, 255}));
    return true;
}

bool blendsReadTheScreen() {
    const auto p = host::draw([] {
        pixelView();
        rectangle(surface(kFlat, pixels(Opaque, NoDepth)), 0, 0, 90, 10, 0.5f, {200, 100, 50, 255});
        rectangle(surface(kFlat, pixels(Over, NoDepth)), 0, 0, 30, 10, 0.5f, {0, 0, 0, 102});
        rectangle(surface(kFlat, pixels(Added, NoDepth)), 30, 0, 30, 10, 0.5f, {100, 100, 100, 0});
        rectangle(surface(kFlat, pixels(Multiplied, NoDepth)), 60, 0, 30, 10, 0.5f, {51, 255, 0, 0});
    });
    CHECK(p && at(p, 15, 5) == (Rgba{120, 60, 30, 255}));
    CHECK(at(p, 45, 5) == (Rgba{255, 200, 150, 255}));
    CHECK(at(p, 75, 5) == (Rgba{40, 100, 0, 255}));
    return true;
}

bool marksLimitLaterDraws() {
    const gx::Surface plain = surface(kFlat, pixels(Opaque, NoDepth));
    const auto p = host::draw([&] {
        pixelView();
        rectangle(marked(plain, gx::Marks::Set, 3), 0, 0, 40, 40, 0.5f, {10, 10, 10, 255});
        rectangle(marked(plain, gx::Marks::Where), 0, 0, 80, 80, 0.5f, {20, 20, 20, 255});
        rectangle(marked(plain, gx::Marks::Clear, 3), 0, 0, 20, 80, 0.5f, {30, 30, 30, 255});
        rectangle(marked(plain, gx::Marks::Where), 0, 0, 80, 80, 0.5f, {40, 40, 40, 255});
    });
    CHECK(p && at(p, 10, 10)[0] == 30 && at(p, 30, 10)[0] == 40);
    CHECK(at(p, 60, 10)[0] == 0 && at(p, 10, 60)[0] == 0);
    return true;
}

bool scissorAndClipKeepTheEdges() {
    const gx::Surface s = surface(kFlat, pixels(Opaque, NoDepth));
    const auto p = host::draw([&] {
        pixelView();
        gx::scissor(100, 50, 30, 20);
        rectangle(s, -1000, -1000, 3000, 3000, 0.5f, {255, 255, 255, 255});
    });
    unsigned count = 0;
    for (unsigned y = 0; p && y < 240; ++y) {
        for (unsigned x = 0; x < 400; ++x) {
            const bool inside = x >= 100 && x < 130 && y >= 50 && y < 70;
            CHECK((at(p, x, y)[0] == 255) == inside);
            count += inside;
        }
    }
    CHECK(count == 600);
    return true;
}

// ---- Frames ----

bool fogFollowsTheDistance() {
    static constexpr auto material = fogged(look({{keep(Raster), keep(Raster)}}));
    gx::Surface s = surface(material, pixels(Opaque, NoDepth));
    s.colors.fog[2] = 255;
    s.fogStart = 100, s.fogEnd = 300;
    const auto p = host::draw([&] {
        eyeView();
        const float z[]{-50, -150, -200, -250, -400};
        for (unsigned i = 0; i < 5; ++i) {
            gx::viewport(float(80 * i), 0, 80, 240);
            const float r = -z[i];
            face(s, {-r, -r, z[i]}, {r, -r, z[i]}, {r, r, z[i]}, {-r, r, z[i]}, {255, 0, 0, 255});
        }
    });
    CHECK(p);
    const int expected[]{0, 64, 128, 191, 255};
    for (unsigned i = 0; i < 5; ++i) {
        const auto c = at(p, 80 * i + 40, 120);
        CHECK(std::abs(int(c[2]) - expected[i]) <= 2 && std::abs(int(c[0]) - (255 - expected[i])) <= 2);
    }
    return true;
}

// The sides of one quad in the two pictures of a step. The LCD keeps only the last picture, so read
// the triangles. The first two of each picture clear the screen. The target lies on its side: Y goes
// to the left of the screen.
struct Sides {
    long left, right;
};
template <class Scene> std::array<Sides, 2> sidesOfAStep(Scene&& scene) {
    std::array<Sides, 2> sides{Sides{400, 0}, Sides{400, 0}};
    unsigned triangles = 0;
    host::gpu()->onTriangle = [&](const pica::Vertex(&v)[3]) {
        if (triangles % 4 >= 2 && triangles < 8) {
            for (const auto& corner : v) {
                const long x = std::lround(200 - 200 * corner.slot[1] / corner.slot[3]);
                Sides& s = sides[triangles / 4];
                s = {std::min(s.left, x), std::max(s.right, x)};
            }
        }
        ++triangles;
    };
    host::draw(scene, 2);
    host::gpu()->onTriangle = nullptr;
    if (triangles != 8) {
        return {};
    }
    return sides;
}

bool intermediatePicturesUseTheMiddlePose() {
    // A square with its right edge at x + 10, at distance 100.
    const auto scene = [](float before, float now) {
        struct Kept {
            gx::Matrix before, now;
            gx::Pose pose;
        };
        eyeView();
        auto* k = gx::keep<Kept>();
        auto* v = gx::vertices<gx::PlainVertex>(4);
        if (!k || !v) {
            return;
        }
        k->before = {{{1, 0, 0, before}, {0, 1, 0, 0}, {0, 0, 1, -100}}};
        k->now = {{{1, 0, 0, now}, {0, 1, 0, 0}, {0, 0, 1, -100}}};
        k->pose = {};
        k->pose.now = &k->now, k->pose.before = &k->before, k->pose.count = 1;
        const Point points[4]{{-10, -10, 0}, {10, -10, 0}, {10, 10, 0}, {-10, 10, 0}};
        for (unsigned i = 0; i < 4; ++i) {
            v[i] = {points[i].x, points[i].y, 0, {255, 255, 255, 255}};
        }
        gx::batch(gx::keepSurface(surface(kFlat, pixels(Opaque, NoDepth))), &k->pose,
                  gx::Primitive::Quads, v, 4);
    };
    host::draw([&] { scene(-40, -40); }); // Interpolation needs a camera in the step before.
    const auto sides = sidesOfAStep([&] { scene(-40, 40); });
    // The focal length 1.5 gives 1.8 pixels per unit at distance 100.
    CHECK(sides[0].left == 200 - 18 && sides[0].right == 200 + 18);
    CHECK(sides[1].left == 200 + 72 - 18 && sides[1].right == 200 + 72 + 18);
    return true;
}

bool intermediateViewsKeepTheirScale() {
    for (const float scale : {2.f, 1.f, 0.5f}) {
        const auto scene = [&](float move) {
            static constexpr float projection[4][4]{
                {2 / 400.f, 0, 0, -1}, {0, -2 / 240.f, 0, 1}, {0, 0, 0.01f, 0}, {0, 0, 0, 1}};
            whole();
            gx::camera(gx::Slot::Scene, {{{scale, 0, 0, move}, {0, scale, 0, 0}, {0, 0, scale, -10}}},
                       projection);
            const auto& from = gx::origin();
            auto* v = gx::quads<gx::PlainVertex>(
                gx::keepSurface(surface(kFlat, pixels(Opaque, NoDepth))), gx::world());
            for (unsigned i = 0; v && i < 4; ++i) {
                v[i] = {(i == 1 || i == 2 ? 140 : 40) - from[0],
                        (i < 2 ? 30 : 90) - from[1],
                        -from[2],
                        {255, 255, 255, 255}};
            }
        };
        host::draw([&] { scene(0); });
        const auto sides = sidesOfAStep([&] { scene(4); });
        CHECK(sides[0].left == std::lround(40 * scale) + 2 &&
              sides[0].right == std::lround(140 * scale) + 2);
        CHECK(sides[1].left == std::lround(40 * scale) + 4 &&
              sides[1].right == std::lround(140 * scale) + 4);
    }
    return true;
}

constexpr native::Image copyOf(gx::Copy which) {
    native::Image t{};
    t.widthLog2 = 8, t.heightLog2 = 9, t.width = 256, t.height = 512;
    t.flags = native::ImageFrame, t.picture = std::uint8_t(which);
    t.data = 128;
    return t;
}

bool copiesHoldTheSceneBeforeTheDraw() {
    const gx::Surface solid = surface(kFlat, pixels(Opaque, NoDepth));
    static constexpr auto material = look({{keep(Image0), keep(Image0)}});
    static constexpr native::Image sharp = copyOf(gx::Copy::Sharp);
    const auto p = host::draw([&] {
        pixelView();
        rectangle(solid, 0, 0, 200, 240, 0.5f, {200, 40, 40, 255});
        rectangle(solid, 200, 0, 200, 240, 0.5f, {40, 40, 200, 255});
        gx::copyPicture(gx::Copy::Sharp, 0, 0, 400, 240);
        rectangle(solid, 0, 0, 400, 240, 0.5f, {0, 0, 0, 255});
        gx::Surface s = surface(material, pixels(Opaque, NoDepth));
        s.image[0] = &sharp;
        rectangle(s, 0, 0, 200, 120, 0.5f, {});
    });
    CHECK(p && at(p, 50, 60) == (Rgba{200, 40, 40, 255}) && at(p, 150, 60) == (Rgba{40, 40, 200, 255}));
    CHECK(at(p, 300, 60) == (Rgba{0, 0, 0, 255}));
    return true;
}

// The bytes of a target as the GPU wrote them. Row 0 is the first row in memory.
std::uint32_t word(const gx::device::Target& t, unsigned x, unsigned row, bool depth = false) {
    const unsigned n = (row / 8 * (t.width / 8u) + x / 8) * 64 + pica::mortonIndex(x % 8, row % 8);
    std::uint32_t v = 0;
    host::memory()->load(0, (depth ? t.depth : t.color) + n * 4, &v, 4);
    return v;
}

bool copiesHoldTheSameBytes() {
    const auto stripes = [] {
        pixelView();
        gx::clearColor(0x204060FF);
        for (unsigned i = 0; i < 100; ++i) {
            const gx::Surface s = surface(kFlat, pixels(Opaque, Opaque, DepthWritten));
            rectangle(s, float(i * 53 % 380), float(i * 31 % 220), 37, 29, 0.1f + 0.008f * float(i),
                      {std::uint8_t(i * 67), std::uint8_t(i * 29), std::uint8_t(i * 151),
                       std::uint8_t(i * 97)});
        }
        for (const auto which : {gx::Copy::Soft, gx::Copy::Sharp, gx::Copy::Depth}) {
            gx::copyPicture(which, 0, 0, 400, 240, true);
        }
    };
    CHECK(host::draw(stripes));
    namespace device = gx::device;
    const auto &from = device::screen(), &soft = device::copyTarget(0), &sharp = device::copyTarget(1),
               &depth = device::copyTarget(2);
    for (unsigned row = 0; row < 400; ++row) {
        for (unsigned x = 0; x < 240; ++x) {
            CHECK(word(sharp, x, row) == word(from, x, row));
            CHECK(word(depth, x, row) == word(from, x, row, true));
        }
        // The rim repeats the last column.
        CHECK(word(sharp, 240, row) == word(from, 239, row) &&
              word(sharp, 247, row) == word(from, 239, row));
        CHECK(word(depth, 240, row) == word(from, 239, row, true));
    }
    for (unsigned x = 0; x < 240; ++x) { // The rim repeats the last row.
        CHECK(word(sharp, x, 400) == word(from, x, 399) && word(sharp, x, 407) == word(from, x, 399));
    }
    for (unsigned row = 0; row < 200; ++row) {
        for (unsigned x = 0; x < 120; ++x) {
            const std::uint32_t c = word(soft, x, row);
            CHECK((c & 255) == 255);
            for (unsigned shift : {8u, 16u, 24u}) {
                unsigned sum = 0;
                for (unsigned k = 0; k < 4; ++k) {
                    sum += word(from, 2 * x + (k & 1), 2 * row + (k >> 1)) >> shift & 255;
                }
                CHECK(std::abs(int((c >> shift & 255) * 4) - int(sum)) <= 8);
            }
        }
    }
    return true;
}

// The next step must not keep a pixel, a depth or a mark, also outside the last scissor.
bool clearCoversTheWholeTarget() {
    CHECK(host::draw([] {
        pixelView();
        const gx::Surface s =
            marked(surface(kFlat, pixels(Opaque, Opaque, DepthWritten)), gx::Marks::Number, 5);
        rectangle(s, 0, 0, 400, 240, 0.7f, {10, 20, 30, 40});
        gx::scissor(16, 16, 32, 32);
        rectangle(s, 0, 0, 400, 240, 0.8f, {50, 60, 70, 80});
    }));
    CHECK(host::draw([] { gx::clearColor(0x336699CC); }));
    const auto& t = gx::device::screen();
    for (unsigned row = 0; row < t.height; ++row) {
        for (unsigned x = 0; x < t.width; ++x) {
            CHECK(word(t, x, row) == 0x336699CC && word(t, x, row, true) == 0);
        }
    }
    return true;
}

bool emptyPictureRemovesDepthAndMarks() {
    const gx::Surface s = surface(kFlat, pixels(Opaque, DepthWritten));
    const auto p = host::draw([&] {
        pixelView();
        rectangle(marked(s, gx::Marks::Number, 7), 0, 0, 400, 240, 0.9f, {200, 0, 0, 255});
        gx::scissor(16, 16, 32, 32);
        gx::emptyPicture({10, 20, 30, 40});
        pixelView();
        rectangle(s, 0, 0, 100, 240, 0.1f, {0, 200, 0, 255}); // Behind the first rectangle.
        rectangle(marked(s, gx::Marks::Where), 100, 0, 100, 240, 0.5f, {0, 0, 200, 255});
    });
    CHECK(p && at(p, 50, 200) == (Rgba{0, 200, 0, 255}));
    CHECK(at(p, 150, 200) == (Rgba{10, 20, 30, 255}) && at(p, 399, 239) == (Rgba{10, 20, 30, 255}));
    return true;
}

bool silhouettesKeepTheAlphaOfAnOpaqueDraw() {
    static constexpr auto shade = look({{keep(Fixed), keep(Image0)}});
    const gx::Surface solid = surface(kFlat, pixels(Opaque, NoDepth));
    const auto p = host::draw([&] {
        gx::silhouette(0);
        rectangle(solid, -0.5f, -0.5f, 1, 1, -0.5f, {0, 0, 0, 255}); // A cell goes from -1 to 1.
        gx::picture();
        pixelView();
        rectangle(solid, 0, 0, 400, 240, 0.5f, {200, 200, 200, 255});
        gx::Surface s = surface(shade, pixels(Over, NoDepth));
        s.image[0] = gx::silhouettes();
        const auto from = gx::inSilhouette(0, 0, 0), to = gx::inSilhouette(0, 1, 1);
        rectangle(s, 100, 50, 128, 128, 0.5f, {}, from.s, from.t, to.s, to.t);
    });
    CHECK(p && at(p, 164, 114)[0] == 0 && at(p, 110, 60)[0] == 200);
    return true;
}

bool newObjectsHaveTheirDefaultValues() {
    constexpr std::size_t kBytes = 4096;
    for (unsigned i = 0; i < 3; ++i) { // A new object uses the memory of an older step.
        host::draw([] {
            if (void* bytes = gx::keepBytes(kBytes)) {
                std::memset(bytes, 6, kBytes);
            }
        });
    }
    bool clean = false;
    host::draw([&] {
        const auto* s = gx::keep<gx::Surface>(4);
        const auto* p = gx::keep<gx::Pose>(4);
        clean = s && p;
        for (unsigned i = 0; clean && i < 4; ++i) {
            clean = !s[i].look && !s[i].image[2] && !s[i].light[1] && s[i].marks == gx::Marks::None &&
                    !p[i].before && !p[i].count && !p[i].stamp && !p[i].made;
        }
    });
    CHECK(clean);
    return true;
}

// ---- Bloom and corner shade ----

constexpr Rgba kWall{120, 120, 120, 0}, kFloor{140, 140, 140, 0}, kSide{160, 160, 160, 0};

// A floor 100 units below the eye, a wall at distance 400 and a wall 100 units to the right.
void room() {
    eyeView();
    const gx::Surface s = surface(kFlat, pixels(Opaque, DepthWritten));
    face(s, {-900, -100, -400}, {900, -100, -400}, {900, 900, -400}, {-900, 900, -400}, kWall);
    face(s, {-900, -100, -10}, {900, -100, -10}, {900, -100, -400}, {-900, -100, -400}, kFloor);
    face(s, {100, -100, -400}, {100, -100, -10}, {100, 900, -10}, {100, 900, -400}, kSide);
}
// The planes meet 1.5 * 120 * 100 / 400 pixels below the middle and to the right of it.
constexpr unsigned kEdge = 120 + 45, kRight = 200 + 45;

// main() runs this test after a start without the memory for effects.
bool lightNeedsNoPostMemory() {
    CHECK(!gx::postReady());
    const auto scene = [](bool post) {
        pixelView();
        const gx::Surface s = surface(kFlat, pixels(Opaque, Opaque, NoDepth));
        rectangle(s, 0, 0, 400, 240, 0.5f, {100, 60, 20, 0});
        rectangle(s, 0, 0, 200, 240, 0.5f, {100, 60, 20, 255});
        if (post) {
            gx::post({.light = true});
        }
    };
    const auto p = host::draw([&] { scene(true); });
    CHECK(p && at(p, 100, 100) == (Rgba{200, 120, 40, 255}) &&
          at(p, 300, 100) == (Rgba{100, 60, 20, 255}));
    CHECK(at(screen(), 100, 100)[3] == 0);
    return true;
}

bool postKeepsTheWindow() {
    const auto p = host::draw([] {
        pixelView();
        const gx::Surface s = surface(kFlat, pixels(Opaque, NoDepth));
        rectangle(s, 0, 0, 400, 240, 0.5f, {50, 50, 50, 0});
        gx::viewport(100, 40, 200, 120);
        gx::scissor(100, 40, 200, 60);
        gx::post({.glow = 1, .corners = 1});
        rectangle(s, 0, 0, 100, 240, 0.5f, {200, 100, 0, 0}); // The left quarter of the viewport.
    });
    constexpr Rgba in{200, 100, 0, 255}, out{50, 50, 50, 255};
    CHECK(p && at(p, 100, 40) == in && at(p, 149, 99) == in);
    CHECK(at(p, 99, 60) == out && at(p, 150, 60) == out);   // The viewport.
    CHECK(at(p, 120, 39) == out && at(p, 120, 100) == out); // The scissor.
    return true;
}

bool bloomSpreadsOnlyBrightPixels() {
    const gx::Surface s = surface(kFlat, pixels(Opaque, NoDepth));
    const auto scene = [&](std::uint8_t light, bool post) {
        pixelView();
        rectangle(s, 0, 0, 400, 240, 0.5f, {40, 40, 40, 0});
        rectangle(s, 180, 100, 40, 40, 0.5f, {light, light, light, 0});
        if (post) {
            gx::post({.glow = 1, .threshold = 0.6f});
        }
    };
    const auto plain = host::draw([&] { scene(255, false); });
    const auto bright = host::draw([&] { scene(255, true); });
    const auto dim = host::draw([&] { scene(140, true); });
    const auto dimPlain = host::draw([&] { scene(140, false); });
    CHECK(plain && host::compare(dim, dimPlain).most == 0);
    // The light falls with the distance on all sides and does not reach the corners.
    const int near = at(bright, 230, 120)[0], middle = at(bright, 245, 120)[0],
              far = at(bright, 270, 120)[0];
    CHECK(near > middle && middle > far && near >= 60 && far >= 40);
    CHECK(at(bright, 5, 5) == at(plain, 5, 5));
    CHECK(std::abs(int(at(bright, 169, 120)[0]) - near) <= 4);
    CHECK(std::abs(int(at(bright, 200, 89)[0]) - int(at(bright, 200, 150)[0])) <= 4);
    return true;
}

bool bloomUsesItsTint() {
    const auto p = host::draw([] {
        pixelView();
        const gx::Surface s = surface(kFlat, pixels(Opaque, NoDepth));
        rectangle(s, 0, 0, 400, 240, 0.5f, {40, 40, 40, 0});
        rectangle(s, 180, 100, 40, 40, 0.5f, {255, 255, 255, 0});
        gx::post({.glow = 1, .threshold = 0.6f, .tint = {1, 0.5f, 0}});
    });
    const Rgba near = at(p, 230, 120);
    const int red = near[0] - 40, green = near[1] - 40;
    CHECK(p && red >= 20 && std::abs(red - 2 * green) <= 3 && near[2] == 40);
    return true;
}

bool shadeAppearsOnlyInCorners() {
    const auto plain = host::draw(room);
    const auto shaded = host::draw([] {
        room();
        gx::post({.corners = 1});
    });
    CHECK(plain && shaded);
    CHECK(at(plain, 200, kEdge - 4)[0] == kWall[0] && at(plain, 200, kEdge + 4)[0] == kFloor[0]);
    // Both sides of the corner get darker. The flat parts keep their color.
    CHECK(at(shaded, 200, kEdge - 2)[0] < kWall[0] - 6 &&
          at(shaded, 200, kEdge + 2)[0] < kFloor[0] - 6);
    CHECK(at(plain, kRight - 4, 60)[0] == kWall[0] && at(plain, kRight + 4, 60)[0] == kSide[0]);
    CHECK(at(shaded, kRight - 2, 60)[0] < kWall[0] - 6 && at(shaded, kRight + 2, 60)[0] < kSide[0] - 6);
    for (unsigned y = 2; y < 238; ++y) {
        if (y + 16 < kEdge || y > kEdge + 16) {
            const int change = int(at(plain, 200, y)[0]) - int(at(shaded, 200, y)[0]);
            CHECK(change >= 0 && change <= 1);
        }
    }
    // A smaller strength gives less shade.
    const auto weak = host::draw([] {
        room();
        gx::post({.corners = 0.5f});
    });
    const int part = at(weak, 200, kEdge + 2)[0];
    CHECK(part < kFloor[0] - 5 && part > at(shaded, 200, kEdge + 2)[0] + 5);
    return true;
}

bool shadeReadsNoOldMemory() {
    // The memory of the host starts with noise. It must not reach the pixels at the edges of the screen.
    const auto p = host::draw([] {
        eyeView();
        const gx::Surface s = surface(kFlat, pixels(Opaque, DepthWritten));
        face(s, {-900, -900, -400}, {900, -900, -400}, {900, 900, -400}, {-900, 900, -400}, kWall);
        gx::post({.corners = 1});
    });
    CHECK(p && kWall[0] - at(p, 200, 120)[0] <= 1);
    for (unsigned i = 0; i < 400 * 240; ++i) {
        CHECK(at(p, i % 400, i / 400) == at(p, 200, 120));
    }
    return true;
}

bool shadeLeavesALongFloorClean() {
    // The eye is only 40 units above the floor, so the depth changes much from row to row.
    const auto scene = [](bool post) {
        eyeView();
        const gx::Surface s = surface(kFlat, pixels(Opaque, DepthWritten));
        face(s, {-9000, -40, -10}, {9000, -40, -10}, {9000, -40, -4000}, {-9000, -40, -4000}, kFloor);
        if (post) {
            gx::post({.corners = 1});
        }
    };
    const auto plain = host::draw([&] { scene(false); });
    const auto shaded = host::draw([&] { scene(true); });
    CHECK(plain && shaded && at(plain, 200, 130)[0] == kFloor[0]);
    for (unsigned y = 130; y < 240; ++y) {
        CHECK(int(at(plain, 200, y)[0]) - int(at(shaded, 200, y)[0]) <= 1);
    }
    return true;
}

bool shadeIgnoresOtherObjects() {
    // A post at distance 200 stands in front of the wall at distance 400.
    const auto scene = [](bool post) {
        eyeView();
        const gx::Surface s = surface(kFlat, pixels(Opaque, DepthWritten));
        face(s, {-900, -900, -400}, {900, -900, -400}, {900, 900, -400}, {-900, 900, -400}, kWall);
        face(s, {-20, -900, -200}, {20, -900, -200}, {20, 900, -200}, {-20, 900, -200}, kFloor);
        if (post) {
            gx::post({.corners = 1});
        }
    };
    const auto plain = host::draw([&] { scene(false); });
    const auto shaded = host::draw([&] { scene(true); });
    CHECK(plain && host::compare(plain, shaded).most <= 2);
    return true;
}

} // namespace

int main() {
    unsigned failures = 0;
    const auto start = [](bool post) {
        const bool ready = gx::start([](const char* line) { std::fputs(line, stderr); }, post);
        if (!ready) {
            std::fputs("The engine did not start.\n", stderr);
        }
        return ready;
    };
#define RUN(test)                                                                                      \
    do {                                                                                               \
        const bool passed = test();                                                                    \
        std::printf("%s %s\n", passed ? "PASS" : "FAIL", #test);                                       \
        failures += !passed;                                                                           \
    } while (false)
    if (!start(false)) {
        return 1;
    }
    RUN(lightNeedsNoPostMemory);
    gx::stop();
    if (!start(true)) {
        return 1;
    }
    RUN(combinerRoundsEachProductToNearest);
    RUN(combinerClampsAfterEachStage);
    RUN(stagesGiveOtherOperations);
    RUN(combinerReadsTwoOutsideOperands);
    RUN(firstStageReadsItsThirdOperand);
    RUN(filterUsesSixBitWeights);
    RUN(texelCounterStopsAtItsEnd);
    RUN(cornersLoseTheirFraction);
    RUN(levelComesFromTheLargestChange);
    RUN(levelMixLosesLight);
    RUN(levelBiasHasALimit);
    RUN(everyTextureFormatDecodes);
    RUN(nearSurfacesHideFarSurfaces);
    RUN(blendsReadTheScreen);
    RUN(marksLimitLaterDraws);
    RUN(scissorAndClipKeepTheEdges);
    RUN(fogFollowsTheDistance);
    RUN(intermediatePicturesUseTheMiddlePose);
    RUN(intermediateViewsKeepTheirScale);
    RUN(copiesHoldTheSceneBeforeTheDraw);
    RUN(copiesHoldTheSameBytes);
    RUN(clearCoversTheWholeTarget);
    RUN(emptyPictureRemovesDepthAndMarks);
    RUN(silhouettesKeepTheAlphaOfAnOpaqueDraw);
    RUN(newObjectsHaveTheirDefaultValues);
    RUN(postKeepsTheWindow);
    RUN(bloomSpreadsOnlyBrightPixels);
    RUN(bloomUsesItsTint);
    RUN(shadeAppearsOnlyInCorners);
    RUN(shadeReadsNoOldMemory);
    RUN(shadeLeavesALongFloorClean);
    RUN(shadeIgnoresOtherObjects);
    for (const auto& what : host::gpu()->missing()) {
        std::fprintf(stderr, "The software PICA200 has no %s.\n", what.c_str());
        ++failures;
    }
    for (const auto& rule : host::gpu()->broken()) {
        std::fprintf(stderr, "%s\n", rule.c_str());
        ++failures;
    }
    gx::stop();
    return failures ? 1 : 0;
}
