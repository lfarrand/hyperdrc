// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's creepage connections, reproduced for --creepage-kicad (src/kicad_creep.cpp):
// each case is worked by hand from the KiCad function it follows, its quirks included.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <tuple>
#include <utility>
#include <vector>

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

TEST_CASE("KiCad rounds vector lengths before it subtracts the radii", "[creepage][kicad]") {
    constexpr double limit = 400000;
    const Circle c{{}, 100000};
    const Segment line{{-MM, 0}, {}, 200000};
    const auto ring = arc(MM, 0, 180, 200000);
    for (double d : {-1.0, 0.0, 1.0}) {
        CAPTURE(d);
        auto check_weight = [&](const std::vector<Connection>& paths) {
            REQUIRE(paths.size() == 1);
            CHECK(paths.front().weight == limit + d);
        };
        // The centre distance is 599999.675 nm in the middle case.
        const Circle other{{599999 + d, 900}, 100000};
        check_weight(circle_circle(c, other, MM));
        check_weight(segment_circle(line, other, MM));
        CHECK(circle_circle(c, other, limit).empty() == (d > 0));
        check_weight(circle_point(c, {499999 + d, 800}, MM));
        check_weight(circle_arc({{600, 500000 - d}, 100000}, ring, MM));
        check_weight(arc_point(ring, {600, 500000 - d}, MM));
        check_weight(segment_arc({{-MM, 1600000 + d}, {MM, 1600000 + d}, 200000}, ring, MM));
        check_weight(arc_arc(ring, arc(1600000 + d, 0, 180, 200000), MM));
        check_weight(segment_segment(line, {{600000 + d, 0}, {2 * MM, 0}, 200000}, MM));
        // KiCad keeps the square root between two segment ends in double precision.
        const auto pair = segment_segment(line, {other.c, {2 * MM, 0}, 200000}, MM);
        REQUIRE(pair.size() == 1);
        CHECK(pair.front().weight == std::sqrt((599999 + d) * (599999 + d) + 900 * 900) - 200000);
        CHECK((pair.front().weight < limit) == (d <= 0));
    }
    // The length rounds to 10 nm. The radius in the first pair test is 5 nm.
    CHECK(radius_of({{}, {9, 4}, 0}) == 5);
    // A projection of 8.90 nm lands on the side because 8.54 nm rounds
    // to 9 nm. The step starts at (7, 3), one nm before the end.
    const auto side = segment_circle({{}, {8, 3}, 0}, {{5, 12}, 0}, 10);
    REQUIRE(side.size() == 1);
    CHECK(side.front().weight == std::sqrt(85.0));
    // The centre is 0.405 nm outside the ring. Its rounded distance
    // puts it on the ring, so KiCad selects the nearest end.
    const auto cap = circle_arc({{MM, 900}, 0}, arc(MM, 0, 90, 0), 1000);
    REQUIRE(cap.size() == 1);
    CHECK(cap.front().weight == 900);
    // A rounded centre distance equal to the sum of the radii gives a zero weight.
    const auto contact = circle_circle(c, {{199999, 500}, 100000}, 0);
    REQUIRE(contact.size() == 1);
    CHECK(contact.front().weight == 0);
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

TEST_CASE("kicad creepage: nearest points and steps in fractions of a nanometre", "[creepage][kicad]") {
    // closestPointOnSegment truncates (7.327, 0.733) to (7, 0), 4 nm from (7, 4); and toward zero
    // for negative coordinates.
    for (const double s : {1.0, -1.0}) {
        const auto r = segment_segment({{7 * s, 4 * s}, {7 * s, 500 * s}, 0}, {{0, 0}, {10 * s, 1 * s}, 0}, 100);
        REQUIRE(r.size() == 1);
        CHECK(r[0].weight == 4);
        CHECK(r[0].a2.x == 7 * s);
        CHECK(r[0].a2.y == 0);
    }
    // Where the point is along the segment is a quotient of two floats, a float itself: here the
    // nearest point to the end of the first segment is -1 nm along x from that end.
    const auto q = segment_segment({{34769390, 35499987}, {35169390, 36999987}, 0}, {{35399807, 35499987}, {34599807, 35499987}, 0}, 100);
    REQUIRE(q.size() == 1);
    CHECK(q[0].weight == 1);
    CHECK(q[0].a2.x == 34769389);
    // A segment and a circle: KiCad does not round the circle's end, so it is on the circle.
    const Vec c{3 * MM, 2 * MM};
    const auto r = segment_circle({{0, 0}, {7 * MM, 3 * MM}, 0.2 * MM}, {c, 0.3 * MM}, 10 * MM);
    REQUIRE(r.size() == 1);
    CHECK(r[0].a1.x == std::round(r[0].a1.x));
    CHECK(r[0].a1.y == std::round(r[0].a1.y));
    CHECK(std::abs(std::hypot(r[0].a2.x - c.x, r[0].a2.y - c.y) - 0.3 * MM) < 1e-3);
    // Level with the diagonal, where KiCad has a formula of its own.
    const auto d = segment_circle({{0, 0}, {4 * MM, -4 * MM}, 0}, {{3 * MM, -1 * MM}, 0.3 * MM}, 10 * MM);
    REQUIRE(d.size() == 1);
    CHECK(std::abs(d[0].weight - (std::numbers::sqrt2 - 0.3) * MM) < 1.5);
    // In no direction, so of no length: a track through the circle's centre.
    CHECK(segment_circle({{0, 0}, {4 * MM, 0}, 0}, {{2 * MM, 0}, 0.3 * MM}, 10 * MM)[0].weight == 0);
}

TEST_CASE("kicad creepage: a step that meets a track", "[creepage][kicad]") {
    // From fuzz seed 104056804: the track's end is 0.145 nm from the step, so they do not meet.
    const Vec u{64752823, 5453119}, v{64666886, 5414036}, a{64712400, 5434735}, b{65287600, 5434735};
    CHECK_FALSE(crosses_track(u, v, a, b));
    CHECK(crosses_track(u, v, {a.x - 10, a.y}, b));
    // The ends of the step are cut to whole nm, toward zero.
    CHECK(crosses_track({0, 10.9}, {0, 1000}, {-5, 10}, {5, 10}));
    CHECK(crosses_track({0, -10.9}, {0, -1000}, {-5, -10}, {5, -10}));
    CHECK_FALSE(crosses_track({0, 11}, {0, 1000}, {-5, 10}, {5, 10}));
    // A step of no length meets each track whose box it is in.
    CHECK(crosses_track({300, 100}, {300.4, 100.2}, {0, 0}, {400, 300}));
    CHECK_FALSE(crosses_track({300, 301}, {300, 301}, {0, 0}, {400, 300}));
    CHECK_FALSE(crosses_track({300, 100}, {301, 100}, {0, 0}, {400, 300}));
}

TEST_CASE("kicad creepage: a segment and a point of the board's edge", "[creepage][kicad]") {
    const Segment s{{0, 0}, {10 * MM, 0}, 2 * MM};
    auto r = segment_point(s, {5 * MM, 3 * MM}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].weight - 2 * MM) <= kNm);
    CHECK(near(r[0].a1, {5 * MM, 1 * MM}));
    CHECK(near(r[0].a2, {5 * MM, 3 * MM}));
    CHECK(segment_point(s, {5 * MM, 3 * MM}, 1.5 * MM).empty());
    // Beyond the ends: from the caps.
    r = segment_point(s, {13 * MM, 0}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(near(r[0].a1, {11 * MM, 0}));
    r = segment_point(s, {-3 * MM, 0}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(near(r[0].a1, {-1 * MM, 0}));
    // Under the copper: not 0, but out to the copper's side.
    r = segment_point(s, {5 * MM, 0.4 * MM}, 100 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].weight - 0.6 * MM) <= kNm);
}

