// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's shape arithmetic for the outline check (src/kicad_shapes.cpp): each value is
// worked by hand from the KiCad function it follows.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <random>

#include "../src/kicad_shapes.hpp"
#include "../src/outline.hpp"

using namespace hd;
using namespace hd::kicad_shapes;

namespace {
constexpr std::int64_t MM = 1000000;
P mm(double x, double y) { return {std::llround(x * 1e6), std::llround(y * 1e6)}; }
std::int64_t off(P a, P b) { return std::max(std::abs(a.x - b.x), std::abs(a.y - b.y)); }

Chain ring(std::initializer_list<P> pts) {
    Chain c;
    for (const P& p : pts) c.append(p);
    c.set_closed();
    return c;
}
}  // namespace

TEST_CASE("kicad shapes: rounding, angles and turning", "[kicad][outline]") {
    CHECK(kiround(0.5) == 1);
    CHECK(kiround(-0.5) == -1);
    CHECK(half_way({0, 0}, {1, -1}) == P{1, -1});  // VECTOR2I / 2 rounds away from zero
    CHECK(half_way({2, 3}, {4, 5}) == P{3, 4});
    CHECK(norm_int({3, 4}) == 5);
    CHECK(norm_int({-3 * MM, 4 * MM}) == 5 * MM);
    CHECK(normalized(-90) == 270);
    CHECK(normalized(720) == 0);
    CHECK(is_cardinal(-270));
    CHECK(!is_cardinal(45));
    // KiCad's y axis points down: a positive angle turns anticlockwise on the screen.
    CHECK(rotate({10, 0}, 90) == P{0, -10});
    CHECK(rotate({10, 0}, 180) == P{-10, 0});
    CHECK(rotate({10, 0}, 270) == P{0, 10});
    CHECK(rotate({12, 5}, {2, 5}, 90) == P{2, -5});
    CHECK(off(rotate({10 * MM, 0}, 30), mm(8.6602540, -5)) <= 1);
}

TEST_CASE("kicad shapes: coordinates out of range are refused", "[kicad][outline]") {
    CHECK_NOTHROW(require_in_range({kMaxCoord, -kMaxCoord}));
    CHECK_THROWS_AS(require_in_range({kMaxCoord + 1, 0}), Unsupported);
    CHECK_THROWS_AS(require_in_range({0, -kMaxCoord - 1}), Unsupported);
}

TEST_CASE("kicad shapes: segments that meet", "[kicad][outline]") {
    CHECK(intersect({0, 0}, {10, 10}, {0, 10}, {10, 0}, false) == P{5, 5});
    CHECK(!intersect({0, 0}, {10, 0}, {0, 1}, {10, 1}, false));
    CHECK(intersect({0, 0}, {10, 0}, {10, 0}, {10, 10}, false) == P{10, 0});  // a shared end
    CHECK(!intersect({0, 0}, {10, 0}, {10, 0}, {10, 10}, true));
}

