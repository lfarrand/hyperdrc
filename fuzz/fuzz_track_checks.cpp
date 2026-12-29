// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for KiCad's track angle, track length and pad polygons (src/track_checks.hpp,
// src/kicad_arc.hpp): any bytes become tracks and a pad within a few millimetres. A joint lies in
// the boxes of both tracks, is the same from both to 1 nm, and its angle is 0 to 180 degrees or not
// a number; a length is not negative, nor longer than a whole turn; and a point well inside or
// outside a pad's exact copper is inside or outside the polygon KiCad draws for it.
//   build-fuzz/fuzz/fuzz_track_checks
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <numbers>
#include <utility>

#include "hd/geometry.hpp"
#include "hd/pad.hpp"
#include "kicad_arc.hpp"
#include "track_checks.hpp"

namespace {

using hd::Vec;
using hd::kicad_int::P;

struct Bytes {
    const std::uint8_t* p;
    std::size_t n, i = 0;
    double coord(double scale) {  // +-32768 * scale nm
        if (i + 2 > n) return 0;
        const std::int16_t v = static_cast<std::int16_t>(p[i] | (p[i + 1] << 8));
        i += 2;
        return v * scale;
    }
    int small(int m) { return i < n ? p[i++] % m : 0; }
};

bool in_box(const hd::Track& t, P p) {
    const double x = static_cast<double>(p.x), y = static_cast<double>(p.y);
    return x >= std::min(t.a.x, t.b.x) - 1 && x <= std::max(t.a.x, t.b.x) + 1 && y >= std::min(t.a.y, t.b.y) - 1 &&
           y <= std::max(t.a.y, t.b.y) + 1;
}

// How deep a point is in the part of the exact copper that holds it best (negative: outside).
double depth(const hd::PadCopper& c, Vec p) {
    double best = -hd::kNoLimit;
    for (const hd::PadPart& part : c.parts) {
        double d = 0;
        if (part.poly >= 0) {
            const hd::Polygon& poly = c.polys[static_cast<std::size_t>(part.poly)];
            double edge = hd::kNoLimit;
            for (const auto& ring : poly.rings())
                for (std::size_t i = 0; i < ring.size(); ++i)
                    edge = std::min(edge, hd::closest_segments(p, p, ring[i], ring[(i + 1) % ring.size()]).dist);
            d = poly.contains(p) ? edge : -edge;
        } else {
            d = -hd::closest_segments(p, p, part.a, part.b).dist;
        }
        best = std::max(best, d + part.radius);
    }
    return best;
}

void joints(Bytes& b) {
    const double scale = 1 + b.small(100);
    auto pt = [&] { return Vec{b.coord(scale), b.coord(scale)}; };
    hd::Track s, t;
    s.a = pt();
    s.b = b.small(8) ? pt() : s.a;
    t.a = b.small(2) ? pt() : s.b;
    t.b = b.small(8) ? pt() : t.a;
    const auto st = hd::track_joint(s, t), ts = hd::track_joint(t, s);
    const bool lengths = (s.a.x != s.b.x || s.a.y != s.b.y) && (t.a.x != t.b.x || t.a.y != t.b.y);
    if (lengths && st.has_value() != ts.has_value()) std::abort();
    for (const auto& j : {st, ts}) {
        if (!j) continue;
        if (!in_box(s, j->at) || !in_box(t, j->at)) std::abort();
        if (!std::isnan(j->angle) && !(j->angle >= 0 && j->angle <= 180 + 1e-9)) std::abort();
    }
    if (lengths && st && (std::abs(st->at.x - ts->at.x) > 1 || std::abs(st->at.y - ts->at.y) > 1)) std::abort();

    // An arc through three points: its length is at least 0 and at most two half turns of its circle.
    const Vec mid = pt();
    if (!hd::kicad_straight_arc(s.a, mid, s.b)) {
        s.arc = true;
        s.mid = mid;
        const double r = hd::kicad_norm(s.a - hd::kicad_arc_center(s.a, mid, s.b));
        const double len = hd::track_length(s);
        if (!(len >= 0 && len <= 2 * std::numbers::pi * r + 1)) std::abort();
    }
}

void pads(Bytes& b) {
    hd::PadGeom g;
    g.shape = static_cast<hd::PadShapeKind>(b.small(6));  // all but custom
    g.size = {(1 + b.small(200)) * 10000.0 + b.small(3), (1 + b.small(200)) * 10000.0 + b.small(3)};
    const double shorter = std::min(g.size.x, g.size.y);
    if (b.small(2)) g.offset = {b.coord(20), b.coord(20)};
    if (g.shape == hd::PadShapeKind::Trapezoid) (b.small(2) ? g.delta.x : g.delta.y) = std::trunc((b.small(17) - 8) / 10.0 * shorter);
    g.rratio = b.small(51) / 100.0;
    g.chamfer_ratio = b.small(51) / 100.0;
    g.chamfers = static_cast<unsigned>(b.small(16));
    // The exact copper keeps the whole circle of a round corner, so a larger one would go past a chamfer.
    if (g.shape == hd::PadShapeKind::ChamferedRect) g.rratio = std::min(g.rratio, (1 - g.chamfer_ratio) / 1.5);
    const double turn = b.small(2) ? b.coord(1) / 100 : (b.small(4) - 2) * 90.0;
    const double max_error = b.small(2) ? 5000 : 500;
    hd::Pad pad;
    pad.at = {b.coord(100), b.coord(100)};
    pad.angle = turn;
    pad.copper.push_back(hd::build_pad_copper(g, pad.at, turn));
    // The outer polygon must contain the inner one. KiCad rounds the radius to 1 nm.
    if (const auto diameter = hd::pad_bounding_diameter(pad, max_error)) {
        if (!std::isfinite(*diameter) || *diameter < 0) std::abort();
        for (P p : hd::pad_polygon(pad.copper.front(), pad.at, turn, max_error))
            if (std::hypot(p.x - pad.at.x, p.y - pad.at.y) > *diameter / 2 + 1) std::abort();
    }
    // Use the inner and outer polygons of every generated pad shape.
    // A drill can cut through the edge or remove the ring entirely.
    {
        hd::Pad a = pad, other = pad;
        other.at = a.at + Vec{b.coord(20), b.coord(20)};
        a.oblong = other.oblong = b.small(2) != 0;
        a.drill = other.drill = {shorter / 2, a.oblong ? shorter / 3 : shorter / 2};
        const auto ring = hd::combined_pad_annulus(a, 0, {&other}, max_error);
        if (!ring || !std::isfinite(*ring) || *ring < 0) std::abort();
    }
    const Vec v = pad.at + Vec{b.coord(50), b.coord(50)};
    if (v.x == pad.at.x && v.y == pad.at.y) return;  // always a hit
    const hd::PadHit hit = hd::pad_hit(pad, {std::llround(v.x), std::llround(v.y)}, max_error);
    const double d = depth(pad.copper[0], v);
    if (d > 1.2 * max_error + 4 && hit != hd::PadHit::Yes) std::abort();
    if (d < -4 && hit != hd::PadHit::No) std::abort();
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    Bytes b{data, size};
    if (b.small(2)) joints(b);
    else pads(b);
    return 0;
}
