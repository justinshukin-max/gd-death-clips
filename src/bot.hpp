#pragma once
// Cursor bot: plays the mouse player. Every frame it builds a safety map of the
// screen (a grid of cells), checks each cell now and a little into the future
// (static obstacles drift across the screen as the camera moves), then finds a safe
// path with BFS to the best spot and moves along it. Blue teleport portals are part
// of the map: stepping into one jumps to where the dot comes out of the orange one,
// so the bot uses portals to get past walls. Pure C++ so it's tested outside the game.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <queue>
#include <vector>

namespace coopbot {

struct V {
    float x = 0, y = 0;
};
inline V operator+(V a, V b) { return {a.x + b.x, a.y + b.y}; }
inline V operator-(V a, V b) { return {a.x - b.x, a.y - b.y}; }
inline V operator*(V a, float k) { return {a.x * k, a.y * k}; }
inline float len(V a) { return std::sqrt(a.x * a.x + a.y * a.y); }

struct Portal {
    V inMin, inMax; // blue portal hitbox (level space)
    V inCenter, outCenter;
};

// What the bot needs to know about the game. Level space = where objects are;
// screen space = where the mouse is.
struct World {
    float W = 569, H = 320; // screen size
    V camVel;               // how fast the view moves through the level (level units / s)
    std::vector<Portal> portals;
    virtual ~World() = default;
    virtual V toLevel(V s) const = 0;
    virtual V toScreen(V l) const = 0;
    virtual int obstacleCount() const = 0;
    virtual void obstacleBox(int i, V& mn, V& mx) const = 0;              // level-space bounding box
    virtual bool obstacleHits(int i, V levelCenter, float half) const = 0; // square of half-size `half` touches it?
    virtual bool allowed(V level) const { (void)level; return true; }      // mode rules (tether, keep away, chase)
    virtual V obstacleVel(int i) const { (void)i; return {}; }             // moving objects (level units / s)
};

class Bot {
public:
    float cellPx = 8.f;      // grid cell size on screen
    float speed = 2600.f;    // max mouse speed, screen px / s
    float margin = 3.f;      // extra safety around the hitbox (level units)
    bool wiggle = false;     // Keep Moving mode: never sit still
    bool havePrefer = false; V prefer; // where a player would want to be (screen)
    float lookahead[2] = {0.12f, 0.30f}; // Chase mode uses a longer second lookahead (0.45s)

