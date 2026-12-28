// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// A footprint's courtyard as KiCad makes it: chains, holes, faults, the 5 um shrink and distances.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <numbers>
#include <random>
#include <vector>

#include "courtyard.hpp"

using namespace hd;
using kicad_int::P;

namespace {

constexpr double mm = 1e6;

FpGraphic line(Vec a, Vec b) {
    FpGraphic g;
    g.kind = "fp_line";
    g.a = a;
    g.b = b;
    return g;
}

FpGraphic arc(Vec a, Vec mid, Vec b) {
    FpGraphic g;
    g.kind = "fp_arc";
    g.a = a;
    g.b = b;
    g.mid = mid;
    g.curved = make_arc(a, mid, b, g.geom);
    return g;
}

FpGraphic circle(Vec c, double r) {
    FpGraphic g;
    g.kind = "fp_circle";
    g.geom = full_circle(c, r);
    g.curved = true;
    return g;
}

FpGraphic poly(std::vector<Vec> pts, const char* kind = "fp_poly") {
    FpGraphic g;
    g.kind = kind;
    g.pts = std::move(pts);
    return g;
}

FpGraphic rect(double x0, double y0, double x1, double y1) {
    FpGraphic g = poly({{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}, "fp_rect");
    g.a = {x0, y0};
    g.b = {x1, y1};
    return g;
}

std::vector<FpGraphic> lines(const std::vector<Vec>& pts, bool closed = true) {
    std::vector<FpGraphic> out;
    for (std::size_t i = 0; i + (closed ? 0 : 1) < pts.size(); ++i) out.push_back(line(pts[i], pts[(i + 1) % pts.size()]));
    return out;
}

CourtyardRegion region(const std::vector<FpGraphic>& g) { return CourtyardRegion(courtyard_contours(g)); }

}  // namespace

TEST_CASE("an arc as KiCad's straight lines", "[courtyard]") {
    const auto half = arc_polyline({1000000, 0}, {0, 1000000}, {-1000000, 0}, 5000);
    CHECK(half.front() == P{1000000, 0});
    CHECK(half.back() == P{-1000000, 0});
    CHECK(half.size() > 10);
    for (const P& p : half) {  // the corners are up to half the error outside, the edges as much inside
        CHECK(p.y >= 0);
        CHECK(std::hypot(static_cast<double>(p.x), static_cast<double>(p.y)) == Catch::Approx(1e6).margin(2501));
    }
    CHECK(arc_polyline({1000000, 0}, {0, -1000000}, {-1000000, 0}, 5000)[3].y < 0);  // the other way round
    CHECK(arc_polyline({1000000, 0}, {-1000000, 0}, {1000000, 0}, 5000).back() == P{1000000, 0});  // a circle
    CHECK(arc_polyline({1000000, 0}, {0, 1000000}, {-1000000, 0}, 500).size() > half.size());
    CHECK(arc_polyline({0, 0}, {5, 1}, {10, 0}, 5000).size() <= 3);  // flatter than the error
}

TEST_CASE("a single courtyard rectangle keeps the given corner order", "[courtyard]") {
    for (const auto& pts : {std::vector<Vec>{{-mm, 0}, {-mm, mm}, {mm, mm}, {mm, 0}},
                            std::vector<Vec>{{-mm, 0}, {mm, 0}, {mm, mm}, {-mm, mm}}}) {
        const auto c = courtyard_contours({poly(pts)});
        CHECK_FALSE(c.unknown);
        CHECK(c.fault == CourtyardFault::None);
        CHECK(c.messages.empty());
        REQUIRE(c.contours.size() == 1);
        const auto& outline = c.contours.front();
        CHECK_FALSE(outline.hole);
        CHECK(outline.outline == 0);
        REQUIRE(outline.pts.size() == pts.size());
        for (std::size_t i = 0; i < pts.size(); ++i)
            CHECK(outline.pts[i] == P{std::llround(pts[i].x), std::llround(pts[i].y)});
    }
}

TEST_CASE("courtyard markers use the first triangle and reject uncertain geometry", "[courtyard][exclusions]") {
    Footprint outer, inner;
    outer.courtyard[0] = {rect(0, 0, 10 * mm, 10 * mm)};
    inner.courtyard[0] = {rect(4 * mm, mm, 6 * mm, 4 * mm)};
    const P corner{4005000, 1005000};
    CHECK(courtyard_marker(outer, inner, 0) == corner);
    CHECK(courtyard_marker(inner, outer, 0) == corner);
    CHECK_FALSE(courtyard_marker(inner, outer, 1));
    CHECK_FALSE(courtyard_marker(inner, outer, -1));
    inner.courtyard_unread[0] = true;
    CHECK_FALSE(courtyard_marker(outer, inner, 0));
    inner.courtyard_unread[0] = false;
    inner.angle = 30;
    CHECK_FALSE(courtyard_marker(outer, inner, 0));
    inner.angle = 90;
    for (const auto& shape : {rect(0, 0, 10050, mm), rect(0, 0, 9999, mm), rect(2e9, 0, 2e9 + mm, mm),
                              rect(12 * mm, 0, 14 * mm, mm), rect(0, 0, 1.1e9, mm),
                              circle({mm, mm}, mm), poly({{0, 0}, {mm, 0}, {0, mm}})}) {
        inner.courtyard[0] = {shape};
        CHECK_FALSE(courtyard_marker(outer, inner, 0));
    }
    auto round = circle({mm, mm}, mm);
    round.mid = Vec{1.6 * mm, 1.8 * mm};  // A diagonal radius can round.
    inner.courtyard[0] = {round};
    CHECK_FALSE(courtyard_marker(outer, inner, 0));
    round.mid = Vec{2 * mm, mm};
    inner.courtyard[0] = {round};
    CHECK(courtyard_marker(outer, inner, 0).has_value());
}

TEST_CASE("open graphics are chained within 20 um", "[courtyard]") {
    SECTION("any order and direction") {
        const auto c = courtyard_contours({line({0, 0}, {mm, 0}), line({0, mm}, {0, 0}), line({mm, mm}, {mm, 0}), line({mm, mm}, {0, mm})});
        REQUIRE(c.contours.size() == 1);
        CHECK(c.contours[0].pts.size() == 4);
        CHECK(c.fault == CourtyardFault::None);
        CHECK_FALSE(c.unknown);
    }
    SECTION("the largest gap") {
        for (auto [gap, fault] : {std::pair{20000.0, CourtyardFault::None}, std::pair{20001.0, CourtyardFault::Open}}) {
            const auto c = courtyard_contours(lines({{0, 0}, {mm, 0}, {mm, mm}, {0, mm}, {0, gap}}, false));
            CHECK(c.fault == fault);
            CHECK(c.contours.empty() == (fault == CourtyardFault::Open));
        }
    }
    SECTION("a slot of lines and arcs, one line drawn against the way round") {
        const auto c = courtyard_contours({line({mm, -mm}, {-mm, -mm}), arc({mm, -mm}, {2 * mm, 0}, {mm, mm}), arc({-mm, mm}, {-2 * mm, 0}, {-mm, -mm}),
                                           line({-mm, mm}, {mm, mm})});
        REQUIRE(c.contours.size() == 1);
        CHECK(c.fault == CourtyardFault::None);
        const CourtyardRegion r(c);
        CHECK(r.contains({1.9 * mm, 0}));
        CHECK_FALSE(r.contains({1.9 * mm, 0.9 * mm}));
        CHECK(r.box().maxx == Catch::Approx(2 * mm - 5000).margin(2501));
    }
    SECTION("a chain that starts in the middle goes on from its other end") {
        const auto c = courtyard_contours(lines({{0, 0}, {mm, 0}, {mm, mm}}, false));
        CHECK(c.fault == CourtyardFault::Open);
        REQUIRE(c.messages.size() == 1);  // both ends name the same two lines
        CHECK(c.messages[0].at == P{1000000, 0});  // the middle of the shortest way between them
    }
    SECTION("a message for each gap, as KiCad gives them") {
        auto faults = [](const std::vector<FpGraphic>& g) {
            const auto c = courtyard_contours(g);
            std::pair<int, int> n{0, 0};
            for (const auto& m : c.messages) ++(m.fault == CourtyardFault::Open ? n.first : n.second);
            return n;
        };
        using N = std::pair<int, int>;
        const Vec o{0, 0};
        CHECK(faults({line(o, {mm, mm})}) == N{1, 0});  // a line alone
        CHECK(faults(lines({{0, 0}, {4 * mm, 0}, {4 * mm, 4 * mm}, {0, 4 * mm}}, false)) == N{2, 0});  // no fourth side
        // Three lines apart: the middle one names its neighbour on each side.
        std::vector<FpGraphic> apart;
        for (double x : {1.0, 4.0, 7.0}) apart.push_back(line({x * mm, 0}, {(x + 1) * mm, mm}));
        CHECK(faults(apart) == N{2, 0});
        const auto c = courtyard_contours(apart);
        CHECK(c.messages[0].at == P{3000000, 500000});
        // A line that ends in the middle of a chain's corner stops there: a crossing as well.
        CHECK(faults({line(o, {mm, 0}), line({mm, 0}, {mm, mm}), line({mm, 0}, {2 * mm, -mm})}).second == 1);
        // More ends than a leaf of KiCad's tree holds, many of them equally far apart. The
        // number is what KiCad 10.0.9 gives for these lines.
        std::vector<FpGraphic> grid;
        for (int i = 0; i < 12; ++i) grid.push_back(line({(i % 4) * 3 * mm, (i / 4) * 3 * mm}, {((i % 4) * 3 + 1) * mm, (i / 4) * 3 * mm}));
        CHECK(faults(grid) == N{10, 0});
        // With a polygon, whose ends KiCad has at the board's origin.
        CHECK(faults({line({5 * mm, 0}, {6 * mm, 0}), poly({{8 * mm, 0}, {9 * mm, 0}, {9 * mm, mm}})}) == N{1, 0});
    }
    SECTION("one bad chain spoils the good outlines") {
        const auto c = courtyard_contours({rect(0, 0, mm, mm), line({5 * mm, 0}, {6 * mm, 0})});
        CHECK(c.fault == CourtyardFault::Open);
        CHECK(CourtyardRegion(c).empty());
    }
    SECTION("nothing, and an empty polygon") {
        CHECK(courtyard_contours({}).contours.empty());
        CHECK(courtyard_contours({poly({})}).fault == CourtyardFault::None);
        CHECK(region({}).empty());
    }
}

TEST_CASE("outlines, holes and faults", "[courtyard]") {
    SECTION("a ring, with an island in its hole") {
        const auto c = courtyard_contours({rect(4 * mm, 4 * mm, 6 * mm, 6 * mm), rect(0, 0, 10 * mm, 10 * mm), rect(2 * mm, 2 * mm, 8 * mm, 8 * mm)});
        REQUIRE(c.contours.size() == 3);
        CHECK(c.fault == CourtyardFault::None);
        int holes = 0;
        for (const auto& k : c.contours) holes += k.hole;
        CHECK(holes == 1);
        const CourtyardRegion r(c);
        CHECK(r.contains({mm, mm}));
        CHECK_FALSE(r.contains({3 * mm, 3 * mm}));
        CHECK(r.contains({5 * mm, 5 * mm}));
        CHECK_FALSE(r.contains({2 * mm - 4000, 5 * mm}));  // the hole grows by 5 um
        CHECK(r.contains({2 * mm - 6000, 5 * mm}));
        // Inside the hole: apart from the ring, however near the middle.
        const auto small = region({rect(2.5 * mm, 2.5 * mm, 3.5 * mm, 3.5 * mm)});
        CHECK_FALSE(r.squared_distance(small, 0));
        CHECK(small.squared_distance(r, 600000) == int64_t{510000} * 510000);
    }
    SECTION("lines that cross: malformed, and not shrunk") {
        const auto c = courtyard_contours(lines({{0, 0}, {2 * mm, 2 * mm}, {2 * mm, 0}, {0, 2 * mm}}));
        CHECK(c.fault == CourtyardFault::Crossing);
        REQUIRE(c.messages.size() == 1);
        CHECK(c.messages[0].at == P{1000000, 1000000});
        REQUIRE(c.contours.size() == 1);
        const CourtyardRegion r(c);
        CHECK(r.box().maxx == 2 * mm);
        // Both halves count, though they go round in opposite directions.
        CHECK(r.contains({0.2 * mm, mm}));
        CHECK(r.contains({1.8 * mm, mm}));
        CHECK_FALSE(r.contains({mm, 0.2 * mm}));
        CHECK(r.squared_distance(region({rect(0.1 * mm, 0.9 * mm, 0.3 * mm, 1.1 * mm)}), 0) == 0);
        CHECK(r.squared_distance(region({rect(1.7 * mm, 0.9 * mm, 1.9 * mm, 1.1 * mm)}), 0) == 0);
        CHECK(r.squared_distance(P{1800000, 1000000}, P{1800000, 1000000}, 100) == 0);
        CHECK_FALSE(r.squared_distance(P{1000000, 100000}, P{1000000, 100000}, 100));
        CHECK(r.squared_distance(P{2000050, 1000000}, P{2000050, 1000000}, 100) == 2500);
    }
    SECTION("the middle of a star: in the way of a courtyard, not of a hole") {
        std::vector<Vec> star;
        for (int i = 0; i < 5; ++i) star.push_back({4 * mm * std::sin(i * 0.8 * std::numbers::pi), -4 * mm * std::cos(i * 0.8 * std::numbers::pi)});
        const auto c = courtyard_contours(lines(star));
        CHECK(c.fault == CourtyardFault::Crossing);
        // Each of the five crossings, if KiCad's search does not stop too early (see below): that
        // depends on where the star is.
        CHECK(c.messages.size() == 2);
        for (Vec& v : star) v = v + Vec{90 * mm, 20 * mm};
        CHECK(courtyard_contours(lines(star)).messages.size() == 5);
        const CourtyardRegion r(c);
        CHECK(r.contains({0, 0}));
        CHECK(r.squared_distance(region({rect(-0.2 * mm, -0.2 * mm, 0.2 * mm, 0.2 * mm)}), 0) == 0);
        CHECK_FALSE(r.squared_distance(P{0, 0}, P{0, 0}, 200000));
        CHECK(r.squared_distance(P{0, -2500000}, P{0, -2500000}, 200000) == 0);
    }
    SECTION("outlines that cross with neither starting inside the other") {
        const auto c = courtyard_contours({rect(-3 * mm, -mm, 3 * mm, mm), rect(-mm, -3 * mm, mm, 3 * mm)});
        CHECK(c.fault == CourtyardFault::Crossing);
        CHECK_FALSE(c.unknown);
        CHECK(CourtyardRegion(c).contains({0, 0}));
    }
    SECTION("a crossing KiCad does not find, in a contour with no area: grown, not shrunk") {
        // As KiCad 10.0.9 gives it (pcbnew: 3 outlines, not malformed). Which half stays depends on
        // the order of the lines.
        const Vec a{49945964, 75373898}, b{54054036, 74626102}, c{51626102, 77054036}, d{52373898, 72945964};
        const auto one = courtyard_contours({line(b, a), line(c, a), line(d, c), line(b, d)});
        CHECK(one.fault == CourtyardFault::None);
        CHECK(CourtyardRegion(one).box().maxx == 54059710);
        CHECK(CourtyardRegion(one).contains({53 * mm, 74 * mm}));
        const CourtyardRegion other = region({line(c, a), line(d, c), line(b, a), line(b, d)});
        CHECK(other.box().minx == 49940290);
        CHECK(other.contains({51 * mm, 76 * mm}));
        CHECK_FALSE(other.contains({53 * mm, 74 * mm}));
        CHECK(other.contains({54052000, 74624500}));  // what is left at a corner of the other half
        // A line there and back: 5 um wide on each side.
        const CourtyardRegion thin = region({line({5 * mm, -3 * mm}, {5 * mm, -2 * mm}), line({5 * mm, -2 * mm}, {5 * mm, -3 * mm})});
        CHECK(thin.box().minx == 5 * mm - 5000);
        CHECK(thin.box().maxy == -2 * mm + 5000);
    }
    SECTION("edges on one line: a crossing when they overlap, not when they only follow each other") {
        const auto over = courtyard_contours(lines({{0, 0}, {4 * mm, 0}, {4 * mm, mm}, {3 * mm, mm}, {3 * mm, 0}, {mm, 0}, {mm, 2 * mm}, {0, 2 * mm}}));
        CHECK(over.fault == CourtyardFault::Crossing);
        CHECK(over.messages.front().at == P{1000000, 0});
        const auto twice = courtyard_contours({rect(0, 0, mm, mm), rect(0, 0, mm, mm)});
        CHECK(twice.messages.size() == 4);
        const auto follow = courtyard_contours(lines({{0, 0}, {2 * mm, 0}, {4 * mm, 0}, {4 * mm, 2 * mm}, {0, 2 * mm}}));
        CHECK(follow.fault == CourtyardFault::None);
        CHECK(CourtyardRegion(follow).box().maxx == 4 * mm - 5000);
    }
    SECTION("a rectangle with no width") {
        const auto c = courtyard_contours({rect(0, 0, 0, mm)});
        const CourtyardRegion r(c);
        CHECK_FALSE(r.squared_distance(region({rect(-mm, 0, mm, mm)}), 0));
        CHECK_FALSE(r.contains({0, mm / 2}));
    }
}

TEST_CASE("courtyards that HyperDRC can't make as KiCad does are unknown, not guessed", "[courtyard]") {
    // KiCad cuts nested outlines that cross out of each other with a polygon union.
    CHECK(courtyard_contours({rect(0, 0, 2 * mm, 2 * mm), rect(mm, mm, 3 * mm, 3 * mm)}).unknown);
    CHECK(courtyard_contours({rect(0, 0, 3e9, mm)}).unknown);      // beyond KiCad's coordinates
    CHECK(courtyard_contours({rect(0, 0, 1.1e9, mm)}).unknown);    // over 1 m
    CHECK(courtyard_contours({circle({0, 0}, 1.1e9)}).unknown);
    CHECK(courtyard_contours({poly({{5, 5}})}).unknown);           // a single point
    CHECK(region({rect(0, 0, 2 * mm, 2 * mm), rect(mm, mm, 3 * mm, 3 * mm)}).empty());
}

TEST_CASE("the 5 um shrink and distances", "[courtyard]") {
    const auto r = region({rect(0, 0, mm, 2 * mm)});
    CHECK(r.box().minx == 5000);
    CHECK(r.box().maxy == 2 * mm - 5000);
    CHECK(region({rect(0, 0, mm, 10000)}).empty());
    CHECK_FALSE(region({rect(0, 0, mm, 10002)}).empty());
    CHECK(region(lines({{0, 0}, {mm, 0}, {mm, 8000}, {0, 9000}})).empty());  // as lines too

    SECTION("pairs: touching is 0, a gap must be under the limit") {
        CHECK_FALSE(r.squared_distance(region({rect(mm, 0, 2 * mm, mm)}), 0));
        CHECK_FALSE(r.squared_distance(region({rect(mm, 0, 2 * mm, mm)}), 10000));
        Vec at;
        CHECK(r.squared_distance(region({rect(mm, 0, 2 * mm, mm)}), 10001, &at) == int64_t{10000} * 10000);
        CHECK(at.x == mm - 5000);
        CHECK(r.squared_distance(region({rect(mm - 10000, 0, 2 * mm, mm)}), 0) == 0);
        CHECK_FALSE(r.squared_distance(region({rect(mm - 9999, 0, 2 * mm, mm)}), 0));
        CHECK(r.squared_distance(region({rect(0.4 * mm, 0.4 * mm, 0.6 * mm, 0.6 * mm)}), 0) == 0);  // inside, both ways
        CHECK(region({rect(0.4 * mm, 0.4 * mm, 0.6 * mm, 0.6 * mm)}).squared_distance(r, 0) == 0);
        CHECK_FALSE(r.squared_distance(region({}), 1000));
        // Over 100 mm the distance is measured in floating point: the same answer.
        const auto far = region({rect(151 * mm, 0, 152 * mm, mm)});
        CHECK(r.squared_distance(far, 200000000) == int64_t{150010000} * 150010000);
        CHECK_FALSE(r.squared_distance(far, 150010000));
    }
    SECTION("holes") {
        CHECK(r.squared_distance(P{500000, 500000}, P{500000, 500000}, 1000) == 0);
        CHECK_FALSE(r.squared_distance(P{1495000, 500000}, P{1495000, 900000}, 500000));  // only touches
        CHECK(r.squared_distance(P{1494999, 500000}, P{1494999, 900000}, 500000) == int64_t{499999} * 499999);
        CHECK(r.squared_distance(P{-500000, 500000}, P{1500000, 500000}, 1) == 0);  // a slot right across
    }
    SECTION("a circle") {
        const auto c = region({circle({5 * mm, 5 * mm}, mm)});
        CHECK(c.contains({5.99 * mm, 5 * mm}));
        CHECK_FALSE(c.contains({6 * mm, 5 * mm}));
    }
}

TEST_CASE("the most crossings listed for one courtyard", "[courtyard]") {
    std::vector<FpGraphic> many;  // 150 by 150 lines that cross, each a flat rectangle
    for (int i = 0; i < 75; ++i) {
        many.push_back(rect(-mm, i * 40000 + 1000, 5 * mm, i * 40000 + 21000));
        many.push_back(rect(i * 40000 + 1000, -mm, i * 40000 + 21000, 5 * mm));
    }
    const auto c = courtyard_contours(many);
    CHECK(c.fault == CourtyardFault::Crossing);
    CHECK(c.messages.size() == kMaxCrossings);
}

// What KiCad 10.0.9 finds for a thin courtyard in a square one (pcbnew: 26 of 56 cases overlap).
TEST_CASE("courtyards too thin for KiCad's triangles", "[courtyard]") {
    const CourtyardRegion square = region({rect(-2 * mm, -2 * mm, 3 * mm, 3 * mm)});
    auto hit = [&](const CourtyardRegion& r) {
        const auto a = overlap_of(r, square, 0), b = overlap_of(square, r, 0);
        CHECK(a.known);
        CHECK(a.d2.has_value() == b.d2.has_value());
        return a.d2.has_value();
    };
    for (double h : {1, 5, 20, 31, 32, 40, 50, 51, 60, 100}) {
        INFO("height " << h);
        // Up to 50 nm the two corners at each end become one. Which are left is by the order.
        CHECK(hit(region({rect(0, 0, 2 * mm, 10000 + h)})) == (h >= 32));
        CHECK(hit(region({rect(0, 0, 10000 + h, 2 * mm)})) == (h >= 51));
        CHECK(hit(region({rect(0, 0, 10000 + h, 10000 + h)})) == (h >= 51));
    }
    SECTION("the half that is left") {
        const auto thin = region({rect(0, 0, 2 * mm, 10040)});
        CHECK(overlap_of(thin, region({rect(1.8 * mm, -mm, 1.9 * mm, 10020)}), 0).d2.has_value());
        CHECK_FALSE(overlap_of(thin, region({rect(0.1 * mm, -mm, 0.2 * mm, 10020)}), 0).d2.has_value());
        CHECK(overlap_of(thin, region({rect(0.1 * mm, 20000, 0.2 * mm, mm)}), 100000).d2.has_value());  // a rule's distance
        CHECK_FALSE(overlap_of(thin, region({rect(0, mm, mm, 2 * mm)}), 0).d2.has_value());
    }
    SECTION("two parts, one of them thin") {
        const auto both = region({rect(0, 0, mm, mm), rect(5 * mm, 0, 7 * mm, 10010)});
        CHECK(hit(both));
        const auto by_thin = overlap_of(both, region({rect(5.5 * mm, -mm, 6 * mm, mm)}), 0);
        CHECK(by_thin.known);
        CHECK_FALSE(by_thin.d2);
        CHECK(both.squared_distance(P{6000000, 5005}, P{6000000, 5005}, 100) == 0);  // a hole meets the outline itself
    }
    SECTION("turned, and corners near each other in a wide one") {
        const double c = std::cos(0.3), s = std::sin(0.3);
        auto turned = [&](double t) {
            return region({poly({{0, 0}, {std::round(mm * c), std::round(mm * s)}, {std::round(mm * c - t * s), std::round(mm * s + t * c)}, {std::round(-t * s), std::round(t * c)}})});
        };
        CHECK_FALSE(hit(turned(10010)));
        CHECK(hit(turned(10200)));
        CHECK(hit(region({poly({{0, 0}, {mm, 0}, {mm + 20, 30}, {mm, mm}, {-10, mm + 10}, {0, mm}})})));
    }
    SECTION("a hole, or an outline that crosses itself, with near corners: sure inside, not known at the edge") {
        const auto ring = region({rect(0, 0, 4 * mm, 4 * mm), poly({{mm, mm}, {3 * mm, mm}, {3 * mm, 2 * mm}, {3 * mm, 2 * mm + 20}, {3 * mm, 3 * mm}, {mm, 3 * mm}})});
        const auto tie = region(lines({{0, 0}, {4 * mm, 4 * mm}, {4 * mm, 2 * mm + 20}, {4 * mm, 2 * mm}, {4 * mm, 0}, {0, 4 * mm}}));
        for (const auto& [r, edge] : {std::pair{&ring, 4 * mm - 5000}, std::pair{&tie, 4 * mm}}) {
            CHECK(hit(*r));
            // A square that goes `in` nm into it.
            auto from_right = [&, reg = r, lim = edge](double in) { return overlap_of(*reg, region({rect(lim - 5000 - in, mm, 6 * mm, 2 * mm)}), 0); };
            CHECK(from_right(-250).known);
            CHECK_FALSE(from_right(-250).d2);
            CHECK_FALSE(from_right(50).known);
            CHECK_FALSE(from_right(50).d2);
            CHECK(from_right(250).known);
            CHECK(from_right(250).d2);
        }
    }
}

TEST_CASE("the shrunk area against the distance to the drawn outline", "[courtyard]") {
    // Inside means at least 5 um from the outline. At a corner that points inwards the shifted
    // edges run on to where they meet, at most twice as far away.
    std::mt19937 rng(20261224);
    std::uniform_real_distribution<double> u(0, 1);
    for (int round = 0; round < 60; ++round) {
        std::vector<Vec> pts;
        const int n = 3 + round % 9;
        for (int i = 0; i < n; ++i) {
            const double a = 2 * std::numbers::pi * (i + 0.8 * u(rng)) / n, rad = 20000 + 60000 * u(rng);
            pts.push_back({std::round(rad * std::cos(a)), std::round(rad * std::sin(a))});
        }
        const auto c = courtyard_contours({poly(pts)});
        REQUIRE(c.fault == CourtyardFault::None);
        const CourtyardRegion r(c);
        const Polygon drawn({pts});
        for (int k = 0; k < 400; ++k) {
            const Vec p{160000 * u(rng) - 80000, 160000 * u(rng) - 80000};
            double d = kNoLimit;
            for (std::size_t e = 0; e < drawn.edge_count(); ++e)
                d = std::min(d, closest_point_segment(p, drawn.edge_a(e), drawn.edge_b(e)).dist);
            if (!drawn.contains(p)) d = -d;
            INFO("round " << round << " point " << p.x << " " << p.y << " depth " << d);
            if (r.contains(p)) CHECK(d > 4998);
            else CHECK(d < 10002);
        }
    }
}

TEST_CASE("thin rotated sliver shrinks to empty and concave notches close cleanly", "[courtyard]") {
    // Seed 104060097: a 10.002 um tall polygon rotated by 32.4 deg shrinks to two opposite edges
    // enclosing zero area. Clipper2 discards it, so the courtyard is empty.
    {
        const double ang = -32.4 * std::numbers::pi / 180.0;
        const double ca = std::cos(ang), sa = std::sin(ang);
        auto rot_pt = [&](double x, double y) -> Vec {
            return {67 * mm + std::round(x * ca - y * sa), 75 * mm + std::round(x * sa + y * ca)};
        };
        const auto thin = region({poly({rot_pt(-1976889, -5001), rot_pt(1976889, -5000), rot_pt(1976889, 5001), rot_pt(-1976889, 5000)})});
        CHECK(thin.empty());
        CHECK_FALSE(thin.squared_distance(P{67274139, 74605650}, P{67274139, 74605650}, 300000));
    }
    // Seed 104062042: a concave polygon whose offset notch is narrower than 0.25 nm must not keep
    // dead-end stub edges that break ring closure and make overlap_of unknown.
    {
        const auto ca1 = region({poly({{24230646, 75000000}, {22996345, 76869961}, {21707511, 76065545}, {21111295, 75402767},
                                       {20695861, 73598480}, {22197925, 74021210}, {23544395, 74412231}})});
        const auto cb1 = region({rect(24320645, 75245170, 26829523, 75255250)});
        const CourtyardOverlap ov = overlap_of(ca1, cb1, 250000);
        CHECK(ov.known);
        REQUIRE(ov.d2.has_value());
        CHECK(std::sqrt(static_cast<double>(*ov.d2)) < 250000);
    }
    // Seed 104060488: tangent arc-to-line stadium courtyard offset notch stays closed and known.
    {
        const Vec c{69904484, 75168422};
        const std::vector<FpGraphic> stadium = {
            line(c + Vec{633902, 619650}, c + Vec{-633902, 619650}),
            line(c + Vec{633902, -619650}, c + Vec{-633902, -619650}),
            arc(c + Vec{-633902, -619650}, c + Vec{-1267805, 0}, c + Vec{-633902, 619650}),
            arc(c + Vec{633902, 619650}, c + Vec{1267805, 0}, c + Vec{633902, -619650}),
        };
        const auto cb4 = region(stadium);
        const auto ch4 = region({rect(67014746, 73934313, 68414746, 75334313)});
        const CourtyardOverlap ov = overlap_of(cb4, ch4, 250000);
        CHECK(ov.known);
        REQUIRE(ov.d2.has_value());
        CHECK(std::sqrt(static_cast<double>(*ov.d2)) < 250000);
    }
}
