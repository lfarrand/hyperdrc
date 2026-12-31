// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for the polygon kernel and the area tests built on it: any bytes become
// polygons (degenerate, repeated and self-intersecting rings included) and query shapes.
// Distances must be non-negative, their witness points must measure the distance, a limited
// search must agree with a full one below the limit, and the area tests must agree with each
// other (a shape wholly inside an area overlaps it; one that overlaps it deeply overlaps it
// shallowly too). The same bytes also become a graphic of each shape: its copper must have a
// finite box that holds its points. Zone outlines (zone_outline.hpp) join them: the point two
// of them share must lie on both.
//   build-fuzz/fuzz/fuzz_geometry
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "areas.hpp"
#include "hd/graphic.hpp"
#include "hd/polygon.hpp"
#include "kicad_arc.hpp"
#include "zone_outline.hpp"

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
    const auto chords = hd::polygon_arc_points(a, m, e);
    const auto curve = hd::bezier_points(a, m, {b.coord(), b.coord()}, e, limit);
    for (const auto* points : {&chords, &curve})
        for (const auto& p : *points)
            if (!std::isfinite(p.x) || !std::isfinite(p.y)) std::abort();
    hd::Arc arc;
    if (hd::make_arc(a, m, e, arc)) check(hd::closest_arc_polygon(arc, poly), hd::kNoLimit);
    // KiCad's circle for the same points: a track's, and a graphic's.
    if (hd::make_kicad_arc(a, m, e, arc)) {
        if (!(arc.r >= 0) || !(arc.sweep > 0)) std::abort();
        check(hd::closest_arc_polygon(arc, poly), hd::kNoLimit);
    }
    const hd::ArcPoints q = hd::shape_arc_points(hd::drawn_arc(a, m, e));
    if (hd::make_kicad_arc(q.start, q.mid, q.end, arc)) check(hd::closest_arc_polygon(arc, poly), hd::kNoLimit);
    hd::Polygon other({{a, m, e}});
    check(hd::closest_polygons(poly, other), hd::kNoLimit);
    check(hd::closest_polygons(other, poly, limit), limit);

    // Area tests.
    hd::CoreShape s;
    s.a = a;
    s.b = e;
    s.r = std::abs(b.coord()) / 8;
    const double eps = b.small(4) * 50.0;
    if (!(hd::boundary_distance(s, poly) >= 0)) std::abort();
    const bool deep = hd::penetrates(s, poly, eps);
    if (deep && !hd::penetrates(s, poly, 0)) std::abort();
    if (hd::enclosed(s, poly) && s.r > 1 && !hd::penetrates(s, poly, 0)) std::abort();
    hd::track_overlaps(s, poly);
    hd::CoreShape o;
    o.poly = &other;
    hd::penetrates(o, poly, eps);
    hd::penetrates(other, poly, eps);
    hd::enclosed(other, poly);
    hd::enclosed(o, poly);
    // Zone outlines that intersect: the shared point lies on or in both, and an outline with any
    // copper meets itself.
    std::vector<hd::Vec> chain;
    hd::append_kicad_arc(chain, a, m, e);
    for (hd::Vec v : chain)
        if (!std::isfinite(v.x) || !std::isfinite(v.y)) std::abort();
    const hd::ZoneOutline za(rings), zb({chain, {a, e, b.small(2) ? m : a}});
    if (const auto at = hd::outlines_meet(za, zb))
        for (const hd::ZoneOutline* z : {&za, &zb})
            if (!z->covers(*at) && !(hd::closest_point_polygon(*at, z->polygon()).dist <= 1)) std::abort();
    hd::same_in_kicad(za, zb, false);
    if (!rings[0].empty() && za.covers(rings[0][0]) && !hd::outlines_meet(za, za)) std::abort();
    std::vector<hd::FpGraphic> g(rings.size());
    for (std::size_t k = 0; k < rings.size(); ++k) {
        g[k].kind = k % 2 ? "fp_poly" : "fp_line";
        g[k].pts = rings[k];
        if (!rings[k].empty()) {
            g[k].a = rings[k].front();
            g[k].b = rings[k].back();
        }
    }
    hd::Courtyard c = hd::build_courtyard(g);
    if (c.malformed && c.contours.fault == hd::CourtyardFault::Open && !c.empty()) std::abort();

    // Graphics.
    for (hd::GraphicShape shape : {hd::GraphicShape::Line, hd::GraphicShape::Arc, hd::GraphicShape::Circle, hd::GraphicShape::Rect,
                                   hd::GraphicShape::Poly, hd::GraphicShape::Curve}) {
        hd::GraphicGeom gg;
        gg.shape = shape;
        const hd::Vec d{b.coord(), b.coord()};
        switch (shape) {
            case hd::GraphicShape::Arc: gg.pts = {a, m, e}; break;
            case hd::GraphicShape::Curve: gg.pts = {a, m, d, e}; break;
            case hd::GraphicShape::Poly:
                for (hd::Vec v : rings[0]) hd::append_outline_point(gg.pts, v);
                hd::append_outline_arc(gg.pts, a, m, e, 1 + b.small(200));
                break;
            default: gg.pts = {a, e}; break;
        }
        gg.width = std::abs(b.coord());
        gg.corner_radius = std::abs(b.coord());
        gg.filled = b.small(2) == 1;
        hd::place_graphic(gg, d, b.small(8) * 45.0 + b.small(2) * 0.3);
        const hd::PadCopper copper = hd::build_graphic_copper(gg, 1 + b.small(200));
        if (copper.parts.empty()) continue;
        if (!(copper.box.minx <= copper.box.maxx && copper.box.miny <= copper.box.maxy) || !std::isfinite(copper.box.maxx - copper.box.minx) ||
            !std::isfinite(copper.box.maxy - copper.box.miny))
            std::abort();
        if (shape != hd::GraphicShape::Line && shape != hd::GraphicShape::Curve) continue;
        for (hd::Vec v : {gg.pts.front(), gg.pts.back()})
            if (v.x < copper.box.minx - 1 || v.x > copper.box.maxx + 1 || v.y < copper.box.miny - 1 || v.y > copper.box.maxy + 1) std::abort();
    }
    return 0;
}
