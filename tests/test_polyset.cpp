// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <random>
#include <sstream>
#include <stdexcept>

#include "compare.hpp"
#include "connection_width.hpp"
#include "polyset_cache.hpp"
#include "polyset_oracle.hpp"
#include "hd/polyset.hpp"

using namespace hd::polyset;

namespace {
Ring box(std::int32_t x0, std::int32_t y0, std::int32_t x1, std::int32_t y1) { return {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}; }
Ring reversed(Ring r) { return {r.rbegin(), r.rend()}; }
}  // namespace

TEST_CASE("signed area, area and point count", "[polyset]") {
    CHECK(signed_area({}) == 0);
    CHECK(signed_area({{0, 0}, {5, 5}}) == 0);
    CHECK(signed_area(box(0, 0, 10, 20)) == 200);
    CHECK(signed_area(reversed(box(0, 0, 10, 20))) == -200);
    CHECK(signed_area(box(INT32_MIN, INT32_MIN, INT32_MAX, INT32_MAX)) == Catch::Approx(4294967295.0 * 4294967295.0));
    const PolySet s = {{box(0, 0, 10, 10), {reversed(box(2, 2, 4, 4))}}};
    CHECK(area(s) == 96);
    CHECK(point_count(s) == 8);
    CHECK(area({}) == 0);
    CHECK(point_count({}) == 0);
}

TEST_CASE("union of nothing, of one square and of squares apart", "[polyset]") {
    CHECK(unite({}).empty());
    CHECK(unite({Region{}}).empty());
    const PolySet one = unite({{box(0, 0, 10, 10), {}}});
    REQUIRE(one.size() == 1);
    CHECK(area(one) == 100);
    CHECK(point_count(one) == 4);
    const PolySet two = unite({{box(0, 0, 10, 10), {}}, {box(20, 0, 30, 10), {}}});
    CHECK(two.size() == 2);
    CHECK(area(two) == 200);
}

TEST_CASE("union of squares that cross", "[polyset]") {
    const PolySet u = unite({{box(0, 0, 10, 10), {}}, {box(5, 5, 15, 15), {}}});
    REQUIRE(u.size() == 1);
    CHECK(area(u) == 175);
    CHECK(point_count(u) == 8);
    CHECK(signed_area(u[0].outline) > 0);
    CHECK(calculated_points({{box(0, 0, 10, 10), {}}, {box(5, 5, 15, 15), {}}}, u) == 2);
}

TEST_CASE("shapes that touch", "[polyset]") {
    SECTION("on an edge: one outline") {
        const PolySet u = unite({{box(0, 0, 10, 10), {}}, {box(10, 0, 20, 10), {}}});
        REQUIRE(u.size() == 1);
        CHECK(area(u) == 200);
    }
    SECTION("at a corner: the area of the two") {
        const PolySet u = unite({{box(0, 0, 10, 10), {}}, {box(10, 10, 20, 20), {}}});
        CHECK(area(u) == 200);
    }
    SECTION("1 nm apart: two outlines") {
        const PolySet u = unite({{box(0, 0, 10, 10), {}}, {box(11, 0, 20, 10), {}}});
        CHECK(u.size() == 2);
        CHECK(area(u) == 190);
    }
    SECTION("the same shape two times") {
        const PolySet u = unite({{box(0, 0, 10, 10), {}}, {box(0, 0, 10, 10), {}}});
        REQUIRE(u.size() == 1);
        CHECK(area(u) == 100);
        CHECK(point_count(u) == 4);
    }
}

TEST_CASE("holes", "[polyset]") {
    const Region ring{box(0, 0, 100, 100), {box(20, 20, 80, 80)}};
    SECTION("a hole stays, in each input direction") {
        for (const Region& g : {ring, Region{reversed(ring.outline), ring.holes}, Region{ring.outline, {reversed(ring.holes[0])}}}) {
            const PolySet u = unite({g});
            REQUIRE(u.size() == 1);
            REQUIRE(u[0].holes.size() == 1);
            CHECK(area(u) == 6400);
            CHECK(signed_area(u[0].holes[0]) == -3600);
        }
    }
    SECTION("a shape fills it") {
        const PolySet u = unite({ring, {box(10, 10, 90, 90), {}}});
        REQUIRE(u.size() == 1);
        CHECK(u[0].holes.empty());
        CHECK(area(u) == 10000);
    }
    SECTION("an island in it comes before the outline round it, as in KiCad") {
        const PolySet u = unite({ring, {box(40, 40, 60, 60), {}}});
        REQUIRE(u.size() == 2);
        CHECK(signed_area(u[0].outline) == 400);
        CHECK(signed_area(u[1].outline) == 10000);
        CHECK(area(u) == 6800);
    }
    SECTION("four bars make a hole") {
        const PolySet u = unite({{box(0, 0, 30, 10), {}}, {box(0, 20, 30, 30), {}}, {box(0, 0, 10, 30), {}}, {box(20, 0, 30, 30), {}}});
        REQUIRE(u.size() == 1);
        REQUIRE(u[0].holes.size() == 1);
        CHECK(area(u) == 800);
    }
}

TEST_CASE("shapes with no area", "[polyset]") {
    CHECK(unite({{{{5, 5}}, {}}}).empty());
    CHECK(unite({{{{0, 0}, {10, 0}}, {}}}).empty());
    CHECK(unite({{{{0, 0}, {10, 0}, {20, 0}}, {}}}).empty());
    CHECK(unite({{{{3, 3}, {3, 3}, {3, 3}, {3, 3}}, {}}}).empty());
    const PolySet u = unite({{box(0, 0, 10, 10), {}}, {{{0, 5}, {30, 5}, {15, 5}}, {}}});
    CHECK(area(u) == 100);  // a line adds nothing
    // Equal points one after the other do not come back.
    CHECK(point_count(unite({{{{0, 0}, {0, 0}, {10, 0}, {10, 10}, {10, 10}, {0, 10}}, {}}})) == 4);
}

TEST_CASE("a ring that crosses itself is filled where its winding is not 0", "[polyset]") {
    const PolySet u = unite({{{{0, 0}, {20, 20}, {20, 0}, {0, 20}}, {}}});
    CHECK(area(u) == 200);
    CHECK(oracle::inside(u, 2, 10));
    CHECK(oracle::inside(u, 18, 10));
    CHECK_FALSE(oracle::inside(u, 10, 3));
    CHECK_FALSE(oracle::inside(u, 10, 17));
}

TEST_CASE("Local minima and edge tops share one scan line", "[polyset]") {
    // Two minima meet four edge tops at y = 10. Another minimum meets
    // the next row at zero. Keep the vertex order from KiCad 10.0.9.
    const PolySet input{{box(0, 10, 10, 20), {}}, {box(20, 10, 30, 20), {}},
                        {box(-5, 0, 15, 10), {}}, {box(15, 0, 35, 10), {}}, {box(5, -10, 25, 0), {}}};
    const PolySet expected{{{{30, 20}, {20, 20}, {20, 10}, {15, 10}, {10, 10}, {10, 20}, {0, 20},
                             {0, 10}, {-5, 10}, {-5, 0}, {5, 0}, {5, -10}, {25, -10}, {25, 0},
                             {35, 0}, {35, 10}, {30, 10}}, {}}};
    CHECK(unite(input) == expected);
    CHECK(simplify_cached(input, nullptr, {}) == expected);
}

TEST_CASE("A sweep keeps the same contour order across the scan line queue limit", "[polyset]") {
    // The rectangles in each row start together. Both sides of each
    // one end at the same height. The next row starts with an empty queue.
    for (int count : {63, 64, 65, 128}) {
        CAPTURE(count);
        PolySet input, expected;
        for (int y : {10, -200}) {
            for (int i = 0; i < count; ++i) {
                const int x = 20 * i, top = y - 10 - i;
                input.push_back({box(x, top, x + 10, y), {}});
                expected.push_back({{{x + 10, y}, {x, y}, {x, top}, {x + 10, top}}, {}});
            }
        }
        CHECK(unite(input) == expected);
    }
}

TEST_CASE("An ordered scan line can precede a crossing", "[polyset]") {
    // The rectangles set scan lines at y = 15, 10, 8 and 4. The diagonals
    // have equal x at 10 and change order at 8. Keep the contour order
    // from the original KiCad 10.0.9 copy of Clipper2.
    const PolySet input = {{{{0, 0}, {20, 20}, {20, 0}, {0, 20}}, {}},
                           {box(30, 8, 40, 10), {}}, {box(-10, 4, -5, 15), {}}};
    const PolySet expected = {{{{10, 10}, {0, 20}, {0, 0}}, {}},
                              {{{20, 20}, {10, 10}, {20, 0}}, {}},
                              {{{-5, 15}, {-10, 15}, {-10, 4}, {-5, 4}}, {}},
                              {{{40, 10}, {30, 10}, {30, 8}, {40, 8}}, {}}};
    CHECK(unite(input) == expected);
}

TEST_CASE("An ordered scan line keeps the x positions for a later horizontal edge", "[polyset]") {
    // The separate rectangle introduces scan lines at 65 and 30. The left
    // slope crosses the vertical edge at 50. At 25 the horizontal must
    // still meet the right slope at 90. Keep KiCad 10.0.9's vertex order.
    const PolySet input = {{{{0, 0}, {100, 0}, {60, 100}, {40, 100}}, {}},
                           {box(20, 25, 120, 75), {}}, {box(-60, 30, -55, 65), {}}};
    const PolySet expected = {{{{90, 25}, {120, 25}, {120, 75}, {70, 75}, {60, 100}, {40, 100},
                                {30, 75}, {20, 75}, {20, 50}, {0, 0}, {100, 0}}, {}},
                              {{{-55, 65}, {-60, 65}, {-60, 30}, {-55, 30}}, {}}};
    CHECK(unite(input) == expected);
}

TEST_CASE("Horizontal splits keep the holes of a slotted outline in order", "[polyset]") {
    // The path goes from the left edge to each hole and back on the same
    // segment. Pin the full output from Clipper2 in KiCad 10.0.9.
    for (int count : {31, 32, 33, 47, 48, 49, 96}) {
        CAPTURE(count);
        const int height = 20 * count + 20;
        PolySet input{{box(0, 0, 1000, height), {}}};
        Region frame{{{1000, height}, {0, height}}, {}};
        PolySet islands;
        for (int y = count * 20; y > 0; y -= 20) {
            Ring& path = input.front().outline;
            path.insert(path.end(), {{0, y}, {100, y}, {100, y + 5}, {300, y + 5},
                                     {300, y - 5}, {100, y - 5}, {100, y}, {0, y}});
            frame.outline.push_back({0, y});
            frame.holes.push_back({{100, y + 5}, {300, y + 5}, {300, y - 5}, {100, y - 5}, {100, y}});
            islands.push_back({{{250, y + 3}, {150, y + 3}, {150, y - 3}, {250, y - 3}}, {}});
        }
        frame.outline.insert(frame.outline.end(), {{0, 0}, {1000, 0}});
        CHECK(unite(input) == PolySet{frame});

        // Each island belongs to a different hole. The islands come
        // before the surrounding frame, in the order of its holes.
        for (int y = 20; y <= count * 20; y += 20) input.push_back({box(150, y - 3, 250, y + 3), {}});
        islands.push_back(frame);
        CHECK(unite(input) == islands);
    }
}

TEST_CASE("Horizontal joins on the same two lines keep each opening of a grille", "[polyset]") {
    constexpr int width = 1930;
    PolySet input{{box(0, 0, width, 10), {}}, {box(0, 100, width, 110), {}}};
    for (int x = 0; x < width; x += 20) input.push_back({box(x, 10, x + 10, 100), {}});
    const PolySet result = unite(input);
    REQUIRE(result.size() == 1);
    REQUIRE(result.front().holes.size() == 96);
    for (int i = 0; i < 96; ++i) {
        const int x = 10 + 20 * i;
        Ring opening = {{x, 100}, {x + 10, 100}, {x + 10, 10}, {x, 10}};
        if (i == 0) std::rotate(opening.begin(), opening.end() - 1, opening.end());
        CHECK(result.front().holes[i] == opening);
    }
}

TEST_CASE("a computed point is truncated to whole nm", "[polyset]") {
    // The edges cross at (6.67, 6.67): Clipper2 2.0.1 casts, it does not round to the nearest.
    const PolySet in = {{{{0, 0}, {20, 20}, {0, 20}}, {}}, {{{0, 10}, {20, 0}, {20, -10}, {0, -10}}, {}}};
    bool found = false;
    for (const Region& g : unite(in))
        for (const Point& p : g.outline) found |= p == Point{6, 6};
    CHECK(found);
}

TEST_CASE("the ends of the coordinate range", "[polyset]") {
    const PolySet u = unite({{box(INT32_MIN, INT32_MIN, 0, 0), {}}, {box(-10, -10, INT32_MAX, INT32_MAX), {}}});
    REQUIRE(u.size() == 1);
    CHECK(area(u) == Catch::Approx(2.0 * 4611686018427387904.0).epsilon(1e-6));
    CHECK(point_count(u) == 8);
}