    // returns where the dot should be this frame (screen space)
    V step(World const& w, V cur, float dt, float half) {
        nx = std::max(1, (int)std::ceil(w.W / cellPx));
        ny = std::max(1, (int)std::ceil(w.H / cellPx));
        int n = nx * ny;
        badNow.assign(n, 0);
        hard.assign(n, 0);
        badSoon.assign(n, 0);
        portalOf.assign(n, -1);
        levelOf.resize(n);
        for (int j = 0; j < ny; j++)
            for (int i = 0; i < nx; i++) levelOf[j * nx + i] = w.toLevel(center(i, j));

        // how big a cell is in the level (zoom), so the map has no holes between cells
        float lvlCell = len(w.toLevel(V{cellPx, 0}) - w.toLevel(V{0, 0}));
        // safety margin grows with how far things move between frames (low FPS / fast speeds)
        float perFrame = len(w.camVel) * dt;
        float h = half + margin + perFrame * 0.35f + lvlCell * 0.5f;

        for (int c = 0; c < n; c++) if (!w.allowed(levelOf[c])) badNow[c] = 1;
        // "now" also covers the next frame (where the dot will be when the game checks it);
        // "soon" looks further ahead. Moving objects are predicted from their speed.
        float times[4] = {0.f, std::max(dt, 1.f / 240.f) * 1.5f, lookahead[0], lookahead[1]};
        for (int o = 0, cnt = w.obstacleCount(); o < cnt; o++) {
            V mn0, mx0;
            w.obstacleBox(o, mn0, mx0);
            V ov = w.obstacleVel(o);
            for (int k = 0; k < 4; k++) {
                V shift = (w.camVel - ov) * times[k]; // relative motion of the obstacle vs a fixed screen spot
                V mn = mn0 - shift - V{h, h}, mx = mx0 - shift + V{h, h};
                int i0, i1, j0, j1;
                if (!cellRange(w, mn, mx, i0, i1, j0, j1)) continue;
                for (int j = j0; j <= j1; j++)
                    for (int i = i0; i <= i1; i++) {
                        int c = j * nx + i;
                        auto& flag = k < 2 ? badNow[c] : badSoon[c];
                        if (flag && (k >= 2 || hard[c])) continue;
                        if (!flag && w.obstacleHits(o, levelOf[c] + shift, h)) flag = 1;
                        if (k < 2 && flag && !hard[c] && w.obstacleHits(o, levelOf[c] + shift, half + 1.f)) hard[c] = 1;
                    }
            }
        }
        for (int c = 0; c < n; c++) badSoon[c] |= badNow[c];

        // portals: a cell touching a blue portal leads to where the dot comes out.
        // If that exit is off screen or unsafe, the portal is avoided like a wall
        // (touching it by accident would throw the dot somewhere deadly).
        exitOf.assign(n, -1);
        for (size_t p = 0; p < w.portals.size(); p++) {
            auto const& pt = w.portals[p];
            int i0, i1, j0, j1;
            // the portal drifts across the screen too: also mark where it will be shortly
            V drift = w.camVel * lookahead[0];
            if (!cellRange(w, pt.inMin - drift - V{h, h}, pt.inMax + V{h, h}, i0, i1, j0, j1)) continue;
            for (int j = j0; j <= j1; j++)
                for (int i = i0; i <= i1; i++) {
                    int c = j * nx + i;
                    V L = levelOf[c];
                    bool touching = !(L.x + half < pt.inMin.x || L.x - half > pt.inMax.x || L.y + half < pt.inMin.y || L.y - half > pt.inMax.y);
                    bool nearIt = !(L.x + h < pt.inMin.x || L.x - h > pt.inMax.x || L.y + h < pt.inMin.y || L.y - h > pt.inMax.y);
                    V Lf = L + drift;
                    bool nearSoon = !(Lf.x + h < pt.inMin.x || Lf.x - h > pt.inMax.x || Lf.y + h < pt.inMin.y || Lf.y - h > pt.inMax.y);
                    if (!nearIt) { if (nearSoon) badSoon[c] = 1; continue; }
                    V out = w.toScreen(pt.outCenter + (L - pt.inCenter));
                    int ea = (int)std::floor(out.x / cellPx), eb = (int)std::floor(out.y / cellPx);
                    bool exitOk = ea >= 1 && eb >= 1 && ea < nx - 1 && eb < ny - 1 && !badSoon[eb * nx + ea] && !badNow[eb * nx + ea];
                    badSoon[c] = 1; // never wait next to a portal
                    if (!exitOk) { badNow[c] = 1; if (touching) hard[c] = 1; continue; }
                    if (touching) { portalOf[c] = (int)p; exitOf[c] = eb * nx + ea; }
                }
        }

        // clearance: how many safe-soon cells around each cell (summed-area table)
        std::vector<int> sat((nx + 1) * (ny + 1), 0);
        for (int j = 0; j < ny; j++)
            for (int i = 0; i < nx; i++)
                sat[(j + 1) * (nx + 1) + i + 1] = (badSoon[j * nx + i] ? 0 : 1) + sat[j * (nx + 1) + i + 1] +
                                                  sat[(j + 1) * (nx + 1) + i] - sat[j * (nx + 1) + i];
        auto clearance = [&](int i, int j) {
            int r = 3, a = std::max(0, i - r), b = std::min(nx - 1, i + r), c = std::max(0, j - r), d = std::min(ny - 1, j + r);
            return sat[(d + 1) * (nx + 1) + b + 1] - sat[c * (nx + 1) + b + 1] - sat[(d + 1) * (nx + 1) + a] + sat[c * (nx + 1) + a];
        };

        // shortest safe path from where the dot is. Safe cells cost 1; the safety margin
        // costs a lot (only used to escape when squeezed); real hitboxes are walls.
        int ci = std::clamp((int)(cur.x / cellPx), 0, nx - 1), cj = std::clamp((int)(cur.y / cellPx), 0, ny - 1);
        int start = cj * nx + ci;
        dist.assign(n, -1);
        prev.assign(n, -1);
        std::vector<int> cost(n, 1 << 29);
        using QE = std::pair<int, int>;
        std::priority_queue<QE, std::vector<QE>, std::greater<QE>> q;
        cost[start] = 0;
        q.push({0, start});
        auto relax = [&](int from, int to, int c) {
            if (c < cost[to]) { cost[to] = c; prev[to] = from; q.push({c, to}); }
        };
        while (!q.empty()) {
            auto [cc, c] = q.top();
            q.pop();
            if (cc != cost[c]) continue;
            dist[c] = cc;
            if (portalOf[c] >= 0 && c != start) { // stepping in here teleports: continue from the exit
                int ec = exitOf[c];
                if (ec >= 0 && !badNow[ec]) relax(c, ec, cc + 2);
                continue;
            }
            int i = c % nx, j = c / nx;
            for (int dj = -1; dj <= 1; dj++)
                for (int di = -1; di <= 1; di++) {
                    if (!di && !dj) continue;
                    int a2 = i + di, b2 = j + dj;
                    if (a2 < 0 || b2 < 0 || a2 >= nx || b2 >= ny) continue;
                    int nc = b2 * nx + a2;
                    if (hard[nc]) continue;
                    if (di && dj && (hard[j * nx + a2] || hard[b2 * nx + i])) continue; // no corner cutting
                    int step = (di && dj) ? 3 : 2;
                    if (badNow[nc]) step += 16;
                    relax(c, nc, cc + step);
                }
        }

        // where the view is heading: obstacles drift in from that side, so sit upstream
        V a = w.toScreen(levelOf[(ny / 2) * nx + nx / 2]);
        V b = w.toScreen(levelOf[(ny / 2) * nx + nx / 2] + w.camVel * 0.25f);
        V drift = a - b; // screen motion of a static object
        float dl = len(drift);
        V pref{w.W * 0.5f, w.H * 0.5f};
        if (dl > 1e-3f) pref = pref - drift * (w.W * 0.18f / dl);
        if (havePrefer) pref = prefer; // play next to player 1, like a second player

        stillTime = len(cur - lastPos) < 3.f ? stillTime + dt : 0.f;
        lastPos = cur;
        bool forceMove = wiggle && stillTime > 0.3f;

        int best = -1;
        float bestScore = -1e30f;
        for (int c = 0; c < n; c++) {
            if (dist[c] < 0 || badSoon[c] || badNow[c] || portalOf[c] >= 0) continue;
            V s = center(c % nx, c / nx);
            if (forceMove && len(s - cur) < 30.f) continue;
            float score = (float)clearance(c % nx, c / nx) - 40.f * len(s - pref) / w.W - 0.03f * dist[c];
            if (c == target) score += 4.f; // don't flip between equal spots
            if (score > bestScore) { bestScore = score; best = c; }
        }
        if (best < 0) {
            // nothing safe for the future: at least get somewhere safe right now
            for (int c = 0; c < n; c++)
                if (dist[c] >= 0 && !badNow[c] && portalOf[c] < 0) {
                    float score = -(float)dist[c];
                    if (score > bestScore) { bestScore = score; best = c; }
                }
        }
        if (best < 0) {
            // squeezed: go to the reachable spot farthest from any real hitbox
            std::vector<int> away(n, -1);
            std::queue<int> bq;
            for (int c = 0; c < n; c++) if (hard[c]) { away[c] = 0; bq.push(c); }
            while (!bq.empty()) {
                int c = bq.front();
                bq.pop();
                int i = c % nx, j = c / nx;
                int nb[4] = {i > 0 ? c - 1 : -1, i < nx - 1 ? c + 1 : -1, j > 0 ? c - nx : -1, j < ny - 1 ? c + nx : -1};
                for (int d : nb) if (d >= 0 && away[d] < 0) { away[d] = away[c] + 1; bq.push(d); }
            }
            for (int c = 0; c < n; c++)
                if (dist[c] >= 0 && !hard[c] && portalOf[c] < 0) {
                    float score = (float)(away[c] < 0 ? 99 : away[c]) * 10.f - 0.01f * dist[c];
                    if (score > bestScore) { bestScore = score; best = c; }
                }
        }
        if (best < 0) return cur; // trapped
        target = best;

        // walk the path from the start toward the target, as far as speed allows
        path.clear();
        for (int c = best; c != -1 && c != start; c = prev[c]) path.push_back(c);
        std::reverse(path.begin(), path.end());
        float budget = speed * dt;
        V pos = cur;
        for (int c : path) {
            V p = center(c % nx, c / nx);
            if (portalOf[c] >= 0) { // walk into the portal; the game teleports the dot
                V d = p - pos;
                float l = len(d);
                if (l <= budget) pos = p;
                else pos = pos + d * (budget / l);
                return pos;
            }
            V d = p - pos;
            float l = len(d);
            if (l <= budget) { pos = p; budget -= l; continue; }
            pos = pos + d * (budget / l);
            break;
        }
        pos.x = std::clamp(pos.x, 0.f, w.W);
        pos.y = std::clamp(pos.y, 0.f, w.H);
        return pos;
    }

