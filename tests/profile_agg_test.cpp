// The guest CPU sampler's aggregation (runtime/profile_agg.h): leaf counts,
// inclusive counts with a repeated stack address counted once a sample, zero
// frames skipped, the top cut, and percentages over the samples that had a
// leaf. Header-only arithmetic over fabricated stacks.
#include "profile_agg.h"

#include <cmath>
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

    using namespace profiler::agg;

    const Row* Find(const std::vector<Row>& rows, uint64_t pc)
    {
        for (const Row& row : rows)
            if (row.pc == pc) return &row;
        return nullptr;
    }

    void Counts()
    {
        // Five frames a stack, leaf first, as the handler records them.
        const std::vector<uint64_t> frames = {
            0x100, 0x200, 0x300, 0,     0,   // leaf 100 under 200 under 300
            0x100, 0x200, 0x300, 0,     0,
            0x110, 0x200, 0x300, 0x300, 0,   // recursion: 300 twice on one stack
            0x120, 0x210, 0,     0,     0,
            0,     0x200, 0,     0,     0,   // no leaf: not a sample at all
        };
        const Report report = Aggregate(frames.data(), 5, 5, 15);
        Check(report.samples == 4, "samples count only stacks with a leaf");
        Check(report.leaf.size() == 3 && report.leaf[0].pc == 0x100 &&
                  report.leaf[0].count == 2,
              "the hottest leaf leads with its count");
        const Row* incl200 = Find(report.inclusive, 0x200);
        Check(incl200 && incl200->count == 3, "inclusive counts a caller on every stack");
        const Row* incl300 = Find(report.inclusive, 0x300);
        Check(incl300 && incl300->count == 3,
              "a repeated stack address counts once a sample, not once a frame");
        Check(!Find(report.inclusive, 0), "zero frames are skipped");
        Check(std::fabs(Percent(2, report.samples) - 50.0) < 1e-9,
              "percentages are over the counted samples");
        Check(Percent(1, 0) == 0.0, "no samples, no percentage");
    }

    void TopAndTies()
    {
        std::vector<uint64_t> frames;
        for (uint64_t pc : { 0x30, 0x10, 0x20, 0x10, 0x30, 0x10 })
            frames.insert(frames.end(), { pc, 0, 0, 0, 0 });
        const Report report = Aggregate(frames.data(), 6, 5, 2);
        Check(report.leaf.size() == 2, "the top cut keeps only the asked rows");
        Check(report.leaf[0].pc == 0x10 && report.leaf[0].count == 3,
              "counts still cover every sample past the cut");
        Check(report.leaf[1].pc == 0x30 && report.leaf[1].count == 2,
              "the runner-up follows");
        const Report tied = Aggregate(frames.data(), 3, 5, 15);
        Check(tied.leaf.size() == 3 && tied.leaf[0].pc == 0x10 &&
                  tied.leaf[1].pc == 0x20 && tied.leaf[2].pc == 0x30,
              "equal counts order by address, so reports are stable");
    }

    void Empty()
    {
        const Report none = Aggregate(nullptr, 0, 5, 15);
        Check(none.samples == 0 && none.leaf.empty() && none.inclusive.empty(),
              "no frames, an empty report");
        const uint64_t zeros[5] = {};
        const Report blank = Aggregate(zeros, 1, 5, 15);
        Check(blank.samples == 0 && blank.leaf.empty(), "an all-zero stack is no sample");
    }
}

int main()
{
    Counts();
    TopAndTies();
    Empty();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
