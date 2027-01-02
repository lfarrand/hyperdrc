// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

#include "hd/dru.hpp"
#include "hd/kicad_report.hpp"
#include "hd/project.hpp"
#include "hd/report.hpp"
#include "kicad_edge_order.hpp"
#include "mask_curves.hpp"

using namespace hd;

namespace {
Board silk_board(const std::string& items) {
    return read_board(R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (7 B.SilkS user)
                (1 F.Mask user) (3 B.Mask user) (25 Edge.Cuts user)))" + items + ")");
}

DrcResult check_sample(const Board& board, const Rules& rules) {
    DrcOptions options;
    options.checks.remove(vt::kInvalidOutline);  // These samples have open edges or no outline.
    return run_drc(board, rules, options);
}

Rules silk_rules(const std::string& rule) {
    Rules r;
    r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)" + rule, {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(r.custom->errors.empty());
    return r;
}

std::string fixture(const std::string& name) {
    std::ifstream in(std::filesystem::path(__FILE__).parent_path() / "kicad" / name);
    REQUIRE(in.good());
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}
}  // namespace

TEST_CASE("a split edge index visits the children in KiCad order", "[silk]") {
    // RTree<int, int, 2, double>::Search in KiCad 10.0.9 on this grid.
    const std::vector<std::size_t> expected{
        2, 3, 4, 13, 14, 0, 1, 10, 11, 20, 12, 22, 23, 24, 32, 21, 30, 31, 40, 41, 42, 50, 51, 33, 34, 43,
        44, 45, 46, 7, 8, 9, 18, 19, 5, 6, 15, 16, 25, 26, 35, 36, 17, 27, 28, 29, 37, 38, 39, 47, 48, 49};
    EdgeOrder order;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const double x = static_cast<double>(i % 10) * 100;
        const double y = static_cast<double>(i / 10) * 100;
        order.add({x, y, x + 25, y + 25}, i);
    }
    std::vector<std::size_t> ranks(expected.size(), expected.size());
    order.rank(ranks);
    for (std::size_t i = 0; i < expected.size(); ++i) CHECK(ranks[expected[i]] == i);
}

TEST_CASE("the first edge at a silk label can be an arc or a line", "[silk]") {
    for (const auto* name : {"silk_corner_arc.kicad_pcb", "silk_corner_line.kicad_pcb"}) {
        const auto b = read_board(fixture(name));
        Rules r;
        r.edge_clearance = 0;
        const auto result = run_drc(b, r);
        REQUIRE(count_by_type(result).at(vt::kSilkEdge) == 1);
        for (const auto& v : result.violations) {
            if (v.type != vt::kSilkEdge) continue;
            REQUIRE(v.items.size() == 2);
            CHECK(v.items.front().kind == ItemKind::Edge);
            CHECK(v.items.front().index == 0);
            CHECK(v.items.back().kind == ItemKind::Text);
        }
    }
}

TEST_CASE("The first chord in the edge search selects the whole curve", "[silk]") {
    for (const auto* name : {"silk_curve_order", "silk_curve_footprint"}) {
        CAPTURE(name);
        const Board b = read_board(fixture(std::string(name) + ".kicad_pcb"));
        Rules rules;
        rules.edge_clearance = 500000;
        rules.silk_clearance = 150000;
        const auto result = run_drc(b, rules);
        REQUIRE(count_by_type(result).at(vt::kSilkEdge) == 1);
        for (const auto& v : result.violations) {
            if (v.type != vt::kSilkEdge) continue;
            REQUIRE(v.items.front().kind == ItemKind::Edge);
            const auto& selected = b.edges.at(static_cast<std::size_t>(v.items.front().index));
            CAPTURE(selected.kind, selected.line, v.pos.x, v.pos.y, v.gap);
            CHECK(selected.controls.has_value());
            CHECK(v.actual == 0);
        }
    }
}

TEST_CASE("Silk uses the project error when a footprint curve crosses its own outline", "[silk]") {
    const Board b = read_board(fixture("silk_arc_build.kicad_pcb"));
    Rules r;
    r.edge_clearance = 300000;
    r.silk_clearance = 0;
    const auto result = run_drc(b, r);
    REQUIRE(count_by_type(result).at(vt::kSilkEdge) == 1);
    for (const auto& v : result.violations) {
        if (v.type != vt::kSilkEdge) continue;
        REQUIRE(v.items.front().kind == ItemKind::Edge);
        CHECK(v.items.front().index == 0);
        CHECK(v.pos.y == 0);
    }
}

TEST_CASE("A label between strokes needs an edge at the nearest chord", "[silk]") {
    const auto b = read_board(fixture("silk_arc_chord.kicad_pcb"));
    Rules r;
    r.edge_clearance = r.silk_clearance = 0;
    r.max_error = 900;
    CHECK(count_by_type(run_drc(b, r)).at(vt::kSilkEdge) == 1);
    r.max_error = 1000;
    CHECK_FALSE(count_by_type(run_drc(b, r)).contains(vt::kSilkEdge));
}

TEST_CASE("An open footprint arc leaves the silk pair outside the board in scope", "[silk]") {
    const auto b = read_board(fixture("silk_arc_gap.kicad_pcb"));
    const auto counts = count_by_type(run_drc(b, Rules{}));
    CHECK(counts.at(vt::kInvalidOutline) == 1);
    CHECK(counts.at(vt::kSilkOverlap) == 1);
}

TEST_CASE("A footprint cutout still clips silk after the board edges join", "[silk]") {
    auto text = fixture("silk_joined_hole.kicad_pcb");
    CHECK_FALSE(count_by_type(check_sample(read_board(text), Rules{})).contains(vt::kSilkOverlap));
    text.replace(text.find("0.005)"), 5, "0.010001");
    CHECK(count_by_type(check_sample(read_board(text), Rules{})).at(vt::kSilkOverlap) == 1);
}

TEST_CASE("A bored pad search ends at the nominal box", "[mask]") {
    auto text = fixture("mask_pad_box.kicad_pcb");
    Rules r;
    r.silk_clearance = 0;
    CHECK_FALSE(count_by_type(run_drc(read_board(text), r)).contains(vt::kMaskBridge));
    text.replace(text.find("25.550001"), 9, "25.55");
    CHECK(count_by_type(run_drc(read_board(text), r)).at(vt::kMaskBridge) == 1);
}

TEST_CASE("A cutout link can be closer than the edge between letters", "[silk]") {
    auto text = fixture("silk_cutout_link.kicad_pcb");
    Rules rules;
    rules.silk_clearance = 100000;
    rules.edge_clearance = 500000;
    const auto result = run_drc(read_board(text), rules);
    REQUIRE(count_by_type(result).at(vt::kSilkEdge) == 1);
    for (const auto& v : result.violations)
        if (v.type == vt::kSilkEdge) CHECK(v.pos.y == 6000000);
    // Move the cutout away. The same two labels now both cross the left edge.
    text.replace(text.find("(end 7 14)"), 10, "(end 7 17)");
    CHECK(count_by_type(run_drc(read_board(text), rules)).at(vt::kSilkEdge) == 2);
}

TEST_CASE("Mask bridges use the nominal search box and the exposed drill", "[mask]") {
    for (const auto* name : {"mask_bored_pad", "mask_tertiary_via"}) {
        CAPTURE(name);
        const auto b = read_board(fixture(std::string(name) + ".kicad_pcb"));
        Rules rules;
        std::vector<std::string> notes;
        apply_project(parse_json(fixture(std::string(name) + ".kicad_pro")), rules, notes);
        const auto result = run_drc(b, rules);
        CHECK(count_by_type(result).at(vt::kMaskBridge) == 1);
    }
}

