// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "fixtures.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/project.hpp"
#include "hd/report.hpp"

using namespace hd;
using hd::test::Pcb;

namespace {
const std::string both = "(constraint physical_clearance (min 0.25mm)) (constraint physical_hole_clearance (min 0.4mm))";

DrcResult physical(const Pcb& p, const std::string& text, bool all = true, const std::string& ignore = {}) {
    Board b = read_board(p.str(), nullptr, 0, reads::kAll | (all ? reads::kPhysical : 0u));
    Rules r;
    // These unit boards isolate physical gaps. Their items are deliberately disconnected.
    hd::test::ignore_dangling(r);
    if (!ignore.empty()) r.severities[ignore] = "ignore";
    r.clearance = r.hole_clearance = r.hole_to_hole = r.edge_clearance = 0;
    std::vector<std::vector<std::string>> layers;
    for (const auto& l : b.copper_layers) layers.push_back({l});
    r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)\n" + text, layers));
    REQUIRE(r.custom->errors.empty());
    for (const auto& rule : r.custom->rules) REQUIRE(rule.applied());
    return run_drc(b, r);
}
}  // namespace

TEST_CASE("Physical clearance uses a strict limit on one shared layer", "[physical]") {
    Pcb p(true, 2);
    p.segment(0, 0, 1, 0, .2, "F.Cu", "GND").segment(0, .45, 1, .45, .2, "F.Cu", "GND");
    p.segment(0, 0, 1, 0, .2, "B.Cu", "GND").segment(0, .449999, 1, .449999, .2, "B.Cu", "GND");
    auto r = physical(p, "(rule all (severity warning) " + both + ")");
    REQUIRE(r.violations.size() == 1);
    const auto& v = r.violations.front();
    CHECK(v.type == "clearance");
    CHECK(v.actual == Catch::Approx(249999));
    CHECK(v.pos.y == Catch::Approx(224999.5));
    CHECK(v.severity == "warning");
    CHECK(v.layer == 3);
    CHECK_FALSE(r.physical_unchecked);
    CHECK(physical(p, "(rule front (layer F.Cu) " + both + ")").violations.empty());
    CHECK(physical(p, "(rule front (layer F.Cu) " + both + ")", false).physical_unchecked);
}

TEST_CASE("A physical rule can give two drill findings and a body finding", "[physical]") {
    Pcb p(true, 2);
    p.via(0, 0, .6, .3, "SIG").via(.8, 0, .6, .3, "SIG");
    auto r = physical(p, "(rule all " + both + ")");
    REQUIRE(r.violations.size() == 3);
    int drills = 0;
    for (const auto& v : r.violations) {
        CHECK(v.layer == 0);
        CHECK(v.items.size() == 2);
        if (v.type == "hole_clearance") {
            ++drills;
            CHECK(v.actual == Catch::Approx(350000));
        }
    }
    CHECK(drills == 2);
    auto inner = physical(p, "(rule one (layer inner) " + both + ")");
    REQUIRE(inner.violations.size() == 3);
    CHECK(inner.violations[0].layer == 1);
    CHECK(physical(p, "(rule all " + both + ") (rule relax (severity ignore) " + both + ")").violations.empty());
}

TEST_CASE("The physical search tests straight tracks before conditional rules", "[physical]") {
    Pcb p;
    p.raw(R"((segment (start 35.99 10.400002) (end 36.01 10.400002) (width 0.2) (layer F.Cu) (net 1))
             (segment (start 36.99 10.400003) (end 38.01 10.400003) (width 0.2) (layer F.Cu) (net 1)))");
    for (const std::string layer : {"", "(layer F.Cu)"}) {
        const auto big = "(rule big " + layer + " (condition \"A.Type == 'Track' || B.Type == 'Track'\")"
                         " (constraint physical_clearance (min 1.5mm)))";
        CHECK(physical(p, big).violations.size() == 1);
        CHECK(physical(p, "(rule all " + layer + " (constraint physical_clearance (min 1.5mm)))").violations.size() == 1);
        for (const std::string type : {"physical_clearance", "physical_hole_clearance"}) {
            const auto small = "(rule small " + layer + " (constraint " + type + " (min 0.2mm)))";
            CHECK(physical(p, small + big).violations.empty());
        }
    }
}

