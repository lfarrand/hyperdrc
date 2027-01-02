// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>

#include "hd/polygon.hpp"

using namespace hd;
using Catch::Approx;

namespace {

Polygon square(double x0, double y0, double x1, double y1) { return Polygon({{{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}}); }

// A star-shaped polygon around c: n vertices at random radii, so concave but simple.
std::vector<Vec> star(std::mt19937& rng, Vec c, double rmin, double rmax, int n) {
    std::uniform_real_distribution<double> rad(rmin, rmax);
    std::vector<Vec> pts;
    for (int i = 0; i < n; ++i) {
        double a = 2 * std::numbers::pi * i / n;
        double r = rad(rng);
        pts.push_back({c.x + r * std::cos(a), c.y + r * std::sin(a)});
    }
    return pts;
}

// Exact distance from a point to a polygon, the slow way.
double brute_point(Vec p, const Polygon& poly) {
    // even-odd over all edges
    bool inside = false;
    double best = 1e300;
    for (const auto& r : poly.rings())
        for (std::size_t i = 0; i < r.size(); ++i) {
            Vec a = r[i], b = r[(i + 1) % r.size()];
            best = std::min(best, closest_point_segment(p, a, b).dist);
            if ((a.y > p.y) != (b.y > p.y) && a.x + (p.y - a.y) * (b.x - a.x) / (b.y - a.y) > p.x) inside = !inside;
        }
    return inside ? 0 : best;
}

double sampled_segment(Vec a, Vec b, const Polygon& poly, int n = 2000) {
    double best = 1e300;
    for (int i = 0; i <= n; ++i) best = std::min(best, brute_point(a + (b - a) * (static_cast<double>(i) / n), poly));
    return best;
}

double sampled_arc(const Arc& arc, const Polygon& poly, int n = 2000) {
    double best = 1e300;
    for (int i = 0; i <= n; ++i) {
        double t = arc.a0 + arc.sweep * i / n;
        best = std::min(best, brute_point({arc.c.x + arc.r * std::cos(t), arc.c.y + arc.r * std::sin(t)}, poly));
    }
    return best;
}

double sampled_polygons(const Polygon& p, const Polygon& q) {
    double best = 1e300;
    for (const auto& r : p.rings())
        for (std::size_t i = 0; i < r.size(); ++i) best = std::min(best, sampled_segment(r[i], r[(i + 1) % r.size()], q, 200));
    for (const auto& r : q.rings())
        for (Vec v : r) best = std::min(best, brute_point(v, p));
    return best;
}

}  // namespace

TEST_CASE("point in polygon: boundary, holes, fractured fills, big polygons", "[polygon]") {
    Polygon sq = square(0, 0, 10, 10);
    CHECK(sq.contains({5, 5}));
    CHECK(sq.contains({0, 5}));    // on an edge
    CHECK(sq.contains({10, 10}));  // a corner
    CHECK_FALSE(sq.contains({10.001, 5}));
    CHECK_FALSE(sq.contains({-1, -1}));
    CHECK(sq.box().maxx == 10);
    CHECK(sq.edge_count() == 4);
    // a hole as a second ring
    Polygon holed({{{0, 0}, {10, 0}, {10, 10}, {0, 10}}, {{3, 3}, {7, 3}, {7, 7}, {3, 7}}});
    CHECK(holed.contains({1, 1}));
    CHECK_FALSE(holed.contains({5, 5}));
    CHECK(holed.contains({3, 5}));  // on the hole's edge
    // the same as KiCad stores a fill: one ring, the hole joined by a zero-width slit
    Polygon fractured({{{0, 0}, {10, 0}, {10, 10}, {0, 10}, {0, 5}, {3, 5}, {3, 7}, {7, 7}, {7, 3}, {3, 3}, {3, 5}, {0, 5}}});
    CHECK(fractured.contains({1, 1}));
    CHECK(fractured.contains({8, 8}));
    CHECK_FALSE(fractured.contains({5, 5}));
    CHECK_FALSE(fractured.contains({5, 4}));
    // empty and degenerate
    Polygon empty;
    CHECK(empty.empty());
    CHECK_FALSE(empty.contains({0, 0}));
    Polygon dot({{{1, 1}}});
    CHECK(dot.empty());
    Polygon line({{{0, 0}, {5, 0}}});  // zero area: only its boundary
    CHECK(line.contains({2, 0}));
    CHECK_FALSE(line.contains({2, 1}));
    // a big polygon uses the index; the answers must not change
    std::mt19937 rng(7);
    Polygon big({star(rng, {0, 0}, 50, 100, 3000), star(rng, {0, 0}, 10, 20, 400)});
    REQUIRE(big.edge_count() > 1000);
    std::uniform_real_distribution<double> u(-110, 110);
    for (int i = 0; i < 3000; ++i) {
        Vec p{u(rng), u(rng)};
        INFO(p.x << "," << p.y);
        CHECK(big.contains(p) == (brute_point(p, big) == 0));
    }
    // on a horizontal edge of an indexed polygon
    std::vector<Vec> stairs;
    for (int i = 0; i < 60; ++i) {
        stairs.push_back({static_cast<double>(i), static_cast<double>(i)});
        stairs.push_back({static_cast<double>(i + 1), static_cast<double>(i)});
    }
    stairs.push_back({60, 100});
    stairs.push_back({0, 100});
    Polygon st({stairs});
    CHECK(st.contains({10.5, 10}));
    CHECK(st.contains({10.5, 20}));
    CHECK_FALSE(st.contains({20.5, 10}));
}

TEST_CASE("edges near a box: the index finds exactly what a scan finds", "[polygon]") {
    std::mt19937 rng(11);
    Polygon big({star(rng, {0, 0}, 50, 100, 2000)});
    Polygon small({star(rng, {0, 0}, 50, 100, 20)});
    std::uniform_real_distribution<double> u(-120, 120), s(0, 30);
    for (const Polygon* poly : {&big, &small}) {
        for (int i = 0; i < 300; ++i) {
            double x = u(rng), y = u(rng);
            BBox q{x, y, x + s(rng), y + s(rng)};
            std::vector<std::uint32_t> got;
            poly->edges_near(q, got);
            std::vector<std::uint32_t> want;
            for (std::size_t e = 0; e < poly->edge_count(); ++e)
                if (segment_box(poly->edge_a(e), poly->edge_b(e), 0).overlaps(q)) want.push_back(static_cast<std::uint32_t>(e));
            std::sort(got.begin(), got.end());
            CHECK(got == want);
        }
    }
    std::vector<std::uint32_t> none;
    big.edges_near({1000, 1000, 1001, 1001}, none);
    CHECK(none.empty());
}

TEST_CASE("distances to polygons match dense sampling", "[polygon]") {
    std::mt19937 rng(20261117);
    std::uniform_real_distribution<double> u(-60, 60), len(-30, 30);
    for (int trial = 0; trial < 60; ++trial) {
        int n = trial % 3 == 0 ? 300 : 3 + trial % 11;  // some indexed, some not
        Polygon poly({star(rng, {0, 0}, 10, 30, n), star(rng, {0, 0}, 2, 5, 6)});
        // point
        Vec p{u(rng), u(rng)};
        Closest cp = closest_point_polygon(p, poly);
        CHECK(cp.dist == Approx(brute_point(p, poly)).margin(1e-9));
        CHECK(length(cp.pa - cp.pb) == Approx(cp.dist).margin(1e-9));
        // segment
        Vec a{u(rng), u(rng)};
        Vec b = a + Vec{len(rng), len(rng)};
        Closest cs = closest_segment_polygon(a, b, poly);
        double ss = sampled_segment(a, b, poly);
        CHECK(cs.dist <= ss + 1e-9);
        CHECK(cs.dist >= ss - 0.05);  // sample spacing
        CHECK(length(cs.pa - cs.pb) == Approx(cs.dist).margin(1e-6));
        CHECK(closest_point_segment(cs.pa, a, b).dist < 1e-6);
        // arc
        Arc arc;
        Vec m{u(rng), u(rng)};
        Vec e = a + Vec{len(rng), len(rng)};
        if (make_arc(a, m, e, arc)) {
            Closest ca = closest_arc_polygon(arc, poly);
            double sa = sampled_arc(arc, poly, 6000);
            CHECK(ca.dist <= sa + 1e-6);
            CHECK(ca.dist >= sa - arc.r * arc.sweep / 6000 - 1e-6);
            CHECK(length(ca.pa - ca.pb) == Approx(ca.dist).margin(1e-6));
        }
        // polygon
        Polygon other({star(rng, {u(rng), u(rng)}, 3, 15, 3 + trial % 7)});
        Closest cq = closest_polygons(other, poly);
        double sq = sampled_polygons(other, poly);
        CHECK(cq.dist <= sq + 1e-9);
        CHECK(cq.dist >= sq - 0.2);
        CHECK(length(cq.pa - cq.pb) == Approx(cq.dist).margin(1e-6));
        Closest rq = closest_polygons(poly, other);  // either order
        CHECK(rq.dist == Approx(cq.dist).margin(1e-9));
    }
}

TEST_CASE("overlap and containment give 0 with a shared point", "[polygon]") {
    Polygon sq = square(0, 0, 10, 10);
    Closest in = closest_point_polygon({5, 5}, sq);
    CHECK(in.dist == 0);
    CHECK(in.pa.x == 5);
    CHECK(closest_segment_polygon({2, 2}, {3, 3}, sq).dist == 0);           // wholly inside
    Closest cross = closest_segment_polygon({-5, 5}, {15, 5}, sq);         // crossing
    CHECK(cross.dist == 0);
    CHECK(sq.contains(cross.pa));
    Arc ring = full_circle({5, 5}, 2);
    CHECK(closest_arc_polygon(ring, sq).dist == 0);
    Polygon inner = square(4, 4, 6, 6), outer = square(-10, -10, 20, 20);
    CHECK(closest_polygons(inner, sq).dist == 0);
    CHECK(closest_polygons(outer, sq).dist == 0);  // the bigger one contains the smaller
    CHECK(closest_polygons(sq, outer).dist == 0);
    // in a hole: not overlapping
    Polygon holed({{{0, 0}, {10, 0}, {10, 10}, {0, 10}}, {{3, 3}, {7, 3}, {7, 7}, {3, 7}}});
    CHECK(closest_point_polygon({5, 5}, holed).dist == Approx(2));
    CHECK(closest_polygons(square(4, 4, 6, 6), holed).dist == Approx(1));
    // an island of a multi-ring polygon inside the other one counts
    Polygon islands({{{100, 100}, {101, 100}, {101, 101}}, {{4, 4}, {5, 4}, {5, 5}}});
    CHECK(closest_polygons(islands, sq).dist == 0);
    CHECK(closest_polygons(sq, islands).dist == 0);
    // empty polygons are infinitely far
    CHECK(closest_polygons(Polygon(), sq).dist == kNoLimit);
    CHECK(closest_point_polygon({0, 0}, Polygon()).dist == kNoLimit);
}

TEST_CASE("a search limit skips far edges without changing near answers", "[polygon]") {
    std::mt19937 rng(5);
    Polygon big({star(rng, {0, 0}, 50, 100, 2000)});
    std::uniform_real_distribution<double> u(-150, 150);
    for (int i = 0; i < 400; ++i) {
        Vec a{u(rng), u(rng)}, b{a.x + 3, a.y - 2};
        Closest full = closest_segment_polygon(a, b, big);
        Closest lim = closest_segment_polygon(a, b, big, 5);
        if (full.dist < 5) CHECK(lim.dist == Approx(full.dist));
        else CHECK(lim.dist >= 5);
        Closest pl = closest_point_polygon(a, big, 5);
        Closest pf = closest_point_polygon(a, big);
        if (pf.dist < 5) CHECK(pl.dist == Approx(pf.dist));
        else CHECK(pl.dist >= 5);
        Polygon tri({{a, b, {a.x, a.y + 4}}});
        Closest tl = closest_polygons(tri, big, 5), tf = closest_polygons(tri, big);
        if (tf.dist < 5) CHECK(tl.dist == Approx(tf.dist));
        else CHECK(tl.dist >= 5);
        Arc arc = full_circle(a, 2);
        Closest al = closest_arc_polygon(arc, big, 5), af = closest_arc_polygon(arc, big);
        if (af.dist < 5) CHECK(al.dist == Approx(af.dist));
        else CHECK(al.dist >= 5);
    }
}

TEST_CASE("pad shapes: rectangles, chamfers and trapezoids as KiCad builds them", "[polygon]") {
    // KiCad's rotation: counter-clockwise on screen, whose y axis points down
    Vec r = rotate_board({1, 0}, 90);
    CHECK(r.x == 0);
    CHECK(r.y == -1);
    CHECK(rotate_board({1, 0}, 0).x == 1);
    Vec h = rotate_board({2, 0}, 180);
    CHECK((h.x == -2 && h.y == 0));
    // Rounded to whole nm, as KiCad's RotatePoint rounds (KiROUND), its angle normalised first.
    Vec d = rotate_board({1000000, 0}, 45);
    CHECK((d.x == 707107 && d.y == -707107));
    Vec n = rotate_board({1000000, 0}, -315);
    CHECK((n.x == d.x && n.y == d.y));
    CHECK(rotate_board({1000000, 0}, 450).y == -1000000);
    // KiCad 10.0.9 puts the line start at 7795.5 nm before KiROUND.
    CHECK(rotate_board({0, 2000000}, 0.22332519007586984).x == 7796);
    CHECK(rotate_board({0, -2000000}, 0.22332519007586984).x == -7796);
    Vec t = rotate_board({250000, 0}, 181.7);  // parity_fuzz seed 366's oval: whole nm
    CHECK((t.x == std::round(t.x) && t.y == std::round(t.y)));
    for (double a : {135.0, 225.0, 315.0, 270.0}) {
        Vec q = rotate_board({1000000, 0}, a);
        CHECK((std::abs(q.x) + std::abs(q.y) >= 1000000 && q.x == std::round(q.x)));
    }

    Polygon rect = rect_polygon({10, 20}, 4, 2, 0);
    CHECK(rect.box().minx == 8);
    CHECK(rect.box().maxy == 21);
    Polygon rot = rect_polygon({0, 0}, 4, 2, 90);
    CHECK(rot.box().maxx == 1);
    CHECK(rot.box().maxy == 2);

    Polygon all = chamfered_rect_polygon({0, 0}, 4, 2, 0.5, 15, 0);
    CHECK(all.edge_count() == 8);
    CHECK_FALSE(all.contains({-1.95, -0.95}));  // cut off
    CHECK(all.contains({0, 0}));
    Polygon one = chamfered_rect_polygon({0, 0}, 4, 2, 0.5, 1, 0);
    CHECK(one.edge_count() == 5);
    CHECK_FALSE(one.contains({-1.95, -0.95}));  // top left cut
    CHECK(one.contains({1.95, -0.95}));          // top right kept
    CHECK(chamfered_rect_polygon({0, 0}, 4, 2, 0, 15, 0).edge_count() == 4);
    CHECK(chamfered_rect_polygon({0, 0}, 4, 2, 5, 15, 0).box().maxx == 2);  // clamped to half the short side

    // as in PAD::buildEffectiveShape: delta.x lengthens the left side, delta.y the bottom
    Polygon trap = trapezoid_polygon({0, 0}, 4, 2, {1, 0}, 0);
    CHECK(trap.contains({-1.95, 1.4}));
    CHECK_FALSE(trap.contains({1.95, 0.6}));
    CHECK(trap.box().maxy == 1.5);
    Polygon trapy = trapezoid_polygon({0, 0}, 4, 2, {0, 1}, 0);
    CHECK(trapy.contains({2.4, 0.95}));
    CHECK_FALSE(trapy.contains({1.6, -0.95}));
    CHECK(trapy.box().maxx == 2.5);
}

TEST_CASE("closest_segment_polygon matches edge-index tie breaking at double sqrt ties", "[polygon]") {
    // 134.217728 mm = 2^27 nm: sqrt((2^27)^2 + 2^2) == 2^27 == sqrt((2^27)^2) in IEEE-754 double.
    // Edge 0 at (+2^27, 2) must beat edge 48 at (-2^27, 0) even though cell walk visits x < 0 first.
    constexpr double kMm = 1e6;
    std::vector<Vec> ring;
    ring.push_back({134.217728 * kMm, 0.000002 * kMm});
    ring.push_back({145.0 * kMm, 0.000002 * kMm});
    ring.push_back({145.0 * kMm, 155.0 * kMm});
    for (int i = 0; i < 44; ++i) ring.push_back({(138.0 - 6.0 * i) * kMm, (155.0 + (i % 2)) * kMm});
    ring.push_back({-145.0 * kMm, 155.0 * kMm});
    ring.push_back({-145.0 * kMm, 0.0});
    ring.push_back({-134.217728 * kMm, 0.0});
    ring.push_back({-134.217728 * kMm, 145.0 * kMm});
    ring.push_back({134.217728 * kMm, 145.0 * kMm});

    const Polygon poly({ring});
    REQUIRE(poly.edge_count() == 52);  // indexed (> 32 edges)
    const Vec a{0.0, 0.0}, b{0.0, -1.0 * kMm};
    const double limit = 135.0 * kMm;

    // Reference: strict edge-index order with strict dist < best.dist.
    Closest ref{kNoLimit, {}, {}};
    for (std::size_t i = 0; i < poly.edge_count(); ++i) {
        const Closest c = closest_segments(a, b, poly.edge_a(i), poly.edge_b(i));
        if (c.dist < ref.dist) ref = c;
    }

    const Closest got = closest_segment_polygon(a, b, poly, limit);
    CHECK(got.dist == ref.dist);
    CHECK(got.dist == 134217728.0);
    CHECK(got.pa.x == ref.pa.x);
    CHECK(got.pa.y == ref.pa.y);
    CHECK(got.pb.x == ref.pb.x);
    CHECK(got.pb.y == ref.pb.y);
    CHECK(got.pb.x == 134217728.0);
    CHECK(got.pb.y == 2.0);
    CHECK((got.pa.x + got.pb.x) * 0.5 == 67108864.0);
    CHECK((got.pa.y + got.pb.y) * 0.5 == 1.0);

    // Also verify dist == 0 crossing tie picks the lower-index edge even when visited in a later cell.
    // (0,0)->(0,160mm) crosses edge 51 at y=145mm (earlier row) and an upper edge (~25) at y=155mm (later row).
    const Vec ta{0.0, 0.0}, tb{0.0, 160.0 * kMm};
    REQUIRE_FALSE(poly.contains(ta));
    Closest ref0{kNoLimit, {}, {}};
    for (std::size_t i = 0; i < poly.edge_count(); ++i) {
        const Closest c = closest_segments(ta, tb, poly.edge_a(i), poly.edge_b(i));
        if (c.dist < ref0.dist) ref0 = c;
        if (ref0.dist == 0.0) break;
    }
    const Closest got0 = closest_segment_polygon(ta, tb, poly, 1.0 * kMm);
    CHECK(got0.dist == 0.0);
    CHECK(got0.pa.x == ref0.pa.x);
    CHECK(got0.pa.y == ref0.pa.y);
    CHECK(got0.pb.x == ref0.pb.x);
    CHECK(got0.pb.y == ref0.pb.y);
    CHECK(got0.pa.y > 150.0 * kMm);
}