TEST_CASE("Rounded rectangle mask openings retain the arcs and short chords", "[silk][mask]") {
    const auto b = read_board(fixture("silk_mask_round_rect.kicad_pcb"));
    Rules rules;
    std::vector<std::string> notes;
    apply_project(parse_json(fixture("silk_mask_round_rect.kicad_pro")), rules, notes);
    const auto result = run_drc(b, rules);
    CHECK(result.mask_faces_unchecked == 0);
    CHECK(count_by_type(result).at(vt::kSilkMask) == 2);
}

TEST_CASE("silk clips against the joined board up to the outline chaining limit", "[silk]") {
    for (const auto gap : {"0.005", "0.010", "0.010001"}) {
        CAPTURE(gap);
        auto text = fixture("silk_joined_outline.kicad_pcb");
        text.replace(text.find("0.005)"), 5, gap);
        const auto b = read_board(text);
        const auto counts = count_by_type(check_sample(b, Rules{}));
        CHECK(counts.at(vt::kSilkMask) == (std::string(gap) == "0.010001" ? 2 : 1));
    }
}

TEST_CASE("silk alone reports unsupported open contours", "[silk]") {
    const auto b = silk_board("(gr_line (start 600 0) (end 600 2) (layer Edge.Cuts) (width 0.05))");
    CHECK_FALSE(check_sample(b, Rules{}).outline_not_checked.empty());
}

TEST_CASE("an open edge prevents a closed cutout from clipping the silk check", "[silk]") {
    const auto b = read_board(fixture("silk_open_outline.kicad_pcb"));
    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(fixture("silk_open_outline.kicad_pro")), r, notes);
    const auto counts = count_by_type(run_drc(b, r));
    REQUIRE(counts.size() == 4);
    CHECK(counts.at(vt::kInvalidOutline) == 1);
    CHECK(counts.at(vt::kDisabledLayer) == 1);
    CHECK(counts.at(vt::kEdgeClearance) == 1);
    CHECK(counts.at(vt::kSilkMask) == 1);
    CHECK(count_by_type(check_sample(b, r)).at(vt::kSilkMask) == 1);
}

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
    CHECK(counts.at(vt::kTrackDangling) == 1);
    int sep_errors = 0, area_errors = 0;
    for (const auto& v : result.violations) {
        REQUIRE(v.items.size() == (v.type == vt::kTrackDangling ? 1 : 2));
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
    CHECK(check_sample(b, r).violations.empty());
    r.silk_clearance += 1;
    CHECK(count_by_type(check_sample(b, r)).at(vt::kSilkOverlap) == 4);
    r = silk_rules("(rule skip (severity ignore) (constraint silk_clearance (min 0.2mm)))");
    CHECK(check_sample(b, r).violations.empty());
    CHECK(custom_rules_complete(silk_rules(
            R"x((rule area (condition "A.intersectsArea('A')") (constraint silk_clearance (min 1mm))))x")));
}

TEST_CASE("a silkscreen pair outside the board must touch it with at least one stroke", "[silk]") {
    for (const std::string y : {"-0.1", "-0.100001"}) {
        const auto board = silk_board(R"(
            (gr_rect (start 0 0) (end 10 10) (width 0.05) (fill no) (layer Edge.Cuts))
            (gr_line (start 1 -0.15) (end 3 -0.15) (width 0.2) (layer F.SilkS))
            (footprint X (at 0 )" + y + R"() (layer F.Cu)
                (fp_line (start 1 0) (end 3 0) (stroke (width 0.2) (type solid)) (layer "F.SilkS") (uuid "g"))))");
        Rules rules;
        rules.severities[vt::kSilkEdge] = "ignore";
        CHECK(count_by_type(run_drc(board, rules))[vt::kSilkOverlap] == (y == "-0.1" ? 1 : 0));
    }
}

TEST_CASE("The copper edge search precedes the silk gap and the epsilon", "[silk]") {
    const auto b = silk_board(R"(
        (gr_line (start 0 0) (end 4 0) (width 1) (layer Edge.Cuts))
        (gr_line (start 1 0.15) (end 2 0.15) (width 0.1) (layer F.SilkS)))");
    Rules r;
    r.silk_clearance = 100000 + r.epsilon;
    CHECK(check_sample(b, r).violations.empty());
    r.silk_clearance += 1;
    CHECK(count_by_type(check_sample(b, r)).at(vt::kSilkEdge) == 1);
    r.edge_clearance = 0;
    CHECK(check_sample(b, r).violations.empty());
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
    CHECK(count_by_type(result).at(vt::kSilkOverlap) == 4);
    CHECK(count_by_type(result).at(vt::kTrackDangling) == 1);
    CHECK(count_by_type(result).at(vt::kViaDangling) == 1);
    CHECK(count_by_type(result).at(vt::kUnconnected) == 1);
    REQUIRE(result.violations.size() == 9);
    int custom = 0;
    for (const auto& v : result.violations) {
        if (v.severity != "error" || v.type == vt::kUnconnected) continue;
        CHECK((v.required == 200000 || v.required == 300000));
        ++custom;
    }
    CHECK(custom == 3);
}

TEST_CASE("A stroke knockout subtracts its lettering from the silkscreen", "[silk]") {
    const auto b = silk_board(R"(
        (gr_text "I" (at 10 10) (layer F.SilkS knockout) (effects (font (size 2.1 2.1) (thickness 0.2))))
        (gr_line (start 10.2 10) (end 11 10) (width 0.1) (layer F.SilkS))
        (gr_line (start 10 9.5) (end 10 10.5) (width 0.1) (layer F.SilkS)))");
    CHECK(b.items_not_checked == 0);
    const auto result = run_drc(b, Rules{});
    CHECK_FALSE(result.silk_knockout_unchecked);
    CHECK(count_by_type(result).at(vt::kSilkOverlap) == 1);
    auto invalid = b;
    invalid.texts.front().thickness = 0;
    CHECK(run_drc(invalid, Rules{}).silk_knockout_unchecked);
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
    CHECK(check_sample(b, r).violations.empty());
}

TEST_CASE("An ignored mask silk_clearance rule blocks overlapping outer-copper silk hits without blocking non-overlapping gaps", "[silk]") {
    const auto b = silk_board(R"(
        (footprint P1 (layer F.Cu) (at 10 10)
          (pad 1 smd rect (size 1 1) (at 0 0) (layers F.Cu F.Mask) (uuid pad-f)))
        (gr_line (start 10 10.55) (end 14 10.55) (width 0.15) (layer F.SilkS) (uuid s-overlap))
        (gr_line (start 10 10.70) (end 14 10.70) (width 0.15) (layer F.SilkS) (uuid s-gap))
        (footprint P2 (layer B.Cu) (at 20 10)
          (pad 1 smd rect (size 2 2) (at 0 0) (layers B.Cu B.Mask) (uuid pad-b)))
        (gr_line (start 19 10) (end 21 10) (width 0.2) (layer B.SilkS) (uuid s-back)))");
    const auto r = silk_rules(R"(
        (rule ign_f (layer F.Mask) (severity ignore) (constraint silk_clearance (min 0.5mm)))
        (rule cu_f (layer F.Cu) (constraint silk_clearance (min 0.3mm)))
        (rule ign_b (layer B.Mask) (severity ignore) (constraint silk_clearance (min 0.2mm))))");
    const auto result = check_sample(b, r);
    REQUIRE(result.violations.size() == 1);
    CHECK(result.violations[0].type == vt::kSilkOverlap);
    CHECK(result.violations[0].actual == 125000);
    std::ostringstream out;
    write_json(out, b, r, result, "silk");
    CHECK(out.str().find("\"uuid\": \"s-gap\"") != std::string::npos);
    CHECK(out.str().find("s-overlap") == std::string::npos);
    CHECK(out.str().find("s-back") == std::string::npos);
}

