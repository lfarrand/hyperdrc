// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "fixtures.hpp"
#include "hd/drc.hpp"
#include "hd/report.hpp"
#include "sliver.hpp"

using namespace hd;

TEST_CASE("slivers on the KiCad fixture survive the union and the report sort", "[sliver]") {
    const Board b = load_board(std::filesystem::path(__FILE__).parent_path() / "kicad/slivers.kicad_pcb");
    Rules rules;
    for (const int threads : {1, 8}) {
        DrcOptions opt;
        opt.threads = threads;
        const DrcResult result = run_drc(b, rules, opt);
        CHECK(result.sliver_layers_unchecked == 0);
        REQUIRE(result.violations.size() == 3);
        const auto& v = result.violations;
        for (const auto& tip : v) {
            CHECK(tip.type == vt::kCopperSliver);
            CHECK(tip.severity == rules.severity(vt::kCopperSliver));
            CHECK(tip.items.empty());
            CHECK(tip.pos.y == 8000000);
            CHECK(tip.actual == Catch::Approx(14.2500326978));
            CHECK(tip.required == 20);
        }
        CHECK(v[0].layer == 0);
        CHECK(v[1].layer == 0);
        CHECK(v[2].layer == 1);
        CHECK(v[0].pos.x == 10000000);
        CHECK(v[1].pos.x == 32000000);
        CHECK(v[2].pos.x == 21000000);
        rules.severities[vt::kCopperSliver] = "error";
    }
    CHECK(Rules{}.severity(vt::kCopperSliver) == "warning");
    rules.severities[vt::kCopperSliver] = "ignore";
    CHECK(run_drc(b, rules).violations.empty());
}

TEST_CASE("slivers use the copper on each layer, including footprint drawings", "[sliver]") {
    test::Pcb p(false);
    p.raw(R"((footprint "L:X" (layer "F.Cu") (at 5 5 90)
       (fp_poly (pts (xy 0 0) (xy 1 0) (xy 1 1) (xy 5 1.5) (xy 1 2) (xy 1 3) (xy 0 3))
         (stroke (width 0)) (fill yes) (layer "F.Cu"))))");
    p.raw(R"((gr_circle (center 6.5 0) (end 7 0) (width 0.1) (fill no) (layer "B.Cu")))");
    p.raw(R"((gr_rect (start 0 0) (end 2 2) (width 0.1) (fill yes) (layer "B.Cu")))");
    p.raw(R"((gr_arc (start 10 0) (mid 11 1) (end 12 0) (width 0.1) (layer "B.Cu")))");
    p.raw(R"((gr_line (start 10 0) (end 10 1) (width 0.01) (layer "B.Cu")))");
    p.raw(R"((gr_poly (pts (xy 20 0) (xy 21 0) (xy 20 1)) (width 0.1) (fill yes) (layer "B.Cu")))");
    const Board b = read_board(p.str());
    const auto back = layer_copper(b, 1, 5000);
    REQUIRE(back);
    CHECK(back->size() == 4);
    const auto result = run_drc(b, Rules{});
    REQUIRE(result.violations.size() == 1);
    const auto& tip = result.violations.front();
    CHECK(tip.layer == 0);
    CHECK(tip.pos.x == 6500000);
    CHECK(tip.pos.y == 0);
}

TEST_CASE("slivers join the anchor and primitives before pad rotation", "[sliver]") {
    test::Pcb p(false);
    p.raw(R"((footprint "L:C" (layer "F.Cu") (at 2 3)
      (pad "1" smd custom (at 0 0 90) (size 1 1) (layers "F.Cu")
        (options (anchor circle))
        (primitives (gr_rect (start -1 -1) (end 1 1) (fill yes) (width 0))
                    (gr_poly (pts (xy 0 -0.5) (xy 4 0) (xy 0 0.5)) (width 0) (fill yes))))))");
    auto b = read_board(p.str());
    const auto tips = run_drc(b, Rules{}).violations;
    REQUIRE(tips.size() == 1);
    CHECK(tips[0].pos.x == 2000000);
    CHECK(tips[0].pos.y == -1000000);
    b.pads[0].copper.clear();
    CHECK_FALSE(layer_copper(b, 0, 5000));
}

TEST_CASE("slivers skip layers with missing geometry and check the other layers", "[sliver]") {
    test::Pcb p(false);
    p.raw(R"((gr_text "F" (layer "F.Cu")))");
    p.raw(R"((gr_poly (pts (xy 0 0) (xy 1 0) (xy 1 1) (xy 5 1.5) (xy 1 2) (xy 1 3) (xy 0 3))
              (stroke (width 0)) (fill yes) (layer "B.Cu")))");
    Board b = read_board(p.str());
    const auto result = run_drc(b, Rules{});
    CHECK(result.sliver_layers_unchecked == 1);
    REQUIRE(result.violations.size() == 1);
    CHECK(result.violations.front().layer == 1);
    Rules rules;
    rules.severities[vt::kCopperSliver] = "ignore";
    CHECK(run_drc(b, rules).sliver_layers_unchecked == 0);
    b.copper_graphics.front().shape.pts[0].x = 1e12;
    CHECK_FALSE(layer_copper(b, 1, 5000));
}

