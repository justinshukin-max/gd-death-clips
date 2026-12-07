// AutoSolver core: the search/solver logic, written against the small part of
// GD's API it needs. Included by main.cpp (real game) and by tests/ (a fake
// level), so the exact same code is what gets tested.
#pragma once
#include <array>
#include <cmath>
#include <map>
#include <memory>

static void solverMute(bool on);   // provided by the includer
// Provided by the includer: extra level state saved with each safe point that
// GD's checkpoint doesn't hold (item counters, timers, play time).
struct SafeExtra;
static void captureExtra(SafeExtra& e);
static void restoreExtra(SafeExtra const& e);

// ---------------------------------------------------------------------------
// Types and state
// ---------------------------------------------------------------------------
struct Input {
    int tick;
    bool down;
    bool p2 = false;    // 2-player levels: the input is for player 2
    // how many ticks earlier / later the whole level still passes (measured by the
    // safer-timings pass; -1 = not measured). Exported for the Precision Counter.
    int early = -1, late = -1;
};
static bool g_twoPlayer = false;
// Game ticks per "decision step". GD runs 240 ticks a second, so neighbouring ticks give
// nearly the same result: candidates are scanned every g_timeScale ticks first (single
// ticks after), and re-timing shifts / safety checks are scaled the same way.
static int g_timeScale = 1;   // the level is a 2-player level (separate controls)

// CTX_AIRTAP: modes where a tap in mid-air does something (UFO flap, swing flip)
enum CtxFlags : uint8_t { CTX_GROUND = 1, CTX_RING = 2, CTX_HOLDMODE = 4, CTX_ROBOT = 8, CTX_VALID = 16, CTX_AIRTAP = 32 };

// applied = last tick whose inputs had been fed to GD when the checkpoint was taken.
// Recorded from what the input hook actually saw, so it doesn't depend on whether
// GD bumps its tick counter before or after a physics step.
// prefixCount/prefixHash fingerprint the exact inputs already applied, so a safe
// point is only reused by an attempt whose inputs are identical up to that point.
// player state used to check that respawning at a safe point really restores the
// game (some triggers' state isn't fully kept by GD's practice checkpoints)
using StateSnap = std::array<float, 4>;
static StateSnap stateSnapshot();   // defined by the game side / the test level
static constexpr int TRACE_LEN = 24;

struct SafePoint {
    int tick; int applied; CheckpointObject* cp; std::shared_ptr<SafeExtra> extra;
    size_t prefixCount = 0; uint64_t prefixHash = 0;
    // what the run that made it did right after it (until its next input)
    std::vector<std::pair<int, StateSnap>> trace;
    int traceUntil = INT_MAX;
};

struct SimJob {
    bool active = false;
    std::vector<Input> inputs;
    size_t next = 0;
    bool held = false, held2 = false, dead = false, won = false;
    bool deadP2 = false;       // 2-player levels: player 2 was the one that died
    int deathTick = 0;
    bool makeSafe = true;
    int lastBegin = INT_MIN;   // last tick passed to solverTickBegin
    uint64_t appliedHash = 1469598103934665603ull;   // fingerprint of inputs[0..next)
    // closest the player got to a hazard between clearFrom and clearTo (game units)
    int clearFrom = INT_MAX, clearTo = INT_MIN;
    float minClear = 1e9f;
    // ticks where small physics steps are used (where the player is expected to die);
    // everywhere else big steps, so GD does its per-call visual work far less often
    int fineFrom = INT_MAX, fineTo = INT_MIN;
    int changeTick = 0;
    int traceIdx = -1;         // safe point this run is recording a trace for
    int checkIdx = -1;         // safe point this run respawned at (trace is checked)
    int checkUntil = INT_MIN;
    bool desync = false;       // respawning there didn't restore the game exactly
    int wonAt = -1;            // tick the end was reached (anything after it doesn't count)
    bool softDeath = false;    // "died" by getting closer to a hazard than the kept distance
};

// keep < 0: keep all committed inputs and append `add`.
// keep >= 0: keep only the first `keep` committed inputs, then `add` (local repair:
// re-time one of the last few inputs instead of only adding new ones).
struct Candidate { std::vector<Input> add; int cls = 0; int offset = 0; int keep = -1; };

struct SearchFrame {
    int death;
    std::vector<Candidate> cands;
    size_t idx = 0;                 // scanning position in cands
    size_t committedBefore = 0;
    std::vector<Input> base;        // committed inputs when this decision was opened
    // candidates that got further than this death but not by the full lookahead:
    // kept so multi-input sequences (jump then orb, ship flying) can be built step by step
    std::vector<std::pair<int, size_t>> partial;   // (death tick reached, cand index)
    bool fallback = false;
    size_t fbIdx = 0;
    int strongFound = 0;     // working options found so far while scanning
    std::vector<char> robust;   // per candidate: still survives when shifted +-margin
    int checkCi = -1;           // candidate whose safety margin is being checked
    int checkStep = 0;
    int firstStrongIdx = -1;     // scan position of the first option that worked
    bool deathP2 = false;
    bool otherTried = false;    // 2-player: re-opened with the other player's inputs
    bool softDeath = false;     // the death that opened this decision was a kept-distance one
    int softTried = 0, softSame = 0;   // options tried / of those, too close at the same spot
    int widen = 0;              // times this decision was re-opened with a wider search
};
static int g_widenLevel = 0;
static bool g_lastDeathP2 = false;   // which player died in the attempt being searched from    // used by buildCandidates: 0 normal, 1-2 wider
static bool g_includeOther = false;  // 2-player: also the other player's inputs (when the first scan found nothing)
static bool g_mergeInputs = true;
static int g_otherPass = 2;   // 2-player: also try the other player's inputs (2) or not (1)

enum class Phase { Idle, Loading, Solving, Done, Failed };

static Phase g_phase = Phase::Idle;
static PlayLayer* g_pl = nullptr;      // the level being solved (hidden)
static bool g_stepping = false;
static bool g_internalClick = false;
static int g_stallBatches = 0;
static int g_lastTick = -1;
static std::string g_message;

static SimJob g_job;
static std::vector<SafePoint> g_safe;
static bool g_useSafe = true;
static std::string g_exactReason;   // why safe points were turned off (shown in the UI)
static int g_wantSafeAt = -1;
static std::vector<uint8_t> g_ctx;
static std::vector<uint8_t> g_modeAt;   // game mode per tick (portal crossings = where it changes)

