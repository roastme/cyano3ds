// SPDX-License-Identifier: MIT
// device_linux.cpp - citrogx::device for Linux /dev/pica (see device_linux.hpp).
//
// Threading model (mirrors src/device.cpp, N3DS SMP topology):
//   * GL thread (Core 0/1): builds command lists, calls submit().
//   * Worker thread (Core 2, render.cpp's work()): calls submitSlowly()
//     for draw-cost profiling and waitList() to recycle list memory.
//   * Submitter thread (this file): the only thread issuing /dev/pica
//     ioctls. It drains a 128-slot job ring (loads -> lists -> copies ->
//     transfer), so the three callers above overlap the hardware.
//   * waitList() waiters are woken (pthread_cond_broadcast) the moment
//     the last list of a picture completes, before the trailing PPF
//     transfer even starts - exactly like the GSP event design.
//
// Every kernel ioctl is synchronous (the kernel waits for the engine
// IRQ), so "completion" here is simply ioctl return; cmd lists, fills
// and transfers are therefore strictly ordered on the one FD. The ring
// still buys the overlap the engine relies on: submit() never blocks
// on hardware, and slow PPF readbacks run on the submitter thread.

#include "device_linux.hpp"

#include <linux/ctr_pica.h> // port/kernel/include/uapi/linux/ctr_pica.h

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <iterator>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace citrogx::device {
namespace {

using linuxDevice::Config;
using linuxDevice::Info;

constexpr unsigned kJobs = 128;              // Job ring slots (task contract).
constexpr unsigned kMaxParts = kMostParts;   // 8 (device.hpp).
constexpr unsigned kMaxLoads = kMostLoads;   // 12.
constexpr std::size_t kCopyBytes = 256u * 512u * 4u; // Largest copy target.
constexpr std::uint64_t kRefreshNs = 16666667ull; // ~60 Hz vblank synthetic clock.

// PPF flags (libctru gx.h numbering; ctr_pica.c mirrors them).
constexpr std::uint32_t kPpfVFlip = 1u << 0;
constexpr std::uint32_t kPpfOutTiled = 1u << 1;
constexpr std::uint32_t kPpfInTiled = 1u << 2;
constexpr std::uint32_t kPpfTexCopy = 1u << 3;
constexpr std::uint32_t kPpfNoTiled2Linear = 1u << 5;
constexpr std::uint32_t ppfI(std::uint32_t f) { return f << 8; }
constexpr std::uint32_t ppfO(std::uint32_t f) { return f << 12; }
constexpr std::uint32_t kFmtRgba8T = 0, kFmtRgb8T = 1, kFmtRgb565T = 2, kFmtRgba5551T = 3,
                        kFmtRgba4T = 4;

std::uint64_t nowNs() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return std::uint64_t(ts.tv_sec) * 1000000000ull + std::uint64_t(ts.tv_nsec);
}
std::uint64_t nowMs() { return nowNs() / 1000000ull; }

// ------------------------------------------------------------------ state

Config gConfig;
Info gInfo;
int gFd = -1;
void (*gReport)(const char*) = nullptr;
char gReportText[192]{};
bool gReportPending = false;
std::uint64_t gNextRefreshNs = 0;
bool gStallSinkPump = false;

std::uint8_t* gArena = nullptr;       // mmap of the FCRAM user arena.
std::size_t gArenaBytes = 0;
std::uint32_t gArenaPhys = 0;         // user_off physical base.
std::uint8_t* gVram = nullptr;        // mmap of the whole 6 MiB VRAM window.
std::size_t gVramBytes = 0;

pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t gWorkCond = PTHREAD_COND_INITIALIZER;   // Submitter wakeups.
pthread_cond_t gDoneCond = PTHREAD_COND_INITIALIZER;   // waitList() wakeups.
pthread_cond_t gRefreshCond = PTHREAD_COND_INITIALIZER;
pthread_t gSubmitter{};
bool gSubmitterLive = false;
bool gStopping = false;

bool gActive = false;
std::atomic<bool> gStalled{false};
std::atomic<unsigned> gListsDone{0};
std::atomic<unsigned> gRefreshes{0};
bool gSinkArmed = false;
unsigned gToKeep = 0;
ListSink gSink = nullptr;

unsigned gHead = 0, gTail = 0; // Ring indices (monotonic, mod kJobs).
unsigned gPictureSeq = 0;      // Serial of the newest submitted picture.
std::uint64_t gJobStartMs = 0;

// Timing accumulators, folded into gTimes when a picture is displayed.
float gListMs = 0, gCopyMs = 0, gJobMs = 0; // Last job's wall time.

Times gTimes{};
PictureTime gPendingCost{};
unsigned gShownBefore = 0;
unsigned gShownCount = 0;
std::uint64_t gStartNs = 0;

struct Question {
    std::uint16_t x{}, y{};
    std::uint32_t depth{};
    bool answered{};
};
Question gQuestions[256];
unsigned gAsked = 0;

// Targets. The extra banks stay empty in GLES/Linux mode (see header).
void* gColor = nullptr;
void* gDepth = nullptr;
void* gCopy[kCopies]{};
void* gOutlines = nullptr; // Disabled: silhouettes() returns an empty target.
void* gMistPixels = nullptr;
void* gGlowPixels[kGlows]{};
Target gScreen{}, gSilhouettes{}, gMist{}, gCopies[kCopies]{}, gGlows[kGlows]{};
std::uint32_t gColorFmt = 2; // RGBA8 (device.hpp default).
unsigned gWidth = linuxDevice::kWidth;
unsigned gHeight = linuxDevice::kHeight;
unsigned gRow = linuxDevice::kRow; // 256 texel stride of the rotated target.

// LCD ring: three linear FCRAM buffers the PPF transfer fills. capture()
// reads the newest one; there is no hardware scanout on Linux (the
// bottom-screen LCD is owned by ctr_lcd_fb, which egl_pica drives).
constexpr unsigned kLcdBuffers = 3;
void* gLcd[kLcdBuffers]{};
unsigned gLcdSerial[kLcdBuffers]{};
bool gLcdIntermediate[kLcdBuffers]{};
int gShown = -1, gPrevious = -1;
PictureTime gLcdCost[kLcdBuffers]{};

// ------------------------------------------------------- linear allocator
// Bump/free-list allocator over the mmap'ed FCRAM user arena. Frees are
// recorded and coalesced with their neighbours; the arena also serves
// render.cpp's big step/list blocks, so it must never leak on stop().

struct Block {
    std::uint32_t off{};   // Offset into gArena.
    std::uint32_t size{};  // Requested span (page rounded on free).
    bool used{};
};
Block gBlocks[512];
unsigned gBlockCount = 0;

std::size_t pageRound(std::size_t n) { return (n + 4095u) & ~std::size_t{4095}; }

void* arenaAlloc(std::size_t size, std::size_t align) {
    if (!gArena || !size) {
        return nullptr;
    }
    if (align < 16) {
        align = 16;
    }
    const std::size_t want = pageRound(size);
    // First fit over the sorted block list (coalesced on every free).
    for (unsigned i = 0; i < gBlockCount; ++i) {
        Block& b = gBlocks[i];
        if (b.used) {
            continue;
        }
        const std::size_t base = (std::size_t(b.off) + align - 1) & ~(align - 1);
        if (base + want > std::size_t(b.off) + b.size) {
            continue;
        }
        const std::uint32_t blockOff = b.off;
        const std::uint32_t blockSize = b.size;
        unsigned at = i + 1;
        if (base > blockOff && gBlockCount < std::size(gBlocks)) {
            std::memmove(&gBlocks[at + 1], &gBlocks[at], (gBlockCount - at) * sizeof(Block));
            gBlocks[at] = {blockOff, std::uint32_t(base - blockOff), false};
            ++gBlockCount;
            ++at;
        }
        b.off = std::uint32_t(base);
        b.size = blockSize - std::uint32_t(base - blockOff);
        if (base + want < std::size_t(blockOff) + blockSize && gBlockCount < std::size(gBlocks)) {
            std::memmove(&gBlocks[at + 1], &gBlocks[at], (gBlockCount - at) * sizeof(Block));
            gBlocks[at] = {std::uint32_t(base + want),
                           std::uint32_t(std::size_t(blockOff) + blockSize - (base + want)),
                           false};
            ++gBlockCount;
            b.size = std::uint32_t(want);
        } else {
            b.size = std::uint32_t(want);
        }
        b.used = true;
        return gArena + base;
    }
    return nullptr;
}

void arenaFree(void* p) {
    if (!p || !gArena) {
        return;
    }
    const auto off = std::uint32_t(static_cast<std::uint8_t*>(p) - gArena);
    for (unsigned i = 0; i < gBlockCount; ++i) {
        if (gBlocks[i].used && gBlocks[i].off == off) {
            gBlocks[i].used = false;
            // Coalesce with the next free block, then this one with prev.
            if (i + 1 < gBlockCount && !gBlocks[i + 1].used &&
                gBlocks[i].off + gBlocks[i].size == gBlocks[i + 1].off) {
                gBlocks[i].size += gBlocks[i + 1].size;
                std::memmove(&gBlocks[i + 1], &gBlocks[i + 2],
                             (gBlockCount - i - 2) * sizeof(Block));
                --gBlockCount;
            }
            if (i && !gBlocks[i - 1].used &&
                gBlocks[i - 1].off + gBlocks[i - 1].size == gBlocks[i].off) {
                gBlocks[i - 1].size += gBlocks[i].size;
                std::memmove(&gBlocks[i], &gBlocks[i + 1], (gBlockCount - i - 1) * sizeof(Block));
                --gBlockCount;
            }
            return;
        }
    }
}

[[maybe_unused]] std::size_t arenaFreeBytes() {
    std::size_t freeBytes = 0;
    for (unsigned i = 0; i < gBlockCount; ++i) {
        if (!gBlocks[i].used) {
            freeBytes += gBlocks[i].size;
        }
    }
    return freeBytes;
}

// ------------------------------------------------------------ VRAM pool
// Free-list allocator over the two free windows. Each block keeps its
// physical address (the GPU-facing handle); pointers are recovered via
// gVram + (phys - kVramBase). gVramLock serialises vramAlloc/vramFree
// against submitter-side frees are impossible (only callers free), but
// the device mutex is taken for the block-array edits regardless.

struct VBlock {
    std::uint32_t phys{};
    std::uint32_t size{};
    bool used{};
};
VBlock gVBlocks[128];
unsigned gVBlockCount = 0;
pthread_mutex_t gVramLock = PTHREAD_MUTEX_INITIALIZER;

void vramInit() {
    pthread_mutex_lock(&gVramLock);
    gVBlockCount = 0;
    gVBlocks[gVBlockCount++] = {linuxDevice::kFreeABegin, citrogx::linuxDevice::kFreeAEnd - linuxDevice::kFreeABegin, false};
    gVBlocks[gVBlockCount++] = {citrogx::linuxDevice::kFreeAEnd, linuxDevice::kFreeBEnd - citrogx::linuxDevice::kFreeAEnd, false};
    pthread_mutex_unlock(&gVramLock);
}

void vramCoalesce() {
    for (unsigned i = 0; i + 1 < gVBlockCount;) {
        if (!gVBlocks[i].used && !gVBlocks[i + 1].used &&
            gVBlocks[i].phys + gVBlocks[i].size == gVBlocks[i + 1].phys) {
            gVBlocks[i].size += gVBlocks[i + 1].size;
            std::memmove(&gVBlocks[i + 1], &gVBlocks[i + 2], (gVBlockCount - i - 2) * sizeof(VBlock));
            --gVBlockCount;
        } else {
            ++i;
        }
    }
}

void* vramTake(std::uint32_t size, std::uint32_t align, bool bankB) {
    if (!gVram || !size) {
        return nullptr;
    }
    if (align < 128) {
        align = 128;
    }
    const std::uint32_t want = std::uint32_t((std::size_t(size) + align - 1) & ~(align - 1));
    pthread_mutex_lock(&gVramLock);
    // Two passes: preferred bank first, then the other. Never span banks.
    for (unsigned pass = 0; pass < 2; ++pass) {
        const bool wantB = pass == 0 ? bankB : !bankB;
        for (unsigned i = 0; i < gVBlockCount; ++i) {
            VBlock& b = gVBlocks[i];
            if (b.used) {
                continue;
            }
            const bool isB = b.phys >= citrogx::linuxDevice::kFreeAEnd;
            if (isB != wantB) {
                continue;
            }
            const std::uint32_t base = (b.phys + align - 1) & ~(align - 1);
            if (base + want > b.phys + b.size) {
                continue;
            }
            const std::uint32_t blockPhys = b.phys;
            const std::uint32_t blockSize = b.size;
            std::uint32_t at = i + 1;
            if (base > blockPhys && gVBlockCount < std::size(gVBlocks)) {
                std::memmove(&gVBlocks[at + 1], &gVBlocks[at], (gVBlockCount - at) * sizeof(VBlock));
                gVBlocks[at] = {blockPhys, base - blockPhys, false};
                ++gVBlockCount;
                ++at;
            }
            b.phys = base;
            b.size = blockSize - (base - blockPhys);
            if (base + want < blockPhys + blockSize && gVBlockCount < std::size(gVBlocks)) {
                std::memmove(&gVBlocks[at + 1], &gVBlocks[at], (gVBlockCount - at) * sizeof(VBlock));
                gVBlocks[at] = {base + want, blockPhys + blockSize - (base + want), false};
                ++gVBlockCount;
                b.size = want;
            } else {
                b.size = want;
            }
            b.used = true;
            pthread_mutex_unlock(&gVramLock);
            return gVram + (base - linuxDevice::kVramBase);
        }
    }
    pthread_mutex_unlock(&gVramLock);
    return nullptr;
}

std::uint32_t vramPhysOf(const void* p) {
    if (!p || !gVram) {
        return 0;
    }
    const auto* q = static_cast<const std::uint8_t*>(p);
    if (q < gVram || q >= gVram + gVramBytes) {
        return 0;
    }
    return linuxDevice::kVramBase + std::uint32_t(q - gVram);
}

// ------------------------------------------------------------- job ring

enum class JobKind : u8 { Load, List, Copy, Transfer, TexCopy, Fill };
constexpr const char* kJobNames[] = {"load", "list", "copy", "transfer", "texcopy", "fill"};

struct Job {
    JobKind kind{};
    unsigned picture{};
    bool last{};            // Final list of the picture.
    // List / raw payload.
    const u32* words{};
    std::size_t count{};
    // Load / fill / copy / texcopy payload.
    std::uint32_t srcPhys{};
    std::uint32_t dstPhys{};
    std::uint32_t bytes{};
    // Copy geometry.
    std::uint32_t srcDim{}, dstDim{};
    std::uint32_t flags{};
    // Readback bookkeeping.
    void* read{};
    std::uint32_t readBytes{};
    unsigned firstQuestion{}, questions{};
    const u32* audit{};
    float buildMs{};
    bool intermediate{};
};

Job gJobs[kJobs];

// Ring helpers assume gLock held.
void ringPushLocked(const Job& j) {
    gJobs[gHead % kJobs] = j;
    ++gHead;
    ++gPictureSeq; // Reused as a monotonic submit serial below.
    pthread_cond_signal(&gWorkCond);
}

// ---------------------------------------------------------------- reports

void reportLine(const char* line) {
    void (*fn)(const char*) = nullptr;
    pthread_mutex_lock(&gLock);
    fn = gReport;
    pthread_mutex_unlock(&gLock);
    if (fn) {
        fn(line);
    }
}

void stashReport(const char* why) {
    // gLock held: remember the message; emit it after unlock so the
    // report callback never runs (or re-locks) under gLock.
    std::snprintf(gReportText, sizeof gReportText, "%s", why ? why : "citrogx_linux: GPU stalled.\n");
    gReportPending = true;
}
void takeReport(char* buf, std::size_t cap) {
    pthread_mutex_lock(&gLock);
    if (gReportPending) {
        std::snprintf(buf, cap, "%s", gReportText);
        gReportPending = false;
        gReportText[0] = 0;
    }
    pthread_mutex_unlock(&gLock);
    if (buf[0]) {
        reportLine(buf);
    }
}
void stallLocked(const char* why) {
    // gLock held. Wakes every waiter; the report is emitted unlocked.
    gStalled = true;
    pthread_cond_broadcast(&gDoneCond);
    pthread_cond_broadcast(&gWorkCond);
    pthread_cond_broadcast(&gRefreshCond);
    stashReport(why);
}

// ------------------------------------------------------------- ioctls

bool ioctlOk(const char* what, unsigned long request, void* arg) {
    if (gFd < 0) {
        return false;
    }
    if (::ioctl(gFd, request, arg) < 0) {
        char line[160];
        std::snprintf(line, sizeof line, "citrogx_linux: %s ioctl failed (%s).\n", what,
                      std::strerror(errno));
        reportLine(line);
        return false;
    }
    return true;
}

bool doFill(std::uint32_t phys, std::uint32_t size, std::uint32_t value, unsigned bits,
            unsigned engine) {
    struct pica_fill f {};
    f.dst_phys = phys;
    f.size = size;
    f.value = value;
    f.bits = bits;
    f.engine = engine;
    return ioctlOk("fill", PICA_IOC_FILL, &f);
}

bool doCopy(std::uint32_t src, std::uint32_t dst, std::uint32_t srcDim, std::uint32_t dstDim,
            std::uint32_t srcSize, std::uint32_t dstSize, std::uint32_t flags) {
    struct pica_copy c {};
    c.src_phys = src;
    c.dst_phys = dst;
    c.src_dim = srcDim;
    c.dst_dim = dstDim;
    c.src_size = srcSize;
    c.dst_size = dstSize;
    c.flags = flags;
    return ioctlOk("copy", PICA_IOC_COPY, &c);
}

bool doSubmitWords(const u32* words, std::size_t count) {
    if (count > UINT32_MAX / 4 || !words) {
        return false;
    }
#if defined(PICA_IOC_SUBMIT_EX)
    // ABI v2: physical arena submit when the kernel allows it (PS:
    // PICA_SUBMIT_ARENA_PHYS is set by Phase 1 for arena-backed lists).
    // We submit by user pointer through the v1 shape for maximum kernel
    // compatibility; the _EX variant is used only by callers that stage
    // lists in the arena (see submit() below).
    struct pica_submit s {};
    s.cmd_ptr = std::uint64_t(reinterpret_cast<std::uintptr_t>(words));
    s.cmd_size = std::uint32_t(count * 4);
    return ioctlOk("submit", PICA_IOC_SUBMIT, &s);
#else
    struct pica_submit s {};
    s.cmd_ptr = std::uint64_t(reinterpret_cast<std::uintptr_t>(words));
    s.cmd_size = std::uint32_t(count * 4);
    return ioctlOk("submit", PICA_IOC_SUBMIT, &s);
#endif
}

// Raw memory copy job (libctru "copy" GSPGPU job): a physical memcpy
// through the PPF engine in raw mode. Falls back to a linear PPF copy
// when the source is a rotated render target (see addCopy below).
bool doRawCopy(std::uint32_t src, std::uint32_t dst, std::uint32_t bytes) {
    // GX PPF raw mode: dimensions 1x1 with a byte length in src_size.
    return doCopy(src, dst, (1u << 16) | 1u, (1u << 16) | 1u, bytes, bytes,
                  ppfI(kFmtRgba8T) | ppfO(kFmtRgba8T) | kPpfTexCopy);
}

// ----------------------------------------------------------- questions

void answerAll(unsigned first, unsigned count) {
    for (unsigned n = first; n != first + count; ++n) {
        if (gAsked - n - 1 >= std::size(gQuestions)) {
            continue;
        }
        Question& q = gQuestions[n % std::size(gQuestions)];
        const std::uint32_t* p =
            static_cast<const std::uint32_t*>(gDepth) + depthWord(q.x, q.y);
        // VRAM is write-combined; drop caches are the device flush() path.
        __builtin___clear_cache(reinterpret_cast<char*>(const_cast<std::uint32_t*>(p)),
                                reinterpret_cast<char*>(const_cast<std::uint32_t*>(p) + 1));
        q.depth = 0xFFFFFFu - (*const_cast<const volatile std::uint32_t*>(p) & 0xFFFFFFu);
        q.answered = true;
    }
}

// ------------------------------------------------------------- submitter

void runJob(const Job& j) {
    bool ok = true;
    switch (j.kind) {
    case JobKind::Load:
        ok = doRawCopy(j.srcPhys, j.dstPhys, j.bytes);
        break;
    case JobKind::List:
        ok = doSubmitWords(j.words, j.count);
        break;
    case JobKind::Copy:
        ok = doCopy(j.srcPhys, j.dstPhys, j.srcDim, j.dstDim, j.bytes, j.bytes, j.flags);
        if (ok && j.read && j.readBytes) {
            flush(j.read, j.readBytes);
        }
        break;
    case JobKind::Transfer: {
        const std::uint32_t dst = j.dstPhys;
        ok = doCopy(j.srcPhys, dst, j.srcDim, j.dstDim, j.bytes, j.bytes, j.flags);
        break;
    }
    case JobKind::TexCopy:
#ifdef PICA_IOC_TEXCOPY
        {
            struct pica_texcopy t {};
            t.src_phys = j.srcPhys;
            t.dst_phys = j.dstPhys;
            t.size = j.bytes;
            t.in_dim = j.srcDim;
            t.out_dim = j.dstDim;
            t.src_size = j.bytes;
            t.dst_size = j.bytes;
            ok = ioctlOk("texcopy", PICA_IOC_TEXCOPY, &t);
        }
#else
        ok = doRawCopy(j.srcPhys, j.dstPhys, j.bytes);
#endif
        break;
    case JobKind::Fill:
        ok = doFill(j.dstPhys, j.bytes, j.srcPhys /*value*/, 32, 1);
        break;
    }
    gJobMs = float((nowMs() - gJobStartMs));
    (void)(gJobMs);
    if (!ok) {
        char line[192];
        std::snprintf(line, sizeof line, "citrogx_linux: %s job for picture %u failed.\n",
                      kJobNames[unsigned(j.kind)], j.picture);
        pthread_mutex_lock(&gLock);
        stallLocked(line);
        pthread_mutex_unlock(&gLock);
        {
            char text[192] = {};
            takeReport(text, sizeof text);
        }
        citrogx::linuxDevice::dumpStalledLists(gConfig.stallPath);
    }
}

void* submitterMain(void*) {
    pthread_mutex_lock(&gLock);
    while (!gStopping) {
        while (gHead == gTail && !gStopping && !gStalled) {
            // Stall watchdog: a job that started >stallMs ago with no
            // completion is reported here (60 Hz synthetic refresh
            // keeps waitRefresh() honest while the ring is empty).
            struct timespec ts {};
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 5000000; // 5 ms slices keep the watchdog crisp.
            if (ts.tv_nsec >= 1000000000) {
                ts.tv_nsec -= 1000000000;
                ts.tv_sec += 1;
            }
            pthread_cond_timedwait(&gWorkCond, &gLock, &ts);
        }
        if (gStopping || gStalled) {
            break;
        }
        const Job j = gJobs[gTail % kJobs];
        ++gTail;
        gJobStartMs = nowMs();
        pthread_mutex_unlock(&gLock);
        {
            char line[192] = {};
            takeReport(line, sizeof line);
        }
        runJob(j);

        pthread_mutex_lock(&gLock);
        switch (j.kind) {
        case JobKind::Load:
            gCopyMs += gJobMs;
            break;
        case JobKind::Copy:
        case JobKind::TexCopy:
        case JobKind::Fill:
            gCopyMs += gJobMs;
            break;
        case JobKind::List:
            gListMs += gJobMs;
            if (j.last) {
                answerAll(j.firstQuestion, j.questions);
                gListsDone = j.picture + 1;
                pthread_cond_broadcast(&gDoneCond);
            }
            break;
        case JobKind::Transfer: {
            // Fold the picture cost into gTimes only once displayed.
            const PictureTime cost{j.buildMs, gListMs, gCopyMs, gJobMs, j.intermediate,
                                   j.picture};
            gListMs = gCopyMs = 0;
            for (unsigned i = 0; i < kLcdBuffers; ++i) {
                if (gLcd[i] && physical(gLcd[i]) == j.dstPhys) {
                    gLcdCost[i] = cost;
                    gLcdSerial[i] = j.picture;
                    gLcdIntermediate[i] = j.intermediate;
                    gPrevious = gShown;
                    gShown = int(i);
                    ++gShownCount;
                    ++gTimes.shown;
                    gTimes.displayed = cost;
                    break;
                }
            }
            gPendingCost = cost;
            ++gRefreshes;
            pthread_cond_broadcast(&gRefreshCond);
            pthread_cond_broadcast(&gDoneCond);
            break;
        }
        }
        // Watchdog re-check happens at the top of the loop (timedwait).
    }
    pthread_mutex_unlock(&gLock);
    return nullptr;
}

// ------------------------------------------------------------ stall dump

void writeListRecord(int fd, unsigned picture, unsigned part, const u32* words,
                     std::size_t count) {
    // "CGXS" record: magic, picture, part, word count, then the words.
    std::uint32_t hdr[4] = {0x53475043u /*"CGXS"*/, picture, part,
                            std::uint32_t(count * sizeof(u32))};
    (void)!(::write(fd, hdr, sizeof hdr) == -1);
    (void)!(::write(fd, words, count * sizeof(u32)) == -1);
}

} // namespace
} // namespace citrogx::device

