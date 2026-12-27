// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Pad shapes in board coordinates. tests/kicad/check_pads.py compares the same code with KiCad
// itself on every demo board; these tests pin the cases one by one.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>

#include "hd/pad.hpp"

using namespace hd;
using Catch::Approx;

namespace {

constexpr double kMm = 1e6;

// Signed distance from p to the pad's copper: negative inside.
double sdist(const PadCopper& c, Vec p) {
    double best = std::numeric_limits<double>::infinity();
    for (const auto& part : c.parts) {
        double d;
        if (part.poly >= 0) {
            const Polygon& poly = c.polys[static_cast<std::size_t>(part.poly)];
            double edge = std::numeric_limits<double>::infinity();
            for (std::size_t i = 0; i < poly.edge_count(); ++i)
                edge = std::min(edge, closest_point_segment(p, poly.edge_a(i), poly.edge_b(i)).dist);
            d = (poly.contains(p) ? -edge : edge) - part.radius;
        } else if (part.curved) {
            d = closest_point_arc(p, part.geom).dist - part.radius;
        } else {
            d = closest_point_segment(p, part.a, part.b).dist - part.radius;
        }
        best = std::min(best, d);
    }
    return best;
}

bool inside(const PadCopper& c, double x, double y) { return sdist(c, {x * kMm, y * kMm}) < 0; }

PadGeom geom(PadShapeKind k, double w, double h) {
    PadGeom g;
    g.shape = k;
    g.size = {w * kMm, h * kMm};
    return g;
}

}  // namespace

TEST_CASE("half sizes truncate like KiCad's integers", "[pad]") {
    CHECK(half_of(1000001) == 500000);
    CHECK(half_of(-3) == -1);
    CHECK(half_of(0) == 0);
}

TEST_CASE("circle and oval pads", "[pad]") {
    PadCopper c = build_pad_copper(geom(PadShapeKind::Circle, 1, 2), {0, 0}, 0);  // a circle uses the width
    REQUIRE(c.parts.size() == 1);
    CHECK(c.parts[0].radius == 500000);
    CHECK(c.kind == PadShapeKind::Circle);
    CHECK(c.box.maxx == 500000);

    PadCopper o = build_pad_copper(geom(PadShapeKind::Oval, 2, 1), {0, 0}, 0);
    REQUIRE(o.parts.size() == 1);
    CHECK(o.parts[0].radius == 500000);
    CHECK(o.parts[0].a.x == -500000);
    CHECK(o.parts[0].b.x == 500000);
    CHECK(inside(o, 0.95, 0));
    CHECK_FALSE(inside(o, 0.95, 0.4));

    PadCopper turned = build_pad_copper(geom(PadShapeKind::Oval, 2, 1), {0, 0}, 90);  // long side now along y
    CHECK(inside(turned, 0, 0.95));
    CHECK_FALSE(inside(turned, 0.95, 0));

    PadCopper round = build_pad_copper(geom(PadShapeKind::Oval, 1.2, 1.2), {kMm, kMm}, 30);
    REQUIRE(round.parts.size() == 1);
    CHECK(round.parts[0].a.x == round.parts[0].b.x);
    CHECK(round.parts[0].radius == 600000);
}

TEST_CASE("rectangles at quarter turns, odd angles, and with an offset", "[pad]") {
    for (double angle : {0.0, 90.0, 180.0, 270.0, -90.0}) {
        PadCopper r = build_pad_copper(geom(PadShapeKind::Rect, 2, 1), {0, 0}, angle);
        bool wide = std::fmod(std::abs(angle), 180.0) == 0;
        CHECK(inside(r, wide ? 0.99 : 0.49, wide ? 0.49 : 0.99));
        CHECK_FALSE(inside(r, wide ? 0.49 : 0.99, wide ? 0.99 : 0.49));
        CHECK(r.box.maxx == Approx(wide ? kMm : 0.5 * kMm));
    }
    // 45 degrees: the corner (1, 0.5) turns to (cos45 + 0.5 sin45, 0.5 cos45 - sin45).
    PadCopper r45 = build_pad_copper(geom(PadShapeKind::Rect, 2, 1), {0, 0}, 45);
    double s = std::sqrt(0.5);
    CHECK(inside(r45, (1 + 0.5) * s - 0.01, (0.5 - 1) * s));
    CHECK_FALSE(inside(r45, 0.9, 0.4));

    // The copper is offset from the pad (the hole), and the offset turns with the pad.
    PadGeom g = geom(PadShapeKind::Rect, 1, 1);
    g.offset = {0.5 * kMm, 0};
    PadCopper off = build_pad_copper(g, {10 * kMm, 0}, 90);
    CHECK(inside(off, 10, -0.9));  // KiCad's rotation: +x goes to -y at 90 degrees
    CHECK_FALSE(inside(off, 10.6, 0));
}

