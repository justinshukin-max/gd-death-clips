// AutoSolver core: the search/solver logic, written against the small part of
// GD's API it needs. Included by main.cpp (real game) and by tests/ (a fake
// level), so the exact same code is what gets tested.
#pragma once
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
};

enum CtxFlags : uint8_t { CTX_GROUND = 1, CTX_RING = 2, CTX_HOLDMODE = 4, CTX_ROBOT = 8, CTX_VALID = 16 };

// applied = last tick whose inputs had been fed to GD when the checkpoint was taken.
// Recorded from what the input hook actually saw, so it doesn't depend on whether
// GD bumps its tick counter before or after a physics step.
// prefixCount/prefixHash fingerprint the exact inputs already applied, so a safe
// point is only reused by an attempt whose inputs are identical up to that point.
struct SafePoint {
    int tick; int applied; CheckpointObject* cp; std::shared_ptr<SafeExtra> extra;
    size_t prefixCount = 0; uint64_t prefixHash = 0;
};

struct SimJob {
    bool active = false;
    std::vector<Input> inputs;
    size_t next = 0;
    bool held = false, dead = false, won = false;
    int deathTick = 0;
    bool makeSafe = true;
    int lastBegin = INT_MIN;   // last tick passed to solverTickBegin
    uint64_t appliedHash = 1469598103934665603ull;   // fingerprint of inputs[0..next)
};

struct Candidate { std::vector<Input> add; int cls = 0; int offset = 0; };

struct SearchFrame {
    int death;
    std::vector<Candidate> cands;
    size_t idx = 0;                 // scanning position in cands
    size_t committedBefore = 0;
    // candidates that got further than this death but not by the full lookahead:
    // kept so multi-input sequences (jump then orb, ship flying) can be built step by step
    std::vector<std::pair<int, size_t>> partial;   // (death tick reached, cand index)
    bool fallback = false;
    size_t fbIdx = 0;
};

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

static double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static uint64_t mixInput(uint64_t h, Input const& i) { h ^= uint64_t(i.tick) * 2 + i.down; return h * 1099511628211ull; }
static uint64_t hashInputs(std::vector<Input> const& v) {
    uint64_t h = 1469598103934665603ull;
    for (auto& i : v) { h ^= uint64_t(i.tick) * 2 + i.down; h *= 1099511628211ull; }
    return h;
}

// Safe points follow the pattern of the Practice Checkpoint Permanence mod:
// createCheckpoint() only (no storeCheckpoint, so nothing is added to the level),
// put into m_checkpointArray just for the duration of a resetLevel(), and simply
// released when no longer needed. Adding/removing physical checkpoint objects
// behind GD's back is what left freed objects in the level (visibility crash).
static std::vector<CheckpointObject*> g_retired;   // unused now; kept for teardown symmetry
static void clearSafeFrom(int tick) {
    while (!g_safe.empty() && g_safe.back().applied >= tick) { g_safe.back().cp->release(); g_safe.pop_back(); }
}
static void releaseRetired() {
    for (auto cp : g_retired) cp->release();
    g_retired.clear();
}
static void clearAllSafe() { clearSafeFrom(INT_MIN); }

// Practice mode is switched only through GD's own togglePracticeMode (like the
// pause-menu button), never by writing the flag: the toggle also sets up and tears
// down the practice-mode objects GD's code expects.
static void setPractice(bool on) {
    if (g_pl && g_pl->m_isPracticeMode != on) g_pl->togglePracticeMode(on);
}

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
        if (makeSafe) {
            // drop safe points made with different inputs (e.g. after backtracking)
            std::vector<SafePoint> keep;
            for (auto& s : g_safe) { if (matches(s)) keep.push_back(s); else s.cp->release(); }
            g_safe.swap(keep);
            if (!g_safe.empty()) sp = &g_safe.back();   // newest point with identical inputs so far
        } else {
            for (auto& s : g_safe) if (matches(s)) sp = &s;
        }
        (void)changeTick;
    }

    g_pl->m_checkpointArray->removeAllObjects();
    if (sp) {
        setPractice(true);                             // checkpoints only load in practice mode
        g_pl->m_checkpointArray->addObject(sp->cp);   // only while GD respawns from it
        g_pl->resetLevel();
        g_pl->m_checkpointArray->removeObject(sp->cp);
        if (sp->extra) restoreExtra(*sp->extra);
        int t = (int)g_pl->m_gameState.m_currentProgress;
        if (t == sp->tick) {
            // inputs up to sp->applied were already in GD's state at the checkpoint
            while (g_job.next < g_job.inputs.size() && g_job.inputs[g_job.next].tick <= sp->applied) g_job.next++;
            g_job.lastBegin = sp->applied;
            g_job.appliedHash = sp->prefixHash;
            if (heldAfter(g_job.inputs, sp->applied)) click(true);
            return;
        }
        g_exactReason = fmt::format("checkpoint reload landed on tick {} instead of {}", t, sp->tick);
        // checkpoint restore not tick-exact here -> exact (slower) mode from now on;
        // earlier "mistakes" may have come from bad restores, so forget them
        g_useSafe = false;
        clearAllSafe();
        g_failed.clear();
        g_pl->m_checkpointArray->removeAllObjects();
    }
    // From the start. With safe points on, the level stays in practice mode and an
    // empty checkpoint list makes GD respawn at the start; the final check
    // (g_verifying) and exact mode run in normal mode.
    setPractice(g_useSafe && !g_verifying);
    if (makeSafe) clearAllSafe();
    g_pl->resetLevel();
    g_job.next = 0;
    g_job.held = false;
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