namespace citrogx::linuxDevice {

namespace dev = citrogx::device;
using namespace dev;

void configure(const Config& config) {
    pthread_mutex_lock(&gLock);
    gConfig = config;
    if (config.width > 0 && config.height > 0) {
        gWidth = config.width;
        gHeight = config.height;
    }
    pthread_mutex_unlock(&gLock);
}

Config config() {
    pthread_mutex_lock(&gLock);
    const Config c = gConfig;
    pthread_mutex_unlock(&gLock);
    return c;
}

Info info() {
    pthread_mutex_lock(&gLock);
    const Info i = gInfo;
    pthread_mutex_unlock(&gLock);
    return i;
}

bool stalled() { return gStalled.load(); }

unsigned jobsPending() {
    pthread_mutex_lock(&gLock);
    const unsigned n = gHead - gTail;
    pthread_mutex_unlock(&gLock);
    return n;
}

void* vramAlloc(std::size_t size, std::size_t align, bool preferBankB) {
    return vramTake(std::uint32_t(size), std::uint32_t(align), preferBankB);
}

void vramFree(void* p) {
    if (!p) {
        return;
    }
    const std::uint32_t phys = vramPhysOf(p);
    if (!phys) {
        return;
    }
    pthread_mutex_lock(&gVramLock);
    for (unsigned i = 0; i < gVBlockCount; ++i) {
        if (gVBlocks[i].used && gVBlocks[i].phys == phys) {
            gVBlocks[i].used = false;
            vramCoalesce();
            break;
        }
    }
    pthread_mutex_unlock(&gVramLock);
}

std::size_t vramFreeBytes() {
    std::size_t total = 0;
    pthread_mutex_lock(&gVramLock);
    for (unsigned i = 0; i < gVBlockCount; ++i) {
        if (!gVBlocks[i].used) {
            total += gVBlocks[i].size;
        }
    }
    pthread_mutex_unlock(&gVramLock);
    return total;
}

std::size_t vramFreeBytes(bool bankB) {
    std::size_t total = 0;
    pthread_mutex_lock(&gVramLock);
    for (unsigned i = 0; i < gVBlockCount; ++i) {
        if (!gVBlocks[i].used && (gVBlocks[i].phys >= citrogx::linuxDevice::kFreeAEnd) == bankB) {
            total += gVBlocks[i].size;
        }
    }
    pthread_mutex_unlock(&gVramLock);
    return total;
}

std::uint32_t vramPhysical(const void* p) { return vramPhysOf(p); }

bool blitToLinear(std::uint32_t srcPhys, std::uint32_t dstPhys, unsigned width, unsigned height,
                  std::uint32_t srcFmt, std::uint32_t dstFmt) {
    if (!width || !height) {
        return false;
    }
    const std::uint32_t srcDim = (height << 16) | width;
    const std::uint32_t dstDim = srcDim;
    const std::uint32_t srcBpp = srcFmt == citrogx::linuxDevice::kPpfRgba8 ? 4 : srcFmt == citrogx::linuxDevice::kPpfRgb8 ? 3 : 2;
    const std::uint32_t dstBpp = dstFmt == citrogx::linuxDevice::kPpfRgba8 ? 4 : dstFmt == citrogx::linuxDevice::kPpfRgb8 ? 3 : 2;
    return doCopy(srcPhys, dstPhys, srcDim, dstDim, width * height * srcBpp,
                  width * height * dstBpp, ppfI(srcFmt) | ppfO(dstFmt) | kPpfNoTiled2Linear);
}

bool texCopy(std::uint32_t srcPhys, std::uint32_t dstPhys, std::uint32_t size, std::uint32_t inDim,
             std::uint32_t outDim) {
#ifdef PICA_IOC_TEXCOPY
    struct pica_texcopy t {};
    t.src_phys = srcPhys;
    t.dst_phys = dstPhys;
    t.size = size;
    t.in_dim = inDim;
    t.out_dim = outDim;
    t.src_size = size;
    t.dst_size = size;
    return ioctlOk("texcopy", PICA_IOC_TEXCOPY, &t);
#else
    (void)inDim;
    (void)outDim;
    return doRawCopy(srcPhys, dstPhys, size);
#endif
}

bool fillMemory(std::uint32_t dstPhys, std::uint32_t size, std::uint32_t value, unsigned bits,
                unsigned engine) {
    return doFill(dstPhys, size, value, bits, engine);
}

bool submitRaw(const std::uint32_t* words, std::size_t count) {
    // One-shot synchronous submission; serialize against the ring.
    pthread_mutex_lock(&gLock);
    const bool busy = gHead != gTail;
    pthread_mutex_unlock(&gLock);
    if (busy) {
        // Drain first so ordering with queued lists stays total.
        while (jobsPending() && !gStalled) {
            struct timespec ts {};
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 1000000;
            if (ts.tv_nsec >= 1000000000) {
                ts.tv_nsec -= 1000000000;
                ts.tv_sec += 1;
            }
            pthread_mutex_lock(&gLock);
            pthread_cond_timedwait(&gDoneCond, &gLock, &ts);
            pthread_mutex_unlock(&gLock);
        }
        if (gStalled) {
            return false;
        }
    }
    return doSubmitWords(words, count);
}

void stallListSink(unsigned picture, unsigned part, const std::uint32_t* words,
                   std::size_t count) {
    const Config c = config();
    if (!c.stallPath || !words || !count) {
        return;
    }
    const int fd = ::open(c.stallPath, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) {
        return;
    }
    writeListRecord(fd, picture, part, words, count);
    ::fsync(fd);
    ::close(fd);
}

bool dumpStalledLists(const char* path) {
    if (!path) {
        return false;
    }
    pthread_mutex_lock(&gLock);
    const Job cur = gTail < gHead ? gJobs[gTail % kJobs] : Job{};
    const unsigned tail = gTail, head = gHead;
    pthread_mutex_unlock(&gLock);
    (void)cur;
    const int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return false;
    }
    // Header record: magic "CGXD", ring snapshot, then list records.
    // submitterMain advances gTail before runJob(), so start at tail-1
    // to include the currently-stalled job in the dump.
    const unsigned first = tail > 0 ? tail - 1 : 0;
    std::uint32_t hdr[4] = {0x44584743u /*"CGXD"*/, first, head, gListsDone.load()};
    (void)!(::write(fd, hdr, sizeof hdr) == -1);
    for (unsigned n = first; n < head && n < first + kJobs; ++n) {
        const Job& j = gJobs[n % kJobs];
        if (j.kind == JobKind::List && j.words) {
            writeListRecord(fd, j.picture, 0, j.words, j.count);
            if (j.audit) {
                writeListRecord(fd, j.picture, 10, j.audit, j.count);
            }
        }
    }
    ::fsync(fd);
    ::close(fd);
    return true;
}

} // namespace citrogx::linuxDevice

