// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Graphics on copper layers: their geometry, reading them, and what the checker does with them.
// tests/kicad/copper_graphics holds the same behaviour against KiCad itself.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <numbers>
#include <string>
#include <vector>

#include "core_shape.hpp"
#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/connectivity.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/graphic.hpp"
#include "hd/report.hpp"
#include "hd/sexpr.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Approx;

namespace {
constexpr double kMm = 1e6;

// How far p is from the copper: negative inside a stroke or a disc, 0 inside a polygon.
double gap(const PadCopper& c, Vec p) {
    double best = 1e18;
    CoreShape at;
    at.a = at.b = p;
    for (const auto& part : c.parts) {
        const CoreShape s = core_of(c, part);
        best = std::min(best, closest_cores(at, s).dist - s.r);
    }
    return best;
}
bool inside(const PadCopper& c, Vec p) { return gap(c, p) <= 0; }

GraphicGeom geom(GraphicShape shape, std::vector<Vec> pts, double width, bool filled = false, double radius = 0) {
    GraphicGeom g;
    g.shape = shape;
    g.pts = std::move(pts);
    g.width = width;
    g.filled = filled;
    g.corner_radius = radius;
    return g;
}

Rules quiet_rules() {
    Rules r;
    r.clearance = 200000;
    r.hole_to_hole = r.hole_clearance = r.edge_clearance = 0;
    return hd::test::ignore_dangling(r);
}

DrcResult check(const std::string& text, const Rules& r = quiet_rules(), bool propagate = false) {
    DrcOptions o;
    o.threads = 1;
    o.propagate_nets = propagate;
    return run_drc(read_board(text), r, o);
}

std::size_t count(const DrcResult& r, const std::string& type) {
    return static_cast<std::size_t>(std::count_if(r.violations.begin(), r.violations.end(), [&](const Violation& v) { return v.type == type; }));
}

bool has_note(const Board& b, const std::string& s) {
    return std::any_of(b.notes.begin(), b.notes.end(), [&](const std::string& n) { return n.find(s) != std::string::npos; });
}

// A graphic of the board (KiCad 10 style nets).
std::string gr(const std::string& kind, const std::string& body, double width, const std::string& net = "", const std::string& fill = "",
               const std::string& layer = "(layer \"F.Cu\")") {
    return "(gr_" + kind + " " + body + " (stroke (width " + std::to_string(width) + ") (type solid))" + (fill.empty() ? "" : " (fill " + fill + ")") +
           " " + layer + (net.empty() ? "" : " (net \"" + net + "\")") + " (uuid \"g\"))";
}

std::string footprint(const std::string& body, const std::string& at = "0 0") {
    return "(footprint \"L:F\" (layer \"F.Cu\") (uuid \"fp\") (at " + at + ") (property \"Reference\" \"U1\" (layer \"F.SilkS\")) " + body + ")";
}

Rules with_custom(const std::string& text, const Board& b) {
    Rules r = quiet_rules();
    std::vector<std::vector<std::string>> layers;
    for (const auto& l : b.copper_layers) layers.push_back({l});
    r.custom = std::make_shared<const RuleFile>(parse_rule_file("(version 1)\n" + text, layers));
    REQUIRE(r.custom->errors.empty());
    return r;
}
}  // namespace

// ---- geometry ----

TEST_CASE("graphic: a line and an arc are strokes", "[graphic]") {
    PadCopper line = build_graphic_copper(geom(GraphicShape::Line, {{0, 0}, {4 * kMm, 0}}, 200000));
    REQUIRE(line.parts.size() == 1);
    CHECK(gap(line, {2 * kMm, 300000}) == Approx(200000));
    CHECK(gap(line, {5 * kMm, 0}) == Approx(900000));
    // A line of no length is still a segment to KiCad (its tie rules differ from a circle's).
    PadCopper dot = build_graphic_copper(geom(GraphicShape::Line, {{0, 0}, {0, 0}}, 200000));
    CHECK_FALSE(core_of(dot, dot.parts[0]).circle);

    PadCopper arc = build_graphic_copper(geom(GraphicShape::Arc, {{-kMm, 0}, {0, kMm}, {kMm, 0}}, 200000));
    REQUIRE(arc.parts.size() == 1);
    CHECK(arc.parts[0].curved);
    CHECK(gap(arc, {0, 0}) == Approx(900000));
    CHECK(gap(arc, {0, 2 * kMm}) == Approx(900000));
    // Three points in line: the segment between the ends, wherever the mid point is.
    CHECK(is_straight_arc({0, 0}, {kMm, 0}, {2 * kMm, 0}));
    CHECK_FALSE(is_straight_arc({0, 0}, {kMm, 1000}, {2 * kMm, 0}));
    CHECK_FALSE(is_straight_arc({0, 0}, {kMm, 0}, {0, 0}));
    PadCopper flat = build_graphic_copper(geom(GraphicShape::Arc, {{0, 0}, {kMm, 0}, {2 * kMm, 0}}, 200000));
    REQUIRE(flat.parts.size() == 1);
    CHECK_FALSE(flat.parts[0].curved);
    // Equal ends: the whole circle through the mid point, or a point.
    PadCopper whole = build_graphic_copper(geom(GraphicShape::Arc, {{0, 0}, {2 * kMm, 0}, {0, 0}}, 200000));
    CHECK(gap(whole, {kMm, 0}) == Approx(900000));
    CHECK(gap(whole, {kMm, kMm}) == Approx(-100000));
    PadCopper point = build_graphic_copper(geom(GraphicShape::Arc, {{0, 0}, {0, 0}, {0, 0}}, 200000));
    CHECK(gap(point, {kMm, 0}) == Approx(900000));
}

TEST_CASE("graphic: a circle is a ring, or a disc when filled", "[graphic]") {
    PadCopper ring = build_graphic_copper(geom(GraphicShape::Circle, {{0, 0}, {kMm, 0}}, 200000));
    CHECK(gap(ring, {0, 0}) == Approx(900000));
    CHECK(gap(ring, {0, 2 * kMm}) == Approx(900000));
    PadCopper disc = build_graphic_copper(geom(GraphicShape::Circle, {{0, 0}, {kMm, 0}}, 200000, true));
    CHECK(inside(disc, {0, 0}));
    CHECK(gap(disc, {0, 2 * kMm}) == Approx(900000));  // the stroke widens it
    PadCopper bare = build_graphic_copper(geom(GraphicShape::Circle, {{0, 0}, {kMm, 0}}, 0, true));
    CHECK(bare.parts.size() == 1);
    CHECK(gap(bare, {0, 2 * kMm}) == Approx(kMm));
    PadCopper none = build_graphic_copper(geom(GraphicShape::Circle, {{0, 0}, {0, 0}}, 200000));
    CHECK(gap(none, {kMm, 0}) == Approx(900000));
}

TEST_CASE("graphic: rectangles, with square and round corners", "[graphic]") {
    const std::vector<Vec> box{{0, 0}, {4 * kMm, 2 * kMm}};
    PadCopper hollow = build_graphic_copper(geom(GraphicShape::Rect, box, 200000));
    CHECK(hollow.parts.size() == 4);
    CHECK(gap(hollow, {2 * kMm, kMm}) == Approx(900000));
    CHECK(gap(hollow, {5 * kMm, kMm}) == Approx(900000));
    PadCopper full = build_graphic_copper(geom(GraphicShape::Rect, box, 200000, true));
    CHECK(inside(full, {2 * kMm, kMm}));
    CHECK(gap(full, {5 * kMm, kMm}) == Approx(900000));
    CHECK(build_graphic_copper(geom(GraphicShape::Rect, box, 0, true)).parts.size() == 1);

    // Round corners of 0.5 mm: exact arcs in the stroke, points within a fifth of the max error
    // in the filled outline.
    PadCopper round = build_graphic_copper(geom(GraphicShape::Rect, box, 200000, false, 500000));
    // Check the order of the sides and arcs, including the closing piece.
    auto check_stroke = [](const PadCopper& stroke, const std::vector<Vec>& starts) {
        REQUIRE(stroke.parts.size() == starts.size());
        for (std::size_t i = 0; i < starts.size(); ++i) {
            CAPTURE(i);
            const auto& part = stroke.parts[i];
            const Vec end = starts[(i + 1) % starts.size()];
            CHECK(part.a.x == starts[i].x);
            CHECK(part.a.y == starts[i].y);
            CHECK(part.b.x == end.x);
            CHECK(part.b.y == end.y);
            CHECK(part.curved == (starts.size() == 1 || i % 2 == 1));
        }
    };
    check_stroke(round, {{500000, 0}, {3500000, 0}, {4000000, 500000}, {4000000, 1500000},
                         {3500000, 2000000}, {500000, 2000000}, {0, 1500000}, {0, 500000}});
    const double diagonal = 0.5 * std::numbers::sqrt2 - 0.5;  // from the corner to the arc, mm
    CHECK(gap(round, {0, 0}) == Approx(diagonal * kMm - 100000).margin(2));
    PadCopper solid = build_graphic_copper(geom(GraphicShape::Rect, box, 0, true, 500000));
    REQUIRE(solid.parts.size() == 1);
    CHECK(gap(solid, {0, 0}) == Approx(diagonal * kMm).margin(1000));
    CHECK(inside(solid, {2 * kMm, kMm}));
    // A coarser board makes fewer points.
    CHECK(round_rect_outline(box[0], box[1], 500000, 50000).size() < round_rect_outline(box[0], box[1], 500000, 5000).size());
    // The radius is held to half the short side: a stadium, lying or standing, or a circle.
    PadCopper lying = build_graphic_copper(geom(GraphicShape::Rect, box, 200000, false, 9 * kMm));
    check_stroke(lying, {{kMm, 0}, {3 * kMm, 0}, {3 * kMm, 2 * kMm}, {kMm, 2 * kMm}});
    CHECK(gap(lying, {0, 0}) == Approx((std::numbers::sqrt2 - 1) * kMm - 100000).margin(2));
    PadCopper standing = build_graphic_copper(geom(GraphicShape::Rect, {{0, 0}, {2 * kMm, 4 * kMm}}, 200000, false, kMm));
    check_stroke(standing, {{0, 3 * kMm}, {0, kMm}, {2 * kMm, kMm}, {2 * kMm, 3 * kMm}});
    CHECK(gap(standing, {0, 0}) == Approx((std::numbers::sqrt2 - 1) * kMm - 100000).margin(2));
    PadCopper circle = build_graphic_copper(geom(GraphicShape::Rect, {{0, 0}, {2 * kMm, 2 * kMm}}, 200000, false, kMm));
    check_stroke(circle, {{0, kMm}});
    CHECK(gap(circle, {kMm, kMm}) == Approx(900000).margin(2));
    // No width or height: no outline to round.
    CHECK(round_rect_outline({0, 0}, {0, kMm}, 100000, 5000).empty());
    CHECK(round_rect_outline({0, 0}, {kMm, 0}, 100000, 5000).empty());
    // The arc at the upper left closes the rounded rectangle. A vertical
    // oval ends with a straight side and a circle has only one arc.
    auto first = [](Vec end, double radius) {
        const auto points = round_rect_outline({0, 0}, end, radius, 5000);
        REQUIRE_FALSE(points.empty());
        return points.front();
    };
    const auto corner = first({4 * kMm, 2 * kMm}, 500000);
    CHECK((corner.x == 0 && corner.y == 500000));
    const auto horizontal = first({4 * kMm, 2 * kMm}, kMm);
    CHECK((horizontal.x == kMm && horizontal.y == 2 * kMm));
    const auto vertical = first({2 * kMm, 4 * kMm}, kMm);
    CHECK((vertical.x == 0 && vertical.y == kMm));
    const auto round_start = first({2 * kMm, 2 * kMm}, kMm);
    CHECK((round_start.x == 0 && round_start.y == kMm));
    const auto tiny = first({2 * kMm, 2 * kMm}, 100);
    CHECK((tiny.x == 100 && tiny.y == 0));
    const auto square = round_rect_outline(box[1], box[0], 0, 5000);
    REQUIRE(square.size() == 4);
    CHECK(square[0].x == 0);
    CHECK(square[0].y == 0);
    CHECK(square[1].x == 4 * kMm);
    CHECK(square[1].y == 0);
    CHECK(square[2].x == 4 * kMm);
    CHECK(square[2].y == 2 * kMm);
    CHECK(square[3].x == 0);
    CHECK(square[3].y == 2 * kMm);
    // A narrow gap between corners leaves out the sides of no length.
    PadCopper tall = build_graphic_copper(geom(GraphicShape::Rect, {{0, 0}, {2 * kMm, 3 * kMm}}, 200000, true, kMm));
    CHECK(inside(tall, {kMm, 1.5 * kMm}));
}

