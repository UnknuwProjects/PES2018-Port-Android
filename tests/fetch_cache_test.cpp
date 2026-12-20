#include "gpu/registers.h"
#include "gpu/vulkan/fetch_cache.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

static int failures = 0;
static void Check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL: %s\n", what); failures++; }
}

int main()
{
    using namespace vk::renderer::detail::fetchcache;
    const std::vector<Range> tracked{{0x10000, 8192, 7}, {0x20000, 4096, 9}};

    // The old key-only rule reused this block after the title rewrote its
    // dynamic vertex buffer: same fetch registers, same vertex window,
    // stale arena copy. That is the counterfactual this fix removes.
    Check(Decide(true, tracked, [](const Range&) { return false; }) ==
              Verdict::Written,
          "a rewritten vertex range refuses fetch-block reuse");
    Check(Decide(true, tracked, [](const Range&) { return true; }) ==
              Verdict::Reuse,
          "unwritten tracked ranges may reuse the fetch block");
    Check(Decide(false, tracked, [](const Range&) { return true; }) ==
              Verdict::KeyChanged,
          "a changed fetch key never reuses");
    const std::vector<Range> untracked{{0x10000, 1024, 0, 0}};
    const std::vector<Range> signedSmall{{0x10000, 1024, 0, 12345}};
    Check(Decide(true, signedSmall, [](const Range&) { return false; }) ==
              Verdict::Written,
          "a changed small range refuses reuse by signature");
    Check(Decide(true, untracked, [](const Range&) { return true; }) ==
              Verdict::Untracked,
          "an untracked range never reuses");
    Check(Decide(true, {}, [](const Range&) { return false; }) ==
              Verdict::Reuse,
          "a fetch block naming no vertex data may reuse");
    const std::vector<Range> shadow{{0x30000, 8192, 0, 0, true}};
    Check(Decide(true, shadow, [](const Range& r) { return r.shadow; }) ==
              Verdict::Reuse,
          "a shadow range may reuse once the watch refreshes it");
    Check(Decide(true, shadow, [](const Range&) { return false; }) ==
              Verdict::Written,
          "a shadow range the watch cannot refresh refuses reuse");

    // The signature covers every word: flipping any one of them, in
    // any lane or the tail, changes it.
    uint32_t words[37];
    for (uint32_t i = 0; i < 37; i++) words[i] = 0x1234567u * (i + 1);
    const uint64_t signature = Signature(words, 37);
    Check(signature != 0, "signature is never the untracked zero");
    for (uint32_t i = 0; i < 37; i++)
    {
        words[i] ^= 1;
        Check(Signature(words, 37) != signature,
              "a rewritten word changes the signature");
        words[i] ^= 1;
    }
    Check(Signature(words, 37) == signature,
          "unchanged words keep the signature");

    // ---- the reserved layout ---------------------------------------------
    {
        const Layout big = MakeLayout(256, 170u << 20);
        Check(big.windows == 256 && big.windowStride == 4096 &&
                  big.bools == 4194560 && big.loops == 4196608 &&
                  big.fetches == 4198656 && big.fetchStride == 1536 &&
                  big.vertex == 4653056 && big.vertexBytes == (8u << 20) &&
                  big.reserve == 4653056 + (8u << 20),
              "layout on a large slot: frame-sized rings then an 8 MB "
              "vertex store");
        const Layout mid = MakeLayout(256, 64u << 20);
        Check(mid.vertexBytes == (4u << 20), "vertex store scales with the slot");
        const Layout small = MakeLayout(256, 32u << 20);
        Check(small.vertexBytes == 0 && small.reserve == 4653056,
              "a small slot keeps the constant rings only");
        const Layout tiny = MakeLayout(256, 512u << 10);
        Check(tiny.reserve == 0, "a tiny slot gets no reserve at all");
        const Layout coarse = MakeLayout(1024, 170u << 20);
        Check(coarse.boolStride == 1024 && coarse.fetchStride == 2048 &&
                  coarse.vertex == 4784128,
              "ring places stride to the uniform alignment");
    }

    // ---- ring pinning ------------------------------------------------------
    {
        ConstantRing<kWindowPlaces> ring;
        uint64_t tick = 0;
        for (uint32_t i = 0; i < kWindowPlaces; i++)
            Check(ring.Claim(i, 100 + i, 256, 1, ++tick) >= 0,
                  "ring fills");
        // Every place is pinned by submission 1: a new window must copy
        // transiently rather than overwrite a live draw's constants.
        Check(ring.Claim(9999, 999, 256, 1, ++tick) == -1,
              "a fully pinned ring refuses to claim");
        Check(ring.Find(3, 103, 256, 1, ++tick) >= 0, "ring hit by stamp");
        Check(ring.Find(3, 104, 256, 1, ++tick) == -1,
              "a moved stamp misses");
        Check(ring.Find(3, 103, 257, 1, ++tick) == -1,
              "a copy holding fewer vec4 than asked misses");
        // Next visit to the slot: places are claimable again, LRU first
        // (place 0 was touched least recently).
        Check(ring.Claim(9999, 999, 256, 2, ++tick) == 0,
              "an unpinned ring evicts least recently used");
    }

    // ---- exact stamps, against the old block stamp -------------------------
    //
    // The old model, transcribed: a 64-dword block stamp that moved on every
    // write, equal value or not, and a fetch stamp over the whole file. The
    // stream is a match draw's shape: the title bulk-rewrites the pixel
    // window and the fetch file with the values they already hold, changes
    // the texture address and a constant just past the vec4 the program
    // reads, and leaves the vertex fetch and the texture bias alone.
    {
        struct OldStamps
        {
            uint64_t block[(gpu::kRegisterCount >> 6) + 1]{};
            uint64_t writes = 0;
            void Write(uint32_t index) { block[index >> 6] = ++writes; }
            uint64_t StampOf(uint32_t first, uint32_t count) const
            {
                uint64_t newest = 0;
                for (uint32_t b = first >> 6;
                     b <= (first + count - 1) >> 6; b++)
                    if (block[b] > newest) newest = block[b];
                return newest;
            }
        };
        static gpu::RegisterFile r;
        OldStamps old;
        const auto write = [&](uint32_t index, uint32_t value) {
            r.Write(index, value);
            old.Write(index);
        };
        const uint32_t psFirst = gpu::kConstantBaseAlu + 256 * 4;
        constexpr uint32_t kPsDwords = 60 * 4;   // the vec4 the program reads
        const uint32_t subs[3] = {1u << 1, 0, 0};        // group 1, sub 0
        constexpr uint32_t kTextureMask = 1u << 0;       // slot 0 sampled
        const auto fetchStamp = [&] {
            return FetchStamp(subs, kTextureMask, [](uint32_t at) {
                return r.StampOf(gpu::kConstantBaseFetch + at, 1);
            });
        };
        for (uint32_t i = 0; i < kPsDwords; i++) write(psFirst + i, 0x3F800000u + i);
        write(gpu::kConstantBaseFetch + 6, 0x20003);     // vertex address
        write(gpu::kConstantBaseFetch + 7, 0x1000);      // vertex extent
        write(gpu::kConstantBaseFetch + 3, 0);           // exponent adjust
        write(gpu::kConstantBaseFetch + 4, 0);           // LOD bias

        uint64_t oldPs = 0, newPs = 0, oldFetch = 0, newFetch = 0;
        uint32_t oldPsHits = 0, newPsHits = 0, oldFetchHits = 0, newFetchHits = 0;
        constexpr uint32_t kDraws = 100;
        for (uint32_t draw = 0; draw < kDraws; draw++)
        {
            for (uint32_t i = 0; i < kPsDwords; i++)
                write(psFirst + i, 0x3F800000u + i);     // same values again
            write(psFirst + kPsDwords + 8, draw + 1);    // past the read vec4
            write(gpu::kConstantBaseFetch + 6, 0x20003);
            write(gpu::kConstantBaseFetch + 7, 0x1000);
            write(gpu::kConstantBaseFetch + 3, 0);
            write(gpu::kConstantBaseFetch + 4, 0);
            write(gpu::kConstantBaseFetch + 0, 0x10003 + draw * 0x1000);
            const uint64_t psOld = old.StampOf(psFirst, kPsDwords);
            const uint64_t psNew = r.StampOf(psFirst, kPsDwords);
            const uint64_t fetchOld =
                old.StampOf(gpu::kConstantBaseFetch, 32 * 6);
            const uint64_t fetchNew = fetchStamp();
            if (draw && psOld == oldPs) oldPsHits++;
            if (draw && psNew == newPs) newPsHits++;
            if (draw && fetchOld == oldFetch) oldFetchHits++;
            if (draw && fetchNew == newFetch) newFetchHits++;
            oldPs = psOld; newPs = psNew; oldFetch = fetchOld; newFetch = fetchNew;
        }
        std::printf("stamp counterfactual over %u draws: pixel window hits "
                    "old %u new %u; fetch block hits old %u new %u\n",
                    kDraws, oldPsHits, newPsHits, oldFetchHits, newFetchHits);
        Check(oldPsHits == 0 && newPsHits == kDraws - 1,
              "equal rewrites and a write past the read vec4 miss only "
              "under the old block stamp");
        Check(oldFetchHits == 0 && newFetchHits == kDraws - 1,
              "a new texture address rebuilds only under the whole-file "
              "fetch stamp");
        // And the new stamps still move for everything the block holds.
        const uint64_t psBefore = r.StampOf(psFirst, kPsDwords);
        r.Write(psFirst + 4, 0x3F800000u + 4);
        Check(r.StampOf(psFirst, kPsDwords) == psBefore,
              "an equal rewrite leaves the window stamp");
        r.Write(psFirst + 4, 0x40000000u);
        Check(r.StampOf(psFirst, kPsDwords) != psBefore,
              "a changed constant moves the window stamp");
        const uint64_t fetchBefore = fetchStamp();
        r.Write(gpu::kConstantBaseFetch + 5 * 6, 0x30003);   // unused group
        Check(fetchStamp() == fetchBefore,
              "an unused fetch group leaves the fetch stamp");
        r.Write(gpu::kConstantBaseFetch + 4, 32);            // LOD bias
        Check(fetchStamp() != fetchBefore,
              "a changed LOD bias moves the fetch stamp");
        const uint64_t fetchBias = fetchStamp();
        r.Write(gpu::kConstantBaseFetch + 7, 0x2000);        // vertex extent
        Check(fetchStamp() != fetchBias,
              "a changed vertex fetch moves the fetch stamp");

        // StampOf is the exact maximum over its range, edges included.
        static gpu::RegisterFile s;
        static uint32_t trackedValue[gpu::kRegisterCount];
        static uint64_t trackedStamp[gpu::kRegisterCount];
        uint64_t counter = 0;
        uint32_t lcg = 0x12345678u;
        const auto next = [&] { return lcg = lcg * 1664525u + 1013904223u; };
        for (uint32_t i = 0; i < 5000; i++)
        {
            const uint32_t index = 0x4000 + next() % 0x900;
            const uint32_t value = i % 7 == 0 ? trackedValue[index] : next();
            s.Write(index, value);
            if (value != trackedValue[index])
            {
                trackedValue[index] = value;
                trackedStamp[index] = ++counter;
            }
        }
        bool exact = s.writes == counter && s.StampOf(0x4000, 0) == 0 &&
                     s.StampOf(gpu::kRegisterCount, 4) == 0;
        for (uint32_t i = 0; i < 500 && exact; i++)
        {
            const uint32_t first = 0x3F00 + next() % 0xA00;
            const uint32_t count = next() % 0x500;
            uint64_t want = 0;
            for (uint32_t at = first;
                 at < first + count && at < gpu::kRegisterCount; at++)
                if (trackedStamp[at] > want) want = trackedStamp[at];
            exact = s.StampOf(first, count) == want;
        }
        Check(exact, "StampOf is exact over partial blocks and edges");
        s.Reset();
        Check(s.StampOf(0x4000, 0x900) == 0 && s.writes == 0,
              "reset clears the stamps");
    }

    // ---- fetch shape --------------------------------------------------------
    {
        const uint32_t subs[3] = {(1u << 1) | (1u << 4), 0, 1u << 2};
        uint32_t stride[96]{}, tail[96]{};
        stride[3] = 8; tail[3] = 12;      // group 1, sub 0
        stride[12] = 4; tail[12] = 4;     // group 4, sub 0
        stride[8] = 16; tail[8] = 16;     // group 2, sub 2
        const uint64_t shape = FetchShape(subs, stride, tail);
        Check(FetchShape(subs, stride, tail) == shape,
              "the same reach keeps the fetch shape");
        stride[0] = 99;                   // a slot the program never reads
        Check(FetchShape(subs, stride, tail) == shape,
              "an unused slot's stride is not in the fetch shape");
        stride[3] = 9;
        Check(FetchShape(subs, stride, tail) != shape,
              "a used slot's stride is in the fetch shape");
        stride[3] = 8; tail[8] = 20;
        Check(FetchShape(subs, stride, tail) != shape,
              "a used slot's tail is in the fetch shape");
    }

    // ---- ring places against a frame's distinct keys ------------------------
    //
    // One submission pins every place it touches, so a ring smaller than the
    // frame's distinct keys recopies the overflow on every repeat, however
    // stable the stamps are. Old places against new, same stream.
    {
        const auto copies = [](auto& ring, uint32_t keys) {
            uint32_t copied = 0;
            uint64_t tick = 0;
            for (uint32_t rep = 0; rep < 2; rep++)
                for (uint32_t key = 0; key < keys; key++)
                    if (ring.Find(key, key + 1, 256, 1, ++tick) < 0)
                    {
                        ring.Claim(key, key + 1, 256, 1, ++tick);
                        copied++;
                    }
            return copied;
        };
        ConstantRing<64> oldWindows;
        ConstantRing<kWindowPlaces> newWindows;
        ConstantRing<128> oldFetches;
        ConstantRing<kFetchPlaces> newFetches;
        const uint32_t oldWindowCopies = copies(oldWindows, 450);
        const uint32_t newWindowCopies = copies(newWindows, 450);
        const uint32_t oldFetchCopies = copies(oldFetches, 450);
        const uint32_t newFetchCopies = copies(newFetches, 450);
        std::printf("ring counterfactual, 450 keys twice in one submission: "
                    "window copies old %u new %u of 900 uses; fetch copies "
                    "old %u new %u of 900 uses\n",
                    oldWindowCopies, newWindowCopies, oldFetchCopies,
                    newFetchCopies);
        // Old: the first 64 (128) keys are kept and hit on the repeat;
        // the rest copy transiently both times. New: each key once.
        Check(oldWindowCopies == 836 && newWindowCopies == 450 &&
                  oldFetchCopies == 772 && newFetchCopies == 644,
              "a ring that holds the frame's keys copies each once");
    }

    // ---- the vertex block store -------------------------------------------
    {
        BlockStore store;
        store.Reset(1u << 20);
        Check(store.Allocate(11, 600u << 10, 1, 1) != nullptr &&
                  store.Allocate(22, 300u << 10, 1, 2) != nullptr,
              "store allocates");
        // Re-find after each allocation: the block list may move.
        Check(store.Find(11)->offset == 0 &&
                  store.Find(22)->offset == (600u << 10),
              "store allocates side by side");
        store.Find(11)->generation = 1;
        Check(store.Resident(11, 1) && !store.Resident(11, 2),
              "residency is generation-exact");
        // Both pinned by submission 1 and the free tail is too small.
        Check(store.Allocate(33, 300u << 10, 1, 3) == nullptr,
              "pinned copies are never evicted");
        // Submission 2: the LRU copy (11) goes, neighbours coalesce.
        auto* c = store.Allocate(33, 300u << 10, 2, 4);
        Check(c && c->offset == 0 && store.evictions == 1 &&
                  !store.Resident(11, 1) && store.Find(22),
              "eviction takes the least recently used unpinned copy");
        Check(store.Allocate(44, 2u << 20, 2, 5) == nullptr,
              "a range larger than the region never allocates");
        store.Reset(0);
        Check(store.Allocate(55, 4096, 3, 6) == nullptr,
              "no region, no allocation");
    }

    // ---- counterfactual: a match-shaped stream, old against new ----------
    //
    // Synthetic but exact: 120 frames over 3 rotating slots. Constants:
    // 24 materials a stage, twice a frame, stamps unchanged. Fetch
    // blocks: 60 keys a frame. Vertices: 24 static 64 KB ranges drawn in
    // 3 passes and 16 dynamic 64 KB ranges rewritten every frame. The
    // old model is the pre-S2 code: 16-entry per-frame caches with
    // round-robin replacement, vertex copies never reusable while the
    // page watch is off. The new model drives the real ring and store.
    {
        constexpr uint32_t kFrames = 120, kSlots = 3;
        // Constants.
        uint64_t oldConstCopied = 0, newConstCopied = 0;
        {
            ConstantRing<kWindowPlaces> rings[kSlots];
            uint64_t tick = 0;
            for (uint32_t frame = 0; frame < kFrames; frame++)
            {
                // Old: 16 places, invalid/same-base first, else round robin.
                struct Old { uint32_t base; bool valid; };
                Old old[16]{};
                uint32_t cursor = 0;
                auto& ring = rings[frame % kSlots];
                for (uint32_t rep = 0; rep < 2; rep++)
                    for (uint32_t material = 0; material < 24; material++)
                    {
                        bool hit = false;
                        for (const Old& entry : old)
                            hit |= entry.valid && entry.base == material;
                        if (!hit)
                        {
                            oldConstCopied += kWindowBytes;
                            Old* place = nullptr;
                            for (Old& entry : old)
                                if (!entry.valid || entry.base == material)
                                { place = &entry; break; }
                            if (!place) place = &old[cursor++ & 15];
                            *place = {material, true};
                        }
                        if (ring.Find(material, material + 1, 256,
                                      frame + 1, ++tick) < 0)
                        {
                            Check(ring.Claim(material, material + 1, 256,
                                             frame + 1, ++tick) >= 0,
                                  "constant ring claims in simulation");
                            newConstCopied += kWindowBytes;
                        }
                    }
            }
        }
        // Fetch blocks: the ring policy at fetch size.
        uint64_t oldRebuilds = 0, newRebuilds = 0;
        {
            ConstantRing<kFetchPlaces> rings[kSlots];
            uint64_t tick = 0;
            for (uint32_t frame = 0; frame < kFrames; frame++)
            {
                uint32_t oldKeys[16];
                bool oldValid[16]{};
                uint32_t cursor = 0;
                auto& ring = rings[frame % kSlots];
                for (uint32_t key = 0; key < 60; key++)
                {
                    bool hit = false;
                    for (uint32_t i = 0; i < 16; i++)
                        hit |= oldValid[i] && oldKeys[i] == key;
                    if (!hit)
                    {
                        oldRebuilds++;
                        uint32_t place = cursor++ & 15;
                        for (uint32_t i = 0; i < 16; i++)
                            if (!oldValid[i]) { place = i; break; }
                        oldKeys[place] = key;
                        oldValid[place] = true;
                    }
                    if (ring.Find(key, 1, 1, frame + 1, ++tick) < 0)
                    {
                        Check(ring.Claim(key, 1, 1, frame + 1, ++tick) >= 0,
                              "fetch ring claims in simulation");
                        newRebuilds++;
                    }
                }
            }
        }
        // Vertices, with real guest bytes and real signatures.
        uint64_t oldVertexCopied = 0, newVertexCopied = 0;
        uint64_t newVertexReused = 0, signatureBytes = 0, evictions = 0;
        {
            constexpr uint32_t kStatic = 24, kDynamic = 16;
            constexpr uint32_t kRangeWords = 16384;   // 64 KB
            std::vector<uint32_t> guest((kStatic + kDynamic) * kRangeWords);
            for (uint32_t i = 0; i < guest.size(); i++)
                guest[i] = 0x9E3779B9u * (i + 1);
            BlockStore stores[kSlots];
            for (BlockStore& store : stores) store.Reset(8u << 20);
            uint64_t tick = 0;
            const auto drawRange = [&](uint32_t frame, uint32_t range) {
                const uint32_t bytes = kRangeWords * 4;
                oldVertexCopied += bytes;   // never reusable, watch off
                BlockStore& store = stores[frame % kSlots];
                const uint64_t key = uint64_t(range + 1) << 32;
                const uint32_t* words = &guest[size_t(range) * kRangeWords];
                signatureBytes += bytes;
                const uint64_t signature = Signature(words, kRangeWords);
                if (auto* block = store.Find(key))
                {
                    if (block->signature == signature)
                    {
                        block->pin = frame + 1;
                        block->lastUse = ++tick;
                        newVertexReused += bytes;
                        return;
                    }
                    Check(block->pin != frame + 1,
                          "a rewritten range is not pinned in simulation");
                    block->pin = frame + 1;
                    block->lastUse = ++tick;
                    block->generation++;
                    block->signature = signature;
                    newVertexCopied += bytes;
                    return;
                }
                auto* block = store.Allocate(key, bytes, frame + 1, ++tick);
                Check(block != nullptr, "vertex store allocates in simulation");
                if (block)
                {
                    block->words = kRangeWords;
                    block->signature = signature;
                    block->generation = 1;
                }
                newVertexCopied += bytes;
            };
            for (uint32_t frame = 0; frame < kFrames; frame++)
            {
                for (uint32_t pass = 0; pass < 3; pass++)
                    for (uint32_t range = 0; range < kStatic; range++)
                        drawRange(frame, range);
                for (uint32_t range = 0; range < kDynamic; range++)
                {
                    // The title rewrites its dynamic ring every frame.
                    guest[size_t(kStatic + range) * kRangeWords] += frame + 1;
                    drawRange(frame, kStatic + range);
                }
            }
            for (const BlockStore& store : stores) evictions += store.evictions;
        }
        std::printf("counterfactual over %u frames: constants copied old %llu "
                    "new %llu bytes; fetch rebuilds old %llu new %llu; vertex "
                    "copied old %llu new %llu, reused %llu, signature read "
                    "%llu, evictions %llu\n",
                    kFrames, (unsigned long long)oldConstCopied,
                    (unsigned long long)newConstCopied,
                    (unsigned long long)oldRebuilds,
                    (unsigned long long)newRebuilds,
                    (unsigned long long)oldVertexCopied,
                    (unsigned long long)newVertexCopied,
                    (unsigned long long)newVertexReused,
                    (unsigned long long)signatureBytes,
                    (unsigned long long)evictions);
        // Exact expectations, derived from the stream above:
        // constants: old thrashes 24 materials through 16 places every
        // frame (every one of the 48 window uses misses); new fills 24 places on each slot's
        // first visit and never misses again.
        Check(oldConstCopied == 120ull * 48 * kWindowBytes &&
                  newConstCopied == 3ull * 24 * kWindowBytes,
              "constant copies: old per-frame thrash against ring");
        // Fetch: old rebuilds all 60 keys a frame; new rebuilds 60 on
        // each slot's first visit.
        Check(oldRebuilds == 120ull * 60 && newRebuilds == 3ull * 60,
              "fetch rebuilds: old per-frame against persistent ring");
        // Vertex: old copies 5.5 MB a frame. New copies the static set
        // once a slot (4.5 MB total) and the rewritten dynamic set every
        // frame (1 MB a frame); everything else is reused. The signature
        // validation reads as much as the old copy read -- the saving is
        // the write-combined arena write, and it vanishes entirely when
        // the page watch issues stamps.
        Check(oldVertexCopied == 120ull * 11 * (512u << 10) &&
                  newVertexCopied == (9ull << 19) + 120ull * (1u << 20) &&
                  newVertexReused ==
                      oldVertexCopied - newVertexCopied &&
                  signatureBytes == oldVertexCopied && evictions == 0,
              "vertex copies: static reused across frames, dynamic recopied");
    }

    // ---- partial window copies -------------------------------------------
    //
    // A claimed place that already holds an older copy of the same window
    // needs only the vec4 written since that copy. Exactness first: the
    // patched place equals the window, over deterministic write patterns,
    // count growth and shrinkage included.
    {
        static gpu::RegisterFile r;
        const uint32_t first = gpu::kConstantBaseAlu;
        uint32_t lcg = 0x2468ACE0u;
        const auto next = [&] { return lcg = lcg * 1664525u + 1013904223u; };
        bool exact = true;
        for (uint32_t trial = 0; trial < 200 && exact; trial++)
        {
            r.Reset();
            const uint32_t prevCount = 1 + next() % 200;
            const uint32_t count = 1 + next() % 200;
            for (uint32_t i = 0; i < 256 * 4; i++) r.Write(first + i, next());
            uint32_t place[256 * 4];
            std::memcpy(place, &r.values[first], prevCount * 16);
            const uint64_t prevStamp = r.StampOf(first, prevCount * 4);
            for (uint32_t i = 0; i < next() % 300; i++)
                r.Write(first + next() % (256 * 4), next());
            const uint32_t covered = ChangedRuns(
                r.stamps, first, count, prevStamp, prevCount, 2,
                [&](uint32_t vec4, uint32_t run) {
                    std::memcpy(place + vec4 * 4,
                                &r.values[first + vec4 * 4], run * 16);
                });
            exact = covered <= count &&
                    std::memcmp(place, &r.values[first], count * 16) == 0;
        }
        Check(exact, "a partial copy patches the old window exactly");

        // Nothing written since: no runs. Everything written: one run.
        r.Reset();
        for (uint32_t i = 0; i < 64 * 4; i++) r.Write(first + i, i + 1);
        const uint64_t stamp = r.StampOf(first, 64 * 4);
        uint32_t runs = 0;
        Check(ChangedRuns(r.stamps, first, 64, stamp, 64, 2,
                          [&](uint32_t, uint32_t) { runs++; }) == 0 &&
                  runs == 0,
              "an unwritten window patches nothing");
        for (uint32_t i = 0; i < 64 * 4; i++) r.Write(first + i, i + 2);
        runs = 0;
        Check(ChangedRuns(r.stamps, first, 64, stamp, 64, 2,
                          [&](uint32_t, uint32_t) { runs++; }) == 64 &&
                  runs == 1,
              "a rewritten window crosses as one run");

        // Claim preference: same-base stale first only when asked, and
        // never a place the current submission has pinned.
        ConstantRing<8> ring;
        const int firstPlace = ring.Claim(5, 10, 64, 1, 1);
        const auto patched = ring.ClaimEx(5, 20, 64, 2, 2, true);
        Check(patched.place == firstPlace && patched.prevSameBase &&
                  patched.prevStamp == 10 && patched.prevCount == 64,
              "a preferring claim takes the same base's stale copy");
        const auto pinned = ring.ClaimEx(5, 30, 64, 2, 3, true);
        Check(pinned.place != firstPlace && !pinned.prevSameBase,
              "a pinned copy is never patched under a live draw");
        ConstantRing<8> plain;
        const int plainFirst = plain.Claim(5, 10, 64, 1, 1);
        Check(plain.Claim(5, 20, 64, 2, 2) != plainFirst,
              "the plain claim keeps its invalid-first order");
    }

    // ---- counterfactual: a match frame's constants, old against new -----
    //
    // Calibrated to the device log this answers: 450 draws a frame, the
    // vertex window (128 vec4 read) restamped every draw by its matrix
    // and bones, the pixel window (64 vec4) restamped every fourth draw
    // by its material -- about a 25% hit rate and 1 MB copied a frame
    // under the old 64-place rings. The bones occupy vec4 16-63 and the
    // material vec4 0-7; the rest of each window is written once. Old:
    // 64 places a stage, full copy on every miss. New: frame-sized
    // rings and partial copies. Three slots rotate, as on the device.
    {
        constexpr uint32_t kFrames = 60, kDraws = 450, kSlots = 3;
        const auto run = [](auto& vsRings, auto& psRings, bool partial) {
            static gpu::RegisterFile r;
            r.Reset();
            const uint32_t vsFirst = gpu::kConstantBaseAlu;
            const uint32_t psFirst = gpu::kConstantBaseAlu + 256 * 4;
            for (uint32_t i = 0; i < 512 * 4; i++)
                r.Write(gpu::kConstantBaseAlu + i, 0x3F800000u + i);
            uint64_t copied = 0, hits = 0, windows = 0, tick = 0;
            uint32_t value = 1;
            for (uint32_t frame = 0; frame < kFrames; frame++)
            {
                auto& vsRing = vsRings[frame % kSlots];
                auto& psRing = psRings[frame % kSlots];
                const uint64_t token = frame + 1;
                for (uint32_t draw = 0; draw < kDraws; draw++)
                {
                    for (uint32_t vec4 = 0; vec4 < 3; vec4++)
                        for (uint32_t d = 0; d < 4; d++)
                            r.Write(vsFirst + vec4 * 4 + d, value++);
                    for (uint32_t vec4 = 16; vec4 < 64; vec4++)
                        for (uint32_t d = 0; d < 4; d++)
                            r.Write(vsFirst + vec4 * 4 + d, value++);
                    if (draw % 4 == 0)
                        for (uint32_t vec4 = 0; vec4 < 8; vec4++)
                            for (uint32_t d = 0; d < 4; d++)
                                r.Write(psFirst + vec4 * 4 + d, value++);
                    const struct {
                        uint32_t base, first, count;
                    } stages[2] = {{0, vsFirst, 128}, {256, psFirst, 64}};
                    for (int stage = 0; stage < 2; stage++)
                    {
                        auto& ring = stage ? psRing : vsRing;
                        const auto& s = stages[stage];
                        const uint64_t stamp = r.StampOf(s.first, s.count * 4);
                        windows++;
                        if (ring.Find(s.base, stamp, s.count, token,
                                      ++tick) >= 0)
                        {
                            hits++;
                            continue;
                        }
                        const auto claim = ring.ClaimEx(
                            s.base, stamp, s.count, token, ++tick, partial);
                        if (partial && claim.prevSameBase)
                            copied += 16ull * ChangedRuns(
                                r.stamps, s.first, s.count, claim.prevStamp,
                                claim.prevCount, 2,
                                [](uint32_t, uint32_t) {});
                        else
                            copied += s.count * 16ull;
                    }
                }
            }
            return std::pair{copied, hits * 100 / windows};
        };
        ConstantRing<64> oldVs[kSlots], oldPs[kSlots];
        ConstantRing<kWindowPlaces> newVs[kSlots], newPs[kSlots];
        const auto oldRun = run(oldVs, oldPs, false);
        const auto newRun = run(newVs, newPs, true);
        std::printf("constants counterfactual over %u frames: copied a "
                    "frame old %llu KB (%llu%% hits) new %llu KB "
                    "(%llu%% hits)\n",
                    kFrames,
                    (unsigned long long)(oldRun.first / kFrames / 1024),
                    (unsigned long long)oldRun.second,
                    (unsigned long long)(newRun.first / kFrames / 1024),
                    (unsigned long long)newRun.second);
        Check(oldRun.second >= 20 && oldRun.second <= 30 &&
                  oldRun.first / kFrames >= 900 * 1024 &&
                  oldRun.first / kFrames <= 1200 * 1024,
              "the old model lands on the device log's hit rate and bytes");
        Check(newRun.first * 2 < oldRun.first,
              "frame-sized rings and partial copies at least halve the "
              "constant bytes copied");
    }

    // ---- indexed rings, against the old linear scan -----------------------
    //
    // A full 512-place ring, then a match-shaped stream of hits, misses
    // and claims. The old Find/Claim examined up to every place on each
    // call; the index must examine a handful. LRU order is checked too:
    // touching place 0 makes place 1 the next victim.
    {
        ConstantRing<kWindowPlaces> ring;
        uint64_t tick = 0;
        for (uint32_t i = 0; i < kWindowPlaces; i++)
            ring.Claim(i % 2 ? 256 : 0, 1000 + i, 128, 1, ++tick);
        Check(ring.Find(0, 1000, 128, 2, ++tick) == 0,
              "indexed ring finds by base and stamp");
        Check(ring.Claim(0, 9999, 128, 2, ++tick) == 1,
              "indexed ring evicts the least recently used unpinned place");
        ring.examined = 0;
        uint32_t hits = 0;
        for (uint32_t draw = 0; draw < 10000; draw++)
        {
            const uint32_t key = draw % 700;
            if (ring.Find(key % 2 ? 256 : 0, 1000 + key, 128, 3, ++tick) >= 0)
                hits++;
            else
                ring.Claim(key % 2 ? 256 : 0, 1000 + key, 128, 3, ++tick);
        }
        std::printf("ring index counterfactual over 10000 uses: examined "
                    "old up to %llu, new %llu (hits %u)\n",
                    (unsigned long long)10000 * kWindowPlaces,
                    (unsigned long long)ring.examined, hits);
        Check(ring.examined < 10000 * 4,
              "indexed ring examines a handful of entries a use");
    }

    // ---- signature benchmark ----------------------------------------------
    //
    // 12 MB is a match frame's vertex traffic. Printed, not asserted:
    // wall time on a shared host is not a correctness gate.
    {
        constexpr uint32_t kWords = 3u << 20;   // 12 MB
        std::vector<uint32_t> buffer(kWords);
        for (uint32_t i = 0; i < kWords; i++) buffer[i] = 0x1234567u * (i + 1);
        constexpr int kReps = 30;
        uint64_t sink = 0;
        const auto start = std::chrono::steady_clock::now();
        for (int rep = 0; rep < kReps; rep++)
        {
            buffer[kWords / 2] ^= uint32_t(rep + 1);
            sink ^= Signature(buffer.data(), kWords);
        }
        const double seconds = std::chrono::duration<double>(
                                   std::chrono::steady_clock::now() - start)
                                   .count();
        std::printf("signature validation: %.0f MB/s over 12 MB x %d\n",
                    double(kWords) * 4 * kReps / seconds / 1048576.0, kReps);
        std::printf("signature sink %llu\n", (unsigned long long)sink);
    }

    if (!failures) std::printf("fetch cache: all checks pass\n");
    return failures ? 1 : 0;
}
