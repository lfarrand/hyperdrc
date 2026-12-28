// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's test of an arc against the other shapes (src/kicad_arc_collide.hpp), its errors
// included. tests/kicad/dangling has the common cases, with KiCad's own report.
#include <catch2/catch_test_macros.hpp>

#include "../src/item_shape.hpp"
#include "../src/kicad_arc.hpp"
#include "../src/kicad_arc_collide.hpp"
#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/connectivity.hpp"

using namespace hd;
using hd::kicad_arc::ArcShape;

namespace {
// An arc about (-0.7, -1.9) mm. KiCad's angle test loses its end, but not when it is drawn the
// other way. (The last bit of an arctangent does not change that.)
const Vec kStart{-600000, 2500000}, kMid{900000, 2200000}, kEnd{3700000, -1800000}, kCentre{-700000, -1900000};
// 0.35 mm past the end, in line with it.
const Vec kPast{3707955, -2149905};
}  // namespace

TEST_CASE("an arc's angle test keeps the start and can lose the end", "[kicad][arc]") {
    CHECK(ArcShape(kStart, kMid, kEnd, 0).in_slice(kStart));
    CHECK(ArcShape(kStart, kMid, kEnd, 0).in_slice(kMid));
    CHECK_FALSE(ArcShape(kStart, kMid, kEnd, 0).in_slice(kEnd));
    CHECK(ArcShape(kEnd, kMid, kStart, 0).in_slice(kStart));
    CHECK(ArcShape(kEnd, kMid, kStart, 0).in_slice(kEnd));
    CHECK_FALSE(ArcShape(kStart, kMid, kEnd, 0).in_slice({-5000000, -1900000}));  // opposite the arc
    // Half circles both ways, and a whole circle (start == end).
    const Vec w{-1000000, 0}, n{0, -1000000}, e{1000000, 0}, s{0, 1000000}, o{0, 0};
    CHECK(ArcShape(w, n, e, 0).in_slice({700000, -700000}));
    CHECK_FALSE(ArcShape(w, n, e, 0).in_slice(s));
    CHECK(ArcShape(w, s, e, 0).in_slice({700000, 700000}));
    CHECK_FALSE(ArcShape(w, s, e, 0).in_slice(n));
    for (Vec p : {w, n, e, s}) CHECK(ArcShape(w, e, w, 0).in_slice(p));
}

TEST_CASE("an arc track against a circle, as KiCad tests it", "[kicad][arc]") {
    // Only the end cap is in the circle: found at the end the angle test keeps.
    CHECK_FALSE(ArcShape(kStart, kMid, kEnd, 200000).meets_circle(kPast, 300000));
    CHECK(ArcShape(kEnd, kMid, kStart, 200000).meets_circle(kPast, 300000));
    CHECK_FALSE(ArcShape(kEnd, kMid, kStart, 200000).meets_circle(kPast, 200000));  // 0.05 mm short
    // The centre line crosses the outline: found in both directions.
    CHECK(ArcShape(kStart, kMid, kEnd, 200000).meets_circle(kPast, 400000));

    // A half circle of radius 1 mm and width 0.2 mm, against circles beside it.
    const Vec w{-1000000, 0}, n{0, -1000000}, e{1000000, 0};
    CHECK(ArcShape(w, n, e, 200000).meets_circle({0, -1390000}, 300000));
    CHECK(ArcShape(w, n, e, 200000).meets_circle({0, -1400000}, 300000));   // touching, KiCad's 0 counts here
    CHECK_FALSE(ArcShape(w, n, e, 200000).meets_circle({0, -1400002}, 300000));
    CHECK(ArcShape(w, n, e, 200000).meets_circle({0, 0}, 950000));          // inside the ring, 0.05 mm from the centre line
    CHECK_FALSE(ArcShape(w, n, e, 200000).meets_circle({0, 0}, 850000));
    CHECK(ArcShape(w, n, e, 200000).meets_circle({0, 0}, 1000000));         // the same circle
    // Fully in a large circle: found only near the outline.
    CHECK(ArcShape(w, n, e, 200000).meets_circle({0, 0}, 1050000));
    CHECK_FALSE(ArcShape(w, n, e, 200000).meets_circle({0, 0}, 3000000));
}

