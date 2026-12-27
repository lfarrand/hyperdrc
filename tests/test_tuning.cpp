// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <limits>
#include <stdexcept>

#include "fixtures.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/length.hpp"
#include "hd/project.hpp"

using namespace hd;
using hd::test::Pcb;

namespace {
Rules settings(const std::string& text) {
    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(text), r, notes);
    test::ignore_dangling(r);
    return r;
}

const std::string project = R"({
  "net_settings":{"meta":{"version":5},"classes":[{"name":"Default","tuning_profile":"Bus"}]},
  "tuning_profiles":{"tuning_profiles_impedance_geometric":[null,{},
    {"profile_name":"Bus","type":0,"enable_time_domain_tuning":true,"via_prop_delay":5000000,
     "layer_entries":[null,
        {"signal_layer":"F.Cu","width":100000,"diff_pair_gap":0,"delay":1},
        {"signal_layer":"F.Cu","width":200000,"diff_pair_gap":0,"delay":3000001},
        {"signal_layer":"B.Cu","width":300000,"diff_pair_gap":0,"delay":4000000}],
     "via_overrides":[{},{"signal_layer_from":"F.Cu","signal_layer_to":"B.Cu",
                         "via_layer_from":"F.Cu","via_layer_to":"B.Cu","delay":1234567}]}]}})";

std::vector<Violation> findings(const Pcb& pcb, const Rules& r, const std::string& type) {
    auto out = run_drc(read_board(pcb.str()), r).violations;
    std::erase_if(out, [&](const auto& v) { return v.type != type; });
    return out;
}
}  // namespace

TEST_CASE("tuning profiles use class priority and the project schema", "[tuning]") {
    auto r = settings(project);
    REQUIRE(r.profiles.size() == 1);
    CHECK(r.profile_for({"Other"}) == &r.profiles.front());
    r.profiles.emplace_back();
    r.profiles.back().name = "Bus";
    CHECK(r.profile_for({}) == &r.profiles.front());
    CHECK(r.profile_for({}, true) == &r.profiles.back());
    r.tuning_by_class["A"] = "Absent";
    r.tuning_by_class["B"] = "Bus";
    CHECK_FALSE(r.profile_for({"A", "B"}));
    CHECK(r.profile_for({"B", "A"}) == &r.profiles.front());
    auto duplicate = project;
    duplicate.insert(duplicate.rfind(']'), R"(,{"profile_name":"Bus","type":0,"enable_time_domain_tuning":true,
                       "via_prop_delay":1,"layer_entries":[]})");
    const auto repeated = settings(duplicate);
    REQUIRE(repeated.profiles.size() == 2);
    CHECK(repeated.profiles.back().overrides == repeated.profiles.front().overrides);
    auto old = project;
    old.replace(old.find(":5"), 2, ":4");
    CHECK(settings(old).tuning_by_class.empty());
    for (const auto* field : {"profile_name", "type", "enable_time_domain_tuning", "layer_entries", "via_overrides", "delay"}) {
        CAPTURE(field);
        auto bad = project;
        bad.insert(bad.find(field) + std::string(field).size() + 2, "null, \"bad\":");
        CHECK_THROWS_AS(settings(bad), JsonError);
    }
}

TEST_CASE("missing profiles have no board items and include unused named classes", "[tuning]") {
    auto r = settings(R"({"net_settings":{"classes":[{"name":"Z","tuning_profile":"Lost"},
                   {"name":"Default","tuning_profile":"Lost"},{"name":"A","tuning_profile":"Lost"}]}})");
    Pcb pcb(false);
    auto out = findings(pcb, r, vt::kMissingProfile);
    REQUIRE(out.size() == 2);
    CHECK(out[0].items.empty());
    CHECK(out[0].severity == "warning");
    CHECK(out[0].rule_label == "Missing tuning profile (Net Class: A, Tuning Profile: Lost)");
    CHECK(out[1].rule_label == "Missing tuning profile (Net Class: Z, Tuning Profile: Lost)");
    r.severities[vt::kMissingProfile] = "ignore";
    CHECK(findings(pcb, r, vt::kMissingProfile).empty());
}

