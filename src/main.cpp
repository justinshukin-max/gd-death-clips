// AutoSolver
// Loads a level invisibly (an off-screen PlayLayer that is never shown), then
// brute-forces it with Geometry Dash's own physics engine. Uses checkpoint
// "safe points" to retry right before each death, a mode/orb-aware candidate
// generator, a memory of failed attempts and learned timing offsets, and a
// final from-start verification. Exports .json (GDR1 JSON), .gdr (GDR1
// msgpack) and .gdr2 (official GDR2 binary via libGDR).

#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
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


// ---------------------------------------------------------------------------
// Windows structured exception guard. GD's visibility code dereferences a null
// pointer for some objects when the level isn't the one on screen. That fault is
// a plain read of address 0 (nothing gets written), so we can safely catch it
// instead of letting it take down the game.
// ---------------------------------------------------------------------------
#ifndef EXCEPTION_EXECUTE_HANDLER
#define EXCEPTION_EXECUTE_HANDLER 1
#endif
using GuardFn = void (*)(void*, float);
static int g_visFaults = 0;
static int guardedCall(GuardFn fn, void* obj, float dt) {
#ifdef GEODE_IS_WINDOWS
    __try { fn(obj, dt); return 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 1; }
#else
    fn(obj, dt); return 0;
#endif
}

template <class T> static T setting(char const* k) { return Mod::get()->getSettingValue<T>(k); }

// ---------------------------------------------------------------------------
// Types and state
// ---------------------------------------------------------------------------
struct Input {
    int tick;
    bool down;
};

enum CtxFlags : uint8_t { CTX_GROUND = 1, CTX_RING = 2, CTX_HOLDMODE = 4, CTX_ROBOT = 8, CTX_VALID = 16 };

struct SafePoint { int tick; CheckpointObject* cp; };

struct SimJob {
    bool active = false;
    std::vector<Input> inputs;
    size_t next = 0;
    bool held = false, dead = false, won = false;
    int deathTick = 0;
    bool makeSafe = true;
};

struct Candidate { std::vector<Input> add; int cls = 0; int offset = 0; };

struct SearchFrame {
    int death;
    std::vector<Candidate> cands;
    size_t idx = 0;
    size_t committedBefore = 0;
};

enum class Phase { Idle, Loading, Solving, Done, Failed };

static Phase g_phase = Phase::Idle;
static PlayLayer* g_pl = nullptr;      // the invisible simulation layer
static bool g_setupDone = false;
static bool g_creating = false;
static bool g_stepping = false;
static bool g_internalClick = false;
static CCScene* g_scene = nullptr;
static int g_stallBatches = 0;
static int g_lastTick = -1;
static std::vector<Hook*> g_pausedHooks;
static int g_loadFrames = 0;
static std::string g_message;

static SimJob g_job;
static std::vector<SafePoint> g_safe;
static bool g_useSafe = true;
static int g_wantSafeAt = -1;
static std::vector<uint8_t> g_ctx;

static std::vector<Input> g_T;           // committed inputs ("inputs that made it")
static std::vector<SearchFrame> g_stack;
static bool g_testing = false, g_verifying = false;
static long long g_sims = 0;
static int g_bestTick = 0, g_bestPercent = 0;
static double g_simsPerSec = 0;
static long long g_simsWindow = 0;
static double g_windowStart = 0;

// "learning": remembered failures + which timing offsets tend to work per situation
static std::unordered_set<uint64_t> g_failed;
static std::unordered_map<int, int> g_offsetWins[5];

static std::vector<Input> g_result;
static GJGameLevel* g_level = nullptr;
static float g_savedMusic = -1.f, g_savedSfx = -1.f;

static double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static uint64_t hashInputs(std::vector<Input> const& v) {
    uint64_t h = 1469598103934665603ull;
    for (auto& i : v) { h ^= uint64_t(i.tick) * 2 + i.down; h *= 1099511628211ull; }
    return h;
}

static void mute(bool on) {
    auto fm = FMODAudioEngine::sharedEngine();
    if (on) {
        if (g_savedMusic < 0) { g_savedMusic = fm->getBackgroundMusicVolume(); g_savedSfx = fm->getEffectsVolume(); }
        fm->setEffectsVolume(0.f);
    } else if (g_savedMusic >= 0) {
        fm->setEffectsVolume(g_savedSfx);
        g_savedMusic = g_savedSfx = -1.f;
    }
}

