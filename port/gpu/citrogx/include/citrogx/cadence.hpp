#pragma once
#include <cstdint>
namespace citrogx {
// Read on the recording thread. tick is the last refresh tick.
// buildUs and gpuUs accumulate microseconds for timed pictures.
// waitTicks counts time in beginStep() waits, in system ticks.
struct Cadence {
    std::uint64_t tick{}, buildUs{}, gpuUs{};
    // over10ms counts pictures with build time or GPU time above 10 ms.
    unsigned shown{}, repeats{}, intermediate{}, over10ms{};
    std::uint64_t waitTicks{};
};
Cadence cadence();
// Use 0 for automatic selection, 60 for two pictures, or any other rate for one.
unsigned picturesForStep(unsigned requestedHz);
bool drawingPair();
// Copy the preceding intermediate picture in capture() format.
// Return false if the pair is incomplete or the copy fails.
bool captureBetween(std::uint8_t* rows);
// Return true if the latest submitted picture is on screen. Wait up to seven refreshes.
bool awaitLatest();
// Relative error is abs(fx - fy) / fy for scene projections in pixels.
struct ProjectionCheck {
    unsigned views{};
    float worstRelativeError{};
};
// Return the current sample before an optional reset.
ProjectionCheck projectionCheck(bool reset = false);
} // namespace citrogx
