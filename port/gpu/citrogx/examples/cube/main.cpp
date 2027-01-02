#include <citrogx/hand.hpp>
#include <3ds.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numbers>

namespace {
namespace gx = citrogx;
namespace material = gx::hand;

constexpr auto color = material::times(material::Image0, material::Raster);
constexpr auto look = material::look({{color, material::keep(material::Raster)}});
constexpr auto pixels =
    material::pixels(material::Opaque, material::DepthWritten, gx::native::Cull::Back);

constexpr gx::Matrix view{{{1, 0, 0, 0}, {0, 0.8f, -0.6f, 0}, {0, 0.6f, 0.8f, -5}}};
constexpr float aspect = 400.0f / 240.0f;
constexpr float nearPlane = 1, farPlane = 10;
constexpr float depthScale = nearPlane / (nearPlane - farPlane);

// Map the near plane to NDC Z = -1 and the far plane to 0.
constexpr float projection[4][4] = {
    {2 / aspect, 0, 0, 0}, {0, 2, 0, 0}, {0, 0, depthScale, depthScale * farPlane}, {0, 0, -1, 0}};

gx::Matrix rotateY(float angle) {
    const float c = std::cos(angle), s = std::sin(angle);
    return {{{c, 0, s, 0}, {0, 1, 0, 0}, {-s, 0, c, 0}}};
}

gx::native::Image* checker() {
    auto* image = gx::keepImage(gx::native::PixelFormat::L8, 3, 3);
    if (!image) {
        return nullptr;
    }
    image->minFilter = image->magFilter = 0;
    auto* texels = static_cast<std::uint8_t*>(gx::pixelsOf(image));
    for (unsigned y = 0; y < image->height; ++y) {
        for (unsigned x = 0; x < image->width; ++x) {
            texels[gx::native::texelIndex(x, y, image->width)] = (x + y) % 2 ? 255 : 96;
        }
    }
    return image;
}

// Write each face clockwise as seen from outside the cube. The GPU rejects the faces at the back.
void writeCube(gx::Vertex* v) {
    struct Point {
        float x, y, z;
    };
    auto face = [&v](Point lowLeft, Point topLeft, Point topRight, Point lowRight, std::uint8_t red,
                     std::uint8_t green, std::uint8_t blue) {
        v[0] = {lowLeft.x, lowLeft.y, lowLeft.z, 0, 0, {red, green, blue, 255}};
        v[1] = {topLeft.x, topLeft.y, topLeft.z, 0, 1, {red, green, blue, 255}};
        v[2] = {topRight.x, topRight.y, topRight.z, 1, 1, {red, green, blue, 255}};
        v[3] = {lowRight.x, lowRight.y, lowRight.z, 1, 0, {red, green, blue, 255}};
        v += 4;
    };
    face({-1, -1, 1}, {-1, 1, 1}, {1, 1, 1}, {1, -1, 1}, 72, 200, 255);
    face({1, -1, -1}, {1, 1, -1}, {-1, 1, -1}, {-1, -1, -1}, 72, 200, 255);
    face({1, -1, 1}, {1, 1, 1}, {1, 1, -1}, {1, -1, -1}, 255, 120, 88);
    face({-1, -1, -1}, {-1, 1, -1}, {-1, 1, 1}, {-1, -1, 1}, 255, 120, 88);
    face({-1, 1, 1}, {-1, 1, -1}, {1, 1, -1}, {1, 1, 1}, 255, 224, 112);
    face({-1, -1, -1}, {-1, -1, 1}, {1, -1, 1}, {1, -1, -1}, 255, 224, 112);
}

bool draw(const gx::Matrix& before, const gx::Matrix& now) {
    gx::viewport(0, 0, 400, 240);
    gx::scissor(0, 0, 400, 240);
    gx::camera(gx::Slot::Scene, view, projection);
    gx::clearColor(0x101526ff);

    // Keep both matrices and the draw data until the renderer finishes the step.
    struct Cube {
        gx::Matrix before, now;
        gx::Pose pose;
        gx::Surface surface;
    };
    auto* cube = gx::keep<Cube>();
    auto* image = checker();
    auto* vertices = gx::vertices<gx::Vertex>(24);
    if (!cube || !image || !vertices) {
        return false;
    }

    cube->before = before;
    cube->now = now;
    cube->pose = {};
    cube->pose.now = &cube->now;
    cube->pose.before = &cube->before;
    cube->pose.count = 1;
    cube->surface = material::surface(look, pixels);
    cube->surface.image[0] = image;
    writeCube(vertices);
    gx::batch(&cube->surface, &cube->pose, gx::Primitive::Quads, vertices, 24);
    return true;
}
} // namespace

int main() {
    gfxInit(GSP_BGR8_OES, GSP_RGB565_OES, false);
    consoleInit(GFX_BOTTOM, nullptr);
    std::printf("\x1b[2;2HCitroGX Engine 1.0\x1b[4;2HTextured cube"
                "\x1b[7;2HA      Pause or resume\x1b[9;2HSTART  Exit");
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

    constexpr unsigned pictures = 2;
    float angle = 0.6f;
    auto before = rotateY(angle);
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

        const auto next = gx::refreshes() + pictures;
        gx::beginStep(pictures);
        if (gx::stopped()) {
            break;
        }

        if (!paused) {
            angle = std::fmod(angle + 0.024f, 2 * std::numbers::pi_v<float>);
        }
        const auto now = rotateY(angle);
        ok = draw(before, now);
        gx::endStep();
        if (!ok) {
            break;
        }

        before = now;
        gx::waitRefresh(next);
    }
    gx::stop();
    gfxExit();
    return ok && !gx::stopped() ? 0 : 1;
}