TEST_CASE("profile width uses the signal layer and yields to a custom rule", "[tuning]") {
    auto r = settings(project);
    Pcb pcb(false);
    pcb.segment(0, 0, 5, 0, 0.2, "F.Cu", "N").segment(0, 1, 5, 1, 0.2, "B.Cu", "N");
    CHECK(findings(pcb, r, vt::kTrackWidth).empty());
    r.severities["tuning_profile_track_geometries"] = "warning";
    auto out = findings(pcb, r, vt::kTrackWidth);
    REQUIRE(out.size() == 1);
    CHECK(out[0].severity == "warning");
    CHECK(out[0].rule_label == "tuning profile 'Bus'");
    r.min_track_width = 250000;
    CHECK(findings(pcb, r, vt::kTrackWidth).size() == 2);
    r.min_track_width = 0;
    r.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1) (rule allow (constraint track_width (min 0.1mm) (max 0.4mm)))", {{"F.Cu"}, {"B.Cu"}}));
    CHECK(findings(pcb, r, vt::kTrackWidth).empty());
    r.custom.reset();
    r.profiles.front().layers.back().width = 0;
    CHECK(findings(pcb, r, vt::kTrackWidth).empty());
}

TEST_CASE("a differential profile needs both nets and a positive gap", "[tuning]") {
    auto r = settings(project);
    auto& profile = r.profiles.front();
    profile.differential = true;
    r.severities["tuning_profile_track_geometries"] = "warning";
    r.clearance = 400000;
    Pcb pcb(false);
    pcb.segment(0, 0, 5, 0, 0.2, "F.Cu", "D+").segment(0, 0.3, 5, 0.3, 0.2, "F.Cu", "D-");
    CHECK(findings(pcb, r, vt::kDiffPairGap).empty());
    profile.layers[1].gap = 200000;
    auto out = findings(pcb, r, vt::kDiffPairGap);
    REQUIRE(out.size() == 1);
    CHECK(out.front().rule_label == "tuning profile 'Bus'");
    for (const std::string limit : {"0mm / 0", "3000mm"}) {
        r.custom = std::make_shared<RuleFile>(parse_rule_file(
            "(version 1) (rule tails (constraint diff_pair_uncoupled (max " + limit + ")))", {}));
        REQUIRE(r.custom->errors.empty());
        CHECK(findings(pcb, r, vt::kDiffPairUncoupled).empty());
        const auto gaps = findings(pcb, r, vt::kDiffPairGap);
        REQUIRE(gaps.size() == 1);
        CHECK(gaps.front().rule_label == "tuning profile 'Bus'");
        CHECK(gaps.front().severity == "warning");
    }
    r.custom.reset();
    out = findings(pcb, r, vt::kClearance);
    REQUIRE(out.size() == 1);
    CHECK(out.front().severity == "error");
    r.classes["Pair"].clearance = 400000;
    r.classes["Pair"].diff_pair_gap = 300000;
    r.assignments["D+"] = {"Pair"};
    r.tuning_by_class["Pair"] = "Bus";
    out = findings(pcb, r, vt::kClearance);
    REQUIRE(out.size() == 1);
    CHECK(out.front().severity == "warning");
    r.min_clearance = 250000;
    out = findings(pcb, r, vt::kClearance);
    REQUIRE(out.size() == 1);
    CHECK(out.front().severity == "error");
    Pcb single(false);
    single.segment(0, 0, 5, 0, 0.3, "F.Cu", "D+");
    CHECK(findings(single, r, vt::kTrackWidth).empty());
}

