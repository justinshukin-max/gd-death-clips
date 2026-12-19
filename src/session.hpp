#pragma once
// Online co-op rooms and gameplay sync. Pure C++ (no GD types) so the whole
// protocol can be tested outside the game with simulated players.
//
// Topics:
//   jimcoop/v1/rooms/<CODE>  retained room listing (cleared when the room closes)
//   jimcoop/v1/r/<CODE>      everything inside a room
//
// Sync model: the main player's game is the real one. Its inputs are sent with the
// exact physics tick they happened on; everyone else runs the same level a little
// behind and never runs past the last tick the main player has reported, so every
// input lands on exactly the same tick. Mouse players send their mouse position
// per tick; whoever's mouse hits something reports it and the main player dies.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace coopnet {

inline std::string const kBase = "jimcoop/v1/";

enum Role { RoleWatch = 0, RoleMain = 1, RoleMouse = 2 };

inline char const* roleName(int r) {
    return r == RoleMain ? "Main Player" : r == RoleMouse ? "Mouse" : "Watching";
}

struct Peer {
    std::string id, name;
    int role = RoleMouse;
    double lastSeen = 0;
};

struct RoomInfo {
    std::string code, hostName, levelName;
    int level = 0, players = 0, mode = 0;
    bool started = false;
};

struct Input {
    int tick;
    bool down;
    int button;
    bool p1;
};

struct Snap {
    int tick;
    float x, y, rot;
    double yv;
};

struct MousePos {
    int attempt = -1, tick = 0;
    float x = 0, y = 0, vx = 0, vy = 0;
    double seen = 0;
    std::string name;
};

struct Out {
    std::string topic, payload;
    bool retain = false;
};

inline std::string cleanName(std::string s, size_t maxLen = 20) {
    for (auto& c : s)
        if (c == ',' || c == ';' || c == '\t' || c == '\n' || c == '\r' || c == '|') c = '_';
    if (s.empty()) s = "Player";
    if (s.size() > maxLen) s.resize(maxLen);
    return s;
}

inline std::string randomCode(int n, std::mt19937& rng) {
    static char const* a = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"; // no 0/O/1/I
    std::string s;
    for (int i = 0; i < n; i++) s.push_back(a[rng() % 32]);
    return s;
}

class Session {
public:
    // identity
    std::string myId, myName, myCode; // myCode: the room code this client would host
    // room
    std::string code;   // joined room ("" = none)
    std::string hostId;
    bool isHost = false;
    int mode = 0, level = 0;
    std::string levelName;
    bool started = false;
    int startSeq = 0;
    std::vector<Peer> peers; // everyone in the room, including me
    std::map<std::string, RoomInfo> rooms; // from the listing
    std::string closedReason;

    // gameplay
    int attempt = 0;      // attempt being played (main: own; others: main's)
    int watermark = -1;   // main's last finished tick for `attempt`
    int mainDeathTick = -1;
    bool resetQueued = false; // main restarted; apply once we reach its death tick
    int queuedAttempt = 0;
    std::deque<Input> inputs;
    std::deque<Snap> snaps;
    std::map<std::string, MousePos> mice;
    bool killRequest = false; // (main) a mouse hit something: die now
    std::string killedBy;
    bool startRequest = false; // start the level now
    bool quitRequest = false;  // main left the level

    std::vector<Out> out;
    std::vector<std::string> subs, unsubs;

    double lastHello = -100, lastState = -100, lastSeenHost = 0;

    // direct connection: our addresses, and everyone else's
    std::string myCands;
    std::map<std::string, std::string> peerCands;