TEST_CASE("kicad shapes: arcs", "[kicad][outline]") {
    const P s = mm(10, 0), m = mm(0, 10), e = mm(-10, 0);
    CHECK(arc_centre(s, m, e) == P{0, 0});
    CHECK(kicad_shapes::is_straight_arc({0, 0}, {5, 0}, {10, 0}));
    CHECK(!kicad_shapes::is_straight_arc(s, m, e));
    const ShapeArc a = ShapeArc::through(s, m, e, 100000);
    CHECK(a.centre == P{0, 0});
    CHECK(std::abs(std::abs(a.central_angle()) - 180) < 1e-6);
    CHECK(a.slice_contains(mm(0, 5)));
    CHECK(!a.slice_contains(mm(0, -5)));
    const Box b = a.box();
    CHECK(b.contains(mm(0, 10.05)));
    CHECK(!b.contains(mm(0, -1)));
    for (const int error : {5000, 50000}) {
        const auto pts = arc_polyline(a, error);
        REQUIRE(pts.size() > 4);
        CHECK(pts.front() == s);
        CHECK(pts.back() == e);
        for (std::size_t i = 1; i < pts.size(); ++i) {
            const P h = half_way(pts[i - 1], pts[i]);
            CHECK(std::abs(norm(h) - 10 * MM) <= error + 5);
        }
    }
    CHECK(arc_polyline(a, 5000).size() > arc_polyline(a, 50000).size());
    const ShapeArc full = ShapeArc::about({0, 0}, mm(1, 0), 360, 0);
    CHECK(std::abs(std::abs(full.central_angle()) - 360) < 1e-6);
    CHECK(full.slice_contains(mm(-1, -1)));
    const Box half = arc_box({}, s, 180, 100000);
    CHECK(half.lo == b.lo);
    CHECK(half.hi == b.hi);
    // A 349 nm chord. Its rounded middle point lies on the chord.
    const Box tiny = arc_box(mm(25, 5), mm(27, 5), 0.01, 200000);
    CHECK(tiny.lo == P{26899999, 4899999});
    CHECK(tiny.hi == P{27100001, 5100350});
    CHECK_THROWS_AS(ShapeArc::about(mm(25, 5), mm(27, 5), 0.01, 200000), Unsupported);
    const Part chord = Part::outline_arc(mm(25, 5), mm(27, 7), 0.01, 200000);
    REQUIRE(chord.kind == Part::Kind::Segment);
    CHECK(chord.a == mm(27, 7));
    CHECK(chord.b == P{26999651, 7000349});
    CHECK(chord.width == 200000);
    CHECK(Part::outline_arc({}, s, 180, 0).kind == Part::Kind::Arc);
    CHECK(Part::outline_arc({}, s, 360, 0).kind == Part::Kind::Arc);
}

TEST_CASE("kicad shapes: curves", "[kicad][outline]") {
    const auto flat = bezier_polyline(mm(0, 0), mm(1, 0), mm(2, 0), mm(3, 0), 5000);
    CHECK(flat.front() == P{0, 0});
    CHECK(flat.back() == mm(3, 0));
    CHECK(std::all_of(flat.begin(), flat.end(), [](P p) { return p.y == 0; }));
    const auto bent = bezier_polyline(mm(0, 0), mm(0, 10), mm(10, 10), mm(10, 0), 5000);
    CHECK(bent.size() > 4);
    CHECK(bent.front() == P{0, 0});
    CHECK(bent.back() == mm(10, 0));
    // The curve's top is at t = 1/2: 3/4 of the control points' height.
    std::int64_t top = 0;
    for (const P& p : bent) top = std::max(top, p.y);
    CHECK(std::abs(top - 7500000) < 50000);
}

TEST_CASE("kicad shapes: chains", "[kicad][outline]") {
    Chain c;
    c.append({0, 0});
    c.append({0, 0});  // the same point again is not kept
    c.append({10, 0});
    CHECK(c.size() == 2);
    CHECK(c.segment_count() == 1);
    CHECK(!c.closed());
    c.append({10, 10});
    c.append({0, 0});
    c.set_closed();  // drops the last point, equal to the first
    CHECK(c.size() == 3);
    CHECK(c.segment_count() == 3);
    CHECK(c.segment(2) == std::pair<P, P>{{10, 10}, {0, 0}});
    CHECK(c.contains({8, 3}, c.box()));
    CHECK(!c.contains({3, 8}, c.box()));
    CHECK(!c.contains({80, 3}, c.box()));

    const Chain sq = ring({{0, 0}, {10, 0}, {10, 10}, {0, 10}});
    const auto meet = [](const Chain& a, const Chain& b) { return a.meets(b, a.box(), b.box()); };
    CHECK(meet(sq, ring({{5, 5}, {15, 5}, {15, 15}, {5, 15}})));
    CHECK(meet(sq, ring({{10, 2}, {15, 2}, {15, 8}})));                 // touching at a corner
    CHECK(!meet(sq, ring({{2, 2}, {8, 2}, {8, 8}, {2, 8}})));           // inside, apart
    CHECK(!meet(sq, ring({{20, 0}, {30, 0}, {30, 10}})));
    CHECK(!meet(sq, Chain(true)));

    Chain turned = sq;
    turned.rotate(90);
    turned.move({0, 10});
    CHECK(turned.box().lo == P{0, 0});
    CHECK(turned.box().hi == P{10, 10});
}

