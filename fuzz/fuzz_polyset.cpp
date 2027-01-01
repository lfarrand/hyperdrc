// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for the polygon set module (docs/PLAN.md, item 79): any bytes become two
// polygon sets. The operations do not crash, the same input gives the same answer, and points that
// are not near an edge are in the result exactly when the winding numbers of the inputs say so.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <vector>

#include "polyset_oracle.hpp"
#include "../src/connection_width.hpp"
#include "../src/polyset_cache.hpp"

namespace {
using namespace hd::polyset;

struct Edge {
    double ax, ay, bx, by;
    Point p, q;
};

double point_seg_dist2(double x, double y, const Edge& e) {
    const double dx = e.bx - e.ax, dy = e.by - e.ay, l2 = dx * dx + dy * dy;
    const double t = l2 > 0.0 ? std::clamp(((x - e.ax) * dx + (y - e.ay) * dy) / l2, 0.0, 1.0) : 0.0;
    const double px = e.ax + t * dx - x, py = e.ay + t * dy - y;
    return px * px + py * py;
}

bool seg_intersect(const Edge& e1, const Edge& e2, double& ix, double& iy) {
    if (e1.p == e2.p || e1.p == e2.q || e1.q == e2.p || e1.q == e2.q) return false;
    const double dx1 = e1.bx - e1.ax, dy1 = e1.by - e1.ay;
    const double dx2 = e2.bx - e2.ax, dy2 = e2.by - e2.ay;
    const double denom = dx1 * dy2 - dy1 * dx2;
    if (denom == 0.0) return false;
    const double t = ((e2.ax - e1.ax) * dy2 - (e2.ay - e1.ay) * dx2) / denom;
    const double u = ((e2.ax - e1.ax) * dy1 - (e2.ay - e1.ay) * dx1) / denom;
    if (t < 0.0 || t > 1.0 || u < 0.0 || u > 1.0) return false;
    ix = e1.ax + t * dx1;
    iy = e1.ay + t * dy1;
    return true;
}

// True when a vertex or interior edge crossing lies within 2 nm of a non-incident edge (or two
// distinct vertices lie within 2 nm). Integer truncation of an intersection shifts an edge by up
// to 1 nm; at a vertex-on-edge or near-concurrent pinch point that creates a 4-vertex
// self-intersection whose opposite-sign split triangle Clipper2 2.0.1's DoSplitOp (and KiCad
// 10.0.9's SHAPE_POLY_SET) deletes.
bool has_near_pinch(const PolySet& a, const PolySet& b = {}) {
    constexpr double kEps2 = 4.0;
    std::vector<Edge> edges;
    auto collect = [&](const PolySet& s) {
        auto add_ring = [&](const Ring& r) {
            if (r.size() < 2) return;
            for (std::size_t i = 0, j = r.size() - 1; i < r.size(); j = i++) {
                if (r[j] == r[i]) continue;
                edges.push_back({static_cast<double>(r[j].x), static_cast<double>(r[j].y),
                                 static_cast<double>(r[i].x), static_cast<double>(r[i].y), r[j], r[i]});
            }
        };
        for (const Region& g : s) {
            add_ring(g.outline);
            for (const Ring& h : g.holes) add_ring(h);
        }
    };
    collect(a);
    collect(b);
    for (std::size_t i = 0; i < edges.size(); ++i) {
        const Edge& e = edges[i];
        for (std::size_t j = 0; j < edges.size(); ++j) {
            if (i == j) continue;
            for (const Point& v : {edges[j].p, edges[j].q}) {
                if (v == e.p || v == e.q) continue;
                if (point_seg_dist2(static_cast<double>(v.x), static_cast<double>(v.y), e) <= kEps2) return true;
            }
        }
    }
    for (std::size_t i = 0; i < edges.size(); ++i) {
        for (std::size_t j = i + 1; j < edges.size(); ++j) {
            double ix = 0.0, iy = 0.0;
            if (!seg_intersect(edges[i], edges[j], ix, iy)) continue;
            for (std::size_t k = 0; k < edges.size(); ++k) {
                if (k == i || k == j) continue;
                if (point_seg_dist2(ix, iy, edges[k]) <= kEps2) return true;
            }
        }
    }
    return false;
}

void check_outlines(const PolySet& s) {
    for (const Region& g : s)
        if (signed_area(g.outline) < 0.0) std::abort();
}

struct Bytes {
    const std::uint8_t* p;
    std::size_t n, i = 0;
    int next() { return i < n ? p[i++] : 0; }
    // Small numbers make shared edges and equal points likely; `fine` moves a point off the grid.
    std::int32_t coord() {
        const int v = next();
        const int fine = (v & 7) == 7 ? next() : 0;
        return (v >> 3) * 10000 + fine * 37;
    }
    Ring ring() {
        Ring r;
        for (int k = next() % 7; k > 0; --k) {
            const std::int32_t x = coord();
            r.push_back({x, coord()});
        }
        return r;
    }
    PolySet set() {
        PolySet s(static_cast<std::size_t>(next() % 5));
        for (Region& g : s) {
            g.outline = ring();
            for (int h = next() % 3; h > 1; --h) g.holes.push_back(ring());
        }
        return s;
    }
    PolySet outlines_only(const PolySet& s) {
        PolySet out;
        out.reserve(s.size());
        for (const Region& g : s) out.push_back({g.outline, {}});
        return out;
    }
};
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    Bytes b{data, size};
    // Feed the same bytes to the curve conversions. Keep the dimensions
    // small so the fuzzer spends time on different shapes.
    Bytes curves = b;
    auto point = [&] { return Point{curves.coord(), curves.coord()}; };
    const Point a = point(), m = point(), c = point(), d = point();
    const int width = curves.next() * 50;
    const CurveOptions opt{100 + 20 * curves.next(), curves.next() & 1 ? ErrorSide::Outside : ErrorSide::Inside};
    const Ring disc = circle(a, width, opt);
    if (disc.empty() || disc.front() != disc.back()) std::abort();
    try {
        const Ring path = arc_chain(a, m, c, width, opt.max_error);
        if (path.empty() || path.front() != a || path.back() != c) std::abort();
    } catch (const std::overflow_error&) {
        // Even small collinear inputs can put the outer radius or the
        // segment count for a full turn outside the KiCad integer range.
    }
    if (stroke_arc(a, m, c, width, opt) != stroke_arc(a, m, c, width, opt)) std::abort();
    if (round_rect(a, {25499, 30000}, width, curves.next(), opt).empty()) std::abort();
    const Ring cubic = bezier(a, m, c, d, opt.max_error);
    if (cubic.empty() || cubic.front() != a) std::abort();
    if (curves.next() & 1) stroke_bezier(a, m, c, d, width, opt);

