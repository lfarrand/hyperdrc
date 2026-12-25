// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// The creepage engine on cases with known answers (docs/PLAN.md, item 14): exact to 1 nm.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <numbers>
#include <limits>
#include <random>
#include <stdexcept>

#include "hd/creepage.hpp"
#include "hd/geometry.hpp"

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
    Surface s;
    s.source = {disc(0, 0, 0.5)};
    s.target = {disc(5, 0, 0.5)};
    Result r = shortest(s, 10 * MM);
    REQUIRE(r.found);
    CHECK(std::abs(r.distance - 4 * MM) < kExact);
    CHECK(std::abs(total(r) - r.distance) < kExact);
    // Pads: rectangles 2 mm apart, and a track (capsule) to a pad.
    Surface p;
    p.source = {rect(0, 0, 1, 1)};
    p.target = {rect(3, 0.5, 4, 2)};
    CHECK(std::abs(shortest(p, 10 * MM).distance - 2 * MM) < kExact);
    Surface t;
    t.source = {capsule(0, 0, 0, 10, 0.1)};
    t.target = {rect(1, 4, 2, 6)};
    CHECK(std::abs(shortest(t, 10 * MM).distance - 0.9 * MM) < kExact);
}

TEST_CASE("creepage: the limit cuts the search off", "[creepage]") {
    Surface s;
    s.source = {disc(0, 0, 0.5)};
    s.target = {disc(5, 0, 0.5)};
    CHECK_FALSE(shortest(s, 3.9 * MM).found);
    CHECK(shortest(s, 4 * MM).found);  // exactly at the limit: found
    CHECK_FALSE(shortest(s, -1).found);
    Surface empty;
    empty.source = {disc(0, 0, 1)};
    CHECK_FALSE(shortest(empty, 10 * MM).found);
}

TEST_CASE("creepage: touching and overlapping conductors are 0 apart", "[creepage]") {
    Surface s;
    s.source = {disc(0, 0, 1)};
    s.target = {disc(1.5, 0, 1)};
    CHECK(shortest(s, MM).distance == 0);
    Surface in;
    in.source = {rect(0, 0, 10, 10)};
    in.target = {disc(5, 5, 0.1)};  // inside the pad
    CHECK(shortest(in, MM).distance == 0);
    Surface in2;
    in2.source = {disc(5, 5, 0.1)};
    in2.target = {rect(0, 0, 10, 10)};
    CHECK(shortest(in2, MM).distance == 0);
}

TEST_CASE("creepage: round the end of a slot between two pads", "[creepage]") {
    // Pads at (0, 0) and (10, 0); a 1 mm slot from (5, -3) to (5, 3) between them. The path goes
    // round the slot's end at (5, 3): tangent, arc, tangent.
    Surface s;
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
    Surface m = s;
    m.obstacles = {slot(5, 3, 5, -3, 0.5)};
    CHECK(std::abs(shortest(m, 20 * MM).distance - want) < kExact);
    // A round hole in the way.
    Surface h;
    h.source = {disc(0, 0, 0.5)};
    h.target = {disc(10, 0, 0.5)};
    h.obstacles = {hole(5, 0, 2)};
    const double hw = around_circle({0, 0}, {10 * MM, 0}, {5 * MM, 0}, 2 * MM) - MM;
    CHECK(std::abs(shortest(h, 20 * MM).distance - hw) < kExact);
}

