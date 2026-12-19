// Mouse Co-op
// Press Co-op on a level page and pick a mode. The level opens like normal.
// Player 1 plays with the keyboard; player 2 is the mouse (a dot). If the dot
// touches an obstacle, both players die.

#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/modify/EditLevelLayer.hpp>
#include <Geode/modify/UILayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/binding/TeleportPortalObject.hpp>
#include "projection.hpp"
#include "mqtt.hpp"
#include "direct.hpp"
#include "session.hpp"
#include "bot.hpp"

#include <algorithm>
#include <chrono>
#include <map>
#include <random>
#include <cmath>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace geode::prelude;

template <class T> static T setting(char const* k) { return Mod::get()->getSettingValue<T>(k); }

// ---------- modes ----------

struct ModeDef {
    char const* name;
    char const* desc;
    bool blocks;      // blocks, slopes and breakable blocks kill (spikes, saws and monsters always do)
    bool tether;      // must stay close to player 1
    bool chase;       // must stay ahead of player 1
    bool keepAway;    // must stay away from player 1
    bool flashlight;  // player 1 only sees around the mouse
    bool mirror;      // mouse controls are flipped
    bool slippery;    // the dot slides after the mouse
    bool keepMoving;  // standing still kills
};

static ModeDef const kModes[] = {
    {"Classic", "Spikes, saws, monsters, blocks and slopes\nall kill both players.", true, false, false, false, false, false, false, false},
    {"Spikes Only", "Only spikes, saws and monsters kill.\nBlocks and slopes are safe.", false, false, false, false, false, false, false, false},
    {"Tether", "Classic, and the mouse has to stay close\nto player 1 (inside the ring).", true, true, false, false, false, false, false, false},
    {"Chase", "Spikes Only, and the mouse has to stay\nahead of player 1.", false, false, true, false, false, false, false, false},
    {"Keep Away", "Classic, and the mouse can't get close\nto player 1 (outside the red ring).", true, false, false, true, false, false, false, false},
    {"Flashlight", "Classic, but the screen is dark except\naround the mouse. Light the way!", true, false, false, false, true, false, false, false},
    {"Mirror", "Classic, but the mouse is flipped:\nmove right to go left, up to go down.", true, false, false, false, false, true, false, false},
    {"Slippery", "Classic, but the dot slides after the\nmouse like it's on ice.", true, false, false, false, false, false, true, false},
    {"Keep Moving", "Classic, and the mouse dies if it stays\nstill too long (the dot turns orange).", true, false, false, false, false, false, false, true},
    {"Hardcore", "Classic + Tether + Keep Moving\nall at once.", true, true, false, false, false, false, false, true},
};
static constexpr int kModeCount = sizeof(kModes) / sizeof(kModes[0]);

static int g_nextMode = -1;       // set by the Co-op button, read once by PlayLayer::init
static bool g_coopActive = false; // the current PlayLayer is a co-op run
static bool g_coopPress = false;  // inside the Co-op button's own onPlay call

// ---------- online ----------
// Rooms and sync go through a free public MQTT server (see mqtt.cpp / session.hpp).
static coopnet::Mqtt* g_net = nullptr;
static coopnet::Session g_ses;
static coopnet::Direct* g_direct = nullptr; // straight to the other players' computers
static bool g_nextOnline = false;  // the level about to open is an online game
static bool g_nextBot = false;     // the level about to open has the cursor bot as player 2
static bool g_onlineRun = false;   // the current level is an online game
static bool g_follower = false;    // this game follows the main player's (mouse player or watcher)
static bool g_onlineMain = false;  // this player is the main player
static int g_internalPress = 0;    // presses we replay for the main player
static bool g_internalReset = false;
static coopnet::Snap g_lastSnap{0, 0, 0, 0, 0};

static double netNow() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

static void pumpNet();

class NetTicker : public CCNode {
public:
    static NetTicker* create() {
        auto r = new NetTicker();
        if (r->init()) { r->autorelease(); return r; }
        delete r;
        return nullptr;
    }
    void update(float) override { pumpNet(); }
};
static NetTicker* g_ticker = nullptr;

static void ensureNet() {
    if (g_net) return;
    std::random_device rd;
    std::mt19937 rng(rd() ^ (unsigned)std::chrono::steady_clock::now().time_since_epoch().count());
    g_ses.myId = "jc" + coopnet::randomCode(10, rng);
    g_ses.myCode = coopnet::randomCode(5, rng);
    g_ses.myName = coopnet::cleanName(GameManager::get()->m_playerName);
    g_net = new coopnet::Mqtt();
    // If this game closes or crashes, the server removes our room from the list by itself.
    g_net->start({{"broker.emqx.io", 1883}, {"broker.hivemq.com", 1883}}, g_ses.myId,
                 coopnet::Session::listTopic(g_ses.myCode), "", true);
    g_direct = new coopnet::Direct();
    g_direct->start(g_ses.myId, {{"stun.l.google.com", 19302}, {"stun1.l.google.com", 19302}, {"stun.cloudflare.com", 3478}});
    g_ticker = NetTicker::create();
    g_ticker->retain();
    CCDirector::get()->getScheduler()->scheduleUpdateForTarget(g_ticker, 0, false);
}

// Game messages go straight to each player over the direct link when it's up. The
// frequent ones (positions, ping) then skip the server; important ones (deaths,
// restarts, start, room changes) go both ways so they always arrive.
static bool allDirect() {
    if (!g_direct) return false;
    for (auto const& p : g_ses.peers)
        if (p.id != g_ses.myId && !g_direct->linked(p.id)) return false;
    return g_ses.peers.size() > 1;
}
static void flushNet() {
    if (!g_net) return;
    for (auto& f : g_ses.subs) g_net->subscribe(f);
    for (auto& f : g_ses.unsubs) g_net->unsubscribe(f);
    bool direct = allDirect();
    for (auto& o : g_ses.out) {
        bool room = g_ses.inRoom() && o.topic == g_ses.roomTopic() && !o.payload.empty();
        if (room && g_direct)
            for (auto const& p : g_ses.peers)
                if (p.id != g_ses.myId) g_direct->sendTo(p.id, o.payload);
        char t = room ? o.payload[0] : 0;
        bool fast = t == 'W' || t == 'M' || t == 'P' || t == 'O' || t == 'I';
        if (room && fast && direct) continue; // already sent directly
        g_net->publish(o.topic, o.payload, o.retain);
    }
    g_ses.subs.clear();
    g_ses.unsubs.clear();
    g_ses.out.clear();
}

static void notify(std::string const& text, NotificationIcon icon = NotificationIcon::Info) {
    if (auto n = Notification::create(text, icon, 3.f)) n->show();
}

static void pumpNet() {
    if (!g_net) return;
    double now = netNow();
    for (auto& m : g_net->drain()) g_ses.handle(m.topic, m.payload, now);
    if (g_direct) {
        if (g_ses.inRoom())
            for (auto& [from, payload] : g_direct->drain()) g_ses.handle(g_ses.roomTopic(), payload, now);
        else g_direct->drain();
        g_ses.myCands = g_direct->candidates();
        for (auto const& [id, c] : g_ses.peerCands) g_direct->setPeer(id, c);
        // the direct ping is the real one when linked
        std::string mid = g_ses.mainId();
        if (!mid.empty() && mid != g_ses.myId && g_direct->ping(mid) > 0) g_ses.rtt = g_direct->ping(mid);
    }
    g_ses.tick(now);
    if (g_onlineRun && g_follower) g_ses.ping(now);
    flushNet();

    if (!g_ses.closedReason.empty()) {
        notify(g_ses.closedReason, NotificationIcon::Warning);
        g_ses.closedReason.clear();
    }
    if (g_ses.quitRequest) {
        g_ses.quitRequest = false;
        if (auto pl = PlayLayer::get(); pl && g_onlineRun && g_follower) {
            notify("The main player left the level.");
            pl->onQuit();
        }
    }
    if (g_ses.startRequest) {
        g_ses.startRequest = false;
        if (PlayLayer::get()) return; // already playing
        auto scene = CCDirector::get()->getRunningScene();
        LevelInfoLayer* page = scene ? scene->getChildByType<LevelInfoLayer>(0) : nullptr;
        if (page && page->m_level && page->m_level->m_levelID.value() == g_ses.level) {
            g_nextMode = std::clamp(g_ses.mode, 0, kModeCount - 1);
            g_nextOnline = true;
            g_coopPress = true;
            page->onPlay(page);
            g_coopPress = false;
        } else {
            notify(fmt::format("The game started! Open \"{}\" (ID {}) to join.", g_ses.levelName, g_ses.level), NotificationIcon::Warning);
        }
    }
}

// ---------- online: following the main player ----------
// Everyone except the main player runs the same level a little behind and never past
// the last tick the main player reported, so each of the main player's inputs is
// pressed on exactly the same tick it happened on.
static coopnet::Snap s_lastSnap{0, 0, 0, 0, 0}, s_prevSnap{0, 0, 0, 0, 0};
static double s_lastSnapAt = 0;
static int s_snapCount = 0;
static bool g_allowDeath = false; // a follower's player 1 only dies when the main player's does (or our mouse hit something)

