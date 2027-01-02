// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's creepage graph with a minimum groove width (src/kicad_groove.cpp), on boards
// small enough to calculate each path by hand.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <utility>
#include <vector>

#include "../src/creepage_board.hpp"
#include "../src/kicad_groove.hpp"
#include "hd/board.hpp"

using namespace hd;
using namespace hd::creep;
using namespace hd::creep::kicad;
using Catch::Approx;

namespace {

constexpr double MM = 1e6;

std::vector<Vec> box(double x0, double y0, double x1, double y1) {
    return {{x0 * MM, y0 * MM}, {x1 * MM, y0 * MM}, {x1 * MM, y1 * MM}, {x0 * MM, y1 * MM}};
}

struct Maker {
    GrooveBoard b;
    explicit Maker(double groove, double most = 20) {
        b.width = groove * MM;
        b.max_weight = most * MM;
        rect(0, 0, 40, 30, true);
    }
    Maker& rect(double x0, double y0, double x1, double y1, bool outer = false) {
        EdgeItem e;
        e.kind = EdgeItem::Kind::Polygon;
        e.points = box(x0, y0, x1, y1);
        for (std::size_t i = 0; i < 4; ++i) e.sides.emplace_back(e.points[i], e.points[(i + 1) % 4]);
        b.items.push_back(e);
        b.loops.push_back({e.points, outer, outer ? -1 : 0});
        return *this;
    }
    Maker& circle(double x, double y, double r) {
        EdgeItem e;
        e.kind = EdgeItem::Kind::Circle;
        e.circle = {{x * MM, y * MM}, r * MM};
        b.items.push_back(e);
        b.loops.push_back({cutout_polygon(e.circle.c, e.circle.r), false, 0});
        return *this;
    }
    Maker& slot(double ax, double ay, double bx, double by, double r) {
        const SlotWall w = slot_wall({ax * MM, ay * MM}, {bx * MM, by * MM}, r * MM);
        for (const auto& side : {w.side1, w.side2}) {
            EdgeItem e;
            e.points = {side.first, side.second};
            e.sides = {side};
            b.items.push_back(e);
        }
        for (const KicadArc& a : {w.end_a, w.end_b}) {
            EdgeItem e;
            e.kind = EdgeItem::Kind::Arc;
            e.arc = a;
            b.items.push_back(e);
        }
        b.loops.push_back({hole_polygon({ax * MM, ay * MM}, {bx * MM, by * MM}, r * MM), false, -1});
        return *this;
    }
    std::shared_ptr<GrooveEdge> edge() const { return std::make_shared<GrooveEdge>(b); }
};

Piece disc(double x, double y, double r) {
    Piece p;
    p.a = p.b = {x * MM, y * MM};
    p.r = r * MM;
    return p;
}
Piece track(double x0, double y0, double x1, double y1, double w) {
    Piece p;
    p.a = {x0 * MM, y0 * MM};
    p.b = {x1 * MM, y1 * MM};
    p.r = w / 2 * MM;
    p.stroke = true;
    return p;
}
Piece ring(std::vector<Vec> poly) {
    Piece p;
    p.poly = std::move(poly);
    return p;
}

Result between(const std::shared_ptr<GrooveEdge>& e, Piece a, Piece b, double target, std::vector<std::pair<Vec, Vec>> barriers = {}) {
    GrooveNetwork n(e, std::move(barriers), {{std::move(a)}, {std::move(b)}}, target * MM, false);
    return n.shortest(0, 1, target * MM);
}

double sum(const Result& r) {
    double s = 0;
    for (const Step& t : r.path) s += t.length;
    return s;
}

}  // namespace