TEST_CASE("kicad creepage: a circle and a round hole", "[creepage][kicad]") {
    const Circle hole{{5 * MM, 0}, 3 * MM};
    const Circle c{{0, 0}, 0.5 * MM};
    // The two tangents from the copper's centre (4 mm: 3-4-5), less its radius.
    auto r = circle_hole(c, hole, 100 * MM);
    REQUIRE(r.size() == 2);
    CHECK(std::abs(r[0].weight - 3.5 * MM) <= kNm);
    CHECK(r[1].weight == r[0].weight);
    CHECK(near(r[0].a1, {0.4 * MM, 0.3 * MM}));
    CHECK(near(r[0].a2, {3.2 * MM, 2.4 * MM}));
    CHECK(near(r[1].a1, {0.4 * MM, -0.3 * MM}));
    CHECK(near(r[1].a2, {3.2 * MM, -2.4 * MM}));
    // KiCad compares the limit with the distance of the centres (5 mm), not with the 3.5 mm.
    CHECK(circle_hole(c, hole, 4.9 * MM).empty());
    // Copper over the wall: 0.
    r = circle_hole({{1.9 * MM, 0}, 1 * MM}, hole, 100 * MM);
    REQUIRE(r.size() == 2);
    CHECK(r[0].weight == 0);
    // The copper's centre in the hole: the gap away from the hole's centre, twice.
    r = circle_hole({{4 * MM, 0}, 0.5 * MM}, hole, 100 * MM);
    REQUIRE(r.size() == 2);
    CHECK(r[0].weight == 1.5 * MM);
    CHECK(near(r[0].a1, {3.5 * MM, 0}));
    CHECK(near(r[0].a2, {2 * MM, 0}));
    CHECK(near(r[1].a2, r[0].a2));
    CHECK(circle_hole({{4 * MM, 0}, 0.5 * MM}, hole, 1.2 * MM).empty());
    // Concentric: none.
    CHECK(circle_hole({{5 * MM, 0}, 0.5 * MM}, hole, 100 * MM).empty());
}

