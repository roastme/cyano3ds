#ifndef CITROGX_MIST_HPP
#define CITROGX_MIST_HPP

#include "render.hpp"

namespace citrogx {
// Reserve four vertices relative to origin() per quad. Use 1 to kMostQuads quads.
// Other counts return null. Use source-over blending without depth.
// Batches of 48 or more quads can use a smaller target.
MovingVertex* mistQuads(const Surface* surface, unsigned count);
void directMist(bool direct); // Force subsequent batches to use the main draw path.
} // namespace citrogx
#endif