TEST_CASE("an arc track against a rectangle on the axes, as KiCad tests it", "[kicad][arc]") {
    // A half circle of radius 1 mm and width 0.2 mm, over the x axis (y is down).
    const ArcShape arc({-1000000, 0}, {0, -1000000}, {1000000, 0}, 200000);
    CHECK(arc.meets_rect({500000, -5000000, 5000000, 5000000}));          // its centre line crosses the left side
    CHECK_FALSE(arc.meets_rect({-5000000, -5000000, 5000000, 5000000}));  // fully inside
    CHECK_FALSE(arc.meets_rect({1050000, -500000, 2000000, 500000}));     // only its edge is on it
    CHECK_FALSE(arc.meets_rect({1500000, -500000, 2000000, 500000}));     // apart
    CHECK_FALSE(arc.meets_rect({-300000, -300000, 300000, 300000}));      // in the hollow
    // The top side comes first and is within half the width, not crossed: the crossing of the
    // left side is lost.
    CHECK_FALSE(arc.meets_rect({100000, -1050000, 5000000, 5000000}));
    CHECK(arc.meets_rect({100000, -1150000, 5000000, 5000000}));
}

TEST_CASE("an arc track against a segment, as KiCad tests it", "[kicad][arc]") {
    for (bool reversed : {false, true}) {
        const Vec w{-1000000, 0}, n{0, -1000000}, e{1000000, 0};
        const ArcShape arc(reversed ? e : w, n, reversed ? w : e, 200000);
        CHECK(arc.meets_segment({0, -2000000}, {0, 0}, 50000));                 // crossing
        CHECK(arc.meets_segment({-500000, -1150000}, {500000, -1150000}, 50000));  // touching the top
        CHECK_FALSE(arc.meets_segment({-500000, -1150002}, {500000, -1150002}, 50000));
        CHECK(arc.meets_segment({1140000, -500000}, {1140000, 500000}, 50000));  // at an end
        CHECK_FALSE(arc.meets_segment({1200000, 300000}, {1200000, 500000}, 50000));
        CHECK_FALSE(arc.meets_segment({0, 0}, {0, 500000}, 50000));             // in the hollow
        CHECK(arc.meets_segment({0, -880000}, {0, -880000}, 50000));            // of no length
        CHECK(arc.meets_segment({0, -500000}, {0, -880000}, 50000));            // an end below the arc
    }
    // More than half a circle, its ends 0.2 mm apart: for a wider track KiCad takes the disc.
    const ArcShape open({-994987, -100000}, {1000000, 0}, {-994987, 100000}, 100000);
    CHECK_FALSE(open.meets_segment({-100000, 0}, {100000, 0}, 50000));
    CHECK_FALSE(open.meets_segment({-100000, 0}, {100000, 0}, 300000));  // well inside it
    CHECK(open.meets_segment({-100000, 0}, {800000, 0}, 300000));
    CHECK(open.meets_segment({-1200000, 0}, {-3000000, 0}, 300000));     // before the gap
    CHECK_FALSE(open.meets_segment({-1400000, 0}, {-3000000, 0}, 300000));
}

TEST_CASE("arc tracks against each other, as KiCad tests them", "[kicad][arc]") {
    const Vec w{-1000000, 0}, n{0, -1000000}, e{1000000, 0}, s{0, 1000000};
    const ArcShape arc(w, n, e, 200000);
    auto both = [&](const ArcShape& o) {
        const bool there = arc.meets_arc(o);
        CHECK(o.meets_arc(arc) == there);
        return there;
    };
    CHECK(both(ArcShape(e, {2000000, -1000000}, {3000000, 0}, 200000)));                  // end to end
    CHECK(both(ArcShape({0, 0}, {1000000, -1000000}, {2000000, 0}, 200000)));             // crossing
    CHECK(both(ArcShape({-1000000, -2150000}, {0, -1150000}, {1000000, -2150000}, 200000)));        // back to back
    CHECK_FALSE(both(ArcShape({-1000000, -2250000}, {0, -1250000}, {1000000, -2250000}, 200000)));  // 0.05 mm apart
    CHECK(both(ArcShape({-600000, -250000}, {0, -850000}, {600000, -250000}, 200000)));             // one in the other
    CHECK_FALSE(both(ArcShape({-600000, 0}, {0, -600000}, {600000, 0}, 200000)));         // the same centre, apart
    CHECK(both(ArcShape({-850000, 0}, {0, -850000}, {850000, 0}, 200000)));               // the same centre, overlapping
    CHECK(both(ArcShape(s, e, n, 200000)));                                               // the same circle
    // One after the other about one centre: the end caps overlap, but KiCad does not see it.
    CHECK_FALSE(both(ArcShape({998630, 52336}, {707107, 707107}, {52336, 998630}, 200000)));
    // Whole circles.
    CHECK(ArcShape(w, e, w, 200000).meets_arc(ArcShape(w, e, w, 100000)));
    // An end near the other arc, not at its nearest point.
    CHECK(both(ArcShape({1100000, 0}, {2000000, 800000}, {2900000, 0}, 200000)));
    CHECK_FALSE(both(ArcShape({1300000, 0}, {2000000, 700000}, {2700000, 0}, 200000)));
}

