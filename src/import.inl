// Macro importers for the built-in player: .json (GDR1 JSON), .gdr (GDR1
// MessagePack, or GDR2 binary saved with a .gdr name) and .gdr2 (via libGDR).
// No Geode dependencies, so tests/ can round-trip it against export.inl.
// Needs: AutoSolverReplay (a gdr::Replay type), fmt.
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <span>
#include <tuple>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace macroimport {

// own input type (the Precision Counter's Input has timing-window fields)
struct Input { int tick; bool down; bool p2 = false; };

// ---- a small generic value tree shared by the JSON and MessagePack readers ----
struct Val {
    enum Kind { Null, Bool, Num, Str, Arr, Obj } kind = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Val> a;
    std::map<std::string, Val> o;
    Val const* get(std::string const& k) const { auto it = o.find(k); return (kind == Obj && it != o.end()) ? &it->second : nullptr; }
    double num(double d = 0) const { return kind == Num ? n : (kind == Bool ? (b ? 1 : 0) : d); }
    bool boolean(bool d = false) const { return kind == Bool ? b : (kind == Num ? n != 0 : d); }
};

// ---- JSON ----
struct Json {
    std::string_view t; size_t i = 0; std::string err; int depth = 0;
    void ws() { while (i < t.size() && (t[i] == ' ' || t[i] == '\n' || t[i] == '\r' || t[i] == '\t')) ++i; }
    bool fail(std::string e) { if (err.empty()) err = e + " at byte " + std::to_string(i); return false; }
    bool str(std::string& out) {
        if (i >= t.size() || t[i] != '"') return fail("expected string");
        ++i;
        while (i < t.size() && t[i] != '"') {
            char c = t[i++];
            if (c != '\\') { out += c; continue; }
            if (i >= t.size()) return fail("bad escape");
            char e = t[i++];
            switch (e) {
                case '"': out += '"'; break; case '\\': out += '\\'; break; case '/': out += '/'; break;
                case 'b': out += '\b'; break; case 'f': out += '\f'; break; case 'n': out += '\n'; break;
                case 'r': out += '\r'; break; case 't': out += '\t'; break;
                case 'u': {
                    if (i + 4 > t.size()) return fail("bad \\u escape");
                    unsigned cp = std::stoul(std::string(t.substr(i, 4)), nullptr, 16); i += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 <= t.size() && t[i] == '\\' && t[i + 1] == 'u') {
                        unsigned lo = std::stoul(std::string(t.substr(i + 2, 4)), nullptr, 16);
                        if (lo >= 0xDC00 && lo <= 0xDFFF) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); i += 6; }
                    }
                    if (cp < 0x80) out += char(cp);
                    else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 63)); }
                    else if (cp < 0x10000) { out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 63)); out += char(0x80 | (cp & 63)); }
                    else { out += char(0xF0 | (cp >> 18)); out += char(0x80 | ((cp >> 12) & 63)); out += char(0x80 | ((cp >> 6) & 63)); out += char(0x80 | (cp & 63)); }
                    break;
                }
                default: return fail("bad escape");
            }
        }
        if (i >= t.size()) return fail("unterminated string");
        ++i;
        return true;
    }
    bool value(Val& v) {
        if (++depth > 64) return fail("nested too deep");
        ws();
        if (i >= t.size()) return fail("unexpected end");
        char c = t[i];
        bool ok = true;
        if (c == '{') {
            v.kind = Val::Obj; ++i; ws();
            if (i < t.size() && t[i] == '}') { ++i; }
            else for (;;) {
                ws(); std::string k; if (!str(k)) { ok = false; break; }
                ws(); if (i >= t.size() || t[i] != ':') { ok = fail("expected ':'"); break; } ++i;
                Val child; if (!value(child)) { ok = false; break; }
                v.o[k] = std::move(child);
                ws(); if (i < t.size() && t[i] == ',') { ++i; continue; }
                if (i < t.size() && t[i] == '}') { ++i; break; }
                ok = fail("expected ',' or '}'"); break;
            }
        } else if (c == '[') {
            v.kind = Val::Arr; ++i; ws();
            if (i < t.size() && t[i] == ']') { ++i; }
            else for (;;) {
                Val child; if (!value(child)) { ok = false; break; }
                v.a.push_back(std::move(child));
                ws(); if (i < t.size() && t[i] == ',') { ++i; continue; }
                if (i < t.size() && t[i] == ']') { ++i; break; }
                ok = fail("expected ',' or ']'"); break;
            }
        } else if (c == '"') { v.kind = Val::Str; ok = str(v.s); }
        else if (t.substr(i, 4) == "true") { v.kind = Val::Bool; v.b = true; i += 4; }
        else if (t.substr(i, 5) == "false") { v.kind = Val::Bool; v.b = false; i += 5; }
        else if (t.substr(i, 4) == "null") { v.kind = Val::Null; i += 4; }
        else {
            size_t st = i;
            while (i < t.size() && (std::isdigit((unsigned char)t[i]) || t[i] == '-' || t[i] == '+' || t[i] == '.' || t[i] == 'e' || t[i] == 'E')) ++i;
            if (st == i) ok = fail("unexpected character");
            else { v.kind = Val::Num; v.n = std::strtod(std::string(t.substr(st, i - st)).c_str(), nullptr); }
        }
        --depth;
        return ok;
    }
};

