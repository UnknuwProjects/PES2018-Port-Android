// The display pacing scheduler (runtime/gpu/vulkan/display_pacing.h).
// It is pure arithmetic over nanosecond timestamps -- when a frame is
// ready, when the last present reached the screen, the display's period --
// so the shapes that matter are checked here without a phone: the console's
// 60 on a 60 Hz panel, a 30 limit on 60 and 120 Hz, frame generation's
// pair taking alternate blanks, a frame that misses its blank, a stall, the
// panel changing rate, and the cadences that must plan nothing at all
// because they do not divide the refresh.
#include "gpu/vulkan/display_pacing.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
    int g_checks = 0;
    int g_failures = 0;

    void Check(bool ok, const std::string& what)
    {
        g_checks++;
        if (!ok)
        {
            g_failures++;
            std::printf("FAIL: %s\n", what.c_str());
        }
    }

    using namespace vk::displaypacing;

    constexpr int64_t kMs = 1'000'000;
    constexpr int64_t k60Hz = 16'666'667;
    constexpr int64_t k120Hz = 8'333'333;
    constexpr int64_t k90Hz = 11'111'111;
    // A 59.94 Hz panel: blanks a touch longer than the console's.
    constexpr int64_t k5994Hz = 16'683'350;
    constexpr int64_t kT0 = 100'000 * kMs;   // an arbitrary steady-clock reading


    // The presenter around the scheduler: it plans one frame at a time, so
    // a plan starts no earlier than the last release, and the anchor is
    // the last blank that has actually been reached by then -- not the
    // last target, which may still be in the future while the presenter
    // waits. `ready` is when the frame finished rendering.
    struct Sim
    {
        Scheduler state;
        std::vector<int64_t> displayed;   // blanks frames were shown at
        int64_t presenterFree = 0;

        Decision Frame(int64_t ready, int64_t periodNs, uint32_t blanks,
                       bool framegenPair = false)
        {
            const int64_t now = std::max(ready, presenterFree);
            int64_t anchor = kT0;
            for (int64_t shown : displayed)
                if (shown <= now) anchor = std::max(anchor, shown);
            const Decision d = Plan(state, now, anchor, periodNs, blanks);
            if (d.engage)
            {
                displayed.push_back(d.targetNs);
                if (framegenPair) displayed.push_back(d.targetNs + periodNs);
                presenterFree = d.waitUntilNs ? d.waitUntilNs : now;
            }
            return d;
        }
    };

    void Blanks()
    {
        Check(BlanksPerFrame(60, k60Hz) == 1, "60 on 60 Hz is every blank");
        Check(BlanksPerFrame(30, k60Hz) == 2, "30 on 60 Hz is every second blank");
        Check(BlanksPerFrame(30, k120Hz) == 4, "30 on 120 Hz is every fourth blank");
        Check(BlanksPerFrame(30, k90Hz) == 3, "30 on 90 Hz is every third blank");
        Check(BlanksPerFrame(60, k120Hz) == 2, "60 on 120 Hz is every second blank");
        Check(BlanksPerFrame(30, k5994Hz) == 2, "30 on 59.94 Hz still locks to two blanks");
        Check(BlanksPerFrame(60, k5994Hz) == 1, "60 on 59.94 Hz still locks to one blank");
        // Cadences that cannot land on the same phase twice plan nothing.
        Check(BlanksPerFrame(40, k60Hz) == 0, "40 on 60 Hz does not divide the refresh");
        Check(BlanksPerFrame(45, k60Hz) == 0, "45 on 60 Hz does not divide the refresh");
        Check(BlanksPerFrame(60, k90Hz) == 0, "60 on 90 Hz does not divide the refresh");
        Check(BlanksPerFrame(120, k60Hz) == 0, "a limit above the refresh plans nothing");
        Check(BlanksPerFrame(0, k60Hz) == 0, "no limit plans nothing");
        Check(BlanksPerFrame(30, 0) == 0, "no period plans nothing");
        Check(BlanksPerFrame(30, 1 * kMs) == 0, "an absurd period plans nothing");
    }

    void Lead()
    {
        Check(LeadNs(k60Hz) == k60Hz / 3, "the lead is a third of a 60 Hz period");
        Check(LeadNs(k120Hz) == 2'777'777, "the lead is a third of a 120 Hz period");
        Check(LeadNs(40 * kMs) == 6 * kMs, "the lead is held to 6 ms on a slow panel");
        Check(MinLeadNs(k60Hz) == k60Hz / 8, "the closest finish is an eighth of a period");
        Check(MinLeadNs(k60Hz) < LeadNs(k60Hz), "the closest finish is inside the lead");
    }

    // Frames ready at a fixed phase, planned for blanks two apart, held
    // until the release and no longer. The anchor is the last frame's
    // target, as the present wait would report it.
    void ThirtyOnSixty()
    {
        Sim sim;
        int64_t previous = 0;
        for (int frame = 0; frame < 120; frame++)
        {
            // Ready 1 ms after a blank, every 33.333 ms: PaceSwap's phase,
            // nothing to do with the display's.
            const int64_t ready = kT0 + 1 * kMs + int64_t(frame) * 33'333'333;
            const Decision d = sim.Frame(ready, k60Hz, 2);
            Check(d.engage, "30 on 60 engages");
            Check((d.targetNs - kT0) % k60Hz == 0, "the target is on the display's grid");
            if (previous)
                Check(d.targetNs - previous == 2 * k60Hz, "targets are two blanks apart");
            Check(d.waitUntilNs == d.targetNs - LeadNs(k60Hz),
                  "an early frame is held to the release");
            previous = d.targetNs;
        }
    }

    void SixtyOnSixty()
    {
        Sim sim;
        int64_t previous = 0;
        for (int frame = 0; frame < 120; frame++)
        {
            const int64_t ready = kT0 + 3 * kMs + int64_t(frame) * k60Hz;
            const Decision d = sim.Frame(ready, k60Hz, 1);
            Check(d.engage, "60 on 60 engages");
            if (previous)
                Check(d.targetNs - previous == k60Hz, "targets are one blank apart");
            previous = d.targetNs;
        }
    }

    // Frame generation plans once per pair: the made frame takes the
    // planned blank, the real frame the next through FIFO, and the next
    // pair starts two blanks after the last. No blank is planned twice and
    // none is skipped.
    void FramegenPair()
    {
        Sim sim;
        int64_t previousMade = 0;
        for (int pair = 0; pair < 60; pair++)
        {
            const int64_t ready = kT0 + 2 * kMs + int64_t(pair) * 33'333'333;
            const Decision made = sim.Frame(ready, k60Hz, 2, true);
            const int64_t real = made.targetNs + k60Hz;   // FIFO's blank
            Check(made.engage, "the pair engages");
            if (previousMade)
            {
                Check(made.targetNs - previousMade == 2 * k60Hz,
                      "pairs start two blanks apart");
                Check(real - previousMade == 3 * k60Hz,
                      "the real frame takes the alternate blank");
            }
            previousMade = made.targetNs;
        }
    }

    // A frame that finishes inside the closest lead has missed its blank:
    // it presents at once, shows at the next blank, and the schedule
    // continues a full spacing after that one -- the parity flips with the
    // miss instead of leaving a one-blank hold behind it.
    void MissedBlank()
    {
        Scheduler state;
        const Decision first = Plan(state, kT0 + 1 * kMs, kT0, k60Hz, 2);
        Check(first.targetNs == kT0 + k60Hz, "the first frame takes the next blank");
        // The next is planned for kT0 + 3 blanks but finishes 1 ms before it.
        const int64_t late = kT0 + 3 * k60Hz - 1 * kMs;
        const Decision missed = Plan(state, late, first.targetNs, k60Hz, 2);
        Check(missed.engage, "a late frame still engages");
        Check(missed.waitUntilNs == 0, "a late frame is not held");
        // It shows at kT0 + 4 blanks; the next plan is two blanks after.
        const Decision next = Plan(state, late + 33'333'333, kT0 + 4 * k60Hz, k60Hz, 2);
        Check(next.targetNs == kT0 + 6 * k60Hz,
              "the schedule re-anchors a full spacing after the reached blank");
    }

    // A stall longer than a blank owes nothing: the next frame takes the
    // first blank it can reach rather than bursting through the missed ones.
    void Stall()
    {
        Scheduler state;
        Plan(state, kT0 + 1 * kMs, kT0, k60Hz, 2);
        const int64_t after = kT0 + 900 * kMs;
        const Decision d = Plan(state, after, after - 5 * kMs, k60Hz, 2);
        Check(d.engage, "after a stall the schedule engages again");
        Check(d.targetNs >= after && d.targetNs - after <= k60Hz,
              "after a stall the target is the first reachable blank");
        Check(state.resyncs >= 2, "a stall is counted as a resync");
    }

    // The panel changing rate under the schedule: 30 on 60 Hz becomes 30 on
    // 120 Hz, the spacing in blanks doubles and the spacing in time does
    // not move.
    void RefreshChange()
    {
        Sim sim;
        int64_t lastTarget = 0;
        for (int frame = 0; frame < 10; frame++)
        {
            const Decision d = sim.Frame(kT0 + 1 * kMs + int64_t(frame) * 33'333'333,
                                         k60Hz, 2);
            lastTarget = d.targetNs;
        }
        const uint64_t resyncs = sim.state.resyncs;
        int64_t previous = 0;
        for (int frame = 0; frame < 10; frame++)
        {
            const int64_t ready = lastTarget + 1 * kMs + int64_t(frame) * 33'333'333;
            const Decision d = sim.Frame(ready, k120Hz, BlanksPerFrame(30, k120Hz));
            Check(d.engage, "30 on 120 Hz engages after the change");
            if (previous)
                Check(d.targetNs - previous == 4 * k120Hz,
                      "the spacing is four of the new blanks");
            previous = d.targetNs;
        }
        Check(sim.state.resyncs > resyncs, "a refresh change resyncs");
    }

    // The grid moving without the period changing -- the anchor measured
    // late, the panel's phase shifting: the schedule snaps to the grid near
    // its planned blank instead of drifting off it.
    void PhaseShift()
    {
        Scheduler state;
        const Decision first = Plan(state, kT0 + 1 * kMs, kT0, k60Hz, 2);
        // The next blank is reported half a period late: the grid moved.
        const int64_t shifted = first.targetNs + k60Hz / 2;
        const Decision d = Plan(state, kT0 + 34 * kMs, shifted, k60Hz, 2);
        Check(d.engage, "a shifted grid still engages");
        Check((d.targetNs - shifted) % k60Hz == 0, "the target snaps to the moved grid");
        Check(d.targetNs > kT0 + 34 * kMs, "the snapped target is still ahead");
    }

    // PaceSwap's 33.333 ms against a 59.94 Hz panel's 33.367 ms pairs: the
    // arrival phase drifts through a whole blank in about five hundred
    // frames, which unplanned is a one-blank and a three-blank hold. Planned,
    // the targets stay two blanks apart throughout and the hold absorbs
    // the drift.
    void DriftBeat()
    {
        Sim sim;
        int64_t previous = 0;
        for (int frame = 0; frame < 600; frame++)
        {
            const int64_t ready = kT0 + 1 * kMs + int64_t(frame) * 33'333'333;
            const int64_t plannedAt = std::max(ready, sim.presenterFree);
            const Decision d = sim.Frame(ready, k5994Hz, 2);
            Check(d.engage, "the drift run engages");
            if (previous)
                Check(d.targetNs - previous == 2 * k5994Hz,
                      "targets stay two blanks apart through the drift");
            if (d.waitUntilNs)
                Check(d.waitUntilNs - plannedAt <= 2 * k5994Hz,
                      "the hold stays inside the spacing");
            previous = d.targetNs;
        }
    }

    // Every stand-down is the present going out as today, and the schedule
    // forgets itself so the next engage starts clean.
    void StandsDown()
    {
        Scheduler state;
        Plan(state, kT0 + 1 * kMs, kT0, k60Hz, 2);
        Check(!Plan(state, kT0 + 34 * kMs, 0, k60Hz, 2).engage,
              "no anchor stands down");
        Check(state.nextTargetNs == 0, "standing down clears the schedule");
        Check(!Plan(state, kT0 + 34 * kMs, kT0 - 600 * kMs, k60Hz, 2).engage,
              "a stale anchor stands down");
        Check(!Plan(state, kT0 + 34 * kMs, kT0, k60Hz, 0).engage,
              "a limit that does not divide the refresh stands down");
        Check(!Plan(state, kT0 + 34 * kMs, kT0 + 40 * kMs, k60Hz, 2).engage,
              "an anchor from the future stands down");
    }
}

int main()
{
    Blanks();
    Lead();
    ThirtyOnSixty();
    SixtyOnSixty();
    FramegenPair();
    MissedBlank();
    Stall();
    RefreshChange();
    PhaseShift();
    DriftBeat();
    StandsDown();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