TEST_CASE("Hidden silkscreen text boxes collide with mask while hidden fields do not", "[silk]") {
    const auto b = silk_board(R"(
        (footprint P1 (layer F.Cu) (at 10 10)
          (pad 1 smd rect (size 2 2) (at 0 0) (layers F.Cu F.Mask) (uuid pad1))
          (property "Value" "V" (at 0 0) (layer F.SilkS) (hide yes) (uuid hid-field))
          (fp_text_box "S" (start -2 -2) (end 2 2) (layer F.SilkS) (border yes) (stroke (width 0.2) (type solid))
            (uuid hid-silk-box) (effects (font (size 0.5 0.5) (thickness 0.05)) (hide yes)))))");
    const auto result = check_sample(b, Rules{});
    REQUIRE(result.violations.size() == 1);
    CHECK(result.violations[0].type == vt::kSilkMask);
    std::ostringstream out;
    write_json(out, b, Rules{}, result, "silk");
    CHECK(out.str().find("\"uuid\": \"hid-silk-box\"") != std::string::npos);
    CHECK(out.str().find("hid-field") == std::string::npos);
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
    // PCB_VIA::GetDrillValue uses the netclass drill for a zero in the file.
    const auto result = check_sample(b, r);
    REQUIRE(result.violations.size() == 2);
    for (const auto& v : result.violations) {
        CHECK(v.type == vt::kSilkOverlap);
        CHECK(v.severity == "error");
    }
    CHECK(result.violations[0].actual + result.violations[1].actual == 100000);
    std::ostringstream out;
    write_json(out, b, r, result, "silk");
    CHECK(out.str().find("\"uuid\": \"s-fail\"") != std::string::npos);
    CHECK(out.str().find("s-pass") == std::string::npos);
    CHECK(out.str().find("s-zero") != std::string::npos);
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

    // The four pads on the same net always need three connections.
    auto only_connections = [](const DrcResult& result) {
        REQUIRE(result.violations.size() == 3);
        CHECK(count_by_type(result).at(vt::kUnconnected) == 3);
    };
    // Web minimum at 0: openings stay separate.
    const auto unhealed = silk_board("(setup (pad_to_mask_clearance 0.05) (solder_mask_min_width 0))" + body);
    CHECK(unhealed.items_not_checked == 0);
    only_connections(check_sample(unhealed, Rules{}));

    // Web minimum 0.3 mm: narrow gap heals into one opening (1-item finding on s-bridge).
    const auto healed = silk_board("(setup (pad_to_mask_clearance 0.05) (solder_mask_min_width 0.3))" + body);
    CHECK(healed.items_not_checked == 0);
    const auto res = check_sample(healed, Rules{});
    REQUIRE(res.violations.size() == 4);
    CHECK(count_by_type(res).at(vt::kUnconnected) == 3);
    CHECK(count_by_type(res).at(vt::kSilkMask) == 1);
    for (const auto& v : res.violations)
        if (v.type == vt::kSilkMask) CHECK(v.items.size() == 1);

    // Custom F.Mask rule with min 0.2 mm: healed mask (2) + individual pad openings (2).
    const auto custom = silk_rules("(rule sc (layer F.Mask) (constraint silk_clearance (min 0.2mm)))");
    const auto res_custom = check_sample(healed, custom);
    CHECK(count_by_type(res_custom).at(vt::kSilkMask) == 4);

    // Ignored custom F.Mask rule suppresses both healed and individual checks.
    const auto ignored = silk_rules("(rule sc (layer F.Mask) (severity ignore) (constraint silk_clearance (min 0mm)))");
    only_connections(check_sample(healed, ignored));

    // Negative min suppresses healed and individual checks; opt-only uses 0 mm clearance.
    const auto neg = silk_rules("(rule sc (layer F.Mask) (constraint silk_clearance (min -0.1mm)))");
    only_connections(check_sample(healed, neg));
    const auto opt_only = silk_rules("(rule sc (layer F.Mask) (constraint silk_clearance (opt 0.2mm)))");
    CHECK(count_by_type(check_sample(healed, opt_only)).at(vt::kSilkMask) == 1);

    // Ignored silk_over_copper project severity skips the healed mask check.
    Rules proj_ign;
    proj_ign.severities[vt::kSilkMask] = "ignore";
    only_connections(check_sample(healed, proj_ign));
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
    const auto result = run_drc(b, Rules{});
    CHECK(result.mask_faces_unchecked == 0);
    CHECK(result.mask_faces_sampled == 0);
    const auto counts = count_by_type(result);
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
        r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)\n" + dru, {{"F.Cu"}, {"B.Cu"}}, nullptr, {}, b.tech_layers));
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
            {{"F.Cu"}, {"B.Cu"}}, nullptr, {}, b.tech_layers));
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
        r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)\n" + dru, {{"F.Cu"}, {"B.Cu"}}, nullptr, {}, b.tech_layers));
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
    CHECK(res.mask_faces_unchecked == 0);
    CHECK(res.mask_faces_sampled == 0);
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

TEST_CASE("Project settings can turn off mask and edge checks independently", "[silk]") {
    const auto b = silk_board(R"(
        (gr_rect (start 0 0) (end 10 10) (width 0.05) (fill no) (layer Edge.Cuts))
        (footprint X (layer F.Cu) (at 0 0)
            (fp_line (start 1 5) (end 6 5) (width 0.1) (layer F.SilkS)))
        (gr_line (start 5 4) (end 5 6) (width 0.1) (layer F.SilkS))
        (gr_line (start 3 4) (end 3 6) (width 0.1) (layer F.Mask))
        (gr_line (start -1 2) (end 1 2) (width 0.1) (layer F.SilkS)))");
    for (bool mask : {true, false}) {
        for (bool edge : {true, false}) {
            Rules r;
            r.edge_clearance = 200000;
            r.silk_clearance = 100000;
            r.severities[vt::kSilkMask] = mask ? "warning" : "ignore";
            r.severities[vt::kSilkEdge] = edge ? "warning" : "ignore";
            auto counts = count_by_type(run_drc(b, r));
            CHECK(counts[vt::kSilkMask] == (mask ? 1u : 0u));
            CHECK(counts[vt::kSilkEdge] == (edge ? 1u : 0u));
            CHECK(counts[vt::kSilkOverlap] == 1);
        }
    }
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
                                {{"F.Cu"}, {"B.Cu"}}, nullptr, {}, b.tech_layers));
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

