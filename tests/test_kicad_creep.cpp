// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's creepage connections, reproduced for --creepage-kicad (src/kicad_creep.cpp), and
// the parts of its minimum groove width (--creepage-kicad-groove): each case is worked by hand from the KiCad function it follows, its quirks included.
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

TEST_CASE("kicad creepage: the closest points of two tracks are cut to whole nanometres", "[creepage][kicad]") {
    // Fuzz seed 92 (KiCad 10.0.9: creepage 0.0000 mm between two tracks 0.25 nm apart). The end
    // C = (56269040, 3588494) projects on A-B, past A by 1e-7 of its length. The points on the two
    // edges are then one point, which is on neither centre line.
    const Segment s{{56356290, 3678007}, {53643710, 6321993}, 100000}, t{{56269040, 3588494}, {53630037, 6160764}, 150000};
    const auto r = segment_segment(s, t, 1 * MM);
    REQUIRE(r.size() == 1);
    CHECK(r[0].weight == 0);
    CHECK(r[0].a1.x == 56321389);
    CHECK(r[0].a1.y == 3642202);
    // (0, 0)-(10, 3), P = (4, 9): t = 67 / 109, thus (6.147, 1.844): cut to (6, 1), 8.246 away.
    const auto cut = segment_segment({{0, 0}, {10, 3}, 0}, {{4, 9}, {4, 90}, 0}, 100);
    REQUIRE(cut.size() == 1);
    CHECK(std::abs(cut[0].weight - std::sqrt(68.0)) < 1e-9);
}

TEST_CASE("kicad creepage: fractions of a nanometre between a track and a circle", "[creepage][kicad]") {
    // Fuzz seed 326 (KiCad 10.0.9: creepage 4.791e-07 mm). The point on the track is whole, the
    // point on the circle is not.
    const auto r = segment_circle({{25467770, 45732494}, {25725892, 45477951}, 200000}, {{25000000, 45000000}, 750000}, 1 * MM);
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].weight - 0.4791) < 1e-4);
    CHECK(r[0].a1.x == std::round(r[0].a1.x));
    CHECK(r[0].a2.x != std::round(r[0].a2.x));
    // On a diagonal: from (2, 2) mm to a circle of 1 mm, sqrt(8) - 1.
    const auto d = segment_circle({{1 * MM, 3 * MM}, {3 * MM, 1 * MM}, 0}, {{0, 0}, 1000000}, 10 * MM);
    REQUIRE(d.size() == 1);
    CHECK(std::abs(d[0].weight - (std::sqrt(8.0) - 1) * MM) < 2);
}

TEST_CASE("kicad creepage: the projection of a point is a quotient of two floats", "[creepage][kicad]") {
    // From (0, 34.5) up 1 mm, the end at 34.7: t = 0.2, as a float 0.200000003, thus 200000.003 nm on.
    // From (0, 35.5) down: 0.8 is 0.800000012 as a float, thus 800000.012 nm: cut to 34699999.
    const Segment slot{{1475000, 34700000}, {1475000, 35300000}, 0};
    const auto up = segment_segment({{0, 34500000}, {0, 35500000}, 0}, slot, 2 * MM);
    const auto down = segment_segment({{0, 35500000}, {0, 34500000}, 0}, slot, 2 * MM);
    REQUIRE((up.size() == 1 && down.size() == 1));
    CHECK(up[0].a1.y == 34700000);
    CHECK(down[0].a1.y == 34699999);
}

TEST_CASE("kicad creepage: distances between centres are whole nanometres", "[creepage][kicad]") {
    // hypot(10, 11) = 14.866, for KiCad 15.
    const auto r = circle_circle({{0, 0}, 7}, {{10, 11}, 8}, 100);
    REQUIRE(r.size() == 1);
    CHECK(r[0].weight == 0);  // 14.866 - 15 is less than 0, and gives no path
    CHECK(circle_circle({{0, 0}, 8}, {{10, 11}, 8}, 100).empty());
    CHECK(circle_point({{0, 0}, 7}, {10, 11}, 100)[0].weight == 8);
}

