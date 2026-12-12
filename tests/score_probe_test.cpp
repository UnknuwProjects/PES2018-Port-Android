// The score probe's decisions (runtime/score_probe.h), run against
// the match shape the device logs show: live play in mode 1/3, a
// goal taking the match into mode 2 (celebration/replay), sides
// swapping at half time while the score follows the team.
#include "score_probe.h"

#include <cstdio>
#include <cstring>

static int failures = 0;

static void Check(bool ok, const char* what)
{
    if (!ok)
    {
        std::printf("FAIL: %s\n", what);
        failures++;
    }
}

// One region of 64 words. Word 10 lane 3 is the home score, word 11
// lane 3 the away score, word 20 the match clock's seconds, word 21
// the shot count, word 22 a packed pair that moves two lanes at once.
struct Sim
{
    score_probe::Probe probe;
    uint32_t words[64]{};
    score_probe::Change changes[64]{};
    int64_t now = 0;

    Sim() { probe.SetRegion(0, 0x85000000u, 64); }

    uint32_t Scan(uint32_t mode)
    {
        return probe.Scan(0, words, 64, mode, now, changes, 64);
    }
    uint32_t NoteMode(uint32_t mode)
    {
        return probe.NoteMode(mode, now, changes, 64);
    }
    void SetLane(uint32_t word, int lane, uint8_t value)
    {
        const int shift = 24 - 8 * lane;
        words[word] = (words[word] & ~(0xFFu << shift)) |
                      (uint32_t(value) << shift);
    }
    uint8_t Lane(uint32_t word, int lane) const
    {
        return uint8_t(words[word] >> (24 - 8 * lane));
    }
    void Bump(uint32_t word, int lane = 3)
    {
        SetLane(word, lane, uint8_t(Lane(word, lane) + 1));
    }
};

int main()
{
    using namespace score_probe;

    Sim sim;
    // Kickoff baseline, live play: clock and shots move, score does not.
    sim.Scan(3);
    sim.NoteMode(3);
    for (int s = 0; s < 30; s++)
    {
        sim.now += 1000;
        sim.Bump(20); // clock seconds
        if (s % 10 == 0) sim.Bump(21); // shots
        sim.Scan(3);
        sim.NoteMode(3);
    }
    Candidate candidates[8]{};
    Check(sim.probe.Candidates(candidates, 8) == 0,
          "no candidates before a goal");

    // Home scores: the increment lands in live play, the demo state
    // follows seconds later and marks it. The shot that scored also
    // increments inside the window.
    sim.now += 1000;
    sim.Bump(10); // home 1
    sim.Bump(21); // the shot
    sim.Bump(20);
    sim.Scan(1);
    sim.now += 4000;
    sim.Scan(1);
    Check(sim.NoteMode(2) >= 2, "goal window marks the increments");
    bool homeMarked = false;
    for (uint32_t i = 0; i < 64; i++)
        if (sim.changes[i].word == 10 && sim.changes[i].to == 1)
            homeMarked = true;
    Check(homeMarked, "home score increment named at replay entry");
    sim.now += 10000;
    sim.Scan(2);
    sim.NoteMode(2);
    sim.NoteMode(3); // kickoff again

    // Away scores in the second half; the away slot increments, the
    // home slot does not move with the pitch side.
    for (int s = 0; s < 30; s++)
    {
        sim.now += 1000;
        sim.Bump(20);
        sim.Scan(3);
        sim.NoteMode(3);
    }
    sim.now += 1000;
    sim.Bump(11); // away 1
    sim.Scan(1);
    sim.now += 3000;
    sim.Scan(1);
    sim.NoteMode(2);
    sim.now += 8000;
    sim.Scan(2);
    sim.NoteMode(3);

    // Home scores again after half time: same slot as the first goal.
    for (int s = 0; s < 30; s++)
    {
        sim.now += 1000;
        sim.Bump(20);
        if (s % 7 == 0) sim.Bump(21);
        sim.Scan(3);
        sim.NoteMode(3);
    }
    sim.now += 1000;
    sim.Bump(10); // home 2
    sim.Scan(1);
    sim.now += 3000;
    sim.Scan(1);
    sim.NoteMode(2);
    sim.now += 8000;
    sim.Scan(2);
    sim.NoteMode(3);

    const uint32_t found = sim.probe.Candidates(candidates, 8);
    Check(found >= 2, "candidates survive the goals");
    Check(candidates[0].word == 10 && candidates[0].lane == 3 &&
              candidates[0].value == 2 && candidates[0].goalInc == 2 &&
              candidates[0].liveInc == 0,
          "home slot: two goal increments, no live ones, value 2");
    bool awayFound = false, clockClean = true, shotsDirty = false;
    for (uint32_t i = 0; i < found; i++)
    {
        if (candidates[i].word == 11 && candidates[i].value == 1 &&
            candidates[i].goalInc == 1 && candidates[i].liveInc == 0)
            awayFound = true;
        if (candidates[i].word == 20 && candidates[i].liveInc == 0)
            clockClean = false;
        if (candidates[i].word == 21 && candidates[i].liveInc > 0)
            shotsDirty = true;
    }
    Check(awayFound, "away slot named with value 1");
    Check(clockClean, "clock carries live increments, never clean");
    Check(shotsDirty, "shots carry live increments");

    // A packed two-lane change and a jump past the score range are
    // not score-shaped.
    sim.now += 1000;
    sim.Bump(22, 2);
    sim.Bump(22, 3);
    sim.SetLane(23, 3, 31);
    sim.Scan(1);
    sim.now += 1000;
    sim.Bump(23); // 31 -> 32, past kMaxScore
    sim.Scan(1);
    sim.now += 1000;
    sim.NoteMode(2);
    const uint32_t after = sim.probe.Candidates(candidates, 8);
    bool packedNamed = false;
    for (uint32_t i = 0; i < after; i++)
        if (candidates[i].word == 22 || candidates[i].word == 23)
            packedNamed = true;
    Check(!packedNamed, "packed and oversized changes never candidates");

    // New match: both scores fall to zero and the resets are logged.
    sim.NoteMode(3);
    sim.now += 60000;
    sim.SetLane(10, 3, 0);
    sim.SetLane(11, 3, 0);
    const uint32_t resets = sim.Scan(3);
    Check(resets == 2 && sim.changes[0].reset && sim.changes[1].reset,
          "score resets logged at the new match");

    // A rebased region forgets: the same offsets in a new object
    // start from a baseline, not from the old object's counts.
    Check(sim.probe.SetRegion(0, 0x86000000u, 64), "rebase reported");
    Check(!sim.probe.SetRegion(0, 0x86000000u, 64),
          "same address stands");
    sim.Scan(3);
    Check(sim.probe.Candidates(candidates, 8) == 0,
          "rebase clears the candidates");

    // An increment during mode 2 itself is a goal increment at once.
    sim.NoteMode(3);
    sim.now += 1000;
    sim.Bump(10);
    const uint32_t immediate = sim.Scan(2);
    Check(immediate == 1 && sim.changes[0].word == 10 &&
              !sim.changes[0].reset,
          "mode 2 increment logged immediately");

    if (failures == 0) std::printf("score probe: all checks passed\n");
    return failures ? 1 : 0;
}
