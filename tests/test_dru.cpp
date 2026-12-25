// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <map>
#include <random>
#include <string>
#include <vector>

#include "hd/dru.hpp"
#include "rule_program.hpp"

using namespace hd;
using Catch::Matchers::ContainsSubstring;

namespace {

class World : public RuleWorld {
public:
    std::vector<std::string> nets = {"", "GND", "USB_DP", "USB_DN", "CLK+", "D_P_1", "D_N_1", "LONE_P"};
    std::map<int, std::vector<std::string>> classes = {{2, {"USB"}}, {3, {"USB"}}, {4, {"HS", "Fast"}}};
    std::string_view net_name(int n) const override { return nets[static_cast<std::size_t>(n)]; }
    const std::vector<std::string>& net_classes(int n) const override {
        auto it = classes.find(n);
        return it == classes.end() ? none_ : it->second;
    }
    bool net_exists(std::string_view name) const override {
        for (const auto& n : nets)
            if (!n.empty() && n == name) return true;
        return false;
    }
    int copper_layers() const override { return 4; }
    std::vector<std::string_view> layer_names(int l) const override {
        static const char* const kNames[] = {"F.Cu", "In1.Cu", "In2.Cu", "B.Cu"};
        if (l < 0 || l > 3) return {};
        if (l == 0) return {kNames[0], "top"};
        return {kNames[l]};
    }
    std::string_view footprint_reference(int fp) const override { return fp == 0 ? "U1" : "R12"; }
    std::string_view footprint_lib_id(int fp) const override { return fp == 0 ? "Package_QFP:LQFP-48" : "Resistor_SMD:R_0603"; }
    std::string_view footprint_sheet(int fp) const override { return sheets[static_cast<std::size_t>(fp)]; }
    std::string_view group_name(int g) const override { return g == 0 ? "Buck A" : g == 1 ? "" : "boost"; }
    std::string_view footprint_field(int fp, std::string_view name) const override {
        if (fp != 0) return {};
        if (name == "Voltage") return "230V";
        if (name == "Value") return "10\xC2\xB5" "F";
        if (name == "Stars") return "a*c";
        if (name == "Number") return "5";
        return {};
    }
    int group_parent(int g) const override { return g == 1 ? 0 : -1; }  // the group with no name is in 'Buck A'
    std::vector<std::string> sheets = {"/power/buck/", "", "/", "/a\\/b/c/"};
    std::map<int, std::vector<std::string>> fp_classes = {{0, {"analog", "power"}}, {1, {"one"}}};
    const std::vector<std::string>& footprint_classes(int fp) const override {
        auto it = fp_classes.find(fp);
        return it == fp_classes.end() ? none_ : it->second;
    }
    double footprint_angle(int fp) const override { return fp == 0 ? -90 : 0; }
    std::optional<bool> area(AreaFn fn, std::string_view arg, const RuleItem& item, int) const override {
        if (arg == "unknown") return std::nullopt;
        if (fn == AreaFn::IntersectsCourtyard) return arg == "U1" && item.footprint == 0;
        return arg == "zoneA" && item.id == 1;
    }

private:
    std::vector<std::string> none_;
};

RuleItem track(int net, int layer, double width = 200000) {
    RuleItem t;
    t.type = RuleItemType::Track;
    t.connected = true;
    t.net = net;
    t.layer = layer;
    t.layers = std::uint64_t{1} << layer;
    t.width = width;
    return t;
}

RuleItem via(int net, int type = 0) {
    RuleItem v;
    v.type = RuleItemType::Via;
    v.connected = true;
    v.net = net;
    v.layers = 0xF;
    v.via_type = type;
    v.diameter = 600000;
    v.hole = 300000;
    return v;
}

RuleItem pad(int net, int fp, int pad_type = 1) {
    RuleItem p;
    p.type = RuleItemType::Pad;
    p.connected = true;
    p.net = net;
    p.layers = 1;
    p.footprint = fp;
    p.pad_type = pad_type;
    p.pad_shape = 4;
    p.pad_number = "3";
    return p;
}

bool eval(const std::string& expr, const RuleItem& a, const RuleItem* b = nullptr, int layer = -1) {
    static World w;
    Condition c = compile_condition(expr);
    INFO(expr << " -> " << c.error);
    REQUIRE(c.error.empty());
    REQUIRE(c.unsupported.empty());
    return evaluate(c, w, a, b, layer, Constraint::Clearance);
}

}  // namespace

TEST_CASE("kicad wildcard and diff pair suffix", "[dru]") {
    CHECK(kicad_matches("*diff*", "85Ohm-diff_DP"));
    CHECK_FALSE(kicad_matches("*DIFF*", "85Ohm-diff_DP"));
    CHECK(kicad_matches("*DIFF*", "85Ohm-diff_DP", false));
    CHECK(kicad_matches("In?.Cu", "In1.Cu"));
    CHECK_FALSE(kicad_matches("In?.Cu", "In12.Cu"));
    CHECK(kicad_matches("a*b*c", "aXbYc"));
    // '?' is one character, not one byte
    CHECK(kicad_matches("10?F", "10\xC2\xB5" "F"));
    CHECK(kicad_matches("*?F", "10\xC2\xB5" "F", false));
    CHECK_FALSE(kicad_matches("10??F", "10\xC2\xB5" "F"));
    CHECK_FALSE(kicad_matches("*b??d", "ab\xC2\xB5" "d"));
    CHECK_FALSE(kicad_matches("a*b", "aXc"));
    // wxString::Matches is not a usual wildcard match: '?' after '*' matches nothing too, ...
    CHECK(kicad_matches("a*?", "a"));
    CHECK(kicad_matches("*?", ""));
    CHECK(kicad_matches("*?b", "b"));
    // ... and only text left at the end makes the last '*' take more.
    CHECK(kicad_matches("a*b", "aXbYb"));
    CHECK_FALSE(kicad_matches("*a?c", "aXbaYc"));
    CHECK_FALSE(kicad_matches("*b?", "ab"));
    // '?' is one character, not one byte
    CHECK(kicad_matches("R?", "R\xCE\xA9"));
    CHECK_FALSE(kicad_matches("R??", "R\xCE\xA9"));
    CHECK(kicad_matches("", ""));
    CHECK_FALSE(kicad_matches("", "a"));
    CHECK_FALSE(kicad_matches("a?", "a"));
    CHECK(kicad_matches("*b?", "abc", false));  // the match that ignores case is a usual one
    std::string comp, base;
    CHECK(match_dp_suffix("USB_DP", comp, base) == 1);
    CHECK((comp == "USB_DN" && base == "USB_D"));
    CHECK(match_dp_suffix("CLK-", comp, base) == -1);
    CHECK(comp == "CLK+");
    CHECK(match_dp_suffix("D_N_1", comp, base) == -1);
    CHECK((comp == "D_P_1" && base == "D_"));
    CHECK(match_dp_suffix("TX+_2", comp, base) == 1);
    CHECK(comp == "TX-_2");
    CHECK(match_dp_suffix("GND", comp, base) == 0);
    CHECK(match_dp_suffix("123", comp, base) == 0);
    CHECK(match_dp_suffix("", comp, base) == 0);
}

