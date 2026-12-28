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
    CHECK(counts.at(vt::kSilkOverlap) == 14);
    CHECK(counts.at(vt::kSilkEdge) == 5);
    CHECK(counts.at(vt::kSilkMask) == 8);
    int sep_errors = 0, area_errors = 0;
    for (const auto& v : result.violations) {
        REQUIRE(v.items.size() == 2);
        CHECK_FALSE(describe(b, v).empty());
        if (v.severity == "error") {
            if (rule_name(r, v) == "Separate labels") {
                ++sep_errors;
                CHECK(v.required == 300000);
            } else {
                ++area_errors;
                CHECK(rule_name(r, v) == "Silk area mask");
                CHECK(v.required == 450000);
            }
        }
    }
    CHECK(sep_errors == 2);
    CHECK(area_errors == 1);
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
    CHECK(b.items_not_checked == 3);
    CHECK(b.unread_copper == 0);
    CHECK(b.notes.size() == 3);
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

TEST_CASE("Silk against healed solder mask with mask web minimum at zero and above zero", "[silk]") {
    const std::string body = R"(
        (footprint FP (layer F.Cu) (at 0 0)
            (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net 1 N1))
            (pad 2 smd rect (at 1.25 0) (size 1 1) (layers F.Cu F.Mask) (net 1 N1))
            (pad 3 smd rect (at 5 0) (size 1 1) (layers F.Cu F.Mask) (net 1 N1))
            (pad 4 smd rect (at 6.5 0) (size 1 1) (layers F.Cu F.Mask) (net 1 N1)))
        (gr_line (start 0.625 -2) (end 0.625 2) (width 0.05) (layer F.SilkS) (uuid s-bridge))
        (gr_line (start 5.75 -2) (end 5.75 2) (width 0.05) (layer F.SilkS) (uuid s-wide)))";

    // Web minimum at 0: openings stay separate, no violation.
    const auto unhealed = silk_board("(setup (pad_to_mask_clearance 0.05) (solder_mask_min_width 0))" + body);
    CHECK(unhealed.items_not_checked == 0);
    CHECK(run_drc(unhealed, Rules{}).violations.empty());

    // Web minimum 0.3 mm: narrow gap heals into one opening (1-item finding on s-bridge).
    const auto healed = silk_board("(setup (pad_to_mask_clearance 0.05) (solder_mask_min_width 0.3))" + body);
    CHECK(healed.items_not_checked == 0);
    const auto res = run_drc(healed, Rules{});
    REQUIRE(res.violations.size() == 1);
    CHECK(res.violations[0].type == vt::kSilkMask);
    CHECK(res.violations[0].items.size() == 1);

    // Custom F.Mask rule with min 0.2 mm: healed mask (2) + individual pad openings (2).
    const auto custom = silk_rules("(rule sc (layer F.Mask) (constraint silk_clearance (min 0.2mm)))");
    const auto res_custom = run_drc(healed, custom);
    CHECK(count_by_type(res_custom).at(vt::kSilkMask) == 4);

    // Ignored custom F.Mask rule suppresses both healed and individual checks.
    const auto ignored = silk_rules("(rule sc (layer F.Mask) (severity ignore) (constraint silk_clearance (min 0mm)))");
    CHECK(run_drc(healed, ignored).violations.empty());

    // Negative min suppresses healed and individual checks; opt-only uses 0 mm clearance.
    const auto neg = silk_rules("(rule sc (layer F.Mask) (constraint silk_clearance (min -0.1mm)))");
    CHECK(run_drc(healed, neg).violations.empty());
    const auto opt_only = silk_rules("(rule sc (layer F.Mask) (constraint silk_clearance (opt 0.2mm)))");
    CHECK(count_by_type(run_drc(healed, opt_only)).at(vt::kSilkMask) == 1);

    // Ignored silk_over_copper project severity skips the healed mask check.
    Rules proj_ign;
    proj_ign.severities[vt::kSilkMask] = "ignore";
    CHECK(run_drc(healed, proj_ign).violations.empty());
}

