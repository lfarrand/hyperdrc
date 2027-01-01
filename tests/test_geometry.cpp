// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <numbers>
#include <random>

#include "hd/geometry.hpp"

using namespace hd;
using Catch::Approx;

TEST_CASE("vector helpers", "[geometry]") {
    Vec a{3, 4}, b{1, 2};
    CHECK((a + b).x == 4);
    CHECK((a - b).y == 2);
    CHECK((a * 2).x == 6);
    CHECK(dot(a, b) == 11);
    CHECK(cross(a, b) == 2);
    CHECK(length(a) == 5);
    BBox box = segment_box({0, 0}, {10, -5}, 1);
    CHECK(box.minx == -1);
    CHECK(box.miny == -6);
    CHECK(box.maxx == 11);
    CHECK(box.maxy == 1);
    CHECK(box.overlaps({11, 1, 20, 20}));
    CHECK_FALSE(box.overlaps({11.5, 1, 20, 20}));
    CHECK_FALSE(box.overlaps({0, 2, 1, 3}));
}

TEST_CASE("point to segment distance", "[geometry]") {
    CHECK(closest_point_segment({5, 3}, {0, 0}, {10, 0}).dist == 3);
    CHECK(closest_point_segment({-4, 3}, {0, 0}, {10, 0}).dist == 5);
    Closest c = closest_point_segment({13, 4}, {0, 0}, {10, 0});
    CHECK(c.dist == 5);
    CHECK(c.pb.x == 10);
    CHECK(closest_point_segment({3, 4}, {0, 0}, {0, 0}).dist == 5);  // degenerate segment
}

TEST_CASE("segment to segment distance", "[geometry]") {
    // parallel
    CHECK(closest_segments({0, 0}, {10, 0}, {0, 2}, {10, 2}).dist == 2);
    // crossing
    Closest x = closest_segments({0, 0}, {10, 10}, {0, 10}, {10, 0});
    CHECK(x.dist == 0);
    CHECK(x.pa.x == Approx(5));
    CHECK(x.pa.y == Approx(5));
    // T junction (touching, not a proper crossing)
    CHECK(closest_segments({0, 0}, {10, 0}, {5, 0}, {5, 5}).dist == 0);
    // collinear overlap and collinear gap
    CHECK(closest_segments({0, 0}, {10, 0}, {5, 0}, {15, 0}).dist == 0);
    CHECK(closest_segments({0, 0}, {10, 0}, {13, 0}, {15, 0}).dist == 3);
    // skew, nearest at an endpoint of the second segment; points come back in a/b order
    Closest s = closest_segments({0, 0}, {10, 0}, {4, 3}, {4, 8});
    CHECK(s.dist == 3);
    CHECK(s.pa.x == 4);
    CHECK(s.pa.y == 0);
    CHECK(s.pb.y == 3);
    Closest t = closest_segments({0, 0}, {10, 0}, {4, 8}, {4, 3});
    CHECK(t.dist == 3);
    CHECK(t.pb.y == 3);
    // A point can project onto the middle of an edge. At the far
    // endpoint, subtraction can lose the last bit of the coordinate.
    const Closest middle = closest_segments({4, 3}, {4, 3}, {0, 0}, {10, 0});
    CHECK(middle.dist == 3);
    CHECK(middle.pb.x == 4);
    CHECK(middle.pb.y == 0);
    const Closest end = closest_segments({0.1, 0}, {0.1, 0}, {1e9, 0}, {0.1, 0});
    CHECK(end.dist == 0);
    CHECK(end.pb.x == 0.1);
    // both degenerate
    CHECK(closest_segments({0, 0}, {0, 0}, {3, 4}, {3, 4}).dist == 5);
}

TEST_CASE("circle through three points", "[geometry]") {
    Vec c;
    double r = 0;
    REQUIRE(circle_through({1, 0}, {0, 1}, {-1, 0}, c, r));
    CHECK(c.x == Approx(0).margin(1e-12));
    CHECK(c.y == Approx(0).margin(1e-12));
    CHECK(r == Approx(1));
    CHECK_FALSE(circle_through({0, 0}, {1, 1}, {2, 2}, c, r));
    CHECK_FALSE(circle_through({0, 0}, {0, 0}, {0, 0}, c, r));
}

