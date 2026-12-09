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
// The post chain and fades are never classified, so they keep covering
// the screen exactly as before; a menu frame that makes the same resolve
// gets its elements centred undistorted like the match interface.
//
// Classification is by identity and phase, because nothing at draw time
// says "interface" outright. A draw counts only after the title has
// resolved the finished screen into its 1280x720 blur copy -- the resolve
// it makes before drawing the interface -- and only in the shapes the
// interface is known to take there: its sprite shaders, a
// stencil-replacing panel the sprites are clipped against, or a
// line/point draw (the radar's frame). Everything else after that resolve
// is counted by shader hash in the log instead of corrected, so coverage
// can be widened from a real run's numbers rather than guessed. Pure
// arithmetic and predicates, kept out of the renderer so tests/ can table
// them without a GPU.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace vk::hudfit
{
    // The interface's sprite pixel shader, as the stencil dumps named it.
    inline constexpr uint64_t kUiSpritePixelShader = 0xB401ACD7DE3D19F7ull;
    // Two more match-interface shaders, from the 2026-12-09 wide run: after
    // the resolve they drew 9 and 3 times a frame for 1303 armed frames
    // (8423 and 2974 draws) and effectively never in the menus, while the
    // two shaders at exactly one draw a frame -- the full-screen post/fade
    // pair -- stay unclassified. Panels left stretched under centred text
    // would misalign, so these move with the sprites.
    inline constexpr uint64_t kUiPanelPixelShaders[] = {
        0xBE55E36D2886DAA0ull, 0xA4AF642B55160CC9ull,
    };
    inline bool IsInterfaceShader(uint64_t pixelShader)
    {
        if (pixelShader == kUiSpritePixelShader) return true;
        for (uint64_t panel : kUiPanelPixelShaders)
            if (pixelShader == panel) return true;
        return false;
    }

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

    // Why a known interface draw was refused, for the coverage log: the
    // first guard it failed, or None when it classified (or was never a
    // candidate). The 2026-12-09 run armed in 1303 frames and corrected
    // nothing in the match, while the same sprite shader corrected 72153
    // menu draws in another run -- a pass-level guard, not the shader or
    // the resolve, was refusing the match interface. The guards that
    // described the pass rather than the element are gone below; this
    // census is how the next run proves none of them still bite.
    enum class Reject { None, Unarmed, Target, DepthWrite, ColourMask, Clear, Unknown };

    inline Reject RejectReason(const Draw& draw)
    {
        if (!IsInterfaceShader(draw.pixelShader) &&
            !(draw.stencilEnable && draw.stencilZPass == 2 && draw.stencilWriteMask) &&
            !(draw.primitive >= 1 && draw.primitive <= 3))
            return Reject::Unknown;
        if (!draw.armed) return Reject::Unarmed;
        if (draw.targetWidth < 1152 || draw.targetWidth > 1408 || draw.targetHeight < 600)
            return Reject::Target;
        if (draw.depthWrite) return Reject::DepthWrite;
        if (!draw.colourMask) return Reject::ColourMask;
        if (draw.clearRectangle) return Reject::Clear;
        return Reject::None;
    }

    inline Kind Classify(const Draw& draw)
    {
        // Identity and phase only. The target's height is not the frame's:
        // an EDRAM surface's height here is the tallest scissor reach ever
        // seen into it (2048 rows for the match surface, from a reset
        // scissor), so pinning it to 720 refused the whole match HUD. The
        // scissor is the pass's clip, not the element's extent -- the match
        // interface draws under a full-frame scissor -- and a depth test
        // (never a write) or window coordinates are how this pass is
        // issued, not evidence of the world. What still refuses a draw:
        // before the resolve (nameplates over the scene, the 3D picture),
        // a target that is not frame-width (a kit, an atlas), a depth
        // write, no colour, or a clearing rectangle. The full-screen post
        // and fade shaders are simply not in the table above.
        if (RejectReason(draw) != Reject::None) return Kind::None;
        if (IsInterfaceShader(draw.pixelShader)) return Kind::Sprite;
        // A panel writes the stencil mask its sprites then test against;
        // it has to move with them or the mask clips them where they were.
        if (draw.stencilEnable && draw.stencilZPass == 2 && draw.stencilWriteMask)
            return Kind::Panel;
        return Kind::Line;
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

    // A window-coordinate draw (viewport transform off) is corrected in
    // its window-to-clip transform instead of its viewport, which the
    // renderer resets to the whole surface for such draws. The transform
    // is ndc = scale * window + offset; pre-shrinking the window
    // coordinate about `centre` gives ndc' = s * ndc + (1 - s) * ndcCentre,
    // where ndcCentre is the transform's value at the centre -- so the
    // centre is fixed and an edge at the frame's side lands where the
    // viewport path would put it.
    struct WindowTransform { float scale = 1.0f, offset = 0.0f; };
    inline WindowTransform ScaleWindowTransform(WindowTransform transform, float centre,
                                                double correction)
    {
        const float ndcCentre = transform.scale * centre + transform.offset;
        return { float(transform.scale * correction),
                 float(correction * transform.offset + (1.0 - correction) * ndcCentre) };
    }
}
