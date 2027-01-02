// Record draws on one thread between beginStep() and endStep().
// Check stopped() after waits. A stalled GPU can still access its buffers.
// Keep borrowed inputs unchanged until drawn() confirms completion of their last step.
// Use linear memory for GPU data. Flush external buffers before submission.
// Eye space has X right, Y up and the view along negative Z.
#ifndef CITROGX_RENDER_HPP
#define CITROGX_RENDER_HPP

#include "citrogx/native_format.h"
#include "citrogx/parameters.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>

namespace citrogx {

struct Matrix {
    float m[3][4];
}; // Row-major affine transform. Column 3 holds translation.

struct Light {
    float place[3]; // World position.
    float color[4]; // RGBA intensity. 1 is full intensity.
    float fall;     // Attenuation at distance d is 1 / (1 + fall * d * d).
};

// Each picture starts with a zero stencil byte. Clear shared bits after use.
enum class Marks : std::uint8_t {
    None,
    Count,   // Increment the byte on depth pass.
    Uncount, // Require a nonzero byte. Decrement it even on depth failure.
    Set,     // Set the selected bit on depth pass.
    Unset,   // Reset the selected bit on depth pass.
    Clear,   // Require the selected bit. Reset it even on depth failure.
    Where,   // Require a nonzero byte. Keep its value.
    Number,  // Write Surface::mark on depth pass.
};

// Bind images and transforms by texture unit. The surface borrows all pointers.
struct Surface {
    const native::Look* look{};
    const native::Image* image[3]{}; // Use white for missing images. Fog units use the built-in ramp.
    const Matrix* texture[3]{};      // Null selects the identity matrix.
    const Light* light[2]{};         // Null disables the light.
    native::Registers colors{};
    native::PixelState pixel{};
    float fogStart{}, fogEnd{};   // Eye distances. Fog requires fogEnd > fogStart.
    std::uint16_t channel[2]{};   // ChannelBit masks for RGB and alpha.
    std::uint8_t worldTextures{}; // Bit n selects world space for position or normal input on unit n.
    bool fogRound{};              // Increase fog distance toward the sides of the view.
    Marks marks{};
    std::uint8_t mark{};      // Bit index 0 to 7, or the full byte for Marks::Number.
    std::uint16_t reserved{}; // Bit n bypasses the space transform for unit n.
};
static_assert(sizeof(Matrix) == 48);

// Supply count matrices in each non-null matrix array. Include all referenced indices.
struct Pose {
    const Matrix* now{};
    // Previous step. Null disables pose interpolation. Also use null for a matrix with weights or with
    // different scales that turns by more than 45 degrees in one step. Its mean is too small.
    const Matrix* before{};
    const std::uint8_t* even{}; // One byte per matrix. Zero requests a scale check for normals.
                                // Null assumes uniform scale for all matrices.
    std::uint16_t count{};
    bool eye{};  // Matrices map to eye space instead of world space.
    bool bent{}; // Generate coordinates from transformed vertices.