static std::vector<Input> g_T;           // committed inputs ("inputs that made it")
static std::vector<SearchFrame> g_stack;
static bool g_testing = false, g_verifying = false;
static long long g_sims = 0;
static long long g_ticksSimulated = 0;   // total physics ticks run (the real cost)
static int g_cutoff = 0;          // current dead-end cut-off (0 = none)
static bool g_cutoffHit = false;  // did the cut-off skip anything this pass?
static int g_passes = 0;
static long long g_checkpointsMade = 0;
static std::vector<Input> g_bestInputs;   // the attempt that got furthest so far
static long long g_frames = 0, g_reSims = 0, g_pops = 0, g_scanToStrong = 0, g_strongEvents = 0, g_scanNoStrong = 0, g_fallbackTries = 0;
struct LastSim { uint64_t hash = 0; bool valid = false; int deathTick = 0; bool won = false; };
static LastSim g_lastSim;
static int g_bestTick = 0, g_bestPercent = 0;
static double g_simsPerSec = 0;
static long long g_simsWindow = 0;
static double g_windowStart = 0;
// where the time goes (shown on the solver screen)
static double g_timePhysics = 0, g_timeReload = 0, g_timeSafe = 0, g_timeTotal = 0;
static long long g_updateCalls = 0, g_updateTicks = 0;
static int g_gdStepCap = 1 << 30;   // most ticks GD was seen to run in one update call
static double g_ticksPerSec = 0;
static long long g_ticksWindowStart = 0;

// "learning": remembered failures + which timing offsets tend to work per situation
static std::unordered_set<uint64_t> g_failed;
static std::unordered_map<int, int> g_offsetWins[5];

static std::vector<Input> g_result;

static double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static uint64_t mixInput(uint64_t h, Input const& i) { h ^= uint64_t(i.tick) * 4 + i.down + 2 * i.p2; return h * 1099511628211ull; }
static uint64_t hashInputs(std::vector<Input> const& v) {
    uint64_t h = 1469598103934665603ull;
    for (auto& i : v) h = mixInput(h, i);
    return h;
}

// Safe points are GD practice checkpoints used exactly the way a player uses
// practice mode: a stack in GD's own m_checkpointArray. Place one (createCheckpoint
// + storeCheckpoint, what placing a checkpoint does), respawn at the last one
// (resetLevel), delete the last one (removeCheckpoint, the X key). Nothing is ever
// added to or removed from GD's list behind its back. g_safe mirrors GD's list 1:1;
// if they ever disagree, safe points are abandoned for exact mode (known stable).
static bool g_ourStore = false;                     // lets our own storeCheckpoint calls through
static std::vector<CheckpointObject*> g_retired;   // unused; kept for teardown symmetry
static void releaseRetired() {
    for (auto cp : g_retired) cp->release();
    g_retired.clear();
}

// Practice mode is switched only through GD's own togglePracticeMode (like the
// pause-menu button), never by writing the flag.
static void setPractice(bool on) {
    if (g_pl && g_pl->m_isPracticeMode != on) g_pl->togglePracticeMode(on);
}

static bool mirrorOk() {
    auto arr = g_pl ? g_pl->m_checkpointArray : nullptr;
    if (!arr || arr->count() != g_safe.size()) return false;
    return g_safe.empty() || arr->lastObject() == g_safe.back().cp;
}

static void abandonSafePoints(std::string why) {
    g_exactReason = std::move(why);
    g_useSafe = false;
    g_failed.clear();   // results gathered with checkpoints can't be fully trusted
    for (auto& s : g_safe) s.cp->release();
    g_safe.clear();
    setPractice(false); // GD removes its own checkpoints when leaving practice mode
}

// delete the newest checkpoint, the way the X key does
static bool popSafe() {
    if (g_safe.empty()) return true;
    if (!g_pl || !g_pl->m_isPracticeMode || !mirrorOk()) { abandonSafePoints("GD's checkpoint list changed unexpectedly"); return false; }
    auto cp = g_safe.back().cp;
    g_pl->removeCheckpoint(false);
    g_safe.pop_back();
    bool ok = mirrorOk();
    cp->release();
    if (!ok) { abandonSafePoints("deleting the last checkpoint didn't behave as expected"); return false; }
    return true;
}
static std::vector<uint8_t> g_noSafe;   // ticks where checkpoints were found not to restore the game
static long long g_desyncs = 0;
static bool noSafeAt(int tick) { return tick >= 0 && (size_t)tick < g_noSafe.size() && g_noSafe[tick]; }
static void forbidSafe(int from, int to) {
    from = std::max(0, from);
    if (to < from) return;
    if ((size_t)to >= g_noSafe.size()) g_noSafe.resize(to + 1024, 0);
    for (int t = from; t <= to; ++t) g_noSafe[t] = 1;
}
static void clearSafeFrom(int tick) {
    while (!g_safe.empty() && g_safe.back().applied >= tick) if (!popSafe()) return;
}
static void clearAllSafe() {
    while (!g_safe.empty()) if (!popSafe()) return;
}

// place a checkpoint at the current moment, the way the practice-mode button does
static void pushSafeImpl(int tick);
static void pushSafe(int tick) {
    double t0 = now();
    pushSafeImpl(tick);
    g_timeSafe += now() - t0;
}
static void pushSafeImpl(int tick) {
    if (!g_pl || !g_pl->m_isPracticeMode || !g_useSafe) return;
    if (!g_safe.empty() && tick <= g_safe.back().tick) return;   // stack stays in time order
    if (g_safe.size() >= 3000) return;
    if (noSafeAt(tick)) return;
    if (!mirrorOk()) { abandonSafePoints("GD's checkpoint list changed unexpectedly"); return; }
    g_ourStore = true;
    g_checkpointsMade++;
    auto cp = g_pl->createCheckpoint();
    if (cp) g_pl->storeCheckpoint(cp);
    g_ourStore = false;
    if (!cp) return;
    cp->retain();
    auto extra = std::make_shared<SafeExtra>();
    captureExtra(*extra);
    g_safe.push_back(SafePoint{tick, g_job.lastBegin, cp, std::move(extra), g_job.next, g_job.appliedHash});
    g_safe.back().traceUntil = g_job.next < g_job.inputs.size() ? g_job.inputs[g_job.next].tick : INT_MAX;
    g_job.traceIdx = (int)g_safe.size() - 1;
    if (!mirrorOk()) abandonSafePoints("placing a checkpoint didn't behave as expected");
}

static bool heldAfter(std::vector<Input> const& in, int tick, bool p2 = false) {
    bool h = false;
    for (auto& i : in) { if (i.tick > tick) break; if (i.p2 == p2) h = i.down; }
    return h;
}

static int ctxClass(uint8_t c) {
    if (c & CTX_RING) return 0;
    if (c & CTX_HOLDMODE) return 1;
    if (c & CTX_ROBOT) return 2;
    if (c & CTX_GROUND) return 3;
    return 4;
}

