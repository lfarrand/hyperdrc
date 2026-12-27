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
    const Vec* mid = nullptr;        // an arc: its mid point (a and b are its ends as drawn)
    bool circle = false;             // KiCad holds it as a SHAPE_CIRCLE (a via, a round pad)
    bool rect = false;               // KiCad holds this polygon (or round-rect inner rect) as a SHAPE_RECT
};

inline CoreShape core_of(const PadCopper& c, const PadPart& p) {
    CoreShape s;
    s.a = p.a;
    s.b = p.b;
    s.curved = p.curved;
    s.arc = p.geom;
    if (p.curved) s.mid = &p.mid;
    if (p.poly >= 0) s.poly = &c.polys[static_cast<std::size_t>(p.poly)];
    s.r = p.radius;
    s.rect = p.rect;
    s.circle = p.poly < 0 && !p.curved && !p.stroke && p.a.x == p.b.x && p.a.y == p.b.y;  // a round pad, a disc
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
    if (s.curved) {
        if (std::abs(s.arc.sweep) > std::numbers::pi) {
            const double g = s.arc.r + s.r + grow;
            return {s.arc.c.x - g, s.arc.c.y - g, s.arc.c.x + g, s.arc.c.y + g};
        }
        return arc_box(s.arc, s.r + grow);
    }
    return segment_box(s.a, s.b, s.r + grow);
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
// SHAPE_ARC::Collide(SEG) compares the signed central angle with 180 degrees.
// Arc stores the magnitude and direction separately.
inline bool kicad_ring_sweep(const Arc& arc) { return !arc.reversed && arc.sweep > std::numbers::pi; }

// If the sweep qualifies and the gap between the ends is below the clearance,
// KiCad tests a disc without the arc's half width. It skips the disc if both
// ends of the segment are well inside. This applies to tracks, lines, holes
// and polygon edges. KiCad tests round pads, vias and upright rectangles with the width, but only by
// their outline (SHAPE_ARC::NearestPoints), so a ring well inside one is not found.
inline std::optional<RingGap> kicad_ring_gap(const CoreShape& p, const CoreShape& q, double limit) {
    if (p.curved == q.curved) return std::nullopt;
    const CoreShape& ring = p.curved ? p : q;
    const CoreShape& other = p.curved ? q : p;
    const double reach = limit + other.r;
    const double ends = length(ring.arc.e - ring.arc.s);
    if (!kicad_ring_sweep(ring.arc) || (ends > 0 && ends >= reach)) return std::nullopt;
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

// Whether KiCad's DRC_RTREE::QueryColliding misses a ring (SHAPE_ARC with sweep > 180 deg)
// against a segment or polygon when it queries at `max_clr` (m_board->m_DRCMaxClearance):
// SHAPE_ARC::Collide(SEG) computes SEG::Square(radius - aClearance); when radius < aClearance,
// the squared difference is positive and every endpoint inside (aClearance - radius) of the
// ring's centre makes Collide return false (shape_arc.cpp:307).
inline bool kicad_ring_rtree_misses(const CoreShape& p, const CoreShape& q, double max_clr) {
    if (p.curved == q.curved) return false;
    const CoreShape& ring = p.curved ? p : q;
    const CoreShape& other = p.curved ? q : p;
    if (other.circle || (other.rect && other.r == 0)) return false;
    const double reach = max_clr + static_cast<double>(kicad_half(other.r));
    if (reach <= 0) return false;
    const double ends = length(ring.arc.e - ring.arc.s);
    if (!kicad_ring_sweep(ring.arc) || (ends > 0 && ends >= reach)) return false;
    if (other.poly && other.poly->contains(ring.arc.s)) return false;
    if (ring.arc.r >= reach) return false;
    const double in = std::trunc(reach - ring.arc.r);
    const Vec centre = ring.arc.c;
    if (other.poly) {
        bool any = false;
        for (const auto& pts : other.poly->rings())
            for (Vec v : pts) {
                any = true;
                if (length(v - centre) >= in) return false;
            }
        return any;
    }
    return length(other.a - centre) < in && length(other.b - centre) < in;
}

// KiCad's Collide(SHAPE_RECT, SHAPE_CIRCLE) (shape_collisions.cpp:70-135): when the circle's
// centre lies inside an upright unrounded SHAPE_RECT (radius == 0), KiCad sets
// *aActual = max(0, (int)sqrt(nearest_side_dist_sq) - r) without checking `inside`, so a circle
// strictly inside the rectangle with >= 1 nm margin to every side reports clearance instead of
// shorting_items.
inline bool kicad_rect_circle_shorts(const CoreShape& a, const CoreShape& b) {
    const CoreShape* rect = (a.rect && a.r == 0 && a.poly && b.circle) ? &a
                          : (b.rect && b.r == 0 && b.poly && a.circle) ? &b
                                                                        : nullptr;
    if (!rect) return true;
    const CoreShape& circ = (rect == &a) ? b : a;
    const BBox& box = rect->poly->box();
    const Vec c = circ.a;
    if (c.x < box.minx || c.x > box.maxx || c.y < box.miny || c.y > box.maxy) return true;
    const double d = std::min({c.x - box.minx, box.maxx - c.x, c.y - box.miny, box.maxy - c.y});
    const std::int64_t r = kicad_half(circ.r);
    if (d > static_cast<double>(r) + 1.0) return false;
    return static_cast<std::int64_t>(std::floor(d)) - r <= 0;
}

// KiCad's Collide(SHAPE_ARC, SHAPE_SEGMENT) (shape_collisions.cpp:711, shape_arc.cpp:261-342):
// tests candidates [circle∩seg, nearest(center), nearest(start), nearest(end), seg.A, seg.B]
// against the arc with aClearance = lim + seg_r, overwriting *aActual on every colliding
// candidate and stopping early only when *aActual == 0 (within arc_r of the arc). When no
// candidate lies within arc_r, the last colliding candidate decides *aActual - seg_r; if that
// is positive, KiCad reports clearance instead of shorting_items.
inline bool kicad_arc_seg_shorts(const CoreShape& a, const CoreShape& b, double lim) {
    if (a.curved == b.curved) return true;
    const CoreShape& arc = a.curved ? a : b;
    const CoreShape& seg = a.curved ? b : a;
    if (seg.poly || seg.circle) return true;
    if (!(lim >= 0 && lim < 1e15)) return true;
    const std::int64_t seg_r = kicad_half(seg.r);
    const std::int64_t arc_r = kicad_half(arc.r);
    const std::int64_t clear = static_cast<std::int64_t>(std::llround(lim)) + seg_r;
    const double ends = length(arc.arc.e - arc.arc.s);
    if (kicad_ring_sweep(arc.arc) && (ends == 0 || ends < static_cast<double>(clear))) return true;

    Vec candidates[7];
    int n = 0;
    auto push = [&](Vec p) { candidates[n++] = {std::round(p.x), std::round(p.y)}; };
    const Vec ab = seg.b - seg.a;
    const Vec ac = seg.a - arc.arc.c;
    const double A = dot(ab, ab);
    const double B = 2.0 * dot(ac, ab);
    const double C = dot(ac, ac) - arc.arc.r * arc.arc.r;
    const double disc = B * B - 4.0 * A * C;
    if (A > 0 && disc >= 0) {
        const double sq = std::sqrt(disc);
        for (double t : {(-B - sq) / (2.0 * A), (-B + sq) / (2.0 * A)}) {
            if (t >= 0.0 && t <= 1.0) push(seg.a + ab * t);
        }
    }
    push(closest_point_segment(arc.arc.c, seg.a, seg.b).pb);
    push(closest_point_segment(arc.arc.s, seg.a, seg.b).pb);
    push(closest_point_segment(arc.arc.e, seg.a, seg.b).pb);
    push(seg.a);
    push(seg.b);

    const std::int64_t min_dist = clear + arc_r;
    std::int64_t last_actual = -1;
    for (int i = 0; i < n; ++i) {
        const double dist = closest_point_arc(candidates[i], arc.arc).dist;
        if (!(dist <= static_cast<double>(min_dist) + 1.0)) continue;
        const std::int64_t idist = std::llround(dist);
        if (idist <= min_dist) {
            const std::int64_t actual = std::max<std::int64_t>(0, idist - arc_r);
            if (actual == 0) return true;
            last_actual = actual;
        }
    }
    if (last_actual < 0) return true;
    return std::max<std::int64_t>(0, last_actual - seg_r) == 0;
}

}  // namespace hd
