// The colour grade (runtime/gpu/vulkan/color_grade.h): neutral is
// the identity, each slider moves the picture the way its label
// says, and the ranges clamp. The fragment shader mirrors this
// arithmetic; checked without a phone.
#include "gpu/vulkan/color_grade.h"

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
    bool Same(vk::grade::Rgb a, vk::grade::Rgb b)
    {
        return Near(a.r, b.r) && Near(a.g, b.g) && Near(a.b, b.b);
    }

    using vk::grade::Apply;
    using vk::grade::Clamped;
    using vk::grade::Neutral;
    using vk::grade::Params;
    using vk::grade::Rgb;
}

int main()
{
    const Rgb pixel{ 0.2f, 0.5f, 0.8f };
    const Rgb blur{ 0.4f, 0.4f, 0.4f };

    // Neutral is the identity, blur or no blur, and reads as neutral.
    Check(Neutral(Params{}), "the defaults are neutral");
    Check(Same(Apply(Params{}, pixel, blur), pixel), "neutral leaves the pixel alone");
    Check(Same(Apply(Params{}, Rgb{ 0.0f, 1.0f, 0.5f }, blur), Rgb{ 0.0f, 1.0f, 0.5f }),
          "neutral leaves the extremes alone");

    // Any one slider off neutral is not neutral.
    Params p;
    p.brightness = 0.05f;
    Check(!Neutral(p), "brightness off neutral is not neutral");
    p = Params{}; p.sharpness = 0.1f;
    Check(!Neutral(p), "sharpness off neutral is not neutral");

    // Brightness lifts and drops by half its value, evenly.
    p = Params{}; p.brightness = 0.1f;
    Check(Same(Apply(p, pixel, pixel), Rgb{ 0.25f, 0.55f, 0.85f }), "brightness +10 lifts 0.05");
    p.brightness = -0.1f;
    Check(Same(Apply(p, pixel, pixel), Rgb{ 0.15f, 0.45f, 0.75f }), "brightness -10 drops 0.05");

    // Contrast pivots on middle grey.
    p = Params{}; p.contrast = 1.2f;
    Check(Same(Apply(p, Rgb{ 0.5f, 0.5f, 0.5f }, pixel), Rgb{ 0.5f, 0.5f, 0.5f }),
          "contrast leaves middle grey");
    Check(Same(Apply(p, pixel, pixel), Rgb{ 0.14f, 0.5f, 0.86f }), "contrast 120% spreads");

    // Saturation 0 is grey at the pixel's luma; 200% doubles the
    // distance from it.
    p = Params{}; p.saturation = 0.0f;
    const float luma = 0.299f * 0.2f + 0.587f * 0.5f + 0.114f * 0.8f;
    Check(Same(Apply(p, pixel, pixel), Rgb{ luma, luma, luma }), "saturation 0 is luma grey");
    p.saturation = 2.0f;
    Check(Same(Apply(p, Rgb{ 0.5f, 0.5f, 0.5f }, pixel), Rgb{ 0.5f, 0.5f, 0.5f }),
          "saturation leaves grey");

    // Temperature warm lifts red, drops blue, leaves green; tint
    // magenta drops green only.
    p = Params{}; p.temperature = 1.0f;
    const Rgb warm = Apply(p, pixel, pixel);
    Check(warm.r > pixel.r && warm.b < pixel.b && Near(warm.g, pixel.g), "warm is red over blue");
    p = Params{}; p.tint = 1.0f;
    const Rgb magenta = Apply(p, pixel, pixel);
    Check(magenta.g < pixel.g && Near(magenta.r, pixel.r) && Near(magenta.b, pixel.b),
          "magenta drops green only");

    // Gamma above 1 brightens the midtones, below darkens, ends stay.
    p = Params{}; p.gamma = 1.5f;
    Check(Apply(p, Rgb{ 0.25f, 0.25f, 0.25f }, pixel).r > 0.25f, "gamma 150% brightens");
    p.gamma = 0.5f;
    Check(Apply(p, Rgb{ 0.25f, 0.25f, 0.25f }, pixel).r < 0.25f, "gamma 50% darkens");
    Check(Same(Apply(p, Rgb{ 0.0f, 1.0f, 0.0f }, pixel), Rgb{ 0.0f, 1.0f, 0.0f }),
          "gamma leaves black and white");

    // Sharpness pushes the pixel away from its neighbours' mean, and
    // does nothing where the picture is flat.
    p = Params{}; p.sharpness = 0.5f;
    Check(Same(Apply(p, pixel, pixel), pixel), "sharpness leaves a flat picture");
    const Rgb sharp = Apply(p, pixel, blur);
    Check(sharp.r < pixel.r && sharp.b > pixel.b, "sharpness exaggerates the edge");

    // Everything at once stays in range.
    p = Params{ 0.5f, 1.5f, 2.0f, 1.0f, 1.0f, 1.5f, 1.0f };
    const Rgb hot = Apply(p, Rgb{ 0.9f, 0.9f, 0.9f }, Rgb{ 0.0f, 0.0f, 0.0f });
    Check(hot.r <= 1.0f && hot.g <= 1.0f && hot.b <= 1.0f &&
          hot.r >= 0.0f && hot.g >= 0.0f && hot.b >= 0.0f, "the extremes clamp");

    // Ranges clamp to the sliders' ends.
    const Params wild = Clamped(Params{ 9.0f, 9.0f, 9.0f, 9.0f, -9.0f, 9.0f, 9.0f });
    Check(Near(wild.brightness, 0.5f) && Near(wild.contrast, 1.5f) &&
          Near(wild.saturation, 2.0f) && Near(wild.temperature, 1.0f) &&
          Near(wild.tint, -1.0f) && Near(wild.gamma, 1.5f) && Near(wild.sharpness, 1.0f),
          "values clamp to the slider ends");
    Check(Neutral(Clamped(Params{})), "clamping neutral stays neutral");

    std::printf("color grade: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
