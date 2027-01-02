// SPDX-License-Identifier: MIT OR Zlib
// host_backend.hpp - gles1::GpuBackend over the CitroGX software PICA200.
//
// Phase 4 host-test backend: owns a pica::Memory (VRAM + linear arenas) and a
// pica::Gpu, allocating out of two 128-aligned pools that mirror
// citrogx/host/3ds.cpp (3 MiB VRAM banks at 0x18000000, 64 MiB linear at
// 0x20000000). submitList() executes the command list synchronously on the
// model, so waitCompletion() is a no-op.
//
// The default (screen) target is the Cyano3DS bottom screen: logical
// 320x240 landscape stored in the rotated PICA layout with hardware
// width field 240 / height field 320 (256*320 texels, stride 256 in the
// Linux device's allocation arithmetic; the render target itself is
// exactly 240x320 texels). Colour is RGBA8 in internal format 0,
// depth/stencil is a separate D24S8 allocation.
#ifndef GLES1_HOST_BACKEND_HPP
#define GLES1_HOST_BACKEND_HPP

#include "backend.hpp"
#include "pica.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace gles1 {

// Physical layout of the host arenas (mirrors citrogx/host/3ds.cpp).
inline constexpr u32 kHostVramBase = 0x18000000u;
inline constexpr std::size_t kHostBankBytes = 3u << 20;          // per bank
inline constexpr std::size_t kHostVramBytes = 2 * kHostBankBytes;
inline constexpr u32 kHostLinearBase = 0x20000000u;
inline constexpr std::size_t kHostLinearBytes = 64u << 20;

// Bottom-screen default target geometry.
inline constexpr unsigned kBottomW = 320;  // logical landscape width
inline constexpr unsigned kBottomH = 240;  // logical landscape height
inline constexpr unsigned kBottomHwW = kBottomH; // hardware width field  = 240
inline constexpr unsigned kBottomHwH = kBottomW; // hardware height field = 320

class HostBackend final : public GpuBackend {
public:
    HostBackend();
    ~HostBackend() override;

    HostBackend(const HostBackend&) = delete;
    HostBackend& operator=(const HostBackend&) = delete;

    // ---- GpuBackend -------------------------------------------------------
    u32 allocGpuMemory(std::size_t bytes, std::size_t align, void** hostOut) override;
    void freeGpuMemory(u32 phys, std::size_t bytes) override;
    void flushCpuWrites(const void* hostPtr, std::size_t bytes) override;
    u32 physical(const void* hostPtr) const override;
    void* hostPtr(u32 phys) const override;

    Target defaultTarget() const override;
    Target allocateTarget(u16 hardwareW, u16 hardwareH, u32 internalFormat) override;
    void freeTarget(const Target& t) override;

    std::uint64_t submitList(const u32* words, std::size_t count) override;
    void waitCompletion(std::uint64_t sequence) override;
    std::uint64_t lastCompleted() const override;
    bool isSynchronous() const override { return true; }
    const char* name() const override { return "host-pica-model"; }

    unsigned loadVertexProgram(const void* dvlb, std::size_t bytes, unsigned entryIndex,
                               u32* outWords, unsigned roomWords, u32* entry) override;

    // ---- Test introspection ----------------------------------------------
    pica::Gpu* gpu() { return gpu_.get(); }
    const pica::Gpu* gpu() const { return gpu_.get(); }
    pica::Memory* memory() { return memory_.get(); }
    const pica::Memory* memory() const { return memory_.get(); }

    // Copy of the model's cache-rule / unsupported-feature reports.
    const std::vector<std::string>& broken() const { return gpu_->broken(); }
    const std::vector<std::string>& missing() const { return gpu_->missing(); }

    // Read one pixel of a target back as RGBA8 (host-unpack numbering),
    // applying the rotated-target mapping when t.rotated is set.
    // (x, y) are logical GL coordinates for a rotated target, hardware
    // coordinates otherwise. Returns false outside the target.
    bool readPixel(const Target& t, int x, int y, u8 rgba[4]) const;

    // Zero the whole VRAM + linear arenas (deterministic start state).
    void clearMemory();

private:
    struct Pool {
        u8* start = nullptr;
        std::size_t size = 0;
        std::map<std::size_t, std::size_t> used; // offset -> bytes
        void* take(std::size_t bytes, std::size_t alignment);
        bool give(const void* p);
        std::size_t left() const;
    };

    Pool bank_[2];   // VRAM banks A and B
    Pool linear_;    // linear arena
    u8* arena_ = nullptr; // owns all arena bytes (VRAM then linear)

    void* allocFrom(std::size_t bytes, std::size_t alignment, unsigned bankMask);

    mutable std::mutex mutex_;
    std::unique_ptr<pica::Memory> memory_;
    std::unique_ptr<pica::Gpu> gpu_;

    u32 defaultColor_ = 0;
    u32 defaultDepth_ = 0;
    mutable std::uint64_t sequence_ = 0;
};

} // namespace gles1

#endif
