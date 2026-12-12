// The score cheat's probe decisions, kept pure so a host check can
// run them (tests/score_probe_test.cpp). The hook that feeds it guest
// memory lives in pes_hooks.cpp.
//
// No score address is proven yet, so this finds it from one match:
// the hook scans the match object, its holder, a static window and
// the heap objects the match object points at, four times a second,
// and every word is watched for a score-shaped change -- exactly one
// byte lane moving by one, to a small value. A goal is the moment
// the match leaves live play (mode 1/3) for the demo state (mode 2,
// celebration and replay), so increments inside the twenty seconds
// before that entry, or during mode 2 itself, count as goal-window
// increments; increments that age out of the window unmarked count
// as live increments. The score fields are the slots that only ever
// increment in goal windows: the clock, shots, fouls and corners
// also increment in plain live play and separate themselves after a
// goal or two. Two slots survive, one per team, and the second half
// proves they follow the team and not the pitch side: the same slot
// increments for the same team after the sides swap. A lane falling
// back to zero is a reset (new match), logged as it happens.
//
// The probe only ever reads. Nothing here writes guest memory; the
// cheat itself waits for the address this names.
#pragma once

#include <cstdint>

namespace score_probe
{
    inline constexpr uint32_t kMaxRegions = 40;
    inline constexpr uint32_t kMaxSlots = 65536;
    inline constexpr uint32_t kMaxEvents = 16384;
    inline constexpr uint8_t kMaxScore = 30;
    inline constexpr int64_t kGoalWindowMs = 20000;
    inline constexpr int64_t kEventLifeMs = 25000;

    // One change worth a log line: a goal-window increment, or a
    // reset to zero.
    struct Change
    {
        uint32_t region = 0;
        uint32_t word = 0; // word index inside the region
        uint8_t lane = 0;  // byte lane, 0 = most significant
        uint8_t from = 0;
        uint8_t to = 0;
        bool reset = false;
        int64_t atMs = 0;
    };

    struct Candidate
    {
        uint32_t region = 0;
        uint32_t word = 0;
        uint8_t lane = 0;
        uint8_t value = 0;
        uint16_t goalInc = 0;
        uint16_t liveInc = 0;
    };

    class Probe
    {
    public:
        // Point a region at an address. A changed address rebases the
        // region: its slots forget their values and counts, because
        // offsets into a different object name different fields.
        // Returns true when the region was (re)based, false when it
        // already stood there (or does not fit).
        bool SetRegion(uint32_t id, uint32_t address, uint32_t words)
        {
            if (id >= kMaxRegions || !address || !words) return false;
            Region& region = regions_[id];
            if (region.live && region.address == address &&
                region.words == words)
                return false;
            if (region.words != words)
            {
                if (usedSlots_ + words > kMaxSlots) return false;
                region.base = usedSlots_;
                usedSlots_ += words;
                region.words = words;
            }
            region.address = address;
            region.live = true;
            region.baselined = false;
            for (uint32_t i = 0; i < region.words; i++)
                slots_[region.base + i] = Slot{};
            // Events naming this region's slots belonged to the old
            // object; they must not mark the new one's fields.
            uint32_t kept = 0;
            for (uint32_t n = 0; n < eventCount_; n++)
            {
                const Event event = events_[(eventHead_ + n) % kMaxEvents];
                if (event.slot >= region.base &&
                    event.slot < region.base + region.words)
                    continue;
                events_[(eventHead_ + kept++) % kMaxEvents] = event;
            }
            eventCount_ = kept;
            return true;
        }

        void ClearRegion(uint32_t id)
        {
            if (id >= kMaxRegions) return;
            regions_[id].live = false;
            regions_[id].address = 0;
            regions_[id].baselined = false;
        }

        uint32_t RegionAddress(uint32_t id) const
        {
            return id < kMaxRegions && regions_[id].live
                       ? regions_[id].address
                       : 0;
        }

        // Feed one scan of a region. The first scan after a rebase
        // only baselines. Increments during mode 2 and resets are
        // written to `out` for immediate logging; the return is how
        // many there were (only the first outCap are written).
        uint32_t Scan(uint32_t id, const uint32_t* words, uint32_t count,
                      uint32_t mode, int64_t nowMs, Change* out,
                      uint32_t outCap)
        {
            Expire(nowMs);
            if (id >= kMaxRegions || !regions_[id].live) return 0;
            Region& region = regions_[id];
            if (count > region.words) count = region.words;
            uint32_t logged = 0;
            for (uint32_t i = 0; i < count; i++)
            {
                Slot& slot = slots_[region.base + i];
                const uint32_t value = words[i];
                if (!region.baselined)
                {
                    slot.last = value;
                    continue;
                }
                if (value == slot.last) continue;
                const uint32_t old = slot.last;
                slot.last = value;
                int lane = -1;
                uint8_t from = 0, to = 0;
                for (int l = 0; l < 4; l++)
                {
                    const uint8_t a = uint8_t(old >> (24 - 8 * l));
                    const uint8_t b = uint8_t(value >> (24 - 8 * l));
                    if (a == b) continue;
                    if (lane >= 0) { lane = -2; break; } // packed change
                    lane = l;
                    from = a;
                    to = b;
                }
                if (lane < 0) continue;
                if (to == from + 1 && to <= kMaxScore)
                {
                    slot.lane = uint8_t(lane);
                    slot.value = to;
                    Event& event = PushEvent();
                    event = Event{ region.base + i, nowMs, uint8_t(lane),
                                   from, to, mode == 2 };
                    if (mode == 2)
                    {
                        slot.goalInc++;
                        if (logged < outCap)
                            out[logged] = Change{ id, i, uint8_t(lane), from,
                                                  to, false, nowMs };
                        logged++;
                    }
                }
                else if (to == 0 && from >= 1 && from <= kMaxScore)
                {
                    slot.lane = uint8_t(lane);
                    slot.value = 0;
                    if (logged < outCap)
                        out[logged] = Change{ id, i, uint8_t(lane), from, to,
                                              true, nowMs };
                    logged++;
                }
                else if (to <= kMaxScore && from <= kMaxScore)
                {
                    slot.lane = uint8_t(lane);
                    slot.value = to;
                }
            }
            region.baselined = true;
            return logged;
        }

