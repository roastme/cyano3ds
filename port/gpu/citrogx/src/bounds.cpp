#include "bounds.hpp"
#include "video.hpp"

#include <algorithm>
#include <cmath>

namespace citrogx {
namespace {

using native::Cluster;
using native::Group;
using native::Shape;

// Select one of 2^bits buckets from an index address.
unsigned bucketOf(const u16* indices, unsigned bits) {
    return (u32(reinterpret_cast<std::uintptr_t>(indices) >> 1) * 2654435761u) >> (32 - bits);
}

bool immutable(const u8* vertices, const Shape& s, const u16* indices, unsigned count) {
    return inVideoFile(vertices, s.vertexCount * s.stride) && inVideoFile(indices, count * 2);
}

} // namespace

unsigned crossing(const Planes& planes, const float* c, const float* e, unsigned active) {
    unsigned pending = 0;
    for (; active; active &= active - 1) {
        const unsigned i = __builtin_ctz(active);
        const auto& p = planes[i];
        const float d = p[0] * c[0] + p[1] * c[1] + p[2] * c[2] + p[3];
        const float span = std::fabs(p[0]) * e[0] + std::fabs(p[1]) * e[1] + std::fabs(p[2]) * e[2];
        if (d < -span) {
            return kOutside;
        }
        if (d < span) {
            pending |= 1u << i;
        }
    }
    return pending;
}

void Bounds::begin() {
    ++picture_;
    runWork_ = boneWork_ = 0;
}

const Bounds::Runs* Bounds::runs(const u8* base, const Shape& s, const Cluster& c) {
    if (c.indexCount < 144 || c.indexCount > 3 * native::kClusterTriangles || s.sources ||
        s.stride < 12 || c.firstIndex > s.indexCount || c.indexCount > s.indexCount - c.firstIndex) {
        return nullptr;
    }
    const u8* v = base + s.vertices;
    const auto* indices = reinterpret_cast<const u16*>(base + s.indices) + c.firstIndex;
    const unsigned epoch = videoFileEpoch(), bucket = bucketOf(indices, 10);
    Runs* free = nullptr;
    for (unsigned n = 0; n < 6; ++n) {
        Runs& slot = runs_[(bucket + n) % runs_.size()];
        if (slot.epoch == epoch && slot.indices == indices && slot.vertices == v &&
            slot.count == c.indexCount && slot.stride == s.stride) {
            slot.stamp = picture_;
            return &slot;
        }
        if (!free && (slot.epoch != epoch || picture_ - slot.stamp > kIdle)) {
            free = &slot;
        }
    }
    if (!free || runWork_ >= kRunWork || !immutable(v, s, indices, c.indexCount)) {
        return nullptr;
    }
    runWork_ += c.indexCount;
    free->epoch = 0;
    unsigned i = 0;
    for (unsigned j = 0; j < kRuns; ++j) {
        float lo[3]{1e30f, 1e30f, 1e30f}, hi[3]{-1e30f, -1e30f, -1e30f};
        for (; i < Runs::end(c.indexCount, j); ++i) {
            if (indices[i] >= s.vertexCount) {
                return nullptr;
            }
            float x[3];
            std::memcpy(x, v + indices[i] * s.stride, sizeof x);
            for (unsigned k = 0; k < 3; ++k) {
                lo[k] = std::min(lo[k], x[k]);
                hi[k] = std::max(hi[k], x[k]);
            }
        }
        Box& b = free->box[j];
        for (unsigned k = 0; k < 3; ++k) {
            b.center[k] = .5f * (hi[k] + lo[k]);
            b.half[k] = hi[k] - b.center[k] + .25f + std::fabs(b.center[k]) * .0005f;
        }
    }
    free->vertices = v;
    free->indices = indices;
    free->count = c.indexCount;
    free->stride = s.stride;
    free->stamp = picture_;
    free->epoch = epoch;
    return free;
}

const Bounds::Bones* Bounds::bones(const u8* base, const Shape& s, const Group& g) {
    if (g.indexCount < 300 || g.indexCount > 24000 || !g.matrixCount ||
        g.matrixCount > native::kGroupMatrices || s.stride < 20 || s.sources) {
        return nullptr;
    }
    const u8* v = base + s.vertices;
    const auto* indices = reinterpret_cast<const u16*>(base + s.indices) + g.firstIndex;
    const unsigned epoch = videoFileEpoch(), bucket = bucketOf(indices, 8);
    Bones* free = nullptr;
    for (unsigned n = 0; n < 6; ++n) {
        Bones& slot = bones_[(bucket + n) % bones_.size()];
        if (slot.epoch == epoch && slot.indices == indices && slot.vertices == v &&
            slot.count == g.indexCount && slot.stride == s.stride && !(slot.mask >> g.matrixCount)) {
            slot.stamp = picture_;
            return &slot;
        }
        if (!free && (slot.epoch != epoch || picture_ - slot.stamp > kIdle)) {
            free = &slot;
        }
    }
    if (!free || boneWork_ >= kBoneWork || !immutable(v, s, indices, g.indexCount)) {
        return nullptr;
    }
    boneWork_ += g.indexCount;
    free->epoch = 0;
    free->mask = 0;
    for (unsigned i = 0; i < g.indexCount; ++i) {
        if (indices[i] >= s.vertexCount) {
            return nullptr;
        }
        const u8* p = v + indices[i] * s.stride;
        u16 row; // Three rows per matrix, after the position and the normal.
        std::memcpy(&row, p + 18, sizeof row);
        const unsigned k = row / 3;
        if (row % 3 || k >= g.matrixCount) {
            return nullptr;
        }
        float x[3];
        std::memcpy(x, p, sizeof x);
        // Keep the lowest corner in center and the highest corner in half.
        Box& box = free->box[k];
        const bool seen = free->mask & (1u << k);
        for (unsigned j = 0; j < 3; ++j) {
            if (!seen || x[j] < box.center[j]) {
                box.center[j] = x[j];
            }
            if (!seen || x[j] > box.half[j]) {
                box.half[j] = x[j];
            }
        }
        free->mask |= 1u << k;
    }
    for (unsigned bits = free->mask; bits; bits &= bits - 1) {
        Box& b = free->box[__builtin_ctz(bits)];
        for (unsigned j = 0; j < 3; ++j) {
            b.center[j] = .5f * (b.center[j] + b.half[j]);
            b.half[j] = b.half[j] - b.center[j] + 0.01f;
        }
    }
    free->vertices = v;
    free->indices = indices;
    free->count = g.indexCount;
    free->stride = s.stride;
    free->stamp = picture_;
    free->epoch = epoch;
    return free;
}

} // namespace citrogx