// Retired checkpoints are NOT released while the hidden level is alive: their
// physical objects are still registered in the level's sections, and freeing
// them made GD's visibility pass touch freed memory (preUpdateVisibility crash).
static std::vector<CheckpointObject*> g_retired;
static void clearSafeFrom(int tick) {
    while (!g_safe.empty() && g_safe.back().tick >= tick) { g_retired.push_back(g_safe.back().cp); g_safe.pop_back(); }
}
static void releaseRetired() {
    for (auto cp : g_retired) cp->release();
    g_retired.clear();
}
static void clearAllSafe() { clearSafeFrom(INT_MIN); }

static bool heldAfter(std::vector<Input> const& in, int tick) {
    bool h = false;
    for (auto& i : in) { if (i.tick > tick) break; h = i.down; }
    return h;
}

static int ctxClass(uint8_t c) {
    if (c & CTX_RING) return 0;
    if (c & CTX_HOLDMODE) return 1;
    if (c & CTX_ROBOT) return 2;
    if (c & CTX_GROUND) return 3;
    return 4;
}

static void recordCtx(int tick) {
    if (tick < 0) return;
    if ((size_t)tick >= g_ctx.size()) g_ctx.resize(tick + 2048, 0);
    auto p = g_pl->m_player1;
    uint8_t f = CTX_VALID;
    if (p->m_isOnGround) f |= CTX_GROUND;
    if (p->m_touchingRings && p->m_touchingRings->count() > 0) f |= CTX_RING;
    if (p->m_isShip || p->m_isDart) f |= CTX_HOLDMODE;
    if (p->m_isRobot) f |= CTX_ROBOT;
    g_ctx[tick] = f;
}

static void click(bool down) {
    g_internalClick = true;
    g_pl->GJBaseGameLayer::handleButton(down, 1, true);
    g_internalClick = false;
    g_job.held = down;
}

// ---------------------------------------------------------------------------
// Simulation
// ---------------------------------------------------------------------------
static void startSim(std::vector<Input> inputs, int changeTick, bool makeSafe) {
    if (g_job.held) click(false);
    g_job = SimJob{};
    g_job.active = true;
    g_job.inputs = std::move(inputs);
    g_job.makeSafe = makeSafe && g_useSafe;
    g_sims++; g_simsWindow++;

    SafePoint* sp = nullptr;
    if (g_useSafe && !g_verifying)
        for (auto& s : g_safe) if (s.tick < changeTick && s.cp->m_physicalCheckpointObject) sp = &s;

    g_pl->m_checkpointArray->removeAllObjects();
    if (sp) {
        g_pl->m_isPracticeMode = true;
        g_pl->m_checkpointArray->addObject(sp->cp);
        g_pl->resetLevel();
        int t = (int)g_pl->m_gameState.m_currentProgress;
        if (t == sp->tick) {
            while (g_job.next < g_job.inputs.size() && g_job.inputs[g_job.next].tick <= t) g_job.next++;
            if (heldAfter(g_job.inputs, t)) click(true);
            if (makeSafe) clearSafeFrom(changeTick);
            return;
        }
        // checkpoint restore not tick-exact here -> exact (slower) mode
        g_useSafe = false;
        clearAllSafe();
        g_pl->m_checkpointArray->removeAllObjects();
    }
    g_pl->m_isPracticeMode = false;
    if (makeSafe) clearAllSafe();
    g_pl->resetLevel();
    g_job.next = 0;
    g_job.held = false;
}

static void finish(Phase p, std::string msg) {
    g_phase = p;
    g_message = std::move(msg);
    g_job.active = false;
    mute(false);
}

