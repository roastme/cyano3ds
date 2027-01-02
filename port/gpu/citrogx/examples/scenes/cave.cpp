// A cave by the sea. The mist draws in a small target, the hot air bends a copy of the picture.
#include "scenes.hpp"
#include <citrogx/mist.hpp>

namespace scenes {
namespace {

constexpr V3 kFire{0.15f, 0.05f, -0.55f};
constexpr float kMouthFrom = 2.55f, kMouthTo = 3.42f; // Angles of the opening.

float wall(float angle, float v) { // Radius of the cave at an angle and a height from 0 to 1.
    const float u = angle / kTurn + 1;
    const float rough = 0.95f * noise(u * 9, v * 3, 9, 300) + 0.45f * noise(u * 23, v * 7, 23, 301);
    const float slant = std::fabs(std::sin(angle * 7 + v * 2.2f)) * 0.30f; // Folds of stone.
    return (4.0f + rough + slant) * std::cos(std::clamp(v, 0.f, 1.f) * 1.45f * 0.92f) + 0.35f;
}
V3 inside(float angle, float v) {
    const float r = wall(angle, v);
    return {r * std::sin(angle), -0.2f + 3.6f * std::sin(v * 1.45f), r * std::cos(angle)};
}
float ground(float x, float z) {
    const float d = std::sqrt(x * x + z * z);
    return 0.16f * (noise(x * 0.9f + 30, z * 0.9f + 30, 100, 310) - 0.5f) +
           0.10f * step(2.6f, 4.4f, d) - 0.35f * step(3.6f, 9, -z);
}

void makeRock(Cave& s) {
    s.shell.across = 7, s.shell.up = 2.4f;
    const float around = kTurn - (kMouthTo - kMouthFrom);
    s.shell.sheet(72, 14, [&](float u, float v) { return inside(kMouthFrom - u * around, v); });
    s.shell.across = 1.4f, s.shell.up = 1.2f;
    s.shell.sheet(14, 8, [&](float u, float v) {                        // The rock above the opening.
        const float a = blend(kMouthTo + 0.05f, kMouthFrom - 0.05f, u); // Overlap the walls.
        return inside(a, blend(0.40f + 0.20f * std::sin(u * 3.14159f), 1, v));
    });
    s.shell.sheet(14, 4, [&](float u, float v) { // Its thickness.
        const float a = blend(kMouthTo, kMouthFrom, u), arch = 0.40f + 0.20f * std::sin(u * 3.14159f);
        return inside(a, arch) + V3{0, 0.10f * v, -1.3f * v};
    });
    s.ground.across = 5, s.ground.up = 6;
    s.ground.sheet(30, 34, [](float u, float v) {
        const float x = blend(-5.6f, 5.6f, u), z = blend(5, -8, v);
        return V3{x, ground(x, z), z};
    });

    // Stones that grow from the ground and from the roof.
    Mesh& m = s.shell;
    m.across = 1, m.up = 1.5f;
    constexpr struct {
        float x, z, size;
    } spikes[]{{-2.25f, -1.55f, 1.0f}, {-2.75f, -1.05f, 0.65f}, {-1.85f, -2.15f, 0.55f},
               {2.95f, -1.65f, 0.95f}, {2.35f, -2.35f, 0.6f},   {-3.0f, 0.5f, 0.8f}};
    int seed = 0;
    for (const auto& k : spikes) {
        ++seed;
        const auto cone = [&](float height, float wide) {
            return [=](float u, float v) {
                const float a = u * kTurn, part = std::clamp(v, 0.f, 1.f);
                const float r = wide * std::pow(1 - part, 1.25f) *
                                (0.82f + 0.36f * noise(u * 5 + 5, part * 4 + 5, 5, 320 + seed));
                return V3{r * std::sin(a), height * part, r * std::cos(a)};
            };
        };
        m.place = moved({k.x, ground(k.x, k.z) - 0.05f, k.z});
        m.sheet(11, 7, cone(1.35f * k.size, 0.38f * k.size));
        m.place = moved({k.x * 0.93f, 3.15f, k.z * 0.93f}) * sized({1, -1, 1});
        const auto up = cone(1.05f * k.size, 0.30f * k.size);
        m.sheet(11, 7, [&](float u, float v) { return up(1 - u, v); });
    }
    m.place = kUnit;
}

void makeThings(Cave& s) {
    Mesh& m = s.things;
    m.swatch(Slate);
    for (unsigned n = 0; n < 9; ++n) { // The ring of the fire.
        const float a = kTurn * float(n) / 9;
        m.place = moved(kFire + V3{0.46f * std::sin(a), 0.02f, 0.46f * std::cos(a)}) *
                  turnedY(float(n) * 1.3f) *
                  sized({0.17f, 0.13f + 0.03f * random(int(n), 0, 330), 0.13f});
        m.ball({}, {1, 1, 1}, 9, 6);
    }
    m.swatch(Trunk);
    for (unsigned n = 0; n < 4; ++n) {
        const float a = kTurn * float(n) / 4 + 0.4f;
        m.place = moved(kFire) * turnedY(a);
        m.tube([](float v) { return V3{0.05f, 0.05f + 0.26f * v, 0.34f - 0.36f * v}; },
               [](float) { return 0.045f; }, 8, 2);
    }
    s.coals.place = moved(kFire);
    s.coals.lathe({{0.33f, 0.015f}, {0.18f, 0.05f}, {0.001f, 0.075f}}, 14);

    // Flames: three drops of light, each one with a hot core.
    constexpr struct {
        float x, z, size;
    } drops[]{{0, 0, 1}, {-0.13f, 0.06f, 0.62f}, {0.13f, 0.05f, 0.70f}};
    for (const auto& d : drops) {
        s.flames.place = moved(kFire + V3{d.x, 0.06f, d.z}) * sized({d.size, d.size, d.size});
        s.flames.sheet(12, 9, [&](float u, float v) {
            const float a = u * kTurn, part = std::clamp(v, 0.f, 1.f);
            s.flames.tint = blend(blend(rgb(0xFFD873), rgb(0xFF9A35), step(0.05f, 0.45f, part)),
                                  rgb(0xE8442C), step(0.45f, 1, part));
            const float r = 0.185f * std::pow(std::sin(std::pow(part, 0.55f) * 3.14159f), 0.9f) *
                            (1 - 0.25f * part);
            return V3{r * std::sin(a) + 0.05f * std::sin(part * 5) * part, 0.72f * part,
                      r * std::cos(a)};
        });
    }

    // A kettle on three legs.
    m.swatch(DarkWood);
    for (unsigned n = 0; n < 3; ++n) {
        const float a = kTurn * float(n) / 3 + 0.3f;
        m.place = moved(kFire);
        m.tube(
            [&](float v) {
                return V3{0.62f * (1 - v) * std::sin(a), 1.62f * v, 0.62f * (1 - v) * std::cos(a)};
            },
            [](float) { return 0.026f; }, 7, 2);
    }
    m.swatch(Brass);
    m.place = moved(kFire + V3{0, 0.92f, 0});
    m.turnedCurve({{0.0f, 0.0f}, {0.15f, 0.02f}, {0.20f, 0.10f}, {0.17f, 0.20f}, {0.12f, 0.24f}}, 16,
                  10);
    m.swatch(Dark);
    m.lathe({{0.13f, 0.235f}, {0.12f, 0.255f}, {0.001f, 0.26f}}, 16);
    m.tube(
        [](float v) {
            return V3{0.17f * std::cos(v * 3.14159f), 0.22f + 0.20f * std::sin(v * 3.14159f), 0};
        },
        [](float) { return 0.012f; }, 6, 12);
    m.swatch(Trunk);
    m.tube([](float v) { return V3{0, 0.42f + 0.28f * v, 0}; }, [](float) { return 0.008f; }, 5, 1);

    // A boat that lies on its side, a crate and a coil of rope.
    const Matrix boat = moved({-1.55f, 0.30f, -3.35f}) * turnedY(1.1f) * turnedZ(0.50f);
    const auto hull = [](float u, float v, float size) {
        const float a = u * kTurn, b = v * kTurn / 4;
        return V3{0.62f * size * std::sin(b) * std::sin(a), 0.35f - 0.55f * size * std::cos(b),
                  1.25f * size * std::sin(b) * std::cos(a)};
    };
    m.place = boat;
    m.swatch(Red);
    m.sheet(20, 6, [&](float u, float v) { return hull(u, v, 1); });
    m.swatch(Wood);
    m.sheet(20, 6, [&](float u, float v) { return hull(1 - u, v, 0.93f); });
    m.swatch(Paper);
    m.tube([&](float v) { return hull(v, 1, 0.985f); }, [](float) { return 0.045f; }, 7, 26);
    m.place = moved({1.62f, ground(1.62f, 0.55f), 0.55f}) * turnedY(0.5f);
    for (unsigned n = 0; n < 4; ++n) {
        const float y = 0.02f + 0.11f * float(n);
        m.swatch(Wood);
        m.box({-0.24f, y, -0.24f}, {0.24f, y + 0.095f, 0.24f});
    }
    m.swatch(DarkWood);
    for (const float x : {-1.f, 1.f}) {
        for (const float z : {-1.f, 1.f}) {
            m.box({x * 0.24f - 0.028f, 0, z * 0.24f - 0.028f},
                  {x * 0.24f + 0.028f, 0.47f, z * 0.24f + 0.028f});
        }
    }

    // Crystals: six sides and a point.
    constexpr struct {
        float x, z, size, lean, turn;
    } gems[]{{2.55f, -0.55f, 0.95f, 0.10f, 0.4f},  {2.30f, -0.30f, 0.60f, 0.45f, 2.2f},
             {2.85f, -0.25f, 0.70f, -0.35f, 1.1f}, {2.62f, -0.95f, 0.55f, 0.5f, 4.0f},
             {-2.35f, 0.95f, 0.5f, 0.3f, 1.0f},    {-2.10f, 1.10f, 0.34f, -0.4f, 3.0f}};
    for (const auto& g : gems) {
        s.crystals.place = moved({g.x, ground(g.x, g.z) - 0.05f, g.z}) * turnedY(g.turn) *
                           turnedZ(g.lean) * sized({g.size, g.size, g.size});
        s.crystals.lathe({{0.13f, 0}, {0.17f, 0.75f}, {0.001f, 1.10f}}, 6);
    }

    // The day outside: sky and sea.
    const auto strip = [&](float low, float high, std::uint32_t from, std::uint32_t to) {
        const float w = 60, z = -45;
        s.outside.tint = rgb(from);
        const unsigned a = s.outside.point({-w, low, z}, {0, 0, 1}, 0, 0);
        s.outside.point({w, low, z}, {0, 0, 1}, 0, 0);
        s.outside.tint = rgb(to);
        s.outside.point({w, high, z}, {0, 0, 1}, 0, 0), s.outside.point({-w, high, z}, {0, 0, 1}, 0, 0);
        s.outside.triangle(a, a + 2, a + 1), s.outside.triangle(a, a + 3, a + 2);
    };
    strip(-8, 0.6f, 0x49B4C4, 0x3B6CC6), strip(0.6f, 5, 0xFFE3CC, 0xF6CFDC),
        strip(5, 14, 0xF6CFDC, 0xC9B6F2), strip(14, 40, 0xC9B6F2, 0x8F86EA);
}

void makeTextures(Cave& s) {
    s.ramp = rampTexture(0.12f, 0.03f);
    s.paint = figurePaint();
    s.rock = texture(6, 6, Repeated, [](float u, float v) {
        const float tone = cloudy(u, v, 3, 340);
        const Color base = blend(rgb(0x5E5796), rgb(0x7A72B4), step(0.38f, 0.62f, tone));
        return Texel{blend(base, rgb(0x4A4380), 0.35f * strokes(v, u, 2, 7, 0.7f, 341))};
    });
    s.sand = texture(6, 6, Repeated, [](float u, float v) {
        const float tone = cloudy(u, v, 4, 350);
        const Color base = blend(rgb(0x8F7CA6), rgb(0xA890B4), step(0.36f, 0.64f, tone));
        return Texel{blend(base, rgb(0x77658F), 0.5f * strokes(u, v, 3, 9, 0.5f, 351))};
    });
    s.puff = texture(6, 6, Clamped, [](float u, float v) {
        const float x = u * 2 - 1, y = v * 2 - 1, d = std::sqrt(x * x + y * y);
        const float soft = 1 - step(0.15f, 0.95f, d + 0.35f * (cloudy(u, v, 4, 360) - 0.5f));
        return Texel{{1, 1, 1}, soft};
    });
}

constexpr native::Look kSource = look({{keep(Fixed), keep(Fixed), C0}});
constexpr native::Look kFlame = look({{keep(Raster), keep(Fixed), C0}});
constexpr native::Look kMist = look({{keep(Raster), times(Image0, Raster)}});
// The picture behind the draw. The vertex coordinate moves the place of the sample.
constexpr native::Look kBehind =
    from(look({{keep(Image0), keep(Raster)}}), 0, native::Generator::Screen, true);

// Hot air. 8 x 8 cells bend the picture like the grid of the Wind Waker port.
void drawHaze(const Camera& camera, float seconds) {
    static constexpr native::Image picture = [] {
        native::Image i{};
        i.flags = native::ImageFrame, i.picture = std::uint8_t(gx::Copy::Soft);
        i.width = 400, i.height = 240, i.minFilter = i.magFilter = 1;
        return i;
    }();
    constexpr unsigned kCells = 8;
    auto* v = gx::vertices<gx::Vertex>((kCells + 1) * (kCells + 1));
    auto* corners = gx::vertices<std::uint16_t>(kCells * kCells * 6);
    if (!v || !corners) {
        return;
    }
    gx::copyPicture(gx::Copy::Soft, 0, 0, 400, 240);
    gx::Surface s = surface(kBehind, pixels(Over, DepthTested));
    s.image[0] = &picture;
    const V3 back = normal({camera.eye.x - kFire.x, 0, camera.eye.z - kFire.z}),
             side = cross({0, 1, 0}, back);
    unsigned n = 0, c = 0;
    for (unsigned j = 0; j <= kCells; ++j) {
        for (unsigned i = 0; i <= kCells; ++i) {
            const float x = float(i) / kCells * 2 - 1, y = float(j) / kCells;
            const V3 p = kFire + side * (x * 0.62f) + back * 0.30f + V3{0, 0.45f + 2.0f * y, 0};
            // Zero at the edges, so that the picture stays whole there.
            const float edge = (1 - x * x) * std::sin(y * 3.14159f);
            const float waveS = std::sin(9 * y - 6 * seconds + 2 * x),
                        waveT = std::sin(7 * y - 7 * seconds + 3 * x + 1);
            v[n++] = {p.x,
                      p.y,
                      p.z,
                      0.022f * edge * waveS,
                      0.016f * edge * waveT,
                      {255, 255, 255, byteOf(3 * edge)}};
        }
    }
    for (unsigned j = 0; j < kCells; ++j) {
        for (unsigned i = 0; i < kCells; ++i) {
            const auto a = std::uint16_t(j * (kCells + 1) + i), d = std::uint16_t(a + kCells + 1);
            for (const std::uint16_t k :
                 {a, std::uint16_t(d + 1), std::uint16_t(a + 1), a, d, std::uint16_t(d + 1)}) {
                corners[c++] = k;
            }
        }
    }
    gx::batch(gx::keepSurface(s), poseOf(kUnit), v, corners, c);
}

// Layers of mist from the back to the front. They drift and turn slowly.
void drawMist(const Cave& cave, const Camera& camera, float seconds) {
    if (!cave.mistLayers) {
        return;
    }
    // The small target has no depth buffer. A depth test would read tiles of the full screen.
    gx::Surface s = surface(kMist, pixels(Over, cave.mistTested ? DepthTested : NoDepth));
    s.image[0] = cave.puff;
    auto* v = gx::mistQuads(gx::keepSurface(s), cave.mistLayers);
    if (!v) {
        return;
    }
    const V3 back = normal(camera.eye - camera.at), right = normal(cross({0, 1, 0}, back)),
             up = cross(back, right);
    for (unsigned n = 0; n < cave.mistLayers; ++n) {
        const float part = (float(n) + 0.5f) / float(cave.mistLayers); // 0 at the back.
        const float drift = 0.10f * seconds * (0.5f + random(int(n), 1, 370));
        float across = random(int(n), 2, 370) + drift;
        across = (across - std::floor(across)) * 2 - 1;
        const V3 middle = V3{0, 0.10f + 0.65f * random(int(n), 3, 370), 0} +
                          right * (across * (5.2f - 3.2f * part)) +
                          V3{back.x, 0, back.z} * blend(-4.6f, 1.9f, part);
        const float size = 0.9f + 0.7f * random(int(n), 4, 370),
                    turn =
                        0.15f * seconds * (random(int(n), 5, 370) - 0.5f) + 6 * random(int(n), 6, 370);
        const float edge =
            std::min(1.f, 4 * std::min(across + 1, 1 - across)); // Fade where the drift starts again.
        const V3 a = right * std::cos(turn) + up * std::sin(turn),
                 b = up * std::cos(turn) - right * std::sin(turn);
        const Color color = blend(rgb(0x8A7ED2), rgb(0xCDBFF0), random(int(n), 7, 370));
        const auto& o = gx::origin();
        for (unsigned k = 0; k < 4; ++k) {
            const float x = k == 1 || k == 2 ? 1.f : -1.f, y = k >= 2 ? 1.f : -1.f;
            const V3 p = middle + a * (x * size * 1.25f) + b * (y * size * 0.80f);
            *v++ = {p.x - o[0],
                    p.y - o[1],
                    p.z - o[2],
                    {},
                    x * 0.5f + 0.5f,
                    y * 0.5f + 0.5f,
                    {byteOf(color.x), byteOf(color.y), byteOf(color.z), byteOf(0.115f * edge)}};
        }
    }
}

} // namespace

Camera Cave::view() {
    return {{0.75f, 1.45f, 3.55f}, {0.02f, 0.98f, -0.9f}, 0.80f, 0.012f, 120};
}

bool Cave::make() {
    air.sun.place[0] = kFire.x, air.sun.place[1] = kFire.y + 0.55f, air.sun.place[2] = kFire.z;
    air.sun.fall = 0.38f;
    air.shade = rgb(0x4E479A), air.light = rgb(0xFFC48A);
    air.lampOn = true; // The day outside lights the edges.
    air.lamp.place[0] = -0.4f, air.lamp.place[1] = 2.6f, air.lamp.place[2] = -7.5f;
    air.lamp.fall = 0.02f, air.lampColor = rgb(0x54456C);
    makeTextures(*this);
    makeRock(*this);
    makeThings(*this);
    makeRobot(robot, pupil);
    bool good = ramp && paint && rock && sand && puff;
    for (Mesh* m : {&shell, &ground, &things, &robot, &pupil, &coals, &flames, &crystals, &outside}) {
        good &= m->finish();
    }
    return good;
}

void Cave::draw(const Camera& camera, float seconds, unsigned layers) const {
    begin(camera, background);
    const gx::Pose *still = poseOf(kUnit),
                   *atRobot =
                       poseOf(moved({-1.02f, scenes::ground(-1.02f, -0.35f), -0.35f}) * turnedY(1.05f));
    if (!still || !atRobot) {
        return;
    }
    const auto lit = [&](const Mesh& m, const native::Image* image, const gx::Pose* pose) {
        m.draw(gx::keepSurface(toon(air, ramp, image)), pose);
    };
    const auto light = [&](const Mesh& m, std::uint32_t color, float beyond, const gx::Pose* pose) {
        gx::Surface s = surface(kSource, pixels(Opaque, Opaque, DepthWritten, native::Cull::Back));
        put(s.colors.color[0], rgb(color), beyond);
        m.draw(gx::keepSurface(s), pose);
    };
    if (layers & Rock) {
        static constexpr gx::Surface color = surface(kPlain, pixels(Opaque, DepthWritten));
        outside.draw(&color, still);
        lit(shell, rock, still), lit(ground, sand, still);
    }
    if (layers & Things) {
        lit(things, paint, still);
    }
    if (layers & People) {
        lit(robot, paint, atRobot);
    }
    if (layers & Lights) {
        const float beat = 0.05f * std::sin(9 * seconds) + 0.04f * std::sin(13 * seconds);
        light(coals, 0xFF5A22, 0.4f, still);
        const Matrix grown =
            moved(kFire) * sized({1 - beat, 1 + 2 * beat, 1 - beat}) * moved(kFire * -1);
        gx::Surface fire = surface(kFlame, pixels(Opaque, Opaque, DepthWritten, native::Cull::Back));
        put(fire.colors.color[0], {}, 0.45f);
        flames.draw(gx::keepSurface(fire), poseOf(grown));
        light(crystals, 0x7A62F0, 0.12f, still);
        light(pupil, 0xFFE9A8, 0.3f, atRobot);
    }
    if (layers & Mist) {
        drawMist(*this, camera, seconds);
    }
    if (layers & Haze) {
        drawHaze(camera, seconds);
    }
}

} // namespace scenes
