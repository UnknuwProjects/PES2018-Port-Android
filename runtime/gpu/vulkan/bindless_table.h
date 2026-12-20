#pragma once
// Which entries of one bindless descriptor array are free, and when a retired
// entry may be handed out again. Entry zero is the fallback and is never
// allocated. A retired entry keeps its old descriptor until it is reused, so
// reuse waits the same grace the pooled descriptor sets wait: a command
// recorded before the retirement may still push the entry's index, and
// rewriting it under that command would sample the wrong texture. The grace
// is in presented frames, which is what the texture cache counts.
#include <cstdint>
#include <deque>
#include <utility>

namespace vk::descriptors
{
    class BindlessTable
    {
    public:
        void Reset(uint32_t capacity)
        {
            m_capacity = capacity;
            m_next = 1;   // entry zero is the fallback
            m_retired.clear();
            m_allocated = m_reused = m_refused = 0;
        }

        uint32_t Capacity() const { return m_capacity; }
        // Entries ever handed out, of those the ones a retired entry supplied,
        // and the allocations refused for want of an entry past its grace.
        uint64_t Allocated() const { return m_allocated; }
        uint64_t Reused() const { return m_reused; }
        uint64_t Refused() const { return m_refused; }
        size_t Retired() const { return m_retired.size(); }

        // An entry to write a descriptor into, or zero when the table is full
        // of live and still-in-grace entries. The caller binds the fallback
        // then: a wrong texture, said in the log, rather than a descriptor
        // rewritten under a command that still names it.
        uint32_t Allocate(uint64_t frame, uint64_t grace)
        {
            if (!m_retired.empty() && frame - m_retired.front().second >= grace)
            {
                const uint32_t index = m_retired.front().first;
                m_retired.pop_front();
                m_allocated++;
                m_reused++;
                return index;
            }
            if (m_next < m_capacity)
            {
                m_allocated++;
                return m_next++;
            }
            m_refused++;
            return 0;
        }

        // The entry's descriptor is stale -- its image was released, or the
        // view behind it changed. It is not written again until Allocate
        // hands it back past the grace.
        void Retire(uint32_t index, uint64_t frame)
        {
            if (index) m_retired.emplace_back(index, frame);
        }

    private:
        uint32_t m_capacity = 0;
        uint32_t m_next = 1;
        // Retired entries in retirement order, so the front is the oldest
        // and the first past its grace.
        std::deque<std::pair<uint32_t, uint64_t>> m_retired;
        uint64_t m_allocated = 0, m_reused = 0, m_refused = 0;
    };
}
