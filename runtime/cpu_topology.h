#pragma once
// Which cores are which, from each core's top clock. Pure arithmetic over
// the frequencies the caller read, so the classification is checked on the
// host (tests/cpu_topology_test.cpp) without a phone: a 4+4 part, a 2+6, a
// part whose cores all clock the same, and one whose clocks could not be
// read at all.
//
// The masks keep the placement the port already runs with. The fastest
// cores (within 5% of the top clock) are the prime mask, the main thread's.
// Cores at 75% of the top clock or better are the performance mask, the
// guest threads' and the command recorder's. The rest are the worker mask,
// for background compiling and warming. On a two-cluster part that puts the
// little cluster in the performance mask when it clocks within three
// quarters of the big one, and the worker mask falls back to it; on a
// 1+3+4 part the three masks are the three clusters.
//
// Nothing here guesses. A core whose clock could not be read, a core count
// the masks cannot hold, or a part whose cores all clock alike leaves every
// mask empty and says why, and the caller pins nothing: a guessed mask can
// put the main thread on a little core, which is worse than leaving the
// scheduler to it.
#include <cstdint>
#include <utility>
#include <vector>

namespace cpu
{
    enum class TopologyKind {
        Clustered,   // masks below are worth pinning to
        Uniform,     // every core clocks alike: pinning can only narrow
        Unreadable,  // a clock is missing or zero, or there are too many cores
    };

    struct Topology {
        TopologyKind kind = TopologyKind::Unreadable;
        uint32_t primeMask = 0;    // the fastest cores
        uint32_t perfMask = 0;     // 75% of the top clock or better, prime aside
        uint32_t workerMask = 0;   // the rest
        int cores = 0;
    };

    // `freqs` is one (core, top clock in kHz) pair per core the machine
    // claims, in any order; a missing or zero clock makes the whole reading
    // unreadable rather than a partial guess. `allowedMask` is the set of
    // cores this process may run on at all: the masks are cut down to it,
    // and if no prime core is allowed there is nothing worth pinning.
    inline Topology Classify(const std::vector<std::pair<int, unsigned long>>& freqs,
                             uint32_t allowedMask = ~0u)
    {
        Topology topo;
        topo.cores = int(freqs.size());
        if (freqs.size() < 2 || freqs.size() > 32) return topo;

        unsigned long top = 0;
        uint32_t seen = 0;
        for (const auto& [core, freq] : freqs)
        {
            if (core < 0 || core >= 32 || freq == 0 || (seen & (1u << core))) return topo;
            seen |= 1u << core;
            if (freq > top) top = freq;
        }

        for (const auto& [core, freq] : freqs)
        {
            if (freq * 100 >= top * 95)
                topo.primeMask |= 1u << core;
            else if (freq * 100 >= top * 75)
                topo.perfMask |= 1u << core;
            else
                topo.workerMask |= 1u << core;
        }

        // Every core within 5% of the top: one cluster, whatever the core
        // numbers say. Pinning would only take cores away.
        if (!topo.perfMask && !topo.workerMask)
        {
            topo.kind = TopologyKind::Uniform;
            topo.primeMask = 0;
            return topo;
        }

        topo.primeMask &= allowedMask;
        topo.perfMask &= allowedMask;
        topo.workerMask &= allowedMask;
        if (!topo.primeMask)
        {
            topo = Topology{};
            topo.cores = int(freqs.size());
            return topo;
        }
        // A part with no middle cluster: the guest threads share the prime
        // cores rather than the little ones. A part with no little cluster
        // (the two-cluster case above): background work shares the
        // performance mask, as it did before this classification had a name.
        if (!topo.perfMask) topo.perfMask = topo.primeMask;
        if (!topo.workerMask) topo.workerMask = topo.perfMask;
        topo.kind = TopologyKind::Clustered;
        return topo;
    }
}