TEST_CASE("graphic: polygons, and arcs in their outline", "[graphic]") {
    const std::vector<Vec> l{{0, 0}, {4 * kMm, 0}, {4 * kMm, kMm}, {kMm, kMm}, {kMm, 4 * kMm}, {0, 4 * kMm}};
    PadCopper full = build_graphic_copper(geom(GraphicShape::Poly, l, 0, true));
    CHECK(inside(full, {500000, 3 * kMm}));
    CHECK(gap(full, {2 * kMm, 2 * kMm}) == Approx(kMm));
    PadCopper hollow = build_graphic_copper(geom(GraphicShape::Poly, l, 100000));
    CHECK(hollow.parts.size() == l.size());
    CHECK(gap(hollow, {500000, 3 * kMm}) == Approx(450000));
    // The first point again at the end is the same outline; an outline of no points is no copper;
    // two points are a line, filled or not.
    std::vector<Vec> closed = l;
    closed.push_back(l[0]);
    CHECK(build_graphic_copper(geom(GraphicShape::Poly, closed, 100000)).parts.size() == l.size());
    CHECK(build_graphic_copper(geom(GraphicShape::Poly, {}, 100000)).parts.empty());
    CHECK(gap(build_graphic_copper(geom(GraphicShape::Poly, {{0, 0}, {kMm, 0}}, 100000, true)), {500000, kMm}) == Approx(950000));

    // An arc in the outline: the ends kept, the chords within 1 um on either side of it.
    for (bool down : {false, true}) {
        std::vector<Vec> arc;
        append_outline_arc(arc, {-kMm, 0}, {0, down ? kMm : -kMm}, {kMm, 0});
        REQUIRE(arc.size() > 10);
        CHECK(arc.front().x == -kMm);
        CHECK(arc.back().x == kMm);
        for (std::size_t i = 0; i + 1 < arc.size(); ++i) {
            const Vec half = (arc[i] + arc[i + 1]) * 0.5;
            CHECK(std::abs(length(half) - kMm) < 1000);
            CHECK(half.y * (down ? 1 : -1) > 0);
        }
    }
    // An arc flatter than the error is its two ends; a whole circle goes round.
    std::vector<Vec> flat;
    append_outline_arc(flat, {0, 0}, {kMm, 100}, {2 * kMm, 0});
    CHECK(flat.size() == 2);
    std::vector<Vec> ring;
    append_outline_arc(ring, {0, 0}, {2 * kMm, 0}, {0, 0});
    CHECK(ring.size() > 20);
    // A point again is not added.
    append_outline_point(flat, {2 * kMm, 0});
    CHECK(flat.size() == 2);
}

TEST_CASE("graphic: Bezier curves are flattened within the max error", "[graphic]") {
    auto on_curve = [](const std::vector<Vec>& c, double t) {
        const double u = 1 - t;
        return c[0] * (u * u * u) + c[1] * (3 * u * u * t) + c[2] * (3 * u * t * t) + c[3] * (t * t * t);
    };
    const std::vector<std::vector<Vec>> curves{
        {{0, 0}, {0, 2 * kMm}, {4 * kMm, 2 * kMm}, {4 * kMm, 0}},       // an arch
        {{0, 0}, {2 * kMm, 2 * kMm}, {2 * kMm, -2 * kMm}, {4 * kMm, 0}},  // one inflection
        {{0, 0}, {5 * kMm, 2 * kMm}, {-1 * kMm, 2 * kMm}, {4 * kMm, 0}},  // a loop
        {{0, 0}, {4 * kMm, kMm}, {-3 * kMm, 1.2 * kMm}, {kMm, 2 * kMm}},  // almost a loop
        {{0, 0}, {2.5 * kMm, kMm}, {0, kMm}, {2 * kMm, -1.5 * kMm}},    // two inflections
        {{0, 0}, {2 * kMm, -1.5 * kMm}, {3 * kMm, 0.5 * kMm}, {-1 * kMm, -3 * kMm}},
        {{0, 0}, {kMm, 0}, {2 * kMm, 0}, {3 * kMm, 0}},                 // straight
    };
    for (const auto& c : curves) {
        for (double error : {5000.0, 50000.0}) {
            PadCopper copper = build_graphic_copper(geom(GraphicShape::Curve, c, 200000), error);
            REQUIRE_FALSE(copper.parts.empty());
            for (int i = 0; i <= 50; ++i) CHECK(gap(copper, on_curve(c, i / 50.0)) <= -100000 + 2 * error);
        }
        CHECK(flatten_bezier(c[0], c[1], c[2], c[3], 5000).size() >= flatten_bezier(c[0], c[1], c[2], c[3], 50000).size());
    }
    CHECK(flatten_bezier({0, 0}, {kMm, 0}, {2 * kMm, 0}, {3 * kMm, 0}, 5000).size() == 2);
    // All points at one place, and an error of nothing.
    CHECK(flatten_bezier({5, 5}, {5, 5}, {5, 5}, {5, 5}, 5000).size() <= 2);
    CHECK(flatten_bezier({0, 0}, {0, 100000}, {200000, 100000}, {200000, 0}, 0).size() > 20);
}

TEST_CASE("graphic: placing one in a footprint", "[graphic]") {
    GraphicGeom line = geom(GraphicShape::Line, {{kMm, 0}, {2 * kMm, 0}}, 200000);
    place_graphic(line, {10 * kMm, 0}, 90);
    CHECK(line.pts[0].x == 10 * kMm);
    CHECK(line.pts[0].y == -kMm);
    // A rectangle stays one at right angles; else KiCad makes it a polygon.
    GraphicGeom box = geom(GraphicShape::Rect, {{0, 0}, {2 * kMm, kMm}}, 0, true, 200000);
    CHECK(uses_max_error(box));
    place_graphic(box, {0, 0}, 270);
    CHECK(box.shape == GraphicShape::Rect);
    place_graphic(box, {0, 0}, 30);
    CHECK(box.shape == GraphicShape::Poly);
    CHECK(box.pts.size() > 8);
    CHECK_FALSE(uses_max_error(box));
    // A straight arc is a line before it is turned.
    GraphicGeom arc = geom(GraphicShape::Arc, {{0, 0}, {kMm, 0}, {2 * kMm, 0}}, 200000);
    place_graphic(arc, {0, 0}, 33);
    CHECK(arc.shape == GraphicShape::Line);
    // Where KiCad marks it: an arc's centre, else its first point.
    CHECK(graphic_position(geom(GraphicShape::Arc, {{-kMm, 0}, {0, kMm}, {kMm, 0}}, 1)).x == Approx(0).margin(2));
    CHECK(graphic_position(line).y == -kMm);
    CHECK(graphic_position(geom(GraphicShape::Poly, {}, 1)).x == 0);
    // One with square corners, turned: its four corners.
    GraphicGeom square = geom(GraphicShape::Rect, {{0, 0}, {2 * kMm, kMm}}, 0, true);
    place_graphic(square, {0, 0}, 30);
    CHECK(square.shape == GraphicShape::Poly);
    CHECK(square.pts.size() == 4);
}

// ---- reading ----

TEST_CASE("graphic: every kind is read, on the board and in a footprint", "[graphic][board]") {
    Pcb p(false, 1);
    p.raw(gr("line", "(start 0 0) (end 1 0)", 0.2, "A"));
    p.raw(gr("arc", "(start 0 0) (mid 1 1) (end 2 0)", 0.2));
    p.raw(gr("circle", "(center 0 0) (end 1 0)", 0.2, "", "no"));
    p.raw(gr("rect", "(start 2 2) (end 0 1) (radius 0.1)", 0, "", "yes"));
    p.raw(gr("poly", "(pts (xy 0 0) (xy 2 0) (arc (start 2 0) (mid 3 1) (end 2 2)))", 0.1, "", "hatch"));
    p.raw(gr("curve", "(pts (xy 0 0) (xy 0 1) (xy 2 1) (xy 2 0))", 0.2));
    p.raw(gr("line", "(start 0 0) (end 1 0)", 0, "", "", "(layers \"F.Cu\" \"F.Mask\")"));
    p.raw(gr("line", "(start 0 0) (end 1 0)", 0.2, "", "", "(layers \"F.Cu\" \"In1.Cu\" \"B.Cu\")"));
    p.raw(gr("line", "(start 0 0) (end 1 0)", 0.2, "", "", "(layers \"F&B.Cu\")"));
    p.raw(gr("line", "(start 0 0) (end 1 0)", 0.2, "", "", "(layers \"F.Mask\")"));
    p.raw(gr("line", "(start 0 0) (end 1 0)", 0.2, "", "", "(layer \"F.SilkS\")"));
    p.raw(footprint("(fp_line (start 1 0) (end 2 0) (stroke (width 0.2)) (layer \"F.Cu\") (uuid \"l\"))"
                    "(fp_rect (start 1 1) (end 0 0) (stroke (width 0.1)) (fill yes) (layers \"B.Cu\" \"B.Mask\") (uuid \"r\"))"
                    "(fp_curve (pts (xy 0 0) (xy 0 1) (xy 2 1) (xy 2 0)) (stroke (width 0.2)) (layer \"F.Cu\") (uuid \"c\"))"
                    "(fp_line (start 0 0) (end 1 0) (stroke (width 0.2)) (layer \"F.SilkS\"))",
                    "10 10 90"));
    Board b = read_board(p.str());
    REQUIRE(b.graphics.size() == 13);
    CHECK(b.unread_copper == 0);
    CHECK_FALSE(has_note(b, "not checked yet"));
    CHECK(b.nets[static_cast<std::size_t>(b.graphics[0].net)] == "A");
    CHECK(b.graphics[0].kind == "gr_line");
    CHECK(b.graphics[0].uuid == "g");
    CHECK(b.graphics[0].line > 0);
    // KiCad puts a board's rectangle in order; a footprint's is as written.
    CHECK(b.graphics[3].geom.pts[0].x == 0);
    CHECK(b.graphics[3].geom.pts[0].y == kMm);
    CHECK(b.graphics[3].geom.corner_radius == 100000);
    CHECK(b.graphics[4].geom.filled);
    CHECK(b.graphics[4].geom.pts.size() > 10);
    CHECK(b.graphics[6].geom.width == 100000);  // KiCad gives a stroke of no width 0.1 mm
    CHECK(b.graphics[6].layer == 0);
    CHECK(b.graphics[7].layer == 1);  // of several copper layers, the last: the inner ones come after the outer
    CHECK(b.graphics[8].layer == 2);
    CHECK(b.graphics[9].layer == 0);  // A mask opening alone leaves the graphic on F.Cu.
    const CopperGraphic& l = b.graphics[10];
    CHECK(l.footprint == 0);
    CHECK(l.net == 0);
    CHECK(l.geom.pts[0].x == 10 * kMm);
    CHECK(l.geom.pts[0].y == 9 * kMm);
    CHECK(b.graphics[11].layer == 2);

    // The project's max error rebuilds curves and rounded rectangles.
    const std::size_t before = b.graphics[5].copper.parts.size();
    set_max_error(b, 100000);
    CHECK(b.graphics[5].copper.parts.size() < before);
    CHECK(b.graphics[0].copper.parts.size() == 1);
}

