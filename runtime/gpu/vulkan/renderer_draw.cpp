// A draw: the render target and pass it goes into, its constants and
// textures, the fixed-function state, and the command itself.
#include "renderer_state.h"
#include "../../diagnostics.h"
#include "texture_cache.h"
#include "../texture.h"
#include "../../guest.h"
#include "../../kernel/physical.h"
#include "../../log.h"
#include "../../env.h"
#include "../internal.h"
#include "../xe/memexport.h"
#include "framegen.h"
#include "hud_fit.h"
#include "ambient_cull.h"
#include "load_cuts.h"
#include "primitive_restart.h"
#include "ball_draw.h"
#include "../../cheats.h"
#include <atomic>

#include <algorithm>
#include <bit>
#include <cstdarg>
#include "../../kernel/kernel.h"
#include "../../guest_memory.h"
#include <cmath>
#include <unistd.h>
#include <sys/stat.h>
#include <string>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

#ifdef PES17_ANDROID
#include "../../android/android.h"
#endif

#ifdef PES17_HAVE_VULKAN

namespace vk::renderer::detail
{
    // `adb shell touch .../files/dump_frame`: the next frame's draws are written
    // to the log, one line each, with every texture they sample -- what a
    // screenshot cannot say about a screen that looks wrong.
    bool g_dumpDraws = false;
    std::vector<uint64_t> g_skipPixelShaders;

    // The seated crowd (docs/PORTING.md "Crowd, second pass"): the person shader that draws its
    // sprite atlas, the two billboard passes into the G-buffers, and the full-screen composite
    // that lights them. Only the composite's prefix was ever written down, so all four are
    // matched on their high bits.
    static bool g_crowdFlipped = false;
    // Live (the pause panel): the mode can change mid-match, so both crowd
    // switches are loaded where they already run per draw / per resolve.
    // A live mode change drops the atlas readiness below -- the retained
    // copy is from before the change, and the first reduced frame after
    // it must draw and resolve in full rather than sample that stale copy
    // (or suppress the resolve that would refresh it). The
    // PES17_CROWD_ALTERNATE flip is not a mode change for this: it is the
    // A/B measurement itself, and clearing under it would change what it
    // measures, so only the two live switches are tracked.
    static bool g_crowdAtlasReady[2] = {};
    static int g_crowdModeSeen = -1;   // 0 full, 1 reduced, 2 off
    static void NoteCrowdMode(bool off, bool reduced)
    {
        const int mode = off ? 2 : reduced ? 1 : 0;
        if (mode == g_crowdModeSeen) return;
        const bool changed = g_crowdModeSeen >= 0;
        g_crowdModeSeen = mode;
        if (!changed) return;
        g_crowdAtlasReady[0] = g_crowdAtlasReady[1] = false;
        LOGI("renderer: crowd mode changed live to %s; atlas readiness cleared",
             off ? "off" : reduced ? "reduced" : "full");
    }
    // Hide the referee / linesmen (panel > Cheats): their geometry is
    // identified by where it stands (cheats.h) and its draws dropped
    // here, before they cost the recorder or the GPU anything. The model
    // translation is the w of the first and third vertex constants.
    bool OfficialDrawDropped(const gpu::RegisterFile& r, const DrawCall& call)
    {
        static env::LiveValue& referee = env::Live("PES17_HIDE_REFEREE");
        static env::LiveValue& linesmen = env::Live("PES17_HIDE_LINESMEN");
        const bool hideReferee = env::LiveFlag(referee);
        const bool hideLinesmen = env::LiveFlag(linesmen);
        if (!hideReferee && !hideLinesmen) return false;
        const uint32_t base = r[gpu::SQ_VS_CONST] & 0x1FF;
        const float x = std::bit_cast<float>(r[gpu::kConstantBaseAlu + 4 * base + 3]);
        const float z = std::bit_cast<float>(r[gpu::kConstantBaseAlu + 4 * (base + 2) + 3]);
        static cheats::Officials officials;
        return officials.Drop(g.frames, call.indexed, call.indexCount,
                              call.indexAddress, x, z, hideReferee, hideLinesmen);
    }
    bool CrowdOff()
    {
        static env::LiveValue& base = env::Live("PES17_NO_CROWD");
        static env::LiveValue& reduced = env::Live("PES17_CROWD_REDUCED");
        const bool baseOff = env::LiveFlag(base);
        NoteCrowdMode(baseOff, env::LiveFlag(reduced));
        return baseOff != g_crowdFlipped;
    }
    // Reduced crowd (PES17_CROWD_REDUCED, Settings > Graphics > Stadium crowd,
    // master switch on the pause panel's Testing tab): only the person-sprite
    // atlas is drawn on even frames and dropped on odd ones. The billboards
    // and the composite still draw every frame, sampling the retained atlas
    // copy, so the crowd is present every frame with its poses updating at
    // half the frame rate. Dropping every pass on odd frames left the stands
    // black on those frames (the composite is what lights them, and the
    // G-buffers and stencil mask are rebuilt each frame), which flickered.
    bool CrowdReduced()
    {
        static env::LiveValue& base = env::Live("PES17_NO_CROWD");
        static env::LiveValue& reduced = env::Live("PES17_CROWD_REDUCED");
        const bool on = env::LiveFlag(reduced);
        NoteCrowdMode(env::LiveFlag(base), on);
        return on;
    }
    // The atlas resolves to these guest addresses (docs/PORTING.md "Crowd,
    // second pass"). Each address keeps its own retained copy, so readiness
    // is per address: one atlas landing says nothing about the other. A
    // copy counts as ready only once its resolve has actually been
    // recorded (NoteCrowdAtlasResolveRecorded, from the resolve path) --
    // an attempt that finds no source surface or no destination image
    // records nothing and must not mark anything retained. On an odd
    // reduced frame a ready address's resolve is suppressed, so the
    // guest's clear of the atlas target cannot overwrite the retained
    // copy the billboards sample. The person-sprite draw is dropped only
    // when BOTH copies are ready; while either is not, the draw runs, so
    // a not-ready address's resolve -- which is let through to make it
    // ready -- copies freshly drawn sprites, never the bare clear, over
    // whatever it held. A crowd first appearing on an odd frame therefore
    // still draws and resolves in full. (g_crowdAtlasReady is declared
    // with the mode switches above, which clear it on a live change.)
    int CrowdAtlasIndex(uint32_t destination)
    {
        return destination == 0x06C50000u ? 0 : destination == 0x06EA0000u ? 1 : -1;
    }
    bool SuppressCrowdAtlasResolve(uint32_t destination)
    {
        const int index = CrowdAtlasIndex(destination);
        if (index < 0) return false;
        if (CrowdOff()) return true;
        // CrowdReduced() first, ready second: the call is what notices a
        // live mode change and clears readiness, so it must run even
        // when this address is not ready yet.
        if (CrowdReduced() && (g.frames & 1) && g_crowdAtlasReady[index])
        {
            static bool told = false;
            if (!told) { told = true; LOGI("renderer: crowd atlas retained on odd frames"); }
            return true;
        }
        return false;
    }
    void NoteCrowdAtlasResolveRecorded(uint32_t destination)
    {
        const int index = CrowdAtlasIndex(destination);
        if (index >= 0) g_crowdAtlasReady[index] = true;
    }
    bool CrowdAtlasDrawDropped(uint64_t pixelHash)
    {
        return CrowdReduced() && (g.frames & 1) &&
               g_crowdAtlasReady[0] && g_crowdAtlasReady[1] &&
               (pixelHash >> 32) == 0xAB28D67Aull;
    }
    void LogCrowdMode()
    {
        const int testing = env::LiveState("PES17_TESTING_CROWD_REDUCED");
        LOGI("renderer: crowd %s; testing reduced-crowd switch %s",
             CrowdOff() ? "off" : CrowdReduced() ? "reduced (sprite atlas every other frame)" : "full",
             testing == 0 ? "unset" : testing == 2 ? "on" : "off");
    }
    void FlipCrowdEvery()
    {
        static const uint64_t every = env::Number("PES17_CROWD_ALTERNATE", 0);
        if (every && g.frames && g.frames % every == 0) g_crowdFlipped = !g_crowdFlipped;
    }

    bool IsCrowdShader(uint64_t hash)
    {
        return (hash >> 40) == 0xB4BBEAull || (hash >> 40) == 0x70F64Aull ||
               (hash >> 40) == 0x4934ECull || (hash >> 32) == 0xAB28D67Aull;
    }

    // Ambient culling (ambient_cull.h): cameramen, staff, boards and
    // flags, dropped by exact verified fingerprint. Stage A the table is
    // empty and nothing is culled; the switch (Testing tab, off by
    // default) runs the census instead -- candidate scene draws counted
    // by (vertex shader, pixel shader, index count), the top tuples
    // logged every 600 swaps beside what was culled, so a fingerprint is
    // admitted from a real run's numbers. Off, the draw path pays one
    // live-flag load and nothing here runs.
    bool AmbientCullOn()
    {
        // Live (the pause panel's Testing tab): loaded per draw, so the
        // census / cull starts or stops on the next draw. The counters
        // simply pause while it is off.
        static env::LiveValue& on = env::Live("PES17_TESTING_AMBIENT_CULL");
        return env::LiveFlag(on);
    }
    void LogAmbientCullMode()
    {
        const int testing = env::LiveState("PES17_TESTING_AMBIENT_CULL");
        LOGI("renderer: ambient cull (Testing) %s; testing ambient-cull switch %s; "
             "%zu verified fingerprints%s",
             AmbientCullOn() ? "on" : "off",
             testing == 0 ? "unset" : testing == 2 ? "on" : "off",
             ambientcull::kVerified.size(),
             ambientcull::kVerified.empty() ? " (census only, nothing culled)" : "");
    }
    // One report window (600 swaps), reset as each line is printed, so a
    // line describes the match it was taken in rather than the menus
    // before it.
    struct AmbientCensusKey
    {
        uint64_t vertexShader, pixelShader;
        uint32_t indexCount;
        // Part of the tuple, as in a fingerprint: an auto draw's count is
        // a vertex count, so the same shaders and number indexed and not
        // are different meshes and must not merge in the census.
        bool indexed;
        bool operator==(const AmbientCensusKey&) const = default;
    };
    struct AmbientCensusHash
    {
        size_t operator()(const AmbientCensusKey& key) const
        {
            uint64_t hash = key.vertexShader * 0x9E3779B97F4A7C15ull;
            hash ^= key.pixelShader + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
            hash ^= uint64_t(key.indexCount) + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
            hash ^= uint64_t(key.indexed ? 1 : 0) + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
            return size_t(hash);
        }
    };
    struct AmbientCensusEntry
    {
        uint64_t draws = 0, colourDraws = 0, depthOnlyDraws = 0;
    };
    // The map is capped: a window that names more tuples than this is
    // counting something that is not staff, and the overflow counter
    // says so instead of the map growing under a match.
    static constexpr size_t kAmbientCensusCap = 256;
    static std::unordered_map<AmbientCensusKey, AmbientCensusEntry, AmbientCensusHash>
        g_ambientCensus;
    static uint64_t g_ambientSwaps = 0;
    static uint64_t g_ambientCandidateUnculled = 0, g_ambientCensusOverflow = 0;
    static uint64_t g_ambientCulledColour = 0, g_ambientCulledDepthOnly = 0;
    static uint64_t g_ambientCulledIndices = 0, g_ambientCapRefused = 0;
    static uint64_t g_ambientCulledByCategory[5] = {};
    static uint32_t g_ambientMaxCulledPerFrame = 0, g_ambientCulledThisFrame = 0;
    static uint64_t g_ambientFrame = UINT64_MAX;
    static ambientcull::FrameBudget g_ambientBudget;

    // True when this draw is culled. Beside the crowd drop, before the
    // recorder or the GPU see it; the target's height is the scissor's
    // reach, the same estimate the target sizing below starts from.
    bool AmbientCullDraw(const gpu::RegisterFile& r, const DrawCall& call)
    {
        if (g_ambientFrame != g.frames)
        {
            g_ambientFrame = g.frames;
            g_ambientMaxCulledPerFrame =
                std::max(g_ambientMaxCulledPerFrame, g_ambientCulledThisFrame);
            g_ambientCulledThisFrame = 0;
            g_ambientBudget.Reset();
        }
        VkRect2D scissor{};
        ScissorOf(r, scissor);
        const ambientcull::Draw draw{
            call.vertexHash, call.pixelHash, call.indexCount, call.primitive,
            call.indexed,
            std::min(gpu::SurfaceInfo{ r[gpu::RB_SURFACE_INFO] }.Pitch(), 2048u),
            uint32_t(std::max(scissor.offset.y, 0)) + scissor.extent.height,
            (r[gpu::RB_COLOR_MASK] & 0xFFFFu) != 0,
            gpu::DepthControl{ r[gpu::RB_DEPTHCONTROL] }.ZWrite(),
        };
        const ambientcull::Category category = ambientcull::Classify(draw);
        if (category != ambientcull::Category::None)
        {
            if (!g_ambientBudget.TryCull(draw.indexCount))
            {
                g_ambientCapRefused++;
                g_ambientCandidateUnculled++;
                return false;
            }
            if (draw.colourWrite) g_ambientCulledColour++;
            else g_ambientCulledDepthOnly++;
            g_ambientCulledIndices += draw.indexCount;
            g_ambientCulledByCategory[size_t(category)]++;
            g_ambientCulledThisFrame++;
            return true;
        }
        if (!ambientcull::IsCandidate(draw)) return false;
        g_ambientCandidateUnculled++;
        const AmbientCensusKey key{ draw.vertexShader, draw.pixelShader, draw.indexCount,
                                    draw.indexed };
        auto found = g_ambientCensus.find(key);
        if (found == g_ambientCensus.end())
        {
            if (g_ambientCensus.size() >= kAmbientCensusCap)
            {
                g_ambientCensusOverflow++;
                return false;
            }
            found = g_ambientCensus.emplace(key, AmbientCensusEntry{}).first;
        }
        AmbientCensusEntry& entry = found->second;
        entry.draws++;
        if (draw.colourWrite) entry.colourDraws++;
        else entry.depthOnlyDraws++;
        return false;
    }

    // The 600-swap report. Rides NoteHudSwap below -- the one swap hook
    // this file already has -- rather than asking the resolve side for
    // another.
    void AmbientCullNoteSwap()
    {
        if (!AmbientCullOn() || ++g_ambientSwaps % 600) return;
        g_ambientMaxCulledPerFrame =
            std::max(g_ambientMaxCulledPerFrame, g_ambientCulledThisFrame);
        LOGI("renderer: ambient cull last 600 swaps: culled %llu colour, %llu depth-only "
             "(%llu indices; cameraman %llu, staff %llu, bill %llu, flag %llu; "
             "max %u/frame, %llu refused by the frame cap); %llu candidate draws "
             "unculled, %zu census tuples%s",
             (unsigned long long)g_ambientCulledColour,
             (unsigned long long)g_ambientCulledDepthOnly,
             (unsigned long long)g_ambientCulledIndices,
             (unsigned long long)g_ambientCulledByCategory[size_t(ambientcull::Category::Cameraman)],
             (unsigned long long)g_ambientCulledByCategory[size_t(ambientcull::Category::Staff)],
             (unsigned long long)g_ambientCulledByCategory[size_t(ambientcull::Category::Bill)],
             (unsigned long long)g_ambientCulledByCategory[size_t(ambientcull::Category::Flag)],
             g_ambientMaxCulledPerFrame,
             (unsigned long long)g_ambientCapRefused,
             (unsigned long long)g_ambientCandidateUnculled,
             g_ambientCensus.size(),
             g_ambientCensusOverflow ? " (census capped, overflow counted below)" : "");
        if (g_ambientCensusOverflow)
            LOGI("renderer: ambient census overflow: %llu candidate draws past the %zu-tuple cap",
                 (unsigned long long)g_ambientCensusOverflow, kAmbientCensusCap);
        // The candidates, most-drawn first: vs/ps/indexCount with the
        // indexed flag as an i1/i0 suffix, draws in the window, and the
        // colour/depth-only split that says which passes a fingerprint
        // would have to name.
        std::vector<std::pair<AmbientCensusKey, AmbientCensusEntry>> tuples(
            g_ambientCensus.begin(), g_ambientCensus.end());
        std::sort(tuples.begin(), tuples.end(),
                  [](const auto& a, const auto& b) { return a.second.draws > b.second.draws; });
        std::string top;
        char item[112];
        for (size_t i = 0; i < tuples.size() && i < 25; i++)
        {
            const AmbientCensusKey& key = tuples[i].first;
            const AmbientCensusEntry& entry = tuples[i].second;
            std::snprintf(item, sizeof item,
                          " %016llX/%016llX/%u i%d x%llu (c%llu d%llu)",
                          (unsigned long long)key.vertexShader,
                          (unsigned long long)key.pixelShader, key.indexCount,
                          key.indexed ? 1 : 0,
                          (unsigned long long)entry.draws,
                          (unsigned long long)entry.colourDraws,
                          (unsigned long long)entry.depthOnlyDraws);
            top += item;
        }
        if (!top.empty())
            LOGI("renderer: ambient census top tuples (vs/ps/indices indexed):%s", top.c_str());
        g_ambientCensus.clear();
        g_ambientCandidateUnculled = g_ambientCensusOverflow = 0;
        g_ambientCulledColour = g_ambientCulledDepthOnly = 0;
        g_ambientCulledIndices = g_ambientCapRefused = 0;
        for (uint64_t& count : g_ambientCulledByCategory) count = 0;
        g_ambientMaxCulledPerFrame = 0;
        // The swap is the frame boundary: the next frame starts with a
        // fresh budget and count, not this window's last frame folded in.
        g_ambientCulledThisFrame = 0;
        g_ambientBudget.Reset();
    }

    // Primitive-restart census (primitive_restart.h): how many draws
    // leave the guest's strip cut on, and how many cuts their index
    // lists actually carry, by primitive. The black stretched
    // triangles reported after a goal are what a cut fetched as a
    // vertex looks like; this line says whether the title cuts its
    // strips at all, and in which passes, from the next log alone.
    static uint64_t g_restartDraws[16] = {};
    static uint64_t g_restartCuts[16] = {};
    static uint64_t g_restartSwaps = 0;
    void NotePrimitiveRestart(uint32_t primitive, uint32_t resetIndex, uint32_t cuts,
                              uint64_t vertexHash, uint32_t indexCount)
    {
        if (primitive >= 16) return;
        static bool told[16] = {};
        if (!told[primitive])
        {
            told[primitive] = true;
            LOGI("renderer: primitive restart first seen on primitive %u "
                 "(reset index %u, %u cuts in %u indices, vs %016llX)",
                 primitive, resetIndex & 0xFFFFFFu, cuts, indexCount,
                 (unsigned long long)vertexHash);
        }
        g_restartDraws[primitive]++;
        g_restartCuts[primitive] += cuts;
    }
    void PrimitiveRestartNoteSwap()
    {
        if (++g_restartSwaps % 600) return;
        bool any = false;
        for (uint32_t p = 0; p < 16; p++) any = any || g_restartDraws[p];
        if (!any) return;
        std::string line;
        char item[96];
        for (uint32_t p = 0; p < 16; p++)
        {
            if (!g_restartDraws[p]) continue;
            const char* name = gpu::PrimitiveName(p);
            std::snprintf(item, sizeof item, " %s %llu draws/%llu cuts;",
                          name ? name : "unknown",
                          (unsigned long long)g_restartDraws[p],
                          (unsigned long long)g_restartCuts[p]);
            line += item;
            g_restartDraws[p] = g_restartCuts[p] = 0;
        }
        LOGI("renderer: primitive restart last 600 swaps:%s", line.c_str());
    }