TEST_CASE("an arc of large radius can meet a circle past its end, as in KiCad", "[kicad][arc]") {
    // Both answers are from kicad-cli 10.0.9 (a via on the net of the arc).
    CHECK(ArcShape({280015772, 159985638}, {283989477, 156961474}, {288430158, 154677563}, 2000).meets_circle({280000000, 160000000}, 20000));  // 0.33 um past it
    CHECK_FALSE(ArcShape({220013767, 159983686}, {223335048, 158200370}, {226980770, 159159450}, 2000).meets_circle({220000000, 160000000}, 20000));  // 0.35 um
}

TEST_CASE("an arc that is a line to the nanometre is a segment against a circle", "[kicad][arc]") {
    // Only the end cap is on the via. The arc's angle test loses this end, but KiCad does not use
    // it for such an arc: kicad-cli 10.0.9 connects the via.
    const Vec s{0, 0}, m{22684, 1291}, e{45365, 2583};
    REQUIRE(kicad_effective_line(s, m, e));
    CoreShape arc;
    arc.a = s;
    arc.b = e;
    arc.mid = &m;
    arc.r = 10000;
    arc.curved = make_kicad_arc(s, m, e, arc.arc);
    REQUIRE(arc.curved);
    Via v;
    v.at = {150195, 8552};
    v.size = 200000;
    CHECK(overlap(arc, via_shape(v, false, 0)));
    CHECK(overlap(via_shape(v, false, 0), arc));
    v.at = {155195, 8842};  // 5 um farther: not even touching
    CHECK_FALSE(overlap(arc, via_shape(v, false, 0)));
}

TEST_CASE("connectivity follows KiCad where an arc's end cap alone is on a round pad", "[kicad][arc][connectivity]") {
    auto linked = [](bool reversed, const char* shape, double angle = 0) {
        hd::test::Pcb p;
        if (reversed) p.arc(13.7, 8.2, 10.9, 12.2, 9.4, 12.5, 0.2, "F.Cu", "GND");
        else p.arc(9.4, 12.5, 10.9, 12.2, 13.7, 8.2, 0.2, "F.Cu", "GND");
        p.raw("(footprint \"t:t\" (layer \"F.Cu\") (at 0 0) (pad \"1\" smd " + std::string(shape) +
              " (at 13.707955 7.850095 " + std::to_string(angle) + ") (size 0.6 0.6) (layers \"F.Cu\") (net 1 \"GND\")))");
        const CopperGraph g = compute_connectivity(read_board(p.str())).graph;
        return !g.neighbours(g.track(0)).empty();
    };
    CHECK_FALSE(linked(false, "circle"));
    CHECK(linked(true, "circle"));
    CHECK_FALSE(linked(false, "rect"));  // the centre line does not cross its outline
    CHECK_FALSE(linked(true, "rect"));
    CHECK(linked(false, "rect", 30));    // a polygon: measured exactly
}