TEST_CASE("intersection and difference", "[polyset]") {
    const PolySet a = {{box(0, 0, 10, 10), {}}}, b = {{box(5, 0, 20, 10), {}}};
    CHECK(area(combine(Op::Intersection, a, b)) == 50);
    CHECK(area(combine(Op::Difference, a, b)) == 50);
    CHECK(area(combine(Op::Difference, b, a)) == 100);
    CHECK(area(combine(Op::Union, a, b)) == 200);
    CHECK(combine(Op::Intersection, a, {}).empty());
    CHECK(difference_area(a, b) == 150);
    CHECK(difference_area(a, a) == 0);
}

TEST_CASE("random sets agree with the winding number, in each order", "[polyset]") {
    std::mt19937 rng(79);
    const auto at = [&] { return static_cast<std::int32_t>(rng() % 2000001) - 1000000; };
    int checked = 0;
    for (int n = 0; n < 60; ++n) {
        PolySet s(1 + rng() % 8);
        for (Region& g : s)
            for (std::size_t k = 3 + rng() % 4; k > 0; --k) {
                const std::int32_t x = at();
                g.outline.push_back({x, at()});
            }
        const PolySet u = unite(s), v = unite(shuffled(s, 7));
        CHECK(difference_area(u, v) < 1e8);  // the rounding only: 1e8 nm^2 of up to 4e12
        for (int k = 0; k < 200; ++k) {
            const double x = at() + 0.5, y = at() + 0.5;
            if (oracle::edge_distance(s, x, y) < 100) continue;
            ++checked;
            REQUIRE(oracle::inside(u, x, y) == oracle::inside(s, x, y));
        }
    }
    CHECK(checked > 10000);
}

TEST_CASE("comparison of sets", "[compare]") {
    const PolySet a = {{box(0, 0, 10, 10), {reversed(box(2, 2, 4, 4)), reversed(box(6, 6, 8, 8))}}, {box(20, 0, 30, 10), {}}};
    PolySet b = {a[1], a[0]};
    std::rotate(b[1].outline.begin(), b[1].outline.begin() + 2, b[1].outline.end());
    std::swap(b[1].holes[0], b[1].holes[1]);
    CHECK(match(a, a) == Match::Identical);
    CHECK(match(a, b) == Match::SameRings);
    b[0].outline[0].x += 1;
    CHECK(match(a, b) == Match::Different);
    // One corner moved 1 nm: the old corner is 1 nm from the new edge, less its small turn.
    CHECK(max_shift(a, b) == Catch::Approx(10 / std::hypot(10, 1)));
    CHECK(max_shift(a, a) == 0);
    CHECK(max_shift(a, {a[0]}) == 20);  // the far side of the second square
    CHECK(std::isinf(max_shift(a, {})));
    CHECK(max_shift({}, {}) == 0);
    CHECK(canonical({Region{}}) == PolySet{Region{}});
    // A ring that goes through its lowest point two times has one canonical form.
    const Ring pinched = {{0, 0}, {5, 1}, {5, 0}, {0, 0}, {-0, 5}, {1, 5}};
    Ring turned = pinched;
    std::rotate(turned.begin(), turned.begin() + 3, turned.end());
    CHECK(canonical({{pinched, {}}}) == canonical({{turned, {}}}));
    // Outlines that are equal: the holes decide.
    CHECK(match({{box(0, 0, 9, 9), {box(1, 1, 2, 2)}}, {box(0, 0, 9, 9), {}}}, {{box(0, 0, 9, 9), {}}, {box(0, 0, 9, 9), {box(1, 1, 2, 2)}}}) ==
          Match::SameRings);
    CHECK(calculated_points(a, a) == 0);
    PolySet many;
    for (std::int32_t i = 0; i < 20; ++i) many.push_back({box(i, 0, i + 1, 1), {}});
    CHECK(shuffled(many, 1) != many);
    CHECK(shuffled(many, 1) == shuffled(many, 1));
    CHECK(canonical(shuffled(many, 1)) == canonical(many));
}

TEST_CASE("case files", "[compare]") {
    const std::string set = " 1\nregion 2\n4 0 0 9 0 9 9 0 9\n3 1 1 1 2 2 2\n";
    const std::string good = "polyset-cases 1\ncase F.Cu/net1 3\nset input" + set + "set union" + set + "set simplify 0\nend\n";
    std::istringstream in(good);
    const std::vector<Case> c = read_cases(in);
    REQUIRE(c.size() == 1);
    CHECK(c[0].name == "F.Cu/net1");
    CHECK(c[0].items == 3);
    REQUIRE(c[0].input.size() == 1);
    CHECK(c[0].input[0].outline == box(0, 0, 9, 9));
    CHECK(c[0].input[0].holes == std::vector<Ring>{{{1, 1}, {1, 2}, {2, 2}}});
    CHECK(c[0].kicad_union == c[0].input);
    CHECK(c[0].kicad_simplify.empty());
    // Each file that stops early is refused.
    for (std::size_t n = 0; n + 4 < good.size(); n += 3) {
        std::istringstream cut(good.substr(0, n));
        CHECK_THROWS_AS(read_cases(cut), std::runtime_error);
    }
    for (const char* bad : {"other 1 end", "polyset-cases 2 end", "polyset-cases 1 cases", "polyset-cases 1 case a 1 set input 1 region 0",
                            "polyset-cases 1 case a 1 set union 0", "polyset-cases 1 case a 1 set input 1 region 1 1 9999999999 0"}) {
        std::istringstream s(bad);
        CHECK_THROWS_AS(read_cases(s), std::runtime_error);
    }
}

TEST_CASE("KiCad 10.0.9 BooleanAdd gives these points in this order", "[polyset]") {
    // pcbnew.SHAPE_POLY_SET.BooleanAdd with an empty clip. Keep collinear points.
    const hd::PolySet squares = {{box(0, 0, 100, 100), {}}, {box(50, 50, 150, 150), {}}};
    CHECK(unite(squares) == PolySet{{{{100, 50}, {150, 50}, {150, 150}, {50, 150}, {50, 100}, {0, 100}, {0, 0}, {100, 0}}, {}}});
    const PolySet crossing = {{{{0, 0}, {20, 20}, {0, 20}}, {}}, {{{0, 10}, {20, 0}, {20, -10}, {0, -10}}, {}}};
    CHECK(unite(crossing) == PolySet{{{{20, 0}, {6, 6}, {20, 20}, {0, 20}, {0, 0}, {0, -10}, {20, -10}}, {}}});
}

TEST_CASE("KiCad 10.0.9 Simplify splits an exterior connection before union", "[polyset]") {
    const Region joined{{{0, 0}, {100, 0}, {100, 50}, {200, 50}, {200, 0}, {300, 0},
                         {300, 100}, {200, 100}, {200, 51}, {99, 50}, {100, 100}, {0, 100}}, {}};
    // pcbnew.SHAPE_POLY_SET.Simplify splits the edges one nanometre apart.
    REQUIRE(unite({joined}).size() == 1);
    CHECK(simplify({joined}) == PolySet{
        {{{100, 50}, {99, 50}, {100, 100}, {0, 100}, {0, 0}, {100, 0}}, {}},
        {{{300, 100}, {200, 100}, {200, 51}, {200, 50}, {200, 0}, {300, 0}}, {}}});
    Region vertical = joined;
    for (auto& p : vertical.outline) std::swap(p.x, p.y);
    CHECK(simplify({vertical}).size() == 2);
    const PolySet covered{joined, {box(120, 20, 180, 80), {}}};
    CHECK(simplify(covered) == unite(covered));
    // An odd edge count changes the layout of the tree. A second split
    // must use the shorter outline and preserve the point order.
    Region odd = joined;
    odd.outline.insert(odd.outline.begin() + 1, {50, 0});
    // Rotate the two sides of the connection through every leaf in
    // the even and odd trees. Pin both vertex order and region order.
    for (auto shape : {joined, odd}) {
        PolySet expected{{{{100, 50}, {99, 50}, {100, 100}, {0, 100}, {0, 0}, {100, 0}}, {}},
                         {{{300, 100}, {200, 100}, {200, 51}, {200, 50}, {200, 0}, {300, 0}}, {}}};
        auto& ring = shape.outline;
        if (ring.size() == 13) expected[0].outline.insert(expected[0].outline.end() - 1, {50, 0});
        for (int direction = 0; direction < 2; ++direction) {
            for (std::size_t i = 0; i < ring.size(); ++i) {
                CAPTURE(direction, i, ring.size());
                CHECK(simplify({shape}) == expected);
                std::rotate(ring.begin(), ring.begin() + 1, ring.end());
            }
            std::reverse(ring.begin(), ring.end());
        }
    }
    Region second = odd;
    for (auto& p : second.outline) p.x -= 400;
    const auto separate = simplify({odd, second});
    REQUIRE(separate.size() == 4);
    CHECK(area(separate) == 2 * area(simplify({odd})));
    CHECK(simplify({odd, {box(120, 20, 180, 80), {}}}) == unite({odd, {box(120, 20, 180, 80), {}}}));
    Region wide = joined;
    wide.outline[8].y = 62;
    CHECK(simplify({wide}) == unite({wide}));
    CHECK(simplify({}).empty());
    CHECK(simplify({Region{}, {{{1, 1}, {1, 1}, {1, 1}, {1, 1}}, {}}}).empty());
    CHECK_THROWS_AS(simplify({{box(INT32_MIN, 0, INT32_MAX, 200), {}}}), std::overflow_error);
}

TEST_CASE("offset grows and shrinks outlines and holes in whole nm", "[polyset]") {
    const hd::PolySet square{{box(0, 0, 100, 100), {}}};
    // pcbnew 10.0.9 Inflate(10, CORNER_STRATEGY_ROUND_ALL_CORNERS, 1).
    CHECK(offset(square, 10, Join::Round, 1) == PolySet{
        {{{107, -7}, {110, 0}, {110, 100}, {107, 107}, {100, 110}, {0, 110},
          {-7, 107}, {-10, 100}, {-10, 0}, {-7, -7}, {0, -10}, {100, -10}}, {}}});
    CHECK(area(offset(square, 10, Join::Miter)) == 14400);
    CHECK(area(offset(square, -10, Join::AllowAcute)) == 6400);
    CHECK(point_count(offset(square, 10, Join::Square)) == 8);
    CHECK(point_count(offset(square, 10000, Join::Round, 1)) > point_count(offset(square, 10000)));
    CHECK(area(offset(square, 0)) == 10000);
    CHECK(offset(square, -50).empty());
    CHECK(offset({}, 100).empty());
    CHECK_THROWS_AS(offset(square, INT32_MIN), std::overflow_error);
    CHECK(offset({Region{}}, 10).empty());
    const PolySet frame{{reversed(box(0, 0, 100, 100)), {box(20, 20, 80, 80)}}};
    const auto bigger = offset(frame, 5, Join::Miter);
    REQUIRE(bigger.size() == 1);
    REQUIRE(bigger[0].holes.size() == 1);
    CHECK(area(bigger) == 110 * 110 - 50 * 50);
    CHECK(offset(frame, -10, Join::Miter).empty());
    CHECK(offset({square[0], {box(110, 0, 210, 100), {}}}, 10).size() == 1);
    CHECK_THROWS_AS(offset({{box(INT32_MAX - 500, 0, INT32_MAX, 500), {}}}, 1, Join::Miter), std::overflow_error);
    CHECK_THROWS_AS(offset({{box(INT32_MIN, 0, INT32_MIN + 500, 500), {}}}, 1, Join::Miter), std::overflow_error);
}

