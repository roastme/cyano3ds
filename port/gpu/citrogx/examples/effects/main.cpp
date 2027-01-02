// Three scenes with bloom, corner shade and strong light. Each key changes one part of the picture.
#include "../scenes/play.hpp"
#include "../scenes/scenes.hpp"
#include "../scenes/text.hpp"

#include <citrogx/post.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {
using namespace scenes;

Island gIsland;
Room gRoom;
Cave gCave;
Page gPage;

// ---- Scenes ----

struct Scene {
    const char* name;
    Camera (*camera)();
    void (*draw)(const Camera& camera, float seconds, unsigned layers);
    float side, low, high; // Limits of the camera angles in radians. A side of zero has no limit.
    unsigned layers;
    const char* layer[10]; // The names in the order of the bits.
};
constexpr Scene kScenes[]{
    {"Violet Cay",
     Island::wide,
     [](const Camera& c, float seconds, unsigned layers) { gIsland.draw(c, seconds, layers); },
     0,
     -0.14f,
     0.70f,
     10,
     {"Sky", "Clouds", "Sea", "Foam", "Land", "Shadows", "Buildings", "Trees", "People", "Lights"}},
    {"Keeper's room",
     Room::view,
     [](const Camera& c, float seconds, unsigned layers) { gRoom.draw(c, seconds, layers); },
     0.30f,
     -0.12f,
     0.12f,
     4,
     {"Shell", "Furniture", "People", "Lights"}},
    {"Sea cave",
     Cave::view,
     [](const Camera& c, float seconds, unsigned layers) { gCave.draw(c, seconds, layers); },
     0.40f,
     -0.08f,
     0.15f,
     6,
     {"Rock", "Things", "People", "Lights", "Mist", "Hot air"}},
};
constexpr unsigned kSceneCount = std::size(kScenes);
constexpr const char* kTimes[]{"Day", "Dusk", "Night"};

// ---- State ----

unsigned gScene, gLayers = kScenes[0].layers;
bool gBloom = true, gCorners = true, gStrong = true;
float gSide, gUp, gSeconds;

bool onIsland() {
    return gScene == 0;
}

void press(u32 keys) {
    const auto pressed = [&](u32 key) { return (keys & key) != 0; };
    if (pressed(KEY_L | KEY_R)) {
        gScene = (gScene + (pressed(KEY_R) ? 1 : kSceneCount - 1)) % kSceneCount;
        gLayers = kScenes[gScene].layers;
        gSide = gUp = 0;
    }
    if (pressed(KEY_X) && onIsland()) {
        gx::finish(); // The worker reads the lights of the scene.
        gIsland.set(Island::Time((gIsland.time + 1) % std::size(kTimes)));
    }
    gLayers += pressed(KEY_DUP) && gLayers < kScenes[gScene].layers;
    gLayers -= pressed(KEY_DDOWN) && gLayers > 1;
    gBloom ^= pressed(KEY_A), gCorners ^= pressed(KEY_B), gStrong ^= pressed(KEY_Y);
}

// Turn the camera around its target with the Circle Pad.
Camera turnCamera() {
    circlePosition pad;
    hidCircleRead(&pad);
    const auto speed = [](int v) { return std::abs(v) < 20 ? 0 : 0.0003f * float(v); };
    const Scene& scene = kScenes[gScene];
    gSide -= speed(pad.dx);
    gSide = scene.side > 0 ? std::clamp(gSide, -scene.side, scene.side) : std::remainder(gSide, kTurn);
    gUp = std::clamp(gUp - speed(pad.dy), scene.low, scene.high);

    Camera camera = scene.camera();
    const V3 arm = camera.eye - camera.at;
    const float size = std::sqrt(dot(arm, arm));
    const float side = std::atan2(arm.x, arm.z) + gSide, up = std::asin(arm.y / size) + gUp;
    camera.eye = camera.at +
                 V3{std::cos(up) * std::sin(side), std::sin(up), std::cos(up) * std::cos(side)} * size;
    camera.slot = gx::Slot(unsigned(gx::Slot::Extra0) + gScene); // No picture between two scenes.
    return camera;
}

// ---- Picture ----

void draw() {
    const Scene& scene = kScenes[gScene];
    // By day, the sun is the only light above white. In the other scenes the lamps give it.
    const bool day = onIsland() && gIsland.time == Island::Day;
    gIsland.air.beyond = day && gStrong ? 0.42f : 0;
    scene.draw(turnCamera(), gSeconds, (1u << gLayers) - 1);

    gx::Post post;
    post.glow = !gBloom ? 0 : day ? 0.5f : 1;
    post.threshold = !day ? 0.6f : gStrong ? 1.1f : 0.9f;
    post.corners = gCorners ? 0.7f : 0;
    post.light = gStrong;
    gx::post(post);

    if (gLayers < scene.layers) { // Name the last layer. The interface comes after the passes.
        gPage.begin(rgb(0x1B1433));
        gPage.text(scene.layer[gLayers - 1], 14, 212, {1, 1, 1});
    }
}

void print() {
    const auto on = [](bool value) { return value ? "On " : "Off"; };
    const Scene& scene = kScenes[gScene];
    const gx::Numbers n = gx::numbers(); // Times for the picture on the LCD.
    std::printf("\x1b[4;23H%-14s\x1b[5;23H%-6s\x1b[6;23H%s\x1b[7;23H%s\x1b[8;23H%s", scene.name,
                onIsland() ? kTimes[gIsland.time] : "-", on(gBloom), on(gCorners), on(gStrong));
    std::printf("\x1b[9;23H%2u of %-2u\x1b[14;23H%-6u\x1b[15;23H%-6u", gLayers, scene.layers, n.draws,
                n.triangles);
    std::printf("\x1b[16;23H%-6.1f\x1b[17;23H%-6.1f", double(n.buildMs), double(n.gpuMs));
}
} // namespace

int main() {
    unsigned steps = 0;
    return play(
        "\x1b[2;2HCitroGX Engine 1.0"
        "\x1b[4;2HL, R        Scene\x1b[5;2HX           Time\x1b[6;2HA           Bloom"
        "\x1b[7;2HB           Corners\x1b[8;2HY           Light\x1b[9;2HUp, Down    Layers"
        "\x1b[10;2HCircle Pad  Camera\x1b[11;2HSTART       Exit"
        "\x1b[14;2HDraws\x1b[15;2HTriangles\x1b[16;2HCPU ms\x1b[17;2HGPU ms",
        true,
        [] {
            gIsland.outlines = true; // Shadows from silhouettes for the figures, marks for the rest.
            return gIsland.make() && gRoom.make() && gCave.make() && gPage.make();
        },
        [&](u32 keys) {
            press(keys);
            draw();
            gSeconds = std::fmod(gSeconds + 1.f / 30, 3600.f);
            if (keys || steps++ % 15 == 0) {
                print();
            }
            return true;
        });
}