TEST_CASE("make_arc normalises to counter-clockwise and keeps the end points", "[geometry]") {
    const double R = 1e6;
    const double h = R / std::sqrt(2.0);
    Arc a;
    // Counter-clockwise quarter from (R,0) through 45 degrees to (0,R).
    REQUIRE(make_arc({R, 0}, {h, h}, {0, R}, a));
    CHECK(a.r == Approx(R));
    CHECK(a.sweep == Approx(std::numbers::pi / 2));
    CHECK(a.s.x == R);
    CHECK(a.e.y == R);
    CHECK(angle_in(a, {1, 1}));
    CHECK_FALSE(angle_in(a, {-1, 1}));
    CHECK(angle_in(a, a.c));  // the centre is in every direction
    // Same ends, mid on the far side: 270 degrees, stored from (0,R) round to (R,0).
    REQUIRE(make_arc({R, 0}, {-h, -h}, {0, R}, a));
    CHECK(a.sweep == Approx(3 * std::numbers::pi / 2));
    CHECK(a.s.y == R);
    CHECK(a.e.x == R);
    CHECK(angle_in(a, {-1, -1}));
    CHECK_FALSE(angle_in(a, {1, 1}));
    // Collinear points are not an arc.
    CHECK_FALSE(make_arc({0, 0}, {1, 0}, {2, 0}, a));
    Arc full = full_circle({5, 5}, 2);
    CHECK(angle_in(full, {100, -3}));
    CHECK(full.s.x == 7);
}

TEST_CASE("arc bounding boxes include the extremes the arc passes", "[geometry]") {
    Arc a;
    REQUIRE(make_arc({1, 0}, {0, 1}, {-1, 0}, a));  // upper half circle
    BBox b = arc_box(a, 0.5);
    CHECK(b.minx == Approx(-1.5));
    CHECK(b.maxx == Approx(1.5));
    CHECK(b.miny == Approx(-0.5));
    CHECK(b.maxy == Approx(1.5));
    BBox f = arc_box(full_circle({0, 0}, 2), 0);
    CHECK(f.miny == Approx(-2));
    CHECK(f.maxx == Approx(2));
}

TEST_CASE("point and arc", "[geometry]") {
    Arc a;
    REQUIRE(make_arc({1, 0}, {0, 1}, {-1, 0}, a));
    CHECK(closest_point_arc({0, 3}, a).dist == Approx(2));
    CHECK(closest_point_arc({0, 0.25}, a).dist == Approx(0.75));
    Closest e = closest_point_arc({3, -1}, a);  // outside the sweep: nearest end
    CHECK(e.dist == Approx(std::hypot(2, 1)));
    CHECK(e.pb.x == 1);
    CHECK(closest_point_arc({-3, -1}, a).pb.x == -1);
    CHECK(closest_point_arc({0, 0}, a).dist == Approx(1));
}

TEST_CASE("a near-straight arc's witness points measure its distance", "[geometry]") {
    // fuzz/corpus_geometry/near-straight-arc: three nearly collinear points make an arc whose
    // centre is hundreds of metres away. The witness on the arc used to come from the centre,
    // 61 fm off the distance reported; it comes from the query point now.
    Arc a;
    REQUIRE(make_arc({9983, 0}, {-256, 2}, {15103, -1}, a));
    REQUIRE(a.r > 1e11);
    const Closest c = closest_segment_arc({255, 19200}, {19275, -1}, a);
    CHECK(c.dist == Approx(0.8147).margin(1e-3));
    CHECK(std::abs(length(c.pa - c.pb) - c.dist) <= 1e-9 * (1 + c.dist));
    // The distance is the radial one, as before.
    const Closest p = closest_point_arc({19275, -1}, a);
    CHECK(p.dist == std::abs(length(Vec{19275, -1} - a.c) - a.r));
    // Any near-straight arc: the witness lies on the circle's normal through the query point,
    // as far from it as the distance says.
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> u(-30000, 30000);
    int checked = 0;
    for (int i = 0; i < 2000; ++i) {
        Vec s{u(rng), u(rng)}, e{u(rng), u(rng)};
        Vec mid = (s + e) * 0.5 + Vec{-(e - s).y, (e - s).x} * (1e-5 * u(rng) / 30000);
        Arc x;
        if (!make_arc(s, mid, e, x)) continue;
        for (int k = 0; k < 4; ++k) {
            const Vec q{u(rng), u(rng)};
            const Closest r = closest_point_arc(q, x);
            INFO("radius " << x.r << ", distance " << r.dist);
            CHECK(std::abs(length(r.pa - r.pb) - r.dist) <= 1e-9 * (1 + r.dist));
            ++checked;
        }
    }
    CHECK(checked > 1000);
}