TEST_CASE("Healed solder mask combines vias, tracks, arcs, graphics, mask text and negative margins", "[silk]") {
    const auto b = silk_board(R"(
        (setup (pad_to_mask_clearance 0.05) (solder_mask_min_width 0.3))
        (via (at 0 0) (size 1) (drill 0.4) (layers F.Cu B.Cu) (tenting (front no) (back yes)) (net 1))
        (via (at 1.25 0) (size 1) (drill 0.4) (layers F.Cu B.Cu) (tenting (front no) (back yes)) (net 1))
        (gr_line (start 0.625 -2) (end 0.625 2) (width 0.05) (layer F.SilkS))
        (via (at 5 0) (size 1) (drill 0.4) (layers F.Cu B.Cu) (tenting (front yes) (back yes)) (net 1))
        (gr_line (start 5 -2) (end 5 2) (width 0.05) (layer F.SilkS))
        (segment (start 10 -1) (end 10 1) (width 0.4) (layers F.Cu F.Mask) (net 1))
        (segment (start 10.65 -1) (end 10.65 1) (width 0.4) (layers F.Cu F.Mask) (net 1))
        (gr_line (start 10.325 -2) (end 10.325 2) (width 0.05) (layer F.SilkS))
        (arc (start 14 -1) (mid 14.5 0) (end 14 1) (width 0.4) (layers F.Cu F.Mask) (net 1))
        (gr_line (start 14.5 -1) (end 14.5 1) (width 0.05) (layer F.SilkS))
        (gr_rect (start 18 -1) (end 19 1) (width 0.1) (fill yes) (layer F.Mask))
        (gr_rect (start 19.25 -1) (end 20.25 1) (width 0.1) (fill yes) (layer F.Mask))
        (gr_line (start 19.125 -2) (end 19.125 2) (width 0.05) (layer F.SilkS))
        (gr_text "H" (at 24 0) (layer F.Mask) (effects (font (size 2 2) (thickness 0.3)) (hide yes)))
        (gr_line (start 24 -2) (end 24 2) (width 0.05) (layer F.SilkS))
        (gr_text_box "T" (start 28 -1) (end 31 1) (border yes) (stroke (width 0.1)) (layer F.Mask)
            (effects (font (size 1 1) (thickness 0.2))))
        (gr_line (start 29.5 -2) (end 29.5 2) (width 0.05) (layer F.SilkS))
        (footprint NEG (layer F.Cu) (at 36 0)
            (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (solder_mask_margin -0.3) (net 1))
            (pad 2 smd roundrect (at 4 0) (size 1 1) (roundrect_rratio 0.2) (chamfer_ratio 0.2)
                (chamfer top_left) (layers F.Cu F.Mask) (solder_mask_margin -0.25) (net 1)))
        (gr_line (start 36.25 -2) (end 36.25 2) (width 0.02) (layer F.SilkS))
        (gr_line (start 36.15 -2) (end 36.15 2) (width 0.02) (layer F.SilkS))
        (gr_line (start 40 -2) (end 40 2) (width 0.02) (layer F.SilkS))
        (zone (net 0) (layers F.SilkS) (name "RS") (keepout (tracks allowed) (vias allowed) (pads allowed)
            (copperpour allowed) (footprints allowed))
            (polygon (pts (xy -0.5 -0.5) (xy 0.5 -0.5) (xy 0.5 0.5) (xy -0.5 0.5)))))");
    CHECK(b.items_not_checked == 0);
    const auto counts = count_by_type(run_drc(b, Rules{}));
    // Vias bridge (1), tracks bridge (1), arc (1), mask rects bridge (1), hidden mask text (1),
    // mask textbox (1), neg rect inside (1), neg chamfered inside (1), silk rule area (1) = 9.
    CHECK(counts.at(vt::kSilkMask) == 9);
}

