// Countries apart: messages take 150 ms each way (+ jitter). Checks the follower runs in
// real time (no freezing), stays at the main player's "now", and corrects its player.
#include "../src/session.hpp"
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <deque>
#include <random>
using namespace coopnet;
struct Pkt { double at; std::string topic, payload; };
// cube-like: holding jumps whenever on the ground, normal gravity
struct Sim { int tick = 0; double y = 0, vy = 0; bool held = false;
    void step() { if (held && y <= 0) vy = 4.6; vy -= 0.105; y += vy; if (y < 0) { y = 0; vy = 0; } tick++; } };
int main() {
    double oneWay = getenv("OW") ? atof(getenv("OW")) : 0.150, jitter = getenv("OW") ? 0 : 0.03;
    std::mt19937 rng(3);
    std::uniform_real_distribution<double> J(0, jitter);
    Session M, F;
    M.myId = "m"; M.myName = "Main"; F.myId = "f"; F.myName = "Mouse";
    M.code = F.code = "ROOM1"; M.isHost = true; M.hostId = F.hostId = "m";
    M.peers = F.peers = {{"m", "Main", RoleMain, 0}, {"f", "Mouse", RoleMouse, 0}};
    std::deque<Pkt> toF, toM;
    Sim main, fol;
    double hist[200000], histv[200000]; // follower's y and y-speed per tick
    double t = 0, dt = 1.0 / 60, ftAcc = 0;
    Snap lastSnap{}, prevSnap{}; double lastSnapAt = 0; int haveSnaps = 0;
    int frozenFrames = 0, frames = 0, maxLag = 0; double sumErr = 0, maxErr = 0; int errN = 0;
    bool down = false; int nextIn = 30; std::uniform_int_distribution<int> gap(10, 80);
    for (int frame = 0; frame < 60 * 30; frame++) { // 30 seconds
        t += dt;
        // main plays live
        for (int k = 0; k < 4; k++) {
            if (main.tick == nextIn) { down = !down; main.held = down; M.sendInput(main.tick, down, 1, true); nextIn += gap(rng); }
            main.step();
        }
        M.sendWatermark({main.tick, 0, (float)main.y, 0, main.vy});
        for (auto& o : M.out) toF.push_back({t + oneWay + J(rng), o.topic, o.payload}); M.out.clear();
        F.ping(t);
        for (auto& o : F.out) toM.push_back({t + oneWay + J(rng), o.topic, o.payload}); F.out.clear();
        // deliver (in order per sender, like TCP)
        while (!toF.empty() && toF.front().at <= t) { F.handle(toF.front().topic, toF.front().payload, t); toF.pop_front(); }
        while (!toM.empty() && toM.front().at <= t) { M.handle(toM.front().topic, toM.front().payload, t); toM.pop_front(); }
        for (auto& o : M.out) toF.push_back({t + oneWay + J(rng), o.topic, o.payload}); M.out.clear();
        // follower: same rule as the mod
        int est = F.estimateMainTick(t);
        int before = fol.tick;
        if (est >= 0) {
            int diff = est - fol.tick;
            float scale = diff > 240 ? 3.f : std::clamp(1.f + diff / 240.f, 0.85f, 1.25f);
            ftAcc += dt * 240 * scale;
            int n = (int)ftAcc; ftAcc -= n;
            for (int k = 0; k < n; k++) fol.tick++;
            // puppet: newest real position of player 1, moved on by its speed to "now"
            for (auto& sn : F.snapsUpTo(1 << 30)) { prevSnap = lastSnap; lastSnap = sn; lastSnapAt = t; haveSnaps++; }
            if (haveSnaps >= 2) {
                double vy = (lastSnap.y - prevSnap.y) / ((lastSnap.tick - prevSnap.tick) / 240.0 + 1e-9);
                double ahead = std::min(0.25, (t - lastSnapAt) + F.rtt / 2);
                fol.y = std::max(0.0, lastSnap.y + vy * ahead - 0.5 * (0.105 * 240 * 240) * ahead * ahead * (lastSnap.y > 0 ? 1 : 0));
            }
            frames++;
            if (fol.tick == before) frozenFrames++;
            if (t > 2) { maxLag = std::max(maxLag, std::abs(main.tick - fol.tick)); }
        }
        if (getenv("DBG") && frame % 30 == 0) std::printf("t=%.1f main tick %d y %.0f held %d | fol tick %d y %.0f held %d | inputs %zu snaps %zu\n", t, main.tick, main.y, (int)main.held, fol.tick, fol.y, (int)fol.held, F.inputs.size(), F.snaps.size());
        if (t > 2) { // compare with the main player's state at the same moment
            double e = std::fabs(fol.y - main.y); sumErr += e; maxErr = std::max(maxErr, e); errN++;
        }
    }
    int fails = 0;
    auto check = [&](bool c, char const* m) { std::printf("%s %s\n", c ? "ok:  " : "FAIL:", m); fails += !c; };
    std::printf("      ping measured: %.0f ms (real %.0f-%.0f)\n", F.rtt * 1000, oneWay * 2000, (oneWay * 2 + jitter * 2) * 1000);
    check(std::fabs(F.rtt - (oneWay * 2 + jitter)) < 0.05, "ping is measured correctly");
    check(frozenFrames == 0, "follower never freezes (old version waited for every message)");
    std::printf("      biggest gap between the two games: %d ticks (%.0f ms)\n", maxLag, maxLag / 0.24);
    check(maxLag <= 24, "follower stays at the main player's 'now' (within 0.1 s)");
    std::printf("      player 1 position difference: average %.1f, worst %.1f units\n", sumErr / errN, maxErr);
    check(sumErr / errN < (oneWay > 0.1 ? 40 : 10), "player 1 stays close to the main player's real position");
    check(maxErr < 120, "never far off (only right after a jump that is still on its way)");
    std::printf(fails ? "\n%d FAILED\n" : "\nall passed\n", fails);
    return fails != 0;
}
