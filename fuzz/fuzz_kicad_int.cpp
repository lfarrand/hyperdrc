// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for KiCad's integer distances (src/kicad_int.hpp): any bytes become
// segments and points within a few millimetres. The portable 128-bit division agrees with the
// compiler's; a nearest point lies in its segment's box; the segment distance, and the
// intersection test of two segments with length, are symmetric; a squared distance is within 2 nm of the exact distance;
// and anything touching collides at a clearance of 1 nm. For the collisions of shapes
// (src/kicad_collide.hpp), the distance is near the exact one in either order.
//   build-fuzz/fuzz/fuzz_kicad_int
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include "hd/geometry.hpp"
#include "kicad_collide.hpp"
#include "hd/polygon.hpp"
#include "kicad_arc_collide.hpp"
#include "kicad_int.hpp"
#include "core_shape.hpp"
#include "kicad_arc.hpp"

namespace {
namespace ki = hd::kicad_int;

struct Bytes {
    const std::uint8_t* p;
    std::size_t n, i = 0;
    std::int64_t coord(std::int64_t scale) {  // +-32768 * scale nm
        if (i + 2 > n) return 0;
        std::int16_t v = static_cast<std::int16_t>(p[i] | (p[i + 1] << 8));
        i += 2;
        return v * scale;
    }
    std::uint64_t u64() {
        std::uint64_t v = 0;
        for (int k = 0; k < 8; ++k) v = (v << 8) | (i < n ? p[i++] : 0);
        return v;
    }
    int small(int m) { return i < n ? p[i++] % m : 0; }
};

double exact(ki::P a, ki::P b, ki::P c, ki::P d) {
    auto v = [](ki::P q) { return hd::Vec{static_cast<double>(q.x), static_cast<double>(q.y)}; };
    return hd::closest_segments(v(a), v(b), v(c), v(d)).dist;
}
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    Bytes b{data, size};
#if defined(__SIZEOF_INT128__)
    {
        __extension__ typedef unsigned __int128 u128;
        const std::uint64_t x = b.u64() >> 1, y = b.u64() >> 1;
        const std::uint64_t c = std::max(x, y) + 1 + b.u64() % 1000;  // the quotient fits
        const std::uint64_t add = c / 2;
        if (ki::mul_add_div_portable(x, y, add, c) != static_cast<std::uint64_t>((static_cast<u128>(x) * y + add) / c)) std::abort();
    }
#endif
    const std::int64_t scale = 1 + b.small(100);
    auto pt = [&] { return ki::P{b.coord(scale), b.coord(scale)}; };
    const ki::P a = pt(), c = pt();
    const ki::P bb = b.small(4) ? pt() : a, d = b.small(4) ? pt() : c;
    // Use the same coordinates for an arc against a segment, a disc or another arc.
    auto vec = [](ki::P p) { return hd::Vec{double(p.x), double(p.y)}; };
    hd::CoreShape x, y;
    x.a = vec(a);
    x.b = vec(bb);
    y.a = vec(c);
    y.b = vec(d);
    x.r = b.small(100) * 1000;
    y.r = b.small(100) * 1000;
    if (ki::hole_gap(x, y) != std::max(0.0, std::round(exact(a, a, c, c)) - x.r - y.r)) std::abort();
    x.curved = hd::make_kicad_arc(x.a, vec(pt()), x.b, x.arc);
    if (c == d) y.circle = true;
    else if (b.small(2)) y.curved = hd::make_kicad_arc(y.a, vec(pt()), y.b, y.arc);
    const double limit = 1000 * b.small(100);
    if (auto hit = ki::arc_collision(x, y, limit, limit)) {
        if (hit->actual < 0 || (hit->hit && hit->actual > limit)) std::abort();
    }
    const hd::Polygon triangle({{vec(a), vec(bb), vec(pt())}});
    const hd::Polygon box = hd::rect_polygon(vec(c), 2000, 4000, 0);
    hd::CoreShape poly;
    poly.poly = &triangle;
    poly.r = b.small(2) ? x.r : 0;
    if (b.small(2)) {
        y = {};
        y.poly = &box;
        y.rect = true;
        if (ki::arc_pad_position(x, y, limit)) {
            const auto hit = ki::collision(x, y, limit, limit);
            if (!hit || !hit->hit) std::abort();
        }
    }
    const double gap = hd::closest_cores(poly, y).dist - poly.r - y.r;
    const auto limit_hit = ki::collision(poly, y, gap, std::max(0.0, std::round(gap)));
    const auto reverse = ki::collision(y, poly, gap, std::max(0.0, std::round(gap)));
    if (limit_hit && reverse && (limit_hit->hit != reverse->hit || limit_hit->actual != reverse->actual)) std::abort();
    const ki::P n = ki::nearest_point(a, bb, c);
    if (n.x < std::min(a.x, bb.x) || n.x > std::max(a.x, bb.x) || n.y < std::min(a.y, bb.y) || n.y > std::max(a.y, bb.y)) std::abort();
    // (KiCad's own test isn't symmetric when one side is a point, and is never asked then:
    // SquaredDistance and Collide take points first.)
    if (!(a == bb) && !(c == d) && ki::intersects(a, bb, c, d) != ki::intersects(c, d, a, bb)) std::abort();
    const std::int64_t s1 = ki::squared_distance(a, bb, c, d), s2 = ki::squared_distance(c, d, a, bb);
    if (s1 != s2) std::abort();
    if (!(a == bb) && !(c == d) && ki::intersects(a, bb, c, d) && s1 != 0) std::abort();
    const double e = exact(a, bb, c, d);
    if (std::abs(std::sqrt(static_cast<double>(s1)) - e) > 2) std::abort();
    for (bool ca : {false, true})
        for (bool cb : {false, true}) {
            // A circle is a point: give it one.
            const ki::P a1 = ca ? a : bb, d1 = cb ? c : d;
            const std::int64_t q = ki::collide_squared(a, a1, ca, c, d1, cb);
            if (q < 0 || std::abs(std::sqrt(static_cast<double>(q)) - exact(a, a1, c, d1)) > 2) std::abort();
            const std::int64_t ha = b.small(50) * 1000, hb = b.small(50) * 1000;
            if (ki::touching(q, ha, hb) && !ki::collides(q, 1, ha, hb)) std::abort();
            if (ki::collides(q, 0, ha, hb) && !ki::touching(q, ha, hb) && q != 0) std::abort();
        }

