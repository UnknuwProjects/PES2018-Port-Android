// The effective frame-rate target, the guest blank period and the
// shallow queue's pace (runtime/frame_rate.h): a limit above the
// refresh is selectable but aims dynamic resolution at what the screen
// can show, the blank follows it without needing present-wait, and
// submissions are braked to two in flight and spread to the screen's
// period. The queue is also simulated old against new below.
#include "frame_rate.h"

#include <algorithm>
#include <cmath>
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

    // A discrete-event model of the submission queue, old against new.
    // The consumer records a frame, submits it into one of three slots
    // (waiting at the next frame's start for the slot it reuses), and
    // the GPU runs submissions one at a time. The new queue adds the
    // fence brake before the submit and the period pace after it,
    // exactly as FinishFrame calls them. The presenter's mutex hold is
    // modelled, not measured: it takes the newest queued frame (older
    // ones are let go off the console's blank), and its present blocks
    // under the queue mutex until the previous present has reached the
    // screen and a FIFO slot frees; a renderer submit landing inside
    // that block waits out the rest of it.
    struct SimResult
    {
        double fps = 0, depthMean = 0, latencyMs = 0, mutexWaitMs = 0;
        uint32_t depthMax = 0;
    };

    SimResult Simulate(double recordMs, double gpuMs, double displayMs,
                       uint32_t limit, double refreshHz, bool frameGeneration,
                       bool paced)
    {
        using namespace frame_rate;
        constexpr int kFrames = 600;
        const uint32_t budget = InFlightBudget(3, false, frameGeneration);
        const uint64_t periodNs = SubmitPeriodNs(limit, refreshHz, frameGeneration);
        PaceBrake brake;
        double slotFreeAt[3] = { 0, 0, 0 };
        double gpuFreeAt = 0, now = 0, firstSubmit = 0, lastSubmit = 0;
        double depthSum = 0, latencySum = 0;
        std::vector<double> completions, submits;
        SimResult result;
        for (int frame = 0; frame < kFrames; frame++)
        {
            now = std::max(now, slotFreeAt[frame % 3]);   // BeginFrame's slot wait
            now += recordMs;
            if (paced)
            {
                // The fence brake: wait for the oldest unfinished
                // submission when the budget is already out.
                std::vector<double> unfinished;
                for (double done : completions)
                    if (done > now) unfinished.push_back(done);
                if (unfinished.size() >= budget)
                    now = std::max(now, *std::min_element(unfinished.begin(),
                                                          unfinished.end()));
            }
            const double submit = now;
            if (!frame) firstSubmit = submit;
            lastSubmit = submit;
            submits.push_back(submit);

            const double complete = std::max(submit, gpuFreeAt) + gpuMs;
            gpuFreeAt = complete;
            slotFreeAt[frame % 3] = complete;
            completions.push_back(complete);
            uint32_t depth = 0;
            for (double done : completions)
                if (done > submit) depth++;
            depthSum += depth;
            result.depthMax = std::max(result.depthMax, depth);
            latencySum += complete - submit;

            if (paced)
            {
                const uint64_t wait = brake.WaitNs(uint64_t(submit * 1e6), periodNs);
                now += double(wait) / 1e6;
            }
        }
        // The presenter, over the submits above: a frame reaches it a
        // blit after its submit, it shows the newest queued, and the
        // present blocks under the queue mutex while the previous
        // present is still waiting for its blank.
        double mutexWaitSum = 0;
        if (displayMs > 0)
        {
            std::vector<std::pair<double, double>> blocked;   // [start, end]
            double presentFreeAt = 0, shownAt = 0;
            size_t next = 0;
            while (next < submits.size())
            {
                const double start = std::max(submits[next] + 1.0, presentFreeAt);
                while (next + 1 < submits.size() && submits[next + 1] + 1.0 <= start)
                    next++;   // let go in favour of the newest queued
                const double end = std::max(start, shownAt);
                if (end > start) blocked.emplace_back(start, end);
                shownAt = std::max((std::floor(end / displayMs) + 1) * displayMs,
                                   shownAt + displayMs);
                presentFreeAt = end;
                next++;
            }
            for (double submit : submits)
                for (const auto& [from, until] : blocked)
                    if (submit >= from && submit < until)
                        mutexWaitSum += until - submit;
        }
        result.fps = double(kFrames - 1) / (lastSubmit - firstSubmit) * 1000.0;
        result.depthMean = depthSum / kFrames;
        result.latencyMs = latencySum / kFrames;
        result.mutexWaitMs = mutexWaitSum / kFrames;
        return result;
    }

    void Report(const char* what, const SimResult& oldQueue, const SimResult& newQueue)
    {
        std::printf("%-28s old %6.1f fps depth %.2f/%u latency %5.1f ms mutex %.2f ms | "
                    "new %6.1f fps depth %.2f/%u latency %5.1f ms mutex %.2f ms\n",
                    what, oldQueue.fps, oldQueue.depthMean, oldQueue.depthMax,
                    oldQueue.latencyMs, oldQueue.mutexWaitMs,
                    newQueue.fps, newQueue.depthMean, newQueue.depthMax,
                    newQueue.latencyMs, newQueue.mutexWaitMs);
    }
}

