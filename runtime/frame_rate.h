#pragma once
// PES17_FPS_LIMIT: how many frames a second the title draws at most.
//
// Unset or 60 is the console's pacing: a frame is retired at the display's
// blank. The pause panel can move the limit mid-match (env::Live), so Limit()
// loads the live value every call; 0 is no limit. Under 60 the limit is kept
// at the swap (PaceSwap below); at or over it the presenter's pacing and the
// display's blank are what hold the rate.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <thread>
#include "env.h"

namespace frame_rate
{
    constexpr uint32_t kConsole = 60;

    // 0 is no limit, and 1000 is the most that is taken. The registry entry is
    // cached once; the value itself is loaded live, so a panel change lands
    // on the next frame.
    inline uint32_t Limit()
    {
        static env::LiveValue& value = env::Live("PES17_FPS_LIMIT");
        if (value.state.load(std::memory_order_relaxed) == 0) return kConsole;
        const double asked = value.real.load(std::memory_order_relaxed);
        if (!(asked > 0.0)) return 0;
        return uint32_t(std::min(asked, 1000.0));
    }

    // Under the console's 60 the limit is kept
    // where the title submits a frame: VdSwap waits until a frame's length has
    // passed since the last one. Called from the thread that swaps.
    inline void PaceSwap()
    {
        const uint32_t limit = Limit();
        if (limit == 0 || limit >= kConsole) return;
        using clock = std::chrono::steady_clock;
        static clock::time_point next{};
        const auto now = clock::now();
        const auto period = std::chrono::microseconds(1000000 / limit);
        if (now < next) std::this_thread::sleep_until(next);
        // A frame that ran long does not owe the ones it missed.
        next = (now > next + period) ? now + period : next + period;
    }

    // Frames are retired at the blank, one a blank, as on the console.
    inline bool Console() { return Limit() == kConsole; }
}
