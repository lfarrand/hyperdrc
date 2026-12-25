// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "hd/dru.hpp"
#include "hd/project.hpp"
#include "hd/report.hpp"

using namespace hd;

namespace {
Board silk_board(const std::string& items) {
    return read_board(R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (7 B.SilkS user)
                (1 F.Mask user) (3 B.Mask user) (25 Edge.Cuts user)))" + items + ")");
}

Rules silk_rules(const std::string& rule) {
    Rules r;
    r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)" + rule, {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(r.custom->errors.empty());
    return r;
}

std::string fixture(const char* name) {
    std::ifstream in(std::filesystem::path(__FILE__).parent_path() / "kicad" / name);
    REQUIRE(in.good());
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}
}  // namespace

TEST_CASE("KiCad silk fixture checks fields, boxes, graphics, apertures and milled edges", "[silk]") {
    const auto b = read_board(fixture("silk.kicad_pcb"));
    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(fixture("silk.kicad_pro")), r, notes);
    CHECK(r.silk_clearance == 100000);
    r.custom = std::make_shared<RuleFile>(parse_rule_file(fixture("silk.kicad_dru"), {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(custom_rules_complete(r));
    REQUIRE(b.items_not_checked == 0);
    const auto result = run_drc(b, r);
    const auto counts = count_by_type(result);
    CHECK(counts.at(vt::kSilkOverlap) == 9);
    CHECK(counts.at(vt::kSilkEdge) == 5);
    CHECK(counts.at(vt::kSilkMask) == 6);
    int errors = 0;
    for (const auto& v : result.violations) {
        REQUIRE(v.items.size() == 2);
        CHECK_FALSE(describe(b, v).empty());
        if (v.severity == "error") {
            ++errors;
            CHECK(rule_name(r, v) == "Separate labels");
            CHECK(v.required == 300000);
        }
    }
    CHECK(errors == 2);
    std::ostringstream report;
    write_json(report, b, r, result, "silk");
    CHECK(report.str().find("silkscreen overlaps") != std::string::npos);
    CHECK(report.str().find("F.Mask") != std::string::npos);
}

TEST_CASE("Silk has a strict gap with no epsilon and skips hidden fields", "[silk]") {
    const auto b = silk_board(R"(
        (gr_line (start 0 0) (end 2 0) (width 0.2) (layer F.SilkS))
        (gr_line (start 0 0) (end 2 0) (width 0.2) (layer F.SilkS))
        (footprint X (layer F.Cu) (at 0 0)
            (property Reference R1 (hide yes) (layer F.SilkS))
            (fp_line (start 0 0.3) (end 2 0.3) (width 0.2) (layer F.SilkS))
            (fp_line (start 0 0.3) (end 2 0.3) (width 0.2) (layer F.SilkS))))");
    Rules r;
    r.silk_clearance = 100000;
    CHECK(run_drc(b, r).violations.empty());
    r.silk_clearance += 1;
    CHECK(count_by_type(run_drc(b, r)).at(vt::kSilkOverlap) == 4);
    r = silk_rules("(rule skip (severity ignore) (constraint silk_clearance (min 0.2mm)))");
    CHECK(run_drc(b, r).violations.empty());
    CHECK_FALSE(custom_rules_complete(silk_rules(
            R"x((rule area (condition "A.intersectsArea('A')") (constraint silk_clearance (min 1mm))))x")));
}

TEST_CASE("The copper edge search precedes the silk gap and the epsilon", "[silk]") {
    const auto b = silk_board(R"(
        (gr_line (start 0 0) (end 4 0) (width 1) (layer Edge.Cuts))
        (gr_line (start 1 0.15) (end 2 0.15) (width 0.1) (layer F.SilkS)))");
    Rules r;
    r.silk_clearance = 100000 + r.epsilon;
    CHECK(run_drc(b, r).violations.empty());
    r.silk_clearance += 1;
    CHECK(count_by_type(run_drc(b, r)).at(vt::kSilkEdge) == 1);
    r.edge_clearance = 0;
    CHECK(run_drc(b, r).violations.empty());
}

TEST_CASE("Via tenting inherits each side and track openings use the board margin", "[silk]") {
    const auto b = silk_board(R"(
        (setup (tenting front) (pad_to_mask_clearance 0.3))
        (via (at 0 0) (size 1) (drill 0.4) (layers F.Cu B.Cu))
        (via (at 4 0) (size 1) (drill 0.4) (layers F.Cu B.Cu) (tenting (front no) (back yes)))
        (segment (start 6 0.3) (end 8 0.3) (width 0.1) (layers F.Cu F.Mask))
        (gr_line (start -1 0) (end 9 0) (width 0.1) (layer F.SilkS))
        (gr_line (start -1 0) (end 9 0) (width 0.1) (layer B.SilkS)))");
    REQUIRE(b.vias.size() == 2);
    CHECK(b.vias[0].tented == MaskSides{true, false});
    CHECK(b.vias[1].tented == MaskSides{false, true});
    CHECK(count_by_type(run_drc(b, Rules{})).at(vt::kSilkMask) == 3);
}

TEST_CASE("Pads can be on silk and copper graphics can open the mask", "[silk]") {
    auto b = silk_board(R"(
        (footprint X (layer F.Cu) (at 0 0)
            (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.SilkS)))
        (gr_circle (center 0 0) (end 1 0) (fill yes) (layers F.Cu F.Mask))
        (gr_poly (pts (xy -1 -1) (xy 1 -1) (xy 0 1)) (fill yes)
            (stroke (width -0.000001)) (layer F.SilkS)))");
    set_max_error(b, 5000);
    const auto counts = count_by_type(run_drc(b, Rules{}));
    CHECK(counts.at(vt::kSilkMask) == 1);
    CHECK(counts.at(vt::kSilkOverlap) == 1);
}

TEST_CASE("Unsupported mask and silk geometry keeps the board incomplete", "[silk]") {
    const auto b = silk_board(R"(
        (setup (solder_mask_min_width 0.1))
        (gr_text "A" (layer F.SilkS) (effects (font (face "outline"))))
        (gr_text "A" (layer B.Mask knockout))
        (zone (layer F.Mask) (fill yes)))");
    CHECK(b.items_not_checked == 4);
    CHECK(b.unread_copper == 0);
    CHECK(b.notes.size() == 4);
}

TEST_CASE("A trailing line break does not move a silk label", "[silk]") {
    const auto b = silk_board(R"(
        (gr_text "I" (at 1 1) (layer F.SilkS))
        (gr_text "I\n" (at 1 1) (layer B.SilkS)))");
    REQUIRE(b.texts[0].strokes.size() == 1);
    REQUIRE(b.texts[1].strokes.size() == 1);
    CHECK(b.texts[0].strokes[0].a.y == b.texts[1].strokes[0].a.y);
}

TEST_CASE("Split labels cross the edge and a custom target can be copper", "[silk]") {
    const auto b = read_board(fixture("silk_edges.kicad_pcb"));
    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(fixture("silk_edges.kicad_pro")), r, notes);
    r.custom = std::make_shared<RuleFile>(parse_rule_file(fixture("silk_edges.kicad_dru"), {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(custom_rules_complete(r));
    const auto result = run_drc(b, r);
    CHECK(count_by_type(result).at(vt::kSilkEdge) == 2);
    CHECK(count_by_type(result).at(vt::kSilkOverlap) == 3);
    REQUIRE(result.violations.size() == 5);
    int custom = 0;
    for (const auto& v : result.violations) {
        if (v.severity != "error") continue;
        CHECK(v.required == 200000);
        ++custom;
    }
    CHECK(custom == 2);
}

TEST_CASE("A stroke knockout has a frame and an unchecked interior", "[silk]") {
    const auto b = silk_board(R"(
        (gr_text "I" (at 10 10) (layer F.SilkS knockout) (effects (font (size 2.1 2.1) (thickness 0.2))))
        (gr_line (start 10.2 10) (end 11 10) (width 0.1) (layer F.SilkS))
        (gr_line (start 10 9.5) (end 10 10.5) (width 0.1) (layer F.SilkS)))");
    CHECK(b.items_not_checked == 1);
    CHECK(count_by_type(run_drc(b, Rules{})).at(vt::kSilkOverlap) == 1);
}

TEST_CASE("Silk arcs meet rings and the board outline", "[silk]") {
    const auto b = silk_board(R"(
        (gr_circle (center 0 0) (end 5 0) (width 0.1) (fill no) (layer Edge.Cuts))
        (gr_circle (center 0 0) (end 5 0) (width 0.1) (fill no) (layer F.SilkS))
        (footprint X (layer F.Cu) (at 0 0)
          (fp_circle (center 1 0) (end 6 0) (width 0.1) (fill no) (layer F.SilkS))
          (fp_circle (center 7 0) (end 8.97 0) (width 0.1) (fill no) (layer F.SilkS))
          (fp_circle (center 0.5 0) (end 4.97 0) (width 0.1) (fill no) (layer F.SilkS))
          (fp_circle (center 0 0) (end 4.97 0) (width 0.1) (fill no) (layer F.SilkS))
          (fp_arc (start 5 0) (mid 4 -1) (end 5 -2) (width 0.1) (layer F.SilkS))
          (pad 1 smd rect (size 1 1) (at 0 5) (layers F.Cu F.Mask))))");
    const auto result = run_drc(b, Rules{});
    const auto counts = count_by_type(result);
    CHECK(counts.at(vt::kSilkEdge) >= 4);
    CHECK(counts.at(vt::kSilkOverlap) >= 3);
    CHECK(counts.at(vt::kSilkMask) >= 1);
}

TEST_CASE("A mask hit takes precedence over the same copper target", "[silk]") {
    const auto b = silk_board(R"(
        (gr_text I (at 10 10) (layer F.SilkS))
        (footprint X (layer F.Cu) (at 10 10)
          (pad 1 smd rect (size 1 1) (at 0 0) (layers F.Cu F.Mask)))
        (gr_text I (at 20 20) (layer F.SilkS))
        (zone (layer F.Cu) (fill yes) (polygon (pts (xy 19 19) (xy 21 19) (xy 21 21) (xy 19 21)))
          (filled_polygon (layer F.Cu) (pts (xy 19 19) (xy 21 19) (xy 21 21) (xy 19 21)))))");
    auto r = silk_rules("(rule outer (layer F.Cu) (constraint silk_clearance (min 0.1mm)))");
    const auto result = run_drc(b, r);
    CHECK(count_by_type(result).at(vt::kSilkMask) == 1);
    CHECK(count_by_type(result).at(vt::kSilkOverlap) == 1);
}

TEST_CASE("An ignored mask silk_clearance rule emits no violation", "[silk]") {
    const auto b = silk_board(R"(
        (footprint P1 (layer F.Cu) (at 10 10)
          (pad 1 smd rect (size 2 2) (at 0 0) (layers F.Cu F.Mask)))
        (gr_line (start 9 10) (end 11 10) (width 0.2) (layer F.SilkS))
        (footprint P2 (layer B.Cu) (at 20 10)
          (pad 1 smd rect (size 2 2) (at 0 0) (layers B.Cu B.Mask)))
        (gr_line (start 19 10) (end 21 10) (width 0.2) (layer B.SilkS)))");
    const auto r = silk_rules(R"(
        (rule ign_f (layer F.Mask) (severity ignore) (constraint silk_clearance (min 0.2mm)))
        (rule ign_b (layer B.Mask) (severity ignore) (constraint silk_clearance (min 0.2mm))))");
    CHECK(run_drc(b, r).violations.empty());
}

TEST_CASE("A tented via uses its hole diameter under a custom outer-copper silk_clearance rule", "[silk]") {
    const auto b = silk_board(R"(
        (via (at 10 10) (size 2.0) (drill 0.4) (layers F.Cu B.Cu) (tenting (front yes) (back yes)) (uuid v1))
        (gr_line (start 8 10.65) (end 12 10.65) (width 0.1) (layer F.SilkS) (uuid s-pass))
        (gr_line (start 8 10.35) (end 12 10.35) (width 0.1) (layer F.SilkS) (uuid s-fail))
        (via (at 20 10) (size 2.0) (drill 0) (layers F.Cu B.Cu) (tenting (front yes) (back yes)) (uuid v0))
        (gr_line (start 18 10) (end 22 10) (width 0.1) (layer F.SilkS) (uuid s-zero)))");
    const auto r = silk_rules(R"(
        (rule outer (layer F.Cu) (condition "B.Type == 'Via'") (severity error) (constraint silk_clearance (min 0.2mm))))");
    const auto result = run_drc(b, r);
    REQUIRE(result.violations.size() == 1);
    CHECK(result.violations[0].type == vt::kSilkOverlap);
    CHECK(result.violations[0].severity == "error");
    CHECK(result.violations[0].actual == 100000);
    std::ostringstream out;
    write_json(out, b, r, result, "silk");
    CHECK(out.str().find("\"uuid\": \"s-fail\"") != std::string::npos);
    CHECK(out.str().find("s-pass") == std::string::npos);
    CHECK(out.str().find("s-zero") == std::string::npos);
}
