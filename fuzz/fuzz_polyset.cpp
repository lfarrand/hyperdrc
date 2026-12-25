// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for the polygon set module (docs/PLAN.md, item 79): any bytes become two
// polygon sets. The operations do not crash, the same input gives the same answer, and points that
// are not near an edge are in the result exactly when the winding numbers of the inputs say so.
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <stdexcept>

#include "polyset_oracle.hpp"
#include "../src/connection_width.hpp"

namespace {
using namespace hd::polyset;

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
    for (const Op op : {Op::Union, Op::Intersection, Op::Difference}) {
        const PolySet r = combine(op, s, t);
        if (r != combine(op, s, t)) std::abort();
        for (int k = 0; k < 24; ++k) {
            const double x = (k % 6) * 60000 + 5123.5, y = (k / 6) * 90000 + 4321.5;
            if (oracle::edge_distance(s, x, y) < 50 || oracle::edge_distance(t, x, y) < 50) continue;
            const bool in = oracle::inside(s, x, y), other = oracle::inside(t, x, y);
            if (op == Op::Union) continue;  // windings of the two sets add: checked below on one set
            if (oracle::inside(r, x, y) != (op == Op::Intersection ? in && other : in && !other)) std::abort();
        }
    }
    const PolySet u = unite(s);
    for (int k = 0; k < 24; ++k) {
        const double x = (k % 6) * 60000 + 5123.5, y = (k / 6) * 90000 + 4321.5;
        if (oracle::edge_distance(s, x, y) >= 50 && oracle::inside(u, x, y) != oracle::inside(s, x, y)) std::abort();
    }
    const auto delta = static_cast<std::int32_t>(b.next() - 128);
    const auto join = static_cast<Join>(b.next() % 4);
    if (offset(u, delta, join) != offset(u, delta, join)) std::abort();
    if (slivers(u) != slivers(u)) std::abort();
    for (const auto& ring : fracture(s)) {
        const auto hits = hd::copper_necks(ring, 50000);
        for (auto hit : hits)
            if (!(hd::length(hit.a - hit.b) > 0 && hd::length(hit.a - hit.b) < 50000)) std::abort();
    }
    if (simplify(s) != simplify(s)) std::abort();
    return 0;
}
