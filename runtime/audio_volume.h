#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

// Panel volume (0..100, 100 is the title's own level). Master scales
// the final mix. Music and effects go through the Xbox voice
// categories the guest mixer asks the kernel for: category 1 is the
// music category, every other category is the rest of the game's
// sound together -- effects, commentary and crowd reach the sink as
// one mix and cannot be separated there.
namespace audiovolume
{
    inline float Gain(double percent)
    {
        if (!std::isfinite(percent)) return 1.0f;
        return float(std::clamp(percent, 0.0, 100.0) / 100.0);
    }

    inline float CategoryGain(uint32_t category, double musicPercent,
                              double effectsPercent)
    {
        return Gain(category == 1 ? musicPercent : effectsPercent);
    }

    // The mixer only refetches a category volume when the change mask
    // names it, so a moved slider must report every category changed
    // once; steady values report nothing. The first query always
    // reports all, or voices start scaled by the mixer's zeroed cache.
    struct ChangeTracker
    {
        bool reported = false;
        double music = 100.0;
        double effects = 100.0;

        uint32_t Mask(double musicPercent, double effectsPercent)
        {
            if (reported && musicPercent == music &&
                effectsPercent == effects)
                return 0;
            reported = true;
            music = musicPercent;
            effects = effectsPercent;
            return 0xFFFFFFFFu;
        }
    };
}
