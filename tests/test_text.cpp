// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <sstream>

#include "fixtures.hpp"
#include "hd/cli.hpp"
#include "hd/dru.hpp"
#include "hd/project.hpp"
#include "hd/report.hpp"

using namespace hd;

namespace {
constexpr const char* outline = " (gr_rect (start -20 -20) (end 100 100) (fill no) (layer Edge.Cuts))";
Board text_board(const std::string& body) {
    return read_board(R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user "F.Silkscreen") (7 B.SilkS user)
                (1 F.Mask user) (3 B.Mask user) (35 F.Fab user) (33 B.Fab user) (9 B.Paste user) (39 User.1 user)))" + body + outline + ")");
}

Rules text_rules(const std::string& s) {
    Rules r;
    r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)" + s, {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(r.custom->errors.empty());
    return r;
}
}  // namespace

TEST_CASE("Text height is first. Automatic pen width uses the second size", "[text]") {
    const auto b = text_board(R"(
        (gr_text "" (layer F.SilkS) (uuid a) (effects (font (size 0.8 0.64)) (hide yes)))
        (gr_text "x" (layer B.SilkS) (effects (font (size 0.799999 0.4) (bold yes) (thickness 0.000001)) (justify mirror)))
        (gr_text "y" (layer F.SilkS knockout) (effects (font (size 1 0.3) (bold yes) (thickness 0.3))))
        (gr_text "z" (layer F.Fab) (effects (font (size 1 2) (thickness 0.08) bold)))
        (gr_text "default" (layer F.SilkS) (effects (font)))
        (gr_text_box "hidden" (layer B.SilkS) (effects (hide yes))))");
    REQUIRE(b.texts.size() == 5);
    CHECK(b.texts[0].uuid == "a");
    CHECK(b.texts[0].height == 800000);
    CHECK(b.texts[0].thickness == 80000);
    CHECK(b.texts[1].thickness == 80000);
    CHECK(b.texts[2].thickness == 75000);
    CHECK(b.texts[3].thickness == 80000);
    CHECK(b.texts[4].height == 1524000);
    auto drc = run_drc(b, Rules{});
    REQUIRE(drc.violations.size() == 2);
    CHECK(drc.violations[0].type == vt::kTextHeight);
    CHECK(drc.violations[0].actual == 799999);
    CHECK(describe(b, drc.violations[0]).find("0.799999 mm < 0.800000 mm") != std::string::npos);
    CHECK(drc.violations[1].type == vt::kTextThickness);
    CHECK(drc.violations[1].required == 80000);
    CHECK(drc.violations[1].severity == "warning");
    CHECK_THROWS(text_board("(gr_text x (effects (font (size 1 -2))))"));
    CHECK_THROWS(text_board("(gr_text x (effects (font (thickness -1))))"));
}

TEST_CASE("Visible fields and footprint text have their own position and mirror", "[text]") {
    const auto b = text_board(R"(
        (footprint "Lib:T" (layer "B.Cu") (at 10 20 90)
          (property "Reference" "T1" (layer B.SilkS) (at 2 3) (uuid ref))
          (property "Value" "" (layer B.Fab) (hide yes) (uuid val) (effects (hide no)))
          (property "Footprint" "X" (layer B.Fab))
          (property "Hidden" "x" (layer B.SilkS) (hide yes))
          (fp_text value "v" (layer B.SilkS) hide)
          (fp_text user "x" (layer F.Mask) (effects (justify mirror)))
          (fp_text_box "x" (start 1 2) (end 3 4) (layer B.SilkS) (effects (justify mirror))))
        (gr_text "front" (layer F.Cu) (effects (justify mirror)))
        (gr_text "back" (layer B.Cu))
        (gr_text "paste" (layer B.Paste)))");
    REQUIRE(b.texts.size() == 7);
    CHECK(b.texts[0].at.x == 13000000);
    CHECK(b.texts[0].at.y == 18000000);
    CHECK(b.texts[3].kind == Text::Box);
    CHECK(b.texts[3].at.x == 12000000);
    CHECK(b.items_not_checked == 2);
    CHECK(b.unread_copper == 2);
    auto result = run_drc(b, Rules{});
    REQUIRE(result.violations.size() == 5);
    CHECK(count_by_type(result).at(vt::kMirroredFront) == 2);
    CHECK(count_by_type(result).at(vt::kNonmirroredBack) == 3);
    CHECK(std::string(kind_name(ItemKind::Text)) == "text");
    std::ostringstream out;
    write_json(out, b, Rules{}, result, "test");
    CHECK(out.str().find("\"uuid\": \"val\"") != std::string::npos);
    CHECK(out.str().find("text is not mirrored on B.Fab") != std::string::npos);
    CHECK(out.str().find("mirrored text on F.Mask") != std::string::npos);
    CHECK(out.str().find("\"kind\": \"text\"") != std::string::npos);
    CHECK(read_board("(kicad_pcb (version 20220101) (footprint X (property Value x)))").texts.empty());
}

