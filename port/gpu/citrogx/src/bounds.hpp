// Find geometry outside the view before it reaches the command list.
#ifndef CITROGX_BOUNDS_HPP
#define CITROGX_BOUNDS_HPP

#include "words.hpp"
#include "citrogx/native_format.h"

#include <vector>

namespace citrogx {

struct Box {
    float center[3], half[3];
};

// Left, right, bottom, top, near and far. A point x is inside if dot(plane, x) >= 0.
using Planes = float[6][4];
constexpr unsigned kAllPlanes = 0x3F, kOutside = 0x40;

// Test the planes in the active mask. Return the planes that cross the box: zero if it is inside.
// Return kOutside if one plane excludes the box.
unsigned crossing(const Planes& planes, const float* center, const float* half, unsigned active);

// Bounds of immutable vertex data. The worker computes them once and keeps them between pictures.
// Each lookup returns null if the data can change or if the work of this picture is complete.
class Bounds {
public:
    // Long clusters split into runs of triangles. The order of the indices stays the same.
    static constexpr unsigned kRuns = 4;
    struct Runs {
        const u8* vertices;
        const u16* indices;
        unsigned epoch, stamp, count, stride;
        Box box[kRuns];
        // Index after run n, relative to the cluster.
        static constexpr unsigned end(unsigned indexCount, unsigned n) {
            return indexCount / 3 * (n + 1) / kRuns * 3;
        }
    };
    // One box for each matrix of a skinned group, in the space of the matrix.
    struct Bones {
        const u8* vertices;
        const u16* indices;
        unsigned count, epoch, mask, stamp, stride; // Bit n of mask: box n has vertices.
        Box box[native::kGroupMatrices];
    };

    void begin(); // Call once per picture.
    const Runs* runs(const u8* base, const native::Shape& s, const native::Cluster& c);
    const Bones* bones(const u8* base, const native::Shape& s, const native::Group& g);

private:
    // Indices to read per picture.
    static constexpr unsigned kRunWork = 4096, kBoneWork = 12000;
    static constexpr unsigned kIdle = 8; // Pictures without use before a slot can be replaced.

    std::vector<Runs> runs_{1024};
    std::vector<Bones> bones_{256};
    unsigned picture_{}, runWork_{}, boneWork_{};
};

} // namespace citrogx

#endif // CITROGX_BOUNDS_HPP
