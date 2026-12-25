// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/polyset.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>  // clipper.core.h uses std::back_inserter
#include <limits>
#include <numbers>
#include <numeric>
#include <stdexcept>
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

Clipper2Lib::Paths64 to_paths(const PolySet& s) {
    Clipper2Lib::Paths64 out;
    out.reserve(s.size());
    for (const Region& g : s) {
        add_path(g.outline, true, out);
        for (const Ring& h : g.holes) add_path(h, false, out);
    }
    return out;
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

PolySet from_tree(const Clipper2Lib::PolyTree64& tree) {
    bool ok = true;
    for (const auto& n : tree) {
        if (!tree_is_well_formed(*n, true)) {
            ok = false;
            break;
        }
    }
    if (ok) {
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

bool inside_outline(const PolySet& input, P p) {
    for (const Region& g : input) {
        const Ring& r = g.outline;
        if (r.size() < 3) continue;
        bool inside = false;
        for (std::size_t i = 0; i < r.size(); ++i) {
            const Point a = r[i], b = r[(i + 1) % r.size()];
            if ((a.y >= p.y) == (b.y >= p.y)) continue;
            if (p.x - a.x < rescale(std::int64_t{b.x} - a.x, p.y - a.y, std::int64_t{b.y} - a.y)) inside = !inside;
        }
        if (inside) return true;
    }
    return false;
}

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

// SHAPE_POLY_SET::isExteriorWaist probes 10 nm to each side of the overlap.
bool exterior(const PolySet& input, Point a, Point b, Point c, Point d) {
    const P dir = delta(a, b);
    const bool horizontal = std::abs(dir.x) >= std::abs(dir.y);
    Point ends[] = {a, b, c, d};
    std::sort(std::begin(ends), std::end(ends), [horizontal](Point p, Point q) {
        return horizontal ? p < q : Point{p.y, p.x} < Point{q.y, q.x};
    });
    const Point s = ends[1], e = ends[2];
    const P v = delta(s, e);
    const auto len2 = squared(v);
    if (len2 < 651) return false;  // rounded length must exceed 25 nm
    const P mid{(std::int64_t{s.x} + e.x) / 2, (std::int64_t{s.y} + e.y) / 2};
    const auto resize = [len2](std::int64_t x) {
        const auto n = std::llround(std::sqrt(rescale(100, x * x, len2)));
        return x < 0 ? -n : n;
    };
    const P perp{resize(-v.y), resize(v.x)};
    return !inside_outline(input, {mid.x + perp.x, mid.y + perp.y}) &&
           !inside_outline(input, {mid.x - perp.x, mid.y - perp.y});
}

// splitCollinearOutlines. Sweep the edge boxes in x and select the first
// pair in outline order. A split leaves the holes on the first part.
bool split(PolySet& input, std::size_t index) {
    Ring& r = input[index].outline;
    const std::size_t n = r.size();
    if (n < 4) return false;
    Point low = r.front(), high = low;
    for (Point p : r) {
        low = {std::min(low.x, p.x), std::min(low.y, p.y)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y)};
    }
    // Each product and the sum of two products must fit in a signed 64-bit integer.
    const P span = delta(low, high);
    if (span.x > INT32_MAX || span.y > INT32_MAX) throw std::overflow_error("outline too wide for KiCad segment arithmetic");

    std::vector<std::size_t> order(n);
    std::iota(order.begin(), order.end(), std::size_t{0});
    const auto next = [n](std::size_t i) { return (i + 1) % n; };
    const auto left = [&](std::size_t i) { return std::min(r[i].x, r[next(i)].x); };
    std::sort(order.begin(), order.end(), [&](auto i, auto j) { return left(i) < left(j); });
    std::pair best{n, n};
    for (std::size_t k = 0; k < n; ++k) {
        const auto i = order[k];
        const Point a = r[i], b = r[next(i)];
        for (std::size_t l = k + 1; l < n; ++l) {
            const auto j = order[l];
            if (left(j) > std::max(a.x, b.x)) break;
            if (next(i) == j || next(j) == i) continue;
            const Point c = r[j], d = r[next(j)];
            if (std::max(a.y, b.y) < std::min(c.y, d.y) || std::max(c.y, d.y) < std::min(a.y, b.y)) continue;
            if ((a == c && b == d) || (a == d && b == c)) continue;
            // For equal lengths, the first edge sets the reference line.
            if (std::pair{i, j} < best && collinear(a, b, c, d) && exterior(input, a, b, c, d)) best = {i, j};
            if (std::pair{j, i} < best && collinear(c, d, a, b) && exterior(input, c, d, a, b)) best = {j, i};
        }
    }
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
    input.push_back({std::move(other), {}});
    return true;
}

}  // namespace

PolySet combine(Op op, const PolySet& a, const PolySet& b) {
    using Clipper2Lib::ClipType;
    const ClipType type = op == Op::Union ? ClipType::Union : op == Op::Intersection ? ClipType::Intersection : ClipType::Difference;
    Clipper2Lib::Clipper64 c;
    c.AddSubject(to_paths(a));
    c.AddClip(to_paths(b));
    Clipper2Lib::PolyTree64 tree;
    if (!c.Execute(type, Clipper2Lib::FillRule::NonZero, tree))
        throw std::runtime_error("polyset: Clipper2 did not complete the operation");
    return from_tree(tree);
}

PolySet unite(const PolySet& a) { return combine(Op::Union, a, {}); }

PolySet simplify(PolySet input) {
    for (std::size_t i = 0; i < input.size(); ++i)
        while (split(input, i)) {}
    return unite(input);
}

// DRC_TEST_PROVIDER_SLIVER_CHECKER::Run, KiCad 10.0.9. Test only the outer
// contours of the layer union. These limits come from ADVANCED_CFG.
std::vector<Sliver> slivers(const PolySet& copper) {
    std::vector<Sliver> found;
    const double limit = 2 * std::cos(sliver_angle * (std::numbers::pi / 180));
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
        // The chord must go into the polygon at its first end.
        const auto inside = [&](std::size_t i, Point b) {
            const Point p = r[(i + n - 1) % n], a = r[i], q = r[(i + 1) % n];
            if (turn(p, a, q) < 0) return turn(a, b, q) >= 0 && turn(a, p, b) >= 0;
            return turn(a, b, p) < 0 || turn(a, q, b) < 0;
        };
        for (std::size_t i = 0, step = 1; i < n; i += step) {
            const auto prior = (i + n - 1) % n;
            Point tip = r[i];
            step = 1;
            while (near(edge(tip, r[prior])) && step < n) tip = r[(i + step++) % n];
            if (step >= n) break;
            // Both searches start at i, even if the first one moved the tip.
            Point after = r[(i + 1) % n];
            for (std::size_t j = 1; near(edge(tip, after)) && j < n; ++j) after = r[(i + j) % n];
            const P u = edge(tip, r[prior]), v = edge(tip, after);
            if (u.x * v.x + u.y * v.y <= 0 || !inside(prior, after)) continue;
            const double a = static_cast<double>(squared(u)), b = static_cast<double>(squared(v));
            const double width2 = static_cast<double>(squared(edge(r[prior], after)));
            const double twice_cos = std::abs((width2 - a - b) / (std::sqrt(a) * std::sqrt(b)));
            if (twice_cos > limit && 2 - twice_cos > std::numeric_limits<float>::epsilon() && width2 > 80000.0 * 80000)
                found.push_back({tip, std::acos(twice_cos / 2) * (180 / std::numbers::pi)});
        }
    }
    return found;
}

