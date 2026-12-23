// Hooks that make PES 2018 behave on a phone (as opposed to pes_debug.cpp's probes).
#include <ppc_recomp_shared.h>
#include "title.h"
#include "guest.h"
#include "heap_trace.h"
#include "log.h"
#include "crash.h"
#include "kernel/kernel.h"
#include "match_state.h"
#include "env.h"
#include "replay_skip.h"
#include "score_probe.h"
#include "cheats.h"
#ifdef PES17_ANDROID
#include "android/android.h"
#endif
#include <cstring>
#include <string>
#include "gpu/gpu.h"
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

// D3D's fence poll (sub_82417C38; r3 -> { device, ?, last-seen retired, time }).
// It answers "still waiting" (1) until the word at [*(device+11024)] -- written by
// the command processor's end-of-pipe event -- reaches the fence, and the caller
// loops straight back into it. On the console that spin is free; here it ran the
// main thread at 100% of a big core, 40% of it in clock_gettime for the title's
// own timeout arithmetic, to wait out the 16 ms the GPU needs for a frame. When
// the answer is "still waiting", give the processor away first: the GPU thread
// that will move the word gets it, and the phone stays cool.
GUEST_HOOK(82417C38)
{
    GUEST_ORIG(82417C38)(ctx, base);
    if (ctx.r3.u32 == 1)
    {
        // A yield costs a syscall; a very short sleep lets the core idle. Short
        // enough that the frame is not delayed by it (the fence moves in ms).
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
}

// Intro/ProcInstall, the step after the first-run language screens, is a four-state
// machine (object+88). It asks the install manager (a global, sub_83105358) whether a
// job is running: if there is one it goes to state 3, which sends the "proceed" event
// and the flow carries on to the data-pack steps and the main menu; if there is none it
// goes 0 -> 1 -> 2, and state 2 sets the main loop's exit flag -- the title ends itself.
// No install job is ever started here, so every first run quit to the launcher and the
// next one began at the first-run screens again (nothing is saved). Starting at state 3
// skips the quit and reaches TopMenu.
GUEST_HOOK(82FDDB20)
{
    const uint32_t self = ctx.r3.u32;
    if (*GuestPtr<be32>(self + 88) == 0) *GuestPtr<be32>(self + 88) = 3;
    GUEST_ORIG(82FDDB20)(ctx, base);
}

// The first-run flow reaches Intro/ProcInstall without ever running
// FirstFlow/ProcSystemDataSave, so no system data is created and the flow repeats on
// every launch. On the console the install step is where the title ends and is run
// again; here the procedure that makes the save is asked for in its place, once.
// (Its save is data.tmp, renamed to data.bin: NtSetInformationFile's rename.) The next
// launch then finds the package by enumerating (XamContentCreateEnumerator).
namespace replayprobe
{
    void NoteProcedure(const std::string& name);
    bool Probes();
}

namespace
{
    std::string GuestString16(uint32_t address)
    {
        if (!address) return {};
        const uint32_t size = *GuestPtr<be32>(address + 16), capacity = *GuestPtr<be32>(address + 20);
        if (size > 256) return {};
        const uint32_t data = capacity >= 16 ? uint32_t(*GuestPtr<be32>(address)) : address;
        return std::string(reinterpret_cast<const char*>(guest::Base() + data), size);
    }
}

GUEST_HOOK(82F9CCE8)
{
    static std::atomic<int> once{ 0 }, logged{ 0 };
    const std::string name = GuestString16(ctx.r5.u32);
    if (logged++ < 400)
        LOGW("procedure: %s (from %08X on '%s')", name.c_str(), uint32_t(ctx.lr), crash::CurrentThreadName());
    if (replayprobe::Probes()) replayprobe::NoteProcedure(name);
    // The play flag for telemetry and the stutter detector. Match/ is the
    // title's own match state; ExhibiMatchInit covers the load before the
    // first MatchSetup, and a new exhibition flow is back at the menu.
    if (name.compare(0, 6, "Match/") == 0 || name == "Exhibition/ExhibiMatchInit")
        match::Active().store(true, std::memory_order_relaxed);
    else if (name == "Exhibition/ExhibiFlowInit" || name == "Exhibition/ExhibiFlowEnd")
        match::Active().store(false, std::memory_order_relaxed);
    // PES17_PURGE_MATCH (files/purge_match): ask the renderer to empty the
    // texture cache before the next match loads. A rematch goes
    // MatchPreResult -> MatchSetupRematch without passing the menu, so
    // match::Active() stays true across it and cannot be the trigger; the
    // procedure name is what says a match is starting.
    static const bool purgeMatch = env::Flag("PES17_PURGE_MATCH");
    if (purgeMatch && (name == "Exhibition/ExhibiMatchInit" || name == "Match/MatchSetup" ||
                       name == "Match/MatchSetupRematch"))
    {
        match::PurgeTextures().store(true, std::memory_order_relaxed);
        LOGI("purge: requested before %s", name.c_str());
    }
    if (name == "Intro/ProcInstall" && once++ == 0)
    {
        const char text[] = "FirstFlow/ProcSystemDataSave";
        const uint32_t buffer = kernel::AllocateGuest(64, 16);
        std::memcpy(guest::Base() + buffer, text, sizeof text);
        *GuestPtr<be32>(ctx.r5.u32 + 0) = buffer;
        *GuestPtr<be32>(ctx.r5.u32 + 16) = uint32_t(sizeof text - 1);
        *GuestPtr<be32>(ctx.r5.u32 + 20) = 63;
    }
    GUEST_ORIG(82F9CCE8)(ctx, base);
}


// The press-edge test over the per-player input-history ring
// (sub_82A92210: holder in r3, button bit in r4, depth in r5; the edge is
// the bit set in slot depth and clear in slot depth+1, vetoed when the
// older slot still carries the fresh-push marker 0x80000000). A flow
// script sampling a frame late -- the replay skip check under the port's
// 30 fps + frame generation pacing is the case this exists for -- sees
// the edge already rotated to depth+1 and misses the tap entirely, while
// level reads (menus, gameplay) never notice.
//
// The replay hooks also
// accepts the edge one slot deeper. An edge that already fired at its own
// depth is remembered by record, bit and slot, so the widened test cannot
// fire it a second time on the next sample; an edge first seen a slot
// late fires once and is remembered the same way. Unset, the hook is the
// original and nothing else.
namespace
{
    bool EdgeReadable(uint32_t address)
    {
        return address >= 0x10000u && address < 0xC0000000u && (address & 3) == 0;
    }

    struct FiredEdge
    {
        uint32_t record = 0;
        uint32_t bit = 0;
        int32_t slot = -1;
        int32_t head = 0;
    };
    std::mutex gEdgeMutex;
    std::array<FiredEdge, 64> gFiredEdges{};
    unsigned gFiredNext = 0;

    int32_t EdgeSlot(int32_t head, uint32_t depth)
    {
        int32_t slot = (head - int32_t(depth)) % 100;
        return slot < 0 ? slot + 100 : slot;
    }

    // True when this exact edge (record, bit, newer slot) already fired
    // within the last half-turn of the ring.
    bool EdgeAlreadyFired(uint32_t record, uint32_t bit, int32_t slot, int32_t head)
    {
        std::lock_guard<std::mutex> lock(gEdgeMutex);
        for (const FiredEdge& fired : gFiredEdges)
        {
            if (fired.record != record || fired.bit != bit || fired.slot != slot) continue;
            int32_t advanced = (head - fired.head) % 100;
            if (advanced < 0) advanced += 100;
            if (advanced < 50) return true;
        }
        return false;
    }

    void EdgeNoteFired(uint32_t record, uint32_t bit, int32_t slot, int32_t head)
    {
        std::lock_guard<std::mutex> lock(gEdgeMutex);
        gFiredEdges[gFiredNext++ % gFiredEdges.size()] = FiredEdge{ record, bit, slot, head };
    }
}

// Audio-text registration (sub_836A5F38: self in r3, flag in r4, a
// struct whose first word is the looked-up object in r5). Starting a
// second exhibition match after quitting the first one out of a goal
// replay, the lookup came back empty for every entry: the original
// dereferences the null object through its vtable slot 12, the call
// lands nowhere, and loading never finishes -- the screen sits at
// 0 FPS (beta-f82ece8, 2026-12-13, 103 null calls in three seconds).
// An entry with no object has nothing to register, so it is skipped
// and counted instead; the first few log the whole struct so the
// next run names what the lookup handed back.
GUEST_HOOK(836A5F38)
{
    const uint32_t slot = ctx.r5.u32;
    const auto readable = [](uint32_t address) {
        return address >= 0x10000u && address < 0xC0000000u && (address & 3) == 0;
    };
    uint32_t object = 0, inner = 0, vtable = 0, entry = 0;
    if (readable(slot)) object = uint32_t(*GuestPtr<be32>(slot));
    if (readable(object)) inner = uint32_t(*GuestPtr<be32>(object + 28));
    if (readable(inner)) vtable = uint32_t(*GuestPtr<be32>(inner));
    if (readable(vtable)) entry = uint32_t(*GuestPtr<be32>(vtable + 12));
    if (!entry)
    {
        static std::atomic<uint64_t> skipped{ 0 };
        const uint64_t count = skipped.fetch_add(1, std::memory_order_relaxed) + 1;
        if (count <= 8 || count % 100 == 0)
            LOGW("audiotext: entry %llu has no object to register (self %08X flag %u "
                 "slot %08X words %08X %08X %08X %08X object %08X inner %08X "
                 "vtable %08X, from %08X on '%s'); skipped",
                 (unsigned long long)count, ctx.r3.u32, ctx.r4.u32, slot,
                 readable(slot) ? uint32_t(*GuestPtr<be32>(slot)) : 0,
                 readable(slot) ? uint32_t(*GuestPtr<be32>(slot + 4)) : 0,
                 readable(slot) ? uint32_t(*GuestPtr<be32>(slot + 8)) : 0,
                 readable(slot) ? uint32_t(*GuestPtr<be32>(slot + 12)) : 0,
                 object, inner, vtable, uint32_t(ctx.lr),
                 crash::CurrentThreadName());
        ctx.r3.u64 = 0;
        return;
    }
    GUEST_ORIG(836A5F38)(ctx, base);
}

// Replay-skip trigger census and the always-on replay hooks: the widened edge
// alone did not make replays skippable on device, and the log said
// nothing about why. Beside the widened
// edge (sub_82A92210) it answers the title's Feature Restrictions
// getter (sub_831B5318 below) unrestricted and forces the title's own
// DEMO_SKIP remap (sub_82A971B8 below) in the demo match modes, where
// the stock remap gate never opens in a Master League replay (mode 2
// phase 1, owner 255, no Skip/Replay Control prompt drawn -- the
// prompt belongs to the phase 5 control state the other build's
// league replay reaches). The census counts, per competition context
// (exhibition / master-league / other, from the procedure names), the
// triggers a skip can travel through: demo-state entries, START/A
// press edges in and out of demo mode, dive and DEMO_SKIP kinds from
// the command mapper, stock remap conversions, CheckPadInput calls
// and hits, and the input lock answering set. The census itself
// changes no answer; the sampled probes around the assist answer the
// rest, from one run.
//
// Throttling: CheckPadInput lines are sampled to at most four a second,
// plus every hit (result 1) up to a hundred; ring pushes are sampled
// every 2400 calls (the push runs for all 24 records each frame), plus
// every push whose previous slot carried button bits, up to two hundred.
// A counter summary rides the push hook every 7200 calls.
namespace replayprobe
{
    bool On()
    {
        // Always on: league and Master League replays skip like
        // exhibition ones, with no player setting. An old off
        // preference is simply never read again.
        return true;
    }

    // The census/score probes that named the mechanism are off for
    // release: they ran on every command-mapper call and scanned
    // ~200 KB of guest memory four times a second. One diagnostic run
    // can still turn them back on with PES17_REPLAY_PROBE=1; the
    // functional hooks above never depend on them.
    bool Probes()
    {
        static const bool probes = env::Flag("PES17_REPLAY_PROBE");
        return probes;
    }

    std::atomic<uint64_t> gPadCalls{ 0 }, gPadHits{ 0 }, gPushCalls{ 0 },
        gPushFilled{ 0 }, gPushButtons{ 0 }, gWideFired{ 0 }, gEdgeHits{ 0 },
        gFillCalls{ 0 }, gRemapCalls{ 0 }, gRemapForced{ 0 },
        gInjected{ 0 }, gPadEdges{ 0 }, gDiveMode2{ 0 },
        gRestrictionCalls{ 0 }, gRestrictionCleared{ 0 };

    // The trigger census, per competition context. Log-only: these
    // counters and the lines below are the whole of it.
    struct Census
    {
        std::atomic<uint64_t> demoEntries{ 0 }, presses{ 0 }, pressesDemo{ 0 },
            commands{ 0 }, diveKinds{ 0 }, demoSkipKinds{ 0 }, pauseKinds{ 0 },
            remapDive{ 0 }, remapConverted{ 0 }, padCalls{ 0 }, padHits{ 0 },
            lockSet{ 0 };
    };
    Census gCensus[replay_skip::kContexts];
    std::atomic<uint32_t> gContext{
        uint32_t(replay_skip::Context::Unknown) };

    replay_skip::Context Context()
    {
        return replay_skip::Context(
            gContext.load(std::memory_order_relaxed));
    }
    Census& Here() { return gCensus[uint32_t(Context())]; }

    void LogCensus(const char* why)
    {
        for (uint32_t i = 0; i < replay_skip::kContexts; i++)
        {
            const Census& c = gCensus[i];
            LOGI("replaycensus: %s [%s] demo entries %llu presses %llu "
                 "(in demo %llu) commands %llu dive %llu demo-skip %llu "
                 "pause %llu remap dive %llu converted %llu checkpad %llu "
                 "hits %llu lock set %llu",
                 why, replay_skip::ContextName(replay_skip::Context(i)),
                 (unsigned long long)c.demoEntries.load(std::memory_order_relaxed),
                 (unsigned long long)c.presses.load(std::memory_order_relaxed),
                 (unsigned long long)c.pressesDemo.load(std::memory_order_relaxed),
                 (unsigned long long)c.commands.load(std::memory_order_relaxed),
                 (unsigned long long)c.diveKinds.load(std::memory_order_relaxed),
                 (unsigned long long)c.demoSkipKinds.load(std::memory_order_relaxed),
                 (unsigned long long)c.pauseKinds.load(std::memory_order_relaxed),
                 (unsigned long long)c.remapDive.load(std::memory_order_relaxed),
                 (unsigned long long)c.remapConverted.load(std::memory_order_relaxed),
                 (unsigned long long)c.padCalls.load(std::memory_order_relaxed),
                 (unsigned long long)c.padHits.load(std::memory_order_relaxed),
                 (unsigned long long)c.lockSet.load(std::memory_order_relaxed));
        }
    }

    void NoteProcedure(const std::string& name)
    {
        const replay_skip::Context before = Context();
        const replay_skip::Context after =
            replay_skip::ContextForProcedure(name, before);
        if (after == before) return;
        gContext.store(uint32_t(after), std::memory_order_relaxed);
        LOGI("replaycensus: context %s -> %s at procedure %s",
             replay_skip::ContextName(before),
             replay_skip::ContextName(after), name.c_str());
        LogCensus("context change");
    }

    // At most `perSecond` sampled lines from this bucket.
    bool Sample(std::atomic<int64_t>& lastMs, int perSecond)
    {
        const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count();
        int64_t last = lastMs.load(std::memory_order_relaxed);
        if (now - last < 1000 / perSecond) return false;
        return lastMs.compare_exchange_strong(last, now, std::memory_order_relaxed);
    }

    uint32_t Word(uint32_t address)
    {
        return EdgeReadable(address) ? uint32_t(*GuestPtr<be32>(address)) : 0xDEADDEADu;
    }

    int32_t Head(uint32_t record)
    {
        const int32_t head = int32_t(Word(record + 2000));
        return head >= 0 && head < 100 ? head : -1;
    }

    uint32_t SlotWord0(uint32_t record, int32_t head, uint32_t depth)
    {
        if (head < 0 || depth > 99) return 0xDEADDEADu;
        return Word(record + uint32_t(EdgeSlot(head, depth)) * 20);
    }

    int32_t ArgInt(uint32_t args, uint32_t offset)
    {
        const uint32_t bits = Word(args + offset);
        float value = 0.0f;
        std::memcpy(&value, &bits, sizeof value);
        return int32_t(value < 0 ? value - 0.5f : value + 0.5f);
    }

    // Match state for the DEMO_SKIP remap (sub_82A971B8): match object
    // *(*(0x83DDF890)+292) -- the singleton cell that function itself
    // loads, lis -31778 / lwz -1904 -- mode +4460, phase +5364, and the
    // mode-2 owner id +4524 (255 until a demo owner is registered).
    // Mode 1 is gameplay (sub_82A97400 maps commands itself there and
    // never calls the remap). Mode 3 phase 1 is live match play too:
    // the 2026-12-08 beta-2ce7ab8 log shows it sustained through a
    // match with per-player actions (callers 10/13/22, kind 2 action
    // 1 constantly, kind 9 from caller 10 forced to DEMO_SKIP 16
    // times) and the player could not move -- forcing there was the
    // bug. Caller ids are pitch-player ids, not pad slots: the human
    // controls whichever id the cursor is on, so no caller range is
    // "the human". Only mode 2 is the demo state the remap exists
    // for. The stock remap only produces its demo kinds (8->42,
    // 9->41, 10->43) in mode 2 phase 5 with the owner id matching
    // the caller.
    //
    // The beta-6d352fd logs (2026-12-09, three runs) are exhibition
    // matches -- no Master League, no Match/MatchReplay procedure --
    // and in them the mode 2 stretches sample phase 1 with owner
    // 255, forced stays 0, and no dive kind is generated in mode 2
    // at all (every dive kind logs up to a cap the runs never
    // reached; the only ones seen are mode 1 and mode 3 phase 1).
    // Mode 3 phase 4, forced by the previous build on the strength
    // of one sampled line, never occurs in these runs, and its
    // remap table is MOVE_SLOW/MOVE_NORMAL -- a movement context.
    // That forcing is gone. What remains, in replay_skip.h: the
    // stock mapping for a dive kind left unchanged in mode 2, and
    // -- the path that can actually fire -- a live START/A press in
    // mode 2 answered with DEMO_SKIP in the command mapper below,
    // since the human's press never becomes a command there.
    struct LockGate
    {
        uint32_t object = 0;
        uint32_t mode = 0xDEADDEADu;
        uint32_t phase = 0xDEADDEADu;
        uint32_t owner = 0xDEADDEADu;
        bool demo = false;
    };

    LockGate Gate()
    {
        LockGate gate;
        const uint32_t match = Word(0x83DDF890u);
        const uint32_t object = EdgeReadable(match) ? Word(match + 292) : 0;
        if (!EdgeReadable(object)) return gate;
        gate.object = object;
        gate.mode = Word(object + 4460);
        gate.phase = Word(object + 5364);
        gate.owner = Word(object + 4524);
        gate.demo = gate.mode == 2;
        return gate;
    }

    // Every mode/phase/owner change, logged as it happens. The
    // sampled lines cannot say when a replay started or ended, or
    // what state a press landed in; transitions plus the press-edge
    // lines below can, in one run.
    void NoteState(const LockGate& gate)
    {
        static std::mutex mutex;
        static std::atomic<uint32_t> lastMode{ 0xDEADDEADu },
            lastPhase{ 0xDEADDEADu }, lastOwner{ 0xDEADDEADu };
        if (gate.mode == lastMode.load(std::memory_order_relaxed) &&
            gate.phase == lastPhase.load(std::memory_order_relaxed) &&
            gate.owner == lastOwner.load(std::memory_order_relaxed))
            return;
        std::lock_guard<std::mutex> lock(mutex);
        if (gate.mode == lastMode.load(std::memory_order_relaxed) &&
            gate.phase == lastPhase.load(std::memory_order_relaxed) &&
            gate.owner == lastOwner.load(std::memory_order_relaxed))
            return;
        const uint32_t wasMode = lastMode.load(std::memory_order_relaxed);
        const uint32_t wasPhase = lastPhase.load(std::memory_order_relaxed);
        const uint32_t wasOwner = lastOwner.load(std::memory_order_relaxed);
        if (Probes() && gate.demo && wasMode != 2)
            Here().demoEntries.fetch_add(1, std::memory_order_relaxed);
        LOGI("replaycensus: [%s] state mode %u phase %u owner %u (was "
             "%u/%u/%u, remap calls %llu dive-in-mode2 %llu forced %llu "
             "injected %llu pad edges %llu)",
             replay_skip::ContextName(Context()), gate.mode, gate.phase,
             gate.owner, wasMode, wasPhase, wasOwner,
             (unsigned long long)gRemapCalls.load(std::memory_order_relaxed),
             (unsigned long long)gDiveMode2.load(std::memory_order_relaxed),
             (unsigned long long)gRemapForced.load(std::memory_order_relaxed),
             (unsigned long long)gInjected.load(std::memory_order_relaxed),
             (unsigned long long)gPadEdges.load(std::memory_order_relaxed));
        lastMode.store(gate.mode, std::memory_order_relaxed);
        lastPhase.store(gate.phase, std::memory_order_relaxed);
        lastOwner.store(gate.owner, std::memory_order_relaxed);
        if (Probes() && gate.demo != (wasMode == 2))
            LogCensus("demo state change");
    }

    // A fresh START/A press on the live pad, edge-detected. The
    // mapper runs thousands of times a second in a match, so the pad
    // is read at most every 8 ms; Buttons() does not consume the
    // look accumulator the way Poll() does. Every edge is logged
    // with the match state it landed in, injected or not.
    // The latch it arms, answered per player id by the command
    // mapper below (replay_skip::SkipLatch).
    replay_skip::SkipLatch gSkipLatch;
    replay_skip::GateForce gGateForce;
    std::mutex gSkipLatchMutex;

    void WriteGate(const LockGate& gate, uint32_t phase, uint32_t owner)
    {
        if (!EdgeReadable(gate.object)) return;
        *GuestPtr<be32>(gate.object + 5364) = phase;
        *GuestPtr<be32>(gate.object + 4524) = owner;
    }

    // Wide snapshot of the match object around the mode/phase/owner
    // fields, logged at replay entry and on a skip press. If holding
    // the control state still draws no Skip/Replay Control prompt,
    // the official-match restriction flag is one of these words and
    // an exhibition run's snapshot names it by difference.
    void Snapshot(const LockGate& gate, const char* why)
    {
        if (!EdgeReadable(gate.object)) return;
        LOGI("replaycensus: snapshot %s mode %u phase %u owner %u "
             "4456=%u 4520=%u 4528=%u 5360=%u 5368=%u 5772=%u 5776=%u "
             "5829=%u 5830=%u 5831=%u 5832=%u",
             why, gate.mode, gate.phase, gate.owner,
             Word(gate.object + 4456), Word(gate.object + 4520),
             Word(gate.object + 4528), Word(gate.object + 5360),
             Word(gate.object + 5368), Word(gate.object + 5772),
             Word(gate.object + 5776),
             uint32_t(*GuestPtr<uint8_t>(gate.object + 5829)),
             uint32_t(*GuestPtr<uint8_t>(gate.object + 5830)),
             uint32_t(*GuestPtr<uint8_t>(gate.object + 5831)),
             uint32_t(*GuestPtr<uint8_t>(gate.object + 5832)));
    }

    bool SkipPressEdge(const LockGate& gate, bool assist)
    {
        static std::mutex mutex;
        static replay_skip::PressEdge edge;
        static std::atomic<int64_t> lastPollMs{ 0 };
        const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count();
        if (now - lastPollMs.load(std::memory_order_relaxed) < 8)
            return false;
        std::lock_guard<std::mutex> lock(mutex);
        if (now - lastPollMs.load(std::memory_order_relaxed) < 8)
            return false;
        lastPollMs.store(now, std::memory_order_relaxed);
#ifdef PES17_ANDROID
        const uint16_t buttons = android::input::Buttons(0);
        const bool down = (buttons & (android::input::kStart | android::input::kA)) != 0;
#else
        const bool down = false;
#endif
        if (!edge.Update(down)) return false;
        if (Probes())
        {
            const uint64_t edges =
                gPadEdges.fetch_add(1, std::memory_order_relaxed) + 1;
            Here().presses.fetch_add(1, std::memory_order_relaxed);
            if (gate.demo)
                Here().pressesDemo.fetch_add(1, std::memory_order_relaxed);
            LOGI("replaycensus: [%s] START/A press #%llu in match mode %u "
                 "phase %u owner %u%s",
                 replay_skip::ContextName(Context()),
                 (unsigned long long)edges, gate.mode, gate.phase, gate.owner,
                 gate.demo ? " (demo: DEMO_SKIP latch armed)" : " (not demo)");
            if (gate.demo) Snapshot(gate, "press");
        }
        if (assist && gate.demo)
        {
            std::lock_guard<std::mutex> latchLock(gSkipLatchMutex);
            gSkipLatch.Arm(now);
        }
        return true;
    }
}

// The score cheat's probe (score_probe.h): log-only, always on like
// the replay census, read-only. Four times a second it scans the
// match object (16 KB), its holder (4 KB), a static window around
// the match singleton cell (128 KB) and the heap objects the match
// object's first 8 KB point at (up to 32, 2 KB each, named by the
// offset holding the pointer), watching for score-shaped increments
// and separating the ones that only happen around a goal -- live
// play entering the mode 2 demo state -- from the clock and the
// match counters. One match with a goal or two each way, second
// half included, names the home and away fields; the cheat waits
// for that verdict and writes nothing until then.
namespace scoreprobe
{
    constexpr uint32_t kObjectRegion = 0, kHolderRegion = 1,
                       kStaticRegion = 2, kFirstPtrRegion = 3;
    constexpr uint32_t kObjectWords = 4096, kHolderWords = 1024,
                       kStaticWords = 32768, kPtrWords = 512;
    constexpr uint32_t kStaticBase = 0x83DD0000u;
    constexpr uint32_t kHeapBase = 0x84100000u, kHeapEnd = 0xA0000000u;
    constexpr uint32_t kMaxPtrs = 32;

    score_probe::Probe gProbe;
    std::mutex gMutex;
    uint32_t gWords[kStaticWords];
    uint32_t gTag[score_probe::kMaxRegions]{}; // holding offset, ptr regions
    uint32_t gPrevMode = 0;

    struct PtrSlot
    {
        uint32_t offset = 0;
        int64_t lastSeenMs = 0;
        bool used = false;
    };
    PtrSlot gPtrs[kMaxPtrs];

    void RegionName(uint32_t id, char* out, size_t cap)
    {
        if (id == kObjectRegion)
            std::snprintf(out, cap, "object");
        else if (id == kHolderRegion)
            std::snprintf(out, cap, "holder");
        else if (id == kStaticRegion)
            std::snprintf(out, cap, "static");
        else
            std::snprintf(out, cap, "ptr@object+%u", gTag[id]);
    }

    void LogChange(const char* what, const score_probe::Change& change,
                   uint32_t mode)
    {
        char name[32];
        RegionName(change.region, name, sizeof name);
        LOGI("scoreprobe: %s %s [%08X]+%u lane %u %u->%u (mode %u, [%s])",
             what, name, gProbe.RegionAddress(change.region),
             change.word * 4 + change.lane, change.lane, change.from,
             change.to, mode,
             replay_skip::ContextName(replayprobe::Context()));
    }

    void LogCandidates(const char* why, const replayprobe::LockGate& gate)
    {
        score_probe::Candidate candidates[24]{};
        const uint32_t found = gProbe.Candidates(candidates, 24);
        LOGI("scoreprobe: candidates %s (mode %u phase %u, object %08X, "
             "[%s], top %u)",
             why, gate.mode, gate.phase, gate.object,
             replay_skip::ContextName(replayprobe::Context()), found);
        for (uint32_t i = 0; i < found; i++)
        {
            const score_probe::Candidate& c = candidates[i];
            char name[32];
            RegionName(c.region, name, sizeof name);
            LOGI("scoreprobe: candidate #%u %s [%08X]+%u lane %u value %u "
                 "goal-inc %u live-inc %u",
                 i + 1, name, gProbe.RegionAddress(c.region),
                 c.word * 4 + c.lane, c.lane, c.value, c.goalInc,
                 c.liveInc);
        }
    }

    void ScanRegion(uint32_t id, uint32_t address, uint32_t words,
                    uint32_t mode, int64_t nowMs)
    {
        if (!EdgeReadable(address)) return;
        // Pointed-to regions rebase silently: their targets churn
        // with the title's allocations and would flood the log.
        if (gProbe.SetRegion(id, address, words) && id < kFirstPtrRegion)
        {
            char name[32];
            RegionName(id, name, sizeof name);
            LOGI("scoreprobe: region %s based at %08X (%u words)", name,
                 address, words);
        }
        for (uint32_t i = 0; i < words; i++)
            gWords[i] = uint32_t(*GuestPtr<be32>(address + i * 4));
        if (id == kObjectRegion)
        {
            // The replay assist's own fields: mode, phase and the two
            // owner ids move under our hands, not the title's score.
            gWords[4460 / 4] = gWords[5364 / 4] = gWords[4524 / 4] =
                gWords[5776 / 4] = 0;
        }
        score_probe::Change changes[64]{};
        const uint32_t logged =
            gProbe.Scan(id, gWords, words, mode, nowMs, changes, 64);
        const uint32_t shown = logged < 64 ? logged : 64;
        for (uint32_t i = 0; i < shown; i++)
            LogChange(changes[i].reset ? "reset" : "goal-window increment",
                      changes[i], mode);
        if (logged > shown)
            LOGI("scoreprobe: %u more changes this scan", logged - shown);
    }

    void Tick(const replayprobe::LockGate& gate)
    {
        static std::atomic<int64_t> lastMs{ 0 };
        const int64_t nowMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count();
        int64_t last = lastMs.load(std::memory_order_relaxed);
        if (nowMs - last < 250 ||
            !lastMs.compare_exchange_strong(last, nowMs,
                                            std::memory_order_relaxed))
            return;
        std::unique_lock<std::mutex> lock(gMutex, std::try_to_lock);
        if (!lock.owns_lock() || !EdgeReadable(gate.object)) return;
        static std::atomic<int> announced{ 0 };
        if (announced++ == 0)
            LOGI("scoreprobe: active (match object, holder, static window "
                 "and pointed-to heap objects scanned 4x/s, goal-window "
                 "increments separated from live ones, log-only; see "
                 "score_probe.h)");

        const uint32_t holder = replayprobe::Word(0x83DDF890u);
        if (gate.mode >= 1 && gate.mode <= 3)
        {
            // Pointers first, off the object words before the buffer
            // is reused for the other regions.
            uint32_t ptrOffsets[kMaxPtrs], ptrTargets[kMaxPtrs];
            uint32_t ptrCount = 0;
            for (uint32_t i = 0; i < 2048 && ptrCount < kMaxPtrs; i++)
            {
                const uint32_t target =
                    replayprobe::Word(gate.object + i * 4);
                if (target < kHeapBase || target > kHeapEnd - kPtrWords * 4 ||
                    (target & 3) != 0)
                    continue;
                if (target >= gate.object &&
                    target < gate.object + kObjectWords * 4)
                    continue;
                bool seen = false;
                for (uint32_t j = 0; j < ptrCount; j++)
                    seen = seen || ptrTargets[j] == target;
                if (seen) continue;
                ptrOffsets[ptrCount] = i * 4;
                ptrTargets[ptrCount] = target;
                ptrCount++;
            }

            ScanRegion(kObjectRegion, gate.object, kObjectWords, gate.mode,
                       nowMs);
            if (EdgeReadable(holder))
                ScanRegion(kHolderRegion, holder, kHolderWords, gate.mode,
                           nowMs);
            ScanRegion(kStaticRegion, kStaticBase, kStaticWords, gate.mode,
                       nowMs);

            for (uint32_t p = 0; p < ptrCount; p++)
            {
                uint32_t slot = kMaxPtrs;
                for (uint32_t s = 0; s < kMaxPtrs; s++)
                    if (gPtrs[s].used && gPtrs[s].offset == ptrOffsets[p])
                        slot = s;
                if (slot == kMaxPtrs)
                    for (uint32_t s = 0; s < kMaxPtrs; s++)
                        if (!gPtrs[s].used) { slot = s; break; }
                if (slot == kMaxPtrs) break;
                gPtrs[slot] = PtrSlot{ ptrOffsets[p], nowMs, true };
                const uint32_t region = kFirstPtrRegion + slot;
                gTag[region] = ptrOffsets[p];
                ScanRegion(region, ptrTargets[p], kPtrWords, gate.mode,
                           nowMs);
            }
            for (uint32_t s = 0; s < kMaxPtrs; s++)
            {
                if (!gPtrs[s].used || nowMs - gPtrs[s].lastSeenMs < 30000)
                    continue;
                gProbe.ClearRegion(kFirstPtrRegion + s);
                gPtrs[s].used = false;
            }
        }

        score_probe::Change marked[128]{};
        const uint32_t markedCount =
            gProbe.NoteMode(gate.mode, nowMs, marked, 128);
        const uint32_t shown = markedCount < 128 ? markedCount : 128;
        for (uint32_t i = 0; i < shown; i++)
            LogChange("goal-window increment", marked[i], gate.mode);
        if (markedCount > shown)
            LOGI("scoreprobe: %u more goal-window increments",
                 markedCount - shown);

        const bool enteredDemo =
            gate.mode == 2 && (gPrevMode == 1 || gPrevMode == 3);
        const bool leftDemo = gPrevMode == 2 && gate.mode != 2;
        const bool leftMatch = gPrevMode >= 1 && gPrevMode <= 3 &&
                               (gate.mode < 1 || gate.mode > 3);
        if (enteredDemo) LogCandidates("at replay entry", gate);
        else if (leftDemo) LogCandidates("at replay exit", gate);
        else if (leftMatch) LogCandidates("leaving the match", gate);
        gPrevMode = gate.mode;
    }
}

GUEST_HOOK(82A92210)
{
    // No static of its own: On() is the live load, like every other
    // replay hook, so this edge widens and narrows with the switch.
    if (!replayprobe::On())
    {
        GUEST_ORIG(82A92210)(ctx, base);
        return;
    }
    const uint32_t holder = ctx.r3.u32;
    const uint32_t bit = ctx.r4.u32;
    const uint32_t depth = ctx.r5.u32;
    // The record and its head, read before the test so the fired-edge
    // bookkeeping names the slots the test itself saw. Anything that does
    // not look like a record leaves the original answer alone.
    uint32_t record = 0;
    int32_t head = -1;
    if (depth <= 97 && bit <= 31 && EdgeReadable(holder))
    {
        record = uint32_t(*GuestPtr<be32>(holder));
        if (EdgeReadable(record) && EdgeReadable(record + 2000))
            head = int32_t(uint32_t(*GuestPtr<be32>(record + 2000)));
        if (head < 0 || head >= 100) record = 0;
    }
    GUEST_ORIG(82A92210)(ctx, base);
    if (!record) return;
    if (ctx.r3.u32 != 0)
    {
        if (replayprobe::Probes())
            replayprobe::gEdgeHits.fetch_add(1, std::memory_order_relaxed);
        EdgeNoteFired(record, bit, EdgeSlot(head, depth), head);
        return;
    }
    // One slot deeper: the same test, asked about the previous frame.
    ctx.r3.u64 = holder;
    ctx.r4.u64 = bit;
    ctx.r5.u64 = depth + 1;
    GUEST_ORIG(82A92210)(ctx, base);
    if (ctx.r3.u32 == 0) return;
    const int32_t slot = EdgeSlot(head, depth + 1);
    if (EdgeAlreadyFired(record, bit, slot, head))
    {
        ctx.r3.u64 = 0;
        return;
    }
    EdgeNoteFired(record, bit, slot, head);
    const uint64_t fired = replayprobe::Probes()
        ? replayprobe::gWideFired.fetch_add(1, std::memory_order_relaxed) + 1
        : 0;
    if (fired && (fired <= 20 || fired % 100 == 0))
        LOGI("replayprobe: widened edge fired #%llu (bit %u depth %u head %d)",
             (unsigned long long)fired, bit, depth, head);
    ctx.r3.u64 = 1;
}

// CheckPadInput, the flow scripts' input bind (sub_8317C1E8): r3 is the
// script argument block, floats at +4 player, +8 mode (0 press edge,
// 1 level, 2 release edge), +12 button bit, +16 depth; the records hang
// off *( *(r3) + 72 ), 2004 bytes each. Logged with the ring slots the
// query spans, so a replay run shows whether the script asks, for which
// bit, and what the ring held when it asked.
GUEST_HOOK(8317C1E8)
{
    if (!replayprobe::Probes())
    {
        GUEST_ORIG(8317C1E8)(ctx, base);
        return;
    }
    const bool assist = replayprobe::On();
    const uint32_t args = ctx.r3.u32;
    const int32_t player = replayprobe::ArgInt(args, 4);
    const int32_t mode = replayprobe::ArgInt(args, 8);
    const int32_t bit = replayprobe::ArgInt(args, 12);
    const int32_t depth = replayprobe::ArgInt(args, 16);
    uint32_t record = 0;
    int32_t head = -1;
    uint32_t slot = 0xDEADDEADu, older = 0xDEADDEADu;
    if (player >= 0 && player < 24 && depth >= 0 && depth <= 98)
    {
        const uint32_t scriptCtx = replayprobe::Word(args);
        const uint32_t records = replayprobe::Word(scriptCtx + 72);
        if (EdgeReadable(records))
        {
            record = records + uint32_t(player) * 2004;
            head = replayprobe::Head(record);
            slot = replayprobe::SlotWord0(record, head, uint32_t(depth));
            older = replayprobe::SlotWord0(record, head, uint32_t(depth) + 1);
        }
    }
    GUEST_ORIG(8317C1E8)(ctx, base);
    const uint32_t result = ctx.r3.u32;
    const uint64_t calls = replayprobe::gPadCalls.fetch_add(1, std::memory_order_relaxed) + 1;
    const uint64_t hits = result ? replayprobe::gPadHits.fetch_add(1, std::memory_order_relaxed) + 1
                                 : replayprobe::gPadHits.load(std::memory_order_relaxed);
    replayprobe::Here().padCalls.fetch_add(1, std::memory_order_relaxed);
    if (result)
        replayprobe::Here().padHits.fetch_add(1, std::memory_order_relaxed);
    static std::atomic<int64_t> lastLog{ 0 };
    if ((result && hits <= 100) ||
        (assist && replayprobe::Sample(lastLog, 4)))
        LOGI("replayprobe: CheckPadInput mode %d player %d bit %d depth %d -> %u "
             "(head %d slot %08X older %08X%s, calls %llu hits %llu)",
             mode, player, bit, depth, result, head, slot, older,
             (older & 0x80000000u) ? " veto" : "", (unsigned long long)calls,
             (unsigned long long)hits);
}

// The ring push for one record (sub_82A8E6D8: records base in r3, player
// in r4): advances the head and leaves the new slot as 0x80000000 for the
// fill step. The slot being left says whether the fill ever ran: marker
// still set means nobody filled it, button bits mean live input entered
// the ring. That distinction is the whole question during a replay.
GUEST_HOOK(82A8E6D8)
{
    if (!replayprobe::Probes())
    {
        GUEST_ORIG(82A8E6D8)(ctx, base);
        return;
    }
    const uint32_t records = ctx.r3.u32;
    const int32_t player = int32_t(ctx.r4.u32);
    uint32_t previous = 0xDEADDEADu;
    int32_t head = -1;
    if (player >= 0 && player < 24 && EdgeReadable(records))
    {
        const uint32_t record = records + uint32_t(player) * 2004;
        head = replayprobe::Head(record);
        previous = replayprobe::SlotWord0(record, head, 0);
    }
    GUEST_ORIG(82A8E6D8)(ctx, base);
    const uint64_t calls = replayprobe::gPushCalls.fetch_add(1, std::memory_order_relaxed) + 1;
    const bool filled = previous != 0xDEADDEADu && !(previous & 0x80000000u);
    const bool buttons = (previous & 0x7FFFFFFFu) != 0;
    if (filled) replayprobe::gPushFilled.fetch_add(1, std::memory_order_relaxed);
    const uint64_t withButtons =
        buttons ? replayprobe::gPushButtons.fetch_add(1, std::memory_order_relaxed) + 1
                : replayprobe::gPushButtons.load(std::memory_order_relaxed);
    if ((buttons && withButtons <= 200) || calls % 2400 == 0)
        LOGI("replayprobe: ring push player %d head %d previous slot %08X%s "
             "(pushes %llu filled %llu with-buttons %llu)",
             player, head, previous,
             previous == 0x80000000u ? " unfilled-marker" : filled ? " filled" : "",
             (unsigned long long)calls,
             (unsigned long long)replayprobe::gPushFilled.load(std::memory_order_relaxed),
             (unsigned long long)withButtons);
    if (calls % 7200 == 0)
        LOGI("replayprobe: summary pad calls %llu hits %llu, pushes %llu filled %llu "
             "with-buttons %llu, edge hits %llu widened fired %llu",
             (unsigned long long)replayprobe::gPadCalls.load(std::memory_order_relaxed),
             (unsigned long long)replayprobe::gPadHits.load(std::memory_order_relaxed),
             (unsigned long long)calls,
             (unsigned long long)replayprobe::gPushFilled.load(std::memory_order_relaxed),
             (unsigned long long)withButtons,
             (unsigned long long)replayprobe::gEdgeHits.load(std::memory_order_relaxed),
             (unsigned long long)replayprobe::gWideFired.load(std::memory_order_relaxed));
}

// Official Competition Settings > Feature Restrictions
// (sub_831B5318: match singleton in r3, restriction answer back in
// r3). The menu writes bit 30 of the system-data word at buffer
// +0x15E04 and copies it to singleton byte +232; load paths copy it
// again. The stock getter then chooses by singleton +40 (match type):
// some types return byte +232, others tail into the byte +231 getter,
// and the rest return 0. That match-type choice is why Master League
// and competition matches can stay restricted -- no cutscene skip, no
// guest pause, no GP -- while the menu itself reads OFF. The supplied
// skip-replay APK patches this one guest function to answer 0 before
// that switch; no dex knob, setting default, remap or command-mapper
// change is in it. Our own hook does the same only while the assist
// is on, and logs the caller, match type, both restriction bytes and
// the saved menu bit so one run names every consumer it clears.
// Assist off calls the original untouched.
GUEST_HOOK(831B5318)
{
    const bool assist = replayprobe::On();
    if (!replayprobe::Probes())
    {
        ctx.r3.u64 = replay_skip::FeatureRestrictionsAnswer(assist, 0);
        return;
    }
    const uint32_t singleton = ctx.r3.u32;
    const uint32_t caller = uint32_t(ctx.lr);
    uint32_t matchType = 0xDEADDEADu, byte231 = 0xDEADDEADu,
             byte232 = 0xDEADDEADu;
    if (EdgeReadable(singleton))
    {
        matchType = replayprobe::Word(singleton + 40);
        byte231 = uint32_t(*GuestPtr<uint8_t>(singleton + 231));
        byte232 = uint32_t(*GuestPtr<uint8_t>(singleton + 232));
    }
    const uint32_t systemObject = replayprobe::Word(0x83E1F41Cu);
    const uint32_t systemBuffer =
        EdgeReadable(systemObject) ? replayprobe::Word(systemObject + 52) : 0;
    const uint32_t menuWord =
        EdgeReadable(systemBuffer)
            ? replayprobe::Word(systemBuffer + 0x15E04u)
            : 0xDEADDEADu;
    const uint32_t menuBit =
        menuWord == 0xDEADDEADu ? menuWord : (menuWord >> 30) & 1u;

    uint32_t stock = 0;
    if (!assist)
    {
        GUEST_ORIG(831B5318)(ctx, base);
        stock = ctx.r3.u32 & 0xFFu;
    }
    const uint32_t answer =
        replay_skip::FeatureRestrictionsAnswer(assist, stock);
    ctx.r3.u64 = answer;

    const uint64_t calls =
        replayprobe::gRestrictionCalls.fetch_add(1, std::memory_order_relaxed) + 1;
    const bool cleared = assist && (byte231 != 0 || byte232 != 0);
    if (cleared)
        replayprobe::gRestrictionCleared.fetch_add(1, std::memory_order_relaxed);
    if (calls <= 64 || cleared || calls % 512 == 0)
    {
        const replayprobe::LockGate gate = replayprobe::Gate();
        LOGI("replaycensus: [%s] feature restrictions call #%llu from %08X "
             "match-type %u bytes231/232 %u/%u menu-bit %u assist %u "
             "stock %u answer %u (match mode %u phase %u owner %u, "
             "cleared %llu)",
             replay_skip::ContextName(replayprobe::Context()),
             (unsigned long long)calls, caller, matchType, byte231, byte232,
             menuBit, assist ? 1u : 0u, stock, answer, gate.mode, gate.phase,
             gate.owner,
             (unsigned long long)replayprobe::gRestrictionCleared.load(
                 std::memory_order_relaxed));
    }
}

// The DEMO_SKIP remap itself (sub_82A971B8: caller id in r3, pointer
// to the action kind in r4; kinds 8/9/10 are the dive-class actions).
// Stock converts 8->42, 9->41, 10->43 only in mode 2 phase 5 with
// match+4524 == r3, and table kinds in mode 3; every other state
// returns the kind unchanged. With the assist on, a dive kind the
// stock remap left unchanged in demo mode 2 takes its stock mapping
// here (never all 42: kind 9 forced to 42 in live mode 3 play froze
// movement on device). Gameplay (modes 1 and 3) is never forced, and
// a kind the stock remap converted is never overridden. In the
// beta-6d352fd logs this never fires -- no dive kind is generated in
// mode 2 -- which is why the mapper below also watches the live pad.
// Every dive kind and a 2/s sample of the rest are logged with
// mode/phase/owner.
GUEST_HOOK(82A971B8)
{
    const bool assist = replayprobe::On();
    const uint32_t caller = ctx.r3.u32;
    const uint32_t kindPtr = ctx.r4.u32;
    const uint32_t kindIn = replayprobe::Word(kindPtr);
    const replayprobe::LockGate gate = replayprobe::Gate();
    GUEST_ORIG(82A971B8)(ctx, base);
    uint32_t kindOut = replayprobe::Word(kindPtr);
    const bool dive = replay_skip::IsDiveClass(kindIn);
    const bool probes = replayprobe::Probes();
    if (probes && dive && gate.demo)
        replayprobe::gDiveMode2.fetch_add(1, std::memory_order_relaxed);
    if (probes && dive)
    {
        replayprobe::Here().remapDive.fetch_add(1, std::memory_order_relaxed);
        if (kindOut != kindIn)
            replayprobe::Here().remapConverted.fetch_add(
                1, std::memory_order_relaxed);
    }
    bool forced = false;
    if (replay_skip::ForceRemap(assist, gate.mode, kindIn, kindOut) &&
        EdgeReadable(kindPtr))
    {
        kindOut = replay_skip::StockDemoKind(kindIn);
        *GuestPtr<be32>(kindPtr) = kindOut;
        forced = true;
        if (probes)
            replayprobe::gRemapForced.fetch_add(1, std::memory_order_relaxed);
    }
    if (!probes) return;
    const uint64_t calls =
        replayprobe::gRemapCalls.fetch_add(1, std::memory_order_relaxed) + 1;
    static std::atomic<int64_t> lastLog{ 0 };
    static std::atomic<uint64_t> diveLogs{ 0 };
    if ((dive && diveLogs.fetch_add(1, std::memory_order_relaxed) < 200) ||
        (assist && replayprobe::Sample(lastLog, 2)))
        LOGI("replaycensus: [%s] remap caller %u kind %u -> %u (match mode %u phase %u "
             "owner %u%s, remap calls %llu forced %llu)",
             replay_skip::ContextName(replayprobe::Context()), caller, kindIn, kindOut, gate.mode, gate.phase, gate.owner,
             forced ? ", DEMO_SKIP forced" : "", (unsigned long long)calls,
             (unsigned long long)replayprobe::gRemapForced.load(
                 std::memory_order_relaxed));
}

// The command mapper above the remap (sub_82A97400: player in r4,
// action index in r5, kind back in r3). Mode 1 maps gameplay commands
// itself; other modes fall through to the remap. This hook is where
// the live pad is watched: the mapper runs constantly through a
// match, including the mode 2 demo stretches, so a fresh START/A
// press there can be answered with DEMO_SKIP even though the title
// generates no dive kind for the human in that state. One press arms
// the latch, which answers each player id once (the coinciding call
// may belong to a CPU player); a button held into the replay arms
// nothing, and modes 1 and 3 (live play) are never answered differently. State
// transitions and every press edge are logged, so one run shows
// what state the replay was in, whether the press was seen, whether
// DEMO_SKIP was injected, and whether the state then changed.
GUEST_HOOK(82A97400)
{
    const bool assist = replayprobe::On();
    const uint32_t player = ctx.r4.u32;
    const uint32_t action = ctx.r5.u32;
    const replayprobe::LockGate gate = replayprobe::Gate();
    const bool probes = replayprobe::Probes();
    // State transitions stay logged in release: one line per change is
    // what makes a replay/pause bug report readable. The census and
    // score scan behind Probes() are the expensive parts.
    replayprobe::NoteState(gate);
    if (probes) scoreprobe::Tick(gate);
    replayprobe::SkipPressEdge(gate, assist); // arms the latch on a press
    {
        // Hold the replay-control state for the whole mode 2 stretch,
        // from entry, with a stable owner: forcing phase 5 only after
        // the press, with the owner cycling through mapped players,
        // drew no prompt and skipped nothing on device
        // (beta-bf92438). The originals go back when mode 2 ends
        // (replay_skip::GateForce).
        std::lock_guard<std::mutex> latchLock(replayprobe::gSkipLatchMutex);
        replayprobe::gGateForce.NoteMode(gate.mode);
        if (assist && gate.demo && !replayprobe::gGateForce.active)
        {
            if (probes) replayprobe::Snapshot(gate, "replay entry");
            replayprobe::gGateForce.Arm(gate.mode, gate.phase, gate.owner);
            if (probes)
                LOGI("replaycensus: DEMO_SKIP control state held phase %u->%u "
                     "owner %u->%u for the replay",
                     gate.phase, replay_skip::kControlPhase, gate.owner,
                     replayprobe::gGateForce.HeldOwner());
        }
        if (replayprobe::gGateForce.Hold(assist, gate.mode, gate.phase))
            replayprobe::WriteGate(gate, replay_skip::kControlPhase,
                                   replayprobe::gGateForce.HeldOwner());
        else if (replayprobe::gGateForce.active)
        {
            const uint32_t phase = replayprobe::gGateForce.phase;
            const uint32_t owner = replayprobe::gGateForce.owner;
            if (!assist && gate.demo &&
                replayprobe::gGateForce.Restore(gate.mode, gate.phase))
            {
                replayprobe::WriteGate(gate, phase, owner);
                if (probes) LOGI("replaycensus: DEMO_SKIP control state restored "
                     "phase %u owner %u (assist off)",
                     phase, owner);
            }
            else if (gate.mode != 2 || gate.phase != phase)
            {
                // Mode ended, or the title moved the phase itself
                // (corner/half/full-time demo advancing): release
                // without writing over its move.
                replayprobe::gGateForce.Restore(gate.mode, gate.phase);
                if (probes) LOGI("replaycensus: DEMO_SKIP control state released "
                     "(was phase %u owner %u, now mode %u phase %u)",
                     phase, owner, gate.mode, gate.phase);
            }
        }
    }
    GUEST_ORIG(82A97400)(ctx, base);
    uint32_t kind = ctx.r3.u32;
    bool injected = false;
    const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count();
    bool answer = false;
    {
        std::lock_guard<std::mutex> latchLock(replayprobe::gSkipLatchMutex);
        answer = replayprobe::gSkipLatch.Answer(assist, gate.mode, player,
                                                nowMs);
    }
    if (answer)
    {
        kind = replay_skip::kDemoSkip;
        ctx.r3.u64 = kind;
        injected = true;
        if (probes)
            replayprobe::gInjected.fetch_add(1, std::memory_order_relaxed);
    }
    if (!probes) return;
    replayprobe::Census& census = replayprobe::Here();
    census.commands.fetch_add(1, std::memory_order_relaxed);
    if (replay_skip::IsDiveClass(kind))
        census.diveKinds.fetch_add(1, std::memory_order_relaxed);
    if (kind == replay_skip::kDemoSkip)
        census.demoSkipKinds.fetch_add(1, std::memory_order_relaxed);
    if (kind == replay_skip::kPause)
        census.pauseKinds.fetch_add(1, std::memory_order_relaxed);
    static std::atomic<int64_t> lastLog{ 0 };
    static std::atomic<uint64_t> diveLogs{ 0 };
    const bool dive = replay_skip::IsDiveClass(kind);
    if (injected || (dive && diveLogs.fetch_add(1, std::memory_order_relaxed) < 100) ||
        (assist && replayprobe::Sample(lastLog, 2)))
        LOGI("replaycensus: [%s] command player %u action %u -> kind %u (match mode %u "
             "phase %u owner %u%s)",
             replay_skip::ContextName(replayprobe::Context()), player, action, kind, gate.mode, gate.phase, gate.owner,
             injected ? ", DEMO_SKIP injected from live pad" : "");
}

// The demo input lock that turned out not to exist on device. The
// ring fill (below) asks the main singleton *(0x83D29A18) (lis -31789
// / lwz -26088) through vtbl+388 whether input is locked. The real
// object (ctor sub_83AA3000, vtbl 0x82319980, slot 388 =
// sub_83AA0B90, which reads byte32 of *(0x83E16C70)) is only installed
// by sub_83AA3080; until then the cell holds the static stub object
// at 0x83D29A44 (lis -31789 / addi -26044, stored back by the
// teardown paths), whose vtbl 0x8204F848 slot 388 is sub_83630298 --
// li r3,0; blr. The 2026-12-08 device log shows exactly that stub
// and an unreadable (null) lock object, so the fill's lock check
// always answers "unlocked" and clearing byte32 could never change
// anything. This hook stays only for a state where the real object
// is installed: in demo modes it answers unlocked, as before.
GUEST_HOOK(83AA0B90)
{
    GUEST_ORIG(83AA0B90)(ctx, base);
    if (ctx.r3.u32 == 0) return;
    const bool assist = replayprobe::On();
    const replayprobe::LockGate gate = replayprobe::Gate();
    if (replayprobe::Probes())
        replayprobe::Here().lockSet.fetch_add(1, std::memory_order_relaxed);
    static std::atomic<int64_t> lastLog{ 0 };
    if (replayprobe::Probes() && replayprobe::Sample(lastLog, 1))
        LOGI("replaycensus: [%s] input lock set (match mode %u phase %u, %s)",
             replay_skip::ContextName(replayprobe::Context()), gate.mode,
             gate.phase,
             gate.demo && assist ? "answering unlocked" : "lock stands");
    if (assist && gate.demo) ctx.r3.u64 = 0;
}

// The ring fill itself (sub_82A8E7A8: record in r3, player in r4).
// It advances the head, zeroes the new slot, then -- player < 8, a
// live device, and the lock check above answering unlocked -- ORs the
// device's action bits into the slot. Log-only now: the slot word
// after the fill, the fill count and the raw lock-object cell, once a
// second, plus the live singleton vtbl+388 target once. That separates
// "fill runs but records no buttons" from "fill never runs in the
// replay" in the same run that tests the forced remap.
GUEST_HOOK(82A8E7A8)
{
    if (!replayprobe::Probes())
    {
        GUEST_ORIG(82A8E7A8)(ctx, base);
        return;
    }
    const uint32_t record = ctx.r3.u32;
    const uint32_t player = ctx.r4.u32;
    const uint32_t singleton = replayprobe::Word(0x83D29A18u);
    const uint32_t vtbl = EdgeReadable(singleton) ? replayprobe::Word(singleton) : 0;
    const uint32_t target = EdgeReadable(vtbl) ? replayprobe::Word(vtbl + 388) : 0;
    if (EdgeReadable(target))
    {
        static std::atomic<bool> announced{ false };
        if (!announced.exchange(true, std::memory_order_relaxed))
            LOGI("replayprobe: main singleton %08X vtbl %08X vtbl+388 -> %08X "
                 "lock object cell %08X",
                 singleton, vtbl, target, replayprobe::Word(0x83E16C70u));
    }
    const replayprobe::LockGate gate = replayprobe::Gate();
    GUEST_ORIG(82A8E7A8)(ctx, base);
    const uint64_t fills =
        replayprobe::gFillCalls.fetch_add(1, std::memory_order_relaxed) + 1;
    static std::atomic<int64_t> lastLog{ 0 };
    if (replayprobe::Sample(lastLog, 1))
    {
        const int32_t head = EdgeReadable(record) ? replayprobe::Head(record) : -1;
        const uint32_t slot =
            head >= 0 ? replayprobe::SlotWord0(record, head, 0) : 0xDEADDEADu;
        LOGI("replayprobe: ring fill player %u head %d slot %08X (match mode %u "
             "phase %u owner %u, fills %llu)",
             player, head, slot, gate.mode, gate.phase, gate.owner,
             (unsigned long long)fills);
    }
}

// Widescreen VFOV diagnostics (PES17_WSDIAG=1, off by default): whether
// the title keeps its authored vertical FOV when PES17_ASPECT widens or
// narrows the cameras (Hor+/Vert+) or derives it from the aspect
// (Vert-) is still open (main.cpp's Widen). Two sampled, log-only hooks
// answer it from one run: the atan-based FOV conversion (sub_82AB52C0,
// angle in f1, divisor in f2, converted angle back in f1 -- the
// character viewer's script classes pass the aspect copy at 0x8236E784
// as that divisor) and the display singleton's GetAspect
// (sub_831B4F60, self in r3, aspect back in f1: the camera module's
// source, 0x8203F618, or the width/height fields when byte +12 is
// set). Args, return and caller are logged, nothing is changed: no
// camera field is overwritten and 0x8203765C -- a squared-distance
// threshold, not an aspect -- is never patched (title.h). Sampled to
// the first sixteen calls of each and every 600th after, so a match
// does not flood the log; unset, each hook is the original alone.
namespace wsdiag
{
    bool On()
    {
        static const bool on = env::Flag("PES17_WSDIAG");
        if (on)
        {
            static std::atomic<int> announced{ 0 };
            if (announced++ == 0)
                LOGI("wsdiag: active (FOV conversion sub_82AB52C0 and GetAspect "
                     "sub_831B4F60, sampled log-only; see pes_hooks.cpp)");
        }
        return on;
    }

    bool Sample(std::atomic<uint64_t>& counter, uint64_t& call)
    {
        call = counter.fetch_add(1, std::memory_order_relaxed) + 1;
        return call <= 16 || call % 600 == 0;
    }
}

GUEST_HOOK(82AB52C0)
{
    if (!wsdiag::On())
    {
        GUEST_ORIG(82AB52C0)(ctx, base);
        return;
    }
    const double angle = ctx.f1.f64, divisor = ctx.f2.f64;
    const uint32_t caller = uint32_t(ctx.lr);
    GUEST_ORIG(82AB52C0)(ctx, base);
    static std::atomic<uint64_t> calls{ 0 };
    uint64_t call = 0;
    if (wsdiag::Sample(calls, call))
        LOGI("wsdiag: FOV conversion #%llu f1 %.6f f2 %.6f -> f1 %.6f (caller %08X)",
             (unsigned long long)call, angle, divisor, ctx.f1.f64, caller);
}

GUEST_HOOK(831B4F60)
{
    if (!wsdiag::On())
    {
        GUEST_ORIG(831B4F60)(ctx, base);
        return;
    }
    const uint32_t self = ctx.r3.u32;
    const uint32_t caller = uint32_t(ctx.lr);
    GUEST_ORIG(831B4F60)(ctx, base);
    static std::atomic<uint64_t> calls{ 0 };
    uint64_t call = 0;
    if (wsdiag::Sample(calls, call))
    {
        // The fields GetAspect itself reads, guarded the way the replay
        // probes guard theirs: byte +12 picks width/height (+32/+36)
        // over the aspect constant.
        const bool readable = EdgeReadable(self) && EdgeReadable(self + 36);
        const uint32_t mode = readable ? replayprobe::Word(self + 12) >> 24 : 0xDEADDEADu;
        const uint32_t width = readable ? replayprobe::Word(self + 32) : 0;
        const uint32_t height = readable ? replayprobe::Word(self + 36) : 0;
        LOGI("wsdiag: GetAspect #%llu self %08X mode %u %ux%u -> f1 %.6f (caller %08X)",
             (unsigned long long)call, self, mode, width, height, ctx.f1.f64, caller);
    }
}



// D3D's ring kicks (they store CP_RB_WPTR). See gpu::WaitAfterKick: while kits
// are being composed, the CPU waits for the command processor after each kick,
// so a resolve's write-back lands before the title reuses its memory.
GUEST_HOOK(824164B8)
{
    GUEST_ORIG(824164B8)(ctx, base);
    gpu::WaitAfterKick();
}
GUEST_HOOK(8242CCF8)
{
    GUEST_ORIG(8242CCF8)(ctx, base);
    gpu::WaitAfterKick();
}

// ---- PES17_HEAP_TRACE: what the allocator was asked for, and what it answered ----
//
// The crash this exists for is a SIGSEGV in the title's heap code seconds after
// a goal replay: a load at guest base + 0xFFFFFFFF from a register that held -1.
// Which allocation built that block, how big it was and what the allocator
// answered are what the report needs, and no host-side probe can be relied on
// for them, so the title's own functions are hooked -- by renaming their symbols
// (title.h) -- and each hook leaves five words in a static ring. They run on
// every allocation, so they must not allocate, format, take a lock or touch a
// register: a few relaxed stores and a counter, plus one log line the first time
// a hook runs and then once every kEvery calls, which is the only place a hook
// is allowed to cost anything. crash.cpp prints the ring with write() when the
// process faults.
//
// PES17_HEAP_TRACE=1 turns it on. Unset (or "0"), nothing is recorded and each
// hook calls the original and returns, exactly as before the hook existed.
#if PES17_DIAGNOSTICS
namespace
{
    constexpr unsigned kHeapSlots = 64;      // power of two: the ring's index is masked
    constexpr uint32_t kHeapEvery = 4096;    // power of two: the whole-call summary
    const bool gHeapTrace = env::Flag("PES17_HEAP_TRACE");

    struct HeapSlot
    {
        std::atomic<uint32_t> word[6];       // kind, then a..e
    };
    HeapSlot gHeapRing[kHeapSlots];
    std::atomic<uint32_t> gHeapNext{0};

    // crash.cpp reads these from a signal handler: a lock or a libatomic call
    // there would be the very hang the dump exists to avoid.
    static_assert(std::atomic<uint32_t>::is_always_lock_free);

    struct HeapCounters
    {
        std::atomic<uint32_t> calls{0}, zero{0}, minusOne{0};
    };
    HeapCounters gHeapNew, gHeapAligned, gHeapMessage;

    void HeapRecord(uint32_t kind, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e)
    {
        const uint32_t at = gHeapNext.fetch_add(1, std::memory_order_relaxed);
        HeapSlot& slot = gHeapRing[at & (kHeapSlots - 1)];
        const uint32_t words[5] = { a, b, c, d, e };
        for (int i = 0; i < 5; i++) slot.word[i + 1].store(words[i], std::memory_order_relaxed);
        slot.word[0].store(kind, std::memory_order_relaxed);   // last: a reader that sees the kind sees the words
    }

    // The answer of an allocation hook, counted: -1 and null are the two that
    // put a bad pointer in the title's hands, and they are what the summary
    // line reports beside the call count.
    uint32_t HeapCount(HeapCounters& counters, uint32_t result)
    {
        if (result == 0xFFFFFFFFu) counters.minusOne.fetch_add(1, std::memory_order_relaxed);
        else if (result == 0) counters.zero.fetch_add(1, std::memory_order_relaxed);
        return counters.calls.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    // A guest word, only when the address is one the bank can hold
    // (guest_memory.h: 0x80000000-0xC0000000 is the whole guest space) and is
    // aligned. A hook that read a bad pointer would fault in place of the code
    // it is watching, which looks exactly like the crash being hunted.
    bool HeapReadable(uint32_t address)
    {
        return address >= 0x10000u && address < 0xC0000000u && (address & 3) == 0;
    }

    uint32_t HeapWord(uint8_t* base, uint32_t address)
    {
        return uint32_t(*reinterpret_cast<const be32*>(base + address));
    }

    // The five words 83609818 itself copies to its frame at r1+80: the message
    // id and its four words, behind self+4 -> +4 -> +32. (r5 is not that block
    // at entry -- it is a scratch register the function overwrites; the block is
    // built later from this chain, so this reads the same source it does.)
    bool HeapMessage(uint8_t* base, uint32_t self, uint32_t words[5])
    {
        if (!base || !HeapReadable(self + 4)) return false;
        const uint32_t first = HeapWord(base, self + 4);
        if (!HeapReadable(first + 4)) return false;
        const uint32_t second = HeapWord(base, first + 4);
        if (!HeapReadable(second + 32)) return false;
        const uint32_t block = HeapWord(base, second + 32);
        if (block >= 0xC0000000u - 16 || !HeapReadable(block)) return false;
        for (int i = 0; i < 5; i++) words[i] = HeapWord(base, block + uint32_t(i) * 4);
        return true;
    }
}

// The title's operator new: (size, alignment, tag) in r3/r4/r5, the block in
// r3 on return. The result is read from the context after the original ran, so
// the hook records the real answer instead of guessing it; nothing in the
// context is written, so the caller sees exactly what it would without the hook.
GUEST_HOOK(824AA460)
{
    if (!gHeapTrace)
    {
        GUEST_ORIG(824AA460)(ctx, base);
        return;
    }
    const uint32_t size = ctx.r3.u32, alignment = ctx.r4.u32, tag = ctx.r5.u32;
    const uint32_t from = uint32_t(ctx.lr);
    GUEST_ORIG(824AA460)(ctx, base);
    const uint32_t result = ctx.r3.u32;
    HeapRecord(heaptrace::kNew, size, alignment, tag, result, from);
    const uint32_t calls = HeapCount(gHeapNew, result);
    if (calls == 1)
        LOGI("heapdiag: hook 824AA460 alive (operator new) size=%X align=%X tag=%X -> %08X from %08X",
             size, alignment, tag, result, from);
    else if ((calls & (kHeapEvery - 1)) == 0)
        LOGI("heapdiag: 824AA460 calls=%u zero=%u minus1=%u last size=%X align=%X -> %08X",
             calls, gHeapNew.zero.load(std::memory_order_relaxed),
             gHeapNew.minusOne.load(std::memory_order_relaxed), size, alignment, result);
}

// The aligned allocator behind it: (size, alignment, tag), a header written
// below the block and the pointer returned in r3 (0 when the block could not be
// had). A -1 here is the value the crash notes name as a candidate.
GUEST_HOOK(824C5118)
{
    if (!gHeapTrace)
    {
        GUEST_ORIG(824C5118)(ctx, base);
        return;
    }
    const uint32_t size = ctx.r3.u32, alignment = ctx.r4.u32, tag = ctx.r5.u32;
    const uint32_t from = uint32_t(ctx.lr);
    GUEST_ORIG(824C5118)(ctx, base);
    const uint32_t result = ctx.r3.u32;
    HeapRecord(heaptrace::kAligned, size, alignment, result, from, tag);
    const uint32_t calls = HeapCount(gHeapAligned, result);
    if (calls == 1)
        LOGI("heapdiag: hook 824C5118 alive (aligned alloc) size=%X align=%X tag=%X -> %08X from %08X",
             size, alignment, tag, result, from);
    else if ((calls & (kHeapEvery - 1)) == 0)
        LOGI("heapdiag: 824C5118 calls=%u zero=%u minus1=%u last size=%X align=%X -> %08X",
             calls, gHeapAligned.zero.load(std::memory_order_relaxed),
             gHeapAligned.minusOne.load(std::memory_order_relaxed), size, alignment, result);
}

// The message dispatch/release the presentation path goes through: the object
// in r3, the message id and its four words behind the chain above. Recorded
// before the original runs, because it is the dispatch that provokes the
// allocation the crash is about.
GUEST_HOOK(83609818)
{
    if (!gHeapTrace)
    {
        GUEST_ORIG(83609818)(ctx, base);
        return;
    }
    const uint32_t self = ctx.r3.u32;
    const uint32_t from = uint32_t(ctx.lr);
    uint32_t words[5] = { self, 0, 0, 0, 0 };
    HeapMessage(base, self, words);   // on a broken chain the object stands in for the id
    HeapRecord(heaptrace::kMessage, words[0], words[1], words[2], words[3], words[4]);
    const uint32_t calls = gHeapMessage.calls.fetch_add(1, std::memory_order_relaxed) + 1;
    if (calls == 1)
        LOGI("heapdiag: hook 83609818 alive (message dispatch) id=%08X %08X %08X %08X %08X from %08X",
             words[0], words[1], words[2], words[3], words[4], from);
    else if ((calls & (kHeapEvery - 1)) == 0)
        LOGI("heapdiag: 83609818 calls=%u last id=%08X %08X %08X %08X %08X",
             calls, words[0], words[1], words[2], words[3], words[4]);
    GUEST_ORIG(83609818)(ctx, base);
}

unsigned heaptrace::Snapshot(Entry* out, unsigned max)
{
    if (!out || !max) return 0;
    const uint32_t next = gHeapNext.load(std::memory_order_relaxed);
    unsigned count = 0;
    while (count < max && count < next && count < kHeapSlots)
    {
        const HeapSlot& slot = gHeapRing[(next - 1 - count) & (kHeapSlots - 1)];
        const uint32_t kind = slot.word[0].load(std::memory_order_relaxed);
        if (!kind) break;   // the slot has not been written yet
        Entry& entry = out[count++];
        entry.kind = kind;
        entry.a = slot.word[1].load(std::memory_order_relaxed);
        entry.b = slot.word[2].load(std::memory_order_relaxed);
        entry.c = slot.word[3].load(std::memory_order_relaxed);
        entry.d = slot.word[4].load(std::memory_order_relaxed);
        entry.e = slot.word[5].load(std::memory_order_relaxed);
    }
    return count;
}
#else
unsigned heaptrace::Snapshot(heaptrace::Entry*, unsigned) { return 0; }
#endif

// The match cheats (panel > Cheats), live switches like the rest. The
// guest addresses are the title's own decision points: the foul call is
// made by two functions that do nothing when skipped, the offside check
// answers the offending player's index or 255 for none, and the
// shot-power scale's answer grows by the super-shot factor.
namespace
{
    bool CheatOn(const char* name)
    {
        return env::LiveFlag(env::Live(name));
    }
    bool CheatWave(const char* name)
    {
        static thread_local cheats::Leniency leniency;
        return leniency.Wave(env::LiveReal(name, 0.0));
    }
}

GUEST_HOOK(8273CD90)
{
    if (CheatWave("PES17_NO_FOUL")) return;
    GUEST_ORIG(8273CD90)(ctx, base);
}

GUEST_HOOK(8273E7F0)
{
    if (CheatWave("PES17_NO_FOUL")) return;
    GUEST_ORIG(8273E7F0)(ctx, base);
}

GUEST_HOOK(8273B6A8)
{
    if (CheatWave("PES17_NO_OFFSIDE"))
    {
        ctx.r3.u64 = 255;
        return;
    }
    GUEST_ORIG(8273B6A8)(ctx, base);
}

GUEST_HOOK(828E7368)
{
    GUEST_ORIG(828E7368)(ctx, base);
    ctx.f1.f64 = double(float(ctx.f1.f64 *
        cheats::ShotScale(env::LiveReal("PES17_SUPER_SHOT", 0.0))));
}
