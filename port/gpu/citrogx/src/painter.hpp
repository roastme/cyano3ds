// Convert a recorded frame to PICA200 command lists.
#ifndef CITROGX_PAINTER_HPP
#define CITROGX_PAINTER_HPP

#include "bounds.hpp"
#include "device.hpp"
#include "record.hpp"
#include "video.hpp"

#include <vector>

namespace citrogx {

// These resources must remain valid until the GPU completes the frame.
struct Fixed {
    std::vector<u32> program; // Upload commands for both vertex programs.
    u32 entry[2]{};           // Entry points for scene.v.pica and hand.v.pica.
    const native::Image* copies[device::kCopies]{};
    const native::Image* silhouettes{};
    const native::Image* mist{};
    // The screen buffers in place: color with filter, color and depth without.
    const native::Image *color{}, *texels{}, *depth{};
    const native::Image* glow[device::kGlows]{}; // Null without post().
    const Vertex* targetQuads{};    // kTargetQuads quads in the space of a target, from -1 to 1.
    const native::Image* fogRamp{}; // Alpha increases from 0 to 1 along s.
    const native::Image* white{};
    const u16* quads{}; // Each quad uses indices 0, 1, 2, 0, 2, 3 relative to its first vertex.
};
constexpr unsigned kQuads = 4096;

// The quads of Fixed::targetQuads that one pass draws.
struct Quads {
    u8 first, count;
};
constexpr Quads kWholeTarget{0, 1}, // UVs go from 0 to 1.
    kScreenCopy{1, 4};              // The screen and eight pixels more at its two open sides.
constexpr unsigned kTargetQuads = 5;

unsigned crookedImages(); // Number of unaligned image references.

struct Count {
    unsigned draws{}, triangles{}, culled{}, words{};
    bool overflow{};
    unsigned parts{}; // Command lists in this frame.
    device::Part part[device::kMostParts]{};
};

class Painter {
public:
    explicit Painter(const Fixed& fixed) : fixed_(fixed), made_(kMade), state_(kMade) {}
    // Set halfway for interpolation. Set first for the first frame of the step.
    Count paint(const Record& record, bool halfway, bool first, Words& out);
    static constexpr unsigned kNotes = 2048;
    VideoMemory& video() { return video_; }
    const Entry** notes{}; // Optional source entry for each profiled draw.

private:
    static constexpr unsigned kMade = 4096; // Recompute excess matrices on demand.

    // Budgets in 32-bit words. Check the room for a complete draw before the first write.
    static constexpr std::size_t kSurfaceRoom = 352; // State of one surface.
    static constexpr std::size_t kGroupRoom = 4 * 3 * native::kGroupMatrices + 64; // Palette and draw.
    static constexpr std::size_t kFillRoom = kSurfaceRoom + kGroupRoom + 64; // One pass over a target.
    static constexpr std::size_t kStartRoom = 192; // Fixed state, viewport, scissor and list end.

    // Screen copies persist across frames. Rotation maps t to u and s to v.
    // uEnd and vEnd bound the valid texels.
    struct Cover {
        float u0, u1, v0, v1, uEnd, vEnd, width, height;
    };
    static Cover cover(float x, float y, float width, float height);
    struct Line { // One texture coordinate: x * s + y * t + end.
        float x, y, end;
    };
    struct MeshPlace { // Physical addresses.
        u32 vertices, indices;
        bool valid() const;
    };

    // Lists, targets and the camera. See painter.cpp.
    void start(u32 rgba);
    void endList(device::After after, const ReadEntry* read = nullptr);
    void target(const device::Target& t);
    void drawTo(const device::Target& t);
    void into(const device::Target& t);
    void into(const device::Target& t, unsigned width, unsigned height);
    void fill(const Surface& s, Quads which = kWholeTarget);
    void empty(u32 rgba);
    void clear(u32 rgba);
    void dropTexels();
    void eye(const Eye& e);
    void sendProjection();
    void uniforms(unsigned first, unsigned count, const float (*values)[4]);
    void window(float x, float y, float width, float height);
    void clip(const ScissorEntry& e);
    void clipSides();
    void copy(const CopyEntry& e);
    void read(const ReadEntry& e);
    const Entry* silhouette(const SilhouetteEntry& e);
    void mist(const BatchEntry& e);

