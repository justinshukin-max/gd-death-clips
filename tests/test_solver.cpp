#include <set>
// Tests the real AutoSolver core (src/solver.inl) against a fake level.
// Build: g++ -std=c++23 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all tests/test_solver.cpp
// The fake level mimics the parts of GD the solver touches: ticks, clicks,
// deaths, level end, practice checkpoints (with optional drift / tick mismatch
// to exercise the fallback paths), and per-tick player context.

#include <algorithm>
#include <cassert>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <map>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fmt { using std::format; }

// ---------------- settings ----------------
static int64_t envOr(const char* n, int64_t d) { auto v = std::getenv(n); return v ? std::atoll(v) : d; }

static std::map<std::string, int64_t> S = {
    {"search-back", envOr("BACK", 60)}, {"lookahead", envOr("LOOK", 30)}, {"safe-interval", envOr("INTERVAL", 60)},
    {"ticks-per-batch", 8}, {"max-sims", 300000}, {"frame-budget", 25}, {"choices", envOr("CHOICES", 1)}, {"repair-depth", envOr("REPAIR", 4)},
};
static bool S_safe = true;
template <class T> static T setting(char const* k) {
    std::string key(k);
    if constexpr (std::is_same_v<T, bool>) {
        if (key == "prune-air-taps") return envOr("PRUNE", 1) != 0;
        if (key == "skip-resim") return envOr("SKIPRESIM", 1) != 0;
        if (key == "center-inputs") return envOr("CENTER", 1) != 0;
        if (key == "widen-when-stuck") return envOr("WIDEN", 0) != 0;
        return S_safe;
    }
    if (key == "learn-weight") return (T)envOr("LEARNW", 400);
    if (key == "fast-batch") return (T)envOr("FAST", 60);
    if (key == "keep-distance") return (T)envOr("KEEP", 6);
    if (key == "comfort-distance") return (T)envOr("COMFORT", 12);
    if (key == "clean-choices") return (T)envOr("CLEAN", 1);
    if (key == "safety-margin") return (T)envOr("MARGIN", 1);
    if (key == "polish-replays") return (T)envOr("POLISH", 600);
    if (key == "portal-window") return (T)envOr("PORTAL", 0);
    if (key == "dead-end-after") return (T)envOr("DEADEND", 0);
    if (key == "interleave") return (T)envOr("INTERLEAVE", 0);
    else return (T)S.at(k);
}

// ---------------- fake GD ----------------
static int g_liveCheckpoints = 0;
struct CheckpointObject {
    int refs = 1;
    void* m_physicalCheckpointObject = (void*)0x1;
    // snapshot
    int prog, x, y, vy, robotHold; bool ringUsed, onGround;
    int y2 = 0, vy2 = 0; bool onGround2 = true;
    CheckpointObject() { g_liveCheckpoints++; }
    ~CheckpointObject() { g_liveCheckpoints--; }
    void retain() { refs++; }
    void release() { if (--refs == 0) delete this; }
};
struct FakeArray {
    std::vector<CheckpointObject*> v;
    void addObject(CheckpointObject* c) { c->retain(); v.push_back(c); }
    void removeObject(CheckpointObject* c) {
        for (size_t i = 0; i < v.size(); ++i) if (v[i] == c) { v.erase(v.begin() + i); c->release(); return; }
    }
    void removeAllObjects() { for (auto c : v) c->release(); v.clear(); }
    unsigned count() const { return (unsigned)v.size(); }
    CheckpointObject* lastObject() const { return v.empty() ? nullptr : v.back(); }
    ~FakeArray() { removeAllObjects(); }
};
struct FakeRings { unsigned n = 0; unsigned count() const { return n; } };
struct PlayerObject {
    bool m_isOnGround = true, m_isShip = false, m_isDart = false, m_isRobot = false;
    bool m_isBall = false, m_isBird = false, m_isSpider = false, m_isSwing = false;
    FakeRings* m_touchingRings = nullptr;
};
struct GameState { int m_currentProgress = 0; };

enum Mode { CUBE, SHIP, ROBOT, WAVE };
struct Level {
    int length = 1000;
    std::vector<std::pair<int, Mode>> modes;       // (startX, mode), sorted
    std::map<int, int> spikes;                      // x -> min height to survive
    std::vector<std::pair<int, int>> pits;          // [a,b) no ground
    std::vector<std::pair<int, int>> orbs;          // [a,b] orb reachable
    std::vector<std::tuple<int, int, int, int>> corridors; // [a,b) floor, ceil (ship)
    bool twoPlayer = false;
    std::set<int> forcedClose;   // spots where the only path passes very close to a hazard (like real levels)
    std::map<int, int> spikes2;                     // 2-player: spikes for player 2 (a cube)
};

// global test knobs
static bool K_progressBeforePhysics = false; // which side of the physics step the tick counter moves
static bool K_drift = false;                 // checkpoints restore slightly wrong state
static bool K_tickMismatch = false;          // checkpoints restore to a different tick
static bool K_foreign = false;               // GD adds checkpoints of its own
static int K_slow = 1;                       // game ticks per physics step

struct GJBaseGameLayer {
    GameState m_gameState;
    bool holding = false, prevHolding = false, holding2 = false, prevHolding2 = false;
    bool twoP = false;
    virtual ~GJBaseGameLayer() = default;
    bool pressBufBase = false;
    void handleButton(bool down, int, bool p1) { if (p1 || !twoP) { holding = down; if (down) pressBufBase = true; } else holding2 = down; }
};

static void solverPlayerDied(int tick, bool p2);
static void solverClearance(int tick, float d, bool p2, bool flying);
static bool isSolverLayer(void const* pl);
static bool solverActive();
static void solverTickBegin(int tick);
static void solverTickEnd(int tick);

