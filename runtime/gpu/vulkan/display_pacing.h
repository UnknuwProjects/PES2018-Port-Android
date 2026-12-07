#pragma once
// Display pacing (PES17_TESTING_DISPLAY_PACING, the pause panel's Testing
// tab): presents released against the display's own refresh grid instead of
// whenever the frame happens to finish.
//
// Today the swapchain is FIFO, so a present submitted early is shown at the
// next blank in queue order -- but nothing ties the cadence that feeds the
// queue to the blanks. PaceSwap (frame_rate.h) holds a 30 fps title to
// 33.333 ms from an arbitrary phase, the guest's blank follows the display's
// rate but not its phase, and a panel at 59.94 Hz has blanks 33.367 ms
// apart in pairs: the arrival phase drifts a blank every few hundred
// frames, and a frame that lands just after the compositor's latch is held
// three blanks while its neighbour is held one. That beat is judder no
// frame rate number shows.
//
// The presenter already knows the grid: VK_KHR_present_wait says when each
// present reached the screen (presenter.cpp's Waiter), which is the blank's
// phase measured on the same steady clock. This is the arithmetic that
// turns that anchor into a release time. A frame is planned for a target
// blank -- every blank at the console's 60 on a 60 Hz panel, every second
// blank at a 30 limit, and so on -- and the present is held until a lead
// before that blank if it finished early. A frame that finished late is
// presented at once, as today, and the schedule re-anchors on the blank it
// will actually reach, so a miss costs one uneven hold and never a burst of
// catch-up. A constant error in the anchor (the wait returns a little
// after the blank) shifts every release by the same amount: at worst a
// blank of latency, never uneven spacing, which is why the lead sits a
// third of a period before the blank, far from either latch edge.
//
// Frame generation plans once per pair: the made frame takes the planned
// blank, the real frame follows it through FIFO onto the next, and the
// pair's spacing is the 30 limit's two blanks. The second present is never
// planned, so the two schedulers cannot fight.
//
// Pure arithmetic over nanosecond timestamps, kept out of the presenter so
// the checks in tests/ can table it without a window or a GPU. Anything
// that does not divide the refresh evenly -- a 40 limit on 60 Hz, no limit
// at all, a limit above the refresh -- plans nothing and the present goes
// out exactly as it does today.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace vk::displaypacing
{
    // How stale the last displayed frame may be and still anchor the grid.
    // A paused or static picture shows nothing for a while; the first frame
    // after it goes out unplanned and re-anchors the rest.
    constexpr int64_t kAnchorFreshNs = 500'000'000;

    // Blanks between planned presents for `limit` frames a second on a
    // display of `periodNs`, or 0 when the limit does not divide the
    // refresh closely enough to lock to it. 30 on 60 Hz is 2, 30 on
    // 120 Hz is 4, 60 on 90 Hz and 40 on 60 Hz are 0: those cadences
    // cannot land on the same phase twice, and forcing them would trade
    // the title's even spacing for the display's.
    inline uint32_t BlanksPerFrame(uint32_t limit, int64_t periodNs)
    {
        if (!limit || periodNs < 4'000'000 || periodNs > 40'000'000) return 0;
        const double interval = 1e9 / double(limit);
        const long blanks = std::lround(interval / double(periodNs));
        if (blanks < 1 || blanks > 8) return 0;
        if (std::abs(double(blanks) * double(periodNs) - interval) > interval * 0.02) return 0;
        return uint32_t(blanks);
    }

    // How far before its blank a present is released: a third of a period,
    // held between 2 and 6 ms. Early enough for the blit and the
    // compositor's latch, late enough that the frame is not queued a blank
    // ahead of the one it was planned for.
    inline int64_t LeadNs(int64_t periodNs)
    {
        return std::clamp<int64_t>(periodNs / 3, 2'000'000, 6'000'000);
    }

    // The closest a frame may finish to its blank and still be planned for
    // it. Inside this the blank is treated as missed and the schedule moves
    // to the next reachable one, rather than gambling on the latch.
    inline int64_t MinLeadNs(int64_t periodNs)
    {
        return std::min(LeadNs(periodNs), std::max<int64_t>(periodNs / 8, 1'000'000));
    }

    struct Scheduler
    {
        int64_t nextTargetNs = 0;   // the blank the next planned present is for; 0 = unplanned
        int64_t periodNs = 0;       // the period the schedule was made with
        uint32_t blanks = 0;        // blanks between planned presents
        uint64_t resyncs = 0;       // times the schedule re-anchored on the grid
    };

    struct Decision
    {
        bool engage = false;        // false: present exactly as today
        int64_t waitUntilNs = 0;    // hold the present until this; 0 = at once
        int64_t targetNs = 0;       // the blank this present is planned for
    };

    namespace detail
    {
        // The first grid blank at or after `at`, on the grid the anchor
        // measured: anchor + k * period.
        inline int64_t FirstBlankAtOrAfter(int64_t at, int64_t anchorNs, int64_t periodNs)
        {
            const int64_t diff = at - anchorNs;
            const int64_t k = diff >= 0 ? (diff + periodNs - 1) / periodNs : diff / periodNs;
            return anchorNs + k * periodNs;
        }

        // How far `target` sits off the anchor's grid, in (-period/2, period/2].
        inline int64_t PhaseOffset(int64_t target, int64_t anchorNs, int64_t periodNs)
        {
            int64_t offset = (target - anchorNs) % periodNs;
            if (offset > periodNs / 2) offset -= periodNs;
            if (offset <= -periodNs / 2) offset += periodNs;
            return offset;
        }
    }

    // Plan one present. `nowNs` is when the frame is ready to present,
    // `anchorNs` when the last present reached the screen, `periodNs` the
    // display's measured period and `blanks` from BlanksPerFrame. Called
    // once per real frame -- once per pair under frame generation.
    inline Decision Plan(Scheduler& state, int64_t nowNs, int64_t anchorNs,
                         int64_t periodNs, uint32_t blanks)
    {
        if (!blanks || periodNs < 4'000'000 || periodNs > 40'000'000 ||
            anchorNs <= 0 || anchorNs > nowNs || nowNs - anchorNs > kAnchorFreshNs)
        {
            state.nextTargetNs = 0;
            return {};
        }
        const int64_t minLead = MinLeadNs(periodNs);
        int64_t target = 0;
        const bool periodChanged = state.periodNs &&
            std::abs(periodNs - state.periodNs) > state.periodNs / 100;
        if (!state.nextTargetNs || state.blanks != blanks || periodChanged)
        {
            // A fresh schedule, a new limit, frame generation coming or
            // going, or the panel changing rate: start from the first
            // blank this frame can still reach.
            target = detail::FirstBlankAtOrAfter(nowNs + minLead, anchorNs, periodNs);
            state.resyncs++;
        }
        else if (state.nextTargetNs <= nowNs - periodNs)
        {
            // A stall -- a load, a pause, a hitch longer than a blank.
            // The missed blanks are not owed; start again from here.
            target = detail::FirstBlankAtOrAfter(nowNs + minLead, anchorNs, periodNs);
            state.resyncs++;
        }
        else if (std::abs(detail::PhaseOffset(state.nextTargetNs, anchorNs, periodNs)) >
                 periodNs / 4)
        {
            // The grid moved under the schedule -- the panel changed rate
            // in a way the period has not caught up with, or the anchor
            // was measured late. Snap to the grid near the planned blank
            // so the spacing survives the correction.
            target = detail::FirstBlankAtOrAfter(
                std::max(nowNs + minLead, state.nextTargetNs - periodNs / 2),
                anchorNs, periodNs);
            state.resyncs++;
        }
        else
            target = state.nextTargetNs;

        Decision decision;
        decision.engage = true;
        decision.targetNs = target;
        const int64_t release = target - LeadNs(periodNs);
        if (nowNs < release && release - nowNs <= int64_t(blanks) * periodNs)
            decision.waitUntilNs = release;

        // Advance. A frame that missed its blank shows at the first one it
        // can reach, and the next is planned a full spacing after that --
        // the parity flips with the miss instead of leaving a one-blank
        // hold behind it.
        if (nowNs > target - minLead)
            state.nextTargetNs = detail::FirstBlankAtOrAfter(nowNs + minLead, anchorNs, periodNs) +
                                 int64_t(blanks) * periodNs;
        else
            state.nextTargetNs = target + int64_t(blanks) * periodNs;
        state.periodNs = periodNs;
        state.blanks = blanks;
        return decision;
    }
}
