// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>

#include <cstdlib>

#include <cmath>
#include <memory>
#include <sstream>

#include "fixtures.hpp"
#include "text.hpp"
#include "hd/cli.hpp"
#include "hd/dru.hpp"
#include "hd/project.hpp"
#include "hd/report.hpp"
#include "hd/sexpr.hpp"
#include "text_strokes.hpp"
#include "text_vars.hpp"

using namespace hd;

namespace {
constexpr const char* outline = " (gr_rect (start -20 -20) (end 100 100) (fill no) (layer Edge.Cuts))";
Board text_board(const std::string& body) {
    return read_board(R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user "F.Silkscreen") (7 B.SilkS user)
                (1 F.Mask user) (3 B.Mask user) (35 F.Fab user) (33 B.Fab user) (9 B.Paste user) (39 User.1 user)))" + body + outline + ")", nullptr, 0, reads::kAll | reads::kDrawings);
}

Rules text_rules(const std::string& s) {
    Rules r;
    r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)" + s, {{"F.Cu"}, {"B.Cu"}}, nullptr, {}, {{"F.SilkS", "F.Silkscreen"}}));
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
        (gr_text "default" (at 10 0) (layer F.SilkS) (effects (font)))
        (gr_text_box "hidden" (layer B.SilkS) (effects (hide yes))))");
    REQUIRE(b.texts.size() == 6);
    CHECK(b.texts[5].hidden);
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
    CHECK(b.items_not_checked == 0);
    CHECK(b.unread_copper == 0);
    CHECK(b.copper_texts == 2);
    auto result = run_drc(b, Rules{});
    REQUIRE(result.violations.size() == 6);
    CHECK(count_by_type(result).at(vt::kSilkOverlap) == 1);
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
          (property "Named" "x" (at 5 0) (layer B.Mask) (effects (font (size 1 1))))))");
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

TEST_CASE("Text variables use the project and title block before the environment", "[text][variables]") {
    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(R"({"text_variables":{"P":"${COMPANY}","KEY":"P","BAD":"${BAD}","EMPTY":"","N":5},
                                 "text_vars":{"Wrong":"value"}})"), r, notes);
    CHECK(run_drc(text_board(R"((gr_text "${LAYER}" (layer F.Cu)))"), r).violations.empty());
    r.text_variables["F.Fab"] = "label";
    CHECK(run_drc(text_board(R"((gr_text "${${LAYER}}" (layer F.Fab)))"), r).violations.empty());
    const auto b = text_board(R"(
        (title_block (title "${P}") (company "Acme") (date "2026") (rev "2") (comment 9 "ok"))
        (gr_text "${TITLE} ${ISSUE_DATE} ${REVISION} ${COMMENT1} ${COMMENT9} ${${KEY}} ${EMPTY}" (layer F.Fab))
        (gr_text "${CURRENT_DATE} ${CURRENT_TIME_HH_MM_SS} ${CURRENT_TIME_LOCALE} ${VCSSHORTHASH} ${VCSHASH}" (layer F.Fab))
        (gr_text "${FILENAME} ${FILEPATH} ${PROJECTNAME} ${LAYER} ${VARIANT} ${VARIANT_DESC}" (layer F.Fab))
        (gr_text "${KIPRJMOD} ${KICAD10_FOOTPRINT_DIR} ${KICAD_SYMBOL_DIR} ${KISYS3DMOD} ${PATH}" (layer F.Fab))
        (gr_text "${KICAD10_TEMPLATE_DIR} ${KICAD_USER_TEMPLATE_DIR} ${KICAD10_DESIGN_BLOCK_DIR}" (layer F.Fab))
        (gr_text "${OLD_KISYS3DMOD_DIR} ${KIPRJMOD.} ${KICAD9_SYMBOL_DIR.}" (layer F.Fab))
        (gr_text "${KIPRJMOD.} ${HD_UNKNOWN_PATH}" (layer F.Fab))
        (gr_text "${BAD} ${N}" (layer F.Fab))
        (gr_text "${Wrong}" (layer F.Fab))
        (gr_text "${} ${ERC_ERROR skip}" (layer F.Fab))
        (gr_text "${BAD" (layer F.Fab))
        (gr_text "${KICAD999_NO_SUCH_DIR}" (layer F.Fab)))");
    auto result = run_drc(b, r);
    // The drawing sheet expands its title with the project and sheet resolvers.
    REQUIRE(result.violations.size() == 6);
    CHECK(result.violations.back().items.empty());
    for (const auto& v : result.violations) {
        CHECK(v.type == vt::kUnresolved);
        CHECK(v.severity == "error");
    }
    CHECK(result.text_variables_unchecked == 0);
}

TEST_CASE("Saved board properties supply missing variables while KiCad loads rules", "[text][variables]") {
    const auto b = text_board(R"(
        (property "SAVED" "Graphic")
        (property "SAVED" "Track")
        (property "saved" "lower")
        (property "EMPTY" "")
        (property "TITLE" "cached title")
        (title_block (title "${TITLE}") (company "${SAVED}"))
        (gr_text "${SAVED} ${saved} ${EMPTY} ${TITLE} ${COMPANY}" (layer F.Fab))
        (footprint "Lib:R" (layer F.Cu)
            (property "Reference" "U1" (layer F.Fab))
            (property "SAVED" "local" (layer F.Fab))))");
    Rules r;
    CHECK(b.cached_properties.size() == 4);
    CHECK(expand_rule_variables("${SAVED}/${saved}/${EMPTY}/${UNKNOWN}/${U1:SAVED}", b, r) ==
          "Graphic/lower//${UNKNOWN}/local");
    // The title block first expands with project values alone. A rule
    // expands once, so the result for COMPANY still contains a variable.
    CHECK(expand_rule_variables("${TITLE}/${COMPANY}", b, r) == "cached title/${SAVED}");
    const auto result = run_drc(b, r);
    // One text item and two drawing sheet fields still lack values.
    REQUIRE(result.violations.size() == 3);
    for (const auto& v : result.violations) CHECK(v.type == vt::kUnresolved);
    CHECK(result.violations[0].items.size() == 1);
    CHECK(result.violations[1].items.empty());
    CHECK(result.violations[2].items.empty());
    r.text_variables = {{"SAVED", ""}, {"saved", "live"}, {"TITLE", "new title"}, {"EMPTY", ""}};
    CHECK(expand_rule_variables("${SAVED}/${saved}/${TITLE}/${COMPANY}", b, r) == "/live/new title/");
    CHECK(run_drc(b, r).violations.empty());
    CHECK_THROWS_AS(text_board("(property key)"), ParseError);
    CHECK_THROWS_AS(text_board("(property key (value x))"), ParseError);
    CHECK_THROWS_AS(text_board("(property key x y)"), ParseError);
}

TEST_CASE("Markers include every occurrence and suppress the variable test on their item", "[text][variables]") {
    const auto b = text_board(R"(
        (gr_text "${HD_UNKNOWN} ${DRC_ERROR one }${DRC_ERROR one }${DRC_WARNING} ${DRC_WARNINGnext}"
            (at 5 6) (layer F.Fab) (uuid a))
        (gr_text "\\${DRC_WARNING escaped}" (layer F.Fab) (uuid b))
        (gr_text "{dollar}{HD_UNKNOWN}" (layer F.Fab))
        (gr_text "${DRC_ERROR unfinished" (layer F.Fab))
        (gr_text "${DRC_ERROR}" (layer F.Fab)))");
    Rules r;
    r.severities = {{"generic_error", "ignore"}, {"generic_warning", "error"}, {"unresolved_variable", "warning"}};
    const auto result = run_drc(b, r);
    REQUIRE(result.violations.size() == 7);
    const auto& v = result.violations.front();
    CHECK(v.type == vt::kGenericError);
    CHECK(v.severity == "error");
    CHECK(v.message == "one ");
    CHECK(v.items.at(0).index == 0);
    CHECK(v.pos.x == 5000000);
    CHECK(v.pos.y == 6000000);
    CHECK(result.violations[1].message == "one ");
    CHECK(result.violations[2].message == "Error");
    CHECK(result.violations[3].message == "Warning");
    CHECK(result.violations[4].message == "next");
    CHECK(result.violations[4].severity == "warning");
    CHECK(result.violations[5].items.at(0).index == 1);
    CHECK(result.violations[5].severity == "warning");
    std::ostringstream out;
    write_json(out, b, r, result, "test");
    CHECK(out.str().find("\"message\": \"one \"") != std::string::npos);
    CHECK(out.str().find("unresolved text variable") != std::string::npos);
    r.severities["unresolved_variable"] = "ignore";
    CHECK(run_drc(b, r).violations.empty());
}

