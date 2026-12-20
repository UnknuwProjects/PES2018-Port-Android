// What a draw reads besides its textures -- constants, vertex data, indices --
// copied out of guest memory and the register file into the frame arena.
#include "renderer_state.h"
#include "primitive_restart.h"
#include "fetch_cache.h"
#include "../memory_watch.h"
#include "../../guest.h"
#include "../../env.h"
#include "../../kernel/physical.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <cstdio>
#ifdef PES17_ANDROID
#include "../../android/android.h"
#endif
#include <unordered_map>
#include <vector>

#ifdef PES17_HAVE_VULKAN

namespace vk::renderer::detail
{
    // The vertex shadow (gpu::watch::Serve): unchanged vertex pages read from a
    // GPU-visible copy instead of copied for every draw. Off: with it on, the
    // match's players drew only their shadows and the kit compositions came out
    // wrong -- their vertex data is rewritten in ways the page watch misses.
    // files/vertex_shadow turns it on, for testing.
    const bool kServeVertexShadow = [] {
#ifdef PES17_ANDROID
        if (FILE* f = std::fopen((android::GetPaths().external + "/vertex_shadow").c_str(), "r"))
        { std::fclose(f); return true; }
#endif
        return false;
    }();
    namespace
    {
        // The persistent upload economy (fetch_cache.h): a reserved head
        // on each slot's arena share holding constant-window and
        // fetch-block rings and a vertex block store, so unchanged
        // constants and vertex ranges are not recopied every frame. The
        // bump allocator below starts past the reserve; a slot is only
        // revisited after its fence, so the reserve's bytes are never
        // overwritten under a submission the GPU is still reading.
        struct FetchEntry
        {
            uint64_t stamp = 0;
            uint64_t range = 0;
            uint64_t shape = 0;      // stride/tail of the slots it assembled
            uint32_t subs[3]{};
            uint32_t at = 0;
            uint64_t epoch = 0;      // submission that assembled it
            bool persistent = false; // every range resident or shadow
            bool valid = false;
            uint64_t pin = 0, lastUse = 0;
            int prevPlace = -1, nextPlace = -1;
            std::vector<fetchcache::Range> ranges;
        };
        struct SlotCache
        {
            fetchcache::ConstantRing<fetchcache::kWindowPlaces> windows[2];
            fetchcache::ConstantRing<fetchcache::kBoolPlaces> bools;
            fetchcache::ConstantRing<fetchcache::kLoopPlaces> loops;
            FetchEntry fetches[fetchcache::kFetchPlaces];
            // Indexed by key hash, LRU-linked for victims: scanning all
            // 256 places on every draw cost more than the block it saved.
            std::unordered_map<uint64_t, std::vector<int>> fetchIndex;
            int fetchLruHead = -1, fetchLruTail = -1, fetchFreeHead = -1;
            uint64_t fetchPinToken = 0;
            uint32_t fetchPinned = 0;
            fetchcache::BlockStore store;
            uint32_t baseSeen = UINT32_MAX;
        };
        SlotCache g_slotCaches[kMaxFrameSlots];
        fetchcache::Layout g_layout;
        const uint8_t* g_mappedSeen = nullptr;
        uint32_t g_slotBytesSeen = 0, g_frameSlotsSeen = 0, g_alignmentSeen = 0;
        uint32_t g_epochSlot = UINT32_MAX, g_epochBase = UINT32_MAX;
        uint64_t g_epochToken = 0, g_tick = 0;
        constexpr uint64_t kReserveMagic = 0x50455355504C4F44ull;  // PESUPLOD

        uint64_t Tick() { return ++g_tick; }
        // The submission being recorded. Entries a draw references pin to
        // it and cannot be overwritten until the slot comes round again.
        uint64_t EpochToken() { return g.submissionSerial + 1; }

        uint64_t FetchKey(uint64_t stamp, uint64_t range, uint64_t shape,
                          const uint32_t subs[3])
        {
            uint64_t key = stamp + 0x9E3779B97F4A7C15ull;
            const auto mix = [&key](uint64_t value) {
                key ^= value + 0x9E3779B97F4A7C15ull + (key << 6) + (key >> 2);
            };
            mix(range);
            mix(shape);
            for (int i = 0; i < 3; i++) mix(subs[i]);
            key ^= key >> 33;
            key *= 0xff51afd7ed558ccdull;
            key ^= key >> 33;
            return key;
        }

        void FetchUnlink(SlotCache& cache, int place)
        {
            FetchEntry& entry = cache.fetches[place];
            if (entry.prevPlace >= 0)
                cache.fetches[entry.prevPlace].nextPlace = entry.nextPlace;
            else
                cache.fetchLruHead = entry.nextPlace;
            if (entry.nextPlace >= 0)
                cache.fetches[entry.nextPlace].prevPlace = entry.prevPlace;
            else
                cache.fetchLruTail = entry.prevPlace;
            entry.prevPlace = entry.nextPlace = -1;
        }

        void FetchTouch(SlotCache& cache, int place)
        {
            if (place == cache.fetchLruTail) return;
            FetchEntry& entry = cache.fetches[place];
            if (entry.valid && (entry.prevPlace >= 0 ||
                                entry.nextPlace >= 0 ||
                                place == cache.fetchLruHead))
                FetchUnlink(cache, place);
            entry.prevPlace = cache.fetchLruTail;
            entry.nextPlace = -1;
            if (cache.fetchLruTail >= 0)
                cache.fetches[cache.fetchLruTail].nextPlace = place;
            else
                cache.fetchLruHead = place;
            cache.fetchLruTail = place;
        }

        void FetchForget(SlotCache& cache, int place)
        {
            FetchEntry& entry = cache.fetches[place];
            if (!entry.valid) return;
            const auto it = cache.fetchIndex.find(
                FetchKey(entry.stamp, entry.range, entry.shape, entry.subs));
            if (it != cache.fetchIndex.end())
            {
                auto& places = it->second;
                places.erase(std::remove(places.begin(), places.end(), place),
                             places.end());
                if (places.empty()) cache.fetchIndex.erase(it);
            }
        }

        void ClearSlotCache(SlotCache& cache)
        {
            cache.windows[0].Clear();
            cache.windows[1].Clear();
            cache.bools.Clear();
            cache.loops.Clear();
            for (FetchEntry& entry : cache.fetches) entry = FetchEntry{};
            cache.fetchIndex.clear();
            cache.fetchIndex.reserve(fetchcache::kFetchPlaces * 2);
            cache.fetchLruHead = cache.fetchLruTail = -1;
            cache.fetchPinToken = 0;
            cache.fetchPinned = 0;
            cache.fetchFreeHead = -1;
            for (int i = int(fetchcache::kFetchPlaces) - 1; i >= 0; i--)
            {
                cache.fetches[i].nextPlace = cache.fetchFreeHead;
                cache.fetchFreeHead = i;
            }
            cache.store.Reset(g_layout.vertexBytes);
        }

