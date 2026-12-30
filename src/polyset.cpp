// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/polyset.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>  // clipper.core.h uses std::back_inserter
#include <numbers>
#include <numeric>
#include <stdexcept>
#include <utility>

#include "clipper2/clipper.engine.h"
#include "clipper2/clipper.offset.h"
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

static PolySet combine_impl(Op op, const PolySet& a, const PolySet& b, TreeImport mode) {
    using Clipper2Lib::ClipType;
    const ClipType type = op == Op::Union ? ClipType::Union : op == Op::Intersection ? ClipType::Intersection : ClipType::Difference;
    Clipper2Lib::Clipper64 c;
    c.AddSubject(to_paths(a));
    c.AddClip(to_paths(b));
    Clipper2Lib::PolyTree64 tree;
    if (!c.Execute(type, Clipper2Lib::FillRule::NonZero, tree))
        throw std::runtime_error("polyset: Clipper2 did not complete the operation");
    return from_tree(tree, mode);
}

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
    for (std::size_t i = 0; i < input.size(); ++i)
        while (split(input, i)) {}
    return combine_impl(Op::Union, input, {}, mode);
}

PolySet simplify(PolySet input) { return simplify_impl(std::move(input), TreeImport::Repair); }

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
    const double error = std::max(1, max_error);
    const double step = std::min(45.0, 180 / std::numbers::pi * std::acos(std::max(0.0, 1 - error / std::max(1.0, radius))) * 2);
    const double segments = std::round(360 / step);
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

bool thin_glyph(const Region& glyph, std::int32_t minimum) {
    // DRC_TEST_PROVIDER_TEXT_DIMS::Run, KiCad 10.0.9. Each cached glyph
    // has one outline. SHAPE_POLY_SET::Area uses the absolute ring areas.
    constexpr std::int32_t low_def = 20000;
    const auto half = minimum / 2;
    // KiCad imports Clipper's tree literally at every stage. If a hole
    // touches the outline at every vertex, Clipper can put it at the top
    // level. Repairing it here would hide the change in the hole count.
    constexpr auto mode = TreeImport::KiCad;
    const auto inner = simplify_impl(offset_impl({glyph}, -half, Join::Square, low_def, false, mode), mode);
    if (inner.size() != 1 || inner.front().holes.size() != glyph.holes.size()) return true;
    auto glyph_area = [](const Region& region) {
        double a = std::abs(kicad_area(region.outline));
        for (const auto& hole : region.holes) a -= std::abs(kicad_area(hole));
        return a;
    };
    const double before = glyph_area(glyph);
    if (before == 0) return false;
    const auto restored = offset_impl(inner, half, Join::Square, low_def, true, mode);
    double after = 0;
    for (const auto& region : restored) after += glyph_area(region);
    return std::abs(after - before) / before > 0.1;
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
