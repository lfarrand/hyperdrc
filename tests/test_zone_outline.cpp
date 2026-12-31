// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Zone outlines that intersect (zone_outline.hpp): the area a zone's rings make, where two of them
// meet, and KiCad's chain of points for an arc. Every "KiCad" value here is what kicad-cli 10.0.9
// reports for the same two outlines as zones of one net and one priority.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <string>
#include <vector>

#include "zone_outline.hpp"

using namespace hd;
using Catch::Approx;

namespace {

using Ring = std::vector<Vec>;  // mm in the tests' tables
using Rings = std::vector<Ring>;

Ring box(double x0, double y0, double x1, double y1) { return {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}; }

Rings nm(Rings rings) {
    for (auto& r : rings)
        for (auto& p : r) p = {std::round(p.x * 1e6), std::round(p.y * 1e6)};
    return rings;
}

ZoneOutline outline(Rings mm) { return ZoneOutline(nm(std::move(mm))); }

struct Case {
    std::string name;
    Rings a, b;
    bool kicad;
};

const Ring kBase = box(0, 0, 5, 5);
const Ring kEll = {{0, 0}, {9, 0}, {9, 2}, {2, 2}, {2, 9}, {0, 9}};

}  // namespace

TEST_CASE("zone outlines meet as KiCad's do", "[zone_outline]") {
    const std::vector<Case> cases = {
        {"overlap", {kBase}, {box(4, 4, 9, 9)}, true},
        {"one edge touches", {kBase}, {box(5, 0, 9, 5)}, true},
        {"one corner touches", {kBase}, {box(5, 5, 9, 9)}, true},
        {"1 nm apart", {kBase}, {box(5.000001, 0, 9, 5)}, false},
        {"1 nm of overlap", {kBase}, {box(4.999999, 0, 9, 5)}, true},
        {"one inside the other", {kBase}, {box(1, 1, 2, 2)}, true},
        {"the same outline", {kBase}, {kBase}, true},
        {"a sloped edge under 1 nm away", {{{0, 0}, {5, 0}, {0, 3.000001}}}, {{{5, 3}, {5, 0.000001}, {0.000001, 3.000001}}}, true},
        {"a corner 0.66 nm from a sloped edge", {{{0, 0}, {7.000003, 0}, {0, 3.000001}}}, {{{3.500002, 1.500001}, {6, 3}, {6, 2.9}}}, true},
        // Holes.
        {"inside a hole", {kBase, box(1, 1, 4, 4)}, {box(2, 2, 3, 3)}, false},
        {"touches a hole's edge from inside", {kBase, box(1, 1, 4, 4)}, {box(1, 2, 3, 3)}, true},
        {"at a hole's edge that is on the outline", {kBase, box(3, 1, 5, 4)}, {box(5, 2, 7, 3)}, false},
        {"past the end of that edge", {kBase, box(3, 1, 5, 4)}, {box(5, 3, 7, 4.5)}, true},
        {"from the corner of that edge", {kBase, box(3, 1, 5, 4)}, {box(5, 4, 7, 5)}, true},
        {"where two holes meet at a corner", {kBase, box(1, 1, 2, 2), box(2, 2, 3, 3)}, {{{2, 2}, {2.5, 2.2}, {2.5, 2.8}}}, true},
        {"at an edge two holes share", {kBase, box(1, 1, 2, 2), box(2, 1, 3, 2)}, {{{2, 1.5}, {2.5, 1.2}, {2.5, 1.8}}}, false},
        {"across an edge two holes share", {kBase, box(1, 1, 2, 2), box(2, 1, 3, 2)}, {box(1.5, 1.2, 2.5, 1.8)}, false},
        // A hole wound the other way is copper where it runs past ring 0; ring 0's box decides
        // which zones are compared at all.
        {"a hole past the outline, outside its box", {kBase, box(3, 1, 9, 4)}, {box(7, 2, 8, 3)}, false},
        {"a hole ring in the outline's notch", {kEll, box(4, 4, 8, 8)}, {box(5, 5, 6, 6)}, true},
        {"a hole ring across the outline: past it", {kEll, box(1, 4, 8, 8)}, {box(5, 5, 6, 6)}, true},
        {"a hole ring across the outline: inside it", {kEll, box(1, 4, 8, 8)}, {box(1.2, 5, 1.8, 6)}, false},
        {"the same hole twice", {kBase, box(1, 1, 3, 3), box(1, 1, 3, 3)}, {box(1.5, 1.2, 2.5, 1.8)}, true},
        // Outlines that cross themselves.
        {"a figure of eight, in a lobe", {{{0, 0}, {5, 5}, {5, 0}, {0, 5}}}, {box(4, 2, 4.5, 3)}, true},
        {"an area wound twice", {{{0, 0}, {9, 0}, {9, 9}, {2, 9}, {2, 2}, {7, 2}, {7, 7}, {0, 7}}}, {box(3, 3, 4, 4)}, true},
        {"a spike of no width", {{{0, 0}, {5, 0}, {5, 2}, {9, 2}, {5, 2}, {5, 5}, {0, 5}}}, {box(8, 1, 10, 3)}, false},
        {"an outline of no area", {{{0, 0}, {5, 0}, {2, 0}}}, {box(1, -1, 2, 1)}, false},
        // Apart.
        {"boxes meet, outlines do not", {kEll}, {box(3, 3, 8, 8)}, false},
        {"boxes apart", {kBase}, {box(6, 6, 8, 8)}, false},
    };
    for (const Case& c : cases) {
        INFO(c.name);
        // Either way round, with each ring drawn either way, from any corner.
        for (int turn = 0; turn < 4; ++turn) {
            Rings a = c.a, b = c.b;
            if (turn & 1)
                for (auto& r : a) r = Ring(r.rbegin(), r.rend());
            if (turn & 2)
                for (auto& r : b) {
                    r.push_back(r.front());
                    r.erase(r.begin());
                }
            const ZoneOutline x = outline(a), y = outline(b);
            const auto p = outlines_meet(x, y), q = outlines_meet(y, x);
            CHECK(p.has_value() == c.kicad);
            CHECK(q.has_value() == c.kicad);
            // The point is on or in both, or under 1 nm from one: KiCad's integer distance is 0 there.
            for (const auto& at : {p, q})
                if (at)
                    for (const ZoneOutline* z : {&x, &y})
                        CHECK((z->covers(*at) || closest_point_polygon(*at, z->polygon()).dist < 1));
        }
    }
}