        // Once a submission: settle the layout, and check the reserve
        // still holds what the caches claim. A recreated arena at the
        // same address with the same sizes would otherwise inherit
        // entries pointing at uninitialised bytes; the header magic is
        // what a fresh buffer does not have.
        void EnsureEpoch()
        {
            if (!g.arenaMapped || !g.arenaSlotBytes || g.slot >= kMaxFrameSlots)
                return;
            if (g_mappedSeen != g.arenaMapped ||
                g_slotBytesSeen != g.arenaSlotBytes ||
                g_frameSlotsSeen != g.frameSlots ||
                g_alignmentSeen != g.uniformAlignment)
            {
                g_mappedSeen = g.arenaMapped;
                g_slotBytesSeen = g.arenaSlotBytes;
                g_frameSlotsSeen = g.frameSlots;
                g_alignmentSeen = g.uniformAlignment;
                g_layout = fetchcache::MakeLayout(g.uniformAlignment,
                                                  g.arenaSlotBytes);
                for (SlotCache& cache : g_slotCaches)
                {
                    ClearSlotCache(cache);
                    cache.baseSeen = UINT32_MAX;
                }
                g_epochSlot = UINT32_MAX;
                LOGI("renderer: upload reserve %u KB a slot (constants ring "
                     "%ux2 windows, %u fetch blocks, vertex store %u MB)",
                     g_layout.reserve / 1024, fetchcache::kWindowPlaces,
                     fetchcache::kFetchPlaces, g_layout.vertexBytes >> 20);
            }
            if (g_epochSlot == g.slot && g_epochBase == g.arenaBase &&
                g_epochToken == EpochToken())
                return;
            g_epochSlot = g.slot;
            g_epochBase = g.arenaBase;
            g_epochToken = EpochToken();
            if (!g_layout.reserve) return;
            SlotCache& cache = g_slotCaches[g.slot];
            uint64_t magic = 0;
            uint32_t header[2]{};
            std::memcpy(&magic, g.arenaMapped + g.arenaBase, sizeof magic);
            std::memcpy(header, g.arenaMapped + g.arenaBase + 8, sizeof header);
            if (cache.baseSeen != g.arenaBase || magic != kReserveMagic ||
                header[0] != g_layout.reserve || header[1] != g_layout.vertexBytes)
            {
                ClearSlotCache(cache);
                cache.baseSeen = g.arenaBase;
                std::memcpy(g.arenaMapped + g.arenaBase, &kReserveMagic,
                            sizeof kReserveMagic);
                header[0] = g_layout.reserve;
                header[1] = g_layout.vertexBytes;
                std::memcpy(g.arenaMapped + g.arenaBase + 8, header,
                            sizeof header);
            }
        }

        SlotCache& CurrentCache()
        {
            EnsureEpoch();
            return g_slotCaches[g.slot];
        }
    }

    // A draw's constants, vertex data and indices are copied here and addressed by
    // offset, and it is reset when the frame is submitted. The reset starts
    // past the slot's persistent reserve, which is never bump-allocated.
    uint32_t Allocate(uint32_t bytes, ArenaKind kind)
    {
        EnsureEpoch();
        if (g.arenaUsed < g_layout.reserve) g.arenaUsed = g_layout.reserve;
        const uint32_t aligned = (g.arenaUsed + g.uniformAlignment - 1) & ~(g.uniformAlignment - 1);
        if (aligned + bytes > g.arenaSlotBytes)
        {
            g.arenaOverflows++;
            return UINT32_MAX;
        }
        g.arenaUsed = aligned + bytes;
        g.arenaWritten[kind] += bytes;
        // Offsets are into the whole buffer -- they become descriptor offsets and
        // storage-buffer indices -- so the slot's base is carried in the answer.
        return g.arenaBase + aligned;
    }

    uint32_t CopyIntoArena(const void* bytes, uint32_t size, ArenaKind kind)
    {
        const uint32_t at = Allocate(size, kind);
        if (at == UINT32_MAX) return at;
        std::memcpy(g.arenaMapped + at, bytes, size);
        return at;
    }

    namespace
    {
        // PES17_TESTING_CONST_TRIM (Testing tab, off by default): a constant
        // window is copied and stamped only as far as the program reads
        // (ConstantsNeeded), four windows a stage are kept instead of one,
        // and the fetch block is assembled without zeroing the whole of it
        // first. Off, every window is the full 256 vec4, as before.
        bool ConstTrimOn()
        {
            // Live (the pause panel's Testing tab). WriteConstants loads
            // it once per draw and passes the answer down, so the two
            // windows, the scaled-model copy and the fetch block of one
            // draw cannot disagree if the panel flips it mid-draw; the
            // next draw takes the new value whole. Either answer is
            // safe to switch between: the window caches key on the stamp
            // over the vec4 actually copied, and the fetch block's bytes
            // are the same assembled either way.
            static env::LiveValue& on = env::Live("PES17_TESTING_CONST_TRIM");
            return env::LiveFlag(on);
        }

        // The window copies the trim saves, counted for the 600-frame line.
        struct ArenaCounters
        {
            uint64_t constBytesCopied = 0, constHits = 0, constMisses = 0;
            uint64_t constPartialSaved = 0, constTransient = 0;
            uint64_t fetchHits = 0, fetchRebuilds = 0, fetchCrossEpochHits = 0;
            uint64_t fetchWrittenRefusals = 0, fetchUntrackedRefusals = 0;
            uint64_t vertexPersistCopied = 0, vertexPersistReused = 0;
            uint64_t vertexEvictions = 0, signatureBytes = 0;
            uint64_t lastLogFrame = 0;
            bool primed = false;
        };
        ArenaCounters g_arenaCounters;

