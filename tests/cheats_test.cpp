// The match cheats' pure decisions (runtime/cheats.h): the turbo clock's
// anchoring and the officials' identification.
#include "cheats.h"

#include <cstdio>

static int failures = 0;

static void Check(bool ok, const char* what)
{
    if (!ok)
    {
        std::printf("FAIL: %s\n", what);
        failures++;
    }
}

int main()
{
    using namespace cheats;

    Check(ShotScale(0) == 1.0 && ShotScale(1) == 1.0, "shot off is identity");
    Check(ShotScale(2.5) == 2.5 && ShotScale(99) == 5.0, "shot factor clamps");
    Leniency leniency;
    Check(!leniency.Wave(0) && leniency.Wave(100), "leniency ends are exact");
    int waved = 0;
    for (int i = 0; i < 10000; i++) if (leniency.Wave(50)) waved++;
    Check(waved > 4500 && waved < 5500, "leniency 50 percent is near half");

    // Turbo: rate 1 is identity, flipping never jumps, the rate clamps.
    TurboClock clock;
    Check(clock.GuestNs(1000, 1) == 1000, "turbo off is identity");
    Check(clock.GuestNs(2000, 20) == 2000, "flipping on does not jump");
    Check(clock.GuestNs(3000, 20) == 2000 + 1000 * 20, "turbo runs 20x");
    Check(clock.GuestNs(3000, 1) == 22000, "flipping off does not jump");
    Check(clock.GuestNs(4000, 1) == 23000, "back to 1x from the anchor");
    Check(clock.GuestNs(4000, 999) == 23000, "rate clamps at the flip");
    Check(clock.GuestNs(5000, 999) == 23000 + 1000 * 40, "rate clamps to 40");

    // Officials: a geometry seen beyond both touchlines is marked; only
    // then are its draws dropped, on the side the switch names.
    Officials officials;
    const uint32_t geo = 0x12340000, player = 0x56780000;
    Check(!officials.Drop(1, true, 9000, geo, 0, 36, true, true),
          "first touchline sighting not dropped yet");
    Check(officials.Drop(1, true, 9000, geo, 0, -36, true, true),
          "second touchline marks and drops the linesman");
    Check(officials.Drop(2, true, 9000, geo, 5, 0, true, true),
          "referee inside dropped once marked");
    Check(!officials.Drop(2, true, 9000, geo, 5, 0, false, true),
          "referee kept when only linesmen hide");
    Check(!officials.Drop(2, true, 9000, geo, 0, 36, true, false),
          "linesman kept when only the referee hides");
    Check(!officials.Drop(2, true, 9000, player, 5, 0, true, true),
          "a player's geometry is never dropped");
    Check(!officials.Drop(2, false, 9000, geo, 5, 0, true, true),
          "non-indexed draws untouched");

    // Part draws standing on a dropped official's spot drop with him,
    // this frame and the next, and nowhere else.
    Check(officials.Drop(2, true, 9000, geo, 5, 0, true, true), "referee dropped again");
    Check(officials.Drop(2, true, 100, player, 5.2f, 0.1f, true, true),
          "part draw on the spot dropped");
    Check(!officials.Drop(2, true, 100, player, 9, 0, true, true),
          "part draw elsewhere kept");
    Check(!officials.Drop(2, true, 100, player, 0, 0, true, true),
          "origin part draw kept");
    Check(officials.Drop(3, true, 100, player, 5, 0, true, true),
          "spot remembered into the next frame");
    Check(!officials.Drop(4, true, 100, player, 5, 0, true, true),
          "spot forgotten after that");

    // A stale mark stops dropping.
    Officials stale;
    stale.Drop(1, true, 9000, geo, 0, 36, true, true);
    stale.Drop(1, true, 9000, geo, 0, -36, true, true);
    for (uint64_t frame = 2; frame < 400; frame++)
        stale.Drop(frame, true, 9000, player, 5, 0, true, true);
    Check(!stale.Drop(400, true, 9000, geo, 5, 0, true, true),
          "stale mark no longer drops");

    if (failures) std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