TEST_CASE("inscribed hole touching outline at every vertex stays a hole", "[polyset]") {
    // Regression from fuzz_polyset (PR #30): Clipper2 2.0.1's Path2ContainsPath1 returns false
    // when every vertex of a hole lies on its parent outline, putting the negative-area hole at
    // the top level of PolyTree64. from_tree must re-attach it so outlines stay positive and
    // holes stay negative.
    SECTION("exact CI crash triangles (hole-only and positive forms)") {
        const PolySet s_holes = {
            {{{250000, 250000}, {250000, 250000}, {250000, 250000}}, {{{250000, 250000}, {250000, 0}, {0, 0}}}},
            {{}, {{{250000, 250000}, {0, 90000}, {250000, 57622}}}},
            {{}, {{{0, 250000}, {250000, 250000}, {250000, 250000}, {0, 0}, {250000, 250000}}}},
        };
        const PolySet t_holes = {{{}, {{{250000, 250000}, {57622, 0}, {250000, 140000}}}}};
        const PolySet s_pos = {
            {{{0, 0}, {250000, 0}, {250000, 250000}}, {}},
            {{{250000, 250000}, {0, 90000}, {250000, 57622}}, {}},
        };
        const PolySet t_pos = {{{{250000, 250000}, {57622, 0}, {250000, 140000}}, {}}};

        for (const auto& [s, t] : std::vector<std::pair<PolySet, PolySet>>{{s_holes, t_holes}, {s_pos, t_pos}}) {
            const PolySet r = combine(Op::Difference, s, t);
            REQUIRE(r.size() == 1);
            REQUIRE(r[0].holes.size() == 1);
            CHECK(signed_area(r[0].outline) == 38914400000.0);
            CHECK(signed_area(r[0].holes[0]) == -10580790000.0);
            CHECK(area(r) == 28333610000.0);
            CHECK_FALSE(oracle::inside(r, 185123.5, 94321.5));
            CHECK_FALSE(oracle::inside(r, 245123.5, 184321.5));
            CHECK(oracle::inside(r, 10000.0, 5000.0));
            // Feeding the repaired result back into unite keeps the hole negative.
            CHECK(area(unite(r)) == 28333610000.0);
        }
    }

    SECTION("non-convex inscribed dart hole with collinear vertex, island, C-shape and outer frame") {
        // Outer notched polygon A: every vertex of the non-convex dart hole H lies on A's
        // boundary, and H's reflex vertex (600, 500) lies strictly inside the ear of H's
        // lexicographically smallest vertex (0, 500).
        const Ring notched = {{0, 0}, {1000, 0}, {600, 500}, {1000, 1000}, {0, 1000}};
        // Add a collinear vertex (500, 250) on the edge (0,500)-(1000,0) and an interior island.
        const Ring dart = {{0, 500}, {500, 250}, {1000, 0}, {600, 500}, {1000, 1000}};
        // A larger outer frame containing A inside its hole, a disjoint box, and a C-shape whose
        // bounding box covers A without containing (300, 500).
        const Region frame{box(-500, -500, 1500, 1500), {box(-200, -200, 1200, 1200)}};
        const Region c_shape{{{-600, -600}, {1600, -600}, {1600, -550}, {-550, -550},
                              {-550, 1550}, {1600, 1550}, {1600, 1600}, {-600, 1600}}, {}};
        const Region island{box(250, 480, 350, 520), {}};
        const Region far_box{box(3000, 0, 4000, 1000), {}};

        // Subtract dart from notched, keeping an island inside dart (by excluding island from clip).
        const PolySet subj = {{notched, {}}, frame, c_shape, far_box};
        const PolySet clip = {{{dart, {island.outline}}}};
        const PolySet r = combine(Op::Difference, subj, clip);
        for (const Region& g : r) {
            CHECK(signed_area(g.outline) > 0.0);
            for (const Ring& h : g.holes) CHECK(signed_area(h) < 0.0);
        }
        // Inside the island: solid; inside dart outside island: hole; inside notched outside dart: solid.
        CHECK(oracle::inside(r, 300.0, 500.0));
        CHECK_FALSE(oracle::inside(r, 500.0, 500.0));
        CHECK_FALSE(oracle::inside(r, 150.0, 500.0));
        CHECK(oracle::inside(r, 100.0, 100.0));
        CHECK(oracle::inside(r, 100.0, 900.0));
        CHECK(oracle::inside(r, 3500.0, 500.0));
        CHECK(oracle::inside(r, -350.0, 0.0));
    }

    SECTION("positive island at hole level stays identical to KiCad importPolyPath") {
        // random238 from tools/polyset/kicad_union.py --random 3000: an island inside a hole
        // whose vertices all lie on the hole boundary is placed by Clipper2 2.0.1 at the hole
        // level (level 2) with positive area. KiCad 10.0.9 imports that ring as a hole entry of
        // the outer region (seen in 190/3000 random cases), and NonZero winding / area() stay exact.
        const PolySet s = {
            {{{9829315, 18714777}, {9829315, 18545665}, {14803664, 2700485}}, {}},
            {{{15157922, 4531580}, {12398579, 2036375}, {3953869, 2036375}, {3953869, 905040},
              {3247602, 6248851}, {11891079, 16906243}, {11891079, 5777126}}, {}},
            {{{14485383, 16978299}, {12937901, 8513940}, {5074342, 14621064},
              {9967929, 14621064}, {9967929, 3282630}}, {}},
        };
        const PolySet u = unite(s);
        REQUIRE(u.size() == 1);
        REQUIRE(u[0].holes.size() == 2);
        CHECK(signed_area(u[0].outline) > 0.0);
        CHECK(signed_area(u[0].holes[0]) < 0.0);
        CHECK(signed_area(u[0].holes[1]) > 0.0);
        // Inside the positive-area island at hole level: solid under NonZero winding.
        CHECK(oracle::inside(u, 11905000.0, 9240000.0));
        // Inside the enclosing hole outside the island: empty.
        CHECK_FALSE(oracle::inside(u, 11000000.0, 8000000.0));
        CHECK(oracle::inside(u, 11905000.0, 9240000.0) == oracle::inside(s, 11905000.0, 9240000.0));
        CHECK(oracle::inside(u, 11000000.0, 8000000.0) == oracle::inside(s, 11000000.0, 8000000.0));
        CHECK(unite(u) == u);
    }

    SECTION("orphan hole in Difference matches KiCad 10.0.9 and normalizes under unite") {
        // Minimized from CI fuzz_polyset 76-byte reproducer: a clip Region whose outline is
        // degenerate and whose hole crosses the subject outline. Both KiCad 10.0.9's
        // SHAPE_POLY_SET::BooleanSubtract and hd::polyset::combine(Difference) match Clipper2
        // 2.0.1 (area 22499952572), while uniting the clip first produces a positive outline and
        // exact set subtraction (area 18899940000).
        const PolySet subj = {{{{210000, 70000}, {220000, 280000}, {0, 160000}}, {}}};
        const PolySet orphan_clip = {{{{190000, 190000}},
                                      {{{190000, 190000}, {190000, 100000}, {110000, 210000}, {70000, 220000}}}}};
        const PolySet raw_diff = combine(Op::Difference, subj, orphan_clip);
        CHECK(raw_diff == combine(Op::Difference, subj, orphan_clip));
        REQUIRE(raw_diff.size() == 1);
        CHECK(area(raw_diff) == Catch::Approx(22499952572.0).margin(1.0));

        const PolySet norm_clip = unite(orphan_clip);
        REQUIRE(norm_clip.size() == 1);
        CHECK(signed_area(norm_clip[0].outline) > 0.0);
        const PolySet norm_diff = combine(Op::Difference, subj, norm_clip);
        CHECK(area(norm_diff) == Catch::Approx(18899940000.0).margin(1.0));
        CHECK_FALSE(oracle::inside(norm_diff, 185123.5, 184321.5));
        CHECK(oracle::inside(norm_diff, 50000.0, 160000.0));
    }

    SECTION("sub-nanometre near-collinear pinch vertex in Union matches KiCad 10.0.9") {
        // Minimized from CI fuzz_polyset 153-byte reproducer: vertex (121941, 148678) shared by
        // v[0] and v[2] lies 0.3 nm from u[0]'s edge (152454, 115818)-(68548, 206179). Both
        // Clipper2 2.0.1 and KiCad 10.0.9 SHAPE_POLY_SET::BooleanAdd return 1 outline of 29 points
        // (area 48300623431.5), while shifting the pinch vertex by 1 nm restores the enclosed hole.
        const PolySet u = {
            {{{152454, 115818}, {68548, 206179}, {206179, 206179}, {260000, 287844}, {53069, 222847},
              {0, 280000}, {12482, 210099}, {0, 206179}, {13182, 206179}, {50000, 0}}, {}},
            {{{280000, 260000}, {270148, 276142}, {269102, 247680}}, {}},
            {{{269102, 247680}, {152454, 115818}, {260000, 0}}, {}},
        };
        const PolySet v = {
            {{{218373, 215069}, {206179, 206179}, {207505, 271223}, {200000, 310000},
              {121941, 148678}, {260000, 0}}, {}},
            {{{274769, 256186}, {280000, 260000}, {274989, 260000}, {260000, 260000},
              {207844, 287844}, {207505, 271223}, {218373, 215069}}, {}},
            {{{121941, 148678}, {0, 280000}, {50000, 0}}, {}},
        };
        const PolySet r = combine(Op::Union, u, v);
        CHECK(r == combine(Op::Union, u, v));
        REQUIRE(r.size() == 1);
        CHECK(r[0].outline.size() == 29);
        CHECK(r[0].holes.empty());
        CHECK(area(r) == Catch::Approx(48300623431.5).margin(1.0));

        PolySet v_shifted = v;
        v_shifted[0].outline[4].x -= 1;
        v_shifted[2].outline[0].x -= 1;
        const PolySet rs = combine(Op::Union, u, v_shifted);
        REQUIRE(rs.size() == 1);
        REQUIRE(rs[0].holes.size() == 1);
        CHECK_FALSE(oracle::inside(rs, 125123.5, 184321.5));
        CHECK(area(rs) == Catch::Approx(45965760037.0).margin(1.0));
    }

    SECTION("exact vertex-on-edge pinch in single-pass unite matches KiCad 10.0.9") {
        // Minimized from CI fuzz_polyset 84-byte reproducer (crash-b87e673b): vertex (80000, 230000)
        // of s[2] lies exactly on s[1]'s diagonal (0, 310000)-(310000, 0). Truncation of the
        // s[1]-s[3] crossing to (220526, 89473) shifts that edge 0.36 nm past (80000, 230000),
        // causing Clipper2 2.0.1's DoSplitOp (and KiCad 10.0.9 SHAPE_POLY_SET::BooleanAdd) to drop
        // the 2.749e9 nm^2 enclosed triangular hole and emit the exact same 13-point outline.
        const PolySet s = {
            {{{230000, 230000}, {230000, 230000}, {230000, 0}, {230000, 230000}, {236993, 230000}, {230000, 230000}}, {}},
            {{{80000, 260000}, {310000, 0}, {0, 310000}, {150074, 270000}}, {}},
            {{{90000, 22442}, {80000, 230000}, {230000, 40000}}, {}},
            {{{230000, 20000}, {200000, 240000}, {310000, 220000}}, {}},
        };
        const PolySet u = unite(s);
        CHECK(u == unite(s));
        REQUIRE(u.size() == 1);
        CHECK(u[0].holes.empty());
        CHECK(u[0].outline == Ring{{80000, 229998}, {90000, 22442}, {227318, 39663}, {230000, 20000},
                                   {247142, 62857}, {310000, 0}, {249401, 68502}, {310000, 220000},
                                   {200000, 240000}, {218644, 103271}, {80000, 260000}, {150074, 270000},
                                   {0, 310000}});
        CHECK(area(u) == Catch::Approx(35676764722.0).margin(1.0));

        // Shifting the pinch vertex 1 nm off the diagonal opens or closes the bay cleanly.
        PolySet s_open = s;
        s_open[2].outline[1].y -= 1;
        const PolySet u_open = unite(s_open);
        REQUIRE(u_open.size() == 1);
        CHECK(u_open[0].holes.empty());
        CHECK_FALSE(oracle::inside(u_open, 125123.5, 184321.5));
        CHECK(area(u_open) == Catch::Approx(32927890636.0).margin(1.0));

        PolySet s_closed = s;
        s_closed[2].outline[1].y += 1;
        const PolySet u_closed = unite(s_closed);
        REQUIRE(u_closed.size() == 1);
        REQUIRE(u_closed[0].holes.size() == 1);
        CHECK_FALSE(oracle::inside(u_closed, 125123.5, 184321.5));
        CHECK(area(u_closed) == Catch::Approx(32928019580.5).margin(1.0));
    }
}

namespace {
Ring pointed(int reach, int width) {
    return {{-1000000, -width}, {0, -width}, {0, -width / 2}, {reach, 0},
            {0, width - width / 2}, {0, width}, {-1000000, width}};
}
}  // namespace

TEST_CASE("sliver limits are strict on angle and width", "[sliver][polyset]") {
    // This integer approximation of tan(10 degrees) gives the same double
    // as the cosine limit in KiCad's calculation. Move the tip by one nm.
    const int reach = 266386578, width = 93942282;
    const auto tips = [](int x, int w) { return slivers({{pointed(x, w), {}}}); };
    CHECK(tips(reach - 1, width).empty());
    CHECK(tips(reach, width).empty());
    CHECK(tips(reach + 1, width).size() == 1);
    CHECK(tips(500000, 79999).empty());
    CHECK(tips(500000, 80000).empty());
    const auto found = tips(500000, 80001);
    REQUIRE(found.size() == 1);
    CHECK(found[0].tip == Point{500000, 0});
    CHECK(found[0].angle == Catch::Approx(9.14795638).margin(0.001));
    CHECK(tips(1000000000, 80001).empty());  // too close to zero degrees
}

