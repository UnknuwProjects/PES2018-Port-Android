#pragma once
// Renderer work trims whose decision is pure arithmetic, kept apart from the
// Vulkan calls so tests/pass_trim_test.cpp can check them with no device.
//
// Lean pass barriers (PES17_TESTING_LEAN_BARRIERS, the pause panel's Testing
// tab, off by default): a pass ends with a global memory barrier that makes
// its colour/depth writes visible to colour, depth, transfer and shader
// reads, and the next pass begins with another global barrier ordering
// colour/depth/transfer writes before its attachment accesses. When nothing
// at all was recorded between the two -- the common pass switch inside Draw
// -- the second barrier orders nothing the first did not already order: the
// only writes it names that the first does not are transfer writes, and a
// transfer recorded before the ended pass was ordered by that pass's own
// begin barrier, while one recorded after it would have advanced the record
// generation and kept this barrier. The generation counts every recorded
// command, so any intervening resolve, clear, copy, segment or submission
// keeps the barrier. Off, every pass keeps both barriers exactly as before.
//
// The always-on trims beside it need no switch, each being the same work
// stated once instead of twice: a resolve whose source and destination
// formats, offsets and extents are identical is a copy, not a linear blit
// (a same-size linear blit samples each texel centre and returns the texel,
// so the bytes land the same; a format conversion still blits); the culling
// and depth-test dynamic state is re-emitted when the state derived from the
// registers changes, not when an unrelated register bit does; and the
// stencil reference/masks are emitted only for a draw that tests stencil,
// the last emitted values staying the comparison for the next such draw.
//
// Deferred clears (PES17_NO_DEFERRED_CLEAR turns them off): every clear of
// an EDRAM target used to be a transfer clear between two layout barriers,
// and the next pass over the target then LOADed the cleared contents back
// in -- on a tile GPU that is a full-surface write and a full-surface read
// for a surface whose next contents were already known. A clear is now
// remembered instead (PendingClear, one per target image, in
// renderer_targets.cpp) and materialised at the target's next use: as the
// pass's CLEAR load when the pass opens over the whole image, which costs
// neither the transfer nor the load, or as the old transfer clear when the
// next use is a read (a resolve copies the cleared contents out) or a pass
// over part of the image (a CLEAR load clears only the render area, the
// guest clear cleared the whole surface). The proof obligation is that
// nothing reads or writes the target between the clear and its
// materialisation except through those two doors, and in this renderer
// that is the whole list: draws write through BeginRendering, resolves and
// dumps read through BeginReadingColour/BeginReadingDepth, and every other
// clear merges into the pending one aspect by aspect, the later value
// winning for the aspect it names and the earlier surviving for the rest
// (a depth-only clear leaves a pending stencil clear standing, as it left
// the stencil bits standing). A clear of a target the open pass binds ends
// that pass first, as it always did; a clear of any other target leaves
// the open pass running, which is the pass merge the transfer clear used
// to forbid. A new target's clear defers the same way with its layout
// still UNDEFINED, so making a target no longer submits and waits on the
// set-up fence; an undefined layout materialises by transfer, never in a
// pass, so no pass has to name an initial layout it did not before.
//
// Dead twin resolves (PES17_NO_TWIN_REUSE turns them off): reading a
// multisampled target resolves a rectangle into its single-sampled twin.
// When a rectangle inside the filled one is read again and the source
// image has not been written since the twin was filled, the twin already
// holds exactly what the resolve would write, at the same offsets, so the
// resolve -- and the barriers around it -- is left out. A pass opened over
// the target and a clear of it are the only writes its image has (above),
// so one generation per target, bumped at those two doors, names every
// way the source could have changed. It used to be the frame's draw count
// and a global clear epoch: any draw or clear anywhere -- the post chain
// drawing its next small surface between two reads of the scene depth --
// kept a resolve the twin already answered, and a match reused none.
#include <cstdint>

namespace vk::passtrim
{
    // Whether BeginRendering may leave its barrier out: the switch is on and
    // the record generation still stands where the last EndPass barrier left
    // it. `covered` starts at kNothingCovered, which no generation equals
    // until it wraps the whole 64 bits.
    inline constexpr uint64_t kNothingCovered = ~uint64_t{0};
    inline bool SkipBeginBarrier(bool leanBarriers, uint64_t covered, uint64_t generation)
    {
        return leanBarriers && covered != kNothingCovered && covered == generation;
    }