TEST_CASE("Hidden footprint fields supply values and get a variable check", "[text][variables]") {
    const auto b = text_board(R"x(
        (net 1 "/net")
        (footprint "lib:part" (layer F.Cu) (uuid 11111111-1111-4111-8111-111111111111) (at 10 10)
            (fp_text reference "R1" (layer F.Fab) (hide yes))
            (fp_text value "47R" (layer F.Fab) (hide yes))
            (property "Part" "${VALUE}" (layer F.Fab) (hide yes))
            (property "Secret" "${DRC_WARNING test}" (layer B.SilkS) (hide yes) (uuid h))
            (property "Cycle" "${Cycle}" (layer F.Fab) (hide yes))
            (fp_text user "${REFERENCE} ${Part} ${Description} ${Datasheet} ${FOOTPRINT_NAME} ${FOOTPRINT_LIBRARY}" (layer F.Fab))
            (fp_text user "${NET_NAME(1)} ${SHORT_NET_NAME(1)} ${PIN_NAME(1)} ${NET_CLASS(1)}" (layer F.Fab))
            (fp_text_box "${NET_NAME(2)}" (layer F.Fab))
            (pad "1" smd rect (at 1 1) (size 1 1) (layers "F.Cu") (net 1 "/net") (pinfunction "in")))
        (gr_text "${r1:Part} ${R1:Unknown} ${U1:VALUE} ${11111111-1111-4111-8111-111111111111:VALUE}" (layer F.Fab))
        (gr_text "${11111111-1111-4111-8111-111111111111:Unknown}" (layer F.Fab)))x");
    const auto result = run_drc(b, Rules{});
    REQUIRE(result.violations.size() == 4);
    CHECK(result.violations.front().message == "test");
    CHECK(count_by_type(result).at(vt::kUnresolved) == 3);
    CHECK(result.text_variables_unchecked == 0);
}

TEST_CASE("Dimension formats, table cells and drawing sheet text use distinct sources", "[text][variables]") {
    const auto b = text_board(R"(
        (title_block (title "${DRC_ERROR sheet}") (rev "${HD_UNKNOWN}") (comment 5 "${HD_UNKNOWN}")
            (comment 1 "${PAPER} ${KICAD_VERSION} ${SHEETNAME} ${SHEETPATH} ${#} ${##}"))
        (dimension (type aligned) (layer F.Fab) (gr_text "${STALE}" (uuid old)))
        (dimension (type leader) (layer F.Fab) (format (prefix "${LAYER}") (override_value "${DRC_WARNING note}") (suffix " mm")))
        (table (layer F.Fab) (cells (table_cell "${ROW} ${COL} ${ADDR}") (table_cell "${Missing}"))))");
    const auto result = run_drc(b, Rules{});
    REQUIRE(result.violations.size() == 4);
    CHECK(result.violations[0].message == "sheet (in drawing sheet)");
    CHECK(result.violations[0].items.empty());
    CHECK(result.violations[1].message == "note");
    CHECK(result.violations[2].items.at(0).index == 3);
    CHECK(result.violations[3].items.empty());
    std::ostringstream report;
    write_json(report, b, Rules{}, result, "sheet");
    CHECK(report.str().find("unresolved text variable in drawing sheet") != std::string::npos);
}

TEST_CASE("Only an available custom sheet replaces the default drawing sheet", "[text][variables]") {
    test::write_tmp("existing.kicad_wks", "(kicad_wks)");
    std::filesystem::create_directories(test::tmp_dir() / "layouts");
    const auto real = test::write_tmp("layouts/sheet.kicad_wks", "(kicad_wks)");
    REQUIRE(std::filesystem::is_regular_file(real));
    const auto check_sheet = [](const std::string& file, bool custom, const std::string& vars = "{}") {
        CAPTURE(file, vars);
        const auto path = test::write_tmp("sheet.kicad_pro",
            R"({"pcbnew":{"page_layout_descr_file":")" + file + R"("},"text_variables":)" + vars + "}");
        Rules rules;
        std::vector<std::string> notes;
        load_project(path, rules, notes);
        CHECK(rules.custom_drawing_sheet == custom);
        const auto result = run_drc(text_board(R"((title_block (title "${DRC_ERROR title}")))"), rules);
        CHECK(result.text_variables_unchecked == (custom ? 1 : 0));
        CHECK(result.violations.size() == (custom ? 0 : 1));
    };
    check_sheet("existing.kicad_wks", true);
    check_sheet("${KIPRJMOD}/existing.kicad_wks", true);
    check_sheet("kicad-embed://example.kicad_wks", true);
    check_sheet("${KICAD10_TEMPLATE_DIR}/unknown.kicad_wks", true);
    check_sheet("hd_missing_sheet.kicad_wks", false);
    check_sheet("${KIPRJMOD}/hd_missing_sheet.kicad_wks", false);
    check_sheet("${HD_NO_SUCH_DIR}/layout.kicad_wks", false);

    check_sheet("${MY_SHEET_DIR}/sheet.kicad_wks", true,
                R"({"MY_SHEET_DIR":")" + real.parent_path().generic_string() + R"("})");
    check_sheet("${DIR}/${FILE}", true, R"({"DIR":"${KIPRJMOD}/layouts","FILE":"${PROJECTNAME}.kicad_wks"})");
    check_sheet("${DIR}/${FILE}", false, R"({"DIR":"${KIPRJMOD}/layouts","FILE":"missing.kicad_wks"})");
    check_sheet("$(DIR)/sheet.kicad_wks", true, R"({"DIR":"$(KIPRJMOD)/layouts"})");
    check_sheet("${${KEY}}/sheet.kicad_wks", true, R"({"KEY":"DIR","DIR":"${KIPRJMOD}/layouts"})");
    check_sheet("${KIPRJMOD}/layouts/sheet.kicad_wks", false, R"({"KIPRJMOD":"hd_missing_directory"})");
    check_sheet("${KIPRJMOD}/layouts/${PROJECTNAME}.kicad_wks", true, R"({"PROJECTNAME":"other"})");
    // A leading variable expanding to a relative path gets only the working
    // directory lookup. A variable later in the path also gets the project lookup.
    check_sheet("${DIR}/sheet.kicad_wks", false, R"({"DIR":"layouts"})");
    check_sheet("layouts/${FILE}", true, R"({"FILE":"sheet.kicad_wks"})");
    check_sheet("layouts/${NAME}", true, R"({"NAME":"$FILE","FILE":"sheet.kicad_wks"})");
    check_sheet("/layouts/sheet.kicad_wks", true);
    check_sheet("sheet.kicad_wks", true, R"({"KICAD10_3DMODEL_DIR":"${KIPRJMOD}/layouts"})");
    check_sheet("missing.kicad_wks", false, R"({"KICAD10_3DMODEL_DIR":"${KIPRJMOD}/layouts"})");
    check_sheet("${DIR}/sheet.kicad_wks", true,
                R"({"DIR":")" + std::filesystem::relative(real.parent_path()).generic_string() + R"("})");
    check_sheet("${DIR}/sheet.kicad_wks", true, R"({"DIR":"${CURRENT_DATE}"})");
    check_sheet("${DIR}/sheet.kicad_wks", true, R"({"DIR":"${OTHER}","OTHER":"${DIR}"})");
    check_sheet("${DIR}/sheet.kicad_wks", true, R"({"DIR":"${DIR}${DIR}"})");
    check_sheet("${DIR}/sheet.kicad_wks", true, R"({"DIR":"kicad-embed://project"})");
    check_sheet(":alias/sheet.kicad_wks", true);
    check_sheet("${BROKEN", true);
    check_sheet("invalid$", true);

    // Use a process-local variable so the environment and project can point
    // at different directories without depending on the user's KiCad setup.
    const auto dir = real.parent_path().generic_string();
#ifdef _WIN32
    REQUIRE(_putenv_s("HD_TEST_SHEET_DIR", dir.c_str()) == 0);
#else
    REQUIRE(setenv("HD_TEST_SHEET_DIR", dir.c_str(), 1) == 0);
#endif
    check_sheet("${HD_TEST_SHEET_DIR}/sheet.kicad_wks", true);
    check_sheet("${HD_TEST_SHEET_DIR}/missing.kicad_wks", false);
    check_sheet("${HD_TEST_SHEET_DIR}/sheet.kicad_wks", false, R"({"HD_TEST_SHEET_DIR":"missing"})");
    check_sheet("${DIR}/sheet.kicad_wks", true, R"({"DIR":"${HD_TEST_SHEET_DIR}"})");
#ifdef _WIN32
    CHECK(_putenv_s("HD_TEST_SHEET_DIR", "") == 0);
#else
    CHECK(unsetenv("HD_TEST_SHEET_DIR") == 0);
#endif
}

TEST_CASE("Text variable expansion has a work limit and reports unsupported inputs", "[text][variables]") {
    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(R"({"pcbnew":{"page_layout_descr_file":"sheet.kicad_wks"}})"), r, notes);
    r.text_variables["HUGE"] = std::string(1048577, 'a');
    const auto b = text_board(R"(
        (gr_text "${HUGE}" (layer F.Fab))
        (gr_text "${${FILENAME}}" (layer F.Fab))
        (footprint "Lib:X" (layer F.Cu) (property "Reference" "U2" (layer F.Fab)))
        (gr_text "${U2:U2:U2:U2:U2:U2:U2:U2:VALUE}" (layer F.Fab))
        (gr_text "${NAME@{1+2}}" (layer F.Fab))
        (gr_text "@{${HD_MISSING}+1}" (layer F.Fab)))");
    const auto result = run_drc(b, r);
    CHECK(result.text_variables_unchecked == 5);
    const auto in = test::write_tmp("variables.kicad_pcb", std::string("(kicad_pcb") + outline + " (gr_text \"${X@{1}}\" (layer F.Fab)))");
    std::ostringstream out, err;
    CHECK(run_cli({"--input", in.string(), "--no-project", "--report", "-"}, out, err) == kExitIncomplete);
    CHECK(out.str().find("text variables not fully checked") != std::string::npos);
}

