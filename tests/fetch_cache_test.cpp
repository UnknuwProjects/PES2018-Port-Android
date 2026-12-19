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
                  big.bools == 524544 && big.loops == 526592 &&
                  big.fetches == 528640 && big.fetchStride == 1536 &&
                  big.vertex == 786432 && big.vertexBytes == (8u << 20) &&
                  big.reserve == 786432 + (8u << 20),
              "layout on a large slot: rings then an 8 MB vertex store");
        const Layout mid = MakeLayout(256, 64u << 20);
        Check(mid.vertexBytes == (4u << 20), "vertex store scales with the slot");
        const Layout small = MakeLayout(256, 32u << 20);
        Check(small.vertexBytes == 0 && small.reserve == 786432,
              "a small slot keeps the constant rings only");
        const Layout tiny = MakeLayout(256, 512u << 10);
        Check(tiny.reserve == 0, "a tiny slot gets no reserve at all");
        const Layout coarse = MakeLayout(1024, 170u << 20);
        Check(coarse.boolStride == 1024 && coarse.fetchStride == 2048 &&
                  coarse.vertex == 851968,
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
        Check(ring.Claim(99, 999, 256, 1, ++tick) == -1,
              "a fully pinned ring refuses to claim");
        Check(ring.Find(3, 103, 256, 1, ++tick) >= 0, "ring hit by stamp");
        Check(ring.Find(3, 104, 256, 1, ++tick) == -1,
              "a moved stamp misses");
        Check(ring.Find(3, 103, 257, 1, ++tick) == -1,
              "a copy holding fewer vec4 than asked misses");
        // Next visit to the slot: places are claimable again, LRU first
        // (place 0 was touched least recently).
        Check(ring.Claim(99, 999, 256, 2, ++tick) == 0,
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
        ConstantRing<32> oldWindows;
        ConstantRing<kWindowPlaces> newWindows;
        ConstantRing<64> oldFetches;
        ConstantRing<kFetchPlaces> newFetches;
        const uint32_t oldWindowCopies = copies(oldWindows, 48);
        const uint32_t newWindowCopies = copies(newWindows, 48);
        const uint32_t oldFetchCopies = copies(oldFetches, 96);
        const uint32_t newFetchCopies = copies(newFetches, 96);
        std::printf("ring counterfactual, keys twice in one submission: "
                    "window copies old %u new %u of 96 uses; fetch copies "
                    "old %u new %u of 192 uses\n",
                    oldWindowCopies, newWindowCopies, oldFetchCopies,
                    newFetchCopies);
        Check(oldWindowCopies == 64 && newWindowCopies == 48 &&
                  oldFetchCopies == 128 && newFetchCopies == 96,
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