    // latency: ping to the main player, and the main player's clock
    double rtt = 0.12;            // round trip, seconds (measured)
    int lastWTick = -1;           // newest tick the main player reported
    double lastWTime = 0;         // when it arrived
    int pingSeq = 0;
    double pingSentAt[16] = {};
    double lastPing = -100;
    // where the main player is right now (their tick), guessed from the last report + half the ping
    int estimateMainTick(double now) const {
        if (lastWTick < 0) return -1;
        return lastWTick + (int)((now - lastWTime + rtt / 2.0) * 240.0);
    }
    void ping(double now) {
        if (code.empty() || myRole() == RoleMain || now - lastPing < 0.5) return;
        lastPing = now;
        pingSeq = (pingSeq + 1) & 15;
        pingSentAt[pingSeq] = now;
        send("P " + myId + " " + std::to_string(pingSeq));
    }
    // snapshots up to this tick (for smooth correction)
    std::vector<Snap> snapsUpTo(int tick) {
        std::vector<Snap> v;
        while (!snaps.empty() && snaps.front().tick <= tick) { v.push_back(snaps.front()); snaps.pop_front(); }
        return v;
    }

    // ---------- helpers ----------
    std::string roomTopic() const { return kBase + "r/" + code; }
    static std::string listTopic(std::string const& c) { return kBase + "rooms/" + c; }
    static std::string listFilter() { return kBase + "rooms/+"; }
    Peer* peer(std::string const& id) {
        for (auto& p : peers) if (p.id == id) return &p;
        return nullptr;
    }
    int myRole() const {
        for (auto const& p : peers) if (p.id == myId) return p.role;
        return RoleWatch;
    }
    std::string mainId() const {
        for (auto const& p : peers) if (p.role == RoleMain) return p.id;
        return "";
    }
    std::string nameOf(std::string const& id) const {
        for (auto const& p : peers) if (p.id == id) return p.name;
        return "?";
    }
    bool inRoom() const { return !code.empty(); }
    bool canStart(std::string* why = nullptr) const {
        int mains = 0, mouses = 0;
        for (auto const& p : peers) { mains += p.role == RoleMain; mouses += p.role == RoleMouse; }
        if (mains != 1) { if (why) *why = "Pick exactly one main player."; return false; }
        if (mouses < 1) { if (why) *why = "Pick at least one mouse player."; return false; }
        return true;
    }

    void send(std::string const& msg) { out.push_back({roomTopic(), msg, false}); }

    // ---------- room lifecycle ----------
    void browse() { subs.push_back(listFilter()); }
    void stopBrowsing() { unsubs.push_back(listFilter()); rooms.clear(); }

    void createRoom(int lvl, std::string const& lvlName, int m, double now) {
        leaveRoom();
        code = myCode;
        hostId = myId;
        isHost = true;
        level = lvl;
        levelName = cleanName(lvlName, 40);
        mode = m;
        started = false;
        peers = {{myId, myName, RoleMain, now}};
        subs.push_back(roomTopic());
        lastSeenHost = now;
        publishListing();
        broadcastState();
    }

    void joinRoom(std::string const& c, double now) {
        leaveRoom();
        code = c;
        isHost = false;
        hostId.clear();
        peers = {{myId, myName, RoleMouse, now}};
        subs.push_back(roomTopic());
        lastSeenHost = now;
        lastHello = -100;
        hello(now);
    }

    void leaveRoom() {
        if (code.empty()) return;
        send("B " + myId);
        if (isHost) out.push_back({listTopic(code), "", true}); // remove the listing
        unsubs.push_back(roomTopic());
        code.clear();
        isHost = false;
        peers.clear();
        started = false;
        resetGame();
    }

    void publishListing() {
        if (!isHost) return;
        std::ostringstream s;
        s << code << '\t' << level << '\t' << mode << '\t' << peers.size() << '\t' << (started ? 1 : 0) << '\t'
          << myName << '\t' << levelName;
        out.push_back({listTopic(code), s.str(), true});
    }

    void broadcastState() {
        if (!isHost) return;
        std::ostringstream s;
        s << "S " << myId << ' ' << mode << ' ' << level << ' ' << (started ? 1 : 0) << ' ' << startSeq << ' ';
        for (size_t i = 0; i < peers.size(); i++) {
            if (i) s << ';';
            s << peers[i].id << ',' << peers[i].role << ',' << peers[i].name;
        }
        s << '|' << levelName;
        send(s.str());
    }

