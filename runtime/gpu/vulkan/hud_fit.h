#pragma once
// Undistorted interface under PES17_ASPECT (the Testing tab's HUD-fit
// switch, off by default). The aspect pair -- cameras composed for the
// screen's shape inside the 1280x720 frame, presenter fitting the frame at
// that shape -- cancels for the 3D picture and leaves the 16:9-authored
// interface with the presenter's relative stretch: a quarter too wide on a
// 20:9 phone, a quarter too narrow on a 4:3 tablet. The correction here
// pre-shrinks classified interface draws about the frame's centre by the
// inverse factor, so what the presenter stretches back lands at its
// authored proportions inside a centred 16:9 area: full height and side
// room on a wide screen, full width and top/bottom room on a narrow one.
// Full-screen draws (menu backgrounds, fades, the post chain) are never
// classified, so they keep covering the screen exactly as before; a menu
// frame that makes the same resolve gets its sprite elements centred
// undistorted like the match interface, over that untouched background.
//
// Classification is deliberately narrow, because nothing at draw time says
// "interface" outright. A draw counts only after the title has resolved
// the finished screen into its 1280x720 blur copy for the next frame --
// the resolve it makes before drawing the interface -- and only in the
// shapes the interface is known to take there: its sprite shader (the one
// the stencil work in renderer_draw.cpp identified), a stencil-replacing
// panel the sprites are clipped against, or a line/point draw (the
// radar's frame). Everything else after that resolve -- text or panels in
// another shader, a fade -- is counted by shader hash in the log instead
// of corrected, so coverage can be widened from a real run's numbers
// rather than guessed. Pure arithmetic and predicates, kept out of the
// renderer so tests/ can table them without a GPU.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace vk::hudfit
{
    // The interface's sprite pixel shader, as the stencil dumps named it.
    inline constexpr uint64_t kUiSpritePixelShader = 0xB401ACD7DE3D19F7ull;

    struct Correction
    {
        bool active = false;
        double scaleX = 1.0, scaleY = 1.0;
    };

    // `aspect` is PES17_ASPECT and `fill` PES17_FILL_SCREEN, read with the
    // same guards main.cpp's Widen and present_fit.h's Fit use -- the three
    // move together, or the correction fights a fit that is not happening.
    // Fill stretches the whole frame over the window with the cameras left
    // at 16:9, so there is no matched pair to pre-compensate and the
    // correction stands down; so does a 16:9 screen, where the presenter
    // stretch is already one.
    inline Correction CorrectionFor(double aspect, bool fill)
    {
        Correction correction;
        if (fill || aspect < 1.2 || aspect > 3.0 ||
            (aspect <= 16.0 / 9.0 + 0.01 && aspect >= 16.0 / 9.0 - 0.01))
            return correction;
        // The presenter's relative horizontal stretch. Wider than 16:9 the
        // interface is pre-shrunk across; narrower, pre-shrunk down --
        // either way it fits inside the frame instead of being clipped at
        // its edges, and the presenter restores authored proportions.
        const double stretch = aspect / (16.0 / 9.0);
        correction.active = true;
        correction.scaleX = std::min(1.0, 1.0 / stretch);
        correction.scaleY = std::min(1.0, stretch);
        return correction;
    }

    // The resolve that arms classification for the rest of the frame: the
    // whole finished screen copied into a frame-width texture. The height
    // is not pinned to 720 -- the guest rectangle can come back shorter
    // than the authored frame -- only held to a frame-like reach, so a
    // strip or a blur level does not arm it. The scene's own resolve out
    // of its float target and the front buffer's resolve are the same
    // size and are not it -- the first is before the post chain, the
    // second after the interface -- so both are named and excluded by
    // the caller.
    inline bool IsPreInterfaceResolve(uint32_t width, uint32_t height,
                                      uint32_t destX, uint32_t destY,
                                      bool floatSource, bool frontBuffer)
    {
        return width == 1280 && height >= 600 && destX == 0 && destY == 0 &&
               !floatSource && !frontBuffer;
    }

    enum class Kind { None, Sprite, Panel, Line };

    // What classification is allowed to look at: the draw's fixed-function
    // state and target, nothing the shader computes.
    struct Draw
    {
        bool armed = false;              // the pre-interface resolve has landed this frame
        uint32_t targetWidth = 0, targetHeight = 0;
        bool depthWrite = false, depthTest = false;
        uint32_t depthFunc = 0;          // 7 is ALWAYS
        bool stencilEnable = false;
        uint32_t stencilZPass = 0;       // 2 is REPLACE
        uint32_t stencilWriteMask = 0;
        uint32_t primitive = 0;          // 1 points, 2/3 lines
        uint64_t pixelShader = 0;
        uint32_t scissorWidth = 0, scissorHeight = 0;  // the draw's clip, guest pixels
        bool colourMask = false;
        bool viewportTransform = false;  // clip space, not window coordinates
        bool clearRectangle = false;
    };

    inline Kind Classify(const Draw& draw)
    {
        // The frame the interface is authored in, at the size the title
        // gives it; an off-screen composition (a kit, an atlas) is never
        // the interface however it is drawn.
        if (!draw.armed || draw.targetWidth < 1152 || draw.targetWidth > 1408 ||
            draw.targetHeight < 600 || draw.targetHeight > 800)
            return Kind::None;
        // The interface neither tests nor writes depth in any way that
        // could hide it behind the world; a draw that does either is the
        // world's, however late it comes.
        if (draw.depthWrite || (draw.depthTest && draw.depthFunc != 7))
            return Kind::None;
        if (!draw.colourMask || !draw.viewportTransform || draw.clearRectangle)
            return Kind::None;
        // A draw clipped to (nearly) the whole frame is a full-screen
        // pass -- a fade, a wash -- whatever shader it carries; shrinking
        // it would leave its edges uncovered. Interface elements clip to
        // themselves, well inside this.
        if (uint64_t(draw.scissorWidth) * 100 >= uint64_t(draw.targetWidth) * 95 &&
            uint64_t(draw.scissorHeight) * 100 >= uint64_t(draw.targetHeight) * 95)
            return Kind::None;
        if (draw.pixelShader == kUiSpritePixelShader) return Kind::Sprite;
        // A panel writes the stencil mask its sprites then test against;
        // it has to move with them or the mask clips them where they were.
        if (draw.stencilEnable && draw.stencilZPass == 2 && draw.stencilWriteMask)
            return Kind::Panel;
        if (draw.primitive >= 1 && draw.primitive <= 3) return Kind::Line;
        return Kind::None;
    }

    // The authored frame's centre, in the title's pixels: the point the
    // centred 16:9 area is centred on, whatever the target's own height.
    inline constexpr float kCentreX = 640.0f, kCentreY = 360.0f;

    struct RectF { float x = 0, y = 0, width = 0, height = 0; };

    // A viewport under the correction. Height may be negative (the
    // hardware's +Y-up scale); scaling keeps its sign.
    inline RectF ScaleViewport(RectF rect, const Correction& correction)
    {
        rect.x = kCentreX + (rect.x - kCentreX) * float(correction.scaleX);
        rect.y = kCentreY + (rect.y - kCentreY) * float(correction.scaleY);
        rect.width *= float(correction.scaleX);
        rect.height *= float(correction.scaleY);
        return rect;
    }

    struct RectI { int32_t x = 0, y = 0; uint32_t width = 0, height = 0; };

    // A scissor under the correction, rounded outward so a tight clip
    // around an element still contains it after the move, and held inside
    // the target.
    inline RectI ScaleScissor(RectI rect, const Correction& correction,
                              uint32_t targetWidth, uint32_t targetHeight)
    {
        const double x0 = kCentreX + (rect.x - kCentreX) * correction.scaleX;
        const double y0 = kCentreY + (rect.y - kCentreY) * correction.scaleY;
        const double x1 = kCentreX + (rect.x + int32_t(rect.width) - kCentreX) * correction.scaleX;
        const double y1 = kCentreY + (rect.y + int32_t(rect.height) - kCentreY) * correction.scaleY;
        const int32_t left = std::clamp(int32_t(std::floor(std::min(x0, x1))), 0, int32_t(targetWidth));
        const int32_t top = std::clamp(int32_t(std::floor(std::min(y0, y1))), 0, int32_t(targetHeight));
        const int32_t right = std::clamp(int32_t(std::ceil(std::max(x0, x1))), left, int32_t(targetWidth));
        const int32_t bottom = std::clamp(int32_t(std::ceil(std::max(y0, y1))), top, int32_t(targetHeight));
        return { left, top, uint32_t(right - left), uint32_t(bottom - top) };
    }
}
