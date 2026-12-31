// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "zone_outline.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <numbers>
#include <stdexcept>
#include <utility>

#include "hd/polyset.hpp"
#include "kicad_arc.hpp"
#include "kicad_int.hpp"
#include "sliver.hpp"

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
    if (append_polygon_arc(ring, s, m, e)) return;
    // The reader also accepts coordinates and radii outside KiCad's range.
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
    for (int i = 1; i < n; i += 2) {
        const Vec p = c + rotate_board({r, 0}, -(start + sweep * i / n));
        append({std::round(p.x), std::round(p.y)});
    }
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
    if (a.detail().small || b.detail().small) {
        // A discarded vertex can move a boundary by 50 nm on each side.
        // Allow for union rounding and the integer contact test as well.
        // Test containment before using the distance between the edges.
        constexpr double margin = 2 * kDetail + 3;
        return !meet && closest_polygons(a.polygon(), b.polygon(), margin + 1).dist > margin;
    }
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

namespace {

struct KTri {
    std::array<kicad_int::P, 3> p;
    std::int64_t minx = 0, miny = 0, maxx = 0, maxy = 0;
};

struct KSeg {
    kicad_int::P a, b;
};

struct EarVertex {
    int i = 0;
    double x = 0, y = 0;
    kicad_int::P pt{};
    EarVertex* prev = nullptr;
    EarVertex* next = nullptr;
    std::uint32_t z = 0;
    EarVertex* prevZ = nullptr;
    EarVertex* nextZ = nullptr;
};

double ear_area(const EarVertex* p, const EarVertex* q, const EarVertex* r) {
    return (q->y - p->y) * (r->x - q->x) - (q->x - p->x) * (r->y - q->y);
}

bool ear_in_tri(const EarVertex& p, const EarVertex& a, const EarVertex& b, const EarVertex& c) {
    return (c.x - p.x) * (a.y - p.y) - (a.x - p.x) * (c.y - p.y) >= 0 &&
           (a.x - p.x) * (b.y - p.y) - (b.x - p.x) * (a.y - p.y) >= 0 &&
           (b.x - p.x) * (c.y - p.y) - (c.x - p.x) * (b.y - p.y) >= 0;
}

std::uint32_t ear_zorder(double ax, double ay, double bx, double by, double bw, double bh) {
    const double lx = std::clamp((ax - bx) / bw, 0.0, 1.0);
    const double ly = std::clamp((ay - by) / bh, 0.0, 1.0);
    std::uint32_t x = static_cast<std::uint32_t>(lx * 32767.0);
    std::uint32_t y = static_cast<std::uint32_t>(ly * 32767.0);
    x = (x | (x << 8)) & 0x00FF00FFu;
    x = (x | (x << 4)) & 0x0F0F0F0Fu;
    x = (x | (x << 2)) & 0x33333333u;
    x = (x | (x << 1)) & 0x55555555u;
    y = (y | (y << 8)) & 0x00FF00FFu;
    y = (y | (y << 4)) & 0x0F0F0F0Fu;
    y = (y | (y << 2)) & 0x33333333u;
    y = (y | (y << 1)) & 0x55555555u;
    return x | (y << 1);
}

bool ear_too_small(const EarVertex* p) {
    constexpr double kMinArea = 1000.0;  // TRIANGULATEMINIMUMAREA
    const auto sq = [](const EarVertex* u, const EarVertex* v) {
        const double dx = u->x - v->x, dy = u->y - v->y;
        return dx * dx + dy * dy;
    };
    return sq(p->prev, p) < kMinArea || sq(p->next, p) < kMinArea || sq(p->next, p->prev) < kMinArea;
}

void ear_remove(EarVertex* p) {
    p->next->prev = p->prev;
    p->prev->next = p->next;
    if (p->prevZ) p->prevZ->nextZ = p->nextZ;
    if (p->nextZ) p->nextZ->prevZ = p->prevZ;
}

// KiCad 10.0.9 SHAPE_POLY_SET::CacheTriangulation(false) pass 1: fracture via Clipper2, reject
// self-touching rings (which need splitSelfTouchingOutlines), and run pass-1 POLYGON_TRIANGULATION.
bool kicad_triangulate_outline(const std::vector<std::vector<Vec>>& rings, std::vector<KTri>& out, BBox& bounds) {
    if (rings.empty()) return false;
    polyset::PolySet ps;
    polyset::Region reg;
    auto to_ring = [](const std::vector<Vec>& src, polyset::Ring& dst) -> bool {
        dst.reserve(src.size());
        for (Vec v : src) {
            const double rx = std::round(v.x), ry = std::round(v.y);
            if (!(rx >= std::numeric_limits<std::int32_t>::min() && rx <= std::numeric_limits<std::int32_t>::max() &&
                  ry >= std::numeric_limits<std::int32_t>::min() && ry <= std::numeric_limits<std::int32_t>::max()))
                return false;
            const polyset::Point q{static_cast<std::int32_t>(rx), static_cast<std::int32_t>(ry)};
            if (dst.empty() || dst.back() != q) dst.push_back(q);
        }
        if (dst.size() > 1 && dst.front() == dst.back()) dst.pop_back();
        return dst.size() >= 3;
    };
    if (!to_ring(rings[0], reg.outline)) return false;
    for (std::size_t h = 1; h < rings.size(); ++h) {
        polyset::Ring hole;
        if (to_ring(rings[h], hole)) reg.holes.push_back(std::move(hole));
    }
    ps.push_back(std::move(reg));
    std::vector<polyset::Ring> fractured;
    try {
        fractured = polyset::fracture(std::move(ps));
    } catch (const std::runtime_error&) {
        return false;
    }
    if (fractured.empty()) return false;

    constexpr std::int64_t kSimplifySq = 50LL * 50LL;  // TRIANGULATESIMPLIFICATIONLEVEL^2
    for (const polyset::Ring& ring : fractured) {
        const std::size_t n = ring.size();
        if (n < 3) continue;
        // Fracture joins each hole to the outline with the same segment
        // in both directions. KiCad keeps these two copies of each end.
        // Other self-touches can require splitSelfTouchingOutlines.
        std::map<polyset::Point, std::size_t> seen;
        std::int64_t minx = ring[0].x, maxx = ring[0].x, miny = ring[0].y, maxy = ring[0].y;
        for (std::size_t i = 0; i < n; ++i) {
            const auto q = ring[i];
            const auto [it, added] = seen.emplace(q, i);
            if (!added) {
                const auto j = it->second;
                if (ring[(i + 1) % n] != ring[(j + n - 1) % n] &&
                    ring[(j + 1) % n] != ring[(i + n - 1) % n]) return false;
            }
            minx = std::min<std::int64_t>(minx, q.x);
            maxx = std::max<std::int64_t>(maxx, q.x);
            miny = std::min<std::int64_t>(miny, q.y);
            maxy = std::max<std::int64_t>(maxy, q.y);
        }
        // Bound all differences before squaring them in the ear and
        // segment tests. Two squared signed 32-bit spans fit in int64_t.
        bounds.minx = std::min(bounds.minx, double(minx));
        bounds.miny = std::min(bounds.miny, double(miny));
        bounds.maxx = std::max(bounds.maxx, double(maxx));
        bounds.maxy = std::max(bounds.maxy, double(maxy));
        if (bounds.maxx - bounds.minx > INT32_MAX || bounds.maxy - bounds.miny > INT32_MAX) return false;
        const double bw = static_cast<double>(maxx - minx), bh = static_cast<double>(maxy - miny);
        if (bw == 0.0 || bh == 0.0) continue;

        double sum = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            const polyset::Point p1 = ring[i], p2 = ring[(i + 1) % n];
            sum += (static_cast<double>(p2.x) - static_cast<double>(p1.x)) *
                   (static_cast<double>(p2.y) + static_cast<double>(p1.y));
        }

        std::vector<EarVertex> verts;
        verts.reserve(n);
        EarVertex* tail = nullptr;
        kicad_int::P last_pt{};
        bool first = true;
        auto add_v = [&](std::size_t idx) {
            const kicad_int::P pt{ring[idx].x, ring[idx].y};
            const std::int64_t dx = pt.x - last_pt.x, dy = pt.y - last_pt.y;
            if (first || dx * dx + dy * dy > kSimplifySq) {
                verts.push_back({static_cast<int>(idx), static_cast<double>(pt.x), static_cast<double>(pt.y), pt});
                EarVertex* v = &verts.back();
                if (!tail) {
                    v->prev = v;
                    v->next = v;
                } else {
                    v->next = tail->next;
                    v->prev = tail;
                    tail->next->prev = v;
                    tail->next = v;
                }
                tail = v;
                last_pt = pt;
                first = false;
            }
        };
        if (sum > 0.0) {
            for (std::size_t i = n; i-- > 0;) add_v(i);
        } else {
            for (std::size_t i = 0; i < n; ++i) add_v(i);
        }
        if (tail && tail->pt == tail->next->pt) ear_remove(tail->next);
        if (!tail || tail->prev == tail->next) continue;

        const double bx = static_cast<double>(minx), by = static_cast<double>(miny);
        std::vector<EarVertex*> zlist;
        zlist.reserve(verts.size());
        {
            EarVertex* p = tail;
            do {
                p->z = ear_zorder(p->x, p->y, bx, by, bw, bh);
                zlist.push_back(p);
                p = p->next;
            } while (p != tail);
        }
        std::sort(zlist.begin(), zlist.end(), [](const EarVertex* a, const EarVertex* b) {
            if (a->z != b->z) return a->z < b->z;
            if (a->x != b->x) return a->x < b->x;
            if (a->y != b->y) return a->y < b->y;
            return a->i < b->i;
        });
        for (std::size_t k = 0; k < zlist.size(); ++k) {
            zlist[k]->prevZ = k > 0 ? zlist[k - 1] : nullptr;
            zlist[k]->nextZ = k + 1 < zlist.size() ? zlist[k + 1] : nullptr;
        }

        auto is_ear = [&](const EarVertex* b) -> bool {
            const EarVertex* a = b->prev;
            const EarVertex* c = b->next;
            if (ear_area(a, b, c) >= 0) return false;
            const double minTX = std::min({a->x, b->x, c->x});
            const double minTY = std::min({a->y, b->y, c->y});
            const double maxTX = std::max({a->x, b->x, c->x});
            const double maxTY = std::max({a->y, b->y, c->y});
            const std::uint32_t minZ = ear_zorder(minTX, minTY, bx, by, bw, bh);
            const std::uint32_t maxZ = ear_zorder(maxTX, maxTY, bx, by, bw, bh);
            for (const EarVertex* p = b->nextZ; p && p->z <= maxZ; p = p->nextZ) {
                if (p != a && p != c && ear_in_tri(*p, *a, *b, *c) && ear_area(p->prev, p, p->next) >= 0) return false;
            }
            for (const EarVertex* p = b->prevZ; p && p->z >= minZ; p = p->prevZ) {
                if (p != a && p != c && ear_in_tri(*p, *a, *b, *c) && ear_area(p->prev, p, p->next) >= 0) return false;
            }
            return true;
        };

        EarVertex* cur = tail;
        EarVertex* stop = cur;
        while (cur->prev != cur->next) {
            EarVertex* prev = cur->prev;
            EarVertex* next = cur->next;
            if (is_ear(cur)) {
                if (!ear_too_small(cur)) {
                    KTri tri{{prev->pt, cur->pt, next->pt}};
                    tri.minx = std::min({tri.p[0].x, tri.p[1].x, tri.p[2].x});
                    tri.maxx = std::max({tri.p[0].x, tri.p[1].x, tri.p[2].x});
                    tri.miny = std::min({tri.p[0].y, tri.p[1].y, tri.p[2].y});
                    tri.maxy = std::max({tri.p[0].y, tri.p[1].y, tri.p[2].y});
                    out.push_back(tri);
                }
                ear_remove(cur);
                cur = next->next;
                stop = next->next;
                continue;
            }
            cur = next;
            if (cur == stop && cur->prev != cur->next) return false;  // needs subdivision/split: fail closed
        }
    }
    return !out.empty();
}

