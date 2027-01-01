// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.8's integer distances (src/kicad_int.hpp), each answer worked by hand from
// KiCad's code (libs/kimath seg.cpp, math/util.cpp, shape_circle.h, shape_segment.h).
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <random>

#include "../src/core_shape.hpp"
#include "../src/kicad_int.hpp"
#include "../src/kicad_arc.hpp"

using namespace hd::kicad_int;

TEST_CASE("kicad_int: rescale rounds half away from zero, exactly", "[kicad_int]") {
    CHECK(rescale(5, 1, 2) == 3);    // (5 + 1) / 2
    CHECK(rescale(-5, 1, 2) == -3);  // (-5 - 1) / 2
    CHECK(rescale(4, 1, 3) == 1);
    CHECK(rescale(5, 1, 3) == 2);
    CHECK(rescale(1, 1, -2) == -1);  // the signs differ: (1 + 1) / -2
    CHECK(rescale(0, 7, 3) == 0);
    // A product past 64 bits.
    CHECK(rescale(3000000000000000000LL, 3000000000LL, 10000000000LL) == 900000000000000000LL);
    // The portable path (MSVC's) against the compiler's 128-bit type.
    CHECK(mul_add_div_portable(5, 1, 1, 2) == 3);
    CHECK(mul_add_div_portable(~0ULL, ~0ULL, 0, ~0ULL) == ~0ULL);  // (2^64-1)^2 / (2^64-1)
    CHECK(mul_add_div_portable(~0ULL, 3, 2, 4) == 13835058055282163711ULL);  // (3 (2^64-1) + 2) / 4
#if defined(__SIZEOF_INT128__)
    __extension__ typedef unsigned __int128 u128;
    std::mt19937_64 rng(7);
    for (int i = 0; i < 20000; ++i) {
        const std::uint64_t a = rng() >> (1 + rng() % 63), b = rng() >> (1 + rng() % 63);
        const std::uint64_t c = (a > b ? a : b) + 1 + (rng() >> (rng() % 63 + 1)) % 1000;  // the quotient fits
        const std::uint64_t add = c / 2;
        CHECK(mul_add_div_portable(a, b, add, c) == static_cast<std::uint64_t>((static_cast<u128>(a) * b + add) / c));
    }
#endif
}

TEST_CASE("kicad_int: isqrt is the floor of the square root", "[kicad_int]") {
    CHECK(isqrt(-1) == 0);
    CHECK(isqrt(0) == 0);
    CHECK(isqrt(24) == 4);
    CHECK(isqrt(25) == 5);
    CHECK(isqrt(1000000000000000000LL) == 1000000000LL);
    CHECK(isqrt(999999999999999999LL) == 999999999LL);
}

TEST_CASE("kicad_int: resize matches VECTOR2I::Resize", "[kicad_int]") {
    CHECK(resize({0, 0}, 100) == P{0, 0});
    CHECK(resize({300, 400}, 0) == P{0, 0});
    CHECK(resize({300, 400}, 1000) == P{600, 800});
    CHECK(resize({-300, 400}, -1000) == P{600, -800});
    CHECK(resize({100, -100}, 1000) == P{707, -707});  // 45-degree shortcut
    // Seed 104061373: exact rounded shift from hole centre to hole rim.
    CHECK(resize({-340752, 79923}, 100000) == P{-97358, 22835});
    // Coordinates past 2^31 fall back without overflow.
    CHECK(resize({3000000000LL, 4000000000LL}, 5000) == P{3000, 4000});
    CHECK(resize({300, 4000000000LL}, 5000) == P{0, 5000});
    CHECK(resize({300, 400}, 5000000000LL) == P{3000000000LL, 4000000000LL});
}

