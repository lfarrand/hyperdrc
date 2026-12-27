// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: the shapes of tracks, vias and pads, and KiCad's overlap test between two shapes.
// The connectivity pass and the dangling test use them.

#include <vector>

#include "core_shape.hpp"
#include "hd/board.hpp"
#include "kicad_arc.hpp"
#include "kicad_arc_collide.hpp"

namespace hd {

inline void graphic_shapes(const CopperGraphic& g, std::vector<CoreShape>& out) {
    for (const auto& part : g.copper.parts) out.push_back(core_of(g.copper, part));
}

inline CoreShape track_shape(const Track& t) {
    CoreShape s;
    s.a = t.a;
    s.b = t.b;
    s.curved = t.curved;
    s.arc = t.geom;
    if (t.curved) s.mid = &t.mid;
    s.r = t.width / 2;
    return s;
}

// A via's copper, or its bare hole.
inline CoreShape via_shape(const Via& v, bool bare, int layer) {
    CoreShape s;
    s.a = s.b = v.at;
    s.r = (bare ? v.drill : v.size_on(layer)) / 2;
    s.circle = true;  // KiCad's via shape, flashed or not, is a SHAPE_CIRCLE
    return s;
}

// Adds a pad's shapes to `out`: Pad::copper[variant], or its bare hole when variant is -1.
inline void pad_shapes(const Pad& p, int variant, std::vector<CoreShape>& out) {
    if (variant < 0) {
        CoreShape s;
        s.a = p.hole.a;
        s.b = p.hole.b;
        s.r = p.hole.radius;
        out.push_back(s);
        return;
    }
    const PadCopper& c = p.copper[static_cast<std::size_t>(variant)];
    for (const auto& part : c.parts) out.push_back(core_of(c, part));
}

inline bool overlap(const CoreShape& p, const CoreShape& q);

// The same where p is an arc: not the exact distance (kicad_arc_collide.hpp).
inline bool arc_overlap(const CoreShape& p, const CoreShape& q) {
    auto line = [](const CoreShape& s) {
        CoreShape l;
        l.a = s.a;
        l.b = s.b;
        l.r = s.r;
        return l;
    };
    // An arc that is a line to the nanometre is a segment.
    if (kicad_effective_line(p.a, *p.mid, p.b)) return overlap(line(p), q);
    if (q.mid && kicad_effective_line(q.a, *q.mid, q.b)) return arc_overlap(p, line(q));
    const kicad_arc::ArcShape arc(p.a, *p.mid, p.b, 2 * p.r);
    const double r = std::trunc(q.r);
    // KiCad checks both orders. For concentric arcs the first endpoint can decide the result.
    if (q.mid) {
        const kicad_arc::ArcShape other(q.a, *q.mid, q.b, 2 * q.r);
        if (!arc.large() && !other.large()) return arc.meets_arc(other) || other.meets_arc(arc);
    } else if (!arc.large()) {
        if (q.circle) return arc.meets_circle(q.a, q.r);
        if (!q.poly) return arc.meets_segment(q.a, q.b, r);
        // A rounded rectangle, or a polygon with a stroke, is the polygon and a segment on each edge.
        if (r > 0)
            for (std::size_t i = 0; i < q.poly->edge_count(); ++i)
                if (arc.meets_segment(q.poly->edge_a(i), q.poly->edge_b(i), r)) return true;
        if (q.rect) return arc.meets_rect(q.poly->box());
        return std::round(closest_arc_polygon(p.arc, *q.poly, p.r + 1).dist) <= std::trunc(p.r);  // touching counts
    }
    const double d = closest_cores(p, q, p.r + q.r + 1).dist;
    // For a large arc against a segment, SHAPE_ARC::Collide tests points on
    // both chords. A projection onto a chord can connect a separated segment.
    if (!q.curved && !q.poly && !q.circle)
        if (const auto hit = kicad_int::arc_collision(p, q, d - p.r - q.r, 0)) return hit->hit;
    return d == 0 || d - p.r - q.r < 0;
}

// KiCad's Collide with no clearance: overlapping, not just touching (or cores meeting).
inline bool overlap(const CoreShape& p, const CoreShape& q) {
    if (const auto ring = kicad_ring_gap(p, q, 0)) return ring->gap < 0;
    if (p.mid) return arc_overlap(p, q);
    if (q.mid) return arc_overlap(q, p);
    const double d = closest_cores(p, q, p.r + q.r + 1).dist;
    // At a tie within a nanometre, KiCad's integer arithmetic decides (kicad_int.hpp).
    if (p.poly || q.poly)
        if (const auto hit = kicad_int::collision(p, q, d - p.r - q.r, 0)) return hit->hit;
    if (const auto t = kicad_tie(p, q, d - p.r - q.r)) return kicad_int::collides(*t, 0, kicad_half(p.r), kicad_half(q.r));
    return d == 0 || d - p.r - q.r < 0;
}

}  // namespace hd