TEST_CASE("connectivity follows KiCad for an arc in a pad", "[kicad][arc][connectivity]") {
    // An arc from (0, 0) to (0.4, 0) on a pad about (0, 0); every answer is from kicad-cli 10.0.9.
    auto linked = [](const std::string& pad) {
        hd::test::Pcb p;
        p.arc(0, 0, 0.2, -0.08, 0.4, 0, 0.1, "F.Cu", "GND");
        p.raw("(footprint \"t:t\" (layer \"F.Cu\") (at 0 0) (pad \"1\" smd " + pad + " (layers \"F.Cu\") (net 1 \"GND\")))");
        const CopperGraph g = compute_connectivity(read_board(p.str())).graph;
        return !g.neighbours(g.track(0)).empty();
    };
    CHECK_FALSE(linked("rect (at 0 0) (size 1 1)"));
    CHECK_FALSE(linked("rect (at 0 0 90) (size 1 2)"));
    CHECK_FALSE(linked("trapezoid (at 0 0) (size 1 1) (rect_delta 0 0)"));
    CHECK(linked("rect (at 0 0) (size 0.6 0.6)"));
    CHECK(linked("rect (at 0 0 30) (size 1 1)"));
    CHECK(linked("trapezoid (at 0 0) (size 1 1) (rect_delta 0.2 0)"));
    CHECK(linked("roundrect (at 0 0) (size 1 1) (roundrect_rratio 0.1)"));
    CHECK_FALSE(linked("roundrect (at 0 0) (size 1.6 1.6) (roundrect_rratio 0.1)"));
    CHECK(linked("roundrect (at 0 0) (size 1 2) (roundrect_rratio 0.5)"));  // its inner rectangle is a line
    CHECK(linked("oval (at 0 0) (size 1 2)"));
    // A custom pad: its anchor is a rectangle, but a drawn rectangle is a polygon.
    CHECK_FALSE(linked("custom (at 0 0) (size 1 1) (options (clearance outline) (anchor rect)) (primitives (gr_circle (center 3 3) (end 3.1 3) (width 0) (fill yes)))"));
    CHECK(linked("custom (at 3 3) (size 0.1 0.1) (options (clearance outline) (anchor circle)) (primitives (gr_rect (start -3.5 -3.5) (end -2.5 -2.5) (width 0) (fill yes)))"));
    // Its strokes: a ring through the arc, one round it, and an arc about the same centre.
    CHECK(linked("custom (at 0 0) (size 0.05 0.05) (options (clearance outline) (anchor circle)) (primitives (gr_circle (center 3 0) (end 0.3 0) (width 0.1) (fill no)))"));
    CHECK_FALSE(linked("custom (at 3 3) (size 0.05 0.05) (options (clearance outline) (anchor circle)) (primitives (gr_circle (center -3 -3) (end -2 -3) (width 0.1) (fill no)))"));
    CHECK(linked("custom (at 3 3) (size 0.05 0.05) (options (clearance outline) (anchor circle)) (primitives (gr_arc (start -3 -3.2) (mid -2.8 -3) (end -3 -2.8) (width 0.1)))"));
}

TEST_CASE("an arc of a radius over 1.07 m is measured exactly", "[kicad][arc]") {
    const Vec s{-20000000, 0}, m{0, -100000}, e{20000000, 0};
    CoreShape arc;
    arc.a = s;
    arc.b = e;
    arc.mid = &m;
    arc.r = 100000;
    arc.curved = make_kicad_arc(s, m, e, arc.arc);
    REQUIRE(ArcShape(s, m, e, 200000).large());
    Via v;
    v.at = {0, 300000};
    v.size = 500000;
    CHECK_FALSE(overlap(arc, via_shape(v, false, 0)));
    v.at = {0, 200000};
    CHECK(overlap(arc, via_shape(v, false, 0)));
    CHECK(overlap(arc, arc));
}

TEST_CASE("ArcShape circle and rect collision points match KiCad NearestPoints", "[kicad][arc]") {
    // 90-degree arc centred at (0, 0), radius 1 mm, width 0.2 mm (half = 0.1 mm).
    const ArcShape a({1000000, 0}, {707107, 707107}, {0, 1000000}, 200000);
    // Coincident circle returns start point.
    const Vec same_pt = a.circle_collision_point({0, 0}, 1000000);
    CHECK(same_pt.x == 1000000);
    CHECK(same_pt.y == 0);
    // Intersecting circle returns the intersection on the slice.
    const Vec hit_pt = a.circle_collision_point({1000000, 1000000}, 1000000);
    CHECK(std::abs(length(hit_pt) - 1000000) <= 2);
    // Disjoint circle shifts ptA towards ptB by arc half-width and returns (ptA + ptB) / 2.
    const Vec far_pt = a.circle_collision_point({2000000, 0}, 500000);
    // ptA starts at (1e6, 0) + 1e5 = 1.1e6, ptB = 1.5e6 -> midpoint = 1.3e6.
    CHECK(far_pt.x == 1300000);
    CHECK(far_pt.y == 0);
    // Unrounded rect to the right of the arc: x in [1.4e6, 2.0e6], y in [-0.2e6, 0.2e6].
    // Nearest segment endpoint is (1.4e6, 0), arc start is (1.0e6, 0), shifted by +0.1e6 -> (1.1e6 + 1.4e6)/2 = 1.25e6.
    const Vec rect_pt = a.rect_collision_point({1400000, -200000, 2000000, 200000});
    CHECK(rect_pt.x == 1250000);
    CHECK(rect_pt.y == 0);
}
