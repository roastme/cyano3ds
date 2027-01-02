// The two figures of the scenes and their colors.
#include "scenes.hpp"

namespace scenes {

const native::Image* figurePaint() {
    return paintBox({{0x4A3AA8, 0x7A68E0},
                     {0x2A2560, 0x3F3990},
                     {0xC41C3A, 0xF2485F},
                     {0xE4DFF2, 0xFBF9FF},
                     {0xF2B48C, 0xFFD2AE},
                     {0xD98A2B, 0xF7C25A},
                     {0xB98052, 0xD9A06C},
                     {0x6E4634, 0x8E5E44},
                     {0x5A8FB8, 0xBFE6F2},
                     {0x6C6A96, 0x9794BE},
                     {0x1F8A8C, 0x3FB8AC},
                     {0xCFC8EC, 0xF0ECFF},
                     {0x8E9DC0, 0xC9D4EA},
                     {0x1C1836, 0x2C2750},
                     {0xFFE9A8, 0xFFF6D2},
                     {0x6B4A63, 0x8D6880}});
}

// Mara keeps the lamp: a coat like a bell, a wide hat, a staff with a lantern.
void makeKeeper(Mesh& m, Mesh& lantern) {
    m.swatch(DarkWood);
    for (const float x : {-0.13f, 0.13f}) {
        m.ball({x, 0.07f, 0.05f}, {0.10f, 0.08f, 0.16f}, 12, 8);
    }
    m.swatch(Ink);
    m.turnedCurve({{0.30f, 0.12f},
                   {0.41f, 0.13f},
                   {0.40f, 0.18f},
                   {0.33f, 0.42f},
                   {0.255f, 0.70f},
                   {0.205f, 0.90f},
                   {0.13f, 1.00f},
                   {0.06f, 1.03f}},
                  28, 20);
    m.swatch(Red);
    m.lathe({{0.412f, 0.135f}, {0.402f, 0.205f}}, 28); // The hem.
    m.tube(
        [](float v) {
            return V3{0.150f * std::sin(v * kTurn), 0.945f + 0.010f * std::sin(v * kTurn * 2),
                      0.150f * std::cos(v * kTurn)};
        },
        [](float) { return 0.060f; }, 10, 24); // The scarf stays below the chin.
    m.tube([](float v) { return V3{-0.12f - 0.05f * v, 0.95f - 0.30f * v, -0.14f - 0.15f * v}; },
           [](float v) { return 0.050f - 0.012f * v; }, 8, 6);
    m.swatch(Brass);
    for (unsigned n = 0; n < 3; ++n) {
        const float height = 0.42f + 0.17f * float(n);
        m.ball({0, height, 0.345f - 0.075f * float(n)}, {0.026f, 0.026f, 0.020f}, 8, 6);
    }
    m.swatch(Skin);
    m.ball({0, 1.19f, 0}, {0.200f, 0.205f, 0.190f}, 24, 16);
    m.ball({0, 1.165f, 0.195f}, {0.030f, 0.026f, 0.034f}, 8, 6); // The nose.
    m.swatch(Dark);
    for (const float x : {-0.075f, 0.075f}) {
        m.ball({x, 1.215f, 0.170f}, {0.020f, 0.034f, 0.016f}, 10, 8);
    }
    m.swatch(Brass); // Hair in a braid.
    m.ball({0, 1.215f, -0.045f}, {0.212f, 0.195f, 0.180f}, 20, 12);
    m.tube([](float v) { return V3{0.05f, 1.14f - 0.42f * v, -0.20f - 0.05f * std::sin(v * 3)}; },
           [](float v) { return 0.055f * (1 - 0.6f * v); }, 8, 8);
    m.swatch(Violet);
    m.place = moved({0, 1.30f, -0.01f}) * turnedX(-0.10f);
    m.turnedCurve({{0.10f, -0.015f},
                   {0.30f, -0.03f},
                   {0.46f, -0.075f},
                   {0.47f, -0.055f},
                   {0.30f, 0.015f},
                   {0.205f, 0.05f},
                   {0.17f, 0.15f},
                   {0.10f, 0.235f},
                   {0.0f, 0.255f}},
                  32, 24);
    m.swatch(Paper);
    m.lathe({{0.216f, 0.045f}, {0.196f, 0.105f}}, 28);
    m.place = kUnit;

    m.swatch(Ink); // Sleeves, hands, staff and lantern.
    m.tube(
        [](float v) {
            return V3{0.15f + 0.24f * v, 0.92f - 0.14f * v - 0.06f * v * v, 0.02f + 0.20f * v};
        },
        [](float v) { return 0.062f + 0.026f * v; }, 10, 6);
    m.tube([](float v) { return V3{-0.15f - 0.17f * v, 0.92f - 0.34f * v, 0.02f + 0.07f * v}; },
           [](float v) { return 0.062f + 0.026f * v; }, 10, 6);
    m.swatch(Skin);
    m.ball({0.415f, 0.735f, 0.245f}, {0.055f, 0.055f, 0.055f}, 10, 8);
    m.ball({-0.335f, 0.555f, 0.095f}, {0.055f, 0.055f, 0.055f}, 10, 8);
    m.swatch(Wood);
    m.place = moved({0.425f, 0, 0.255f});
    m.lathe({{0.024f, 0.02f}, {0.020f, 1.62f}}, 8);
    m.tube(
        [](float v) { return V3{0.13f * std::sin(v * 2.6f), 1.60f + 0.10f * std::sin(v * 3.1f), 0}; },
        [](float) { return 0.018f; }, 6, 10);
    m.place = moved({0.49f, 1.36f, 0.255f});
    m.swatch(Brass);
    m.lathe({{0.075f, -0.02f}, {0.085f, 0.0f}, {0.070f, 0.02f}}, 10);
    m.lathe({{0.090f, 0.17f}, {0.055f, 0.215f}, {0.012f, 0.245f}}, 10);
    lantern.place = m.place;
    lantern.swatch(Glow);
    lantern.lathe({{0.062f, 0.02f}, {0.068f, 0.10f}, {0.062f, 0.17f}}, 10);
}

// Tolo carries the oil: a tin barrel on three short legs, with one round eye.
void makeRobot(Mesh& m, Mesh& pupil) {
    m.swatch(Dark);
    for (unsigned n = 0; n < 3; ++n) {
        const float a = kTurn * (float(n) / 3 + 1.f / 6);
        m.place = moved({0.20f * std::sin(a), 0, 0.20f * std::cos(a)});
        m.lathe({{0.085f, 0}, {0.085f, 0.05f}, {0.045f, 0.09f}, {0.045f, 0.24f}}, 12);
    }
    m.place = kUnit;
    m.swatch(Tin);
    m.turnedCurve({{0.20f, 0.22f},
                   {0.30f, 0.23f},
                   {0.345f, 0.36f},
                   {0.360f, 0.56f},
                   {0.335f, 0.76f},
                   {0.27f, 0.90f},
                   {0.12f, 0.97f},
                   {0.0f, 0.985f}},
                  28, 20);
    m.swatch(Brass);
    for (const float height : {0.335f, 0.745f}) {
        const float radius = height < 0.5f ? 0.335f : 0.338f;
        m.lathe({{radius, height - 0.028f},
                 {radius + 0.022f, height - 0.02f},
                 {radius + 0.022f, height + 0.02f},
                 {radius, height + 0.028f}},
                28);
    }
    m.place = moved({0, 0.58f, 0.335f}) * turnedX(kTurn / 4);
    m.lathe({{0.150f, -0.02f}, {0.150f, 0.06f}, {0.108f, 0.07f}}, 20);
    m.swatch(Dark);
    m.lathe({{0.110f, 0.04f}, {0.001f, 0.055f}}, 20);
    pupil.place = m.place;
    pupil.swatch(Glow);
    pupil.lathe({{0.060f, 0.058f}, {0.001f, 0.068f}}, 16);
    m.place = moved({0, 0.98f, 0});
    m.swatch(Brass);
    m.tube([](float v) { return V3{0.05f * std::sin(v * 3), 0.24f * v, 0}; },
           [](float) { return 0.014f; }, 6, 8);
    m.swatch(Red);
    m.ball({0.007f, 0.27f, 0}, {0.045f, 0.045f, 0.045f}, 12, 8);
    m.place = kUnit;
    m.swatch(Tin);
    for (const float side : {-1.f, 1.f}) {
        m.tube(
            [&](float v) {
                return V3{side * (0.34f + 0.13f * std::sin(v * 2.4f)), 0.62f - 0.30f * v, 0.10f * v};
            },
            [](float) { return 0.036f; }, 8, 8);
        m.swatch(Brass);
        m.ball({side * 0.428f, 0.30f, 0.11f}, {0.062f, 0.062f, 0.062f}, 10, 8);
        m.swatch(Tin);
    }
}

} // namespace scenes
