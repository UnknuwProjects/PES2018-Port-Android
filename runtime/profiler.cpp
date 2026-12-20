// See profiler.h.
#include "profiler.h"

#if defined(__linux__)
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <mutex>
#include <unordered_map>
#include <string>
#include <thread>
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <vector>
#include "env.h"
#include "log.h"
#include "profile_agg.h"
#ifdef PES17_ANDROID
#include "android/android.h"
#endif

namespace
{
    constexpr int kSlots = 16;
    // Samples a slot keeps: a minute at 500 Hz for a PES17_PROFILE dump, or
    // half a minute at the guest sampler's 250 Hz -- its report runs every
    // ten seconds, so the ring only has to outlast a stalled report.
    constexpr uint32_t kRingProfile = 1u << 15;
    constexpr uint32_t kRingGuestCpu = 1u << 13;
    constexpr int kFrames = 5;
    constexpr int kGuestCpuHz = 250;
    constexpr int kProfileHz = 500;
    constexpr int kReportSeconds = 10;
    constexpr size_t kReportTop = 15;

    struct Sample { uint64_t pc[kFrames]; };

    struct Slot
    {
        std::atomic<int> tid{ 0 };
        char name[64]{};
        std::atomic<uint32_t> written{ 0 };
        Sample* ring = nullptr;
        uint32_t ringSize = 0;
        uint32_t reported = 0;   // sampler thread only
        bool claimed = false;    // under g_slotLock: a live thread owns it
    } g_slots[kSlots];

    std::atomic<int> g_used{ 0 };
    std::atomic<bool> g_started{ false };
    std::atomic<bool> g_guestCpu{ false };
    std::atomic<bool> g_switchLogged{ false };
    // Guest threads come and go over a match; a slot is claimed at
    // registration and freed at unregistration, so the sampler never signals
    // a dead tid (which the system may hand to another thread) and a late
    // guest thread still gets a slot. The lock also covers the report's
    // snapshot copy, so a slot cannot change hands mid-read.
    std::mutex g_slotLock;
    thread_local int t_slot = -1;

    // The Testing tab's guest CPU sampler (PES17_TESTING_GUEST_CPU, off by
    // default): the threads that run recompiled guest code. The guest's own
    // instruction pointer is not reachable -- each recompiled call keeps its
    // PPCContext as a local (crash.cpp) -- but a recompiled guest function is
    // an ordinary host function named sub_XXXXXXXX, so the host pc and return
    // addresses the handler records are the guest call stack, named later
    // from the unstripped library (tools/profile_report.py).
    bool GuestCpuOn() { return env::Flag("PES17_TESTING_GUEST_CPU"); }

    bool GuestCpuWanted(const char* name)
    {
        return GuestCpuOn() &&
               (std::strcmp(name, "main thread") == 0 || std::strstr(name, "guest thread"));
    }

    // A word of the thread's own stack, read without the possibility of a fault: a system call
    // that fails with EFAULT where a load would take a signal inside a signal handler.
    bool ReadWord(uint64_t address, uint64_t& value)
    {
        iovec local{ &value, sizeof value }, remote{ reinterpret_cast<void*>(address), sizeof value };
        return syscall(SYS_process_vm_readv, getpid(), &local, 1, &remote, 1, 0) == sizeof value;
    }

