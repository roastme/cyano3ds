#include "video.hpp"

#include "citrogx/render.hpp"

#include <3ds.h>
#include <algorithm>
#include <atomic>
#include <iterator>

namespace citrogx {
namespace {

struct Range {
    std::uintptr_t at, end;
};

std::uintptr_t valueOf(const void* p) {
    return reinterpret_cast<std::uintptr_t>(p);
}

// Protect the sorted file ranges and invalidations with gLock.
LightLock gLock = 1;
Range gFiles[512];
unsigned gFileCount;
Range gGone[256];
unsigned gGoneCount;
bool gAllGone;
constexpr unsigned kImages = 1, kMeshes = 2;
std::atomic<unsigned> gRequested{kImages | kMeshes};
unsigned gUsed = kImages | kMeshes; // Keep the same policy for one frame.
unsigned gFileEpoch = 1;

void gone(Range r) {
    if (gGoneCount < std::size(gGone)) {
        gGone[gGoneCount++] = r;
    } else {
        gAllGone = true;
    }
}

// With gLock held, find the first range that ends after at.
unsigned firstBehind(std::uintptr_t at) {
    return unsigned(std::upper_bound(gFiles, gFiles + gFileCount, at,
                                     [](std::uintptr_t a, const Range& r) { return a < r.end; }) -
                    gFiles);
}

// Invalidate each file that overlaps the new range.
void forget(Range r) {
    const unsigned first = firstBehind(r.at);
    unsigned last = first;
    while (last < gFileCount && gFiles[last].at < r.end) {
        gone(gFiles[last++]);
    }
    if (last == first) {
        return;
    }
    std::copy(gFiles + last, gFiles + gFileCount, gFiles + first);
    gFileCount -= last - first;
}

bool holdsFile(std::uintptr_t at, u32 bytes) {
    if (!bytes || bytes > UINTPTR_MAX - at) {
        return false;
    }
    const std::uintptr_t end = at + bytes;
    LightLock_Lock(&gLock);
    const unsigned n = firstBehind(at);
    const bool holds = n < gFileCount && gFiles[n].at <= at && end <= gFiles[n].end;
    LightLock_Unlock(&gLock);
    return holds;
}

} // namespace

bool inVideoFile(const void* data, unsigned bytes) {
    return holdsFile(valueOf(data), bytes);
}
unsigned videoFileEpoch() {
    return gFileEpoch;
}

void fileLoaded(const void* at, std::size_t size) {
    const std::size_t left = device::linearLeft(at);
    if (!size || !left) {
        return;
    }
    if (size > left) {
        memoryTaken(at, size);
        return;
    }
    const Range r{valueOf(at), valueOf(at) + size};
    LightLock_Lock(&gLock);
    // Join consecutive reads of the same file.
    forget(r);
    unsigned n = firstBehind(r.at);
    if (n && gFiles[n - 1].end == r.at) {
        gFiles[n - 1].end = r.end;
    } else if (gFileCount < std::size(gFiles)) {
        std::copy_backward(gFiles + n, gFiles + gFileCount, gFiles + gFileCount + 1);
        gFiles[n] = r;
        ++gFileCount;
    }
    LightLock_Unlock(&gLock);
}

void memoryTaken(const void* at, std::size_t size) {
    if (!size) {
        return;
    }
    const Range r{valueOf(at), valueOf(at) + std::min<std::uintptr_t>(size, UINTPTR_MAX - valueOf(at))};
    LightLock_Lock(&gLock);
    if (gFileCount && r.at < gFiles[gFileCount - 1].end && r.end > gFiles[0].at) {
        forget(r);
    }
    LightLock_Unlock(&gLock);
}

void useVideoMemory(bool images, bool meshes) {
    gRequested = (images ? kImages : 0) | (meshes ? kMeshes : 0);
}

void VideoMemory::start() {
    if (piece_[0]) {
        return;
    }
    // Allocate smaller blocks if VRAM is fragmented.
    for (void*& p : piece_) {
        u32 bytes = 0;
        for (u32 want = 3 * 1024 * 1024; want >= 64 * 1024 && !p; want -= 32 * 1024) {
            if ((p = vramAlloc(want))) {
                bytes = want;
            }
        }
        if (!p) {
            break;
        }
        give(osConvertVirtToPhys(p), bytes);
    }
    copies_.reserve(kSlots / 2);
}

void VideoMemory::stop() {
    // A timeout does not release memory that the GPU can still read.
    if (device::stalled()) {
        return;
    }
    for (void*& p : piece_) {
        if (p) {
            vramFree(p), p = nullptr;
        }
    }
    gaps_.clear();
    copies_.clear();
    wishCount_ = loadCount_ = stamp_ = 0;
    numbers_ = {};
    std::fill(std::begin(slot_), std::end(slot_), 0);
    LightLock_Lock(&gLock);
    gFileCount = gGoneCount = 0;
    gAllGone = false;
    ++gFileEpoch;
    LightLock_Unlock(&gLock);
}

void VideoMemory::give(u32 at, u32 bytes) {
    numbers_.freeBytes += bytes;
    auto next =
        std::lower_bound(gaps_.begin(), gaps_.end(), at, [](const Gap& g, u32 a) { return g.at < a; });
    if (next != gaps_.begin() && (next - 1)->at + (next - 1)->bytes == at) {
        --next;
        next->bytes += bytes;
    } else {
        next = gaps_.insert(next, {at, bytes});
    }
    if (next + 1 != gaps_.end() && next->at + next->bytes == (next + 1)->at) {
        next->bytes += (next + 1)->bytes;
        gaps_.erase(next + 1);
    }
}

u32 VideoMemory::take(u32 bytes) {
    for (auto g = gaps_.begin(); g != gaps_.end(); ++g) {
        if (g->bytes < bytes) {
            continue;
        }
        const u32 at = g->at;
        g->at += bytes, g->bytes -= bytes;
        if (!g->bytes) {
            gaps_.erase(g);
        }
        numbers_.freeBytes -= bytes;
        return at;
    }
    return 0;
}

static unsigned slotOf(std::uintptr_t from) {
    return u32(from >> 4) * 2654435761u >> 21;
}

VideoMemory::Copy* VideoMemory::find(std::uintptr_t from) {
    for (unsigned s = slotOf(from);; s = (s + 1) % kSlots) {
        const unsigned n = slot_[s];
        if (!n) {
            return nullptr;
        }
        if (copies_[n - 1].from == from) {
            return &copies_[n - 1];
        }
    }
}
void VideoMemory::remember(unsigned copy) {
    unsigned s = slotOf(copies_[copy].from);
    while (slot_[s]) {
        s = (s + 1) % kSlots;
    }
    slot_[s] = std::uint16_t(copy + 1);
}
void VideoMemory::rebuild() {
    std::fill(std::begin(slot_), std::end(slot_), 0);
    numbers_.images = numbers_.meshes = numbers_.imageBytes = numbers_.meshBytes = 0;
    for (unsigned i = 0; i < copies_.size(); ++i) {
        remember(i);
        ++(copies_[i].mesh ? numbers_.meshes : numbers_.images);
        (copies_[i].mesh ? numbers_.meshBytes : numbers_.imageBytes) += copies_[i].room;
    }
}
template <class F> void VideoMemory::drop(F&& which) {
    std::size_t kept = 0;
    for (std::size_t i = 0; i < copies_.size(); ++i) {
        if (which(copies_[i])) {
            give(copies_[i].to, copies_[i].room);
        } else {
            copies_[kept++] = copies_[i];
        }
    }
    if (kept == copies_.size()) {
        return;
    }
    copies_.resize(kept);
    rebuild();
}

void VideoMemory::begin() {
    static_assert(kSlots == 1u << 11);
    ++stamp_;
    loadCount_ = 0;
    Range lost[std::size(gGone)];
    unsigned lostCount;
    bool all;
    LightLock_Lock(&gLock);
    lostCount = gGoneCount, all = gAllGone;
    std::copy(gGone, gGone + gGoneCount, lost);
    gGoneCount = 0, gAllGone = false;
    LightLock_Unlock(&gLock);
    const unsigned used = gRequested.load();
    if (lostCount || all) {
        ++gFileEpoch;
    }
    if (used != gUsed) {
        all = true, gUsed = used, wishCount_ = 0;
    }
    if (all) {
        drop([](const Copy&) { return true; });
    } else if (lostCount) {
        drop([&](const Copy& c) {
            for (unsigned i = 0; i < lostCount; ++i) {
                if (c.from < lost[i].end && c.from + c.bytes > lost[i].at) {
                    return true;
                }
            }
            return false;
        });
    }
    if (!used) {
        wishCount_ = 0;
    }

    u32 total = 0;
    for (unsigned i = 0; i < wishCount_ && loadCount_ < device::kMostLoads; ++i) {
        const Wish& w = wishes_[i];
        const u32 room = (w.bytes + kGrain - 1) & ~(kGrain - 1);
        if (total + room > kPictureBytes && total) {
            break;
        }
        const u32 transfer = (w.bytes + 15) & ~15u;
        if (find(w.from) || !holdsFile(w.from, transfer)) {
            continue;
        }
        if (w.mesh && numbers_.meshBytes + room > kMeshBytes) {
            drop([&](const Copy& c) { return c.mesh && stamp_ - c.used > kIdle; });
            if (numbers_.meshBytes + room > kMeshBytes) {
                continue;
            }
        }
        if (copies_.size() >= kSlots / 2) {
            break;
        }
        u32 to = take(room);
        if (!to) {
            drop([&](const Copy& c) { return stamp_ - c.used > kIdle; });
            if (!(to = take(room))) {
                continue;
            }
        }
        copies_.push_back({w.from, w.bytes, to, room, stamp_, w.mesh});
        remember(unsigned(copies_.size()) - 1);
        ++(w.mesh ? numbers_.meshes : numbers_.images);
        (w.mesh ? numbers_.meshBytes : numbers_.imageBytes) += room;
        loads_[loadCount_++] = {reinterpret_cast<const void*>(w.from), to, transfer};
        total += room;
    }
    wishCount_ = 0;
}

u32 VideoMemory::address(const void* p, u32 bytes, bool mesh) {
    if (!(gUsed & (mesh ? kMeshes : kImages))) {
        return device::physical(p);
    }
    // Include the prefix and padding in the 16-byte transfer range.
    const std::uintptr_t at = valueOf(p), from = at & ~std::uintptr_t{15};
    const u32 skipped = u32(at & 15);
    if (!bytes || bytes > UINTPTR_MAX - at) {
        return device::physical(p);
    }
    bytes += skipped;
    if (Copy* c = find(from)) {
        if (bytes > c->bytes) {
            return device::physical(p);
        }
        c->used = stamp_;
        return c->to + skipped;
    }
    if (bytes >= 64 && wishCount_ < kWishes && holdsFile(from, bytes)) {
        bool known = false;
        for (unsigned i = 0; i < wishCount_ && !known; ++i) {
            known = wishes_[i].from == from;
        }
        if (!known) {
            wishes_[wishCount_++] = {from, bytes, mesh};
        }
    }
    return device::physical(p);
}

u32 VideoMemory::image(const void* p, u32 bytes, bool fourBits) {
    // Keep four-bit textures in shared memory even when bound to the first unit.
    return fourBits ? device::physical(p) : address(p, bytes, false);
}
u32 VideoMemory::mesh(const void* p, u32 bytes) {
    return address(p, bytes, true);
}

} // namespace citrogx
