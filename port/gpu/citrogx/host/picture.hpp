// Draw with the engine on a computer. Read, compare and save the pictures.
#ifndef CITROGX_HOST_PICTURE_HPP
#define CITROGX_HOST_PICTURE_HPP

#include "pica.hpp"

#include <cstdint>
#include <functional>
#include <vector>

namespace citrogx::host {

// RGBA8, top row first.
struct Picture {
    unsigned width{}, height{};
    std::vector<std::uint8_t> pixels;

    explicit operator bool() const { return !pixels.empty(); }
    std::uint8_t* at(unsigned x, unsigned y) { return &pixels[(std::size_t(y) * width + x) * 4]; }
    const std::uint8_t* at(unsigned x, unsigned y) const {
        return &pixels[(std::size_t(y) * width + x) * 4];
    }
};

// Keep scale * scale samples for each pixel. The LCD picture is then 400 * scale pixels wide.
// Call before citrogx::start(). The scale does not change the picture at scale 1.
void setScale(unsigned scale);
// The software GPU and its memory. Null before the first start.
// Change the hooks of the GPU only while the engine has no work.
pica::Gpu* gpu();
pica::Memory* memory();

// Record one step, wait until its pictures are complete and return the last one.
Picture draw(const std::function<void()>& scene, unsigned pictures = 1);
// The picture on the LCD. It stays available after citrogx::stop().
Picture lcd();
// A tiled color buffer as the LCD shows it. Give the size on the screen: 400 x 240 for the screen target.
// Format 0 is RGBA8, 1 RGB8, 2 RGB5A1, 3 RGB565, 4 RGBA4. rowWidth is the width of the buffer in texels.
Picture buffer(std::uint32_t address, unsigned width, unsigned height, unsigned format,
               unsigned rowWidth);

struct Difference {
    unsigned most{}; // The largest difference of one channel.
    double mean{};   // The mean difference of R, G and B.
    double share{};  // The part of the pixels with a difference above the limit.
};
// Return a difference of 255 if the sizes are not equal.
Difference compare(const Picture& a, const Picture& b, unsigned limit = 0);

// Write a PNG file without compression.
bool writePng(const char* path, const Picture& picture);

} // namespace citrogx::host

#endif // CITROGX_HOST_PICTURE_HPP
