// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's polygons for round shapes and their union (src/kicad_poly.hpp).
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>

#include "../src/kicad_poly.hpp"
#include "hd/polyset.hpp"

using namespace hd;
using namespace hd::kicad_poly;
using Catch::Approx;

namespace {

Ring box(double x0, double y0, double x1, double y1, int group = 0, bool hole = false) {
    return {{{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}, hole, group};
}

// Feed the same fractured outlines to the annular width tests as a custom pad.
Rings fractured(const Rings& rings) {
    PolySet paths;
    for (const auto& ring : rings) {
        polyset::Ring path;
        for (Vec v : ring.pts) path.push_back({static_cast<int>(v.x), static_cast<int>(v.y)});
        if (ring.hole) paths.back().holes.push_back(std::move(path));
        else paths.push_back({std::move(path), {}});
    }
    Rings result;
    for (const auto& path : polyset::fracture(std::move(paths))) {
        auto& pts = result.emplace_back().pts;
        for (auto v : path) pts.push_back({double(v.x), double(v.y)});
    }
    return result;
}

// The nearest and the farthest distance of a polygon's edges from a point.
std::pair<double, double> reach(const std::vector<Vec>& ring, Vec c) {
    double lo = 1e18, hi = 0;
    for (std::size_t i = 0; i < ring.size(); ++i) {
        lo = std::min(lo, closest_point_segment(c, ring[i], ring[(i + 1) % ring.size()]).dist);
        hi = std::max(hi, length(ring[i] - c));
    }
    return {lo, hi};
}

double area(const std::vector<Region::Cell>& cells) {
    double a = 0;
    for (const auto& c : cells) a += (c.y1 - c.y0) * ((c.r0 - c.l0) + (c.r1 - c.l1)) / 2;
    return a;
}

PadPrimitive line(Vec a, Vec b, double w) {
    PadPrimitive p;
    p.a = a;
    p.b = b;
    p.width = w;
    return p;
}

}  // namespace

TEST_CASE("kicad_poly: segment counts", "[kicad_poly]") {
    // acos(1 - 5000/500000) = 8.1096 degrees: 360 / 16.219 = 22.2.
    CHECK(segment_count(500000, 5000) == 22);
    CHECK(segment_count(500000, 5000, 90) == 6);  // 5.55
    CHECK(segment_count(500000, 5000, -90) == 6);
    CHECK(segment_count(10000, 5000) == 8);       // no step over 45 degrees
    CHECK(segment_count(1000, 5000) == 8);        // the error is more than the diameter
    CHECK(segment_count(0, 0) == 8);
    CHECK(segment_count(500000, 5000, 1) == 2);   // never fewer than 2
}

TEST_CASE("kicad_poly: circles have their error inside or outside", "[kicad_poly]") {
    const Vec c{1000, -2000};
    const auto in = circle(c, 500000, 5000, Error::Inside);
    CHECK(in.size() == 24);  // 22, made a multiple of 8
    CHECK(reach(in, c).second <= 500001);
    CHECK(reach(in, c).first >= 495000);
    const auto out = circle(c, 500000, 5000, Error::Outside);
    CHECK(reach(out, c).first >= 499998);
    CHECK(reach(out, c).second <= 505001);
    CHECK(circle(c, 1000, 5000, Error::Inside).size() == 8);
    CHECK(circle(c, 1000, 5000, Error::Inside, 16).size() == 16);
    // KiCad starts half a step from the x axis: 7.5 degrees, y up.
    CHECK(in[0].x == Approx(1000 + std::round(500000 * std::cos(7.5 * std::numbers::pi / 180))));
    CHECK(in[0].y == Approx(-2000 - std::round(500000 * std::sin(7.5 * std::numbers::pi / 180))));
}

TEST_CASE("kicad_poly: ovals are never wider than the segment", "[kicad_poly]") {
    for (Vec b : {Vec{1000000, 0}, Vec{-1000000, 0}, Vec{0, 1000000}, Vec{0, -1000000}, Vec{700000, 300000}, Vec{0, 0}}) {
        CAPTURE(b.x, b.y);
        const auto out = oval({}, b, 200000, 5000, Error::Outside);
        const auto in = oval({}, b, 200000, 5000, Error::Inside);
        const double len = length(b);
        for (const Vec p : out) {
            if (len > 0) CHECK(std::abs(cross(b, p)) / len <= 100001);
            CHECK(closest_point_segment(p, {}, b).dist <= 105001);
        }
        for (const Vec p : in) CHECK(closest_point_segment(p, {}, b).dist <= 100001);
        CHECK(rest_outside(in, out) != Rest::Some);  // (rounded corners can be outside, by less than 1 nm)
        CHECK(rest_outside(out, in) == Rest::Some);
    }
}

TEST_CASE("kicad_poly: arcs, almost straight arcs and degenerate arcs", "[kicad_poly]") {
    // A half circle of radius 1 mm, 0.2 mm wide, both ways round.
    for (double s : {1.0, -1.0}) {
        const Vec a{-1000000, 0}, m{0, s * 1000000}, b{1000000, 0};
        for (Error e : {Error::Inside, Error::Outside}) {
            const auto pts = arc(a, m, b, 200000, 5000, e);
            const double got = std::abs(doubled_area(pts)) / 2;
            const double want = std::numbers::pi * 1e6 * 2e5 + std::numbers::pi * 1e10;
            CHECK(got == Approx(want).epsilon(0.04));
            CHECK((e == Error::Outside ? got > want : got < want));
        }
    }
    // A bulge of 1 nm or less: an oval that much wider.
    CHECK(arc({0, 0}, {500000, 1}, {1000000, 0}, 200000, 5000, Error::Inside).size() == oval({0, 0}, {1000000, 0}, 200001, 5000, Error::Inside).size());
    // Wider than its radius: no inner side.
    CHECK(std::abs(doubled_area(arc({-100000, 0}, {0, 100000}, {100000, 0}, 400000, 5000, Error::Inside))) > 0);
    // Start and end the same: KiCad has no circle for it either.
    CHECK(arc({0, 0}, {500000, 0}, {0, 0}, 200000, 5000, Error::Inside).size() >= 8);
    // More than half a turn.
    const double r = 1000000, h = r * std::sqrt(0.5);
    const auto big = arc({-h, h}, {0, -r}, {h, h}, 20000, 500, Error::Inside);
    CHECK(std::abs(doubled_area(big)) / 2 == Approx(1.5 * std::numbers::pi * r * 20000).epsilon(0.05));
}

TEST_CASE("kicad_poly: graphics", "[kicad_poly]") {
    auto rings = [](const PadPrimitive& p, Error e = Error::Inside) {
        Rings r;
        graphic(p, 5000, e, 0, r);
        return r;
    };
    CHECK(rings(line({}, {1000000, 0}, 100000)).size() == 1);
    PadPrimitive c = line({}, {500000, 0}, 100000);
    c.kind = PadPrimitive::Kind::Circle;
    REQUIRE(rings(c).size() == 2);  // a ring
    CHECK(rings(c)[1].hole);
    CHECK(area(Region(rings(c)).cells()) == Approx(std::numbers::pi * 1e6 * 1e5).epsilon(0.1));
    c.filled = true;
    CHECK(rings(c).size() == 1);
    c.filled = false;
    c.width = 1000000;  // the line covers the centre
    CHECK(rings(c).size() == 1);
    PadPrimitive q = line({}, {1000000, 500000}, 0);
    q.kind = PadPrimitive::Kind::Rect;
    q.filled = true;
    CHECK(rings(q).size() == 1);
    q.width = 100000;
    CHECK(rings(q).size() == 5);
    q.filled = false;
    CHECK(rings(q).size() == 4);
    PadPrimitive y;
    y.kind = PadPrimitive::Kind::Poly;
    y.pts = {{0, 0}, {1000000, 0}};
    CHECK(rings(y).empty());  // two points are no polygon
    y.pts.push_back({0, 1000000});
    y.filled = true;
    CHECK(rings(y).size() == 1);
    y.width = 100000;
    REQUIRE(rings(y).size() == 1);  // the path moved out by half the width via ClipperOffset
    CHECK_FALSE(rings(y)[0].raw);
    const double around = 1e6 * (2 + std::numbers::sqrt2);
    CHECK(area(Region(rings(y)).cells()) == Approx(5e11 + around * 50000 + std::numbers::pi * 2.5e9).epsilon(0.002));
    CHECK(area(Region(rings(y, Error::Outside)).cells()) == Approx(5e11 + around * 55000 + std::numbers::pi * 3.025e9).epsilon(0.002));
    y.width = 1;  // sub-nanometre half width falls back to grown()
    CHECK(rings(y)[0].raw);
    y.width = 100000;
    y.filled = false;
    CHECK(rings(y).size() == 3);
    y.chords = {{0, 0}, {1000000, 0}, {1000000, 1000000}, {0, 1000000}};  // KiCad's corners, where there are arcs
    CHECK(rings(y).size() == 4);
    PadPrimitive a = line({}, {1000000, 0}, 100000);
    a.kind = PadPrimitive::Kind::Arc;
    a.mid = {500000, 500000};
    CHECK(rings(a).size() == 1);
}

TEST_CASE("kicad_poly: an arc in a polygon's outline", "[kicad_poly]") {
    const double r = 500000;
    auto chords = [](Vec s, Vec m, Vec e) {
        std::vector<Vec> out;
        append_arc(out, s, m, e);
        return out;
    };
    for (double side : {1.0, -1.0}) {
        const auto pts = chords({r, 0}, {0, side * r}, {-r, 0});
        REQUIRE(pts.size() == 27);  // 25 corners, 7.2 degrees apart, and the ends
        CHECK((pts.front().x == r && pts.back().x == -r));
        for (std::size_t i = 1; i + 1 < pts.size(); ++i) {
            CHECK(length(pts[i]) == Approx(r + 494).margin(1));  // half of the error outside
            CHECK(pts[i].y * side > 0);
        }
    }
    // The middle point can be anywhere on the arc: 270 degrees here, with the point near one end.
    const double a = 10 * std::numbers::pi / 180;
    const auto most = chords({r, 0}, {std::round(r * std::cos(a)), std::round(r * std::sin(a))}, {0, -r});
    CHECK(most.size() > 35);
    CHECK(std::any_of(most.begin(), most.end(), [&](Vec p) { return p.x < -r * 0.9; }));
    CHECK(chords({0, 0}, {r, 0}, {0, 0}).size() > 20);                   // the ends the same: a circle
    CHECK(chords({0, 0}, {r, 0}, {2 * r, 0}).size() == 2);               // straight
    CHECK(chords({0, 0}, {r, 400}, {2 * r, 0}).size() == 2);             // and almost straight
    CHECK(chords({0, 0}, {100, 100}, {200, 0}).size() == 2);             // smaller than the error
}

TEST_CASE("kicad_poly: the arc KiCad makes from three points", "[kicad_poly]") {
    const double r = 1000000, h = std::round(r * std::sqrt(0.5));
    auto at = [&](double deg) { return Vec{std::round(r * std::cos(deg * std::numbers::pi / 180)), std::round(r * std::sin(deg * std::numbers::pi / 180))}; };
    Vec mid = at(45);
    CHECK(shape_arc({r, 0}, mid, {0, r}));
    CHECK(mid.x == at(45).x);
    mid = at(5);  // away from the middle, but near enough: kept
    CHECK(shape_arc({r, 0}, mid, {0, r}));
    CHECK(mid.y == at(5).y);
    mid = at(10);  // 270 degrees with the point near one end: KiCad draws the other 90
    CHECK(shape_arc({r, 0}, mid, {0, -r}));
    CHECK(mid.x == Approx(h).margin(3));
    CHECK(mid.y == Approx(-h).margin(3));
    mid = at(-45);  // the other direction
    CHECK(shape_arc({r, 0}, mid, {0, -r}));
    CHECK(mid.y == at(-45).y);
    mid = {r, 0};
    CHECK_FALSE(shape_arc({0, 0}, mid, {2 * r, 0}));
    mid = {r, 1e-3};  // a centre that KiCad can't hold
    CHECK_FALSE(shape_arc({0, 0}, mid, {2 * r, 0}));
}

TEST_CASE("kicad_poly: a grown polygon keeps the parts that turn its way", "[kicad_poly]") {
    const std::vector<Vec> bow{{0, 0}, {300000, 300000}, {300000, 0}, {0, 100000}};
    for (bool reversed : {false, true}) {
        std::vector<Vec> path = bow;
        if (reversed) std::reverse(path.begin(), path.end());
        const Rings r{{grown(path, 1000, 5000), false, 0, true}};
        CHECK(contains(r, {200000, 100000}));
        CHECK_FALSE(contains(r, {20000, 50000}));  // the small part turns the other way
        CHECK(Region(r).components() == 3);  // with two specks of 2 um at the crossing, as Clipper2 has them
        CHECK(area(Region(r).cells()) == Approx(33.75e9 + 855e3 * 1000).epsilon(0.002));
    }
    // An inside corner: the path crosses itself there, and the area doesn't.
    const Rings notch{{grown({{0, 0}, {300000, 0}, {300000, 300000}, {150000, 150000}, {0, 300000}, {0, 0}}, 10000, 5000), false, 0, true}};
    CHECK(contains(notch, {150000, 155000}));
    CHECK_FALSE(contains(notch, {150000, 170000}));
    CHECK(contains(notch, {-9000, 100000}));
    CHECK(Region(notch).components() == 1);
    // It counts as one ring in its group, and joins with others.
    Rings both = notch;
    both.push_back(box(300000, 0, 400000, 100000));
    CHECK(Region(both).components() == 1);
    CHECK(grown({{0, 0}, {10, 0}, {0, 10}}, 0.4, 5000).size() == 3);  // nothing to add
    CHECK(grown({{5, 5}, {5, 5}}, 1000, 5000).size() == 1);
}

TEST_CASE("kicad_poly: pad shapes", "[kicad_poly]") {
    PadGeom g;
    g.size = {1000000, 600000};
    auto pts = [&](Vec pos = {}, double angle = 0) {
        const Rings r = pad(g, pos, angle, 5000);
        return r.empty() ? std::vector<Vec>{} : r[0].pts;
    };
    g.shape = PadShapeKind::Circle;
    CHECK(pts().size() == 24);
    g.shape = PadShapeKind::Oval;
    CHECK(std::abs(doubled_area(pts())) / 2 == Approx(std::numbers::pi * 9e10 + 4e5 * 6e5).epsilon(0.02));
    g.shape = PadShapeKind::Rect;
    CHECK(std::abs(doubled_area(pts({5, 5}, 30))) / 2 == Approx(6e11).epsilon(1e-5));
    g.offset = {100000, 0};
    CHECK(contains(pad(g, {}, 90, 5000), {0, -599999}));  // the offset turns with the pad
    CHECK_FALSE(contains(pad(g, {}, 90, 5000), {0, 500000}));
    g.offset = {};
    g.shape = PadShapeKind::Trapezoid;
    g.delta = {0, 200000};
    CHECK(std::abs(doubled_area(pts())) / 2 == Approx(6e11).epsilon(1e-5));
    CHECK(contains(pad(g, {}, 0, 5000), {-590000, 299000}));
    CHECK_FALSE(contains(pad(g, {}, 0, 5000), {-590000, -299000}));
    g.shape = PadShapeKind::RoundRect;
    g.rratio = 0.25;
    CHECK(std::abs(doubled_area(pts())) / 2 == Approx(6e11 - (4 - std::numbers::pi) * 2.25e10).epsilon(0.005));
    CHECK_FALSE(contains(pad(g, {}, 0, 5000), {-499000, -299000}));
    g.shape = PadShapeKind::ChamferedRect;
    g.rratio = 0;
    g.chamfer_ratio = 0.5;
    g.chamfers = 15;  // the two cuts of a short side meet in one corner
    CHECK(pts().size() == 6);
    CHECK(std::abs(doubled_area(pts())) / 2 == Approx(6e11 - 4 * 4.5e10).epsilon(1e-5));
    g.chamfers = 1;
    CHECK(pts().size() == 5);
    g.chamfer_ratio = 0;
    CHECK(pts().size() == 4);
    g.chamfers = 9;
    g.chamfer_ratio = 0.2;
    g.rratio = 0.2;
    CHECK(std::abs(doubled_area(pts())) / 2 == Approx(6e11 - 1.44e10 - (4 - std::numbers::pi) * 2 * 1.44e10 / 4 * 1).epsilon(0.02));
    g.shape = PadShapeKind::Custom;
    g.anchor = PadShapeKind::Rect;
    PadPrimitive proxy = line({}, {1000000, 0}, 1000);
    proxy.proxy = true;
    g.primitives = {line({}, {1000000, 0}, 100000), proxy};
    const Rings r = pad(g, {}, 0, 5000);
    REQUIRE(r.size() == 2);  // the proxy is not copper
    CHECK(r[0].group == 0);
    CHECK(r[1].group == 1);
    g.anchor = PadShapeKind::Circle;
    CHECK(pad(g, {}, 0, 5000)[0].pts.size() == 24);
}

TEST_CASE("kicad_poly: a union's separate parts", "[kicad_poly]") {
    auto parts = [](const Rings& r) { return Region(r).components(); };
    CHECK(parts({}) == 0);
    CHECK(parts({box(0, 0, 100, 100)}) == 1);
    CHECK(parts({box(0, 0, 100, 100), box(50, 50, 200, 200)}) == 1);
    CHECK(parts({box(0, 0, 100, 100), box(100, 0, 200, 100)}) == 1);      // a shared side
    CHECK(parts({box(0, 0, 100, 100), box(0, 100, 100, 200)}) == 1);
    CHECK(parts({box(0, 0, 100, 100), box(99, 100, 200, 200)}) == 1);     // 1 nm of it
    CHECK(parts({box(0, 0, 100, 100), box(100, 100, 200, 200)}) == 2);    // only a corner
    CHECK(parts({box(0, 0, 100, 100), box(101, 0, 200, 100)}) == 2);      // 1 nm apart
    CHECK(parts({box(0, 0, 100, 100), box(0, 101, 100, 200)}) == 2);
    CHECK(parts({{{{0, 0}, {100, 100}, {100, 0}, {0, 100}}, false, 0}}) == 2);  // a bow tie
    // A cross, a diagonal crossing between corners, and parts joined further up.
    CHECK(parts({box(0, 40, 100, 60), box(40, 0, 60, 100)}) == 1);
    CHECK(parts({{{{0, 0}, {10, 0}, {100, 90}, {100, 100}}, false, 0}, {{{0, 100}, {0, 90}, {90, 0}, {100, 0}}, false, 0}}) == 1);
    CHECK(parts({box(0, 0, 10, 50), box(90, 0, 100, 50), box(0, 50, 100, 60)}) == 1);
    // No area: nothing.
    CHECK(parts({{{{0, 0}, {100, 0}, {50, 0}}, false, 0}, box(5, 0, 5, 100)}) == 0);
    // The direction of a ring doesn't matter; opposite rings don't cancel.
    Ring other = box(50, 0, 150, 100);
    std::reverse(other.pts.begin(), other.pts.end());
    CHECK(area(Region({box(0, 0, 100, 100), other}).cells()) == Approx(15000));
    // A hole takes copper away in its own group only.
    CHECK(area(Region({box(0, 0, 100, 100), box(20, 20, 80, 80, 0, true)}).cells()) == Approx(6400));
    CHECK(area(Region({box(0, 0, 100, 100, 1), box(20, 20, 80, 80, 1, true), box(10, 10, 90, 90, 0)}).cells()) == Approx(10000));
    // An island in a hole is a part of its own.
    CHECK(parts({box(0, 0, 100, 100), box(20, 20, 80, 80, 0, true), box(40, 40, 60, 60)}) == 2);
}

TEST_CASE("kicad_poly: too much work gives an incomplete region, not a wrong one", "[kicad_poly]") {
    Rings many;
    for (int i = 0; i < 60; ++i) {
        many.push_back({{{0, i * 10.0}, {1000, 1000 - i * 11.0}, {1000, 1005 - i * 11.0}, {0, i * 10.0 + 5}}, false, 0});
    }
    CHECK(Region(many).complete());
    CHECK(Region(many).components() >= 1);
    for (std::size_t limit : {std::size_t{100}, std::size_t{20000}}) {
        const Region cut(many, limit);
        CHECK_FALSE(cut.complete());
        CHECK(cut.components() == 0);
        CHECK(cut.cells().empty());
    }
}

TEST_CASE("kicad_poly: remove each negative offset loop before joining drawings", "[kicad_poly]") {
    // The top triangle has negative winding. A separate drawing in it
    // must survive the union and stay separate from the lower triangle.
    const Ring crossed{{{0, 0}, {100, 100}, {0, 100}, {100, 0}}, false, 0, true};
    const auto outlines = tie_outlines({crossed, box(40, 5, 60, 15)});
    REQUIRE(outlines.size() == 2);
    auto covered = [&](Vec p) { return outlines[0].contains(p) || outlines[1].contains(p); };
    CHECK(covered({50, 90}));
    CHECK(covered({50, 10}));
    CHECK_FALSE(covered({50, 30}));
}

TEST_CASE("kicad_poly: an outline fills its holes, and has a nearest point", "[kicad_poly]") {
    const Region ring({box(0, 0, 100, 100), box(20, 20, 80, 80, 0, true), box(40, 40, 60, 60)});
    CHECK(area(ring.outline(0)) == Approx(10000));
    CHECK(area(ring.outline(1)) == Approx(400));
    CHECK(ring.outline(2).empty());
    // A hole that is open to the outside is not filled.
    CHECK(area(Region({box(0, 0, 100, 100), box(20, 20, 80, 100, 0, true)}).outline(0)) == Approx(5200));
    CHECK(area(Region({box(0, 0, 100, 20), box(0, 0, 20, 100), box(80, 0, 100, 100), box(0, 80, 40, 100), box(60, 80, 100, 100)}).outline(0)) ==
          Approx(10000 - 3600 - 400));
    auto near = [](const Rings& r, Vec p) { return nearest_on_outline(tie_outlines(r).at(0), p); };
    const Rings square{box(0, 0, 100, 100), box(20, 20, 80, 80, 0, true)};
    CHECK(near(square, {50, 50}).y == 100);  // first edge after Simplify
    CHECK(near(square, {45, 10}).y == 0);
    CHECK(near(square, {50, 200}).y == 100);
    CHECK(near(square, {30, 50}).x == 0);  // not the hole's side
    CHECK(near(square, {130, 50}).x == 100);
    const Rings step{box(0, 0, 100, 50), box(0, 50, 50, 100)};
    CHECK(near(step, {80, 60}).y == 50);
    CHECK(near(step, {80, 60}).x == 80);
    CHECK(near(step, {20, 45}).x == 0);  // the line between the two boxes is no edge
}

TEST_CASE("kicad_poly: the sides of a union, and the ring round a hole", "[kicad_poly]") {
    auto edge = [](const Rings& r) {
        double sum = 0;
        for (const auto& [a, b] : Region(r).sides()) sum += length(b - a);
        return sum;
    };
    CHECK(edge({box(0, 0, 100, 100), box(20, 20, 80, 80, 0, true)}) == Approx(400 + 240));
    CHECK(edge({box(0, 0, 100, 100), box(50, 50, 150, 150)}) == Approx(600));  // no side inside the other box
    CHECK(edge({box(0, 0, 100, 100), box(100, 0, 200, 100)}) == Approx(600));  // nor where two boxes meet
    CHECK(Region({}).sides().empty());

    const Rings square{box(-1000, -1000, 1000, 1000)};
    CHECK(annulus(square, {0, 0}, {0, 0}, 600) == Approx(400));
    CHECK(annulus(square, {100, 0}, {100, 0}, 600) == Approx(300));
    CHECK(annulus(square, {-200, 0}, {200, 0}, 600) == Approx(200));
    CHECK(annulus(square, {0, 0}, {0, 0}, 1300) == Approx(300));  // the hole comes out on every side
    CHECK(annulus(fractured({square[0], box(300, -10, 320, 10, 0, true)}), {0, 0}, {0, 0}, 600) == Approx(280));
    // The cut that joins a hole to the outline is a side too: here from (0, 1000) to (3000, 1000).
    const Rings holed{box(0, 0, 8000, 5000), box(3000, 1000, 5000, 1500, 0, true)};
    CHECK(annulus(fractured(holed), {1500, 2000}, {1500, 2000}, 500) == Approx(0));
    CHECK(annulus(fractured(holed), {1500, 2600}, {1500, 2600}, 1000) == Approx(100));
    // One polygon is not joined with itself: a trapezoid that crosses itself keeps its long sides
    // (kicad-cli gives 0.2650 mm for a pad with these corners and a 1 mm hole).
    const Rings crossed{{{{-765000, -745000}, {765000, 245000}, {765000, -245000}, {-765000, 745000}}, false, 0}};
    CHECK(annulus(crossed, {0, 0}, {0, 0}, 500000) == Approx(265000));
}

TEST_CASE("kicad_poly: the cut from a hole to the outline", "[kicad_poly]") {
    using Cuts = std::vector<std::pair<std::pair<double, double>, std::pair<double, double>>>;
    auto cuts = [](const Rings& r) {
        Cuts out;
        // Each cut occurs twice in the same outline, in opposite directions.
        for (const auto& ring : fractured(r)) {
            const auto& pts = ring.pts;
            for (std::size_t i = 0; i < pts.size(); ++i) {
                const Vec p = pts[i], q = pts[(i + 1) % pts.size()];
                if (p.y != q.y || p.x >= q.x) continue;
                for (std::size_t j = 0; j < pts.size(); ++j) {
                    const Vec a = pts[j], b = pts[(j + 1) % pts.size()];
                    if (a.x == q.x && a.y == q.y && b.x == p.x && b.y == p.y)
                        out.push_back({{p.x, p.y}, {q.x, q.y}});
                }
            }
        }
        std::sort(out.begin(), out.end());
        return out;
    };
    const Ring out = box(0, 0, 100, 100);
    CHECK(cuts({out}).empty());
    CHECK(cuts({}).empty());
    CHECK(cuts({out, box(20, 20, 80, 100, 0, true)}).empty());  // open to the outside
    // Clipper starts a hole's corners after its top one, so an upright left side that starts at
    // the top is cut at its lower end.
    CHECK(cuts({out, box(20, 20, 80, 80, 0, true)}) == Cuts{{{0, 80}, {20, 80}}});
    CHECK(cuts({out, {{{20, 30}, {50, 20}, {80, 80}, {20, 80}}, true, 0}}) == Cuts{{{0, 30}, {20, 30}}});
    CHECK(cuts({out, {{{20, 50}, {50, 20}, {80, 80}}, true, 0}}) == Cuts{{{0, 50}, {20, 50}}});
    CHECK(cuts({out, {{{20, 20}, {80, 20}, {80, 80}}, true, 0}}) == Cuts{{{0, 20}, {20, 20}}});  // one corner only
    // Two upright parts of the left side: the first corner after the top one.
    CHECK(cuts({out, {{{20, 20}, {80, 20}, {80, 80}, {20, 80}, {20, 60}, {40, 50}, {20, 40}}, true, 0}}) == Cuts{{{0, 40}, {20, 40}}});
    // The corners of other shapes on the same side are no corners of the hole.
    CHECK(cuts({out, box(20, 20, 80, 80, 0, true), box(90, 40, 95, 50)}) == Cuts{{{0, 80}, {20, 80}}});
    // The nearest side on the left can be another hole's, and an island has its own cut.
    CHECK(cuts({out, box(10, 10, 20, 90, 0, true), box(40, 30, 60, 50, 0, true)}) == Cuts{{{0, 90}, {10, 90}}, {{20, 50}, {40, 50}}});
    CHECK(cuts({out, box(10, 10, 90, 90, 0, true), box(20, 20, 80, 80), box(30, 30, 70, 70, 0, true)}) ==
          Cuts{{{0, 90}, {10, 90}}, {{20, 70}, {30, 70}}});
}

TEST_CASE("kicad_poly: contains counts a point near a turned side as KiCad does", "[kicad_poly]") {
    const Rings turned{{{{0, 0}, {1000, 1}, {1000, 500}, {0, 500}}, false, 0}};
    CHECK(contains(turned, {500, 0}));   // half a nm outside: on the side in whole nm
    CHECK(contains(turned, {500, 1}));
    CHECK_FALSE(contains(turned, {500, -1}));
    CHECK_FALSE(contains(turned, {-1, 200}));
}

TEST_CASE("kicad_poly: an arc from its ends and centre", "[kicad_poly]") {
    const double h = std::round(1000000 * std::sqrt(0.5));
    for (double side : {1.0, -1.0}) {
        CAPTURE(side);
        const Vec mid{h, side * h};
        const Arc a = ends_arc(drawn_arc({1000000, 0}, mid, {-1000000, 0}));
        CHECK(length(a.c) < 3);
        CHECK(a.r == Approx(1000000).margin(3));
        CHECK(std::abs(a.sweep) == Approx(std::numbers::pi).margin(1e-5));
        CHECK(angle_in(a, {0, side * 1000000}));
        CHECK_FALSE(angle_in(a, {0, -side * 1000000}));
    }
}

TEST_CASE("kicad_poly: contains agrees with the region's cells", "[kicad_poly]") {
    std::mt19937 rng(11);
    auto pick = [&](int n) { return static_cast<double>(rng() % static_cast<unsigned>(n)); };
    for (int round = 0; round < 200; ++round) {
        Rings rings;
        for (int k = 0; k < 4; ++k) {
            Ring r;
            for (int i = 0; i < 5; ++i) r.pts.push_back({pick(200), pick(200)});
            r.group = k % 2;
            rings.push_back(r);
        }
        const Region region(rings);
        for (int i = 0; i < 20; ++i) {
            const Vec p{pick(200), pick(200)};
            bool in = false;
            double edge = 1e9;
            for (const auto& c : region.cells()) {
                if (p.y < c.y0 || p.y > c.y1) continue;
                const double t = (p.y - c.y0) / (c.y1 - c.y0);
                in = in || (p.x >= c.l0 + (c.l1 - c.l0) * t && p.x <= c.r0 + (c.r1 - c.r0) * t);
            }
            for (const auto& r : rings) edge = std::min(edge, reach(r.pts, p).first);
            if (edge < 1.5) continue;  // on an edge, to a nanometre: either answer
            CAPTURE(round, p.x, p.y);
            CHECK(contains(rings, p) == in);
        }
    }
    CHECK(contains({box(0, 0, 100, 100)}, {100, 50}));  // on the edge
}

TEST_CASE("kicad_poly: what a convex polygon leaves of a ring", "[kicad_poly]") {
    std::vector<Vec> hull = box(0, 0, 100, 100).pts;
    for (int way = 0; way < 2; ++way, std::reverse(hull.begin(), hull.end())) {
        CHECK(rest_outside(box(0, 0, 100, 50).pts, hull) == Rest::Nothing);
        CHECK(rest_outside(hull, hull) == Rest::Nothing);
        CHECK(rest_outside(box(0, 0, 101, 50).pts, hull) == Rest::Some);
        CHECK(rest_outside(box(0, -1, 100, 50).pts, hull) == Rest::Some);
        CHECK(rest_outside(box(-50, 20, 50, 60).pts, hull) == Rest::Some);
    }
    // No area: nothing to leave, and nothing taken away.
    CHECK(rest_outside({{0, 0}, {500, 0}}, hull) == Rest::Nothing);
    CHECK(rest_outside(box(0, 0, 100, 50).pts, {{0, 0}, {100, 0}, {200, 0}}) == Rest::Some);
    // Half a nm outside of a side that is almost level: Clipper's rounding decides.
    const std::vector<Vec> slant{{0, 0}, {1000, 1}, {1000, 500}, {0, 500}};
    CHECK(rest_outside({{500, 0}, {600, 100}, {400, 100}}, slant) == Rest::Unsure);
    CHECK(rest_outside({{500, 1}, {600, 100}, {400, 100}}, slant) == Rest::Nothing);
    CHECK(rest_outside({{500, -1}, {600, 100}, {400, 100}}, slant) == Rest::Some);
}

TEST_CASE("kicad_poly: islands inscribed in a hole match Clipper2 PolyTree ownership", "[kicad_poly]") {
    // Figure-eight: two squares touching at one vertex stay separate.
    CHECK(Region({box(0, 0, 100, 100), box(100, 100, 200, 200)}).components() == 2);
    // An island inside a hole whose vertices all lie on the hole boundary fails Clipper2's
    // Path2ContainsPath1(island, hole) check and does not add a second outline (seed 104062478).
    const Rings inscribed_diamond{
        box(0, 0, 200, 200),
        box(20, 20, 180, 180, 0, true),
        {{{100, 20}, {180, 100}, {100, 180}, {20, 100}}, false, 0},
    };
    CHECK(Region(inscribed_diamond).components() == 1);
    // Exhausting the work limit during the containment test leaves no partial result.
    for (std::size_t budget = 0; budget < 128; ++budget) {
        const Region r(inscribed_diamond, budget);
        CHECK(r.components() == (r.complete() ? 1 : 0));
        if (!r.complete()) CHECK(r.cells().empty());
    }
    const Rings inscribed_tri{
        box(0, 0, 200, 200),
        box(20, 20, 180, 180, 0, true),
        {{{100, 20}, {180, 150}, {20, 150}}, false, 0},
    };
    CHECK(Region(inscribed_tri).components() == 1);
    // Moving one vertex strictly inside the hole lets Clipper2 recognize the island (seed 159).
    const Rings partial_tri{
        box(0, 0, 200, 200),
        box(20, 20, 180, 180, 0, true),
        {{{100, 25}, {180, 150}, {20, 150}}, false, 0},
    };
    CHECK(Region(partial_tri).components() == 2);
    // A triangle touching the hole at only one vertex stays a separate outline.
    const Rings hanging_in_hole{
        box(0, 0, 200, 200),
        box(20, 20, 180, 180, 0, true),
        {{{100, 20}, {120, 80}, {80, 80}}, false, 0},
    };
    CHECK(Region(hanging_in_hole).components() == 2);
    // An isolated floating island inside a hole stays a separate outline.
    CHECK(Region({box(0, 0, 100, 100), box(20, 20, 80, 80, 0, true), box(40, 40, 60, 60)}).components() == 2);
}
