// Stress test for the cursor bot: a scrolling level with spikes, blocks, pillar gaps,
// moving saws and full-height walls that can only be passed through a teleport portal.
// Runs at several FPS and GD speeds (also with a mirrored view) and counts deaths.
#include "../src/bot.hpp"
#include <chrono>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

using namespace coopbot;

struct Obj {
    int kind; // 0 box, 1 circle (saw)
    V c, hs;  // center, half size (box) / radius in hs.x
    float amp = 0, freq = 0, phase = 0; // moving saws
    V base;
};

struct SimWorld : World {
    float camX = 0;
    bool mirror = false;
    int view = 0; // 0 normal, 1 mirrored, 2 rotated 90 + zoomed out 1.3x
    std::vector<Obj> all;
    std::vector<int> near; // indices near the screen
    // rotated view: screen is W x H, the level shows through a 90-degree turn around the center
    V toLevel(V s) const override {
        if (view == 2) { float z = 1.3f; V c{W / 2, H / 2}; V d = s - c; V r{d.y * z, -d.x * z}; return {r.x + camX + W / 2, r.y + 160}; }
        return {(mirror ? W - s.x : s.x) + camX, s.y};
    }
    V toScreen(V l) const override {
        if (view == 2) { float z = 1.3f; V r{l.x - camX - W / 2, l.y - 160}; V d{-r.y / z, r.x / z}; return {d.x + W / 2, d.y + H / 2}; }
        float x = l.x - camX; return {mirror ? W - x : x, l.y};
    }
    int obstacleCount() const override { return (int)near.size(); }
    void obstacleBox(int i, V& mn, V& mx) const override {
        auto const& o = all[near[i]];
        V h = o.kind == 1 ? V{o.hs.x, o.hs.x} : o.hs;
        mn = o.c - h; mx = o.c + h;
    }
    static bool hits(Obj const& o, V p, float h) {
        if (o.kind == 1) {
            float cx = std::clamp(o.c.x, p.x - h, p.x + h), cy = std::clamp(o.c.y, p.y - h, p.y + h);
            float dx = o.c.x - cx, dy = o.c.y - cy;
            return dx * dx + dy * dy <= o.hs.x * o.hs.x;
        }
        return std::fabs(p.x - o.c.x) <= h + o.hs.x && std::fabs(p.y - o.c.y) <= h + o.hs.y;
    }
    bool obstacleHits(int i, V p, float h) const override { return hits(all[near[i]], p, h); }
    std::vector<V> vel; // estimated from the last frame, like the mod does
    int rule = 0; V player; // 1 tether 150, 2 keep away 60, 3 chase (stay right of the player)
    bool allowed(V l) const override {
        float m = 14.f;
        if (rule == 1) return len(l - player) < 150.f - m;
        if (rule == 2) return len(l - player) > 60.f + m;
        if (rule == 3) return l.x > player.x + m;
        return true;
    }
    V obstacleVel(int i) const override { return vel[near[i]]; }
};

struct Result { int deaths = 0, teleports = 0, walls = 0; float seconds = 0; };

