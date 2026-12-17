// Simulates a restart at a start position: the first frame after the restart is
// still drawn with the old camera. Checks the mouse ends on player 1 on the NEW screen.
#include "../src/projection.hpp"
#include <cstdio>
#include <cmath>
using namespace coop;
static double W = 569, H = 320;
static void cam(float out[16], float camX, float camY) { // ortho * translate(-cam)
    for (int i = 0; i < 16; i++) out[i] = 0;
    out[0] = 2 / W; out[5] = 2 / H; out[10] = -1; out[15] = 1;
    out[12] = -1 - 2 / W * camX; out[13] = -1 - 2 / H * camY;
}
struct Sim { Projection proj; int draws = 0; bool warpPending = true; int warpUntil = 2; double mouseX = 0, mouseY = 0; };
static void drawFrame(Sim& s, float cx, float cy) { float m[16]; cam(m, cx, cy); s.proj.set(m, W, H); s.draws++; }
static void postUpdate(Sim& s, double px, double py) {
    if (!s.warpPending) return;
    double sx = px, sy = py;
    if (s.proj.valid) s.proj.toScreen(px, py, sx, sy);
    s.mouseX = sx; s.mouseY = sy;
    if (s.draws >= s.warpUntil && s.proj.valid) s.warpPending = false;
}
static int fails = 0;
static void check(bool c, char const* m) { std::printf("%s %s\n", c ? "ok:  " : "FAIL:", m); if (!c) fails++; }
int main() {
    // level start at 0%: camera at 0, player at (75,105)
    { Sim s; postUpdate(s, 75, 105); drawFrame(s, 0, 0); postUpdate(s, 75, 105); drawFrame(s, 0, 0); postUpdate(s, 75, 105);
      check(!s.warpPending && std::fabs(s.mouseX - 75) < 0.01 && std::fabs(s.mouseY - 105) < 0.01, "level start: mouse on player 1"); }
    // died at x=8000; restart from a start pos at x=20000. First frame still drawn with the old camera.
    { Sim s; drawFrame(s, 7800, 0); s.warpPending = false;
      s.warpPending = true; s.warpUntil = s.draws + 2;           // resetLevel
      double px = 20000, py = 345;                                // player 1 at the start pos
      postUpdate(s, px, py);                                      // still old camera: placed wrong for now
      bool wrongFirst = std::fabs(s.mouseX - (px - 19850)) > 1;   // (where it would be on the new screen)
      drawFrame(s, 19850, 200); postUpdate(s, px, py);            // new camera drawn once
      drawFrame(s, 19850, 200); postUpdate(s, px, py);            // twice: released here
      check(wrongFirst, "first frame after restart still uses the old camera (the bug)");
      check(!s.warpPending, "released after the new screen is drawn");
      check(std::fabs(s.mouseX - 150) < 0.01 && std::fabs(s.mouseY - 145) < 0.01, "start pos: mouse ends exactly on player 1"); }
    // practice checkpoint behind the camera (camera moves backwards)
    { Sim s; drawFrame(s, 5000, 0); s.warpPending = true; s.warpUntil = s.draws + 2;
      postUpdate(s, 3000, 105); drawFrame(s, 2900, 0); postUpdate(s, 3000, 105); drawFrame(s, 2900, 0); postUpdate(s, 3000, 105);
      check(!s.warpPending && std::fabs(s.mouseX - 100) < 0.01, "checkpoint behind: mouse on player 1"); }
    std::printf(fails ? "\n%d FAILED\n" : "\nall passed\n", fails);
    return fails != 0;
}