    // Images, combiners, light and pixel tests. See material.cpp.
    void surface(const Surface& s, const float* step, bool byHand); // UV scale for each input pair.
    void pixels(const Surface& s);
    const native::Image& imageOf(const Surface& s, unsigned unit, bool ramp) const;
    const Cover* coverOf(const Surface& s, unsigned unit) const;
    void image(unsigned unit, const native::Image& image, bool divided);
    void lines(const Surface& s, unsigned unit, const native::Image& t, float step,
               Line (&line)[2]) const;
    u32 textures(const Surface& s, const float* step, unsigned& grey);
    void coordinatesByHand(const Surface& s, const float* step);
    void stages(const native::Look& look, const u8 (&values)[native::P_Count], unsigned grey);
    u32 shades(const Surface& s, const u8 (&values)[native::P_Count]);
    unsigned lights(const Surface& s, float (*rows)[4]);
    void fog(const Surface& s, float* row) const;
    void measured(const Surface& s, const Pose& pose, unsigned joint, const float* origin);
    void switches(bool uneven);

    // Vertices, matrices and draws. See geometry.cpp.
    void mesh(const MeshEntry& e);
    void skinned(const MeshEntry& e, const native::Shape& s);
    void rigid(const MeshEntry& e, const native::Shape& s);
    void clusters(const MeshEntry& e, const native::Shape& s, u32 indices, const Planes& planes,
                  unsigned active);
    void copies(const MeshEntry& e);
    void batch(const BatchEntry& e);
    bool prepare(const MeshEntry& e, const native::Shape& s, MeshPlace& place);
    bool hidden(const Bounds::Bones& bones, const Matrix* const* m) const;
    MeshPlace placeOf(const native::Shape& s, const u8* base, const void* vertices = nullptr);
    void vertices(u32 at, u32 flags, unsigned stride); // Use a physical address.
    void constants(u32 slots);
    void motion(float part);
    Matrix inWorld(const Pose& pose, unsigned number) const;
    const Matrix* inFront(const Pose& pose, unsigned number, Matrix& spare, bool& uneven);
    void planesOf(const Matrix& pose, Planes& planes) const;
    void palette(const Matrix* const* m, unsigned count);
    void indexed(u32 at, u32 count, bool strip);
    void arrays(unsigned primitive, u32 count);

    // Passes over the finished scene. See post.cpp.
    void post(const Post& p);
    void spread(const Post& p);
    void hollows(const Post& p);

    void set(unsigned r, u32 value, u32& kept, unsigned mask = 15) {
        if (kept == value) {
            return;
        }
        kept = value;
        w_->one(r, value, mask);
    }

    const Fixed& fixed_;
    VideoMemory video_;
    Bounds bounds_;
    Words* w_{};
    Count count_{};
    u32* listStart_{};
    bool halfway_{}, first_{};

    // Active camera.
    float projection_[4][4]{}; // Use the unrotated projection for culling.
    Matrix view_{};            // World to view space.
    Matrix back_{};            // View to world space.
    Matrix half_{};            // Current view to interpolated view.
    bool moving_{};
    float vertexPart_{};        // Scale for vertex displacement.
    float window_[4]{};         // Left, top, width, height
    float side_[4]{1, 1, 1, 1}; // Frustum sides after the scissor: left, right, bottom, top.
    ScissorEntry scissor_{};
    // The cell origin is relative to the bottom left. A negative x selects the screen.
    int cellX_{-1}, cellY_{};
    float pictureWindow_[4]{}; // Restore the screen viewport after a silhouette pass.
    ScissorEntry pictureScissor_{};
    Cover covers_[device::kCopies + 1]{}; // The last slot holds kOwnPicture.

    // Cache pose matrices for the active view.
    std::vector<Matrix> made_;
    std::vector<u8> state_; // 0 unavailable, 1 ready, 3 requires a normal transform.
    u32 stamp_{};           // A matching pose stamp identifies the current view.
    u32 used_{};

    // Cache surface state separately from per-mesh transforms.
    const Surface* last_{};
    float lastStep_[2]{};
    bool plain_{};   // Select hand.v.pica.
    u32 switches_{}; // Vertex shader flags.
    struct Unit {
        u8 rows;
        bool normal;
        const Cover* cover;
        float size[3];
    };
    Unit measured_[3]{}; // A zero row count disables the per-mesh transform.
    bool measures_{};
    bool newImage_{}; // A unit has another image since the last draw.

    // Last values sent to the GPU.
    // Only restricted register fields can use a sentinel. RGBA values use all 32 bits.
    static constexpr u32 kUnknown = 0xDEADBEEF;
    u32 uniformMask_{};
    float uniforms_[28][4]{}; // Projection through movement, after the palette.
    u32 stage_[6][5]{};
    u32 unit_[3][6]{};
    u32 units_{}, bools_{}, buffer_{}, bufferColor_{}, format_{}, entry_{};
    u32 alphaTest_{}, operation_{}, blend_{}, logic_{}, depth_{}, cull_{}, marks_{}, markOperation_{};
    u32 access_{};
    float motion_{};
};

} // namespace citrogx

#endif // CITROGX_PAINTER_HPP