    void hello(double now) {
        if (code.empty()) return;
        send("H " + myId + " " + myName);
        if (!myCands.empty()) send("C " + myId + " " + myCands);
        lastHello = now;
    }

    // host only
    void setRole(std::string const& id, int role) {
        if (!isHost) return;
        if (role == RoleMain) // only one main player
            for (auto& p : peers) if (p.role == RoleMain) p.role = RoleMouse;
        if (auto p = peer(id)) p->role = role;
        broadcastState();
    }
    void cycleRole(std::string const& id) {
        auto p = peer(id);
        if (!p) return;
        setRole(id, p->role == RoleMain ? RoleMouse : p->role == RoleMouse ? RoleWatch : RoleMain);
    }
    void setMode(int m) {
        if (!isHost) return;
        mode = m;
        broadcastState();
        publishListing();
    }
    bool startGame(double now) {
        if (!isHost || !canStart()) return false;
        startSeq++;
        started = true;
        resetGame();
        send("G " + myId + " " + std::to_string(startSeq) + " " + std::to_string(mode) + " " + std::to_string(level));
        broadcastState();
        publishListing();
        startRequest = true; // the host starts too
        (void)now;
        return true;
    }

    void resetGame() {
        attempt = 0;
        watermark = -1;
        lastWTick = -1;
        mainDeathTick = -1;
        resetQueued = false;
        inputs.clear();
        snaps.clear();
        mice.clear();
        killRequest = false;
        pendingNext.clear();
        pendingSnaps.clear();
        pendingWater = -1;
    }

    // ---------- periodic ----------
    void tick(double now) {
        if (code.empty()) return;
        if (now - lastHello > 2.0) hello(now);
        if (isHost) {
            if (auto me = peer(myId)) me->lastSeen = now;
            size_t before = peers.size();
            peers.erase(std::remove_if(peers.begin(), peers.end(), [&](Peer const& p) {
                return p.id != myId && now - p.lastSeen > 8.0;
            }), peers.end());
            if (peers.size() != before) { broadcastState(); publishListing(); }
            if (now - lastState > 3.0) { broadcastState(); lastState = now; }
        } else if (now - lastSeenHost > 12.0) {
            closedReason = "The room closed (the host left or lost connection).";
            unsubs.push_back(roomTopic());
            code.clear();
            peers.clear();
            started = false;
            resetGame();
        }
        for (auto it = mice.begin(); it != mice.end();)
            it = now - it->second.seen > 5.0 ? mice.erase(it) : std::next(it);
    }

    // ---------- gameplay: main player ----------
    void sendInput(int tick, bool down, int button, bool p1) {
        send("I " + myId + " " + std::to_string(attempt) + " " + std::to_string(tick) + " " + (down ? "1" : "0") + " " +
             std::to_string(button) + " " + (p1 ? "1" : "0"));
    }
    void sendWatermark(Snap const& s) {
        char buf[200];
        std::snprintf(buf, sizeof buf, "W %s %d %d %.3f %.3f %.6f %.2f", myId.c_str(), attempt, s.tick, s.x, s.y, s.yv, s.rot);
        send(buf);
    }
    void sendDeath(int tick) { send("D " + myId + " " + std::to_string(attempt) + " " + std::to_string(tick)); }
    void sendReset() {
        attempt++;
        mice.clear();
        send("X " + myId + " " + std::to_string(attempt));
    }
    void sendQuit() { send("Q " + myId); }

    // ---------- gameplay: mouse / followers ----------
    void sendMouse(int tick, float x, float y, float vx = 0, float vy = 0) {
        char buf[200];
        std::snprintf(buf, sizeof buf, "M %s %d %d %.2f %.2f %.1f %.1f", myId.c_str(), attempt, tick, x, y, vx, vy);
        send(buf);
    }
    void sendKill(int tick) { send("K " + myId + " " + std::to_string(attempt) + " " + std::to_string(tick)); }

