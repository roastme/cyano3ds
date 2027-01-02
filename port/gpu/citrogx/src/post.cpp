// Bloom and corner shade for the finished scene. See citrogx/post.hpp.
#include "painter_parts.hpp"
#include "matrix.hpp"
#include "citrogx/hand.hpp"

#include <algorithm>

namespace citrogx {
namespace hand {
namespace {

constexpr Constant kHalf = all(native::P_Eighth + 4);

// Copy the scene. C0 alpha is 1 if the scene alpha holds light, or 0 to ignore it.
constexpr native::Look kSmall = look({{keep(Image0), times(Image0, Fixed), C0}});

// Keep the light above the threshold. The light of a pixel is RGB * (1 + A), at most 2.
// Half of it fits in a stage. C0 holds half of the threshold.
constexpr native::Look kBright = look({
    {keep(Image0), timesAdd(Image0, Fixed, Fixed), kHalf},             // A = (1 + A) / 2
    {times(Before, alphaOf(Before)), keep(Before)},                    // RGB = light / 2
    {keep(Before), mix(redOf(Before), greenOf(Before), Fixed), kHalf}, // A = (R + G) / 2
    {keep(Before), fourfold(subtract(Before, Fixed)), C0},             // A = 4 * (A - C0)
    {doubled(times(Before, alphaOf(Before))), keep(Fixed), Full},      // RGB = light * A
});

// Add three samples of one image. K0 weights the center and K1 the two sides.
constexpr native::Look kBlur = look({
    {times(Image0, Fixed), keep(Fixed), K0},
    {timesAdd(Image1, Fixed, Before), keep(Fixed), K1},
    {timesAdd(Image2, Fixed, Before), keep(Fixed), K1},
});

constexpr native::Look kTinted = look({{times(Image0, Fixed), keep(Fixed), C0}});

// Expand two ranges of the depth buffer to eight bits each. Green holds the top depth byte and
// blue the next one. RGB = 256 * depth. A = 256 * depth - 1. Both stop at 0 and 1. C0 = 1 / 255.
constexpr native::Look kRanges = look({
    {fourfold(keep(greenOf(Image0))), fourfold(subtract(greenOf(Image0), Fixed)), C0},
    {fourfold(keep(Before)), fourfold(keep(Before))},
    {fourfold(keep(Before)), fourfold(keep(Before))},
    {fourfold(keep(Before)), fourfold(keep(Before))}, // RGB = top > 0. A = top > 1.
    {add(Before, blueOf(Image0)), timesAdd(redOf(Before), blueOf(Image0), alphaOf(Before))},
});

// Put the two ranges in green and blue, 5 % farther than they are. Red stays free for the shade.
// C0 = (1, 1, 18 / 255). C1 = (0, 243 / 255, 0).
constexpr native::Look kBothRanges = look({
    {subtract(alphaOf(Image0), Fixed), keep(Fixed), C0},
    {timesAdd(Image0, Fixed, Before), keep(Fixed), C1},
});

// Compare a depth with the mean of two opposite neighbors. Depth is linear across a flat surface
// on the screen, so the difference is zero there. In a corner the mean is nearer than the middle.
// Stages 1 and 2 add the differences of both ranges with their signs. There, 1/2 stands for zero.
//   rise  = 4 * (difference - one step)       Stage 3 RGB. C0 = 127 / 255.
//   limit = 4 * 5 % * depth of the middle     Stage 3 alpha. C0 alpha = 48 / 255.
//   shade = 4 * (strength * rise - 4 * (rise - limit))
// A mean more than 5 % nearer belongs to another object. The last term takes its shade away.
constexpr native::Look kHollow = look({
    {mix(Image0, Image1, Fixed), mix(Image0, Image1, Fixed), kHalf},
    {addSigned(Before, inverse(Image2)), addSigned(Before, inverse(Image2))},
    {addSigned(Before, alphaOf(Before)), times(blueOf(Image2), Fixed), C0},
    {fourfold(subtract(Before, Fixed)), timesAdd(Image2, Fixed, Before), C0},
    {times(Before, Fixed), fourfold(subtract(redOf(Before), Before)), C1}, // C1 = strength in red.
    {fourfold(subtract(Before, alphaOf(Before))), keep(Fixed), Full},
});

// Image 0 holds the blurred shade and depth, image 1 the depth of the pixel, image 2 the scene.
// The blur carries shade across outlines. Remove it where the blurred depth is still nearer.
// Remove it also where the scene alpha holds light. C0 alpha is 1 to read this alpha.
constexpr native::Look kShade = look({
    {fourfold(subtract(greenOf(Image0), Image1)), fourfold(subtract(blueOf(Image0), Image1))},
    {add(Before, alphaOf(Before)), fourfold(times(Image2, Fixed)), C0},
    {subtract(redOf(Image0), Before), keep(Before)},
    {times(Before, inverse(alphaOf(Before))), keep(Before)},
    {keep(inverse(Before)), keep(Fixed), Full},
});
constexpr native::Look kNoShade = look({{keep(Fixed), keep(Fixed), Full}});

// Write color and alpha as they are.
constexpr native::PixelState kReplace = pixels(Opaque, Opaque, NoDepth);

} // namespace
} // namespace hand

namespace {

using native::Factor;

// The buffers fill 240 of 256 columns and 400 of 512 rows of a texture. The rows end at t = 1.
constexpr Matrix kTexelCenters{{{239.f / 256, 0, 0, 0.5f / 256}, {0, 399.f / 512, 0, 112.5f / 512}}};
constexpr Matrix kSamePixel{{{240.f / 256, 0, 0, 0}, {0, 400.f / 512, 0, 112.f / 512}}};

// The corner passes use one texel for 2 x 2 pixels. With an uneven step, a long floor gets false shade.
// The screen covers 120 x 200 texels. The blur of its last pixels reads 3 more columns and 6 more rows.
// The shade of these texels reads 3 more. All passes write this area, so that no old memory shows.
constexpr unsigned kPartWidth = 126, kPartHeight = 210;
constexpr Matrix kEvenPixels{{{252.f / 256, 0, 0, -0.5f / 256}, {0, 420.f / 512, 0, 111.5f / 512}}};
constexpr Matrix kPart{{{kPartWidth / 128.f, 0, 0, 0}, {0, kPartHeight / 256.f, 0, 0}}};
constexpr Matrix kScreenPart{{{120.f / 128, 0, 0, 0}, {0, 200.f / 256, 0, 0}}};

void fillRegister(std::int16_t (&color)[4], float value) {
    std::fill_n(color, 4, std::int16_t(value));
}

// Blur one direction. Set the distance of the side samples in texels.
struct Blur {
    Matrix side[2];
    Surface surface = hand::surface(hand::kBlur, hand::kReplace);