TEST_CASE("graphic: legacy arc copper follows the placed ends", "[graphic][board]") {
    for (int angle : {90, -90, 450, -450, 180, -180, 540, -540}) {
        CAPTURE(angle);
        const auto body = "(start 0 0) (end 2 0) (angle " + std::to_string(angle) + ")";
        const Board b = read_board(Pcb(false).raw(gr("arc", body, 0.2)).str());
        REQUIRE(b.graphics.size() == 1);
        const auto& g = b.graphics.front();
        CHECK(inside(g.copper, {0, 2 * kMm}) == (angle > 0));
        CHECK(inside(g.copper, {0, -2 * kMm}) == (angle < 0));
        CHECK(inside(g.copper, {-2 * kMm, 0}) == (std::abs(angle) % 360 == 180));
        CHECK(inside(g.copper, graphic_anchors(g.geom).front()));
    }
    // After a quarter turn, the +450 degree sweep goes from the top to the right.
    const auto fp = footprint("(fp_arc (start 0 0) (end 2 0) (angle 450) (layer F.Cu) (width 0.2))", "5 5 90");
    const Board b = read_board(Pcb(false).raw(fp).str());
    REQUIRE(b.graphics.size() == 1);
    const auto& g = b.graphics.front();
    CHECK(inside(g.copper, {5 * kMm, 3 * kMm}));
    CHECK(inside(g.copper, {7 * kMm, 5 * kMm}));
    CHECK_FALSE(inside(g.copper, {3 * kMm, 5 * kMm}));
    CHECK_FALSE(inside(g.copper, {5 * kMm, 7 * kMm}));
}

TEST_CASE("graphic: copper uses the ordered start of a three-point arc", "[graphic][board]") {
    const std::string body = "(start 2 -0.1) (mid -2 0) (end 2 0.1)";
    Pcb pcb(false);
    pcb.raw(gr("arc", body, 0.2));
    pcb.raw(footprint("(fp_arc " + body + " (layer F.Cu) (width 0.2))", "5 5 90"));
    const Board b = read_board(pcb.str());
    REQUIRE(b.graphics.size() == 2);
    for (const auto& g : b.graphics) {
        REQUIRE(g.geom.arc_reversed);
        REQUIRE(g.copper.parts.size() == 1);
        const auto& part = g.copper.parts.front();
        REQUIRE(part.curved);
        CHECK(part.a.x == g.geom.pts.back().x);
        CHECK(part.a.y == g.geom.pts.back().y);
        CHECK(kicad_ring_sweep(part.geom));
    }
}

TEST_CASE("graphic: only the positive 270 degree sweep uses the disc test", "[graphic]") {
    CoreShape arc, track;
    arc.curved = true;
    arc.r = track.r = 5000;
    track.a = {-40000, 0};
    track.b = {-50000, 0};
    for (bool reversed : {false, true}) {
        CAPTURE(reversed);
        const Vec right{10000, 0}, top{0, 10000};
        arc.a = reversed ? right : top;
        arc.b = reversed ? top : right;
        REQUIRE(make_arc(arc.a, {-10000, 0}, arc.b, arc.arc));
        REQUIRE(arc.arc.sweep == Approx(1.5 * std::numbers::pi));
        REQUIRE(arc.arc.reversed == reversed);
        CHECK(kicad_ring_gap(arc, track, 100000).has_value() == !reversed);
        CHECK(kicad_ring_rtree_misses(track, arc, 100000) == !reversed);
        CHECK(kicad_arc_seg_shorts(arc, track, 100000) == !reversed);
    }
}

TEST_CASE("graphic: arcs before KiCad 6, and what can't be read", "[graphic][board]") {
    // (start centre) (end start of the arc) (angle): a quarter from (1, 0) to (0, 1).
    Board b = read_board(Pcb(false).raw(gr("arc", "(start 0 0) (end 1 0) (angle 90)", 0.2)).str());
    REQUIRE(b.graphics.size() == 1);
    CHECK(b.graphics[0].geom.pts[0].x == kMm);
    CHECK(b.graphics[0].geom.pts[2].x == Approx(0).margin(1));
    CHECK(b.graphics[0].geom.pts[2].y == Approx(kMm).margin(1));
    CHECK(gap(b.graphics[0].copper, {0.8 * kMm, 0.8 * kMm}) == Approx((0.8 * std::numbers::sqrt2 - 1) * kMm - 100000).margin(3));
    // Large finite angles normalize modulo 360 in O(1), matching KiCad's SetArcAngleAndEnd.
    const Board b900 = read_board(Pcb(false).raw(gr("arc", "(start 0 0) (end 1 0) (angle 900)", 0.2)).str());
    REQUIRE(b900.graphics.size() == 1);
    CHECK(b900.graphics[0].geom.pts[0].x == kMm);
    CHECK(b900.graphics[0].geom.pts[2].x == Approx(-kMm).margin(1));
    CHECK(b900.graphics[0].geom.pts[2].y == Approx(0).margin(1));
    const Board bbig = read_board(Pcb(false).raw(gr("arc", "(start 0 0) (end 1 0) (angle 1e300)", 0.2)).str());
    REQUIRE(bbig.graphics.size() == 1);
    for (const char* bad : {"(start 0 0) (end 1 0) (angle inf)", "(start 0 0) (end 1 0) (angle nan)",
                            "(start 0 0) (end 1 0)", "(mid 0 0) (end 1 0)"})
        CHECK_THROWS_AS(read_board(Pcb(false).raw(gr("arc", bad, 0.2)).str()), ParseError);
    CHECK_THROWS_AS(read_board(Pcb(false).raw(gr("curve", "(pts (xy 0 0) (xy 1 0) (xy 1 1))", 0.2)).str()), ParseError);
    CHECK_THROWS_AS(read_board(Pcb(false).raw(gr("poly", "", 0.2)).str()), ParseError);

    // Copper that is still not read: barcodes, tables, dimensions and text boxes.
    Pcb p(false);
    p.raw("(barcode (at 0 0) (layer \"F.Cu\") (uuid \"b\"))").raw("(table (column_count 1) (layer \"F.Cu\") (uuid \"t\"))");
    p.raw(footprint("(fp_text_box \"x\" (start 0 0) (end 1 1) (layer \"F.Cu\")) (barcode (at 0 0) (layer \"B.Cu\")) (dimension (layer \"F.Cu\"))"
                    "(dimension (layer \"F.SilkS\"))"));
    Board u = read_board(p.str());
    CHECK(u.graphics.empty());
    CHECK(u.unread_copper == 5);
    CHECK(has_note(u, "barcodes on copper layers not checked yet"));
    CHECK(has_note(u, "text on copper layers not checked yet"));
}

// ---- checking ----

TEST_CASE("graphic: clearance and shorts of a board graphic", "[graphic][drc]") {
    Pcb p(false);
    p.raw(gr("line", "(start 0 0) (end 4 0)", 0.2, "A"));
    p.segment(0, 0.3, 4, 0.3, 0.2, "F.Cu", "B");   // 0.1 off
    p.segment(0, 0.3, 4, 0.3, 0.2, "B.Cu", "B");   // another layer
    p.segment(0, -0.3, 4, -0.3, 0.2, "F.Cu", "A");  // its own net
    p.segment(5, 0, 6, 0, 0.2, "F.Cu", "B");       // far
    DrcResult r = check(p.str());
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].type == "clearance");
    CHECK(r.violations[0].actual == Approx(100000));
    CHECK(r.violations[0].items[1].kind == ItemKind::Graphic);
    CHECK(kind_name(ItemKind::Graphic) == std::string("graphic"));

    // Touching: a short. "No net" is a net of its own, but two items without one don't conflict.
    for (auto [mine, other, shorts] : {std::tuple{"A", "B", 1u}, {"", "B", 1u}, {"A", "", 1u}, {"", "", 0u}}) {
        INFO(mine << " " << other);
        Pcb q(false);
        q.raw(gr("rect", "(start 0 0) (end 2 2)", 0, mine, "yes")).segment(1, 1, 5, 1, 0.2, "F.Cu", other);
        CHECK(count(check(q.str()), "shorting_items") == shorts);
    }
    // Two graphics of the board.
    Pcb two(false);
    two.raw(gr("line", "(start 0 0) (end 4 0)", 0.2, "A")).raw(gr("circle", "(center 2 1) (end 2 0.3)", 0.2, "B", "no"));
    CHECK(count(check(two.str()), "clearance") == 0);  // 0.2 mm from the ring's centre line
    two.raw(gr("circle", "(center 2 -1) (end 2 -0.25)", 0.2, "B", "no"));
    CHECK(count(check(two.str()), "clearance") == 1);
}

TEST_CASE("graphic: two curved graphics use their own IDs without pads", "[graphic][drc]") {
    // The nearest point calculation takes the two arcs in ID order.
    const std::string first = R"((gr_arc (start 0 0) (mid 1 1) (end 2 0) (width 0.2) (layer F.Cu)
                                (net "A") (uuid "00000000-0000-0000-0000-000000000002")))";
    const std::string second = R"((gr_arc (start 0 0) (mid 1 -1) (end 2 0) (width 0.2) (layer F.Cu)
                                 (net "B") (uuid "00000000-0000-0000-0000-000000000001")))";
    for (const auto& pair : {first + second, second + first}) {
        Pcb p(false);
        p.raw(pair);
        CHECK(count(check(p.str()), "shorting_items") == 1);
    }
}

TEST_CASE("graphic: one of a footprint has no net", "[graphic][drc]") {
    const std::string pads = "(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net \"A\") (uuid \"p1\"))"
                             "(pad \"2\" smd rect (at 5 0) (size 1 1) (layers \"F.Cu\") (uuid \"p2\"))";
    auto line = [](double x0, double x1, const std::string& uuid = "10000000-0000-0000-0000-000000000000") {
        return "(fp_line (start " + std::to_string(x0) + " 0) (end " + std::to_string(x1) + " 0) (stroke (width 0.2)) (layer \"F.Cu\") (uuid \"" + uuid + "\"))";
    };
    // 0.1 mm from its own footprint's pad 1, and from pad 2, which has no net but is connected.
    DrcResult r = check(Pcb(false).raw(footprint(pads + line(0.7, 4.3))).str());
    CHECK(count(r, "clearance") == 2);
    // Its own footprint's graphics, and another footprint's: no nets to conflict.
    CHECK(check(Pcb(false).raw(footprint(line(0, 1) + line(0.5, 2))).raw(footprint(line(0, 1))).str()).violations.empty());
    // A short with a track is one only when the track's uuid is the larger (KiCad's order).
    for (auto [uuid, type] : {std::pair{"f0000000-0000-0000-0000-000000000000", "shorting_items"},
                              {"00000000-0000-0000-0000-000000000001", "clearance"},
                              {"5A000000", "clearance"}}) {  // a time stamp fills the last bytes only
        INFO(uuid);
        Pcb p(false);
        p.raw(footprint(line(0, 2))).segment(1, 0, 4, 0, 0.2, "F.Cu", "A", uuid);
        DrcResult s = check(p.str());
        REQUIRE(s.violations.size() == 1);
        CHECK(s.violations[0].type == type);
        CHECK(s.violations[0].actual == 0);
    }
}

TEST_CASE("graphic: a net tie's graphic", "[graphic][drc]") {
    auto board = [](const std::string& groups, const std::string& extra, const std::string& bar_layer = "F.Cu") {
        Pcb p(false);
        p.raw(footprint((groups.empty() ? "" : "(net_tie_pad_groups " + groups + ") ") +
                        "(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net \"A\"))"
                        "(pad \"2\" smd rect (at 5 0) (size 1 1) (layers \"F.Cu\") (net \"B\"))"
                        "(fp_poly (pts (xy 0 -0.2) (xy 5 -0.2) (xy 5 0.2) (xy 0 0.2)) (stroke (width 0)) (fill yes) (layer \"" + bar_layer + "\") (uuid \"bar\"))"));
        p.raw(extra);
        return p.str();
    };
    CHECK(check(board("", "")).violations.size() == 2);          // no tie: it meets both pads
    CHECK(check(board("\"1, 2\"", "")).violations.empty());
    // A pad alone in its group may be met, but the bar joins it to pad 2, which is in no group:
    // the bar against pad 2, and the check of the groups (the bar and pad 1), as KiCad gives them
    // for T1 of tests/kicad/copper_graphics.
    CHECK(check(board("\"1\"", "")).violations.size() == 2);
    const std::string a = "(segment (start 1 0) (end 1 3) (width 0.2) (layer \"F.Cu\") (net \"A\") (uuid \"t\"))";
    const std::string c = "(segment (start 2 0.4) (end 3 0.4) (width 0.2) (layer \"F.Cu\") (net \"C\") (uuid \"t\"))";
    CHECK(check(board("\"1, 2\"", a)).violations.empty());       // a track of a tied net on the bar
    CHECK(count(check(board("\"1, 2\"", c)), "clearance") == 1);
    // A pour of a tied net, and one of another.
    auto pour = [](const std::string& net) {
        return "(zone (net_name \"" + net + "\") (net \"" + net + "\") (layer \"F.Cu\") (uuid \"z\") (connect_pads (clearance 0)) (fill yes)"
               " (polygon (pts (xy 2 0) (xy 3 0) (xy 3 2) (xy 2 2))) (filled_polygon (layer \"F.Cu\") (pts (xy 2 0) (xy 3 0) (xy 3 2) (xy 2 2))))";
    };
    CHECK(check(board("\"1, 2\"", pour("B"))).violations.empty());
    CHECK(count(check(board("\"1, 2\"", pour("C"))), "clearance") == 1);
    // In a net-tie footprint, the pad of the pour's net need not be in a group (pad 2 is not): the
    // findings are the two of the bar and the pads. Without a net tie the pour is one more.
    const DrcResult one = check(board("\"1,3\"", pour("B")));
    REQUIRE(one.violations.size() == 3);
    CHECK(count(one, vt::kFootprint) == 1);  // group names an absent pad 3
    CHECK(count(one, vt::kShorting) == 1);
    CHECK(count(one, vt::kClearance) == 1);
    for (const Violation& v : one.violations)
        for (const ItemRef& i : v.items) CHECK(i.kind != ItemKind::Zone);
    CHECK(check(board("", pour("B"))).violations.size() == 3);
}