TEST_CASE("slivers use outer contours and skip very short edges", "[sliver][polyset]") {
    const Ring r = pointed(500000, 90000);
    CHECK(slivers({{box(-2000000, -2000000, 2000000, 2000000), {reversed(r)}}}).empty());
    CHECK(slivers({{{r[0], r[2], r[3], r[4], r[6]}, {}}}).empty());
    CHECK(slivers({{{{0, 0}, {2, 0}, {3, 1}, {2, 2}, {1, 2}, {0, 1}}, {}}}).empty());
    Ring short_edge = r;
    short_edge.insert(short_edge.begin() + 4, {499999, 1});
    const auto tips = slivers({{short_edge, {}}});
    REQUIRE(tips.size() == 1);
    CHECK(tips.front().tip == r[3]);
    Ring notch = r;
    notch[3].x = -500000;
    CHECK(slivers({{notch, {}}}).empty());
    Ring wide = r;
    wide[3].x = INT32_MIN;
    CHECK_THROWS_AS(slivers({{wide, {}}}), std::overflow_error);
}

namespace {
// Regular N-gon centred at (cx, cy) with radius r; ccw=true for positive area.
Ring ngon(std::int32_t cx, std::int32_t cy, std::int32_t r, int n, bool ccw = true) {
    Ring out;
    out.reserve(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        const double a = (ccw ? 1.0 : -1.0) * (2.0 * 3.14159265358979323846 * i / n);
        out.push_back({cx + static_cast<std::int32_t>(std::llround(r * std::cos(a))),
                       cy + static_cast<std::int32_t>(std::llround(r * std::sin(a)))});
    }
    return out;
}

// Build a fractured plane ring (>= 64 vertices) from an outline and disjoint holes.
Ring make_fractured_plane(const Ring& outline, const std::vector<Ring>& holes) {
    auto rings = fracture({{outline, holes}});
    REQUIRE(rings.size() == 1);
    return std::move(rings[0]);
}
}  // namespace

TEST_CASE("simplify keeps scan lines from distant contours", "[polyset]") {
    // Reduced from vme-wren, Top_Layer/net210. At y = 154681380 the
    // rounded x coordinates of the first two triangles change order.
    const PolySet shapes{
        {{{91693685, 154912971}, {90686569, 154725471}, {90666124, 154649170}}, {}},
        {{{90666125, 154649171}, {90686569, 154725471}, {90726065, 154793880}}, {}},
        {{{178291125, 154457679}, {178270681, 154381379}, {177751065, 154681380}}, {}}};
    const auto result = simplify(shapes);
    REQUIRE(result.size() == 2);
    REQUIRE(result[0].outline.size() == 6);
    CHECK(simplify_cached(shapes, nullptr, {}) == result);
    CHECK(result[0].outline[4] == Point{90674755, 154681380});
    CHECK(fracture(shapes) == std::vector<Ring>{result[0].outline, result[1].outline});

    // The large-layer sort must keep the distant height even if
    // hundreds of other contours supply the same scan lines.
    auto rows = shapes;
    for (int x = 0; x < 300; ++x)
        rows.push_back({box(x * 100, -200, x * 100 + 50, -100), {}});
    const auto sorted = simplify_cached(rows, nullptr, {});
    REQUIRE(sorted.size() == 302);
    CHECK(sorted[0] == result[0]);
    CHECK(sorted[1] == result[1]);

    // A flat contour or a repeated point does not supply a scan line.
    auto flat = shapes;
    auto& r = flat.back().outline;
    for (auto& p : r) p.y = 154681380;
    CHECK(simplify_cached(flat, nullptr, {}) == simplify(flat));
    r[0].y -= 100;
    r[1] = r[0];
    CHECK(simplify_cached(flat, nullptr, {}) == simplify(flat));
    CHECK(result == unite(shapes));
}

TEST_CASE("Separate copper groups keep the order of their first input", "[polyset]") {
    const auto plane = make_fractured_plane(box(1000, 0, 5000, 4000), {ngon(3000, 2000, 800, 64, false)});
    const Region first{box(0, 0, 1200, 300), {}};
    const Region other{box(8000, 0, 8700, 300), {}};
    const Region last{box(7000, 0, 8200, 300), {}};
    const Region island{box(2900, 1900, 3100, 2100), {}};
    const PolySet input{first, other, {}, {plane, {}}, island, last};
    PlaneCache cache(1);
    const auto actual = simplify_cached(input, &cache, {SIZE_MAX, SIZE_MAX, SIZE_MAX, 0});
    REQUIRE(cache.slots[0].plane);
    REQUIRE(actual.size() == 3);
    CHECK(actual[0] == simplify({first, {plane, {}}}).front());
    CHECK(actual[1] == simplify({other, last}).front());
    CHECK(actual[2] == simplify({island}).front());
}

TEST_CASE("A plane keeps the scan lines of absorbed copper across zero", "[polyset]") {
    // Move the crossing above to y = 0, on the boundary between two
    // strips. The triangles touch the plane. The small rectangles are
    // entirely inside it and supply the height that changes their union.
    // Exercise both the full sort and the strip index.
    const int vertices = GENERATE(64, 4608);
    const auto plane = make_fractured_plane(box(89000000, -500000, 90670000, 500000),
                                            {ngon(89500000, -300000, 100000, vertices, false)});
    PolySet input{{plane, {}},
                  {{{91693685, 231591}, {90686569, 44091}, {90666124, -32210}}, {}},
                  {{{90666125, -32209}, {90686569, 44091}, {90726065, 112500}}, {}}};
    for (int i = 0; i < 1024; ++i) {
        const int x = 90000000 + 500 * i;
        input.push_back({box(x, 0, x + 100, 100), {}});
    }
    PlaneCache cache(1);
    const auto result = simplify_cached(input, &cache, {0});
    REQUIRE(cache.slots[0].plane);
    REQUIRE(result.size() == 1);
    CHECK(std::ranges::find(result.front().outline, Point{90674755, 0}) != result.front().outline.end());
    CHECK(result == simplify(input));
    input.front().outline.clear();
    CHECK(simplify_cached(input, &cache, {0}) == result);
}

namespace {
PolySet layer_union(PolySet input) { return simplify_cached(std::move(input), nullptr, {}); }
}  // namespace

TEST_CASE("A track can meet a diagonal hole edge at either end or along its closing edge", "[polyset]") {
    const Ring hole{{-1000, 0}, {0, 1000}, {1000, 0}, {0, -1000}};
    const Ring plane = make_fractured_plane(ngon(0, 0, 5000, 80, true), {hole});
    for (int sign : {-1, 1}) {
        for (int gap : {-1, 0, 1}) {
            CAPTURE(sign, gap);
            Ring track = box(200, 200, 500, 500 - gap);
            for (auto& p : track) p.x *= sign;
            for (int i = 0; i < 4; ++i) {
                std::rotate(track.begin(), track.begin() + 1, track.end());
                const PolySet in{{plane, {}}, {track, {}}};
                PlaneCache cache(1);
                const auto got = simplify_cached(in, &cache, {0});
                REQUIRE(cache.slots[0].plane);
                const auto expected = unite(in);
                CHECK(got.size() == expected.size());
                CHECK(area(got) == area(expected));
                CHECK(point_count(got) == point_count(expected));
            }
        }
    }
}

TEST_CASE("A thin tip inside a plane hole cannot hide an island sliver", "[polyset][sliver]") {
    // KiCad 10.0.9 Simplify removes the two vertices at the end of the
    // thin tip. The island then has no connection to the plane.
    Ring plane;
    for (int i = 0; i < 64; ++i) plane.push_back({i * 25000, 0});
    plane.insert(plane.end(), {{1600000, 0}, {1600000, 1600000}, {0, 1600000}, {0, 800000},
                               {400000, 800000}, {400000, 1200000}, {799998, 1200000}, {799641, 1198571},
                               {799645, 1198572}, {800002, 1200000}, {1200000, 1200000}, {1200000, 400000},
                               {400000, 400000}, {400000, 800000}, {0, 800000}});
    const Ring island{{600000, 850000}, {650000, 800000}, {1000000, 800000}, {1000000, 900000},
                      {850000, 900000}, {799675, 1198700}, {750000, 900000}, {600000, 900000}};
    const PolySet in{{plane, {}}, {island, {}}};
    auto expected = simplify(in);
    REQUIRE(expected.size() == 2);
    const auto tips = slivers(expected);
    REQUIRE(tips.size() == 1);
    REQUIRE(tips.front().tip == Point{799675, 1198700});
    PlaneCache cache(1);
    auto actual = simplify_cached(in, &cache, {0});
    CHECK(slivers(actual) == tips);
    std::ranges::sort(actual, {}, &Region::outline);
    std::ranges::sort(expected, {}, &Region::outline);
    CHECK(actual == expected);
}

TEST_CASE("A plane with a narrow copper tip still needs the exterior waist test", "[polyset][sliver]") {
    // The two long sides do not touch. KiCad treats them as collinear.
    // The probes 10 nm from their midpoint both land outside the plane.
    Ring plane{{0, 0}, {100000, 0}, {100000, 100000}, {50004, 100000},
               {49647, 101429}, {49643, 101428}, {50000, 100000}, {0, 100000}, {0, 50000}};
    Ring hole = ngon(50000, 50000, 10000, 64, false);
    std::rotate(hole.begin(), hole.begin() + 32, hole.end());
    plane.insert(plane.end(), hole.begin(), hole.end());
    plane.push_back(hole.front());
    plane.push_back({0, 50000});
    const PolySet in{{plane, {}}};
    const auto expected = simplify(in);
    REQUIRE(expected.size() == 1);
    REQUIRE(std::ranges::find(expected[0].outline, Point{49647, 101429}) == expected[0].outline.end());
    PlaneCache cache(1);
    CHECK(simplify_cached(in, &cache, {0}) == expected);
}

TEST_CASE("A plane tip splits at the rounded overlap and distance limits", "[polyset][sliver]") {
    // KiCad 10.0.9 Simplify. The first two overlaps have squared lengths
    // of 650 and 653 nm². The other two squared distances round to 101
    // and 100 nm² when both ends of the tip move 1 nm to the left.
    struct Case { int dx, dy, width; bool split; };
    for (Case c : {Case{7, 23, 4, false}, {9, 22, 4, true}, {1718, 3805, 11, false}, {1719, 3805, 11, true}}) {
        CAPTURE(c.dx, c.dy, c.width);
        Ring plane;
        for (int i = 0; i < 64; ++i) plane.push_back({i * 25000, 0});
        const Point tip{800000 - c.dx, 1600000 + c.dy};
        plane.insert(plane.end(), {{1600000, 0}, {1600000, 1600000}, {800000 + c.width, 1600000},
                                   {tip.x + c.width, tip.y}, tip, {800000, 1600000}, {0, 1600000},
                                   {0, 800000}, {400000, 800000}, {400000, 1200000}, {1200000, 1200000},
                                   {1200000, 400000}, {400000, 400000}, {400000, 800000}, {0, 800000}});
        for (bool start_at_tip : {false, true}) {
            CAPTURE(start_at_tip);
            if (start_at_tip) std::rotate(plane.begin(), std::ranges::find(plane, tip), plane.end());
            const PolySet in{{plane, {}}};
            const auto expected = simplify(in);
            REQUIRE(expected.size() == 1);
            const auto& outline = expected.front().outline;
            REQUIRE((std::ranges::find(outline, tip) == outline.end()) == c.split);
            PlaneCache cache(1);
            CHECK(simplify_cached(in, &cache, {0}) == expected);
            // The next layer supplies an empty ring for each stored plane.
            if (cache.slots[0].plane) CHECK(simplify_cached({{}}, &cache, {0}) == expected);
        }
    }
}

TEST_CASE("A disc inside a hole must clear every edge of the hole", "[polyset][sliver]") {
    // The nearest point on the sloping side is (30000, 40000).
    // Check an exact tangent and a 1 nm change on either side.
    const Ring hole{{-100000, -100000}, {-100000, 137500}, {150000, -50000}, {150000, -100000}};
    const Ring plane = make_fractured_plane(ngon(0, 0, 5000000, 80), {hole});
    for (int delta : {-1, 0, 1}) {
        CAPTURE(delta);
        const Ring island{{30000, 40000 + delta}, {-40000 - delta, 30000},
                          {-30000, -40000 - delta}, {40000 + delta, -30000}};
        const PolySet in{{plane, {}}, {island, {}}};
        PlaneCache cache(1);
        auto actual = simplify_cached(in, &cache, {0});
        REQUIRE(cache.slots[0].plane);
        auto expected = simplify(in);
        std::ranges::sort(actual, {}, &Region::outline);
        std::ranges::sort(expected, {}, &Region::outline);
        CHECK(actual == expected);
    }
}