    // Two shapes, each a circle, a wide segment, a rectangle or a triangle: any of them must be safe.
    auto solid = [&](ki::P p, ki::P q) {
        const std::int64_t size = 2 * (1 + b.small(100)) * 1000;
        switch (b.small(4)) {
            case 0: return ki::Solid::circle(p, size);
            case 1: return ki::Solid::segment(p, q, size);
            case 2: return ki::Solid::rect({std::min(p.x, q.x), std::min(p.y, q.y)}, {std::max(p.x, q.x), std::max(p.y, q.y)});
            default: return ki::Solid::simple({p, q, pt()});
        }
    };
    const ki::Solid s = solid(a, bb), t = solid(c, d);
    const std::int64_t clearance = b.small(200) * 1000;
    const auto st = ki::collide({s}, {t}, clearance), ts = ki::collide({t}, {s}, clearance);
    // For a circle in a rectangle KiCad gives the distance to the nearest side, less the radius.
    using Kind = ki::Solid::Kind;
    const bool rect_circle = (s.kind == Kind::Rect && t.kind == Kind::Circle) || (s.kind == Kind::Circle && t.kind == Kind::Rect);
    for (const auto& h : {st, ts})
        if (h && (h->actual < 0 || (!rect_circle && h->actual > clearance + 2))) std::abort();
    ki::collide_outline({a, bb, c, d}, s.kind == ki::Solid::Kind::Circle ? s : ki::Solid::segment(a, bb, 1000));
    auto round = [](const ki::Solid& x) { return x.kind == ki::Solid::Kind::Circle || x.kind == ki::Solid::Kind::Segment; };
    if (round(s) && round(t)) {
        const double half = static_cast<double>((s.kind == ki::Solid::Kind::Circle ? s.size : s.size / 2) + (t.kind == ki::Solid::Kind::Circle ? t.size : t.size / 2));
        const double gap = std::max(0.0, exact(s.a, s.b, t.a, t.b) - half);
        for (const auto& h : {st, ts}) {
            if (h ? std::abs(static_cast<double>(h->actual) - gap) > 3 : gap < static_cast<double>(clearance) - 3) std::abort();
        }
    }

    {
        // An arc through three of the points against a circle, a segment, a rectangle and an arc:
        // KiCad's test can miss an overlap, but finds none where the exact gap is more than its
        // rounding: that of the point where two circles cross is up to about sqrt(8 R) nm along the arc.
        auto v = [](ki::P q) { return hd::Vec{static_cast<double>(q.x), static_cast<double>(q.y)}; };
        const hd::Vec start = v(a), mid = v(bb), end = v(c), at = v(d);
        hd::Arc arc;
        if (!(a == bb) && !(bb == c) && !(a == c) && hd::make_arc(start, mid, end, arc) && arc.r < 1e8) {
            const double width = 2000.0 * b.small(100), r = 1000.0 * (1 + b.small(200));
            const hd::kicad_arc::ArcShape shape(start, mid, end, width);
            const double slack = 200 + std::sqrt(16 * arc.r);
            if (shape.meets_circle(at, r) && hd::closest_point_arc(at, arc).dist - width / 2 - r > slack) std::abort();
            const hd::Vec far = v(pt()), u = v(pt()), w = v(pt());
            // (KiCad takes an arc that is nearly a circle for a disc against a wider segment.)
            if (hd::length(start - end) > r && shape.meets_segment(at, far, r) && hd::closest_segment_arc(at, far, arc).dist - width / 2 - r > slack) std::abort();
            const hd::BBox box{std::min(at.x, far.x), std::min(at.y, far.y), std::max(at.x, far.x), std::max(at.y, far.y)};
            if (box.minx < box.maxx && box.miny < box.maxy && shape.meets_rect(box)) {
                const hd::Polygon rect({{{box.minx, box.miny}, {box.maxx, box.miny}, {box.maxx, box.maxy}, {box.minx, box.maxy}}});
                if (hd::closest_arc_polygon(arc, rect).dist - width / 2 > slack) std::abort();
            }
            hd::Arc other;
            if (hd::make_arc(at, u, w, other) && other.r < 1e8 && shape.meets_arc({at, u, w, 2 * r}) &&
                hd::closest_arcs(arc, other).dist - width / 2 - r > slack + std::sqrt(16 * other.r))
                std::abort();
        }
    }
    return 0;
}