// ----- candidate generation: mode/orb aware + learned offsets -----
static std::vector<Candidate> buildCandidates(int death) {
    int lo = g_T.empty() ? 1 : g_T.back().tick + 1;
    int back = (int)setting<int64_t>("search-back");
    int from = std::max(lo, death - back);
    bool held = !g_T.empty() && g_T.back().down;
    auto ctxAt = [&](int t) -> uint8_t { return (t >= 0 && (size_t)t < g_ctx.size()) ? g_ctx[t] : 0; };

    std::vector<std::pair<long, Candidate>> scored;
    auto add = [&](long base, int t, std::vector<Input> in, uint8_t c) {
        int cls = ctxClass(c);
        int off = death - t;
        auto it = g_offsetWins[cls].find(off);
        long bonus = it == g_offsetWins[cls].end() ? 0 : std::min(it->second, 50) * 400;
        scored.push_back({base - bonus, Candidate{std::move(in), cls, off}});
    };

    for (int t = death - 1; t >= from; --t) {
        uint8_t c = ctxAt(t);
        int dist = death - t;
        if (held) { add(((c & CTX_HOLDMODE) ? 0 : 1) * 100000L + dist, t, {{t, false}}, c); continue; }
        if (c & CTX_HOLDMODE) { add(dist, t, {{t, true}}, c); continue; }
        if ((c & CTX_ROBOT) && (c & CTX_GROUND)) {
            for (int len : {1, 4, 8, 14, 22, 30})
                add(100000L + dist * 4 + len, t, {{t, true}, {t + len, false}}, c);
            continue;
        }
        bool useful = c & (CTX_RING | CTX_GROUND);
        int pri = (c & CTX_RING) ? 0 : (c & CTX_GROUND) ? 1 : 3;
        add(pri * 100000L + dist, t, {{t, true}, {t + 1, false}}, c);           // tap
        add((useful ? 2 : 4) * 100000L + dist, t, {{t, true}}, c);             // hold
    }
    std::stable_sort(scored.begin(), scored.end(), [](auto& a, auto& b) { return a.first < b.first; });
    std::vector<Candidate> out;
    out.reserve(scored.size());
    for (auto& s : scored) out.push_back(std::move(s.second));
    return out;
}

static void tryNext() {
    while (!g_stack.empty()) {
        auto& f = g_stack.back();
        g_T.resize(f.committedBefore);
        while (f.idx < f.cands.size()) {
            auto test = g_T;
            for (auto& i : f.cands[f.idx].add) test.push_back(i);
            if (g_failed.count(hashInputs(test))) { f.idx++; continue; } // don't repeat known mistakes
            g_testing = true;
            startSim(std::move(test), f.cands[f.idx].add.front().tick, true);
            return;
        }
        g_stack.pop_back();
        if (g_stack.empty()) break;
        g_stack.back().idx++;
    }
    finish(Phase::Failed, fmt::format("No solution found. Best: {}%", g_bestPercent));
}

static void onSimDone() {
    if (g_sims >= setting<int64_t>("max-sims")) {
        finish(Phase::Failed, fmt::format("Simulation limit reached. Best: {}%", g_bestPercent));
        return;
    }
    if (g_verifying) {
        g_verifying = false;
        if (g_job.won) {
            g_result = g_T;
            finish(Phase::Done, fmt::format("Solved & verified 100%! {} inputs, {} simulations.", g_T.size(), g_sims));
            return;
        }
        // safe-point drift: repair with exact full replays
        g_useSafe = false;
        clearAllSafe();
        int d = g_job.deathTick, back = (int)setting<int64_t>("search-back");
        while (!g_T.empty() && g_T.back().tick >= d - back) g_T.pop_back();
        g_stack.clear();
        g_testing = false;
        startSim(g_T, 0, true);
        return;
    }
    int look = (int)setting<int64_t>("lookahead");
    if (g_testing) {
        auto& f = g_stack.back();
        auto& cand = f.cands[f.idx];
        bool ok = g_job.won || g_job.deathTick > f.death + look;
        if (!ok) {
            g_failed.insert(hashInputs(g_job.inputs));
            f.idx++;
            tryNext();
            return;
        }
        g_offsetWins[cand.cls][cand.offset]++;   // learn what timing worked here
        for (auto& i : cand.add) g_T.push_back(i);
        g_testing = false;
    }
    if (g_job.won) { g_verifying = true; startSim(g_T, 0, false); return; }
    SearchFrame f;
    f.death = g_job.deathTick;
    f.committedBefore = g_T.size();
    f.cands = buildCandidates(f.death);
    g_stack.push_back(std::move(f));
    tryNext();
}