    // Undistorted interface (hud_fit.h): classified interface draws are
    // pre-shrunk about the frame's centre so the presenter's relative
    // stretch under PES17_ASPECT -- a quarter wide on a 20:9 phone, a
    // quarter narrow on a 4:3 tablet -- lands them at their authored
    // proportions in a centred 16:9 area. Off by default (the Testing
    // tab's switch); off, or with no aspect pair to compensate (16:9,
    // widescreen off, fill-screen), nothing here runs and every draw is
    // exactly as before. Classification arms only after the title
    // resolves the finished screen into its 1280x720 blur copy, the
    // resolve it makes before drawing the interface, so the 3D picture
    // and the post chain keep covering the screen whole. What
    // classification cannot name is counted by shader hash and logged,
    // and known candidates it refuses by reason, so coverage is measured
    // from a run rather than claimed.
    bool HudFitOn()
    {
        // Live (the pause panel's Testing tab), loaded per draw.
        static env::LiveValue& on = env::Live("PES17_TESTING_HUD_FIT");
        return env::LiveFlag(on);
    }
    const hudfit::Correction& HudFitCorrection()
    {
        // The aspect is a boot value (the cameras are composed for it);
        // fill-screen is live in the presenter, so the correction is
        // recomputed when its live value moves -- fill on stands the
        // correction down, fill off brings it back, next draw either way.
        static const double aspect = env::Real("PES17_ASPECT");
        static env::LiveValue& fill = env::Live("PES17_FILL_SCREEN");
        static hudfit::Correction correction;
        static int fillSeen = -1;
        const int fillNow = env::LiveFlag(fill) ? 1 : 0;
        if (fillNow != fillSeen)
        {
            fillSeen = fillNow;
            correction = hudfit::CorrectionFor(aspect, fillNow != 0);
        }
        return correction;
    }
    bool HudFitActive() { return HudFitOn() && HudFitCorrection().active; }
    static bool g_hudArmed = false;
    // The last two distinct front buffers the swap named: the title
    // alternates between two, and either one's resolve must not arm the
    // next frame -- remembering only the latest let the other's resolve
    // through as the pre-interface copy.
    static uint32_t g_hudFrontBuffers[2] = {};
    static uint64_t g_hudArmedFrames = 0, g_hudSwaps = 0;
    static uint64_t g_hudCorrected[3] = {};   // sprite, panel, line
    static uint64_t g_hudUnarmedSprites = 0, g_hudUnclassified = 0;
    static uint64_t g_hudRefused[9] = {};   // by hudfit::Reject, known candidates only
    static std::unordered_map<uint64_t, uint64_t> g_hudUnclassifiedShaders;
    void LogHudFitMode()
    {
        const hudfit::Correction& correction = HudFitCorrection();
        LOGI("renderer: HUD fit (Testing) %s (PES17_TESTING_HUD_FIT=%d); aspect %.4f, fill %s; "
             "correction x%.3f y%.3f%s; coverage: interface sprite, stencil-panel and line draws "
             "after the pre-interface resolve only, post/fade draws untouched",
             HudFitOn() ? "on" : "off", HudFitOn() ? 1 : 0, env::Real("PES17_ASPECT"),
             env::LiveFlag("PES17_FILL_SCREEN") ? "on" : "off",
             correction.scaleX, correction.scaleY,
             HudFitOn() && !correction.active ? " (inactive: no aspect pair to compensate)" : "");
    }
    void NoteHudResolve(uint32_t destination, uint32_t width, uint32_t height,
                        uint32_t destX, uint32_t destY, bool floatSource)
    {
        if (!HudFitActive() || g_hudArmed) return;
        if (!hudfit::IsPreInterfaceResolve(width, height, destX, destY, floatSource,
                                           destination == g_hudFrontBuffers[0] ||
                                           destination == g_hudFrontBuffers[1]))
            return;
        g_hudArmed = true;
        g_hudArmedFrames++;
        static bool told = false;
        if (!told)
        {
            told = true;
            LOGI("renderer: HUD fit armed by the pre-interface resolve to %08X", destination);
        }
    }
    void NoteHudSwap(uint32_t frontBuffer)
    {
        AmbientCullNoteSwap();
        PrimitiveRestartNoteSwap();
        const uint32_t front = frontBuffer & ~0xFFFu;
        if (front && front != g_hudFrontBuffers[0])
        {
            g_hudFrontBuffers[1] = g_hudFrontBuffers[0];
            g_hudFrontBuffers[0] = front;
        }
        g_hudArmed = false;
        if (!HudFitActive() || ++g_hudSwaps % 600) return;
        // The coverage, stated: what was corrected, in how many frames the
        // resolve armed it at all, and which shaders drew after it
        // uncorrected -- the list a wider classification would be built
        // from, with counts so a fade is not mistaken for the scorebug.
        std::vector<std::pair<uint64_t, uint64_t>> shaders(
            g_hudUnclassifiedShaders.begin(), g_hudUnclassifiedShaders.end());
        std::sort(shaders.begin(), shaders.end(),
                  [](const auto& a, const auto& b) { return a.second > b.second; });
        std::string top;
        char item[48];
        for (size_t i = 0; i < shaders.size() && i < 6; i++)
        {
            std::snprintf(item, sizeof item, " %016llX:%llu",
                          (unsigned long long)shaders[i].first,
                          (unsigned long long)shaders[i].second);
            top += item;
        }
        LOGI("renderer: HUD fit corrected %llu sprite, %llu panel, %llu line draws; armed in "
             "%llu of %llu frames; %llu sprite draws before the resolve, %llu unclassified "
             "draws after it; refused candidates: unarmed %llu, target %llu, depth-write %llu, "
             "depth-test %llu, full-frame %llu, colour-mask %llu, clear %llu%s%s",
             (unsigned long long)g_hudCorrected[0], (unsigned long long)g_hudCorrected[1],
             (unsigned long long)g_hudCorrected[2], (unsigned long long)g_hudArmedFrames,
             (unsigned long long)g_hudSwaps, (unsigned long long)g_hudUnarmedSprites,
             (unsigned long long)g_hudUnclassified,
             (unsigned long long)g_hudRefused[size_t(hudfit::Reject::Unarmed)],
             (unsigned long long)g_hudRefused[size_t(hudfit::Reject::Target)],
             (unsigned long long)g_hudRefused[size_t(hudfit::Reject::DepthWrite)],
             (unsigned long long)g_hudRefused[size_t(hudfit::Reject::DepthTest)],
             (unsigned long long)g_hudRefused[size_t(hudfit::Reject::FullFrame)],
             (unsigned long long)g_hudRefused[size_t(hudfit::Reject::ColourMask)],
             (unsigned long long)g_hudRefused[size_t(hudfit::Reject::Clear)],
             top.empty() ? "" : "; shaders:", top.c_str());
    }
    uint32_t g_drawLo = 0, g_drawHi = 0xFFFFFFFFu, g_frameDraw = 0;
    bool g_noVertexReuse = false;

    uint64_t SampleGuestMemory(uint32_t address, uint32_t bytes)
    {
        const uint32_t va = kernel::FromPhysical(address);
        if (!va || bytes < 1024) return 0;
        const uint8_t* at = guest::Base() + va;
        constexpr uint32_t kWords = 256;
        const uint64_t step = std::max<uint64_t>(4, (uint64_t(bytes) / kWords) & ~3ull);
        uint64_t sum = 0xCBF29CE484222325ull;
        for (uint32_t i = 0; i < kWords && uint64_t(i) * step + 4 <= bytes; i++)
        {
            uint32_t word;
            std::memcpy(&word, at + uint64_t(i) * step, 4);
            sum = (sum ^ word) * 0x100000001B3ull;
        }
        return sum | 1;
    }
    bool g_noWriteBackCap = false;
    bool g_dumpHeaders = false;
    uint32_t g_dumpIndex = 0;

    bool DumpRequested()
    {
#ifdef PES17_ANDROID
        const std::string trigger = android::GetPaths().external + "/dump_frame";
        if (access(trigger.c_str(), F_OK) != 0) return false;
        unlink(trigger.c_str());
        return true;
#else
        return false;
#endif
    }

    // ---- the skip report (State::skipRing) ----
    // A draw a frame loses for want of a pipeline is one event. The two things a
    // reporter's log has to answer are which surface it was, and whether the
    // pipeline was one the shader cache was supposed to have built already. A
    // surface under 640 wide is composed once and may never be drawn again: lost
    // there, a player is black for the rest of the match. A frame-sized one is a
    // hole the player sees. Neither leaves a trace past Skip()'s first and
    // 5,000th line, so every one is counted here, the first of each pair logged.
    void NoteSkippedDraw(const PipelineKey& key, const Target& target)
    {
        State::SkipEvent event;
        event.frame = event.lastFrame = g.frames;
        event.vertexShader = key.vertexShader;
        event.pixelShader = key.pixelShader;
        event.draws = target.draws;
        event.framesWithColour = target.framesWithColour;
        event.colourDrawsThisFrame = target.colourDrawsThisFrame;
        event.width = target.width;
        event.height = target.height;
        event.tile = target.tile;
        event.pitch = target.pitch;
        event.guestFormat = target.guestFormat;
        event.samples = uint32_t(target.samples);
        event.queue = WarmupQueueLength();
        event.large = target.width >= 640;
        event.recorded = g.recordedKeys.find(key) != g.recordedKeys.end();

        // The ring: the same draw repeated is one entry with a count, so a skip
        // that floods every frame does not sweep the rest out of it. Full, the
        // oldest event that is not a frame-sized surface nothing has drawn into
        // yet goes first: that composition is the one a title does once.
        const auto same = [](const State::SkipEvent& a, const State::SkipEvent& b) {
            return a.vertexShader == b.vertexShader && a.pixelShader == b.pixelShader &&
                   a.guestFormat == b.guestFormat && a.samples == b.samples && a.large == b.large &&
                   a.tile == b.tile && a.pitch == b.pitch && a.width == b.width &&
                   a.height == b.height && a.draws == b.draws;
        };
        if (g.skipRingCount && same(g.skipRing[g.skipRingNewest], event))
        {
            State::SkipEvent& merged = g.skipRing[g.skipRingNewest];
            ++merged.count;
            merged.lastFrame = event.frame;
            // The ring is the on-demand dump's copy: it must say what the
            // surface looks like now, not when the entry was first made.
            merged.framesWithColour = event.framesWithColour;
            merged.colourDrawsThisFrame = event.colourDrawsThisFrame;
        }
        else
        {
            uint32_t slot = g.skipRingCount;
            if (slot >= State::kSkipRing)
            {
                slot = UINT32_MAX;
                for (uint32_t i = 0; i < State::kSkipRing; i++)
                {
                    if (g.skipRing[i].large && g.skipRing[i].draws == 0) continue;
                    if (slot == UINT32_MAX || g.skipRing[i].lastFrame < g.skipRing[slot].lastFrame)
                        slot = i;
                }
                // Everything in it is one of those: the oldest goes.
                if (slot == UINT32_MAX)
                {
                    slot = 0;
                    for (uint32_t i = 1; i < State::kSkipRing; i++)
                        if (g.skipRing[i].lastFrame < g.skipRing[slot].lastFrame) slot = i;
                }
            }
            else ++g.skipRingCount;
            g.skipRing[slot] = event;
            g.skipRingNewest = slot;
        }

        // This window's counts: what the 600-swap line prints beside `skipped:`.
        ++g.skipClasses[{ event.large, event.guestFormat, event.samples }];

        // The first of each (pipeline key x class). A frame-sized surface with no
        // draws is exempt from the cap: a rejection that never memoises comes
        // back every frame, and it is the entry that says the port declines a
        // pipeline the title needs.
        const auto found = g.skipPairs.try_emplace(State::SkipPair{ event.vertexShader,
            event.pixelShader, event.guestFormat, event.samples, event.large });
        State::SkipFirst& first = found.first->second;
        if (found.second)
        {
            first.firstFrame = event.frame;
            first.width = event.width;
            first.height = event.height;
            first.tile = event.tile;
            first.pitch = event.pitch;
            first.draws = event.draws;
            first.queue = event.queue;
            first.recorded = event.recorded;
        }
        else
        {
            // This pair has been skipped before: the periodic table says so
            // beside the count, so a one-off and a key that came back read
            // differently.
            first.tried = true;
        }
        ++first.count;
        first.lastFrame = event.frame;
        // Refreshed every time, so the periodic table reports the surface as it
        // is now rather than as it was when first skipped.
        first.framesWithColour = event.framesWithColour;
        first.colourDrawsThisFrame = event.colourDrawsThisFrame;
        const bool exempt = event.large && event.draws == 0;
        if (found.second && (exempt || g.skipLogged < State::kSkipLogged))
        {
            if (!exempt) ++g.skipLogged;
            LOGW("renderer: skip: %s %ux%u fmt %u samples %u key %016llX/%016llX draws %llu"
                 " tile %u pitch %u q %u rec %u framesColour %llu colourDraws %llu (x%llu)",
                 event.large ? "large" : "small", event.width, event.height, event.guestFormat,
                 event.samples, (unsigned long long)event.vertexShader,
                 (unsigned long long)event.pixelShader, (unsigned long long)event.draws,
                 event.tile, event.pitch, event.queue, event.recorded ? 1u : 0u,
                 (unsigned long long)event.framesWithColour,
                 (unsigned long long)event.colourDrawsThisFrame, (unsigned long long)first.count);
        }
    }

    std::string SkipClassSummary()
    {
        std::string out;
        for (const auto& [cls, count] : g.skipClasses)
        {
            const char* name = gpu::ColorTargetFormatName(cls.guestFormat);
            char item[72];
            std::snprintf(item, sizeof item, "%s/%s/%u x%llu", cls.large ? "large" : "small",
                          name ? name : "?", cls.samples, (unsigned long long)count);
            if (!out.empty()) out += ' ';
            out += item;
        }
        return out;
    }

    void DumpSkipDiagnostics(const char* why, bool ring)
    {
        const std::string classes = SkipClassSummary();
        LOGW("skip: dump (%s): %u in the ring, %zu pairs, %u logged; window classes:%s", why,
             g.skipRingCount, g.skipPairs.size(), g.skipLogged,
             classes.empty() ? " none" : classes.c_str());
        if (ring)
        {
            // Oldest first: every event the ring still holds, the one surface and
            // pipeline it was, and the frame it first and last came in.
            std::vector<const State::SkipEvent*> events;
            events.reserve(g.skipRingCount);
            for (uint32_t i = 0; i < g.skipRingCount; i++) events.push_back(&g.skipRing[i]);
            std::sort(events.begin(), events.end(), [](const State::SkipEvent* a, const State::SkipEvent* b) {
                return a->frame != b->frame ? a->frame < b->frame : a->lastFrame < b->lastFrame;
            });
            for (const State::SkipEvent* e : events)
                LOGW("skip:   frame %llu..%llu x%llu %s %ux%u fmt %u samples %u"
                     " key %016llX/%016llX draws %llu tile %u pitch %u q %u rec %u"
                     " framesColour %llu colourDraws %llu",
                     (unsigned long long)e->frame, (unsigned long long)e->lastFrame,
                     (unsigned long long)e->count, e->large ? "large" : "small", e->width,
                     e->height, e->guestFormat, e->samples, (unsigned long long)e->vertexShader,
                     (unsigned long long)e->pixelShader, (unsigned long long)e->draws, e->tile,
                     e->pitch, e->queue, e->recorded ? 1u : 0u,
                     (unsigned long long)e->framesWithColour,
                     (unsigned long long)e->colourDrawsThisFrame);
        }
        // The first of each pair, newest first, capped so the periodic copy stays
        // short: the frame it came in first is what says whether it still does.
        struct Row { State::SkipPair pair; State::SkipFirst first; };
        std::vector<Row> rows;
        rows.reserve(g.skipPairs.size());
        for (const auto& [pair, first] : g.skipPairs) rows.push_back({ pair, first });
        std::sort(rows.begin(), rows.end(),
                  [](const Row& a, const Row& b) { return a.first.firstFrame > b.first.firstFrame; });
        constexpr size_t kTable = 32;
        for (size_t i = 0; i < rows.size() && i < kTable; i++)
        {
            const Row& r = rows[i];
            LOGW("skip:   first frame %llu x%llu %s %ux%u fmt %u samples %u"
                 " key %016llX/%016llX draws %llu tile %u pitch %u q %u rec %u"
                 " framesColour %llu colourDraws %llu tried %u",
                 (unsigned long long)r.first.firstFrame, (unsigned long long)r.first.count,
                 r.pair.large ? "large" : "small", r.first.width, r.first.height,
                 r.pair.guestFormat, r.pair.samples, (unsigned long long)r.pair.vertexShader,
                 (unsigned long long)r.pair.pixelShader, (unsigned long long)r.first.draws,
                 r.first.tile, r.first.pitch, r.first.queue, r.first.recorded ? 1u : 0u,
                 (unsigned long long)r.first.framesWithColour,
                 (unsigned long long)r.first.colourDrawsThisFrame, r.first.tried ? 1u : 0u);
        }
    }

    // The log is trimmed to its tail on export and rotated on the next run: a
    // table printed once at the first draw is gone by the end of a match, so it
    // is printed again every five minutes.
    void MaybeDumpSkipDiagnostics()
    {
        const auto now = std::chrono::steady_clock::now();
        if (now - g.skipDumpedAt < std::chrono::minutes(5)) return;
        g.skipDumpedAt = now;
        if (g.skipPairs.empty()) return;
        DumpSkipDiagnostics("periodic", /*ring=*/false);
    }

    void ResetSkipDiagnostics()
    {
        // The skipped list outlives the run, its keys and this report do not.
        warmup::FlushSkippedRecords();
        g.skipRingCount = g.skipRingNewest = 0;
        g.skipPairs.clear();
        g.skipClasses.clear();
        g.skipLogged = 0;
        g.skipDumpedAt = {};
        g.recordedKeys.clear();
    }

    // How far a clearing rectangle really reaches, in the surface's pixels: its own
    // corners, run through its vertex shader on the CPU as the depth-only clear does.
    // Its scissor is left at the reset value (8192 square) and says nothing; the
    // pass that clear opens would otherwise cover the whole 2048-row surface.
    bool ClearRectangleReach(const gpu::RegisterFile& r, const vk::renderer::DrawCall& call, uint32_t& reachX, uint32_t& reachY)
    {
        if (!call.vertexCode || call.indexed) return false;
        xe_memexport::Job job{};
        job.registers = r.values; job.vertexCode = call.vertexCode; job.vertexWords = call.vertexWords;
        job.vertexCount = 1;
        job.firstVertex = r[gpu::VGT_INDX_OFFSET] & 0xFFFFFFu;
        job.physicalBase = GuestPtr<uint8_t>(kernel::FromPhysical(0)); job.physicalSize = 0x20000000;
        float corner[4]{}, maxX = 0, maxY = 0;
        bool have = false;
        for (uint32_t v = 0; v < 3 && v < call.indexCount; v++)
            if (xe_memexport::Position(job, v, corner))
            {
                maxX = std::max(maxX, corner[0] + 0.5f);
                maxY = std::max(maxY, corner[1] + 0.5f);
                have = true;
            }
        if (!have || !(maxX > 0) || !(maxY > 0) || maxX > 8192.0f || maxY > 8192.0f) return false;
        reachX = uint32_t(std::ceil(maxX));
        reachY = uint32_t(std::ceil(maxY));
        return true;
    }

    // Where the ball's colour-pass draw lands on screen, for frame generation (framegen.h), which
    // places the ball itself in the frames it makes: a spread of its vertices run through its
    // vertex shader on the CPU, divided by w and put through the viewport. The centre of what they
    // cover is the ball's; their reach, times the ball scale, its radius.
    void NoteBall(const gpu::RegisterFile& r, const vk::renderer::DrawCall& call)
    {
        static uint32_t told = 0;
        if (!call.vertexCode || !call.indexed || !call.indexAddress)
        {
            if (told++ < 3) LOGW("framegen: ball draw without code or indices (indexed %d)", int(call.indexed));
            return;
        }
        xe_memexport::Job job{};
        job.registers = r.values; job.vertexCode = call.vertexCode; job.vertexWords = call.vertexWords;
        job.firstVertex = r[gpu::VGT_INDX_OFFSET] & 0xFFFFFFu;
        job.physicalBase = GuestPtr<uint8_t>(kernel::FromPhysical(0)); job.physicalSize = 0x20000000;
        auto asFloat = [&](uint32_t index) { return std::bit_cast<float>(r[index]); };
        const gpu::ViewportControl control{ r[gpu::PA_CL_VTE_CNTL] };
        const float xScale = control.XScale() ? asFloat(gpu::PA_CL_VPORT_XSCALE) : 1.0f;
        const float yScale = control.YScale() ? asFloat(gpu::PA_CL_VPORT_XSCALE + 2) : 1.0f;
        const float xOffset = control.XOffset() ? asFloat(gpu::PA_CL_VPORT_XSCALE + 1) : 0.0f;
        const float yOffset = control.YOffset() ? asFloat(gpu::PA_CL_VPORT_XSCALE + 3) : 0.0f;

        const uint8_t* indices = guest::Base() + call.indexAddress;
        constexpr uint32_t kSamples = 24;
        float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
        uint32_t have = 0;
        for (uint32_t k = 0; k < kSamples; k++)
        {
            const uint32_t i = uint32_t(uint64_t(k) * call.indexCount / kSamples);
            uint32_t index;
            if (call.index32) { uint32_t v; std::memcpy(&v, indices + 4 * i, 4); index = __builtin_bswap32(v) & 0xFFFFFF; }
            else { uint16_t v; std::memcpy(&v, indices + 2 * i, 2); index = __builtin_bswap16(v); }
            float clip[4]{};
            if (!xe_memexport::Position(job, index, clip) || !(clip[3] > 0.0f)) continue;
            const float x = xOffset + clip[0] / clip[3] * xScale, y = yOffset + clip[1] / clip[3] * yScale;
            if (!std::isfinite(x) || !std::isfinite(y)) continue;
            minX = std::min(minX, x); maxX = std::max(maxX, x);
            minY = std::min(minY, y); maxY = std::max(maxY, y);
            have++;
        }
        const float radius = 0.5f * std::max(maxX - minX, maxY - minY) * g.ballScale;
        if (have < kSamples / 2 || !(radius > 0.5f) || radius > 64.0f)
        {
            if (told++ < 6)
                LOGW("framegen: ball not placed: %u of %u vertices, x %.1f..%.1f, y %.1f..%.1f, viewport %.1f+%.1f %.1f+%.1f",
                     have, kSamples, minX, maxX, minY, maxY, xOffset, xScale, yOffset, yScale);
            return;
        }
        g.frameBall = { true, 0.5f * (minX + maxX), 0.5f * (minY + maxY), radius };
    }

