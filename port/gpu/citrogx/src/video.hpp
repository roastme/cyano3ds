#ifndef CITROGX_VIDEO_HPP
#define CITROGX_VIDEO_HPP

#include "device.hpp"

#include <vector>

namespace citrogx {

// Use file data as a cache key only while the data is immutable.
bool inVideoFile(const void* data, unsigned bytes);
unsigned videoFileEpoch();

class VideoMemory {
public:
    VideoMemory() = default;
    VideoMemory(const VideoMemory&) = delete;
    VideoMemory& operator=(const VideoMemory&) = delete;

    // The builder owns the remaining VRAM until the last list completes.
    void start();
    void stop();
    // Remove invalid copies and schedule uploads for the previous frame's requests.
    void begin();
    // Return the physical address of the copy or the source.
    u32 image(const void* p, u32 bytes, bool fourBits);
    u32 mesh(const void* p, u32 bytes);

    // Submit these uploads before the first list. They expire at the next begin().
    const device::Load* loads() const { return loads_; }
    unsigned loadCount() const { return loadCount_; }

    struct Numbers {
        unsigned images, meshes, imageBytes, meshBytes, freeBytes;
    };
    Numbers numbers() const { return numbers_; }

private:
    static constexpr u32 kGrain = 128;
    static constexpr u32 kMeshBytes = 1536 * 1024;
    static constexpr u32 kPictureBytes = 256 * 1024; // Allow one larger upload.
    static constexpr unsigned kWishes = 48, kSlots = 2048, kPieces = 4;
    static constexpr u32 kIdle = 60; // Frames before eviction.

    struct Copy {
        std::uintptr_t from;
        u32 bytes, to, room, used;
        bool mesh;
    };
    struct Gap {
        u32 at, bytes;
    };
    struct Wish {
        std::uintptr_t from;
        u32 bytes;
        bool mesh;
    };

    Copy* find(std::uintptr_t from);
    u32 address(const void* p, u32 bytes, bool mesh);
    void remember(unsigned copy);
    void rebuild();
    u32 take(u32 bytes); // Return zero if no gap fits.
    void give(u32 at, u32 bytes);
    template <class F> void drop(F&& which);

    void* piece_[kPieces]{};
    std::vector<Gap> gaps_; // Sort by physical address.
    std::vector<Copy> copies_;
    std::uint16_t slot_[kSlots]{}; // Store the index plus one. Zero marks an empty slot.
    Wish wishes_[kWishes]{};
    unsigned wishCount_{};
    device::Load loads_[device::kMostLoads]{};
    unsigned loadCount_{};
    u32 stamp_{};
    Numbers numbers_{};
};

} // namespace citrogx

#endif // CITROGX_VIDEO_HPP