struct PlayLayer : GJBaseGameLayer {
    Level lvl;
    PlayerObject p1, *m_player1 = &p1;
    PlayerObject p2o, *m_player2 = &p2o;
    int y2 = 0, vy2 = 0;
    FakeArray arr, *m_checkpointArray = &arr;
    FakeRings rings;
    bool m_isPracticeMode = false, m_levelEndAnimationStarted = false, m_isPlatformer = false;
    int x = 0, y = 0, vy = 0, robotHold = 0; bool ringUsed = false;
    int cpCounter = 0;

    Mode modeAt(int px) const { Mode m = CUBE; for (auto& [sx, md] : lvl.modes) if (px >= sx) m = md; return m; }
    bool inPit(int px) const { for (auto [a, b] : lvl.pits) if (px >= a && px < b) return true; return false; }
    bool onOrb(int px) const { for (auto [a, b] : lvl.orbs) if (px >= a && px <= b) return true; return false; }

    void fullReset() {
        x = 0; y = 0; vy = 0; robotHold = 0; ringUsed = false; holding = prevHolding = false; pressBufBase = false; itemCount = 0;
        m_gameState.m_currentProgress = 0; m_levelEndAnimationStarted = false; p1.m_isOnGround = true;
        y2 = 0; vy2 = 0; holding2 = prevHolding2 = false; p2o.m_isOnGround = true; twoP = lvl.twoPlayer;
    }
    void resetLevel() {
        if (m_isPracticeMode && m_checkpointArray->count() > 0) {
            auto c = m_checkpointArray->v.back();
            x = c->x; y = c->y; vy = c->vy; robotHold = c->robotHold; ringUsed = c->ringUsed;
            p1.m_isOnGround = c->onGround; m_gameState.m_currentProgress = c->prog;
            y2 = c->y2; vy2 = c->vy2; p2o.m_isOnGround = c->onGround2; holding2 = prevHolding2 = false;
            pressBufBase = false;
            holding = prevHolding = false;   // GD doesn't keep the held button across a respawn
            m_levelEndAnimationStarted = false;
            if (K_drift && (c->prog / 60) % 5 == 2) y += 3;
            if (K_tickMismatch) m_gameState.m_currentProgress += 1;
            return;
        }
        fullReset();
    }
    CheckpointObject* createCheckpoint() {
        auto c = new CheckpointObject();
        c->prog = m_gameState.m_currentProgress; c->x = x; c->y = y; c->vy = vy;
        c->robotHold = robotHold; c->ringUsed = ringUsed; c->onGround = p1.m_isOnGround;
        c->y2 = y2; c->vy2 = vy2; c->onGround2 = p2o.m_isOnGround;
        autoreleasePool.push_back(c); // "autoreleased": freed at end of frame unless retained
        return c;
    }
    // GD-like practice checkpoint stack
    int physicalObjects = 0, foreignEvery = 0, stores = 0;
    void storeCheckpoint(CheckpointObject* c) {
        if (!m_isPracticeMode) { std::printf("!! storeCheckpoint outside practice mode\n"); std::abort(); }
        m_checkpointArray->addObject(c); physicalObjects++; stores++;
        // simulate GD adding a checkpoint of its own (e.g. an auto-checkpoint)
        if (foreignEvery && stores % foreignEvery == 0) { auto f = new CheckpointObject(); *f = *c; f->refs = 0; m_checkpointArray->addObject(f); physicalObjects++; }
    }
    void removeCheckpoint(bool first) {
        if (!m_isPracticeMode) { std::printf("!! removeCheckpoint outside practice mode\n"); std::abort(); }
        if (m_checkpointArray->v.empty()) return;
        auto c = first ? m_checkpointArray->v.front() : m_checkpointArray->v.back();
        if (first) m_checkpointArray->v.erase(m_checkpointArray->v.begin()); else m_checkpointArray->v.pop_back();
        physicalObjects--; c->release();
    }
    int toggles = 0;
    void togglePracticeMode(bool on) {
        toggles++; m_isPracticeMode = on;
        if (!on) { physicalObjects -= (int)m_checkpointArray->v.size(); m_checkpointArray->removeAllObjects(); }  // GD drops checkpoints when leaving practice
    }
    // State GD's checkpoints do NOT restore (like item counters / timers):
    int itemCount = 0;
    std::vector<CheckpointObject*> autoreleasePool;
    void drainPool() { for (auto c : autoreleasePool) c->release(); autoreleasePool.clear(); }

    float getCurrentPercent() const { return std::min(100.f, 100.f * x / lvl.length); }
    int getCurrentPercentInt() const { return (int)getCurrentPercent(); }

    void die(bool p2 = false);

