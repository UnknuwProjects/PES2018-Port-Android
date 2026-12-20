// The live switch registry (runtime/env.h): a switch the panel changes
// mid-match reads back at once, unset stays apart from off, and a value
// sent before any consumer registered is the value the consumer finds.
#include "env.h"

#include <cstdio>
#include <cstdlib>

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
    // Seeded from the environment at first read.
    setenv("PES17_TEST_SEED", "0.75", 1);
    Check(env::LiveFlag("PES17_TEST_SEED"), "seeded flag on");
    Check(env::LiveReal("PES17_TEST_SEED", 1.0) == 0.75, "seeded real");
    Check(env::LiveState("PES17_TEST_SEED") == 2, "seeded state on");

    // Unset is not off: fallbacks answer, state says so.
    unsetenv("PES17_TEST_UNSET");
    Check(!env::LiveFlag("PES17_TEST_UNSET"), "unset flag off");
    Check(env::LiveState("PES17_TEST_UNSET") == 0, "unset state");
    Check(env::LiveNumber("PES17_TEST_UNSET", 60) == 60, "unset number fallback");
    Check(env::LiveReal("PES17_TEST_UNSET", 0.2) == 0.2, "unset real fallback");

    // A live change lands at once, through a cached entry too.
    env::LiveValue& entry = env::Live("PES17_TEST_UNSET");
    env::SetLive("PES17_TEST_UNSET", "30");
    Check(env::LiveFlag(entry), "live flag on after set");
    Check(env::LiveNumber("PES17_TEST_UNSET", 60) == 30, "live number after set");

    // "0" is off, and stays apart from unset.
    env::SetLive("PES17_TEST_UNSET", "0");
    Check(!env::LiveFlag(entry), "zero flag off");
    Check(env::LiveState("PES17_TEST_UNSET") == 1, "zero state off");
    Check(env::LiveNumber("PES17_TEST_UNSET", 60) == 0, "zero number not fallback");

    // Empty unsets again.
    env::SetLive("PES17_TEST_UNSET", "");
    Check(env::LiveState("PES17_TEST_UNSET") == 0, "empty unsets");
    Check(env::LiveNumber("PES17_TEST_UNSET", 60) == 60, "fallback returns");

    // A word value is on with no number in it (PES17_UPSCALER=fsr).
    env::SetLive("PES17_TEST_WORD", "fsr");
    Check(env::LiveFlag("PES17_TEST_WORD"), "word flag on");
    Check(env::LiveReal("PES17_TEST_WORD", 0.2) == 0.0, "word real zero");

    // Sent before the consumer registered: still found.
    env::SetLive("PES17_TEST_EARLY", "1.5");
    Check(env::LiveReal("PES17_TEST_EARLY", 1.0) == 1.5, "early value kept");

    if (failures == 0)
        std::printf("live settings: all checks passed\n");
    return failures ? 1 : 0;
}