    const PolySet s = b.set(), t = b.set();
    // Put a pointed island inside a plane hole. Move its tip across
    // the sloping edge in nm steps. Both planes need at least 64 points
    // for the cached union. Check every outer vertex in contour order.
    if (size >= 4 && data[0] == 254) {
        const int slope = (data[1] - 128) * 1001;
        const int tip = 800000 + slope / 2 + data[2] - 128;
        const Ring window{{-1500000, -1000000}, {800000, -1000000},
                          {800000 + slope, 1000000}, {-1500000, 1000000}};
        const Ring outer{{-3000000, -3000000}, {3000000, -3000000}, {3000000, 3000000}, {-3000000, 3000000}};
        const Ring island{{-1000000, -400000}, {0, -400000}, {0, -60000}, {tip, 0},
                          {0, 60000}, {0, 400000}, {-1000000, 400000}};
        const auto frame = fracture({{outer, {window, circle({0, 2000000}, 200000, {}, 64)}}});
        const auto inner = fracture({{island, {circle({-500000, 0}, 50000, {}, 64)}}});
        if (frame.size() != 1 || inner.size() != 1) std::abort();
        PolySet planes{{frame.front(), {}}, {inner.front(), {}}};
        if (data[3] & 1) std::swap(planes[0], planes[1]);
        auto outlines = [&](const PolySet& set) {
            auto result = b.outlines_only(set);
            std::ranges::sort(result, {}, &Region::outline);
            return result;
        };
        if (outlines(simplify_cached(planes, nullptr, {})) != outlines(unite(planes))) std::abort();
    }
    // The small random sets rarely produce long lists of horizontal joins.
    // Join two bars with dividers of different widths. Each gap is a hole.
    if (size >= 2 && data[0] == 255) {
        Bytes bars{data + 1, size - 1};
        const int gaps = 30 + bars.next() % 40;
        PolySet grille;
        int right = 0;
        for (int i = 0; i <= gaps; ++i) {
            const int x = i * 100;
            right = x + 1 + bars.next() % 90;
            grille.push_back({{{x, 10}, {right, 10}, {right, 100}, {x, 100}}, {}});
        }
        for (int y : {0, 100}) grille.push_back({{{0, y}, {right, y}, {right, y + 10}, {0, y + 10}}, {}});
        const PolySet frame = unite(grille);
        if (frame.size() != 1 || frame.front().holes.size() != static_cast<std::size_t>(gaps)) std::abort();
        if (frame != unite(grille)) std::abort();
    }
    // Arbitrary (possibly malformed) inputs with uncontained holes or pinch vertices must never
    // crash, must stay deterministic, and must never leave negative-area outlines at the top
    // level. Check the exact real-number winding oracle only when the input has no vertex-on-edge
    // or near-concurrent pinch (<= 2 nm), where Clipper2 2.0.1's DoSplitOp (and KiCad 10.0.9's
    // SHAPE_POLY_SET) deletes an enclosed opposite-sign split triangle.
    for (const Op op : {Op::Union, Op::Intersection, Op::Difference}) {
        const PolySet r = combine(op, s, t);
        if (r != combine(op, s, t)) std::abort();
        check_outlines(r);
    }
    const PolySet u = unite(s), v = unite(t);
    check_outlines(u);
    check_outlines(v);
    const bool s_pinch = has_near_pinch(s), t_pinch = has_near_pinch(t);
    for (int k = 0; k < 24; ++k) {
        const double x = (k % 6) * 60000 + 5123.5, y = (k / 6) * 90000 + 4321.5;
        if (!s_pinch && oracle::edge_distance(s, x, y) >= 50 && oracle::inside(u, x, y) != oracle::inside(s, x, y)) std::abort();
        if (!t_pinch && oracle::edge_distance(t, x, y) >= 50 && oracle::inside(v, x, y) != oracle::inside(t, x, y)) std::abort();
    }
    for (const Op op : {Op::Union, Op::Intersection, Op::Difference}) {
        const PolySet r = combine(op, u, v);
        if (r != combine(op, u, v)) std::abort();
        check_outlines(r);
    }
    const PolySet so = b.outlines_only(s), to = b.outlines_only(t);
    const bool st_pinch = has_near_pinch(so, to);
    for (const Op op : {Op::Union, Op::Intersection, Op::Difference}) {
        const PolySet r = combine(op, so, to);
        if (r != combine(op, so, to)) std::abort();
        check_outlines(r);
        if (st_pinch) continue;
        for (int k = 0; k < 24; ++k) {
            const double x = (k % 6) * 60000 + 5123.5, y = (k / 6) * 90000 + 4321.5;
            if (oracle::edge_distance(so, x, y) < 50 || oracle::edge_distance(to, x, y) < 50) continue;
            const bool in = oracle::inside(so, x, y), other = oracle::inside(to, x, y);
            const bool want = op == Op::Union ? (in || other) : op == Op::Intersection ? (in && other) : (in && !other);
            if (oracle::inside(r, x, y) != want) std::abort();
        }
    }
    const auto delta = static_cast<std::int32_t>(b.next() - 128);
    const auto join = static_cast<Join>(b.next() % 4);
    const PolySet off = offset(u, delta, join);
    if (off != offset(u, delta, join)) std::abort();
    check_outlines(off);
    if (slivers(u) != slivers(u)) std::abort();
    for (const auto& ring : fracture(s)) {
        const auto hits = hd::copper_necks(ring, 50000);
        for (auto hit : hits)
            if (!(hd::length(hit.a - hit.b) > 0 && hd::length(hit.a - hit.b) < 50000)) std::abort();
    }
    const PolySet simp = simplify(s);
    if (simp != simplify(s)) std::abort();
    check_outlines(simp);
    return 0;
}
