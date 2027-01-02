#ifndef GLES1_BACKEND_HPP
#define GLES1_BACKEND_HPP
/* Pluggable GPU backend for the GLES1.1-over-PICA200 driver.
 *
 * Phase 4 links this against citrogx/host/pica.hpp (software PICA200 model,
 * synchronous list execution against mapped host memory).
 * Phase 5 links the SAME gles1 files against citrogx_linux/device_linux.hpp
 * (real 3DS GSP submission from Linux userspace / ARM9 helper).
 *
 * Contract (both backends must honour):
 *  - allocGpuMemory() returns a 128-byte aligned physical (GPU-visible)
 *    address >= 0x18000000 (VRAM window used by CitroGX: kVideoMemory).
 *    Vertex/index/texture offsets in command words are (phys - 0x18000000),
 *    exactly as in citrogx/src/{geometry,painter}.cpp.
 *  - If hostOut != nullptr the block is host-mapped: CPU writes through it
 *    become visible after flushCpuWrites(). On host this is a pointer into
 *    pica::Memory blocks; on device it is linear/VRAM mapped memory.
 *  - submitList() copies the words (ring mode) or executes them (sync mode)
 *    before returning; the returned sequence completes later in ring mode.
 *    waitCompletion(seq) blocks until seq (and all before it) finished.
 *  - Texture addresses handed to TEXUNITn_ADDRESS are (phys>>3) register
 *    values already shifted by the emitter; here we deal in byte addresses.
 *    Addresses MUST be 128-byte aligned (pica Gpu::checkImages broken-rule).
 *  - Cache discipline (zero broken()): emitter emits PictureFlush (0x111)
 *    before reading a just-drawn target as a texture and clears the texture
 *    cache via UnitConfig bit16 (0x080, mask 4) whenever a unit's address or
 *    format changes or sampled memory changed. Backends must preserve that.
 */
#include <cstddef>
#include <cstdint>

namespace gles1 {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using s16 = std::int16_t;

// PICA200 hardware framebuffer for the top screen: 400x240 landscape is
// stored rotated as 256x400 (padded stride 256). CitroGX device::screen()
// reports width=kRow=256, height=kScreenWidth=400, format 2 (RGBA8) in
// target-format numbering; RenderSize word = 1<<24|(h-1)<<12|w.
constexpr unsigned kScreenLandscapeW = 400;
constexpr unsigned kScreenLandscapeH = 240;
constexpr unsigned kScreenPaddedW = 256;   // hardware width (stride)
constexpr unsigned kScreenPaddedH = 400;   // hardware height
constexpr u32 kVideoMemory = 0x18000000u;  // vertex/texture base (CitroGX)
constexpr unsigned kGpuAlign = 128;

struct Target {
    u32 color = 0;   // physical byte address of colour buffer
    u32 depth = 0;   // physical byte address of depth/stencil buffer
    u16 width = 0;   // hardware width  (padded stride in texels)
    u16 height = 0;  // hardware height
    u32 format = 0;  // INTERNAL colour format (host unpack numbering): 0=RGBA8,1=RGB8,2=RGBA5551,3=RGB565,4=RGBA4.
                   // Emitter writes format<<16 to ColorFormat (bits16-18); backends must use this numbering.
                   // NOTE: citrogx device::Target.format=2 for RGBA8 is a raw low-word quirk (painter never shifts);
                   // do NOT copy that value here - 2 would select RGBA5551 rendering into an RGBA8 buffer.
    bool rotated = true; // screen/FBO in landscape->portrait PICA layout
};

struct BackendConfig {
    bool synchronous = true;       // true: submit executes inline (host tests, fallback)
    unsigned ringWords = 1u << 16; // per-slot command ring capacity (ring mode)
    unsigned ringSlots = 8;        // in-flight lists (2-thread SMP mode)
    u32 vramBase = kVideoMemory;
};

class GpuBackend {
public:
    virtual ~GpuBackend() = default;

    // Allocate GPU-visible memory. Returns physical byte address (128B aligned)
    // or 0 on failure. *hostOut receives host mapping or nullptr.
    virtual u32 allocGpuMemory(std::size_t bytes, std::size_t align, void** hostOut) = 0;
    virtual void freeGpuMemory(u32 phys, std::size_t bytes) = 0;
    // Make CPU writes to [hostPtr, +bytes) visible to the GPU (cache flush).
    virtual void flushCpuWrites(const void* hostPtr, std::size_t bytes) = 0;
    // Translate host pointer (if mapped) to physical address, 0 if unmapped.
    virtual u32 physical(const void* hostPtr) const = 0;
    // Reverse translation for readback staging; nullptr if not host-visible.
    virtual void* hostPtr(u32 phys) const = 0;

    // Default (screen) and offscreen (FBO) render targets.
    virtual Target defaultTarget() const = 0;
    virtual Target allocateTarget(u16 hardwareW, u16 hardwareH, u32 internalFormat) = 0; // internalFormat: Target.format numbering above
    virtual void freeTarget(const Target& t) = 0;

    // Submit one finished command list. Returns completion sequence (>0).
    // Sync mode: execution finished before return.
    // Ring mode: words copied into the ring; completion signalled async.
    virtual std::uint64_t submitList(const u32* words, std::size_t count) = 0;
    virtual void waitCompletion(std::uint64_t sequence) = 0;
    virtual std::uint64_t lastCompleted() const = 0;
    virtual bool isSynchronous() const = 0;
    virtual const char* name() const = 0;

    // Upload a DVLB vertex program, mirroring CitroGX host/shader.cpp:
    // writes CodeIndex/CodeData/CodeEnd, Descriptor*, Bools, OutputMap/
    // OutputCount/OutputMask and Entry registers into outWords.
    // Returns words written (0 = failure); *entry gets Entry register value.
    virtual unsigned loadVertexProgram(const void* dvlb, std::size_t bytes, unsigned entryIndex,
                                       u32* outWords, unsigned roomWords, u32* entry) = 0;
};

} // namespace gles1
#endif