int main()
{
    using namespace frame_rate;

    Check(EffectiveTargetFps(30, 120.0, false) == 30, "30 stays 30");
    Check(EffectiveTargetFps(60, 120.0, false) == 60, "60 stays 60");
    // Counterfactual from the beta-933f077 log: limit 166 aimed the
    // passes at 120 (6.5 ms) while GPU EMA sat at 12-25 ms, so the
    // scale hunted at its floor. The budget caps at the console 60.
    Check(EffectiveTargetFps(166, 120.0, false) == 60,
          "166 aims the resolution budget at 60, not 120");
    Check(EffectiveTargetFps(300, 120.0, false) == 60,
          "300 aims the resolution budget at 60");
    Check(EffectiveTargetFps(0, 120.0, false) == 60,
          "unlimited aims the resolution budget at 60");
    Check(EffectiveTargetFps(300, 60.0, false) == 60,
          "300 on a 60 Hz screen aims at 60");
    Check(EffectiveTargetFps(300, 0.0, false) == 60,
          "no refresh known still caps the budget at 60");
    Check(EffectiveTargetFps(166, 120.0, true) == 30,
          "frame generation draws 30 real frames");

    // The counterfactual from the device log: no present-wait, so nothing
    // measured and nothing fresh, limit 166 on a 120 Hz screen. The old
    // rule returned 0 and the blank stayed at 60 Hz.
    Check(GuestBlankPeriodNs(166, 120.0, 0, false, false) == 1000000000ull / 120,
          "166 without present-wait blanks at the refresh");
    Check(GuestBlankPeriodNs(300, 120.0, 0, false, false) == 1000000000ull / 120,
          "300 without present-wait blanks at the refresh");
    Check(GuestBlankPeriodNs(0, 120.0, 0, false, false) == 1000000000ull / 120,
          "unlimited without present-wait blanks at the refresh");
    Check(GuestBlankPeriodNs(90, 120.0, 0, false, false) == 1000000000ull / 90,
          "90 under the refresh blanks at 90");
    Check(GuestBlankPeriodNs(60, 120.0, 0, false, false) == 0,
          "60 keeps the title's own clock");
    Check(GuestBlankPeriodNs(30, 60.0, 16666667, true, true) == 16666667,
          "30 on a measured 60 Hz display follows it");
    Check(GuestBlankPeriodNs(30, 120.0, 8333333, true, false) == 0,
          "30 on a 120 Hz display keeps the title's clock");

    // Blank governor, from the same log: a match at a 120 Hz blank
    // retired 61-118 swaps per 600 blanks; menus retired 429.
    BlankGovernor governor;
    governor.Observe(429, 600);
    Check(governor.fast, "a menu filling the fast blank keeps it");
    governor.Observe(118, 600);
    Check(!governor.fast, "a match filling 20% of blanks drops to 60");
    governor.Observe(150, 600);
    Check(!governor.fast, "still slow at the console blank, stays there");
    governor.Observe(590, 600);
    Check(governor.fast, "filling the console blank earns the fast rate back");

    // The shallow queue's budget: two in flight, whatever the limit,
    // frame generation's real frames included; the deep queue keeps
    // the depth it asked for.
    Check(InFlightBudget(3, false, false) == 2, "three slots aim at two in flight");
    Check(InFlightBudget(3, false, true) == 2, "frame generation aims at two real frames");
    Check(InFlightBudget(6, true, false) == 6, "the deep queue keeps its six");
    Check(InFlightBudget(2, false, false) == 2, "two slots stay two");
    Check(InFlightBudget(1, false, false) == 1, "one slot stays one");

    // The submission pace: the screen's period when the limit runs
    // past it, from the reported refresh alone; nothing at or under
    // the console's rate, where the blank already paces.
    Check(SubmitPeriodNs(300, 120.0, false) == 1000000000ull / 120,
          "300 on a 120 Hz screen paces submissions to the refresh");
    Check(SubmitPeriodNs(166, 120.0, false) == 1000000000ull / 120,
          "166 on a 120 Hz screen paces to the refresh");
    Check(SubmitPeriodNs(0, 120.0, false) == 1000000000ull / 120,
          "unlimited paces to the refresh");
    Check(SubmitPeriodNs(90, 120.0, false) == 1000000000ull / 90,
          "90 under the refresh paces to 90");
    Check(SubmitPeriodNs(300, 60.0, false) == 1000000000ull / 60,
          "300 on a 60 Hz screen paces to 60");
    Check(SubmitPeriodNs(300, 0.0, false) == 1000000000ull / 300,
          "no refresh known paces to the limit itself");
    Check(SubmitPeriodNs(60, 120.0, false) == 0,
          "60 is paced by the blank, not again here");
    Check(SubmitPeriodNs(30, 60.0, false) == 0,
          "30 is paced by the swap, not again here");
    Check(SubmitPeriodNs(30, 60.0, true) == 0,
          "frame generation's real frames are not paced here");

    // The pace grid: a lead early, no debt after a long frame, and a
    // period of 0 drops the grid so a limit change re-anchors.
    PaceBrake brake;
    Check(brake.WaitNs(0, 8000000) == 0, "the first submission anchors the grid");
    Check(brake.WaitNs(4000000, 8000000) == 3000000,
          "the next waits to a lead before its period");
    Check(brake.WaitNs(11000000, 8000000) == 4000000,
          "the grid holds its period from the anchor, not the wake");
    Check(brake.WaitNs(40000000, 8000000) == 0,
          "a long gap re-anchors instead of bursting to catch up");
    Check(brake.WaitNs(44000000, 0) == 0, "no period stands the brake down");
    Check(brake.WaitNs(45000000, 8000000) == 0,
          "the grid re-anchors after standing down");

    // The counterfactual, old queue against new. A GPU-bound match at
    // the log's numbers (record 6 ms, GPU 14 ms, limit 166 on 120 Hz):
    // the old queue saturates at three, the new holds two, at the same
    // rate and less latency.
    const SimResult matchOld = Simulate(6, 14, 1000.0 / 120, 166, 120, false, false);
    const SimResult matchNew = Simulate(6, 14, 1000.0 / 120, 166, 120, false, true);
    Report("match, GPU-bound", matchOld, matchNew);
    Check(matchOld.depthMax == 3 && matchOld.depthMean > 2.5,
          "the old queue saturates at three in a match");
    Check(matchNew.depthMax == 2, "the new queue holds two in a match");
    Check(matchNew.fps > matchOld.fps * 0.99,
          "the shallow queue keeps the match rate");
    Check(matchNew.latencyMs < matchOld.latencyMs - 5,
          "the shallow queue drops most of a frame of latency");

    // A fast menu at limit 300: the old queue submits past the
    // refresh and the presenter's blocked presents hold the queue
    // mutex in front of it; the new one submits at the refresh, shows
    // the same 120, and the modelled mutex wait goes away.
    const SimResult menuOld = Simulate(4, 5, 1000.0 / 120, 300, 120, false, false);
    const SimResult menuNew = Simulate(4, 5, 1000.0 / 120, 300, 120, false, true);
    Report("menu, limit 300", menuOld, menuNew);
    Check(menuOld.fps > 150, "the old queue submits a menu past the refresh");
    Check(menuNew.fps > 115 && menuNew.fps < 125,
          "the new queue submits a menu at the refresh");
    Check(menuOld.mutexWaitMs > 0.5, "blocked presents hold the mutex in a menu");
    Check(menuNew.mutexWaitMs < menuOld.mutexWaitMs * 0.2,
          "pacing submissions removes the modelled mutex wait");
    Check(menuNew.depthMax == 2, "the new queue holds two in a menu");

    // A CPU-bound frame never fills the budget, so the brake never
    // waits and the rate is untouched.
    const SimResult cpuOld = Simulate(18, 6, 1000.0 / 60, 60, 60, false, false);
    const SimResult cpuNew = Simulate(18, 6, 1000.0 / 60, 60, 60, false, true);
    Report("CPU-bound, limit 60", cpuOld, cpuNew);
    Check(std::abs(cpuNew.fps - cpuOld.fps) < 0.1,
          "a CPU-bound frame keeps its rate");
    Check(cpuNew.depthMax <= 2, "a CPU-bound frame stays shallow");

    // Frame generation's real frames: no period pace, the same
    // two-deep budget, the same rate.
    const SimResult genOld = Simulate(10, 14, 0, 30, 60, true, false);
    const SimResult genNew = Simulate(10, 14, 0, 30, 60, true, true);
    Report("frame generation", genOld, genNew);
    Check(genNew.depthMax == 2, "frame generation holds two real frames");
    Check(genNew.fps > genOld.fps * 0.99,
          "frame generation keeps its real-frame rate");

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
