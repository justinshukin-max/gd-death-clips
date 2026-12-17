// A host's game crashes (process killed, no goodbye). The room must vanish from the list.
#include "../src/mqtt.hpp"
#include "../src/session.hpp"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
using namespace coopnet;
static double now() { using namespace std::chrono; return duration<double>(steady_clock::now().time_since_epoch()).count(); }
struct Client {
    Mqtt net; Session s;
    Client(std::string id, std::string code) { s.myId = id; s.myName = id; s.myCode = code; net.start({{"127.0.0.1", 18830}}, id, Session::listTopic(code), "", true); }
    void pump() { for (auto& m : net.drain()) s.handle(m.topic, m.payload, now()); s.tick(now());
        for (auto& f : s.subs) net.subscribe(f); for (auto& f : s.unsubs) net.unsubscribe(f);
        for (auto& o : s.out) net.publish(o.topic, o.payload, o.retain); s.subs.clear(); s.unsubs.clear(); s.out.clear(); }
};
int main(int argc, char** argv) {
    std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "host") {
        Client h("crashhost", "CRASH");
        double t = now(); while (now() - t < 1.5) { h.pump(); if (h.net.state() == NetState::Connected && !h.s.inRoom()) h.s.createRoom(9, "Lvl", 0, now()); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
        std::_Exit(0); // crash: no goodbye, no clean disconnect
    }
    Client w("watcher", "WATCH");
    w.s.browse();
    bool seen = false, gone = false;
    double t = now();
    while (now() - t < 15) {
        w.pump();
        if (w.s.rooms.count("CRASH")) seen = true;
        if (seen && !w.s.rooms.count("CRASH")) { gone = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::printf("%s room appeared\n%s crashed host's room removed by the server (%.1fs)\n", seen ? "ok:  " : "FAIL:", gone ? "ok:  " : "FAIL:", now() - t);
    return !(seen && gone);
}
