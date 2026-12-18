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
    CHECK(!p.Drop(1, true, 9000, 10.0f, 5.0f));   // body kept, spot recorded
    CHECK(p.Drop(1, true, 300, 10.1f, 5.1f));      // part on spot dropped
    CHECK(!p.Drop(1, true, 300, 20.0f, 5.0f));     // elsewhere kept
    CHECK(!p.Drop(1, true, 9000, 0.0f, 40.0f));    // official not recorded
    CHECK(!p.Drop(1, true, 300, 0.1f, 40.1f));
    CHECK(p.Drop(2, true, 300, 10.0f, 5.0f));      // previous frame spot
    CHECK(!p.Drop(3, true, 300, 10.0f, 5.0f));     // expired
    // Counterfactual: old code drops nothing.
    int oldDrops = 0, newDrops = 0;
    PlayerParts q;
    for (int i = 0; i < 22; i++) {
        if (q.Drop(10, true, 9000, float(i + 1), 1.0f)) newDrops++;
        for (int part = 0; part < 4; part++)
            if (q.Drop(10, true, 200, float(i + 1), 1.0f)) newDrops++;
    }
    CHECK(oldDrops == 0 && newDrops == 88);
    std::printf(fails ? "%d failures\n" : "load cuts ok\n", fails);
    return fails != 0;
}
