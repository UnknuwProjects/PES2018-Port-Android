#pragma once
// Which slots of a reused texture set must be written before it is bound
// again. Declared slots always; stale slots (last written with a real
// texture, since evicted maybe) go back to the fallback unless partially
// bound bindings let an undeclared slot stay invalid. A set never filled
// gets every slot once on that path. `written`/`stale` are the masks a
// pooled set carries.
#include <cstdint>

namespace vk::descriptors
{
    struct WritePlan
    {
        uint32_t write = 0;    // slots to write before binding
        uint32_t written = 0;  // the set's written mask once those writes land
    };

    inline WritePlan PlanWrites(uint32_t declared, uint32_t written, uint32_t stale,
                                bool partiallyBound)
    {
        WritePlan plan;
        if (partiallyBound)
            plan.write = declared;
        else if (written != ~0u)
            plan.write = ~0u;  // never filled: every slot needs a descriptor
        else
            plan.write = declared | stale;
        plan.written = written | plan.write;
        return plan;
    }

    // Stale after the plan lands. A slot the plan skipped keeps its old
    // descriptor; partially bound allows that while nothing declares it,
    // and declaring it again puts it back in the plan.
    inline uint32_t NextStale(uint32_t stale, const WritePlan& plan, uint32_t declared,
                              uint32_t real)
    {
        return (stale & ~plan.write) | (declared & real);
    }
}