TEST_CASE("outline details that KiCad can drop are found", "[zone_outline]") {
    // KiCad 10.0.9 leaves out corners up to 50 nm apart and triangles with a side under 32 nm. The
    // corners of its union count too: where rings cross, and where a hole is joined to an outline.
    const double k = 1e-6;  // 1 nm in mm
    auto neck = [&](double w) {
        return Ring{{0, 0}, {1.5, 0}, {1.5, 2}, {2.5, 2}, {2.5, 0}, {4, 0}, {4, 4}, {2.5, 4}, {2.5, 2 + w}, {1.5, 2 + w}, {1.5, 4}, {0, 4}};
    };
    auto tip = [&](double w) { return Ring{{0, 0}, {5, 0}, {5, 2}, {5.1, 2 + w / 2}, {5, 2 + w}, {5, 5}, {0, 5}}; };
    // A needle through the outline's top edge: only the two crossings are `gap` apart.
    auto needle = [&](double gap) { return Rings{kBase, {{2, 4}, {2, 6}, {2 + 2 * gap, 6}}}; };
    const std::vector<std::pair<Rings, bool>> cases = {
        {{kBase}, false},
        {{kEll}, false},
        {{tip(50 * k)}, true},
        {{tip(52 * k)}, false},
        {{neck(31 * k)}, true},
        {{neck(50 * k)}, true},
        {{neck(51 * k)}, false},
        // A short edge, across the ring's seam too.
        {{{{0, 0}, {5, 0}, {5, 5}, {0, 5}, {0, 30 * k}}}, true},
        {{{{0, 0}, {5, 0}, {5, 5}, {0, 5}, {0, 60 * k}}}, false},
        // A corner beside an edge far from that edge's ends; on it, it only touches.
        {{kBase, {{5 - 20 * k, 2}, {3, 1}, {3, 3}}}, true},
        {{kBase, {{5, 2}, {3, 1}, {3, 3}}}, false},
        // Holes: joined to the outline at (0, 2), and to the first hole's edge at (2, 2.5).
        {{kBase, box(1, 2, 2, 3), box(3, 2.5, 4, 3)}, false},
        {{kBase, box(1, 2, 2, 3), {{3, 2 + 20 * k}, {4, 2.5}, {4, 3}}}, true},
        // Crossings.
        {{{{0, 0}, {5, 5}, {5, 0}, {0, 5}}}, false},
        {needle(40 * k), true},
        {needle(60 * k), false},
        // Repeated points and spikes of no width leave no detail.
        {{{{0, 0}, {0, 0}, {5, 0}, {5, 2}, {9, 2}, {5, 2}, {5, 5}, {0, 5}}}, false},
    };
    for (std::size_t i = 0; i < cases.size(); ++i) {
        INFO(i);
        CHECK(outline(cases[i].first).detail().small == cases[i].second);
    }
    CHECK_FALSE(ZoneOutline({}).detail().small);
    CHECK(same_in_kicad(outline({kBase}), outline({box(5, 0, 9, 5)}), true));
    CHECK_FALSE(same_in_kicad(outline({kBase}), outline({neck(31 * k)}), true));
    CHECK_FALSE(same_in_kicad(outline({neck(31 * k)}), outline({kBase}), true));
}

