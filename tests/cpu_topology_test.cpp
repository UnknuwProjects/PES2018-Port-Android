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
        // little cluster clocks at 77% of the big one, so it is the
        // performance mask and the worker mask falls back to it.
        Freqs freqs;
        Add(freqs, 0, 4, 2000000);
        Add(freqs, 4, 4, 2600000);
        const auto topo = Classify(freqs);
        Check(topo.kind == TopologyKind::Clustered, "4+4 is clustered");
        Check(topo.primeMask == 0xF0, "4+4 prime is the big cluster");
        Check(topo.perfMask == 0x0F, "4+4 performance is the little cluster");
        Check(topo.workerMask == 0x0F, "4+4 workers share the little cluster");

        // The same part with the clusters the other way round: the masks
        // follow the clocks, never the core numbers.
        Freqs flipped;
        Add(flipped, 0, 4, 2600000);
        Add(flipped, 4, 4, 2000000);
        const auto other = Classify(flipped);
        Check(other.primeMask == 0x0F, "flipped 4+4 prime follows the clock");
        Check(other.perfMask == 0xF0, "flipped 4+4 performance follows the clock");

        // A wider gap: 4x1.8 GHz against 4x2.8 GHz puts the little cluster
        // under 75%, so it is the worker mask and the guest threads share
        // the prime cores.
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
        Freqs freqs;
        Add(freqs, 0, 6, 2000000);
        Add(freqs, 6, 2, 2800000);
        const auto topo = Classify(freqs);
        Check(topo.kind == TopologyKind::Clustered, "2+6 is clustered");
        Check(topo.primeMask == 0xC0, "2+6 prime is the pair of big cores");
        Check(topo.workerMask == 0x3F, "2+6 workers are the six little cores");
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
        // No prime core allowed at all: nothing worth pinning.
        const auto none = Classify(freqs, 0x0F);
        Check(none.kind == TopologyKind::Unreadable, "no allowed prime core pins nothing");
        Check(none.primeMask == 0, "and leaves the masks empty");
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
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
