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

#include <algorithm>
#include <cmath>
#include <functional>
#include <unordered_map>
#include <vector>

using namespace geode::prelude;

template <class T> static T setting(char const* k) { return Mod::get()->getSettingValue<T>(k); }

enum CoopMode { Classic = 0, SpikesOnly = 1, Tether = 2, Chase = 3, ModeCount = 4 };

static char const* modeName(int m) {
    switch (m) {
        case Classic: return "Classic";
        case SpikesOnly: return "Spikes Only";
        case Tether: return "Tether";
        case Chase: return "Chase";
    }
    return "?";
}

static int g_nextMode = -1;      // set by the Co-op button, read once by PlayLayer::init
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
            CCPoint axis{-e.y, e.x};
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

// Which object types count as obstacles in each mode
static bool isObstacleType(GameObjectType t, int mode) {
    switch (t) {
        case GameObjectType::Hazard:
        case GameObjectType::AnimatedHazard:
            return true;
        case GameObjectType::Solid:
        case GameObjectType::Slope:
        case GameObjectType::Breakable:
            return mode == Classic || mode == Tether;
        default:
            return false;
    }
}

// Is the object currently able to hurt (not toggled off, not broken, not passable)?
static bool isLive(GameObject* o) {
    if (!o) return false;
    if (o->m_isDisabled || o->m_isGroupDisabled) return false;
    if (o->m_isNoTouch) return false;
    if (o->m_objectType == GameObjectType::Solid && o->m_isPassable) return false;
    return true;
}

// Does the dot (axis-aligned square around p with half-size h) touch the object?
static bool dotHits(GameObject* o, CCPoint p, float h) {
    CCRect const& r = o->getObjectRect();
    if (r.size.width <= 0.f && r.size.height <= 0.f && o->m_objectRadius <= 0.f) return false;

    CCPoint dot[4] = {{p.x - h, p.y - h}, {p.x + h, p.y - h}, {p.x + h, p.y + h}, {p.x - h, p.y + h}};
    float rot = o->getObjectRotation();
    auto type = o->m_objectType;

    // Saws and other round hazards
    if (o->m_objectRadius > 0.f && type != GameObjectType::Solid && type != GameObjectType::Slope) {
        float rad = std::min(r.size.width, r.size.height) / 2.f;
        if (rad <= 0.f) rad = o->m_objectRadius * std::max(std::fabs(o->m_scaleX), std::fabs(o->m_scaleY));
        CCPoint c{r.getMidX(), r.getMidY()};
        float cx = std::clamp(c.x, p.x - h, p.x + h);
        float cy = std::clamp(c.y, p.y - h, p.y + h);
        float dx = c.x - cx, dy = c.y - cy;
        return dx * dx + dy * dy <= rad * rad;
    }

    // Rotated at an odd angle: use the game's own rotated hitbox
    if (!isRightAngle(rot)) {
        if (auto obb = o->getOrientedBox()) {
            CCPoint box[4] = {obb->m_corners[0], obb->m_corners[1], obb->m_corners[2], obb->m_corners[3]};
            return satOverlap(dot, 4, box, 4);
        }
    }

    // quick box test first
    if (p.x + h < r.getMinX() || p.x - h > r.getMaxX() || p.y + h < r.getMinY() || p.y - h > r.getMaxY())
        return false;

    if (type == GameObjectType::Slope) {
        // A slope fills half its box. Unflipped and unrotated, the solid
        // corner is the bottom-right one; apply the object's flips and rotation.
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
            tri[n++] = CCPoint(mx + k[0] * hw, my + k[1] * hh);
        }
        return satOverlap(dot, 4, tri, 3);
    }

    return true; // boxes overlap
}

// ---------- the co-op run ----------

class $modify(CoopPlayLayer, PlayLayer) {
    struct Fields {
        int mode = -1;
        CCDrawNode* dot = nullptr;
        CCDrawNode* ring = nullptr;
        CCLabelBMFont* label = nullptr;
        std::vector<GameObject*> obstacles;
        unsigned int lastCount = 0xFFFFFFFF;
        std::unordered_map<int, std::vector<GameObject*>> buckets;
        float bucketTimer = 0.f;
        float grace = 0.f;
        bool warpPending = true;
        bool dotDead = false;
        float drawnSize = -1.f;
        bool drawnDead = false;
        bool drawnSafe = false;
    };

    static constexpr float kBucket = 150.f;

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        int mode = g_nextMode;
        g_nextMode = -1;
        g_coopActive = mode >= 0;
        if (!PlayLayer::init(level, dontCreateObjects)) return false;
        if (mode < 0) return true;