        // A match-mode sample. Entering the demo state from live play
        // is the goal moment: increments from the window before it
        // are marked as goal-window increments and written to `out`.
        // Returns how many were marked (first outCap written).
        uint32_t NoteMode(uint32_t mode, int64_t nowMs, Change* out,
                          uint32_t outCap)
        {
            Expire(nowMs);
            uint32_t marked = 0;
            if (mode == 2 && (prevMode_ == 1 || prevMode_ == 3))
            {
                for (uint32_t n = 0; n < eventCount_; n++)
                {
                    Event& event = events_[(eventHead_ + n) % kMaxEvents];
                    if (event.goal || event.atMs < nowMs - kGoalWindowMs)
                        continue;
                    event.goal = true;
                    Slot& slot = slots_[event.slot];
                    slot.goalInc++;
                    if (marked < outCap)
                    {
                        uint32_t region = 0, word = 0;
                        Locate(event.slot, region, word);
                        out[marked] = Change{ region, word, event.lane,
                                              event.from, event.to, false,
                                              event.atMs };
                    }
                    marked++;
                }
            }
            prevMode_ = mode;
            return marked;
        }

        uint32_t PrevMode() const { return prevMode_; }

        // The surviving score candidates: slots with at least one
        // goal-window increment, best first (fewest live increments
        // -- the clock increments inside every goal window too, but
        // it also increments all match -- then most goal ones).
        // Writes at most cap, returns how many were written.
        uint32_t Candidates(Candidate* out, uint32_t cap) const
        {
            uint32_t written = 0;
            for (uint32_t id = 0; id < kMaxRegions; id++)
            {
                const Region& region = regions_[id];
                if (!region.live) continue;
                for (uint32_t i = 0; i < region.words; i++)
                {
                    const Slot& slot = slots_[region.base + i];
                    if (!slot.goalInc) continue;
                    const Candidate candidate{ id, i, slot.lane, slot.value,
                                               slot.goalInc, slot.liveInc };
                    uint32_t at = written;
                    while (at > 0 && Better(candidate, out[at - 1])) at--;
                    if (at >= cap) continue;
                    const uint32_t last =
                        written < cap ? written : cap - 1;
                    for (uint32_t j = last; j > at; j--) out[j] = out[j - 1];
                    out[at] = candidate;
                    if (written < cap) written++;
                }
            }
            return written;
        }

    private:
        struct Region
        {
            uint32_t address = 0;
            uint32_t base = 0;
            uint32_t words = 0;
            bool live = false;
            bool baselined = false;
        };
        struct Slot
        {
            uint32_t last = 0;
            uint16_t goalInc = 0;
            uint16_t liveInc = 0;
            uint8_t lane = 0;
            uint8_t value = 0;
        };
        struct Event
        {
            uint32_t slot = 0;
            int64_t atMs = 0;
            uint8_t lane = 0;
            uint8_t from = 0;
            uint8_t to = 0;
            bool goal = false;
        };

        static bool Better(const Candidate& a, const Candidate& b)
        {
            if (a.liveInc != b.liveInc) return a.liveInc < b.liveInc;
            return a.goalInc > b.goalInc;
        }

        void Locate(uint32_t slot, uint32_t& region, uint32_t& word) const
        {
            for (uint32_t id = 0; id < kMaxRegions; id++)
            {
                const Region& r = regions_[id];
                if (!r.live) continue;
                if (slot >= r.base && slot < r.base + r.words)
                {
                    region = id;
                    word = slot - r.base;
                    return;
                }
            }
            region = 0;
            word = slot;
        }

        Event& PushEvent()
        {
            if (eventCount_ == kMaxEvents)
            {
                // Full: the oldest event ages out on the spot.
                const Event& oldest = events_[eventHead_];
                if (!oldest.goal) slots_[oldest.slot].liveInc++;
                eventHead_ = (eventHead_ + 1) % kMaxEvents;
                eventCount_--;
            }
            Event& event =
                events_[(eventHead_ + eventCount_) % kMaxEvents];
            eventCount_++;
            return event;
        }

        void Expire(int64_t nowMs)
        {
            while (eventCount_ > 0)
            {
                const Event& oldest = events_[eventHead_];
                if (oldest.atMs >= nowMs - kEventLifeMs) break;
                if (!oldest.goal) slots_[oldest.slot].liveInc++;
                eventHead_ = (eventHead_ + 1) % kMaxEvents;
                eventCount_--;
            }
        }

        Region regions_[kMaxRegions]{};
        Slot slots_[kMaxSlots]{};
        Event events_[kMaxEvents]{};
        uint32_t usedSlots_ = 0;
        uint32_t eventHead_ = 0;
        uint32_t eventCount_ = 0;
        uint32_t prevMode_ = 0;
    };
}
