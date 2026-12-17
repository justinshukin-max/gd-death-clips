#include "../src/transition.hpp"
#include <cstdio>
using namespace coop;
static int fails = 0;
#define CHECK(c, msg) do { if (!(c)) { std::printf("FAIL: %s\n", msg); fails++; } else std::printf("ok:   %s\n", msg); } while (0)
int main() {
    PlayerState a; a.x = 1000; a.y = 105;
    float dt60 = 1.f / 60, dt240 = 1.f / 240, dt10 = 1.f / 10;
    auto b = a; b.x += 10.4f; // normal speed frame
    CHECK(decide(a, b, dt60) == Action::None, "normal running does nothing");
    b = a; b.y += 60; b.x += 10; CHECK(decide(a, b, dt60) == Action::None, "orb/pad launch (big y jump) does nothing");
    b = a; b.x += 1100 * dt10; CHECK(decide(a, b, dt10) == Action::None, "4x speed at 10 FPS isn't a teleport");
    b = a; b.x += 1100 * dt60 * 2; CHECK(decide(a, b, dt60) == Action::None, "speed portal does nothing");
    b = a; b.gamemode = 1; CHECK(decide(a, b, dt60) == Action::Grace, "ship portal: grace only, cursor untouched");
    b = a; b.dual = true; CHECK(decide(a, b, dt60) == Action::Grace, "dual portal: grace only");
    // gravity orb: nothing in state changes except y velocity
    b = a; b.y -= 5; CHECK(decide(a, b, dt240) == Action::None, "gravity orb/portal does nothing");
    b = a; b.y += 400; CHECK(decide(a, b, dt60) == Action::Carry, "teleport portal carries the dot");
    b = a; b.x += 3000; CHECK(decide(a, b, dt240) == Action::Carry, "far teleport carries the dot");
    b = a; b.goingLeft = true; CHECK(decide(a, b, dt60) == Action::Carry, "mirror portal carries (flips) the dot");
    float ox = 50, oy = 20; carryOffset(ox, oy, a, b);
    CHECK(ox == -50 && oy == 20, "mirror flips the dot to stay ahead");
    b = a; b.sideways = true; CHECK(decide(a, b, dt60) == Action::Carry, "sideways rotation carries the dot");
    // repeated orb hits over many frames never move the cursor
    int carries = 0; PlayerState p = a;
    for (int i = 0; i < 600; i++) { auto n = p; n.x += 5.2f; n.y += (i % 20 < 10 ? 8.f : -8.f); if (decide(p, n, dt240) == Action::Carry) carries++; p = n; }
    CHECK(carries == 0, "600 frames of orb bouncing: cursor never moved");
    std::printf(fails ? "\n%d FAILED\n" : "\nall passed\n", fails);
    return fails != 0;
}
