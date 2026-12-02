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

namespace fmt { using std::format; }

struct Input { int tick; bool down; };
static std::vector<Input> g_result;
static std::string g_name = "Test \"Level\" \\ with ünicode\nand newline";
static std::string levelName() { return g_name; }
static int levelID() { return 128; }

#include "../src/export.inl"

static void writeFile(const char* path, std::string const& s) { std::ofstream(path, std::ios::binary) << s; }
static void writeFile(const char* path, std::vector<uint8_t> const& b) {
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(b.data()), b.size());
}

int main(int argc, char** argv) {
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
                 r.inputs[i].button == 1 && !r.inputs[i].player2;
        std::printf("[%s] .gdr2 (%d inputs) round-trips through libGDR importData\n", ok ? "PASS" : "FAIL", n);
        if (!ok) fails++;
    }
    return fails ? 1 : 0;
}
