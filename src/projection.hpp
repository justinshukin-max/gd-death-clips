#pragma once
// Maps between level space (the object layer) and the screen using the exact
// matrices the game drew the level with last frame (projection * modelview).
// This includes everything: camera move/zoom, screen rotation, mirror flips
// (also mid-flip, which is a 3D perspective), so the mouse box always sits
// where it is drawn. No GD types here so tests/ can check it on its own.
#include <cmath>

namespace coop {

struct Projection {
    // 3x3 homography: screen_h = H * (x, y, 1)
    double h[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    double inv[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    bool valid = false;

    // m: column-major 4x4 (OpenGL / kazmath), clip = m * (x, y, 0, 1)
    // w, hgt: screen size in the same units as the mouse position
    bool set(float const* m, double w, double hgt) {
        double H[9] = {
            w / 2 * (m[0] + m[3]), w / 2 * (m[4] + m[7]), w / 2 * (m[12] + m[15]),
            hgt / 2 * (m[1] + m[3]), hgt / 2 * (m[5] + m[7]), hgt / 2 * (m[13] + m[15]),
            m[3], m[7], m[15],
        };
        double a = H[0], b = H[1], c = H[2], d = H[3], e = H[4], f = H[5], g = H[6], hh = H[7], i = H[8];
        double A = e * i - f * hh, B = -(d * i - f * g), C = d * hh - e * g;
        double det = a * A + b * B + c * C;
        if (!std::isfinite(det) || std::fabs(det) < 1e-12) return false; // edge-on mid-flip: keep last good one
        double I[9] = {
            A / det, -(b * i - c * hh) / det, (b * f - c * e) / det,
            B / det, (a * i - c * g) / det, -(a * f - c * d) / det,
            C / det, -(a * hh - b * g) / det, (a * e - b * d) / det,
        };
        for (int k = 0; k < 9; k++) { h[k] = H[k]; inv[k] = I[k]; }
        valid = true;
        return true;
    }

    static bool apply(double const* M, double x, double y, double& ox, double& oy) {
        double X = M[0] * x + M[1] * y + M[2];
        double Y = M[3] * x + M[4] * y + M[5];
        double W = M[6] * x + M[7] * y + M[8];
        if (std::fabs(W) < 1e-12) return false;
        ox = X / W; oy = Y / W;
        return std::isfinite(ox) && std::isfinite(oy);
    }
    bool toScreen(double x, double y, double& sx, double& sy) const { return valid && apply(h, x, y, sx, sy); }
    bool toLevel(double sx, double sy, double& x, double& y) const { return valid && apply(inv, sx, sy, x, y); }
};

} // namespace coop