TEST_CASE("groove: which steps a board allows", "[creepage][kicad][groove]") {
    // A slot 30 um wide from y = 11 to 19.
    const auto wide = Maker(0.04).rect(12, 11, 12.03, 19).edge(), narrow = Maker(0.02).rect(12, 11, 12.03, 19).edge();
    const Vec p{9 * MM, 15 * MM}, q{17 * MM, 15 * MM};
    CHECK(wide->allows(p, q));          // two crossings 30 um apart, no more than 40
    CHECK_FALSE(narrow->allows(p, q));  // more than 20
    CHECK(narrow->allows({9 * MM, 5 * MM}, {17 * MM, 5 * MM}));  // past the slot
    CHECK_FALSE(wide->allows(p, {12.01 * MM, 15 * MM}));         // one crossing: into the slot
    // The middle must be on the board: a step that ends on the two sides of the slot does not cross
    // them (within 50 nm of its ends), but it is in the slot.
    CHECK_FALSE(Maker(0.04).slot(20, 10, 20, 12, 0.5).edge()->allows({19.5 * MM, 12 * MM}, {20.5 * MM, 12 * MM}));
    // A path leaves the board and comes back: the board's own outline is an edge too.
    CHECK_FALSE(wide->allows({-1 * MM, 5 * MM}, {41 * MM, 5 * MM}));
}

TEST_CASE("groove: a point on the board, in a hole and near an edge", "[creepage][kicad][groove]") {
    const auto e = Maker(0.04).rect(10, 10, 20, 20).slot(30, 10, 30, 12, 1).edge();
    CHECK(e->on_board({5 * MM, 5 * MM}, 100));
    CHECK_FALSE(e->on_board({15 * MM, 15 * MM}, 100));
    CHECK_FALSE(e->on_board({30 * MM, 11 * MM}, 100));
    CHECK_FALSE(e->on_board({50 * MM, 5 * MM}, 100));
    // KiCad adds 1 nm to its tolerance.
    CHECK(e->on_board({10 * MM + 101, 15 * MM}, 100));
    CHECK_FALSE(e->on_board({10 * MM + 102, 15 * MM}, 100));
    CHECK(e->on_board({-101, 15 * MM}, 100));
    CHECK_FALSE(e->on_board({-102, 15 * MM}, 100));
}

TEST_CASE("groove: a second board on the panel", "[creepage][kicad][groove]") {
    Maker m(0.04);
    m.rect(50, 0, 90, 30, true);
    m.rect(60, 10, 70, 20);
    m.b.loops.back().owner = 1;
    m.slot(80, 10, 80, 12, 1);
    const auto e = m.edge();
    CHECK(e->on_board({5 * MM, 5 * MM}, 100));
    CHECK_FALSE(e->on_board({45 * MM, 5 * MM}, 100));
    CHECK(e->on_board({55 * MM, 5 * MM}, 100));
    CHECK_FALSE(e->on_board({65 * MM, 15 * MM}, 100));
    CHECK_FALSE(e->on_board({80 * MM, 11 * MM}, 100));
}

TEST_CASE("groove: a path crosses a narrow slot and goes round a wide one", "[creepage][kicad][groove]") {
    // Two square pads of 2 mm, 8 mm apart. Round the slot's end: from (9, 14) to (12, 11), along
    // 0.03, and from (12.03, 11) to (17, 14).
    const Piece a = ring(box(7, 14, 9, 16)), b = ring(box(17, 14, 19, 16));
    const Result over = between(Maker(0.04).rect(12, 11, 12.03, 19).edge(), a, b, 15);
    REQUIRE(over.found);
    CHECK(over.distance == Approx(8 * MM).margin(2));
    CHECK(over.path.size() == 1);
    CHECK(over.source_piece == 0);
    CHECK(over.target_piece == 0);
    const Result round = between(Maker(0.02).rect(12, 11, 12.03, 19).edge(), a, b, 15);
    REQUIRE(round.found);
    CHECK(round.distance == Approx((std::hypot(3, 3) + 0.03 + std::hypot(4.97, 3)) * MM).margin(3));  // KiCad: 10.0779
    CHECK(round.path.size() == 3);
    CHECK(sum(round) == Approx(round.distance));
    CHECK(round.path.front().from.x == 9 * MM);
    CHECK(round.path.back().to.x == 17 * MM);
    // No path so short.
    CHECK_FALSE(between(Maker(0.02).rect(12, 11, 12.03, 19).edge(), a, b, 10).found);
    CHECK_FALSE(between(Maker(0.04).rect(12, 11, 12.03, 19).edge(), a, b, 7.9).found);
}