TEST_CASE("One copper hit admits both drill directions at the conditional limit", "[physical]") {
    Pcb p;
    p.via(0, 0, .6, .3, "GND").via(.79, 0, .6, .3, "GND");
    p.via(0, 5, .6, .3, "GND").via(.8, 5, .6, .3, "GND");
    const auto r = physical(p, R"((rule small (layer F.Cu) (constraint physical_hole_clearance (min 0.2mm)))
        (rule big (layer F.Cu) (condition "A.Type == 'Via'") (constraint physical_hole_clearance (min 1.5mm))))");
    REQUIRE(r.violations.size() == 2);
    for (const auto& v : r.violations) {
        CHECK(v.type == "hole_clearance");
        CHECK(v.actual == Catch::Approx(340000));
    }
}

TEST_CASE("Physical clearance searches from either end of a large arc pair", "[physical]") {
    Pcb p;
    // The segments precede the arc. Only the query from the arc reaches
    // the first segment. The second is 1 nm outside that query.
    p.raw(R"((segment (start 14 6.699999) (end 14.01 6.699999) (width 0.2) (layer F.Cu) (net 1))
             (segment (start 20 6.699998) (end 20.01 6.699998) (width 0.2) (layer F.Cu) (net 1)))");
    p.arc(10, 10, 30, 10.1, 50, 10, 0.2, "F.Cu", "GND");
    const std::string limit = "(constraint physical_clearance (min 1.5mm))";
    const std::string conditional = "(rule arc (condition \"A.NetName == 'GND'\") " + limit + ")";
    for (const auto& rule : {std::string("(rule all ") + limit + ")", conditional}) {
        const auto result = physical(p, rule);
        REQUIRE(result.violations.size() == 1);
        CHECK(result.violations.front().actual == 0);
        CHECK(result.violations.front().items.front().index == 0);
    }
    CHECK(physical(p, "(rule small (constraint physical_clearance (min 1mm)))" + conditional).violations.empty());
}

TEST_CASE("The physical provider checks pads, arcs and the edge stroke", "[physical]") {
    Pcb p;
    p.raw(R"((footprint "R" (layer "F.Cu") (at 4 4)
        (pad "1" thru_hole circle (at 0 0) (size 1 1) (drill 0.7) (layers "*.Cu" "*.Mask") (net 1 "GND"))
        (pad "" np_thru_hole circle (at 1.2 0) (size 1 1) (drill 1) (layers "*.Cu" "*.Mask"))))");
    p.arc(3, 2.2, 4, 3.2, 5, 2.2, .2, "F.Cu", "GND");
    p.edge_rect(0, 0, 20, 20).segment(8, .36, 10, .36, .2, "F.Cu", "GND");
    auto r = physical(p, "(rule front (layer F.Cu) " + both + ")");
    REQUIRE(r.violations.size() == 6);
    bool stroke = false;
    for (const auto& v : r.violations) stroke |= v.actual == Catch::Approx(235000);
    CHECK(stroke);
    CHECK_FALSE(physical(p, "(rule mask (layer F.Mask) " + both + ")").violations.empty());
}

TEST_CASE("Technical layers separate footprints, graphics and drills", "[physical]") {
    Pcb p;
    p.via(0, 0, .6, .3, "SIG");
    p.raw(R"((footprint "R" (layer "F.Cu") (at 0 0)
        (fp_line (start -1 .5) (end 1 .5) (stroke (width 0.1)) (layer "F.Mask"))
        (fp_rect (start 3 3) (end 4 4) (stroke (width 0.05)) (layer "F.CrtYd")))
        (gr_rect (start 3.1 3.1) (end 3.2 3.2) (stroke (width 0.1)) (layer "F.CrtYd"))
        (gr_line (start 0 .5) (end 1 .5) (stroke (width 0.1)) (layer "B.Fab"))
        (gr_text "note" (at 0 0) (layer "B.Fab")))");
    auto mask = physical(p, "(rule tech (layer F.Mask) " + both + ")");
    REQUIRE(mask.violations.size() == 1);
    CHECK(mask.violations[0].type == "hole_clearance");
    CHECK(technical_name(mask.violations[0].layer) == "F.Mask");
    CHECK_FALSE(mask.physical_unchecked);
    auto court = physical(p, R"((rule court (layer "F.CrtYd") (condition "A.Type == 'Footprint'")
                               (constraint mechanical_clearance (min 0.2mm))))");
    REQUIRE(court.violations.size() == 2);
    CHECK(physical(p, "(rule all " + both + ")").physical_unchecked);
    CHECK(technical_layer("User.45") == kTechnicalBase + 62);
    CHECK(technical_name(kTechnicalBase + 63).empty());
}

