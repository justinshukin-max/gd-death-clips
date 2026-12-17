#include "../src/projection.hpp"
#include <cstdio>
#include <cmath>
using namespace coop;
static int fails = 0;
static void check(bool c, char const* m) { std::printf("%s %s\n", c ? "ok:  " : "FAIL:", m); if (!c) fails++; }
// column-major helpers
struct M4 { float m[16]; };
static M4 ident() { M4 r{}; r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1; return r; }
static M4 mul(M4 a, M4 b) { M4 r{}; for (int c = 0; c < 4; c++) for (int rr = 0; rr < 4; rr++) { float s = 0; for (int k = 0; k < 4; k++) s += a.m[k * 4 + rr] * b.m[c * 4 + k]; r.m[c * 4 + rr] = s; } return r; }
static M4 trans(float x, float y, float z = 0) { M4 r = ident(); r.m[12] = x; r.m[13] = y; r.m[14] = z; return r; }
static M4 scale(float x, float y, float z = 1) { M4 r = ident(); r.m[0] = x; r.m[5] = y; r.m[10] = z; return r; }
static M4 rotZ(float deg) { float a = deg * 3.14159265f / 180; M4 r = ident(); r.m[0] = std::cos(a); r.m[1] = std::sin(a); r.m[4] = -std::sin(a); r.m[5] = std::cos(a); return r; }
static M4 rotY(float deg) { float a = deg * 3.14159265f / 180; M4 r = ident(); r.m[0] = std::cos(a); r.m[2] = -std::sin(a); r.m[8] = std::sin(a); r.m[10] = std::cos(a); return r; }
static double W = 569, H = 320;
// cocos 2D projection: ortho mapping [0,W]x[0,H] to clip
static M4 ortho() { M4 r = ident(); r.m[0] = 2 / W; r.m[5] = 2 / H; r.m[10] = -1; r.m[12] = -1; r.m[13] = -1; return r; }
// cocos default 3D projection (perspective, eye looking at the screen center)
static M4 persp() {
    float zeye = H / 1.1566f, fov = 60 * 3.14159265f / 180, f = 1 / std::tan(fov / 2), n = 0.5f, fr = zeye + H / 2;
    M4 p{}; p.m[0] = f / (W / H); p.m[5] = f; p.m[10] = (fr + n) / (n - fr); p.m[11] = -1; p.m[14] = 2 * fr * n / (n - fr);
    return mul(p, trans(-W / 2, -H / 2, -zeye));
}
static bool near(double a, double b, double t = 0.05) { return std::fabs(a - b) < t; }
static M4 aroundCenter(M4 m) { return mul(trans(W / 2, H / 2), mul(m, trans(-W / 2, -H / 2))); }
// where a level point is really drawn (independent of Projection)
static void render(M4 m, double x, double y, double& sx, double& sy) {
    double cx = m.m[0] * x + m.m[4] * y + m.m[12], cy = m.m[1] * x + m.m[5] * y + m.m[13], cw = m.m[3] * x + m.m[7] * y + m.m[15];
    sx = (cx / cw + 1) / 2 * W; sy = (cy / cw + 1) / 2 * H;
}
static void testCase(M4 m, char const* name) {
    Projection p; bool ok = p.set(m.m, W, H);
    int bad = 0, n = 0;
    // every mouse spot on screen: the level point it maps to is drawn exactly under the mouse
    for (double sx = 0; sx <= W; sx += 23) for (double sy = 0; sy <= H; sy += 17) {
        double lx, ly, rx, ry;
        if (!p.toLevel(sx, sy, lx, ly)) { bad++; continue; }
        render(m, lx, ly, rx, ry); n++;
        if (!near(rx, sx) || !near(ry, sy)) bad++;
    }
    char buf[200]; std::snprintf(buf, sizeof buf, "%-36s box under mouse at %d screen spots", name, n);
    check(ok && bad == 0, buf);
}
int main() {
    M4 O = ortho(), P = persp();
    M4 cam = trans(-1200, -40);
    M4 zoom = aroundCenter(scale(1.5f, 1.5f));
    M4 flipX = aroundCenter(scale(-1, 1)), flipY = aroundCenter(scale(1, -1));
    M4 r90 = aroundCenter(rotZ(90)), r180 = aroundCenter(rotZ(180)), r37 = aroundCenter(rotZ(37));
    M4 mid1 = aroundCenter(rotY(60)), mid2 = aroundCenter(rotY(135)), mid3 = aroundCenter(rotY(179));
    struct { char const* n; M4 m; } cases[] = {
        {"plain camera", mul(O, cam)},
        {"camera zoom", mul(O, mul(zoom, cam))},
        {"mirror (flipped sideways)", mul(O, mul(flipX, cam))},
        {"upside down", mul(O, mul(flipY, cam))},
        {"sideways then upside down", mul(O, mul(flipY, mul(flipX, cam)))},
        {"screen rotated 90", mul(O, mul(r90, cam))},
        {"screen rotated 180", mul(O, mul(r180, cam))},
        {"screen rotated 37 + zoom", mul(O, mul(r37, mul(zoom, cam)))},
        {"3D camera, plain", mul(P, cam)},
        {"3D camera, mirror flip 1/3 done", mul(P, mul(mid1, cam))},
        {"3D camera, mirror flip 3/4 done", mul(P, mul(mid2, cam))},
        {"3D camera, mirror flip almost done", mul(P, mul(mid3, cam))},
        {"flipped + rotated + zoomed", mul(O, mul(flipX, mul(r37, mul(zoom, cam))))},
    };
    for (auto& c : cases) testCase(c.m, c.n);

    // level -> screen -> level round trip (used for placing the mouse on player 1)
    { M4 m = mul(P, mul(mid1, mul(flipY, cam))); Projection p; p.set(m.m, W, H); int bad = 0;
      for (double x = 1000; x <= 1600; x += 37) for (double y = -100; y <= 400; y += 29) {
          double sx, sy, lx, ly; if (!p.toScreen(x, y, sx, sy) || !p.toLevel(sx, sy, lx, ly) || !near(lx, x) || !near(ly, y)) bad++; }
      check(bad == 0, "level -> screen -> level round trip"); }

    // exactly edge-on during a flip can't be inverted: keep the last good mapping, no jump
    { Projection p; M4 good = mul(O, cam); p.set(good.m, W, H);
      M4 edge = mul(O, mul(aroundCenter(scale(0, 1)), cam));
      bool took = p.set(edge.m, W, H); double lx, ly; bool ok = p.toLevel(100, 100, lx, ly);
      check(!took && ok && near(lx, 1300) && near(ly, 140), "edge-on flip frame keeps the last good mapping"); }

    std::printf(fails ? "\n%d FAILED\n" : "\nall passed\n", fails);
    return fails != 0;
}