TEST_CASE("Custom silk_clearance covers extra target layers and cross-layer precedence", "[silk]") {
    const auto b = read_board(R"((kicad_pcb
        (layers (0 F.Cu signal) (2 B.Cu signal) (9 F.Adhes user) (11 B.Adhes user)
            (13 F.Paste user) (15 B.Paste user) (5 F.SilkS user) (7 B.SilkS user)
            (1 F.Mask user) (3 B.Mask user) (25 Edge.Cuts user) (27 Margin user)
            (39 F.CrtYd user) (41 B.CrtYd user) (43 F.Fab user) (45 B.Fab user))
        (net 0 "") (net 1 N1)
        (gr_rect (start -5 -5) (end 30 15) (width 0.1) (fill no) (layer Edge.Cuts))
        (gr_line (start 25 -5) (end 25 15) (width 0.1) (layer Margin))
        (footprint U1 (layer F.Cu) (at 0 0)
            (property "Value" "I" (at 0 0) (layer F.Fab) (effects (font (size 1 1) (thickness 0.15))))
            (property "Hidden" "I" (at 0 3) (layer F.Fab) (hide yes) (effects (font (size 1 1) (thickness 0.15))))
            (fp_line (start 4 0) (end 6 0) (width 0.1) (layer F.Fab))
            (fp_rect (start 8 -1) (end 10 1) (width 0.05) (fill no) (layer F.CrtYd))
            (pad 1 smd rect (at 14 0) (size 1 1) (layers F.Cu F.Paste F.Adhes) (net 1 N1))
            (fp_line (start 29.6 0) (end 29.6 2) (width 0.1) (layer F.SilkS))
            (fp_line (start 24.6 0) (end 24.6 2) (width 0.1) (layer F.SilkS)))
        (gr_line (start -1 0) (end 1 0) (width 0.1) (layer F.SilkS))
        (gr_line (start -1 3) (end 1 3) (width 0.1) (layer F.SilkS))
        (gr_line (start 4 0.25) (end 6 0.25) (width 0.1) (layer F.SilkS))
        (gr_line (start 8 1.2) (end 10 1.2) (width 0.1) (layer F.SilkS))
        (gr_line (start 14.65 -1) (end 14.65 1) (width 0.1) (layer F.SilkS))))");
    const auto parse = [&](const std::string& dru) {
        Rules r;
        r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)\n" + dru, {{"F.Cu"}, {"B.Cu"}}, b.other_layers));
        REQUIRE(custom_rules_complete(r));
        return r;
    };
    CHECK(count_by_type(run_drc(b, parse("(rule r (layer F.Fab) (constraint silk_clearance (min 0.2mm)))"))).at(vt::kSilkOverlap) == 2);
    CHECK(count_by_type(run_drc(b, parse("(rule r (layer F.CrtYd) (constraint silk_clearance (min 0.2mm)))"))).at(vt::kSilkOverlap) == 1);
    CHECK(count_by_type(run_drc(b, parse("(rule r (layer F.Paste) (constraint silk_clearance (min 0.25mm)))"))).at(vt::kSilkOverlap) == 1);
    CHECK(count_by_type(run_drc(b, parse("(rule r (layer F.Adhes) (constraint silk_clearance (min 0.25mm)))"))).at(vt::kSilkOverlap) == 1);
    // Unfiltered rule deduplicates pad on F.Adhes/F.Paste/F.Cu to one finding.
    CHECK(count_by_type(run_drc(b, parse("(rule r (constraint silk_clearance (min 0.25mm)))"))).at(vt::kSilkOverlap) == 4);
    // Edge.Cuts and Margin emit both silk_edge_clearance and silk_overlap for footprint silk.
    const auto edge_res = count_by_type(run_drc(b, parse("(rule r (layer Edge.Cuts) (constraint silk_clearance (min 0.5mm)))")));
    CHECK(edge_res.at(vt::kSilkOverlap) == 1);
    CHECK(edge_res.at(vt::kSilkEdge) == 2);
    const auto margin_res = count_by_type(run_drc(b, parse("(rule r (layer Margin) (constraint silk_clearance (min 0.5mm)))")));
    CHECK(margin_res.at(vt::kSilkOverlap) == 1);
    CHECK(margin_res.at(vt::kSilkEdge) == 2);
}