class $modify(CoopBaseLayer, GJBaseGameLayer) {
    bool isOnlineRun() {
        auto pl = PlayLayer::get();
        return g_onlineRun && pl && static_cast<GJBaseGameLayer*>(pl) == this;
    }
    void update(float dt) {
        if (g_follower && isOnlineRun()) {
            int cur = (int)m_gameState.m_currentProgress;
            // the main player died: show it here too
            if (g_ses.mainDeathTick >= 0 && cur >= g_ses.mainDeathTick - (int)(g_ses.rtt * 120) && m_player1 && !m_player1->m_isDead) {
                g_allowDeath = true;
                PlayLayer::get()->destroyPlayer(m_player1, nullptr);
                g_allowDeath = false;
            }
            if (g_ses.takeReset(cur, m_player1 && m_player1->m_isDead)) {
                s_snapCount = 0;
                g_internalReset = true;
                PlayLayer::get()->resetLevel();
                g_internalReset = false;
                return;
            }
            // Run in real time, right where the main player is now (their last report + half
            // the ping), instead of waiting for each message. Small differences are eased out
            // by speeding up/slowing down a few percent, so nothing freezes or lurches.
            int est = g_ses.estimateMainTick(netNow());
            if (est < 0) return; // the main player hasn't started yet
            int diff = est - cur;
            float scale = 1.f;
            if (diff > 240) scale = 3.f;                 // over a second behind (loading): catch up fast
            else scale = std::clamp(1.f + diff / 240.f, 0.85f, 1.25f);
            dt *= scale;
        }
        GJBaseGameLayer::update(dt);
    }
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        bool run = isOnlineRun();
        if (run && g_follower) g_ses.inputsFor((int)m_gameState.m_currentProgress); // player 1 is a puppet (below), inputs aren't replayed
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        if (!run || isHalfTick || !m_player1) return;
        int tick = (int)m_gameState.m_currentProgress;
        if (g_onlineMain) {
            g_lastSnap = {tick, m_player1->m_position.x, m_player1->m_position.y, m_player1->getRotation(), m_player1->m_yVelocity};
        } else if (g_follower && !m_player1->m_isDead) {
            // Player 1 is a puppet of the main player's real player: their newest position,
            // moved on by its speed to "now" (half the ping + time since it arrived).
            for (auto const& sn : g_ses.snapsUpTo(1 << 30)) { s_prevSnap = s_lastSnap; s_lastSnap = sn; s_lastSnapAt = netNow(); s_snapCount++; }
            if (s_snapCount >= 2 && s_lastSnap.tick > s_prevSnap.tick) {
                float secs = (s_lastSnap.tick - s_prevSnap.tick) / 240.f;
                float vx = (s_lastSnap.x - s_prevSnap.x) / secs, vy = (s_lastSnap.y - s_prevSnap.y) / secs;
                float ahead = (float)std::min(0.25, netNow() - s_lastSnapAt + g_ses.rtt / 2.0);
                CCPoint target(s_lastSnap.x + vx * ahead, s_lastSnap.y + vy * ahead);
                auto p = m_player1;
                // ease toward it (no popping), snap if far (teleports, restarts)
                CCPoint d = target - p->m_position;
                p->m_position = ccpLength(d) > 120.f ? target : p->m_position + d * 0.5f;
                p->setPosition(p->m_position);
                p->setRotation(s_lastSnap.rot);
            }
        }
    }
    void handleButton(bool down, int button, bool isPlayer1) {
        if (g_follower && g_internalPress == 0 && isOnlineRun()) return; // only the main player controls player 1
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }
};

// The main player's inputs are sent with the exact tick they took effect on.
class $modify(CoopPlayerObject, PlayerObject) {
    void sendIt(bool down, PlayerButton b) {
        if (!g_onlineRun || !g_onlineMain) return;
        auto pl = PlayLayer::get();
        if (!pl) return;
        bool two = pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode;
        bool isP2 = this == pl->m_player2;
        if (this != pl->m_player1 && !(two && isP2)) return;
        g_ses.sendInput((int)pl->m_gameState.m_currentProgress, down, (int)b, !isP2);
        flushNet(); // right away, not next frame
    }
    bool pushButton(PlayerButton b) {
        bool r = PlayerObject::pushButton(b);
        sendIt(true, b);
        return r;
    }
    bool releaseButton(PlayerButton b) {
        bool r = PlayerObject::releaseButton(b);
        sendIt(false, b);
        return r;
    }
};

// ---------- geometry ----------

static bool satOverlap(CCPoint const* a, int na, CCPoint const* b, int nb) {
    CCPoint const* polys[2] = {a, b};
    int counts[2] = {na, nb};
    for (int p = 0; p < 2; p++) {
        auto poly = polys[p];
        int n = counts[p];
        for (int i = 0; i < n; i++) {
            CCPoint e = poly[(i + 1) % n] - poly[i];
            CCPoint axis(-e.y, e.x);
            if (axis.x == 0.f && axis.y == 0.f) continue;
            float minA = 1e30f, maxA = -1e30f, minB = 1e30f, maxB = -1e30f;
            for (int k = 0; k < na; k++) { float d = a[k].x * axis.x + a[k].y * axis.y; minA = std::min(minA, d); maxA = std::max(maxA, d); }
            for (int k = 0; k < nb; k++) { float d = b[k].x * axis.x + b[k].y * axis.y; minB = std::min(minB, d); maxB = std::max(maxB, d); }
            if (maxA < minB || maxB < minA) return false;
        }
    }
    return true;
}

static bool isRightAngle(float deg) {
    float r = std::fmod(std::fabs(deg), 90.f);
    return r < 0.01f || r > 89.99f;
}

static bool isHazardType(GameObjectType t) {
    return t == GameObjectType::Hazard || t == GameObjectType::AnimatedHazard;
}
static bool isBlockType(GameObjectType t) {
    return t == GameObjectType::Solid || t == GameObjectType::Slope || t == GameObjectType::Breakable;
}

// Can this object hurt right now? Same things the player ignores are ignored:
// toggled-off groups, broken/disabled objects, "No Touch" and "Passable".
static bool isPortalType(GameObjectType t) {
    switch (t) {
        case GameObjectType::InverseGravityPortal: case GameObjectType::NormalGravityPortal: case GameObjectType::ShipPortal:
        case GameObjectType::CubePortal: case GameObjectType::InverseMirrorPortal: case GameObjectType::NormalMirrorPortal:
        case GameObjectType::BallPortal: case GameObjectType::RegularSizePortal: case GameObjectType::MiniSizePortal:
        case GameObjectType::UfoPortal: case GameObjectType::DualPortal: case GameObjectType::SoloPortal:
        case GameObjectType::WavePortal: case GameObjectType::RobotPortal: case GameObjectType::TeleportPortal:
        case GameObjectType::SpiderPortal: case GameObjectType::SwingPortal: case GameObjectType::GravityTogglePortal:
            return true;
        default: return false;
    }
}

static bool isLive(GameObject* o) {
    if (!o) return false;
    if (isPortalType(o->m_objectType)) return false; // portals never kill the mouse
    if (o->m_isDisabled || o->m_isGroupDisabled) return false;
    if (o->m_isNoTouch || o->m_isPassable) return false;
    return true;
}

// Does a square (center p, half-size h) touch the object's hitbox?
static bool squareHits(GameObject* o, CCPoint p, float h) {
    if (h <= 0.f) return false;
    CCRect const& r = o->getObjectRect();
    if (r.size.width <= 0.f && r.size.height <= 0.f && o->m_objectRadius <= 0.f) return false;

    CCPoint sq[4] = {CCPoint(p.x - h, p.y - h), CCPoint(p.x + h, p.y - h), CCPoint(p.x + h, p.y + h), CCPoint(p.x - h, p.y + h)};
    float rot = o->getObjectRotation();
    auto type = o->m_objectType;

    // saws and other round hazards
    if (o->m_objectRadius > 0.f && !isBlockType(type)) {
        float rad = std::min(r.size.width, r.size.height) / 2.f;
        if (rad <= 0.f) rad = o->m_objectRadius * std::max(std::fabs(o->m_scaleX), std::fabs(o->m_scaleY));
        CCPoint c(r.getMidX(), r.getMidY());
        float cx = std::clamp(c.x, p.x - h, p.x + h);
        float cy = std::clamp(c.y, p.y - h, p.y + h);
        float dx = c.x - cx, dy = c.y - cy;
        return dx * dx + dy * dy <= rad * rad;
    }

    // rotated at an odd angle: the game's own rotated hitbox
    if (!isRightAngle(rot) && type != GameObjectType::Slope) {
        if (auto obb = o->getOrientedBox()) {
            CCPoint box[4] = {obb->m_corners[0], obb->m_corners[1], obb->m_corners[2], obb->m_corners[3]};
            return satOverlap(sq, 4, box, 4);
        }
    }

    if (p.x + h < r.getMinX() || p.x - h > r.getMaxX() || p.y + h < r.getMinY() || p.y - h > r.getMaxY())
        return false;

    if (type == GameObjectType::Slope) {
        // A slope fills half its box. Unflipped and unrotated, the solid corner
        // is the bottom-right one; apply the object's flips and rotation.
        float sx = 1.f, sy = -1.f;
        if (o->m_isFlipX) sx = -sx;
        if (o->m_isFlipY) sy = -sy;
        float a = rot * 3.14159265f / 180.f; // cocos rotation is clockwise
        float rx = sx * std::cos(a) + sy * std::sin(a);
        float ry = -sx * std::sin(a) + sy * std::cos(a);
        int cx = rx >= 0.f ? 1 : -1, cy = ry >= 0.f ? 1 : -1;
        float mx = r.getMidX(), my = r.getMidY(), hw = r.size.width / 2.f, hh = r.size.height / 2.f;
        CCPoint tri[3];
        int n = 0;
        int corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
        for (auto& k : corners) {
            if (k[0] == -cx && k[1] == -cy) continue; // the empty corner
            if (n < 3) tri[n++] = CCPoint(mx + k[0] * hw, my + k[1] * hh);
        }
        return satOverlap(sq, 4, tri, 3);
    }
    return true;
}

