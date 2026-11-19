// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.8's creepage connections, reproduced for --creepage-kicad (src/kicad_creep.cpp):
// each case is worked by hand from the KiCad function it follows, its quirks included.
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <numbers>

#include "../src/kicad_creep.hpp"

using namespace hd;
using namespace hd::creep;
using namespace hd::creep::kicad;

namespace {

constexpr double MM = 1e6;
constexpr double kNm = 2;  // KiCad rounds to the nanometre

bool near(Vec a, Vec b) { return std::abs(a.x - b.x) <= kNm && std::abs(a.y - b.y) <= kNm; }

// An arc of radius r about the origin, from `start` to `end` degrees, of a width.
KicadArc arc(double r, double start, double end, double width) {
    KicadArc a;
    a.c = {0, 0};
    a.r = r;
    a.start = start;
    a.end = end;
    a.p0 = {std::round(r * std::cos(start * std::numbers::pi / 180)), std::round(r * std::sin(start * std::numbers::pi / 180))};
    a.p1 = {std::round(r * std::cos(end * std::numbers::pi / 180)), std::round(r * std::sin(end * std::numbers::pi / 180))};
    a.width = width;
    return a;
}

}  // namespace

TEST_CASE("kicad creepage: angles as EDA_ANGLE gives them", "[creepage][kicad]") {
    CHECK(angle_of_deg({0, 0}) == 0);
    CHECK(angle_of_deg({1, 0}) == 0);
    CHECK(angle_of_deg({-1, 0}) == -180);
    CHECK(angle_of_deg({0, 1}) == 90);
    CHECK(angle_of_deg({0, -1}) == -90);
    CHECK(angle_of_deg({2, 2}) == 45);
    CHECK(angle_of_deg({-2, -2}) == -135);
    CHECK(angle_of_deg({2, -2}) == -45);
    CHECK(angle_of_deg({-2, 2}) == 135);
    CHECK(std::abs(angle_of_deg({3, 4}) - 53.13010235) < 1e-6);
    const KicadArc a = arc(10 * MM, 0, 90, 0);
    CHECK(angle_in_arc(a, {1, 1}) == 45);
    CHECK(angle_in_arc(a, {-1, 0}) == 180);   // brought to at least the start
    CHECK(angle_in_arc(a, {1, -1}) == 315);   // outside: not below the end
    CHECK(angle_in_arc(a, {0, 1}) == 90);     // the end itself is not inside
}

TEST_CASE("kicad creepage: an arc track as KiCad builds it", "[creepage][kicad]") {
    const Vec s{10 * MM, 0}, m{6 * MM, 8 * MM}, e{0, 10 * MM};
    const KicadArc a = arc_of_track(s, m, e, 0.25 * MM);
    CHECK(near(a.c, {0, 0}));
    CHECK(a.r == 10 * MM);
    CHECK(a.start == 0);
    CHECK(a.end == 90);
    CHECK(near(a.p0, s));
    CHECK(near(a.p1, e));
    CHECK(a.width == 0.25 * MM);
    // Drawn the other way: the same angles (KiCad keeps an arc by increasing angle), the ends
    // as drawn.
    const KicadArc b = arc_of_track(e, m, s, 0.25 * MM);
    CHECK(b.start == 0);
    CHECK(b.end == 90);
    CHECK(near(b.p0, e));
    // Round the back: from 90 through 180 and 270 to 0 is 90 to 360.
    const KicadArc c = arc_of_track(e, {-10 * MM, 0}, s, 0);
    CHECK(c.start == 90);
    CHECK(c.end == 360);
    // Three points on a line: CalcArcCenter nudges the slopes and the centre runs off to the
    // edge of KiCad's coordinates, where it is clamped.
    const KicadArc d = arc_of_track({0, 0}, {1 * MM, 0}, {2 * MM, 0}, 0);
    CHECK(d.c.x == 1 * MM);
    CHECK(d.c.y == -2147483548.0);
    // A whole circle (start == end): the centre halfway to the mid point, the ring kept
    // (CalcArcCenter's 360-degree case).
    const KicadArc w = arc_of_track({1 * MM, 0}, {-1 * MM, 0}, {1 * MM, 0}, 0.2 * MM);
    CHECK(near(w.c, {0, 0}));
    CHECK(w.r == 1 * MM);
    CHECK(w.start == 0);
    CHECK(w.end == 360);
    // KiCad's centre snaps to a multiple of 100 nm when that is within its rounding error.
    const KicadArc q = arc_of_track({10 * MM + 30, 7}, {6 * MM + 30, 8 * MM + 7}, {30, 10 * MM + 7}, 0);
    CHECK((q.c.x == std::round(q.c.x) && q.c.y == std::round(q.c.y)));
}