TEST_CASE("trapezoids follow KiCad's corner formula", "[pad]") {
    PadGeom g = geom(PadShapeKind::Trapezoid, 2, 1);
    g.delta = {0.4 * kMm, 0};  // left side longer
    PadCopper t = build_pad_copper(g, {0, 0}, 0);
    REQUIRE(t.polys.size() == 1);
    CHECK(inside(t, -0.99, 0.69));
    CHECK_FALSE(inside(t, 0.99, 0.69));
    CHECK(inside(t, 0.99, 0.29));
    g.delta = {0, 0.2 * kMm};  // bottom wider
    PadCopper u = build_pad_copper(g, {0, 0}, 0);
    CHECK(inside(u, 1.09, 0.49));
    CHECK_FALSE(inside(u, 1.09, -0.49));
}

TEST_CASE("round rectangles are a core and a radius, and very round ones a circle", "[pad]") {
    PadGeom g = geom(PadShapeKind::RoundRect, 2, 1);
    g.rratio = 0.25;  // radius 0.25 mm
    PadCopper r = build_pad_copper(g, {0, 0}, 0);
    REQUIRE(r.parts.size() == 1);
    CHECK(r.parts[0].radius == 250000);
    CHECK(inside(r, 0.99, 0));
    CHECK_FALSE(inside(r, 0.99, 0.49));  // the corner is cut off by the radius
    CHECK(r.box.maxx == Approx(kMm));

    g = geom(PadShapeKind::RoundRect, 1, 1);
    g.rratio = 0.5;
    PadCopper c = build_pad_copper(g, {kMm, 0}, 0);
    REQUIRE(c.parts.size() == 1);
    CHECK(c.parts[0].poly < 0);
    CHECK(c.parts[0].radius == 500000);
}

TEST_CASE("chamfered rectangles cut the chosen corners and round the rest", "[pad]") {
    PadGeom g = geom(PadShapeKind::ChamferedRect, 2, 1);
    g.chamfer_ratio = 0.25;  // 0.25 mm of the 1 mm side
    g.chamfers = 1u | 8u;    // top left, bottom right
    PadCopper c = build_pad_copper(g, {0, 0}, 0);
    CHECK_FALSE(inside(c, -0.95, -0.45));
    CHECK_FALSE(inside(c, 0.95, 0.45));
    CHECK(inside(c, 0.95, -0.45));
    CHECK(inside(c, -0.95, 0.45));

    g.rratio = 0.2;  // the other corners get a 0.2 mm radius
    PadCopper r = build_pad_copper(g, {0, 0}, 0);
    CHECK(r.parts.size() == 3);  // the notched polygon and two corner circles
    CHECK_FALSE(inside(r, 0.98, -0.48));
    CHECK(inside(r, 0.79, -0.49));
    CHECK(inside(r, 0.99, -0.29));
    CHECK(inside(r, 0.9, -0.4));

    g.chamfer_ratio = 0;  // flags but no chamfer: square there
    PadCopper sq = build_pad_copper(g, {0, 0}, 0);
    CHECK(inside(sq, -0.99, -0.49));
    CHECK_FALSE(inside(sq, 0.99, -0.49));
}

TEST_CASE("custom pads: an arc whose middle point is not between its ends", "[pad]") {
    // KiCad measures distances from the arc that the ends and the centre give: here 6 degrees of
    // a circle of 14 mm, and not the other 354 (tools/parity_fuzz.py seed 166).
    PadGeom g = geom(PadShapeKind::Custom, 0.4, 0.4);
    PadPrimitive arc;
    arc.kind = PadPrimitive::Kind::Arc;
    arc.a = {-100000, 203175};
    arc.mid = {360000, 1150000};
    arc.b = {-600000, -1099476};
    arc.width = 100000;
    g.primitives = {arc};
    const PadCopper c = build_pad_copper(g, {}, 0);
    CHECK(c.box.minx == Approx(-650000).margin(3000));
    CHECK(c.box.maxx < 250000);
    CHECK(c.box.maxy < 270000);
}