bool tri_point_inside(const KTri& tri, kicad_int::P pt) {
    bool inside = false;
    for (std::size_t i = 0; i < 3; ++i) {
        const kicad_int::P p1 = tri.p[i];
        const kicad_int::P p2 = tri.p[i == 2 ? 0 : i + 1];
        const std::int64_t dy = p2.y - p1.y;
        if (dy == 0) continue;
        const std::int64_t d = kicad_int::rescale(p2.x - p1.x, pt.y - p1.y, dy);
        if (((p1.y >= pt.y) != (p2.y >= pt.y)) && (pt.x - p1.x < d)) inside = !inside;
    }
    return inside;
}

bool seg_collide_zero(const KSeg& s, const KSeg& t) {
    if (s.a == s.b) return kicad_int::squared_distance(t.a, t.b, s.a) == 0;
    if (t.a == t.b) return kicad_int::squared_distance(s.a, s.b, t.a) == 0;
    return kicad_int::intersects(s.a, s.b, t.a, t.b);
}

kicad_int::P seg_nearest_point(const KSeg& s, const KSeg& t) {
    if (const auto hit = kicad_int::intersection(s.a, s.b, t.a, t.b)) return *hit;
    const kicad_int::P origin[4] = {
        kicad_int::nearest_point(t.a, t.b, s.a),
        kicad_int::nearest_point(t.a, t.b, s.b),
        kicad_int::nearest_point(s.a, s.b, t.a),
        kicad_int::nearest_point(s.a, s.b, t.b),
    };
    const kicad_int::P out[4] = {s.a, s.b, origin[2], origin[3]};
    const auto sq = [](kicad_int::P u, kicad_int::P v) {
        const std::int64_t dx = u.x - v.x, dy = u.y - v.y;
        return dx * dx + dy * dy;
    };
    const std::int64_t d[4] = {sq(origin[0], s.a), sq(origin[1], s.b), sq(origin[2], t.a), sq(origin[3], t.b)};
    int best = 0;
    for (int i = 1; i < 4; ++i)
        if (d[i] < d[best]) best = i;
    return out[best];
}

