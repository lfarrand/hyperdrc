// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <memory>
#include <sstream>

#include "fixtures.hpp"
#include "text.hpp"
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