TEST_CASE("inherited and composite diff pair gaps control tuning profile clearance", "[tuning]") {
    // 1. Named class HV omits diff_pair_gap and inherits Default (0.25 < 0.50), enabling DP100 (0.15).
    Rules r = settings(R"({
      "board":{"design_settings":{"rule_severities":{"tuning_profile_track_geometries":"error"},
        "rules":{"min_clearance":0.05,"min_track_width":0.1}}},
      "net_settings":{"meta":{"version":5},"classes":[
        {"name":"Default","clearance":0.2,"diff_pair_gap":0.25},
        {"name":"HV","clearance":0.5,"tuning_profile":"DP100","priority":1}
      ],"netclass_assignments":{"DP+":["HV"],"DP-":["HV"]}},
      "tuning_profiles":{"tuning_profiles_impedance_geometric":[
        {"profile_name":"DP100","type":1,"enable_time_domain_tuning":false,"via_prop_delay":0,
         "layer_entries":[{"signal_layer":"F.Cu","width":200000,"diff_pair_gap":150000,"delay":0}],
         "via_overrides":[]}
      ]}})");
    Pcb pcb(false);
    pcb.segment(0, 0, 5, 0, 0.2, "F.Cu", "DP+").segment(0, 0.36, 5, 0.36, 0.2, "F.Cu", "DP-");
    CHECK(findings(pcb, r, vt::kClearance).empty());
    CHECK(findings(pcb, r, vt::kDiffPairGap).size() == 1);

    // 2. Unused class without explicit diff_pair_gap does not disable fast clearance;
    //    a board net on a composite class with effective gap < clearance does.
    Rules comp = settings(R"({
      "board":{"design_settings":{"rule_severities":{"tuning_profile_track_geometries":"error"},
        "rules":{"min_clearance":0.05,"min_track_width":0.1}}},
      "net_settings":{"meta":{"version":5},"classes":[
        {"name":"Default","clearance":0.2,"diff_pair_gap":0.4},
        {"name":"C1","clearance":0.5,"priority":1},
        {"name":"C2","diff_pair_gap":0.3,"priority":2},
        {"name":"C3","clearance":0.5,"diff_pair_gap":0.5,"tuning_profile":"DP100","priority":3}
      ],"netclass_assignments":{"DP+":["C3"],"DP-":["C3"],"OTHER":["C1","C2"]}},
      "tuning_profiles":{"tuning_profiles_impedance_geometric":[
        {"profile_name":"DP100","type":1,"enable_time_domain_tuning":false,"via_prop_delay":0,
         "layer_entries":[{"signal_layer":"F.Cu","width":200000,"diff_pair_gap":150000,"delay":0}],
         "via_overrides":[]}
      ]}})");
    CHECK(findings(pcb, comp, vt::kClearance).size() == 1);  // OTHER not on board
    pcb.segment(0, 5, 5, 5, 0.2, "F.Cu", "OTHER");
    CHECK(findings(pcb, comp, vt::kClearance).empty());  // OTHER composite enables DP100
    CHECK(findings(pcb, comp, vt::kDiffPairGap).size() == 1);
}

TEST_CASE("tuning profile pair rule order matches KiCad effective netclass buckets", "[tuning]") {
    // 1. Complete single netclass Z (bucket 1) runs before composite [A, B] (bucket 2).
    const Rules bucket = settings(R"({
      "board":{"design_settings":{"rule_severities":{"tuning_profile_track_geometries":"error"},
        "rules":{"min_clearance":0.05,"min_track_width":0.1}}},
      "net_settings":{"meta":{"version":5},"classes":[
        {"name":"Default","clearance":0.2,"diff_pair_gap":0.25},
        {"name":"A","clearance":0.5,"tuning_profile":"PZZ","priority":1},
        {"name":"B","clearance":0.5,"priority":2},
        {"name":"Z","clearance":0.5,"track_width":0.2,"via_diameter":0.6,"via_drill":0.3,
         "microvia_diameter":0.3,"microvia_drill":0.1,"diff_pair_width":0.2,"diff_pair_gap":0.12,
         "wire_width":6,"bus_width":12,"tuning_profile":"PAA","priority":3}
      ],"netclass_assignments":{
        "DP0+":["A","B"],"DP0-":["Z"],"DP1+":["Z"],"DP1-":["A","B"],
        "GHOST":["Undefined","Default"]
      }},
      "tuning_profiles":{"tuning_profiles_impedance_geometric":[
        {"profile_name":"PAA","type":1,"enable_time_domain_tuning":false,"via_prop_delay":0,
         "layer_entries":[{"signal_layer":"F.Cu","width":200000,"diff_pair_gap":120000,"delay":0}],
         "via_overrides":[]},
        {"profile_name":"PZZ","type":1,"enable_time_domain_tuning":false,"via_prop_delay":0,
         "layer_entries":[{"signal_layer":"F.Cu","width":200000,"diff_pair_gap":200000,"delay":0}],
         "via_overrides":[]}
      ]}})");
    CHECK(bucket.effective_netclass_order({}) == std::make_pair(0, std::string("Default")));
    CHECK(bucket.effective_netclass_order({"Default"}) == std::make_pair(0, std::string("Default")));
    CHECK(bucket.effective_netclass_order({"Z"}) == std::make_pair(1, std::string("Z")));
    CHECK(bucket.effective_netclass_order({"A"}) == std::make_pair(2, std::string("A,Default")));
    CHECK(bucket.effective_netclass_order({"A", "B"}) == std::make_pair(2, std::string("A,B,Default")));
    CHECK(bucket.effective_netclass_order({"A", "Default"}) == std::make_pair(2, std::string("A,Default")));
    CHECK(bucket.classes_by_priority("GHOST") == std::vector<std::string>{"Undefined", "Default"});
    CHECK(bucket.effective_netclass_order(bucket.classes_by_priority("GHOST")) ==
          std::make_pair(2, std::string("Undefined,Default")));
    Pcb p1(false);
    p1.segment(0, 0, 5, 0, 0.2, "F.Cu", "DP0+").segment(0, 0.36, 5, 0.36, 0.2, "F.Cu", "DP0-");
    p1.segment(0, 5, 5, 5, 0.2, "F.Cu", "DP1+").segment(0, 5.36, 5, 5.36, 0.2, "F.Cu", "DP1-");
    CHECK(findings(p1, bucket, vt::kClearance).size() == 2);
    CHECK(findings(p1, bucket, vt::kDiffPairGap).size() == 1);

    // 2. Composite prefix ordering with ",Default": "A,B,Default" < "A,Default", so "A,Default" (PZZ) wins.
    const Rules prefix = settings(R"({
      "board":{"design_settings":{"rule_severities":{"tuning_profile_track_geometries":"error"},
        "rules":{"min_clearance":0.05,"min_track_width":0.1}}},
      "net_settings":{"meta":{"version":5},"classes":[
        {"name":"Default","clearance":0.2,"diff_pair_gap":0.25,"tuning_profile":"PZZ"},
        {"name":"A","clearance":0.5,"priority":1},
        {"name":"B","clearance":0.5,"tuning_profile":"PAA","priority":2},
        {"name":"FullNoProf","clearance":0.5,"track_width":0.2,"via_diameter":0.6,"via_drill":0.3,
         "microvia_diameter":0.3,"microvia_drill":0.1,"diff_pair_width":0.2,"diff_pair_gap":0.12,
         "wire_width":6,"bus_width":12,"priority":3}
      ],"netclass_assignments":{
        "DP0+":["A"],"DP0-":["A","B"],"DP1+":["A","B"],"DP1-":["A"]
      }},
      "tuning_profiles":{"tuning_profiles_impedance_geometric":[
        {"profile_name":"PAA","type":1,"enable_time_domain_tuning":false,"via_prop_delay":0,
         "layer_entries":[{"signal_layer":"F.Cu","width":200000,"diff_pair_gap":120000,"delay":0}],
         "via_overrides":[]},
        {"profile_name":"PZZ","type":1,"enable_time_domain_tuning":false,"via_prop_delay":0,
         "layer_entries":[{"signal_layer":"F.Cu","width":200000,"diff_pair_gap":200000,"delay":0}],
         "via_overrides":[]}
      ]}})");
    // Missing tuning_profile when Default sets one also promotes a single class into bucket 2.
    CHECK(prefix.effective_netclass_order({"FullNoProf"}) == std::make_pair(2, std::string("FullNoProf,Default")));
    CHECK(findings(p1, prefix, vt::kClearance).size() == 2);
    CHECK(findings(p1, prefix, vt::kDiffPairGap).size() == 1);
}

