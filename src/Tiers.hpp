#pragma once
#include <array>
#include <optional>
#include <string>

namespace tiers {

// 20 new difficulties above Extreme Demon, easiest first.
inline constexpr std::array<const char*, 20> kNames = {
    "Infernal", "Abyssal", "Hellfire", "Cursed", "Wraith", "Phantom", "Nightmare", "Calamity", "Cataclysm", "Apocalypse",
    "Ascended", "Supreme", "Void", "Eldritch", "Cosmic", "Singularity", "Eternal", "Transcendent", "Omnipotent", "Impossible",
};

// Demonlist (Pointercrate) position -> tier 1..12 (0 = not placed)
inline int fromDemonlist(int pos) {
    if (pos <= 0 || pos > 150) return 0;
    if (pos == 1) return 12;
    if (pos <= 3) return 11;
    if (pos <= 8) return 10;
    if (pos <= 15) return 9;
    if (pos <= 25) return 8;
    if (pos <= 35) return 7;
    if (pos <= 45) return 6;
    if (pos <= 60) return 5;
    if (pos <= 75) return 4;
    if (pos <= 100) return 3;
    if (pos <= 125) return 2;
    return 1;
}

// Impossible Levels List rank -> tier 13..20
inline int fromILL(int rank) {
    if (rank <= 0) return 0;
    if (rank <= 3) return 20;
    if (rank <= 10) return 19;
    if (rank <= 25) return 18;
    if (rank <= 50) return 17;
    if (rank <= 100) return 16;
    if (rank <= 200) return 15;
    if (rank <= 400) return 14;
    return 13;
}

inline const char* rangeText(int tier) {
    static constexpr std::array<const char*, 20> r = {
        "Demonlist #126-150", "Demonlist #101-125", "Demonlist #76-100", "Demonlist #61-75", "Demonlist #46-60",
        "Demonlist #36-45", "Demonlist #26-35", "Demonlist #16-25", "Demonlist #9-15", "Demonlist #4-8",
        "Demonlist #2-3", "Demonlist #1", "ILL #401+", "ILL #201-400", "ILL #101-200",
        "ILL #51-100", "ILL #26-50", "ILL #11-25", "ILL #4-10", "ILL #1-3",
    };
    return (tier >= 1 && tier <= 20) ? r[tier - 1] : "";
}

struct Entry {
    int tier = 0;
    bool ill = false;   // true = Impossible Levels List, false = Demonlist
    int position = 0;
    std::string name;
};

// Lookup (main thread only)
std::optional<Entry> find(int levelID);
void start();  // load cache, then fetch fresh lists
int demonlistCount();
int illCount();

}  // namespace tiers