TEST_CASE("creepage: along a slot's side between two slot ends", "[creepage]") {
    // Two holes side by side touching nothing: a long way round both. A horizontal slot from (2,
    // 0) to (8, 0) between pads above and below it: the path goes round one end.
    Surface s;
    s.source = {disc(5, 3, 0.5)};
    s.target = {disc(5, -3, 0.5)};
    s.obstacles = {slot(2, 0, 8, 0, 1)};
    const double want = around_circle({5 * MM, 3 * MM}, {5 * MM, -3 * MM}, {2 * MM, 0}, MM) - MM;
    CHECK(std::abs(shortest(s, 30 * MM).distance - want) < kExact);
    // Two holes making a wall with a gap: the path goes through the gap (straight).
    Surface g;
    g.source = {disc(0, 0, 0.5)};
    g.target = {disc(10, 0, 0.5)};
    g.obstacles = {hole(5, 2.5, 2), hole(5, -2.5, 2)};
    CHECK(std::abs(shortest(g, 30 * MM).distance - 9 * MM) < kExact);
    // Closed up: round the outside of both (the common outer tangent of the two circles).
    Surface w;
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
    Surface s;
    s.source = {disc(0, 0, 0.5)};
    s.target = {disc(10, 0, 0.5)};
    s.obstacles = {cutout({{4, -2}, {6, -2}, {6, 2}, {4, 2}})};
    const double want = std::hypot(4, 2) * MM + 2 * MM + std::hypot(4, 2) * MM - MM;
    CHECK(std::abs(shortest(s, 20 * MM).distance - want) < kExact);
    // An L-shaped board: pads either side of its inner corner at (5, 5).
    Surface l;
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
    Surface s;
    s.source = {disc(0, 0, 0.5)};
    s.target = {disc(10, 0, 0.5)};
    s.bridges = {{capsule(2, 0, 8, 0, 0.25)}};
    CHECK(std::abs(shortest(s, 20 * MM).distance - 2.5 * MM) < kExact);
    // A bridge off to the side isn't used when going straight is shorter.
    Surface side = s;
    side.bridges = {{capsule(2, 6, 8, 6, 0.25)}};
    CHECK(std::abs(shortest(side, 20 * MM).distance - 9 * MM) < kExact);
    // Two bridges in a row, one a pad: both crossed.
    Surface two;
    two.source = {disc(0, 0, 0.5)};
    two.target = {disc(10, 0, 0.5)};
    two.bridges = {{rect(2, -1, 4, 1)}, {disc(6, 0, 1)}};
    CHECK(std::abs(shortest(two, 20 * MM).distance - (1.5 + 1 + 2.5) * MM) < kExact);
    // A bridge on the far side of a slot end: round the slot, then across.
    Surface sb;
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
    Surface s;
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
    Surface s;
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
    Surface s;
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
        Surface s;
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

// ---- Two faces and walls ----

namespace {

Piece on(Piece p, int face) {
    p.face = face;
    return p;
}

std::vector<Vec> square(double x0, double y0, double x1, double y1) {
    return {{x0 * MM, y0 * MM}, {x1 * MM, y0 * MM}, {x1 * MM, y1 * MM}, {x0 * MM, y1 * MM}};
}

// A path that changes face crosses a wall: one step on face kWall, and the faces either side.
bool crosses_wall(const Result& r) {
    for (const Step& s : r.path)
        if (s.face == kWall) return true;
    return false;
}

void continuous(const Result& r) {
    CHECK(std::abs(total(r) - r.distance) < kExact);
    for (std::size_t i = 1; i < r.path.size(); ++i) CHECK(length(r.path[i].from - r.path[i - 1].to) < kExact);
}

}  // namespace

TEST_CASE("creepage: over the board edge to the other face", "[creepage][walls]") {
    // Discs 0.25 mm from the bottom edge, one on each face: to the edge, down the wall, back.
    Surface s;
    s.outline = square(0, 0, 20, 20);
    s.thickness = 1.6 * MM;
    s.source = {disc(10, 0.75, 0.5)};
    s.target = {on(disc(10, 0.75, 0.5), 1)};
    Result r = shortest(s, 10 * MM);
    REQUIRE(r.found);
    CHECK(std::abs(r.distance - (0.25 + 1.6 + 0.25) * MM) < kExact);
    CHECK(crosses_wall(r));
    continuous(r);
    // Offset along the edge: the wall is crossed on the slant. Unfolded, the target lies
    // 0.75 + 1.6 + 0.75 mm from the source across the edge and 4 mm along it.
    s.target = {on(disc(14, 0.75, 0.5), 1)};
    Result o = shortest(s, 10 * MM);
    REQUIRE(o.found);
    CHECK(std::abs(o.distance - (std::hypot(4.0, 0.75 + 1.6 + 0.75) - 1.0) * MM) < kExact);
    continuous(o);
    // A thinner board: shorter.
    s.thickness = 0.8 * MM;
    CHECK(std::abs(shortest(s, 10 * MM).distance - (std::hypot(4.0, 0.75 + 0.8 + 0.75) - 1.0) * MM) < kExact);
}

TEST_CASE("creepage: round a convex corner of the wall", "[creepage][walls]") {
    // Source near the bottom edge, target on the back near the left edge, both 1 mm from the
    // corner. Unrolling the wall round the corner puts the target 2 mm along and
    // 0.05 + T + 0.05 across: shorter than over either edge alone (2.815 mm).
    Surface s;
    s.outline = square(0, 0, 20, 20);
    s.thickness = 1.6 * MM;
    s.source = {disc(1, 0.05, 0)};
    s.target = {on(disc(0.05, 1, 0), 1)};
    Result r = shortest(s, 10 * MM);
    REQUIRE(r.found);
    CHECK(std::abs(r.distance - std::hypot(2.0, 0.05 + 1.6 + 0.05) * MM) < kExact);
    continuous(r);
}

namespace {

// The shortest path from point p on the front through the wall of hole (c, r) to point q on the
// back, by brute force over where it meets the rim on each face: independent of the engine.
double through_hole(Vec p, Vec q, Vec c, double r, double T) {
    auto rim = [&](double a) { return c + Vec{std::cos(a), std::sin(a)} * r; };
    auto visible = [&](Vec from, double& lo, double& hi) {
        const double base = std::atan2(from.y - c.y, from.x - c.x), half = std::acos(r / length(from - c));
        lo = base - half;
        hi = base + half;
    };
    auto cost = [&](double a1, double a2) {
        double da = std::remainder(a2 - a1, 2 * std::numbers::pi);
        return length(rim(a1) - p) + std::hypot(r * da, T) + length(rim(a2) - q);
    };
    double l1, h1, l2, h2;
    visible(p, l1, h1);
    visible(q, l2, h2);
    double best = std::numeric_limits<double>::infinity(), b1 = 0, b2 = 0;
    for (int pass = 0; pass < 3; ++pass) {
        const int n = 600;
        for (int i = 0; i <= n; ++i)
            for (int j = 0; j <= n; ++j) {
                const double a1 = l1 + (h1 - l1) * i / n, a2 = l2 + (h2 - l2) * j / n;
                if (const double v = cost(a1, a2); v < best) {
                    best = v;
                    b1 = a1;
                    b2 = a2;
                }
            }
        const double w1 = 2 * (h1 - l1) / n, w2 = 2 * (h2 - l2) / n;
        l1 = std::max(l1, b1 - w1);
        h1 = std::min(h1, b1 + w1);
        l2 = std::max(l2, b2 - w2);
        h2 = std::min(h2, b2 + w2);
    }
    return best;
}

}  // namespace

TEST_CASE("creepage: through an unplated hole's wall", "[creepage][walls]") {
    Surface s;
    s.outline = square(-20, -20, 20, 20);
    s.thickness = 1.6 * MM;
    s.obstacles = {hole(0, 0, 1)};
    // Both on the same side of the hole: to the rim, straight down the wall, back.
    s.source = {disc(-3, 0, 0.5)};
    s.target = {on(disc(-3, 0, 0.5), 1)};
    Result r = shortest(s, 10 * MM);
    REQUIRE(r.found);
    CHECK(std::abs(r.distance - (2 * 1.5 + 1.6) * MM) < kExact);
    CHECK(crosses_wall(r));
    continuous(r);
    // On opposite sides: round the wall on a helix. Far shorter than over the board edge.
    s.target = {on(disc(3, 0, 0.5), 1)};
    Result o = shortest(s, 10 * MM);
    REQUIRE(o.found);
    const double want = through_hole({-3 * MM, 0}, {3 * MM, 0}, {0, 0}, 1 * MM, 1.6 * MM) - 1.0 * MM;
    CHECK(std::abs(o.distance - want) < kExact);
    continuous(o);
    // Off the axis too: no symmetry to lean on.
    s.source = {disc(-2, 2.5, 0.25)};
    s.target = {on(disc(2.5, -1, 0.25), 1)};
    Result a = shortest(s, 12 * MM);
    REQUIRE(a.found);
    const double wa = through_hole({-2 * MM, 2.5 * MM}, {2.5 * MM, -1 * MM}, {0, 0}, 1 * MM, 1.6 * MM) - 0.5 * MM;
    CHECK(std::abs(a.distance - wa) < kExact);
}

TEST_CASE("creepage: down a slot's straight wall", "[creepage][walls]") {
    // A slot's left side runs along x = -0.5. The target is on the back 3 mm further up:
    // unfolded across the side it lies 1.5 + T + 1.5 mm away across and 3 mm along.
    Surface s;
    s.outline = square(-20, -20, 20, 20);
    s.thickness = 1.6 * MM;
    s.obstacles = {slot(0, -5, 0, 5, 0.5)};
    s.source = {disc(-2, 0, 0.5)};
    s.target = {on(disc(-2, 3, 0.5), 1)};
    Result r = shortest(s, 10 * MM);
    REQUIRE(r.found);
    CHECK(std::abs(r.distance - (std::hypot(3.0, 1.5 + 1.6 + 1.5) - 1.0) * MM) < kExact);
    continuous(r);
    // A cutout's wall works the same way.
    Surface c = s;
    c.obstacles = {cutout({{-0.5, -5}, {0.5, -5}, {0.5, 5}, {-0.5, 5}})};
    CHECK(std::abs(shortest(c, 10 * MM).distance - (std::hypot(3.0, 1.5 + 1.6 + 1.5) - 1.0) * MM) < kExact);
}

TEST_CASE("creepage: a conductor on both faces carries the path through the board", "[creepage][walls]") {
    Surface s;
    s.outline = square(-20, -20, 20, 20);
    s.thickness = 1.6 * MM;
    s.source = {disc(0, 0, 0.5)};
    s.target = {on(disc(10, 0, 0.5), 1)};
    s.bridges = {{disc(5, 0, 0.5), on(disc(5, 0, 0.5), 1)}};  // a via
    Result r = shortest(s, 12 * MM);
    REQUIRE(r.found);
    CHECK(std::abs(r.distance - 8 * MM) < kExact);
    CHECK_FALSE(crosses_wall(r));
    // The same place, but two different conductors: no way through there, and the board edge is
    // far away.
    s.bridges = {{disc(5, 0, 0.5)}, {on(disc(5, 0, 0.5), 1)}};
    CHECK_FALSE(shortest(s, 12 * MM).found);
    // The source itself on both faces (a plated pad): straight to the target on the back.
    Surface p;
    p.thickness = 1.6 * MM;
    p.source = {disc(0, 0, 0.5), on(disc(0, 0, 0.5), 1)};
    p.target = {on(disc(10, 0, 0.5), 1)};
    CHECK(std::abs(shortest(p, 12 * MM).distance - 9 * MM) < kExact);
}

TEST_CASE("creepage: the raster checker's calibration cases", "[creepage][walls]") {
    // tests/test_creepage6.py in docs/research/mps-switching-cell, re-derived: a 30 mm board
    // (the raster's 600 cells of 0.05 mm, less a 0.25 mm border), 2.5 mm thick, 2 mm pads.
    const double T = 2.5;
    Surface base;
    base.outline = square(0.25, 0.25, 29.75, 29.75);
    base.thickness = T * MM;
    // Plain gap: 10 mm.
    Surface s = base;
    s.source = {rect(5, 14, 7, 16)};
    s.target = {rect(17, 14, 19, 16)};
    CHECK(std::abs(shortest(s, 11 * MM).distance - 10 * MM) < kExact);
    // Diagonal: corner to corner, 8 mm by 5 mm.
    Surface d = base;
    d.source = {rect(5, 14, 7, 16)};
    d.target = {rect(15, 21, 17, 23)};
    CHECK(std::abs(shortest(d, 11 * MM).distance - std::hypot(8.0, 5.0) * MM) < kExact);
    // A 1 mm by 10 mm slot across the straight line: corner, slot end, across it, corner.
    Surface sl = s;
    sl.obstacles = {cutout({{11.5, 10}, {12.5, 10}, {12.5, 20}, {11.5, 20}})};
    CHECK(std::abs(shortest(sl, 20 * MM).distance - (2 * std::hypot(4.5, 4.0) + 1.0) * MM) < kExact);
    // Over the board edge: 0.25 mm to the edge, down the wall, 0.25 mm back.
    Surface e = base;
    e.source = {rect(5, 0.5, 7, 1.5)};
    e.target = {on(rect(5, 0.5, 7, 1.5), 1)};
    CHECK(std::abs(shortest(e, 11 * MM).distance - (0.25 + T + 0.25) * MM) < kExact);
    // Floating copper bridges 4 mm of the 10 mm gap.
    Surface f = s;
    f.bridges = {{rect(10, 14, 14, 16)}};
    CHECK(std::abs(shortest(f, 11 * MM).distance - 6 * MM) < kExact);
    // A 23 mm floating conductor between pads 31 mm apart can't hide the two 4 mm gaps.
    Surface lng = base;
    lng.source = {rect(1, 14, 3, 16)};
    lng.target = {rect(26, 14, 28, 16)};  // 23 mm apart, so 4 + 4 mm either side of a 15 mm conductor
    lng.bridges = {{rect(7, 14.5, 22, 15.5)}};
    CHECK(std::abs(shortest(lng, 11 * MM).distance - 8 * MM) < kExact);
    // A plated pad on both faces between a front pad and a back pad: 3 mm and 3 mm.
    Surface th = base;
    th.source = {rect(5, 14, 7, 16)};
    th.target = {on(rect(15, 14, 17, 16), 1)};
    th.bridges = {{rect(10, 14.5, 12, 15.5), on(rect(10, 14.5, 12, 15.5), 1)}};
    CHECK(std::abs(shortest(th, 11 * MM).distance - 6 * MM) < kExact);
    // An unplated 1 mm hole between a front pad and a back pad: to the hole, through its wall
    // and on, far less than round the board edge.
    Surface h = base;
    h.obstacles = {hole(15, 15, 0.5)};
    h.source = {rect(12.5, 14, 13.5, 16)};
    h.target = {on(rect(16.5, 14, 17.5, 16), 1)};
    Result rh = shortest(h, 11 * MM);
    REQUIRE(rh.found);
    CHECK(rh.distance > (1.0 + T) * MM);
    CHECK(rh.distance < (1.0 + T + 3.5) * MM);
}

TEST_CASE("creepage: bad input is rejected, not taken as no path", "[creepage][walls]") {
    Surface s;
    s.source = {disc(0, 0, 0.5)};
    s.target = {on(disc(5, 0, 0.5), 2)};
    CHECK_THROWS_AS(shortest(s, 10 * MM), std::invalid_argument);
    s.target = {};
    s.source = {on(disc(0, 0, 0.5), -1)};
    CHECK_THROWS_AS(shortest(s, 10 * MM), std::invalid_argument);
    Surface t;
    t.source = {disc(0, 0, 0.5)};
    t.target = {disc(5, 0, 0.5)};
    t.thickness = -1;
    CHECK_THROWS_AS(shortest(t, 10 * MM), std::invalid_argument);
    t.thickness = std::numeric_limits<double>::quiet_NaN();
    CHECK_THROWS_AS(shortest(t, 10 * MM), std::invalid_argument);
}

TEST_CASE("creepage: round a hole on one face, then over the edge, or down its wall", "[creepage][walls]") {
    // A hole sits between the source and the bottom edge. Two ways to the target on the back:
    // wrap the hole on the front and go over the edge (unfolded, the target lies at
    // (0, -T - 0.5)), or go down the hole's own wall on a helix. Both computed independently;
    // the helix is shorter here (6.53 mm against 8.37 mm).
    Surface s;
    s.outline = square(-20, 0, 20, 20);
    s.thickness = 1.6 * MM;
    s.obstacles = {hole(0, 3, 1),
                   // Not obstacles: ignored, not walls.
                   Obstacle{{5 * MM, 5 * MM}, {5 * MM, 5 * MM}, 0, {}}, Obstacle{{}, {}, 0, {{1 * MM, 1 * MM}, {2 * MM, 2 * MM}}}};
    s.source = {disc(0, 6, 0)};
    s.target = {on(disc(0, 0.5, 0), 1)};
    Result r = shortest(s, 12 * MM);
    REQUIRE(r.found);
    const double edge = around_circle({0, 6 * MM}, {0, -(1.6 + 0.5) * MM}, {0, 3 * MM}, 1 * MM);
    const double helix = through_hole({0, 6 * MM}, {0, 0.5 * MM}, {0, 3 * MM}, 1 * MM, 1.6 * MM);
    CHECK(helix < edge - MM);
    CHECK(std::abs(r.distance - std::min(edge, helix)) < kExact);
    CHECK(crosses_wall(r));
    continuous(r);
    // A thicker board makes both longer; the engine still takes the shorter.
    s.thickness = 4 * MM;
    const double edge4 = around_circle({0, 6 * MM}, {0, -(4 + 0.5) * MM}, {0, 3 * MM}, 1 * MM);
    const double helix4 = through_hole({0, 6 * MM}, {0, 0.5 * MM}, {0, 3 * MM}, 1 * MM, 4 * MM);
    CHECK(std::abs(shortest(s, 20 * MM).distance - std::min(edge4, helix4)) < kExact);
}

TEST_CASE("creepage: barriers block paths and aren't turned round", "[creepage]") {
    // KiCad's model: a track's centre line between the conductors may not be crossed or touched,
    // and the path may not bend round its ends.
    Surface s;
    s.source = {disc(0, 0, 0.5)};
    s.target = {disc(10, 0, 0.5)};
    s.barriers = {{{5 * MM, -1 * MM}, {5 * MM, 1 * MM}}};
    CHECK_FALSE(shortest(s, 30 * MM).found);
    // A cutout corner beyond the barrier's end lets it through.
    s.obstacles = {cutout({{4, 2}, {6, 2}, {6, 3}, {4, 3}})};
    Result r = shortest(s, 30 * MM);
    REQUIRE(r.found);
    CHECK(r.distance > 9 * MM);
    // Touching counts: a barrier ending exactly on the straight line blocks it too.
    Surface t;
    t.source = {disc(0, 0, 0.5)};
    t.target = {disc(10, 0, 0.5)};
    t.barriers = {{{5 * MM, 0}, {5 * MM, 3 * MM}}};
    CHECK_FALSE(shortest(t, 30 * MM).found);
    t.barriers = {{{5 * MM, 0.01 * MM}, {5 * MM, 3 * MM}}};
    CHECK(shortest(t, 30 * MM).distance == Approx(9 * MM).margin(kExact));
}

TEST_CASE("creepage: in KiCad's model barriers don't block steps along the board's edge", "[creepage]") {
    // Two conductors on either side of a cutout, above it, and a barrier across the way: over the
    // cutout's lower side, where the path only goes from corner to corner.
    Surface s;
    s.kicad = true;
    s.source = {disc(-3, 2, 0.5)};
    s.target = {disc(3, 2, 0.5)};
    s.obstacles = {cutout({{-1, -1}, {1, -1}, {1, 9}, {-1, 9}})};
    const double open = shortest(s, 30 * MM).distance;
    CHECK(open == Approx((2 * (std::hypot(2.0, 3.0) - 0.5) + 2) * MM).margin(2));
    s.barriers = {{{0, 0}, {0, -4 * MM}}};
    const Result r = shortest(s, 30 * MM);
    REQUIRE(r.found);
    CHECK(r.distance == open);
    // Between conductors and the edge they do.
    s.barriers = {{{-2 * MM, -4 * MM}, {-2 * MM, 1.9 * MM}}, {{-2 * MM, 1.8 * MM}, {-2 * MM, 20 * MM}}};
    CHECK_FALSE(shortest(s, 30 * MM).found);
    // The same past a round hole: its tangents to a corner and to another hole.
    Surface h;
    h.kicad = true;
    h.source = {disc(0, 0, 0.5)};
    h.target = {disc(12, 0, 0.5)};
    h.obstacles = {hole(3, 0, 1), hole(9, 0, 1)};
    const double two = shortest(h, 30 * MM).distance;
    h.barriers = {{{6 * MM, -5 * MM}, {6 * MM, 5 * MM}}};
    const Result past = shortest(h, 30 * MM);
    REQUIRE(past.found);
    CHECK(past.distance == two);
}

TEST_CASE("creepage: the pieces the path starts and ends on", "[creepage]") {
    Surface s;
    s.source = {disc(0, 20, 0.5), disc(0, 0, 0.5), disc(0, 0.2, 0.5)};  // the last two equally near
    s.target = {disc(30, 0, 0.5), disc(10, 0, 0.5)};
    Result r = shortest(s, 30 * MM);
    REQUIRE(r.found);
    CHECK(r.distance == Approx(9 * MM).margin(kExact));
    CHECK(r.source_piece == 1);
    CHECK(r.target_piece == 1);
    // A polygon piece holds the start when the path leaves from inside it.
    Surface p;
    p.source = {disc(50, 50, 0.5), rect(-1, -1, 1, 1)};
    p.target = {disc(5, 0, 0.5)};
    Result q = shortest(p, 30 * MM);
    REQUIRE(q.found);
    CHECK(q.source_piece == 1);
    CHECK(q.target_piece == 0);
    // Not found: no pieces.
    Surface far;
    far.source = {disc(0, 0, 0.5)};
    far.target = {disc(100, 0, 0.5)};
    Result n = shortest(far, 10 * MM);
    CHECK(n.source_piece == -1);
    CHECK(n.target_piece == -1);
}

TEST_CASE("creepage: copper far from every other conductor is left out", "[creepage]") {
    // A big polygon (a zone fill) with a pad of another net in a hole near one edge: only its
    // near edges take part, and the answer is the same as with all of them.
    Surface s;
    s.source = {Piece{{}, {}, 0, {{0, 0}, {100 * MM, 0}, {100 * MM, 100 * MM}, {0, 100 * MM}}, 0}};
    s.target = {disc(50, -3, 0.5)};
    Result r = shortest(s, 5 * MM);
    REQUIRE(r.found);
    CHECK(r.distance == Approx(2.5 * MM).margin(kExact));
    // Inside the polygon, far from its edges: 0, though every edge is left out.
    Surface in;
    in.source = s.source;
    in.target = {disc(50, 50, 0.5)};
    Result i = shortest(in, 1 * MM);
    REQUIRE(i.found);
    CHECK(i.distance == 0);
}

TEST_CASE("creepage: a network answers like single searches", "[creepage]") {
    // Three conductors on one board with a slot and a hole: each pair through the network is the
    // same as shortest() with the third as a bridge.
    Surface body;
    body.outline = square(0, 0, 30, 20);
    body.obstacles = {slot(10, 2, 10, 12, 0.5), hole(20, 8, 1)};
    body.thickness = 1.6 * MM;
    std::vector<std::vector<Piece>> cs = {{disc(5, 5, 0.5)}, {disc(15, 5, 0.5), Piece{{15 * MM, 5 * MM}, {15 * MM, 5 * MM}, 0.5 * MM, {}, 1}},
                                          {rect(24, 4, 26, 10)}, {}};
    creep::Network net(body, cs, 25 * MM);
    for (std::size_t a = 0; a < 3; ++a)
        for (std::size_t b = 0; b < 3; ++b) {
            if (a == b) continue;
            Surface s = body;
            s.source = cs[a];
            s.target = cs[b];
            for (std::size_t c = 0; c < 3; ++c)
                if (c != a && c != b) s.bridges.push_back(cs[c]);
            INFO(a << " to " << b);
            const Result one = shortest(s, 25 * MM);
            const Result many = net.shortest(a, b, 25 * MM);
            REQUIRE(one.found == many.found);
            CHECK(std::abs(one.distance - many.distance) < kExact);
            CHECK(many.source_piece >= 0);
            CHECK(many.target_piece >= 0);
            // A smaller limit cuts the search off.
            CHECK_FALSE(net.shortest(a, b, many.distance - 1000).found);
            // Without bridges: as shortest() with the two alone.
            Surface two = s;
            two.bridges.clear();
            const Result lone = shortest(two, 25 * MM);
            const Result apart = net.shortest(a, b, 25 * MM, false);
            REQUIRE(lone.found == apart.found);
            CHECK(std::abs(lone.distance - apart.distance) < kExact);
            CHECK(apart.distance >= many.distance - kExact);
        }
    // One search to many: as each alone, in the order asked, with the bad ones unanswered.
    for (bool bridges : {true, false}) {
        const std::vector<std::pair<std::size_t, double>> targets = {{2, 25 * MM}, {1, 25 * MM}, {1, 1000}, {0, 25 * MM}, {9, MM}, {3, MM}, {2, -1}};
        const std::vector<Result> many = net.shortest(0, targets, bridges);
        REQUIRE(many.size() == targets.size());
        for (std::size_t k = 0; k < targets.size(); ++k) {
            INFO(k << (bridges ? " with bridges" : " without"));
            const Result one = net.shortest(0, targets[k].first, targets[k].second, bridges);
            REQUIRE(one.found == many[k].found);
            CHECK(one.distance == many[k].distance);
            CHECK(one.path.size() == many[k].path.size());
            CHECK(one.target_piece == many[k].target_piece);
        }
        CHECK(many[0].found);
        CHECK_FALSE(many[2].found);
        CHECK_FALSE(many[3].found);
    }
    // Built for KiCad's searches of some pairs only: the same answers for those, and no others.
    {
        creep::Network only(body, cs, 25 * MM, {{2, 0}, {0, 1}, {0, 1}});
        for (std::size_t b : {1u, 2u}) {
            const Result x = only.shortest(0, b, 25 * MM, false), y = net.shortest(0, b, 25 * MM, false);
            REQUIRE(x.found == y.found);
            CHECK(x.distance == y.distance);
            CHECK(x.path.size() == y.path.size());
        }
        CHECK(only.shortest(2, 0, 25 * MM, false).found == net.shortest(2, 0, 25 * MM, false).found);
        CHECK_THROWS_AS(only.shortest(0, 1, 25 * MM, true), std::logic_error);
        CHECK_THROWS_AS(only.shortest(1, 2, 25 * MM, false), std::logic_error);
        CHECK_FALSE(only.shortest(0, 9, 25 * MM, false).found);  // not a search at all
    }
    CHECK(net.shortest(9, {{1, MM}}).size() == 1);
    CHECK_FALSE(net.shortest(9, {{1, MM}})[0].found);
    // Not searches: the same conductor, one out of range, an empty one, a bad limit.
    CHECK_FALSE(net.shortest(0, 0, 25 * MM).found);
    CHECK_FALSE(net.shortest(0, 9, 25 * MM).found);
    CHECK_FALSE(net.shortest(0, 3, 25 * MM).found);
    CHECK_FALSE(net.shortest(0, 1, -1).found);
    // Bad input is rejected, as by shortest().
    Surface bad = body;
    bad.thickness = -1;
    CHECK_THROWS_AS(creep::Network(bad, cs, MM), std::invalid_argument);
    CHECK_THROWS_AS(creep::Network(body, {{on(disc(0, 0, 1), 3)}}, MM), std::invalid_argument);
    CHECK_THROWS_AS(creep::Network(body, {{on(disc(0, 0, 1), 3)}}, -1), std::invalid_argument);
}

TEST_CASE("creepage: copper filled to the board edge crosses the wall", "[creepage]") {
    // A filled polygon on each face along the left edge: over the wall, the thickness. The
    // polygons' boxes meet the edge's, so their insides count at the wall's ends.
    Surface s;
    s.outline = square(0, 0, 30, 20);
    s.thickness = 1.6 * MM;
    s.source = {rect(0, 2, 4, 6)};
    s.target = {on(rect(0, 2, 4, 6), 1)};
    const Result r = shortest(s, 5 * MM);
    REQUIRE(r.found);
    CHECK(std::abs(r.distance - 1.6 * MM) < kExact);
    // Shifted along the edge: over the wall on the diagonal of the gap.
    s.target = {on(rect(0, 9, 4, 12), 1)};
    const Result d = shortest(s, 5 * MM);
    REQUIRE(d.found);
    CHECK(std::abs(d.distance - std::hypot(3 * MM, 1.6 * MM)) < kExact);
    // Through a network, the same.
    creep::Network net(s, {s.source, s.target}, 5 * MM);
    CHECK(std::abs(net.shortest(0, 1, 5 * MM).distance - d.distance) < kExact);
}

// ---- Cases found in review (pull request #16) ----

TEST_CASE("creepage: the witness is on the face the path runs on", "[creepage][review]") {
    // The source has copper at one place on both faces; the target is on the back. The path
    // runs on the back, so the back piece is the start whichever comes first.
    for (int front_first = 0; front_first < 2; ++front_first) {
        INFO(front_first);
        Surface s;
        Piece front = disc(10, 15, 0.5), back = disc(10, 15, 0.5), far = disc(15, 15, 0.5);
        back.face = far.face = 1;
        s.outline = {{0, 0}, {40 * MM, 0}, {40 * MM, 30 * MM}, {0, 30 * MM}};
        s.thickness = 1.6 * MM;
        s.source = front_first ? std::vector<Piece>{front, back} : std::vector<Piece>{back, front};
        s.target = {far};
        Result r = shortest(s, 10 * MM);
        REQUIRE(r.found);
        CHECK(r.distance == Approx(4 * MM).margin(kExact));
        CHECK(s.source[static_cast<std::size_t>(r.source_piece)].face == 1);
        CHECK(r.target_piece == 0);
        // The same through a network, and with the two ends swapped.
        Network net(s, {s.source, s.target}, 10 * MM);
        Result n = net.shortest(0, 1, 10 * MM);
        REQUIRE(n.found);
        CHECK(s.source[static_cast<std::size_t>(n.source_piece)].face == 1);
        Result back_again = net.shortest(1, 0, 10 * MM);
        REQUIRE(back_again.found);
        CHECK(s.source[static_cast<std::size_t>(back_again.target_piece)].face == 1);
    }
    // Copper at the board's rim, straight over the wall: the path's first step is the wall, and
    // the face is the one opposite the step after it.
    Surface w;
    w.outline = {{0, 0}, {40 * MM, 0}, {40 * MM, 30 * MM}, {0, 30 * MM}};
    w.thickness = 1 * MM;
    Piece rim_front = rect(-1, 10, 1, 20), rim_back = rect(-1, 10, 1, 20), inland = disc(4, 15, 0.5);
    rim_back.face = inland.face = 1;
    w.source = {rim_back, rim_front};
    w.target = {inland};
    Result direct = shortest(w, 10 * MM);
    REQUIRE(direct.found);
    CHECK(direct.distance == Approx(2.5 * MM).margin(kExact));  // on the back, 1 to 3.5
    CHECK(direct.source_piece == 0);
    // Only the front copper: down the wall at the rim (1 mm), then 3.5 mm along the back. The
    // path's first step is the wall itself.
    w.source = {rim_front};
    Result over = shortest(w, 10 * MM);
    REQUIRE(over.found);
    CHECK(over.distance == Approx(4.5 * MM).margin(kExact));
    CHECK(over.path.front().face == kWall);
    CHECK(over.source_piece == 0);
}

TEST_CASE("creepage: over a wall, a conductor of several pieces is as near as its nearest pair", "[creepage][walls][review]") {
    // The distance to a conductor is the least over its pieces, which is not convex along the
    // wall. Against every pair of single pieces (each convex, so exact), on boards whose copper
    // is all on the board: near an edge, an unplated hole and a slot.
    std::mt19937 rng(20261119);
    std::uniform_real_distribution<double> u(0, 1);
    int found = 0, over_wall = 0;
    for (int it = 0; it < 150; ++it) {
        Surface s;
        s.outline = {{0, 0}, {30 * MM, 0}, {30 * MM, 30 * MM}, {0, 30 * MM}};
        s.thickness = (it % 3 == 0 ? 0.4 : 1.6) * MM;
        if (it % 4 == 0) s.obstacles.push_back(hole(15, 15, 2));
        if (it % 5 == 0) s.obstacles.push_back(slot(8, 20, 14, 20, 1));
        auto on_board = [&](Vec v, double r) {
            if (v.x - r < 0.05 * MM || v.y - r < 0.05 * MM || v.x + r > 29.95 * MM || v.y + r > 29.95 * MM) return false;
            for (const auto& o : s.obstacles)
                if (closest_point_segment(v, o.a, o.b).dist < o.r + r + 0.05 * MM) return false;
            return true;
        };
        auto piece = [&](int face) {
            Piece p;
            double x = u(rng) * 30 * MM, y = u(rng) * 30 * MM;
            const unsigned kind = rng() % 3;
            if (rng() % 2) x = u(rng) * 4 * MM;
            else y = u(rng) * 4 * MM;
            if (it % 4 == 0 && rng() % 2) {
                x = (11 + u(rng) * 8) * MM;
                y = (11 + u(rng) * 8) * MM;
            }
            if (kind == 0) {
                p.a = p.b = {x, y};
                p.r = (0.1 + u(rng) * 0.5) * MM;
            } else if (kind == 1) {
                p.a = {x, y};
                p.b = {x + (u(rng) - 0.5) * 4 * MM, y + (u(rng) - 0.5) * 4 * MM};
                p.r = (0.1 + u(rng) * 0.3) * MM;
            } else {
                const double w = (0.5 + u(rng) * 2) * MM;
                p.poly = {{x, y}, {x + w, y + 0.2 * w}, {x + 0.3 * w, y + w}};
            }
            bool good = true;
            if (!p.poly.empty()) {
                for (std::size_t i = 0; i < 3; ++i) good = good && on_board(p.poly[i], 0) && on_board((p.poly[i] + p.poly[(i + 1) % 3]) * 0.5, 0);
            } else {
                for (int k = 0; k <= 8; ++k) good = good && on_board(p.a + (p.b - p.a) * (k / 8.0), p.r);
            }
            if (!good) {
                p.poly.clear();
                p.a = p.b = {(1 + u(rng) * 2) * MM, (1 + u(rng) * 2) * MM};
                p.r = 0.2 * MM;
            }
            p.face = face;
            return p;
        };
        const unsigned na = 1 + rng() % 4, nb = 1 + rng() % 4;
        for (unsigned i = 0; i < na; ++i) s.source.push_back(piece(0));
        for (unsigned i = 0; i < nb; ++i) s.target.push_back(piece(1));
        const double limit = 10 * MM;
        const Result r = shortest(s, limit);
        double best = std::numeric_limits<double>::infinity();
        for (const auto& a : s.source)
            for (const auto& b : s.target) {
                Surface t = s;
                t.source = {a};
                t.target = {b};
                if (const Result q = shortest(t, limit); q.found) best = std::min(best, q.distance);
            }
        INFO("case " << it << ": " << na << " and " << nb << " pieces");
        REQUIRE(r.found == std::isfinite(best));
        if (!r.found) continue;
        CHECK(r.distance == Approx(best).margin(kExact));
        ++found;
        for (const auto& st : r.path) over_wall += st.face == kWall;
    }
    CHECK(found > 100);       // the cases do reach each other,
    CHECK(over_wall > 100);   // and across a wall
}

TEST_CASE("creepage: over a wall into copper that reaches the rim", "[creepage][walls][review]") {
    // The target is a polygon lying over the edge between x = 8 and 12, and a far disc. From a
    // point at x = 10 on the other face the way is straight down the wall into the polygon.
    Surface s;
    s.outline = {{0, 0}, {30 * MM, 0}, {30 * MM, 30 * MM}, {0, 30 * MM}};
    s.thickness = 1.6 * MM;
    Piece poly = rect(8, -1, 12, 2), far_disc = disc(25, 3, 0.5);
    poly.face = far_disc.face = 1;
    s.source = {disc(10, 3, 0.5), disc(25, 20, 0.5)};
    s.target = {far_disc, poly};
    Result r = shortest(s, 10 * MM);
    REQUIRE(r.found);
    CHECK(r.distance == Approx((2.5 + 1.6) * MM).margin(kExact));
    CHECK(r.target_piece == 1);
    // The same round an unplated hole: a polygon that reaches the hole's rim on the back.
    Surface h;
    h.outline = s.outline;
    h.thickness = 1.6 * MM;
    h.obstacles.push_back(hole(15, 15, 2));
    Piece at_rim = rect(16.5, 14, 19, 16), away = disc(15, 25, 0.5);
    at_rim.face = away.face = 1;
    h.source = {disc(21, 15, 0.5), disc(3, 3, 0.5)};
    h.target = {away, at_rim};
    Result q = shortest(h, 12 * MM);
    REQUIRE(q.found);
    // On the front to the rim at (17, 15), 3.5 mm, then down the wall into the copper there.
    CHECK(q.distance == Approx((3.5 + 1.6) * MM).margin(kExact));
    CHECK(q.target_piece == 1);
}

TEST_CASE("physical grooves: the full gap counts and the threshold is strict", "[creepage][groove]") {
    Surface s;
    s.source = {disc(0, 0, 0.5)};
    s.target = {disc(10, 0, 0.5)};
    const double around = around_circle({0, 0}, {10 * MM, 0}, {5 * MM, 3 * MM}, 0.5 * MM) - MM;
    for (bool oval : {true, false}) {
        s.obstacles = {oval ? slot(5, -3, 5, 3, 0.5) : cutout({{4.5, -3}, {5.5, -3}, {5.5, 3}, {4.5, 3}})};
        for (double x : {0., MM - 1, MM, MM + 1}) {
            CAPTURE(oval, x);
            s.min_groove_width = x;
            const double want = x > MM ? 9 * MM : oval ? around : 2 * std::hypot(4.5, 3.) * MM;
            const Result r = shortest(s, 20 * MM);
            REQUIRE(r.found);
            CHECK_FALSE(r.grooves_unchecked);
            CHECK(std::abs(r.distance - want) < kExact);
            CHECK(std::abs(total(r) - want) < kExact);
            CHECK_FALSE(shortest(s, want - 1).found);
            Network net(s, {s.source, s.target}, 20 * MM);
            CHECK_FALSE(net.grooves_unchecked());
            CHECK(std::abs(net.shortest(0, 1, want).distance - want) < kExact);
        }
    }
    // The bridge applies to the width normal to the slot. This path is oblique.
    s.target = {disc(10, 4, 0.5)};
    s.obstacles = {slot(3, -4, 3, 4, 0.5), hole(7, 2.8, 0.5)};
    CHECK(std::abs(shortest(s, 20 * MM).distance - (std::hypot(10., 4.) - 1) * MM) < kExact);
    s.obstacles.push_back(slot(5, -4, 5, 4, 1));
    CHECK_FALSE(shortest(s, 10 * MM).found);
}

TEST_CASE("physical grooves: a V has an insulating link at the tip", "[creepage][groove]") {
    Surface s;
    // A 6 mm mouth at y=0, tip at y=4. A 1.5 mm link cuts off the
    // last 1 mm of depth. From each lip the remaining side is 3.75 mm.
    s.source = {disc(-3, 0, 0)};
    s.target = {disc(3, 0, 0)};
    for (bool open : {true, false}) {
        if (open)
            s.outline = cutout({{-6, 0}, {-3, 0}, {0, 4}, {3, 0}, {6, 0}, {6, 8}, {-6, 8}}).poly;
        else {
            s.outline.clear();
            // Put the conductors just below the mouth. Otherwise a path
            // can follow the base of the closed triangle.
            s.obstacles = {cutout({{0, 4}, {-3, -4}, {3, -4}})};
            s.source = {disc(-3, 1, 0)};
            s.target = {disc(3, 1, 0)};
        }
        for (int reverse = 0; reverse < 2; ++reverse) {
            auto& p = open ? s.outline : s.obstacles[0].poly;
            std::reverse(p.begin(), p.end());
            s.min_groove_width = 1.5 * MM;
            const double want = (open ? 9 : 2 * std::hypot(2.25, 1.) + 1.5) * MM;
            const Result r = shortest(s, 12 * MM);
            REQUIRE(r.found);
            CHECK_FALSE(r.grooves_unchecked);
            CHECK(std::abs(r.distance - want) < kExact);
            REQUIRE(r.path.size() == 3);
            CHECK(std::abs(r.path[1].length - 1.5 * MM) < kExact);
            CHECK(std::abs(r.path[1].from.y - (open ? 3 : 2) * MM) < kExact);
            s.min_groove_width = 7 * MM;
            CHECK(std::abs(shortest(s, 7 * MM).distance - 6 * MM) < kExact);
        }
    }
}

TEST_CASE("physical grooves: retain the original wall between faces", "[creepage][groove]") {
    Surface s;
    s.source = {disc(-2, 0, 0)};
    s.target = s.source;
    s.target[0].face = 1;
    s.thickness = 1.6 * MM;
    s.min_groove_width = 1.5 * MM;
    s.obstacles = {slot(0, -3, 0, 3, 0.5)};
    // 1.5 mm to the wall, 1.6 mm down it, 1.5 mm back.
    CHECK(std::abs(shortest(s, 5 * MM).distance - 4.6 * MM) < kExact);
}

TEST_CASE("physical grooves: an open slot can straddle the start of the outline", "[creepage][groove]") {
    Surface s;
    s.source = {disc(-2, 1, 0)};
    s.target = {disc(2, 1, 0)};
    s.outline = cutout({{0.5, 3}, {0.5, 0}, {4, 0}, {4, 5}, {-4, 5}, {-4, 0}, {-0.5, 0}, {-0.5, 3}}).poly;
    s.min_groove_width = MM;
    CHECK(std::abs(shortest(s, 8 * MM).distance - 6 * MM) < kExact);
    s.min_groove_width += 1;
    CHECK(std::abs(shortest(s, 8 * MM).distance - 4 * MM) < kExact);
    s.kicad = true;
    CHECK(std::abs(shortest(s, 8 * MM).distance - 6 * MM) < kExact);
}

TEST_CASE("physical grooves: an asymmetric V can use a lip as one end of the link", "[creepage][groove]") {
    Surface s;
    // Arms of lengths 1 and 4 at arccos(0.6) = 53.13 degrees (< 80 deg):
    // tip at (0, 4), left at (0, 3), right at (3.2, 1.6).
    // With X = 1 mm, a = 1 / sqrt(0.8) > 1, so the link starts at the short
    // lip (0, 3) and meets the long arm at distance 0.6 + 0.6 = 1.2 from the tip.
    // Remaining long arm is 2.8 mm, total path 1.0 + 2.8 = 3.8 mm.
    s.outline = cutout({{-2, 3}, {0, 3}, {0, 4}, {3.2, 1.6}, {6, 1.6}, {6, 7}, {-2, 7}}).poly;
    s.source = {disc(0, 3, 0)};
    s.target = {disc(3.2, 1.6, 0)};
    s.min_groove_width = MM;
    for (int order = 0; order < 2; ++order) {
        const Result r = shortest(s, 6 * MM);
        REQUIRE(r.found);
        CHECK_FALSE(r.grooves_unchecked);
        CHECK(std::abs(r.distance - 3.8 * MM) < kExact);
        std::reverse(s.outline.begin(), s.outline.end());
    }
}

TEST_CASE("physical grooves: IEC 60664-1 bridges V-grooves only below 80 degrees", "[creepage][groove]") {
    auto corner = [](double deg, double arm, double x) {
        const double rad = deg * std::numbers::pi / 180.0;
        const Vec left{0, 0};
        const Vec tip{0, arm};
        const Vec right{arm * std::sin(rad), arm - arm * std::cos(rad)};
        Surface s;
        s.outline = cutout({{-4, 0}, {left.x, left.y}, {tip.x, tip.y}, {right.x, right.y},
                            {right.x + 4, right.y}, {right.x + 4, arm + 5}, {-4, arm + 5}}).poly;
        s.source = {disc(left.x, left.y, 0)};
        s.target = {disc(right.x, right.y, 0)};
        s.min_groove_width = x;
        return shortest(s, (2 * arm + 1) * MM);
    };
    // 79 degrees (< 80 deg): bridged by link of length X = 1.5 mm.
    const double rad79 = 79.0 * std::numbers::pi / 180.0;
    const double cut79 = 1.5 / (2 * std::sin(rad79 / 2));
    const double want79 = (2 * (4.0 - cut79) + 1.5) * MM;
    const Result r79 = corner(79.0, 4.0, 1.5 * MM);
    REQUIRE(r79.found);
    CHECK_FALSE(r79.grooves_unchecked);
    CHECK(std::abs(r79.distance - want79) < kExact);
    // 80 degrees: not bridged (full contour 8 mm).
    const Result r80 = corner(80.0, 4.0, 1.5 * MM);
    REQUIRE(r80.found);
    CHECK_FALSE(r80.grooves_unchecked);
    CHECK(std::abs(r80.distance - 8.0 * MM) < kExact);
    // 90 degrees L-board corner: not bridged even when mouth <= X.
    const Result r90 = corner(90.0, 1.0, 2.0 * MM);
    REQUIRE(r90.found);
    CHECK_FALSE(r90.grooves_unchecked);
    CHECK(std::abs(r90.distance - 2.0 * MM) < kExact);
}

TEST_CASE("physical grooves: triangular cutouts are order-independent and check width first", "[creepage][groove]") {
    // Narrow triangle: altitude 0.6 mm < X = 1.0 mm, even though shortest side is > 5 mm.
    {
        Surface s;
        s.source = {disc(0, -1, 0)};
        s.target = {disc(0, 1, 0)};
        s.min_groove_width = MM;
        std::vector<Vec> tri = cutout({{-5, -0.3}, {5, -0.3}, {0, 0.3}}).poly;
        for (int rot = 0; rot < 3; ++rot) {
            s.obstacles = {{Vec{}, Vec{}, 0, tri}};
            const Result r = shortest(s, 10 * MM);
            REQUIRE(r.found);
            CHECK_FALSE(r.grooves_unchecked);
            CHECK(std::abs(r.distance - 2.0 * MM) < kExact);
            std::rotate(tri.begin(), tri.begin() + 1, tri.end());
        }
    }
    // Wider triangle: all 3 cyclic rotations and reversals bridge every < 80 deg corner identically.
    {
        Surface s;
        s.source = {disc(-3, 1, 0)};
        s.target = {disc(3, 1, 0)};
        s.min_groove_width = 1.5 * MM;
        const double want = (2 * std::hypot(2.25, 1.) + 1.5) * MM;
        std::vector<Vec> tri = cutout({{0, 4}, {-3, -4}, {3, -4}}).poly;
        for (int rev = 0; rev < 2; ++rev) {
            for (int rot = 0; rot < 3; ++rot) {
                s.obstacles = {{Vec{}, Vec{}, 0, tri}};
                const Result r = shortest(s, 12 * MM);
                REQUIRE(r.found);
                CHECK_FALSE(r.grooves_unchecked);
                CHECK(std::abs(r.distance - want) < kExact);
                std::rotate(tri.begin(), tri.begin() + 1, tri.end());
            }
            std::reverse(tri.begin(), tri.end());
        }
    }
    // Right triangle (90-45-45): 90 deg corner stays unbridged while both 45 deg corners bridge.
    {
        Surface s;
        // Legs of length 6 mm: altitudes 6, 6, 3*sqrt(2)=4.243 >= X=1 mm.
        // At 45 deg corners, cut = 1 / (2*sin(22.5 deg)) = 1.30656 mm; 2*cut < 6 mm.
        // Path from (2, -1) to (-1, 2) must go around the unbridged 90 deg corner at (0, 0):
        // (2, -1) -> (0, 0) -> (-1, 2), distance = 2*sqrt(5).
        s.source = {disc(2, -1, 0)};
        s.target = {disc(-1, 2, 0)};
        s.min_groove_width = MM;
        std::vector<Vec> tri = cutout({{0, 0}, {6, 0}, {0, 6}}).poly;
        for (int rot = 0; rot < 3; ++rot) {
            s.obstacles = {{Vec{}, Vec{}, 0, tri}};
            const Result r = shortest(s, 10 * MM);
            REQUIRE(r.found);
            CHECK_FALSE(r.grooves_unchecked);
            CHECK(std::abs(r.distance - 2 * std::hypot(2., 1.) * MM) < kExact);
            std::rotate(tri.begin(), tri.begin() + 1, tri.end());
        }
    }
    // Wider triangle where adjacent < 80 deg corner cuts overlap: fail closed for all 3 rotations.
    {
        Surface s;
        s.source = {disc(-2, 0, 0)};
        s.target = {disc(2, 0, 0)};
        s.min_groove_width = MM;
        // Equilateral triangle of side 1.5 mm: altitude = 1.299 mm >= 1.0 mm, cut = 1.0 mm, 1+1 > 1.5.
        const double h = 1.5 * std::sqrt(3.0) / 2.0;
        std::vector<Vec> tri = cutout({{-0.75, -h / 3}, {0.75, -h / 3}, {0, 2 * h / 3}}).poly;
        for (int rot = 0; rot < 3; ++rot) {
            s.obstacles = {{Vec{}, Vec{}, 0, tri}};
            CHECK(shortest(s, 10 * MM).grooves_unchecked);
            std::rotate(tri.begin(), tri.begin() + 1, tri.end());
        }
    }
}

TEST_CASE("physical grooves: report profiles that cannot be measured", "[creepage][groove]") {
    Surface s;
    s.source = {disc(-5, 0, 0)};
    s.target = {disc(5, 0, 0)};
    s.min_groove_width = 0.5 * MM;
    // 5-vertex cutout: unchecked.
    s.obstacles = {cutout({{-1, -2}, {1, -2}, {2, 0}, {1, 2}, {-1, 2}})};
    CHECK(shortest(s, 20 * MM).grooves_unchecked);
    Network net(s, {s.source, s.target}, 20 * MM);
    CHECK(net.grooves_unchecked());
    CHECK(net.shortest(0, 1, 20 * MM).grooves_unchecked);
    // Skewed parallelogram 4-vertex cutout: opposite edges parallel but not perpendicular -> unchecked.
    s.obstacles = {cutout({{-1, -2}, {1, -2}, {2, 2}, {0, 2}})};
    CHECK(shortest(s, 20 * MM).grooves_unchecked);
    // Complex notch in outline: unchecked.
    s.obstacles.clear();
    s.outline = cutout({{-6, -4}, {-2, -4}, {-1, 1}, {1, 1}, {2, -4}, {6, -4}, {6, 4}, {-6, 4}}).poly;
    CHECK(shortest(s, 20 * MM).grooves_unchecked);
    // Open U-slot with non-perpendicular mouth (staggered lips): unchecked.
    s.outline = cutout({{-4, 0}, {-0.5, 0}, {-0.5, 3}, {0.5, 3}, {0.5, 1}, {4, 1}, {4, 5}, {-4, 5}}).poly;
    CHECK(shortest(s, 20 * MM).grooves_unchecked);
    // Open U-slot with non-perpendicular bottom (slanted bottom): unchecked.
    s.outline = cutout({{-4, 0}, {-0.5, 0}, {-0.5, 3}, {0.5, 2}, {0.5, 0}, {4, 0}, {4, 5}, {-4, 5}}).poly;
    CHECK(shortest(s, 20 * MM).grooves_unchecked);
}

TEST_CASE("physical grooves: a split side does not change the width", "[creepage][groove]") {
    Surface s;
    s.source = {disc(-3, 0, 0)};
    s.target = {disc(3, 0, 0)};
    // Each wall consists of two pieces. A repeated corner closes the polygon.
    s.obstacles = {cutout({{-0.5, -2}, {-0.5, 0}, {-0.5, 2}, {0.5, 2}, {0.5, 0}, {0.5, -2}, {-0.5, -2}})};
    s.obstacles[0].r = 4 * MM;  // ignored for a polygon
    s.min_groove_width = MM;
    auto r = shortest(s, 10 * MM);
    CHECK_FALSE(r.grooves_unchecked);
    CHECK(std::abs(r.distance - (2 * std::hypot(2.5, 2.) + 1) * MM) < kExact);
    s.min_groove_width += 1;
    CHECK(std::abs(shortest(s, 10 * MM).distance - 6 * MM) < kExact);
}

TEST_CASE("creepage: exact BoundaryRun arcs for outlines and cutouts", "[creepage][walls][arcs]") {
    constexpr double kPi = std::numbers::pi;
    constexpr double kHalf = kPi / 2;
    auto pt = [](Vec c, double r, double a) { return Vec{c.x + r * std::cos(a), c.y + r * std::sin(a)}; };

    // 1. Circular outer outline via 4 quadrant BoundaryRuns: single-face and two-sided over-wall.
    {
        Surface s;
        const Vec c{20 * MM, 20 * MM};
        const double R = 15 * MM;
        for (int k = 0; k < 4; ++k) {
            const double a0 = k * kHalf;
            s.outline_runs.push_back({true, pt(c, R, a0), pt(c, R, a0 + kHalf), c, R, a0, kHalf});
        }
        s.thickness = 1.6 * MM;
        s.source = {disc(33, 20, 0.5)};  // 2 mm from rim (35, 20), copper edge at 33.5 -> 1.5 mm to rim
        s.target = {on(disc(33, 20, 0.5), 1)};
        Result r = shortest(s, 10 * MM);
        REQUIRE(r.found);
        CHECK(r.distance == Approx((1.5 + 1.6 + 1.5) * MM).margin(kExact));
        continuous(r);
    }

    // 2. Concave circular notch in outer outline (CW arc curving into board, plus sharp corners).
    {
        Surface s;
        // Board 0..40 x 0..30 with a semicircular bite of radius 5 mm centred at (20, 0) into y > 0.
        const Vec c{20 * MM, 0};
        const double R = 5 * MM;
        s.outline_runs.push_back({false, {0, 0}, {15 * MM, 0}});
        // CW arc from pi down to pi/2 and pi/2 down to 0? Wait: y-down, (20, +5) is at angle +pi/2!
        // From (15, 0) [angle pi] to (20, 5) [angle pi/2] to (25, 0) [angle 0]: turn = -pi/2 each.
        s.outline_runs.push_back({true, {15 * MM, 0}, {20 * MM, 5 * MM}, c, R, kPi, -kHalf});
        s.outline_runs.push_back({true, {20 * MM, 5 * MM}, {25 * MM, 0}, c, R, kHalf, -kHalf});
        s.outline_runs.push_back({false, {25 * MM, 0}, {40 * MM, 0}});
        s.outline_runs.push_back({false, {40 * MM, 0}, {40 * MM, 30 * MM}});
        s.outline_runs.push_back({false, {40 * MM, 30 * MM}, {0, 30 * MM}});
        s.outline_runs.push_back({false, {0, 30 * MM}, {0, 0}});
        s.thickness = 1.6 * MM;
        // Pads at (10, 2) and (30, 2): straight path crosses the notch; must wrap around the arc!
        s.source = {disc(10, 2, 0.0)};
        s.target = {disc(30, 2, 0.0)};
        Result r = shortest(s, 40 * MM);
        REQUIRE(r.found);
        const double d = std::hypot(10.0, 2.0);
        const double tan_len = std::sqrt(d * d - 25.0);
        const double base_ang = std::atan2(2.0, 10.0);
        const double tan_ang = std::acos(5.0 / d);
        const double arc_span = kPi - 2.0 * (base_ang + tan_ang);
        const double expected = (2.0 * tan_len + 5.0 * arc_span) * MM;
        CHECK(r.distance == Approx(expected).margin(kExact));
        continuous(r);
    }

    // 3. D-shaped cutout (sharp corner joining straight edge to semicircular arc) via Obstacle::runs.
    {
        Surface s;
        s.outline = square(0, 0, 40, 40);
        s.thickness = 1.6 * MM;
        Obstacle ob;
        const Vec c{20 * MM, 20 * MM};
        const double R = 4 * MM;
        // Straight left side x = 20, y = 16..24; right semicircle from (20, 24) [pi/2] to (20, 16) [-pi/2].
        ob.runs.push_back({false, {20 * MM, 16 * MM}, {20 * MM, 24 * MM}});
        ob.runs.push_back({true, {20 * MM, 24 * MM}, {24 * MM, 20 * MM}, c, R, kHalf, -kHalf});
        ob.runs.push_back({true, {24 * MM, 20 * MM}, {20 * MM, 16 * MM}, c, R, 0, -kHalf});
        s.obstacles.push_back(ob);
        // Source left of straight edge, target below-right of arc: path turns at sharp corner (20, 16)
        // then hugs the semicircle!
        s.source = {disc(15, 20, 0.0)};
        s.target = {disc(28, 22, 0.0)};
        Result r = shortest(s, 40 * MM);
        REQUIRE(r.found);
        CHECK(r.distance > std::hypot(13.0, 2.0) * MM);
        CHECK(r.distance < 20.0 * MM);
        continuous(r);
    }

    // 4. Rounded-end stadium cutout via Obstacle::runs: two-sided wall crossing uses exact CW/CCW arcs.
    {
        Surface s;
        s.outline = square(0, 0, 60, 60);
        s.thickness = 1.6 * MM;
        Obstacle ob;
        const double R = 4 * MM;
        ob.runs.push_back({false, {25 * MM, 26 * MM}, {35 * MM, 26 * MM}});
        ob.runs.push_back({true, {35 * MM, 26 * MM}, {39 * MM, 30 * MM}, {35 * MM, 30 * MM}, R, -kHalf, kHalf});
        ob.runs.push_back({true, {39 * MM, 30 * MM}, {35 * MM, 34 * MM}, {35 * MM, 30 * MM}, R, 0, kHalf});
        ob.runs.push_back({false, {35 * MM, 34 * MM}, {25 * MM, 34 * MM}});
        ob.runs.push_back({true, {25 * MM, 34 * MM}, {21 * MM, 30 * MM}, {25 * MM, 30 * MM}, R, kHalf, kHalf});
        ob.runs.push_back({true, {21 * MM, 30 * MM}, {25 * MM, 26 * MM}, {25 * MM, 30 * MM}, R, kPi, kHalf});
        s.obstacles.push_back(ob);
        // Front right of right semicircle, back right of right semicircle: straight through the curved wall.
        s.source = {disc(41, 30, 0.5)};       // 1.5 mm from (39, 30)
        s.target = {on(disc(41, 30, 0.5), 1)};
        Result r = shortest(s, 10 * MM);
        REQUIRE(r.found);
        CHECK(r.distance == Approx((1.5 + 1.6 + 1.5) * MM).margin(kExact));
        continuous(r);
    }
}

TEST_CASE("creepage: overlapping obstacles block interior arcs, vertices, and mid-air walls", "[creepage][walls][overlap]") {
    constexpr double kHalf = std::numbers::pi / 2;

    // 1. Circle overlapped by a narrow tall rectangle: arc along circle cannot cut through rect.
    {
        Surface s;
        s.outline = square(0, 0, 40, 40);
        s.thickness = 1.6 * MM;
        s.obstacles.push_back(hole(20, 20, 6));
        s.obstacles.push_back(Obstacle{{}, {}, 0, square(19, 8, 21, 32)});
        s.source = {disc(10, 20, 0.5)};
        s.target = {disc(30, 20, 0.5)};
        Result r = shortest(s, 60 * MM);
        REQUIRE(r.found);
        // Around the top of rect (19, 8)-(21, 8): 2 * (hypot(9, 12) - 0.5) + 2 = 31.0 mm.
        CHECK(r.distance == Approx(31.0 * MM).margin(kExact));
        continuous(r);
    }

    // 2. Circle overlapped by another circle and by a curved Obstacle::runs cutout.
    {
        Surface s;
        s.outline = square(0, 0, 40, 40);
        s.thickness = 1.6 * MM;
        s.obstacles.push_back(hole(20, 20, 6));
        Obstacle ob;
        const Vec c{20 * MM, 14 * MM};
        const double R = 2.5 * MM;
        for (int k = 0; k < 4; ++k) {
            const double a0 = k * kHalf;
            ob.runs.push_back({true, {c.x + R * std::cos(a0), c.y + R * std::sin(a0)},
                               {c.x + R * std::cos(a0 + kHalf), c.y + R * std::sin(a0 + kHalf)}, c, R, a0, kHalf});
        }
        s.obstacles.push_back(ob);
        s.obstacles.push_back(hole(20, 26, 2.5));
        s.source = {disc(10, 20, 0.5)};
        s.target = {disc(30, 20, 0.5)};
        Result r = shortest(s, 60 * MM);
        REQUIRE(r.found);
        // Must go outside the top circle (radius 2.5 at y=14 -> y=11.5), not through circle (20,20) at y=14!
        CHECK(r.distance > 23.0 * MM);
        continuous(r);
    }

    // 3. Two-sided board with overlapping curved obstacles: wall crossing through overlap is blocked,
    //    and Network reports overlap_walls_unchecked() > 0 (fail-closed).
    {
        Surface body;
        body.outline = square(0, 0, 40, 40);
        body.thickness = 1.6 * MM;
        body.obstacles.push_back(hole(20, 17, 4));
        body.obstacles.push_back(hole(20, 23, 4));
        std::vector<std::vector<Piece>> conds = {{disc(12, 20, 0.5)}, {on(disc(28, 20, 0.5), 1)}};
        Network net(body, conds, 60 * MM);
        CHECK(net.overlap_walls_unchecked() > 0);
        Result r = net.shortest(0, 1, 60 * MM);
        REQUIRE(r.found);
        // Cannot shortcut straight across y=20 inside the overlap of both holes (15 + 1.6 = 16.6 mm).
        CHECK(r.distance > 19.0 * MM);
        continuous(r);
    }
}
