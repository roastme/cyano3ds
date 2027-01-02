#include "citrogx/hand.hpp"
#include "citrogx/cadence.hpp"
#include "citrogx/zone.hpp"
#include "citrogx/audit.hpp"
#include "citrogx/mist.hpp"
#include "device.hpp"
#include "matrix.hpp"
#include "painter.hpp"
#include "program_words.h"

#include <3ds.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern const unsigned char citrogxVertexPrograms[];
extern const unsigned int citrogxVertexPrograms_size;

namespace citrogx {
namespace {

// Keep the current record, the worker record and its previous pose.
constexpr unsigned kSteps = 3, kLists = 4;
constexpr std::size_t kStepBytes = 1536 * 1024, kListWords = 160 * 1024;
constexpr double kTicksPerMs = 268111.856;

// Keep camera values for interpolation.
struct Last {
    Matrix view;
    float place[3], projection[4][4], origin[3];
    unsigned step;
    bool there;
    const Eye* eye;
    const Pose* world;
};

// Clip all geometry if camera allocation fails.
constexpr Eye kLostEye{kUnit, kUnit, {{0, 0, 0, 2}, {0, 0, 0, 2}, {0, 0, 0, 0}, {0, 0, 0, 1}},
                       {},    false, true};

void* gStepMemory;
u32* gListMemory;
std::atomic<u32*> gAuditMemory{};
Record gRecords[kSteps];
// Effects, silhouettes and the main model can use different projections
// under the same slot during one step. Never replace the previous step's
// camera while the current one is still being recorded.
struct Views {
    Last entries[8];
    unsigned count, step;
};
Views gViews[2][unsigned(Slot::Count)];
unsigned gStep;     // Current recording index.
unsigned gPictures; // Include the open step.
bool gInStep;
const Surface* gKept;            // Last shallow copy in this step.
const Zone* gZone;               // Null disables the mask.
const Surface *gWhole, *gParted; // Cache the original and masked surfaces.
const Surface* gAgain;           // Optional second pass.
bool gTwice;
bool gFogTaken;
float gOrigin[3]; // Origin for world-space batches.
float gEyePlace[3];
Pose gUnitWorld{&kUnit, nullptr, nullptr, 1, false, false, 0, 0}; // The worker updates the pose cache.
const Pose* gWorld = &gUnitWorld;
unsigned gCopies;     // Copy requests in this step.
std::uint8_t* gQuads; // Next quad allocation.
std::size_t gQuadsLeft;
BatchEntry* gQuadEntry; // Merge only adjacent batches.
constexpr std::size_t kQuadRoom = 4 * kMostQuads * kMostStride;
alignas(8) std::uint8_t gNowhere[kQuadRoom]; // Discard buffer for failed draws.

Fixed gFixed;
void* gFixedMemory;
Thread gThread;
LightSemaphore gHanded;
LightEvent gBuiltEvent;
std::atomic<unsigned> gBuilt{}; // Completed records.
std::atomic<bool> gStop{};
Count gCount;
VideoMemory* gVideo; // Worker thread only.
std::atomic<unsigned> gLost{};
LightLock gStatsLock;
struct BuildStats {
    unsigned draws, triangles, culled, words, crooked;
    VideoMemory::Numbers video;
};
BuildStats gStats{};
bool gDirectMist;

Record& record() {
    return gRecords[gStep % kSteps];
}

// Fill Fixed::targetQuads. The numbers are texels of a 256 x 512 texture.
void makeTargetQuads(Vertex* corner) {
    struct Span { // A side of a quad: its place in the target and the texels that it shows.
        float from, to, first, last;
    };
    const auto quad = [&](const Span& across, const Span& up, float depth) {
        for (unsigned i = 0; i < 4; ++i) {
            const bool right = i == 1 || i == 2, top = i >= 2;
            *corner++ = {(right ? across.to : across.from) / 128 - 1,
                         (top ? up.to : up.from) / 256 - 1,
                         depth,
                         (right ? across.last : across.first) / 256,
                         (top ? up.last : up.first) / 512,
                         {255, 255, 255, 255}};
        }
    };
    constexpr Span width{0, 256, 0, 256}, height{0, 512, 0, 512};
    quad(width, height, -0.5f); // kWholeTarget
    // kScreenCopy. The screen fills 240 columns and the last 400 rows. Repeat its last texels on the
    // two open sides, so that a filter or an offset at the edge does not read old memory.
    constexpr Span across[2]{{0, 240, 0, 240}, {240, 248, 239.5f, 239.5f}};
    constexpr Span up[2]{{112, 512, 112, 512}, {104, 112, 112.5f, 112.5f}};
    for (const Span& u : up) {
        for (const Span& a : across) {
            quad(a, u, -0.5f);
        }
    }
}

// Build the shared images, the quad indices and the vertex programs.
bool makeFixed() {
    constexpr unsigned kImages = 7 + device::kCopies + device::kGlows;
    constexpr std::size_t kRecords = 512, kRamp = 256 * 8 * 2, kWhite = 8 * 8 * 2,
                          kIndices = kQuads * 6 * 2;
    static_assert(kImages * sizeof(native::Image) <= kRecords);
    constexpr auto size = kRecords + kRamp + kWhite + kIndices + kTargetQuads * 4 * sizeof(Vertex);
    auto* memory = static_cast<u8*>(gFixedMemory = device::linear(size, 128));
    if (!memory) {
        return false;
    }
    std::memset(memory, 0, kRecords);
    auto* images = reinterpret_cast<native::Image*>(memory);
    u8* pixels = memory + kRecords;
    // Describe one texture. A null place gives a null image.
    // The zero dataSize keeps the image out of the VRAM cache.
    const auto image = [&](native::PixelFormat format, unsigned widthLog2, unsigned heightLog2,
                           const void* place, bool smooth = true) -> const native::Image* {
        if (!place) {
            return nullptr;
        }
        native::Image& t = *images++;
        t.format = format;
        t.alpha = 2;
        t.width = u16(1u << widthLog2), t.height = u16(1u << heightLog2);
        t.widthLog2 = u8(widthLog2), t.heightLog2 = u8(heightLog2);
        t.minFilter = t.magFilter = smooth;
        t.levels = 1;
        t.data = std::int32_t(static_cast<const u8*>(place) - reinterpret_cast<u8*>(&t));
        return &t;
    };
    using native::PixelFormat;
    gFixed.fogRamp = image(PixelFormat::LA8, 8, 3, pixels);
    for (unsigned y = 0; y < 8; ++y) {
        for (unsigned x = 0; x < 256; ++x) {
            u8* p = pixels + native::texelIndex(x, y, 256) * 2;
            p[0] = u8(x), p[1] = 255; // Alpha, then grey
        }
    }
    pixels += kRamp;
    gFixed.white = image(PixelFormat::LA8, 3, 3, pixels);
    std::memset(pixels, 255, kWhite);
    pixels += kWhite;
    auto* quads = reinterpret_cast<u16*>(pixels);
    for (unsigned q = 0; q < kQuads; ++q) {
        static constexpr u8 corner[6]{0, 1, 2, 0, 2, 3};
        for (unsigned i = 0; i < 6; ++i) {
            quads[6 * q + i] = u16(4 * q + corner[i]);
        }
    }
    auto* corners = reinterpret_cast<Vertex*>(pixels + kIndices);
    makeTargetQuads(corners);
    gFixed.targetQuads = corners;
    device::flush(memory + kRecords, size - kRecords);
    gFixed.quads = quads;

    gFixed.copies[unsigned(Copy::Soft)] =
        image(PixelFormat::RGBA8, 7, 8, device::copyPlace(unsigned(Copy::Soft)));
    gFixed.copies[unsigned(Copy::Sharp)] =
        image(PixelFormat::RGBA8, 8, 9, device::copyPlace(unsigned(Copy::Sharp)));
    gFixed.copies[unsigned(Copy::Depth)] =
        image(PixelFormat::RGBA8, 8, 9, device::copyPlace(unsigned(Copy::Depth)), false);
    gFixed.silhouettes = image(PixelFormat::RGBA4, 8, 9, device::silhouettePlace());
    gFixed.mist = image(PixelFormat::RGBA8, device::kMistX, device::kMistY, device::mistPlace());
    gFixed.color = image(PixelFormat::RGBA8, 8, 9, device::colorPlace());
    gFixed.texels = image(PixelFormat::RGBA8, 8, 9, device::colorPlace(), false);
    gFixed.depth = image(PixelFormat::RGBA8, 8, 9, device::depthPlace(), false);
    for (unsigned i = 0; i < device::kGlows; ++i) {
        const unsigned small = i == 1 || i == 2;
        gFixed.glow[i] = image(PixelFormat::RGBA8, 7 - small, 8 - small, device::glowPlace(i));
    }

    // Both entry points use one code upload.
    constexpr unsigned kRoom = 2048;
    std::vector<u32> spare(kRoom);
    gFixed.program.resize(kRoom);
    const unsigned words = citrogxProgramWords(citrogxVertexPrograms, citrogxVertexPrograms_size, 0,
                                               gFixed.program.data(), kRoom, &gFixed.entry[0]);
    gFixed.program.resize(words);
    return words && citrogxProgramWords(citrogxVertexPrograms, citrogxVertexPrograms_size, 1,
                                        spare.data(), kRoom, &gFixed.entry[1]);
}

void (*gCostLine)(const char*);
std::atomic<unsigned> gCostPictures{};
const Entry** gNotes;

void drawSlowly(unsigned picture) {
    auto* cost = static_cast<float*>(std::calloc(Painter::kNotes, sizeof(float)));
    char line[160];
    if (!cost || !gNotes) {
        device::submit(picture, gVideo->loads(), gVideo->loadCount(), gCount.part, gCount.parts);
        gCostLine("No memory for draw timings.\n");
        std::free(cost);
        return;
    }
    if (!device::submitSlowly(picture, gVideo->loads(), gVideo->loadCount(), gCount.part, gCount.parts,
                              cost, Painter::kNotes)) {
        gCostLine("Draw timing failed.\n");
    }
    float all = 0;
    const unsigned draws = std::min(gCount.draws, Painter::kNotes);
    for (unsigned d = 0; d < draws; ++d) {
        const Entry* e = gNotes[d];
        all += cost[d];
        if (!e) {
            std::snprintf(line, sizeof line, "cost %u %u %.1f clear\n", picture, d, cost[d]);
        } else if (e->kind == Kind::Mesh || e->kind == Kind::Copies) {
            const auto& m = *static_cast<const MeshEntry*>(e);
            // The model address and shape identify repeated passes.
            const auto* base = reinterpret_cast<const u8*>(m.model);
            const auto& shape = reinterpret_cast<const native::Shape*>(base + m.model->shapes)[m.shape];
            const auto& look = *m.surface->look;
            std::snprintf(line, sizeof line, "cost %u %u %.1f mesh %p %u/%u %u %u %u %u %lx %lx %lx\n",
                          picture, d, cost[d], static_cast<const void*>(m.model), m.shape,
                          m.model->shapeCount, shape.matrixKind, unsigned(shape.indexCount / 3),
                          look.stageCount, look.flags, (unsigned long)look.stage[0].source,
                          (unsigned long)m.surface->pixel.blend, (unsigned long)m.surface->pixel.depth);
        } else if (e->kind == Kind::Batch || e->kind == Kind::Mist) {
            const auto& b = *static_cast<const BatchEntry*>(e);
            std::snprintf(line, sizeof line, "cost %u %u %.1f batch %p %p %lu\n", picture, d, cost[d],
                          static_cast<const void*>(b.surface->look),
                          static_cast<const void*>(b.surface->image[0]), (unsigned long)b.count);
        } else {
            std::snprintf(line, sizeof line, "cost %u %u %.1f kind %u\n", picture, d, cost[d],
                          unsigned(e->kind));
        }
        gCostLine(line);
    }
    std::snprintf(line, sizeof line, "costs of picture %u: %u draws, %.2f ms\n", picture, draws,
                  all / 1000);
    gCostLine(line);
    std::free(cost);
}

void work(void*) {
    Painter painter(gFixed);
    gVideo = &painter.video();
    gVideo->start();
    for (unsigned n = 0;; ++n) {
        LightSemaphore_Acquire(&gHanded, 1);
        if (gStop) {
            if (!device::stalled()) {
                gVideo->stop();
            }
            return;
        }
        const Record& r = gRecords[n % kSteps];
        device::flush(r.vertexStart(), r.vertexSize());
        for (unsigned part = 0; part < r.pictures; ++part) {
            const unsigned picture = r.firstPicture + part;
            if (picture >= kLists) {
                device::waitList(picture - kLists,
                                 device::Waiter::Builder); // Its command memory is free again
            }
            // A timeout releases the waiter, never the GPU's slot. Acknowledge
            // the step below so finish() can still join the builder.
            if (device::stalled()) {
                break;
            }
            u32* memory = gListMemory + picture % kLists * kListWords;
            Words words(memory, memory + kListWords);
            const u64 start = svcGetSystemTick();
            const bool slowly = gCostPictures;
            if (slowly) {
                painter.notes = gNotes =
                    static_cast<const Entry**>(std::calloc(Painter::kNotes, sizeof(Entry*)));
            }
            gCount = painter.paint(r, part + 1 < r.pictures, !part, words);
            if (u32* audit = gAuditMemory.load()) {
                for (unsigned i = 0; i < gCount.parts; ++i) {
                    auto& p = gCount.part[i];
                    u32* copy = audit + (p.words - gListMemory);
                    std::memcpy(copy, p.words, p.count * 4);
                    p.audit = copy;
                }
            }
            device::flush(words.data(), words.size() * 4);
            const float buildMs = float(double(svcGetSystemTick() - start) / kTicksPerMs);
            if (gCount.overflow) {
                ++gLost;
            }
            const BuildStats stats{gCount.draws, gCount.triangles, gCount.culled,
                                   gCount.words, crookedImages(),  gVideo->numbers()};
            LightLock_Lock(&gStatsLock);
            gStats = stats;
            LightLock_Unlock(&gStatsLock);
            const bool last = part + 1 == r.pictures;
            if (slowly) {
                drawSlowly(picture);
                painter.notes = nullptr;
                std::free(gNotes);
                gCostPictures = gCostPictures - 1;
            } else {
                device::submit(picture, gVideo->loads(), gVideo->loadCount(), gCount.part, gCount.parts,
                               r.firstQuestion, last ? r.questions : 0, buildMs, !last);
            }
        }
        gBuilt = n + 1;
        LightEvent_Signal(&gBuiltEvent);
    }
}

void waitBuilt(unsigned steps) {
    while (int(gBuilt - steps) < 0) {
        LightEvent_Wait(&gBuiltEvent);
    }
}

// Disable interpolation across a camera cut.
bool jumped(const Last& last, const Matrix& view, const float* eye) {
    float turn = 0, way = 0;
    for (int r = 0; r < 3; ++r) {
        const float *a = last.view.m[r], *b = view.m[r];
        // A view can also scale the world. Compare the directions of the axes only.
        turn += (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (length(a) * length(b));
        const float d = eye[r] - last.place[r];
        way += d * d;
    }
    return (turn - 1) / 2 < 0.82f || way > 800.f * 800.f; // 35 degrees
}

} // namespace

void costs(void (*line)(const char*), unsigned pictures) {
    if (!gThread) {
        return;
    }
    finish();
    gCostLine = line;
    gCostPictures = line ? pictures : 0;
}
void keepLists(void (*sink)(unsigned, unsigned, const std::uint32_t*, std::size_t), unsigned pictures) {
    device::keepLists(sink, pictures);
}

static void releaseResources() {
    device::stop();
    if (gFixedMemory) {
        device::releaseLinear(gFixedMemory);
    }
    if (gListMemory) {
        device::releaseLinear(gListMemory);
    }
    if (u32* audit = gAuditMemory.exchange(nullptr)) {
        device::releaseLinear(audit);
    }
    if (gStepMemory) {
        device::releaseLinear(gStepMemory);
    }
    gStepMemory = gFixedMemory = nullptr;
    gListMemory = nullptr;
    gFixed = {};
}

// The system saves VRAM and takes the GPU when the player pushes HOME or closes the console. A job
// that runs at that time never reports its end. Wait until all lists and transfers are complete.
static void waitForGpu() {
    // Do not wait for an event or a refresh: the system can stop both. Stop after 250 ms.
    for (const u64 start = svcGetSystemTick(); svcGetSystemTick() - start < SYSCLOCK_ARM11 / 4;) {
        if ((int(gBuilt - gStep) >= 0 && device::idle()) || device::stalled()) {
            return;
        }
        svcSleepThread(300'000);
    }
}
static aptHookCookie gHook;
static void onSystem(APT_HookType event, void*) {
    if (event == APTHOOK_ONSUSPEND || event == APTHOOK_ONSLEEP) {
        waitForGpu();
    }
}

static u64 gWaitTicks;
static ProjectionCheck gProjection;
static float viewportWidth, viewportHeight;

bool start(void (*report)(const char*), bool post) {
    if (gThread || device::stalled()) {
        return false;
    }
    if (!device::start(report, post)) {
        return false;
    }
    gStepMemory = device::linear(kSteps * kStepBytes, 128);
    gListMemory = static_cast<u32*>(device::linear(kLists * kListWords * 4, 128));
    if (!gStepMemory || !gListMemory || !makeFixed()) {
        releaseResources();
        return false;
    }
    LightLock_Init(&gStatsLock);
    gStats = {};
    gLost = 0;
    gWaitTicks = 0;
    gCostPictures = 0;
    gProjection = {};
    gDirectMist = false;
    viewportWidth = viewportHeight = 0;
    picturesForStep(30);
    for (unsigned i = 0; i < kSteps; ++i) {
        gRecords[i].place(static_cast<u8*>(gStepMemory) + i * kStepBytes, kStepBytes);
    }
    for (auto& bank : gViews) {
        for (auto& slot : bank) {
            slot.count = 0;
        }
    }
    gStep = gPictures = 0;
    gBuilt = 0;
    gStop = false;
    gInStep = false;
    LightSemaphore_Init(&gHanded, 0, kSteps + 1);
    LightEvent_Init(&gBuiltEvent, RESET_ONESHOT);
    gThread = threadCreate(work, nullptr, 32 * 1024, 0x19, 2, false);
    if (!gThread) {
        gThread = threadCreate(work, nullptr, 32 * 1024, 0x19, -2, false);
    }
    if (!gThread) {
        releaseResources();
        return false;
    }
    aptHook(&gHook, onSystem, nullptr);
    return true;
}

bool auditLists() {
    if (!gThread) {
        return false;
    }
    if (!gAuditMemory.load()) {
        gAuditMemory = static_cast<u32*>(device::linear(kLists * kListWords * 4, 128));
    }
    return gAuditMemory.load() != nullptr;
}

void stop() {
    if (!gThread) {
        return;
    }
    aptUnhook(&gHook);
    finish();
    gStop = true;
    LightSemaphore_Release(&gHanded, 1);
    threadJoin(gThread, U64_MAX);
    threadFree(gThread);
    gThread = nullptr;
    gVideo = nullptr;
    gInStep = false;
    // A stalled GPU can still read the buffers. Leave them allocated until process exit.
    releaseResources();
}

static unsigned gEyes;
unsigned eyes() {
    return gEyes;
}

ProjectionCheck projectionCheck(bool reset) {
    const auto current = gProjection;
    if (reset) {
        gProjection = {};
    }
    return current;
}
Cadence cadence() {
    const auto t = device::times();
    return {t.refreshTick, t.buildUs, t.gpuUs, t.shown, t.late, t.intermediate, t.over10ms, gWaitTicks};
}

bool captureBetween(std::uint8_t* rows) {
    return rows && device::capture(rows, true);
}

bool awaitLatest() {
    const unsigned sent = gInStep ? record().firstPicture : gPictures;
    if (!sent) {
        return false;
    }
    for (int i = 0; i < 7; ++i) {
        const auto t = device::times();
        if (t.shown && t.displayed.serial == sent - 1) {
            return true;
        }
        if (device::stalled()) {
            return false;
        }
        device::waitRefresh(device::refreshes() + 1);
    }
    return false;
}

bool drawingPair() {
    return gInStep && record().pictures == 2;
}

unsigned picturesForStep(unsigned requestedHz) {
    // One simulation step is still two LCD periods. A busy scene must not
    // start two GPU jobs it cannot finish in that time.
    static unsigned lightSteps, heavySteps;
    static Cadence previous{};
    static float average;
    static bool pair;
    if (requestedHz) {
        lightSteps = heavySteps = 0;
        previous = {};
        average = 0;
        pair = requestedHz == 60;
        return pair ? 2 : 1;
    }
    const auto now = cadence();
    if (previous.tick && now.shown > previous.shown) {
        // Both pictures cost time. Sampling just the last picture can
        // miss the cost of the first one or overreact to one slow draw.
        const float cost = float(std::max(now.buildUs - previous.buildUs, now.gpuUs - previous.gpuUs)) /
                           (1000.f * (now.shown - previous.shown));
        average = average > 0 ? average + .25f * (cost - average) : cost;
        lightSteps = average > 0 && average < 14.f ? lightSteps + 1 : 0;
        heavySteps = average > 15.8f ? heavySteps + 1 : 0;
        if (heavySteps >= 2 || cost > 21.f) {
            pair = false;
            lightSteps = 0;
        } else if (lightSteps >= 6) {
            pair = true;
        }
    }
    previous = now;
    return pair ? 2 : 1;
}

void beginStep(unsigned pictures) {
    if (!gThread || gInStep || device::stalled()) {
        return;
    }
    pictures = std::min(pictures, 2u);
    ++gEyes;
    Record& r = record();
    const u64 waiting = svcGetSystemTick();
    if (gStep >= 2) {
        waitBuilt(gStep - 1); // Preserve the previous pose until the worker finishes.
    }
    if (gStep >= kSteps && r.pictures) {
        device::waitList(r.firstPicture + r.pictures - 1,
                         device::Waiter::Game); // Wait before reusing vertex storage.
    }
    gWaitTicks += svcGetSystemTick() - waiting;
    if (device::stalled()) {
        return;
    }
    r.empty();
    r.firstPicture = gPictures;
    r.pictures = pictures;
    gPictures += pictures;
    gKept = nullptr;
    gZone = nullptr;
    gWhole = gParted = nullptr;
    gQuads = nullptr;
    gQuadsLeft = 0;
    gQuadEntry = nullptr;
    gOrigin[0] = gOrigin[1] = gOrigin[2] = 0;
    gWorld = &gUnitWorld;
    gCopies = 0;
    gInStep = true;
}

void endStep() {
    if (!gInStep) {
        return;
    }
    gInStep = false;
    gLost += record().lost;
    ++gStep;
    LightSemaphore_Release(&gHanded, 1);
}

void finish() {
    if (!gThread) {
        return;
    }
    waitBuilt(gStep);
    const unsigned pictures = gInStep ? record().firstPicture : gPictures; // Exclude the open step.
    if (pictures) {
        device::waitList(pictures - 1, device::Waiter::Game);
    }
}

unsigned refreshes() {
    return device::refreshes();
}
void waitRefresh(unsigned count) {
    device::waitRefresh(count);
}

unsigned step() {
    return gStep;
}
void* keepBytes(std::size_t size) {
    return record().bytes(size);
}
void* vertexBytes(std::size_t size) {
    return record().vertexBytes(size);
}
native::Image* keepImage(native::PixelFormat format, unsigned widthLog2, unsigned heightLog2) {
    if (widthLog2 < 3 || widthLog2 > 10 || heightLog2 < 3 || heightLog2 > 10 ||
        format > native::PixelFormat::ETC1A4) {
        return nullptr;
    }
    const std::size_t size =
        (std::size_t(native::bitsPerPixel(format)) << (widthLog2 + heightLog2)) / 8;
    auto* image = keep<native::Image>();
    auto* room = static_cast<std::uint8_t*>(vertexBytes(size + native::kGpuAlign - 32));
    if (!image || !room) {
        return nullptr;
    }
    room += -reinterpret_cast<std::uintptr_t>(room) & (native::kGpuAlign - 1);
    *image = {};
    image->format = format;
    image->alpha = 2;
    image->width = std::uint16_t(1u << widthLog2), image->height = std::uint16_t(1u << heightLog2);
    image->widthLog2 = std::uint8_t(widthLog2), image->heightLog2 = std::uint8_t(heightLog2);
    image->dataSize = std::uint32_t(size);
    image->minFilter = image->magFilter = 1;
    image->levels = 1;
    image->data = std::int32_t(room - reinterpret_cast<std::uint8_t*>(image));
    return image;
}

void camera(Slot slot, const Matrix& view, const float projection[4][4]) {
    if (slot >= Slot::Count || !projection) {
        return;
    }
    // Focal lengths in screen pixels before rotating for the LCD. Projection
    // plus viewport must preserve the size of a unit on both axes.
    if (slot == Slot::Scene && std::fabs(projection[3][2]) > .99f && viewportWidth > 0 &&
        viewportHeight > 0) {
        const float x = std::fabs(projection[0][0]) * viewportWidth;
        const float y = std::fabs(projection[1][1]) * viewportHeight;
        if (x > 0 && y > 0) {
            ++gProjection.views;
            gProjection.worstRelativeError =
                std::max(gProjection.worstRelativeError, std::fabs(x - y) / y);
        }
    }
    ++gEyes;
    auto* e = record().add<CameraEntry>(Kind::Camera);
    if (!e) {
        return;
    }
    Views& current = gViews[gStep & 1][unsigned(slot)];
    const Views& previous = gViews[(gStep & 1) ^ 1][unsigned(slot)];
    if (current.step != gStep) {
        current.count = 0;
        current.step = gStep;
    }
    for (unsigned i = current.count; i; --i) {
        const Last& last = current.entries[i - 1];
        if (std::memcmp(&last.view, &view, sizeof view) ||
            std::memcmp(last.projection, projection, sizeof last.projection)) {
            continue;
        }
        e->eye = last.eye; // Reuse the camera within this step.
        std::copy(last.origin, last.origin + 3, gOrigin);
        std::copy(last.place, last.place + 3, gEyePlace);
        gWorld = last.world;
        return;
    }
    auto* eye = keep<Eye>();
    if (!eye) {
        e->eye = &kLostEye;
        return;
    }
    Matrix back = kUnit;
    const bool turned = inverse(view, back);
    const float place[3]{back.m[0][3], back.m[1][3], back.m[2][3]};
    eye->view = view;
    std::memcpy(eye->projection, projection, sizeof eye->projection);
    const Last* from = nullptr;
    float best = 1e20f;
    if (turned && previous.step + 1 == gStep) {
        for (unsigned i = 0; i < previous.count; ++i) {
            const Last& old = previous.entries[i];
            if (!old.there || old.projection[3][2] != projection[3][2] || jumped(old, view, place)) {
                continue;
            }
            // Same eye with different depth biases is common. Prefer the
            // matching lens, and keep cuts between unrelated views discrete.
            float score = 0;
            for (unsigned k = 0; k < 3; ++k) {
                const float d = old.place[k] - place[k];
                score += d * d;
                for (unsigned j = 0; j < 3; ++j) {
                    const float turn = old.view.m[k][j] - view.m[k][j];
                    score += turn * turn * 65536.f;
                }
            }
            for (unsigned k = 0; k < 2; ++k) {
                const float lens = old.projection[k][k] - projection[k][k];
                score += 65536.f * lens * lens;
            }
            if (score < best) {
                best = score;
                from = &old;
            }
        }
    }
    eye->moves = from != nullptr;
    eye->before = from ? from->view : view;
    std::memcpy(eye->projectionBefore, from ? from->projection : projection,
                sizeof eye->projectionBefore);
    // Never mix decal offsets, clip ranges or depth mapping across passes.
    std::memcpy(eye->projectionBefore[2], projection[2], sizeof eye->projectionBefore[2]);
    Last discard{};
    Last& last =
        current.count < std::size(current.entries) ? current.entries[current.count++] : discard;
    eye->flat = false;
    e->eye = last.eye = eye;
    last.view = view;
    std::copy(place, place + 3, last.place);
    std::copy(place, place + 3, gEyePlace);
    std::memcpy(last.projection, projection, sizeof last.projection);
    last.step = gStep;
    last.there = turned;

    // Snap the origin to a 64-unit grid to limit precision loss.
    struct World {
        Pose pose;
        Matrix matrix;
    };
    auto* world = turned ? keep<World>() : nullptr;
    for (int i = 0; i < 3; ++i) {
        gOrigin[i] = world ? std::nearbyint(place[i] / 64) * 64 : 0;
    }
    gWorld = &gUnitWorld;
    if (world) {
        world->matrix = kUnit;
        for (int i = 0; i < 3; ++i) {
            world->matrix.m[i][3] = gOrigin[i];
        }
        world->pose = {&world->matrix, nullptr, nullptr, 1, false, false, 0, 0};
        gWorld = &world->pose;
    }
    std::copy(gOrigin, gOrigin + 3, last.origin);
    last.world = gWorld;
}

void flat(const float projection[4][4]) {
    ++gEyes;
    auto* e = record().add<CameraEntry>(Kind::Camera);
    if (!e) {
        return;
    }
    auto* eye = keep<Eye>();
    if (!eye) {
        e->eye = &kLostEye;
        return;
    }
    *eye = {};
    eye->view = eye->before = kUnit;
    std::memcpy(eye->projection, projection, sizeof eye->projection);
    eye->flat = true;
    e->eye = eye;
    gOrigin[0] = gOrigin[1] = gOrigin[2] = 0;
    gWorld = &gUnitWorld;
}

void viewport(float x, float y, float width, float height) {
    viewportWidth = width;
    viewportHeight = height;
    ++gEyes;
    if (auto* e = record().add<ViewportEntry>(Kind::Viewport)) {
        e->x = x, e->y = y, e->width = width, e->height = height;
    }
}

void scissor(int x, int y, int width, int height) {
    ++gEyes;
    auto* e = record().add<ScissorEntry>(Kind::Scissor);
    if (!e) {
        return;
    }
    const auto right = std::int64_t(x) + width;
    const auto bottom = std::int64_t(y) + height;
    if (width <= 0 || height <= 0 || right <= 0 || bottom <= 0 || x >= int(device::kScreenWidth) ||
        y >= int(device::kScreenHeight)) {
        e->x = e->y = e->width = e->height = 0;
        return;
    }
    const int x0 = std::clamp(x, 0, int(device::kScreenWidth) - 1),
              y0 = std::clamp(y, 0, int(device::kScreenHeight) - 1);
    const int x1 = int(std::min<std::int64_t>(right, device::kScreenWidth)),
              y1 = int(std::min<std::int64_t>(bottom, device::kScreenHeight));
    e->x = std::int16_t(x0), e->y = std::int16_t(y0), e->width = std::int16_t(x1 - x0),
    e->height = std::int16_t(y1 - y0);
}

void zone(const Zone* z) {
    gZone = z;
    gWhole = gParted = nullptr;
    gQuadEntry = nullptr;
}

// Count RGB and alpha reads. Unit u uses source 3 + u.
static unsigned readsOf(const native::LookStage& t, unsigned source) {
    unsigned n = 0;
    for (unsigned h = 0; h < 2; ++h) {
        const unsigned function = t.combiner >> (16 * h) & 15, three = function == 4 || function >= 8;
        for (unsigned k = 0; k < (function ? 2 + three : 1); ++k) {
            n += (t.source >> (16 * h + 4 * k) & 15) == source;
        }
    }
    return n;
}
static void passColor(native::LookStage& t) {
    t.source |= 0xFFF, t.operand &= ~0xFFFu, t.combiner &= 0xFFFF0000u, t.scale &= 0xFFFF0000u;
}
static bool passesAlpha(const native::LookStage& t) {
    return (t.source >> 16 & 15) == 15 && !(t.operand >> 12 & 7) && !(t.combiner >> 16) &&
           !(t.scale >> 16);
}

// Release the fog unit. Preserve the alpha operation if necessary.
static bool takeFog(native::Look& l) {
    if (l.stageCount < 2 || l.stage[l.stageCount - 1].constant[0] != native::P_Fog) {
        return false;
    }
    native::LookStage& t = l.stage[l.stageCount - 1];
    if (passesAlpha(t)) {
        --l.stageCount;
    } else {
        passColor(t);
    }
    for (auto& unit : l.unit) {
        if (unit == native::U_FogRamp) {
            unit = native::U_None;
        }
    }
    return true;
}
// Prefer to drop an additive texture before a shadow texture.
static bool takeImage(native::Look& l) {
    for (const bool darkens : {false, true}) {
        for (unsigned u = 3; u-- > 0;) {
            unsigned reads = 0, at = 0;
            for (unsigned i = 0; i < l.stageCount; ++i) {
                if (const unsigned n = readsOf(l.stage[i], 3 + u)) {
                    reads += n, at = i;
                }
            }
            native::LookStage& t = l.stage[at];
            const unsigned function = t.combiner & 15, x = t.source & 15, y = t.source >> 4 & 15,
                           other = x == 3 + u ? 1 : 0;
            if (reads != 1 || (x != 3 + u && y != 3 + u)) {
                continue;
            }
            const auto before = [&](unsigned k) {
                return (t.source >> 4 * k & 15) == 15 && !(t.operand >> 4 * k & 15);
            };
            if (!darkens && at && function == 8 && before(2)) {
                const std::uint32_t scale = t.scale;
                passColor(t);
                t.scale = scale;
            } else if (!darkens && !at && function == 1 && l.stageCount > 1 && l.bufferUpdate & 1 &&
                       (l.stage[1].source & 15) != 15 && (l.stage[1].source >> 4 & 15) != 15) {
                passColor(t);
                t.source = (t.source & 0xFFFF0000u) | 0xEEE;
                t.constant[0] = t.constant[1] = t.constant[2] = native::P_Zero;
            } else if (darkens && at && function == 1 && before(other) && !(t.scale & 3)) {
                passColor(t);
            } else {
                continue;
            }
            l.unit[u] = native::U_None;
            return true;
        }
    }
    return false;
}

// If the mask needs an extra pass, write depth first. Draw the surface at equal depth.
static const Surface* parted(const Surface* whole, bool twice = false) {
    using namespace hand;
    static constexpr native::Look kPlain = look({{keep(Raster), keep(Raster)}});
    if (!gZone || !whole || !whole->look) {
        return gAgain = nullptr, whole;
    }
    if ((whole == gWhole || whole == gParted) && twice == gTwice) {
        return gParted;
    }
    gWhole = gParted = whole;
    gAgain = nullptr, gTwice = twice;
    gFogTaken = false;
    auto* s = keep<Surface>();
    auto* l = keep<native::Look>();
    if (!s || !l) {
        return whole;
    }
    *s = *whole;
    *l = *whole->look;
    const auto freeUnit = [&] {
        unsigned u = 0;
        while (u < 3 && l->unit[u] != native::U_None) {
            ++u;
        }
        return u;
    };
    const auto full = [&] { return freeUnit() == 3 || l->stageCount == 6; };
    const bool covers = (s->pixel.blend == native::kNoBlend || s->pixel.blend == native::kCover) &&
                        s->pixel.depth & native::kWriteDepth;
    Surface* again = full() && twice && covers ? keep<Surface>() : nullptr;
    if (again) {
        constexpr std::uint32_t kPicture = native::kWriteColor | native::kWriteAlpha;
        *again = *whole;
        again->pixel.depth = native::depthWord(native::Compare::Equal, whole->pixel.depth & kPicture);
        if (gZone->inside && again->marks == Marks::None) {
            again->marks = Marks::Where;
        }
        if (!(whole->pixel.alphaTest & 1)) {
            *s = surface(kPlain, whole->pixel);
            s->pixel.depth &= ~kPicture;
            *l = kPlain;
        }
    }
    const bool gives = full() && takeFog(*l);
    if (freeUnit() == 3 && !takeImage(*l)) {
        return whole;
    }
    if (full()) {
        return whole;
    }
    gAgain = again;
    gFogTaken = gives && !again;
    const unsigned u = freeUnit();
    const Arg image{std::uint8_t(3 + u), 0, std::uint8_t(gZone->inside ? 0 : 1)};
    // Preserve alpha for tests and blending.
    const std::uint32_t blend = s->pixel.blend;
    const auto byAlpha = [](std::uint32_t factor) {
        return factor == std::uint32_t(native::Factor::SourceAlpha) ||
               factor == std::uint32_t(native::Factor::OneMinusSourceAlpha);
    };
    const bool tested = s->pixel.alphaTest & 1,
               seen = byAlpha(blend >> 16 & 15) || byAlpha(blend >> 20 & 15);
    addStage(*l, {hand::keep(Before), tested || seen ? times(Before, image) : hand::keep(image)});
    if (gZone->inside && s->marks == Marks::None) {
        s->marks = Marks::Set, s->mark = kZoneMark;
    }
    l->coordinate[u] = {native::Generator::Position, 0xFF, 0, 0};
    l->flags &= std::uint16_t(~native::LookAlphaDropped);
    s->look = l;
    s->image[u] = gZone->round;
    s->texture[u] = &gZone->fromEye;
    s->worldTextures &= std::uint8_t(~(1u << u));
    s->reserved &= std::uint16_t(~(1u << u));
    if (!tested) {
        s->pixel.alphaTest = seen ? native::alphaWord(native::Compare::Greater, 0)
                                  : native::alphaWord(native::Compare::GreaterEqual, 128);
    }
    return gParted = s;
}
bool zoned() {
    return gZone;
}
bool zoneTookFog() {
    return gZone && gFogTaken;
}

static void addMesh(Kind kind, const Surface* surface, const Pose* pose, const native::Model& model,
                    unsigned shape, const void* vertices) {
    surface = parted(surface, true);
    for (const Surface* s : {surface, gAgain}) {
        auto* e = s ? record().add<MeshEntry>(kind) : nullptr;
        if (!e) {
            return;
        }
        e->surface = s;
        e->pose = pose;
        e->model = &model;
        e->shape = std::uint16_t(shape);
        e->vertices = vertices;
    }
}
void mesh(const Surface* surface, const Pose* pose, const native::Model& model, unsigned shape,
          const void* vertices) {
    if (!surface || !pose || !surface->look || !native::validLook(*surface->look) || !pose->now ||
        shape >= model.shapeCount) {
        return;
    }
    addMesh(Kind::Mesh, surface, pose, model, shape, vertices);
}

void copies(const Surface* surface, const Pose* pose, const native::Model& model) {
    if (!surface || !pose || !surface->look || !native::validLook(*surface->look) || !pose->now ||
        !pose->count || !model.shapeCount) {
        return;
    }
    addMesh(Kind::Copies, surface, pose, model, 0, nullptr);
}

const Pose* world() {
    return gWorld;
}
const float (&origin())[3] {
    return gOrigin;
}
const float (&eyePlace())[3] {
    return gEyePlace;
}
const Pose* eye() {
    static Pose kept{&kUnit, nullptr, nullptr, 1, true, false, 0, 0};
    return &kept;
}

static BatchEntry* addBatch(const Surface* surface, const Pose* pose, Primitive primitive,
                            std::uint16_t flags, unsigned stride, const void* vertices,
                            unsigned count) {
    if (!surface || !pose || !surface->look || !native::validLook(*surface->look) || !pose->now ||
        !vertices || !count || !stride || stride > 255 || count > SIZE_MAX / stride ||
        primitive > Primitive::Quads || (primitive == Primitive::Quads && count % 4)) {
        return nullptr;
    }
    surface = parted(surface);
    auto* e = record().add<BatchEntry>(Kind::Batch);
    if (!e) {
        return nullptr;
    }
    e->surface = surface;
    e->pose = pose;
    e->vertices = vertices;
    e->indices = nullptr;
    e->count = count;
    e->flags = flags;
    e->stride = std::uint8_t(stride);
    e->primitive = primitive;
    return e;
}
void batch(const Surface* surface, const Pose* pose, Primitive primitive, std::uint16_t flags,
           unsigned stride, const void* vertices, unsigned count) {
    addBatch(surface, pose, primitive, flags, stride, vertices, count);
}
void batch(const Surface* surface, const Pose* pose, std::uint16_t flags, unsigned stride,
           const void* vertices, const std::uint16_t* indices, unsigned count) {
    if (!indices) {
        return;
    }
    if (auto* e = addBatch(surface, pose, Primitive::Triangles, flags, stride, vertices, count)) {
        e->indices = indices;
    }
}

const Surface* keepSurface(const Surface& surface) {
    if (gKept && !std::memcmp(gKept, &surface, sizeof surface)) {
        return gKept;
    }
    void* s = keepBytes(sizeof surface);
    return gKept = s ? new (s) Surface(surface) : nullptr;
}

void* quads(const Surface* surface, const Pose* pose, std::uint16_t flags, unsigned stride,
            unsigned count) {
    if (!count || count > kMostQuads || !stride || stride > kMostStride) {
        return nullptr;
    }
    const std::size_t size = 4 * count * stride;
    if (!surface || !surface->look || !native::validLook(*surface->look) || !pose || size > kQuadRoom) {
        return gNowhere;
    }
    surface = parted(surface);
    if (size > gQuadsLeft) {
        gQuads = static_cast<std::uint8_t*>(vertexBytes(kQuadRoom));
        gQuadsLeft = gQuads ? kQuadRoom : 0;
        gQuadEntry = nullptr;
        if (!gQuads) {
            return gNowhere;
        }
    }
    std::uint8_t* v = gQuads;
    BatchEntry* const e = gQuadEntry;
    if (e && record().isLast(e) && e->surface == surface && e->pose == pose && e->flags == flags &&
        e->stride == stride) {
        e->count += 4 * count;
    } else {
        gQuadEntry = addBatch(surface, pose, Primitive::Quads, flags, stride, v, 4 * count);
        if (!gQuadEntry) {
            return gNowhere;
        }
    }
    gQuads += size;
    gQuadsLeft -= size;
    return v;
}

void directMist(bool direct) {
    gDirectMist = direct;
}

MovingVertex* mistQuads(const Surface* surface, unsigned count) {
    if (!count || count > kMostQuads) {
        return nullptr;
    }
    // Group the overlay separately so it never inherits other batched quads.
    if (gDirectMist || !gFixed.mist || count < 48) {
        return quads<MovingVertex>(surface, world(), count);
    }
    auto* v = static_cast<MovingVertex*>(vertexBytes(4 * count * sizeof(MovingVertex)));
    auto* e = addBatch(surface, world(), Primitive::Quads, MovingVertex::kFlags, sizeof(MovingVertex),
                       v, 4 * count);
    if (!e) {
        return reinterpret_cast<MovingVertex*>(gNowhere);
    }
    e->kind = Kind::Mist;
    return v;
}

bool postReady() {
    return gFixed.glow[device::kGlows - 1];
}
void post(const Post& settings) {
    // Clamp to the range of a combiner constant. Reject a value that is not a number.
    const auto limit = [](float v, float most) { return v > 0 ? std::min(v, most) : 0.f; };
    Post p = settings;
    p.glow = postReady() ? limit(p.glow, 1) : 0;
    p.corners = postReady() ? limit(p.corners, 1) : 0;
    p.threshold = limit(p.threshold, 2);
    for (float& t : p.tint) {
        t = limit(t, 1);
    }
    if (p.glow <= 0 && p.corners <= 0 && !p.light) {
        return;
    }
    if (auto* e = record().add<PostEntry>(Kind::Post)) {
        e->settings = p;
    }
}

void copyPicture(Copy copy, float x, float y, float width, float height, bool keep) {
    if (copy >= Copy::Count || gCopies == kMostCopies || !(width > 0 && height > 0)) {
        return;
    }
    auto* e = record().add<CopyEntry>(Kind::Copy);
    if (!e) {
        return;
    }
    ++gCopies;
    e->copy = copy;
    e->keep = keep;
    e->looked = e->shown = false;
    e->x = x, e->y = y, e->width = width, e->height = height;
}

void keepPicture(void* pixels) {
    if (!pixels) {
        return;
    }
    if (auto* e = record().add<ReadEntry>(Kind::Read)) {
        e->to = pixels, e->first = 0, e->columns = kWholePicture;
    }
}

constexpr float kUpright[4][4]{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
static void clearEntry(std::uint32_t rgba) {
    if (auto* e = record().add<ClearEntry>(Kind::Clear)) {
        e->rgba = rgba;
    }
    viewport(0, 0, device::kScreenWidth, device::kScreenHeight);
    scissor(0, 0, device::kScreenWidth, device::kScreenHeight);
    flat(kUpright);
}
void emptyPicture() {
    clearEntry(record().clear);
}
void emptyPicture(const std::uint8_t (&rgba)[4]) {
    clearEntry(u32(rgba[0]) << 24 | u32(rgba[1]) << 16 | u32(rgba[2]) << 8 | rgba[3]);
}
static void silhouetteEntry(unsigned number) {
    ++gEyes;
    if (auto* e = record().add<SilhouetteEntry>(Kind::Silhouette)) {
        e->number = std::uint8_t(number);
    }
}
void silhouette(unsigned number) {
    if (number >= kSilhouettes) {
        return;
    }
    static constexpr native::Look look =
        hand::look({{hand::keep(hand::Fixed), hand::keep(hand::Fixed), hand::Nothing}});
    static constexpr Surface empty = hand::surface(look, hand::pixels(hand::Opaque, hand::NoDepth));
    silhouetteEntry(number);
    flat(kUpright);
    auto* v = quads<PlainVertex>(&empty, eye());
    for (unsigned i = 0; i < 4; ++i) {
        v[i] = {i == 1 || i == 2 ? 1.f : -1.f, i < 2 ? 1.f : -1.f, -0.5f, {0, 0, 0, 0}};
    }
}
void picture() {
    silhouetteEntry(kSilhouettes);
}
const native::Image* silhouettes() {
    return gFixed.silhouettes;
}

unsigned askDepth(float x, float y) {
    Record& r = record();
    if (r.questions == kMostDepths) {
        return ~0u;
    }
    const unsigned column = unsigned(std::clamp(x, 0.f, float(device::kScreenWidth - 1))),
                   row = unsigned(std::clamp(y, 0.f, float(device::kScreenHeight - 1)));
    const unsigned question = device::ask(column, row);
    if (!r.questions++) {
        r.firstQuestion = question;
    }
    return question;
}
bool depthAnswer(unsigned question, std::uint32_t& depth) {
    return question != ~0u && device::answer(question, depth);
}

void readPicture(std::uint16_t* pixels) {
    if (!pixels) {
        return;
    }
    if (auto* e = record().add<ReadEntry>(Kind::Read)) {
        e->to = pixels, e->first = e->columns = 0;
    }
}
void readMarks(std::uint32_t* pixels, unsigned firstColumn, unsigned columns) {
    if (!pixels || !columns || (firstColumn | columns) % 8 || firstColumn >= device::kScreenWidth ||
        columns > device::kScreenWidth - firstColumn) {
        return;
    }
    if (auto* e = record().add<ReadEntry>(Kind::Read)) {
        e->to = pixels, e->first = std::uint16_t(firstColumn), e->columns = std::uint16_t(columns);
    }
}
std::uint8_t markAt(const std::uint32_t* pixels, unsigned column, unsigned y) {
    return std::uint8_t(pixels[device::depthWord(column, y)] >> 24);
}
bool drawn(unsigned step) {
    if (int(gBuilt - step) <= 0) {
        return false;
    }
    const unsigned back = gStep - step;
    if (back > kSteps || (back == kSteps && gInStep)) {
        return true; // A later step has reused the record.
    }
    const Record& r = gRecords[step % kSteps];
    return int(device::listsDone() - (r.firstPicture + r.pictures)) >= 0;
}

unsigned lastUse() {
    return gInStep ? gStep : gStep - 1;
}
bool waitDrawn(unsigned step) {
    if (int(gStep - step) <= 0) {
        return drawn(step);
    }
    while (!drawn(step)) {
        if (device::stalled()) {
            return false;
        }
        svcSleepThread(300'000);
    }
    return true;
}

bool stopped() {
    return device::stalled();
}

void clearColor(std::uint32_t rgba) {
    record().clear = rgba;
}

void* mark() {
    // Do not merge new quads into a batch before the mark.
    gQuadEntry = nullptr;
    return record().end();
}
void rewind(void* mark) {
    if (!mark) {
        return;
    }
    ++gEyes;
    record().cut(static_cast<Entry**>(mark));
    gQuadEntry = nullptr;
    gCopies = 0;
    for (const Entry* e = record().first; e; e = e->next) {
        gCopies += e->kind == Kind::Copy;
    }
}

bool capture(std::uint8_t* pixels) {
    return pixels && device::capture(pixels);
}

Numbers numbers(bool startInterval) {
    const device::Times t = device::times(startInterval);
    const Record& r = gRecords[(gStep + kSteps - 1) % kSteps];
    Numbers n{};
    n.timedPictures = t.timed;
    n.peakBuildMs = t.peakBuild, n.peakGpuMs = t.peakGpu;
    n.buildMs = t.displayed.build;
    n.gpuMs = t.displayed.gpu();
    n.transferMs = t.displayed.transfer;
    LightLock_Lock(&gStatsLock);
    const auto stats = gStats;
    LightLock_Unlock(&gStatsLock);
    n.draws = stats.draws;
    n.triangles = stats.triangles;
    n.culledTriangles = stats.culled;
    n.words = stats.words;
    n.recordBytes = unsigned(r.recordSize()), n.vertexBytes = unsigned(r.vertexSize());
    n.pictures = t.shown, n.late = t.late;
    n.refreshTick = t.refreshTick;
    n.lost = gLost, n.crooked = stats.crooked;
    std::copy(t.interrupts, t.interrupts + 6, n.interrupts);
    {
        const auto& v = stats.video;
        n.images = v.images, n.meshes = v.meshes, n.imageBytes = v.imageBytes,
        n.meshBytes = v.meshBytes, n.freeBytes = v.freeBytes;
    }
    return n;
}

} // namespace citrogx