TEST_CASE("Text rules select the layer, type and parent footprint", "[text]") {
    const auto b = text_board(R"(
        (gr_text_box "x" (layer F.SilkS) (pts (xy 2 4)) (effects (font (size 1.1 1) (thickness 0.16))))
        (footprint "Lib:T" (layer F.Cu) (at 0 0)
          (property "Reference" "T1" (layer F.Fab))
          (fp_text user "a" (layer B.Fab) (effects (font (size 0.9 1)) (justify mirror))))
        (dimension (type aligned) (layer F.Fab) (uuid a) (pts (xy 2 3)) (gr_text "1" (uuid b)))
        (dimension (type leader) (layer F.Fab) (uuid c) (gr_text "2"))
        (table (layer F.Mask) (cells (table_cell "3" (start 4 5) (uuid d))))
        (gr_text "x" (layer User.1) (effects (font (size 1 1))))
        (gr_text "y" (layer F.Cu) (effects (font (size 1 1)))))");
    REQUIRE(b.texts.size() == 8);
    CHECK(b.texts[3].uuid == "b");
    CHECK(b.texts[3].at.y == 3000000);
    CHECK(b.texts[4].uuid == "c");
    CHECK(b.texts[5].kind == Text::Cell);
    Rules r = text_rules(R"x(
        (rule box (layer "*.SilkS") (condition "A.Type == 'Text Box'") (severity error)
          (constraint text_height (max 1mm)) (constraint text_thickness (max 0.15mm)))
        (rule fab (layer B.Fab) (condition "A.Type == 'Text' && A.memberOfFootprint('T1')")
          (constraint text_height (min 1mm)))
        (rule dimensions (condition "A.Type == 'Dimension' || A.Type == 'Leader'") (constraint text_height (max 1mm)))
        (rule cell (condition "A.Layer == 'F.Mask' && A.Type == 'Table Cell'") (constraint text_height (max 1mm)))
        (rule user (layer "User.1") (constraint text_height (min 2mm)))
        (rule outer (layer outer) (constraint text_height (min 2mm)))
        (rule ignore (layer B.Fab) (severity ignore) (constraint text_thickness (min 2mm))))x");
    REQUIRE(custom_rules_complete(r));
    const auto result = run_drc(b, r);
    REQUIRE(result.violations.size() == 8);
    CHECK(result.violations.front().severity == "error");
    CHECK(result.violations.front().required == 1000000);
    CHECK(result.violations.front().pos.y == 4000000);
    CHECK(rule_name(r, result.violations[1]) == "fab");
    CHECK(rule_name(r, result.violations.back()) == "box");
    CHECK_FALSE(custom_rules_complete(text_rules(
            R"x((rule geo (condition "A.intersectsArea('X')") (constraint text_height (min 1mm))))x")));
}