// ---------- screen <-> level ----------

// Invisible node inside the level. When the game draws it, it records the exact
// matrices the level is drawn with (camera, zoom, screen rotation, mirror flips,
// 3D flip animation), so the mouse maps to exactly what's under it on screen.
class CoopProbe : public CCNode {
public:
    coop::Projection proj;
    int draws = 0; // how many frames the level has been drawn
    static CoopProbe* create() {
        auto r = new CoopProbe();
        if (r->init()) { r->autorelease(); return r; }
        delete r;
        return nullptr;
    }
    void draw() override {
        kmMat4 mv, pr, m;
        kmGLGetMatrix(KM_GL_MODELVIEW, &mv);
        kmGLGetMatrix(KM_GL_PROJECTION, &pr);
        kmMat4Multiply(&m, &pr, &mv);
        auto win = CCDirector::get()->getWinSize();
        proj.set(m.mat, win.width, win.height);
        draws++;
    }
};

static bool g_mirrorMode = false;
static bool g_overlayPaused = false;
static CCPoint g_overlayCenter = CCPoint(0, 0);

// The mouse box, drawn on top of the screen (not inside the level), so it is
// always exactly at the mouse. While paused it keeps following the mouse.
class CoopDotOverlay : public CCDrawNode {
public:
    static CoopDotOverlay* create() {
        auto r = new CoopDotOverlay();
        if (r->init()) { r->autorelease(); return r; }
        delete r;
        return nullptr;
    }
    void visit() override {
        auto pl = PlayLayer::get();
        if (pl && pl->m_isPaused && g_overlayPaused) {
            auto win = CCDirector::get()->getWinSize();
            CCPoint m = geode::cocos::getMousePos();
            m.x = std::clamp(m.x, 0.f, win.width);
            m.y = std::clamp(m.y, 0.f, win.height);
            if (g_mirrorMode) m = CCPoint(win.width - m.x, win.height - m.y);
            this->setPosition(m - g_overlayCenter);
        } else {
            this->setPosition(CCPoint(0, 0));
        }
        CCDrawNode::visit();
    }
};

// ---------- the co-op run ----------

class $modify(CoopPlayLayer, PlayLayer) {
    struct Fields {
        int mode = -1;
        CoopDotOverlay* dot = nullptr;
        CoopProbe* probe = nullptr;
        CCDrawNode* ring = nullptr;      // tether / keep-away ring around player 1
        CCClippingNode* dark = nullptr;  // flashlight
        CCDrawNode* light = nullptr;
        CCLabelBMFont* label = nullptr;

        std::vector<GameObject*> obstacles;
        std::vector<float> lastMid;      // where each obstacle was at the last pass
        unsigned int lastCount = 0xFFFFFFFF;
        std::unordered_map<int, std::vector<GameObject*>> buckets;
        float bucketTimer = 0.f;
        float fullTimer = 0.f;
        std::unordered_set<GameObject*> passable; // the player went through these, so the mouse can too

        float grace = 0.f;
        bool warpPending = true;
        int warpUntilDraw = 2; // keep the mouse on player 1 until the new screen has been drawn
        bool resumeSnap = false;
        bool dotDead = false;
        CCPoint dotScreen = CCPoint(0, 0);
        CCPoint lastPlayerPos = CCPoint(0, 0);
        bool havePlayerPos = false;
        CCPoint stillAnchor = CCPoint(0, 0);
        float stillTime = 0.f;
        std::vector<GameObject*> portals;    // blue teleport portals
        float tpCooldown = 0.f;

        float drawnSize = -1.f;
        int drawnState = -1;

        // cursor bot
        bool bot = false;
        coopbot::Bot botBrain;
        std::unordered_map<GameObject*, CCPoint> lastMidOf;
        CCPoint lastViewCenter = CCPoint(0, 0);
        bool haveView = false;
        CCPoint camVel = CCPoint(0, 0);

        // online
        bool online = false;
        bool ownDot = true;       // false for the online main player / watchers
        int role = 0;
        float sendTimer = 0.f;
        float waitTime = 0.f;
        bool sentDeath = false;
        std::map<std::string, CCLabelBMFont*> nameLabels;
        CCLabelBMFont* info = nullptr;
        float infoTime = 0.f;
        CCPoint prevDot = CCPoint(0, 0), curDot = CCPoint(0, 0);
        bool havePrevDot = false;
    };

    static constexpr float kBucket = 150.f;

    ModeDef const& def() { return kModes[std::clamp(m_fields->mode, 0, kModeCount - 1)]; }
    float graceTime() { return (float)setting<int64_t>("grace-ms") / 1000.f; }

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        int mode = g_nextMode;
        g_nextMode = -1;
        bool online = g_nextOnline && g_ses.inRoom();
        g_nextOnline = false;
        g_coopActive = mode >= 0 && mode < kModeCount;
        g_onlineRun = g_follower = g_onlineMain = false;
        if (!PlayLayer::init(level, dontCreateObjects)) return false;
        if (!g_coopActive) return true;

        auto f = m_fields.self();
        f->mode = mode;
        f->online = online;
        f->bot = g_nextBot && !online;
        if (f->bot) f->mode = mode = 0; // the bot plays Classic only
        g_nextBot = false;
        if (online) {
            f->role = g_ses.myRole();
            f->ownDot = f->role == coopnet::RoleMouse;
            g_onlineRun = true;
            g_onlineMain = f->role == coopnet::RoleMain;
            g_follower = !g_onlineMain;
            g_ses.resetGame();
            s_snapCount = 0;
        }
        auto const& d = def();
        auto win = CCDirector::get()->getWinSize();

        f->probe = CoopProbe::create();
        f->probe->setID("coop-probe"_spr);
        m_objectLayer->addChild(f->probe, 9999);
        f->dot = CoopDotOverlay::create();
        f->dot->setID("coop-dot"_spr);
        this->addChild(f->dot, 1001);
        g_mirrorMode = def().mirror;
        g_overlayPaused = f->ownDot && !f->bot;

        if (d.tether || d.keepAway) {
            f->ring = CCDrawNode::create();
            f->ring->setID("coop-ring"_spr);
            m_objectLayer->addChild(f->ring, 9998);
            if (d.tether) {
                float rad = (float)setting<int64_t>("tether-blocks") * 30.f;
                f->ring->drawCircle(CCPoint(0, 0), rad, ccColor4F{0.f, 0.f, 0.f, 0.f}, 1.5f, ccColor4F{0.35f, 0.75f, 1.f, 0.5f}, 64);
            }
            if (d.keepAway) {
                float rad = (float)setting<int64_t>("keep-away-blocks") * 30.f;
                f->ring->drawCircle(CCPoint(0, 0), rad, ccColor4F{1.f, 0.2f, 0.2f, 0.08f}, 1.5f, ccColor4F{1.f, 0.3f, 0.3f, 0.6f}, 48);
            }
        }

        if (d.flashlight && (!online || g_onlineMain)) {
            f->light = CCDrawNode::create();
            float rad = (float)setting<int64_t>("light-radius");
            f->light->drawDot(CCPoint(0, 0), rad, ccColor4F{1.f, 1.f, 1.f, 1.f});
            f->dark = CCClippingNode::create(f->light);
            f->dark->setInverted(true);
            f->dark->setID("coop-flashlight"_spr);
            f->dark->addChild(CCLayerColor::create(ccColor4B{0, 0, 0, 250}, win.width, win.height));
            this->addChild(f->dark, 900);
        }

        std::string title = f->bot ? std::string("Co-op: Classic  -  Bot is player 2") : fmt::format("Co-op: {}", d.name);
        if (online)
            title = fmt::format("Online Co-op: {}  -  you: {}", d.name, coopnet::roleName(f->role));
        f->label = CCLabelBMFont::create(title.c_str(), "goldFont.fnt");
        f->label->setScale(0.45f);
        f->label->setOpacity(170);
        f->label->setPosition(CCPoint(win.width / 2.f, win.height - 12.f));
        f->label->setID("coop-label"_spr);
        this->addChild(f->label, 1000);

        f->info = CCLabelBMFont::create("", "bigFont.fnt");
        f->info->setScale(0.45f);
        f->info->setPosition(CCPoint(win.width / 2.f, win.height - 34.f));
        f->info->setID("coop-info"_spr);
        this->addChild(f->info, 1000);