    // K_slow > 1: the game runs K_slow ticks per physics step (like GD at 240 TPS vs
    // ~60 FPS-scale motion). A press between steps is buffered, like GD's input queue.
    void physics() {
        if (K_slow > 1) {
            if (m_gameState.m_currentProgress % K_slow != 0) return;
            bool saved = holding;
            if (pressBufBase) holding = true;
            pressBufBase = false;
            physicsStep();
            holding = saved;
            return;
        }
        physicsStep();
    }
    void physicsStep() {
        Mode m = modeAt(x);
        p1.m_isShip = m == SHIP; p1.m_isRobot = m == ROBOT; p1.m_isDart = m == WAVE;
        bool pressEdge = holding && !prevHolding;
        if (pressEdge && onOrb(x) && !ringUsed && m != SHIP) { vy = 13; ringUsed = true; p1.m_isOnGround = false; }
        else if (m == SHIP) { vy = std::clamp(vy + (holding ? 1 : -1), -6, 6); }
        else if (m == WAVE) { vy = holding ? 2 : -2; }
        else if (m == ROBOT) {
            if (p1.m_isOnGround && holding && pressEdge) { vy = 7; robotHold = 0; p1.m_isOnGround = false; }
            else if (holding && robotHold < 12 && !p1.m_isOnGround) { vy = 7; robotHold++; }
            else vy -= 1;
        } else {
            if (p1.m_isOnGround && holding) { vy = 12; p1.m_isOnGround = false; }
            else vy -= 1;
        }
        prevHolding = holding;
        if (lvl.twoPlayer) {   // player 2: a plain cube on its own track
            if (p2o.m_isOnGround && holding2) { vy2 = 12; p2o.m_isOnGround = false; } else vy2 -= 1;
            prevHolding2 = holding2;
        }
        x += 1;
        y += vy;
        bool pit = inPit(x);
        if (!pit && y <= 0) { y = 0; vy = 0; p1.m_isOnGround = true; } else if (y > 0 || pit) p1.m_isOnGround = false;
        if ((m == SHIP || m == WAVE) && y > 120) { y = 120; vy = 0; }
        if (isSolverLayer(this)) solverClearance(m_gameState.m_currentProgress, clearance(), false, m == SHIP || m == WAVE);
        // rings touching flag for context
        rings.n = (onOrb(x) && !ringUsed) ? 1 : 0;
        p1.m_touchingRings = &rings;
        // deaths
        if (x == 200) itemCount++;                       // pick up an item
        if (x == 330 && itemCount != 1) die(); // gate: opens only if exactly one item was collected
        if (auto it = lvl.spikes.find(x); it != lvl.spikes.end() && y < it->second) die();
        if (pit && y < -10) die();
        for (auto [a, b, f, c] : lvl.corridors) if (x >= a && x < b && (y < f || y > c)) die();
        if (lvl.twoPlayer) {
            y2 += vy2;
            if (y2 <= 0) { y2 = 0; vy2 = 0; p2o.m_isOnGround = true; } else p2o.m_isOnGround = false;
            p2o.m_touchingRings = nullptr;
            if (auto it = lvl.spikes2.find(x); it != lvl.spikes2.end() && y2 < it->second) die(true);
        }
        if (x >= lvl.length) m_levelEndAnimationStarted = true;
    }
    // distance to the nearest hazard (spikes near x, corridor walls)
    float clearance() const {
        float d = 1e9f;
        for (int dx = -4; dx <= 4; ++dx) if (auto it = lvl.spikes.find(x + dx); it != lvl.spikes.end()) d = std::min(d, (float)(y - it->second));
        for (auto [a, b, f, c] : lvl.corridors) if (x >= a - 4 && x < b + 4) d = std::min(d, (float)std::min(y - f, c - y));
        if (lvl.forcedClose.count(x)) d = std::min(d, 1.f);
        return std::max(d, 0.f);
    }
    void processCommands();
    void update(float dt) {
        int n = (int)std::lround(dt * 240.f);
        for (int i = 0; i < n; ++i) processCommands();
    }
    ~PlayLayer() { drainPool(); }
};

static void solverMute(bool) {}
struct SafeExtra { int itemCount = 0; };
#include "../src/solver.inl"
static StateSnap stateSnapshot() { StateSnap s{}; if (g_pl) { s[0] = (float)g_pl->x; s[1] = (float)g_pl->y; s[2] = (float)g_pl->vy; s[3] = (float)g_pl->y2; } return s; }
static bool isSolverLayer(void const* pl) { return g_pl == pl; }
static void captureExtra(SafeExtra& e) { e.itemCount = g_pl->itemCount; }
static void restoreExtra(SafeExtra const& e) { g_pl->itemCount = e.itemCount; }

// these mirror the destroyPlayer / processCommands hooks in main.cpp
void PlayLayer::die(bool p2) { if (g_pl == this) solverPlayerDied(m_gameState.m_currentProgress, p2 && g_twoPlayer); }
void PlayLayer::processCommands() {
    bool sim = g_pl == this && solverActive();
    if (sim) solverTickBegin(m_gameState.m_currentProgress);
    if (K_progressBeforePhysics) { m_gameState.m_currentProgress++; physics(); }
    else { physics(); m_gameState.m_currentProgress++; }
    if (sim && solverActive()) solverTickEnd(m_gameState.m_currentProgress);
}

// ---------------- independent replay check ----------------
// Plays a macro from the start on a fresh copy of the level with a plain loop
// (no solver code involved). Returns true if it reaches the end without dying.
static bool replayPasses(Level const& lvl, std::vector<Input> const& macro) {
    PlayLayer pl; pl.lvl = lvl; pl.fullReset();
    PlayLayer* saved = g_pl; g_pl = nullptr;   // solver hooks off
    size_t next = 0; bool died = false;
    for (int guard = 0; guard < lvl.length * 4 * K_slow && !pl.m_levelEndAnimationStarted; ++guard) {
        int tick = pl.m_gameState.m_currentProgress;
        while (next < macro.size() && macro[next].tick <= tick) { auto& m = macro[next++]; pl.handleButton(m.down, 1, !m.p2); }
        Level const& L = pl.lvl; (void)L;
        int before = pl.x;
        if (K_progressBeforePhysics) { pl.m_gameState.m_currentProgress++; pl.physics(); }
        else { pl.physics(); pl.m_gameState.m_currentProgress++; }
        // detect death the same way physics() does, but without solver hooks
        if (pl.x == 330 && pl.itemCount != 1) died = true;
        if (auto it = lvl.spikes.find(pl.x); it != lvl.spikes.end() && pl.y < it->second) died = true;
        if (pl.inPit(pl.x) && pl.y < -10) died = true;
        for (auto [a, b, f, c] : lvl.corridors) if (pl.x >= a && pl.x < b && (pl.y < f || pl.y > c)) died = true;
        if (lvl.twoPlayer) if (auto it = lvl.spikes2.find(pl.x); it != lvl.spikes2.end() && pl.y2 < it->second) died = true;
        if (died) break;
        (void)before;
    }
    g_pl = saved;
    return !died && pl.m_levelEndAnimationStarted;
}

