// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/polyset.hpp"
#include "polyset_cache.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iterator>  // clipper.core.h uses std::back_inserter
#include <limits>
#include <numbers>
#include <numeric>
#include <optional>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <utility>

#include "clipper2/clipper.engine.h"
#include "clipper2/clipper.offset.h"
#include "curve_utils.hpp"
#include "kicad_arc.hpp"
#include "kicad_int.hpp"

namespace hd::polyset {
namespace {

// SHAPE_LINE_CHAIN::Area( false ): the same sum in the same order, in doubles. The sign selects
// the direction of the path, so an exact sum could select a different one at an area near 0.
double kicad_area(const Ring& r) {
    double area = 0;
    for (std::size_t i = 0, j = r.size() - 1; i < r.size(); j = i++)
        area += (static_cast<double>(r[j].x) + r[i].x) * (static_cast<double>(r[j].y) - r[i].y);
    return -area * 0.5;
}

// SHAPE_LINE_CHAIN::convertToClipper2: outlines have an area >= 0, holes an area < 0.
void add_path(const Ring& r, bool outline, Clipper2Lib::Paths64& out) {
    if (r.empty()) return;
    Clipper2Lib::Path64 p;
    p.reserve(r.size());
    for (const Point& q : r) p.emplace_back(q.x, q.y);
    if ((kicad_area(r) >= 0) != outline) std::reverse(p.begin(), p.end());
    out.push_back(std::move(p));
}

constexpr bool check_path32_view_constexpr() {
    constexpr Point ring[2] = {{10, -20}, {30, 40}};
    const Clipper2Lib::ClipperBase::Path32View<Point> view{ring, 2, false};
    return view.pts[0].x == 10 && view.pts[0].y == -20 && view.pts[1].x == 30 && view.pts[1].y == 40;
}
static_assert(check_path32_view_constexpr());

void add_path32(const Ring& r, bool outline, std::vector<Clipper2Lib::ClipperBase::Path32View<Point>>& out) {
    if (r.empty()) return;
    out.push_back({r.data(), r.size(), (kicad_area(r) >= 0) != outline});
}

void collect_paths32(const PolySet& s, std::vector<Clipper2Lib::ClipperBase::Path32View<Point>>& out) {
    out.clear();
    out.reserve(s.size());
    for (const Region& g : s) {
        add_path32(g.outline, true, out);
        for (const Ring& h : g.holes) add_path32(h, false, out);
    }
}

// SHAPE_LINE_CHAIN's constructor from a Clipper2 path: Append drops a point equal to the last.
// An offset can move a point outside the coordinate range.
Ring to_ring(const Clipper2Lib::Path64& p) {
    Ring r;
    r.reserve(p.size());
    for (const auto& q : p) {
        if (!std::in_range<std::int32_t>(q.x) || !std::in_range<std::int32_t>(q.y))
            throw std::overflow_error("polygon coordinate outside the KiCad range");
        const Point v{static_cast<std::int32_t>(q.x), static_cast<std::int32_t>(q.y)};
        if (r.empty() || !(r.back() == v)) r.push_back(v);
    }
    return r;
}

// Winding number of a ring round a point in double precision (used only when repairing a
// misplaced Clipper2 PolyTree node).
int ring_winding(const Ring& r, double x, double y) {
    int w = 0;
    for (std::size_t i = 0, j = r.size() - 1; i < r.size(); j = i++) {
        const double ax = r[j].x, ay = r[j].y, bx = r[i].x, by = r[i].y;
        if ((ay > y) == (by > y)) continue;
        const double side = (bx - ax) * (y - ay) - (x - ax) * (by - ay);
        if (by > ay ? side > 0 : side < 0) w += by > ay ? 1 : -1;
    }
    return w;
}

double cross_d(Point a, Point b, Point c) {
    return (static_cast<double>(b.x) - a.x) * (static_cast<double>(c.y) - a.y) -
           (static_cast<double>(b.y) - a.y) * (static_cast<double>(c.x) - a.x);
}

// A point strictly inside a simple non-degenerate ring, found from its lexicographically smallest
// (strictly convex) vertex and the ear / closest-reflex-vertex midpoint theorem.
bool interior_point(const Ring& r, double& px, double& py) {
    Ring clean = r;
    // Drop collinear vertices so the lexicographically smallest vertex is strictly convex.
    bool changed = true;
    while (changed && clean.size() >= 3) {
        changed = false;
        Ring next;
        next.reserve(clean.size());
        const std::size_t m = clean.size();
        for (std::size_t i = 0; i < m; ++i) {
            const Point a = clean[(i + m - 1) % m], b = clean[i], c = clean[(i + 1) % m];
            if (cross_d(a, b, c) == 0.0) {
                changed = true;
                continue;
            }
            next.push_back(b);
        }
        clean = std::move(next);
    }
    const std::size_t n = clean.size();
    if (n < 3) return false;
    const std::size_t idx = static_cast<std::size_t>(std::min_element(clean.begin(), clean.end()) - clean.begin());
    Point a = clean[(idx + n - 1) % n], b = clean[idx], c = clean[(idx + 1) % n];
    if (cross_d(a, b, c) < 0.0) std::swap(a, c);
    bool has_inside = false;
    Point best{};
    double best_dist = -1.0;
    for (std::size_t i = 0; i < n; ++i) {
        const Point p = clean[i];
        if (p == a || p == b || p == c) continue;
        if (cross_d(a, b, p) > 0.0 && cross_d(b, c, p) > 0.0 && cross_d(c, a, p) >= 0.0) {
            const double d = cross_d(c, a, p);
            if (!has_inside || d > best_dist) {
                has_inside = true;
                best = p;
                best_dist = d;
            }
        }
    }
    if (has_inside) {
        px = (static_cast<double>(b.x) + best.x) * 0.5;
        py = (static_cast<double>(b.y) + best.y) * 0.5;
    } else {
        px = (static_cast<double>(a.x) + b.x + c.x) / 3.0;
        py = (static_cast<double>(a.y) + b.y + c.y) / 3.0;
    }
    return true;
}

bool tree_is_well_formed(const Clipper2Lib::PolyPath64& node, bool expect_outline) {
    // Only flag negative-area rings misplaced at an outline level (e.g. a hole whose vertices all
    // lie on its parent outline, which Clipper2 2.0.1 places at the top level). Positive-area
    // islands placed at a hole level match KiCad 10.0.9's SHAPE_POLY_SET::importPolyPath and stay
    // sound under NonZero winding unless they carry a misplaced negative child at the next level.
    if (expect_outline && Clipper2Lib::Area(node.Polygon()) < 0.0) return false;
    for (const auto& ch : node) {
        if (!tree_is_well_formed(*ch, !expect_outline)) return false;
    }
    return true;
}

void collect_tree_rings(const Clipper2Lib::PolyPath64& node, PolySet& outlines, std::vector<Ring>& holes) {
    for (const auto& ch : node) collect_tree_rings(*ch, outlines, holes);
    Ring ring = to_ring(node.Polygon());
    const double a = signed_area(ring);
    if (a > 0.0) {
        outlines.push_back({std::move(ring), {}});
    } else if (a < 0.0) {
        holes.push_back(std::move(ring));
    }
}

// SHAPE_POLY_SET::importPolyPath: the outlines in the holes of an outline come before it.
void import_outline(const Clipper2Lib::PolyPath64& node, PolySet& out) {
    Region g;
    g.outline = to_ring(node.Polygon());
    for (const auto& hole : node) {
        g.holes.push_back(to_ring(hole->Polygon()));
        for (const auto& island : *hole) import_outline(*island, out);
    }
    out.push_back(std::move(g));
}

enum class TreeImport { Repair, KiCad };

PolySet from_tree(const Clipper2Lib::PolyTree64& tree, TreeImport mode) {
    bool ok = true;
    for (const auto& n : tree) {
        if (!tree_is_well_formed(*n, true)) {
            ok = false;
            break;
        }
    }
    if (ok || mode == TreeImport::KiCad) {
        PolySet out;
        out.reserve(tree.Count());
        for (const auto& n : tree) import_outline(*n, out);
        return out;
    }

    // Clipper2 2.0.1's Path2ContainsPath1 returns false when every vertex of a hole lies on the
    // boundary of its enclosing outline, placing that negative-area hole at the top level of
    // PolyTree64. Re-attach every negative-area ring to its smallest enclosing positive outline so
    // the result keeps the invariant: positive outlines, negative holes.
    PolySet out;
    std::vector<Ring> holes;
    for (const auto& n : tree) collect_tree_rings(*n, out, holes);
    struct OutlineInfo {
        double area;
        std::int32_t min_x, max_x, min_y, max_y;
    };
    std::vector<OutlineInfo> info;
    info.reserve(out.size());
    for (const Region& g : out) {
        OutlineInfo o{signed_area(g.outline), g.outline[0].x, g.outline[0].x, g.outline[0].y, g.outline[0].y};
        for (const Point& p : g.outline) {
            o.min_x = std::min(o.min_x, p.x);
            o.max_x = std::max(o.max_x, p.x);
            o.min_y = std::min(o.min_y, p.y);
            o.max_y = std::max(o.max_y, p.y);
        }
        info.push_back(o);
    }
    for (Ring& h : holes) {
        double px = 0.0, py = 0.0;
        if (!interior_point(h, px, py)) continue;
        const double hole_area = -signed_area(h);
        std::size_t parent = out.size();
        for (std::size_t i = 0; i < out.size(); ++i) {
            if (info[i].area <= hole_area) continue;
            if (px < info[i].min_x || px > info[i].max_x || py < info[i].min_y || py > info[i].max_y) continue;
            if (ring_winding(out[i].outline, px, py) == 0) continue;
            if (parent == out.size() || info[i].area < info[parent].area) parent = i;
        }
        if (parent < out.size()) out[parent].holes.push_back(std::move(h));
    }
    return out;
}

// SHAPE_POLY_SET::PointInside tests the outlines only. A hole cannot make a
// connection exterior. Use the same integer ray crossings as SHAPE_LINE_CHAIN.
using kicad_int::P;
using kicad_int::rescale;

}  // namespace

namespace detail {

// Exact octagonal integer bounding box (0/90/45/135 deg slabs) for 32-bit KiCad coords.
// Separating 45-degree diagonal tracks avoids merging parallel bus traces into one union.
struct Box2i {
    std::int32_t x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
    std::int64_t u0 = INT64_MAX, u1 = INT64_MIN;  // x + y
    std::int64_t v0 = INT64_MAX, v1 = INT64_MIN;  // x - y

    bool empty() const { return x0 > x1; }

    void include(Point p) {
        x0 = std::min(x0, p.x);
        y0 = std::min(y0, p.y);
        x1 = std::max(x1, p.x);
        y1 = std::max(y1, p.y);
        const std::int64_t u = static_cast<std::int64_t>(p.x) + p.y;
        const std::int64_t v = static_cast<std::int64_t>(p.x) - p.y;
        u0 = std::min(u0, u);
        u1 = std::max(u1, u);
        v0 = std::min(v0, v);
        v1 = std::max(v1, v);
    }

    void expand(const Box2i& o) {
        if (o.empty()) return;
        x0 = std::min(x0, o.x0);
        y0 = std::min(y0, o.y0);
        x1 = std::max(x1, o.x1);
        y1 = std::max(y1, o.y1);
        u0 = std::min(u0, o.u0);
        u1 = std::max(u1, o.u1);
        v0 = std::min(v0, o.v0);
        v1 = std::max(v1, o.v1);
    }

    bool overlaps(const Box2i& o) const {
        return x0 <= o.x1 && o.x0 <= x1 && y0 <= o.y1 && o.y0 <= y1 &&
               u0 <= o.u1 && o.u0 <= u1 && v0 <= o.v1 && o.v0 <= v1;
    }

    bool strictly_inside(const Box2i& o) const {
        return x0 > o.x0 && x1 < o.x1 && y0 > o.y0 && y1 < o.y1;
    }

    bool contains_pt(Point p) const {
        if (p.x < x0 || p.x > x1 || p.y < y0 || p.y > y1) return false;
        const std::int64_t u = static_cast<std::int64_t>(p.x) + p.y;
        const std::int64_t v = static_cast<std::int64_t>(p.x) - p.y;
        return u >= u0 && u <= u1 && v >= v0 && v <= v1;
    }
};

Box2i ring_box(const Ring& r) {
    Box2i b;
    if (r.empty()) return b;
    const Point* const pts = r.data();
    const std::size_t n = r.size();
    std::int32_t x0 = pts[0].x, x1 = x0, y0 = pts[0].y, y1 = y0;
    std::int64_t u0 = static_cast<std::int64_t>(x0) + y0, u1 = u0;
    std::int64_t v0 = static_cast<std::int64_t>(x0) - y0, v1 = v0;
    for (std::size_t i = 1; i < n; ++i) {
        const std::int32_t x = pts[i].x, y = pts[i].y;
        if (x < x0) x0 = x;
        else if (x > x1) x1 = x;
        if (y < y0) y0 = y;
        else if (y > y1) y1 = y;
        const std::int64_t u = static_cast<std::int64_t>(x) + y;
        const std::int64_t v = static_cast<std::int64_t>(x) - y;
        if (u < u0) u0 = u;
        else if (u > u1) u1 = u;
        if (v < v0) v0 = v;
        else if (v > v1) v1 = v;
    }
    b.x0 = x0;
    b.y0 = y0;
    b.x1 = x1;
    b.y1 = y1;
    b.u0 = u0;
    b.u1 = u1;
    b.v0 = v0;
    b.v1 = v1;
    return b;
}

Box2i region_box(const Region& g) {
    Box2i b = ring_box(g.outline);
    for (const Ring& h : g.holes) b.expand(ring_box(h));
    return b;
}

// Lightweight axis-aligned integer bounding box (used where diagonal slabs aren't needed).
struct Rect2i {
    std::int32_t x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
    bool empty() const { return x0 > x1; }
    void include(Point p) {
        x0 = std::min(x0, p.x);
        y0 = std::min(y0, p.y);
        x1 = std::max(x1, p.x);
        y1 = std::max(y1, p.y);
    }
};

Rect2i ring_rect(const Ring& r) {
    Rect2i b;
    for (Point p : r) b.include(p);
    return b;
}

bool within_safe_span(const Rect2i& b) {
    if (b.empty()) return true;
    return static_cast<std::int64_t>(b.x1) - b.x0 <= 1000000000 &&
           static_cast<std::int64_t>(b.y1) - b.y0 <= 1000000000;
}

bool within_safe_span(const Box2i& b) {
    if (b.empty()) return true;
    return static_cast<std::int64_t>(b.x1) - b.x0 <= 1000000000 &&
           static_cast<std::int64_t>(b.y1) - b.y0 <= 1000000000;
}

// Returns +1 if strictly convex with positive area, -1 if strictly convex with
// negative area, and 0 otherwise. Turning number 1 rules out stars and overlaps.
template <class BoxT>
int strictly_convex(const Ring& r, const BoxT& b) {
    const std::size_t n = r.size();
    if (n < 3 || !within_safe_span(b)) return 0;
    const Point* const pts = r.data();
    std::int64_t ux = static_cast<std::int64_t>(pts[0].x) - pts[n - 1].x;
    std::int64_t uy = static_cast<std::int64_t>(pts[0].y) - pts[n - 1].y;
    int sign = 0;
    int turns = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const Point a = pts[i];
        const Point q = pts[i + 1 == n ? 0 : i + 1];
        const std::int64_t vx = static_cast<std::int64_t>(q.x) - a.x;
        const std::int64_t vy = static_cast<std::int64_t>(q.y) - a.y;
        const std::int64_t c = ux * vy - uy * vx;
        if (c == 0) return 0;
        const int s = c > 0 ? 1 : -1;
        if (sign == 0) sign = s;
        else if (s != sign) return 0;
        if (uy <= 0 && vy > 0) ++turns;
        ux = vx;
        uy = vy;
    }
    return turns == 1 ? sign : 0;
}

// Rotate a strictly-convex ring to Clipper2 2.0.1's canonical positive-area
// orientation and starting vertex (the vertex immediately after (max_x at min_y)).
void canonical_convex(Ring& r, int sign) {
    if (sign < 0) std::reverse(r.begin(), r.end());
    const std::size_t n = r.size();
    std::size_t best = 0;
    for (std::size_t i = 1; i < n; ++i) {
        if (r[i].y < r[best].y || (r[i].y == r[best].y && r[i].x > r[best].x)) best = i;
    }
    std::rotate(r.begin(), r.begin() + static_cast<std::ptrdiff_t>((best + 1) % n), r.end());
}

// Check that a simple hole ring has a single top local maximum (at min_y) so
// Clipper2 closes it uniquely at (min_x at min_y).
bool hole_single_top_max(const Ring& r) {
    const std::size_t n = r.size();
    if (n < 3) return false;
    std::int32_t min_y = r[0].y;
    for (Point p : r) min_y = std::min(min_y, p.y);
    // Count distinct transitions into strict local minima of y (Clipper2 maxima).
    int local_tops = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t prev = i ? i - 1 : n - 1;
        if (r[prev].y <= r[i].y) continue;
        // Walk across any horizontal plateau at r[i].y.
        std::size_t k = i;
        while (r[(k + 1) % n].y == r[i].y) {
            k = (k + 1) % n;
            if (k == i) return false;
        }
        if (r[(k + 1) % n].y > r[i].y) {
            if (r[i].y != min_y) return false;
            ++local_tops;
        }
    }
    return local_tops == 1;
}

int orient64(Point a, Point b, Point c) {
    const std::int64_t v = (static_cast<std::int64_t>(b.x) - a.x) * (static_cast<std::int64_t>(c.y) - a.y) -
                           (static_cast<std::int64_t>(b.y) - a.y) * (static_cast<std::int64_t>(c.x) - a.x);
    return (v > 0) - (v < 0);
}

// Callers have checked that the closed segment boxes overlap and that
// the combined span is at most 1e9 nm. For collinear edges the box test
// already proves contact. Otherwise each segment must straddle the other.
bool segs_touch_in_box(Point a, Point b, Point c, Point d) {
    return orient64(a, b, c) * orient64(a, b, d) <= 0 && orient64(c, d, a) * orient64(c, d, b) <= 0;
}

// Most candidate edges cut a corner off the box around a via or track.
// Test the two diagonal spans before walking the ring. Keep equality for
// a point or edge that touches the boundary.
bool touches_boundary(Point a, Point b, const Ring& ring, const Box2i& box) {
    const std::int64_t au = std::int64_t{a.x} + a.y, bu = std::int64_t{b.x} + b.y;
    if (std::max(au, bu) < box.u0 || std::min(au, bu) > box.u1) return false;
    const std::int64_t av = std::int64_t{a.x} - a.y, bv = std::int64_t{b.x} - b.y;
    if (std::max(av, bv) < box.v0 || std::min(av, bv) > box.v1) return false;

    const auto [x0, x1] = std::minmax(a.x, b.x);
    const auto [y0, y1] = std::minmax(a.y, b.y);
    Point prev = ring.back();
    for (Point p : ring) {
        if (!(p.x < x0 && prev.x < x0) && !(p.x > x1 && prev.x > x1) &&
            !(p.y < y0 && prev.y < y0) && !(p.y > y1 && prev.y > y1) &&
            segs_touch_in_box(a, b, prev, p))
            return true;
        prev = p;
    }
    return false;
}