    // follower: how many more ticks may run right now (never past the main player)
    int allowedTicks(int currentTick) const { return watermark - currentTick; }
    // follower: inputs to press at this tick (everything due up to it, in order)
    std::vector<Input> inputsFor(int tick) {
        std::vector<Input> v;
        while (!inputs.empty() && inputs.front().tick <= tick) { v.push_back(inputs.front()); inputs.pop_front(); }
        return v;
    }
    bool snapFor(int tick, Snap& s) {
        while (!snaps.empty() && snaps.front().tick < tick) snaps.pop_front();
        if (!snaps.empty() && snaps.front().tick == tick) { s = snaps.front(); return true; }
        return false;
    }
    // follower: the main player restarted; returns true when it's time to restart too
    bool takeReset(int currentTick, bool locallyDead) {
        if (!resetQueued) return false;
        if (mainDeathTick >= 0 && currentTick < mainDeathTick && !locallyDead) return false; // show the death first
        resetQueued = false;
        attempt = queuedAttempt;
        watermark = -1;
        lastWTick = -1;
        mainDeathTick = -1;
        inputs.clear();
        snaps.clear();
        mice.clear();
        applyEarly();
        if (watermark >= 0) { lastWTick = watermark; lastWTime = earlyTime; }
        return true;
    }