// ---- the minimum groove width: each function of docs/PLAN.md, item 98 ----

TEST_CASE("groove: the square of the width in 32 bits", "[creepage][kicad][groove]") {
    CHECK(groove_square(0).linux_build == 0);
    CHECK(groove_square(-5).macos_build == 0);
    CHECK(groove_square(20000.9).linux_build == 400000000);
    // 46340^2 is the largest square below 2^31.
    CHECK(groove_square(46340).linux_build == 2147395600);
    CHECK(groove_square(46340).macos_build == 2147395600);
    // 46341^2 = 2147488281 = 2^32 - 2147479015.
    CHECK(groove_square(46341).linux_build == -2147479015);
    CHECK(groove_square(46341).macos_build == 2147488281);
    // 10^10 - 2 * 2^32.
    CHECK(groove_square(100000).linux_build == 1410065408);
    CHECK(groove_square(100000).macos_build == 1410065408);
}

TEST_CASE("groove: which crossings a step can have", "[creepage][kicad][groove]") {
    CHECK(groove_allows({}, 0));
    CHECK_FALSE(groove_allows({{0, 0}}, 1000000));                  // one: the step ends in the groove
    CHECK_FALSE(groove_allows({{0, 0}, {1, 0}, {2, 0}}, 1000000));  // three
    CHECK(groove_allows({{0, 0}, {30, 0}}, 900));
    CHECK_FALSE(groove_allows({{0, 0}, {30, 0}}, 899));
    CHECK_FALSE(groove_allows({{0, 0}, {30, 0}}, -900));            // the Linux build above 46340 nm
    CHECK(groove_allows({{5, 5}, {5, 5}}, 0));
    // Sorted by y, largest first: 100 and 90, then 10 and 0.
    CHECK(groove_allows({{0, 100}, {0, 10}, {0, 0}, {0, 90}}, 100));
    CHECK_FALSE(groove_allows({{0, 100}, {0, 10}, {0, 0}, {0, 90}}, 99));
    // KiCad does not sort by x, so the order of the edges decides for a horizontal step.
    CHECK(groove_allows({{0, 0}, {10, 0}, {100, 0}, {110, 0}}, 100));
    CHECK_FALSE(groove_allows({{0, 0}, {100, 0}, {10, 0}, {110, 0}}, 100));
}

TEST_CASE("groove: Linux KiCad changes equal-height pairs above sixteen crossings", "[creepage][kicad][groove]") {
    std::vector<Vec> at;
    for (int slots = 1; slots <= 10; ++slots) {
        at.push_back({150000. * slots, 0});
        at.push_back({150000. * slots + 20000, 0});
        CAPTURE(slots);
        CHECK(groove_allows(at, 900000000) == (slots <= 8));
    }
    // A long series with distinct heights must still be paired in y order.
    at.clear();
    for (int i = 0; i < 128; ++i) {
        at.push_back({0, 100. * i});
        at.push_back({0, 100. * (127 - i) + 10});
    }
    CHECK(groove_allows(at, 100));
    CHECK_FALSE(groove_allows(at, 99));

    // Descend then ascend through the same heights. The repeated poor
    // pivots exhaust the depth limit. Every pair must coincide.
    at.clear();
    for (int i = 0; i < 256; ++i) at.push_back({0, -1. * std::min(i, 255 - i)});
    CHECK(groove_allows(at, 0));
    at.front().x = 1;
    CHECK_FALSE(groove_allows(at, 0));
}

TEST_CASE("groove: where a step crosses a straight edge", "[creepage][kicad][groove]") {
    const auto x = edge_crossing({0, 0}, {100, 0}, {50, 50}, {50, -50});
    REQUIRE(x);
    CHECK((x->x == 50 && x->y == 0));
    CHECK_FALSE(edge_crossing({0, 0}, {100, 0}, {150, 50}, {150, -50}));
    CHECK_FALSE(edge_crossing({0, 0}, {100, 0}, {100, 0}, {50, -50}));  // a common end
    CHECK_FALSE(edge_crossing({0, 0}, {100, 0}, {0, 0}, {50, -50}));
    // y = x / 3 at x = 1: 0.33, for KiCad 0.
    const auto low = edge_crossing({0, 0}, {3, 1}, {1, -5}, {1, 5});
    REQUIRE(low);
    CHECK((low->x == 1 && low->y == 0));
}

