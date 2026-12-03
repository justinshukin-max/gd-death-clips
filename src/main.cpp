// AutoSolver
// Press AutoSolve on a level page: GD opens the level the normal way, AutoSolver
// hides it behind a full-screen solver screen and drives it with GD's own physics.
// The solver logic lives in solver.inl and the exporters in export.inl so the
// exact same code is unit-tested in tests/ (fake level, ASan/UBSan, fuzzing).

#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/modify/EditLevelLayer.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/utils/file.hpp>

#include <gdr/gdr.hpp>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace geode::prelude;


template <class T> static T setting(char const* k) { return Mod::get()->getSettingValue<T>(k); }

static GJGameLevel* g_level = nullptr;
static std::vector<Hook*> g_pausedHooks;
static float g_savedMusic = -1.f, g_savedSfx = -1.f;

struct SafeExtra {
    std::unordered_map<int, int> items;
    std::unordered_set<int> timers;
    double timePlayed = 0;
};
#include "solver.inl"
static void captureExtra(SafeExtra& e) {
    if (!g_pl) return;
    if (g_pl->m_effectManager) {
        e.items = g_pl->m_effectManager->m_persistentItemCountMap;
        e.timers = g_pl->m_effectManager->m_persistentTimerItemSet;
    }
    e.timePlayed = g_pl->m_timePlayed;
}
static void restoreExtra(SafeExtra const& e) {
    if (!g_pl) return;
    if (g_pl->m_effectManager) {
        g_pl->m_effectManager->m_persistentItemCountMap = e.items;
        g_pl->m_effectManager->m_persistentTimerItemSet = e.timers;
    }
    g_pl->m_timePlayed = e.timePlayed;
}

static void solverMute(bool on) {
    auto fm = FMODAudioEngine::sharedEngine();
    if (on) {
        if (g_savedMusic < 0) { g_savedMusic = fm->getBackgroundMusicVolume(); g_savedSfx = fm->getEffectsVolume(); }
        fm->setBackgroundMusicVolume(0.f);
        fm->setEffectsVolume(0.f);
    } else if (g_savedMusic >= 0) {
        fm->setBackgroundMusicVolume(g_savedMusic);
        fm->setEffectsVolume(g_savedSfx);
        g_savedMusic = g_savedSfx = -1.f;
    }
}
static void mute(bool on) { solverMute(on); }

// Other mods' gameplay hooks would also run inside the hidden level (and some
// of them assume the level is on screen). Pause them while solving.
static bool isGameplayHook(std::string_view name) {
    static constexpr std::string_view prefixes[] = {
        "PlayLayer::", "GJBaseGameLayer::", "PlayerObject::", "GameObject::", "EffectGameObject::",
        "EnhancedGameObject::", "RingObject::", "TeleportPortalObject::", "CheckpointObject::",
        "GJEffectManager::", "UILayer::", "HardStreak::", "StartPosObject::", "CCCircleWave::",
        "ShaderLayer::", "GJGameState::", "SmartGameObject::", "AnimatedGameObject::",
    };
    for (auto p : prefixes) if (name.starts_with(p)) return true;
    return false;
}

static void pauseOtherMods() {
    for (auto mod : Loader::get()->getAllMods()) {
        // never pause Geode itself or Node IDs (other mods rely on its node IDs)
        if (mod == Mod::get() || mod->getID() == "geode.loader" || mod->getID() == "geode.node-ids" || !mod->isLoaded()) continue;
        for (auto hook : mod->getHooks()) {
            if (hook->isEnabled() && isGameplayHook(hook->getDisplayName()) && hook->disable().isOk())
                g_pausedHooks.push_back(hook);
        }
    }
    log::info("AutoSolver paused {} gameplay hooks from other mods", g_pausedHooks.size());
}

static void resumeOtherMods() {
    for (auto hook : g_pausedHooks) (void)hook->enable();
    g_pausedHooks.clear();
}

// ---------------------------------------------------------------------------
// Level lifecycle: GD opens the level normally (its only reliable code path),
// AutoSolver hides it behind a full-screen solver screen and drives it.
// ---------------------------------------------------------------------------
static bool g_pending = false;            // AutoSolve pressed, waiting for the level to start
static void* g_exitingLayer = nullptr;    // compared only (never dereferenced): a solved level that is closing

