// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// The circle KiCad 10.0.9 measures an arc on (src/kicad_arc.hpp). The numbers of the first case
// are those of nightly seed 103902843, where kicad-cli itself gives the answer.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>

#include "../src/kicad_arc.hpp"
#include "../src/kicad_arc_collide.hpp"
#include "../src/creepage_board.hpp"
#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/polygon.hpp"

using namespace hd;

namespace {
bool same(Vec a, Vec b) { return a.x == b.x && a.y == b.y; }
constexpr double kPi = std::numbers::pi;
}  // namespace

TEST_CASE("kicad arc: the centre moves to a round number inside KiCad's error estimate", "[kicad_arc]") {
    // A custom pad's arc, its footprint at (15, 15) mm turned by 180 degrees.
    const Vec s{13800000, 14600000}, m{14288735, 14301386}, e{14700000, 14700000};
    Arc exact, kicad;
    REQUIRE(make_arc(s, m, e, exact));
    REQUIRE(make_kicad_arc(s, m, e, kicad));
    CHECK(length(exact.c - Vec{14237096.8, 14766128.8}) < 0.1);
    CHECK(same(kicad.c, {14237100, 14766100}));  // both within 50 nm: to a multiple of 100 nm
    CHECK(kicad.r == length(s - kicad.c));       // from the start, not a mean of the three
    // The track below it, 0.25 mm wide, against the pad's 0.15 mm stroke: KiCad finds 0.1495 mm
    // where the limit is 0.15 mm less 500 nm. On the exact circle the gap is over that limit.
    const Vec a{15238320, 14139651}, b{14761680, 14139651};
    CHECK(closest_segment_arc(a, b, kicad).dist - 200000 < 149500);
    CHECK(closest_segment_arc(a, b, exact).dist - 200000 > 149500);
}

TEST_CASE("kicad arc: witnesses at the rounded centre use the measured radius", "[kicad_arc]") {
    // fuzz/corpus_geometry/rounded-centre: the mean rounds to the file's
    // start. The stored counter-clockwise start is a nanometre away.
    Arc arc;
    REQUIRE(make_kicad_arc({0, 0}, {0, -1}, {-1, 0}, arc));
    REQUIRE(arc.r == 0);
    CHECK(arc_box(arc, 0).miny == -1);
    REQUIRE(same(arc.s, {-1, 0}));
    const Polygon edge({{{2047, 56}, {0, 0}}});
    for (const auto& hit : {closest_point_arc(arc.c, arc), closest_arc_polygon(arc, edge)}) {
        CHECK(hit.dist == 0);
        CHECK(same(hit.pa, arc.c));
        CHECK(same(hit.pb, arc.c));
    }

    // The same error occurs with a positive radius. The stored start
    // is sqrt(2) nm from the centre, but the measured radius is 2 nm.
    REQUIRE(make_kicad_arc({-2, 0}, {1, 1}, {1, -1}, arc));
    REQUIRE(arc.r == 2);
    const Closest centre = closest_point_arc(arc.c, arc);
    CHECK(centre.dist == 2);
    CHECK(std::abs(length(centre.pa - centre.pb) - centre.dist) < 1e-12);
    // The two sweeps overlap at the inner arc's start. Neither stored
    // endpoint in the overlap is at its circle's measured radius.
    const Arc outer{{0, 0}, 4, -kPi / 3, kPi / 6, {2, -std::sqrt(12.)}, {std::sqrt(18.75), -2.5}};
    for (const auto& hit : {closest_arcs(arc, outer), closest_arcs(outer, arc)}) {
        CHECK(hit.dist == 2);
        CHECK(std::abs(length(hit.pa - hit.pb) - hit.dist) < 1e-12);
    }
}