TEST_CASE("numbers, units and KiCad's operator precedence", "[dru]") {
    CHECK(evaluate_number("0.2mm") == 200000);
    CHECK(evaluate_number("0.2 mm") == 200000);
    CHECK(evaluate_number("1mil") == 25400);
    CHECK(evaluate_number("0.01in") == 254000);
    CHECK(evaluate_number("0,5mm") == 500000);  // comma decimal separator
    CHECK(evaluate_number("2 * 0.1mm") == 200000);
    CHECK(evaluate_number("1mm / 4") == 250000);
    CHECK(evaluate_number("-0.1mm") == -100000);
    CHECK(evaluate_number("+3") == 3);
    CHECK(evaluate_number("1 + 2 * 3") == 7);
    CHECK(evaluate_number("(1 + 2) * 3") == 9);
    CHECK(evaluate_number("10 - 2 - 3") == 5);
    CHECK(evaluate_number("45deg") == 45);
    CHECK(evaluate_number("1.5") == 1.5);
    // || binds tighter than &&, as in KiCad's grammar
    CHECK(evaluate_number("0 && 0 || 1") == 0);
    CHECK(evaluate_number("1 || 0 && 0") == 0);
    CHECK(evaluate_number("!0 == 1") == 1);  // ! binds tighter than ==
    CHECK(evaluate_number("!1 == 0") == 1);
    CHECK(evaluate_number("!!2") == 1);
    CHECK(evaluate_number("2 < 3") == 1);
    CHECK(evaluate_number("2 >= 3") == 0);
    CHECK(evaluate_number("3 <= 3") == 1);
    CHECK(evaluate_number("4 > 3") == 1);
    CHECK(evaluate_number("2 != 3") == 1);
    CHECK(evaluate_number("null == null") == 1);
    CHECK(evaluate_number("1;") == 1);
    CHECK_FALSE(evaluate_number(""));
    CHECK_FALSE(evaluate_number("mm"));
    CHECK_FALSE(evaluate_number("0.2mm)"));
    CHECK_FALSE(evaluate_number("'x'"));
    CHECK_FALSE(evaluate_number("1 / 0"));
    CHECK_FALSE(evaluate_number("A.Width"));       // needs an item
    CHECK_FALSE(evaluate_number("1 == 1 == 1"));   // comparisons don't chain
    CHECK_FALSE(evaluate_number("1, 2"));
    CHECK_FALSE(evaluate_number("(1"));
    CHECK_FALSE(evaluate_number("1 $"));
    CHECK_FALSE(evaluate_number("'open"));
    CHECK_FALSE(evaluate_number("x"));
    CHECK_FALSE(evaluate_number("f(1)"));
    CHECK_FALSE(evaluate_number(std::string(300, '(') + "1" + std::string(300, ')')));  // too deep
}

TEST_CASE("conditions: nets, classes, types and layers", "[dru]") {
    RuleItem gnd = track(1, 0), usbp = track(2, 1), usbn = track(3, 1), clk = track(4, 2), nonet = track(0, 3);
    // NetName: case-insensitive, wildcards on the right only
    CHECK(eval("A.NetName == 'gnd'", gnd));
    CHECK(eval("A.NetName == 'G*'", gnd));
    CHECK_FALSE(eval("'G*' == A.NetName", gnd));
    CHECK(eval("A.NetName != 'VCC'", gnd));
    CHECK(eval("A.NetName == ''", nonet));
    // both ways round: either item may be A
    CHECK(eval("A.NetName == 'GND' && B.NetName == 'USB_DP'", usbp, &gnd));
    CHECK_FALSE(eval("A.NetName == 'GND' && B.NetName == 'USB_DP'", usbp, nullptr));
    CHECK(eval("A.NetName == B.NetName", gnd, &gnd));
    CHECK_FALSE(eval("A.NetName == B.NetName", gnd, &usbp));
    // NetClass: constituent classes, the composite name, and Default
    CHECK(eval("A.NetClass == 'USB'", usbp));
    CHECK(eval("A.NetClass == 'Fast'", clk));
    CHECK(eval("A.NetClass == 'HS,Fast'", clk));
    CHECK(eval("A.NetClass == 'F*'", clk));
    CHECK(eval("A.NetClass == 'default'", gnd));
    CHECK(eval("A.NetClass != 'USB'", gnd));
    CHECK_FALSE(eval("A.NetClass != 'HS'", clk));
    CHECK(eval("A.NetClass != 'X*'", clk));
    CHECK(eval("A.NetClass == B.NetClass", usbp, &usbn));
    CHECK_FALSE(eval("A.NetClass != B.NetClass", usbp, &usbn));
    CHECK(eval("A.hasNetclass('HS')", clk));
    CHECK(eval("A.hasNetclass('HS,Fast')", clk));
    CHECK(eval("A.hasNetclass('Default')", gnd));
    CHECK_FALSE(eval("A.hasNetclass('USB')", gnd));
    CHECK(eval("A.hasExactNetclass('HS,Fast')", clk));
    CHECK_FALSE(eval("A.hasExactNetclass('HS')", clk));
    CHECK(eval("A.hasExactNetclass('Default')", gnd));
    // Type
    CHECK(eval("A.Type == 'track'", gnd));
    CHECK(eval("A.Type == 'Via'", via(1)));
    CHECK(eval("A.Type == 'Pad' && A.Pad_Type == 'SMD'", pad(1, 0)));
    // Layer: wildcards, the board's own layer names, and L (the layer under test)
    CHECK(eval("A.Layer == 'F.Cu'", gnd));
    CHECK(eval("A.Layer == 'top'", gnd));
    CHECK(eval("A.Layer == 'In*.Cu'", usbp));
    CHECK_FALSE(eval("A.Layer == 'in1.cu'", usbp));  // layer names are case-sensitive
    CHECK(eval("A.Layer != 'F.Cu'", usbp));
    CHECK(eval("A.Layer == B.Layer", usbp, &usbn));
    CHECK(eval("L.Layer == 'In2.Cu'", gnd, nullptr, 2));
    CHECK_FALSE(eval("L.Layer == 'In2.Cu'", gnd, nullptr, -1));
    // a property the item doesn't have is undefined: equal to nothing, unequal to nothing
    CHECK_FALSE(eval("A.Layer == 'F.Cu'", via(1)));
    CHECK_FALSE(eval("A.Layer != 'F.Cu'", via(1)));
    CHECK_FALSE(eval("A.Via_Type == 'Through'", gnd));
    CHECK_FALSE(eval("A.Via_Type != 'Through'", gnd));
    CHECK_FALSE(eval("A.NetName == 'x'", RuleItem{}));
    CHECK_FALSE(eval("A.NetClass == 'x'", RuleItem{}));
}

TEST_CASE("conditions: sizes, vias, pads, footprints and diff pairs", "[dru]") {
    RuleItem t = track(1, 0, 150000);
    CHECK(eval("A.Width < 0.2mm", t));
    CHECK(eval("A.Width >= 0.15mm", t));
    CHECK_FALSE(eval("A.Width > 0.15mm", t));
    CHECK(eval("A.Diameter == 0.6mm && A.Hole == 0.3mm", via(1)));
    CHECK_FALSE(eval("A.Diameter == 0.6mm", t));
    CHECK(eval("A.Via_Type == 'Through'", via(1, 0)));
    CHECK(eval("A.Via_Type == 'micro'", via(1, 3)));
    CHECK(eval("A.isMicroVia()", via(1, 3)));
    CHECK(eval("A.isBlindVia()", via(1, 1)));
    CHECK(eval("A.isBuriedVia()", via(1, 2)));
    CHECK(eval("A.isBlindBuriedVia()", via(1, 2)));
    CHECK_FALSE(eval("A.isBlindBuriedVia()", via(1, 0)));
    CHECK_FALSE(eval("A.isMicroVia()", t));
    CHECK(eval("A.isPlated()", via(1)));
    CHECK(eval("A.isPlated()", pad(1, 0, 0)));
    CHECK_FALSE(eval("A.isPlated()", pad(1, 0, 3)));
    CHECK(eval("A.existsOnLayer('In1.Cu')", via(1)));
    CHECK_FALSE(eval("A.existsOnLayer('In1.Cu')", t));
    CHECK(eval("A.existsOnLayer('*.Cu')", t));
    CHECK(compile_condition("A.existsOnLayer('*')").unsupported.size() == 1);  // '*' matches F.Mask too
    RuleItem p = pad(1, 0);
    CHECK(eval("A.Pad_Shape == 'Rounded rectangle'", p));
    CHECK(eval("A.Pad_Number == '3'", p));
    CHECK(eval("A.Reference == 'U1'", p));
    CHECK(eval("A.memberOfFootprint('U*')", p));
    CHECK(eval("A.memberOfFootprint('Package_QFP:*')", p));
    CHECK_FALSE(eval("A.memberOfFootprint('R*')", p));
    CHECK_FALSE(eval("A.memberOfFootprint('U1')", t));
    RuleItem fp;  // a footprint is not a member of itself, but it has its reference and its sheet
    fp.type = RuleItemType::Footprint;
    fp.footprint = 0;
    CHECK_FALSE(eval("A.memberOfFootprint('U1')", fp));
    CHECK_FALSE(eval("A.memberOfFootprint('Package_QFP:*')", fp));
    CHECK(eval("A.Reference == 'U1' && !A.memberOfFootprint('*')", fp));
    CHECK(eval("A.memberOfSheet('/power/buck')", fp));
    CHECK_FALSE(eval("A.Reference == 'U1'", t));
    CHECK_FALSE(eval("A.Pad_Type == 'SMD'", t));
    CHECK_FALSE(eval("A.Pad_Shape == 'Circle'", t));
    CHECK_FALSE(eval("A.Pad_Number == '3'", t));
    CHECK(eval("A.inDiffPair('USB_D')", track(2, 0)));
    CHECK(eval("A.inDiffPair('*')", track(4, 0)) == false);  // CLK+ has no CLK- on the board
    CHECK(eval("A.inDiffPair('D')", track(5, 0)));            // D_P_1: base "D_", also tried as "D"
    CHECK(eval("A.inDiffPair('D_')", track(5, 0)));
    CHECK_FALSE(eval("A.inDiffPair('*')", track(1, 0)));
    CHECK_FALSE(eval("A.inDiffPair('*')", track(7, 0)));       // LONE_P: no LONE_N
    CHECK_FALSE(eval("A.inDiffPair('*')", track(0, 0)));
    RuleItem dp = track(2, 0), dn = track(3, 0), other = track(1, 0);
    CHECK(eval("AB.isCoupledDiffPair()", dp, &dn));
    CHECK_FALSE(eval("AB.isCoupledDiffPair()", dp, &other));
    CHECK_FALSE(eval("AB.isCoupledDiffPair()", other, &other));
    World w;
    Condition c = compile_condition("AB.isCoupledDiffPair()");
    CHECK(evaluate(c, w, dp, nullptr, -1, Constraint::Other));  // the diff pair constraints' context
    CHECK_FALSE(evaluate(c, w, dp, nullptr, -1, Constraint::Clearance));
}