TEST_CASE("Escaped markers stay opaque across passes and inside nested variables", "[text][variables]") {
    Rules r;
    r.text_variables = {{"KEY", "RESOLVED"}, {"WRAP", "\\${${KEY}}"}, {"ATWRAP", "\\@{${KEY}}"}};
    const auto b = text_board(R"(
        (gr_text "\\${${KEY}}" (layer F.Fab))
        (gr_text "\\${${KEY}} ${KEY}" (layer F.Fab))
        (gr_text "\\@{${KEY}}" (layer F.Fab))
        (gr_text "${WRAP}" (layer F.Fab))
        (gr_text "${ATWRAP}" (layer F.Fab))
        (gr_text "\\${PATH}" (layer F.Fab))
        (gr_text "${\\${KEY}}" (layer F.Fab))
        (gr_text "${X${WRAP}}" (layer F.Fab))
        (gr_text "${X${ATWRAP}}" (layer F.Fab)))");
    const auto result = run_drc(b, r);
    // The first five items stay unresolved; \${PATH} resolves via env; the last three hit ':' in markers.
    REQUIRE(result.violations.size() == 5);
    for (std::size_t i = 0; i < 5; ++i) {
        CHECK(result.violations[i].type == vt::kUnresolved);
        CHECK(result.violations[i].items.at(0).index == static_cast<int>(i));
    }
}

TEST_CASE("Malformed pad function without closing parenthesis does not underflow", "[text][variables]") {
    const auto b = text_board(R"x(
        (net 1 "SIG1")
        (footprint "Lib:A" (layer F.Cu) (at 10 10)
            (property "Reference" "U1" (layer F.Fab))
            (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "SIG1"))
            (fp_text user "${NET_NAME(1}" (layer F.Fab))
            (fp_text user "${SHORT_NET_NAME(1}" (layer F.Fab))
            (fp_text user "${PIN_NAME(}" (layer F.Fab))
            (fp_text user "${NET_CLASS(1}" (layer F.Fab))
            (fp_text user "${NET_NAME(1)}" (layer F.Fab)))
        (footprint "Lib:B" (layer F.Cu) (at 20 10)
            (property "Reference" "U2" (layer F.Fab))
            (pad "" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "SIG1"))
            (fp_text user "${NET_NAME(1}" (layer F.Fab))))x");
    const auto result = run_drc(b, Rules{});
    REQUIRE(result.violations.size() == 5);
    CHECK(count_by_type(result).at(vt::kUnresolved) == 4);
    CHECK(count_by_type(result).at(vt::kUnconnected) == 1);
}

TEST_CASE("Title block dollar escapes and drawing sheet unescape match KiCad", "[text][variables]") {
    Rules r;
    r.text_variables = {{"KEY", "RESOLVED"}};
    const auto b = text_board(R"(
        (title_block
            (title "{dollar}{UNKNOWN}")
            (company "{dollar}{KEY}")
            (rev "{dollar}{DRC_WARNING not_a_marker}")
            (comment 1 "\\${KEY}")
            (comment 2 "\\${UNKNOWN}")
            (comment 3 "\\${${KEY}}")
            (comment 4 "{dollar}{C4}")
            (comment 5 "{dollar}{C5}")))");
    const auto result = run_drc(b, r);
    // title, company, rev, comment 3, and comment 4 report unresolved_variable; comment 1, 2, 5 do not.
    REQUIRE(result.violations.size() == 5);
    for (const auto& v : result.violations) {
        CHECK(v.type == vt::kUnresolved);
        CHECK(v.items.empty());
    }
}

