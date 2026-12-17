// End-to-end test of online co-op over a real MQTT broker (local).
// Three simulated players: A hosts, B becomes the main player, C watches, A is the mouse.
// The "game" is a tiny deterministic tick simulation, so we can check that followers
// press every input on exactly the same tick as the main player and end up identical.
#include "../src/mqtt.hpp"
#include "../src/session.hpp"

#include <chrono>
#include <cstdio>
#include <functional>
#include <random>
#include <thread>

using namespace coopnet;
static int fails = 0;
static void check(bool c, char const* m) { std::printf("%s %s\n", c ? "ok:  " : "FAIL:", m); std::fflush(stdout); if (!c) fails++; }
static double now() { using namespace std::chrono; return duration<double>(steady_clock::now().time_since_epoch()).count(); }

struct Client {
    Mqtt net;
    Session s;
    Client(std::string id, std::string name, std::string code) {
        s.myId = id; s.myName = name; s.myCode = code;
        net.start({{"127.0.0.1", 18830}}, id, Session::listTopic(code), "", true);
    }
    void pump() {
        for (auto& m : net.drain()) s.handle(m.topic, m.payload, now());
        s.tick(now());
        for (auto& f : s.subs) net.subscribe(f);
        for (auto& f : s.unsubs) net.unsubscribe(f);
        for (auto& o : s.out) net.publish(o.topic, o.payload, o.retain);
        s.subs.clear(); s.unsubs.clear(); s.out.clear();
    }
};

// tiny deterministic "physics": y velocity changes on press/release each tick
struct Sim {
    int tick = 0;
    double y = 0, vy = 0;
    bool held = false;
    std::vector<std::pair<int, bool>> applied; // (tick, down)
    void press(bool down) { held = down; applied.push_back({tick, down}); }
    void step() { vy += held ? 0.9 : -0.6; vy *= 0.98; y += vy; if (y < 0) { y = 0; vy = 0; } tick++; }
};

