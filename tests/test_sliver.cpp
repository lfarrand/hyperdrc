// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "fixtures.hpp"
#include "hd/drc.hpp"
#include "hd/report.hpp"
#include "sliver.hpp"

using namespace hd;

TEST_CASE("rounded and hatched graphics cover only the tips inside their copper", "[sliver]") {
    const Board b = load_board(std::filesystem::path(__FILE__).parent_path() / "kicad/sliver_drawings.kicad_pcb");
    const auto result = run_drc(b, Rules{});
    CHECK(result.sliver_layers_unchecked == 0);
    std::vector<double> tips;
    for (const auto& v : result.violations)
        if (v.type == vt::kCopperSliver) tips.push_back(v.pos.x);
    CHECK(tips == std::vector<double>{10e6, 20e6, 40e6, 60e6, 80e6});
}

TEST_CASE("text can cover the tip of a pad on one of two identical planes", "[sliver]") {
    const Board b = load_board(std::filesystem::path(__FILE__).parent_path() / "kicad/sliver_text.kicad_pcb");
    Rules rules;
    rules.min_connection = 100000;
    for (const int threads : {1, 4}) {
        DrcOptions opt;
        opt.threads = threads;
        opt.checks = CheckSet{};
        opt.checks.add(vt::kCopperSliver);
        opt.checks.add(vt::kConnectionWidth);
        const auto result = run_drc(b, rules, opt);
        CHECK(result.sliver_layers_unchecked == 0);
        REQUIRE(result.violations.size() == 1);
        CHECK(result.violations.front().type == vt::kCopperSliver);
        CHECK(result.violations.front().layer == 1);
    }
}

TEST_CASE("sliver copper rounds both half sizes of a rectangular pad", "[sliver]") {
    test::Pcb p(false);
    p.raw(R"((footprint "P" (layer "F.Cu") (at 0 0)
              (pad "1" smd rect (at 0 0) (size 1.000001 2.000001) (layers "F.Cu"))))");
    const auto copper = layer_copper(read_board(p.str()), 0, 5000);
    REQUIRE(copper);
    REQUIRE(copper->size() == 1);
    REQUIRE(copper->front().outline.size() == 4);
    for (const auto& corner : copper->front().outline) {
        CHECK(std::abs(corner.x) == 500001);
        CHECK(std::abs(corner.y) == 1000001);
    }
}

TEST_CASE("a distant triangle adds a corner to the sliver contour", "[sliver]") {
    const auto b = load_board(std::filesystem::path(__FILE__).parent_path() / "kicad/sliver_scanline.kicad_pcb");
    DrcOptions opt;
    opt.checks = CheckSet{};
    opt.checks.add(vt::kCopperSliver);
    const auto result = run_drc(b, Rules{}, opt);
    CHECK(result.sliver_layers_unchecked == 0);
    REQUIRE(result.violations.size() == 1);
    CHECK(result.violations.front().type == vt::kCopperSliver);
}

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