TEST_CASE("Net and Fabrication_Property, and && / || stop early", "[dru]") {
    World w;
    RuleItem a = track(1, 0), b = track(2, 0), c = track(1, 0);
    Condition n = compile_condition("A.Net != B.Net");
    CHECK(n.unsupported.empty());
    CHECK(evaluate(n, w, a, &b, 0));
    CHECK_FALSE(evaluate(n, w, a, &c, 0));
    CHECK(evaluate(compile_condition("A.Net == 1"), w, a, nullptr, 0));
    RuleItem g;  // an outline graphic has no net: Net is undefined
    g.type = RuleItemType::Graphic;
    CHECK_FALSE(evaluate(compile_condition("A.Net == 0"), w, g, nullptr, 0));
    RuleItem p = pad(1, 0);
    p.fab_property = 6;
    Condition f = compile_condition("A.Type == 'pad' && A.Fabrication_Property == 'Castellated pad'");
    CHECK(f.unsupported.empty());
    CHECK(evaluate(f, w, p, nullptr, 0));
    p.fab_property = 0;
    CHECK(evaluate(compile_condition("A.Fabrication_Property == 'None'"), w, p, nullptr, 0));
    p.fab_property = 1;
    CHECK(evaluate(compile_condition("A.Fabrication_Property == 'BGA*'"), w, p, nullptr, 0));
    p.fab_property = 9;  // out of range: undefined
    CHECK_FALSE(evaluate(compile_condition("A.Fabrication_Property == 'None'"), w, p, nullptr, 0));
    CHECK_FALSE(evaluate(compile_condition("A.Fabrication_Property == 'None'"), w, a, nullptr, 0));  // not a pad
    // Early stops give the same answers as evaluating everything.
    CHECK(evaluate(compile_condition("A.NetName == 'GND' || A.NetName == 'nope'"), w, a, nullptr, 0));
    CHECK_FALSE(evaluate(compile_condition("A.NetName == 'nope' && A.NetName == 'GND'"), w, a, nullptr, 0));
    CHECK(evaluate(compile_condition("A.NetName == 'nope' || A.NetName == 'GND'"), w, a, nullptr, 0));
    CHECK_FALSE(evaluate(compile_condition("A.NetName == 'GND' && A.NetName == 'nope'"), w, a, nullptr, 0));
}

TEST_CASE("component classes in conditions", "[dru]") {
    RuleItem two = pad(1, 0), one = pad(1, 1), none = pad(1, 2), t = track(1, 0);
    // hasComponentClass(): the exact name of one class, no wildcards
    CHECK(eval("A.hasComponentClass('power')", two));
    CHECK(eval("A.hasComponentClass('analog')", two));
    CHECK_FALSE(eval("A.hasComponentClass('Power')", two));
    CHECK_FALSE(eval("A.hasComponentClass('pow*')", two));
    CHECK_FALSE(eval("A.hasComponentClass('analog,power')", two));
    CHECK(eval("A.hasComponentClass('one')", one));
    CHECK_FALSE(eval("A.hasComponentClass('one')", none));
    CHECK_FALSE(eval("A.hasComponentClass('one')", t));  // no footprint
    CHECK_FALSE(eval("B.hasComponentClass('one')", one));  // no B
    // ComponentClass: one of the classes, or all of them joined in name order
    CHECK(eval("A.ComponentClass == 'power'", two));
    CHECK(eval("A.componentclass == 'POWER'", two));
    CHECK(eval("A.ComponentClass == 'analog,power'", two));
    CHECK_FALSE(eval("A.ComponentClass == 'power,analog'", two));
    CHECK(eval("A.ComponentClass == 'analog,p*'", two));
    CHECK_FALSE(eval("A.ComponentClass != 'power'", two));
    CHECK_FALSE(eval("A.ComponentClass != 'analog,power'", two));
    CHECK(eval("A.ComponentClass != 'power'", one));
    CHECK(eval("A.ComponentClass == ''", none));
    CHECK_FALSE(eval("A.ComponentClass == ''", one));
    CHECK(eval("A.ComponentClass != 'one'", none));
    CHECK_FALSE(eval("A.ComponentClass == 'one'", t));
    CHECK_FALSE(eval("A.ComponentClass != 'one'", t));  // undefined: != is false too
    CHECK(eval("A.ComponentClass == B.ComponentClass", two, &two));
    CHECK_FALSE(eval("A.ComponentClass == B.ComponentClass", two, &one));
    CHECK(eval("A.ComponentClass != B.ComponentClass", two, &one));
    CHECK(eval("A.ComponentClass == B.ComponentClass", none, &none));
    // a class as a footprint selector: its exact name, the word 'class' in any case
    CHECK(eval("A.memberOfFootprint('${Class:power}')", two));
    CHECK(eval("A.memberOfFootprint('${CLASS:one}')", one));
    CHECK_FALSE(eval("A.memberOfFootprint('${Class:ONE}')", one));
    // a footprint isn't a member of itself, but has its own classes
    RuleItem self;
    self.type = RuleItemType::Footprint;
    self.footprint = 0;
    CHECK_FALSE(eval("A.memberOfFootprint('U1')", self));
    CHECK(eval("A.hasComponentClass('power')", self));

    for (const char* text : {"A.ComponentClass == 'x'", "A.hasComponentClass('x')", "A.memberOfFootprint('${Class:x}')",
                             "A.intersectsCourtyard('${Class:x}')"}) {
        INFO(text);
        Condition c = compile_condition(text);
        CHECK(c.uses_component_class);
        CHECK(c.per_item);
        CHECK(c.unsupported.empty());
    }
    CHECK(compile_condition("A.hasComponentClass('x')").uses_footprint);
    CHECK(compile_condition("A.ComponentClass == 'x'").uses_footprint);
    CHECK_FALSE(compile_condition("A.Reference == 'x'").uses_component_class);
    CHECK_THAT(compile_condition("A.hasComponentClass('')").error, ContainsSubstring("missing component class name"));
    CHECK_THAT(compile_condition("A.hasComponentClass()").error, ContainsSubstring("missing component class name"));
    // the property with KiCad's display name is another one
    CHECK(compile_condition("A.Component_Class == 'x'").unsupported.size() == 1);
}