// ---------------- level generator ----------------
static Level makeLevel(std::mt19937& rng, bool withOrbs, bool withShip, bool withRobot) {
    Level L; L.length = 1400;
    std::uniform_int_distribution<int> gap(45, 80);
    int x = 120;
    L.modes.push_back({0, CUBE});
    while (x < 400) { L.spikes[x] = 20; x += gap(rng); }               // cube spikes
    if (withOrbs) { L.pits.push_back({460, 505}); L.orbs.push_back({470, 478}); x = 560; } // pit too long for a jump
    if (withRobot) { L.modes.push_back({600, ROBOT}); L.spikes[660] = 55; L.modes.push_back({720, CUBE}); x = 760; }
    if (withShip) {
        L.modes.push_back({800, SHIP});
        L.corridors.push_back({830, 900, 10, 60});
        L.corridors.push_back({900, 980, 30, 100});
        L.corridors.push_back({980, 1040, 0, 40});
        L.modes.push_back({1060, CUBE});
        x = 1100;
    }
    while (x < 1350) { L.spikes[x] = 20; x += gap(rng); }
    return L;
}

static double g_timeLimit = 120;
static std::vector<Input> g_lastResult;
static long long g_lastUpdates = 0;
struct Outcome { long long ticks = 0, frames = 0, reSims = 0; Phase phase; long long sims; size_t inputs; bool replayOk; std::string msg; int leftoverObjects = 0; bool fellBackToExact = false; int toggles = 0; bool mirrorOkAtEnd = true; };

static Outcome runSolve(Level const& lvl, int maxFrames = 2'000'000) {
    PlayLayer* pl = new PlayLayer();
    pl->lvl = lvl; pl->fullReset();
    pl->foreignEvery = K_foreign ? 7 : 0;
    g_pl = pl;
    // same init as beginSolving() in main.cpp
    g_sims = 0; g_bestTick = 0; g_bestPercent = 0;
    g_useSafe = setting<bool>("safe-points");
    K_slow = envOr("SLOW", 1); g_timeScale = envOr("TSCALE", 1);
    g_twoPlayer = lvl.twoPlayer; g_softEarlyFirst = envOr("EARLY", 1) != 0; SOFT_SAME = envOr("SAME", 1 << 30); SOFT_TRIES = envOr("TRIES", 200); g_relaxStreak = 0; g_otherPass = envOr("OTHER", 2); g_mergeInputs = envOr("MERGE", 1) != 0;
    g_ctx.clear(); g_ctx2.clear(); g_modeAt.clear(); g_softOff.clear(); g_noSafe.clear(); g_desyncs = 0; g_exactReason.clear(); g_T.clear(); g_stack.clear(); g_failed.clear();
    for (auto& m : g_offsetWins) m.clear();
    g_testing = g_verifying = false;
    g_polish = Polish{};
    g_stuckSims = envOr("STUCK", 1500); g_simsAtBest = 0;
    g_stallBatches = 0; g_lastTick = -1;
    g_result.clear(); g_message.clear(); g_ticksSimulated = 0; g_updateCalls = 0; g_gdStepCap = 1 << 30; g_checkpointsMade = 0; g_frames = 0; g_reSims = 0; g_lastSim = LastSim{}; g_cutoff = (int)setting<int64_t>("dead-end-after"); g_cutoffHit = false; g_passes = 0;
    g_phase = Phase::Solving;
    if (g_useSafe && !pl->m_isPracticeMode) pl->togglePracticeMode(true);   // as beginSolving() in main.cpp
    startSim({}, 0, true);
    int frames = 0;
    auto t0 = std::chrono::steady_clock::now();
    double lastPrint = 0;
    while (g_phase == Phase::Solving && frames++ < maxFrames) {
        bool wasSafe = g_useSafe, wasVerifying = g_verifying;
        size_t safeCount = g_safe.size();
        stepSolver(0.02);
        if (wasSafe && !g_useSafe && std::getenv("TRACE"))
            std::printf("      TRACE fell back (%s) sims=%lld\n", g_exactReason.c_str(), g_sims), (void)wasVerifying, (void)safeCount;
        pl->drainPool();
        double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (el - lastPrint > 5 && g_timeLimit > 60) {
            lastPrint = el;
            std::printf("      ... %.0fs sims=%lld best=%d%% kept=%zu depth=%zu safe=%zu levelObjs=%d exact=%d verifying=%d\n",
                el, g_sims, g_bestPercent, g_T.size(), g_stack.size(), g_safe.size(), pl->physicalObjects, !g_useSafe, g_verifying);
        }
        if (el > g_timeLimit) { g_message = "TEST TIMEOUT"; break; }
    }
    Outcome o; o.phase = g_phase; o.sims = g_sims; o.inputs = g_result.size(); o.replayOk = false; o.msg = g_message;
    o.ticks = g_ticksSimulated; o.frames = g_frames; o.reSims = g_reSims;
    o.toggles = pl->toggles;
    o.fellBackToExact = S_safe && !g_useSafe;
    if (g_phase == Phase::Done) o.replayOk = replayPasses(lvl, g_result);
    g_lastResult = g_result; g_lastUpdates = g_updateCalls;
    // same teardown as detachFromLevel() + the level being destroyed later
    g_phase = Phase::Idle; g_job.active = false;
    clearAllSafe();
    if (pl->m_isPracticeMode) pl->togglePracticeMode(false);
    o.leftoverObjects = pl->physicalObjects;
    o.mirrorOkAtEnd = pl->m_checkpointArray->count() == 0 && g_safe.empty();
    g_pl = nullptr;
    delete pl;
    releaseRetired();
    return o;
}

