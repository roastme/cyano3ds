// The loop of the larger examples: start, record 30 steps each second, stop.
#ifndef CITROGX_SCENES_PLAY_HPP
#define CITROGX_SCENES_PLAY_HPP

#include <3ds.h>
#include <citrogx/cadence.hpp>
#include <citrogx/render.hpp>

#include <cstdio>

namespace scenes {

// Show the text on the bottom screen and call make(). Then call step(keys) until START.
// The two functions return false after an error.
template <class Make, class Step> int play(const char* text, bool post, Make&& make, Step&& step) {
    gfxInit(GSP_BGR8_OES, GSP_RGB565_OES, false);
    consoleInit(GFX_BOTTOM, nullptr);
    std::printf("%s\x1b[26;2HLoading", text);
    bool ok = citrogx::start(nullptr, post) && make();
    std::printf("\x1b[26;2H%s", ok ? "       " : "Startup failed. Push START.");
    if (!ok) {
        while (aptMainLoop()) {
            hidScanInput();
            if (hidKeysDown() & KEY_START) {
                break;
            }
            gspWaitForVBlank();
        }
    }
    while (ok && aptMainLoop() && !citrogx::stopped()) {
        hidScanInput();
        const u32 keys = hidKeysDown();
        if (keys & KEY_START) {
            break;
        }
        // One step is two refreshes. The engine selects one or two pictures for it.
        const unsigned next = citrogx::refreshes() + 2;
        citrogx::beginStep(citrogx::picturesForStep(0));
        if (citrogx::stopped()) {
            break;
        }
        ok = step(keys);
        citrogx::endStep();
        citrogx::waitRefresh(next);
    }
    const bool stalled = citrogx::stopped();
    citrogx::stop();
    gfxExit();
    return ok && !stalled ? 0 : 1;
}

} // namespace scenes

#endif // CITROGX_SCENES_PLAY_HPP