TEST_CASE("kicad_int: nearest points and squared distances", "[kicad_int]") {
    // parity_fuzz seed 561: the projection rounded to whole nm comes 204,678 nm^2 inside a
    // 875,000 nm reach, though the exact distance is 0.0116 nm beyond it.
    const P a{44176618, 44691586}, b{44132224, 44858431}, c{45000000, 45000000};
    CHECK(nearest_point(a, b, c) == P{44154421, 44775009});
    const P n = nearest_point(a, b, c);
    const std::int64_t d = (n.x - c.x) * (n.x - c.x) + (n.y - c.y) * (n.y - c.y);
    CHECK(d == 765624795322LL);
    CHECK(collides(d, 0, 750000, 125000));
    CHECK(nearest_point(a, a, c) == a);              // no length
    CHECK(nearest_point({0, 0}, {10, 0}, {-3, 4}) == P{0, 0});
    CHECK(nearest_point({0, 0}, {10, 0}, {13, 4}) == P{10, 0});
    CHECK(nearest_point({0, 0}, {10, 0}, {3, 4}) == P{3, 0});
    // SEG::SquaredDistance(VECTOR2I): ends exactly, the interior through a double.
    CHECK(squared_distance({0, 0}, {10, 0}, P{-3, 4}) == 25);
    CHECK(squared_distance({0, 0}, {10, 0}, P{13, 4}) == 25);
    CHECK(squared_distance({0, 0}, {10, 0}, P{3, 4}) == 16);  // 25 - 30 * 30 / 100
    CHECK(squared_distance({0, 0}, {3, 1}, P{1, 2}) == 3);     // 5 - 5 * 5 / 10 = 2.5, rounded up
}

TEST_CASE("kicad_int: segments intersect as SEG::Intersects decides", "[kicad_int]") {
    CHECK(intersects({0, 0}, {10, 10}, {0, 10}, {10, 0}));
    CHECK(intersects({0, 10}, {10, 0}, {0, 0}, {10, 10}));    // the other orientation
    CHECK(intersects({0, 0}, {5, 0}, {5, 0}, {5, 5}));        // at an end
    CHECK(intersects({0, 0}, {5, 0}, {3, 0}, {8, 0}));        // collinear, overlapping
    CHECK(intersects({0, 0}, {0, 5}, {0, 3}, {0, 8}));        // collinear, on y
    CHECK_FALSE(intersects({0, 0}, {2, 0}, {3, 0}, {5, 0}));  // boxes apart
    CHECK_FALSE(intersects({0, 0}, {10, 10}, {1, 0}, {11, 10}));  // parallel
    CHECK_FALSE(intersects({0, 0}, {10, 10}, {6, 0}, {10, 3}));   // boxes meet, lines don't
    CHECK_FALSE(intersects({0, 10}, {10, 0}, {6, 9}, {10, 6}));
}

TEST_CASE("kicad_int: the point where segments meet, as SEG::Intersect gives it", "[kicad_int]") {
    CHECK(intersection({0, 0}, {10, 10}, {0, 10}, {10, 0}) == P{5, 5});
    CHECK(intersection({0, 0}, {5, 0}, {5, 0}, {5, 5}) == P{5, 0});
    CHECK(intersection({0, 0}, {3, 0}, {1, -1}, {2, 1}) == P{2, 0});   // x = 1.5, away from 0
    CHECK(intersection({0, 0}, {5, 0}, {3, 0}, {8, 0}) == P{4, 0});    // the middle of an overlap
    CHECK(intersection({0, 0}, {0, 5}, {0, 8}, {0, 2}) == P{0, 3});    // on y, 3.5 cut to 3
    CHECK(intersection({0, 0}, {9, 3}, {3, 1}, {6, 2}) == P{4, 1});    // off the axes: (4.5, 1.5) by x
    CHECK_FALSE(intersection({0, 0}, {2, 0}, {3, 0}, {5, 0}));
    CHECK_FALSE(intersection({0, 0}, {10, 10}, {1, 0}, {11, 10}));
}

