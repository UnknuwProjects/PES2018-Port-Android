// Primitive restart (runtime/gpu/vulkan/primitive_restart.h): the
// enable bit and the topologies it may cut, the guest reset value
// rewritten to Vulkan's all-ones, and a strip assembly simulation --
// two players' strips joined by a restart index draw as two strips
// with the guard, and as one strip through a garbage vertex (the
// long black triangles) without it.
#include "gpu/vulkan/primitive_restart.h"

#include <cstdio>
#include <string>
#include <vector>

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

    using namespace vk::renderer::detail::restart;

    constexpr uint32_t kRestartBit = 1u << 21;

    // Triangles a strip assembly makes of an index list, honouring
    // Vulkan's restart value only when the pipeline enables it.
    std::vector<std::vector<uint32_t>> Assemble(const std::vector<uint32_t>& indices,
                                                bool restartEnabled)
    {
        std::vector<std::vector<uint32_t>> triangles;
        std::vector<uint32_t> strip;
        for (uint32_t index : indices)
        {
            if (restartEnabled && index == 0xFFFFu)
            {
                strip.clear();
                continue;
            }
            strip.push_back(index);
            if (strip.size() >= 3)
            {
                const size_t n = strip.size();
                triangles.push_back({ strip[n - 3], strip[n - 2], strip[n - 1] });
            }
        }
        return triangles;
    }
}

int main()
{
    // The enable: bit 21, and only on a primitive a restart can cut.
    Check(Enabled(kRestartBit, 6), "triangle strip with the bit restarts");
    Check(Enabled(kRestartBit, 5), "triangle fan with the bit restarts");
    Check(Enabled(kRestartBit, 3), "line strip with the bit restarts");
    Check(Enabled(kRestartBit, 12), "line loop with the bit restarts");
    Check(!Enabled(0, 6), "strip without the bit does not restart");
    Check(!Enabled(kRestartBit, 4), "triangle list never restarts");
    Check(!Enabled(kRestartBit, 13), "quad list never restarts");
    Check(!Enabled(kRestartBit | (1u << 20), 4), "neighbour bits do not enable");

    // Vulkan topologies the enable may sit on (line strip, fan, strip).
    Check(TopologyCanRestart(2) && TopologyCanRestart(4) && TopologyCanRestart(5),
          "strip topologies may carry the enable");
    Check(!TopologyCanRestart(0) && !TopologyCanRestart(1) && !TopologyCanRestart(3),
          "list topologies may not");

    // The rewrite: the guest's reset value, whatever it is, becomes
    // Vulkan's; other indices pass through; off, nothing is a restart.
    bool isRestart = false;
    Check(Rewrite<uint16_t>(0xFFFF, 0xFFFF, true, isRestart) == 0xFFFF && isRestart,
          "16-bit reset at all-ones is a restart");
    Check(Rewrite<uint32_t>(0xFFFF, 0xFFFF, true, isRestart) == 0xFFFFFFFFu && isRestart,
          "32-bit indices with a 16-bit reset value are rewritten");
    Check(Rewrite<uint32_t>(7, 0xFFFF, true, isRestart) == 7 && !isRestart,
          "ordinary index passes through");
    Check(Rewrite<uint16_t>(0xFFFF, 0xFFFF, false, isRestart) == 0xFFFF && !isRestart,
          "restart off: vertex 65535 is a vertex");
    Check(Rewrite<uint32_t>(0x123456, 0xFF123456, true, isRestart) == 0xFFFFFFFFu &&
              isRestart,
          "reset value is the register's low 24 bits");

    // Two players, one strip each, cut by the restart index. The
    // vertex copy window ends at the highest real vertex (9), so a
    // restart fetched as a vertex reads past it.
    const std::vector<uint16_t> guest = { 0, 1, 2, 3, 0xFFFF, 6, 7, 8, 9 };
    std::vector<uint32_t> rewritten;
    uint32_t restarts = 0, highest = 0;
    for (uint16_t value : guest)
    {
        bool cut = false;
        const uint16_t out = Rewrite(value, 0xFFFF, true, cut);
        rewritten.push_back(out);
        if (cut) restarts++;
        else if (value > highest) highest = value;
    }
    Check(restarts == 1 && highest == 9, "one restart, window ends at the last vertex");

    const auto guarded = Assemble(rewritten, true);
    Check(guarded.size() == 4, "guarded: two strips of two triangles");
    bool clean = true;
    for (const auto& tri : guarded)
        for (uint32_t v : tri)
            if (v == 0xFFFFu) clean = false;
    Check(clean, "guarded: no triangle names the restart index");

    // The counterfactual, the shipped behaviour before the guard:
    // the same list assembled with restart disabled joins the strips
    // through vertex 65535 -- triangles spanning the screen.
    const auto unguarded = Assemble(rewritten, false);
    bool spiked = false;
    for (const auto& tri : unguarded)
        for (uint32_t v : tri)
            if (v == 0xFFFFu) spiked = true;
    Check(unguarded.size() > guarded.size() && spiked,
          "unguarded: strips join through the restart vertex");

    std::printf("primitive-restart: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
