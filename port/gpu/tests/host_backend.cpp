// SPDX-License-Identifier: MIT OR Zlib
// host_backend.cpp - gles1::GpuBackend over the CitroGX software PICA200.
// See host_backend.hpp for the model. The DVLB->words conversion mirrors
// citrogx/host/shader.cpp (shaderProgramUse) but writes into a caller buffer
// and is bounds-checked, instead of using that file's globals.
#include "host_backend.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

namespace gles1 {
namespace {

// ---- DVLB parsing (mirrors citrogx/host/shader.cpp) ----------------------

u32 wordAt(const u8* p) {
    u32 v;
    std::memcpy(&v, p, sizeof v);
    return v;
}
// First vertex slot of each output type (shader.cpp kSlot).
constexpr u8 kSlot[]{0, 4, 8, 12, 16, 14, 22, 31, 18};
constexpr u32 kNoSlot = 0x1F;

struct Writer {
    u32* words;
    unsigned room, used;
    bool ok() const { return used <= room; }
    void command(unsigned number, const u32* values, unsigned count) {
        const unsigned words = count + 1 + (~count & 1); // even length
        if (!count || room - used < words) {
            used = room + 1;
            return;
        }
        u32* out = words_ + used;
        out[0] = values[0];
        out[1] = number | 15u << 16 | (count - 1) << 20;
        std::copy(values + 1, values + count, out + 2);
        if (~count & 1) {
            out[count + 1] = 0;
        }
        used += words;
    }
    void command(unsigned number, u32 value) { command(number, &value, 1); }
    void table(unsigned index, unsigned data, const std::vector<u32>& values) {
        constexpr std::size_t kMost = 128;
        command(index, 0);
        for (std::size_t i = 0; i < values.size(); i += kMost) {
            command(data, values.data() + i, unsigned(std::min(kMost, values.size() - i)));
        }
    }
    u32* words_;
};

enum : unsigned {
    rOutputCount = 0x04F, rOutputMap = 0x050, rCodeEnd = 0x2BF, rBools = 0x2B0,
    rIntegers = 0x2B1, rEntry = 0x2BA, rOutputMask = 0x2BD, rUniformIndex = 0x2C0,
    rUniformData = 0x2C1, rCodeIndex = 0x2CB, rCodeData = 0x2CC,
    rDescriptorIndex = 0x2D5, rDescriptorData = 0x2D6,
};
enum ConstantType : u16 { ConstBool, ConstBytes, ConstFloats };

struct VertexProgramInfo {
    u32 codeCount = 0;
    const u32* code = nullptr;
    u32 descriptorCount = 0;
    const u32* descriptors = nullptr; // two words each; first used
    u32 mainOffset = 0;
    u32 constCount = 0;
    struct Const {
        u16 type, id;
        u32 data[4];
    };
    std::vector<Const> consts;
    struct Output {
        u16 type, regID;
        u8 mask;
    };
    std::vector<Output> outputs;
};

bool parseDvlb(const u8* bytes, std::size_t size, unsigned entryIndex, VertexProgramInfo& info) {
    const auto inside = [&](std::size_t at, std::size_t need) { return at <= size && need <= size - at; };
    if (!inside(0, 8) || std::memcmp(bytes, "DVLB", 4)) {
        return false;
    }
    const u32 count = wordAt(bytes + 4);
    if (!count || count > size / 4 || entryIndex >= count || !inside(8 + 4ull * count, 0x28)) {
        return false;
    }
    const u32 program = 8 + 4 * count;
    const u8* p = bytes + program;
    if (std::memcmp(p, "DVLP", 4)) {
        return false;
    }
    info.codeCount = wordAt(p + 12);
    info.code = reinterpret_cast<const u32*>(bytes + program + wordAt(p + 8));
    info.descriptorCount = wordAt(p + 20);
    info.descriptors = reinterpret_cast<const u32*>(bytes + program + wordAt(p + 16));
    if (!inside(program + wordAt(p + 8), std::size_t(info.codeCount) * 4) ||
        !inside(program + wordAt(p + 16), std::size_t(info.descriptorCount) * 8)) {
        return false;
    }
    const u32 at = wordAt(bytes + 8 + 4 * entryIndex);
    if (!inside(at, 0x40) || std::memcmp(bytes + at, "DVLE", 4)) {
        return false;
    }
    const u8* e = bytes + at;
    info.mainOffset = wordAt(e + 0x08);
    info.constCount = wordAt(e + 0x1C);
    const u8* constTable = e + wordAt(e + 0x18);
    const u32 outCount = wordAt(e + 0x2C);
    struct RawOut {
        u16 type, regID;
        u8 mask, unused[3];
    };
    const RawOut* outTable = reinterpret_cast<const RawOut*>(e + wordAt(e + 0x28));
    if (!inside(at + wordAt(e + 0x18), std::size_t(info.constCount) * sizeof(VertexProgramInfo::Const)) ||
        !inside(at + wordAt(e + 0x28), std::size_t(outCount) * sizeof(RawOut))) {
        return false;
    }
    const auto* rawConsts = reinterpret_cast<const VertexProgramInfo::Const*>(constTable);
    info.consts.assign(rawConsts, rawConsts + info.constCount);
    for (u32 i = 0; i < outCount; ++i) {
        info.outputs.push_back({outTable[i].type, outTable[i].regID, outTable[i].mask});
    }
    return true;
}

// Target pixel addressing, identical to Emitter::readPixels / Gpu rasteriser.
unsigned morton(unsigned x, unsigned y) {
    auto sp = [](unsigned v) { return (v & 1) | (v & 2) << 1 | (v & 4) << 2; };
    return sp(x) | sp(y) << 1;
}
unsigned targetIndex(unsigned tw, unsigned th, unsigned px, unsigned py) {
    const unsigned row = py < th ? th - 1 - py : py;
    return ((row >> 3) * (tw >> 3) + (px >> 3)) * 64 + morton(px & 7, row & 7);
}
unsigned formatBytes(unsigned internalFormat) {
    static constexpr unsigned kBytes[]{4, 3, 2, 2, 2};
    return internalFormat <= 4 ? kBytes[internalFormat] : 4;
}

} // namespace

// ---- Pool -----------------------------------------------------------------

void* HostBackend::Pool::take(std::size_t bytes, std::size_t alignment) {
    const auto up = [&](std::size_t at) { return (at + alignment - 1) / alignment * alignment; };
    std::size_t at = 0;
    for (const auto& [offset, used] : used) {
        if (up(at) + bytes <= offset) {
            break;
        }
        at = offset + used;
    }
    at = up(at);
    if (!bytes || at > size || bytes > size - at) {
        return nullptr;
    }
    used[at] = bytes;
    return start + at;
}
bool HostBackend::Pool::give(const void* p) {
    const auto* at = static_cast<const u8*>(p);
    return at >= start && at < start + size && used.erase(std::size_t(at - start));
}
std::size_t HostBackend::Pool::left() const {
    std::size_t bytes = size;
    for (const auto& [offset, used] : used) {
        bytes -= used;
    }
    return bytes;
}

// ---- Construction -----------------------------------------------------------

HostBackend::HostBackend() {
    arena_ = static_cast<u8*>(std::aligned_alloc(4096, kHostVramBytes + kHostLinearBytes));
    if (!arena_) {
        return; // gpu_/memory_ stay null; every call fails cleanly
    }
    bank_[0].start = arena_;
    bank_[0].size = kHostBankBytes;
    bank_[1].start = arena_ + kHostBankBytes;
    bank_[1].size = kHostBankBytes;
    linear_.start = arena_ + kHostVramBytes;
    linear_.size = kHostLinearBytes;

    memory_ = std::make_unique<pica::Memory>(1);
    memory_->map(kHostVramBase, arena_, u32(kHostVramBytes));
    memory_->map(kHostLinearBase, linear_.start, u32(kHostLinearBytes));
    gpu_ = std::make_unique<pica::Gpu>(*memory_);
    clearMemory();

    // Default bottom-screen target: RGBA8 colour in Bank A, D24S8 depth in Bank B.
    const std::size_t texels = std::size_t(256) * kBottomHwH; // 256-wide stride rows of 320
    const std::size_t colorBytes = texels * 4;
    const std::size_t depthBytes = texels * 4;
    if (void* c = bank_[0].take(colorBytes, 128)) {
        defaultColor_ = physical(c);
    }
    if (void* d = bank_[1].take(depthBytes, 128)) {
        defaultDepth_ = physical(d);
    }
}

HostBackend::~HostBackend() {
    std::free(arena_);
}

void HostBackend::clearMemory() {
    if (arena_) {
        std::memset(arena_, 0, kHostVramBytes + kHostLinearBytes);
    }
}

// ---- Memory -----------------------------------------------------------------

void* HostBackend::allocFrom(std::size_t bytes, std::size_t alignment, unsigned bankMask) {
    if (!arena_ || !bytes) {
        return nullptr;
    }
    alignment = std::max<std::size_t>(alignment, 16);
    const std::lock_guard hold(mutex_);
    if (bankMask & 4) {
        if (void* p = linear_.take(bytes, alignment)) {
            return p;
        }
    }
    // Prefer the bank with more free memory (3ds.cpp video() policy).
    const unsigned first = (bankMask & 1) && !(bankMask & 2) ? 0
        : (bankMask & 2) && !(bankMask & 1) ? 1
        : (bank_[0].left() < bank_[1].left() ? 1 : 0);
    void* p = nullptr;
    if (bankMask & (1u << first)) {
        p = bank_[first].take(bytes, alignment);
    }
    if (!p && (bankMask & (1u << (first ^ 1)))) {
        p = bank_[first ^ 1].take(bytes, alignment);
    }
    return p;
}

u32 HostBackend::allocGpuMemory(std::size_t bytes, std::size_t align, void** hostOut) {
    void* p = allocFrom(bytes, align ? align : 128, 0x3 | 4); // any bank, else linear
    if (hostOut) {
        *hostOut = p;
    }
    return p ? physical(p) : 0;
}

void HostBackend::freeGpuMemory(u32 phys, std::size_t bytes) {
    (void)bytes;
    void* p = hostPtr(phys);
    if (!p) {
        return;
    }
    const std::lock_guard hold(mutex_);
    if (!bank_[0].give(p) && !bank_[1].give(p)) {
        linear_.give(p);
    }
}

void HostBackend::flushCpuWrites(const void*, std::size_t) {
    // The model reads host memory directly; nothing to flush.
}

u32 HostBackend::physical(const void* hostPtr) const {
    if (!hostPtr || !arena_) {
        return 0;
    }
    const auto p = reinterpret_cast<std::uintptr_t>(hostPtr);
    const auto base = reinterpret_cast<std::uintptr_t>(arena_);
    if (p < base) {
        return 0;
    }
    const std::uintptr_t off = p - base;
    if (off < kHostVramBytes) {
        return kHostVramBase + u32(off);
    }
    if (off < kHostVramBytes + kHostLinearBytes) {
        return kHostLinearBase + u32(off - kHostVramBytes);
    }
    return 0;
}

void* HostBackend::hostPtr(u32 phys) const {
    if (!arena_) {
        return nullptr;
    }
    if (phys >= kHostVramBase && phys - kHostVramBase < kHostVramBytes) {
        return arena_ + (phys - kHostVramBase);
    }
    if (phys >= kHostLinearBase && phys - kHostLinearBase < kHostLinearBytes) {
        return arena_ + kHostVramBytes + (phys - kHostLinearBase);
    }
    return nullptr;
}

// ---- Targets ------------------------------------------------------------------

Target HostBackend::defaultTarget() const {
    Target t;
    t.color = defaultColor_;
    t.depth = defaultDepth_;
    t.width = u16(kBottomHwW);
    t.height = u16(kBottomHwH);
    t.format = 0; // RGBA8, internal (host unpack) numbering
    t.rotated = true;
    return t;
}

Target HostBackend::allocateTarget(u16 hardwareW, u16 hardwareH, u32 internalFormat) {
    Target t;
    t.width = hardwareW;
    t.height = hardwareH;
    t.format = internalFormat & 7;
    t.rotated = false;
    if (!hardwareW || !hardwareH) {
        return t;
    }
    const std::size_t texels = std::size_t(hardwareW) * hardwareH;
    const std::size_t colorBytes = texels * formatBytes(t.format);
    const std::size_t depthBytes = texels * 4; // D24S8
    if (void* c = allocFrom(colorBytes, 128, 0x1)) { // Bank A
        t.color = physical(c);
    } else if (void* c = allocFrom(colorBytes, 128, 0x3)) {
        t.color = physical(c);
    }
    if (void* d = allocFrom(depthBytes, 128, 0x2)) { // Bank B
        t.depth = physical(d);
    } else if (void* d = allocFrom(depthBytes, 128, 0x3)) {
        t.depth = physical(d);
    }
    return t;
}

void HostBackend::freeTarget(const Target& t) {
    if (t.color && t.color != defaultColor_) {
        freeGpuMemory(t.color, 0);
    }
    if (t.depth && t.depth != defaultDepth_) {
        freeGpuMemory(t.depth, 0);
    }
}

// ---- Submission ---------------------------------------------------------------

std::uint64_t HostBackend::submitList(const u32* words, std::size_t count) {
    if (!gpu_ || !words || !count) {
        return ++sequence_;
    }
    gpu_->list(words, count);
    return ++sequence_;
}

void HostBackend::waitCompletion(std::uint64_t) {
    // Synchronous: list() above already executed.
}

std::uint64_t HostBackend::lastCompleted() const {
    return sequence_;
}

// ---- Vertex programs ------------------------------------------------------------

unsigned HostBackend::loadVertexProgram(const void* dvlb, std::size_t bytes, unsigned entryIndex,
                                        u32* outWords, unsigned roomWords, u32* entry) {
    if (!dvlb || !outWords || !roomWords) {
        return 0;
    }
    VertexProgramInfo info;
    if (!parseDvlb(static_cast<const u8*>(dvlb), bytes, entryIndex, info)) {
        return 0;
    }
    Writer w{outWords, roomWords, 0, outWords};

    // Code table (<=128 values per command) + end marker.
    {
        std::vector<u32> code(info.code, info.code + info.codeCount);
        w.table(rCodeIndex, rCodeData, code);
        w.command(rCodeEnd, 1);
    }
    // Descriptors: every other word.
    {
        std::vector<u32> descriptors(info.descriptorCount);
        for (u32 i = 0; i < info.descriptorCount; ++i) {
            descriptors[i] = info.descriptors[2 * i];
        }
        w.table(rDescriptorIndex, rDescriptorData, descriptors);
    }
    // Constants.
    {
        u32 on = 0;
        for (const auto& c : info.consts) {
            if (c.type == ConstBool) {
                on |= (c.data[0] & 1) << c.id;
            } else if (c.type == ConstBytes) {
                w.command(rIntegers + c.id, c.data[0]);
            } else if (c.type == ConstFloats) {
                // Four 24-bit floats in three words. W first.
                const u32 packed[3]{c.data[3] << 8 | (c.data[2] >> 16 & 255),
                                    c.data[2] << 16 | (c.data[1] >> 8 & 0xFFFF),
                                    c.data[1] << 24 | (c.data[0] & 0xFFFFFF)};
                w.command(rUniformIndex, c.id);
                w.command(rUniformData, packed, 3);
            }
        }
        w.command(rBools, 0x7FFF0000 | on);
    }
    // Output map / count / mask.
    {
        std::array<u32, 16> map;
        map.fill(kNoSlot * 0x01010101u);
        u32 mask = 0;
        for (const auto& o : info.outputs) {
            if (o.regID >= map.size() || o.type >= std::size(kSlot)) {
                continue;
            }
            mask |= 1u << o.regID;
            u32 slot = kSlot[o.type];
            for (unsigned c = 0; c < 4; ++c) {
                if (o.mask >> c & 1) {
                    map[o.regID] = (map[o.regID] & ~(255u << 8 * c)) | slot++ << 8 * c;
                }
            }
        }
        unsigned used = 0;
        for (unsigned r = 0; r < map.size(); ++r) {
            if (mask >> r & 1) {
                w.command(rOutputMap + used++, map[r]);
            }
        }
        w.command(rOutputCount, used);
        w.command(rOutputMask, mask);
    }
    w.command(rEntry, 0x7FFF0000 | (info.mainOffset & 0xFFFF));
    if (!w.ok()) {
        return 0;
    }
    if (entry) {
        *entry = 0x7FFF0000 | (info.mainOffset & 0xFFFF);
    }
    return w.used;
}

// ---- Test pixel readback ---------------------------------------------------------

bool HostBackend::readPixel(const Target& t, int x, int y, u8 rgba[4]) const {
    if (!rgba || !t.color || !t.width || !t.height) {
        return false;
    }
    const void* host = hostPtr(t.color);
    if (!host) {
        return false;
    }
    unsigned px, py;
    if (t.rotated) {
        // Logical (x,y) -> hardware, identical to Emitter::readPixels.
        if (x < 0 || y < 0) {
            return false;
        }
        px = unsigned(int(t.width) - 1 - y);
        py = unsigned(int(t.height) - 1 - x);
        if (unsigned(y) >= t.width || unsigned(x) >= t.height) {
            return false;
        }
    } else {
        if (x < 0 || y < 0 || unsigned(x) >= t.width || unsigned(y) >= t.height) {
            return false;
        }
        px = unsigned(x);
        py = unsigned(y);
    }
    const unsigned idx = targetIndex(t.width, t.height, px, py);
    const auto* b = static_cast<const u8*>(host);
    const unsigned fmt = t.format & 7;
    rgba[0] = rgba[1] = rgba[2] = 0;
    rgba[3] = 255;
    switch (fmt) {
    case 0: {
        const u8* p = b + idx * 4;
        rgba[0] = p[3], rgba[1] = p[2], rgba[2] = p[1], rgba[3] = p[0];
        break;
    }
    case 1: {
        const u8* p = b + idx * 3;
        rgba[0] = p[2], rgba[1] = p[1], rgba[2] = p[0];
        break;
    }
    case 2: {
        const unsigned v = b[idx * 2] | unsigned(b[idx * 2 + 1]) << 8;
        auto w5 = [](unsigned vv) { return u8((vv << 3) | (vv >> 2)); };
        rgba[0] = w5(v >> 11), rgba[1] = w5(v >> 6 & 31), rgba[2] = w5(v >> 1 & 31);
        rgba[3] = v & 1 ? 255 : 0;
        break;
    }
    case 3: {
        const unsigned v = b[idx * 2] | unsigned(b[idx * 2 + 1]) << 8;
        auto w5 = [](unsigned vv) { return u8((vv << 3) | (vv >> 2)); };
        auto w6 = [](unsigned vv) { return u8((vv << 2) | (vv >> 4)); };
        rgba[0] = w5(v >> 11), rgba[1] = w6(v >> 5 & 63), rgba[2] = w5(v & 31);
        break;
    }
    default: {
        const unsigned v = b[idx * 2] | unsigned(b[idx * 2 + 1]) << 8;
        auto w4 = [](unsigned vv) { return u8((vv << 4) | vv); };
        rgba[0] = w4(v >> 12), rgba[1] = w4(v >> 8 & 15), rgba[2] = w4(v >> 4 & 15), rgba[3] = w4(v & 15);
        break;
    }
    }
    return true;
}

} // namespace gles1
