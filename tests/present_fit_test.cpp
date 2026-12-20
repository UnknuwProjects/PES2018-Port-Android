// Where the frame lands in a window of another shape (runtime/gpu/vulkan/
// present_fit.h, the presenter's Letterbox). Pure arithmetic, checked here
// over the shapes the reports came from: a frame fitted at its own 16:9
// leaves bars on anything narrower, PES17_FILL_SCREEN stretches it over the
// whole window instead, and PES17_ASPECT fills a screen of another shape
// exactly -- wider on a wide phone, narrower on a tablet, where the cameras
// were composed for that shape instead (main.cpp's Widen).
#include "gpu/vulkan/present_fit.h"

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

    using vk::presentfit::Fit;
    using vk::presentfit::Rect;

    // The title's frame is 1280x720 in every case below.
    void Case(uint32_t extentWidth, uint32_t extentHeight, double aspect, bool fill,
              const Rect& want, const std::string& what)
    {
        const Rect got = Fit(1280, 720, extentWidth, extentHeight, aspect, fill);
        Check(got.x0 == want.x0 && got.y0 == want.y0 && got.x1 == want.x1 && got.y1 == want.y1,
              what + ": got {" + std::to_string(got.x0) + "," + std::to_string(got.y0) + "," +
                  std::to_string(got.x1) + "," + std::to_string(got.y1) + "}");
    }

    void Fitted()
    {
        // A 16:9 window takes the frame whole.
        Case(1920, 1080, 0.0, false, { 0, 0, 1920, 1080 }, "16:9 on 16:9 fills exactly");
        // A 4:3 window (#17): the frame fits across, bars above and below.
        Case(1600, 1200, 0.0, false, { 0, 150, 1600, 1050 }, "16:9 on 4:3 is letterboxed");
        // A 3:2 tablet (#25, 3392x2400): the same, shallower bars.
        Case(3392, 2400, 0.0, false, { 0, 246, 3392, 2154 }, "16:9 on 3:2 is letterboxed");
        // A 20:9 phone without the aspect switch: bars at the sides instead.
        Case(2400, 1080, 0.0, false, { 240, 0, 2160, 1080 }, "16:9 on 20:9 is pillarboxed");
    }

    void Filled()
    {
        // Fill trades the bars for the picture's proportions, on any shape.
        Case(1600, 1200, 0.0, true, { 0, 0, 1600, 1200 }, "fill covers a 4:3 window");
        Case(3392, 2400, 0.0, true, { 0, 0, 3392, 2400 }, "fill covers a 3:2 window");
        Case(1920, 1080, 0.0, true, { 0, 0, 1920, 1080 }, "fill on 16:9 changes nothing");
        // Fill wins over the aspect switch: there is nothing left to fit.
        Case(1600, 1200, 2.2222, true, { 0, 0, 1600, 1200 }, "fill wins over PES17_ASPECT");
    }

    void Widened()
    {
        // The regression: under PES17_ASPECT a 20:9 screen is filled exactly,
        // because the cameras were widened to its shape (main.cpp's Widen).
        Case(2400, 1080, 2400.0 / 1080.0, false, { 0, 0, 2400, 1080 }, "widened frame fills 20:9");
        // An aspect past the switch's range is not one: the fit is the plain one.
        Case(2400, 1080, 3.5, false, { 240, 0, 2160, 1080 }, "an aspect over 3 is ignored");
        Case(2400, 1080, 1.78, false, { 240, 0, 2160, 1080 }, "an aspect at 16:9 is ignored");
    }

    void Narrowed()
    {
        // Tablets: under PES17_ASPECT the cameras were composed for the
        // narrower shape, so the frame fills it exactly -- no letterbox,
        // and no stretch either (the fit is at the screen's own aspect).
        Case(2048, 1536, 4.0 / 3.0, false, { 0, 0, 2048, 1536 }, "narrowed frame fills 4:3");
        Case(2560, 1600, 1.6, false, { 0, 0, 2560, 1600 }, "narrowed frame fills 16:10");
        Case(1920, 1200, 1.6, false, { 0, 0, 1920, 1200 }, "narrowed frame fills 1920x1200");
        // An aspect that is not the window's still fits centred, bars and all.
        Case(1600, 1200, 1.5, false, { 0, 67, 1600, 1133 }, "3:2 frame centred in 4:3");
        // Below the switch's range the fit is the plain letterbox again.
        Case(1600, 1200, 1.1, false, { 0, 150, 1600, 1050 }, "an aspect under 1.2 is ignored");
    }
}

int main()
{
    Fitted();
    Filled();
    Widened();
    Narrowed();
    std::printf("present-fit: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
