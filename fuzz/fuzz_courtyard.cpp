// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for courtyards (src/courtyard.cpp): any bytes become lines, arcs, circles,
// rectangles and polygons of two footprints, on a small lattice so that ends meet and edges
// cross. An open courtyard has no contours; one that can't be made has no area; a courtyard's area is
// in its box; a point in it is at distance 0; and a limited search finds what a wider one
// finds, up to its limit.
//   build-fuzz/fuzz/fuzz_courtyard
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <utility>
#include <vector>

#include "courtyard.hpp"

namespace {
struct Bytes {
    const std::uint8_t* p;
    std::size_t n, i = 0;
    int small(int m) { return i < n ? p[i++] % m : 0; }
    double coord(double step) { return (small(32) - 16) * step + small(3) - 1; }
};

std::vector<hd::FpGraphic> graphics(Bytes& b, double step) {
    std::vector<hd::FpGraphic> out(static_cast<std::size_t>(b.small(10)));
    hd::Vec last{b.coord(step), b.coord(step)};
    const hd::Vec first = last;
    auto next = [&] { return b.small(4) ? hd::Vec{b.coord(step), b.coord(step)} : first; };
    for (hd::FpGraphic& g : out) {
        switch (b.small(6)) {
            case 0: {
                g.kind = "fp_rect";
                const hd::Vec c = next();
                g.pts = {last, {c.x, last.y}, c, {last.x, c.y}};
                g.a = last;
                g.b = c;
                break;
            }
            case 1:
                g.kind = "fp_poly";
                for (int k = b.small(12); k > 0; --k) g.pts.push_back(next());
                break;
            case 2:
                g.kind = "fp_circle";
                g.geom = hd::full_circle(next(), std::abs(b.coord(step)));
                g.mid = hd::Vec{g.geom.c.x + g.geom.r, g.geom.c.y};
                g.curved = true;
                break;
            case 3:
                g.kind = "fp_arc";
                g.a = last;
                g.mid = next();
                last = g.b = next();
                g.curved = hd::make_arc(g.a, *g.mid, g.b, g.geom);
                break;
            default:
                g.kind = "fp_line";
                g.a = last;
                last = g.b = next();
                if (b.small(2)) std::swap(g.a, g.b);
        }
    }
    return out;
}

void within(std::optional<std::int64_t> wide, std::optional<std::int64_t> narrow, std::int64_t limit) {
    if (wide && *wide < 0) std::abort();
    const bool found = wide && (*wide == 0 || *wide < limit * limit);
    if (found != narrow.has_value() || (found && *wide != *narrow)) std::abort();
}
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    Bytes b{data, size};
    const double step = std::pow(10, 2 + b.small(5));
    hd::CourtyardRegion r[2];
    hd::Footprint fp[2];
    for (int i = 0; i < 2; ++i) {
        auto& region = r[i];
        fp[i].courtyard[0] = graphics(b, step);
        const hd::CourtyardContours c = hd::courtyard_contours(fp[i].courtyard[0]);
        if (c.fault == hd::CourtyardFault::Open && !c.contours.empty()) std::abort();
        if (c.fault != hd::CourtyardFault::None && c.messages.empty()) std::abort();
        region = hd::CourtyardRegion(c);
        if ((c.unknown || c.contours.empty()) && !region.empty()) std::abort();
    }
    if (hd::courtyard_marker(fp[0], fp[1], 0) && !r[0].squared_distance(r[1], 0)) std::abort();
    const std::int64_t wide = std::llround(8 * step), limit = b.small(200) * wide / 200;
    hd::Vec at;
    within(r[0].squared_distance(r[1], wide, &at), r[0].squared_distance(r[1], limit), limit);
    // The overlap has the same answer both ways, and none where the outlines are apart by more than
    // KiCad's triangles can differ from them.
    const hd::CourtyardOverlap one = hd::overlap_of(r[0], r[1], limit), other = hd::overlap_of(r[1], r[0], limit);
    if (one.known != other.known || one.d2.has_value() != other.d2.has_value() || (!one.known && one.d2)) std::abort();
    if (one.d2 && !r[0].squared_distance(r[1], limit + 200)) std::abort();
    const hd::Vec p{b.coord(step), b.coord(step)}, q{b.coord(step), b.coord(step)};
    const hd::kicad_int::P a{std::llround(p.x), std::llround(p.y)}, c{std::llround(q.x), std::llround(q.y)};
    for (const auto& region : r) {
        within(region.squared_distance(a, c, wide, &at), region.squared_distance(a, c, limit), limit);
        if (!region.contains(p)) continue;
        const hd::BBox& box = region.box();
        if (p.x < box.minx - 1 || p.x > box.maxx + 1 || p.y < box.miny - 1 || p.y > box.maxy + 1) std::abort();
    }
    return 0;
}