TEST_CASE("zone detail matters only at a possible contact", "[zone_outline]") {
    Ring ell = kEll;
    ell.insert(ell.begin() + 1, {0.00003, 0});
    const auto a = outline({ell});
    REQUIRE(a.detail().small);
    const auto far = outline({box(7, 7, 8, 8)});
    REQUIRE(a.box().overlaps(far.box()));
    CHECK_FALSE(outlines_meet(a, far));
    CHECK(same_in_kicad(a, far, false));
    CHECK(same_in_kicad(far, a, false));
    CHECK_FALSE(same_in_kicad(a, outline({box(2.0001, 7, 8, 8)}), false));
    const auto hole = outline({kBase, box(0.00002, 1, 4, 4)});
    CHECK(hole.detail().small);
    CHECK(same_in_kicad(hole, outline({box(1, 2, 3, 3)}), false));
}

TEST_CASE("an outline that crosses itself has no answer within 1 nm", "[zone_outline]") {
    // KiCad's union puts the corner at the crossing in whole nm. KiCad 10.0.9 finds nothing for
    // this pair, and 1 nm further on it does.
    const ZoneOutline a({{{2632000, -1169000}, {4795000, -1189000}, {1929000, -1446000}, {4411000, 4719000}, {580000, -944000}, {759000, 1507000}, {-4628000, 2132000}}});
    CHECK(a.detail().rounded);
    CHECK_FALSE(a.detail().small);
    auto square = [](double x, double y, double w) { return ZoneOutline({{{x, y}, {x + w, y}, {x + w, y + w}, {x, y + w}}}); };
    const ZoneOutline near = square(1583989, -692633, 100);
    CHECK(outlines_meet(a, near).has_value());
    CHECK_FALSE(same_in_kicad(a, near, true));
    CHECK_FALSE(same_in_kicad(near, a, true));
    const ZoneOutline over = square(1583989, -692633, 5000), apart = square(1583889, -692733, 100);
    CHECK(outlines_meet(a, over).has_value());
    CHECK(same_in_kicad(a, over, true));
    CHECK_FALSE(outlines_meet(a, apart).has_value());
    CHECK(same_in_kicad(a, apart, false));
    // A crossing on a whole nm is where KiCad has it.
    CHECK_FALSE(outline({{{0, 0}, {5, 5}, {5, 0}, {0, 5}}}).detail().rounded);
}

TEST_CASE("a zone outline covers its copper and its border", "[zone_outline]") {
    const ZoneOutline z = outline({kBase, box(3, 1, 5, 4)});  // a C open to the right
    auto at = [&](double x, double y) { return z.covers({x * 1e6, y * 1e6}); };
    CHECK(at(1, 1));
    CHECK(at(0, 2));     // on an edge
    CHECK(at(0, 0));     // at a corner
    CHECK(at(3, 2));     // on the hole's edge
    CHECK(at(5, 1));     // where the hole leaves the outline
    CHECK(at(5, 0.5));
    CHECK_FALSE(at(4, 2));    // in the hole
    CHECK_FALSE(at(5, 2));    // on the outline, but with the hole behind it
    CHECK_FALSE(at(6, 2));
    CHECK_FALSE(at(-1, 0));   // in line with an edge
    CHECK_FALSE(ZoneOutline({}).covers({0, 0}));
    CHECK_FALSE(outlines_meet(ZoneOutline({}), z).has_value());
}