static void startCandidate(SearchFrame& f, size_t ci) {
    auto test = g_T;
    for (auto& i : f.cands[ci].add) test.push_back(i);
    g_testing = true;
    startSim(std::move(test), f.cands[ci].add.front().tick, true);
}

static void tryNext() {
    while (!g_stack.empty()) {
        auto& f = g_stack.back();
        g_T.resize(f.committedBefore);
        if (!f.fallback) {
            while (f.idx < f.cands.size()) {
                auto test = g_T;
                for (auto& i : f.cands[f.idx].add) test.push_back(i);
                if (g_failed.count(hashInputs(test))) { f.idx++; continue; } // don't repeat known mistakes
                startCandidate(f, f.idx);
                return;
            }
            // nothing got the full lookahead: use the ones that got furthest, best first
            std::stable_sort(f.partial.begin(), f.partial.end(), [](auto& a, auto& b) { return a.first > b.first; });
            f.fallback = true;
            f.fbIdx = 0;
        }
        if (f.fbIdx < f.partial.size()) {
            startCandidate(f, f.partial[f.fbIdx].second);
            return;
        }
        g_stack.pop_back();
        if (g_stack.empty()) break;
        auto& parent = g_stack.back();
        if (parent.fallback) parent.fbIdx++; else parent.idx++;
    }
    finish(Phase::Failed, fmt::format("No solution found. Best: {}%", g_bestPercent));
}

static void pushFrame(int death) {
    SearchFrame f;
    f.death = death;
    f.committedBefore = g_T.size();
    f.cands = buildCandidates(death);
    g_stack.push_back(std::move(f));
    tryNext();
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
        if (f.fallback ? !improved : !strong) {
            if (!f.fallback) {
                if (improved) f.partial.push_back({g_job.deathTick, ci});
                else g_failed.insert(hashInputs(g_job.inputs));
                f.idx++;
            } else {
                f.fbIdx++;
            }
            tryNext();
            return;
        }
        g_offsetWins[cand.cls][cand.offset]++;   // learn what timing worked here
        for (auto& i : cand.add) g_T.push_back(i);
    }
    if (g_job.won) { g_verifying = true; startSim(g_T, 0, false); return; }
    pushFrame(g_job.deathTick);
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
        g_pl->update(steps / 240.f);
        g_stepping = false;
        int tick = (int)g_pl->m_gameState.m_currentProgress;
        if (tick == g_lastTick) {
            if (++g_stallBatches > 2000) { finish(Phase::Failed, fmt::format("The level stopped advancing at tick {} ({}%).", tick, g_pl->getCurrentPercentInt())); return; }
        } else { g_stallBatches = 0; g_lastTick = tick; }
        if (g_pl->getCurrentPercent() >= 100.f) g_job.won = true;

        if (g_wantSafeAt >= 0 && !g_job.dead && !g_job.won && !g_pl->m_levelEndAnimationStarted) {
            if (auto cp = g_pl->createCheckpoint()) {
                cp->retain();
                auto extra = std::make_shared<SafeExtra>();
                captureExtra(*extra);
                // keep g_safe sorted by tick (a restored run may add points after older ones)
                SafePoint np{tick, g_job.lastBegin, cp, std::move(extra), g_job.next, g_job.appliedHash};
                auto pos = std::upper_bound(g_safe.begin(), g_safe.end(), tick, [](int t, SafePoint const& a) { return t < a.tick; });
                g_safe.insert(pos, std::move(np));
            }
        }
        g_wantSafeAt = -1;
        if (g_pl->m_levelEndAnimationStarted) g_job.won = true;
        // a death anywhere in this step beats reaching the end afterwards
        // (the simulated player keeps moving after dying, so it can still "finish")
        if (g_job.dead) g_job.won = false;
        if (!g_job.dead && !g_job.won) continue;

        g_job.active = false;
        int reached = g_job.dead ? g_job.deathTick : tick;
        if (reached > g_bestTick) { g_bestTick = reached; g_bestPercent = g_pl->getCurrentPercentInt(); }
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
        click(in[g_job.next++].down);
    }
}

// after GD processed a physics tick: remember the situation, request safe points
static void solverTickEnd(int tick) {
    recordCtx(tick);
    int interval = (int)setting<int64_t>("safe-interval");
    if (!g_job.dead && g_job.makeSafe && !g_job.held && interval > 0 && tick % interval == 0 &&
        g_safe.size() < 20000 &&
        std::none_of(g_safe.begin(), g_safe.end(), [&](SafePoint const& s) { return s.tick == tick && s.prefixCount == g_job.next && s.prefixHash == g_job.appliedHash; }))
        g_wantSafeAt = tick;
}

static void solverPlayerDied(int tick) {
    if (g_job.active && !g_job.dead) { g_job.dead = true; g_job.deathTick = tick; }
}
