// The renderer work trims' decisions (runtime/gpu/vulkan/pass_trim.h): the
// lean-barrier generation rule, when a resolve may copy instead of blit, and
// when the stencil state needs emitting. Header-only arithmetic.
#include "gpu/vulkan/pass_trim.h"

#include <cstdio>

namespace
{
    int failures = 0;
    void Check(bool ok, const char* what)
    {
        if (!ok)
        {
            std::printf("FAIL: %s\n", what);
            failures++;
        }
    }
}

int main()
{
    using namespace vk::passtrim;

    // Lean barriers: off never skips; on skips only at the covered
    // generation, and nothing is covered before the first EndPass.
    Check(!SkipBeginBarrier(false, 7, 7), "switch off keeps the barrier");
    Check(SkipBeginBarrier(true, 7, 7), "nothing recorded since EndPass skips");
    Check(!SkipBeginBarrier(true, 7, 8), "one recorded command keeps the barrier");
    Check(!SkipBeginBarrier(true, 7, 6), "an older generation keeps the barrier");
    Check(!SkipBeginBarrier(true, kNothingCovered, 0), "no EndPass yet keeps the barrier");
    Check(!SkipBeginBarrier(true, kNothingCovered, kNothingCovered),
          "the sentinel itself is not covered");

    // A simulated frame of pass switches: EndPass covers the generation it
    // leaves, a direct switch skips, a resolve between passes keeps it.
    {
        uint64_t generation = 0, covered = kNothingCovered;
        int skipped = 0, kept = 0;
        for (int pass = 0; pass < 22; pass++)
        {
            if (SkipBeginBarrier(true, covered, generation)) skipped++;
            else kept++;
            generation++;            // the pass's draws
            generation++;            // EndPass records its barrier
            covered = generation;    // and covers what it left
            if (pass % 4 == 3) generation += 3;  // a resolve between passes
        }
        Check(skipped == 16 && kept == 6, "direct switches skip, resolves keep");
    }

    // Resolve copy: identical format/rect/grid copies; any difference blits.
    const ResolveRect same{ 0, 0, 0, 0, 1280, 720, 1280, 720 };
    Check(ResolveCanCopy(true, 1, 1, same), "identical resolve copies");
    Check(!ResolveCanCopy(false, 1, 1, same), "a format conversion blits");
    Check(!ResolveCanCopy(true, 2, 1, same), "a scaled grid blits");
    Check(!ResolveCanCopy(true, 1, 2, same), "a scaled grid blits (y)");
    ResolveRect moved = same; moved.dstY = 8;
    Check(!ResolveCanCopy(true, 1, 1, moved), "a moved destination blits");
    ResolveRect clamped = same; clamped.srcWidth = 1024;
    Check(!ResolveCanCopy(true, 1, 1, clamped), "a clamped source blits");
    ResolveRect empty = same; empty.srcWidth = empty.dstWidth = 0;
    Check(!ResolveCanCopy(true, 1, 1, empty), "an empty resolve does not copy");
    const ResolveRect offset{ 256, 128, 256, 128, 512, 256, 512, 256 };
    Check(ResolveCanCopy(true, 1, 1, offset), "an offset identical resolve copies");

    // Stencil state: emitted only for a testing draw whose values differ
    // from the last emitted ones; a run of non-testing draws in between
    // changes nothing, so the next testing draw compares against them.
    const uint32_t a[2] = { 0xFF0101, 0xFF0101 }, b[2] = { 0xFF0202, 0xFF0202 };
    Check(StencilEmitNeeded(true, false, a, a), "first testing draw emits");
    Check(!StencilEmitNeeded(true, true, a, a), "unchanged values do not emit");
    Check(StencilEmitNeeded(true, true, a, b), "changed values emit");
    Check(!StencilEmitNeeded(false, false, a, b), "a non-testing draw never emits");
    Check(!StencilEmitNeeded(false, true, a, b), "a non-testing draw never emits (valid)");

    if (failures) std::printf("%d check(s) failed\n", failures);
    else std::printf("pass trim: all checks passed\n");
    return failures ? 1 : 0;
}
