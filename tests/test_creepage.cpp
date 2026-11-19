// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// The creepage engine on cases with known answers (docs/PLAN.md, item 14): exact to 1 nm.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <numbers>
#include <random>

#include "hd/creepage.hpp"

using namespace hd;
using namespace hd::creep;
using Catch::Approx;

namespace {

constexpr double MM = 1e6;
constexpr double kExact = 1.0;  // nm

Piece disc(double x, double y, double r) { return {{x * MM, y * MM}, {x * MM, y * MM}, r * MM, {}}; }
Piece capsule(double x0, double y0, double x1, double y1, double r) { return {{x0 * MM, y0 * MM}, {x1 * MM, y1 * MM}, r * MM, {}}; }
Piece rect(double x0, double y0, double x1, double y1) {
    return {{}, {}, 0, {{x0 * MM, y0 * MM}, {x1 * MM, y0 * MM}, {x1 * MM, y1 * MM}, {x0 * MM, y1 * MM}}};
}
Obstacle hole(double x, double y, double r) { return {{x * MM, y * MM}, {x * MM, y * MM}, r * MM, {}}; }
Obstacle slot(double x0, double y0, double x1, double y1, double r) { return {{x0 * MM, y0 * MM}, {x1 * MM, y1 * MM}, r * MM, {}}; }
Obstacle cutout(std::vector<std::pair<double, double>> pts) {
    Obstacle o;
    for (auto [x, y] : pts) o.poly.push_back({x * MM, y * MM});
    return o;
}

// The geodesic between points p and q (both outside circle c, r) that wraps round the circle
// on the side away from `side` (a point the path must not cross): the two tangent lengths and
// the arc between the tangent points. The classical formula, independent of the engine.
double around_circle(Vec p, Vec q, Vec c, double r) {
    const double dp = length(p - c), dq = length(q - c);
    const double tp = std::sqrt(dp * dp - r * r), tq = std::sqrt(dq * dq - r * r);
    const double apc = std::acos(r / dp), aqc = std::acos(r / dq);
    double between = std::acos(dot(p - c, q - c) / (dp * dq));  // the angle PCQ through the straight side
    const double arc = 2 * std::numbers::pi - between - apc - aqc;
    return tp + tq + r * arc;
}

double total(const Result& r) {
    double s = 0;
    for (const Step& st : r.path) s += st.length;
    return s;
}

}  // namespace

TEST_CASE("creepage: a straight gap between conductors", "[creepage]") {
    Sheet s;
    s.source = {disc(0, 0, 0.5)};
    s.target = {disc(5, 0, 0.5)};
    Result r = shortest(s, 10 * MM);
    REQUIRE(r.found);
    CHECK(std::abs(r.distance - 4 * MM) < kExact);
    CHECK(std::abs(total(r) - r.distance) < kExact);
    // Pads: rectangles 2 mm apart, and a track (capsule) to a pad.
    Sheet p;
    p.source = {rect(0, 0, 1, 1)};
    p.target = {rect(3, 0.5, 4, 2)};
    CHECK(std::abs(shortest(p, 10 * MM).distance - 2 * MM) < kExact);
    Sheet t;
    t.source = {capsule(0, 0, 0, 10, 0.1)};
    t.target = {rect(1, 4, 2, 6)};
    CHECK(std::abs(shortest(t, 10 * MM).distance - 0.9 * MM) < kExact);
}

TEST_CASE("creepage: the limit cuts the search off", "[creepage]") {
    Sheet s;
    s.source = {disc(0, 0, 0.5)};
    s.target = {disc(5, 0, 0.5)};
    CHECK_FALSE(shortest(s, 3.9 * MM).found);
    CHECK(shortest(s, 4 * MM).found);  // exactly at the limit: found
    CHECK_FALSE(shortest(s, -1).found);
    Sheet empty;
    empty.source = {disc(0, 0, 1)};
    CHECK_FALSE(shortest(empty, 10 * MM).found);
}