TEST_CASE("component class assignments", "[dru]") {
    World w;
    auto assignment = [](const char* text) { return compile_condition(text, ConditionFor::Assignment); };
    // properties of the footprint that only an assignment knows
    RuleItem f;
    f.type = RuleItemType::Footprint;
    f.footprint = 0;
    f.layer = 3;
    CHECK(evaluate(assignment("A.Library_Link == 'Package_QFP:*'"), w, f, nullptr, -1));
    CHECK(evaluate(assignment("A.Orientation == -90 deg"), w, f, nullptr, -1));
    CHECK_FALSE(evaluate(assignment("A.Orientation == 270 deg"), w, f, nullptr, -1));
    CHECK(evaluate(assignment("A.Layer == 'B.Cu'"), w, f, nullptr, -1));
    CHECK(evaluate(assignment("A.getField('Voltage') == '230V'"), w, f, nullptr, -1));
    CHECK_FALSE(evaluate(assignment("A.getField('Voltage') == '5V'"), w, f, nullptr, -1));
    CHECK(evaluate(assignment("A.Orientation < 0 && A.Orientation > -91 deg && (A.Type == 'Footprint' || A.NetName == null)"), w, f, nullptr, -1));
    RuleItem t = track(1, 0);
    CHECK_FALSE(evaluate(assignment("A.Library_Link == '*'"), w, t, nullptr, -1));
    CHECK_FALSE(evaluate(assignment("A.Orientation == 0 deg"), w, t, nullptr, -1));
    CHECK(compile_condition("A.Library_Link == 'x'").unsupported.size() == 1);
    CHECK(compile_condition("A.Orientation == 0 deg").unsupported.size() == 1);
    // what an assignment can't ask
    for (const char* text : {"A.ComponentClass == 'x'", "A.hasComponentClass('x')", "A.memberOfFootprint('${Class:x}')",
                             "A.intersectsArea('x')", "A.intersectsCourtyard('U1')", "A.existsOnLayer('F.Cu')", "L.Layer == 'F.Cu'",
                             "A.getField('x') == 1 mm", "A.fromTo('U1', 'R12')", "A.Net == 0 mm", "90 deg != A.Reference",
                             "A.Orientation == '90'", "A.Type && A.Orientation == 0 deg"}) {
        INFO(text);
        CHECK(assignment(text).error.empty());
        CHECK_FALSE(assignment(text).unsupported.empty());
    }

    // KiCad rejects a condition whose only number has no unit
    for (const char* text : {"A.Orientation == 90", "A.Net == 0"})
        CHECK_THAT(assignment(text).error, ContainsSubstring("missing units"));
    CHECK(assignment("A.Orientation == -90").error.empty());  // two numbers to KiCad: 0 - 90
    CHECK(compile_condition("A.Width == 90").error.empty());
    // the sheet and the group of the footprint
    f.group = 1;
    CHECK(evaluate(assignment("A.memberOfSheet('/power/buck') && A.memberOfSheetOrChildren('/power')"), w, f, nullptr, -1));
    CHECK_FALSE(evaluate(assignment("A.memberOfSheet('/power')"), w, f, nullptr, -1));
    CHECK(evaluate(assignment("A.memberOfGroup('Buck*')"), w, f, nullptr, -1));

    ClassAssignments a;
    a.list.push_back({"zeta", std::nullopt});
    a.list.push_back({"mid", assignment("A.Reference == 'U*'")});
    a.list.push_back({"never", assignment("A.Reference == 'R*'")});
    a.list.push_back({"mid", std::nullopt});
    using Names = std::vector<std::string>;
    CHECK(component_classes_of({"own", "mid", "own"}, &a, w, f) == Names{"mid", "own", "zeta"});
    CHECK(component_classes_of({}, &a, w, f) == Names{"mid", "zeta"});
    CHECK(component_classes_of({"b", "a"}, nullptr, w, f) == Names{"a", "b"});
    CHECK(component_classes_of({}, nullptr, w, f).empty());
    a.unknown = "x";
    CHECK(component_classes_of({"own"}, &a, w, f) == Names{"own"});

    CHECK(footprint_selected(w, 0, "U1"));
    CHECK(footprint_selected(w, 0, "${Class:power}"));
    CHECK_FALSE(footprint_selected(w, 0, ""));
    CHECK_FALSE(footprint_selected(w, -1, "*"));
}

TEST_CASE("rules that use component classes the project doesn't settle aren't applied", "[dru]") {
    const std::string text =
        "(version 1) (rule a (condition \"A.hasComponentClass('x')\") (constraint clearance (min 1mm)))"
        " (rule b (condition \"A.intersectsCourtyard('${Class:x}')\") (constraint disallow via))"
        " (rule c (condition \"A.NetName == '${VAR}'\") (constraint clearance (min 1mm)))"
        " (rule d (condition \"A.NetName == '${Class:x}' && A.NetName == '${VAR}'\") (constraint clearance (min 1mm)))"
        " (rule e (condition \"A.NetName == 'N'\") (constraint clearance (min 1mm)))";
    ClassAssignments a;
    for (const ClassAssignments* known : {static_cast<const ClassAssignments*>(nullptr), static_cast<const ClassAssignments*>(&a)}) {
        RuleFile f = parse_rule_file(text, {{"F.Cu"}, {"B.Cu"}}, known);
        REQUIRE(f.errors.empty());
        REQUIRE(f.rules.size() == 5);
        CHECK(f.rules[0].not_applied.empty());
        CHECK(f.rules[1].not_applied.empty());
        CHECK(f.rules[2].not_applied.size() == 1);  // a text variable, not a class
        CHECK(f.rules[3].not_applied.size() == 1);
        CHECK(f.rules[4].not_applied.empty());
    }
    a.unknown = "the reason";
    RuleFile f = parse_rule_file(text, {{"F.Cu"}, {"B.Cu"}}, &a);
    REQUIRE(f.rules.size() == 5);
    REQUIRE(f.rules[0].not_applied.size() == 1);
    CHECK_THAT(f.rules[0].not_applied[0], ContainsSubstring("component classes, and the reason"));
    CHECK(f.rules[1].not_applied.size() == 1);
    CHECK(f.rules[4].not_applied.empty());
}

TEST_CASE("geometry, unsupported and malformed conditions", "[dru]") {
    World w;
    RuleItem a = track(1, 0);
    a.id = 1;
    Condition g = compile_condition("A.intersectsArea('zoneA') || A.insideArea('k')");
    CHECK(g.error.empty());
    CHECK(g.geometry);
    CHECK(g.unsupported.empty());
    CHECK(evaluate(g, w, a, nullptr, 0));
    RuleItem b = track(1, 0);
    CHECK_FALSE(evaluate(g, w, b, nullptr, 0));
    CHECK_FALSE(evaluate(compile_condition("A.enclosedByArea('unknown')"), w, a, nullptr, 0));  // can't answer: false
    RuleItem p = pad(1, 0);
    CHECK(evaluate(compile_condition("A.intersectsCourtyard('U1')"), w, p, nullptr, 0));
    CHECK(compile_condition("A.intersectsCourtyard('${CLASS}')").unsupported.size() == 1);
    CHECK(compile_condition("A.memberOfFootprint('${CLASS:x')").unsupported.size() == 1);
    CHECK_FALSE(eval("A.memberOfFootprint('${CLASS:}')", pad(1, 0)));  // KiCad: a class without a name
    CHECK(compile_condition("A.memberOfFootprint('U1')").uses_footprint);
    CHECK(compile_condition("A.Reference == 'U1'").uses_footprint);
    CHECK(compile_condition("B.NetName == 'x'").uses_b);
    CHECK(compile_condition("AB.isCoupledDiffPair()").uses_b);
    CHECK_FALSE(compile_condition("A.NetName == 'x'").uses_b);
    // layer use is found in the compiled condition, whatever the spelling
    CHECK(compile_condition("L.layer == 'B.Cu'").uses_layer);
    CHECK(compile_condition("A.LAYER == 'B.Cu'").uses_layer);
    CHECK(compile_condition("A.existsOnLayer('In1.Cu')").uses_layer);
    CHECK_FALSE(compile_condition("A.NetName == 'Layer'").uses_layer);

    Condition u = compile_condition("A.fromTo('U1-*', 'U2-*') && A.Pin_Name == 'x' && A.memberOf('g')");
    CHECK(u.error.empty());
    REQUIRE(u.unsupported.size() == 3);
    CHECK_THAT(u.unsupported[0], ContainsSubstring("fromTo()"));
    CHECK_THAT(u.unsupported[1], ContainsSubstring("A.Pin_Name"));
    CHECK_FALSE(evaluate(u, w, a, nullptr, 0));
    CHECK(compile_condition("A.inDiffPair()").unsupported.size() == 1);        // wrong argument count
    CHECK(compile_condition("A.inDiffPair(1)").unsupported.size() == 1);       // not a string
    CHECK(compile_condition("A.existsOnLayer('F.Mask')").unsupported.size() == 1);
    CHECK(compile_condition("L.isPlated()").unsupported.size() == 1);
    CHECK(compile_condition("A").unsupported.size() == 1);
    CHECK(compile_condition("isPlated()").unsupported.size() == 1);

    CHECK_THAT(compile_condition("A.nope()").error, ContainsSubstring("unrecognized function"));
    CHECK_THAT(compile_condition("C.NetName == 'x'").error, ContainsSubstring("unrecognized item"));
    CHECK_THAT(compile_condition("AB.NetName == 'x'").error, ContainsSubstring("AB has no properties"));
    CHECK_THAT(compile_condition("L.NetName == 'x'").error, ContainsSubstring("L has only a Layer"));
    CHECK_THAT(compile_condition("'a'.NetName").error, ContainsSubstring("expected A, B, AB or L"));
    CHECK_THAT(compile_condition("A.'x'").error, ContainsSubstring("expected a property or function"));
    CHECK_THAT(compile_condition("A.NetName == 'x").error, ContainsSubstring("unterminated string"));
    CHECK_FALSE(compile_condition("A.NetName ==").error.empty());
    CHECK_FALSE(compile_condition("A.inDiffPair('x'").error.empty());
    CHECK_FALSE(evaluate(compile_condition("A.NetName =="), w, a, nullptr, 0));  // nothing compiled: never matches
}