        void MaybeLogArenaCounters()
        {
            ArenaCounters& c = g_arenaCounters;
            if (!c.primed)
            {
                c.primed = true;
                c.lastLogFrame = g.frames;
                LOGI("renderer: constant trim (Testing) %s (PES17_TESTING_CONST_TRIM=%d)",
                     ConstTrimOn() ? "on" : "off", ConstTrimOn() ? 1 : 0);
                return;
            }
            const uint64_t frames = g.frames - c.lastLogFrame;
            if (frames < 600) return;
            c.lastLogFrame = g.frames;
            const uint64_t windows = c.constHits + c.constMisses;
            if (windows)
                LOGI("perf: constants %.1f KB copied a frame over %llu frames, window cache "
                     "%llu hits of %llu (%.0f%%), %.1f KB a frame left by partial copies, "
                     "%llu transient; fetch block %llu rebuilds, %llu reuses",
                     double(c.constBytesCopied) / double(frames) / 1024.0,
                     (unsigned long long)frames,
                     (unsigned long long)c.constHits, (unsigned long long)windows,
                     100.0 * double(c.constHits) / double(windows),
                     double(c.constPartialSaved) / double(frames) / 1024.0,
                     (unsigned long long)c.constTransient,
                     (unsigned long long)c.fetchRebuilds,
                     (unsigned long long)c.fetchHits);
            if (c.vertexPersistCopied || c.vertexPersistReused)
                LOGI("perf: vertex store %.2f MB copied, %.2f MB reused a frame "
                     "(%llu evictions); signature validation %.2f MB a frame; "
                     "fetch blocks %llu reused across frames",
                     double(c.vertexPersistCopied) / double(frames) / 1048576.0,
                     double(c.vertexPersistReused) / double(frames) / 1048576.0,
                     (unsigned long long)c.vertexEvictions,
                     double(c.signatureBytes) / double(frames) / 1048576.0,
                     (unsigned long long)c.fetchCrossEpochHits);
            if (c.fetchWrittenRefusals || c.fetchUntrackedRefusals)
                LOGI("geometryprobe: fetch-block reuse refused %llu written, "
                     "%llu untracked in the last %llu frames; arena peak %u KB, "
                     "overflows %llu",
                     (unsigned long long)c.fetchWrittenRefusals,
                     (unsigned long long)c.fetchUntrackedRefusals,
                     (unsigned long long)frames, g.arenaPeak / 1024,
                     (unsigned long long)g.arenaOverflows);
            c.constBytesCopied = c.constHits = c.constMisses = 0;
            c.constPartialSaved = c.constTransient = 0;
            c.fetchHits = c.fetchRebuilds = c.fetchCrossEpochHits = 0;
            c.fetchWrittenRefusals = c.fetchUntrackedRefusals = 0;
            c.vertexPersistCopied = c.vertexPersistReused = 0;
            c.vertexEvictions = c.signatureBytes = 0;
        }
    }

    // The file holds 512 vec4 and a stage sees 256 from wherever its base says --
    // for a pixel shader usually 256, so uploading the low half twice would hand
    // it the vertex shader's constants.
    // The uniform block descriptor range is the full 256 vec4 (4 KB). Skinned
    // models, light grid spherical harmonic probes, and mobile Mali GPU vectorised
    // uniform loads require the full 256-vec4 window to be fully populated so
    // lighting and bone constants are never truncated or read as uninitialised.
    // The trim switch is the experiment against that: only the vec4 the
    // program names are copied and stamped (a program that indexes
    // constants at run time still gets all 256). The allocation stays the
    // full window, so the descriptor's range never leaves it; the tail
    // holds whatever the arena held, unread by a program that names less.
    uint32_t WriteConstantWindow(const gpu::RegisterFile& r, uint32_t windowRegister,
                                 uint32_t slot, uint32_t needed, bool trim)
    {
        const gpu::ConstantWindow window{ r[windowRegister] };
        const uint32_t base = std::min(window.Base(), 256u);
        const uint32_t first = gpu::kConstantBaseAlu + base * 4;
        constexpr uint32_t kWindowCount = 256;
        // One vec4 at least, so a program reading no constants still gets an
        // offset inside the arena rather than its end.
        const uint32_t count = trim ? std::clamp(needed, 1u, kWindowCount) : kWindowCount;
        const uint32_t bytes = count * 16;
        const uint64_t stamp = r.StampOf(first, count * 4);

        State::Cached& cache = g.constantWindows[slot];
        // The slot's ring of windows, kept across frames in the reserve:
        // a match alternates far more materials than the old four-entry
        // per-frame cache held (49% hits, 1.5 MB recopied a frame), and
        // even sixteen died at every arena reset. Trim only changes how
        // much of a window is copied, never which copies are kept. A hit
        // pins its place to this submission; a miss claims an unpinned
        // place, or copies transiently when every place is live.
        SlotCache& slotCache = CurrentCache();
        const uint64_t token = EpochToken();
        if (g_layout.reserve)
        {
            auto& ring = slotCache.windows[slot];
            const auto placeAt = [&](int place) {
                return g.arenaBase + g_layout.windows +
                       (slot * fetchcache::kWindowPlaces + uint32_t(place)) *
                           g_layout.windowStride;
            };
            if (const int place = ring.Find(base, stamp, count, token, Tick());
                place >= 0)
            {
                g.arenaReused[kArenaConstants] += kWindowCount * 16;
                g_arenaCounters.constHits++;
                cache = { stamp, base, placeAt(place), true, count };
                return placeAt(place);
            }
            // A miss claims this base's stale copy first when one is
            // unpinned: the place already holds the older window, so
            // only the vec4 written since it was taken cross again
            // (fetch_cache.h ChangedRuns). The stamp moving is what
            // made it a miss, and one changed matrix used to recopy the
            // whole window -- bones, lights and all -- into
            // write-combined arena memory on nearly every draw.
            const auto claim = ring.ClaimEx(base, stamp, count, token,
                                            Tick(), true);
            if (claim.place >= 0)
            {
                const uint32_t at = placeAt(claim.place);
                uint32_t written = bytes;
                if (claim.prevSameBase)
                {
                    written = 0;
                    fetchcache::ChangedRuns(
                        r.stamps, first, count, claim.prevStamp,
                        claim.prevCount, 2,
                        [&](uint32_t vec4, uint32_t run) {
                            std::memcpy(g.arenaMapped + at + vec4 * 16,
                                        &r.values[first + vec4 * 4],
                                        run * 16);
                            written += run * 16;
                        });
                    g_arenaCounters.constPartialSaved += bytes - written;
                }
                else
                    std::memcpy(g.arenaMapped + at, &r.values[first], bytes);
                g.arenaWritten[kArenaConstants] += written;
                cache = { stamp, base, at, true, count };
                g_arenaCounters.constMisses++;
                g_arenaCounters.constBytesCopied += written;
                return at;
            }
        }

        const uint32_t at = Allocate(kWindowCount * 16, kArenaConstants);
        if (at == UINT32_MAX) return at;
        std::memcpy(g.arenaMapped + at, &r.values[first], bytes);
        cache = { stamp, base, at, true, count };
        g_arenaCounters.constMisses++;
        g_arenaCounters.constTransient++;
        g_arenaCounters.constBytesCopied += bytes;
        return at;
    }