TEST_CASE("Custom silk_clearance evaluates area and courtyard conditions", "[silk]") {
    const auto b = read_board(R"((kicad_pcb
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (7 B.SilkS user)
            (1 F.Mask user) (3 B.Mask user) (25 Edge.Cuts user) (39 F.CrtYd user) (41 B.CrtYd user))
        (net 0 "") (net 1 N1)
        (setup (pad_to_mask_clearance 0.05) (solder_mask_min_width 0))
        (gr_rect (start -5 -5) (end 15 15) (width 0.1) (fill no) (layer Edge.Cuts))
        (zone (net 0) (layers F.SilkS) (name "Z_SILK")
            (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))
            (polygon (pts (xy -2 -2) (xy 4 -2) (xy 4 2) (xy -2 2))))
        (zone (net 0) (layers F.Mask) (name "Z_MASK")
            (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))
            (polygon (pts (xy -2 -2) (xy 4 -2) (xy 4 2) (xy -2 2))))
        (footprint FP (layer F.Cu) (at 0 0)
            (property "Reference" "U1" (at 0 -4) (layer F.SilkS) (hide yes))
            (fp_rect (start -2 -2) (end 4 2) (width 0.05) (fill no) (layer F.CrtYd))
            (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net 1 N1)))
        (gr_line (start 0.9 -1) (end 0.9 1) (width 0.1) (layer F.SilkS))))");
    const auto check = [&](const std::string& cond) {
        Rules r;
        r.custom = std::make_shared<RuleFile>(parse_rule_file(
            "(version 1)(rule r (layer F.Mask) (condition \"" + cond + "\") (constraint silk_clearance (min 0.5mm)))",
            {{"F.Cu"}, {"B.Cu"}}, b.other_layers));
        REQUIRE(custom_rules_complete(r));
        return run_drc(b, r).violations.size();
    };
    CHECK(check("A.Type == 'Graphic' && A.intersectsArea('Z_SILK')") == 1);
    CHECK(check("A.Type == 'Graphic' && A.intersectsArea('Z_MASK')") == 0);
    CHECK(check("B.Type == 'Pad' && B.intersectsArea('Z_SILK')") == 1);
    CHECK(check("A.Type == 'Graphic' && A.enclosedByArea('Z_SILK')") == 1);
    CHECK(check("A.Type == 'Graphic' && A.enclosedByArea('Z_MASK')") == 0);
    CHECK(check("A.Type == 'Graphic' && A.intersectsCourtyard('U1')") == 1);
    CHECK(check("A.Type == 'Graphic' && A.intersectsFrontCourtyard('U1')") == 1);
    CHECK(check("A.Type == 'Graphic' && A.intersectsBackCourtyard('U1')") == 0);
}

