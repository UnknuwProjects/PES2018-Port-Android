#pragma once
#include <atomic>

// The title's own play state, set from the procedure name it passes to the
// hook at 82F9CCE8 (Match/..., Exhibition/ExhibiMatchInit). Telemetry and the
// stutter detector cannot use the renderer's draw-based "world" test: this
// title draws about 54 times a frame with multisampling off, below the
// 200-draw / 8-multisampled threshold, so that test is false for a whole match.
namespace match
{
    inline std::atomic<bool>& Active()
    {
        static std::atomic<bool> active{ false };
        return active;
    }

    // PES17_PURGE_MATCH (files/purge_match) only: the procedure hook at 82F9CCE8
    // raises it when a match is about to load (rematch included), and the
    // renderer takes it once per swap. It is a request, not a state: it stays
    // raised until the renderer's purge window has started, so a request cannot
    // be lost to a frame in which the renderer does not look.
    // The demo state (match mode 2: goal replays and the other demo
    // stretches), published by the replay census hook that already
    // samples it. The renderer lowers its scene ceiling while it
    // stands and frame generation stands down: a replay is close-ups
    // at twice a match's pass time, and it is watched, not played.
    inline std::atomic<bool>& Demo()
    {
        static std::atomic<bool> demo{ false };
        return demo;
    }

    inline std::atomic<bool>& PurgeTextures()
    {
        static std::atomic<bool> purge{ false };
        return purge;
    }
}
