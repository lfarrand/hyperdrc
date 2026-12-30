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
        "min_hole_clearance": 0.22, "min_copper_edge_clearance": 0.3, "max_error": 0.01,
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
    CHECK(r.max_error == 10000);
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
    CHECK(r.classes["Diff"].priority == 1);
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
    const char* kicad6 = R"({"net_settings": {"meta": {"version": 2}, "classes": [
        {"name": "Default", "clearance": 0.2, "nets": ["GND"]},
        {"name": "Power", "clearance": 0.3, "nets": ["+5V", 7]}]}})";
    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(kicad6), r, notes);
    CHECK(r.values_for("+5V").clearance == 300000);
    CHECK(r.values_for("GND").clearance == 200000);
    CHECK(r.classes["Power"].priority == 0);
    CHECK(r.via_drills["Power"].priority == 0);
    CHECK(r.default_priority == std::numeric_limits<int>::max());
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

TEST_CASE("net class priorities follow KiCad 10.0.9 schema rules uniformly", "[project]") {
    // Schema 4: omitted defaults to -1, INT_MAX and negative priorities sort numerically with name tie-break.
    const char* schema4 = R"({
      "net_settings": {
        "meta": {"version": 4},
        "classes": [
          {"name": "Default", "clearance": 0.2, "via_drill": 0.3, "priority": 2147483647},
          {"name": "ZWeak", "clearance": 0.20, "via_drill": 0.30},
          {"name": "AStrong", "clearance": 0.39, "via_drill": 0.15},
          {"name": "ZMax", "priority": 2147483647, "clearance": 0.20, "via_drill": 0.30},
          {"name": "AMax", "priority": 2147483647, "clearance": 0.39, "via_drill": 0.16},
          {"name": "ZZero", "priority": 0, "clearance": 0.20, "via_drill": 0.30},
          {"name": "ANeg", "priority": -1, "clearance": 0.39, "via_drill": 0.17},
          {"name": "ZNeg", "priority": -2, "clearance": 0.39, "via_drill": 0.18}
        ],
        "netclass_assignments": {
          "Omit": ["ZWeak", "AStrong"],
          "Max": ["ZMax", "AMax"],
          "Neg": ["ZZero", "ANeg"],
          "NegOrder": ["ZNeg", "ANeg"]
        }
      }
    })";
    Rules r4;
    std::vector<std::string> notes;
    apply_project(parse_json(schema4), r4, notes);
    CHECK(r4.classes["ZWeak"].priority == -1);
    CHECK(r4.classes["AStrong"].priority == -1);
    CHECK(r4.classes["ZMax"].priority == std::numeric_limits<int>::max());
    CHECK(r4.classes["AMax"].priority == std::numeric_limits<int>::max());
    CHECK(r4.classes["ZZero"].priority == 0);
    CHECK(r4.classes["ANeg"].priority == -1);
    CHECK(r4.classes["ZNeg"].priority == -2);
    CHECK(r4.via_drills["ZMax"].priority == std::numeric_limits<int>::max());
    CHECK(r4.clearance_for("Omit") == 390000);
    CHECK(r4.clearance_for("Max") == 390000);
    CHECK(r4.clearance_for("Neg") == 390000);
    CHECK(r4.clearance_for("NegOrder") == 390000);
    CHECK(r4.via_drill_for("Omit", false) == 150000);
    CHECK(r4.via_drill_for("Max", false) == 160000);
    CHECK(r4.via_drill_for("Neg", false) == 170000);
    CHECK(r4.via_drill_for("NegOrder", false) == 180000);

    // Schema 3: migrateSchema3to4 replaces explicit priorities with list order (Default excluded from counter).
    const char* schema3 = R"({
      "net_settings": {
        "meta": {"version": 3},
        "classes": [
          {"name": "Default", "clearance": 0.2, "via_drill": 0.3, "priority": 0},
          {"name": "ZWeak", "priority": 1, "clearance": 0.20, "via_drill": 0.30},
          {"name": "AStrong", "priority": 0, "clearance": 0.39, "via_drill": 0.15}
        ],
        "netclass_assignments": {"Sig": "ZWeak"},
        "netclass_patterns": [{"pattern": "Sig*", "netclass": "AStrong"}]
      }
    })";
    Rules r3;
    apply_project(parse_json(schema3), r3, notes);
    CHECK(r3.default_priority == std::numeric_limits<int>::max());
    CHECK(r3.classes["ZWeak"].priority == 0);
    CHECK(r3.classes["AStrong"].priority == 1);
    CHECK(r3.via_drills["ZWeak"].priority == 0);
    CHECK(r3.via_drills["AStrong"].priority == 1);
    CHECK(r3.clearance_for("Sig") == 200000);
    CHECK(r3.via_drill_for("Sig", false) == 300000);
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
    // Outside KiCad's range, the default stays.
    for (const char* bad : {"0.00001", "1.5", "0", "\"x\""}) {
        apply_project(parse_json(std::string("{\"board\": {\"design_settings\": {\"rules\": {\"max_error\": ") + bad + "}}}}"), r, notes);
        CHECK(r.max_error == 5000);
    }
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