// Exact ray-casting point-in-ring for points not on an edge (safe for span <= 1e9 nm).
bool point_in_ring(const Ring& r, Point p) {
    const std::size_t n = r.size();
    bool inside = false;
    for (std::size_t i = 0; i < n; ++i) {
        const Point a = r[i], b = r[i + 1 == n ? 0 : i + 1];
        if (a.y <= p.y) {
            if (b.y > p.y &&
                (static_cast<std::int64_t>(b.x) - a.x) * (static_cast<std::int64_t>(p.y) - a.y) >
                    (static_cast<std::int64_t>(p.x) - a.x) * (static_cast<std::int64_t>(b.y) - a.y))
                inside = !inside;
        } else if (b.y <= p.y &&
                   (static_cast<std::int64_t>(a.x) - b.x) * (static_cast<std::int64_t>(p.y) - b.y) >
                       (static_cast<std::int64_t>(p.x) - b.x) * (static_cast<std::int64_t>(a.y) - b.y)) {
            inside = !inside;
        }
    }
    return inside;
}

// Same ray-casting test evaluated at doubled coordinates (x2 / 2, y2 / 2).
bool point_in_ring_2x(const Ring& r, std::int64_t x2, std::int64_t y2) {
    const std::size_t n = r.size();
    bool inside = false;
    for (std::size_t i = 0; i < n; ++i) {
        const std::int64_t ax = static_cast<std::int64_t>(r[i].x) * 2;
        const std::int64_t ay = static_cast<std::int64_t>(r[i].y) * 2;
        const Point bp = r[i + 1 == n ? 0 : i + 1];
        const std::int64_t bx = static_cast<std::int64_t>(bp.x) * 2;
        const std::int64_t by = static_cast<std::int64_t>(bp.y) * 2;
        if (ay <= y2) {
            if (by > y2 && (bx - ax) * (y2 - ay) > (x2 - ax) * (by - ay)) inside = !inside;
        } else if (by <= y2 && (ax - bx) * (y2 - by) > (x2 - bx) * (ay - by)) {
            inside = !inside;
        }
    }
    return inside;
}

// Y-binned, X-sorted index over a single ring's edges for fast point-in-ring and touch queries.
struct RingIndex {
    struct Edge {
        std::int32_t x0, y0, x1, y1;
        std::int32_t max_before;
        std::uint32_t idx;
    };
    const Ring* ring = nullptr;
    Box2i box;
    std::int64_t y_span = 1;
    std::vector<std::vector<Edge>> bins;
    std::vector<Edge> tall;

    std::size_t bin_of(std::int32_t y) const {
        const std::int64_t dy = static_cast<std::int64_t>(std::clamp(y, box.y0, box.y1)) - box.y0;
        return static_cast<std::size_t>(dy * static_cast<std::int64_t>(bins.size()) / y_span);
    }

    static void finish(std::vector<Edge>& list) {
        std::sort(list.begin(), list.end(), [](const Edge& a, const Edge& b) { return a.x0 < b.x0; });
        std::int32_t best = INT32_MIN;
        for (Edge& e : list) {
            best = std::max(best, e.x1);
            e.max_before = best;
        }
    }

    void build(const Ring& r, const Box2i& b) {
        ring = &r;
        box = b;
        const std::size_t n = r.size();
        const std::size_t count = std::clamp<std::size_t>(n / 16, 1, 256);
        bins.assign(count, {});
        tall.clear();
        y_span = static_cast<std::int64_t>(box.y1) - box.y0 + 1;
        for (std::size_t i = 0; i < n; ++i) {
            const Point a = r[i], c = r[i + 1 == n ? 0 : i + 1];
            const Edge e{std::min(a.x, c.x), std::min(a.y, c.y), std::max(a.x, c.x), std::max(a.y, c.y),
                         0, static_cast<std::uint32_t>(i)};
            const std::size_t b0 = bin_of(e.y0), b1 = bin_of(e.y1);
            if (b1 - b0 > 8) {
                tall.push_back(e);
            } else {
                for (std::size_t k = b0; k <= b1; ++k) bins[k].push_back(e);
            }
        }
        for (auto& list : bins) finish(list);
        finish(tall);
    }

    bool point_inside(Point p) const {
        if (!box.contains_pt(p)) return false;
        const Ring& r = *ring;
        const std::size_t n = r.size();
        bool inside = false;
        auto scan = [&](const std::vector<Edge>& list) {
            // Only edges with x1 > p.x can cross the ray to +infinity in X.
            for (std::size_t k = list.size(); k-- > 0;) {
                const Edge& e = list[k];
                if (e.max_before <= p.x) break;
                if (e.x1 <= p.x || e.y0 > p.y || e.y1 < p.y) continue;
                const Point a = r[e.idx], b = r[e.idx + 1 == n ? 0 : e.idx + 1];
                if (a.y <= p.y) {
                    if (b.y > p.y &&
                        (static_cast<std::int64_t>(b.x) - a.x) * (static_cast<std::int64_t>(p.y) - a.y) >
                            (static_cast<std::int64_t>(p.x) - a.x) * (static_cast<std::int64_t>(b.y) - a.y))
                        inside = !inside;
                } else if (b.y <= p.y &&
                           (static_cast<std::int64_t>(a.x) - b.x) * (static_cast<std::int64_t>(p.y) - b.y) >
                               (static_cast<std::int64_t>(p.x) - b.x) * (static_cast<std::int64_t>(a.y) - b.y)) {
                    inside = !inside;
                }
            }
        };
        scan(bins[bin_of(p.y)]);
        scan(tall);
        return inside;
    }

    bool point_inside_2x(std::int64_t x2, std::int64_t y2) const {
        const auto py = static_cast<std::int32_t>(y2 >> 1);
        const auto px = static_cast<std::int32_t>(x2 >> 1);
        if (x2 < static_cast<std::int64_t>(box.x0) * 2 || x2 > static_cast<std::int64_t>(box.x1) * 2 ||
            y2 < static_cast<std::int64_t>(box.y0) * 2 || y2 > static_cast<std::int64_t>(box.y1) * 2)
            return false;
        const Ring& r = *ring;
        const std::size_t n = r.size();
        bool inside = false;
        auto scan = [&](const std::vector<Edge>& list) {
            for (std::size_t k = list.size(); k-- > 0;) {
                const Edge& e = list[k];
                if (e.max_before < px) break;
                if (e.x1 < px || e.y0 > py + 1 || e.y1 < py) continue;
                const std::int64_t ax = static_cast<std::int64_t>(r[e.idx].x) * 2;
                const std::int64_t ay = static_cast<std::int64_t>(r[e.idx].y) * 2;
                const Point bp = r[e.idx + 1 == n ? 0 : e.idx + 1];
                const std::int64_t bx = static_cast<std::int64_t>(bp.x) * 2;
                const std::int64_t by = static_cast<std::int64_t>(bp.y) * 2;
                if (ay <= y2) {
                    if (by > y2 && (bx - ax) * (y2 - ay) > (x2 - ax) * (by - ay)) inside = !inside;
                } else if (by <= y2 && (ax - bx) * (y2 - by) > (x2 - bx) * (ay - by)) {
                    inside = !inside;
                }
            }
        };
        scan(bins[bin_of(py)]);
        scan(tall);
        return inside;
    }

    bool touches_segment(Point p0, Point p1) const {
        const std::int32_t qx0 = std::min(p0.x, p1.x), qx1 = std::max(p0.x, p1.x);
        const std::int32_t qy0 = std::min(p0.y, p1.y), qy1 = std::max(p0.y, p1.y);
        if (qx1 < box.x0 || qx0 > box.x1 || qy1 < box.y0 || qy0 > box.y1) return false;
        const Ring& r = *ring;
        const std::size_t n = r.size();
        auto scan = [&](const std::vector<Edge>& list) {
            auto it = std::upper_bound(list.begin(), list.end(), qx1,
                                       [](std::int32_t x, const Edge& e) { return x < e.x0; });
            while (it != list.begin()) {
                --it;
                if (it->max_before < qx0) break;
                if (it->x1 < qx0 || it->y1 < qy0 || it->y0 > qy1) continue;
                const Point a = r[it->idx], b = r[it->idx + 1 == n ? 0 : it->idx + 1];
                if (segs_touch_in_box(a, b, p0, p1)) return true;
            }
            return false;
        };
        const std::size_t b0 = bin_of(qy0), b1 = bin_of(qy1);
        for (std::size_t k = b0; k <= b1; ++k)
            if (scan(bins[k])) return true;
        return scan(tall);
    }

    bool touches_ring(const Ring& other, const Box2i& q) const {
        if (!box.overlaps(q)) return false;
        const std::size_t m = other.size();
        if (m > 32) {
            for (std::size_t j = 0; j < m; ++j)
                if (touches_segment(other[j], other[j + 1 == m ? 0 : j + 1])) return true;
            return false;
        }
        const Ring& r = *ring;
        const std::size_t n = r.size();
        auto scan = [&](const std::vector<Edge>& list) {
            auto it = std::upper_bound(list.begin(), list.end(), q.x1,
                                       [](std::int32_t x, const Edge& e) { return x < e.x0; });
            while (it != list.begin()) {
                --it;
                if (it->max_before < q.x0) break;
                if (it->x1 < q.x0 || it->y1 < q.y0 || it->y0 > q.y1) continue;
                const Point a = r[it->idx], b = r[it->idx + 1 == n ? 0 : it->idx + 1];
                if (touches_boundary(a, b, other, q)) return true;
            }
            return false;
        };
        const std::size_t b0 = bin_of(q.y0), b1 = bin_of(q.y1);
        for (std::size_t k = b0; k <= b1; ++k)
            if (scan(bins[k])) return true;
        return scan(tall);
    }
};

// Y-binned, X-sorted index over a list of bounding boxes (e.g. plane holes).
struct BoxIndex {
    struct Entry {
        std::int32_t x0, y0, x1, y1;
        std::int32_t max_before;
        std::uint32_t idx;
    };
    Box2i bounds;
    std::int64_t y_span = 1;
    std::vector<std::vector<Entry>> bins;
    std::vector<Entry> tall;
    const std::vector<Box2i>* boxes = nullptr;

    std::size_t bin_of(std::int32_t y) const {
        const std::int64_t dy = static_cast<std::int64_t>(std::clamp(y, bounds.y0, bounds.y1)) - bounds.y0;
        return static_cast<std::size_t>(dy * static_cast<std::int64_t>(bins.size()) / y_span);
    }

    static void finish(std::vector<Entry>& list) {
        std::sort(list.begin(), list.end(), [](const Entry& a, const Entry& b) { return a.x0 < b.x0; });
        std::int32_t best = INT32_MIN;
        for (Entry& e : list) {
            best = std::max(best, e.x1);
            e.max_before = best;
        }
    }

    void build(const std::vector<Box2i>& list, const Box2i& outer) {
        boxes = &list;
        bounds = outer;
        const std::size_t count = std::clamp<std::size_t>(list.size() / 8, 1, 512);
        bins.assign(count, {});
        tall.clear();
        y_span = static_cast<std::int64_t>(bounds.y1) - bounds.y0 + 1;
        for (std::size_t i = 0; i < list.size(); ++i) {
            const Box2i& b = list[i];
            if (b.empty()) continue;
            const Entry e{b.x0, b.y0, b.x1, b.y1, 0, static_cast<std::uint32_t>(i)};
            const std::size_t b0 = bin_of(b.y0), b1 = bin_of(b.y1);
            if (b1 - b0 > 8) {
                tall.push_back(e);
            } else {
                for (std::size_t k = b0; k <= b1; ++k) bins[k].push_back(e);
            }
        }
        for (auto& b : bins) finish(b);
        finish(tall);
    }

    bool any_overlaps(const Box2i& q) const {
        if (!bounds.overlaps(q)) return false;
        const auto& list = *boxes;
        auto scan = [&](const std::vector<Entry>& vec) {
            auto it = std::upper_bound(vec.begin(), vec.end(), q.x1,
                                       [](std::int32_t x, const Entry& e) { return x < e.x0; });
            while (it != vec.begin()) {
                --it;
                if (it->max_before < q.x0) break;
                if (it->x1 < q.x0 || it->y1 < q.y0 || it->y0 > q.y1) continue;
                const Box2i& b = list[it->idx];
                if (b.u0 <= q.u1 && q.u0 <= b.u1 && b.v0 <= q.v1 && q.v0 <= b.v1) return true;
            }
            return false;
        };
        const std::size_t b0 = bin_of(q.y0), b1 = bin_of(q.y1);
        for (std::size_t k = b0; k <= b1; ++k)
            if (scan(bins[k])) return true;
        return scan(tall);
    }

    void overlapping(const Box2i& q, std::vector<std::uint32_t>& out) const {
        out.clear();
        if (!bounds.overlaps(q)) return;
        const auto& list = *boxes;
        auto scan = [&](const std::vector<Entry>& vec) {
            auto it = std::upper_bound(vec.begin(), vec.end(), q.x1,
                                       [](std::int32_t x, const Entry& e) { return x < e.x0; });
            while (it != vec.begin()) {
                --it;
                if (it->max_before < q.x0) break;
                if (it->x1 < q.x0 || it->y1 < q.y0 || it->y0 > q.y1) continue;
                const Box2i& b = list[it->idx];
                if (b.u0 <= q.u1 && q.u0 <= b.u1 && b.v0 <= q.v1 && q.v0 <= b.v1) out.push_back(it->idx);
            }
        };
        const std::size_t b0 = bin_of(q.y0), b1 = bin_of(q.y1);
        for (std::size_t k = b0; k <= b1; ++k) scan(bins[k]);
        scan(tall);
        if (out.size() > 1) {
            std::sort(out.begin(), out.end());
            out.erase(std::unique(out.begin(), out.end()), out.end());
        }
    }
};

// Y-sorted index over a verified plane's horizontal fracture bridge segments.
struct BridgeIndex {
    struct Entry {
        std::int32_t y, x0, x1;
        std::uint32_t hole_idx;
    };
    std::vector<Entry> bridges;

    void build(std::vector<Entry> list) {
        std::sort(list.begin(), list.end(), [](const Entry& a, const Entry& b) {
            if (a.y != b.y) return a.y < b.y;
            if (a.x0 != b.x0) return a.x0 < b.x0;
            return a.hole_idx < b.hole_idx;
        });
        bridges = std::move(list);
    }

    static bool seg_overlaps_box(const Entry& e, const Box2i& q) {
        if (e.x0 > q.x1 || q.x0 > e.x1) return false;
        const std::int64_t u0 = static_cast<std::int64_t>(e.x0) + e.y;
        const std::int64_t u1 = static_cast<std::int64_t>(e.x1) + e.y;
        const std::int64_t v0 = static_cast<std::int64_t>(e.x0) - e.y;
        const std::int64_t v1 = static_cast<std::int64_t>(e.x1) - e.y;
        return u0 <= q.u1 && q.u0 <= u1 && v0 <= q.v1 && q.v0 <= v1;
    }

    void overlapping_entries(const Box2i& q, std::vector<std::uint32_t>& out) const {
        out.clear();
        auto it = std::lower_bound(bridges.begin(), bridges.end(), q.y0,
                                   [](const Entry& e, std::int32_t y) { return e.y < y; });
        for (; it != bridges.end() && it->y <= q.y1; ++it)
            if (seg_overlaps_box(*it, q)) out.push_back(static_cast<std::uint32_t>(it - bridges.begin()));
    }
};

enum class BridgeRel : std::uint8_t { Disjoint, StrictCross, Graze };

// Exact integer classification of a simple interior ring `r` (whose coordinates fit within
// the verified plane's safe span) against a horizontal bridge segment (e.x0, e.y)..(e.x1, e.y).
inline BridgeRel classify_bridge(const Ring& r, const BridgeIndex::Entry& e) {
    struct Cross {
        std::int32_t ax;
        std::int64_t num, den;  // exact x = ax + num / den, den > 0
    };
    const std::size_t n = r.size();
    const std::int32_t y = e.y, x0 = e.x0, x1 = e.x1;
    // Any vertex or horizontal edge lying directly on the closed bridge segment is a boundary graze.
    for (std::size_t i = 0; i < n; ++i) {
        const Point a = r[i], b = r[i + 1 == n ? 0 : i + 1];
        if (a.y == y && b.y == y) {
            if (std::max(a.x, b.x) >= x0 && std::min(a.x, b.x) <= x1) return BridgeRel::Graze;
        } else if (a.y == y) {
            if (a.x >= x0 && a.x <= x1) return BridgeRel::Graze;
        }
    }
    auto eval_side = [&](bool upper) -> BridgeRel {
        Cross cross[2];
        int nc = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const Point a = r[i], b = r[i + 1 == n ? 0 : i + 1];
            const bool a_side = upper ? (a.y <= y) : (a.y < y);
            const bool b_side = upper ? (b.y <= y) : (b.y < y);
            if (a_side == b_side) continue;
            if (nc == 2) return BridgeRel::Graze;
            std::int64_t dy = static_cast<std::int64_t>(b.y) - a.y;
            std::int64_t num = (static_cast<std::int64_t>(y) - a.y) * (static_cast<std::int64_t>(b.x) - a.x);
            if (dy < 0) {
                dy = -dy;
                num = -num;
            }
            cross[nc++] = {a.x, num, dy};
        }
        if (nc == 0) return BridgeRel::Disjoint;
        if (nc != 2) return BridgeRel::Graze;
        auto cmp_x = [](const Cross& c, std::int32_t X) -> int {
            const std::int64_t rhs = (static_cast<std::int64_t>(X) - c.ax) * c.den;
            return c.num < rhs ? -1 : (c.num > rhs ? 1 : 0);
        };
        const int lo0 = cmp_x(cross[0], x0), hi0 = cmp_x(cross[0], x1);
        const int lo1 = cmp_x(cross[1], x0), hi1 = cmp_x(cross[1], x1);
        if (lo0 < 0 && lo1 < 0) return BridgeRel::Disjoint;
        if (hi0 > 0 && hi1 > 0) return BridgeRel::Disjoint;
        if (lo0 == 0 || hi0 == 0 || lo1 == 0 || hi1 == 0) return BridgeRel::Graze;
        if (lo0 > 0 && hi0 < 0 && lo1 > 0 && hi1 < 0) {
            auto split_rat = [](const Cross& c) -> std::pair<std::int64_t, std::int64_t> {
                std::int64_t q = c.num / c.den;
                std::int64_t rem = c.num % c.den;
                if (rem < 0) {
                    --q;
                    rem += c.den;
                }
                return {static_cast<std::int64_t>(c.ax) + q, rem};
            };
            const auto [q0, r0] = split_rat(cross[0]);
            const auto [q1, r1] = split_rat(cross[1]);
            if (q0 == q1 && r0 * cross[1].den == r1 * cross[0].den) return BridgeRel::Graze;
        }
        return BridgeRel::StrictCross;
    };
    const BridgeRel hi = eval_side(true);
    const BridgeRel lo = eval_side(false);
    if (hi == lo) return hi;
    return BridgeRel::Graze;
}

}  // namespace detail

