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
                  big.bools == 262400 && big.loops == 264448 &&
                  big.fetches == 266496 && big.fetchStride == 1536 &&
                  big.vertex == 393216 && big.vertexBytes == (8u << 20) &&
                  big.reserve == 393216 + (8u << 20),
              "layout on a large slot: rings then an 8 MB vertex store");
        const Layout mid = MakeLayout(256, 64u << 20);
        Check(mid.vertexBytes == (4u << 20), "vertex store scales with the slot");
        const Layout small = MakeLayout(256, 32u << 20);
        Check(small.vertexBytes == 0 && small.reserve == 393216,
              "a small slot keeps the constant rings only");
        const Layout tiny = MakeLayout(256, 512u << 10);
        Check(tiny.reserve == 0, "a tiny slot gets no reserve at all");
        const Layout coarse = MakeLayout(1024, 170u << 20);
        Check(coarse.boolStride == 1024 && coarse.fetchStride == 2048 &&
                  coarse.vertex == 458752,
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