    namespace
    {
        // Booleans and loops: the same ring in miniature, keyed by stamp
        // alone. One place each used to be recopied whenever the other
        // draw's values differed, and died at the reset either way.
        template <uint32_t Places>
        uint32_t WriteSmallWindow(const gpu::RegisterFile& r, uint32_t first,
                                  uint32_t dwords,
                                  fetchcache::ConstantRing<Places>& ring,
                                  uint32_t ringOffset, uint32_t stride,
                                  State::Cached& cache)
        {
            const uint64_t stamp = r.StampOf(first, dwords);
            const uint64_t token = EpochToken();
            if (g_layout.reserve)
            {
                if (const int place = ring.Find(0, stamp, 1, token, Tick());
                    place >= 0)
                {
                    const uint32_t at = g.arenaBase + ringOffset +
                                        uint32_t(place) * stride;
                    g.arenaReused[kArenaConstants] += dwords * 4;
                    cache = { stamp, 0, at, true };
                    return at;
                }
                if (const int place = ring.Claim(0, stamp, 1, token, Tick());
                    place >= 0)
                {
                    const uint32_t at = g.arenaBase + ringOffset +
                                        uint32_t(place) * stride;
                    std::memcpy(g.arenaMapped + at, &r.values[first], dwords * 4);
                    g.arenaWritten[kArenaConstants] += dwords * 4;
                    cache = { stamp, 0, at, true };
                    return at;
                }
            }
            const uint32_t at =
                CopyIntoArena(&r.values[first], dwords * 4, kArenaConstants);
            if (at != UINT32_MAX) cache = { stamp, 0, at, true };
            return at;
        }
    }

    // What a program needs copied: one past the highest constant it names, or
    // the whole window when it indexes them with a run-time value.
    uint32_t ConstantsNeeded(const shader::Translation& program)
    {
        if (program.addressedConstants) return 256;
        return std::min(program.constantsRead, 256u);
    }

    // Xenos takes three corners of a rectangle and works out the fourth as
    // v0 + v2 - v1. The data is still in the guest's byte order here, and a field
    // that is the same at all three corners -- a packed colour, most often -- is
    // carried across rather than run through arithmetic that would not mean
    // anything for it.
    void BuildFourthCorner(uint32_t* vertices, uint32_t stride, uint32_t rect,
                           uint32_t at)
    {
        const uint32_t* v0 = vertices + (rect * 3 + 0) * stride;
        const uint32_t* v1 = vertices + (rect * 3 + 1) * stride;
        const uint32_t* v2 = vertices + (rect * 3 + 2) * stride;
        uint32_t* out = vertices + at * stride;
        for (uint32_t d = 0; d < stride; d++)
        {
            const uint32_t a = __builtin_bswap32(v0[d]);
            const uint32_t b = __builtin_bswap32(v1[d]);
            const uint32_t c = __builtin_bswap32(v2[d]);
            const uint32_t value =
                (a == b && b == c)
                    ? a
                    : std::bit_cast<uint32_t>(std::bit_cast<float>(a) +
                                              std::bit_cast<float>(c) -
                                              std::bit_cast<float>(b));
            out[d] = __builtin_bswap32(value);
        }
    }

    uint64_t VertexRange(uint32_t lowest, uint32_t highest)
    {
        return (uint64_t(lowest) << 32) | highest;
    }