struct VerifiedPlane {
    struct BridgeLink {
        std::int32_t parent = -1;  // -1 = outline, >= 0 = index in region.holes
        std::uint32_t left_v = 0;  // vertex index in parent ring
        std::uint32_t right_v = 0; // vertex index in this hole ring
    };
    Region region;
    Ring original;
    detail::Box2i o_box;
    detail::RingIndex o_index;
    std::vector<detail::Box2i> h_boxes;
    detail::BoxIndex hole_index;
    detail::BridgeIndex bridge_index;
    std::vector<BridgeLink> hole_bridges;
    std::vector<std::uint8_t> hole_min_kind;  // 0=mixed/fail-closed, 1=pointed at min_y, 2=horizontal at min_y
    std::vector<std::uint32_t> hole_min_v;    // max_x at min_y (pointed) or min_x at min_y (horizontal)
    std::vector<std::uint32_t> child_off;
    std::vector<std::uint32_t> children;
};

namespace {

using detail::Box2i;
using detail::BoxIndex;
using detail::canonical_convex;
using detail::hole_single_top_max;
using detail::orient64;
using detail::point_in_ring;
using detail::point_in_ring_2x;
using detail::Rect2i;
using detail::region_box;
using detail::ring_box;
using detail::ring_rect;
using detail::RingIndex;
using detail::segs_touch_in_box;
using detail::strictly_convex;
using detail::within_safe_span;

// Leaves n..2n-1 are consecutive edges. Built lazily only when exterior() runs.
struct EdgeTree {
    struct Box {
        Point low, high;
    };
    std::vector<Box> boxes;

    void build(const Ring& r) {
        const auto n = r.size();
        boxes.resize(2 * n);
        for (std::size_t i = 0; i < n; ++i) {
            const Point a = r[i], b = r[i + 1 == n ? 0 : i + 1];
            boxes[n + i] = {{std::min(a.x, b.x), std::min(a.y, b.y)}, {std::max(a.x, b.x), std::max(a.y, b.y)}};
        }
        for (auto i = n; i > 1;) {
            --i;
            const Box& a = boxes[2 * i];
            const Box& b = boxes[2 * i + 1];
            boxes[i] = {{std::min(a.low.x, b.low.x), std::min(a.low.y, b.low.y)},
                        {std::max(a.high.x, b.high.x), std::max(a.high.y, b.high.y)}};
        }
    }

    bool inside(const Ring& r, P p, std::size_t i = 1) const {
        const Box& b = boxes[i];
        if (p.y <= b.low.y || p.y > b.high.y || p.x >= b.high.x) return false;
        if (i < r.size()) return inside(r, p, 2 * i) != inside(r, p, 2 * i + 1);
        const auto j = i - r.size();
        const Point a = r[j], c = r[j + 1 == r.size() ? 0 : j + 1];
        return p.x - a.x < rescale(std::int64_t{c.x} - a.x, p.y - a.y, std::int64_t{c.y} - a.y);
    }
};

struct Outlines {
    const PolySet& input;
    std::vector<EdgeTree> trees;
    std::vector<Rect2i> boxes;

    explicit Outlines(const PolySet& s) : input(s) {}

    void ensure_init() {
        if (!boxes.empty() || input.empty()) return;
        trees.resize(input.size());
        boxes.resize(input.size());
        for (std::size_t i = 0; i < input.size(); ++i) boxes[i] = ring_rect(input[i].outline);
    }

    EdgeTree& tree(std::size_t i) {
        if (trees[i].boxes.empty()) trees[i].build(input[i].outline);
        return trees[i];
    }

    bool inside_one(std::size_t i, P p) {
        const Rect2i& b = boxes[i];
        if (b.empty() || p.y <= b.y0 || p.y > b.y1 || p.x >= b.x1) return false;
        return tree(i).inside(input[i].outline, p);
    }

    bool inside(std::size_t index, P p) {
        ensure_init();
        if (inside_one(index, p)) return true;
        for (std::size_t i = 0; i < input.size(); ++i) {
            if (i != index && input[i].outline.size() >= 3 && inside_one(i, p)) return true;
        }
        return false;
    }
};

P delta(Point a, Point b) { return {std::int64_t{b.x} - a.x, std::int64_t{b.y} - a.y}; }

std::int64_t squared(P p) { return p.x * p.x + p.y * p.y; }

// SEG::ApproxCollinear measures both ends of the shorter edge against the
// line of the longer edge. The threshold applies after rounding the square.
bool collinear(Point a, Point b, Point c, Point d) {
    if (squared(delta(a, b)) < squared(delta(c, d))) {
        std::swap(a, c);
        std::swap(b, d);
    }
    const P v = delta(a, b);
    const auto len2 = squared(v);
    if (!len2) return false;
    for (Point end : {c, d}) {
        const P w = delta(a, end);
        const auto cross = v.x * w.y - v.y * w.x;
        if (rescale(cross, cross, len2) > 100) return false;
    }
    return true;
}

// KiCad tests only overlaps with a rounded length above 25 nm.
std::optional<std::pair<Point, Point>> waist_overlap(Point a, Point b, Point c, Point d) {
    const P dir = delta(a, b);
    const bool horizontal = std::abs(dir.x) >= std::abs(dir.y);
    Point ends[] = {a, b, c, d};
    std::sort(std::begin(ends), std::end(ends), [horizontal](Point p, Point q) {
        return horizontal ? p < q : Point{p.y, p.x} < Point{q.y, q.x};
    });
    if (squared(delta(ends[1], ends[2])) < 651) return {};
    return std::pair{ends[1], ends[2]};
}

// SHAPE_POLY_SET::isExteriorWaist probes 10 nm to each side of the overlap.
bool exterior(Outlines& outlines, std::size_t index, Point a, Point b, Point c, Point d) {
    const auto overlap = waist_overlap(a, b, c, d);
    if (!overlap) return false;
    const auto [s, e] = *overlap;
    const P v = delta(s, e);
    const auto len2 = squared(v);
    const P mid{(std::int64_t{s.x} + e.x) / 2, (std::int64_t{s.y} + e.y) / 2};
    const auto resize = [len2](std::int64_t x) {
        const auto n = std::llround(std::sqrt(rescale(100, x * x, len2)));
        return x < 0 ? -n : n;
    };
    const P perp{resize(-v.y), resize(v.x)};
    return !outlines.inside(index, {mid.x + perp.x, mid.y + perp.y}) &&
           !outlines.inside(index, {mid.x - perp.x, mid.y - perp.y});
}

// Visit every pair of non-adjacent edges (i < j) whose bounding boxes overlap.
// Stops early if visit(i, j) returns true.
template <class Visit>
bool overlapping_edge_pairs(const Ring& r, const Rect2i& b, const Visit& visit) {
    const std::size_t n = r.size();
    struct EdgeBox {
        std::int32_t x0, y0, x1, y1;
        std::int32_t max_before;
        std::uint32_t idx;
        std::uint16_t b0;
    };
    if (n <= 64) {
        EdgeBox eb[64];
        for (std::size_t i = 0; i < n; ++i) {
            const Point a = r[i], c = r[i + 1 == n ? 0 : i + 1];
            eb[i] = {std::min(a.x, c.x), std::min(a.y, c.y), std::max(a.x, c.x), std::max(a.y, c.y),
                     0, static_cast<std::uint32_t>(i), 0};
        }
        for (std::size_t i = 0; i < n; ++i) {
            const auto& e = eb[i];
            for (std::size_t j = i + 2; j < n; ++j) {
                if (i == 0 && j + 1 == n) continue;
                const auto& f = eb[j];
                if (e.x0 <= f.x1 && f.x0 <= e.x1 && e.y0 <= f.y1 && f.y0 <= e.y1 && visit(i, j)) return true;
            }
        }
        return false;
    }
    const std::size_t num_bins = std::clamp<std::size_t>(n / 64, 16, 1024);
    const std::int64_t y_span = static_cast<std::int64_t>(b.y1) - b.y0 + 1;
    auto bin_of = [&](std::int32_t y) -> std::size_t {
        return static_cast<std::size_t>((static_cast<std::int64_t>(y) - b.y0) *
                                        static_cast<std::int64_t>(num_bins) / y_span);
    };
    std::vector<std::vector<EdgeBox>> bins(num_bins);
    std::vector<EdgeBox> all;
    all.reserve(n);
    std::vector<EdgeBox> tall;
    for (std::size_t i = 0; i < n; ++i) {
        const Point a = r[i], c = r[i + 1 == n ? 0 : i + 1];
        const std::int32_t x0 = std::min(a.x, c.x), x1 = std::max(a.x, c.x);
        const std::int32_t y0 = std::min(a.y, c.y), y1 = std::max(a.y, c.y);
        const std::size_t b0 = bin_of(y0), b1 = bin_of(y1);
        const EdgeBox eb{x0, y0, x1, y1, 0, static_cast<std::uint32_t>(i), static_cast<std::uint16_t>(b0)};
        all.push_back(eb);
        if (b1 - b0 > 4) {
            tall.push_back(eb);
        } else {
            for (std::size_t k = b0; k <= b1; ++k) bins[k].push_back(eb);
        }
    }
    auto by_x0 = [](const EdgeBox& a, const EdgeBox& b) { return a.x0 < b.x0; };
    for (std::size_t k = 0; k < num_bins; ++k) {
        auto& list = bins[k];
        if (list.size() < 2) continue;
        std::sort(list.begin(), list.end(), by_x0);
        for (std::size_t p = 0; p < list.size(); ++p) {
            const EdgeBox& e = list[p];
            for (std::size_t q = p + 1; q < list.size() && list[q].x0 <= e.x1; ++q) {
                const EdgeBox& f = list[q];
                if (e.y0 <= f.y1 && f.y0 <= e.y1 && std::max(e.b0, f.b0) == k) {
                    const std::size_t i = std::min(e.idx, f.idx), j = std::max(e.idx, f.idx);
                    if (visit(i, j)) return true;
                }
            }
        }
    }
    if (!tall.empty()) {
        std::vector<std::uint8_t> is_tall(n, 0);
        for (const EdgeBox& e : tall) is_tall[e.idx] = 1;
        if (tall.size() <= 16) {
            for (const EdgeBox& e : tall) {
                for (const EdgeBox& f : all) {
                    if (is_tall[f.idx] && f.idx <= e.idx) continue;
                    if (e.x0 <= f.x1 && f.x0 <= e.x1 && e.y0 <= f.y1 && f.y0 <= e.y1) {
                        const std::size_t i = std::min(e.idx, f.idx), j = std::max(e.idx, f.idx);
                        if (visit(i, j)) return true;
                    }
                }
            }
        } else {
            std::sort(all.begin(), all.end(), by_x0);
            std::int32_t best = INT32_MIN;
            for (EdgeBox& eb : all) {
                best = std::max(best, eb.x1);
                eb.max_before = best;
            }
            for (const EdgeBox& e : tall) {
                auto it = std::upper_bound(all.begin(), all.end(), e.x1,
                                           [](std::int32_t x, const EdgeBox& f) { return x < f.x0; });
                while (it != all.begin()) {
                    --it;
                    if (it->max_before < e.x0) break;
                    if (it->x1 < e.x0 || e.y0 > it->y1 || it->y0 > e.y1) continue;
                    if (is_tall[it->idx] && it->idx <= e.idx) continue;
                    const std::size_t i = std::min(e.idx, it->idx), j = std::max(e.idx, it->idx);
                    if (visit(i, j)) return true;
                }
            }
        }
    }
    return false;
}

// splitCollinearOutlines. Select the first pair in outline order, even
// when the sweep visits it last. A split leaves the holes on the first part.
bool split(PolySet& input, std::size_t index, Outlines& outlines) {
    Ring& r = input[index].outline;
    const std::size_t n = r.size();
    if (n < 4) return false;
    const Rect2i b = outlines.boxes.empty() ? ring_rect(r) : outlines.boxes[index];
    // Each product and the sum of two products must fit in a signed 64-bit integer.
    if (static_cast<std::int64_t>(b.x1) - b.x0 > INT32_MAX || static_cast<std::int64_t>(b.y1) - b.y0 > INT32_MAX)
        throw std::overflow_error("outline too wide for KiCad segment arithmetic");
    if (strictly_convex(r, b) != 0) return false;

    const auto next = [n](std::size_t i) { return i + 1 == n ? 0 : i + 1; };
    std::pair best{n, n};
    overlapping_edge_pairs(r, b, [&](std::size_t i, std::size_t j) {
        if (next(i) == j || next(j) == i || std::pair{i, j} >= best) return false;
        const Point a = r[i], b_pt = r[next(i)], c = r[j], d = r[next(j)];
        if ((a == c && b_pt == d) || (a == d && b_pt == c)) return false;
        // For equal lengths, the first edge sets the reference line.
        if (collinear(a, b_pt, c, d) && exterior(outlines, index, a, b_pt, c, d)) best = {i, j};
        if (std::pair{j, i} < best && collinear(c, d, a, b_pt) && exterior(outlines, index, c, d, a, b_pt)) best = {j, i};
        return false;
    });
    if (best.first == n) return false;
    const auto part = [&](std::size_t start, std::size_t end) {
        Ring out;
        for (auto i = next(start);; i = next(i)) {
            if (out.empty() || out.back() != r[i]) out.push_back(r[i]);
            if (i == end) return out;
        }
    };
    Ring other = part(best.second, best.first);
    r = part(best.first, best.second);
    if (!outlines.boxes.empty()) {
        outlines.trees[index].boxes.clear();
        outlines.boxes[index] = ring_rect(r);
        outlines.trees.emplace_back();
        outlines.boxes.push_back(ring_rect(other));
    }
    input.push_back({std::move(other), {}});
    return true;
}

// Keep the original heights even if a plane later absorbs a shape.
// Only sort them if Clipper needs heights outside its own input.
struct ScanLines final : Clipper2Lib::ScanlineSource {
    std::vector<std::int32_t> heights, matches;
    std::vector<std::size_t> heads;
    std::unique_ptr<std::size_t[]> next;
    std::size_t visited = 0;
    bool sorted = false;
    bool sparse = false;

    // The local scan lines come from 32-bit vertices. Use 4096 strips
    // of 2^20 nm across that range.
    static std::size_t bin(std::int64_t y) {
        return static_cast<std::size_t>((y - INT32_MIN) >> 20);
    }

    const std::vector<std::int32_t>& Between(std::int64_t bottom, std::int64_t top) override {
        if (sorted) return heights;
        // A plane can have thousands of holes but only a few possible
        // edge crossings. Index heights in strips and sort only the hits.
        // Switch to the full sort if the searches revisit too many strips.
        if (sparse && visited < heights.size()) {
            if (heads.empty()) {
                heads.assign(4096, SIZE_MAX);
                next = std::make_unique_for_overwrite<std::size_t[]>(heights.size());
                for (std::size_t i = 0; i < heights.size(); ++i) {
                    auto& head = heads[bin(heights[i])];
                    next[i] = head;
                    head = i;
                }
            }
            matches.clear();
            for (auto b = bin(top + 1); b <= bin(bottom - 1); ++b) {
                for (auto i = heads[b]; i != SIZE_MAX; i = next[i]) {
                    ++visited;
                    if (heights[i] > top && heights[i] < bottom) matches.push_back(heights[i]);
                }
            }
            std::sort(matches.begin(), matches.end());
            matches.erase(std::unique(matches.begin(), matches.end()), matches.end());
            return matches;
        }
        if (heights.size() < 1024) {
            std::sort(heights.begin(), heights.end());
        } else {
            // Count all three radix digits together. The high digit
            // flips the sign bit to order negative coordinates first.
            std::size_t low[2048]{}, mid[2048]{}, high[1024]{};
            for (std::uint32_t y : heights) {
                ++low[y & 2047];
                ++mid[(y >> 11) & 2047];
                ++high[(y >> 22) ^ 512];
            }
            auto pass = [](const auto& src, auto& dst, auto& counts, auto key) {
                std::exclusive_scan(std::begin(counts), std::end(counts), std::begin(counts), std::size_t{});
                for (auto y : src) dst[counts[key(y)]++] = y;
            };
            std::vector<std::int32_t> tmp(heights.size());
            pass(heights, tmp, low, [](std::uint32_t y) { return y & 2047; });
            pass(tmp, heights, mid, [](std::uint32_t y) { return (y >> 11) & 2047; });
            pass(heights, tmp, high, [](std::uint32_t y) { return (y >> 22) ^ 512; });
            heights.swap(tmp);
        }
        heights.erase(std::unique(heights.begin(), heights.end()), heights.end());
        sorted = true;
        return heights;
    }
};

PolySet combine_impl(Op op, const PolySet& a, const PolySet& b, TreeImport mode, ScanLines* lines = nullptr) {
    using Clipper2Lib::ClipType;
    const ClipType type = op == Op::Union ? ClipType::Union : op == Op::Intersection ? ClipType::Intersection : ClipType::Difference;
    thread_local Clipper2Lib::Clipper64 c;
    thread_local std::vector<Clipper2Lib::ClipperBase::Path32View<Point>> views;
    struct Guard {
        Clipper2Lib::Clipper64& clipper;
        ~Guard() {
            clipper.ExtraScanlines(nullptr);
            clipper.Clear();
        }
    } guard{c};
    c.PreserveCollinear(true);
    c.ReverseSolution(false);
    c.ExtraScanlines(lines);
    if (!a.empty()) {
        collect_paths32(a, views);
        c.AddSubject32(views.data(), views.size());
    }
    if (!b.empty()) {
        collect_paths32(b, views);
        c.AddClip32(views.data(), views.size());
    }
    Clipper2Lib::PolyTree64 tree;
    if (!c.Execute(type, Clipper2Lib::FillRule::NonZero, tree))
        throw std::runtime_error("polyset: Clipper2 did not complete the operation");
    return from_tree(tree, mode);
}

PolySet simplify_raw(PolySet input, std::size_t skip_split_prefix = 0, ScanLines* lines = nullptr,
                     bool complete = false) {
    const auto original_size = input.size();
    Outlines outlines(input);
    for (std::size_t i = skip_split_prefix; i < input.size(); ++i)
        while (split(input, i, outlines)) {}
    // One intact group already schedules all its own heights. A split
    // can leave a degenerate path, so retain the original heights then.
    if (complete && input.size() == original_size) lines = nullptr;
    return combine_impl(Op::Union, input, {}, TreeImport::Repair, lines);
}

struct ActivePlane {
    std::shared_ptr<const VerifiedPlane> vp;
    std::unordered_map<std::uint32_t, RingIndex> hole_ring_indices;
    std::vector<std::uint8_t> bridge_broken;  // lazily allocated if a Phase B item strictly crosses a bridge
    std::vector<Ring> bridge_items;           // absorbed Phase B rings that strictly crossed >= 1 bridge
    std::vector<std::pair<std::uint32_t, std::uint32_t>> bridge_item_holes;  // (hole_idx, bridge_items idx)
    std::size_t source_idx = 0;