TEST_CASE("time in attoseconds uses the line, via span and die delay", "[tuning]") {
    auto r = settings(project);
    auto& p = r.profiles.front();
    CHECK(length_for_delay(p, "F.Cu", 6000000) == 1999999);
    CHECK(length_for_delay(p, "In1.Cu", 10) == 0);
    p.layers.front().signal = "Slow";
    CHECK_THROWS_AS(length_for_delay(p, "Slow", std::numeric_limits<std::int64_t>::max()), std::overflow_error);
    Pcb pcb(false);
    pcb.segment(0, 0, 2.5, 0, 0.2, "F.Cu", "N").segment(2.5, 0, 5, 0, 0.2, "B.Cu", "N");
    pcb.via(2.5, 0, 0.6, 0.3, "N", "B.Cu", "F.Cu");
    pcb.raw("(footprint U (at 0 0) (pad 1 smd rect (size 1 1) (layers F.Cu) (net N) (die_delay 1.25)))");
    auto b = read_board(pcb.str());
    const auto c = compute_connectivity(b);
    const auto measure = [&] {
        auto length = net_length(b, c, r, 1);
        REQUIRE(length);
        return *length;
    };
    auto m = measure();
    CHECK(m.route_delay == 17500002);
    CHECK(m.via_delay == 1234567);
    CHECK(m.pad_delay == 1250000);
    CHECK(m.delay() == 19984569);
    b.pads.front().die_delay = std::numeric_limits<std::int64_t>::max();
    CHECK_FALSE(net_length(b, c, r, 1));
    b.pads.front().die_delay = 1250000;
    p.overrides.clear();
    CHECK(measure().via_delay == m.height * 5);
    r.use_height_for_length_calcs = false;
    CHECK(measure().via_delay == 0);
    p.time_domain = false;
    CHECK(measure().delay() == 1250000);
    r.profiles.clear();
    CHECK(measure().delay() == 0);
}