TEST_CASE("graphic: a net-tie footprint's graphics may join only pads of one group", "[graphic][drc]") {
    auto line = [](const std::string& from, const std::string& to, const std::string& id, const std::string& layer = "F.Cu") {
        return "(fp_line (start " + from + ") (end " + to + ") (stroke (width 0.3)) (layer \"" + layer + "\") (uuid \"" + id + "\"))";
    };
    auto pad = [](const std::string& num, const std::string& at) {
        return "(pad \"" + num + "\" smd rect (at " + at + ") (size 0.6 0.6) (layers \"F.Cu\") (net \"A\") (uuid \"p" + num + "\"))";
    };
    // The findings of this check alone: with a clearance of 0 the pairs give none.
    Rules r = quiet_rules();
    r.clearance = 0;
    // Library clients can assign groups to a footprint after reading it. That
    // path has effective copper but no original net-tie strokes for the union.
    auto assigned = [](const std::string& text, const Rules& rules) {
        const Board source = read_board(text);
        std::string plain = text;
        for (auto i = plain.find("(net_tie_pad_groups"); i != std::string::npos; i = plain.find("(net_tie_pad_groups"))
            plain.erase(i, plain.find(')', i) - i + 1);
        Board b = read_board(plain);
        b.footprints.at(0).net_tie_groups = source.footprints.at(0).net_tie_groups;
        DrcOptions options;
        options.threads = 1;
        options.propagate_nets = false;
        return run_drc(b, rules, options);
    };
    auto run = [&](const std::string& body) { return assigned(Pcb(false).raw(footprint(body)).str(), r); };
    const std::string two = pad("1", "-1 0") + pad("2", "1 0"), bar = line("-1 0", "1 0", "bar");

    DrcResult one = run("(net_tie_pad_groups \"1\")" + two + bar);
    REQUIRE(one.violations.size() == 1);
    CHECK(one.violations[0].type == "shorting_items");
    CHECK(one.violations[0].items[0].kind == ItemKind::Pad);
    CHECK(one.violations[0].items[1].kind == ItemKind::Graphic);
    const Board b = read_board(Pcb(false).raw(footprint("(net_tie_pad_groups \"1\")" + two + bar)).str());
    CHECK(describe(b, one.violations[0]).find("joins pads that are not in one net-tie group") != std::string::npos);

    CHECK(run("(net_tie_pad_groups \"1, 2\")" + two + bar).violations.empty());
    CHECK(run(two + bar).violations.empty());                                       // not a net tie
    CHECK(run("(net_tie_pad_groups \"1\" \"2\")" + two + bar).violations.size() == 1);
    CHECK(run("(net_tie_pad_groups \"1\")" + two + line("-1 0", "0 0", "l1")).violations.empty());
    // Two graphics that meet; the first in the file is named.
    DrcResult chain = run("(net_tie_pad_groups \"1\")" + two + line("0 0", "1 0", "l1") + line("-1 0", "0 0", "l2"));
    REQUIRE(chain.violations.size() == 1);
    CHECK(chain.violations[0].items[1].index == 0);
    // KiCad gives each of these, also for one pair of items (copper_graphics T8 and T10): pad 1
    // joined to pad 2 and to pad 3 by one line.
    const std::string trio = two + pad("3", "0 0") + bar;
    const DrcResult twice = run("(net_tie_pad_groups \"1\" \"2\" \"3\")" + trio);
    REQUIRE(twice.violations.size() == 2);
    for (const Violation& v : twice.violations) {
        CHECK(v.items[0].index == 0);
        CHECK(v.items[1].kind == ItemKind::Graphic);
    }
    // The pair's own short stays next to them: the line has no net, pad 1 has one, and the uuid
    // of the line is the lower one.
    const std::string low = two + line("-1 0", "1 0", "0");
    const DrcResult own = assigned(Pcb(false).raw(footprint("(net_tie_pad_groups \"9\")" + low)).str(), quiet_rules());
    const auto of_pad_1 = [&](bool tie) {
        return std::count_if(own.violations.begin(), own.violations.end(), [&](const Violation& v) {
            return v.type == "shorting_items" && v.items[0].kind == ItemKind::Pad && v.items[0].index == 0 && v.rule_label.empty() != tie;
        });
    };
    CHECK(of_pad_1(false) == 1);
    CHECK(of_pad_1(true) == 1);
    const auto file = check(Pcb(false).raw(footprint("(net_tie_pad_groups \"9\")" + low)).str(), quiet_rules());
    CHECK(count(file, vt::kFootprint) == 1);
    CHECK(count(file, vt::kShorting) == count(own, vt::kShorting));
    // The tangent end caps at the midpoint leave no graphic at the
    // nearest boundary of KiCad's combined outline.
    for (const auto& ends : {line("-1 0", "-0.15 0", "l1") + line("0.15 0", "1 0", "l2"),
                             line("-0.15 0", "-1 0", "l1") + line("1 0", "0.15 0", "l2")}) {
        const auto tangent = run("(net_tie_pad_groups \"1\")" + two + ends);
        REQUIRE(tangent.violations.size() == 1);
        CHECK(tangent.violations[0].items[1].kind == ItemKind::Pad);
        CHECK(tangent.violations[0].items[1].index == 1);
    }
    const auto overlap = run("(net_tie_pad_groups \"1\")" + two + line("-1 0", "-0.1 0", "l1") + line("0.1 0", "1 0", "l2"));
    REQUIRE(overlap.violations.size() == 1);
    CHECK(overlap.violations[0].items[1].kind == ItemKind::Pad);
    const auto ends = line("-1 0", "-0.15 0", "l1") + line("0.15 0", "1 0", "l2");
    // At 30 degrees the rounded ends of the 0.3 mm strokes are apart.
    // The 0.4 mm strokes in copper_graphics T12 still meet.
    CHECK(assigned(Pcb(false).raw(footprint("(net_tie_pad_groups \"1\")" + two + ends, "0 0 30")).str(), r).violations.empty());
    for (const char* angle : {"0 0 45", "2000 0 90"}) {
        const auto turned = assigned(Pcb(false).raw(footprint("(net_tie_pad_groups \"1\")" + two + ends, angle)).str(), r);
        REQUIRE(turned.violations.size() == 1);
        CHECK(turned.violations[0].items[1].kind == ItemKind::Pad);
    }
    const auto shifted = run("(net_tie_pad_groups \"1\")" + pad("1", "-1 0") + pad("2", "1.02 0") + ends);
    REQUIRE(shifted.violations.size() == 1);
    CHECK(shifted.violations[0].items[1].kind == ItemKind::Pad);
    const auto degenerate = run("(net_tie_pad_groups \"1\")" + two + bar + line("0 0", "0 0", "dot"));
    CHECK(degenerate.net_ties_unchecked == 1);
    const auto wide = geom(GraphicShape::Line, {{0, 0}, {100, 0}}, 100000000);
    CHECK(line_outline(wide, 1).empty());
    CHECK(line_outline({}, 1).empty());
    // The corrected 0.4 mm end caps share copper although the
    // distance between their centres exceeds the sum of their radii.
    const auto left = geom(GraphicShape::Line, {{-1000000, 0}, {-200000, 0}}, 400000);
    for (double x : {198000., 200000., 210000.}) {
        const auto right = geom(GraphicShape::Line, {{x, 65000}, {1000000, 65000}}, 400000);
        CHECK(convex_outlines_meet(line_outline(left, 5000), line_outline(right, 5000)) == (x < 210000));
        CHECK(convex_outlines_meet(line_outline(right, 5000), line_outline(left, 5000)) == (x < 210000));
    }
    const auto upper = geom(GraphicShape::Line, {{0, -1000000}, {0, -200000}}, 400000);
    const auto lower = geom(GraphicShape::Line, {{0, 1000000}, {0, 200000}}, 400000);
    const auto vertical = union_witnesses(upper, lower, {}, line_outline(upper, 5000), line_outline(lower, 5000));
    REQUIRE(vertical.size() == 1);
    CHECK(vertical.front().x == -39782);
    CHECK(union_witnesses(upper, lower, {2e9, 0}, line_outline(upper, 5000), line_outline(lower, 5000)).empty());
    const auto split = run("(net_tie_pad_groups \"1\")" + two + ends + line("0 0.19", "0 0.17", "plus", "B.Cu")
                           + line("0 -0.19", "0 -0.17", "minus", "B.Cu"));
    REQUIRE(split.violations.size() == 1);
    CHECK(split.violations[0].items[1].kind == ItemKind::Graphic);
    CHECK(split.violations[0].items[1].index == 3);
    const auto bend = run("(net_tie_pad_groups \"1\")" + two + line("0 1", "1 0", "right") + line("-1 0", "0 1", "left"));
    REQUIRE(bend.violations.size() == 1);
    CHECK(bend.violations[0].items[1].index == 1);
    CHECK(bend.net_ties_unchecked == 0);
    // A stroke inside the first line leaves the exposed boundary unchanged.
    for (auto enclosed : {line("-0.8 0", "-0.6 0", "inside"), line("-1 0", "-0.15 0", "same")}) {
        const auto nested = run("(net_tie_pad_groups \"1\")" + two + ends + enclosed);
        REQUIRE(nested.violations.size() == 1);
        CHECK(nested.violations[0].items[1].kind == ItemKind::Pad);
        CHECK(nested.net_ties_unchecked == 0);
    }
    const auto three = run("(net_tie_pad_groups \"1\")" + two + ends + line("0 0", "0 1", "third"));
    CHECK(three.net_ties_unchecked == 1);
    // T20 and T21. The pad group check still runs with clearance disabled.
    Rules ignored = r;
    ignored.severities["clearance"] = "ignore";
    const std::string offset_lines = R"((net_tie_pad_groups "1")
        (fp_line (start -1 0) (end -0.2 0) (stroke (width 0.4)) (layer F.Cu) (uuid a))
        (fp_line (start 0.198 0.065) (end 1 0.065) (stroke (width 0.4)) (layer F.Cu) (uuid b)))";
    auto small = [&](const std::string& x) {
        const auto dot = "(pad \"2\" smd circle (at " + x + " 0.102) (size 0.02 0.02) (layers F.Cu) (net \"A\") (uuid dot))";
        return assigned(Pcb(false).raw(footprint(offset_lines + pad("1", "-1 0") + dot)).str(), ignored);
    };
    const auto near = small("1.209");
    REQUIRE(near.violations.size() == 1);
    CHECK(near.violations[0].type == vt::kShorting);
    CHECK(near.violations[0].items[1].kind == ItemKind::Pad);
    CHECK(near.net_ties_unchecked == 0);
    CHECK(small("1.212").violations.empty());
    // Check an isolated footprint zone on its saved fill. The first
    // vertex and the winding of the fill do not change the boundary.
    const std::string ring = "(xy -1 -0.2) (xy 1 -0.2) (xy 1 0.2) (xy -1 0.2)";
    auto zone = [&](const std::string& fill, const std::string& extra = "(filled_areas_thickness no)") {
        return "(zone (layer F.Cu) (uuid z) (fill yes) " + extra + " (polygon (pts " + ring +
               ")) (filled_polygon (layer F.Cu) (pts " + fill + ")))";
    };
    const std::string tie = "(net_tie_pad_groups \"1\")" + two;
    for (const auto& fill : {ring, std::string("(xy 1 0.2) (xy 1 -0.2) (xy -1 -0.2) (xy -1 0.2)")}) {
        const auto markers = run(tie + zone(fill) + line("0 -0.5", "0 -0.2", "minus", "B.Cu")
                                 + line("0 0.2", "0 0.5", "plus", "B.Cu"));
        REQUIRE(markers.violations.size() == 1);
        CHECK(markers.violations[0].items[1].kind == ItemKind::Graphic);
        CHECK(markers.violations[0].items[1].index == 1);
        CHECK(markers.net_ties_unchecked == 0);
        const auto result = run(tie + zone(fill));
        CHECK(result.net_ties_unchecked == 0);
        REQUIRE(result.violations.size() == 1);
        CHECK(result.violations[0].type == "shorting_items");
        CHECK(result.violations[0].items[0].kind == ItemKind::Pad);
        CHECK(result.violations[0].items[1].kind == ItemKind::Zone);
    }
    CHECK(run("(net_tie_pad_groups \"1,2\")" + two + zone(ring)).violations.empty());
    CHECK(run(tie + zone(ring, "(keepout (tracks not_allowed))")).violations.empty());
    // The nearest point is also tested against the back layer.
    const auto crossing = run(tie + zone(ring) + line("0 -0.5", "0 0.5", "back", "B.Cu"));
    REQUIRE(crossing.violations.size() == 1);
    CHECK(crossing.violations[0].items[1].kind == ItemKind::Graphic);
    const auto away = run(tie + zone(ring) + line("0 2", "0 3", "back", "B.Cu"));
    REQUIRE(away.violations.size() == 1);
    CHECK(away.violations[0].items[1].kind == ItemKind::Zone);
    const auto legacy = run(tie + zone(ring, ""));
    CHECK(legacy.net_ties_unchecked == 1);
    CHECK(count(legacy, "shorting_items") == 1);
    CHECK(run(tie + zone(ring, "(filled_areas_thickness yes)")).net_ties_unchecked == 1);
    CHECK(run(tie + zone(ring) + bar).net_ties_unchecked == 1);
    CHECK(run(tie + zone(ring) + zone(ring)).net_ties_unchecked == 1);
    CHECK(run(tie + zone("(xy -1 0) (xy 1 0) (xy 1 0.2)")).net_ties_unchecked == 1);
    CHECK(run(tie + zone("(xy -1 0) (xy 1 0) (xy 1 0.2) (xy -1 0.2)")).net_ties_unchecked == 1);
    CHECK(run(tie + zone("(xy -1 -0.2) (xy 1 0) (xy 1 0.2) (xy -1 0.2)")).net_ties_unchecked == 1);
    CHECK(run(tie + zone("(xy -1 -0.2) (xy 1 0) (xy 1 0.2) (xy 1 0)")).net_ties_unchecked == 1);
    // When equal distances can name different items and the order of
    // edges is unknown, the checker must not declare the group complete.
    const auto back = line("0 0.2", "0 0.5", "marker", "B.Cu");
    const std::string trapezoid = "(xy -1 -0.2) (xy 1 -0.2) (xy 1.1 0.2) (xy -1 0.2)";
    auto sloped = zone(trapezoid);
    sloped.replace(sloped.find(ring), ring.size(), trapezoid);
    CHECK(run(tie + sloped + back).net_ties_unchecked == 1);
    CHECK(run(tie + sloped).net_ties_unchecked == 0);
    auto staggered = line("-1 0", "-0.12 0", "left") + line("0.10 0", "1 0", "right");
    staggered.replace(staggered.find("width 0.3"), 9, "width 0.28");
    CHECK(run(tie + staggered + back).net_ties_unchecked == 1);
    // A line can also touch a ring, lie inside it or stay outside.
    const std::string circle = "(fp_circle (center 0 0) (end 2 0) (stroke (width 0.2)) (fill no) (layer F.Cu) (uuid c))";
    for (const auto& extra : {bar, line("1 0", "2 0", "tip"), line("3 0", "4 0", "far")}) {
        const auto mixed = run(tie + circle + extra);
        CHECK(mixed.net_ties_unchecked == 1);
        CHECK(count(mixed, "shorting_items") == 1);
    }
    // A complex outline cannot violate the group rule if all pads
    // belong to the same declared group. A missing group is different.
    const auto jumper = run("(net_tie_pad_groups \"1,2\")" + two + circle + bar);
    CHECK(jumper.net_ties_unchecked == 0);
    CHECK(jumper.violations.empty());
    CHECK(run("(net_tie_pad_groups \"7\")" + two + circle + bar).net_ties_unchecked == 1);
    CHECK(run("(net_tie_pad_groups \"1,2\")" + two + pad("3", "3 0") + circle + bar).net_ties_unchecked == 1);
    // A library caller can supply the groups without a declaration.
    auto memory = read_board(Pcb(false).raw(footprint(two + ends)).str());
    memory.footprints.at(0).net_tie_groups = {{"1"}, {"2"}};
    CHECK(count(run_drc(memory, r), vt::kShorting) == 1);
    memory.footprints.at(0).net_tie_groups.clear();
    CHECK(run_drc(memory, r).violations.empty());
    auto parsed = read_board(Pcb(false).raw(footprint(R"((net_tie_pad_groups "1" "2" ","))" + two + ends)).str());
    auto& fp = parsed.footprints.at(0);
    CHECK(count(run_drc(parsed, r), vt::kShorting) == 1);
    CHECK(fp.net_tie_group("") == -1);
    fp.net_tie_groups.clear();
    CHECK_FALSE(fp.is_net_tie());
    CHECK(run_drc(parsed, r).violations.empty());
    fp.net_tie_groups = {{}};
    CHECK_FALSE(fp.is_net_tie());
    fp.net_tie_groups = {{"1", "2"}};
    CHECK(run_drc(parsed, r).violations.empty());
    // IsNetTie uses the original string. A comma or whitespace
    // activates the group check without assigning a pad.
    CHECK(run("(net_tie_pad_groups \"\")" + two + ends).violations.empty());
    for (const char* text : {"(net_tie_pad_groups \"  \")", "(net_tie_pad_groups \",\")",
                             R"((net_tie_pad_groups "1,2" "\x32"))", R"((net_tie_pad_groups "1,2" "\062"))",
                             "(net_tie_pad_groups \"1,2\") (net_tie_pad_groups \"2\")"}) {
        const auto separate = run(text + two + ends);
        REQUIRE(separate.violations.size() == 1);
        CHECK(separate.violations.front().items[1].kind == ItemKind::Pad);
        CHECK(separate.net_ties_unchecked == 0);
    }
    CHECK(run("(net_tie_pad_groups \"1\") (net_tie_pad_groups \"1,2\")" + two + ends).violations.empty());
    const std::string protrudes = "(fp_circle (center -0.7 0.14) (end -0.65 0.14) (stroke (width 0.02)) (fill yes) (layer F.Cu) (uuid c))";
    const auto partial = run("(net_tie_pad_groups \"1,2\") (net_tie_pad_groups \"2\")" + two + ends + protrudes);
    REQUIRE(partial.violations.size() == 1);
    CHECK(partial.violations.front().items[1].kind == ItemKind::Pad);
    CHECK(partial.net_ties_unchecked == 1);
    // A circle or stroked rectangle completely inside the line
    // does not change which items the short names.
    for (const auto* inside_line : {
            "(fp_circle (center -0.7 0) (end -0.65 0) (stroke (width 0.02)) (fill yes) (layer F.Cu) (uuid c))",
            "(fp_rect (start -0.8 -0.05) (end -0.6 0.05) (stroke (width 0.02)) (fill yes) (layer F.Cu) (uuid r))"}) {
        const auto nested = run(tie + inside_line + ends);
        REQUIRE(nested.violations.size() == 1);
        CHECK(nested.violations.front().items[1].kind == ItemKind::Pad);
        CHECK(nested.net_ties_unchecked == 0);
    }
    const auto rectangle = [&](const std::string& x) {
        const auto rect = "(fp_rect (start " + x + " 0.035) (end 1.05 0.095) (stroke (width 0)) (fill yes) (layer F.Cu) (uuid r))";
        const auto body = offset_lines.substr(0, offset_lines.rfind("(fp_line")) + rect + pad("1", "-1 0") + pad("2", "1 0.065");
        return assigned(Pcb(false).raw(footprint(body)).str(), ignored);
    };
    const auto contact = rectangle("-0.001");
    REQUIRE(contact.violations.size() == 1);
    CHECK(contact.violations.front().items[1].kind == ItemKind::Pad);
    CHECK(contact.net_ties_unchecked == 0);
    CHECK(rectangle("0.010").violations.empty());
    CHECK(rectangle("1.05").net_ties_unchecked == 1);
    // Inside an arc's curve KiCad names the two pads.
    DrcResult arc = run("(net_tie_pad_groups \"1\")" + two +
                        "(fp_arc (start -1 0) (mid 0 1) (end 1 0) (stroke (width 0.3)) (layer \"F.Cu\") (uuid \"a\"))");
    REQUIRE(arc.violations.size() == 1);
    CHECK(arc.violations[0].items[1].kind == ItemKind::Pad);
    // A pad inside a closed graphic is in its outline, touching it or not.
    for (const char* closed : {"(fp_circle (center 0 0) (end 2 0) (stroke (width 0.2)) (fill no) ", "(fp_rect (start -2 -2) (end 2 2) (stroke (width 0.2)) (fill no) ",
                               "(fp_poly (pts (xy -2 -2) (xy 2 -2) (xy 2 2) (xy -2 2)) (stroke (width 0.2)) (fill no) "}) {
        INFO(closed);
        const DrcResult in = run("(net_tie_pad_groups \"1\")" + two + closed + "(layer \"F.Cu\") (uuid \"c\"))");
        CHECK(in.violations.size() == 1);
        CHECK(in.net_ties_unchecked == 0);
    }
    // Inside several graphics together: not decided, and said so.
    const std::string box = line("-2 -2", "2 -2", "l1") + line("2 -2", "2 2", "l2") + line("2 2", "-2 2", "l3") + line("-2 2", "-2 -2", "l4");
    const DrcResult loop = run("(net_tie_pad_groups \"1\")" + two + box);
    CHECK(loop.violations.empty());
    CHECK(loop.net_ties_unchecked == 1);
    // For a file the original strokes are available. Simplify keeps the
    // outer contour, so both interior pads take part in the check.
    const auto parsed_loop = check(Pcb(false).raw(footprint(tie + box)).str(), r);
    REQUIRE(parsed_loop.violations.size() == 1);
    CHECK(parsed_loop.violations[0].type == vt::kShorting);
    CHECK(parsed_loop.net_ties_unchecked == 0);
    // KiCad looks on the front, the first inner and the back layer only.
    CHECK(run("(net_tie_pad_groups \"1\")" + two + line("-1 0", "1 0", "l1", "B.Cu")).violations.size() == 1);
    // A plated pad that has lost its copper on the back is its hole there.
    auto plated = [&](const std::string& y) {
        return run("(net_tie_pad_groups \"1\") (pad \"1\" thru_hole circle (at 0 0) (size 2 2) (drill 0.6) (layers \"*.Cu\") (remove_unused_layers yes)"
                   " (keep_end_layers no) (net \"A\"))" + pad("2", "3 0") + line("0 " + y, "3 0", "l1", "B.Cu"));
    };
    CHECK(plated("0").violations.size() == 1);
    CHECK(plated("0.8").violations.empty());  // in the ring of the pad, 0.8 mm from the centre
}

