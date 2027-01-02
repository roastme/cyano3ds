// Violet Cay: toon light, a sea of moving lines, stencil shadows and surf. One unit is one meter.
#include "scenes.hpp"

#include <array>

namespace scenes {
namespace {

const V3 kSun = normal({-0.62f, 0.66f, 0.42f}); // From the scene to the sun by day.
constexpr std::uint32_t kShadow = 0x8A80C8;     // A shadow multiplies the picture by this color.
const V3 kLowSun = normal({-0.90f, 0.16f, 0.30f});
constexpr V3 kTower{-3.6f, 2.75f, -3.4f}, kHouse{3.9f, 2.6f, -1.6f};
constexpr V3 kKeeper{0.9f, 0, 3.2f}, kRobot{2.5f, 0, 3.75f};
constexpr float kRadius = 13;

// Colors of each time: shade, light, fog, clouds, near sea, deep sea, sea lines.
struct Palette {
    std::uint32_t shade, light, fog, clouds, near_, deep, lines;
};
constexpr Palette kPalettes[]{{0x7E74C2, 0xFFF6EA, 0xF7DCD8, 0xFFFFFF, 0x49B4C4, 0x3B6CC6, 0xE9FBFF},
                              {0x4C4596, 0xE79AA0, 0xE88A7C, 0xC98BB4, 0x3D5FA6, 0x33327F, 0xF3A7A8},
                              {0x33317A, 0x7C86DA, 0x4A4399, 0x4A4590, 0x2A3F85, 0x1F2060, 0x8E9AEE}};

// ---- Land ----

// The coast bends in and out. Each ring of the island uses its own part of the noise.
float bend(float angle, float size, int seed) {
    const float u = angle / kTurn + 1;
    return 1 + size * (noise(u * 5, 0.5f, 5, seed) - 0.5f) +
           size * 0.5f * (noise(u * 11, 0.5f, 11, seed + 1) - 0.5f);
}
// One at the path from the beach to the meadow, zero at the cliffs.
float path(float angle) {
    float d = std::fabs(angle - 0.62f);
    d = std::min(d, kTurn - d);
    return 1 - step(0.16f, 0.42f, d);
}
struct Coast {
    float radius, height;
};
Coast shore(float angle, float v) { // From the sea floor to the foot of the cliff.
    const float outside = 1.10f * bend(angle, 0.16f, 3), inside = 0.80f * bend(angle, 0.10f, 9);
    return {kRadius * blend(outside, inside, v), blend(-0.95f, 0.62f, std::pow(v, 1.15f))};
}
Coast rim(float angle) { // The edge of the meadow.
    return {kRadius * blend(0.70f, 0.58f, path(angle)) * bend(angle, 0.12f, 9), 2.32f};
}
float ridge(float angle) { // Half columns of stone, 0 to 0.55 m thick.
    const float u = angle / kTurn;
    return 0.55f * (1 - path(angle)) *
           std::pow(std::fabs(std::sin(angle * 20 + 3 * noise(u * 9, 0, 9, 2))), 0.6f);
}
float meadowHeight(float x, float z) {
    return 2.32f + 0.42f * (1 - std::min(1.f, (x * x + z * z) / 70)) +
           0.22f * (noise(x * 0.32f + 40, z * 0.32f + 40, 100, 5) - 0.5f);
}
V3 around(float angle, Coast c) {
    return {c.radius * std::sin(angle), c.height, c.radius * std::cos(angle)};
}

void makeLand(Island& s) {
    s.beach.across = 22, s.beach.up = 3;
    s.beach.sheet(80, 6, [](float u, float v) { return around(u * kTurn, shore(u * kTurn, v)); });

    // Columns of rock with a gap at the path.
    s.cliff.across = 26, s.cliff.up = 1;
    s.cliff.sheet(176, 4, [](float u, float v) {
        const float a = u * kTurn, open = path(a);
        Coast foot = shore(a, 1), top = rim(a);
        foot.height -= 0.15f;
        const float part = std::clamp(v, 0.f, 1.f), out = ridge(a) * blend(1.15f, 1, part);
        const float lift = blend(std::pow(part, 0.55f), part, open);
        return around(
            a, {blend(foot.radius, top.radius, part) + out, blend(foot.height, top.height, lift)});
    });

    s.meadow.across = 14, s.meadow.up = 6;
    s.meadow.sheet(64, 14, [](float u, float v) {
        const float a = u * kTurn, part = 1 - std::pow(std::clamp(v, 0.f, 1.f), 1.6f);
        const float radius = (rim(a).radius + 0.62f - 0.45f * path(a)) * part;
        const V3 p{radius * std::sin(a), 0, radius * std::cos(a)};
        const float lip = 0.20f * step(0.93f, 1, part); // The grass bends over the edge.
        return V3{p.x, meadowHeight(p.x, p.z) - lip, p.z};
    });

    s.surfBand.across = 16, s.surfBand.up = 1;
    s.surfBand.sheet(96, 2, [](float u, float v) {
        const float a = u * kTurn;
        const Coast c = shore(a, 0.515f);
        return around(a, {c.radius + blend(1.5f, -0.55f, v), 0.05f});
    });
}

// ---- Buildings ----

void makeBuildings(Island& s) {
    // The spiral needs its own texture. The rest of the tower uses the paint box.
    s.towerBody.place = moved(kTower);
    s.towerBody.sheet(32, 14, [](float u, float v) {
        const float a = u * kTurn, radius = blend(1.45f, 0.92f, std::pow(std::max(v, 0.f), 0.7f));
        return V3{radius * std::sin(a), v * 6.4f, radius * std::cos(a)};
    });

    Mesh& m = s.things;
    m.place = moved(kTower);
    m.swatch(Slate);
    m.lathe({{1.75f, -0.4f}, {1.68f, 0.32f}, {1.46f, 0.36f}}, 32);
    m.swatch(Ink);
    m.lathe({{0.94f, 6.38f}, {1.36f, 6.62f}, {1.40f, 6.78f}, {0.72f, 6.80f}}, 32);
    for (unsigned n = 0; n < 12; ++n) { // The rail of the gallery.
        const float a = kTurn * float(n) / 12;
        m.place = moved(kTower + V3{1.30f * std::sin(a), 6.78f, 1.30f * std::cos(a)});
        m.lathe({{0.028f, 0}, {0.028f, 0.46f}}, 6);
    }
    m.place = moved(kTower + V3{0, 7.24f, 0});
    m.tube([](float v) { return V3{1.30f * std::sin(v * kTurn), 0, 1.30f * std::cos(v * kTurn)}; },
           [](float) { return 0.035f; }, 6, 32);
    m.place = moved(kTower);
    s.lights.place = moved(kTower);
    s.lights.swatch(Glass);
    s.lights.lathe({{0.64f, 6.80f}, {0.64f, 7.72f}}, 16);
    m.swatch(Brass);
    m.lathe({{0.70f, 6.79f}, {0.70f, 6.90f}, {0.62f, 6.92f}}, 16);
    m.lathe({{0.30f, 8.62f}, {0.20f, 8.72f}, {0.10f, 8.92f}, {0.02f, 9.35f}}, 10);
    m.swatch(Violet);
    m.turnedCurve({{0.98f, 7.66f}, {0.86f, 7.86f}, {0.66f, 8.22f}, {0.32f, 8.56f}, {0.14f, 8.70f}}, 28,
                  10);
    m.swatch(DarkWood);
    m.place = moved(kTower) * turnedY(0.75f) * moved({0, 0.36f, 1.38f});
    m.box({-0.36f, 0, -0.1f}, {0.36f, 1.25f, 0.1f});
    m.swatch(Brass);
    m.ball({0.24f, 0.62f, 0.13f}, {0.05f, 0.05f, 0.05f}, 8, 6);
    for (const float height : {2.6f, 4.4f}) { // Round windows.
        m.place = moved(kTower) * turnedY(0.75f) *
                  moved({0, height, blend(1.45f, 0.92f, std::pow(height / 6.4f, 0.7f)) - 0.05f}) *
                  turnedX(kTurn / 4 - 0.08f);
        m.swatch(Ink);
        m.lathe({{0.30f, -0.05f}, {0.30f, 0.10f}, {0.21f, 0.12f}}, 18);
        s.lights.place = m.place;
        s.lights.lathe({{0.22f, 0.07f}, {0.001f, 0.075f}}, 18);
    }

    // The house has a round roof, like a boat that lies on its back.
    const Matrix house = moved(kHouse) * turnedY(-0.42f);
    s.walls.place = house;
    s.walls.across = 2, s.walls.up = 1;
    s.walls.box({-1.65f, -0.5f, -1.15f}, {1.65f, 1.45f, 1.15f});
    const auto gable = [](float u, float v, float z) {
        const float a = (u - 0.5f) * kTurn / 2;
        return V3{1.65f * std::sin(a) * v, 1.45f + 1.02f * std::cos(a) * v, z};
    };
    // The gables face the long sides. Turn them to the front and the back.
    s.walls.sheet(16, 3, [&](float u, float v) { return gable(1 - u, v, 1.15f); });
    s.walls.sheet(16, 3, [&](float u, float v) { return gable(u, v, -1.15f); });
    m.place = house;
    m.swatch(Red);
    m.sheet(24, 2, [](float u, float v) { // The roof.
        const float a = (0.5f - u) * (kTurn / 2 + 0.36f);
        return V3{-1.86f * std::sin(a), 1.40f + 1.24f * std::cos(a), blend(1.52f, -1.52f, v)};
    });
    m.swatch(DarkWood);
    m.sheet(16, 1, [](float u, float v) { // Its lower side.
        const float a = (u - 0.5f) * (kTurn / 2 + 0.36f);
        return V3{-1.80f * std::sin(a), 1.40f + 1.18f * std::cos(a), blend(1.52f, -1.52f, v)};
    });
    for (const float z : {1.52f, -1.52f}) { // The edges of the roof.
        m.tube(
            [&](float v) {
                const float a = (v - 0.5f) * (kTurn / 2 + 0.36f);
                return V3{1.82f * std::sin(a), 1.40f + 1.20f * std::cos(a), z};
            },
            [](float) { return 0.075f; }, 8, 24);
    }
    m.box({0.42f, -0.1f, 1.08f}, {1.12f, 1.28f, 1.22f});
    m.swatch(Brass);
    m.ball({0.54f, 0.62f, 1.26f}, {0.05f, 0.05f, 0.05f}, 8, 6);
    m.place = house * moved({-0.62f, 0.92f, 1.13f}) * turnedX(kTurn / 4);
    m.swatch(DarkWood);
    m.lathe({{0.46f, -0.05f}, {0.46f, 0.12f}, {0.34f, 0.14f}}, 24);
    s.lights.place = m.place;
    s.lights.lathe({{0.35f, 0.07f}, {0.001f, 0.075f}}, 24);
    m.place = house * moved({-0.62f, 0.92f, 1.235f});
    m.swatch(DarkWood);
    m.box({-0.35f, -0.025f, -0.03f}, {0.35f, 0.025f, 0.03f});
    m.box({-0.025f, -0.35f, -0.03f}, {0.025f, 0.35f, 0.03f});
    m.place = house * moved({0.95f, 2.0f, -0.55f});
    m.swatch(Slate);
    m.lathe({{0.26f, 0}, {0.23f, 1.05f}, {0.31f, 1.08f}, {0.31f, 1.24f}, {0.17f, 1.25f}}, 12);

    // Flat stones from the pier to the door.
    m.swatch(Slate);
    for (unsigned n = 0; n < 9; ++n) {
        const float v = float(n) / 8, x = blend(5.0f, 3.6f, v) - 0.9f * std::sin(v * 3),
                    z = blend(7.6f, 0.35f, v);
        m.place = moved({x, meadowHeight(x, z) - 0.03f, z}) * turnedY(float(n) * 1.7f) *
                  sized({1.15f, 1, 0.85f});
        m.lathe({{0.34f, -0.1f}, {0.32f, 0.06f}, {0.001f, 0.07f}}, 9);
    }

    // The pier and its posts.
    const Matrix pier = turnedY(0.62f);
    for (unsigned n = 0; n < 15; ++n) {
        m.place = pier * moved({0.03f * float(int(n * 7 % 3) - 1), 0.52f, 10.4f + 0.46f * float(n)});
        m.swatch(n % 3 == 1 ? DarkWood : Wood);
        m.box({-0.75f, -0.05f, -0.20f}, {0.75f, 0.05f, 0.20f});
    }
    m.swatch(DarkWood);
    for (unsigned n = 0; n < 4; ++n) {
        for (const float side : {-0.72f, 0.72f}) {
            m.place = pier * moved({side, 0, 11.4f + 1.75f * float(n)});
            m.lathe({{0.10f, -1.4f}, {0.09f, 0.95f}, {0.001f, 0.97f}}, 10);
        }
    }

    // The boat: a round hull, a bench, a mast and a pennant.
    const Matrix boat =
        turnedY(0.62f) * moved({-2.55f, 0.02f, 15.6f}) * turnedY(1.15f) * turnedZ(0.05f);
    const auto hull = [](float u, float v, float size) {
        const float a = u * kTurn, b = v * kTurn / 4;
        const float keel = 1 + 0.16f * std::cos(a) * std::cos(a);
        return V3{0.72f * size * std::sin(b) * std::sin(a), 0.42f - 0.60f * size * std::cos(b),
                  1.38f * size * std::sin(b) * std::cos(a) * keel};
    };
    m.place = boat;
    m.swatch(Teal);
    m.sheet(24, 8, [&](float u, float v) { return hull(u, v, 1); });
    m.swatch(Wood);
    m.sheet(24, 8, [&](float u, float v) { return hull(1 - u, v, 0.93f); });
    m.swatch(Paper);
    m.tube([&](float v) { return hull(v, 1, 0.985f); }, [](float) { return 0.055f; }, 8, 32);
    m.swatch(DarkWood);
    m.box({-0.60f, 0.24f, -0.50f}, {0.60f, 0.30f, -0.18f});
    m.lathe({{0.045f, -0.1f}, {0.035f, 2.2f}, {0.001f, 2.22f}}, 8);
    m.swatch(Red);
    m.sheet(8, 2, [](float u, float v) {
        const float sway = 0.10f * std::sin(u * 5) * u;
        return V3{sway, 2.12f - 0.34f * (1 - v) * (1 - 0.55f * u) - 0.10f * u, -0.04f - 0.85f * u};
    });
    m.sheet(8, 2, [](float u, float v) {
        const float w = 1 - u, sway = 0.10f * std::sin(w * 5) * w;
        return V3{sway, 2.12f - 0.34f * (1 - v) * (1 - 0.55f * w) - 0.10f * w, -0.04f - 0.85f * w};
    });
}

// ---- Trees, stones and lamps ----

struct Plant {
    float x, z, size, lean;
};
constexpr Plant kPlants[]{{-0.6f, -5.6f, 1.25f, 0.5f},
                          {6.9f, -4.2f, 1.1f, -0.7f},
                          {-7.0f, 0.4f, 1.0f, 2.2f},
                          {-5.2f, 3.4f, 0.78f, 2.9f},
                          {1.6f, -7.0f, 0.9f, 1.2f}};

void makePlants(Island& s) {
    s.crowns.across = 5, s.crowns.up = 2;
    Mesh& m = s.things;
    for (const Plant& p : kPlants) {
        const Matrix place = moved({p.x, meadowHeight(p.x, p.z) - 0.1f, p.z}) * turnedY(p.lean) *
                             sized({p.size, p.size, p.size});
        m.place = s.crowns.place = place;
        m.swatch(Trunk);
        m.tube([](float v) { return V3{0.55f * v * v, 3.0f * v, 0.10f * std::sin(v * 4)}; },
               [](float v) { return blend(0.20f, 0.07f, v); }, 9, 8);
        const V3 at[]{
            {0.52f, 3.05f, 0}, {0.28f, 2.35f, 0.62f}, {0.72f, 2.05f, -0.60f}, {0.80f, 3.62f, 0.10f}};
        const float wide[]{1.35f, 0.85f, 0.78f, 0.72f};
        for (unsigned n = 0; n < 4; ++n) {
            // Flat disks of leaves with a hollow lower side.
            s.crowns.place = place * moved(at[n]) * turnedZ(-0.10f - 0.05f * float(n));
            const float r = wide[n];
            s.crowns.turnedCurve({{0.0f, 0.02f},
                                  {r * 0.55f, -0.04f},
                                  {r * 0.96f, -0.10f},
                                  {r, 0.04f},
                                  {r * 0.80f, 0.26f},
                                  {r * 0.42f, 0.42f},
                                  {0.0f, 0.46f}},
                                 16, 9);
        }
    }
    // Stones in the water and on the beach.
    constexpr struct {
        float angle, radius, size;
    } stones[]{{-0.55f, 14.2f, 1.1f}, {-0.70f, 15.4f, 0.7f}, {1.75f, 14.6f, 1.3f},
               {1.62f, 16.1f, 0.6f},  {-0.18f, 11.6f, 0.5f}, {2.4f, 14.0f, 0.9f},
               {-1.5f, 14.8f, 1.2f},  {1.05f, 11.3f, 0.42f}};
    m.swatch(Slate);
    int seed = 0;
    for (const auto& stone : stones) {
        ++seed;
        m.place = moved({stone.radius * std::sin(stone.angle), -0.12f,
                         stone.radius * std::cos(stone.angle)}) *
                  turnedY(float(seed)) * sized({stone.size, stone.size, stone.size});
        m.sheet(14, 9, [&](float u, float v) {
            const float a = u * kTurn, b = (v - 0.5f) * kTurn / 2;
            const float out = 0.72f + 0.42f * noise(u * 5 + 5, v * 3 + 5, 5, seed) * std::cos(b);
            return V3{out * std::cos(b) * std::sin(a), 0.85f * out * std::sin(b),
                      out * std::cos(b) * std::cos(a)};
        });
    }
}

// ---- Sky ----

struct Band {
    float height;
    std::uint32_t color;
};
constexpr Band kDaySky[]{{-0.20f, 0xFFE7CF}, {0.02f, 0xFFE3CC}, {0.10f, 0xF6CFDC},
                         {0.24f, 0xC9B6F2},  {0.50f, 0x8F86EA}, {1.0f, 0x5B52C4}};
constexpr Band kDuskSky[]{{-0.20f, 0xF08A6C}, {0.01f, 0xF59A74}, {0.07f, 0xD9698A},
                          {0.18f, 0x8447A6},  {0.42f, 0x3C2C82}, {1.0f, 0x1B1847}};
constexpr Band kNightSky[]{{-0.20f, 0x3E3A8C}, {0.01f, 0x4A4399}, {0.08f, 0x38307F},
                           {0.20f, 0x241F5E},  {0.45f, 0x161340}, {1.0f, 0x0C0A28}};

// Half a ball of colors around the eye.
template <std::size_t N> void makeDome(Mesh& m, const Band (&bands)[N]) {
    constexpr unsigned kSides = 24;
    for (const Band& band : bands) {
        m.tint = rgb(band.color);
        for (unsigned i = 0; i <= kSides; ++i) {
            const float a = kTurn * float(i) / kSides,
                        r = std::sqrt(1 - band.height * band.height * 0.98f);
            m.point(V3{r * std::sin(a), band.height, r * std::cos(a)} * 100, {0, 1, 0}, 0, 0);
        }
    }
    for (unsigned b = 0; b + 1 < N; ++b) {
        for (unsigned i = 0; i < kSides; ++i) { // Seen from the inside.
            const unsigned a = b * (kSides + 1) + i, c = a + kSides + 1;
            m.triangle(a, a + 1, c), m.triangle(a + 1, c + 1, c);
        }
    }
}

void makeSky(Island& s) {
    makeDome(s.sky[Island::Day], kDaySky), makeDome(s.sky[Island::Dusk], kDuskSky);
    makeDome(s.sky[Island::Night], kNightSky);
    // Stars and a moon. They face the eye.
    Mesh& night = s.sky[Island::Night];
    const auto disc = [&](float angle, float height, float size, unsigned sides, Color color) {
        const V3 out = normal({std::sin(angle), height, std::cos(angle)}),
                 side = normal(cross({0, 1, 0}, out)), up = cross(out, side);
        night.tint = color;
        const unsigned middle = night.point(out * 98, {0, 1, 0}, 0, 0);
        for (unsigned i = 0; i <= sides; ++i) {
            const float a = kTurn * float(i) / float(sides);
            night.point(out * 98 + (side * std::cos(a) + up * std::sin(a)) * size, {0, 1, 0}, 0, 0);
        }
        for (unsigned i = 0; i < sides; ++i) {
            night.triangle(middle, middle + i + 1, middle + i + 2);
        }
    };
    for (int n = 0; n < 110; ++n) {
        const float bright = 0.45f + 0.55f * random(n, 3, 400);
        disc(kTurn * random(n, 0, 400), 0.12f + 1.1f * random(n, 1, 400),
             0.16f + 0.16f * random(n, 2, 400), 4, blend(rgb(0x4A4399), rgb(0xF5F4FF), bright));
    }
    disc(3.62f, 0.44f, 5.2f, 28, rgb(0xFFF1D2));
    s.clouds.tint = {1, 1, 1};
    constexpr struct {
        float angle, height, width;
    } places[]{{3.86f, 0.090f, 0.40f}, {2.98f, 0.105f, 0.34f}, {3.42f, 0.205f, 0.20f},
               {2.62f, 0.215f, 0.22f}, {2.10f, 0.10f, 0.42f},  {4.5f, 0.12f, 0.40f},
               {5.4f, 0.11f, 0.45f},   {0.9f, 0.12f, 0.45f}};
    for (const auto& p : places) {
        const V3 out{std::sin(p.angle), 0, std::cos(p.angle)}, side{-out.z, 0, out.x};
        const V3 middle = V3{out.x, p.height, out.z} * 90, across = side * (p.width * 45),
                 rise{0, p.width * 22.5f, 0};
        const unsigned a = s.clouds.point(middle - across - rise, {0, 1, 0}, 0, 0);
        s.clouds.point(middle + across - rise, {0, 1, 0}, 1, 0);
        s.clouds.point(middle + across + rise, {0, 1, 0}, 1, 1);
        s.clouds.point(middle - across + rise, {0, 1, 0}, 0, 1);
        s.clouds.triangle(a, a + 2, a + 1), s.clouds.triangle(a, a + 3, a + 2);
    }
}

// ---- Textures ----

// Thin arcs like fish scales with gaps. The lines of the water.
float arcs(float u, float v, int cells, float thick, int seed) {
    float best = 0;
    for (int half = 0; half < 2; ++half) {
        const float x = u * float(cells) + 0.5f * float(half),
                    y = v * float(cells) + 0.5f * float(half);
        const int i = int(std::floor(x)), j = int(std::floor(y));
        for (int b = -1; b <= 1; ++b) {
            for (int a = -1; a <= 1; ++a) {
                const int ci = i + a, cj = j + b;
                const auto wrap = [&](int n) { return ((n % cells) + cells) % cells; };
                const float r = 0.36f + 0.20f * random(wrap(ci), wrap(cj), seed + half);
                const float dx = x - float(ci) - 0.5f -
                                 0.35f * (random(wrap(ci), wrap(cj), seed + 5 + half) - 0.5f),
                            dy = (y - float(cj) - 0.5f) * 1.7f;
                const float d = std::sqrt(dx * dx + dy * dy), turn = dy / std::max(d, 0.001f);
                const float width =
                    thick * step(-0.05f, 0.85f, turn); // Thick in the middle, zero at the ends.
                if (width < 0.12f * thick) {
                    continue;
                }
                best = std::max(best, 1 - step(width * 0.55f, width + 0.004f, std::fabs(d - r)));
            }
        }
    }
    return best;
}

void makeTextures(Island& s) {
    s.ramp = rampTexture();
    s.grass = texture(6, 6, Repeated, [](float u, float v) {
        const float tone = cloudy(u, v, 4, 1), mark = strokes(u, v, 6, 9, 0.7f, 20);
        const Color base = blend(rgb(0x3FA27C), rgb(0x66C489), step(0.35f, 0.65f, tone));
        return Texel{blend(base, rgb(0x97DD93), 0.55f * mark)};
    });
    s.rock = texture(6, 6, Repeated, [](float u, float v) {
        const float tone = cloudy(u, v, 3, 30), mark = strokes(v, u, 4, 7, 0.8f, 40);
        const Color base = blend(rgb(0x8078B4), rgb(0xA79FD2), step(0.4f, 0.6f, tone));
        return Texel{blend(base, rgb(0x655D9C), 0.5f * mark)};
    });
    s.sand = texture(6, 6, Repeated, [](float u, float v) {
        const float tone = cloudy(u, v, 4, 50);
        const Color base = blend(rgb(0xF2CFA6), rgb(0xFFE6C2), step(0.35f, 0.65f, tone));
        return Texel{blend(base, rgb(0xE3B38C), 0.6f * strokes(u, v, 3, 8, 0.45f, 60))};
    });
    s.tower = texture(7, 8, Repeated, [](float u, float v) {
        const float place = u + 1.75f * v, part = place - std::floor(place);
        const float band = step(0, 0.012f, part) * (1 - step(0.46f, 0.472f, part));
        const float wear = cloudy(u, v, 5, 70);
        const Color white = blend(rgb(0xF3EFFB), rgb(0xE2DBF3), step(0.45f, 0.7f, wear));
        const Color violet = blend(rgb(0x5E4CC4), rgb(0x6F5CD6), step(0.45f, 0.7f, wear));
        return Texel{blend(white, violet, band)};
    });
    s.plaster = texture(6, 6, Repeated, [](float u, float v) {
        const float wear = cloudy(u, v, 4, 80);
        const float stone = strokes(u, v, 3, 6, 0.75f, 90);
        const Color base = blend(rgb(0xFBF3EA), rgb(0xEFE2DC), step(0.45f, 0.65f, wear));
        return Texel{blend(base, rgb(0xE2D0D4), 0.45f * stone)};
    });
    s.leaves = texture(6, 6, Repeated, [](float u, float v) {
        const float tone = cloudy(u, v, 5, 100), mark = strokes(u, v, 7, 6, 0.8f, 110);
        const Color base = blend(rgb(0x7B5FD0), rgb(0x9B7FEA), step(0.4f, 0.62f, tone));
        return Texel{blend(base, rgb(0xC2A8FF), 0.6f * mark)};
    });
    s.cloud = texture(7, 6, Clamped, [](float u, float v) {
        constexpr struct {
            float x, y, r;
        } puffs[]{{0.22f, 0.30f, 0.13f}, {0.38f, 0.44f, 0.20f}, {0.56f, 0.52f, 0.25f},
                  {0.74f, 0.38f, 0.17f}, {0.86f, 0.28f, 0.09f}, {0.5f, 0.26f, 0.16f},
                  {0.32f, 0.26f, 0.12f}, {0.68f, 0.26f, 0.13f}};
        float cover = 0, light = 0;
        for (const auto& p : puffs) {
            const float dx = (u - p.x) * 2, dy = v - p.y,
                        d = std::sqrt(dx * dx + dy * dy) / (p.r * 1.5f);
            cover = std::max(cover, 1 - d);
            light = std::max(light, d < 1 ? (dy - dx * 0.35f) / (p.r * 1.5f) + 0.35f * (1 - d) : -1.f);
        }
        const float floor_ = step(0.13f, 0.17f, v);
        const Color c = blend(blend(rgb(0xB9ACEB), rgb(0xE6DBFA), step(-0.18f, -0.12f, light)),
                              rgb(0xFFFDFB), step(0.16f, 0.22f, light));
        return Texel{c, step(0.0f, 0.10f, cover) * floor_};
    });
    s.firstLines = texture(7, 7, Repeated, [](float u, float v) {
        const float line = arcs(u, v, 5, 0.075f, 120);
        return Texel{{line, line, line}, line};
    });
    s.secondLines = texture(7, 7, Repeated, [](float u, float v) {
        const float line = arcs(u, v, 4, 0.16f, 140);
        return Texel{{line, line, line}, line};
    });
    s.surf = texture(7, 6, Repeated, [](float u, float v) {
        // Two waves of foam. Holes open toward the sea.
        const float wave =
            0.10f * (noise(u * 6, 1, 6, 160) - 0.5f) + 0.05f * (noise(u * 17, 1, 17, 161) - 0.5f);
        const float place = v + wave, holes = noise(u * 12, v * 6, 12, 162);
        const float front = step(0.44f, 0.47f, place) * (1 - step(0.80f, 0.84f, place)) *
                            step(0.30f, 0.38f, holes + place - 0.40f);
        const float back =
            step(0.20f, 0.225f, place) * (1 - step(0.27f, 0.295f, place)) * step(0.35f, 0.45f, holes);
        return Texel{{1, 1, 1}, std::max(front, 0.75f * back)};
    });
}

// ---- Shadows ----

// Make a closed block from the outline of a caster along the light, down into the ground.
// Only the part near the ground gets a block. The ramp already shades the caster itself.
void block(Island& s, const std::vector<V3>& outline, float top, float bottom) {
    Mesh m;
    const unsigned n = unsigned(outline.size());
    const auto at = [&](unsigned i, float height) {
        const V3 p = outline[i % n];
        return p - kSun * ((p.y - height) / kSun.y);
    };
    V3 high{}, deep{};
    for (unsigned i = 0; i < n; ++i) {
        high = high + at(i, top) * (1 / float(n)), deep = deep + at(i, bottom) * (1 / float(n));
    }
    for (unsigned i = 0; i < n; ++i) {
        const V3 a = at(i, top), b = at(i + 1, top), c = at(i + 1, bottom), d = at(i, bottom);
        const unsigned first = m.point(a, {0, 1, 0}, 0, 0);
        m.point(b, {0, 1, 0}, 0, 0), m.point(c, {0, 1, 0}, 0, 0), m.point(d, {0, 1, 0}, 0, 0);
        m.point(high, {0, 1, 0}, 0, 0), m.point(deep, {0, 1, 0}, 0, 0);
        m.triangle(first, first + 2, first + 1), m.triangle(first, first + 3, first + 2);
        m.triangle(first + 4, first, first + 1), m.triangle(first + 5, first + 2, first + 3);
    }
    if (m.finish()) {
        s.shadows.push_back(m);
    }
}
constexpr unsigned kBlocks = 4 + std::size(kPlants); // The tower, the house, the figures and the trees.
// The middle of the top of a block.
V3 topOf(const Mesh& block) {
    const Point& p = block.vertices[4];
    return {p.x, p.y, p.z};
}
// The outline of a set of points as the sun sees it: the convex hull across the light.
std::vector<V3> outline(const std::vector<V3>& points) {
    const V3 side = normal(cross({0, 1, 0}, kSun)), up = cross(kSun, side);
    std::vector<V3> p(points);
    const auto x = [&](V3 a) { return dot(a, side); };
    const auto y = [&](V3 a) { return dot(a, up); };
    std::sort(p.begin(), p.end(),
              [&](V3 a, V3 b) { return x(a) < x(b) || (x(a) == x(b) && y(a) < y(b)); });
    std::vector<V3> hull;
    for (int pass = 0; pass < 2; ++pass) {
        const std::size_t start = hull.size();
        for (const V3 q : p) {
            while (hull.size() >= start + 2) {
                const V3 a = hull[hull.size() - 2], b = hull.back();
                if ((x(b) - x(a)) * (y(q) - y(a)) - (y(b) - y(a)) * (x(q) - x(a)) < -1e-6f) {
                    break;
                }
                hull.pop_back();
            }
            hull.push_back(q);
        }
        hull.pop_back();
        std::reverse(p.begin(), p.end());
    }
    return hull;
}
V3 standing(V3 p) {
    return {p.x, meadowHeight(p.x, p.z), p.z};
}
void ring(std::vector<V3>& to, V3 center, float radius, unsigned sides = 16) {
    for (unsigned n = 0; n < sides; ++n) {
        const float a = kTurn * float(n) / float(sides);
        to.push_back(center + V3{radius * std::sin(a), 0, radius * std::cos(a)});
    }
}
void makeShadows(Island& s) {
    std::vector<V3> p;
    ring(p, kTower, 1.5f), ring(p, kTower + V3{0, 6.7f, 0}, 1.3f),
        ring(p, kTower + V3{0, 8.6f, 0}, 0.4f);
    block(s, outline(p), 2.95f, 1.6f);
    p.clear();
    const Matrix house = moved(kHouse) * turnedY(-0.42f);
    for (const float x : {-1.0f, -0.75f, -0.4f, 0.f, 0.4f, 0.75f, 1.0f}) {
        for (const float z : {-1.5f, 1.5f}) {
            p.push_back(apply(house, {1.85f * x, 1.40f + 1.24f * std::sqrt(1 - x * x), z}));
            p.push_back(apply(house, {1.65f * x, -0.2f, z * 0.8f}));
        }
    }
    block(s, outline(p), 2.80f, 1.6f);
    for (const Plant& t : kPlants) {
        p.clear();
        const Matrix place = moved({t.x, meadowHeight(t.x, t.z) - 0.1f, t.z}) * turnedY(t.lean) *
                             sized({t.size, t.size, t.size});
        ring(p, apply(place, {0.52f, 3.2f, 0}), 1.35f * t.size);
        ring(p, apply(place, {0.45f, 2.3f, 0}), 0.9f * t.size);
        block(s, outline(p), meadowHeight(t.x, t.z) + 0.5f, 0.6f);
    }
    const V3 keeper = standing(kKeeper), robot = standing(kRobot);
    p.clear();
    ring(p, keeper, 0.40f), ring(p, keeper + V3{0, 1.25f, 0}, 0.46f),
        ring(p, keeper + V3{0, 1.5f, 0}, 0.17f);
    block(s, outline(p), keeper.y + 0.4f, keeper.y - 0.5f);
    p.clear();
    ring(p, robot, 0.26f), ring(p, robot + V3{0, 0.55f, 0}, 0.37f),
        ring(p, robot + V3{0, 0.95f, 0}, 0.16f);
    block(s, outline(p), robot.y + 0.4f, robot.y - 0.5f);
}

// Draw a figure as the sun sees it into one cell of the silhouette atlas.
// The square of the cell has its center at the middle of the figure.
struct SunView {
    V3 center, right, up;
    float half;
};
SunView drawOutline(const Mesh& figure, const Matrix& place, float height, unsigned cell) {
    static constexpr native::Look white = look({{keep(Fixed), keep(Fixed), Full}});
    static constexpr gx::Surface solid = surface(white, pixels(Opaque, NoDepth));
    constexpr float range = 10; // Distance from the center to the near and to the far plane.
    const V3 right = normal(cross({0, 1, 0}, kSun));
    const SunView v{apply(place, {0, height / 2, 0}), right, cross(kSun, right), 0.62f * height};
    const Matrix view{{{v.right.x, v.right.y, v.right.z, -dot(v.right, v.center)},
                       {v.up.x, v.up.y, v.up.z, -dot(v.up, v.center)},
                       {kSun.x, kSun.y, kSun.z, -dot(kSun, v.center) - range}}};
    const float projection[4][4]{
        {1 / v.half, 0, 0, 0}, {0, 1 / v.half, 0, 0}, {0, 0, -0.5f / range, -1}, {0, 0, 0, 1}};
    gx::silhouette(cell);
    gx::camera(gx::Slot::Shadows, view, projection);
    figure.draw(&solid, poseOf(place));
    gx::picture();
    return v;
}
// Lay a cell on the meadow with a grid. Each corner is the point where a ray of the sun ends.
void layOutline(const SunView& sun, unsigned cell, V3 eye) {
    // The vertex color is white. It changes to the shade where the cell has a body.
    // There, the light above white goes away too.
    static constexpr native::Look shade =
        look({{mix(Raster, Fixed, alphaOf(Image0)), keep(inverse(Image0)), C0}});
    constexpr unsigned kCells = 12;
    constexpr float kEdge = 0.5f / gx::kSilhouetteSize; // The filter does not read the next cell.
    gx::Surface paint = surface(shade, pixels(Multiplied, Multiplied, DepthTested));
    paint.image[0] = gx::silhouettes();
    put(paint.colors.color[0], rgb(kShadow));
    const auto* material = gx::keepSurface(paint);
    auto* v = gx::vertices<gx::Vertex>((kCells + 1) * (kCells + 1));
    auto* corner = gx::vertices<std::uint16_t>(kCells * kCells * 6);
    if (!material || !v || !corner) {
        return;
    }
    for (unsigned j = 0; j <= kCells; ++j) {
        for (unsigned i = 0; i <= kCells; ++i) {
            const float s = blend(kEdge, 1 - kEdge, float(i) / kCells);
            const float t = blend(kEdge, 1 - kEdge, float(j) / kCells);
            V3 p =
                sun.center + sun.right * ((2 * s - 1) * sun.half) + sun.up * ((1 - 2 * t) * sun.half);
            for (unsigned n = 0; n < 4; ++n) { // The ground is almost flat. Four steps are enough.
                p = p - kSun * ((p.y - meadowHeight(p.x, p.z)) / kSun.y);
            }
            p = p + (eye - p) * 0.008f; // The point moves in depth, but not on the screen.
            const gx::Place at = gx::inSilhouette(cell, s, t);
            *v++ = {p.x - gx::origin()[0], p.y - gx::origin()[1], p.z - gx::origin()[2], at.s, at.t,
                    {255, 255, 255, 255}};
        }
    }
    v -= (kCells + 1) * (kCells + 1);
    unsigned count = 0;
    for (unsigned j = 0; j < kCells; ++j) {
        for (unsigned i = 0; i < kCells; ++i) {
            const unsigned a = j * (kCells + 1) + i, d = a + kCells + 1;
            for (const unsigned c : {a, a + 1, d, a + 1, d + 1, d}) {
                corner[count++] = std::uint16_t(c);
            }
        }
    }
    gx::batch(material, gx::world(), v, corner, count);
}

// Two beams of the lighthouse. The middle is bright, the edges add nothing.
void drawBeams(V3 eye, float angle) {
    static constexpr gx::Surface light = surface(kPlain, pixels(Added, DepthTested));
    const V3 from = kTower + V3{0, 7.25f, 0};
    auto* v = gx::quads<gx::PlainVertex>(&light, poseOf(kUnit), 8);
    if (!v) {
        return;
    }
    for (const float turn : {0.f, kTurn / 2}) {
        const V3 way{std::sin(angle + turn), -0.02f, std::cos(angle + turn)};
        const V3 side = normal(cross(way, eye - from));
        const auto corner = [&](float along, float across, float bright) {
            const V3 p = from + way * along + side * (across * (0.45f + 0.085f * along));
            *v++ = {p.x,
                    p.y,
                    p.z,
                    {byteOf(0.80f * bright), byteOf(0.62f * bright), byteOf(0.36f * bright), 255}};
        };
        constexpr float ends[]{0.5f, 9, 34}, light_[]{1, 0.42f, 0};
        for (unsigned n = 0; n < 2; ++n) {
            for (const float edge : {-1.f, 1.f}) {
                corner(ends[n], 0, light_[n]), corner(ends[n], edge, 0);
                corner(ends[n + 1], edge, 0), corner(ends[n + 1], 0, light_[n + 1]);
            }
        }
    }
}

// ---- Sea ----

// D is the color of the water, C0 the color of the lines. C0 alpha sets how much light the deep lines leave.
//   0: lines = mix(D, C0, first)     deep = mix(1, C0 alpha, second)
//   1: lines * first                 deep * (1 - first)
//   2: D * deep + lines
//   3: fog
constexpr native::Look kSea =
    fogged(from(look({
                    {mix(Raster, Fixed, redOf(Image0)), mix(Raster, Fixed, redOf(Image1)), C0},
                    {times(Before, redOf(Image0)), times(Before, inverse(redOf(Image0)))},
                    {timesAdd(Raster, alphaOf(Before), Before), keep(Raster)},
                }),
                1, native::Generator::Texture1));

// A light source. C0 alpha is the light above white for post().
constexpr native::Look kSource = fogged(look({{times(Image0, Fixed), keep(Fixed), C0}}));
constexpr native::Look kTinted = look({{times(Image0, Fixed), keep(Image0), C0}});

gx::Surface brighter(gx::Surface s, std::uint32_t color) {
    put(s.colors.color[0], rgb(color), 1);
    return s;
}

struct SeaPoint {
    static constexpr std::uint16_t kFlags = native::ShapeTexture0 | native::ShapeTexture0Float |
                                            native::ShapeTexture1 | native::ShapeTexture1Float |
                                            native::ShapeColor;
    float x, y, z, s, t, s1, t1;
    std::uint8_t color[4];
};

// The sine from a table. The sea reads it about 35,000 times in each step.
struct Sine {
    static constexpr int kSize = 512; // Values in one turn.
    float at[kSize + 1];

