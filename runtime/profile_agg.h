#pragma once
// Turning sampled stacks into the rows a report prints (profiler.cpp): leaf
// counts (where the thread was) and inclusive counts (what was on its stack,
// each address once a sample however often the stack repeats it). Pure
// arithmetic over the samples, so tests/profile_agg_test.cpp can check it
// without a phone, a signal or a guest.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace profiler::agg
{
    struct Row
    {
        uint64_t pc = 0;
        uint32_t count = 0;
    };

    struct Report
    {
        uint32_t samples = 0;          // samples with a leaf address
        std::vector<Row> leaf;         // most counted first, address breaks ties
        std::vector<Row> inclusive;
    };

    // `frames` is `samples` stacks of `framesPerSample` addresses each, leaf
    // first, zero where the walk stopped. Only the first `top` rows of each
    // kind come back; the counts still cover every sample.
    inline Report Aggregate(const uint64_t* frames, size_t samples, int framesPerSample, size_t top)
    {
        Report report;
        if (!frames || framesPerSample <= 0) return report;
        std::unordered_map<uint64_t, uint32_t> leaf, inclusive;
        for (size_t i = 0; i < samples; i++)
        {
            const uint64_t* stack = frames + i * size_t(framesPerSample);
            if (!stack[0]) continue;
            report.samples++;
            leaf[stack[0]]++;
            for (int f = 0; f < framesPerSample; f++)
            {
                if (!stack[f]) continue;
                bool again = false;
                for (int g = 0; g < f; g++) again |= stack[g] == stack[f];
                if (!again) inclusive[stack[f]]++;
            }
        }
        auto rows = [top](std::unordered_map<uint64_t, uint32_t>& counts) {
            std::vector<Row> out;
            out.reserve(counts.size());
            for (const auto& [pc, count] : counts) out.push_back({ pc, count });
            std::sort(out.begin(), out.end(), [](const Row& x, const Row& y) {
                return x.count != y.count ? x.count > y.count : x.pc < y.pc;
            });
            if (out.size() > top) out.resize(top);
            return out;
        };
        report.leaf = rows(leaf);
        report.inclusive = rows(inclusive);
        return report;
    }

    inline double Percent(uint32_t count, uint32_t samples)
    {
        return samples ? 100.0 * double(count) / double(samples) : 0.0;
    }
}