namespace {
const std::vector<std::vector<std::string>> kLayers = {{"F.Cu", "top"}, {"In1.Cu"}, {"In2.Cu"}, {"B.Cu"}};
}

TEST_CASE("group membership", "[dru]") {
    RuleItem a = track(1, 0), b = track(2, 0);
    CHECK_FALSE(eval("A.memberOfGroup('*')", a));  // in no group
    a.group = 0;
    CHECK(eval("A.memberOfGroup('Buck A')", a));
    CHECK(eval("A.memberOfGroup('Buck*')", a));
    CHECK_FALSE(eval("A.memberOfGroup('buck a')", a));
    CHECK_FALSE(eval("A.memberOfGroup('boost')", a));
    a.group = 1;  // a group in a group
    CHECK(eval("A.memberOfGroup('Buck A')", a));
    b.group = 2;
    CHECK(eval("A.memberOfGroup('Buck A') && B.memberOfGroup('boost')", a, &b));
    CHECK(eval("B.memberOfGroup('Buck A')", a, &b));  // tried both ways round
    CHECK_FALSE(eval("A.memberOfGroup('Buck A') && B.memberOfGroup('Buck A')", a, &b));
    CHECK_FALSE(eval("B.memberOfGroup('*')", a));  // no B
    const Condition c = compile_condition("A.memberOfGroup('x')");
    CHECK(c.uses_group);
    CHECK_FALSE(c.uses_footprint);
    CHECK_FALSE(compile_condition("A.memberOfSheet('x')").uses_group);
}

TEST_CASE("sheet membership", "[dru]") {
    const RuleItem buck = pad(1, 0), none = pad(1, 1), root = pad(1, 2), escaped = pad(1, 3);
    CHECK(eval("A.memberOfSheet('/power/buck')", buck));
    CHECK(eval("A.memberOfSheet('/power/buck/')", buck));
    CHECK(eval("A.memberOfSheet('/power/*')", buck));
    CHECK_FALSE(eval("A.memberOfSheet('/power/')", buck));  // not a parent sheet
    CHECK_FALSE(eval("A.memberOfSheet('/Power/Buck')", buck));
    CHECK_FALSE(eval("A.memberOfSheet('/')", buck));
    CHECK(eval("A.memberOfSheet('/')", root));
    CHECK(eval("A.memberOfSheet('//')", root));
    CHECK(eval("A.memberOfSheet('/')", none));  // no sheet is the root sheet
    CHECK(eval("A.memberOfSheetOrChildren('/power')", buck));
    CHECK(eval("A.memberOfSheetOrChildren('/power/buck/')", buck));
    CHECK(eval("A.memberOfSheetOrChildren('/*/b?ck')", buck));
    CHECK_FALSE(eval("A.memberOfSheetOrChildren('/power/buck/x')", buck));
    CHECK_FALSE(eval("A.memberOfSheetOrChildren('/pow')", buck));
    CHECK_FALSE(eval("A.memberOfSheetOrChildren('power')", buck));
    for (const RuleItem* i : {&buck, &none, &root, &escaped}) CHECK(eval("A.memberOfSheetOrChildren('/')", *i));
    CHECK_FALSE(eval("A.memberOfSheetOrChildren('//')", root));
    // a '/' in a sheet's name is written '\/'
    CHECK_FALSE(eval("A.memberOfSheetOrChildren('/a')", escaped));
    CHECK(eval("A.memberOfSheetOrChildren('/a\\/b')", escaped));
    // an item that is not in a footprint is in no sheet
    CHECK_FALSE(eval("A.memberOfSheet('*') || A.memberOfSheetOrChildren('/')", track(1, 0)));
    CHECK_FALSE(eval("B.memberOfSheet('*')", buck));
    CHECK(compile_condition("A.memberOfSheet('/')").uses_footprint);
    CHECK(compile_condition("A.memberOfSheetOrChildren('/')").uses_footprint);
}

TEST_CASE("a membership function without a name is an error, as in KiCad", "[dru]") {
    for (const char* fn : {"memberOfGroup", "memberOfSheet", "memberOfSheetOrChildren"}) {
        INFO(fn);
        const std::string f = std::string("A.") + fn;
        CHECK_THAT(compile_condition(f + "()").error, ContainsSubstring("name argument to " + std::string(fn) + "()"));
        CHECK_THAT(compile_condition(f + "('')").error, ContainsSubstring("missing"));
        CHECK(compile_condition(f + "('a', 'b')").unsupported.size() == 1);
        CHECK_FALSE(compile_condition(f + "(A.Reference)").error.empty());
        CHECK_FALSE(compile_condition(f + "('a', '')").error.empty());
        CHECK(compile_condition(f + "('', 'b')").error.empty());
        // the rule file is refused, with all its rules
        CHECK(parse_rule_file("(version 1) (rule a (condition \"" + f + "('')\") (constraint clearance (min 1mm)))", kLayers).errors.size() == 1);
    }
}

TEST_CASE("rule file validation checks the argument as KiCad sees it at compile time", "[dru]") {
    auto accepted = [](const std::string& expression) {
        return parse_rule_file("(version 1) (rule good (constraint track_width (min 0.4mm)))"
                               "(rule test (condition \"" + expression + "\") (constraint track_width (min 0.5mm)))", kLayers).errors.empty();
    };
    for (const std::string fn : {"memberOfGroup", "memberOfSheet", "memberOfSheetOrChildren", "memberOf", "hasComponentClass", "getField"}) {
        INFO(fn);
        auto valid = [&](const std::string& arg) {
            return accepted("A." + fn + "(" + arg + ")" + (fn == "getField" ? " == 'x'" : ""));
        };
        CHECK_FALSE(valid("1"));
        const std::string suffix = fn == "getField" ? " == 'x'" : "";
        CHECK_FALSE(accepted("L." + fn + "()" + suffix));
        CHECK(accepted("L." + fn + "('ok')" + suffix));
        CHECK_FALSE(accepted("A.getField(A." + fn + "()) == 'x'"));
        CHECK(accepted("A.getField(A." + fn + "('ok')) == 'x'"));
        CHECK_FALSE(valid("A.memberOfSheet(), 'ok'"));
        CHECK_FALSE(valid("true"));
        CHECK(valid("null"));
        CHECK(valid("-1") == (fn == "getField"));
        CHECK_FALSE(valid(""));
        CHECK(valid("''") == (fn == "getField"));
        CHECK(valid("A.Reference") == (fn == "getField"));
        CHECK(valid("'x', A.Reference") == (fn == "getField"));
        CHECK(valid("1mm"));
        CHECK(valid("'x'"));
        CHECK(valid("'a', 'b'"));
        CHECK(valid("1mm + 2mm") == (fn == "getField"));
    }
    for (const std::string receiver : {"A", "B", "Q"}) {
        const std::string call = receiver + ".memberOfSheet('ok')";
        CHECK(accepted("A.getField(" + call + ") == 'x'") == (receiver != "Q"));
        CHECK(accepted("A.memberOfGroup(" + call + ", 'ok')") == (receiver != "Q"));
        CHECK(accepted("A.getField(A.memberOfSheet(" + receiver + ".Reference, 'ok')) == 'x'") == (receiver != "Q"));
    }
    CHECK_FALSE(accepted("A.getField(A.noSuchFunction('ok')) == 'x'"));
    CHECK_FALSE(accepted("A.getField(Q.Width + 1mm) == 'x'"));
    CHECK(accepted("A.memberOfGroup(1) && A.Width > 2mm"));
    CHECK_FALSE(accepted("A.getField('x') == 1"));
}

