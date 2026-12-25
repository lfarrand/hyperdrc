// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "zone_outline.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <utility>

#include "kicad_arc.hpp"
#include "kicad_int.hpp"

namespace hd {

namespace {

// KiCad's error for the arcs of an outline: ARC_HIGH_DEF / 5 (getArcPolygonizationMaxError).
constexpr double kArcError = 1000;

// GetArcToSegmentCount (libs/kimath/src/geometry/geometry_utils.cpp).
int arc_segments(int radius, double degrees) {
    const double rel_error = kArcError / std::max(1, radius);
    const double increment = std::min(45.0, 180 / std::numbers::pi * std::acos(1.0 - rel_error) * 2);
    return std::max(static_cast<int>(std::lround(std::abs(degrees) / increment)), 2);
}

// CircleToEndSegmentDeltaRadius (the same file).
int end_segment_delta(int radius, int segments) {
    const double alpha = std::numbers::pi / std::max(segments, 3);
    return static_cast<int>(std::lround(std::abs(radius * (1 - 1 / std::cos(alpha)))));
}

// MSVC 19.52 (Visual Studio 2026, toolset 14.52) miscompiles edges_touch / outlines_meet at /O2,
// missing edge intersections and touches even between 4-vertex axis-aligned squares
// (tests/test_zone_outline.cpp, "zone outlines meet as KiCad's do" and "an outline that crosses
// itself has no answer within 1 nm"; PR #49 job 160245728187 on MSVC 19.52.37032.0). GCC, Clang,
// ASan/UBSan and TSan are correct. The loop shape matches closest_polygons in src/polygon.cpp,
// which hits the same MSVC 19.52 /O2 bug. Turn the optimiser off for these two functions on MSVC
// 19.52 and later; remove when a later MSVC is shown correct.
#if defined(_MSC_VER) && !defined(__clang__) && _MSC_VER >= 1952
#pragma optimize("", off)
#define HD_MSVC_1952_OPTIMIZE_OFF 1
#endif
// SEG::Collide(SEG) with a clearance of 0: the edges intersect, or an end of one is at a squared
// distance from the other that rounds to 0 (up to 0.7 nm). SEG::SquaredDistance(SEG) is not the
// same: it measures to a nearest point in whole nm. The products fit 64 bits for points up to 1 m
// from the origin; a file can hold points further out, past KiCad's own range too, and those are
// compared by the exact distance.
bool edges_touch(Vec a0, Vec a1, Vec b0, Vec b1) {
    for (Vec v : {a0, a1, b0, b1})
        if (std::max(std::abs(v.x), std::abs(v.y)) > 1e9) return closest_segments(a0, a1, b0, b1).dist < 0.7;
    auto whole = [](Vec v) { return kicad_int::P{std::llround(v.x), std::llround(v.y)}; };
    const kicad_int::P p0 = whole(a0), p1 = whole(a1), q0 = whole(b0), q1 = whole(b1);
    if (!(p0 == p1) && !(q0 == q1) && kicad_int::intersects(p0, p1, q0, q1)) return true;  // not for an edge of no length
    return kicad_int::squared_distance(p0, p1, q0) == 0 || kicad_int::squared_distance(p0, p1, q1) == 0 ||
           kicad_int::squared_distance(q0, q1, p0) == 0 || kicad_int::squared_distance(q0, q1, p1) == 0;
}
#if defined(HD_MSVC_1952_OPTIMIZE_OFF)
#pragma optimize("", on)
#undef HD_MSVC_1952_OPTIMIZE_OFF
#endif

// A point this near an edge (nm) is on it. Points here are whole nm, or computed to about 1e-7 nm.
constexpr double kOn = 1e-3;

// KiCad's triangles leave out a corner up to this far (nm) from the one before it, and a triangle
// with a side under 32 nm (TriangulateSimplificationLevel, TriangulateMinimumArea).
constexpr double kDetail = 50;

}  // namespace

void append_kicad_arc(std::vector<Vec>& ring, Vec s, Vec m, Vec e) {
    auto same = [](Vec p, Vec q) { return p.x == q.x && p.y == q.y; };
    auto append = [&](Vec p) {  // SHAPE_LINE_CHAIN::Append drops a repeated point
        if (ring.empty() || !same(ring.back(), p)) ring.push_back(p);
    };
    const Vec c = kicad_arc_center(s, m, e);
    double r = length(s - c);
    // GetCentralAngle: the same start and end are a whole circle; the middle point gives the sense.
    const double start = kicad_angle_deg(s - c);
    double sweep = 360;
    if (!same(s, e)) {
        sweep = kicad_angle_deg(e - c) - start;
        const bool ccw = cross(e - m, s - m) > 0;
        if (ccw && sweep < 0) sweep += 360;
        if (!ccw && sweep > 0) sweep -= 360;
    }
    int n = 0;
    append(s);
    // An arc of no radius or no height is one straight segment.
    if (r >= kArcError / 2 && sweep != 0 && closest_point_segment(m, s, e).dist >= kArcError / 2) {
        const int radius = static_cast<int>(std::min(r, 2147483647.0));  // KiCad's int, saturated
        n = arc_segments(radius, sweep);
        r += end_segment_delta(radius, static_cast<int>(n * std::min(360.0 / std::abs(sweep), 1e4))) / 2.0;
        n *= 2;
    }
    // rotate_board turns the other way, and is exact at multiples of 45 degrees as KiCad is.
    for (int i = 1; i < n; i += 2) append(c + rotate_board({r, 0}, -(start + sweep * i / n)));
    append(e);
}

ZoneOutline::ZoneOutline(std::vector<std::vector<Vec>> rings) {
    for (std::size_t k = 0; k < rings.size(); ++k) {
        std::vector<Vec>& ring = rings[k];
        double area = 0;  // twice the signed area, about the first point
        for (std::size_t i = 1; i + 1 < ring.size(); ++i) area += cross(ring[i] - ring[0], ring[i + 1] - ring[0]);
        if ((area >= 0) != (k == 0)) std::reverse(ring.begin(), ring.end());
    }
    if (!rings.empty()) box_ = Polygon({rings.front()}).box();
    poly_ = Polygon(std::move(rings));
}

const ZoneOutline::Detail& ZoneOutline::detail() const {
    if (!detail_) detail_ = find_detail();
    return *detail_;
}

ZoneOutline::Detail ZoneOutline::find_detail() const {
    Detail found;
    auto same = [](Vec p, Vec q) { return p.x == q.x && p.y == q.y; };
    // A corner beside an edge that is not its own: a short edge, a tip, a neck, a slit, or a hole
    // near another ring. A corner on the edge is a clean touch.
    std::vector<Vec> points;
    std::vector<std::uint32_t> near;
    for (const auto& ring : poly_.rings())
        for (Vec v : ring) {
            poly_.edges_near({v.x - kDetail, v.y - kDetail, v.x + kDetail, v.y + kDetail}, near);
            for (std::uint32_t j : near) {
                const Vec a = poly_.edge_a(j), b = poly_.edge_b(j);
                if (same(v, a) || same(v, b)) continue;
                if (const double d = closest_point_segment(v, a, b).dist; d > kOn && d <= kDetail) return {true, false};
            }
            points.push_back(v);
        }
    // The corners that KiCad's union adds: where two edges cross, in whole nm.
    const std::size_t corners = points.size();
    for (std::size_t i = 0; i < poly_.edge_count(); ++i) {
        const Vec a0 = poly_.edge_a(i), a1 = poly_.edge_b(i);
        poly_.edges_near(segment_box(a0, a1, 1), near);
        for (std::uint32_t j : near) {
            const Vec b0 = poly_.edge_a(j), b1 = poly_.edge_b(j);
            if (j <= i || same(a0, b0) || same(a0, b1) || same(a1, b0) || same(a1, b1)) continue;
            const Closest c = closest_segments(a0, a1, b0, b1);
            if (c.dist > kOn) continue;
            points.push_back({std::round(c.pa.x), std::round(c.pa.y)});
            if (length(points.back() - c.pa) > kOn) found.rounded = true;
        }
    }
    // The corners that joining a hole to the outline adds: straight left of the hole's first point,
    // on an edge. Any corner can be that point when the union makes the holes.
    if (poly_.rings().size() > 1 || points.size() > corners)
        for (std::size_t i = 0, n = points.size(); i < n; ++i) {
            const Vec p = points[i];
            poly_.edges_near({poly_.box().minx, p.y, p.x, p.y}, near);
            for (std::uint32_t j : near) {
                const Vec a = poly_.edge_a(j), b = poly_.edge_b(j);
                if (a.y == b.y || p.y < std::min(a.y, b.y) || p.y > std::max(a.y, b.y)) continue;
                if (closest_point_segment(p, a, b).dist < 1) continue;  // its own edge
                const double x = std::round(a.x + (b.x - a.x) * (p.y - a.y) / (b.y - a.y));
                if (x <= p.x) points.push_back({x, p.y});
            }
        }
    if (points.size() == corners) return found;
    // Two of them side by side: a grid of cells finds them.
    auto cell = [](double v) { return std::floor(v / kDetail); };
    auto before = [&](Vec p, Vec q) { return std::pair(cell(p.x), cell(p.y)) < std::pair(cell(q.x), cell(q.y)); };
    std::sort(points.begin(), points.end(), [](Vec p, Vec q) { return std::pair(p.x, p.y) < std::pair(q.x, q.y); });
    points.erase(std::unique(points.begin(), points.end(), same), points.end());
    std::sort(points.begin(), points.end(), before);
    for (Vec p : points)
        for (double dx : {0.0, kDetail})
            for (double dy : {-kDetail, 0.0, kDetail}) {
                const auto [first, last] = std::equal_range(points.begin(), points.end(), p + Vec{dx, dy}, before);
                for (auto q = first; q != last; ++q)
                    if (const double d = length(*q - p); d > 0 && d <= kDetail) return {true, found.rounded};
            }
    return found;
}

bool ZoneOutline::covers(Vec p) const {
    // The winding number just beside p, in the direction of angle 0+, from the edges that do not
    // go through p; then around p once, over the edges that do. Each of those leaves p along one
    // or two rays, and the winding number changes by one across each. A sector with a winding
    // number other than 0 is copper that p is in, or on the border of.
    struct Ray {
        double angle;  // (0, 2 pi]
        double length;
        int step;      // the change across it, counter-clockwise
    };
    std::vector<Ray> rays;
    int winding = 0;
    auto add_ray = [&](Vec to, int step) {
        const Vec d = to - p;
        const double len = length(d);
        if (len <= kOn) return;
        double angle = std::atan2(d.y, d.x);
        if (angle <= 0) angle += 2 * std::numbers::pi;
        rays.push_back({angle, len, step});
    };
    for (std::size_t i = 0; i < poly_.edge_count(); ++i) {
        const Vec a = poly_.edge_a(i), b = poly_.edge_b(i);
        if (closest_point_segment(p, a, b).dist <= kOn) {
            add_ray(a, -1);
            add_ray(b, 1);
            continue;
        }
        if (a.y <= p.y && b.y > p.y) {
            if (cross(b - a, p - a) > 0) ++winding;
        } else if (b.y <= p.y && a.y > p.y) {
            if (cross(b - a, p - a) < 0) --winding;
        }
    }
    if (rays.empty()) return winding != 0;
    std::sort(rays.begin(), rays.end(), [](const Ray& x, const Ray& y) { return x.angle < y.angle; });
    // Rays along one line differ by rounding only: a sector has to be wider than that.
    Ray last = rays.back();
    last.angle -= 2 * std::numbers::pi;
    for (const Ray& r : rays) {
        if (winding != 0 && (r.angle - last.angle) * std::min(r.length, last.length) > kOn) return true;
        winding += r.step;
        last = r;
    }
    return false;
}

#if defined(_MSC_VER) && !defined(__clang__) && _MSC_VER >= 1952
#pragma optimize("", off)
#define HD_MSVC_1952_OPTIMIZE_OFF 1
#endif
std::optional<Vec> outlines_meet(const ZoneOutline& a, const ZoneOutline& b) {
    if (!a.box().overlaps(b.box())) return std::nullopt;
    const Polygon &pa = a.polygon(), &pb = b.polygon();
    bool dead = false;  // the rings meet somewhere, but only where one has no copper
    auto shared = [&](Vec on_a, Vec on_b) {
        if (a.covers(on_a) && b.covers(on_b)) return true;
        dead = true;
        return false;
    };
    std::vector<std::uint32_t> near;
    for (std::size_t i = 0; i < pa.edge_count(); ++i) {
        const Vec a0 = pa.edge_a(i), a1 = pa.edge_b(i);
        const BBox e = segment_box(a0, a1, 1);
        if (!e.overlaps(pb.box())) continue;
        pb.edges_near(e, near);
        for (std::uint32_t j : near) {
            const Vec b0 = pb.edge_a(j), b1 = pb.edge_b(j);
            if (!edges_touch(a0, a1, b0, b1)) continue;
            // Where they meet: at an end of one of them, or where they cross.
            bool at_end = false;
            for (Vec v : {a0, a1})
                if (const Closest c = closest_point_segment(v, b0, b1); c.dist < 1) {
                    at_end = true;
                    if (shared(v, c.pb)) return v;
                }
            for (Vec v : {b0, b1})
                if (const Closest c = closest_point_segment(v, a0, a1); c.dist < 1) {
                    at_end = true;
                    if (shared(c.pb, v)) return v;
                }
            if (at_end) continue;
            const Closest c = closest_segments(a0, a1, b0, b1);
            if (shared(c.pa, c.pb)) return c.pa;
        }
    }
    // No shared border: one lies inside the other, or they are apart. When the rings do not meet at
    // all, each ring is wholly inside or wholly outside the other area, so one point decides it.
    auto inside = [&](const ZoneOutline& in, const ZoneOutline& of) -> std::optional<Vec> {
        for (const auto& ring : in.polygon().rings())
            for (Vec v : ring) {
                const bool hit = of.covers(v);
                if (hit && in.covers(v)) return v;
                if (!hit && !dead) break;
            }
        return std::nullopt;
    };
    if (const auto p = inside(a, b)) return p;
    return inside(b, a);
}
#if defined(HD_MSVC_1952_OPTIMIZE_OFF)
#pragma optimize("", on)
#undef HD_MSVC_1952_OPTIMIZE_OFF
#endif

bool same_in_kicad(const ZoneOutline& a, const ZoneOutline& b, bool meet) {
    if (a.detail().small || b.detail().small) return false;
    if (!a.detail().rounded && !b.detail().rounded) return true;
    for (double dx : {-1.0, 0.0, 1.0})
        for (double dy : {-1.0, 0.0, 1.0}) {
            std::vector<std::vector<Vec>> rings = b.polygon().rings();
            for (auto& ring : rings)
                for (Vec& p : ring) p = p + Vec{dx, dy};
            if (outlines_meet(a, ZoneOutline(std::move(rings))).has_value() != meet) return false;
        }
    return true;
}

}  // namespace hd