    // A disc that contains every vertex also contains every edge. Test
    // the distance to the whole boundary, including small concave steps
    // in the hole. The common span limit keeps all dot products in int64.
    static bool contains_disc(const Ring& hole, const Ring& other, const Box2i& box) {
        const std::int64_t cx = (std::int64_t{box.x0} + box.x1) / 2;
        const std::int64_t cy = (std::int64_t{box.y0} + box.y1) / 2;
        auto norm = [&](Point p) {
            const auto x = p.x - cx, y = p.y - cy;
            return x * x + y * y;
        };
        std::int64_t r2 = 0;
        for (Point p : other) r2 = std::max(r2, norm(p));

        Point a = hole.back();
        auto u = norm(a) - r2;
        if (u <= 0) return false;
        bool inside = false;
        for (Point b : hole) {
            const auto v = norm(b) - r2;
            if (v <= 0) return false;
            // At t on the segment the squared distance minus r2 is
            // u(1-t)^2 - 2d*t(1-t) + v*t^2. Require strict separation.
            const auto d = r2 - (a.x - cx) * (b.x - cx) - (a.y - cy) * (b.y - cy);
            if (d > 0) {
#if defined(__SIZEOF_INT128__)
                if (static_cast<__int128_t>(d) * d >= static_cast<__int128_t>(u) * v) return false;
#else
                const auto dd = Clipper2Lib::MultiplyUInt64(d, d);
                const auto uv = Clipper2Lib::MultiplyUInt64(u, v);
                if (dd.hi > uv.hi || (dd.hi == uv.hi && dd.lo >= uv.lo)) return false;
#endif
            }
            if ((a.y > cy) != (b.y > cy)) {
                const auto cross = (a.x - cx) * (b.y - cy) - (a.y - cy) * (b.x - cx);
                if ((cross > 0) == (b.y > a.y)) inside = !inside;
            }
            a = b;
            u = v;
        }
        return inside;
    }

    // A connected contour that misses the hole boundary is inside
    // if one vertex is inside. This also covers a plane with holes of
    // its own. All its copper lies within its outer contour.
    bool inside_hole(const Ring& other, const Box2i& box, std::vector<std::uint32_t>& candidates) {
        vp->hole_index.overlapping(box, candidates);
        for (auto h : candidates) {
            if (!box.strictly_inside(vp->h_boxes[h])) continue;
            const Ring& hole = vp->region.holes[h];
            // For a large hole use the edge index directly. For a small
            // hole try the disc first. If it fails, test the actual ring.
            if (hole.size() <= 128 && other.size() <= 64 && contains_disc(hole, other, box)) return true;
            if (!hole_touches_ring(h, other, box) && hole_contains_pt(h, other.front())) return true;
        }
        return false;
    }

    bool hole_touches_ring(std::uint32_t h, const Ring& other, const Box2i& q) {
        const Ring& hr = vp->region.holes[h];
        if (hr.size() <= 48) {
            const std::size_t nb = hr.size();
            for (std::size_t j = 0; j < nb; ++j) {
                const Point b0 = hr[j], b1 = hr[j + 1 == nb ? 0 : j + 1];
                if (std::max(b0.x, b1.x) < q.x0 || std::min(b0.x, b1.x) > q.x1 ||
                    std::max(b0.y, b1.y) < q.y0 || std::min(b0.y, b1.y) > q.y1)
                    continue;
                if (detail::touches_boundary(b0, b1, other, q)) return true;
            }
            return false;
        }
        auto it = hole_ring_indices.find(h);
        if (it == hole_ring_indices.end()) {
            RingIndex ri;
            ri.build(hr, vp->h_boxes[h]);
            it = hole_ring_indices.emplace(h, std::move(ri)).first;
        }
        return it->second.touches_ring(other, q);
    }

    bool hole_contains_pt(std::uint32_t h, Point p) {
        const Ring& hr = vp->region.holes[h];
        if (hr.size() <= 48) return point_in_ring(hr, p);
        auto it = hole_ring_indices.find(h);
        if (it == hole_ring_indices.end()) {
            RingIndex ri;
            ri.build(hr, vp->h_boxes[h]);
            it = hole_ring_indices.emplace(h, std::move(ri)).first;
        }
        return it->second.point_inside(p);
    }
};

// Verify that a fractured ring cleanly un-fractures into one simple positive outline
// and disjoint strictly-interior negative holes with all bridges inside solid copper.
bool try_unfracture(const Ring& r, const Box2i& rbox, VerifiedPlane& plane) {
    const std::size_t n = r.size();
    if (n < 64 || !within_safe_span(rbox)) return false;
    struct HorzEdge {
        std::int32_t y, x0, x1;
        std::uint32_t idx;
        std::uint8_t fwd;    // 1 if r[i].x < r[j].x, 0 if r[i].x > r[j].x
        std::uint8_t count;  // occurrences of (y, x0, x1) seen so far
    };
    std::vector<HorzEdge> horz;
    horz.reserve(n / 3);
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t j = i + 1 == n ? 0 : i + 1;
        if (r[i] == r[j]) return false;
        if (r[i].y != r[j].y) continue;
        const bool fwd = r[i].x < r[j].x;
        horz.push_back({r[i].y, fwd ? r[i].x : r[j].x, fwd ? r[j].x : r[i].x,
                        static_cast<std::uint32_t>(i), static_cast<std::uint8_t>(fwd ? 1 : 0), 1});
    }
    if (horz.size() < 2) return false;
    struct Bridge {
        std::int32_t x0, x1, y;
        std::uint32_t fwd_idx, rev_idx;  // fwd: x0 -> x1, rev: x1 -> x0
    };
    std::vector<Bridge> bridges;
    const std::size_t cap = std::bit_ceil(horz.size() * 2);
    const std::size_t mask = cap - 1;
    std::vector<std::uint32_t> table(cap, UINT32_MAX);
    auto hash_edge = [](std::int32_t y, std::int32_t x0, std::int32_t x1) -> std::size_t {
        std::uint64_t h = static_cast<std::uint64_t>(static_cast<std::uint32_t>(y)) * 0x9E3779B97F4A7C15ULL;
        h ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(x0)) * 0xBF58476D1CE4E5B9ULL;
        h ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(x1)) * 0x94D049BB133111EBULL;
        h ^= h >> 30;
        h *= 0xBF58476D1CE4E5B9ULL;
        h ^= h >> 27;
        return static_cast<std::size_t>(h);
    };
    for (std::size_t k = 0; k < horz.size(); ++k) {
        const HorzEdge& e = horz[k];
        std::size_t slot = hash_edge(e.y, e.x0, e.x1) & mask;
        while (table[slot] != UINT32_MAX) {
            HorzEdge& prev = horz[table[slot]];
            if (prev.y == e.y && prev.x0 == e.x0 && prev.x1 == e.x1) {
                if (prev.count >= 2 || prev.fwd == e.fwd) return false;
                prev.count = 2;
                const std::uint32_t fwd_i = prev.fwd ? prev.idx : e.idx;
                const std::uint32_t rev_i = prev.fwd ? e.idx : prev.idx;
                bridges.push_back({e.x0, e.x1, e.y, fwd_i, rev_i});
                goto matched_horz;
            }
            slot = (slot + 1) & mask;
        }
        table[slot] = static_cast<std::uint32_t>(k);
    matched_horz:;
    }
    if (bridges.empty()) return false;
    std::vector<std::int32_t> twin(n, -1);
    for (const Bridge& br : bridges) {
        twin[br.fwd_idx] = static_cast<std::int32_t>(br.rev_idx);
        twin[br.rev_idx] = static_cast<std::int32_t>(br.fwd_idx);
    }

    std::vector<std::uint8_t> vis(n, 0);
    std::vector<std::int32_t> vert_cyc(n, -1);   // 0 = outline, 1 + j = neg[j]
    std::vector<std::uint32_t> vert_pos(n, 0);
    std::vector<Ring> pos, neg;
    neg.reserve(bridges.size());
    Box2i o_box{};
    std::vector<Box2i> neg_boxes;
    neg_boxes.reserve(bridges.size());
    std::vector<std::uint32_t> orig_indices;
    orig_indices.reserve(64);
    for (std::size_t i = 0; i < n; ++i) {
        if (vis[i] || twin[i] >= 0) continue;
        Ring cyc;
        cyc.reserve(32);
        orig_indices.clear();
        std::size_t cur = i, guard = 0;
        while (!vis[cur]) {
            if (++guard > n) return false;
            vis[cur] = 1;
            orig_indices.push_back(static_cast<std::uint32_t>(cur));
            cyc.push_back(r[cur]);
            std::size_t nxt = cur + 1 == n ? 0 : cur + 1;
            while (twin[nxt] >= 0) {
                if (++guard > n) return false;
                const auto t = static_cast<std::size_t>(twin[nxt]);
                nxt = t + 1 == n ? 0 : t + 1;
            }
            cur = nxt;
        }
        if (cur != i || cyc.size() < 3) return false;
        // Reject adjacent duplicates or 180-degree collinear spikes (Clipper2 removes them),
        // and compute signed area and bounding box in the same pass.
        const std::size_t m = cyc.size();
        const Point* const cd = cyc.data();
        Point a = cd[m - 1];
        Point b = cd[0];
        std::int32_t bx0 = b.x, bx1 = b.x, by0 = b.y, by1 = b.y;
        std::int64_t bu0 = static_cast<std::int64_t>(b.x) + b.y, bu1 = bu0;
        std::int64_t bv0 = static_cast<std::int64_t>(b.x) - b.y, bv1 = bv0;
        double area_sum = 0.0;
        std::int64_t ux = static_cast<std::int64_t>(b.x) - a.x;
        std::int64_t uy = static_cast<std::int64_t>(b.y) - a.y;
        for (std::size_t k = 0; k < m; ++k) {
            if (a == b) return false;
            const Point c = cd[k + 1 == m ? 0 : k + 1];
            const std::int64_t vx = static_cast<std::int64_t>(c.x) - b.x;
            const std::int64_t vy = static_cast<std::int64_t>(c.y) - b.y;
            if (ux * vy - uy * vx == 0 && ux * vx + uy * vy < 0) return false;
            area_sum += (static_cast<double>(a.x) + b.x) * (static_cast<double>(a.y) - b.y);
            if (b.x < bx0) bx0 = b.x;
            if (b.x > bx1) bx1 = b.x;
            if (b.y < by0) by0 = b.y;
            if (b.y > by1) by1 = b.y;
            const std::int64_t u = static_cast<std::int64_t>(b.x) + b.y;
            const std::int64_t v = static_cast<std::int64_t>(b.x) - b.y;
            if (u < bu0) bu0 = u;
            if (u > bu1) bu1 = u;
            if (v < bv0) bv0 = v;
            if (v > bv1) bv1 = v;
            a = b;
            b = c;
            ux = vx;
            uy = vy;
        }
        const double area_val = -area_sum * 0.5;
        std::int32_t cid = -1;
        if (area_val > 0.0) {
            if (!pos.empty()) return false;
            cid = 0;
            o_box = {bx0, by0, bx1, by1, bu0, bu1, bv0, bv1};
            pos.push_back(std::move(cyc));
        } else if (area_val < 0.0) {
            cid = static_cast<std::int32_t>(1 + neg.size());
            neg_boxes.push_back({bx0, by0, bx1, by1, bu0, bu1, bv0, bv1});
            neg.push_back(std::move(cyc));
        } else {
            return false;
        }
        for (std::size_t k = 0; k < orig_indices.size(); ++k) {
            vert_cyc[orig_indices[k]] = cid;
            vert_pos[orig_indices[k]] = static_cast<std::uint32_t>(k);
        }
    }
    if (pos.size() != 1 || neg.empty() || bridges.size() != neg.size()) return false;

    // Match each hole to its unique incoming left-to-right bridge so we can rotate
    // every untouched hole to Clipper2 2.0.1's exact output starting vertex and order,
    // and re-splice touched hole sub-trees along their exact original bridges.
    struct HoleOrder {
        bool local_min = false;
        std::int32_t y = 0;
        std::int32_t x0 = 0;
        std::int32_t x1 = 0;
        std::int32_t parent_old = -1;
        std::uint32_t left_pos_old = 0;
        std::uint32_t right_pos_old = 0;
        std::size_t hole_idx = 0;
        bool seen = false;
    };
    std::vector<HoleOrder> hole_orders(neg.size());
    auto walk_above = [&](std::size_t start, int step, std::int32_t y) {
        std::size_t cur = start;
        for (std::size_t g = 0; g < n; ++g) {
            cur = step > 0 ? (cur + 1 == n ? 0 : cur + 1) : (cur == 0 ? n - 1 : cur - 1);
            if (r[cur].y != y) return r[cur].y > y;
        }
        return false;
    };
    for (const Bridge& br : bridges) {
        const std::size_t vr = br.fwd_idx + 1 == n ? 0 : br.fwd_idx + 1;
        const std::size_t vl = br.rev_idx + 1 == n ? 0 : br.rev_idx + 1;
        if (twin[vr] >= 0 || twin[vl] >= 0) return false;
        const std::int32_t rc = vert_cyc[vr];
        const std::int32_t lc = vert_cyc[vl];
        if (rc <= 0 || lc < 0 || rc == lc) return false;
        const std::size_t hi = static_cast<std::size_t>(rc - 1);
        if (hole_orders[hi].seen) return false;
        const bool has_above = walk_above(br.fwd_idx, -1, br.y) || walk_above(vr, +1, br.y) ||
                               walk_above(br.rev_idx, -1, br.y) || walk_above(vl, +1, br.y);
        hole_orders[hi] = {!has_above, br.y, br.x0, br.x1, lc - 1, vert_pos[vl], vert_pos[vr], hi, true};
    }
    // Verify the parent pointers form a valid tree rooted at outline (-1).
    std::vector<std::uint8_t> has_child(neg.size(), 0);
    {
        std::vector<std::uint8_t> state(neg.size(), 0);  // 0=unvisited, 1=visiting, 2=ok
        for (std::size_t j = 0; j < neg.size(); ++j) {
            if (!hole_orders[j].seen) return false;
            if (hole_orders[j].parent_old >= 0) has_child[static_cast<std::size_t>(hole_orders[j].parent_old)] = 1;
            std::int32_t cur = static_cast<std::int32_t>(j);
            while (cur >= 0 && state[static_cast<std::size_t>(cur)] == 0) {
                state[static_cast<std::size_t>(cur)] = 1;
                cur = hole_orders[static_cast<std::size_t>(cur)].parent_old;
            }
            if (cur >= 0 && state[static_cast<std::size_t>(cur)] == 1) return false;
            cur = static_cast<std::int32_t>(j);
            while (cur >= 0 && state[static_cast<std::size_t>(cur)] == 1) {
                state[static_cast<std::size_t>(cur)] = 2;
                cur = hole_orders[static_cast<std::size_t>(cur)].parent_old;
            }
        }
    }
    std::vector<std::size_t> shifts(neg.size(), 0);
    for (std::size_t j = 0; j < neg.size(); ++j) {
        const std::size_t m = neg[j].size();
        if (hole_orders[j].local_min) {
            if (has_child[j] || !hole_single_top_max(neg[j])) return false;
            std::size_t best = 0;
            for (std::size_t i = 1; i < m; ++i) {
                if (neg[j][i].y < neg[j][best].y ||
                    (neg[j][i].y == neg[j][best].y && neg[j][i].x < neg[j][best].x))
                    best = i;
            }
            shifts[j] = (best + 1) % m;
        } else {
            const auto start = static_cast<std::size_t>(hole_orders[j].right_pos_old);
            const auto next = (start + 1) % m;
            // At the top of a vertical left side the hole can turn back
            // below the bridge on both sides. Clipper can start the hole
            // before that side. Let it decide which end gets the next cut.
            if (neg[j][next].x == neg[j][start].x && neg[j][next].y > neg[j][start].y &&
                neg[j][(start + m - 1) % m].y > neg[j][start].y)
                return false;
            shifts[j] = next;
        }
        std::rotate(neg[j].begin(), neg[j].begin() + static_cast<std::ptrdiff_t>(shifts[j]), neg[j].end());
    }
    std::sort(hole_orders.begin(), hole_orders.end(), [](const HoleOrder& a, const HoleOrder& b) {
        if (a.local_min != b.local_min) return a.local_min > b.local_min;
        if (a.y != b.y) return a.y > b.y;
        if (a.x0 != b.x0) return a.x0 < b.x0;
        return a.hole_idx < b.hole_idx;
    });
    std::vector<std::int32_t> old_to_new(neg.size(), 0);
    for (std::size_t nh = 0; nh < neg.size(); ++nh) old_to_new[hole_orders[nh].hole_idx] = static_cast<std::int32_t>(nh);
    std::vector<std::size_t> old_sizes(neg.size(), 0);
    for (std::size_t j = 0; j < neg.size(); ++j) old_sizes[j] = neg[j].size();
    std::vector<VerifiedPlane::BridgeLink> hole_bridges(neg.size());
    std::vector<detail::BridgeIndex::Entry> bridge_entries;
    bridge_entries.reserve(neg.size());
    std::vector<Box2i> h_boxes;
    h_boxes.reserve(neg.size());
    std::size_t total_edges = pos[0].size();
    {
        std::vector<Ring> ordered;
        ordered.reserve(neg.size());
        for (std::size_t nh = 0; nh < neg.size(); ++nh) {
            const HoleOrder& ho = hole_orders[nh];
            const std::size_t m_self = old_sizes[ho.hole_idx];
            const std::uint32_t rv =
                static_cast<std::uint32_t>((ho.right_pos_old + m_self - shifts[ho.hole_idx]) % m_self);
            std::int32_t p_new = -1;
            std::uint32_t lv = ho.left_pos_old;
            if (ho.parent_old >= 0) {
                const auto po = static_cast<std::size_t>(ho.parent_old);
                const std::size_t m_par = old_sizes[po];
                p_new = old_to_new[po];
                lv = static_cast<std::uint32_t>((ho.left_pos_old + m_par - shifts[po]) % m_par);
            }
            hole_bridges[nh] = {p_new, lv, rv};
            bridge_entries.push_back({ho.y, ho.x0, ho.x1, static_cast<std::uint32_t>(nh)});
            const Box2i hb = neg_boxes[ho.hole_idx];
            if (!hb.strictly_inside(o_box)) return false;
            h_boxes.push_back(hb);
            total_edges += m_self;
            ordered.push_back(std::move(neg[ho.hole_idx]));
        }
        neg = std::move(ordered);
    }

    Ring& outline = pos[0];

    // Verify all edges across outline + holes are pairwise non-intersecting and non-touching
    // using a single contiguous CSR bucket array (zero per-bin heap allocations).
    struct Seg {
        std::int32_t x0, y0, x1, y1;
        std::int32_t max_before;
        std::uint32_t ring_id;  // 0 = outline, 1 + j = neg[j]
        std::uint32_t edge_idx;
        std::uint16_t b0;
    };
    const std::size_t num_bins = std::clamp<std::size_t>(total_edges / 64, 16, 1024);
    const std::uint64_t y_span = static_cast<std::uint64_t>(static_cast<std::int64_t>(o_box.y1) - o_box.y0 + 1);
    const std::uint64_t y_scale = ((static_cast<std::uint64_t>(num_bins) << 32) - 1) / y_span;
    auto bin_of = [&](std::int32_t y) -> std::size_t {
        // The outline bounds all holes and bridge endpoints.
        const auto dy = static_cast<std::uint64_t>(static_cast<std::int64_t>(y) - o_box.y0);
        return static_cast<std::size_t>((dy * y_scale) >> 32);
    };
    auto ring_of = [&](std::uint32_t rid) -> const Ring& { return rid == 0 ? outline : neg[rid - 1]; };

    // If every edge turns strictly clockwise about the centre and the
    // ring winds around it once, its edges occupy disjoint angular
    // intervals. The ring is simple. Index its box as one entry and
    // test the original edges only against other entries and bridges.
    constexpr std::uint32_t whole = UINT32_MAX;
    std::vector<bool> grouped(neg.size());
    auto winds_once_clockwise = [](const Ring& ring, const Box2i& box) {
        const Point centre{std::midpoint(box.x0, box.x1), std::midpoint(box.y0, box.y1)};
        // A simple ring can still have a narrow tip. Let D bound all
        // radii and K be the least clockwise cross product. Each edge
        // stays at least K/(2D) from the centre. Nonadjacent edges have
        // at least one angular interval between them, with sine >= K/D².
        // Their distance is therefore >= K²/(2D³). Require at least
        // 16 nm. A waist with overlapping boxes has a gap < 11*sqrt(2)
        // at a common coordinate on the longer edge's dominant axis.
        const std::int64_t span = std::max(box.x1 - box.x0, box.y1 - box.y0) + 1;
        std::int64_t least = INT64_MAX;
        Point a = ring.back();
        int turns = 0;
        for (Point b : ring) {
            const auto u = delta(centre, a), v = delta(centre, b);
            const auto cross = u.y * v.x - u.x * v.y;
            if (cross <= 0) return false;
            least = std::min(least, cross);
            if (a.y >= centre.y && b.y < centre.y) ++turns;
            a = b;
        }
        const auto lower = least / span;
        return turns == 1 && lower * lower >= 32 * span;
    };
    std::vector<std::uint32_t> bin_off(num_bins + 1, 0);
    std::size_t tall_count = 0;
    auto count_ring = [&](const Ring& rg) {
        auto prior = bin_of(rg.back().y);
        for (Point p : rg) {
            const auto current = bin_of(p.y);
            if (prior == current) {
                ++bin_off[prior + 1];
            } else {
                const auto b0 = std::min(prior, current), b1 = std::max(prior, current);
                prior = current;
                if (b1 - b0 > 4) ++tall_count;
                else
                    for (std::size_t k = b0; k <= b1; ++k) ++bin_off[k + 1];
            }
        }
    };
    count_ring(outline);
    for (std::size_t j = 0; j < neg.size(); ++j) {
        const Box2i& b = h_boxes[j];
        const auto lo = bin_of(b.y0), hi = bin_of(b.y1);
        if (hi - lo <= 4 && neg[j].size() <= 128 && winds_once_clockwise(neg[j], b)) {
            grouped[j] = true;
            for (auto k = lo; k <= hi; ++k) ++bin_off[k + 1];
        } else {
            count_ring(neg[j]);
        }
    }
    for (std::size_t k = 0; k < num_bins; ++k) bin_off[k + 1] += bin_off[k];

    auto pool = std::make_unique_for_overwrite<Seg[]>(bin_off[num_bins]);
    std::vector<std::uint32_t> cursor(bin_off.begin(), bin_off.begin() + static_cast<std::ptrdiff_t>(num_bins));
    std::vector<Seg> tall;
    tall.reserve(tall_count);
    auto scatter_ring = [&](std::uint32_t rid, const Ring& rg) {
        const std::size_t m = rg.size();
        const Point* const d = rg.data();
        auto prior = bin_of(d[0].y);
        for (std::size_t i = 0; i < m; ++i) {
            const Point a = d[i], c = d[i + 1 == m ? 0 : i + 1];
            const std::int32_t x0 = std::min(a.x, c.x), x1 = std::max(a.x, c.x);
            const std::int32_t y0 = std::min(a.y, c.y), y1 = std::max(a.y, c.y);
            const auto current = bin_of(c.y);
            if (prior == current) {
                pool[cursor[prior]++] =
                    Seg{x0, y0, x1, y1, 0, rid, static_cast<std::uint32_t>(i), static_cast<std::uint16_t>(prior)};
            } else {
                const auto b0 = std::min(prior, current), b1 = std::max(prior, current);
                prior = current;
                const Seg s{x0, y0, x1, y1, 0, rid, static_cast<std::uint32_t>(i), static_cast<std::uint16_t>(b0)};
                if (b1 - b0 > 4) tall.push_back(s);
                else
                    for (std::size_t k = b0; k <= b1; ++k) pool[cursor[k]++] = s;
            }
        }
    };
    scatter_ring(0, outline);
    for (std::size_t j = 0; j < neg.size(); ++j) {
        const auto rid = static_cast<std::uint32_t>(j + 1);
        if (!grouped[j]) {
            scatter_ring(rid, neg[j]);
            continue;
        }
        const Box2i& b = h_boxes[j];
        const auto lo = bin_of(b.y0), hi = bin_of(b.y1);
        const Seg entry{b.x0, b.y0, b.x1, b.y1, 0, rid, whole, static_cast<std::uint16_t>(lo)};
        for (auto k = lo; k <= hi; ++k) pool[cursor[k]++] = entry;
    }

    auto segs_conflict = [&](const Seg& e, const Seg& f) {
        if (e.edge_idx == whole || f.edge_idx == whole) {
            const Seg& group = e.edge_idx == whole ? e : f;
            const Seg& other = e.edge_idx == whole ? f : e;
            const auto& hole = ring_of(group.ring_id);
            const auto& box = h_boxes[group.ring_id - 1];
            const auto& r = ring_of(other.ring_id);
            auto hit = [&](Point a, Point b) {
                return std::max(a.x, b.x) >= box.x0 && std::min(a.x, b.x) <= box.x1 &&
                       std::max(a.y, b.y) >= box.y0 && std::min(a.y, b.y) <= box.y1 &&
                       detail::touches_boundary(a, b, hole, box);
            };
            if (other.edge_idx != whole) return hit(r[other.edge_idx], r[(other.edge_idx + 1) % r.size()]);
            Point a = r.back();
            for (Point b : r) {
                if (hit(a, b)) return true;
                a = b;
            }
            return false;
        }
        const Ring& ra = ring_of(e.ring_id);
        const Ring& rb = ring_of(f.ring_id);
        const Point a0 = ra[e.edge_idx], a1 = ra[e.edge_idx + 1 == ra.size() ? 0 : e.edge_idx + 1];
        const Point b0 = rb[f.edge_idx], b1 = rb[f.edge_idx + 1 == rb.size() ? 0 : f.edge_idx + 1];
        if (segs_touch_in_box(a0, a1, b0, b1)) return true;
        // A thin tip can pass KiCad's approximate collinearity test
        // even when its sides do not touch. Leave the exterior probes
        // to split(), with the other copper present. Check both orders
        // because equal lengths use the first edge as the reference.
        return e.ring_id == f.ring_id &&
               ((collinear(a0, a1, b0, b1) && waist_overlap(a0, a1, b0, b1)) ||
                (collinear(b0, b1, a0, a1) && waist_overlap(b0, b1, a0, a1)));
    };
    auto adjacent_same_ring = [&](const Seg& e, const Seg& f) {
        if (e.ring_id != f.ring_id) return false;
        const std::uint32_t d = e.edge_idx < f.edge_idx ? f.edge_idx - e.edge_idx : e.edge_idx - f.edge_idx;
        return d <= 1 || d + 1 == ring_of(e.ring_id).size();
    };
    auto by_x0 = [](const Seg& a, const Seg& b) { return a.x0 < b.x0; };
    auto finish_range = [&](Seg* begin, Seg* end) {
        std::sort(begin, end, by_x0);
        std::int32_t best = INT32_MIN;
        for (Seg* s = begin; s != end; ++s) {
            best = std::max(best, s->x1);
            s->max_before = best;
        }
    };
    for (std::size_t k = 0; k < num_bins; ++k) {
        const std::uint32_t start = bin_off[k], stop = bin_off[k + 1];
        if (start == stop) continue;
        finish_range(pool.get() + start, pool.get() + stop);
        for (std::uint32_t p = start; p < stop; ++p) {
            const Seg& e = pool[p];
            for (std::uint32_t q = p + 1; q < stop && pool[q].x0 <= e.x1; ++q) {
                const Seg& f = pool[q];
                if (e.y0 > f.y1 || f.y0 > e.y1 || std::max(e.b0, f.b0) != k) continue;
                if (adjacent_same_ring(e, f)) continue;
                if (segs_conflict(e, f)) return false;
            }
        }
    }
    if (!tall.empty()) {
        finish_range(tall.data(), tall.data() + tall.size());
        for (std::size_t p = 0; p < tall.size(); ++p) {
            const Seg& tp = tall[p];
            for (std::size_t q = p + 1; q < tall.size() && tall[q].x0 <= tp.x1; ++q) {
                const Seg& tq = tall[q];
                if (tp.y0 > tq.y1 || tq.y0 > tp.y1 || adjacent_same_ring(tp, tq)) continue;
                if (segs_conflict(tp, tq)) return false;
            }
            const std::size_t b0 = bin_of(tp.y0), b1 = bin_of(tp.y1);
            for (std::size_t k = b0; k <= b1; ++k) {
                const Seg* begin = pool.get() + bin_off[k];
                const Seg* end = pool.get() + bin_off[k + 1];
                const Seg* it = std::upper_bound(begin, end, tp.x1,
                                                 [](std::int32_t x, const Seg& s) { return x < s.x0; });
                while (it != begin) {
                    --it;
                    if (it->max_before < tp.x0) break;
                    // Test the first common bin. The short entry can start before the tall edge.
                    if (std::max<std::size_t>(b0, it->b0) != k || it->x1 < tp.x0 ||
                        tp.y0 > it->y1 || it->y0 > tp.y1)
                        continue;
                    if (adjacent_same_ring(tp, *it)) continue;
                    if (segs_conflict(tp, *it)) return false;
                }
            }
        }
    }

    // Verify no removed bridge crosses or touches any non-bridge edge in its open interior.
    auto bridge_hits_edge = [](const Bridge& br, Point a, Point b) {
        if (std::min(a.y, b.y) > br.y || std::max(a.y, b.y) < br.y) return false;
        if (a.y == br.y && b.y == br.y) return std::max(a.x, b.x) > br.x0 && std::min(a.x, b.x) < br.x1;
        if (a.y == br.y) return a.x > br.x0 && a.x < br.x1;
        if (b.y == br.y) return b.x > br.x0 && b.x < br.x1;
        const int o1 = orient64(a, b, {br.x0, br.y});
        const int o2 = orient64(a, b, {br.x1, br.y});
        return o1 != 0 && o2 != 0 && o1 != o2;
    };
    auto bridge_hits_seg = [&](const Bridge& br, const Seg& s) {
        if (s.y0 > br.y || s.y1 < br.y || s.x1 <= br.x0 || s.x0 >= br.x1) return false;
        const Ring& rg = ring_of(s.ring_id);
        if (s.edge_idx != whole) return bridge_hits_edge(br, rg[s.edge_idx], rg[(s.edge_idx + 1) % rg.size()]);
        Point a = rg.back();
        for (Point b : rg) {
            if (bridge_hits_edge(br, a, b)) return true;
            a = b;
        }
        return false;
    };
    auto scan_bridge = [&](const Bridge& br, const Seg* begin, const Seg* end) {
        const Seg* it = std::lower_bound(begin, end, br.x1,
                                         [](const Seg& s, std::int32_t x) { return s.x0 < x; });
        while (it != begin) {
            --it;
            if (it->max_before <= br.x0) break;
            if (bridge_hits_seg(br, *it)) return true;
        }
        return false;
    };
    for (const Bridge& br : bridges) {
        const std::size_t bk = bin_of(br.y);
        if (scan_bridge(br, pool.get() + bin_off[bk], pool.get() + bin_off[bk + 1]) ||
            scan_bridge(br, tall.data(), tall.data() + tall.size()))
            return false;
    }

    // Move outline and holes into plane before building indices (plane is heap-allocated
    // via std::make_shared so internal pointers stay permanently valid).
    // Precompute per-hole min_y valley kind (pointed vs horizontal), canonical closing vertex
    // at min_y, and CSR bridge-tree children.
    const std::size_t nholes = neg.size();
    std::vector<std::uint8_t> hole_min_kind(nholes, 0);
    std::vector<std::uint32_t> hole_min_v(nholes, 0);
    std::vector<std::uint32_t> child_off(nholes + 1, 0);
    for (std::size_t h = 0; h < nholes; ++h) {
        const Ring& hr = neg[h];
        const std::size_t m = hr.size();
        const std::int32_t min_y = h_boxes[h].y0;
        bool has_point = false, has_horz = false;
        std::uint32_t min_x_v = 0, max_x_v = 0;
        std::int32_t min_x = INT32_MAX, max_x = INT32_MIN;
        for (std::size_t i = 0; i < m; ++i) {
            if (hr[i].y != min_y) continue;
            const std::size_t prev = i ? i - 1 : m - 1;
            const std::size_t next = i + 1 == m ? 0 : i + 1;
            if (hr[prev].y > min_y && hr[next].y > min_y) has_point = true;
            else has_horz = true;
            if (hr[i].x < min_x) {
                min_x = hr[i].x;
                min_x_v = static_cast<std::uint32_t>(i);
            }
            if (hr[i].x > max_x) {
                max_x = hr[i].x;
                max_x_v = static_cast<std::uint32_t>(i);
            }
        }
        if (has_point && !has_horz) {
            hole_min_kind[h] = 1;
            hole_min_v[h] = max_x_v;
        } else if (has_horz && !has_point) {
            hole_min_kind[h] = 2;
            hole_min_v[h] = min_x_v;
        }
        if (hole_bridges[h].parent >= 0) ++child_off[static_cast<std::size_t>(hole_bridges[h].parent) + 1];
    }
    for (std::size_t h = 0; h < nholes; ++h) child_off[h + 1] += child_off[h];
    std::vector<std::uint32_t> children(child_off[nholes], 0);
    {
        std::vector<std::uint32_t> cur = child_off;
        for (std::size_t h = 0; h < nholes; ++h) {
            if (hole_bridges[h].parent >= 0) {
                const auto par = static_cast<std::size_t>(hole_bridges[h].parent);
                children[cur[par]++] = static_cast<std::uint32_t>(h);
            }
        }
    }

    plane.region.outline = std::move(outline);
    plane.region.holes = std::move(neg);
    plane.o_box = o_box;
    plane.h_boxes = std::move(h_boxes);
    plane.hole_bridges = std::move(hole_bridges);
    plane.hole_min_kind = std::move(hole_min_kind);
    plane.hole_min_v = std::move(hole_min_v);
    plane.child_off = std::move(child_off);
    plane.children = std::move(children);
    plane.bridge_index.build(std::move(bridge_entries));
    plane.o_index.build(plane.region.outline, plane.o_box);
    plane.hole_index.build(plane.h_boxes, plane.o_box);

    // Every hole must lie strictly inside outline and outside every other hole.
    std::vector<std::uint32_t> cand;
    for (std::size_t j = 0; j < plane.region.holes.size(); ++j) {
        if (!plane.o_index.point_inside(plane.region.holes[j][0])) return false;
        plane.hole_index.overlapping(plane.h_boxes[j], cand);
        for (std::uint32_t m : cand) {
            if (m != j && plane.h_boxes[j].strictly_inside(plane.h_boxes[m]) &&
                point_in_ring(plane.region.holes[m], plane.region.holes[j][0]))
                return false;
        }
    }

    // Every removed bridge midpoint must lie strictly inside solid copper (inside outline, outside holes).
    for (const Bridge& br : bridges) {
        const std::int64_t mx2 = static_cast<std::int64_t>(br.x0) + br.x1;
        const std::int64_t my2 = static_cast<std::int64_t>(br.y) * 2;
        if (!plane.o_index.point_inside_2x(mx2, my2)) return false;
        Box2i mb;
        mb.include({static_cast<std::int32_t>(mx2 >> 1), br.y});
        mb.include({static_cast<std::int32_t>((mx2 + 1) >> 1), br.y});
        plane.hole_index.overlapping(mb, cand);
        for (std::uint32_t m : cand)
            if (point_in_ring_2x(plane.region.holes[m], mx2, my2)) return false;
    }
    return true;
}