TEST_CASE("groove: round an unplated hole", "[creepage][kicad][groove]") {
    // Discs of radius 0.5, 3 mm from the centre of a hole of radius 1: two tangents of
    // sqrt(9 - 1) - 0.5, and the wall between them, 180 - 2 acos(1/3) degrees.
    const double expect = 2 * (std::sqrt(8.0) - 0.5) + (std::numbers::pi - 2 * std::acos(1.0 / 3));
    for (double groove : {0.02, 0.5}) {  // the last part of the wall is a straight step of the same length
        const Result r = between(Maker(groove).circle(13, 15, 1).edge(), disc(10, 15, 0.5), disc(16, 15, 0.5), 6);
        REQUIRE(r.found);
        CHECK(r.distance == Approx(expect * MM).margin(5));  // KiCad: 5.3365 (tests/kicad/creep_npth)
        CHECK(sum(r) == Approx(r.distance));
        CHECK(std::count_if(r.path.begin(), r.path.end(), [](const Step& s) { return s.arc; }) == 1);
    }
    // The wall between the two points is shorter than the groove width: KiCad makes no step there.
    CHECK_FALSE(between(Maker(0.7).circle(13, 15, 1).edge(), disc(10, 15, 0.5), disc(16, 15, 0.5), 6).found);
}

TEST_CASE("groove: KiCad's shortened wall steps meet in one point", "[creepage][kicad][groove]") {
    // A groove wider than a hole's diameter, 2: each step along the wall goes to one common point
    // for its length less the width, so two such steps are a path. The two tangent points of each
    // disc are 2 acos(1/3) = 2.462 apart along the wall: 2 (sqrt(8) - 0.5) + 2 (2.462 - 2.1).
    const auto e = Maker(2.1).circle(13, 15, 1).edge();
    const Result r = between(e, disc(10, 15, 0.5), disc(16, 15, 0.5), 9);
    REQUIRE(r.found);
    CHECK(r.distance == Approx((2 * (std::sqrt(8.0) - 0.5) + 2 * (2 * std::acos(1.0 / 3) - 2.1)) * MM).margin(5));  // KiCad: 5.3807
}

TEST_CASE("groove: round the end of an unplated slot", "[creepage][kicad][groove]") {
    // The slot of tests/kicad/creep_npth_slot: 1 x 4 mm, discs of 0.5 at 3 mm. The path goes round
    // an end of radius 0.5 whose centre is d = hypot(3, 1.5) from each disc: two tangents of
    // sqrt(d^2 - 0.25) - 0.5, and a wall of 180 + 2 asin(1.5 / d) - 2 acos(0.5 / d) degrees.
    const double d = std::hypot(3, 1.5);
    const double expect = 2 * (std::sqrt(d * d - 0.25) - 0.5) + 0.5 * (std::numbers::pi + 2 * std::asin(1.5 / d) - 2 * std::acos(0.5 / d));
    const Result r = between(Maker(0.02).slot(13, 13.5, 13, 16.5, 0.5).edge(), disc(10, 15, 0.5), disc(16, 15, 0.5), 10);
    REQUIRE(r.found);
    CHECK(r.distance == Approx(expect * MM).margin(150));  // KiCad: 6.2465, with ends on its 100 nm grid
}

TEST_CASE("groove: a track's centre line blocks a step from copper, not one along the edge", "[creepage][kicad][groove]") {
    const Piece a = track(9, 14, 9, 16, 0.2), b = track(17, 14, 17, 16, 0.2);
    const auto e = Maker(0.04).rect(12, 11, 12.03, 19).edge();
    const Result open = between(e, a, b, 15);
    REQUIRE(open.found);
    CHECK(open.distance == Approx(7.8 * MM).margin(2));
    // A track of a third net beside the slot, longer than the slot: every step to its far side is cut.
    const std::vector<std::pair<Vec, Vec>> wall{{{14 * MM, 1 * MM}, {14 * MM, 29 * MM}}};
    CHECK_FALSE(between(e, a, b, 15, wall).found);
    // The slot's short sides are steps from edge to edge: a track across them does not cut them.
    const auto closed = Maker(0.02).rect(12, 11, 12.03, 19).edge();
    const std::vector<std::pair<Vec, Vec>> across{{{12.015 * MM, 5 * MM}, {12.015 * MM, 12 * MM}}, {{12.015 * MM, 18 * MM}, {12.015 * MM, 25 * MM}}};
    CHECK(between(closed, a, b, 15, across).found);
}

