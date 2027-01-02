// Shapes, textures and materials for the example scenes. The program computes each vertex and texel.
// The scenes use only public headers of the engine and libctru, so they also run on the console.
#ifndef CITROGX_SCENES_KIT_HPP
#define CITROGX_SCENES_KIT_HPP

#include <3ds.h>
#include <citrogx/hand.hpp>
#include <citrogx/render.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <vector>

namespace scenes {

namespace gx = citrogx;
namespace native = citrogx::native;
using namespace citrogx::hand;

// ---- Vectors and matrices ----

constexpr float kTurn = 6.2831853f;

struct V3 {
    float x{}, y{}, z{};
};
constexpr V3 operator+(V3 a, V3 b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
constexpr V3 operator-(V3 a, V3 b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
constexpr V3 operator*(V3 a, float f) {
    return {a.x * f, a.y * f, a.z * f};
}
constexpr float dot(V3 a, V3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
constexpr V3 cross(V3 a, V3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline V3 normal(V3 a) {
    const float size = std::sqrt(dot(a, a));
    return size > 0 ? a * (1 / size) : V3{0, 1, 0};
}
constexpr float blend(float a, float b, float part) {
    return a + (b - a) * part;
}
constexpr V3 blend(V3 a, V3 b, float part) {
    return a + (b - a) * part;
}
// Zero below from, one above to, smooth between them.
constexpr float step(float from, float to, float v) {
    const float t = std::clamp((v - from) / (to - from), 0.f, 1.f);
    return t * t * (3 - 2 * t);
}

using Matrix = gx::Matrix;
constexpr Matrix kUnit{{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}};
constexpr V3 apply(const Matrix& m, V3 p, float place = 1) {
    const auto row = [&](unsigned r) {
        return m.m[r][0] * p.x + m.m[r][1] * p.y + m.m[r][2] * p.z + m.m[r][3] * place;
    };
    return {row(0), row(1), row(2)};
}
constexpr Matrix operator*(const Matrix& a, const Matrix& b) {
    Matrix m{};
    for (unsigned r = 0; r < 3; ++r) {
        for (unsigned c = 0; c < 4; ++c) {
            m.m[r][c] = a.m[r][0] * b.m[0][c] + a.m[r][1] * b.m[1][c] + a.m[r][2] * b.m[2][c] +
                        (c == 3 ? a.m[r][3] : 0);
        }
    }
    return m;
}
constexpr Matrix moved(V3 to) {
    return {{{1, 0, 0, to.x}, {0, 1, 0, to.y}, {0, 0, 1, to.z}}};
}
constexpr Matrix sized(V3 by) {
    return {{{by.x, 0, 0, 0}, {0, by.y, 0, 0}, {0, 0, by.z, 0}}};
}
inline Matrix turnedY(float angle) {
    const float c = std::cos(angle), s = std::sin(angle);
    return {{{c, 0, s, 0}, {0, 1, 0, 0}, {-s, 0, c, 0}}};
}
inline Matrix turnedX(float angle) {
    const float c = std::cos(angle), s = std::sin(angle);
    return {{{1, 0, 0, 0}, {0, c, -s, 0}, {0, s, c, 0}}};
}
inline Matrix turnedZ(float angle) {
    const float c = std::cos(angle), s = std::sin(angle);
    return {{{c, -s, 0, 0}, {s, c, 0, 0}, {0, 0, 1, 0}}};
}

struct Camera {
    V3 eye, at;
    float angle{0.7f}; // Vertical view angle in radians.
    float nearest{0.5f}, farthest{400};
    gx::Slot slot{gx::Slot::Scene}; // The history for the picture between two steps.

    Matrix view() const {
        const V3 back = normal(eye - at), right = normal(cross({0, 1, 0}, back)),
                 up = cross(back, right);
        return {{{right.x, right.y, right.z, -dot(right, eye)},
                 {up.x, up.y, up.z, -dot(up, eye)},
                 {back.x, back.y, back.z, -dot(back, eye)}}};
    }
    // Depth is 1 at the near distance and 0 at the far distance.
    void use() const {
        const float f = 1 / std::tan(angle / 2), scale = nearest / (nearest - farthest);
        const float projection[4][4]{
            {f * 240 / 400, 0, 0, 0}, {0, f, 0, 0}, {0, 0, scale, scale * farthest}, {0, 0, -1, 0}};
        gx::camera(slot, view(), projection);
    }
};

// ---- Noise ----

inline float random(int x, int y, int seed = 0) {
    std::uint32_t n = std::uint32_t(x) * 374761393u + std::uint32_t(y) * 668265263u +
                      std::uint32_t(seed) * 2246822519u;
    n = (n ^ n >> 13) * 1274126177u;
    return float((n ^ n >> 16) & 0xFFFF) / 65535;
}
// Smooth noise from 0 to 1. It repeats after period units in both directions.
inline float noise(float x, float y, int period, int seed = 0) {
    const int i = int(std::floor(x)), j = int(std::floor(y));
    const auto wrap = [&](int v) { return ((v % period) + period) % period; };
    const float s = step(0, 1, x - float(i)), t = step(0, 1, y - float(j));
    const auto at = [&](int a, int b) { return random(wrap(i + a), wrap(j + b), seed); };
    return blend(blend(at(0, 0), at(1, 0), s), blend(at(0, 1), at(1, 1), s), t);
}
inline float cloudy(float u, float v, int period, int seed = 0) {
    float sum = 0, size = 0.5f;
    for (int n = 0; n < 4; ++n, period *= 2, size /= 2) {
        sum += size * noise(u * float(period), v * float(period), period, seed + n);
    }
    return sum / 0.9375f;
}

// Short strokes in rows. Each stroke has its own length and place.
inline float strokes(float u, float v, int columns, int rows, float thick, int seed) {
    const float y = v * float(rows);
    const int row = int(std::floor(y));
    const float x = u * float(columns) + 5 * random(row, 7, seed);
    const int cell = int(std::floor(x)), wrapped = ((cell % columns) + columns) % columns;
    const float along = std::fabs(x - float(cell) - 0.5f) * 2,
                away = std::fabs(y - float(row) - 0.5f) * 2;
    const float size = 0.35f + 0.6f * random(wrapped, row, seed + 1);
    return (1 - step(size - 0.2f, size, along)) * (1 - step(thick - 0.25f, thick, away));
}

// Write the data to memory for the GPU. It does not change after this, so the engine can copy it to VRAM.
inline void share(const void* data, std::size_t size) {
    GSPGPU_FlushDataCache(data, std::uint32_t(size));
    gx::fileLoaded(data, size);
}

// ---- Textures ----

using Color = V3; // Red, green and blue from 0 to 1.
constexpr Color rgb(std::uint32_t hex) {
    return {float(hex >> 16 & 255) / 255, float(hex >> 8 & 255) / 255, float(hex & 255) / 255};
}
constexpr std::uint8_t byteOf(float v) {
    return std::uint8_t(std::clamp(v, 0.f, 1.f) * 255 + 0.5f);
}
struct Texel {
    Color color;
    float alpha{1};
};

enum Wrap : std::uint8_t { Clamped, Repeated, Mirrored };

// Compute an RGBA8 texture and its smaller levels. paint(u, v) returns a Texel. v rises to the top.
// The record and the texels stay in one block of linear memory for the life of the program.
template <class F>
const native::Image* texture(unsigned widthLog2, unsigned heightLog2, Wrap wrap, F&& paint,
                             bool levels = true) {
    const unsigned width = 1u << widthLog2, height = 1u << heightLog2;
    const unsigned count = levels ? std::min(widthLog2, heightLog2) - 2 : 1;
    std::size_t texels = 0;
    for (unsigned l = 0; l < count; ++l) {
        texels += std::size_t(width >> l) * (height >> l);
    }
    auto* block = static_cast<std::uint8_t*>(linearMemAlign(native::kGpuAlign + texels * 4, 128));
    if (!block) {
        return nullptr;
    }
    std::vector<Texel> level(std::size_t(width) * height);
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            level[y * width + x] =
                paint((float(x) + 0.5f) / float(width), (float(y) + 0.5f) / float(height));
        }
    }
    std::uint8_t* out = block + native::kGpuAlign;
    for (unsigned l = 0; l < count; ++l) {
        const unsigned w = width >> l, h = height >> l;
        for (unsigned y = 0; y < h; ++y) {
            for (unsigned x = 0; x < w; ++x) {
                const Texel& t = level[y * w + x];
                std::uint8_t* p = out + native::texelIndex(x, h - 1 - y, w) * 4; // Top row first.
                p[0] = byteOf(t.alpha), p[1] = byteOf(t.color.z), p[2] = byteOf(t.color.y),
                p[3] = byteOf(t.color.x);
            }
        }
        out += std::size_t(w) * h * 4;
        for (unsigned y = 0; y < h / 2; ++y) { // Each smaller texel is the mean of four.
            for (unsigned x = 0; x < w / 2; ++x) {
                const Texel &a = level[2 * y * w + 2 * x], &b = level[2 * y * w + 2 * x + 1],
                            &c = level[(2 * y + 1) * w + 2 * x],
                            &d = level[(2 * y + 1) * w + 2 * x + 1];
                level[y * (w / 2) + x] = {(a.color + b.color + c.color + d.color) * 0.25f,
                                          (a.alpha + b.alpha + c.alpha + d.alpha) / 4};
            }
        }
    }
    auto* image = reinterpret_cast<native::Image*>(block);
    *image = {};
    image->format = native::PixelFormat::RGBA8;
    image->alpha = 2;
    image->width = std::uint16_t(width), image->height = std::uint16_t(height);
    image->wrapS = image->wrapT = wrap;
    image->widthLog2 = std::uint8_t(widthLog2), image->heightLog2 = std::uint8_t(heightLog2);
    image->dataSize = std::uint32_t(texels * 4);
    image->minFilter = count > 1 ? 5 : 1, image->magFilter = 1;
    image->flags = count > 1 ? native::ImageBlended : 0;
    image->maxLevel = std::uint8_t((count - 1) * 8);
    image->levels = std::uint8_t(count);
    image->data = native::kGpuAlign;
    share(block, native::kGpuAlign + texels * 4);
    return image;
}

// Up to 64 colors in one image. Each cell runs from the first color at the bottom to the second.
struct Swatch {
    std::uint32_t low, high;
};
inline const native::Image* paintBox(std::initializer_list<Swatch> colors) {
    const std::vector<Swatch> all(colors);
    return texture(
        6, 6, Clamped,
        [&](float u, float v) {
            const std::size_t n = std::size_t(v * 8) * 8 + std::size_t(u * 8);
            if (n >= all.size()) {
                return Texel{{1, 0, 1}};
            }
            const float part = std::clamp((v * 8 - std::floor(v * 8) - 0.2f) / 0.6f, 0.f, 1.f);
            return Texel{blend(rgb(all[n].low), rgb(all[n].high), part)};
        },
        false);
}

// The light ramps. Red holds the ramp of the sun along s, green the ramp of the lamp along t.
// One fetch reads both.
inline const native::Image* rampTexture(float edge = 0.40f, float soft = 0.05f) {
    return texture(
        6, 6, Clamped,
        [=](float s, float t) {
            return Texel{{0.86f * step(edge, edge + soft, s) + 0.14f * step(0.80f, 0.86f, s),
                          0.55f * step(0.16f, 0.22f, t) + 0.45f * step(0.46f, 0.52f, t), 0}};
        },
        false);
}

// ---- Shapes ----

// A lit corner of 32 bytes.
struct Point {
    static constexpr std::uint16_t kFlags =
        native::ShapeNormal | native::ShapeTexture0 | native::ShapeTexture0Float | native::ShapeColor;
    float x, y, z;
    std::int16_t normal[3], matrix;
    float s, t;
    std::uint8_t color[4];
};
static_assert(sizeof(Point) == 32);

class Mesh {
public:
    Matrix place = kUnit;     // Transform of the next shapes.
    float across = 1, up = 1; // Scale of their texture coordinates.
    float left{}, low{};      // Start of their texture coordinates.
    Color tint{1, 1, 1};      // Vertex color. The plain looks use it.

    // Use one of the 8 x 8 colors of a paint box. v follows its gradient.
    void swatch(unsigned number) {
        left = (float(number % 8) + 0.5f) / 8, across = 0;
        low = (float(number / 8) + 0.2f) / 8, up = 0.6f / 8;
    }

    unsigned point(V3 p, V3 n, float s, float t) {
        p = apply(place, p);
        n = normal(turned(n));
        const auto fixed = [](float v) { return std::int16_t(std::lround(v * native::kNormalOne)); };
        points_.push_back({p.x,
                           p.y,
                           p.z,
                           {fixed(n.x), fixed(n.y), fixed(n.z)},
                           0,
                           left + s * across,
                           low + t * up,
                           {byteOf(tint.x), byteOf(tint.y), byteOf(tint.z), 255}});
        return unsigned(points_.size()) - 1;
    }
    // Front faces turn clockwise.
    void triangle(unsigned a, unsigned b, unsigned c) {
        for (const unsigned i : {a, b, c}) {
            indices_.push_back(std::uint16_t(i));
        }
    }
    // Four corners in counterclockwise order from the outside.
    void quad(V3 a, V3 b, V3 c, V3 d) {
        const V3 n = scenes::normal(cross(b - a, d - a));
        const unsigned first = point(a, n, 0, 0);
        point(b, n, 1, 0), point(c, n, 1, 1), point(d, n, 0, 1);
        triangle(first, first + 2, first + 1), triangle(first, first + 3, first + 2);
    }
    void box(V3 low, V3 high) {
        const V3 a = low, b = high;
        quad({a.x, a.y, b.z}, {b.x, a.y, b.z}, {b.x, b.y, b.z}, {a.x, b.y, b.z});
        quad({b.x, a.y, a.z}, {a.x, a.y, a.z}, {a.x, b.y, a.z}, {b.x, b.y, a.z});
        quad({b.x, a.y, b.z}, {b.x, a.y, a.z}, {b.x, b.y, a.z}, {b.x, b.y, b.z});
        quad({a.x, a.y, a.z}, {a.x, a.y, b.z}, {a.x, b.y, b.z}, {a.x, b.y, a.z});
        quad({a.x, b.y, b.z}, {b.x, b.y, b.z}, {b.x, b.y, a.z}, {a.x, b.y, a.z});
        quad({a.x, a.y, a.z}, {b.x, a.y, a.z}, {b.x, a.y, b.z}, {a.x, a.y, b.z});
    }
    // A sheet from f(u, v). The normal is cross(du, dv). Neighbor cells share their corners.
    template <class F> void sheet(unsigned columns, unsigned rows, F&& f) {
        const unsigned first = unsigned(points_.size());
        constexpr float e = 1.f / 512;
        for (unsigned j = 0; j <= rows; ++j) {
            for (unsigned i = 0; i <= columns; ++i) {
                const float u = float(i) / float(columns), v = float(j) / float(rows);
                V3 across_ = f(u + e, v) - f(u - e, v), up_ = f(u, v + e) - f(u, v - e);
                if (dot(across_, across_) < 1e-12f) { // A pole. Use the ring beside it.
                    const float inside = v < 0.5f ? v + 4 * e : v - 4 * e;
                    across_ = f(u + e, inside) - f(u - e, inside);
                }
                point(f(u, v), cross(across_, up_), u, v);
            }
        }
        for (unsigned j = 0; j < rows; ++j) {
            for (unsigned i = 0; i < columns; ++i) {
                const unsigned a = first + j * (columns + 1) + i, b = a + 1, c = b + columns + 1,
                               d = c - 1;
                triangle(a, c, b), triangle(a, d, c);
            }
        }
    }
    void ball(V3 center, V3 radius, unsigned sides = 20, unsigned rows = 12) {
        sheet(sides, rows, [&](float u, float v) {
            const float a = u * kTurn, b = (v - 0.5f) * kTurn / 2;
            return center + V3{radius.x * std::cos(b) * std::sin(a), radius.y * std::sin(b),
                               radius.z * std::cos(b) * std::cos(a)};
        });
    }
    // Turn a profile of (radius, height) around the Y axis, from the bottom to the top.
    // Each segment gets its own corners, so that the edges between segments stay sharp.
    struct Ring {
        float radius, height;
    };
    void lathe(std::initializer_list<Ring> profile, unsigned sides = 24, unsigned rows = 1) {
        const Ring* r = profile.begin();
        for (std::size_t n = 0; n + 1 < profile.size(); ++n) {
            sheet(sides, rows, [&](float u, float v) {
                const float a = u * kTurn, radius = blend(r[n].radius, r[n + 1].radius, v);
                return V3{radius * std::sin(a), blend(r[n].height, r[n + 1].height, v),
                          radius * std::cos(a)};
            });
        }
    }
    // The same with one smooth curve through the profile.
    void turnedCurve(std::initializer_list<Ring> profile, unsigned sides = 24, unsigned rows = 16) {
        const std::vector<Ring> r(profile);
        const auto at = [&](int i) { return r[std::size_t(std::clamp(i, 0, int(r.size()) - 1))]; };
        const auto curve = [](float a, float b, float c, float d, float t) {
            return b + 0.5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
        };
        sheet(sides, rows, [&](float u, float v) {
            const float place = std::clamp(v, 0.f, 1.f) * float(r.size() - 1), a = u * kTurn;
            const int i = std::min(int(place), int(r.size()) - 2);
            const float t = place - float(i);
            const Ring p = at(i - 1), q = at(i), s = at(i + 1), w = at(i + 2);
            const float radius = std::max(curve(p.radius, q.radius, s.radius, w.radius, t), 0.f);
            return V3{radius * std::sin(a), curve(p.height, q.height, s.height, w.height, t),
                      radius * std::cos(a)};
        });
    }
    // A round tube along a path. radius(v) gives its size from 0 at the start to 1 at the end.
    template <class P, class R>
    void tube(P&& path, R&& radius, unsigned sides = 10, unsigned rows = 10) {
        sheet(sides, rows, [&](float u, float v) {
            const V3 way = normal(path(v + 0.01f) - path(v - 0.01f));
            const V3 side = normal(cross(std::fabs(way.y) > 0.9f ? V3{0, 0, 1} : V3{0, 1, 0}, way)),
                     front = cross(way, side);
            const float a = u * kTurn;
            return path(v) + (side * std::cos(a) + front * std::sin(a)) * radius(v);
        });
    }

    // Move the shape to linear memory. Call once after the last shape.
    bool finish() {
        const std::size_t bytes = points_.size() * sizeof(Point), more = indices_.size() * 2;
        auto* block = static_cast<std::uint8_t*>(linearMemAlign(bytes + more, 128));
        if (!block || points_.size() > 65536) {
            return false;
        }
        std::memcpy(block, points_.data(), bytes);
        std::memcpy(block + bytes, indices_.data(), more);
        share(block, bytes + more);
        vertices = reinterpret_cast<const Point*>(block);
        corners = reinterpret_cast<const std::uint16_t*>(block + bytes);
        cornerCount = unsigned(indices_.size()), pointCount = unsigned(points_.size());
        points_ = {}, indices_ = {};
        return true;
    }
    void draw(const gx::Surface* surface, const gx::Pose* pose) const {
        if (cornerCount) {
            gx::batch(surface, pose, vertices, corners, cornerCount);
        }
    }

    const Point* vertices{};
    const std::uint16_t* corners{};
    unsigned cornerCount{}, pointCount{};

private:
    // The inverse transpose of the transform, without its size.
    V3 turned(V3 n) const {
        const auto row = [&](unsigned r) { return V3{place.m[r][0], place.m[r][1], place.m[r][2]}; };
        const V3 a = row(0), b = row(1), c = row(2);
        const V3 r{dot(cross(b, c), n), dot(cross(c, a), n), dot(cross(a, b), n)};
        return dot(cross(a, b), c) < 0 ? r * -1.f : r;
    }

    std::vector<Point> points_;
    std::vector<std::uint16_t> indices_;
};

// Keep a pose with one matrix until the GPU completes the step.
inline const gx::Pose* poseOf(const Matrix& now, const Matrix* before = nullptr) {
    auto* m = gx::keep<Matrix>(2);
    auto* p = gx::keep<gx::Pose>();
    if (!m || !p) {
        return nullptr;
    }
    m[0] = now, m[1] = before ? *before : now;
    *p = {};
    p->now = &m[0], p->before = before ? &m[1] : nullptr;
    p->count = 1;
    return p;
}

// ---- Materials ----

// The light becomes a coordinate. Red of the ramp selects the sun side, green the lamp side.
inline constexpr native::Look kToon = [] {
    native::Look l = look({
        // The light of the lamp. Keep it for stage 2.
        {times(greenOf(Image0), Fixed), keep(Fixed), K1},
        // Shade C0 or sun K0. Alpha is the light above white.
        {mix(Raster, Fixed, redOf(Image0)), times(redOf(Image0), Fixed), K0},
        {timesAdd(Before, Image1, Kept), keep(Before)},
    });
    l = keeping(l, 0);
    l = from(l, 0, native::Generator::Light);
    return fogged(raster(l, C0, C0));
}();

// An image without light, with fog.
inline constexpr native::Look kFlatImage =
    fogged(look({{times(Image0, Raster), times(Image0, Raster)}}));
// Vertex color only.
inline constexpr native::Look kPlain = look({{keep(Raster), keep(Raster)}});

// The light of one scene. All lit surfaces share it.
struct Air {
    gx::Light sun{{0, 1000, 0}, {1, 0, 0, 1}, 0}; // Red: the first ramp.
    gx::Light lamp{{0, 0, 0}, {0, 1, 0, 1}, 0};   // Green: the second ramp.
    bool lampOn{};
    Color shade{0.4f, 0.4f, 0.6f}, light{1, 1, 1}; // The two sides of the ramp.
    Color lampColor{1, 0.7f, 0.3f};
    float beyond{}; // Light above white, 0 to 1.
    Color fog{};
    float fogStart{}, fogEnd{};
    const native::Look* look = &kToon; // Replace it to show one stage of the material.
};

inline void put(std::int16_t (&to)[4], Color c, float a = 1) {
    to[0] = byteOf(c.x), to[1] = byteOf(c.y), to[2] = byteOf(c.z), to[3] = byteOf(a);
}
inline void put(std::uint8_t (&to)[4], Color c, float a = 1) {
    to[0] = byteOf(c.x), to[1] = byteOf(c.y), to[2] = byteOf(c.z), to[3] = byteOf(a);
}

inline gx::Surface toon(const Air& air, const native::Image* ramp, const native::Image* image,
                        native::Cull cull = native::Cull::Back) {
    // Write the alpha too. post() reads the light above white there.
    gx::Surface s = surface(*air.look, pixels(Opaque, Opaque, DepthWritten, cull));
    s.image[0] = ramp, s.image[1] = image;
    s.light[0] = &air.sun, s.light[1] = air.lampOn ? &air.lamp : nullptr;
    s.channel[0] =
        native::ChannelLit | native::ChannelLight0 | (air.lampOn ? native::ChannelLight0 << 1 : 0);
    put(s.colors.material, {1, 1, 1});
    put(s.colors.color[0], air.shade);
    put(s.colors.konst[0], air.light, air.beyond);
    put(s.colors.konst[1], air.lampColor, 0);
    put(s.colors.fog, air.fog);
    s.fogStart = air.fogStart, s.fogEnd = air.fogEnd;
    return s;
}

// Set the full screen and the camera. Call first in each scene.
inline void begin(const Camera& camera, std::uint32_t clear) {
    gx::viewport(0, 0, 400, 240);
    gx::scissor(0, 0, 400, 240);
    camera.use();
    gx::clearColor(clear);
}

} // namespace scenes

#endif // CITROGX_SCENES_KIT_HPP