TEST_CASE("the project's minimum groove width, 0 outside KiCad's 0 to 25 mm", "[project][groove]") {
    auto width = [](const std::string& mm) {
        Rules r;
        std::vector<std::string> notes;
        apply_project(parse_json(R"({"board": {"design_settings": {"rules": {"min_groove_width": )" + mm + "}}}}"), r, notes);
        return r.min_groove_width;
    };
    CHECK(Rules{}.min_groove_width == 0);
    CHECK(width("0") == 0);
    CHECK(width("0.2") == 200000);
    CHECK(width("25") == 25000000);
    CHECK(width("25.1") == 0);
    CHECK(width("-0.1") == 0);
    CHECK(width("\"x\"") == 0);
}

TEST_CASE("severities default as in KiCad, and the KiCad 6 hole_near_hole key is read", "[project]") {
    Rules r;
    CHECK(r.severity("hole_to_hole") == "warning");
    CHECK(r.severity("holes_co_located") == "warning");
    CHECK(r.severity("clearance") == "error");
    CHECK(r.severity("track_not_centered_on_via") == "ignore");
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
    // KiCad 5's courtyard switches win over the current names; missing courtyards are off by default.
    CHECK(r.severity("missing_courtyard") == "ignore");
    CHECK(r.severity("malformed_courtyard") == "error");
    Rules five;
    apply_project(parse_json(R"({"board": {"design_settings": {"rule_severities": {"legacy_no_courtyard_defined": true, "legacy_courtyards_overlap": false,
                                "courtyards_overlap": "warning"}}}})"), five, notes);
    CHECK(five.severity("missing_courtyard") == "error");
    CHECK(five.severity("courtyards_overlap") == "ignore");
}

TEST_CASE("a zero via drill uses the first class that sets that field", "[project][class_drill]") {
    Rules r;
    CHECK(r.via_drill_for("A", false) == 300000);
    CHECK(r.via_drill_for("A", true) == 100000);
    std::vector<std::string> notes;
    apply_project(parse_json(R"({"net_settings":{"meta":{"version":5},"classes":[
        {"name":"Default","priority":2147483647,"via_drill":0.32,"microvia_drill":0.14},
        {"name":"Weak","priority":4,"via_drill":0.22,"microvia_drill":0.20},
        {"name":"Strong","priority":1,"via_drill":0.39},
        {"name":"Alpha","priority":1,"via_drill":0.36,"microvia_drill":0.18},
        {"name":"Zero","via_drill":0,"microvia_drill":-1},
        {"name":"Limit","via_drill":2200}],
        "netclass_assignments":{"A":["Weak"],"AB":["Weak","Strong"],"B":["Strong"],
            "C":["Unknown"],"Z":["Zero","Weak"],"L":["Limit"]},
        "netclass_patterns":[{"pattern":"A*","netclass":"Strong"},{"pattern":"AB","netclass":"Alpha"}]
    }})"), r, notes);
    CHECK(r.via_drill_for("A", false) == 390000);
    CHECK(r.via_drill_for("A", true) == 200000);
    CHECK(r.via_drill_for("AB", false) == 360000);
    CHECK(r.via_drill_for("AB", true) == 180000);
    CHECK(r.via_drill_for("B", true) == 140000);
    CHECK(r.via_drill_for("C", false) == 320000);
    CHECK(r.via_drill_for("Z", false) == 0);
    CHECK_FALSE(r.via_drill_for("Z", true));
    CHECK_FALSE(r.via_drill_for("L", false));
    CHECK(r.via_drill_for("D[0..2]", false) == 320000);
    r.add_pattern("D[0..2]", "Alpha");
    CHECK(r.via_drill_for("D0", false) == 360000);
    CHECK(r.via_drill_for("", false) == 320000);
}