// ---- MessagePack ----
struct Msgpack {
    std::vector<uint8_t> const& b; size_t i = 0; std::string err; int depth = 0;
    explicit Msgpack(std::vector<uint8_t> const& d) : b(d) {}
    bool fail(std::string e) { if (err.empty()) err = e + " at byte " + std::to_string(i); return false; }
    bool need(size_t n) { return i + n <= b.size() ? true : fail("unexpected end"); }
    uint64_t be(int n) { uint64_t v = 0; for (int k = 0; k < n; ++k) v = (v << 8) | b[i++]; return v; }
    bool strN(Val& v, size_t n) { if (!need(n)) return false; v.kind = Val::Str; v.s.assign((const char*)&b[i], n); i += n; return true; }
    bool arrN(Val& v, size_t n) {
        v.kind = Val::Arr;
        if (n > b.size()) return fail("array too large");
        for (size_t k = 0; k < n; ++k) { Val c; if (!value(c)) return false; v.a.push_back(std::move(c)); }
        return true;
    }
    bool mapN(Val& v, size_t n) {
        v.kind = Val::Obj;
        if (n > b.size()) return fail("map too large");
        for (size_t k = 0; k < n; ++k) {
            Val key, val; if (!value(key) || !value(val)) return false;
            if (key.kind != Val::Str) key.s = std::to_string((long long)key.num());
            v.o[key.s] = std::move(val);
        }
        return true;
    }
    bool value(Val& v) {
        if (++depth > 64) return fail("nested too deep");
        bool ok = true;
        if (!need(1)) return false;
        uint8_t c = b[i++];
        auto num = [&](double d) { v.kind = Val::Num; v.n = d; };
        if (c <= 0x7f) num(c);
        else if (c >= 0xe0) num((int8_t)c);
        else if ((c & 0xe0) == 0xa0) ok = strN(v, c & 0x1f);
        else if ((c & 0xf0) == 0x90) ok = arrN(v, c & 0x0f);
        else if ((c & 0xf0) == 0x80) ok = mapN(v, c & 0x0f);
        else switch (c) {
            case 0xc0: v.kind = Val::Null; break;
            case 0xc2: v.kind = Val::Bool; v.b = false; break;
            case 0xc3: v.kind = Val::Bool; v.b = true; break;
            case 0xcc: ok = need(1) && (num((double)be(1)), true); break;
            case 0xcd: ok = need(2) && (num((double)be(2)), true); break;
            case 0xce: ok = need(4) && (num((double)be(4)), true); break;
            case 0xcf: ok = need(8) && (num((double)be(8)), true); break;
            case 0xd0: ok = need(1) && (num((double)(int8_t)be(1)), true); break;
            case 0xd1: ok = need(2) && (num((double)(int16_t)be(2)), true); break;
            case 0xd2: ok = need(4) && (num((double)(int32_t)be(4)), true); break;
            case 0xd3: ok = need(8) && (num((double)(int64_t)be(8)), true); break;
            case 0xca: if ((ok = need(4))) { uint32_t u = (uint32_t)be(4); float f; std::memcpy(&f, &u, 4); num(f); } break;
            case 0xcb: if ((ok = need(8))) { uint64_t u = be(8); double d; std::memcpy(&d, &u, 8); num(d); } break;
            case 0xd9: ok = need(1) && strN(v, be(1)); break;
            case 0xda: ok = need(2) && strN(v, be(2)); break;
            case 0xdb: ok = need(4) && strN(v, be(4)); break;
            case 0xc4: ok = need(1) && strN(v, be(1)); break;   // bin8 (kept as bytes)
            case 0xc5: ok = need(2) && strN(v, be(2)); break;
            case 0xc6: ok = need(4) && strN(v, be(4)); break;
            case 0xdc: ok = need(2) && arrN(v, be(2)); break;
            case 0xdd: ok = need(4) && arrN(v, be(4)); break;
            case 0xde: ok = need(2) && mapN(v, be(2)); break;
            case 0xdf: ok = need(4) && mapN(v, be(4)); break;
            default: ok = fail("unsupported MessagePack type"); break;
        }
        --depth;
        return ok;
    }
};