static std::vector<uint8_t> g_ctx2;   // same as g_ctx, for player 2 in 2-player levels
static uint8_t playerCtx(PlayerObject* p) {
    uint8_t f = CTX_VALID;
    if (!p) return f;
    if (p->m_isOnGround) f |= CTX_GROUND;
    if (p->m_touchingRings && p->m_touchingRings->count() > 0) f |= CTX_RING;
    if (p->m_isShip || p->m_isDart) f |= CTX_HOLDMODE;
    if (p->m_isRobot) f |= CTX_ROBOT;
    if (p->m_isBird || p->m_isSwing) f |= CTX_AIRTAP;
    return f;
}
static void recordCtx(int tick) {
    if (tick < 0) return;
    if ((size_t)tick >= g_ctx.size()) g_ctx.resize(tick + 2048, 0);
    auto p = g_pl->m_player1;
    g_ctx[tick] = playerCtx(p);
    if (g_twoPlayer) {
        if ((size_t)tick >= g_ctx2.size()) g_ctx2.resize(tick + 2048, 0);
        g_ctx2[tick] = playerCtx(g_pl->m_player2);
    }
    if ((size_t)tick >= g_modeAt.size()) g_modeAt.resize(tick + 2048, 0);
    g_modeAt[tick] = 1 + (p->m_isShip ? 1 : p->m_isBall ? 2 : p->m_isBird ? 3 : p->m_isDart ? 4 :
                          p->m_isRobot ? 5 : p->m_isSpider ? 6 : p->m_isSwing ? 7 : 0);
}

static void click(bool down, bool p2 = false) {
    p2 = p2 && g_twoPlayer;
    g_internalClick = true;
    g_pl->GJBaseGameLayer::handleButton(down, 1, !p2);
    g_internalClick = false;
    (p2 ? g_job.held2 : g_job.held) = down;
}

// ---------------------------------------------------------------------------
// Simulation
// ---------------------------------------------------------------------------
static void startSimImpl(std::vector<Input> inputs, int changeTick, bool makeSafe);
static void startSim(std::vector<Input> inputs, int changeTick, bool makeSafe) {
    double t0 = now();
    startSimImpl(std::move(inputs), changeTick, makeSafe);
    g_job.changeTick = changeTick;
    g_timeReload += now() - t0;
}
static void startSimImpl(std::vector<Input> inputs, int changeTick, bool makeSafe) {
    (void)makeSafe;
    if (g_job.held) click(false);
    if (g_job.held2) click(false, true);
    g_job = SimJob{};
    g_job.active = true;
    g_job.inputs = std::move(inputs);
    g_job.makeSafe = g_useSafe && !g_verifying;
    g_sims++; g_simsWindow++;

    if (g_useSafe && !g_verifying) {
        // fingerprints of every prefix of the new input list
        std::vector<uint64_t> pre(g_job.inputs.size() + 1);
        pre[0] = 1469598103934665603ull;
        for (size_t i = 0; i < g_job.inputs.size(); ++i) pre[i + 1] = mixInput(pre[i], g_job.inputs[i]);
        auto matches = [&](SafePoint const& s) {
            size_t k = 0;
            while (k < g_job.inputs.size() && g_job.inputs[k].tick <= s.applied) ++k;
            return k == s.prefixCount && pre[k] == s.prefixHash;
        };
        // checkpoints made with different inputs are always the newest ones: delete
        // them newest-first, exactly like pressing X in practice mode
        while (g_useSafe && !g_safe.empty() && !matches(g_safe.back())) popSafe();
    }

    if (g_useSafe && !g_verifying) {
        setPractice(true);
        if (!g_safe.empty() && mirrorOk()) {
            auto& sp = g_safe.back();
            g_pl->resetLevel();                 // GD respawns at the last checkpoint
            if (sp.extra) restoreExtra(*sp.extra);
            int t = (int)g_pl->m_gameState.m_currentProgress;
            if (t == sp.tick) {
                // inputs up to sp.applied were already in GD's state at the checkpoint
                while (g_job.next < g_job.inputs.size() && g_job.inputs[g_job.next].tick <= sp.applied) g_job.next++;
                g_job.lastBegin = sp.applied;
                g_job.appliedHash = sp.prefixHash;
                if (heldAfter(g_job.inputs, sp.applied)) click(true);
                if (g_twoPlayer && heldAfter(g_job.inputs, sp.applied, true)) click(true, true);
                // check the respawn against what really happened after this point,
                // until either run's next input
                g_job.checkIdx = (int)g_safe.size() - 1;
                g_job.checkUntil = std::min(sp.traceUntil, g_job.next < g_job.inputs.size() ? g_job.inputs[g_job.next].tick : INT_MAX) - 1;
                return;
            }
            abandonSafePoints(fmt::format("checkpoint reload landed on tick {} instead of {}", t, sp.tick));
        } else if (!g_safe.empty()) {
            abandonSafePoints("GD's checkpoint list changed unexpectedly");
        } else {
            g_pl->resetLevel();                 // no checkpoints: GD respawns at the start
            g_job.next = 0;
            g_job.held = g_job.held2 = false;
            return;
        }
    }
    // normal mode from the start: the final check, exact mode, or after abandoning
    clearAllSafe();
    setPractice(false);
    g_pl->resetLevel();
    g_job.next = 0;
    g_job.held = g_job.held2 = false;
}

static void finish(Phase p, std::string msg) {
    g_phase = p;
    g_message = std::move(msg);
    g_job.active = false;
    solverMute(false);
}