static const char* phaseName(Phase p) {
    switch (p) { case Phase::Done: return "Done"; case Phase::Failed: return "Failed"; case Phase::Solving: return "STILL SOLVING"; default: return "Idle"; }
}


// Levels that are solvable by construction: play a random macro on an empty
// level, record the path, then place tight obstacles right around that path.
static bool makeConstructed(std::mt19937& rng, int tight, Level& out, std::vector<Input>& macro) {
    Level L; L.length = 1100;
    L.modes = {{0, CUBE}, {450, SHIP}, {750, CUBE}};
    macro.clear();
    int t = 40 + rng() % 30;
    while (t < 420) { macro.push_back({t, true}); macro.push_back({t + 1, false}); t += 28 + rng() % 40; }
    t = 452;
    bool down = false;
    while (t < 745) { down = !down; macro.push_back({t, down}); t += 4 + rng() % 18; }
    if (down) macro.push_back({t, false});
    t = 770 + rng() % 20;
    while (t < 1060) { macro.push_back({t, true}); macro.push_back({t + 1, false}); t += 28 + rng() % 40; }
    // record the path
    PlayLayer pl; pl.lvl = L; pl.fullReset();
    PlayLayer* saved = g_pl; g_pl = nullptr;
    std::vector<int> ys(L.length + 2, 0);
    size_t next = 0;
    while (!pl.m_levelEndAnimationStarted && pl.x <= L.length) {
        int tick = pl.m_gameState.m_currentProgress;
        while (next < macro.size() && macro[next].tick <= tick) pl.handleButton(macro[next++].down, 1, true);
        pl.physics(); pl.m_gameState.m_currentProgress++;
        if (pl.x >= 0 && pl.x < (int)ys.size()) ys[pl.x] = pl.y;
    }
    g_pl = saved;
    // obstacles hugging the path
    for (int x = 60; x < 440; ++x)
        if (ys[x] > 30 && rng() % 6 == 0) L.spikes[x] = ys[x] - (1 + rng() % tight);
    for (int x = 470; x < 740; x += 15) {
        int lo = INT_MAX, hi = INT_MIN;
        for (int k = x; k < x + 15; ++k) { lo = std::min(lo, ys[k]); hi = std::max(hi, ys[k]); }
        L.corridors.push_back({x, x + 15, lo - tight, hi + tight});
    }
    for (int x = 790; x < 1080; ++x)
        if (ys[x] > 30 && rng() % 6 == 0) L.spikes[x] = ys[x] - (1 + rng() % tight);
    out = L;
    return replayPasses(L, macro);
}

// Share of inputs that still work when moved 1 frame earlier AND 1 frame later.
static double robustness(Level const& L, std::vector<Input> const& m) {
    if (m.empty()) return 1.0;
    int ok = 0;
    for (size_t i = 0; i < m.size(); ++i) {
        bool both = true;
        for (int d : {-1, 1}) {
            auto v = m; v[i].tick += d;
            if ((i > 0 && v[i].tick <= v[i - 1].tick) || (i + 1 < v.size() && v[i].tick >= v[i + 1].tick) || !replayPasses(L, v)) { both = false; break; }
        }
        ok += both;
    }
    return (double)ok / m.size();
}

static int hard(int count, int tight) {
    std::mt19937 rng(4242 + tight);
    int solved = 0, built = 0; long long sims = 0, ticks = 0, frames = 0, resims = 0, cps = 0, ups = 0; double rob = 0;
    S_safe = true; K_progressBeforePhysics = false; K_drift = false; K_tickMismatch = false; K_foreign = false;
    S["max-sims"] = 60000;
    g_pops = g_scanToStrong = g_strongEvents = g_scanNoStrong = g_fallbackTries = 0;
    for (int n = 0; n < count; ++n) {
        Level L; std::vector<Input> m;
        if (!makeConstructed(rng, tight, L, m)) continue;
        built++;
        g_timeLimit = 30; Outcome o = runSolve(L); g_timeLimit = 120;
        if (o.phase == Phase::Done) {
            if (!o.replayOk) { std::printf("  [FAIL] hard %d: false solve\n", n); return -1; }
            solved++; sims += o.sims; ticks += o.ticks; frames += o.frames; resims += o.reSims; cps += g_checkpointsMade;
            rob += robustness(L, g_lastResult); ups += g_lastUpdates;
        }
    }
    std::printf("   profile: pops=%lld avgScanToStrong=%.1f strongEvents=%lld scansWithoutStrong=%lld fallbackTries=%lld cands/frame=%.0f\n",
        g_pops, g_strongEvents ? (double)g_scanToStrong / g_strongEvents : 0.0, g_strongEvents, g_scanNoStrong, g_fallbackTries, 0.0);
    std::printf("hard(tight=%d): %d levels, %d solved, per solve: %lld sims, %lld ticks, %lld decisions, %lld re-sims, %lld checkpoints, %lld update calls | inputs with +-1 frame slack: %.0f%%\n", tight, built, solved,
        solved ? sims / solved : 0, solved ? ticks / solved : 0, solved ? frames / solved : 0, solved ? resims / solved : 0, solved ? cps / solved : 0, solved ? ups / solved : 0, solved ? 100.0 * rob / solved : 0.0);
    return solved;
}