TEST_CASE("Healed solder mask includes rotated and polygon mask text boxes", "[silk]") {
    const auto b = read_board(R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (1 F.Mask user) (25 Edge.Cuts user))
        (net 0 "")
        (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0.2))
        (gr_rect (start 0 0) (end 60 30) (stroke (width 0.05) (type default)) (fill no) (layer Edge.Cuts))
        (footprint R45 (layer F.Cu) (at 15 15 45)
            (fp_text_box "R" (start -2 -1) (end 2 1) (layer F.Mask) (border no)
                (effects (font (size 1 1) (thickness 0.15)))))
        (gr_line (start 15 15) (end 15.1 15) (stroke (width 0.1) (type solid)) (layer F.SilkS))
        (gr_line (start 16.0 14.0) (end 16.1 14.0) (stroke (width 0.1) (type solid)) (layer F.SilkS))
        (gr_line (start 16.5 16.5) (end 16.6 16.5) (stroke (width 0.1) (type solid)) (layer F.SilkS))
        (gr_text_box "P" (pts (xy 30 13) (xy 33 16) (xy 31 18) (xy 28 15)) (layer F.Mask)
            (border yes) (stroke (width 0.2) (type solid)) (effects (font (size 1 1) (thickness 0.15))))
        (gr_line (start 30.5 15.5) (end 30.6 15.5) (stroke (width 0.1) (type solid)) (layer F.SilkS))
        (gr_line (start 32.0 13.0) (end 32.1 13.0) (stroke (width 0.1) (type solid)) (layer F.SilkS))
        (gr_text_box "NB" (start 45 14) (end 49 16) (layer F.Mask) (border yes)
            (effects (font (size 1 1) (thickness 0.4))))
        (gr_line (start 47 13.92) (end 47.1 13.92) (stroke (width 0.02) (type solid)) (layer F.SilkS))
        (gr_text_box "BAD" (pts (xy 52 14) (arc (start 52 14) (mid 53 15) (end 54 14))) (layer F.Mask)
            (effects (font (size 1 1) (thickness 0.15))))))");
    CHECK(b.items_not_checked >= 2);  // rotated/polygon boxes remain fail-closed for stroke-based checks
    Rules rules;
    rules.silk_clearance = 0;
    const auto res = run_drc(b, rules);
    // 2 hits on rotated fp_text_box (center + rotated long axis), 1 hit on pts gr_text_box;
    // border-without-stroke does not inflate by text thickness (0.4 mm).
    CHECK(count_by_type(res).at(vt::kSilkMask) == 3);

    // Legacy format (< 20230825): nonnegative stroke enables the box border without an explicit (border yes).
    const auto legacy = read_board(R"((kicad_pcb (version 20221018)
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (1 F.Mask user) (25 Edge.Cuts user))
        (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0.2))
        (gr_rect (start 0 0) (end 20 20) (stroke (width 0.05) (type default)) (fill no) (layer Edge.Cuts))
        (gr_text_box "L" (start 5 8) (end 9 12) (layer F.Mask) (stroke (width 0.4) (type solid))
            (effects (font (size 1 1) (thickness 0.15))))
        (gr_line (start 7 7.88) (end 7.1 7.88) (stroke (width 0.02) (type solid)) (layer F.SilkS))))");
    CHECK(count_by_type(run_drc(legacy, rules)).at(vt::kSilkMask) == 1);
}

TEST_CASE("Ignoring silk_over_copper in the project lets overlapping silk report outer-copper silk_overlap", "[silk]") {
    const auto b = silk_board(R"(
        (footprint P1 (layer F.Cu) (at 10 10)
          (pad 1 thru_hole rect (size 1 1) (drill 0.4) (at 0 0) (layers *.Cu *.Mask) (uuid pad-tht)))
        (gr_line (start 10 10.55) (end 14 10.55) (width 0.15) (layer F.SilkS) (uuid sf-overlap))
        (gr_line (start 10 10.70) (end 14 10.70) (width 0.15) (layer F.SilkS) (uuid sf-gap))
        (gr_line (start 10 10.55) (end 14 10.55) (width 0.15) (layer B.SilkS) (uuid sb-overlap)))");
    auto r = silk_rules(R"(
        (rule cu_f (layer F.Cu) (constraint silk_clearance (min 0.3mm)))
        (rule cu_b (layer B.Cu) (constraint silk_clearance (min 0.3mm))))");
    r.severities[vt::kSilkMask] = "ignore";
    const auto result = check_sample(b, r);
    REQUIRE(result.violations.size() == 3);
    CHECK(count_by_type(result).at(vt::kSilkOverlap) == 3);
    std::ostringstream out;
    write_json(out, b, r, result, "silk");
    CHECK(out.str().find("\"uuid\": \"sf-overlap\"") != std::string::npos);
    CHECK(out.str().find("\"uuid\": \"sf-gap\"") != std::string::npos);
    CHECK(out.str().find("\"uuid\": \"sb-overlap\"") != std::string::npos);
}

TEST_CASE("Custom solder_mask_expansion rules expand open tracks at mw=0 and all mask apertures when healed", "[silk][mask]") {
    const std::string body = R"(
        (footprint P (layer F.Cu) (at 10 10)
            (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net 1 A)))
        (gr_line (start 10.8 9.5) (end 10.8 10.5) (width 0.1) (layer F.SilkS) (uuid s-pad))
        (via (at 20 10) (size 1) (drill 0.4) (layers F.Cu B.Cu) (tenting (front no) (back yes)) (net 1))
        (gr_line (start 20.8 9.5) (end 20.8 10.5) (width 0.1) (layer F.SilkS) (uuid s-via))
        (segment (start 30 9.5) (end 30 10.5) (width 0.4) (layers F.Cu F.Mask) (net 1))
        (gr_line (start 30.5 9.5) (end 30.5 10.5) (width 0.1) (layer F.SilkS) (uuid s-trk))
        (gr_rect (start 39.5 9.5) (end 40.5 10.5) (stroke (width 0.1) (type solid)) (fill yes) (layer F.Mask))
        (gr_line (start 40.8 9.5) (end 40.8 10.5) (width 0.1) (layer F.SilkS) (uuid s-mgr))
        (gr_rect (start 49.5 9.5) (end 50.5 10.5) (stroke (width 0.1) (type solid)) (fill yes) (layers F.Cu F.Mask))
        (gr_line (start 50.8 9.5) (end 50.8 10.5) (width 0.1) (layer F.SilkS) (uuid s-cgr)))";
    auto run_mw = [&](const char* mw) {
        const auto b = read_board(std::string(R"((kicad_pcb (version 20241229)
            (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (1 F.Mask user) (25 Edge.Cuts user))
            (net 0 "") (net 1 A)
            (setup (pad_to_mask_clearance 0) (solder_mask_min_width )") + mw + R"())
            (gr_rect (start 0 0) (end 60 20) (stroke (width 0.05) (type default)) (fill no) (layer Edge.Cuts)))" + body + ")");
        Rules r;
        r.silk_clearance = 0;
        r.custom = std::make_shared<RuleFile>(
            parse_rule_file("(version 1)(rule sme (constraint solder_mask_expansion (opt 0.4mm)))",
                            {{"F.Cu"}, {"B.Cu"}}, nullptr, {}, b.tech_layers));
        REQUIRE(custom_rules_complete(r));
        return run_drc(b, r);
    };
    // At mw=0, only the open track uses solder_mask_expansion in silk_over_copper.
    const auto r0 = run_mw("0");
    REQUIRE(count_by_type(r0).at(vt::kSilkMask) == 1);
    CHECK(r0.violations[0].items.size() == 2);
    // At mw=0.2, healed_mask_polygons expands pad, via, track, mask graphic and copper+mask graphic.
    const auto r2 = run_mw("0.2");
    CHECK(count_by_type(r2).at(vt::kSilkMask) == 5);
}

TEST_CASE("Silk rules use the properties of the two surface drawings", "[silk][mask]") {
    const auto b = silk_board(R"(
        (gr_line (start 1 0) (end 3 0) (width 0.2) (layer F.SilkS))
        (footprint X (layer F.Cu) (at 0 0)
            (fp_line (start 2 0.25) (end 4 0.25) (width 0.1) (layer F.Mask))))");
    REQUIRE(b.graphics.empty());
    REQUIRE(check_sample(b, Rules{}).violations.empty());
    const auto r = silk_rules(R"(
        (rule widths (layer F.Mask)
          (condition "A.Line_Width == 0.2mm && B.Start_X == 2mm")
          (constraint silk_clearance (min 0.15mm))))");
    const auto result = check_sample(b, r);
    REQUIRE(result.violations.size() == 1);
    CHECK(result.violations.front().type == vt::kSilkMask);
    CHECK(result.violations.front().required == 150000);
}