    // Whether a colour resolve may copy instead of blit: one format both
    // sides (no conversion for the blit to do), the guest grid unscaled, and
    // the clamped source and destination rectangles the same offset and size.
    struct ResolveRect
    {
        int32_t srcX = 0, srcY = 0, dstX = 0, dstY = 0;
        int32_t srcWidth = 0, srcHeight = 0, dstWidth = 0, dstHeight = 0;
    };
    inline bool ResolveCanCopy(bool sameFormat, uint32_t gridScaleX, uint32_t gridScaleY,
                               const ResolveRect& rect)
    {
        return sameFormat && gridScaleX == 1 && gridScaleY == 1 &&
               rect.srcX == rect.dstX && rect.srcY == rect.dstY &&
               rect.srcWidth == rect.dstWidth && rect.srcHeight == rect.dstHeight &&
               rect.srcWidth > 0 && rect.srcHeight > 0;
    }

    // Whether the stencil reference/masks need emitting for this draw: only a
    // draw that tests stencil reads them, and only when they differ from the
    // last values actually emitted (`valid` false before the first).
    inline bool StencilEmitNeeded(bool stencilTest, bool valid, const uint32_t bound[2],
                                  const uint32_t wanted[2])
    {
        return stencilTest &&
               (!valid || bound[0] != wanted[0] || bound[1] != wanted[1]);
    }

    // A clear remembered instead of recorded, per target image. A colour
    // image only ever carries `colour`, a depth image `depth` and/or
    // `stencil`; the aspects are kept apart so a later clear naming one of
    // them leaves the others standing. `undefinedLayout` is a new target
    // whose image has never left UNDEFINED: its clear is the one that used
    // to be submitted and waited on at creation.
    struct PendingClear
    {
        bool colour = false, depth = false, stencil = false;
        float colourValue[4] = {};
        float depthValue = 0.0f;
        uint32_t stencilValue = 0;
        bool undefinedLayout = false;

        bool Any() const { return colour || depth || stencil; }
    };

    inline void DeferColourClear(PendingClear& pending, const float value[4])
    {
        pending.colour = true;
        for (int i = 0; i < 4; i++) pending.colourValue[i] = value[i];
    }

    // `stencil` false is the clear that leaves the stencil bits alone: a
    // pending stencil clear from before it survives, exactly as the bits
    // would have.
    inline void DeferDepthClear(PendingClear& pending, float depth, bool stencil,
                                uint32_t stencilValue)
    {
        pending.depth = true;
        pending.depthValue = depth;
        if (stencil)
        {
            pending.stencil = true;
            pending.stencilValue = stencilValue;
        }
    }

    inline void DeferStencilClear(PendingClear& pending, uint32_t stencilValue)
    {
        pending.stencil = true;
        pending.stencilValue = stencilValue;
    }

    // How a pending clear lands at the target's next use. In a pass it is
    // the CLEAR load, which clears the render area only, so the pass has
    // to open over the whole image; a read, a partial pass and an
    // undefined layout all take the transfer clear the renderer always
    // recorded, barriers and all.
    enum class ClearUse { PassWholeImage, PassPartialImage, Read };
    enum class ClearAction { None, InPass, Transfer };
    inline ClearAction DecideClear(const PendingClear& pending, ClearUse use)
    {
        if (!pending.Any()) return ClearAction::None;
        if (use == ClearUse::PassWholeImage && !pending.undefinedLayout)
            return ClearAction::InPass;
        return ClearAction::Transfer;
    }

    // The clear has landed, in a pass or by transfer: nothing is pending
    // and the image stands in its attachment layout.
    inline void ConsumeClear(PendingClear& pending) { pending = PendingClear{}; }

    // Whether a clear may leave the open pass running: it may when the
    // pass binds neither of the images being cleared. Bound, the pass has
    // already LOADed the contents the clear replaces, so it ends first --
    // the one case the old transfer clear also ended it for. `passOpen`
    // false is no pass to keep, which is not a merge either.
    inline bool KeepPassOpen(bool passOpen, bool colourBound, bool depthBound)
    {
        return passOpen && !colourBound && !depthBound;
    }

    // Whether the single-sampled twin already holds the rectangle a read
    // asks for: the rectangle lies inside the one it was filled with (the
    // texels stand at the same offsets either way), and the source
    // target's write generation still stands where the fill left it.
    struct TwinFill
    {
        bool valid = false;
        int32_t x = 0, y = 0;
        uint32_t width = 0, height = 0;
        uint64_t writes = 0;  // the target's write generation at the fill
    };
    inline bool TwinReusable(const TwinFill& fill, int32_t x, int32_t y, uint32_t width,
                             uint32_t height, uint64_t writes)
    {
        return fill.valid && fill.writes == writes && width && height &&
               x >= fill.x && y >= fill.y &&
               int64_t(x) + width <= int64_t(fill.x) + fill.width &&
               int64_t(y) + height <= int64_t(fill.y) + fill.height;
    }
}