static double stepTime = 0; static long steps = 0;
static int g_rule = 0; static bool g_wiggle = false; static bool g_noWalls = false;
static Result run(unsigned seed, float fps, float speed, bool mirror, float levelLen, int view = -1, float density = 1.f, float sawSpeed = 1.f) {
    std::mt19937 rng(seed);
    auto R = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
    SimWorld w;
    w.mirror = mirror;
    w.view = view >= 0 ? view : (mirror ? 1 : 0);
    std::vector<Portal> portals;
    int walls = 0;
    float x = 700;
    while (x < levelLen) {
        int pick = (int)R(0, 10);
        if (g_noWalls && pick >= 9) pick = (int)R(0, 9);
        if (pick < 3) { // spikes on floor and ceiling
            int nsp = 1 + (int)R(0, 3);
            for (int k = 0; k < nsp; k++) {
                w.all.push_back({0, {x + k * 30, 8}, {6, 8}});
                if (R(0, 1) < 0.5f) w.all.push_back({0, {x + k * 30, 312}, {6, 8}});
            }
            x += nsp * 30 + R(60, 160) / density;
        } else if (pick < 5) { // floating blocks
            int nb = 1 + (int)R(0, 4);
            for (int k = 0; k < nb; k++) w.all.push_back({0, {x + R(0, 120), R(40, 280)}, {15, 15}});
            x += R(150, 260) / density;
        } else if (pick < 7) { // pillar with a gap
            float gapY = R(70, 250), gap = R(60, 100);
            float bot = gapY - gap / 2, top = gapY + gap / 2;
            w.all.push_back({0, {x, bot / 2}, {15, bot / 2}});
            w.all.push_back({0, {x, (top + 320) / 2}, {15, (320 - top) / 2}});
            x += R(160, 260) / density;
        } else if (pick < 9) { // moving saw
            Obj o{1, {x, 160}, {R(18, 30), 0}};
            o.amp = R(40, 110); o.freq = R(0.25f, 0.7f) * sawSpeed; o.phase = R(0, 6.28f); o.base = {x, R(120, 200)};
            w.all.push_back(o);
            x += R(160, 240) / density;
        } else { // full-height wall: only a teleport portal gets you past it
            x += 150;
            float py = R(80, 240);
            Portal p;
            p.inCenter = {x - 130, py};
            p.inMin = {x - 142, py - 37}; p.inMax = {x - 118, py + 37};
            p.outCenter = {x + 110, py};
            portals.push_back(p);
            w.all.push_back({0, {x, 160}, {15, 160}});
            walls++;
            x += 330;
        }
    }
    w.portals = portals;
    // keep pillar gaps open: no floating block may sit in a pillar's gap (that would be an
    // impossible wall with no portal, which nothing can get past)
    std::vector<float> pillarX;
    for (auto const& o : w.all) if (o.kind == 0 && o.hs.y > 20 && o.hs.y < 160) pillarX.push_back(o.c.x);
    w.all.erase(std::remove_if(w.all.begin(), w.all.end(), [&](Obj const& o) {
        if (!(o.kind == 0 && o.hs.x == 15 && o.hs.y == 15)) return false;
        for (float px : pillarX) if (std::fabs(o.c.x - px) < 60) return true;
        return false;
    }), w.all.end());

    Bot bot;
    bot.wiggle = g_wiggle;
    if (g_rule == 3) bot.lookahead[1] = 0.45f;
    w.rule = g_rule;
    float still = 0, maxStill = 0; V lastDot{};
    float dt = 1.f / fps, t = 0, half = 6.f;
    V dot = w.toScreen({w.camX + 120, 160});
    Result res;
    res.walls = walls;
    float tpCool = 0, grace = 0.6f; // the mod gives a safe moment at spawn too
    while (w.camX < levelLen) {
        t += dt;
        w.camX += speed * dt;
        w.camVel = {speed, 0};
        if (w.vel.size() != w.all.size()) w.vel.assign(w.all.size(), V{});
        for (size_t k = 0; k < w.all.size(); k++) {
            auto& o = w.all[k];
            if (o.amp <= 0) continue;
            V old = o.c;
            o.c = {o.base.x, o.base.y + o.amp * std::sin(o.phase + 6.2832f * o.freq * t)};
            w.vel[k] = (o.c - old) * (1.f / dt);
        }
        w.near.clear();
        for (int i = 0; i < (int)w.all.size(); i++)
            if (w.all[i].c.x > w.camX - 300 && w.all[i].c.x < w.camX + w.W + 500) w.near.push_back(i);

        auto t0 = std::chrono::steady_clock::now();
        w.player = {w.camX + 150, 160 + 60 * std::sin(t * 1.3f)};
        dot = bot.step(w, dot, dt, half);
        stepTime += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); steps++;
        dot.x = std::clamp(dot.x, 0.f, w.W);
        dot.y = std::clamp(dot.y, 0.f, w.H);
        if (getenv("TRACE") && std::fabs(t - atof(getenv("TRACE"))) < 2.5f && ((int)(t * 1000) % 100) < (int)(dt * 1000) + 1 || getenv("ALLF")) {
            std::printf("  t=%.2f dot=(%.0f,%.0f) player=(%.0f,%.0f) d=%.0f nearby:", t, dot.x, dot.y, w.toScreen(w.player).x, w.toScreen(w.player).y, len(w.toLevel(dot) - w.player));
            for (int i : w.near) { V sc = w.toScreen(w.all[i].c); if (std::fabs(sc.x - dot.x) < 260) std::printf(" [%s x%.0f y%.0f hs%.0f,%.0f]", w.all[i].kind ? "saw" : "box", sc.x, sc.y, w.all[i].hs.x, w.all[i].hs.y); }
            std::printf("\n");
        }

        // the game's teleport rule (same as the mod)
        V L = w.toLevel(dot);
        tpCool -= dt;
        if (tpCool <= 0)
            for (auto const& p : portals)
                if (L.x + half >= p.inMin.x && L.x - half <= p.inMax.x && L.y + half >= p.inMin.y && L.y - half <= p.inMax.y) {
                    L = p.outCenter + (L - p.inCenter);
                    dot = w.toScreen(L);
                    dot.x = std::clamp(dot.x, 0.f, w.W);
                    dot.y = std::clamp(dot.y, 0.f, w.H);
                    L = w.toLevel(dot);
                    res.teleports++;
                    tpCool = 0.3f;
                    break;
                }
        // mode rules
        if (grace <= 0 && w.rule) {
            V Lp = w.toLevel(dot);
            bool broke = (w.rule == 1 && len(Lp - w.player) > 150.f) || (w.rule == 2 && len(Lp - w.player) < 60.f) || (w.rule == 3 && Lp.x < w.player.x);
            if (broke) { res.deaths++; grace = 0.6f; if (getenv("WHY")) std::printf("   rule %d broken t=%.2f\n", w.rule, t); }
        }
        if (g_wiggle && grace <= 0) { still = len(dot - lastDot) < 3.f ? still + dt : 0.f; maxStill = std::max(maxStill, still); }
        lastDot = dot;
        if (g_wiggle && maxStill > 1.f) { res.deaths++; maxStill = 0; still = 0; if (getenv("WHY")) std::printf("   stood still t=%.2f\n", t); }
        // death check with the exact hitbox
        grace -= dt;
        if (grace <= 0)
        for (int i : w.near)
            if (SimWorld::hits(w.all[i], L, half)) {
                res.deaths++;
                if (getenv("WHY")) {
                    auto const& o = w.all[i];
                    std::printf("   death t=%.2f kind=%s moving=%d dot=(%.0f,%.0f) obj=(%.0f,%.0f) hs=(%.0f,%.0f) badNowAtDot=%d\n", t,
                                o.kind ? "saw" : "box", o.amp > 0, L.x - w.camX, L.y, o.c.x - w.camX, o.c.y, o.hs.x, o.hs.y, (int)bot.cellBadNow(dot));
                }
                dot = w.toScreen({w.camX + 120, 160}); // respawn somewhere safe-ish
                bot.reset();
                grace = 0.6f;
                break;
            }
    }
    res.seconds = t;
    return res;
}

