// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for the polygon kernel: any bytes become polygons (degenerate, repeated
// and self-intersecting rings included) and query shapes. Distances must be non-negative,
// their witness points must measure the distance, and a limited search must agree with a
// full one below the limit.
//   build-fuzz/fuzz/fuzz_geometry
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "hd/polygon.hpp"

namespace {
struct Bytes {
    const std::uint8_t* p;
    std::size_t n, i = 0;
    double coord() {  // a coordinate in a +-32768 nm box, on a whole nm
        if (i + 2 > n) return 0;
        std::int16_t v = static_cast<std::int16_t>(p[i] | (p[i + 1] << 8));
        i += 2;
        return v;
    }
    int small(int m) { return i < n ? p[i++] % m : 0; }
};

void check(const hd::Closest& c, double limit) {
    if (!(c.dist >= 0)) std::abort();
    if (std::isfinite(c.dist) && c.dist < limit && std::abs(hd::length(c.pa - c.pb) - c.dist) > 1e-6 * (1 + c.dist)) std::abort();
}
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    Bytes b{data, size};
    std::vector<std::vector<hd::Vec>> rings(1 + b.small(3));
    for (auto& r : rings) {
        int n = b.small(80);
        for (int k = 0; k < n; ++k) r.push_back({b.coord(), b.coord()});
    }
    hd::Polygon poly(rings);
    hd::Vec a{b.coord(), b.coord()}, m{b.coord(), b.coord()}, e{b.coord(), b.coord()};
    double limit = std::abs(b.coord());
    poly.contains(a);
    check(hd::closest_point_polygon(a, poly), hd::kNoLimit);
    check(hd::closest_segment_polygon(a, e, poly), hd::kNoLimit);
    hd::Closest full = hd::closest_segment_polygon(a, e, poly);
    hd::Closest lim = hd::closest_segment_polygon(a, e, poly, limit);
    if (full.dist < limit && std::abs(full.dist - lim.dist) > 1e-6) std::abort();
    if (full.dist >= limit && lim.dist < limit) std::abort();
    hd::Arc arc;
    if (hd::make_arc(a, m, e, arc)) check(hd::closest_arc_polygon(arc, poly), hd::kNoLimit);
    hd::Polygon other({{a, m, e}});
    check(hd::closest_polygons(poly, other), hd::kNoLimit);
    check(hd::closest_polygons(other, poly, limit), limit);
    return 0;
}
