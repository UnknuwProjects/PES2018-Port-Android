#pragma once
// The PES17_* switches, read one way everywhere: a flag is on when the variable
// is set to anything but "" or "0". Most callers cache the answer in a static;
// the environment does not change under a run.
//
// The settings the pause panel can change mid-match are the exception: they
// live in the registry below, seeded from the environment at first read and
// updated through SetLive when the app sends a new value. Consumers load the
// atomic where they already run per frame, per draw or per present, so a
// change lands on the next frame with no restart. A switch with no live
// consumer simply never registers, and SetLive on it is a no-op beyond
// remembering the value in case a consumer registers later.
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace env
{
    // Null when unset or empty.
    inline const char* Text(const char* name)
    {
        const char* value = std::getenv(name);
        return (value && *value) ? value : nullptr;
    }

    inline bool Flag(const char* name)
    {
        const char* value = Text(name);
        return value && !(value[0] == '0' && value[1] == 0);
    }

    // `base` 0 accepts 0x-prefixed hexadecimal as well.
    inline uint64_t Number(const char* name, uint64_t fallback = 0, int base = 10)
    {
        const char* value = Text(name);
        return value ? std::strtoull(value, nullptr, base) : fallback;
    }

    inline double Real(const char* name, double fallback = 0.0)
    {
        const char* value = Text(name);
        return value ? std::strtod(value, nullptr) : fallback;
    }

    // ---- live switches ---------------------------------------------------
    //
    // One entry per switch name: whether it is unset, set to "0", or set to
    // anything else, and its numeric value when it has one. The state keeps
    // unset apart from off, because some switches default on when unset
    // (display pacing) and some numbers default to a value of their own
    // (the FPS limit's 60).

    struct LiveValue
    {
        std::atomic<int> state{0};    // 0 unset, 1 set to "0", 2 set to anything else
        std::atomic<double> real{0.0};
    };

    inline LiveValue& Live(const char* name)
    {
        static std::mutex lock;
        static std::map<std::string, std::unique_ptr<LiveValue>> values;
        std::lock_guard guard(lock);
        auto& slot = values[name];
        if (!slot)
        {
            slot = std::make_unique<LiveValue>();
            if (const char* text = Text(name))
            {
                slot->real.store(std::strtod(text, nullptr), std::memory_order_relaxed);
                slot->state.store(text[0] == '0' && text[1] == 0 ? 1 : 2,
                                  std::memory_order_relaxed);
            }
        }
        return *slot;
    }

    // The app sent a new value for a switch mid-run. Empty means unset,
    // exactly as nativeSetOption treats it.
    inline void SetLive(const char* name, const char* text)
    {
        LiveValue& value = Live(name);
        if (!text || !*text)
        {
            value.state.store(0, std::memory_order_relaxed);
            value.real.store(0.0, std::memory_order_relaxed);
            return;
        }
        value.real.store(std::strtod(text, nullptr), std::memory_order_relaxed);
        value.state.store(text[0] == '0' && text[1] == 0 ? 1 : 2,
                          std::memory_order_relaxed);
    }

    // 0 unset, 1 off, 2 on.
    inline int LiveState(const char* name)
    {
        return Live(name).state.load(std::memory_order_relaxed);
    }

    inline bool LiveFlag(const char* name)
    {
        return LiveState(name) == 2;
    }

    // A consumer on a per-draw path caches the entry once
    // (static env::LiveValue& x = env::Live("PES17_...")) and loads it
    // directly, instead of paying the registry lookup every draw.
    inline bool LiveFlag(const LiveValue& value)
    {
        return value.state.load(std::memory_order_relaxed) == 2;
    }

    inline double LiveReal(const LiveValue& value, double fallback = 0.0)
    {
        return value.state.load(std::memory_order_relaxed) == 0
            ? fallback
            : value.real.load(std::memory_order_relaxed);
    }

    inline double LiveReal(const char* name, double fallback = 0.0)
    {
        LiveValue& value = Live(name);
        return value.state.load(std::memory_order_relaxed) == 0
            ? fallback
            : value.real.load(std::memory_order_relaxed);
    }

    inline uint64_t LiveNumber(const char* name, uint64_t fallback = 0)
    {
        LiveValue& value = Live(name);
        return value.state.load(std::memory_order_relaxed) == 0
            ? fallback
            : uint64_t(value.real.load(std::memory_order_relaxed));
    }
}