TEST_CASE("A plane must have separate holes and clear bridges", "[polyset]") {
    // Use explicit bridges so that the test can supply invalid contours.
    Ring plane;
    for (int i = 0; i < 64; ++i) plane.push_back({i * 25000, 0});
    plane.insert(plane.end(), {{1600000, 0}, {1600000, 1600000}, {0, 1600000}});
    auto hole = [&](int x, int y) {
        plane.insert(plane.end(), {{0, y}, {x - 100000, y}, {x, y + 100000}, {x + 100000, y},
                                   {x, y - 100000}, {x - 100000, y}, {0, y}});
    };
    bool valid = false;
    SECTION("Two holes have overlapping boxes and separate edges") {
        hole(950000, 750000);
        hole(800000, 600000);
        valid = true;
    }
    SECTION("Two holes touch on diagonal edges") {
        hole(900000, 700000);
        hole(800000, 600000);
    }
    SECTION("A star makes two clockwise turns about its centre") {
        plane.insert(plane.end(), {{0, 600000}, {700000, 600000}, {881000, 659000},
                                   {769000, 505000}, {769000, 695000}, {881000, 541000},
                                   {700000, 600000}, {0, 600000}});
    }
    SECTION("A bridge crosses a separate hole") {
        hole(1200000, 650000);
        hole(800000, 600000);
    }
    SECTION("A hole starts one strip before both long edges of a notch") {
        plane.insert(plane.end() - 1, {{800000, 650000}, {750000, 1600000}});
        hole(800000, 600000);
    }
    const PolySet in{{plane, {}}};
    PlaneCache cache(1);
    auto actual = simplify_cached(in, &cache, {0});
    REQUIRE(cache.slots[0].tried);
    CHECK(static_cast<bool>(cache.slots[0].plane) == valid);
    CHECK(actual == simplify(in));
}

TEST_CASE("A copper island in a plane hole keeps its sliver until copper covers the tip", "[polyset][sliver]") {
    const Ring island = make_fractured_plane(pointed(500000, 90000), {ngon(-500000, 0, 50000, 64, false)});
    struct Case { int right; bool track; bool tip; };
    for (auto [right, track, tip] : {Case{1500000, false, true}, Case{500000, false, true},
                                     Case{400000, false, false}, Case{-1100000, false, false},
                                     Case{1500000, true, false}}) {
        CAPTURE(right, track);
        const Ring outer = make_fractured_plane(box(-3000000, -3000000, 3000000, 3000000),
            {reversed(box(-1500000, -1000000, right, 1000000)), ngon(0, 2000000, 200000, 64, false)});
        PolySet shapes{{outer, {}}, {island, {}}};
        if (track) shapes.push_back({box(200000, -60000, 1800000, 60000), {}});
        for (int order = 0; order < 2; ++order) {
            CAPTURE(order);
            PlaneCache cache(2);
            auto actual = simplify_cached(shapes, &cache, {0, 1});
            REQUIRE(cache.slots[0].plane);
            REQUIRE(cache.slots[1].plane);
            auto expected = unite(shapes);
            // Compare each contour in vertex order. Independent components
            // and holes can arrive in either order.
            std::ranges::sort(actual, {}, &Region::outline);
            std::ranges::sort(expected, {}, &Region::outline);
            REQUIRE(actual.size() == expected.size());
            for (std::size_t k = 0; k < actual.size(); ++k) {
                CAPTURE(k);
                CHECK(actual[k].outline == expected[k].outline);
                CHECK(std::ranges::is_permutation(actual[k].holes, expected[k].holes));
            }
            const auto tips = slivers(actual);
            if (tip) {
                REQUIRE(tips.size() == 1);
                CHECK(tips[0].tip == Point{500000, 0});
            } else {
                CHECK(tips.empty());
            }
            std::swap(shapes[0], shapes[1]);
        }
    }
}

TEST_CASE("simplify un-fractures verified planes and handles every interaction phase", "[polyset]") {
    // Concave notched outer contour (>= 80 vertices along jagged edge) with small, tall, and >48-vertex holes.
    Ring outer;
    outer.push_back({0, 0});
    for (int i = 1; i <= 20; ++i) outer.push_back({i * 40000, (i % 2) ? 2000 : 0});
    outer.push_back({1000000, 0});
    outer.push_back({1000000, 300000});
    outer.push_back({750000, 300000});  // concave notch on the right side
    outer.push_back({750000, 500000});
    outer.push_back({1000000, 500000});
    outer.push_back({1000000, 1000000});
    outer.push_back({0, 1000000});
    // Disjoint holes: small square, 64-vertex large hole (>48), tall hole spanning many bins, and extra small holes.
    std::vector<Ring> holes;
    holes.push_back(reversed(box(100000, 100000, 200000, 200000)));
    holes.push_back(ngon(400000, 300000, 120000, 64, false));
    holes.push_back(reversed(box(620000, 100000, 680000, 900000)));  // tall hole
    for (int k = 0; k < 12; ++k) {
        const std::int32_t y = 550000 + k * 35000;
        holes.push_back(reversed(box(100000, y, 160000, y + 20000)));
    }
    const Ring plane = make_fractured_plane(outer, holes);
    REQUIRE(plane.size() >= 64);

    const PolySet ref_alone = unite({{plane, {}}});

    SECTION("untouched verified plane matches unite") {
        const PolySet s = layer_union({{plane, {}}});
        REQUIRE(s.size() == 1);
        CHECK(s[0].holes.size() == holes.size());
        CHECK(area(s) == Catch::Approx(area(ref_alone)));
    }

    SECTION("Phase B absorption, Phase D hole/outside/enclosing/touch, Phase E untouched hole bypass") {
        PolySet in;
        in.push_back({plane, {}});
        // Strictly inside solid copper -> absorbed in Phase B.
        in.push_back({box(250000, 600000, 300000, 650000), {}});
        // Strictly inside small hole -> independent region.
        in.push_back({box(120000, 120000, 180000, 180000), {}});
        // Strictly inside >48-vertex hole -> exercises lazy hole RingIndex in Phase D.
        in.push_back({box(380000, 280000, 420000, 320000), {}});
        // Inside concave notch (overlaps o_box, outside outline) -> independent region.
        in.push_back({box(800000, 350000, 950000, 450000), {}});
        // Disjoint outside o_box -> independent singleton strictly-convex region.
        in.push_back({reversed(box(1200000, 100000, 1300000, 200000)), {}});
        // Touching the >48-vertex hole -> merges with plane in Phase E while bypassing untouched holes.
        in.push_back({box(460000, 290000, 560000, 310000), {}});
        // Touching a small hole -> also merges with plane.
        in.push_back({box(150000, 560000, 220000, 565000), {}});
        // Item touching outline -> exercises touches_ring on o_index.
        in.push_back({box(-20000, 400000, 20000, 450000), {}});

        const PolySet got = layer_union(in);
        const PolySet ref = unite(in);
        CHECK(got.size() == ref.size());
        CHECK(area(got) == Catch::Approx(area(ref)));
    }

    SECTION("Phase D item enclosing verified plane and item with holes") {
        PolySet in;
        in.push_back({plane, {}});
        // Outer frame enclosing the entire plane (overlaps o_box, ring[0] outside o_index, encloses p.outline[0]).
        in.push_back({box(-100000, -100000, 1100000, 1100000), {}});
        const PolySet got = layer_union(in);
        CHECK(got.size() == 1);
        CHECK(got[0].holes.empty());
        CHECK(area(got) == Catch::Approx(1200000.0 * 1200000.0));

        PolySet with_hole;
        with_hole.push_back({plane, {}});
        with_hole.push_back({box(240000, 600000, 320000, 680000), {reversed(box(260000, 620000, 300000, 660000))}});
        CHECK(area(layer_union(with_hole)) == Catch::Approx(area(unite(with_hole))));
    }

    SECTION("Phase D and E multi-plane merge and disjoint planes") {
        // Second plane translated far away (disjoint) and third overlapping the first.
        Ring p2_outer = outer;
        for (Point& q : p2_outer) q.x += 2000000;
        std::vector<Ring> p2_holes = holes;
        for (Ring& h : p2_holes)
            for (Point& q : h) q.x += 2000000;
        const Ring plane2 = make_fractured_plane(p2_outer, p2_holes);

        Ring p3_outer = outer;
        for (Point& q : p3_outer) {
            q.x += 500000;
            q.y += 500000;
        }
        std::vector<Ring> p3_holes = {reversed(box(600000, 600000, 700000, 700000)),
                                      ngon(900000, 800000, 80000, 64, false)};
        const Ring plane3 = make_fractured_plane(p3_outer, p3_holes);

        PolySet in{{plane, {}}, {plane2, {}}, {plane3, {}}};
        const PolySet got = layer_union(in);
        const PolySet ref = unite(in);
        CHECK(got.size() == ref.size());
        CHECK(area(got) == Catch::Approx(area(ref)));
    }

    SECTION("Phase E multi-outline hole re-attachment") {
        // Plane with an item inside a large touched hole creating a second outline (sub_res.size() == 2)
        // while the remaining untouched holes re-attach to the >48-vertex outer contour via RingIndex.
        PolySet in;
        in.push_back({plane, {}});
        // Two overlapping rectangles inside the 64-vertex hole that touch the hole boundary on one side
        // plus an item with a hole enclosing another outline so sub_res has multiple outlines.
        Ring frame_out = box(-50000, -50000, 1050000, 1050000);
        // Actually add an island inside a large hole connected by a thin bridge, or simply a second
        // outline created by a self-intersecting touching ring (exterior waist split in simplify_raw).
        Ring bowtie_touch = {
            {-100000, 200000}, {0, 200000}, {0, 250000}, {-100000, 250000},
            {-100000, 240000}, {-50000, 240000}, {-50000, 240000}, {-100000, 240000},
        };
        (void)frame_out;
        (void)bowtie_touch;
        // A ring with an exterior waist that touches plane.outline splits into 2 outlines in simplify_raw!
        Ring split_item = {
            {-200000, 100000}, {-100000, 100000}, {-100000, 150000}, {-50000, 150000},
            {-50000, 100000},  {50000, 100000},   {50000, 200000},   {-50000, 200000},
            {-50000, 150000},  {-100000, 150000}, {-100000, 200000}, {-200000, 200000},
        };
        in.push_back({split_item, {}});
        const PolySet got = layer_union(in);
        const PolySet ref = unite({{plane, {}}, {box(-200000, 100000, -100000, 200000), {}},
                                   {box(-50000, 100000, 50000, 200000), {}}});
        CHECK(got.size() == ref.size());
        CHECK(area(got) == Catch::Approx(area(ref)));
    }

    SECTION("PlaneCache reuse across simplify_cached and fracture_cached") {
        PlaneCache cache(2);
        // Slot 0: verified fractured plane; Slot 1: non-fractured 64-vertex circle (fails try_unfracture).
        const Ring non_frac = ngon(2000000, 2000000, 100000, 64, true);
        PolySet first{{plane, {}}, {non_frac, {}}};
        const PolySet r1 = simplify_cached(first, &cache, {0, 1});
        CHECK(cache.slots[0].tried);
        CHECK(cache.slots[0].plane != nullptr);
        CHECK(cache.slots[1].tried);
        CHECK(cache.slots[1].plane == nullptr);

        // Second call uses placeholder for cached slot 0 and skips try_unfracture for tried slot 1.
        PolySet second{{}, {non_frac, {}}};
        const PolySet r2 = simplify_cached(second, &cache, {0, 1});
        CHECK(r1 == r2);

        // Single-entry cached placeholder in fracture_cached must not hit singleton convex fast-path.
        const auto f1 = fracture({{plane, {}}});
        const auto f2 = fracture_cached({{}}, &cache, {0});
        CHECK(f1 == f2);
    }
}