    void ScissorOf(const gpu::RegisterFile& r, VkRect2D& scissor)
    {
        const gpu::ScissorCorner topLeft{ r[gpu::PA_SC_WINDOW_SCISSOR_TL] };
        const gpu::ScissorCorner bottomRight{ r[gpu::PA_SC_WINDOW_SCISSOR_BR] };
        scissor.offset = { int32_t(topLeft.X()), int32_t(topLeft.Y()) };
        scissor.extent = { bottomRight.X() > topLeft.X() ? bottomRight.X() - topLeft.X() : 0,
                           bottomRight.Y() > topLeft.Y() ? bottomRight.Y() - topLeft.Y() : 0 };
    }

    // The viewport is a scale and an offset rather than a rectangle, and
    // PA_CL_VTE_CNTL says which of the six terms apply at all.
    void ViewportOf(const gpu::RegisterFile& r, const VkRect2D& scissor, VkViewport& viewport)
    {
        auto asFloat = [&](uint32_t index) { return std::bit_cast<float>(r[index]); };
        const gpu::ViewportControl control{ r[gpu::PA_CL_VTE_CNTL] };

        // The hardware's transform is `screen = offset + ndc * scale`; Vulkan's is
        // `screen = y + (ndc + 1)/2 * height`, so height = 2*scale and y = offset -
        // scale.
        //
        // Keeping the sign is the whole point. Xenos puts +Y up in clip space and
        // expresses that as a negative Y scale; Vulkan puts +Y down. Taking the
        // magnitude gives a viewport of the right size that draws upside down -- and
        // reverses every triangle's winding with it, so culling discards the frame.
        //
        // A term that is switched off is not absent, it is one: the hardware
        // computes `window = ndc * 1 + 0` and the shader is expected to have
        // emitted window coordinates itself. That is what a pre-transformed
        // vertex is -- D3D9's XYZRHW -- and MW2 clears EDRAM with one. Filling
        // the target's size in instead maps [-1,1] across the whole surface, so
        // a vertex at pixel 1024 lands at NDC 1024 and the primitive is clipped
        // away entirely. Follows Xenia's GetViewportInfo (BSD-3).
        const float xScale = control.XScale() ? asFloat(gpu::PA_CL_VPORT_XSCALE) : 1.0f;
        const float yScale = control.YScale() ? asFloat(gpu::PA_CL_VPORT_XSCALE + 2) : 1.0f;
        const float xOffset = control.XOffset() ? asFloat(gpu::PA_CL_VPORT_XSCALE + 1) : 0.0f;
        const float yOffset = control.YOffset() ? asFloat(gpu::PA_CL_VPORT_XSCALE + 3) : 0.0f;
        float x = xOffset - xScale, y = yOffset - yScale;
        float w = 2.0f * xScale, h = 2.0f * yScale;
        // A viewport of no width is not a transform, it is an unset register.
        if (w == 0.0f || h == 0.0f) { x = float(scissor.offset.x); y = float(scissor.offset.y);
                                      w = float(scissor.extent.width); h = float(scissor.extent.height); }

        // D3D9 puts a pixel's centre on the integer coordinate, Vulkan half a
        // pixel further on (PA_SU_VTX_CNTL.pix_center: 0 is D3D's). Shifting the
        // viewport by half a pixel lines the two up, as Xenia does. Without it an
        // edge through a pixel's D3D centre misses the Vulkan one: PES 2017 writes
        // its exposure into a 1x1 target with a triangle whose edge runs through
        // that pixel's Vulkan centre, so the value was never written, the scene
        // kept a stale exposure of 0.06 and the match drew a twentieth as bright.
        if (!(r[gpu::PA_SU_VTX_CNTL] & 1))
        {
            x += 0.5f;
            y += 0.5f;
        }
        viewport.x = x;
        viewport.y = y;
        viewport.width = w;
        viewport.height = h;
        const float zScale = control.ZScale() ? asFloat(gpu::PA_CL_VPORT_XSCALE + 4) : 1.0f;
        const float zOffset = control.ZOffset() ? asFloat(gpu::PA_CL_VPORT_XSCALE + 5) : 0.0f;
        viewport.minDepth = std::clamp(std::min(zOffset, zOffset + zScale), 0.0f, 1.0f);
        viewport.maxDepth = std::clamp(std::max(zOffset, zOffset + zScale), 0.0f, 1.0f);
    }

    // Slots neither shader names are left empty: the layout declares all
    // thirty-two, but a shader cannot read what it did not declare.
    //
    // `scaled` gets a bit for each slot bound to a resolve's copy, whose image
    // is State::scale times the size the title gave it.

    // Frame dump: a kit-sized texture's average colour, read from guest memory
    // (the bytes the title made, whatever the GPU side holds). tools/kits.sh
    // groups the players by it.
    void LogKitTexture(uint32_t slot, const gpu::TextureFetch& fetch, const char* source)
    {
        if (fetch.Format() != 6 || fetch.Width() != 256 || fetch.Height() != 256) return;
        const uint32_t va = kernel::FromPhysical(fetch.BaseAddress());
        if (!va) return;
        const uint8_t* bytes = guest::Base() + va;
        uint64_t sum[4] = {};
        uint32_t n = 0;
        for (uint32_t y = 0; y < 256; y += 8)
            for (uint32_t x = 0; x < 256; x += 8)
            {
                const uint8_t* p = bytes + (size_t(y) * 256 + x) * 4;   // linear; tiled is close enough for an average
                for (int c = 0; c < 4; c++) sum[c] += p[c];
                n++;
            }
        LOGW("DUMP   kit slot %u: %08X %s %s avg bytes %02X %02X %02X %02X", slot, fetch.BaseAddress(),
             fetch.Tiled() ? "tiled" : "linear", source, uint32_t(sum[0] / n), uint32_t(sum[1] / n),
             uint32_t(sum[2] / n), uint32_t(sum[3] / n));
    }

    // ---- the kit fetch hunt (Revisi 11.3) ----
    //
    // A black player with no skipped draws is a texture question: what did the
    // kit fetch actually bind? The line worth having is the first one per
    // address and every change after it -- the source (guest memory or a
    // resolve copy), the id the draw binds, the frame the copy was written in,
    // the guest texture's staging version -- and not one a frame: the same kits
    // are fetched for minutes, and a per-frame log is capped before the black
    // player appears, which is what the first version of this log did.
    //
    // env::Flag, not diag::Flag: the flag is a switch the phone sets at start
    // (android/jni.cpp does setenv for files/fetch_hunt), and diag::Flag is a
    // constant false in a release build (-DPES17_DIAGNOSTICS=0), where the APK
    // that reports a black player is made -- there the whole hunt was dead
    // while its banner still printed. Nothing here allocates or reads the
    // environment twice: the answer is cached once, like every other switch.
    bool FetchHunt()
    {
        static const bool on = env::Flag("PES17_FETCH_HUNT");
        return on;
    }

    namespace
    {
        // files/fetch_probe: every kit fetch for a window of frames, opened by
        // a file so it can be touched while a match runs -- the moment a player
        // is seen black is not one where the run can be restarted for an
        // environment flag. Swap polls once a frame and deletes the file, so one
        // touch is one window.
        constexpr uint32_t kProbeFrames = 180;   // three seconds at sixty
        uint32_t g_probeFrames = 0;
        uint64_t g_probePolledFrame = UINT64_MAX;

        // What an address bound the last time the change log wrote it, and how
        // many lines it has had: the quiet log is driven by a difference here.
        struct HuntBinding
        {
            uint64_t id = 0, writtenFrame = 0;
            uint32_t version = 0;
            uint8_t source = 0;       // 0 guest memory, 1 a resolve copy
            bool writtenBack = false;
            uint32_t lines = 0;
        };
        // Every kit address a run fetches: a few dozen in a match, so a few
        // kilobytes. Nothing below allocates until a hunt asks for a line.
        std::unordered_map<uint32_t, HuntBinding> g_huntBindings;
        // The probe's own budget and its per-frame deduplication: the same fetch
        // bound by six draws of one frame stays one line, as before.
        std::unordered_set<uint64_t> g_probeSeenThisFrame;
        std::unordered_map<uint32_t, uint32_t> g_probeLinesPerAddress;
        uint64_t g_probeSeenFrame = UINT64_MAX;
        uint32_t g_probeLines = 0;
        bool g_probeCapped = false;

        constexpr uint32_t kMostChangeLines = 5000, kMostChangesPerAddress = 400;
        constexpr uint32_t kMostProbeLines = 5000, kMostProbeLinesPerAddress = 500;
        uint32_t g_changeLines = 0;
        bool g_changeCapped = false;

        // The census: what shape every fetch actually had, because the kit is
        // believed to be 256x256 format 6 and that belief is what the hunt is
        // meant to test. A flat table of sixty-four shapes, walked linearly:
        // no allocation, a kilobyte of bss, and nothing touches it while both
        // switches are off.
        struct CensusShape
        {
            uint32_t format = 0, width = 0, height = 0;
            uint64_t fetches = 0;
        };
        constexpr uint32_t kMostCensusShapes = 64, kCensusSummaryShapes = 8;
        constexpr uint64_t kCensusSummaryFrames = 600;
        CensusShape g_census[kMostCensusShapes];
        uint32_t g_censusShapes = 0;
        uint64_t g_censusFetches = 0, g_censusSummarised = 0, g_censusSummaryFrame = 0;
        bool g_censusCapped = false;
    }

    bool FetchProbeActive() { return g_probeFrames != 0; }

    // Once a swap. The probe cannot open without Android (the file is on the
    // phone), but the window still counts down, so one call per frame is the
    // whole contract on every platform.
    void PollFetchProbe()
    {
        if (g_probePolledFrame == g.frames) return;
        g_probePolledFrame = g.frames;
        bool opened = false;
#ifdef PES17_ANDROID
        if (!g_probeFrames && g.frames % 15 == 0)
        {
            // The path is made once: this runs on every swap of every run, so it
            // may not build a string each time, and one access() every fifteen
            // frames is below anything a match can notice.
            static const std::string request = android::GetPaths().external + "/fetch_probe";
            if (access(request.c_str(), F_OK) == 0)
            {
                unlink(request.c_str());
                g_probeFrames = kProbeFrames;
                g_probeLines = 0;
                g_probeCapped = false;
                g_probeSeenThisFrame.clear();
                g_probeLinesPerAddress.clear();
                opened = true;
                LOGI("hunt: fetch probe: every 256x256 fmt 6 fetch for the next %u frames (frame %llu)",
                     kProbeFrames, (unsigned long long)g.frames);
            }
        }
#endif
        if (!opened && g_probeFrames && --g_probeFrames == 0)
            LOGI("hunt: fetch probe window closed after %u frames, %u lines", kProbeFrames, g_probeLines);
    }

    // Straight to the log. LOGI goes through the repeat table, which counts two
    // lines that differ only in their numbers as one kind: every kit address
    // would collapse into a single shape, and the address the hunt is looking
    // for could be the one among them that was only counted. These lines are
    // already change-driven and capped, so they are written as they come.
    static void HuntLog(const char* format, ...)
    {
        char text[512];
        va_list arguments;
        va_start(arguments, format);
        const int length = std::vsnprintf(text, sizeof text, format, arguments);
        va_end(arguments);
        if (length <= 0) return;
        std::string line("[i] ");
        line.append(text, std::min<size_t>(size_t(length), sizeof text - 1));
        pes17log::RawLine('i', line.c_str());
    }

    static void LogHuntFetchLine(uint32_t slot, const gpu::TextureFetch& fetch, uint64_t id,
                                 const Resolved* copy, uint32_t newest, const char* source,
                                 bool writtenBack, uint32_t version)
    {
        if (copy)
            HuntLog("hunt: fetch slot %u %08X fmt %u %ux%u %s id %llx copy %ux%u vk fmt %d writtenFrame %llu newest %u",
                    slot, fetch.BaseAddress(), fetch.Format(), fetch.Width(), fetch.Height(), source,
                    (unsigned long long)id, copy->width, copy->height, int(copy->format),
                    (unsigned long long)copy->writtenFrame, newest);
        else
            HuntLog("hunt: fetch slot %u %08X fmt %u %ux%u %s id %llx version %u writtenBack %d",
                    slot, fetch.BaseAddress(), fetch.Format(), fetch.Width(), fetch.Height(), source,
                    (unsigned long long)id, version, writtenBack ? 1 : 0);
    }

    // The probe: every kit fetch, one line per (draw, address, id) a frame, five
    // hundred per address and five thousand in all -- a screen effect that
    // resolves and fetches every frame must not flood the file the hunt reads.
    // The per-frame set is cleared here, on the frame change, because Swap's
    // window need not line up with a draw.
    static void LogProbeFetch(uint32_t slot, const gpu::TextureFetch& fetch, uint64_t id,
                              const Resolved* copy, uint32_t newest, const char* source,
                              bool writtenBack, uint32_t version)
    {
        if (g_probeSeenFrame != g.frames)
        {
            g_probeSeenFrame = g.frames;
            g_probeSeenThisFrame.clear();
        }
        if (!g_probeSeenThisFrame.insert(uint64_t(fetch.BaseAddress()) << 32 | (id & 0xFFFFFFFFull)).second)
            return;
        if (g_probeLines >= kMostProbeLines)
        {
            if (!g_probeCapped)
            {
                g_probeCapped = true;
                LOGI("hunt: fetch probe capped at %u lines", kMostProbeLines);
            }
            return;
        }
        uint32_t& addressLines = g_probeLinesPerAddress[fetch.BaseAddress()];
        if (addressLines >= kMostProbeLinesPerAddress)
        {
            if (addressLines == kMostProbeLinesPerAddress)
            {
                addressLines++;
                LOGI("hunt: fetch probe for %08X capped at %u lines", fetch.BaseAddress(),
                     kMostProbeLinesPerAddress);
            }
            return;
        }
        addressLines++;
        g_probeLines++;
        LogHuntFetchLine(slot, fetch, id, copy, newest, source, writtenBack, version);
    }

    // The quiet log: one line per address, when what it binds changes. A copy
    // re-resolved every frame does change its written frame every frame, so an
    // address with one stops after kMostChangesPerAddress lines rather than
    // spending the five thousand before a match has settled.
    static void LogChangedFetch(uint32_t slot, const gpu::TextureFetch& fetch, uint64_t id,
                                const Resolved* copy, uint32_t newest, const char* source,
                                bool writtenBack, uint32_t version)
    {
        const auto found = g_huntBindings.find(fetch.BaseAddress());
        const bool same = found != g_huntBindings.end() &&
                          found->second.id == id &&
                          found->second.writtenFrame == (copy ? copy->writtenFrame : 0) &&
                          found->second.version == version &&
                          found->second.source == (copy ? 1 : 0) &&
                          found->second.writtenBack == writtenBack;
        if (same) return;
        HuntBinding& last = found != g_huntBindings.end() ? found->second
                                                          : g_huntBindings[fetch.BaseAddress()];
        if (g_changeLines >= kMostChangeLines)
        {
            if (!g_changeCapped)
            {
                g_changeCapped = true;
                LOGI("hunt: fetch change log capped at %u lines", kMostChangeLines);
            }
            return;
        }
        if (last.lines >= kMostChangesPerAddress) return;
        last.id = id;
        last.writtenFrame = copy ? copy->writtenFrame : 0;
        last.version = version;
        last.source = copy ? 1 : 0;
        last.writtenBack = writtenBack;
        last.lines++;
        g_changeLines++;
        LogHuntFetchLine(slot, fetch, id, copy, newest, source, writtenBack, version);
    }

    // One kit fetch (256x256, format 6) as the draw bound it. Called only when a
    // hunt asked for it (files/fetch_hunt, files/fetch_probe); off, the caller
    // does not call it at all, so a normal run neither allocates nor writes here.
    static void LogHuntFetch(uint32_t slot, const gpu::TextureFetch& fetch, uint64_t id,
                             const Resolved* copy, uint32_t newest, const char* source,
                             bool writtenBack = false)
    {
        if (fetch.Format() != 6 || fetch.Width() != 256 || fetch.Height() != 256) return;
        const uint32_t version = copy ? 0 : vk::textures::Version(id);
        if (FetchProbeActive())
            LogProbeFetch(slot, fetch, id, copy, newest, source, writtenBack, version);
        else if (FetchHunt())
            LogChangedFetch(slot, fetch, id, copy, newest, source, writtenBack, version);
    }

    // The census, for every fetch that reached a texture -- no format or size
    // filter, because filtering is the hypothesis it is here to check. One line
    // the first time a shape appears, and the eight most fetched shapes every
    // six hundred frames of a fetch_hunt run, skipped when nothing was fetched
    // since the last one. Called only while a hunt asked (see LogHuntFetch).
    static void CensusFetch(uint32_t slot, const gpu::TextureFetch& fetch, uint64_t id)
    {
        if (!id) return;
        const uint32_t format = fetch.Format(), width = fetch.Width(), height = fetch.Height();
        CensusShape* shape = nullptr;
        for (uint32_t i = 0; i < g_censusShapes; i++)
            if (g_census[i].format == format && g_census[i].width == width && g_census[i].height == height)
            {
                shape = &g_census[i];
                break;
            }
        if (!shape)
        {
            if (g_censusShapes >= kMostCensusShapes)
            {
                if (!g_censusCapped)
                {
                    g_censusCapped = true;
                    HuntLog("hunt: census capped at %u combinations", kMostCensusShapes);
                }
                return;
            }
            shape = &g_census[g_censusShapes++];
            shape->format = format;
            shape->width = width;
            shape->height = height;
            HuntLog("hunt: census fmt %u %ux%u first slot %u addr %08X", format, width, height, slot,
                    fetch.BaseAddress());
        }
        shape->fetches++;
        g_censusFetches++;
        // The summary is the change log's, not the probe's: a probe window is
        // three seconds and would report a shape count for those frames only.
        if (!FetchHunt()) return;
        if (g.frames - g_censusSummaryFrame < kCensusSummaryFrames) return;
        g_censusSummaryFrame = g.frames;
        if (g_censusFetches == g_censusSummarised) return;
        g_censusSummarised = g_censusFetches;
        // The eight most fetched, by selection: a stack copy of the taken flags
        // and at most sixty-four entries walked eight times, so no allocation
        // and no sort of the live table.
        uint32_t top[kCensusSummaryShapes];
        bool taken[kMostCensusShapes] = {};
        uint32_t used = 0;
        for (uint32_t pick = 0; pick < kCensusSummaryShapes; pick++)
        {
            uint32_t best = kMostCensusShapes;
            for (uint32_t i = 0; i < g_censusShapes; i++)
                if (!taken[i] && (best == kMostCensusShapes || g_census[i].fetches > g_census[best].fetches))
                    best = i;
            if (best == kMostCensusShapes) break;
            taken[best] = true;
            top[used++] = best;
        }
        for (uint32_t i = 0; i < used; i++)
        {
            const CensusShape& s = g_census[top[i]];
            HuntLog("hunt: census frame %llu fmt %u %ux%u x%llu", (unsigned long long)g.frames, s.format,
                    s.width, s.height, (unsigned long long)s.fetches);
        }
    }

#ifdef PES17_ANDROID
    namespace
    {
        // The hunt's pixel readbacks. One drains and waits for the GPU -- the
        // same cost as the frame probe -- so the budget is thirty-two images and
        // is spent only inside a probe window: the load composes every kit, and
        // reading each one back there would stall the load for pictures nobody
        // asked to see. The trade-off is that a run with only fetch_hunt logs
        // what each fetch binds, not what the pixels are, until fetch_probe is
        // touched.
        constexpr uint32_t kMostHuntReadbacks = 32;
        struct HuntReadbacks
        {
            uint32_t used = 0;
            bool capped = false;
            std::unordered_set<uint64_t> guests;   // an uploaded image's id
            std::unordered_set<uint64_t> copies;   // a resolve copy's address and written frame
        };
        HuntReadbacks g_huntReadbacks;

        // One readback per key. False means it was read already, or the cap is
        // out: both kinds share the thirty-two, because both stall the GPU.
        bool HuntReadbackWanted(bool copy, uint64_t key)
        {
            if (!(copy ? g_huntReadbacks.copies : g_huntReadbacks.guests).insert(key).second)
                return false;
            if (g_huntReadbacks.used >= kMostHuntReadbacks)
            {
                if (!g_huntReadbacks.capped)
                {
                    g_huntReadbacks.capped = true;
                    LOGI("hunt: readback capped at %u images", kMostHuntReadbacks);
                }
                return false;
            }
            g_huntReadbacks.used++;
            return true;
        }