    Sine() {
        for (int n = 0; n <= kSize; ++n) {
            at[n] = std::sin(kTurn * float(n) / kSize);
        }
    }
    float operator()(float angle) const {
        const float place = angle * (kSize / kTurn);
        const int below = int(place) - (place < 0);
        const float* pair = at + (below & (kSize - 1));
        return blend(pair[0], pair[1], place - float(below));
    }
};
const Sine sine;

float swell(float x, float z, float time) {
    return 0.055f * sine(0.55f * x + 0.20f * z + 1.3f * time) +
           0.045f * sine(-0.28f * x + 0.62f * z + 1.0f * time) +
           0.030f * sine(0.95f * x - 0.75f * z + 1.9f * time) +
           0.050f * sine(0.16f * x + 0.21f * z - 0.7f * time);
}

// Five square rings of cells around the eye. Each ring doubles the size of its cells.
// An outer corner of a ring can lie in the middle of a larger edge of the next ring. It takes the
// height of that edge, or the sky shows through the gap.
void drawSea(const Island& s, V3 eye, float time) {
    constexpr int kRings = 5, kCells = 32;
    constexpr float kCell = 1.25f;
    auto* vertices = gx::vertices<SeaPoint>(kRings * (kCells + 1) * (kCells + 1));
    auto* indices = gx::vertices<std::uint16_t>(kRings * kCells * kCells * 6);
    auto* surface_ = gx::keep<gx::Surface>();
    if (!vertices || !indices || !surface_) {
        return;
    }
    const Palette& palette = kPalettes[s.time];
    const Color near_ = rgb(palette.near_), deep = rgb(palette.deep);
    unsigned count = 0, corners = 0;
    for (int ring_ = 0; ring_ < kRings; ++ring_) {
        // Start at an even cell. Then the corners keep their positions when the eye moves.
        const float size = kCell * float(1 << ring_);
        const int eyeX = int(std::floor(eye.x / size)), eyeZ = int(std::floor(eye.z / size));
        const float left = size * float((eyeX & ~1) - kCells / 2),
                    front = size * float((eyeZ & ~1) - kCells / 2);
        const unsigned first = count;
        for (int j = 0; j <= kCells; ++j) {
            for (int i = 0; i <= kCells; ++i) {
                const float x = left + size * float(i), z = front + size * float(j);
                const float sway =
                    0.030f * sine(0.6f * x + 0.9f * time) * sine(0.5f * z - 0.7f * time + kTurn / 4);
                // The color changes between 12.5 and 24 units from the middle of the island.
                float away = std::sqrt(x * x + z * z);
                if (away > 10.5f && away < 24) {
                    away += 2 * noise(x * 0.2f + 50, z * 0.2f + 50, 100, 8);
                }
                const Color water = blend(near_, deep, step(12.5f, 24, away));
                const bool edgeX = (i == 0 || i == kCells) && j % 2,
                           edgeZ = (j == 0 || j == kCells) && i % 2;
                float height = swell(x, z, time);
                if (s.joined && edgeX) {
                    height = (swell(x, z - size, time) + swell(x, z + size, time)) / 2;
                } else if (s.joined && edgeZ) {
                    height = (swell(x - size, z, time) + swell(x + size, z, time)) / 2;
                }
                vertices[count++] = {x,
                                     height,
                                     z,
                                     x * 0.115f + sway,
                                     z * 0.115f + sway,
                                     x * 0.075f + 0.2f - sway,
                                     z * 0.075f - 0.2f + sway,
                                     {byteOf(water.x), byteOf(water.y), byteOf(water.z), 255}};
            }
        }
        // The next smaller ring covers half of the cells on each axis.
        const auto covered = [](int cell, int eyeCell) {
            return unsigned(cell - kCells / 4 - (eyeCell & 1)) < unsigned(kCells / 2);
        };
        for (int j = 0; j < kCells; ++j) {
            for (int i = 0; i < kCells; ++i) {
                if (ring_ && covered(i, eyeX) && covered(j, eyeZ)) {
                    continue;
                }
                const auto a = std::uint16_t(first + unsigned(j * (kCells + 1) + i));
                const auto d = std::uint16_t(a + kCells + 1);
                for (const std::uint16_t c :
                     {a, std::uint16_t(a + 1), d, std::uint16_t(a + 1), std::uint16_t(d + 1), d}) {
                    indices[corners++] = c;
                }
            }
        }
    }
    *surface_ = surface(s.water ? *s.water : kSea, pixels(Opaque, DepthWritten, native::Cull::None));
    surface_->image[0] = s.firstLines, surface_->image[1] = s.secondLines;
    put(surface_->colors.color[0], rgb(palette.lines), 0.80f);
    put(surface_->colors.fog, s.air.fog);
    surface_->fogStart = s.air.fogStart, surface_->fogEnd = s.air.fogEnd;
    const gx::Pose* pose = poseOf(kUnit);
    if (pose) {
        gx::batch(surface_, pose, vertices, indices, corners);
    }
}

} // namespace

Matrix Island::keeperPlace() {
    return moved(standing(kKeeper)) * turnedY(0.55f);
}
Matrix Island::robotPlace() {
    return moved(standing(kRobot)) * turnedY(-0.75f);
}

Camera Island::wide() {
    return {{12.5f, 8.4f, 28}, {1.5f, 2.6f, 1}, 0.62f, 0.1f, 400};
}
Camera Island::close() {
    return {{2.4f, 3.95f, 8.6f}, {1.75f, 3.38f, 3.2f}, 0.52f, 0.03f, 400};
}
Camera Island::above() {
    return {{9.5f, 9.8f, 5.5f}, {5.4f, 2.7f, -2.6f}, 0.62f, 0.05f, 400};
}
Camera Island::shore() {
    return {{13.5f, 2.3f, 20.5f}, {1.5f, 1.5f, 3}, 0.62f, 0.05f, 400};
}
Camera Island::lamp() {
    return {{0.2f, 8.0f, 4.0f}, {-3.45f, 9.85f, -3.4f}, 0.50f, 0.03f, 400};
}

void Island::set(Time to) {
    time = to;
    const Palette& p = kPalettes[to];
    const V3 sun = (to == Dusk ? kLowSun : kSun) * 1000;
    air.sun.place[0] = sun.x, air.sun.place[1] = sun.y, air.sun.place[2] = sun.z;
    air.shade = rgb(p.shade), air.light = rgb(p.light), air.fog = rgb(p.fog);
    air.fogStart = 45, air.fogEnd = 330;
    air.lampOn = to != Day;
    air.lampColor = rgb(0x8A5A2E);
    const V3 lamp = apply(keeperPlace(), kLantern);
    air.lamp.place[0] = lamp.x, air.lamp.place[1] = lamp.y, air.lamp.place[2] = lamp.z;
    air.lamp.fall = 0.30f;
}

bool Island::make() {
    set(Day);
    makeTextures(*this);
    makeLand(*this);
    makeBuildings(*this);
    makePlants(*this);
    paint = figurePaint();
    makeKeeper(keeper, lantern);
    makeRobot(robot, pupil);
    makeSky(*this);
    makeShadows(*this);
    bool good = true;
    for (Mesh* m : {&meadow, &cliff, &beach, &towerBody, &walls, &crowns, &things, &lights, &keeper,
                    &robot, &surfBand, &sky[Day], &sky[Dusk], &sky[Night], &clouds, &lantern, &pupil}) {
        good &= m->finish();
    }
    return good && ramp && paint && surf;
}

void Island::draw(const Camera& camera, float seconds, unsigned layers) const {
    begin(camera, background);
    const gx::Pose* still = poseOf(kUnit);
    const auto lit = [&](const Mesh& m, const native::Image* image, const gx::Pose* pose,
                         native::Cull cull = native::Cull::Back) {
        if (const auto* s = gx::keepSurface(toon(air, ramp, image, cull))) {
            m.draw(s, pose);
        }
    };
    if (!still) {
        return;
    }
    if (layers & Sky) {
        static constexpr gx::Surface color = surface(kPlain, pixels(Opaque, NoDepth));
        sky[time].draw(&color, poseOf(moved(camera.eye)));
    }
    if (layers & Clouds) {
        gx::Surface s = surface(kTinted, pixels(Over, NoDepth));
        s.image[0] = cloud;
        put(s.colors.color[0], rgb(kPalettes[time].clouds));
        clouds.draw(gx::keepSurface(s), poseOf(moved(camera.eye) * turnedY(0.004f * seconds)));
    }
    if (layers & Land) {
        lit(beach, sand, still), lit(cliff, rock, still), lit(meadow, grass, still);
    }
    if (layers & Sea) {
        drawSea(*this, camera.eye, seconds);
    }
    if (layers & Foam) {
        gx::Surface s = surface(kTinted, pixels(Over, DepthTested));
        s.image[0] = surf;
        put(s.colors.color[0], blend(rgb(kPalettes[time].lines), {1, 1, 1}, time == Day ? 1.f : 0.25f));
        auto* way = gx::keep<Matrix>();
        if (way) {
            *way = moved({0.01f * std::sin(0.7f * seconds), 0.10f * std::sin(0.9f * seconds), 0});
            s.texture[0] = way;
            surfBand.draw(gx::keepSurface(s), still);
        }
    }

    if (layers & Shadows && time != Dusk) {
        // The front of a block sets a bit where the ground lies behind it. The back resets the bit
        // where the ground also lies behind the back. The bit stays where the ground is inside.
        static constexpr native::Look none = look({{keep(Fixed), keep(Fixed), Nothing}});
        static constexpr native::Look shade = look({{keep(Fixed), keep(Fixed), C0}});
        const auto part = [&](native::Cull cull, gx::Marks marks, unsigned bit) {
            return gx::keepSurface(marked(surface(none, unseen(DepthTested, cull)), marks, bit));
        };
        // A pixel has eight bits, so the first and the ninth block share one. Draw near blocks first:
        // the back of a near block resets the bit before a far block sets it.
        std::array<const Mesh*, kBlocks> order{};
        const unsigned blocks =
            unsigned(shadows.size()) - (outlines ? 2 : 0); // The last two are figures.
        for (unsigned n = 0; n < blocks; ++n) {
            order[n] = &shadows[n];
        }
        std::sort(order.begin(), order.begin() + blocks, [&](const Mesh* a, const Mesh* b) {
            const V3 one = topOf(*a) - camera.eye, two = topOf(*b) - camera.eye;
            return dot(one, one) < dot(two, two);
        });
        for (unsigned n = 0; n < blocks; ++n) {
            order[n]->draw(part(native::Cull::Back, gx::Marks::Set, n % 8), still);
            order[n]->draw(part(native::Cull::Front, gx::Marks::Unset, n % 8), still);
        }
        // Paint all blocks at once, so that two shadows never add up. Then clear the bits.
        auto* v = gx::vertices<gx::PlainVertex>(4);
        if (v) {
            constexpr float flat_[4][4]{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
            gx::flat(flat_);
            v[0] = {-1, -1, -0.5f, {}}, v[1] = {1, -1, -0.5f, {}}, v[2] = {1, 1, -0.5f, {}},
            v[3] = {-1, 1, -0.5f, {}};
            gx::Surface paint_ =
                marked(surface(shade, pixels(Multiplied, Multiplied, NoDepth)), gx::Marks::Where);
            put(paint_.colors.color[0], rgb(kShadow), 0); // No light above white in the shadow.
            gx::batch(gx::keepSurface(paint_), gx::eye(), gx::Primitive::Quads, v, 4);
            static constexpr gx::Surface clear =
                marked(surface(none, unseen(NoDepth)), gx::Marks::Number, 0);
            gx::batch(&clear, gx::eye(), gx::Primitive::Quads, v, 4);
            camera.use();
        }
        if (outlines) {
            const SunView one = drawOutline(keeper, keeperPlace(), 1.9f, 0);
            const SunView two = drawOutline(robot, robotPlace(), 1.1f, 1);
            camera.use();
            layOutline(one, 0, camera.eye), layOutline(two, 1, camera.eye);
        }
    }
    if (layers & Buildings) {
        lit(towerBody, tower, still), lit(walls, plaster, still), lit(things, paint, still);
    }
    if (layers & Trees) {
        lit(crowns, leaves, still);
    }
    if (layers & People) {
        lit(keeper, paint, poseOf(keeperPlace())), lit(robot, paint, poseOf(robotPlace()));
    }
    if (layers & Lights) {
        gx::Surface s = surface(kSource, pixels(Opaque, Opaque, DepthWritten, native::Cull::Back));
        s.image[0] = paint;
        put(s.colors.fog, air.fog);
        s.fogStart = air.fogStart, s.fogEnd = air.fogEnd;
        const bool on = time != Day;
        put(s.colors.color[0], on ? rgb(0xFFF1C4) : air.light, 0);
        const gx::Pose *atKeeper = poseOf(keeperPlace()), *atRobot = poseOf(robotPlace());
        lantern.draw(gx::keepSurface(on ? brighter(s, 0xFFE2A0) : s), atKeeper);
        pupil.draw(gx::keepSurface(s), atRobot);
        if (on) {
            s.image[0] = nullptr; // White glass.
        }
        lights.draw(gx::keepSurface(on ? brighter(s, 0xFFC46A) : s), still);
        if (on) {
            drawBeams(camera.eye, 0.35f * seconds + 0.75f);
        }
    }
}

} // namespace scenes
