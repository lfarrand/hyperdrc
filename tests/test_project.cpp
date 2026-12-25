// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>

#include "fixtures.hpp"
#include "hd/dru.hpp"
#include "hd/project.hpp"

using namespace hd;
using Catch::Matchers::ContainsSubstring;

namespace {
bool has(const std::vector<std::string>& v, const std::string& s) {
    return std::any_of(v.begin(), v.end(), [&](const std::string& n) { return n.find(s) != std::string::npos; });
}
}  // namespace

TEST_CASE("project rules and KiCad 9 net classes", "[project]") {
    const char* kicad9 = R"({
      "board": {"design_settings": {"rules": {
        "min_clearance": 0.1, "min_track_width": 0.0969, "min_via_diameter": 0.45,
        "min_through_hole_diameter": 0.2, "min_via_annular_width": 0.125, "min_hole_to_hole": 0.25,
        "min_hole_clearance": 0.22, "min_copper_edge_clearance": 0.3, "max_error": 0.005,
        "min_text_height": "bogus"},
        "rule_severities": {"clearance": "warning", "hole_to_hole": "ignore", "track_width": "loud", "x": 1}}},
      "net_settings": {
        "classes": [
          {"name": "Default", "clearance": 0.15, "diff_pair_gap": 0.1, "priority": 2147483647},
          {"name": "HV", "clearance": 1.0, "diff_pair_gap": 0.5, "priority": 0},
          {"name": "Diff", "priority": 1},
          {"name": "Neg", "clearance": -1, "priority": -5},
          {"clearance": 0.3},
          {"name": "", "clearance": 0.3}
        ],
        "netclass_assignments": {"MAINS": ["HV"], "USB_DP": "Diff", "X": ["Ghost"], "Y": 5},
        "netclass_patterns": [
          {"netclass": "HV", "pattern": "*_HV"}, {"netclass": "Diff", "pattern": "in\\d+"},
          {"netclass": "Phantom", "pattern": "P*"}, {"netclass": "HV"}, {"pattern": "x"}, {"netclass": "HV", "pattern": ""}
        ]
      }
    })";
    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(kicad9), r, notes);
    CHECK(r.min_clearance == 100000);
    CHECK(r.min_track_width == 96900);
    CHECK(r.min_via_diameter == 450000);
    CHECK(r.min_drill == 200000);
    CHECK(r.min_annular == 125000);
    CHECK(r.hole_to_hole == 250000);
    CHECK(r.hole_clearance == 220000);
    CHECK(r.edge_clearance == 300000);
    CHECK(r.clearance == 150000);
    CHECK(r.severity("clearance") == "warning");
    CHECK(r.severity("hole_to_hole") == "ignore");
    CHECK(r.severity("track_width") == "error");  // unknown values are ignored
    CHECK(r.severities.size() == 2);
    REQUIRE(r.classes.size() == 3);
    CHECK(*r.classes["HV"].clearance == 1000000);
    CHECK(*r.classes["HV"].diff_pair_gap == 500000);
    CHECK(*r.default_diff_pair_gap == 100000);
    CHECK(r.classes["HV"].priority == 0);
    CHECK_FALSE(r.classes["Diff"].clearance.has_value());
    CHECK_FALSE(r.classes["Neg"].clearance.has_value());  // negative values are ignored
    CHECK(r.classes["Neg"].priority == 3);                // so is a negative priority: list order
    CHECK(r.patterns.size() == 3);
    CHECK(r.clearance_for("MAINS") == 1000000);
    CHECK(r.clearance_for("USB_DP") == 150000);
    CHECK(r.clearance_for("PSU_HV") == 1000000);
    CHECK(r.clearance_for("X") == 150000);
    CHECK(has(notes, "net class Ghost is assigned but not defined"));
    CHECK(has(notes, "net class Phantom is assigned but not defined"));
}

TEST_CASE("KiCad 6/7 projects list members inside each class", "[project]") {
    const char* kicad6 = R"({"net_settings": {"classes": [
        {"name": "Default", "clearance": 0.2, "nets": ["GND"]},
        {"name": "Power", "clearance": 0.3, "nets": ["+5V", 7]}]}})";
    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(kicad6), r, notes);
    CHECK(r.clearance_for("+5V") == 300000);
    CHECK(r.clearance_for("GND") == 200000);
    CHECK(r.classes["Power"].priority == 1);
    CHECK(notes.empty());
}

TEST_CASE("projects without the sections leave the defaults", "[project]") {
    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(R"({"board": {}, "meta": {"version": 1}})"), r, notes);
    apply_project(parse_json(R"({"net_settings": {"classes": {}, "netclass_assignments": [], "netclass_patterns": {}}})"), r, notes);
    apply_project(parse_json("[]"), r, notes);
    Rules d;
    CHECK(r.clearance == d.clearance);
    CHECK(r.edge_clearance == d.edge_clearance);
    CHECK(r.classes.empty());
}