struct DSU {
    std::vector<std::uint32_t> parent;
    explicit DSU(std::size_t n) : parent(n) { std::iota(parent.begin(), parent.end(), 0u); }
    std::uint32_t find(std::uint32_t x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    }
    void unite(std::uint32_t a, std::uint32_t b) {
        a = find(a);
        b = find(b);
        if (a != b) parent[a] = b;
    }
};

}  // namespace

PolySet combine(Op op, const PolySet& a, const PolySet& b) { return combine_impl(op, a, b, TreeImport::Repair); }

PolySet unite(const PolySet& a) { return combine(Op::Union, a, {}); }

PolySet positive_offset(const Ring& path) {
    // ClipperOffset::ExecuteInternal cleans each drawing before KiCad
    // combines the drawings. Keep the direction of the raw offset.
    Clipper2Lib::Path64 raw;
    raw.reserve(path.size());
    for (const Point& p : path) raw.emplace_back(p.x, p.y);
    Clipper2Lib::Clipper64 c;
    c.PreserveCollinear(false);
    c.AddSubject({raw});
    Clipper2Lib::PolyTree64 tree;
    if (!c.Execute(Clipper2Lib::ClipType::Union, Clipper2Lib::FillRule::Positive, tree))
        throw std::runtime_error("polyset: Clipper2 could not clean the offset path");
    return from_tree(tree, TreeImport::Repair);
}

static PolySet simplify_impl(PolySet input, TreeImport mode) {
    Outlines outlines(input);
    for (std::size_t i = 0; i < input.size(); ++i)
        while (split(input, i, outlines)) {}
    return combine_impl(Op::Union, input, {}, mode);
}

// Collect the scan lines before removing interior items or separating
// components. A cached plane can stand in for an empty placeholder.
static std::vector<std::int32_t> layer_scanlines(const PolySet& input, const auto& cached_plane) {
    std::size_t vertices = 0;
    for (std::size_t i = 0; i < input.size(); ++i) {
        const auto plane = cached_plane(i);
        vertices += plane ? plane->original.size() : input[i].outline.size();
        for (const Ring& h : input[i].holes) vertices += h.size();
    }
    std::vector<std::int32_t> heights(vertices);
    auto out = heights.begin();
    auto collect = [&](const Ring& r) {
        // Clipper skips closed paths with fewer than three successive
        // vertices and paths with no change of height.
        if (r.size() < 3) return;
        if (r[0] == r[1] || r[1] == r[2]) {
            const auto second = std::find_if(r.begin() + 1, r.end(), [&](Point p) { return p != r[0]; });
            if (second == r.end() || std::all_of(second, r.end(), [&](Point p) { return p == *second; })) return;
        }
        if (std::all_of(r.begin() + 1, r.end(), [&](Point p) { return p.y == r[0].y; })) return;
        out = std::transform(r.begin(), r.end(), out, [](Point p) { return p.y; });
    };
    for (std::size_t i = 0; i < input.size(); ++i) {
        const auto plane = cached_plane(i);
        collect(plane ? plane->original : input[i].outline);
        for (const Ring& h : input[i].holes) collect(h);
    }
    heights.erase(out, heights.end());
    return heights;
}