static void stepSolver(double budgetSec) {
    double start = now();
    int batch = (int)setting<int64_t>("ticks-per-batch");
    int interval = (int)setting<int64_t>("safe-interval");
    while (g_phase == Phase::Solving && now() - start < budgetSec) {
        if (!g_job.active) break;
        int before = (int)g_pl->m_gameState.m_currentProgress;
        int steps = batch;
        if (g_job.makeSafe) steps = std::max(1, std::min(steps, interval - (before % interval)));
        g_stepping = true;
        int fault = guardedCall([](void* p, float d) { static_cast<PlayLayer*>(p)->update(d); }, g_pl, steps / 240.f);
        g_stepping = false;
        if (fault) {
            finish(Phase::Failed, fmt::format("GD faulted inside the hidden level at tick {} ({}%).\nStopped safely instead of crashing.",
                (int)g_pl->m_gameState.m_currentProgress, g_pl->getCurrentPercentInt()));
            return;
        }
        int tick = (int)g_pl->m_gameState.m_currentProgress;
        if (tick == g_lastTick) {
            if (++g_stallBatches > 2000) { finish(Phase::Failed, fmt::format("The level stopped advancing at tick {} ({}%).", tick, g_pl->getCurrentPercentInt())); return; }
        } else { g_stallBatches = 0; g_lastTick = tick; }
        if (g_pl->getCurrentPercent() >= 100.f) g_job.won = true;

        if (g_wantSafeAt >= 0 && !g_job.dead && !g_job.won && !g_pl->m_levelEndAnimationStarted) {
            if (auto cp = g_pl->createCheckpoint()) {
                g_pl->storeCheckpoint(cp);
                if (cp->m_physicalCheckpointObject) { cp->retain(); g_safe.push_back({tick, cp}); }
                g_pl->m_checkpointArray->removeAllObjects();
            }
        }
        g_wantSafeAt = -1;
        if (g_pl->m_levelEndAnimationStarted) g_job.won = true;
        if (!g_job.dead && !g_job.won) continue;

        g_job.active = false;
        int reached = g_job.dead ? g_job.deathTick : tick;
        if (reached > g_bestTick) { g_bestTick = reached; g_bestPercent = g_pl->getCurrentPercentInt(); }
        onSimDone();
    }
}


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
        if (mod == Mod::get() || mod->getID() == "geode.loader" || !mod->isLoaded()) continue;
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
// Off-screen level lifecycle
// ---------------------------------------------------------------------------
static void destroySim() {
    clearAllSafe();
    if (g_pl) {
        if (g_pl->m_checkpointArray) g_pl->m_checkpointArray->removeAllObjects();
        auto gm = GameManager::get();
        if (g_scene) { g_scene->onExit(); g_scene->removeAllChildrenWithCleanup(true); g_scene->release(); g_scene = nullptr; }
        g_pl->release();
        if (gm->m_playLayer == g_pl) gm->m_playLayer = nullptr;
        if (gm->m_gameLayer == g_pl) gm->m_gameLayer = nullptr;
        g_pl = nullptr;
    }
    releaseRetired(); // safe now: the level that referenced them is gone
    mute(false);
    resumeOtherMods();
    g_phase = Phase::Idle;
}

static bool createSim(GJGameLevel* level) {
    g_setupDone = false;
    g_loadFrames = 0;
    g_level = level;
    mute(true);
    pauseOtherMods();
    g_creating = true;
    g_pl = PlayLayer::create(level, false);
    g_creating = false;
    if (!g_pl) return false;
    g_pl->retain();
    // Give the level a real (never displayed) scene and "enter" it, so GD's code
    // sees the same running node tree it has in normal play.
    g_scene = CCScene::create();
    g_scene->retain();
    g_scene->addChild(g_pl);
    g_scene->onEnter();
    g_phase = Phase::Loading;
    return true;
}

static void beginSolving() {
    g_pl->startGame();
    if (g_pl->m_isPlatformer) { finish(Phase::Failed, "Platformer levels aren't supported."); return; }
    g_sims = 0; g_bestTick = 0; g_bestPercent = 0;
    g_useSafe = setting<bool>("safe-points");
    g_ctx.clear(); g_T.clear(); g_stack.clear(); g_failed.clear();
    for (auto& m : g_offsetWins) m.clear();
    g_testing = g_verifying = false;
    g_stallBatches = 0; g_lastTick = -1; g_visFaults = 0;
    g_windowStart = now(); g_simsWindow = 0;
    g_phase = Phase::Solving;
    startSim({}, 0, true);
}