TEST_CASE("Only new fields without effects use the layer style", "[text]") {
    const auto b = text_board(R"(
        (footprint "L:T" (layer B.Cu) (at 0 0)
          (property "Value" "x" (uuid v))
          (property "Silk" "x" (layer B.SilkS))
          (property "Fab" "x")
          (property "Cu" "x" (layer F.Cu))
          (property "Named" "x" (layer B.Mask) (effects (font (size 1 1))))))");
    REQUIRE(b.texts.size() == 5);
    CHECK(b.texts[0].height == 1270000);
    CHECK(b.texts[1].thickness == 100000);
    CHECK(b.texts[1].mirrored);
    CHECK(b.texts[2].thickness == 150000);
    CHECK(b.texts[2].mirrored);
    CHECK(b.texts[3].height == 1500000);
    CHECK(b.texts[3].thickness == 300000);
    CHECK_FALSE(b.texts[3].mirrored);
    CHECK_FALSE(b.texts[4].mirrored);
    const auto result = run_drc(b, Rules{});
    REQUIRE(result.violations.size() == 1);
    CHECK(result.violations[0].items[0].index == 4);
}

TEST_CASE("A dimension can use its default text style", "[text]") {
    const auto b = text_board(R"(
        (dimension (type center) (layer B.SilkS) (uuid center) (pts (xy 5 2) (xy 7 4)))
        (footprint "L:T" (at 10 5) (dimension (type aligned) (uuid fp) (pts (xy 1 2) (xy 2 3)))))");
    REQUIRE(b.texts.size() == 2);
    CHECK(b.texts[0].uuid == "center");
    CHECK(b.texts[0].height == 1270000);
    CHECK(b.texts[0].thickness == 158750);
    CHECK(b.texts[1].at.x == 11000000);
    const auto result = run_drc(b, Rules{});
    REQUIRE(result.violations.size() == 1);
    CHECK(result.violations[0].type == vt::kNonmirroredBack);
}

TEST_CASE("Board text limits can be zero. Later rules change one bound at a time", "[text]") {
    const auto b = text_board(R"((gr_text "x" (layer F.SilkS) (effects (font (size 0.7 1) (thickness 0.05)))))");
    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(R"({"board":{"design_settings":{"rules":{"min_text_height":0,"min_text_thickness":0.05}}}})"), r, notes);
    CHECK(run_drc(b, r).violations.empty());
    r = text_rules("(rule first (constraint text_height (min 0.6mm))) (rule second (constraint text_height (max 0.9mm)))");
    r.severities["text_thickness"] = "ignore";
    CHECK(run_drc(b, r).violations.empty());
    CHECK(run_drc(read_board(std::string("(kicad_pcb (layers (0 F.Cu signal)) (gr_text x (layer B.SilkS))") + outline + ")"), Rules{}).violations.empty());
}

TEST_CASE("Outline font thickness needs glyphs only for a positive minimum", "[text]") {
    const std::string item = R"((gr_text "a" (layer F.SilkS) (effects (font (face "Arial") (size 1 1) (thickness 0.01)))))";
    const Board b = text_board(item);
    CHECK(run_drc(b, Rules{}).text_thickness_unchecked == 1);
    Rules r = text_rules("(rule off (constraint text_thickness (min 0mm) (max 0.001mm)))");
    CHECK(run_drc(b, r).text_thickness_unchecked == 0);
    CHECK(run_drc(b, r).violations.empty());
    const auto in = hd::test::write_tmp("font.kicad_pcb", "(kicad_pcb (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user)) " + item + outline + ")");
    std::ostringstream out, err;
    CHECK(run_cli({"--input", in.string(), "--no-project", "--report", "-"}, out, err) == kExitIncomplete);
    CHECK(out.str().find("text_thickness not fully checked") != std::string::npos);
}

