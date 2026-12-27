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
    CHECK(r.classes["Neg"].priority == -5);               // explicit negative priority is kept as in KiCad 10.0.9
    CHECK(r.patterns.size() == 3);
    CHECK(r.values_for("MAINS").clearance == 1000000);
    CHECK(r.values_for("USB_DP").clearance == 150000);
    CHECK(r.values_for("PSU_HV").clearance == 1000000);
    CHECK(r.values_for("X").clearance == 150000);
    CHECK(has(notes, "net class Ghost is assigned but not defined"));
    CHECK(has(notes, "net class Phantom is assigned but not defined"));
}

TEST_CASE("which parameters a net class sets", "[project]") {
    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(R"({"net_settings": {"classes": [
        {"name": "Default", "clearance": 0.2, "tuning_profile": ""},
        {"name": "Full", "clearance": 0.2, "track_width": 0.2, "via_diameter": 0.6, "via_drill": 0.3, "microvia_diameter": 0.3,
         "microvia_drill": 0.1, "diff_pair_width": 0.2, "diff_pair_gap": 0.25, "wire_width": 6, "bus_width": 12},
        {"name": "Some", "clearance": 0.3, "track_width": "0.2", "tuning_profile": "P"}]}})"), r, notes);
    CHECK_FALSE(r.default_tuning_profile);
    CHECK(r.classes["Full"].parameters == kTuningProfileBit - 1);
    CHECK(r.classes["Some"].parameters == (1u | kTuningProfileBit));  // a string is not a width
    apply_project(parse_json(R"({"net_settings": {"classes": [{"name": "Default", "tuning_profile": "P"}]}})"), r, notes);
    CHECK(r.default_tuning_profile);
}

TEST_CASE("KiCad 6/7 projects list members inside each class", "[project]") {
    const char* kicad6 = R"({"net_settings": {"meta": {"version": 3}, "classes": [
        {"name": "Default", "clearance": 0.2, "nets": ["GND"]},
        {"name": "Power", "clearance": 0.3, "nets": ["+5V", 7]}]}})";
    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(kicad6), r, notes);
    CHECK(r.values_for("+5V").clearance == 300000);
    CHECK(r.values_for("GND").clearance == 200000);
    CHECK(r.classes["Power"].priority == 0);
    CHECK(notes.empty());
}

TEST_CASE("netclass priority matches KiCad 10.0.9 for schema 4 and schema < 4 migration", "[project]") {
    // Version 4: omitted priority defaults to -1 (NETCLASS constructor), explicit negative
    // priorities are kept, and ties break by class name rather than list order.
    const char* v4 = R"({"net_settings": {
      "meta": {"version": 4},
      "classes": [
        {"name": "Default", "clearance": 0.2, "priority": 2147483647},
        {"name": "Zero", "clearance": 0.15, "priority": 0},
        {"name": "Neg1", "clearance": 0.35, "priority": -1},
        {"name": "OmitB", "clearance": 0.15},
        {"name": "OmitA", "clearance": 0.30}
      ],
      "netclass_assignments": {"N_OMIT": ["OmitB", "OmitA"], "N_NEG": ["Zero", "Neg1"]}
    }})";
    Rules r4;
    std::vector<std::string> notes;
    apply_project(parse_json(v4), r4, notes);
    CHECK(r4.classes["Zero"].priority == 0);
    CHECK(r4.classes["Neg1"].priority == -1);
    CHECK(r4.classes["OmitB"].priority == -1);
    CHECK(r4.classes["OmitA"].priority == -1);
    CHECK(r4.values_for("N_OMIT").clearance == 300000);  // OmitA < OmitB at priority -1
    CHECK(r4.values_for("N_NEG").clearance == 350000);   // Neg1 (-1) < Zero (0)

    // Missing meta.version does not run migrateSchema3to4 in KiCad 10.0.9 (filever == -1).
    const char* no_meta = R"({"net_settings": {
      "classes": [
        {"name": "Default", "clearance": 0.2},
        {"name": "OmitB", "clearance": 0.15},
        {"name": "OmitA", "clearance": 0.30}
      ],
      "netclass_assignments": {"N_OMIT": ["OmitB", "OmitA"]}
    }})";
    Rules rnm;
    apply_project(parse_json(no_meta), rnm, notes);
    CHECK(rnm.classes["OmitB"].priority == -1);
    CHECK(rnm.classes["OmitA"].priority == -1);
    CHECK(rnm.values_for("N_OMIT").clearance == 300000);

    // Version 3: migrateSchema3to4 assigns 0-based list order to non-Default classes.
    const char* v3 = R"({"net_settings": {
      "meta": {"version": 3},
      "classes": [
        {"name": "Default", "clearance": 0.2},
        {"name": "FirstB", "clearance": 0.15},
        {"name": "SecondA", "clearance": 0.30}
      ],
      "netclass_assignments": {"N": ["FirstB", "SecondA"]}
    }})";
    Rules r3;
    apply_project(parse_json(v3), r3, notes);
    CHECK(r3.classes["FirstB"].priority == 0);
    CHECK(r3.classes["SecondA"].priority == 1);
    CHECK(r3.values_for("N").clearance == 150000);  // FirstB (0) < SecondA (1)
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
