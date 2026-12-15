#pragma once
#include <cstdint>
#include <vector>

// A cached fetch block points into arena copies of guest vertex buffers.
// Matching fetch registers alone do not make it reusable: the title can
// rewrite a dynamic vertex buffer between two draws in one submission
// without touching those registers. Reuse therefore also needs every
// copied range to carry a page-watch stamp and still be unwritten.
namespace vk::renderer::detail::fetchcache
{
    struct Range
    {
        uint32_t physical = 0;
        uint32_t bytes = 0;
        uint64_t stamp = 0;   // zero: fall back to the signature
        uint64_t signature = 0;
    };

    enum class Verdict { Reuse, KeyChanged, Untracked, Written };

    template <typename Unwritten>
    inline Verdict Decide(bool keyMatches, const std::vector<Range>& ranges,
                          Unwritten&& unwritten)
    {
        if (!keyMatches) return Verdict::KeyChanged;
        for (const Range& range : ranges)
        {
            if (!range.stamp && !range.signature) return Verdict::Untracked;
            if (!unwritten(range)) return Verdict::Written;
        }
        return Verdict::Reuse;
    }
}
