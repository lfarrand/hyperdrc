// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: the shape cores the checker and the connectivity pass measure between. Every
// copper or hole shape is all points within `r` of a core: a point or segment a-b, an exact
// arc, or a polygon.

#include <cmath>
#include <cstdint>
#include <optional>

#include "hd/board.hpp"
#include "hd/geometry.hpp"
#include "hd/pad.hpp"
#include "hd/polygon.hpp"
#include "kicad_int.hpp"

namespace hd {

struct CoreShape {
    Vec a, b;
    bool curved = false;
    Arc arc;                         // when curved
    const Polygon* poly = nullptr;   // when set, the core is this polygon (a, b unused)
    double r = 0;
    bool circle = false;             // KiCad holds it as a SHAPE_CIRCLE (a via, a round pad)
};

inline CoreShape core_of(const PadCopper& c, const PadPart& p) {
    CoreShape s;
    s.a = p.a;
    s.b = p.b;
    s.curved = p.curved;
    s.arc = p.geom;
    if (p.poly >= 0) s.poly = &c.polys[static_cast<std::size_t>(p.poly)];
    s.r = p.radius;
    s.circle = p.poly < 0 && !p.curved && p.a.x == p.b.x && p.a.y == p.b.y;  // a round pad, a disc
    return s;
}

// What KiCad's DRC and connectivity take for a via or pad on every layer a bore reaches: a circle
// of the bore's size, or its hole when only a tertiary drill cuts it.
inline CoreShape bore_core(Vec at, const Bores& b) {
    CoreShape s;
    s.a = s.b = at;
    s.r = static_cast<double>(b.size / 2);
    s.circle = true;
    return s;
}
inline CoreShape bore_core(const Via& v) {
    CoreShape s = bore_core(v.at, v.bores);
    if (v.bores.size <= 0) s.r = half_of(v.drill);
    return s;
}
inline CoreShape bore_core(const Pad& p) {
    CoreShape s = bore_core(p.at, p.bores);
    if (p.bores.size > 0) return s;
    s.a = p.hole.a;
    s.b = p.hole.b;
    s.r = p.hole.radius;
    s.circle = false;  // GetEffectiveHoleShape: a SHAPE_SEGMENT
    return s;
}

inline BBox core_box(const CoreShape& s, double grow) {
    if (s.poly) {
        const BBox& b = s.poly->box();
        double g = s.r + grow;
        return {b.minx - g, b.miny - g, b.maxx + g, b.maxy + g};
    }
    return s.curved ? arc_box(s.arc, s.r + grow) : segment_box(s.a, s.b, s.r + grow);
}

// Exact distance between two cores (radii not subtracted), closest points in (p, q) order.
// `limit`: a result at or beyond it may be only a lower bound (polygons skip far edges).
inline Closest closest_cores(const CoreShape& p, const CoreShape& q, double limit = kNoLimit) {
    auto swapped = [](Closest c) { return Closest{c.dist, c.pb, c.pa}; };
    if (p.poly && q.poly) return closest_polygons(*p.poly, *q.poly, limit);
    if (p.poly) {
        if (q.curved) return swapped(closest_arc_polygon(q.arc, *p.poly, limit));
        return swapped(closest_segment_polygon(q.a, q.b, *p.poly, limit));
    }
    if (q.poly) {
        if (p.curved) return closest_arc_polygon(p.arc, *q.poly, limit);
        return closest_segment_polygon(p.a, p.b, *q.poly, limit);
    }
    if (!p.curved && !q.curved) return closest_segments(p.a, p.b, q.a, q.b);
    if (p.curved && q.curved) return closest_arcs(p.arc, q.arc);
    if (q.curved) return closest_segment_arc(p.a, p.b, q.arc);
    return swapped(closest_segment_arc(q.a, q.b, p.arc));
}

// KiCad's integer squared distance between two straight cores (points and segments, not arcs
// or polygons) when their gap is within 2 nm of `at` or of touching, where KiCad's rounding
// can decide differently from the exact distance (kicad_int.hpp); otherwise nothing.
inline std::optional<std::int64_t> kicad_tie(const CoreShape& p, const CoreShape& q, double gap, double at = 0) {
    if (p.curved || p.poly || q.curved || q.poly) return std::nullopt;
    if (std::abs(gap - at) > 2 && std::abs(gap) > 2) return std::nullopt;
    // KiCad's coordinates are 32-bit; within +-1 m every square and dot product fits 64 bits.
    // (The reader takes up to +-1 km: beyond 1 m the exact distance decides.)
    constexpr double kReach = 1e9;
    for (Vec v : {p.a, p.b, q.a, q.b})
        if (!(std::abs(v.x) <= kReach && std::abs(v.y) <= kReach)) return std::nullopt;
    auto ip = [](Vec v) { return kicad_int::P{std::llround(v.x), std::llround(v.y)}; };
    return kicad_int::collide_squared(ip(p.a), ip(p.b), p.circle, ip(q.a), ip(q.b), q.circle);
}

// A half width as KiCad holds it: whole nanometres (an odd width's half truncated; KiCad's
// SHAPE_SEGMENT rounds its own up, which only an odd width in nm can show).
inline std::int64_t kicad_half(double r) { return static_cast<std::int64_t>(std::floor(r)); }

}  // namespace hd
