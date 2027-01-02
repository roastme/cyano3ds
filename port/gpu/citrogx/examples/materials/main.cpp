// One model with six materials.
#include "../scenes/play.hpp"
#include "../scenes/scenes.hpp"

namespace {
using namespace scenes;

// ---- Looks ----

// The image without light.
constexpr native::Look kImage = look({{keep(Image0), keep(Fixed), Full}});
// The light of each vertex without an image.
constexpr native::Look kLight = look({{keep(Raster), keep(Fixed), Full}});
// The two together.
constexpr native::Look kSoft = look({{times(Image0, Raster), keep(Fixed), Full}});

// The light becomes a texture coordinate. Red of the ramp selects the shade C0 or the light K0.
constexpr native::Look kSteps = [] {
    native::Look l = look({
        {mix(Raster, Fixed, redOf(Image0)), keep(Fixed), K0},
        {times(Before, Image1), keep(Before)},
    });
    l = from(l, 0, native::Generator::Light);
    return raster(l, C0, C0); // Put the constant C0 in the vertex color.
}();

// The normal becomes a texture coordinate. The image shows the room around the metal.
constexpr native::Look kMetal = [] {
    const native::Look l = look({
        {keep(Image0), keep(Fixed), Full},
        {times(Before, Fixed), keep(Before), C0},
    });
    return from(l, 0, native::Generator::Normal);
}();

// The height in the world becomes a texture coordinate. The image holds one line.
constexpr native::Look kGhost = [] {
    const native::Look l = look({
        {times(Image0, Fixed), keep(Fixed), C0},
        {timesAdd(Before, Raster, Before), keep(Before)},
    });
    return from(l, 0, native::Generator::Position);
}();
constexpr native::Look kNothing = look({{keep(Fixed), keep(Fixed)}});

constexpr native::PixelState kSolid = pixels(Opaque, DepthWritten, native::Cull::Back);
constexpr native::PixelState kGlass = pixels(Added, DepthTested, native::Cull::Back);
constexpr native::PixelState kDepthOnly = unseen(DepthWritten, native::Cull::Back);

// ---- Surfaces ----

struct Shelf {
    Mesh robot, eye;
    const native::Image *paint{}, *ramp{}, *room{}, *line{};
    gx::Light sun{{-585, 623, 519}, {1, 1, 1, 1}, 0};

    bool make() {
        makeRobot(robot, eye);
        paint = figurePaint(), ramp = rampTexture(), room = roomTexture(), line = lineTexture();
        return robot.finish() && eye.finish() && paint && ramp && room && line;
    }

    // A bright sky, a dark floor and one lamp.
    static const native::Image* roomTexture() {
        return texture(7, 7, Clamped, [](float u, float v) {
            const float up = v + 0.06f * std::sin(u * 9);
            const Color sky = blend(rgb(0xF7F2FF), rgb(0x736BEB), step(0.52f, 1, up));
            const Color floor = blend(rgb(0x1F1747), rgb(0x8C5C6B), step(0, 0.5f, up));
            const float lamp = 1 - step(0.02f, 0.10f, std::hypot(u - 0.34f, v - 0.74f));
            return Texel{blend(blend(floor, sky, step(0.49f, 0.545f, up)), {1, 1, 1}, lamp)};
        });
    }
    static const native::Image* lineTexture() {
        return texture(3, 6, Repeated, [](float, float v) {
            const float c = 0.35f + 0.65f * step(0.30f, 0.45f, std::fabs(v - 0.5f) * 2);
            return Texel{{c, c, c}};
        });
    }

    void light(gx::Surface& s, Color shade) const {
        s.light[0] = &sun;
        s.channel[0] = native::ChannelLit | native::ChannelLight0;
        put(s.colors.material, {1, 1, 1});
        put(s.colors.ambient, shade);
    }

    enum Kind : unsigned { Image, Light, Soft, Steps, Metal, Ghost, Count };
    gx::Surface surfaceOf(Kind kind) const {
        constexpr Color shade{0.30f, 0.28f, 0.42f};
        switch (kind) {
        case Light: {
            gx::Surface s = surface(kLight, kSolid);
            light(s, shade);
            return s;
        }
        case Soft: {
            gx::Surface s = surface(kSoft, kSolid);
            light(s, shade);
            s.image[0] = paint;
            return s;
        }
        case Steps: {
            gx::Surface s = surface(kSteps, kSolid);
            light(s, {}); // The coordinate starts at zero.
            s.image[0] = ramp, s.image[1] = paint;
            put(s.colors.color[0], rgb(0x7E74C2)), put(s.colors.konst[0], rgb(0xFFF6EA));
            return s;
        }
        case Metal: {
            // Move the normal from -1 … 1 to 0.04 … 0.96 of the image.
            static constexpr Matrix toImage{{{0.46f, 0, 0, 0.5f}, {0, 0.46f, 0, 0.5f}, {0, 0, 1, 0}}};
            gx::Surface s = surface(kMetal, kSolid);
            s.image[0] = room, s.texture[0] = &toImage;
            put(s.colors.color[0], rgb(0xF4F0FF));
            return s;
        }
        case Ghost: {
            static constexpr Matrix toLines{{{0, 0, 0, 0.5f}, {0, 22, 0, 0}, {0, 0, 1, 0}}};
            gx::Surface s = surface(kGhost, kGlass);
            light(s, shade);
            s.image[0] = line, s.texture[0] = &toLines;
            s.worldTextures = 1; // Unit 0 uses the position in the world.
            put(s.colors.color[0], rgb(0x3C50C8));
            return s;
        }
        default: {
            gx::Surface s = surface(kImage, kSolid);
            s.image[0] = paint;
            return s;
        }
        }
    }

    void draw(Kind kind, const gx::Pose* pose) const {
        if (kind == Ghost) { // Only the nearest side adds light. Write its depth first.
            static constexpr gx::Surface depth = surface(kNothing, kDepthOnly);
            robot.draw(&depth, pose), eye.draw(&depth, pose);
        }
        const gx::Surface* s = gx::keepSurface(surfaceOf(kind));
        if (s && pose) {
            robot.draw(s, pose), eye.draw(s, pose);
        }
    }
};

Shelf gShelf;

void drawAll(float before, float now) {
    static constexpr Camera camera{{0, 0.62f, 12}, {0, 0.55f, 0}, 0.244f, 2, 40};
    begin(camera, 0x221D4EFF);
    for (unsigned n = 0; n < Shelf::Count; ++n) {
        const Matrix place = moved({(float(n % 3) - 1) * 1.5f, n < 3 ? 0.60f : -0.80f, 0});
        const Matrix from = place * turnedY(before), to = place * turnedY(now);
        gShelf.draw(Shelf::Kind(n), poseOf(to, &from));
    }
}
} // namespace

int main() {
    float angle = 0.35f;
    bool paused = false;
    return play(
        "\x1b[2;2HCitroGX Engine 1.0\x1b[4;2HOne model, six materials"
        "\x1b[7;2HImage     Light     Image x light"
        "\x1b[9;2HSteps     Metal     Ghost"
        "\x1b[12;2HA      Pause or resume\x1b[14;2HSTART  Exit",
        false, [] { return gShelf.make(); },
        [&](u32 keys) {
            paused ^= (keys & KEY_A) != 0;
            const float before = angle;
            angle = std::fmod(angle + (paused ? 0 : 0.03f), kTurn);
            drawAll(before, angle);
            return true;
        });
}