TEST_CASE("kicad arc: ends and direction stay as make_arc gives them", "[kicad_arc]") {
    std::mt19937 rng(23);
    std::uniform_real_distribution<double> at(-5e6, 5e6), radius(2e5, 5e6), angle(0, 2 * kPi), sweep(0.3, 6);
    double moved = 0;
    for (int i = 0; i < 2000; ++i) {
        const Vec c{at(rng), at(rng)};
        const double r = radius(rng), a0 = angle(rng), sw = sweep(rng) * (i % 2 ? 1 : -1);
        auto on = [&](double t) { return Vec{std::round(c.x + r * std::cos(t)), std::round(c.y + r * std::sin(t))}; };
        const Vec s = on(a0), m = on(a0 + sw / 2), e = on(a0 + sw);
        Arc x, k;
        REQUIRE(make_arc(s, m, e, x));
        REQUIRE(make_kicad_arc(s, m, e, k));
        CHECK(same(k.s, x.s));
        CHECK(same(k.e, x.e));
        CHECK(std::abs(k.sweep - x.sweep) < 1e-2);
        CHECK(angle_in(k, m));
        CHECK(same(k.c, {std::round(k.c.x), std::round(k.c.y)}));
        moved = std::max(moved, length(k.c - x.c));
    }
    CHECK(moved > 10);  // the snap was seen
}

TEST_CASE("kicad arc: effective lines, very large radii and coincident ends", "[kicad_arc]") {
    Arc x, k;
    CHECK_FALSE(make_kicad_arc({0, 0}, {1e6, 0}, {2e6, 0}, k));  // no circle: the caller's segment
    // 1 nm off the line: SHAPE_ARC::IsEffectiveLine, with the longer chord first and second.
    for (const Vec m : {Vec{3.5e6, 1}, Vec{0.5e6, 1}}) {
        REQUIRE(make_arc({0, 0}, m, {4e6, 0}, x));
        REQUIRE(make_kicad_arc({0, 0}, m, {4e6, 0}, k));
        CHECK(k.line);
        CHECK(same(k.c, x.c));
        CHECK(k.r == x.r);
    }
    // 0.1 mm off a 40 mm chord: r = 2 m, past INT_MAX / 2 nm.
    REQUIRE(make_arc({0, 0}, {20e6, 1e5}, {40e6, 0}, x));
    REQUIRE(make_kicad_arc({0, 0}, {20e6, 1e5}, {40e6, 0}, k));
    CHECK(k.r == x.r);
    // 0.4 mm off it: r = (20^2 + 0.4^2) / 0.8 = 500.2 mm, and the circle is used.
    REQUIRE(make_kicad_arc({0, 0}, {20e6, 4e5}, {40e6, 0}, k));
    CHECK(same(k.c, {20e6, -499.8e6}));
    CHECK(k.r == length(k.c));
    // The ends together and a chord back on itself are not a line.
    REQUIRE(make_kicad_arc({0, 0}, {6, 8}, {0, 0}, k));
    CHECK(k.r == 5);
    CHECK(same(k.c, {3, 4}));
    CHECK(same(k.s, k.e));
}

TEST_CASE("kicad arc: the diameter test starts at INT_MAX / 2", "[kicad_arc][board]") {
    // INT_MAX / 2 = 1073741823.5 nm.
    CHECK_FALSE(kicad_large_circle(1073741823));
    CHECK(kicad_large_circle(1073741824));
    const std::string pad = "(footprint \"a\" (layer \"F.Cu\") (at 0 0) (pad \"1\" smd custom (at 0 0) (size 0.1 0.1) "
                            "(layers \"F.Cu\") (options (anchor circle)) (primitives (gr_circle (center 0 0) ";
    for (const bool large : {false, true}) {
        const std::string end = large ? "(end 1074 0)" : "(end 1073 0)";
        for (const std::string& item : {
                 "(gr_circle (center 0 0) " + end + " (stroke (width 0.1)) (fill none) (layer \"Edge.Cuts\"))",
                 "(footprint \"a\" (layer \"F.Cu\") (at 4 2 45) (fp_circle (center 0 0) " + end +
                     " (stroke (width 0.1)) (fill none) (layer \"Edge.Cuts\")))",
                 pad + end + " (width 0.2) (fill no)))))", pad + end + " (width 0.2) (fill yes)))))"}) {
            test::Pcb p;
            p.raw(item);
            INFO(item);
            CHECK_FALSE(read_board(p.str()).incomplete_geometry);
        }
        // Without a line KiCad has the disc only (SHAPE_CIRCLE); on Edge.Cuts, width is always 0
        // in edge clearance, so any filled circle is also a SHAPE_CIRCLE only.
        for (const std::string& item : {
                 pad + end + " (width 0) (fill yes)))))",
                 "(gr_circle (center 0 0) " + end + " (layer \"Edge.Cuts\"))",
                 "(gr_circle (center 0 0) " + end + " (stroke (width 0.1)) (fill solid) (layer \"Edge.Cuts\"))"}) {
            test::Pcb p;
            p.raw(item);
            INFO(item);
            CHECK_FALSE(read_board(p.str()).incomplete_geometry);
        }
    }
}

