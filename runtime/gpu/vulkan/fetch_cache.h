#pragma once
#include <cstdint>
#include <vector>

// A cached fetch block points into arena copies of guest vertex buffers.
// Matching fetch registers alone do not make it reusable: the title can
// rewrite a dynamic vertex buffer between two draws in one submission
// without touching those registers. Reuse therefore also needs every
// copied range to carry a page-watch stamp and still be unwritten, a
// content signature that still matches, or a shadow range the watch can
// refresh before the block is reused.
namespace vk::renderer::detail::fetchcache
{
    struct Range
    {
        uint32_t physical = 0;
        uint32_t bytes = 0;
        uint64_t stamp = 0;   // zero: fall back to the signature
        uint64_t signature = 0;
        bool shadow = false;  // validated by refreshing the shadow pages
    };

    enum class Verdict { Reuse, KeyChanged, Untracked, Written };

    // Four independent lanes: the old serial FNV multiply chain ran over
    // every word of every small range on both rebuild and reuse, hundreds
    // of times a frame. This keeps the same all-words coverage with no
    // serial dependency between neighbouring words.
    inline uint64_t Signature(const uint32_t* words, uint32_t count)
    {
        uint64_t lane[4] = {0xCBF29CE484222325ull, 0x9E3779B97F4A7C15ull,
                            0xC2B2AE3D27D4EB4Full, 0x165667B19E3779F9ull};
        uint32_t i = 0;
        for (; i + 4 <= count; i += 4)
        {
            lane[0] += words[i];
            lane[1] += uint64_t(words[i + 1]) << 17;
            lane[2] += uint64_t(words[i + 2]) << 33;
            lane[3] += uint64_t(words[i + 3]) << 49;
            lane[0] = (lane[0] << 7) | (lane[0] >> 57);
            lane[1] = (lane[1] << 11) | (lane[1] >> 53);
            lane[2] = (lane[2] << 13) | (lane[2] >> 51);
            lane[3] = (lane[3] << 17) | (lane[3] >> 47);
        }
        for (; i < count; i++)
            lane[i & 3] += uint64_t(words[i]) << ((i * 7) & 31);
        uint64_t out = lane[0] ^ lane[1] ^ lane[2] ^ lane[3] ^ count;
        out ^= out >> 33;
        out *= 0xff51afd7ed558ccdull;
        out ^= out >> 33;
        return out ? out : 1;
    }

    template <typename Unwritten>
    inline Verdict Decide(bool keyMatches, const std::vector<Range>& ranges,
                          Unwritten&& unwritten)
    {
        if (!keyMatches) return Verdict::KeyChanged;
        for (const Range& range : ranges)
        {
            if (!range.stamp && !range.signature && !range.shadow)
                return Verdict::Untracked;
            if (!unwritten(range)) return Verdict::Written;
        }
        return Verdict::Reuse;
    }
}
