// Meshes, batches and their matrices.
#include "painter_parts.hpp"
#include "matrix.hpp"

#include <algorithm>
#include <cmath>

namespace citrogx {
namespace {

using namespace native;

// Use a separate normal transform for nonuniform scale or shear.
bool isUneven(const Matrix& a) {
    const auto& m = a.m;
    const auto dot = [&](int i, int j) {
        return m[0][i] * m[0][j] + m[1][i] * m[1][j] + m[2][i] * m[2][j];
    };
    const float x = dot(0, 0), y = dot(1, 1), z = dot(2, 2);
    const float most = std::max(x, std::max(y, z)), least = std::min(x, std::min(y, z));
    const float slack = 0.01f * most;
    return most > 1.02f * least || std::fabs(dot(0, 1)) > slack || std::fabs(dot(1, 2)) > slack ||
           std::fabs(dot(0, 2)) > slack;
}

// Face the camera. Mode 2 preserves the local y axis.
void faceEye(unsigned kind, Matrix& a) {
    auto& m = a.m;
    float size[3];
    for (int c = 0; c < 3; ++c) {
        size[c] = std::sqrt(m[0][c] * m[0][c] + m[1][c] * m[1][c] + m[2][c] * m[2][c]);
    }
    float y[3]{0, 1, 0}, z[3]{0, 0, 1};
    if (kind == 2 && size[1] > 0) {
        for (int r = 0; r < 3; ++r) {
            y[r] = m[r][1] / size[1];
        }
        const float l = std::sqrt(y[1] * y[1] + y[2] * y[2]); // z is x cross y
        z[0] = 0, z[1] = l > 0 ? -y[2] / l : 0, z[2] = l > 0 ? y[1] / l : 1;
    }
    for (int r = 0; r < 3; ++r) {
        m[r][0] = r ? 0 : size[0], m[r][1] = y[r] * size[1], m[r][2] = z[r] * size[2];
    }
}

// Reject layouts that would read past the end of a vertex. Allow trailing padding.
constexpr bool validStride(u32 flags, unsigned stride) {
    if ((flags & ShapeTexture2) && !(flags & ShapeTexture1)) {
        return false;
    }
    unsigned bytes = 3 * sizeof(float);
    if (flags & (ShapeNormal | ShapeSkin | ShapeMovement)) {
        bytes += 4 * sizeof(s16);
    }
    if (flags & ShapeTexture0) {
        bytes += 2 * (flags & ShapeTexture0Float ? sizeof(float) : sizeof(s16));
    }
    if (flags & ShapeTexture1) {
        bytes += (flags & ShapeTexture2 ? 4 : 2) *
                 (flags & ShapeTexture1Float ? sizeof(float) : sizeof(s16));
    }
    if (flags & ShapeColor) {
        bytes += 4;
    }
    return stride >= bytes;
}
static_assert(validStride(Vertex::kFlags, sizeof(Vertex)));
static_assert(validStride(PlainVertex::kFlags, sizeof(PlainVertex)));
static_assert(validStride(MovingVertex::kFlags, sizeof(MovingVertex)));
static_assert(validStride(MovingVertex2::kFlags, sizeof(MovingVertex2)));

bool validTriangles(const Shape& s, u32 first, u32 count) {
    return count && count % 3 == 0 && first <= s.indexCount && count <= s.indexCount - first;
}

} // namespace

// ---- Matrices ----

Matrix Painter::inWorld(const Pose& p, unsigned n) const {
    return moving_ && p.before ? middlePose(p.now[n], p.before[n]) : p.now[n];
}

// Return a pose matrix in view space. The result stays in the cache until the camera changes.
// Without room in the cache, the result goes to spare. Set uneven if the normals need more work.
const Matrix* Painter::inFront(const Pose& p, unsigned n, Matrix& spare, bool& uneven) {
    if (p.stamp != stamp_) {
        p.stamp = stamp_;
        p.made = used_ + p.count <= kMade ? used_ : ~0u;
        if (p.made != ~0u) {
            std::memset(state_.data() + used_, 0, p.count);
            used_ += p.count;
        }
    }
    u8 none = 0;
    const bool kept = p.made != ~0u;
    Matrix& m = kept ? made_[p.made + n] : spare;
    u8& state = kept ? state_[p.made + n] : none;
    if (!state) {
        const bool between = moving_ && p.before;
        if (p.eye) {
            m = between   ? middlePose(p.now[n], p.before[n])
                : moving_ ? product(half_, p.now[n])
                          : p.now[n];
        } else {
            m = between ? product(view_, middlePose(p.now[n], p.before[n])) : product(view_, p.now[n]);
        }
        state = p.even && !p.even[n] && isUneven(m) ? 3 : 1;
    }
    uneven |= state == 3;
    return &m;
}

// Transform the six frustum planes to the space of the pose.
void Painter::planesOf(const Matrix& pose, Planes& planes) const {
    const auto& p = projection_;
    const auto& side = side_;
    for (unsigned i = 0; i < 6; ++i) {
        float a[4];
        for (unsigned k = 0; k < 4; ++k) {
            switch (i) {
            case 0:
                a[k] = side[0] * p[3][k] + p[0][k];
                break;
            case 1:
                a[k] = side[1] * p[3][k] - p[0][k];
                break;
            case 2:
                a[k] = side[2] * p[3][k] + p[1][k];
                break;
            case 3:
                a[k] = side[3] * p[3][k] - p[1][k];
                break;
            case 4:
                a[k] = p[3][k] + p[2][k];
                break;
            default:
                a[k] = -p[2][k];
                break;
            }
        }
        for (unsigned k = 0; k < 4; ++k) {
            planes[i][k] = a[0] * pose.m[0][k] + a[1] * pose.m[1][k] + a[2] * pose.m[2][k];
        }
        planes[i][3] += a[3];
    }
}

void Painter::palette(const Matrix* const* m, unsigned count) {
    const float (*rows[kGroupMatrices])[4];
    for (unsigned i = 0; i < count; ++i) {
        rows[i] = m[i]->m;
    }
    w_->matrices(R_Palette, count, rows);
}

void Painter::motion(float part) {
    if (part == motion_) {
        return;
    }
    motion_ = part;
    const float row[1][4]{{part, 0, 0, 0}};
    uniforms(R_Movement, 1, row);
}

// ---- Vertices and draws ----

bool Painter::MeshPlace::valid() const {
    return vertices >= kVideoMemory && indices >= kVideoMemory && !(indices & 1);
}

Painter::MeshPlace Painter::placeOf(const Shape& s, const u8* base, const void* vertices) {
    return {vertices ? device::physical(vertices)
                     : video_.mesh(base + s.vertices, s.vertexCount * s.stride),
            video_.mesh(base + s.indices, s.indexCount * 2)};
}

// Set the default normal, palette index, UVs and color for the selected slots.
void Painter::constants(u32 slots) {
    static constexpr float value[5][2]{
        {0, 1}, {0, 0}, {0, 1}, {0, 1}, {255, 255}}; // xyz share the first value.
    for (unsigned n = 1; n < 5; ++n) {
        if (!(slots >> n & 1)) {
            continue;
        }
        const u32 x = float24(value[n][0]), a = float24(value[n][1]);
        const u32 v[3]{a << 8 | x >> 16, x << 16 | x >> 8, x << 24 | x};
        w_->one(reg::FixedIndex, n);
        w_->run(reg::FixedData, v, 3);
    }
}

void Painter::vertices(u32 at, u32 flags, unsigned stride) {
    const u32 place = at - kVideoMemory;
    const u32 key = flags | u32(stride) << 16;
    if (key == format_) {
        w_->one(reg::VertexBuffer0, place);
        return;
    }
    format_ = key;
    // Attribute order is position, normal and palette index, two UV slots, then color.
    enum : u32 { Byte = 1, Short = 2, Float = 3 };
    u32 formats = Float | 2 << 2, missing = 0, order = 0, parts = 1;
    const auto slot = [&](unsigned n, bool there, u32 type, unsigned size) {
        if (!there) {
            missing |= 1u << n;
            return;
        }
        formats |= (type | (size - 1) << 2) << 4 * n;
        order |= n << 4 * parts++;
    };
    slot(1, flags & (ShapeNormal | ShapeSkin | ShapeMovement), Short, 4);
    slot(2, flags & ShapeTexture0, flags & ShapeTexture0Float ? Float : Short, 2);
    slot(3, flags & ShapeTexture1, flags & ShapeTexture1Float ? Float : Short,
         flags & ShapeTexture2 ? 4 : 2);
    slot(4, flags & ShapeColor, Byte, 4);
    const u32 format[2]{formats, missing << 16 | 4u << 28};
    w_->run(reg::VertexFormatLow, format, 2);
    // Restore fixed attributes after a mesh overwrites their slots.
    const u32 buffer[3]{place, order, u32(stride) << 16 | parts << 28};
    w_->run(reg::VertexBuffer0, buffer, 3);
    constants(missing);
}

void Painter::indexed(u32 at, u32 count, bool strip) {
    constexpr auto h = [](unsigned r, unsigned mask = 15) { return u32(mask << 16 | r); };
    const u32 words[]{
        strip ? 0x100u : 0x300u,
        h(reg::PrimitiveConfig, 2),
        1,
        h(reg::PrimitiveRestart),
        0x80000000u | (at - kVideoMemory),
        h(reg::IndexBuffer),
        count,
        h(reg::VertexCount),
        0,
        h(reg::FirstVertex),
        strip ? 0u : 0x100u,
        h(reg::GeometryConfig, 2),
        strip ? 0u : 0x100u,
        h(reg::GeometryConfig2, 2),
        0,
        h(reg::StartDraw, 1),
        1,
        h(reg::DrawElements),
        1,
        h(reg::StartDraw, 1),
        0,
        h(reg::GeometryConfig, 2),
        0,
        h(reg::GeometryConfig2, 2),
        1,
        h(reg::VertexFunction),
        0,
        h(reg::PrimitiveConfig, 8),
        0,
        h(reg::PrimitiveConfig, 8),
    };
    w_->copy(words, std::size(words));
    ++count_.draws;
    count_.triangles += strip ? count - 2 : count / 3;
}

void Painter::arrays(unsigned primitive, u32 count) {
    constexpr auto h = [](unsigned r, unsigned mask = 15) { return u32(mask << 16 | r); };
    const u32 words[]{
        primitive,   h(reg::PrimitiveConfig, 2), 1,     h(reg::PrimitiveRestart),
        0x80000000u, h(reg::IndexBuffer),        count, h(reg::VertexCount),
        0,           h(reg::FirstVertex),        1,     h(reg::GeometryConfig2, 1),
        0,           h(reg::StartDraw, 1),       1,     h(reg::DrawArrays),
        1,           h(reg::StartDraw, 1),       0,     h(reg::GeometryConfig2, 1),
        1,           h(reg::VertexFunction),
    };
    w_->copy(words, std::size(words));
    ++count_.draws;
    count_.triangles += primitive ? count - 2 : count / 3;
}

// ---- Meshes ----

void Painter::mesh(const MeshEntry& e) {
    const auto* base = reinterpret_cast<const u8*>(e.model);
    const Shape& s = reinterpret_cast<const Shape*>(base + e.model->shapes)[e.shape];
    if (!s.vertexCount || !s.indexCount || !validStride(s.flags, s.stride)) {
        return;
    }
    motion(0);
    if (s.flags & ShapeSkin) {
        skinned(e, s);
    } else {
        rigid(e, s);
    }
}

// Set the surface and the vertex buffer. Return false if the GPU cannot read the mesh.
bool Painter::prepare(const MeshEntry& e, const Shape& s, MeshPlace& place) {
    surface(*e.surface, s.textureStep, false);
    if (measures_) {
        measured(*e.surface, *e.pose, s.joint, s.origin);
    }
    place = placeOf(s, reinterpret_cast<const u8*>(e.model), e.vertices);
    if (!place.valid()) {
        return false;
    }
    vertices(place.vertices, s.flags, s.stride);
    return true;
}

// Test one view-space box around all bones.
bool Painter::hidden(const Bounds::Bones& bones, const Matrix* const* m) const {
    float lo[3]{1e30f, 1e30f, 1e30f}, hi[3]{-1e30f, -1e30f, -1e30f};
    for (unsigned mask = bones.mask; mask; mask &= mask - 1) {
        const unsigned k = __builtin_ctz(mask);
        const Box& box = bones.box[k];
        float c[3];
        apply(*m[k], box.center, c);
        for (int j = 0; j < 3; ++j) {
            const float* a = m[k]->m[j];
            const float h = std::fabs(a[0]) * box.half[0] + std::fabs(a[1]) * box.half[1] +
                            std::fabs(a[2]) * box.half[2];
            lo[j] = std::min(lo[j], c[j] - h);
            hi[j] = std::max(hi[j], c[j] + h);
        }
    }
    Planes planes;
    float center[3], half[3];
    planesOf(kUnit, planes);
    for (int j = 0; j < 3; ++j) {
        center[j] = (hi[j] + lo[j]) * .5f;
        half[j] = (hi[j] - lo[j]) * .5f + 2.f + std::fabs(center[j]) * .001f;
    }
    return crossing(planes, center, half, kAllPlanes) == kOutside;
}

// Draw each group with its own matrix palette.
void Painter::skinned(const MeshEntry& e, const Shape& s) {
    const auto* base = reinterpret_cast<const u8*>(e.model);
    const auto* group = reinterpret_cast<const Group*>(base + e.model->groups) + s.firstGroup;
    const auto* table = reinterpret_cast<const u16*>(base + e.model->matrixTable);
    MeshPlace place{};
    bool ready = false;
    for (unsigned g = 0; g < s.groupCount; ++g) {
        const Group& part = group[g];
        if (!part.matrixCount || part.matrixCount > kGroupMatrices ||
            !validTriangles(s, part.firstIndex, part.indexCount)) {
            continue;
        }
        if (!w_->room(kGroupRoom)) {
            count_.overflow = true;
            return;
        }
        Matrix spare[kGroupMatrices];
        const Matrix* m[kGroupMatrices];
        bool uneven = false;
        const u16* joints = table + part.firstMatrix;
        for (unsigned k = 0; k < part.matrixCount; ++k) {
            if (joints[k] >= e.pose->count) {
                return;
            }
            m[k] = inFront(*e.pose, joints[k], spare[k], uneven);
        }
        if (!e.vertices && cellX_ < 0) {
            const auto* bones = bounds_.bones(base, s, part);
            if (bones && hidden(*bones, m)) {
                count_.culled += part.indexCount / 3;
                continue;
            }
        }
        if (!ready && !(ready = prepare(e, s, place))) {
            return;
        }
        switches(uneven);
        palette(m, part.matrixCount);
        indexed(place.indices + 2 * part.firstIndex, part.indexCount, false);
    }
}

// Draw each group with one matrix. Omit the clusters outside the view.
void Painter::rigid(const MeshEntry& e, const Shape& s) {
    const auto* base = reinterpret_cast<const u8*>(e.model);
    const auto* group = reinterpret_cast<const Group*>(base + e.model->groups) + s.firstGroup;
    const auto* table = reinterpret_cast<const u16*>(base + e.model->matrixTable);
    const bool boxed =
        !e.vertices && s.groupCount == 1 && (s.extent[0] > 0 || s.extent[1] > 0 || s.extent[2] > 0);
    MeshPlace place{};
    bool ready = false;
    for (unsigned g = 0; g < s.groupCount; ++g) {
        const Group& part = group[g];
        if (!part.matrixCount || !validTriangles(s, part.firstIndex, part.indexCount)) {
            continue;
        }
        const unsigned joint = table[part.firstMatrix];
        if (joint >= e.pose->count) {
            return;
        }
        Matrix m;
        bool uneven = false;
        m = *inFront(*e.pose, joint, m, uneven);
        if (s.matrixKind) {
            faceEye(s.matrixKind, m), uneven = isUneven(m);
        }
        float origin[3];
        apply(m, s.origin, origin);
        for (unsigned i = 0; i < 3; ++i) {
            m.m[i][3] = origin[i];
        }
        Planes planes;
        unsigned active = 0; // Planes that cross the shape.
        if (boxed) {
            static constexpr float zero[3]{};
            planesOf(m, planes);
            active = crossing(planes, zero, s.extent, kAllPlanes);
            if (active == kOutside) {
                count_.culled += s.indexCount / 3;
                return;
            }
        }
        if (!w_->room(kGroupRoom)) {
            count_.overflow = true;
            return;
        }
        if (!ready && !(ready = prepare(e, s, place))) {
            return;
        }
        switches(uneven);
        const Matrix* one = &m;
        palette(&one, 1);
        if (s.clusterCount && active) {
            clusters(e, s, place.indices, planes, active);
        } else {
            indexed(place.indices + 2 * part.firstIndex, part.indexCount, false);
        }
    }
}

// Draw the visible clusters. Join adjacent ones in one draw.
void Painter::clusters(const MeshEntry& e, const Shape& s, u32 indices, const Planes& planes,
                       unsigned active) {
    const auto* base = reinterpret_cast<const u8*>(e.model);
    const auto* cluster = reinterpret_cast<const Cluster*>(base + e.model->clusters) + s.firstCluster;
    u32 from = 0, count = 0;
    const auto send = [&] {
        if (!count) {
            return;
        }
        if (w_->room(kGroupRoom)) {
            indexed(indices + 2 * from, count, false);
        } else {
            count_.overflow = true;
        }
        count = 0;
    };
    const auto add = [&](u32 first, u32 more) {
        if (!count) {
            from = first;
        }
        count += more;
    };
    for (unsigned n = 0; n < s.clusterCount; ++n) {
        const Cluster& c = cluster[n];
        if (!validTriangles(s, c.firstIndex, c.indexCount)) {
            send();
            continue;
        }
        if (count && c.firstIndex != from + count) {
            send();
        }
        const unsigned edge = crossing(planes, c.center, c.extent, active);
        if (edge == kOutside) {
            count_.culled += c.indexCount / 3;
            send();
            continue;
        }
        const auto* runs = edge && cellX_ < 0 ? bounds_.runs(base, s, c) : nullptr;
        if (!runs) {
            add(c.firstIndex, c.indexCount);
            continue;
        }
        unsigned first = 0;
        for (unsigned j = 0; j < Bounds::kRuns; ++j) {
            const Box& box = runs->box[j];
            const unsigned end = Bounds::Runs::end(c.indexCount, j);
            if (crossing(planes, box.center, box.half, edge) == kOutside) {
                count_.culled += (end - first) / 3;
                send();
            } else {
                add(c.firstIndex + first, end - first);
            }
            first = end;
        }
    }
    send();
}

// Draw one copy per pose matrix. The model stores one full batch.
void Painter::copies(const MeshEntry& e) {
    const auto* base = reinterpret_cast<const u8*>(e.model);
    const Shape& s = *reinterpret_cast<const Shape*>(base + e.model->shapes);
    const Pose& pose = *e.pose;
    const unsigned most = std::min<unsigned>(e.model->drawMatrixCount, kGroupMatrices);
    if (!most || !pose.count || !s.vertexCount || !validStride(s.flags, s.stride) || !s.indexCount ||
        s.indexCount % (3 * most)) {
        return;
    }
    motion(0);
    surface(*e.surface, s.textureStep, false);
    if (measures_) {
        measured(*e.surface, pose, 0, s.origin);
    }
    const MeshPlace place = placeOf(s, base);
    if (!place.valid()) {
        return;
    }
    vertices(place.vertices, s.flags, s.stride);
    for (unsigned done = 0; done < pose.count; done += most) {
        if (!w_->room(kGroupRoom)) {
            count_.overflow = true;
            return;
        }
        const unsigned count = std::min(pose.count - done, most);
        Matrix spare[kGroupMatrices];
        const Matrix* m[kGroupMatrices];
        bool uneven = false;
        for (unsigned k = 0; k < count; ++k) {
            m[k] = inFront(pose, done + k, spare[k], uneven);
        }
        switches(uneven);
        palette(m, count);
        indexed(place.indices, s.indexCount / most * count, false);
    }
}

// ---- Batches ----

void Painter::batch(const BatchEntry& e) {
    if (!e.pose->count || !validStride(e.flags, e.stride) || e.count < 3) {
        return;
    }
    if ((e.indices || e.primitive == Primitive::Triangles) && e.count % 3) {
        return;
    }
    if (!e.indices && e.primitive == Primitive::Quads && e.count % 4) {
        return;
    }
    static constexpr float step[2]{1, 1}, origin[3]{};
    Matrix spare;
    bool uneven = false;
    const Matrix* m = inFront(*e.pose, 0, spare, uneven);
    surface(*e.surface, step, true);
    if (measures_) {
        measured(*e.surface, *e.pose, 0, origin);
    }
    switches(uneven);
    motion(e.flags & ShapeMovement ? vertexPart_ : 0.f);
    const u32 address = device::physical(e.vertices);
    if (address < kVideoMemory) {
        return;
    }
    vertices(address, e.flags, e.stride);
    palette(&m, 1);
    if (e.indices) {
        const u32 indices = device::physical(e.indices);
        if (indices >= kVideoMemory && !(indices & 1)) {
            indexed(indices, e.count, false);
        }
        return;
    }
    switch (e.primitive) {
    case Primitive::Triangles:
        arrays(0, e.count);
        break;
    case Primitive::Strip:
        arrays(0x100, e.count);
        break;
    case Primitive::Fan:
        arrays(0x200, e.count);
        break;
    case Primitive::Quads:
        for (u32 done = 0; done < e.count;) {
            const u32 part = std::min<u32>(e.count - done, 4 * kQuads);
            if (!w_->room(kGroupRoom)) {
                count_.overflow = true;
                return;
            }
            if (done) {
                const u32 next = device::physical(static_cast<const u8*>(e.vertices) + done * e.stride);
                if (next < kVideoMemory) {
                    return;
                }
                vertices(next, e.flags, e.stride);
            }
            indexed(device::physical(fixed_.quads), part / 4 * 6, false);
            done += part;
        }
        break;
    }
}

} // namespace citrogx