// How clean a macro is: share of ticks near hazards where the player is within 3
// units (scraping), and the average distance while near hazards.
struct Clean { double scrape = 0, avg = 0; };
static Clean cleanness(Level const& lvl, std::vector<Input> const& macro) {
    PlayLayer pl; pl.lvl = lvl; pl.fullReset();
    PlayLayer* saved = g_pl; g_pl = nullptr;
    size_t next = 0; long long near = 0, scr = 0; double sum = 0;
    for (int guard = 0; guard < lvl.length * 4 * K_slow && !pl.m_levelEndAnimationStarted; ++guard) {
        int tick = pl.m_gameState.m_currentProgress;
        while (next < macro.size() && macro[next].tick <= tick) { auto& m = macro[next++]; pl.handleButton(m.down, 1, !m.p2); }
        pl.physics(); pl.m_gameState.m_currentProgress++;
        float c = pl.clearance();
        Mode md = pl.modeAt(pl.x);
        if (c < 40 && (md == SHIP || md == WAVE)) { near++; sum += c; if (c < 3) scr++; }
    }
    g_pl = saved;
    return {near ? (double)scr / near : 0, near ? sum / near : 40};
}

// Roomy ship/wave corridors and cube spikes: a human-looking macro keeps away from
// the walls and spikes instead of scraping them.
static int cleanBench(int count) {
    std::mt19937 rng(777);
    int solved = 0, fails = 0; long long sims = 0, inputs = 0; double scrape = 0, avg = 0;
    for (int n = 0; n < count; ++n) {
        S_safe = true; S["max-sims"] = 60000;
        Level L; L.length = 1300; L.modes.push_back({0, CUBE});
        for (int x = 80; x < 300; x += 50 + rng() % 40) L.spikes[x] = 10 + rng() % 25;
        L.modes.push_back({340, SHIP});
        for (int a = 370; a < 600; a += 60) { int f = rng() % 40; L.corridors.push_back({a, a + 60, f, f + 45 + (int)(rng() % 30)}); }
        L.modes.push_back({660, WAVE});
        for (int a = 690; a < 970; a += 50) { int f = rng() % 40; L.corridors.push_back({a, a + 50, f, f + 40 + (int)(rng() % 30)}); }
        L.modes.push_back({1020, CUBE});
        for (int x = 1080; x < 1260; x += 50 + rng() % 40) L.spikes[x] = 10 + rng() % 25;
        g_timeLimit = 20; Outcome o = runSolve(L); g_timeLimit = 120;
        if (getenv("CDEBUG")) std::printf("level %d: phase %d best %d%% %s\n", n, (int)o.phase, g_bestPercent, o.msg.c_str());
        if (o.phase == Phase::Done) {
            if (!o.replayOk) { fails++; continue; }
            solved++; sims += o.sims; inputs += (long long)g_lastResult.size();
            auto c = cleanness(L, g_lastResult); scrape += c.scrape; avg += c.avg;
        }
    }
    std::printf("clean: %d levels, %d solved, avg %lld sims, %lld inputs | ship/wave scraping %.1f%% of near-wall ticks, avg distance %.1f | %d failure(s)\n",
        count, solved, solved ? sims / solved : 0, solved ? inputs / solved : 0, solved ? 100 * scrape / solved : 0.0, solved ? avg / solved : 0.0, fails);
    return fails;
}

// Real levels: lots of spots where the player can't avoid passing close to a hazard.
static int tightPath(int count) {
    std::mt19937 rng(99);
    int solved = 0, slow = 0; long long sims = 0;
    for (int n = 0; n < count; ++n) {
        S_safe = true; S["max-sims"] = 60000;
        Level L; L.length = 1200; L.modes.push_back({0, CUBE});
        for (int x = 70; x < 380; x += 45 + rng() % 60) L.spikes[x] = 5 + rng() % 35;
        L.modes.push_back({400, SHIP});
        for (int a = 430; a < 720; a += 60) { int f = rng() % 40; L.corridors.push_back({a, a + 60, f, f + 45 + (int)(rng() % 30)}); }
        L.modes.push_back({800, CUBE});
        for (int x = 850; x < 1150; x += 45 + rng() % 60) L.spikes[x] = 5 + rng() % 35;
        for (int x = 20; x < 1180; x += 15 + rng() % 30) L.forcedClose.insert(x);
        g_timeLimit = 20; Outcome o = runSolve(L); g_timeLimit = 120;
        if (o.phase == Phase::Done && o.replayOk) { solved++; sims += o.sims; }
        else slow++;
    }
    std::printf("tightpath: %d levels, %d solved, avg %lld sims, %d not solved in time\n", count, solved, solved ? sims / solved : 0, slow);
    return 0;
}