static PolySet simplify_components(PolySet input, PlaneCache* cache, const std::vector<std::size_t>& cache_ids,
                                   bool separate_islands) {
    if (input.empty()) return {};
    auto cached_plane = [&](std::size_t i) -> std::shared_ptr<const VerifiedPlane> {
        if (!cache || i >= cache_ids.size()) return {};
        const std::size_t cid = cache_ids[i];
        return cid < cache->slots.size() ? cache->slots[cid].plane : nullptr;
    };
    // Preserve exact span overflow checks for all outlines with >= 4 vertices.
    std::vector<Box2i> boxes;
    boxes.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (cached_plane(i)) {
            boxes.emplace_back();
            continue;
        }
        const Region& g = input[i];
        const Box2i b = ring_box(g.outline);
        if (g.outline.size() >= 4 &&
            (static_cast<std::int64_t>(b.x1) - b.x0 > INT32_MAX ||
             static_cast<std::int64_t>(b.y1) - b.y0 > INT32_MAX))
            throw std::overflow_error("outline too wide for KiCad segment arithmetic");
        boxes.push_back(b);
    }

    // Fast path for a single strictly-convex ring (isolated track, via, or pad).
    // Require size >= 4 so Clipper2's IsVerySmallTriangle drop on 3-vertex rings is preserved.
    if (input.size() == 1 && input[0].holes.empty() && !cached_plane(0)) {
        if (input[0].outline.size() >= 4) {
            if (const int conv = strictly_convex(input[0].outline, boxes[0]); conv != 0) {
                canonical_convex(input[0].outline, conv);
                return input;
            }
        }
        if (input[0].outline.size() < 64) return simplify_raw(std::move(input));
    }

    ScanLines scan;
    scan.heights = layer_scanlines(input, cached_plane);
    ScanLines* lines = scan.heights.empty() ? nullptr : &scan;

    // Phase A: separate verified un-fractured planes from ordinary items.
    struct Item {
        Region region;
        Box2i box;
        std::size_t source_idx = 0;
        bool absorbed = false;
    };
    std::vector<ActivePlane> planes;
    std::vector<Item> items;
    items.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        const std::size_t cid = (cache && i < cache_ids.size() && cache_ids[i] < cache->slots.size())
                                    ? cache_ids[i]
                                    : SIZE_MAX;
        if (cid != SIZE_MAX && cache->slots[cid].plane) {
            planes.push_back({cache->slots[cid].plane, {}, {}, {}, {}, i});
            continue;
        }
        Region& g = input[i];
        if (g.outline.empty() && g.holes.empty()) continue;
        if (g.holes.empty() && g.outline.size() >= 64 &&
            !(cid != SIZE_MAX && cache->slots[cid].tried)) {
            auto vp = std::make_shared<VerifiedPlane>();
            const bool ok = try_unfracture(g.outline, boxes[i], *vp);
            if (cid != SIZE_MAX) cache->slots[cid].tried = true;
            if (ok) {
                vp->original = std::move(g.outline);
                std::shared_ptr<const VerifiedPlane> cvp = std::move(vp);
                if (cid != SIZE_MAX) cache->slots[cid].plane = cvp;
                planes.push_back({std::move(cvp), {}, {}, {}, {}, i});
                continue;
            }
        }
        Box2i b = g.holes.empty() ? boxes[i] : region_box(g);
        items.push_back({std::move(g), b, i, false});
    }

    // Phase B: cull items strictly inside the solid copper of any verified plane.
    // When an interior item strictly crosses one or more horizontal fracture bridges of a plane
    // (without grazing any bridge vertex/edge or touching the outline or any hole), record the
    // broken bridges on the plane and still absorb the item: Clipper2's exact vertex rotation
    // for broken bridges is applied in O(|h|) in Phase E without sending the hole to Clipper2.
    if (!planes.empty()) {
        std::vector<std::uint32_t> cand_bridges;
        std::vector<std::uint32_t> crossed_holes;
        for (Item& it : items) {
            if (!it.region.holes.empty() || it.region.outline.size() < 3) continue;
            for (std::size_t pi = 0; pi < planes.size(); ++pi) {
                ActivePlane& ap = planes[pi];
                const VerifiedPlane& p = *ap.vp;
                if (!it.box.strictly_inside(p.o_box)) continue;
                if (p.hole_index.any_overlaps(it.box)) continue;
                if (p.o_index.touches_ring(it.region.outline, it.box)) continue;
                if (!p.o_index.point_inside(it.region.outline[0])) continue;
                p.bridge_index.overlapping_entries(it.box, cand_bridges);
                if (cand_bridges.empty()) {
                    it.absorbed = true;
                    break;
                }
                crossed_holes.clear();
                bool can_absorb = true;
                for (std::uint32_t bi : cand_bridges) {
                    const auto& br = p.bridge_index.bridges[bi];
                    const detail::BridgeRel rel = detail::classify_bridge(it.region.outline, br);
                    if (rel == detail::BridgeRel::Graze) {
                        can_absorb = false;
                        break;
                    }
                    if (rel == detail::BridgeRel::StrictCross) crossed_holes.push_back(br.hole_idx);
                }
                if (!can_absorb) continue;
                if (!crossed_holes.empty()) {
                    if (ap.bridge_broken.empty()) ap.bridge_broken.assign(p.region.holes.size(), 0);
                    const auto bi_idx = static_cast<std::uint32_t>(ap.bridge_items.size());
                    ap.bridge_items.push_back(std::move(it.region.outline));
                    for (std::uint32_t h : crossed_holes) {
                        ap.bridge_broken[h] = 1;
                        ap.bridge_item_holes.emplace_back(h, bi_idx);
                    }
                }
                it.absorbed = true;
                break;
            }
        }
        items.erase(std::remove_if(items.begin(), items.end(), [](const Item& it) { return it.absorbed; }), items.end());
    }

    // Phase C: group remaining items into bounding-box connected components.
    const std::size_t n_items = items.size();
    DSU item_dsu(n_items);
    if (n_items >= 2) {
        Box2i all_box;
        for (const Item& it : items) all_box.expand(it.box);
        if (!all_box.empty() && static_cast<std::int64_t>(all_box.y1) - all_box.y0 <= INT32_MAX) {
            const std::size_t num_bins = std::clamp<std::size_t>(n_items / 64, 16, 256);
            const std::int64_t y_span = static_cast<std::int64_t>(all_box.y1) - all_box.y0 + 1;
            auto bin_of = [&](std::int32_t y) -> std::size_t {
                return static_cast<std::size_t>((static_cast<std::int64_t>(y) - all_box.y0) *
                                                static_cast<std::int64_t>(num_bins) / y_span);
            };
            struct Entry {
                std::int32_t x0, y0, x1, y1;
                std::uint32_t idx;
                std::uint16_t b0;
            };
            std::vector<std::vector<Entry>> bins(num_bins);
            std::vector<Entry> tall;
            for (std::size_t i = 0; i < n_items; ++i) {
                const Box2i& b = items[i].box;
                if (b.empty()) continue;
                const std::size_t b0 = bin_of(b.y0), b1 = bin_of(b.y1);
                const Entry e{b.x0, b.y0, b.x1, b.y1, static_cast<std::uint32_t>(i), static_cast<std::uint16_t>(b0)};
                if (b1 - b0 > 8) tall.push_back(e);
                else
                    for (std::size_t k = b0; k <= b1; ++k) bins[k].push_back(e);
            }
            auto by_x0 = [](const Entry& a, const Entry& b) { return a.x0 < b.x0; };
            for (std::size_t k = 0; k < num_bins; ++k) {
                auto& list = bins[k];
                if (list.size() < 2) continue;
                std::sort(list.begin(), list.end(), by_x0);
                for (std::size_t p = 0; p < list.size(); ++p) {
                    const Entry& e = list[p];
                    const Box2i& be = items[e.idx].box;
                    const std::uint32_t re = item_dsu.find(e.idx);
                    for (std::size_t q = p + 1; q < list.size() && list[q].x0 <= e.x1; ++q) {
                        const Entry& f = list[q];
                        if (e.y0 > f.y1 || f.y0 > e.y1 || std::max(e.b0, f.b0) != k) continue;
                        const std::uint32_t rf = item_dsu.find(f.idx);
                        if (re == rf) continue;
                        const Box2i& bf = items[f.idx].box;
                        if (be.u0 <= bf.u1 && bf.u0 <= be.u1 && be.v0 <= bf.v1 && bf.v0 <= be.v1)
                            item_dsu.parent[rf] = re;
                    }
                }
            }
            if (!tall.empty()) {
                struct AllEntry {
                    std::int32_t x0, y0, x1, y1, max_before;
                    std::uint32_t idx;
                };
                std::vector<AllEntry> all;
                all.reserve(n_items);
                for (std::size_t i = 0; i < n_items; ++i) {
                    const Box2i& b = items[i].box;
                    if (!b.empty()) all.push_back({b.x0, b.y0, b.x1, b.y1, 0, static_cast<std::uint32_t>(i)});
                }
                std::sort(all.begin(), all.end(),
                          [](const AllEntry& a, const AllEntry& b) { return a.x0 < b.x0; });
                std::int32_t best = INT32_MIN;
                for (AllEntry& a : all) {
                    best = std::max(best, a.x1);
                    a.max_before = best;
                }
                for (const Entry& e : tall) {
                    const Box2i& be = items[e.idx].box;
                    const std::uint32_t re = item_dsu.find(e.idx);
                    auto it = std::upper_bound(all.begin(), all.end(), e.x1,
                                               [](std::int32_t x, const AllEntry& a) { return x < a.x0; });
                    while (it != all.begin()) {
                        --it;
                        if (it->max_before < e.x0) break;
                        if (it->x1 < e.x0 || e.y0 > it->y1 || it->y0 > e.y1) continue;
                        const std::uint32_t rf = item_dsu.find(it->idx);
                        if (re == rf) continue;
                        const Box2i& bf = items[it->idx].box;
                        if (be.u0 <= bf.u1 && bf.u0 <= be.u1 && be.v0 <= bf.v1 && bf.v0 <= be.v1)
                            item_dsu.parent[rf] = re;
                    }
                }
            }
        } else {
            for (std::size_t i = 0; i < n_items; ++i)
                for (std::size_t j = i + 1; j < n_items; ++j)
                    if (items[i].box.overlaps(items[j].box))
                        item_dsu.unite(static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j));
        }
    }

    // Keep the members of all components in one array. Count by root,
    // then fill each span in input order. Most components have one item.
    struct ItemComp {
        std::span<const std::uint32_t> members;
        Box2i box;
        std::size_t min_src;
    };
    std::vector<ItemComp> comps;
    std::vector<std::uint32_t> members_by_root(n_items);
    {
        struct Group {
            std::size_t count = 0, index = SIZE_MAX, next = 0;
        };
        std::vector<Group> groups(n_items);
        for (std::size_t i = 0; i < n_items; ++i) {
            const auto root = item_dsu.find(static_cast<std::uint32_t>(i));
            item_dsu.parent[i] = root;
            ++groups[root].count;
        }
        comps.reserve(n_items);
        std::size_t start = 0;
        for (std::size_t i = 0; i < n_items; ++i) {
            auto& group = groups[item_dsu.parent[i]];
            if (group.index == SIZE_MAX) {
                group.index = comps.size();
                group.next = start;
                comps.push_back({{members_by_root.data() + start, group.count}, items[i].box, items[i].source_idx});
                start += group.count;
            } else {
                comps[group.index].box.expand(items[i].box);
            }
            members_by_root[group.next++] = static_cast<std::uint32_t>(i);
        }
    }

    // Phase D: connect verified planes with each other and with interacting item components.
    const std::size_t n_planes = planes.size();
    const std::size_t n_comps = comps.size();
    DSU super_dsu(n_planes + n_comps);
    if (n_planes > 0) {
        std::vector<std::uint32_t> cand_holes;
        for (std::size_t a = 0; a < n_planes; ++a) {
            const VerifiedPlane& pa = *planes[a].vp;
            for (std::size_t b = a + 1; b < n_planes; ++b) {
                const VerifiedPlane& pb = *planes[b].vp;
                if (!pa.o_box.overlaps(pb.o_box)) continue;
                Box2i combined = pa.o_box;
                combined.expand(pb.o_box);
                if (within_safe_span(combined) && !pa.o_index.touches_ring(pb.region.outline, pb.o_box)) {
                    // Separate islands still contribute all their scan lines.
                    // A track that spans the gap joins the groups below.
                    if (pa.o_index.point_inside(pb.region.outline.front())) {
                        if (separate_islands && planes[a].inside_hole(pb.region.outline, pb.o_box, cand_holes)) continue;
                    } else {
                        if (!pb.o_index.point_inside(pa.region.outline.front())) continue;
                        if (separate_islands && planes[b].inside_hole(pa.region.outline, pa.o_box, cand_holes)) continue;
                    }
                }
                super_dsu.unite(static_cast<std::uint32_t>(a), static_cast<std::uint32_t>(b));
            }
        }
        for (std::size_t ci = 0; ci < n_comps; ++ci) {
            const ItemComp& c = comps[ci];
            for (std::size_t pi = 0; pi < n_planes; ++pi) {
                if (super_dsu.find(static_cast<std::uint32_t>(pi)) ==
                    super_dsu.find(static_cast<std::uint32_t>(n_planes + ci)))
                    continue;
                ActivePlane& ap = planes[pi];
                const VerifiedPlane& p = *ap.vp;
                if (!c.box.overlaps(p.o_box)) continue;
                bool touches_plane = false;
                for (std::uint32_t idx : c.members) {
                    const Item& it = items[idx];
                    if (!it.box.overlaps(p.o_box)) continue;
                    Box2i combined = p.o_box;
                    combined.expand(it.box);
                    if (!it.region.holes.empty() || it.region.outline.size() < 3 || !within_safe_span(combined)) {
                        touches_plane = true;
                        break;
                    }
                    if (p.o_index.touches_ring(it.region.outline, it.box)) {
                        touches_plane = true;
                        break;
                    }
                    if (!p.o_index.point_inside(it.region.outline[0])) {
                        // Strictly outside p.O unless it encloses p.O.
                        if (it.box.contains_pt(p.region.outline[0]) &&
                            point_in_ring(it.region.outline, p.region.outline[0])) {
                            touches_plane = true;
                            break;
                        }
                        continue;
                    }
                    if (ap.inside_hole(it.region.outline, it.box, cand_holes)) continue;
                    touches_plane = true;
                    break;
                }
                if (touches_plane) {
                    super_dsu.unite(static_cast<std::uint32_t>(pi), static_cast<std::uint32_t>(n_planes + ci));
                }
            }
        }
    }

    // Only a plane can join two item components. Give each plane group
    // one slot at its first source index. Store independent components
    // directly in the same table to keep the original order without a sort.
    struct SuperComp {
        std::vector<std::size_t> plane_ids;
        std::vector<std::size_t> comp_ids;
        std::size_t min_src = SIZE_MAX;
    };
    std::vector<SuperComp> supers;
    std::vector<std::size_t> order(input.size(), SIZE_MAX);
    {
        std::vector<std::size_t> group(n_planes + n_comps, SIZE_MAX);
        for (std::size_t pi = 0; pi < n_planes; ++pi) {
            auto& id = group[super_dsu.find(static_cast<std::uint32_t>(pi))];
            if (id == SIZE_MAX) {
                id = supers.size();
                supers.emplace_back();
                supers.back().min_src = planes[pi].source_idx;
            }
            supers[id].plane_ids.push_back(pi);
        }
        for (std::size_t ci = 0; ci < n_comps; ++ci) {
            const auto id = group[super_dsu.find(static_cast<std::uint32_t>(n_planes + ci))];
            if (id == SIZE_MAX) {
                order[comps[ci].min_src] = ci;
            } else {
                supers[id].comp_ids.push_back(ci);
                supers[id].min_src = std::min(supers[id].min_src, comps[ci].min_src);
            }
        }
        for (std::size_t id = 0; id < supers.size(); ++id)
            order[supers[id].min_src] = n_comps + id;
    }

    // Helper: emit a VerifiedPlane's outline with the selected holes spliced along their exact
    // original horizontal bridges.
    auto emit_spliced_outline = [](const VerifiedPlane& p, const std::vector<std::uint8_t>& include_hole) -> Ring {
        const std::size_t nh = p.region.holes.size();
        std::unordered_map<std::uint64_t, std::size_t> child_at;
        std::size_t out_pts = p.region.outline.size();
        for (std::size_t h = 0; h < nh; ++h) {
            if (!include_hole[h]) continue;
            const auto& bl = p.hole_bridges[h];
            const std::uint64_t key =
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(bl.parent + 1)) << 32) | bl.left_v;
            child_at.emplace(key, h);
            out_pts += p.region.holes[h].size() + 2;
        }
        Ring spliced;
        spliced.reserve(out_pts);
        auto emit_ring = [&](auto& self, std::int32_t node, std::uint32_t start_v) -> void {
            const Ring& rg = node < 0 ? p.region.outline : p.region.holes[static_cast<std::size_t>(node)];
            const std::size_t m = rg.size();
            const std::uint64_t node_hi =
                static_cast<std::uint64_t>(static_cast<std::uint32_t>(node + 1)) << 32;
            for (std::size_t step = 0; step < m; ++step) {
                const std::uint32_t v = static_cast<std::uint32_t>((start_v + step) % m);
                spliced.push_back(rg[v]);
                if (auto it = child_at.find(node_hi | v); it != child_at.end()) {
                    const std::size_t ch = it->second;
                    const std::uint32_t rv = p.hole_bridges[ch].right_v;
                    self(self, static_cast<std::int32_t>(ch), rv);
                    spliced.push_back(p.region.holes[ch][rv]);
                    spliced.push_back(rg[v]);
                }
            }
        };
        emit_ring(emit_ring, -1, 0);
        return spliced;
    };

    // Helper: compute exact Clipper2 2.0.1 rotation shift for an untouched hole `root` whose
    // incoming bridge was broken by a crossing item. Matches DoTopOfScanbeam + ProcessHorzJoins:
    // the globally lowest min_y across `root`'s unbroken subtree wins; at equal min_y, pointed
    // valleys pick max_x (processed left-to-right), horizontal bottom edges pick min_x (processed
    // right-to-left). Returns false (fail closed) on mixed pointed+horizontal min_y, a touched
    // descendant, or an exact same-y/x ambiguity.
    auto broken_hole_shift = [](const VerifiedPlane& p, std::size_t root,
                                const std::vector<std::uint8_t>& bridge_broken,
                                const std::vector<std::uint8_t>* touched,
                                std::size_t& out_shift) -> bool {
        // Also fail closed if root has an unbroken child bridge at root's max_y (local-min edge case).
        const std::int32_t root_ymax = p.h_boxes[root].y1;
        std::int32_t best_y = p.h_boxes[root].y0;
        std::uint8_t best_kind = p.hole_min_kind[root];
        std::int32_t best_x = p.region.holes[root][p.hole_min_v[root]].x;
        std::int32_t best_owner = -1;  // -1 = root itself, >= 0 = direct child of root
        bool ambig = (best_kind == 0);
        std::vector<std::pair<std::uint32_t, std::int32_t>> stack;
        for (std::uint32_t k = p.child_off[root]; k < p.child_off[root + 1]; ++k) {
            const std::uint32_t c = p.children[k];
            if (!bridge_broken.empty() && bridge_broken[c]) continue;
            if (p.region.holes[c][p.hole_bridges[c].right_v].y >= root_ymax) return false;
            stack.emplace_back(c, static_cast<std::int32_t>(c));
        }
        while (!stack.empty()) {
            const auto [u, owner] = stack.back();
            stack.pop_back();
            if (touched && (*touched)[u]) return false;
            const std::int32_t uy = p.h_boxes[u].y0;
            if (uy < best_y) {
                best_y = uy;
                best_kind = p.hole_min_kind[u];
                best_x = p.region.holes[u][p.hole_min_v[u]].x;
                best_owner = owner;
                ambig = (best_kind == 0);
            } else if (uy == best_y) {
                const std::uint8_t uk = p.hole_min_kind[u];
                if (uk == 0 || uk != best_kind) {
                    ambig = true;
                } else {
                    const std::int32_t ux = p.region.holes[u][p.hole_min_v[u]].x;
                    if (ux == best_x) {
                        ambig = true;
                    } else if ((uk == 1 && ux > best_x) || (uk == 2 && ux < best_x)) {
                        best_x = ux;
                        best_owner = owner;
                    }
                }
            }
            for (std::uint32_t k = p.child_off[u]; k < p.child_off[u + 1]; ++k) {
                const std::uint32_t c = p.children[k];
                if (!bridge_broken.empty() && bridge_broken[c]) continue;
                stack.emplace_back(c, owner);
            }
        }
        if (ambig) return false;
        const std::uint32_t close_v =
            best_owner < 0 ? p.hole_min_v[root] : p.hole_bridges[static_cast<std::size_t>(best_owner)].left_v;
        out_shift = (static_cast<std::size_t>(close_v) + 1) % p.region.holes[root].size();
        return true;
    };

    // A layer with many tracks needs most of the scan lines. Use
    // the sparse index only if the verified planes supply most vertices.
    if (scan.heights.size() >= 4096) {
        std::size_t plane_vertices = 0;
        for (const auto& plane : planes) plane_vertices += plane.vp->original.size();
        scan.sparse = plane_vertices > scan.heights.size() / 2;
    }

    // Phase E: simplify each independent super-component.
    PolySet result;
    std::vector<std::uint32_t> cand_holes;
    std::vector<std::uint32_t> cand_bridges;
    result.reserve(n_comps + supers.size());
    for (const auto id : order) {
        if (id == SIZE_MAX) continue;
        if (id < n_comps) {
            const std::size_t ci = id;
            const auto& members = comps[ci].members;
            if (members.size() == 1) {
                Item& it = items[members[0]];
                if (it.region.holes.empty() && it.region.outline.size() >= 4) {
                    if (const int conv = strictly_convex(it.region.outline, it.box); conv != 0) {
                        canonical_convex(it.region.outline, conv);
                        result.push_back(std::move(it.region));
                        continue;
                    }
                }
            }
            PolySet sub;
            sub.reserve(members.size());
            for (std::uint32_t idx : members) sub.push_back(std::move(items[idx].region));
            const bool complete = planes.empty() && comps.size() == 1;
            for (Region& g : simplify_raw(std::move(sub), 0, lines, complete)) result.push_back(std::move(g));
            continue;
        }
        const auto& sc = supers[id - n_comps];
        if (sc.plane_ids.size() == 1 && sc.comp_ids.empty()) {
            // Verified plane with no surviving touching items (possibly with Phase B broken bridges).
            const ActivePlane& ap = planes[sc.plane_ids[0]];
            const VerifiedPlane& p = *ap.vp;
            if (ap.bridge_broken.empty()) {
                PolySet out_only = combine_impl(Op::Union, {{p.region.outline, {}}}, {}, TreeImport::Repair, lines);
                if (out_only.size() == 1 && out_only[0].holes.empty()) {
                    out_only[0].holes = p.region.holes;
                    result.push_back(std::move(out_only[0]));
                } else {
                    for (Region& g : simplify_raw({{p.original, {}}}, /*skip_split_prefix=*/1, lines))
                        result.push_back(std::move(g));
                }
                continue;
            }
            std::vector<std::pair<std::size_t, std::size_t>> shifts;
            bool all_ok = true;
            for (std::size_t h = 0; h < p.region.holes.size(); ++h) {
                if (!ap.bridge_broken[h]) continue;
                std::size_t sh = 0;
                if (!broken_hole_shift(p, h, ap.bridge_broken, nullptr, sh)) {
                    all_ok = false;
                    break;
                }
                if (sh != 0) shifts.emplace_back(h, sh);
            }
            if (all_ok) {
                PolySet out_only = combine_impl(Op::Union, {{p.region.outline, {}}}, {}, TreeImport::Repair, lines);
                if (out_only.size() == 1 && out_only[0].holes.empty()) {
                    out_only[0].holes = p.region.holes;
                    for (const auto& [h, sh] : shifts) {
                        Ring& hr = out_only[0].holes[h];
                        std::rotate(hr.begin(), hr.begin() + static_cast<std::ptrdiff_t>(sh), hr.end());
                    }
                    result.push_back(std::move(out_only[0]));
                    continue;
                }
            }
            // Fall through into the single-plane selective-splice path below.
        }
        if (sc.plane_ids.size() == 1) {
            // Single verified plane with touching items (or fail-closed broken bridges):
            // bypass untouched holes around Clipper2.
            const ActivePlane& ap = planes[sc.plane_ids[0]];
            const VerifiedPlane& p = *ap.vp;
            const std::size_t nh = p.region.holes.size();
            std::vector<std::uint8_t> broken = ap.bridge_broken;
            auto is_broken = [&](std::size_t h) { return !broken.empty() && broken[h] != 0; };
            std::vector<std::uint8_t> hole_touched(nh, 0);
            std::vector<std::uint32_t> down_queue;
            std::size_t n_attached = 0;
            for (std::size_t ci : sc.comp_ids) {
                n_attached += comps[ci].members.size();
                for (std::uint32_t idx : comps[ci].members) {
                    const Item& it = items[idx];
                    p.hole_index.overlapping(it.box, cand_holes);
                    for (std::uint32_t h : cand_holes) {
                        if (!hole_touched[h]) {
                            hole_touched[h] = 1;
                            down_queue.push_back(h);
                        }
                    }
                    p.bridge_index.overlapping_entries(it.box, cand_bridges);
                    if (!cand_bridges.empty()) {
                        Box2i comb = p.o_box;
                        comb.expand(it.box);
                        const bool simple_ok = it.region.holes.empty() && it.region.outline.size() >= 3 &&
                                               within_safe_span(comb);
                        for (std::uint32_t bi : cand_bridges) {
                            const auto& br = p.bridge_index.bridges[bi];
                            const std::uint32_t h = br.hole_idx;
                            // Always classify bridges regardless of hole_touched[h] so the touched
                            // and broken sets are strictly invariant under input item order.
                            if (simple_ok &&
                                !it.box.contains_pt({br.x0, br.y}) && !it.box.contains_pt({br.x1, br.y})) {
                                const detail::BridgeRel rel = detail::classify_bridge(it.region.outline, br);
                                if (rel == detail::BridgeRel::Disjoint) continue;
                                if (rel == detail::BridgeRel::StrictCross) {
                                    if (broken.empty()) broken.assign(nh, 0);
                                    broken[h] = 1;
                                    continue;
                                }
                            }
                            if (!hole_touched[h]) {
                                hole_touched[h] = 1;
                                down_queue.push_back(h);
                            }
                        }
                    }
                }
            }
            // Bridge-tree closure (permutation-invariant, full spliced tree for touched holes):
            // 1. Propagate downward across ALL child bridges from every directly touched hole
            //    and from every touched broken-bridge root (keeping child bridge stubs attached
            //    to modified/split holes and keeping sweep closing vertices exact in Clipper2).
            // 2. Propagate upward all the way to outline (-1) without detaching broken roots, so
            //    every touched hole keeps its complete original horizontal bridge tree into Clipper2.
            auto flush_closure = [&]() {
                while (!down_queue.empty()) {
                    const std::uint32_t u = down_queue.back();
                    down_queue.pop_back();
                    for (std::uint32_t k = p.child_off[u]; k < p.child_off[u + 1]; ++k) {
                        const std::uint32_t c = p.children[k];
                        if (!hole_touched[c]) {
                            hole_touched[c] = 1;
                            down_queue.push_back(c);
                        }
                    }
                    std::int32_t par = p.hole_bridges[u].parent;
                    while (par >= 0) {
                        const auto pu = static_cast<std::size_t>(par);
                        if (hole_touched[pu]) break;
                        hole_touched[pu] = 1;
                        if (is_broken(pu)) down_queue.push_back(static_cast<std::uint32_t>(pu));
                        par = p.hole_bridges[pu].parent;
                    }
                }
            };
            flush_closure();

            // Check any untouched broken-bridge holes; compute exact O(|h|) shifts, or pull
            // fail-closed broken components into hole_touched before building `sub`.
            std::vector<std::pair<std::size_t, std::size_t>> untouched_shifts;
            if (!broken.empty()) {
                for (;;) {
                    untouched_shifts.clear();
                    for (std::size_t h = 0; h < nh; ++h) {
                        if (hole_touched[h] || !broken[h]) continue;
                        std::size_t sh = 0;
                        if (!broken_hole_shift(p, h, broken, &hole_touched, sh)) {
                            hole_touched[h] = 1;
                            down_queue.push_back(static_cast<std::uint32_t>(h));
                        } else if (sh != 0) {
                            untouched_shifts.emplace_back(h, sh);
                        }
                    }
                    if (down_queue.empty()) break;
                    flush_closure();
                }
            }

            std::vector<std::size_t> untouched;
            bool any_touched = false;
            for (std::size_t h = 0; h < nh; ++h) {
                if (hole_touched[h]) any_touched = true;
                else untouched.push_back(h);
            }
            PolySet sub;
            sub.reserve(1 + n_attached);
            if (!any_touched) {
                sub.push_back({p.region.outline, {}});
            } else {
                sub.push_back({emit_spliced_outline(p, hole_touched), {}});
            }
            for (std::size_t ci : sc.comp_ids)
                for (std::uint32_t idx : comps[ci].members) sub.push_back(items[idx].region);
            // Include any absorbed Phase B bridge-crossing items whose crossed hole is in sub.
            if (!ap.bridge_item_holes.empty() && any_touched) {
                std::vector<std::uint8_t> bi_added(ap.bridge_items.size(), 0);
                for (const auto& [h, bi] : ap.bridge_item_holes) {
                    if (hole_touched[h] && !bi_added[bi]) {
                        bi_added[bi] = 1;
                        sub.push_back({ap.bridge_items[bi], {}});
                    }
                }
            }

            // sub[0] is a verified plane outline (with pairwise-disjoint spliced bridges), which
            // has no exterior collinear waists, so split() on index 0 is guaranteed to be a no-op.
            PolySet sub_res = simplify_raw(std::move(sub), /*skip_split_prefix=*/1, lines);
            bool attached_ok = true;
            if (!untouched.empty()) {
                std::unordered_map<std::size_t, std::size_t> shift_map;
                for (const auto& [h, sh] : untouched_shifts) shift_map.emplace(h, sh);
                auto attach_hole = [&](Region& dst, std::size_t h) {
                    dst.holes.push_back(p.region.holes[h]);
                    if (!shift_map.empty()) {
                        if (auto it = shift_map.find(h); it != shift_map.end()) {
                            Ring& hr = dst.holes.back();
                            std::rotate(hr.begin(), hr.begin() + static_cast<std::ptrdiff_t>(it->second), hr.end());
                        }
                    }
                };
                if (sub_res.size() == 1) {
                    sub_res[0].holes.reserve(sub_res[0].holes.size() + untouched.size());
                    for (std::size_t h : untouched) attach_hole(sub_res[0], h);
                } else {
                    std::vector<Box2i> out_boxes;
                    out_boxes.reserve(sub_res.size());
                    std::vector<std::optional<RingIndex>> out_indices(sub_res.size());
                    for (const Region& g : sub_res) out_boxes.push_back(ring_box(g.outline));
                    for (std::size_t h : untouched) {
                        std::size_t owner = sub_res.size();
                        const Point hp = p.region.holes[h][0];
                        for (std::size_t k = 0; k < sub_res.size(); ++k) {
                            if (!p.h_boxes[h].strictly_inside(out_boxes[k]) || !within_safe_span(out_boxes[k])) continue;
                            bool inside_k = false;
                            if (sub_res[k].outline.size() <= 48) {
                                inside_k = point_in_ring(sub_res[k].outline, hp);
                            } else {
                                if (!out_indices[k]) {
                                    out_indices[k].emplace();
                                    out_indices[k]->build(sub_res[k].outline, out_boxes[k]);
                                }
                                inside_k = out_indices[k]->point_inside(hp);
                            }
                            if (inside_k) {
                                if (owner < sub_res.size()) {
                                    attached_ok = false;
                                    break;
                                }
                                owner = k;
                            }
                        }
                        if (!attached_ok || owner == sub_res.size()) {
                            attached_ok = false;
                            break;
                        }
                        attach_hole(sub_res[owner], h);
                    }
                }
            }
            if (attached_ok) {
                for (Region& g : sub_res) result.push_back(std::move(g));
                continue;
            }
            // Fallback with full original ring + any absorbed Phase B bridge-crossing items.
            PolySet full;
            full.reserve(1 + n_attached + ap.bridge_items.size());
            full.push_back({p.original, {}});
            for (const Ring& br_it : ap.bridge_items) full.push_back({br_it, {}});
            for (std::size_t ci : sc.comp_ids)
                for (std::uint32_t idx : comps[ci].members) full.push_back(std::move(items[idx].region));
            for (Region& g : simplify_raw(std::move(full), /*skip_split_prefix=*/1, lines)) result.push_back(std::move(g));
            continue;
        }
        // Multiple merged planes: combine via simplify_raw using original rings + bridge items.
        // Place all verified plane original rings first so split() skips them (verified waist-free).
        PolySet full;
        for (std::size_t pi : sc.plane_ids) full.push_back({planes[pi].vp->original, {}});
        const std::size_t n_verified = full.size();
        for (std::size_t pi : sc.plane_ids)
            for (const Ring& br_it : planes[pi].bridge_items) full.push_back({br_it, {}});
        for (std::size_t ci : sc.comp_ids)
            for (std::uint32_t idx : comps[ci].members) full.push_back(std::move(items[idx].region));
        for (Region& g : simplify_raw(std::move(full), /*skip_split_prefix=*/n_verified, lines))
            result.push_back(std::move(g));
    }
    return result;
}

