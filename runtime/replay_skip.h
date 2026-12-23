// The replay-skip assist's decisions, kept pure so a host check can run
// them (tests/replay_skip_test.cpp). The hooks that apply them live in
// pes_hooks.cpp.
//
// What the device logs prove (beta-6d352fd, three exhibition runs,
// 2026-12-09): the demo state is match mode 2, and in mode 2 the command
// layer generates no dive-class kind (8/9/10) at all -- every dive kind
// is logged up to a cap the runs never reached, and the only ones seen
// were in mode 1 (live play) and mode 3 phase 1 (live play too). So a
// gate that waits for a dive kind to convert in mode 2 can never fire,
// however it is widened by mode or phase: the human's START/A never
// becomes a command there. The assist therefore watches the live pad
// itself and, on a fresh START/A press in mode 2, answers commands
// with DEMO_SKIP (42), the kind the stock remap produces for a dive in
// mode 2 phase 5. Live play (modes 1 and 3) is never touched: kind 9
// forced there froze movement on device.
//
// The 2026-12-12 videos name the visible half of the same split: the
// other build's league replay draws the exhibition-style "Skip /
// Replay Control" prompt at the bottom left and skips, while a Master
// League replay here draws no A/START prompt at all. That prompt is
// the phase 5 replay-control state; the ML replay log sits in mode 2
// phase 1 with owner 255 for the whole replay, so the stock remap
// gate (phase 5, owner matching the caller) never opens and no prompt
// is drawn. The first dissection of the supplied APK missed the
// mechanism because it looked for an input/replay hook: its guest
// Feature Restrictions getter (sub_831B5318) is patched to answer 0
// immediately, before the stock match-type switch can return either
// restriction byte. The title's own consumers then see restrictions
// off for the cutscene-skip state, the pause-feature decision and GP.
// Our hook answers the same way while the assist is on; the DEMO_SKIP
// paths below stay as the fallback they already were.
//
// Beta-0c44ac2 proved that is not enough: the latch armed and kind 42
// was answered for every player id (log 2026-12-12 11:03 WIB, presses
// #4/#5, mode 2 phase 1 owner 255) and the replay played through.
// Beta-bf92438 then held phase 5 for the one-second latch window with
// the owner id cycling through every mapped player, and that changed
// nothing either: no Skip/Replay Control prompt appeared in the video
// and the replay ran its full length (log 2026-12-12 12:16 WIB, kind
// 42 injected 28 times). Forcing the gate only after the press is too
// late for whatever draws the prompt, and an owner that changes on
// every mapper call is not the stable control state the other build's
// replay sits in. The assist therefore holds the control state for
// the whole mode 2 stretch, from replay entry, with a stable owner,
// so the prompt path sees the same state an exhibition replay does;
// the press latch still answers DEMO_SKIP on top. The original
// phase/owner are restored when mode 2 ends, but only if the forced
// phase is still in place -- if the title moved on itself, its own
// values stand. A wide snapshot of the match object is logged at
// replay entry and on the press, so one run names the remaining
// official-match restriction flag if the prompt still does not draw.
#pragma once

#include <cstdint>
#include <string_view>

namespace replay_skip
{
    // PAD_COMMAND_KIND values (the title's name table in the image).
    inline constexpr uint32_t kDive = 8, kAutoMove = 9, kFreeKick2ndPass = 10;
    inline constexpr uint32_t kPause = 41, kDemoSkip = 42, kResume = 43;

    inline bool IsDiveClass(uint32_t kind) { return kind >= kDive && kind <= kFreeKick2ndPass; }

    // Official Competition Settings > Feature Restrictions. The stock
    // getter (sub_831B5318) chooses a restriction byte by match type;
    // in the special-match types that byte can keep cutscene skip,
    // pause and GP restricted even when the menu reads OFF. While the
    // assist is on, every consumer is answered unrestricted. With it
    // off, the stock answer stands byte for byte.
    inline uint32_t FeatureRestrictionsAnswer(bool assistOn,
                                              uint32_t stockAnswer)
    {
        return assistOn ? 0 : stockAnswer;
    }

    // The stock remap's mode-2 mapping (sub_82A971B8): 8->42, 9->41,
    // 10->43, anything else unchanged.
    inline uint32_t StockDemoKind(uint32_t kind)
    {
        return kind == kDive ? kDemoSkip : kind == kAutoMove ? kPause
               : kind == kFreeKick2ndPass ? kResume : kind;
    }

    // Convert a dive kind the stock remap left unchanged, in demo mode
    // only. A kind the stock remap already converted is left alone.
    inline bool ForceRemap(bool assistOn, uint32_t mode, uint32_t kindIn, uint32_t kindOut)
    {
        return assistOn && mode == 2 && IsDiveClass(kindIn) && kindOut == kindIn;
    }

    // Answer one command with DEMO_SKIP: assist on, demo mode, and a
    // fresh press edge -- never a held button, so one tap injects once
    // and a button held from live play into the replay injects nothing.
    inline bool InjectDemoSkip(bool assistOn, uint32_t mode, bool pressEdge)
    {
        return assistOn && mode == 2 && pressEdge;
    }

    // One tap, answered for every player id once. The mapper call that
    // happens to coincide with the press poll belongs to whichever
    // pitch player the title is mapping at that instant -- the log
    // shows callers 0, 6 and 10 in one replay, and the human controls
    // whichever id the cursor is on -- so answering only that single
    // call can hand DEMO_SKIP to a CPU player's command path, where
    // nothing consumes it. The latch instead arms on the press edge
    // and answers the next mapper call of each player id (0-23) with
    // DEMO_SKIP, bounded to one injection per id, until the window
    // expires or the state leaves mode 2 (the skip landed, or the
    // replay ended on its own). Live modes disarm it untouched.
    struct SkipLatch
    {
        static constexpr int64_t kWindowMs = 1000;
        int64_t armedUntilMs = -1;
        uint32_t answered = 0; // one bit per player id

