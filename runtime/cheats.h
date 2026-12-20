// The match cheats' decisions, kept pure so a host check can run them
// (tests/cheats_test.cpp). The hooks that apply them live in pes_hooks.cpp,
// the officials' draw drop in renderer_draw.cpp and the turbo clock in
// kernel/misc.cpp.
//
// The guest addresses were read off a build whose cheats work on device:
// the foul decision is two functions (0x8273CD90, 0x8273E7F0) that do
// nothing when skipped, the offside check (0x8273B6A8) answers a player
// index or 255 for none, and the shot-power scale (0x828E7368) divides by
// a 3600 constant and multiplies by a 1000 one -- the cheat swaps that
// 1000 for 2500, which is the same as scaling the answer by 2.5.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>

namespace cheats
{
    // Shot power: the panel sends a factor (1.0-5.0, default 2.5); the
    // hook scales the shot-power answer by it. 0 or 1 means off.
    inline double ShotScale(double wanted)
    {
        if (!(wanted > 1.0)) return 1.0;
        return wanted > 5.0 ? 5.0 : wanted;
    }

    // Foul/offside leniency: the panel sends a percent chance the call
    // is waved away. A tiny xorshift keeps it dependency-free; the roll
    // only happens at decision points, a few times a match.
    struct Leniency
    {
        uint32_t state = 0x9E3779B9u;
        bool Wave(double percent)
        {
            if (!(percent > 0.0)) return false;
            if (percent >= 100.0) return true;
            state ^= state << 13; state ^= state >> 17; state ^= state << 5;
            return (state % 1000u) < uint32_t(percent * 10.0);
        }
    };

    // The turbo clock: guest time runs this many times faster while the
    // switch is on. Anchored, so flipping it never jumps the clock: the
    // anchor pair (host ns, guest ns) is re-based at every rate change and
    // guest time is anchor + (host - anchor) * rate from there.
    struct TurboClock
    {
        int64_t hostAnchorNs = 0;
        int64_t guestAnchorNs = 0;
        int64_t rate = 1;

        int64_t GuestNs(int64_t hostNs, int64_t wantedRate)
        {
            if (wantedRate < 1) wantedRate = 1;
            if (wantedRate > 40) wantedRate = 40;
            if (wantedRate != rate)
            {
                guestAnchorNs = guestAnchorNs + (hostNs - hostAnchorNs) * rate;
                hostAnchorNs = hostNs;
                rate = wantedRate;
            }
            return guestAnchorNs + (hostNs - hostAnchorNs) * rate;
        }
    };

    // Hiding the referee and the linesmen. Their models are the big
    // indexed draws (>= 8000 indices) whose world position -- the model
    // matrix translation in the first vertex constants -- sits on the
    // pitch: linesmen beyond the touchline (|z| >= 34.5, the pitch is
    // 68 m wide), the referee inside it. A geometry (its index address)
    // only counts as an official's once the same geometry has been seen
    // beyond both touchlines, which no player's kit does; from then on
    // its draws are dropped on the side the switch names, and the spot
    // is remembered for the rest of the frame and the next so the small
    // part draws (boots, flag, whistle) standing there drop too.
    struct Officials
    {
        static constexpr float kTouchline = 34.5f;
        static constexpr float kBeyond = 35.5f;
        static constexpr float kSpot = 0.4f;
        static constexpr uint32_t kBigDraw = 8000;
        static constexpr uint32_t kFreshFrames = 300;

        uint64_t frame = UINT64_MAX;
        uint32_t counter = 0;        // frames seen, for freshness
        uint32_t marked = 0;         // index address of the officials' geometry
        uint32_t markedAt = 0;       // counter when it was marked
        uint32_t sideId[2] = {};     // geometry seen beyond each touchline
        struct Spot { float x, z; };
        std::array<Spot, 8> spots{};
        std::array<Spot, 8> prevSpots{};
        uint32_t spotCount = 0, prevSpotCount = 0;

        void BeginFrame(uint64_t now)
        {
            if (now == frame) return;
            frame = now;
            counter++;
            prevSpots = spots;
            prevSpotCount = spotCount;
            spotCount = 0;
        }

        // True when this draw is dropped. x/z are the model translation,
        // hideReferee/hideLinesmen the switches.
        bool Drop(uint64_t now, bool indexed, uint32_t indexCount, uint32_t indexAddress,
                  float x, float z, bool hideReferee, bool hideLinesmen)
        {
            BeginFrame(now);
            if (!indexed || !indexAddress) return false;
            if (indexCount < kBigDraw)
            {
                // A part draw: dropped when it stands on a remembered spot.
                if (x == 0.0f && z == 0.0f) return false;
                for (uint32_t i = 0; i < spotCount; i++)
                    if (Near(spots[i], x, z)) return true;
                for (uint32_t i = 0; i < prevSpotCount; i++)
                    if (Near(prevSpots[i], x, z)) return true;
                return false;
            }
            if (z >= kBeyond || z <= -kBeyond)
            {
                const int side = z > 0 ? 0 : 1;
                sideId[side] = indexAddress;
                if (sideId[1 - side] == indexAddress)
                {
                    marked = indexAddress;
                    markedAt = counter;
                }
            }
            if (!marked || marked != indexAddress) return false;
            if (counter - markedAt > kFreshFrames) return false;
            const bool linesman = std::fabs(z) >= kTouchline;
            if (linesman ? !hideLinesmen : !hideReferee) return false;
            if (spotCount < spots.size()) spots[spotCount++] = { x, z };
            return true;
        }

        static bool Near(const Spot& spot, float x, float z)
        {
            return std::fabs(spot.x - x) < kSpot && std::fabs(spot.z - z) < kSpot;
        }
    };
}