TEST_CASE("groove: overlapping cutouts", "[creepage][kicad][groove]") {
    // Two round cutouts of radius 1 with their centres 1.5 apart. The part of a wall that is in the
    // other cutout is not an edge: every point of a path along a wall is out of the other circle.
    const auto e = Maker(0.02).circle(12, 15, 1).circle(13.5, 15, 1).edge();
    const Result r = between(e, disc(12.75, 12, 0.5), disc(12.75, 18, 0.5), 12);
    REQUIRE(r.found);
    for (const Step& s : r.path) {
        if (!s.arc) continue;
        const Vec other = s.centre.x < 12.5 * MM ? Vec{13.5 * MM, 15 * MM} : Vec{12 * MM, 15 * MM};
        for (Vec p : {s.from, s.to}) CHECK(length(p - other) > 0.99 * MM);
    }
    // Outside both: the way round one of them.
    CHECK(r.distance > 5 * MM);
    // Slot ends (arcs) are tested too, when any two cutouts overlap.
    const auto more = Maker(0.02).circle(12, 5, 1).circle(13.5, 5, 1).slot(13, 13.5, 13, 16.5, 0.5).edge();
    CHECK(between(more, disc(10, 15, 0.5), disc(16, 15, 0.5), 10).distance == Approx(6.2465 * MM).margin(100));
}

TEST_CASE("groove: a width whose square KiCad's builds read differently", "[creepage][kicad][groove]") {
    // 50 um: the square does not fit in 31 bits. KiCad's macOS build crosses the slot of 30 um, its
    // Linux build goes round it. The answer is the shorter path, and the search is counted.
    const Piece a = ring(box(7, 14, 9, 16)), b = ring(box(17, 14, 19, 16));
    GrooveNetwork n(Maker(0.05).rect(12, 11, 12.03, 19).edge(), {}, {{a}, {b}}, 15 * MM, false);
    const Result r = n.shortest(0, 1, 15 * MM);
    CHECK(r.distance == Approx(8 * MM).margin(2));
    CHECK(n.unsettled() == 1);
    // Where both get the same distance there is nothing to tell.
    GrooveNetwork same(Maker(0.05).edge(), {}, {{a}, {b}}, 15 * MM, false);
    CHECK(same.shortest(0, 1, 15 * MM).distance == Approx(8 * MM).margin(2));
    CHECK(same.unsettled() == 0);
}

TEST_CASE("groove: the target of a search and of the graph", "[creepage][kicad][groove]") {
    const auto e = Maker(0.02).rect(12, 11, 12.03, 19).edge();
    const std::vector<std::vector<Piece>> nets{{ring(box(7, 14, 9, 16))}, {disc(30, 5, 0.5), ring(box(17, 14, 19, 16))}, {}};
    GrooveNetwork one(e, {}, nets, 20 * MM, true);
    CHECK(one.shortest(0, 1, 15 * MM).found);
    CHECK_FALSE(one.shortest(0, 1, 10 * MM).found);  // longer than this pair is asked
    CHECK(one.shortest(0, 1, 15 * MM).target_piece == 1);
    CHECK(one.shortest(1, 0, 15 * MM).source_piece == 1);
    CHECK(one.shortest(1, 0, 15 * MM).distance == Approx(one.shortest(0, 1, 15 * MM).distance).margin(1));
    // Not a search.
    CHECK_FALSE(one.shortest(0, 0, 15 * MM).found);
    CHECK_FALSE(one.shortest(0, 2, 15 * MM).found);
    CHECK_FALSE(one.shortest(0, 7, 15 * MM).found);
    CHECK_FALSE(one.shortest(0, 1, 0).found);
}