        // avg/min/max and "zero", the fraction of R, G and B bytes that are
        // zero, over every pixel. kitcompose (renderer_resolve.cpp) reports the
        // same fraction for the same kit, sampled every fourth pixel of every
        // fourth row, so the two read alike but not identically.
        void LogHuntImage(const char* what, uint32_t slot, uint32_t address, const uint8_t* bytes,
                          uint32_t width, uint32_t height, const char* from)
        {
            const size_t pixels = size_t(width) * height;
            uint64_t sum[3] = {};
            uint32_t zero = 0, lo = 255, hi = 0;
            for (size_t i = 0; i < pixels; i++)
                for (int c = 0; c < 3; c++)
                {
                    const uint32_t v = bytes[i * 4 + c];
                    sum[c] += v;
                    zero += v == 0;
                    lo = std::min(lo, v);
                    hi = std::max(hi, v);
                }
            const uint8_t avg[3] = { uint8_t(sum[0] / pixels), uint8_t(sum[1] / pixels),
                                     uint8_t(sum[2] / pixels) };
            HuntLog("hunt: %s slot %u %08X avg %02X %02X %02X min %u max %u zero %.1f%% frame %llu%s",
                    what, slot, address, uint32_t(avg[0]), uint32_t(avg[1]), uint32_t(avg[2]), lo, hi,
                    double(zero) * 100.0 / (double(pixels) * 3.0), (unsigned long long)g.frames,
                    from ? from : "");
            uint8_t composed[3];
            if (ComposeAverage(address, composed))
                HuntLog("hunt: %08X composed avg %02X %02X %02X, read back avg %02X %02X %02X", address,
                        uint32_t(composed[0]), uint32_t(composed[1]), uint32_t(composed[2]),
                        uint32_t(avg[0]), uint32_t(avg[1]), uint32_t(avg[2]));
        }

        // What an image the draw uploaded from guest memory holds, once per id.
        void HuntReadbackGuest(uint32_t slot, const gpu::TextureFetch& fetch, uint64_t id)
        {
            if (!id || !FetchProbeActive()) return;
            if (fetch.Format() != 6 || fetch.Width() != 256 || fetch.Height() != 256) return;
            if (!HuntReadbackWanted(false, id & 0xFFFFFFFFull)) return;
            std::vector<uint8_t> bytes;
            const char* error = nullptr;
            const size_t pixels = size_t(fetch.Width()) * fetch.Height();
            if (!vk::textures::Readback(id & 0xFFFFFFFFull, bytes, &error) || bytes.size() < pixels * 4)
            {
                LOGW("hunt: readback of guest %08X failed (%s, %zu bytes)", fetch.BaseAddress(),
                     error ? error : "?", bytes.size());
                return;
            }
            char from[64];
            std::snprintf(from, sizeof from, " guest version %u", vk::textures::Version(id));
            LogHuntImage("image", slot, fetch.BaseAddress(), bytes.data(), fetch.Width(), fetch.Height(), from);
        }

        // What a resolve copy holds, once per (address, written frame), read from
        // the copy's own image: this is the case a guest readback cannot answer,
        // and the one a black player is suspected of.
        void HuntReadbackCopy(uint32_t slot, const gpu::TextureFetch& fetch, const Resolved& copy)
        {
            if (!FetchProbeActive()) return;
            if (fetch.Format() != 6 || fetch.Width() != 256 || fetch.Height() != 256) return;
            if (!copy.image || copy.depth || copy.format != VK_FORMAT_R8G8B8A8_UNORM) return;
            if (!HuntReadbackWanted(true, uint64_t(fetch.BaseAddress()) << 32 |
                                          (copy.writtenFrame & 0xFFFFFFFFull)))
                return;
            const uint32_t width = HostOf(copy.width, copy.scale);
            const uint32_t height = HostOf(copy.height, copy.scale);
            const std::vector<uint8_t> bytes =
                ReadColourImage(copy.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, width, height, 4);
            if (bytes.size() < size_t(width) * height * 4)
            {
                LOGW("hunt: readback of copy %08X (%ux%u) failed (%zu bytes)", fetch.BaseAddress(), width,
                     height, bytes.size());
                return;
            }
            char from[192];
            std::snprintf(from, sizeof from,
                          " copy tile %u pitch %u samples %u %ux%u vk fmt %d writtenFrame %llu",
                          copy.from.baseTile, copy.from.pitch, copy.from.samples, copy.width, copy.height,
                          int(copy.format), (unsigned long long)copy.writtenFrame);
            LogHuntImage("copy", slot, fetch.BaseAddress(), bytes.data(), width, height, from);
        }
    }
#endif

    // A resolve copy dropped because its write-back finished: the fetch reads
    // guest memory instead, and the copy that covered that memory may be one of
    // another size -- invisible in the kitcopy/kitwb lines, which only describe
    // 256x256 images. What the dropped copy was, once per (address, written
    // frame), and how much of the memory it was dropped for is zero at the
    // fetch itself: an upload's own zero check cannot say that, because the
    // title may have written the address in between.
    static void LogDroppedCopyFetch(const gpu::TextureFetch& fetch, const Resolved& copy, uint32_t newest)
    {
        if (!FetchHunt()) return;
        if (fetch.Format() != 6 || fetch.Width() != 256 || fetch.Height() != 256) return;
        constexpr uint32_t kMostDroppedCopies = 64, kMostDroppedLines = 300;
        static std::unordered_set<uint64_t> seen;
        static std::unordered_map<uint32_t, uint32_t> zeroBytes;
        static uint32_t lines = 0;
        static bool capped = false;
        if (lines >= kMostDroppedLines)
        {
            if (!capped)
            {
                capped = true;
                HuntLog("kitwb-guest capped at %u lines", kMostDroppedLines);
            }
            return;
        }
        if (seen.size() >= kMostDroppedCopies) return;
        if (!seen.insert(uint64_t(fetch.BaseAddress()) << 32 | (copy.writtenFrame & 0xFFFFFFFFull)).second)
            return;
        auto zero = zeroBytes.find(fetch.BaseAddress());
        if (zero == zeroBytes.end() && zeroBytes.size() < kMostDroppedCopies)
        {
            const uint32_t va = kernel::FromPhysical(fetch.BaseAddress());
            const uint8_t* at = va ? guest::Base() + va : nullptr;
            uint32_t none = 0;
            for (uint32_t i = 0; at && i < 16; i++) none += at[i] == 0;
            zero = zeroBytes.emplace(fetch.BaseAddress(), none).first;
        }
        lines++;
        if (zero != zeroBytes.end())
            HuntLog("kitwb-guest %08X frame %llu droppedcopy %ux%u vk fmt %d writtenFrame %llu newest %u scale %.2f guestzero %u/16",
                    fetch.BaseAddress(), (unsigned long long)g.frames, copy.width, copy.height, int(copy.format),
                    (unsigned long long)copy.writtenFrame, newest, copy.scale, zero->second);
        else
            HuntLog("kitwb-guest %08X frame %llu droppedcopy %ux%u vk fmt %d writtenFrame %llu newest %u scale %.2f",
                    fetch.BaseAddress(), (unsigned long long)g.frames, copy.width, copy.height, int(copy.format),
                    (unsigned long long)copy.writtenFrame, newest, copy.scale);
    }

    VkDescriptorSet TextureSetFor(const gpu::RegisterFile& r, uint32_t mask, const uint8_t* kinds,
                                  uint32_t& scaled, float& copyScale, uint32_t* indices)
    {
        scaled = 0;
        copyScale = g.sceneScale;
        float scaledScales[vk::textures::kSlots]{};
        uint64_t scaledAreas[vk::textures::kSlots]{};
        bool scaledFullFrame[vk::textures::kSlots]{};
        Stopwatch watch(g.textureNanoseconds);
        const bool hunt = FetchHunt();
        const bool probe = FetchProbeActive();
        uint64_t ids[vk::textures::kSlots]{};
        for (uint32_t slot = 0; slot < vk::textures::kSlots; slot++)
        {
            if (!(mask & (1u << slot))) continue;
            gpu::TextureFetch fetch;
            for (uint32_t i = 0; i < 6; i++)
                fetch.d[i] = r[gpu::kConstantBaseFetch + slot * 6 + i];
            if (!fetch.IsTexture() || (!fetch.BaseAddress() && !fetch.MipAddress())) continue;
            auto found = g.resolvedTo.find(fetch.BaseAddress());
            const Resolved* newest =
                found == g.resolvedTo.end() ? nullptr
                                            : &found->second.copies[found->second.newest];
            // Memory a resolve once wrote is not a resolve for ever. PES 2017's
            // pitch -- a 2048x2048 DXT1 the title loads -- sits where an earlier
            // screen resolved a 512x128 colour image, and was drawn from that
            // copy: the grass came out grey. A colour copy is only what a fetch
            // reads when the fetch asks for the format the resolve wrote and
            // fits inside it.
            // And a resolve written back to guest memory is read from memory:
            // the title builds each player's kit there and then reuses the
            // address for the next player's composition, so the GPU copy can be
            // a different player's kit -- defenders in the keeper's, opponents
            // in ours. The fact is kept: the draw log's wb says this fetch read
            // memory because of it, not because the address was never resolved.
            // Kept before `newest` is cleared: which copy the write-back hid is
            // what a kit fetch reading zero memory has nothing else to say.
            Resolved dropped{};
            uint32_t droppedNewest = 0;
            const bool writtenBack = newest && newest->writtenBack;
            if (writtenBack)
            {
                dropped = *newest;
                droppedNewest = found->second.newest;
                newest = nullptr;
            }
            // And memory the title has written since the resolve is not the resolve either --
            // for a fetch that is a part of the copy. One that is exactly the copy's size is
            // the title reading what it resolved (a kit composition: 256x256 resolved and
            // fetched at 256x256, with the memory rewritten around it); applying the check
            // there turned every kit but the first team's black.
            if (newest && newest->memorySignature &&
                (fetch.Width() < newest->width || fetch.Height() < newest->height) &&
                SampleGuestMemory(fetch.BaseAddress(), newest->memoryBytes) != newest->memorySignature)
            {
                if (g_dumpDraws)
                    LOGW("DUMP   tex slot %u: not the resolve at %08X (the title wrote the memory since)",
                         slot, fetch.BaseAddress());
                static std::atomic<uint32_t> told{ 0 };
                if (told++ < 40)
                    LOGI("renderer: %08X was resolved to, then written by the title: read from memory (fetch %ux%u fmt %u)",
                         fetch.BaseAddress(), fetch.Width(), fetch.Height(), fetch.Format());
                newest = nullptr;
            }
            if (newest && !newest->depth &&
                ((newest->guestFormat && fetch.Format() != newest->guestFormat) ||
                 fetch.Width() > newest->width || fetch.Height() > newest->height))
            {
                if (g_dumpDraws)
                    LOGW("DUMP   tex slot %u: not the resolve at %08X (resolve fmt %u %ux%u, fetch fmt %u %ux%u)",
                         slot, fetch.BaseAddress(), newest->guestFormat, newest->width, newest->height,
                         fetch.Format(), fetch.Width(), fetch.Height());
                newest = nullptr;
            }
            // A fetch of a corner of the surface samples the corner's own image
            // (ResolveRing::exact) once a resolve has made one.
            bool corner = false;
            if (newest && newest->view && !newest->depth &&
                (fetch.Width() < newest->width || fetch.Height() < newest->height))
            {
                ResolveRing& ring = found->second;
                ring.fetchWidth = fetch.Width();
                ring.fetchHeight = fetch.Height();
                const Resolved& exact = ring.exact[ring.newest];
                if (exact.view && exact.width == fetch.Width() && exact.height == fetch.Height() &&
                    exact.writtenFrame == newest->writtenFrame)
                {
                    newest = &exact;
                    corner = true;
                }
            }
            if (newest && newest->view)
            {
                // The key names the copy, not just the guest address: the texture
                // cache keys descriptor sets on ids and drops them all when the
                // view behind an id changes, and with a copy per frame slot that
                // would be every frame. The fetch says whether the sampler
                // linearises, and the two views of one copy are different
                // resources to the set cache, so that is part of the key too.
                const bool linearise = !newest->depth && fetch.Linearises() && newest->gammaView;
                const uint64_t key = fetch.BaseAddress() |
                                     (uint64_t(found->second.newest + 1) << 32) |
                                     (uint64_t(linearise ? 1 : 0) << 34) |
                                     (uint64_t(corner ? 1 : 0) << 35);
                ids[slot] = vk::textures::Adopt(
                    key, linearise ? newest->gammaView : newest->view, fetch);
                if (g_dumpDraws) LogKitTexture(slot, fetch, "resolve-copy");
                if (g_dumpDraws)
                    LOGW("DUMP   tex slot %u: words %08X %08X %08X %08X clamp %u/%u", slot, fetch.d[0], fetch.d[1], fetch.d[2],
                         fetch.d[3], uint32_t(fetch.ClampX()), uint32_t(fetch.ClampY()));
                if (g_dumpDraws)
                    LOGW("DUMP   tex slot %u: resolve copy of %08X (copy %ux%u vk fmt %d%s) fetch %ux%u fmt %u%s -> %s",
                         slot, fetch.BaseAddress(), newest->width, newest->height,
                         int(newest->format), newest->depth ? " depth" : "", fetch.Width(), fetch.Height(), fetch.Format(),
                         linearise ? " linearised" : "", ids[slot] ? (corner ? "bound (corner)" : "bound") : "NOT BOUND");
                if (ids[slot])
                {
                    // Only a copy whose image is not the title's size.
                    // Its own scale is kept: a copy can outlive the
                    // scene scale it was written at, and correcting it
                    // by the current scale cuts the picture (an 8/16
                    // copy sampled at 6/16 filled only the left 75%).
                    if (g.scale > 1 || newest->scale != 1.0f)
                    {
                        scaledScales[slot] = newest->scale;
                        scaledAreas[slot] = uint64_t(fetch.Width()) * fetch.Height();
                        scaledFullFrame[slot] =
                            fetch.Width() >= 1152 && fetch.Height() >= 648;
                        if (fetch.Width() >= 1152 && newest->scale != g.sceneScale)
                        {
                            static uint64_t told = 0;
                            const uint64_t signature =
                                (uint64_t(fetch.BaseAddress()) << 16) |
                                (uint64_t(uint32_t(newest->scale * 16.0f)) << 8) |
                                uint64_t(uint32_t(g.sceneScale * 16.0f));
                            if (signature != told)
                            {
                                told = signature;
                                LOGW("renderer: full-frame copy %08X fetch %ux%u written at scale %.4g sampled at scene scale %.4g frame %llu",
                                     fetch.BaseAddress(), fetch.Width(), fetch.Height(),
                                     newest->scale, g.sceneScale,
                                     (unsigned long long)g.frames);
                            }
                        }
                    }
                    if (g.drawRecord)
                        NoteDrawTexture(slot, fetch, ids[slot], true, newest->writtenFrame, false);
                    if (hunt || probe)
                    {
                        CensusFetch(slot, fetch, ids[slot]);
                        LogHuntFetch(slot, fetch, ids[slot], newest, found->second.newest, "resolve-copy");
#ifdef PES17_ANDROID
                        // Only inside the probe's window: the copy's own pixels,
                        // once per (address, written frame).
                        HuntReadbackCopy(slot, fetch, *newest);
#endif
                    }
                    continue;
                }
            }
            ids[slot] = vk::textures::Upload(fetch, nullptr);
            if (g_dumpDraws) LogKitTexture(slot, fetch, "guest");
            if (hunt || probe)
            {
                CensusFetch(slot, fetch, ids[slot]);
                LogHuntFetch(slot, fetch, ids[slot], nullptr, 0, "guest", writtenBack);
                if (writtenBack) LogDroppedCopyFetch(fetch, dropped, droppedNewest);
#ifdef PES17_ANDROID
                HuntReadbackGuest(slot, fetch, ids[slot]);
#endif
            }
#ifdef PES17_ANDROID
            // The crowd composite's colour sources, as the GPU has them (files/frame_images/tex_<addr>_<w>x<h>.pnm).
            if (g_dumpDraws && ids[slot] &&
                ((fetch.Width() == 256 && fetch.Height() == 2048) || (fetch.Width() == 512 && fetch.Height() == 512) ||
                 (fetch.Width() == 256 && fetch.Height() == 256) || (fetch.Width() == 32 && fetch.Height() == 32)))
            {
                if (fetch.Width() == 256 && fetch.Height() == 2048)
                {
                    // How much of the crowd's colour atlas holds any colour in guest memory (DXT1: two 565 words a block).
                    const uint32_t va = kernel::FromPhysical(fetch.BaseAddress());
                    const uint8_t* mem = va ? guest::Base() + va : nullptr;
                    uint32_t blocks = 0, lit = 0;
                    for (uint32_t b = 0; mem && b < 256u * 2048u / 16u; b++)
                    {
                        blocks++;
                        if (mem[b * 8] | mem[b * 8 + 1] | mem[b * 8 + 2] | mem[b * 8 + 3]) lit++;
                    }
                    LOGW("DUMP   crowd colour atlas %08X: %u of %u blocks have a colour in guest memory", fetch.BaseAddress(), lit, blocks);
                }
                std::vector<uint8_t> bytes;
                const char* error = nullptr;
                if (vk::textures::Readback(ids[slot] & 0xFFFFFFFFull, bytes, &error) &&
                    bytes.size() >= size_t(fetch.Width()) * fetch.Height() * 4)
                {
                    {
                        // The texture's first block as the title left it, next to what the GPU copy holds
                        // at the same corner: a decode that disagrees with its source shows here.
                        const uint32_t va = kernel::FromPhysical(fetch.BaseAddress());
                        const uint8_t* mem = va ? guest::Base() + va : nullptr;
                        uint32_t row2 = fetch.Pitch() ? fetch.Pitch() : fetch.Width();
                        LOGW("DUMP   tex %08X %ux%u fmt %u %s words %08X %08X %08X %08X %08X %08X: memory[0..15] %02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X; gpu pixel(0,0) %02X%02X%02X, pixel(%u,%u) %02X%02X%02X; bytes %zu",
                             fetch.BaseAddress(), fetch.Width(), fetch.Height(), fetch.Format(), fetch.Tiled() ? "tiled" : "linear",
                             fetch.d[0], fetch.d[1], fetch.d[2], fetch.d[3], fetch.d[4], fetch.d[5],
                             mem ? mem[0] : 0, mem ? mem[1] : 0, mem ? mem[2] : 0, mem ? mem[3] : 0, mem ? mem[4] : 0, mem ? mem[5] : 0, mem ? mem[6] : 0, mem ? mem[7] : 0,
                             mem ? mem[8] : 0, mem ? mem[9] : 0, mem ? mem[10] : 0, mem ? mem[11] : 0, mem ? mem[12] : 0, mem ? mem[13] : 0, mem ? mem[14] : 0, mem ? mem[15] : 0,
                             bytes[0], bytes[1], bytes[2], fetch.Width() - 4, 0u, bytes[(fetch.Width() - 4) * 4], bytes[(fetch.Width() - 4) * 4 + 1],
                             bytes[(fetch.Width() - 4) * 4 + 2], bytes.size());
                        (void)row2;
                    }
                    const std::string dir = android::GetPaths().external + "/frame_images";
                    mkdir(dir.c_str(), 0775);
                    char name[96];
                    std::snprintf(name, sizeof name, "/tex_%08X_%ux%u.pnm", fetch.BaseAddress(), fetch.Width(), fetch.Height());
                    if (std::FILE* out = std::fopen((dir + name).c_str(), "wb"))
                    {
                        std::fprintf(out, "P6\n%u %u\n255\n", fetch.Width(), fetch.Height());
                        for (size_t i = 0; i < size_t(fetch.Width()) * fetch.Height(); i++) std::fwrite(&bytes[i * 4], 1, 3, out);
                        std::fclose(out);
                    }
                }
                else
                    LOGW("DUMP   tex slot %u: readback of %ux%u failed (%s, %zu bytes)", slot, fetch.Width(), fetch.Height(),
                         error ? error : "?", bytes.size());
            }
#endif
            if (g_dumpDraws)
            {
                // The first kilobyte as the title left it: all zero means the CPU
                // has not produced this texture (or the GPU cannot see what it did).
                const uint32_t va = kernel::FromPhysical(fetch.BaseAddress());
                const uint8_t* bytes = va ? guest::Base() + va : nullptr;
                uint32_t nonzero = 0, first[8]{};
                for (uint32_t i = 0; bytes && i < 1024; i++) nonzero += bytes[i] != 0;
                for (uint32_t i = 0; bytes && i < 8; i++) first[i] = bytes[i];
                LOGW("DUMP   tex slot %u words %08X %08X %08X %08X %08X %08X", slot, fetch.d[0], fetch.d[1], fetch.d[2], fetch.d[3], fetch.d[4], fetch.d[5]);
                LOGW("DUMP   tex slot %u: addr %08X (guest %08X) %ux%u fmt %u pitch %u %s -> %s; first KB %u/1024 non-zero, starts %02X%02X%02X%02X %02X%02X%02X%02X",
                     slot, fetch.BaseAddress(), va, fetch.Width(), fetch.Height(), fetch.Format(), fetch.Pitch(),
                     fetch.Tiled() ? "tiled" : "linear", ids[slot] ? "bound" : "NOT BOUND", nonzero,
                     first[0], first[1], first[2], first[3], first[4], first[5], first[6], first[7]);
            }
            // PES17_MARK_EMPTY: the world pass is the multisampled one; the
            // interface and the post chain are not. A texture read from an empty
            // block matters when a draw into the world binds it.
            if constexpr (diag::kOn)
                if (ids[slot] && g.currentSamples > 1)
                    ids[slot] = vk::textures::NoteDrawnInWorld(ids[slot]);
            if (g.drawRecord) NoteDrawTexture(slot, fetch, ids[slot], false, 0, writtenBack);
        }
        // One correction factor serves the draw. A full-frame copy is
        // the scene the player sees, so it wins over a larger shadow or
        // atlas copy at another scale; otherwise the largest scaled
        // copy wins. Copies at another scale are left unmarked rather
        // than corrected by a scale that is not theirs -- correcting
        // the scene by a neighbour's scale cuts its right edge off.
        uint64_t largest = 0;
        bool fullFrame = false;
        for (uint32_t slot = 0; slot < vk::textures::kSlots; slot++)
            if (scaledAreas[slot] &&
                (scaledFullFrame[slot] != fullFrame
                     ? scaledFullFrame[slot]
                     : scaledAreas[slot] > largest))
            {
                fullFrame = scaledFullFrame[slot];
                largest = scaledAreas[slot];
                copyScale = scaledScales[slot];
            }
        // Mixed scales in one draw, once per signature: the evidence
        // that names which copy was left uncorrected.
        {
            uint64_t signature = 0;
            bool mixed = false;
            for (uint32_t slot = 0; slot < vk::textures::kSlots; slot++)
                if (scaledAreas[slot])
                {
                    signature = signature * 1315423911u +
                                uint64_t(slot * 32 + uint32_t(scaledScales[slot] * 16.0f));
                    mixed = mixed || scaledScales[slot] != copyScale;
                }
            static uint64_t told = 0;
            if (mixed && signature != told)
            {
                told = signature;
                LOGW("renderer: mixed copy scales in one draw, correcting by %.4g "
                     "at scene scale %.4g frame %llu",
                     copyScale, g.sceneScale, (unsigned long long)g.frames);
            }
        }
        for (uint32_t slot = 0; slot < vk::textures::kSlots; slot++)
            if (scaledAreas[slot] && scaledScales[slot] == copyScale)
                scaled |= 1u << slot;
        return static_cast<VkDescriptorSet>(
            vk::textures::DescriptorSet(ids, kinds, mask, indices));
    }

