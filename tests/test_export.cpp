// Tests the real exporters (src/export.inl): writes .json/.gdr/.gdr2 for a test
// macro, reads .gdr2 back with libGDR, and leaves .json/.gdr for an independent
// Python check (tests/check_exports.py).
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include <gdr/gdr.hpp>
#include <slc/formats/v3.hpp>
#include <sstream>
#include <variant>

namespace fmt { using std::format; }

struct Input { int tick; bool down; bool p2 = false; int early = -1, late = -1; };
static std::vector<Input> g_result;
static std::string g_name = "Test \"Level\" \\ with ünicode\nand newline";
static std::string levelName() { return g_name; }
static int levelID() { return 128; }

#include "../src/export.inl"
#include "../src/import.inl"
#include <random>

static void writeFile(const char* path, std::string const& s) { std::ofstream(path, std::ios::binary) << s; }
static void writeFile(const char* path, std::vector<uint8_t> const& b) {
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(b.data()), b.size());
}

int main(int argc, char** argv) {
    {   // .slc (Silicate v3, for Antic's Counter): written by the slc library, read back by it
        auto saved = g_result;
        g_result = {{10, true}, {11, false}, {50, true, true}, {50, true}, {300, false}, {301, false, true}};
        auto d = exportSlc();
        bool ok = false; size_t n = 0;
        if (d) {
            std::string str(d->begin(), d->end());
            std::istringstream in(str, std::ios::binary);
            auto rep = slc::v3::Replay<>::read(in);
            if (rep) {
                ok = rep->m_meta.m_tps == 240.0 && rep->m_atoms.count() == 1;
                std::vector<std::tuple<uint64_t, bool, bool>> got;
                for (auto& atom : rep->m_atoms.m_atoms)
                    std::visit([&](auto& a) {
                        if constexpr (requires { a.m_actions; })
                            for (auto& act : a.m_actions) got.push_back({act.m_frame, act.m_holding, act.m_player2});
                    }, atom);
                n = got.size();
                std::vector<std::tuple<uint64_t, bool, bool>> want = {{9, true, false}, {10, false, false}, {49, true, true}, {49, true, false}, {299, false, false}, {300, false, true}};   // Silicate frames = GD tick - 1
                ok = ok && got == want;
            }
        }
        std::printf("%s .slc export reads back with Silicate frame numbering (tick - 1) (%zu actions)\n", ok ? "PASS" : "FAIL", n);
        g_result = saved;
    }

    {   // timing windows go into the .json in the Precision Counter's format
        auto saved = g_result;
        g_result = {{10, true, false, 3, 5}, {11, false}};
        auto js = exportJson();
        std::printf("%s windows exported for the Precision Counter\n",
            (js.find("\"window\": [3, 5]") != std::string::npos && js.find("\"down\": false}") != std::string::npos) ? "PASS" : "FAIL");
        auto r = macroimport::importMacro(std::vector<uint8_t>(js.begin(), js.end()));
        std::printf("%s .json with windows still imports (%zu inputs)\n", (r.error.empty() && r.inputs.size() == 2) ? "PASS" : "FAIL", r.inputs.size());
        g_result = saved;
    }

    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const char* dir = argc > 1 ? argv[1] : ".";
    int fails = 0;
    // build a macro with >65535 inputs too, to hit the large-array msgpack path
    for (int big = 0; big < 2; ++big) {
        g_result.clear();
        int n = big ? 70000 : 37;
        for (int i = 0; i < n; ++i) g_result.push_back({i * 7 + 3, i % 2 == 0});
        std::string suffix = big ? "_big" : "";
        writeFile((std::string(dir) + "/out" + suffix + ".json").c_str(), exportJson());
        writeFile((std::string(dir) + "/out" + suffix + ".gdr").c_str(), exportGdr1());
        auto g2 = exportGdr2();
        if (!g2) { std::printf("[FAIL] gdr2 export returned an error\n"); fails++; continue; }
        writeFile((std::string(dir) + "/out" + suffix + ".gdr2").c_str(), *g2);
        // read back with libGDR
        auto res = AutoSolverReplay::importData(std::span<uint8_t>(g2->data(), g2->size()));
        if (res.isErr()) { std::printf("[FAIL] libGDR could not read our .gdr2: %s\n", res.unwrapErr().c_str()); fails++; continue; }
        auto r = res.unwrap();
        bool ok = r.inputs.size() == g_result.size() && r.levelInfo.id == 128 && r.levelInfo.name == g_name &&
                  r.gameVersion == 22091 && r.framerate == 240.0 && r.botInfo.name == "AutoSolver";
        for (size_t i = 0; ok && i < g_result.size(); ++i)
            ok = r.inputs[i].frame == (uint64_t)g_result[i].tick && r.inputs[i].down == g_result[i].down &&
                 r.inputs[i].button == 1 && (bool)r.inputs[i].player2 == g_result[i].p2;
        std::printf("[%s] .gdr2 (%d inputs) round-trips through libGDR importData\n", ok ? "PASS" : "FAIL", n);
        if (!ok) fails++;
    }
    // ---- importer: round-trips, conversions, and hostile files ----
    g_result.clear();
    for (int i = 0; i < 500; ++i) g_result.push_back({i * 5 + 2, i % 2 == 0, (i / 2) % 3 == 0});
    auto same = [&](macroimport::Result const& r) {
        if (!r.error.empty() || r.inputs.size() != g_result.size()) return false;
        for (size_t i = 0; i < r.inputs.size(); ++i) if (r.inputs[i].tick != g_result[i].tick || r.inputs[i].down != g_result[i].down || r.inputs[i].p2 != g_result[i].p2) return false;
        return true;
    };
    auto bytes = [](std::string const& s) { return std::vector<uint8_t>(s.begin(), s.end()); };
    auto j = bytes(exportJson()); auto g1 = exportGdr1(); auto g2 = *exportGdr2();
    auto chk = [&](bool ok, const char* what) { std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what); if (!ok) fails++; };
    chk(same(macroimport::importMacro(j)), "import reads back our .json exactly");
    chk(same(macroimport::importMacro(g1)), "import reads back our .gdr exactly");
    chk(same(macroimport::importMacro(g2)), "import reads back our .gdr2 exactly");
    {
        auto r = macroimport::importMacro(bytes(R"({"framerate":60,"inputs":[{"frame":10,"btn":1,"2p":false,"down":true},{"frame":11,"btn":1,"2p":false,"down":false},{"frame":12,"btn":1,"2p":true,"down":true},{"frame":13,"btn":2,"2p":false,"down":true}]})"));
        chk(r.error.empty() && r.inputs.size() == 3 && r.inputs[0].tick == 40 && r.inputs[1].tick == 44 && r.inputs[2].tick == 48 && r.inputs[2].p2 && !r.note.empty(),
            "60 FPS macro converted to 240 TPS; player-2 inputs kept, left/right skipped with a note");
    }
    {
        auto r = macroimport::importMacro(bytes(R"({"inputs":[{"frame":5,"down":true},{"frame":6,"down":true},{"frame":9,"down":false}]})"));
        chk(r.error.empty() && r.inputs.size() == 2, "repeated presses collapsed to strict press/release");
    }
    chk(!macroimport::importMacro(bytes("{\"nope\":1}")).error.empty(), "file without inputs gives an error, not a crash");
    chk(!macroimport::importMacro(bytes("")).error.empty(), "empty file gives an error");
    // hostile: every truncation of each format + random garbage must never crash (ASan/UBSan)
    int handled = 0;
    bool skipGdr2 = std::getenv("SKIP_GDR2_HOSTILE") != nullptr;   // ASan aborts instead of throwing bad_alloc
    for (auto* src : {&j, &g1, &g2}) {
        if (skipGdr2 && src == &g2) continue;
        for (size_t cut = 0; cut < src->size(); cut += std::max<size_t>(1, src->size() / 400)) {
            std::vector<uint8_t> part(src->begin(), src->begin() + cut);
            auto r = macroimport::importMacro(part); (void)r; handled++;
        }
    }
    std::mt19937 rng(9);
    for (int n = 0; n < 3000; ++n) {
        std::vector<uint8_t> junk(rng() % 300);
        for (auto& c : junk) c = (uint8_t)rng();
        if (n % 3 == 0 && !junk.empty()) junk[0] = '{';
        if (n % 3 == 1 && junk.size() > 3 && !skipGdr2) { junk[0] = 'G'; junk[1] = 'D'; junk[2] = 'R'; }
        if (skipGdr2 && junk.size() >= 3 && junk[0] == 'G' && junk[1] == 'D' && junk[2] == 'R') junk[0] = 'X';
        if (std::getenv("TRACEJUNK")) std::printf("junk %d kind %d size %zu\n", n, n % 3, junk.size());
        auto r = macroimport::importMacro(junk); (void)r; handled++;
        // also flip random bytes inside valid files
        auto mutated = (n % 2) ? g1 : j;
        for (int f = 0; f < 4; ++f) mutated[rng() % mutated.size()] = (uint8_t)rng();
        auto r2 = macroimport::importMacro(mutated); (void)r2; handled++;
    }
    chk(true, fmt::format("{} truncated / corrupted / random files handled without crashing", handled).c_str());
    return fails ? 1 : 0;
}