TEST_CASE("Cross-references use the target footprint layer and keep non-footprint UUIDs unresolved", "[text][variables]") {
    const auto b = read_board(R"x((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal "Bottom") (35 F.Fab user) (25 Edge.Cuts user))
        (net 0 "") (net 1 "SIG")
        (gr_rect (start 0 0) (end 40 40) (stroke (width 0.1) (type solid)) (fill none) (layer Edge.Cuts)
            (uuid "22222222-2222-4222-8222-222222222222"))
        (gr_rect (start 1 1) (end 5 5) (stroke (width 0.1) (type solid)) (fill none) (layer F.Fab)
            (uuid "22222222-2222-4222-8222-222222222223"))
        (segment (start 2 2) (end 4 2) (width 0.2) (layer F.Cu) (net 1) (uuid "33333333-3333-4333-8333-333333333333"))
        (via (at 4 2) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (net 1) (uuid "44444444-4444-4444-8444-444444444444"))
        (group "G" (uuid "99999999-9999-4999-8999-999999999999") (members "33333333-3333-4333-8333-333333333333"))
        (point (at 1 1) (layer F.Fab) (uuid "66666666-6666-4666-8666-666666666661"))
        (target plus (at 1 2) (layer F.Fab) (uuid "66666666-6666-4666-8666-666666666662"))
        (image (at 1 3) (layer F.Fab) (uuid "66666666-6666-4666-8666-666666666663"))
        (footprint "Lib:FP" (layer B.Cu) (at 20 20) (uuid "11111111-1111-4111-8111-111111111111")
            (point (at 1 1) (layer F.Fab) (uuid 66666666-6666-4666-8666-666666666664))
            (property "Reference" "U1" (layer F.Fab) (uuid "11111111-1111-4111-8111-111111111112"))
            (property "Footprint" "Lib:FP" (layer F.Fab) (hide yes) (uuid "11111111-1111-4111-8111-111111111113"))
            (property "Hidden" "plain" (layer F.Fab) (hide yes) (uuid "11111111-1111-4111-8111-111111111114"))
            (fp_line (start 0 0) (end 1 0) (stroke (width 0.1)) (layer F.Fab) (uuid "88888888-8888-4888-8888-888888888888"))
            (pad "1" smd rect (at 0 0) (size 1 1) (layers B.Cu) (net 1 "SIG") (uuid "55555555-5555-4555-8555-555555555555"))
            (fp_text user "${${LAYER}}" (layer F.Fab))
            (fp_text user "${${U1:LAYER}}" (layer F.Fab))
            (fp_text user "${${11111111-1111-4111-8111-111111111111:LAYER}}" (layer F.Fab)))
        (gr_text "${${U1:LAYER}}" (layer F.Fab))
        (gr_text "${22222222-2222-4222-8222-222222222222:FOO}" (layer F.Fab))
        (gr_text "${22222222-2222-4222-8222-222222222223:FOO}" (layer F.Fab))
        (gr_text "${33333333-3333-4333-8333-333333333333:FOO}" (layer F.Fab))
        (gr_text "${44444444-4444-4444-8444-444444444444:FOO}" (layer F.Fab))
        (gr_text "${55555555-5555-4555-8555-555555555555:FOO}" (layer F.Fab))
        (gr_text "${88888888-8888-4888-8888-888888888888:FOO}" (layer F.Fab))
        (gr_text "${99999999-9999-4999-8999-999999999999:FOO}" (layer F.Fab))
        (gr_text "${11111111-1111-4111-8111-111111111113:FOO}" (layer F.Fab))
        (gr_text "${11111111-1111-4111-8111-111111111114:FOO}" (layer F.Fab))
        (gr_text "${66666666-6666-4666-8666-666666666661:FOO}" (layer F.Fab))
        (gr_text "${66666666-6666-4666-8666-666666666662:FOO}" (layer F.Fab))
        (gr_text "${66666666-6666-4666-8666-666666666663:FOO}" (layer F.Fab))
        (gr_text "${66666666-6666-4666-8666-666666666664:FOO}" (layer F.Fab))
        (gr_text "${aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa:FOO}" (layer F.Fab))))x");
    Rules r;
    r.text_variables = {{"Bottom", "BACK_OK"}};
    r.severities = {{"text_height", "ignore"}, {"text_thickness", "ignore"}, {"nonmirrored_text_on_back_layer", "ignore"}};
    const auto result = run_drc(b, r);
    // Unresolved: fp_text "${${LAYER}}" (F.Fab not in vars) + 13 non-footprint item UUIDs.
    // Resolved: the 3 "${${U1:LAYER}}" / "${${<fp-uuid>:LAYER}}" texts (Bottom -> BACK_OK) + unknown UUID aaaa...
    CHECK(count_by_type(result).at(vt::kUnresolved) == 14);
}

TEST_CASE("Disallow tests drawing shapes on the layer of a rule area", "[disallow][text]") {
    const auto b = text_board(R"(
        (zone (name legend) (layers F.SilkS) (keepout (pads not_allowed))
            (polygon (pts (xy 0 0) (xy 10 0) (xy 10 10) (xy 0 10))))
        (gr_text "A" (at 3 4 30) (layer F.SilkS) (uuid in) (effects (font (size 1 1) italic) (justify left top)))
        (gr_text "A" (at 20 4) (layer F.SilkS) (uuid out) (effects (font (size 1 1)) (justify right bottom)))
        (gr_text "A" (at 3 4) (layer F.Fab) (uuid other))
        (gr_rect (start 2 2) (end 5 5) (layer F.SilkS) (uuid rect))
        (gr_line (start 15 1) (end 15 4) (layer F.SilkS) (uuid outside))
        (gr_line (start 8 8) (end 12 12) (layer F.SilkS) (uuid crosses))
        (footprint "test:X" (at 5 6 90)
            (property "Reference" "X1" (at 0 0) (layer F.Fab))
            (fp_text user "Foo" (at 0 0 90) (layer F.SilkS) (uuid inside))
            (fp_text user "Bar" (at 30 0 135) (layer F.SilkS))
            (fp_line (start 0 1) (end 2 1) (layer F.SilkS))
            (fp_line (start 30 1) (end 32 1) (layer F.SilkS))))");
    CHECK(b.texts.back().angle == 135);
    CHECK(text_draw_angle(b.texts.back()) == -45);
    CHECK_FALSE(count_by_type(run_drc(b, Rules{})).count(vt::kNotAllowed));
    for (const std::string fn : {"intersectsArea", "intersectsKeepout", "enclosedByArea"}) {
        CAPTURE(fn);
        const Rules rules = text_rules("(rule legend (condition \"A." + fn + "('leg*')\") (severity warning) (constraint disallow text graphic))");
        REQUIRE(custom_rules_complete(rules));
        const auto r = run_drc(b, rules);
        CHECK(r.disallow_unchecked == 0);
        CHECK(count_by_type(r).at(vt::kNotAllowed) == (fn == "enclosedByArea" ? 4 : 5));
        for (const auto& v : r.violations) {
            if (v.type != vt::kNotAllowed) continue;
            CHECK(v.severity == "warning");
            CHECK(v.layer == kTechLayer);
            REQUIRE(v.items.size() == 1);
            CHECK(v.pos.x < 10000000);
        }
    }
}

TEST_CASE("Drawing conditions use a flipped footprint's own front courtyard", "[disallow][text]") {
    const auto b = text_board(R"(
        (footprint "test:RB" (layer B.Cu) (at 30 10)
            (property "Reference" "RB" (layer B.SilkS))
            (fp_rect (start -3 -2) (end 3 2) (stroke (width 0.05)) (layer B.CrtYd)))
        (gr_line (start 28 10) (end 32 10) (stroke (width 0.2)) (layer F.SilkS)))");
    const auto rules = text_rules(R"x((rule flipped (layer F.SilkS)
        (condition "A.intersectsFrontCourtyard('RB') && !A.intersectsBackCourtyard('RB')")
        (constraint disallow graphic)))x");
    CHECK(count_by_type(run_drc(b, rules)).at(vt::kNotAllowed) == 1);
}

TEST_CASE("A table is one item. Dimensions and cells do not receive disallow findings", "[disallow][text]") {
    const auto b = text_board(R"(
        (dimension (type aligned) (layer F.SilkS) (gr_text "L" (uuid dim)))
        (dimension (type leader) (layer F.SilkS) (gr_text "A" (uuid lead)))
        (table (layer F.Fab) (uuid tab) (cells (table_cell "A" (start 2 4) (uuid cell))))
        (barcode (layer F.Fab) (at 7 8 0) (uuid code))
        (gr_text_box "Box" (layer F.SilkS) (uuid box))
        (gr_text "X" (layer F.SilkS) (uuid text))
        (footprint "test:X" (at 12 12) (uuid fp)
            (property "Hidden" "H" (hide yes) (layer F.Fab) (uuid hidden))))");
    const auto rules = text_rules(R"x(
        (rule ban (constraint disallow text graphic))
        (rule tab (condition "A.Type == 'Table'") (severity warning) (constraint disallow text))
        (rule code (condition "A.Type == 'Barcode'") (severity warning) (constraint disallow graphic))
        (rule box (condition "A.Type == 'Text Box'") (severity ignore) (constraint disallow text)))x");
    const auto r = run_drc(b, rules);
    REQUIRE(count_by_type(r).at(vt::kNotAllowed) == 9);  // Includes the board outline.
    std::ostringstream out;
    write_json(out, b, rules, r, "test");
    for (const std::string id : {"tab", "code", "hidden", "text", "fp/Reference", "fp/Value", "fp/Datasheet", "fp/Description"})
        CHECK(out.str().find("\"uuid\": \"" + id + "\"") != std::string::npos);
    for (const std::string id : {"dim", "lead", "cell", "box"})
        CHECK(out.str().find("\"uuid\": \"" + id + "\"") == std::string::npos);
    CHECK(out.str().find("\"rule\": \"tab\"") != std::string::npos);
    CHECK(out.str().find("\"rule\": \"code\"") != std::string::npos);
}

