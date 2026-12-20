#pragma once
// Difficulty estimate for unrated levels. Plain C++ so it can be tested outside the game.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace est {

struct ContentStats {
    bool ok = false;
    double seconds = 0;
    int hazards = 0;
    int orbs = 0;
    int pads = 0;
    int changes = 0;      // gamemode / speed / gravity / size / dual / mirror portals that change something
    double avgSpeed = 1;  // time-weighted, relative to 1x
    double waveFrac = 0;  // share of time in wave / ship / swing
    double miniFrac = 0;
    int objects = 0;
};

inline const std::unordered_set<int>& hazardIDs() {
    static const std::unordered_set<int> s = {
        8, 39, 103, 392, 9, 61, 243, 244, 363, 364, 365, 366, 367, 368, 446, 447, 667, 720, 989, 991,
        1715, 1716, 1717, 1718, 1719, 1720, 1721, 1722, 1723, 1724, 1725, 1726, 1727, 1728, 1729, 1730, 1731, 1732, 1733,
        88, 89, 98, 183, 184, 185, 186, 187, 188, 397, 398, 399, 675, 676, 677, 678, 679, 680, 740, 741, 742,
        918, 919, 1582, 1619, 1620, 1701, 1702, 1703, 1705, 1706, 1707, 1708, 1709, 1710, 1734, 1735, 1736,
    };
    return s;
}
inline const std::unordered_set<int>& orbIDs() {
    static const std::unordered_set<int> s = {36, 84, 141, 1022, 1330, 1333, 1594, 1704, 1751, 3004, 3027};
    return s;
}
inline const std::unordered_set<int>& padIDs() {
    static const std::unordered_set<int> s = {35, 67, 140, 1332, 3005};
    return s;
}

// speed portal id -> index (0 = 0.5x, 1 = 1x, 2 = 2x, 3 = 3x, 4 = 4x)
inline int speedIndex(int id) {
    switch (id) {
        case 200: return 0; case 201: return 1; case 202: return 2; case 203: return 3; case 1334: return 4;
        default: return -1;
    }
}
inline double speedUnits(int idx) {
    static const double v[] = {251.16, 311.58, 387.42, 468.0, 576.0};
    return v[std::clamp(idx, 0, 4)];
}
// gamemode portal id -> mode (0 cube 1 ship 2 ball 3 ufo 4 wave 5 robot 6 spider 7 swing)
inline int modeOf(int id) {
    switch (id) {
        case 12: return 0; case 13: return 1; case 47: return 2; case 111: return 3;
        case 660: return 4; case 745: return 5; case 1331: return 6; case 1933: return 7;
        default: return -1;
    }
}

struct Event { double x; int kind; int value; };  // kind: 0 speed, 1 mode, 2 mini(value 1/0), 3 other change

// `data` is the decompressed level string: "header;obj;obj;..."
inline ContentStats analyze(std::string_view data) {
    ContentStats st;
    if (data.size() < 8) return st;

    int startSpeed = 1, startMode = 0, startMini = 0;
    size_t first = data.find(';');
    if (first == std::string_view::npos) return st;
    {
        std::string_view header = data.substr(0, first);
        size_t p = 0;
        while (p < header.size()) {
            size_t c1 = header.find(',', p);
            if (c1 == std::string_view::npos) break;
            size_t c2 = header.find(',', c1 + 1);
            if (c2 == std::string_view::npos) c2 = header.size();
            auto key = header.substr(p, c1 - p);
            int val = std::atoi(std::string(header.substr(c1 + 1, c2 - c1 - 1)).c_str());
            if (key == "kA4") {  // 0=1x 1=0.5x 2=2x 3=3x 4=4x
                startSpeed = val == 0 ? 1 : val == 1 ? 0 : std::clamp(val, 0, 4);
            } else if (key == "kA2") startMode = std::clamp(val, 0, 7);
            else if (key == "kA3") startMini = val ? 1 : 0;
            p = c2 + 1;
        }
    }

    std::vector<Event> events;
    events.reserve(256);
    double endX = 0;
    const auto& hz = hazardIDs();
    const auto& orbs = orbIDs();
    const auto& pads = padIDs();
    std::vector<double> hazardX, orbX, padX;

    size_t p = first + 1;
    while (p < data.size()) {
        size_t e = data.find(';', p);
        if (e == std::string_view::npos) e = data.size();
        std::string_view obj = data.substr(p, e - p);
        p = e + 1;
        if (obj.empty()) continue;
        int id = -1;
        double x = 0;
        bool haveX = false;
        size_t q = 0;
        while (q < obj.size()) {
            size_t c1 = obj.find(',', q);
            if (c1 == std::string_view::npos) break;
            size_t c2 = obj.find(',', c1 + 1);
            if (c2 == std::string_view::npos) c2 = obj.size();
            auto key = obj.substr(q, c1 - q);
            if (key == "1") id = std::atoi(std::string(obj.substr(c1 + 1, c2 - c1 - 1)).c_str());
            else if (key == "2") { x = std::atof(std::string(obj.substr(c1 + 1, c2 - c1 - 1)).c_str()); haveX = true; }
            if (id >= 0 && haveX) break;
            q = c2 + 1;
        }
        if (id < 0 || !haveX || x < 0) continue;
        st.objects++;
        bool gameplay = false;
        if (hz.count(id)) { hazardX.push_back(x); gameplay = true; }
        else if (orbs.count(id)) { orbX.push_back(x); gameplay = true; }
        else if (pads.count(id)) { padX.push_back(x); gameplay = true; }
        else if (int s = speedIndex(id); s >= 0) { events.push_back({x, 0, s}); gameplay = true; }
        else if (int m = modeOf(id); m >= 0) { events.push_back({x, 1, m}); gameplay = true; }
        else if (id == 101 || id == 99) { events.push_back({x, 2, id == 101 ? 1 : 0}); gameplay = true; }
        else if (id == 10 || id == 11 || id == 2926 || id == 286 || id == 287 || id == 45 || id == 46) {
            events.push_back({x, 3, id}); gameplay = true;
        }
        if (gameplay) endX = std::max(endX, x);
    }
    if (endX < 300) return st;

    std::sort(events.begin(), events.end(), [](const Event& a, const Event& b) { return a.x < b.x; });
    double t = 0, waveT = 0, miniT = 0, speedT = 0, lastX = 0;
    int speed = startSpeed, mode = startMode, mini = startMini, lastOther = -1;
    auto advance = [&](double toX) {
        if (toX <= lastX) return;
        double dt = (toX - lastX) / speedUnits(speed);
        t += dt;
        speedT += dt * (speedUnits(speed) / speedUnits(1));
        if (mode == 1 || mode == 4 || mode == 7) waveT += dt * (mode == 4 ? 1.0 : 0.6);
        if (mini) miniT += dt;
        lastX = toX;
    };
    for (auto& ev : events) {
        if (ev.x > endX) break;
        advance(ev.x);
        switch (ev.kind) {
            case 0: if (ev.value != speed) { speed = ev.value; st.changes++; } break;
            case 1: if (ev.value != mode) { mode = ev.value; st.changes++; } break;
            case 2: if (ev.value != mini) { mini = ev.value; st.changes++; } break;
            default: if (ev.value != lastOther || ev.value == 10 || ev.value == 11) { lastOther = ev.value; st.changes++; } break;
        }
    }
    advance(endX);
    if (t < 3) return st;

    st.seconds = t;
    st.hazards = (int)hazardX.size();
    st.orbs = (int)orbX.size();
    st.pads = (int)padX.size();
    st.avgSpeed = speedT / t;
    st.waveFrac = std::min(1.0, waveT / t);
    st.miniFrac = std::min(1.0, miniT / t);
    st.ok = true;
    return st;
}

