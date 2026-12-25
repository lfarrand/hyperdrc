// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: the shape cores the checker and the connectivity pass measure between. Every
// copper or hole shape is all points within `r` of a core: a point or segment a-b, an exact
// arc, or a polygon.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>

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
    bool rect = false;               // KiCad holds it as a SHAPE_RECT (an upright rectangular pad)
};

inline CoreShape core_of(const PadCopper& c, const PadPart& p) {
    CoreShape s;
    s.a = p.a;
    s.b = p.b;
    s.curved = p.curved;
    s.arc = p.geom;
    if (p.poly >= 0) s.poly = &c.polys[static_cast<std::size_t>(p.poly)];
    s.r = p.radius;
    s.rect = p.rect;
    s.circle = p.poly < 0 && !p.curved && !p.stroke && p.a.x == p.b.x && p.a.y == p.b.y;  // a round pad, a disc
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

// The gap that KiCad finds between a ring (a circle's stroke) and other copper, where that is not
// the exact one; otherwise nothing. `limit` is the distance asked for.
struct RingGap {
    Closest c;
    double gap = 0;
};
// SHAPE_ARC::Collide(SEG) takes an arc of more than half a circle, with less than the clearance
// between its ends, for the whole circle: as a disc, without the arc's half width, unless both ends
// of the segment are well inside it. Tracks, lines, holes and the sides of polygons are tested
// that way. A round pad, a via and an upright rectangle are tested with the width, but only by
// their outline (SHAPE_ARC::NearestPoints), so a ring well inside one is not found.
inline std::optional<RingGap> kicad_ring_gap(const CoreShape& p, const CoreShape& q, double limit) {
    if (p.curved == q.curved) return std::nullopt;
    const CoreShape& ring = p.curved ? p : q;
    const CoreShape& other = p.curved ? q : p;
    const double reach = limit + other.r;
    const double ends = length(ring.arc.e - ring.arc.s);
    if (std::abs(ring.arc.sweep) <= std::numbers::pi || (ends > 0 && ends >= reach)) return std::nullopt;
    const Vec centre = ring.arc.c;
    const double radius = ring.arc.r;
    auto result = [&](Closest c, double gap) {
        if (!p.curved) std::swap(c.pa, c.pb);
        return RingGap{c, gap};
    };
    if (other.circle || other.rect) {
        if (ends > 0) return std::nullopt;
        if (other.circle) {
            const double d = length(other.a - centre);
            if (d + radius >= other.r) return std::nullopt;
            const double far = std::max(std::abs(d - radius), length(ring.arc.s - other.a));
            return result({0, ring.arc.s, ring.arc.s}, other.r - far - ring.r);
        }
        const std::vector<Vec>& pts = other.poly->rings()[0];
        Closest best{kNoLimit, {}, {}};
        for (std::size_t i = 0; i < pts.size(); ++i) {
            const Closest c = closest_segment_arc(pts[i], pts[(i + 1) % pts.size()], ring.arc);
            if (c.dist < best.dist) best = {c.dist, c.pb, c.pa};
        }
        return result(best, best.dist - std::max(ring.r, other.r));
    }
    if (reach <= 0) return std::nullopt;
    CoreShape line = ring;  // the whole circle, without a width
    if (ends > 0) line.arc = full_circle(centre, radius);
    line.r = 0;
    Closest c = closest_cores(line, other, reach + 1);
    double gap = c.dist - other.r;
    if (other.poly && other.poly->contains(ring.arc.s)) return result(c, std::min(gap, 0.0));
    if (radius < reach) {
        const double in = reach - radius;
        bool never = true;
        if (other.poly) {
            for (const auto& pts : other.poly->rings())
                never = never && std::all_of(pts.begin(), pts.end(), [&](Vec v) { return length(v - centre) < in; });
        } else {
            never = length(other.a - centre) < in && length(other.b - centre) < in;
        }
        if (never) return result(c, kNoLimit);
    }
    CoreShape middle;
    middle.a = middle.b = centre;
    if (gap < limit && closest_cores(middle, other, radius + 1).dist <= radius) gap = std::min(gap, 0.0);
    return result(c, gap);
}

// A half width as KiCad holds it: whole nanometres (an odd width's half truncated; KiCad's
// SHAPE_SEGMENT rounds its own up, which only an odd width in nm can show).
inline std::int64_t kicad_half(double r) { return static_cast<std::int64_t>(std::floor(r)); }

}  // namespace hd