TEST_CASE("Only a matching physical area can require unread silk text", "[physical]") {
    Pcb p(true, 2);
    p.via(5, 5, .6, .3, "GND");
    p.raw(R"((gr_text "note" (at 5 5) (layer "F.SilkS"))
        (zone (net 0) (layer "In1.Cu") (name "inner") (keepout (tracks not_allowed))
            (polygon (pts (xy 0 0) (xy 10 0) (xy 10 10) (xy 0 10)))))");
    auto check = [&](const std::string& condition) {
        return physical(p, "(rule area (condition \"" + condition + "\") " + both + ")").physical_unchecked;
    };
    CHECK_FALSE(check("A.intersectsArea('inner')"));
    CHECK_FALSE(check("B.intersectsKeepout('inner')"));
    CHECK(check("!A.intersectsArea('inner')"));
    CHECK(check("A.intersectsArea('inner') || B.Type == 'Via'"));
    p.raw(R"((zone (net 0) (layer "F.SilkS") (name "silk") (keepout (tracks not_allowed))
            (polygon (pts (xy 0 0) (xy 10 0) (xy 10 10) (xy 0 10)))))");
    CHECK(check("A.intersectsArea('silk')"));
}

TEST_CASE("A round rectangle and a line on F.Fab use the technical graphics", "[physical]") {
    Pcb p;
    p.raw(R"((gr_rect (start 15 8) (end 18 9.8) (radius 0.3)
                      (stroke (width 0.1)) (fill yes) (layer "F.Fab"))
             (gr_line (start 15 10) (end 18 10) (stroke (width 0.1)) (layer "F.Fab")))");
    const auto r = physical(p, "(rule fab (layer F.Fab) " + both + ")");
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations.front().type == "clearance");
    CHECK(technical_name(r.violations.front().layer) == "F.Fab");
}

TEST_CASE("Internal physical clearance has one item", "[physical]") {
    Pcb p;
    p.raw(R"((gr_poly (pts (xy 0 0) (xy 3 0) (xy 3 .2) (xy 0 .2))
                 (stroke (width 0.05)) (fill no) (layer "F.Cu"))
        (gr_arc (start 5 0) (mid 6 1) (end 7 0) (stroke (width 0.05)) (layer "F.Cu"))
        (gr_curve (pts (xy 9 0) (xy 10 0) (xy 11 1) (xy 12 1)) (stroke (width 0.1)) (layer "F.Cu")))");
    auto r = physical(p, "(rule all " + both + ")");
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].items.size() == 1);
    CHECK(r.violations[0].actual == Catch::Approx(200000));
}

TEST_CASE("A physical rule uses the fill on copper and the outline on technical layers", "[physical]") {
    Pcb p;
    p.via(0, 0, .6, .3, "GND");
    p.raw(R"((zone (net 1) (layer "F.Cu") (fill yes)
         (polygon (pts (xy -2 -2) (xy 4 -2) (xy 4 2) (xy -2 2)))
         (filled_polygon (layer "F.Cu") (pts (xy .5 -1) (xy 1 -1) (xy 1 1) (xy .5 1) (xy .5 .2) (xy .6 .2)
             (xy .9 .2) (xy .9 .1) (xy .6 .1) (xy .6 .2) (xy .5 .2)))
         (filled_polygon (layer "F.Cu") (pts (xy 1.2 -1) (xy 2 -1) (xy 2 1) (xy 1.2 1))))
         (zone (net 0) (layer "F.Fab") (polygon (pts (xy 3 3) (xy 4 3) (xy 4 4) (xy 3 4))))
         (gr_line (start 3 4.2) (end 4 4.2) (stroke (width 0.1)) (layer "F.Fab")))");
    auto r = physical(p, "(rule all " + both + ")");
    REQUIRE(r.violations.size() == 7);
}