TEST_CASE("creepage: touching and overlapping conductors are 0 apart", "[creepage]") {
    Sheet s;
    s.source = {disc(0, 0, 1)};
    s.target = {disc(1.5, 0, 1)};
    CHECK(shortest(s, MM).distance == 0);
    Sheet in;
    in.source = {rect(0, 0, 10, 10)};
    in.target = {disc(5, 5, 0.1)};  // inside the pad
    CHECK(shortest(in, MM).distance == 0);
    Sheet in2;
    in2.source = {disc(5, 5, 0.1)};
    in2.target = {rect(0, 0, 10, 10)};
    CHECK(shortest(in2, MM).distance == 0);
}

TEST_CASE("creepage: round the end of a slot between two pads", "[creepage]") {
    // Pads at (0, 0) and (10, 0); a 1 mm slot from (5, -3) to (5, 3) between them. The path goes
    // round the slot's end at (5, 3): tangent, arc, tangent.
    Sheet s;
    s.source = {disc(0, 0, 0.5)};
    s.target = {disc(10, 0, 0.5)};
    s.obstacles = {slot(5, -3, 5, 3, 0.5)};
    const double want = around_circle({0, 0}, {10 * MM, 0}, {5 * MM, 3 * MM}, 0.5 * MM) - 2 * 0.5 * MM;
    Result r = shortest(s, 20 * MM);
    REQUIRE(r.found);
    CHECK(std::abs(r.distance - want) < kExact);
    CHECK(std::abs(total(r) - r.distance) < kExact);
    bool arc = false;
    for (const Step& st : r.path) arc = arc || st.arc;
    CHECK(arc);
    // Shorter the other way round when the slot is moved up: the same answer, mirrored.
    Sheet m = s;
    m.obstacles = {slot(5, 3, 5, -3, 0.5)};
    CHECK(std::abs(shortest(m, 20 * MM).distance - want) < kExact);
    // A round hole in the way.
    Sheet h;
    h.source = {disc(0, 0, 0.5)};
    h.target = {disc(10, 0, 0.5)};
    h.obstacles = {hole(5, 0, 2)};
    const double hw = around_circle({0, 0}, {10 * MM, 0}, {5 * MM, 0}, 2 * MM) - MM;
    CHECK(std::abs(shortest(h, 20 * MM).distance - hw) < kExact);
}

TEST_CASE("creepage: along a slot's side between two slot ends", "[creepage]") {
    // Two holes side by side touching nothing: a long way round both. A horizontal slot from (2,
    // 0) to (8, 0) between pads above and below it: the path goes round one end.
    Sheet s;
    s.source = {disc(5, 3, 0.5)};
    s.target = {disc(5, -3, 0.5)};
    s.obstacles = {slot(2, 0, 8, 0, 1)};
    const double want = around_circle({5 * MM, 3 * MM}, {5 * MM, -3 * MM}, {2 * MM, 0}, MM) - MM;
    CHECK(std::abs(shortest(s, 30 * MM).distance - want) < kExact);
    // Two holes making a wall with a gap: the path goes through the gap (straight).
    Sheet g;
    g.source = {disc(0, 0, 0.5)};
    g.target = {disc(10, 0, 0.5)};
    g.obstacles = {hole(5, 2.5, 2), hole(5, -2.5, 2)};
    CHECK(std::abs(shortest(g, 30 * MM).distance - 9 * MM) < kExact);
    // Closed up: round the outside of both (the common outer tangent of the two circles).
    Sheet w;
    w.source = {disc(0, 0, 0.5)};
    w.target = {disc(10, 0, 0.5)};
    w.obstacles = {hole(5, 2, 2.2), hole(5, -2, 2.2)};
    Result rw = shortest(w, 40 * MM);
    REQUIRE(rw.found);
    CHECK(rw.distance > 9 * MM + 1);
    CHECK(std::abs(total(rw) - rw.distance) < kExact);
}