TEST_CASE("graphic: the finding of a pair is the same whatever the order of its parts", "[graphic][drc]") {
    // A filled rectangle with a stroke over the corner of a pad: the fill (gap 0) and the stroke
    // (gap -0.05 mm) meet it at one point.
    std::string text;
    for (int i = 0; i < 400; ++i)
        text += footprint("(pad \"1\" smd rect (at 1 0) (size 0.6 0.6) (layers \"F.Cu\") (net \"A\") (uuid \"p" + std::to_string(i) +
                              "\")) (fp_rect (start -1 -0.2) (end 1 0.2) (stroke (width 0.1)) (fill yes) (layer \"F.Cu\") (uuid \"g" +
                              std::to_string(i) + "\"))",
                          std::to_string(5 * (i % 20)) + " " + std::to_string(5 * (i / 20)));
    const Board b = read_board(Pcb(false).raw(text).str());
    std::vector<double> first;
    for (int run = 0; run < 12; ++run) {
        DrcOptions o;
        o.threads = 1 + run % 8;
        std::vector<double> gaps;
        for (const Violation& v : run_drc(b, quiet_rules(), o).violations) gaps.push_back(v.gap);
        REQUIRE(gaps.size() == 400);
        if (run == 0) first = gaps;
        CHECK(gaps == first);
    }
}