TEST_CASE("A technical graphic can select the zone of the physical pair", "[physical]") {
    Pcb p;
    p.raw(R"((zone (net 0) (layer F.Fab) (polygon (pts (xy 3 3) (xy 6 3) (xy 6 6) (xy 3 6))))
             (gr_line (start 4 6.1) (end 5 6.1) (stroke (width 0.1)) (layer F.Fab))
             (gr_line (start 4 4) (end 5 4) (stroke (width 0.1)) (layer F.Fab)))");
    const auto r = physical(p, R"x((rule pair (layer F.Fab) (condition "A.intersectsArea('B')")
                                           (constraint physical_clearance (min 0.2mm))))x");
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations.front().gap <= 0);
}

TEST_CASE("Rules that select unread items remain unapplied", "[physical]") {
    auto f = parse_rule_file("(version 1) (rule skip (condition \"A.Type == 'Via' && B.Type == 'Text'\") " + both + ")", {{"F.Cu"}});
    REQUIRE(f.rules.size() == 1);
    CHECK_FALSE(f.rules[0].applied());
}

TEST_CASE("Mask openings use the via body, exposed graphics and track margins", "[physical]") {
    Pcb p;
    p.raw(R"((setup (tenting front back) (pad_to_mask_clearance 0.05))
        (via (at 0 0) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (tenting (front no) (back yes)) (net 1))
        (via (at 2 0) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net 1))
        (gr_line (start -1 .5) (end 3 .5) (stroke (width 0.1)) (layer "F.Mask"))
        (segment (start 4 0) (end 6 0) (width 0.2) (layers "F.Cu" "F.Mask") (net 1))
        (gr_line (start 4 .38) (end 6 .38) (stroke (width 0.1)) (layers "F.Cu" "F.Mask") (net 1)))");
    auto result = physical(p, "(rule mask (layer F.Mask) (constraint physical_clearance (min 0.2mm)))");
    REQUIRE(result.violations.size() == 2);
    for (const auto& v : result.violations) {
        CHECK(technical_name(v.layer) == "F.Mask");
        CHECK((v.actual == Catch::Approx(150000) || v.actual == Catch::Approx(180000)));
    }
}

TEST_CASE("An edge stroke has the group of its outline", "[physical]") {
    Pcb p;
    p.raw(R"((gr_rect (start 0 0) (end 2 -2) (stroke (width 0.1)) (layer "Edge.Cuts") (uuid "abcd"))
        (group "edge" (uuid "1234") (members "abcd")))");
    p.segment(0, .3, 2, .3, .2, "F.Cu", "GND");
    auto result = physical(p, R"RULE((rule g (layer F.Cu) (condition "A.memberOfGroup('edge')")
                                    (constraint physical_clearance (min 0.2mm))))RULE");
    REQUIRE(result.violations.size() == 1);
    CHECK(result.violations[0].actual == Catch::Approx(150000));
}

TEST_CASE("An ignored physical check does not hide a finding on another layer", "[physical]") {
    Pcb p;
    p.via(0, 0, .6, .3, "GND").via(.8, 0, .6, .3, "GND");
    auto result = physical(p, "(rule body (layer F.Cu) (constraint physical_clearance (min 0.25mm)))"
                              "(rule drill (layer B.Cu) (constraint physical_hole_clearance (min 0.4mm)))", true, "clearance");
    REQUIRE(result.violations.size() == 2);
    for (const auto& v : result.violations) {
        CHECK(v.type == "hole_clearance");
        CHECK(v.layer == 1);
    }
    auto body = physical(p, "(rule all " + both + ")", true, "hole_clearance");
    REQUIRE(body.violations.size() == 1);
    CHECK(body.violations[0].type == "clearance");
}

