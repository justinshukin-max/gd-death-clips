// Mouse Co-op
// Press Co-op on a level page and pick a mode. The level opens like normal.
// Player 1 plays with the keyboard; player 2 is the mouse (a dot). If the dot
// touches an obstacle, both players die.

#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/modify/EditLevelLayer.hpp>
#include <Geode/modify/UILayer.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/binding/TeleportPortalObject.hpp>
#include "projection.hpp"

#include <algorithm>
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
static bool isLive(GameObject* o) {
    if (!o) return false;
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
    };

    static constexpr float kBucket = 150.f;

    ModeDef const& def() { return kModes[std::clamp(m_fields->mode, 0, kModeCount - 1)]; }
    float graceTime() { return (float)setting<int64_t>("grace-ms") / 1000.f; }

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        int mode = g_nextMode;
        g_nextMode = -1;
        g_coopActive = mode >= 0 && mode < kModeCount;
        if (!PlayLayer::init(level, dontCreateObjects)) return false;
        if (!g_coopActive) return true;

        auto f = m_fields.self();
        f->mode = mode;
        auto const& d = def();
        auto win = CCDirector::get()->getWinSize();

        f->probe = CoopProbe::create();
        f->probe->setID("coop-probe"_spr);
        m_objectLayer->addChild(f->probe, 9999);
        f->dot = CoopDotOverlay::create();
        f->dot->setID("coop-dot"_spr);
        this->addChild(f->dot, 1001);
        g_mirrorMode = def().mirror;
        g_overlayPaused = true;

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

        if (d.flashlight) {
            f->light = CCDrawNode::create();
            float rad = (float)setting<int64_t>("light-radius");
            f->light->drawDot(CCPoint(0, 0), rad, ccColor4F{1.f, 1.f, 1.f, 1.f});
            f->dark = CCClippingNode::create(f->light);
            f->dark->setInverted(true);
            f->dark->setID("coop-flashlight"_spr);
            f->dark->addChild(CCLayerColor::create(ccColor4B{0, 0, 0, 250}, win.width, win.height));
            this->addChild(f->dark, 900);
        }

        f->label = CCLabelBMFont::create(fmt::format("Co-op: {}", d.name).c_str(), "goldFont.fnt");
        f->label->setScale(0.45f);
        f->label->setOpacity(170);
        f->label->setPosition(CCPoint(win.width / 2.f, win.height - 12.f));
        f->label->setID("coop-label"_spr);
        this->addChild(f->label, 1000);

        f->grace = graceTime();
        f->warpPending = true;
        f->warpUntilDraw = (f->probe ? f->probe->draws : 0) + 2;
        return true;
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        auto f = m_fields.self();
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
        g_coopActive = false;
        PlayLayer::onQuit();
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
        this->destroyPlayer(m_player1, hit);
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto f = m_fields.self();
        if (f->mode < 0 || !f->dot || !m_player1 || !m_player1->getParent()) return;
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
            if (f->probe && f->probe->draws >= f->warpUntilDraw && f->probe->proj.valid) {
                f->warpPending = false;
                f->grace = graceTime(); // the safe time starts once the mouse is in place
            }
            f->resumeSnap = false;
            f->stillAnchor = f->dotScreen;
            f->stillTime = 0.f;
        } else if (placed) {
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
                f->grace = std::max(f->grace, 0.25f);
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
        if (g_coopActive && PlayLayer::get() && setting<bool>("block-clicks")) return false;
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
        if (auto p = CoopPopup::create([self, s](int mode) {
                g_nextMode = mode;
                g_coopPress = true;
                self->onPlay(s);
                g_coopPress = false;
            })) p->show();
    }
    void onPlay(CCObject* sender) {
        // a normal Play press never starts co-op, even after an earlier co-op press
        if (!g_coopPress) g_nextMode = -1;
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