// Difficulty points: 1 easy, 2 normal, 3 hard, 4 harder, 5 insane,
// 6 easy demon, 7 medium, 8 hard, 9 insane, 10 extreme.
inline double contentPoints(const ContentStats& s) {
    if (!s.ok) return -1;
    double T = std::max(5.0, s.seconds);
    double H = s.hazards / T, O = (s.orbs + s.pads) / T, G = s.changes / T;
    double x = 0.9 * std::log(1 + H)
             + 1.1 * std::log(1 + 3 * O)
             + 1.4 * std::log(1 + 6 * G)
             + 1.6 * std::max(0.0, s.avgSpeed - 1)
             + 1.2 * s.waveFrac
             + 0.8 * s.miniFrac
             + 0.6 * std::log(1 + T / 60);
    return std::clamp((x - 1.3) * 1.25, 0.5, 10.5);
}

inline double requestedPoints(int stars) {
    static const double v[] = {-1, 1.0, 1.0, 2.0, 2.8, 3.2, 3.8, 4.2, 4.8, 5.2, 7.5};
    if (stars < 1 || stars > 10) return -1;
    return v[stars];
}

struct Estimate {
    bool valid = false;
    double points = 0;
    int face = 0;    // GJDifficultySprite frame number
    int stars = 0;
    const char* name = "";
};

inline Estimate fromPoints(double P) {
    Estimate e;
    if (P < 0) return e;
    e.valid = true;
    e.points = P;
    if (P < 1.5)      { e.face = 1;  e.stars = 2;  e.name = "Easy"; }
    else if (P < 2.5) { e.face = 2;  e.stars = 3;  e.name = "Normal"; }
    else if (P < 3.5) { e.face = 3;  e.stars = P < 3.0 ? 4 : 5; e.name = "Hard"; }
    else if (P < 4.5) { e.face = 4;  e.stars = P < 4.0 ? 6 : 7; e.name = "Harder"; }
    else if (P < 5.5) { e.face = 5;  e.stars = P < 5.0 ? 8 : 9; e.name = "Insane"; }
    else if (P < 6.5) { e.face = 7;  e.stars = 10; e.name = "Easy Demon"; }
    else if (P < 7.5) { e.face = 8;  e.stars = 10; e.name = "Medium Demon"; }
    else if (P < 8.5) { e.face = 6;  e.stars = 10; e.name = "Hard Demon"; }
    else if (P < 9.5) { e.face = 9;  e.stars = 10; e.name = "Insane Demon"; }
    else              { e.face = 10; e.stars = 10; e.name = "Extreme Demon"; }
    return e;
}

// requested: stars the creator asked for (0 = none); content: contentPoints or <0 if unknown
inline Estimate combine(int requested, double content) {
    double r = requestedPoints(requested);
    if (r >= 0 && content >= 0) return fromPoints(0.45 * r + 0.55 * content);
    if (content >= 0) return fromPoints(content);
    return fromPoints(r);
}

}  // namespace est
