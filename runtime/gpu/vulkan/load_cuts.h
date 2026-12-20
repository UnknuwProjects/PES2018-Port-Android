// Own load cuts: sun-shadow casters and low player detail parts.
#pragma once
#include <array>
#include <cmath>
#include <cstdint>
namespace loadcuts {
inline bool SunShadowCaster(bool depthOnly, uint32_t pitch, uint32_t primitive) {
    return depthOnly && pitch == 1024 && primitive >= 4 && primitive <= 6;
}
// Low detail may only remove tiny accessories in a full match. The first
// version treated every indexed draw under 8000 indices near a recorded
// spot as a part: body/kit draws are in that range, spots repeat across
// players, and previous-frame spots survived into menus. On device that
// dropped about 73 draws a frame and players disappeared. These bounds
// keep bodies and menu models whole; the remaining cut is deliberately
// small until a draw can be identified as an accessory by shader/state.
struct PlayerParts {
    static constexpr uint32_t kBigDraw = 8000;
    static constexpr uint32_t kTinyPart = 900;
    static constexpr uint32_t kBudget = 44;
    static constexpr uint32_t kPerSpot = 2;
    static constexpr uint32_t kMatchSpots = 18;
    static constexpr float kSpot = 0.15f;
    struct Spot { float x, z; uint32_t dropped = 0; };
    uint64_t frame = UINT64_MAX;
    std::array<Spot, 32> spots{}, prev{};
    uint32_t count = 0, prevCount = 0, dropped = 0;
    void Begin(uint64_t now) {
        if (now == frame) return;
        frame = now; prev = spots; prevCount = count; count = 0; dropped = 0;
        for (auto& spot : prev) spot.dropped = 0;
    }
    bool Drop(uint64_t now, bool indexed, uint32_t indexCount, float x, float z) {
        Begin(now);
        if (!indexed || !std::isfinite(x) || !std::isfinite(z) ||
            (x == 0.0f && z == 0.0f)) return false;
        if (indexCount >= kBigDraw) {
            if (std::fabs(z) < 34.5f && count < spots.size()) {
                for (uint32_t i = 0; i < count; i++)
                    if (Near(spots[i], x, z)) return false;
                spots[count++] = {x, z, 0};
            }
            return false;
        }
        if (indexCount > kTinyPart || dropped >= kBudget) return false;
        // Draws arrive player by player, so this frame's spot list is not
        // complete when the first accessories arrive. Last frame's list is,
        // but only a full-match list may cull: a menu's two models cannot.
        if (prevCount < kMatchSpots) return false;
        for (uint32_t i = 0; i < prevCount; i++) {
            if (!Near(prev[i], x, z) || prev[i].dropped >= kPerSpot)
                continue;
            prev[i].dropped++;
            dropped++;
            return true;
        }
        return false;
    }
    static bool Near(const Spot& s, float x, float z) {
        return std::fabs(s.x - x) < kSpot && std::fabs(s.z - z) < kSpot;
    }
};
}