// Stats snapshot (backup: attempts/jumps are also blocked at the source)
struct StatSnap {
    bool valid = false;
    int statJumps = 0, statAttempts = 0;
    geode::SeedValueRSV attempts, jumps, clicks, attemptTime;
};
static StatSnap g_snap;
static Ref<GJGameLevel> g_levelRef = nullptr;

static void snapshotStats(GJGameLevel* lvl) {
    auto gsm = GameStatsManager::sharedState();
    g_snap.statJumps = gsm->getStat("1");
    g_snap.statAttempts = gsm->getStat("2");
    g_snap.attempts = lvl->m_attempts; g_snap.jumps = lvl->m_jumps;
    g_snap.clicks = lvl->m_clicks; g_snap.attemptTime = lvl->m_attemptTime;
    g_snap.valid = true;
}
static void restoreStats() {
    if (!g_snap.valid || !g_level) return;
    auto gsm = GameStatsManager::sharedState();
    gsm->setStat("1", g_snap.statJumps);
    gsm->setStat("2", g_snap.statAttempts);
    g_level->m_attempts = g_snap.attempts; g_level->m_jumps = g_snap.jumps;
    g_level->m_clicks = g_snap.clicks; g_level->m_attemptTime = g_snap.attemptTime;
    g_snap.valid = false;
}

// Undo everything prepareSolve() did if the level never actually started
static void cancelPending() {
    if (!g_pending) return;
    g_pending = false;
    g_snap.valid = false;
    resumeOtherMods();
}

// If Play doesn't lead to the level starting (song download prompt, etc.),
// don't stay armed forever.
class PendingTimer : public CCObject {
public:
    static PendingTimer* get() { static PendingTimer t; return &t; }
    void start() {
        auto sch = CCDirector::get()->getScheduler();
        sch->unscheduleSelector(schedule_selector(PendingTimer::expire), this);
        sch->scheduleSelector(schedule_selector(PendingTimer::expire), this, 180.f, 0, 180.f, false);
    }
    void stop() { CCDirector::get()->getScheduler()->unscheduleSelector(schedule_selector(PendingTimer::expire), this); }
    void expire(float) { stop(); cancelPending(); }
};

static void beginSolving() {
    if (g_pl->m_isPlatformer) { finish(Phase::Failed, "Platformer levels aren't supported."); return; }
    g_sims = 0; g_bestTick = 0; g_bestPercent = 0;
    g_useSafe = setting<bool>("safe-points");
    g_ctx.clear(); g_T.clear(); g_stack.clear(); g_failed.clear();
    for (auto& m : g_offsetWins) m.clear();
    g_testing = g_verifying = false;
    g_stallBatches = 0; g_lastTick = -1; g_exactReason.clear();
    g_windowStart = now(); g_simsWindow = 0;
    g_phase = Phase::Solving;
    if (g_useSafe && !g_pl->m_isPracticeMode) g_pl->togglePracticeMode(true);   // GD's own switch, once
    startSim({}, 0, true);
}

// Runs when the solved level is being left, however that happens
// (solver screen closed, a keybind, another mod calling onQuit...).
static void detachFromLevel(PlayLayer* pl) {
    g_phase = Phase::Idle;
    g_job.active = false;
    clearAllSafe();   // delete our checkpoints newest-first through GD (like pressing X)
    if (pl->m_isPracticeMode) pl->togglePracticeMode(false);
    g_exitingLayer = pl;   // keep it frozen and harmless while GD transitions out
    g_pl = nullptr;
}

static void endSolve() {
    if (g_pl) g_pl->onQuit();   // our onQuit hook detaches and restores everything
}

class SolverPopup;
static void showSolverPopup(CCNode* scene);
// ---------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------
static bool isOurLayer(void* layer) {
    return layer && ((g_pl && static_cast<void*>(g_pl) == layer) || layer == g_exitingLayer);
}

