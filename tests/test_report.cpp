// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cmath>
#include <sstream>

#include "fixtures.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/json.hpp"
#include "hd/report.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Matchers::ContainsSubstring;

TEST_CASE("json strings are escaped", "[report]") {
    CHECK(json_string("plain") == "\"plain\"");
    CHECK(json_string("a\"b\\c\nd\re\tf") == "\"a\\\"b\\\\c\\nd\\re\\tf\"");
    CHECK(json_string(std::string("\x01", 1)) == "\"\\u0001\"");
    CHECK(json_string("µm") == "\"µm\"");  // UTF-8 passes through
}

TEST_CASE("report describes every item kind and counts by type", "[report]") {
    Pcb p;
    p.edge_rect(0, 0, 20, 20)
        .segment(1, 0.3, 19, 0.3, 0.25, "F.Cu", "GND", "trk-1")
        .via(10, 0.8, 0.6, 0.3, "+5V")
        .arc(5, 5, 6, 6, 7, 5, 0.2, "B.Cu", "SIG");
    p.raw("(footprint \"R\" (layer \"F.Cu\") (at 15 15) (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\")))");
    Board b = read_board(p.str());
    Rules rules;
    rules.min_track_width = 250000;
    DrcResult r = run_drc(b, rules);
    auto counts = count_by_type(r);
    CHECK(counts[vt::kEdgeClearance] >= 1);
    CHECK(counts[vt::kClearance] == 1);
    CHECK(counts[vt::kTrackWidth] == 1);  // the arc

    std::string all;
    for (const auto& v : r.violations) all += describe(b, v) + "\n";
    CHECK_THAT(all, ContainsSubstring("clearance: "));
    CHECK_THAT(all, ContainsSubstring(" on F.Cu at ("));
    CHECK_THAT(all, ContainsSubstring("track GND (line"));
    CHECK_THAT(all, ContainsSubstring("via +5V"));
    CHECK_THAT(all, ContainsSubstring("edge (line"));
    CHECK_THAT(all, ContainsSubstring("arc SIG"));

    std::ostringstream js;
    write_json(js, b, rules, r, "board \"x\".kicad_pcb");
    std::string j = js.str();
    CHECK_THAT(j, ContainsSubstring(std::string("\"hyperdrc_version\": \"") + kVersion + "\""));
    CHECK_THAT(j, ContainsSubstring("\"source\": \"board \\\"x\\\".kicad_pcb\""));
    CHECK_THAT(j, ContainsSubstring("\"file_version\": \"20241229\""));
    CHECK_THAT(j, ContainsSubstring("\"clearance\": 0.200000"));
    CHECK_THAT(j, ContainsSubstring("\"footprints\": 1, \"pads\": 1, \"graphics\": 0, \"zones\": 0, \"zones_not_checked\": 0"));
    CHECK_THAT(j, ContainsSubstring("\"uuid\": \"trk-1\""));
    CHECK_THAT(j, ContainsSubstring("\"layer\": \"F.Cu-B.Cu\""));
    CHECK_THAT(j, ContainsSubstring("\"layer\": \"Edge.Cuts\""));
    CHECK_THAT(j, ContainsSubstring("\"kind\": \"arc\""));
    CHECK_THAT(j, ContainsSubstring("\"severity\": \"error\""));
    CHECK_THAT(j, !ContainsSubstring("not checked yet"));
    CHECK_THAT(j, ContainsSubstring("\"counts\": {\"clearance\": 1"));
}

TEST_CASE("empty report is valid", "[report]") {
    Board b = read_board(Pcb().str());
    DrcResult r = run_drc(b, Rules{});
    std::ostringstream js;
    write_json(js, b, Rules{}, r, "empty");
    CHECK_THAT(js.str(), ContainsSubstring("\"violations\": []\n}"));
    CHECK_THAT(js.str(), ContainsSubstring("\"counts\": {}"));
}

