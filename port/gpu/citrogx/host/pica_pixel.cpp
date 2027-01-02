// Clipping, rasterization, textures, combiners and pixel tests.
#include "pica_parts.hpp"

namespace pica {

// ---- Clipping and setup ----

struct Gpu::Corner {
    float x, y, z, inverse; // Samples, samples, depth before the map, 1 / w
    float slot[Slots];      // Attributes divided by w. The color goes from 0 to 255.
};

// More than the noise of a float, less than a step of a color.
static constexpr float kNoise = 1.f / 512;

void Gpu::triangle(const Vertex& a, const Vertex& b, const Vertex& c) {
    ++counters_.triangles;
    if (onTriangle) {
        const Vertex all[3]{a, b, c};
        onTriangle(all);
    }
    std::array<Vertex, 12> in, out;
    unsigned count = 3;
    in[0] = a, in[1] = b, in[2] = c;
    const auto clip = [&](auto&& distance) {
        unsigned made = 0;
        for (unsigned i = 0; i < count; ++i) {
            const Vertex &from = in[i], &to = in[(i + 1) % count];
            const float d0 = distance(from.slot), d1 = distance(to.slot);
            if (d0 >= 0) {
                out[made++] = from;
            }
            if ((d0 >= 0) != (d1 >= 0)) {
                const float t = d0 / (d0 - d1);
                Vertex& v = out[made++];
                for (unsigned s = 0; s < Slots; ++s) {
                    v.slot[s] = from.slot[s] + (to.slot[s] - from.slot[s]) * t;
                }
            }
        }
        std::copy(out.begin(), out.begin() + made, in.begin());
        count = made;
        return count >= 3;
    };
    bool visible = clip([](const float* p) { return p[3] - 1e-7f; }) &&
                   clip([](const float* p) { return p[3] - p[0]; }) &&
                   clip([](const float* p) { return p[3] + p[0]; }) &&
                   clip([](const float* p) { return p[3] - p[1]; }) &&
                   clip([](const float* p) { return p[3] + p[1]; }) &&
                   clip([](const float* p) { return -p[2]; }) &&
                   clip([](const float* p) { return p[2] + p[3]; });
    if (visible && registers_[ClipEnable] & 1) {
        float plane[4];
        for (unsigned i = 0; i < 4; ++i) {
            plane[i] = float24(registers_[ClipPlane + i]);
        }
        visible = clip([&](const float* p) {
            return plane[0] * p[0] + plane[1] * p[1] + plane[2] * p[2] + plane[3] * p[3];
        });
    }
    if (!visible) {
        ++counters_.clipped;
        return;
    }

    const float scale = float(targetScale());
    const float halfWidth = float24(registers_[ViewportHalfWidth]),
                halfHeight = float24(registers_[ViewportHalfHeight]);
    const float left = float(signExtend(registers_[ViewportOrigin] & 1023, 10)),
                low = float(signExtend(registers_[ViewportOrigin] >> 16 & 1023, 10));
    std::array<Corner, 12> corner;
    for (unsigned i = 0; i < count; ++i) {
        const float* p = in[i].slot;
        Corner& k = corner[i];
        k.inverse = 1 / p[3];
        k.x = ((p[0] * k.inverse + 1) * halfWidth + left) * scale;
        k.y = ((p[1] * k.inverse + 1) * halfHeight + low) * scale;
        k.z = p[2] * k.inverse;
        for (unsigned s = 0; s < Slots; ++s) {
            k.slot[s] = p[s] * k.inverse;
        }
        // The chip cuts the color of a corner to 8 bits before it mixes the corners.
        for (unsigned s = Primary; s < Primary + 4; ++s) {
            k.slot[s] = std::floor(p[s] * 255 + kNoise) * k.inverse;
        }
    }
    for (unsigned i = 2; i < count; ++i) {
        raster(corner[0], corner[i - 1], corner[i]);
    }
}

// ---- Rasteriser ----

struct Gpu::Target {
    u32 color, depth, width, height; // Pixels
    unsigned format, depthFormat, bytes, depthBytes;
};
struct Gpu::Texture {
    u32 address, width, height;
    unsigned format, bits, wrapS, wrapT, least, most;
    bool on, projected, smoothNear, smoothFar, smoothLevels;
    float bias;
    Color border;
};

void Gpu::raster(const Corner& a, const Corner& b0, const Corner& c0) {
    const auto fixed = [](float v) { return std::int64_t(std::lround(double(v) * 16)); };
    const auto area = [](std::int64_t ax, std::int64_t ay, std::int64_t bx, std::int64_t by,
                         std::int64_t cx,
                         std::int64_t cy) { return (bx - ax) * (cy - ay) - (cx - ax) * (by - ay); };
    const Corner *b = &b0, *c = &c0;
    std::int64_t x[3]{fixed(a.x), fixed(b->x), fixed(c->x)}, y[3]{fixed(a.y), fixed(b->y), fixed(c->y)};
    std::int64_t whole = area(x[0], y[0], x[1], y[1], x[2], y[2]);
    const unsigned cull = registers_[CullMode] & 3; // 1 keeps clockwise faces, 2 the others.
    if (!whole || (cull == 1 && whole > 0) || (cull == 2 && whole < 0)) {
        ++counters_.culled;
        return;
    }
    if (whole < 0) {
        std::swap(b, c), std::swap(x[1], x[2]), std::swap(y[1], y[2]);
        whole = -whole;
    }

    Target t;
    const u32 size = registers_[TargetSize];
    t.color = registers_[ColorAddress] << 3, t.depth = registers_[DepthAddress] << 3;
    t.width = size & 0x7FF, t.height = (size >> 12 & 0x3FF) + 1;
    t.format = std::min(registers_[ColorFormat] >> 16 & 7, 4u);
    t.depthFormat = registers_[DepthFormat] & 3;
    t.bytes = kTargetBytes[t.format];
    t.depthBytes = t.depthFormat == 0 ? 2 : t.depthFormat == 2 ? 3 : 4;
    if (registers_[Block32] & 1) {
        lacks("render targets in 32 x 32 blocks");
    }
    const unsigned fogMode = registers_[CombinerUpdate] & 7, pixels = registers_[PixelMask] >> 8 & 3;
    if (fogMode == 7 || registers_[ColorOperation] & 3) {
        lacks("gas or shadow output");
    }
    if (fogMode == 1) {
        lacks("linear fog");
    }
    if (registers_[FlatColor] & 1) {
        lacks("one color for each triangle");
    }
    if (pixels == 1 || pixels == 2) {
        lacks("a draw on a part of the pixels");
    }

    const int scale = int(targetScale());
    int low[2]{0, 0}, high[2]{int(t.width) * scale - 1, int(t.height) * scale - 1};
    int hole[4]{0, 0, -1, -1};
    const unsigned mode = registers_[ScissorMode] & 3;
    if (mode) {
        const u32 from = registers_[ScissorStart], to = registers_[ScissorEnd];
        const int box[4]{int(from & 1023) * scale, int(from >> 16 & 1023) * scale,
                         (int(to & 1023) + 1) * scale - 1, (int(to >> 16 & 1023) + 1) * scale - 1};
        if (mode == 3) {
            low[0] = std::max(low[0], box[0]), low[1] = std::max(low[1], box[1]);
            high[0] = std::min(high[0], box[2]), high[1] = std::min(high[1], box[3]);
        } else {
            std::copy(box, box + 4, hole);
        }
    }
    const auto [xLow, xHigh] = std::minmax({x[0], x[1], x[2]});
    const auto [yLow, yHigh] = std::minmax({y[0], y[1], y[2]});
    low[0] = std::max(low[0], int((xLow - 8 + 15) >> 4)),
    high[0] = std::min(high[0], int((xHigh - 8) >> 4));
    low[1] = std::max(low[1], int((yLow - 8 + 15) >> 4)),
    high[1] = std::min(high[1], int((yHigh - 8) >> 4));
    if (low[0] > high[0] || low[1] > high[1]) {
        return;
    }

    // Include the left and lower edges only.
    const auto edge = [&](unsigned i, unsigned j) {
        const std::int64_t dx = x[j] - x[i], dy = y[j] - y[i];
        return dy < 0 || (!dy && dx > 0) ? 0 : 1;
    };
    const std::int64_t bias[3]{edge(1, 2), edge(2, 0), edge(0, 1)};

    Texture units[3];
    for (unsigned u = 0; u < 3; ++u) {
        units[u] = texture(u);
    }
    const float inverse[3]{a.inverse, b->inverse, c->inverse};
    const float* slots[3]{a.slot, b->slot, c->slot};
    const float share = 1 / float(whole);
    const float depthScale = float24(registers_[DepthScale]),
                depthOffset = float24(registers_[DepthOffset]);
    const bool plain = registers_[DepthMode] & 1;
    const float z[3]{a.z, b->z, c->z};

    // Weights change linearly over the screen: the change for one sample in x and in y.
    const double dwx[3]{double(y[1] - y[2]) * 16 * share, double(y[2] - y[0]) * 16 * share,
                        double(y[0] - y[1]) * 16 * share};
    const double dwy[3]{double(x[2] - x[1]) * 16 * share, double(x[0] - x[2]) * 16 * share,
                        double(x[1] - x[0]) * 16 * share};
    const auto at = [&](unsigned slot, const float (&w)[3]) {
        return slots[0][slot] * w[0] + slots[1][slot] * w[1] + slots[2][slot] * w[2];
    };
    static constexpr unsigned kUv[3]{Texture0, Texture1, Texture2};

    // The chip finds one level for a block of 2 x 2 pixels: the largest change of a coordinate, in
    // texels, from the first pixel to the next pixel in x or y. It does not use the length of the
    // change. Twelve frames of a console agree with this rule.
    const auto level = [&](unsigned u, const float (&w)[3], int px, int py) {
        const auto place = [&](int x, int y) {
            double s = 0, r = 0, divide = 0;
            for (unsigned i = 0; i < 3; ++i) {
                const double part = w[i] + (x - px) * dwx[i] + (y - py) * dwy[i];
                s += part * slots[i][kUv[u]], r += part * slots[i][kUv[u] + 1];
                divide += part * (units[u].projected ? slots[i][Texture0W] : inverse[i]);
            }
            return std::array{s / divide * units[u].width, r / divide * units[u].height};
        };
        const int x = px - px % (2 * scale), y = py - py % (2 * scale);
        const auto first = place(x, y), nextX = place(x + scale, y), nextY = place(x, y + scale);
        double most = 0;
        for (unsigned k = 0; k < 2; ++k) {
            most = std::max({most, std::abs(nextX[k] - first[k]), std::abs(nextY[k] - first[k])});
        }
        return most > 0 ? float(std::log2(most)) : -20.f;
    };

    for (int py = low[1]; py <= high[1]; ++py) {
        for (int px = low[0]; px <= high[0]; ++px) {
            if (px >= hole[0] && px <= hole[2] && py >= hole[1] && py <= hole[3]) {
                continue;
            }
            const std::int64_t cx = std::int64_t(px) * 16 + 8, cy = std::int64_t(py) * 16 + 8;
            const std::int64_t e0 = area(x[1], y[1], x[2], y[2], cx, cy),
                               e1 = area(x[2], y[2], x[0], y[0], cx, cy),
                               e2 = area(x[0], y[0], x[1], y[1], cx, cy);
            if (e0 < bias[0] || e1 < bias[1] || e2 < bias[2]) {
                continue;
            }
            const float w[3]{float(e0) * share, float(e1) * share, float(e2) * share};
            const float over = inverse[0] * w[0] + inverse[1] * w[1] + inverse[2] * w[2],
                        back = 1 / over;
            Fragment f{};
            f.draw = counters_.draws - 1;
            f.x = px, f.y = py;
            f.depth = (z[0] * w[0] + z[1] * w[1] + z[2] * w[2]) * depthScale + depthOffset;
            if (!plain) {
                f.depth *= back;
            }
            f.depth = std::clamp(f.depth, 0.f, 1.f);
            u8* primary = &f.primary.r;
            for (unsigned k = 0; k < 4; ++k) {
                primary[k] = byte(int(at(Primary + k, w) * back + kNoise));
            }
            float uv[3][2]{}, levels[3]{};
            for (unsigned u = 0; u < 3; ++u) {
                if (!units[u].on) {
                    continue;
                }
                const float s = at(kUv[u], w), r = at(kUv[u] + 1, w);
                float divide = over;
                if (units[u].projected) {
                    divide = at(Texture0W, w);
                }
                uv[u][0] = s / divide, uv[u][1] = r / divide;
                if (units[u].most || units[u].smoothNear != units[u].smoothFar) {
                    levels[u] = level(u, w, px, py);
                }
            }
            fragment(t, f, units, uv, levels);
        }
    }
}

// ---- Textures ----

Gpu::Texture Gpu::texture(unsigned unit) {
    static constexpr unsigned kFirst[3]{0x081, 0x091, 0x099}, kType[3]{0x08E, 0x096, 0x09E};
    const unsigned r = kFirst[unit];
    const u32 how = registers_[r + 2], levels = registers_[r + 3];
    Texture t{};
    t.on = registers_[TextureUnits] >> unit & 1;
    t.width = registers_[r + 1] >> 16 & 0x7FF, t.height = registers_[r + 1] & 0x7FF;
    t.address = registers_[r + 4] << 3;
    t.format = registers_[kType[unit]] & 15;
    t.bits = bitsPerPixel(t.format);
    t.wrapS = how >> 12 & 7, t.wrapT = how >> 8 & 7;
    t.smoothNear = how >> 1 & 1, t.smoothFar = how >> 2 & 1, t.smoothLevels = how >> 24 & 1;
    const unsigned kind = unit ? 0 : how >> 28 & 7;
    t.projected = kind == 3;
    if (t.on && kind && kind != 3) {
        lacks("a cube or shadow texture");
    }
    t.bias = float(signExtend(levels & 0x1FFF, 13)) / 256;
    t.most = levels >> 16 & 15, t.least = levels >> 24 & 15;
    const u32 border = registers_[r];
    t.border = {u8(border), u8(border >> 8), u8(border >> 16), u8(border >> 24)};
    return t;
}

// Compare the images of this draw with what the caches of a console can hold.
void Gpu::checkImages() {
    for (unsigned u = 0; u < 3; ++u) {
        const Texture t = texture(u);
        if (!t.on) {
            continue;
        }
        if (t.address % 128) {
            breaks("The address of a texture is not a multiple of 128.");
        }
        if (!noTexels_ && (t.address != shown_[u].address || t.format != shown_[u].format)) {
            breaks("A unit got a new image, and the texture cache was not empty.");
        }
        shown_[u] = {t.address, t.format};
        const u32 size = t.width * t.height * t.bits / 8;
        for (const Change& c : changes_) {
            if (c.address >= t.address + size || t.address >= c.address + c.size) {
                continue;
            }
            if (!c.flushed) {
                breaks("A draw read a target before the flush of its pixels.");
            }
            if (!c.forgotten) {
                breaks("The memory of an image changed, and the texture cache was not empty.");
            }
        }
    }
    noTexels_ = false;
    const auto done = [](const Change& c) { return c.flushed && c.forgotten; };
    changes_.erase(std::remove_if(changes_.begin(), changes_.end(), done), changes_.end());

    const u32 size = registers_[TargetSize], pixels = (size & 0x7FF) * ((size >> 12 & 0x3FF) + 1),
              mask = registers_[DepthColorMask];
    if (mask >> 8 & 15 && registers_[ColorWrite]) {
        const unsigned format = std::min(registers_[ColorFormat] >> 16 & 7, 4u);
        changed(registers_[ColorAddress] << 3, pixels * kTargetBytes[format], false);
    }
    if ((mask >> 12 & 1 || registers_[StencilTest] & 1) && registers_[DepthWrite]) {
        changed(registers_[DepthAddress] << 3, pixels * 4, false);
    }
}

Color Gpu::texel(const Texture& t, unsigned level, int x, int y, unsigned fine) const {
    // With fine set, x and y count samples of a picture that the GPU drew.
    const int width = int(std::max(1u, t.width >> level) * fine),
              height = int(std::max(1u, t.height >> level) * fine);
    const auto wrap = [](unsigned mode, int v, int size, bool& outside) {
        switch (mode) {
        case 0:
            return std::clamp(v, 0, size - 1);
        case 1:
            outside |= v < 0 || v >= size;
            return std::clamp(v, 0, size - 1);
        case 2:
            return ((v % size) + size) % size;
        default:
            v = ((v % (2 * size)) + 2 * size) % (2 * size);
            return v < size ? v : 2 * size - 1 - v;
        }
    };
    bool outside = false;
    x = wrap(t.wrapS, x, width, outside), y = wrap(t.wrapT, y, height, outside);
    if (outside) {
        return t.border;
    }
    y = height - 1 - y; // The first row in memory is the top row.
    unsigned plane = 0;
    if (fine > 1) {
        plane = unsigned(y) % fine * fine + unsigned(x) % fine;
        x /= int(fine), y /= int(fine);
    }
    u32 address = t.address;
    for (unsigned l = 0; l < level; ++l) {
        address += (t.width >> l) * (t.height >> l) * t.bits / 8;
    }
    const u32 across = std::max(8u, t.width >> level);
    if (t.format >= 12) { // ETC1 stores four 4 x 4 blocks for each tile.
        const u32 tile = u32(y >> 3) * (across >> 3) + u32(x >> 3),
                  block = u32(y >> 2 & 1) * 2 + u32(x >> 2 & 1), bytes = t.format == 13 ? 16 : 8;
        u8 data[16];
        memory_.load(0, address + (tile * 4 + block) * bytes, data, bytes);
        const unsigned bx = unsigned(x) & 3, by = unsigned(y) & 3;
        Color c = etc(data + bytes - 8, bx, by);
        if (bytes == 16) {
            const unsigned n = bx * 4 + by;
            c.a = wide(data[n / 2] >> 4 * (n & 1) & 15, 4);
        }
        return c;
    }
    const u32 n = tiledPixel(u32(x), u32(y), across);
    u8 data[4];
    if (t.bits == 4) {
        memory_.load(plane, address + n / 2, data, 1);
        const u8 v = wide(data[0] >> 4 * (n & 1) & 15, 4);
        return t.format == 10 ? Color{v, v, v, 255} : Color{0, 0, 0, v};
    }
    memory_.load(plane, address + n * t.bits / 8, data, t.bits / 8);
    return unpack(t.format, data);
}

Color Gpu::sample(const Texture& t, float u, float v, float level) const {
    if (!t.width || !t.height || !t.bits) {
        return {0, 0, 0, 255};
    }
    const unsigned fine = memory_.scale() > 1 && t.bits >= 8 && t.format < 12 &&
                                  memory_.fine(t.address + t.width * t.bits)
                              ? memory_.scale()
                              : 1;
    level += t.bias + levelBias;
    const bool shrinks = level > 0;
    level = std::clamp(level, float(t.least), float(t.most));
    const bool smooth = shrinks ? t.smoothFar : t.smoothNear;
    // The chip counts the texels of a level with 16 bits. An image that repeats after that becomes a streak.
    const float last = 32768.f * float(fine) - 1;
    const auto counted = [last](float p) { return std::clamp(p, -last - 1, last); };
    const auto one = [&](unsigned l) -> std::array<int, 4> {
        const float width = float(std::max(1u, t.width >> l) * fine),
                    height = float(std::max(1u, t.height >> l) * fine);
        if (!smooth) {
            const Color c = texel(t, l, int(std::floor(counted(u * width))),
                                  int(std::floor(counted(v * height))), fine);
            return {c.r, c.g, c.b, c.a};
        }
        // Take the noise of the coordinates away. On a console, the middle of two texels is exact.
        const auto place = [&](float p) { return counted(std::floor(p * 1024 + 0.5f) / 1024 - 0.5f); };
        const float x = place(u * width), y = place(v * height);
        const float fx = std::floor(x), fy = std::floor(y);
        const int ix = int(fx), iy = int(fy), partX = int((x - fx) * 64), partY = int((y - fy) * 64);
        const Color c[4]{texel(t, l, ix, iy, fine), texel(t, l, ix + 1, iy, fine),
                         texel(t, l, ix, iy + 1, fine), texel(t, l, ix + 1, iy + 1, fine)};
        std::array<int, 4> sum;
        for (unsigned k = 0; k < 4; ++k) {
            const auto part = [&](const Color& q) { return int((&q.r)[k]); };
            sum[k] = filter(part(c[0]), part(c[1]), part(c[2]), part(c[3]), partX, partY);
        }
        return sum;
    };
    std::array<int, 4> r;
    if (t.smoothLevels && t.most) {
        const unsigned l = unsigned(level);
        // The weights of the two levels are 63 parts of 64: a mix is darker than its levels.
        const int part = int((level - float(l)) * 64);
        r = one(l);
        if (part) {
            const auto next = one(std::min(l + 1, t.most));
            for (unsigned k = 0; k < 4; ++k) {
                r[k] = (r[k] * (63 - part) + next[k] * part + 32) >> 6;
            }
        }
    } else {
        r = one(unsigned(level + 0.5f));
    }
    return {u8(r[0]), u8(r[1]), u8(r[2]), u8(r[3])};
}

// ---- Combiners ----

void Gpu::combine(Fragment& f) const {
    Color previous{0, 0, 0, 0}, buffer{0, 0, 0, 0};
    const auto color = [](u32 v) { return Color{u8(v), u8(v >> 8), u8(v >> 16), u8(v >> 24)}; };
    Color following = color(registers_[CombinerBuffer]);
    const u32 update = registers_[CombinerUpdate];
    for (unsigned s = 0; s < 6; ++s) {
        const u32 *r = &registers_[kStage[s]], source = r[0], operand = r[1], function = r[2],
                  scale = r[4];
        const Color constant = color(r[3]);
        const auto input = [&](unsigned n) {
            switch (n) {
            case 0:
                return f.primary;
            case 1:
            case 2:
                return Color{0, 0, 0, 255};
            case 3:
            case 4:
            case 5:
                return f.texel[n - 3];
            case 13:
                return buffer;
            case 14:
                return constant;
            case 15:
                return previous;
            default:
                return Color{0, 0, 0, 0};
            }
        };
        // Stage 0 has no stage before it. It reads its third operand in that place.
        const auto read = [&](unsigned half, unsigned i) {
            const unsigned n = source >> (half + 4 * i) & 15;
            return input(s || n != 15 ? n : source >> (half + 8) & 15);
        };
        int rgb[3][3], alpha[3];
        for (unsigned i = 0; i < 3; ++i) {
            const Color c = read(0, i), d = read(16, i);
            const unsigned o = operand >> 4 * i & 15, p = operand >> (12 + 4 * i) & 7;
            const int part[4]{c.a, c.r, c.g, c.b};
            const unsigned one = o >= 12 ? 3 : o >= 8 ? 2 : o >= 4 ? 1 : 0;
            for (unsigned k = 0; k < 3; ++k) {
                const int v = o < 2 ? (&c.r)[k] : part[one];
                rgb[i][k] = o & 1 ? 255 - v : v;
            }
            const int part2[4]{d.a, d.r, d.g, d.b}, v = part2[p >> 1];
            alpha[i] = p & 1 ? 255 - v : v;
        }
        // After stage 0, a color sum of three operands can read two of them from outside the combiners.
        // With three, the GPU reads the previous stage in the place of the last one.
        const unsigned op = function & 15, alphaOp = function >> 16 & 15;
        const auto outside = [&](unsigned i) { return (source >> 4 * i & 15) < 7; };
        if (s && (op == 4 || op == 8 || op == 9) && outside(0) && outside(1) && outside(2)) {
            for (unsigned k = 0; k < 3; ++k) {
                const int v = (&previous.r)[k];
                rgb[2][k] = operand >> 8 & 1 ? 255 - v : v;
            }
        }
        const auto work = [&](unsigned op, int a, int b, int c) {
            switch (op) {
            case 0:
                return a;
            case 1:
                return product(a, b);
            case 2:
                return std::min(a + b, 255);
            case 3:
                return std::clamp(a + b - 128, 0, 255);
            case 4:
                return interpolate(a, b, c);
            case 5:
                return std::max(a - b, 0);
            case 8:
                return std::min(product(a, b) + c, 255);
            case 9:
                return product(std::min(a + b, 255), c);
            default:
                return 0;
            }
        };
        Color out;
        int dot = 0;
        if (op == 6 || op == 7) {
            for (unsigned k = 0; k < 3; ++k) {
                dot += (rgb[0][k] * 2 - 255) * (rgb[1][k] * 2 - 255);
            }
            dot = std::clamp((dot + 128) / 256, 0, 255);
        }
        for (unsigned k = 0; k < 3; ++k) {
            const int v = op == 6 || op == 7 ? dot : work(op, rgb[0][k], rgb[1][k], rgb[2][k]);
            (&out.r)[k] = byte(v << (scale & 3));
        }
        const int v = op == 7 ? dot : work(alphaOp, alpha[0], alpha[1], alpha[2]);
        out.a = byte(v << (scale >> 16 & 3));
        previous = f.stage[s] = out;
        buffer = following;
        if (s < 4) {
            if (update >> (8 + s) & 1) {
                following.r = out.r, following.g = out.g, following.b = out.b;
            }
            if (update >> (12 + s) & 1) {
                following.a = out.a;
            }
        }
    }
    f.result = previous;
}

// ---- Pixel operations ----

namespace {

u8 stencilAfter(unsigned action, u8 value, u8 reference) {
    switch (action & 7) {
    case 1:
        return 0;
    case 2:
        return reference;
    case 3:
        return value < 255 ? u8(value + 1) : value;
    case 4:
        return value ? u8(value - 1) : value;
    case 5:
        return u8(~value);
    case 6:
        return u8(value + 1);
    case 7:
        return u8(value - 1);
    default:
        return value;
    }
}

unsigned logicResult(unsigned operation, unsigned s, unsigned d) {
    const unsigned results[16]{0,        s & d, s & ~d,   s,     255,      ~s,     d,      ~d,
                               ~(s & d), s | d, ~(s | d), s ^ d, ~(s ^ d), ~s & d, s | ~d, ~s | d};
    return results[operation & 15] & 255;
}

} // namespace

// Mix the fragment with the fog color. A table of 128 lines gives the share for each depth.
void Gpu::fog(Fragment& f) const {
    const u32 mode = registers_[CombinerUpdate], c = registers_[FogColor];
    const float place = (mode >> 16 & 1 ? 1 - f.depth : f.depth) * 128;
    const unsigned n = std::min(unsigned(place), 127u);
    const float part = std::clamp(place - float(n), 0.f, 1.f);
    const float start = float(fog_[n] >> 13 & 0x7FF), step = float(signExtend(fog_[n] & 0x1FFF, 13));
    const float share = std::clamp((start + step * part) / 2047, 0.f, 1.f);
    for (unsigned i = 0; i < 3; ++i) {
        u8& v = (&f.result.r)[i];
        v = byte(int(float(v) * share + float(c >> 8 * i & 255) * (1 - share)));
    }
}

// Combine the source with the color in the target.
Color Gpu::blend(Color source, Color old) const {
    Color out;
    if (!(registers_[ColorOperation] >> 8 & 1)) {
        for (unsigned k = 0; k < 4; ++k) {
            (&out.r)[k] = u8(logicResult(registers_[LogicOperation], (&source.r)[k], (&old.r)[k]));
        }
        return out;
    }
    const u32 how = registers_[BlendFunction], fixed = registers_[BlendColor];
    const u8 constant[4]{u8(fixed), u8(fixed >> 8), u8(fixed >> 16), u8(fixed >> 24)};
    const auto factor = [&](unsigned kind, unsigned k) -> int {
        const int s = (&source.r)[k], d = (&old.r)[k];
        const int value[8]{0, s, d, source.a, old.a, constant[k], constant[3], 0};
        if (kind == 14) {
            return k == 3 ? 255 : std::min<int>(source.a, 255 - old.a);
        }
        return kind == 15 || kind & 1 ? 255 - value[kind == 15 ? 0 : kind >> 1] : value[kind >> 1];
    };
    for (unsigned k = 0; k < 4; ++k) {
        const bool alpha = k == 3;
        const int s = (&source.r)[k], d = (&old.r)[k];
        const int left = product(s, factor(how >> (alpha ? 24 : 16) & 15, k)),
                  right = product(d, factor(how >> (alpha ? 28 : 20) & 15, k));
        int v;
        switch (how >> (alpha ? 8 : 0) & 7) {
        case 0:
            v = left + right;
            break;
        case 1:
            v = left - right;
            break;
        case 2:
            v = right - left;
            break;
        case 3:
            v = std::min(s, d);
            break;
        default:
            v = std::max(s, d);
            break;
        }
        (&out.r)[k] = byte(v);
    }
    return out;
}

unsigned Gpu::targetScale() const {
    return memory_.scaleAt(registers_[ColorAddress] << 3);
}

// Texture, combine, test and write one fragment.
void Gpu::fragment(const Target& t, Fragment& f, const Texture (&units)[3], const float (&uv)[3][2],
                   const float (&levels)[3]) {
    ++counters_.fragments;
    for (unsigned u = 0; u < 3; ++u) {
        f.texel[u] =
            units[u].on ? sample(units[u], uv[u][0], uv[u][1], levels[u]) : Color{0, 0, 0, 255};
    }
    combine(f);
    if ((registers_[CombinerUpdate] & 7) == 5) {
        fog(f);
    }
    const auto finish = [&](Fate fate) {
        f.fate = fate;
        counters_.written += fate == Fate::Written;
        if (onFragment) {
            onFragment(f);
        }
    };
    const u32 alphaTest = registers_[AlphaTest];
    if (alphaTest & 1 && !passes(alphaTest >> 4, f.result.a, alphaTest >> 8 & 255)) {
        return finish(Fate::Alpha);
    }

    const unsigned scale = targetScale();
    const u32 x = u32(f.x) / scale, row = t.height - 1 - u32(f.y) / scale;
    // Rows go down in memory. Count the samples of a pixel in the same direction.
    const unsigned plane = (scale - 1 - u32(f.y) % scale) * scale + u32(f.x) % scale;
    const u32 pixel = tiledPixel(x, row, t.width);

    // Stencil and depth share one word: depth in the low 24 bits, stencil in the high byte.
    const u32 mask = registers_[DepthColorMask], stencilTest = registers_[StencilTest],
              stencilOperation = registers_[StencilOperation];
    const bool depthWrites = registers_[DepthWrite], hasStencil = t.depthFormat == 3 && stencilTest & 1;
    const u32 depthAt = t.depth + pixel * t.depthBytes;
    u32 zs = 0;
    if (mask & 1 || hasStencil) {
        memory_.load(plane, depthAt, &zs, t.depthBytes);
    }
    const u8 stencil = u8(zs >> 24);
    const auto keepStencil = [&](unsigned action) {
        const u8 writes = u8(stencilTest >> 8);
        const u8 v = stencilAfter(action, stencil, u8(stencilTest >> 16));
        const u8 out = u8((stencil & ~writes) | (v & writes));
        if (hasStencil && depthWrites) {
            memory_.store(plane, depthAt + 3, &out, 1);
        }
    };
    if (hasStencil) {
        const u32 reads = stencilTest >> 24;
        if (!passes(stencilTest >> 4, stencilTest >> 16 & 255 & reads, stencil & reads)) {
            keepStencil(stencilOperation);
            return finish(Fate::Stencil);
        }
    }
    const u32 most = t.depthFormat == 0 ? 0xFFFF : 0xFFFFFF, z = u32(double(f.depth) * most);
    if (mask & 1 && !passes(mask >> 4, z, zs & most)) {
        keepStencil(stencilOperation >> 4);
        return finish(Fate::Depth);
    }
    if (mask >> 12 & 1 && depthWrites) {
        memory_.store(plane, depthAt, &z, t.depthFormat == 0 ? 2 : 3);
    }
    keepStencil(stencilOperation >> 8);

    const u32 channels = mask >> 8 & 15;
    if (channels && registers_[ColorWrite]) {
        const u32 colorAt = t.color + pixel * t.bytes;
        u8 bytes[4];
        memory_.load(plane, colorAt, bytes, t.bytes);
        const Color old = unpack(t.format, bytes);
        Color out = blend(f.result, old);
        for (unsigned k = 0; k < 4; ++k) {
            if (!(channels >> k & 1)) {
                (&out.r)[k] = (&old.r)[k];
            }
        }
        pack(t.format, out, bytes);
        memory_.store(plane, colorAt, bytes, t.bytes);
    }
    finish(Fate::Written);
}

} // namespace pica