TEST_CASE("try_unfracture rejects malformed inputs and falls back cleanly", "[polyset]") {
    Ring outer = ngon(0, 0, 500000, 32, true);
    Ring h1 = ngon(-100000, 0, 80000, 24, false);
    Ring h2 = ngon(100000, 0, 80000, 24, false);
    const Ring valid = make_fractured_plane(outer, {h1, h2});
    REQUIRE(valid.size() >= 64);

    // 1. Consecutive duplicate vertex.
    Ring dup_pt = valid;
    dup_pt.insert(dup_pt.begin() + 5, dup_pt[5]);
    CHECK(area(layer_union({{dup_pt, {}}})) == Catch::Approx(area(unite({{dup_pt, {}}}))));

    // 2. Duplicate horizontal edges in the same direction and 3+ identical horizontal edges.
    Ring dup_horz = ngon(0, 0, 500000, 64, true);
    dup_horz[0] = {0, 0};
    dup_horz[1] = {100000, 0};
    dup_horz[2] = {100000, 50000};
    dup_horz[3] = {0, 50000};
    dup_horz[4] = {0, 0};
    dup_horz[5] = {100000, 0};
    CHECK(area(layer_union({{dup_horz, {}}})) == Catch::Approx(area(unite({{dup_horz, {}}}))));

    // 3. Nested hole inside hole (two concentric holes bridged to outer).
    Ring big_h = ngon(0, 0, 250000, 24, false);
    Ring inner_h = ngon(0, 0, 80000, 24, false);
    Ring nested;
    // Build a manual ring with two opposite horizontal bridges connecting outer -> big_h -> inner_h.
    // Outer square with extra collinear vertices (>= 64 pts), big_h square, inner_h square.
    Ring sq_out;
    for (int i = 0; i < 20; ++i) sq_out.push_back({i * 50000, 0});
    for (int i = 0; i < 20; ++i) sq_out.push_back({1000000, i * 50000});
    for (int i = 0; i < 20; ++i) sq_out.push_back({1000000 - i * 50000, 1000000});
    for (int i = 0; i < 20; ++i) sq_out.push_back({0, 1000000 - i * 50000});
    // Bridge outer (0, 500000) -> (200000, 500000) into big hole, and (200000, 500000) -> (400000, 500000) into inner hole.
    (void)big_h;
    (void)inner_h;
    nested = sq_out;
    // Replace vertex (0, 500000) at index 70 with bridge into outer hole + nested inner hole.
    const std::size_t at = 70;
    REQUIRE(nested[at] == Point{0, 500000});
    Ring inject = {
        {0, 500000},      {200000, 500000}, {200000, 200000}, {800000, 200000},
        {800000, 800000}, {200000, 800000}, {200000, 500000}, {0, 500000},
        {0, 450000},      {300000, 450000}, {300000, 300000}, {700000, 300000},
        {700000, 700000}, {300000, 700000}, {300000, 450000}, {0, 450000},
    };
    nested.erase(nested.begin() + static_cast<std::ptrdiff_t>(at));
    nested.insert(nested.begin() + static_cast<std::ptrdiff_t>(at), inject.begin(), inject.end());
    CHECK(area(layer_union({{nested, {}}})) == Catch::Approx(area(unite({{nested, {}}}))));

    // 4. Touching holes (caught by Seg sweep conflict in try_unfracture).
    Ring touch_h = sq_out;
    Ring touch_inject = {
        {0, 500000},      {200000, 500000}, {200000, 300000}, {500000, 300000},
        {500000, 700000}, {200000, 700000}, {200000, 500000}, {0, 500000},
        {0, 450000},      {500000, 450000}, {500000, 350000}, {700000, 350000},
        {700000, 650000}, {500000, 650000}, {500000, 450000}, {0, 450000},
    };
    touch_h.erase(touch_h.begin() + static_cast<std::ptrdiff_t>(at));
    touch_h.insert(touch_h.begin() + static_cast<std::ptrdiff_t>(at), touch_inject.begin(), touch_inject.end());
    CHECK(area(layer_union({{touch_h, {}}})) == Catch::Approx(area(unite({{touch_h, {}}}))));

    // 5. Bridge passing across an unrelated hole (bridge_hits_seg rejection).
    Ring cross_br = sq_out;
    Ring cross_inject = {
        {0, 500000},      {200000, 500000}, {200000, 300000}, {400000, 300000},
        {400000, 700000}, {200000, 700000}, {200000, 500000}, {0, 500000},
        {0, 400000},      {600000, 400000}, {600000, 350000}, {800000, 350000},
        {800000, 650000}, {600000, 650000}, {600000, 400000}, {0, 400000},
    };
    cross_br.erase(cross_br.begin() + static_cast<std::ptrdiff_t>(at));
    cross_br.insert(cross_br.begin() + static_cast<std::ptrdiff_t>(at), cross_inject.begin(), cross_inject.end());
    CHECK(area(layer_union({{cross_br, {}}})) == Catch::Approx(area(unite({{cross_br, {}}}))));

    // 6. 180-degree spike after bridge removal.
    Ring spike = sq_out;
    Ring spike_inject = {
        {0, 500000},      {200000, 500000}, {200000, 400000}, {200000, 600000},
        {400000, 600000}, {400000, 300000}, {200000, 300000}, {200000, 500000},
        {0, 500000},
    };
    spike.erase(spike.begin() + static_cast<std::ptrdiff_t>(at));
    spike.insert(spike.begin() + static_cast<std::ptrdiff_t>(at), spike_inject.begin(), spike_inject.end());
    CHECK(area(layer_union({{spike, {}}})) == Catch::Approx(area(unite({{spike, {}}}))));
}

TEST_CASE("simplify Phase C handles tall items, diagonal slabs, wide spans and large split", "[polyset]") {
    // Phase C with > 64 items, tall items spanning > 8 Y-bins, and parallel 45-degree diagonal bars.
    PolySet many;
    for (int i = 0; i < 80; ++i) {
        const std::int32_t x = i * 20000;
        const std::int32_t y = (i % 20) * 50000;
        many.push_back({box(x, y, x + 10000, y + 10000), {}});
    }
    // Two tall vertical bars spanning almost the full height (> 8 bins), one crossing existing boxes.
    many.push_back({box(5000, 0, 8000, 990000), {}});
    many.push_back({box(1700000, 0, 1710000, 990000), {}});
    // Two parallel 45-degree diagonal strips whose AABBs overlap but octagonal boxes do not.
    many.push_back({{{2000000, 0}, {2002000, 0}, {2102000, 100000}, {2100000, 100000}}, {}});
    many.push_back({{{2020000, 0}, {2022000, 0}, {2122000, 100000}, {2120000, 100000}}, {}});
    const PolySet s_many = layer_union(many);
    CHECK(area(s_many) == Catch::Approx(area(unite(many))));

    // Phase C wide-span fallback (all_box.y1 - all_box.y0 > INT32_MAX, while each individual ring fits).
    PolySet wide_y{
        {box(0, INT32_MIN + 1000, 10000, INT32_MIN + 11000), {}},
        {box(0, INT32_MAX - 11000, 10000, INT32_MAX - 1000), {}},
    };
    const PolySet s_wide = layer_union(wide_y);
    CHECK(s_wide.size() == 2);
    CHECK(area(s_wide) == Catch::Approx(200000000.0));

    // Large non-convex ring (> 64 edges, > 16 tall edges) with an exterior waist that split() separates.
    Ring big_waist;
    // Left comb with 20 tall teeth + exterior collinear bridge + right comb.
    big_waist.push_back({0, 0});
    for (int i = 0; i < 20; ++i) {
        const std::int32_t x = 10000 + i * 20000;
        big_waist.push_back({x, 900000});
        big_waist.push_back({x + 10000, 900000});
        big_waist.push_back({x + 10000, 50000});
    }
    big_waist.push_back({500000, 50000});
    big_waist.push_back({600000, 50000});  // exterior waist top edge
    big_waist.push_back({600000, 0});
    big_waist.push_back({700000, 0});
    big_waist.push_back({700000, 200000});
    big_waist.push_back({600000, 200000});
    big_waist.push_back({600000, 50000});
    big_waist.push_back({500000, 50000});  // exterior waist bottom edge (same line)
    big_waist.push_back({500000, 0});
    REQUIRE(big_waist.size() > 64);
    const PolySet split_res = layer_union({{big_waist, {}}});
    CHECK(split_res.size() == 2);
}

TEST_CASE("simplify matches Clipper2 starting vertex for convex rings, fractured holes, and local-min bridges",
          "[polyset]") {
    // 1. needle regression: convex 7-gon with a 500 nm edge where starting vertex changes sliver count.
    const Ring needle = {
        {6000000, 8500000}, {4500000, 8200000}, {4000000, 8000000}, {4500000, 7800000},
        {5999500, 7500080}, {6000000, 7500000}, {10000000, 8000000},
    };
    const PolySet needle_ref = unite({{needle, {}}});
    REQUIRE(slivers(needle_ref).size() == 2);
    for (std::size_t rot = 0; rot < needle.size(); ++rot) {
        Ring r = needle;
        std::rotate(r.begin(), r.begin() + static_cast<std::ptrdiff_t>(rot), r.end());
        CHECK(layer_union({{r, {}}}) == needle_ref);
        CHECK(slivers(layer_union({{r, {}}})).size() == 2);
        Ring rev = reversed(r);
        CHECK(layer_union({{rev, {}}}) == needle_ref);
    }

    // 2. web / mixed / touched-chained-hole regressions: untouched and touched holes preserve Clipper2
    // starting vertices so fracture() chooses the exact same bridge y and copper_necks() finds the 0.120 mm neck.
    const Ring web_ring = {
        {17000000, 18000000}, {2000000, 18000000},  {2000000, 15000000},  {7000000, 15000000},
        {7048943, 15309017},  {7190983, 15587785},  {7412215, 15809017},  {7690983, 15951057},
        {8000000, 16000000},  {8309017, 15951057},  {8587785, 15809017},  {8809017, 15587785},
        {8951057, 15309017},  {9000000, 15000000},  {8951057, 14690983},  {8809017, 14412215},
        {8587785, 14190983},  {8309017, 14048943},  {8000000, 14000000},  {7690983, 14048943},
        {7412215, 14190983},  {7190983, 14412215},  {7048943, 14690983},  {7000000, 15000000},
        {2000000, 15000000},  {2000000, 12000000},  {7000000, 12000000},  {7048943, 12309017},
        {7190983, 12587785},  {7412215, 12809017},  {7690983, 12951057},  {8000000, 13000000},
        {8309017, 12951057},  {8587785, 12809017},  {8809017, 12587785},  {8951057, 12309017},
        {9000000, 12000000},  {8951057, 11690983},  {8809017, 11412215},  {8587785, 11190983},
        {8309017, 11048943},  {8000000, 11000000},  {7690983, 11048943},  {7412215, 11190983},
        {7190983, 11412215},  {7048943, 11690983},  {7000000, 12000000},  {2000000, 12000000},
        {2000000, 7900000},   {4000000, 7900000},   {5000000, 7900000},   {5000000, 7550000},
        {5120000, 7550000},   {6120000, 7550000},   {6120000, 6400000},   {5120000, 6400000},
        {5120000, 7550000},   {5000000, 7550000},   {5000000, 6700000},   {4000000, 6700000},
        {4000000, 7900000},   {2000000, 7900000},   {2000000, 2000000},   {17000000, 2000000},
    };
    REQUIRE(web_ring.size() == 64);
    {
        const PolySet s_web = layer_union({{web_ring, {}}});
        const PolySet u_web = unite({{web_ring, {}}});
        CHECK(s_web == u_web);
        const auto f_web = fracture({{web_ring, {}}});
        REQUIRE(f_web.size() == 1);
        const auto necks = hd::copper_necks(f_web[0], 189000.0);
        REQUIRE(necks.size() == 1);
        CHECK((necks[0].a.x + necks[0].b.x) * 0.5 == Catch::Approx(5060000.0));
        CHECK((necks[0].a.y + necks[0].b.y) * 0.5 == Catch::Approx(7550000.0));
    }
    {
        // mixed: track touching outline edge (untouched holes bypass Clipper2).
        const PolySet mixed_in{{web_ring, {}}, {box(1000000, 3875000, 3000000, 4125000), {}}};
        const PolySet s_mixed = layer_union(mixed_in);
        const PolySet u_mixed = unite(mixed_in);
        CHECK(s_mixed == u_mixed);
        const auto f_mixed = fracture(mixed_in);
        REQUIRE(f_mixed.size() == 1);
        CHECK(hd::copper_necks(f_mixed[0], 189000.0).size() == 1);
    }
    {
        // Touched chained hole on its right edge: bridge-preserving splice keeps exact hole start vertex.
        const PolySet nick_in{{web_ring, {}}, {box(6000000, 6800000, 6300000, 7000000), {}}};
        const PolySet s_nick = layer_union(nick_in);
        const PolySet u_nick = unite(nick_in);
        REQUIRE(s_nick.size() == 1);
        REQUIRE(u_nick.size() == 1);
        CHECK(s_nick[0].outline == u_nick[0].outline);
        REQUIRE(s_nick[0].holes.size() == u_nick[0].holes.size());
        for (const Ring& uh : u_nick[0].holes)
            CHECK(std::find(s_nick[0].holes.begin(), s_nick[0].holes.end(), uh) != s_nick[0].holes.end());
    }

    // 3. Local-min bridge (bridge at max_y of two adjacent holes, both y-monotone and non-y-monotone).
    {
        Ring lm;
        lm.push_back({1000000, 1000000});
        lm.push_back({0, 1000000});
        lm.push_back({0, 600000});
        lm.push_back({200000, 600000});
        // Hole 1: [200k..400k] x [400k..800k] with bridge to Hole 2 at y=800k (max_y of both!).
        lm.push_back({200000, 800000});
        lm.push_back({400000, 800000});
        lm.push_back({500000, 800000});  // local-min bridge into Hole 2 at y=800k
        lm.push_back({700000, 800000});
        lm.push_back({700000, 400000});
        lm.push_back({500000, 400000});
        lm.push_back({500000, 800000});
        lm.push_back({400000, 800000});  // return local-min bridge
        lm.push_back({400000, 400000});
        lm.push_back({200000, 400000});
        lm.push_back({200000, 600000});
        lm.push_back({0, 600000});
        // Pad outer contour with collinear vertices so lm.size() >= 64.
        for (int i = 1; i <= 50; ++i) lm.push_back({0, 600000 - i * 10000});
        lm.push_back({0, 0});
        lm.push_back({1000000, 0});
        REQUIRE(lm.size() >= 64);
        CHECK(layer_union({{lm, {}}}) == unite({{lm, {}}}));

        // Non-y-monotone U-shaped hole on a local-min bridge: rejected by hole_single_top_max, falls back cleanly.
        Ring lm_u = lm;
        // Replace Hole 2's bottom edge (700k,400k)->(500k,400k) with two min_y valleys at y=400k.
        auto it = std::find(lm_u.begin(), lm_u.end(), Point{700000, 400000});
        REQUIRE(it != lm_u.end());
        Ring u_notch = {{650000, 400000}, {600000, 550000}, {550000, 400000}};
        lm_u.insert(it + 1, u_notch.begin(), u_notch.end());
        CHECK(layer_union({{lm_u, {}}}) == unite({{lm_u, {}}}));
    }

    // 4. Randomized convex polygons (including 3-vertex very small triangles) match unite() vertex-for-vertex.
    {
        std::mt19937 rng(2026);
        for (int t = 0; t < 200; ++t) {
            Ring r;
            if (t < 30) {
                const std::int32_t w = 1 + (t % 5) * 10;
                if (t % 3 == 0) r = {{0, 0}, {w, 0}, {0, w}};
                else if (t % 3 == 1) r = {{0, 0}, {w, 0}, {w, w}, {0, w}};
                else r = {{0, 0}, {w, 0}, {w + 5, w}, {-5, w}};
            } else {
                const int n = 4 + (t % 32);
                const double base = (rng() % 36000) * 0.0001;
                const std::int32_t rad = 100 + static_cast<std::int32_t>(rng() % 500000);
                for (int i = 0; i < n; ++i) {
                    const double a = base + 2.0 * 3.14159265358979323846 * i / n;
                    r.push_back({static_cast<std::int32_t>(std::llround(rad * std::cos(a))),
                                 static_cast<std::int32_t>(std::llround(rad * std::sin(a)))});
                }
                r.erase(std::unique(r.begin(), r.end()), r.end());
                if (r.size() >= 2 && r.front() == r.back()) r.pop_back();
                if (r.size() < 4) continue;
            }
            if (rng() & 1) std::reverse(r.begin(), r.end());
            std::rotate(r.begin(), r.begin() + static_cast<std::ptrdiff_t>(rng() % r.size()), r.end());
            CHECK(layer_union({{r, {}}}) == unite({{r, {}}}));
        }
    }
}