TEST_CASE("graphic: KiCad checks the arcs of a filled round rectangle against an edge", "[graphic][drc]") {
    auto hits = [](const std::string& box, const std::string& fill = "hatch") {
        Pcb board(false);
        board.edge_rect(0, 0, 80, 60).raw(gr("rect", box + " (radius 0.349183)", 0, "A", fill));
        return count(check(board.str()), "copper_edge_clearance");
    };
    // Seed 104063546. The same 1 nm overlap gives a different answer after
    // translation because KiCad rounds the centre of each corner arc.
    CHECK(hits("(start 20.670648 -0.000001) (end 22.067382 1.947259)") == 0);
    CHECK(hits("(start 11 -0.000001) (end 12.396734 1.947259)", "yes") == 1);
    CHECK(hits("(start 20.670648 -0.000005) (end 22.067382 1.947255)") == 1);
    CHECK(hits("(start 20.670648 0) (end 22.067382 1.947260)") == 1);
    CHECK(hits("(start -1 -1) (end 1 1)") == 1);
    CHECK(hits("(start 20 -1) (end 22 1)") == 1);

    // Seed 104072257: KiCad's edge R-tree uses EDA_SHAPE::getBoundingBox() (y_min = 1 nm), so
    // a 0 nm edge clearance does not query the rounded rectangle even though CalcArcCenter shifts
    // its 180-degree side arc past y = 0. A positive clearance or 1 nm shift queries and hits it.
    auto edge_case = [](double y0, double y1, double ec_nm) {
        Pcb board(false);
        board.edge_rect(0, 0, 80, 60).raw(
            gr("rect",
               "(start 23.77531 " + std::to_string(y0) + ") (end 24.9694 " + std::to_string(y1) + ") (radius 0.520763)",
               0.1, "D_P", "no"));
        Rules r = quiet_rules();
        r.edge_clearance = ec_nm;
        return check(board.str(), r);
    };
    const DrcResult at_zero = edge_case(0.050001, 1.091527, 0);
    CHECK(count(at_zero, "copper_edge_clearance") == 0);
    CHECK(at_zero.bores_unreported == 0);
    CHECK(count(edge_case(0.050001, 1.091527, 2), "copper_edge_clearance") == 1);
    CHECK(count(edge_case(0.050000, 1.091526, 0), "copper_edge_clearance") == 1);

    // Seed 104072316: KiCad's connectivity R-tree also uses EDA_SHAPE::getBoundingBox()
    // (x_max = 66.145342 < 66.145343), so the rounded rectangle and segment do not merge nets
    // and clearance reports KiCad's last-candidate actual (~0.0348 mm).
    Pcb conn_board(false);
    conn_board.edge_rect(0, 0, 80, 60)
        .raw("(gr_rect (start 63.929658 24.210757) (end 66.070342 25.789243) (radius 0.789243) "
             "(stroke (width 0.15) (type solid)) (fill hatch) (layer \"B.Cu\") (net \"D_N\") (uuid \"r1\"))")
        .raw("(segment (start 66.295343 25.268118) (end 66.295343 24.731882) (width 0.3) (layer \"B.Cu\") (net \"HV2\") (uuid \"s1\"))");
    Rules cr = quiet_rules();
    cr.clearance = 300000;
    const Board cb = read_board(conn_board.str());
    const DrcResult cres = run_drc(cb, cr);
    CHECK(count(cres, "shorting_items") == 0);
    REQUIRE(count(cres, "clearance") == 1);
    for (const Violation& v : cres.violations)
        if (v.type == "clearance") CHECK(v.actual == Approx(34841).margin(50));
}

TEST_CASE("graphic: holes, the outline and pours", "[graphic][drc]") {
    Rules r = quiet_rules();
    r.clearance = 0;
    r.hole_clearance = 250000;
    r.edge_clearance = 500000;
    const std::string pad = footprint("(pad \"1\" thru_hole circle (at 0 0) (size 0.8 0.8) (drill 0.8) (layers \"*.Cu\") (net \"\"))");
    const std::string near = gr("line", "(start -1 0.7) (end 1 0.7)", 0.2);  // 0.2 mm from the hole
    // Without a net on either side: tested against a pad's hole, not against a via's.
    CHECK(count(check(Pcb(false).raw(pad).raw(near).str(), r), "hole_clearance") == 1);
    CHECK(count(check(Pcb(false).via(0, 0, 0.8, 0.8, "").raw(near).str(), r), "hole_clearance") == 0);
    CHECK(count(check(Pcb(false).via(0, 0, 0.8, 0.8, "A").raw(near).str(), r), "hole_clearance") == 1);
    CHECK(count(check(Pcb(false).via(0, 0, 0.8, 0.8, "A").raw(gr("line", "(start -1 0.7) (end 1 0.7)", 0.2, "A")).str(), r), "hole_clearance") == 0);
    CHECK(count(check(Pcb(false).via(0, 0, 0.8, 0.8, "").raw(footprint("(fp_line (start -1 0.7) (end 1 0.7) (stroke (width 0.2)) (layer \"F.Cu\"))")).str(), r),
                "hole_clearance") == 1);

    // One finding per graphic at the outline, however many of its sides are near.
    Pcb e(false);
    e.edge_rect(0, 0, 20, 20).raw(gr("rect", "(start 0.3 0.3) (end 19.7 19.7)", 0.1, "A", "no"));
    CHECK(count(check(e.str(), r), "copper_edge_clearance") == 1);
    Pcb f(false);
    f.edge_rect(0, 0, 20, 20).raw(footprint("(fp_circle (center 0 0) (end 1 0) (stroke (width 0)) (fill yes) (layer \"B.Cu\"))", "10 1.2"));
    CHECK(count(check(f.str(), r), "copper_edge_clearance") == 1);

    // A pour keeps its own clearance to a graphic of another net, or of none.
    auto pour = [](const std::string& graphic) {
        return Pcb(false)
            .raw("(zone (net \"A\") (net_name \"A\") (layer \"F.Cu\") (uuid \"z\") (connect_pads (clearance 0.5)) (fill yes)"
                 " (polygon (pts (xy 0 0) (xy 3 0) (xy 3 2) (xy 0 2))) (filled_polygon (layer \"F.Cu\") (pts (xy 0 0) (xy 3 0) (xy 3 2) (xy 0 2))))")
            .raw(graphic)
            .str();
    };
    CHECK(count(check(pour(gr("line", "(start 0 2.5) (end 3 2.5)", 0.2, "B")), quiet_rules()), "clearance") == 1);
    CHECK(count(check(pour(gr("line", "(start 0 2.5) (end 3 2.5)", 0.2, "A")), quiet_rules()), "clearance") == 0);
    CHECK(count(check(pour(footprint("(fp_line (start 0 1) (end 3 1) (stroke (width 0.2)) (layer \"F.Cu\"))")), quiet_rules()), "clearance") == 1);
    // A ring is measured from its centre line: 0.45 mm and 0.55 mm from the pour, stroke 0.2 mm.
    CHECK(count(check(pour(gr("circle", "(center 1 3.45) (end 2 3.45)", 0.2, "B", "no")), quiet_rules()), "clearance") == 1);
    CHECK(count(check(pour(gr("circle", "(center 1 3.55) (end 2 3.55)", 0.2, "B", "no")), quiet_rules()), "clearance") == 0);
}

TEST_CASE("graphic: a ring is measured as KiCad measures it", "[graphic][drc]") {
    // A ring of radius 1 mm and stroke 0.2 mm about (0, 0), and one item of another net.
    auto with = [](const std::function<void(Pcb&)>& add) {
        Pcb p(false);
        p.raw(gr("circle", "(center 0 0) (end 1 0)", 0.2, "A", "no"));
        add(p);
        return check(p.str());
    };
    auto pad = [](const std::string& shape, const std::string& at, const std::string& size) {
        return [=](Pcb& p) {
            p.raw(footprint("(pad \"1\" smd " + shape + " (at " + at + ") (size " + size +
                            ") (layers \"F.Cu\") (roundrect_rratio 0.1) (net \"B\") (uuid \"p\"))"));
        };
    };
    // SHAPE_ARC::Collide(SEG): a track is measured from the ring's centre line.
    auto clear = with([](Pcb& p) { p.segment(-1, 1.31, 1, 1.31, 0.2, "F.Cu", "B"); });
    CHECK(clear.violations.empty());
    auto near = with([](Pcb& p) { p.segment(-1, 1.25, 1, 1.25, 0.2, "F.Cu", "B"); });
    REQUIRE(count(near, "clearance") == 1);
    CHECK(near.violations[0].actual == Approx(150000));
    // Inside the ring: clear when both ends are, else the ring is a disc and the track a short.
    CHECK(with([](Pcb& p) { p.segment(-0.6, 0, 0.6, 0, 0.2, "F.Cu", "B"); }).violations.empty());
    auto inside = with([](Pcb& p) { p.segment(-0.6, 0, 0.75, 0, 0.2, "F.Cu", "B"); });
    REQUIRE(count(inside, "shorting_items") == 1);
    CHECK(inside.violations[0].actual == 0);
    // A round pad and an upright rectangle: the stroke's width counts; a turned one: it doesn't.
    CHECK(count(with(pad("circle", "1.75 0", "1 1")), "clearance") == 1);
    CHECK(count(with(pad("rect", "1.75 0", "1 1")), "clearance") == 1);
    CHECK(with(pad("rect", "0 1.75 45", "0.707 0.707")).violations.empty());
    CHECK(with(pad("roundrect", "1.75 0", "1 1")).violations.empty());  // 0.25 mm: the larger of the two radii counts
    CHECK(count(with(pad("roundrect", "1.65 0", "1 1")), "clearance") == 1);
    CHECK(with(pad("trapezoid", "1.75 0", "1 1")).violations.size() == 1);
    // Only the outline of a round pad or an upright rectangle is tested: a ring well inside is
    // not found. One near the outline is.
    CHECK(with(pad("circle", "0 0", "3 3")).violations.empty());
    CHECK(with(pad("circle", "0 0", "2.4 2.4")).violations.size() == 1);
    CHECK(with(pad("rect", "0 0", "3 3")).violations.empty());
    CHECK(with(pad("rect", "0 0 45", "3 3")).violations.size() == 1);
    // A ring smaller than KiCad's m_DRCMaxClearance (at least 1.0 mm): a track with both ends
    // inside (m_DRCMaxClearance + track_r - ring_r) is dropped by DRC_RTREE::QueryColliding.
    Pcb small_in(false);
    small_in.raw(gr("circle", "(center 0 0) (end 0.05 0)", 0.02, "A", "no")).segment(0, 0, 0.1, 0, 0.2, "F.Cu", "B");
    CHECK(check(small_in.str()).violations.empty());
    Pcb small_at(false);
    small_at.raw(gr("circle", "(center 0 0) (end 0.05 0)", 0.02, "A", "no")).segment(0, 0, 1.0, 0, 0.2, "F.Cu", "C");
    CHECK(check(small_at.str()).violations.empty());
    Pcb small_out(false);
    small_out.raw(gr("circle", "(center 0 0) (end 0.05 0)", 0.02, "A", "no")).segment(0, 0, 1.1, 0, 0.2, "F.Cu", "D");
    CHECK(count(check(small_out.str()), "shorting_items") == 1);
}

