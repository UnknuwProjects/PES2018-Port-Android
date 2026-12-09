// Ambient culling (runtime/gpu/vulkan/ambient_cull.h): exact-tuple
// classification behind guards no fingerprint overrides, the denylist
// (ball, interface sprite, crowd), the census window, and the per-frame
// cap. Stage A's verified table is empty, so classification is tabled
// against a fabricated table through ClassifyIn; the production table's
// entries are validated as they land (a real category, never a
// denylisted tuple, no duplicates), so admitting a device-proven entry
// does not break this test.
#include "gpu/vulkan/ambient_cull.h"

#include <array>
#include <cstdio>
#include <string>

namespace
{
    int g_checks = 0;
    int g_failures = 0;

    void Check(bool ok, const std::string& what)
    {
        g_checks++;
        if (!ok)
        {
            g_failures++;
            std::printf("FAIL: %s\n", what.c_str());
        }
    }

    using namespace vk::ambientcull;

    // A staff-plausible scene draw; each check bends one field of it.
    Draw Scene()
    {
        Draw draw;
        draw.vertexShader = 0x1111111111111111ull;
        draw.pixelShader = 0x2222222222222222ull;
        draw.indexCount = 3000;
        draw.primitive = 4;
        draw.indexed = true;
        draw.targetWidth = 1280;
        draw.targetHeight = 720;
        draw.colourWrite = true;
        draw.depthWrite = true;
        return draw;
    }

    Fingerprint EntryFor(const Draw& draw, Category category)
    {
        return { draw.vertexShader, draw.pixelShader, draw.indexCount,
                 draw.indexed, category };
    }

    void VerifiedTable()
    {
        // Whatever has been admitted so far -- nothing, in stage A --
        // every entry must name a real category, must not be a tuple
        // the denylist refuses outright, must classify as itself, and
        // must not repeat a tuple another entry already names.
        for (size_t i = 0; i < kVerified.size(); i++)
        {
            const Fingerprint& entry = kVerified[i];
            const std::string what = "verified entry " + std::to_string(i);
            Check(entry.category != Category::None, what + " has a category");
            Draw draw = Scene();
            draw.vertexShader = entry.vertexShader;
            draw.pixelShader = entry.pixelShader;
            draw.indexCount = entry.indexCount;
            draw.indexed = entry.indexed;
            Check(!Denylisted(draw), what + " is not denylisted");
            Check(Classify(draw) == entry.category, what + " classifies as itself");
            for (size_t j = i + 1; j < kVerified.size(); j++)
            {
                const Fingerprint& other = kVerified[j];
                Check(entry.vertexShader != other.vertexShader ||
                          entry.pixelShader != other.pixelShader ||
                          entry.indexCount != other.indexCount ||
                          entry.indexed != other.indexed,
                      what + " is not duplicated by entry " + std::to_string(j));
            }
        }
        if (kVerified.empty())
            Check(Classify(Scene()) == Category::None,
                  "empty table culls nothing");
        Check(IsCandidate(Scene()), "scene draw is a census candidate");
    }

    void ExactTuple()
    {
        const Draw scene = Scene();
        const std::array table{ EntryFor(scene, Category::Staff) };
        Check(ClassifyIn(scene, table) == Category::Staff, "exact tuple classifies");

        Draw bent = scene;
        bent.vertexShader ^= 1;
        Check(ClassifyIn(bent, table) == Category::None, "vertex shader must match");
        bent = scene;
        bent.pixelShader ^= 1;
        Check(ClassifyIn(bent, table) == Category::None, "pixel shader must match");
        bent = scene;
        bent.indexCount += 3;
        Check(ClassifyIn(bent, table) == Category::None, "index count must match");
        bent = scene;
        bent.indexed = false;
        Check(ClassifyIn(bent, table) == Category::None, "indexed must match");

        // Every category round-trips, and a None entry names nothing.
        for (const Category category :
             { Category::Cameraman, Category::Staff, Category::Bill, Category::Flag })
        {
            const std::array one{ EntryFor(scene, category) };
            Check(ClassifyIn(scene, one) == category,
                  std::string("category ") + CategoryName(category));
        }
        const std::array none{ EntryFor(scene, Category::None) };
        Check(ClassifyIn(scene, none) == Category::None, "None entry classifies nothing");
    }

