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
}