TEST_CASE("Disallow distinguishes mask openings, footprint groups and field sizes", "[disallow][text]") {
    const auto b = text_board(R"(
        (gr_line (start 1 1) (end 2 1) (layers F.Cu F.Mask) (uuid 01))
        (gr_line (start 1 3) (end 2 3) (layer F.Cu) (uuid 02))
        (footprint "test:X" (at 5 6 90)
            (property "Reference" "X1" (at 0 0) (layer F.Fab) (hide yes) (effects (font (size 2 1))))
            (fp_line (start 0 1) (end 2 1) (layer F.SilkS) (uuid 03))
            (group "art" (uuid 04) (members 03))))");
    const auto rules = text_rules(R"x(
        (rule mask (layer "F.Mask") (condition "A.existsOnLayer('F.Mask') && A.Layer == 'F.Cu'") (constraint disallow graphic))
        (rule art (layer "F.Silkscreen") (condition "A.memberOfGroup('art') && A.memberOfFootprint('X1')") (constraint disallow graphic))
        (rule tall (layer F.Fab) (condition "A.Height > 1.5mm") (constraint disallow text)))x");
    REQUIRE(custom_rules_complete(rules));
    const auto r = run_drc(b, rules);
    REQUIRE(count_by_type(r).at(vt::kNotAllowed) == 3);
    CHECK_FALSE(count_by_type(run_drc(b, text_rules("(rule disabled (layer Dwgs.User) (constraint disallow graphic text))"))).count(vt::kNotAllowed));
}

TEST_CASE("Disallow checks a courtyard and stops at unavailable glyph geometry", "[disallow][text]") {
    const auto b = text_board(R"(
        (footprint "test:X" (at 0 0) (property "Reference" "X1" (at 0 0) (layer F.Fab))
            (fp_rect (start 1 1) (end 6 6) (layer F.CrtYd)))
        (gr_text "ABC" (at 3 3) (layer F.SilkS))
        (gr_text "Ä" (at 3 3) (layer F.SilkS))
        (gr_text "x_{2}" (at 3 3) (layer F.SilkS))
        (gr_text_box "x" (start 2 2) (end 8 8) (layer F.SilkS)))");
    const std::string rule = R"x((rule ban (layer F.SilkS) (condition "!A.intersectsFrontCourtyard('X1')") (constraint disallow text)))x";
    const auto r = run_drc(b, text_rules(rule));
    CHECK(r.disallow_unchecked == 3);
    CHECK_FALSE(count_by_type(r).count(vt::kNotAllowed));
    CHECK(run_drc(b, text_rules(rule + "(rule later (severity ignore) (constraint disallow text))")).disallow_unchecked == 0);
    CHECK(run_drc(b, text_rules(R"x((rule b (condition "A.intersectsBackCourtyard('X1')") (constraint disallow text)))x")).disallow_unchecked == 0);
    const auto in = hd::test::write_tmp("draw.kicad_pcb", R"((kicad_pcb (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user))
        (zone (name area) (layer F.SilkS) (keepout) (polygon (pts (xy 0 0) (xy 3 0) (xy 3 3))))
        (gr_rect (start -5 -5) (end 10 10) (layer Edge.Cuts))
        (gr_text_box "Box" (layer F.SilkS))))");
    hd::test::write_tmp("draw.kicad_dru", R"x((version 1) (rule ban (condition "!A.intersectsArea('area')") (constraint disallow text)))x");
    std::ostringstream out, err;
    CHECK(run_cli({"--input", in.string(), "--no-project", "--report", "-"}, out, err) == kExitIncomplete);
    CHECK(out.str().find("disallow not fully checked for 1") != std::string::npos);
}

TEST_CASE("Rule area non-copper wildcards expand to front and back pairs", "[disallow][text]") {
    const std::string pcb = R"((kicad_pcb
        (layers (0 F.Cu signal) (2 B.Cu signal)
            (5 F.SilkS user) (7 B.SilkS user) (1 F.Mask user) (3 B.Mask user)
            (9 F.Adhes user) (11 B.Adhes user) (13 F.Paste user) (15 B.Paste user)
            (25 Edge.Cuts user) (31 F.CrtYd user) (29 B.CrtYd user) (35 F.Fab user) (33 B.Fab user))
        (zone (name wild) (layers "*.SilkS" "*.Fab" "*.Mask" "*.CrtYd" "*.Adhes" "*.Paste")
            (keepout (tracks allowed)) (polygon (pts (xy 0 0) (xy 10 0) (xy 10 10) (xy 0 10))))
        (zone (name star) (layers "*" "*.Unknown")
            (keepout (tracks allowed)) (polygon (pts (xy 20 0) (xy 30 0) (xy 30 10) (xy 20 10))))
        (zone (name single) (layer "*.SilkS")
            (keepout (tracks allowed)) (polygon (pts (xy 40 0) (xy 50 0) (xy 50 10) (xy 40 10))))
        (gr_line (start 2 2) (end 8 8) (layer F.SilkS) (uuid fs))
        (gr_line (start 2 2) (end 8 8) (layer B.SilkS) (uuid bs))
        (gr_line (start 2 2) (end 8 8) (layer F.Fab) (uuid ff))
        (gr_line (start 2 2) (end 8 8) (layer B.Fab) (uuid bf))
        (gr_line (start 2 2) (end 8 8) (layer F.Mask) (uuid fm))
        (gr_line (start 2 2) (end 8 8) (layer B.Mask) (uuid bm))
        (gr_line (start 2 2) (end 8 8) (layer F.CrtYd) (uuid fc))
        (gr_line (start 2 2) (end 8 8) (layer B.CrtYd) (uuid bc))
        (gr_line (start 2 2) (end 8 8) (layer F.Adhes) (uuid fa))
        (gr_line (start 2 2) (end 8 8) (layer B.Adhes) (uuid ba))
        (gr_line (start 2 2) (end 8 8) (layer F.Paste) (uuid fp))
        (gr_line (start 2 2) (end 8 8) (layer B.Paste) (uuid bp))
        (gr_line (start 2 2) (end 8 8) (layer F.Cu) (uuid cu))
        (gr_line (start 22 2) (end 28 8) (layer F.SilkS) (uuid in_star))
        (gr_line (start 42 2) (end 48 8) (layer F.SilkS) (uuid in_single))))";
    const Board b = read_board(pcb, nullptr, 1, reads::kAll | reads::kDrawings);
    const Rules r = text_rules(
        R"x((rule wild (condition "A.intersectsArea('wild') || A.intersectsArea('star') || A.intersectsArea('single')")
            (severity warning) (constraint disallow graphic)))x");
    const auto drc = run_drc(b, r);
    CHECK(count_by_type(drc).at(vt::kNotAllowed) == 12);
    std::ostringstream out;
    write_json(out, b, r, drc, "test");
    for (const std::string id : {"fs", "bs", "ff", "bf", "fm", "bm", "fc", "bc", "fa", "ba", "fp", "bp"})
        CHECK(out.str().find("\"uuid\": \"" + id + "\"") != std::string::npos);
    for (const std::string id : {"cu", "in_star", "in_single"})
        CHECK(out.str().find("\"uuid\": \"" + id + "\"") == std::string::npos);
}

TEST_CASE("Hidden fp_text user items participate in disallow text under both hide syntaxes", "[disallow][text]") {
    const auto b = text_board(R"(
        (footprint "test:X" (at 0 0) (uuid fp)
            (property "Reference" "X1" (at 0 0) (layer F.Fab) (uuid ref))
            (property "Value" "V" (at 0 1) (layer F.Fab) (uuid val))
            (fp_text user "Direct" (at 0 2) (layer F.SilkS) (hide yes) (uuid h_direct))
            (fp_text user "Effects" (at 0 3) (layer F.SilkS) (uuid h_effects) (effects (font (size 1 1)) (hide yes)))
            (fp_text user "Visible" (at 0 4) (layer F.SilkS) (hide no) (uuid vis))))");
    const Rules r = text_rules(R"x((rule silk (layer F.SilkS) (severity warning) (constraint disallow text)))x");
    const auto drc = run_drc(b, r);
    CHECK(count_by_type(drc).at(vt::kNotAllowed) == 3);
    std::ostringstream out;
    write_json(out, b, r, drc, "test");
    for (const std::string id : {"h_direct", "h_effects", "vis"})
        CHECK(out.str().find("\"uuid\": \"" + id + "\"") != std::string::npos);
}