    void Denylist()
    {
        // Even a table entry naming them exactly cannot cull these.
        const auto refused = [](Draw draw, const char* what) {
            const std::array table{ EntryFor(draw, Category::Staff) };
            Check(Denylisted(draw), std::string(what) + " is denylisted");
            Check(ClassifyIn(draw, table) == Category::None,
                  std::string(what) + " never classifies");
            Check(!IsCandidate(draw), std::string(what) + " is not a candidate");
        };
        Draw ball = Scene();
        ball.vertexShader = 0x5867DE0B52B6EFCEull;   // colour pass
        ball.indexCount = 3618;   // ball000 on this title's disc
        refused(ball, "ball colour tuple");
        ball.vertexShader = 0xEA544757ADDA275Aull;    // depth/shadow pass
        refused(ball, "ball depth tuple");
        Draw hud = Scene();
        hud.pixelShader = 0xB401ACD7DE3D19F7ull;
        refused(hud, "interface sprite shader");
        for (const uint64_t ps : { 0xB4BBEAC4E75DDB31ull, 0x70F64A42C2C649AAull,
                                   0x4934EC0000000000ull, 0xAB28D67A00000000ull,
                                   0xD0C7E9595FC160B9ull })
        {
            Draw crowd = Scene();
            crowd.pixelShader = ps;
            refused(crowd, "crowd shader");
        }
        // The ball's vertex shader at another count is another mesh: the
        // denylist is the tuple, not the shader.
        Draw other = Scene();
        other.vertexShader = 0x5867DE0B52B6EFCEull;
        other.indexCount = 3000;
        Check(!Denylisted(other), "ball shader at another count is not the ball");
        // The one near miss a device match produced: the depth shader at
        // 2880 indices. No ball model on the disc has that count, so it
        // must not classify as the ball (ball_draw.h).
        other.vertexShader = 0xEA544757ADDA275Aull;
        other.indexCount = 2880;
        Check(!vk::balldraw::IsBallIndexCount(2880), "2880 is no ball model");
        Check(!vk::balldraw::IsBallDraw(other.vertexShader, 2880),
              "2880 depth draw is not the ball");
        Check(vk::balldraw::IsBallIndexCount(3618), "ball000 count is a ball model");
        Check(!Denylisted(other), "2880 depth draw is not denylisted as the ball");
    }

    void Guards()
    {
        const auto refused = [](Draw draw, const char* what) {
            const std::array table{ EntryFor(draw, Category::Cameraman) };
            Check(ClassifyIn(draw, table) == Category::None, what);
            Check(!IsCandidate(draw), std::string(what) + " (candidate)");
        };
        Draw draw = Scene();
        draw.primitive = 8;
        refused(draw, "rectangle list never classifies");
        draw = Scene();
        draw.primitive = 13;
        refused(draw, "quad list never classifies");
        draw = Scene();
        draw.primitive = 1;
        refused(draw, "points never classify");
        draw = Scene();
        draw.primitive = 2;
        refused(draw, "lines never classify");
        for (const uint32_t primitive : { 4u, 5u, 6u })
        {
            draw = Scene();
            draw.primitive = primitive;
            const std::array table{ EntryFor(draw, Category::Flag) };
            Check(ClassifyIn(draw, table) == Category::Flag,
                  "triangle primitive " + std::to_string(primitive) + " classifies");
        }
        // Small targets: a composition, not the stadium.
        draw = Scene();
        draw.targetWidth = kMinTargetWidth - 1;
        refused(draw, "narrow target never classifies");
        draw = Scene();
        draw.targetHeight = kMinTargetHeight - 1;
        refused(draw, "short target never classifies");
        draw = Scene();
        draw.targetWidth = kMinTargetWidth;
        draw.targetHeight = kMinTargetHeight;
        Check(IsCandidate(draw), "minimum target is a candidate");
        // Writing neither colour nor depth is nothing to cull; the
        // depth-only shadow twin is a candidate like the colour pass.
        draw = Scene();
        draw.colourWrite = draw.depthWrite = false;
        refused(draw, "draw writing nothing never classifies");
        draw = Scene();
        draw.colourWrite = false;
        Check(IsCandidate(draw), "depth-only draw is a candidate");
    }

    void CensusWindow()
    {
        Draw draw = Scene();
        draw.indexCount = kMinCandidateIndices - 1;
        Check(!IsCandidate(draw), "below the census window");
        draw.indexCount = kMinCandidateIndices;
        Check(IsCandidate(draw), "window floor is a candidate");
        draw.indexCount = kMaxCandidateIndices;
        Check(IsCandidate(draw), "window ceiling is a candidate");
        draw.indexCount = kMaxCandidateIndices + 1;
        Check(!IsCandidate(draw), "above the census window");
        // The window gates the census only: a verified small mesh (a
        // flag) still classifies by its exact tuple.
        draw = Scene();
        draw.indexCount = 36;
        const std::array table{ EntryFor(draw, Category::Flag) };
        Check(ClassifyIn(draw, table) == Category::Flag,
              "verified small tuple classifies outside the census window");
    }

    void FrameCap()
    {
        FrameBudget budget;
        for (uint32_t i = 0; i < kMaxCulledDrawsPerFrame; i++)
            Check(budget.TryCull(3), "draws under the cap cull");
        Check(!budget.TryCull(3), "draw cap refuses");
        Check(budget.draws == kMaxCulledDrawsPerFrame,
              "refusal does not spend the budget");
        budget.Reset();
        Check(budget.draws == 0 && budget.indices == 0, "reset clears the budget");
        Check(budget.TryCull(kMaxCulledIndicesPerFrame), "index cap admits exactly");
        Check(!budget.TryCull(3), "index cap refuses past the ceiling");
        budget.Reset();
        Check(!budget.TryCull(kMaxCulledIndicesPerFrame + 3),
              "one draw over the index cap is refused whole");
        Check(budget.draws == 0, "whole refusal spends nothing");
    }
}

int main()
{
    VerifiedTable();
    ExactTuple();
    Denylist();
    Guards();
    CensusWindow();
    FrameCap();
    std::printf("ambient-cull: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
