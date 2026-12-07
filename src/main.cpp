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
#include <slc/formats/v3.hpp>
#include <sstream>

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
    uint64_t rngGlobal = 0, rngLayer = 0;   // random trigger state
};
// Random triggers: every attempt from the start uses this seed (solving, the final
// check, Watch and Play alike), and safe points restore the random state, so a
// level with random triggers behaves the same in every simulation and in playback.
static constexpr uint64_t AUTOSOLVER_SEED = 1;
#include "solver.inl"
static StateSnap stateSnapshot() {
    StateSnap s{};
    if (!g_pl) return s;
    if (auto p = g_pl->m_player1) { s[0] = p->getPositionX(); s[1] = p->getPositionY(); s[2] = (float)p->m_yVelocity; }
    if (g_twoPlayer || (g_pl->m_gameState.m_isDualMode)) if (auto p = g_pl->m_player2) s[3] = p->getPositionY();
    return s;
}
static void captureExtra(SafeExtra& e) {
    if (!g_pl) return;
    if (g_pl->m_effectManager) {
        e.items = g_pl->m_effectManager->m_persistentItemCountMap;
        e.timers = g_pl->m_effectManager->m_persistentTimerItemSet;
    }
    e.timePlayed = g_pl->m_timePlayed;
    e.rngGlobal = GameToolbox::getfast_srand();
    e.rngLayer = g_pl->m_randomSeed;
}
static void restoreExtra(SafeExtra const& e) {
    if (!g_pl) return;
    if (g_pl->m_effectManager) {
        g_pl->m_effectManager->m_persistentItemCountMap = e.items;
        g_pl->m_effectManager->m_persistentTimerItemSet = e.timers;
    }
    g_pl->m_timePlayed = e.timePlayed;
    GameToolbox::fast_srand(e.rngGlobal);
    g_pl->m_randomSeed = e.rngLayer;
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
static bool g_pendingPlay = false;   // "Play Macro" pressed, waiting for the level
static void cancelPending() {
    if (!g_pending && !g_pendingPlay) return;
    g_pending = false;
    g_pendingPlay = false;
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
    g_sims = 0; g_simsAtBest = 0; g_bestTick = 0; g_bestPercent = 0;
    g_useSafe = setting<bool>("safe-points");
    g_ctx.clear(); g_ctx2.clear(); g_modeAt.clear(); g_softOff.clear(); g_noSafe.clear(); g_relaxStreak = 0; g_timeScale = 4; /* GD runs 240 ticks/s: scan every 4th tick first */ g_T.clear(); g_stack.clear(); g_failed.clear();
    for (auto& m : g_offsetWins) m.clear();
    g_testing = g_verifying = false;
    g_polish = Polish{};
    g_stallBatches = 0; g_lastTick = -1; g_exactReason.clear();
    g_bestInputs.clear();
    g_lastSim = LastSim{}; g_cutoff = (int)setting<int64_t>("dead-end-after"); g_cutoffHit = false; g_passes = 0;
    g_windowStart = now(); g_simsWindow = 0; g_updateCalls = 0; g_updateTicks = 0; g_gdStepCap = 1 << 30; g_timePhysics = g_timeReload = g_timeSafe = g_timeTotal = 0; g_ticksWindowStart = g_ticksSimulated;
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

// ---------------------------------------------------------------------------
// Built-in macro player
// ---------------------------------------------------------------------------
enum class PlayState { Running, Died, Finished };
static PlayLayer* g_play = nullptr;            // level a macro is playing on
static std::vector<Input> g_playMacro;
static size_t g_playNext = 0;
static PlayState g_playState = PlayState::Running;
static int g_playEndPercent = 0;
static std::vector<Input> g_pendingMacro;
static std::string g_pendingNote;
static Ref<CCLabelBMFont> g_playLabel = nullptr;

static void showPlaybackEnd();
// "Watch best so far": solving pauses, the best attempt plays on the level,
// then the solver picks up exactly where it was.
static bool g_watchMode = false;
static std::vector<Input> g_watchResumeInputs;
static bool g_watchResumeTesting = false;
static Ref<CCNode> g_solverPopupRef = nullptr;
static void endWatch();
static bool g_playEndShown = false;

class WatchTimer : public CCObject {
public:
    static WatchTimer* get() { static WatchTimer t; return &t; }
    void fire(float) { CCDirector::get()->getScheduler()->unscheduleSelector(schedule_selector(WatchTimer::fire), this); endWatch(); }
};

static void updatePlayLabel() {
    if (!g_play || !g_playLabel) return;
    std::string txt;
    switch (g_playState) {
        case PlayState::Running:
            txt = fmt::format("Macro playback  |  input {}/{}  |  {}%", g_playNext, g_playMacro.size(), g_play->getCurrentPercentInt());
            break;
        case PlayState::Died:
            txt = fmt::format("Macro died at {}%", g_playEndPercent);
            break;
        case PlayState::Finished:
            txt = "Macro finished the level!";
            break;
    }
    g_playLabel->setString(txt.c_str());
    g_playLabel->setColor(g_playState == PlayState::Died ? ccColor3B{255, 90, 90}
                        : g_playState == PlayState::Finished ? ccColor3B{90, 255, 120} : ccColor3B{255, 255, 255});
    // GD ignores the pause key during its end-of-level animation, so give the
    // player its own Replay / Exit window whenever playback stops
    if (g_playState != PlayState::Running && !g_playEndShown) {
        g_playEndShown = true;
        if (g_watchMode) {
            // let the death/finish be seen for a moment, then back to the solver
            CCDirector::get()->getScheduler()->scheduleSelector(schedule_selector(WatchTimer::fire), WatchTimer::get(), 1.3f, 0, 1.3f, false);
        } else {
            queueInMainThread([] { showPlaybackEnd(); });   // next frame, outside GD's death/finish handling
        }
    }
}

static void startPlayback(PlayLayer* pl, std::vector<Input> macro) {
    g_play = pl;
    g_playMacro = std::move(macro);
    g_playNext = 0;
    g_playState = PlayState::Running;
    g_playEndShown = false;
    pl->setVisible(true);
    mute(false);
    if (auto scene = pl->getParent()) {
        auto win = CCDirector::get()->getWinSize();
        g_playLabel = CCLabelBMFont::create("", "bigFont.fnt");
        g_playLabel->setScale(0.35f);
        g_playLabel->setAnchorPoint({0.5f, 1.f});
        g_playLabel->setPosition({win.width / 2, win.height - 4});
        scene->addChild(g_playLabel, 1000);
    }
    pl->resetLevel();
    pl->startMusic();
    updatePlayLabel();
}

static void stopPlayback() {
    if (g_playLabel) { g_playLabel->removeFromParent(); g_playLabel = nullptr; }
    g_play = nullptr;
    g_playMacro.clear();
}

static double g_lastUiRefresh = 0;
// Where solving time goes: GD physics, loading safe points (practice respawn),
// saving safe points, and the solver's own thinking.
static std::string timeBreakdown() {
    double tot = g_timeTotal;
    if (tot < 0.5) return "";
    double think = std::max(0.0, tot - g_timePhysics - g_timeReload - g_timeSafe);
    return fmt::format("Time: physics {:.0f}%  respawning {:.0f}%  saving {:.0f}%  thinking {:.0f}%  ({:.1f} ticks/GD call)",
        100 * g_timePhysics / tot, 100 * g_timeReload / tot, 100 * g_timeSafe / tot, 100 * think / tot,
        g_updateCalls ? (double)g_updateTicks / g_updateCalls : 0.0);
}

class SolverPopup;
static void showSolverPopup(CCNode* scene);
// ---------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------
// "ours": a level AutoSolver controls (solving, playing a macro, or closing).
// Nothing in it may record attempts, jumps, best % or a completion.
static bool isOurLayer(void* layer) {
    return layer && ((g_pl && static_cast<void*>(g_pl) == layer) || layer == g_exitingLayer ||
                     (g_play && static_cast<void*>(g_play) == layer));
}
static bool isSolverLayer(void* layer) {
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
        // macro playback: freeze once it died or finished (pause menu still works)
        if (g_play && self == static_cast<void*>(g_play) && g_playState != PlayState::Running) return;
        GJBaseGameLayer::update(dt);
        if (g_play && self == static_cast<void*>(g_play)) updatePlayLabel();
    }
    // ignore real clicks/keys on the solved level
    void handleButton(bool down, int button, bool p1) {
        if (g_pl && static_cast<GJBaseGameLayer*>(g_pl) == this && !g_internalClick) return;
        if (g_exitingLayer && static_cast<void*>(static_cast<PlayLayer*>(static_cast<GJBaseGameLayer*>(this))) == g_exitingLayer) return;
        // the macro is in control during playback
        if (g_play && static_cast<GJBaseGameLayer*>(g_play) == this && !g_internalClick) return;
        GJBaseGameLayer::handleButton(down, button, p1);
    }
    // While solving: after GD checks the player against nearby objects, measure how
    // close the player came to any hazard (spikes, saws...) so the solver can keep
    // its distance instead of scraping past everything.
    void collisionCheckObjects(PlayerObject* player, std::vector<GameObject*>* objects, int count, float dt) {
        GJBaseGameLayer::collisionCheckObjects(player, objects, count, dt);
        if (!g_stepping || !g_pl || static_cast<GJBaseGameLayer*>(g_pl) != this || !solverActive()) return;
        if (!player || !objects || (player != m_player1 && player != m_player2)) return;
        // only needed while flying (ship, wave, swing): cube-like modes skip the cost
        bool flying = player->m_isShip || player->m_isDart || player->m_isSwing;
        if (!flying) return;
        cocos2d::CCRect pr = player->getObjectRect();
        float best = 1e9f;
        int n = std::min<int>(count, (int)objects->size());
        for (int i = 0; i < n; ++i) {
            GameObject* o = (*objects)[i];
            if (!o) continue;
            auto t = o->m_objectType;
            if (t != GameObjectType::Hazard && t != GameObjectType::AnimatedHazard) continue;
            if (o->m_isNoTouch || o->m_isGroupDisabled || o->m_isDisabled) continue;
            cocos2d::CCRect r = o->getObjectRect();
            float d;
            if (o->m_objectRadius > 0) {   // round hitbox (saws): distance to the circle
                float rad = std::min(r.size.width, r.size.height) / 2.f;
                float cx = r.getMidX(), cy = r.getMidY();
                float dx = std::max({0.f, pr.getMinX() - cx, cx - pr.getMaxX()});
                float dy = std::max({0.f, pr.getMinY() - cy, cy - pr.getMaxY()});
                d = std::max(0.f, std::sqrt(dx * dx + dy * dy) - rad);
            } else {
                float dx = std::max({0.f, r.getMinX() - pr.getMaxX(), pr.getMinX() - r.getMaxX()});
                float dy = std::max({0.f, r.getMinY() - pr.getMaxY(), pr.getMinY() - r.getMaxY()});
                if (dx > 90.f || dy > 90.f) continue;
                d = std::sqrt(dx * dx + dy * dy);
            }
            if (d < best) best = d;
        }
        if (best < 1e8f) solverClearance((int)m_gameState.m_currentProgress, best, player == m_player2, flying);
    }
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        bool sim = g_pl && static_cast<GJBaseGameLayer*>(g_pl) == this && solverActive();
        if (sim) solverTickBegin((int)m_gameState.m_currentProgress);
        if (g_play && static_cast<GJBaseGameLayer*>(g_play) == this && g_playState == PlayState::Running) {
            // same timing as the solver: inputs for this tick go in before GD processes it
            int tick = (int)m_gameState.m_currentProgress;
            while (g_playNext < g_playMacro.size() && g_playMacro[g_playNext].tick <= tick) {
                auto const& ip = g_playMacro[g_playNext++];
                g_internalClick = true;
                GJBaseGameLayer::handleButton(ip.down, 1, !(ip.p2 && m_levelSettings && m_levelSettings->m_twoPlayerMode));
                g_internalClick = false;
            }
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        if (sim && !isHalfTick && solverActive()) solverTickEnd((int)m_gameState.m_currentProgress);
    }
};

class $modify(ASPlayer, PlayerObject) {
    // simulated jumps must not add to your profile's jump count
    void incrementJumps() {
        if (g_pl && (this == g_pl->m_player1 || this == g_pl->m_player2)) return;
        if (g_play && (this == g_play->m_player1 || this == g_play->m_player2)) return;
        PlayerObject::incrementJumps();
    }
};

class $modify(ASPlayLayer, PlayLayer) {
    bool ours() { return isOurLayer(this); }

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        // a new level object may reuse the old address; it's not the closing one
        if (static_cast<void*>(this) == g_exitingLayer) g_exitingLayer = nullptr;
        // a different level started while AutoSolve was waiting: stand down
        if ((g_pending || g_pendingPlay) && level != g_level) { PendingTimer::get()->stop(); cancelPending(); }
        return PlayLayer::init(level, dontCreateObjects);
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        if (g_play == this) {
            // playback: stop and show where it died; nothing is recorded
            if (obj != m_anticheatSpike && g_playState == PlayState::Running) {
                g_playState = PlayState::Died;
                g_playEndPercent = getCurrentPercentInt();
                updatePlayLabel();
            }
            return;
        }
        if (ours()) {
            if (g_pl == this && obj != m_anticheatSpike) solverPlayerDied((int)m_gameState.m_currentProgress, player == m_player2 && g_twoPlayer);
            return; // never really dies: no death effect, no progress saved
        }
        PlayLayer::destroyPlayer(player, obj);
    }
    void levelComplete() {
        if (g_play == this) { g_playState = PlayState::Finished; updatePlayLabel(); return; }  // no rewards for a macro
        if (ours()) { if (g_pl == this) g_job.won = true; return; } // never awards a completion
        PlayLayer::levelComplete();
    }
    void startMusic() {
        if (isSolverLayer(this)) return;
        PlayLayer::startMusic();
    }
    void updateAttempts() { if (!ours()) PlayLayer::updateAttempts(); }
    // GD's own automatic practice checkpoints would desync AutoSolver's checkpoint
    // stack, so inside the solved level only AutoSolver places checkpoints.
    void storeCheckpoint(CheckpointObject* cp) {
        if (ours() && !g_ourStore) return;
        PlayLayer::storeCheckpoint(cp);
    }
    void pauseGame(bool unfocused) { if (!isSolverLayer(this)) PlayLayer::pauseGame(unfocused); }

    void resetLevel() {
        // Solving and macro playback always start at 0%: a start position (set in the
        // editor or by a start-pos switcher mod) would put the player mid-level while
        // the macro's tick 0 is the level's start.
        bool ourStart = (isSolverLayer(this) || g_play == this) &&
                        (!m_isPracticeMode || !m_checkpointArray || m_checkpointArray->count() == 0);
        if (ourStart) m_startPosObject = nullptr;
        PlayLayer::resetLevel();
        // a respawn at the very start of the solved / played level: fixed random seed
        bool fromStart = !m_isPracticeMode || !m_checkpointArray || m_checkpointArray->count() == 0;
        if (fromStart && (isSolverLayer(this) || g_play == this)) {
            GameToolbox::fast_srand(AUTOSOLVER_SEED);
            m_randomSeed = AUTOSOLVER_SEED;
        }
        if (g_play == this) {          // restart (pause menu or Replay): play the macro again
            g_playNext = 0;
            // respawned at a practice checkpoint instead of the start: carry on from
            // there (inputs before it already happened), holding whatever was held
            int t = (int)m_gameState.m_currentProgress;
            if (t > 0) {
                bool held[2] = {false, false};
                while (g_playNext < g_playMacro.size() && g_playMacro[g_playNext].tick <= t) {
                    held[g_playMacro[g_playNext].p2] = g_playMacro[g_playNext].down;
                    g_playNext++;
                }
                bool twoP = m_levelSettings && m_levelSettings->m_twoPlayerMode;
                g_internalClick = true;
                if (held[0]) GJBaseGameLayer::handleButton(true, 1, true);
                if (held[1] && twoP) GJBaseGameLayer::handleButton(true, 1, false);
                g_internalClick = false;
            }
            g_playState = PlayState::Running;
            g_playEndShown = false;
            updatePlayLabel();
        }
    }

    void startGame() {
        if (g_pendingPlay && m_level == g_level) {
            g_pendingPlay = false;
            PendingTimer::get()->stop();
            PlayLayer::startGame();
            startPlayback(this, std::move(g_pendingMacro));
            if (!g_pendingNote.empty()) Notification::create(g_pendingNote, NotificationIcon::Info, 4.f)->show();
            return;
        }
        bool solve = g_pending && m_level == g_level;
        if (solve) { g_pending = false; PendingTimer::get()->stop(); g_pl = this; g_twoPlayer = m_levelSettings && m_levelSettings->m_twoPlayerMode; }
        PlayLayer::startGame();
        if (!solve || g_pl != this) return;
        this->setVisible(false);   // never shown: the solver screen covers everything
        mute(true);
        showSolverPopup(this->getParent());   // attach to the level's own scene
        beginSolving();
    }

    void onQuit() {
        if (g_play == this) {
            if (g_watchMode) {
                g_watchMode = false;
                CCDirector::get()->getScheduler()->unscheduleSelector(schedule_selector(WatchTimer::fire), WatchTimer::get());
                g_phase = Phase::Idle; g_job.active = false; g_solverPopupRef = nullptr;
                mute(false);
            }
            stopPlayback();
            g_exitingLayer = this;   // frozen and harmless while GD transitions out
            PlayLayer::onQuit();
            restoreStats();
            resumeOtherMods();
            return;
        }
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

// macro: what to save (the solved macro, or a copy of the best attempt so far)
static void exportAs(std::string const& ext, std::vector<Input> macro, std::string const& suffix = "") {
    file::FilePickOptions opts;
    opts.defaultPath = Mod::get()->getSaveDir() / (safeName() + suffix + "." + ext);
    opts.filters.push_back({ext + " macro", {"*." + ext}});
    async::spawn(file::pick(file::PickMode::SaveFile, opts), [ext, macro = std::move(macro)](file::PickResult res) {
        if (!res || !res.unwrap()) return;
        auto path = *res.unwrap();
        bool ok = false;
        if (ext == "json") ok = file::writeString(path, exportJson(macro)).isOk();
        else if (ext == "gdr") ok = file::writeBinary(path, exportGdr1(macro)).isOk();
        else if (ext == "slc") { if (auto d = exportSlc(macro)) ok = file::writeBinary(path, *d).isOk(); }
        else if (auto d = exportGdr2(macro)) ok = file::writeBinary(path, *d).isOk();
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
    CCMenu* m_watchMenu = nullptr;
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
        for (auto ext : {"json", "gdr", "gdr2", "slc"}) {
            auto spr = ButtonSprite::create(fmt::format(".{}", ext).c_str(), "goldFont.fnt", "GJ_button_01.png", 0.6f);
            auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(SolverPopup::onExport));
            btn->setUserObject(CCString::create(ext));
            btn->setPosition({-132.f + i * 58.f, 0});
            m_exportMenu->addChild(btn);
            ++i;
        }
        auto playSpr = ButtonSprite::create("Play", "goldFont.fnt", "GJ_button_02.png", 0.65f);
        auto playBtn = CCMenuItemSpriteExtra::create(playSpr, this, menu_selector(SolverPopup::onPlayMacro));
        playBtn->setPosition({120.f, 0});
        m_exportMenu->addChild(playBtn);
        m_mainLayer->addChild(m_exportMenu);

        m_watchMenu = CCMenu::create();
        m_watchMenu->setPosition({size.width / 2, 36});
        auto watchBtn = CCMenuItemSpriteExtra::create(
            ButtonSprite::create("Watch Best", "goldFont.fnt", "GJ_button_02.png", 0.55f), this, menu_selector(SolverPopup::onWatchBest));
        watchBtn->setPosition({-112.f, 0});
        m_watchMenu->addChild(watchBtn);
        // Export So Far: the best attempt right now, in any format
        auto soFar = CCLabelBMFont::create("Export so far:", "goldFont.fnt");
        soFar->setScale(0.4f);
        soFar->setPosition({-34.f, 0});
        m_watchMenu->addChild(soFar);
        int k = 0;
        for (auto ext : {"json", "gdr", "gdr2", "slc"}) {
            auto b = CCMenuItemSpriteExtra::create(
                ButtonSprite::create(fmt::format(".{}", ext).c_str(), "goldFont.fnt", "GJ_button_01.png", 0.5f), this, menu_selector(SolverPopup::onExportSoFar));
            b->setUserObject(CCString::create(ext));
            b->setPosition({22.f + k * 42.f, 0});
            m_watchMenu->addChild(b);
            ++k;
        }
        m_mainLayer->addChild(m_watchMenu);

        this->scheduleUpdate();
        return true;
    }

    bool m_handedOff = false;   // the level was handed to the macro player

    // Pause solving, play the best attempt so far, then come back here.
    void onWatchBest(CCObject*) {
        auto pl = g_pl;
        if (!pl || g_phase != Phase::Solving || g_watchMode) return;
        g_watchResumeInputs = g_job.inputs;      // the attempt in progress is re-run afterwards
        g_watchResumeTesting = g_testing;
        g_job.active = false;
        clearAllSafe();                           // checkpoints are rebuilt when solving resumes
        if (pl->m_isPracticeMode) pl->togglePracticeMode(false);
        g_pl = nullptr;                           // solver paused
        g_watchMode = true;
        g_solverPopupRef = this;
        this->setVisible(false);
        startPlayback(pl, g_bestInputs);
    }

    void keyBackClicked() override {
        if (g_watchMode) { endWatch(); return; }   // Esc while watching: back to the solver
        Popup::keyBackClicked();
    }

    // Watch the solved macro on this level (the level is already loaded)
    void onPlayMacro(CCObject*) {
        auto pl = g_pl;
        if (!pl || g_phase != Phase::Done) return;
        g_phase = Phase::Idle;
        g_job.active = false;
        clearAllSafe();
        if (pl->m_isPracticeMode) pl->togglePracticeMode(false);
        g_pl = nullptr;                 // the solver lets go; the player takes over
        m_handedOff = true;
        Ref<SolverPopup> self = this;
        this->unscheduleUpdate();
        Popup::onClose(nullptr);
        startPlayback(pl, g_result);
    }

    void onExport(CCObject* sender) {
        auto ext = static_cast<CCString*>(static_cast<CCNode*>(sender)->getUserObject())->getCString();
        exportAs(ext, g_result);
    }

    // Save the best attempt so far while solving keeps going (a copy is taken now).
    void onExportSoFar(CCObject* sender) {
        if (g_bestInputs.empty()) return;
        auto ext = static_cast<CCString*>(static_cast<CCNode*>(sender)->getUserObject())->getCString();
        std::vector<Input> m = g_bestInputs;
        // don't leave a button held at the end of a partial macro
        bool held[2] = {false, false};
        for (auto& i : m) held[i.p2] = i.down;
        int end = m.empty() ? 1 : m.back().tick + 1;
        for (int p = 0; p < 2; ++p) if (held[p]) m.push_back({end, false, p == 1});
        exportAs(ext, std::move(m), fmt::format("_sofar_{}pct", g_bestPercent));
    }

    void update(float) override {
        double budget = setting<int64_t>("frame-budget") / 1000.0;
        if (g_phase == Phase::Solving && g_pl) stepSolver(budget);

        double t = now();
        // labels are re-laid-out on every change: only refresh them 4 times a second
        bool refresh = t - g_lastUiRefresh >= 0.25 || g_phase != Phase::Solving;
        if (refresh) g_lastUiRefresh = t;
        if (t - g_windowStart >= 1.0) {
            g_simsPerSec = g_simsWindow / (t - g_windowStart);
            g_ticksPerSec = (g_ticksSimulated - g_ticksWindowStart) / (t - g_windowStart);
            g_ticksWindowStart = g_ticksSimulated;
            g_simsWindow = 0; g_windowStart = t;
        }
        if (!refresh) { /* skip label updates this frame */ }
        else switch (g_phase) {
            case Phase::Solving:
                {
                    std::string st = g_polish.on ? fmt::format("Solved! Making timings safer... input {}/{}", std::min(g_polish.i + 1, g_polish.cur.size()), g_polish.cur.size())
                                   : g_verifying ? std::string("Verifying 100% from the start...") : std::string("Solving...");
                    m_status->setString(st.c_str());
                }
                m_detail->setString(fmt::format(
                    "Best: {}%   Inputs kept: {}\nSimulations: {} ({:.0f}/sec, {:.0f} game ticks/sec)\nSafe points: {}   Remembered mistakes: {}   No progress for: {} sims\n{}{}",
                    g_bestPercent, g_T.size(), g_sims, g_simsPerSec, g_ticksPerSec, g_safe.size(), g_failed.size(), g_sims - g_simsAtBest,
                    timeBreakdown(),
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
                m_detail->setString((g_message + "\nExport the macro, or Play it right here:").c_str());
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
        if (m_watchMenu) m_watchMenu->setVisible(g_phase == Phase::Solving && !g_bestInputs.empty());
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
        if (!m_handedOff) endSolve();   // leave the level and go back to the level page
    }
};

// Shown when a macro playback finishes or dies: Replay or Exit (Esc = Exit)
class PlaybackEndPopup : public Popup {
    bool m_replaying = false;
    bool initEnd() {
        if (!Popup::init(260.f, 140.f)) return false;
        this->setTitle(g_playState == PlayState::Finished ? "Macro finished!" : "Macro died");
        auto size = m_mainLayer->getContentSize();
        auto info = CCLabelBMFont::create(g_playState == PlayState::Finished
            ? "It completed the level (nothing was recorded)."
            : fmt::format("It died at {}%.", g_playEndPercent).c_str(), "chatFont.fnt");
        info->setScale(0.75f);
        info->setPosition({size.width / 2, size.height / 2 + 6});
        m_mainLayer->addChild(info);
        auto menu = CCMenu::create();
        menu->setPosition({size.width / 2, 28});
        auto replay = CCMenuItemSpriteExtra::create(ButtonSprite::create("Replay", "goldFont.fnt", "GJ_button_01.png", 0.7f), this, menu_selector(PlaybackEndPopup::onReplay));
        replay->setPosition({-55.f, 0});
        auto exit = CCMenuItemSpriteExtra::create(ButtonSprite::create("Exit", "goldFont.fnt", "GJ_button_06.png", 0.7f), this, menu_selector(PlaybackEndPopup::onExitLevel));
        exit->setPosition({55.f, 0});
        menu->addChild(replay);
        menu->addChild(exit);
        m_mainLayer->addChild(menu);
        return true;
    }
    void onReplay(CCObject*) {
        m_replaying = true;
        Ref<PlaybackEndPopup> self = this;
        Popup::onClose(nullptr);
        if (auto pl = g_play) pl->resetLevelFromStart();   // like the pause menu's full restart
    }
    void onExitLevel(CCObject* s) { onClose(s); }
public:
    static PlaybackEndPopup* create() {
        auto r = new PlaybackEndPopup();
        if (r->initEnd()) { r->autorelease(); return r; }
        delete r; return nullptr;
    }
    // closing any other way (Exit, Esc, the X) leaves the level
    void onClose(CCObject* s) override {
        Ref<PlaybackEndPopup> self = this;
        Popup::onClose(s);
        if (!m_replaying) if (auto pl = g_play) pl->onQuit();
    }
};

static void showPlaybackEnd() {
    if (!g_play || g_playState == PlayState::Running) return;
    if (auto p = PlaybackEndPopup::create()) {
        if (auto scene = g_play->getParent()) p->m_scene = scene;
        p->show();
    }
}

static void endWatch() {
    if (!g_watchMode) return;
    CCDirector::get()->getScheduler()->unscheduleSelector(schedule_selector(WatchTimer::fire), WatchTimer::get());
    auto pl = g_play;
    g_watchMode = false;
    // solving was paused while watching: don't count that time in the speed shown
    g_windowStart = now(); g_simsWindow = 0; g_ticksWindowStart = g_ticksSimulated;
    stopPlayback();
    if (!pl) return;
    pl->setVisible(false);
    mute(true);
    g_pl = pl;                                    // solver takes the level back
    if (g_solverPopupRef) { g_solverPopupRef->setVisible(true); g_solverPopupRef = nullptr; }
    g_testing = g_watchResumeTesting;
    startSim(g_watchResumeInputs, 0, true);       // re-run the attempt that was interrupted
}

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
    if (!level || g_pl || g_play || g_pending || g_pendingPlay) return false;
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

#include "import.inl"

// Pick a .json / .gdr / .gdr2 macro and play it on this level.
static bool preparePlay(GJGameLevel* level, std::vector<Input> macro, std::string note) {
    if (!level || g_pl || g_play || g_pending || g_pendingPlay) return false;
    if (level->m_levelString.empty()) {
        FLAlertLayer::create("AutoSolver", "Download the level first (it needs the level data).", "OK")->show();
        return false;
    }
    releaseRetired();
    g_level = level;
    g_levelRef = level;
    snapshotStats(level);
    pauseOtherMods();
    g_pendingMacro = std::move(macro);
    g_pendingNote = std::move(note);
    g_pendingPlay = true;
    PendingTimer::get()->start();
    return true;
}

static void pickMacroThen(std::function<void(std::vector<Input>, std::string)> onLoaded) {
    file::FilePickOptions opts;
    opts.filters.push_back({"Macro (.json, .gdr, .gdr2)", {"*.json", "*.gdr", "*.gdr2"}});
    async::spawn(file::pick(file::PickMode::OpenFile, opts), [onLoaded](file::PickResult res) {
        if (!res || !res.unwrap()) return;
        auto data = file::readBinary(*res.unwrap());
        if (!data) { FLAlertLayer::create("Play Macro", "Couldn't read that file.", "OK")->show(); return; }
        auto r = macroimport::importMacro(data.unwrap());
        if (!r.error.empty()) { FLAlertLayer::create("Play Macro", r.error, "OK")->show(); return; }
        onLoaded(std::move(r.inputs), std::move(r.note));
    });
}

static void addButton(CCNode* layer, CCObject* target, SEL_MenuHandler sel, SEL_MenuHandler playSel) {
    auto win = CCDirector::get()->getWinSize();
    auto menu = CCMenu::create();
    menu->setID("autosolver-menu"_spr);
    auto btn = CCMenuItemSpriteExtra::create(
        ButtonSprite::create("AutoSolve", "goldFont.fnt", "GJ_button_01.png", 0.7f), target, sel);
    btn->setPosition({0.f, 18.f});
    menu->addChild(btn);
    auto play = CCMenuItemSpriteExtra::create(
        ButtonSprite::create("Play Macro", "goldFont.fnt", "GJ_button_02.png", 0.6f), target, playSel);
    play->setPosition({0.f, -18.f});
    menu->addChild(play);
    menu->setPosition({62.f, win.height / 2.f});
    layer->addChild(menu, 50);
}

class $modify(ASLevelInfo, LevelInfoLayer) {
    bool init(GJGameLevel* level, bool challenge) {
        if (!LevelInfoLayer::init(level, challenge)) return false;
        addButton(this, this, menu_selector(ASLevelInfo::onAutoSolve), menu_selector(ASLevelInfo::onPlayMacro));
        return true;
    }
    void onAutoSolve(CCObject* s) { if (prepareSolve(m_level)) this->onPlay(s); }
    void onPlayMacro(CCObject* s) {
        Ref<ASLevelInfo> self = this;
        Ref<CCObject> sender = s;
        pickMacroThen([self, sender](std::vector<Input> m, std::string note) {
            if (preparePlay(self->m_level, std::move(m), std::move(note))) self->onPlay(sender);
        });
    }
};

class $modify(ASEditLevel, EditLevelLayer) {
    bool init(GJGameLevel* level) {
        if (!EditLevelLayer::init(level)) return false;
        addButton(this, this, menu_selector(ASEditLevel::onAutoSolve), menu_selector(ASEditLevel::onPlayMacro));
        return true;
    }
    void onAutoSolve(CCObject* s) { if (prepareSolve(m_level)) this->onPlay(s); }
    void onPlayMacro(CCObject* s) {
        Ref<ASEditLevel> self = this;
        Ref<CCObject> sender = s;
        pickMacroThen([self, sender](std::vector<Input> m, std::string note) {
            if (preparePlay(self->m_level, std::move(m), std::move(note))) self->onPlay(sender);
        });
    }
};
