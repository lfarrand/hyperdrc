// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Where KiCad 10.0.9's Collide puts its point (src/kicad_collide.hpp), each answer worked by hand
// from libs/kimath/src/geometry/shape_collisions.cpp.
#include <catch2/catch_test_macros.hpp>

#include "../src/kicad_collide.hpp"

using namespace hd::kicad_int;

namespace {
constexpr std::int64_t mm = 1000000;
std::optional<Collision> hit(const Solid& a, const Solid& b, std::int64_t clearance) { return collide({a}, {b}, clearance); }
void check(const std::optional<Collision>& c, std::int64_t actual, P at) {
    REQUIRE(c);
    CHECK(c->actual == actual);
    CHECK(c->at == at);
}
std::vector<P> square(std::int64_t x0, std::int64_t y0, std::int64_t x1, std::int64_t y1) { return {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}; }
}  // namespace

TEST_CASE("kicad_collide: the point of one segment nearest another", "[kicad_collide]") {
    CHECK(nearest_point({0, 0}, {10, 0}, {5, -5}, {5, 5}) == P{5, 0});  // they cross
    CHECK(nearest_point({0, 0}, {10, 0}, {0, 3}, {10, 3}) == P{0, 0});  // parallel: its own start
    CHECK(nearest_point({0, 0}, {10, 0}, {4, 3}, {4, 9}) == P{4, 0});   // the other's start
    CHECK(nearest_point({0, 0}, {10, 0}, {4, 9}, {4, 3}) == P{4, 0});   // the other's end
    CHECK(nearest_point({0, 0}, {10, 0}, {12, 0}, {20, 0}) == P{10, 0});
}

TEST_CASE("kicad_collide: two tracks, and the order of the two", "[kicad_collide]") {
    const Solid low = Solid::segment({0, 0}, {10 * mm, 0}, 200000), high = Solid::segment({2 * mm, 300000}, {8 * mm, 300000}, 200000);
    check(hit(low, high, 200000), 100000, {2 * mm, 0});       // on the centre line of the first
    check(hit(high, low, 200000), 100000, {2 * mm, 300000});
    CHECK_FALSE(hit(low, high, 100000));                       // exactly the clearance apart
    CHECK(hit(low, high, 100001));
    check(hit(low, Solid::segment({5 * mm, 0}, {5 * mm, 0}, 200000), 0), 0, {5 * mm, 0});  // no length
}

TEST_CASE("kicad_collide: circles", "[kicad_collide]") {
    const Solid c = Solid::circle({0, 0}, mm);
    // Halfway between the centres, half a nanometre away from zero.
    check(hit(c, Solid::circle({2500001, 0}, mm), mm), 500001, {1250001, 0});
    CHECK_FALSE(hit(c, Solid::circle({2500000, 0}, mm), 500000));
    // With a track: on the track, or where the circle meets the track that goes through its centre.
    const Solid t = Solid::segment({-5 * mm, 1500000}, {5 * mm, 1500000}, 200000);
    check(hit(c, t, 500000), 400000, {0, 1500000});
    check(hit(t, c, 500000), 400000, {0, 1500000});  // the segment is always second
    check(hit(c, Solid::segment({-5 * mm, 0}, {5 * mm, 0}, 200000), 0), 0, {1100000 - 100000, 0});
    // A track that ends inside the circle, away from its centre: the nearest point.
    check(hit(c, Solid::segment({500000, 0}, {5 * mm, 0}, 200000), 0), 0, {500000, 0});
}

TEST_CASE("kicad_collide: rectangles", "[kicad_collide]") {
    const Solid r = Solid::rect({0, 0}, {2 * mm, mm});
    check(hit(r, Solid::segment({mm, 500000}, {9 * mm, 500000}, 100000), 0), 0, {mm, 500000});   // starts inside
    check(hit(r, Solid::segment({9 * mm, 500000}, {mm, 500000}, 100000), 0), 0, {mm, 500000});   // ends inside
    check(hit(r, Solid::segment({2200000, -5 * mm}, {2200000, 5 * mm}, 100000), 200000), 150000, {2 * mm, 0});
    CHECK_FALSE(hit(r, Solid::segment({2200000, -5 * mm}, {2200000, 5 * mm}, 100000), 150000));
    check(hit(r, Solid::circle({2500000, 500000}, 200000), 400000), 300000, {2 * mm, 500000});
    check(hit(Solid::circle({2500000, 500000}, 200000), r, 400000), 300000, {2 * mm, 500000});
    check(hit(r, Solid::circle({500000, 400000}, 200000), 0), 200000, {500000, 0});  // inside: still from a side
    CHECK_FALSE(hit(r, Solid::circle({2500000, 500000}, 200000), 300000));
    // Two rectangles: as outlines, their segments sorted by their start.
    check(hit(r, Solid::rect({2100000, 0}, {3 * mm, mm}), 200000), 100000, {2 * mm, 0});
    check(hit(r, Solid::rect({mm, 500000}, {3 * mm, 3 * mm}), 0), 0, {mm, 500000});  // a corner inside
    CHECK_FALSE(hit(r, Solid::rect({2100000, 0}, {3 * mm, mm}), 100000));
}