TEST_CASE("simplify preserves horizontal bridge interactions and chained hole subtrees", "[polyset]") {
    auto same_polyset_unordered = [](const PolySet& a, const PolySet& b) {
        if (a.size() != b.size()) return false;
        std::vector<bool> used(b.size(), false);
        for (const Region& ra : a) {
            bool matched = false;
            for (std::size_t j = 0; j < b.size(); ++j) {
                if (used[j]) continue;
                if (ra.outline != b[j].outline || ra.holes.size() != b[j].holes.size()) continue;
                bool holes_ok = true;
                for (const Ring& ha : ra.holes) {
                    if (std::find(b[j].holes.begin(), b[j].holes.end(), ha) == b[j].holes.end()) {
                        holes_ok = false;
                        break;
                    }
                }
                if (holes_ok) {
                    used[j] = true;
                    matched = true;
                    break;
                }
            }
            if (!matched) return false;
        }
        return true;
    };

    // Fractured plane (>= 64 vertices) with two closely spaced rectangular holes chained by an
    // inter-hole horizontal bridge at y=7550000 and a root bridge at y=7900000, plus a third
    // chained hole to the right at y=7400000 (3-level bridge tree) and two round holes above.
    Ring outer;
    for (int i = 0; i < 16; ++i) outer.push_back({2000000 + i * 900000, 2000000});
    outer.push_back({17000000, 2000000});
    outer.push_back({17000000, 18000000});
    outer.push_back({2000000, 18000000});
    const std::vector<Ring> base_holes = {
        {{4000000, 7900000}, {5000000, 7900000}, {5000000, 6700000}, {4000000, 6700000}},
        {{5120000, 7550000}, {6120000, 7550000}, {6120000, 6400000}, {5120000, 6400000}},
        {{6240000, 7400000}, {7240000, 7400000}, {7240000, 6200000}, {6240000, 6200000}},
        ngon(8000000, 12000000, 1000000, 20, false),
        ngon(8000000, 15000000, 1000000, 20, false),
    };
    const Ring plane = make_fractured_plane(outer, base_holes);
    REQUIRE(plane.size() >= 64);

    // 1. Interior items crossing root bridge, inter-hole bridge, or touching a bridge endpoint
    // (absorbed, dot, short, aligned, neck, touched patterns) must NOT be discarded in Phase B
    // and must close both upward and downward along the bridge tree in Phase E.
    const std::vector<std::pair<Ring, std::size_t>> probes = {
        {box(2800000, 7750000, 3100000, 8050000), 2},   // crosses root bridge of hole 0 (descendants 1 & 2!)
        {box(3850000, 7900000, 4050000, 8100000), 2},   // touches root bridge right endpoint at y=7900000
        {box(5020000, 7350000, 5100000, 7750000), 2},   // crosses inter-hole bridge (hole 0 -> hole 1) in neck
        {box(6140000, 7250000, 6220000, 7550000), 1},   // crosses grandchild bridge (hole 1 -> hole 2)
        {box(2800000, 7900000, 3100000, 7900001), 2},   // 1 nm hairline touch on root bridge
        {box(10000000, 3000000, 10500000, 3500000), 2}, // strictly clear of all bridges & holes (absorbed)
    };
    for (const auto& [probe, expected_necks] : probes) {
        const PolySet in{{plane, {}}, {probe, {}}};
        const PolySet s = layer_union(in);
        const PolySet u = unite(in);
        CHECK(same_polyset_unordered(s, u));
        const auto fs = fracture(in);
        REQUIRE(fs.size() == u.size());
        std::size_t necks_s = 0;
        for (const Ring& r : fs) necks_s += hd::copper_necks(r, 189000.0).size();
        CHECK(necks_s == expected_necks);
    }

    // 2. Local-min bridge whose hole itself has a child hole: try_unfracture rejects (has_child)
    // and falls back cleanly to exact Clipper2 output.
    {
        Ring lm_child;
        lm_child.push_back({1000000, 1000000});
        lm_child.push_back({0, 1000000});
        lm_child.push_back({0, 600000});
        lm_child.push_back({200000, 600000});
        lm_child.push_back({200000, 800000});
        lm_child.push_back({400000, 800000});
        lm_child.push_back({500000, 800000});  // local-min bridge into Hole 2 (y=800k)
        lm_child.push_back({650000, 800000});
        lm_child.push_back({650000, 700000});
        lm_child.push_back({750000, 700000});  // child bridge from Hole 2 into Hole 3 (y=700k)
        lm_child.push_back({850000, 700000});
        lm_child.push_back({850000, 350000});
        lm_child.push_back({750000, 350000});
        lm_child.push_back({750000, 700000});
        lm_child.push_back({650000, 700000});  // return child bridge
        lm_child.push_back({650000, 400000});
        lm_child.push_back({500000, 400000});
        lm_child.push_back({500000, 800000});
        lm_child.push_back({400000, 800000});  // return local-min bridge
        lm_child.push_back({400000, 400000});
        lm_child.push_back({200000, 400000});
        lm_child.push_back({200000, 600000});
        lm_child.push_back({0, 600000});
        for (int i = 1; i <= 50; ++i) lm_child.push_back({0, 600000 - i * 10000});
        lm_child.push_back({0, 0});
        lm_child.push_back({1000000, 0});
        REQUIRE(lm_child.size() >= 64);
        CHECK(layer_union({{lm_child, {}}}) == unite({{lm_child, {}}}));
    }

    // 3. Randomized fractured-plane + chained-hole + bridge-crossing/diagonal/interior items.
    std::mt19937 rng(20261227);
    for (int t = 0; t < 120; ++t) {
        const std::int32_t y0 = 7000000 + static_cast<std::int32_t>((rng() % 5) * 100000);
        const std::int32_t y1 = 6800000 + static_cast<std::int32_t>((rng() % 7) * 100000);
        const std::int32_t y2 = 6600000 + static_cast<std::int32_t>((rng() % 7) * 100000);
        const std::vector<Ring> holes = {
            {{4000000, y0}, {5000000, y0}, {5000000, 5500000}, {4000000, 5500000}},
            {{5120000, y1}, {6120000, y1}, {6120000, 5200000}, {5120000, 5200000}},
            {{6240000, y2}, {7240000, y2}, {7240000, 5400000}, {6240000, 5400000}},
            ngon(8000000, 12000000, 1000000, 20, false),
            ngon(8000000, 15000000, 1000000, 20, false),
        };
        const Ring fp = make_fractured_plane(outer, holes);
        PolySet in{{fp, {}}};
        const int n_items = 1 + (t % 4);
        for (int k = 0; k < n_items; ++k) {
            const std::int32_t x = 1800000 + static_cast<std::int32_t>(rng() % 7000000);
            const std::int32_t y = 5000000 + static_cast<std::int32_t>(rng() % 3500000);
            const std::int32_t w = 20000 + static_cast<std::int32_t>(rng() % 700000);
            const std::int32_t h = 20000 + static_cast<std::int32_t>(rng() % 900000);
            if ((k + t) % 3 == 0) {
                // Diagonal parallelogram crossing bridges/holes at 45 deg.
                in.push_back({{{x, y}, {x + w, y + w}, {x + w - 80000, y + w + 80000}, {x - 80000, y + 80000}}, {}});
            } else {
                in.push_back({box(x, y, x + w, y + h), {}});
            }
        }
        const PolySet s = layer_union(in);
        const PolySet u = unite(in);
        CHECK(same_polyset_unordered(s, u));
        CHECK(slivers(s).size() == slivers(u).size());
    }

    // 4. Same-y unbroken child under a broken root (t=934 regression: non-detachable broken root),
    //    plus pointed vs horizontal equal-min_y BGA rows, multi-lobe unique-min_y, and Phase E
    //    outline-touching track strictly crossing an untouched hole's bridge.
    {
        // Same-y child (h0_top == h1_top == 5000000), item 0 breaks h0 bridge, item 1 touches h1.
        const std::vector<Ring> same_y_holes = {
            {{3000000, 5000000}, {4000000, 5000000}, {4000000, 3500000}, {3000000, 3500000}},
            {{4120000, 5000000}, {5120000, 5000000}, {5120000, 3200000}, {4120000, 3200000}},
            {{5240000, 4900000}, {6240000, 4900000}, {6240000, 3400000}, {5240000, 3400000}},
            ngon(7700000, 14000000, 900000, 20, false),
            ngon(4500000, 12000000, 900000, 20, false),
        };
        const Ring fp = make_fractured_plane(outer, same_y_holes);
        const PolySet in{
            {fp, {}},
            {box(2300000, 4470000, 2800000, 5180000), {}},  // strictly crosses h0 root bridge
            {box(4210000, 4900000, 4510000, 5100000), {}},  // touches h1 top edge
        };
        CHECK(same_polyset_unordered(layer_union(in), unite(in)));

        // Outline-touching track strictly crossing h0's root bridge (Phase E StrictCross) +
        // box grazing h0's root bridge at exact y=5000000 (Phase B Graze) +
        // diagonal strip whose box overlaps bridge without crossing it (Phase B Disjoint).
        const PolySet in_pe{
            {fp, {}},
            {box(1500000, 4400000, 2500000, 5300000), {}},  // touches left outline AND crosses h0 bridge
            {box(2550000, 5000000, 2850000, 5200000), {}},  // grazes y=5000000 from above
            {{{2200000, 5100000}, {2400000, 5300000}, {2350000, 5350000}, {2150000, 5150000}}, {}},
        };
        CHECK(same_polyset_unordered(layer_union(in_pe), unite(in_pe)));
    }
    {
        // Pointed vs horizontal equal-min_y BGA rows + mixed pointed/horizontal fail-closed.
        auto make_circ_phase = [](std::int32_t cx, std::int32_t cy, std::int32_t r, int n, double ph) {
            Ring out;
            for (int i = 0; i < n; ++i) {
                const double a = ph - 2.0 * 3.14159265358979323846 * i / n;
                out.push_back({cx + static_cast<std::int32_t>(std::llround(r * std::cos(a))),
                               cy + static_cast<std::int32_t>(std::llround(r * std::sin(a)))});
            }
            return out;
        };
        // Pointed bottom (phase=0) tied at min_y=5400000: rightmost child wins.
        const std::vector<Ring> pointed_row = {
            make_circ_phase(4000000, 6000000, 600000, 16, 0.0),
            make_circ_phase(6500000, 6000000, 600000, 16, 0.0),
            make_circ_phase(9000000, 6000000, 600000, 16, 0.0),
        };
        const Ring fp_pt = make_fractured_plane(outer, pointed_row);
        CHECK(same_polyset_unordered(layer_union({{fp_pt, {}}, {box(2400000, 5700000, 2800000, 6300000), {}}}),
                                     unite({{fp_pt, {}}, {box(2400000, 5700000, 2800000, 6300000), {}}})));
        // Horizontal bottom (phase=pi/16) tied at min_y: leftmost hole wins.
        const std::vector<Ring> horz_row = {
            make_circ_phase(4000000, 6000000, 600000, 16, 3.14159265358979323846 / 16.0),
            make_circ_phase(6500000, 6000000, 600000, 16, 3.14159265358979323846 / 16.0),
            make_circ_phase(9000000, 6000000, 600000, 16, 3.14159265358979323846 / 16.0),
        };
        const Ring fp_hz = make_fractured_plane(outer, horz_row);
        CHECK(same_polyset_unordered(layer_union({{fp_hz, {}}, {box(2400000, 5700000, 2800000, 6300000), {}}}),
                                     unite({{fp_hz, {}}, {box(2400000, 5700000, 2800000, 6300000), {}}})));
        // Mixed pointed (circle) + horizontal (rect) tied at exact min_y=5400000: fails closed cleanly.
        const std::vector<Ring> mixed_row = {
            make_circ_phase(4000000, 6000000, 600000, 16, 0.0),
            {{6000000, 6400000}, {7000000, 6400000}, {7000000, 5400000}, {6000000, 5400000}},
            make_circ_phase(9000000, 12000000, 800000, 20, 0.0),
        };
        const Ring fp_mx = make_fractured_plane(outer, mixed_row);
        CHECK(same_polyset_unordered(layer_union({{fp_mx, {}}, {box(2400000, 5700000, 2800000, 6300000), {}}}),
                                     unite({{fp_mx, {}}, {box(2400000, 5700000, 2800000, 6300000), {}}})));
    }
}