    // A draw as the recorder thread makes it: the state that changed since the
    // last draw in the command buffer, and the draw. Which state changed is
    // decided here, on the consumer, against State::Bound.
    struct DrawOp
    {
        enum : uint32_t
        {
            kNdc = 1, kPipeline = 2, kViewport = 4, kScissor = 8, kDepthBias = 16,
            kStencil = 32, kConstants = 64, kTextures = 128, kAlphaTest = 256,
            kIndexBuffer = 512, kIndexed = 1024, kFaces = 2048, kDepthTests = 4096,
            kScaled = 8192, kTextureIndices = 16384,
        };
        uint32_t set = 0;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkViewport viewport{};
        VkRect2D scissor{};
        float ndc[4]{};
        float depthBias[2]{};
        uint32_t stencil[2]{};
        uint32_t push[4]{};
        uint32_t textureIndices[bindings::kTextureSlots]{};
        uint32_t scaled = 0;
        float scaledFactors[2]{};
        VkCullModeFlags cullMode = 0;
        VkFrontFace frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        DepthTests depthTests{};
        VkDescriptorSet constantSet = VK_NULL_HANDLE, textureSet = VK_NULL_HANDLE;
        uint32_t dynamic[bindings::kConstantBlocks]{};
        VkBuffer indexBuffer = VK_NULL_HANDLE;
        VkIndexType indexType = VK_INDEX_TYPE_UINT16;
        uint32_t count = 0, firstIndex = 0;
        int32_t vertexOffset = 0;      // VGT_INDX_OFFSET: added to every vertex index

        void operator()(VkCommandBuffer command) const
        {
            // The pixel stage's range runs over these bytes on its way to the
            // scaled slots, so a write of them names both stages.
            constexpr VkShaderStageFlags kBoth = VK_SHADER_STAGE_VERTEX_BIT |
                                                 VK_SHADER_STAGE_FRAGMENT_BIT;
            if (set & kNdc)
                vkCmdPushConstants(command, layout, kBoth,
                                   bindings::kVertexPushOffset, sizeof ndc, ndc);
            if (set & kScaled)
            {
                uint32_t words[3] = { scaled, 0, 0 };
                std::memcpy(&words[1], scaledFactors, sizeof scaledFactors);
                vkCmdPushConstants(command, layout, kBoth, bindings::kScaledPushOffset, sizeof words, words);
            }
            if (set & kPipeline)
                vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            if (set & kViewport) vkCmdSetViewport(command, 0, 1, &viewport);
            if (set & kScissor) vkCmdSetScissor(command, 0, 1, &scissor);
            if (set & kDepthBias) vkCmdSetDepthBias(command, depthBias[0], 0.0f, depthBias[1]);
            if (set & kFaces)
            {
                if (dispatch.setCullMode) dispatch.setCullMode(command, cullMode);
                if (dispatch.setFrontFace) dispatch.setFrontFace(command, frontFace);
            }
            if (set & kDepthTests)
            {
                const DepthTests& d = depthTests;
                if (dispatch.setDepthTestEnable)
                {
                    dispatch.setDepthTestEnable(command, d.depthTest);
                    dispatch.setDepthWriteEnable(command, d.depthWrite);
                    dispatch.setDepthCompareOp(command, d.depthCompare);
                    dispatch.setStencilTestEnable(command, d.stencilTest);
                    dispatch.setStencilOp(command, VK_STENCIL_FACE_FRONT_BIT, d.front.failOp,
                                          d.front.passOp, d.front.depthFailOp, d.front.compareOp);
                    dispatch.setStencilOp(command, VK_STENCIL_FACE_BACK_BIT, d.back.failOp,
                                          d.back.passOp, d.back.depthFailOp, d.back.compareOp);
                }
            }
            if (set & kStencil)
            {
                const VkStencilFaceFlags faces[2] = { VK_STENCIL_FACE_FRONT_BIT,
                                                      VK_STENCIL_FACE_BACK_BIT };
                for (uint32_t i = 0; i < 2; i++)
                {
                    const gpu::StencilRefMask state{ stencil[i] };
                    vkCmdSetStencilCompareMask(command, faces[i], state.Mask());
                    vkCmdSetStencilWriteMask(command, faces[i], state.WriteMask());
                    vkCmdSetStencilReference(command, faces[i], state.Reference());
                }
            }
            if (set & kConstants)
                vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout,
                                        bindings::kConstantSet, 1, &constantSet,
                                        bindings::kConstantBlocks, dynamic);
            if (set & kTextures)
                vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout,
                                        bindings::kTextureSet, 1, &textureSet, 0, nullptr);
            if (set & kAlphaTest)
                vkCmdPushConstants(command, layout, VK_SHADER_STAGE_FRAGMENT_BIT,
                                   bindings::kPixelPushOffset, sizeof push, push);
            if (set & kTextureIndices)
                vkCmdPushConstants(command, layout, kBoth,
                                   bindings::kTextureIndexPushOffset,
                                   sizeof textureIndices, textureIndices);
            if (set & kIndexBuffer) vkCmdBindIndexBuffer(command, indexBuffer, 0, indexType);
            if (set & kIndexed) vkCmdDrawIndexed(command, count, 1, firstIndex, vertexOffset, 0);
            else vkCmdDraw(command, count, 1, uint32_t(vertexOffset), 0);
        }
    };
}

using namespace vk::renderer::detail;

bool vk::renderer::DumpingDraws() { return g_dumpDraws; }

