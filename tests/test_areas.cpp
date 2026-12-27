// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Area geometry: courtyards from graphics, and the overlap, enclosure and keepout tests KiCad
// makes against rule areas and courtyards.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "areas.hpp"

using namespace hd;
using Catch::Approx;

namespace {

Polygon square(double x0, double y0, double x1, double y1) { return Polygon({{{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}}); }

CoreShape seg(Vec a, Vec b, double r) {
    CoreShape s;
    s.a = a;
    s.b = b;
    s.r = r;
    return s;
}

CoreShape poly(const Polygon& p, double r = 0) {
    CoreShape s;
    s.poly = &p;
    s.r = r;
    return s;
}

FpGraphic line(Vec a, Vec b) {
    FpGraphic g;
    g.kind = "fp_line";
    g.a = a;
    g.b = b;
    return g;
}

}  // namespace

TEST_CASE("courtyards: closed shapes, chained lines and arcs, malformed outlines", "[areas]") {
    SECTION("nothing") {
        Courtyard c = build_courtyard({});
        CHECK(c.empty());
        CHECK_FALSE(c.malformed);
    }
    SECTION("a rectangle and a polygon") {
        FpGraphic r;
        r.kind = "fp_rect";
        r.pts = {{0, 0}, {10, 0}, {10, 5}, {0, 5}};
        FpGraphic p;
        p.kind = "fp_poly";
        p.pts = {{20, 0}, {30, 0}, {25, 5}};
        Courtyard c = build_courtyard({r, p});
        REQUIRE_FALSE(c.empty());
        CHECK(c.poly.rings().size() == 2);
        CHECK(c.first.rings().size() == 1);
        CHECK(c.first.box().maxx == Approx(10));
        CHECK(c.poly.contains({25, 2}));
    }
    SECTION("lines in any order and direction, ends within the chaining distance") {
        Courtyard c = build_courtyard({line({0, 0}, {1e6, 0}), line({1e6, 1e6}, {0, 1e6}), line({1e6, 10000}, {1e6, 1e6}),
                                       line({0, 1e6}, {5000, 0})});
        REQUIRE_FALSE(c.malformed);
        CHECK(c.poly.contains({5e5, 5e5}));
        CHECK_FALSE(c.poly.contains({2e6, 5e5}));
    }
    SECTION("lines and an arc (a D shape), and a circle") {
        FpGraphic a;
        a.kind = "fp_arc";
        a.a = {0, 1e6};
        a.b = {0, -1e6};
        a.curved = make_arc(a.a, {1e6, 0}, a.b, a.geom);
        FpGraphic circle;
        circle.kind = "fp_circle";
        circle.geom = full_circle({5e6, 0}, 1e6);
        circle.curved = true;
        Courtyard c = build_courtyard({line({0, -1e6}, {0, 1e6}), a, circle});
        REQUIRE_FALSE(c.malformed);
        CHECK(c.poly.rings().size() == 2);
        CHECK(c.poly.contains({0.9e6, 0}));     // inside the arc
        CHECK_FALSE(c.poly.contains({-1e5, 0}));
        CHECK(c.poly.contains({5.9e6, 0}));
        CHECK(c.first.box().maxx == Approx(1e6).margin(2501));  // the chain starts the list; KiCad draws arcs half its 5 um error wide
    }
    SECTION("an open chain: malformed and empty") {
        Courtyard c = build_courtyard({line({0, 0}, {1e6, 0}), line({1e6, 0}, {1e6, 1e6})});
        CHECK(c.malformed);
        CHECK(c.empty());
        FpGraphic two;
        two.kind = "fp_poly";
        two.pts = {{0, 0}, {1e6, 0}};
        CHECK(build_courtyard({two}).malformed);  // a two-point polygon is an open line
        FpGraphic gap = line({0, 0}, {1e6, 0});
        CHECK(build_courtyard({gap, line({1e6, 1e6}, {0, 1e6})}).malformed);  // 1 mm gaps
    }
}

TEST_CASE("boundary distance: to the edges, not the inside", "[areas]") {
    Polygon sq = square(0, 0, 100, 100);
    CHECK(boundary_distance(seg({50, 50}, {50, 50}, 0), sq) == Approx(50));
    CHECK(boundary_distance(seg({10, 50}, {90, 50}, 0), sq) == Approx(10));
    CHECK(boundary_distance(seg({50, 50}, {150, 50}, 0), sq) == 0);
    CHECK(boundary_distance(seg({50, 50}, {50, 50}, 0), sq, 5) == Approx(5));  // the limit
    Polygon inner = square(40, 40, 60, 60);
    CHECK(boundary_distance(poly(inner), sq) == Approx(40));
    CoreShape arc;
    arc.curved = make_arc({30, 50}, {50, 30}, {70, 50}, arc.arc);
    arc.a = arc.arc.s;
    arc.b = arc.arc.e;
    CHECK(boundary_distance(arc, sq) == Approx(30).margin(0.01));
    CHECK(boundary_distance(seg({0, 0}, {0, 0}, 0), Polygon()) == kNoLimit);
}

TEST_CASE("penetrates: overlap deeper than the epsilon, touching doesn't count", "[areas]") {
    Polygon sq = square(0, 0, 10000, 10000);
    const double eps = 500;
    CHECK_FALSE(penetrates(seg({-200, 5000}, {-200, 5000}, 300), sq, eps));    // 100 in: not enough
    CHECK(penetrates(seg({-200, 5000}, {-200, 5000}, 700), sq, eps));          // 500 in
    CHECK_FALSE(penetrates(seg({-300, 5000}, {-300, 5000}, 300), sq, eps));    // touching
    CHECK(penetrates(seg({-500, 5000}, {15000, 5000}, 600), sq, eps));         // crosses it
    CHECK(penetrates(seg({5000, 5000}, {5000, 5000}, 10), sq, 0));             // inside, no epsilon
    CHECK(penetrates(seg({5000, 5000}, {6000, 5000}, 10), sq, 300));           // thin, deep inside
    CHECK_FALSE(penetrates(seg({100, 500}, {9900, 500}, 10), sq, 5000));       // thin, near the edge
    CHECK(penetrates(seg({-100, 5000}, {300, 5000}, 10), sq, 250));            // crosses: its inside end is deep
    CHECK_FALSE(penetrates(seg({-100, 5000}, {100, 5000}, 10), sq, 250));      // crosses, ends too near the edge
    CHECK_FALSE(penetrates(seg({50000, 500}, {60000, 500}, 10), sq, eps));     // far away
    CHECK_FALSE(penetrates(seg({0, 0}, {1, 1}, 10), Polygon(), eps));

    Polygon pad = square(10000, 0, 20000, 10000);   // shares an edge: touching
    CHECK_FALSE(penetrates(poly(pad), sq, eps));
    Polygon over = square(9900, 100, 19900, 9900);  // 100 in
    CHECK_FALSE(penetrates(poly(over), sq, eps));
    CHECK(penetrates(poly(over), sq, 50));
    CHECK(penetrates(poly(square(4000, 4000, 6000, 6000)), sq, eps));  // wholly inside, deep
    Polygon shallow = square(100, 4000, 300, 6000);                     // inside, 300 from the edge
    CHECK_FALSE(penetrates(poly(shallow), sq, eps));
    CHECK(penetrates(poly(shallow), sq, 300));
    CHECK_FALSE(penetrates(poly(over, 200), sq, eps));  // a rounded shape: 300 in
    CHECK(penetrates(poly(over, 500), sq, eps));        // 600 in
    Polygon apart = square(10100, 0, 20000, 10000);
    CHECK(penetrates(poly(apart, 200), sq, 50));        // its rounding reaches 100 in
    CHECK_FALSE(penetrates(poly(apart, 50), sq, 10));

    // Polygons: a band right across (no vertex inside either way), one around the area.
    Polygon band({{{-500, 4800}, {15000, 4800}, {15000, 5200}, {-500, 5200}}});
    CHECK(penetrates(band, sq, eps));
    Polygon slanted({{{-500, 4000}, {15000, 4100}, {15000, 4300}, {-500, 4200}}});
    CHECK(penetrates(slanted, sq, eps));
    Polygon grazing({{{-500, -300}, {15000, -300}, {15000, 100}, {-500, 100}}});  // 100 deep along the bottom
    CHECK_FALSE(penetrates(grazing, sq, eps));
    CHECK(penetrates(grazing, sq, 50));
    CHECK(penetrates(Polygon({{{-20000, -20000}, {30000, -20000}, {30000, 30000}, {-20000, 30000}}}), sq, eps));
    CHECK_FALSE(penetrates(pad, sq, eps));
    CHECK_FALSE(penetrates(Polygon(), sq, eps));
    CHECK_FALSE(penetrates(square(50000, 0, 60000, 1000), sq, eps));
}

TEST_CASE("enclosed: wholly inside, the outline counting as inside", "[areas]") {
    Polygon sq = square(0, 0, 1000, 1000);
    CHECK(enclosed(seg({100, 500}, {900, 500}, 100), sq));
    CHECK(enclosed(seg({100, 500}, {900, 500}, 100.5), sq));         // within 1 nm
    CHECK_FALSE(enclosed(seg({100, 500}, {900, 500}, 200), sq));     // its copper pokes out
    CHECK_FALSE(enclosed(seg({500, 500}, {1500, 500}, 10), sq));
    CHECK_FALSE(enclosed(seg({1500, 500}, {1600, 500}, 10), sq));
    CHECK(enclosed(seg({100, 500}, {900, 500}, 0), sq));             // zero width
    CHECK_FALSE(enclosed(seg({100, 500}, {1900, 500}, 0), sq));
    Polygon u({{{0, 0}, {1000, 0}, {1000, 1000}, {600, 1000}, {600, 300}, {400, 300}, {400, 1000}, {0, 1000}}});
    CHECK_FALSE(enclosed(seg({200, 800}, {800, 800}, 0), u));         // both ends in, crosses the notch
    CHECK_FALSE(enclosed(seg({0, 0}, {1, 1}, 0), Polygon()));
    CoreShape arc;
    arc.curved = make_arc({300, 500}, {500, 300}, {700, 500}, arc.arc);
    arc.r = 50;
    CHECK(enclosed(arc, sq));

    Polygon inside = square(100, 100, 900, 900);
    CHECK(enclosed(inside, sq));
    CHECK(enclosed(square(0, 0, 1000, 1000), sq));                   // the same outline
    CHECK_FALSE(enclosed(square(500, 500, 1500, 900), sq));
    CHECK(enclosed(poly(inside, 50), sq));
    CHECK_FALSE(enclosed(poly(inside, 150), sq));
    Polygon holed({{{0, 0}, {1000, 0}, {1000, 1000}, {0, 1000}}, {{400, 400}, {600, 400}, {600, 600}, {400, 600}}});
    CHECK_FALSE(enclosed(inside, holed));                            // the hole lies inside it
    CHECK(enclosed(square(100, 100, 300, 300), holed));
    CHECK_FALSE(enclosed(Polygon(), sq));
    CHECK_FALSE(enclosed(Polygon(), Polygon()));
    Polygon tall = square(100, 100, 900, 1200);
    CHECK_FALSE(enclosed(poly(tall), sq));
}

TEST_CASE("track keepouts: any overlap of the copper, as drawn", "[areas]") {
    Polygon sq = square(0, 0, 1000, 1000);
    Closest at;
    CHECK(track_overlaps(seg({-100, 500}, {-100, 500}, 101), sq, &at));
    CHECK(at.pb.x == Approx(0));
    CHECK_FALSE(track_overlaps(seg({-100, 500}, {-100, 500}, 100), sq));  // touching
    CHECK(track_overlaps(seg({500, 500}, {600, 500}, 0), sq));           // a centre line inside
    CHECK(track_overlaps(seg({-500, 500}, {1500, 500}, 50), sq));
    CHECK_FALSE(track_overlaps(seg({-500, -500}, {-400, -500}, 50), sq));
    CHECK_FALSE(track_overlaps(seg({0, 0}, {1, 1}, 50), Polygon()));
}

TEST_CASE("penetrates: outlines on top of each other overlap", "[areas]") {
    // Every vertex on the other's outline and no crossing edges: still a full overlap.
    Polygon sq = square(0, 0, 1e6, 1e6);
    CHECK(penetrates(sq, sq, 500));
    CHECK(penetrates(poly(sq), sq, 500));
    // Sharing an edge and overlapping beside it, sharing an edge and lying outside.
    CHECK(penetrates(square(0, 0, 1e6, 2e5), sq, 500));
    CHECK_FALSE(penetrates(square(0, -2e5, 1e6, 0), sq, 500));
    // Overlapping along an edge by less than the depth.
    CHECK_FALSE(penetrates(square(0, 0, 1e6, 400), sq, 500));
}

TEST_CASE("penetrates: a footprint graphic as drawn", "[areas]") {
    const Polygon area({{{0, 0}, {10000, 0}, {10000, 10000}, {0, 10000}}});
    const double eps = 500;
    FpGraphic line;
    line.kind = "fp_line";
    line.a = {0, 0};
    line.b = {10000, 0};
    CHECK_FALSE(penetrates(line, area, eps));  // a hairline on the outline
    line.width = 1200;
    CHECK(penetrates(line, area, eps));
    FpGraphic rect;                            // round the area, clear of it
    rect.kind = "fp_rect";
    rect.pts = {{-5000, -5000}, {15000, -5000}, {15000, 15000}, {-5000, 15000}};
    rect.width = 100;
    CHECK_FALSE(penetrates(rect, area, eps));
    rect.filled = true;
    CHECK(penetrates(rect, area, eps));
    FpGraphic circle;
    circle.kind = "fp_circle";
    circle.geom = full_circle({5000, 5000}, 9000);
    circle.curved = true;
    circle.a = circle.geom.s;
    circle.b = circle.geom.e;
    CHECK_FALSE(penetrates(circle, area, eps));
    circle.filled = true;
    CHECK(penetrates(circle, area, eps));
    circle.filled = false;
    circle.geom = full_circle({5000, 5000}, 3000);
    CHECK(penetrates(circle, area, eps));
}
