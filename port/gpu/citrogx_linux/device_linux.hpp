// SPDX-License-Identifier: MIT
// device_linux.hpp - citrogx::device backend for Linux /dev/pica (Cyano3DS).
//
// Implements the exact contract of port/gpu/citrogx/src/device.hpp (the
// Horizon/libctru backend) on top of POSIX pthreads and the ctr_pica
// ioctls (port/kernel/include/uapi/linux/ctr_pica.h), so the rest of
// CitroGX (render/painter/video) links unchanged on Linux. No Horizon or
// libctru dependency appears in this directory.
//
// Build: -std=c++20 -fno-rtti -fno-exceptions, -pthread.
//
// Geometry note (deliberate divergence from the 3DS backend)
// ----------------------------------------------------------
// The vendored backend renders the 400x240 top screen into a 256x400
// rotated target (kScreenWidth=400). Cyano3DS/Linux owns the 320x240
// bottom screen instead (the top screen is the kernel fbcon), so this
// backend exposes a rotated 320x240 target: width field 240, height
// field 320, i.e. 240*320 texels. device::kScreenWidth/kScreenHeight in
// device.hpp still read 400/240, so render.cpp must be configured for
// the bottom screen (400 -> 320 is a Phase 3 concern); everything in
// this backend (depthWord(), reads, screen()) is parameterised on
// linuxDeviceConfig::width/height below and never hard-codes 400.
//
// VRAM reservations (never allocates the reserved windows)
// ---------------------------------------------------------
//   Bank A 0x18000000-0x18192000  reserved: fbcon + firmware
//   Bank A 0x18192000-0x18300000  free (1,464 KiB)   -> main color target
//   Bank B 0x18300000-0x18500000  free (2,048 KiB)   -> main depth target
//   Bank B 0x18500000-0x18580000  reserved: ctr_lcd_fb scanout
//
// The VRAM window is reached through the same /dev/pica mmap the kernel
// exposes at (arena_size + vram_offset); see ctr_pica.c pica_mmap().

#ifndef CITROGX_LINUX_DEVICE_LINUX_HPP
#define CITROGX_LINUX_DEVICE_LINUX_HPP

#include "device.hpp" // citrogx/src/device.hpp - the contract implemented here.

#include <cstddef>
#include <cstdint>

