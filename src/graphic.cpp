// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/graphic.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

#include "copper_builder.hpp"
#include "core_shape.hpp"
#include "curve_utils.hpp"
#include "graphic_outline.hpp"
#include "kicad_arc.hpp"
#include "text.hpp"
#include "kicad_int.hpp"
#include "kicad_creep.hpp"

namespace hd {

namespace {

constexpr double kPi = std::numbers::pi;

bool same(Vec a, Vec b) { return a.x == b.x && a.y == b.y; }
Vec rounded(Vec v) { return {std::round(v.x), std::round(v.y)}; }
// An int parameter given a double.
double to_int(double v) { return std::trunc(v); }

// SHAPE_ARC: three points, and the centre KiCad computes from them (whole nm).
struct GraphicArcPoints {
    Vec start, mid, end;
};

// SHAPE_ARC(centre, start, angle): the angle increasing from x to y.
GraphicArcPoints arc_about(Vec centre, Vec start, double angle_deg) {
    const Vec v = start - centre;
    auto turned = [&](double deg) {
        const double s = kicad_sin(deg), c = kicad_cos(deg);
        return rounded({centre.x + v.x * c - v.y * s, centre.y + v.x * s + v.y * c});
    };
    return {start, turned(angle_deg / 2), turned(angle_deg)};
}

// GetArcToSegmentCount, CircleToEndSegmentDeltaRadius (geometry_utils.cpp).
int arc_segments(double radius, double max_error, double angle_deg) {
    const double r = std::max(1.0, to_int(radius)), e = std::max(1.0, max_error);
    double step = 180 / kPi * std::acos(1.0 - e / r) * 2;
    step = std::isnan(step) ? 45.0 : std::min(45.0, step);  // at least 8 to the circle
    return std::max(static_cast<int>(std::round(std::abs(angle_deg) / step)), 2);
}
double end_segment_delta(double radius, int segments) {
    const double alpha = kPi / (segments <= 2 ? 3 : segments);
    return std::round(std::abs(to_int(radius) * (1 - 1 / std::cos(alpha))));
}

// ---- BEZIER_POLY (bezier_curves.cpp), four control points ----

using Bezier = std::array<Vec, 4>;

bool is_flat(const Bezier& c, double max_error) {
    const Vec delta = c[3] - c[0];
    const double cross1 = cross(delta, c[1] - c[0]), cross2 = cross(delta, c[2] - c[0]);
    const double inv = 1.0 / dot(delta, delta);
    const double d1 = (cross1 * cross1) * inv, d2 = (cross2 * cross2) * inv;
    const double factor = cross1 * cross2 > 0.0 ? 3.0 / 4.0 : 4.0 / 9.0;
    const double f2 = factor * factor, tol = max_error * max_error;
    return d1 * f2 <= tol && d2 * f2 <= tol;
}

void subdivide(const Bezier& c, double t, Bezier& left, Bezier& right) {
    const Vec left1 = c[0] + (c[1] - c[0]) * t;
    const Vec tmp = c[1] + (c[2] - c[1]) * t;
    const Vec left2 = left1 + (tmp - left1) * t;
    const Vec right2 = c[2] + (c[3] - c[2]) * t;
    const Vec right1 = tmp + (right2 - tmp) * t;
    const Vec shared = left2 + (right1 - left2) * t;
    left = {c[0], left1, left2, shared};
    right = {shared, right1, right2, c[3]};
}

// KiCad's loops end by themselves on every curve a board can hold; the caps only keep a hostile
// file from running on (a chord of 1 nm on a curve of 1 km would need more).
constexpr std::size_t kMaxPoints = 100000;

void recursive_segmentation(const Bezier& curve, std::vector<Vec>& out, double max_error) {
    std::vector<Bezier> stack{curve};
    while (!stack.empty() && out.size() < kMaxPoints && stack.size() < 200) {
        Bezier& top = stack.back();
        if (same(top[3], top[0])) {
            stack.pop_back();
        } else if (is_flat(top, max_error)) {
            out.push_back(top[3]);
            stack.pop_back();
        } else {
            Bezier left, right;
            subdivide(top, 0.5, left, right);
            top = right;
            stack.push_back(left);
        }
    }
}

int inflections_quick(const Bezier& c) {
    const Vec d21 = c[1] - c[0], d32 = c[2] - c[1], d43 = c[3] - c[2];
    if (cross(d21, d32) * cross(d32, d43) < 0.0) return 1;
    if (cross(d21, d32) * cross(d21, d43) > 0.0) return 0;
    return (dot(d21, d32) > 0.0) != (dot(d32, d43) > 0.0) ? 0 : -1;
}

int find_inflections(const Bezier& p, double& t1_out, double& t2_out) {
    const Vec A{-p[0].x + 3 * p[1].x - 3 * p[2].x + p[3].x, -p[0].y + 3 * p[1].y - 3 * p[2].y + p[3].y};
    const Vec B{3 * p[0].x - 6 * p[1].x + 3 * p[2].x, 3 * p[0].y - 6 * p[1].y + 3 * p[2].y};
    const Vec C{-3 * p[0].x + 3 * p[1].x, -3 * p[0].y + 3 * p[1].y};
    const double a = 3 * cross(A, B), b = 3 * cross(A, C), c = cross(B, C);
    const double r2 = b * b - 4 * a * c;
    t1_out = t2_out = 0;
    if (!(r2 >= 0.0) || a == 0.0) return 0;
    const double r = std::sqrt(r2);
    double t1 = (-b + r) / (2 * a), t2 = (-b - r) / (2 * a);
    const bool in1 = t1 > 0.0 && t1 < 1.0, in2 = t2 > 0.0 && t2 < 1.0;
    if (in1 && in2) {
        if (t1 > t2) std::swap(t1, t2);
        t1_out = t1;
        t2_out = t2;
        return t2 - t1 > 0.00001 ? 2 : 1;
    }
    if (in1 || in2) {
        t1_out = in1 ? t1 : t2;
        return 1;
    }
    return 0;
}

double third_point_deviation(const Bezier& c) {
    const Vec delta = c[1] - c[0];
    const double len_sq = dot(delta, delta);
    if (len_sq < 1e-6) return 0.0;
    const double len = std::sqrt(len_sq);
    const double r = (c[1].y - c[0].y) / len, s = (c[0].x - c[1].x) / len;
    const double u = (c[1].x * c[0].y - c[0].x * c[1].y) / len;
    return std::abs(r * c[2].x + s * c[2].y + u);
}

void parabolic_approximation(Bezier c, std::vector<Vec>& out, double max_error) {
    while (out.size() < kMaxPoints) {
        for (Vec v : c)
            if (std::isnan(v.x) || std::isnan(v.y)) return;
        if (is_flat(c, max_error)) {
            out.push_back(c[3]);
            return;
        }
        const double t = 2 * std::sqrt(max_error / (3.0 * third_point_deviation(c)));
        if (t > 1.0) {
            recursive_segmentation(c, out, max_error);
            return;
        }
        Bezier first, rest;
        subdivide(c, t, first, rest);
        if (is_flat(first, max_error)) out.push_back(first[3]);
        else recursive_segmentation(first, out, max_error);
        c = rest;
    }
}

// ---- rounded rectangles (roundrect.cpp) ----

// One side of the outline of a rounded rectangle: a straight run to `p`, or an arc.
struct RectPiece {
    bool arc = false;
    Vec p;
    GraphicArcPoints a;
};

// The outline's pieces in KiCad's order, the first a point.
std::vector<RectPiece> round_rect_pieces(Vec corner, Vec opposite, double radius) {
    const Vec p0{std::min(corner.x, opposite.x), std::min(corner.y, opposite.y)};
    const double w = std::abs(opposite.x - corner.x), h = std::abs(opposite.y - corner.y);
    const double r = std::clamp(radius, 0.0, std::trunc(std::min(w, h) / 2));
    std::vector<RectPiece> out;
    if (w <= 0 || h <= 0) return out;
    out.reserve(9);  // The first point, four straight sides and four corner arcs.
    auto point = [&](double x, double y) { out.push_back({false, p0 + Vec{x, y}, {}}); };
    // An arc about c (from p0), from c + from, through `angle` degrees.
    auto arc = [&](Vec c, Vec from, double angle) { out.push_back({true, {}, arc_about(p0 + c, p0 + c + from, angle)}); };
    const double xe = w - 2 * r, ye = h - 2 * r;
    if (r == 0) {
        point(0, 0);
        point(w, 0);
        point(w, h);
        point(0, h);
    } else if (xe == 0 && ye == 0) {
        arc({r, r}, {-r, 0}, 360);
    } else if (xe > 0) {
        point(r, 0);
        point(r + xe, 0);
        if (ye > 0) {
            arc({r + xe, r}, {0, -r}, 90);
            point(w, r + ye);
            arc({r + xe, r + ye}, {r, 0}, 90);
        } else {
            arc({r + xe, r}, {0, -r}, 180);
        }
        point(r, h);
        if (ye > 0) {
            arc({r, r + ye}, {0, r}, 90);
            point(0, r);
            arc({r, r}, {-r, 0}, 90);
        } else {
            arc({r, r}, {0, r}, 180);
        }
    } else {
        point(0, r);
        arc({r, r}, {-r, 0}, 180);
        point(w, r + ye);
        arc({r, r + ye}, {r, 0}, 180);
    }
    return out;
}

// A closed outline doesn't repeat its first point (SHAPE_LINE_CHAIN::mergeFirstLastPointIfNeeded).
void close_outline(std::vector<Vec>& pts) {
    while (pts.size() > 1 && same(pts.front(), pts.back())) pts.pop_back();
}

void add_arc(CopperBuilder& out, const GraphicArcPoints& a, double r) {
    if (same(a.start, a.end)) {
        // A whole circle: KiCad puts its centre halfway to the mid point.
        if (same(a.start, a.mid)) out.stroke(a.start, a.end, r);
        else out.full_circle_ring((a.start + a.mid) * 0.5, a.start, r);
    } else if (is_straight_arc(a.start, a.mid, a.end)) {
        out.stroke(a.start, a.end, r);
    } else {
        out.arc(a.start, a.mid, a.end, r);
    }
}

// A closed outline: its inside, and its sides as strokes. A stroke of no width adds nothing to
// a filled outline.
void add_outline(CopperBuilder& out, const std::vector<Vec>& pts, bool filled, double r) {
    if (pts.empty()) return;
    const bool area = filled && pts.size() >= 3;
    if (area) out.polygon(pts, 0);
    if (area && r <= 0) return;
    for (std::size_t i = 0; i < pts.size(); ++i) out.stroke(pts[i], pts[(i + 1) % pts.size()], r);
}

// TransformOvalToPolygon, ERROR_OUTSIDE. The corrected end caps
// have a flat face at each end. Trim the sides to the stroke width.
std::vector<Vec> stroke_outline(const GraphicGeom& line, double error) {
    if (line.pts.size() != 2) return {};
    Vec a = line.pts[0], b = line.pts[1];
    if (a.x > b.x) std::swap(a, b);
    const double radius = std::trunc(line.width / 2);
    const double len = std::round(length(b - a));
    if (radius < 1 || len < 1) return {};
    const int n = (arc_segments(radius, error, 360) + 7) / 8 * 8;
    // Clipping two convex boundaries takes quadratic time. Extreme
    // radius to tolerance ratios leave this net-tie check incomplete.
    if (n > 1024) return {};
    const double outer = radius + end_segment_delta(radius, n);
    const double angle = -std::atan2(b.y - a.y, b.x - a.x) * 180 / kPi;
    std::vector<Vec> ring;
    for (int sign : {1, -1}) {
        for (int i = 0; i < n / 2; ++i) {
            const double theta = (2 * i + 1) * kPi / n;
            const double x = std::round(outer * std::sin(theta));
            const double y = std::clamp(std::round(outer * std::cos(theta)), -radius, radius);
            const Vec corner{sign > 0 ? len + x : -x, sign * y};
            append_outline_point(ring, a + rotate_board(corner, angle));
        }
    }
    return ring;
}

// Clip a segment to the half planes of a clockwise convex ring.
// A common edge joins two polygons. For the exposed boundary, cancel
// opposite edges and retain edges that have the same direction.
std::pair<double, double> clip_edge(Vec a, Vec d, const std::vector<Vec>& ring, bool boundary) {
    double lo = 0, hi = 1;
    for (std::size_t j = 0; j < ring.size() && lo < hi; ++j) {
        const Vec b = ring[j], e = ring[(j + 1) % ring.size()] - b;
        const double side = cross(e, a - b), slope = cross(e, d);
        if (slope > 0) hi = std::min(hi, -side / slope);
        else if (slope < 0) lo = std::max(lo, -side / slope);
        else if (side > 0 || (boundary && side == 0 && dot(e, d) > 0)) lo = 1;
    }
    return {lo, hi};
}

bool edge_inside(const std::vector<Vec>& ring, const std::vector<Vec>& other) {
    for (std::size_t i = 0; i < ring.size(); ++i) {
        const Vec a = ring[i], d = ring[(i + 1) % ring.size()] - a;
        const auto [lo, hi] = clip_edge(a, d, other, false);
        if (lo < hi) return true;
    }
    return false;
}

// SHAPE_LINE_CHAIN::NearestPoint compares whole nm before it projects
// onto the winning edge. Translate to the pad midpoint to keep products
// in range even when the footprint is far from the board origin.
struct NearestEdges {
    Vec mid;
    std::vector<Vec> points;
    double best = kNoLimit;
    bool valid = true;