void vk::renderer::Draw(const gpu::RegisterFile& r, const DrawCall& call)
{
    struct StageScope
    {
        StageScope() { gpu::detail::SetCurrentDrawStage("Draw_Start"); }
        ~StageScope() { gpu::detail::SetCurrentDrawStage("Draw_Idle"); }
    } stageScope;

    Stopwatch watch(g.drawNanoseconds);
    if (!g.device) return;
    // A flash hunt's record of this draw, open until it returns however it does.
    if constexpr (diag::kOn)
        g.drawRecord = BeginDrawRecord(r, call.vertexHash, call.pixelHash, call.primitive,
                                       call.indexCount, call.indexed ? call.indexAddress : 0);
    struct CloseRecord {
        ~CloseRecord() {
            g.drawRecord = nullptr;
            gpu::detail::SetCurrentDrawStage("idle");
        }
    } closeRecord;
    // and the pass and framebuffer that go with it.
    const auto setupFrom = Timing() ? std::chrono::steady_clock::now()
                                    : std::chrono::steady_clock::time_point{};
    g.draws++;
    if (g_dumpHeaders)
        LOGW("DUMP draw %u: prim %u idx %u%s vs %016llX ps %016llX", g_dumpIndex++, call.primitive, call.indexCount,
             call.indexed ? "" : " (auto)", (unsigned long long)call.vertexHash, (unsigned long long)call.pixelHash);
    if (g_dumpDraws)
    {
        const gpu::ColorInfo c{ r[gpu::RB_COLOR_INFO] };
        const gpu::SurfaceInfo sf{ r[gpu::RB_SURFACE_INFO] };
        LOGW("DUMP draw %u: prim %u idx %u%s vs %016llX ps %016llX -> tile %u pitch %u fmt %u x%u blend %08X mask %X depth %08X",
             g_dumpIndex++, call.primitive, call.indexCount, call.indexed ? "" : " (auto)",
             (unsigned long long)call.vertexHash, (unsigned long long)call.pixelHash, c.BaseTile(), sf.Pitch(),
             c.Format(), sf.MsaaSamples(), r[gpu::RB_BLENDCONTROL0], r[gpu::RB_COLOR_MASK], r[gpu::RB_DEPTHCONTROL]);
        {
            static std::unordered_set<uint64_t> shown;
            auto show = [&](const char* kind, uint64_t hash, const uint32_t* code, size_t words) {
                if (!code || !shown.insert(hash).second) return;
                std::string text; char w[12];
                for (size_t i = 0; i < words && i < 240; i++) { std::snprintf(w, sizeof w, "%08X ", code[i]); text += w; }
                LOGW("DUMP ucode %s %016llX (%zu dwords): %s", kind, (unsigned long long)hash, words, text.c_str());
            };
            show("vs", call.vertexHash, call.vertexCode, call.vertexWords);
            show("ps", call.pixelHash, call.pixelCode, call.pixelWords);
        }
        // What the shader is fed: each vertex fetch constant's buffer, its first
        // dwords as floats, and the viewport and scissor it lands in.
        for (uint32_t slot = 0; slot < 96; slot++)
        {
            const uint32_t w0 = r[gpu::kConstantBaseFetch + slot * 2], w1 = r[gpu::kConstantBaseFetch + slot * 2 + 1];
            if ((w0 & 3) != 3 || !((w1 >> 2) & 0xFFFFFF)) continue;
            const uint32_t va = kernel::FromPhysical(w0 & ~3u);
            if (!va) continue;
            const be32* words = reinterpret_cast<const be32*>(guest::Base() + va);
            float f[12];
            for (int i = 0; i < 12; i++) { const uint32_t v = uint32_t(words[i]); std::memcpy(&f[i], &v, 4); }
            {
                std::string hex;
                char t[12];
                for (int i = 0; i < 15; i++) { std::snprintf(t, sizeof t, "%08X ", uint32_t(words[i])); hex += t; }
                LOGW("DUMP   vfetch %u raw: %s", slot, hex.c_str());
            }
            LOGW("DUMP   vfetch %u: addr %08X size %u dwords endian %u: %g %g %g %g | %g %g %g %g | %g %g %g %g",
                 slot, w0 & ~3u, (w1 >> 2) & 0xFFFFFF, w1 & 3, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11]);
        }
        {
            const uint32_t base = r[0x2307] & 0x1FF;
            static std::vector<uint64_t> shownVs;
            static uint64_t shownVsFrame = UINT64_MAX;
            if (shownVsFrame != g.frames) { shownVs.clear(); shownVsFrame = g.frames; }
            const bool firstVs = std::find(shownVs.begin(), shownVs.end(), call.vertexHash) == shownVs.end();
            if (firstVs) shownVs.push_back(call.vertexHash);
            for (uint32_t c = 0; c < (firstVs ? 256u : 8u); c++)
            {
                float v[4];
                for (int k = 0; k < 4; k++) v[k] = std::bit_cast<float>(r[gpu::kConstantBaseAlu + 4 * (base + c) + k]);
                if (c < 8 || v[0] != 0 || v[1] != 0 || v[2] != 0 || v[3] != 0)
                    LOGW("DUMP   vs c%u (base %u) = %g %g %g %g", c, base, v[0], v[1], v[2], v[3]);
            }
            // Pixel shader constants: SQ_PS_CONST names the window (256 for D3D).
            const uint32_t psBase = r[0x2308] & 0x1FF;
            // Every non-zero one the first time a pixel shader shows up in this
            // dump, the first sixteen after that.
            static std::vector<uint64_t> shown;
            static uint64_t shownFrame = UINT64_MAX;
            if (shownFrame != g.frames) { shown.clear(); shownFrame = g.frames; }
            const bool first = std::find(shown.begin(), shown.end(), call.pixelHash) == shown.end();
            if (first) shown.push_back(call.pixelHash);
            for (uint32_t c = 0; c < (first ? 256u : 16u); c++)
            {
                float v[4];
                for (int k = 0; k < 4; k++) v[k] = std::bit_cast<float>(r[gpu::kConstantBaseAlu + 4 * (std::min(psBase, 256u) + c) + k]);
                if (v[0] != 0 || v[1] != 0 || v[2] != 0 || v[3] != 0)
                    LOGW("DUMP   ps c%u (base %u) = %g %g %g %g", c, psBase, v[0], v[1], v[2], v[3]);
            }
            // The last pixel constant is where D3D9 titles keep their literals (the crowd's alpha
            // threshold is in it), so it is shown for every draw, not only the first of a shader.
            if (!first)
            {
                float v[4];
                for (int k = 0; k < 4; k++) v[k] = std::bit_cast<float>(r[gpu::kConstantBaseAlu + 4 * (std::min(psBase, 256u) + 255) + k]);
                LOGW("DUMP   ps c255 (base %u) = %g %g %g %g", psBase, v[0], v[1], v[2], v[3]);
            }
        }
        {
            // Registers (outside the constant windows) that changed since the last draw.
            static std::vector<uint32_t> previous;
            if (previous.size() != gpu::kRegisterCount) previous.assign(gpu::kRegisterCount, 0);
            std::string diff; char t[40]; int shown = 0;
            for (uint32_t i = 0; i < 0x4000 && i < gpu::kRegisterCount; i++)
                if (r.values[i] != previous[i] && shown++ < 40)
                { std::snprintf(t, sizeof t, " %04X:%08X>%08X", i, previous[i], r.values[i]); diff += t; }
            LOGW("DUMP   regdiff%s", diff.c_str());
            std::memcpy(previous.data(), r.values, gpu::kRegisterCount * 4);
        }
        LOGW("DUMP   modeCntl %08X colorcontrol %08X alpharef %g rb_modecontrol %08X color_info %08X depth_info %08X",
             r[gpu::PA_SU_SC_MODE_CNTL], r[0x2202], std::bit_cast<float>(r[gpu::RB_ALPHA_REF]),
             r[gpu::RB_MODECONTROL], r[gpu::RB_COLOR_INFO], r[gpu::RB_DEPTH_INFO]);
        LOGW("DUMP   viewport: control %08X scale %g,%g offset %g,%g; window scissor %08X..%08X",
             r[gpu::PA_CL_VTE_CNTL], std::bit_cast<float>(r[gpu::PA_CL_VPORT_XSCALE]), std::bit_cast<float>(r[gpu::PA_CL_VPORT_XSCALE + 2]),
             std::bit_cast<float>(r[gpu::PA_CL_VPORT_XSCALE + 1]), std::bit_cast<float>(r[gpu::PA_CL_VPORT_XSCALE + 3]),
             r[gpu::PA_SC_WINDOW_SCISSOR_TL], r[gpu::PA_SC_WINDOW_SCISSOR_BR]);
    }

    {
        const uint32_t index = g_frameDraw++;
        if (index < g_drawLo || index > g_drawHi) return;
    }
    if (g_dumpDraws && call.vertexCode && (!call.indexed || call.primitive == 13))
    {
        xe_memexport::Job job{};
        if (call.indexed) { job.indices = GuestPtr<uint8_t>(call.indexAddress); job.index32 = call.index32; }
        job.registers = r.values; job.vertexCode = call.vertexCode; job.vertexWords = call.vertexWords;
        job.vertexCount = call.indexCount;
        job.firstVertex = r[gpu::VGT_INDX_OFFSET] & 0xFFFFFFu;
        job.physicalBase = GuestPtr<uint8_t>(kernel::FromPhysical(0)); job.physicalSize = 0x20000000;
        xe_memexport::TraceVertices(job, [](const char* text) { LOGW("DUMP   cpu-vs %s", text); });
    }
    // No crowd (PES17_NO_CROWD): all its draws are dropped. Reduced crowd
    // (PES17_CROWD_REDUCED) on an odd frame: only the sprite atlas draws are
    // dropped, before they cost the recorder or the GPU anything; the
    // billboards and composite still draw, from the retained atlas copy.
    if (CrowdOff() && IsCrowdShader(call.pixelHash)) { Skip("crowd off"); return; }
    {
        static env::LiveValue& shadow = env::Live("PES17_PLAYER_SHADOW");
        static env::LiveValue& detail = env::Live("PES17_PLAYER_DETAIL_LOW");
        const gpu::SurfaceInfo sf{ r[gpu::RB_SURFACE_INFO] };
        const bool depthOnly = gpu::EdramMode(r[gpu::RB_MODECONTROL] & 7) == gpu::EdramMode::DepthOnly;
        if (!env::LiveFlag(shadow) && env::LiveState("PES17_PLAYER_SHADOW") == 1 &&
            loadcuts::SunShadowCaster(depthOnly, sf.Pitch(), call.primitive))
        { Skip("sun shadow off"); return; }
        if (env::LiveFlag(detail))
        {
            const uint32_t base = r[gpu::SQ_VS_CONST] & 0x1FF;
            const float x = std::bit_cast<float>(r[gpu::kConstantBaseAlu + 4 * base + 3]);
            const float z = std::bit_cast<float>(r[gpu::kConstantBaseAlu + 4 * (base + 2) + 3]);
            static loadcuts::PlayerParts parts;
            if (parts.Drop(g.frames, call.indexed, call.indexCount, x, z))
            { Skip("player detail low"); return; }
        }
    }
    if (OfficialDrawDropped(r, call)) { Skip("official hidden"); return; }
    if (CrowdAtlasDrawDropped(call.pixelHash)) { Skip("crowd atlas reduced"); return; }
    // Ambient culling (ambient_cull.h): a verified cameraman/staff/board/
    // flag tuple is dropped here, before it costs the recorder or the
    // GPU anything. Stage A's table is empty, so with the switch on this
    // only censuses candidates; off, it is one live-flag load.
    if (AmbientCullOn() && AmbientCullDraw(r, call)) { Skip("ambient cull"); return; }
    // Bisecting a frame (files/skip_ps: pixel shader hashes, one a line).
    for (uint64_t hash : g_skipPixelShaders)
        if (hash == call.pixelHash) { Skip("skip_ps"); return; }
    const VkPrimitiveTopology topology = TopologyFor(call.primitive);
    if (topology == VK_PRIMITIVE_TOPOLOGY_MAX_ENUM) { Skip("primitive type"); return; }

    gpu::detail::SetCurrentDrawStage("Draw_ShaderFor");
    const Shader* vertex = ShaderFor(shader::Type::Vertex, call.vertexHash,
                                     call.vertexCode, call.vertexWords);
    const Shader* pixel = ShaderFor(shader::Type::Pixel, call.pixelHash,
                                    call.pixelCode, call.pixelWords);
    if (!vertex || !pixel) { Skip("shader not translated"); return; }

    // A vertex shader that exports to memory is a compute step: run it on the
    // CPU, where the guest's memory is, before anything reads what it writes.
    // A draw with no colour to write and no depth is nothing else.
    if (vertex->translation.writesMemory && call.vertexCode)
    {
        xe_memexport::Job job{};
        job.registers = r.values;
        job.vertexCode = call.vertexCode;
        job.vertexWords = call.vertexWords;
        job.vertexCount = call.indexCount;
        if (call.indexed)
        {
            job.indices = GuestPtr<uint8_t>(call.indexAddress);
            job.index32 = call.index32;
        }
        job.physicalBase = GuestPtr<uint8_t>(kernel::FromPhysical(0));
        job.physicalSize = 0x20000000;
        static std::atomic<uint32_t> runs{ 0 }, wrote{ 0 };
        const uint32_t stored = xe_memexport::Execute(job);
        wrote += stored;
        if (runs++ < 4 || runs % 20000 == 0)
            LOGI("renderer: memexport %016llX: %u vertices, %u exported (%u/%u so far)",
                 (unsigned long long)call.vertexHash, job.vertexCount, stored, wrote.load(), runs.load());
        if (!(r[gpu::RB_COLOR_MASK] & 0xFFFF) && !gpu::DepthControl{ r[gpu::RB_DEPTHCONTROL] }.ZWrite())
            return;
    }

    VkRect2D scissor{};
    ScissorOf(r, scissor);
    if (!scissor.extent.width || !scissor.extent.height) { Skip("empty scissor"); return; }

    const gpu::SurfaceInfo surface{ r[gpu::RB_SURFACE_INFO] };
    const gpu::ColorInfo colour{ r[gpu::RB_COLOR_INFO] };
    const gpu::DepthInfo depthInfo{ r[gpu::RB_DEPTH_INFO] };
    const gpu::DepthControl depthState{ r[gpu::RB_DEPTHCONTROL] };
    const gpu::ViewportControl viewportControl{ r[gpu::PA_CL_VTE_CNTL] };
    const gpu::EdramMode edramMode = gpu::EdramMode(r[gpu::RB_MODECONTROL] & 7);
    if (!surface.Pitch()) { Skip("no surface pitch"); return; }

    // MW2 clears EDRAM by drawing rectangles with the depth test ALWAYS, depth
    // writes on and the viewport transform off (see ClearAliasedDepth).
    const bool clearRectangles = call.primitive == 8 && depthState.ZWrite() &&
                                 depthState.ZFunc() == 7 &&
                                 !viewportControl.XScale() && !viewportControl.YScale();

    // The depth-only form. Answered before the targets are sized, because the
    // rectangle's scissor is left at its reset value -- 8192 square -- and
    // letting that decide how tall a surface is makes every depth buffer in the
    // frame the largest one this runtime allows.
    if (clearRectangles && edramMode == gpu::EdramMode::DepthOnly)
    {
        if (!BeginFrame()) { Skip("no command buffer"); return; }
        // The rectangle's own z is the clear value (its vertex shader, run on
        // the CPU), through the viewport's z terms if on; its corners say how
        // many EDRAM tiles it covers (80x16 samples a tile; 2x MSAA doubles the
        // rows, 4x the columns as well).
        float depth = 0.0f;
        uint32_t endTile = 2048;
        if (call.vertexCode && !call.indexed)
        {
            xe_memexport::Job job{};
            job.registers = r.values; job.vertexCode = call.vertexCode; job.vertexWords = call.vertexWords;
            job.vertexCount = 1;
            job.firstVertex = r[gpu::VGT_INDX_OFFSET] & 0xFFFFFFu;
            job.physicalBase = GuestPtr<uint8_t>(kernel::FromPhysical(0)); job.physicalSize = 0x20000000;
            float corner[4]{}, maxX = 0, maxY = 0;
            bool have = false;
            for (uint32_t v = 0; v < 3 && v < call.indexCount; v++)
                if (xe_memexport::Position(job, v, corner))
                {
                    if (v == 0) depth = corner[3] != 0.0f ? corner[2] / corner[3] : corner[2];
                    maxX = std::max(maxX, corner[0] + 0.5f);
                    maxY = std::max(maxY, corner[1] + 0.5f);
                    have = true;
                }
            if (have)
            {
                if (viewportControl.ZScale()) depth *= std::bit_cast<float>(r[gpu::PA_CL_VPORT_XSCALE + 4]);
                if (viewportControl.ZOffset()) depth += std::bit_cast<float>(r[gpu::PA_CL_VPORT_XSCALE + 5]);
                if (!viewportControl.XScale() && !viewportControl.YScale() && maxX > 0 && maxY > 0)
                {
                    const uint32_t samples = surface.MsaaSamples();
                    const uint32_t columns = uint32_t(std::ceil(std::max(maxX, float(surface.Pitch())))) * (samples >= 2 ? 2u : 1u);
                    const uint32_t rows = uint32_t(std::ceil(maxY)) * (samples >= 1 ? 2u : 1u);
                    const uint32_t tiles = ((columns + 79u) / 80u) * ((rows + 15u) / 16u);
                    endTile = std::min(2048u, depthInfo.BaseTile() + tiles);
                }
            }
            static std::atomic<int> told{ 0 };
            if (told++ < 6) LOGI("renderer: EDRAM depth clear to %g, tiles %u..%u", depth, depthInfo.BaseTile(), endTile);
        }
        {
            // The stencil is replaced only by a clear that has the stencil test on with a REPLACE op
            // (the reference is then what lands there); with it off the stencil bits are untouched.
            const gpu::StencilRefMask stencilRef{ r[gpu::RB_STENCILREFMASK] };
            const bool writesStencil = depthState.StencilEnable() && depthState.StencilZPass() == 2 &&
                                       (stencilRef.WriteMask() & 0xFF) == 0xFF;
            ClearAliasedDepth(depthInfo.BaseTile(), endTile, depth, writesStencil, stencilRef.Reference());
        }
        if (std::abs(depth) < 1e-6f && (r[gpu::RB_STENCILREFMASK] & 0xFF) == 0)
            ClearAliasedColour(depthInfo.BaseTile());
        Skip("EDRAM depth clear");
        return;
    }

    // The colour-and-depth form comes in pairs that describe one row of EDRAM
    // two ways: the bulk of it as a surface half as wide with twice the sample
    // count, the columns left over at the surface's own count, because a tile
    // is eighty samples wide and a surface is not a whole number of tiles. On
    // the console the pair covers the row exactly once.
    //
    // A target here is an image per sample count, so the wide half would land
    // in an image nothing else draws into, and the world surface would be
    // cleared over the sixty-four columns the other half names and nowhere
    // else. Both halves span the same row of EDRAM, and the rectangle carries
    // clip coordinates its own shader normalised by its own pitch, so drawing
    // it into the surface the world uses, with that surface's viewport, puts it
    // over exactly the columns it names on the hardware. That surface is the
    // one with the *lowest* sample count: the idiom doubles the count to halve
    // the pitch.
    uint32_t usePitch = surface.Pitch();
    uint32_t useSamples = surface.MsaaSamples();
    // A row's width in samples: 2x doubles it (MW2's pairs: half the pitch at
    // twice the count), and 4x -- two by two -- doubles it too, its other factor
    // going into the height (see the y term of the window transform below).
    // PES 2017 clears its player-shadow atlas with a 4x half and a 1x remainder;
    // matching 4x by `pitch << 2` never found the 1x surface, so the 4x half
    // cleared an image nothing reads and the atlas kept the menu's pixels, which
    // the shadow test took for occluders: the whole pitch in shadow.
    if (clearRectangles)
    {
        const auto rowOf = [](uint32_t pitch, uint32_t samples) { return pitch << std::min(samples, 1u); };
        const uint32_t row = rowOf(surface.Pitch(), surface.MsaaSamples());
        const uint32_t format = uint32_t(ColourFormatFor(colour.Format()));
        for (const auto& [key, target] : g.targets)
            if (!key.depth && key.baseTile == colour.BaseTile() && key.format == format &&
                key.samples < useSamples && rowOf(key.pitch, key.samples) == row)
            {
                usePitch = key.pitch;
                useSamples = key.samples;
            }
    }

    // A surface has a pitch but no height: how tall it is only shows in the region
    // the draws cover. Clamped, because a scissor left at its reset value asks for
    // a target taller than any display.
    const uint32_t maxTiles = (2048u > colour.BaseTile()) ? (2048u - colour.BaseTile()) : 0u;
    const uint32_t tilesPerRow = (usePitch + 79u) / 80u;
    const uint32_t maxEdramLines = tilesPerRow ? ((maxTiles / tilesPerRow) * 16u) : 2048u;
    // 4096, not 2048: PES 2017 draws its crowd's sprites into a 128x3328 atlas,
    // and every sprite below row 2048 was dropped as outside the target.
    const uint32_t maxAllowedHeight = std::min(4096u, std::max(32u, maxEdramLines));
    const uint32_t width = std::min(usePitch, 2048u);
    const uint32_t height = std::clamp(uint32_t(scissor.offset.y) + scissor.extent.height,
                                       32u, maxAllowedHeight);

    gpu::detail::SetCurrentDrawStage("Draw_EnsureTarget");
    Target* colourTarget = EnsureTarget({ colour.BaseTile(), usePitch,
                                          uint32_t(ColourFormatFor(colour.Format())),
                                          useSamples, false },
                                        width, height, colour.Format());
    Target* depthTarget = EnsureTarget(DepthKey(depthInfo.BaseTile(), uint32_t(g.depthFormat),
                                                useSamples),
                                        width, height, depthInfo.Format());
    if (!colourTarget || !depthTarget) return;
    // An oversized depth image left from a full-frame surface, paired
    // with a narrower colour surface at scale 1, clips the pass to the
    // depth image's host width (640 colour, 1280 depth at 7/16: 560
    // pixels, right 12.5% black). Remake the depth image at the
    // colour surface's scale and size for this pairing.
    if (dynscale::PairClipsColour(colourTarget->width, colourTarget->scale,
                                  depthTarget->width, depthTarget->scale))
    {
        EndPass();
        depthTarget = EnsureTarget(DepthKey(depthInfo.BaseTile(), uint32_t(g.depthFormat),
                                            useSamples),
                                   width, height, depthInfo.Format(),
                                   colourTarget->scale);
        if (!depthTarget) return;
    }

    // In a frame dump, what the stencil buffer holds when a draw that tests it for EQUAL begins: the
    // crowd's composite is one, and it draws only where the billboard passes marked the stencil.
    static int uiStencilDumps = 0;
    static uint64_t uiStencilFrame = UINT64_MAX;
    if (uiStencilFrame != g.frames) { uiStencilFrame = g.frames; uiStencilDumps = 0; }
    // The first few draws of the interface's sprite shader as well: it tests stencil for EQUAL 1.
    const bool uiSprite = call.pixelHash == 0xB401ACD7DE3D19F7ull && uiStencilDumps < 6 && uiStencilDumps++ >= 0;
    const bool crowdShader = uiSprite || call.pixelHash == 0xB4BBEAC4E75DDB31ull || call.pixelHash == 0x70F64A42C2C649AAull ||
                             call.pixelHash == 0xD0C7E9595FC160B9ull;
    if (g_dumpDraws && ((depthState.StencilEnable() && depthState.StencilFunc() == 2) || crowdShader) && depthTarget->image)
    {
        if (g.recording) Submit(true);
        const uint32_t w = HostOf(depthTarget->width, depthTarget->scale);
        const uint32_t h = HostOf(depthTarget->height, depthTarget->scale);
        const std::vector<uint8_t> stencil = ReadColourImage(depthTarget->image,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, w, h, 1, VK_IMAGE_ASPECT_STENCIL_BIT);
        if (!stencil.empty())
        {
            uint64_t counts[256]{};
            for (uint8_t v : stencil) counts[v]++;
            std::string line;
            for (int v = 0; v < 256; v++)
                if (counts[v]) { char t[40]; std::snprintf(t, sizeof t, " %02X:%llu", v, (unsigned long long)counts[v]); line += t; }
            const gpu::StencilRefMask ref{ r[gpu::RB_STENCILREFMASK] };
            LOGW("DUMP   stencil before draw %u (%ux%u, tile %u samples %u; stencil %s func %u ref %02X mask %02X wmask %02X, ops fail %u zpass %u zfail %u):%s",
                 g_dumpIndex - 1, w, h, depthInfo.BaseTile(), unsigned(depthTarget->samples), depthState.StencilEnable() ? "on" : "off",
                 depthState.StencilFunc(), ref.Reference(), ref.Mask(), ref.WriteMask(), depthState.StencilFail(), depthState.StencilZPass(),
                 depthState.StencilZFail(), line.c_str());
#ifdef PES17_ANDROID
            const std::string dir = android::GetPaths().external + "/frame_images";
            mkdir(dir.c_str(), 0775);
            char name[96]; std::snprintf(name, sizeof name, "/stencil_before_%u.pgm", g_dumpIndex - 1);
            if (std::FILE* out = std::fopen((dir + name).c_str(), "wb"))
            {
                std::fprintf(out, "P5\n%u %u\n255\n", w, h);
                std::fwrite(stencil.data(), 1, stencil.size(), out);
                std::fclose(out);
            }
#endif
        }
    }

    if (!BeginFrame()) { Skip("no command buffer"); return; }

    // A colour-and-depth clearing rectangle clears the stencil of the depth image it is drawn into, and
    // -- as the console's one EDRAM buffer would -- of the same tile's images at other sample counts.
    // The interface's own clear (the match intro's team board, the half-time stats) is a stencil-only
    // rectangle, in depth-only mode: depth test and depth write off, stencil ALWAYS with REPLACE -- not a
    // clearRectangles draw, which needs the depth write -- so the crowd's marks in the 1x image outlived
    // it, and the board's sprites, which test the stencil for EQUAL 1, failed over every crowd pixel
    // behind them.
    const bool stencilClearRectangle = call.primitive == 8 && !depthState.ZWrite() &&
                                       depthState.StencilEnable() && depthState.StencilFunc() == 7 &&
                                       !viewportControl.XScale() && !viewportControl.YScale();
    if (((clearRectangles && edramMode != gpu::EdramMode::DepthOnly) || stencilClearRectangle) &&
        depthState.StencilEnable() && depthState.StencilZPass() == 2)
    {
        const gpu::StencilRefMask clearRef{ r[gpu::RB_STENCILREFMASK] };
        if (g_dumpDraws)
        {
            int others = 0;
            for (const auto& [k, t] : g.targets) if (t.depth && k.baseTile == depthInfo.BaseTile() && t.image != depthTarget->image) others++;
            LOGW("DUMP   clearing rectangle with stencil replace: tile %u, wmask %02X, %d other depth image(s) at the tile", depthInfo.BaseTile(), clearRef.WriteMask(), others);
        }
        if ((clearRef.WriteMask() & 0xFF) == 0xFF)
            ClearAliasedStencil(*depthTarget, depthInfo.BaseTile(), clearRef.Reference());
    }

    // Both keys carry the surface's sample count, so the two agree unless a
    // depth image made under another count is reused; a framebuffer cannot mix
    // them.
    if (colourTarget->samples != depthTarget->samples) { Skip("sample counts differ"); return; }
    const uint32_t passWidth = std::min(colourTarget->width, depthTarget->width);
    const uint32_t passHeight = std::min(colourTarget->height, depthTarget->height);
    // What this draw touches of the pass, in the title's pixels and rounded up to
    // 64: the render area it asks for (see State::passAreaWidth).
    uint32_t reachX = std::max(0, scissor.offset.x) + scissor.extent.width;
    uint32_t reachY = std::max(0, scissor.offset.y) + scissor.extent.height;
    if (g.smallPasses && clearRectangles)
    {
        // Only the rectangle's own extent counts: see ClearRectangleReach.
        uint32_t rectX = 0, rectY = 0;
        if (ClearRectangleReach(r, call, rectX, rectY)) { reachX = std::min(reachX, rectX); reachY = std::min(reachY, rectY); }
    }
    const uint32_t touchedWidth = std::min(passWidth, (reachX + 63u) & ~63u);
    const uint32_t touchedHeight = std::min(passHeight, (reachY + 63u) & ~63u);
    const bool sameViews = colourTarget->view == g.currentColour && depthTarget->view == g.currentDepth;
    const bool outgrown = sameViews && g.smallPasses &&
        (touchedWidth > g.passAreaWidth || touchedHeight > g.passAreaHeight);
    if (!sameViews || outgrown)
    {
        gpu::detail::SetCurrentDrawStage("Draw_BeginRendering");
        if (diag::kOn && TracePasses() && DiagnoseHere() && g.passFrames <= TracePasses())
            LOGK("pass: %ux%u colour at tile %u, %ux drawn %ux, mask %08X, depth %08X, mode %u,"
                 " scissor %d,%d %ux%u, after %llu draws; depth tile %u %ux, %llu draws,"
                 " cleared %s",
                 colourTarget->width, colourTarget->height, colour.BaseTile(),
                 1u << surface.MsaaSamples(), unsigned(colourTarget->samples), r[gpu::RB_COLOR_MASK],
                 r[gpu::RB_DEPTHCONTROL], unsigned(edramMode),
                 scissor.offset.x, scissor.offset.y, scissor.extent.width,
                 scissor.extent.height, (unsigned long long)g.drawsRecorded,
                 depthInfo.BaseTile(), unsigned(depthTarget->samples),
                 (unsigned long long)depthTarget->draws,
                 depthTarget->depthClearedIn == g.frames ? "this frame" : "not this frame");
        // A pass that is outgrown is reopened over the whole surface, so one pass breaks
        // at most once for it.
        BeginRendering(*colourTarget, *depthTarget, passWidth, passHeight,
                       outgrown ? passWidth : touchedWidth, outgrown ? passHeight : touchedHeight);
    }

    if (Timing())
        g.setupNanoseconds += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - setupFrom).count());

    // Before the constants, because the highest index in the run is what says how
    // much of the vertex buffer the fetch constants have to bring across.
    uint32_t indexOffset = 0;
    uint32_t lowestVertex = 0;
    uint32_t highestVertex = call.indexCount ? call.indexCount - 1 : 0;
    // The guest's strip cut (primitive_restart.h): the pipeline
    // enables it and the index copy rewrites its reset value.
    const bool primitiveRestart =
        restart::Enabled(r[gpu::PA_SU_SC_MODE_CNTL], call.primitive);
    if (call.indexed)
    {
        if (!call.indexAddress || !call.indexCount) { Skip("indexed draw with no indices"); return; }
        Stopwatch indices(g.indexNanoseconds);
        uint32_t restarts = 0;
        indexOffset = WriteIndices(call.indexAddress, call.indexCount, call.index32,
                                   lowestVertex, highestVertex,
                                   r[gpu::VGT_MULTI_PRIM_IB_RESET_INDX],
                                   primitiveRestart, restarts);
        if (indexOffset == UINT32_MAX) { Skip("frame arena full"); return; }
        if (primitiveRestart)
            NotePrimitiveRestart(call.primitive, r[gpu::VGT_MULTI_PRIM_IB_RESET_INDX],
                                 restarts, call.vertexHash, call.indexCount);
    }

    // Three vertices a rectangle, and the fourth corner is written into the arena
    // beside them: without it a clear covers the triangle it names and the rest of
    // the surface keeps what earlier frames left there.
    const uint32_t rectangles =
        (call.primitive == 8 && !call.indexed) ? call.indexCount / 3 : 0;
    // VGT_INDX_OFFSET is added to every vertex index. A batch of sprites in one
    // buffer is drawn with it: one draw a quad, the offset stepping by four, so the
    // draws that name the same fetch constant still read different vertices.
    const uint32_t vertexBias = rectangles ? 0 : (r[gpu::VGT_INDX_OFFSET] & 0xFFFFFFu);
    lowestVertex += vertexBias;
    highestVertex += vertexBias;
    if (call.primitive == 8 && !rectangles) { Skip("rectangle list this pass cannot expand"); return; }

    // The match ball (ball_draw.h): PES 2017's vertex shaders at this
    // title's ball-model index counts -- a tuple no device run has
    // matched yet, so the cheat and frame generation's ball placement
    // stay inert and candidate draws are logged for identification.
    const bool ballDraw = balldraw::IsBallDraw(call.vertexHash, call.indexCount);
    if (ballDraw)
    {
        static std::atomic<bool> announced{ false };
        if (!announced.exchange(true, std::memory_order_relaxed))
            LOGI("renderer: ball draw matched (vs %016llX, %u indices)",
                 (unsigned long long)call.vertexHash, call.indexCount);
    }
    else if (call.indexed && call.indexCount >= 48 && call.indexCount <= 6000 &&
             (balldraw::IsBallVertexShader(call.vertexHash) ||
              balldraw::IsBallIndexCount(call.indexCount)))
    {
        // Candidate census (ball_draw.h): the PES 2017 tuple matches
        // nothing here, so name every draw that could be the ball --
        // either shader at any count, any shader at a ball-model count --
        // once per (shader, count), capped. One match run then shows
        // which tuple repeats every frame in the colour pass.
        struct Candidate { std::atomic<uint64_t> vs; std::atomic<uint32_t> count; };
        static Candidate candidates[24]{};
        static std::atomic<unsigned> candidateNext{ 0 };
        bool known = false;
        for (auto& seen : candidates)
            if (seen.vs.load(std::memory_order_relaxed) == call.vertexHash &&
                seen.count.load(std::memory_order_relaxed) == call.indexCount)
                known = true;
        if (!known && candidateNext.load(std::memory_order_relaxed) < 24)
        {
            Candidate& slot = candidates[candidateNext.fetch_add(
                1, std::memory_order_relaxed)];
            slot.vs.store(call.vertexHash, std::memory_order_relaxed);
            slot.count.store(call.indexCount, std::memory_order_relaxed);
            LOGI("renderer: ball candidate draw vs %016llX ps %016llX at %u "
                 "indices (primitive %u)",
                 (unsigned long long)call.vertexHash,
                 (unsigned long long)call.pixelHash, call.indexCount,
                 call.primitive);
        }
    }
    const bool isBall = g.ballScale != 1.0f && ballDraw;
    if (ballDraw && call.vertexHash == balldraw::kColourVertexShader &&
        !g.frameBall.seen && vk::framegen::WantsBall())
        NoteBall(r, call);
    const ConstantOffsets constants =
        [&] { Stopwatch watch(g.constantsNanoseconds);
              return WriteConstants(r, vertex->translation, pixel->translation,
                                    lowestVertex, highestVertex, rectangles,
                                    isBall ? g.ballScale : 1.0f); }();
    if (!constants.ok) { Skip("frame arena full"); return; }
    // Geometry probe: exploded polygons with the interface intact mean a
    // world draw's matrix, indices or vertex window went wrong. Name the
    // first draws whose model rows are non-finite/huge or whose index span
    // is wildly sparse, with the arena state that could have fed them.
    {
        const uint32_t base = std::min(
            gpu::ConstantWindow{r[gpu::SQ_VS_CONST]}.Base(), 256u);
        const uint32_t first = gpu::kConstantBaseAlu + base * 4;
        bool suspect = false;
        float worst = 0.0f;
        for (uint32_t i = 0; i < 12; i++)
        {
            const float value = std::bit_cast<float>(r.values[first + i]);
            if (!std::isfinite(value) || std::fabs(value) > 1.0e6f)
            {
                suspect = true;
                worst = value;
                break;
            }
        }
        const uint64_t span = uint64_t(highestVertex) - lowestVertex + 1;
        const bool sparse = call.indexed && call.indexCount >= 48 &&
                            span > uint64_t(call.indexCount) * 64;
        if (suspect || sparse)
        {
            static uint64_t told = 0;
            if (told++ < 24)
                LOGI("geometryprobe: suspect draw frame %llu slot %u arena %u KB "
                     "vs %016llX ps %016llX primitive %u indices %u vertices "
                     "%u..%u span %llu restart %u pass %ux%u scale %.4f "
                     "model-worst %.4g",
                     (unsigned long long)g.frames, g.slot, g.arenaUsed / 1024,
                     (unsigned long long)call.vertexHash,
                     (unsigned long long)call.pixelHash, call.primitive,
                     call.indexCount, lowestVertex, highestVertex,
                     (unsigned long long)span, primitiveRestart ? 1u : 0u,
                     passWidth, passHeight, double(g.currentScale),
                     double(worst));
        }
    }
    // From here to the first command recorded: the pipeline key, the texture
    // descriptor set and the viewport.
    const auto stateFrom = Timing() ? std::chrono::steady_clock::now()
                                    : std::chrono::steady_clock::time_point{};

    if (rectangles)
    {
        indexOffset = Allocate(rectangles * 6 * 2, kArenaIndices);
        if (indexOffset == UINT32_MAX) { Skip("frame arena full"); return; }
        uint16_t* list = reinterpret_cast<uint16_t*>(g.arenaMapped + indexOffset);
        for (uint32_t rect = 0; rect < rectangles; rect++)
        {
            const uint16_t a = uint16_t(rect * 3), b = uint16_t(rect * 3 + 1);
            const uint16_t c = uint16_t(rect * 3 + 2);
            const uint16_t d = uint16_t(rectangles * 3 + rect);   // the corner made here
            const uint16_t six[6] = { a, b, c, a, c, d };
            std::memcpy(list + rect * 6, six, sizeof six);
        }
    }

    // A quad list (primitive 13) has no Vulkan topology: each four vertices
    // become two triangles, a b c and a c d, through an index list written here.
    // PES 2017 draws its pitch so -- two passes of 13-17 thousand indices before
    // the scene -- and without them the grass was the scene's grey.
    const uint32_t quads = call.primitive == 13 ? call.indexCount / 4 : 0;
    const bool quadsWide = quads && (call.indexed ? call.index32 : call.indexCount > 0xFFFF);
    if (call.primitive == 13)
    {
        if (!quads) { Skip("quad list of fewer than four vertices"); return; }
        const uint32_t size = quadsWide ? 4 : 2;
        const uint32_t expanded = Allocate(quads * 6 * size, kArenaIndices);
        if (expanded == UINT32_MAX) { Skip("frame arena full"); return; }
        // The indices come from guest memory (big-endian, as WriteIndices reads them), not back
        // out of the arena, and the list is built here and copied in once: the arena is
        // write-combined, uncached memory on Mali, where reading it an index at a time and
        // storing two bytes at a time made the crowd's billboards (quad lists of thousands)
        // cost the POCO X7 Pro about 12 ms of CPU a frame, 45 fps against 53 without them.
        const uint8_t* const guestIndices = guest::Base() + call.indexAddress;
        const auto index = [&](uint32_t i) -> uint32_t {
            if (!call.indexed) return i;
            if (call.index32)
            {
                uint32_t value;
                std::memcpy(&value, guestIndices + size_t(i) * 4, 4);
                return __builtin_bswap32(value);
            }
            uint16_t value;
            std::memcpy(&value, guestIndices + size_t(i) * 2, 2);
            return __builtin_bswap16(value);
        };
        static thread_local std::vector<uint32_t> wide;
        static thread_local std::vector<uint16_t> narrow;
        if (quadsWide) wide.resize(size_t(quads) * 6);
        else narrow.resize(size_t(quads) * 6);
        for (uint32_t q = 0; q < quads; q++)
        {
            const uint32_t a = index(q * 4), b = index(q * 4 + 1), c = index(q * 4 + 2), d = index(q * 4 + 3);
            const uint32_t six[6] = { a, b, c, a, c, d };
            for (uint32_t k = 0; k < 6; k++)
            {
                if (quadsWide) wide[size_t(q) * 6 + k] = six[k];
                else narrow[size_t(q) * 6 + k] = uint16_t(six[k]);
            }
        }
        if (quadsWide) std::memcpy(g.arenaMapped + expanded, wide.data(), wide.size() * 4);
        else std::memcpy(g.arenaMapped + expanded, narrow.data(), narrow.size() * 2);
        indexOffset = expanded;
    }

    // PES17_TRACE_SHADER_VERTS=<hex> dumps what a draw actually hands the GPU: the
    // fetch constants after rewriting, the vertices they name, and the first
    // float constants. A sprite the title projects on the CPU carries its clip
    // positions in the vertex data itself, so "why is this quad a fifth of the
    // screen" is answered here, without a capture.
    const bool named = diag::kOn && TracedShaders().Names(call.vertexHash, call.pixelHash);
    if (named) g.vertsMatched++;
    if (named && DiagnoseHere() && g.vertsTraced < 24)
    {
        g.vertsTraced++;
        const auto viewportTerm = [&](uint32_t i) {
            return std::bit_cast<float>(r[gpu::PA_CL_VPORT_XSCALE + i]);
        };
        LOGK("verts: colour tile %u %ux %ux%u, depth tile %u, mask %08X, mode %u,"
             " depthcontrol %08X, %u rectangle(s), viewport scale/offset"
             " x %.1f/%.1f y %.1f/%.1f z %.4f/%.4f, scissor %d,%d %ux%u",
             colour.BaseTile(), 1u << surface.MsaaSamples(),
             colourTarget->width, colourTarget->height, depthInfo.BaseTile(),
             r[gpu::RB_COLOR_MASK], unsigned(edramMode), r[gpu::RB_DEPTHCONTROL],
             rectangles, viewportTerm(0), viewportTerm(1), viewportTerm(2), viewportTerm(3),
             viewportTerm(4), viewportTerm(5),
             scissor.offset.x, scissor.offset.y, scissor.extent.width, scissor.extent.height);
        if (g.vertsTraced == 1)
            LOGK("verts: the shader itself: %s",
                 shader::Describe(vertex->translation).c_str());
        LOGK("verts: %016llX/%016llX primitive %u, %u %sindices, vertices %u..%u",
             (unsigned long long)call.vertexHash, (unsigned long long)call.pixelHash,
             call.primitive, call.indexCount, call.indexed ? "" : "auto ",
             lowestVertex, highestVertex);
        const float* c = reinterpret_cast<const float*>(g.arenaMapped + constants.vertexFloats);
        for (uint32_t row = 0; row < 8; row++)
            LOGK("verts:   c%-2u %9.4f %9.4f %9.4f %9.4f", row,
                 c[row * 4], c[row * 4 + 1], c[row * 4 + 2], c[row * 4 + 3]);
        const uint32_t* fetch = reinterpret_cast<const uint32_t*>(g.arenaMapped + constants.fetch);
        for (uint32_t slot = 0; slot < 96; slot++)
        {
            const uint32_t* entry = fetch + slot * 4;
            if ((entry[0] & 3) != 3 || !entry[1]) continue;
            const uint32_t stride = vertex->translation.vertexFetchStride[slot];
            LOGK("verts:   fetch slot %u: arena %08X, %u dwords declared, stride %u",
                 slot, entry[0] & ~3u, (entry[1] >> 2) & 0xFFFFFF, stride);
            if (!stride || stride > 32) continue;
            // Past highestVertex by the rectangle count: the fourth corner of
            // each rectangle is written after the vertices the title gave.
            const uint32_t last = highestVertex + rectangles;
            for (uint32_t v = lowestVertex; v <= last && v < lowestVertex + 8; v++)
            {
                const uint32_t at = (entry[0] & ~3u) + v * stride * 4;
                if (at + stride * 4 > g.arenaBytes) break;
                // Hex as well as float: several of a vertex's dwords are packed
                // attributes, which read as floats are nonsense. The copy holds
                // the guest's big-endian bytes.
                const uint32_t* u = reinterpret_cast<const uint32_t*>(g.arenaMapped + at);
                char line[512];
                int n = std::snprintf(line, sizeof line, "verts:     v%-3u", v);
                for (uint32_t w = 0; w < stride && w < 8; w++)
                    n += std::snprintf(line + n, sizeof line - n, " %08X", u[w]);
                n += std::snprintf(line + n, sizeof line - n, "  |");
                for (uint32_t w = 0; w < stride && w < 4; w++)
                    n += std::snprintf(line + n, sizeof line - n, " %11.4f",
                                       std::bit_cast<float>(__builtin_bswap32(u[w])));
                LOGK("%s", line);
            }
        }
    }

    if constexpr (diag::kOn)
    {
        if (!OnlyShaders().hashes.empty() && !OnlyShaders().Names(call.vertexHash, call.pixelHash))
        { Skip("not the shader asked for"); return; }
        if (SkipShaders().Names(call.vertexHash, call.pixelHash))
        { Skip("the shader asked to be skipped"); return; }
    }

    PipelineKey key;
    key.vertexShader = call.vertexHash;
    key.pixelShader = call.pixelHash;
    key.colourFormat = uint32_t(colourTarget->format);
    key.depthFormat = uint32_t(depthTarget->format);
    key.topology = uint32_t(topology);
    key.primitiveRestart = primitiveRestart ? 1 : 0;
    // A shader writing nothing and a depth test rejecting everything leave the
    // same surface behind; PES17_NO_DEPTH_TEST tells them apart in one run.
    static const bool noDepth = diag::Flag("PES17_NO_DEPTH_TEST");
    // The depth and stencil tests and the culling are set per draw (below),
    // not built into the pipeline.
    uint32_t depthControl = noDepth ? 0 : r[gpu::RB_DEPTHCONTROL];
    uint32_t modeCntl = r[gpu::PA_SU_SC_MODE_CNTL];
    key.blendControl = r[gpu::RB_BLENDCONTROL0];
    key.colourMask = r[gpu::RB_COLOR_MASK];
    key.samples = colourTarget->samples;
    if (vk::pipeline::StaticStates())
    {
        key.depthControl = depthControl;
        key.modeCntl = modeCntl;
    }
    gpu::detail::SetCurrentDrawStage("Draw_EnsurePipeline");
    bool newPipeline = false;