namespace citrogx::linuxDevice {

// Bottom-screen logical size (landscape). VRAM holds the rotated form.
inline constexpr unsigned kWidth = 320, kHeight = 240;
inline constexpr unsigned kRow = 256;        // PICA row padding in texels.
inline constexpr std::size_t kMaxTexels = 256u * 320u; // Rotated texels.
inline constexpr std::uint32_t kColorBytes = 256u * 320u * 4u; // RGBA8 target.
inline constexpr std::uint32_t kDepthBytes = 256u * 320u * 4u; // Depth24+S8.

// Hardware VRAM windows (physical). The allocator never hands out the
// reserved ranges; vramAlloc() rejects any request that would touch them.
inline constexpr std::uint32_t kVramBase = 0x18000000u;
inline constexpr std::uint32_t kFreeABegin = 0x18192000u; // Bank A free start.
inline constexpr std::uint32_t kFreeAEnd = 0x18300000u;   // Bank B start.
inline constexpr std::uint32_t kFreeBEnd = 0x18500000u;   // Bank B free end.
inline constexpr std::uint32_t kScanoutBegin = 0x18500000u;
inline constexpr std::uint32_t kVramEnd = 0x18580000u;
inline constexpr std::uint32_t kFreeTotal = (kFreeAEnd - kFreeABegin) + (kFreeBEnd - kFreeAEnd);

// PPF (display-transfer) format numbers, libctru GX_TEXTURE_FORMAT order.
inline constexpr std::uint32_t kPpfRgba8 = 0, kPpfRgb8 = 1, kPpfRgb565 = 2, kPpfRgba5551 = 3,
                               kPpfRgba4 = 4;
inline constexpr std::uint32_t kPpfVFlip = 1u << 0;
inline constexpr std::uint32_t kPpfOutTiled = 1u << 1;
inline constexpr std::uint32_t kPpfInTiled = 1u << 2;
inline constexpr std::uint32_t kPpfTexCopy = 1u << 3;
inline constexpr std::uint32_t kPpfNoTiled2Linear = 1u << 5;
inline constexpr std::uint32_t ppfIFmt(std::uint32_t f) { return f << 8; }
inline constexpr std::uint32_t ppfOFmt(std::uint32_t f) { return f << 12; }

struct Config {
    const char* devicePath = "/dev/pica";   // ctr_pica char device.
    unsigned width = kWidth;                // Logical landscape width.
    unsigned height = kHeight;              // Logical landscape height.
    // PICA color format for the main target: 2 = RGBA8 (device.hpp default),
    // 4 = RGBA4. RGB565 size (160 KiB) is used when width*height*2 fits;
    // see colorBytes() in device_linux.cpp. 0 selects RGBA8.
    std::uint32_t colorFormat = 0;          // 0 -> RGBA8.
    unsigned stallMs = 4000;                // Stall watchdog (device.cpp uses 4 s).
    // keepLists() sink destination; NULL keeps the lists in memory only.
    const char* stallPath = "/sdcard/CYANO3DS/pica-stall.bin";
    bool initHardware = true;               // PICA_IOC_INIT during start().
    bool preferBankB = false;               // vramAlloc() default bank.
};

// Configure before device::start(). Safe to call again while stopped.
void configure(const Config& config);
Config config();

// ---- VRAM sub-allocator (free windows only) -------------------------------
// Returns a writable VRAM pointer (mmap of /dev/pica), 128-byte aligned by
// default, or nullptr on exhaustion. preferBankB searches Bank B first,
// then Bank A. Blocks never span a bank and never touch reserved memory.
void* vramAlloc(std::size_t size, std::size_t align = 128, bool preferBankB = false);
void vramFree(void* p);                     // Null/no-op safe; unknown ptr ignored.
std::size_t vramFreeBytes();                // Sum over Bank A free + Bank B free.
std::size_t vramFreeBytes(bool bankB);      // Per-bank free bytes.
std::uint32_t vramPhysical(const void* p);  // 0 when p is not a VRAM pointer.

// ---- Synchronous transfer helpers (also used by the submitter) -----------
// Display transfer via PPF_COPY: tiled VRAM -> linear FCRAM (or linear ->
// tiled). srcFmt/dstFmt are kPpf* values. Returns false on ioctl failure.
bool blitToLinear(std::uint32_t srcPhys, std::uint32_t dstPhys, unsigned width, unsigned height,
                  std::uint32_t srcFmt, std::uint32_t dstFmt);
// Texture copy via the ABI v2 PPF_TEXCOPY path (PICA_IOC_TEXCOPY) when the
// header provides it; falls back to a raw PPF PICA_IOC_COPY with TEXCOPY
// flagged off by ABI v1 kernels (the flag is masked in ctr_pica.c), i.e. a
// plain physical copy. inDim/outDim are (height<<16)|width.
bool texCopy(std::uint32_t srcPhys, std::uint32_t dstPhys, std::uint32_t size, std::uint32_t inDim,
             std::uint32_t outDim);
// Raw memory fill via PSC (PICA_IOC_FILL). bits is 16, 24 or 32.
bool fillMemory(std::uint32_t dstPhys, std::uint32_t size, std::uint32_t value, unsigned bits,
                unsigned engine = 0);

// Synchronous raw P3D submission (bypasses the job ring). Used by
// citrogx-smoke for one-shot lists; submit() uses the ring instead.
bool submitRaw(const std::uint32_t* words, std::size_t count);

// ---- Diagnostics ----------------------------------------------------------
// Writes every kept list (via device::keepLists) to config().stallPath in
// "CGXS" records; callable by the stall watchdog sink. Returns true when a
// file was written. The sink helper below is what device_linux passes to
// keepLists() internally; egl_pica may install its own instead.
bool dumpStalledLists(const char* path);
// Default ListSink: appends one record per list to config().stallPath.
void stallListSink(unsigned picture, unsigned part, const std::uint32_t* words, std::size_t count);

// Snapshot of the /dev/pica INFO ioctl (zeroed until start() succeeds).
struct Info {
    std::uint32_t abi{}, cmdbufSize{}, arenaSize{}, userOff{}, userSize{}, vramSize{};
    std::uint64_t arenaPhys{}, vramPhys{};
    std::uint64_t nFill{}, nCopy{}, nSubmit{}, nIrq{}, nTimeout{};
    std::uint32_t wedged{};
};
Info info();

// Number of jobs currently queued or running in the submitter ring.
unsigned jobsPending();
// True for 4 s after a wedge/stall was reported (mirrors device::stalled()).
bool stalled();

} // namespace citrogx::linuxDevice

#endif // CITROGX_LINUX_DEVICE_LINUX_HPP