TEST_CASE("the net settings version selects the priority order for drills", "[project][class_drill]") {
    auto drill = [](int version) {
        Rules r;
        std::vector<std::string> notes;
        apply_project(parse_json(R"({"net_settings":{"meta":{"version":)" + std::to_string(version) +
            R"(},"classes":[{"name":"Default"},{"name":"Zulu","via_drill":0.25},{"name":"Alpha","via_drill":0.4}],
            "netclass_patterns":[{"pattern":"*","netclass":"Zulu"},{"pattern":"*","netclass":"Alpha"}]}})"), r, notes);
        CHECK(r.via_drill_for("A", true) == -1);
        return r.via_drill_for("A", false);
    };
    CHECK(drill(3) == 250000);
    CHECK(drill(4) == 400000);
    CHECK(drill(5) == 400000);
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
std::string unknown_reason(const std::string& assignment) {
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
        return unknown_reason(R"({"component_class": "c", "conditions_operator": "ALL", "conditions": )" + conditions + "}");
    };
    for (const char* bad : {"{}", "5", R"({"component_class": "c"})", R"({"component_class": 1, "conditions_operator": "ALL", "conditions": null})",
                            R"({"component_class": "c", "conditions_operator": 1, "conditions": null})"})
        CHECK_THAT(unknown_reason(bad), ContainsSubstring("is malformed"));
    for (const char* bad : {"5", "[]", R"({"SIDE": 5})", R"({"SIDE": {"primary": 5}})", R"({"SIDE": {"secondary": null}})"})
        CHECK_THAT(with(bad), ContainsSubstring("component class 'c' is malformed"));
    CHECK_THAT(with(R"({"SIZE": {"primary": "x"}})"), ContainsSubstring("unknown condition type SIZE"));
    for (const char* text : {R"(a\"b)", R"(a\\b)", R"(a\nb)", R"(a\u0000b)", "${x}"})
        CHECK_THAT(with(std::string(R"({"REFERENCE": {"primary": ")") + text + "\"}}"), ContainsSubstring("special characters"));
    CHECK_THAT(unknown_reason(R"({"component_class": "${x}", "conditions_operator": "ALL", "conditions": null})"), ContainsSubstring("special characters"));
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

TEST_CASE("KiCad 11 project settings: net chain maps fail closed, empty maps stay clean", "[project][kicad11]") {
    const char* clean_k11 = R"({
      "board": {"design_settings": {
        "rules": {"min_clearance": 0.15, "min_silk_line_width": 0.12},
        "rule_severities": {"line_width": "warning", "copper_outside_board": "error", "via_stitch_overlap": "warning"},
        "via_stack_presets": [{"name": "1-3"}]
      }},
      "net_settings": {
        "classes": [{"name": "Default", "clearance": 0.2}],
        "net_chain_classes": {},
        "net_chain_netclasses": {"": "", "C1": "", "C2": 5}
      }
    })";
    Rules clean;
    std::vector<std::string> clean_notes;
    apply_project(parse_json(clean_k11), clean, clean_notes);
    CHECK_FALSE(clean.incomplete);
    CHECK(clean_notes.empty());
    CHECK(clean.min_clearance == 150000);
    CHECK(clean.severity("copper_outside_board") == "error");

    const char* chains_k11 = R"({
      "net_settings": {
        "classes": [{"name": "Default", "clearance": 0.2}, {"name": "HV", "clearance": 1.0}],
        "net_chain_classes": {"CH1": "HIGH_SPEED"},
        "net_chain_netclasses": {"CH1": "HV"}
      }
    })";
    Rules ch;
    std::vector<std::string> ch_notes;
    apply_project(parse_json(chains_k11), ch, ch_notes);
    CHECK(ch.incomplete);
    CHECK(has(ch_notes, "net chain netclass assignments are not applied yet"));
    CHECK(has(ch_notes, "net chain classes are not applied yet"));

    // Empty top-level arrays and empty array/object values stay complete.
    const char* empty_containers = R"({
      "net_settings": {
        "net_chain_classes": [],
        "net_chain_netclasses": {"C1": [], "C2": {}, "": []}
      }
    })";
    Rules ec;
    std::vector<std::string> ec_notes;
    apply_project(parse_json(empty_containers), ec, ec_notes);
    CHECK_FALSE(ec.incomplete);
    CHECK(ec_notes.empty());

    // Non-empty array value (like KiCad 9/10/11 netclass_assignments), non-empty object value,
    // and non-empty top-level array all fail closed.
    for (const char* json_str : {
             R"({"net_settings": {"net_chain_netclasses": {"": "HV"}}})",
             R"({"net_settings": {"net_chain_netclasses": {"CH1": ["HV"]}}})",
             R"({"net_settings": {"net_chain_netclasses": {"CH1": {"netclass": "HV"}}}})",
             R"({"net_settings": {"net_chain_netclasses": [{"chain": "CH1", "netclass": "HV"}]}})"}) {
        Rules r;
        std::vector<std::string> n;
        apply_project(parse_json(json_str), r, n);
        CHECK(r.incomplete);
        CHECK(has(n, "net chain netclass assignments are not applied yet"));
    }
    for (const char* json_str : {
             R"({"net_settings": {"net_chain_classes": {"CH1": ["HIGH_SPEED"]}}})",
             R"({"net_settings": {"net_chain_classes": {"CH1": {"name": "HIGH_SPEED"}}}})",
             R"({"net_settings": {"net_chain_classes": [{"name": "CH1"}]}})"}) {
        Rules r;
        std::vector<std::string> n;
        apply_project(parse_json(json_str), r, n);
        CHECK(r.incomplete);
        CHECK(has(n, "net chain classes are not applied yet"));
    }
}
