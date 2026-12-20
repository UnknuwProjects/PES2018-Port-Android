// How many queues device creation asks for (runtime/gpu/vulkan/
// queue_choice.h): the presenter gets queue 1 of the graphics family
// when the family offers a second queue, and shares the renderer's
// queue 0 -- and its mutex -- when it does not. A caller with nothing
// to present never asks for the second queue, however many there are.
#include "gpu/vulkan/queue_choice.h"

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

    using vk::queuechoice::Choose;

    void Case(uint32_t familyQueues, bool wantPresenter, uint32_t requested,
              bool presenterOwn, const std::string& what)
    {
        const auto got = Choose(familyQueues, wantPresenter);
        Check(got.requested == requested && got.presenterOwn == presenterOwn,
              what + ": got requested " + std::to_string(got.requested) +
                  ", presenterOwn " + (got.presenterOwn ? "true" : "false"));
    }
}

int main()
{
    // The presenter wants its own queue: only a family with a second
    // queue gives it one.
    Case(0, true, 1, false, "no queues reported: one asked, shared");
    Case(1, true, 1, false, "single-queue family: shared queue 0");
    Case(2, true, 2, true, "two-queue family: presenter owns queue 1");
    Case(8, true, 2, true, "many queues: still only the two asked for");

    // Nothing to present (the headless device): one queue however
    // many the family offers.
    Case(0, false, 1, false, "headless, no queues reported");
    Case(1, false, 1, false, "headless, single-queue family");
    Case(2, false, 1, false, "headless, two-queue family");
    Case(8, false, 1, false, "headless, many queues");

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