// ----- candidate generation: mode/orb aware + learned offsets -----
static std::vector<Candidate> buildCandidates(int death) {
    int lo = g_T.empty() ? 1 : g_T.back().tick + 1;
    static constexpr int WIDEN_BACK[3] = {1, 3, 6};
    int back = (int)setting<int64_t>("search-back") * WIDEN_BACK[std::clamp(g_widenLevel, 0, 2)];
    int from = std::max(lo, death - back);
    // 2-player levels: inputs for the player that died come first, the other player's
    // inputs are tried too (its position can cause the death, e.g. a shared obstacle)
    bool diedP2 = g_twoPlayer && g_lastDeathP2;
    bool held = false;
    std::vector<uint8_t> const* ctxv = &g_ctx;
    bool curP2 = false;
    auto ctxAt = [&](int t) -> uint8_t { return (t >= 0 && (size_t)t < ctxv->size()) ? (*ctxv)[t] : 0; };

    std::vector<std::pair<long, Candidate>> scored;
    auto add = [&](long base, int t, std::vector<Input> in, uint8_t c) {
        int cls = ctxClass(c);
        int off = death - t;
        auto it = g_offsetWins[cls].find(off);
        long bonus = it == g_offsetWins[cls].end() ? 0 : std::min(it->second, 50) * (long)setting<int64_t>("learn-weight");
        for (auto& i : in) i.p2 = curP2;
        if (g_twoPlayer && curP2 != diedP2) base += 1000000L;  // the other player: last resort
        Candidate cand{std::move(in), cls, off};
        // 2-player: each player's inputs are independent, so a new input for one player
        // may go before the other player's latest inputs: merge it in, in tick order.
        if (g_mergeInputs && !g_T.empty() && cand.add.front().tick <= g_T.back().tick) {
            size_t j = 0;
            while (j < g_T.size() && g_T[j].tick <= cand.add.front().tick) ++j;
            std::vector<Input> rest(g_T.begin() + j, g_T.end());
            std::vector<Input> merged;
            std::merge(cand.add.begin(), cand.add.end(), rest.begin(), rest.end(), std::back_inserter(merged),
                       [](Input const& a, Input const& b) { return a.tick < b.tick; });
            cand.keep = (int)j;
            cand.add = std::move(merged);
        }
        scored.push_back({base - bonus, std::move(cand)});
    };

    // Try timings from the middle of the usual window outward (not the last
    // possible frame first): the learned typical offset per situation, else a third
    // of the search window. Edge-of-window timings become the last resort.
    bool center = setting<bool>("center-inputs");
    int pref[5];
    for (int k = 0; k < 5; ++k) {
        long total = 0;
        for (auto& [off, n] : g_offsetWins[k]) if (off < 1000) total += n;
        pref[k] = std::max(6, back / 3);
        if (total > 0) {
            long half = (total + 1) / 2, acc = 0;
            std::vector<std::pair<int, int>> v(g_offsetWins[k].begin(), g_offsetWins[k].end());
            std::sort(v.begin(), v.end());
            for (auto& [off, n] : v) { if (off >= 1000) continue; acc += n; if (acc >= half) { pref[k] = off; break; } }
        }
    }
    auto centered = [&](uint8_t c, int dist) { return center ? std::abs(dist - pref[ctxClass(c)]) : dist; };

    for (int pass = 0; pass < (g_twoPlayer && g_includeOther ? 2 : 1); ++pass) {
    curP2 = g_twoPlayer && (pass == 0 ? diedP2 : !diedP2);
    ctxv = curP2 ? &g_ctx2 : &g_ctx;
    held = false;
    int loP = 1;
    for (auto& i : g_T) if (i.p2 == curP2) { held = i.down; loP = i.tick + 1; }
    int fromP = g_twoPlayer ? std::max(loP, death - back) : from;
    for (int t = death - 1; t >= fromP; --t) {
        uint8_t c = ctxAt(t);
        int dist = centered(c, death - t);
        if (g_timeScale > 1 && (death - t) % g_timeScale != 0) dist += 50000;   // in-between ticks: after the coarse pass
        if (held) { add(((c & CTX_HOLDMODE) ? 0 : 1) * 100000L + dist, t, {{t, false}}, c); continue; }
        if (c & CTX_HOLDMODE) { add(dist, t, {{t, true}}, c); continue; }
        if ((c & CTX_ROBOT) && (c & CTX_GROUND)) {
            for (int len0 : {1, 4, 8, 14, 22, 30}) {
                int len = len0 == 1 ? 1 : len0 * g_timeScale;
                add(100000L + dist * 4 + len0, t, {{t, true}, {t + len, false}}, c);
            }
            continue;
        }
        bool useful = c & (CTX_RING | CTX_GROUND);
        int pri = (c & CTX_RING) ? 0 : (c & CTX_GROUND) ? 1 : 3;
        // A tap in mid-air (no orb) does nothing for cube/ball/spider/robot: skip it
        bool noOpTap = !(c & (CTX_RING | CTX_GROUND | CTX_AIRTAP)) && setting<bool>("prune-air-taps");
        if (!noOpTap) add(pri * 100000L + dist, t, {{t, true}, {t + 1, false}}, c);   // tap
        // hold: on an orb this is as important as a tap (dash orbs need a hold)
        add(((c & CTX_RING) ? 0 : useful ? 2 : 4) * 100000L + dist + ((c & CTX_RING) ? 1 : 0), t, {{t, true}}, c);
    }
    }
    curP2 = false;
    // Portal awareness: a death soon after a game-mode change is usually caused by how
    // the player entered it (height/speed coming out of the previous mode). Focus on the
    // inputs just before the portal: re-time them with bigger shifts, and try inserting
    // a short extra input before the portal.
    int portalWin = (int)setting<int64_t>("portal-window");
    if (portalWin > 0) {
        int T = -1;
        for (int t = death - 1; t > std::max(1, death - portalWin); --t) {
            if ((size_t)t < g_modeAt.size() && g_modeAt[t] && g_modeAt[t - 1] && g_modeAt[t] != g_modeAt[t - 1]) { T = t; break; }
        }
        if (T > 0) {
            int n2 = (int)g_T.size();
            for (int j = 0; j < n2; ++j) {
                if (g_T[j].tick < T - 90 || g_T[j].tick > T + 10) continue;
                int prevT = j > 0 ? g_T[j - 1].tick : 0;
                int nextT = j + 1 < n2 ? g_T[j + 1].tick : death;
                for (int d : {-2, 2, -4, 4, -6, 6, -10, 10, -16, 16, -24, 24}) {
                    int nt = g_T[j].tick + d;
                    if (nt <= prevT || nt >= nextT) continue;
                    Candidate c; c.keep = j;
                    c.add.push_back({nt, g_T[j].down, g_T[j].p2});
                    for (int k = j + 1; k < n2; ++k) c.add.push_back(g_T[k]);
                    c.cls = 4; c.offset = 2000 + d;
                    scored.push_back({300000L + std::abs(d) * 50L + std::abs(T - g_T[j].tick), std::move(c)});
                }
            }
            // insert a short press (blip) before the portal where the button is up
            for (int u = std::max(1, T - 60); u <= T; u += 3) {
                size_t j = 0; bool held2 = false;
                while (j < g_T.size() && g_T[j].tick <= u) { if (!g_T[j].p2) held2 = g_T[j].down; ++j; }
                if (held2) continue;
                int nextT = j < g_T.size() ? g_T[j].tick : death;
                for (int len : {2, 5, 9}) {
                    if (u + len >= nextT) continue;
                    Candidate c; c.keep = (int)j;
                    c.add.push_back({u, true}); c.add.push_back({u + len, false});
                    for (size_t k = j; k < g_T.size(); ++k) c.add.push_back(g_T[k]);
                    c.cls = 4; c.offset = 3000 + len;
                    scored.push_back({310000L + (T - u) * 20L + len, std::move(c)});
                }
            }
        }
    }

    // Local repair: re-time one of the last few committed inputs (e.g. the ship input
    // that left the player at the wrong height for the jumps that follow).
    int repairDepth = (int)setting<int64_t>("repair-depth") * (1 + 2 * g_widenLevel);
    int n = (int)g_T.size();
    static const std::vector<int> SHIFTS = {-1, 1, -2, 2, -3, 3, -5, 5, -8, 8, -12, 12};
    static const std::vector<int> SHIFTS_WIDE = {-1, 1, -2, 2, -3, 3, -5, 5, -8, 8, -12, 12, -18, 18, -26, 26, -36, 36};
    // Stuck here (wider search): also try leaving out one of the recent inputs
    // entirely (an orb/jump that was taken but shouldn't have been).
    if (g_widenLevel > 0) {
        for (int j = std::max(0, n - repairDepth); j < n; ++j) {
            if (!g_T[j].down) continue;
            int skip = (j + 1 < n && !g_T[j + 1].down && g_T[j + 1].p2 == g_T[j].p2) ? 2 : 1;      // press + its release
            Candidate c; c.keep = j;
            for (int k = j + skip; k < n; ++k) c.add.push_back(g_T[k]);
            if (c.add.empty()) c.add.push_back({std::max(j > 0 ? g_T[j - 1].tick + 1 : 1, death - 1), false});
            c.cls = 4; c.offset = 4000 + (n - j);
            scored.push_back({240000L + (n - j) * 500L, std::move(c)});
        }
    }
    for (int j = std::max(0, n - repairDepth); j < n; ++j) {
        int prevT = j > 0 ? g_T[j - 1].tick : 0;
        int nextT = j + 1 < n ? g_T[j + 1].tick : death;
        for (int d0 : (g_widenLevel > 0 ? SHIFTS_WIDE : SHIFTS)) {
            int d = d0 * g_timeScale;
            int nt = g_T[j].tick + d;
            if (nt <= prevT || nt >= nextT) continue;
            Candidate c;
            c.keep = j;
            c.add.push_back({nt, g_T[j].down, g_T[j].p2});
            for (int k = j + 1; k < n; ++k) c.add.push_back(g_T[k]);
            c.cls = 4; c.offset = 1000 + (n - j) * 100 + d;
            scored.push_back({250000L + (n - j) * 1000L + std::abs(d), std::move(c)});
        }
    }
    std::stable_sort(scored.begin(), scored.end(), [](auto& a, auto& b) { return a.first < b.first; });
    // Interleave the kinds of input (orb taps, ground taps, holds, re-timings, ...):
    // a few of the best of each kind in turn, so every kind gets an early try.
    int chunk = (int)setting<int64_t>("interleave");
    if (chunk > 0) {
        std::map<long, std::vector<std::pair<long, Candidate>>> byTier;
        for (auto& sc : scored) byTier[sc.first / 100000L].push_back(std::move(sc));
        std::vector<std::pair<long, Candidate>> mixed;
        bool any = true;
        std::map<long, size_t> pos;
        while (any) {
            any = false;
            for (auto& [tier, list] : byTier) {
                size_t& p = pos[tier];
                for (int k = 0; k < chunk && p < list.size(); ++k, ++p) { mixed.push_back(std::move(list[p])); any = true; }
            }
        }
        scored.swap(mixed);
    }
    std::vector<Candidate> out;
    out.reserve(scored.size());
    for (auto& s : scored) out.push_back(std::move(s.second));
    return out;
}

