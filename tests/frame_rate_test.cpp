// The effective frame-rate target and the guest blank period
// (runtime/frame_rate.h): a limit above the refresh is selectable but
// aims dynamic resolution at what the screen can show, and the blank
// follows it without needing present-wait.
#include "frame_rate.h"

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

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
