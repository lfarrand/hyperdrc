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
    CheckSet only_sliver_set;
    only_sliver_set.add(vt::kCopperSliver);
    for (const int threads : {1, 8}) {
        DrcOptions opt;
        opt.threads = threads;
        opt.checks = only_sliver_set;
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
    DrcOptions only_sliver;
    only_sliver.checks = only_sliver_set;
    CHECK(run_drc(b, rules, only_sliver).violations.empty());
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
    p.raw(R"((gr_text "F" (layer "F.Cu" knockout)))");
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
    b.sliver_graphics.front().shape.pts[0].x = 1e12;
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

TEST_CASE("Equal planes keep each sliver on its layer", "[sliver]") {
    Board b = read_board(test::Pcb(false, 2).str());
    Zone plane;
    plane.filled = true;
    plane.layers = 15;
    plane.outline = {{{0, 0}, {1e6, 0}, {1e6, 1e6}, {5e6, 1.5e6}, {1e6, 2e6}, {1e6, 3e6}, {0, 3e6}}};
    for (int l = 0; l < 4; ++l) plane.fills.push_back({l, Polygon(plane.outline)});
    b.zones.push_back(plane);
    CheckSet only_sliver_set;
    only_sliver_set.add(vt::kCopperSliver);
    for (int threads : {1, 4}) {
        DrcOptions opt;
        opt.threads = threads;
        opt.checks = only_sliver_set;
        const auto result = run_drc(b, Rules{}, opt);
        REQUIRE(result.violations.size() == 4);
        for (int l = 0; l < 4; ++l) {
            CHECK(result.violations[l].type == vt::kCopperSliver);
            CHECK(result.violations[l].layer == l);
        }
    }
    DrcOptions only_sliver;
    only_sliver.checks = only_sliver_set;
    b.sliver_unread = 2;
    const auto incomplete = run_drc(b, Rules{}, only_sliver);
    CHECK(incomplete.sliver_layers_unchecked == 1);
    REQUIRE(incomplete.violations.size() == 3);
    CHECK(incomplete.violations[1].layer == 2);
    b.sliver_unread = 0;
    // A via covers the tip only where its copper reaches the point.
    auto covered = [&](const char* via) {
        auto board = read_board(test::Pcb(false, 2).raw(via).str());
        board.zones = b.zones;
        auto result = run_drc(board, Rules{});
        std::erase_if(result.violations, [](const Violation& v) { return v.type != vt::kCopperSliver; });
        std::vector<int> layers;
        for (const auto& tip : result.violations) layers.push_back(tip.layer);
        return layers;
    };
    CHECK(covered(R"((via blind (at 5 1.5) (size 0.8) (drill 0.2) (layers "F.Cu" "In1.Cu")))") ==
          std::vector<int>{2, 3});
    CHECK(covered(R"((via (at 5.4 1.5) (size 0.5) (drill 0.2) (layers "F.Cu" "B.Cu")
                  (padstack (mode front_inner_back) (layer "Inner" (size 1.2)) (layer "B.Cu" (size 0.5)))))") ==
          std::vector<int>{0, 3});
    b.zones.front().fills.pop_back();
    CHECK(run_drc(b, Rules{}, only_sliver).violations.size() == 3);
}

TEST_CASE("Sliver via circles keep their vertex order and check every centre", "[sliver]") {
    test::Pcb vias(false), drawings(false);
    vias.via(2, 2, 0.5, 0.2, "N").via(4, 2, 0.5, 0.2, "N").via(6, 2, 1, 0.2, "N");
    drawings.raw(R"((gr_circle (center 2 2) (end 2.25 2) (width 0) (fill yes) (layer "F.Cu"))
                    (gr_circle (center 4 2) (end 4.25 2) (width 0) (fill yes) (layer "F.Cu"))
                    (gr_circle (center 6 2) (end 6.5 2) (width 0) (fill yes) (layer "F.Cu")))");
    Board b = read_board(vias.str());
    Board circles = read_board(drawings.str());
    REQUIRE(circles.sliver_graphics.size() == 3);
    b.vias[1].at.x += 0.5;
    circles.sliver_graphics[1].shape.a.x += 0.5;
    circles.sliver_graphics[1].shape.b.x += 0.5;
    const auto actual = layer_copper(b, 0, 20000);
    const auto expected = layer_copper(circles, 0, 20000);
    REQUIRE(actual);
    REQUIRE(expected);
    REQUIRE(actual->size() == 3);
    REQUIRE(expected->size() == 3);
    for (std::size_t i = 0; i < actual->size(); ++i)
        CHECK((*actual)[i].outline == (*expected)[i].outline);
    b.vias[1].at.x = INT32_MAX;
    CHECK_FALSE(layer_copper(b, 0, 20000));
}

