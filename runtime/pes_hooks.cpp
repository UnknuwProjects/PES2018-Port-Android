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
// PES17_REPLAY_EDGE_WIDE=1 (Settings > Controls, off by default) also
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

// Replay-skip assist and diagnostics, on only with the same switch as
// the widened edge below (PES17_REPLAY_EDGE_WIDE=1): the widened edge
// alone did not make replays skippable on device, and the log said
// nothing about why. The switch is NOT log-only: beside the widened
// edge (sub_82A92210) it answers the demo input lock "unlocked" in
// exactly the state where the title's skip remap applies
// (sub_83AA0B90 below), so live pad input reaches the history ring
// during a replay. The probes around those two answer, from one run,
// whether the flow script asks CheckPadInput at all during a replay,
// what it asks for, whether live button bits ever enter the ring, and
// how often the widened edge fires; the probes themselves change no
// answer the title gets.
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
        // Live (Settings > Controls, via the pause panel): loaded on
        // every hook call, so flipping it mid-match arms or disarms the
        // widened edge, the input-lock unlock and the probes together
        // from the next call. The fired-edge memory is left as it is
        // across a flip -- remembering an edge while off cannot happen
        // (the hooks pass through), and stale entries age out of the
        // half-turn window on their own.
        static env::LiveValue& live = env::Live("PES17_REPLAY_EDGE_WIDE");
        const bool on = env::LiveFlag(live);
        if (on)
        {
            static std::atomic<int> announced{ 0 };
            if (announced++ == 0)
                LOGI("replayprobe: active (widened edge, demo input-lock unlock in "
                     "match mode 2 phase 5, CheckPadInput and ring-push counters; "
                     "sampled, see pes_hooks.cpp)");
        }
        return on;
    }

    std::atomic<uint64_t> gPadCalls{ 0 }, gPadHits{ 0 }, gPushCalls{ 0 },
        gPushFilled{ 0 }, gPushButtons{ 0 }, gWideFired{ 0 }, gEdgeHits{ 0 };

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

    // The state where the title's own DEMO_SKIP remap applies
    // (sub_82A971B8): match object *(*(0x83DDF890)+292) -- the singleton
    // cell that function itself loads, lis -31778 / lwz -1904 -- with
    // mode +4460 == 2 and phase +5364 == 5. Mode/phase are match-scene
    // state, not the competition: the remap reads no exhibition/ML/cup
    // field, so this covers every match type alike.
    struct LockGate
    {
        uint32_t mode = 0xDEADDEADu;
        uint32_t phase = 0xDEADDEADu;
        bool unlock = false;
    };

    LockGate Gate()
    {
        LockGate gate;
        const uint32_t match = Word(0x83DDF890u);
        const uint32_t object = EdgeReadable(match) ? Word(match + 292) : 0;
        if (!EdgeReadable(object)) return gate;
        gate.mode = Word(object + 4460);
        gate.phase = Word(object + 5364);
        gate.unlock = gate.mode == 2 && gate.phase == 5;
        return gate;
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
    const uint64_t fired = replayprobe::gWideFired.fetch_add(1, std::memory_order_relaxed) + 1;
    if (fired <= 20 || fired % 100 == 0)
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
    if (!replayprobe::On())
    {
        GUEST_ORIG(8317C1E8)(ctx, base);
        return;
    }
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
    static std::atomic<int64_t> lastLog{ 0 };
    if ((result && hits <= 100) || replayprobe::Sample(lastLog, 4))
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
    if (!replayprobe::On())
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

// The demo input lock: byte32 of the object at *(0x83E16C70) (the cell
// sub_83AADEF8 loads, lis -31767 / lwz 27760; constructor sub_83AADF08
// zeroes byte32, getter sub_82C51390 is lbz 32, setter sub_82C51388 is
// stb 32). While it is set, the history-ring fill (sub_82A8E7A8) zeroes
// every slot and the match module suppresses pending pad actions, so no
// live command is ever generated -- and the DEMO_SKIP command (kind 42,
// remapped from dive-class actions by sub_82A971B8 only in match mode 2,
// phase 5) can never arise. No native code sets the byte; script sets it
// on demo entry and only the pre-pause handler clears it.
//
// The fill reaches the byte through the main singleton *(0x83D29A18)
// (lis -31789 / lwz -26088; setter sub_83AA3080 stores the object
// sub_83AA3000 constructs there) and its vtbl+388. That slot is
// sub_83AA0B90: the constructor stores vtbl 0x82319980 (lis -32206 /
// addi -26240) and the word at 0x82319980+388 in the image's .rdata is
// 0x83AA0B90, a wrapper that loads the byte32 object and calls its
// vtbl+44 (0x8231A860+44 = sub_82C51390, the lbz 32 getter). So the
// wrapper hook below is on the function the fill calls, and the shipped
// beta's function table does dispatch that guest address to the hook --
// yet replays still did not skip on device. The fill hook after it
// therefore does not rely on that call at all: with the assist on and
// the gate open it clears byte32 for the duration of the fill itself
// and restores it after, so no other consumer sees a changed byte, and
// it logs the byte, mode, phase and verdict at the fill once a second.
// One run then separates the remaining causes: byte cleared in mode 2 /
// phase 5 and still no skip means action generation downstream; mode or
// phase elsewhere means the gate never opens in that replay; no fill
// line at all means the fill is not running for the player's record.
GUEST_HOOK(83AA0B90)
{
    GUEST_ORIG(83AA0B90)(ctx, base);
    if (!replayprobe::On() || ctx.r3.u32 == 0) return;
    const replayprobe::LockGate gate = replayprobe::Gate();
    static std::atomic<int64_t> lastLog{ 0 };
    if (replayprobe::Sample(lastLog, 1))
        LOGI("replayprobe: input lock set (match mode %u phase %u, %s)", gate.mode,
             gate.phase, gate.unlock ? "answering unlocked" : "lock stands");
    if (gate.unlock) ctx.r3.u64 = 0;
}

// The ring fill itself (sub_82A8E7A8: record in r3, player in r4).
// See the lock comment above: clear byte32 around the original only
// while the assist is on and the gate is open, restore it after, and
// say what was seen. The vtbl+388 target the fill would call is read
// back from the live singleton and logged once, so the log itself
// confirms the static identification on the device's own image.
GUEST_HOOK(82A8E7A8)
{
    if (!replayprobe::On())
    {
        GUEST_ORIG(82A8E7A8)(ctx, base);
        return;
    }
    const uint32_t player = ctx.r4.u32;
    const uint32_t singleton = replayprobe::Word(0x83D29A18u);
    const uint32_t vtbl = EdgeReadable(singleton) ? replayprobe::Word(singleton) : 0;
    const uint32_t target = EdgeReadable(vtbl) ? replayprobe::Word(vtbl + 388) : 0;
    if (EdgeReadable(target))
    {
        static std::atomic<bool> announced{ false };
        if (!announced.exchange(true, std::memory_order_relaxed))
            LOGI("replayprobe: main singleton %08X vtbl %08X vtbl+388 -> %08X", singleton,
                 vtbl, target);
    }
    const uint32_t lockObject = replayprobe::Word(0x83E16C70u);
    const bool lockReadable = EdgeReadable(lockObject);
    const int lockByte = lockReadable ? int(guest::Base()[lockObject + 32]) : -1;
    const replayprobe::LockGate gate = replayprobe::Gate();
    const bool clear = gate.unlock && lockByte > 0;
    if (clear) guest::Base()[lockObject + 32] = 0;
    GUEST_ORIG(82A8E7A8)(ctx, base);
    if (clear && guest::Base()[lockObject + 32] == 0)
        guest::Base()[lockObject + 32] = uint8_t(lockByte);
    static std::atomic<int64_t> lastLog{ 0 };
    if (replayprobe::Sample(lastLog, 1))
        LOGI("replayprobe: ring fill player %u lock byte %d (match mode %u phase %u, %s)",
             player, lockByte, gate.mode, gate.phase,
             clear ? "cleared for fill"
                   : lockByte == 0 ? "already unlocked"
                                   : lockReadable ? "lock stands" : "lock object unreadable");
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