TEST_CASE("kicad_int: segment to segment, and the collision squares", "[kicad_int]") {
    CHECK(squared_distance(P{0, 0}, P{0, 0}, P{3, -5}, P{3, 5}) == 9);
    CHECK(squared_distance(P{3, -5}, P{3, 5}, P{0, 0}, P{0, 0}) == 9);
    CHECK(squared_distance(P{0, 0}, P{10, 0}, P{12, 3}, P{20, 3}) == 13);
    CHECK(squared_distance(P{0, 0}, P{10, 10}, P{0, 10}, P{10, 0}) == 0);
    // A circle takes the other's nearest point; a SHAPE_SEGMENT point the squared distance.
    CHECK(collide_squared({0, 0}, {0, 0}, true, {3, 4}, {3, 4}, true) == 25);
    CHECK(collide_squared({0, 0}, {0, 0}, true, {-5, 3}, {5, 3}, false) == 9);
    CHECK(collide_squared({-5, 3}, {5, 3}, false, {0, 0}, {0, 0}, true) == 9);
    CHECK(collide_squared({0, 0}, {3, 1}, false, {1, 2}, {1, 2}, false) == 3);
    CHECK(collide_squared({0, 0}, {10, 0}, false, {12, 3}, {20, 3}, false) == 13);
    // Collide: 0, or under the reach squared; touching: the root, truncated, within it.
    CHECK(collides(0, 0, 2, 3));
    CHECK_FALSE(collides(25, 0, 2, 3));
    CHECK(collides(24, 0, 2, 3));
    CHECK(collides(25, 1, 2, 3));
    CHECK(touching(25, 2, 3));
    CHECK(touching(35, 2, 3));
    CHECK_FALSE(touching(36, 2, 3));
}

TEST_CASE("kicad_int: ties are decided by KiCad's integers only within KiCad's coordinates", "[kicad_int]") {
    hd::CoreShape p, q;
    p.a = p.b = {0, 0};
    q.a = {-1000, 5}, q.b = {1000, 5};
    CHECK(hd::kicad_tie(p, q, 0.5).has_value());       // near a tie
    CHECK_FALSE(hd::kicad_tie(p, q, 10).has_value());  // far from one
    q.a = {-2e9, 5};                                    // beyond 1 m: 64-bit products would overflow
    CHECK_FALSE(hd::kicad_tie(p, q, 0.5).has_value());
    q.a = {-1000, 5};
    hd::Polygon square({{{0, 0}, {10, 0}, {10, 10}}});
    q.poly = &square;                                   // polygon tests use collision()
    CHECK_FALSE(hd::kicad_tie(p, q, 0.5).has_value());
}

namespace {

hd::CoreShape semicircle(double x, double r, double half, bool lower = false) {
    hd::CoreShape shape;
    shape.a = {x + r, 0};
    shape.b = {x - r, 0};
    shape.r = half;
    shape.curved = hd::make_kicad_arc(shape.a, {x, lower ? -r : r}, shape.b, shape.arc);
    return shape;
}

hd::CoreShape stroke(hd::Vec a, hd::Vec b, double half) {
    hd::CoreShape shape;
    shape.a = a;
    shape.b = b;
    shape.r = half;
    return shape;
}

}  // namespace

TEST_CASE("kicad_int: arcs accept equality against a segment but exclude it against a circle", "[kicad_int]") {
    for (bool lower : {false, true}) {
        const auto arc = semicircle(0, 10000, 100, lower);
        const double y = lower ? -10400 : 10400;
        // Centre lines are 400 nm apart. Half widths 100 and 200 leave 100 nm.
        auto seg = stroke({-500, y}, {500, y}, 200);
        auto hit = arc_collision(arc, seg, 100, 100);
        REQUIRE(hit);
        CHECK(hit->hit);
        CHECK(hit->actual == 100);
        CHECK_FALSE(arc_collision(seg, arc, 100, 99)->hit);
        CHECK_FALSE(arc_collision(seg, arc, 100, 90));
        seg.a = seg.b = {0, y};
        seg.circle = true;
        CHECK_FALSE(arc_collision(seg, arc, 100, 100)->hit);
        CHECK(arc_collision(arc, seg, 100, 101)->actual == 100);
        // The two circles intersect at two points in the selected half.
        seg.a = seg.b = {0, lower ? -10000.0 : 10000.0};
        CHECK(arc_collision(arc, seg, 0, 0)->hit);
        seg.circle = false;
        seg.a = {0, 0};
        seg.b = {0, 2 * y};
        CHECK(arc_collision(arc, seg, 0, 0)->actual == 0);
    }
    // Projection onto the other half of the circle: use the end at (10000, 0).
    auto arc = semicircle(0, 10000, 100);
    auto equal = stroke({0, 0}, {0, 0}, 10000);
    equal.circle = true;
    CHECK(arc_collision(semicircle(0, 10000, 0), equal, 0, 0)->hit);
    auto end = stroke({10300, -400}, {10300, -400}, 200);
    CHECK(arc_collision(arc, end, 200, 200)->actual == 200);
    arc.arc.line = true;
    CHECK_FALSE(arc_collision(arc, end, 200, 200)->hit);
    CHECK(arc_collision(arc, end, 200, 201)->hit);
    CHECK_FALSE(arc_collision(end, end, 0, 0));
}