    // Cache fields of the worker. Do not write them.
    mutable std::uint32_t stamp{};
    mutable std::uint32_t made{};
};

// Batch vertex layouts. Store color as RGBA bytes.
struct Vertex {
    static constexpr std::uint16_t kFlags =
        native::ShapeTexture0 | native::ShapeTexture0Float | native::ShapeColor;
    float x, y, z;
    float s, t;
    std::uint8_t color[4];
};
struct PlainVertex {
    static constexpr std::uint16_t kFlags = native::ShapeColor;
    float x, y, z;
    std::uint8_t color[4];
};

// Store the displacement from the previous step in units of 1/32.
struct Movement {
    std::int16_t x, y, z, zero;
};
constexpr float kMostMovement = 1000; // At this magnitude on any axis, movement() returns zero.
inline Movement movement(float x, float y, float z) {
    // Convert to fixed point before the range check.
    constexpr float one = float(native::kMovementOne);
    constexpr unsigned most = unsigned(kMostMovement) * native::kMovementOne - 1;
#if defined(__arm__)
    const auto whole = [](float value) {
        int result;
        __asm__("vcvt.s32.f32 %1, %1\n\tvmov %0, %1" : "=r"(result), "+t"(value));
        return result;
    };
#else
    const auto whole = [](float value) { return value < 1e6f && value > -1e6f ? int(value) : 1000000; };
#endif
    const int a = whole(x * one), b = whole(y * one), c = whole(z * one);
    if (unsigned(a) + most > 2 * most || unsigned(b) + most > 2 * most ||
        unsigned(c) + most > 2 * most) {
        return {0, 0, 0, 0};
    }
    return {std::int16_t(a), std::int16_t(b), std::int16_t(c), 0};
}
struct MovingVertex {
    static constexpr std::uint16_t kFlags =
        native::ShapeMovement | native::ShapeTexture0 | native::ShapeTexture0Float | native::ShapeColor;
    float x, y, z;
    Movement way;
    float s, t;
    std::uint8_t color[4];
};
struct MovingVertex2 {
    static constexpr std::uint16_t kFlags =
        MovingVertex::kFlags | native::ShapeTexture1 | native::ShapeTexture1Float;
    float x, y, z;
    Movement way;
    float s, t;
    float s1, t1; // Second UV pair.
    std::uint8_t color[4];
};
static_assert(sizeof(Vertex) == 24 && sizeof(PlainVertex) == 16 && sizeof(MovingVertex) == 32 &&
              sizeof(MovingVertex2) == 40);

enum class Primitive : std::uint8_t { Triangles, Strip, Fan, Quads };

// Open GSP first. Return false if initialization fails.
// Callbacks can run on the worker thread. Copy data before return. Do not reenter the renderer.
// Set post to reserve the VRAM for bloom and corner shade. See post.hpp.
bool start(void (*report)(const char* line) = nullptr, bool post = false);
// Report command lists for the next pictures and on a GPU stall. Count is in words.
void keepLists(void (*sink)(unsigned picture, unsigned part, const std::uint32_t* words,
                            std::size_t count),
               unsigned pictures);
// Wait for submitted lists, then time each draw separately. Pass null to disable.
// Timed draws do not answer depth queries.
void costs(void (*line)(const char* line), unsigned pictures);
void stop();
bool stopped(); // True after the device detects a GPU stall.
// Request zero to two pictures. Zero skips drawing. A pair starts with an intermediate picture.
// Wait for step storage. If stopped() is true, do not record or submit.
void beginStep(unsigned pictures = 2);
void endStep(); // Submit the current step to the worker.
void finish();  // Wait for submitted lists to finish or stall. Check stopped() before reuse.

// Register immutable linear memory for VRAM caching after the CPU cache flush.
// Wait for the last use before you invalidate or overwrite the range.
void fileLoaded(const void* at, std::size_t size);
void memoryTaken(const void* at, std::size_t size); // Invalidate overlapping file ranges.
void useVideoMemory(bool images, bool meshes);      // Select VRAM caches for subsequent pictures.
void blendLevels(bool on);                          // Allow mipmap blending on all eligible images.

unsigned refreshes();             // Top LCD refresh counter.
void waitRefresh(unsigned count); // Wait for the absolute refresh count.

// Allocate memory for one step. Zero size, overflow or lack of space returns null.
// Use types that fit the alignment of the selected allocator. The memory holds the bytes of an
// older step. Only keep() gives a type its default values. It leaves a type without them as it is.
unsigned step();                   // Current step number. endStep() advances it.
void* keepBytes(std::size_t size); // 8-byte alignment.
template <class T> T* keep(std::size_t count = 1) {
    if (count > SIZE_MAX / sizeof(T)) {
        return nullptr;
    }
    auto* p = static_cast<T*>(keepBytes(count * sizeof(T)));
    if constexpr (!std::is_trivially_default_constructible_v<T>) {
        if (p) {
            std::uninitialized_value_construct_n(p, count);
        }
    }
    return p;
}
void* vertexBytes(std::size_t size); // 32-byte alignment.
template <class T> T* vertices(std::size_t count) {
    if (count > SIZE_MAX / sizeof(T)) {
        return nullptr;
    }
    return static_cast<T*>(vertexBytes(count * sizeof(T)));
}
// Allocate one texture level. Use a valid format and log2 dimensions from 3 to 10.
// Check for null before calling pixelsOf(). Use native::texelIndex() for tiled texels.
native::Image* keepImage(native::PixelFormat format, unsigned widthLog2, unsigned heightLog2);
inline void* pixelsOf(native::Image* image) {
    return reinterpret_cast<std::uint8_t*>(image) + image->data;
}

// Use a consistent slot for each camera history. The renderer copies both matrices.
enum class Slot : std::uint8_t {
    Scene,
    Wind,
    Shadows,
    Fade,
    Particles,
    Preview,
    Extra0,
    Extra1,
    Extra2,
    Extra3,
    Extra4,
    Extra5,
    Count
};
void camera(Slot slot, const Matrix& view, const float projection[4][4]);
void flat(const float projection[4][4]); // Use an identity view. Vertex displacement still applies.
unsigned eyes(); // State counter for step, camera, viewport, scissor and target changes.

// Use pixels from the top left of the 400 x 240 screen. An empty scissor rejects all pixels.
void viewport(float x, float y, float width, float height);
void scissor(int x, int y, int width, int height);

// Borrow model and pose. Replacement vertices must match the shape's vertex count and layout.
void mesh(const Surface* surface, const Pose* pose, const native::Model& model, unsigned shape,
          const void* vertices = nullptr);

// Subtract origin() from world positions before you use world().
// Use the pose and origin from the same camera. flat() resets the origin to zero.
const Pose* world();
const float (&origin())[3];
const float (&eyePlace())[3]; // World position of the last camera.
const Pose* eye();
// Use pose matrix 0. Supply complete primitives and at least three vertices.
// The stride must cover all attributes and fit in one byte.
void batch(const Surface* surface, const Pose* pose, Primitive primitive, std::uint16_t flags,
           unsigned stride, const void* vertices, unsigned count);
template <class V>
void batch(const Surface* surface, const Pose* pose, Primitive primitive, const V* vertices,
           unsigned count) {
    batch(surface, pose, primitive, V::kFlags, sizeof(V), vertices, count);
}
// Draw indexed triangles. Count is the number of 16-bit indices.
void batch(const Surface* surface, const Pose* pose, std::uint16_t flags, unsigned stride,
           const void* vertices, const std::uint16_t* indices, unsigned count);
template <class V>
void batch(const Surface* surface, const Pose* pose, const V* vertices, const std::uint16_t* indices,
           unsigned count) {
    batch(surface, pose, V::kFlags, sizeof(V), vertices, indices, count);
}

// Repeat shape 0 for each pose matrix. Pack one indexed copy per draw matrix,
// up to native::kGroupMatrices copies per draw.
void copies(const Surface* surface, const Pose* pose, const native::Model& model);

// Reuse the last identical surface or store a shallow copy. Return null if full.
const Surface* keepSurface(const Surface& surface);
// Write four vertices per quad in perimeter order. Use 1 to kMostQuads quads.
// Use a stride of 1 to kMostStride bytes. Invalid sizes return null.
// If step storage is full, writes go to a discard buffer.
constexpr unsigned kMostQuads = 128, kMostStride = 40;
void* quads(const Surface* surface, const Pose* pose, std::uint16_t flags, unsigned stride,
            unsigned count);
template <class V = Vertex> V* quads(const Surface* surface, const Pose* pose, unsigned count = 1) {
    static_assert(sizeof(V) <= kMostStride);
    return static_cast<V*>(quads(surface, pose, V::kFlags, sizeof(V), count));
}

// Use ImageFrame to sample a copy. UVs from 0 to 1 map to the specified rectangle.
// The renderer can skip an unused copy.
// Set keep to force a copy for later steps. The next copy of the same type replaces it.
enum class Copy : std::uint8_t {
    Soft, // Half resolution on each axis.
    Sharp,
    Depth, // RGBA stores stencil followed by depth bytes, most significant first.
    Count
};
void copyPicture(Copy copy, float x, float y, float width, float height, bool keep = false);
constexpr unsigned kMostCopies = 24; // Requests per step. A copy is a draw in the list.
// Use 128-byte aligned linear memory of at least kPictureBytes for keepPicture().
// Set ImageFrame and kOwnPicture to sample the tiled RGBA8 buffer.
constexpr std::size_t kPictureBytes = 256 * 512 * 4;
constexpr std::uint8_t kOwnPicture = std::uint8_t(Copy::Count);
void keepPicture(void* pixels);
// Draw a full-screen color, far depth and zero marks. Reset the view, viewport and scissor.
void emptyPicture();
void emptyPicture(const std::uint8_t (&rgba)[4]);

// Select and clear a 128 x 128 cell by index. Draw without depth in cell coordinates.
// Both pictures share the cells. Call picture() to restore the viewport and scissor.
// Set the camera again after picture().
constexpr unsigned kSilhouettes = 8, kSilhouetteSize = 128;
void silhouette(unsigned number);
void picture();
const native::Image* silhouettes();
struct Place {
    float s, t;
};
// Map cell coordinates from the top left (0 to 1) to atlas UVs. With the linear filter, stay half a texel
// (0.5 / kSilhouetteSize) from the edges. The filter reads the next cell there.
constexpr Place inSilhouette(unsigned number, float s, float t) {
    constexpr float size = float(kSilhouetteSize);
    return {(float(number & 1) + s) * size / 256, (float(number >> 1) + 1 - t) * size / 512};
}

// Query the final picture at a screen pixel. Return ~0u if the step limit is reached.
// Only the last 256 requests remain available.
constexpr unsigned kMostDepths = 64;
unsigned askDepth(float x, float y);
// On success, depth runs from 0 (near) to 0xFFFFFF (far). False leaves depth unchanged.
bool depthAnswer(unsigned question, std::uint32_t& depth);

// Use linear memory for readbacks. Wait for drawn(stepId) before reading.
// The renderer can drop requests when it reaches the command or copy limit.
// Store 400 columns of 240 RGB565 pixels each, from bottom to top.
void readPicture(std::uint16_t* pixels);
// Use multiples of eight for firstColumn and columns. Keep the nonempty range within 0 to 399.
// Allocate columns * kMarksColumn words.
constexpr unsigned kMarksColumn = 256; // 32-bit words per column.
void readMarks(std::uint32_t* pixels, unsigned firstColumn, unsigned columns);
std::uint8_t markAt(const std::uint32_t* pixels, unsigned column,
                    unsigned y); // Column is relative to firstColumn.
bool drawn(unsigned step);       // Tests command completion, independent of LCD presentation.
// Get the current or last submitted step. Before the first step, return ~0u.
unsigned lastUse();
// Return false for an unsubmitted step or a stall while waiting.
bool waitDrawn(unsigned step);

void clearColor(std::uint32_t rgba); // Initial color for this step in 0xRRGGBBAA order.

// Rewind only to a live mark in this step. This removes draw entries without freeing storage.
// Set camera, viewport and scissor again.
void* mark();
void rewind(void* mark);

// Copy 400 x 240 BGR pixels in bottom-up rows. Return false if the copy fails.
constexpr std::size_t kCaptureBytes = 400 * 240 * 3;
bool capture(std::uint8_t* pixels);

// Draw, storage and display counters can refer to different pictures.
struct Numbers {
    unsigned timedPictures;       // Timed presentations since the last interval reset.
    float peakBuildMs, peakGpuMs; // Interval peaks, including intermediate pictures.
    float buildMs, gpuMs;         // Build and GPU time for the displayed picture.
    float transferMs;             // Copy to the LCD buffer. Included in gpuMs.
    unsigned draws, triangles, culledTriangles, words, recordBytes, vertexBytes;
    unsigned pictures, late;   // Presented pictures and repeated refreshes.
    std::uint64_t refreshTick; // System tick at the last refresh.
    unsigned lost;             // Allocation failures and command overflows.
    unsigned crooked;          // Misaligned image accesses that used white.
    unsigned interrupts[6];    // GSP event counters.
    unsigned images, meshes, imageBytes, meshBytes, freeBytes; // VRAM cache usage.
};
// Pass true to reset the timed count and peaks before taking the sample.
Numbers numbers(bool startInterval = false);

} // namespace citrogx

#endif // CITROGX_RENDER_HPP
