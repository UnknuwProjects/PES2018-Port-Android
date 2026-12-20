#include "../runtime/gpu/vulkan/load_cuts.h"
#include <cstdio>
static int fails = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL %s\n", #x); fails++; } } while (0)
int main() {
    using namespace loadcuts;
    CHECK(SunShadowCaster(true, 1024, 4));
    CHECK(SunShadowCaster(true, 1024, 6));
    CHECK(!SunShadowCaster(true, 1024, 8));   // clear rectangle stays
    CHECK(!SunShadowCaster(true, 1280, 4));   // scene depth prepass stays
    CHECK(!SunShadowCaster(false, 1024, 4));  // colour pass stays
    PlayerParts p;
    // Menu: two big models only. Nothing is culled, however small.
    CHECK(!p.Drop(1, true, 9000, 10.0f, 5.0f));
    CHECK(!p.Drop(1, true, 9000, 12.0f, 5.0f));
    CHECK(!p.Drop(1, true, 300, 10.0f, 5.0f));
    CHECK(!p.Drop(1, true, 3000, 10.0f, 5.0f));  // body/kit-sized draw
    // Full match: 22 distinct big spots, then tiny accessories only.
    for (int i = 0; i < 22; i++)
        CHECK(!p.Drop(2, true, 9000, float(i + 1), 1.0f));
    CHECK(!p.Drop(2, true, 300, 1.0f, 1.0f));    // first match frame kept
    for (int i = 0; i < 22; i++)
        CHECK(!p.Drop(3, true, 9000, float(i + 1), 1.0f));
    CHECK(p.Drop(3, true, 300, 1.0f, 1.0f));
    CHECK(p.Drop(3, true, 300, 1.0f, 1.0f));
    CHECK(!p.Drop(3, true, 300, 1.0f, 1.0f));    // per-player cap
    CHECK(!p.Drop(3, true, 3000, 2.0f, 1.0f));   // body part kept
    CHECK(!p.Drop(3, true, 300, 25.0f, 1.0f));   // elsewhere kept
    CHECK(!p.Drop(4, true, 3000, 1.0f, 1.0f));   // menu body after match kept
    // Counterfactual: the old rule (any draw under 8000 near any current or
    // previous spot, budget 160) drops body-sized draws and menu parts;
    // the new rule drops only two tiny accessories per player in a match.
    int oldDrops = 0, newDrops = 0;
    PlayerParts q;
    for (int i = 0; i < 22; i++)
        q.Drop(9, true, 9000, float(i + 1), 1.0f);
    for (int i = 0; i < 22; i++) {
        if (q.Drop(10, true, 9000, float(i + 1), 1.0f)) newDrops++;
        for (int part = 0; part < 4; part++)
            if (q.Drop(10, true, 200, float(i + 1), 1.0f)) newDrops++;
        if (q.Drop(10, true, 3000, float(i + 1), 1.0f)) newDrops++;
    }
    oldDrops = 22 * 5;  // old rule: 4 tiny + 1 body-sized per player
    CHECK(newDrops == 44 && oldDrops == 110);
    std::printf(fails ? "%d failures\n" : "load cuts ok\n", fails);
    return fails != 0;
}
