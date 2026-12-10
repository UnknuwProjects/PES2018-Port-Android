#pragma once
#include <cstdint>

// Primitive restart, the console's way: PA_SU_SC_MODE_CNTL bit 21
// (MULTI_PRIM_IB_ENA) turns it on, and VGT_MULTI_PRIM_IB_RESET_INDX
// names the index that cuts the strip -- a 24-bit value, not
// necessarily the all-ones Vulkan insists on. A draw that leaves it
// on and is handed to Vulkan without it fetches the restart index
// as a vertex: past the copied window, into whatever the arena
// holds, and the strip joins its players to that point in long
// black triangles. So the pipeline carries the enable, and the
// index copy rewrites the guest's reset value to Vulkan's.
namespace vk::renderer::detail::restart
{
    // Guest primitive types a restart can cut: line strip, triangle
    // fan, triangle strip, and the line loop drawn as a strip.
    inline bool PrimitiveCanRestart(uint32_t primitive)
    {
        return primitive == 3 || primitive == 5 || primitive == 6 || primitive == 12;
    }

    // VkPrimitiveTopology values a restart may be enabled on: line
    // strip, triangle fan, triangle strip. Vulkan forbids the
    // enable on the list topologies.
    inline bool TopologyCanRestart(uint32_t topology)
    {
        return topology == 2 || topology == 4 || topology == 5;
    }

    inline bool Enabled(uint32_t modeCntl, uint32_t primitive)
    {
        return PrimitiveCanRestart(primitive) && ((modeCntl >> 21) & 1u);
    }

    // The same, from the Vulkan topology a recorded pipeline carries
    // instead of the guest primitive: every topology that can restart
    // came from a primitive that can.
    inline bool EnabledForTopology(uint32_t modeCntl, uint32_t topology)
    {
        return TopologyCanRestart(topology) && ((modeCntl >> 21) & 1u);
    }

    // One index on its way into the arena. With restart on, the
    // guest's reset value becomes Vulkan's all-ones and is not a
    // vertex; off, every value is a vertex, the all-ones included
    // -- a mesh may name vertex 65535 for real.
    template <typename T>
    inline T Rewrite(T value, uint32_t resetIndex, bool enabled, bool& isRestart)
    {
        isRestart = enabled && uint32_t(value) == (resetIndex & 0xFFFFFFu);
        return isRestart ? T(~T(0)) : value;
    }
}