TEST_CASE("Mask range checks do not clip valid coordinates or wrap oversized sums", "[silk][mask]") {
    auto b = silk_board(R"(
        (setup (solder_mask_min_width 0.1))
        (gr_line (start 2100 0) (end 2101 0) (width 0.2) (layer F.SilkS))
        (gr_line (start 2100 0) (end 2101 0) (width 0.1) (layer F.Mask)))");
    const auto r = check_sample(b, Rules{});
    CHECK(r.mask_faces_unchecked == 0);
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations.front().type == vt::kSilkMask);
    CHECK(r.violations.front().items.size() == 1);
    b.mask_min_width = 5000000000.0;
    CHECK(check_sample(b, Rules{}).mask_faces_unchecked == 1);
}

TEST_CASE("A filled round silk rectangle uses its surface drawing for the corner test", "[silk]") {
    const auto b = silk_board(R"(
        (gr_rect (start 0 0) (end 4 2) (radius 0.2) (width 0) (fill yes) (layer F.SilkS))
        (footprint X (layer F.Cu) (at 0 0)
            (fp_line (start 1 1) (end 3 1) (width 0.1) (layer F.SilkS))))");
    REQUIRE(b.graphics.empty());
    REQUIRE(b.surface.size() == 2);
    const auto r = check_sample(b, Rules{});
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations.front().type == vt::kSilkOverlap);
}

TEST_CASE("Saved box glyphs decide thickness independently of silk and mask contacts", "[text][silk][mask]") {
    for (bool healed : {false, true}) {
        const std::string name = healed ? "text_mixed_healed" : "text_mixed";
        CAPTURE(name);
        const Board b = read_board(fixture((name + ".kicad_pcb").c_str()));
        Rules r;
        std::vector<std::string> notes;
        apply_project(parse_json(fixture((name + ".kicad_pro").c_str())), r, notes);
        r.custom = std::make_shared<RuleFile>(parse_board_rules(fixture((name + ".kicad_dru").c_str()), b));
        REQUIRE(custom_rules_complete(r));
        CHECK(b.items_not_checked == 3);
        bool missing_bridge = false;
        for (const auto& note : b.notes)
            if (note.find("solder mask bridges not fully checked") != std::string::npos) missing_bridge = true;
        CHECK(missing_bridge);
        const auto result = run_drc(b, r);
        CHECK(result.text_thickness_unchecked == 0);
        const auto counts = count_by_type(result);
        CHECK(counts.at(vt::kTextThickness) == 3);
        CHECK(counts.at(vt::kNotAllowed) == 2);
        CHECK(counts.at(vt::kSilkOverlap) == 2);
        CHECK(counts.at(vt::kMaskBridge) == 1);
        CHECK(counts.at(vt::kSilkMask) == (healed ? 4 : 1));
        for (const auto& v : result.violations) {
            for (const auto& item : v.items) {
                if (item.kind != ItemKind::Text) continue;
                const auto& t = b.texts.at(static_cast<std::size_t>(item.index));
                if (v.type == vt::kTextThickness) {
                    CHECK(t.glyphs.size() == 1);
                    CHECK(t.strokes.empty());
                } else if (v.type != vt::kNotAllowed) {
                    CHECK_FALSE(t.outline);
                }
            }
        }
    }
}

TEST_CASE("Mask expansion can select user drawings in a footprint with text", "[mask]") {
    const std::string input = R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (1 F.Mask user) (39 User.1 user))
        (net 0 "") (net 1 A) (net 2 B)
        (footprint U (layer F.Cu) (at 0 0)
            (fp_text user "I" (at 0 0) (layer F.Mask) (effects (font (size 2 2) (thickness 0.2))))
            (fp_line (start 1 0) (end 3 0) (layer "User.1") (uuid "a1"))
            (fp_line (start 2 0) (end 4 0) (layer "User.1") (uuid a2))
            (group "wide" (uuid "c1") (members "a2")))
        (footprint V (layer F.Cu) (at 10 10)
            (fp_line (start 1 0) (end 3 0) (layer "User.1"))
            (fp_line (start 2 0) (end 4 0) (layer "User.1"))
            (fp_rect (start 1 0) (end 4 1) (layer "User.1"))
            (fp_line (start 1 0) (end 4 0) (layer "User.1") (solder_mask_margin 0.25)))
        (segment (start -2 -0.3) (end 2 -0.3) (width 0.2) (layer F.Cu) (net 1))
        (segment (start -2 0.3) (end 2 0.3) (width 0.2) (layer F.Cu) (net 2))))";
    const Board b = read_board(input);
    // The full reader keeps all four lines and the rectangle. A local
    // margin contributes directly to the maximum.
    REQUIRE(b.other_graphics.size() == 5);
    CHECK(b.other_graphics[0].group == -1);
    CHECK(b.other_graphics[1].group == 0);
    CHECK(b.other_graphics[4].geom.pts[1].x - b.other_graphics[4].geom.pts[0].x == 3000000);
    const Board simple = read_board(input, nullptr, 0, reads::kAll & ~reads::kMaskRuleGraphics);
    CHECK(simple.other_graphics.empty());
    CHECK(simple.local_shape_mask_margin == 250000);
    CHECK(count_by_type(run_drc(simple, {})) == count_by_type(run_drc(b, {})));
    CHECK(b.local_shape_mask_margin == 250000);
    Rules rules;
    rules.custom = std::make_shared<RuleFile>(parse_board_rules(
        R"x((version 1) (rule wide (layer "User.1") (condition "A.memberOfGroup('wide')")
              (constraint solder_mask_expansion (opt 1mm))))x", b));
    REQUIRE(custom_rules_complete(rules));
    CHECK(count_by_type(run_drc(b, rules)).at(vt::kMaskBridge) == 1);
    CHECK_THROWS_AS(run_drc(simple, rules), std::logic_error);
    CHECK(b.other_graphics[1].uuid == "a2");
}

TEST_CASE("Mask expansion uses the shape after footprint placement", "[silk][mask]") {
    const auto input = fixture("mask_user_turn.kicad_pcb");
    const auto b = read_board(input);
    REQUIRE(b.other_graphics.size() == 1);
    CHECK(b.other_graphics[0].geom.shape == GraphicShape::Poly);
    Rules r;
    r.custom = std::make_shared<RuleFile>(parse_board_rules(fixture("mask_user_turn.kicad_dru"), b));
    REQUIRE(custom_rules_complete(r));
    CHECK(count_by_type(run_drc(b, r)).at(vt::kMaskBridge) == 1);
}

TEST_CASE("Healed mask text expands by the project polygon error", "[text][silk][mask]") {
    const auto b = read_board(fixture("silk_mask_text_error.kicad_pcb"));
    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(fixture("silk_mask_text_error.kicad_pro")), r, notes);
    REQUIRE(r.max_error == 10000);
    CHECK(count_by_type(run_drc(b, r)).at(vt::kSilkMask) == 2);
    r.max_error = 5000;
    CHECK(count_by_type(run_drc(b, r)).at(vt::kSilkMask) == 1);
    auto individual = b;
    individual.mask_min_width = 0;
    CHECK(run_drc(individual, r).violations.empty());
}