TEST_CASE("kicad creepage: a segment and a round hole", "[creepage][kicad]") {
    const Segment s{{0, 0}, {10 * MM, 0}, 1 * MM};
    // Beside it: square off the stroke's side to the hole's two sides.
    auto r = segment_hole(s, {{5 * MM, 3 * MM}, 1 * MM}, 100 * MM);
    REQUIRE(r.size() == 2);
    CHECK(std::abs(r[0].weight - 2.5 * MM) <= kNm);
    CHECK(near(r[0].a1, {4 * MM, 0.5 * MM}));
    CHECK(near(r[0].a2, {4 * MM, 3 * MM}));
    CHECK(near(r[1].a1, {6 * MM, 0.5 * MM}));
    CHECK(near(r[1].a2, {6 * MM, 3 * MM}));
    CHECK(segment_hole(s, {{5 * MM, 3 * MM}, 1 * MM}, 2.4 * MM).empty());
    // For a tilted track the rounded endpoints give two different distances.
    // KiCad updates the endpoints of the second path but keeps the first weight.
    r = segment_hole({{0, 0}, {5000000, 3000000}, 250000}, {{1200000, 2200000}, 500000}, 5000000);
    REQUIRE(r.size() == 2);
    CHECK(std::abs(r[0].weight - 1144088.841806) < 0.0001);
    CHECK(std::abs(std::hypot(r[1].k1.x - r[1].k2.x, r[1].k1.y - r[1].k2.y) - 1144089.699299) < 0.0001);
    CHECK(r[1].weight == r[0].weight);
    // On its other side.
    r = segment_hole(s, {{5 * MM, -3 * MM}, 1 * MM}, 100 * MM);
    REQUIRE(r.size() == 2);
    CHECK(near(r[0].a1, {4 * MM, -0.5 * MM}));
    // Over an end: one square connection, and the end cap's tangent on the far side.
    for (const auto& [x, x_square] : {std::pair{10.0, 9.0}, std::pair{0.0, 1.0}}) {
        r = segment_hole(s, {{x * MM, 3 * MM}, 1 * MM}, 100 * MM);
        REQUIRE(r.size() == 2);
        CHECK(std::abs(r[0].weight - (std::sqrt(8.0) - 0.5) * MM) <= kNm);
        CHECK((x > 5 ? r[0].a2.x > x * MM : r[0].a2.x < x * MM));
        CHECK(near(r[1].a1, {x_square * MM, 0.5 * MM}));
        CHECK(near(r[1].a2, {x_square * MM, 3 * MM}));
    }
    // Past an end: the end cap's two tangents.
    r = segment_hole(s, {{15 * MM, 0}, 3 * MM}, 100 * MM);
    REQUIRE(r.size() == 2);
    CHECK(std::abs(r[0].weight - 3.5 * MM) <= kNm);
    r = segment_hole(s, {{-5 * MM, 0}, 3 * MM}, 100 * MM);
    REQUIRE(r.size() == 2);
    CHECK(std::abs(r[0].weight - 3.5 * MM) <= kNm);
    // An end inside the hole still connects: across to the wall, and square off the side.
    r = segment_hole(s, {{10.1 * MM, 0}, 2 * MM}, 100 * MM);
    REQUIRE(r.size() == 2);
    CHECK(std::abs(r[0].weight - 1.4 * MM) <= kNm);
    CHECK(std::abs(r[1].weight - 0.5 * MM) <= kNm);
    // A hole wider than the segment on both sides, and a segment of no length beside one: none.
    CHECK(segment_hole(s, {{5 * MM, 9 * MM}, 8 * MM}, 100 * MM).empty());
    CHECK(segment_hole({{0, 0}, {0, 0}, 1 * MM}, {{0, 3 * MM}, 1 * MM}, 100 * MM).empty());
}