static std::vector<Input> candidateInputs(SearchFrame const& f, Candidate const& c) {
    std::vector<Input> test;
    if (c.keep < 0) test = f.base;
    else test.assign(f.base.begin(), f.base.begin() + std::min<size_t>(c.keep, f.base.size()));
    for (auto& i : c.add) test.push_back(i);
    return test;
}

static void startCandidate(SearchFrame& f, size_t ci) {
    auto test = candidateInputs(f, f.cands[ci]);
    g_testing = true;
    int from = f.cands[ci].add.front().tick;
    startSim(std::move(test), from, true);
    // measure how close it comes to hazards from the new input until the end of the lookahead
    g_job.clearFrom = from;
    g_job.clearTo = f.death + (int)setting<int64_t>("lookahead");
    // deaths are expected from the new input to the end of the lookahead: step finely there
    g_job.fineFrom = std::min(from, f.death) - 2;
    g_job.fineTo = f.death + (int)setting<int64_t>("lookahead") + 2;
}

// Kept distance: while searching, getting closer than this to a hazard counts as a
// death, so the solver corrects early (centred ship/wave, clean jumps) instead of
// only reacting at the last frame. Where that's impossible the distance for that
// stretch of the level is halved, down to 0 (= real hitboxes only).
static std::vector<uint8_t> g_softOff;   // ticks where passing close was found to be unavoidable
static float softMarginAt(int tick) {
    if (tick >= 0 && (size_t)tick < g_softOff.size() && g_softOff[tick]) return 0.f;
    return (float)setting<int64_t>("keep-distance");
}
static long long g_relaxes = 0;
static int SOFT_SAME = 1 << 30;   // (same-spot shortcut: measured, hurt clean flying; off)
static int g_relaxStreak = 0;     // distance searches in a row that failed
static bool g_softEarlyFirst = true;     // this many options all too close at the same spot = unavoidable
static int SOFT_TRIES = 200;   // most options tried to keep the distance before accepting a close pass
static void relaxSoft(int from, int to) {
    from = std::max(0, from);
    if (to < from) return;
    if ((size_t)to >= g_softOff.size()) g_softOff.resize(to + 1024, 0);
    for (int t = from; t <= to; ++t) g_softOff[t] = 1;
}

// Called by the game's collision pass (and the test level) with the distance from the
// player to the nearest hazard this tick.
static void solverClearance(int tick, float d, bool p2, bool flying) {
    if (!g_job.active || g_job.dead || g_job.wonAt >= 0) return;
    // kept distance only while flying (ship, wave, swing): that's where hugging the
    // walls looks wrong; cube-like modes pass close to spikes all the time
    if (flying && !g_verifying && d < softMarginAt(tick)) {
        g_job.dead = true; g_job.deathTick = tick; g_job.deadP2 = p2 && g_twoPlayer; g_job.softDeath = true;
        return;
    }
    if (tick < g_job.clearFrom || tick > g_job.clearTo) return;
    if (d < g_job.minClear) g_job.minClear = d;
}

// A copy of candidate ci with its new inputs shifted by d ticks (for the safety
// margin check). Empty if it can't be shifted (would collide with other inputs).
static std::vector<Input> shiftedVariant(SearchFrame const& f, size_t ci, int d) {
    auto const& c = f.cands[ci];
    if (c.keep >= 0) return {};
    int lo = f.base.empty() ? 0 : f.base.back().tick;
    std::vector<Input> test = f.base;
    for (auto in : c.add) { in.tick += d; if (in.tick <= lo || in.tick >= f.death) return {}; test.push_back(in); }
    return test;
}

// Backups in order: options with a safety margin first, then the ones that got furthest.
static void rankPartial(SearchFrame& f) {
    auto isRobust = [&](size_t ci) { return ci < f.robust.size() && f.robust[ci]; };
    std::stable_sort(f.partial.begin() + f.fbIdx, f.partial.end(), [&](auto& a, auto& b) {
        bool ra = isRobust(a.second), rb = isRobust(b.second);
        if (ra != rb) return ra;
        return a.first > b.first;
    });
}