static int fuzz(int count) {
    std::mt19937 rng(777);
    int fails = 0, solved = 0, slow = 0; long long solvedSims = 0, solvedTicks = 0; double rob = 0;
    for (int n = 0; n < count; ++n) {
        S_safe = rng() % 4 != 0; K_progressBeforePhysics = rng() % 2; K_drift = getenv("FORCEDRIFT") ? true : rng() % 4 == 0; K_tickMismatch = rng() % 6 == 0;
        S["ticks-per-batch"] = 1 + rng() % 12; S["safe-interval"] = 10 + rng() % 120; S["search-back"] = 20 + rng() % 120;
        S["lookahead"] = 5 + rng() % 100; S["max-sims"] = 60000;
        Level L; L.length = 400 + rng() % 900; L.modes.push_back({0, CUBE});
        int x = 60;
        while (x < L.length - 40) {
            int kind = rng() % 10;
            if (kind < 5) { L.spikes[x] = 5 + rng() % 40; x += 30 + rng() % 70; }
            else if (kind < 6) { int w = 10 + rng() % 40; L.pits.push_back({x, x + w}); if (w > 25) L.orbs.push_back({x + 5, x + 12}); x += w + 30; }
            else if (kind < 8) { int len = 60 + rng() % 120; L.modes.push_back({x, SHIP}); int f = rng() % 30, c = f + 30 + rng() % 60; L.corridors.push_back({x + 30, x + len, f, c}); L.modes.push_back({x + len + 5, CUBE}); x += len + 50; }
            else { L.modes.push_back({x, ROBOT}); L.spikes[x + 40] = 20 + rng() % 50; L.modes.push_back({x + 90, CUBE}); x += 130; }
        }
        g_timeLimit = 20; Outcome o = runSolve(L); g_timeLimit = 120;
        bool timedOut = o.phase == Phase::Solving;
        if (timedOut) slow++;
        bool ok = (o.phase == Phase::Done && o.replayOk) || o.phase == Phase::Failed || timedOut;
        bool clean = g_liveCheckpoints == 0 && o.leftoverObjects == 0;
        if (o.phase == Phase::Done) { solved++; solvedSims += o.sims; solvedTicks += o.ticks; rob += robustness(L, g_lastResult); }
        if (getenv("XDEBUG")) std::printf("X %d desyncs=%lld reason=%s\n", n, g_desyncs, g_exactReason.c_str());
        if (getenv("FDEBUG")) std::printf("F %d %s safe=%d drift=%d mism=%d pb=%d %s\n", n, phaseName(o.phase), S_safe, K_drift, K_tickMismatch, K_progressBeforePhysics, o.msg.c_str());
        if (!ok || !clean) { fails++; std::printf("  [FAIL] fuzz %d: %s replay=%d live=%d leftover=%d %s\n", n, phaseName(o.phase), o.replayOk, g_liveCheckpoints, o.leftoverObjects, o.msg.c_str()); }
    }
    std::printf("fuzz: %d random levels, %d solved (all verified by replay), avg %lld sims / %lld ticks per solve, %d still running at the 20s test limit, %d failure(s) | slack %.0f%%\n", count, solved, solved ? solvedSims / solved : 0, solved ? solvedTicks / solved : 0, slow, fails, solved ? 100.0 * rob / solved : 0.0);
    return fails;
}

