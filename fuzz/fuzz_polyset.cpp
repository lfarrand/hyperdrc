// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for the polygon set module (docs/PLAN.md, item 79): any bytes become two
// polygon sets. The operations do not crash, the same input gives the same answer, and points that
// are not near an edge are in the result exactly when the winding numbers of the inputs say so.
#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include "polyset_oracle.hpp"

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
    const PolySet s = b.set(), t = b.set();
    // Arbitrary (possibly malformed) inputs with uncontained holes must never crash and must stay
    // deterministic. Clipper2 2.0.1's Difference with NonZero fill (and KiCad 10.0.9's
    // SHAPE_POLY_SET::BooleanSubtract) does not subtract a negative-winding orphan hole that
    // crosses the subject outline, so boolean set-algebra is checked on normalized sets (u, v).
    for (const Op op : {Op::Union, Op::Intersection, Op::Difference}) {
        const PolySet r = combine(op, s, t);
        if (r != combine(op, s, t)) std::abort();
    }
    const PolySet u = unite(s), v = unite(t);
    for (int k = 0; k < 24; ++k) {
        const double x = (k % 6) * 60000 + 5123.5, y = (k / 6) * 90000 + 4321.5;
        if (oracle::edge_distance(s, x, y) >= 50 && oracle::inside(u, x, y) != oracle::inside(s, x, y)) std::abort();
        if (oracle::edge_distance(t, x, y) >= 50 && oracle::inside(v, x, y) != oracle::inside(t, x, y)) std::abort();
    }
    for (const Op op : {Op::Union, Op::Intersection, Op::Difference}) {
        const PolySet r = combine(op, u, v);
        if (r != combine(op, u, v)) std::abort();
        for (int k = 0; k < 24; ++k) {
            const double x = (k % 6) * 60000 + 5123.5, y = (k / 6) * 90000 + 4321.5;
            if (oracle::edge_distance(u, x, y) < 50 || oracle::edge_distance(v, x, y) < 50) continue;
            const bool in = oracle::inside(u, x, y), other = oracle::inside(v, x, y);
            const bool want = op == Op::Union ? (in || other) : op == Op::Intersection ? (in && other) : (in && !other);
            if (oracle::inside(r, x, y) != want) std::abort();
        }
    }
    const auto delta = static_cast<std::int32_t>(b.next() - 128);
    const auto join = static_cast<Join>(b.next() % 4);
    if (offset(u, delta, join) != offset(u, delta, join)) std::abort();
    if (simplify(s) != simplify(s)) std::abort();
    return 0;
}