        f->grace = graceTime();
        f->warpPending = true;
        f->warpUntilDraw = (f->probe ? f->probe->draws : 0) + 2;
        return true;
    }

    void resetLevel() {
        auto f = m_fields.self();
        // followers restart together with the main player (not on their own death or the R key);
        // the game's own restart while the level is starting up still goes through
        if (f->online && g_follower && !g_internalReset &&
            ((m_player1 && m_player1->m_isDead) || m_gameState.m_currentProgress > 0)) return;
        if (f->online && g_onlineMain) { g_ses.sendReset(); flushNet(); }
        f->sentDeath = false;
        PlayLayer::resetLevel();
        if (f->mode < 0) return;
        f->grace = graceTime();
        f->warpPending = true;
        f->warpUntilDraw = (f->probe ? f->probe->draws : 0) + 2;
        f->dotDead = false;
        f->bucketTimer = 0.f;
        f->havePlayerPos = false;
        f->stillTime = 0.f;
    }

    // After unpausing, the box (which followed the mouse while paused) gets a moment of safety
    void resume() {
        PlayLayer::resume();
        auto f = m_fields.self();
        if (f->mode < 0) return;
        f->resumeSnap = true;
        f->grace = std::max(f->grace, 0.4f);
        f->stillTime = 0.f;
    }

    void onQuit() {
        if (m_fields->online && g_onlineMain) { g_ses.sendQuit(); flushNet(); }
        g_coopActive = false;
        g_onlineRun = g_follower = g_onlineMain = false;
        PlayLayer::onQuit();
    }

    // online games follow one attempt at a time from the start, so no practice mode
    void togglePracticeMode(bool practice) {
        if (m_fields->online && practice) {
            notify("Practice mode isn't available in online co-op.", NotificationIcon::Warning);
            return;
        }
        PlayLayer::togglePracticeMode(practice);
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        if (m_fields->online && g_follower && !g_allowDeath) return; // player 1 here is a puppet; only real deaths count
        PlayLayer::destroyPlayer(player, obj);
        auto f = m_fields.self();
        if (f->online && g_onlineMain && !f->sentDeath && m_player1 && m_player1->m_isDead) {
            f->sentDeath = true;
            g_ses.sendDeath((int)m_gameState.m_currentProgress);
            flushNet();
        }
    }

    void showInfo(std::string const& text, float secs) {
        auto f = m_fields.self();
        if (!f->info) return;
        f->info->setString(text.c_str());
        f->infoTime = secs;
    }

    // other players' mice, drawn where they are in the level
    void drawRemoteMice() {
        auto f = m_fields.self();
        float size = (float)setting<int64_t>("dot-size");
        std::unordered_set<std::string> seen;
        for (auto const& [id, m] : g_ses.mice) {
            if (id == g_ses.myId) continue;
            seen.insert(id);
            // where their mouse is now: last position moved on by its speed (up to 1/4 s)
            float ahead = std::min(0.25f, (float)(g_ses.rtt / 2.0 + (netNow() - m.seen)));
            CCPoint lp(m.x + m.vx * ahead, m.y + m.vy * ahead);
            CCPoint sp = levelToScreen(lp);
            CCPoint edge = levelToScreen(CCPoint(lp.x + size / 2.f, lp.y));
            float rad = std::max(ccpDistance(sp, edge), 4.f);
            f->dot->drawCircle(sp, rad, ccColor4F{1.f, 0.55f, 0.1f, 0.9f}, 1.5f, ccColor4F{1.f, 1.f, 1.f, 1.f}, 24);
            auto& lbl = f->nameLabels[id];
            if (!lbl) {
                lbl = CCLabelBMFont::create(m.name.c_str(), "chatFont.fnt");
                lbl->setScale(0.55f);
                this->addChild(lbl, 1002);
            }
            lbl->setPosition(sp + CCPoint(0.f, rad + 8.f));
        }
        for (auto it = f->nameLabels.begin(); it != f->nameLabels.end();) {
            if (!seen.count(it->first)) { it->second->removeFromParent(); it = f->nameLabels.erase(it); }
            else ++it;
        }
    }

    // online bookkeeping each frame; returns false when this player has no mouse of their own
    bool onlineFrame(float dt) {
        auto f = m_fields.self();
        if (f->infoTime > 0.f) { f->infoTime -= dt; if (f->infoTime <= 0.f && f->info) f->info->setString(""); }
        if (g_onlineMain) {
            f->sendTimer -= dt;
            if (f->sendTimer <= 0.f) { // let everyone else advance up to here
                g_ses.sendWatermark(g_lastSnap);
                f->sendTimer = 1.f / 60.f;
            }
            if (g_ses.killRequest) {
                g_ses.killRequest = false;
                if (m_player1 && !m_player1->m_isDead && !m_hasCompletedLevel) {
                    showInfo(fmt::format("{}'s mouse hit something!", g_ses.killedBy), 2.f);
                    this->destroyPlayer(m_player1, nullptr);
                }
            }
        } else {
            bool waiting = g_ses.estimateMainTick(netNow()) < 0;
            f->waitTime = waiting ? f->waitTime + dt : 0.f;
            if (f->waitTime > 0.6f) showInfo(fmt::format("Waiting for {}...", g_ses.nameOf(g_ses.mainId())), 0.3f);
            if (f->label) f->label->setString(fmt::format("Online Co-op: {}  -  you: {}  -  ping {} ms", kModes[std::clamp(f->mode, 0, kModeCount - 1)].name,
                                                          coopnet::roleName(f->role), (int)(g_ses.rtt * 1000)).c_str());
        }
        if (!f->ownDot) {
            f->dot->clear();
            drawRemoteMice();
            return false;
        }
        return true;
    }

    CCPoint toObjectLayer(CCNode* n) {
        if (!n || !n->getParent()) return CCPoint(0, 0);
        return m_objectLayer->convertToNodeSpace(n->getParent()->convertToWorldSpace(n->getPosition()));
    }
    CCPoint toScreen(CCNode* n) {
        if (!n || !n->getParent()) return CCPoint(0, 0);
        return n->getParent()->convertToWorldSpace(n->getPosition());
    }
    CCPoint screenToLevel(CCPoint sp) {
        auto f = m_fields.self();
        double x, y;
        if (f->probe && f->probe->proj.toLevel(sp.x, sp.y, x, y)) return CCPoint((float)x, (float)y);
        return m_objectLayer->convertToNodeSpace(sp);
    }
    CCPoint levelToScreen(CCPoint lp) {
        auto f = m_fields.self();
        double x, y;
        if (f->probe && f->probe->proj.toScreen(lp.x, lp.y, x, y)) return CCPoint((float)x, (float)y);
        return m_objectLayer->convertToWorldSpace(lp);
    }
    // mouse position <-> dot position on screen (Mirror flips it)
    CCPoint flipIfMirror(CCPoint p) {
        if (!def().mirror) return p;
        auto win = CCDirector::get()->getWinSize();
        return CCPoint(win.width - p.x, win.height - p.y);
    }

    void refreshObstacles(float centerX) {
        auto f = m_fields.self();
        if (!m_objects) return;
        unsigned int count = m_objects->count();
        if (count != f->lastCount) {
            f->lastCount = count;
            f->obstacles.clear();
            f->lastMid.clear();
            f->portals.clear();
            for (unsigned int i = 0; i < count; i++) {
                auto o = static_cast<GameObject*>(m_objects->objectAtIndex(i));
                if (!o) continue;
                auto t = o->m_objectType;
                if (t == GameObjectType::TeleportPortal) {
                    auto tp = static_cast<TeleportPortalObject*>(o);
                    if (!tp->m_isYellowPortal && tp->m_orangePortal) f->portals.push_back(o);
                }
                // blocks are kept even in Spikes Only so the pass-through learning sees them
                if (isHazardType(t) || isBlockType(t)) {
                    f->obstacles.push_back(o);
                    f->lastMid.push_back(o->getObjectRect().getMidX());
                }
            }
            f->bucketTimer = 0.f;
            f->fullTimer = 0.f;
        }
        // re-sort often so moving objects (move triggers) are found where they are now.
        // Near the action every 0.06s, the whole level every second.
        if (f->bucketTimer > 0.f) return;
        f->bucketTimer = 0.06f;
        bool full = f->fullTimer <= 0.f;
        if (full) f->fullTimer = 1.f;
        f->buckets.clear();
        for (size_t i = 0; i < f->obstacles.size(); i++) {
            auto o = f->obstacles[i];
            if (!full && std::fabs(f->lastMid[i] - centerX) > 2500.f) continue;
            if (!isLive(o)) continue;
            CCRect const& r = o->getObjectRect();
            float minX = r.getMinX(), maxX = r.getMaxX();
            f->lastMid[i] = r.getMidX();
            if (!isRightAngle(o->getObjectRotation())) {
                float w = std::max(r.size.width, r.size.height);
                minX = r.getMidX() - w; maxX = r.getMidX() + w;
            }
            if (!full && std::fabs(r.getMidX() - centerX) > 2500.f) continue;
            int b0 = (int)std::floor(minX / kBucket), b1 = (int)std::floor(maxX / kBucket);
            if (b1 - b0 > 60) b1 = b0 + 60;
            for (int b = b0; b <= b1; b++) f->buckets[b].push_back(o);
        }
    }

    template <class F> void forNearby(CCPoint p, float h, F&& fn) {
        auto f = m_fields.self();
        int b0 = (int)std::floor((p.x - h) / kBucket) - 2, b1 = (int)std::floor((p.x + h) / kBucket) + 2;
        for (int b = b0; b <= b1; b++) {
            auto it = f->buckets.find(b);
            if (it == f->buckets.end()) continue;
            for (auto o : it->second) {
                if (!isLive(o)) continue;
                if (fn(o)) return;
            }
        }
    }

    // If a player is inside something and still alive, the game let them through
    // (fake blocks, walls only one player collides with...), so the mouse goes through it too.
    void learnPassable(PlayerObject* p) {
        if (!p || p->m_isDead || !p->isVisible()) return;
        auto f = m_fields.self();
        CCRect const& pr = p->getObjectRect();
        if (pr.size.width <= 0.f) return;
        CCPoint c(pr.getMidX(), pr.getMidY());
        float half = std::min(pr.size.width, pr.size.height) / 2.f;
        forNearby(c, half, [&](GameObject* o) {
            if (f->passable.count(o)) return false;
            // blocks: well inside (standing on or sliding along a block isn't "through")
            // hazards: overlapping at all without dying
            float h = isBlockType(o->m_objectType) ? half - 7.f : half - 2.f;
            if (squareHits(o, c, h)) f->passable.insert(o);
            return false;
        });
    }

    GameObject* findHit(CCPoint p, float h) {
        auto f = m_fields.self();
        bool blocks = def().blocks;
        GameObject* hit = nullptr;
        forNearby(p, h, [&](GameObject* o) {
            if (!blocks && isBlockType(o->m_objectType)) return false;
            if (f->passable.count(o)) return false;
            if (squareHits(o, p, h)) { hit = o; return true; }
            return false;
        });
        return hit;
    }

    // state: 0 normal, 1 safe, 2 dead, 3-5 keep-moving warnings
    // Draws the box exactly where its hitbox is on screen (follows flips/rotation/zoom).
    // state: 0 normal, 1 safe, 2 dead, 3-5 keep-moving warnings
    void drawDot(CCPoint dotPos, float size, int state) {
        auto f = m_fields.self();
        f->dot->clear();
        float h = size / 2.f;
        ccColor4F fill{0.2f, 0.6f, 1.f, 0.9f};
        ccColor4F edge{1.f, 1.f, 1.f, 1.f};
        if (state == 1) { fill.a = 0.4f; edge.a = 0.5f; }
        if (state == 2) fill = ccColor4F{1.f, 0.2f, 0.2f, 0.9f};
        if (state >= 3) { float t = (state - 2) / 3.f; fill = ccColor4F{0.2f + 0.8f * t, 0.6f - 0.1f * t, 1.f - 0.9f * t, 0.9f}; }
        CCPoint corners[4] = {
            levelToScreen(dotPos + CCPoint(-h, -h)), levelToScreen(dotPos + CCPoint(h, -h)),
            levelToScreen(dotPos + CCPoint(h, h)), levelToScreen(dotPos + CCPoint(-h, h)),
        };
        CCPoint center = f->dotScreen;
        float rad = 0.f;
        for (auto& c : corners) rad += ccpDistance(c, center);
        rad = std::max(rad / 4.f * 0.75f, 4.f);
        f->dot->drawCircle(center, rad, fill, 1.5f, edge, 24);
        if (setting<bool>("show-hitbox"))
            f->dot->drawPolygon(corners, 4, ccColor4F{0.f, 0.f, 0.f, 0.f}, 0.75f, ccColor4F{0.f, 1.f, 0.4f, 0.9f});
        g_overlayCenter = center;
    }

    void killBoth(GameObject* hit, float size) {
        auto f = m_fields.self();
        f->dotDead = true;
        if (f->online) { g_ses.sendKill((int)m_gameState.m_currentProgress); flushNet(); }
        g_allowDeath = true;
        this->destroyPlayer(m_player1, hit);
        g_allowDeath = false;
    }

    // What the bot sees: obstacles near the screen, their speed, the view's motion, portals.
    struct BotWorld : coopbot::World {
        CoopPlayLayer* pl = nullptr;
        std::vector<GameObject*> objs;
        std::vector<coopbot::V> vels;
        coopbot::V toLevel(coopbot::V s) const override { auto p = pl->screenToLevel(CCPoint(s.x, s.y)); return {p.x, p.y}; }
        coopbot::V toScreen(coopbot::V l) const override { auto p = pl->levelToScreen(CCPoint(l.x, l.y)); return {p.x, p.y}; }
        int obstacleCount() const override { return (int)objs.size(); }
        void obstacleBox(int i, coopbot::V& mn, coopbot::V& mx) const override {
            auto o = objs[i];
            CCRect const& r = o->getObjectRect();
            float ex = 0.f;
            if (!isRightAngle(o->getObjectRotation())) ex = std::max(r.size.width, r.size.height) * 0.5f; // rotated: be generous
            mn = {r.getMinX() - ex, r.getMinY() - ex};
            mx = {r.getMaxX() + ex, r.getMaxY() + ex};
        }
        bool obstacleHits(int i, coopbot::V p, float h) const override { return squareHits(objs[i], CCPoint(p.x, p.y), h); }
        coopbot::V obstacleVel(int i) const override { return vels[i]; }
    };

    CCPoint botStep(float dt, CCPoint cur) {
        auto f = m_fields.self();
        auto win = CCDirector::get()->getWinSize();
        BotWorld w;
        w.pl = this;
        w.W = win.width;
        w.H = win.height;
        // how the view moves through the level (smoothed)
        CCPoint vc = screenToLevel(CCPoint(win.width / 2.f, win.height / 2.f));
        if (f->haveView && dt > 0.f) {
            CCPoint v = (vc - f->lastViewCenter) * (1.f / dt);
            if (ccpLength(v) > 5000.f) v = f->camVel; // a jump (teleport / restart), not motion
            f->camVel = f->camVel * 0.6f + v * 0.4f;
        }
        f->lastViewCenter = vc;
        f->haveView = true;
        w.camVel = {f->camVel.x, f->camVel.y};

        // obstacles around what's on screen
        float minX = 1e30f, maxX = -1e30f;
        for (auto c : {CCPoint(0, 0), CCPoint(win.width, 0), CCPoint(0, win.height), CCPoint(win.width, win.height)}) {
            auto l = screenToLevel(c);
            minX = std::min(minX, l.x);
            maxX = std::max(maxX, l.x);
        }
        refreshObstacles((minX + maxX) / 2.f);
        std::unordered_set<GameObject*> seen;
        int b0 = (int)std::floor((minX - 300.f) / kBucket), b1 = (int)std::floor((maxX + 400.f) / kBucket);
        std::unordered_map<GameObject*, CCPoint> mids;
        for (int b = b0; b <= b1; b++) {
            auto it = f->buckets.find(b);
            if (it == f->buckets.end()) continue;
            for (auto o : it->second) {
                if (!isLive(o) || f->passable.count(o) || !seen.insert(o).second) continue;
                CCRect const& r = o->getObjectRect();
                CCPoint mid(r.getMidX(), r.getMidY());
                coopbot::V v{};
                auto lm = f->lastMidOf.find(o);
                if (lm != f->lastMidOf.end() && dt > 0.f) {
                    CCPoint d = (mid - lm->second) * (1.f / dt);
                    if (ccpLength(d) < 3000.f) v = {d.x, d.y};
                }
                mids[o] = mid;
                w.objs.push_back(o);
                w.vels.push_back(v);
            }
        }
        f->lastMidOf = std::move(mids);
        // blue teleport portals and where they lead
        for (auto o : f->portals) {
            if (!isLive(o)) continue;
            auto out = static_cast<TeleportPortalObject*>(o)->m_orangePortal;
            if (!out) continue;
            CCRect const& r = o->getObjectRect();
            CCRect const& r2 = out->getObjectRect();
            if (r.getMaxX() < minX - 300.f || r.getMinX() > maxX + 400.f) continue;
            coopbot::Portal p;
            p.inMin = {r.getMinX(), r.getMinY()};
            p.inMax = {r.getMaxX(), r.getMaxY()};
            p.inCenter = {r.getMidX(), r.getMidY()};
            p.outCenter = {r2.getMidX(), r2.getMidY()};
            w.portals.push_back(p);
        }
        float half = (float)setting<int64_t>("dot-size") / 2.f;
        // play like a second player: stay with player 1, a little ahead of them
        {
            CCPoint pp = levelToScreen(toObjectLayer(m_player1));
            CCPoint ahead = levelToScreen(toObjectLayer(m_player1) + CCPoint(m_player1->m_isGoingLeft ? -60.f : 60.f, 25.f));
            f->botBrain.havePrefer = true;
            f->botBrain.prefer = {std::clamp(ahead.x, 30.f, win.width - 30.f), std::clamp(ahead.y, 30.f, win.height - 30.f)};
            (void)pp;
        }
        auto np = f->botBrain.step(w, {cur.x, cur.y}, dt, half);
        return CCPoint(np.x, np.y);
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto f = m_fields.self();
        if (f->mode < 0 || !f->dot || !m_player1 || !m_player1->getParent()) return;
        if (f->online && !onlineFrame(dt)) return;
        auto const& d = def();
        auto win = CCDirector::get()->getWinSize();

        f->bucketTimer -= dt;
        f->fullTimer -= dt;
        if (f->grace > 0.f) f->grace -= dt;

        CCPoint playerPos = toObjectLayer(m_player1);
        CCPoint playerScreen = levelToScreen(playerPos);

        // Player 1's portals, orbs and pads never move the mouse. The only exception is
        // Tether: if player 1 teleports far away, the mouse gets a moment to catch up
        // instead of dying instantly (the cursor itself isn't moved).
        bool placed = false;
        if (d.tether && f->havePlayerPos && ccpDistance(playerPos, f->lastPlayerPos) > std::max(150.f, 2200.f * dt))
            f->grace = std::max(f->grace, 1.0f);
        f->lastPlayerPos = playerPos;
        f->havePlayerPos = true;
        if (f->tpCooldown > 0.f) f->tpCooldown -= dt;

        if (f->warpPending) {
            // The dot starts right on player 1: at the level start, a start position,
            // a practice checkpoint or any restart. It stays pinned there until the game
            // has drawn the new screen at least twice, because the camera jumps to the
            // start position after the restart and the first frame still shows the old view.
            f->dotScreen = playerScreen;
            geode::cocos::setMousePos(flipIfMirror(f->dotScreen));
            if (f->bot) f->botBrain.reset();
            if (f->probe && f->probe->draws >= f->warpUntilDraw && f->probe->proj.valid) {
                f->warpPending = false;
                f->grace = graceTime(); // the safe time starts once the mouse is in place
            }
            f->resumeSnap = false;
            f->stillAnchor = f->dotScreen;
            f->stillTime = 0.f;
        } else if (placed) {
        } else if (f->bot) {
            f->dotScreen = botStep(dt, f->dotScreen); // the bot plays player 2
            geode::cocos::setMousePos(f->dotScreen);   // and moves your real mouse with it
        } else {
            CCPoint m = geode::cocos::getMousePos();
            m.x = std::clamp(m.x, 0.f, win.width);   // the dot can't leave the screen
            m.y = std::clamp(m.y, 0.f, win.height);
            CCPoint target = flipIfMirror(m);
            if (d.slippery && !f->resumeSnap) {
                float k = 1.f - std::exp(-dt * 5.f);
                f->dotScreen = f->dotScreen + (target - f->dotScreen) * k;
            } else {
                f->dotScreen = target;
            }
        }

        f->resumeSnap = false;
        CCPoint dotPos = screenToLevel(f->dotScreen);
        if (f->havePrevDot) f->prevDot = f->curDot;
        f->curDot = dotPos;
        // the mouse touching a blue teleport portal comes out of its orange one
        if (!placed && f->tpCooldown <= 0.f) {
            float h = (float)setting<int64_t>("dot-size") / 2.f;
            for (auto o : f->portals) {
                if (!isLive(o)) continue;
                CCRect const& r = o->getObjectRect();
                if (dotPos.x + h < r.getMinX() || dotPos.x - h > r.getMaxX() || dotPos.y + h < r.getMinY() || dotPos.y - h > r.getMaxY()) continue;
                auto out = static_cast<TeleportPortalObject*>(o)->m_orangePortal;
                CCRect const& r2 = out->getObjectRect();
                CCPoint rel = dotPos - CCPoint(r.getMidX(), r.getMidY());
                dotPos = CCPoint(r2.getMidX(), r2.getMidY()) + rel;
                f->dotScreen = levelToScreen(dotPos);
                f->dotScreen.x = std::clamp(f->dotScreen.x, 0.f, win.width);
                f->dotScreen.y = std::clamp(f->dotScreen.y, 0.f, win.height);
                dotPos = screenToLevel(f->dotScreen);
                geode::cocos::setMousePos(flipIfMirror(f->dotScreen));
                f->tpCooldown = 0.3f;
                f->grace = std::max(f->grace, 0.4f); // coming out of a portal never kills
                break;
            }
        }
        if (f->ring) f->ring->setPosition(playerPos);
        if (f->light) f->light->setPosition(this->convertToNodeSpace(f->dotScreen));

        bool alive = !m_player1->m_isDead && !m_hasCompletedLevel && !f->dotDead;
        bool safe = f->grace > 0.f || f->warpPending;

        float stillLimit = (float)setting<int64_t>("still-ms") / 1000.f;
        if (d.keepMoving && alive) {
            if (ccpDistance(f->dotScreen, f->stillAnchor) > 18.f || safe) {
                f->stillAnchor = f->dotScreen;
                f->stillTime = 0.f;
            } else {
                f->stillTime += dt;
            }
        }

        float size = (float)setting<int64_t>("dot-size");
        int state = f->dotDead ? 2 : safe ? 1 : 0;
        if (state == 0 && d.keepMoving && f->stillTime > stillLimit * 0.4f)
            state = 3 + std::min(2, (int)((f->stillTime / stillLimit - 0.4f) / 0.2f));
        drawDot(dotPos, size, state); // every frame: the screen can flip or rotate any time
        if (f->online) {
            f->havePrevDot = true;
            drawRemoteMice();
            f->sendTimer -= dt;
            if (f->sendTimer <= 0.f) {
                CCPoint v = f->havePrevDot && dt > 0.f ? (dotPos - f->prevDot) * (1.f / dt) : CCPoint(0, 0);
                g_ses.sendMouse((int)m_gameState.m_currentProgress, dotPos.x, dotPos.y, v.x, v.y);
                f->sendTimer = 1.f / 60.f;
            }
        }

        if (!alive) return;
        refreshObstacles(dotPos.x);
        learnPassable(m_player1);
        if (m_gameState.m_isDualMode) learnPassable(m_player2);
        if (safe) return;

        if (auto hit = findHit(dotPos, size / 2.f)) return killBoth(hit, size);

        if (d.tether) {
            float rad = (float)setting<int64_t>("tether-blocks") * 30.f;
            if (ccpDistance(dotPos, playerPos) > rad) return killBoth(nullptr, size);
        }
        if (d.keepAway) {
            float rad = (float)setting<int64_t>("keep-away-blocks") * 30.f;
            if (ccpDistance(dotPos, playerPos) < rad) return killBoth(nullptr, size);
        }
        if (d.chase && !m_player1->m_isSideways) {
            // "ahead" follows the direction player 1 is going (mirror portals, platformer facing)
            bool left = m_player1->m_isGoingLeft;
            if (left ? dotPos.x > playerPos.x : dotPos.x < playerPos.x) return killBoth(nullptr, size);
        }
        if (d.keepMoving && f->stillTime > stillLimit) return killBoth(nullptr, size);
    }
};