TEST_CASE("Unflashed inner holes and piercing pads match KiCad effective shapes", "[physical]") {
    Pcb p(true, 2);
    p.raw(R"((via (at 10 10) (size 1.0) (drill 0.4) (layers "F.Cu" "B.Cu")
            (remove_unused_layers yes) (keep_end_layers yes) (net 1))
        (via (at 10 16) (size 1.0) (drill 0.4) (layers "F.Cu" "B.Cu")
            (remove_unused_layers yes) (keep_end_layers yes) (net 1))
        (footprint "P0" (layer "F.Cu") (at 20 10)
            (pad "1" thru_hole circle (at 0 0) (size 1.2 1.2) (drill 0.6)
                (layers "*.Cu" "*.Mask") (remove_unused_layers yes) (keep_end_layers yes) (net 1 "S")))
        (footprint "P1" (layer "F.Cu") (at 20 16)
            (pad "1" thru_hole circle (at 0 0) (size 1.2 1.2) (drill 0.6)
                (layers "*.Cu" "*.Mask") (remove_unused_layers yes) (keep_end_layers yes) (net 1 "S")))
        (footprint "PFB" (layer "F.Cu") (at 30 10)
            (pad "1" thru_hole circle (at 0 0) (size 1.2 1.2) (drill 0.6)
                (layers "F.Cu" "B.Cu" "*.Mask") (remove_unused_layers yes) (keep_end_layers yes) (net 1 "S")))
        (footprint "NFB1" (layer "F.Cu") (at 40 10)
            (pad "" np_thru_hole circle (at 0 0) (size 0.6 0.6) (drill 0.6) (layers "F.Cu" "B.Cu")))
        (footprint "NFB2" (layer "F.Cu") (at 40 16)
            (pad "" np_thru_hole circle (at 0 0) (size 0.6 0.6) (drill 0.6) (layers "F.Cu" "B.Cu")))
        (footprint "NM" (layer "F.Cu") (at 50 10)
            (pad "" np_thru_hole circle (at 0 0) (size 0.6 0.6) (drill 0.6) (layers "*.Mask")))
        (zone (net 1) (layer "In1.Cu") (fill yes)
            (polygon (pts (xy 40.65 14.5) (xy 43 14.5) (xy 43 17.5) (xy 40.65 17.5)))
            (filled_polygon (layer "In1.Cu") (pts (xy 40.65 14.5) (xy 43 14.5) (xy 43 17.5) (xy 40.65 17.5))))
        (gr_line (start 49 10.7) (end 51 10.7) (stroke (width 0.1)) (layer "F.SilkS"))
        (gr_line (start 49 9.3) (end 51 9.3) (stroke (width 0.1)) (layer "F.Mask")))");
    p.segment(10.65, 8.5, 10.65, 11.5, 0.2, "In1.Cu", "S")
     .segment(10.85, 14.5, 10.85, 17.5, 0.2, "In1.Cu", "S")
     .segment(20.75, 8.5, 20.75, 11.5, 0.2, "In1.Cu", "S")
     .segment(20.95, 14.5, 20.95, 17.5, 0.2, "In1.Cu", "S")
     .segment(30.75, 8.5, 30.75, 11.5, 0.2, "In1.Cu", "S")
     .segment(40.75, 8.5, 40.75, 11.5, 0.2, "In1.Cu", "S")
     .segment(50.75, 8.5, 50.75, 11.5, 0.2, "F.Cu", "S")
     .segment(50.75, 8.5, 50.75, 11.5, 0.2, "In1.Cu", "S");
    auto r = physical(p, R"RULE(
        (rule in1 (layer "In1.Cu") (constraint physical_clearance (min 0.5mm))
            (constraint physical_hole_clearance (min 0.5mm)))
        (rule front (layer "F.Cu") (constraint physical_clearance (min 0.5mm))
            (constraint physical_hole_clearance (min 0.5mm)))
        (rule silk (layer "F.SilkS") (constraint physical_clearance (min 0.5mm))
            (constraint physical_hole_clearance (min 0.5mm)))
        (rule mask (layer "F.Mask") (constraint physical_clearance (min 0.5mm))
            (constraint physical_hole_clearance (min 0.5mm))))RULE");
    REQUIRE(r.violations.size() == 10);
    int clearances = 0, holes = 0;
    for (const auto& v : r.violations) {
        CHECK(v.actual == Catch::Approx(350000));
        if (v.type == "clearance") ++clearances;
        if (v.type == "hole_clearance") ++holes;
    }
    CHECK(clearances == 5);
    CHECK(holes == 5);
}

TEST_CASE("Island-to-island physical clearance ignores slits and holes on the second island", "[physical]") {
    Pcb p(true, 2);
    p.raw(R"((zone (net 1) (layer "In1.Cu") (fill yes)
        (polygon (pts (xy 10 24) (xy 26 24) (xy 26 34) (xy 10 34)))
        (filled_polygon (layer "In1.Cu") (pts (xy 10 24) (xy 15 24) (xy 15 34) (xy 10 34)))
        (filled_polygon (layer "In1.Cu") (pts (xy 15.3 24) (xy 25 24) (xy 25 29) (xy 23 29)
            (xy 23 26) (xy 15.4 26) (xy 15.4 32) (xy 23 32) (xy 23 29) (xy 25 29) (xy 25 34) (xy 15.3 34)))))");
    auto r = physical(p, "(rule in1 (layer In1.Cu) (constraint physical_clearance (min 0.5mm)))");
    REQUIRE(r.violations.size() == 3);
    for (const auto& v : r.violations) {
        CHECK(v.type == "clearance");
        CHECK(v.items.size() == 1);
        CHECK(v.actual == Catch::Approx(300000));
    }
}