#ifdef PES17_ANDROID
    VkPipeline built = FindPipeline(key);
    // A draw into a small off-screen surface -- the kits PES 2017 composes once
    // per player during the load, their numbers and names, the crowd's atlas --
    // is not drawn again next frame: skipped while its pipeline compiles, it is
    // lost for good (one player, always the same, played in black). Those are
    // compiled now, waiting for it; full-screen passes still skip a frame
    // rather than stall the game.
    if (!built && colourTarget->width < 640)
    {
        Stopwatch watch(g.pipelineNanoseconds);
        built = EnsurePipeline(key, *vertex, *pixel, &newPipeline);
        if (!built) { NoteSkippedDraw(key, *colourTarget); Skip("pipeline rejected"); return; }
    }
    // The surface of the match itself -- Exhibition's is 1040x1024 32_FLOAT in
    // the 2026-11-23 trace -- is composed once in the same way: the first draw
    // into it was skipped with draws 0, and the kit it writes was never drawn
    // again, leaving one player black for the whole match until leaving the
    // menu made a new target and drew it again. draws counts the draws recorded
    // into this instance of the target, incremented only when one is really
    // recorded, a draw with no colour included; a skipped draw does not raise
    // it. A target whose every draw was skipped therefore stays at 0, and this
    // rule comes back on the next frame until it succeeds or the budget or the
    // denylist stops it -- the retry wanted, not a bug. A target evicted and
    // made again starts from 0. Build it now unless the session says no
    // (budget, denylist, retry wait). The breaker is not asked: a slow build on
    // the switch path must not switch this rule off before the kit is made,
    // and the 5000 ms budget bounds it anyway. The cooldown and the frame cap
    // pace a run of builds, and this is a single one. The small surfaces above
    // are built unconditionally already, so only a large one reaches this.
    // A refusal or a lost race is permanent here: the kit is composed once,
    // there is no second draw, so the surface is never drawn again. If the
    // worker happens to be building the key (IsBuilding), this rule stands down
    // and the draw is lost the same way; the <640 rule does not wait for a
    // build in progress either. That is rare, since a key with rec 0 is never
    // prewarmed and the worker only starts one after an earlier skip.
    // On by default, so env::Flag cannot be used: it reads unset as off. "0" is
    // the kill switch, and the draw then takes the skip path as before with the
    // diagnostics still recording it.
    static const bool firstDrawSync = [] {
        const char* value = env::Text("PES17_FIRSTDRAW_SYNC");
        return !value || !(value[0] == '0' && value[1] == 0);
    }();
    if (!built && colourTarget->width >= 640 && colourTarget->draws == 0 &&
        firstDrawSync && !warmup::IsBuilding(key) &&
        warmup::SyncCompileAllowed(key, /*firstDraw=*/true))
    {
        const auto began = std::chrono::steady_clock::now();
        warmup::SyncFail reason = warmup::SyncFail::None;
        {
            Stopwatch watch(g.pipelineNanoseconds);
            built = EnsurePipelineSync(key, *vertex, *pixel, &newPipeline, &reason);
        }
        const uint32_t tookMs = uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - began).count());
        // Built: drawn below, and not enqueued. Not built: the enqueue and skip
        // below, and NoteSyncCompile records why. There is no retry from here:
        // the draw is the surface's only one, so a refusal is not a wait for
        // the next frame.
        warmup::NoteSyncCompile(key, colourTarget->width, built != nullptr, tookMs, reason,
                                /*firstDraw=*/true);
    }
    // The same for a draw into a surface the size of the frame -- the world
    // pass, its composite: skipped while the pipeline compiles, it leaves a hole
    // (the reporter's green block). PES17_SYNC_LARGE_PIPELINES builds it on the
    // frame that needs it instead: under a cooldown of eight times the last
    // build's time (20 ms at least) from its end, one success a frame, 5000 ms
    // or 100 builds a session and 40 ms of builds a frame, with a key that fails
    // denied -- a driver out of memory gets one retry 30 frames later, anything
    // else none. A build that takes too long gives the rest of the session back
    // to the background worker (State::syncBroken). Off, the draw is skipped
    // exactly as before.
    if (!built && colourTarget->width >= 640)
    {
        static const bool syncLargePipelines = env::Flag("PES17_SYNC_LARGE_PIPELINES");
        // A frame already over 25 ms (40 fps) has room for a build in it; one at
        // 60 Hz does not, and skipping the draw costs less than the stall.
        constexpr uint64_t kSlowFrameNanoseconds = 25000000;
        if (syncLargePipelines && !g.syncBroken && g.frames != g.lastSyncFrame &&
            g.lastFrameNanoseconds >= kSlowFrameNanoseconds &&
            !warmup::SyncFrameCapped() && !warmup::IsBuilding(key) &&
            warmup::SyncCompileAllowed(key, /*firstDraw=*/false))
        {
            const auto began = std::chrono::steady_clock::now();
            warmup::SyncFail reason = warmup::SyncFail::None;
            {
                Stopwatch watch(g.pipelineNanoseconds);
                built = EnsurePipelineSync(key, *vertex, *pixel, &newPipeline, &reason);
            }
            const uint32_t tookMs = uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - began).count());
            // Built: drawn below, and not enqueued. Not built: the enqueue and
            // skip below; NoteSyncCompile records why, and whether this key is
            // tried again (not after losing the race to the background worker).
            warmup::NoteSyncCompile(key, colourTarget->width, built != nullptr, tookMs, reason,
                                    /*firstDraw=*/false);
        }
    }
    if (!built)
    {
        Recorded rec{ key.vertexShader, key.pixelShader,
                      uint32_t(colourTarget->format), uint32_t(depthTarget->format),
                      key.topology, depthControl, key.blendControl,
                      key.colourMask, modeCntl, key.samples };
        EnqueuePipelineWarmup(rec, /*highPriority=*/true);
        // Only this path records a key for the next run: the draw reached here
        // at least 640 px wide (a smaller surface built above or returned as a
        // rejection) and its pipeline is compiling, not refused. NoteSkippedRecord
        // leaves a key the sync path refused deterministically out of the list.
        warmup::NoteSkippedRecord(rec);
        NoteSkippedDraw(key, *colourTarget);
        Skip("pipeline compiling asynchronously in background");
        return;
    }
#else
    VkPipeline built = [&] { Stopwatch watch(g.pipelineNanoseconds);
                             return EnsurePipeline(key, *vertex, *pixel, &newPipeline); }();
    if (!built) { NoteSkippedDraw(key, *colourTarget); Skip("pipeline rejected"); return; }
