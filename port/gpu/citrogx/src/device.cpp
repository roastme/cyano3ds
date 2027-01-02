#include "device.hpp"

#include <3ds.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>

extern "C" {
extern u32 __ctru_linear_heap;
extern u32 __ctru_linear_heap_size;
}

namespace citrogx::device {
namespace {

constexpr unsigned kLcdBuffers = 3;
constexpr unsigned kRow = 256; // Pad each 240-pixel row for texture access.
constexpr std::size_t kBufferBytes = kRow * kScreenWidth * 4;
constexpr std::size_t kLcdBytes = kScreenHeight * kScreenWidth * 3;
constexpr double kTicksPerMs = 268111.856;
constexpr u32 kVideoPhysical = 0x18000000, kVideoVirtual = 0x1F000000;
constexpr u32 kJobEnds[]{GSPGPU_EVENT_PPF, GSPGPU_EVENT_P3D};

enum class JobKind : u8 { List, Copy, Transfer };
constexpr const char* kJobNames[]{"list", "copy", "transfer"};
struct Job {
    u32 words[8];
    u8 events; // Required completion events.
    JobKind kind;
    bool last; // Final list in this frame.
    unsigned picture;
    unsigned firstQuestion, questions;
    void* read{}; // Destination for CPU reads.
    u32 readBytes{};
    const u32* audit{};
    bool intermediate{};
    float buildMs{};
};

LightLock gLock = 1;
bool gActive;
LightEvent gListEvent[unsigned(Waiter::Count)];
unsigned gRefreshes;
constexpr unsigned kMostJobs = 2 * kMostParts + kMostLoads + 1; // Of one frame.
Job gJobs[128];
static_assert(4 * kMostJobs <= std::size(gJobs));
unsigned gHead, gTail; // Next free slot and current job.
u8 gWaiting;           // Remaining event bits for the current job.
bool gStarved;         // The transfer needs a free LCD buffer.
u64 gStarted;
std::atomic<unsigned> gListsDone;
std::atomic<bool> gStalled;
Result gSubmitError;
void (*gReport)(const char*);

void *gColor, *gDepth, *gCopy[kCopies], *gOutlines;
float gListTime, gCopyTime;
float gJobTime;
Target gScreen, gSilhouettes, gMist, gCopies[kCopies], gGlows[kGlows];
void *gMistPixels, *gGlowPixels[kGlows];
void* gLcd[kLcdBuffers];
u32 gFree; // One bit per free LCD buffer.
int gPrevious = -1, gShown = -1, gPending = -1, gFilling = -1;
int gReady[kLcdBuffers];
unsigned gReadyCount, gSwap, gShownBefore;
Times gTimes;
// Count frame costs only after the LCD displays the buffer.
PictureTime gCost[kLcdBuffers];
u32 gLinearPhysical;

struct Question {
    u16 x, y;
    u32 depth;
    bool answered;
};
Question gQuestions[256];
unsigned gAsked;

// Read depth after the last list and before the next clear.
void answerAll(unsigned first, unsigned count) {
    for (unsigned n = first; n != first + count; ++n) {
        if (gAsked - n - 1 >= std::size(gQuestions)) {
            continue;
        }
        Question& q = gQuestions[n % std::size(gQuestions)];
        const auto* p = static_cast<const u32*>(gDepth) + depthWord(q.x, q.y);
        flush(p, sizeof *p);
        q.depth = 0xFFFFFF - (*const_cast<const volatile u32*>(p) & 0xFFFFFF);
        q.answered = true;
    }
}

// Keep recent job events for the stall report.
struct Note {
    u64 tick;
    const char* what;
    unsigned number;
};
Note gNotes[24];
unsigned gNoted;
void note(const char* what, unsigned number) {
    gNotes[gNoted++ % std::size(gNotes)] = {svcGetSystemTick(), what, number};
}

float milliseconds(u64 ticks) {
    return float(double(ticks) / kTicksPerMs);
}

// Keep the current buffer until the LCD accepts its replacement.
void present() {
    if (gspIsPresentPending(GSP_SCREEN_TOP)) {
        return;
    }
    if (gPending >= 0) {
        if (gShown >= 0) {
            gFree |= 1u << gShown;
        }
        gPrevious = gShown;
        gShown = gPending;
        gPending = -1;
        ++gTimes.shown;
    }
    if (!gReadyCount) {
        return;
    }
    gPending = gReady[0];
    for (unsigned i = 1; i < gReadyCount; ++i) {
        gReady[i - 1] = gReady[i];
    }
    --gReadyCount;
    gSwap ^= 1;
    gspPresentBuffer(GSP_SCREEN_TOP, gSwap, gLcd[gPending], gLcd[gPending], kScreenHeight * 3,
                     GSP_BGR8_OES | BIT(6) | 3 << 8);
}

void reportSubmissionError(void (*report)(const char*), Result error) {
    if (!report || !R_FAILED(error)) {
        return;
    }
    char line[80];
    std::snprintf(line, sizeof line, "GPU command submission failed (0x%08x).\n", unsigned(error));
    report(line);
}

void stallLocked() {
    gStalled = true;
    for (LightEvent& e : gListEvent) {
        LightEvent_Signal(&e);
    }
}

// Submit one job. Wait for all its events before the next submission.
void kick() {
    if (gStalled || gWaiting || gHead == gTail) {
        return;
    }
    Job& j = gJobs[gTail % std::size(gJobs)];
    if (j.kind == JobKind::Transfer) {
        if (!gFree) {
            if (!gStarved) {
                gStarted = svcGetSystemTick();
            }
            gStarved = true;
            return;
        }
        gStarved = false;
        gFilling = __builtin_ctz(gFree);
        gFree &= ~(1u << gFilling);
        j.words[2] = u32(gLcd[gFilling]);
    }
    gWaiting = j.events;
    gStarted = svcGetSystemTick();
    note("start", unsigned(j.kind));
    const Result r = gspSubmitGxCommand(j.words);
    note("given", unsigned(r));
    if (R_FAILED(r)) {
        // Report the error outside the GSP callback.
        gSubmitError = r;
        stallLocked();
    }
}

void onInterrupt(void* event) {
    LightLock_Lock(&gLock);
    if (!gActive) {
        LightLock_Unlock(&gLock);
        return;
    }
    ++gTimes.interrupts[u32(event)];
    note("interrupt", u32(event));
    const u8 bit = u8(1u << u32(event));
    if (!gStalled && (gWaiting & bit)) {
        gWaiting &= u8(~bit);
        if (!gWaiting) {
            const Job& j = gJobs[gTail % std::size(gJobs)];
            const float ms = milliseconds(svcGetSystemTick() - gStarted);
            gJobTime = ms;
            switch (j.kind) {
            case JobKind::Copy:
                gCopyTime += ms;
                if (j.readBytes) {
                    flush(j.read, j.readBytes);
                }
                break;
            case JobKind::List:
                gListTime += ms;
                if (!j.last) {
                    break;
                }
                answerAll(j.firstQuestion, j.questions);
                gListsDone = j.picture + 1;
                for (LightEvent& e : gListEvent) {
                    LightEvent_Signal(&e);
                }
                break;
            case JobKind::Transfer:
                gCost[gFilling] = {j.buildMs, gListTime, gCopyTime, ms, j.intermediate, j.picture};
                gListTime = gCopyTime = 0;
                gReady[gReadyCount++] = gFilling;
                gFilling = -1;
                present();
                break;
            }
            ++gTail;
            kick();
        }
    }
    LightLock_Unlock(&gLock);
}

void onRefresh(void*) {
    LightLock_Lock(&gLock);
    if (!gActive) {
        LightLock_Unlock(&gLock);
        return;
    }
    ++gTimes.interrupts[GSPGPU_EVENT_VBlank0];
    gTimes.refreshTick = svcGetSystemTick();
    present();
    if (gTimes.shown && gTimes.shown == gShownBefore) {
        ++gTimes.late;
    }
    if (gTimes.shown != gShownBefore && gShown >= 0) {
        const PictureTime& cost = gCost[gShown];
        gTimes.displayed = cost;
        if (cost.build > 0 && cost.gpu() > 0) {
            ++gTimes.timed;
            gTimes.intermediate += cost.intermediate;
            gTimes.over10ms += cost.build > 10.f || cost.gpu() > 10.f;
            gTimes.buildUs += unsigned(cost.build * 1000.f + 0.5f);
            gTimes.gpuUs += unsigned(cost.gpu() * 1000.f + 0.5f);
            gTimes.peakBuild = std::max(gTimes.peakBuild, cost.build);
            gTimes.peakGpu = std::max(gTimes.peakGpu, cost.gpu());
        }
    }
    gShownBefore = gTimes.shown;
    if (gStarved) {
        kick();
    }
    __atomic_add_fetch(&gRefreshes, 1u, __ATOMIC_RELEASE);
    LightLock_Unlock(&gLock);
    syncArbitrateAddress(reinterpret_cast<s32*>(&gRefreshes), ARBITRATION_SIGNAL, -1);
}

void add(const Job& j) {
    gJobs[gHead % std::size(gJobs)] = j;
    ++gHead;
}

ListSink gSink;
unsigned gToKeep;

void reportStall() {
    const Job& j = gJobs[gTail % std::size(gJobs)];
    if (gSink && j.kind != JobKind::Transfer) {
        unsigned first = gTail, part = 0;
        while (first && gTail - first < kMostJobs &&
               gJobs[(first - 1) % std::size(gJobs)].picture == j.picture) {
            --first;
        }
        for (; first != gTail + 1; ++first) {
            if (const Job& l = gJobs[first % std::size(gJobs)]; l.kind == JobKind::List) {
                const u32* words = reinterpret_cast<const u32*>(l.words[1]);
                const unsigned count = l.words[2] / 4;
                if (l.audit) {
                    const bool same = !std::memcmp(words, l.audit, l.words[2]);
                    if (gReport) {
                        gReport(same ? "GPU list unchanged since submission\n"
                                     : "GPU list changed since submission; original in part + 10\n");
                    }
                    if (!same) {
                        gSink(l.picture, part + 10, l.audit, count);
                    }
                }
                gSink(l.picture, part++, words, count);
            }
        }
    }
    if (!gReport) {
        return;
    }
    const unsigned (&n)[6] = gTimes.interrupts;
    char line[160];
    std::snprintf(line, sizeof line,
                  "The GPU stopped: picture %u, %s job, interrupts %02x still to come; "
                  "seen %u %u %u %u %u %u\n",
                  j.picture, kJobNames[unsigned(j.kind)], gWaiting, n[0], n[1], n[2], n[3], n[4], n[5]);
    gReport(line);
    for (unsigned i = gNoted > std::size(gNotes) ? gNoted - std::size(gNotes) : 0; i < gNoted; ++i) {
        const Note& x = gNotes[i % std::size(gNotes)];
        std::snprintf(line, sizeof line, "  %9.3f ms ago: %s %x\n",
                      milliseconds(svcGetSystemTick() - x.tick), x.what, x.number);
        gReport(line);
    }
}

// Complete the report before either waiter observes the timeout.
void checkStallLocked() {
    if (gStalled || (!gWaiting && !gStarved) || milliseconds(svcGetSystemTick() - gStarted) <= 4000) {
        return;
    }
    reportStall();
    stallLocked();
}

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
    // The LCD still reads the last buffer. Reuse it at the next start.
    for (int i = 0; i < int(kLcdBuffers); ++i) {
        if (i != gShown) {
            release(gLcd[i]);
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

// Keep all glow targets or none.
void allocateGlows() {
    for (unsigned i = 0; i < kGlows; ++i) {
        const bool large = i == 0 || i == 3;
        const u16 width = large ? 128 : 64, height = large ? 256 : 128;
        gGlowPixels[i] = vramMemAlign(width * height * 4, 128);
        if (!gGlowPixels[i]) {
            releaseGlows();
            return;
        }
        gGlows[i] = {osConvertVirtToPhys(gGlowPixels[i]), gScreen.depth, width, height};
    }
}

bool allocateBuffers() {
    // Put color and depth in separate VRAM banks.
    gColor = vramAllocAt(kBufferBytes, VRAM_ALLOC_A);
    gDepth = vramAllocAt(kBufferBytes, VRAM_ALLOC_B);
    if (!gColor || !gDepth) {
        return false;
    }
    gScreen = {osConvertVirtToPhys(gColor), osConvertVirtToPhys(gDepth), kRow, kScreenWidth};
    for (unsigned i = 0; i < kCopies; ++i) {
        const u16 width = i ? 256 : 128, height = i ? 512 : 256;
        if (!(gCopy[i] = vramMemAlign(width * height * 4, 128))) {
            return false;
        }
        gCopies[i] = {osConvertVirtToPhys(gCopy[i]), gScreen.depth, width, height};
    }
    constexpr std::size_t kOutlineBytes = 256 * 512 * 2;
    if (!(gOutlines = vramAlloc(kOutlineBytes))) {
        return false;
    }
    for (void*& p : gLcd) {
        if (!p && !(p = vramAlloc(kLcdBytes))) {
            return false;
        }
    }
    gFree = (1u << kLcdBuffers) - 1;
    if (gShown >= 0) {
        gFree &= ~(1u << gShown);
    }
    gSilhouettes = {osConvertVirtToPhys(gOutlines), osConvertVirtToPhys(gDepth), 256, 512, 0x00040000};
    gMistPixels = vramAlloc(4u << (kMistX + kMistY));
    if (gMistPixels && !(u32(gMistPixels) & 127)) {
        gMist = {osConvertVirtToPhys(gMistPixels), gScreen.depth, 1u << kMistX, 1u << kMistY};
    } else {
        release(gMistPixels);
        gMist = {};
    }
    return true;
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
    gReport = report;
    for (LightEvent& e : gListEvent) {
        LightEvent_Init(&e, RESET_ONESHOT);
    }
    gHead = gTail = gNoted = gAsked = 0;
    gListsDone = 0;
    gWaiting = 0;
    gStarved = false;
    gPrevious = gPending = gFilling = -1;
    gReadyCount = gShownBefore = 0;
    gTimes = {};
    std::fill(std::begin(gCost), std::end(gCost), PictureTime{});
    __atomic_store_n(&gRefreshes, 0u, __ATOMIC_RELEASE);
    gLinearPhysical = osConvertVirtToPhys(reinterpret_cast<void*>(__ctru_linear_heap));
    LightLock_Lock(&gLock);
    gActive = true;
    LightLock_Unlock(&gLock);
    for (const u32 e : kJobEnds) {
        gspSetEventCallback(GSPGPU_Event(e), onInterrupt, reinterpret_cast<void*>(e), false);
    }
    gspSetEventCallback(GSPGPU_EVENT_VBlank0, onRefresh, nullptr, false);
    return true;
}

void stop() {
    // The last list can finish before its transfer and display swap.
    const u64 startTick = svcGetSystemTick();
    LightLock_Lock(&gLock);
    if (!gActive) {
        LightLock_Unlock(&gLock);
        return;
    }
    bool timedOut = false;
    while (!gStalled && (gTail != gHead || gPending >= 0 || gReadyCount)) {
        if (milliseconds(svcGetSystemTick() - startTick) > 4000) {
            timedOut = true;
            stallLocked();
            break;
        }
        LightLock_Unlock(&gLock);
        svcSleepThread(200'000);
        LightLock_Lock(&gLock);
    }
    gActive = false;
    gSink = nullptr;
    gToKeep = 0;
    const auto report = gReport;
    const Result error = gSubmitError;
    gSubmitError = 0;
    gReport = nullptr;
    LightLock_Unlock(&gLock);
    gspSetEventCallback(GSPGPU_EVENT_VBlank0, nullptr, nullptr, false);
    for (const u32 e : kJobEnds) {
        gspSetEventCallback(GSPGPU_Event(e), nullptr, nullptr, false);
    }
    if (!gStalled) {
        releaseBuffers();
    }
    if (report && timedOut) {
        report("GPU shutdown timed out. Buffers retained.\n");
    }
    reportSubmissionError(report, error);
}

const Target& screen() {
    return gScreen;
}
const Target& silhouettes() {
    return gSilhouettes;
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
void* silhouettePlace() {
    return gOutlines;
}
const Target& copyTarget(unsigned n) {
    return gCopies[n];
}
void* copyPlace(unsigned n) {
    return n < kCopies ? gCopy[n] : nullptr;
}

u32 physical(const void* p) {
    const u32 v = u32(p), offset = v - __ctru_linear_heap;
    return offset < __ctru_linear_heap_size ? offset + gLinearPhysical : osConvertVirtToPhys(p);
}
std::size_t linearLeft(const void* p) {
    const u32 offset = u32(p) - __ctru_linear_heap;
    return offset < __ctru_linear_heap_size ? __ctru_linear_heap_size - offset : 0;
}
void* linear(std::size_t size, std::size_t align) {
    return linearMemAlign(size, align);
}
void releaseLinear(void* p) {
    if (p && !gStalled) {
        linearFree(p);
    }
}
void flush(const void* p, std::size_t size) {
    if (size && R_FAILED(svcFlushProcessDataCache(CUR_PROCESS_HANDLE, u32(p), size))) {
        GSPGPU_FlushDataCache(p, size);
    }
}

namespace {

constexpr u32 kWhole = kScreenWidth << 16 | kRow, kToRgb8 = 1u << 12, kToRgb565 = 2u << 12;
constexpr u32 kUsed = kScreenWidth << 16 | kScreenHeight,
              kNarrower = 1u << 2; // Skip the 16 padding pixels.

void addLoad(unsigned picture, const Load& l) {
    add({{0x01000104, u32(l.from), l.to - kVideoPhysical + kVideoVirtual, l.bytes, 0, 0, 1u << 3, 0},
         1u << GSPGPU_EVENT_PPF,
         JobKind::Copy,
         false,
         picture,
         0,
         0});
}
void addList(unsigned picture, const u32* words, std::size_t count, bool last, unsigned firstQuestion,
             unsigned questions) {
    add({{0x01000101, u32(words), count * 4, 0, 0, 0, 0, 0},
         1u << GSPGPU_EVENT_P3D,
         JobKind::List,
         last,
         picture,
         firstQuestion,
         questions});
}
// Copy a screen buffer to memory of the program.
void addCopy(unsigned picture, const Part& p) {
    const u32 color = u32(gColor), depth = u32(gDepth);
    if (p.after == After::Nothing || !p.to) {
        return;
    }
    if (p.after == After::Read) {
        constexpr u32 bytes = kScreenWidth * kScreenHeight * 2;
        flush(p.to, bytes);
        add({{0x01000103, color, u32(p.to), kWhole, kUsed, kToRgb565 | kNarrower, 0, 0},
             1u << GSPGPU_EVENT_PPF,
             JobKind::Copy,
             false,
             picture,
             0,
             0,
             p.to,
             bytes});
    } else if (p.after == After::ReadDepth) {
        if (!p.columns || p.first >= kScreenWidth || p.columns > kScreenWidth - p.first) {
            return;
        }
        const u32 bytes = p.columns * kRow * 4;
        flush(p.to, bytes);
        add({{0x01000104, depth + p.first * kRow * 4, u32(p.to), bytes, 0, 0, 1u << 3, 0},
             1u << GSPGPU_EVENT_PPF,
             JobKind::Copy,
             false,
             picture,
             0,
             0,
             p.to,
             bytes});
    } else {
        add({{0x01000104, color, u32(p.to), kBufferBytes, 0, 0, 1u << 3, 0},
             1u << GSPGPU_EVENT_PPF,
             JobKind::Copy,
             false,
             picture,
             0,
             0});
    }
}
void addTransfer(unsigned picture) {
    add({{0x01000103, u32(gColor), 0, kWhole, kUsed, kToRgb8 | kNarrower, 0, 0},
         1u << GSPGPU_EVENT_PPF,
         JobKind::Transfer,
         false,
         picture,
         0,
         0});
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

} // namespace

void submit(unsigned picture, const Load* loads, unsigned loadCount, const Part* parts, unsigned count,
            unsigned firstQuestion, unsigned questions, float buildMs, bool intermediate) {
    LightLock_Lock(&gLock);
    if (!gActive || gStalled) {
        LightLock_Unlock(&gLock);
        return;
    }
    if (!validFrame(loads, loadCount, parts, count) ||
        gHead - gTail + 1 + loadCount + 2 * count > std::size(gJobs)) {
        const auto report = gReport;
        stallLocked();
        LightLock_Unlock(&gLock);
        if (report) {
            report("Invalid GPU frame or full queue.\n");
        }
        return;
    }
    if (gToKeep && gSink) {
        const ListSink sink = gSink;
        --gToKeep;
        LightLock_Unlock(&gLock);
        for (unsigned i = 0; i < count; ++i) {
            sink(picture, i, parts[i].words, parts[i].count);
        }
        LightLock_Lock(&gLock);
        if (!gActive || gStalled) {
            LightLock_Unlock(&gLock);
            return;
        }
    }
    for (unsigned i = 0; i < loadCount; ++i) {
        addLoad(picture, loads[i]);
    }
    for (unsigned i = 0; i < count; ++i) {
        addList(picture, parts[i].words, parts[i].count, i + 1 == count, firstQuestion, questions);
        gJobs[(gHead - 1) % std::size(gJobs)].audit = parts[i].audit;
        addCopy(picture, parts[i]);
    }
    addTransfer(picture);
    Job& transfer = gJobs[(gHead - 1) % std::size(gJobs)];
    transfer.buildMs = buildMs;
    transfer.intermediate = intermediate;
    kick();
    LightLock_Unlock(&gLock);
}

bool submitSlowly(unsigned picture, const Load* loads, unsigned loadCount, const Part* parts,
                  unsigned count, float* microseconds, unsigned most) {
    if (!validFrame(loads, loadCount, parts, count) || (most && !microseconds)) {
        submit(picture, loads, loadCount, parts, count);
        return false;
    }
    // Reserve space for the largest list, the flush and the aligned terminator.
    std::size_t longest = 0;
    for (unsigned i = 0; i < count; ++i) {
        longest = std::max(longest, parts[i].count);
    }
    auto* one = static_cast<u32*>(linearMemAlign((longest + 8) * sizeof(u32), 16));
    if (!one) {
        // The caller still waits for this frame if profiling fails.
        submit(picture, loads, loadCount, parts, count);
        return false;
    }
    const auto idle = [] {
        for (;;) {
            LightLock_Lock(&gLock);
            checkStallLocked();
            const bool nothing = gHead == gTail && !gWaiting;
            LightLock_Unlock(&gLock);
            svcSleepThread(200'000);
            if (nothing || gStalled) {
                return;
            }
        }
    };
    const auto run = [&](auto&& job) {
        LightLock_Lock(&gLock);
        if (!gStalled) {
            job();
            kick();
        }
        LightLock_Unlock(&gLock);
        idle();
        return float(gJobTime);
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
    idle();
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
            // Keep the state reset commands with the draw.
            if (drawn && r != reg::StartDraw && r != reg::GeometryConfig && r != reg::GeometryConfig2 &&
                r != reg::VertexFunction && r != reg::PrimitiveConfig) {
                const std::size_t n = at - from;
                std::copy(w + from, w + at, one);
                const float ms = run([&] { addList(picture, one, end(n), false, 0, 0); });
                if (draw < most) {
                    microseconds[draw] = (ms - empty) * 1000;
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
            return false; // The GPU can still read the buffer.
        }
        std::size_t n = parts[i].count - from;
        while (n >= 2 && w[from + n - 1] == commandHead(reg::Finalize, 15, 0, false)) {
            n -= 2; // end() writes it again
        }
        std::copy(w + from, w + from + n, one);
        run([&] { addList(picture, one, end(n), i + 1 == count, 0, 0); });
        if (parts[i].after != After::Nothing) {
            run([&] { addCopy(picture, parts[i]); });
        }
    }
    run([&] { addTransfer(picture); });
    if (gStalled) {
        return false;
    }
    linearFree(one);
    return true;
}

unsigned ask(unsigned x, unsigned y) {
    LightLock_Lock(&gLock);
    const unsigned question = gAsked++;
    gQuestions[question % std::size(gQuestions)] = {u16(x), u16(y), 0, false};
    LightLock_Unlock(&gLock);
    return question;
}
bool answer(unsigned question, u32& depth) {
    LightLock_Lock(&gLock);
    const Question q = gAsked - question - 1 < std::size(gQuestions)
                           ? gQuestions[question % std::size(gQuestions)]
                           : Question{};
    LightLock_Unlock(&gLock);
    if (q.answered) {
        depth = q.depth;
    }
    return q.answered;
}

void keepLists(ListSink sink, unsigned pictures) {
    LightLock_Lock(&gLock);
    gSink = sink;
    gToKeep = pictures;
    LightLock_Unlock(&gLock);
}
unsigned listsDone() {
    return gListsDone;
}
bool idle() {
    if (LightLock_TryLock(&gLock)) {
        return false; // An interrupt changes the queue.
    }
    const bool nothing = gHead == gTail && !gWaiting;
    LightLock_Unlock(&gLock);
    return nothing;
}
bool stalled() {
    if (!gStalled) {
        return false;
    }
    LightLock_Lock(&gLock);
    const auto report = gReport;
    const Result error = gSubmitError;
    gSubmitError = 0;
    LightLock_Unlock(&gLock);
    reportSubmissionError(report, error);
    return true;
}

// Check elapsed job time because the event wait can return early.
void waitList(unsigned picture, Waiter who) {
    while (!gStalled && int(gListsDone - picture) <= 0) {
        if (LightEvent_WaitTimeout(&gListEvent[unsigned(who)], 1'000'000'000ll) == 0) {
            continue;
        }
        LightLock_Lock(&gLock);
        checkStallLocked();
        LightLock_Unlock(&gLock);
    }
}

unsigned refreshes() {
    return __atomic_load_n(&gRefreshes, __ATOMIC_ACQUIRE);
}
void waitRefresh(unsigned count) {
    while (int(refreshes() - count) < 0) {
        syncArbitrateAddress(reinterpret_cast<s32*>(&gRefreshes), ARBITRATION_WAIT_IF_LESS_THAN,
                             s32(count));
    }
}

Times times(bool startInterval) {
    LightLock_Lock(&gLock);
    if (startInterval) {
        gTimes.timed = 0;
        gTimes.peakBuild = gTimes.peakGpu = 0;
    }
    Times t = gTimes;
    t.shown = gShownBefore; // present() may have run again between refreshes
    LightLock_Unlock(&gLock);
    return t;
}

bool capture(std::uint8_t* rows, bool intermediate) {
    LightLock_Lock(&gLock);
    int n = gActive && gTimes.shown ? gShown : -1;
    if (n >= 0 && intermediate) {
        // Reject a previous buffer that the GPU has reused.
        n = gPrevious;
        if (n < 0 || !gCost[n].intermediate || gShown < 0 || gCost[gShown].intermediate ||
            gCost[n].serial + 1 != gCost[gShown].serial || !(gFree & (1u << n))) {
            n = -1;
        }
    }
    // Keep the buffer out of the transfer queue until the copy is complete.
    if (n < 0 || !rows || R_FAILED(GSPGPU_InvalidateDataCache(gLcd[n], kLcdBytes))) {
        LightLock_Unlock(&gLock);
        return false;
    }
    const auto* from = static_cast<const std::uint8_t*>(gLcd[n]);
    for (unsigned x = 0; x < kScreenWidth; ++x) {
        for (unsigned y = 0; y < kScreenHeight; ++y) {
            const std::uint8_t* p = from + (x * kScreenHeight + y) * 3;
            std::uint8_t* q = rows + (y * kScreenWidth + x) * 3;
            q[0] = p[0], q[1] = p[1], q[2] = p[2];
        }
    }
    LightLock_Unlock(&gLock);
    return true;
}

} // namespace citrogx::device
