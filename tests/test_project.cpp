// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>

#include "fixtures.hpp"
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

TEST_CASE("the microvia diameter of a net's classes replaces the board minimum", "[project]") {
    auto project = [](const std::string& default_class) {
        return R"({"board": {"design_settings": {"rules": {"min_microvia_diameter": 0.2, "min_microvia_drill": 0.1}}},
          "net_settings": {"classes": [)" + default_class + R"(
            {"name": "Large", "microvia_diameter": 0.35, "microvia_drill": 0.15, "priority": 0},
            {"name": "Small", "microvia_diameter": 0.15, "microvia_drill": 0.05, "priority": 1},
            {"name": "Plain", "clearance": 0.1, "priority": 2}],
          "netclass_assignments": {"BOTH": ["Small", "Large"], "PLAIN_SMALL": ["Plain", "Small"], "GHOST": ["Ghost"],
                                   "PLAIN": ["Plain"], "DEF": ["Default"], "DEF_SMALL": ["Default", "Small"]},
          "netclass_patterns": [{"netclass": "Large", "pattern": "L*"}, {"netclass": "Small", "pattern": "S*"}]}})";
    };
    auto minimum = [](const Rules& r, const char* net) { return r.min_microvia_diameter_in(r.classes_by_priority(net)); };
    auto load = [&](const std::string& default_class) {
        Rules r;
        std::vector<std::string> notes;
        apply_project(parse_json(project(default_class)), r, notes);
        // The classes that set a value are the same whatever Default says.
        CHECK(minimum(r, "L1") == 350000);
        CHECK(minimum(r, "S1") == 150000);  // below the board minimum
        CHECK(minimum(r, "BOTH") == 350000);  // the higher priority, not the larger or the first
        CHECK(minimum(r, "PLAIN_SMALL") == 150000);
        CHECK(minimum(r, "DEF_SMALL") == 150000);
        CHECK(r.min_microvia_diameter == 200000);
        CHECK(r.min_microvia_drill == 100000);  // a class's drill is only a preferred size
        return r;
    };
    SECTION("Default's value, for nets without a class and classes without a value") {
        Rules r = load(R"({"name": "Default", "microvia_diameter": 0.25},)");
        for (const char* net : {"", "X", "PLAIN", "GHOST", "DEF"}) CHECK(minimum(r, net) == 250000);
    }
    SECTION("a Default of 0 is a value") {
        Rules r = load(R"({"name": "Default", "microvia_diameter": 0},)");
        for (const char* net : {"", "X", "PLAIN", "GHOST", "DEF"}) CHECK(minimum(r, net) == 0);
    }
    SECTION("Default without a value: the board minimum without a class, none with one") {
        Rules r = load(R"({"name": "Default", "clearance": 0.2},)");
        for (const char* net : {"", "X"}) CHECK(minimum(r, net) == 200000);
        for (const char* net : {"PLAIN", "GHOST", "DEF"}) CHECK(minimum(r, net) == 0);
    }
    SECTION("no Default class in the file: KiCad's own, 0.3 mm") {
        Rules r = load("");
        for (const char* net : {"", "X", "PLAIN", "GHOST", "DEF"}) CHECK(minimum(r, net) == 300000);
    }
    SECTION("no net settings: KiCad's own Default class; no project: the board minimum") {
        Rules r;
        r.min_microvia_diameter = 120000;
        CHECK(minimum(r, "X") == 120000);
        std::vector<std::string> notes;
        apply_project(parse_json("{}"), r, notes);
        CHECK(minimum(r, "X") == 300000);
    }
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