PolySet simplify_cached(PolySet input, PlaneCache* cache, const std::vector<std::size_t>& cache_ids) {
    return simplify_components(std::move(input), cache, cache_ids, true);
}

PolySet simplify(PolySet input) {
    // A distant contour can add a scan line between two nearly coincident
    // edges. Clipper rounds their positions there and can add a vertex.
    // Keep the whole set together for callers that need KiCad's vertices.
    if (input.size() == 1 && input.front().outline.size() < 64)
        return simplify_cached(std::move(input), nullptr, {});
    return simplify_impl(std::move(input), TreeImport::Repair);
}

// DRC_TEST_PROVIDER_SLIVER_CHECKER::Run, KiCad 10.0.9. Test only the outer
// contours of the layer union. These limits come from ADVANCED_CFG.
std::vector<Sliver> slivers(const PolySet& copper) {
    std::vector<Sliver> found;
    const double limit = 2 * std::cos(sliver_angle * (std::numbers::pi / 180));
    const double cos2_floor = (limit * limit) * 0.25 - 1e-6;
    const auto near = [](P v) { return std::abs(v.x) < 800 && std::abs(v.y) < 800; };
    const auto edge = [](Point a, Point b) {
        const P v = delta(a, b);
        if (std::abs(v.x) > INT32_MAX || std::abs(v.y) > INT32_MAX)
            throw std::overflow_error("sliver edge outside the KiCad range");
        return v;
    };
    const auto turn = [&](Point a, Point b, Point c) {
        const P u = edge(a, b), v = edge(b, c);
        return u.y * v.x - u.x * v.y;
    };
    for (const Region& region : copper) {
        const Ring& r = region.outline;
        const auto n = r.size();
        if (n <= 5) continue;
        const Point* const pts = r.data();
        // The chord must go into the polygon at its first end.
        const auto inside = [&](std::size_t i, Point b) {
            const Point p = pts[i ? i - 1 : n - 1], a = pts[i], q = pts[i + 1 == n ? 0 : i + 1];
            if (turn(p, a, q) < 0) return turn(a, b, q) >= 0 && turn(a, p, b) >= 0;
            return turn(a, b, p) < 0 || turn(a, q, b) < 0;
        };
        for (std::size_t i = 0, step = 1; i < n; i += step) {
            const auto prior = i ? i - 1 : n - 1;
            const Point p_prior = pts[prior];
            Point tip = pts[i];
            step = 1;
            P u = edge(tip, p_prior);
            while (near(u) && step < n) {
                const std::size_t idx = i + step++;
                tip = pts[idx < n ? idx : idx - n];
                u = edge(tip, p_prior);
            }
            if (step >= n) break;
            // Both searches start at i, even if the first one moved the tip.
            Point after = pts[i + 1 == n ? 0 : i + 1];
            P v = edge(tip, after);
            for (std::size_t j = 2; near(v) && j < n; ++j) {
                const std::size_t idx = i + j;
                after = pts[idx < n ? idx : idx - n];
                v = edge(tip, after);
            }
            const std::int64_t dot_uv = u.x * v.x + u.y * v.y;
            if (dot_uv <= 0) continue;
            const double a = static_cast<double>(squared(u)), b = static_cast<double>(squared(v));
            const double d = static_cast<double>(dot_uv);
            if (d * d <= cos2_floor * a * b) continue;
            if (!inside(prior, after)) continue;
            const double width2 = static_cast<double>(squared(edge(p_prior, after)));
            const double twice_cos = std::abs((width2 - a - b) / (std::sqrt(a) * std::sqrt(b)));
            if (twice_cos > limit && 2 - twice_cos > std::numeric_limits<float>::epsilon() && width2 > 80000.0 * 80000)
                found.push_back({tip, std::acos(twice_cos / 2) * (180 / std::numbers::pi)});
        }
    }
    return found;
}