TEST_CASE("PTH pads expand to inner copper layers unless the footprint has a custom stackup", "[physical]") {
    Pcb p(true, 2);
    p.raw(R"((footprint "NFB_A" (layer "F.Cu") (at 10 10)
            (pad "" np_thru_hole circle (at 0 0) (size 0.6 0.6) (drill 0.6) (layers "F.Cu" "B.Cu")))
        (footprint "NFB_B" (layer "F.Cu") (at 10.9 10)
            (pad "" np_thru_hole circle (at 0 0) (size 0.6 0.6) (drill 0.6) (layers "F.Cu" "B.Cu")))
        (footprint "PTH_A" (layer "F.Cu") (at 20 10)
            (pad "1" thru_hole circle (at 0 0) (size 1.2 1.2) (drill 0.6)
                (layers "F.Cu" "B.Cu" "*.Mask") (remove_unused_layers yes) (keep_end_layers yes) (net 1 "S")))
        (footprint "PTH_B" (layer "F.Cu") (at 20.9 10)
            (pad "1" thru_hole circle (at 0 0) (size 1.2 1.2) (drill 0.6)
                (layers "F.Cu" "B.Cu" "*.Mask") (remove_unused_layers yes) (keep_end_layers yes) (net 1 "S")))
        (footprint "PP1" (layer "F.Cu") (at 30 10)
            (pad "1" thru_hole circle (at 0 0) (size 1.2 1.2) (drill 0.6) (layers "F.Cu" "B.Cu" "*.Mask") (net 1 "S")))
        (footprint "PP2" (layer "F.Cu") (at 30.9 10)
            (pad "1" thru_hole circle (at 0 0) (size 1.2 1.2) (drill 0.6) (layers "F.Cu" "B.Cu" "*.Mask") (net 1 "S")))
        (footprint "CS1" (layer "F.Cu") (at 40 10)
            (stackup (layer "F.Cu") (layer "B.Cu"))
            (pad "1" thru_hole circle (at 0 0) (size 1.2 1.2) (drill 0.6) (layers "F.Cu" "B.Cu" "*.Mask") (net 1 "S")))
        (footprint "CS2" (layer "F.Cu") (at 40.9 10)
            (stackup (layer "F.Cu") (layer "B.Cu"))
            (pad "1" thru_hole circle (at 0 0) (size 1.2 1.2) (drill 0.6) (layers "F.Cu" "B.Cu" "*.Mask") (net 1 "S")))
        (footprint "CS3" (layer "F.Cu") (at 50 10)
            (stackup (layer "F.Cu") (layer "B.Cu"))
            (pad "1" thru_hole circle (at 0 0) (size 1.2 1.2) (drill 0.6) (layers "F.Cu" "B.Cu" "*.Mask") (net 1 "S"))))");
    p.segment(50.75, 8.5, 50.75, 11.5, 0.2, "In1.Cu", "S");
    auto r = physical(p, "(rule in1 (layer In1.Cu) (constraint physical_clearance (min 0.5mm)) "
                         "(constraint physical_hole_clearance (min 0.5mm)))");
    REQUIRE(r.violations.size() == 8);
    int unflashed = 0, full = 0, piercing = 0;
    for (const auto& v : r.violations) {
        CHECK(v.layer == 1);
        if (v.actual == Catch::Approx(300000)) ++unflashed;
        else if (v.actual == Catch::Approx(0)) ++full;
        else if (v.actual == Catch::Approx(350000)) ++piercing;
    }
    CHECK(unflashed == 3);
    CHECK(full == 3);
    CHECK(piercing == 2);
}