    void Handler(int, siginfo_t*, void* context)
    {
        const int saved = errno;
        if (t_slot >= 0)
        {
            Slot& slot = g_slots[t_slot];
            const auto* uc = static_cast<const ucontext_t*>(context);
#if defined(__aarch64__)
            Sample sample{};
            sample.pc[0] = uc->uc_mcontext.pc;
            sample.pc[1] = uc->uc_mcontext.regs[30];
            // The frame-pointer chain, where the code keeps one: [fp] = previous fp, [fp + 8] = return.
            uint64_t fp = uc->uc_mcontext.regs[29];
            const uint64_t sp = uc->uc_mcontext.sp;
            for (int i = 2; i < kFrames; i++)
            {
                uint64_t next = 0, ret = 0;
                if (fp < sp || fp - sp > (1u << 20) || (fp & 7) || !ReadWord(fp, next) || !ReadWord(fp + 8, ret)) break;
                sample.pc[i] = ret;
                if (next <= fp) break;
                fp = next;
            }
            // Publish after the sample is whole: the report reads up to
            // `written`, so the count must not run ahead of the words.
            const uint32_t at = slot.written.load(std::memory_order_relaxed);
            slot.ring[at % slot.ringSize] = sample;
            slot.written.store(at + 1, std::memory_order_release);
#endif
        }
        errno = saved;
    }

    bool Wanted(const char* name)
    {
        if (GuestCpuWanted(name)) return true;
        // Read each time: the switch can arrive (files/env_override) after the first thread registers.
        const std::vector<std::string> filters = [] {
            std::vector<std::string> out;
            const char* text = std::getenv("PES17_PROFILE");
            if (!text || !*text) return out;
            std::string all = text;
            size_t from = 0;
            while (from <= all.size())
            {
                const size_t to = all.find(',', from);
                const std::string one = all.substr(from, to == std::string::npos ? std::string::npos : to - from);
                if (!one.empty()) out.push_back(one);
                if (to == std::string::npos) break;
                from = to + 1;
            }
            return out;
        }();
        for (const auto& f : filters)
            if (std::strstr(name, f.c_str())) return true;
        return false;
    }

    // What a dump writes is raw: absolute addresses and the executable part of the process's
    // memory map, which tools/profile_report.py turns into module+offset and then into names.
    // Nothing here asks the dynamic loader anything: it does not have to be safe to call from
    // the sampler's thread at the moment some other thread is inside it.
    void Dump()
    {
        if (std::FILE* maps = std::fopen("/proc/self/maps", "r"))
        {
            char line[512];
            while (std::fgets(line, sizeof line, maps))
                if (std::strstr(line, " r-xp ") || std::strstr(line, " r--p ")) // code, and the headers a base is taken from
                {
                    size_t n = std::strlen(line);
                    while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
                    if (std::strchr(line, '/')) LOGI("profile-map %s", line);
                }
            std::fclose(maps);
        }
        struct Snapshot { std::string name; std::vector<uint64_t> frames; uint32_t have; };
        std::vector<Snapshot> snapshots;
        {
            std::lock_guard lock(g_slotLock);
            const int used = g_used.load();
            for (int s = 0; s < used; s++)
            {
                Slot& slot = g_slots[s];
                if (!slot.ring) continue;
                const uint32_t n = slot.written.exchange(0);
                slot.reported = 0;
                const uint32_t have = n < slot.ringSize ? n : slot.ringSize;
                Snapshot snapshot{ slot.name, std::vector<uint64_t>(size_t(have) * kFrames), have };
                for (uint32_t i = 0; i < have; i++)
                    std::memcpy(&snapshot.frames[size_t(i) * kFrames], slot.ring[i].pc,
                                sizeof(Sample));
                snapshots.push_back(std::move(snapshot));
            }
        }
        for (const Snapshot& snapshot : snapshots)
        {
            const auto report = profiler::agg::Aggregate(snapshot.frames.data(),
                                                         snapshot.have, kFrames, 600);
            LOGI("profile: %s: %u samples", snapshot.name.c_str(), snapshot.have);
            auto top = [&](const char* kind, const std::vector<profiler::agg::Row>& rows) {
                for (const auto& row : rows)
                    LOGI("profile-%s %s %u %llx", kind, snapshot.name.c_str(), row.count,
                         (unsigned long long)row.pc);
            };
            top("leaf", report.leaf);
            top("incl", report.inclusive);
        }
        LOGI("profile: dumped, counting again");
    }