    ConstantOffsets WriteConstants(const gpu::RegisterFile& r,
                                   const shader::Translation& program,
                                   const shader::Translation& pixelProgram,
                                   uint32_t lowestVertex, uint32_t highestVertex,
                                   uint32_t rectangles, float modelScale)
    {
        const uint32_t (&subs)[3] = program.vertexFetchSubs;
        ConstantOffsets out{ 0, 0, 0, 0, 0, false };
        MaybeLogArenaCounters();
        const uint32_t vertexNeeded = ConstantsNeeded(program);
        const uint32_t pixelNeeded = ConstantsNeeded(pixelProgram);
        // One live load for the whole draw (see ConstTrimOn).
        const bool trim = ConstTrimOn();

        out.vertexFloats = WriteConstantWindow(r, gpu::SQ_VS_CONST, 0, vertexNeeded, trim);
        if (out.vertexFloats == UINT32_MAX) return out;
        if (modelScale != 1.0f)
        {
            // A model's world matrix is c0..c2 (three rows, translation in w). Its
            // rotation part scaled grows the model about its own centre. The shared
            // window is cached for other draws, so the scaled one is a copy. Under
            // the trim the copy is only what the window copy holds.
            const uint32_t copied = trim
                                        ? std::clamp(vertexNeeded, 1u, 256u)
                                        : bindings::kFloatConstants;
            const uint32_t bytes = copied * 16;
            const uint32_t at = Allocate(bindings::kBlockBytes[bindings::kVertexFloats],
                                         kArenaConstants);
            if (at == UINT32_MAX) { out.vertexFloats = UINT32_MAX; return out; }
            std::memcpy(g.arenaMapped + at, g.arenaMapped + out.vertexFloats, bytes);
            float* rows = reinterpret_cast<float*>(g.arenaMapped + at);
            for (uint32_t row = 0; row < std::min(3u, copied); row++)
                for (uint32_t k = 0; k < 3; k++) rows[row * 4 + k] *= modelScale;
            out.vertexFloats = at;
        }
        out.pixelFloats = WriteConstantWindow(r, gpu::SQ_PS_CONST, 1, pixelNeeded, trim);
        if (out.pixelFloats == UINT32_MAX) return out;
        if (g.drawRecord)
            NoteConstantWindows(r, vertexNeeded, pixelNeeded);

        // Booleans and loops resolve through their own stamp rings first:
        // a fetch-block hit must not hand back the previous draw's, which
        // the old single-entry hit did whenever only they had changed.
        SlotCache& slotCache = CurrentCache();
        const uint64_t token = EpochToken();
        const uint64_t drawTick = Tick();
        out.booleans = WriteSmallWindow(r, gpu::kConstantBaseBool, 8,
                                        slotCache.bools, g_layout.bools,
                                        g_layout.boolStride, g.booleans);
        if (out.booleans == UINT32_MAX) return out;
        out.loops = WriteSmallWindow(r, gpu::kConstantBaseLoop, 32,
                                     slotCache.loops, g_layout.loops,
                                     g_layout.loopStride, g.loops);
        if (out.loops == UINT32_MAX) return out;

        // The assembled block depends on the fetch registers and on which
        // groups the shader reads. In the reserve it also outlives the
        // frame -- but only while every vertex copy it points at is still
        // resident at the generation it was assembled against and still
        // holds what guest memory holds (fetch_cache.h). A block naming a
        // transient copy is good for its own submission only.
        g.fetchBlock.valid = true;
        // Only the fetch dwords the block depends on (fetch_cache.h): a new
        // texture address alone no longer rebuilds it.
        const uint64_t fetchStamp = fetchcache::FetchStamp(
            subs, program.textureMask | pixelProgram.textureMask,
            [&r](uint32_t at) {
                return r.StampOf(gpu::kConstantBaseFetch + at, 1);
            });
        const uint64_t fetchShape = fetchcache::FetchShape(
            subs, program.vertexFetchStride, program.vertexFetchTail);
        const uint64_t vertexRange = VertexRange(lowestVertex, highestVertex);
        // A rectangle list gets a copy of its own, with the corners it does not
        // carry written into it -- so it can never share one with another draw.
        FetchEntry* fetchHit = nullptr;
        fetchcache::Verdict fetchVerdict = fetchcache::Verdict::KeyChanged;
        if (slotCache.fetchPinToken != token)
        {
            slotCache.fetchPinToken = token;
            slotCache.fetchPinned = 0;
        }
        const auto fetchCandidates = slotCache.fetchIndex.find(
            FetchKey(fetchStamp, vertexRange, fetchShape, subs));
        if (!rectangles && fetchCandidates != slotCache.fetchIndex.end())
            for (int fetchPlace : fetchCandidates->second)
            {
                FetchEntry& entry = slotCache.fetches[fetchPlace];
                if (!entry.valid || entry.stamp != fetchStamp ||
                    entry.range != vertexRange || entry.shape != fetchShape ||
                    !std::equal(subs, subs + 3, entry.subs) ||
                    (!entry.persistent && entry.epoch != token) ||
                    (g_noVertexReuse && entry.epoch != token))
                    continue;
                const fetchcache::Verdict verdict = fetchcache::Decide(
                    true, entry.ranges,
                    [&](const fetchcache::Range& range) {
                        if (range.shadow)
                            return gpu::watch::Serve(range.physical, range.bytes,
                                                     g.submissionSerial + 1,
                                                     CompletedSerial, g.frames);
                        // Evicted or overwritten since assembly: the block
                        // points at somebody else's vertices now.
                        if (range.copyKey &&
                            !slotCache.store.Resident(range.copyKey,
                                                      range.generation))
                            return false;
                        fetchcache::BlockStore::Block* block =
                            range.copyKey ? slotCache.store.Find(range.copyKey)
                                          : nullptr;
                        if (block && block->checkedTick == drawTick)
                            return true;
                        bool unwritten = false;
                        if (range.stamp)
                            unwritten = gpu::watch::Unwritten(
                                range.physical, range.bytes, range.stamp);
                        else
                        {
                            const uint32_t va =
                                kernel::FromPhysical(range.physical);
                            if (!va) return false;
                            const uint32_t* words =
                                reinterpret_cast<const uint32_t*>(guest::Base() + va);
                            g_arenaCounters.signatureBytes += range.bytes;
                            unwritten =
                                fetchcache::Signature(words, range.bytes / 4) ==
                                range.signature;
                        }
                        // Vouched for this draw, so the vertex lookup below
                        // does not read the range again to sign it. The
                        // next draw revalidates.
                        if (unwritten && block) block->checkedTick = drawTick;
                        return unwritten;
                    });
                if (verdict == fetchcache::Verdict::Reuse)
                {
                    fetchHit = &entry;
                    fetchVerdict = verdict;
                    break;
                }
                if (fetchVerdict == fetchcache::Verdict::KeyChanged)
                    fetchVerdict = verdict;
            }
        if (!rectangles && !fetchHit &&
            fetchVerdict != fetchcache::Verdict::KeyChanged)
        {
            if (fetchVerdict == fetchcache::Verdict::Written)
                g_arenaCounters.fetchWrittenRefusals++;
            else
                g_arenaCounters.fetchUntrackedRefusals++;
            static uint64_t told = 0;
            if (told++ < 24)
                LOGI("geometryprobe: fetch-block reuse refused (%s) frame %llu "
                     "slot %u arena %u KB, vertices %u..%u",
                     fetchVerdict == fetchcache::Verdict::Written
                         ? "vertex memory rewritten"
                         : "vertex range untracked",
                     (unsigned long long)g.frames, g.slot, g.arenaUsed / 1024,
                     lowestVertex, highestVertex);
        }

        // The fetch window is 32 groups of six dwords; the shader sees 96
        // constants of two dwords each, padded to a vec4.
        if (fetchHit)
        {
            if (g.drawRecord) NoteVertexWindow(nullptr, 0);   // the previous draw's
            // Pin the block and every vertex copy it names: neither may be
            // overwritten while this submission's draws reference them.
            if (fetchHit->pin != token) slotCache.fetchPinned++;
            fetchHit->pin = token;
            fetchHit->lastUse = Tick();
            FetchTouch(slotCache, int(fetchHit - slotCache.fetches));
            for (const fetchcache::Range& range : fetchHit->ranges)
                if (range.copyKey)
                    slotCache.store.Pin(range.copyKey, token, Tick());
            g.arenaReused[kArenaConstants] += 96 * 16;
            g_arenaCounters.fetchHits++;
            if (fetchHit->epoch != token) g_arenaCounters.fetchCrossEpochHits++;
            out.fetch = fetchHit->at;
            out.ok = true;
            return out;
        }
        // The block's own place is claimed at the end, once it is known
        // the draw can be assembled at all.
        // Reused across rebuilds (hundreds a frame): swapping with the
        // cached ranges at the end keeps both capacities alive, so a
        // rebuild allocates nothing for its range list.
        static std::vector<fetchcache::Range> fetchRanges;
        fetchRanges.clear();
        bool fetchCacheable = !rectangles;
        const auto noteRange = [](fetchcache::Range range) {
            for (const fetchcache::Range& seen : fetchRanges)
                if (seen.physical == range.physical &&
                    seen.bytes == range.bytes && seen.shadow == range.shadow)
                    return;
            fetchRanges.push_back(range);
        };
        g_arenaCounters.fetchRebuilds++;
        // Assembled here and copied across once: the arena is write-combined
        // memory, and the rewriting below reads back what it has just written.
        // Under the trim the block is not zeroed whole first: every entry's
        // two padding dwords -- the only part the loop below does not write
        // -- are zeroed in the loop, so the assembled bytes are the same.
        alignas(64) uint32_t fetch[96 * 4];
        if (!trim) std::memset(fetch, 0, sizeof fetch);
        for (uint32_t group = 0; group < 32; group++)
        {
            const uint32_t* source = &r.values[gpu::kConstantBaseFetch + group * 6];
            for (uint32_t sub = 0; sub < 3; sub++)
            {
                uint32_t* entry = fetch + (group * 3 + sub) * 4;
                entry[0] = source[sub * 2];
                entry[1] = source[sub * 2 + 1];
                if (trim) entry[2] = entry[3] = 0;
            }
        }

        // A vertex fetch constant holds a physical address. Rather than making all of
        // guest memory addressable by the GPU, the data each fetch names is copied
        // into the frame arena and the address rewritten to point at the copy -- so
        // the shader's arithmetic is untouched and only what a draw reads crosses.
        // What has been copied for this draw, so two of its fetch slots naming one
        // buffer copy it once. It does not outlive the draw: see below.
        constexpr uint32_t kFetchSlots = 32 * 3;
        struct Made { uint32_t address, base, first, dwords; };
        Made made[kFetchSlots];          // every entry is written before it is read
        uint32_t madeCount = 0;
        for (uint32_t group = 0; group < 32; group++)
        {
            for (uint32_t sub = 0; sub < 3; sub++)
            {
                if (!(subs[sub] & (1u << group))) continue;
                uint32_t* entry = fetch + (group * 3 + sub) * 4;
                const uint32_t type = entry[0] & 3;
                if (type != 3) continue;                       // not a vertex fetch
                const uint32_t declared = (entry[1] >> 2) & 0xFFFFFF;
                if (!declared) { entry[0] = 0; continue; }
                const uint32_t va = kernel::FromPhysical(entry[0] & ~3u);
                if (!va) { entry[0] = 0; continue; }
                if (g.drawRecord) NoteVertexBuffer(entry[0] & ~3u);

                // The window the program reaches, not the extent the constant spans:
                // a model near the end of a shared vertex heap is indexed from the
                // heap's base, so the prefix below it is as large as the buffer.
                const uint32_t slot = group * 3 + sub;
                const uint32_t stride = program.vertexFetchStride[slot];

                if (rectangles && stride)
                {
                    const uint32_t given = rectangles * 3;
                    const uint32_t total = given + rectangles;
                    const uint32_t at = Allocate(total * stride * 4, kArenaVertices);
                    if (at == UINT32_MAX) return out;
                    // The fourth corners are worked out from the other three, so
                    // the vertices are put together here and not in the arena,
                    // which is not memory to read back from.
                    static std::vector<uint32_t> corners;
                    corners.assign(size_t(total) * stride, 0);
                    uint32_t* vertices = corners.data();
                    const uint32_t have = std::min(given * stride, declared);
                    std::memcpy(vertices, guest::Base() + va, have * 4);
                    for (uint32_t rect = 0; rect < rectangles; rect++)
                        BuildFourthCorner(vertices, stride, rect, given + rect);
                    std::memcpy(g.arenaMapped + at, vertices, corners.size() * 4);
                    if (g.drawRecord) NoteVertexWindow(guest::Base() + va, have * 4);
                    entry[0] = (at - g.arenaBase) | type;   // from the slot's window
                    continue;
                }

                uint64_t from = uint64_t(lowestVertex) * stride;
                uint64_t to = uint64_t(highestVertex) * stride +
                              program.vertexFetchTail[slot];
                // A small buffer is copied whole. The window assumes the fetch is
                // indexed by the vertex index, and not every one is: PES 2017's
                // crowd builds each billboard from a 4-entry corner table indexed
                // by `index mod 4` and a per-billboard record indexed by
                // `index / 4`. With the window, a draw whose indices start past 4
                // lost the corner table (its window began past the buffer's end)
                // and read the wrong records -- every billboard but the first
                // draw's collapsed to a sliver and the stands stood empty.
                if (uint64_t(declared) * 4 <= (128u << 10)) { from = 0; to = declared; }
                // The copy stops at the end of the buffer the fetch constant
                // declares; a window that starts past it has nothing to copy.
                if (from >= declared) { entry[0] = 0; continue; }
                const uint32_t first = uint32_t(from);
                const uint32_t last = uint32_t(std::min<uint64_t>(to, declared));
                if (last <= first) { entry[0] = 0; continue; }
                const uint32_t words = last - first;
                if (g.drawRecord) NoteVertexWindow(guest::Base() + va + first * 4, words * 4);

                // Pages the title has not written since the shadow copied them
                // are read there, at the guest's own address, and not copied.
                const uint32_t physical = entry[0] & ~3u;
                // Not served from the shadow: the dialog's glyph quads, written by the
                // CPU into a dynamic buffer, were read back stale (all zero) from it,
                // so every glyph drew nothing. Copying costs a little, and is right.
                if (kServeVertexShadow && g.shadowBase && va == guest::kPhysicalBase + physical &&
                    gpu::watch::Serve(physical + first * 4, words * 4, g.submissionSerial + 1,
                                      CompletedSerial, g.frames))
                {
                    g.arenaReused[kArenaVertices] += words * 4;
                    entry[0] = (g.shadowBase + physical) | type;
                    noteRange({physical + first * 4, words * 4, 0, 0, true});
                    continue;
                }

                // One copy serves the other fetch slots of THIS draw that
                // name the same buffer. A later draw may reuse a copy too,
                // but only one that can prove it is not stale: the title
                // overwrites a ring of dynamic geometry within the frame,
                // and serving that stale copy draws one mesh through
                // another's indices -- a triangle stretched across the
                // screen. The proof is the page-watch stamp when the watch
                // issues one, else a signature over every word, checked
                // again on every draw that would reuse the copy. What
                // changed is where the copy lives: the slot's persistent
                // store, so an unchanged range is reused across frames
                // instead of recopied on every fetch rebuild (12 MB a
                // frame, 0 reused, while the watch is off). A copy pinned
                // by an earlier draw of this submission is never
                // overwritten; a stale one then falls back to a transient
                // copy for this draw.
                Made* found = nullptr;
                for (uint32_t i = 0; i < madeCount; i++)
                    if (made[i].address == (entry[0] & ~3u)) { found = &made[i]; break; }
                const bool covered = found && found->dwords && found->first <= first &&
                                     found->first + found->dwords >= last;
                if (covered)
                    g.arenaReused[kArenaVertices] += words * 4;
                else
                {
                    const uint64_t copyKey = (uint64_t(physical) << 32) | first;
                    const uint32_t bytes = words * 4;
                    const uint32_t* guestWords = reinterpret_cast<const uint32_t*>(
                        guest::Base() + va + first * 4);
                    uint32_t at = UINT32_MAX;
                    uint64_t rangeStamp = 0, signature = 0, generation = 0;
                    bool resident = false;
                    const bool persist = g_layout.vertexBytes &&
                                         !g_noVertexReuse &&
                                         bytes >= fetchcache::kPersistMinBytes &&
                                         bytes <= g_layout.vertexBytes;
                    if (persist)
                    {
                        fetchcache::BlockStore& store = slotCache.store;
                        bool haveBlock = false;
                        if (auto* block = store.Find(copyKey))
                        {
                            haveBlock = true;
                            bool valid = false;
                            if (block->words >= words)
                            {
                                if (block->checkedTick == drawTick)
                                    valid = true;
                                else if (block->stamp)
                                    valid = gpu::watch::Unwritten(
                                        physical + first * 4, bytes, block->stamp);
                                else if (block->words == words)
                                {
                                    g_arenaCounters.signatureBytes += bytes;
                                    signature =
                                        fetchcache::Signature(guestWords, words);
                                    valid = signature == block->signature;
                                }
                            }
                            if (valid)
                            {
                                block->pin = token;
                                block->lastUse = Tick();
                                block->checkedTick = drawTick;
                                at = g.arenaBase + g_layout.vertex + block->offset;
                                rangeStamp = block->stamp;
                                signature = block->signature;
                                generation = block->generation;
                                resident = true;
                                g.vertexBytesReused += bytes;
                                g_arenaCounters.vertexPersistReused += bytes;
                            }
                            else if (block->pin != token &&
                                     block->capacity >= bytes)
                            {
                                // Stale, but ours to overwrite: recopy in
                                // place. Track and sign before the copy, so
                                // a write racing it leaves a stamp or
                                // signature the next check refuses.
                                block->pin = token;
                                block->lastUse = Tick();
                                if (++block->generation == 0) block->generation = 1;
                                block->checkedTick = 0;
                                rangeStamp = bytes >= 4096
                                    ? gpu::watch::Track(physical + first * 4, bytes,
                                                        CompletedSerial, g.frames, true)
                                    : 0;
                                if (!rangeStamp && !signature)
                                {
                                    g_arenaCounters.signatureBytes += bytes;
                                    signature =
                                        fetchcache::Signature(guestWords, words);
                                }
                                at = g.arenaBase + g_layout.vertex + block->offset;
                                std::memcpy(g.arenaMapped + at, guestWords, bytes);
                                g.arenaWritten[kArenaVertices] += bytes;
                                block->words = words;
                                block->stamp = rangeStamp;
                                block->signature = rangeStamp ? 0 : signature;
                                generation = block->generation;
                                resident = true;
                                g.vertexBytesCopied += bytes;
                                g_arenaCounters.vertexPersistCopied += bytes;
                            }
                            else if (block->pin != token)
                            {
                                store.Release(block);   // too small now
                                haveBlock = false;
                            }
                            // Pinned and stale: transient copy below; the
                            // pinned copy keeps serving the earlier draw.
                        }
                        if (!resident && !haveBlock)
                        {
                            const uint64_t evictions = store.evictions;
                            if (auto* block = store.Allocate(copyKey, bytes,
                                                             token, Tick()))
                            {
                                g_arenaCounters.vertexEvictions +=
                                    store.evictions - evictions;
                                rangeStamp = bytes >= 4096
                                    ? gpu::watch::Track(physical + first * 4, bytes,
                                                        CompletedSerial, g.frames, true)
                                    : 0;
                                if (!rangeStamp && !signature)
                                {
                                    g_arenaCounters.signatureBytes += bytes;
                                    signature =
                                        fetchcache::Signature(guestWords, words);
                                }
                                at = g.arenaBase + g_layout.vertex + block->offset;
                                std::memcpy(g.arenaMapped + at, guestWords, bytes);
                                g.arenaWritten[kArenaVertices] += bytes;
                                block->words = words;
                                block->stamp = rangeStamp;
                                block->signature = rangeStamp ? 0 : signature;
                                block->generation = 1;
                                generation = 1;
                                resident = true;
                                g.vertexBytesCopied += bytes;
                                g_arenaCounters.vertexPersistCopied += bytes;
                            }
                        }
                    }
                    if (!resident)
                    {
                        // Transient, as before: small ranges, a store that
                        // cannot make room without evicting a pinned copy,
                        // no store on a small arena, or the debug switch.
                        // A watch-stamped copy from earlier in this
                        // submission may still serve.
                        if (auto it = g.vertexCopies.find(copyKey);
                            !g_noVertexReuse && it != g.vertexCopies.end() &&
                            it->second.words >= words &&
                            gpu::watch::Unwritten(physical + first * 4, bytes,
                                                  it->second.stamp))
                        {
                            at = it->second.at;
                            rangeStamp = it->second.stamp;
                            g.vertexBytesReused += bytes;
                        }
                        else
                        {
                            // Never the union with what was cached: draws
                            // reaching into a shared heap from both ends
                            // would ratchet it out to the whole buffer, and
                            // every later miss would copy all of it.
                            rangeStamp = bytes >= 4096
                                ? gpu::watch::Track(physical + first * 4, bytes,
                                                    CompletedSerial, g.frames, true)
                                : 0;
                            if (!rangeStamp && !signature)
                            {
                                g_arenaCounters.signatureBytes += bytes;
                                signature =
                                    fetchcache::Signature(guestWords, words);
                            }
                            at = CopyIntoArena(guestWords, bytes, kArenaVertices);
                            if (at == UINT32_MAX) return out;
                            g.vertexBytesCopied += bytes;
                            if (rangeStamp)
                                g.vertexCopies[copyKey] = { words, at, rangeStamp };
                        }
                    }
                    noteRange({physical + first * 4, bytes, rangeStamp,
                               rangeStamp ? 0 : signature, false,
                               resident ? copyKey : 0, generation});
                    if (!found) found = &made[madeCount++];
                    *found = { entry[0] & ~3u, at - first * 4, first, words };
                }
                entry[0] = (found->base - g.arenaBase) | type;   // from the slot's window
            }
        }

        // Claim a ring place for the assembled block: an invalid place,
        // else this key's stale entry, else the least recently used
        // unpinned place. Every place pinned by live draws, or no
        // reserve, and the block is a transient copy as before. The block
        // outlives the frame only if every range it names is resident in
        // the vertex store or served from the shadow.
        bool fetchPersistent = fetchCacheable;
        for (const fetchcache::Range& range : fetchRanges)
            if (!range.shadow && !range.copyKey) fetchPersistent = false;
        FetchEntry* place = nullptr;
        int placeIndex = -1;
        if (fetchCacheable && g_layout.reserve)
        {
            if (slotCache.fetchFreeHead >= 0)
                placeIndex = slotCache.fetchFreeHead;
            if (placeIndex < 0 &&
                fetchCandidates != slotCache.fetchIndex.end())
                for (int candidate : fetchCandidates->second)
                {
                    FetchEntry& entry = slotCache.fetches[candidate];
                    if (entry.valid && entry.stamp == fetchStamp &&
                        entry.range == vertexRange &&
                        entry.shape == fetchShape &&
                        std::equal(subs, subs + 3, entry.subs) &&
                        entry.pin != token)
                    {
                        placeIndex = candidate;
                        break;
                    }
                }
            if (placeIndex < 0 &&
                slotCache.fetchPinned < fetchcache::kFetchPlaces)
                for (int at = slotCache.fetchLruHead; at >= 0;
                     at = slotCache.fetches[at].nextPlace)
                    if (slotCache.fetches[at].pin != token)
                    {
                        placeIndex = at;
                        break;
                    }
            if (placeIndex >= 0) place = &slotCache.fetches[placeIndex];
        }
        if (place)
        {
            out.fetch = g.arenaBase + g_layout.fetches +
                        uint32_t(place - slotCache.fetches) * g_layout.fetchStride;
            if (place->valid)
            {
                FetchForget(slotCache, placeIndex);
                FetchUnlink(slotCache, placeIndex);
            }
            else
            {
                slotCache.fetchFreeHead = place->nextPlace;
                place->prevPlace = place->nextPlace = -1;
            }
            place->stamp = fetchStamp;
            place->range = vertexRange;
            place->shape = fetchShape;
            std::copy(subs, subs + 3, place->subs);
            place->at = out.fetch;
            place->epoch = token;
            place->persistent = fetchPersistent;
            place->valid = true;
            place->pin = token;
            slotCache.fetchPinned++;
            place->lastUse = Tick();
            slotCache.fetchIndex[FetchKey(fetchStamp, vertexRange,
                                           fetchShape, subs)]
                .push_back(placeIndex);
            FetchTouch(slotCache, placeIndex);
            place->ranges.swap(fetchRanges);
        }
        else
        {
            out.fetch = Allocate(96 * 16, kArenaConstants);
            if (out.fetch == UINT32_MAX) return out;
        }
        std::memcpy(g.arenaMapped + out.fetch, fetch, sizeof fetch);
        if (place) g.arenaWritten[kArenaConstants] += sizeof fetch;
        out.ok = true;
        return out;
    }