TEST_CASE("simplify two-track bridge interactions are permutation-invariant and match Clipper2", "[polyset]") {
    auto same_polyset_unordered = [](const PolySet& a, const PolySet& b) {
        if (a.size() != b.size()) return false;
        std::vector<bool> used(b.size(), false);
        for (const Region& ra : a) {
            bool matched = false;
            for (std::size_t j = 0; j < b.size(); ++j) {
                if (used[j]) continue;
                if (ra.outline != b[j].outline || ra.holes.size() != b[j].holes.size()) continue;
                bool holes_ok = true;
                for (const Ring& ha : ra.holes) {
                    if (std::find(b[j].holes.begin(), b[j].holes.end(), ha) == b[j].holes.end()) {
                        holes_ok = false;
                        break;
                    }
                }
                if (holes_ok) {
                    used[j] = true;
                    matched = true;
                    break;
                }
            }
            if (!matched) return false;
        }
        return true;
    };

    // Shared upper-half prefix with two circular holes (46 vertices) from the two-track fixtures.
    const Ring prefix = {
        {17000000, 18000000}, {2000000, 18000000}, {2000000, 15000000}, {7000000, 15000000},
        {7048943, 15309017},  {7190983, 15587785}, {7412215, 15809017}, {7690983, 15951057},
        {8000000, 16000000},  {8309017, 15951057}, {8587785, 15809017}, {8809017, 15587785},
        {8951057, 15309017},  {9000000, 15000000}, {8951057, 14690983}, {8809017, 14412215},
        {8587785, 14190983},  {8309017, 14048943}, {8000000, 14000000}, {7690983, 14048943},
        {7412215, 14190983},  {7190983, 14412215}, {7048943, 14690983}, {7000000, 15000000},
        {2000000, 15000000},  {2000000, 12000000}, {7000000, 12000000}, {7048943, 12309017},
        {7190983, 12587785},  {7412215, 12809017}, {7690983, 12951057}, {8000000, 13000000},
        {8309017, 12951057},  {8587785, 12809017}, {8809017, 12587785}, {8951057, 12309017},
        {9000000, 12000000},  {8951057, 11690983}, {8809017, 11412215}, {8587785, 11190983},
        {8309017, 11048943},  {8000000, 11000000}, {7690983, 11048943}, {7412215, 11190983},
        {7190983, 11412215},  {7048943, 11690983},
    };
    struct SegSpec {
        Point a, b;
        int width;
    };
    struct Case {
        Ring tail;
        SegSpec s0, s1;
        std::size_t expected_necks;
    };
    const std::vector<Case> cases = {
        // split / reversed: track order must not change output or neck count (5).
        {{{7000000, 12000000}, {2000000, 12000000}, {2000000, 5450000}, {6240000, 5450000},
          {7240000, 5450000},  {7240000, 5400000},  {7360000, 5400000}, {8360000, 5400000},
          {8360000, 4250000},  {7360000, 4250000},  {7360000, 5400000}, {7240000, 5400000},
          {7240000, 4300000},  {6240000, 4300000},  {6240000, 5450000}, {2000000, 5450000},
          {2000000, 5350000},  {4000000, 5350000},  {5000000, 5350000}, {5000000, 5200000},
          {5120000, 5200000},  {6120000, 5200000},  {6120000, 4200000}, {5120000, 4200000},
          {5120000, 5200000},  {5000000, 5200000},  {5000000, 4300000}, {4000000, 4300000},
          {4000000, 5350000},  {2000000, 5350000},  {2000000, 2000000}, {17000000, 2000000}},
         {{3100000, 4800000}, {4500000, 5500000}, 450000},
         {{6400000, 5300000}, {6400000, 3600000}, 300000},
         5},
        // shift: chained same-y row with two diagonal tracks (5 necks).
        {{{7000000, 12000000}, {2000000, 12000000}, {2000000, 5250000}, {5120000, 5250000},
          {6120000, 5250000},  {7360000, 5250000},  {8360000, 5250000}, {8480000, 5250000},
          {9480000, 5250000},  {9480000, 4050000},  {8480000, 4050000}, {8480000, 5250000},
          {8360000, 5250000},  {8360000, 4050000},  {7360000, 4050000}, {7360000, 5250000},
          {6120000, 5250000},  {6120000, 5150000},  {6240000, 5150000}, {7240000, 5150000},
          {7240000, 4000000},  {6240000, 4000000},  {6240000, 5150000}, {6120000, 5150000},
          {6120000, 4050000},  {5120000, 4050000},  {5120000, 5250000}, {2000000, 5250000},
          {2000000, 5100000},  {4000000, 5100000},  {5000000, 5100000}, {5000000, 4000000},
          {4000000, 4000000},  {4000000, 5100000},  {2000000, 5100000}, {2000000, 2000000},
          {17000000, 2000000}},
         {{3900000, 5500000}, {3600000, 4300000}, 450000},
         {{6700000, 5100000}, {6100000, 3700000}, 350000},
         5},
        // extra: notched child hole + two crossing diagonal tracks (6 necks).
        {{{7000000, 12000000}, {2000000, 12000000}, {2000000, 5100000}, {5120000, 5100000},
          {6120000, 5100000},  {6120000, 4300000},  {6240000, 4300000}, {6240000, 5400000},
          {7240000, 5400000},  {7240000, 4550000},  {7360000, 4550000}, {7860000, 4550000},
          {7860000, 4800000},  {7360000, 4800000},  {7360000, 5350000}, {8360000, 5350000},
          {8360000, 4150000},  {7360000, 4150000},  {7360000, 4550000}, {7240000, 4550000},
          {7240000, 4300000},  {6740000, 4200000},  {6240000, 4300000}, {6120000, 4300000},
          {6120000, 4100000},  {8480000, 4100000},  {8480000, 5050000}, {9480000, 5050000},
          {9480000, 4100000},  {8980000, 4000000},  {8480000, 4100000}, {6120000, 4100000},
          {5120000, 4100000},  {5120000, 5100000},  {2000000, 5100000}, {2000000, 4100000},
          {4000000, 4100000},  {4000000, 5050000},  {5000000, 5050000}, {5000000, 4100000},
          {4500000, 4000000},  {4000000, 4100000},  {2000000, 4100000}, {2000000, 2000000},
          {17000000, 2000000}},
         {{6200000, 3800000}, {8100000, 5600000}, 200000},
         {{6700000, 3900000}, {4500000, 4600000}, 250000},
         6},
        // distance: track splits H1 while crossing child H1b's bridge at H1's bottom edge (5 necks).
        {{{7000000, 12000000}, {2000000, 12000000}, {2000000, 4500000}, {4000000, 4500000},
          {4500000, 4500000},  {4500000, 4750000},  {4000000, 4750000}, {4000000, 5300000},
          {5000000, 5300000},  {5000000, 5250000},  {6240000, 5250000}, {7240000, 5250000},
          {7240000, 4350000},  {7360000, 4350000},  {7360000, 5200000}, {7460000, 5300000},
          {8260000, 5300000},  {8360000, 5200000},  {8360000, 4350000}, {8260000, 4250000},
          {7460000, 4250000},  {7360000, 4350000},  {7240000, 4350000}, {7240000, 4200000},
          {8480000, 4200000},  {8480000, 5200000},  {9480000, 5200000}, {9480000, 4200000},
          {8980000, 4100000},  {8480000, 4200000},  {7240000, 4200000}, {6240000, 4200000},
          {6240000, 5250000},  {5000000, 5250000},  {5000000, 5100000}, {5120000, 5100000},
          {6120000, 5100000},  {6120000, 4100000},  {5120000, 4100000}, {5120000, 5100000},
          {5000000, 5100000},  {5000000, 4100000},  {4000000, 4100000}, {4000000, 4500000},
          {2000000, 4500000},  {2000000, 2000000},  {17000000, 2000000}},
         {{6900000, 5300000}, {7700000, 4400000}, 500000},
         {{8200000, 4500000}, {6300000, 4500000}, 550000},
         5},
    };
    const CurveOptions opt{5000, ErrorSide::Outside};
    for (const Case& c : cases) {
        Ring fill = prefix;
        fill.insert(fill.end(), c.tail.begin(), c.tail.end());
        REQUIRE(fill.size() >= 64);
        const PolySet t0 = oval(c.s0.a, c.s0.b, c.s0.width, opt);
        const PolySet t1 = oval(c.s1.a, c.s1.b, c.s1.width, opt);
        REQUIRE(t0.size() == 1);
        REQUIRE(t1.size() == 1);
        const PolySet fwd{{fill, {}}, t0[0], t1[0]};
        const PolySet rev{{fill, {}}, t1[0], t0[0]};
        const PolySet s_fwd = layer_union(fwd);
        const PolySet s_rev = layer_union(rev);
        const PolySet u_fwd = unite(fwd);
        const PolySet u_rev = unite(rev);
        CHECK(same_polyset_unordered(s_fwd, u_fwd));
        CHECK(same_polyset_unordered(s_rev, u_rev));
        CHECK(same_polyset_unordered(s_fwd, s_rev));
        std::size_t necks_fwd = 0, necks_rev = 0;
        for (const Ring& r : fracture(fwd)) necks_fwd += hd::copper_necks(r, 199500.0).size();
        for (const Ring& r : fracture(rev)) necks_rev += hd::copper_necks(r, 199500.0).size();
        CHECK(necks_fwd == c.expected_necks);
        CHECK(necks_rev == c.expected_necks);
    }

    // Randomized multi-track permutation invariance against unite().
    std::mt19937 rng(20261228);
    Ring base_fill = prefix;
    base_fill.insert(base_fill.end(), cases.back().tail.begin(), cases.back().tail.end());
    for (int t = 0; t < 80; ++t) {
        PolySet tr;
        for (int k = 0; k < 2; ++k) {
            const Point a{2500000 + static_cast<std::int32_t>(rng() % 7200000),
                          3700000 + static_cast<std::int32_t>(rng() % 2000000)};
            const Point b{2500000 + static_cast<std::int32_t>(rng() % 7200000),
                          3700000 + static_cast<std::int32_t>(rng() % 2000000)};
            const int w = 200000 + static_cast<int>((rng() % 8) * 50000);
            for (Region& rg : oval(a, b, w, opt)) tr.push_back(std::move(rg));
        }
        if (tr.size() != 2) continue;
        const PolySet fwd{{base_fill, {}}, tr[0], tr[1]};
        const PolySet rev{{base_fill, {}}, tr[1], tr[0]};
        const PolySet s_fwd = layer_union(fwd);
        const PolySet s_rev = layer_union(rev);
        const PolySet u_fwd = unite(fwd);
        const PolySet u_rev = unite(rev);
        CHECK(same_polyset_unordered(s_fwd, u_fwd));
        CHECK(same_polyset_unordered(s_rev, u_rev));
        CHECK(same_polyset_unordered(s_fwd, s_rev));
    }
}