TEST_CASE("a ring that crosses a dead edge is still found inside the other area", "[zone_outline]") {
    // The first ring's spike (no copper) crosses the second area's border; the rest of it is inside.
    const ZoneOutline a = outline({{{8, 3}, {3, 3}, {3, 2}, {2, 2}, {2, 4}, {3, 4}, {3, 3}}});
    const ZoneOutline b = outline({kBase});
    CHECK(outlines_meet(a, b).has_value());
    CHECK(outlines_meet(b, a).has_value());
}

TEST_CASE("zone outlines past KiCad's range are compared without overflow", "[zone_outline]") {
    // The reader takes coordinates up to 10^6 mm; KiCad's integers do not go past 2147 mm.
    const ZoneOutline a = outline({box(-1e6, -1e6, 0, 1e6)});
    CHECK(outlines_meet(a, outline({box(0, -1e6, 1e6, 1e6)})).has_value());
    CHECK(outlines_meet(a, outline({box(-5, 0, 1e6, 1e6)})).has_value());
    CHECK_FALSE(outlines_meet(a, outline({box(1, -1e6, 1e6, 1e6)})).has_value());
    std::vector<Vec> r;
    append_kicad_arc(r, {-1e12, 0}, {0, 1e12}, {1e12, 0});
    CHECK((r.front().x == -1e12 && r.back().x == 1e12));
}

TEST_CASE("an outline's arc is KiCad's chain of points", "[zone_outline]") {
    auto chain = [](Vec s, Vec m, Vec e) {
        std::vector<Vec> r;
        append_kicad_arc(r, s, m, e);
        return r;
    };
    const double r = 5e6, h = std::round(r * std::sqrt(0.5));
    const auto half = chain({3999000, 5000000}, {5000000, 6001000}, {6001000, 5000000});
    REQUIRE(half.size() > 2);
    CHECK(half[half.size() / 2].y == 6001505);
    const auto quarter = chain({r, 0}, {h, h}, {0, r});
    // Whole nm, from the start to the end, no more than 0.5 um from the arc on each side.
    REQUIRE(quarter.size() > 10);
    CHECK((quarter.front().x == r && quarter.front().y == 0));
    CHECK((quarter.back().x == 0 && quarter.back().y == r));
    double out = 0, in = 0;
    for (std::size_t i = 0; i + 1 < quarter.size(); ++i) {
        const Vec p = quarter[i], q = quarter[i + 1];
        CHECK(p.x == std::round(p.x));
        CHECK(p.y == std::round(p.y));
        out = std::max(out, length(p) - r);
        in = std::max(in, r - length((p + q) * 0.5));
    }
    CHECK(out == Approx(500).margin(60));
    CHECK(in == Approx(500).margin(60));
    // The other way round: the same number of points, from the other end.
    const auto back = chain({0, r}, {h, h}, {r, 0});
    CHECK(back.size() == quarter.size());
    CHECK((back.front().x == 0 && back.back().x == r));
    // The long way: through the point opposite.
    const auto most = chain({r, 0}, {-h, -h}, {0, r});
    CHECK(most.size() > 2 * quarter.size());
    CHECK(std::any_of(most.begin(), most.end(), [&](Vec p) { return p.x < -0.99 * r; }));
    // A whole circle: the same start and end.
    const auto circle = chain({r, 0}, {-r, 0}, {r, 0});
    CHECK(circle.size() > 3 * quarter.size());
    // Under the error in height, or of almost no radius: one straight segment.
    CHECK(chain({0, 0}, {500000, 400}, {1000000, 0}).size() == 2);
    CHECK(chain({0, 0}, {100, 100}, {200, 0}).size() == 2);
    CHECK(chain({7, 7}, {7, 7}, {7, 7}).size() == 1);
    // At least two segments, however short; and a radius past KiCad's int.
    CHECK(chain({0, 0}, {5000, 600}, {10000, 0}).size() == 4);
    CHECK(chain({0, 0}, {1e8, 100000}, {2e8, 0}).size() > 4);
    // A chain goes on from the ring's last point without repeating it.
    std::vector<Vec> ring = {{r, 0}};
    append_kicad_arc(ring, {r, 0}, {h, h}, {0, r});
    CHECK(ring.size() == quarter.size());
}