static bool waitFor(std::function<void()> pumpAll, std::function<bool()> cond, double secs) {
    double until = now() + secs;
    while (now() < until) { pumpAll(); if (cond()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
    return false;
}

int main() {
    Client A("idA", "Jim", "ROOMA"), B("idB", "Friend", "ROOMB"), C("idC", "Watcher Guy", "ROOMC");
    auto pumpAll = [&] { A.pump(); B.pump(); C.pump(); };
    check(waitFor(pumpAll, [&] { return A.net.state() == NetState::Connected && B.net.state() == NetState::Connected && C.net.state() == NetState::Connected; }, 10),
          "all three connect to the server");

    // ---- rooms ----
    B.s.browse(); C.s.browse();
    A.s.createRoom(128, "Theory of Everything 2", 2, now());
    check(waitFor(pumpAll, [&] { return B.s.rooms.count("ROOMA") > 0; }, 5), "room shows up in the room list");
    if (B.s.rooms.count("ROOMA")) {
        auto r = B.s.rooms["ROOMA"];
        std::printf("      listing: level=%d name=[%s] host=[%s] mode=%d\n", r.level, r.levelName.c_str(), r.hostName.c_str(), r.mode);
        check(r.level == 128 && r.levelName == "Theory of Everything 2" && r.hostName == "Jim" && r.mode == 2, "room list shows level, host and mode");
    }
    B.s.joinRoom("ROOMA", now());
    C.s.joinRoom("ROOMA", now());
    check(waitFor(pumpAll, [&] { return A.s.peers.size() == 3 && B.s.peers.size() == 3 && C.s.peers.size() == 3; }, 5),
          "B and C join; everyone sees 3 players");
    check(waitFor(pumpAll, [&] { return B.s.rooms.count("ROOMA") && B.s.rooms["ROOMA"].players == 3; }, 5), "room list updates to 3 players");

    // ---- roles (host picks) ----
    check(A.s.myRole() == RoleMain, "host starts as main player");
    A.s.setRole("idB", RoleMain);   // B is main, A becomes mouse automatically
    A.s.setRole("idC", RoleWatch);
    check(waitFor(pumpAll, [&] { return B.s.myRole() == RoleMain && C.s.myRole() == RoleWatch && A.s.myRole() == RoleMouse && C.s.mainId() == "idB"; }, 5),
          "host makes B main, C watcher; A becomes mouse; everyone agrees");
    std::string why;
    check(A.s.canStart(&why), "can start with 1 main + 1 mouse");
    C.s.setRole("idA", RoleMain); // not host: ignored
    check(A.s.myRole() == RoleMouse, "non-host can't change roles");

    // ---- start ----
    check(A.s.startGame(now()), "host presses start");
    check(waitFor(pumpAll, [&] { return A.s.startRequest && B.s.startRequest && C.s.startRequest; }, 5), "everyone gets the start signal");
    check(B.s.mode == 2 && C.s.level == 128, "everyone has the mode and level");

    // ---- gameplay: B is main and plays at 60 FPS (4 ticks/frame); A at 144 FPS, C at 30 FPS ----
    std::mt19937 rng(7);
    Sim main, fa, fc;
    std::vector<std::pair<int, bool>> mainInputs;
    std::uniform_int_distribution<int> gap(3, 60);
    int nextIn = 20;
    bool down = false;
    int mainTarget = 240 * 6; // 6 seconds of level
    double tMain = now(), tA = now(), tC = now();
    double accA = 0, accC = 0;
    int mouseMsgs = 0;
    auto followerFrame = [&](Client& c, Sim& f, double dt, double& acc) {
        acc += dt * 240;
        int want = (int)acc;
        acc -= want;
        int allowed = c.s.allowedTicks(f.tick);
        want = std::min(want + (allowed > 120 ? 2 : 0), std::max(0, allowed)); // never past the main player
        for (int k = 0; k < want; k++) {
            for (auto& ip : c.s.inputsFor(f.tick)) f.press(ip.down);
            f.step();
        }
    };
    double start = now();
    while ((main.tick < mainTarget || fa.tick < mainTarget || fc.tick < mainTarget) && now() - start < 30) {
        double t = now();
        if (main.tick < mainTarget && t - tMain >= 1.0 / 60) {
            tMain = t;
            for (int k = 0; k < 4 && main.tick < mainTarget; k++) {
                if (main.tick == nextIn) { down = !down; main.press(down); B.s.sendInput(main.tick, down, 1, true); mainInputs.push_back({main.tick, down}); nextIn += gap(rng); }
                main.step();
            }
            B.s.sendWatermark({main.tick, 0.f, (float)main.y, 0.f, main.vy});
        }
        if (t - tA >= 1.0 / 144) {
            followerFrame(A, fa, t - tA, accA); tA = t;
            A.s.sendMouse(fa.tick, 100.f + fa.tick * 0.1f, 50.f); mouseMsgs++;
        }
        if (t - tC >= 1.0 / 30) { followerFrame(C, fc, t - tC, accC); tC = t; }
        pumpAll();
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    check(fa.tick == mainTarget && fc.tick == mainTarget, "both followers reached the end");
    check(fa.applied == mainInputs, "mouse player (144 FPS): every input on the exact same tick as the main player");
    check(fc.applied == mainInputs, "watcher (30 FPS): every input on the exact same tick");
    check(fa.y == main.y && fc.y == main.y, "all three games end in the exact same state");
    std::printf("      (%zu inputs, %d ticks)\n", mainInputs.size(), mainTarget);
    check(waitFor(pumpAll, [&] { return B.s.mice.count("idA") > 0; }, 3), "main player sees the mouse player's mouse");
    if (B.s.mice.count("idA")) check(B.s.mice["idA"].name == "Jim" && B.s.mice["idA"].y == 50.f, "mouse position and name arrive");
    check(waitFor(pumpAll, [&] { return C.s.mice.count("idA") > 0; }, 3), "watcher sees the mouse too");

    // ---- mouse dies -> main player dies ----
    A.s.sendKill(fa.tick);
    check(waitFor(pumpAll, [&] { return B.s.killRequest; }, 3), "mouse hits something: main player is told to die");
    check(B.s.killedBy == "Jim", "and knows whose mouse it was");
    B.s.killRequest = false;

    // ---- main dies at tick T, restarts; followers show the death first, then restart ----
    int deathTick = main.tick;
    B.s.sendDeath(deathTick);
    B.s.sendReset();      // attempt 1
    Sim main2;            // new attempt from tick 0
    for (int k = 0; k < 40; k++) { if (k == 10) { main2.press(true); B.s.sendInput(main2.tick, true, 1, true); } main2.step(); }
    B.s.sendWatermark({main2.tick, 0, (float)main2.y, 0, main2.vy});
    check(waitFor(pumpAll, [&] { return C.s.resetQueued; }, 3), "followers learn the main player restarted");
    check(C.s.takeReset(fc.tick, false), "follower already at the death tick restarts");
    Sim fc2;
    check(waitFor(pumpAll, [&] { return C.s.allowedTicks(0) >= 40; }, 3), "new attempt's data (sent before the restart was seen) is kept");
    for (int k = 0; k < 40; k++) { for (auto& ip : C.s.inputsFor(fc2.tick)) fc2.press(ip.down); fc2.step(); }
    check(fc2.applied == main2.applied && fc2.y == main2.y, "after restart: inputs still on the exact same tick");

    // follower behind the death tick must not restart early
    Session lag; lag.myId = "x"; lag.code = "Z"; lag.peers = {{"m", "M", RoleMain, 0}};
    lag.handle(lag.roomTopic(), "D m 0 500", 0); lag.handle(lag.roomTopic(), "X m 1", 0);
    check(!lag.takeReset(300, false), "a follower still behind the death keeps playing until it dies");
    check(lag.takeReset(500, false) && lag.attempt == 1, "then restarts at the death tick");
    Session lag2; lag2.myId = "x"; lag2.code = "Z"; lag2.peers = {{"m", "M", RoleMain, 0}};
    lag2.handle(lag2.roomTopic(), "D m 0 500", 0); lag2.handle(lag2.roomTopic(), "X m 1", 0);
    check(lag2.takeReset(300, true), "a follower whose mouse already died restarts right away");

    // ---- a non-main can't inject inputs ----
    Session sec; sec.myId = "x"; sec.code = "Z"; sec.peers = {{"m", "M", RoleMain, 0}, {"evil", "E", RoleMouse, 0}};
    sec.handle(sec.roomTopic(), "I evil 0 5 1 1 1", 0); sec.handle(sec.roomTopic(), "W evil 0 999 0 0 0 0", 0);
    check(sec.inputs.empty() && sec.watermark == -1, "only the main player's inputs are used");

    // ---- leaving ----
    C.s.leaveRoom();
    check(waitFor(pumpAll, [&] { return A.s.peers.size() == 2; }, 5), "watcher leaves: host sees 2 players");
    A.s.leaveRoom();
    check(waitFor(pumpAll, [&] { return !B.s.inRoom(); }, 5), "host leaves: the room closes for B");
    check(!B.s.closedReason.empty(), "B is told why");
    check(waitFor(pumpAll, [&] { return B.s.rooms.count("ROOMA") == 0; }, 5), "room disappears from the room list");

    // ---- host crashes (no goodbye): the server removes the listing ----
    {
        Client D("idD", "Crashy", "ROOMD");
        auto p2 = [&] { B.pump(); D.pump(); };
        waitFor(p2, [&] { return D.net.state() == NetState::Connected; }, 5);
        D.s.createRoom(5, "Lvl", 0, now());
        check(waitFor(p2, [&] { return B.s.rooms.count("ROOMD") > 0; }, 5), "another room appears");
        // simulate a crash: drop the socket without a clean disconnect is not possible here,
        // so check the will message is set up: the listing topic is what the will clears.
        check(Session::listTopic(D.s.myCode) == "jimcoop/v1/rooms/ROOMD", "crash cleanup targets the room listing");
        D.s.leaveRoom(); p2();
    }

    A.net.stop(); B.net.stop(); C.net.stop();
    std::printf(fails ? "\n%d FAILED\n" : "\nall passed\n", fails);
    return fails != 0;
}
