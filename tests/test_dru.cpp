// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <climits>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/project.hpp"
#include "hd/report.hpp"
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
    // An item is in every zone with a number above its own, and in its own footprint's courtyard.
    std::optional<bool> area_of(AreaFn fn, const RuleItem& target, const RuleItem& item, int layer) const override {
        if (layer == 3) return std::nullopt;
        if (fn >= AreaFn::IntersectsCourtyard) return target.footprint == item.footprint;
        return target.zone > item.zone;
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
    CHECK(kicad_matches("r?", "R\xCE\xA9", false));
    CHECK_FALSE(kicad_matches("r??", "R\xCE\xA9", false));
    CHECK_FALSE(kicad_matches("*??", "\xCE\xA9", false));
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
    CHECK_FALSE(eval("A.hasNetclass('HS,Fast')", clk));  // each class by itself, not the joined name
    CHECK(eval("A.hasNetclass('F?st')", clk));
    CHECK_FALSE(eval("A.hasNetclass('fast')", clk));     // case-sensitive, unlike A.NetClass ==
    CHECK_FALSE(eval("A.hasNetclass('')", clk));
    CHECK(eval("A.hasNetclass('Def*')", gnd));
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
    CHECK(eval("L.Layer != 'In2.Cu'", gnd, nullptr, -1));  // no particular layer: unequal to each
    RuleItem many = gnd;  // a zone on several layers
    many.layer = kManyLayers;
    CHECK_FALSE(eval("A.Layer == '*'", many));
    CHECK(eval("A.Layer != 'F.Cu'", many));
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
    RuleItem missing = via(1);
    missing.hole = -1;
    CHECK(eval("A.Hole < 0mm", missing));
    CHECK_FALSE(eval("A.Hole < 0mm", t));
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
    RuleItem all_layers = pad(1, 0);  // on "*.Cu": also on the inner layers that the board doesn't have
    CHECK_FALSE(eval("A.existsOnLayer('In3?.Cu') || A.existsOnLayer('In29.Cu')", all_layers));
    all_layers.absent_inner = 1u << 29 | 1u << 30;
    CHECK(eval("A.existsOnLayer('In3?.Cu') && A.existsOnLayer('In29.Cu')", all_layers));
    CHECK_FALSE(eval("A.existsOnLayer('In28.Cu')", all_layers));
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
    RuleItem g;  // an item without net properties: Net is undefined
    g.type = RuleItemType::Graphic;
    CHECK_FALSE(evaluate(compile_condition("A.Net == 0"), w, g, nullptr, 0));
    g.net_props = true;  // ... unless it is KiCad 10's, a connected item type: no net, but a Net
    CHECK(evaluate(compile_condition("A.Net == 0"), w, g, nullptr, 0));
    CHECK(evaluate(compile_condition("A.NetName == ''"), w, g, nullptr, 0));
    CHECK(evaluate(compile_condition("A.NetClass == 'Default'"), w, g, nullptr, 0));
    CHECK_FALSE(evaluate(compile_condition("A.hasNetclass('Default')"), w, g, nullptr, 0));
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
    // Component_Class gives the full name of the footprint class.
    CHECK(eval("A.Component_Class == 'analog,power'", two));
    CHECK(eval("A.Component_Class == 'ANALOG,*'", two));
    CHECK_FALSE(eval("A.Component_Class == 'power'", two));
    CHECK(eval("A.Component_Class != 'power'", two));
    CHECK(eval("A.Component_Class == 'one'", one));
    CHECK(eval("A.Component_Class == ''", none));
    CHECK_FALSE(eval("A.Component_Class != ''", t));
    CHECK(eval("A.Component_Class == B.Component_Class", two, &two));
    CHECK(compile_condition("A.Component_Class == 'x'").uses_component_class);
}

