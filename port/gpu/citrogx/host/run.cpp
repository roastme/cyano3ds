// Run an example without a console and save its last picture.
// Compile the example with main renamed to example.
#include "3ds.h"
#include "picture.hpp"

#include <charconv>
#include <cstdio>
#include <cstring>

int example();

// The key of each letter of KEYS. U and D are the D-Pad. Other letters press nothing.
static u32 keyOf(char letter) {
    switch (letter) {
    case 'A':
        return KEY_A;
    case 'B':
        return KEY_B;
    case 'X':
        return KEY_X;
    case 'Y':
        return KEY_Y;
    case 'L':
        return KEY_L;
    case 'R':
        return KEY_R;
    case 'U':
        return KEY_DUP;
    case 'D':
        return KEY_DDOWN;
    default:
        return 0;
    }
}

int main(int argc, char** argv) {
    const auto positive = [](const char* text, unsigned& value) {
        const char* end = text + std::strlen(text);
        const auto result = std::from_chars(text, end, value);
        return result.ec == std::errc{} && result.ptr == end && value > 0;
    };
    unsigned steps, scale = 1;
    // The PNG writer uses one IDAT chunk. At 64x it holds about 1.6 GB of RGBA data.
    if (argc < 3 || argc > 5 || !positive(argv[1], steps) ||
        (argc > 3 && (!positive(argv[3], scale) || scale > 64))) {
        std::fprintf(stderr, "Usage: %s STEPS PICTURE.png [SCALE [KEYS]]\n", argv[0]);
        return 2;
    }
    hostFrames(steps);
    citrogx::host::setScale(scale);
    for (unsigned step = 0; argc > 4 && argv[4][step]; ++step) {
        hostKeys(step, keyOf(argv[4][step]));
    }
    if (const int failed = example()) {
        return failed;
    }
    const auto* gpu = citrogx::host::gpu();
    for (const auto& what : gpu->missing()) {
        std::fprintf(stderr, "The software PICA200 has no %s.\n", what.c_str());
    }
    for (const auto& rule : gpu->broken()) {
        std::fprintf(stderr, "%s\n", rule.c_str());
    }
    if (!citrogx::host::writePng(argv[2], citrogx::host::lcd())) {
        std::fprintf(stderr, "Cannot write %s.\n", argv[2]);
        return 1;
    }
    return 0;
}