TEST_CASE("kicad_int: a round pad beyond an arc end can lose the nearest point", "[kicad_int]") {
    // arc_circle_ends. The start angle plus the sweep rounds below the end angle.
    auto arc = stroke({-400000, -1600000}, {-400000, 100000}, 45000);
    arc.curved = hd::make_kicad_arc(arc.a, {-290000, -1000000}, arc.b, arc.arc);
    REQUIRE(arc.curved);
    auto pad = stroke({166989, 338530}, {166989, 338530}, 465414);
    pad.circle = true;
    const auto end = arc_collision(arc, pad, 104706, 199500);
    REQUIRE(end);
    CHECK_FALSE(end->hit);
    CHECK(end->actual == 1509333);
    pad.a.y = pad.b.y = -1838530;
    const auto start = arc_collision(pad, arc, 104706, 199500);
    REQUIRE(start);
    CHECK(start->hit);
    CHECK(start->actual == 104706);
}

TEST_CASE("kicad_int: rounded sweep excludes the end near a circular pad", "[kicad_int]") {
    // The effective graphic of arc_pad_slice, after footprint placement.
    auto arc = stroke({13853590, 33814359}, {14703590, 35286603}, 45000);
    arc.curved = hd::make_kicad_arc(arc.a, {14382697, 34490375}, arc.b, arc.arc);
    REQUIRE(arc.curved);
    auto pad = stroke({15313880, 35209678}, {15313880, 35209678}, 465414);
    pad.circle = true;
    for (bool flip : {false, true}) {
        const auto hit = flip ? arc_collision(pad, arc, 104705, 199995) : arc_collision(arc, pad, 104705, 199995);
        REQUIRE(hit);
        CHECK_FALSE(hit->hit);
    }
}

TEST_CASE("kicad_int: one track end faces the arc at the exact clearance limit", "[kicad_int]") {
    auto arc = semicircle(0, 10000, 100);
    auto line = stroke({0, 10400}, {0, 11000}, 200);
    const P expected{0, 10000};
    CHECK(arc_segment_marker(arc, line, 100, 100) == expected);
    std::swap(line.a, line.b);
    CHECK(arc_segment_marker(arc, line, 100, 100) == expected);
    CHECK_FALSE(arc_segment_marker(arc, line, 99, 100));
    CHECK_FALSE(arc_segment_marker(arc, line, 100, 99));
    CHECK_FALSE(arc_segment_marker(arc, arc, 100, 100));
    CHECK_FALSE(arc_segment_marker(semicircle(0, 10000, 100, true), line, 100, 100));
    CHECK_FALSE(arc_segment_marker(arc, stroke({10400, 0}, {11000, 0}, 200), 100, 100));
    CHECK_FALSE(arc_segment_marker(arc, stroke({0, 10300}, {0, 11000}, 200), 100, 0));
    line.a.y = 1000000001;
    CHECK_FALSE(arc_segment_marker(arc, line, 100, 100));
}