TEST_CASE("kicad_collide: a circle in a rectangle is at the distance of the nearest side", "[kicad_collide]") {
    // Collide(SHAPE_RECT, SHAPE_CIRCLE) subtracts the radius from that distance: 400000 - 100000.
    check(hit(Solid::rect({0, 0}, {2 * mm, mm}), Solid::circle({mm, 400000}, 100000), 0), 300000, {mm, 0});
}

TEST_CASE("kicad_collide: outlines", "[kicad_collide]") {
    const std::vector<P> pts = square(0, 0, 2 * mm, mm);
    const Solid o = Solid::simple(pts);
    check(hit(o, Solid::segment({mm, 500000}, {9 * mm, 500000}, 100000), 0), 0, {mm, 500000});
    check(hit(o, Solid::segment({2200000, -5 * mm}, {2200000, 5 * mm}, 100000), 200000), 150000, {2 * mm, 0});
    CHECK_FALSE(hit(o, Solid::segment({2200000, -5 * mm}, {2200000, 5 * mm}, 100000), 150000));
    check(hit(o, Solid::circle({500000, 400000}, 200000), 0), 0, {500000, 400000});  // inside: its centre
    check(hit(o, Solid::circle({2500000, 500000}, 200000), 400000), 300000, {2 * mm, 500000});
    CHECK_FALSE(hit(o, Solid::circle({2500000, 500000}, 200000), 300000));
    check(hit(o, Solid::rect({500000, 200000}, {700000, 400000}), 0), 0, {600000, 300000});  // the rectangle's centre
    check(hit(Solid::rect({2100000, 0}, {3 * mm, mm}), o, 200000), 100000, {2100000, 0});  // on the rectangle's side
    CHECK_FALSE(hit(Solid::rect({2100000, 0}, {3 * mm, mm}), o, 100000));
    check(hit(o, Solid::simple(square(500000, 200000, 700000, 400000)), 0), 0, {500000, 200000});
    check(hit(o, Solid::simple({{2100000, 500000}, {3 * mm, 0}, {3 * mm, mm}}), 200000), 100000, {2 * mm, 500000});
    // PointInside counts the left and the bottom edge as inside, not the right and the top one.
    CHECK(point_inside(pts, {0, 500000}));
    CHECK_FALSE(point_inside(pts, {2 * mm, 500000}));
    CHECK_FALSE(point_inside({{0, 0}, {1, 1}}, {0, 0}));
}

TEST_CASE("kicad_collide: a pad of more than one shape gives its nearest", "[kicad_collide]") {
    const std::vector<Solid> pad{Solid::circle({0, 0}, 100000), Solid::circle({mm, 0}, 100000)};
    check(collide(pad, {Solid::circle({1300000, 0}, 100000)}, 2 * mm), 100000, {1150000, 0});
    CHECK_FALSE(collide(pad, {}, mm));
}

TEST_CASE("kicad_collide: a keepout's outline", "[kicad_collide]") {
    const std::vector<P> area = square(0, 0, 10 * mm, 10 * mm);
    CHECK(collide_outline(area, Solid::circle({mm, mm}, 100000)) == P{mm, mm});
    CHECK(collide_outline(area, Solid::circle({-50000, mm}, 100000)) == P{0, mm});
    CHECK_FALSE(collide_outline(area, Solid::circle({-100000, mm}, 100000)));
    CHECK(collide_outline(area, Solid::segment({mm, mm}, {4 * mm, mm}, 200000)) == P{2500000, mm});       // inside: its middle
    CHECK(collide_outline(area, Solid::segment({-5 * mm, mm}, {5 * mm, mm}, 200000)) == P{0, mm});         // across a side
    CHECK_FALSE(collide_outline(area, Solid::segment({-5 * mm, mm}, {-100000, mm}, 200000)));
    CHECK_FALSE(collide_outline({}, Solid::circle({0, 0}, 100000)));
}