TEST_CASE("Healed mask holes, wildcard layer sets, and silk area rules on all target kinds", "[silk]") {
    const auto b = read_board(R"((kicad_pcb
        (layers (0 F.Cu signal) (2 B.Cu signal) (9 F.Adhes user) (11 B.Adhes user)
            (13 F.Paste user) (15 B.Paste user) (5 F.SilkS user) (7 B.SilkS user)
            (1 F.Mask user) (3 B.Mask user) (25 Edge.Cuts user) (27 Margin user)
            (39 F.CrtYd user) (41 B.CrtYd user) (43 F.Fab user) (45 B.Fab user))
        (net 0 "") (net 1 N1)
        (setup (pad_to_mask_clearance 0.05) (solder_mask_min_width 0.3))
        (gr_rect (start -10 -10) (end 40 20) (width 0.1) (fill no) (layer Edge.Cuts))
        (zone (net 0) (layers "*") (name "ALL_AREA")
            (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))
            (polygon (pts (xy -4 -4) (xy 26 -4) (xy 26 8) (xy -4 8))))
        (zone (net 0) (layers "*.SilkS" "*.Adhes" "*.Paste" "*.CrtYd" "*.Fab") (name "WILDCARDS")
            (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))
            (polygon (pts (xy -2 -2) (xy 6 -2) (xy 6 2) (xy -2 2))))
        (zone (net 1) (layers F.Cu) (name "POUR") (fill yes)
            (polygon (pts (xy 18 -2) (xy 22 -2) (xy 22 2) (xy 18 2)))
            (filled_polygon (layer F.Cu) (pts (xy 18 -2) (xy 22 -2) (xy 22 2) (xy 18 2))))
        (footprint U1 (layer F.Cu) (at 0 0)
            (property "Reference" "U1" (at 0 -5) (layer F.SilkS) (hide yes))
            (fp_rect (start -3 -3) (end 24 6) (width 0.05) (fill no) (layer F.CrtYd))
            (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu "*.Adhes" "*.Paste" "*.CrtYd" "*.Fab") (net 1 N1)))
        (via (at 4 0) (size 1) (drill 0.4) (layers F.Cu B.Cu) (tenting (front no) (back yes)) (net 1))
        (segment (start 8 0) (end 8 0) (width 0.4) (layers F.Cu F.Mask) (net 1))
        (gr_arc (start 11 -1) (mid 12 0) (end 11 1) (width 0.3) (layers F.Cu F.Mask))
        (gr_rect (start 14 -2) (end 17 -1.5) (width 0.1) (fill yes) (layer F.Mask))
        (gr_rect (start 14 1.5) (end 17 2) (width 0.1) (fill yes) (layer F.Mask))
        (gr_rect (start 14 -2) (end 14.5 2) (width 0.1) (fill yes) (layer F.Mask))
        (gr_rect (start 16.5 -2) (end 17 2) (width 0.1) (fill yes) (layer F.Mask))
        (gr_line (start 15.5 -0.5) (end 15.5 0.5) (width 0.05) (layer F.SilkS))
        (gr_text "I" (at 4 0.8) (layer F.SilkS) (effects (font (size 1 1) (thickness 0.1))))
        (gr_text "I" (at 8 0.55) (layer F.SilkS) (effects (font (size 1 1) (thickness 0.1))))
        (gr_text "I" (at 12.2 0) (layer F.SilkS) (effects (font (size 1 1) (thickness 0.1))))
        (gr_text "I" (at 20 0) (layer F.SilkS) (effects (font (size 1 1) (thickness 0.1))))
        (gr_line (start 25 0) (end 30 0) (width 0.1) (layer F.SilkS))))");
    REQUIRE(b.items_not_checked == 0);
    const auto parse = [&](const std::string& dru) {
        Rules r;
        r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)\n" + dru, {{"F.Cu"}, {"B.Cu"}}, b.other_layers));
        REQUIRE(custom_rules_complete(r));
        return r;
    };
    // Silk line inside the hole of the four-rect mask ring does not collide with healed mask.
    const auto r_all = parse(R"dru(
        (rule via_area (layer F.Mask) (condition "A.intersectsArea('ALL_AREA') && B.intersectsArea('ALL_AREA')")
            (constraint silk_clearance (min 0.25mm)))
        (rule pour_ko (layer F.Cu) (condition "B.intersectsKeepout('ALL_AREA') && B.intersectsArea('ALL_AREA') && B.enclosedByArea('ALL_AREA') && B.intersectsCourtyard('U1')")
            (constraint silk_clearance (min 0.25mm)))
        (rule partial_enc (layer F.SilkS) (condition "A.enclosedByArea('ALL_AREA')")
            (constraint silk_clearance (min 0.25mm))))dru");
    const auto res = run_drc(b, r_all);
    CHECK(count_by_type(res).at(vt::kSilkMask) >= 4);
    CHECK(count_by_type(res).at(vt::kSilkOverlap) >= 1);
}

TEST_CASE("Healed solder mask clamps negative pad mask margin to half the smaller pad dimension", "[silk]") {
    const auto b = read_board(R"((kicad_pcb
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (1 F.Mask user) (25 Edge.Cuts user))
        (net 0 "") (net 1 A)
        (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0.8))
        (gr_rect (start 0 0) (end 20 20) (stroke (width 0.05) (type default)) (fill no) (layer Edge.Cuts))
        (footprint R (layer F.Cu) (at 5 5)
            (pad 1 smd rect (at 0 0) (size 1 2) (layers F.Cu F.Mask) (solder_mask_margin -0.8) (net 1 A))
            (pad 2 smd rect (at 0.9 0) (size 1 2) (layers F.Cu F.Mask) (solder_mask_margin 0) (net 1 A)))
        (gr_line (start 5.2 4.8) (end 5.2 5.2) (stroke (width 0.1) (type solid)) (layer F.SilkS))))");
    Rules rules;
    rules.silk_clearance = 0;
    const auto res = run_drc(b, rules);
    REQUIRE(count_by_type(res).at(vt::kSilkMask) == 1);
    CHECK(res.violations[0].items.size() == 1);
}