TEST_CASE("slivers handle flat arcs, thick arcs and blind vias", "[sliver]") {
    Board b;
    Track t;
    t.arc = true;
    t.b = {2000000, 0};
    t.mid = {1000000, 1};
    t.width = 100000;
    b.tracks.push_back(t);
    const auto flat = layer_copper(b, 0, 5000);
    REQUIRE(flat);
    CHECK(flat->size() == 1);
    b.tracks.front().mid.y = -1000000;
    b.tracks.front().width = 2100000;
    Via v;
    v.at = {5000000, 5000000};
    v.size = 500000;
    v.layer_from = 1;
    v.layer_to = 2;
    b.vias.push_back(v);
    CHECK(layer_copper(b, 0, 5000).value().size() == 1);
    CHECK(layer_copper(b, 1, 5000).value().size() == 1);
    CHECK(layer_copper(b, 3, 5000).value().empty());
}

TEST_CASE("slivers use the via diameter of the layer", "[sliver]") {
    test::Pcb p(false, 2);
    p.raw(R"((via (at 2 2) (size 0.5) (drill 0.2) (layers "F.Cu" "B.Cu")
       (padstack (mode front_inner_back) (layer "Inner" (size 0.7)) (layer "B.Cu" (size 1)))))");
    const auto b = read_board(p.str());
    const auto area_on = [&](int layer) { return polyset::area(layer_copper(b, layer, 5000).value()); };
    CHECK(area_on(0) < area_on(1));
    CHECK(area_on(1) == area_on(2));
    CHECK(area_on(2) < area_on(3));
}

TEST_CASE("a drawing union adds a sliver and the report shows the small angle difference", "[sliver]") {
    const Board b = load_board(std::filesystem::path(__FILE__).parent_path() / "kicad/sliver_limits.kicad_pcb");
    const auto tips = run_drc(b, Rules{}).violations;
    REQUIRE(tips.size() == 3);
    CHECK(tips[0].pos.x == 16500000);
    CHECK(tips[1].pos.x == 35134257);
    CHECK(describe(b, tips[1]).find("19.999989") != std::string::npos);
    CHECK(tips[2].layer == 1);
    CHECK(tips[2].pos.x == 45000000);
}

TEST_CASE("unsupported drawings leave the sliver check incomplete", "[sliver]") {
    test::Pcb p(false);
    p.raw(R"((gr_rect (start 0 0) (end 3 3) (radius 0.2) (layer "F.Cu")))");
    p.raw(R"((footprint "L:P" (layer "B.Cu") (at 5 5)
          (pad "1" smd custom (at 0 0) (size 1 1) (layers "B.Cu")
            (primitives (gr_curve (pts (xy 0 0) (xy 0 1) (xy 1 1) (xy 1 0)) (width 0.1))))))");
    const auto b = read_board(p.str());
    CHECK(run_drc(b, Rules{}).sliver_layers_unchecked == 2);
}

TEST_CASE("polygon arcs retain their direction and endpoints in a custom pad", "[sliver]") {
    for (double sign : {-1.0, 1.0}) {
        std::vector<Vec> chain;
        REQUIRE(append_polygon_arc(chain, {-500000, 0}, {0, 300000 * sign}, {500000, 0}));
        REQUIRE(chain.size() > 5);
        CHECK(chain.front().x == -500000);
        CHECK(chain.back().x == 500000);
        CHECK(sign * chain[chain.size() / 2].y > 298000);
    }
    test::Pcb p(false);
    p.raw(R"((footprint "L:X" (layer "F.Cu") (at 1 1)
      (pad "1" smd custom (at 0 0) (size 0.4 0.4) (layers "F.Cu")
       (primitives (gr_poly (pts (xy 0.5 0.4) (xy -0.5 0.4)
        (arc (start -0.5 -0.3) (mid 0 -0.6) (end 0.5 -0.3))) (width 0) (fill yes))))))");
    const auto b = read_board(p.str());
    const auto copper = layer_copper(b, 0, 5000);
    REQUIRE(copper);
    REQUIRE(copper->size() == 1);
    CHECK(copper->front().outline.size() > 10);
}

TEST_CASE("outer-error circle holes keep the segment count from the inner radius", "[sliver]") {
    // At error = 20,000 nm (ARC_LOW_DEF), a 274,000 nm hole uses 8 segments, while
    // the outer-error radius (274,000 + 22,575 = 296,575 nm) would round up to 16.
    test::Pcb p(false);
    p.raw(R"((gr_circle (center 0 0) (end 0.374 0) (width 0.2) (fill no) (layer "F.Cu")))");
    const Board b = read_board(p.str());
    const auto copper = layer_copper(b, 0, 5000);
    REQUIRE(copper);
    REQUIRE(copper->size() == 1);
    CHECK(copper->front().outline.size() == 16);
    REQUIRE(copper->front().holes.size() == 1);
    const auto& hole = copper->front().holes.front();
    CHECK(hole.size() == 8);
    for (const auto& pt : hole) {
        CHECK(std::max(std::abs(pt.x), std::abs(pt.y)) == 274000);
        CHECK(std::min(std::abs(pt.x), std::abs(pt.y)) == 113494);
    }
}

TEST_CASE("scaled footprints mark all copper layers unchecked for slivers", "[sliver]") {
    test::Pcb p(false);
    p.raw(R"X((footprint "L:S" (layer "F.Cu") (transform (translate 5 6) (scale 2 2))
        (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu"))))X");
    const Board b = read_board(p.str());
    CHECK(b.sliver_unread == UINT64_MAX);
    CHECK(run_drc(b, Rules{}).sliver_layers_unchecked == b.copper_layers.size());
}