    void reset() { target = -1; stillTime = 0.f; }

    // for tests / debugging
    bool cellBadNow(V s) const { int c = cellAt(s); return c >= 0 && badNow[c]; }

private:
    int nx = 1, ny = 1, target = -1;
    float stillTime = 0.f;
    V lastPos;
    std::vector<uint8_t> badNow, badSoon, hard;
    std::vector<int> portalOf, exitOf, dist, prev, path;
    std::vector<V> levelOf;

    V center(int i, int j) const { return {(i + 0.5f) * cellPx, (j + 0.5f) * cellPx}; }
    int cellAt(V s) const {
        int i = (int)(s.x / cellPx), j = (int)(s.y / cellPx);
        if (i < 0 || j < 0 || i >= nx || j >= ny) return -1;
        return j * nx + i;
    }
    // screen cells covering a level-space box (works with rotated/flipped views)
    bool cellRange(World const& w, V mn, V mx, int& i0, int& i1, int& j0, int& j1) const {
        V c[4] = {w.toScreen(mn), w.toScreen({mx.x, mn.y}), w.toScreen(mx), w.toScreen({mn.x, mx.y})};
        float a = 1e30f, b = -1e30f, d = 1e30f, e = -1e30f;
        for (auto& p : c) { a = std::min(a, p.x); b = std::max(b, p.x); d = std::min(d, p.y); e = std::max(e, p.y); }
        i0 = std::max(0, (int)std::floor(a / cellPx));
        i1 = std::min(nx - 1, (int)std::floor(b / cellPx));
        j0 = std::max(0, (int)std::floor(d / cellPx));
        j1 = std::min(ny - 1, (int)std::floor(e / cellPx));
        return i0 <= i1 && j0 <= j1;
    }
};

} // namespace coopbot