TEST_CASE("report lists the types that were checked and those that were not", "[report]") {
    const Board b = read_board(Pcb().str());
    DrcOptions o;
    o.checks = CheckSet::none();
    o.checks.add(vt::kTrackWidth);
    o.checks.add(vt::kClearance);
    std::ostringstream some;
    write_json(some, b, Rules{}, run_drc(b, Rules{}, o), "some");
    CHECK_THAT(some.str(), ContainsSubstring("\"checks\": {\"checked\": [\"clearance\", \"track_width\"], \"not_checked\": [\"annular_width\", "));
    std::ostringstream all;
    write_json(all, b, Rules{}, run_drc(b, Rules{}), "all");
    CHECK_THAT(all.str(), ContainsSubstring("\"not_checked\": []}"));
}

TEST_CASE("negative zero is printed as zero", "[report]") {
    Board b = read_board(Pcb().str());
    Violation v;
    v.type = vt::kClearance;
    v.actual = -0.0001;
    v.required = 0;
    v.pos = {-0.0001, 0};
    v.layer = 99;  // out of range: no layer name
    CHECK(describe(b, v) == "clearance: 0.000 mm < 0.000 mm at (0.000, 0.000) mm:");
    v.severity = "warning";
    CHECK(describe(b, v) == "clearance (warning): 0.000 mm < 0.000 mm at (0.000, 0.000) mm:");
}

TEST_CASE("a difference of one nm is visible on either side of a limit", "[report]") {
    Board b = read_board(Pcb().str());
    Violation v;
    v.type = vt::kAnnular;
    v.actual = 328887;
    v.required = 328886;
    CHECK_THAT(describe(b, v), ContainsSubstring("0.328887 mm > 0.328886 mm"));
    v.required = 328888;
    CHECK_THAT(describe(b, v), ContainsSubstring("0.328887 mm < 0.328888 mm"));
}

TEST_CASE("track_angle has the same text on each platform", "[report]") {
    const Board b = read_board(Pcb().str());
    auto text = [&](double angle) {
        DrcResult r;
        Violation v;
        v.type = vt::kTrackAngle;
        v.actual = v.gap = angle;
        v.required = 45;
        r.violations = {v};
        std::ostringstream js;
        write_json(js, b, Rules{}, r, "x");
        const std::string s = js.str();
        const std::size_t from = s.find("\"actual\": "), to = s.find(", \"layer\"", from);
        REQUIRE(to != std::string::npos);
        return s.substr(from, to - from);
    };
    auto shown = [](const std::string& n) { return "\"actual\": " + n + ", \"gap\": " + n + ", \"required\": 45.000000"; };

    // std::acos on macOS and on Linux x86-64, for the same joints.
    CHECK(text(59.989996037919695) == shown("59.9899960379"));
    CHECK(text(59.989996037919667) == shown("59.9899960379"));
    CHECK(text(1.0099892155808021) == shown("1.0099892156"));
    CHECK(text(1.0099892155808163) == shown("1.0099892156"));
    // 90.0027... less 90 keeps the error of the larger angle: 12 digits are too many.
    CHECK(text(0.0027805726113854234) == shown("0.0027805726"));
    CHECK(text(0.0027805726113996343) == shown("0.0027805726"));
    // A whole angle, and the next double on each side.
    for (double x : {45.0, std::nextafter(45.0, 0.0), std::nextafter(45.0, 90.0)}) CHECK(text(x) == shown("45.000000"));
    CHECK(text(0) == shown("0.000000"));
    CHECK(text(180) == shown("180.000000"));

    // KiCad's own text comes from "%.3f", "%.4f" near a limit and "%.3e" for a small angle.
    CHECK(text(6.003500169845692) == shown("6.0035001698"));
    CHECK(text(6.427499853790959) == shown("6.4274998538"));
    CHECK(text(44.999747895) == shown("44.999747895"));
    CHECK(text(45.000252104) == shown("45.000252104"));
    CHECK(text(8.1851113456e-06) == shown("8.1851113e-06"));
    CHECK(text(8.5377364625e-07) == shown("8.5377365e-07"));  // the smallest angle of std::acos
}

