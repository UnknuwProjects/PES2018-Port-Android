#pragma once
// How many queues device creation asks the graphics family for
// (pipeline.cpp's CreateDevice). The renderer always draws on queue 0.
// A caller that also presents (the presenter) gets queue 1 of the same
// family for its submissions and presents when the family offers one,
// so a present blocking in the FIFO swapchain holds only the
// presenter's own mutex and never the renderer's submit. A family with
// a single queue -- or a caller with nothing to present, the headless
// device -- asks for one queue and the presenter shares queue 0 and
// its mutex, as before. Pure arithmetic on the family's queue count,
// checked in tests/queue_choice_test.cpp.
#include <cstdint>

namespace vk::queuechoice
{
    struct Choice
    {
        uint32_t requested = 1;    // queues to ask the family for
        bool presenterOwn = false; // queue 1 is the presenter's alone
    };

    inline Choice Choose(uint32_t familyQueueCount, bool wantPresenterQueue)
    {
        if (wantPresenterQueue && familyQueueCount >= 2) return { 2, true };
        return { 1, false };
    }
}
