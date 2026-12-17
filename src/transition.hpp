#pragma once
// Pure decision logic for what the mouse does when player 1 changes state.
// No GD types, so tests/ can compile and run it on its own.
#include <algorithm>
#include <cmath>

namespace coop {

struct PlayerState {
    float x = 0, y = 0;     // position in level space
    bool goingLeft = false; // mirror portals / platformer facing
    bool sideways = false;
    int gamemode = 0;       // cube/ship/ball/ufo/wave/robot/spider/swing
    bool dual = false;
};

enum class Action {
    None,  // nothing: orbs, pads, gravity, speed, size, camera effects
    Grace, // brief safety only, cursor untouched (gamemode / dual portals)
    Carry, // the screen jumped: move the dot with player 1 (teleports, mirror flips)
};

// expected max travel per frame is generous so fast speeds at low FPS
// never look like a teleport
inline float teleportThreshold(float dt) { return std::max(150.f, 2200.f * std::max(dt, 0.f)); }

inline Action decide(PlayerState const& prev, PlayerState const& cur, float dt) {
    float dx = cur.x - prev.x, dy = cur.y - prev.y;
    if (std::sqrt(dx * dx + dy * dy) > teleportThreshold(dt)) return Action::Carry;
    if (cur.goingLeft != prev.goingLeft || cur.sideways != prev.sideways) return Action::Carry;
    if (cur.gamemode != prev.gamemode || cur.dual != prev.dual) return Action::Grace;
    return Action::None;
}

// Where the dot goes when carried: same offset from player 1, mirrored if the
// direction flipped, clamped to the screen.
inline void carryOffset(float& offX, float& offY, PlayerState const& prev, PlayerState const& cur) {
    if (cur.goingLeft != prev.goingLeft) offX = -offX;
    (void)offY;
}

} // namespace coop
