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
// itself and, on a fresh START/A press in mode 2, answers one command
// with DEMO_SKIP (42), the kind the stock remap produces for a dive in
// mode 2 phase 5. Live play (modes 1 and 3) is never touched: kind 9
// forced there froze movement on device.
#pragma once

#include <cstdint>
#include <string_view>

namespace replay_skip
{
    // PAD_COMMAND_KIND values (the title's name table in the image).
    inline constexpr uint32_t kDive = 8, kAutoMove = 9, kFreeKick2ndPass = 10;
    inline constexpr uint32_t kPause = 41, kDemoSkip = 42, kResume = 43;

    inline bool IsDiveClass(uint32_t kind) { return kind >= kDive && kind <= kFreeKick2ndPass; }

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