    // ---------- incoming ----------
    void handle(std::string const& topic, std::string const& payload, double now) {
        if (topic.rfind(kBase + "rooms/", 0) == 0) {
            std::string c = topic.substr((kBase + "rooms/").size());
            if (payload.empty()) { rooms.erase(c); return; }
            std::vector<std::string> f;
            std::stringstream ss(payload);
            std::string x;
            while (std::getline(ss, x, '\t')) f.push_back(x);
            if (f.size() < 7) return;
            RoomInfo r;
            r.code = f[0];
            r.level = std::atoi(f[1].c_str());
            r.mode = std::atoi(f[2].c_str());
            r.players = std::atoi(f[3].c_str());
            r.started = f[4] == "1";
            r.hostName = f[5];
            r.levelName = f[6];
            rooms[c] = r;
            return;
        }
        if (code.empty() || topic != roomTopic() || payload.size() < 3) return;
        std::istringstream in(payload);
        std::string type, from;
        in >> type >> from;
        if (from == myId) return; // our own message echoed back
        char t = type.empty() ? 0 : type[0];

        if (t == 'H') {
            std::string name;
            std::getline(in, name);
            if (!name.empty() && name[0] == ' ') name.erase(0, 1);
            if (isHost) {
                if (auto p = peer(from)) p->lastSeen = now;
                else {
                    int role = mainId().empty() ? RoleMain : RoleMouse;
                    peers.push_back({from, cleanName(name), role, now});
                    broadcastState();
                    publishListing();
                }
            }
        } else if (t == 'B') {
            if (isHost) {
                size_t before = peers.size();
                peers.erase(std::remove_if(peers.begin(), peers.end(), [&](Peer const& p) { return p.id == from; }), peers.end());
                if (peers.size() != before) { broadcastState(); publishListing(); }
            } else if (from == hostId) {
                closedReason = "The host closed the room.";
                unsubs.push_back(roomTopic());
                code.clear();
                peers.clear();
                started = false;
                resetGame();
            }
            mice.erase(from);
        } else if (t == 'S') {
            if (isHost) return;
            hostId = from;
            lastSeenHost = now;
            int st = 0, seq = 0;
            in >> mode >> level >> st >> seq;
            std::string rest;
            std::getline(in, rest);
            if (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
            auto bar = rest.find('|');
            std::string plist = rest.substr(0, bar);
            if (bar != std::string::npos) levelName = rest.substr(bar + 1);
            started = st == 1;
            std::vector<Peer> np;
            std::stringstream ps(plist);
            std::string e;
            while (std::getline(ps, e, ';')) {
                auto a = e.find(','), b = e.find(',', a + 1);
                if (a == std::string::npos || b == std::string::npos) continue;
                Peer p;
                p.id = e.substr(0, a);
                p.role = std::atoi(e.substr(a + 1, b - a - 1).c_str());
                p.name = e.substr(b + 1);
                p.lastSeen = now;
                np.push_back(p);
            }
            peers = np;
        } else if (t == 'G') {
            if (isHost || from != hostId) return;
            int seq = 0;
            in >> seq >> mode >> level;
            if (seq == startSeq) return;
            startSeq = seq;
            started = true;
            resetGame();
            startRequest = true;
        } else if (t == 'Q') {
            if (from == mainId()) quitRequest = true;
        } else if (t == 'I' || t == 'W' || t == 'D' || t == 'X') {
            if (from != mainId()) return;
            int a = 0;
            in >> a;
            if (t == 'X') {
                if (a > attempt && (!resetQueued || a > queuedAttempt)) {
                    resetQueued = true;
                    queuedAttempt = a;
                    pendingNext.clear();
                    pendingSnaps.clear();
                    pendingWater = -1;
                }
                return;
            }
            if (resetQueued) {
                // messages for the next attempt can arrive before we restarted: keep them
                if (a == queuedAttempt) {
                    if (t == 'I') { Input ip; int d, p1; in >> ip.tick >> d >> ip.button >> p1; ip.down = d; ip.p1 = p1; pendingNext.push_back(ip); }
                    else if (t == 'W') { Snap s; in >> s.tick >> s.x >> s.y >> s.yv >> s.rot; if (s.tick > pendingWater) earlyTime = now; pendingWater = std::max(pendingWater, s.tick); pendingSnaps.push_back(s); }
                }
                if (a != attempt) return;
            }
            if (a != attempt) return;
            if (t == 'I') {
                Input ip; int d, p1;
                in >> ip.tick >> d >> ip.button >> p1;
                ip.down = d;
                ip.p1 = p1;
                inputs.push_back(ip);
            } else if (t == 'W') {
                Snap s;
                in >> s.tick >> s.x >> s.y >> s.yv >> s.rot;
                watermark = std::max(watermark, s.tick);
                if (s.tick > lastWTick) { lastWTick = s.tick; lastWTime = now; }
                snaps.push_back(s);
                if (snaps.size() > 2000) snaps.pop_front();
            } else if (t == 'D') {
                in >> mainDeathTick;
            }
        } else if (t == 'M') {
            MousePos m;
            in >> m.attempt >> m.tick >> m.x >> m.y;
            if (!(in >> m.vx >> m.vy)) { m.vx = 0; m.vy = 0; }
            m.seen = now;
            m.name = nameOf(from);
            if (m.attempt == attempt) mice[from] = m;
        } else if (t == 'C') {
            std::string c;
            in >> c;
            if (!c.empty()) peerCands[from] = c;
        } else if (t == 'P') {
            int seq = 0;
            in >> seq;
            if (myRole() == RoleMain) send("O " + myId + " " + from + " " + std::to_string(seq));
        } else if (t == 'O') {
            std::string to; int seq = 0;
            in >> to >> seq;
            if (to == myId && seq >= 0 && seq < 16 && pingSentAt[seq] > 0) {
                double r = now - pingSentAt[seq];
                if (r > 0 && r < 3) rtt = rtt * 0.7 + r * 0.3;
                pingSentAt[seq] = 0;
            }
        } else if (t == 'K') {
            int a = 0;
            in >> a;
            if (a == attempt && myRole() == RoleMain) { killRequest = true; killedBy = nameOf(from); }
        }
    }

    // after takeReset(): move anything that arrived early for this attempt into place
    void applyEarly() {
        for (auto& i : pendingNext) inputs.push_back(i);
        for (auto& s : pendingSnaps) snaps.push_back(s);
        watermark = std::max(watermark, pendingWater);
        pendingNext.clear();
        pendingSnaps.clear();
        pendingWater = -1;
    }

private:
    std::vector<Input> pendingNext;
    std::vector<Snap> pendingSnaps;
    int pendingWater = -1;
    double earlyTime = 0;
};

} // namespace coopnet
