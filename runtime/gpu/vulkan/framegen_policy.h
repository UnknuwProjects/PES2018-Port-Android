#pragma once
// When a made frame is worth making (framegen.h). The plain rule pairs a
// real frame with the one before it unless that one is five blanks old or
// more -- a pause, a load, the window gone and back. The lite rule
// (PES17_TESTING_FRAMEGEN_LITE, the pause panel's Testing tab, off by
// default) tightens that and stands down where the made frame earns
// nothing:
//
// - in a menu (no ball seen for a few seconds of real frames) the warp
//   trusts no motion, so the made frame is the previous one held; showing
//   the real frames at their own rate looks the same and spends none of
//   the copy, search or warp;
// - a pair three blanks apart or more has already missed the blank the
//   made frame was for (the pair is two blanks at the 30 limit), so the
//   real frame is shown at once instead of a stale midpoint first;
// - a serial that is not the previous frame's next one means a frame was
//   let go unshown between them, and the midpoint of two frames that are
//   not neighbours is not a picture the title was ever near.
//
// Pure arithmetic on the presenter's numbers, checked in
// tests/framegen_policy_test.cpp.
#include <cstdint>

namespace vk::framegen::policy
{
    enum class Pair
    {
        kMake,        // make the frame between the previous real one and this
        kNoPrevious,  // nothing to pair with yet
        kMenu,        // lite only: no ball for a while, show real frames as they come
        kLate,        // the previous frame is too old to pair with
        kGap,         // lite only: a frame was let go between the two
    };

    struct Inputs
    {
        bool lite = false;
        bool havePrevious = false;
        bool inMatch = true;          // the ball was seen in the last few seconds of real frames
        int64_t gapNs = 0;            // since the previous real frame was taken
        double displayPeriodNs = 0;   // one blank
        uint64_t serial = 0;          // this frame's, 0 when the caller has none
        uint64_t previousSerial = 0;
    };

    inline Pair Decide(const Inputs& in)
    {
        if (in.lite && !in.inMatch) return Pair::kMenu;
        if (!in.havePrevious) return Pair::kNoPrevious;
        const double blanks = in.lite ? 3.0 : 5.0;
        if (in.displayPeriodNs > 0 && in.gapNs >= int64_t(blanks * in.displayPeriodNs))
            return Pair::kLate;
        if (in.lite && in.serial && in.previousSerial && in.serial != in.previousSerial + 1)
            return Pair::kGap;
        return Pair::kMake;
    }
}