class $modify(ASBaseLayer, GJBaseGameLayer) {
    // any new level or editor layer: if it happens to reuse the address of the
    // solved level that was closing, it is not that level
    bool init() {
        if (static_cast<void*>(static_cast<PlayLayer*>(static_cast<GJBaseGameLayer*>(this))) == g_exitingLayer ||
            static_cast<void*>(this) == g_exitingLayer)
            g_exitingLayer = nullptr;
        return GJBaseGameLayer::init();
    }
    // The solved level only advances when the solver steps it; while it is
    // closing it doesn't advance at all.
    void update(float dt) {
        void* self = static_cast<PlayLayer*>(static_cast<GJBaseGameLayer*>(this));
        if (self == g_exitingLayer) return;
        if (g_pl && static_cast<GJBaseGameLayer*>(g_pl) == this && !g_stepping) return;
        GJBaseGameLayer::update(dt);
    }
    // ignore real clicks/keys on the solved level
    void handleButton(bool down, int button, bool p1) {
        if (g_pl && static_cast<GJBaseGameLayer*>(g_pl) == this && !g_internalClick) return;
        if (g_exitingLayer && static_cast<void*>(static_cast<PlayLayer*>(static_cast<GJBaseGameLayer*>(this))) == g_exitingLayer) return;
        GJBaseGameLayer::handleButton(down, button, p1);
    }
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        bool sim = g_pl && static_cast<GJBaseGameLayer*>(g_pl) == this && solverActive();
        if (sim) solverTickBegin((int)m_gameState.m_currentProgress);
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        if (sim && !isHalfTick && solverActive()) solverTickEnd((int)m_gameState.m_currentProgress);
    }
};

class $modify(ASPlayer, PlayerObject) {
    // simulated jumps must not add to your profile's jump count
    void incrementJumps() {
        if (g_pl && (this == g_pl->m_player1 || this == g_pl->m_player2)) return;
        PlayerObject::incrementJumps();
    }
};

class $modify(ASPlayLayer, PlayLayer) {
    bool ours() { return isOurLayer(this); }

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        // a new level object may reuse the old address; it's not the closing one
        if (static_cast<void*>(this) == g_exitingLayer) g_exitingLayer = nullptr;
        // a different level started while AutoSolve was waiting: stand down
        if (g_pending && level != g_level) { PendingTimer::get()->stop(); cancelPending(); }
        return PlayLayer::init(level, dontCreateObjects);
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        if (ours()) {
            if (g_pl == this && obj != m_anticheatSpike) solverPlayerDied((int)m_gameState.m_currentProgress);
            return; // never really dies: no death effect, no progress saved
        }
        PlayLayer::destroyPlayer(player, obj);
    }
    void levelComplete() {
        if (ours()) { if (g_pl == this) g_job.won = true; return; } // never awards a completion
        PlayLayer::levelComplete();
    }
    void startMusic() {
        if (ours()) return;
        PlayLayer::startMusic();
    }
    void updateAttempts() { if (!ours()) PlayLayer::updateAttempts(); }
    // GD's own automatic practice checkpoints would desync AutoSolver's checkpoint
    // stack, so inside the solved level only AutoSolver places checkpoints.
    void storeCheckpoint(CheckpointObject* cp) {
        if (ours() && !g_ourStore) return;
        PlayLayer::storeCheckpoint(cp);
    }
    void pauseGame(bool unfocused) { if (!ours()) PlayLayer::pauseGame(unfocused); }

    void startGame() {
        bool solve = g_pending && m_level == g_level;
        if (solve) { g_pending = false; PendingTimer::get()->stop(); g_pl = this; }
        PlayLayer::startGame();
        if (!solve || g_pl != this) return;
        this->setVisible(false);   // never shown: the solver screen covers everything
        mute(true);
        showSolverPopup(this->getParent());   // attach to the level's own scene
        beginSolving();
    }

    void onQuit() {
        if (g_pl == this) {
            detachFromLevel(this);
            PlayLayer::onQuit();
            restoreStats();
            mute(false);
            resumeOtherMods();
            return;
        }
        PlayLayer::onQuit();
    }
};

// ---------------------------------------------------------------------------
// Export
// ---------------------------------------------------------------------------
static std::string levelName() { return g_level ? std::string(g_level->m_levelName) : "Unknown"; }
static int levelID() { return g_level ? g_level->m_levelID.value() : 0; }

#include "export.inl"

static std::string safeName() {
    std::string s;
    for (char c : levelName()) s += std::isalnum((unsigned char)c) ? c : '_';
    return fmt::format("{}_{}", s, levelID());
}