    // The executable ranges of /proc/self/maps with each file's base, read the
    // way tools/profile_report.py reads a dump's map lines, so an offset in a
    // guest-cpu line names the same place in the unstripped library.
    struct MapRange { uint64_t start, stop, base; std::string name; };

    std::vector<MapRange> ReadMaps()
    {
        std::vector<MapRange> ranges;
        std::unordered_map<std::string, uint64_t> bases;
        if (std::FILE* maps = std::fopen("/proc/self/maps", "r"))
        {
            char line[512];
            while (std::fgets(line, sizeof line, maps))
            {
                unsigned long long start = 0, stop = 0, offset = 0;
                char perms[8]{};
                int pathAt = 0;
                if (std::sscanf(line, "%llx-%llx %7s %llx %*s %*s %n",
                                &start, &stop, perms, &offset, &pathAt) < 4 || !pathAt)
                    continue;
                std::string path = line + pathAt;
                while (!path.empty() && (path.back() == '\n' || path.back() == '\r' ||
                                         path.back() == ' '))
                    path.pop_back();
                if (path.empty() || path[0] != '/') continue;
                if (offset == 0 && !bases.count(path)) bases[path] = start;
                const size_t slash = path.rfind('/');
                ranges.push_back({ start, stop, 0, path.substr(slash + 1) });
                ranges.back().base = bases.count(path) ? bases[path] : start - offset;
            }
            std::fclose(maps);
        }
        return ranges;
    }

    std::string Locate(const std::vector<MapRange>& ranges, uint64_t pc)
    {
        for (const auto& range : ranges)
            if (pc >= range.start && pc < range.stop)
            {
                char text[128];
                std::snprintf(text, sizeof text, "%s+0x%llx", range.name.c_str(),
                              (unsigned long long)(pc - range.base));
                return text;
            }
        char text[32];
        std::snprintf(text, sizeof text, "0x%llx", (unsigned long long)pc);
        return text;
    }

    // The guest sampler's ten-second report: the hot guest functions of the
    // stretch just played, leaf (where the thread was) and inclusive (what
    // was on its stack). Wall-clock samples, as the header says: a thread
    // waiting shows as the wait, which is itself the answer when the wait is
    // what costs the frame.
    void Report()
    {
        const std::vector<MapRange> ranges = ReadMaps();
        struct Snapshot { std::string name; std::vector<uint64_t> frames; uint32_t have; };
        std::vector<Snapshot> snapshots;
        {
            std::lock_guard lock(g_slotLock);
            const int used = g_used.load();
            for (int s = 0; s < used; s++)
            {
                Slot& slot = g_slots[s];
                if (!slot.ring) continue;
                const uint32_t written = slot.written.load(std::memory_order_acquire);
                uint32_t from = slot.reported;
                slot.reported = written;
                if (written - from > slot.ringSize) from = written - slot.ringSize;
                const uint32_t have = written - from;
                if (have < 10) continue;
                Snapshot snapshot{ slot.name, std::vector<uint64_t>(size_t(have) * kFrames), have };
                for (uint32_t i = 0; i < have; i++)
                    std::memcpy(&snapshot.frames[size_t(i) * kFrames],
                                slot.ring[(from + i) % slot.ringSize].pc, sizeof(Sample));
                snapshots.push_back(std::move(snapshot));
            }
        }
        for (const Snapshot& snapshot : snapshots)
        {
            const auto report = profiler::agg::Aggregate(snapshot.frames.data(),
                                                         snapshot.have, kFrames, kReportTop);
            if (!report.samples) continue;
            LOGI("guest-cpu: %s: %u samples in %d s (%d Hz)", snapshot.name.c_str(),
                 report.samples, kReportSeconds, kGuestCpuHz);
            auto top = [&](const char* kind, const std::vector<profiler::agg::Row>& rows) {
                for (const auto& row : rows)
                    LOGI("guest-cpu %s %s %.1f%% %s (%u)", kind, snapshot.name.c_str(),
                         profiler::agg::Percent(row.count, report.samples),
                         Locate(ranges, row.pc).c_str(), row.count);
            };
            top("leaf", report.leaf);
            top("incl", report.inclusive);
        }
    }