TEST_CASE("groove: copper arcs", "[creepage][kicad][groove]") {
    Piece a;
    a.kicad_arc = true;
    a.arc = arc_of_track({7 * MM, 13 * MM}, {9 * MM, 15 * MM}, {7 * MM, 17 * MM}, 0.2 * MM);  // radius 2 about (7, 15)
    a.a = {7 * MM, 13 * MM};
    a.b = {7 * MM, 17 * MM};
    a.r = 2.1 * MM;
    // Across the slot, straight to the other net: from x = 9.1 to 16.9, to a disc, a track and an arc.
    const auto e = Maker(0.04).rect(12, 11, 12.03, 19).edge();
    CHECK(between(e, a, disc(17.4, 15, 0.5), 9).distance == Approx(7.8 * MM).margin(3));
    CHECK(between(e, disc(17.4, 15, 0.5), a, 9).distance == Approx(7.8 * MM).margin(3));
    CHECK(between(e, a, track(17, 14, 17, 16, 0.2), 9).distance == Approx(7.8 * MM).margin(3));
    CHECK(between(e, track(17, 14, 17, 16, 0.2), a, 9).distance == Approx(7.8 * MM).margin(3));
    Piece b = a;
    b.arc = arc_of_track({19 * MM, 13 * MM}, {17 * MM, 15 * MM}, {19 * MM, 17 * MM}, 0.2 * MM);
    CHECK(between(e, a, b, 9).distance == Approx(7.8 * MM).margin(3));
    // To the corners of a slot that is too wide.
    const auto closed = Maker(0.02).rect(12, 11, 12.03, 19).edge();
    const Result r = between(closed, a, disc(17.4, 15, 0.5), 12);
    REQUIRE(r.found);
    // From the arc's outer side towards (12, 11): hypot(5, 4) - 2.1; then hypot(5.37, 4) - 0.5.
    CHECK(r.distance == Approx((std::hypot(5, 4) - 2.1 + 0.03 + std::hypot(5.37, 4) - 0.5) * MM).margin(5));
    // The hole blocks the direct path. Compare with the same hole far away.
    GrooveNetwork n(Maker(0.04).circle(12, 15, 1).edge(), {}, {{a}, {disc(16, 15, 0.5)}}, 9 * MM, false);
    CHECK_FALSE(n.shortest(0, 1, 9 * MM).found);
    GrooveNetwork far(Maker(0.04).circle(35, 15, 1).edge(), {}, {{a}, {disc(16, 15, 0.5)}}, 9 * MM, false);
    CHECK(far.shortest(0, 1, 9 * MM).distance == Approx(6.4 * MM).margin(3));
}

