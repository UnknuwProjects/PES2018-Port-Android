#include "gpu/vulkan/fetch_cache.h"

#include <cstdio>
#include <vector>

static int failures = 0;
static void Check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL: %s\n", what); failures++; }
}

int main()
{
    using namespace vk::renderer::detail::fetchcache;
    const std::vector<Range> tracked{{0x10000, 8192, 7}, {0x20000, 4096, 9}};

    // The old key-only rule reused this block after the title rewrote its
    // dynamic vertex buffer: same fetch registers, same vertex window,
    // stale arena copy. That is the counterfactual this fix removes.
    Check(Decide(true, tracked, [](const Range&) { return false; }) ==
              Verdict::Written,
          "a rewritten vertex range refuses fetch-block reuse");
    Check(Decide(true, tracked, [](const Range&) { return true; }) ==
              Verdict::Reuse,
          "unwritten tracked ranges may reuse the fetch block");
    Check(Decide(false, tracked, [](const Range&) { return true; }) ==
              Verdict::KeyChanged,
          "a changed fetch key never reuses");
    const std::vector<Range> untracked{{0x10000, 1024, 0, 0}};
    const std::vector<Range> signedSmall{{0x10000, 1024, 0, 12345}};
    Check(Decide(true, signedSmall, [](const Range&) { return false; }) ==
              Verdict::Written,
          "a changed small range refuses reuse by signature");
    Check(Decide(true, untracked, [](const Range&) { return true; }) ==
              Verdict::Untracked,
          "an untracked range never reuses");
    Check(Decide(true, {}, [](const Range&) { return false; }) ==
              Verdict::Reuse,
          "a fetch block naming no vertex data may reuse");

    if (!failures) std::printf("fetch cache: all checks pass\n");
    return failures ? 1 : 0;
}