TEST_CASE("rule files: rules, layers, severities and constraints", "[dru]") {
    const char* text = R"X((version 1)
# a comment (with a parenthesis
  # an indented comment
(rule "under the BGA"
    (layer outer)
    (severity warning)
    (condition "A.NetClass == 'HS' && B.Type == 'Via'")
    (constraint clearance (min 0.1mm))
    (constraint hole_size (min 0.2mm) (max 2 * 0.5mm))
    (constraint track_width (min 4mil) (opt 5mil) (max 0.01in)))
(rule inner_only (layer inner) (constraint via_diameter (min 0.45mm)))
(rule by_name (layer "In2.Cu") (constraint annular_width (min 0.1mm)))
(rule by_user_name (layer "top") (constraint edge_clearance (min 0.3mm)))
(rule wildcard (layer "*.Cu") (constraint hole_to_hole (min 0.25mm)))
(rule silk (layer "F.SilkS") (constraint hole_clearance (min 0.2mm)))
(rule absent (layer "In7.Cu") (constraint clearance (min 1mm)))
(rule keepout (constraint disallow track via) (condition "A.insideArea('k')"))
(rule lengths (constraint length (min 10mm) (max 20mm)) (condition "A.fromTo('a', 'b')"))
(rule uses_vars (condition "A.NetName == '${NET}'") (constraint clearance (min 1mm)))
)X";
    RuleFile f = parse_rule_file(text, kLayers);
    INFO((f.errors.empty() ? "" : f.errors[0]));
    CHECK(f.errors.empty());
    CHECK(f.version == 1);
    REQUIRE(f.rules.size() == 10);
    const DruRule& r = f.rules[0];
    CHECK(r.name == "under the BGA");
    CHECK(r.line == 4);
    CHECK_FALSE(r.layers.any);
    CHECK(r.layers.copper == 0x9);
    CHECK(r.layers.source == "outer");
    CHECK(r.severity == "warning");
    REQUIRE(r.condition);
    CHECK(r.condition->uses_b);
    REQUIRE(r.constraints.size() == 3);
    CHECK(r.constraints[0].type == Constraint::Clearance);
    CHECK(*r.constraints[0].min == 100000);
    CHECK(*r.constraints[1].max == 1000000);
    CHECK(*r.constraints[2].min == 101600);
    CHECK(*r.constraints[2].opt == 127000);
    CHECK(*r.constraints[2].max == 254000);
    CHECK(r.applied());
    CHECK(f.rules[1].layers.copper == 0x6);
    CHECK(f.rules[2].layers.copper == 0x4);
    CHECK(f.rules[3].layers.copper == 0x1);
    CHECK(f.rules[4].layers.copper == 0xF);
    CHECK(f.rules[5].layers.copper == 0);
    CHECK(f.rules[5].layers.non_copper);
    CHECK(f.rules[6].layers.copper == 0);
    CHECK_FALSE(f.rules[6].layers.non_copper);
    CHECK(f.rules[7].constraints[0].type == Constraint::Disallow);
    CHECK(f.rules[7].constraints[0].disallow == (disallow::kTracks | disallow::kAnyVia));
    CHECK(f.rules[7].applied());  // disallow and the area functions are both applied
    CHECK(f.rules[7].not_applied.empty());
    REQUIRE(f.rules[7].condition);
    REQUIRE(f.rules[7].condition->area_calls.size() == 1);
    CHECK(f.rules[7].condition->area_calls[0].first == AreaFn::IntersectsKeepout);
    CHECK(f.rules[7].condition->area_calls[0].second == "k");
    CHECK(f.rules[7].checked());
    CHECK_FALSE(f.rules[8].checked());  // length: not something HyperDRC checks
    CHECK_FALSE(f.rules[8].applied());
    CHECK(f.rules[8].not_applied.size() == 1);  // fromTo noted all the same
    CHECK_THAT(f.rules[9].not_applied[0], ContainsSubstring("text variables"));
    CHECK(constraint_name(Constraint::HoleToHole) == std::string("hole_to_hole"));
    CHECK_FALSE(constraint_checked(Constraint::Other));
    CHECK_FALSE(constraint_checked(Constraint::PhysicalClearance));
    CHECK(constraint_checked(Constraint::Disallow));
    for (int c = 0; c <= static_cast<int>(Constraint::Other); ++c) CHECK(constraint_name(static_cast<Constraint>(c)) != nullptr);
}

TEST_CASE("rule files: errors are reported, never thrown", "[dru]") {
    auto errors = [](const char* text) { return parse_rule_file(text, kLayers).errors; };
    CHECK(errors("(version 1)").empty());
    CHECK(errors("").empty());
    CHECK_THAT(errors("(rule a (constraint clearance (min 1mm)))")[0], ContainsSubstring("missing version"));
    CHECK_THAT(errors("(version)")[0], ContainsSubstring("missing version number"));
    CHECK_THAT(errors("(version 1) stray")[0], ContainsSubstring("unexpected 'stray'"));
    CHECK_THAT(errors("(version 1) (frob)")[0], ContainsSubstring("expected rule or version"));
    CHECK_THAT(errors("(version 1) (rule)")[0], ContainsSubstring("missing rule name"));
    CHECK_THAT(errors("(version 1) (rule a x)")[0], ContainsSubstring("unexpected 'x'"));
    CHECK_THAT(errors("(version 1) (rule a (frob))")[0], ContainsSubstring("unrecognized item 'frob'"));
    CHECK_THAT(errors("(version 1) (rule a (condition))")[0], ContainsSubstring("missing condition"));
    CHECK_THAT(errors("(version 1) (rule a (condition \"A.\"))")[0], ContainsSubstring("could not parse"));
    CHECK_THAT(errors("(version 1) (rule a (layer))")[0], ContainsSubstring("missing layer"));
    CHECK_THAT(errors("(version 1) (rule a (layer outer) (layer inner))")[0], ContainsSubstring("already present"));
    CHECK_THAT(errors("(version 1) (rule a (layer \"Nope\"))")[0], ContainsSubstring("unrecognized layer"));
    CHECK_THAT(errors("(version 1) (rule a (severity loud))")[0], ContainsSubstring("expected ignore"));
    CHECK_THAT(errors("(version 1) (rule a (constraint))")[0], ContainsSubstring("missing constraint type"));
    CHECK_THAT(errors("(version 1) (rule a (constraint frob))")[0], ContainsSubstring("unrecognized constraint"));
    CHECK_THAT(errors("(version 1) (rule a (constraint clearance (min 1mm)) (constraint clearance (min 2mm)))")[0],
               ContainsSubstring("already has"));
    CHECK_THAT(errors("(version 1) (rule a (constraint clearance (min 0.2)))")[0], ContainsSubstring("missing units"));
    CHECK_THAT(errors("(version 1) (rule a (constraint clearance (min)))")[0], ContainsSubstring("bad min"));
    CHECK_THAT(errors("(version 1) (rule a (constraint clearance (min (x))))")[0], ContainsSubstring("bad min"));
    CHECK_THAT(errors("(version 1) (rule a (constraint clearance (frob 1mm)))")[0], ContainsSubstring("expected min, max or opt"));
    CHECK_THAT(errors("(version 1) (rule a (constraint clearance 1mm))")[0], ContainsSubstring("expected min, max or opt"));
    CHECK_THAT(errors("(version 1) (rule a (constraint disallow frob))")[0], ContainsSubstring("unrecognized disallow"));
    CHECK_THAT(errors("(version 1) (rule a (constraint clearance (min 1mm))")[0], ContainsSubstring("unterminated"));
    // other constraint types are kept, unparsed
    RuleFile f = parse_rule_file("(version 1) (rule a (constraint zone_connection solid) (constraint hole (min 0.3mm)))", kLayers);
    CHECK(f.errors.empty());
    CHECK(f.rules[0].constraints[0].type == Constraint::Other);
    CHECK(f.rules[0].constraints[1].type == Constraint::HoleSize);
    // every disallow word
    RuleFile d = parse_rule_file(
        "(version 1) (rule a (constraint disallow track via through_via blind_via buried_via micro_via pad zone text graphic hole footprint))",
        kLayers);
    CHECK(d.rules[0].constraints[0].disallow == 0x7FF);
    // a '#' inside a string is not a comment, and a string may hold a newline
    RuleFile s = parse_rule_file("(version 1)\n(rule \"a\n# b\" (constraint clearance (min 1mm)))", kLayers);
    CHECK(s.errors.empty());
    CHECK(s.rules[0].name == "a\n# b");
    RuleFile e = parse_rule_file("(version 1)\n(rule \"a\\\"#\" (constraint clearance (min 1mm)))", kLayers);
    CHECK(e.errors.empty());
}

