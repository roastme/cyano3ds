#ifndef CITROGX_ZONE_HPP
#define CITROGX_ZONE_HPP

#include "citrogx/render.hpp"

namespace citrogx {

// Use a mask for subsequent draws. Pass nullptr to disable it.
// The mask needs one texture unit and one stage. Meshes can use two passes.
// The renderer can omit fog or an image. If the mask cannot fit, it draws the full surface.
// Reserve the stencil for the inside pass. Clear bit kZoneMark after use.
constexpr unsigned kZoneMark = 7;
struct Zone {
    // Use high alpha inside the mask and low alpha outside.
    const native::Image* round;
    Matrix fromEye; // Transform eye positions to mask coordinates.
    bool inside;    // Set to false to invert the mask.
};
void zone(const Zone* zone); // Keep the zone and its image valid until the step completes.
bool zoned();
bool zoneTookFog(); // Check after a masked draw. Apply omitted fog separately.

} // namespace citrogx

#endif // CITROGX_ZONE_HPP
