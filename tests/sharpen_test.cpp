// Adaptive FSR sharpening (runtime/gpu/vulkan/sharpen.h): the RCAS stop
// count follows the scene scale behind the frame and the stretch to the
// window, anchored at the player's slider value, and a near-1x picture is
// left to the plain blit. Pure arithmetic, checked without a phone.
#include "gpu/vulkan/sharpen.h"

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

    bool Near(float a, float b) { return std::fabs(a - b) < 1e-6f; }

    using vk::sharpen::AdaptiveStops;
    using vk::sharpen::WorthUpscaling;
}

int main()
{
    // The anchor: a 75% scene stretched 1.5x keeps the player's stops.
    Check(Near(AdaptiveStops(0.2f, 0.75f, 1.5f), 0.2f), "the anchor keeps the slider's stops");
    Check(Near(AdaptiveStops(0.2f, 0.75f, 2.0f), 0.2f), "a wider stretch does not weaken it further");

    // The scene stepped down: stronger (fewer stops); at full scene: gentler.
    Check(Near(AdaptiveStops(0.2f, 0.5f, 1.5f), 0.0f), "a 50% scene sharpens a quarter stop harder, clamped at 0");
    Check(Near(AdaptiveStops(0.5f, 0.5f, 1.5f), 0.25f), "a 50% scene takes a quarter stop off");
    Check(Near(AdaptiveStops(0.2f, 0.625f, 1.5f), 0.075f), "a 62.5% scene takes an eighth off");
    Check(Near(AdaptiveStops(0.2f, 1.0f, 1.5f), 0.45f), "a full scene is a quarter stop gentler");

    // The stretch falling to 1x: up to half a stop gentler, linearly.
    Check(Near(AdaptiveStops(0.2f, 0.75f, 1.25f), 0.45f), "a 1.25x stretch is a quarter stop gentler");
    Check(Near(AdaptiveStops(0.2f, 0.75f, 1.0f), 0.7f), "a 1x stretch is half a stop gentler");
    Check(Near(AdaptiveStops(0.2f, 0.75f, 0.5f), 0.7f), "a downscale is no gentler than 1x");

    // Both together, and the slider's own ends are never crossed.
    Check(Near(AdaptiveStops(0.2f, 1.0f, 1.0f), 0.95f), "full scene at 1x is the gentlest ordinary case");
    Check(Near(AdaptiveStops(0.0f, 0.5f, 1.5f), 0.0f), "never harder than the slider's end");
    Check(Near(AdaptiveStops(2.0f, 1.0f, 1.0f), 2.0f), "never softer than the slider's end");
    Check(Near(AdaptiveStops(0.2f, 0.25f, 1.5f), 0.0f), "a scene under the floor reads as the floor");
    Check(Near(AdaptiveStops(0.2f, 2.0f, 1.5f), 0.45f), "a scene over full reads as full");

    // Monotone in the scene: a lower scene never sharpens less.
    float previous = -1.0f;
    for (int sixteenths = 8; sixteenths <= 16; sixteenths++)
    {
        const float stops = AdaptiveStops(0.5f, sixteenths / 16.0f, 1.5f);
        Check(stops >= previous && stops <= 2.0f, "stops never fall as the scene rises");
        previous = stops;
    }

    // Near 1x the blit does it; past that FSR earns its passes.
    Check(!WorthUpscaling(1.0f, 1.0f), "1x is left to the blit");
    Check(!WorthUpscaling(1.02f, 1.02f), "1.02x is left to the blit");
    Check(WorthUpscaling(1.03f, 1.0f), "past 1.02x FSR runs");
    Check(WorthUpscaling(1.5f, 1.5f), "a 1080p window from a 720p frame runs FSR");
    Check(!WorthUpscaling(0.5f, 0.5f), "a downscale is left to the blit");

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
