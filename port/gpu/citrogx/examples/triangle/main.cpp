#include <citrogx/hand.hpp>
#include <3ds.h>
#include <cmath>
#include <cstdio>

namespace {
namespace gx = citrogx;
namespace material = gx::hand;

constexpr auto color = material::keep(material::Raster);
constexpr auto look = material::look({{color, color}});
constexpr auto pixels = material::pixels(material::Opaque, material::NoDepth);
constexpr auto surface = material::surface(look, pixels);
constexpr float projection[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};

bool draw(float angle) {
    gx::viewport(0, 0, 400, 240);
    gx::scissor(0, 0, 400, 240);
    gx::flat(projection);
    gx::clearColor(0x101526ff);

    auto* vertices = gx::vertices<gx::PlainVertex>(3);
    if (!vertices) {
        return false;
    }
    for (unsigned i = 0; i < 3; ++i) {
        const float a = angle + i * 2.0943951f;
        // Use the same radius in pixels on each axis.
        vertices[i] = {0.48f * std::sin(a), 0.80f * std::cos(a), -0.5f, {32, 32, 32, 255}};
        vertices[i].color[i] = 255;
    }
    gx::batch(&surface, gx::eye(), gx::Primitive::Triangles, vertices, 3);
    return true;
}
} // namespace

int main() {
    gfxInit(GSP_BGR8_OES, GSP_RGB565_OES, false);
    consoleInit(GFX_BOTTOM, nullptr);
    std::printf("\x1b[2;2HCitroGX Engine 1.0\x1b[4;2HVertex colors\x1b[7;2HA      Pause or "
                "resume\x1b[9;2HSTART  Exit");
    if (!gx::start()) {
        std::printf("\x1b[12;2HRenderer startup failed.");
        while (aptMainLoop()) {
            hidScanInput();
            if (hidKeysDown() & KEY_START) {
                break;
            }
            gspWaitForVBlank();
        }
        gfxExit();
        return 1;
    }
    float angle = 0;
    bool paused = false;
    bool ok = true;
    while (aptMainLoop() && !gx::stopped()) {
        hidScanInput();
        const auto keys = hidKeysDown();
        if (keys & KEY_START) {
            break;
        }
        if (keys & KEY_A) {
            paused = !paused;
        }
        const auto next = gx::refreshes() + 1;
        gx::beginStep(1);
        if (gx::stopped()) {
            break;
        }
        ok = draw(angle);
        gx::endStep();
        if (!ok) {
            break;
        }
        if (!paused) {
            angle = std::fmod(angle + 0.012f, 6.2831853f);
        }
        gx::waitRefresh(next);
    }
    gx::stop();
    gfxExit();
    return ok && !gx::stopped() ? 0 : 1;
}