TEST_CASE("kicad arc: the board reads rings and large arcs", "[kicad_arc][board]") {
    const std::string whole = "(start 1 0) (mid -1 0) (end 1 0)";
    const std::string large = "(start 10 10) (mid 30 10.1) (end 50 10)";
    for (const std::string& item : {
             "(arc " + whole + " (layer \"F.Cu\") (width 0.2) (net 0))",
             "(footprint \"a\" (layer \"F.Cu\") (at 4 2 45) (fp_arc " + whole + " (layer \"Edge.Cuts\")))",
             "(gr_arc " + large + " (layer \"Edge.Cuts\"))",
             "(footprint \"a\" (layer \"F.Cu\") (at 0 0) (fp_arc " + large + " (layer \"Edge.Cuts\")))",
             "(footprint \"a\" (layer \"F.Cu\") (at 0 0) (fp_poly (pts (arc " + large + ")) (layer \"Edge.Cuts\")))",
             "(footprint \"a\" (layer \"F.Cu\") (at 0 0) "
             "(pad \"1\" smd custom (at 0 0) (size 0.1 0.1) (layers \"F.Cu\") (options (anchor circle)) "
             "(primitives (gr_arc " + large + " (width 0.15)))))"}) {
        test::Pcb p;
        p.raw(item);
        INFO(item);
        CHECK_FALSE(read_board(p.str()).incomplete_geometry);
    }
    test::Pcb p;
    p.raw("(gr_poly (pts (xy 0 0) (arc (start 0 0) (mid 1 0) (end 2 0)) (xy 1 1)) (layer \"Edge.Cuts\"))");
    CHECK_FALSE(read_board(p.str()).incomplete_geometry);
}

TEST_CASE("kicad arc: special centres", "[kicad_arc]") {
    CHECK(same(kicad_arc_center({0, 0}, {3, 0}, {3, 3}), {2, 1}));            // three points within 5 nm: their mean
    CHECK(same(kicad_arc_center({0, 0}, {1000, 0}, {1000, 600}), {500, 300}));  // a right angle on the axes: halfway
    CHECK(same(kicad_arc_center({0, 0}, {1000, 600}, {0, 0}), {500, 300}));     // a whole circle: halfway to the mid
    CHECK(same(kicad_arc_center({10e6, 0}, {6e6, 8e6}, {0, 10e6}), {0, 0}));
}