TEST_CASE("segment and arc", "[geometry]") {
    Arc a;
    REQUIRE(make_arc({1, 0}, {0, 1}, {-1, 0}, a));
    // Tangent-ish line above the arc: nearest point is on the line through the centre.
    Closest c = closest_segment_arc({-5, 2}, {5, 2}, a);
    CHECK(c.dist == Approx(1));
    CHECK(c.pa.y == Approx(2));
    CHECK(c.pb.y == Approx(1));
    // Crossing the arc.
    CHECK(closest_segment_arc({0, 0}, {0, 5}, a).dist == Approx(0).margin(1e-12));
    // Crossing the circle where the arc isn't: the arc's ends are nearest.
    CHECK(closest_segment_arc({-5, -0.5}, {5, -0.5}, a).dist == Approx(0.5));
    // Inside the circle, wholly.
    CHECK(closest_segment_arc({-0.2, 0.3}, {0.2, 0.3}, a).dist == Approx(1 - std::hypot(0.2, 0.3)));
    // A point (degenerate segment).
    CHECK(closest_segment_arc({0, 4}, {0, 4}, a).dist == Approx(3));
}

TEST_CASE("arc and arc", "[geometry]") {
    Arc up, down, big, other;
    REQUIRE(make_arc({1, 0}, {0, 1}, {-1, 0}, up));
    REQUIRE(make_arc({4, 0}, {3, -1}, {2, 0}, down));       // lower half around (3,0)
    CHECK(closest_arcs(up, down).dist == Approx(1));         // (1,0) to (2,0)
    REQUIRE(make_arc({3, 0}, {0, 3}, {-3, 0}, big));         // concentric with up
    CHECK(closest_arcs(up, big).dist == Approx(2));
    CHECK(closest_arcs(big, up).dist == Approx(2));
    REQUIRE(make_arc({3, 0}, {0, -3}, {-3, 0}, other));     // concentric, sweeps only touch at the ends
    CHECK(closest_arcs(up, other).dist == Approx(2));
    Arc cross;
    REQUIRE(make_arc({-1, 1}, {0, 0}, {1, 1}, cross));  // crosses up at (+-0.866, 0.5)
    CHECK(closest_arcs(up, cross).dist == Approx(0).margin(1e-9));
    // Facing each other across the centre line, interiors nearest.
    Arc left, right;
    REQUIRE(make_arc({0, 1}, {1, 0}, {0, -1}, left));       // right half around origin
    REQUIRE(make_arc({5, 1}, {4, 0}, {5, -1}, right));      // left half around (5,0)
    Closest lr = closest_arcs(left, right);
    CHECK(lr.dist == Approx(3));
    CHECK(lr.pa.x == Approx(1));
    CHECK(lr.pb.x == Approx(4));
    Closest rl = closest_arcs(right, left);
    CHECK(rl.pa.x == Approx(4));
}

TEST_CASE("exact arc distances match dense sampling", "[geometry]") {
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> u(-10, 10);
    auto sample_arc = [&](const Arc& a, int i, int n) {
        double ang = a.a0 + a.sweep * i / n;
        return Vec{a.c.x + a.r * std::cos(ang), a.c.y + a.r * std::sin(ang)};
    };
    const int N = 2000;
    for (int iter = 0; iter < 200; ++iter) {
        Arc x, y;
        if (!make_arc({u(rng), u(rng)}, {u(rng), u(rng)}, {u(rng), u(rng)}, x)) continue;
        if (!make_arc({u(rng), u(rng)}, {u(rng), u(rng)}, {u(rng), u(rng)}, y)) continue;
        if (x.r > 50 || y.r > 50) continue;  // near-collinear: huge circles sample poorly
        Vec s0{u(rng), u(rng)}, s1{u(rng), u(rng)};
        double seg_brute = 1e300, arc_brute = 1e300;
        for (int i = 0; i <= N; ++i) {
            Vec p = sample_arc(x, i, N);
            seg_brute = std::min(seg_brute, closest_point_segment(p, s0, s1).dist);
            arc_brute = std::min(arc_brute, closest_point_arc(p, y).dist);
        }
        // Sampling can only overestimate; the exact value must be no larger and close.
        double tol = 2 * x.r * std::sin(x.sweep / N / 2) + 1e-9;
        double seg = closest_segment_arc(s0, s1, x).dist;
        CHECK(seg <= seg_brute + 1e-9);
        CHECK(seg >= seg_brute - tol);
        double arc = closest_arcs(x, y).dist;
        CHECK(arc <= arc_brute + 1e-9);
        CHECK(arc >= arc_brute - tol);
    }
}