TEST_CASE("Drawing rules report missing reader data only when active", "[text][disallow]") {
    const auto pcb = hd::test::Pcb().str();
    for (const std::string kind : {"text", "graphic"}) {
        CAPTURE(kind);
        const auto rule = "(constraint disallow " + kind + ")";
        Rules r = text_rules("(rule ban " + rule + ")");
        const auto extra = rule_reads(*r.custom);
        CHECK((extra & reads::kDrawings) != 0);
        const auto partial = read_board(pcb);
        CHECK(run_drc(partial, r).disallow_unchecked == 1);
        CHECK(run_drc(read_board(pcb, nullptr, 0, reads::kAll | extra), r).disallow_unchecked == 0);
        r.severities[vt::kNotAllowed] = "ignore";
        CHECK(run_drc(partial, r).disallow_unchecked == 0);
        CHECK(run_drc(partial, text_rules("(rule skip (severity ignore) " + rule + ")")).disallow_unchecked == 0);
    }
}

TEST_CASE("Keep extra UUIDs only for drawing reads or a text reference", "[text][variables]") {
    const std::string pcb = R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (35 F.Fab user))
        (footprint "Lib:X" (layer F.Cu) (at 5 5)
            (model "${MODELS}/part.step")
            (model "/parts/${XYZ}/part.step")
            (point (at 1 1) (layer F.Fab) (uuid 00000000-0000-0000-0000-0000abcdef12)))
        (image (at 0 0) (layer F.Fab) (uuid 22222222-2222-4222-8222-222222222222)))";
    CHECK(read_board(pcb + ")").other_uuids.empty());
    for (const std::string ref : {"abcdef12", "000000000000000000000000abcdef12",
                                  "00000000-0000-0000-0000-0000abcdef12"}) {
        CAPTURE(ref);
        const auto b = read_board(pcb + " (gr_text \"${" + ref + ":VALUE}\" (layer F.Fab)))");
        REQUIRE(b.other_uuids.size() == 2);
        CHECK(count_by_type(run_drc(b, Rules{})).at(vt::kUnresolved) == 1);
    }
}

TEST_CASE("Rule variables expand once before the parser checks for unresolved names", "[text][dru]") {
    auto b = text_board(R"((footprint "Lib:X" (layer F.Cu) (property "Reference" "U1" (layer F.Fab))))");
    b.file_path = "t.kicad_pcb";
    Rules r;
    r.project_name = "t";
    r.text_variables["LABEL"] = "${FILENAME}";
    CHECK(expand_rule_variables("${FILENAME} ${PROJECTNAME}", b, r) == "t.kicad_pcb t");
    CHECK(expand_rule_variables("${U1:Missing} ${U2:VALUE}", b, r) == "<Unresolved: U1:Missing> <Unknown reference: U2>");
    for (const std::string body : {R"((rule "${LABEL}" (constraint track_width (min 1mm))))",
                                  R"((rule test (condition "A.NetName == '${LABEL}'") (constraint track_width (min 1mm))))",
                                  R"((rule test (constraint track_width (min ${LABEL}))))"}) {
        auto text = expand_rule_variables("(version 1)" + body, b, r);
        REQUIRE(text);
        CHECK_FALSE(parse_rule_file(*text, {}).errors.empty());
    }
}

TEST_CASE("Legacy text and a self-referencing revision can get a drawing UUID from the project", "[text][variables]") {
    const std::string pcb = R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (35 F.Fab user))
        (gr_line (start 5 10) (end 15 10) (stroke (width 0.2) (type default))
            (layer F.Fab) (uuid 22222222-2222-4222-8222-222222222222)))";
    for (const std::string code : {"%V", "%R", "${REVISION}"}) {
        CAPTURE(code);
        const bool revision = code == "${REVISION}";
        const auto block = revision ? R"((title_block (rev "${REVISION}")))" : "";
        const auto b = read_board(pcb + block + " (gr_text \"" + code + "\" (layer F.Fab)))", nullptr, 1, reads::kAll);
        Rules r;
        r.text_variables[revision ? "REVISION" : code == "%V" ? "VALUE" : "REFERENCE"] =
            "${22222222-2222-4222-8222-222222222222:VALUE}";
        const auto result = run_drc(b, r);
        // The revision is also printed on the default drawing sheet.
        CHECK(count_by_type(result).at(vt::kUnresolved) == (revision ? 2 : 1));
    }
}

TEST_CASE("KiCad stroke positions use the stored pen and truncate after rotation", "[text][copper]") {
    // KiCad 10.0.9 pcb export svg --layers F.Cu, text_copper:
    // M10.0000 10.9611 L10.0000 8.8611, in mm. I is one vertical stroke.
    const auto b = text_board(R"(
        (gr_text "I" (at 10 10) (layer F.Cu) (effects (font (size 2.1 2.1) (thickness 0.2))))
        (gr_text "I" (at 10 10 90) (layer B.Cu) (effects (font (size 2.1 2.1) (thickness 0.2)) (justify mirror)))
        (gr_text "I" (at 10 10) (layer F.Cu) (effects (font (size 2.1 2.1) (bold yes)) (justify left top)))
        (gr_text "I" (at 10 10) (layer B.Cu) (effects (font (size 2.1 2.1) (italic yes)) (justify right bottom mirror))))");
    REQUIRE(b.copper_texts == 4);
    for (const auto& t : b.texts) REQUIRE(t.strokes.size() == 1);
    const auto& a = b.texts[0].strokes[0];
    CHECK(a.a.x == 10000000);
    CHECK(a.a.y == 10961100);
    CHECK(a.b.x == 10000000);
    CHECK(a.b.y == 8861100);
    CHECK(a.radius == 100000);
    const auto& r = b.texts[1].strokes[0];
    CHECK(r.a.x == a.a.y);
    CHECK(r.b.x == a.b.y);
    CHECK(r.b.y == 10000000);
    const auto& bold = b.texts[2].strokes[0];
    CHECK(bold.a.x == 10500000);
    CHECK(bold.a.y == 12200000);
    CHECK(bold.radius == 210000);
    const auto& italic = b.texts[3].strokes[0];
    CHECK(italic.a.x == 10512500);
    CHECK(italic.b.x == 10250000);
    CHECK(italic.b.y == 7643000);
}

TEST_CASE("Stroke text uses separate lines, scaled scripts and overbars", "[text][copper]") {
    const auto b = text_board(R"(
        (gr_text "~{I}\nI" (at 10 10) (effects (font (size 2.1 2.1) (line_spacing 1.2)) (justify top)))
        (gr_text "I_{2} I^{2} Ω漢" (at 20 20 32) (effects (font (size 0.9 1))))
        (gr_text "?" (at 2 3))
        (gr_text "\xF0\x9F\x92\xA1" (at 2 3))
        (gr_text "" (at 2 3))
        (gr_text "  " (at 2 3)))");
    REQUIRE(b.copper_texts == 4);
    const auto& s = b.texts[0].strokes;
    REQUIRE(s.size() == 3);
    CHECK(s[1].a.x == 9710000);
    CHECK(s[1].b.x == 10290000);
    CHECK(s[1].b.y == 9517000);
    CHECK(s[2].a.y - s[0].a.y == std::trunc(2100000 * 1.68 * 0.9583 * 1.2));
    CHECK(b.texts[1].strokes.size() > 25);
    REQUIRE(b.texts[2].strokes.size() == b.texts[3].strokes.size());
    CHECK(b.texts[2].strokes[0].a.x == b.texts[3].strokes[0].a.x);
    CHECK(b.texts[4].strokes.empty());
    CHECK(b.texts[5].strokes.empty());
}

