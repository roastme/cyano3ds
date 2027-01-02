// SPDX-License-Identifier: MIT
// linux_gles_backend.cpp - gles1::GpuBackend over citrogx::linuxDevice.
//
// See linux_gles_backend.hpp for the pairing rationale. Summary of
// the mappings (task-brief names -> real device_linux/device symbols):
//
//   allocLinear/freeLinear -> device::linear/releaseLinear (FCRAM arena)
//   allocVram/freeVram     -> linuxDevice::vramAlloc/vramFree (free windows)
//   submitList             -> device::submit (async job ring + LCD transfer)
//   clearBuffers           -> Emitter-side clear word (gles1, not here)
//   flushToScreen          -> presentToWindow() below (PPF untile)
//   readColorBuffer        -> Emitter::readPixels via hostPtr() (VRAM mmap)
//
// Build: -std=c++20 -fno-rtti -fno-exceptions -pthread (Android cross
// build adds the armv6k/softfp flags; see build.sh).

#include "linux_gles_backend.hpp"

#include "device_linux.hpp" // citrogx::linuxDevice (port/gpu/citrogx_linux)
#include "device.hpp"       // citrogx::device (port/gpu/citrogx/src)
#include "words.hpp"        // citrogx::Words / reg (port/gpu/citrogx/src)

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <pthread.h>
#include <unistd.h>

