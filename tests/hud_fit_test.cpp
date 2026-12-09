// The undistorted interface under PES17_ASPECT (runtime/gpu/vulkan/
// hud_fit.h): the correction factors for the screens the reports came
// from, the classification that decides which draws take them, and the
// viewport/scissor arithmetic that lands an element at its authored
// proportions after the presenter's stretch.
#include "gpu/vulkan/hud_fit.h"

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

    bool Near(double got, double want) { return std::fabs(got - want) < 1e-9; }

    using namespace vk::hudfit;

    void Factors()
    {
        // 2400x1080 (20:9): the presenter stretches 1.25x across, so the
        // interface is pre-shrunk to 0.8 across and left full height.
        const Correction phone = CorrectionFor(2400.0 / 1080.0, false);
        Check(phone.active && Near(phone.scaleX, 0.8) && Near(phone.scaleY, 1.0),
              "20:9 pre-shrinks across by 0.8");
        // 2048x1536 (4:3): squeezed to 0.75 across by the presenter, so
        // pre-shrunk to 0.75 down and left full width -- pre-widening
        // across would push the edges out of the frame to be clipped.
        const Correction tablet = CorrectionFor(2048.0 / 1536.0, false);
        Check(tablet.active && Near(tablet.scaleX, 1.0) && Near(tablet.scaleY, 0.75),
              "4:3 pre-shrinks down by 0.75");
        // 2560x1600 (16:10): the same, a tenth.
        const Correction wide10 = CorrectionFor(2560.0 / 1600.0, false);
        Check(wide10.active && Near(wide10.scaleX, 1.0) && Near(wide10.scaleY, 0.9),
              "16:10 pre-shrinks down by 0.9");
        // 1920x1080 is the authored shape: identity, and inactive, so the
        // draw path is untouched.
        const Correction plain = CorrectionFor(1920.0 / 1080.0, false);
        Check(!plain.active && Near(plain.scaleX, 1.0) && Near(plain.scaleY, 1.0),
              "16:9 is the identity");
        // Widescreen off (no aspect stated) and fill-screen: no matched
        // pair to pre-compensate, whatever the screen.
        Check(!CorrectionFor(0.0, false).active, "no aspect, no correction");
        Check(!CorrectionFor(2400.0 / 1080.0, true).active, "fill stands the correction down");
        // The guards are Widen's and Fit's: outside 1.2..3.0 nothing moves.
        Check(!CorrectionFor(1.1, false).active, "an aspect under 1.2 is ignored");
        Check(!CorrectionFor(3.5, false).active, "an aspect over 3 is ignored");
        Check(CorrectionFor(3.0, false).active, "an aspect of 3 still corrects");
    }

    // An element's proportions after correction and presentation, against
    // the proportions it was authored with. The radar box as measured on
    // the phone: about 228x115 in the frame (285 wide once stretched).
    void Proportions()
    {
        const double authored = 228.0 / 115.0;
        struct Screen { double width, height; };
        for (const Screen screen : { Screen{ 2400, 1080 }, Screen{ 2048, 1536 },
                                     Screen{ 2560, 1600 }, Screen{ 1920, 1080 } })
        {
            const Correction correction = CorrectionFor(screen.width / screen.height, false);
            // Guest pixels to screen pixels is the presenter's whole-frame
            // mapping; the correction is applied in guest pixels first.
            const double shownWidth = 228.0 * correction.scaleX * (screen.width / 1280.0);
            const double shownHeight = 115.0 * correction.scaleY * (screen.height / 720.0);
            Check(std::fabs(shownWidth / shownHeight - authored) < 1e-9,
                  "radar box keeps its proportions at " + std::to_string(int(screen.width)) +
                      "x" + std::to_string(int(screen.height)));
            // And it stays inside the screen, centred: the whole authored
            // frame's corrected extent fits the window either way.
            Check(1280.0 * correction.scaleX * (screen.width / 1280.0) <= screen.width + 1e-9 &&
                      720.0 * correction.scaleY * (screen.height / 720.0) <= screen.height + 1e-9,
                  "corrected frame fits " + std::to_string(int(screen.width)) + "x" +
                      std::to_string(int(screen.height)));
        }
    }

    Draw Interface()
    {
        Draw draw;
        draw.armed = true;
        draw.targetWidth = 1280;
        draw.targetHeight = 720;
        draw.colourMask = true;
        draw.viewportTransform = true;
        draw.pixelShader = kUiSpritePixelShader;
        draw.scissorWidth = 228;    // an element's own clip, not the frame's
        draw.scissorHeight = 115;
        return draw;
    }

    void Classification()
    {
        Check(Classify(Interface()) == Kind::Sprite, "the sprite shader after the resolve");
        {
            Draw draw = Interface();
            draw.armed = false;
            Check(Classify(draw) == Kind::None, "the same draw before the resolve is left alone");
        }
        {
            // A panel: another shader, writing the stencil mask.
            Draw draw = Interface();
            draw.pixelShader = 0x1234;
            draw.stencilEnable = true;
            draw.stencilZPass = 2;
            draw.stencilWriteMask = 0xFF;
            Check(Classify(draw) == Kind::Panel, "a stencil-replacing panel moves with its sprites");
            draw.stencilWriteMask = 0;
            Check(Classify(draw) == Kind::None, "a panel that writes no mask is not one");
            // The match interface's other shaders (2026-12-09 wide run:
            // 9 and 3 draws a frame after the resolve, never in menus)
            // move with the sprites; the one-a-frame post/fade pair does not.
            for (uint64_t panel : kUiPanelPixelShaders)
            {
                draw = Interface();
                draw.pixelShader = panel;
                Check(Classify(draw) == Kind::Sprite, "a match panel shader after the resolve");
                draw.armed = false;
                Check(Classify(draw) == Kind::None, "the same panel before the resolve");
            }
            for (uint64_t post : { 0x62F85ED86269EDE7ull, 0x42E00465D25A6FD7ull,
                                   0x681C1FF823B4E921ull })
            {
                draw = Interface();
                draw.pixelShader = post;
                Check(Classify(draw) == Kind::None, "a full-screen post/fade shader is untouched");
                Check(RejectReason(draw) == Reject::Unknown, "and is not a refused candidate");
            }
        }
        {
            Draw draw = Interface();
            draw.pixelShader = 0x1234;
            draw.primitive = 2;
            Check(Classify(draw) == Kind::Line, "a line draw after the resolve");
            draw.primitive = 4;
            Check(Classify(draw) == Kind::None, "an unknown triangle draw is counted, not corrected");
        }
        {
            // A depth write is the world's, however late; a depth test is
            // how the match interface pass is issued and refuses nothing.
            Draw draw = Interface();
            draw.depthWrite = true;
            Check(Classify(draw) == Kind::None, "a depth-writing draw is the world's");
            Check(RejectReason(draw) == Reject::DepthWrite, "refused for its depth write");
            draw = Interface();
            draw.depthTest = true;
            draw.depthFunc = 1;
            Check(Classify(draw) == Kind::Sprite, "a depth-testing sprite still classifies");
        }
        {
            // The match pass as the 2026-12-09 run issued it, every
            // pass-level trait at once: a surface taller than the frame
            // (its height is the tallest scissor reach, not the frame's),
            // a full-frame scissor, a depth test and window coordinates.
            // Each trait alone used to refuse the whole match HUD while
            // the same shader corrected 72153 menu draws.
            Draw draw = Interface();
            draw.targetHeight = 2048;
            draw.scissorWidth = 1280;
            draw.scissorHeight = 720;
            draw.depthTest = true;
            draw.depthFunc = 1;
            draw.viewportTransform = false;
            Check(Classify(draw) == Kind::Sprite, "the match interface pass classifies");
            Check(RejectReason(draw) == Reject::None, "and nothing refuses it");
            draw.targetHeight = 4096;
            Check(Classify(draw) == Kind::Sprite, "a 4096-row surface is still the frame's");
        }
        {
            Draw draw = Interface();
            draw.targetWidth = 256;
            draw.targetHeight = 256;
            Check(Classify(draw) == Kind::None, "an off-screen composition is never the interface");
            draw = Interface();
            draw.targetHeight = 512;
            Check(Classify(draw) == Kind::None, "a shorter-than-frame surface is not the frame");
            Check(RejectReason(draw) == Reject::Target, "refused for its target");
            draw = Interface();
            draw.clearRectangle = true;
            Check(Classify(draw) == Kind::None, "a clearing rectangle stays whole");
            draw = Interface();
            draw.colourMask = false;
            Check(Classify(draw) == Kind::None, "a draw writing no colour moves nothing");
        }
        {
            // The scissor is the pass's clip, not the element's extent:
            // the match interface draws under a full-frame scissor, and
            // refusing it refused every element. Full-screen protection
            // is the shader table -- the post/fade pair above -- not this.
            Draw draw = Interface();
            draw.scissorWidth = 1280;
            draw.scissorHeight = 720;
            Check(Classify(draw) == Kind::Sprite, "a full-frame scissor still classifies");
        }
        // The resolve that arms it, and the two same-sized ones that must not.
        Check(IsPreInterfaceResolve(1280, 720, 0, 0, false, false), "the blur copy arms");
        Check(IsPreInterfaceResolve(1280, 640, 0, 0, false, false),
              "a shorter-than-720 guest rectangle still arms");
        Check(IsPreInterfaceResolve(1280, 600, 0, 0, false, false), "600 rows arms");
        Check(!IsPreInterfaceResolve(1280, 599, 0, 0, false, false), "599 rows does not");
        Check(!IsPreInterfaceResolve(1280, 720, 0, 0, true, false), "the scene resolve does not");
        Check(!IsPreInterfaceResolve(1280, 720, 0, 0, false, true), "the front buffer does not");
        Check(!IsPreInterfaceResolve(640, 360, 0, 0, false, false), "a smaller copy does not");
        Check(!IsPreInterfaceResolve(1280, 720, 0, 8, false, false), "an offset copy does not");
    }

    void Rectangles()
    {
        const Correction phone = CorrectionFor(2400.0 / 1080.0, false);
        // The full-frame viewport becomes the centred 16:9 area: 1024 of
        // the 1280 guest pixels, which the presenter stretches to 1920 of
        // the 2400 screen pixels at authored proportions.
        const RectF viewport = ScaleViewport({ 0, 0, 1280, 720 }, phone);
        Check(Near(viewport.x, 128) && Near(viewport.width, 1024) &&
                  Near(viewport.y, 0) && Near(viewport.height, 720),
              "20:9 viewport is the centred 16:9 area");
        // A negative height (the hardware's +Y up) keeps its sign and its
        // centre: y 720, height -720 is the same full frame.
        const Correction tablet = CorrectionFor(4.0 / 3.0, false);
        const RectF flipped = ScaleViewport({ 0, 720, 1280, -720 }, tablet);
        Check(Near(flipped.y, 630) && Near(flipped.height, -540) && Near(flipped.width, 1280),
              "4:3 viewport is centred vertically, sign kept");
        // A tight scissor around the radar (bottom centre) follows it,
        // rounded outward, never empty.
        const RectI scissor = ScaleScissor({ 526, 590, 228, 115 }, phone, 1280, 720);
        Check(scissor.x == 548 && scissor.width == 184 && scissor.y == 590 && scissor.height == 115,
              "the radar's scissor follows it inward");
        // Window coordinates: ndc = 2/1280 * x - 1 corrected by 0.8 about
        // x=640 fixes the centre (ndc 0) and puts the right edge (1280,
        // ndc 1) at ndc 0.8 -- where the scaled viewport puts it.
        const WindowTransform window = ScaleWindowTransform(
            { 2.0f / 1280.0f, -1.0f }, kCentreX, phone.scaleX);
        Check(std::fabs(window.scale * 640 + window.offset) < 1e-6 &&
                  std::fabs(window.scale * 1280 + window.offset - 0.8) < 1e-6 &&
                  std::fabs(window.offset + 0.8) < 1e-6,
              "window transform centres the frame at 0.8");
        // A taller-than-frame surface: ndc = 2/2048 * y - 1, corrected by
        // 0.75 about y=360, whose ndc is not zero there. The centre stays.
        const WindowTransform tall = ScaleWindowTransform(
            { 2.0f / 2048.0f, -1.0f }, kCentreY, tablet.scaleY);
        Check(std::fabs(tall.scale * 360 + tall.offset - (2.0 * 360 / 2048 - 1)) < 1e-6 &&
                  std::fabs(tall.scale * 720 + tall.offset -
                            (0.75 * (2.0 * 720 / 2048 - 1) +
                             0.25 * (2.0 * 360 / 2048 - 1))) < 1e-6,
              "window transform fixes a non-zero centre");
        const RectI whole = ScaleScissor({ 0, 0, 1280, 720 }, tablet, 1280, 720);
        Check(whole.x == 0 && whole.width == 1280 && whole.y == 90 && whole.height == 540,
              "a whole-frame scissor becomes the centred band on a tablet");
    }
}

int main()
{
    Factors();
    Proportions();
    Classification();
    Rectangles();
    std::printf("hud-fit: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