struct Result {
    std::vector<Input> inputs;
    std::string error;      // empty = success
    std::string note;       // e.g. how many inputs were skipped
    double framerate = 240;
};

// Converts frames to 240 TPS ticks, keeps player 1 jump presses/releases, and
// enforces strict press/release alternation.
static void finalize(std::vector<std::tuple<double, bool, bool>> raw, Result& r, int skipped) {
    std::stable_sort(raw.begin(), raw.end(), [](auto& a, auto& b) { return std::get<0>(a) < std::get<0>(b); });
    double scale = (r.framerate > 0 && std::abs(r.framerate - 240.0) > 1e-6) ? 240.0 / r.framerate : 1.0;
    bool held[2] = {false, false}; int dropped = 0;
    for (auto& [frame, down, p2] : raw) {
        if (down == held[p2]) { dropped++; continue; }
        held[p2] = down;
        r.inputs.push_back({(int)std::llround(frame * scale), down, p2});
    }
    if (skipped || dropped || scale != 1.0)
        r.note = fmt::format("{}{}{}",
            skipped ? fmt::format("{} left/right input(s) skipped. ", skipped) : std::string(),
            dropped ? fmt::format("{} repeated press/release(s) ignored. ", dropped) : std::string(),
            scale != 1.0 ? fmt::format("Converted from {:.0f} to 240 TPS.", r.framerate) : std::string());
}

static Result fromTree(Val const& root) {
    Result r;
    if (root.kind != Val::Obj) { r.error = "Not a GDR macro (top level isn't an object)."; return r; }
    if (auto fr = root.get("framerate")) r.framerate = fr->num(240);
    auto inputs = root.get("inputs");
    if (!inputs || inputs->kind != Val::Arr) { r.error = "Not a GDR macro (no \"inputs\" list)."; return r; }
    std::vector<std::tuple<double, bool, bool>> raw;
    int skipped = 0;
    for (auto const& in : inputs->a) {
        if (in.kind != Val::Obj) continue;
        auto fr = in.get("frame"); auto dn = in.get("down");
        if (!fr || !dn) continue;
        int btn = in.get("btn") ? (int)in.get("btn")->num(1) : 1;
        bool p2 = in.get("2p") ? in.get("2p")->boolean() : false;
        if (btn != 1) { skipped++; continue; }
        raw.push_back({fr->num(), dn->boolean(), p2});
    }
    finalize(std::move(raw), r, skipped);
    if (r.inputs.empty() && r.error.empty()) r.error = "The macro has no jump inputs.";
    return r;
}

static Result importMacro(std::vector<uint8_t> const& data) {
    Result r;
    if (data.size() > 100u * 1024 * 1024) { r.error = "That file is over 100 MB, which is far too big for a macro."; return r; }
    if (data.size() >= 3 && data[0] == 'G' && data[1] == 'D' && data[2] == 'R') {
        // GDR2 binary (whatever the file extension)
        auto copy = data;
        // libGDR can throw (e.g. bad_alloc on a corrupt length field); never let that
        // escape into the game
        std::optional<AutoSolverReplay> rep;
        try {
            auto res = AutoSolverReplay::importData(std::span<uint8_t>(copy.data(), copy.size()));
            if (res.isErr()) { r.error = "Couldn't read this .gdr2 file: " + res.unwrapErr(); return r; }
            rep = res.unwrap();
        } catch (std::exception const& e) {
            r.error = std::string("Couldn't read this .gdr2 file (it looks damaged): ") + e.what();
            return r;
        } catch (...) {
            r.error = "Couldn't read this .gdr2 file (it looks damaged).";
            return r;
        }
        r.framerate = rep->framerate > 0 ? rep->framerate : 240.0;
        std::vector<std::tuple<double, bool, bool>> raw;
        int skipped = 0;
        for (auto& in : rep->inputs) {
            if (in.button != 1) { skipped++; continue; }
            raw.push_back({(double)in.frame, in.down, (bool)in.player2});
        }
        finalize(std::move(raw), r, skipped);
        if (r.inputs.empty()) r.error = "The macro has no jump inputs.";
        return r;
    }
    size_t k = 0;
    while (k < data.size() && (data[k] == ' ' || data[k] == '\n' || data[k] == '\r' || data[k] == '\t' || data[k] == 0xEF || data[k] == 0xBB || data[k] == 0xBF)) ++k;
    Val root;
    if (k < data.size() && data[k] == '{') {
        Json j{std::string_view((const char*)data.data() + k, data.size() - k)};
        if (!j.value(root)) { r.error = "Couldn't read this JSON macro: " + j.err; return r; }
    } else {
        Msgpack m(data);
        if (!m.value(root)) { r.error = "Couldn't read this .gdr macro: " + m.err; return r; }
    }
    return fromTree(root);
}

} // namespace macroimport