TEST_CASE("graphic: arc-to-segment overlap uses KiCad last-candidate actual", "[graphic][drc]") {
    // Cluster A: SHAPE_ARC::Collide(SEG) overwrites *aActual with the last colliding candidate
    // unless a candidate lies within arc_r. Here the midpoint overlaps by 0.6 um (< seg_r = 125 um,
    // > arc_r = 75 um) while the segment ends are 214.8 um from the arc (> 200 um), so KiCad
    // reports clearance instead of shorting_items.
    Pcb p(false);
    p.raw(footprint("(fp_line (start -0.25 0) (end 0.25 0) (stroke (width 0.25)) (layer \"F.Cu\") (uuid \"l1\"))", "36.945885 15 90"));
    p.raw("(gr_arc (start 36.55702 14.208863) (mid 36.746485 15) (end 36.55702 15.791137) (stroke (width 0.15)) (layer \"F.Cu\") (net \"N1\") (uuid \"a1\"))");
    const DrcResult r = check(p.str());
    CHECK(count(r, "clearance") == 1);
    CHECK(count(r, "shorting_items") == 0);

    // Same arc with a segment crossing its centreline: circle-segment intersection gives actual == 0 -> shorting_items.
    Pcb cross(false);
    cross.raw("(gr_arc (start 36.55702 14.208863) (mid 36.746485 15) (end 36.55702 15.791137) (stroke (width 0.15)) (layer \"F.Cu\") (net \"N1\") (uuid \"a2\"))");
    cross.segment(36.6, 15, 37.0, 15, 0.25, "F.Cu", "N2");
    CHECK(count(check(cross.str()), "shorting_items") == 1);

    // Same arc with a long segment and 0.1 mm clearance so neither the arc ends (0.389 mm away)
    // nor the segment ends collide: NearestPoint(center) stays the last colliding candidate, so
    // actual - seg_r == 0 -> shorting_items.
    Pcb long_seg(false);
    long_seg.raw("(gr_arc (start 36.55702 14.208863) (mid 36.746485 15) (end 36.55702 15.791137) (stroke (width 0.15)) (layer \"F.Cu\") (net \"N1\") (uuid \"a3\"))");
    long_seg.segment(36.945885, 13.0, 36.945885, 17.0, 0.25, "F.Cu", "N2");
    Rules tight = quiet_rules();
    tight.clearance = 100000;
    CHECK(count(check(long_seg.str(), tight), "shorting_items") == 1);
}

TEST_CASE("graphic: circle inside upright rect reports clearance, not short", "[graphic][drc]") {
    // Cluster B: Collide(SHAPE_RECT, SHAPE_CIRCLE) computes actual = d_edge - r even when inside,
    // so a via or round pad strictly inside an upright unrounded rect pad reports clearance.
    auto run = [](const std::string& pad_body, const std::string& at) {
        Pcb p(false);
        p.raw(footprint("(pad \"1\" smd " + pad_body + " (layers \"F.Cu\") (uuid \"p1\"))", at));
        p.via(10, 10, 0.45, 0.3, "N1");
        return check(p.str());
    };
    const DrcResult upright = run("rect (at 0 0) (size 0.6 0.6)", "10 10 0");
    CHECK(count(upright, "clearance") == 1);
    CHECK(count(upright, "shorting_items") == 0);

    // Rotated 45 deg rect (SHAPE_SIMPLE) and roundrect (radius > 0): KiCad reports shorting_items.
    CHECK(count(run("rect (at 0 0 45) (size 0.6 0.6)", "10 10 45"), "shorting_items") == 1);
    CHECK(count(run("roundrect (at 0 0) (size 0.6 0.6) (roundrect_rratio 0.2)", "10 10 0"), "shorting_items") == 1);

    // Via touching or crossing a side of the upright rect (d_edge <= r): shorting_items.
    Pcb edge(false);
    edge.raw(footprint("(pad \"1\" smd rect (at 0 0) (size 0.6 0.6) (layers \"F.Cu\") (uuid \"p2\"))", "10 10 0"));
    edge.via(10.1, 10, 0.45, 0.3, "N1");
    CHECK(count(check(edge.str()), "shorting_items") == 1);

    // Round pad strictly inside an upright rect pad of another net: clearance, not short.
    Pcb two_pads(false);
    two_pads.raw(footprint("(pad \"1\" smd rect (at 0 0) (size 0.6 0.6) (layers \"F.Cu\") (net \"N2\") (uuid \"p3\"))", "10 10 0"));
    two_pads.raw(footprint("(pad \"1\" smd circle (at 0 0) (size 0.45 0.45) (layers \"F.Cu\") (net \"N1\") (uuid \"p4\"))", "10 10 0"));
    const DrcResult pr = check(two_pads.str());
    CHECK(count(pr, "clearance") == 1);
    CHECK(count(pr, "shorting_items") == 0);
}

TEST_CASE("graphic: small unfilled circle dropped by KiCad R-tree max clearance", "[graphic][drc]") {
    // Cluster C: DRC_RTREE::QueryColliding tests shapes at m_DRCMaxClearance (>= 1.0 mm from the
    // implicit barcode rule). An unfilled circle (SHAPE_ARC) of radius 0.35 mm misses a short
    // segment whose endpoints lie within (1.0 + 0.15 - 0.35 = 0.80 mm) of its centre.
    Pcb unfilled(false);
    unfilled.raw(gr("circle", "(center 10 10) (end 10.35 10)", 0.12, "A", "no"));
    unfilled.segment(9.7, 9.45, 10.3, 9.45, 0.3, "F.Cu", "B");
    CHECK(check(unfilled.str()).violations.empty());

    // Filled circle has a SHAPE_CIRCLE sub-shape that passes QueryColliding -> clearance reported.
    Pcb filled(false);
    filled.raw(gr("circle", "(center 10 10) (end 10.35 10)", 0.12, "A", "yes"));
    filled.segment(9.7, 9.45, 10.3, 9.45, 0.3, "F.Cu", "B");
    CHECK(count(check(filled.str()), "clearance") == 1);

    // Multi-part graphic (polygon) where one vertex lies outside `in`: passes QueryColliding.
    Pcb poly_out(false);
    poly_out.raw(gr("circle", "(center 10 10) (end 10.35 10)", 0.12, "A", "no"));
    poly_out.raw(gr("poly", "(pts (xy 9.7 9.45) (xy 10.3 9.45) (xy 12.0 9.0))", 0.3, "B", "no"));
    CHECK(count(check(poly_out.str()), "clearance") == 1);

    // Multi-part graphic (polygon) wholly inside `in`: dropped by QueryColliding.
    Pcb poly_in(false);
    poly_in.raw(gr("circle", "(center 10 10) (end 10.35 10)", 0.12, "A", "no"));
    poly_in.raw(gr("poly", "(pts (xy 9.8 9.5) (xy 10.2 9.5) (xy 10.0 9.4))", 0.2, "B", "yes"));
    CHECK(check(poly_in.str()).violations.empty());

    // Custom physical_clearance > 1.0 mm raises m_DRCMaxClearance and widens `in`.
    Pcb wide_rule(false);
    wide_rule.raw(gr("circle", "(center 10 10) (end 10.35 10)", 0.12, "A", "no"));
    wide_rule.segment(9.1, 9.45, 10.9, 9.45, 0.3, "F.Cu", "B");  // ends at ~1.05 mm from centre
    CHECK(count(check(wide_rule.str()), "clearance") == 1);
    const Board wb = read_board(wide_rule.str());
    Rules wr = with_custom("(rule phys (constraint physical_clearance (min 2mm)))", wb);
    CHECK(run_drc(wb, wr).violations.empty());

    // Unfilled circle against an oval PTH pad hole: Copper vs Hole also honours R-tree rejection.
    Pcb hole_case(false);
    hole_case.raw(gr("circle", "(center 10 10) (end 10.35 10)", 0.12, "A", "no"));
    hole_case.raw(footprint("(pad \"1\" thru_hole oval (at 0 0) (size 0.5 0.3) (drill 0.25) (layers \"*.Cu\") (net \"B\") (uuid \"hp\"))", "10 9.45 0"));
    Rules hr = quiet_rules();
    hr.hole_clearance = 250000;
    CHECK(check(hole_case.str(), hr).violations.empty());

    // Unfilled circle against a via hole: via copper is SHAPE_CIRCLE so R-tree keeps the pair.
    Pcb via_hole(false);
    via_hole.raw(gr("circle", "(center 10 10) (end 10.35 10)", 0.12, "A", "no"));
    via_hole.via(10, 9.30, 0.4, 0.3, "B");
    DrcOptions all_opt;
    all_opt.all_track_errors = true;
    CHECK(count(run_drc(read_board(via_hole.str()), hr, all_opt), "hole_clearance") == 1);
}

TEST_CASE("graphic: board graphic without explicit net conflicts with no-net pad", "[graphic][drc]") {
    // Cluster D: KiCad leaves a board gr_* without (net ...) on ORPHANED_ITEM while a no-net
    // pad gets board->FindNet(0), so testSingleLayerItemAgainstItem sees itemNet != otherNet.
    Pcb close_pad(false);
    close_pad.raw("(gr_line (start 10 10) (end 12 10) (stroke (width 0.2)) (layer \"F.Cu\") (uuid \"g1\"))");
    close_pad.raw(footprint("(pad \"1\" smd circle (at 0 0) (size 0.2 0.2) (layers \"F.Cu\") (uuid \"p1\"))", "11 10.25 0"));
    CHECK(count(check(close_pad.str()), "clearance") == 1);

    // Overlapping no-net gr_circle (no explicit net) and no-net pad -> shorting_items.
    Pcb overlap_pad(false);
    overlap_pad.raw("(gr_circle (center 11 10) (end 11.2 10) (stroke (width 0.1)) (fill yes) (layer \"F.Cu\") (uuid \"g2\"))");
    overlap_pad.raw(footprint("(pad \"1\" smd circle (at 0 0) (size 0.2 0.2) (layers \"F.Cu\") (uuid \"p2\"))", "11 10.1 0"));
    CHECK(count(check(overlap_pad.str()), "shorting_items") == 1);

    // Explicit (net 0) on board gr_* puts it on board->FindNet(0) == pad's net -> no violation.
    Pcb explicit_zero(false);
    explicit_zero.raw("(gr_line (start 10 10) (end 12 10) (stroke (width 0.2)) (layer \"F.Cu\") (net 0) (uuid \"g3\"))");
    explicit_zero.raw(footprint("(pad \"1\" smd circle (at 0 0) (size 0.2 0.2) (layers \"F.Cu\") (uuid \"p3\"))", "11 10.25 0"));
    CHECK(check(explicit_zero.str()).violations.empty());

    // Omitted net gr_* vs explicit (net 0) gr_* -> clearance; two omitted-net gr_* -> no violation.
    Pcb mixed_gr(false);
    mixed_gr.raw("(gr_line (start 10 10) (end 12 10) (stroke (width 0.2)) (layer \"F.Cu\") (uuid \"g4\"))");
    mixed_gr.raw("(gr_line (start 10 10.25) (end 12 10.25) (stroke (width 0.2)) (layer \"F.Cu\") (net 0) (uuid \"g5\"))");
    CHECK(count(check(mixed_gr.str()), "clearance") == 1);

    Pcb both_omitted(false);
    both_omitted.raw("(gr_line (start 10 10) (end 12 10) (stroke (width 0.2)) (layer \"F.Cu\") (uuid \"g6\"))");
    both_omitted.raw("(gr_line (start 10 10.25) (end 12 10.25) (stroke (width 0.2)) (layer \"F.Cu\") (uuid \"g7\"))");
    CHECK(check(both_omitted.str()).violations.empty());

    // Omitted net gr_* vs no-net track or via -> tested by testTrackClearances (GetNetCode 0 == 0) -> no violation.
    Pcb with_seg(false);
    with_seg.raw("(gr_line (start 10 10) (end 12 10) (stroke (width 0.2)) (layer \"F.Cu\") (uuid \"g8\"))");
    with_seg.segment(10, 10.25, 12, 10.25, 0.2, "F.Cu", "");
    CHECK(check(with_seg.str()).violations.empty());
}