// Mouse clicks don't make player 1 jump during co-op
class $modify(CoopUILayer, UILayer) {
    bool ccTouchBegan(CCTouch* touch, CCEvent* event) {
        if (g_coopActive && PlayLayer::get() && setting<bool>("block-clicks") && !(g_onlineRun && g_onlineMain)) return false;
        return UILayer::ccTouchBegan(touch, event);
    }
};

// ---------- mode picker ----------

class CoopPopup : public Popup {
protected:
    std::function<void(int)> m_onPick;
    int m_selected = 0;
    std::vector<ButtonSprite*> m_sprites;
    CCLabelBMFont* m_desc = nullptr;

    bool initCoop(std::function<void(int)> onPick) {
        if (!Popup::init(400.f, 300.f)) return false;
        m_onPick = std::move(onPick);
        this->setTitle("Co-op Play");
        auto size = m_mainLayer->getContentSize();

        auto hint = CCLabelBMFont::create("Player 1: keyboard.  Player 2: mouse.", "chatFont.fnt");
        hint->setScale(0.6f);
        hint->setPosition(CCPoint(size.width / 2.f, size.height - 44.f));
        m_mainLayer->addChild(hint);

        m_selected = (int)std::clamp<int64_t>(Mod::get()->getSavedValue<int64_t>("last-mode", 0), 0, kModeCount - 1);

        auto menu = CCMenu::create();
        menu->setPosition(CCPoint(0, 0));
        int rows = (kModeCount + 1) / 2;
        for (int m = 0; m < kModeCount; m++) {
            int col = m / rows, row = m % rows;
            float x = size.width / 2.f + (col == 0 ? -82.f : 82.f);
            float y = size.height - 72.f - row * 30.f;
            auto spr = ButtonSprite::create(kModes[m].name, 130, true, "goldFont.fnt", m == m_selected ? "GJ_button_01.png" : "GJ_button_04.png", 26.f, 0.55f);
            m_sprites.push_back(spr);
            auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(CoopPopup::onSelect));
            btn->setTag(m);
            btn->setPosition(CCPoint(x, y));
            menu->addChild(btn);
        }