TEST_CASE("Healed solder mask graphic shapes follow EDA_SHAPE::TransformShapeToPolygon", "[silk]") {
    // Filled sharp gr_rect and gr_poly keep their unshrunk interior when width <= 0;
    // filled gr_circle and filled rounded gr_rect shrink; positive gr_poly adds max_error.
    const auto b = read_board(R"((kicad_pcb
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (1 F.Mask user) (25 Edge.Cuts user))
        (net 0 "") (net 1 A)
        (setup (pad_to_mask_clearance -0.3) (solder_mask_min_width 0.2))
        (gr_rect (start 0 0) (end 60 30) (stroke (width 0.05) (type default)) (fill no) (layer Edge.Cuts))
        (gr_rect (start 5 10) (end 7 12) (stroke (width 0) (type default)) (fill yes) (layer F.Mask) (solder_mask_margin -0.3))
        (gr_line (start 5.5 10.1) (end 6.5 10.1) (stroke (width 0.1) (type solid)) (layer F.SilkS))
        (gr_rect (start 10 10) (end 12 12) (stroke (width 0) (type default)) (fill yes) (layers F.Cu F.Mask))
        (gr_line (start 10.5 10.1) (end 11.5 10.1) (stroke (width 0.1) (type solid)) (layer F.SilkS))
        (gr_poly (pts (xy 15 10) (xy 17 10) (xy 17 12) (xy 15 12)) (stroke (width 0) (type default)) (fill yes) (layer F.Mask) (solder_mask_margin -0.3))
        (gr_line (start 15.5 10.1) (end 16.5 10.1) (stroke (width 0.1) (type solid)) (layer F.SilkS))
        (gr_poly (pts (xy 20 10) (xy 22 10) (xy 22 12) (xy 20 12)) (stroke (width 0) (type default)) (fill yes) (layer F.Mask) (solder_mask_margin 0.2))
        (gr_line (start 20.5 9.747) (end 21.5 9.747) (stroke (width 0.1) (type solid)) (layer F.SilkS))
        (gr_circle (center 26 11) (end 27 11) (stroke (width 0) (type default)) (fill yes) (layer F.Mask) (solder_mask_margin -0.3))
        (gr_line (start 25.5 10.1) (end 26.5 10.1) (stroke (width 0.1) (type solid)) (layer F.SilkS))
        (gr_rect (start 30 10) (end 32 12) (radius 0.3) (stroke (width 0) (type default)) (fill yes) (layer F.Mask) (solder_mask_margin -0.3))
        (gr_line (start 30.5 10.1) (end 31.5 10.1) (stroke (width 0.1) (type solid)) (layer F.SilkS))
        (gr_rect (start 35 10) (end 37 12) (radius 0.3) (stroke (width 0) (type default)) (fill yes) (layer F.Mask) (solder_mask_margin 0.2))
        (gr_line (start 35.5 9.85) (end 36.5 9.85) (stroke (width 0.1) (type solid)) (layer F.SilkS))
        (gr_rect (start 40 10) (end 42 12) (radius 0.3) (stroke (width 0) (type default)) (fill yes) (layer F.Mask) (solder_mask_margin -0.1))
        (gr_line (start 40.5 10.5) (end 41.5 10.5) (stroke (width 0.1) (type solid)) (layer F.SilkS))
        (gr_rect (start 45 10) (end 47 12) (stroke (width 0.2) (type default)) (fill no) (layer F.Mask) (solder_mask_margin -0.3))
        (gr_line (start 45.5 10.0) (end 46.5 10.0) (stroke (width 0.1) (type solid)) (layer F.SilkS))
        (gr_arc (start 50 10) (mid 51 9.5) (end 52 10) (stroke (width 0.4) (type default)) (layer F.Mask) (solder_mask_margin 0.1))
        (gr_line (start 50.5 9.5) (end 51.5 9.5) (stroke (width 0.1) (type solid)) (layer F.SilkS))))");
    Rules rules;
    rules.silk_clearance = 0;
    const auto res = run_drc(b, rules);
    // 4 sharp/poly + 2 positive/zero rounded rect + 1 arc = 7 findings; shrunk circle,
    // shrunk rounded rect, and shrunk unfilled rect produce 0.
    CHECK(count_by_type(res).at(vt::kSilkMask) == 7);
}

