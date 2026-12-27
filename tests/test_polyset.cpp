// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <random>
#include <sstream>
#include <stdexcept>

#include "compare.hpp"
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