TEST_CASE("kicad creepage: circles", "[creepage][kicad]") {
    const Circle c1{{0, 0}, 1 * MM};
    auto r = circle_circle(c1, {{3 * MM, 0}, 1 * MM}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(r[0].weight == 1 * MM);
    CHECK(near(r[0].a1, {1 * MM, 0}));
    CHECK(near(r[0].a2, {2 * MM, 0}));
    CHECK(circle_circle(c1, {{1.5 * MM, 0}, 1 * MM}, 100 * MM).empty());  // overlapping: nothing
    CHECK(circle_circle(c1, {{0, 0}, 0.2 * MM}, 100 * MM).empty());       // one inside the other
    CHECK(circle_circle(c1, {{3 * MM, 0}, 1 * MM}, 0.5 * MM).empty());    // over the limit
    // A point.
    r = circle_point(c1, {0, 4 * MM}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(r[0].weight == 3 * MM);
    CHECK(near(r[0].a1, {0, 1 * MM}));
    CHECK(circle_point(c1, {0, 4 * MM}, 2 * MM).empty());
    r = circle_point(c1, {0, 0.5 * MM}, 100 * MM);  // inside: 0
    REQUIRE(r.size() == 1);
    CHECK(r[0].weight == 0);
}

TEST_CASE("kicad creepage: segments", "[creepage][kicad]") {
    const Segment s{{0, 0}, {10 * MM, 0}, 2 * MM};
    // Beside the segment: from the side of the stroke.
    auto r = segment_circle(s, {{5 * MM, 3 * MM}, 1 * MM}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].weight - 1 * MM) <= kNm);
    CHECK(near(r[0].a1, {5 * MM, 1 * MM}));
    CHECK(near(r[0].a2, {5 * MM, 2 * MM}));
    CHECK(segment_circle(s, {{5 * MM, 3 * MM}, 1 * MM}, 0.5 * MM).empty());
    // Below it, the other side.
    r = segment_circle(s, {{5 * MM, -3 * MM}, 1 * MM}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(near(r[0].a1, {5 * MM, -1 * MM}));
    // Beyond an end: from the end's cap.
    r = segment_circle(s, {{13 * MM, 0}, 1 * MM}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(r[0].weight == 1 * MM);
    r = segment_circle(s, {{-3 * MM, 0}, 1 * MM}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(near(r[0].a1, {-1 * MM, 0}));
    // The reverse puts the circle first.
    r = circle_segment({{5 * MM, 3 * MM}, 1 * MM}, s, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(near(r[0].a1, {5 * MM, 2 * MM}));
    // Two segments: only the ends' projections are compared, so crossing ones are 5 mm apart.
    r = segment_segment({{0, 0}, {10 * MM, 0}, 0}, {{5 * MM, -5 * MM}, {5 * MM, 5 * MM}, 0}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(r[0].weight == 5 * MM);
    // Side by side.
    r = segment_segment({{0, 0}, {10 * MM, 0}, 0.2 * MM}, {{1 * MM, 0.5 * MM}, {9 * MM, 0.5 * MM}, 0.2 * MM}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].weight - 0.3 * MM) <= kNm);
    CHECK(near(r[0].a1, {1 * MM, 0.1 * MM}));
    CHECK(near(r[0].a2, {1 * MM, 0.4 * MM}));
    CHECK(segment_segment({{0, 0}, {10 * MM, 0}, 0.2 * MM}, {{1 * MM, 0.5 * MM}, {9 * MM, 0.5 * MM}, 0.2 * MM}, 0.1 * MM).empty());
    // Overlapping: 0.
    r = segment_segment({{0, 0}, {10 * MM, 0}, 1 * MM}, {{1 * MM, 0.5 * MM}, {9 * MM, 0.5 * MM}, 1 * MM}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(r[0].weight == 0);
    // KiCad's position and radius of a segment.
    CHECK(near(position_of({{0, 0}, {3, 0}, 0}), {2, 0}));  // halved and rounded away from zero
    CHECK(radius_of({{0, 0}, {10 * MM, 0}, 3}) == 5 * MM + 1);
}

TEST_CASE("kicad creepage: a circle and an arc", "[creepage][kicad]") {
    const KicadArc a = arc(10 * MM, 0, 90, 2 * MM);  // the ring runs 9 to 11 mm out
    // Outside, facing the ring: to the ring.
    const double d = 14 * MM / std::sqrt(2.0);
    auto r = circle_arc({{d, d}, 1 * MM}, a, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].weight - 2 * MM) <= kNm);
    // Outside the arc's span: to the nearer end's cap.
    r = circle_arc({{14 * MM, -5 * MM}, 1 * MM}, a, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].weight - (std::hypot(4.0, 5.0) - 2) * MM) <= kNm);
    // Inside the ring: across to its inner edge.
    const double e = 5 * MM / std::sqrt(2.0);
    r = circle_arc({{e, e}, 1 * MM}, a, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].weight - 4 * MM) <= kNm);
    CHECK(std::abs(length(r[0].a2) - 9 * MM) <= kNm);
    // Overlapping the ring at its middle: KiCad measures to an end's cap instead (5.65 mm).
    r = circle_arc({{10 * MM / std::sqrt(2.0), 10 * MM / std::sqrt(2.0)}, 1 * MM}, a, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].weight - (std::hypot(10 - 10 / std::sqrt(2.0), 10 / std::sqrt(2.0)) - 2) * MM) <= kNm);
    // The reverse: the arc first.
    r = arc_circle(a, {{d, d}, 1 * MM}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(length(r[0].a1) - 11 * MM) <= kNm);
}