TEST_CASE("groove: an arc of the edge, made again from its angles", "[creepage][kicad][groove]") {
    // 1000 (cos 30, sin 30) = (866.03, 500): cut to whole nm.
    const WallArc w = wall_arc({0, 0}, 1000, 30, 120);
    CHECK(std::abs(w.start - 30) < 0.1);
    CHECK(std::abs(w.sweep - 90) < 0.2);
    CHECK(std::abs(w.r - 1000) < 2);
    CHECK(wall_arc({0, 0}, 1000, 0, 360).sweep == 360);
    const WallArc below = wall_arc({5 * MM, 0}, 1 * MM, -90, 90);
    CHECK(std::abs(below.start - 270) < 1e-3);
    CHECK(std::abs(below.sweep - 180) < 1e-3);
    CHECK(near(below.c, {5 * MM, 0}));
    CHECK(std::abs(wall_arc({0, 0}, 1 * MM, 0, 300).sweep - 300) < 1e-3);
}

TEST_CASE("groove: where a step crosses a round edge", "[creepage][kicad][groove]") {
    auto on_circle = [](Vec u, Vec v) {
        std::vector<Vec> out;
        circle_crossings(u, v, {{0, 0}, 1000}, out);
        return out;
    };
    auto p = on_circle({-2000, 0}, {2000, 0});
    REQUIRE(p.size() == 2);
    CHECK((p[0].x == 1000 && p[0].y == 0));
    CHECK((p[1].x == -1000 && p[1].y == 0));
    CHECK(on_circle({-2000, 0}, {0, 0}).size() == 1);     // it ends in the circle
    CHECK(on_circle({-2000, 0}, {1050, 0}).size() == 1);  // 50 nm past the circle: a touch
    CHECK(on_circle({-2000, 0}, {1051, 0}).size() == 2);
    CHECK(on_circle({-500, 0}, {500, 0}).empty());
    // Up to 4 nm outside the circle is a tangent: one point.
    p = on_circle({-2000, 1003}, {2000, 1003});
    REQUIRE(p.size() == 1);
    CHECK((p[0].x == 0 && p[0].y == 1003));
    CHECK(on_circle({-2000, 1005}, {2000, 1005}).empty());

    auto on_arc = [](Vec u, Vec v, double from, double to) {
        std::vector<Vec> out;
        arc_crossings(u, v, wall_arc({0, 0}, 1 * MM, from, to), out);
        return out;
    };
    // y = 0.5 mm meets the circle at 30 and at 150 degrees.
    p = on_arc({-2 * MM, 0.5 * MM}, {2 * MM, 0.5 * MM}, 0, 90);
    REQUIRE(p.size() == 1);
    CHECK(std::abs(p[0].x - std::sqrt(0.75) * MM) < 5);
    CHECK(on_arc({-2 * MM, 0.5 * MM}, {2 * MM, 0.5 * MM}, 0, 180).size() == 2);
    CHECK(on_arc({-2 * MM, 0.5 * MM}, {2 * MM, 0.5 * MM}, 180, 360).empty());
    CHECK(on_arc({-2 * MM, 0.5 * MM}, {2 * MM, 0.5 * MM}, -270, -180).size() == 1);
    CHECK(on_arc({0.9 * MM, 0}, {0.9 * MM, 0}, 0, 180).empty());  // a step of no length
    // A clockwise arc is the same edge: 90 to 0 has the crossing at 30, not the one at 150.
    std::vector<Vec> cw;
    arc_crossings({-2 * MM, 0.5 * MM}, {2 * MM, 0.5 * MM}, WallArc{{0, 0}, 1 * MM, 90, -90}, cw);
    REQUIRE(cw.size() == 1);
    CHECK(cw[0].x > 0);
    // KiCad does not test an arc of so large a radius.
    cw.clear();
    arc_crossings({-2 * MM, 0}, {2 * MM, 0}, WallArc{{-1.2e9, 0}, 1.2e9, 0, 360}, cw);
    CHECK(cw.empty());
}

