// Own load cuts: sun-shadow casters and low player detail parts.
#pragma once
#include <array>
#include <cmath>
#include <cstdint>
namespace loadcuts {
inline bool SunShadowCaster(bool depthOnly, uint32_t pitch, uint32_t primitive) {
    return depthOnly && pitch == 1024 && primitive >= 4 && primitive <= 6;
}
struct PlayerParts {
    static constexpr uint32_t kBigDraw = 8000;
    static constexpr uint32_t kBudget = 160;
    static constexpr float kSpot = 0.4f;
    struct Spot { float x, z; };
    uint64_t frame = UINT64_MAX;
    std::array<Spot, 32> spots{}, prev{};
    uint32_t count = 0, prevCount = 0, dropped = 0;
    void Begin(uint64_t now) {
        if (now == frame) return;
        frame = now; prev = spots; prevCount = count; count = 0; dropped = 0;
    }
    bool Drop(uint64_t now, bool indexed, uint32_t indexCount, float x, float z) {
        Begin(now);
        if (!indexed || (x == 0.0f && z == 0.0f)) return false;
        if (indexCount >= kBigDraw) {
            if (std::fabs(z) < 34.5f && count < spots.size()) spots[count++] = {x, z};
            return false;
        }
        if (dropped >= kBudget) return false;
        for (uint32_t i = 0; i < count; i++)
            if (Near(spots[i], x, z)) { dropped++; return true; }
        for (uint32_t i = 0; i < prevCount; i++)
            if (Near(prev[i], x, z)) { dropped++; return true; }
        return false;
    }
    static bool Near(const Spot& s, float x, float z) {
        return std::fabs(s.x - x) < kSpot && std::fabs(s.z - z) < kSpot;
    }
};
}