TEST_CASE("A board text box uses each saved outline glyph separately", "[text]") {
    const std::string box = R"((gr_text_box "II" (start 0 0) (end 5 5) (layer F.SilkS) (uuid box)
        (effects (font (face "FreeMono") (size 1 1) (thickness 0.2)))
        (render_cache "II" 0
          (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1) (xy 0 1) (xy 0 0))
                   (pts (xy 0.3 0.3) (xy 0.7 0.3) (xy 0.7 0.7) (xy 0.3 0.7)))
          (polygon (pts (xy 2 0) (xy 2.04 0) (xy 2.04 0) (xy 2.04 1) (xy 2 1))))))";
    const auto b = text_board(box);
    REQUIRE(b.texts.size() == 1);
    const auto& glyphs = b.texts.front().glyphs;
    REQUIRE(glyphs.size() == 2);
    CHECK(glyphs[0].outline.size() == 4);
    CHECK(glyphs[0].holes.size() == 1);
    CHECK(glyphs[1].outline.size() == 4);
    const auto result = run_drc(b, Rules{});
    CHECK(result.text_thickness_unchecked == 0);
    REQUIRE(result.violations.size() == 1);
    const Violation& v = result.violations.front();
    CHECK(v.type == vt::kTextThickness);
    CHECK(v.required == 80000);
    CHECK(v.severity == "warning");
    CHECK(describe(b, v).find("insufficient stroke weight") != std::string::npos);
    const auto r = text_rules("(rule thinner (constraint text_thickness (min 0.02mm) (max 0.001mm)))");
    CHECK(run_drc(b, r).violations.empty());
    const auto strict = text_rules("(rule strict (severity error) (constraint text_thickness (min 0.5mm)))");
    const auto fail = run_drc(b, strict);
    REQUIRE(fail.violations.size() == 1);
    CHECK(fail.violations.front().severity == "error");
    CHECK(fail.violations.front().rule == 0);
    Rules oversized;
    oversized.min_text_thickness = 3e9;
    CHECK(run_drc(b, oversized).text_thickness_unchecked == 1);
}

TEST_CASE("Outline thickness checks topology before it compares areas", "[text]") {
    auto rectangle = [](int width, int height) {
        return polyset::Region{{{0, 0}, {width, 0}, {width, height}, {0, height}}, {}};
    };
    // The first outline disappears. The second survives but loses more
    // than 10% of its area. The third loses only its corners.
    CHECK(polyset::thin_glyph(rectangle(80000, 1000000), 90000));
    const auto square = rectangle(100000, 100000);
    CHECK(polyset::offset({square}, -45000, polyset::Join::Square).size() == 1);
    CHECK(polyset::thin_glyph(square, 90000));
    CHECK_FALSE(polyset::thin_glyph(rectangle(100000, 1000000), 90000));
    // An odd minimum rounds down before both offsets.
    CHECK_FALSE(polyset::thin_glyph(rectangle(100000, 1000000), 90001));
}

TEST_CASE("An inscribed hole changes KiCad's glyph topology even at a zero offset", "[text][polyset]") {
    polyset::Region glyph{{{0, 0}, {4000000, 0}, {4000000, 4000000}, {0, 4000000}},
                          {{{0, 4000000}, {4000000, 400000}, {400000, 0}}}};
    // Ordinary polygon operations must still repair the misplaced hole.
    const auto repaired = polyset::offset({glyph}, 0, polyset::Join::Square);
    REQUIRE(repaired.size() == 1);
    CHECK(repaired.front().holes.size() == 1);
    CHECK(polyset::thin_glyph(glyph, 1));
    glyph.holes[0][1].x -= 100000;
    glyph.holes[0][2].y += 100000;
    CHECK_FALSE(polyset::thin_glyph(glyph, 1));
}