TEST_CASE("groove: an arc and an unplated slot of the edge", "[creepage][kicad][groove]") {
    KicadArc a = edge_arc({0, 0}, {0, -10 * MM}, {10 * MM, 0});
    CHECK((a.start == -90 && a.end == 0 && a.r == 10 * MM));
    a = edge_arc({0, 0}, {10 * MM, 0}, {10 * MM, 0});  // a full turn
    CHECK((a.start == 0 && a.end == 360));
    a = edge_arc({0, 0}, {0, 10 * MM}, {0, -10 * MM});  // 90 to -90: over 180
    CHECK((a.start == 90 && a.end == 270));
    const SlotWall w = slot_wall({0, 0}, {4 * MM, 0}, 1 * MM);
    CHECK((near(w.side1.first, {0, 1 * MM}) && near(w.side1.second, {4 * MM, 1 * MM})));
    CHECK((near(w.side2.first, {0, -1 * MM}) && near(w.side2.second, {4 * MM, -1 * MM})));
    CHECK((w.end_a.start == 90 && w.end_a.end == 270));
    CHECK((w.end_b.start == -90 && w.end_b.end == 90));
    CHECK((w.end_a.r == 1 * MM && w.end_b.c.x == 4 * MM));
}

TEST_CASE("groove: from a point of the edge", "[creepage][kicad][groove]") {
    auto r = edge_point_point({0, 0}, {3 * MM, 4 * MM}, 5 * MM);
    REQUIRE(r.size() == 1);
    CHECK(r[0].weight == 5 * MM);
    CHECK(edge_point_point({0, 0}, {3 * MM, 4 * MM}, 4.9 * MM).empty());
    // Circle of 3 mm, point at 5 mm: tangents of 4 mm, touching at 9/5 and 12/5.
    const Circle c{{0, 0}, 3 * MM};
    r = edge_point_circle({5 * MM, 0}, c, 10 * MM);
    REQUIRE(r.size() == 2);
    CHECK(std::abs(r[0].weight - 4 * MM) < 1);
    CHECK(std::abs(r[1].weight - 4 * MM) < 1);
    CHECK((near(r[0].a2, {1.8 * MM, 2.4 * MM}) && near(r[1].a2, {1.8 * MM, -2.4 * MM})));
    CHECK(edge_point_circle({5 * MM, 0}, c, 3.9 * MM).empty());
    CHECK(edge_point_circle({1 * MM, 0}, c, 10 * MM).empty());  // in the circle
    CHECK(edge_point_circle({5 * MM, 0}, {{0, 0}, 0}, 10 * MM).empty());
    // On a diagonal: from (3, 3) to a circle of 3, the tangents touch at (3, 0) and (0, 3).
    r = edge_point_circle({3 * MM, 3 * MM}, c, 10 * MM);
    REQUIRE(r.size() == 2);
    CHECK((near(r[0].a2, {0, 3 * MM}) && near(r[1].a2, {3 * MM, 0})));
}