    explicit NearestEdges(Vec p) : mid{std::trunc(p.x), std::trunc(p.y)} {}

    void consider(Vec a, Vec b) {
        a = a - mid;
        b = b - mid;
        if (std::max({std::abs(a.x), std::abs(a.y), std::abs(b.x), std::abs(b.y)}) > 1e9) {
            valid = false;
            return;
        }
        const kicad_int::P start{std::llround(a.x), std::llround(a.y)}, end{std::llround(b.x), std::llround(b.y)};
        const auto dist = static_cast<double>(kicad_int::isqrt(kicad_int::squared_distance(start, end, {})));
        if (dist > best) return;
        if (dist < best) points.clear();
        best = dist;
        const auto pos = kicad_int::nearest_point(start, end, {});
        const Vec v = mid + Vec{static_cast<double>(pos.x), static_cast<double>(pos.y)};
        if (points.empty() || !same(points.back(), v)) points.push_back(v);
    }
};

void exposed_edges(const std::vector<Vec>& ring, const std::vector<Vec>& other, NearestEdges& nearest) {
    for (std::size_t i = 0; i < ring.size(); ++i) {
        const Vec a = ring[i], d = ring[(i + 1) % ring.size()] - a;
        const auto [lo, hi] = clip_edge(a, d, other, true);
        // The simplified ring runs in the reverse direction.
        if (lo >= hi) nearest.consider(a + d, a);
        else {
            if (lo > 0) nearest.consider(rounded(a + d * lo), a);
            if (hi < 1) nearest.consider(a + d, rounded(a + d * hi));
        }
    }
}

}  // namespace

Polygon line_outline(const GraphicGeom& line, double max_error) {
    auto ring = stroke_outline(line, max_error);
    if (ring.size() < 3) return {};
    // A very narrow stroke can lose convexity during rounding.
    for (std::size_t i = 0; i < ring.size(); ++i) {
        const Vec a = ring[i], b = ring[(i + 1) % ring.size()], c = ring[(i + 2) % ring.size()];
        if (cross(b - a, c - b) > 0) return {};
    }
    return Polygon({std::move(ring)});
}

bool convex_outlines_meet(const Polygon& a, const Polygon& b) {
    if (a.empty() || b.empty() || !a.box().overlaps(b.box())) return false;
    return edge_inside(a.rings()[0], b.rings()[0]) || edge_inside(b.rings()[0], a.rings()[0]);
}

std::vector<Vec> union_witnesses(const GraphicGeom& first, const GraphicGeom& second, Vec point,
                                 const Polygon& left, const Polygon& right) {
    if (left.empty() || right.empty()) return {};
    const auto& a = left.rings()[0];
    const auto& b = right.rings()[0];
    NearestEdges nearest(point);
    exposed_edges(a, b, nearest);
    exposed_edges(b, a, nearest);
    if (!nearest.valid) return {};
    auto& hits = nearest.points;
    if (hits.size() > 1 && same(hits.front(), hits.back())) hits.pop_back();
    // For equal, collinear strokes with facing end caps, Simplify visits
    // the upper notch first on a horizontal pair and the left notch
    // first on a vertical pair. Do not apply this order to other unions.
    if (hits.size() == 2 && first.shape == GraphicShape::Line && second.shape == GraphicShape::Line && first.width == second.width) {
        const Vec u = first.pts[0], v = first.pts[1], w = second.pts[0], z = second.pts[1];
        // The inner edges of a right angle meet at a concave vertex.
        // For equal arms with the pads at their ends the incoming edge
        // is first in the simplified outline, in either file order.
        for (const Vec corner : {u, v}) {
            if (!same(corner, w) && !same(corner, z)) continue;
            const Vec a_end = same(corner, u) ? v : u, b_end = same(corner, w) ? z : w;
            const Vec da = a_end - corner, db = b_end - corner;
            if (dot(da, db) == 0 && dot(da, da) == dot(db, db) && same((a_end + b_end) * 0.5, point)) {
                const double turn = cross(hits[0] - corner, hits[1] - corner);
                if (turn != 0) return {turn > 0 ? hits[0] : hits[1]};
            }
        }
        auto apart = [](double i, double j, double k, double l) {
            return std::max(i, j) < std::min(k, l) || std::max(k, l) < std::min(i, j);
        };
        if (u.y == v.y && u.y == w.y && u.y == z.y && apart(u.x, v.x, w.x, z.x) && hits[0].x == hits[1].x)
            return {hits[0].y < hits[1].y ? hits[0] : hits[1]};
        if (u.x == v.x && u.x == w.x && u.x == z.x && apart(u.y, v.y, w.y, z.y) && hits[0].y == hits[1].y)
            return {hits[0].x < hits[1].x ? hits[0] : hits[1]};
    }
    return std::move(hits);
}

std::vector<Vec> outline_witnesses(const std::vector<Vec>& ring, Vec point) {
    NearestEdges nearest(point);
    bool rect = ring.size() == 4;
    for (std::size_t i = 0; i < ring.size(); ++i) {
        const Vec a = ring[i], b = ring[(i + 1) % ring.size()];
        rect = rect && (a.x == b.x || a.y == b.y);
        nearest.consider(a, b);
    }
    if (!nearest.valid) return {};
    if (rect) {
        // Simplify starts at maximum x and y and goes towards minimum x.
        // The winding and first vertex of the saved polygon do not matter.
        const auto [a, b] = std::minmax(ring[0].x, ring[2].x);
        const auto [c, d] = std::minmax(ring[0].y, ring[2].y);
        NearestEdges ordered(point);
        ordered.consider({b, d}, {a, d});
        ordered.consider({a, d}, {a, c});
        ordered.consider({a, c}, {b, c});
        ordered.consider({b, c}, {b, d});
        return {ordered.points.front()};
    }
    return std::move(nearest.points);
}

bool is_straight_arc(Vec start, Vec mid, Vec end) {
    if (same(start, end)) return false;
    // The cross product without its rounding error (KiCad's det2): 0 only for points in line.
    const Vec b = mid - start, c0 = end - start;
    const double w = b.y * c0.x;
    if (std::fma(b.x, c0.y, -w) + std::fma(-b.y, c0.x, w) == 0) return true;
    // The centre as KiCad clamps it: at the clamp, it was at or beyond the end of its integers.
    const Vec c = kicad_arc_center(start, mid, end);
    constexpr double lo = -2147483648.0 + 100, hi = 2147483647.0 - 100;
    return !(c.x > lo && c.x < hi && c.y > lo && c.y < hi);
}

void append_outline_point(std::vector<Vec>& outline, Vec p) {
    if (outline.empty() || !same(outline.back(), p)) outline.push_back(p);
}

void append_outline_arc(std::vector<Vec>& outline, Vec start, Vec mid, Vec end, double max_error) {
    const Vec c = kicad_arc_center(start, mid, end);
    double r = length(start - c);
    const double a0 = creep::kicad::angle_of_deg(start - c);
    double sweep = 360;
    if (!same(start, end)) {
        sweep = creep::kicad::angle_of_deg(end - c) - a0;
        if (cross(mid - start, end - start) > 0) {
            if (sweep < 0) sweep += 360;
        } else if (sweep > 0) {
            sweep -= 360;
        }
    }
    const double half_error = std::max(1.0, max_error / 2);
    int n = 0;
    double effective = r;
    if (r >= half_error && closest_point_segment(mid, start, end).dist >= half_error && sweep != 0) {
        n = arc_segments(r, max_error, sweep);
        effective = end_segment_delta(r, static_cast<int>(std::min(n * 360.0 / std::abs(sweep), 1e9)));
    }
    r += effective / 2;
    n *= 2;
    append_outline_point(outline, start);
    for (int i = 1; i < n; i += 2) {
        const double a = a0 + (sweep * i) / n;
        append_outline_point(outline, rounded({c.x + r * kicad_cos(a), c.y + r * kicad_sin(a)}));
    }
    append_outline_point(outline, end);
}

std::vector<Vec> flatten_bezier(Vec start, Vec control1, Vec control2, Vec end, double max_error) {
    const Bezier c{start, control1, control2, end};
    if (max_error <= 0) max_error = 10;
    std::vector<Vec> out{start};
    double t1 = 0, t2 = 0;
    const int found = inflections_quick(c) == 0 ? 0 : find_inflections(c, t1, t2);
    if (found == 0) {
        parabolic_approximation(c, out, max_error);
    } else {
        Bezier first, rest;
        subdivide(c, t1, first, rest);
        parabolic_approximation(first, out, max_error);
        if (found == 1) {
            parabolic_approximation(rest, out, max_error);
        } else if (find_inflections(rest, t1, t2) > 0) {
            Bezier middle, last;
            subdivide(rest, t1, middle, last);
            recursive_segmentation(middle, out, max_error);
            parabolic_approximation(last, out, max_error);
        } else {
            out.push_back(rest[3]);
        }
    }
    for (Vec& v : out) v = rounded(v);
    return out;
}

void GraphicOutline::arc(Vec start, Vec mid, Vec end, double error) {
    append_outline_point(points, start);
    const auto first = points.size() - 1;
    // KiCad stores the chain vertices in the local frame before placement.
    // The mask union uses those vertices even for a filled polygon.
    using polyset::curve::point;
    try {
        for (auto p : polyset::arc_chain(point(start), point(mid), point(end), 0, polyset::curve::integer(error)))
            append_outline_point(points, polyset::curve::vec(p));
    } catch (const std::overflow_error&) {
        // Keep the existing geometry for pair tests. The mask union must
        // report this face as incomplete instead of using these vertices.
        overflow = true;
        append_outline_arc(points, start, mid, end, error);
    }
    // SHAPE_LINE_CHAIN::Append keeps arc indices only for more than two points.
    const bool curved = points.size() > first + 2;
    if (curved) arcs.push_back({first, points.size() - first - 1, mid});
    if (first == 0 && curved) starts_with_arc = true;
    if (points.size() < 2 || !same(points.front(), points.back())) return;
    points.pop_back();
    // fixIndicesRotation moves the start of the closing arc to vertex zero.
    // A vertex shared with the first arc is already an arc start.
    if (curved && !starts_with_arc) {
        std::rotate(points.begin(), points.begin() + static_cast<std::ptrdiff_t>(first), points.end());
        for (auto& a : arcs) a.first = (a.first + points.size() - first) % points.size();
        starts_with_arc = true;
    }
}

GraphicOutline rect_chain(Vec corner, Vec opposite, double radius, double max_error) {
    GraphicOutline outline;
    const double error = to_int(max_error / 5);  // KiCad draws rounded rectangles finer
    for (const RectPiece& p : round_rect_pieces(corner, opposite, radius)) {
        if (p.arc) outline.arc(p.a.start, p.a.mid, p.a.end, error);
        else append_outline_point(outline.points, p.p);
    }
    close_outline(outline.points);
    return outline;
}

std::vector<Vec> round_rect_outline(Vec corner, Vec opposite, double radius, double max_error) {
    return rect_chain(corner, opposite, radius, max_error).points;
}

namespace {
// The sine of a rotation can differ by one double between KiCad builds.
// At a half nm, compute the two doubles that bracket each function. Use
// the nearest for geometry. Keep the marker active if the other can move it.
// Retain the residual in a second double. long double varies by platform.
struct RotationTerm {
    double value = 0, residual = 0;