// ---------------------------------------------------------------------------
// Hooks (only affect the invisible simulation layer)
// ---------------------------------------------------------------------------
class $modify(ASBaseLayer, GJBaseGameLayer) {
    // The hidden level is in a running (but never displayed) scene, so cocos
    // schedules it like a normal level. Only let it advance when the solver steps it,
    // and ignore real touches/keys.
    void update(float dt) {
        if (g_pl && static_cast<GJBaseGameLayer*>(g_pl) == this && !g_stepping) return;
        GJBaseGameLayer::update(dt);
    }
    void preUpdateVisibility(float dt) {
        if (g_pl && static_cast<GJBaseGameLayer*>(g_pl) == this) {
            if (guardedCall([](void* p, float d) { static_cast<ASBaseLayer*>(p)->GJBaseGameLayer::preUpdateVisibility(d); }, this, dt))
                g_visFaults++;
            return;
        }
        GJBaseGameLayer::preUpdateVisibility(dt);
    }
    void handleButton(bool down, int button, bool p1) {
        if (g_pl && static_cast<GJBaseGameLayer*>(g_pl) == this && !g_internalClick) return;
        GJBaseGameLayer::handleButton(down, button, p1);
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        bool sim = g_pl && static_cast<GJBaseGameLayer*>(g_pl) == this && g_phase == Phase::Solving && g_job.active;
        if (sim) {
            int tick = (int)m_gameState.m_currentProgress;
            auto& in = g_job.inputs;
            while (g_job.next < in.size() && in[g_job.next].tick <= tick) click(in[g_job.next++].down);
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        if (sim && !isHalfTick) {
            int tick = (int)m_gameState.m_currentProgress;
            recordCtx(tick);
            int interval = (int)setting<int64_t>("safe-interval");
            if (!g_job.dead && g_job.makeSafe && !g_job.held && tick % interval == 0 &&
                (g_safe.empty() || g_safe.back().tick < tick) && g_safe.size() + g_retired.size() < 20000)
                g_wantSafeAt = tick;
        }
    }
};

class $modify(ASPlayLayer, PlayLayer) {
    struct Fields { bool finished = false; };
    bool isSim() { return g_creating || (g_pl && g_pl == this); }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        if (isSim()) {
            if (g_pl && obj != m_anticheatSpike && g_job.active && !g_job.dead) {
                g_job.dead = true;
                g_job.deathTick = (int)m_gameState.m_currentProgress;
            }
            return; // the simulated player never really dies
        }
        PlayLayer::destroyPlayer(player, obj);
    }
    void levelComplete() {
        if (isSim()) { g_job.won = true; return; }
        PlayLayer::levelComplete();
    }
    void startMusic() {
        if (isSim()) return; // silent
        PlayLayer::startMusic();
    }
    void createObjectsFromSetupFinished() {
        if (isSim()) {
            if (m_fields->finished) return;
            m_fields->finished = true;
            g_setupDone = true;
        }
        PlayLayer::createObjectsFromSetupFinished();
    }
    void setupHasCompleted() {
        PlayLayer::setupHasCompleted();
        if (isSim()) g_setupDone = true;
    }
};

// ---------------------------------------------------------------------------
// Export
// ---------------------------------------------------------------------------
static std::string jsonEscape(std::string const& s) {
    std::string o;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += char(c); }
        else if (c < 0x20) o += fmt::format("\\u{:04x}", c);
        else o += char(c);
    }
    return o;
}

static std::string levelName() { return g_level ? std::string(g_level->m_levelName) : "Unknown"; }
static int levelID() { return g_level ? g_level->m_levelID.value() : 0; }

static std::string exportJson() {
    std::string s = fmt::format(
        "{{\n\"gameVersion\": 2.2091,\n\"version\": 1.0,\n\"description\": \"Generated by AutoSolver\",\n"
        "\"bot\": {{\"name\": \"AutoSolver\", \"version\": \"1.0.0\"}},\n"
        "\"level\": {{\"id\": {}, \"name\": \"{}\"}},\n\"author\": \"Jim\",\n\"seed\": 0,\n\"coins\": 0,\n"
        "\"ldm\": false,\n\"platformer\": false,\n\"framerate\": 240.0,\n\"duration\": {:.3f},\n\"inputs\": [\n",
        levelID(), jsonEscape(levelName()), g_result.empty() ? 0.0 : g_result.back().tick / 240.0);
    for (size_t i = 0; i < g_result.size(); ++i)
        s += fmt::format("  {{\"frame\": {}, \"btn\": 1, \"2p\": false, \"down\": {}}}{}\n",
            g_result[i].tick, g_result[i].down ? "true" : "false", i + 1 < g_result.size() ? "," : "");
    return s + "]\n}\n";
}