bool collide_tris_zero(const KTri& a, const KTri& b, kicad_int::P& loc) {
    if (a.maxx < b.minx || b.maxx < a.minx || a.maxy < b.miny || b.maxy < a.miny) return false;
    if (tri_point_inside(b, a.p[0])) {
        loc = a.p[0];
        return true;
    }
    if (tri_point_inside(a, b.p[0])) {
        loc = b.p[0];
        return true;
    }
    std::array<KSeg, 3> a_segs = {{{a.p[0], a.p[1]}, {a.p[1], a.p[2]}, {a.p[2], a.p[0]}}};
    std::array<KSeg, 3> b_segs = {{{b.p[0], b.p[1]}, {b.p[1], b.p[2]}, {b.p[2], b.p[0]}}};
    const auto seg_sort = [](const KSeg& u, const KSeg& v) {
        return u.a.x < v.a.x || (u.a.x == v.a.x && u.a.y < v.a.y);
    };
    std::sort(a_segs.begin(), a_segs.end(), seg_sort);
    std::sort(b_segs.begin(), b_segs.end(), seg_sort);
    for (const KSeg& sa : a_segs)
        for (const KSeg& sb : b_segs)
            if (seg_collide_zero(sa, sb)) {
                loc = seg_nearest_point(sa, sb);
                return true;
            }
    return false;
}

}  // namespace

std::optional<kicad_int::P> kicad_zones_intersect_pos(const std::vector<std::vector<Vec>>& a,
                                                      const std::vector<std::vector<Vec>>& b) {
    std::vector<KTri> tris_a, tris_b;
    BBox bounds{INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN};
    if (!kicad_triangulate_outline(a, tris_a, bounds) || !kicad_triangulate_outline(b, tris_b, bounds)) return std::nullopt;
    for (const KTri& ta : tris_a)
        for (const KTri& tb : tris_b) {
            kicad_int::P loc{};
            if (collide_tris_zero(ta, tb, loc)) return loc;
        }
    return std::nullopt;
}

}  // namespace hd
