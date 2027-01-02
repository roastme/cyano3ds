// A software model of the PICA200 for tests and pictures on a computer.
// It reads the same command lists, memory layouts and vertex programs as the console.
// It has no fragment lighting, procedural texture, geometry program, gas or shadow mode.
#ifndef CITROGX_HOST_PICA_HPP
#define CITROGX_HOST_PICA_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace pica {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;

struct Color {
    u8 r, g, b, a;
};

// Map console addresses to host blocks. Map one block twice for a physical and a virtual address.
// A scale above 1 keeps scale * scale samples for each pixel that the GPU writes.
// Plane 0 holds the console's own bytes.
class Memory {
public:
    explicit Memory(unsigned scale = 1) : scale_(scale) {}
    void map(u32 address, void* bytes, u32 size);
    u8* find(u32 address, u32 size) const; // Null outside the mapped blocks.

    unsigned scale() const { return scale_; }
    unsigned planes() const { return scale_ * scale_; }
    bool fine(u32 address) const; // The page holds extra samples.
    // Keep one sample for each pixel of this range. Use it for small effect targets, so that
    // their texels stay as large as on the console.
    void plain(u32 address, u32 size) { plain_.push_back({address, size}); }
    unsigned scaleAt(u32 address) const;
    void load(unsigned plane, u32 address, void* to, u32 size) const;
    void store(unsigned plane, u32 address, const void* from, u32 size);
    // Write the same bytes to all planes of one page. A page without extra samples gets none.
    // Thus the copy of a texture stays a texture, and not a drawn picture with fine texels.
    void storeSame(u32 address, const void* from, u32 size);
    void dropFine(); // Forget all extra samples.

private:
    static constexpr u32 kPage = 4096;
    struct Block {
        u32 address, size;
        u8* bytes;
    };
    u8* extra(unsigned plane, const u8* at, bool make) const;

    struct Range {
        u32 address, size;
    };

    unsigned scale_;
    std::vector<Block> blocks_;
    std::vector<Range> plain_;
    mutable std::unordered_map<std::uintptr_t, std::unique_ptr<u8[]>> pages_;
};

// Output slots of a vertex, in the order of the output map registers.
enum Slot : unsigned {
    Position = 0,
    Quaternion = 4,
    Primary = 8,
    Texture0 = 12,
    Texture1 = 14,
    Texture0W = 16,
    View = 18,
    Texture2 = 22,
    Slots = 24
};
struct Vertex {
    float slot[Slots];
};

enum class Fate : u8 { Written, Alpha, Stencil, Depth };

// One fragment after the combiners. x and y count from the bottom left of the target.
// With a scale above 1, x and y are in samples.
struct Fragment {
    unsigned draw;
    int x, y;
    float depth;
    Color primary, texel[3], stage[6], result; // result includes fog. It precedes the blend.
    Fate fate;
};

struct Counters {
    unsigned draws, vertices, instructions, triangles, clipped, culled;
    std::uint64_t fragments, written;
};

class Gpu {
public:
    static constexpr unsigned kRegisters = 0x300;

    explicit Gpu(Memory& memory) : memory_(memory) {}

    void write(unsigned number, u32 value, unsigned mask = 15);
    void list(const u32* words, std::size_t count);
    bool list(u32 address, u32 bytes);
    // Run one job in the format of the GSP command queue: list, fill, transfer or copy.
    bool job(const u32 (&words)[8]);

    u32 value(unsigned number) const { return registers_[number]; }
    const float (&uniform(unsigned number) const)[4] { return uniforms_[number]; }
    void setProgram(const u32* code, unsigned words, const u32* descriptors, unsigned count);
    const Counters& counters() const { return counters_; }
    // Each unsupported feature adds one line, once.
    const std::vector<std::string>& missing() const { return missing_; }
    // Each cache rule that a list breaks adds one line, once. The model has no caches, so its picture
    // stays correct where a console can show old texels.
    const std::vector<std::string>& broken() const { return broken_; }

    // Set these to observe a frame. Return false from onDraw to skip the draw.
    std::function<bool(const Gpu&)> onDraw;
    std::function<void(const Vertex (&)[3])> onTriangle; // Before clipping and culling.
    std::function<void(const Fragment&)> onFragment;
    float levelBias{}; // Add to each texture level. Use a negative value for sharper pictures.

private:
    struct Texture;
    struct Target;
    struct Corner;

    void draw(bool indexed);
    void immediate(const float (&attribute)[4]);
    void run(const float (&input)[16][4], Vertex& out);
    void assemble(const Vertex& v);
    void triangle(const Vertex& a, const Vertex& b, const Vertex& c);
    void raster(const Corner& a, const Corner& b, const Corner& c);
    void fragment(const Target& t, Fragment& f, const Texture (&units)[3], const float (&uv)[3][2],
                  const float (&levels)[3]);
    Texture texture(unsigned unit);
    Color sample(const Texture& t, float u, float v, float level) const;
    Color texel(const Texture& t, unsigned level, int x, int y, unsigned fine) const;
    void combine(Fragment& f) const;
    void fog(Fragment& f) const;
    Color blend(Color source, Color old) const;
    void fill(u32 start, u32 end, u32 value, u32 control);
    void transfer(u32 from, u32 to, u32 size, u32 toSize, u32 flags);
    void copy(u32 from, u32 to, u32 bytes, u32 fromLine, u32 toLine);
    void lacks(const char* what);
    void breaks(const char* rule);
    void checkImages();
    void changed(u32 address, u32 size, bool flushed);
    void forgetTexels();
    void flushTargets();
    unsigned targetScale() const; // Samples of one pixel on each axis of the color buffer.

    Memory& memory_;
    std::array<u32, kRegisters> registers_{};
    float uniforms_[96][4]{};
    float fixed_[16][4]{};
    std::array<u32, 4096> code_{};
    std::array<u32, 128> descriptors_{};
    std::array<u32, 128> fog_{};
    u32 packet_[4]{};
    unsigned packed_{}, fixedPacked_{};
    std::vector<std::array<float, 4>> pending_; // Attributes of an immediate draw.
    Vertex strip_[2]{};
    unsigned held_{};
    bool odd_{};
    Counters counters_{};
    std::vector<std::string> missing_, broken_;

    struct Change { // Memory that the GPU wrote. A cache can still hold a part of it.
        u32 address, size;
        bool flushed, forgotten;
    };
    std::vector<Change> changes_;
    struct {
        u32 address, format;
    } shown_[3]{};        // The images of the last draw.
    bool noTexels_{true}; // The texture cache is empty.
};

// Decode helpers for figures and tests.
unsigned bitsPerPixel(unsigned format);       // Texture format number. Zero if unknown.
unsigned mortonIndex(unsigned x, unsigned y); // Index inside an 8 x 8 tile.

} // namespace pica

#endif // CITROGX_HOST_PICA_HPP