// Minimal MessagePack writer for GDR1 .gdr files
struct MsgPack {
    std::vector<uint8_t> b;
    void be(uint64_t v, int n) { for (int i = n - 1; i >= 0; --i) b.push_back(uint8_t(v >> (i * 8))); }
    void map(uint32_t n) { if (n < 16) b.push_back(0x80 | n); else { b.push_back(0xde); be(n, 2); } }
    void arr(uint32_t n) { if (n < 16) b.push_back(0x90 | n); else if (n < 65536) { b.push_back(0xdc); be(n, 2); } else { b.push_back(0xdd); be(n, 4); } }
    void str(std::string const& s) {
        size_t n = s.size();
        if (n < 32) b.push_back(0xa0 | n); else if (n < 256) { b.push_back(0xd9); b.push_back(n); } else { b.push_back(0xda); be(n, 2); }
        b.insert(b.end(), s.begin(), s.end());
    }
    void boolean(bool v) { b.push_back(v ? 0xc3 : 0xc2); }
    void integer(int64_t v) {
        if (v >= 0 && v < 128) b.push_back(uint8_t(v));
        else if (v >= 0) { b.push_back(0xcf); be(uint64_t(v), 8); }
        else { b.push_back(0xd3); be(uint64_t(v), 8); }
    }
    void f64(double v) { uint64_t u; std::memcpy(&u, &v, 8); b.push_back(0xcb); be(u, 8); }
};

static std::vector<uint8_t> exportGdr1() {
    MsgPack m;
    m.map(13);
    m.str("gameVersion"); m.f64(2.2091);
    m.str("version"); m.f64(1.0);
    m.str("description"); m.str("Generated by AutoSolver");
    m.str("duration"); m.f64(g_result.empty() ? 0.0 : g_result.back().tick / 240.0);
    m.str("bot"); m.map(2); m.str("name"); m.str("AutoSolver"); m.str("version"); m.str("1.0.0");
    m.str("level"); m.map(2); m.str("id"); m.integer(levelID()); m.str("name"); m.str(levelName());
    m.str("author"); m.str("Jim");
    m.str("seed"); m.integer(0);
    m.str("coins"); m.integer(0);
    m.str("ldm"); m.boolean(false);
    m.str("platformer"); m.boolean(false);
    m.str("framerate"); m.f64(240.0);
    m.str("inputs"); m.arr(g_result.size());
    for (auto& i : g_result) {
        m.map(4);
        m.str("frame"); m.integer(i.tick);
        m.str("btn"); m.integer(1);
        m.str("2p"); m.boolean(false);
        m.str("down"); m.boolean(i.down);
    }
    return m.b;
}

struct AutoSolverReplay : gdr::Replay<AutoSolverReplay, gdr::Input<>> {
    AutoSolverReplay() : Replay("AutoSolver", 1) {}
};