TEST_CASE("custom pads: anchor plus primitives in the pad's frame", "[pad]") {
    PadGeom g = geom(PadShapeKind::Custom, 0.4, 0.4);
    g.anchor = PadShapeKind::Rect;
    PadPrimitive line;
    line.kind = PadPrimitive::Kind::Line;
    line.a = {0, 0};
    line.b = {2 * kMm, 0};
    line.width = 0.2 * kMm;
    PadPrimitive arc;
    arc.kind = PadPrimitive::Kind::Arc;
    arc.a = {0, -kMm};
    arc.mid = {kMm, 0};
    arc.b = {0, kMm};
    arc.width = 0.1 * kMm;
    PadPrimitive flat = arc;
    flat.mid = {0, 0};  // collinear: a straight line
    PadPrimitive disc;
    disc.kind = PadPrimitive::Kind::Circle;
    disc.a = {-2 * kMm, 0};
    disc.b = {-1.5 * kMm, 0};
    disc.filled = true;
    disc.width = 0.1 * kMm;
    PadPrimitive ring = disc;
    ring.a = {-4 * kMm, 0};
    ring.b = {-3.5 * kMm, 0};
    ring.filled = false;
    PadPrimitive rect;
    rect.kind = PadPrimitive::Kind::Rect;
    rect.a = {0, 2 * kMm};
    rect.b = {kMm, 3 * kMm};
    rect.filled = true;
    PadPrimitive frame = rect;
    frame.a = {0, 4 * kMm};
    frame.b = {kMm, 5 * kMm};
    frame.filled = false;
    frame.width = 0.1 * kMm;
    PadPrimitive poly;
    poly.kind = PadPrimitive::Kind::Poly;
    poly.pts = {{3 * kMm, -kMm}, {4 * kMm, -kMm}, {4 * kMm, kMm}};
    poly.filled = true;
    PadPrimitive outline = poly;
    outline.pts = {{6 * kMm, -kMm}, {7 * kMm, -kMm}, {7 * kMm, kMm}};
    outline.filled = false;
    outline.width = 0.1 * kMm;
    PadPrimitive empty;
    empty.kind = PadPrimitive::Kind::Poly;
    g.primitives = {line, arc, flat, disc, ring, rect, frame, poly, outline, empty};

    PadCopper c = build_pad_copper(g, {0, 0}, 0);
    CHECK(inside(c, 0.19, 0.19));   // anchor
    CHECK(inside(c, 1.9, 0.09));    // line
    CHECK(inside(c, 1.0, 0.04));    // arc's mid
    CHECK_FALSE(inside(c, -0.3, 0.9));
    CHECK(inside(c, -2.5, 0.1));    // filled disc, radius 0.5 + 0.05
    CHECK_FALSE(inside(c, -2.5, 0.3));
    CHECK(inside(c, -4.5, 0.0));    // on the ring
    CHECK_FALSE(inside(c, -4.0, 0.0));  // inside the ring is empty
    CHECK(inside(c, 0.5, 2.5));     // filled rect
    CHECK(inside(c, 0.0, 4.5));     // frame edge
    CHECK_FALSE(inside(c, 0.5, 4.5));   // frame middle
    CHECK(inside(c, 3.9, 0.5));     // filled triangle
    CHECK(inside(c, 7.0, 0.5));     // outline edge
    CHECK_FALSE(inside(c, 6.9, -0.5));  // outline middle

    // A circle anchor; the whole thing turned 90 degrees and moved.
    g.anchor = PadShapeKind::Circle;
    g.primitives = {line};
    PadCopper t = build_pad_copper(g, {10 * kMm, 10 * kMm}, 90);
    CHECK(inside(t, 10, 8.1));
    CHECK_FALSE(inside(t, 11.9, 10));
    CHECK(t.kind == PadShapeKind::Custom);
}

TEST_CASE("holes: round, slots, turned with the pad, not moved by the offset", "[pad]") {
    HoleShape r = build_pad_hole({0.8 * kMm, 0.8 * kMm}, false, {kMm, 2 * kMm}, 30);
    CHECK(r.a.x == kMm);
    CHECK(r.b.y == 2 * kMm);
    CHECK(r.radius == 400000);
    HoleShape s = build_pad_hole({2 * kMm, kMm}, true, {0, 0}, 0);
    CHECK(s.radius == 500000);
    CHECK(s.a.x == -500000);
    CHECK(s.b.x == 500000);
    HoleShape t = build_pad_hole({2 * kMm, kMm}, true, {0, 0}, 90);
    CHECK(t.a.y == Approx(500000));
    CHECK(t.b.y == Approx(-500000));
    HoleShape tall = build_pad_hole({kMm, 3 * kMm}, true, {0, 0}, 0);
    CHECK(tall.a.y == -kMm);
    CHECK(tall.radius == 500000);
}