TEST_CASE("copper_sliver project exclusions match position and copper layer", "[sliver][exclusions]") {
    test::Pcb p(false);
    p.raw(R"((gr_poly (pts (xy 4 6.5) (xy 6 6.5) (xy 6 7.5) (xy 10 8) (xy 6 8.5) (xy 6 9.5) (xy 4 9.5))
                     (stroke (width 0) (type default)) (fill yes) (layer "F.Cu")))");
    const Board b = read_board(p.str());
    CheckSet only;
    only.add(vt::kCopperSliver);
    DrcOptions opt;
    opt.checks = only;

    Rules front;
    front.exclusions.push_back({vt::kCopperSliver, 10000000, 8000000, "00000000-0000-0000-0000-000000000000",
                                "00000000-0000-0000-0000-000000000000", "tip", "F.Cu"});
    const auto matched = run_drc(b, front, opt);
    REQUIRE(matched.violations.size() == 1);
    CHECK(matched.violations[0].excluded());

    Rules back = front;
    back.exclusions[0].layer = "B.Cu";
    const auto wrong_layer = run_drc(b, back, opt);
    REQUIRE(wrong_layer.violations.size() == 1);
    CHECK_FALSE(wrong_layer.violations[0].excluded());

    Rules shifted = front;
    shifted.exclusions[0].x += 1;
    const auto wrong_pos = run_drc(b, shifted, opt);
    REQUIRE(wrong_pos.violations.size() == 1);
    CHECK_FALSE(wrong_pos.violations[0].excluded());
}

TEST_CASE("the sliver check bounds copper strokes in the text frame", "[sliver][text]") {
    Text text;
    text.at = {1000000, 2000000};
    text.thickness = 100000;
    text.keep_upright = true;
    CHECK_FALSE(sliver_text_hull(text));
    text.strokes.push_back({text.at, {2000000, 1000000}, 50000});
    for (const double angle : {45.0, -135.0, 225.0}) {
        text.angle = angle;
        const auto hull = sliver_text_hull(text);
        REQUIRE(hull);
        CHECK(hull->filled);
        REQUIRE(hull->pts.size() == 4);
        const auto along = hull->pts[1] - hull->pts[0];
        const auto across = hull->pts[2] - hull->pts[1];
        CHECK(along.x > 1000000);
        CHECK(along.x == Catch::Approx(-along.y).margin(1));
        CHECK(across.x > 0);
        CHECK(across.x < 100000);
        CHECK(across.x == Catch::Approx(across.y).margin(1));
    }
    text.strokes[0].a.x = 1e12;
    CHECK_FALSE(sliver_text_hull(text));
}

TEST_CASE("sliver layers include rendered text and the filled text box with its border", "[sliver][text]") {
    test::Pcb p(false);
    p.raw(R"((gr_text "I" (at 10 10 90) (layer F.Cu) (effects (font (size 1 1) (thickness 0.15))))
             (gr_text_box "I" (start 0 0) (end 5 5) (layer F.Cu) (border yes)
                (stroke (width 0.2) (type solid)) (effects (font (size 1 1) (thickness 0.15)))))");
    const Board b = read_board(p.str());
    REQUIRE(b.sliver_graphics.size() == 2);
    CHECK(b.sliver_graphics[0].shape.pts.size() == 4);
    CHECK(b.sliver_graphics[1].shape.filled);
    CHECK(b.sliver_graphics[1].shape.width == 200000);
    const auto copper = layer_copper(b, 0, 5000);
    REQUIRE(copper);
    CHECK(copper->size() == 2);
}
