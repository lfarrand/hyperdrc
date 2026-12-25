// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// A slow answer to "is this point in the set", with no Clipper2, for the tests and the fuzz target.

#include <algorithm>
#include <cmath>

#include "hd/polyset.hpp"

namespace hd::polyset::oracle {

// The winding number of a ring round a point that is not on it.
inline int winding(const Ring& r, double x, double y) {
    int w = 0;
    for (std::size_t i = 0, j = r.size() - 1; i < r.size(); j = i++) {
        const double ax = r[j].x, ay = r[j].y, bx = r[i].x, by = r[i].y;
        if ((ay > y) == (by > y)) continue;
        const double side = (bx - ax) * (y - ay) - (x - ax) * (by - ay);
        if (by > ay ? side > 0 : side < 0) w += by > ay ? 1 : -1;
    }
    return w;
}

// Non-zero winding of all rings, with outlines turned positive and holes turned negative.
inline bool inside(const PolySet& s, double x, double y) {
    int w = 0;
    const auto add = [&](const Ring& r, int sign) { w += winding(r, x, y) * ((signed_area(r) >= 0) == (sign > 0) ? 1 : -1); };
    for (const Region& g : s) {
        add(g.outline, 1);
        for (const Ring& h : g.holes) add(h, -1);
    }
    return w != 0;
}

// The distance from a point to the nearest edge of the set.
inline double edge_distance(const PolySet& s, double x, double y) {
    double best = INFINITY;
    const auto ring = [&](const Ring& r) {
        for (std::size_t i = 0, j = r.size() - 1; i < r.size(); j = i++) {
            const double ax = r[j].x, ay = r[j].y, dx = r[i].x - ax, dy = r[i].y - ay, l = dx * dx + dy * dy;
            const double t = l > 0 ? std::clamp(((x - ax) * dx + (y - ay) * dy) / l, 0.0, 1.0) : 0.0;
            best = std::min(best, std::hypot(x - ax - t * dx, y - ay - t * dy));
        }
    };
    for (const Region& g : s) {
        ring(g.outline);
        for (const Ring& h : g.holes) ring(h);
    }
    return best;
}

}  // namespace hd::polyset::oracle