TEST_CASE("the demo boards' rule files parse cleanly", "[dru]") {
    // jetson-agx-thor-baseboard and vme-wren from KiCad's demos (excerpts, as written there)
    const char* jetson = R"X((version 1)

#---------------------- 85 Ohm ----------------------
(rule "(85_ohm_inner"
	(layer inner)
	(condition "(A.NetClass == '85Ohm-diff*')")
	(constraint track_width (opt 0.15mm))
	(constraint diff_pair_gap  (opt 0.125mm))
)
(rule "(hs_zone_clearance"
	(condition "(A.NetClass == '*diff*')&&(B.Type == 'Zone')&&(A.Layer == B.Layer)&&(A.NetName != '*USB*')")
	(constraint clearance (min 1mm))
)
)X";
    RuleFile j = parse_rule_file(jetson, kLayers);
    CHECK(j.errors.empty());
    REQUIRE(j.rules.size() == 2);
    CHECK(j.rules[0].applied());
    CHECK(j.rules[1].applied());
    const char* wren = R"X((version 1)
(rule "clearance_under_fpga"
	(constraint clearance (min 0.1mm) )
	(constraint hole_size (min 0.2mm) )
	(constraint via_diameter (min 0.4mm) )
	(condition "A.intersectsArea('underFPGA') || A.intersectsArea('underDDR')" )
)
(rule "zdiff_100R_outer"
	(layer outer)
	(constraint track_width (min 0.115mm) (max 0.115mm) (opt 0.115mm) )
	(constraint diff_pair_gap (min 0.1mm) ( max 1mm) (opt 0.1mm) )
	(constraint diff_pair_uncoupled (max 5mm) )
	(condition "A.inDiffPair('*')" )
)
(rule "length_DDR_CMD_FPGA_To_IC13"
	(constraint length (min 42.5mm) (max 43.5mm) (opt 43mm) )
	(condition "A.NetClass == 'DDR4_CMD' && A.fromTo('IC14-*','IC13-*' )" )
)
)X";
    RuleFile w = parse_rule_file(wren, kLayers);
    CHECK(w.errors.empty());
    REQUIRE(w.rules.size() == 3);
    CHECK(w.rules[0].applied());  // intersectsArea is evaluated
    REQUIRE(w.rules[0].condition);
    CHECK(w.rules[0].condition->area_calls.size() == 2);
    CHECK(w.rules[1].applied());
    CHECK_FALSE(w.rules[2].checked());
}

namespace hd {
// Built only with the test suite. This runs the tree evaluator from item 4.
bool reference_condition(std::string_view, const RuleWorld&, const RuleItem&, const RuleItem*, int, Constraint, int);
}  // namespace hd

TEST_CASE("flat and board-bound conditions agree with the tree evaluator", "[dru]") {
    World world;
    std::vector<RuleItem> items{RuleItem{}, track(0, 0, 0), track(1, 0), track(2, 1), via(3, 3), via(4, 1),
                                via(5, 2), via(6), pad(4, 0, 0), pad(2, 1), pad(0, 2), pad(7, 3)};
    for (int i = 0; auto& it : items) {
        it.id = i;
        it.group = i % 4 - 1;
        it.fab_property = i % 9;
        it.cache_index = i++;
    }
    items.back().type = RuleItemType::Footprint;
    items[2].layer = 9;  // disabled layer
    std::vector<std::string> terms{
        "A.NetClass == B.NetClass", "A.NetClass != 'HS,*'", "B.NetClass == 'Fast'", "A.Net == B.Net",
        "A.NetName != 'uSb*'", "A.Layer == B.Layer", "L.Layer == 'top'", "L.Layer != A.Layer",
        "A.Width + B.Width < 1mm", "A.Diameter / B.Hole >= 2", "A.Hole - 1mil <= B.Width",
        "-A.Width * 2 > -1mm", "A.Type == 'pad'", "B.Via_Type == 'Micro'", "A.Pad_Type != 'SMD'",
        "B.Pad_Number == '3'", "B.Pad_Shape == 'Rounded rectangle'", "A.Fabrication_Property == 'None'",
        "A.Reference == 'R*'", "A.inDiffPair('D')", "AB.isCoupledDiffPair()", "A.hasNetclass('Fast')",
        "A.hasExactNetclass('HS,Fast')", "A.isPlated()", "A.isMicroVia()", "A.isBlindVia()", "A.isBuriedVia()",
        "A.isBlindBuriedVia()", "B.existsOnLayer('In?.Cu')", "A.memberOfFootprint('Package_QFP:*')",
        "AB.memberOfGroup('Buck A*?')", "B.memberOfSheet('/')", "A.memberOfSheetOrChildren('/a\\/b')",
        "A.intersectsArea('zoneA')", "B.enclosedByArea('zoneA')", "A.intersectsKeepout('zoneA')",
        "A.insideArea('unknown')", "A.intersectsCourtyard('U1')", "B.intersectsFrontCourtyard('U1')",
        "B.intersectsBackCourtyard('U1')", "A.insideCourtyard('U1')", "A.insideFrontCourtyard('U1')",
        "B.insideBackCourtyard('U1')", "A.getField('Voltage') == B.getField('Voltage')", "A.getField('Voltage') == '230V'",
        "A.ComponentClass == B.ComponentClass", "A.ComponentClass == 'power'", "A.hasComponentClass('analog')",
        "B.memberOfFootprint('${Class:one}')", "null == null", "'A' != 'a'", "0 / 0", "!0", "1 + 2 * 3 == 7",
        "A.NetName == B.NetName && A.Net != 0", "B.isCoupledDiffPair()", "A.Width != null", "B.Net",
        "A.Net + (B.Net + (A.Net + (B.Net + (A.Net + (B.Net + (A.Net + (B.Net + A.Net)))))))"};
    const std::vector<std::string> ops{"+", "-", "*", "/", "<", "<=", ">", ">=", "==", "!=", "&&", "||"};
    std::mt19937 rng(32);
    const auto initial = terms.size();
    for (int i = 0; i < 240; ++i) {
        const auto& x = terms[rng() % initial];
        const auto& y = terms[rng() % initial];
        const auto& z = terms[rng() % initial];
        terms.push_back("!((" + x + ") " + ops[i % ops.size()] + " (" + y + ")) " + (i % 2 ? "||" : "&&") + " (" + z + ")");
    }
    for (const std::string& text : terms) {
        INFO(text);
        DruRule rule;
        const Condition& c = rule.condition.emplace(compile_condition(text));
        REQUIRE(c.root);
        REQUIRE(c.unsupported.empty());
        auto bindings = bind_rules(world, {&rule}, &rule, items, world.nets.size());
        for (const auto& a : items) {
            const auto* b = rng() % 4 ? &items[rng() % items.size()] : nullptr;
            const int layer = static_cast<int>(rng() % 6) - 1;
            const auto type = rng() % 3 ? Constraint::Clearance : Constraint::Other;
            CAPTURE(a.id, layer);
            const bool expected = reference_condition(text, world, a, b, layer, type, -1);
            CHECK(evaluate(c, world, a, b, layer, type) == expected);
            CHECK(matches(bindings.get(), 0, c, world, a, b, layer, type) == expected);
            if (b) CHECK(matches(bindings.get(), 0, c, world, *b, &a, layer, type) == expected);
            for (int side : {0, 1}) {
                const bool may = reference_condition(text, world, a, nullptr, layer, type, side);
                CHECK(may_hold(c, world, a, side, layer, type) == may);
                CHECK(possible(bindings.get(), 0, c, world, a, side, layer, type) == may);
            }
        }
    }
}

TEST_CASE("short circuit skips calls but never hides invalid code", "[dru]") {
    struct CountingWorld : World {
        mutable int calls = 0;
        std::optional<bool> area(AreaFn, std::string_view, const RuleItem&, int) const override {
            ++calls;
            return true;
        }
    } w;
    const auto a = track(0, 0);
    CHECK(evaluate(compile_condition("(A.Net || 2 || A.intersectsArea('x')) == 1"), w, a, nullptr, 0));
    CHECK_FALSE(evaluate(compile_condition("A.Net && A.intersectsArea('x')"), w, a, nullptr, 0));
    CHECK(w.calls == 0);
    CHECK(evaluate(compile_condition("A.Net || (A.intersectsArea('x') && !B.Net)"), w, a, nullptr, 0));
    CHECK(w.calls == 1);
    for (const char* text : {"1 || A.bad()", "0 && B.memberOfGroup()", "1 || (A.Net == B.Net == 0)", "1 && ("}) {
        const auto c = compile_condition(text);
        CHECK_FALSE(c.error.empty());
        CHECK_FALSE(evaluate(c, w, a, nullptr, -1));
        CHECK_FALSE(may_hold(c, w, a, 1, -1));
    }
    CHECK_FALSE(compile_condition("1 || A.fromTo('R1', 'R2')").unsupported.empty());
    CHECK_FALSE(evaluate_number("0 / 0"));
}