#ifdef __arm__
// Minimal C++ allocation runtime for -nodefaultlibs Bionic builds so
// libGLES_pica.so has zero libstdc++ imports or exports.
namespace std {
const nothrow_t nothrow{};
}
void* operator new(std::size_t n) { return std::malloc(n ? n : 1); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept { return std::malloc(n ? n : 1); }
void* operator new[](std::size_t n) { return std::malloc(n ? n : 1); }
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept { return std::malloc(n ? n : 1); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
#endif

namespace pica_android {

namespace dev = citrogx::device;
namespace ldev = citrogx::linuxDevice;
using citrogx::Words;

namespace {

// Register numbers for the DVLB upload (libctru shaderProgram.c).
enum : unsigned {
    kOutputCount = 0x04F, kOutputMap = 0x050, kOutAttrMode = 0x064, kOutAttrClock = 0x06F,
    kGeostageCfg = 0x229, kVshComMode = 0x244, kVshOutTotal1 = 0x24A, kVshOutTotal2 = 0x251,
    kGshMisc0 = 0x252, kGeostageCfg2 = 0x253, kGshMisc1 = 0x254, kPrimCfg = 0x25E,
    kGshInputCfg = 0x289, kCodeEnd = 0x2BF, kBools = 0x2B0,
    kIntegers = 0x2B1, kEntry = 0x2BA, kOutputMask = 0x2BD, kUniformIndex = 0x2C0,
    kUniformData = 0x2C1, kCodeIndex = 0x2CB, kCodeData = 0x2CC,
    kDescriptorIndex = 0x2D5, kDescriptorData = 0x2D6,
};
constexpr std::uint8_t kSlot[] = {0, 4, 8, 12, 16, 14, 22, 31, 18}; // pos,quat,color,tex0,tex0W,tex1,tex2,-,view
constexpr std::uint32_t kNoSlot = 0x1F;

std::uint32_t wordAt(const unsigned char* p) {
    std::uint32_t v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

// Multi-value command to a single register (fixed-register burst, bit 31 = 0).
void commandBurst(Words& w, unsigned number, const std::uint32_t* values, unsigned count) {
    w.burst(number, values, count);
}
void table(Words& w, unsigned index, unsigned data, const std::uint32_t* values, unsigned count) {
    constexpr unsigned kMost = 128;
    w.one(index, 0);
    for (unsigned i = 0; i < count; i += kMost) {
        const unsigned n = count - i < kMost ? count - i : kMost;
        commandBurst(w, data, values + i, n);
    }
}

// Bytes per texel for a gles1 Target internal format
// (0=RGBA8, 1=RGB8, 2=RGBA5551, 3=RGB565, 4=RGBA4).
std::size_t texelBytes(u32 internalFormat) {
    switch (internalFormat & 7u) {
    case 0: return 4;
    case 1: return 3;
    case 2: case 3: case 4: return 2;
    default: return 4;
    }
}

pthread_mutex_t gLogLock = PTHREAD_MUTEX_INITIALIZER;

void logLine(const char* tag, const char* line) {
    pthread_mutex_lock(&gLogLock);
    // Deliberately NOT fprintf(stderr): android_compat.c shims
    // stderr as the fake (FILE *)2 for bionic, and on the host
    // -Bsymbolic-functions cannot redirect the fortified glibc
    // fprintf into that hidden shim, so glibc would dereference
    // address 2. Formatted output goes through snprintf + raw
    // write(2), which is safe under both libcs.
    char buf[512];
    const char* text = line && line[0] ? line : "";
    const std::size_t len = std::strlen(text);
    const bool nl = len && text[len - 1] == '\n';
    const int n = std::snprintf(buf, sizeof buf, "[%s] %s%s", tag, text, nl ? "" : "\n");
    if (n > 0) {
        const ssize_t total = n < (int)sizeof buf ? n : (int)sizeof buf - 1;
        ssize_t off = 0;
        while (off < total) {
            const ssize_t w = ::write(2, buf + off, (size_t)(total - off));
            if (w <= 0) {
                break;
            }
            off += w;
        }
    }
    pthread_mutex_unlock(&gLogLock);
}

void reportThunk(const char* line) { logLine("citrogx_linux", line); }

} // namespace

bool dumpStallLists(const char* path) {
    return ldev::dumpStalledLists(path ? path : "/sdcard/CYANO3DS/pica-stall.bin");
}

// ------------------------------------------------------------------ lifecycle

LinuxGlesBackend::LinuxGlesBackend() = default;

LinuxGlesBackend::~LinuxGlesBackend() {
    if (started_) {
        stop();
    }
}

bool LinuxGlesBackend::start(void (*report)(const char* line)) {
    if (started_) {
        return true;
    }
    ldev::Config cfg = ldev::config();
    cfg.width = ldev::kWidth;
    cfg.height = ldev::kHeight;
    cfg.colorFormat = 0; // RGBA8 screen target
    cfg.stallPath = "/sdcard/CYANO3DS/pica-stall.bin";
    cfg.initHardware = true;
    ldev::configure(cfg);

    void (*cb)(const char*) = report ? report : &reportThunk;
    if (!dev::start(cb, false)) {
        logLine("pica-backend", "citrogx_linux: device::start() failed (no /dev/pica?)\n");
        return false;
    }
    dev::keepLists(&ldev::stallListSink, 4);
    started_ = true;
    submitted_ = completed_ = 0;
    picture_ = 0;
    return true;
}

void LinuxGlesBackend::stop() {
    if (!started_) {
        return;
    }
    // Drain pending ring work so in-flight lists cannot touch freed
    // arena blocks during teardown.
    if (submitted_ > completed_) {
        waitCompletion(submitted_);
    }
    if (dev::stalled() || ldev::stalled()) {
        (void)dumpStallLists("/sdcard/CYANO3DS/pica-stall.bin");
    }
    dev::stop();
    started_ = false;
}

Telemetry LinuxGlesBackend::telemetry() const {
    Telemetry t;
    const dev::Times times = dev::times(false);
    t.buildMs = times.displayed.build;
    t.gpuMs = times.displayed.gpu();
    t.pending = ldev::jobsPending();
    t.vramFree = ldev::vramFreeBytes();
    t.submitted = submitted_;
    t.completed = completed_;
    t.stalled = dev::stalled() || ldev::stalled();
    return t;
}

// ------------------------------------------------------------------ memory

u32 LinuxGlesBackend::allocGpuMemory(std::size_t bytes, std::size_t align, void** hostOut) {
    if (hostOut) {
        *hostOut = nullptr;
    }
    if (!bytes || !started_) {
        return 0;
    }
    if (align < gles1::kGpuAlign) {
        align = gles1::kGpuAlign;
    }
    // FCRAM arena first (host-mapped, phys via device::physical).
    void* p = dev::linear(bytes, align);
    if (p) {
        const u32 phys = dev::physical(p);
        if (phys) {
            mapArena(phys, p, bytes);
            if (hostOut) {
                *hostOut = p;
            }
            return phys;
        }
        dev::releaseLinear(p);
    }
    // Arena exhausted: fall back to free VRAM windows.
    void* v = ldev::vramAlloc(bytes, align, false);
    if (v) {
        const u32 phys = ldev::vramPhysical(v);
        if (phys) {
            mapVram(phys, v, bytes);
            if (hostOut) {
                *hostOut = v;
            }
            return phys;
        }
        ldev::vramFree(v);
    }
    return 0;
}

void LinuxGlesBackend::freeGpuMemory(u32 phys, std::size_t bytes) {
    (void)bytes;
    if (!phys) {
        return;
    }
    // VRAM-backed blocks first (hostPtr knows their pointers).
    void* host = hostPtr(phys);
    if (host && ldev::vramPhysical(host) == phys) {
        unmapVram(phys);
        ldev::vramFree(host);
        return;
    }
    if (host) {
        unmapArena(phys);
        dev::releaseLinear(host);
        return;
    }
    // Unknown/arena pointer we cannot reverse: nothing safe to free.
    // (device::physical only maps forward; the arena allocator needs
    // the pointer. Callers always hold it via hostPtr() above.)
}

void LinuxGlesBackend::flushCpuWrites(const void* hostPtr_, std::size_t bytes) {
    if (hostPtr_ && bytes) {
        dev::flush(hostPtr_, bytes);
    }
}

u32 LinuxGlesBackend::physical(const void* hostPtr_) const {
    if (!hostPtr_) {
        return 0;
    }
    const u32 phys = dev::physical(hostPtr_);
    if (phys) {
        return phys;
    }
    return ldev::vramPhysical(hostPtr_);
}

void* LinuxGlesBackend::hostPtr(u32 phys) const {
    if (!phys) {
        return nullptr;
    }
    for (const VMap& m : vmap_) {
        if (m.phys && phys >= m.phys && phys - m.phys < m.bytes) {
            return static_cast<std::uint8_t*>(m.host) + (phys - m.phys);
        }
    }
    for (const VMap& m : amap_) {
        if (m.phys && phys >= m.phys && phys - m.phys < m.bytes) {
            return static_cast<std::uint8_t*>(m.host) + (phys - m.phys);
        }
    }
    return nullptr;
}

void LinuxGlesBackend::mapArena(u32 phys, void* host, std::size_t bytes) {
    for (VMap& m : amap_) {
        if (!m.phys) {
            m.phys = phys;
            m.host = host;
            m.bytes = bytes;
            return;
        }
    }
}

void LinuxGlesBackend::unmapArena(u32 phys) {
    for (VMap& m : amap_) {
        if (m.phys == phys) {
            m = VMap{};
            return;
        }
    }
}

void LinuxGlesBackend::mapVram(u32 phys, void* host, std::size_t bytes) {
    for (VMap& m : vmap_) {
        if (!m.phys) {
            m.phys = phys;
            m.host = host;
            m.bytes = bytes;
            return;
        }
    }
}

void LinuxGlesBackend::unmapVram(u32 phys) {
    for (VMap& m : vmap_) {
        if (m.phys == phys) {
            m = VMap{};
            return;
        }
    }
}

// ------------------------------------------------------------------ targets

Target LinuxGlesBackend::defaultTarget() const {
    Target t{};
    const dev::Target& s = dev::screen();
    t.color = s.color;
    t.depth = s.depth;
    t.width = s.width;   // hardware width (240: rotated stride)
    t.height = s.height; // hardware height (320)
    t.format = 0;        // gles1 RGBA8 (see backend.hpp Target note)
    t.rotated = true;
    if (t.width == 0) {
        // Device not started yet (host-check): report the bottom
        // screen geometry so the emitter's prologue sizes are sane.
        t.width = std::uint16_t(ldev::kHeight);
        t.height = std::uint16_t(ldev::kWidth);
    }
    return t;
}

Target LinuxGlesBackend::allocateTarget(u16 hardwareW, u16 hardwareH, u32 internalFormat) {
    Target t{};
    if (!hardwareW || !hardwareH || !started_) {
        return t;
    }
    const std::size_t texels = std::size_t(hardwareW) * hardwareH;
    const std::size_t colorBytes = texels * texelBytes(internalFormat);
    const std::size_t depthBytes = texels * 4; // Depth24+S8
    void* color = ldev::vramAlloc(colorBytes, gles1::kGpuAlign, false);
    if (!color) {
        return t;
    }
    void* depth = ldev::vramAlloc(depthBytes, gles1::kGpuAlign, true);
    if (!depth) {
        ldev::vramFree(color);
        return t;
    }
    t.color = ldev::vramPhysical(color);
    t.depth = ldev::vramPhysical(depth);
    t.width = hardwareW;
    t.height = hardwareH;
    t.format = internalFormat & 7u;
    t.rotated = true;
    mapVram(t.color, color, colorBytes);
    mapVram(t.depth, depth, depthBytes);
    return t;
}

void LinuxGlesBackend::freeTarget(const Target& t) {
    if (!t.color && !t.depth) {
        return;
    }
    // Never free the device-owned screen target.
    const dev::Target& s = dev::screen();
    if (t.color == s.color && t.depth == s.depth) {
        return;
    }
    if (t.color) {
        if (void* h = hostPtr(t.color)) {
            unmapVram(t.color);
            ldev::vramFree(h);
        }
    }
    if (t.depth) {
        if (void* h = hostPtr(t.depth)) {
            unmapVram(t.depth);
            ldev::vramFree(h);
        }
    }
}

// ------------------------------------------------------------------ submission

std::uint64_t LinuxGlesBackend::submitList(const u32* words, std::size_t count) {
    if (!started_ || !words || !count) {
        return 0;
    }
    // Own a copy: the ring executes asynchronously and the emitter
    // reuses its list buffer immediately. Arena memory is the right
    // home (device::submit copies nothing; j.words must outlive the
    // job). Freed after waitCompletion() in the sync path below;
    // ring mode keeps it until the picture completes (sticky leak of
    // one buffer per in-flight picture slot is bounded by drain in
    // waitCompletion; for Phase 5 we submit synchronously).
    std::size_t bytes = count * sizeof(u32);
    void* copy = dev::linear(bytes, 16);
    if (!copy) {
        return 0;
    }
    std::memcpy(copy, words, bytes);
    dev::flush(copy, bytes);

    const unsigned picture = ++picture_;
    dev::Part part{static_cast<const u32*>(copy), count, dev::After::Nothing, nullptr, 0, 0, nullptr};
    // device::submit appends its own LCD transfer after the last
    // list; harmless for GLES (egl present re-untile from VRAM), and
    // keeps ring bookkeeping (listsDone/waitRefresh) honest.
    dev::submit(picture, nullptr, 0, &part, 1, 0, 0, 0.f, false);
    ++submitted_;

    // Synchronous semantics for the emitter: drain now, then free.
    waitCompletion(submitted_);
    dev::releaseLinear(copy);
    return submitted_;
}

void LinuxGlesBackend::waitCompletion(std::uint64_t sequence) {
    if (!started_ || sequence <= completed_) {
        completed_ = sequence > completed_ ? sequence : completed_;
        return;
    }
    // device::submit serialises pictures; waitList(picture) blocks
    // until its last list finished (and times out via the stall
    // watchdog into dumpStalledLists). Map our sequence 1:1 onto the
    // device picture serial used in submitList().
    dev::waitList(unsigned(sequence), dev::Waiter::Game);
    // Transfer job may still be queued after the last list; drain
    // the ring so a following present/copy cannot race it.
    while (!dev::idle() && !dev::stalled() && !ldev::stalled()) {
        // idle() is ring-empty; waitList already returned, so one
        // more waitList on the same picture is a no-op spin guard:
        // jobsPending drains on the submitter thread.
        if (ldev::jobsPending() == 0) {
            break;
        }
        dev::waitList(unsigned(sequence), dev::Waiter::Game);
    }
    completed_ = sequence;
}

std::uint64_t LinuxGlesBackend::lastCompleted() const { return completed_; }

bool LinuxGlesBackend::isSynchronous() const { return true; }

const char* LinuxGlesBackend::name() const { return "citrogx_linux (/dev/pica)"; }

// ------------------------------------------------------------------ DVLB upload

unsigned LinuxGlesBackend::loadVertexProgram(const void* dvlb, std::size_t bytes,
                                             unsigned entryIndex, u32* outWords,
                                             unsigned roomWords, u32* entry) {
    if (!dvlb || !outWords || !roomWords || !entry || entryIndex > 0) {
        return 0;
    }
    const auto* b = static_cast<const unsigned char*>(dvlb);
    const std::size_t size = bytes;
    if (size < 8 || std::memcmp(b, "DVLB", 4)) {
        return 0;
    }
    const std::uint32_t count = wordAt(b + 4);
    if (!count || count > size / 4) {
        return 0;
    }
    const unsigned program = 8 + 4 * count;
    if (program + 0x28 > size || std::memcmp(b + program, "DVLP", 4)) {
        return 0;
    }
    const std::uint32_t codeOff = wordAt(b + program + 8), codeSize = wordAt(b + program + 12);
    const std::uint32_t descOff = wordAt(b + program + 16), descSize = wordAt(b + program + 20);
    const unsigned char* code = b + program + codeOff;
    const unsigned char* desc = b + program + descOff;
    if (codeOff + codeSize * 4 > size || descOff + descSize * 8 > size) {
        return 0;
    }
    const std::uint32_t dvleOff = wordAt(b + 8);
    if (dvleOff + 0x40 > size || std::memcmp(b + dvleOff, "DVLE", 4)) {
        return 0;
    }
    const unsigned char* e = b + dvleOff;
    const std::uint32_t mainOff = wordAt(e + 8);
    const std::uint32_t constSize = wordAt(e + 0x1C), constOff = wordAt(e + 0x18);
    const std::uint32_t outSize = wordAt(e + 0x2C), outOff = wordAt(e + 0x28);
    if (constOff + constSize * 20 > size || outOff + outSize * 8 > size) {
        return 0;
    }

    Words w(outWords, outWords + roomWords);

    // Initialize geometry engine (libctru shaderProgramConfigure).
    w.one(kGeostageCfg, 0, 0x3);
    w.one(kGeostageCfg2, 0, 0x3);
    w.one(kVshComMode, 0, 0x1);

    std::uint32_t codeWords[512];
    if (codeSize > 512) {
        return 0;
    }
    for (std::uint32_t i = 0; i < codeSize; ++i) {
        codeWords[i] = wordAt(code + 4 * i);
    }
    table(w, kCodeIndex, kCodeData, codeWords, codeSize);
    w.one(kCodeEnd, 1);

    std::uint32_t descs[128];
    if (descSize > 128) {
        return 0;
    }
    for (std::uint32_t i = 0; i < descSize; ++i) {
        descs[i] = wordAt(desc + 8 * i);
    }
    table(w, kDescriptorIndex, kDescriptorData, descs, descSize);

    std::uint32_t on = 0;
    for (std::uint32_t i = 0; i < constSize; ++i) {
        const unsigned char* c = b + dvleOff + constOff + 20 * i;
        const std::uint16_t type = std::uint16_t(c[0] | c[1] << 8);
        const std::uint16_t id = std::uint16_t(c[2] | c[3] << 8);
        const std::uint32_t data[4]{wordAt(c + 4), wordAt(c + 8), wordAt(c + 12), wordAt(c + 16)};
        if (type == 0) {
            on |= (data[0] & 1) << id;
        } else if (type == 1) {
            w.one(kIntegers + id, data[0]);
        } else if (type == 2) {
            const std::uint32_t packed[3]{data[3] << 8 | (data[2] >> 16 & 255),
                                          data[2] << 16 | (data[1] >> 8 & 0xFFFF),
                                          data[1] << 24 | (data[0] & 0xFFFFFF)};
            w.one(kUniformIndex, id);
            commandBurst(w, kUniformData, packed, 3);
        }
    }
    w.one(kBools, 0x7FFF0000u | on);

    std::uint32_t map[16];
    for (auto& m : map) {
        m = kNoSlot * 0x01010101u;
    }
    std::uint32_t mask = 0, outClock = 0, outMode = 0;
    for (std::uint32_t i = 0; i < outSize; ++i) {
        const unsigned char* o = b + dvleOff + outOff + 8 * i;
        const std::uint16_t type = std::uint16_t(o[0] | o[1] << 8);
        const std::uint16_t regID = std::uint16_t(o[2] | o[3] << 8);
        const std::uint8_t omask = o[4];
        if (regID >= 16 || type >= sizeof kSlot) {
            continue;
        }
        mask |= 1u << regID;
        switch (type) {
        case 0: if (omask & 4) outClock |= 1u << 0; break;
        case 1: outClock |= 1u << 24; break;
        case 2: outClock |= 1u << 1; break;
        case 3: outClock |= 1u << 8; outMode = 1; break;
        case 4: outClock |= 1u << 16; outMode = 1; break;
        case 5: outClock |= 1u << 9; outMode = 1; break;
        case 6: outClock |= 1u << 10; outMode = 1; break;
        case 8: outClock |= 1u << 24; break;
        default: break;
        }
        std::uint32_t slot = kSlot[type];
        for (unsigned c = 0; c < 4; ++c) {
            if (omask >> c & 1) {
                map[regID] = (map[regID] & ~(255u << 8 * c)) | slot++ << 8 * c;
            }
        }
    }
    unsigned used = 0;
    for (unsigned r = 0; r < 16; ++r) {
        if (mask >> r & 1) {
            w.one(kOutputMap + used++, map[r]);
        }
    }
    const std::uint32_t totalM1 = used ? used - 1 : 0;
    w.one(kEntry, 0x7FFF0000u | (mainOff & 0xFFFF));
    w.one(kOutputMask, mask);
    w.one(kVshOutTotal1, totalM1);
    w.one(kVshOutTotal2, totalM1);
    w.one(kPrimCfg, totalM1, 0x1);
    w.one(kOutputCount, used);
    w.one(kOutAttrMode, outMode);
    w.one(kOutAttrClock, outClock);
    w.one(kGeostageCfg, 0, 0xA);
    w.one(kGshMisc0, 0);
    w.one(kGshMisc1, 0);
    w.one(kGshInputCfg, 0xA0000000u);
    *entry = 0x7FFF0000u | (mainOff & 0xFFFF);

    if (!w.room(0) || w.size() > roomWords) {
        return 0;
    }
    return unsigned(w.size());
}

// ------------------------------------------------------------------ present

bool LinuxGlesBackend::presentToWindow(void* dstLinear, unsigned width, unsigned height) {
    if (!started_ || !dstLinear || !width || !height) {
        return false;
    }
    if (width > ldev::kWidth || height > ldev::kHeight) {
        return false;
    }
    const dev::Target& s = dev::screen();
    if (!s.color) {
        return false;
    }
    const u32 dstPhys = dev::physical(dstLinear);
    if (!dstPhys) {
        return false;
    }
    // PPF untile: rotated RGBA8 VRAM -> linear RGB565, cropped to the
    // requested landscape size. blitToLinear issues one synchronous
    // PICA copy (src is tiled by construction; NoTiled2Linear output).
    return ldev::blitToLinear(s.color, dstPhys, width, height, ldev::kPpfRgba8, ldev::kPpfRgb565);
}

u32 LinuxGlesBackend::screenColorPhys() const {
    return started_ ? dev::screen().color : 0;
}

std::size_t LinuxGlesBackend::vramFreeBytes() const {
    return ldev::vramFreeBytes();
}

} // namespace pica_android