TEST_CASE("groove: from a point to an arc of the edge", "[creepage][kicad][groove]") {
    using TT = std::pair<bool, bool>;
    const KicadArc a = arc(10 * MM, 0, 90, 0);
    // From (20, 0) the tangents touch at 60 and -60 degrees.
    CHECK(arc_tangents(a, {20 * MM, 0}) == TT{false, true});
    CHECK(arc_tangents(a, {0, 20 * MM}) == TT{true, false});
    CHECK(arc_tangents(a, {20 * MM, 20 * MM}) == TT{false, false});    // at 45 +- 69
    CHECK(arc_tangents(a, {-20 * MM, -20 * MM}) == TT{false, false});  // its far side
    CHECK(arc_tangents(a, {5 * MM, 5 * MM}) == TT{false, false});      // in the circle
    CHECK(arc_tangents(arc(10 * MM, -135, 135, 0), {20 * MM, 0}) == TT{true, true});
    auto r = edge_point_arc({20 * MM, 0}, a, 50 * MM);
    REQUIRE(r.size() == 2);
    CHECK(near(r[0].a2, {10 * MM, 0}));
    CHECK(std::abs(r[0].weight - 10 * MM) < 1);
    CHECK(near(r[1].a2, {5 * MM, std::sqrt(75.0) * MM}));
    CHECK(std::abs(r[1].weight - std::sqrt(300.0) * MM) < 1);
    r = edge_point_arc({20 * MM, 0}, arc(10 * MM, -135, 135, 0), 50 * MM);
    REQUIRE(r.size() == 2);
    CHECK((near(r[0].a2, {5 * MM, std::sqrt(75.0) * MM}) && near(r[1].a2, {5 * MM, -std::sqrt(75.0) * MM})));
    r = edge_point_arc({20 * MM, 20 * MM}, a, 50 * MM);
    REQUIRE(r.size() == 2);
    CHECK(std::abs(r[0].weight - std::hypot(10, 20) * MM) < 1);
    CHECK(edge_point_arc({20 * MM, 0}, a, 12 * MM).size() == 1);
}

TEST_CASE("groove: between two circles of the edge", "[creepage][kicad][groove]") {
    const Circle p{{0, 0}, 1 * MM}, q{{4 * MM, 0}, 1 * MM};
    const auto r = edge_circle_circle(p, q, 10 * MM);
    REQUIRE(r.size() == 4);
    CHECK(std::abs(r[0].weight - 4 * MM) < 1);
    CHECK((near(r[0].a1, {0, 1 * MM}) && near(r[0].a2, {4 * MM, 1 * MM})));
    CHECK((near(r[1].a1, {0, -1 * MM}) && near(r[1].a2, {4 * MM, -1 * MM})));
    // The crossed ones: sqrt(16 - 4), at 60 degrees.
    CHECK(std::abs(r[2].weight - std::sqrt(12.0) * MM) < 1);
    const double h = std::sqrt(0.75) * MM;
    CHECK((near(r[2].a1, {0.5 * MM, h}) && near(r[2].a2, {3.5 * MM, -h})));
    CHECK((near(r[3].a1, {0.5 * MM, -h}) && near(r[3].a2, {3.5 * MM, h})));
    CHECK(edge_circle_circle(p, q, 3.5 * MM).size() == 2);
    CHECK(edge_circle_circle({{0, 0}, 5 * MM}, {{1 * MM, 0}, 1 * MM}, 10 * MM).empty());
}

TEST_CASE("groove: between a circle and an arc, and between two arcs, of the edge", "[creepage][kicad][groove]") {
    const Circle c{{0, 0}, 1 * MM};
    auto at4 = [](double from, double to) {
        KicadArc a = arc(1 * MM, from, to, 0);
        for (Vec* v : {&a.c, &a.p0, &a.p1}) v->x += 4 * MM;
        return a;
    };
    // The half that faces the circle has all four tangent points.
    CHECK(edge_circle_arc(c, at4(90, 270), 10 * MM).size() == 4);
    // The other half has two of them, and the way from the circle to its two ends (4, +-1).
    const auto away = edge_circle_arc(c, at4(-90, 90), 10 * MM);
    REQUIRE(away.size() == 6);
    for (const Connection& pc : away) {
        CHECK(std::abs(pc.weight - 4 * MM) < 1);
        CHECK(std::abs(std::abs(pc.a2.y) - 1 * MM) <= kNm);
    }
    CHECK(edge_circle_arc({{4 * MM, 0}, 3 * MM}, at4(0, 90), 10 * MM).empty());  // the arc is in the circle
    // Two arcs that face each other: the four lines of two circles, found from each arc.
    const KicadArc left = arc(1 * MM, -90, 90, 0);
    const auto two = edge_arc_arc(left, at4(90, 270), 10 * MM);
    REQUIRE(two.size() == 8);
    for (const Connection& pc : two) {
        CHECK((pc.a1.x < 1.1 * MM && pc.a2.x > 2.9 * MM));
        CHECK((std::abs(pc.weight - 4 * MM) < 1 || std::abs(pc.weight - std::sqrt(12.0) * MM) < 1));
    }
    CHECK(edge_arc_arc(arc(5 * MM, 0, 90, 0), arc(1 * MM, 0, 90, 0), 10 * MM).empty());  // one in the other
}