int main() {
    if (getenv("F4")) { Result r = run(1000 + 30 * 7 + 576, 30, 576, false, 40000); std::printf("deaths %d\n", r.deaths); return 0; }
    if (getenv("CH")) { g_rule = 3; g_noWalls = true; Result r = run(9000 + 3 * 101 + 30 + 2, 30, 387, false, 25000); std::printf("deaths %d\n", r.deaths); return 0; }
    if (getenv("TETH")) { g_rule = 1; Result r = run(9000 + 101 + 144 + 2, 144, 387, false, 25000); std::printf("deaths %d\n", r.deaths); return 0; }
    if (getenv("ONE")) { Result r = run(5000 + 2 * 31 + 144, 144, 311, false, 30000, 0, 1.6f, 1.8f); std::printf("deaths %d\n", r.deaths); return 0; }
    int fails = 0, total = 0, totalWalls = 0, totalTp = 0;
    float totalSec = 0;
    float fpsList[] = {30, 60, 144, 240, 360};
    struct { char const* n; float v; } speeds[] = {{"0.5x", 251}, {"1x", 311}, {"2x", 387}, {"3x", 468}, {"4x", 576}};
    for (bool mirror : {false, true})
        for (float fps : fpsList)
            for (auto sp : speeds) {
                Result r = run(1000 + (unsigned)fps * 7 + (unsigned)sp.v + (mirror ? 99 : 0), fps, sp.v, mirror, 40000);
                total += r.deaths;
                totalWalls += r.walls;
                totalTp += r.teleports;
                totalSec += r.seconds;
                bool ok = r.deaths == 0 && r.teleports >= r.walls;
                if (!ok) fails++;
                std::printf("%s %3.0f FPS %-4s %s  %5.1fs  deaths %d  walls %d  portals used %d\n", ok ? "ok:  " : "FAIL:", fps, sp.n,
                            mirror ? "mirrored" : "normal  ", r.seconds, r.deaths, r.walls, r.teleports);
            }
    std::printf("\nHARD: denser levels, faster saws, rotated+zoomed view, more seeds\n");
    int hardRuns = 0;
    for (int seed = 0; seed < 6; seed++)
        for (float fps : {30.f, 60.f, 144.f, 240.f})
            for (int view : {0, 1, 2}) {
                float v = speeds[(seed + (int)fps) % 5].v;
                Result r = run(5000 + seed * 31 + (unsigned)fps + view * 7, fps, v, view == 1, 30000, view, 1.6f, 1.8f);
                hardRuns++;
                total += r.deaths; totalWalls += r.walls; totalTp += r.teleports; totalSec += r.seconds;
                // rotated view shows open space beyond the corridor, so walls can be gone around there
                bool ok = r.deaths == 0 && (view == 2 || r.teleports >= r.walls);
                if (!ok) { fails++; std::printf("FAIL: seed %d %3.0f FPS speed %.0f view %d deaths %d walls %d tp %d\n", seed, fps, v, view, r.deaths, r.walls, r.teleports); }
            }
    std::printf("hard runs: %d\n", hardRuns);
    std::printf("\nMODES: tether, keep away, chase, keep moving\n");
    int modeRuns = 0;
    char const* names[] = {"", "Tether", "Keep Away", "Chase", "Keep Moving"};
    for (int rule = 1; rule <= 4; rule++)
        for (float fps : {30.f, 60.f, 144.f, 240.f})
            for (int sp = 0; sp < 5; sp += 2) {
                g_rule = rule == 4 ? 0 : rule; g_wiggle = rule == 4; g_noWalls = rule != 4;
                Result r = run(9000 + rule * 101 + (unsigned)fps + sp, fps, speeds[sp].v, false, 25000);
                modeRuns++;
                total += r.deaths; totalSec += r.seconds;
                if (r.deaths) { fails++; std::printf("FAIL: %s %3.0f FPS %s deaths %d\n", names[rule], fps, speeds[sp].n, r.deaths); }
            }
    g_rule = 0; g_wiggle = false; g_noWalls = false;
    std::printf("mode runs: %d\n", modeRuns);
    std::printf("bot time per frame: %.3f ms average\n", stepTime / steps * 1000);
    std::printf("\n%d runs, %.0f seconds of play, %d walls passed by portal (%d portal uses), %d deaths\n", 50 + 72 + 48, totalSec, totalWalls, totalTp, total);
    std::printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
