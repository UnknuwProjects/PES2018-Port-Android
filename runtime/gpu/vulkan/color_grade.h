#pragma once
// The colour grade: brightness, contrast, saturation, colour
// temperature, tint, gamma and sharpness, applied by one fullscreen
// pass in the presenter (color_grade.cpp) between the picture and the
// window. The panel's Graphics sliders set it live -- the next
// presented frame carries it, and while the match is paused the
// presenter repaints its retained picture so the change shows behind
// the panel at once. No restart anywhere in the path.
//
// The neutral grade is the identity and the pass does not run at all
// for it, so the default picture is byte-for-byte the plain blit's.
// This header is the arithmetic alone, mirrored by the fragment
// shader (grade/grade.frag) and checked in tests/color_grade_test.cpp.
#include <algorithm>
#include <cmath>

#ifdef PES17_HAVE_VULKAN
// The Vulkan handles the pass takes, named without pulling the whole
// header into every includer (the JNI surface among them). These are
// the same types vulkan.h typedefs.
struct VkDevice_T;
struct VkPhysicalDevice_T;
struct VkCommandBuffer_T;
struct VkImage_T;
#endif

namespace vk::grade
{
    // The panel's units, normalised: brightness -0.5..0.5 (slider
    // -50..50), contrast and gamma as ratios (slider percent),
    // saturation 0..2 (slider percent), temperature and tint -1..1
    // (slider -50..50; temperature warm is positive, tint magenta is
    // positive), sharpness 0..1 (slider percent). Neutral is all
    // zeros and ones.
    struct Params
    {
        float brightness = 0.0f;
        float contrast = 1.0f;
        float saturation = 1.0f;
        float temperature = 0.0f;
        float tint = 0.0f;
        float gamma = 1.0f;
        float sharpness = 0.0f;
    };

    inline Params Clamped(Params p)
    {
        p.brightness = std::clamp(p.brightness, -0.5f, 0.5f);
        p.contrast = std::clamp(p.contrast, 0.5f, 1.5f);
        p.saturation = std::clamp(p.saturation, 0.0f, 2.0f);
        p.temperature = std::clamp(p.temperature, -1.0f, 1.0f);
        p.tint = std::clamp(p.tint, -1.0f, 1.0f);
        p.gamma = std::clamp(p.gamma, 0.5f, 1.5f);
        p.sharpness = std::clamp(p.sharpness, 0.0f, 1.0f);
        return p;
    }

    inline bool Neutral(const Params& p)
    {
        return p.brightness == 0.0f && p.contrast == 1.0f && p.saturation == 1.0f &&
               p.temperature == 0.0f && p.tint == 0.0f && p.gamma == 1.0f &&
               p.sharpness == 0.0f;
    }

    struct Rgb { float r, g, b; };

    // One pixel through the grade. `blur` is the mean of the four
    // neighbours, for the unsharp mask; pass the pixel itself when
    // there are no neighbours to hand. The order is the shader's:
    // unsharp, white balance, brightness, contrast, saturation,
    // gamma, clamp. Every step is the identity at its neutral value,
    // gamma included (pow(x, 1) is not promised exact, so it is
    // skipped, here and in the shader).
    inline Rgb Apply(const Params& p, Rgb c, Rgb blur)
    {
        if (p.sharpness != 0.0f)
        {
            c.r += p.sharpness * (c.r - blur.r);
            c.g += p.sharpness * (c.g - blur.g);
            c.b += p.sharpness * (c.b - blur.b);
        }
        // Warm lifts red and drops blue; magenta drops green.
        c.r *= 1.0f + 0.25f * p.temperature;
        c.b *= 1.0f - 0.25f * p.temperature;
        c.g *= 1.0f - 0.15f * p.tint;

        const float lift = p.brightness * 0.5f;
        c.r = (c.r + lift - 0.5f) * p.contrast + 0.5f;
        c.g = (c.g + lift - 0.5f) * p.contrast + 0.5f;
        c.b = (c.b + lift - 0.5f) * p.contrast + 0.5f;

        if (p.saturation != 1.0f)
        {
            const float luma = 0.299f * c.r + 0.587f * c.g + 0.114f * c.b;
            c.r = luma + (c.r - luma) * p.saturation;
            c.g = luma + (c.g - luma) * p.saturation;
            c.b = luma + (c.b - luma) * p.saturation;
        }

        c.r = std::clamp(c.r, 0.0f, 1.0f);
        c.g = std::clamp(c.g, 0.0f, 1.0f);
        c.b = std::clamp(c.b, 0.0f, 1.0f);
        if (p.gamma != 1.0f)
        {
            const float exponent = 1.0f / p.gamma;
            c.r = std::pow(c.r, exponent);
            c.g = std::pow(c.g, exponent);
            c.b = std::pow(c.b, exponent);
        }
        return c;
    }

#ifdef PES17_HAVE_VULKAN
    // ---- the pass (color_grade.cpp) -----------------------------------
    // The grade in force now. Set from the panel through JNI, live;
    // the boot value comes from PES17_GRADE ("brightness,contrast,
    // saturation,temperature,tint,gamma,sharpness" in the normalised
    // units above) when the app has not stated one.
    void SetParams(const Params& params);
    Params Current();
    bool Active();    // Current() is not the neutral grade

    // Records the grade into `commands`: `source` (TRANSFER_SRC, left
    // in it) sampled at width x height, the size the window shows the
    // picture at. `slot` is the presenter's frame-in-flight index.
    // Returns an image of width x height in TRANSFER_SRC layout, or
    // VK_NULL_HANDLE when the pass cannot run (the caller then blits
    // as before). Never called for the neutral grade.
    using Image = ::VkImage_T*;
    Image Record(::VkDevice_T* device, ::VkPhysicalDevice_T* physical,
                 ::VkCommandBuffer_T* commands, uint32_t slot, Image source,
                 uint32_t width, uint32_t height);

    // Everything it made. The device must be idle.
    void Destroy(::VkDevice_T* device);
#endif
}
