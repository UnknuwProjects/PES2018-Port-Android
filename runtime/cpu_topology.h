#pragma once
// Which cores are which, from each core's top clock. Pure arithmetic over
// the frequencies the caller read, so the classification is checked on the
// host (tests/cpu_topology_test.cpp) without a phone: a 4+4 part, a 2+6, a
// part whose cores all clock the same, and one whose clocks could not be
// read at all.
//
// The masks keep the placement the port already runs with. The fastest
// cores (within 5% of the top clock) are the prime mask, the main thread's.
// Cores at 85% of the top clock or better are the performance mask, the
// guest threads' and the command recorder's. The rest are the worker mask,
// for background compiling and warming. The 85% line is what separates the
// roles on a two-cluster part: a 2+6 whose little cores clock at 77% of
// the big pair (2.0 against 2.6 GHz) puts the little cluster in the worker
// mask and the guest threads share the prime pair, instead of the little
// cluster being both performance and worker. On a 1+3+4 part the three
// masks are the three clusters.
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
        uint32_t perfMask = 0;     // 85% of the top clock or better, prime aside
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
            else if (freq * 100 >= top * 85)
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

        // The allowed mask is read from the calling thread, and the game
        // thread pins itself to the big cores before the topology is first
        // asked for -- so on device it arrived as prime-only and cut every
        // other role down to the prime pair (all roles logged as cores
        // 6-7 on a 2+6). A mask that keeps prime cores but erases every
        // other core the clocks found is that self-pin, not a process
        // restriction: ignore the cut for the other roles. If it really
        // was a restriction, sched_setaffinity refuses and the caller
        // logs it once, which is harmless.
        const bool selfPinned = (topo.primeMask & allowedMask) &&
                                !((topo.perfMask | topo.workerMask) & allowedMask) &&
                                (topo.perfMask | topo.workerMask);
        topo.primeMask &= allowedMask;
        if (!selfPinned)
        {
            // A cut that erases a whole cluster while keeping the
            // faster ones is the same self-pin one cluster down: the
            // calling thread already sits on prime+performance, so
            // the worker cluster reads as forbidden and every role
            // collapses onto three cores (Xiaomi 2506BPN68G log
            // 2026-12-23: prime 7, performance/guest/worker all 4-6,
            // boot wedged before the menu with a guest thread spinning
            // NtYieldExecution millions of times). Keep a cluster the
            // cut erases whole; if it really is a restriction,
            // sched_setaffinity refuses and the caller logs it once.
            if (topo.perfMask & allowedMask) topo.perfMask &= allowedMask;
            if (topo.workerMask & allowedMask) topo.workerMask &= allowedMask;
        }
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

    inline uint32_t CoreCount(uint32_t mask)
    {
        uint32_t count = 0;
        for (; mask; mask &= mask - 1) count++;
        return count;
    }

    // Where the guest threads and the command recorder may run. The
    // performance mask alone, unless it is three cores or fewer with a
    // real worker cluster beside it: on a 2+6 part that pinned some
    // sixty guest threads, the recorder, the ring consumer, the
    // presenter and the main thread onto the big pair while six cores
    // sat idle, and a match frame's CPU time (68.7 ms at a 37.2 ms
    // frame) said the pair was the frame's wall. There the guest
    // threads and recorder also get the worker cores and the
    // scheduler keeps the hottest of them on the big pair; the main
    // thread, consumer and presenter stay where they were. `wide`
    // asks for the worker cores on any shape, `big` adds the prime
    // cores; both are measurement refinements (PES17_PINNING).
    inline uint32_t PerformanceMask(const Topology& topo, bool wide, bool big)
    {
        uint32_t mask = topo.perfMask ? topo.perfMask : topo.primeMask;
        const bool narrow = CoreCount(mask) <= 3 &&
                            topo.workerMask && topo.workerMask != mask &&
                            CoreCount(topo.workerMask) >= 4;
        if ((wide || narrow) && topo.workerMask != mask)
            mask |= topo.workerMask;
        if (big) mask |= topo.primeMask;
        return mask;
    }
}
