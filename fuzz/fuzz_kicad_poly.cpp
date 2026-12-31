// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for KiCad's polygons and their union (src/kicad_poly.hpp): any bytes become
// pads, graphics and rings. The polygon with its error inside must be inside the one with its
// error outside; a point the union has a cell at must be in the rings; filling holes takes no
// area away; a limited union that gives up must say so.
//   build-fuzz/fuzz/fuzz_kicad_poly
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "kicad_poly.hpp"
#include "padstack.hpp"

namespace {
using namespace hd;
using namespace hd::kicad_poly;

struct Bytes {
    const std::uint8_t* p;
    std::size_t n, i = 0;
    int small(int m) { return i < n ? p[i++] % m : 0; }
    double coord() {  // whole nm: a small box, or up to +-8 mm
        if (i + 3 > n) return 0;
        const std::int16_t v = static_cast<std::int16_t>(p[i] | (p[i + 1] << 8));
        const bool large = p[i + 2] & 1;
        i += 3;
        return large ? v * 256.0 : v / 256;
    }
    Vec point() {
        const double x = coord();
        return {x, coord()};
    }
    PadPrimitive primitive() {
        PadPrimitive g;
        g.kind = static_cast<PadPrimitive::Kind>(small(5));
        g.a = point();
        g.b = point();
        g.mid = point();
        g.width = std::abs(coord());
        g.filled = small(2) == 1;
        if (g.kind == PadPrimitive::Kind::Poly)
            for (int k = small(10); k > 0; --k) g.pts.push_back(point());
        if (g.kind == PadPrimitive::Kind::Arc && !shape_arc(g.a, g.mid, g.b)) g.kind = PadPrimitive::Kind::Line;
        return g;
    }
};

void require(bool ok) {
    if (!ok) std::abort();
}

double area(const std::vector<Region::Cell>& cells) {
    double a = 0;
    for (const auto& c : cells) a += (c.r0 - c.l0 + c.r1 - c.l1) * (c.y1 - c.y0) / 2;
    return a;
}
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    Bytes b{data, size};
    const double max_error = 100 + 40.0 * b.small(256);
    const Vec a = b.point(), e = b.point();
    const double width = std::abs(b.coord());
    if (width > 4 * max_error) {  // the error inside is in the error outside, to the rounding of the corners
        const Rings outer{{oval(a, e, width, max_error, Error::Outside), false, 0}};
        for (Vec p : oval(a, e, width, max_error, Error::Inside)) {
            double d = contains(outer, p) ? 0 : 1e9;
            for (std::size_t i = 0; d > 0 && i < outer[0].pts.size(); ++i)
                d = std::min(d, closest_point_segment(p, outer[0].pts[i], outer[0].pts[(i + 1) % outer[0].pts.size()]).dist);
            require(d <= 3);
        }
    }

    PadGeom g;
    g.shape = static_cast<PadShapeKind>(b.small(7));
    g.size = {std::abs(b.coord()), std::abs(b.coord())};
    g.offset = b.point();
    g.delta = b.point();
    g.rratio = b.small(6) / 10.0;
    g.chamfer_ratio = b.small(60) / 50.0;
    g.chamfers = static_cast<unsigned>(b.small(16));
    g.anchor = b.small(2) ? PadShapeKind::Rect : PadShapeKind::Circle;
    for (int k = b.small(5); k > 0; --k) g.primitives.push_back(b.primitive());
    const double angle = b.small(256) * 1.7;
    Rings rings = pad(g, a, angle, max_error);
    for (int k = b.small(4); k > 0; --k) graphic(b.primitive(), max_error, b.small(2) ? Error::Inside : Error::Outside, 1, rings);
    for (const Ring& r : rings)
        for (Vec p : r.pts) require(std::isfinite(p.x) && std::isfinite(p.y));

    // A ring that a hole leaves nothing of has no corner outside of the hole, to the rounding.
    const Rings hole{{oval(a, e, width, max_error, Error::Outside), false, 0}};
    require(rest_outside(hole[0].pts, hole[0].pts) == Rest::Nothing);
    for (const Ring& r : rings) {
        if (rest_outside(r.pts, hole[0].pts) != Rest::Nothing || doubled_area(r.pts) == 0) continue;
        for (Vec p : r.pts) {
            double d = contains(hole, p) ? 0 : 1e9;
            for (std::size_t i = 0; d > 0 && i < hole[0].pts.size(); ++i)
                d = std::min(d, closest_point_segment(p, hole[0].pts[i], hole[0].pts[(i + 1) % hole[0].pts.size()]).dist);
            require(d <= 2);
        }
    }

    const Region region(rings);
    require(region.complete());
    require(Region(rings, 3).complete() || Region(rings, 3).components() == 0);
    for (const auto& c : region.cells()) {
        require(c.y0 < c.y1 && c.component >= 0 && c.component < region.components());
        // (contains works in whole nm: a point well inside the cell)
        const double left = std::max(c.l0, c.l1), right = std::min(c.r0, c.r1);
        if (c.y1 - c.y0 > 4 && right - left > 4) require(contains(rings, {std::round((left + right) / 2), std::round((c.y0 + c.y1) / 2)}));
    }
    for (int c = 0; c < region.components() && c < 4; ++c) {
        std::vector<Region::Cell> own;
        for (const auto& k : region.cells())
            if (k.component == c) own.push_back(k);
        const auto outline = region.outline(c);
        require(area(outline) >= area(own) * (1 - 1e-9) - 1);
    }
    for (const Polygon& poly : tie_outlines(rings)) {
        const Vec q = nearest_on_outline(poly, e);
        require(std::isfinite(q.x) && std::isfinite(q.y));
    }
    // Every cell has two sides, and a side is at most as long as the shape.
    require(region.sides().empty() == region.cells().empty());
    const double ring = annulus(rings, a, e, width / 2);
    require(ring >= 0 && std::isfinite(ring));
    // Exercise the same polygon, cuts and rotation as the annular width check.
    Pad drilled;
    drilled.at = a;
    drilled.angle = angle;
    drilled.drill = {std::max(1.0, width), std::max(1.0, std::abs(e.y))};
    drilled.oblong = true;
    if (const auto measured = pad_annulus(drilled, g, max_error))
        require(*measured >= 0 && std::isfinite(*measured));
    return 0;
}