TEST_CASE("kicad_int: arc pairs adjust both witnesses in order", "[kicad_int]") {
    const auto a = semicircle(0, 10000, 100);
    const auto b = semicircle(0, 10400, 200);
    CHECK_FALSE(arc_collision(a, b, 100, 100)->hit);
    CHECK(arc_collision(b, a, 100, 101)->actual == 100);
    CHECK(arc_collision(a, a, 0, 0)->hit);
    CHECK(arc_collision(a, semicircle(0, 10200, 200), -100, 0)->hit);
    // Centres 12000 apart. Both arcs pass through (6000, 8000).
    CHECK(arc_collision(a, semicircle(12000, 10000, 100), 0, 0)->hit);
    // Centres on a horizontal line, outermost ends 400 apart.
    CHECK(arc_collision(a, semicircle(20400, 10000, 200), 100, 101)->actual == 100);
    // The smaller circle lies inside the other. Its right end is 400 from the outer circle.
    CHECK(arc_collision(a, semicircle(1600, 8000, 200), 100, 101)->actual == 100);
    auto shifted = semicircle(0, 10000, 100);
    shifted.a.y = shifted.b.y = 20400;
    REQUIRE(hd::make_kicad_arc(shifted.a, {0, 10400}, shifted.b, shifted.arc));
    CHECK(arc_collision(a, shifted, 200, 201)->actual == 200);
    // The closest point on the upper circle is outside the upper arc.
    const auto upper = semicircle(0, 10000, 100);
    shifted.a.y = shifted.b.y = -20400;
    REQUIRE(hd::make_kicad_arc(shifted.a, {0, -10400}, shifted.b, shifted.arc));
    CHECK_FALSE(arc_collision(upper, shifted, 200, 201)->hit);
    CHECK_FALSE(arc_collision(shifted, upper, 200, 201)->hit);
}

TEST_CASE("kicad_int: a ring excludes the interior and a large arc uses its two chords", "[kicad_int]") {
    auto ring = semicircle(0, 10000, 0);
    ring.arc = hd::full_circle({0, 0}, 10000);
    ring.a = ring.b = ring.arc.s;
    CHECK_FALSE(arc_collision(ring, stroke({0, 0}, {1, 0}, 100), 9899, 9898)->hit);
    const auto tangent = stroke({-100, 10400}, {100, 10400}, 200);
    CHECK_FALSE(arc_collision(ring, tangent, 200, 200)->hit);
    CHECK(arc_collision(ring, tangent, 200, 201)->actual == 200);
    ring.a = {0, 0};
    ring.b = {40e6, 0};
    REQUIRE(hd::make_kicad_arc(ring.a, {20e6, 100000}, ring.b, ring.arc));
    // At x = 10 mm the first chord passes through y = 50000 nm.
    auto point = stroke({10e6, 50000}, {10e6, 50000}, 0);
    CHECK(arc_collision(ring, point, 25000, 0)->hit);
    point.a = point.b = {1e12, 1e12};
    CHECK_FALSE(arc_collision(ring, point, 0, 0));
}

TEST_CASE("kicad_int: the corner radius closes the arc for a round rectangle", "[kicad_int]") {
    // The opening is 254663 nm. At equality the arc stays open. One nm
    // more makes KiCad test the disc against each side (arc_roundrect_tie).
    const auto points = hd::shape_arc_points(hd::drawn_arc({-100000, 1000000}, {50000, -1500000}, {-354663, 1000000}));
    auto arc = stroke(points.start, points.end, 50000);
    arc.curved = hd::make_kicad_arc(arc.a, points.mid, arc.b, arc.arc);
    REQUIRE(hd::kicad_ring_sweep(arc.arc));
    const auto box = hd::rect_polygon({137330, 237164}, 381030, 665086, 0);
    hd::CoreShape pad;
    pad.poly = &box;
    pad.rect = true;
    pad.r = 190515;
    const double gap = hd::closest_cores(arc, pad).dist - arc.r - pad.r;
    const auto open = collision(arc, pad, gap, 64148);
    REQUIRE(open);
    CHECK(open->hit);
    CHECK(open->actual == 27936);  // The ordinary gap rounds to 27937 nm.
    const auto inside = collision(arc, pad, gap, 64149);
    REQUIRE(inside);
    CHECK_FALSE(inside->hit);  // Both ends of every side are too far inside the disc.
    for (bool flip : {false, true}) {
        const auto hit = flip ? collision(arc, pad, gap, 199500) : collision(pad, arc, gap, 199500);
        REQUIRE(hit);
        CHECK(hit->hit);
        CHECK(hit->actual == 0);
    }
    arc.r = 250000;
    const auto core = collision(arc, pad, gap - 200000, 64149);
    REQUIRE(core);
    CHECK(core->hit);
    CHECK(core->actual > 18000);
    CHECK(core->actual < 19000);
    arc.r = 50000;
    pad.r = 0;
    CHECK_FALSE(collision(arc, pad, gap + 190515, 199500));
}