TEST_CASE("kicad arc: a graphic arc is a centre and two ends by increasing angle", "[kicad_arc]") {
    const Vec s{10e6, 0}, m{6e6, 8e6}, e{0, 10e6};
    for (const bool back : {false, true}) {  // a quarter circle, drawn both ways
        const DrawnArc d = back ? drawn_arc(e, m, s) : drawn_arc(s, m, e);
        CHECK(same(d.centre, {0, 0}));
        CHECK(same(d.start, s));
        CHECK(same(d.end, e));
        // The middle is KiCad's own, at 45 degrees, not the file's.
        const ArcPoints q = shape_arc_points(d);
        CHECK(same(q.start, s));
        CHECK(same(q.mid, {7071068, 7071068}));
        CHECK(same(q.end, e));
    }
    // 300 degrees with the mid point 20 degrees from an end: KiCad exchanges the ends, and has the
    // other 60 degrees (kicad-cli 10.0.9; tests/kicad/arc_centres). At 95 degrees it does not.
    const Vec far{5e6, -8660254};
    CHECK(same(drawn_arc(s, {9396926, 3420201}, far).start, far));
    CHECK(same(shape_arc_points(drawn_arc(s, {9396926, 3420201}, far)).mid, {8660254, -5e6}));
    CHECK(same(drawn_arc(s, {-871557, 9961947}, far).start, s));
    // Through angle 0: the end's angle goes past the start's.
    const ArcPoints q = shape_arc_points({{0, 0}, {0, -10e6}, {0, 10e6}});
    CHECK(same(q.mid, {10e6, 0}));
    CHECK(same(q.end, {0, 10e6}));
    // Equal ends are a whole turn.
    const ArcPoints whole = shape_arc_points({{0, 0}, {10e6, 0}, {10e6, 0}});
    CHECK(same(whole.mid, {-10e6, 0}));
    CHECK(same(whole.end, {10e6, 0}));
}

TEST_CASE("kicad arc: the board reader uses it for tracks, outlines and pads", "[kicad_arc][board]") {
    // The first case's arc on a track, on the outline, in a footprint's outline and in a pad.
    const std::string own = "(start 1.2 0.4) (mid 0.711265 0.698614) (end 0.3 0.3)";
    const std::string placed = "(start 13.8 14.6) (mid 14.288735 14.301386) (end 14.7 14.7)";
    test::Pcb p;
    p.raw("(arc " + placed + " (width 0.15) (layer \"F.Cu\") (net 0))");
    p.raw("(gr_arc " + placed + " (layer \"Edge.Cuts\"))");
    p.raw("(footprint \"a\" (layer \"F.Cu\") (at 15 15 180) (fp_arc " + own + " (layer \"Edge.Cuts\")) "
          "(fp_arc (start 0 0) (mid 1 0) (end 2 0) (layer \"Edge.Cuts\")) "
          "(pad \"1\" smd custom (at 0 0 180) (size 0.1 0.1) (layers \"F.Cu\") (options (anchor circle)) "
          "(primitives (gr_arc " + own + " (width 0.15)))))");
    const Board b = read_board(p.str());
    CHECK_FALSE(b.incomplete_geometry);
    REQUIRE(b.tracks.size() == 1);
    CHECK(same(b.tracks[0].geom.c, {14237100, 14766100}));
    REQUIRE(b.edges.size() == 3);
    CHECK(same(b.edges[0].geom.c, {14237100, 14766100}));
    CHECK(same(b.edges[1].geom.c, {14237100, 14766100}));
    CHECK_FALSE(b.edges[2].curved);
    CHECK(same(b.edges[2].b, {13e6, 15e6}));
    REQUIRE(b.pads.size() == 1);
    int arcs = 0;
    for (const PadPart& part : b.pads[0].copper_on(0).parts)
        if (part.curved) {
            ++arcs;
            CHECK(same(part.geom.c, {14237100, 14766100}));
        }
    CHECK(arcs == 1);
}

TEST_CASE("kicad arc: the polygon starts and ends with half steps", "[kicad_arc]") {
    // Radius 1000 nm. The maximum step of 45 degrees gives eight steps per turn.
    // The radial correction is round(1000 * (sec(22.5) - 1)) / 2 = 41 nm.
    const auto ring = polygon_arc_points({1000, 0}, {-1000, 0}, {1000, 0});
    REQUIRE(ring.size() == 10);
    CHECK(same(ring.front(), ring.back()));
    CHECK(same(ring[1], {962, 398}));
    CHECK(same(ring[8], {962, -398}));
    const auto reversed = polygon_arc_points({1000, 0}, {0, -1000}, {-1000, 0});
    REQUIRE(reversed.size() == 6);
    CHECK(same(reversed[1], {962, -398}));
    CHECK(polygon_arc_points({100, 0}, {0, 100}, {-100, 0}).size() == 2);
    CHECK(polygon_arc_points({0, 0}, {10000, 0}, {20000, 0}).size() == 2);
}

