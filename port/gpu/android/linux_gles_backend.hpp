#ifndef ANDROID_LINUX_GLES_BACKEND_HPP
#define ANDROID_LINUX_GLES_BACKEND_HPP
/* linux_gles_backend - gles1::GpuBackend over citrogx::linuxDevice.
 *
 * Phase 5 pairing of the two Phase 2/3 interfaces:
 *   - frontend: port/gpu/gles1 (GLES 1.1 emitter + GL entry points)
 *   - hardware: port/gpu/citrogx_linux/device_linux.hpp
 *               (/dev/pica ioctls, arena + VRAM mmaps, job submitter)
 *
 * This class adapts gles1::GpuBackend onto citrogx::device (the
 * Horizon-shaped contract device_linux implements) rather than onto
 * the raw linuxDevice helpers, because device free/alloc pairs
 * (device::linear/releaseLinear, linuxDevice::vramAlloc/vramFree for
 * FBOs) are the only ones that track sizes and stay inside the
 * reserved-window rules. The one exception is a deliberate, small
 * reverse map for VRAM pointers: hostPtr(phys) is recovered from the
 * allocation table below, never by guessing a base + offset.
 *
 * Lifecycle:
 *   LinuxGlesBackend be;
 *   be.start(reportCallback);     // device::start() + caches
 *   ... gles1Init(&be); gl*(); ...
 *   be.stop();                    // waits pending, dump on stall, stop()
 *
 * Device ownership: start() opens /dev/pica through device::start().
 * On a host without the device (host-check builds, CI) start() is
 * expected to fail gracefully - egl_pica logs and stays inert.
 *
 * Present path: eglSwapBuffers calls presentToWindow() below, which
 * uses the PPF hardware transfer (linuxDevice::blitToLinear) to untile
 * the RGBA8 sport screen target into a linear RGB565 staging buffer,
 * then the EGL layer word-transposes that into the ANativeWindow.
 */

#include "backend.hpp" // gles1::GpuBackend, gles1::Target (port/gpu/gles1)

#include <cstddef>
#include <cstdint>

namespace pica_android {

using gles1::Target;
using gles1::u16;
using gles1::u32;

// Telemetry snapshot for the gpu-debug card flag and eglSwapBuffers.
// All times are milliseconds (float, like device::Times).
struct Telemetry {
    float buildMs = 0;   // last picture's CPU list-build cost (device::times)
    float gpuMs = 0;     // last picture's GPU list+copy+transfer cost
    float frameMs = 0;   // wall time of the last presentToWindow() call
    unsigned pending = 0; // jobs queued or running in the submitter ring
    std::size_t vramFree = 0;
    std::uint64_t submitted = 0; // lists handed to the backend
    std::uint64_t completed = 0; // lists waited/completed
    bool stalled = false;
};

class LinuxGlesBackend : public gles1::GpuBackend {
public:
    LinuxGlesBackend();
    ~LinuxGlesBackend() override;

    // device::start() (+ stall sink wiring). `report` gets one line per
    // device diagnostic (may be null). Returns false when /dev/pica is
    // unavailable or the device start failed; the backend stays inert.
    bool start(void (*report)(const char* line));
    // Wait for pending work, dump stalled lists when wedged, then
    // device::stop() (closes /dev/pica, releases the exclusive claim).
    void stop();

    bool started() const { return started_; }
    Telemetry telemetry() const;

    // --- gles1::GpuBackend -------------------------------------------
    // Memory goes through device::linear (FCRAM user arena, host
    // mapped, GPU phys via device::physical) for allocGpuMemory, and
    // linuxDevice::vramAlloc for FBO targets (needs 128B aligned VRAM
    // colour+depth pairs; vramAlloc enforces the reserved windows).
    u32 allocGpuMemory(std::size_t bytes, std::size_t align, void** hostOut) override;
    void freeGpuMemory(u32 phys, std::size_t bytes) override;
    void flushCpuWrites(const void* hostPtr, std::size_t bytes) override;
    u32 physical(const void* hostPtr) const override;
    void* hostPtr(u32 phys) const override;

    // Default target wraps device::screen() (the 320x240 landscape
    // bottom screen stored rotated: hardware width 240, height 320,
    // RGBA8). The format number is the gles1 Target numbering
    // (0 = RGBA8), NOT device::Target's raw low-word 2.
    Target defaultTarget() const override;
    // Offscreen colour+depth pair from linuxDevice VRAM. hardwareW/H
    // are the emitter's hardware (rotated) dimensions; internalFormat
    // is the gles1 Target.format numbering. Bytes per texel follow
    // the internal format; depth is always 4 bytes/texel (Depth24+S8).
    Target allocateTarget(u16 hardwareW, u16 hardwareH, u32 internalFormat) override;
    void freeTarget(const Target& t) override;

    // Ring submission via device::submit() (the async job ring, no
    // trailing LCD transfer: device::submit always appends one, which
    // is wasted work here but harmless - see .cpp note). Sequence
    // numbers are monotonic; waitCompletion() drains via
    // linuxDevice::jobsPending()/device::idle().
    std::uint64_t submitList(const u32* words, std::size_t count) override;
    void waitCompletion(std::uint64_t sequence) override;
    std::uint64_t lastCompleted() const override;
    bool isSynchronous() const override;
    const char* name() const override;

    // DVLB -> PICA register words, ported from citrogx_smoke's
    // uploadClipspace (itself adapted from citrogx/host/shader.cpp).
    // program_words.c cannot be reused here: it needs libctru's
    // shaderProgram machinery and a generated scene shader table.
    unsigned loadVertexProgram(const void* dvlb, std::size_t bytes, unsigned entryIndex,
                               u32* outWords, unsigned roomWords, u32* entry) override;

    // --- Phase 5 present helpers (not part of GpuBackend) ------------
    // Untile the default screen target (device::screen(), RGBA8 VRAM)
    // into linear memory with PPF (linuxDevice::blitToLinear):
    // dstLinear must be a device::linear allocation of
    // kWidth*kHeight*2 bytes (RGB565, landscape rows). Returns false
    // on ioctl failure / no device. dstLinearPhys is resolved via
    // device::physical(); callers pass the host pointer.
    bool presentToWindow(void* dstLinear, unsigned width, unsigned height);
    // Physical address of the screen colour buffer (0 when stopped).
    u32 screenColorPhys() const;
    // VRAM free bytes (both banks), for gpu-debug telemetry.
    std::size_t vramFreeBytes() const;

private:
    // VRAM reverse map for hostPtr(): phys -> host pointer, recorded
    // by allocateTarget/freeTarget and allocGpuMemory's VRAM path.
    struct VMap {
        u32 phys = 0;
        void* host = nullptr;
        std::size_t bytes = 0;
    };
    void mapVram(u32 phys, void* host, std::size_t bytes);
    void unmapVram(u32 phys);
    void mapArena(u32 phys, void* host, std::size_t bytes);
    void unmapArena(u32 phys);

    bool started_ = false;
    mutable std::uint64_t submitted_ = 0;
    mutable std::uint64_t completed_ = 0;
    mutable unsigned picture_ = 0; // device::submit picture serial
    VMap vmap_[64]{};
    VMap amap_[256]{}; // arena reverse map (phys -> device::linear ptr)
};

// Stall dump helper used by the backend's stop() and egl_pica's
// gpu-debug path: writes linuxDevice::dumpStalledLists() records to
// `path` ("CGXS" records). Kept here so egl_pica.cpp does not need
// the citrogx_linux headers directly.
bool dumpStallLists(const char* path);

} // namespace pica_android

#endif // ANDROID_LINUX_GLES_BACKEND_HPP