TEST_CASE("kicad_int: two polygons and a segment use different projections", "[kicad_int]") {
    // The projection of (7,-2) on (0,0)-(10,20) is (0.6,1.2).
    // Rounded point (1,1): 6^2 + 3^2 = 45. Rounded square: 51.2 -> 51.
    const hd::Polygon wedge({{{0, 0}, {10, 20}, {-10, 20}}});
    hd::CoreShape p, q;
    p.poly = &wedge;
    auto line = stroke({7, -2}, {17, -2}, 2);
    for (bool circle : {false, true}) {
        line.circle = circle;
        if (circle) line.b = line.a;
        CHECK_FALSE(collision(p, line, 5.155, 4)->hit);  // 45 >= 6^2
        CHECK(collision(line, p, 5.155, 5)->hit);        // 45 < 7^2
        CHECK(collision(p, line, 5.155, 5)->actual == 4);
    }
    line.circle = false;  // a drill or zero-length track
    CHECK_FALSE(collision(p, line, 5.155, 5)->hit);
    CHECK(collision(p, line, 5.155, 6)->actual == 5);
    const hd::Polygon box({{{7, -2}, {17, -2}, {17, -12}, {7, -12}}});
    REQUIRE(box.axis_rectangle());
    CHECK_FALSE(wedge.axis_rectangle());
    CHECK_FALSE(hd::rect_polygon({}, 100, 200, 30).axis_rectangle());
    CHECK(hd::rect_polygon({}, 100, 200, 90).axis_rectangle());
    q.poly = &box;
    CHECK_FALSE(collision(p, q, 7.155, 7)->hit);  // two simple polygons
    CHECK(collision(p, q, 7.155, 8)->actual == 7);
    q.rect = true;
    CHECK(collision(p, q, 7.155, 7)->actual == 6);  // SHAPE_RECT against SHAPE_SIMPLE
    q.rect = false;
    p.r = 2;  // the same edge as a stroke on a round rectangle
    CHECK(collision(p, q, 5.155, 5)->actual == 4);
    CHECK_FALSE(collision(p, q, 5.155, 10));
    CHECK_FALSE(collision(q, p, 5, -1));
    line.a = line.b = {1e12, 0};
    CHECK_FALSE(collision(p, line, 1, 1));
}

TEST_CASE("kicad_int: polygon contact, holes and closing sides", "[kicad_int]") {
    const hd::Polygon frame({{{0, 0}, {40, 0}, {40, 40}, {0, 40}}, {{10, 10}, {30, 10}, {30, 30}, {10, 30}}});
    hd::CoreShape p;
    p.poly = &frame;
    CHECK_FALSE(frame.axis_rectangle());
    auto line = stroke({14, 18}, {14, 20}, 4);
    CHECK_FALSE(collision(p, line, 0, 0)->hit);  // exactly touching the left edge of the hole
    CHECK(collision(p, line, 0, 1)->actual == 0);
    line.r = 5;
    CHECK(collision(p, line, -1, 0)->hit);
    line = stroke({5, 5}, {6, 6}, 0);
    CHECK(collision(p, line, 0, 0)->hit);
    const hd::Polygon crossing({{{-1, 2}, {2, 2}, {1, 3}}});
    line.poly = &crossing;
    CHECK(collision(line, p, 0, 0)->hit);
    const hd::Polygon close({{{-1, 2}, {-1, 2}, {-3, 3}}});
    line.poly = &close;
    CHECK_FALSE(collision(line, p, 1, 1)->hit);
    CHECK(collision(line, p, 1, 2)->actual == 1);
}

