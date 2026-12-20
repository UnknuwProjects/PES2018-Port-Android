#pragma once
// PES17_DYNAMIC_SCALE: the scene's render scale, moved while the match runs.
//
// The match is heat-bound (docs/performance.md): at a skin temperature of 47-48 C
// the GPU is held to 305-400 MHz and the same frame costs half as much again.
// A scale chosen for a cool phone is wrong ten minutes in. This holds the passes'
// GPU time under a share of the frame and lowers the scale when it is over, and
// takes the phone's own thermal status (PowerManager's THERMAL_STATUS_*) as a
// ceiling, so it backs off before the status reaches CRITICAL rather than after.
//
// It is the policy only: no Vulkan, no clock, nothing it cannot be tested without.
// The renderer feeds it the GPU time of each world frame and, at a frame boundary,
// asks whether the scale moved (renderer_frame.cpp).
//
// Two load rules share the bounds and the heat ceiling. The older one
// (PES17_LOAD_SCALE) decides from 90-frame window averages. The GPU-ms rule
// (PES17_TESTING_GPU_DYNRES, the pause panel's Testing tab) decides from an
// exponential average of the same per-pass timestamp total, with a wide
// hysteresis band, a cooldown after every step, and a floor learned for the
// session: the lowest scale that was seen to fit under load, above which it
// only probes again after a long calm. When the GPU-ms rule is on it replaces
// the load rule outright -- the two never move the scale in the same run --
// while the heat rule keeps its ceiling either way. Timing that stops making
// sense (no result, a zero or absurd total, again and again) turns the GPU-ms
// rule off for the session and puts the scale back at the player's, under the
// heat ceiling: a broken clock must not hold the picture down.
//
// Quality-first (PES17_TESTING_DYNRES_QUALITY, the Testing tab, off by
// default) trades frame rate for picture inside the same rules: the floor
// the renderer hands in is raised to within three sixteenths of the player's
// scale (QualityFloor below, still never under 8/16), a step down needs a
// longer sustained overrun -- a brief dip is ridden out at full picture
// instead of answered with a blurrier one -- and the way back up needs a
// shorter calm, probing above the learned floor included. The hysteresis
// band and the cooldown are unchanged, so it cannot hunt faster than the
// ordinary rule; it only stays higher and returns sooner.
//
// The scale is counted in sixteenths of 1280x720, as the renderer rounds it:
// 16 is 1280x720, 12 is 960x540, 8 is 640x360.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace vk::dynscale
{
    // How many pixels wide a surface is, from its pitch and the title's
    // sample count (0 = 1x, 1 = 2x stacked, 2 = 4x two by two): the frame
    // drawn multisampled is a 640 pitch at 4x, and it is the same 1280
    // pixels as the 1x surface beside it.
    inline constexpr uint32_t SurfacePixelsWide(uint32_t pitch, uint32_t samples)
    {
        return pitch << (samples >= 2 ? 1u : 0u);
    }

    // The scene scale a surface is drawn at: full-frame surfaces only, so
    // the shadow maps, effect buffers and kit compositions keep their
    // sizes. Judged by pixels, not pitch -- the 640-pitch 4x frame kept
    // scale 1 while its depth surface followed the scene scale down, and
    // once that fell under half, the pass's render area (the smaller of
    // the two host images) cut the picture's right side off black.
    // A resolve copy keeps the scale it was written at. The shader's
    // guest-size correction has to use that scale, not the scene scale
    // current when the copy is sampled: after a step from 8/16 to 6/16,
    // correcting an 8/16 copy by 6/16 makes its guest width 4/3 too
    // large and the picture occupies only the left 75%.
    inline constexpr float CopyGuestFactor(float internalScale, float copyScale)
    {
        return 1.0f / (internalScale * copyScale);
    }

    // A colour/depth pair drawn at different scales clips to the
    // smaller host image: a 640-wide colour at scale 1 paired with a
    // 1280-wide depth at 7/16 opens only 560 host pixels, leaving the
    // right 12.5% of the colour image black.
    inline constexpr bool PairClipsColour(uint32_t colourWidth, float colourScale,
                                          uint32_t depthWidth, float depthScale)
    {
        return colourScale != depthScale &&
               float(depthWidth) * depthScale < float(colourWidth) * colourScale;
    }

    inline constexpr float ScaleForSurface(uint32_t pitch, uint32_t samples,
                                           float sceneScale, uint32_t internalScale)
    {
        return (internalScale == 1 && SurfacePixelsWide(pitch, samples) >= 1152)
                   ? sceneScale
                   : 1.0f;
    }

    class Controller
    {
    public:
        static constexpr int kWindow = 90;           // world frames a decision is made from
        static constexpr int kCooldownWindows = 2;   // ignored after a change: the images are new
        static constexpr int kUpWindows = 3;         // calm windows before a step up
        // A scene that suddenly costs far more than the budget -- the match intro and the
        // cutscenes run at twice a match's pass time and last a hundred frames -- is not
        // waited for through a 90-frame window and two of pause: a few frames over by half
        // as much again move the scale at once, straight to the step that fits, and the
        // way back is as quick (one calm window, to the highest step that fits).
        static constexpr int kFastFrames = 8;        // frames the sudden rule averages
        static constexpr double kFastOver = 1.5;     // of the budget, to count as sudden
        static constexpr int kFastHold = 24;         // frames before it may act again
        // The GPU-ms rule. The average is exponential (about a 12-frame memory), a
        // step down needs it over the budget for a run of frames rather than one
        // spike, and a step up needs it far under the budget for much longer, with
        // the next step's predicted cost still inside it: the band between the two
        // is where nothing moves, which is what keeps it from hunting.
        static constexpr double kEmaAlpha = 0.08;
        // Gentler than the first cut, which crashed 100% to the 50% floor in
        // about seven seconds on device (three-sixteenth steps every 60
        // frames): a step down now needs the average over budget for a
        // sustained run, moves one sixteenth, and then waits three times as
        // long before the next. Reaching the floor takes the better part of
        // a minute of sustained overrun, and the picture stops pumping.
        static constexpr int kOverFrames = 45;       // EMA over budget, in a row, to step down
        static constexpr int kDownCooldown = 180;    // frames ignored after any step
        static constexpr int kDownStep = 1;          // sixteenths per step down
        static constexpr int kUpFrames = 240;        // calm frames before a step up
        static constexpr int kProbeFrames = 900;     // calm frames before probing above the learned floor
        static constexpr int kLearnFrames = 60;      // fitting frames that teach the learned floor
        static constexpr int kBadLimit = 90;         // nonsense timings in a row before it gives up
        // Quality-first (above): longer to step down, sooner back up.
        static constexpr int kQualityOverFrames = 75;
        // Lock FPS is a promise about a rate, so it answers sooner:
        // a shorter overrun, a faster average and a shorter pause
        // after each step than the gentle rule, or a 45 target is
        // reached a minute into the match instead of at kickoff.
        static constexpr int kLockOverFrames = 20;
        static constexpr int kLockCooldown = 60;
        static constexpr double kLockEmaAlpha = 0.15;
        static constexpr int kQualityUpFrames = 120;
        static constexpr int kQualityProbeFrames = 450;

        static constexpr double kMaxSampleMs = 250.0; // a pass total past this is a broken clock, not a frame

        // The floor quality-first asks for under a player's ceiling: within
        // three sixteenths of it, and never under 6/16 -- a ceiling at the old 8/16 floor
        // (Rata Tanah) still leaves two sixteenths for the rule to give,
        // where floor == ceiling left it dead (beta-03299fe log).
        static constexpr int QualityFloor(int ceiling)
        {
            return std::max(6, std::clamp(ceiling, 4, 16) - 3);
        }

        // The passes' share of one frame at the rate the player picked
        // in Performance (30/45/60): the rest of the period is CPU,
        // submission and presentation, which the scale cannot shrink.
        static constexpr double BudgetMsForFps(int fps)
        {
            return 1000.0 / double(std::clamp(fps, 15, 240)) * 0.78;
        }

        // The floor under a chosen target rate. The raised floor stands
        // at every target, Lock FPS and quality-first or not: giving the
        // full range back dropped a 69% picture to 6/16 (480x270) on
        // device while the frame stayed CPU-bound at 20-26 fps, and a
        // 100% picture to 6/16 under the High preset, whose quality-first
        // is off -- blur with no lock to show for it either time. Lock
        // still answers sooner inside the range; past the floor the rate
        // slips instead of the picture collapsing. Quality-first now only
        // decides how patiently the scale moves inside the range.
        static constexpr int FloorForTarget(int ceiling, bool qualityFirst, int fps, bool lock)
        {
            (void)qualityFirst; (void)fps; (void)lock;
            return QualityFloor(ceiling);
        }

        // `ceiling` is the scale the player chose, `floor` the least it may fall to,
        // `budgetMs` the passes' share of a frame (a frame period, less what is not
        // GPU pass time).
        void Configure(int ceiling, int floor, double budgetMs)
        {
            floor_ = std::clamp(floor, 4, 16);
            ceiling_ = std::clamp(ceiling, floor_, 16);
            budget_ = std::max(budgetMs, 1.0);
            current_ = ceiling_;
            ResetWindow();
            calm_ = 0;
            cooldown_ = 0;
            recover_ = 0;
            fastSum_ = 0; fastFrames_ = 0; fastHold_ = 0; urgent_ = false;
            ema_ = -1.0; over_ = 0; calmFrames_ = 0; cooldownFrames_ = 0;
            fitFrames_ = 0; bad_ = 0; failed_ = false;
            learned_ = ceiling_; gpuDroveDown_ = false;
        }

        // The bounds and budget, moved live (the pause panel) without
        // Configure's reset: the average, the learned floor and the counters
        // carry over, and the standing scale is only clamped into the new
        // bounds. SetCurrent is the player's own move -- a new chosen scale,
        // or the ceiling restored when every rule goes off.
        void SetCeiling(int ceiling)
        {
            ceiling_ = std::clamp(ceiling, 4, 16);
            if (floor_ > ceiling_) floor_ = ceiling_;
            current_ = std::clamp(current_, floor_, ceiling_);
            if (learned_ > ceiling_) learned_ = ceiling_;
        }
        void SetFloor(int floor)
        {
            floor_ = std::clamp(floor, 4, 16);
            if (ceiling_ < floor_) ceiling_ = floor_;
            current_ = std::clamp(current_, floor_, ceiling_);
        }
        void SetBudget(double budgetMs) { budget_ = std::max(budgetMs, 1.0); }
        // The player moved the FPS limit: the old target's cooldown,
        // counters and learned floor say nothing about the new one, so
        // steering restarts at once instead of after the old pause.
        void Retarget(double budgetMs)
        {
            if (std::abs(budgetMs - budget_) < 0.01) return;
            budget_ = std::max(budgetMs, 1.0);
            over_ = 0; calmFrames_ = 0; cooldownFrames_ = 0; cooldown_ = 0;
            calm_ = 0; learned_ = ceiling_;
            ResetWindow();
        }
        void SetCurrent(int current) { current_ = std::clamp(current, floor_, ceiling_); }

        // The two rules are separate choices: `heat` takes the picture down as the phone's thermal
        // status rises (and back as it falls), `load` moves it with the GPU time the passes take.
        // Both off leaves the scale where the player put it.
        void SetRules(bool heat, bool load) { heat_ = heat; load_ = load; }
        bool Heat() const { return heat_; }
        bool Load() const { return load_; }

        // The GPU-ms rule (above). On, it is the load rule: Note() follows it and
        // the window rule never runs, whatever SetRules said about `load`.
        void SetGpuMs(bool on) { gpuMs_ = on; }
        bool GpuMs() const { return gpuMs_; }
        // Quality-first (above): only the GPU-ms rule's patience changes here;
        // the raised floor arrives through Configure's `floor`.
        void SetQualityFirst(bool on) { qualityFirst_ = on; }
        // Lock FPS (PES17_LOCK_FPS): the budget is the chosen limit's
        // and the scale may move in one decision to the step that
        // fits it. Off, steps stay gentle whatever the target.
        void SetLock(bool on) { lock_ = on; }
        bool Lock() const { return lock_; }
        bool QualityFirst() const { return qualityFirst_; }
        // The timing gave up (kBadLimit nonsense samples): the scale is back at
        // the player's and Note() moves nothing for the rest of the session.
        bool Failed() const { return failed_; }
        double EmaMs() const { return ema_; }
        int LearnedFloor() const { return learned_; }

        // android.os.PowerManager.THERMAL_STATUS_*: 0 none, 1 light, 2 moderate,
        // 3 severe, 4 critical, 5 emergency, 6 shutdown.
        void SetThermal(int status) { thermal_ = std::clamp(status, 0, 6); }

        // The cap the phone's own heat allows, as a share of the room between the player's
        // scale and the floor: nothing below MODERATE, a quarter at MODERATE, half at SEVERE and
        // all of it from CRITICAL. (A measured run: the phone sat at SEVERE from the first minute
        // of a match, and a table that took the picture to the floor there held it at the floor
        // for the whole match.) It is a ceiling, not a target: a GPU with no room still goes lower.
        int ThermalCeiling() const
        {
            if (!heat_) return ceiling_;
            static constexpr int kQuarters[7] = { 0, 0, 1, 2, 4, 4, 4 };
            const int range = ceiling_ - floor_;
            return ceiling_ - (range * kQuarters[thermal_] + 3) / 4;
        }

        int Current() const { return current_; }
        int Ceiling() const { return ceiling_; }
        int Floor() const { return floor_; }
        double Budget() const { return budget_; }

        // Every frame presented. The heat rule: down at once when the phone's status calls for
        // it, and, when the load rule is not there to bring it back, up a step every few seconds
        // the status allows. Returns true when the scale changed.
        bool Frame()
        {
            const int hot = ThermalCeiling();
            if (current_ > hot)
            {
                Move(hot);
                gpuDroveDown_ = false;   // heat put it here, so it teaches the floor nothing
                recover_ = 0;
                return true;
            }
            // A load rule brings it back itself; heat alone walks it up here. A
            // GPU-ms rule whose timing failed is no load rule any more.
            if (!heat_ || load_ || (gpuMs_ && !failed_) || current_ >= hot) { recover_ = 0; return false; }
            if (++recover_ < 2 * kWindow) return false;
            recover_ = 0;
            Move(current_ + 1);
            return true;
        }

        // One frame's pass time in milliseconds, from a frame that drew the world: the load rule.
        // Returns true when the scale changed; read it with Current(). A sample that
        // is not a time at all (the renderer passes -1 when the timestamps could not
        // be read) is only the GPU-ms rule's business; the window rule ignores it
        // the way it always has, by never being handed one.
        bool Note(double ms)
        {
            if (gpuMs_) return NoteGpuMs(ms);
            if (!load_) return false;
            bool changed = false;
            // Heat first, and at once: waiting a window for a phone that has gone
            // SEVERE is waiting for CRITICAL.
            const int hot = ThermalCeiling();
            if (current_ > hot)
            {
                Move(hot);
                changed = true;
            }
            if (fastHold_ > 0) fastHold_--;
            fastSum_ += ms;
            if (++fastFrames_ >= kFastFrames)
            {
                const double fast = fastSum_ / fastFrames_;
                fastSum_ = 0; fastFrames_ = 0;
                if (fastHold_ == 0 && fast > budget_ * kFastOver && current_ > floor_)
                {
                    int target = current_ - 1;
                    while (target > floor_ && Cost(fast, target, current_) > budget_ * 0.92) target--;
                    Move(target);
                    cooldown_ = 0;
                    urgent_ = true;
                    fastHold_ = kFastHold;
                    return true;
                }
            }
            sum_ += ms;
            if (++frames_ < kWindow) return changed;
            const double average = sum_ / frames_;
            ResetWindow();
            if (cooldown_ > 0) { cooldown_--; return changed; }

            if (average > budget_)
            {
                // Over: the cost follows the pixels, which follow the square of the
                // scale, so the scale that fits is the current one times the root of
                // the budget's share of the average. At least one step, at most three.
                calm_ = 0;
                if (current_ <= floor_) return changed;       // nothing left to give
                int target = current_;
                while (target > floor_ && Cost(average, target, current_) > budget_ * 0.92) target--;
                target = std::clamp(target, std::max(floor_, current_ - 3), current_ - 1);
                Move(target);
                return true;
            }

            const int cap = std::min(ceiling_, ThermalCeiling());
            if (urgent_)
            {
                // After a sudden drop: back up in one go, to the highest step that still fits.
                if (current_ >= cap) { urgent_ = false; return changed; }
                int target = current_;
                while (target < cap && Cost(average, target + 1, current_) < budget_ * 0.85) target++;
                if (target > current_ && average < budget_ * 0.65)
                {
                    Move(target);
                    cooldown_ = 0;
                    if (current_ >= cap) urgent_ = false;
                    return true;
                }
                return changed;
            }
            // Room to spare, and room enough for the next step up to still fit.
            const int up = std::min(current_ + 1, cap);
            if (up > current_ && average < budget_ * 0.65 && Cost(average, up, current_) < budget_ * 0.85)
            {
                if (++calm_ >= kUpWindows) { Move(up); changed = true; }
            }
            else calm_ = 0;
            return changed;
        }

    private:
        // The GPU-ms rule: one world frame's pass total, as an exponential average.
        bool NoteGpuMs(double ms)
        {
            if (failed_) return false;
            bool changed = false;
            const int hot = ThermalCeiling();
            if (current_ > hot)
            {
                Move(hot);
                gpuDroveDown_ = false;
                changed = true;
            }
            if (!(ms > 0.0) || ms > kMaxSampleMs)
            {
                // Not a time: a query that would not read, a zero total, a clock
                // gone wrong. A run of them is the timing failing, and the rule
                // gives the picture back rather than steering by nonsense.
                if (++bad_ < kBadLimit) return changed;
                failed_ = true;
                const int back = std::min(ceiling_, ThermalCeiling());
                if (current_ != back) { Move(back); changed = true; }
                return changed;
            }
            bad_ = 0;
            ema_ = ema_ < 0.0 ? ms : ema_ + (lock_ ? kLockEmaAlpha : kEmaAlpha) * (ms - ema_);

            // What this scale has taught the session: a scale the GPU rule stepped
            // down to and then fitted at for a while is the learned floor, and a
            // scale above it that keeps fitting earns the floor back up. Heat's
            // steps teach nothing (gpuDroveDown_ is clear for those).
            if (ema_ <= budget_)
            {
                if (++fitFrames_ >= kLearnFrames)
                {
                    if (gpuDroveDown_ && current_ < learned_) learned_ = current_;
                    else if (current_ > learned_) learned_ = current_;
                }
            }
            else fitFrames_ = 0;

            // The frames right after a step are the new images' first ones; the
            // average keeps learning from them, but no decision is read off them.
            if (cooldownFrames_ > 0) { cooldownFrames_--; over_ = 0; calmFrames_ = 0; return changed; }

            if (ema_ > budget_)
            {
                calmFrames_ = 0;
                // The frames themselves must be over too: after a spike the
                // average's tail stays over the budget for a while on frames
                // that already fit, and that tail is not an overrun.
                if (ms <= budget_) { over_ = 0; return changed; }
                if (++over_ < (lock_ ? kLockOverFrames : qualityFirst_ ? kQualityOverFrames : kOverFrames) || current_ <= floor_) return changed;
                over_ = 0;
                int target = current_;
                while (target > floor_ && Cost(ema_, target, current_) > budget_ * 0.92) target--;
                // Far over the budget -- a 45/60 target on a match that
                // costs twice its period -- one sixteenth at a time
                // never locks; go straight to the step that fits, as
                // the window rule's sudden rule does. Near the budget
                // the gentle single step stands.
                const int most = lock_ && ema_ > budget_ * 1.9 ? current_ - floor_ : kDownStep;
                target = std::clamp(target, std::max(floor_, current_ - most), current_ - 1);
                Move(target);
                gpuDroveDown_ = true;
                return true;
            }
            over_ = 0;

            const int cap = std::min(ceiling_, ThermalCeiling());
            if (current_ < cap && ema_ < budget_ * 0.62 &&
                Cost(ema_, current_ + 1, current_) < budget_ * 0.85)
            {
                // Back up one step at a time, and slowly; probing above a floor
                // the session already learned is slower still, so a scale that
                // was needed once is not re-tried every few seconds.
                const int needed = (learned_ < ceiling_ && current_ >= learned_)
                                       ? (qualityFirst_ ? kQualityProbeFrames : kProbeFrames)
                                       : (qualityFirst_ ? kQualityUpFrames : kUpFrames);
                if (++calmFrames_ >= needed)
                {
                    Move(current_ + 1);
                    gpuDroveDown_ = false;
                    return true;
                }
            }
            else calmFrames_ = 0;
            return changed;
        }

        // What `ms` at scale `from` becomes at scale `to`.
        static double Cost(double ms, int to, int from)
        {
            const double r = double(to) / double(from);
            return ms * r * r;
        }

        void Move(int to)
        {
            current_ = std::clamp(to, floor_, ceiling_);
            cooldown_ = kCooldownWindows;
            cooldownFrames_ = lock_ ? kLockCooldown : kDownCooldown;
            calm_ = 0;
            over_ = 0; calmFrames_ = 0; fitFrames_ = 0;
            ResetWindow();
        }

        void ResetWindow() { sum_ = 0; frames_ = 0; }

        bool heat_ = true, load_ = true;
        int recover_ = 0;
        int floor_ = 8, ceiling_ = 12, current_ = 12;
        double budget_ = 13.0;
        int thermal_ = 0;
        double sum_ = 0;
        int frames_ = 0, calm_ = 0, cooldown_ = 0;
        double fastSum_ = 0;
        int fastFrames_ = 0, fastHold_ = 0;
        bool urgent_ = false;
        bool gpuMs_ = false, failed_ = false, gpuDroveDown_ = false, qualityFirst_ = false, lock_ = false;
        double ema_ = -1.0;
        int over_ = 0, calmFrames_ = 0, cooldownFrames_ = 0, fitFrames_ = 0, bad_ = 0;
        int learned_ = 12;
    };
}
