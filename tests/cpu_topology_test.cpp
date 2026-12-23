// The core classification behind CPU affinity (runtime/cpu_topology.h).
// It is pure arithmetic over the top clocks the runtime reads from sysfs,
// so the shapes that matter are checked here without a phone: a 4+4 part
// and a 2+6 in both core orders, a 1+3+4, a part whose cores all clock
// alike, and readings that cannot be trusted -- a missing clock, a zero, a
// duplicate, more cores than the masks hold. The last two shapes must come
// back with no masks at all: pinning on a guess can put the main thread on
// a little core, which is worse than not pinning.
#include "cpu_topology.h"

#include <cstdio>
#include <string>
#include <utility>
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

    using cpu::Classify;
    using cpu::TopologyKind;
    using Freqs = std::vector<std::pair<int, unsigned long>>;

    // `count` cores from `first`, all at `khz`.
    void Add(Freqs& freqs, int first, int count, unsigned long khz)
    {
        for (int i = 0; i < count; i++) freqs.emplace_back(first + i, khz);
    }

    void FourPlusFour()
    {
        // Little cores first, the common layout: 4x2.0 GHz, 4x2.6 GHz. The
        // little cluster clocks at 77% of the big one, under the 85% line,
        // so it is the worker mask and the guest threads share the prime
        // cluster -- the roles separate instead of the little cluster
        // being both performance and worker.
        Freqs freqs;
        Add(freqs, 0, 4, 2000000);
        Add(freqs, 4, 4, 2600000);
        const auto topo = Classify(freqs);
        Check(topo.kind == TopologyKind::Clustered, "4+4 is clustered");
        Check(topo.primeMask == 0xF0, "4+4 prime is the big cluster");
        Check(topo.perfMask == 0xF0, "4+4 performance shares the big cluster");
        Check(topo.workerMask == 0x0F, "4+4 workers are the little cluster");

        // The same part with the clusters the other way round: the masks
        // follow the clocks, never the core numbers.
        Freqs flipped;
        Add(flipped, 0, 4, 2600000);
        Add(flipped, 4, 4, 2000000);
        const auto other = Classify(flipped);
        Check(other.primeMask == 0x0F, "flipped 4+4 prime follows the clock");
        Check(other.perfMask == 0x0F, "flipped 4+4 performance follows the clock");
        Check(other.workerMask == 0xF0, "flipped 4+4 workers follow the clock");

        // A wider gap: 4x1.8 GHz against 4x2.8 GHz, same shape.
        Freqs wide;
        Add(wide, 0, 4, 1800000);
        Add(wide, 4, 4, 2800000);
        const auto gap = Classify(wide);
        Check(gap.primeMask == 0xF0, "wide 4+4 prime is the big cluster");
        Check(gap.workerMask == 0x0F, "wide 4+4 workers are the little cluster");
        Check(gap.perfMask == gap.primeMask, "wide 4+4 has no middle cluster");
    }

    void TwoPlusSix()
    {
        // Connor's Xiaomi shape: 6x2.0 GHz little, 2x2.6 GHz big (77%).
        Freqs freqs;
        Add(freqs, 0, 6, 2000000);
        Add(freqs, 6, 2, 2600000);
        const auto topo = Classify(freqs);
        Check(topo.kind == TopologyKind::Clustered, "2+6 is clustered");
        Check(topo.primeMask == 0xC0, "2+6 prime is the pair of big cores");
        Check(topo.perfMask == 0xC0, "2+6 performance shares the big pair");
        Check(topo.workerMask == 0x3F, "2+6 workers are the six little cores");

        // The device bug: the game thread pins itself to the big pair
        // before the topology is read, so the allowed mask arrives as
        // prime-only. That self-pin must not cut the other roles down
        // to the prime pair (all roles logged as cores 6-7).
        const auto pinned = Classify(freqs, 0xC0);
        Check(pinned.primeMask == 0xC0, "self-pinned 2+6 prime is the big pair");
        Check(pinned.workerMask == 0x3F, "self-pinned 2+6 workers stay on little cores");
    }

    void OneThreeFour()
    {
        // 1x3.2, 3x2.8, 4x2.1 GHz: the three masks are the three clusters.
        Freqs freqs;
        Add(freqs, 0, 4, 2100000);
        Add(freqs, 4, 3, 2800000);
        Add(freqs, 7, 1, 3200000);
        const auto topo = Classify(freqs);
        Check(topo.primeMask == 0x80, "1+3+4 prime is the single fastest core");
        Check(topo.perfMask == 0x70, "1+3+4 performance is the middle cluster");
        Check(topo.workerMask == 0x0F, "1+3+4 workers are the little cluster");
    }

    void Uniform()
    {
        Freqs freqs;
        Add(freqs, 0, 8, 2400000);
        const auto topo = Classify(freqs);
        Check(topo.kind == TopologyKind::Uniform, "eight equal cores are uniform");
        Check(topo.primeMask == 0 && topo.perfMask == 0 && topo.workerMask == 0,
              "uniform leaves every mask empty");

        // Within 5% is still one cluster.
        Freqs near;
        Add(near, 0, 4, 2400000);
        Add(near, 4, 4, 2500000);
        Check(Classify(near).kind == TopologyKind::Uniform, "a 4% spread is uniform");
    }

    void Unreadable()
    {
        Check(Classify(Freqs{}).kind == TopologyKind::Unreadable, "no cores is unreadable");
        Check(Classify(Freqs{{0, 2400000}}).kind == TopologyKind::Unreadable,
              "one core is unreadable");

        Freqs zero;
        Add(zero, 0, 4, 2000000);
        Add(zero, 4, 3, 2600000);
        zero.emplace_back(7, 0);
        const auto missing = Classify(zero);
        Check(missing.kind == TopologyKind::Unreadable, "a zero clock is unreadable");
        Check(missing.primeMask == 0, "unreadable leaves the prime mask empty");

        Freqs duplicate;
        Add(duplicate, 0, 4, 2000000);
        Add(duplicate, 3, 4, 2600000);
        Check(Classify(duplicate).kind == TopologyKind::Unreadable,
              "a core read twice is unreadable");

        Freqs many;
        Add(many, 0, 33, 2400000);
        Check(Classify(many).kind == TopologyKind::Unreadable,
              "more cores than the masks hold is unreadable");
    }

    void AllowedMask()
    {
        Freqs freqs;
        Add(freqs, 0, 4, 1800000);
        Add(freqs, 4, 4, 2800000);
        // The process may only run on the little cluster and half the big
        // one: the masks are cut down to what is allowed.
        const auto cut = Classify(freqs, 0x3F);
        Check(cut.kind == TopologyKind::Clustered, "a cut-down mask still clusters");
        Check(cut.primeMask == 0x30, "prime is cut to the allowed big cores");
        Check(cut.workerMask == 0x0F, "workers keep the allowed little cores");
        // Allowed mask keeps prime+performance but erases the worker
        // cluster whole (the calling thread's own pin): the workers
        // stay on their cluster instead of collapsing onto 4-6.
        Freqs oneThreeFour;
        Add(oneThreeFour, 0, 4, 2100000);
        Add(oneThreeFour, 4, 3, 2800000);
        Add(oneThreeFour, 7, 1, 3200000);
        const auto pinned = Classify(oneThreeFour, 0xF0);
        Check(pinned.primeMask == 0x80, "pinned 1+3+4 prime is core 7");
        Check(pinned.perfMask == 0x70, "pinned 1+3+4 performance is 4-6");
        Check(pinned.workerMask == 0x0F,
              "pinned 1+3+4 workers keep the little cluster");
        Check(cpu::PerformanceMask(pinned, false, false) == 0x7F,
              "pinned 1+3+4 guest threads get cores 0-6");
        // No prime core allowed at all: nothing worth pinning.
        const auto none = Classify(freqs, 0x0F);
        Check(none.kind == TopologyKind::Unreadable, "no allowed prime core pins nothing");
        Check(none.primeMask == 0, "and leaves the masks empty");
    }

    // Where the guest threads and recorder may run (PerformanceMask):
    // the old rule was the performance mask alone on every shape.
    void GuestMask()
    {
        using cpu::PerformanceMask;
        // 2+6: the performance mask is the big pair, so the guest
        // threads and recorder also get the six worker cores. The
        // counterfactual is the old mask, 0xC0, two cores for
        // everything hot.
        Freqs twoSix;
        Add(twoSix, 0, 6, 2000000);
        Add(twoSix, 6, 2, 2600000);
        const auto narrow = Classify(twoSix);
        Check(PerformanceMask(narrow, false, false) == 0xFF,
              "2+6 guest threads get every core");
        Check(PerformanceMask(narrow, false, false) != narrow.perfMask,
              "2+6 guest mask is wider than the old performance mask");

        // 1+3+4: three performance cores for some sixty guest threads
        // plus a spinning yield loop wedged boot on the Xiaomi
        // 2506BPN68G (2026-12-23); the guest threads get the worker
        // cores too, main/consumer/presenter stay put.
        Freqs oneThreeFour;
        Add(oneThreeFour, 0, 4, 2100000);
        Add(oneThreeFour, 4, 3, 2800000);
        Add(oneThreeFour, 7, 1, 3200000);
        const auto mid = Classify(oneThreeFour);
        Check(PerformanceMask(mid, false, false) ==
                  (mid.perfMask | mid.workerMask),
              "1+3+4 guest threads also get the worker cores");
        Check(PerformanceMask(mid, true, false) ==
                  (mid.perfMask | mid.workerMask),
              "wide still adds the worker cores on 1+3+4");
        Check(PerformanceMask(mid, false, true) ==
                  (mid.perfMask | mid.workerMask | mid.primeMask),
              "big still adds the prime core on 1+3+4");

        // 4+4: four performance cores; unchanged.
        Freqs fourFour;
        Add(fourFour, 0, 4, 2000000);
        Add(fourFour, 4, 4, 2600000);
        const auto wide4 = Classify(fourFour);
        Check(PerformanceMask(wide4, false, false) == wide4.perfMask,
              "4+4 guest threads stay on the big cluster");

        // 1+2+5: a two-core performance cluster beside a prime core
        // and five workers widens to performance plus workers, and
        // the prime core stays the main thread's alone.
        Freqs oneTwoFive;
        Add(oneTwoFive, 0, 5, 2000000);
        Add(oneTwoFive, 5, 2, 2800000);
        Add(oneTwoFive, 7, 1, 3200000);
        const auto split = Classify(oneTwoFive);
        Check(PerformanceMask(split, false, false) ==
                  (split.perfMask | split.workerMask),
              "1+2+5 guest threads get performance plus worker cores");
        Check(!(PerformanceMask(split, false, false) & split.primeMask),
              "1+2+5 prime core stays the main thread's");
    }
}

int main()
{
    FourPlusFour();
    TwoPlusSix();
    OneThreeFour();
    Uniform();
    Unreadable();
    AllowedMask();
    GuestMask();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