    // Byte-swapped into the arena, and the lowest and highest vertex named on
    // the way through. A list of nothing but restarts comes out lowest above
    // highest, which WriteIndices turns into vertex 0. A restart index
    // (primitive_restart.h) is rewritten to Vulkan's all-ones and bounds
    // neither end of the window: fetched as a vertex it would read past
    // the copy and join the strip to a garbage point. Nothing is read
    // back from `out`, which is write-combined memory.
    template <typename T>
    __attribute__((always_inline)) inline
    void SwapIndices(const uint8_t* source, T* out, uint32_t count, T& lowest, T& highest,
                     uint32_t resetIndex, bool restartEnabled, uint32_t& restarts)
    {
        typedef T Unaligned __attribute__((aligned(1), may_alias));
        const Unaligned* in = reinterpret_cast<const Unaligned*>(source);
        T low = T(~T(0)), high = 0;
        uint32_t cuts = 0;
        for (uint32_t i = 0; i < count; i++)
        {
            T value;
            if constexpr (sizeof(T) == 2) value = T(__builtin_bswap16(in[i]));
            else                          value = T(__builtin_bswap32(in[i]));
            bool isRestart = false;
            out[i] = restart::Rewrite(value, resetIndex, restartEnabled, isRestart);
            if (isRestart) { cuts++; continue; }
            low = value < low ? value : low;
            high = value > high ? value : high;
        }
        lowest = low;
        highest = high;
        restarts = cuts;
    }

#if !defined(_WIN32)
    __attribute__((target_clones("avx2", "default")))
#endif
    void SwapIndices16(const uint8_t* source, uint16_t* out, uint32_t count, uint16_t& lowest,
                       uint16_t& highest, uint32_t resetIndex, bool restartEnabled,
                       uint32_t& restarts)
    {
        SwapIndices(source, out, count, lowest, highest, resetIndex, restartEnabled,
                    restarts);
    }

#if !defined(_WIN32)
    __attribute__((target_clones("avx2", "default")))
#endif
    void SwapIndices32(const uint8_t* source, uint32_t* out, uint32_t count, uint32_t& lowest,
                       uint32_t& highest, uint32_t resetIndex, bool restartEnabled,
                       uint32_t& restarts)
    {
        SwapIndices(source, out, count, lowest, highest, resetIndex, restartEnabled,
                    restarts);
    }