#endif
    // What the background worker built for draws since the last look goes into
    // the shader cache too, so the next run prewarms it.
    {
        static uint32_t tick = 0;
        if ((++tick & 255) == 0 && ShaderCachePath())
        {
            std::vector<Recorded> built = TakeBuiltForDraws();
            if (!built.empty())
            {
                for (const Recorded& rec : built)
                {
                    g.recordedKeys.insert(KeyOfRecorded(rec));
                    // The pipeline exists now, so the skipped list has nothing
                    // left to do for it: the file shrinks as skips are paid off.
                    warmup::ForgetSkipped(rec);
                }
                g.recorded.insert(g.recorded.end(), built.begin(), built.end());
                WriteShaderCache();
            }
        }
    }
    if (built && newPipeline && ShaderCachePath())
    {
        g.recorded.push_back({ key.vertexShader, key.pixelShader,
                               uint32_t(colourTarget->format), uint32_t(depthTarget->format),
                               key.topology, depthControl, key.blendControl,
                               key.colourMask, modeCntl, key.samples });
        g.recordedKeys.insert(key);
        static uint32_t s_lastSaved = 0;
        if (g.recorded.size() - s_lastSaved >= 5)
        {
            s_lastSaved = uint32_t(g.recorded.size());
            WriteShaderCache();
        }
    }

    // What each slot is declared as, so a texture of another kind is not bound
    // there. The two stages share the set; where both sample a slot the pixel
    // shader's reading wins, and the title has not been seen to disagree.
    uint8_t kinds[vk::textures::kSlots];
    for (uint32_t s = 0; s < vk::textures::kSlots; s++)
        kinds[s] = (pixel->translation.textureMask & (1u << s))
                       ? pixel->translation.textureKinds[s]
                       : vertex->translation.textureKinds[s];
    uint32_t scaledSlots = 0;
    float copyScale = g.sceneScale;
    uint32_t textureIndices[bindings::kTextureSlots]{};
    gpu::detail::SetCurrentDrawStage("Draw_TextureSetFor");
    VkDescriptorSet textureSet = TextureSetFor(
        r, vertex->translation.textureMask | pixel->translation.textureMask, kinds, scaledSlots,
        copyScale, textureIndices);
    if (!textureSet) { Skip("no texture descriptor set"); return; }

    VkViewport viewport{};
    ViewportOf(r, scissor, viewport);
    if (g_dumpDraws)
        LOGW("DUMP   scissor %d,%d %ux%u viewport %g,%g %gx%g depth %g..%g",
             scissor.offset.x, scissor.offset.y, scissor.extent.width, scissor.extent.height,
             viewport.x, viewport.y, viewport.width, viewport.height, viewport.minDepth, viewport.maxDepth);

    if (scissor.offset.x < 0)
    {
        if (int32_t(scissor.extent.width) + scissor.offset.x <= 0) { Skip("scissor off-screen"); return; }
        scissor.extent.width = uint32_t(int32_t(scissor.extent.width) + scissor.offset.x);
        scissor.offset.x = 0;
    }
    if (scissor.offset.y < 0)
    {
        if (int32_t(scissor.extent.height) + scissor.offset.y <= 0) { Skip("scissor off-screen"); return; }
        scissor.extent.height = uint32_t(int32_t(scissor.extent.height) + scissor.offset.y);
        scissor.offset.y = 0;
    }
    // A pass opened over part of the surface draws within it: whatever reaches past was
    // made a bigger pass above (outgrown), except a clearing rectangle's reset scissor.
    const uint32_t clipWidth = g.smallPasses && g.passAreaWidth ? std::min(g.currentWidth, g.passAreaWidth) : g.currentWidth;
    const uint32_t clipHeight = g.smallPasses && g.passAreaHeight ? std::min(g.currentHeight, g.passAreaHeight) : g.currentHeight;
    if (uint32_t(scissor.offset.x) >= clipWidth || uint32_t(scissor.offset.y) >= clipHeight)
    { Skip("scissor outside target"); return; }

    scissor.extent.width = std::min(scissor.extent.width,
                                    clipWidth - uint32_t(scissor.offset.x));
    scissor.extent.height = std::min(scissor.extent.height,
                                     clipHeight - uint32_t(scissor.offset.y));
    if (!scissor.extent.width || !scissor.extent.height) { Skip("empty scissor"); return; }

    // Undistorted interface (hud_fit.h): a classified draw's viewport and
    // scissor are pre-shrunk about the frame's centre, in the title's
    // pixels before the host scale below, so the presenter's stretch
    // restores its authored proportions. The bound-state comparisons
    // further down see the changed rectangles and re-emit them, and the
    // next ordinary draw re-emits its own. Anything unclassified after
    // the resolve is counted by shader for the coverage line.
    bool hudWindowCorrection = false;
    if (HudFitActive())
    {
        hudfit::Draw hud;
        hud.armed = g_hudArmed;
        hud.targetWidth = colourTarget->width;
        hud.targetHeight = colourTarget->height;
        hud.depthWrite = depthState.ZWrite();
        hud.depthTest = depthState.ZEnable();
        hud.depthFunc = depthState.ZFunc();
        hud.stencilEnable = depthState.StencilEnable();
        hud.stencilZPass = depthState.StencilZPass();
        hud.stencilWriteMask = gpu::StencilRefMask{ r[gpu::RB_STENCILREFMASK] }.WriteMask();
        hud.primitive = call.primitive;
        hud.pixelShader = call.pixelHash;
        hud.scissorWidth = scissor.extent.width;
        hud.scissorHeight = scissor.extent.height;
        hud.colourMask = (r[gpu::RB_COLOR_MASK] & 0xFFFF) != 0;
        hud.viewportTransform = viewportControl.XScale() && viewportControl.YScale();
        hud.clearRectangle = clearRectangles || stencilClearRectangle;
        const hudfit::Kind kind = hudfit::Classify(hud);
        if (kind != hudfit::Kind::None)
        {
            const hudfit::Correction& correction = HudFitCorrection();
            const hudfit::RectF scaled = hudfit::ScaleViewport(
                { viewport.x, viewport.y, viewport.width, viewport.height }, correction);
            const hudfit::RectI clipped = hudfit::ScaleScissor(
                { scissor.offset.x, scissor.offset.y, scissor.extent.width, scissor.extent.height },
                correction, colourTarget->width, colourTarget->height);
            if (clipped.width && clipped.height)
            {
                viewport.x = scaled.x;
                viewport.y = scaled.y;
                viewport.width = scaled.width;
                viewport.height = scaled.height;
                scissor.offset = { clipped.x, clipped.y };
                scissor.extent = { clipped.width, clipped.height };
                g_hudCorrected[kind == hudfit::Kind::Sprite ? 0 :
                               kind == hudfit::Kind::Panel ? 1 : 2]++;
                // Window coordinates: the viewport reset below would undo
                // the correction, so it is applied to the window-to-clip
                // transform there instead (hud_fit.h).
                hudWindowCorrection = !viewportControl.XScale() && !viewportControl.YScale();
            }
        }
        if (kind == hudfit::Kind::None &&
            hudfit::RejectReason(hud) != hudfit::Reject::Unknown &&
            hudfit::RejectReason(hud) != hudfit::Reject::None)
            g_hudRefused[size_t(hudfit::RejectReason(hud))]++;
        else if (kind == hudfit::Kind::None && g_hudArmed && hud.colourMask && !hud.depthWrite &&
                 colourTarget->width >= 1152 && colourTarget->height >= 600)
        {
            g_hudUnclassified++;
            if (g_hudUnclassifiedShaders.size() < 64 ||
                g_hudUnclassifiedShaders.count(call.pixelHash))
                g_hudUnclassifiedShaders[call.pixelHash]++;
        }
        if (!g_hudArmed && call.pixelHash == hudfit::kUiSpritePixelShader)
            g_hudUnarmedSprites++;
    }

    State::Bound& bound = g.bound;
    DrawOp op;
    op.layout = static_cast<VkPipelineLayout>(vk::pipeline::Layout());

    // Window coordinates to clip space, which the translated vertex epilogue
    // applies from these four floats. The identity for every ordinary draw.
    //
    // When PA_CL_VTE_CNTL switches the X and Y scale terms off, the program has
    // emitted window coordinates itself and the hardware writes them through
    // unchanged. Vulkan clips against w first, so a vertex at window x = 960 with
    // w = 1 would be thrown out and the primitive with it -- which is how MW2's
    // EDRAM clears came to clear nothing.
    //
    // x is normalised by the pitch the *title* named rather than by the surface
    // this draw may have been redirected to, so the wide half of a clear pair --
    // half the pitch at twice the sample count -- still lands over the EDRAM it
    // names. y and the viewport share the target's height, which makes y an
    // identity.
    {
        float ndc[4] = { 1.0f, 1.0f, 0.0f, 0.0f };
        if (!viewportControl.XScale() && !viewportControl.YScale() &&
            g.currentWidth && g.currentHeight)
        {
            ndc[0] = 2.0f / float(surface.Pitch());
            // A 4x rectangle drawn into the 1x surface: its rows are sample pairs.
            const float rows = (surface.MsaaSamples() == 2 && useSamples < 2) ? 2.0f : 1.0f;
            ndc[1] = 2.0f * rows / float(g.currentHeight);
            ndc[2] = -1.0f;
            ndc[3] = -1.0f;
            // D3D9 puts a pixel's centre on the integer coordinate (see ViewportOf), and a window
            // coordinate here is a pixel's own: the crowd atlas is cleared with a rectangle from
            // 79.5 to 127.5, which should include the pixel centred on 127 but ended exactly on
            // the centre of column 127 as Vulkan has it (127.5, an edge a pixel is not covered
            // past), so the atlas's last column and row stayed transparent black. The billboards
            // sampled it at their quads' edges and drew a black line there: the bars in the stands.
            if (!(r[gpu::PA_SU_VTX_CNTL] & 1))
            {
                ndc[2] += 0.5f * ndc[0];
                ndc[3] += 0.5f * ndc[1];
            }
            if (hudWindowCorrection)
            {
                const hudfit::Correction& correction = HudFitCorrection();
                const hudfit::WindowTransform x = hudfit::ScaleWindowTransform(
                    { ndc[0], ndc[2] }, hudfit::kCentreX, correction.scaleX);
                const hudfit::WindowTransform y = hudfit::ScaleWindowTransform(
                    { ndc[1], ndc[3] }, hudfit::kCentreY, correction.scaleY);
                ndc[0] = x.scale; ndc[2] = x.offset;
                ndc[1] = y.scale; ndc[3] = y.offset;
            }
            viewport.x = 0.0f;
            viewport.y = 0.0f;
            viewport.width = float(g.currentWidth);
            viewport.height = float(g.currentHeight);
        }
        if (!bound.ndcValid || std::memcmp(bound.ndc, ndc, sizeof ndc))
        {
            op.set |= DrawOp::kNdc;
            std::memcpy(op.ndc, ndc, sizeof ndc);
            std::memcpy(bound.ndc, ndc, sizeof ndc);
            bound.ndcValid = true;
        }
    }

    if (Timing())
        g.stateNanoseconds += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - stateFrom).count());

    Stopwatch record(g.recordNanoseconds);
    if (bound.pipeline != built)
    {
        op.set |= DrawOp::kPipeline;
        op.pipeline = built;
        bound.pipeline = built;
    }

    // The title's pixels up to here, the images' from here.
    const float hostScale = float(g.scale) * g.currentScale;
    viewport.x *= hostScale;
    viewport.y *= hostScale;
    viewport.width *= hostScale;
    viewport.height *= hostScale;
    scissor = { Scaled(scissor.offset, g.currentScale), Scaled(scissor.extent, g.currentScale) };
    if (g.currentWidth && g.currentHeight)
    {
        scissor.offset.x = std::max(0, scissor.offset.x);
        scissor.offset.y = std::max(0, scissor.offset.y);
        const int32_t maxX = int32_t(HostOf(clipWidth, g.currentScale));
        const int32_t maxY = int32_t(HostOf(clipHeight, g.currentScale));
        if (scissor.offset.x >= maxX || scissor.offset.y >= maxY)
        {
            scissor.offset = { 0, 0 };
            scissor.extent = { 0, 0 };
        }
        else
        {
            scissor.extent.width = std::min(scissor.extent.width, uint32_t(maxX - scissor.offset.x));
            scissor.extent.height = std::min(scissor.extent.height, uint32_t(maxY - scissor.offset.y));
        }
    }

    // Which slots read a resolve's copy drawn at another size than the title
    // gave it, by how much, and how much smaller this pass is drawn: texture
    // sizes and the pixel position the shader sees are the title's.
    {
        const float factors[2] = { dynscale::CopyGuestFactor(float(g.scale), copyScale),
                                   1.0f / hostScale };
        if (!bound.scaledValid || bound.scaled != scaledSlots ||
            std::memcmp(bound.scaledFactors, factors, sizeof factors))
        {
            op.set |= DrawOp::kScaled;
            op.scaled = scaledSlots;
            std::memcpy(op.scaledFactors, factors, sizeof factors);
            bound.scaled = scaledSlots;
            std::memcpy(bound.scaledFactors, factors, sizeof factors);
            bound.scaledValid = true;
        }
    }

    if (!bound.viewportValid || std::memcmp(&bound.viewport, &viewport, sizeof viewport))
    {
        op.set |= DrawOp::kViewport;
        op.viewport = viewport;
        bound.viewport = viewport;
        bound.viewportValid = true;
    }

    if (!bound.scissorValid || std::memcmp(&bound.scissor, &scissor, sizeof scissor))
    {
        op.set |= DrawOp::kScissor;
        op.scissor = scissor;
        bound.scissor = scissor;
        bound.scissorValid = true;
    }

    // The guest's polygon offset is Direct3D 9's: an absolute depth offset.
    // Vulkan's constant factor counts steps of the smallest resolvable depth
    // difference instead, so the offset is converted as Xenia does it -- for a
    // float24 guest, in float24 steps (2^21 in the [0.5, 1) range) of 8
    // float32 steps each -- and the slope from 1/16 pixel units to pixels.
    {
        const gpu::ModeCntl mode{ modeCntl };
        // Triangles, fans, strips, quads and polygons; not points, lines or
        // rectangles.
        const bool polygonal = call.primitive < 16 && ((0xE0F0u >> call.primitive) & 1);
        float scale = 0.0f, offset = 0.0f;
        auto asFloat = [&](uint32_t reg) { return std::bit_cast<float>(r[reg]); };
        if (polygonal)
        {
            // Front first: it is the face that is drawn, bar shadow volumes.
            if (mode.PolyOffsetFront() && !mode.CullFront())
            {
                scale = asFloat(gpu::PA_SU_POLY_OFFSET_FRONT_SCALE);
                offset = asFloat(gpu::PA_SU_POLY_OFFSET_FRONT_OFFSET);
                if (scale)
                {
                    // To the nearest order of magnitude, as Xenia does.
                    const double order = std::pow(10.0, std::floor(std::log10(std::fabs(scale))));
                    scale = float(std::round(scale / order) * order);
                }
            }
            if (mode.PolyOffsetBack() && !mode.CullBack() && !scale && !offset)
            {
                scale = asFloat(gpu::PA_SU_POLY_OFFSET_BACK_SCALE);
                offset = asFloat(gpu::PA_SU_POLY_OFFSET_BACK_OFFSET);
            }
        }
        else if (mode.PolyOffsetPara())
        {
            scale = asFloat(gpu::PA_SU_POLY_OFFSET_FRONT_SCALE);
            offset = asFloat(gpu::PA_SU_POLY_OFFSET_FRONT_OFFSET);
        }
        const float bias[2] = {
            offset * (depthInfo.Format() ? float(1u << 24) : float((1u << 24) - 1)),
            // A slope is depth per pixel, and the images' pixels are smaller
            // than the title's.
            scale * (1.0f / 16.0f) * float(g.scale) * g.currentScale,
        };
        if (!bound.depthBiasValid || std::memcmp(bound.depthBias, bias, sizeof bias))
        {
            op.set |= DrawOp::kDepthBias;
            std::memcpy(op.depthBias, bias, sizeof bias);
            std::memcpy(bound.depthBias, bias, sizeof bias);
            bound.depthBiasValid = true;
        }
    }

    // Culling and winding, and the depth and stencil tests: dynamic state, so
    // one pipeline serves every combination the title draws a pair of shaders
    // with, and a shader compiled on its own fits them all. Compared as the
    // derived state, not the raw registers: PA_SU_SC_MODE_CNTL and
    // RB_DEPTHCONTROL carry bits (polygon offset, the alpha test's neighbours)
    // that change neither, and re-emitting the same state is driver work for
    // nothing (pass_trim.h).
    if (!vk::pipeline::StaticStates())
    {
        VkCullModeFlags cullMode = 0;
        VkFrontFace frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        FacesFor(modeCntl, cullMode, frontFace);
        if (!bound.facesValid || bound.cullMode != cullMode || bound.frontFace != frontFace)
        {
            op.set |= DrawOp::kFaces;
            op.cullMode = cullMode;
            op.frontFace = frontFace;
            bound.cullMode = cullMode;
            bound.frontFace = frontFace;
            bound.facesValid = true;
        }
        else if (bound.prevModeCntl != modeCntl) g.stateEmitsSkipped++;
        bound.prevModeCntl = modeCntl;
        const DepthTests tests = DepthTestsFor(depthControl);
        const auto sameFace = [](const VkStencilOpState& a, const VkStencilOpState& b) {
            return a.failOp == b.failOp && a.passOp == b.passOp &&
                   a.depthFailOp == b.depthFailOp && a.compareOp == b.compareOp;
        };
        if (!bound.depthTestsValid || bound.depthTests.depthTest != tests.depthTest ||
            bound.depthTests.depthWrite != tests.depthWrite ||
            bound.depthTests.stencilTest != tests.stencilTest ||
            bound.depthTests.depthCompare != tests.depthCompare ||
            !sameFace(bound.depthTests.front, tests.front) ||
            !sameFace(bound.depthTests.back, tests.back))
        {
            op.set |= DrawOp::kDepthTests;
            op.depthTests = tests;
            bound.depthTests = tests;
            bound.depthTestsValid = true;
        }
        else if (bound.prevDepthControl != depthControl) g.stateEmitsSkipped++;
        bound.prevDepthControl = depthControl;
    }

    // The stencil reference and masks, emitted only for a draw that tests
    // stencil: a draw that does not cannot read them, and the last emitted
    // values stay the comparison for the next draw that does, so nothing is
    // left stale when the test comes back (pass_trim.h). In static-states
    // mode the test itself is the pipeline's, read from the same register.
    {
        const uint32_t front = r[gpu::RB_STENCILREFMASK];
        const uint32_t stencil[2] = { front, depthState.BackfaceEnable()
                                                 ? r[gpu::RB_STENCILREFMASK_BF] : front };
        if (vk::passtrim::StencilEmitNeeded(depthState.StencilEnable(), bound.stencilValid,
                                            bound.stencil, stencil))
        {
            op.set |= DrawOp::kStencil;
            std::memcpy(op.stencil, stencil, sizeof stencil);
            std::memcpy(bound.stencil, stencil, sizeof stencil);
            bound.stencilValid = true;
        }
        else if (!depthState.StencilEnable() &&
                 (!bound.stencilValid || std::memcmp(bound.stencil, stencil, sizeof stencil)))
            g.stencilEmitsSkipped++;
    }

    // In binding order, which is the order the dynamic offsets are read in.
    const uint32_t dynamic[bindings::kConstantBlocks] = {
        constants.vertexFloats, constants.fetch, constants.booleans, constants.loops,
        constants.pixelFloats };
    if (!bound.dynamicValid || std::memcmp(bound.dynamic, dynamic, sizeof dynamic))
    {
        op.set |= DrawOp::kConstants;
        op.constantSet = g.constantSet;
        std::memcpy(op.dynamic, dynamic, sizeof dynamic);
        std::memcpy(bound.dynamic, dynamic, sizeof dynamic);
        bound.dynamicValid = true;
    }

    if (bound.textureSet != textureSet)
    {
        op.set |= DrawOp::kTextures;
        op.textureSet = textureSet;
        bound.textureSet = textureSet;
    }
    // The table is the same set every draw; what changes is which entries
    // the slots read, pushed like the other register state.
    if (vk::pipeline::FullBindless() &&
        (!bound.textureIndicesValid ||
         std::memcmp(bound.textureIndices, textureIndices, sizeof textureIndices)))
    {
        op.set |= DrawOp::kTextureIndices;
        std::memcpy(op.textureIndices, textureIndices, sizeof textureIndices);
        std::memcpy(bound.textureIndices, textureIndices, sizeof textureIndices);
        bound.textureIndicesValid = true;
    }
    // Set 2 is bound once in BeginFrame; it is the same for every draw.

    // The alpha test. Vulkan has no fixed-function form, so the translated pixel
    // shader does the comparison and these are what it compares with; `always`
    // when the title has the test off, which the shader's mask makes free.
    //
    // Also `always` in depth-only mode, where the console does not run the pixel
    // shader at all (Xenia's reading too), so nothing it computes can discard.
    // The sun shadow casters depend on it: their technique has no pixel shader,
    // for which D3D9 loads nothing, and the draws run under whatever shader the
    // command stream loaded last.
    {
        const bool pixelShaderRuns = edramMode != gpu::EdramMode::DepthOnly;
        const gpu::ColorControl control{ r[gpu::RB_COLORCONTROL] };
        // Two to the power of the target's exponent bias, built by moving the
        // exponent of 1.0f rather than by calling powf on the draw path.
        const int32_t bias = std::clamp(colour.ExpBias(), -31, 31);
        const float scale = std::bit_cast<float>(uint32_t(0x3F800000) + (bias << 23));
        const bool gammaTarget = colour.Format() == 1;
        struct { uint32_t function; float reference; float scale; uint32_t gamma; } test{
            (control.AlphaTest() && pixelShaderRuns) ? control.AlphaFunc() : 7u,
            std::bit_cast<float>(r[gpu::RB_ALPHA_REF]),
            scale,
            // Bit 0: the target is 8_8_8_8_GAMMA. Bits 8-15: the param gen
            // register plus one (SQ_PROGRAM_CNTL bit 18, SQ_CONTEXT_MISC 8-15).
            (gammaTarget ? 1u : 0u) |
                (((r[gpu::SQ_PROGRAM_CNTL] >> 18) & 1)
                     ? ((((r[gpu::SQ_PROGRAM_CNTL + 1] >> 8) & 0xFF) + 1) & 0xFF) << 8 : 0u) };
        static_assert(sizeof test == sizeof g.bound.push);
        if (!bound.pushValid || std::memcmp(bound.push, &test, sizeof test))
        {
            op.set |= DrawOp::kAlphaTest;
            std::memcpy(op.push, &test, sizeof test);
            std::memcpy(bound.push, &test, sizeof test);
            bound.pushValid = true;
        }
    }

    if (call.indexed || rectangles || quads)
    {
        // The whole arena is bound once per index size and each draw names
        // where its indices start: a new binding every draw made the driver
        // emit it again every draw. The arena allocator's alignment keeps
        // every offset a whole number of indices.
        const bool wide = quads ? quadsWide : call.indexed && call.index32;
        const int indexType = wide ? int(VK_INDEX_TYPE_UINT32) : int(VK_INDEX_TYPE_UINT16);
        if (bound.indexBuffer != g.arena || bound.indexOffset != 0 ||
            bound.indexType != indexType)
        {
            op.set |= DrawOp::kIndexBuffer;
            op.indexBuffer = g.arena;
            op.indexType = VkIndexType(indexType);
            bound.indexBuffer = g.arena;
            bound.indexOffset = 0;
            bound.indexType = indexType;
        }
        op.set |= DrawOp::kIndexed;
        op.count = rectangles ? rectangles * 6 : quads ? quads * 6 : call.indexCount;
        op.firstIndex = indexOffset / (wide ? 4 : 2);
    }
    else op.count = call.indexCount;
    op.vertexOffset = int32_t(vertexBias);
    gpu::detail::SetCurrentDrawStage("Draw_Record");
    Record(op);
    colourTarget->draws++;
    // The depth target too, so a dump can tell a depth buffer some pass is
    // testing against from one no pass has ever bound.
    depthTarget->draws++;
    if (edramMode == gpu::EdramMode::ColorDepth && key.colourMask &&
        !colourTarget->colourDrawsThisFrame++)
        colourTarget->framesWithColour++;
    g.drawsRecorded++;
    g.segmentDraws = true;
    gpu::detail::SetCurrentDrawStage("idle");
}

#endif  // PES17_HAVE_VULKAN
