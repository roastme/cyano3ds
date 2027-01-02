#ifndef CITROGX_DEVICE_HPP
#define CITROGX_DEVICE_HPP

#include "words.hpp"

namespace citrogx::device {

// Use physical VRAM addresses and dimensions in pixels.
struct Target {
    u32 color{}, depth{};
    u16 width{}, height{};
    u32 format{2}; // PICA color format. The default is RGBA8.
};
constexpr unsigned kScreenWidth = 400, kScreenHeight = 240;

// Open GSP before start(). Stop the builder before stop().
// A GPU stall prevents restart. The LCD retains its last buffer between runs.
// Set post to reserve the glow targets. Startup succeeds without them.
bool start(void (*report)(const char* line), bool post);
void stop();

// The rotated depth buffer stores 8 x 8 tiles. Each screen column has 256 words.
constexpr unsigned depthWord(unsigned x, unsigned y) {
    const unsigned column = kScreenHeight - 1 - y;
    unsigned inTile = 0;
    for (unsigned b = 0; b < 3; ++b) {
        inTile |= (column >> b & 1) << 2 * b | (x >> b & 1) << (2 * b + 1);
    }
    return (x / 8 * 32 + column / 8) * 64 + inTile;
}

const Target& screen();
const Target& silhouettes(); // RGBA4 shadow target.
void* silhouettePlace();
// Use the full texture to clamp bilinear samples at each edge.
constexpr unsigned kMistX = 6, kMistY = 7;
const Target& mist();
void* mistPlace();
// Targets for post(). Numbers 0 and 3 hold a quarter of the screen texels, 1 and 2 a sixteenth.
constexpr unsigned kGlows = 4;
const Target& glow(unsigned n);
void* glowPlace(unsigned n); // Null if start() did not reserve the targets.
// The screen buffers in VRAM. Each holds 256 x 400 texels of four bytes.
void* colorPlace();
void* depthPlace();
u32 physical(const void* p);           // Linear memory or VRAM.
std::size_t linearLeft(const void* p); // Bytes to the end of linear memory. Zero outside it.
// Release each allocation with releaseLinear() after its last GPU use.
void* linear(std::size_t size, std::size_t align);
void releaseLinear(void* p);
void flush(const void* p, std::size_t size); // Make CPU writes visible to the GPU.

// Targets for copyPicture() in RGBA8: 128 x 256 texels for Copy::Soft, 256 x 512 for the others.
constexpr unsigned kCopies = 3;
const Target& copyTarget(unsigned n);
void* copyPlace(unsigned n);

// The job after a list: none, or a copy of a screen buffer to memory of the program.
enum class After : u8 { Nothing, Read, ReadDepth, Keep };

// Keep each list and its source data valid until the GPU completes the frame's last list.
struct Part {
    const u32* words;
    std::size_t count;
    After after;
    void* to;           // Destination of the copy.
    u16 first, columns; // Screen columns in multiples of eight for ReadDepth.
    const u32* audit{}; // Optional reference copy for diagnostics.
};
constexpr unsigned kMostParts = 8;
struct Load {
    const void* from;
    u32 to, bytes;
}; // Upload to physical VRAM before the first list.
constexpr unsigned kMostLoads = 12;
void submit(unsigned picture, const Load* loads, unsigned loadCount, const Part* parts, unsigned count,
            unsigned firstQuestion = 0, unsigned questions = 0, float buildMs = 0,
            bool intermediate = false);

// Run each draw separately. Subtract the empty list time from each result.
bool submitSlowly(unsigned picture, const Load* loads, unsigned loadCount, const Part* parts,
                  unsigned count, float* microseconds, unsigned most);

// Read depth after the last list. Keep the last 256 requests.
unsigned ask(unsigned x, unsigned y);
bool answer(unsigned question, u32& depth);
unsigned listsDone();                            // Number of frames with completed lists.
enum class Waiter : u8 { Game, Builder, Count }; // Use one event per waiter.
void waitList(unsigned picture, Waiter who);     // Return on completion or stall.
bool stalled();
bool idle(); // No job waits or runs. The transfer to the LCD buffer is also complete.
// Send the next frames and any available stalled lists to the diagnostic sink.
using ListSink = void (*)(unsigned picture, unsigned part, const u32* words, std::size_t count);
void keepLists(ListSink sink, unsigned pictures);

struct PictureTime {
    float build{}, list{}, copies{}, transfer{};
    bool intermediate{};
    unsigned serial{};
    float gpu() const { return list + copies + transfer; }
};
struct Times {
    PictureTime displayed{};
    unsigned shown{}, late{}, interrupts[6]{};
    std::uint64_t refreshTick{};
    unsigned timed{}, intermediate{}, over10ms{};
    std::uint64_t buildUs{}, gpuUs{};
    float peakBuild{}, peakGpu{};
};
// Read and reset peak counters under the same lock.
Times times(bool startInterval = false);

unsigned refreshes();             // Top-screen refreshes since start().
void waitRefresh(unsigned count); // Call from the main thread.

// Write 400 x 240 BGR pixels, bottom row first.
bool capture(std::uint8_t* rows, bool intermediate = false);

} // namespace citrogx::device

#endif // CITROGX_DEVICE_HPP