TEST_CASE("bound conditions use the board and the complete set of inputs", "[dru]") {
    struct CountingWorld : World {
        mutable int names = 0;
        std::string_view net_name(int n) const override {
            ++names;
            return World::net_name(n);
        }
        std::optional<bool> area(AreaFn, std::string_view, const RuleItem& it, int layer) const override {
            return it.area_class == 0 && (layer == -1 || layer == 1 || layer == 62);
        }
    } w;
    std::vector<RuleItem> items{track(2, 0), via(3), pad(2, 0), track(0, 1), RuleItem{}};
    for (std::size_t i = 0; i < items.size(); ++i) items[i].cache_index = static_cast<int>(i);
    items[0].area_class = items[1].area_class = 0;
    items[2].area_class = 1;
    DruRule rule;
    auto bind = [&](std::string_view text) {
        rule.condition = compile_condition(text);
        REQUIRE(rule.condition->root);
        return bind_rules(w, {&rule}, &rule, items, w.nets.size());
    };
    auto data = bind("A.isCoupledDiffPair()");
    auto check = [&](int i, int j, int layer = 0, Constraint type = Constraint::Clearance) {
        return matches(data.get(), 0, *rule.condition, w, items[i], j < 0 ? nullptr : &items[j], layer, type);
    };
    CHECK(check(0, 1));
    const int reads = w.names;
    CHECK(reads > 0);
    CHECK(check(1, 2, 3, Constraint::HoleClearance));
    CHECK(w.names == reads);  // new items and layer, same pair of nets
    CHECK_FALSE(check(0, 3));
    CHECK(check(0, 3, 0, Constraint::Other));
    CHECK_FALSE(check(0, -1));
    // The last cell, the first cell and the same pair in both orders.
    // With 513 nets the resolver uses the sparse table.
    w.nets.resize(513, "OTHER");
    for (int count : {0, 512, 513}) {
        data = bind_rules(w, {&rule}, &rule, items, count);
        RuleItem end = track(511, 0);
        CHECK_FALSE(matches(data.get(), 0, *rule.condition, w, end, &end, 0, Constraint::Clearance));
        CHECK_FALSE(check(3, 3));
        CHECK(check(0, 1));
        int before = w.names;
        CHECK(check(1, 2));
        CHECK(w.names == before);
    }
    CountingWorld other;
    other.nets[3] = "GND2";
    auto second = bind_rules(other, {&rule}, &rule, items, other.nets.size());
    CHECK_FALSE(matches(second.get(), 0, *rule.condition, other, items[0], &items[1], 0, Constraint::Clearance));
    CHECK(check(0, 1));

    data = bind("L.Layer == 'top' && A.Net != B.Net");
    CHECK(check(0, 3));
    CHECK_FALSE(check(0, 4));  // undefined, even with the same net number
    CHECK_FALSE(check(0, 3, 1));
    CHECK_FALSE(check(0, 3, -1));
    data = bind("A.intersectsArea('zoneA')");
    for (int l : {-1, 0, 1, 62, 63, 64}) {
        CHECK(check(1, -1, l) == (l == -1 || l == 1 || l == 62));
        CHECK_FALSE(check(2, -1, l));
    }
    data = bind("A.NetName == 'USB*' && B.NetClass == 'USB'");
    w.names = 0;
    CHECK(check(0, 1));
    CHECK_FALSE(check(0, 3));
    CHECK(w.names == 0);
}

TEST_CASE("text that is not ASCII is compared in any case", "[dru]") {
    // As KiCad 10.0.9 compares these (checked with kicad-cli): '==' in lower case, a pattern in
    // upper case.
    const std::string kOhm = "\xE2\x84\xA6", kMicro = "\xC2\xB5", kMu = "\xCE\xBC";
    auto same = [](const std::string& text, const std::string& rule) { return evaluate_number("'" + text + "' == '" + rule + "'") == 1.0; };
    CHECK(same("Ω é", "ω É"));
    CHECK(same("4K7Ω", "4k7ω"));
    CHECK(same("4K7Ω", "?k?ω*"));
    CHECK(same("ДЁ", "дё"));
    CHECK(same("дё", "ДЁ*"));
    CHECK(same("ÿ", "Ÿ"));
    CHECK(same("Ÿ", "ÿ*"));
    CHECK(same("ς", "Σ*"));
    CHECK_FALSE(same("ς", "Σ"));
    CHECK_FALSE(same("×", "÷"));
    CHECK_FALSE(same("×", "÷*"));
    CHECK(same("10" + kMicro + "F", "10" + kMicro + "f"));
    CHECK_FALSE(same("10" + kMicro + "F", "10" + kMu + "F"));
    CHECK(same("10" + kMicro + "F", "10" + kMu + "*"));
    CHECK(same(kOhm, "Ω"));
    CHECK_FALSE(same(kOhm, "Ω*"));
    CHECK(same("1" + kOhm, "?" + kOhm));
    CHECK(same("漢x", "漢X"));
    CHECK(same("漢x", "?X"));
    CHECK_FALSE(same("漢", "字"));
    CHECK(same("\xFFx", "\xFFX"));  // not UTF-8
    CHECK_FALSE(same("\xC3", "\xC3\xA9"));
}

TEST_CASE("getField gives the text of a footprint's field", "[dru]") {
    RuleItem u1;
    u1.type = RuleItemType::Footprint;
    u1.footprint = 0;
    RuleItem r12 = u1;
    r12.footprint = 1;
    CHECK(eval("A.getField('Voltage') == '230V'", u1));
    CHECK(eval("A.GETFIELD('Voltage') == '230v'", u1));       // function and text in any case,
    CHECK_FALSE(eval("A.getField('voltage') == '230V'", u1));  // but the field's name exactly
    CHECK_FALSE(eval("A.getField('Volt*') == '230V'", u1));
    CHECK(eval("A.getField('Voltage') == '2*V'", u1));
    CHECK(eval("A.getField('Value') == '10?F'", u1));
    CHECK_FALSE(eval("A.getField('Value') == '10??F'", u1));
    // a field that holds '*' is not a pattern; the text of the rule is
    CHECK_FALSE(eval("'abc' == A.getField('Stars')", u1));
    CHECK(eval("A.getField('Stars') == 'a*c'", u1));
    CHECK_FALSE(eval("A.getField('Voltage') == '230V'", r12));
    // no such field: empty, which is a value (so != is true)
    CHECK(eval("A.getField('None') == ''", u1));
    CHECK(eval("A.getField('None') != 'x'", u1));
    CHECK_FALSE(eval("A.getField('None') != ''", u1));
    // text is no number, and is not true
    CHECK_FALSE(eval("A.getField('Number') == 5mm", u1));
    CHECK_FALSE(eval("A.getField('Number') > 4mm", u1));
    CHECK_FALSE(eval("A.getField('Number')", u1));

    // only the footprint has fields: its pads, tracks and an absent B give empty text
    RuleItem p = pad(1, 0), t = track(1, 0);
    for (const RuleItem* it : {&p, &t}) {
        CHECK(eval("A.getField('Voltage') == ''", *it));
        CHECK_FALSE(eval("A.getField('Voltage') == '230V'", *it));
    }
    CHECK(eval("B.getField('Voltage') == ''", u1));
    CHECK(eval("A.getField('Voltage') == '230V' && B.getField('Voltage') == ''", p, &u1));  // the other way round
    CHECK(eval("AB.getField('Voltage') == '230V'", u1, &r12));                               // AB is A

    Condition c = compile_condition("A.getField('Voltage') == 'x'");
    CHECK(c.uses_footprint);
    CHECK(c.per_item);
    CHECK_FALSE(c.uses_b);
    CHECK_THAT(compile_condition("A.getField() == 'x'").error, ContainsSubstring("missing field name"));  // as KiCad: no rule of the file is used
    CHECK(eval("A.getField('') == ''", u1));
    CHECK(compile_condition("A.getField(5mm) == 'x'").unsupported.size() == 1);
    CHECK(compile_condition("A.getField(A.Reference) == 'x'").unsupported.size() == 1);
    CHECK_FALSE(evaluate_number("A.getField('x')"));
}
