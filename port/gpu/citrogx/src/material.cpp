// The state of a surface: images, texture coordinates, combiners, light and pixel tests.
#include "painter_parts.hpp"
#include "matrix.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

namespace citrogx {
namespace {
#include "scene_paths.inc"

using namespace native;

static_assert(kOwnPicture == device::kCopies);

unsigned gCrooked;
std::atomic<bool> gBlendLevels{};

constexpr auto kShare = [] { // n / 255
    std::array<float, 256> t{};
    for (unsigned i = 0; i < 256; ++i) {
        t[i] = float(i) / 255.f;
    }
    return t;
}();

// Pass the previous stage through unchanged.
constexpr u32 kIdle[5]{0x000F000F, 0, 0, 0xFFFFFFFF, 0};

// Read red in place of alpha for single-channel luminance textures.
u32 greyOperand(u32 source, u32 operand, unsigned greyUnits) {
    for (unsigned k = 0; k < 3; ++k) {
        const u32 color = source >> 4 * k & 15, alpha = source >> (16 + 4 * k) & 15;
        if (color >= 3 && color <= 5 && greyUnits >> (color - 3) & 1) {
            const u32 o = operand >> 4 * k & 15;
            if (o == 2 || o == 3) {
                operand += 2u << 4 * k; // Alpha to red
            }
        }
        if (alpha >= 3 && alpha <= 5 && greyUnits >> (alpha - 3) & 1) {
            const u32 o = operand >> (12 + 4 * k) & 15;
            if (o < 2) {
                operand += 2u << (12 + 4 * k);
            }
        }
    }
    return operand;
}

// Test for a surface that hand.v.pica can draw: no light and no coordinates from the mesh.
bool plain(const Surface& s) {
    const Look& look = *s.look;
    if ((s.channel[0] | s.channel[1]) & ChannelLit || look.flags & LookFogInPrimary) {
        return false;
    }
    for (unsigned u = 0; u < 3; ++u) {
        if (look.unit[u] == U_None || look.unit[u] == U_FogRamp) {
            continue;
        }
        const Generator g = look.coordinate[u].generator;
        if (g == Generator::Position || g == Generator::Normal || g == Generator::Light ||
            g == Generator::Texture2) {
            return false;
        }
    }
    for (unsigned c = 0; c < 4; ++c) {
        if (look.select[c] != c && look.select[c] != 4 && look.low[c] != look.high[c]) {
            return false;
        }
    }
    return true;
}

// Check both color and alpha before omitting the lighting inputs.
bool readsRaster(const Look& look) {
    for (unsigned i = 0; i < look.stageCount; ++i) {
        const LookStage& stage = look.stage[i];
        for (unsigned shift : {0u, 16u}) {
            const unsigned op = stage.combiner >> shift & 15;
            const unsigned n = !op ? 1 : op == 4 || op >= 8 ? 3 : 2;
            for (unsigned j = 0; j < n; ++j) {
                if (!(stage.source >> (shift + 4 * j) & 15)) {
                    return true;
                }
            }
        }
    }
    return !look.stageCount; // A pass-through stage can use the primary color.
}

bool readsLight(const Look& look) {
    return look.coordinate[0].generator == Generator::Light ||
           look.coordinate[1].generator == Generator::Light ||
           look.coordinate[2].generator == Generator::Light;
}

// Pack the color read, color write, depth read and depth write masks in byte order.
u32 accessOf(const Surface& s) {
    const PixelState& p = s.pixel;
    const u32 color = p.depth >> 8 & 15;
    const bool changes = s.marks != Marks::None && s.marks != Marks::Where;
    const bool writes = p.depth & kWriteDepth || changes;
    const bool tests =
        ((p.depth & 1) && (p.depth >> 4 & 7) != u32(Compare::Always)) || s.marks != Marks::None;
    const auto reads = [](u32 equation, u32 source, u32 destination) {
        return equation >= 3 || destination || source == 4 || source == 5 || source == 8 ||
               source == 9 || source == 14;
    };
    const u32 b = p.blend;
    const bool needs = color != 15 || !(p.operation & 0x100) ||
                       reads(b & 7, b >> 16 & 15, b >> 20 & 15) ||
                       reads(b >> 8 & 7, b >> 24 & 15, b >> 28);
    return (color ? (needs ? 15u : 0u) | 15u << 8 : 0u) | (writes || tests ? 3u << 16 : 0u) |
           (writes ? 3u << 24 : 0u);
}

// Select the stencil operations for depth test failure and success.
struct MarkWords {
    u32 test, operation;
};
MarkWords marksOf(const Surface& s) {
    enum : u32 { Stay = 0, Zero = 1, Replace = 2, More = 3, Less = 4 };
    const auto words = [](Compare at, u32 bits, u32 value, u32 hidden, u32 seen) {
        return MarkWords{1u | u32(at) << 4 | bits << 8 | value << 16 | bits << 24,
                         hidden << 4 | seen << 8};
    };
    const u32 bit = 1u << (s.mark & 7);
    switch (s.marks) {
    case Marks::Count:
        return words(Compare::Always, 255, 0, Stay, More);
    case Marks::Uncount:
        return words(Compare::NotEqual, 255, 0, Less, Less);
    case Marks::Set:
        return words(Compare::Always, bit, bit, Stay, Replace);
    case Marks::Unset:
        return words(Compare::Always, bit, 0, Stay, Zero);
    case Marks::Clear:
        return words(Compare::NotEqual, bit, 0, Zero, Zero);
    case Marks::Where:
        return words(Compare::NotEqual, 255, 0, Stay, Stay);
    case Marks::Number:
        return words(Compare::Always, 255, s.mark, Stay, Replace);
    default:
        return {0, 0};
    }
}

// Get the part of the stored texture that coordinates from 0 to 1 cover.
struct Extent {
    float size[2];
};
Extent extentOf(const Image& t) {
    return {{t.flags & ImageWholeS ? 1.f : float(t.width) / float(1u << (t.widthLog2 + t.halved)),
             t.flags & ImageWholeT ? 1.f : float(t.height) / float(1u << (t.heightLog2 + t.halved))}};
}

} // namespace

unsigned crookedImages() {
    return gCrooked;
}
void blendLevels(bool on) {
    gBlendLevels = on;
}

void Painter::surface(const Surface& s, const float* step, bool byHand) {
    const bool simple = byHand && plain(s);
    if (last_ == &s && plain_ == simple && lastStep_[0] == step[0] && lastStep_[1] == step[1]) {
        return;
    }
    last_ = &s;
    plain_ = simple;
    lastStep_[0] = step[0], lastStep_[1] = step[1];
    u8 values[P_Count];
    parametersOf(*s.look, s.colors, values);
    pixels(s);
    unsigned grey = 0;
    u32 bools = textures(s, step, grey);
    stages(*s.look, values, grey);
    bools |= shades(s, values);
    if (plain_) {
        coordinatesByHand(s, step);
    } else {
        switches_ = bools;
    }
}

void Painter::pixels(const Surface& s) {
    const PixelState& p = s.pixel;
    const u32 access = cellX_ < 0 ? accessOf(s) : 0x00000F0F; // Silhouettes have no depth buffer.
    if (access != access_) {
        access_ = access;
        const u32 v[4]{access & 255, access >> 8 & 255, access >> 16 & 255, access >> 24};
        w_->one(reg::PictureFlush, 1);
        w_->one(reg::PictureInvalidate, 1);
        w_->run(reg::ColorRead, v, 4);
    }
    const MarkWords marks = marksOf(s);
    set(reg::StencilTest, marks.test, marks_);
    set(reg::StencilOperation, marks.operation, markOperation_);
    set(reg::FaceCulling, p.cull, cull_);
    set(reg::AlphaTest, p.alphaTest, alphaTest_);
    set(reg::DepthColorMask, p.depth, depth_);
    // An opaque draw clears the alpha of the screen. In a silhouette, the shadow reads this alpha.
    set(reg::BlendFunction, cellX_ >= 0 && p.blend == kCover ? kNoBlend : p.blend, blend_);
    set(reg::LogicOperation, p.logic, logic_);
    set(reg::ColorOperation, p.operation, operation_, 7);
}

// ---- Images ----

const Image& Painter::imageOf(const Surface& s, unsigned u, bool ramp) const {
    const Image* t = ramp ? fixed_.fogRamp : s.image[u];
    if (t && t->flags & ImageFrame && t->picture != kOwnPicture) {
        return t->picture < device::kCopies ? *fixed_.copies[t->picture] : *fixed_.white;
    }
    if (!t || !t->data) {
        return *fixed_.white;
    }
    // Reject invalid texture sizes before shifting or indexing the format table.
    if (t->widthLog2 < 3 || t->widthLog2 > 10 || t->heightLog2 < 3 || t->heightLog2 > 10 ||
        t->halved > 1 || unsigned(t->format) > unsigned(PixelFormat::ETC1A4)) {
        return *fixed_.white;
    }
    // An unaligned texture address can stall the GPU.
    if ((reinterpret_cast<std::uintptr_t>(t) + t->data) % native::kGpuAlign) {
        ++gCrooked;
        return *fixed_.white;
    }
    return *t;
}

// Return null if the unit does not read a copy of the screen.
const Painter::Cover* Painter::coverOf(const Surface& s, unsigned u) const {
    const Image* t = s.image[u];
    return t && t->flags & ImageFrame && t->picture <= kOwnPicture ? &covers_[t->picture] : nullptr;
}

void Painter::image(unsigned unit, const Image& t, bool divided) {
    static constexpr u32 wrap[4]{0, 2, 3, 0}; // Edge, repeat, mirror
    const unsigned levels = t.levels > 1 ? std::min<unsigned>(t.levels - 1u, (t.maxLevel + 7u) / 8) : 0;
    const u32 v[6]{
        0,
        1u << (16 + t.widthLog2) | 1u << t.heightLog2,
        u32(t.magFilter & 1) << 1 | u32(t.minFilter & 1) << 2 |
            (t.format == PixelFormat::ETC1 ? 1u << 5 : 0u) | wrap[t.wrapT & 3] << 8 |
            wrap[t.wrapS & 3] << 12 |
            (levels && t.minFilter >= 4 && (t.flags & ImageBlended || gBlendLevels) ? 1u << 24 : 0u) |
            (divided ? 3u << 28 : 0u),
        (u32(std::clamp(int(t.levelBias) * 256 / 100, -4096, 4095)) & 0x1FFF) | levels << 16 |
            (levels ? u32(t.minLevel / 8) << 24 : 0u),
        video_.image(reinterpret_cast<const u8*>(&t) + t.data, t.dataSize,
                     native::bitsPerPixel(t.format) == 4) >>
            3,
        u32(t.format),
    };
    u32* kept = unit_[unit];
    newImage_ |= v[4] != kept[4] || v[5] != kept[5];
    unsigned first = 5, last = 0;
    for (unsigned i = 0; i < 5; ++i) {
        if (v[i] != kept[i]) {
            first = std::min(first, i), last = i;
        }
    }
    if (first <= last) {
        w_->run(reg::kUnitBorder[unit] + first, v + first, last - first + 1);
    }
    if (v[5] != kept[5]) {
        w_->one(reg::kUnitType[unit], v[5]);
    }
    std::copy(v, v + 6, kept);
}

// ---- Texture coordinates ----

// Transform one pair of vertex coordinates. A copy of the screen lies on its side.
void Painter::lines(const Surface& s, unsigned u, const Image& t, float step, Line (&line)[2]) const {
    const Cover* cover = coverOf(s, u);
    const Extent own = extentOf(t);
    const auto(*m)[4] = s.texture[u] ? s.texture[u]->m : kUnit.m;
    for (unsigned r = 0; r < 2; ++r) {
        const unsigned from = cover ? 1 - r : r;
        const float size = cover ? (r ? cover->v1 : cover->u1) : own.size[r];
        const float start = cover ? (r ? cover->v0 : cover->u0) : 0.f;
        line[r] = {m[from][0] * step * size, m[from][1] * step * size,
                   (m[from][2] + m[from][3]) * size + start};
    }
}

// Set the images. For scene.v.pica, send the coordinate rows that do not depend on the mesh.
// Return the switches of the shader. Mark single-channel textures in grey.
u32 Painter::textures(const Surface& s, const float* step, unsigned& grey) {
    const Look& look = *s.look;
    u32 bools = 0, units = 0;
    measures_ = false;
    for (unsigned u = 0; u < 3; ++u) {
        measured_[u].rows = 0;
        if (look.unit[u] == U_None) {
            continue;
        }
        const LookCoordinate& c = look.coordinate[u];
        const bool ramp = look.unit[u] == U_FogRamp, divided = c.projective && u == 0;
        const Image& t = imageOf(s, u, ramp);
        image(u, t, divided);
        units |= 1u << u;
        if (t.format == PixelFormat::L8 || t.format == PixelFormat::L4) {
            grey |= 1u << u;
        }
        if (plain_) {
            continue;
        }

        float rows[2][4]{};
        u32 from = 0;
        switch (ramp ? Generator::Fog : c.generator) {
        case Generator::Texture0:
        case Generator::Texture1:
        case Generator::Texture2: {
            const unsigned n = c.generator != Generator::Texture0;
            if (c.generator == Generator::Texture2 && u == 2) {
                bools |= 1u << 15;
            }
            Line line[2];
            lines(s, u, t, step[n], line);
            for (unsigned r = 0; r < 2; ++r) {
                rows[r][0] = line[r].x, rows[r][1] = line[r].y, rows[r][3] = line[r].end;
            }
            from = n ? 3 : 1;
            break;
        }
        case Generator::Position:
        case Generator::Normal: { // Defer these rows until the mesh matrices are available.
            const Cover* cover = coverOf(s, u);
            const Extent own = extentOf(t);
            measured_[u] = {u8(divided ? 3 : 2),
                            c.generator == Generator::Normal,
                            cover,
                            {cover ? 1 : own.size[0], cover ? 1 : own.size[1], 1}};
            measures_ = true;
            continue;
        }
        case Generator::Fog: // Sample between the first and last texel centers.
            rows[0][0] = 255.f / 256, rows[0][3] = 0.5f / 256, rows[1][3] = 0.5f;
            from = 4;
            break;
        case Generator::Light: {
            const Extent own = extentOf(t);
            rows[0][0] = own.size[0], rows[1][1] = own.size[1];
            break;
        }
        default:
            break;
        }
        bools |= from * (S_Unit0 << 3 * u);
        uniforms(R_Texture + 3 * u, 2, rows);
    }
    // Empty the texture cache. The GPU can show texels that it kept of the image before.
    if (newImage_) {
        w_->one(reg::UnitConfig, 1u << 16, 4);
        newImage_ = false;
    }
    set(reg::UnitConfig, units | 1u << 12, units_, 0xB);
    return bools;
}

// Send the rows of hand.v.pica. Each unit uses two UV rows and one offset and fog row.
void Painter::coordinatesByHand(const Surface& s, const float* step) {
    const Look& look = *s.look;
    float rows[9][4]{};
    unsigned count = 0;
    switches_ = 0;
    for (unsigned u = 0; u < 3; ++u) {
        if (look.unit[u] == U_None) {
            continue;
        }
        const LookCoordinate& c = look.coordinate[u];
        const bool ramp = look.unit[u] == U_FogRamp;
        float (*row)[4] = rows + 3 * u;
        count = 3 * u + 3;
        if (u || ramp) {
            switches_ |= H_More;
        }
        if (ramp) { // Sample between the first and last texel centers.
            row[2][0] = 0.5f / 256, row[2][1] = 0.5f, row[2][2] = 255.f / 256;
            continue;
        }
        const Cover* cover = coverOf(s, u);
        if (c.generator == Generator::Screen && cover && !u) {
            const float halfWidth = window_[2] / 2, halfHeight = window_[3] / 2;
            row[0][0] = halfHeight / 256, row[0][1] = halfWidth / 512;
            row[0][2] = (float(device::kScreenHeight) - window_[1] - halfHeight) / 256,
            row[0][3] = 1 - (window_[0] + halfWidth) / 512;
            row[1][0] = -cover->height / 256, row[1][1] = -cover->width / 512;
            row[1][2] = cover->uEnd, row[1][3] = cover->vEnd;
            switches_ |= H_Behind;
            continue;
        }
        if (c.generator != Generator::Texture0 && c.generator != Generator::Texture1) {
            continue;
        }
        const unsigned n = c.generator == Generator::Texture1;
        Line line[2];
        lines(s, u, imageOf(s, u, false), step[n], line);
        for (unsigned r = 0; r < 2; ++r) {
            row[r][2 * n] = line[r].x, row[r][2 * n + 1] = line[r].y, row[2][r] = line[r].end;
        }
    }
    if (count) {
        uniforms(R_Texture, count, rows);
    }
}

// Send the coordinate rows that depend on the mesh. Generate them from the material joint.
// For bent poses, use the transformed vertex in view space.
void Painter::measured(const Surface& s, const Pose& pose, unsigned joint, const float* origin) {
    for (unsigned u = 0; u < 3; ++u) {
        const Unit& unit = measured_[u];
        if (!unit.rows) {
            continue;
        }
        const bool world = s.worldTextures >> u & 1;
        const auto& t = s.texture[u] ? s.texture[u]->m : kUnit.m;
        Matrix spare;
        const Matrix* from = &kUnit;
        bool unused = false;
        if (s.reserved >> u & 1) {
            from = &kUnit;
        } else if (pose.bent) {
            from = world ? &back_ : &kUnit;
        } else if (joint >= pose.count) {
            from = &kUnit;
        } else if (world) {
            spare =
                pose.eye ? product(back_, *inFront(pose, joint, spare, unused)) : inWorld(pose, joint);
            from = &spare;
        } else {
            from = inFront(pose, joint, spare, unused);
        }
        const auto& m = from->m;
        float rows[3][4];
        for (unsigned r = 0; r < unit.rows; ++r) {
            const float x = t[r][0] * unit.size[r], y = t[r][1] * unit.size[r],
                        z = t[r][2] * unit.size[r];
            for (unsigned k = 0; k < 4; ++k) {
                rows[r][k] = x * m[0][k] + y * m[1][k] + z * m[2][k];
            }
            if (unit.normal) {
                rows[r][3] = 0;
            } else if (!pose.bent) {
                rows[r][3] += rows[r][0] * origin[0] + rows[r][1] * origin[1] + rows[r][2] * origin[2];
            }
            rows[r][3] += t[r][3] * unit.size[r];
        }
        if (const Cover* c = unit.cover) { // Rotate the UVs for a screen copy.
            for (unsigned k = 0; k < 4; ++k) {
                const float one = unit.rows == 3 ? rows[2][k] : float(k == 3), across = rows[0][k];
                rows[0][k] = rows[1][k] * c->u1 + one * c->u0;
                rows[1][k] = across * c->v1 + one * c->v0;
            }
        }
        uniforms(R_Texture + 3 * u, unit.rows, rows);
        const u32 bits = pose.bent ? (unit.normal ? 5 : 7) : (unit.normal ? 6 : 2);
        switches_ = (switches_ & ~(7u * (S_Unit0 << 3 * u))) | bits * (S_Unit0 << 3 * u);
        if (pose.bent && unit.normal) {
            switches_ |= S_Normals;
        }
    }
}

// Select the shader after the mesh supplies its normal and UV transforms.
void Painter::switches(bool uneven) {
    const u32 flags = switches_ | (uneven && !plain_ && switches_ & S_Normals ? u32(S_Stretched) : 0u);
    const u32 program = plain_ ? fixed_.entry[1] : sceneEntry(flags, units_, fixed_.entry[0]);
    set(reg::VertexEntry, program, entry_);
    set(reg::Bools, 0x7FFF0000 | flags, bools_);
}

// ---- Combiners ----

void Painter::stages(const Look& look, const u8 (&v)[P_Count], unsigned grey) {
    const auto color = [&](const u8(&from)[4]) {
        return u32(v[from[0]]) | u32(v[from[1]]) << 8 | u32(v[from[2]]) << 16 | u32(v[from[3]]) << 24;
    };
    // The buffer mask has reserved bits. Every bit pattern is valid for a color.
    const bool firstSurface = buffer_ == kUnknown;
    for (unsigned i = 0; i < 6; ++i) {
        u32 x[5];
        if (i < look.stageCount) {
            const LookStage& t = look.stage[i];
            x[0] = t.source;
            x[1] = grey ? greyOperand(t.source, t.operand, grey) : t.operand;
            x[2] = t.combiner;
            x[3] = color(t.constant);
            x[4] = t.scale;
        } else {
            std::copy(kIdle, kIdle + 5, x);
        }
        u32* kept = stage_[i];
        unsigned first = 5, last = 0;
        for (unsigned k = 0; k < 5; ++k) {
            if (firstSurface || x[k] != kept[k]) {
                first = std::min(first, k), last = k, kept[k] = x[k];
            }
        }
        if (first <= last) {
            w_->run(reg::kStage[i] + first, x + first, last - first + 1);
        }
    }
    set(reg::CombinerBuffer, u32(look.bufferUpdate & 15) << 8 | u32(look.bufferUpdate >> 4) << 12,
        buffer_, 7);
    const u32 bufferColor = color(look.bufferColor);
    if (firstSurface || bufferColor_ != bufferColor) {
        w_->one(reg::CombinerBufferColor, bufferColor_ = bufferColor);
    }
}

// ---- Vertex color, light and fog ----

// Approximate radial fog with two linear segments. Scale the horizontal term by the projection.
void Painter::fog(const Surface& s, float* row) const {
    const float by = 1 / (s.fogEnd - s.fogStart);
    row[0] = row[3] = -by;
    row[1] = -s.fogStart * by;
    if (!s.fogRound) {
        return;
    }
    row[0] *= 260.f / 256;
    row[2] = by * (100.f / 256) * (3.f / 4) * projection_[1][1];
    row[3] *= 240.f / 256;
}

// Fill the ambient row and the rows of both lights. Return the number of the last active light.
unsigned Painter::lights(const Surface& s, float (*rows)[4]) {
    unsigned last = 0;
    for (unsigned c = 0; c < 4; ++c) {
        rows[0][c] = s.channel[c == 3] & ChannelLit ? kShare[s.colors.ambient[c]] : 1.f;
    }
    for (unsigned n = 0; n < 2; ++n) {
        float *place = rows[1 + 2 * n], *color = rows[2 + 2 * n];
        place[1] = 1; // Supply a direction even for an inactive light.
        const u32 bit = ChannelLit | ChannelLight0 << n;
        const bool rgb = (s.channel[0] & bit) == bit, alpha = (s.channel[1] & bit) == bit;
        const Light* light = s.light[n];
        if (!light || (!rgb && !alpha)) {
            continue;
        }
        last = n;
        apply(view_, light->place, place);
        const float far = std::max({std::fabs(place[0]), std::fabs(place[1]), std::fabs(place[2])});
        if (far > 1e6f) {
            for (unsigned c = 0; c < 3; ++c) {
                place[c] *= 1e6f / far; // Keep squared distances in range.
            }
        }
        place[3] = light->fall;
        for (unsigned c = 0; c < 3; ++c) {
            color[c] = rgb ? light->color[c] : 0.f;
        }
        color[3] = alpha ? light->color[3] : 0.f;
    }
    return last;
}

// Send fog, vertex color and light. Return the switches of the shader.
u32 Painter::shades(const Surface& s, const u8 (&v)[P_Count]) {
    const Look& look = *s.look;
    u32 bools = look.flags & LookFogInPrimary ? u32(S_FogInAlpha) : 0u;
    float rows[R_Pick - R_Fog][4]{};
    const auto row = [&](unsigned r) -> float* { return rows[r - R_Fog]; };
    if (s.fogEnd > s.fogStart) {
        fog(s, row(R_Fog));
    }

    // Each raster component goes from low to high with one component of the lit color.
    // The GPU cuts the color of a corner to 8 bits. Add a quarter: the program can lose less than that.
    constexpr float kQuarter = 0.25f / 255;
    float pick[4][4]{};
    bool raster = false, mixed = false;
    for (unsigned c = 0; c < 4; ++c) {
        const float low = kShare[v[look.low[c]]], high = kShare[v[look.high[c]]];
        const unsigned from = look.select[c];
        if (from == 4) {
            row(R_Low)[c] = high + kQuarter;
            continue;
        }
        row(R_Low)[c] = low + kQuarter;
        row(R_Slope)[c] = pick[c][from & 3] = high - low;
        if (high != low) {
            raster = true, mixed |= from != c;
        }
    }

    unsigned count = R_MaterialFixed - R_Fog;
    if (readsLight(look) || (raster && readsRaster(look))) {
        for (unsigned c = 0; c < 4; ++c) {
            if (s.channel[c == 3] & ChannelVertexMaterial) {
                row(R_MaterialVertex)[c] = 1.f / 255;
            } else {
                row(R_MaterialFixed)[c] = kShare[s.colors.material[c]];
            }
        }
        count = R_Ambient - R_Fog;
        if ((s.channel[0] | s.channel[1]) & ChannelLit) {
            const unsigned last = lights(s, rows + (R_Ambient - R_Fog));
            bools |= S_Lit | S_Normals | (last ? u32(S_SecondLight) : 0u);
            count = (last ? R_LightPlace1 + 2 : R_LightPlace0 + 2) - R_Fog;
        }
        if (mixed) {
            bools |= S_Picks;
            uniforms(R_Pick, 4, pick);
        }
    }
    uniforms(R_Fog, count, rows);
    return bools;
}

} // namespace citrogx