TEST_CASE("report names each item's net as checked: after propagation, or as written", "[report]") {
    // Two touching tracks of different nets and no pad: KiCad gives both the first one's net
    // (net propagation) and names that net in its findings ("Track [GND]").
    Pcb p;
    p.segment(0, 0, 5, 0, 0.3, "F.Cu", "GND", "trk-a").segment(5, 0, 10, 0, 0.1, "F.Cu", "+5V", "trk-b");
    Board b = read_board(p.str());
    Rules rules;
    hd::test::ignore_dangling(rules);
    rules.min_track_width = 200000;  // the second track only

    DrcResult r = run_drc(b, rules);
    REQUIRE(r.violations.size() == 1);
    const Violation& v = r.violations[0];
    CHECK(v.type == vt::kTrackWidth);
    REQUIRE(v.nets.size() == v.items.size());
    CHECK(v.nets[0] == b.net_id("GND"));
    CHECK(describe(b, v) == "track_width: 0.100 mm < 0.200 mm on F.Cu at (7.500, 0.000) mm: track GND (line 5)");
    std::ostringstream js;
    write_json(js, b, rules, r, "x");
    CHECK_THAT(js.str(), ContainsSubstring("{\"kind\": \"track\", \"net\": \"GND\", \"layer\": \"F.Cu\", \"uuid\": \"trk-b\""));
    CHECK_THAT(js.str(), ContainsSubstring("\"pair_gaps_unchecked\": 0, \"pair_lengths_unchecked\": 0"));
    DrcResult partial = r;
    partial.pair_gaps_unchecked = 2;
    partial.pair_lengths_unchecked = 3;
    std::ostringstream pjs;
    write_json(pjs, b, rules, partial, "x");
    CHECK_THAT(pjs.str(), ContainsSubstring("\"pair_gaps_unchecked\": 2, \"pair_lengths_unchecked\": 3"));

    // --keep-nets: the file's nets.
    DrcOptions keep;
    keep.propagate_nets = false;
    DrcResult k = run_drc(b, rules, keep);
    REQUIRE(k.violations.size() >= 1);
    for (const auto& x : k.violations)
        if (x.type == vt::kTrackWidth) CHECK_THAT(describe(b, x), ContainsSubstring("track +5V (line"));

    // A violation made without nets (or with fewer than its items) falls back to the file's.
    Violation hand = v;
    hand.nets.clear();
    CHECK_THAT(describe(b, hand), ContainsSubstring("track +5V (line"));
    hand.nets = {-1};
    CHECK_THAT(describe(b, hand), ContainsSubstring("track +5V (line"));
    hand.nets = {0};  // propagated to no net: no net named
    CHECK_THAT(describe(b, hand), ContainsSubstring(": track (line"));
}

TEST_CASE("native json distinguishes empty custom rule names and emits diff pair unchecked stats", "[report]") {
    Pcb p;
    p.edge_rect(0, 0, 30, 20)
        .segment(2, 5, 10, 5, 0.25, "F.Cu", "GND", "trk-thin")
        .segment(2, 10, 10, 10, 0.15, "F.Cu", "+5V", "trk-board");
    const Board b = read_board(p.str());
    Rules rules;
    hd::test::ignore_dangling(rules);
    rules.min_track_width = 200000;
    rules.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1)\n(rule \"\" (condition \"A.NetName == 'GND'\") (constraint track_width (min 0.3mm)))\n",
        {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(custom_rules_complete(rules));

    DrcResult r = run_drc(b, rules);
    r.pair_gaps_unchecked = 2;
    r.pair_lengths_unchecked = 3;
    std::ostringstream js;
    write_json(js, b, rules, r, "x");
    const std::string out = js.str();
    CHECK_THAT(out, ContainsSubstring("\"pair_gaps_unchecked\": 2, \"pair_lengths_unchecked\": 3"));

    const Json doc = parse_json(out);
    const auto& vs = doc.get("violations")->array;
    REQUIRE(vs.size() == 2);
    const Json* thin = nullptr;
    const Json* board = nullptr;
    for (const Json& v : vs) {
        const std::string& id = v.get("items")->array.at(0).get("uuid")->string;
        if (id == "trk-thin") thin = &v;
        else if (id == "trk-board") board = &v;
    }
    REQUIRE(thin != nullptr);
    REQUIRE(board != nullptr);
    CHECK(thin->get("rule")->string.empty());
    REQUIRE(thin->get("rule_index") != nullptr);
    CHECK(thin->get("rule_index")->number == 0);
    CHECK(board->get("rule")->string.empty());
    CHECK(board->get("rule_index") == nullptr);
}