        void Arm(int64_t nowMs)
        {
            armedUntilMs = nowMs + kWindowMs;
            answered = 0;
        }
        bool Armed(int64_t nowMs) const { return nowMs <= armedUntilMs; }
        void Disarm() { armedUntilMs = -1; answered = 0; }

        // True when this mapper call should be answered DEMO_SKIP.
        bool Answer(bool assistOn, uint32_t mode, uint32_t player,
                    int64_t nowMs)
        {
            if (!assistOn || mode != 2)
            {
                if (mode != 2) Disarm();
                return false;
            }
            if (!Armed(nowMs) || player >= 24) return false;
            const uint32_t bit = 1u << player;
            if (answered & bit) return false;
            answered |= bit;
            return true;
        }
    };

    // The stock gate the DEMO_SKIP consumer checks (sub_82A971B8):
    // mode 2, phase 5, owner id matching the caller. Held for the
    // whole mode 2 stretch with a stable owner; see the header note.
    inline constexpr uint32_t kControlPhase = 5;

    struct GateForce
    {
        bool active = false;
        bool spent = false; // released this demo stretch; do not re-arm
        uint32_t phase = 0; // originals, restored on expiry
        uint32_t owner = 0;

        // A press in mode 2: remember the gate as found (once -- a
        // second press inside the window must not record the forced
        // values as the originals).
        void Arm(uint32_t mode, uint32_t phaseNow, uint32_t ownerNow)
        {
            if (mode != 2 || active || spent) return;
            active = true;
            phase = phaseNow;
            owner = ownerNow;
        }

        // True while the gate should read phase 5 with the stable
        // owner: assist on and demo mode, press or no press. The
        // prompt is drawn (or not) at replay entry, before any press.
        // Only while the title still sits in the phase it entered in
        // (or the forced 5): when the title itself moves the phase --
        // corner, half-time and full-time demos advance through
        // phases 1, 2 and 7 -- writing 5 back over its move wedges
        // the transition with the players idle and the score overlay
        // up (device log 2026-12-22, mode 2 phase 5 held over
        // was 2/1, 2/2 and 2/7 for minutes). Its own move stands.
        bool Hold(bool assistOn, uint32_t mode, uint32_t phaseNow) const
        {
            return active && assistOn && mode == 2 &&
                   (phaseNow == kControlPhase || phaseNow == phase);
        }

        // The owner the gate reads while held: the title's own when
        // it registered one, else player 0 -- stable either way,
        // never cycling through the mapped ids.
        uint32_t HeldOwner() const { return owner == 255 ? 0 : owner; }

        // The window closed. Restore the originals only if the title
        // is still in the forced state; a state it moved to itself
        // (mode left 2, or phase changed under us) is left alone.
        bool Restore(uint32_t mode, uint32_t phaseNow)
        {
            if (!active) return false;
            active = false;
            // Released inside the same demo stretch (the title moved
            // its own phase): stay out until the stretch ends, or the
            // next mapper call re-arms and wedges it again.
            spent = mode == 2;
            return mode == 2 && phaseNow == kControlPhase;
        }

        // The demo stretch ended; the next replay may arm again.
        void NoteMode(uint32_t mode)
        {
            if (mode != 2) spent = false;
        }
    };

    // Which competition the match belongs to, for the log-only trigger
    // census: Exhibition replays skip on device, Master League replays
    // are reported stuck, and the census exists to name where their
    // trigger paths part. The context follows the procedure names the
    // title passes its flow hook: Exhibition/* and ML/* (or any name
    // carrying MasterLeague) set it, Match/* and Common/* are the
    // match itself and keep it, TopMenu/* clears it so the next
    // competition is not mislabelled, and known non-ML competitions
    // read as Other. Anything unrecognised keeps the current context;
    // the census logs every context change with the procedure name,
    // so a prefix this misses names itself in the first log.
    enum class Context : uint32_t { Unknown = 0, Exhibition, MasterLeague, Other };
    inline constexpr uint32_t kContexts = 4;

    inline const char* ContextName(Context context)
    {
        switch (context)
        {
        case Context::Exhibition: return "exhibition";
        case Context::MasterLeague: return "master-league";
        case Context::Other: return "other";
        default: return "unknown";
        }
    }

    inline Context ContextForProcedure(std::string_view name, Context current)
    {
        auto starts = [&](std::string_view prefix) {
            return name.size() >= prefix.size() &&
                   name.compare(0, prefix.size(), prefix) == 0;
        };
        // ExhibiUgcCheck runs before every match, Master League
        // included (2026-12-12 ML log: it labelled the whole ML match
        // "exhibition"), so it must not set the context.
        if (name == "Exhibition/ExhibiUgcCheck") return current;
        if (starts("Exhibition/")) return Context::Exhibition;
        if (starts("ML/") || name.find("MasterLeague") != std::string_view::npos)
            return Context::MasterLeague;
        if (starts("TopMenu/") || starts("Intro/")) return Context::Unknown;
        if (starts("Compe/") || starts("League/") || starts("LeagueCup/") ||
            starts("MyClub/") || starts("CoopMatch/") || starts("BAL/") ||
            starts("BecomeLegend/"))
            return Context::Other;
        return current;
    }

    // Rising-edge detector for the skip buttons. Feed it the merged
    // START/A level; it answers true once per press.
    struct PressEdge
    {
        bool held = false;
        bool Update(bool down)
        {
            const bool edge = down && !held;
            held = down;
            return edge;
        }
    };
}