TEST_CASE("kicad arc: Bezier chords follow the project tolerance", "[kicad_arc]") {
    // The control points are 10000 nm above the baseline. The flatness test
    // uses 3/4 of that distance. A smaller tolerance splits the curve.
    const Vec a{0, 0}, b{0, 10000}, c{10000, 10000}, d{10000, 0};
    CHECK(bezier_points(a, b, c, d, 7500).size() == 2);
    const auto pts = bezier_points(a, b, c, d, 1875);
    REQUIRE(pts.size() >= 3);
    CHECK(same(pts.front(), a));
    // The split at 2 sqrt(1875 / 30000) = 1/2 needs one further half step.
    CHECK(same(pts[1], {1563, 5625}));
    CHECK(same(pts[2], {5000, 7500}));
    CHECK(same(pts.back(), d));
    // The first derivative vanishes. KiCad halves the curve.
    CHECK(bezier_points(a, a, c, d, 100).size() > 2);
    CHECK(bezier_points(a, a, a, a, 100).size() == 2);
    // Two inflections at the roots of -576t^2 + 261t - 27.
    const auto bends = bezier_points(a, {-10000, 8000}, {6000, -6000}, d, 100);
    REQUIRE(bends.size() > 3);
    CHECK(same(bends.back(), d));
    // Other directions of the control polygon.
    for (const Vec v : {Vec{8000, -10000}, Vec{-20000, -10000}, Vec{-20000, 2000}}) {
        const auto points = bezier_points(a, {30000, 10000}, v, d, 100);
        REQUIRE(points.size() > 2);
        CHECK(same(points.front(), a));
        CHECK(same(points.back(), d));
    }
}

TEST_CASE("Bezier edges join the board outline in either direction", "[kicad_arc][board]") {
    test::Pcb pcb;
    pcb.raw("(gr_line (start 0 0) (end 10 0) (layer \"Edge.Cuts\"))");
    pcb.raw("(gr_curve (pts (xy 0 0) (xy 0 8) (xy 10 8) (xy 10 0)) (layer \"Edge.Cuts\"))");
    Board board = read_board(pcb.str());
    const auto coarse = creep_body(board, 50000);
    REQUIRE(coarse.outlines.size() == 1);
    CHECK(coarse.open_pieces == 0);
    CHECK(outline_around(coarse, {5e6, 3e6}) == 0);
    std::reverse(board.edges.begin(), board.edges.end());
    const auto fine = creep_body(board, 1000);
    REQUIRE(fine.outlines.size() == 1);
    CHECK(fine.outlines[0].size() > coarse.outlines[0].size());
    CHECK(outline_around(fine, {5e6, 3e6}) == 0);
}

TEST_CASE("KiCad tests for a straight arc before it turns a graphic", "[board][kicad_arc]") {
    const std::string arc = "(start 0 0) (mid 5 -0.004) (end 10 0)";
    test::Pcb p;
    p.raw("(footprint F (layer F.Cu) (at 5 5 90) (fp_arc " + arc + " (layer F.CrtYd)) "
          "(fp_arc " + arc + " (layer Edge.Cuts)) "
          "(pad 1 smd custom (at 0 0 90) (size 0.2 0.2) (layers F.Cu) (options (anchor circle)) "
          "(primitives (gr_arc " + arc + " (width 0.2)))))");
    const Board b = read_board(p.bare());  // The footprint already supplies the only edge.
    CHECK_FALSE(b.incomplete_geometry);
    REQUIRE(b.edges.size() == 1);
    CHECK_FALSE(b.edges.front().curved);
    CHECK(same(b.edges.front().b, {5e6, -5e6}));
    REQUIRE(b.footprints.at(0).courtyard[0].size() == 1);
    CHECK_FALSE(b.footprints[0].courtyard[0].front().curved);
    const auto& parts = b.pads.at(0).copper_on(0).parts;
    REQUIRE(parts.size() == 2);
    CHECK_FALSE(parts.back().curved);
    CHECK(same(parts.back().b, {5e6, -5e6}));
}