TEST_CASE("A drawing after layer 63 keeps its identity with physical rules", "[physical][text]") {
    // With 32 copper layers, User.33 has index 64 in the board's drawing list.
    std::string file = "(kicad_pcb (version 20241229) (layers (0 F.Cu signal) (2 B.Cu signal)";
    for (int i = 1; i <= 30; ++i)
        file += " (" + std::to_string(i * 2 + 2) + " In" + std::to_string(i) + ".Cu signal)";
    for (int i = 1; i <= 33; ++i)
        file += " (" + std::to_string(i * 2 + 37) + " User." + std::to_string(i) + " user)";
    file += R"()
        (gr_line (start 0 0) (end 1 0) (layer User.33) (uuid g))
        (gr_text "T" (at 2 2) (layer User.33) (uuid txt))))";
    for (bool physical_geometry : {false, true}) {
        const Board board = read_board(file, nullptr, 1, reads::kAll | reads::kDrawings | (physical_geometry ? reads::kPhysical : 0u));
        REQUIRE(board.drawings.size() == 1);
        CHECK(board.drawings.front().layer == kTechLayer + 32);
        REQUIRE(board.physical_graphics.size() == (physical_geometry ? 1 : 0));
        if (physical_geometry) CHECK(technical_name(board.physical_graphics[0].layer) == "User.33");
        Rules rules;
        rules.custom = std::make_shared<RuleFile>(parse_rule_file(
            "(version 1) (rule ban (layer User.33) (constraint disallow graphic text))", {{"F.Cu"}, {"B.Cu"}}));
        REQUIRE(rules.custom->errors.empty());
        DrcOptions opt;
        opt.checks = CheckSet::none();
        opt.checks.add(vt::kNotAllowed);
        const auto checked = run_drc(board, rules, opt);
        REQUIRE(checked.violations.size() == 2);
        for (const auto& v : checked.violations) {
            CHECK(v.type == "items_not_allowed");
            CHECK(v.layer == board.drawings.front().layer);
        }
    }
}

TEST_CASE("A physical condition reads the line widths of both technical graphics", "[physical]") {
    Pcb p;
    p.raw(R"((gr_line (start 0 6) (end 1 6) (stroke (width 0.4)) (layer F.Cu))
             (gr_line (start 0 0) (end 1 0) (stroke (width 0.1)) (layer F.Fab))
             (gr_line (start 0 .2) (end 1 .2) (stroke (width 0.1)) (layer F.Fab)))");
    const auto result = physical(p, R"((rule fab (layer F.Fab)
        (condition "A.Line_Width == 0.1mm && B.Line_Width == 0.1mm")
        (constraint physical_clearance (min 0.25mm))))");
    REQUIRE(result.violations.size() == 1);
    CHECK(technical_name(result.violations.front().layer) == "F.Fab");
}

TEST_CASE("Physical rules match technical layer aliases in selectors and conditions", "[physical]") {
    const auto b = read_board(R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (39 User.1 user "Inspection"))
        (zone (name inspect) (layer User.1) (keepout (tracks allowed))
            (polygon (pts (xy 0 0) (xy 3 0) (xy 3 2) (xy 0 2))))
        (gr_line (start 1 3) (end 2 3) (stroke (width 0.1)) (layer User.1))
        (gr_line (start 1 3.2) (end 2 3.2) (stroke (width 0.1)) (layer User.1))
        (gr_line (start 1 1) (end 2 1) (stroke (width 0.1)) (layer User.1))
        (gr_line (start 1 1.2) (end 2 1.2) (stroke (width 0.1)) (layer User.1))))",
        nullptr, 1, reads::kAll | reads::kPhysical);
    Rules rules;
    rules.custom = std::make_shared<RuleFile>(parse_board_rules(R"x((version 1)
        (rule alias (layer "Insp*") (condition "A.Layer == 'Inspection' && L.Layer == 'User.1' && A.intersectsArea('inspect')")
                    (constraint physical_clearance (min 0.2mm))))x", b));
    REQUIRE(rules.custom->errors.empty());
    const auto result = run_drc(b, rules);
    CHECK(count_by_type(result).at(vt::kClearance) == 1);
}