TEST_CASE("kicad_int: a ring inside a closed line chain touches the fill", "[kicad_int]") {
    auto ring = semicircle(0, 10000, 1000);
    ring.arc = hd::full_circle({0, 0}, 10000);
    ring.a = ring.b = ring.arc.s;
    const auto box = hd::rect_polygon({}, 30000, 30000, 0);
    hd::CoreShape pad;
    pad.poly = &box;
    // The centre line of the ring is inside the pad, so the measured gap is zero.
    const auto hit = collision(ring, pad, 0, 2000);
    REQUIRE(hit);
    CHECK(hit->hit);
    CHECK(hit->actual == 0);
    pad.rect = true;
    CHECK_FALSE(collision(ring, pad, 0, 2000)->hit);
}

TEST_CASE("kicad_int: a net tie uses the point on the arc that decided the collision", "[kicad_int]") {
    const auto arc = semicircle(0, 10000, 100);
    auto line = stroke({0, 10400}, {0, 10400}, 200);
    CHECK(arc_pad_position(arc, line, 100) == P{0, 10000});
    CHECK_FALSE(arc_pad_position(arc, line, 99));
    line = stroke({10200, -100}, {10200, -100}, 0);
    CHECK(arc_pad_position(arc, line, 200) == P{10000, 0});
    line = stroke({-10200, -100}, {-10200, -100}, 0);
    CHECK(arc_pad_position(arc, line, 200) == P{-10000, 0});

    hd::CoreShape pad;
    const auto inside = hd::rect_polygon({10000, 0}, 1000, 1000, 0);
    pad.poly = &inside;
    CHECK(arc_pad_position(arc, pad, 200) == P{10000, 0});
    const hd::Polygon wedge({{{0, 9000}, {0, 11000}, {2000, 11000}}});
    pad.poly = &wedge;
    CHECK(arc_pad_position(arc, pad, 200) == P{0, 10000});
    // The top edge touches the arc at its midpoint.
    const auto tangent = hd::rect_polygon({0, 10500}, 2000, 1000, 0);
    pad.poly = &tangent;
    pad.rect = true;
    CHECK(arc_pad_position(arc, pad, 200) == P{0, 10000});
    CHECK_FALSE(arc_pad_position(arc, line, 1e10));
    CHECK_FALSE(arc_pad_position(arc, stroke({2e9, 0}, {}, 0), 200));
    auto ring = arc;
    ring.arc = hd::full_circle({}, 10000);
    CHECK_FALSE(arc_pad_position(ring, line, 200));
}

TEST_CASE("kicad_int: a stroke can go past the first side of a rectangle", "[kicad_int]") {
    auto ring = semicircle(0, 200000, 200000);
    ring.arc = hd::full_circle({}, 200000);
    ring.a = ring.b = ring.arc.s;
    const auto box = hd::rect_polygon({858837, 0}, 1000000, 1000000, 0);
    hd::CoreShape pad;
    pad.poly = &box;
    pad.rect = true;
    // The stroke passes the left edge by 41163 nm. KiCad uses this
    // distance for the clearance test, even with a negative surface gap.
    const auto equal = collision(ring, pad, -41163, 41163);
    REQUIRE(equal);
    CHECK_FALSE(equal->hit);
    const auto hit = collision(pad, ring, -41163, 41164);
    REQUIRE(hit);
    CHECK(hit->hit);
    CHECK(hit->actual == 41163);
    // The arc end moves to x = 400000. The rectangle starts at 358837.
    CHECK_FALSE(arc_pad_position(ring, pad, 41163));
    CHECK(arc_pad_position(ring, pad, 41164) == P{379419, 0});

    // The stroke overlaps the top side and its centre line crosses the
    // right side. SHAPE_RECT tests the top side first.
    const auto corner = hd::rect_polygon({-400000, 200000}, 1000000, 1000000, 0);
    pad.poly = &corner;
    const auto first = collision(pad, ring, -200000, 110000);
    REQUIRE(first);
    CHECK(first->hit);
    CHECK(first->actual == 100000);
    // KiCad averages the moved point at -100000 with the circle at -200000.
    CHECK(arc_pad_position(ring, pad, 110000) == P{0, -150000});
    CHECK_FALSE(arc_pad_position(ring, pad, 100000));
}