    // Indices are big-endian in guest memory and the hardware reads them that
    // way; Vulkan does not. `lowest` and `highest` bound the window of the vertex
    // buffer the draw can reach.
    uint32_t WriteIndices(uint32_t address, uint32_t count, bool wide,
                          uint32_t& lowest, uint32_t& highest,
                          uint32_t resetIndex, bool restartEnabled, uint32_t& restarts)
    {
        // Copied afresh for every draw. One call is one draw, so a cache here
        // could only ever serve a later draw from an earlier draw's bytes, and
        // an index buffer the title rewrites within the frame -- its dynamic
        // geometry does -- would then be drawn twice from the first version.
        const uint32_t bytes = count * (wide ? 4 : 2);
        const uint32_t at = Allocate(bytes, kArenaIndices);
        if (at == UINT32_MAX) return at;
        const uint8_t* source = guest::Base() + address;
        if (g.drawRecord) NoteIndices(source, bytes);
        if (wide)
        {
            SwapIndices32(source, reinterpret_cast<uint32_t*>(g.arenaMapped + at), count,
                          lowest, highest, resetIndex, restartEnabled, restarts);
        }
        else
        {
            uint16_t low, high;
            SwapIndices16(source, reinterpret_cast<uint16_t*>(g.arenaMapped + at), count,
                          low, high, resetIndex, restartEnabled, restarts);
            lowest = low;
            highest = high;
        }
        if (lowest > highest) lowest = highest;
        return at;
    }
}

#endif  // PES17_HAVE_VULKAN