TEST_CASE("Footprint text uses an absolute angle and a relative anchor", "[text][copper]") {
    const auto b = text_board(R"(
        (footprint "L:T" (layer F.Cu) (at 10 10 90)
            (property "Value" "I" (at 0 2 180) (layer F.Cu))
            (fp_text user "I" (at 0 2 180 unlocked) (layer F.Cu))
            (fp_text user "I" (at 0 2 -90) (layer F.Cu))
            (fp_text user "I" (at 0 2 120) (layer F.Cu))
            (fp_text user "I" (at 0 2 180) (unlocked yes) (layer F.Cu))))");
    REQUIRE(b.copper_texts == 5);
    const auto& a = b.texts[0].strokes[0];
    CHECK(a.a.x == 11999999);  // 1.27 mm default width, rounded advance, truncated endpoint
    CHECK(a.a.y > a.b.y);
    CHECK(b.texts[1].strokes[0].a.y < b.texts[1].strokes[0].b.y);
    CHECK(b.texts[2].strokes[0].a.x > b.texts[2].strokes[0].b.x);
    CHECK(b.texts[3].strokes[0].a.x < b.texts[3].strokes[0].b.x);
    CHECK(b.texts[4].strokes[0].a.y == b.texts[1].strokes[0].a.y);
}

TEST_CASE("Text box margins move the anchor and the stroke adds four sides", "[text][copper]") {
    const auto b = text_board(R"(
        (gr_text_box "I" (start 10 10) (end 2 4) (angle 0) (layer F.Cu) (border no)
            (stroke (width 0.2) (type solid)) (margins 1 2 3 4)
            (effects (font (size 2.1 2.1)) (justify left top)))
        (footprint "L:T" (at 5 0) (fp_text_box "I" (start 2 4) (end 10 10) (layer B.Cu)
            (margins 1 2 3 4) (effects (font (size 2.1 2.1)) (justify left bottom mirror))))
        (gr_text_box "I" (start 0 0) (end 4 2) (effects (font (size 1 1)))))");
    REQUIRE(b.copper_texts == 3);
    REQUIRE(b.texts[0].strokes.size() == 5);
    CHECK(b.texts[0].strokes[0].radius == 100000);
    CHECK(b.texts[0].strokes[4].a.x == 3400000);
    CHECK(b.texts[0].strokes[4].a.y == 8100000);
    REQUIRE(b.texts[1].strokes.size() == 1);
    CHECK(b.texts[1].strokes[0].a.x == 11500000);
    CHECK(b.texts[2].strokes[0].a.x == 2000000);
}

TEST_CASE("Unsupported text leaves no partial strokes and the item remains unchecked", "[text][copper]") {
    const auto b = text_board(R"(
        (gr_text "I" (layer F.Cu knockout))
        (gr_text "I" (layer F.Cu) (effects (font (face "Arial"))))
        (gr_text "${REF}" (layer F.Cu))
        (gr_text "I\tI")
        (gr_text "I\n~{I")
        (gr_text "I_{X^{2}}")
        (gr_text "I" (effects (font (size 1 1) (line_spacing 1e308))))
        (gr_text_box "I" (pts (xy 0 0)))
        (gr_text_box "I" (start 0 0) (end 4 2) (angle 30))
        (gr_text (at 0 0)))");
    REQUIRE(b.texts.size() == 10);
    CHECK(b.copper_texts == 0);
    CHECK(b.items_not_checked == b.texts.size());
    CHECK(b.unread_copper == b.texts.size());
    for (const auto& t : b.texts) CHECK(t.strokes.empty());
    CHECK(read_board(R"((kicad_pcb (version 20200101) (gr_text "~I~" (layer F.Cu))))").items_not_checked == 1);
}

TEST_CASE("A copper text is one source item for contacts, disallow and area rules", "[text][copper]") {
    const auto b = text_board(R"(
        (gr_text "II" (at 10 10) (layer F.Cu) (uuid a) (effects (font (size 2.1 2.1) (bold yes))))
        (gr_text "II" (at 10 10) (layer F.Cu) (uuid b) (effects (font (size 2.1 2.1))))
        (gr_text "II" (at 20 20) (layer F.Cu) (uuid c) (effects (font (size 2.1 2.1) (bold yes))))
        (segment (start 8 10) (end 12 10) (width 0.2) (layer F.Cu) (net A) (uuid f))
        (zone (net 0) (layer F.Cu) (name "labels") (keepout (tracks allowed))
            (polygon (pts (xy 9 9) (xy 11 9) (xy 11 11) (xy 9 11)))))");
    const auto r = text_rules(R"x(
        (rule limit (layer F.Cu) (condition "A.intersectsArea('labels')") (constraint text_height (min 3mm)))
        (rule ban (layer F.Cu) (condition "A.Bold && A.intersectsArea('labels')") (constraint disallow text)))x");
    REQUIRE(custom_rules_complete(r));
    const auto result = run_drc(b, r);
    const auto counts = count_by_type(result);
    REQUIRE(result.violations.size() == 6);
    CHECK(counts.at(vt::kTrackDangling) == 1);
    CHECK(counts.at(vt::kNotAllowed) == 1);
    CHECK(counts.at(vt::kTextHeight) == 2);
    CHECK(counts.at(vt::kShorting) == 2);
}

TEST_CASE("A text box wraps whole words and turns with its footprint", "[text][copper]") {
    const auto b = text_board(R"(
        (gr_text_box "I I\nI" (start 0 0) (end 3 10) (margins 0.5 0.5 0.5 0.5)
            (effects (font (size 2.1 2.1)) (justify left top)))
        (footprint "L:T" (at 10 10 90) (fp_text_box "I I" (start 0 0) (end 9 4) (layer F.Cu)
            (margins 0 0 0 0) (effects (font (size 2.1 2.1)) (justify left top))))
        (gr_text_box "I ~{X Y}" (start 0 0) (end 4 2))
        (gr_text_box "I   I" (start 82.5 21) (end 85.5 41) (stroke (width 0.2))
            (margins 0.4 0.4 0.4 0.4) (effects (font (size 2.1 2.1) (thickness 0.2)))))");
    REQUIRE(b.copper_texts == 3);
    REQUIRE(b.texts[0].strokes.size() == 3);
    CHECK(b.texts[0].strokes[1].a.x == b.texts[0].strokes[0].a.x);
    CHECK(b.texts[0].strokes[2].a.y > b.texts[0].strokes[1].a.y);
    REQUIRE(b.texts[1].strokes.size() == 2);
    CHECK(b.texts[1].strokes[0].a.y == 9500000);
    CHECK(b.texts[1].strokes[1].a.y == 6900000);
    const auto& narrow = b.texts[3].strokes;
    REQUIRE(narrow.size() == 6);
    // KiCad 10.0.9 SVG, in mm. Each extra space starts a blank line.
    CHECK(std::round(narrow[4].a.y / 100) == 268898);
    CHECK(std::round(narrow[5].a.y / 100) == 370324);
    CHECK(b.items_not_checked == 1);
}

TEST_CASE("A disabled layer retains a turned text box for edge clearance", "[text][copper][disabled]") {
    for (int angle : {45, 135, 225, 315, -45}) {
        CAPTURE(angle);
        const auto b = text_board("(footprint T (layer F.Cu) (at 10 10 " + std::to_string(angle) + R"()
            (fp_text_box "I" (start -2 -1) (end 2 1) (layer In9.Cu)
                (effects (font (size 1 1))) (stroke (width 0.1)))
            (fp_text_box "I" (pts (xy -2 -1) (xy 2 -1) (xy 2 1) (xy -2 1)) (layer In9.Cu)
                (effects (font (size 1 1))) (stroke (width 0.1)))
            (fp_text_box "I I" (start -2 -1) (end 2 1) (layer In9.Cu)
                (margins 0 0 0 0) (effects (font (size 1 1)) (justify left top)))))");
        REQUIRE(b.unread_copper == 0);
        REQUIRE(b.texts.size() == 3);
        const auto& strokes = b.texts[0].strokes;
        REQUIRE(strokes.size() == 5);
        REQUIRE(b.texts[1].strokes.size() == strokes.size());
        for (std::size_t j = 0; j < strokes.size(); ++j) {
            CHECK(strokes[j].a.x == b.texts[1].strokes[j].a.x);
            CHECK(strokes[j].a.y == b.texts[1].strokes[j].a.y);
        }
        CHECK(strokes[0].radius == 50000);
        CHECK(strokes[3].b.x == strokes[0].a.x);
        CHECK(strokes[3].b.y == strokes[0].a.y);
        CHECK(b.texts[2].strokes.size() == 2);
    }
    const auto bad = text_board(R"(
        (gr_text_box "I" (pts (xy 0 0) (xy 1 0) (xy 1 1)) (angle 45) (layer In9.Cu))
        (footprint T (at 10 10 45) (fp_text_box "I" (start 1 1) (end 5 3) (layer F.Cu))))");
    CHECK(bad.unread_copper == 2);
}