static void exportAs(std::string const& ext) {
    file::FilePickOptions opts;
    opts.defaultPath = Mod::get()->getSaveDir() / (safeName() + "." + ext);
    opts.filters.push_back({ext + " macro", {"*." + ext}});
    async::spawn(file::pick(file::PickMode::SaveFile, opts), [ext](file::PickResult res) {
        if (!res || !res.unwrap()) return;
        auto path = *res.unwrap();
        bool ok = false;
        if (ext == "json") ok = file::writeString(path, exportJson()).isOk();
        else if (ext == "gdr") ok = file::writeBinary(path, exportGdr1()).isOk();
        else if (auto d = exportGdr2()) ok = file::writeBinary(path, *d).isOk();
        Notification::create(ok ? "Macro exported!" : "Export failed", ok ? NotificationIcon::Success : NotificationIcon::Error)->show();
    });
}

// ---------------------------------------------------------------------------
// Progress popup
// ---------------------------------------------------------------------------
class SolverPopup : public Popup {
protected:
    CCLabelBMFont* m_status = nullptr;
    CCLabelBMFont* m_detail = nullptr;
    CCLabelBMFont* m_diag = nullptr;
    CCLayerColor* m_barFill = nullptr;
    CCMenu* m_exportMenu = nullptr;
    float m_barWidth = 300.f;
    bool initSolver() {
        if (!Popup::init(360.f, 220.f)) return false;
        // opaque full-screen backdrop: the level behind is never visible
        auto win = CCDirector::get()->getWinSize();
        auto backdrop = CCLayerColor::create({12, 14, 30, 255}, win.width, win.height);
        this->addChild(backdrop, -100);
        this->setTitle("AutoSolver");
        auto size = m_mainLayer->getContentSize();

        m_status = CCLabelBMFont::create("Solving...", "goldFont.fnt");
        m_status->setScale(0.6f);
        m_status->setPosition({size.width / 2, size.height - 62});
        m_mainLayer->addChild(m_status);

        m_detail = CCLabelBMFont::create("", "chatFont.fnt");
        m_detail->setScale(0.75f);
        m_detail->setAlignment(kCCTextAlignmentCenter);
        m_detail->setPosition({size.width / 2, size.height - 100});
        m_mainLayer->addChild(m_detail);

        m_diag = CCLabelBMFont::create("", "chatFont.fnt");
        m_diag->setScale(0.6f);
        m_diag->setColor({200, 200, 200});
        m_diag->setPosition({size.width / 2, 96});
        m_mainLayer->addChild(m_diag);

        auto barBg = CCLayerColor::create({0, 0, 0, 120}, m_barWidth, 14);
        barBg->setPosition({(size.width - m_barWidth) / 2, 70});
        m_mainLayer->addChild(barBg);
        m_barFill = CCLayerColor::create({80, 255, 120, 255}, 0, 14);
        m_barFill->setPosition(barBg->getPosition());
        m_mainLayer->addChild(m_barFill);

        m_exportMenu = CCMenu::create();
        m_exportMenu->setPosition({size.width / 2, 36});
        m_exportMenu->setVisible(false);
        int i = 0;
        for (auto ext : {"json", "gdr", "gdr2"}) {
            auto spr = ButtonSprite::create(fmt::format(".{}", ext).c_str(), "goldFont.fnt", "GJ_button_01.png", 0.7f);
            auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(SolverPopup::onExport));
            btn->setUserObject(CCString::create(ext));
            btn->setPosition({(i - 1) * 95.f, 0});
            m_exportMenu->addChild(btn);
            ++i;
        }
        m_mainLayer->addChild(m_exportMenu);

