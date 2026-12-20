#pragma once
// Where the frame lands in a window of another shape (presenter.cpp's
// Letterbox): as large as fits at the frame's own proportions, centred, the
// rest black -- or, under PES17_FILL_SCREEN, the whole window, stretched.
// Under PES17_ASPECT the title's cameras were made for the screen's shape
// (main.cpp's Widen), so the frame is fitted at that aspect rather than at
// its own 16:9 -- wider on a wide phone, narrower on a tablet, either way
// filling the window with the proportions the cameras composed. Pure
// arithmetic over sizes, kept out of the presenter so the checks in tests/
// can table it without a window or a GPU.
#include <algorithm>
#include <cstdint>

namespace vk::presentfit
{
    // The destination rectangle, as the two corners of the presenter's blit.
    struct Rect
    {
        int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    };

    // `aspect` is PES17_ASPECT (0 when unset): a screen of another shape
    // than 16:9, wider or narrower, fits the frame at its own aspect, and
    // only so far either way (the same range main.cpp's Widen accepts --
    // the two move together, or the cameras and the fit disagree). `fill`
    // is PES17_FILL_SCREEN: the frame covers the whole window whatever its
    // shape, stretched to it, and the bars are traded for the picture's
    // proportions.
    inline Rect Fit(uint32_t frameWidth, uint32_t frameHeight,
                    uint32_t extentWidth, uint32_t extentHeight,
                    double aspect, bool fill)
    {
        if (fill) return { 0, 0, int32_t(extentWidth), int32_t(extentHeight) };
        if (aspect >= 1.2 && aspect <= 3.0 &&
            (aspect > 16.0 / 9.0 + 0.01 || aspect < 16.0 / 9.0 - 0.01))
            frameWidth = std::max(uint32_t(frameHeight * aspect + 0.5), 1u);
        const uint64_t byWidth = uint64_t(extentWidth) * frameHeight;
        const uint64_t byHeight = uint64_t(extentHeight) * frameWidth;
        uint32_t width = extentWidth, height = extentHeight;
        if (byWidth > byHeight) width = uint32_t(byHeight / frameHeight);   // wider than the frame
        else height = uint32_t(byWidth / frameWidth);                       // taller than the frame
        width = std::max(width, 1u);
        height = std::max(height, 1u);
        Rect rect;
        rect.x0 = int32_t((extentWidth - width) / 2);
        rect.y0 = int32_t((extentHeight - height) / 2);
        rect.x1 = rect.x0 + int32_t(width);
        rect.y1 = rect.y0 + int32_t(height);
        return rect;
    }
}