static long long g_widens = 0;
static long long g_simsAtBest = 0;   // simulation count when the best progress last improved
static long long g_stuckSims = 1500; // this many simulations without progress = stuck
static void onSimDone();
static void tryNext() {
    while (!g_stack.empty()) {
        auto& f = g_stack.back();
        g_T = f.base;
        // Kept distance, cheaply: if a handful of options can't keep away from the
        // hazard here, passing close is part of the path. Drop the kept distance for
        // this stretch and simply carry on with the same inputs (no long search).
        bool sameSpot = f.softTried >= SOFT_SAME && f.softSame == f.softTried;
        if (f.softDeath && f.strongFound == 0 && (sameSpot || (int)f.idx >= SOFT_TRIES)) {
            // a very narrow part (failing again and again): skip the kept distance for
            // the next ~2.5 seconds instead of searching at every spot
            int extra = ++g_relaxStreak >= 3 ? 600 : 0;
            if (sameSpot) relaxSoft(f.death - 3, f.death + 3);   // just this close pass
            else relaxSoft(f.death - 3, f.death + (int)setting<int64_t>("lookahead") + extra);
            std::vector<Input> base = f.base;
            int from = f.death;
            g_stack.pop_back();
            g_T = base;
            g_lastSim.valid = false;
            g_relaxes++;
            g_testing = false;
            startSim(std::move(base), from, true);
            return;
        }
        if (!f.fallback) {
            // Dead end detection: candidates are tried most promising first; if the
            // first N got nowhere at all, the rest almost never do, so back out now.
            if (g_cutoff > 0 && f.partial.empty() && f.fbIdx == 0 && (int)f.idx >= g_cutoff) { f.idx = f.cands.size(); g_cutoffHit = true; }
            while (f.idx < f.cands.size()) {
                auto test = candidateInputs(f, f.cands[f.idx]);
                if (g_failed.count(hashInputs(test))) { f.idx++; continue; } // don't repeat known mistakes
                startCandidate(f, f.idx);
                return;
            }
            g_scanNoStrong++;
            // scanned everything: rank what's left by how far it got
            rankPartial(f);
            f.fallback = true;
        }
        if (f.fbIdx < f.partial.size()) {
            auto test = candidateInputs(f, f.cands[f.partial[f.fbIdx].second]);
            // The chosen option is usually the attempt that just ran: reuse its result
            // instead of replaying it (its checkpoints and context are already in place).
            if (setting<bool>("skip-resim") && g_lastSim.valid && g_lastSim.hash == hashInputs(test)) {
                g_lastSim.valid = false;
                g_job.inputs = std::move(test);
                g_job.deathTick = g_lastSim.deathTick;
                g_job.won = g_lastSim.won;
                g_job.dead = !g_lastSim.won;
                g_job.active = false;
                g_testing = true;
                onSimDone();
                return;
            }
            g_reSims++; g_fallbackTries++;
            startCandidate(f, f.partial[f.fbIdx].second);
            return;
        }
        if (f.idx < f.cands.size()) {     // ranked options used up: keep scanning where we stopped
            f.fallback = false;
            f.strongFound = 0; f.firstStrongIdx = -1;
            continue;
        }
        // Exhausted while keeping distance: drop it for this stretch and carry on.
        if (f.softDeath) {
            relaxSoft(f.death - 3, f.death + (int)setting<int64_t>("lookahead"));
            std::vector<Input> base = f.base;
            int from = f.death;
            g_stack.pop_back();
            g_T = base;
            g_lastSim.valid = false;
            g_relaxes++;
            g_testing = false;
            startSim(std::move(base), from, true);
            return;
        }
        // 2-player: before giving up, also try inputs for the player that didn't die
        // (its position can matter too). Options already tried are skipped instantly.
        if (g_twoPlayer && !f.otherTried) {
            f.otherTried = true;
            g_includeOther = true; g_lastDeathP2 = f.deathP2;
            std::vector<Input> saveT = g_T;
            g_T = f.base;
            f.cands = buildCandidates(f.death);
            g_T = saveT;
            g_includeOther = false;
            f.idx = 0; f.partial.clear(); f.fbIdx = 0; f.fallback = false; f.strongFound = 0; f.firstStrongIdx = -1; f.robust.clear();
            continue;
        }
        // Nothing here got past the death: before giving up on this decision, look
        // again with a wider net (further back, more re-timings, dropping inputs).
        if (f.widen < 2 && setting<bool>("widen-when-stuck") && g_sims - g_simsAtBest >= g_stuckSims) {
            f.widen++;
            g_widenLevel = f.widen;
            std::vector<Input> saveT = g_T;
            g_T = f.base;
            g_lastDeathP2 = f.deathP2;
            f.cands = buildCandidates(f.death);
            g_T = saveT;
            g_widenLevel = 0;
            f.idx = 0; f.partial.clear(); f.fbIdx = 0; f.fallback = false; f.strongFound = 0; f.firstStrongIdx = -1; f.robust.clear();
            g_widens++;
            continue;
        }
        g_stack.pop_back();
        g_pops++;
        if (g_stack.empty()) break;
        g_stack.back().fbIdx++;           // children are always started from the ranked list
    }
    // Out of options. If the dead-end cut-off skipped anything, this pass wasn't
    // exhaustive: loosen the cut-off 3x and search again, keeping everything learned
    // (known dead ends, timing statistics). Only an exhaustive pass can give up.
    if (g_cutoff > 0 && g_cutoffHit) {
        g_cutoff *= 3;
        if (g_cutoff > 400) g_cutoff = 0;
        g_cutoffHit = false;
        g_passes++;
        g_T.clear();
        g_testing = false;
        startSim({}, 0, true);
        return;
    }
    finish(Phase::Failed, fmt::format("No solution found. Best: {}%", g_bestPercent));
}

static void pushFrame(int death) {
    g_frames++;
    SearchFrame f;
    f.death = death;
    f.committedBefore = g_T.size();
    f.base = g_T;
    f.deathP2 = g_lastDeathP2 = g_job.deadP2;
    f.softDeath = g_job.softDeath;
    f.cands = buildCandidates(death);
    // Too close to a wall (not a real death): steering away needs an earlier
    // correction, so try the earliest inputs first.
    if (f.softDeath && g_softEarlyFirst)
        std::stable_sort(f.cands.begin(), f.cands.end(), [](Candidate const& a, Candidate const& b) {
            if ((a.keep >= 0) != (b.keep >= 0)) return a.keep < 0;
            return a.add.front().tick < b.add.front().tick;
        });
    g_stack.push_back(std::move(f));
    tryNext();
}

// ----- timing polish: after a verified solve, move each input to the middle of
// the range of frames where the whole level still passes, so the macro isn't
// frame-perfect where it doesn't have to be. Every change is a full replay. -----
struct Polish {
    bool on = false;
    std::vector<Input> cur;     // always a version that passed from the start
    size_t i = 0;
    int side = -1, d = -1, lo = 0, hi = 0, replays = 0, moved = 0;
};
static Polish g_polish;
#define POLISH_RANGE (4 * g_timeScale)

static void polishDone() {
    g_polish.on = false;
    g_verifying = false;
    g_result = g_polish.cur;
    g_bestInputs = g_polish.cur;
    finish(Phase::Done, fmt::format("Solved & verified 100%! {} inputs ({} re-timed for safety), {} simulations.",
        g_result.size(), g_polish.moved, g_sims));
}