TEST_CASE("graphic: only a connected item brings its net class's clearance", "[graphic][drc]") {
    Rules r = quiet_rules();
    r.clearance = 300000;
    r.set_class_clearance("fine", 100000);
    r.assignments["A"] = {"fine"};
    // 0.2 mm apart. The board's graphic is of the Default class (0.3); the footprint's of none.
    auto board = [](const std::string& item) {
        Pcb p(false);
        p.segment(0, 0.4, 4, 0.4, 0.2, "F.Cu", "A").raw(item);
        return p.str();
    };
    const std::string line = "(start 0 0) (end 4 0) (stroke (width 0.2)) (layer \"F.Cu\"))";
    CHECK(count(check(board("(gr_line " + line), r), "clearance") == 1);
    CHECK(count(check(board(footprint("(fp_line " + line)), r), "clearance") == 0);
    // The same through the custom rules' path.
    Board b = read_board(board(footprint("(fp_line " + line)));
    Rules c = with_custom("(rule other (condition \"A.NetName == 'nothing'\") (constraint clearance (min 1mm)))", b);
    c.clearance = r.clearance;
    c.classes = r.classes;
    c.assignments = r.assignments;
    CHECK(run_drc(b, c).violations.empty());
}

TEST_CASE("graphic: propagation gives a board graphic its pads' net", "[graphic][connectivity]") {
    Pcb p(false);
    p.raw(footprint("(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net \"A\") (uuid \"p1\"))"
                    "(fp_line (start 0 0) (end -3 0) (stroke (width 0.2)) (layer \"F.Cu\") (uuid \"f\"))"));
    p.raw(gr("line", "(start 0 0) (end 3 0)", 0.2, "B"));
    p.segment(3, 0, 5, 0, 0.2, "F.Cu", "C");   // through the graphic
    p.segment(-3, 0, -5, 0, 0.2, "F.Cu", "C");  // a footprint's graphic carries nothing
    Board b = read_board(p.str());
    const Connectivity c = compute_connectivity(b);
    const int a = b.tracks.empty() ? 0 : b.pads[0].net;
    REQUIRE(c.graphic_net.size() == 2);
    CHECK(c.graphic_net[0] == 0);  // the footprint's
    CHECK(c.graphic_net[1] == a);
    CHECK(c.track_net[0] == a);
    CHECK(c.track_net[1] != a);
    // The report names the net it was checked with.
    p.segment(1, 0.3, 2, 0.3, 0.2, "F.Cu", "C");
    Board again = read_board(p.str());
    DrcResult r = run_drc(again, quiet_rules());
    bool named = false;
    for (const auto& v : r.violations)
        if (v.type == "clearance" && v.items[1].kind == ItemKind::Graphic) named = named || describe(again, v).find("graphic A") != std::string::npos;
    CHECK(named);
    // With no pad, the first track or via with a net decides, before any graphic.
    Board loose = read_board(Pcb(false).raw(gr("line", "(start 0 0) (end 3 0)", 0.2, "B")).segment(3, 0, 5, 0, 0.2, "F.Cu", "C").str());
    CHECK(loose.nets[static_cast<std::size_t>(compute_connectivity(loose).graphic_net[0])] == "C");
}

TEST_CASE("graphic: custom rules", "[graphic][dru]") {
    Pcb p(false);
    p.raw(gr("rect", "(start 0 0) (end 4 1)", 0.2, "A", "yes")).segment(0, 1.5, 4, 1.5, 0.2, "F.Cu", "B");  // 0.3 mm off
    p.raw(footprint("(fp_line (start 0 0) (end 1 0) (stroke (width 0.2)) (layer \"B.Cu\") (uuid \"f\"))", "20 0"));
    const Board b = read_board(p.str());
    auto found = [&](const std::string& rule) { return run_drc(b, with_custom(rule, b)); };
    CHECK(count(found("(rule g (condition \"A.Type == 'Graphic'\") (constraint clearance (min 0.4mm)))"), "clearance") == 1);
    CHECK(count(found("(rule g (condition \"A.Width == 4mm\") (constraint clearance (min 0.4mm)))"), "clearance") == 1);
    CHECK(count(found("(rule g (condition \"A.NetName == 'A' && B.Type == 'Track'\") (constraint clearance (min 0.4mm)))"), "clearance") == 1);
    // Barring graphics: on copper layers the rule names; else it can't be enforced.
    DrcResult back = found("(rule g (layer \"B.Cu\") (constraint disallow graphic))");
    REQUIRE(count(back, "items_not_allowed") == 1);
    CHECK(back.violations[0].layer == 1);
    CHECK(back.violations[0].pos.x == 20 * kMm);
    CHECK(describe(b, back.violations[0]).find("U1 graphic") != std::string::npos);
    CHECK(count(found("(rule g (layer outer) (constraint disallow graphic))"), "items_not_allowed") == 2);
    // A footprint's graphic has a net property (no net), though it isn't connected.
    CHECK(count(found("(rule g (layer outer) (condition \"A.NetName == ''\") (constraint disallow graphic))"), "items_not_allowed") == 1);
    const Rules any = with_custom("(rule g (constraint disallow graphic))", b);
    REQUIRE(any.custom->rules[0].not_applied.size() == 1);
    CHECK(any.custom->rules[0].not_applied[0].find("disallow graphic") != std::string::npos);
    CHECK(run_drc(b, any).violations.empty());
    // Area functions see a graphic's copper.
    Pcb q(false);
    q.raw(gr("line", "(start 0 0) (end 4 0)", 0.2, "A")).segment(0, 0.6, 4, 0.6, 0.2, "F.Cu", "B");
    q.raw("(zone (net 0) (net_name \"\") (layers \"F.Cu\") (uuid \"k\") (name \"here\") (keepout (tracks allowed) (vias allowed) (pads allowed)"
          " (copperpour allowed) (footprints allowed)) (polygon (pts (xy 1 -1) (xy 2 -1) (xy 2 0.3) (xy 1 0.3))))");
    const Board area = read_board(q.str());
    CHECK(count(run_drc(area, with_custom("(rule g (condition \"A.Type == 'Graphic' && A.intersectsArea('here')\") (constraint clearance (min 0.5mm)))", area)),
                "clearance") == 1);
    CHECK(count(run_drc(area, with_custom("(rule g (condition \"A.Type == 'Graphic' && A.enclosedByArea('here')\") (constraint clearance (min 0.5mm)))", area)),
                "clearance") == 0);
}

TEST_CASE("graphic: rules that ask for its group, sheet or footprint", "[graphic][dru][groups]") {
    Pcb p(false);
    p.raw("(gr_line (start 0 0) (end 4 0) (stroke (width 0.2)) (layer \"F.Cu\") (uuid \"c1\"))").segment(0, 0.5, 4, 0.5, 0.2, "F.Cu", "B");
    p.raw(footprint("(sheetname \"/io/\") (fp_line (start 0 0) (end 4 0) (stroke (width 0.2)) (layer \"F.Cu\") (uuid \"c2\"))"
                    " (fp_line (start 0 5) (end 4 5) (stroke (width 0.2)) (layer \"F.Cu\") (uuid \"c3\"))"
                    " (group \"pins\" (uuid \"d1\") (members \"c3\"))", "20 0"));
    p.segment(20, 0.5, 24, 0.5, 0.2, "F.Cu", "B").segment(20, 5.5, 24, 5.5, 0.2, "F.Cu", "B");
    p.raw("(group \"art\" (uuid \"d2\") (members \"c1\"))");
    const Board b = read_board(p.str());
    REQUIRE(b.graphics.size() == 3);
    auto found = [&](const std::string& condition) {
        return count(run_drc(b, with_custom("(rule g (condition \"" + condition + "\") (constraint clearance (min 0.5mm)))", b)), "clearance");
    };
    CHECK(found("A.memberOfGroup('art')") == 1);
    CHECK(found("A.memberOfGroup('pins')") == 1);
    CHECK(found("A.memberOfGroup('*')") == 2);
    CHECK(found("A.memberOfSheet('/io')") == 2);
    CHECK(found("A.memberOfSheetOrChildren('/')") == 2);  // the board's own graphic is on no sheet
    CHECK(found("A.memberOfFootprint('U1')") == 2);
}

TEST_CASE("graphic: a segment sees the placed polygon arcs, not the chords of the fill", "[graphic][drc]") {
    // Seed 104075687. The nearest chord is 599487 nm away, inside the effective 599500 nm limit.
    auto board = [](const std::string& line, double stroke) {
        Pcb p(false);
        p.raw(footprint("(fp_poly (pts (arc (start -1.26232 -0.155418) (mid 0 -1.417738) (end 1.26232 -0.155418))"
                        " (arc (start 1.26232 0.155418) (mid 0 1.417738) (end -1.26232 0.155418)))"
                        " (stroke (width " + std::to_string(stroke) + ")) (fill yes) (layer \"F.Cu\") (uuid \"poly\"))", "75 25 45"));
        p.raw(gr("line", line, 0.2, "A"));
        Rules r = quiet_rules();
        r.clearance = 600000;
        return check(p.str(), r);
    };
    const std::string clear = "(start 76.266811 26.728123) (end 76.728123 26.266811)";
    CHECK(count(board(clear, 0), "clearance") == 0);
    CHECK(count(board(clear, 0.000002), "clearance") == 1);  // the stroke still follows the chords
    CHECK(count(board("(start 76.265811 26.727123) (end 76.727123 26.265811)", 0), "clearance") == 1);
}

TEST_CASE("graphic: connectivity accepts a tangent arc in a filled chain", "[graphic][connectivity]") {
    // Seed 104076777. The line meets the ends of both semicircles.
    auto missing = [](const std::string& x, bool reverse) {
        const auto rect = gr("rect", "(start 33.964667 23.962282) (end 36.035333 26.037718) (radius 1.035333)", 0, "N", "yes");
        const auto line = "(gr_line (start " + x + " 25.145602) (end " + x + " 24.854398)"
                          " (stroke (width 0.2)) (layer \"F.Cu\") (net \"N\") (uuid \"line\"))";
        Pcb p(false);
        p.raw(reverse ? line : rect).raw(reverse ? rect : line);
        return count(check(p.str(), Rules{}, true), "unconnected_items");
    };
    for (bool reverse : {false, true}) {
        CHECK(missing("36.135332", reverse) == 0);
        CHECK(missing("36.135333", reverse) == 0);
        CHECK(missing("36.135334", reverse) == 1);
    }
}

TEST_CASE("graphic: the largest edge rule selects the circle search", "[graphic][drc]") {
    // Seed 104076049. The ring crosses the edge by 1 nm, the disc clears it by 99999 nm.
    Pcb p(false);
    p.edge_rect(0, 0, 80, 60).raw(footprint("(fp_circle (center 0 0) (end 0.974261 0) (stroke (width 0.2))"
                                             " (fill yes) (layer \"B.Cu\") (uuid \"circle\"))", "27.898364 1.07426 180"));
    const Board b = read_board(p.str());
    auto hits = [&](const std::string& limit) {
        const auto r = with_custom("(rule pads (layer outer) (condition \"A.Pad_Type == 'Through-hole'\")"
                                   " (constraint edge_clearance (min " + limit + "mm)))", b);
        return count(run_drc(b, r), "copper_edge_clearance");
    };
    CHECK(hits("0") == 1);
    CHECK(hits("0.05") == 0);
    CHECK(hits("0.099999") == 0);
    CHECK(hits("0.1") == 1);

    auto anchor = [](const std::string& size) {
        Pcb board(false);
        board.edge_rect(0, 0, 80, 40).raw(footprint(
                "(pad \"1\" smd custom (at 0 0) (size " + size + " " + size + ") (layers \"F.Cu\")"
                " (options (clearance outline) (anchor circle)) (primitives (gr_circle (center 0 0) (end 1.01 0)"
                " (width 0.2) (fill yes))) (uuid \"pad\"))", "10 1.1"));
        const Board pad = read_board(board.str());
        const auto r = with_custom("(rule pads (condition \"A.Pad_Type == 'Through-hole'\") (constraint edge_clearance (min 0.05mm)))", pad);
        return count(run_drc(pad, r), "copper_edge_clearance");
    };
    CHECK(anchor("0.2") == 0);
    CHECK(anchor("2.12") == 1);
}