TEST_CASE("kicad_int: an arc at the side of a polygon", "[kicad_int]") {
    const auto arc = semicircle(0, 10000, 100);
    const auto box = hd::rect_polygon({0, 10700}, 2000, 1000, 0);
    hd::CoreShape p;
    p.poly = &box;
    // y = 10200 leaves 100 nm after the arc half width. A simple polygon
    // rejects equality even when the arc against its bottom side accepts it.
    for (bool rect : {false, true}) {
        p.rect = rect;
        CHECK_FALSE(collision(arc, p, 100, 100)->hit);
        CHECK(collision(p, arc, 100, 101)->actual == 100);
    }
    p.r = 50;
    CHECK(collision(p, arc, 50, 50)->hit);
    CHECK(collision(p, arc, 50, 50)->actual == 50);
    CHECK_FALSE(collision(p, arc, 50, 49)->hit);
    CHECK_FALSE(collision(p, arc, 50, 1));

    // The arc is on the board, but the far intersection of the diagonal
    // and the circle is more than 3 m from the start of that edge.
    const hd::Polygon large({{{-1e9, -1e9}, {0, 0}, {-1e9, 0}}});
    hd::CoreShape quarter;
    quarter.a = {0, 1e9};
    quarter.b = {1e9, 0};
    quarter.curved = hd::make_kicad_arc(quarter.a, {292893219, 292893219}, quarter.b, quarter.arc);
    REQUIRE(quarter.curved);
    p = {};
    p.poly = &large;
    const double gap = hd::closest_cores(p, quarter).dist;
    CHECK_FALSE(collision(p, quarter, gap, std::round(gap)));
}

TEST_CASE("kicad_int: a large arc tests polygon sides outside its box in either order", "[kicad_int]") {
    auto arc = stroke({0, 0}, {40e6, 0}, 100000);
    arc.curved = hd::make_kicad_arc(arc.a, {20e6, 100000}, arc.b, arc.arc);
    REQUIRE(arc.curved);
    // The first vertex projects onto the chord near (10 mm, 0.05 mm).
    const hd::Polygon triangle({{{10e6, 1e6}, {11e6, 1e6}, {11e6, 2e6}}});
    hd::CoreShape pad;
    pad.poly = &triangle;
    for (const auto& hit : {collision(arc, pad, 825000, 100000), collision(pad, arc, 825000, 100000)}) {
        REQUIRE(hit);
        CHECK(hit->hit);
        CHECK(hit->actual == 0);
    }
}

TEST_CASE("kicad_int: where two segments meet", "[kicad_int][groove]") {
    P at{};
    REQUIRE(intersection({0, 0}, {10, 10}, {0, 10}, {10, 0}, at));
    CHECK(at == P{5, 5});
    CHECK_FALSE(intersection({0, 0}, {10, 10}, {20, 10}, {30, 0}, at));
    CHECK_FALSE(intersection({0, 0}, {10, 0}, {0, 1}, {10, 1}, at));  // parallel
    // On one line: the middle of the overlap 4 to 10.
    REQUIRE(intersection({0, 0}, {10, 0}, {4, 0}, {20, 0}, at));
    CHECK(at == P{7, 0});
    REQUIRE(intersection({0, 0}, {0, 10}, {0, 4}, {0, 20}, at));
    CHECK(at == P{0, 7});
    REQUIRE(intersection({0, 0}, {10, 5}, {4, 2}, {20, 10}, at));
    CHECK(at == P{7, 4});  // y = 3.5
}

TEST_CASE("kicad_int: a point projected on a line", "[kicad_int][groove]") {
    CHECK(line_project({0, 0}, {10, 0}, {3, 5}) == P{3, 0});
    CHECK(line_project({0, 0}, {10, 0}, {-30, 5}) == P{-30, 0});  // the line, not the segment
    CHECK(line_project({0, 0}, {3, 1}, {5, 5}) == P{6, 2});       // 20 / 10 of (3, 1)
    CHECK(line_project({4, 4}, {4, 4}, {9, 9}) == P{4, 4});
}