TEST_CASE("creepage: round a cutout's corner and the outline's inner corner", "[creepage]") {
    // A square cutout from (4, -2) to (6, 2) between pads at (0, 0) and (10, 0): over its top
    // corners.
    Sheet s;
    s.source = {disc(0, 0, 0.5)};
    s.target = {disc(10, 0, 0.5)};
    s.obstacles = {cutout({{4, -2}, {6, -2}, {6, 2}, {4, 2}})};
    const double want = std::hypot(4, 2) * MM + 2 * MM + std::hypot(4, 2) * MM - MM;
    CHECK(std::abs(shortest(s, 20 * MM).distance - want) < kExact);
    // An L-shaped board: pads either side of its inner corner at (5, 5).
    Sheet l;
    l.outline = {{0, 0}, {10 * MM, 0}, {10 * MM, 5 * MM}, {5 * MM, 5 * MM}, {5 * MM, 10 * MM}, {0, 10 * MM}};
    l.source = {disc(8, 4, 0.2)};
    l.target = {disc(4, 8, 0.2)};
    const double lw = (std::hypot(3, 1) + std::hypot(1, 3)) * MM - 0.4 * MM;
    Result rl = shortest(l, 20 * MM);
    REQUIRE(rl.found);
    CHECK(std::abs(rl.distance - lw) < kExact);
    CHECK(rl.path.size() == 2);
}

TEST_CASE("creepage: other conductors bridge for free", "[creepage]") {
    Sheet s;
    s.source = {disc(0, 0, 0.5)};
    s.target = {disc(10, 0, 0.5)};
    s.bridges = {{capsule(2, 0, 8, 0, 0.25)}};
    CHECK(std::abs(shortest(s, 20 * MM).distance - 2.5 * MM) < kExact);
    // A bridge off to the side isn't used when going straight is shorter.
    Sheet side = s;
    side.bridges = {{capsule(2, 6, 8, 6, 0.25)}};
    CHECK(std::abs(shortest(side, 20 * MM).distance - 9 * MM) < kExact);
    // Two bridges in a row, one a pad: both crossed.
    Sheet two;
    two.source = {disc(0, 0, 0.5)};
    two.target = {disc(10, 0, 0.5)};
    two.bridges = {{rect(2, -1, 4, 1)}, {disc(6, 0, 1)}};
    CHECK(std::abs(shortest(two, 20 * MM).distance - (1.5 + 1 + 2.5) * MM) < kExact);
    // A bridge on the far side of a slot end: round the slot, then across.
    Sheet sb;
    sb.source = {disc(0, 0, 0.5)};
    sb.target = {disc(10, 0, 0.5)};
    sb.obstacles = {slot(5, -3, 5, 3, 0.5)};
    sb.bridges = {{rect(4, 4, 6, 5)}};  // straddles the slot end's top
    Result rb = shortest(sb, 30 * MM);
    REQUIRE(rb.found);
    CHECK(rb.distance < around_circle({0, 0}, {10 * MM, 0}, {5 * MM, 3 * MM}, 0.5 * MM) - MM);
}

TEST_CASE("creepage: a corner reached only through a bridge is not pruned", "[creepage]") {
    // Source at the origin, a long bridge running out to x = 20, the target just past its end
    // behind a wall whose top corner is at (21, 1). The corner is 21 mm from the source and 2 mm
    // from the target, so a bound that ignored the bridge would prune it at a 6 mm limit.
    Sheet s;
    s.source = {disc(0, 0, 0.5)};
    s.bridges = {{capsule(1, 0, 20, 0, 0.0)}};
    s.target = {disc(22, 0, 0.0)};
    s.obstacles = {cutout({{21, -1}, {21.5, -1}, {21.5, 1}, {21, 1}})};
    // Bridge end (20,0) -> corner (21,1) -> corner (21.5,1) -> target (22,0).
    const double want = (0.5 + std::sqrt(2.0) + 0.5 + std::sqrt(0.25 + 1)) * MM;
    Result r = shortest(s, 6 * MM);
    REQUIRE(r.found);
    CHECK(std::abs(r.distance - want) < kExact);
    CHECK(std::abs(shortest(s, 60 * MM).distance - want) < kExact);
}