TEST_CASE("kicad shapes: a rectangle with round corners", "[kicad][outline]") {
    const Chain c = round_rect(mm(0, 0), 10 * MM, 6 * MM, 1 * MM, 5000, true);
    CHECK(c.closed());
    CHECK(c.size() > 12);
    CHECK(off(c.box().lo, {0, 0}) <= 1);
    CHECK(off(c.box().hi, mm(10, 6)) <= 1);
    CHECK(!c.contains(mm(0.05, 0.05), c.box()));  // the corner is cut off
    CHECK(c.contains(mm(0.5, 0.5), c.box()));
    // Four arcs, and four straight sides.
    std::size_t straight = 0;
    for (std::size_t i = 0; i < c.segment_count(); ++i) straight += !c.is_arc_segment(i);
    CHECK(straight == 4);
    // A rectangle given from its lower right corner is the same one, when normalized.
    const Chain back = round_rect(mm(10, 6), -10 * MM, -6 * MM, 1 * MM, 5000, true);
    CHECK(back.box().lo == c.box().lo);
    CHECK(back.box().hi == c.box().hi);
}

TEST_CASE("kicad shapes: nearest points", "[kicad][outline]") {
    P a, b;
    const auto gap = [&](const Part& x, const Part& y) {
        REQUIRE(nearest_points({x}, {y}, a, b));
        return norm_int({a.x - b.x, a.y - b.y});
    };
    const Part left = Part::segment(mm(0, 0), mm(0, 10), 100000);
    CHECK(gap(left, Part::segment(mm(2, 5), mm(8, 5), 100000)) == 1900000);
    CHECK(half_way(a, b) == mm(1, 5));
    CHECK(gap(left, Part::circle(mm(5, 5), 1 * MM)) == 3950000);
    const Part arc = Part::of_arc(ShapeArc::through(mm(4, 5), mm(5, 4), mm(6, 5), 0));
    CHECK(std::abs(gap(left, arc) - 3950000) <= 1);
    CHECK(gap(left, Part::polygon(ring({mm(3, 0), mm(6, 0), mm(6, 10), mm(3, 10)}))) == 2950000);
    CHECK(!nearest_points({}, {left}, a, b));
}

TEST_CASE("nearest ends: the k nearest points, nearest first", "[kicad][outline]") {
    CHECK(NearestEnds({}).nearest({0, 0}, 8).empty());
    // Ten points or fewer are one leaf: equal distances stay in the points' order.
    CHECK(NearestEnds({{5, 0}, {0, 5}, {-5, 0}, {1, 0}}).nearest({0, 0}, 3) == std::vector<std::size_t>{3, 0, 1});
    std::mt19937 rng(54);
    for (int round = 0; round < 200; ++round) {
        std::vector<P> pts;
        const int spread = round % 2 ? 12 : 1000000;  // many equal points and distances, or none
        const std::size_t n = 1 + rng() % 90;
        for (std::size_t i = 0; i < n; ++i) pts.push_back({static_cast<int>(rng() % static_cast<unsigned>(spread)), static_cast<int>(rng() % static_cast<unsigned>(spread))});
        const NearestEnds tree(pts);
        for (int q = 0; q < 10; ++q) {
            const P at{static_cast<int>(rng() % static_cast<unsigned>(spread)), static_cast<int>(rng() % static_cast<unsigned>(spread))};
            const auto d2 = [&](P p) { return (p.x - at.x) * (p.x - at.x) + (p.y - at.y) * (p.y - at.y); };
            std::vector<std::int64_t> want, got;
            for (const P& p : pts) want.push_back(d2(p));
            std::sort(want.begin(), want.end());
            want.resize(std::min<std::size_t>(want.size(), 8));
            auto found = tree.nearest(at, 8);
            for (const std::size_t i : found) got.push_back(d2(pts[i]));
            CHECK(got == want);
            std::sort(found.begin(), found.end());
            CHECK(std::adjacent_find(found.begin(), found.end()) == found.end());
        }
    }
}