TEST_CASE("groove: from copper to an arc of the edge", "[creepage][kicad][groove]") {
    auto at4 = [](double from, double to) {
        KicadArc a = arc(1 * MM, from, to, 0);
        for (Vec* v : {&a.c, &a.p0, &a.p1}) v->x += 4 * MM;
        return a;
    };
    // The round wall test connects the opposite end caps of the copper
    // semicircle. A shorter search reaches neither of them.
    const auto copper = arc(MM, -90, 90, 0.2 * MM);
    CHECK(arc_hole(copper, 1.8 * MM - 1).empty());
    const auto caps = arc_hole(copper, 1.8 * MM);
    REQUIRE(caps.size() == 2);
    for (const auto& pc : caps) {
        CHECK(pc.weight == 1.8 * MM);
        CHECK(near(pc.a1, pc.a2 * -1));
    }
    // Both cap connections lie outside the far half of the wall.
    // KiCad keeps the two steps to the wall's endpoints instead.
    const auto ends = arc_rim(copper, at4(-90, 90), 10 * MM);
    REQUIRE(ends.size() == 2);
    for (const auto& pc : ends) CHECK(std::abs(pc.weight - (std::sqrt(17.0) - 1.1) * MM) < 2);
    CHECK(arc_rim(copper, at4(90, 270), 10 * MM).size() == 2);
    // A circle of 0.5: tangents of sqrt(16 - 1) - 0.5.
    const Circle c{{0, 0}, 0.5 * MM};
    auto r = circle_rim(c, at4(90, 270), 10 * MM);
    REQUIRE(r.size() == 2);
    for (const Connection& pc : r) CHECK(std::abs(pc.weight - (std::sqrt(15.0) - 0.5) * MM) < 2);
    // The arc faces away: to its ends, hypot(4, 1) - 0.5.
    r = circle_rim(c, at4(-90, 90), 10 * MM);
    REQUIRE(r.size() == 2);
    for (const Connection& pc : r) CHECK(std::abs(pc.weight - (std::sqrt(17.0) - 0.5) * MM) < 2);
    // A track of 0.2 from (0, -0.1) to (0, 0.1), and an arc that faces away: to its ends, from the
    // nearer end of the track, hypot(4, 0.9) - 0.1.
    const Segment s{{0, -0.1 * MM}, {0, 0.1 * MM}, 0.2 * MM};
    r = segment_rim(s, at4(-90, 90), 10 * MM);
    REQUIRE(r.size() == 2);
    for (const Connection& pc : r) CHECK(std::abs(pc.weight - (std::hypot(4, 0.9) - 0.1) * MM) < 2);
    // The arc faces the track. A track longer than the hole: straight across, 4 - 0.1, to (4, 1)
    // and (4, -1). The second is at the arc's end angle, which is not less than it, so KiCad drops
    // it and adds the lines to the arc's two ends: the same two points. The short track: KiCad has
    // no line to the circle, and the lines to the ends cross the arc.
    r = segment_rim({{0, -3 * MM}, {0, 3 * MM}, 0.2 * MM}, at4(90, 270), 10 * MM);
    REQUIRE(r.size() == 3);
    for (const Connection& pc : r) CHECK(std::abs(pc.weight - 3.9 * MM) < 2);
    CHECK(segment_rim(s, at4(90, 270), 10 * MM).empty());
}