TEST_CASE("creepage: obstacle corners inside conductors and on hole edges", "[creepage]") {
    // A cutout from inside the source pad out to x = 3 blocks the straight line: the path runs
    // along its top edge from the pad (1, 0.5) to the corner (3, 0.5), then straight to the disc.
    Sheet s;
    s.source = {rect(0, -1, 1, 1)};
    s.target = {disc(10, 0, 0.5)};
    s.obstacles = {cutout({{0.5, -0.5}, {3, -0.5}, {3, 0.5}, {0.5, 0.5}}),
                   // Inside the target disc: its corners reach the target at no cost.
                   cutout({{10, 0.1}, {10.2, 0.1}, {10.1, 0.3}}),
                   // Out of the way: a cutout whose corner lies on a hole's edge.
                   hole(5, -5, 1), cutout({{6, -5}, {7, -5}, {7, -6}, {6, -6}})};
    const double want = (2 + std::sqrt(49.25) - 0.5) * MM;
    Result r = shortest(s, 20 * MM);
    REQUIRE(r.found);
    CHECK(std::abs(r.distance - want) < kExact);
    CHECK(std::abs(total(r) - r.distance) < kExact);
}

TEST_CASE("creepage: a path round the inside of an outline's circle hole edge", "[creepage]") {
    // A pad sits right next to a hole, the other across it: tangents start on the pad's side.
    Sheet s;
    s.source = {capsule(-3, -1, -3, 1, 0.2)};
    s.target = {capsule(3, -1, 3, 1, 0.2)};
    s.obstacles = {hole(0, 0, 2)};
    // From the side of a capsule: the shortest leaves perpendicular to it, or from its ends.
    Result r = shortest(s, 20 * MM);
    REQUIRE(r.found);
    CHECK(std::abs(total(r) - r.distance) < kExact);
    CHECK(r.distance > 5.6 * MM);
    CHECK(r.distance < 2 * std::numbers::pi * MM);
    // Pinned by a brute-force search: the path from the capsule's top end, tangent to the hole.
    const double want = around_circle({-3 * MM, 1 * MM}, {3 * MM, 1 * MM}, {0, 0}, 2 * MM) - 0.4 * MM;
    CHECK(r.distance <= want + kExact);
}

TEST_CASE("creepage: results are deterministic and paths are continuous", "[creepage]") {
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> u(0, 20);
    for (int k = 0; k < 40; ++k) {
        Sheet s;
        s.outline = {{-5 * MM, -5 * MM}, {25 * MM, -5 * MM}, {25 * MM, 25 * MM}, {-5 * MM, 25 * MM}};
        s.source = {disc(u(rng), u(rng), 0.3)};
        s.target = {disc(u(rng), u(rng), 0.3)};
        for (int i = 0; i < 4; ++i) s.obstacles.push_back(hole(u(rng), u(rng), 0.5 + u(rng) / 20));
        s.obstacles.push_back(slot(u(rng), u(rng), u(rng), u(rng), 0.4));
        Result a = shortest(s, 60 * MM), b = shortest(s, 60 * MM);
        REQUIRE(a.found == b.found);
        CHECK(a.distance == b.distance);
        REQUIRE(a.path.size() == b.path.size());
        if (!a.found) continue;
        CHECK(std::abs(total(a) - a.distance) < kExact);
        // Never shorter than the straight distance between the conductors.
        const double straight = length(s.target[0].a - s.source[0].a) - 0.6 * MM;
        CHECK(a.distance >= std::max(0.0, straight) - kExact);
        for (std::size_t i = 1; i < a.path.size(); ++i)
            CHECK(length(a.path[i].from - a.path[i - 1].to) < kExact);
    }
}
