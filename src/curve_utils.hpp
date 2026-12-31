// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Shared arithmetic for the polygon conversions in KiCad 10.0.9.
#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

#include "hd/pad.hpp"
#include "hd/polyset.hpp"
#include "kicad_int.hpp"

namespace hd::polyset::curve {

inline Vec vec(Point p) { return {double(p.x), double(p.y)}; }

inline int integer(double x) {
    const double n = std::round(x);
    if (!(n >= INT32_MIN && n <= INT32_MAX)) throw std::overflow_error("curve coordinate outside the KiCad range");
    return static_cast<int>(n);
}

inline Point point(Vec p) { return {integer(p.x), integer(p.y)}; }

inline void append(Ring& path, Point p) {
    if (path.empty() || path.back() != p) path.push_back(p);
}

// GetArcToSegmentCount. At most 45 degrees per step, at least two steps.
// For an error larger than the radius, the 45 degree limit always applies.
inline int segments(int radius, int error, double degrees = 360) {
    const double ratio = double(std::max(1, error)) / std::max(1, radius);
    const double step = std::min(45.0, 180 / std::numbers::pi * std::acos(std::max(0.0, 1 - ratio)) * 2);
    return std::max(2, integer(std::abs(degrees) / step));
}

inline int correction(int radius, int count) {
    return integer(std::abs(radius * (1 - 1 / std::cos(std::numbers::pi / std::max(3, count)))));
}

// EDA_ANGLE normalizes only the test for special angles. Use the original
// angle for sin and cos. Round after adding the centre.
inline Point polar(Vec centre, double radius, double degrees) {
    const double rad = degrees * (std::numbers::pi / 180);
    const bool special = std::fmod(degrees, 45) == 0;
    return point(centre + Vec{special ? kicad_cos(degrees) : std::cos(rad),
                              special ? kicad_sin(degrees) : std::sin(rad)} * radius);
}

inline int distance(Point a, Point m, Point b) {
    // Keep the products in SEG::SquaredDistance and IsCCW within int64_t.
    for (auto axis : {&Point::x, &Point::y}) {
        const auto [lo, hi] = std::minmax({a.*axis, m.*axis, b.*axis});
        if (std::int64_t{hi} - lo > INT32_MAX) throw std::overflow_error("arc too wide for KiCad segment arithmetic");
    }
    const auto sq = kicad_int::squared_distance({a.x, a.y}, {b.x, b.y}, {m.x, m.y});
    return integer(static_cast<double>(kicad_int::isqrt(sq)));
}

}  // namespace hd::polyset::curve
