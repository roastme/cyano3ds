// Add light and shade to the finished scene. The passes read the color and depth buffers in place.
#ifndef CITROGX_POST_HPP
#define CITROGX_POST_HPP

#include "citrogx/render.hpp"

namespace citrogx {

struct Post {
    // Bloom: bright pixels spread light over their neighbors.
    float glow{};           // Strength from 0 to 1. Zero disables the pass.
    float threshold{0.8f};  // Brightness from 0 to 2 at which a pixel starts to spread light.
    float tint[3]{1, 1, 1}; // Color of the light, 0 to 1 per channel.

    // Ambient occlusion: corners between surfaces get darker.
    // The pass covers eye distances from 128 to about 1500 times the near distance.
    float corners{}; // Strength from 0 to 1. Zero disables the pass.

    // Multiply each pixel by 1 + its alpha. Use alpha for light above white.
    // Pixels with alpha of their own then get less corner shade.
    bool light{};
};

// Set the second argument of start() to reserve 320 KiB of VRAM for bloom and corner shade.
// Return true if the renderer holds this memory. Without it, only Post::light has an effect.
bool postReady();

// Record the pass after the last draw of the scene and before the interface.
// The pass covers the full screen. With corners or light, it sets the alpha of the screen to zero.
void post(const Post& settings);

} // namespace citrogx

#endif // CITROGX_POST_HPP
