// The room of the keeper at night. The lamp drives the first ramp and the stove the second one.
#include "scenes.hpp"

namespace scenes {
namespace {

constexpr float kLeft = -2.7f, kRight = 2.7f, kBack = -2.3f, kFront = 4.2f, kHigh = 2.75f;
constexpr V3 kTable{-0.25f, 0, -0.45f}, kStove{1.95f, 0, -1.55f}, kLampPlace{-0.10f, 1.16f, -0.55f};

// A box with rounded color bands on all its sides: the paint box gives each side its gradient.
void plank(Mesh& m, unsigned color, V3 low, V3 high) {
    m.swatch(color);
    m.box(low, high);
}

void makeShell(Room& s) {
    s.floor.across = 3, s.floor.up = 3.6f;
    s.floor.sheet(18, 22, [](float u, float v) {
        return V3{blend(kLeft, kRight, u), 0, blend(kFront, kBack, v)};
    });
    // The light is computed at the corners of the cells. Small cells give round pools of light.
    s.walls.across = 3, s.walls.up = 1.5f;
    s.walls.sheet(18, 9,
                  [](float u, float v) { return V3{blend(kLeft, kRight, u), v * kHigh, kBack}; });
    s.walls.sheet(18, 9,
                  [](float u, float v) { return V3{kLeft, v * kHigh, blend(kFront, kBack, u)}; });
    s.walls.sheet(18, 9,
                  [](float u, float v) { return V3{kRight, v * kHigh, blend(kBack, kFront, u)}; });
    s.walls.sheet(12, 12, [](float u, float v) {
        return V3{blend(kLeft, kRight, u), kHigh, blend(kBack, kFront, v)};
    });

    Mesh& m = s.things;
    for (unsigned n = 0; n < 4; ++n) { // Beams below the ceiling.
        const float z = -1.75f + 1.5f * float(n);
        plank(m, DarkWood, {kLeft, kHigh - 0.24f, z - 0.11f}, {kRight, kHigh - 0.02f, z + 0.11f});
    }
    // Boards and a rail along the walls.
    for (unsigned n = 0; n < 18; ++n) {
        const float x = kLeft + 0.3f * float(n);
        plank(m, Wood, {x + 0.012f, 0.10f, kBack}, {x + 0.288f, 0.86f, kBack + 0.03f});
        const float z = kBack + 0.3f * float(n);
        plank(m, Wood, {kLeft, 0.10f, z + 0.012f}, {kLeft + 0.03f, 0.86f, z + 0.288f});
        plank(m, Wood, {kRight - 0.03f, 0.10f, z + 0.012f}, {kRight, 0.86f, z + 0.288f});
    }
    plank(m, DarkWood, {kLeft, 0.86f, kBack}, {kRight, 0.93f, kBack + 0.07f});
    plank(m, DarkWood, {kLeft, 0.86f, kBack}, {kLeft + 0.07f, 0.93f, kFront});
    plank(m, DarkWood, {kRight - 0.07f, 0.86f, kBack}, {kRight, 0.93f, kFront});
    plank(m, DarkWood, {kLeft, 0, kBack}, {kRight, 0.10f, kBack + 0.05f});
    plank(m, DarkWood, {kLeft, 0, kBack}, {kLeft + 0.05f, 0.10f, kFront});
    plank(m, DarkWood, {kRight - 0.05f, 0, kBack}, {kRight, 0.10f, kFront});

    // A round window in the back wall.
    m.place = moved({-1.35f, 1.72f, kBack}) * turnedX(kTurn / 4);
    m.swatch(Wood);
    m.lathe({{0.52f, 0}, {0.52f, 0.09f}, {0.40f, 0.11f}, {0.40f, 0.02f}}, 28);
    s.window.place = m.place;
    s.window.swatch(Slate);
    s.window.lathe({{0.41f, 0.015f}, {0.001f, 0.016f}}, 28);
    m.place = moved({-1.35f, 1.72f, kBack + 0.05f});
    plank(m, Wood, {-0.40f, -0.022f, -0.025f}, {0.40f, 0.022f, 0.025f});
    plank(m, Wood, {-0.022f, -0.40f, -0.025f}, {0.022f, 0.40f, 0.025f});
    m.place = kUnit;
}

void makeTable(Room& s) {
    Mesh& m = s.things;
    m.place = moved(kTable);
    m.swatch(Wood);
    m.lathe({{0.70f, 0.72f}, {0.74f, 0.75f}, {0.72f, 0.785f}, {0.001f, 0.79f}}, 32);
    m.swatch(DarkWood);
    m.turnedCurve({{0.10f, 0.08f}, {0.13f, 0.20f}, {0.07f, 0.34f}, {0.09f, 0.55f}, {0.20f, 0.72f}}, 14,
                  10);
    for (unsigned n = 0; n < 3; ++n) {
        m.place = moved(kTable) * turnedY(kTurn * float(n) / 3 + 0.5f);
        m.tube([](float v) { return V3{0, 0.20f - 0.17f * std::sin(v * 1.5f), 0.06f + 0.42f * v}; },
               [](float v) { return 0.055f - 0.015f * v; }, 8, 6);
    }
    // The lamp: a brass foot, a glass ball and a chimney.
    m.place = moved({kLampPlace.x, 0.79f, kLampPlace.z});
    m.swatch(Brass);
    m.turnedCurve({{0.13f, 0},
                   {0.12f, 0.03f},
                   {0.04f, 0.07f},
                   {0.035f, 0.12f},
                   {0.09f, 0.18f},
                   {0.095f, 0.23f},
                   {0.05f, 0.27f}},
                  18, 14);
    s.lamp.place = m.place;
    s.lamp.swatch(Glow);
    s.lamp.turnedCurve({{0.05f, 0.27f},
                        {0.115f, 0.33f},
                        {0.125f, 0.40f},
                        {0.07f, 0.49f},
                        {0.045f, 0.58f},
                        {0.048f, 0.64f}},
                       18, 14);
    // An open book.
    m.place = moved(kTable + V3{0.18f, 0.795f, 0.30f}) * turnedY(0.35f);
    plank(m, Red, {-0.27f, 0, -0.18f}, {0.27f, 0.012f, 0.18f});
    m.swatch(Paper);
    for (const float side : {-1.f, 1.f}) {
        m.sheet(6, 1, [&](float u, float v) {
            const float x = side > 0 ? u : 1 - u;
            return V3{side * 0.255f * x, 0.014f + 0.035f * std::sin(0.25f + 2.6f * x),
                      blend(0.17f, -0.17f, v)};
        });
    }
    // A cup.
    m.place = moved(kTable + V3{-0.42f, 0.79f, 0.20f});
    m.swatch(Teal);
    m.lathe({{0.055f, 0},
             {0.065f, 0.02f},
             {0.07f, 0.12f},
             {0.058f, 0.12f},
             {0.05f, 0.03f},
             {0.001f, 0.03f}},
            14);
    m.place = moved(kTable + V3{-0.34f, 0.855f, 0.20f}) * turnedX(kTurn / 4);
    m.tube([](float v) { return V3{0.035f * std::sin(v * 3.14f), 0, 0.04f * std::cos(v * 3.14f)}; },
           [](float) { return 0.010f; }, 6, 8);

    for (const V3 at : {V3{0.62f, 0, 0.62f}, V3{-0.55f, 0, 0.80f}}) { // Two stools.
        m.place = moved(at);
        m.swatch(Violet);
        m.turnedCurve({{0.18f, 0.42f}, {0.225f, 0.44f}, {0.22f, 0.48f}, {0.12f, 0.505f}, {0.0f, 0.51f}},
                      18, 10);
        m.swatch(DarkWood);
        for (unsigned n = 0; n < 3; ++n) {
            m.place = moved(at) * turnedY(kTurn * float(n) / 3);
            m.tube([](float v) { return V3{0, 0.43f * (1 - v), 0.12f + 0.09f * v}; },
                   [](float) { return 0.026f; }, 7, 2);
        }
    }
    m.place = kUnit;
}

void makeShelves(Room& s) {
    Mesh& m = s.things;
    const float back = kBack + 0.30f;
    for (const float y : {1.32f, 1.86f}) {
        plank(m, DarkWood, {-0.45f, y, kBack}, {1.25f, y + 0.045f, back});
        for (const float x : {-0.30f, 1.10f}) {
            plank(m, Wood, {x - 0.025f, y - 0.16f, kBack}, {x + 0.025f, y, kBack + 0.20f});
        }
    }
    // Books: each one has its own size and color. One in five leans.
    constexpr unsigned covers[]{Red, Violet, Teal, Ink, Brass, Slate};
    for (unsigned row = 0; row < 2; ++row) {
        float x = -0.40f;
        const float y = row ? 1.905f : 1.365f, end = row ? 0.62f : 0.30f;
        for (int n = 0; x < end; ++n) {
            const float wide = 0.045f + 0.045f * random(n, int(row), 5),
                        high = 0.24f + 0.12f * random(n, int(row), 6);
            const float deep = 0.17f + 0.05f * random(n, int(row), 7);
            m.place =
                moved({x, y, kBack + 0.02f}) * turnedZ(random(n, int(row), 8) > 0.82f ? -0.14f : 0.f);
            plank(m, covers[unsigned(random(n, int(row), 9) * 5.99f)], {0, 0, 0}, {wide, high, deep});
            plank(m, Paper, {0.006f, high - 0.012f, 0.004f},
                  {wide - 0.006f, high + 0.001f, deep - 0.008f});
            x += wide + 0.006f + (random(n, int(row), 8) > 0.82f ? 0.04f : 0.f);
        }
    }
    // Jars, a ball of glass and a small boat.
    m.place = moved({0.50f, 1.365f, kBack + 0.15f});
    m.swatch(Glass);
    m.turnedCurve({{0.07f, 0}, {0.085f, 0.03f}, {0.08f, 0.17f}, {0.05f, 0.21f}}, 14, 8);
    m.swatch(Wood);
    m.lathe({{0.055f, 0.20f}, {0.055f, 0.25f}, {0.001f, 0.255f}}, 12);
    m.place = moved({0.74f, 1.365f, kBack + 0.15f});
    m.swatch(Tin);
    m.turnedCurve({{0.06f, 0}, {0.09f, 0.06f}, {0.05f, 0.14f}, {0.055f, 0.19f}}, 14, 8);
    m.place = moved({0.95f, 1.905f, kBack + 0.15f});
    m.swatch(Brass);
    m.lathe({{0.07f, 0}, {0.03f, 0.05f}}, 12);
    m.swatch(Teal);
    m.ball({0, 0.15f, 0}, {0.11f, 0.11f, 0.11f}, 18, 12);
    m.place = moved({1.0f, 1.365f, kBack + 0.15f}) * turnedY(kTurn / 4);
    m.swatch(Red);
    m.sheet(14, 5, [](float u, float v) {
        const float a = u * kTurn, b = v * kTurn / 4;
        return V3{0.055f * std::sin(b) * std::sin(a), 0.07f - 0.07f * std::cos(b),
                  0.15f * std::sin(b) * std::cos(a)};
    });
    m.swatch(Paper);
    m.lathe({{0.052f, 0.069f}, {0.001f, 0.07f}}, 12);
    plank(m, DarkWood, {-0.005f, 0.06f, -0.005f}, {0.005f, 0.32f, 0.005f});
    m.swatch(Paper);
    m.sheet(5, 5, [](float u, float v) {
        return V3{0.05f * std::sin(u * 3.1f) + 0.006f, 0.10f + 0.20f * v,
                  blend(-0.08f, 0.08f, u) * (1 - 0.7f * v)};
    });
    m.sheet(5, 5, [](float u, float v) {
        return V3{0.05f * std::sin(u * 3.1f), 0.10f + 0.20f * v,
                  blend(0.08f, -0.08f, u) * (1 - 0.7f * v)};
    });
    m.place = kUnit;
}

void makeChests(Room& s) {
    Mesh& m = s.things;
    m.place = moved({-2.05f, 0, -1.70f}) * turnedY(0.10f);
    plank(m, Wood, {-0.48f, 0.04f, -0.32f}, {0.48f, 0.44f, 0.32f});
    m.swatch(Wood);
    m.sheet(14, 1, [](float u, float v) { // The round lid.
        const float a = u * kTurn / 2;
        return V3{blend(0.48f, -0.48f, v), 0.45f + 0.21f * std::sin(a), -0.32f * std::cos(a)};
    });
    for (const float side : {-1.f, 1.f}) {
        m.sheet(14, 1, [&](float u, float v) {
            const float a = (side > 0 ? u : 1 - u) * kTurn / 2;
            return V3{side * 0.479f, 0.45f + 0.21f * std::sin(a) * v, 0.32f * std::cos(a) * v};
        });
    }
    for (const float x : {-0.34f, 0.34f}) {
        plank(m, Brass, {x - 0.035f, 0.02f, -0.33f}, {x + 0.035f, 0.45f, 0.335f});
        m.swatch(Brass);
        m.sheet(14, 1, [&](float u, float v) {
            const float a = u * kTurn / 2;
            return V3{x + blend(0.035f, -0.035f, v), 0.45f + 0.222f * std::sin(a),
                      -0.335f * std::cos(a)};
        });
    }
    plank(m, Brass, {-0.06f, 0.36f, 0.31f}, {0.06f, 0.52f, 0.35f});

    // A crate, a barrel and a coil of rope in the other corner.
    m.place = moved({-2.20f, 0, 0.05f}) * turnedY(-0.08f);
    for (unsigned n = 0; n < 4; ++n) {
        const float y = 0.02f + 0.13f * float(n);
        plank(m, Wood, {-0.27f, y, -0.27f}, {0.27f, y + 0.115f, 0.27f});
    }
    for (const float x : {-1.f, 1.f}) {
        for (const float z : {-1.f, 1.f}) {
            plank(m, DarkWood, {x * 0.27f - 0.03f, 0, z * 0.27f - 0.03f},
                  {x * 0.27f + 0.03f, 0.55f, z * 0.27f + 0.03f});
        }
    }
    m.place = moved({-2.20f, 0.54f, 0.05f});
    m.swatch(Cloth);
    for (unsigned n = 0; n < 3; ++n) {
        const float r = 0.17f - 0.02f * float(n), y = 0.03f + 0.052f * float(n);
        m.tube([&](float v) { return V3{r * std::sin(v * kTurn), y, r * std::cos(v * kTurn)}; },
               [](float) { return 0.030f; }, 7, 18);
    }
    // The stove with its pipe.
    m.place = moved(kStove) * turnedY(-0.75f);
    m.swatch(Dark);
    m.turnedCurve({{0.30f, 0.20f},
                   {0.37f, 0.24f},
                   {0.41f, 0.50f},
                   {0.37f, 0.80f},
                   {0.30f, 0.86f},
                   {0.12f, 0.90f}},
                  22, 14);
    m.swatch(Slate);
    m.lathe({{0.40f, 0.84f}, {0.40f, 0.89f}, {0.12f, 0.92f}}, 22);
    m.lathe({{0.10f, 0.88f}, {0.10f, 2.75f}}, 14);
    m.lathe({{0.13f, 1.50f}, {0.13f, 1.58f}}, 14);
    m.lathe({{0.47f, 0.0f}, {0.47f, 0.05f}, {0.001f, 0.052f}}, 22);
    for (unsigned n = 0; n < 4; ++n) {
        m.place = moved(kStove) * turnedY(kTurn * (float(n) + 0.5f) / 4);
        m.tube([](float v) { return V3{0, 0.27f - 0.22f * v, 0.26f + 0.08f * v}; },
               [](float) { return 0.03f; }, 7, 3);
    }
    m.place = moved(kStove) * turnedY(-0.75f) * moved({0, 0.50f, 0.375f});
    plank(m, Brass, {-0.17f, -0.13f, -0.05f}, {0.17f, 0.13f, 0.045f});
    s.ember.place = m.place;
    s.ember.swatch(Glow);
    s.ember.quad({-0.135f, -0.095f, 0.05f}, {0.135f, -0.095f, 0.05f}, {0.135f, 0.095f, 0.05f},
                 {-0.135f, 0.095f, 0.05f});
    for (unsigned n = 0; n < 4; ++n) {
        const float x = -0.09f + 0.06f * float(n);
        plank(m, Dark, {x - 0.008f, -0.10f, 0.045f}, {x + 0.008f, 0.10f, 0.062f});
    }
    m.place = kUnit;

    s.carpet.place = moved({-0.15f, 0.012f, 0.10f});
    s.carpet.sheet(36, 5, [](float u, float v) {
        const float a = u * kTurn, r = 1.55f * (1 - v);
        return V3{r * std::sin(a), 0, r * std::cos(a)};
    });
}

void makeTextures(Room& s) {
    s.ramp = rampTexture(0.13f, 0.03f);
    s.paint = figurePaint();
    s.planks = texture(7, 7, Repeated, [](float u, float v) {
        const float row = u * 6, n = std::floor(row), place = row - n;
        const float shift = random(int(n), 1, 200), along = v * 1 + shift;
        const float cut = std::fabs(along - std::floor(along) - 0.5f);
        const float tone = random(int(n), int(std::floor(along + 0.5f)) & 1, 201);
        const float grain = strokes(v, u, 3, 36, 0.8f, 202);
        Color c = blend(rgb(0x9A6A4A), rgb(0xBC8759), tone);
        c = blend(c, rgb(0x84583F), 0.45f * grain);
        const float gap =
            std::max(1 - step(0.02f, 0.06f, std::min(place, 1 - place)), 1 - step(0.004f, 0.010f, cut));
        return Texel{blend(c, rgb(0x4A2E30), gap)};
    });
    s.plaster = texture(6, 6, Repeated, [](float u, float v) {
        const float wear = cloudy(u, v, 4, 210);
        const Color base = blend(rgb(0x9A8AC6), rgb(0x8A78BA), step(0.42f, 0.62f, wear));
        return Texel{blend(base, rgb(0x7462A8), 0.5f * strokes(u, v, 4, 8, 0.6f, 211))};
    });
    s.rug = texture(8, 6, Clamped, [](float u, float v) { // u turns around, v runs to the middle.
        const auto band = [&](float from, float to) {
            return step(from, from + 0.01f, v) * (1 - step(to, to + 0.01f, v));
        };
        Color c = rgb(0x5442B9);
        c = blend(c, rgb(0xF0E6F6), band(0.05f, 0.09f));
        const float tooth = std::fabs(u * 24 - std::floor(u * 24) - 0.5f) * 2;
        c = blend(c, rgb(0xEB2847), band(0.12f, 0.34f) * step(0, 0.08f, tooth - (v - 0.12f) / 0.22f));
        c = blend(c, rgb(0xF0E6F6), band(0.36f, 0.39f));
        const float dx = std::fabs(u * 12 - std::floor(u * 12) - 0.5f) * 2,
                    dy = std::fabs(v - 0.53f) / 0.10f;
        c = blend(c, rgb(0xF7C25A), 1 - step(0.62f, 0.74f, dx + dy));
        c = blend(c, rgb(0xF0E6F6), band(0.67f, 0.70f));
        return Texel{blend(c, rgb(0x362483), step(0.70f, 0.71f, v))};
    });
}

} // namespace

Camera Room::view() {
    return {{1.15f, 1.72f, 3.75f}, {-0.12f, 0.98f, -0.6f}, 0.78f, 0.015f, 60};
}

Camera Room::table() {
    return {{0.62f, 1.42f, 1.15f}, {-0.16f, 1.00f, -0.50f}, 0.72f, 0.006f, 60};
}

bool Room::make() {
    air.sun.place[0] = kLampPlace.x, air.sun.place[1] = kLampPlace.y, air.sun.place[2] = kLampPlace.z;
    air.sun.fall = 0.55f;
    air.shade = rgb(0x4A4190), air.light = rgb(0xFFDCA6);
    air.lampOn = true;
    air.lamp.place[0] = kStove.x - 0.35f, air.lamp.place[1] = 0.45f,
    air.lamp.place[2] = kStove.z + 0.60f;
    air.lamp.fall = 0.9f, air.lampColor = rgb(0x7A2A12);
    makeTextures(*this);
    makeShell(*this);
    makeTable(*this);
    makeShelves(*this);
    makeChests(*this);
    makeKeeper(keeper, lantern);
    makeRobot(robot, pupil);
    bool good = ramp && paint && planks && plaster && rug;
    for (Mesh* m : {&floor, &walls, &carpet, &things, &keeper, &robot, &lamp, &ember, &window, &lantern,
                    &pupil}) {
        good &= m->finish();
    }
    return good;
}

void Room::draw(const Camera& camera, float seconds, unsigned layers) const {
    begin(camera, background);
    const gx::Pose* still = poseOf(kUnit);
    const gx::Pose* atKeeper = poseOf(moved({-1.30f, 0, -0.60f}) * turnedY(0.85f));
    const gx::Pose* atRobot =
        poseOf(moved({0.98f, 0, -0.80f}) * turnedY(-0.75f + 0.05f * std::sin(seconds)));
    if (!still || !atKeeper || !atRobot) {
        return;
    }
    const auto lit = [&](const Mesh& m, const native::Image* image, const gx::Pose* pose) {
        m.draw(gx::keepSurface(toon(air, ramp, image)), pose);
    };
    if (layers & Shell) {
        lit(floor, planks, still), lit(walls, plaster, still), lit(carpet, rug, still);
    }
    if (layers & Furniture) {
        lit(things, paint, still);
    }
    if (layers & People) {
        lit(keeper, paint, atKeeper), lit(robot, paint, atRobot);
    }
    if (layers & Lights) {
        static constexpr native::Look source = look({{keep(Fixed), keep(Fixed), C0}});
        const auto light = [&](const Mesh& m, std::uint32_t color, float beyond, const gx::Pose* pose) {
            gx::Surface s = surface(source, pixels(Opaque, Opaque, DepthWritten, native::Cull::Back));
            put(s.colors.color[0], rgb(color), beyond);
            m.draw(gx::keepSurface(s), pose);
        };
        light(lamp, 0xFFE9B0, 1, still);
        light(ember, 0xFF7A2E, 0.9f, still);
        light(window, 0x4A3FA6, 0, still);
        light(lantern, 0xFFE2A0, 0.6f, atKeeper);
        light(pupil, 0xFFE9A8, 0.3f, atRobot);
    }
}

} // namespace scenes
