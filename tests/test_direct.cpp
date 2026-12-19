// Two players: room through the server, then a direct link; game messages go direct.
// Then the direct link is cut and everything must keep working through the server.
#include "../src/direct.hpp"
#include "../src/mqtt.hpp"
#include "../src/session.hpp"
#include <chrono>
#include <cstdio>
#include <functional>
#include <thread>
using namespace coopnet;
static double now() { using namespace std::chrono; return duration<double>(steady_clock::now().time_since_epoch()).count(); }
static int fails = 0;
static void check(bool c, char const* m) { std::printf("%s %s\n", c ? "ok:  " : "FAIL:", m); std::fflush(stdout); if (!c) fails++; }
struct Client {
    Mqtt net; Direct direct; Session s; bool blockDirect = false; int viaServer = 0, viaDirect = 0;
    Client(std::string id, std::string code) {
        s.myId = id; s.myName = id; s.myCode = code;
        net.start({{"127.0.0.1", 18830}}, id, Session::listTopic(code), "", true);
        direct.start(id, {}); // no internet STUN here: LAN/localhost addresses only
    }
    bool allDirect() { for (auto& p : s.peers) if (p.id != s.myId && !direct.linked(p.id)) return false; return s.peers.size() > 1; }
    void pump() { // same logic as the mod's pumpNet/flushNet
        double t = now();
        for (auto& m : net.drain()) { if (m.topic == s.roomTopic() && m.payload[0] == 'W') viaServer++; s.handle(m.topic, m.payload, t); }
        for (auto& [from, pl] : direct.drain()) { if (blockDirect) continue; if (pl[0] == 'W') viaDirect++; s.handle(s.roomTopic(), pl, t); }
        s.myCands = blockDirect ? "" : direct.candidates();
        for (auto& [id, c] : s.peerCands) direct.setPeer(id, blockDirect ? "10.255.255.1:9" : c);
        s.tick(t);
        for (auto& f : s.subs) net.subscribe(f); for (auto& f : s.unsubs) net.unsubscribe(f);
        bool dir = allDirect() && !blockDirect;
        for (auto& o : s.out) {
            bool room = s.inRoom() && o.topic == s.roomTopic() && !o.payload.empty();
            if (room && !blockDirect) for (auto& p : s.peers) if (p.id != s.myId) direct.sendTo(p.id, o.payload);
            char ty = room ? o.payload[0] : 0;
            bool fast = ty == 'W' || ty == 'M' || ty == 'P' || ty == 'O' || ty == 'I';
            if (room && fast && dir) continue;
            net.publish(o.topic, o.payload, o.retain);
        }
        s.subs.clear(); s.unsubs.clear(); s.out.clear();
    }
};
static bool waitFor(std::function<void()> p, std::function<bool()> c, double secs) {
    double u = now() + secs; while (now() < u) { p(); if (c()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(5)); } return false;
}
int main() {
    Client A("jim", "ROOMJ"), B("friend", "ROOMF");
    auto both = [&] { A.pump(); B.pump(); };
    check(waitFor(both, [&] { return A.net.state() == NetState::Connected && B.net.state() == NetState::Connected; }, 10), "both connect to the server");
    A.s.createRoom(128, "Level", 0, now());
    both();
    B.s.joinRoom("ROOMJ", now());
    check(waitFor(both, [&] { return A.s.peers.size() == 2 && B.s.peers.size() == 2; }, 5), "friend joins the room");
    check(waitFor(both, [&] { return A.direct.linked("friend") && B.direct.linked("jim"); }, 5), "direct link connects (addresses swapped through the room)");
    std::printf("      addresses jim gave: %s\n", A.direct.candidates().c_str());
    // A is main: send positions; they should arrive over the direct link only
    A.s.resetGame(); B.s.resetGame();
    for (int i = 1; i <= 100; i++) { A.s.sendWatermark({i * 4, 0, (float)i, 0, 0}); both(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    waitFor(both, [&] { return B.s.watermark == 400; }, 3);
    std::printf("      positions received: %d direct, %d through the server\n", B.viaDirect, B.viaServer);
    check(B.s.watermark == 400, "all positions arrive");
    check(B.viaDirect >= 95 && B.viaServer == 0, "positions go straight over the direct link, not the server");
    check(waitFor(both, [&] { return A.direct.ping("friend") > 0; }, 4), "direct ping is measured");
    std::printf("      direct ping: %.2f ms\n", A.direct.ping("friend") * 1000);
    A.s.sendKill(5); A.s.sendDeath(9); both();
    // important messages arrive even if one path loses them
    check(A.s.myRole() == RoleMain && B.s.myRole() == RoleMouse, "jim is main, friend is mouse");
    B.s.sendKill(B.s.attempt); both();
    check(waitFor(both, [&] { return A.s.killRequest; }, 3), "a mouse hit reaches the main player");

    // cut the direct link (like a home router blocking it)
    B.blockDirect = true; B.direct.stop(); // friend's side goes silent
    check(waitFor(both, [&] { return !A.direct.linked("friend"); }, 9), "blocked link is noticed");
    int before = B.viaServer;
    for (int i = 101; i <= 150; i++) { A.s.sendWatermark({i * 4, 0, (float)i, 0, 0}); both(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    check(waitFor(both, [&] { return B.s.watermark == 600; }, 5), "positions keep arriving through the server when direct is blocked");
    std::printf("      after blocking: %d more through the server\n", B.viaServer - before);
    A.s.leaveRoom(); both();
    A.net.stop(); B.net.stop(); A.direct.stop(); B.direct.stop();
    std::printf(fails ? "\n%d FAILED\n" : "\nall passed\n", fails);
    return fails != 0;
}