TEST_CASE("kicad creepage: a segment and an arc", "[creepage][kicad]") {
    const KicadArc a = arc(10 * MM, 0, 90, 2 * MM);
    // Above the arc's end: the ring's nearest point is at 90 degrees, the arc's end, which KiCad
    // counts as outside; the end's cap gives the same 2 mm.
    auto r = segment_arc({{-5 * MM, 13 * MM}, {5 * MM, 13 * MM}, 0}, a, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].weight - 2 * MM) <= kNm);
    CHECK(near(r[0].a1, {0, 13 * MM}));
    // Facing the ring's middle.
    const double u = 1 / std::sqrt(2.0);
    const Vec foot{14 * MM * u, 14 * MM * u}, dir{-u, u};
    r = segment_arc({foot - dir * (2 * MM), foot + dir * (2 * MM), 0}, a, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].weight - 3 * MM) <= kNm);
    // Nothing within the limit.
    CHECK(segment_arc({{-5 * MM, 13 * MM}, {5 * MM, 13 * MM}, 0}, a, 1 * MM).empty());
    // The reverse.
    r = arc_segment(a, {{-5 * MM, 13 * MM}, {5 * MM, 13 * MM}, 0}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(near(r[0].a2, {0, 13 * MM}));
}

TEST_CASE("kicad creepage: two arcs and an arc and a point", "[creepage][kicad]") {
    // Concentric rings: KiCad finds no ring to ring path (one circle holds the other), only the
    // outer arc's end to the inner ring.
    auto r = arc_arc(arc(10 * MM, 0, 90, 0), arc(15 * MM, 0, 90, 0), 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].weight - 5 * MM) <= kNm);
    // Within 1 mm there is none, but the inner end inside the outer ring is measured across
    // whatever the limit (KiCad doesn't test that candidate against it).
    r = arc_arc(arc(10 * MM, 0, 90, 0), arc(15 * MM, 0, 90, 0), 1 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].weight - 5 * MM) <= kNm);
    CHECK(arc_arc(arc(10 * MM, 0, 90, 0), arc(15 * MM, 180, 270, 0), 1 * MM).empty());
    const KicadArc a = arc(10 * MM, 0, 90, 2 * MM);
    // Outside the ring, within the span.
    r = arc_point(a, {10 * MM, 10 * MM}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].weight - (std::sqrt(200.0) - 11) * MM) <= kNm);
    // Inside the ring: to its inner edge.
    r = arc_point(a, {2 * MM, 2 * MM}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].weight - (9 - std::sqrt(8.0)) * MM) <= kNm);
    CHECK(arc_point(a, {2 * MM, 2 * MM}, 1 * MM).empty());
    CHECK(arc_point(a, {7 * MM, 7 * MM}, 100 * MM).empty());  // on the copper: 0, which KiCad drops
    // Outside the span: to the nearer end's cap.
    r = arc_point(a, {20 * MM, -5 * MM}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].weight - (std::hypot(10.0, 5.0) - 1) * MM) <= kNm);
    r = arc_point(a, {-5 * MM, 20 * MM}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(near(r[0].a2, {-5 * MM, 20 * MM}));
}