TEST_CASE("Custom pad openings match KiCad before and after the web check", "[silk]") {
    const auto b = read_board(fixture("silk_custom_arcs.kicad_pcb"));
    std::istringstream data(fixture("custom_openings.txt"));
    std::string uuid;
    int cases = 0;
    while (data >> uuid) {
        int error, clearance;
        std::size_t paths, count;
        REQUIRE(data >> error >> clearance >> paths >> count);
        CAPTURE(uuid, clearance);
        const auto it = std::find_if(b.pads.begin(), b.pads.end(), [&](const Pad& pad) { return pad.uuid == uuid; });
        REQUIRE(it != b.pads.end());
        REQUIRE_FALSE(it->copper.empty());
        const auto& source = it->copper.front().custom;
        REQUIRE(source);
        const auto result = custom_mask_opening(*source, it->at, it->angle, clearance, error);
        REQUIRE(result);
        REQUIRE(paths == 1);
        REQUIRE(result->size() == paths);
        const auto& region = result->front();
        CHECK(region.holes.empty());
        REQUIRE(region.outline.size() == count);
        for (std::size_t i = 0; i < count; ++i) {
            polyset::Point expected;
            REQUIRE(data >> expected.x >> expected.y);
            CAPTURE(i);
            CHECK(region.outline[i] == expected);
        }
        ++cases;
    }
    CHECK(cases == 6);
    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(fixture("silk_custom_arcs.kicad_pro")), r, notes);
    const auto result = run_drc(b, r);
    CHECK(result.mask_faces_unchecked == 0);
    CHECK(result.mask_faces_sampled == 0);
    CHECK(count_by_type(result).at(vt::kSilkMask) == 2);
    for (const auto& v : result.violations) {
        if (v.type != vt::kSilkMask) continue;
        CHECK(v.items.size() == 1);
        CHECK(v.pos.x < 12000000);  // first column, 1 nm inside the opening
    }
}

TEST_CASE("A healed custom pad uses the cubic even without an arc stroke", "[silk][mask]") {
    const auto b = read_board(fixture("silk_custom_bezier.kicad_pcb"));
    CHECK(b.incomplete_geometry);  // Copper pairs still use the control polygon.
    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(fixture("silk_custom_bezier.kicad_pro")), r, notes);
    const auto result = run_drc(b, r);
    CHECK(result.mask_faces_unchecked == 1);
    CHECK(result.mask_faces_sampled == 1);
    CHECK(count_by_type(result).at(vt::kSilkMask) == 2);
    for (const auto& v : result.violations) {
        if (v.type != vt::kSilkMask) continue;
        CHECK(v.items.size() == 1);
        CHECK(v.pos.x < 12000000);
    }
    const auto& source = b.pads.at(0).copper.at(0).custom;
    REQUIRE(source);
    auto pad = *source;
    REQUIRE(custom_mask_opening(pad, {}, 0, 0, 5000));
    REQUIRE(pad.primitives.at(0).controls.size() == 4);
    pad.primitives.at(0).controls.pop_back();
    CHECK_FALSE(custom_mask_opening(pad, {}, 0, 0, 5000));
}

TEST_CASE("Unsupported mask primitives keep the warning without an arc", "[silk][mask]") {
    for (const auto& primitive : {"(unknown)", "(gr_curve (pts (xy 0 0) (xy 1 1)) (width 0.1))"}) {
        CAPTURE(primitive);
        const auto b = silk_board(std::string(R"(
            (setup (solder_mask_min_width 0.2))
            (gr_line (start 3 0) (end 4 0) (width 0.1) (layer F.SilkS))
            (footprint X (layer F.Cu) (at 0 0)
                (pad 1 smd custom (at 0 0) (size 0.4 0.4) (layers F.Cu F.Mask)
                    (options (anchor circle)) (primitives )") + primitive + ")))");
        CHECK(run_drc(b, Rules{}).mask_faces_unchecked == 1);
    }
}

TEST_CASE("Custom mask arcs retain the warning for unresolved primitives and holes", "[silk]") {
    const auto board = [](const std::string& more) {
        return silk_board(R"(
            (setup (solder_mask_min_width 0.2))
            (gr_line (start -2 0) (end 2 0) (width 0.1) (layer F.SilkS))
            (footprint X (layer F.Cu) (at 0 0)
                (pad 1 smd custom (at 0 0) (size 0.4 0.4) (layers F.Cu F.Mask)
                    (options (anchor circle)) (primitives
                    (gr_arc (start 0 0) (mid 1 1) (end 2 0) (width 0.1)))" + more + ")))");
    };
    for (const auto& primitive : {
             "(gr_line (start 0 0) (end 2 0) (width 0.1))",  // encloses a hole
             "(gr_arc (start 1 0) (mid 0 1) (end 1 0) (width 0.1))",
             "(gr_arc (start 0 0) (end 1 1) (angle 90) (width 0.1))",
             "(gr_rect (start 0 0) (end 1 1) (radius 0.1) (fill yes))",
             "(gr_curve (pts (xy 0 0) (xy 1 1) (xy 1 2) (xy 2 1)) (width 0.1))",
             "(gr_poly (pts (xy 0 0) (xy 1 1) (xy 1 2) (unknown)) (fill yes))",
             "(unknown)"}) {
        CAPTURE(primitive);
        auto b = board(primitive);
        const auto r = run_drc(b, Rules{});
        CHECK(r.mask_faces_unchecked == 1);
        CHECK(r.mask_faces_sampled == 1);
        b.mask_min_width = 0;
        CHECK(run_drc(b, Rules{}).mask_faces_unchecked == 0);
    }
    const auto b = board("(gr_line (start 0 0) (end -1 0) (width 0.1))");
    CHECK(run_drc(b, Rules{}).mask_faces_unchecked == 0);
    const auto& source = b.pads.at(0).copper.at(0).custom;
    REQUIRE(source);
    const auto& pad = *source;
    const auto closed = custom_mask_opening(pad, {}, 0, -500000, 5000);
    REQUIRE(closed);
    CHECK(closed->empty());
    CHECK_THROWS_AS(custom_mask_opening(pad, {}, 0, INT32_MAX, 5000), std::overflow_error);
    CHECK_THROWS_AS(custom_mask_opening(pad, {INT32_MAX, 0}, 0, 10000, 5000), std::overflow_error);
}

TEST_CASE("Text and drawings survive removal of their parent footprint", "[silk][text][mask]") {
    auto b = silk_board(R"(
        (net 1 A) (net 2 B)
        (footprint X (layer F.Cu) (at 0 0)
          (fp_text user "I" (at 0 0) (layer F.Cu) (effects (font (size 2 2) (thickness 0.2))))
          (fp_text user "I" (at 0 0) (layer F.Mask) (effects (font (size 2 2) (thickness 0.2))))
          (fp_line (start -1 0) (end 1 0) (layer F.SilkS) (width 0.1))
          (fp_line (start -1 0) (end 1 0) (layer F.Mask) (width 0.1))
          (fp_line (start -1 0) (end 1 0) (layer F.Cu) (width 0.1)))
        (segment (start -2 -0.3) (end 2 -0.3) (width 0.2) (layer F.Cu) (net 1))
        (segment (start -2 0.3) (end 2 0.3) (width 0.2) (layer F.Cu) (net 2)))");
    REQUIRE(b.footprints.size() == 1);
    REQUIRE(b.texts.size() == 2);
    REQUIRE(b.texts[0].footprint == 0);
    b.footprints.clear();
    const auto r = silk_rules(R"(
        (rule visible (layer F.Cu) (condition "A.Visible") (constraint disallow text))
        (rule expand (condition "!A.Locked") (constraint solder_mask_expansion (opt 0mm))))");
    const auto result = check_sample(b, r);
    const auto counts = count_by_type(result);
    CHECK(counts.at(vt::kNotAllowed) == 1);
    CHECK(counts.at(vt::kMaskBridge) == 1);
    CHECK(counts.at(vt::kSilkMask) == 1);
    std::ostringstream json;
    write_json(json, b, r, result, "edited");
    CHECK(json.str().find("silk_over_copper") != std::string::npos);
    const auto report = make_kicad_report(b, r, result, "edited");
    CHECK(std::any_of(report.violations.begin(), report.violations.end(), [](const auto& v) {
        return v.type == vt::kNotAllowed && !v.items.empty() && v.items.front().description == "PCB text 'I' on F.Cu";
    }));
}

TEST_CASE("Checking an edited board rejects broken pad ownership and geometry", "[mask]") {
    auto b = silk_board(R"(
        (footprint X (layer F.Cu) (at 0 0)
            (pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask))))");
    SECTION("detached pads cannot inherit a mask rule from the missing parent") {
        b.footprints.clear();
        const auto rules = silk_rules(R"x((rule pad (condition "A.Type == 'Footprint'") (constraint solder_mask_expansion (opt 1mm))))x");
        CHECK_NOTHROW(check_sample(b, rules));
        return;
    }
    SECTION("removed pad") { b.pads.clear(); }
    SECTION("pad outside the parent's range") { b.footprints.front().pad_count = 0; }
    SECTION("empty padstack") { b.pads.front().copper.clear(); }
    SECTION("missing source shape") { b.pads.front().geoms.clear(); }
    SECTION("stale padstack variant") { b.pads.front().layer_shape = {1}; }
    SECTION("missing checked layer") { b.pads.front().checked_shapes = {0}; }
    SECTION("stale checked variant") {
        b.pads.front().checked_shapes = {1};
        b.pads.front().checked_layers = {0};
    }
    CHECK_THROWS_AS(check_sample(b, Rules{}), std::logic_error);
}

