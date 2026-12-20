#pragma once
// How hard RCAS sharpens when adaptive sharpening is on
// (PES17_TESTING_ADAPTIVE_SHARPEN, the Testing tab, off by default).
//
// The player's sharpness is a reduction in stops: 0 the sharpest, 2 the
// softest. It was chosen for one picture, but the picture it sharpens is
// not one picture: the scene behind the 1280x720 frame moves between the
// player's scale and the dynamic floor, and the window it is stretched to
// is anything from that frame's own size to half as wide again. A fixed
// stop count is too weak when the scene has stepped down (the edges RCAS
// is meant to restore are already soft) and too strong at full scene
// scale on a near-1x window, where it rings around text and the HUD.
//
// Adaptive keeps the player's stop count as the anchor at a 75% scene
// stretched 1.5x -- the middle preset on a 1080p-class window -- and moves
// it a bounded amount either way: a quarter stop stronger at a 50% scene,
// a quarter stop gentler at 100%, and up to half a stop gentler as the
// stretch falls to 1x, where there is nothing to reconstruct. The result
// is clamped to the slider's own 0..2, so it never sharpens harder than
// the slider's end. Pure arithmetic, checked in tests/sharpen_test.cpp.
#include <algorithm>

namespace vk::sharpen
{
    inline float AdaptiveStops(float userStops, float sceneScale, float stretch)
    {
        const float scene = std::clamp(sceneScale, 0.5f, 1.0f);
        float stops = userStops + (scene - 0.75f);
        if (stretch < 1.5f)
            stops += 0.5f * std::clamp((1.5f - stretch) / 0.5f, 0.0f, 1.0f);
        return std::clamp(stops, 0.0f, 2.0f);
    }

    // Whether FSR has anything to do: at a stretch of 1.02 or less the
    // plain blit is a copy and EASU+RCAS only ring, so adaptive mode lets
    // the presenter blit instead and saves the two passes.
    inline bool WorthUpscaling(float stretchX, float stretchY)
    {
        return stretchX > 1.02f || stretchY > 1.02f;
    }
}