        m_desc = CCLabelBMFont::create(kModes[m_selected].desc, "chatFont.fnt");
        m_desc->setScale(0.62f);
        m_desc->setAlignment(kCCTextAlignmentCenter);
        m_desc->setPosition(CCPoint(size.width / 2.f, 66.f));
        m_mainLayer->addChild(m_desc);

        auto play = CCMenuItemSpriteExtra::create(ButtonSprite::create("Play", "goldFont.fnt", "GJ_button_02.png", 0.8f), this, menu_selector(CoopPopup::onStart));
        play->setPosition(CCPoint(size.width / 2.f, 26.f));
        menu->addChild(play);
        m_mainLayer->addChild(menu);
        return true;
    }

    void onSelect(CCObject* sender) {
        int m = sender->getTag();
        if (m < 0 || m >= kModeCount) return;
        if (m == m_selected) return onStart(sender); // tapping the chosen mode again starts it
        m_selected = m;
        for (int i = 0; i < (int)m_sprites.size(); i++)
            m_sprites[i]->updateBGImage(i == m ? "GJ_button_01.png" : "GJ_button_04.png");
        m_desc->setString(kModes[m].desc);
    }

    void onStart(CCObject*) {
        Mod::get()->setSavedValue<int64_t>("last-mode", m_selected);
        int mode = m_selected;
        auto cb = m_onPick;
        Ref<CoopPopup> self = this;
        Popup::onClose(nullptr);
        if (cb) cb(mode);
    }

public:
    static CoopPopup* create(std::function<void(int)> onPick) {
        auto r = new CoopPopup();
        if (r->initCoop(std::move(onPick))) { r->autorelease(); return r; }
        delete r;
        return nullptr;
    }
};

// ---------- online menus ----------

static CCMenuItemSpriteExtra* textButton(char const* text, CCObject* target, SEL_MenuHandler sel, char const* bg = "GJ_button_01.png", float scale = 0.6f) {
    return CCMenuItemSpriteExtra::create(ButtonSprite::create(text, "goldFont.fnt", bg, scale), target, sel);
}
static CCLabelBMFont* smallLabel(std::string const& text, float scale = 0.55f, char const* font = "chatFont.fnt") {
    auto l = CCLabelBMFont::create(text.c_str(), font);
    l->setScale(scale);
    return l;
}

// The room you're in: players and their roles, the mode, Start / Leave.
class RoomPopup : public Popup {
protected:
    int m_pageLevel = 0;
    std::string m_pageLevelName;
    CCNode* m_body = nullptr;
    std::string m_sig;

    bool initRoom(int pageLevel, std::string pageLevelName) {
        if (!Popup::init(420.f, 290.f)) return false;
        m_pageLevel = pageLevel;
        m_pageLevelName = std::move(pageLevelName);
        this->setTitle(fmt::format("Room {}", g_ses.code));
        m_body = CCNode::create();
        m_mainLayer->addChild(m_body);
        this->schedule(schedule_selector(RoomPopup::onTick), 0.2f);
        rebuild();
        return true;
    }