// Start the next test replay, or move on / finish. Returns after starting a sim or finishing.
static void polishNext() {
    auto& P = g_polish;
    int budget = (int)setting<int64_t>("polish-replays");
    while (P.i < P.cur.size()) {
        if (P.replays >= budget) { polishDone(); return; }
        if (P.side != 0 && std::abs(P.d) <= POLISH_RANGE) {
            auto v = P.cur;
            v[P.i].tick += P.d;
            bool okOrder = v[P.i].tick > 0 && (P.i == 0 || v[P.i].tick > v[P.i - 1].tick) && (P.i + 1 >= v.size() || v[P.i].tick < v[P.i + 1].tick);
            if (okOrder) { P.replays++; g_verifying = true; startSim(std::move(v), 0, false); return; }
        }
        // this side is finished
        if (P.side == -1) { P.side = 1; P.d = 1; continue; }
        // both sides measured: move to the middle of the passing range
        int c = (P.lo + P.hi) / 2;
        if (c != 0) { P.cur[P.i].tick += c; P.moved++; }
        P.cur[P.i].early = c - P.lo;
        P.cur[P.i].late = P.hi - c;
        P.i++; P.side = -1; P.d = -1; P.lo = P.hi = 0;
    }
    polishDone();
}

static void polishResult(bool passed) {
    auto& P = g_polish;
    if (passed) {
        if (P.side == -1) P.lo = P.d; else P.hi = P.d;
        P.d += P.side;
    } else {
        P.d = P.side * (POLISH_RANGE + 1);   // stop this side
    }
    polishNext();
}

static void onSimDone() {
    if (g_job.desync && g_job.checkIdx >= 0 && (size_t)g_job.checkIdx < g_safe.size()) {
        // Respawning at this safe point didn't restore the game exactly (a trigger's
        // state GD's checkpoint doesn't keep). Drop it, never place one in this
        // stretch again, and run the same attempt from the previous good one.
        int bad = g_safe[(size_t)g_job.checkIdx].tick;
        int interval = std::max(1, (int)setting<int64_t>("safe-interval"));
        forbidSafe(bad - interval, bad + interval);
        while (g_safe.size() > (size_t)g_job.checkIdx) if (!popSafe()) break;
        g_desyncs++;
        g_lastSim.valid = false;
        SimJob saved = g_job;
        g_sims--;   // the rerun is the same attempt
        startSim(std::move(saved.inputs), saved.changeTick, saved.makeSafe);
        g_job.clearFrom = saved.clearFrom; g_job.clearTo = saved.clearTo;
        g_job.fineFrom = saved.fineFrom; g_job.fineTo = saved.fineTo;
        return;
    }
    if (g_polish.on) {
        if (g_sims >= setting<int64_t>("max-sims")) { polishDone(); return; }
        polishResult(g_job.won && !g_job.dead);
        return;
    }
    if (g_sims >= setting<int64_t>("max-sims")) {
        finish(Phase::Failed, fmt::format("Simulation limit reached. Best: {}%", g_bestPercent));
        return;
    }
    if (g_verifying) {
        g_verifying = false;
        if (g_job.won) {
            g_result = g_T;
            if (setting<int64_t>("polish-replays") > 0 && !g_T.empty()) {
                g_polish = Polish{};
                g_polish.on = true;
                g_polish.cur = g_T;
                polishNext();
                return;
            }
            finish(Phase::Done, fmt::format("Solved & verified 100%! {} inputs, {} simulations.", g_T.size(), g_sims));
            return;
        }
        g_exactReason = fmt::format("checkpoint run passed but the full replay died at tick {}", g_job.deathTick);
        // Safe points drifted (practice respawn wasn't exact on this level): results
        // gathered with them can't be trusted, so restart the search in exact mode.
        // Learned timing offsets are kept; remembered "mistakes" are not.
        g_useSafe = false;
        clearAllSafe();
        g_failed.clear();
        g_T.clear();
        g_stack.clear();
        g_testing = false;
        startSim({}, 0, true);
        return;
    }
    int look = (int)setting<int64_t>("lookahead");
    if (g_testing) {
        g_testing = false;
        auto& f = g_stack.back();
        size_t ci = f.fallback ? f.partial[f.fbIdx].second : f.idx;
        auto& cand = f.cands[ci];
        bool improved = g_job.won || g_job.deathTick > f.death;
        bool strong = g_job.won || g_job.deathTick > f.death + look;
        int margin = (int)setting<int64_t>("safety-margin");
        if (!f.fallback && f.checkCi >= 0) {
            // result of a safety-margin check: the option shifted by +-margin ticks
            if (!strong) { f.checkCi = -1; f.idx++; tryNext(); return; }       // too precise: stays a backup
            if (++f.checkStep < 2) {
                auto v = shiftedVariant(f, (size_t)f.checkCi, +margin);
                if (!v.empty()) { g_testing = true; startSim(std::move(v), 0, true); return; }
                f.checkCi = -1; f.idx++; tryNext(); return;
            }
            if (f.robust.size() < f.cands.size()) f.robust.resize(f.cands.size(), 0);
            f.robust[(size_t)f.checkCi] = 1;
            f.checkCi = -1;
            strong = true;
            ci = f.idx;
            // fall through: counts as a working option
        } else if (!f.fallback) {
            // Don't commit to the first option that works: collect a few working
            // options, then continue with the one that survives longest (others
            // stay ranked as backups). Avoids greedy traps where an early choice
            // "works" but leaves the player in a bad state for what follows.
            // Working options are ranked by how far they stay from hazards (clean,
            // not hugging spikes), the rest by how far they got.
            float comfort = (float)setting<int64_t>("comfort-distance");
            int clearScore = (int)(std::clamp(g_job.minClear, 0.f, std::max(comfort, 0.f)) * 100.f);
            if (improved) f.partial.push_back({g_job.won ? INT_MAX : strong ? 1000000000 + clearScore : g_job.deathTick, ci});
            else if (!g_job.softDeath) g_failed.insert(hashInputs(g_job.inputs));
            if (f.softDeath && strong) g_relaxStreak = 0;
            if (f.softDeath) {
                f.softTried++;
                if (g_job.softDeath && std::abs(g_job.deathTick - f.death) <= 2) f.softSame++;
            }
            // Safety margin: before counting it as working, check it still works a few
            // frames earlier and later, so the macro isn't frame-perfect everywhere.
            // (re-timed / merged options can't be shifted this way: they count as normal)
            if (strong && !g_job.won && margin > 0 && f.cands[ci].keep < 0) {
                auto v = shiftedVariant(f, ci, -margin);
                if (!v.empty()) { f.checkCi = (int)ci; f.checkStep = 0; g_testing = true; startSim(std::move(v), 0, true); return; }
                f.idx++; tryNext(); return;                                        // can't shift: too tight, backup only
            }
        }
        if (!f.fallback) {
            bool comfy = false;
            if (strong) {
                f.strongFound++; g_strongEvents++; g_scanToStrong += (long long)f.idx + 1;
                if (f.firstStrongIdx < 0) f.firstStrongIdx = (int)f.idx;
                comfy = g_job.minClear >= (float)setting<int64_t>("comfort-distance");
            }
            f.idx++;
            int want = std::max(1, (int)setting<int64_t>("choices"));
            int clean = (int)setting<int64_t>("clean-choices");
            if (clean > 0 && f.firstStrongIdx >= 0) want = std::max(want, clean);
            // stop collecting when: a win, an option with comfortable room, enough working
            // options, or a while past the first working one (bounded extra cost)
            bool enough = f.strongFound >= want || comfy ||
                          (f.firstStrongIdx >= 0 && (int)f.idx - f.firstStrongIdx > 4 * want + 8);
            if (g_job.won || (f.strongFound > 0 && enough)) {
                // enough working options: rank the untried ones, best first
                rankPartial(f);
                f.fallback = true;
            }
            tryNext();
            return;
        }
        if (!improved) { f.fbIdx++; tryNext(); return; }
        g_offsetWins[cand.cls][cand.offset]++;   // learn what timing worked here
        g_T = g_job.inputs;                      // exactly the inputs that just worked
    }
    if (g_job.won) { g_verifying = true; startSim(g_T, 0, false); return; }
    pushFrame(g_job.deathTick);
}

