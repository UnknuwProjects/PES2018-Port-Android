// Panel volume (runtime/audio_volume.h): 100 is identity, 0 is
// silence, category 1 is music and the rest is effects together,
// and the change mask fires once per moved slider.
#include "audio_volume.h"

#include <cmath>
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
    using namespace audiovolume;

    Check(Gain(100) == 1.0f, "100 is identity");
    Check(Gain(0) == 0.0f, "0 is silence");
    Check(std::fabs(Gain(50) - 0.5f) < 1e-6f, "50 is half");
    Check(Gain(150) == 1.0f, "over 100 clamps, no boost clipping");
    Check(Gain(-20) == 0.0f, "under 0 clamps");
    Check(Gain(std::nan("")) == 1.0f, "NaN falls back to full");

    Check(CategoryGain(1, 25, 80) == Gain(25), "category 1 is music");
    Check(CategoryGain(0, 25, 80) == Gain(80), "category 0 is effects");
    Check(CategoryGain(7, 25, 80) == Gain(80), "other categories are effects");
    Check(CategoryGain(1, 0, 100) == 0.0f, "music can mute alone");
    Check(CategoryGain(2, 100, 0) == 0.0f, "effects can mute alone");

    ChangeTracker tracker;
    Check(tracker.Mask(100, 100) == 0xFFFFFFFFu, "first query reports all");
    Check(tracker.Mask(100, 100) == 0, "steady values report nothing");
    Check(tracker.Mask(60, 100) == 0xFFFFFFFFu, "music move reports all");
    Check(tracker.Mask(60, 100) == 0, "then steady again");
    Check(tracker.Mask(60, 30) == 0xFFFFFFFFu, "effects move reports all");
    Check(CategoryGain(1, 100, 100, true) == 0.0f, "own music ducks soundtrack");
    Check(CategoryGain(0, 100, 80, true) == Gain(80), "duck leaves effects");
    Check(tracker.Mask(60, 30, true) == 0xFFFFFFFFu, "duck start reports all");
    Check(tracker.Mask(60, 30, true) == 0, "duck steady reports nothing");
    Check(tracker.Mask(60, 30, false) == 0xFFFFFFFFu, "duck end reports all");

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