TEST_CASE("zones meet at KiCad's chain, not at the exact arc", "[zone_outline]") {
    // A quarter disc of 5 mm and a corner that points at the middle of its arc, off by `off` nm
    // along the radius. The chain runs 0.5 um outside the arc there.
    const double r = 5e6, h = std::round(r * std::sqrt(0.5));
    std::vector<Vec> disc;
    append_kicad_arc(disc, {r, 0}, {h, h}, {0, r});
    disc.push_back({0, 0});
    const ZoneOutline a({disc});
    for (auto [off, kicad] : std::vector<std::pair<double, bool>>{{-1200, true}, {0, true}, {300, true}, {500, true}, {800, false}, {1200, false}}) {
        INFO(off);
        const double t = std::round((r + off) * std::sqrt(0.5));
        CHECK(outlines_meet(a, ZoneOutline({{{t, t}, {8e6, 7e6}, {8e6, 8e6}, {7e6, 8e6}}})).has_value() == kicad);
    }
}

TEST_CASE("kicad_zones_intersect_pos matches KiCad 10.0.9 SHAPE_POLY_SET::Collide", "[zone_outline]") {
    const std::vector<std::vector<Vec>> sq_a = {{{0, 0}, {5e6, 0}, {5e6, 5e6}, {0, 5e6}}};
    const std::vector<std::vector<Vec>> sq_b = {{{4e6, 4e6}, {9e6, 4e6}, {9e6, 9e6}, {4e6, 9e6}}};
    const auto p = kicad_zones_intersect_pos(sq_a, sq_b);
    REQUIRE(p);
    CHECK(p->x == 4000000);
    CHECK(p->y == 4000000);

    // Apart polygons return nullopt.
    CHECK_FALSE(kicad_zones_intersect_pos(sq_a, {{{6e6, 0}, {9e6, 0}, {9e6, 5e6}, {6e6, 5e6}}}));
    // Edge touch returns a point on the shared edge.
    const auto touch = kicad_zones_intersect_pos(sq_a, {{{5e6, 1e6}, {8e6, 1e6}, {8e6, 4e6}, {5e6, 4e6}}});
    REQUIRE(touch);
    CHECK(touch->x == 5000000);
    CHECK((touch->y >= 1000000 && touch->y <= 4000000));
    // Concave L-shape overlapping a square triangulates cleanly.
    const std::vector<std::vector<Vec>> lshape = {
        {{0, 0}, {6e6, 0}, {6e6, 2e6}, {2e6, 2e6}, {2e6, 6e6}, {0, 6e6}}};
    const auto lhit = kicad_zones_intersect_pos(lshape, sq_b);
    CHECK_FALSE(lhit);
    const auto lhit2 = kicad_zones_intersect_pos(lshape, {{{1e6, 1e6}, {3e6, 1e6}, {3e6, 3e6}, {1e6, 3e6}}});
    REQUIRE(lhit2);
    const std::vector<std::vector<Vec>> window = {sq_a.front(), {{1e6, 1e6}, {3e6, 1e6}, {3e6, 3e6}, {1e6, 3e6}}};
    CHECK(kicad_zones_intersect_pos(window, sq_b));
    CHECK_FALSE(kicad_zones_intersect_pos(window, {{{2e6, 2e6}, {2.5e6, 2e6}, {2.5e6, 2.5e6}, {2e6, 2.5e6}}}));
    // Out-of-range coordinates or empty rings fail closed to nullopt.
    // Every point fits, but the width exceeds the range for segment arithmetic.
    CHECK_FALSE(kicad_zones_intersect_pos({{{-2e9, 0}, {2e9, 0}, {2e9, 1e6}, {-2e9, 1e6}}}, sq_b));
    CHECK_FALSE(kicad_zones_intersect_pos({}, sq_b));
    CHECK_FALSE(kicad_zones_intersect_pos({{{0, 0}, {1e12, 0}, {1e12, 1e6}, {0, 1e6}}}, sq_b));
}