TEST_CASE("Mask expansion sees copper on a disabled inner layer", "[mask]") {
    auto b = silk_board(R"(
        (setup (pad_to_mask_clearance 0.2))
        (net 1 A) (net 2 B)
        (footprint X (layer F.Cu) (at 0 0)
            (pad 1 smd rect (at 0 0) (size 1 1) (layers In1.Cu F.Mask) (net 1))
            (pad 2 smd rect (at 1.15 0) (size 1 1) (layers F.Cu F.Mask) (net 2) (solder_mask_margin 0))
            (pad "" smd rect (at 10 0) (size 1 1) (layers F.Mask))))");
    REQUIRE(b.pads.size() == 3);
    CHECK(b.pads[0].layers == 0);
    CHECK(b.pads[0].mask_expansion(0) == 200000);
    CHECK(b.pads[2].mask_expansion(0) == 0);
    CHECK(count_by_type(check_sample(b, Rules{})).at(vt::kMaskBridge) == 1);
}

TEST_CASE("Pads still select rear mask and silk when the layer rows are absent", "[mask][silk]") {
    const auto b = read_board(R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal))
        (net 1 A) (net 2 B)
        (footprint X (layer B.Cu) (at 0 0)
            (pad 1 smd rect (at 0 0) (size 1 1) (layers B.Cu B.Mask) (net 1))
            (pad 2 smd rect (at 0.9 0) (size 1 1) (layers B.Cu B.Mask) (net 2))
            (pad 3 smd rect (at 0 0) (size 0.2 0.2) (layers B.SilkS)))))");
    CHECK(b.mask_layers == 0);
    CHECK(b.enabled_other_layers == 4);
    const auto result = check_sample(b, Rules{});
    const auto counts = count_by_type(result);
    CHECK(counts.at(vt::kSilkMask) == 1);
    CHECK(counts.at(vt::kMaskBridge) == 1);
    const auto report = make_kicad_report(b, Rules{}, result, "rear");
    CHECK(std::any_of(report.violations.begin(), report.violations.end(), [](const auto& v) {
        return v.type == vt::kMaskBridge && v.description.starts_with("Rear solder mask");
    }));
}

TEST_CASE("Expansion rules see each placed User.N line after the input is gone", "[mask]") {
    auto read = [](const std::string& layer) {
        std::string input = fixture("mask_user_lines.kicad_pcb");
        const auto pos = input.rfind("(layer \"User.1\")");
        REQUIRE(pos != std::string::npos);
        input.replace(pos, std::string_view("(layer \"User.1\")").size(), layer);
        // Put the matching stroke in a later batch.
        std::string extra;
        while (extra.size() < 65536) extra += "(fp_line (start 0 0) (end 1 0) (layer \"User.1\"))\n";
        input.insert(input.find("(fp_line"), extra);
        return read_board(input);
    };
    for (const auto& layer : {"(layer \"User.1\")", "(layer User.1)", "(layer   \"User.1\")"}) {
        const auto b = read(layer);
        auto bridges = [&](const std::string& condition) {
            Rules rules;
            rules.custom = std::make_shared<RuleFile>(parse_board_rules(
                "(version 1) (rule wide (layer \"User.1\") (condition \"" + condition +
                "\") (constraint solder_mask_expansion (opt 1mm)))", b));
            REQUIRE(custom_rules_complete(rules));
            auto counts = count_by_type(check_sample(b, rules));
            return counts[vt::kMaskBridge];
        };
        CHECK(bridges("A.Start_X > 21mm && A.Line_Width == 0.31mm && A.Line_Style == 'Dashed'") == 1);
        CHECK(bridges("A.Start_X == 0mm") == 0);
    }
}

TEST_CASE("Unsupported surface graphics do not invalidate copper connectivity", "[silk][mask]") {
    const auto b = silk_board(R"(
        (gr_rect (start 1 1) (end 2 2) (fill (hatch)) (layer F.SilkS))
        (gr_poly (pts) (layer B.Mask))
        (gr_rect (start 3 3) (end 4 4) (fill (hatch)) (layer F.Fab))
        (footprint X (layer F.Cu) (fp_poly (pts) (layer B.CrtYd))))");
    CHECK_FALSE(b.unread_connections);
    CHECK(b.copper_graphics_not_checked == 0);
    CHECK(b.unread_copper == 0);
    CHECK(b.items_not_checked == 2);
    CHECK(b.unsupported_silk_targets == (surface_bit::kFabF | surface_bit::kCrtYdB));
    REQUIRE(b.notes.size() == 2);
    CHECK(b.notes[0].find("F.SilkS") != std::string::npos);
    CHECK(b.notes[1].find("B.Mask") != std::string::npos);
}

TEST_CASE("A mask bridge exemption can be on either aperture", "[mask]") {
    for (int allowed : {-1, 0, 1}) {
        std::string items = R"((net 1 A) (net 2 B))";
        for (int j : {0, 1}) {
            items += "(footprint P (layer F.Cu) (at " + std::to_string(j) + " 0)";
            if (allowed == j) items += " (attr allow_soldermask_bridges)";
            items += " (pad 1 smd rect (at 0 0) (size 1.2 1) (layers F.Cu F.Mask) (net " + std::to_string(j + 1) + ")))";
        }
        const auto counts = count_by_type(check_sample(silk_board(items), Rules{}));
        CHECK(counts.contains(vt::kMaskBridge) == (allowed < 0));
    }
}

TEST_CASE("Arc strokes use the rectangle core and the signed mask margin", "[mask]") {
    const auto b = read_board(fixture("mask_arc_pads.kicad_pcb"));
    Rules rules;
    std::vector<std::string> notes;
    apply_project(parse_json(fixture("mask_arc_pads.kicad_pro")), rules, notes);
    const auto result = run_drc(b, rules);
    CHECK(count_by_type(result).at(vt::kMaskBridge) == 2);
    for (const auto& v : result.violations)
        if (v.type == vt::kMaskBridge) CHECK(v.pos.x > 25000000);
}