TEST_CASE("component class assignments", "[dru]") {
    World w;
    auto assignment = [](const char* text) { return compile_condition(text, ConditionFor::Assignment); };
    // A class assignment knows these properties even without a source board.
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
    CHECK(compile_condition("A.Library_Link == 'x'").uses_source);
    CHECK(compile_condition("A.Orientation == 0 deg").uses_source);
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
        REQUIRE(f.errors.size() == 2);  // Both remaining ${VAR} tokens are unresolved.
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

TEST_CASE("'A' and 'B' as the argument of an area function are the items of the pair", "[dru][area]") {
    World w;
    RuleItem t = track(1, 0), z1 = track(2, 0), z2 = track(3, 0), f = track(0, 0), p = pad(1, 4);
    z1.type = z2.type = RuleItemType::Zone;
    z1.zone = 1;
    z2.zone = 2;
    f.type = RuleItemType::Footprint;
    f.footprint = 4;
    auto holds = [&](const std::string& cond, const RuleItem& a, const RuleItem* b, int layer = 0) {
        const Condition c = compile_condition(cond);
        REQUIRE(c.error.empty());
        REQUIRE(c.unsupported.empty());
        return evaluate(c, w, a, b, layer);
    };
    for (const char* fn : {"intersectsArea", "enclosedByArea", "intersectsKeepout", "insideArea"}) {
        INFO(fn);
        const std::string call = std::string(".") + fn;
        CHECK(holds("A" + call + "('B')", t, &z1));
        CHECK(holds("A" + call + "('B')", z1, &t));   // tried both ways round
        CHECK(holds("B" + call + "('A')", t, &z1));
        CHECK(holds("A" + call + "('B')", z1, &z2));
        CHECK_FALSE(holds("A" + call + "('B') && A.NetName == 'DM'", z1, &z2));  // which one is which counts
        CHECK_FALSE(holds("A" + call + "('A')", z1, &t));                        // the other item, or itself
        CHECK_FALSE(holds("A" + call + "('B')", t, &p));                         // not a zone
        CHECK_FALSE(holds("A" + call + "('B')", t, nullptr));                    // no other item
        CHECK_FALSE(holds("A" + call + "('B')", t, &z1, 3));                     // the world can't answer
    }
    for (const char* fn : {"intersectsCourtyard", "intersectsFrontCourtyard", "intersectsBackCourtyard", "insideCourtyard",
                           "insideFrontCourtyard", "insideBackCourtyard"}) {
        INFO(fn);
        const std::string call = std::string("A.") + fn;
        CHECK(holds(call + "('A')", f, nullptr));
        CHECK_FALSE(holds(call + "('B')", f, nullptr));
        CHECK_FALSE(holds(call + "('A')", p, nullptr));  // a pad isn't its footprint
        CHECK_FALSE(holds(call + "('B')", p, &t));
        CHECK_FALSE(holds(call + "('A')", z1, nullptr));
    }
    const Condition c = compile_condition("A.intersectsArea('A') || B.intersectsArea('B') || A.intersectsArea('a')");
    CHECK(c.area_item_calls == std::vector<AreaFn>{AreaFn::IntersectsArea});
    REQUIRE(c.area_calls.size() == 1);  // the lower case one is a name
    CHECK(c.area_calls[0].second == "a");
    CHECK(c.per_item);
}

TEST_CASE("the old names of the rule functions", "[dru][area]") {
    const std::pair<const char*, AreaFn> kOld[] = {{"insideArea", AreaFn::IntersectsKeepout},
                                                   {"insideCourtyard", AreaFn::IntersectsCourtyard},
                                                   {"insideFrontCourtyard", AreaFn::IntersectsFrontCourtyard},
                                                   {"insideBackCourtyard", AreaFn::IntersectsBackCourtyard}};
    for (const auto& [name, fn] : kOld) {
        INFO(name);
        const Condition c = compile_condition(std::string("A.") + name + "('x')");
        CHECK(c.unsupported.empty());
        REQUIRE(c.area_calls.size() == 1);
        CHECK(c.area_calls[0].first == fn);
    }
    World w;
    RuleItem a = track(1, 0), b = track(1, 0);
    a.group = 1;  // a group with no name, in 'Buck A'
    const Condition m = compile_condition("A.memberOf('Buck*')");
    CHECK(m.unsupported.empty());
    CHECK(m.uses_group);
    CHECK(m.per_item);
    CHECK(evaluate(m, w, a, nullptr, 0));
    CHECK_FALSE(evaluate(m, w, b, nullptr, 0));
    CHECK_FALSE(evaluate(compile_condition("A.memberOf('BUCK*')"), w, a, nullptr, 0));
    CHECK_FALSE(evaluate(compile_condition("B.memberOf('Buck*')"), w, a, nullptr, 0));
    // No name to look for: KiCad rejects the file (kicad-cli 10.0.9). It takes the last argument,
    // and a property has no text while the rule compiles.
    for (const auto& [bad, what] : {std::pair{"A.memberOf('')", "missing group name"}, {"A.memberOf()", "missing group name"},
                                    {"A.intersectsArea('')", "missing area name"}, {"A.enclosedByArea()", "missing area name"},
                                    {"A.insideArea()", "missing area name"}, {"A.intersectsKeepout('x','')", "missing area name"},
                                    {"A.intersectsArea(A.Reference)", "missing area name"}, {"A.insideCourtyard('')", "missing footprint name"},
                                    {"A.intersectsBackCourtyard(A.Reference)", "missing footprint name"},
                                    {"A.memberOfFootprint('')", "missing footprint name"}, {"A.memberOfFootprint()", "missing footprint name"},
                                    {"A.memberOfFootprint(A.Reference)", "missing footprint name"},
                                    {"A.memberOfFootprint('x','')", "missing footprint name"},
                                    {"A.fromTo(A.memberOfFootprint(''),'x')", "missing footprint name"},
                                    {"A.memberOfFootprint(foo)", "unrecognized item"},
                                    {"A.fromTo(A.intersectsArea(''),'x')", "missing area name"}, {"A.intersectsArea(foo)", "unrecognized item"}}) {
        INFO(bad);
        CHECK(compile_condition(bad).error.find(what) == 0);
    }
    // The six courtyard functions, and no other name of that form.
    for (const char* fn : {"intersectsCourtyard", "intersectsFrontCourtyard", "intersectsBackCourtyard", "insideCourtyard",
                           "insideFrontCourtyard", "insideBackCourtyard"}) {
        INFO(fn);
        CHECK(compile_condition(std::string("A.") + fn + "('')").error.find("missing footprint name") == 0);
        CHECK(compile_condition(std::string("A.") + fn + "('U1')").error.empty());
    }
    for (const char* bad : {"A.intersectsFooCourtyard('')", "A.intersectsFooCourtyard('U1')", "A.insideFooCourtyard()"}) {
        INFO(bad);
        CHECK(compile_condition(bad).error.find("unrecognized function") == 0);
    }
    for (const char* fine : {"A.intersectsArea('x','y')", "A.intersectsKeepout('','x')", "A.memberOfFootprint('','x')"}) {
        INFO(fine);
        const Condition c = compile_condition(fine);
        CHECK(c.error.empty());
        CHECK(c.unsupported.size() == 1);
    }
}

TEST_CASE("holds(): three-valued logic", "[dru]") {
    World w;
    RuleItem g = track(1, 0);  // an item with a net and a width that aren't known
    g.type = RuleItemType::Graphic;
    g.unknown = unknown::kNet | unknown::kWidth | unknown::kFootprint | unknown::kCourtyards | unknown::kEnclosed;
    auto t = [&](const std::string& e, const RuleItem& it) {
        const Condition c = compile_condition(e);
        INFO(e);
        REQUIRE(c.error.empty());
        REQUIRE(c.unsupported.empty());
        return holds(c, w, it, 0, Constraint::Assertion);
    };
    const std::string u = "A.Width > 1mm";
    CHECK(t(u, g) == Tri::Unknown);
    CHECK(t("!(" + u + ")", g) == Tri::Unknown);
    CHECK(t(u + " && 1", g) == Tri::Unknown);
    CHECK(t("1 && " + u, g) == Tri::Unknown);
    CHECK(t(u + " && 0", g) == Tri::False);  // whatever the width is
    CHECK(t("0 && " + u, g) == Tri::False);
    CHECK(t(u + " || 1", g) == Tri::True);
    CHECK(t("1 || " + u, g) == Tri::True);
    CHECK(t(u + " || 0", g) == Tri::Unknown);
    CHECK(t("0 || " + u, g) == Tri::Unknown);
    CHECK(t("A.Width + 1mm > 0mm", g) == Tri::Unknown);
    CHECK(t("A.Width == 1mm", g) == Tri::Unknown);
    CHECK(t("A.Width == A.Diameter", g) == Tri::False);  // undefined equals nothing
    CHECK(t("A.Diameter != A.Width", g) == Tri::False);
    for (const char* e : {"A.NetName == 'GND'", "A.NetClass == 'USB'", "A.Net == 1", "A.inDiffPair('*')", "AB.isCoupledDiffPair()", "A.hasNetclass('USB')",
                          "A.hasExactNetclass('USB')", "A.Reference == 'U1'", "A.memberOfFootprint('U1')", "A.memberOfGroup('*')",
                          "A.memberOfSheet('/')", "A.memberOfSheetOrChildren('/')", "A.enclosedByArea('zoneA')", "A.intersectsCourtyard('U1')",
                          "A.intersectsArea('unknown')"})
        CHECK(t(e, g) == Tri::Unknown);
    g.footprint = 0;
    CHECK(t("A.intersectsCourtyard('U1')", g) == Tri::True);  // a yes is sure
    g.connected = false;
    CHECK(t("A.NetName == 'GND'", g) == Tri::False);  // no net at all
    // With nothing unknown it is evaluate() for one item.
    const RuleItem k = track(1, 0);
    CHECK(t("A.Width == 0.2mm && A.NetName == 'GND'", k) == Tri::True);
    CHECK(t("A.Width > 0.2mm || !(A.NetName == 'GND')", k) == Tri::False);
    CHECK(t("A.isCoupledDiffPair()", track(2, 0)) == Tri::False);
    // An expression that wasn't compiled: a blank one holds, a malformed one can't be answered.
    CHECK(holds(Condition{}, w, k, 0, Constraint::Assertion) == Tri::True);
    CHECK(holds(compile_condition("A."), w, k, 0, Constraint::Assertion) == Tri::Unknown);
}

TEST_CASE("assertion constraints", "[dru]") {
    auto file = [](const std::string& c) { return parse_rule_file("(version 1) (rule r " + c + ")", {{"F.Cu"}, {"B.Cu"}}); };
    RuleFile f = file("(condition \"A.Type == 'Via'\") (constraint assertion \"A.Hole > 0.2mm\")");
    CHECK(f.errors.empty());
    REQUIRE(f.rules.size() == 1);
    CHECK(f.rules[0].applied());
    CHECK(f.rules[0].only_assertions());
    REQUIRE(f.rules[0].constraints.size() == 1);
    CHECK(f.rules[0].constraints[0].type == Constraint::Assertion);
    CHECK(constraint_name(Constraint::Assertion) == std::string("assertion"));
    REQUIRE(f.rules[0].constraints[0].test);
    CHECK(f.rules[0].constraints[0].test->text == "A.Hole > 0.2mm");
    CHECK_FALSE(file("(constraint assertion \"1\") (constraint clearance (min 1mm))").rules.at(0).only_assertions());
    CHECK_FALSE(DruRule{}.only_assertions());
    // A blank expression holds. A symbol will do for a string.
    CHECK(file("(constraint assertion \" \")").rules.at(0).applied());
    CHECK(file("(constraint assertion 1)").errors.size() == 1);
    // One number without units is an error in a condition, but not here: KiCad compiles the rule
    // conditions again with an error check (DRC_ENGINE::compileRules), and not the assertions.
    CHECK(file("(constraint assertion \"A.Width > 1\")").errors.empty());
    CHECK(file("(constraint assertion \"A.Width > 1\")").rules.at(0).applied());
    CHECK(file("(condition \"A.Width > 1\") (constraint assertion \"1\")").errors.size() == 1);
    // KiCad takes a file with these, and every item fails: HyperDRC doesn't apply the rule.
    for (const char* e : {"A.Hole >", "A.Bogus == 1", "A.bogus()", "A.NetName == '${X}'", "A.memberOfGroup('')"}) {
        INFO(e);
        const RuleFile g = file("(constraint assertion \"" + std::string(e) + "\")");
        CHECK(g.errors.empty());
        CHECK(g.rules.at(0).checked());
        CHECK_FALSE(g.rules.at(0).applied());
    }
    // Not one expression, or two assertions in one rule: KiCad rejects the file.
    CHECK(file("(constraint assertion \"1\") (constraint assertion \"2\")").errors.size() == 1);
    CHECK(file("(constraint assertion)").errors.size() == 1);
    CHECK(file("(constraint assertion (min 1mm))").errors.size() == 1);
    CHECK(file("(constraint assertion \"1\" \"2\")").errors.size() == 1);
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
    CHECK(compile_condition("A.intersectsArea('B')").uses_b);
    CHECK_FALSE(compile_condition("A.intersectsArea('A')").uses_b);
    // layer use is found in the compiled condition, whatever the spelling
    CHECK(compile_condition("L.layer == 'B.Cu'").uses_layer);
    CHECK(compile_condition("A.LAYER == 'B.Cu'").uses_layer);
    CHECK(compile_condition("A.existsOnLayer('In1.Cu')").uses_layer);
    CHECK_FALSE(compile_condition("A.NetName == 'Layer'").uses_layer);

    Condition u = compile_condition("A.fromTo('U1-*', 'U2-*') && A.Unknown_Property == 'x' && A.getField('g') == 'y' && A.memberOf('g')");
    CHECK(u.error.empty());
    CHECK(u.uses_footprint);
    CHECK(u.uses_group);
    REQUIRE(u.path_calls.size() == 1);
    REQUIRE(u.unsupported.size() == 1);
    CHECK_THAT(u.unsupported[0], ContainsSubstring("A.Unknown_Property"));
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
(rule uses_vars (condition "A.NetName == '${PROJECTNAME}'") (constraint clearance (min 1mm)))
)X";
    RuleFile f = parse_rule_file(text, kLayers);
    INFO((f.errors.empty() ? "" : f.errors[0]));
    // The parser sees the text after expansion. A remaining variable rejects the file.
    REQUIRE(f.errors.size() == 1);
    CHECK_THAT(f.errors.front(), ContainsSubstring("unresolved text variable"));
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
    CHECK(f.rules[7].constraints[0].disallow == (disallow::kTracks | disallow::kAnyVia));  // via: every kind of via
    CHECK(f.rules[7].applied());  // disallow and the area functions are both applied
    CHECK(f.rules[7].not_applied.empty());
    REQUIRE(f.rules[7].condition);
    REQUIRE(f.rules[7].condition->area_calls.size() == 1);
    CHECK(f.rules[7].condition->area_calls[0].first == AreaFn::IntersectsKeepout);
    CHECK(f.rules[7].condition->area_calls[0].second == "k");
    CHECK(f.rules[7].checked());
    CHECK(f.rules[8].applied());
    CHECK(f.rules[8].condition->path_calls == std::vector<FromTo>{{"b", "a"}});
    CHECK_THAT(f.rules[9].not_applied[0], ContainsSubstring("text variables"));
    CHECK(constraint_name(Constraint::HoleToHole) == std::string("hole_to_hole"));
    CHECK_FALSE(constraint_checked(Constraint::Other));
    CHECK(constraint_checked(Constraint::PhysicalClearance));
    CHECK(constraint_checked(Constraint::PhysicalHoleClearance));
    CHECK(constraint_checked(Constraint::Disallow));
    for (int c = 0; c <= static_cast<int>(Constraint::Other); ++c) CHECK(constraint_name(static_cast<Constraint>(c)) != nullptr);
}

