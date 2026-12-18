#pragma once
// PES17_FPS_LIMIT: how many frames a second the title draws at most.
//
// Unset or 60 is the console's pacing: a frame is retired at the display's
// blank. The pause panel can move the limit mid-match (env::Live), so Limit()
// loads the live value every call; 0 is no limit. Under 60 the limit is kept
// at the swap (PaceSwap below). Above 60 (or unlimited) the guest blank
// itself runs at the chosen rate, capped by the display's refresh
// (vk::GuestBlankPeriod), because the title's flip retires one frame a
// blank: a faster limit with a 60 Hz blank would still draw 60.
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

    // What dynamic resolution and the performance hint aim at: the
    // chosen limit, and for unlimited the slider's top (300), the
    // fastest rate the panel can name. The guest timebase runs in
    // real time whatever this says, so a higher limit only lets the
    // title draw more frames; it never speeds the game up. The blank
    // itself is capped by the display refresh (GuestBlankPeriod).
    inline uint32_t TargetFps()
    {
        const uint32_t limit = Limit();
        return limit ? std::min(limit, 300u) : 300u;
    }

    // The rate dynamic resolution can actually aim at: the chosen limit,
    // capped at the console's 60. The title is built for 60; a 166 limit
    // aimed the passes at a 6.5 ms budget no match frame meets (GPU EMA
    // 12-25 ms in the device log), so the scale sat at its floor and
    // hunted, remaking targets instead of settling. The slider still
    // names up to 300 and the blank still follows it where the title
    // can use it; only the resolution budget stops chasing it. Frame
    // generation draws 30 real frames whatever the limit says.
    inline uint32_t EffectiveTargetFps(uint32_t limit, double refreshHz, bool frameGeneration)
    {
        if (frameGeneration) return 30;
        uint32_t target = limit ? std::min(limit, kConsole) : kConsole;
        if (refreshHz > 20.0)
            target = std::min(target, uint32_t(refreshHz + 0.5));
        return std::max(target, 15u);
    }

    // Whether a faster-than-console blank is earning its keep. At a 166
    // limit the blank ran at the 120 Hz refresh through a whole match
    // the title could only fill 61-118 swaps of every 600 blanks: the
    // extra interrupts just woke guest threads to wait on fences, the
    // submission queue stayed saturated and the phone held thermal
    // status 3. When fewer than 30% of blanks retire a frame, the
    // blank falls back to the console's 60; it earns the fast rate
    // back when 90% of console blanks retire one (menus do, matches
    // on a hot phone do not). Fed one window of 600 blanks at a time.
    struct BlankGovernor
    {
        bool fast = true;
        void Observe(uint64_t swaps, uint64_t blanks)
        {
            if (!blanks) return;
            if (fast && swaps * 10 < blanks * 3) fast = false;
            else if (!fast && swaps * 10 >= blanks * 9) fast = true;
        }
    };

    // How many renderer submissions may be unfinished at once. Three
    // slots saturated in the device log (mean depth 3.00): the third
    // submission only banks a frame of latency and fills the driver's
    // queue, so the submit that follows it -- and the presenter's,
    // behind the same queue mutex -- waits inside the driver. Two is
    // one executing and one queued; the consumer records the next into
    // the third slot meanwhile, so a GPU-bound title keeps the same
    // rate with less latency. Frame generation's real frames take
    // the same budget (the made frame is the presenter's, not a
    // renderer submission). The deep queue is the player's own opt-in
    // to depth, so it keeps every slot it asked for.
    inline uint32_t InFlightBudget(uint32_t slots, bool deepQueue, bool frameGeneration)
    {
        (void)frameGeneration;
        if (deepQueue || slots < 2) return slots;
        return 2;
    }

    // The fastest submissions are worth pacing to, or 0 for no pace.
    // Above the console's 60 the blank already runs at the limit capped
    // by the refresh, but a fast menu still finishes frames quicker
    // than the display takes them: each extra present blocks in the
    // FIFO swapchain holding the queue mutex, and the renderer's next
    // submit waits behind it. Pacing submissions to the period the
    // screen can actually show -- the limit, or the refresh when the
    // limit is past it, from the reported refresh alone, no
    // present-wait -- removes that block without showing one frame
    // less. At or under 60 the blank (or PaceSwap) already paces, and
    // frame generation's real frames are paced by its own half-rate
    // limit, so neither is paced again here. The slider still names
    // 300 and the guest still runs in real time; only submissions
    // faster than the screen are spread out.
    inline uint64_t SubmitPeriodNs(uint32_t limit, double refreshHz, bool frameGeneration)
    {
        if (frameGeneration || (limit != 0 && limit <= kConsole)) return 0;
        const uint64_t display = refreshHz > 20.0
                                     ? uint64_t(1'000'000'000.0 / refreshHz)
                                     : 0;
        if (!limit) return display;
        const uint64_t wanted = 1'000'000'000ull / limit;
        return display ? std::max(wanted, display) : wanted;
    }

    // The pace brake's grid: one submission a period, woken a lead
    // early (a slice of the period, at most a millisecond) so sleep
    // overshoot does not drop a menu under the refresh it is paced to.
    // A frame that ran long does not owe the ones it missed: a gap of
    // more than a period re-anchors the grid at that frame, so a pause
    // or a stall is never followed by a burst catching up.
    struct PaceBrake
    {
        uint64_t nextNs = 0;   // when the next submission is due; 0 = unanchored

        // How long to wait before the submission at `nowNs` is due.
        // Call once a submission; a period of 0 stands the brake down
        // and drops the grid, so a limit change re-anchors cleanly.
        uint64_t WaitNs(uint64_t nowNs, uint64_t periodNs)
        {
            if (!periodNs) { nextNs = 0; return 0; }
            if (!nextNs || nowNs > nextNs + periodNs)
            {
                nextNs = nowNs + periodNs;
                return 0;
            }
            const uint64_t lead = std::min(periodNs / 8, uint64_t(1'000'000));
            const uint64_t wakeNs = nextNs - lead;
            nextNs += periodNs;
            return wakeNs > nowNs ? wakeNs - nowNs : 0;
        }
    };

    // The guest blank's period. At or under the console's 60 the measured
    // display period is followed when it is fresh (0 keeps the title's own
    // 60 Hz clock). Above 60, or unlimited, the blank runs at the chosen
    // rate capped by the refresh -- and that must not need present-wait:
    // on a device without it no present is ever measured, the measured
    // period stayed stale for ever, and a 166 or 300 limit still retired
    // one frame per 60 Hz blank. The refresh the app reports is enough.
    inline uint64_t GuestBlankPeriodNs(uint32_t limit, double refreshHz,
                                       uint64_t measuredPeriodNs, bool measuredFresh,
                                       bool nominalDisplay)
    {
        if (limit != 0 && limit <= kConsole)
            return (measuredFresh && nominalDisplay) ? measuredPeriodNs : 0;
        const uint64_t display = refreshHz > 20.0
                                     ? uint64_t(1'000'000'000.0 / refreshHz)
                                     : (measuredFresh ? measuredPeriodNs : 0);
        if (!limit) return display;
        const uint64_t wanted = 1'000'000'000ull / limit;
        return display ? std::max(wanted, display) : wanted;
    }
}