TEST_CASE("A filled silk circle inside an aperture measures to the nearest side", "[silk]") {
    const auto b = read_board(fixture("silk_circle_inside.kicad_pcb"));
    const auto r = silk_rules(R"((rule mask (layer F.Mask) (constraint silk_clearance (min 0.2mm))))");
    const auto result = run_drc(b, r);
    std::vector<double> actual;
    for (const auto& v : result.violations)
        if (v.type == vt::kSilkMask) actual.push_back(v.actual);
    std::sort(actual.begin(), actual.end());
    CHECK(actual == std::vector<double>{0, 700000, 1700000});
}

TEST_CASE("Only simple copper text boxes supply a creepage border and saved glyphs", "[text][creepage]") {
    auto read = [](const std::string& layers, const std::string& angle) {
        return silk_board("(gr_text_box X (start 1 1) (end 4 4) " + layers + " (angle " + angle + ")"
                          " (effects (font (face FreeMono) (size 1 1))) (render_cache X " + angle +
                          " (polygon (pts (xy 1 1) (xy 2 1) (xy 2 2) (xy 1 2)))))");
    };
    for (auto b : {read("(layer F.Cu)", "30"), read("(layers F.Cu B.Cu)", "0"), read("(layer F.Cu)", "90")}) {
        REQUIRE(b.texts.size() == 1);
        const auto& t = b.texts.front();
        CHECK(t.stroke_box_end.has_value() == (t.angle == 90));
        CHECK(t.glyphs.size() == 1);  // The thickness check can still use the cache.
    }
}

TEST_CASE("The reader skips unused technical drawings and retains local margins", "[mask][silk]") {
    const auto input = R"((kicad_pcb (setup (pad_to_mask_clearance 0.1))
        (gr_line (start 0 1) (end 0 2) (layer Eco1.User))
        (footprint X
            (fp_line (start 1 0) (end 2 0) (layer F.Fab))
            (fp_line (start 3 0) (end 4 0) (stroke (width 0.1) (type solid)) (layer "B.Fab") (uuid "id"))
            (fp_line (start 5 0) (end 6 0) (layer User.Drawings))
            (fp_line (start 7 0) (end 8 0) (layer Eco2.User) (solder_mask_margin 0.3)))))";
    const auto base = reads::kAll & ~reads::kMaskRuleGraphics;
    const auto simple = read_board(input, nullptr, 0, base);
    CHECK(simple.surface.empty());
    CHECK(simple.other_graphics.empty());
    CHECK(simple.shape_mask_margin == 300000);
    CHECK(simple.local_shape_mask_margin == 300000);
    const auto r = silk_rules("(rule fab (layer F.Fab) (constraint silk_clearance (min 0.2mm)))");
    const auto full = read_board(input, nullptr, 0, base | rule_reads(*r.custom));
    CHECK(full.surface.size() == 2);
    CHECK(full.other_graphics.size() == 2);
    CHECK_THROWS_AS(run_drc(simple, r), std::logic_error);
}

TEST_CASE("Silk clipping keeps a tiny rectangle and subtracts an external footprint hole", "[silk]") {
    Rules rules;
    rules.silk_clearance = 150000;
    const auto tiny = read_board(fixture("silk_tiny_rect.kicad_pcb"));
    const auto counts = count_by_type(run_drc(tiny, rules));
    CHECK(counts.at(vt::kInvalidOutline) == 1);
    CHECK_FALSE(counts.contains(vt::kSilkOverlap));
    CHECK_FALSE(counts.contains(vt::kSilkMask));

    auto text = fixture("silk_external_cutout.kicad_pcb");
    const auto result = check_sample(read_board(text), rules);
    REQUIRE(count_by_type(result).at(vt::kSilkOverlap) == 1);
    for (const auto& v : result.violations)
        if (v.type == vt::kSilkOverlap) CHECK(v.pos.x > 15000000);
    // With the pad inside, the circle is a second board and both pairs count.
    text.replace(text.find("(at 5 0 0)"), 10, "(at 0 0 0)");
    CHECK(count_by_type(check_sample(read_board(text), rules)).at(vt::kSilkOverlap) == 2);
}

TEST_CASE("silk pairs still count when the edges enclose no board material", "[silk]") {
    for (const auto* name : {"silk_tiny_arc.kicad_pcb", "silk_footprint_hole.kicad_pcb"}) {
        CAPTURE(name);
        const auto b = read_board(fixture(name));
        Rules r;
        r.silk_clearance = 150000;
        const auto counts = count_by_type(check_sample(b, r));
        CHECK(counts.at(vt::kSilkMask) == 1);
        CHECK(counts.at(vt::kSilkOverlap) == 1);
    }
    const auto nested = read_board(fixture("silk_nested_fp.kicad_pcb"));
    CHECK(count_by_type(check_sample(nested, Rules{})).at(vt::kSilkMask) == 1);

    // Put the pad inside the footprint circle. It now defines a board,
    // so KiCad skips the two pairs outside it.
    auto text = fixture("silk_footprint_hole.kicad_pcb");
    text.replace(text.find("(at 5 0 0)"), 10, "(at 0 0 0)");
    const auto counts = count_by_type(check_sample(read_board(text), Rules{}));
    CHECK_FALSE(counts.contains(vt::kSilkMask));
    CHECK_FALSE(counts.contains(vt::kSilkOverlap));
}

TEST_CASE("the mask search uses a tented via's box before it tests its bore", "[mask]") {
    Rules rules;
    rules.silk_clearance = 100000;
    // The via box extends one extra nm at its right edge. Both boxes
    // grow by 0.1 mm. The other via is always inside the search.
    for (const auto& [x, expected] : {std::pair{"9.1495", 1}, {"9.174998", 1}, {"9.174999", 2}, {"9.175", 2}}) {
        CAPTURE(x);
        auto text = fixture("mask_bored_via.kicad_pcb");
        text.replace(text.find("9.1495"), 6, x);
        const auto counts = count_by_type(run_drc(read_board(text), rules));
        CHECK(counts.at(vt::kMaskBridge) == expected);
    }
}

TEST_CASE("A mask polygon uses the stored arc chain before the mask offset", "[silk][mask]") {
    const Board b = read_board(fixture("silk_mask_curves.kicad_pcb"));
    REQUIRE_FALSE(b.mask_graphics.empty());
    const auto& shape = b.mask_graphics.back().geom;
    REQUIRE(shape.shape == GraphicShape::Poly);
    const auto arc = polyset::arc_chain({34000000, 10000000}, {36000000, 8000000}, {38000000, 10000000},
                                        0, static_cast<int>(kOutlineArcError));
    REQUIRE(shape.pts.size() == arc.size() + 2);
    for (std::size_t i = 0; i < arc.size(); ++i) {
        CHECK(shape.pts[i + 1].x == arc[i].x);
        CHECK(shape.pts[i + 1].y == arc[i].y);
    }
    const auto r = check_sample(b, Rules{});
    CHECK(r.mask_faces_unchecked == 0);
    CHECK(count_by_type(r).at(vt::kSilkMask) == 5);
}

TEST_CASE("A polygon arc too wide for KiCad integer math leaves the mask incomplete", "[silk][mask]") {
    const auto b = silk_board(R"(
        (setup (solder_mask_min_width 0.1))
        (gr_line (start 0 2) (end 1 2) (width 0.1) (layer F.SilkS))
        (gr_poly (pts (xy -1100 1) (arc (start -1100 0) (mid 0 0.0001) (end 1100 0)) (xy 1100 1))
                 (fill yes) (width 0) (layer F.Mask)))");
    REQUIRE(b.mask_graphics.size() == 1);
    CHECK(b.mask_graphics.front().geom.outline_overflow);
    CHECK(check_sample(b, Rules{}).mask_faces_unchecked == 1);
}