TEST_CASE("groove: along a round wall", "[creepage][kicad][groove]") {
    const Vec x{10 * MM, 0}, y{0, 10 * MM};
    CHECK(std::abs(circle_travel(10 * MM, x, y) - 5 * std::numbers::pi * MM) < 1);
    CHECK(std::abs(circle_travel(10 * MM, y, x) - 5 * std::numbers::pi * MM) < 1);
    CHECK(std::isnan(circle_travel(10 * MM, {-10.1 * MM, 0}, {10.1 * MM, 0})));
    // On an arc of 270 degrees the way stays on the arc.
    const KicadArc a = arc(10 * MM, 0, 270, 0);
    CHECK(std::abs(arc_travel(a, x, {0, -10 * MM}) - 15 * std::numbers::pi * MM) < 1);
    CHECK(std::abs(arc_travel(a, y, x) - 5 * std::numbers::pi * MM) < 1);
}

TEST_CASE("groove: the last part of a round wall", "[creepage][kicad][groove]") {
    // Radius 10, width 10: a chord of 60 degrees. From 90 degrees back to 30.
    const Vec x{10 * MM, 0}, y{0, 10 * MM}, at30{std::sqrt(75.0) * MM, 5 * MM};
    GrooveSkip s = groove_skip({0, 0}, 10 * MM, x, y, 10 * MM);
    CHECK(near(s.leave, at30));
    CHECK(s.to_b);
    s = groove_skip({0, 0}, 10 * MM, y, x, 10 * MM);
    CHECK(near(s.leave, at30));
    CHECK_FALSE(s.to_b);
    // Angles are 0 to 360: -90 is 270, larger than 90. 270 - 60 = 210.
    s = groove_skip({0, 0}, 10 * MM, {0, -10 * MM}, y, 10 * MM);
    CHECK(near(s.leave, {-at30.x, -at30.y}));
    CHECK_FALSE(s.to_b);
    CHECK(std::isnan(groove_skip({0, 0}, 10 * MM, x, y, 21 * MM).leave.x));  // wider than the diameter
    // As wide as the diameter: 90 degrees as a float is not 90, and the point is 1 nm off the level
    // of the centre. On which side depends on the C library: the float below or above pi / 2.
    s = groove_skip({0, 14300000}, 10 * MM, {-10 * MM, 14300000}, {10 * MM, 14300000}, 20 * MM);
    CHECK(std::abs(s.leave.x - 10 * MM) <= 1);
    CHECK(std::abs(s.leave.y - 14300000) == 1);
    CHECK_FALSE(s.to_b);
}

TEST_CASE("groove: an outline arc as KiCad's polygon has it", "[creepage][kicad][groove]") {
    // Radius 1 mm, an error of 5 um: acos(1 - 0.005) * 2 = 11.46 degrees, thus 8 parts for 90, on a
    // circle that is half of round(R / cos(pi / 32) - R) = 4839 larger.
    std::vector<Vec> out;
    arc_polyline({0, 0}, 1 * MM, 0, std::numbers::pi / 2, {0, 1 * MM}, 5000, out);
    REQUIRE(out.size() == 9);
    CHECK(near(out[0], {997592, 98254}));  // at 90 / 16 degrees
    for (std::size_t i = 0; i + 1 < out.size(); ++i) CHECK(std::abs(std::hypot(out[i].x, out[i].y) - 1002419) < 2);
    CHECK((out.back().x == 0 && out.back().y == 1 * MM));
    // Backwards.
    std::vector<Vec> back;
    arc_polyline({0, 0}, 1 * MM, std::numbers::pi / 2, -std::numbers::pi / 2, {1 * MM, 0}, 5000, back);
    REQUIRE(back.size() == 9);
    CHECK(near(back[0], {98254, 997592}));
    // An arc flatter than half the error is one line.
    out.clear();
    arc_polyline({0, 0}, 1 * MM, 0, 0.1, {995004, 99833}, 5000, out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].x == 995004);
}