TEST_CASE("groove: a board's edge items are in KiCad's order", "[creepage][kicad][groove]") {
    // CollectBoardEdges: the board's graphics, then those in footprints, then the unplated holes.
    // The board has one round corner of 10 mm, (30, 0) to (40, 10) about (30, 10).
    const Board b = read_board(R"((kicad_pcb (version 20241229) (net 0 "")
        (footprint "L:F" (layer "F.Cu") (at 20 20)
            (fp_circle (center 0 0) (end 1 0) (stroke (width 0.05)) (layer "Edge.Cuts"))
            (pad "" np_thru_hole circle (at 10 0) (size 2 2) (drill 2) (layers "*.Cu")))
        (gr_line (start 0 0) (end 30 0) (stroke (width 0.2)) (layer "Edge.Cuts"))
        (gr_arc (start 30 0) (mid 37.071068 2.928932) (end 40 10) (layer "Edge.Cuts"))
        (gr_line (start 40 10) (end 40 30) (layer "Edge.Cuts"))
        (gr_line (start 40 30) (end 0 30) (layer "Edge.Cuts"))
        (gr_line (start 0 30) (end 0 0) (layer "Edge.Cuts"))
        (gr_circle (center 10 10) (end 12 10) (layer "Edge.Cuts"))))");
    CreepBody body = creep_body(b, kMaxError, {.kicad_loops = true});
    CHECK(body.open_pieces == 0);
    const GrooveBoard g = groove_board(b, body, kMaxError, 0.1 * MM, 5 * MM);
    using K = EdgeItem::Kind;
    std::vector<K> kinds;
    for (const EdgeItem& e : g.items) kinds.push_back(e.kind);
    REQUIRE(kinds == std::vector<K>{K::Segment, K::Arc, K::Segment, K::Segment, K::Segment, K::Circle, K::Circle, K::Circle});
    CHECK(g.items[0].width == 0.2 * MM);
    REQUIRE(g.items[0].sides.size() == 1);
    CHECK(g.items[0].sides[0].second.x == 30 * MM);
    const KicadArc& a = g.items[1].arc;
    CHECK(std::abs(a.c.x - 30 * MM) <= 2);
    CHECK(std::abs(a.c.y - 10 * MM) <= 2);
    CHECK(std::abs(a.r - 10 * MM) <= 2);
    CHECK(a.start == Approx(-90).margin(1e-4));
    CHECK(a.end == Approx(0).margin(1e-4));
    auto circle = [&](std::size_t i, double x, double y, double r, double width) {
        CHECK(g.items[i].circle.c.x == x * MM);
        CHECK(g.items[i].circle.c.y == y * MM);
        CHECK(g.items[i].circle.r == r * MM);
        CHECK(g.items[i].width == width * MM);
    };
    circle(5, 10, 10, 2, b.edges.back().width / MM);
    circle(6, 20, 20, 1, 0.05);
    circle(7, 30, 20, 1, 0.1);  // a hole: PCB_SHAPE's default line
    // One outer loop, the two cutouts in it, and the hole, which goes through every loop.
    REQUIRE(g.loops.size() == 4);
    int outer = -1;
    std::vector<int> owners;
    for (std::size_t i = 0; i < g.loops.size(); ++i) {
        if (g.loops[i].outer) outer = static_cast<int>(i);
        else owners.push_back(g.loops[i].owner);
    }
    REQUIRE(outer >= 0);
    CHECK(owners == std::vector<int>{outer, outer, -1});
    const GrooveEdge edge(g);
    CHECK(edge.on_board({5 * MM, 5 * MM}, 100));
    CHECK_FALSE(edge.on_board({39 * MM, 1 * MM}, 100));   // off the round corner
    CHECK(edge.on_board({36 * MM, 4 * MM}, 100));         // 8.485 mm from the corner's centre
    CHECK_FALSE(edge.on_board({10 * MM, 11 * MM}, 100));  // in the three round holes
    CHECK_FALSE(edge.on_board({20 * MM, 20.5 * MM}, 100));
    CHECK_FALSE(edge.on_board({30 * MM, 19.5 * MM}, 100));
}

TEST_CASE("groove: a straight arc is a segment and a Bezier only bounds the board", "[creepage][kicad][groove]") {
    const Board b = read_board(R"((kicad_pcb (version 20241229) (net 0 "")
        (gr_arc (start 1 1) (mid 2 1) (end 3 1) (layer "Edge.Cuts"))
        (gr_curve (pts (xy 3 1) (xy 3 3) (xy 1 3) (xy 1 1)) (layer "Edge.Cuts"))))");
    CreepBody body = creep_body(b, kMaxError, {.kicad_loops = true});
    const GrooveBoard g = groove_board(b, body, kMaxError, 0.1 * MM, 5 * MM);
    REQUIRE(g.loops.size() == 1);
    CHECK(g.loops.front().poly.size() > 2);
    REQUIRE(g.items.size() == 1);
    CHECK(g.items.front().kind == EdgeItem::Kind::Segment);
    REQUIRE(g.items.front().sides.size() == 1);
    CHECK(g.items.front().sides.front().first.x == MM);
    CHECK(g.items.front().sides.front().second.x == 3 * MM);
}
