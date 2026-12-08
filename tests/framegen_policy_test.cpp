// When a made frame is worth making (runtime/gpu/vulkan/framegen_policy.h):
// the plain five-blank pairing rule, and the lite rule's menu stand-down,
// three-blank lateness and dropped-frame gap. Pure arithmetic, checked
// without a phone.
#include "gpu/vulkan/framegen_policy.h"

#include <cstdio>
#include <string>

namespace
{
    int g_checks = 0;
    int g_failures = 0;

    void Check(bool ok, const std::string& what)
    {
        g_checks++;
        if (!ok)
        {
            g_failures++;
            std::printf("FAIL: %s\n", what.c_str());
        }
    }

    using vk::framegen::policy::Decide;
    using vk::framegen::policy::Inputs;
    using vk::framegen::policy::Pair;

    constexpr double kBlank = 1e9 / 60.0;

    Inputs Base()
    {
        Inputs in;
        in.havePrevious = true;
        in.inMatch = true;
        in.gapNs = int64_t(2 * kBlank);   // the 30 limit's own spacing
        in.displayPeriodNs = kBlank;
        in.serial = 101;
        in.previousSerial = 100;
        return in;
    }
}

int main()
{
    // The plain rule: a normal pair is made, a menu pair is still made
    // (held), and only five blanks or more stands it down.
    Check(Decide(Base()) == Pair::kMake, "a normal pair is made");
    {
        Inputs in = Base();
        in.inMatch = false;
        Check(Decide(in) == Pair::kMake, "plain: a menu pair is still made");
        in.gapNs = int64_t(4.9 * kBlank);
        Check(Decide(in) == Pair::kMake, "plain: just under five blanks still pairs");
        in.gapNs = int64_t(5 * kBlank);
        Check(Decide(in) == Pair::kLate, "plain: five blanks is too old");
        in = Base();
        in.serial = 105;
        Check(Decide(in) == Pair::kMake, "plain: a dropped frame still pairs");
        in.havePrevious = false;
        Check(Decide(in) == Pair::kNoPrevious, "plain: nothing to pair with");
    }

    // Lite: menus stand down before anything else, so no copy or search is
    // spent there; the first match frame after a menu has no previous.
    {
        Inputs in = Base();
        in.lite = true;
        Check(Decide(in) == Pair::kMake, "lite: a normal pair is made");
        in.inMatch = false;
        Check(Decide(in) == Pair::kMenu, "lite: a menu stands down");
        in.havePrevious = false;
        Check(Decide(in) == Pair::kMenu, "lite: a menu stands down with no previous too");
        in = Base();
        in.lite = true;
        in.havePrevious = false;
        Check(Decide(in) == Pair::kNoPrevious, "lite: the first match frame shows as drawn");
    }

    // Lite lateness: the pair is two blanks, so three or more has missed
    // the made frame's blank; jitter under that still pairs.
    {
        Inputs in = Base();
        in.lite = true;
        in.gapNs = int64_t(2.9 * kBlank);
        Check(Decide(in) == Pair::kMake, "lite: just under three blanks still pairs");
        in.gapNs = int64_t(3 * kBlank);
        Check(Decide(in) == Pair::kLate, "lite: three blanks is too old");
        in.gapNs = int64_t(4 * kBlank);
        Check(Decide(in) == Pair::kLate, "lite: four blanks is too old");
    }

    // Lite gap: only the next serial pairs; a caller with no serials
    // (the framegen_check tool's default) is not stood down by it.
    {
        Inputs in = Base();
        in.lite = true;
        in.serial = 102;
        Check(Decide(in) == Pair::kGap, "lite: a let-go frame between them stands down");
        in.serial = 0;
        Check(Decide(in) == Pair::kMake, "lite: no serial, no gap rule");
        in = Base();
        in.lite = true;
        in.previousSerial = 0;
        Check(Decide(in) == Pair::kMake, "lite: no previous serial, no gap rule");
    }

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