TEST_CASE("kicad creepage: KiCad's polygon of a round wall", "[creepage][kicad]") {
    // How near to the centre and how far from it a polygon's boundary runs.
    auto range = [](const std::vector<Vec>& poly, Vec c) {
        double lo = 1e18, hi = 0;
        for (std::size_t i = 0; i < poly.size(); ++i) {
            const Vec a = poly[i], b = poly[(i + 1) % poly.size()], d = b - a;
            const double n = dot(d, d), t = n > 0 ? std::clamp(dot(c - a, d) / n, 0.0, 1.0) : 0;
            lo = std::min(lo, length(a + d * t - c));
            hi = std::max(hi, length(a - c));
        }
        return std::pair{lo, hi};
    };
    const Vec c{7 * MM, -3 * MM};
    for (double r : {0.1 * MM, 0.5 * MM, 1 * MM, 3.2 * MM}) {
        // A cutout: to both sides of the circle, by half of KiCad's 5 um at most.
        auto [lo, hi] = range(cutout_polygon(c, r), c);
        CHECK(lo < r - 1000);
        CHECK(lo > r - 2600);
        CHECK(hi > r + 1000);
        CHECK(hi < r + 2600);
        // An unplated hole: inside the circle only.
        std::tie(lo, hi) = range(hole_polygon(c, c, r), c);
        CHECK(lo < r - 1000);
        CHECK(lo > r - 5100);
        CHECK(std::abs(hi - r) <= kNm);
    }
    CHECK(cutout_polygon(c, MM, 1000).size() > cutout_polygon(c, MM).size());
    CHECK(hole_polygon(c, c, MM, 1000).size() > hole_polygon(c, c, MM).size());
    // A slot: its straight sides are exact.
    const auto slot = hole_polygon({0, 0}, {2 * MM, 0}, 1 * MM);
    double top = 0, right = 0, left = 0;
    for (Vec p : slot) {
        top = std::max(top, p.y);
        right = std::max(right, p.x);
        left = std::min(left, p.x);
    }
    CHECK(top == 1 * MM);
    CHECK(right > 3 * MM - 5100);
    CHECK(right <= 3 * MM);
    CHECK(std::abs(left + right - 2 * MM) <= kNm);
    // The outline arc collapses. A drilled hole or slot keeps its polygon.
    CHECK(cutout_polygon(c, 2000).empty());
    CHECK(hole_polygon(c, c, 0).empty());
    CHECK(hole_polygon(c, c, 2000).size() == 12);
    for (double error : {599999.0, 600000.0, 600001.0, 1000000.0})
        CHECK(hole_polygon(c, c + Vec{300000, 0}, 300000, error).size() == 12);
}