TEST_CASE("Only a cache that KiCad keeps can decide outline thickness", "[text]") {
    const std::string glyph = "(polygon (pts (xy 0 0) (xy 1 0) (xy 1 1) (xy 0 1)))";
    auto unchecked = [&](std::string text, std::string cache, std::string suffix = "") {
        const std::string item = "(gr_text_box \"" + text + "\" (start 0 0) (end 5 5) (angle 90) (layer F.SilkS)"
                                 " (effects (font (face \"FreeMono\") (size 1 1))) (render_cache " + cache + ")" + suffix + ")";
        return run_drc(text_board(item), Rules{}).text_thickness_unchecked;
    };
    CHECK(unchecked("A", "A 90 " + glyph) == 0);
    CHECK(unchecked("A", "A 0 " + glyph) == 1);
    CHECK(unchecked("A", "B 90 " + glyph) == 1);
    CHECK(unchecked("A", "A 90 " + glyph, " (angle 0)") == 1);
    CHECK(unchecked("B C", "\"B C\" 90 " + glyph) == 1);
    CHECK(unchecked("<<<ESC_AT:", "\"<<<ESC_AT:\" 90 " + glyph) == 1);
    CHECK(unchecked("<<<ESC_DOLLAR:", "\"<<<ESC_DOLLAR:\" 90 " + glyph) == 1);
    CHECK(unchecked("${LAYER}", "${LAYER} 90 " + glyph) == 1);
    CHECK(unchecked("A", "A 90") == 1);
    CHECK(unchecked("A", "A 90 (polygon)") == 1);
    CHECK(unchecked("A", "A 90 (polygon (pts (xy 0 0)))") == 1);
    CHECK(unchecked("A", "A 90 (polygon (other))") == 1);
    CHECK(unchecked("A", "A 90 (polygon (pts (arc)))") == 1);
    CHECK(unchecked("A", "A 90 (polygon (pts (xy 2148 0) (xy 1 1) (xy 2 0)))") == 1);
    // Individual coordinates fit, but the span exceeds KiCad's segment range in Simplify.
    CHECK(unchecked("A", "A 90 (polygon (pts (xy -1500 0) (xy 1500 0) (xy 1500 1) (xy -1500 1)))") == 1);
    const auto b = text_board(R"(
        (gr_text "A" (at 0 0 0) (layer F.SilkS) (effects (font (face "FreeMono") (size 1 1)))
          (render_cache "A" 0 (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1)))))
        (footprint "F" (layer F.Cu) (at 0 0)
          (fp_text_box "A" (start 0 0) (end 5 5) (layer F.SilkS) (effects (font (face "FreeMono") (size 1 1)))
            (render_cache "A" 0 (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1)))))))");
    CHECK(run_drc(b, Rules{}).text_thickness_unchecked == 2);
}

TEST_CASE("Rules read the text properties and both bounds can fail", "[text]") {
    const auto b = text_board(R"(
        (gr_text "x" (layer B.SilkS knockout) (effects (font (size 0.9 0.6) (bold yes))))
        (gr_text "x" (layer F.Fab) (effects (font (size 0.9 0.6) (thickness 0.2) italic))))");
    const Rules r = text_rules(R"x(
        (rule props (condition "A.Width == 0.6mm && A.Height == 0.9mm && A.Bold && A.Knockout && !A.Mirrored && A.Thickness == 0.12mm")
            (constraint text_height (max 0.8mm)))
        (rule exists (condition "A.existsOnLayer('B.SilkS') && A.Auto_Thickness")
            (constraint text_thickness (max 0.1mm)))
        (rule both (layer F.Fab) (condition "A.Italic && A.Thickness == 0.2mm")
            (constraint text_height (min 1mm) (max 0.4mm))))x");
    REQUIRE(custom_rules_complete(r));
    const auto drc = run_drc(b, r);
    CHECK(count_by_type(drc).at(vt::kTextHeight) == 3);
    CHECK(count_by_type(drc).at(vt::kTextThickness) == 1);
    CHECK(custom_rules_complete(text_rules(R"x((rule a (condition "A.Height > 1mm") (constraint clearance (min 1mm))))x")));
}