    void SamplerThread()
    {
        const bool guestCpu = g_guestCpu.load();
        const int hz = guestCpu ? kGuestCpuHz : kProfileHz;
        for (int tick = 1;; tick++)
        {
            timespec pause{ 0, 1'000'000'000 / hz };
            nanosleep(&pause, nullptr);
            const int used = g_used.load();
            for (int s = 0; s < used; s++)
                if (const int tid = g_slots[s].tid.load(std::memory_order_relaxed))
                    syscall(SYS_tgkill, getpid(), tid, SIGPROF);
            if (guestCpu && tick % (hz * kReportSeconds) == 0) Report();
            if (tick % hz == 0)
            {
#ifdef PES17_ANDROID
                const std::string trigger = android::GetPaths().external + "/profile_dump";
                if (access(trigger.c_str(), F_OK) == 0) { unlink(trigger.c_str()); Dump(); }
#endif
            }
        }
    }
}

void profiler::Note(const char* name)
{
    if (!name) return;
    // The boot line, either way, at the first thread that registers: off is
    // the default and costs nothing -- no sampler thread, no signal handler,
    // no ring; this check at registration is all of it.
    if (!g_switchLogged.exchange(true))
    {
        if (GuestCpuOn())
            LOGI("guest cpu sampler: switch on (PES17_TESTING_GUEST_CPU=1), %d Hz on the "
                 "guest threads, top functions every %d s", kGuestCpuHz, kReportSeconds);
        else
            LOGI("guest cpu sampler: switch off (PES17_TESTING_GUEST_CPU=0), no sampling");
    }
    if (!Wanted(name)) return;
    int slot = -1;
    {
        std::lock_guard lock(g_slotLock);
        for (int i = 0; i < kSlots; i++)
            if (!g_slots[i].claimed) { slot = i; break; }
        if (slot < 0) return;   // every slot busy: this thread goes unsampled
        Slot& s = g_slots[slot];
        s.claimed = true;
        if (slot >= g_used.load()) g_used.store(slot + 1);
        std::snprintf(s.name, sizeof s.name, "%s", name);
        for (char* c = s.name; *c; c++) if (*c == ' ') *c = '_';
        const uint32_t ringSize = GuestCpuOn() ? kRingGuestCpu : kRingProfile;
        if (s.ringSize != ringSize)
        {
            delete[] s.ring;
            s.ringSize = ringSize;
            s.ring = new Sample[s.ringSize]();
        }
        s.written.store(0);
        s.reported = 0;
    }
    Slot& s = g_slots[slot];
    t_slot = slot;
    if (!g_started.exchange(true))
    {
        g_guestCpu.store(GuestCpuOn());
        struct sigaction action{};
        action.sa_sigaction = Handler;
        action.sa_flags = SA_SIGINFO | SA_RESTART;
        sigemptyset(&action.sa_mask);
        sigaction(SIGPROF, &action, nullptr);
        std::thread(SamplerThread).detach();
        LOGI("profile: sampling started (%s)", g_guestCpu.load()
                 ? "PES17_TESTING_GUEST_CPU" : "PES17_PROFILE");
    }
    s.tid.store(int(syscall(SYS_gettid)), std::memory_order_release);
    LOGI("profile: sampling thread %d (%s)", s.tid.load(), s.name);
}

void profiler::Forget()
{
    if (t_slot < 0) return;
    Slot& s = g_slots[t_slot];
    s.tid.store(0, std::memory_order_release);   // the sampler stops signalling first
    t_slot = -1;
    std::lock_guard lock(g_slotLock);
    s.claimed = false;   // ring and name stay for the next report, then reuse
}
#else
void profiler::Note(const char*) {}
void profiler::Forget() {}
#endif
