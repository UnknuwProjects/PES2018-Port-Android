// The write watch in watch-only mode (no shadow), exercised for real:
// pages of a fake guest bank are protected, writes fault and loosen, and
// Track/Unwritten answer the way the arena's vertex reuse depends on.
// This is the mechanism that was dead while it was tied to the shadow --
// every Track answered zero, so no vertex copy was ever reused.
#include "gpu/memory_watch.h"
#include "guest_memory.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>

static int failures = 0, checks = 0;
static void Check(bool ok, const char* what)
{
    checks++;
    if (!ok) { std::printf("FAIL: %s\n", what); failures++; }
}

// One reservation standing in for the guest address space: the three
// windows onto the bank at their real offsets, backed anonymously.
static uint8_t* g_base = nullptr;
namespace guest
{
    uint8_t* Base() { return g_base; }
}

static uint64_t Completed() { return UINT64_MAX; }

int main()
{
    g_base = static_cast<uint8_t*>(mmap(nullptr, 0xE0000000ull, PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                                        -1, 0));
    if (g_base == MAP_FAILED) { std::printf("FAIL: mmap\n"); return 1; }

    struct sigaction action{};
    action.sa_flags = SA_SIGINFO;
    action.sa_sigaction = [](int, siginfo_t* info, void*) {
        if (!gpu::watch::HandleFault(info->si_addr)) _exit(3);
    };
    sigaction(SIGSEGV, &action, nullptr);

    uint8_t* const bank = g_base + guest::kPhysicalBase;
    const uint32_t physical = 0x100000;                 // 1 MB into the bank
    std::memset(bank + physical, 0x5A, 65536);

    Check(!gpu::watch::Enabled(), "watch starts off");
    Check(gpu::watch::Track(physical, 32768, Completed, 1) == 0,
          "with the watch off, Track stamps nothing (the old behaviour)");

    Check(gpu::watch::EnableWatchOnly(), "watch-only mode enables");
    Check(gpu::watch::Enabled(), "watch reports enabled");
    Check(!gpu::watch::Serve(physical, 32768, 1, Completed, 1),
          "Serve still refuses: there is no shadow to serve from");

    const uint64_t stamp = gpu::watch::Track(physical, 32768, Completed, 1, true);
    Check(stamp != 0, "Track stamps a watched range");
    Check(gpu::watch::Unwritten(physical, 32768, stamp),
          "unwritten since the stamp");
    Check(!gpu::watch::Unwritten(physical, 32768, 0),
          "a zero stamp vouches for nothing");

    // The title rewrites the range: the write faults once, the page
    // loosens, and the stamp stops vouching -- a persistent copy of the
    // old bytes must refuse from here.
    bank[physical] = 0xA5;
    Check(bank[physical] == 0xA5, "the write itself lands");
    Check(gpu::watch::FaultCount() >= 1, "the write faulted through the watch");
    Check(!gpu::watch::Unwritten(physical, 32768, stamp),
          "a rewritten range no longer reads unwritten");

    // Back-off: a range just rewritten is left unwatched for a spell
    // rather than re-protected and faulted on every frame.
    Check(gpu::watch::Track(physical, 32768, Completed, 1, true) == 0,
          "back-off refuses to re-arm a just-written range");
    const uint64_t stamp2 = gpu::watch::Track(physical, 32768, Completed, 100, true);
    Check(stamp2 > stamp, "after the spell it arms again, with a later stamp");
    Check(gpu::watch::Unwritten(physical, 32768, stamp2),
          "unwritten since the new stamp");
    Check(!gpu::watch::Unwritten(physical, 32768, stamp),
          "the old stamp stays refused after re-arming");

    // A range outside the bank is never stamped.
    Check(gpu::watch::Track(0x20000000, 4096, Completed, 100, true) == 0,
          "outside the physical bank: no stamp");

    // Turning the watch off makes every page writable again and stops
    // the stamping, which is the fallback every reader already handles.
    gpu::watch::SetShadow(nullptr, 0);
    Check(!gpu::watch::Enabled(), "watch off again");
    Check(gpu::watch::Track(physical, 32768, Completed, 101, true) == 0,
          "off: Track stamps nothing");
    bank[physical + 4096] = 0x3C;
    Check(bank[physical + 4096] == 0x3C, "pages are writable with the watch off");

    if (!failures) std::printf("memory watch: all %d checks pass\n", checks);
    return failures ? 1 : 0;
}