TEST_CASE("load_project reads files and names them in errors", "[project]") {
    auto good = hd::test::write_tmp("p.kicad_pro", R"({"net_settings": {"classes": [{"name": "Default", "clearance": 0.3}]}})");
    Rules r;
    std::vector<std::string> notes;
    load_project(good, r, notes);
    CHECK(r.clearance == 300000);
    auto bad = hd::test::write_tmp("bad.kicad_pro", "{\"x\": ");
    CHECK_THROWS_WITH(load_project(bad, r, notes), ContainsSubstring("bad.kicad_pro: JSON offset"));
    CHECK_THROWS_WITH(load_project(hd::test::tmp_dir() / "none.kicad_pro", r, notes), ContainsSubstring("cannot open"));
    CHECK(project_for("dir/board.kicad_pcb") == std::filesystem::path("dir/board.kicad_pro"));
}

TEST_CASE("the project's max error, and KiCad's default outside 0.1 um to 1 mm", "[project]") {
    auto max_error = [](const std::string& mm) {
        Rules r;
        std::vector<std::string> notes;
        apply_project(parse_json(R"({"board": {"design_settings": {"rules": {"max_error": )" + mm + "}}}}"), r, notes);
        return r.max_error;
    };
    CHECK(Rules{}.max_error == 5000);
    CHECK(max_error("0.02") == 20000);
    CHECK(max_error("0.0001") == 100);
    CHECK(max_error("1") == 1000000);
    CHECK(max_error("0.00005") == 5000);
    CHECK(max_error("1.1") == 5000);
    CHECK(max_error("\"x\"") == 5000);
}

TEST_CASE("severities default as in KiCad, and the KiCad 6 hole_near_hole key is read", "[project]") {
    Rules r;
    CHECK(r.severity("hole_to_hole") == "warning");
    CHECK(r.severity("holes_co_located") == "warning");
    CHECK(r.severity("clearance") == "error");
    std::vector<std::string> notes;
    Rules legacy;
    apply_project(parse_json(R"({"board": {"design_settings": {"rule_severities": {"hole_near_hole": "error"}}}})"), legacy, notes);
    CHECK(legacy.severity("hole_to_hole") == "error");
    Rules both;
    apply_project(parse_json(R"({"board": {"design_settings": {"rule_severities": {"hole_near_hole": "error", "hole_to_hole": "ignore"}}}})"),
                  both, notes);
    CHECK(both.severity("hole_to_hole") == "ignore");
    Rules bad;
    apply_project(parse_json(R"({"board": {"design_settings": {"rule_severities": {"hole_near_hole": "loud"}}}})"), bad, notes);
    CHECK(bad.severity("hole_to_hole") == "warning");
    Rules notstr;
    apply_project(parse_json(R"({"board": {"design_settings": {"rule_severities": {"hole_near_hole": 3}}}})"), notstr, notes);
    CHECK(notstr.severity("hole_to_hole") == "warning");
}

namespace {
// The project's assignments from the JSON text of component_class_settings.
std::shared_ptr<const ClassAssignments> assignments(const std::string& settings, std::vector<std::string>* notes = nullptr) {
    Rules r;
    std::vector<std::string> n;
    apply_project(parse_json("{\"component_class_settings\": " + settings + "}"), r, n);
    if (notes) *notes = n;
    return r.class_assignments;
}

// One assignment with these conditions: the expression HyperDRC compiles ("-": it always applies).
std::string expression(const std::string& conditions, const std::string& op = "ALL") {
    auto a = assignments(R"({"assignments": [{"component_class": "c", "conditions_operator": ")" + op + R"(", "conditions": )" + conditions + "}]}");
    REQUIRE(a);
    INFO(a->unknown);
    REQUIRE(a->unknown.empty());
    REQUIRE(a->list.size() == 1);
    CHECK(a->list[0].component_class == "c");
    return a->list[0].condition ? a->list[0].condition->text : "-";
}

// Why HyperDRC can't tell what one assignment does.
std::string unknown(const std::string& assignment) {
    auto a = assignments(R"({"assignments": [)" + assignment + "]}");
    REQUIRE(a);
    return a->unknown;
}
}  // namespace

