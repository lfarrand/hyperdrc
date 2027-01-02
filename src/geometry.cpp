// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/geometry.hpp"

#include <numbers>

namespace hd {

namespace {
constexpr double kTwoPi = 2 * std::numbers::pi;

// Counter-clockwise angle from `from` to `to`, in [0, 2pi).
double ccw(double from, double to) {
    double d = std::fmod(to - from, kTwoPi);
    if (d < 0) d += kTwoPi;
    return d >= kTwoPi ? 0 : d;
}

Vec on_circle(const Arc& a, double angle) { return {a.c.x + a.r * std::cos(angle), a.c.y + a.r * std::sin(angle)}; }

void keep_min(Closest& best, const Closest& c) {
    if (c.dist < best.dist) best = c;
}

Closest swapped(const Closest& c) { return {c.dist, c.pb, c.pa}; }
}  // namespace

bool circle_through(Vec a, Vec b, Vec c, Vec& centre, double& radius) {
    double d = 2 * cross(b - a, c - a);
    double scale = std::max({length(b - a), length(c - a), length(c - b)});
    if (scale == 0 || std::abs(d) <= 1e-12 * scale * scale) return false;
    Vec ab = b - a, ac = c - a;
    double ab2 = dot(ab, ab), ac2 = dot(ac, ac);
    Vec off{(ac.y * ab2 - ab.y * ac2) / d, (ab.x * ac2 - ac.x * ab2) / d};
    centre = a + off;
    radius = length(off);
    return true;
}

bool make_arc(Vec start, Vec mid, Vec end, Arc& out) {
    Vec c;
    double r = 0;
    if (!circle_through(start, mid, end, c, r)) return false;
    double t0 = std::atan2(start.y - c.y, start.x - c.x);
    double tm = std::atan2(mid.y - c.y, mid.x - c.x);
    double t1 = std::atan2(end.y - c.y, end.x - c.x);
    double sweep = ccw(t0, t1);
    out = {};
    out.mid = mid;
    out.c = c;
    out.r = r;
    if (ccw(t0, tm) <= sweep) {  // counter-clockwise start -> end passes through mid
        out.a0 = t0;
        out.sweep = sweep;
        out.s = start;
        out.e = end;
    } else {  // clockwise: store it counter-clockwise from end to start
        out.reversed = true;
        out.a0 = t1;
        out.sweep = kTwoPi - sweep;
        out.s = end;
        out.e = start;
    }
    return true;
}

Arc full_circle(Vec centre, double radius) {
    Arc a;
    a.c = centre;
    a.r = radius;
    a.a0 = 0;
    a.sweep = kTwoPi;
    a.mid = {centre.x - radius, centre.y};
    a.s = a.e = {centre.x + radius, centre.y};
    return a;
}

bool angle_in(const Arc& arc, Vec p) {
    if (arc.sweep >= kTwoPi) return true;
    Vec d = p - arc.c;
    if (d.x == 0 && d.y == 0) return true;  // every direction
    return ccw(arc.a0, std::atan2(d.y, d.x)) <= arc.sweep;
}

BBox arc_box(const Arc& arc, double r) {
    BBox b = segment_box(arc.s, arc.e, 0);
    // SHAPE_ARC::update_values includes the saved midpoint. The rounded centre
    // can put it outside the circle, and the two chords must stay in the box.
    b.minx = std::min(b.minx, arc.mid.x);
    b.miny = std::min(b.miny, arc.mid.y);
    b.maxx = std::max(b.maxx, arc.mid.x);
    b.maxy = std::max(b.maxy, arc.mid.y);
    for (int q = 0; q < 4; ++q) {
        double ang = q * std::numbers::pi / 2;
        if (arc.sweep >= kTwoPi || ccw(arc.a0, ang) <= arc.sweep) {
            Vec p = on_circle(arc, ang);
            b.minx = std::min(b.minx, p.x);
            b.miny = std::min(b.miny, p.y);
            b.maxx = std::max(b.maxx, p.x);
            b.maxy = std::max(b.maxy, p.y);
        }
    }
    return {b.minx - r, b.miny - r, b.maxx + r, b.maxy + r};
}

Closest closest_point_segment(Vec p, Vec a, Vec b) {
    Vec ab = b - a;
    double len2 = dot(ab, ab);
    double t = len2 > 0 ? std::clamp(dot(p - a, ab) / len2, 0.0, 1.0) : 0.0;
    Vec q = a + ab * t;
    return {length(p - q), p, q};
}

Closest closest_segments(Vec a0, Vec a1, Vec b0, Vec b1) {
    // Proper crossing: distance 0 at the intersection point.
    const Vec ab = a1 - a0;
    const Vec cd = b1 - b0;
    const double c1 = cross(ab, b0 - a0);
    const double c2 = cross(ab, b1 - a0);
    if ((c1 > 0 && c2 < 0) || (c1 < 0 && c2 > 0)) {
        const double c3 = cross(cd, a0 - b0);
        const double c4 = cross(cd, a1 - b0);
        if ((c3 > 0 && c4 < 0) || (c3 < 0 && c4 > 0)) {
            const double t = cross(b0 - a0, cd) / cross(ab, cd);
            const Vec p = a0 + ab * t;
            return {0.0, p, p};
        }
    }
    // Otherwise (including touching and collinear overlap) the minimum is at an endpoint.
    // Reuse ab_len2 and cd_len2 and defer std::sqrt until squared distance can beat best.
    const double cd_len2 = dot(cd, cd);
    const auto proj = [](Vec p, Vec s, Vec ds, double len2) -> Vec {
        if (len2 <= 0) return s;
        const double t = std::clamp(dot(p - s, ds) / len2, 0.0, 1.0);
        return s + ds * t;
    };
    const Vec q0 = proj(a0, b0, cd, cd_len2);
    double best_sq = dot(a0 - q0, a0 - q0);
    double best_d = std::sqrt(best_sq);
    Closest best{best_d, a0, q0};
    auto offer = [&](Vec pa, Vec pb) {
        const Vec d = pa - pb;
        const double sq = dot(d, d);
        if (sq < best_sq) {
            const double dist = std::sqrt(sq);
            if (dist < best.dist) {
                best_sq = sq;
                best = {dist, pa, pb};
            }
        }
    };
    // A round pad or hole has a point for its centre line. The
    // second projection is identical. Keep both endpoint tests because
    // rounding the projection can move it past the nearest endpoint.
    if (a0.x == a1.x && a0.y == a1.y) {
        offer(a0, b0);
        offer(a0, b1);
        return best;
    }
    offer(a1, proj(a1, b0, cd, cd_len2));
    const double ab_len2 = dot(ab, ab);
    offer(proj(b0, a0, ab, ab_len2), b0);
    offer(proj(b1, a0, ab, ab_len2), b1);
    return best;
}

Closest closest_point_arc(Vec p, const Arc& arc) {
    Vec d = p - arc.c;
    double len = length(d);
    if (angle_in(arc, p)) {
        // The witness is stepped from p, not from the centre: a near-straight arc's centre is
        // far away (hundreds of metres for three nearly collinear points), and c + d * (r / len)
        // then carries a rounding error near 1e-4 nm, so the two witness points no longer
        // measured the distance (fuzz_geometry, fuzz/corpus_geometry/near-straight-arc). Same
        // point in exact arithmetic; the distance itself is unchanged.
        // At the centre any direction in the sweep works. KiCad rounds the
        // centre and takes the radius from the file's start. For a clockwise
        // arc, arc.s is the file's end and can be off that circle.
        Vec q = len > 0 ? p - d * ((len - arc.r) / len) : on_circle(arc, arc.a0);
        return {std::abs(len - arc.r), p, q};
    }
    double ds = length(p - arc.s), de = length(p - arc.e);
    return ds <= de ? Closest{ds, p, arc.s} : Closest{de, p, arc.e};
}

Closest closest_segment_arc(Vec a, Vec b, const Arc& arc) {
    // The minimum lies at a segment end, an arc end, the segment point nearest the centre
    // (when its direction is inside the arc), or where the segment crosses the arc.
    Closest best = closest_point_arc(a, arc);
    keep_min(best, closest_point_arc(b, arc));
    keep_min(best, swapped(closest_point_segment(arc.s, a, b)));
    keep_min(best, swapped(closest_point_segment(arc.e, a, b)));
    Closest q = closest_point_segment(arc.c, a, b);  // q.pb: segment point nearest the centre
    if (q.dist > 0 && angle_in(arc, q.pb)) keep_min(best, closest_point_arc(q.pb, arc));
    // Segment-circle intersections.
    Vec ab = b - a, ac = a - arc.c;
    double A = dot(ab, ab), B = 2 * dot(ac, ab), C = dot(ac, ac) - arc.r * arc.r;
    double disc = B * B - 4 * A * C;
    if (A > 0 && disc >= 0) {
        double sq = std::sqrt(disc);
        for (double t : {(-B - sq) / (2 * A), (-B + sq) / (2 * A)}) {
            if (t < 0 || t > 1) continue;
            Vec p = a + ab * t;
            if (angle_in(arc, p)) keep_min(best, {0.0, p, p});
        }
    }
    return best;
}

Closest closest_arcs(const Arc& x, const Arc& y) {
    // The minimum lies at an end of either arc, on the line through both centres, or where
    // the arcs cross.
    Closest best = closest_point_arc(x.s, y);
    keep_min(best, closest_point_arc(x.e, y));
    keep_min(best, swapped(closest_point_arc(y.s, x)));
    keep_min(best, swapped(closest_point_arc(y.e, x)));
    Vec d = y.c - x.c;
    double dl = length(d);
    if (dl > 0) {
        Vec u = d * (1 / dl);
        for (double sgn : {1.0, -1.0}) {
            Vec px = x.c + u * (sgn * x.r);
            if (angle_in(x, px)) keep_min(best, closest_point_arc(px, y));
            Vec py = y.c - u * (sgn * y.r);
            if (angle_in(y, py)) keep_min(best, swapped(closest_point_arc(py, x)));
        }
        // Circle-circle intersections.
        if (dl <= x.r + y.r && dl >= std::abs(x.r - y.r)) {
            double along = (dl * dl + x.r * x.r - y.r * y.r) / (2 * dl);
            double h = std::sqrt(std::max(0.0, x.r * x.r - along * along));
            Vec base = x.c + u * along;
            Vec n{-u.y, u.x};
            for (double sgn : {1.0, -1.0}) {
                Vec p = base + n * (sgn * h);
                if (angle_in(x, p) && angle_in(y, p)) keep_min(best, {0.0, p, p});
            }
        }
    } else {
        // Concentric: wherever the sweeps overlap, the gap is the difference of the radii.
        for (const Arc* a : {&x, &y}) {
            const Arc& other = a == &x ? y : x;
            for (double angle : {a->a0, a->a0 + a->sweep}) {
                if (ccw(other.a0, angle) > other.sweep) continue;
                // Use both measured radii along the same direction. A saved
                // endpoint can be off its circle or even at the centre.
                keep_min(best, {std::abs(x.r - y.r), on_circle(x, angle), on_circle(y, angle)});
            }
        }
    }
    return best;
}

}  // namespace hd
