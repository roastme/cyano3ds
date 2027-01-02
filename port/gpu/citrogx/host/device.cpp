// src/device.hpp on a computer. The software PICA200 completes each frame inside submit().
#include "device.hpp"
#include "picture.hpp"

#include "3ds.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <mutex>

namespace citrogx::device {
namespace {

// The sizes, the VRAM banks and the job words are those of src/device.cpp.
constexpr unsigned kLcdBuffers = 3, kRow = 256;
constexpr u32 kBufferBytes = kRow * kScreenWidth * 4, kLcdBytes = kScreenHeight * kScreenWidth * 3;
constexpr u32 kVideoPhysical = 0x18000000, kLinearPhysical = 0x20000000;

constexpr u32 kTransferJob = 0x01000103, kCopyJob = 0x01000104;
constexpr u32 kWhole = kScreenWidth << 16 | kRow, kUsed = kScreenWidth << 16 | kScreenHeight,
              kToRgb8 = 1u << 12, kToRgb565 = 2u << 12, kNarrower = 1u << 2;

std::mutex gLock;
std::condition_variable gChange;
bool gActive;
std::atomic<bool> gStalled;
std::atomic<unsigned> gListsDone;
void (*gReport)(const char*);
unsigned gRefreshes;
Times gTimes;

unsigned gScale = 1;
std::unique_ptr<pica::Memory> gMemory; // Keep both after stop(). The LCD picture stays readable.
std::unique_ptr<pica::Gpu> gGpu;

void *gColor, *gDepth, *gCopy[kCopies], *gOutlines, *gMistPixels, *gGlowPixels[kGlows];
Target gScreen, gSilhouettes, gMist, gCopies[kCopies], gGlows[kGlows];
struct Lcd {
    void* pixels;
    unsigned serial;
    bool intermediate;
} gLcd[kLcdBuffers];
unsigned gShown; // The next picture goes to the buffer after this one.

struct Question {
    u16 x, y;
    u32 depth;
    bool answered;
};
Question gQuestions[256];
unsigned gAsked;

ListSink gSink;
unsigned gToKeep;

void release(void*& p) {
    if (p) {
        vramFree(p);
    }
    p = nullptr;
}
void releaseGlows() {
    for (void*& p : gGlowPixels) {
        release(p);
    }
    std::fill(std::begin(gGlows), std::end(gGlows), Target{});
}
void releaseBuffers() {
    for (Lcd& l : gLcd) {
        if (&l != &gLcd[gShown]) {
            release(l.pixels);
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
}

void allocateGlows() {
    for (unsigned i = 0; i < kGlows; ++i) {
        const bool large = i == 0 || i == 3;
        const u16 width = large ? 128 : 64, height = large ? 256 : 128;
        gGlowPixels[i] = vramMemAlign(width * height * 4, 128);
        if (!gGlowPixels[i]) {
            releaseGlows();
            return;
        }
        gGlows[i] = {physical(gGlowPixels[i]), gScreen.depth, width, height};
    }
}
bool allocateBuffers() {
    gColor = vramAllocAt(kBufferBytes, VRAM_ALLOC_A);
    gDepth = vramAllocAt(kBufferBytes, VRAM_ALLOC_B);
    if (!gColor || !gDepth) {
        return false;
    }
    gScreen = {physical(gColor), physical(gDepth), kRow, kScreenWidth};
    for (unsigned i = 0; i < kCopies; ++i) {
        const u16 width = i ? 256 : 128, height = i ? 512 : 256;
        if (!(gCopy[i] = vramMemAlign(width * height * 4, 128))) {
            return false;
        }
        gCopies[i] = {physical(gCopy[i]), gScreen.depth, width, height};
    }
    if (!(gOutlines = vramAlloc(256 * 512 * 2))) {
        return false;
    }
    for (Lcd& l : gLcd) {
        if (!l.pixels && !(l.pixels = vramAlloc(kLcdBytes))) {
            return false;
        }
    }
    gSilhouettes = {physical(gOutlines), physical(gDepth), 256, 512, 0x00040000};
    gMistPixels = vramAlloc(4u << (kMistX + kMistY));
    if (gMistPixels) {
        gMist = {physical(gMistPixels), gScreen.depth, 1u << kMistX, 1u << kMistY};
    }
    return true;
}

void stall(const char* why) {
    void (*report)(const char*);
    {
        const std::lock_guard hold(gLock);
        gStalled = true;
        report = gReport;
    }
    gChange.notify_all();
    if (report) {
        report(why);
    }
}

void copyBytes(u32 from, u32 to, u32 bytes) {
    gGpu->job({kCopyJob, from, to, bytes, 0, 0, 1u << 3, 0});
}

void copyAfter(const Part& p) {
    if (p.after == After::Nothing || !p.to) {
        return;
    }
    const u32 to = physical(p.to);
    if (p.after == After::Read) {
        gGpu->job({kTransferJob, gScreen.color, to, kWhole, kUsed, kToRgb565 | kNarrower, 0, 0});
    } else if (p.after == After::Keep) {
        copyBytes(gScreen.color, to, kBufferBytes);
    } else if (p.columns && p.first < kScreenWidth && p.columns <= kScreenWidth - p.first) {
        copyBytes(gScreen.depth + p.first * kRow * 4, to, p.columns * kRow * 4);
    }
}

void answerAll(unsigned first, unsigned count) {
    const std::lock_guard hold(gLock);
    for (unsigned n = first; n != first + count; ++n) {
        if (gAsked - n - 1 >= std::size(gQuestions)) {
            continue;
        }
        Question& q = gQuestions[n % std::size(gQuestions)];
        const u32 word = static_cast<const u32*>(gDepth)[depthWord(q.x, q.y)];
        q.depth = 0xFFFFFF - (word & 0xFFFFFF);
        q.answered = true;
    }
}

bool validFrame(const Load* loads, unsigned loadCount, const Part* parts, unsigned count) {
    return parts && count && count <= kMostParts && loadCount <= kMostLoads && (!loadCount || loads) &&
           std::all_of(parts, parts + count,
                       [](const Part& p) { return p.words && p.count && p.count % 4 == 0; });
}

// The time of the software model says nothing about the console. Leave the costs at zero.
void present(unsigned picture, bool intermediate) {
    const unsigned next = (gShown + 1) % kLcdBuffers;
    Lcd& l = gLcd[next];
    gGpu->job(
        {kTransferJob, gScreen.color, physical(l.pixels), kWhole, kUsed, kToRgb8 | kNarrower, 0, 0});
    {
        const std::lock_guard hold(gLock);
        l.serial = picture, l.intermediate = intermediate;
        gShown = next;
        ++gTimes.shown;
        gTimes.displayed = {};
        gTimes.displayed.serial = picture;
        gTimes.displayed.intermediate = intermediate;
        gTimes.refreshTick = svcGetSystemTick();
    }
    gChange.notify_all();
}

} // namespace

bool start(void (*report)(const char*), bool post) {
    if (gActive || gStalled) {
        return false;
    }
    if (!allocateBuffers()) {
        releaseBuffers();
        if (report) {
            report("Cannot allocate the GPU buffers.\n");
        }
        return false;
    }
    if (post) {
        allocateGlows();
    }
    gMemory = std::make_unique<pica::Memory>(gScale);
    constexpr u32 kVideoBytes = 6 << 20;
    gMemory->map(kVideoPhysical, hostMemory(), kVideoBytes);
    gMemory->map(kLinearPhysical, hostMemory() + kVideoBytes, u32(hostLinearSize()));
    gGpu = std::make_unique<pica::Gpu>(*gMemory);
    const std::lock_guard hold(gLock);
    gReport = report;
    gListsDone = gRefreshes = gAsked = 0;
    gTimes = {};
    for (Lcd& l : gLcd) {
        l.serial = 0, l.intermediate = false;
    }
    gActive = true;
    return true;
}
void stop() {
    {
        const std::lock_guard hold(gLock);
        if (!gActive) {
            return;
        }
        gActive = false;
        gSink = nullptr;
        gToKeep = 0;
        gReport = nullptr;
    }
    if (!gStalled) {
        releaseBuffers();
    }
}

const Target& screen() {
    return gScreen;
}
const Target& silhouettes() {
    return gSilhouettes;
}
void* silhouettePlace() {
    return gOutlines;
}
const Target& mist() {
    return gMist;
}
void* mistPlace() {
    return gMistPixels;
}
const Target& glow(unsigned n) {
    return gGlows[n];
}
void* glowPlace(unsigned n) {
    return n < kGlows ? gGlowPixels[n] : nullptr;
}
void* colorPlace() {
    return gColor;
}
void* depthPlace() {
    return gDepth;
}
const Target& copyTarget(unsigned n) {
    return gCopies[n];
}
void* copyPlace(unsigned n) {
    return n < kCopies ? gCopy[n] : nullptr;
}

u32 physical(const void* p) {
    return osConvertVirtToPhys(p);
}
std::size_t linearLeft(const void* p) {
    const u32 at = physical(p);
    return at >= kLinearPhysical ? hostLinearSize() - (at - kLinearPhysical) : 0;
}
void* linear(std::size_t size, std::size_t align) {
    return linearMemAlign(size, align);
}
void releaseLinear(void* p) {
    if (p && !gStalled) {
        linearFree(p);
    }
}
void flush(const void*, std::size_t) {
} // The model reads the memory of the program.

void submit(unsigned picture, const Load* loads, unsigned loadCount, const Part* parts, unsigned count,
            unsigned firstQuestion, unsigned questions, float, bool intermediate) {
    if (!gActive || gStalled) {
        return;
    }
    if (!validFrame(loads, loadCount, parts, count)) {
        stall("Invalid GPU frame or full queue.\n");
        return;
    }
    ListSink sink = nullptr;
    {
        const std::lock_guard hold(gLock);
        if (gToKeep && gSink) {
            sink = gSink;
            --gToKeep;
        }
    }
    for (unsigned i = 0; sink && i < count; ++i) {
        sink(picture, i, parts[i].words, parts[i].count);
    }

    for (unsigned i = 0; i < loadCount; ++i) {
        copyBytes(physical(loads[i].from), loads[i].to, loads[i].bytes);
    }
    for (unsigned i = 0; i < count; ++i) {
        gGpu->list(parts[i].words, parts[i].count);
        copyAfter(parts[i]);
    }
    answerAll(firstQuestion, questions);
    present(picture, intermediate);
    {
        const std::lock_guard hold(gLock);
        gListsDone = picture + 1;
    }
    gChange.notify_all();
}

// No console time is available. Draw the frame and report the failure.
bool submitSlowly(unsigned picture, const Load* loads, unsigned loadCount, const Part* parts,
                  unsigned count, float*, unsigned) {
    submit(picture, loads, loadCount, parts, count);
    return false;
}

unsigned ask(unsigned x, unsigned y) {
    const std::lock_guard hold(gLock);
    gQuestions[gAsked % std::size(gQuestions)] = {u16(x), u16(y), 0, false};
    return gAsked++;
}
bool answer(unsigned question, u32& depth) {
    const std::lock_guard hold(gLock);
    if (gAsked - question - 1 >= std::size(gQuestions)) {
        return false;
    }
    const Question& q = gQuestions[question % std::size(gQuestions)];
    if (q.answered) {
        depth = q.depth;
    }
    return q.answered;
}

unsigned listsDone() {
    return gListsDone;
}
bool idle() {
    return true; // submit() draws the list before it returns.
}
void waitList(unsigned picture, Waiter) {
    std::unique_lock hold(gLock);
    gChange.wait(hold, [&] { return gStalled || int(gListsDone - picture) > 0; });
}
bool stalled() {
    return gStalled;
}
void keepLists(ListSink sink, unsigned pictures) {
    const std::lock_guard hold(gLock);
    gSink = sink;
    gToKeep = pictures;
}
Times times(bool startInterval) {
    const std::lock_guard hold(gLock);
    if (startInterval) {
        gTimes.timed = 0;
        gTimes.peakBuild = gTimes.peakGpu = 0;
    }
    return gTimes;
}

unsigned refreshes() {
    const std::lock_guard hold(gLock);
    return gRefreshes;
}
// A refresh comes with each new picture, or after 1/60 s without one.
void waitRefresh(unsigned count) {
    std::unique_lock hold(gLock);
    while (int(gRefreshes - count) < 0) {
        const unsigned shown = gTimes.shown;
        gChange.wait_for(hold, std::chrono::microseconds(16667),
                         [&] { return gTimes.shown != shown || gStalled; });
        ++gRefreshes;
    }
}

bool capture(std::uint8_t* rows, bool intermediate) {
    const std::lock_guard hold(gLock);
    const Lcd& last = gLcd[gShown];
    const Lcd& l = intermediate ? gLcd[(gShown + kLcdBuffers - 1) % kLcdBuffers] : last;
    if (!gActive || !gTimes.shown || !rows ||
        (intermediate && (!l.intermediate || last.intermediate || l.serial + 1 != last.serial))) {
        return false;
    }
    const auto* from = static_cast<const std::uint8_t*>(l.pixels);
    for (unsigned x = 0; x < kScreenWidth; ++x) {
        for (unsigned y = 0; y < kScreenHeight; ++y) {
            std::copy_n(from + (x * kScreenHeight + y) * 3, 3, rows + (y * kScreenWidth + x) * 3);
        }
    }
    return true;
}

} // namespace citrogx::device

namespace citrogx::host {

using namespace device;

void setScale(unsigned scale) {
    gScale = std::max(scale, 1u);
}
pica::Gpu* gpu() {
    return gGpu.get();
}
pica::Memory* memory() {
    return gMemory.get();
}
u32 lcdPlace() {
    const std::lock_guard hold(gLock);
    return gMemory && gTimes.shown ? physical(gLcd[gShown].pixels) : 0;
}

} // namespace citrogx::host