TEST_CASE("Healed solder mask includes hidden footprint text, properties and text boxes on mask layers", "[silk]") {
    const auto make_board = [](const char* web) {
        return read_board(std::string(R"((kicad_pcb
            (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (1 F.Mask user) (25 Edge.Cuts user))
            (net 0 "")
            (setup (pad_to_mask_clearance 0) (solder_mask_min_width )") + web + R"())
            (gr_rect (start 0 0) (end 50 30) (stroke (width 0.05) (type default)) (fill no) (layer Edge.Cuts))
            (footprint F (layer F.Cu) (at 10 10)
                (fp_text user "MASK" (at 0 0) (layer F.Mask) (effects (font (size 1 1) (thickness 0.2)) (hide yes)))
                (property "UserField" "MASK" (at 10 0) (layer F.Mask) (hide yes) (effects (font (size 1 1) (thickness 0.2))))
                (fp_text_box "BOX" (start 18 -1) (end 22 1) (layer F.Mask) (effects (font (size 1 1) (thickness 0.2)) (hide yes))))
            (gr_text_box "GBOX" (start 38 9) (end 42 11) (layer F.Mask) (effects (font (size 1 1) (thickness 0.2)) (hide yes)))
            (gr_line (start 7 10) (end 13 10) (stroke (width 0.1) (type solid)) (layer F.SilkS))
            (gr_line (start 17 10) (end 23 10) (stroke (width 0.1) (type solid)) (layer F.SilkS))
            (gr_line (start 27 10) (end 33 10) (stroke (width 0.1) (type solid)) (layer F.SilkS))
            (gr_line (start 37 10) (end 43 10) (stroke (width 0.1) (type solid)) (layer F.SilkS))))");
    };
    Rules rules;
    rules.silk_clearance = 0;
    const auto healed = run_drc(make_board("0.2"), rules);
    CHECK(count_by_type(healed).at(vt::kSilkMask) == 4);
    const auto unhealed = run_drc(make_board("0"), rules);
    // At solder_mask_min_width = 0, KiCad's isInvisibleText skips hidden PCB_FIELD items
    // (fp_text user and property) while still checking hidden PCB_TEXTBOX items
    // (fp_text_box and gr_text_box).
    CHECK(count_by_type(unhealed).at(vt::kSilkMask) == 2);

    // An unsupported hidden mask text box still marks items_not_checked when mask_min_width == 0.
    const auto unsupported = read_board(R"((kicad_pcb
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (1 F.Mask user) (25 Edge.Cuts user))
        (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0))
        (gr_text_box "ROT" (start 0 0) (end 4 2) (angle 30) (layer F.Mask)
            (effects (font (size 1 1) (thickness 0.2)) (hide yes)))))");
    CHECK(unsupported.items_not_checked == 1);
}

