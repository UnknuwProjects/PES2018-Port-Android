// The renderer work trims' decisions (runtime/gpu/vulkan/pass_trim.h): the
// lean-barrier generation rule, when a resolve may copy instead of blit, when
// the stencil state needs emitting, and the deferred-clear / dead-twin
// economy. Header-only arithmetic, plus a contents model below that runs one
// event stream through the old immediate-clear policy and the new deferred
// one and checks the picture -- and the work counts -- against each other.
#include "gpu/vulkan/pass_trim.h"

#include <chrono>
#include <cstdio>
#include <cstdint>
#include <random>
#include <vector>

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

    // Deferred clears: aspects merge, the later value wins for the aspect
    // it names, and a depth-only clear leaves a pending stencil standing.
    {
        PendingClear pending;
        Check(DecideClear(pending, ClearUse::PassWholeImage) == ClearAction::None,
              "nothing pending, nothing to land");
        DeferStencilClear(pending, 7);
        DeferDepthClear(pending, 1.0f, false, 0);
        Check(pending.depth && pending.stencil && pending.stencilValue == 7,
              "a depth-only clear keeps the pending stencil");
        DeferDepthClear(pending, 0.0f, true, 3);
        Check(pending.depthValue == 0.0f && pending.stencilValue == 3,
              "the later clear wins for the aspects it names");
        Check(DecideClear(pending, ClearUse::PassWholeImage) == ClearAction::InPass,
              "a whole-image pass takes the CLEAR load");
        Check(DecideClear(pending, ClearUse::PassPartialImage) == ClearAction::Transfer,
              "a partial pass cannot: CLEAR clears the render area only");
        Check(DecideClear(pending, ClearUse::Read) == ClearAction::Transfer,
              "a read materialises by transfer");
        pending.undefinedLayout = true;
        Check(DecideClear(pending, ClearUse::PassWholeImage) == ClearAction::Transfer,
              "a new target's undefined layout materialises by transfer");
        ConsumeClear(pending);
        Check(!pending.Any() && !pending.undefinedLayout, "consumed is empty");
        const float rgba[4] = { 0.1f, 0.2f, 0.3f, 1.0f };
        DeferColourClear(pending, rgba);
        Check(pending.colour && pending.colourValue[2] == 0.3f, "a colour clear defers");
    }

    // Pass merge across a clear: only a pass binding neither cleared image
    // stays open.
    Check(KeepPassOpen(true, false, false), "an unrelated clear keeps the pass");
    Check(!KeepPassOpen(true, true, false), "clearing the bound colour ends it");
    Check(!KeepPassOpen(true, false, true), "clearing the bound depth ends it");
    Check(!KeepPassOpen(false, false, false), "no pass open is not a merge");

    // Dead twin resolves: a rectangle inside the filled one, and the
    // source target's own write generation unmoved. Work on other
    // targets does not move it, which is the whole point: the old rule
    // compared the frame's draw count and a global clear epoch, so the
    // post chain drawing between two reads of one surface kept every
    // resolve and a match reused none.
    {
        TwinFill fill;
        fill.valid = true; fill.x = 0; fill.y = 0; fill.width = 1280; fill.height = 720;
        fill.writes = 9;
        Check(TwinReusable(fill, 0, 0, 1280, 720, 9), "an untouched twin is reused");
        Check(TwinReusable(fill, 0, 0, 640, 360, 9), "a contained rectangle is reused");
        Check(TwinReusable(fill, 640, 360, 640, 360, 9), "a contained corner is reused");
        Check(!TwinReusable(fill, 641, 360, 640, 360, 9), "a rectangle past the fill resolves");
        Check(!TwinReusable(fill, 0, 0, 1280, 721, 9), "a taller rectangle resolves");
        Check(!TwinReusable(fill, -1, 0, 640, 360, 9), "a rectangle before the fill resolves");
        Check(!TwinReusable(fill, 0, 0, 0, 360, 9), "an empty rectangle resolves");
        Check(!TwinReusable(fill, 0, 0, 1280, 720, 10), "a write to the source resolves");
        fill.valid = false;
        Check(!TwinReusable(fill, 0, 0, 1280, 720, 9), "a fresh twin resolves");
        // A fill away from the origin contains only what it covers.
        fill = TwinFill{ true, 256, 128, 512, 256, 3 };
        Check(TwinReusable(fill, 256, 128, 512, 256, 3), "an offset fill is reused whole");
        Check(TwinReusable(fill, 512, 256, 256, 128, 3), "an offset fill's corner is reused");
        Check(!TwinReusable(fill, 0, 0, 512, 256, 3), "outside an offset fill resolves");
    }

    // The contents model. Four targets -- two colour, two depth -- each
    // aspect holding one tag for the whole image. One event stream runs
    // through the old policy (every clear a transfer at once, every pass
    // LOAD, every read a twin resolve, a clear always ends the pass) and
    // the new one (the decisions above, wired as renderer_targets.cpp
    // wires them). Every read must observe the same tags under both, the
    // final contents must agree once pending clears land, and the work
    // counts are the counterfactual: same stream, old against new.
    struct Model
    {
        explicit Model(bool defer) : deferred(defer) {}
        bool deferred;
        // Tags: colour[2], depth[2], stencil[2].
        int colour[2] = { -1, -1 }, depth[2] = { -1, -1 }, stencil[2] = { -1, -1 };
        PendingClear pendingColour[2], pendingDepth[2];
        TwinFill twin[4];               // colour0, colour1, depth0, depth1
        uint64_t twinClears[4] = {};    // the old rule's global epoch at the fill
        uint64_t writes[4] = {};        // per-target generations, as wired now
        int openColour = -1, openDepth = -1;
        uint64_t draws = 0, clears = 0;
        // Work counts.
        uint64_t transferClears = 0, clearBarriers = 0, loads = 0, clearLoads = 0;
        uint64_t twinResolves = 0, twinReused = 0, passes = 0, passEnds = 0;

        void EndPass()
        {
            if (openColour >= 0 || openDepth >= 0) passEnds++;
            openColour = openDepth = -1;
        }
        // A pending clear lands by transfer: the old clear, barriers and all.
        void MaterialiseColour(int t)
        {
            PendingClear& p = pendingColour[t];
            if (!p.Any()) return;
            colour[t] = int(p.colourValue[0]);
            transferClears++; clearBarriers += 2;
            ConsumeClear(p);
        }
        void MaterialiseDepth(int t)
        {
            PendingClear& p = pendingDepth[t];
            if (!p.Any()) return;
            if (p.depth) depth[t] = int(p.depthValue);
            if (p.stencil) stencil[t] = int(p.stencilValue);
            transferClears++; clearBarriers += 2;
            ConsumeClear(p);
        }
        void ClearColour(int t, int tag)
        {
            clears++; writes[t]++;
            if (!deferred)
            {
                EndPass();
                colour[t] = tag; transferClears++; clearBarriers += 2;
                return;
            }
            if (!KeepPassOpen(openColour >= 0 || openDepth >= 0, openColour == t, false))
                EndPass();
            const float value[4] = { float(tag), 0, 0, 1 };
            DeferColourClear(pendingColour[t], value);
        }
        void ClearDepth(int t, int tag, bool withStencil, int stencilTag)
        {
            clears++; writes[2 + t]++;
            if (!deferred)
            {
                EndPass();
                depth[t] = tag;
                if (withStencil) stencil[t] = stencilTag;
                transferClears++; clearBarriers += 2;
                return;
            }
            if (!KeepPassOpen(openColour >= 0 || openDepth >= 0, false, openDepth == t))
                EndPass();
            DeferDepthClear(pendingDepth[t], float(tag), withStencil, uint32_t(stencilTag));
        }
        void ClearStencil(int t, int tag)
        {
            clears++; writes[2 + t]++;
            if (!deferred)
            {
                EndPass();
                stencil[t] = tag; transferClears++; clearBarriers += 2;
                return;
            }
            if (!KeepPassOpen(openColour >= 0 || openDepth >= 0, false, openDepth == t))
                EndPass();
            DeferStencilClear(pendingDepth[t], uint32_t(tag));
        }
        // A pass over colour c and depth d (either -1 for none), whole or
        // partial, then one draw writing `tag` into both.
        void Draw(int c, int d, int tag, bool partial)
        {
            if (c != openColour || d != openDepth)
            {
                EndPass();
                passes++;
                const ClearUse use = partial ? ClearUse::PassPartialImage
                                             : ClearUse::PassWholeImage;
                if (c >= 0)
                {
                    if (deferred && DecideClear(pendingColour[c], use) == ClearAction::InPass)
                    {
                        colour[c] = int(pendingColour[c].colourValue[0]);
                        ConsumeClear(pendingColour[c]);
                        clearLoads++;
                    }
                    else { MaterialiseColour(c); loads++; }
                }
                if (d >= 0)
                {
                    if (deferred && DecideClear(pendingDepth[d], use) == ClearAction::InPass)
                    {
                        if (pendingDepth[d].depth) depth[d] = int(pendingDepth[d].depthValue);
                        else loads++;
                        if (pendingDepth[d].stencil) stencil[d] = int(pendingDepth[d].stencilValue);
                        else loads++;
                        ConsumeClear(pendingDepth[d]);
                        clearLoads++;
                    }
                    else { MaterialiseDepth(d); loads += 2; }
                }
                openColour = c; openDepth = d;
            }
            if (c >= 0) { colour[c] = tag; writes[c]++; }
            if (d >= 0) { depth[d] = tag; stencil[d] = tag; writes[2 + d]++; }
            draws++;
        }
        // A resolve reading colour c (0/1) or depth d (2/3 in twin terms)
        // at a rectangle; returns the tags observed.
        int ReadColour(int t, uint32_t w, uint32_t h)
        {
            EndPass();
            MaterialiseColour(t);
            if (deferred ? TwinReusable(twin[t], 0, 0, w, h, writes[t])
                         : (twin[t].valid && twin[t].width == w && twin[t].height == h &&
                            twin[t].writes == draws && twinClears[t] == clears))
                twinReused++;
            else
            {
                twinResolves++;
                twin[t] = TwinFill{ true, 0, 0, w, h, deferred ? writes[t] : draws };
                twinClears[t] = clears;
            }
            return colour[t];
        }
        int ReadDepth(int t, uint32_t w, uint32_t h)
        {
            EndPass();
            MaterialiseDepth(t);
            if (deferred ? TwinReusable(twin[2 + t], 0, 0, w, h, writes[2 + t])
                         : (twin[2 + t].valid && twin[2 + t].width == w &&
                            twin[2 + t].height == h && twin[2 + t].writes == draws &&
                            twinClears[2 + t] == clears))
                twinReused++;
            else
            {
                twinResolves++;
                twin[2 + t] = TwinFill{ true, 0, 0, w, h, deferred ? writes[2 + t] : draws };
                twinClears[2 + t] = clears;
            }
            return depth[t] * 1000 + stencil[t];
        }
        void Flush()
        {
            EndPass();
            for (int t = 0; t < 2; t++) { MaterialiseColour(t); MaterialiseDepth(t); }
        }
    };

    // A match-shaped frame, sixty of them: shadow pass and its depth
    // resolve, the world cleared and drawn, a depth resolve for soft
    // particles read twice with nothing between, more world, a crowd
    // stencil mark, interface over the top, the frame resolve and the
    // clear after it. Counts are this model's, not a device's.
    {
        Model old{ false }, fresh{ true };
        auto both = [&](auto&& event) { event(old); event(fresh); };
        for (int frame = 0; frame < 60; frame++)
        {
            const int tag = 100 + frame;
            both([&](Model& m) { m.ClearDepth(1, 1, true, 0); });        // shadow depth
            both([&](Model& m) { m.Draw(1, 1, tag, false); });           // shadow pass
            both([&](Model& m) { m.ReadDepth(1, 1024, 1024); });         // shadow resolve
            both([&](Model& m) { m.ClearDepth(0, 1, false, 0); });       // world depth, stencil kept
            for (int i = 0; i < 8; i++)
                both([&](Model& m) { m.Draw(0, 0, tag + i, false); });   // world
            both([&](Model& m) { m.ReadDepth(0, 1280, 720); });          // soft-particle depth
            both([&](Model& m) { m.ReadDepth(0, 1280, 720); });          // read again, untouched
            both([&](Model& m) { m.Draw(1, 1, tag + 15, false); });      // post chain, other targets
            both([&](Model& m) { m.ReadDepth(0, 1280, 720); });          // scene depth again: twin holds it
            both([&](Model& m) { m.ReadDepth(0, 640, 360); });           // and a rectangle inside the fill
            for (int i = 0; i < 6; i++)
                both([&](Model& m) { m.Draw(0, 0, tag + 20 + i, false); });
            both([&](Model& m) { m.ClearStencil(1, 0); });               // aliased stencil clear
            both([&](Model& m) { m.Draw(0, 0, tag + 30, false); });      // crowd over world
            both([&](Model& m) { m.Draw(1, 1, tag + 40, true); });       // interface, partial
            both([&](Model& m) { m.ReadColour(0, 1280, 720); });         // frame resolve
            both([&](Model& m) { m.ClearColour(0, 0); });                // clear after resolve
            both([&](Model& m) { m.ClearDepth(0, 0, true, 0); });
        }
        old.Flush(); fresh.Flush();
        Check(old.colour[0] == fresh.colour[0] && old.depth[0] == fresh.depth[0] &&
              old.stencil[0] == fresh.stencil[0] && old.colour[1] == fresh.colour[1] &&
              old.depth[1] == fresh.depth[1] && old.stencil[1] == fresh.stencil[1],
              "the match-shaped stream ends with the same contents");
        std::printf("model, 60 frames: transfer clears %llu -> %llu, clear barriers "
                    "%llu -> %llu, attachment LOADs %llu -> %llu (CLEAR loads %llu), "
                    "twin resolves %llu -> %llu (reused %llu), passes %llu -> %llu\n",
                    (unsigned long long)old.transferClears,
                    (unsigned long long)fresh.transferClears,
                    (unsigned long long)old.clearBarriers,
                    (unsigned long long)fresh.clearBarriers,
                    (unsigned long long)old.loads, (unsigned long long)fresh.loads,
                    (unsigned long long)fresh.clearLoads,
                    (unsigned long long)old.twinResolves,
                    (unsigned long long)fresh.twinResolves,
                    (unsigned long long)fresh.twinReused,
                    (unsigned long long)old.passes, (unsigned long long)fresh.passes);
        Check(fresh.transferClears < old.transferClears, "fewer transfer clears");
        Check(fresh.loads < old.loads, "fewer attachment LOADs");
        Check(fresh.twinResolves < old.twinResolves, "fewer twin resolves");
        Check(fresh.passes <= old.passes, "no more passes");
    }

    // Random streams: every read observes the same tags under both
    // policies, whatever order clears, draws and reads arrive in.
    {
        std::mt19937 rng(20261218);
        for (int trial = 0; trial < 200; trial++)
        {
            Model old{ false }, fresh{ true };
            bool same = true;
            for (int step = 0; step < 300 && same; step++)
            {
                const int kind = int(rng() % 6);
                const int t = int(rng() % 2);
                const int tag = int(rng() % 50);
                switch (kind)
                {
                case 0: old.ClearColour(t, tag); fresh.ClearColour(t, tag); break;
                case 1:
                {
                    const bool withStencil = rng() % 2;
                    old.ClearDepth(t, tag, withStencil, tag + 1);
                    fresh.ClearDepth(t, tag, withStencil, tag + 1);
                    break;
                }
                case 2: old.ClearStencil(t, tag); fresh.ClearStencil(t, tag); break;
                case 3:
                {
                    const int c = int(rng() % 3) - 1, d = int(rng() % 3) - 1;
                    const bool partial = rng() % 3 == 0;
                    old.Draw(c, d, tag, partial);
                    fresh.Draw(c, d, tag, partial);
                    break;
                }
                case 4:
                {
                    const uint32_t w = 160u << (rng() % 3), h = 90u << (rng() % 3);
                    same = old.ReadColour(t, w, h) == fresh.ReadColour(t, w, h);
                    break;
                }
                default:
                {
                    const uint32_t w = 160u << (rng() % 3), h = 90u << (rng() % 3);
                    same = old.ReadDepth(t, w, h) == fresh.ReadDepth(t, w, h);
                    break;
                }
                }
            }
            old.Flush(); fresh.Flush();
            same = same && old.colour[0] == fresh.colour[0] &&
                   old.colour[1] == fresh.colour[1] && old.depth[0] == fresh.depth[0] &&
                   old.depth[1] == fresh.depth[1] && old.stencil[0] == fresh.stencil[0] &&
                   old.stencil[1] == fresh.stencil[1];
            if (!same)
            {
                Check(false, "a random stream diverged between policies");
                break;
            }
        }
    }

    // The decisions' own cost, for scale: a frame makes a few dozen of
    // them against hundreds of draws, so anything under a microsecond
    // each is noise. Printed, not asserted -- a loaded host says nothing.
    {
        PendingClear pending;
        TwinFill fill{ true, 0, 0, 1280, 720, 9 };
        volatile int sink = 0;
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < 1000000; i++)
        {
            DeferDepthClear(pending, 1.0f, false, 0);
            sink += int(DecideClear(pending, ClearUse::PassWholeImage));
            sink += TwinReusable(fill, 0, 0, 1280, 720, 9) ? 1 : 0;
            ConsumeClear(pending);
        }
        const double ns = std::chrono::duration<double, std::nano>(
                              std::chrono::steady_clock::now() - start).count() / 1e6;
        std::printf("decision cost: %.1f ns per defer+decide+reuse+consume (sink %d)\n",
                    ns, int(sink));
    }

    if (failures) std::printf("%d check(s) failed\n", failures);
    else std::printf("pass trim: all checks passed\n");
    return failures ? 1 : 0;
}