    std::string signature() {
        std::string sig = fmt::format("{}|{}|{}|{}|{}|{}", g_ses.code, g_ses.mode, g_ses.isHost, g_ses.level, g_ses.started, g_net ? (int)g_net->state() : -1);
        for (auto const& p : g_ses.peers) sig += fmt::format("|{},{},{}", p.id, p.role, p.name);
        return sig;
    }

    void onTick(float) {
        if (!g_ses.inRoom()) { Popup::onClose(nullptr); return; }
        auto sig = signature();
        if (sig != m_sig) rebuild();
    }

    void rebuild() {
        m_sig = signature();
        m_body->removeAllChildren();
        auto size = m_mainLayer->getContentSize();
        float cx = size.width / 2.f;

        std::string lvl = g_ses.levelName.empty() ? "..." : g_ses.levelName;
        auto lvlLbl = smallLabel(fmt::format("Level: {} (ID {})", lvl, g_ses.level), 0.6f);
        lvlLbl->setPosition(CCPoint(cx, size.height - 46.f));
        m_body->addChild(lvlLbl);
        if (g_ses.level && g_ses.level != m_pageLevel) {
            auto warn = smallLabel(fmt::format("Open that level's page to play (you're on \"{}\").", m_pageLevelName), 0.5f);
            warn->setColor(ccColor3B{255, 90, 90});
            warn->setPosition(CCPoint(cx, size.height - 60.f));
            m_body->addChild(warn);
        }

        auto menu = CCMenu::create();
        menu->setPosition(CCPoint(0, 0));
        m_body->addChild(menu);

        // players
        float y = size.height - 80.f;
        auto head = smallLabel(g_ses.isHost ? "Players (tap a role to change it):" : "Players:", 0.55f);
        head->setPosition(CCPoint(cx, y));
        m_body->addChild(head);
        y -= 24.f;
        for (size_t i = 0; i < g_ses.peers.size() && i < 6; i++) {
            auto const& p = g_ses.peers[i];
            std::string name = p.name;
            if (p.id == g_ses.myId) name += " (you)";
            if (p.id == (g_ses.isHost ? g_ses.myId : g_ses.hostId)) name += " - host";
            auto nl = smallLabel(name, 0.6f);
            nl->setAnchorPoint(CCPoint(0.f, 0.5f));
            nl->setPosition(CCPoint(40.f, y));
            m_body->addChild(nl);
            char const* bg = p.role == coopnet::RoleMain ? "GJ_button_01.png" : p.role == coopnet::RoleMouse ? "GJ_button_02.png" : "GJ_button_04.png";
            if (g_ses.isHost) {
                auto b = CCMenuItemSpriteExtra::create(ButtonSprite::create(coopnet::roleName(p.role), 120, true, "goldFont.fnt", bg, 24.f, 0.5f),
                                                       this, menu_selector(RoomPopup::onRole));
                b->setTag((int)i);
                b->setPosition(CCPoint(size.width - 100.f, y));
                menu->addChild(b);
            } else {
                auto rl = smallLabel(coopnet::roleName(p.role), 0.5f, "goldFont.fnt");
                rl->setPosition(CCPoint(size.width - 100.f, y));
                m_body->addChild(rl);
            }
            y -= 26.f;
        }

        // mode
        std::string modeText = fmt::format("Mode: {}", kModes[std::clamp(g_ses.mode, 0, kModeCount - 1)].name);
        if (g_ses.isHost) {
            auto mb = textButton(modeText.c_str(), this, menu_selector(RoomPopup::onMode), "GJ_button_04.png", 0.5f);
            mb->setPosition(CCPoint(cx, 76.f));
            menu->addChild(mb);
        } else {
            auto ml = smallLabel(modeText, 0.5f, "goldFont.fnt");
            ml->setPosition(CCPoint(cx, 76.f));
            m_body->addChild(ml);
        }

        // start / leave
        auto leave = textButton("Leave", this, menu_selector(RoomPopup::onLeave), "GJ_button_06.png", 0.6f);
        if (g_ses.isHost) {
            auto start = textButton("Start", this, menu_selector(RoomPopup::onStart), "GJ_button_01.png", 0.7f);
            start->setPosition(CCPoint(cx - 60.f, 34.f));
            leave->setPosition(CCPoint(cx + 60.f, 34.f));
            menu->addChild(start);
        } else {
            auto wait = smallLabel("Waiting for the host to start...", 0.5f);
            wait->setPosition(CCPoint(cx - 60.f, 34.f));
            m_body->addChild(wait);
            leave->setPosition(CCPoint(cx + 110.f, 34.f));
        }
        menu->addChild(leave);
        if (g_net && g_net->state() != coopnet::NetState::Connected) {
            auto st = smallLabel(g_net->status(), 0.45f);
            st->setColor(ccColor3B{255, 200, 90});
            st->setPosition(CCPoint(cx, 56.f));
            m_body->addChild(st);
        }
    }

    void onRole(CCObject* s) {
        int i = s->getTag();
        if (i >= 0 && i < (int)g_ses.peers.size()) g_ses.cycleRole(g_ses.peers[i].id);
        flushNet();
        rebuild();
    }
    void onMode(CCObject*) {
        g_ses.setMode((g_ses.mode + 1) % kModeCount);
        Mod::get()->setSavedValue<int64_t>("last-mode", g_ses.mode);
        flushNet();
        rebuild();
    }
    void onStart(CCObject*) {
        std::string why;
        if (!g_ses.canStart(&why)) { FLAlertLayer::create("Can't start yet", why, "OK")->show(); return; }
        if (g_ses.level != m_pageLevel) { FLAlertLayer::create("Can't start", "Open this room's level page first.", "OK")->show(); return; }
        g_ses.startGame(netNow());
        flushNet();
    }
    void onLeave(CCObject*) {
        g_ses.leaveRoom();
        flushNet();
        Popup::onClose(nullptr);
    }

public:
    static RoomPopup* create(int pageLevel, std::string pageLevelName) {
        auto r = new RoomPopup();
        if (r->initRoom(pageLevel, std::move(pageLevelName))) { r->autorelease(); return r; }
        delete r;
        return nullptr;
    }
};

// Room list: create a room for this level, join by code, or join one from the list.
class OnlinePopup : public Popup {
protected:
    int m_level = 0;
    std::string m_levelName;
    CCNode* m_body = nullptr;
    TextInput* m_code = nullptr;
    std::string m_sig;
    std::vector<std::string> m_rowCodes;

    bool initOnline(int level, std::string levelName) {
        if (!Popup::init(420.f, 290.f)) return false;
        m_level = level;
        m_levelName = std::move(levelName);
        this->setTitle("Online Co-op");
        auto size = m_mainLayer->getContentSize();
        ensureNet();
        g_ses.browse();
        flushNet();

        auto menu = CCMenu::create();
        menu->setPosition(CCPoint(0, 0));
        m_mainLayer->addChild(menu);
        auto create = textButton("Create Room", this, menu_selector(OnlinePopup::onCreate), "GJ_button_01.png", 0.6f);
        create->setPosition(CCPoint(95.f, size.height - 62.f));
        menu->addChild(create);
        m_code = TextInput::create(100.f, "Code", "bigFont.fnt");
        m_code->setMaxCharCount(5);
        m_code->setFilter("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789");
        m_code->setPosition(CCPoint(size.width - 150.f, size.height - 62.f));
        m_mainLayer->addChild(m_code);
        auto join = textButton("Join", this, menu_selector(OnlinePopup::onJoinCode), "GJ_button_02.png", 0.6f);
        join->setPosition(CCPoint(size.width - 60.f, size.height - 62.f));
        menu->addChild(join);

        m_body = CCNode::create();
        m_mainLayer->addChild(m_body);
        this->schedule(schedule_selector(OnlinePopup::onTick), 0.2f);
        rebuild();
        return true;
    }

    std::string signature() {
        std::string sig = g_net ? g_net->status() : "";
        for (auto const& [c, r] : g_ses.rooms) sig += fmt::format("|{},{},{},{},{}", c, r.level, r.players, r.started, r.mode);
        return sig;
    }

    void onTick(float) {
        if (g_ses.inRoom()) { // created or joined: show the room
            int lvl = m_level;
            std::string name = m_levelName;
            Popup::onClose(nullptr);
            if (auto r = RoomPopup::create(lvl, name)) r->show();
            return;
        }
        if (signature() != m_sig) rebuild();
    }

