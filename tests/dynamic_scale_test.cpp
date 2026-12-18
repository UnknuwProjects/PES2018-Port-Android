// The policy that moves the scene's render scale while a match runs
// (runtime/gpu/vulkan/dynamic_scale.h). It is pure arithmetic over frame times
// and a thermal status, so every rule is checked here without a phone: a frame
// over budget lowers the scale and one with room to spare raises it, but only
// slowly; heat caps it before the GPU is throttled; a change is followed by a
// pause so the new images' first frames are not read as a verdict; and the scale
// never leaves the player's ceiling or the floor. The GPU-ms rule (the Testing
// tab's) is checked the same way: an exponential average instead of windows, a
// learned floor it only probes above after a long calm, and a timing failure
// that hands the picture back instead of steering by nonsense. Quality-first
// (the Testing tab's) is checked against the ordinary rule on the same
// frame times: a higher floor, a brief dip ridden out, a sooner return.
#include "gpu/vulkan/dynamic_scale.h"

#include <cstdio>
#include <string>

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

    using vk::dynscale::Controller;

    // `windows` windows of `ms` a frame; returns how many changes they made.
    int Run(Controller& c, double ms, int windows)
    {
        int changes = 0;
        for (int i = 0; i < windows * Controller::kWindow; i++)
            if (c.Note(ms)) changes++;
        return changes;
    }

    void Overrun()
    {
        Controller c;
        c.Configure(12, 8, 13.0);
        Check(c.Current() == 12, "starts at the player's scale");
        // 16 ms at 12/16 over a 13 ms budget: the root of 13*0.92/16 is 0.86, so 12 -> 10.
        Run(c, 16.0, 1);
        Check(c.Current() < 12, "over budget lowers the scale");
        Check(c.Current() >= 9, "one decision is at most three sixteenths");
        const int after = c.Current();
        // The next window is ignored (the images are new), the one after is read.
        Run(c, 18.0, Controller::kCooldownWindows);
        Check(c.Current() == after, "a change is followed by a pause");
        Run(c, 30.0, 4);
        Check(c.Current() == 8, "a frame far over the budget walks down to the floor");
        Run(c, 30.0, 4);
        Check(c.Current() == 8, "and stays there: there is nothing below the floor");
    }

    void Recovery()
    {
        Controller c;
        c.Configure(12, 8, 13.0);
        Run(c, 17.0, 20);   // over the budget, but not a sudden jump: a step at a time
        Check(c.Current() == 8, "setup: at the floor");
        // 4 ms is far under budget even three steps up (4 * (9/8)^2 = 5).
        Run(c, 4.0, Controller::kUpWindows - 1);
        Check(c.Current() == 8, "it waits for several calm windows before a step up");
        Run(c, 4.0, 1);
        Check(c.Current() == 9, "then goes up one");
        Run(c, 4.0, 60);
        Check(c.Current() == 12, "and no higher than the player's scale");
    }

    // A scene that costs twice a match (the intro, a cutscene) moves the scale within a few
    // frames and, once it is over, moves it back in one decision.
    void Sudden()
    {
        Controller c;
        c.Configure(12, 8, 13.0);
        for (int i = 0; i < Controller::kFastFrames - 1; i++) Check(!c.Note(28.0), "the sudden rule waits for its frames");
        Check(c.Note(28.0), "and moves the scale at the end of them");
        Check(c.Current() == 8, "to the floor when nothing less fits");
        // Back: one calm window, straight to the ceiling.
        Run(c, 4.0, 1);
        Check(c.Current() == 12, "a calm window after a sudden drop returns to the ceiling in one step");

        Controller w;
        w.Configure(16, 8, 13.0);
        for (int i = 0; i < Controller::kFastFrames; i++) w.Note(30.0);
        Check(w.Current() == 10, "the step that fits, not always the floor");
        // Held for a moment so the first frames of the new images are not read as a verdict.
        for (int i = 0; i < Controller::kFastHold - Controller::kFastFrames; i++) w.Note(30.0);
        Check(w.Current() == 10, "the sudden rule does not act again at once");

        // Not sudden: 1.4 times the budget is the ordinary rule's to handle, over a window.
        Controller n;
        n.Configure(12, 8, 13.0);
        for (int i = 0; i < Controller::kWindow - 1; i++) n.Note(18.0);
        Check(n.Current() == 12, "an overrun short of half again waits for its window");

        // Without the load rule nothing here applies.
        Controller h;
        h.Configure(12, 8, 13.0);
        h.SetRules(true, false);
        for (int i = 0; i < 40; i++) h.Note(40.0);
        Check(h.Current() == 12, "the heat rule alone ignores frame times");
    }

    void NoFlapping()
    {
        Controller c;
        c.Configure(12, 8, 13.0);
        // 11.5 ms is under the budget, but not by enough that a step up would stay under it.
        const int changes = Run(c, 11.5, 40);
        Check(changes == 0, "a frame near the budget changes nothing");
        Check(c.Current() == 12, "and the scale stays");
    }

    void Heat()
    {
        Controller c;
        c.Configure(12, 8, 13.0);
        c.SetThermal(1);
        Check(c.ThermalCeiling() == 12, "light heat is no limit");
        c.SetThermal(2);
        Check(c.ThermalCeiling() == 11, "moderate heat takes a quarter of the room");
        c.SetThermal(3);
        Check(c.ThermalCeiling() == 10, "severe heat takes half of it");
        c.SetThermal(4);
        Check(c.ThermalCeiling() == 8, "critical heat takes all of it");
        c.SetThermal(3);
        // Heat acts on the next frame, not after a window.
        Check(c.Note(5.0), "a status above the scale moves it at once, with time to spare");
        Check(c.Current() == 10, "to the heat's ceiling");
        // The heat's ceiling is not a target: a GPU over budget goes lower still.
        Run(c, 30.0, 10);
        Check(c.Current() == 8, "a GPU with no room goes below the ceiling");
        c.SetThermal(0);
        Run(c, 4.0, 20);
        Check(c.Current() == 12, "and it comes back when the phone has cooled and the GPU has room");

        // A scale that has no room above the floor has nothing to take.
        Controller f;
        f.Configure(8, 8, 13.0);
        f.SetThermal(4);
        Check(f.ThermalCeiling() == 8, "a ceiling at the floor stays");
        // A full 1280x720 scale: eight sixteenths of room.
        Controller w;
        w.Configure(16, 8, 13.0);
        w.SetThermal(2);
        Check(w.ThermalCeiling() == 14, "a quarter of eight");
        w.SetThermal(3);
        Check(w.ThermalCeiling() == 12, "half of eight");
    }

    void Rules()
    {
        // Heat alone: the GPU time says nothing, the status moves the picture and brings it back.
        Controller h;
        h.Configure(12, 8, 13.0);
        h.SetRules(true, false);
        Run(h, 50.0, 5);
        Check(h.Current() == 12, "without the load rule a GPU over budget changes nothing");
        h.SetThermal(3);
        Check(h.Frame() && h.Current() == 10, "heat alone still lowers the picture at once");
        h.SetThermal(0);
        int frames = 0;
        while (h.Current() < 12 && frames < 5000) { h.Frame(); frames++; }
        Check(h.Current() == 12, "and brings it back, a step at a time, when the phone has cooled");
        Check(frames >= 2 * Controller::kWindow, "not faster than a step every couple of seconds");

        // Load alone: the status is ignored.
        Controller l;
        l.Configure(12, 8, 13.0);
        l.SetRules(false, true);
        l.SetThermal(4);
        Check(l.ThermalCeiling() == 12, "without the heat rule the status is no limit");
        Check(!l.Frame() && l.Current() == 12, "and does not move the picture");
        Run(l, 30.0, 8);
        Check(l.Current() == 8, "the load rule still lowers it");

        // Neither: nothing moves.
        Controller n;
        n.Configure(12, 8, 13.0);
        n.SetRules(false, false);
        n.SetThermal(6);
        Run(n, 50.0, 5);
        Check(!n.Frame() && n.Current() == 12, "with both off the scale stays");
    }

    Controller Gpu(int ceiling = 12, int floor = 8, double budget = 13.0)
    {
        Controller c;
        c.Configure(ceiling, floor, budget);
        c.SetRules(true, false);
        c.SetGpuMs(true);
        return c;
    }

    int Feed(Controller& c, double ms, int frames)
    {
        int changes = 0;
        for (int i = 0; i < frames; i++)
            if (c.Note(ms)) changes++;
        return changes;
    }

    void GpuMs()
    {
        // A spike is not a verdict: the average rises, but not for long enough.
        Controller spike = Gpu();
        Feed(spike, 8.0, 20);
        Feed(spike, 40.0, 5);
        Feed(spike, 8.0, 200);
        Check(spike.Current() == 12, "gpu-ms: a brief spike moves nothing");

        // Sustained overrun steps down one sixteenth, then pauses. The
        // first cut took three sixteenths every 60 frames and crashed
        // 100% to the floor in seconds on device; one sixteenth after a
        // sustained run, with a long cooldown, is the gentle version.
        Controller c = Gpu();
        int frames = 0;
        while (c.Current() == 12 && frames < 500) { c.Note(20.0); frames++; }
        Check(c.Current() == 11, "gpu-ms: a sustained overrun steps down one sixteenth");
        Check(frames >= Controller::kOverFrames, "gpu-ms: the overrun must be sustained first");

        // From full scale the walk to the floor is a walk, not a crash:
        // eight one-sixteenth steps, each behind its cooldown.
        Controller walk = Gpu(16, 8);
        frames = 0;
        while (walk.Current() > 8 && frames < 20000) { walk.Note(22.0); frames++; }
        Check(walk.Current() == 8, "gpu-ms: sustained overrun still reaches the floor");
        Check(frames > 8 * Controller::kDownCooldown,
              "gpu-ms: and takes its time getting there");
        const int after = c.Current();
        Feed(c, 30.0, Controller::kDownCooldown);
        Check(c.Current() == after, "gpu-ms: a step is followed by a cooldown");
        Feed(c, 40.0, 3000);
        Check(c.Current() == 8, "gpu-ms: a frame far over the budget walks to the floor");
        Feed(c, 40.0, 500);
        Check(c.Current() == 8, "gpu-ms: and no lower");

        // Near the budget is the hysteresis band: nothing moves either way.
        Controller near = Gpu();
        Check(Feed(near, 11.5, 2000) == 0 && near.Current() == 12,
              "gpu-ms: a frame near the budget changes nothing");

        // The learned floor: settle where it fits, remember it, and only probe
        // above it after a long calm -- not after the ordinary one.
        Controller learned = Gpu();
        frames = 0;
        while (learned.Current() == 12 && frames < 500) { learned.Note(20.0); frames++; }
        const int settled = learned.Current();
        Feed(learned, 10.0, 200);   // fits, but with no room to spare
        Check(learned.LearnedFloor() == settled, "gpu-ms: the scale that fits is learned");
        Feed(learned, 4.0, Controller::kUpFrames + 60);
        Check(learned.Current() == settled, "gpu-ms: an ordinary calm does not probe above it");
        Feed(learned, 4.0, Controller::kProbeFrames);
        Check(learned.Current() == settled + 1, "gpu-ms: a long calm probes one step up");
        Feed(learned, 4.0, 20000);
        Check(learned.Current() == 12, "gpu-ms: and recovery stops at the player's scale");

        // The two load rules never run together: with the GPU-ms rule on, the
        // window rule's slower, shallower answer is not what happens.
        Controller both;
        both.Configure(12, 8, 13.0);
        both.SetRules(true, true);
        both.SetGpuMs(true);
        frames = 0;
        while (both.Current() == 12 && frames < 500) { both.Note(18.0); frames++; }
        Check(frames <= Controller::kOverFrames + 1 && both.Current() == 11,
              "gpu-ms: on, it replaces the load rule instead of adding to it");

        // Heat still caps it, and cooling lets it back to the player's scale.
        Controller hot = Gpu();
        hot.SetThermal(3);
        Check(hot.Note(5.0) && hot.Current() == 10, "gpu-ms: heat still lowers it at once");
        Feed(hot, 4.0, 5000);
        Check(hot.Current() == 10, "gpu-ms: and caps the way back while the phone is hot");
        hot.SetThermal(0);
        Feed(hot, 4.0, 5000);
        Check(hot.Current() == 12, "gpu-ms: cooling lets it return");

        // Timing that stops making sense: a few bad samples are forgiven, a run
        // of them turns the rule off and gives the picture back.
        Controller bad = Gpu();
        frames = 0;
        while (bad.Current() == 12 && frames < 500) { bad.Note(20.0); frames++; }
        Check(bad.Current() < 12, "gpu-ms: setup for the failure case");
        Feed(bad, -1.0, Controller::kBadLimit - 1);
        bad.Note(10.0);
        Feed(bad, -1.0, Controller::kBadLimit - 1);
        Check(!bad.Failed(), "gpu-ms: scattered bad samples are forgiven");
        bad.Note(-1.0);
        Check(bad.Failed() && bad.Current() == 12,
              "gpu-ms: a run of them fails safe to the player's scale");
        Feed(bad, 40.0, 1000);
        Check(bad.Current() == 12, "gpu-ms: and it stays off for the session");

        // A scale pinned at the floor has nowhere to go.
        Controller pinned = Gpu(8, 8);
        Feed(pinned, 40.0, 1000);
        Check(pinned.Current() == 8, "gpu-ms: a pinned scale does not move");
    }

    void QualityFirst()
    {
        // The floor: within three sixteenths of the ceiling, never under
        // the ordinary 8/16 -- the weakest ceilings keep their floor.
        Check(Controller::QualityFloor(8) == 6, "quality: an 8/16 ceiling still leaves room to give");
        Check(Controller::QualityFloor(10) == 7, "quality: a 10/16 ceiling floors at 7/16");
        Check(Controller::QualityFloor(11) == 8, "quality: an 11/16 ceiling floors at 8/16");
        Check(Controller::QualityFloor(12) == 9, "quality: a 12/16 ceiling floors at 9/16");
        Check(Controller::QualityFloor(14) == 11, "quality: a 14/16 ceiling floors at 11/16");
        Check(Controller::QualityFloor(16) == 13, "quality: a full ceiling floors at 13/16");

        auto quality = [](int ceiling) {
            Controller c;
            c.Configure(ceiling, Controller::QualityFloor(ceiling), 13.0);
            c.SetRules(true, false);
            c.SetGpuMs(true);
            c.SetQualityFirst(true);
            return c;
        };

        // Sustained overrun stops at the raised floor, where the ordinary
        // rule walks to 8/16 on the same frames (GpuMs above).
        Controller floored = quality(16);
        Feed(floored, 22.0, 20000);
        Check(floored.Current() == 13, "quality: sustained overrun stops at the raised floor");
        // Heat shares the bounds: critical heat takes it to that floor, no lower.
        Controller hot = quality(16);
        hot.SetThermal(4);
        Check(hot.ThermalCeiling() == 13, "quality: critical heat stops at the raised floor");

        // A brief dip is ridden out: 60 over-budget frames step the
        // ordinary rule down and leave quality-first where it was.
        Controller dip = quality(12);
        Feed(dip, 20.0, 60);
        Feed(dip, 4.0, 300);
        Check(dip.Current() == 12, "quality: a brief dip moves nothing");
        Controller ordinaryDip = Gpu();
        Feed(ordinaryDip, 20.0, 60);
        Check(ordinaryDip.Current() == 11, "quality: the same dip steps the ordinary rule down");

        // A sustained overrun still steps down, one sixteenth, later.
        Controller down = quality(12);
        int frames = 0;
        while (down.Current() == 12 && frames < 500) { down.Note(20.0); frames++; }
        Check(down.Current() == 11, "quality: a sustained overrun steps down one sixteenth");
        Check(frames > Controller::kOverFrames && frames <= Controller::kQualityOverFrames + 1,
              "quality: and waits longer than the ordinary rule to do it");

        // The way back is sooner: same step down, same calm, fewer frames
        // to the ceiling -- the probe above the learned floor included.
        auto recoveryFrames = [](bool qualityFirst) {
            Controller c;
            c.Configure(12, qualityFirst ? Controller::QualityFloor(12) : 8, 13.0);
            c.SetRules(true, false);
            c.SetGpuMs(true);
            c.SetQualityFirst(qualityFirst);
            int guard = 0;
            while (c.Current() == 12 && guard++ < 500) c.Note(20.0);
            int frames = 0;
            while (c.Current() < 12 && frames < 5000) { c.Note(4.0); frames++; }
            return frames;
        };
        const int qualityBack = recoveryFrames(true);
        const int ordinaryBack = recoveryFrames(false);
        Check(qualityBack < ordinaryBack, "quality: recovery to the ceiling is sooner");
        Check(qualityBack <= Controller::kDownCooldown + Controller::kQualityProbeFrames + 30,
              "quality: recovery is bounded by the cooldown and the shorter probe");
    }

    void TargetRate()
    {
        // The budget follows the FPS limit the player picked.
        Check(Controller::BudgetMsForFps(30) > 25.9 && Controller::BudgetMsForFps(30) < 26.1,
              "target: 30 fps budgets 26.0 ms of passes");
        Check(Controller::BudgetMsForFps(45) > 17.3 && Controller::BudgetMsForFps(45) < 17.4,
              "target: 45 fps budgets 17.3 ms of passes");
        Check(Controller::BudgetMsForFps(60) > 12.9 && Controller::BudgetMsForFps(60) < 13.1,
              "target: 60 fps budgets 13.0 ms of passes");
        Check(Controller::BudgetMsForFps(120) > 6.4 && Controller::BudgetMsForFps(120) < 6.6,
              "target: 120 fps budgets 6.5 ms of passes");
        Check(Controller::BudgetMsForFps(165) > 4.6 && Controller::BudgetMsForFps(165) < 4.8,
              "target: 165 fps budgets 4.7 ms of passes");
        // Quality-first's raised floor stands at every target, lock
        // included: full range above 30 blurred the picture to 6/16
        // on device without locking a CPU-bound frame.
        Check(Controller::FloorForTarget(12, true, 30, true) == 9, "target: quality floor stands at 30");
        Check(Controller::FloorForTarget(12, true, 45, true) == 9, "target: quality floor stands at 45");
        Check(Controller::FloorForTarget(12, true, 60, true) == 9, "target: quality floor stands at 60");
        Check(Controller::FloorForTarget(12, false, 30, true) == 9, "target: raised floor stands without quality-first");
        Check(Controller::FloorForTarget(16, false, 60, true) == 13, "target: a full ceiling never falls to 6/16");
        Check(Controller::FloorForTarget(12, true, 45, false) == 9,
              "target: lock off keeps the quality floor at 45");

        // A match costing 34 ms at 12/16, retargeted 30 -> 45: the
        // scale goes straight to the quality floor in one decision,
        // not one sixteenth a minute, and no further -- past 9/16
        // the rate slips instead of the picture collapsing.
        // Cost follows the scale in the feed.
        Controller c;
        c.Configure(12, Controller::FloorForTarget(12, true, 30, true),
                    Controller::BudgetMsForFps(30));
        c.SetRules(true, false);
        c.SetGpuMs(true);
        c.SetQualityFirst(true);
        c.SetLock(true);
        c.SetFloor(Controller::FloorForTarget(12, true, 45, true));
        c.Retarget(Controller::BudgetMsForFps(45));
        int frames = 0;
        while (c.Current() > 9 && frames < 500)
        {
            const double r = double(c.Current()) / 12.0;
            c.Note(34.0 * r * r);
            frames++;
        }
        Check(c.Current() == 9, "target: 45 fps stops at the quality floor");
        Check(frames <= Controller::kLockOverFrames + 5,
              "target: and reaches it in one decision, not a walk");
    }

    void SurfaceScale()
    {
        using vk::dynscale::ScaleForSurface;
        using vk::dynscale::SurfacePixelsWide;
        // The frame drawn multisampled: a 640 pitch at 4x is 1280 pixels.
        Check(SurfacePixelsWide(640, 2) == 1280, "surface: 640 at 4x is 1280 pixels");
        Check(SurfacePixelsWide(1280, 1) == 1280, "surface: 2x stacks, width stands");
        Check(ScaleForSurface(640, 2, 0.4375f, 1) == 0.4375f,
              "surface: the 4x frame follows the scene scale");
        Check(ScaleForSurface(1280, 0, 0.4375f, 1) == 0.4375f,
              "surface: the 1x frame follows the scene scale");
        Check(ScaleForSurface(640, 0, 0.4375f, 1) == 1.0f,
              "surface: a 640-wide effect buffer keeps its size");
        Check(ScaleForSurface(1040, 0, 0.4375f, 1) == 1.0f,
              "surface: under full-frame keeps its size");
        Check(ScaleForSurface(640, 2, 0.4375f, 2) == 1.0f,
              "surface: inert above internal scale 1");

        // The replay's cut right side, at the logged 7/16: the colour
        // surface at scale 1 was 640 host pixels, its depth surface at
        // 7/16 was 560, and the pass opened over the smaller -- 87.5% of
        // the picture, black beyond. At the scene scale both ways the
        // render area is the whole colour image.
        const float scene = 7.0f / 16.0f;
        const uint32_t oldColourHost = 640;
        const uint32_t depthHost = uint32_t(1280 * scene);
        Check(depthHost == 560 && depthHost * 8 == oldColourHost * 7,
              "surface: the old pairing clipped at 87.5%");
        const uint32_t colourHost =
            uint32_t(640 * ScaleForSurface(640, 2, scene, 1));
        Check(colourHost == 280 && colourHost < depthHost,
              "surface: the fixed pairing opens over the whole colour image");

        // The later cut at exactly 75%: a copy written at 8/16 was
        // sampled after the scene stepped to 6/16. Correcting its
        // 640 host pixels by the current 6/16 reports a 1707-wide
        // guest image, so a 1280-wide fetch fills only 1280/1707 =
        // 75% of it. Correcting by the copy's own 8/16 reports 1280.
        using vk::dynscale::CopyGuestFactor;
        const float oldGuest = 640.0f / (6.0f / 16.0f);
        Check(oldGuest > 1706.0f && oldGuest < 1707.0f,
              "copy: the old correction oversizes an 8/16 copy at 6/16");
        Check(1280.0f / oldGuest == 0.75f,
              "copy: and leaves the right quarter black");
        Check(640.0f * CopyGuestFactor(1.0f, 8.0f / 16.0f) == 1280.0f,
              "copy: the copy's own scale reports the guest width");
        Check(480.0f * CopyGuestFactor(1.0f, 6.0f / 16.0f) == 1280.0f,
              "copy: a fresh 6/16 copy reports the same guest width");
        Check(vk::dynscale::PairClipsColour(640, 1.0f, 1280, 7.0f / 16.0f),
              "pair: 640 at scale 1 with 1280 depth at 7/16 clips to 560");
        Check(!vk::dynscale::PairClipsColour(640, 1.0f, 640, 1.0f),
              "pair: matched scales do not clip");
        Check(!vk::dynscale::PairClipsColour(1280, 7.0f / 16.0f, 1280, 7.0f / 16.0f),
              "pair: scene pair at one scale does not clip");
    }

    void Bounds()
    {
        Controller c;
        c.Configure(20, 2, 13.0);
        Check(c.Ceiling() == 16, "the ceiling is at most 1280x720");
        Check(c.Floor() == 4, "the floor is at least 4 sixteenths");
        c.Configure(10, 12, 13.0);
        Check(c.Ceiling() == 12 && c.Floor() == 12, "a ceiling under the floor is the floor");
        Run(c, 50.0, 4);
        Check(c.Current() == 12, "a scale pinned by its bounds does not move");
        c.Configure(16, 8, 0.0);
        Check(c.Budget() >= 1.0, "a nonsense budget is kept sane");
    }
}

int main()
{
    Overrun();
    Recovery();
    Sudden();
    NoFlapping();
    Heat();
    Rules();
    GpuMs();
    QualityFirst();
    TargetRate();
    SurfaceScale();
    Bounds();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