TEST_CASE("arc and via connectivity includes the KiCad endpoint and circle tests", "[kicad_arc]") {
    auto meets = [](Vec start, Vec mid, Vec end, double width, Vec centre, double radius) {
        return kicad_arc::ArcShape(start, mid, end, width).meets_circle(centre, radius);
    };

    CHECK(meets({10e6, 0}, {6e6, 8e6}, {0, 10e6}, 2e5, {0, 0}, 10e6) == true);
    // Seed 104064735: arc strictly inside the via circle, >= width/2 from its circumference -> false.
    CHECK(meets({55103603, 44825922}, {55034550, 44956440}, {55000000, 45100000}, 250000, {55000000, 45000000}, 400000) == false);
    // Seed 104062284: clockwise arc ending 1 nm inside the via rim -> false; swapped CCW -> true.
    CHECK(meets({65947277, 4402009}, {65492481, 4587882}, {65224999, 5000000}, 300000, {65000000, 5000000}, 225000) == false);
    CHECK(meets({65224999, 5000000}, {65492481, 4587882}, {65947277, 4402009}, 300000, {65000000, 5000000}, 225000) == true);
    // Circle-circle intersection inside slice on both branches (+y and -y) -> true.
    CHECK(meets({0, 10e6}, {10e6, 0}, {0, -10e6}, 2e5, {10e6, 2e6}, 3e6) == true);
    CHECK(meets({0, -10e6}, {10e6, 0}, {0, 10e6}, 2e5, {10e6, -2e6}, 3e6) == true);
    // Full-circle arc (start == end) -> collides when near circumference, not when far.
    CHECK(meets({1e6, 0}, {-1e6, 0}, {1e6, 0}, 2e5, {1.05e6, 0}, 2e5) == true);
    CHECK(meets({1e6, 0}, {-1e6, 0}, {1e6, 0}, 2e5, {5e6, 0}, 2e5) == false);
    // Co-centred circle inside arc's circle (nearest_on_circle dx==0, dy==0 fallback).
    CHECK(meets({1e6, 0}, {0, 1e6}, {-1e6, 0}, 2e5, {0, 0}, 2e5) == false);
}

TEST_CASE("kicad arc: a point turned about a centre", "[kicad_arc][groove]") {
    CHECK(same(kicad_turn({10, 0}, {0, 0}, 90), {0, 10}));
    CHECK(same(kicad_turn({10, 0}, {0, 0}, -90), {0, -10}));
    CHECK(same(kicad_turn({15, 5}, {5, 5}, 180), {-5, 5}));
    CHECK(same(kicad_turn({15, 5}, {5, 5}, 0), {15, 5}));
    CHECK(same(kicad_turn({1000, 0}, {0, 0}, 30), {866, 500}));
}

TEST_CASE("A neck uses the two turns of PCB_ARC::HitTest", "[kicad_arc][connection_width]") {
    // KiCad 10.0.9, seeds 104062493 and 104062741. Each arc turns -90 degrees
    // for a hit test, although the copper polygon runs through the mid point.
    const Vec a{55169879, 54610837}, m{55414692, 54908691}, b{54610837, 54830121};
    CHECK_FALSE(kicad_arc_hit(a, m, b, {54806382, 55066157}, 261999));
    CHECK_FALSE(kicad_arc_hit({34814926, 24617829}, {35200399, 24625638}, {34617829, 25185074},
                              {35058480, 24803926}, 272000));
    CHECK(kicad_arc_hit(a, m, b, a, 0));
    CHECK(kicad_arc_hit(b, m, a, b, 0));
    CHECK(kicad_arc_hit(a, m, b, {55000000, 54575800}, 1000));
    CHECK(kicad_arc_hit(b, m, a, {55000000, 54575800}, 1000));
    CHECK_FALSE(kicad_arc_hit(a, m, b, {55000000, 55000000}, 1000));
}