        auto f = m_fields.self();
        f->mode = mode;

        f->dot = CCDrawNode::create();
        f->dot->setID("coop-dot"_spr);
        m_objectLayer->addChild(f->dot, 9999);

        if (mode == Tether) {
            f->ring = CCDrawNode::create();
            f->ring->setID("coop-tether"_spr);
            m_objectLayer->addChild(f->ring, 9998);
            float rad = (float)setting<int64_t>("tether-blocks") * 30.f;
            f->ring->drawCircle({0, 0}, rad, {0.f, 0.f, 0.f, 0.f}, 1.5f, {0.35f, 0.75f, 1.f, 0.45f}, 64);
        }

        auto win = CCDirector::get()->getWinSize();
        f->label = CCLabelBMFont::create(fmt::format("Co-op: {}", modeName(mode)).c_str(), "goldFont.fnt");
        f->label->setScale(0.45f);
        f->label->setOpacity(170);
        f->label->setPosition({win.width / 2.f, win.height - 12.f});
        f->label->setID("coop-label"_spr);
        this->addChild(f->label, 1000);

        f->grace = (float)setting<int64_t>("grace-ms") / 1000.f;
        f->warpPending = true;
        return true;
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        auto f = m_fields.self();
        if (f->mode < 0) return;
        f->grace = (float)setting<int64_t>("grace-ms") / 1000.f;
        f->warpPending = true;
        f->dotDead = false;
        f->bucketTimer = 0.f;
    }

    void onQuit() {
        g_coopActive = false;
        PlayLayer::onQuit();
    }

    CCPoint playerPosInObjectLayer() {
        auto p = m_player1;
        if (!p || !p->getParent()) return {0, 0};
        return m_objectLayer->convertToNodeSpace(p->getParent()->convertToWorldSpace(p->getPosition()));
    }

    void refreshObstacles() {
        auto f = m_fields.self();
        if (!m_objects) return;
        unsigned int count = m_objects->count();
        if (count != f->lastCount) {
            f->lastCount = count;
            f->obstacles.clear();
            for (unsigned int i = 0; i < count; i++) {
                auto o = static_cast<GameObject*>(m_objects->objectAtIndex(i));
                if (o && isObstacleType(o->m_objectType, f->mode)) f->obstacles.push_back(o);
            }
            f->bucketTimer = 0.f;
        }
        // rebucket often so moving objects (move triggers) are found where they are now
        if (f->bucketTimer > 0.f) return;
        f->bucketTimer = 0.06f;
        f->buckets.clear();
        for (auto o : f->obstacles) {
            if (!isLive(o)) continue;
            CCRect const& r = o->getObjectRect();
            float minX = r.getMinX(), maxX = r.getMaxX();
            if (!isRightAngle(o->getObjectRotation())) { float mid = r.getMidX(), w = std::max(r.size.width, r.size.height); minX = mid - w; maxX = mid + w; }
            int b0 = (int)std::floor(minX / kBucket), b1 = (int)std::floor(maxX / kBucket);
            if (b1 - b0 > 60) b1 = b0 + 60;
            for (int b = b0; b <= b1; b++) f->buckets[b].push_back(o);
        }
    }

    GameObject* findHit(CCPoint p, float h) {
        auto f = m_fields.self();
        int b0 = (int)std::floor((p.x - h) / kBucket) - 2, b1 = (int)std::floor((p.x + h) / kBucket) + 2;
        for (int b = b0; b <= b1; b++) {
            auto it = f->buckets.find(b);
            if (it == f->buckets.end()) continue;
            for (auto o : it->second) {
                if (!isLive(o)) continue;
                if (dotHits(o, p, h)) return o;
            }
        }
        return nullptr;
    }

    void redrawDot(float size, bool dead, bool safe) {
        auto f = m_fields.self();
        f->dot->clear();
        float h = size / 2.f;
        ccColor4F fill = dead ? ccColor4F{1.f, 0.2f, 0.2f, 0.9f} : ccColor4F{0.2f, 0.6f, 1.f, safe ? 0.45f : 0.9f};
        ccColor4F edge = {1.f, 1.f, 1.f, safe ? 0.5f : 1.f};
        f->dot->drawCircle({0, 0}, std::max(h, 4.f), fill, 1.5f, edge, 24);
        if (setting<bool>("show-hitbox")) {
            CCPoint sq[4] = {{-h, -h}, {h, -h}, {h, h}, {-h, h}};
            f->dot->drawPolygon(sq, 4, {0, 0, 0, 0}, 0.75f, {0.f, 1.f, 0.4f, 0.9f});
        }
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto f = m_fields.self();
        if (f->mode < 0 || !f->dot || !m_player1) return;

        f->bucketTimer -= dt;
        if (f->grace > 0.f) f->grace -= dt;

        CCPoint playerPos = playerPosInObjectLayer();
        CCPoint dotPos;
        if (f->warpPending) {
            // put the mouse right on player 1
            auto world = m_player1->getParent()->convertToWorldSpace(m_player1->getPosition());
            geode::cocos::setMousePos(world);
            dotPos = playerPos;
            f->warpPending = false;
        } else {
            dotPos = m_objectLayer->convertToNodeSpace(geode::cocos::getMousePos());
        }
        f->dot->setPosition(dotPos);
        if (f->ring) f->ring->setPosition(playerPos);

        float size = (float)setting<int64_t>("dot-size");
        bool safe = f->grace > 0.f;
        if (size != f->drawnSize || f->dotDead != f->drawnDead || safe != f->drawnSafe) {
            redrawDot(size, f->dotDead, safe);
            f->drawnSize = size;
            f->drawnDead = f->dotDead;
            f->drawnSafe = safe;
        }

        if (m_player1->m_isDead || m_hasCompletedLevel || f->dotDead) return;
        refreshObstacles();
        if (safe) return;

        GameObject* hit = findHit(dotPos, size / 2.f);
        bool kill = hit != nullptr;
        if (!kill && f->mode == Tether) {
            float rad = (float)setting<int64_t>("tether-blocks") * 30.f;
            kill = ccpDistance(dotPos, playerPos) > rad;
        }
        if (!kill && f->mode == Chase) {
            kill = dotPos.x < playerPos.x;
        }
        if (kill) {
            f->dotDead = true;
            redrawDot(size, true, false);
            f->drawnDead = true;
            this->destroyPlayer(m_player1, hit);
        }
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

    bool initCoop(std::function<void(int)> onPick) {
        if (!Popup::init(380.f, 250.f)) return false;
        m_onPick = std::move(onPick);
        this->setTitle("Co-op Play");
        auto size = m_mainLayer->getContentSize();

        auto hint = CCLabelBMFont::create("Player 1: keyboard.  Player 2: mouse.", "chatFont.fnt");
        hint->setScale(0.6f);
        hint->setPosition({size.width / 2.f, size.height - 48.f});
        m_mainLayer->addChild(hint);

        char const* desc[ModeCount] = {
            "Spikes, saws, monsters, blocks\nand slopes all kill both players.",
            "Only spikes, saws and monsters\nkill. Blocks are safe.",
            "Classic, and the mouse has to\nstay close to player 1.",
            "Spikes Only, and the mouse has\nto stay ahead of player 1.",
        };
        auto menu = CCMenu::create();
        menu->setPosition({0, 0});
        for (int m = 0; m < ModeCount; m++) {
            float y = size.height - 85.f - m * 40.f;
            auto spr = ButtonSprite::create(modeName(m), 110, true, "goldFont.fnt", m == Classic ? "GJ_button_01.png" : "GJ_button_02.png", 30.f, 0.6f);
            auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(CoopPopup::onMode));
            btn->setTag(m);
            btn->setPosition({85.f, y});
            menu->addChild(btn);
            auto lbl = CCLabelBMFont::create(desc[m], "chatFont.fnt");
            lbl->setScale(0.55f);
            lbl->setAnchorPoint({0.f, 0.5f});
            lbl->setPosition({155.f, y});
            m_mainLayer->addChild(lbl);
        }
        m_mainLayer->addChild(menu);
        return true;
    }

    void onMode(CCObject* sender) {
        int mode = sender->getTag();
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
        CCPoint pos{win.width / 2.f + 95.f, win.height / 2.f + 51.f};
        if (m_playBtnMenu && m_playBtnMenu->getChildrenCount() > 0) {
            if (auto play = static_cast<CCNode*>(m_playBtnMenu->getChildren()->objectAtIndex(0)))
                pos = m_playBtnMenu->convertToWorldSpace(play->getPosition()) + CCPoint{95.f, 0.f};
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
        menu->setPosition({62.f, win.height / 2.f - 62.f});
        this->addChild(menu, 50);
        return true;
    }
    void onPlay(CCObject* sender) {
        if (!g_coopPress) g_nextMode = -1;
        EditLevelLayer::onPlay(sender);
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
};