TEST_CASE("custom pad arcs and cuts keep KiCad's sliver tips after rotation", "[sliver]") {
    const auto folder = std::filesystem::path(__FILE__).parent_path() / "kicad";
    DrcOptions opt;
    opt.checks = CheckSet{};
    opt.checks.add(vt::kCopperSliver);
    const auto arcs = load_board(folder / "sliver_pad_arcs.kicad_pcb");
    const auto result = run_drc(arcs, Rules{}, opt);
    CHECK(result.sliver_layers_unchecked == 0);
    REQUIRE(result.violations.size() == 3);
    for (const auto& tip : result.violations) {
        CHECK(tip.type == vt::kCopperSliver);
        CHECK(tip.layer >= 1);
        CHECK(tip.pos.x == (tip.layer == 3 ? 3857282 : 5035355));
        CHECK(tip.pos.y == (tip.layer == 3 ? 44732601 : 42914035));
    }

    auto holes = load_board(folder / "sliver_pad_holes.kicad_pcb");
    const auto cuts = run_drc(holes, Rules{}, opt);
    CHECK(cuts.sliver_layers_unchecked == 0);
    REQUIRE(cuts.violations.size() == 1);
    CHECK(cuts.violations[0].layer == 0);
    CHECK(cuts.violations[0].pos.x == 54497954);
    CHECK(cuts.violations[0].pos.y == 45784889);
    holes.pads.front().copper.front().custom.reset();
    CHECK_FALSE(layer_copper(holes, 0, 5000));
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
    b.graphics.front().geom.pts[0].x = 1e12;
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

TEST_CASE("a rounded drawing is checked even when another layer has an unsupported pad", "[sliver]") {
    test::Pcb p(false);
    p.raw(R"((gr_rect (start 0 0) (end 3 3) (radius 0.2) (layer "F.Cu")))");
    p.raw(R"((footprint "L:P" (layer "B.Cu") (at 5 5)
          (pad "1" smd custom (at 0 0) (size 1 1) (layers "B.Cu")
            (primitives (gr_curve (pts (xy 0 0) (xy 0 1) (xy 1 1) (xy 1 0)) (width 0.1))))))");
    const auto b = read_board(p.str());
    CHECK(b.sliver_unread == 2);
    CHECK(run_drc(b, Rules{}).sliver_layers_unchecked == 1);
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

TEST_CASE("Text changes the sliver union but keeps the same verified zone fill", "[sliver]") {
    Board board = read_board(test::Pcb(false, 2).str());
    Zone zone;
    zone.filled = true;
    zone.layers = 15;
    zone.outline = {{{0, 0}, {1e6, 0}, {1e6, 1e6}, {5e6, 1.5e6}, {1e6, 2e6}, {1e6, 3e6}, {0, 3e6}}};
    auto ring = zone.outline.front();
    // A cut on the left joins a square hole to the outline.
    ring.insert(ring.end(), {{0, 2e6}, {2e5, 2e6}, {8e5, 2e6}, {8e5, 1e6}, {2e5, 1e6},
                             {2e5, 2e6}, {0, 2e6}});
    for (int i = 1; i < 64; ++i) ring.push_back({0, 2e6 - i * 25000});
    for (int l : {3, 0, 2, 1}) zone.fills.push_back({l, Polygon({ring})});
    board.zones.push_back(zone);
    Text box;
    box.kind = Text::Box;
    box.layer = 0;
    box.box_start = {4e6, 1e6};
    box.box_end = {6e6, 2e6};
    board.texts.push_back(box);
    box.layer = 2;
    box.box_start.x = 5.5e6;
    board.texts.push_back(box);

    ZonePlaneIndex planes(board);
    REQUIRE(layer_copper(board, 0, 20000, &planes));
    REQUIRE(planes.cache.slots[planes.base[0][1]].plane);
    const auto reused = layer_copper(board, 2, 20000, &planes, 0);
    REQUIRE(reused);
    CHECK(reused == layer_copper(board, 2, 20000, &planes));
    for (int threads : {1, 4}) {
        DrcOptions opt;
        opt.threads = threads;
        opt.checks = CheckSet{};
        opt.checks.add(vt::kCopperSliver);
        const auto result = run_drc(board, Rules{}, opt);
        CHECK(result.sliver_layers_unchecked == 0);
        REQUIRE(result.violations.size() == 3);
        for (int i = 0; i < 3; ++i) CHECK(result.violations[i].layer == i + 1);
    }
}

TEST_CASE("A fill keeps one copy of each consecutive rounded vertex", "[sliver]") {
    Board board;
    Zone zone;
    zone.layers = 1;
    zone.fills.push_back({0, Polygon({{{0, 0}, {0.4, -0.4}, {100, 0}, {100, 100}, {0, 100}, {0, 100}}})});
    board.zones.push_back(zone);
    ZonePlaneIndex planes(board);
    const auto copper = layer_copper(board, 0, 5000, &planes);
    REQUIRE(copper);
    CHECK(*copper == polyset::simplify({{{{0, 0}, {100, 0}, {100, 100}, {0, 100}}, {}}}));
    CHECK_FALSE(planes.cache.slots.front().tried);
}

TEST_CASE("Sliver via circles keep their vertex order and check every centre", "[sliver]") {
    test::Pcb vias(false), drawings(false);
    vias.via(2, 2, 0.5, 0.2, "N").via(4, 2, 0.5, 0.2, "N").via(6, 2, 1, 0.2, "N");
    drawings.raw(R"((gr_circle (center 2 2) (end 2.25 2) (width 0) (fill yes) (layer "F.Cu"))
                    (gr_circle (center 4 2) (end 4.25 2) (width 0) (fill yes) (layer "F.Cu"))
                    (gr_circle (center 6 2) (end 6.5 2) (width 0) (fill yes) (layer "F.Cu")))");
    Board b = read_board(vias.str());
    Board circles = read_board(drawings.str());
    REQUIRE(circles.graphics.size() == 3);
    b.vias[1].at.x += 0.5;
    circles.graphics[1].geom.pts[0].x += 0.5;
    circles.graphics[1].geom.pts[1].x += 0.5;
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

TEST_CASE("Slivers keep separate circle templates for vias and pads of the same radius", "[sliver]") {
    test::Pcb p(false);
    p.via(0, 0, 0.4, 0.2, "N").via(2, 0, 1, 0.2, "N").via(4, 0, 0.4, 0.2, "N");
    p.raw(R"((footprint "P" (layer "F.Cu") (at 0 0)
        (pad "1" smd circle (at 0 2) (size 0.4 0.4) (layers "F.Cu"))
        (pad "2" smd circle (at 4 2 30) (size 0.400001 0.400001) (layers "F.Cu"))))");
    Board board = read_board(p.str());
    REQUIRE(board.pads.size() == 2);
    board.pads.back().at.x += 0.5;
    const auto copper = layer_copper(board, 0, 20000);
    REQUIRE(copper);
    REQUIRE(copper->size() == 5);
    int vias = 0, pads = 0;
    for (const auto& region : *copper) {
        const auto& ring = region.outline;
        REQUIRE_FALSE(ring.empty());
        if (ring.front().y > 1000000) {
            ++pads;
            REQUIRE(ring.size() == 16);
            const int centre = ring.front().x > 2000000 ? 4000001 : 0;
            CHECK(ring[0].x + ring[8].x == 2 * centre);
        } else if (ring.front().x < 1000000 || ring.front().x > 3000000) {
            ++vias;
            CHECK(ring.size() == 8);
        }
    }
    CHECK(vias == 2);
    CHECK(pads == 2);
    board.pads.back().at.y = INT32_MIN;
    CHECK_FALSE(layer_copper(board, 0, 20000));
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

TEST_CASE("Separate islands report slivers in full union order", "[sliver]") {
    // As in seed 104094224, the lower tip comes second in the file.
    test::Pcb p(false);
    p.raw(R"((gr_poly (pts (xy 0 0) (xy 1 0) (xy 1 1) (xy 5 1.5) (xy 1 2) (xy 1 3) (xy 0 3))
              (stroke (width 0)) (fill yes) (layer "F.Cu")))");
    p.raw(R"((gr_poly (pts (xy 10 5) (xy 11 5) (xy 11 6) (xy 15 6.5) (xy 11 7) (xy 11 8) (xy 10 8))
              (stroke (width 0)) (fill yes) (layer "F.Cu")))");
    const Board b = read_board(p.str());
    const auto full = layer_copper(b, 0, 5000);
    REQUIRE(full);
    const auto expected = polyset::slivers(*full);
    REQUIRE(expected.size() == 2);
    REQUIRE(expected.front().tip == polyset::Point{15000000, 6500000});
    for (int threads : {1, 8}) {
        DrcOptions opt;
        opt.threads = threads;
        opt.checks = CheckSet{};
        opt.checks.add(vt::kCopperSliver);
        const auto result = run_drc(b, Rules{}, opt);
        REQUIRE(result.sliver_layers_unchecked == 0);
        REQUIRE(result.violations.size() == expected.size());
        for (std::size_t i = 0; i < expected.size(); ++i) {
            CHECK(result.violations[i].pos.x == expected[i].tip.x);
            CHECK(result.violations[i].pos.y == expected[i].tip.y);
            CHECK(result.violations[i].actual == expected[i].angle);
        }
    }
}