// 2-player levels: player 1 gets the usual random level, player 2 (a cube on its own
// track) gets its own spikes. Both must survive; the macro must control both.
static int duo(int count) {
    std::mt19937 rng(4242);
    int solved = 0, fails = 0, slow = 0, withP2 = 0; long long sims = 0;
    for (int n = 0; n < count; ++n) {
        S_safe = rng() % 4 != 0; S["max-sims"] = 60000;
        Level L; L.length = 500 + rng() % 700; L.modes.push_back({0, CUBE}); L.twoPlayer = true;
        for (int x = 70; x < L.length - 40; x += 45 + rng() % 60) L.spikes[x] = 5 + rng() % 35;
        for (int x = 90; x < L.length - 40; x += 45 + rng() % 60) L.spikes2[x] = 5 + rng() % 35;
        if (rng() % 2) { int a = 200 + rng() % 100; L.modes.push_back({a, SHIP}); L.corridors.push_back({a + 30, a + 120, rng() % 20, 50 + rng() % 40}); L.modes.push_back({a + 130, CUBE});
                         for (auto it = L.spikes.begin(); it != L.spikes.end();) it = (it->first > a - 40 && it->first < a + 170) ? L.spikes.erase(it) : std::next(it); }
        g_timeLimit = 20; Outcome o = runSolve(L); g_timeLimit = 120;
        if (o.phase == Phase::Solving) slow++;
        if (o.phase == Phase::Done) {
            if (!o.replayOk) { fails++; std::printf("  [FAIL] duo %d: false solve\n", n); continue; }
            solved++; sims += o.sims;
            bool any = false; for (auto& i : g_lastResult) any |= i.p2; withP2 += any;
        }
        if (g_liveCheckpoints != 0 || o.leftoverObjects) { fails++; std::printf("  [FAIL] duo %d: leaked checkpoints\n", n); }
    }
    std::printf("duo: %d two-player levels, %d solved (verified by replay; %d used player-2 inputs), avg %lld sims, %d timed out, %d failure(s)\n",
        count, solved, withP2, solved ? sims / solved : 0, slow, fails);
    return fails;
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 1 && std::string(argv[1]) == "hard") { int c = argc > 2 ? std::atoi(argv[2]) : 40; int r1 = hard(c, 6), r2 = hard(c, 3); return (r1 < 0 || r2 < 0) ? 1 : 0; }
    if (argc > 1 && std::string(argv[1]) == "tight") return tightPath(argc > 2 ? std::atoi(argv[2]) : 30);
    if (argc > 1 && std::string(argv[1]) == "clean") return cleanBench(argc > 2 ? std::atoi(argv[2]) : 40) ? 1 : 0;
    if (argc > 1 && std::string(argv[1]) == "duo") return duo(argc > 2 ? std::atoi(argv[2]) : 40) ? 1 : 0;
    if (argc > 1 && std::string(argv[1]) == "fuzz") return fuzz(argc > 2 ? std::atoi(argv[2]) : 60) ? 1 : 0;
    int failures = 0;
    auto check = [&](bool ok, std::string const& what) { std::printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what.c_str()); if (!ok) failures++; };
    std::mt19937 rng(12345);

    struct Cfg { const char* name; bool safe, progBefore, drift, mismatch, foreign = false; };
    std::vector<Cfg> cfgs = {
        {"safe points, tick after physics", true, false, false, false},
        {"safe points, tick before physics", true, true, false, false},
        {"no safe points (exact mode)", false, false, false, false},
        {"safe points with checkpoint drift", true, false, true, false},
        {"safe points with tick mismatch", true, false, false, true},
        {"GD adds its own checkpoints", true, false, false, false, true},
    };
    for (auto& c : cfgs) {
        S_safe = c.safe; K_progressBeforePhysics = c.progBefore; K_drift = c.drift; K_tickMismatch = c.mismatch; K_foreign = c.foreign;
        std::printf("== %s ==\n", c.name);
        for (int lv = 0; lv < 6; ++lv) {
            bool orbs = lv % 2 == 1, ship = lv >= 2, robot = lv >= 4;
            Level L = makeLevel(rng, orbs, ship, robot);
            auto t0 = std::chrono::steady_clock::now();
            Outcome o = runSolve(L);
            double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            std::string desc = std::format("level {} (orbs={}, ship={}, robot={}): {} in {} sims, {} inputs, {:.2f}s{}",
                lv, orbs, ship, robot, phaseName(o.phase), o.sims, o.inputs, secs,
                o.phase == Phase::Failed ? " — " + o.msg : "");
            bool ok = o.phase == Phase::Done ? o.replayOk : o.phase == Phase::Failed;
            check(ok, desc + (o.phase == Phase::Done ? (o.replayOk ? " | replay from start: passes" : " | replay from start: DIES") : ""));
            check(o.mirrorOkAtEnd, "GD's checkpoint list and AutoSolver's stayed in sync, empty at the end");
            check(o.toggles <= 6, std::format("practice mode switched only {} time(s) via togglePracticeMode", o.toggles));
            if (c.foreign) check(o.fellBackToExact, "noticed GD's extra checkpoint and switched to exact mode");
            if (c.safe && !c.drift && !c.mismatch && !c.foreign)
                check(!o.fellBackToExact, "safe points stayed exact (item counter restored correctly)");
            check(g_liveCheckpoints == 0 && o.leftoverObjects == 0, std::format("no leaked checkpoints (live={}, leftover level objects={})", g_liveCheckpoints, o.leftoverObjects));
        }
    }

    // impossible level must stop cleanly, not hang or crash
    S_safe = true; K_progressBeforePhysics = false; K_drift = false; K_tickMismatch = false;
    std::printf("== safe point restores state GD's checkpoint doesn't ==\n");
    {
        S_safe = true; K_drift = false; K_tickMismatch = false; K_progressBeforePhysics = false;
        PlayLayer* pl = new PlayLayer();
        pl->lvl.length = 600; pl->lvl.modes.push_back({0, CUBE}); pl->fullReset();
        g_pl = pl; g_useSafe = true; g_phase = Phase::Solving; g_verifying = false;
        pl->togglePracticeMode(true);
        startSim({}, 0, true);                      // run from the start, creating safe points
        for (int i = 0; i < 100 && g_job.active && pl->x < 400; ++i) {
            int before = pl->m_gameState.m_currentProgress, interval = (int)S["safe-interval"];
            int steps = std::max(1, std::min(8, interval - (before % interval)));
            g_stepping = true; pl->update(steps / 240.f); g_stepping = false;
            if (g_wantSafeAt >= 0) { pushSafe(pl->m_gameState.m_currentProgress); g_wantSafeAt = -1; }
            pl->drainPool();
        }
        check(pl->itemCount == 1, std::format("item collected during the run (count={})", pl->itemCount));
        startSim({{195, true}, {196, false}}, 195, true);   // new input at 195 -> must reload from tick 180 (before the item)
        check(pl->m_gameState.m_currentProgress == 180, std::format("reloaded at tick 180 (got {})", pl->m_gameState.m_currentProgress));
        check(pl->itemCount == 0, std::format("item counter rolled back with the safe point (count={})", pl->itemCount));
        int pointsLeft = (int)g_safe.size();
        check(pointsLeft == 3, std::format("checkpoints made with the old inputs after tick 195 were discarded ({} left: 60/120/180)", pointsLeft));
        g_phase = Phase::Idle; g_job.active = false; clearAllSafe(); g_pl = nullptr; delete pl;
        check(g_liveCheckpoints == 0, "no leaked checkpoints");
    }
    std::printf("== impossible level ==\n");
    {
        Level L; L.length = 600; L.modes.push_back({0, CUBE}); L.spikes[300] = 100000;
        S["max-sims"] = 300000;
        Outcome o = runSolve(L);
        check(o.phase == Phase::Failed, std::format("impossible level ends as Failed ({}) after {} sims", o.msg, o.sims));
        check(g_liveCheckpoints == 0, "no leaked checkpoints");
    }
    std::printf("== sim limit ==\n");
    {
        S["max-sims"] = 50;
        Level L = makeLevel(rng, true, true, true);
        Outcome o = runSolve(L);
        check(o.phase == Phase::Failed && o.sims <= 51, std::format("stops at the simulation limit ({} sims): {}", o.sims, o.msg));
        S["max-sims"] = 300000;
    }
    std::printf("== instant death at tick 1 ==\n");
    {
        Level L; L.length = 300; L.modes.push_back({0, CUBE}); L.spikes[1] = 100000;
        Outcome o = runSolve(L);
        check(o.phase == Phase::Failed, std::format("ends as Failed: {}", o.msg));
    }
    std::printf("== empty level (no inputs needed) ==\n");
    {
        Level L; L.length = 300; L.modes.push_back({0, CUBE});
        Outcome o = runSolve(L);
        check(o.phase == Phase::Done && o.inputs == 0 && o.replayOk, std::format("solved with {} inputs", o.inputs));
    }

    std::printf("\n%s: %d failure(s)\n", failures ? "FAILED" : "ALL PASSED", failures);
    return failures ? 1 : 0;
}