TEST_CASE("component class assignments become KiCad's rule expressions", "[project]") {
    CHECK(expression("null") == "-");
    CHECK(expression("{}") == "-");
    CHECK(expression(R"({"REFERENCE": {"primary": " R1, R2,"}})") == "( A.Reference == 'R1' || A.Reference == ' R2' || A.Reference == '' )");
    CHECK(expression(R"({"REFERENCE": {"primary": " "}})") == "-");
    CHECK(expression(R"({"FOOTPRINT": {"primary": " L:x "}})") == "( A.Library_Link == 'L:x' )");
    CHECK(expression(R"({"FOOTPRINT": null})") == "-");
    CHECK(expression(R"({"SIDE": {"primary": "Any"}})") == "-");
    CHECK(expression(R"({"SIDE": {"primary": "Front"}})") == "( A.Layer == 'F.Cu' )");
    CHECK(expression(R"({"SIDE": {"primary": "Back"}})") == "( A.Layer == 'B.Cu' )");
    CHECK(expression(R"({"SIDE": {}})") == "( A.Layer == 'B.Cu' )");
    CHECK(expression(R"({"ROTATION": {"primary": " -90 "}})") == "( A.Orientation == -90 deg )");
    for (const char* none : {"Any", "", "4.5", "x", "9 0", "99999999999", "999999999999999999999999"})
        CHECK(expression(std::string(R"({"ROTATION": {"primary": ")") + none + "\"}}") == "-");
    CHECK(expression(R"({"CUSTOM": {"primary": " A.Type == 'Footprint' "}})") == "( A.Type == 'Footprint' )");
    CHECK(expression(R"({"CUSTOM": {}})") == "-");
    CHECK(expression(R"({"SHEET_NAME": {"primary": " /power/ "}})") == "( A.memberOfSheet('/power/') )");
    CHECK(expression(R"({"FOOTPRINT_FIELD": {"primary": " f ", "secondary": " v "}})") == "( A.getField('f') == 'v' )");
    CHECK(expression(R"({"SHEET_NAME": {}, "FOOTPRINT_FIELD": {"primary": "x"}})") == "-");
    CHECK(expression(R"({"SIDE": {"primary": "Front"}, "ROTATION": {"primary": "0"}, "ROTATION-1": {"primary": "90"}})", "ANY") ==
          "( A.Orientation == 0 deg ) || ( A.Orientation == 90 deg ) || ( A.Layer == 'F.Cu' )");
    CHECK(expression(R"({"SIDE": {"primary": "Front"}, "ROTATION": {"primary": "0"}})") ==
          "( A.Orientation == 0 deg ) && ( A.Layer == 'F.Cu' )");
}

TEST_CASE("component class assignments HyperDRC can't settle", "[project]") {
    auto with = [](const std::string& conditions) {
        return unknown(R"({"component_class": "c", "conditions_operator": "ALL", "conditions": )" + conditions + "}");
    };
    for (const char* bad : {"{}", "5", R"({"component_class": "c"})", R"({"component_class": 1, "conditions_operator": "ALL", "conditions": null})",
                            R"({"component_class": "c", "conditions_operator": 1, "conditions": null})"})
        CHECK_THAT(unknown(bad), ContainsSubstring("is malformed"));
    for (const char* bad : {"5", "[]", R"({"SIDE": 5})", R"({"SIDE": {"primary": 5}})", R"({"SIDE": {"secondary": null}})"})
        CHECK_THAT(with(bad), ContainsSubstring("component class 'c' is malformed"));
    CHECK_THAT(with(R"({"SIZE": {"primary": "x"}})"), ContainsSubstring("unknown condition type SIZE"));
    for (const char* text : {R"(a\"b)", R"(a\\b)", R"(a\nb)", R"(a\u0000b)", "${x}"})
        CHECK_THAT(with(std::string(R"({"REFERENCE": {"primary": ")") + text + "\"}}"), ContainsSubstring("special characters"));
    CHECK_THAT(unknown(R"({"component_class": "${x}", "conditions_operator": "ALL", "conditions": null})"), ContainsSubstring("special characters"));
    CHECK_THAT(with(R"({"CUSTOM": {"primary": "A.Type =="}})"), ContainsSubstring("can't read"));
    CHECK_THAT(with(R"({"CUSTOM": {"primary": "A.Orientation == 90"}})"), ContainsSubstring("missing units"));
    CHECK_THAT(with(R"j({"CUSTOM": {"primary": "A.hasComponentClass('x')"}})j"), ContainsSubstring("hasComponentClass()"));

    // classes from the sheets
    CHECK_THAT(assignments(R"({"sheet_component_classes": {"enabled": true}})")->unknown, ContainsSubstring("each sheet"));
    CHECK_THAT(assignments(R"({"sheet_component_classes": {"enabled": 1}})")->unknown, ContainsSubstring("each sheet"));
    // nothing assigned
    CHECK_FALSE(assignments(R"({"sheet_component_classes": {"enabled": false}, "assignments": []})"));
    CHECK_FALSE(assignments(R"({"sheet_component_classes": 5, "assignments": 5})"));
    CHECK_FALSE(assignments("null"));

    // KiCad applies no assignment when one has no class name (it can't compile it)
    std::vector<std::string> notes;
    const std::string good = R"({"component_class": "c", "conditions_operator": "ALL", "conditions": null})";
    const std::string unnamed = R"({"component_class": "", "conditions_operator": "ALL", "conditions": null})";
    CHECK_FALSE(assignments("{\"assignments\": [" + good + ", " + unnamed + "]}", &notes));
    CHECK(has(notes, "no class name"));
    // ... but a malformed one is not known to KiCad either way
    CHECK_THAT(assignments("{\"assignments\": [" + unnamed + ", 5]}", &notes)->unknown, ContainsSubstring("is malformed"));
    CHECK(notes.empty());
}