static std::optional<std::vector<uint8_t>> exportGdr2() {
    AutoSolverReplay r;
    r.author = "Jim";
    r.description = "Generated by AutoSolver";
    r.duration = g_result.empty() ? 0.f : g_result.back().tick / 240.f;
    r.gameVersion = 22091;
    r.framerate = 240.0;
    r.levelInfo.id = (uint32_t)levelID();
    r.levelInfo.name = levelName();
    for (auto& i : g_result) r.inputs.push_back(gdr::Input<>((uint64_t)i.tick, 1, false, i.down));
    auto res = r.exportData();
    if (res.isErr()) return std::nullopt;
    return res.unwrap();
}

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
    Ref<GJGameLevel> m_levelRef;

    bool init(GJGameLevel* level) {
        if (!Popup::init(360.f, 220.f)) return false;
        m_levelRef = level;
        this->setTitle("AutoSolver");
        auto size = m_mainLayer->getContentSize();

        m_status = CCLabelBMFont::create("Loading level...", "goldFont.fnt");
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

        if (!createSim(level)) {
            g_phase = Phase::Failed;
            g_message = "Couldn't load the level.";
        }
        this->scheduleUpdate();
        return true;
    }

    void onExport(CCObject* sender) {
        auto ext = static_cast<CCString*>(static_cast<CCNode*>(sender)->getUserObject())->getCString();
        exportAs(ext);
    }

    void update(float) override {
        double budget = setting<int64_t>("frame-budget") / 1000.0;
        if (g_phase == Phase::Loading) {
            for (int i = 0; i < 50 && !g_setupDone && g_pl; ++i) {
                // Only ask GD to create more objects while some are actually left.
                // Calling it after everything exists re-runs the "finished" step,
                // which clears arrays that are already gone (the crash in the log).
                if ((size_t)g_pl->m_objectsCreated >= g_pl->m_objectStrings.size()) { g_setupDone = true; break; }
                g_pl->processCreateObjectsFromSetup();
            }
            if (g_setupDone) beginSolving();
            else if (++g_loadFrames > 1200) { g_phase = Phase::Failed; g_message = "Level took too long to load."; }
        }
        if (g_phase == Phase::Solving) stepSolver(budget);

        double t = now();
        if (t - g_windowStart >= 1.0) {
            g_simsPerSec = g_simsWindow / (t - g_windowStart);
            g_simsWindow = 0; g_windowStart = t;
        }
        switch (g_phase) {
            case Phase::Loading: m_status->setString("Loading level..."); break;
            case Phase::Solving:
                m_status->setString(g_verifying ? "Verifying 100% from the start..." : "Solving...");
                m_detail->setString(fmt::format(
                    "Best: {}%   Inputs kept: {}\nSimulations: {} ({:.0f}/sec)\nSafe points: {}   Remembered mistakes: {}{}",
                    g_bestPercent, g_T.size(), g_sims, g_simsPerSec, g_safe.size(), g_failed.size(),
                    g_useSafe ? "" : "\n(exact mode)").c_str());
                if (g_pl) m_diag->setString(fmt::format("tick {}  {:.1f}%  x {:.0f}  mode {}  vis-faults {}",
                    (int)g_pl->m_gameState.m_currentProgress, g_pl->getCurrentPercent(), g_pl->m_player1->getPositionX(),
                    g_pl->m_player1->m_isShip ? "ship" : g_pl->m_player1->m_isBall ? "ball" : g_pl->m_player1->m_isBird ? "ufo" :
                    g_pl->m_player1->m_isDart ? "wave" : g_pl->m_player1->m_isRobot ? "robot" : g_pl->m_player1->m_isSpider ? "spider" :
                    g_pl->m_player1->m_isSwing ? "swing" : "cube", g_visFaults).c_str());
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
        // free the hidden level once finished (the result is kept)
        if ((g_phase == Phase::Done || g_phase == Phase::Failed) && g_pl) {
            auto p = g_phase; auto msg = g_message;
            destroySim();
            g_phase = p; g_message = msg;
        }
    }

public:
    static SolverPopup* create(GJGameLevel* level) {
        auto ret = new SolverPopup();
        if (ret->init(level)) { ret->autorelease(); return ret; }
        delete ret;
        return nullptr;
    }

    void onClose(CCObject* sender) override {
        this->unscheduleUpdate();
        destroySim();
        Popup::onClose(sender);
    }
};

// ---------------------------------------------------------------------------
// Level page button
// ---------------------------------------------------------------------------
static void openSolver(GJGameLevel* level) {
    if (!level) return;
    if (std::string(level->m_levelString).empty()) {
        FLAlertLayer::create("AutoSolver", "Download the level first (it needs the level data).", "OK")->show();
        return;
    }
    if (g_pl) return;
    if (auto p = SolverPopup::create(level)) p->show();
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
    void onAutoSolve(CCObject*) { openSolver(m_level); }
};

class $modify(ASEditLevel, EditLevelLayer) {
    bool init(GJGameLevel* level) {
        if (!EditLevelLayer::init(level)) return false;
        addButton(this, this, menu_selector(ASEditLevel::onAutoSolve));
        return true;
    }
    void onAutoSolve(CCObject*) { openSolver(m_level); }
};
