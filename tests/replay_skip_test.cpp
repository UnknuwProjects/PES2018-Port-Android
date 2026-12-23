// The replay-skip assist's gate (runtime/replay_skip.h), run against
// the states the beta-6d352fd device logs actually sampled: mode 2
// phase 1 (the demo/replay stretches, no dive kind generated), mode 1
// phase 0 and mode 3 phase 1 (live play), mode 3 phase 4/5 and mode 2
// phase 5 (sampled, never with a human dive kind).
#include "replay_skip.h"

#include <cstdio>

static int failures = 0;

static void Check(bool ok, const char* what)
{
    if (!ok)
    {
        std::printf("FAIL: %s\n", what);
        failures++;
    }
}

int main()
{
    using namespace replay_skip;

    // Feature Restrictions: the counterfactual is the stock getter
    // answering restricted (1) for a special match type while the
    // menu reads OFF. Assist on clears that answer for every
    // consumer; assist off preserves it exactly, and an already
    // unrestricted answer never becomes restricted.
    Check(FeatureRestrictionsAnswer(true, 1) == 0,
          "assist clears a restricted Feature Restrictions answer");
    Check(FeatureRestrictionsAnswer(true, 0) == 0,
          "assist leaves an unrestricted answer unrestricted");
    Check(FeatureRestrictionsAnswer(false, 1) == 1,
          "assist off preserves the stock restricted answer");
    Check(FeatureRestrictionsAnswer(false, 0) == 0,
          "assist off preserves the stock unrestricted answer");

    // The stock mode-2 mapping, and nothing else moves.
    Check(StockDemoKind(8) == 42, "dive becomes DEMO_SKIP");
    Check(StockDemoKind(9) == 41, "auto-move becomes PAUSE, never DEMO_SKIP");
    Check(StockDemoKind(10) == 43, "free-kick pass becomes RESUME");
    Check(StockDemoKind(2) == 2 && StockDemoKind(86) == 86, "other kinds unchanged");

    // Remap forcing: demo mode only, unconverted dive kinds only.
    Check(ForceRemap(true, 2, 8, 8), "mode 2 dive forced");
    Check(!ForceRemap(true, 2, 8, 42), "already converted left alone");
    Check(!ForceRemap(true, 1, 8, 8), "mode 1 live play untouched");
    Check(!ForceRemap(true, 3, 9, 9), "mode 3 live play untouched (the freeze)");
    Check(!ForceRemap(true, 3, 8, 8), "mode 3 phase 4 no longer forced");
    Check(!ForceRemap(true, 2, 86, 86), "non-dive kind untouched");
    Check(!ForceRemap(false, 2, 8, 8), "assist off untouched");

    // Injection: a fresh press in demo mode, and only there. This is
    // the path that can fire when no dive kind is generated at all.
    Check(InjectDemoSkip(true, 2, true), "press in mode 2 injects");
    Check(!InjectDemoSkip(true, 2, false), "no press, no injection");
    Check(!InjectDemoSkip(true, 1, true), "press in live play injects nothing");
    Check(!InjectDemoSkip(true, 3, true), "press in mode 3 injects nothing");
    Check(!InjectDemoSkip(true, 0, true), "press before the match injects nothing");
    Check(!InjectDemoSkip(false, 2, true), "assist off injects nothing");

    // One tap, one edge; a held button does not repeat, and a button
    // already held when the replay starts never edges inside it.
    PressEdge edge;
    Check(!edge.Update(false), "idle");
    Check(edge.Update(true), "tap edges");
    Check(!edge.Update(true), "held does not repeat");
    Check(!edge.Update(false), "release");
    Check(edge.Update(true), "second tap edges again");

    // The logged run, replayed through the gate: live play presses
    // (mode 1, mode 3 phase 1) inject nothing, the mode 2 stretch
    // injects exactly once on the tap, and play resuming is clean.
    PressEdge run;
    int injected = 0;
    const struct { uint32_t mode; bool down; } steps[] = {
        {1, false}, {1, true}, {1, false},   // live play, A tapped
        {3, true}, {3, false},               // mode 3 phase 1, tapped
        {2, false}, {2, false},              // replay running
        {2, true}, {2, true}, {2, false},    // START tapped in replay
        {3, false}, {1, false},              // play resumes
    };
    for (const auto& step : steps)
        if (InjectDemoSkip(true, step.mode, run.Update(step.down))) injected++;
    Check(injected == 1, "exactly one injection in the logged sequence");

    // The latch: one tap answers each player id once inside the
    // window, so DEMO_SKIP reaches the human's command path whichever
    // id the cursor is on, and nothing outside mode 2 is answered.
    SkipLatch latch;
    Check(!latch.Answer(true, 2, 10, 1000), "unarmed latch answers nothing");
    latch.Arm(1000);
    Check(latch.Answer(true, 2, 10, 1005), "first id answered");
    Check(!latch.Answer(true, 2, 10, 1006), "same id not answered twice");
    Check(latch.Answer(true, 2, 6, 1007), "another id answered");
    Check(latch.Answer(true, 2, 0, 1999), "window still open at 999 ms");
    Check(!latch.Answer(true, 2, 1, 2001), "window expired");
    latch.Arm(3000);
    Check(!latch.Answer(true, 1, 10, 3005), "live play never answered");
    Check(!latch.Answer(true, 2, 10, 3010), "leaving mode 2 disarms");
    latch.Arm(4000);
    Check(!latch.Answer(false, 2, 10, 4005), "assist off answers nothing");
    Check(!latch.Answer(true, 2, 24, 4005), "id out of range answers nothing");

    // The gate force: beta-0c44ac2 answered kind 42 for every id in
    // mode 2 phase 1 owner 255 and the replay played through, and
    // beta-bf92438 held phase 5 for the latch window with a cycling
    // owner and still drew no prompt, so the control state is held
    // for the whole mode 2 stretch with a stable owner and the
    // originals restored after -- unless the title moved on itself.
    GateForce force;
    Check(!force.Hold(true, 2, 1), "unarmed force holds nothing");
    force.Arm(1, 0, 255);
    Check(!force.active, "live play never arms the force");
    force.Arm(2, 1, 255);
    Check(force.Hold(true, 2, 1), "mode 2 holds the gate from entry");
    Check(force.Hold(true, 2, 5), "forced phase 5 keeps holding");
    Check(!force.Hold(true, 2, 2), "title advancing to phase 2 is not overwritten");
    Check(!force.Hold(true, 2, 7), "title advancing to phase 7 is not overwritten");
    Check(force.HeldOwner() == 0, "unregistered owner reads stable 0");
    Check(!force.Hold(true, 3, 1), "live mode holds nothing");
    Check(!force.Hold(false, 2, 1), "assist off holds nothing");
    // Title advanced its own phase: release, and do not re-arm in the
    // same demo stretch.
    Check(!force.Restore(2, 2), "title phase move is not restored over");
    force.Arm(2, 2, 255);
    Check(!force.active, "released gate does not re-arm mid-demo");
    force.NoteMode(1);
    force.Arm(2, 1, 255);
    Check(force.active, "next demo stretch may arm again");
    force.Arm(2, kControlPhase, 10);
    Check(force.phase == 1 && force.owner == 255,
          "second press keeps the originals");
    Check(force.Restore(2, kControlPhase), "expiry in forced state restores");
    Check(!force.active, "restore disarms");
    force.NoteMode(1);
    force.Arm(2, 1, 255);
    Check(!force.Restore(3, 1), "skip landed: title state stands");
    force.Arm(2, 1, 255);
    Check(!force.Restore(2, 3), "phase moved under us: left alone");

    // Trigger-census context: Exhibition and ML set it, the match
    // procedures keep it, the top menu clears it, other competitions
    // read as Other, and an unrecognised name changes nothing.
    Check(ContextForProcedure("Exhibition/ExhibiMatchInit", Context::Unknown) ==
              Context::Exhibition,
          "exhibition procedure sets exhibition");
    Check(ContextForProcedure("Exhibition/ExhibiUgcCheck", Context::MasterLeague) ==
              Context::MasterLeague,
          "UGC check before an ML match keeps ML context");
    Check(ContextForProcedure("ML/ML", Context::Unknown) == Context::MasterLeague,
          "ML procedure sets master league");
    Check(ContextForProcedure("Match/MatchReplay", Context::MasterLeague) ==
              Context::MasterLeague,
          "match procedure keeps ML context");
    Check(ContextForProcedure("Common/CmnUpdateSkipMatch", Context::Exhibition) ==
              Context::Exhibition,
          "common procedure keeps exhibition context");
    Check(ContextForProcedure("TopMenu/TopMenu", Context::MasterLeague) ==
              Context::Unknown,
          "top menu clears context");
    Check(ContextForProcedure("Compe/Match", Context::MasterLeague) == Context::Other,
          "competition reads as other");
    Check(ContextForProcedure("Something/New", Context::Exhibition) ==
              Context::Exhibition,
          "unrecognised procedure keeps context");

    if (failures == 0) std::printf("replay-skip gate: all checks pass\n");
    return failures ? 1 : 0;
}