TEST_CASE("Render each Unicode scalar in the KiCad font at two sizes", "[text][copper]") {
    // The table ends at U+FFEE. Surrogates cannot appear in UTF-8.
    for (double size : {800000.0, 2100000.0}) {
        Text t;
        t.width = t.height = size;
        t.thickness = 100000;
        std::size_t strokes = 0;
        for (unsigned c = 32; c <= 0xffee; ++c) {
            if (c >= 0xd800 && c < 0xe000) continue;
            std::string value;
            if (c < 128) value += static_cast<char>(c);
            else {
                if (c >= 2048) value += static_cast<char>(0xe0 | (c >> 12));
                value += static_cast<char>((c >= 2048 ? 0x80 : 0xc0) | ((c >> 6) & 63));
                value += static_cast<char>(0x80 | (c & 63));
            }
            if (!stroke_text(t, value, {}).empty()) FAIL("glyph " << c);
            strokes += t.strokes.size();
        }
        CHECK(strokes == 472506);
    }
}

TEST_CASE("Empty overbar emits no stroke and does not collide with copper", "[text][copper]") {
    const auto b = text_board(R"(
        (gr_text "~{}" (at 10 10) (layer F.Cu) (uuid empty-bar) (effects (font (size 2.1 2.1) (thickness 0.2))))
        (gr_text "I~{}I" (at 20 10) (layer F.Cu) (uuid inline-bar) (effects (font (size 2.1 2.1) (thickness 0.2))))
        (gr_text "~{ }" (at 30 10) (layer F.Cu) (uuid space-bar) (effects (font (size 2.1 2.1) (thickness 0.2))))
        (segment (start 10 6) (end 10 12) (width 0.2) (layer F.Cu) (net A) (uuid track-a)))");
    REQUIRE(b.texts.size() == 3);
    CHECK(b.texts[0].strokes.empty());
    CHECK(b.texts[1].strokes.size() == 2);
    REQUIRE(b.texts[2].strokes.size() == 1);
    CHECK(b.texts[2].strokes[0].a.x < b.texts[2].strokes[0].b.x);
    CHECK(b.copper_texts == 2);
    const auto result = run_drc(b, Rules{});
    REQUIRE(result.violations.size() == 1);
    CHECK(result.violations.front().type == vt::kTrackDangling);
}

TEST_CASE("Hidden fields skip copper while hidden text boxes keep copper and skip size and mirror checks", "[text][copper]") {
    const auto b = text_board(R"(
        (footprint "L:T" (layer B.Cu) (at 5 5)
            (property "Value" "I" (at 0 0) (layer B.Cu) (hide yes) (uuid hid-prop))
            (fp_text value "I" (at 0 2) (layer B.Cu) hide (uuid hid-fptext))
            (fp_text_box "I" (start -2 3) (end 2 7) (layer B.Cu) (border yes) (stroke (width 0.2) (type solid)) (uuid hid-fpbox)
                (effects (font (size 0.5 0.5) (thickness 0.05)) (hide yes)))
            (fp_text_box "I" (start 5 3) (end 9 7) (uuid hid-fpbox-default)
                (effects (font (size 0.5 0.5) (thickness 0.05)) (hide yes))))
        (gr_text_box "I" (start 16 4) (end 20 8) (layer B.Cu) (border yes) (stroke (width 0.2) (type solid)) (uuid hid-grbox)
            (effects (font (size 0.5 0.5) (thickness 0.05)) (hide yes)))
        (gr_text_box "I" (start 16 10) (end 20 12) (layer F.Fab) (uuid hid-fabbox)
            (effects (font (size 0.5 0.5) (thickness 0.05)) (hide yes)))
        (segment (start 3 5) (end 7 5) (width 0.2) (layer B.Cu) (net A) (uuid seg-prop))
        (segment (start 3 7) (end 7 7) (width 0.2) (layer B.Cu) (net A) (uuid seg-fptext))
        (segment (start 3 10) (end 7 10) (width 0.2) (layer B.Cu) (net A) (uuid seg-fpbox))
        (segment (start 16 6) (end 20 6) (width 0.2) (layer B.Cu) (net A) (uuid seg-grbox)))");
    REQUIRE(b.texts.size() == 5);
    for (const auto& t : b.texts) CHECK(t.hidden);
    // Hidden PCB_FIELD items (property / fp_text) emit no copper strokes; hidden PCB_TEXTBOX items do.
    CHECK(b.texts[0].strokes.empty());
    CHECK(b.texts[1].strokes.empty());
    CHECK_FALSE(b.texts[2].strokes.empty());
    CHECK_FALSE(b.texts[3].strokes.empty());
    CHECK_FALSE(b.texts[4].strokes.empty());
    CHECK(b.copper_texts == 3);
    // Crossing tracks short against hidden fp_text_box and gr_text_box, not hidden property/fp_text.
    Rules size_rules = text_rules(R"(
        (rule sz (constraint text_height (min 0.8mm)) (constraint text_thickness (min 0.15mm))))");
    size_rules.severities[std::string(vt::kNonmirroredBack)] = "error";
    const auto base_res = run_drc(b, size_rules);
    const auto base_counts = count_by_type(base_res);
    CHECK(base_counts.at(vt::kShorting) == 2);
    CHECK(base_counts.count(vt::kTextHeight) == 0);
    CHECK(base_counts.count(vt::kTextThickness) == 0);
    CHECK(base_counts.count(vt::kNonmirroredBack) == 0);

    const auto r = text_rules(R"(
        (rule ban-b (layer B.Cu) (constraint disallow text))
        (rule ban-f (layer F.Cu) (constraint disallow text)))");
    const auto result = run_drc(b, r);
    const auto counts = count_by_type(result);
    CHECK(counts.at(vt::kNotAllowed) == 5);
    CHECK(counts.at(vt::kShorting) == 2);
    std::ostringstream out;
    write_json(out, b, r, result, "test");
    const std::string json = out.str();
    CHECK(json.find("\"texts\": 0") != std::string::npos);
    CHECK(json.find("\"uuid\": \"hid-prop\"") != std::string::npos);
    CHECK(json.find("\"uuid\": \"hid-fptext\"") != std::string::npos);
    CHECK(json.find("\"uuid\": \"hid-fpbox\"") != std::string::npos);
    CHECK(json.find("\"uuid\": \"hid-fpbox-default\"") != std::string::npos);
    CHECK(json.find("\"uuid\": \"hid-grbox\"") != std::string::npos);
    CHECK(json.find("hid-fabbox") == std::string::npos);
}

TEST_CASE("A thick cached glyph cannot make a missing mask check pass", "[text][mask]") {
    const auto in = hd::test::write_tmp("mask-outline.kicad_pcb", R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (1 F.Mask user))
        (gr_rect (start -5 -5) (end 25 25) (layer Edge.Cuts) (width 0.05))
        (gr_text_box "I" (start 0 0) (end 4 4) (layer F.Mask)
            (effects (font (face "FreeMono") (size 1 1)))
            (render_cache "I" 0 (polygon (pts (xy 1 1) (xy 2 1) (xy 2 2) (xy 1 2)))))))");
    std::ostringstream out, err;
    CHECK(run_cli({"--input", in.string(), "--no-project", "--report", "-"}, out, err) == kExitIncomplete);
    CHECK(out.str().find("solder mask bridges not fully checked") != std::string::npos);
    CHECK(out.str().find("\"complete\": false") != std::string::npos);
}