    void rebuild() {
        m_sig = signature();
        m_body->removeAllChildren();
        m_rowCodes.clear();
        auto size = m_mainLayer->getContentSize();
        float cx = size.width / 2.f;
        bool connected = g_net && g_net->state() == coopnet::NetState::Connected;
        auto st = smallLabel(connected ? fmt::format("Online. Rooms right now: {}", g_ses.rooms.size()) : (g_net ? g_net->status() : "Offline"), 0.5f);
        st->setPosition(CCPoint(cx, size.height - 92.f));
        if (!connected) st->setColor(ccColor3B{255, 200, 90});
        m_body->addChild(st);

        // this level's rooms first
        std::vector<coopnet::RoomInfo> list;
        for (auto const& [c, r] : g_ses.rooms) list.push_back(r);
        std::stable_sort(list.begin(), list.end(), [&](auto const& a, auto const& b) { return (a.level == m_level) > (b.level == m_level); });

        auto menu = CCMenu::create();
        menu->setPosition(CCPoint(0, 0));
        m_body->addChild(menu);
        float y = size.height - 118.f;
        if (list.empty()) {
            auto e = smallLabel("No rooms yet. Create one, or ask a friend for their code.", 0.55f);
            e->setPosition(CCPoint(cx, y - 20.f));
            m_body->addChild(e);
        }
        for (size_t i = 0; i < list.size() && i < 6; i++) {
            auto const& r = list[i];
            auto l = smallLabel(fmt::format("{}  -  {}'s room  -  {} player{}{}", r.levelName, r.hostName, r.players, r.players == 1 ? "" : "s",
                                            r.started ? "  (playing)" : ""), 0.55f);
            l->setAnchorPoint(CCPoint(0.f, 0.5f));
            l->setPosition(CCPoint(22.f, y));
            if (l->getScaledContentSize().width > 300.f) l->setScale(l->getScale() * 300.f / l->getScaledContentSize().width);
            m_body->addChild(l);
            if (r.level == m_level) {
                auto b = textButton("Join", this, menu_selector(OnlinePopup::onJoinRow), "GJ_button_02.png", 0.45f);
                b->setTag((int)m_rowCodes.size());
                b->setPosition(CCPoint(size.width - 45.f, y));
                menu->addChild(b);
                m_rowCodes.push_back(r.code);
            } else {
                auto o = smallLabel(fmt::format("ID {}", r.level), 0.45f, "goldFont.fnt");
                o->setPosition(CCPoint(size.width - 45.f, y));
                m_body->addChild(o);
            }
            y -= 26.f;
        }
        auto tip = smallLabel("Everyone opens the same level, then joins the room.", 0.45f);
        tip->setPosition(CCPoint(cx, 22.f));
        tip->setOpacity(160);
        m_body->addChild(tip);
    }

    void onCreate(CCObject*) {
        int mode = (int)std::clamp<int64_t>(Mod::get()->getSavedValue<int64_t>("last-mode", 0), 0, kModeCount - 1);
        g_ses.createRoom(m_level, m_levelName, mode, netNow());
        flushNet();
    }
    void doJoin(std::string code) {
        for (auto& ch : code) ch = (char)std::toupper((unsigned char)ch);
        if (code.size() != 5) { FLAlertLayer::create("Join", "Room codes are 5 letters/numbers.", "OK")->show(); return; }
        auto it = g_ses.rooms.find(code);
        if (it != g_ses.rooms.end() && it->second.level != m_level) {
            FLAlertLayer::create("Different level", fmt::format("That room plays \"{}\" (ID {}). Open that level first.", it->second.levelName, it->second.level), "OK")->show();
            return;
        }
        g_ses.joinRoom(code, netNow());
        flushNet();
    }
    void onJoinCode(CCObject*) { doJoin(m_code->getString()); }
    void onJoinRow(CCObject* s) {
        int i = s->getTag();
        if (i >= 0 && i < (int)m_rowCodes.size()) doJoin(m_rowCodes[i]);
    }

public:
    static OnlinePopup* create(int level, std::string levelName) {
        auto r = new OnlinePopup();
        if (r->initOnline(level, std::move(levelName))) { r->autorelease(); return r; }
        delete r;
        return nullptr;
    }
    void onClose(CCObject* s) override {
        if (!g_ses.inRoom()) { g_ses.stopBrowsing(); flushNet(); }
        Popup::onClose(s);
    }
};

// Local or Online?
class ChoicePopup : public Popup {
protected:
    std::function<void()> m_local, m_online, m_bot;
    bool initChoice(std::function<void()> local, std::function<void()> online, std::function<void()> bot) {
        if (!Popup::init(360.f, 170.f)) return false;
        m_local = std::move(local);
        m_online = std::move(online);
        m_bot = std::move(bot);
        this->setTitle("Co-op");
        auto size = m_mainLayer->getContentSize();
        auto menu = CCMenu::create();
        menu->setPosition(CCPoint(0, 0));
        float cx = size.width / 2.f, y = size.height / 2.f;
        auto l = textButton("Local", this, menu_selector(ChoicePopup::onLocal), "GJ_button_01.png", 0.7f);
        l->setPosition(CCPoint(cx - 110.f, y));
        auto o = textButton("Online", this, menu_selector(ChoicePopup::onOnline), "GJ_button_02.png", 0.7f);
        o->setPosition(CCPoint(cx, y));
        auto b2 = textButton("Bot", this, menu_selector(ChoicePopup::onBot), "GJ_button_03.png", 0.7f);
        b2->setPosition(CCPoint(cx + 110.f, y));
        menu->addChild(l);
        menu->addChild(o);
        menu->addChild(b2);
        m_mainLayer->addChild(menu);
        char const* subs[3] = {"Same computer", "Rooms with friends", "Bot plays the mouse\n(Classic)"};
        for (int i = 0; i < 3; i++) {
            auto t = smallLabel(subs[i], 0.45f);
            t->setAlignment(kCCTextAlignmentCenter);
            t->setPosition(CCPoint(cx + (i - 1) * 110.f, y - 32.f));
            m_mainLayer->addChild(t);
        }
        return true;
    }
    void onLocal(CCObject*) { auto f = m_local; Ref<ChoicePopup> self = this; Popup::onClose(nullptr); if (f) f(); }
    void onOnline(CCObject*) { auto f = m_online; Ref<ChoicePopup> self = this; Popup::onClose(nullptr); if (f) f(); }
    void onBot(CCObject*) { auto f = m_bot; Ref<ChoicePopup> self = this; Popup::onClose(nullptr); if (f) f(); }

public:
    static ChoicePopup* create(std::function<void()> local, std::function<void()> online, std::function<void()> bot) {
        auto r = new ChoicePopup();
        if (r->initChoice(std::move(local), std::move(online), std::move(bot))) { r->autorelease(); return r; }
        delete r;
        return nullptr;
    }
};

static CCMenuItemSpriteExtra* makeCoopButton(CCObject* target, SEL_MenuHandler sel) {
    auto spr = ButtonSprite::create("Co-op", "goldFont.fnt", "GJ_button_02.png", 0.75f);
    auto btn = CCMenuItemSpriteExtra::create(spr, target, sel);
    btn->setID("coop-button"_spr);
    return btn;
}

class $modify(CoopLevelInfo, LevelInfoLayer) {
    bool init(GJGameLevel* level, bool challenge) {
        if (!LevelInfoLayer::init(level, challenge)) return false;
        auto win = CCDirector::get()->getWinSize();
        CCPoint pos(win.width / 2.f + 95.f, win.height / 2.f + 51.f);
        if (m_playBtnMenu && m_playBtnMenu->getChildrenCount() > 0) {
            if (auto play = static_cast<CCNode*>(m_playBtnMenu->getChildren()->objectAtIndex(0)))
                pos = m_playBtnMenu->convertToWorldSpace(play->getPosition()) + CCPoint(95.f, 0.f);
        }
        auto menu = CCMenu::create();
        menu->setID("coop-menu"_spr);
        menu->addChild(makeCoopButton(this, menu_selector(CoopLevelInfo::onCoop)));
        menu->setPosition(pos);
        this->addChild(menu, 50);
        return true;
    }
    void onCoop(CCObject* sender) {
        Ref<CoopLevelInfo> self = this;
        Ref<CCObject> s = sender;
        int levelID = m_level ? m_level->m_levelID.value() : 0;
        std::string levelName = m_level ? std::string(m_level->m_levelName) : "";
        if (g_ses.inRoom()) { // already in a room: straight back to it
            if (auto r = RoomPopup::create(levelID, levelName)) r->show();
            return;
        }
        auto local = [self, s] {
            if (auto p = CoopPopup::create([self, s](int mode) {
                    g_nextMode = mode;
                    g_nextOnline = false;
                    g_nextBot = false;
                    g_coopPress = true;
                    self->onPlay(s);
                    g_coopPress = false;
                })) p->show();
        };
        auto online = [levelID, levelName] {
            if (levelID <= 0) { FLAlertLayer::create("Online Co-op", "Online needs an uploaded level so everyone has it.", "OK")->show(); return; }
            if (auto p = OnlinePopup::create(levelID, levelName)) p->show();
        };
        auto bot = [self, s] { // the cursor bot plays player 2 (Classic)
            g_nextMode = 0; // Classic
            g_nextOnline = false;
            g_nextBot = true;
            g_coopPress = true;
            self->onPlay(s);
            g_coopPress = false;
        };
        if (auto c = ChoicePopup::create(local, online, bot)) c->show();
    }
    void onPlay(CCObject* sender) {
        // a normal Play press never starts co-op, even after an earlier co-op press
        if (!g_coopPress) { g_nextMode = -1; g_nextOnline = false; g_nextBot = false; }
        LevelInfoLayer::onPlay(sender);
    }
};

class $modify(CoopEditLevel, EditLevelLayer) {
    bool init(GJGameLevel* level) {
        if (!EditLevelLayer::init(level)) return false;
        auto win = CCDirector::get()->getWinSize();
        auto menu = CCMenu::create();
        menu->setID("coop-menu"_spr);
        menu->addChild(makeCoopButton(this, menu_selector(CoopEditLevel::onCoop)));
        menu->setPosition(CCPoint(62.f, win.height / 2.f - 62.f));
        this->addChild(menu, 50);
        return true;
    }
    void onCoop(CCObject* sender) {
        Ref<CoopEditLevel> self = this;
        Ref<CCObject> s = sender;
        if (auto p = CoopPopup::create([self, s](int mode) {
                g_nextMode = mode;
                g_coopPress = true;
                self->onPlay(s);
                g_coopPress = false;
            })) p->show();
    }
    void onPlay(CCObject* sender) {
        if (!g_coopPress) g_nextMode = -1;
        EditLevelLayer::onPlay(sender);
    }
};