TEST_CASE("The thermal spoke limit uses the signed integer prefix of a numeric token", "[dru][thermal]") {
    auto parse = [](const std::string& value) {
        return parse_rule_file("(version 1) (rule spokes (constraint min_resolved_spokes " + value + "))", kLayers);
    };
    const std::map<std::string, int> limits{
        {"4", 4}, {"4294967300", 4}, {"4294967297", 1}, {"-4294967295", 1}, {"0", 0},
        {"+3.9", 3}, {"1e2", 1}, {".5", 0}, {"-2.E-9", -2}, {"4e999", 4},
        {"9223372036854775808", -1}, {"-9223372036854775809", 0}};
    for (const auto& [text, expected] : limits) {
        CAPTURE(text);
        const auto file = parse(text);
        REQUIRE(file.errors.empty());
        CHECK(file.rules.at(0).constraints.at(0).min == expected);
    }
    for (const auto* text : {"", "3 4", "(min 3)", "\"3\"", "2mm", ".", "e1", "1e", "3E+", "--2", "2.3.4"}) {
        CAPTURE(text);
        CHECK_FALSE(parse(text).errors.empty());
    }
}

TEST_CASE("rule files: errors are reported, never thrown", "[dru]") {
    auto errors = [](const char* text) { return parse_rule_file(text, kLayers).errors; };
    CHECK(errors("(version 1)").empty());
    CHECK(errors("").empty());
    CHECK_THAT(errors("(rule a (constraint clearance (min 1mm)))")[0], ContainsSubstring("missing version"));
    CHECK_THAT(errors("(version)")[0], ContainsSubstring("missing version number"));
    CHECK_THAT(errors("(version foo)")[0], ContainsSubstring("missing version number"));
    CHECK_THAT(errors("(version \"1\")")[0], ContainsSubstring("missing version number"));
    CHECK_THAT(errors("(version 1e)")[0], ContainsSubstring("missing version number"));
    CHECK_THAT(errors("(version .)")[0], ContainsSubstring("missing version number"));
    CHECK_THAT(errors("(version 1 2)")[0], ContainsSubstring("missing version number"));
    // KiCad 10.0.9 accepts any unquoted DSN_NUMBER and reads its base-10 integer prefix via strtol.
    for (const auto& [txt, want] : std::vector<std::pair<const char*, int>>{
             {"(version 0)", 0},
             {"(version 2)", 2},
             {"(version 1.5)", 1},
             {"(version .5)", 0},
             {"(version 1e29)", 1},
             {"(version -1e29)", -1},
             {"(version 1e500)", 1},
             {"(version 2147483647)", INT_MAX},
             {"(version -2147483648)", INT_MIN},
             {"(version 99999999999999999999)", -1},
             {"(version -99999999999999999999)", 0},
         }) {
        const RuleFile rf = parse_rule_file(txt, kLayers);
        INFO(txt);
        CHECK(rf.errors.empty());
        CHECK(rf.version == want);
    }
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
    RuleFile f = parse_rule_file("(version 1) (rule a (constraint thermal_spoke_width (min 0.1mm)) (constraint hole (min 0.3mm)))", kLayers);
    CHECK(f.errors.empty());
    CHECK(f.rules[0].constraints[0].type == Constraint::Other);
    CHECK(f.rules[0].constraints[1].type == Constraint::HoleSize);
    // every disallow word
    RuleFile d = parse_rule_file(
        "(version 1) (rule a (constraint disallow track via through_via blind_via buried_via micro_via pad zone text graphic hole footprint))",
        kLayers);
    CHECK(d.rules[0].constraints[0].disallow == 0x7FF);
    // KiCad's DSNLEXER reads one line at a time, so a literal newline inside a quoted string fails.
    RuleFile s = parse_rule_file("(version 1)\n(rule \"a\n# b\" (constraint clearance (min 1mm)))", kLayers);
    CHECK_FALSE(s.errors.empty());
    RuleFile esc_nl = parse_rule_file("(version 1)\n(rule \"a\\\nb\" (constraint clearance (min 1mm)))", kLayers);
    CHECK_FALSE(esc_nl.errors.empty());
    RuleFile e = parse_rule_file("(version 1)\n(rule \"a\\\"#\" (constraint clearance (min 1mm)))", kLayers);
    CHECK(e.errors.empty());
    REQUIRE(e.rules.size() == 1);
    CHECK(e.rules[0].name == "a\"#");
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
    CHECK(w.rules[2].applied());
    CHECK(w.rules[2].constraints.front().type == Constraint::Length);
    CHECK(w.rules[2].constraints.front().opt == 43000000);
    CHECK(std::string(constraint_name(Constraint::Length)) == "length");
}

TEST_CASE("length: delay requires a separate calculation", "[dru][length]") {
    auto file = parse_rule_file(R"((version 1)
        (rule delay (constraint length (min 25ps) (opt 30000fs)))
        (rule long (constraint length (max 3000mm)))
        (rule shared (constraint length (max 5mm)) (constraint via_count (max 2)))
        (rule space (constraint length (min 2mil) (max 1in))))", kLayers);
    CHECK(file.errors.empty());
    REQUIRE(file.rules.size() == 4);
    CHECK_FALSE(file.rules[0].applied());
    CHECK(file.rules[1].applied());
    CHECK(file.rules[1].constraints.front().max == 2147483647);
    CHECK(file.rules[2].applied());
    CHECK(file.rules[3].applied());
    CHECK_FALSE(parse_rule_file("(version 1) (rule mixed (constraint length (min 2mm) (max 4ps)))", kLayers).errors.empty());
}