static void stepSolver(double budgetSec) {
    double start = now();
    struct TotalTimer { double s; ~TotalTimer() { g_timeTotal += now() - s; } } totalTimer{start};
    int batch = (int)setting<int64_t>("ticks-per-batch");
    int fast = std::max(batch, std::min((int)setting<int64_t>("fast-batch"), g_gdStepCap));
    int interval = (int)setting<int64_t>("safe-interval");
    while (g_phase == Phase::Solving && now() - start < budgetSec) {
        if (!g_job.active) break;
        int before = (int)g_pl->m_gameState.m_currentProgress;
        // big steps, except where this attempt is expected to die (exact death ticks
        // and little wasted simulation after a death)
        int steps = fast;
        if (before >= g_job.fineFrom && before <= g_job.fineTo) steps = batch;
        else if (before < g_job.fineFrom) steps = std::min(steps, std::max(1, g_job.fineFrom - before));
        if (g_job.makeSafe) steps = std::max(1, std::min(steps, interval - (before % interval)));
        double t0 = now();
        g_stepping = true;
        g_pl->update(steps / 240.f);
        g_stepping = false;
        g_timePhysics += now() - t0;
        g_updateCalls++;
        g_updateTicks += std::max(0, (int)g_pl->m_gameState.m_currentProgress - before);
        int tick = (int)g_pl->m_gameState.m_currentProgress;
        g_ticksSimulated += std::max(0, tick - before);
        // GD may run fewer ticks per call than asked: remember its limit
        if (tick > before && tick - before < steps && !g_job.dead && !g_pl->m_levelEndAnimationStarted && steps > batch)
            g_gdStepCap = std::max(batch, tick - before);
        if (tick == g_lastTick) {
            if (++g_stallBatches > 2000) { finish(Phase::Failed, fmt::format("The level stopped advancing at tick {} ({}%).", tick, g_pl->getCurrentPercentInt())); return; }
        } else { g_stallBatches = 0; g_lastTick = tick; }
        if (g_pl->getCurrentPercent() >= 100.f || g_job.wonAt >= 0) g_job.won = true;

        if (g_wantSafeAt >= 0 && !g_job.dead && !g_job.won && !g_pl->m_levelEndAnimationStarted)
            pushSafe(tick);
        g_wantSafeAt = -1;
        if (g_pl->m_levelEndAnimationStarted) g_job.won = true;
        // a death anywhere in this step beats reaching the end afterwards
        // (the simulated player keeps moving after dying, so it can still "finish")
        if (g_job.dead) g_job.won = false;
        if (!g_job.dead && !g_job.won) continue;

        g_job.active = false;
        g_lastSim = LastSim{hashInputs(g_job.inputs), !g_verifying, g_job.dead ? g_job.deathTick : tick, g_job.won};
        int reached = g_job.dead ? g_job.deathTick : tick;
        if (reached > g_bestTick) { g_simsAtBest = g_sims; g_bestTick = reached; g_bestPercent = g_pl->getCurrentPercentInt(); g_bestInputs = g_job.inputs; }
        onSimDone();
    }
}

// ---------------------------------------------------------------------------
// Callbacks the game hooks forward to (kept here so tests run the same logic)
// ---------------------------------------------------------------------------
static bool solverActive() { return g_pl && g_phase == Phase::Solving && g_job.active; }

// before GD processes a physics tick: apply this tick's inputs
static void solverTickBegin(int tick) {
    g_job.lastBegin = tick;
    auto& in = g_job.inputs;
    while (g_job.next < in.size() && in[g_job.next].tick <= tick) {
        g_job.appliedHash = mixInput(g_job.appliedHash, in[g_job.next]);
        auto const& ip = in[g_job.next++];
        click(ip.down, ip.p2);
    }
}

// after GD processed a physics tick: remember the situation, request safe points
static void solverTickEnd(int tick) {
    recordCtx(tick);
    if (!g_job.dead && (g_job.traceIdx >= 0 || g_job.checkIdx >= 0)) {
        if (g_job.traceIdx >= 0 && (size_t)g_job.traceIdx < g_safe.size()) {
            auto& sp = g_safe[(size_t)g_job.traceIdx];
            if (tick > sp.tick && tick < sp.traceUntil - 1 && (int)sp.trace.size() < TRACE_LEN) sp.trace.push_back({tick, stateSnapshot()});
            else if (tick > sp.tick) g_job.traceIdx = -1;
        }
        if (g_job.checkIdx >= 0 && (size_t)g_job.checkIdx < g_safe.size() && tick <= g_job.checkUntil) {
            auto const& tr = g_safe[(size_t)g_job.checkIdx].trace;
            // compare at the last recorded tick this run reaches before its inputs differ:
            // a difference that fades out is harmless; one that's still there is a real desync
            int lastT = INT_MIN;
            for (auto const& e : tr) if (e.first <= g_job.checkUntil) lastT = e.first;
            for (auto const& [t, snap] : tr) {
                if (t != tick || t != lastT) continue;
                auto now = stateSnapshot();
                for (int k = 0; k < 4; ++k)
                    if (std::abs(now[k] - snap[k]) > 1e-3f) { g_job.desync = true; g_job.dead = true; g_job.deathTick = tick; break; }
                break;
            }
        }
    }
    if (!g_job.dead && g_job.wonAt < 0 && (g_pl->m_levelEndAnimationStarted || g_pl->getCurrentPercent() >= 100.f))
        g_job.wonAt = tick;
    int interval = (int)setting<int64_t>("safe-interval");
    if (!g_job.dead && g_job.makeSafe && g_useSafe && !g_job.held && !g_job.held2 && interval > 0 && tick % interval == 0 &&
        (g_safe.empty() || g_safe.back().tick < tick))
        g_wantSafeAt = tick;
}

static void solverPlayerDied(int tick, bool p2) {
    if (g_job.wonAt >= 0) return;   // already finished in this step: a later "death" doesn't count
    if (g_job.active && !g_job.dead) { g_job.dead = true; g_job.deathTick = tick; g_job.deadP2 = p2; }
}
