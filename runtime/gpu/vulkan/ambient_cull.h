#pragma once
// Ambient culling (the Testing tab's switch, PES17_TESTING_AMBIENT_CULL,
// off by default): drop the stadium dressing that costs a low-end phone
// real frame time and adds nothing to the match -- cameramen, touchline
// staff, advertising boards, flags. Stage A is census only: the verified
// fingerprint table below is EMPTY, so nothing is culled; with the switch
// on, the renderer counts candidate draws by (vertex shader, pixel
// shader, index count) and logs the top tuples every 600 swaps, which is
// the evidence a fingerprint entry is admitted on. An entry is added only
// after a device run has shown that exact tuple is that object and
// nothing else -- never from a guess at a shader's purpose, because the
// same shaders draw the players.
//
// Classification is exact-tuple only, behind guards that no entry can
// override: the ball, the interface sprite shader and the crowd shaders
// are denylisted outright, rectangle/quad lists (primitives 8 and 13 --
// clears and sprite batches) and non-triangle draws never classify, and
// neither does a draw into a small target (a kit or atlas composition is
// not the stadium however it is drawn). A per-frame budget caps what may
// be culled, so a wrong entry degrades to a bounded loss and a counter in
// the log, not a missing team. Pure predicates and arithmetic, kept out
// of the renderer so tests/ can table them without a GPU.
#include <array>
#include <cstdint>
#include <span>

namespace vk::ambientcull
{
    enum class Category { None, Cameraman, Staff, Bill, Flag };

    inline const char* CategoryName(Category category)
    {
        switch (category)
        {
        case Category::Cameraman: return "cameraman";
        case Category::Staff:     return "staff";
        case Category::Bill:      return "bill";
        case Category::Flag:      return "flag";
        default:                  return "none";
        }
    }

    // One verified object: the exact draw that is it, in every pass it is
    // drawn in (a colour-pass tuple and its depth/shadow twin are two
    // entries). `indexed` is part of the tuple: an auto draw's count is a
    // vertex count, and the same number means a different mesh.
    struct Fingerprint
    {
        uint64_t vertexShader = 0;
        uint64_t pixelShader = 0;
        uint32_t indexCount = 0;
        bool indexed = true;
        Category category = Category::None;
    };

    // Stage A: empty on purpose. Entries land here one device-proven
    // tuple at a time, with the run that proved them noted beside each.
    inline constexpr std::array<Fingerprint, 0> kVerified{};

    // What classification is allowed to look at: the draw's shaders, its
    // shape and its target, nothing the shaders compute.
    struct Draw
    {
        uint64_t vertexShader = 0;
        uint64_t pixelShader = 0;
        uint32_t indexCount = 0;
        uint32_t primitive = 0;          // 4/5/6 triangles, 8 rectangles, 13 quads
        bool indexed = false;
        uint32_t targetWidth = 0, targetHeight = 0;
        bool colourWrite = false;        // any colour channel unmasked
        bool depthWrite = false;
    };

    // The scene is 1280x720 and its shadow pass is frame-sized too; a
    // target under this in either dimension is a composition (kit, atlas,
    // portrait), where the same tuple is a different picture.
    inline constexpr uint32_t kMinTargetWidth = 640;
    inline constexpr uint32_t kMinTargetHeight = 360;

    // The census window: staff-sized meshes. Below it is sprite and
    // particle work, above it the pitch and the stands; either would
    // flood the census map with tuples nobody will ever admit. The
    // window gates the census only -- a verified entry pins its own
    // count exactly, however small.
    inline constexpr uint32_t kMinCandidateIndices = 48;
    inline constexpr uint32_t kMaxCandidateIndices = 49152;

    // Never culled, whatever the table says. The ball by its known tuple
    // (4020 indices; colour and depth/shadow vertex shaders, as
    // renderer_draw.cpp's ball scale names them), the interface sprite
    // shader (hud_fit.h), and the crowd shaders by the same prefixes
    // IsCrowdShader matches, plus the composite's exact hash.
    inline bool Denylisted(const Draw& draw)
    {
        if (draw.indexCount == 4020 &&
            (draw.vertexShader == 0x5867DE0B52B6EFCEull ||
             draw.vertexShader == 0xEA544757ADDA275Aull))
            return true;
        const uint64_t ps = draw.pixelShader;
        return ps == 0xB401ACD7DE3D19F7ull || ps == 0xD0C7E9595FC160B9ull ||
               (ps >> 40) == 0xB4BBEAull || (ps >> 40) == 0x70F64Aull ||
               (ps >> 40) == 0x4934ECull || (ps >> 32) == 0xAB28D67Aull;
    }

    // The guards no fingerprint overrides.
    inline bool Eligible(const Draw& draw)
    {
        if (draw.primitive != 4 && draw.primitive != 5 && draw.primitive != 6)
            return false;   // 8/13 included: clears and sprite batches
        if (draw.targetWidth < kMinTargetWidth ||
            draw.targetHeight < kMinTargetHeight)
            return false;
        if (!draw.colourWrite && !draw.depthWrite) return false;
        return !Denylisted(draw);
    }

    // Worth counting in the census: eligible, and staff-plausible size.
    inline bool IsCandidate(const Draw& draw)
    {
        return Eligible(draw) &&
               draw.indexCount >= kMinCandidateIndices &&
               draw.indexCount <= kMaxCandidateIndices;
    }

    inline Category ClassifyIn(const Draw& draw,
                               std::span<const Fingerprint> table)
    {
        if (!Eligible(draw)) return Category::None;
        for (const Fingerprint& entry : table)
            if (entry.category != Category::None &&
                entry.vertexShader == draw.vertexShader &&
                entry.pixelShader == draw.pixelShader &&
                entry.indexCount == draw.indexCount &&
                entry.indexed == draw.indexed)
                return entry.category;
        return Category::None;
    }

    inline Category Classify(const Draw& draw)
    {
        return ClassifyIn(draw, kVerified);
    }

    // The per-frame sanity cap. A frame may lose only so many draws and
    // indices to culling; past that, draws go through and the refusal is
    // counted, so a fingerprint that turns out to name half the stadium
    // shows up as cap hits in the log instead of a hollow match.
    inline constexpr uint32_t kMaxCulledDrawsPerFrame = 64;
    inline constexpr uint32_t kMaxCulledIndicesPerFrame = 262144;

    struct FrameBudget
    {
        uint32_t draws = 0;
        uint32_t indices = 0;

        bool TryCull(uint32_t indexCount)
        {
            if (draws >= kMaxCulledDrawsPerFrame ||
                indices + indexCount > kMaxCulledIndicesPerFrame)
                return false;
            draws++;
            indices += indexCount;
            return true;
        }
        void Reset() { draws = indices = 0; }
    };
}

namespace vk::renderer::detail
{
    // States the ambient-cull switch and the table size at boot
    // (renderer_draw.cpp). Declared here so the boot log can call it
    // beside LogCrowdMode/LogHudFitMode without a renderer_state.h edit
    // in this change; the call site is the integrator's to add.
    void LogAmbientCullMode();
}