TEST_CASE("fromTo argument count matches KiCad 10.0.9", "[dru][length]") {
    // KiCad rejects fromTo() with 0 or 1 arguments, including nested calls.
    CHECK_THAT(compile_condition("A.fromTo()").error, ContainsSubstring("missing argument to fromTo()"));
    CHECK_THAT(compile_condition("A.fromTo('U1-1')").error, ContainsSubstring("missing argument to fromTo()"));
    CHECK_FALSE(parse_rule_file(R"X((version 1) (rule r (condition "A.fromTo()") (constraint length (min 1mm))))X", kLayers).errors.empty());
    CHECK_FALSE(parse_rule_file(R"X((version 1) (rule r (condition "A.fromTo('U1-1')") (constraint length (min 1mm))))X", kLayers).errors.empty());
    CHECK_FALSE(parse_rule_file(R"X((version 1) (rule r (condition "A.getField(A.fromTo('U1-1'))") (constraint length (min 1mm))))X", kLayers).errors.empty());

    // Two empty strings are accepted.
    const RuleFile empty_pair = parse_rule_file(R"X((version 1) (rule r (condition "A.fromTo('', '')") (constraint length (min 1mm))))X", kLayers);
    CHECK(empty_pair.errors.empty());
    REQUIRE(empty_pair.rules.size() == 1);
    CHECK(empty_pair.rules[0].applied());

    // Three arguments do not reject the rule file; HyperDRC marks only the rule not applied.
    const Condition three = compile_condition("A.fromTo('U1-1', 'U2-1', 'U3-1')");
    CHECK(three.error.empty());
    REQUIRE(three.unsupported.size() == 1);
    CHECK_THAT(three.unsupported[0], ContainsSubstring("fromTo() with 3 arguments"));
    const RuleFile extra = parse_rule_file(R"X((version 1) (rule r (condition "A.fromTo('U1-1', 'U2-1', 'U3-1')") (constraint length (min 1mm))))X", kLayers);
    CHECK(extra.errors.empty());
    REQUIRE(extra.rules.size() == 1);
    CHECK_FALSE(extra.rules[0].applied());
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
    items[items.size() - 2].type = RuleItemType::Zone;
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
        "B.memberOfFootprint('${Class:one}')", "A.intersectsArea('B')", "B.enclosedByArea('A')",
        "A.intersectsArea('A')", "A.intersectsCourtyard('B')", "B.insideFrontCourtyard('A')",
        "A.memberOf('Buck A*?')", "null == null", "'A' != 'a'", "0 / 0", "!0", "1 + 2 * 3 == 7",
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

TEST_CASE("division of NaN by zero still gives NaN in both evaluators", "[dru]") {
    World w;
    const auto a = track(0, 0);
    for (const char* text : {"0 / 0 / 0 > 0", "0 / 0 / 0 < 0", "A.Net / 0 / 0 > 0", "A.Net / 0 / 0 < 0"}) {
        CAPTURE(text);
        const auto c = compile_condition(text);
        REQUIRE(c.root);
        REQUIRE(c.unsupported.empty());
        CHECK_FALSE(evaluate(c, w, a, nullptr, 0));
        CHECK_FALSE(reference_condition(text, w, a, nullptr, 0, Constraint::Other, -1));
    }
}

TEST_CASE("unknown area answers follow Kleene three-valued logic in both evaluators", "[dru]") {
    World w;
    RuleItem a = track(1, 0);  // A.Net == 1 (true), A.Net == 2 (false)
    a.area_class = 0;
    a.cache_index = 0;
    std::vector<RuleItem> items{a};
    const std::string U = "A.intersectsArea('unknown')";
    const std::string T = "A.Net == 1";
    const std::string F = "A.Net == 2";
    const std::vector<std::pair<std::string, bool>> cases{
        {U, false},
        {"!(" + U + ")", false},
        {U + " || " + T, true},
        {T + " || " + U, true},
        {U + " || " + F, false},
        {F + " || " + U, false},
        {U + " || " + U, false},
        {U + " && " + T, false},
        {T + " && " + U, false},
        {U + " && " + F, false},
        {F + " && " + U, false},
        {U + " && " + U, false},
        {"!(" + U + " && " + F + ")", true},
        {"!(" + F + " && " + U + ")", true},
        {"!(" + U + " || " + F + ")", false},
        {"!(" + F + " || " + U + ")", false},
        {"!(" + U + " && " + T + ")", false},
        {"!(" + T + " && " + U + ")", false},
        {"(" + U + ") == 1", false},
        {"(" + U + ") != 1", false},
        {"(" + U + ") + 1 > 0", false},
    };
    for (const auto& [text, want] : cases) {
        CAPTURE(text);
        DruRule rule;
        const Condition& c = rule.condition.emplace(compile_condition(text));
        REQUIRE(c.root);
        REQUIRE(c.unsupported.empty());
        auto bindings = bind_rules(w, {&rule}, &rule, items, w.nets.size());
        CHECK(evaluate(c, w, a, nullptr, 0) == want);
        CHECK(matches(bindings.get(), 0, c, w, a, nullptr, 0, Constraint::Other) == want);
        CHECK(reference_condition(text, w, a, nullptr, 0, Constraint::Other, -1) == want);
        for (int side : {0, 1}) {
            const bool may = reference_condition(text, w, a, nullptr, 0, Constraint::Other, side);
            CHECK(may_hold(c, w, a, side, 0) == may);
            CHECK(possible(bindings.get(), 0, c, w, a, side, 0, Constraint::Other) == may);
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
    CHECK_FALSE(compile_condition("1 || A.fromTo('R1', 'R2', 'R3')").unsupported.empty());
    CHECK_FALSE(evaluate_number("0 / 0"));
}

TEST_CASE("Both rule evaluators keep NaN and the sign of a zero divisor", "[dru]") {
    World w;
    const auto a = track(0, 0);
    for (const auto* text : {"0 / 0 / 0 > 0", "0 / 0 / 0 < 0", "2 / (0 * -1) > 0", "-2 / 0 > 0"}) {
        CAPTURE(text);
        CHECK_FALSE(reference_condition(text, w, a, nullptr, 0, Constraint::Other, -1));
        CHECK_FALSE(evaluate(compile_condition(text), w, a, nullptr, 0));
        CHECK(evaluate_number(text) == 0);
    }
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

namespace {
std::string property_file(const char* path) {
    std::ifstream in(std::filesystem::path(HD_ROOT) / path);
    REQUIRE(in.good());
    std::ostringstream data;
    data << in.rdbuf();
    return data.str();
}
}  // namespace

TEST_CASE("The parser checks every registered property and alias", "[dru][properties]") {
    const auto catalog = parse_json(property_file("tools/kicad_properties.json"));
    const auto& entries = catalog.object.at("properties").array;
    REQUIRE(entries.size() == 263);
    // The same spelling can have an owner whose items are outside the checker.
    std::set<std::string> answered;
    for (const auto& entry : entries)
        if (entry.object.at("status").string == "answered") answered.insert(entry.object.at("name").string);
    REQUIRE(answered.size() == 119);
    World world;
    const RuleItem a = track(1, 0), b = via(2, 1);
    for (const auto& entry : entries) {
        std::string name = entry.object.at("name").string;
        CAPTURE(entry.object.at("class").string, name);
        const bool known = answered.count(name) != 0;
        std::replace(name.begin(), name.end(), ' ', '_');
        for (const auto* prefix : {"A.", "B."}) {
            const auto text = prefix + name + " == null";
            const auto condition = compile_condition(text);
            CHECK((condition.error.empty() && condition.unsupported.empty()) == known);
            if (known)
                CHECK(evaluate(condition, world, a, &b, 0, Constraint::Clearance) ==
                      reference_condition(text, world, a, &b, 0, Constraint::Clearance, -1));
        }
    }
    const auto file = parse_rule_file(R"((version 1)
        (rule x (condition "A.Backdrill_Mode == 'No backdrill'") (constraint disallow via)))", {{"F.Cu"}, {"B.Cu"}});
    REQUIRE(file.errors.empty());
    REQUIRE(file.rules.size() == 1);
    CHECK_FALSE(file.rules.front().applied());
    REQUIRE_FALSE(file.rules.front().not_applied.empty());
    CHECK_THAT(file.rules.front().not_applied[0], ContainsSubstring("Backdrill_Mode"));
}

TEST_CASE("Each property rule selects its own target", "[dru][properties]") {
    Board b = read_board(property_file("tests/kicad/rule_properties.kicad_pcb"));
    Rules r;
    std::vector<std::string> notes;
    load_project(std::filesystem::path(HD_ROOT) / "tests/kicad/rule_properties.kicad_pro", r, notes);
    r.custom = std::make_shared<RuleFile>(parse_rule_file(property_file("tests/kicad/rule_properties.kicad_dru"),
                                                          {{"F.Cu"}, {"B.Cu"}}, r.class_assignments.get(), b.disabled_layers, b.tech_layers));
    REQUIRE(custom_rules_complete(r));
    REQUIRE(r.custom->rules.size() == 119);
    const auto result = run_drc(b, r);
    std::map<int, int> count;
    for (const auto& v : result.violations) ++count[v.rule];
    for (std::size_t i = 0; i < r.custom->rules.size(); ++i) {
        CAPTURE(r.custom->rules[i].name);
        CHECK(count[static_cast<int>(i)] == 1);
    }
    CHECK(count[-1] == 15 + 14);  // dangling tracks and missing connections
    CHECK(result.violations.size() == r.custom->rules.size() + 15 + 14);
}

TEST_CASE("Property values use the source item and then its parent", "[dru][properties]") {
    Board b = read_board(R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal))
        (footprint X (layer F.Cu) (at 10 20 90) (locked yes) (attr smd)
            (solder_paste_margin -0.05) (solder_paste_margin_ratio 0.2) (clearance 0.2) (zone_connect 1)
            (pad "3" smd rect (at 1 0 90) (size 1 1) (layers F.Cu) (pinfunction " 1,2 mm ") (pintype "power_out"))
            (pad "4" smd rect (at 2 0 90) (size 1 1) (layers F.Cu) (clearance 0) (pintype "tri_state")))
        (segment (start 1 2) (end 2 3) (width 0.2) (layer F.Cu) (solder_mask_margin 0.1)
          (uuid "12e23ce1-0000-4000-a001-000000000001"))
        (group "g" (locked yes) (uuid "12e23ce1-0000-4000-a001-000000000002")
          (members "12e23ce1-0000-4000-a001-000000000001"))
        (via (at 2 3) (size 1) (drill 0.4) (free yes) (layers F.Cu B.Cu) (tenting front)
             (teardrops (curve_points 2)))
        (zone (layer F.Cu) (placement (enabled yes) (group "supply")) (keepout (pads not_allowed))
          (polygon (pts (xy 2 3) (xy 2 4) (xy 4 4))))
        (gr_rect (start 4 3) (end 1 2) (layer Edge.Cuts) (stroke (width 0.1) (type dot)))
        (gr_line (start 1 2) (end 3 4) (solder_mask_margin -0.1) (layer F.Cu) (width 0.1))
    ))");
    RuleItem a = pad(2, 0);
    a.board = &b;
    CHECK(eval("A.Pin_Name == 1.2mm && A.Pin_Type == 'Power out*'", a));
    CHECK_FALSE(eval("A.Pin_Type == 'power out*'", a));  // Matches uses case
    CHECK(eval("!A.Enable_Teardrops && A.Prefer_Zone_Connections && A.Allow_Teardrops_To_Span_Two_Tracks", a));
    b.pads[0].angle = -30;
    CHECK(eval("A.Orientation == 330deg", a));
    CHECK(eval("A.Locked && A.Clearance_Override == null && A.Solderpaste_Margin_Override == null", a));
    CHECK_FALSE(eval("A.Library_Description != ''", a));
    CHECK(eval("A.Footprint_Type == 'SMD' && A.Hole_Size_X == 0mm", a));
    CHECK(eval("AB.Size_X == 1mm && A.Size_Y == 1mm", a));
    a.index = 1;
    CHECK(eval("A.Clearance_Override == 0mm && A.Pin_Type == 'Tri-state'", a));
    b.pads[1].pin_type = "no_connect";
    CHECK(eval("A.Pin_Type == 'Unconnected'", a));
    a.type = RuleItemType::Footprint;
    CHECK(eval("A.Position_X == 10mm && A.Position_Y == 20mm && A.Orientation == 90deg", a));
    CHECK(eval("A.Solderpaste_Margin_Override == -0.05mm && A.Clearance_Override == 0.2mm", a));
    CHECK(eval("A.Solderpaste_Margin_Ratio_Override == 0.2 && A.Zone_Connection_Style == 'Thermal reliefs'", a));
    a = track(4, 0);
    a.board = &b;
    CHECK(eval("A.Locked && A.Soldermask_Margin_Override == 0.1mm", a));
    CHECK(eval("A.Net_Class == 'HS,Fast' && A.Net_Class != 'HS'", a));
    CHECK_FALSE(eval("A.Position_X != 0mm", a));  // replaced by Start X
    CHECK_FALSE(eval("A.Pin_Name != 'ABC'", a));
    CHECK(compile_condition("B.End_X == A.Origin_X").uses_source);
    CHECK_FALSE(compile_condition("A.Net_Class == 'HS'").uses_source);
    a.type = RuleItemType::Via;
    CHECK(eval("!A.Automatically_Update_Net && A.Front_tenting == 'Tented' && A.Back_tenting == 'From board stackup'", a));
    CHECK_FALSE(eval("A.Locked", a));
    CHECK(eval("A.Capping == 'Not capped' && A.Filling == 'Not filled'", a));
    CHECK(eval("A.Curved_Teardrops && !A.Prefer_Zone_Connections && !A.Allow_Teardrops_To_Span_Two_Tracks", a));
    a.type = RuleItemType::Zone;
    CHECK(eval("A.Enable && A.Source_Type == 'Group' && A.Source_Name == 'supply' && A.Keep_Out_Pads", a));
    CHECK_FALSE(eval("A.Thermal_Relief_Gap == 0.5mm", a));
    CHECK_FALSE(eval("A.Thermal_Relief_Spoke_Width == 0.5mm", a));
    a.type = RuleItemType::Graphic;
    CHECK(eval("A.Start_X == 1mm && A.Start_Y == 2mm && A.End_X == 3mm && A.End_Y == 4mm", a));
    CHECK(eval("!A.Soldermask && A.Soldermask_Margin_Override == -0.1mm && !A.Locked", a));
    a.edge = true;
    CHECK(eval("A.Shape == 'Segment' && A.Line_Width == 0mm && A.Height == 0mm", a));
    CHECK(eval("A.Start_X == 1mm && A.End_Y == 3mm && A.Line_Style == 'Dotted'", a));
    a.type = RuleItemType::Text;
    Text t;
    t.field = "Label";
    t.angle = 45;
    a.text = &t;
    CHECK(eval("A.Name == 'Label' && A.Orientation == 45deg && !A.Locked", a));
    t.kind = Text::Dimension;
    CHECK_FALSE(eval("A.Orientation == 45deg", a));
}

TEST_CASE("A failed zone thermal property read stops only that operand order", "[dru][properties]") {
    const Board b = read_board(property_file("tests/kicad/thermal_properties.kicad_pcb"));
    REQUIRE_FALSE(b.zones.empty());
    REQUIRE_FALSE(b.pads.empty());
    World w;
    RuleItem z, p = pad(1, 0);
    p.board = z.board = &b;
    z.type = RuleItemType::Zone;
    z.cache_index = 0;
    p.cache_index = 1;
    auto check = [&](std::string text, bool expected) {
        CAPTURE(text);
        DruRule rule;
        auto& c = rule.condition.emplace(compile_condition(text));
        REQUIRE(c.root);
        REQUIRE(c.unsupported.empty());
        auto bound = bind_rules(w, {&rule}, &rule, {z, p}, w.nets.size());
        CHECK(reference_condition(text, w, z, &p, 0, Constraint::Clearance, -1) == expected);
        CHECK(reference_condition(text, w, p, &z, 0, Constraint::Clearance, -1) == expected);
        CHECK(evaluate(c, w, z, &p, 0) == expected);
        CHECK(matches(bound.get(), 0, c, w, z, &p, 0, Constraint::Clearance) == expected);
        CHECK(matches(bound.get(), 0, c, w, p, &z, 0, Constraint::Clearance) == expected);
    };
    const std::string guard = "A.Type == 'Zone' && ";
    check(guard + "A.Thermal_Relief_Gap == null", false);
    check(guard + "A.Thermal_Relief_Spoke_Width != 0mm", false);
    check(guard + "!(A.Thermal_Relief_Gap == 0mm)", false);
    check(guard + "(A.Thermal_Relief_Gap == 0mm || A.Minimum_Width == 0.25mm)", false);
    check(guard + "(A.Minimum_Width == 0.25mm || A.Thermal_Relief_Gap == 0mm)", true);
    check("(A.Thermal_Relief_Gap == 0mm || B.Type == 'Pad')", false);
    check(guard + "!(0.5mm != A.Thermal_Relief_Spoke_Width)", false);
    check(guard + "!(0mm + A.Thermal_Relief_Gap > 1mm)", false);
    check(guard + "!(A.Thermal_Relief_Gap == null && B.Type == 'Pad')", false);
    check(guard + "((0 && A.Thermal_Relief_Gap == null) || B.Type == 'Pad')", true);
    check(guard + "((A.Thermal_Relief_Gap == 0mm || B.Type == 'Pad') && 1)", false);
    check(guard + "(B.Type == 'Pad' || A.Thermal_Relief_Gap == 0mm)", true);
    check("A.Thermal_Relief_Gap == null", true);  // The pad in the swapped order.
}

TEST_CASE("Zone thermal reads stop later fromTo calls but allow the swapped order", "[dru][properties]") {
    const Board b = read_board(property_file("tests/kicad/thermal_properties.kicad_pcb"));
    REQUIRE_FALSE(b.zones.empty());
    REQUIRE_FALSE(b.pads.empty());
    World w;
    PathChanges changes;
    changes.calls.emplace_back("J2", "J1");  // The second argument is the start pad.
    RuleItem z, p = pad(1, 0);
    p.board = z.board = &b;
    z.type = RuleItemType::Zone;
    z.cache_index = 0;
    p.cache_index = 1;
    p.paths = changes.calls;
    p.path_changes = &changes;
    auto check = [&](const std::string& text, bool expected, bool reached) {
        CAPTURE(text);
        DruRule rule;
        auto& c = rule.condition.emplace(compile_condition(text));
        REQUIRE(c.root);
        REQUIRE(c.unsupported.empty());
        changes.evaluated = false;
        auto bound = bind_rules(w, {&rule}, &rule, {z, p}, w.nets.size());
        CHECK_FALSE(changes.evaluated.load());
        for (auto first : {true, false}) {
            const RuleItem& a = first ? z : p;
            const RuleItem& other = first ? p : z;
            for (bool cached : {false, true}) {
                CAPTURE(first, cached);
                changes.evaluated = false;
                CHECK(matches(cached ? bound.get() : nullptr, 0, c, w, a, &other, 0, Constraint::MinSpokes) == expected);
                CHECK(changes.evaluated.load() == reached);
            }
        }
    };
    const std::string zone = "A.Type == 'Zone' && ";
    const std::string gap = "A.Thermal_Relief_Gap == null";
    const std::string path = "B.fromTo('J1', 'J2')";
    check(zone + gap + " && " + path, false, false);
    check(zone + "(" + gap + " || " + path + ")", false, false);
    check(zone + path + " && " + gap, false, true);
    check(zone + "(" + path + " || " + gap + ")", true, true);
    check(zone + "(1 || " + gap + ") && " + path, true, true);
    check(zone + "(1 || " + path + ") && " + gap, false, false);
    check(gap + " && A.fromTo('J1', 'J2')", true, true);
}

TEST_CASE("Rules use signed rectangle widths and the local corners of converted polygons", "[dru][properties]") {
    const Board b = read_board(property_file("tests/kicad/rule_rect_properties.kicad_pcb"));
    REQUIRE(b.graphics.size() == 10);
    RuleItem a;
    a.type = RuleItemType::Graphic;
    a.board = &b;
    a.index = 3;
    CHECK(eval("A.Position_X == 33.555635mm && A.Position_Y == 9.141421mm", a));
    a.index = 5;
    CHECK(eval("A.Position_X == 52.121320mm && A.Position_Y == 9.707106mm", a));
    // Two polygons close on an arc. The last starts and ends with an arc.
    a.index = 7;
    CHECK(eval("A.Position_X == 10mm && A.Position_Y == 5mm", a));
    a.index = 8;
    CHECK(eval("A.Position_X == 26mm && A.Position_Y == 5mm", a));
    a.index = 9;
    CHECK(eval("A.Position_X == 42mm && A.Position_Y == 5mm", a));
    Rules r;
    r.custom = std::make_shared<RuleFile>(parse_rule_file(property_file("tests/kicad/rule_rect_properties.kicad_dru"),
                                                          {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(custom_rules_complete(r));
    const auto result = run_drc(b, r);
    std::map<int, int> counts;
    for (const auto& v : result.violations) ++counts[v.rule];
    CHECK(counts[0] == 2);
    CHECK(counts[1] == 1);
    CHECK(counts[2] == 2);
    CHECK(result.violations.size() == 5);
}

TEST_CASE("Graphic arc rules use the ends that KiCad selects before placement", "[dru][properties]") {
    const Board b = read_board(property_file("tests/kicad/rule_arc_properties.kicad_pcb"));
    REQUIRE(b.graphics.size() == 15);
    RuleItem a;
    a.type = RuleItemType::Graphic;
    a.board = &b;
    for (std::size_t i = 0; i < 4; ++i) {
        CAPTURE(i);
        a.index = i;
        CHECK(eval("A.Start_X < A.End_X", a) == (i % 2 == 1));
        CHECK(eval("A.Center_X > A.End_X", a) == (i % 2 == 0));
        a.index = i + 6;
        CHECK(eval("A.Start_Y < A.End_Y", a) == (i % 2 == 0));
        CHECK(eval("A.Center_Y > A.End_Y", a) == (i % 2 == 1));
    }
    a.index = 4;
    CHECK(b.graphics[4].geom.pts.front().x == 43000000);  // The stored points keep file order.
    CHECK(eval("A.Start_X == 47.000001mm && A.End_X == 43mm && A.Radius == 2mm", a));
    a.index = 10;
    CHECK(eval("A.Position_X == 45.000001mm && A.Position_Y == 15.999997mm", a));
    CHECK(eval("A.Start_X == 46.732053mm && A.End_Y == 17mm && A.Radius == 2mm", a));

    Rules r;
    r.custom = std::make_shared<RuleFile>(parse_rule_file(property_file("tests/kicad/rule_arc_properties.kicad_dru"),
                                                          {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(custom_rules_complete(r));
    std::map<int, int> matches;
    const auto result = run_drc(b, r);
    REQUIRE(result.violations.size() == 11);
    for (const auto& v : result.violations) {
        REQUIRE(v.type == "items_not_allowed");
        REQUIRE(v.items.size() == 1);
        CHECK(v.items[0].kind == ItemKind::Graphic);
        matches[v.items[0].index] = v.rule;
    }
    const std::map<int, int> expected{{1, 0}, {3, 0}, {4, 1}, {5, 2}, {6, 3}, {8, 3},
                                      {10, 4}, {11, 5}, {12, 5}, {13, 6}, {14, 7}};
    CHECK(matches == expected);
}

TEST_CASE("A negative legacy graphic arc angle reverses the rule endpoints", "[dru][properties]") {
    const Board b = read_board(property_file("tests/kicad/rule_arc_legacy.kicad_pcb"));
    REQUIRE(b.graphics.size() == 8);
    RuleItem a;
    a.type = RuleItemType::Graphic;
    a.board = &b;
    CHECK(eval("A.Start_X == 7mm && A.End_Y == 7mm && A.Position_X == 5mm", a));
    a.index = 1;
    CHECK(eval("A.Start_Y == 3mm && A.End_X == 17mm && A.Radius == 2mm", a));
    a.index = 2;
    CHECK(eval("A.Shape == 'Arc' && A.Start_Y == 5mm && A.End_Y == 5.000349mm", a));
    a.index = 3;
    CHECK(eval("A.Shape == 'Arc' && A.Start_Y == 4.999651mm && A.End_Y == 5mm", a));
    for (std::size_t i = 2; i < 8; ++i) {
        CAPTURE(i);
        a.index = i;
        CHECK(eval("A.Shape == 'Arc' && A.Position_Y == 5mm && A.Radius == 2mm", a));
        if (i >= 4) CHECK(eval("A.Start_X == A.End_X && A.Start_Y == A.End_Y", a));
        // The 0.01 degree strokes round to a line. The smaller turns give
        // equal endpoints, so KiCad draws the same ring as for 360 degrees.
        const auto& parts = b.graphics[i].copper.parts;
        REQUIRE(parts.size() == 1);
        CHECK(parts.front().curved == (i >= 4));
    }
}

TEST_CASE("Clearance rules see outline segments and assertions see the original graphics", "[dru][properties]") {
    const Board b = read_board(property_file("tests/kicad/rule_edge_properties.kicad_pcb"));
    Rules r;
    std::vector<std::string> notes;
    load_project(std::filesystem::path(HD_ROOT) / "tests/kicad/rule_edge_properties.kicad_pro", r, notes);
    r.custom = std::make_shared<RuleFile>(parse_rule_file(property_file("tests/kicad/rule_edge_properties.kicad_dru"),
                                                          {{"F.Cu"}, {"B.Cu"}}, r.class_assignments.get(), b.disabled_layers, b.tech_layers));
    REQUIRE(custom_rules_complete(r));
    REQUIRE(r.custom->rules.size() == 15);
    const auto result = run_drc(b, r);
    CHECK(result.partial_rules.empty());
    std::map<int, int> count;
    for (const auto& v : result.violations) {
        ++count[v.rule];
        if (v.rule == 11) CHECK((v.pos.x == 11000001 && v.pos.y == 21000000));
        if (v.rule == 12) CHECK((v.pos.x == 27555635 && v.pos.y == 20141421));
        if (v.rule == 13) CHECK((v.pos.x == 35000000 && v.pos.y == 22999999));
        if (v.rule == 14) CHECK((v.pos.x == 50000000 && v.pos.y == 25000000));
    }
    for (int i = 0; i < 15; ++i) {
        CAPTURE(i);
        CHECK(count[i] == (i == 8 || i == 9 ? 0 : 1));
    }
    CHECK(count[-1] == 11 + 10);  // dangling tracks and missing connections
    CHECK(result.violations.size() == 9 + 4 + 11 + 10);
}

TEST_CASE("Dimension settings cannot use the saved gr_text values", "[dru][properties]") {
    const char* rules = R"((version 1)
        (rule one (condition "A.Text == '25'") (constraint text_height (min 1mm)))
        (rule two (condition "A.Orientation == 0deg") (constraint text_thickness (min 0.1mm)))
        (rule three (condition "A.Orientation == 0deg") (constraint disallow pad))
        (rule four (condition "A.Height == 1mm") (constraint text_thickness (min 0.1mm))))";
    Board b = read_board(property_file("tests/kicad/text_dims.kicad_pcb"));
    auto f = parse_board_rules(rules, b);
    REQUIRE(f.errors.empty());
    REQUIRE(f.rules.size() == 4);
    for (std::size_t i = 0; i < 2; ++i) {
        REQUIRE_FALSE(f.rules[i].not_applied.empty());
        CHECK_THAT(f.rules[i].not_applied.front(), ContainsSubstring("dimension settings"));
    }
    CHECK(f.rules[2].applied());
    CHECK(f.rules[3].applied());
    b.texts.clear();
    f = parse_board_rules(rules, b);
    for (const auto& rule : f.rules) CHECK(rule.applied());
}

TEST_CASE("Via protection defaults changed in KiCad 10", "[dru][properties]") {
    const auto board = read_board(R"((kicad_pcb (version 20250228)
        (layers (0 F.Cu signal) (2 B.Cu signal))
        (via micro locked (at 1 2) (size 1) (drill 0.4) (layers F.Cu B.Cu)
            (tenting front none back) (covering (front no)))))");
    RuleItem a;
    a.type = RuleItemType::Via;
    a.board = &board;
    REQUIRE(board.vias.size() == 1);
    CHECK(eval("A.Locked && A.Front_tenting == 'From board stackup' && A.Back_tenting == 'Tented'", a));
    CHECK(eval("A.Capping == 'From board stackup' && A.Filling == 'From board stackup'", a));
    CHECK(eval("A.Front_covering == 'Not covered' && A.Back_covering == 'From board stackup'", a));
    CHECK(eval("A.Front_plugging == 'From board stackup' && A.Back_plugging == 'From board stackup'", a));
}

TEST_CASE("Rule file acceptance matches KiCad 10.0.9 parser and LIBEVAL", "[dru]") {
    auto ok = [](const std::string& dru) {
        return parse_rule_file(dru, kLayers, nullptr, {}, {{"F.SilkS", "F.Silkscreen"}, {"Rescue", ""}}).errors.empty();
    };
    auto rule_ok = [&](const std::string& body) {
        return ok("(version 1)\n(rule t " + body + ")\n");
    };

    // Version statements: DSN_NUMBER (including signed and decimal), repeated versions.
    CHECK(ok("(version 1) (version 2)"));
    CHECK(ok("(version +1)"));
    CHECK(ok("(version 1.5)"));
    CHECK(ok("(version -1)"));
    CHECK_FALSE(ok("(version \"1\")"));
    CHECK_FALSE(ok("(version 1 2)"));
    CHECK_FALSE(ok("(\"version\" 1)"));
    CHECK_FALSE(ok("(version 1e)"));

    // Quotes, bars, comments and names.
    CHECK(ok("(version 1) (rule \"123\" (constraint clearance (min 1mm)))"));
    CHECK(ok("(version 1) (rule \"a|b\" (constraint clearance (min 1mm)))"));
    CHECK_FALSE(ok("(version 1) (rule 123 (constraint clearance (min 1mm)))"));
    CHECK_FALSE(ok("(version 1) (rule a|b (constraint clearance (min 1mm)))"));
    CHECK_FALSE(ok("(version 1) (\"rule\" a (constraint clearance (min 1mm)))"));
    CHECK_FALSE(ok("(version 1) (rule \"open)"));
    CHECK_FALSE(ok("(version 1) (rule a (constraint clearance (min 1mm))) # inline"));

    // Layers: Rescue, aliases, all-layer wildcard resets allow a second (layer ...).
    CHECK(rule_ok("(layer Rescue) (constraint clearance (min 1mm))"));
    CHECK(rule_ok("(layer F.Silkscreen) (constraint clearance (min 1mm))"));
    CHECK(rule_ok("(layer \"*\") (layer outer) (constraint clearance (min 1mm))"));
    CHECK(rule_ok("(layer \"*?*\") (layer inner) (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(layer \"outer\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(layer outer inner) (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(layer F.Cu|B.Cu) (constraint clearance (min 1mm))"));

    // Severities: unquoted keywords only; repeated severity keeps the last.
    CHECK(rule_ok("(severity warning) (severity exclusion) (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(severity \"warning\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(severity error extra) (constraint clearance (min 1mm))"));

    // Conditions: LIBEVAL tokenizer quirks, function preflight, text vars and repeats.
    CHECK(rule_ok("(condition \"\") (constraint clearance (min 1mm))"));
    CHECK(rule_ok("(condition \"A.Type == 'Track\") (constraint clearance (min 1mm))"));
    CHECK(rule_ok("(condition \"A.Type == 'a\\\\'b'\") (constraint clearance (min 1mm))"));
    CHECK(rule_ok("(condition \"A\") (constraint clearance (min 1mm))"));
    CHECK(rule_ok("(condition \"L.Width == 0mm\") (constraint clearance (min 1mm))"));
    CHECK(rule_ok("(condition \"A.existsOnLayer('')\") (constraint length (min 1mm))"));
    CHECK(rule_ok("(condition \"A.existsOnLayer(A.Width)\") (constraint length (min 1mm))"));
    CHECK(rule_ok("(condition \"A.fromTo('', '')\") (constraint length (min 1mm))"));
    CHECK(rule_ok("(condition \"A.isPlated('x')\") (constraint length (min 1mm))"));
    CHECK(rule_ok("(condition \"A.Parent == null\") (constraint length (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"A.NetName == '${COMMENT1}'\") (constraint length (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"A.NetName == '${FOO:BAR}'\") (constraint length (min 1mm))"));
    CHECK(rule_ok("(condition \"A.Bad\") (condition \"A.Locked\") (constraint clearance (min 1mm))"));
    CHECK(rule_ok("(condition \"A.Bad\") (condition \"\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"A.Width >\") (condition \"A.Locked\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"\") (condition \"A.Bad\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"A.Width\\t> 1mm\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"A.Width > 1mm;\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"true\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"isPlated()\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"A.Angle == 0deg\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"A.Priority == null\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"A.existsOnLayer()\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"A.fromTo()\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"A.fromTo('a')\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"A.hasNetclass()\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"A.intersectsArea()\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"A.NetName == '${COMMENT99}'\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition \"A.NetName == '${OPEN\") (constraint clearance (min 1mm))"));
    CHECK_FALSE(rule_ok("(condition 1) (constraint clearance (min 1mm))"));

    // Constraints: unchecked validation, aliases, units, domains, division by zero.
    CHECK(rule_ok("(constraint disallow)"));
    CHECK(rule_ok("(constraint disallow \"track\" via)"));
    CHECK(rule_ok("(constraint zone_connection \"solid\")"));
    CHECK(rule_ok("(constraint zone_connection thermal_reliefs)"));
    CHECK(rule_ok("(constraint zone_connection none)"));
    CHECK(rule_ok("(constraint min_resolved_spokes 3)"));
    CHECK_FALSE(rule_ok("(constraint min_resolved_spokes \"3\")"));
    const auto spokes = parse_rule_file("(version 1.5) (rule four (constraint min_resolved_spokes 4294967300))"
                                        " (rule one (constraint min_resolved_spokes 1e2))", kLayers);
    REQUIRE(spokes.errors.empty());
    CHECK(spokes.version == 1);
    REQUIRE(spokes.rules.size() == 2);
    CHECK(spokes.rules[0].constraints.at(0).min == 4);
    CHECK(spokes.rules[1].constraints.at(0).min == 1);
    CHECK(rule_ok("(constraint assertion \"x +\")"));
    CHECK(rule_ok("(constraint skew (within_diff_pairs) (max 2ps))"));
    CHECK(rule_ok("(constraint length (min 3fs) (max 10ps))"));
    CHECK(rule_ok("(constraint length (min 'text') (max 1mm))"));
    CHECK(rule_ok("(constraint length (min !1mm) (max 1mm))"));
    const auto mixed = parse_rule_file("(version 1) (rule a (constraint track_width (min 1fs + 0.1mm)))", kLayers);
    REQUIRE(mixed.errors.empty());
    CHECK(mixed.rules.at(0).constraints.at(0).min == 101000);
    CHECK(rule_ok("(constraint track_width (min 1deg))"));
    CHECK(rule_ok("(constraint track_width (min 2 * 3))"));
    CHECK(rule_ok("(constraint track_width (min -1))"));
    CHECK(rule_ok("(constraint track_width (min 1mm / 0))"));
    CHECK(rule_ok("(constraint track_width (min 0mm / 0))"));
    CHECK(rule_ok("(constraint track_width (min (0.1mm + 0.2mm) * 2))"));
    CHECK(rule_ok("(constraint track_width (min \"0.42mm\"))"));
    CHECK(rule_ok("(constraint via_count (max 3))"));
    CHECK_FALSE(rule_ok("(constraint \"length\" (min 1mm))"));
    CHECK_FALSE(rule_ok("(constraint line_width (min 1mm))"));
    CHECK_FALSE(rule_ok("(constraint hole (min 0.2mm)) (constraint hole_size (min 0.3mm))"));
    CHECK_FALSE(rule_ok("(constraint physical_clearance (min 0.1mm)) (constraint mechanical_clearance (min 0.2mm))"));
    CHECK_FALSE(rule_ok("(constraint zone_connection thermal)"));
    CHECK_FALSE(rule_ok("(constraint zone_connection solid extra)"));
    CHECK_FALSE(rule_ok("(constraint min_resolved_spokes 2mm)"));
    CHECK_FALSE(rule_ok("(constraint assertion 2)"));
    CHECK_FALSE(rule_ok("(constraint length (within_diff_pairs))"));
    CHECK_FALSE(rule_ok("(constraint length (min 1mm) (max 2ps))"));
    CHECK_FALSE(rule_ok("(constraint length (min 1mm < 2mm) (max 1mm))"));
    CHECK_FALSE(rule_ok("(constraint track_angle (min 'text') (max 90))"));
    CHECK_FALSE(rule_ok("(constraint track_width (min 1fs))"));
    CHECK_FALSE(rule_ok("(constraint track_width (min 0.1mm + 1fs))"));
    CHECK_FALSE(rule_ok("(constraint track_width (min +1))"));
    CHECK_FALSE(rule_ok("(constraint via_count (max 1mm))"));
    CHECK_FALSE(rule_ok("(constraint track_width (min '${UNKNOWN}'))"));

    // Verify numeric evaluation of division by zero and expression limits.
    RuleFile f = parse_rule_file(
        "(version 1) (rule a (constraint track_width (min (0.1mm + 0.2mm) * 2) (max 1mm / 0)))"
        "(rule b (constraint track_width (min 0mm / 0)))"
        "(rule c (constraint track_angle (max 2 / 0)))", kLayers);
    REQUIRE(f.errors.empty());
    CHECK(*f.rules[0].constraints[0].min == 600000);
    CHECK(*f.rules[0].constraints[0].max == static_cast<double>(std::numeric_limits<int>::min()));
    CHECK(*f.rules[1].constraints[0].min == static_cast<double>(std::numeric_limits<int>::min()));
    CHECK(f.rules[2].constraints[0].max == std::numeric_limits<int>::min());

    // (severity exclusion) falls back to the board default severity, and max wins over min for track_width.
    Board b = read_board(R"((kicad_pcb (version 20241229) (layers (0 F.Cu signal) (2 B.Cu signal))
        (net 0 "") (net 1 "N1")
        (gr_rect (start 0 0) (end 20 20) (stroke (width 0.05)) (layer "Edge.Cuts"))
        (segment (start 2 3) (end 6 3) (width 0.2) (layer "F.Cu") (net 1))))");
    Rules r;
    r.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1)\n"
        "(rule base (layer F.Cu) (constraint track_width (min 0.35mm)))\n"
        "(rule excl (layer F.Cu) (severity exclusion) (constraint track_width (max 0.1mm)))\n",
        {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(r.custom->errors.empty());
    const DrcResult res = run_drc(b, r, {1});
    REQUIRE(res.violations.size() == 2);
    CHECK(count_by_type(res).at(vt::kTrackDangling) == 1);
    const auto width = std::find_if(res.violations.begin(), res.violations.end(),
                                    [](const Violation& v) { return v.type == vt::kTrackWidth; });
    REQUIRE(width != res.violations.end());
    CHECK(width->severity == "error");
    CHECK(width->excluded());
    CHECK(width->required == 100000);
}

TEST_CASE("KiCad checks the argument stack for each call", "[dru]") {
    std::string args = "'G'";
    for (int i = 1; i < 100; ++i) args += ",'G'";
    const std::string full = "A.memberOfGroup(" + args + ")";
    CHECK(compile_condition(full + " || " + full).error.empty());
    CHECK_FALSE(compile_condition("A.memberOfGroup(" + args + ",'G')").error.empty());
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

TEST_CASE("fromTo tests the selected item and the ordered pair of patterns", "[dru]") {
    World w;
    auto a = track(1, 0), b = track(1, 0);
    auto c = compile_condition("B.FROMTO('U1-*', 'J?') && A.Width == 0.2mm");
    REQUIRE(c.error.empty());
    CHECK(c.unsupported.empty());
    CHECK(c.per_item);
    CHECK(c.uses_b);
    // LIBEVAL runs the second argument first. J? supplies the starts.
    REQUIRE(c.path_calls == std::vector<FromTo>{{"J?", "U1-*"}});
    b.paths = c.path_calls;
    CHECK(evaluate(c, w, a, &b, 0));
    CHECK(evaluate(c, w, b, &a, 0));
    CHECK_FALSE(evaluate(c, w, b, nullptr, 0));
    CHECK_FALSE(evaluate(compile_condition("A.fromTo('J?', 'U1-*')"), w, b, nullptr, 0));
    CHECK(evaluate(compile_condition("!A.fromTo('U1-*', 'J?')"), w, a, nullptr, 0));
    CHECK_FALSE(compile_condition("A.fromTo(1,'J1')").error.empty());  // comma is the decimal separator
    CHECK_FALSE(compile_condition("A.fromTo()").error.empty());
    CHECK_FALSE(compile_condition("A.fromTo('U1')").error.empty());
    CHECK(compile_condition("A.fromTo('U1','')").error.empty());
    for (const char* text : {"A.fromTo('a','b','c')", "A.fromTo('J1',1mm)", "A.fromTo('U1',B.Reference)"}) {
        CAPTURE(text);
        CHECK(compile_condition(text).unsupported.size() == 1);
    }
}

TEST_CASE("skew: parsing, options, and fail-closed time limits", "[dru][skew]") {
    CHECK(std::string(constraint_name(Constraint::Skew)) == "skew");
    CHECK(constraint_checked(Constraint::Skew));
    auto file = parse_rule_file(R"rules((version 1)
        (rule bus (constraint skew (min 0.2mm) (opt 0.5mm) (max 1mm)))
        (rule dp (constraint skew (max 0.1mm) (within_diff_pairs)))
        (rule both (constraint length (min 5mm) (max 10mm)) (constraint skew (max 0.5mm) (within_diff_pairs)))
        (rule delay_ps (constraint skew (max 5ps)))
        (rule delay_fs (constraint skew (min 500fs) (within_diff_pairs)))
        (rule huge (constraint skew (max 3000mm)))
        (rule with_via (constraint skew (max 1mm)) (constraint via_count (max 2)))
        (rule fromto_skew (condition "A.fromTo('U1-1','U2-1')") (constraint skew (max 1mm))))rules", kLayers);
    CHECK(file.errors.empty());
    REQUIRE(file.rules.size() == 8);
    CHECK(file.rules[0].applied());
    CHECK_FALSE(file.rules[0].constraints[0].within_diff_pairs);
    CHECK(file.rules[0].constraints[0].min == 200000);
    CHECK(file.rules[0].constraints[0].opt == 500000);
    CHECK(file.rules[0].constraints[0].max == 1000000);
    CHECK(file.rules[1].applied());
    CHECK(file.rules[1].constraints[0].within_diff_pairs);
    CHECK(file.rules[2].applied());
    CHECK_FALSE(file.rules[3].applied());
    CHECK_FALSE(file.rules[4].applied());
    CHECK(file.rules[5].applied());
    CHECK(file.rules[5].constraints.front().max == 2147483647);
    CHECK(file.rules[6].applied());
    CHECK(file.rules[7].applied());
    CHECK_FALSE(parse_rule_file("(version 1) (rule m (constraint skew (min 1mm) (max 5ps)))", kLayers).errors.empty());
    CHECK_FALSE(parse_rule_file("(version 1) (rule bad (constraint clearance (min 0.2mm) (within_diff_pairs)))", kLayers).errors.empty());
    CHECK_FALSE(parse_rule_file("(version 1) (rule extra (constraint skew (within_diff_pairs yes)))", kLayers).errors.empty());
}

TEST_CASE("failed thermal property read on a zone aborts in both evaluators", "[dru]") {
    Board b;
    Zone z;
    z.thermal_gap = 500000;
    z.thermal_width = 400000;
    b.zones.push_back(z);
    World w;
    RuleItem zone_item;
    zone_item.type = RuleItemType::Zone;
    zone_item.board = &b;
    zone_item.index = 0;
    for (const char* text : {
             "!(A.Thermal_Relief_Gap == 0.5mm)",
             "A.Thermal_Relief_Gap != 0.5mm",
             "A.Thermal_Relief_Gap == 0.5mm || 1",
             "!(A.Thermal_Relief_Spoke_Width == 0.4mm)",
         }) {
        CAPTURE(text);
        const auto c = compile_condition(text);
        REQUIRE(c.root);
        CHECK_FALSE(evaluate(c, w, zone_item, nullptr, 0));
        CHECK_FALSE(reference_condition(text, w, zone_item, nullptr, 0, Constraint::Other, -1));
    }
}

TEST_CASE("solder mask constraints parse and validate units", "[dru][mask]") {
    CHECK(std::string(constraint_name(Constraint::SolderMaskExpansion)) == "solder_mask_expansion");
    CHECK(std::string(constraint_name(Constraint::BridgedMask)) == "bridged_mask");
    CHECK(std::string(constraint_name(Constraint::SolderMaskSliver)) == "solder_mask_sliver");
    CHECK(constraint_checked(Constraint::SolderMaskExpansion));
    CHECK(constraint_checked(Constraint::BridgedMask));
    CHECK(constraint_checked(Constraint::SolderMaskSliver));

    const std::vector<std::pair<std::string, std::string>> other = {{"F.Mask", ""}, {"B.Mask", ""}};
    RuleFile ok = parse_rule_file(
        "(version 1)\n"
        "(rule exp (layer \"F.Mask\") (constraint solder_mask_expansion (opt 0.15mm)))\n"
        "(rule bm (layer \"*.Mask\") (severity ignore) (constraint bridged_mask))\n"
        "(rule bm_num (constraint bridged_mask (min 1)))\n"
        "(rule slv (constraint solder_mask_sliver (min 0.1mm)))\n",
        kLayers, nullptr, {}, other);
    REQUIRE(ok.errors.empty());
    REQUIRE(ok.rules.size() == 4);
    for (const auto& r : ok.rules) {
        CHECK(r.checked());
        CHECK(r.applied());
    }
    CHECK(ok.rules[0].constraints[0].type == Constraint::SolderMaskExpansion);
    CHECK(ok.rules[0].constraints[0].opt == 150000);
    CHECK(ok.rules[1].constraints[0].type == Constraint::BridgedMask);
    CHECK(ok.rules[2].constraints[0].min == 1);
    CHECK(ok.rules[3].constraints[0].type == Constraint::SolderMaskSliver);
    CHECK(ok.rules[3].constraints[0].min == 100000);

    // Distance constraints require units; bridged_mask rejects units.
    CHECK_THAT(parse_rule_file("(version 1) (rule a (constraint solder_mask_expansion (opt 0.2)))", kLayers).errors.at(0),
               ContainsSubstring("missing units"));
    CHECK_THAT(parse_rule_file("(version 1) (rule a (constraint solder_mask_sliver (min 0.2)))", kLayers).errors.at(0),
               ContainsSubstring("missing units"));
    CHECK_THAT(parse_rule_file("(version 1) (rule a (constraint bridged_mask (min 1mm)))", kLayers).errors.at(0),
               ContainsSubstring("bridged_mask takes no units"));

    // Area conditions on solder mask rules fail closed (not applied).
    RuleFile area = parse_rule_file(
        "(version 1)\n"
        "(rule a (condition \"A.intersectsArea('Z')\") (constraint solder_mask_expansion (opt 0.2mm)))\n"
        "(rule b (condition \"A.intersectsArea('Z')\") (severity ignore) (constraint bridged_mask))\n",
        kLayers, nullptr, {}, other);
    REQUIRE(area.errors.empty());
    REQUIRE(area.rules.size() == 2);
    CHECK_FALSE(area.rules[0].applied());
    CHECK_FALSE(area.rules[1].applied());
}

TEST_CASE("source properties stop at stale parents, groups and source indices", "[dru][bounds]") {
    Board b;
    b.tracks.emplace_back().group = 0;
    b.groups.resize(2);
    b.groups[0].parent = 1;
    b.groups[1].locked = true;
    RuleItem item = track(1, 0);
    item.board = &b;
    CHECK(eval("A.Locked", item));
    b.groups.pop_back();
    CHECK_FALSE(eval("A.Locked", item));
    b.groups.clear();
    CHECK_FALSE(eval("A.Locked", item));
    b.tracks[0].locked = true;
    CHECK(eval("A.Locked", item));

    b.zones.emplace_back().footprint = 0;
    item.type = RuleItemType::Zone;
    item.footprint = 0;
    CHECK(eval("A.Position_X == 0mm", item));
    b.zones.clear();
    CHECK_FALSE(eval("A.Position_X == 0mm", item));
    item.index = 1;
    for (auto kind : {RuleItemType::Track, RuleItemType::Via, RuleItemType::Pad, RuleItemType::Graphic}) {
        item.type = kind;
        CHECK_FALSE(eval("A.Locked", item));
    }
}