TEST_CASE("kicad creepage: a step that crosses a round wall", "[creepage][kicad]") {
    const Vec o{0, 0};
    const double r = 1 * MM;
    CHECK(crosses_wall({-2 * MM, 0}, {2 * MM, 0}, o, o, r));
    CHECK(crosses_wall({0, 0}, {2 * MM, 0}, o, o, r));
    CHECK_FALSE(crosses_wall({-2 * MM, 2 * MM}, {2 * MM, 2 * MM}, o, o, r));
    CHECK_FALSE(crosses_wall({-0.5 * MM, 0}, {0.5 * MM, 0}, o, o, r));  // all of it inside
    CHECK_FALSE(crosses_wall({2 * MM, 0}, {2 * MM, 0}, o, o, r));
    // A crossing within 50 nm of an end is a touch.
    CHECK_FALSE(crosses_wall({r - 40, 0}, {2 * MM, 0}, o, o, r));
    CHECK(crosses_wall({r - 60, 0}, {2 * MM, 0}, o, o, r));
    CHECK_FALSE(crosses_wall({2 * MM, 0}, {r - 40, 0}, o, o, r));
    // So a chord isn't a crossing (its middle is in the hole: the polygon's test).
    CHECK_FALSE(crosses_wall({r, 0}, {0, r}, o, o, r));
    // A tangent within 4 nm touches in the middle of the step; further out it doesn't.
    CHECK(crosses_wall({-2 * MM, r + 4}, {2 * MM, r + 4}, o, o, r));
    CHECK_FALSE(crosses_wall({-2 * MM, r + 5}, {2 * MM, r + 5}, o, o, r));
    // A slot: its half circles, its sides, and not the circles' other halves.
    const Vec e{4 * MM, 0};
    CHECK(crosses_wall({-2 * MM, 0}, {-0.5 * MM, 0}, o, e, r));
    CHECK(crosses_wall({3 * MM, 0}, {6 * MM, 0}, o, e, r));
    CHECK(crosses_wall({2 * MM, 2 * MM}, {2 * MM, 0}, o, e, r));
    CHECK_FALSE(crosses_wall({0.5 * MM, 0}, {3.5 * MM, 0}, o, e, r));
    CHECK_FALSE(crosses_wall({-2 * MM, 1.5 * MM}, {6 * MM, 1.5 * MM}, o, e, r));
    // From the end of a side, outwards.
    CHECK_FALSE(crosses_wall({0, r}, {0, 3 * MM}, o, e, r));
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

TEST_CASE("a slot end has its own rounded arc centre", "[creepage]") {
    // The right end of the first slot in creep_slot_limits. The drill centre
    // is at 110.866025 mm. KiCad snaps the arc centre to 110.866000 mm.
    const auto arc = slot_end({110866025, 29500000}, {-1732050, 1000000}, 500000);
    CHECK(arc.c.x == 110866000);
    CHECK(arc.c.y == 29500000);
    CHECK(arc.p0.x == 110616025);
    CHECK(arc.p1.x == 111116025);
    CHECK(arc.r == 499988);
}