TEST_CASE("Healed solder mask mirrors TransformCircleToPolygon for negative filled circle radius", "[silk]") {
    const auto b = read_board(R"((kicad_pcb
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (1 F.Mask user) (25 Edge.Cuts user))
        (net 0 "")
        (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0.2))
        (gr_rect (start 0 0) (end 40 20) (stroke (width 0.05) (type default)) (fill no) (layer Edge.Cuts))
        (gr_circle (center 10 10) (end 11 10) (stroke (width 0.1) (type solid)) (fill solid) (layer F.Mask) (solder_mask_margin -1.5))
        (gr_line (start 9.9 10) (end 10.1 10) (stroke (width 0.15) (type solid)) (layer F.SilkS) (uuid hit-center))
        (gr_line (start 10.20 10) (end 10.22 10) (stroke (width 0.02) (type solid)) (layer F.SilkS) (uuid hit-edge))
        (gr_line (start 10.21 10) (end 10.23 10) (stroke (width 0.02) (type solid)) (layer F.SilkS) (uuid miss-edge))
        (gr_circle (center 20 10) (end 21 10) (stroke (width 0.1) (type solid)) (fill solid) (layer F.Mask) (solder_mask_margin -1.15))
        (gr_line (start 19.99 10) (end 20.01 10) (stroke (width 0.02) (type solid)) (layer F.SilkS) (uuid miss-zero))
        (gr_circle (center 30 10) (end 31 10) (stroke (width 0.1) (type solid)) (fill solid) (layer F.Mask) (solder_mask_margin -1.16))
        (gr_line (start 29.99 10) (end 30.01 10) (stroke (width 0.02) (type solid)) (layer F.SilkS) (uuid miss-small))))");
    Rules rules;
    rules.silk_clearance = 0;
    const auto res = run_drc(b, rules);
    REQUIRE(count_by_type(res).at(vt::kSilkMask) == 2);
}

TEST_CASE("Project-ignored silk_over_copper does not suppress custom silk_clearance on outer copper", "[silk]") {
    for (const char* mw : {"0", "0.2"}) {
        const auto b = read_board(std::string(R"((kicad_pcb
            (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (1 F.Mask user) (25 Edge.Cuts user))
            (net 0 "") (net 1 A)
            (setup (pad_to_mask_clearance 0) (solder_mask_min_width )") + mw + R"())
            (gr_rect (start 0 0) (end 30 20) (stroke (width 0.05) (type default)) (fill no) (layer Edge.Cuts))
            (footprint R (layer F.Cu) (at 10 10)
                (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net 1 A)))
            (gr_line (start 10.65 9.5) (end 10.65 10.5) (stroke (width 0.1) (type solid)) (layer F.SilkS))))");
        auto make_rules = [&](const char* mask_sev, const char* ov_sev) {
            Rules r;
            r.severities[vt::kSilkMask] = mask_sev;
            r.severities[vt::kSilkOverlap] = ov_sev;
            r.custom = std::make_shared<RuleFile>(
                parse_rule_file("(version 1)(rule r1 (severity error) (constraint silk_clearance (min 0.3mm)))",
                                {{"F.Cu"}, {"B.Cu"}}, b.other_layers));
            REQUIRE(custom_rules_complete(r));
            return r;
        };
        const auto mask_ign = run_drc(b, make_rules("ignore", "warning"));
        CHECK(count_by_type(mask_ign)[vt::kSilkMask] == 0);
        REQUIRE(count_by_type(mask_ign).at(vt::kSilkOverlap) == 1);
        CHECK(mask_ign.violations[0].severity == "error");

        const auto ov_ign = run_drc(b, make_rules("warning", "ignore"));
        CHECK(count_by_type(ov_ign)[vt::kSilkOverlap] == 0);
        CHECK(count_by_type(ov_ign).at(vt::kSilkMask) == (std::string(mw) == "0" ? 1 : 2));

        const auto both_ign = run_drc(b, make_rules("ignore", "ignore"));
        CHECK(both_ign.violations.empty());
    }
}

TEST_CASE("Healed solder mask runs at 1 nm solder_mask_min_width when half_web rounds to zero", "[silk]") {
    const auto b = read_board(R"((kicad_pcb
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (1 F.Mask user) (25 Edge.Cuts user))
        (net 0 "") (net 1 A)
        (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0.000001))
        (gr_rect (start 0 0) (end 20 20) (stroke (width 0.05) (type default)) (fill no) (layer Edge.Cuts))
        (footprint F (layer F.Cu) (at 10 10)
            (pad 1 smd rect (at 0 0) (size 2 2) (layers F.Cu F.Mask) (net 1 A)))
        (gr_line (start 9 10) (end 11 10) (stroke (width 0.1) (type solid)) (layer F.SilkS))))");
    Rules rules;
    rules.silk_clearance = 0;
    const auto res = run_drc(b, rules);
    REQUIRE(count_by_type(res).at(vt::kSilkMask) == 1);
    CHECK(res.violations[0].items.size() == 1);
}
