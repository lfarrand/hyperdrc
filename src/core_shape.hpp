// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: the shape cores the checker and the connectivity pass measure between. Every
// copper or hole shape is all points within `r` of a core: a point or segment a-b, an exact
// arc, or a polygon.

#include "hd/geometry.hpp"
#include "hd/pad.hpp"
#include "hd/polygon.hpp"

namespace hd {

struct CoreShape {
    Vec a, b;
    bool curved = false;
    Arc arc;                         // when curved
    const Polygon* poly = nullptr;   // when set, the core is this polygon (a, b unused)
    double r = 0;
};

inline CoreShape core_of(const PadCopper& c, const PadPart& p) {
    CoreShape s;
    s.a = p.a;
    s.b = p.b;
    s.curved = p.curved;
    s.arc = p.geom;
    if (p.poly >= 0) s.poly = &c.polys[static_cast<std::size_t>(p.poly)];
    s.r = p.radius;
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

}  // namespace hd
