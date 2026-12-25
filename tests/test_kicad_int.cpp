// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.8's integer distances (src/kicad_int.hpp), each answer worked by hand from
// KiCad's code (libs/kimath seg.cpp, math/util.cpp, shape_circle.h, shape_segment.h).
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <random>

#include "../src/core_shape.hpp"
#include "../src/kicad_int.hpp"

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
    q.poly = &square;                                   // polygons aren't ported
    CHECK_FALSE(hd::kicad_tie(p, q, 0.5).has_value());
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