    void add(double x, double tail) {
        const double sum = value + x, part = sum - value;
        const double error = ((value - (sum - part)) + (x - part)) + (residual + tail);
        value = sum + error;
        residual = (sum - value) + error;
    }

    // Advance x^(n-1)/(n-1)! to x^n/n!, keeping both rounding errors.
    RotationTerm next(double x, int n) const {
        const double p = value * x, q = p / n;
        const double error = std::fma(value, x, -p) + residual * x + std::fma(-q, n, p);
        RotationTerm result{q};
        result.add(error / n, 0);
        return result;
    }

    double other() const { return std::nextafter(value, residual < 0 ? -1.0 : 1.0); }
};

Vec placement_tie(Vec p, double angle, bool& uncertain) {
    double a = std::fmod(angle, 360.0);
    if (a < 0) a += 360.0;
    const double x = a * (std::numbers::pi / 180.0);
    RotationTerm term{1}, sine, cosine{1};
    // For 0 <= x <= 2 pi the first omitted term is below 1e-38.
    for (int n = 1; n <= 64; ++n) {
        term = term.next(x, n);
        auto& sum = (n % 2) ? sine : cosine;
        const int sign = n % 4 < 2 ? 1 : -1;
        sum.add(sign * term.value, sign * term.residual);
    }
    auto turn = [&](double s, double c) { return rounded({p.y * s + p.x * c, p.y * c - p.x * s}); };
    const Vec point = turn(sine.value, cosine.value);
    for (double s : {sine.value, sine.other()})
        for (double c : {cosine.value, cosine.other()})
            if (!same(point, turn(s, c))) uncertain = true;
    return point;
}
}  // namespace

void place_graphic(GraphicGeom& g, Vec at, double angle) {
    const bool exact = std::fmod(angle, 45.0) == 0;
    const double s = exact ? 0 : kicad_sin(angle), c = exact ? 0 : kicad_cos(angle);
    auto place = [&](Vec p, bool& uncertain) {
        if (exact) return rotate_board(p, angle) + at;
        const Vec raw{p.y * s + p.x * c, p.y * c - p.x * s};
        const Vec point = rounded(raw);
        // Allow for the two products and the sum before integer rounding.
        const double margin = 4 * std::numeric_limits<double>::epsilon() * (std::abs(p.x) + std::abs(p.y));
        if (std::max(std::abs(raw.x - point.x), std::abs(raw.y - point.y)) >= 0.5 - margin)
            return placement_tie(p, angle, uncertain) + at;
        return point + at;
    };
    // Only the three-point format uses SetArcOrSegment. A legacy arc
    // already has a centre, even when its rounded points lie on a line.
    if (g.shape == GraphicShape::Arc && !g.arc_centre && is_straight_arc(g.pts[0], g.pts[1], g.pts[2])) {
        g.pts = {g.pts[0], g.pts[2]};
        g.shape = GraphicShape::Line;
    }
    if (g.shape == GraphicShape::Arc) {
        // SetArcGeometry orders the ends before placement. Fitting the
        // three points after rotation can move the centre.
        if (!g.arc_centre) {
            const auto arc = drawn_arc(g.pts[0], g.pts[1], g.pts[2]);
            g.arc_centre = arc.centre;
            g.arc_reversed = !same(arc.start, g.pts[0]);
        }
        g.arc_centre = place(*g.arc_centre, g.position_uncertain);
    }
    if (g.shape == GraphicShape::Rect && std::fmod(angle, 90.0) != 0.0) {
        // KiCad does this while it reads the board, before it has the project's max error.
        // EDA_SHAPE::rotate changes only the outline. The endpoint properties
        // stay in footprint coordinates, and GetCornerRadius keeps its value.
        g.poly_start = g.pts[0];
        g.poly_end = g.pts[1];
        // ROUNDRECT::TransformToPolygon gives an empty chain if either side
        // is zero. A stroke on that chain adds no copper (seed_gate_shapes).
        auto outline = rect_chain(g.pts[0], g.pts[1], g.corner_radius, kDefaultMaxError);
        g.pts = std::move(outline.points);
        g.outline_arcs = std::move(outline.arcs);
        g.outline_overflow = outline.overflow;
        g.shape = GraphicShape::Poly;
    }
    for (auto& arc : g.outline_arcs) arc.mid = place(arc.mid, g.arc_end_uncertain);
    for (std::size_t i = 0; i < g.pts.size(); ++i) {
        bool uncertain = false;
        g.pts[i] = place(g.pts[i], uncertain);
        if (g.shape == GraphicShape::Arc) {
            if (i != 1 && uncertain) g.arc_end_uncertain = true;
        } else if (i == 0) {
            g.position_uncertain = uncertain;
        }
    }
}

Vec graphic_position(const GraphicGeom& g) {
    if (g.pts.empty()) return {};
    if (g.shape == GraphicShape::Arc && g.arc_centre) return *g.arc_centre;
    if (g.shape == GraphicShape::Arc && !is_straight_arc(g.pts[0], g.pts[1], g.pts[2]))
        return kicad_arc_center(g.pts[0], g.pts[1], g.pts[2]);
    return g.pts[0];
}

std::vector<Vec> graphic_anchors(const GraphicGeom& g) {
    const auto& p = g.pts;
    if (p.empty()) return {};
    if (g.fill == "Solid") {
        if (g.shape == GraphicShape::Circle || g.shape == GraphicShape::Arc) return {graphic_position(g)};
        if (g.shape == GraphicShape::Line)
            return {{std::trunc((p[0].x + p[1].x) / 2), std::trunc((p[0].y + p[1].y) / 2)}};
        Vec lo = p[0], hi = p[0];
        for (Vec v : p) {
            lo = {std::min(lo.x, v.x), std::min(lo.y, v.y)};
            hi = {std::max(hi.x, v.x), std::max(hi.y, v.y)};
        }
        // BOX2I::Centre adds half the positive size to the minimum.
        return {{std::floor((lo.x + hi.x) / 2), std::floor((lo.y + hi.y) / 2)}};
    }
    switch (g.shape) {
        case GraphicShape::Circle: {
            const double r = std::max(1.0, std::round(length(p[1] - p[0])));
            return {p[0] + Vec{0, r}, p[0] + Vec{r, 0}, p[0] - Vec{0, r}, p[0] - Vec{r, 0}};
        }
        case GraphicShape::Arc: return {p[1], p[0], p[2]};
        case GraphicShape::Rect: return {p[0], {p[1].x, p[0].y}, p[1], {p[0].x, p[1].y}};
        case GraphicShape::Poly: return p;
        default: return {p.front(), p.back()};
    }
}

// A polygon's stroke follows the chords, but SHAPE_SIMPLE::Collide(SEG)
// delegates to the original chain. Replace each run of chords by its arc.
static PadCopper chain_boundary(const GraphicGeom& g) {
    if (g.shape == GraphicShape::Rect) {
        GraphicGeom outline = g;
        outline.filled = false;
        outline.width = 0;
        return build_graphic_copper(outline);
    }
    CopperBuilder out;
    const auto& pts = g.pts;
    std::vector<bool> curved(pts.size());
    for (const auto& arc : g.outline_arcs) {
        add_arc(out, {pts[arc.first], arc.mid, pts[(arc.first + arc.segments) % pts.size()]}, 0);
        for (std::size_t i = 0; i < arc.segments; ++i) curved[(arc.first + i) % pts.size()] = true;
    }
    for (std::size_t i = 0; i < pts.size(); ++i)
        if (!curved[i] && !same(pts[i], pts[(i + 1) % pts.size()])) out.stroke(pts[i], pts[(i + 1) % pts.size()], 0);
    return out.take(PadShapeKind::Custom);
}

// SHAPE_LINE_CHAIN::Collide tests the straight sides first, then the arcs.
// Only a caller asking for the distance compares the arc result again.
std::optional<kicad_int::Hit> kicad_int::graphic_chain_hit(const GraphicGeom& g, const CoreShape& poly,
                                                           const CoreShape& line, double lim, bool need_actual) {
    if (line.poly || line.circle || line.curved) return std::nullopt;
    if (g.outline_arcs.empty() && !(g.shape == GraphicShape::Rect && g.corner_radius > 0)) return std::nullopt;
    if (poly.poly->contains(line.a)) return Hit{true, 0};
    if (!(lim >= 0 && lim + line.r <= 1e9)) return std::nullopt;
    const auto half = kicad_half(line.r);
    const auto reach = std::llround(lim) + half;
    const PadCopper boundary = chain_boundary(g);
    CoreShape seg = line;
    seg.r = 0;
    std::int64_t best = std::numeric_limits<std::int64_t>::max();
    for (const PadPart& part : boundary.parts) {
        if (part.curved) continue;
        const auto d = kicad_tie(core_of(boundary, part), seg, 0);
        if (!d) return std::nullopt;
        best = std::min(best, kicad_int::isqrt(*d));
    }
    if (best && best >= reach) {
        for (const PadPart& part : boundary.parts) {
            if (!part.curved) continue;
            const auto hit = kicad_int::arc_collision(core_of(boundary, part), seg, 0, static_cast<double>(reach));
            if (!hit) return std::nullopt;
            // With no distance requested, the arc's inclusive test is final.
            if (hit->hit && !need_actual) return hit;
            if (hit->hit) best = std::min(best, hit->actual);
        }
    }
    return kicad_int::Hit{best == 0 || best < reach, std::max<std::int64_t>(0, best - half)};
}

bool uses_max_error(const GraphicGeom& g) {
    return g.shape == GraphicShape::Curve || (g.shape == GraphicShape::Rect && g.corner_radius > 0 && g.filled);
}

PadCopper build_graphic_copper(const GraphicGeom& g, double max_error) {
    CopperBuilder out;
    const double r = g.width / 2;
    const auto& p = g.pts;
    switch (g.shape) {
        case GraphicShape::Line: out.stroke(p[0], p[1], r); break;
        case GraphicShape::Arc: {
            // EDA_SHAPE::MakeEffectiveShapes draws from the placed centre
            // and ordered start. Routed arcs keep their original direction.
            if (g.arc_centre) {
                DrawnArc drawn{*g.arc_centre, p[0], p[2]};
                if (g.arc_reversed) std::swap(drawn.start, drawn.end);
                const auto arc = shape_arc_points(drawn);
                add_arc(out, {arc.start, arc.mid, arc.end}, r);
            } else {
                add_arc(out, {p[0], p[1], p[2]}, r);
            }
            break;
        }
        case GraphicShape::Circle: {
            const double radius = std::max(1.0, std::round(length(p[1] - p[0])));  // EDA_SHAPE::GetRadius
            if (g.filled) out.point(p[0], radius);
            if (r > 0 || !g.filled) {
                if (same(p[0], p[1])) out.stroke(p[0], p[1], r);
                else out.full_circle_ring(p[0], p[1], r);
            }
            break;
        }
        case GraphicShape::Rect: {
            const double most = std::trunc(std::min(std::abs(p[1].x - p[0].x), std::abs(p[1].y - p[0].y)) / 2);
            const double corner = std::clamp(g.corner_radius, 0.0, most);
            if (corner <= 0) {
                add_outline(out, {p[0], {p[1].x, p[0].y}, p[1], {p[0].x, p[1].y}}, g.filled, r);
                break;
            }
            if (g.filled) out.polygon(round_rect_outline(p[0], p[1], corner, max_error), 0);
            if (r <= 0 && g.filled) break;
            // The stroke: the corners exact, the sides between them.
            const std::vector<RectPiece> pieces = round_rect_pieces(p[0], p[1], corner);
            Vec at = pieces.back().arc ? pieces.back().a.end : pieces.back().p;
            for (const RectPiece& piece : pieces) {
                const Vec to = piece.arc ? piece.a.start : piece.p;
                if (!same(at, to)) out.stroke(at, to, r);
                if (piece.arc) add_arc(out, piece.a, r);
                at = piece.arc ? piece.a.end : piece.p;
            }
            break;
        }
        case GraphicShape::Poly: {
            std::vector<Vec> pts = p;
            close_outline(pts);
            add_outline(out, pts, g.filled, r);
            break;
        }
        case GraphicShape::Curve: {
            const std::vector<Vec> pts = flatten_bezier(p[0], p[1], p[2], p[3], max_error);
            for (std::size_t i = 0; i + 1 < pts.size(); ++i) out.stroke(pts[i], pts[i + 1], r);
            break;
        }
    }
    return out.take(PadShapeKind::Custom);
}

// PCB_TEXT::buildBoundingHull for axis-aligned labels. Use the exact
// ERROR_INSIDE polygon corners of TransformOvalToPolygon. The knockout
// removes ink inside this frame. The frame itself is always present.
std::vector<TextStroke> knockout_frame(const Text& text, double error) {
    const double radius = std::trunc(text.thickness / 2);
    if (radius < 1 || text.strokes.empty()) return {};
    const int n = (arc_segments(radius, error, 360) + 7) / 8 * 8;
    const Vec first = text.strokes.front().a;
    BBox box{first.x, first.y, first.x, first.y};
    for (const auto& stroke : text.strokes) {
        Vec a = stroke.a, b = stroke.b;
        if (a.x > b.x) std::swap(a, b);
        const double angle = -std::atan2(b.y - a.y, b.x - a.x) * 180 / kPi;
        const double len = std::round(length(b - a));
        auto add = [&](Vec point) {
            const Vec p = a + rotate_board(point, angle);
            box.minx = std::min(box.minx, p.x);
            box.maxx = std::max(box.maxx, p.x);
            box.miny = std::min(box.miny, p.y);
            box.maxy = std::max(box.maxy, p.y);
        };
        for (int sign : {1, -1}) {
            add({0, sign * radius});
            add({len, sign * radius});
            for (int i = 0; i < n / 2; ++i) {
                const double theta = (2 * i + 1) * kPi / n;
                const double x = std::round(radius * std::sin(theta));
                const double y = std::round(radius * std::cos(theta));
                add({sign > 0 ? len + x : -x, sign * y});
            }
        }
    }
    const double margin = std::max(std::round(text.thickness / 2), std::round(text.height / 9));
    const Vec a{box.minx - margin, box.miny - margin}, b{box.maxx + margin, box.maxy + margin};
    const Vec c{a.x, b.y}, d{b.x, a.y};
    return {{a, c, 0}, {c, b, 0}, {b, d, 0}, {d, a, 0}};
}

}  // namespace hd