        this->scheduleUpdate();
        return true;
    }

    void onExport(CCObject* sender) {
        auto ext = static_cast<CCString*>(static_cast<CCNode*>(sender)->getUserObject())->getCString();
        exportAs(ext);
    }

    void update(float) override {
        double budget = setting<int64_t>("frame-budget") / 1000.0;
        if (g_phase == Phase::Solving && g_pl) stepSolver(budget);

        double t = now();
        if (t - g_windowStart >= 1.0) {
            g_simsPerSec = g_simsWindow / (t - g_windowStart);
            g_simsWindow = 0; g_windowStart = t;
        }
        switch (g_phase) {
            case Phase::Solving:
                m_status->setString(g_verifying ? "Verifying 100% from the start..." : "Solving...");
                m_detail->setString(fmt::format(
                    "Best: {}%   Inputs kept: {}\nSimulations: {} ({:.0f}/sec)\nSafe points: {}   Remembered mistakes: {}{}",
                    g_bestPercent, g_T.size(), g_sims, g_simsPerSec, g_safe.size(), g_failed.size(),
                    g_useSafe ? "" : "\n(exact mode: " + g_exactReason + ")").c_str());
                if (g_pl) m_diag->setString(fmt::format("tick {}  {:.1f}%  x {:.0f}  mode {}",
                    (int)g_pl->m_gameState.m_currentProgress, g_pl->getCurrentPercent(), g_pl->m_player1->getPositionX(),
                    g_pl->m_player1->m_isShip ? "ship" : g_pl->m_player1->m_isBall ? "ball" : g_pl->m_player1->m_isBird ? "ufo" :
                    g_pl->m_player1->m_isDart ? "wave" : g_pl->m_player1->m_isRobot ? "robot" : g_pl->m_player1->m_isSpider ? "spider" :
                    g_pl->m_player1->m_isSwing ? "swing" : "cube").c_str());
                break;
            case Phase::Done:
                m_status->setString("Solved!");
                m_status->setColor({80, 255, 120});
                m_detail->setString((g_message + "\nExport the macro:").c_str());
                m_exportMenu->setVisible(true);
                g_bestPercent = 100;
                break;
            case Phase::Failed:
                m_status->setString("Stopped");
                m_status->setColor({255, 90, 90});
                m_detail->setString(g_message.c_str());
                break;
            default: break;
        }
        m_barFill->setContentSize({m_barWidth * std::clamp(g_bestPercent, 0, 100) / 100.f, 14});
        if (g_phase == Phase::Done || g_phase == Phase::Failed) mute(false);
    }

public:
    static SolverPopup* create() {
        auto ret = new SolverPopup();
        if (ret->initSolver()) { ret->autorelease(); return ret; }
        delete ret;
        return nullptr;
    }

    void onClose(CCObject* sender) override {
        Ref<SolverPopup> self = this;   // stay alive until we're done here
        this->unscheduleUpdate();
        Popup::onClose(sender);
        endSolve();   // leave the level and go back to the level page
    }
};

static void showSolverPopup(CCNode* scene) {
    if (auto p = SolverPopup::create()) {
        if (scene) p->m_scene = scene;   // FLAlertLayer::show() adds itself to m_scene when set
        p->show();
    }
}

// ---------------------------------------------------------------------------
// Level page button
// ---------------------------------------------------------------------------
static bool prepareSolve(GJGameLevel* level) {
    if (!level || g_pl || g_pending) return false;
    if (level->m_levelString.empty()) {
        FLAlertLayer::create("AutoSolver", "Download the level first (it needs the level data).", "OK")->show();
        return false;
    }
    releaseRetired();          // checkpoints from a previous solve (that level is gone now)
    g_level = level;
    g_levelRef = level;
    g_result.clear();
    snapshotStats(level);
    pauseOtherMods();          // other mods' gameplay hooks stay off while solving
    g_pending = true;
    PendingTimer::get()->start();
    return true;
}

static void addButton(CCNode* layer, CCObject* target, SEL_MenuHandler sel) {
    auto win = CCDirector::get()->getWinSize();
    auto menu = CCMenu::create();
    menu->setID("autosolver-menu"_spr);
    auto btn = CCMenuItemSpriteExtra::create(
        ButtonSprite::create("AutoSolve", "goldFont.fnt", "GJ_button_01.png", 0.7f), target, sel);
    menu->addChild(btn);
    menu->setPosition({62.f, win.height / 2.f});
    layer->addChild(menu, 50);
}

class $modify(ASLevelInfo, LevelInfoLayer) {
    bool init(GJGameLevel* level, bool challenge) {
        if (!LevelInfoLayer::init(level, challenge)) return false;
        addButton(this, this, menu_selector(ASLevelInfo::onAutoSolve));
        return true;
    }
    void onAutoSolve(CCObject* s) { if (prepareSolve(m_level)) this->onPlay(s); }
};

class $modify(ASEditLevel, EditLevelLayer) {
    bool init(GJGameLevel* level) {
        if (!EditLevelLayer::init(level)) return false;
        addButton(this, this, menu_selector(ASEditLevel::onAutoSolve));
        return true;
    }
    void onAutoSolve(CCObject* s) { if (prepareSolve(m_level)) this->onPlay(s); }
};