    Blur(const native::Image* image, const Matrix& part, bool vertical, float texels, unsigned center,
         unsigned sides)
        : side{part, part} {
        const float step = texels / float(vertical ? image->height : image->width);
        side[0].m[vertical][3] = -step, side[1].m[vertical][3] = step;
        surface.image[0] = surface.image[1] = surface.image[2] = image;
        surface.texture[0] = &part, surface.texture[1] = &side[0], surface.texture[2] = &side[1];
        std::fill_n(surface.colors.konst[0], 4, u8(center));
        std::fill_n(surface.colors.konst[1], 4, u8(sides));
    }
    Blur(const Blur&) = delete;
    Blur& operator=(const Blur&) = delete;
};

} // namespace

// Leave the spread light in glow target 1.
void Painter::spread(const Post& p) {
    Surface small = hand::surface(hand::kSmall, hand::kReplace);
    small.image[0] = fixed_.color;
    small.texture[0] = &kTexelCenters;
    small.colors.color[0][3] = p.light ? 255 : 0;
    into(device::glow(0));
    fill(small);

    // Each pixel of the target reads the mean of four texels.
    Surface bright = hand::surface(hand::kBright, hand::kReplace);
    bright.image[0] = fixed_.glow[0];
    fillRegister(bright.colors.color[0], p.threshold * 127.5f);
    into(device::glow(1));
    fill(bright);

    // Three rounds of two directions reach about 20 pixels of the screen.
    for (const float texels : {1.3333f, 3.2f, 6.5f}) {
        for (const bool vertical : {false, true}) {
            const Blur blur(fixed_.glow[1 + vertical], kUnit, vertical, texels, 76, 90);
            into(device::glow(2 - vertical));
            fill(blur.surface);
        }
    }
}

// Leave the shade in red of glow target 0 and the two depth ranges in green and blue.
// Glow target 3 keeps the depth ranges of each pixel.
void Painter::hollows(const Post& p) {
    const auto part = [this](unsigned n) {
        const device::Target& t = device::glow(n);
        into(t, t.width * kPartWidth / 128, t.height * kPartHeight / 256);
    };
    Surface ranges = hand::surface(hand::kRanges, hand::kReplace);
    ranges.image[0] = fixed_.depth;
    ranges.texture[0] = &kEvenPixels;
    fillRegister(ranges.colors.color[0], 1);
    part(3);
    fill(ranges);

    Surface both = hand::surface(hand::kBothRanges, hand::kReplace);
    both.image[0] = fixed_.glow[3];
    both.texture[0] = &kPart;
    both.colors.color[0][0] = both.colors.color[0][1] = 255, both.colors.color[0][2] = 18;
    both.colors.color[1][1] = 243;
    part(0);
    fill(both);

    // Add the shade of two directions. Whole texels never mix two depths.
    constexpr float kTexels = 3;
    for (const bool vertical : {false, true}) {
        Matrix side[2]{kPart, kPart};
        const float step = kTexels / float(vertical ? fixed_.glow[3]->height : fixed_.glow[3]->width);
        side[0].m[vertical][3] = -step, side[1].m[vertical][3] = step;
        Surface deep = hand::surface(hand::kHollow, hand::pixels(hand::Added, hand::NoDepth));
        deep.image[0] = deep.image[1] = deep.image[2] = fixed_.glow[3];
        deep.texture[0] = &side[0], deep.texture[1] = &side[1], deep.texture[2] = &kPart;
        fillRegister(deep.colors.color[0], 127);
        deep.colors.color[0][3] = 48;
        deep.colors.color[1][0] = std::int16_t(p.corners * 255);
        fill(deep);
    }

    for (const bool vertical : {false, true}) {
        const Blur blur(fixed_.glow[vertical ? 2 : 0], kPart, vertical, 1.4f, 95, 80);
        part(vertical ? 0 : 2);
        fill(blur.surface);
    }
}

void Painter::post(const Post& p) {
    constexpr unsigned kPasses = 16;
    const bool glow = p.glow > 0, corners = p.corners > 0;
    if (cellX_ >= 0) { // Silhouette cells have no scene.
        return;
    }
    if (!w_->room(kPasses * kFillRoom)) {
        count_.overflow = true;
        return;
    }
    float kept[4];
    std::copy(window_, window_ + 4, kept);
    if (glow) {
        spread(p);
    }
    if (corners) {
        hollows(p);
    }

    drawTo(device::screen());
    window(0, 0, device::kScreenWidth, device::kScreenHeight);
    w_->one(reg::ScissorMode, 0);
    if (corners || p.light) {
        // Multiply the screen by the shade, or by the shade plus its alpha. Then set alpha to zero.
        const Factor own = p.light ? Factor::DestinationAlpha : Factor::Zero;
        Surface light = hand::surface(
            corners ? hand::kShade : hand::kNoShade,
            hand::pixels({Factor::Destination, own}, {Factor::Zero, Factor::Zero}, hand::NoDepth));
        if (corners) {
            // The GPU reads the texel of a pixel before it writes the pixel.
            light.image[0] = fixed_.glow[0], light.image[1] = fixed_.glow[3];
            light.texture[0] = light.texture[1] = &kScreenPart;
            light.image[2] = fixed_.texels, light.texture[2] = &kSamePixel;
            light.colors.color[0][3] = p.light ? 255 : 0;
        }
        fill(light);
    }
    if (glow) {
        // Add less where the screen is bright already.
        Surface over = hand::surface(
            hand::kTinted, hand::pixels({Factor::OneMinusDestination, Factor::One}, hand::NoDepth));
        over.image[0] = fixed_.glow[1];
        for (unsigned c = 0; c < 3; ++c) {
            over.colors.color[0][c] = std::int16_t(p.glow * p.tint[c] * 255);
        }
        fill(over);
    }
    window(kept[0], kept[1], kept[2], kept[3]);
    clip(scissor_);
}

} // namespace citrogx