// KiCad 10.0.9 fractureSingleCacheFriendly. Bridge holes from left to right.
// Search in insertion order. At a tie the first edge determines the new contour.
std::vector<Ring> fracture(PolySet input) {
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
    for (Region& region : simplify(std::move(input))) {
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
        auto append = [&](const Ring& r) {
            const auto base = edges.size();
            for (std::size_t i = 0; i < r.size(); ++i) {
                const auto next = (i + 1) % r.size();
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
        const auto count = std::min<std::size_t>(holes.size(), 512);
        std::vector<std::vector<std::size_t>> bins(count);
        auto bin = [&](std::int32_t y) {
            const auto dy = std::int64_t{std::clamp(y, low, high)} - low;
            return static_cast<std::size_t>(dy * static_cast<std::int64_t>(count) / (std::int64_t{high} - low + 1));
        };
        std::size_t indexed = 0;
        for (const Hole& h : holes) {
            for (; indexed < edges.size(); ++indexed) {
                const Edge& e = edges[indexed];
                const auto last = bin(std::max(e.a.y, e.b.y));
                for (auto k = bin(std::min(e.a.y, e.b.y)); k <= last; ++k) bins[k].push_back(indexed);
            }
            const Point p = (*h.ring)[h.start];
            std::size_t hit = edges.size();
            Point split_at{INT32_MIN, p.y};
            for (std::size_t i : bins[bin(p.y)]) {
                const auto& [a, b, next] = edges[i];
                if (p.y < std::min(a.y, b.y) || p.y > std::max(a.y, b.y)) continue;
                const P d = delta(a, b);
                const auto x = d.y ? a.x + rescale(d.x, std::int64_t{p.y} - a.y, d.y) : std::max(a.x, b.x);
                if (x <= p.x && (hit == edges.size() || x > split_at.x)) {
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
        std::size_t i = 0;
        do {
            if (out.empty() || out.back() != edges[i].a) out.push_back(edges[i].a);
            i = edges[i].next;
        } while (i);
    }
    return result;
}

PolySet offset(const PolySet& input, std::int32_t distance, Join join, std::int32_t max_error) {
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
    engine.Execute(distance, tree);
    if (engine.ErrorCode()) throw std::runtime_error("Clipper2 could not offset the polygons");
    return from_tree(tree);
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
