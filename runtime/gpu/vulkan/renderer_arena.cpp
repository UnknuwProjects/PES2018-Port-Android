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
    // A draw's constants, vertex data and indices are copied here and addressed by
    // offset, and it is reset when the frame is submitted.
    uint32_t Allocate(uint32_t bytes, ArenaKind kind)
    {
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
            uint64_t fetchHits = 0, fetchRebuilds = 0;
            uint64_t fetchWrittenRefusals = 0, fetchUntrackedRefusals = 0;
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
                     "%llu hits of %llu (%.0f%%); fetch block %llu rebuilds, %llu reuses",
                     double(c.constBytesCopied) / double(frames) / 1024.0,
                     (unsigned long long)frames,
                     (unsigned long long)c.constHits, (unsigned long long)windows,
                     100.0 * double(c.constHits) / double(windows),
                     (unsigned long long)c.fetchRebuilds,
                     (unsigned long long)c.fetchHits);
            if (c.fetchWrittenRefusals || c.fetchUntrackedRefusals)
                LOGI("geometryprobe: fetch-block reuse refused %llu written, "
                     "%llu untracked in the last %llu frames; arena peak %u KB, "
                     "overflows %llu",
                     (unsigned long long)c.fetchWrittenRefusals,
                     (unsigned long long)c.fetchUntrackedRefusals,
                     (unsigned long long)frames, g.arenaPeak / 1024,
                     (unsigned long long)g.arenaOverflows);
            c.constBytesCopied = c.constHits = c.constMisses = 0;
            c.fetchHits = c.fetchRebuilds = 0;
            c.fetchWrittenRefusals = c.fetchUntrackedRefusals = 0;
        }

        // Four windows a stage, so draws alternating between two
        // materials do not copy each other's constants again. The arena is
        // reset by BeginFrame, which clears g.constantWindows; that flag is
        // the epoch sentinel here -- a copy below sets it, so finding it
        // clear with entries held means the arena moved on without us.
        struct WindowEntry
        {
            uint64_t stamp = 0;
            uint32_t base = 0, at = 0, count = 0;
            bool valid = false;
        };
        WindowEntry g_windowCache[2][4];
        uint32_t g_windowCursor[2]{};
        // Four fetch blocks, for the same reason as the four constant
        // windows: draws alternate between materials, and a single cached
        // block was rebuilt 255 times a frame in a match -- each rebuild
        // reassembles the block and revalidates or recopies every vertex
        // range it names. Each entry keeps its own ranges, validated the
        // same way before reuse (fetch_cache.h), so a wider cache is no
        // less safe than the single one was.
        struct FetchEntry
        {
            uint64_t stamp = 0;
            uint64_t range = 0;
            uint32_t subs[3]{};
            uint32_t at = 0;
            bool valid = false;
            std::vector<fetchcache::Range> ranges;
        };
        FetchEntry g_fetchCache[4];
        uint32_t g_fetchCursor = 0;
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
        // Four windows a stage either way: draws alternating between
        // materials otherwise recopy 4 KB constants each time (the
        // one-window cache hit only 47% in a match). Trim only changes
        // how much of a window is copied, never which copies are kept.
        if (!cache.valid)
            for (WindowEntry& entry : g_windowCache[slot]) entry.valid = false;
        for (const WindowEntry& entry : g_windowCache[slot])
        {
            // A copy holding at least `count` vec4 whose stamp still matches
            // over those vec4: a write inside them would have moved the
            // stamp past the copy's, and one past them is not read.
            if (entry.valid && entry.base == base && entry.count >= count &&
                entry.stamp == stamp)
            {
                g.arenaReused[kArenaConstants] += kWindowCount * 16;
                g_arenaCounters.constHits++;
                return entry.at;
            }
        }

        const uint32_t at = Allocate(kWindowCount * 16, kArenaConstants);
        if (at == UINT32_MAX) return at;
        std::memcpy(g.arenaMapped + at, &r.values[first], bytes);
        // Replace an empty place, else this base's stale copy, else round
        // the ring.
        WindowEntry* place = nullptr;
        for (WindowEntry& entry : g_windowCache[slot])
            if (!entry.valid || entry.base == base) { place = &entry; break; }
        if (!place) place = &g_windowCache[slot][g_windowCursor[slot]++ & 3];
        *place = { stamp, base, at, count, true };
        cache = { stamp, base, at, true, count };
        g_arenaCounters.constMisses++;
        g_arenaCounters.constBytesCopied += bytes;
        return at;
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

        // Booleans and loops resolve through their own stamp caches first:
        // a fetch-block hit must not hand back the previous draw's, which
        // the old single-entry hit did whenever only they had changed.
        const uint64_t boolStamp = r.StampOf(gpu::kConstantBaseBool, 8);
        if (g.booleans.valid && g.booleans.stamp == boolStamp)
        {
            g.arenaReused[kArenaConstants] += 8 * 4;
            out.booleans = g.booleans.at;
        }
        else
        {
            out.booleans = CopyIntoArena(&r.values[gpu::kConstantBaseBool], 8 * 4, kArenaConstants);
            if (out.booleans == UINT32_MAX) return out;
            g.booleans = { boolStamp, 0, out.booleans, true };
        }
        const uint64_t loopStamp = r.StampOf(gpu::kConstantBaseLoop, 32);
        if (g.loops.valid && g.loops.stamp == loopStamp)
        {
            g.arenaReused[kArenaConstants] += 32 * 4;
            out.loops = g.loops.at;
        }
        else
        {
            out.loops = CopyIntoArena(&r.values[gpu::kConstantBaseLoop], 32 * 4, kArenaConstants);
            if (out.loops == UINT32_MAX) return out;
            g.loops = { loopStamp, 0, out.loops, true };
        }

        // The assembled block depends on the fetch registers and on which groups
        // the shader reads, and the vertex copies it points at stay where they are
        // for the rest of the frame -- so an unchanged pair is the same block.
        // BeginFrame clears g.fetchBlock.valid; that flag is the epoch
        // sentinel for the four entries, as with the constant windows.
        if (!g.fetchBlock.valid)
            for (FetchEntry& entry : g_fetchCache) entry.valid = false;
        g.fetchBlock.valid = true;
        const uint64_t fetchStamp = r.StampOf(gpu::kConstantBaseFetch, 32 * 6);
        const uint64_t vertexRange = VertexRange(lowestVertex, highestVertex);
        // A rectangle list gets a copy of its own, with the corners it does not
        // carry written into it -- so it can never share one with another draw.
        FetchEntry* fetchHit = nullptr;
        fetchcache::Verdict fetchVerdict = fetchcache::Verdict::KeyChanged;
        if (!rectangles)
            for (FetchEntry& entry : g_fetchCache)
            {
                if (!entry.valid || entry.stamp != fetchStamp ||
                    entry.range != vertexRange ||
                    !std::equal(subs, subs + 3, entry.subs))
                    continue;
                fetchVerdict = fetchcache::Decide(
                    true, entry.ranges, [](const fetchcache::Range& range) {
                        if (range.shadow)
                            return gpu::watch::Serve(range.physical, range.bytes,
                                                     g.submissionSerial + 1,
                                                     CompletedSerial, g.frames);
                        if (range.stamp)
                            return gpu::watch::Unwritten(range.physical, range.bytes,
                                                         range.stamp);
                        const uint32_t va = kernel::FromPhysical(range.physical);
                        if (!va) return false;
                        const uint32_t* words =
                            reinterpret_cast<const uint32_t*>(guest::Base() + va);
                        return fetchcache::Signature(words, range.bytes / 4) ==
                               range.signature;
                    });
                if (fetchVerdict == fetchcache::Verdict::Reuse) fetchHit = &entry;
                break;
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
            g.arenaReused[kArenaConstants] += 96 * 16;
            g_arenaCounters.fetchHits++;
            out.fetch = fetchHit->at;
            out.ok = true;
            return out;
        }
        out.fetch = Allocate(96 * 16, kArenaConstants);
        if (out.fetch == UINT32_MAX) return out;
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

                // One copy serves the other fetch slots of THIS draw that name
                // the same buffer, and no draw after it. Nothing stamps a write
                // to guest memory the way the register file stamps its own, so a
                // copy made earlier in the frame cannot be told apart from one
                // the title has overwritten since -- and it does overwrite, into
                // a ring of dynamic geometry it reuses within the frame. Serving
                // that stale copy draws one mesh through another's indices,
                // which is a triangle stretched across the screen. Measured:
                // holding the copies for a whole frame saved 3 MB of the 12 MB
                // copied per frame here, and cost correctness for it.
                Made* found = nullptr;
                for (uint32_t i = 0; i < madeCount; i++)
                    if (made[i].address == (entry[0] & ~3u)) { found = &made[i]; break; }
                const bool covered = found && found->dwords && found->first <= first &&
                                     found->first + found->dwords >= last;
                if (covered)
                    g.arenaReused[kArenaVertices] += words * 4;
                else
                {
                    // A copy an earlier draw of this submission made of the same
                    // range, if the watch vouches that nothing has written it since.
                    const uint64_t copyKey = (uint64_t(physical) << 32) | first;
                    uint32_t at = UINT32_MAX;
                    uint64_t rangeStamp = 0;
                    if (auto it = g.vertexCopies.find(copyKey);
                        !g_noVertexReuse && it != g.vertexCopies.end() && it->second.words >= words &&
                        gpu::watch::Unwritten(physical + first * 4, words * 4, it->second.stamp))
                    {
                        at = it->second.at;
                        rangeStamp = it->second.stamp;
                        g.vertexBytesReused += words * 4;
                    }
                    else
                    {
                        // Never the union with what was cached: draws reaching into a
                        // shared heap from both ends would ratchet it out to the whole
                        // buffer, and every later miss would copy all of it.
                        const uint64_t stamp = (words * 4 >= 4096)
                            ? gpu::watch::Track(physical + first * 4, words * 4, CompletedSerial, g.frames) : 0;
                        at = CopyIntoArena(guest::Base() + va + first * 4, words * 4, kArenaVertices);
                        if (at == UINT32_MAX) return out;
                        rangeStamp = stamp;
                        g.vertexBytesCopied += words * 4;
                        if (stamp) g.vertexCopies[copyKey] = { words, at, stamp };
                    }
                    const uint64_t signature = rangeStamp
                        ? 0
                        : fetchcache::Signature(
                              reinterpret_cast<const uint32_t*>(
                                  guest::Base() + va + first * 4),
                              words);
                    noteRange({physical + first * 4, words * 4, rangeStamp,
                               signature});
                    if (!found) found = &made[madeCount++];
                    *found = { entry[0] & ~3u, at - first * 4, first, words };
                }
                entry[0] = (found->base - g.arenaBase) | type;   // from the slot's window
            }
        }

        std::memcpy(g.arenaMapped + out.fetch, fetch, sizeof fetch);
        if (fetchCacheable)
        {
            FetchEntry* place = nullptr;
            for (FetchEntry& entry : g_fetchCache)
                if (!entry.valid ||
                    (entry.stamp == fetchStamp && entry.range == vertexRange &&
                     std::equal(subs, subs + 3, entry.subs)))
                { place = &entry; break; }
            if (!place) place = &g_fetchCache[g_fetchCursor++ & 3];
            place->stamp = fetchStamp;
            place->range = vertexRange;
            std::copy(subs, subs + 3, place->subs);
            place->at = out.fetch;
            place->valid = true;
            place->ranges.swap(fetchRanges);
        }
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