TEST_CASE("Physical exclusions keep an unconfirmed technical marker active", "[physical][exclusions]") {
    const Board board = read_board(R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (35 F.Fab user))
        (gr_rect (start 0 0) (end 2 1) (stroke (width 0)) (fill yes) (layer F.Fab)
            (uuid 00000000-0000-4000-8000-000000000001))
        (gr_line (start 0 1.2) (end 2 1.2) (stroke (width 0.1)) (layer F.Fab)
            (uuid 00000000-0000-4000-8000-000000000002))))", nullptr, 1, reads::kAll | reads::kPhysical);
    Rules rules;
    rules.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1) (rule fab (layer F.Fab) (constraint physical_clearance (min 0.25mm)))", {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(board.physical_graphics.size() == 2);
    rules.exclusions.push_back({"clearance", 0, 0, board.physical_graphics[0].uuid, board.physical_graphics[1].uuid, ""});
    DrcOptions opt;
    opt.checks = CheckSet::none();
    opt.checks.add(vt::kClearance);
    const auto result = run_drc(board, rules, opt);
    REQUIRE(result.violations.size() == 1);
    CHECK(result.exclusions_unconfirmed == 1);
    CHECK_FALSE(result.violations.front().excluded());
}

TEST_CASE("Physical drill findings follow UUID byte order after a body check", "[physical]") {
    Pcb p;
    p.raw(R"((via (at 5 5) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (net 1)
                (uuid "B0000000-0000-4000-8000-000000000000"))
             (via (at 5.8 5) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (net 1)
                (uuid "a0000000-0000-4000-8000-000000000000")))");
    for (const std::string ignore : {"", "clearance"}) {
        const auto r = physical(p, "(rule pair " + both + ")", true, ignore);
        int holes = 0;
        for (const auto& v : r.violations) {
            if (v.type != vt::kHoleClearance) continue;
            ++holes;
            CHECK(v.hole_first == ignore.empty());
        }
        CHECK(holes == 2);
    }
}

TEST_CASE("Physical drill checks start with the native silk drawing", "[physical]") {
    for (const std::string pair : {
             R"((via (at 5 5) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (net 1))
                (gr_line (start 5.5 3) (end 5.5 7) (stroke (width 0.2)) (layer F.SilkS)))",
             R"((via (at 5 5) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (net 1))
                (footprint "Lib:X" (layer F.Cu) (at 5 5)
                    (fp_line (start 0.5 -2) (end 0.5 2) (stroke (width 0.2)) (layer F.SilkS))))",
             R"((footprint "Lib:X" (layer F.Cu) (at 5 5)
                    (pad "1" thru_hole circle (at 0 0) (size 1 1) (drill 0.4) (layers "*.Cu" "*.Mask"))
                    (fp_line (start 0.5 -2) (end 0.5 2) (stroke (width 0.2)) (layer F.SilkS))))"}) {
        CAPTURE(pair);
        const auto r = physical(Pcb().raw(pair), "(rule silk (layer F.SilkS) (constraint physical_hole_clearance (min 0.4mm)))",
                                true, vt::kSilkMask);
        REQUIRE(r.violations.size() == 1);
        const auto& v = r.violations.front();
        REQUIRE(v.type == vt::kHoleClearance);
        CHECK(v.items[v.hole_first ? 1 : 0].kind == ItemKind::Graphic);
    }
}

TEST_CASE("Without a positive body rule physical drill checks visit tracks and vias in file order", "[physical]") {
    for (bool via_first : {false, true}) {
        CAPTURE(via_first);
        Pcb p;
        if (via_first) p.via(5, 5, .6, .3, "GND");
        p.segment(5.5, 3, 5.5, 7, .2, "F.Cu", "GND");
        if (!via_first) p.via(5, 5, .6, .3, "GND");
        const auto r = physical(p, "(rule copper (layer F.Cu) (constraint physical_hole_clearance (min 0.4mm)))");
        REQUIRE(r.violations.size() == 1);
        const auto& v = r.violations.front();
        REQUIRE(v.type == vt::kHoleClearance);
        CHECK(v.items[v.hole_first ? 1 : 0].kind == (via_first ? ItemKind::Via : ItemKind::Track));
    }
}

TEST_CASE("A zone wider than the polygon arithmetic limit leaves physical clearance incomplete", "[physical]") {
    Pcb p;
    p.raw(R"((zone (net 0) (layer F.Cu) (fill yes)
        (polygon (pts (xy -1100 4) (xy 1100 4) (xy 1100 14) (xy -1100 14)))
        (filled_polygon (layer F.Cu) (pts (xy -1100 4) (xy 1100 4) (xy 1100 14) (xy -1100 14)))))");
    const auto r = physical(p, "(rule pour (layer F.Cu) (constraint physical_clearance (min 0.25mm)))");
    CHECK(r.physical_unchecked);
}