// KiCad 10.0.9 fractureSingleCacheFriendly. Bridge holes from left to right.
// Search in insertion order. At a tie the first edge determines the new contour.
std::vector<Ring> fracture_cached(PolySet input, PlaneCache* cache, const std::vector<std::size_t>& cache_ids) {
    struct Edge {
        Point a, b;
        std::size_t next;
    };
    struct Hole {
        const Ring* ring;
        std::size_t start;
        Point low;
    };
    std::vector<Ring> result;
    // A separate union can change hole order. Fracture uses that order for cuts.
    for (Region& region : simplify_components(std::move(input), cache, cache_ids, false)) {
        if (region.holes.empty()) {
            result.push_back(std::move(region.outline));
            continue;
        }
        std::vector<Hole> holes;
        for (const Ring& h : region.holes) {
            Hole info{&h, 0, h.front()};
            for (std::size_t j = 1; j < h.size(); ++j) {
                if (h[j].x < info.low.x) {
                    info.start = j;
                    info.low.x = h[j].x;
                }
                info.low.y = std::min(info.low.y, h[j].y);
            }
            holes.push_back(info);
        }
        std::sort(holes.begin(), holes.end(), [](const Hole& a, const Hole& b) { return a.low < b.low; });
        std::vector<Edge> edges;
        auto capacity = region.outline.size();
        for (const auto& h : holes) capacity += h.ring->size() + 3;
        edges.reserve(capacity);
        auto append = [&](const Ring& r) {
            const auto base = edges.size();
            const std::size_t m = r.size();
            for (std::size_t i = 0; i < m; ++i) {
                const auto next = i + 1 == m ? std::size_t{0} : i + 1;
                edges.push_back({r[i], r[next], base + next});
            }
        };
        append(region.outline);
        // Index edges by height. Splitting an edge can only shorten it,
        // so its old buckets remain a superset. Preserve insertion order.
        std::int32_t low = region.outline.front().y, high = low;
        for (auto p : region.outline) {
            low = std::min(low, p.y);
            high = std::max(high, p.y);
        }
        struct BinEdge {
            std::int32_t max_x;
            std::uint32_t idx;
        };
        const auto count = std::min<std::size_t>(holes.size(), 2048);
        const std::uint64_t y_span = static_cast<std::uint64_t>(std::int64_t{high} - low + 1);
        const std::uint64_t y_scale = ((static_cast<std::uint64_t>(count) << 32) - 1) / y_span;
        std::vector<std::vector<BinEdge>> bins(count);
        auto bin = [&](std::int32_t y) {
            const auto dy = static_cast<std::uint64_t>(std::int64_t{std::clamp(y, low, high)} - low);
            return static_cast<std::size_t>((dy * y_scale) >> 32);
        };
        std::size_t indexed = 0;
        for (const Hole& h : holes) {
            for (; indexed < edges.size(); ++indexed) {
                const Edge& e = edges[indexed];
                const BinEdge be{std::max(e.a.x, e.b.x), static_cast<std::uint32_t>(indexed)};
                const auto last = bin(std::max(e.a.y, e.b.y));
                for (auto k = bin(std::min(e.a.y, e.b.y)); k <= last; ++k) bins[k].push_back(be);
            }
            const Point p = (*h.ring)[h.start];
            std::size_t hit = edges.size();
            Point split_at{INT32_MIN, p.y};
            // Holes are added left-to-right, so scanning the bin in reverse finds a near edge first
            // and prunes older edges by their monotone upper bound max_x. Preserve exact first-edge ties.
            const auto& bvec = bins[bin(p.y)];
            for (std::size_t bi = bvec.size(); bi-- > 0;) {
                const BinEdge be = bvec[bi];
                if (hit != edges.size() && be.max_x < split_at.x) continue;
                const std::size_t i = be.idx;
                const auto& [a, b, next] = edges[i];
                if (p.y < std::min(a.y, b.y) || p.y > std::max(a.y, b.y)) continue;
                if (std::min(a.x, b.x) > p.x) continue;
                if (hit != edges.size() && std::max(a.x, b.x) < split_at.x) continue;
                const P d = delta(a, b);
                const auto x = d.y ? a.x + rescale(d.x, std::int64_t{p.y} - a.y, d.y) : std::max(a.x, b.x);
                if (x <= p.x && (hit == edges.size() || x > split_at.x || (x == split_at.x && i < hit))) {
                    hit = i;
                    split_at.x = static_cast<std::int32_t>(x);
                }
            }
            if (hit == edges.size()) throw std::runtime_error("cannot join a hole to the copper outline");
            const auto first = edges.size() + h.start;
            append(*h.ring);
            const auto bridge = edges.size();
            edges[h.start ? first - 1 : bridge - 1].next = bridge + 1;
            edges.push_back({split_at, p, first});
            edges.push_back({p, split_at, bridge + 2});
            edges.push_back({split_at, edges[hit].b, edges[hit].next});
            edges[hit].b = split_at;
            edges[hit].next = bridge;
        }
        Ring& out = result.emplace_back();
        out.reserve(edges.size());
        std::size_t i = 0;
        do {
            if (out.empty() || out.back() != edges[i].a) out.push_back(edges[i].a);
            i = edges[i].next;
        } while (i);
    }
    return result;
}

std::vector<Ring> fracture(PolySet input) { return fracture_cached(std::move(input), nullptr, {}); }

static PolySet offset_impl(const PolySet& input, std::int32_t distance, Join join, std::int32_t max_error,
                           bool simplify_output, TreeImport mode) {
    using namespace Clipper2Lib;
    // KiCad takes abs(int) and Clipper2 converts the magnitude to int for a single point.
    if (distance == INT32_MIN) throw std::overflow_error("offset magnitude outside the KiCad range");
    ClipperOffset engine;
    const JoinType type = join == Join::Round ? JoinType::Round : join == Join::Square ? JoinType::Square : JoinType::Miter;
    engine.MiterLimit(join == Join::AllowAcute ? 10 : 2);
    // SHAPE_POLY_SET::inflate2 adds each outline and its holes as a separate group.
    for (const Region& g : input) {
        Paths64 paths;
        add_path(g.outline, true, paths);
        for (const Ring& h : g.holes) add_path(h, false, paths);
        engine.AddPaths(paths, type, EndType::Polygon);
    }

    // GetArcToSegmentCount for a full circle. Use at least eight segments.
    const double radius = std::abs(static_cast<double>(distance));
    const int segments = curve::segments(static_cast<int>(radius), max_error);
    engine.ArcTolerance(radius * (1 - std::cos(std::numbers::pi / segments)));
    PolyTree64 tree;
    if (simplify_output) {
        // SHAPE_POLY_SET::inflate2 calls SimplifyPaths but discards its
        // return value. The positive union consumes the original paths.
        Paths64 paths;
        engine.Execute(distance, paths);
        Clipper64 c;
        c.PreserveCollinear(false);
        c.AddSubject(paths);
        if (!c.Execute(ClipType::Union, FillRule::Positive, tree))
            throw std::runtime_error("polyset: Clipper2 could not unite the offset paths");
    } else {
        engine.Execute(distance, tree);
    }
    if (engine.ErrorCode()) throw std::runtime_error("Clipper2 could not offset the polygons");
    return from_tree(tree, mode);
}

PolySet offset(const PolySet& input, std::int32_t distance, Join join, std::int32_t max_error) {
    return offset_impl(input, distance, join, max_error, false, TreeImport::Repair);
}

bool thin_glyph(const PolySet& glyph, std::int32_t minimum) {
    // DRC_TEST_PROVIDER_TEXT_DIMS::Run, KiCad 10.0.9. An outline glyph can
    // have several outlines (such as 'i' or '='). SHAPE_POLY_SET::Area uses
    // the absolute ring areas.
    if (glyph.empty()) return false;
    constexpr std::int32_t low_def = 20000;
    const auto half = minimum / 2;
    // KiCad imports Clipper's tree literally at every stage. If a hole
    // touches the outline at every vertex, Clipper can put it at the top
    // level. Repairing it here would hide the change in the hole count.
    constexpr auto mode = TreeImport::KiCad;
    const auto inner = simplify_impl(offset_impl(glyph, -half, Join::Square, low_def, false, mode), mode);
    std::size_t holes_before = 0, holes_after = 0;
    for (const auto& region : glyph) holes_before += region.holes.size();
    for (const auto& region : inner) holes_after += region.holes.size();
    if (inner.size() != glyph.size() || holes_after != holes_before) return true;
    auto glyph_area = [](const Region& region) {
        double a = std::abs(kicad_area(region.outline));
        for (const auto& hole : region.holes) a -= std::abs(kicad_area(hole));
        return a;
    };
    double before = 0;
    for (const auto& region : glyph) before += glyph_area(region);
    if (before == 0) return false;
    const auto restored = offset_impl(inner, half, Join::Square, low_def, true, mode);
    double after = 0;
    for (const auto& region : restored) after += glyph_area(region);
    return std::abs(after - before) / before > 0.1;
}

bool thin_glyph(const Region& glyph, std::int32_t minimum) {
    return thin_glyph(PolySet{glyph}, minimum);
}


namespace {
// TransformCircleToPolygon and TransformOvalToPolygon put the first
// vertex half a step from the axis. Align the steps at each eighth turn.
struct Ends {
    int radius;
    double step;

    Ends(int r, CurveOptions opt, int minimum) {
        if (r < 0 || minimum < 0 || minimum > INT32_MAX - 7)
            throw std::invalid_argument("invalid circle radius or segment count");
        const int n = (std::max(minimum, curve::segments(r, opt.max_error)) + 7) / 8 * 8;
        step = 360.0 / n;
        radius = opt.side == ErrorSide::Inside ? r : curve::integer(double(r) + curve::correction(r, n));
    }
};

void place(Ring& path, Point centre, double degrees) {
    for (Point& p : path) p = curve::point(kicad_rotate(curve::vec(p), degrees) + curve::vec(centre));
}

// CornerListToPolygon for the four square corners of a rounded rectangle.
// Use local axes along and normal to the incoming edge. The outside
// approximation starts where its first chord crosses that edge.
void corner(Ring& out, Vec at, Vec along, int radius, CurveOptions opt) {
    using namespace curve;
    if (!radius) return append(out, point(at));
    const Vec normal{-along.y, along.x};
    const Vec start = at - along * radius, centre = start + normal * radius;
    const int count = std::max(16, segments(radius, opt.max_error));
    const double step = 360.0 / count;
    double limit = 90, last = limit;
    while (last > step) last -= step;
    double angle = last == 0 ? step : (step + last) / 2;
    Vec origin = start - centre;
    Vec end = at;
    // SEG::ReflectPoint rounds the projection onto the diagonal before
    // reflection. For an odd coordinate the result can differ by 1 nm.
    auto reflect = [&](Vec p) {
        const Vec d = normal - along;
        const double t = std::round(dot(p - at, d) / 2);
        return (at + d * t) * 2 - p;
    };
    if (opt.side == ErrorSide::Inside) {
        append(out, point(start));
        end = reflect(start);
    } else {
        origin = origin - normal * correction(radius, count);
        Vec prev = origin + centre;
        while (angle < limit) {
            const Vec p = kicad_rotate(origin, -angle) + centre;
            angle += step;
            if (dot(p - at, normal) > 0) {
                const auto num = static_cast<std::int64_t>(dot(at - prev, normal));
                const auto den = static_cast<std::int64_t>(dot(p - prev, normal));
                const auto run = static_cast<std::int64_t>(dot(p - prev, along));
                const Vec hit = prev + normal * double(num) + along * double(kicad_int::rescale(num, run, den));
                append(out, point(hit));
                append(out, point(p));
                end = reflect(hit);
                break;
            }
            limit -= step;
            prev = p;
        }
    }
    for (; angle < limit; angle += step) append(out, point(kicad_rotate(origin, -angle) + centre));
    append(out, point(end));
}

// ARC_CHORD_PARAMS::Compute. KiCad uses the distance of the middle
// point to the chord, even when its projection misses the chord midpoint.
struct Chord {
    Vec middle, u, normal;
    double half, radius, offset, turn;

    Chord(Point a, Point m, Point b) {
        const Vec d = curve::vec(b) - curve::vec(a);
        const double len = length(d), det = cross(curve::vec(m) - curve::vec(a), d);
        const double height = std::abs(det) / len;
        half = len / 2;
        radius = (half * half + height * height) / (2 * height);
        offset = radius - height;
        middle = (curve::vec(a) + curve::vec(b)) * 0.5;
        u = {d.x / len, d.y / len};
        normal = det < 0 ? Vec{u.y, -u.x} : Vec{-u.y, u.x};
        turn = 2 * std::asin(std::clamp(half / radius, 0.0, 1.0));
        if (height > radius) turn = 2 * std::numbers::pi - turn;
    }

    double angle(int sign) const {
        return kicad_angle_deg(u * (sign * half / radius) - normal * (offset / radius));
    }
};

// Both overloads of ConvertArcToPolyline add one segment when the
// radius reaches the error. Outside chords have a half step at each end.
int arc_steps(int radius, int error, double degrees) {
    return radius < error ? 2 : curve::segments(radius, error, degrees) + 1;
}

void cap(Ring& path, Point centre, int radius, double start, CurveOptions opt) {
    using namespace curve;
    const int n = arc_steps(radius, opt.max_error, 180);
    const double step = 180.0 / n;
    const Vec c = vec(centre);
    if (opt.side == ErrorSide::Inside) {
        for (int i = 0; i <= n; ++i, start += step) append(path, polar(c, radius, start));
    } else {
        const double r = double(radius) + correction(radius, 2 * n);
        append(path, polar(c, radius, start));
        double angle = start + step / 2;
        for (int i = 0; i < n; ++i, angle += step) append(path, polar(c, r, angle));
        append(path, polar(c, radius, start + 180));
    }
}

void edge(Ring& path, Point a, Point b, const Chord& arc, int offset, CurveOptions opt) {
    using namespace curve;
    const double r = arc.radius + offset;
    const int radius = integer(std::min(std::abs(r), double(INT32_MAX)));
    const double degrees = arc.turn / (std::numbers::pi / 180);
    const int n = arc_steps(radius, opt.max_error, degrees);
    const double step = arc.turn / n, half = arc.turn / 2;
    auto add = [&](double angle, double draw) {
        const Vec p = arc.middle + arc.u * (draw * std::sin(angle)) +
                      arc.normal * (arc.offset - draw * std::cos(angle));
        // KiCad clears the complete chain on overflow, including an
        // earlier cap, then writes the two unshifted ends.
        if (std::abs(p.x) > INT32_MAX || std::abs(p.y) > INT32_MAX) {
            path = {a, b};
            return false;
        }
        append(path, point(p));
        return true;
    };
    if (opt.side == ErrorSide::Inside) {
        for (int i = 0; i <= n; ++i)
            if (!add(-half + step * i, r)) return;
    } else {
        // KiROUND clamps this count for a nearly straight arc. The
        // segment count for the arc itself can still be as small as 3.
        const int full = integer(std::min(double(INT32_MAX), n * 360.0 / degrees));
        const double draw = r + correction(radius, full);
        if (!add(-half, r)) return;
        for (int i = 0; i < n; ++i)
            if (!add(-half + step * (i + 0.5), draw)) return;
        add(half, r);
    }
}
}  // namespace

Ring circle(Point centre, int radius, CurveOptions options, int min_segments) {
    const Ends ends(radius, options, min_segments);
    Ring path;
    for (double angle = ends.step / 2; angle < 360; angle += ends.step)
        curve::append(path, curve::point(kicad_rotate({double(ends.radius), 0}, angle) + curve::vec(centre)));
    curve::append(path, path.front());
    return path;
}

PolySet oval(Point a, Point b, int width, CurveOptions options, int min_segments) {
    using namespace curve;
    if (width < 0) throw std::invalid_argument("negative oval width");
    if (a.x > b.x) std::swap(a, b);
    const Vec axis = vec(b) - vec(a);
    const double len = std::round(kicad_norm(axis));
    const int half = width / 2;
    const Ends ends(half, options, min_segments);
    const double radius = ends.radius;
    Ring path;
    for (int sign : {1, -1}) {
        const Vec c{sign == 1 ? len : 0, 0}, v{0, sign * radius};
        append(path, point(c + v));
        for (double angle = ends.step / 2; angle < 180; angle += ends.step)
            append(path, point(c + kicad_rotate(v, angle)));
        append(path, point(c - v));
    }
    // KiCad clips even the inside polygon. This also sets the point order.
    const int left = integer(-radius - 2), right = integer(len + radius + 2);
    Ring box{{left, half}, {left, -half}, {right, -half}, {right, half}};
    auto result = combine(Op::Intersection, {{std::move(path), {}}}, {{std::move(box), {}}});
    for (auto& region : result) place(region.outline, a, -kicad_angle_deg(axis));
    return result;
}

Ring round_rect(Point centre, Point size, int radius, double degrees, CurveOptions options, int inflate) {
    using namespace curve;
    if (size.x < 0 || size.y < 0 || radius < 0 || radius > std::round(std::min(size.x, size.y) / 2.0) || !std::isfinite(degrees))
        throw std::invalid_argument("invalid rounded rectangle");
    auto extent = [inflate](int size_nm) {
        // VECTOR2I division rounds a half up before any shrink.
        const int half = integer(std::round(size_nm / 2.0) + inflate);
        return double(inflate < 0 ? std::max(1, half) : half);
    };
    const double x = extent(size.x), y = extent(size.y);
    const int r = std::max(0, integer(double(radius) + inflate));
    Ring path;
    corner(path, {-x, -y}, {0, -1}, r, options);
    corner(path, {x, -y}, {1, 0}, r, options);
    corner(path, {x, y}, {0, 1}, r, options);
    corner(path, {-x, y}, {-1, 0}, r, options);
    place(path, centre, degrees);
    return path;
}

PolySet stroke_arc(Point start, Point mid, Point end, int width, CurveOptions options) {
    using namespace curve;
    if (width < 0) throw std::invalid_argument("negative arc width");
    const int height = curve::distance(start, mid, end);
    if (height <= 1) return oval(start, end, integer(double(width) + height), options);
    const P v = delta(start, mid), d = delta(start, end);
    if (v.x * d.y < v.y * d.x) std::swap(start, end);
    if (cross(vec(mid) - vec(start), vec(end) - vec(start)) == 0) return oval(start, end, width, options);
    const Chord arc(start, mid, end);
    const int r = width / 2;
    Ring path;
    cap(path, start, r, arc.angle(-1) - 180, options);
    edge(path, start, end, arc, r, options);
    cap(path, end, r, arc.angle(1), options);
    if (arc.radius > r) {
        options.side = options.side == ErrorSide::Inside ? ErrorSide::Outside : ErrorSide::Inside;
        // Recompute the chord in reverse. With large coordinates a
        // determinant can round to zero in only one direction.
        if (cross(vec(mid) - vec(end), vec(start) - vec(end)) == 0) {
            append(path, end);
            append(path, start);
        } else {
            edge(path, end, start, Chord(end, mid, start), -r, options);
        }
    }
    return {{std::move(path), {}}};
}

PolySet stroke_bezier(Point start, Point c1, Point c2, Point end, int width, CurveOptions options) {
    if (width < 0) throw std::invalid_argument("negative Bezier width");
    const auto path = bezier(start, c1, c2, end, options.max_error);
    PolySet out;
    for (std::size_t i = 1; i < path.size(); ++i) {
        auto segment = oval(path[i - 1], path[i], width, options);
        for (auto& g : segment) out.push_back(std::move(g));
    }
    return out;
}

double signed_area(const Ring& r) {
    // Relative to the first point: small numbers lose less.
    double sum = 0;
    for (std::size_t i = 1; i + 1 < r.size(); ++i) {
        const double ax = static_cast<double>(r[i].x) - r[0].x, ay = static_cast<double>(r[i].y) - r[0].y;
        const double bx = static_cast<double>(r[i + 1].x) - r[0].x, by = static_cast<double>(r[i + 1].y) - r[0].y;
        sum += ax * by - bx * ay;
    }
    return sum / 2;
}

double area(const PolySet& s) {
    double sum = 0;
    for (const Region& g : s) {
        sum += signed_area(g.outline);
        for (const Ring& h : g.holes) sum += signed_area(h);
    }
    return sum;
}

std::size_t point_count(const PolySet& s) {
    std::size_t n = 0;
    for (const Region& g : s) {
        n += g.outline.size();
        for (const Ring& h : g.holes) n += h.size();
    }
    return n;
}

}  // namespace hd::polyset