namespace citrogx::device {


// =====================================================================
// citrogx::device contract
// =====================================================================

namespace {

void release(void*& p) {
    if (p) {
        linuxDevice::vramFree(p);
        p = nullptr;
    }
}

void releaseGlows() {
    for (void*& p : gGlowPixels) {
        release(p);
    }
    std::fill(std::begin(gGlows), std::end(gGlows), Target{});
}

// Disabled in Linux/GLES mode: zeta has no silhouettes/mist/glow passes,
// and their fixed 400x240-shaped sizes do not fit the bottom screen.
void releaseBuffers() {
    for (int i = 0; i < int(kLcdBuffers); ++i) {
        if (gLcd[i]) {
            arenaFree(gLcd[i]);
            gLcd[i] = nullptr;
        }
    }
    for (void*& p : gCopy) {
        release(p);
    }
    releaseGlows();
    release(gMistPixels);
    release(gOutlines);
    release(gColor);
    release(gDepth);
    std::fill(std::begin(gCopies), std::end(gCopies), Target{});
    gScreen = gSilhouettes = gMist = {};
    gShown = -1;
    gPrevious = -1;
}

std::uint32_t colorBytesFor(std::uint32_t format) {
    // RGBA8 (format word 2 in device.hpp) keeps 4 Bpp; RGB565-style
    // targets (format 4 == RGBA4 in words) use 2 Bpp. Anything else is
    // treated as RGBA8, matching Target::format's documented default.
    const unsigned bpp = format == 4 ? 2u : 4u;
    return gRow * gWidth * bpp;
}

bool allocateBuffers() {
    gColorFmt = gConfig.colorFormat ? gConfig.colorFormat : 2;
    const std::uint32_t colorBytes = colorBytesFor(gColorFmt);
    const std::uint32_t depthBytes = citrogx::linuxDevice::kDepthBytes;
    gColor = linuxDevice::vramAlloc(colorBytes, 128, false);
    gDepth = linuxDevice::vramAlloc(depthBytes, 128, true);
    if (!gColor || !gDepth) {
        return false;
    }
    gScreen = {physical(gColor), physical(gDepth), std::uint16_t(gHeight),
               std::uint16_t(gWidth), gColorFmt};
    // Copy targets: render.cpp's Copy enum (Soft/Sharp/Depth) assumes
    // 128x256 / 256x512 / 256x512 RGBA8. On the bottom screen only the
    // Sharp-sized buffer fits the free VRAM; Soft is allocated small
    // and Depth reuses the same span. GLES mode can disable all three
    // later; for the engine contract they must exist (non-null place).
    for (unsigned i = 0; i < kCopies; ++i) {
        const unsigned w = i ? 256u : 128u, h = i ? 512u : 256u;
        void* p = linuxDevice::vramAlloc(std::size_t(w) * h * 4u, 128, i != 0);
        if (!p) {
            // Fall back to a smaller allocation so start() still succeeds
            // on a fragmented card; the painter clamps samples to it.
            p = linuxDevice::vramAlloc(128u * 256u * 4u, 128, false);
            if (!p) {
                return false;
            }
            gCopy[i] = p;
            gCopies[i] = {physical(p), gScreen.depth, 256, 128};
            continue;
        }
        gCopy[i] = p;
        gCopies[i] = {physical(p), gScreen.depth, std::uint16_t(h), std::uint16_t(w)};
    }
    // LCD ring in linear memory (ADDR translation ring via PPF transfer).
    const std::size_t lcdBytes = std::size_t(gWidth) * gHeight * 3u;
    for (unsigned i = 0; i < kLcdBuffers; ++i) {
        if (!gLcd[i]) {
            gLcd[i] = arenaAlloc(lcdBytes, 128);
            if (!gLcd[i]) {
                return false;
            }
        }
        gLcdSerial[i] = 0;
        gLcdIntermediate[i] = false;
    }
    // silhouettes()/mist()/glow() stay disabled: empty targets, null
    // places. render.cpp checks mist/glow places before use.
    gSilhouettes = {};
    gMist = {};
    return true;
}

bool validFrame(const Load* loads, unsigned loadCount, const Part* parts, unsigned count) {
    if (!parts || !count || count > kMostParts || loadCount > kMostLoads || (loadCount && !loads)) {
        return false;
    }
    for (unsigned i = 0; i < count; ++i) {
        const Part& p = parts[i];
        if (!p.words || !p.count || p.count % 4 || p.count > SIZE_MAX / sizeof(u32) - 8) {
            return false;
        }
    }
    return true;
}

void addLoad(unsigned picture, const Load& l) {
    Job j{};
    j.kind = JobKind::Load;
    j.picture = picture;
    j.srcPhys = physical(l.from);
    j.dstPhys = l.to;
    j.bytes = l.bytes;
    ringPushLocked(j);
}

void addList(unsigned picture, const u32* words, std::size_t count, bool last,
             unsigned firstQuestion, unsigned questions) {
    Job j{};
    j.kind = JobKind::List;
    j.picture = picture;
    j.last = last;
    j.words = words;
    j.count = count;
    j.firstQuestion = firstQuestion;
    j.questions = questions;
    ringPushLocked(j);
}

// Copy a screen buffer to program memory (device.cpp addCopy()).
void addCopy(unsigned picture, const Part& p) {
    if (p.after == After::Nothing || !p.to) {
        return;
    }
    Job j{};
    j.picture = picture;
    if (p.after == After::Read) {
        // Tiled color -> linear RGB565, cropped to the used rectangle.
        const std::uint32_t bytes = gWidth * gHeight * 2u;
        flush(p.to, bytes);
        j.kind = JobKind::Copy;
        j.srcPhys = physical(gColor);
        j.dstPhys = physical(p.to);
        j.srcDim = (gWidth << 16) | gRow;
        j.dstDim = (gHeight << 16) | gWidth;
        j.bytes = bytes;
        j.flags = ppfI(kFmtRgba8T) | ppfO(kFmtRgb565T) | (1u << 2);
        j.read = p.to;
        j.readBytes = bytes;
    } else if (p.after == After::ReadDepth) {
        if (!p.columns || p.first >= gWidth || p.columns > gWidth - p.first) {
            return;
        }
        const std::uint32_t bytes = p.columns * gRow * 4u;
        flush(p.to, bytes);
        j.kind = JobKind::Copy;
        j.srcPhys = physical(gDepth) + p.first * gRow * 4u;
        j.dstPhys = physical(p.to);
        j.srcDim = (1u << 16) | 1u;
        j.dstDim = (1u << 16) | 1u;
        j.bytes = bytes;
        j.flags = ppfI(kFmtRgba8T) | ppfO(kFmtRgba8T) | (1u << 3);
        j.read = p.to;
        j.readBytes = bytes;
    } else { // Keep: raw physical copy of the whole color buffer.
        const std::uint32_t bytes = colorBytesFor(gColorFmt);
        j.kind = JobKind::Copy;
        j.srcPhys = physical(gColor);
        j.dstPhys = physical(p.to);
        j.srcDim = (gWidth << 16) | gRow;
        j.dstDim = (gWidth << 16) | gRow;
        j.bytes = bytes;
        j.flags = ppfI(kFmtRgba8T) | ppfO(kFmtRgba8T) | (1u << 3);
    }
    ringPushLocked(j);
}

void addTransfer(unsigned picture, unsigned lcdIndex) {
    Job j{};
    j.kind = JobKind::Transfer;
    j.picture = picture;
    j.srcPhys = physical(gColor);
    j.dstPhys = physical(gLcd[lcdIndex]);
    j.srcDim = (gWidth << 16) | gRow;
    j.dstDim = (gHeight << 16) | gWidth;
    j.bytes = gWidth * gHeight * 3u;
    j.flags = ppfI(kFmtRgba8T) | ppfO(kFmtRgb8T) | (1u << 2);
    ringPushLocked(j);
}

// Stall check, called with timed waits so waitList() never sleeps
// forever behind a wedged engine. Mirrors device.cpp's 4 s watchdog.
void checkStallLocked() {
    if (gStalled || gHead == gTail) {
        return;
    }
    if (nowMs() - gJobStartMs <= gConfig.stallMs) {
        return;
    }
    const Job& j = gJobs[gTail % kJobs];
    char line[192];
    std::snprintf(line, sizeof line,
                  "citrogx_linux: GPU stopped: picture %u, %s job pending (%u queued).\n",
                  j.picture, kJobNames[unsigned(j.kind)], gHead - gTail);
    stallLocked(line);
    // Sink invocation never happens under gLock: snapshot and let the
    // caller pump dumpStalledLists() after unlock (see waitList).
    gStallSinkPump = true;
}

} // namespace

bool start(void (*report)(const char*), bool post) {
    (void)post; // Glow targets are disabled in Linux/GLES mode.
    pthread_mutex_lock(&gLock);
    if (gActive || gStalled) {
        pthread_mutex_unlock(&gLock);
        return false;
    }
    pthread_mutex_unlock(&gLock);

    if (gFd < 0) {
        gFd = ::open(gConfig.devicePath && gConfig.devicePath[0] ? gConfig.devicePath : "/dev/pica",
                     O_RDWR);
        if (gFd < 0) {
            if (report) {
                char line[160];
                std::snprintf(line, sizeof line, "citrogx_linux: cannot open %s.\n",
                              gConfig.devicePath ? gConfig.devicePath : "/dev/pica");
                report(line);
            }
            return false;
        }
    }
    struct pica_info raw {};
    if (::ioctl(gFd, PICA_IOC_INFO, &raw) < 0) {
        if (report) {
            report("citrogx_linux: PICA_IOC_INFO failed.\n");
        }
        ::close(gFd);
        gFd = -1;
        return false;
    }
    {
        pthread_mutex_lock(&gLock);
        gInfo = {raw.abi, raw.cmdbuf_size, raw.arena_size, raw.user_off, raw.user_size,
                 raw.vram_size, raw.arena_phys, raw.vram_phys, raw.n_fill, raw.n_copy,
                 raw.n_submit, raw.n_irq, raw.n_timeout, raw.wedged};
        gReport = report;
        pthread_mutex_unlock(&gLock);
    }
    if (raw.abi != PICA_ABI_VERSION) {
        if (report) {
            char line[128];
            std::snprintf(line, sizeof line,
                          "citrogx_linux: ABI %u, expected %u.\n", unsigned(raw.abi),
                          unsigned(PICA_ABI_VERSION));
            report(line);
        }
        ::close(gFd);
        gFd = -1;
        return false;
    }
    if (gConfig.initHardware && ::ioctl(gFd, PICA_IOC_INIT) < 0) {
        if (report) {
            report("citrogx_linux: PICA_IOC_INIT failed.\n");
        }
        ::close(gFd);
        gFd = -1;
        return false;
    }
    // Arena (FCRAM) user window.
    if (!gArena && raw.user_size) {
        void* map = ::mmap(nullptr, raw.user_size, PROT_READ | PROT_WRITE, MAP_SHARED, gFd,
                           raw.user_off);
        if (map != MAP_FAILED) {
            gArena = static_cast<std::uint8_t*>(map);
            gArenaBytes = raw.user_size;
            gArenaPhys = std::uint32_t(raw.arena_phys) + raw.user_off;
        }
    }
    // VRAM window (whole 6 MiB through the same FD).
    if (!gVram && raw.vram_size) {
        void* map = ::mmap(nullptr, raw.vram_size, PROT_READ | PROT_WRITE, MAP_SHARED, gFd,
                           raw.arena_size);
        if (map != MAP_FAILED) {
            gVram = static_cast<std::uint8_t*>(map);
            gVramBytes = raw.vram_size;
        }
    }
    if (!gArena || !gVram) {
        if (report) {
            report("citrogx_linux: cannot mmap the GPU arena or VRAM.\n");
        }
        return false;
    }
    if (!gBlockCount) {
        gBlocks[0] = {0, std::uint32_t(gArenaBytes), false};
        gBlockCount = 1;
    }
    vramInit();

    if (!allocateBuffers()) {
        releaseBuffers();
        if (report) {
            report("citrogx_linux: cannot allocate the GPU buffers.\n");
        }
        return false;
    }

    pthread_mutex_lock(&gLock);
    gHead = gTail = gAsked = 0;
    gListsDone = 0;
    gRefreshes = 0;
    gStalled = false;
    gStopping = false;
    gSinkArmed = false;
    gToKeep = 0;
    gSink = nullptr;
    gListMs = gCopyMs = gJobMs = 0;
    gTimes = {};
    gPendingCost = {};
    gShownBefore = 0;
    gShownCount = 0;
    gShown = -1;
    gPrevious = -1;
    gStartNs = nowNs();
    gNextRefreshNs = gStartNs + kRefreshNs;
    gActive = true;
    pthread_mutex_unlock(&gLock);

    if (pthread_create(&gSubmitter, nullptr, submitterMain, nullptr) != 0) {
        pthread_mutex_lock(&gLock);
        gActive = false;
        pthread_mutex_unlock(&gLock);
        releaseBuffers();
        if (report) {
            report("citrogx_linux: cannot start the submitter thread.\n");
        }
        return false;
    }
    gSubmitterLive = true;
    return true;
}

void stop() {
    pthread_mutex_lock(&gLock);
    if (!gActive) {
        pthread_mutex_unlock(&gLock);
        return;
    }
    const bool wasStalled = gStalled.load();
    pthread_mutex_unlock(&gLock);

    // Drain (bounded by the stall watchdog in submitterMain).
    const std::uint64_t deadline = nowMs() + (gConfig.stallMs ? gConfig.stallMs : 4000);
    while (!gStalled && linuxDevice::jobsPending() && nowMs() < deadline) {
        struct timespec ts {};
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 1000000;
        if (ts.tv_nsec >= 1000000000) {
            ts.tv_nsec -= 1000000000;
            ts.tv_sec += 1;
        }
        pthread_mutex_lock(&gLock);
        pthread_cond_timedwait(&gDoneCond, &gLock, &ts);
        pthread_mutex_unlock(&gLock);
    }
    pthread_mutex_lock(&gLock);
    gStopping = true;
    gActive = false;
    gSink = nullptr;
    gToKeep = 0;
    void (*savedReport)(const char*) = gReport;
    gReport = nullptr;
    pthread_cond_broadcast(&gWorkCond);
    pthread_cond_broadcast(&gDoneCond);
    pthread_mutex_unlock(&gLock);

    if (gSubmitterLive) {
        pthread_join(gSubmitter, nullptr);
        gSubmitterLive = false;
    }
    if (!wasStalled && !gStalled) {
        releaseBuffers();
        if (gArena) {
            ::munmap(gArena, gArenaBytes);
            gArena = nullptr;
            gArenaBytes = 0;
            gBlockCount = 0;
        }
        if (gVram) {
            ::munmap(gVram, gVramBytes);
            gVram = nullptr;
            gVramBytes = 0;
        }
        if (gFd >= 0) {
            ::close(gFd);
            gFd = -1;
        }
    }
    (void)savedReport;
    if (wasStalled) {
        reportLine("citrogx_linux: stopped with a stalled GPU; buffers retained.\n");
    }
}

const Target& screen() { return gScreen; }
const Target& silhouettes() { return gSilhouettes; }
void* silhouettePlace() { return gOutlines; }
const Target& mist() { return gMist; }
void* mistPlace() { return gMistPixels; }
const Target& glow(unsigned n) { return gGlows[n]; }
void* glowPlace(unsigned n) { return n < kGlows ? gGlowPixels[n] : nullptr; }
void* colorPlace() { return gColor; }
void* depthPlace() { return gDepth; }
const Target& copyTarget(unsigned n) { return gCopies[n]; }
void* copyPlace(unsigned n) { return n < kCopies ? gCopy[n] : nullptr; }

u32 physical(const void* p) {
    if (!p) {
        return 0;
    }
    if (gVram) {
        const std::uint32_t v = linuxDevice::vramPhysical(p);
        if (v) {
            return v;
        }
    }
    if (gArena) {
        const auto* q = static_cast<const std::uint8_t*>(p);
        if (q >= gArena && q < gArena + gArenaBytes) {
            return gArenaPhys + std::uint32_t(q - gArena);
        }
    }
    return 0;
}

std::size_t linearLeft(const void* p) {
    if (!p || !gArena) {
        return 0;
    }
    const auto* q = static_cast<const std::uint8_t*>(p);
    if (q < gArena || q >= gArena + gArenaBytes) {
        return 0;
    }
    return gArenaBytes - std::size_t(q - gArena);
}

void* linear(std::size_t size, std::size_t align) { return arenaAlloc(size, align); }

void releaseLinear(void* p) {
    if (p && !gStalled) {
        arenaFree(p);
    }
}

void flush(const void* p, std::size_t size) {
    if (!p || !size) {
        return;
    }
    // FCRAM user arena is write-combined (pgprot_writecombine in
    // ctr_pica.c): a cache clean is a no-op there, but the ordering
    // barriers below are what make prior CPU stores visible before
    // submit() issues its ioctl. On the host this is a plain barrier.
    __builtin___clear_cache(reinterpret_cast<char*>(const_cast<void*>(p)),
                            reinterpret_cast<char*>(const_cast<std::uint8_t*>(
                                static_cast<const std::uint8_t*>(p) + size)));
#if defined(__aarch64__) || (defined(__arm__) && defined(__ARM_ARCH) && __ARM_ARCH >= 7)
    __asm__ volatile("dsb" ::: "memory");
#elif defined(__arm__)
    // ARMv6 / ARMv6K (3DS ARM11MPCore) does not have the ARMv7 `dsb`
    // mnemonic; CP15 c7, c10, 4 is the architectural Data Synchronization
    // Barrier (accessible from User mode on ARM11MPCore).
    std::uint32_t zero = 0;
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 4" : : "r"(zero) : "memory");
#else
    std::atomic_thread_fence(std::memory_order_seq_cst);
#endif
}

void submit(unsigned picture, const Load* loads, unsigned loadCount, const Part* parts,
            unsigned count, unsigned firstQuestion, unsigned questions, float buildMs,
            bool intermediate) {
    ListSink sink = nullptr;
    pthread_mutex_lock(&gLock);
    if (!gActive || gStalled) {
        pthread_mutex_unlock(&gLock);
        return;
    }
    if (!validFrame(loads, loadCount, parts, count)) {
        stallLocked("citrogx_linux: invalid GPU frame.\n");
        pthread_mutex_unlock(&gLock);
        return;
    }
    // Space check mirrors device.cpp: loads + lists + copies + transfer.
    const unsigned need = loadCount + 2 * count + 1;
    if (gHead - gTail + need > kJobs) {
        stallLocked("citrogx_linux: GPU job ring full.\n");
        pthread_mutex_unlock(&gLock);
        return;
    }
    if (gToKeep && gSink) {
        sink = gSink;
        --gToKeep;
    }
    pthread_mutex_unlock(&gLock);

    if (sink) {
        for (unsigned i = 0; i < count; ++i) {
            sink(picture, i, parts[i].words, parts[i].count);
        }
        pthread_mutex_lock(&gLock);
        if (!gActive || gStalled) {
            pthread_mutex_unlock(&gLock);
            return;
        }
    }

    pthread_mutex_lock(&gLock);
    for (unsigned i = 0; i < loadCount; ++i) {
        addLoad(picture, loads[i]);
    }
    for (unsigned i = 0; i < count; ++i) {
        addList(picture, parts[i].words, parts[i].count, i + 1 == count, firstQuestion,
                questions);
        gJobs[(gHead - 1) % kJobs].audit = parts[i].audit;
        addCopy(picture, parts[i]);
    }
    const unsigned lcdIndex = (picture + 1) % kLcdBuffers;
    addTransfer(picture, lcdIndex);
    {
        Job& t = gJobs[(gHead - 1) % kJobs];
        t.buildMs = buildMs;
        t.intermediate = intermediate;
    }
    pthread_cond_signal(&gWorkCond);
    pthread_mutex_unlock(&gLock);
}

bool submitSlowly(unsigned picture, const Load* loads, unsigned loadCount, const Part* parts,
                  unsigned count, float* microseconds, unsigned most) {
    if (!validFrame(loads, loadCount, parts, count) || (most && !microseconds)) {
        submit(picture, loads, loadCount, parts, count);
        return false;
    }
    // Synchronously time each job by draining the ring after each one.
    // This is the profiling path render.cpp uses for draw costs; the
    // coalesced submit() path above is what gameplay runs.
    std::size_t longest = 0;
    for (unsigned i = 0; i < count; ++i) {
        longest = std::max(longest, parts[i].count);
    }
    auto* one = static_cast<u32*>(linear((longest + 8) * sizeof(u32), 16));
    if (!one) {
        submit(picture, loads, loadCount, parts, count);
        return false;
    }
    const auto drain = [&]() -> float {
        // Wait until the ring empties, then read the last job's cost.
        while (!gStalled && linuxDevice::jobsPending()) {
            struct timespec ts {};
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 500000;
            if (ts.tv_nsec >= 1000000000) {
                ts.tv_nsec -= 1000000000;
                ts.tv_sec += 1;
            }
            pthread_mutex_lock(&gLock);
            pthread_cond_timedwait(&gDoneCond, &gLock, &ts);
            pthread_mutex_unlock(&gLock);
        }
        return gJobMs * 1000.f; // microseconds, like device.cpp
    };
    const auto end = [&](std::size_t n) {
        one[n] = 1, one[n + 1] = commandHead(reg::PictureFlush, 15, 0, false);
        one[n + 2] = 0x12345678, one[n + 3] = commandHead(reg::Finalize, 15, 0, false);
        n += 4;
        while (n % 4) {
            one[n] = 0x12345678, one[n + 1] = commandHead(reg::Finalize, 15, 0, false), n += 2;
        }
        flush(one, n * 4);
        return n;
    };
    const auto run = [&](auto&& job) -> float {
        pthread_mutex_lock(&gLock);
        if (!gStalled) {
            job();
            pthread_cond_signal(&gWorkCond);
        }
        pthread_mutex_unlock(&gLock);
        return drain();
    };

    (void)drain(); // Idle.
    float empty = 1e9f;
    for (unsigned i = 0; i < 16; ++i) {
        empty = std::min(empty, run([&] { addList(picture, one, end(0), false, 0, 0); }));
    }
    for (unsigned i = 0; i < loadCount; ++i) {
        run([&] { addLoad(picture, loads[i]); });
    }
    unsigned draw = 0;
    for (unsigned i = 0; i < count; ++i) {
        const u32* w = parts[i].words;
        std::size_t from = 0, at = 0;
        bool drawn = false;
        while (!gStalled && at < parts[i].count) {
            const u32 head = w[at + 1], r = head & 0xFFFF, further = head >> 20 & 0x7FF;
            if (drawn && r != reg::StartDraw && r != reg::GeometryConfig && r != reg::GeometryConfig2 &&
                r != reg::VertexFunction && r != reg::PrimitiveConfig) {
                const std::size_t n = at - from;
                std::copy(w + from, w + at, one);
                const float ms = run([&] { addList(picture, one, end(n), false, 0, 0); });
                if (draw < most) {
                    microseconds[draw] = (ms - empty);
                }
                ++draw;
                from = at;
                drawn = false;
            }
            if (r == reg::DrawArrays || r == reg::DrawElements) {
                drawn = true;
            }
            at += 2 + further + (further & 1);
        }
        if (gStalled) {
            return false;
        }
        std::size_t n = parts[i].count - from;
        while (n >= 2 && w[from + n - 1] == commandHead(reg::Finalize, 15, 0, false)) {
            n -= 2;
        }
        std::copy(w + from, w + from + n, one);
        run([&] { addList(picture, one, end(n), i + 1 == count, 0, 0); });
        if (parts[i].after != After::Nothing) {
            run([&] { addCopy(picture, parts[i]); });
        }
    }
    run([&] { addTransfer(picture, (picture + 1) % kLcdBuffers); });
    if (gStalled) {
        return false;
    }
    releaseLinear(one);
    return true;
}

unsigned ask(unsigned x, unsigned y) {
    pthread_mutex_lock(&gLock);
    const unsigned question = gAsked++;
    gQuestions[question % std::size(gQuestions)] = {std::uint16_t(x), std::uint16_t(y), 0, false};
    pthread_mutex_unlock(&gLock);
    return question;
}

bool answer(unsigned question, u32& depth) {
    pthread_mutex_lock(&gLock);
    const Question q = gAsked - question - 1 < std::size(gQuestions)
                           ? gQuestions[question % std::size(gQuestions)]
                           : Question{};
    pthread_mutex_unlock(&gLock);
    if (q.answered) {
        depth = q.depth;
    }
    return q.answered;
}

unsigned listsDone() { return gListsDone.load(); }

bool idle() {
    pthread_mutex_lock(&gLock);
    const bool nothing = gHead == gTail;
    pthread_mutex_unlock(&gLock);
    return nothing && !gStalled;
}

bool stalled() { return gStalled.load(); }

void waitList(unsigned picture, Waiter) {
    pthread_mutex_lock(&gLock);
    while (!gStalled && int(gListsDone.load() - picture) <= 0) {
        struct timespec ts {};
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 10000000; // 10 ms slices so the watchdog runs.
        if (ts.tv_nsec >= 1000000000) {
            ts.tv_nsec -= 1000000000;
            ts.tv_sec += 1;
        }
        pthread_cond_timedwait(&gDoneCond, &gLock, &ts);
        checkStallLocked();
        const bool pump = gStallSinkPump;
        if (pump) {
            gStallSinkPump = false;
        }
        if (pump) {
            pthread_mutex_unlock(&gLock);
            {
                char text[192] = {};
                takeReport(text, sizeof text);
                if (text[0]) {
                    // already reported; sink dump below
                }
            }
            citrogx::linuxDevice::dumpStalledLists(gConfig.stallPath);
            pthread_mutex_lock(&gLock);
        }
    }
    pthread_mutex_unlock(&gLock);
}

void keepLists(ListSink sink, unsigned pictures) {
    pthread_mutex_lock(&gLock);
    gSink = sink;
    gToKeep = pictures;
    gSinkArmed = sink != nullptr;
    pthread_mutex_unlock(&gLock);
}

unsigned refreshes() { return gRefreshes.load(); }

void waitRefresh(unsigned count) {
    pthread_mutex_lock(&gLock);
    for (;;) {
        if (gStalled || int(gRefreshes.load() - count) >= 0) {
            break;
        }
        const std::uint64_t now = nowNs();
        if (!gNextRefreshNs) {
            gNextRefreshNs = now + kRefreshNs;
        }
        if (now >= gNextRefreshNs) {
            // Synthetic vblank: exactly one tick per frame interval.
            ++gRefreshes;
            gNextRefreshNs = now + kRefreshNs;
            gTimes.refreshTick = now / 1000;
            pthread_cond_broadcast(&gRefreshCond);
            continue;
        }
        struct timespec ts {};
        clock_gettime(CLOCK_REALTIME, &ts);
        const std::uint64_t remainMs = (gNextRefreshNs - now) / 1000000ull;
        const std::uint64_t sliceMs = remainMs > 16 ? 16 : (remainMs ? remainMs : 1);
        ts.tv_nsec += sliceMs * 1000000ull;
        if (ts.tv_nsec >= 1000000000) {
            ts.tv_nsec -= 1000000000;
            ts.tv_sec += 1;
        }
        pthread_cond_timedwait(&gRefreshCond, &gLock, &ts);
    }
    pthread_mutex_unlock(&gLock);
}

// Read and reset peak counters under the same lock.
Times times(bool startInterval) {
    pthread_mutex_lock(&gLock);
    if (startInterval) {
        gTimes.timed = 0;
        gTimes.peakBuild = gTimes.peakGpu = 0;
    }
    if (gTimes.shown != gShownBefore) {
        // Fold displayed costs once per picture shown (device.cpp
        // folds in onRefresh; here the transfer folds into displayed).
        const PictureTime& cost = gTimes.displayed;
        if (cost.build > 0 && cost.gpu() > 0) {
            ++gTimes.timed;
            gTimes.intermediate += cost.intermediate;
            gTimes.over10ms += cost.build > 10.f || cost.gpu() > 10.f;
            gTimes.buildUs += unsigned(cost.build * 1000.f + 0.5f);
            gTimes.gpuUs += unsigned(cost.gpu() * 1000.f + 0.5f);
            gTimes.peakBuild = std::max(gTimes.peakBuild, cost.build);
            gTimes.peakGpu = std::max(gTimes.peakGpu, cost.gpu());
        }
        gShownBefore = gTimes.shown;
    }
    Times t = gTimes;
    t.refreshTick = std::uint64_t(nowNs() / 1000ull); // microseconds
    pthread_mutex_unlock(&gLock);
    return t;
}

bool capture(std::uint8_t* rows, bool intermediate) {
    pthread_mutex_lock(&gLock);
    int n = (gActive && gShownCount) ? gShown : -1;
    if (n >= 0 && intermediate) {
        n = gPrevious;
        if (n < 0 || !gLcdIntermediate[n] || gShown < 0 ||
            gLcdIntermediate[gShown] || gLcdSerial[n] + 1 != gLcdSerial[gShown]) {
            n = -1;
        }
    }
    if (n < 0 || !rows || !gLcd[n]) {
        pthread_mutex_unlock(&gLock);
        return false;
    }
    const auto* from = static_cast<const std::uint8_t*>(gLcd[n]);
    // gLcd holds bottom-row-first BGR8 landscape rows (320x240x3),
    // written by the transfer job. rows wants the same layout.
    std::memcpy(rows, from, std::size_t(gWidth) * gHeight * 3u);
    pthread_mutex_unlock(&gLock);
    return true;
}

} // namespace citrogx::device
