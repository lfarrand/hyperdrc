// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// HyperDRC's findings as KiCad's DRC report (hd/kicad_report.hpp). The texts are KiCad 10.0.9's:
// tests/kicad/check_report.py compares them with KiCad's own reports in CI.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/kicad_report.hpp"
#include "hd/rules.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Matchers::ContainsSubstring;

namespace {

const std::string kId = "00000000-0000-4000-8000-0000000000";  // and two digits

Rules quiet_rules() {
    Rules r;
    r.clearance = 200000;
    r.hole_to_hole = 0;
    r.hole_clearance = 0;
    r.edge_clearance = 0;
    return r;
}

KicadReport report_on(const Board& b, const Rules& rules, const std::vector<Violation>& found, KicadReportOptions opt = {}) {
    DrcResult r;
    r.violations = found;
    if (opt.date.empty()) opt.date = "2026-12-24T01:02:03";
    return make_kicad_report(b, rules, r, "some/folder/b.kicad_pcb", opt);
}

Violation finding(const std::string& type, std::vector<ItemRef> items, double actual = 100000, double required = 200000) {
    Violation v;
    v.type = type;
    v.items = std::move(items);
    v.actual = v.gap = actual;
    v.required = required;
    return v;
}

// The description of one finding, and the texts of its items.
std::string said(const Board& b, const Rules& rules, const Violation& v) {
    const KicadReport r = report_on(b, rules, {v});
    return r.violations.at(0).description;
}
std::string item(const Board& b, ItemRef i) {
    return report_on(b, quiet_rules(), {finding(vt::kTrackWidth, {i})}).violations.at(0).items.at(0).description;
}
Vec place(const Board& b, ItemRef i) {
    return report_on(b, quiet_rules(), {finding(vt::kTrackWidth, {i})}).violations.at(0).items.at(0).pos;
}

std::string json_of(const KicadReport& r) {
    std::ostringstream os;
    write_kicad_json(os, r);
    return os.str();
}
std::string text_of(const KicadReport& r) {
    std::ostringstream os;
    write_kicad_text(os, r);
    return os.str();
}

// Two tracks 0.15 mm apart, net 1 (GND) and net 2 (+5V).
Board two_tracks() {
    Pcb p;
    p.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND", kId + "02").segment(0, 0.4, 10, 0.4, 0.25, "F.Cu", "+5V", kId + "01");
    return read_board(p.str());
}
const std::vector<ItemRef> kBothTracks = {{ItemKind::Track, 0}, {ItemKind::Track, 1}};

}  // namespace

TEST_CASE("kicad report: lengths, net names and ids as KiCad writes them", "[kicad_report]") {
    CHECK(kicad_length(200000) == "0.2000 mm");
    CHECK(kicad_length(0) == "0.0000 mm");
    CHECK(kicad_length(-1500000) == "-1.5000 mm");
    CHECK(kicad_length(50) == "0.0001 mm");     // 0.00005, rounded up by printf
    CHECK(kicad_length(1) == "1.000e-06 mm");   // would read as 0

    CHECK(kicad_unescape("A{slash}B") == "A/B");
    CHECK(kicad_unescape("{lt}{gt}{brace}{colon}{space}") == "<>{: ");
    CHECK(kicad_unescape("~{RESET}") == "~{RESET}");
    CHECK(kicad_unescape("~{slash}") == "~{slash}");  // an overbar, not a token
    CHECK(kicad_unescape("{other}") == "{other}");
    CHECK(kicad_unescape("{a{slash}b}") == "{a/b}");
    CHECK(kicad_unescape("open {slash") == "open {slash");

    const std::string nil = "00000000-0000-0000-0000-000000000000";
    CHECK(kicad_uuid("0011AABB-0000-4000-8000-0000000000FF") == "0011aabb-0000-4000-8000-0000000000ff");
    CHECK(kicad_uuid("0011AABB0000400080000000000000FF") == "0011aabb-0000-4000-8000-0000000000ff");
    CHECK(kicad_uuid("5F3C2A1B") == "00000000-0000-0000-0000-00005f3c2a1b");  // a KiCad 5 time stamp
    CHECK(kicad_uuid("") == nil);
    CHECK(kicad_uuid("edge-rect") == nil);
    CHECK(kicad_uuid("0011AABB+0000-4000-8000-0000000000FF") == nil);
    CHECK(kicad_uuid("0011AABB-0000-4000-8000-0000000000FG") == nil);
}

TEST_CASE("kicad report: the JSON is KiCad's, byte for byte", "[kicad_report]") {
    const Board b = two_tracks();
    KicadReport r = report_on(b, quiet_rules(), {finding(vt::kClearance, kBothTracks, 150000)});
    r.ignored_checks.resize(1);
    CHECK(json_of(r) == R"json({
    "$schema": "https://schemas.kicad.org/drc.v1.json",
    "coordinate_units": "mm",
    "date": "2026-12-24T01:02:03",
    "ignored_checks": [
        {
            "description": "Footprint has no courtyard defined",
            "key": "missing_courtyard"
        }
    ],
    "included_severities": [
        "error",
        "warning"
    ],
    "kicad_version": "10.0.9",
    "schematic_parity": [],
    "source": "b.kicad_pcb",
    "unconnected_items": [],
    "violations": [
        {
            "description": "Clearance violation ( clearance 0.2000 mm; actual 0.1500 mm)",
            "items": [
                {
                    "description": "Track [+5V] on F.Cu, length 10.0000 mm",
                    "pos": {
                        "x": 0.0,
                        "y": 0.4
                    },
                    "uuid": "00000000-0000-4000-8000-000000000001"
                },
                {
                    "description": "Track [GND] on F.Cu, length 10.0000 mm",
                    "pos": {
                        "x": 0.0,
                        "y": 0.0
                    },
                    "uuid": "00000000-0000-4000-8000-000000000002"
                }
            ],
            "severity": "error",
            "type": "clearance"
        }
    ]
}
)json");
}

TEST_CASE("kicad report: the text report is KiCad's", "[kicad_report]") {
    const Board b = two_tracks();
    Violation wide = finding(vt::kTrackWidth, {{ItemKind::Track, 0}}, 250000, 300000);
    wide.severity = "warning";
    KicadReport r = report_on(b, quiet_rules(), {wide, finding(vt::kClearance, kBothTracks, 150000)});
    r.ignored_checks.clear();
    CHECK(text_of(r) == R"(** Drc report for b.kicad_pcb **
** Created on 2026-12-24T01:02:03 **
** Report includes: Errors, Warnings **

** Found 2 DRC violations **
[clearance]: Clearance violation ( clearance 0.2000 mm; actual 0.1500 mm)
    Local override; error
    @(0.0000 mm, 0.4000 mm): Track [+5V] on F.Cu, length 10.0000 mm
    @(0.0000 mm, 0.0000 mm): Track [GND] on F.Cu, length 10.0000 mm
[track_width]: Track width (board setup constraints min width 0.3000 mm; actual 0.2500 mm)
    Rule: board setup constraints; warning
    @(0.0000 mm, 0.0000 mm): Track [GND] on F.Cu, length 10.0000 mm

** Found 0 unconnected pads **

** Found 0 Footprint errors **

** Ignored checks **
    - None

** End of Report **
)");

    r.ignored_checks = {{"x", "Some check"}};
    CHECK_THAT(text_of(r), ContainsSubstring("** Ignored checks **\n    - Some check\n"));
}

TEST_CASE("kicad report: which severities it includes, and exclusions", "[kicad_report]") {
    const Board b = two_tracks();
    Rules rules = quiet_rules();
    rules.severities["clearance"] = "warning";
    Violation error = finding(vt::kTrackWidth, {{ItemKind::Track, 0}});
    Violation warning = finding(vt::kTrackWidth, {{ItemKind::Track, 1}});
    warning.severity = "warning";
    Violation excluded = finding(vt::kClearance, kBothTracks);
    excluded.severity = "error";  // a rule's own severity
    excluded.exclusion = 0;
    rules.exclusions.emplace_back().comment = "checked \"by hand\"";
    Violation by_rule = finding(vt::kClearance, kBothTracks);
    by_rule.rule_severity = "exclusion";
    const std::vector<Violation> all = {warning, error, excluded, by_rule};

    // KiCad's default: errors before warnings, no exclusions.
    KicadReport r = report_on(b, rules, all);
    REQUIRE(r.violations.size() == 2);
    CHECK(r.violations[0].severity == "error");
    CHECK(r.violations[1].severity == "warning");
    CHECK_THAT(json_of(r), !ContainsSubstring("excluded"));

    KicadReportOptions opt;
    opt.exclusions = true;
    r = report_on(b, rules, all, opt);
    REQUIRE(r.violations.size() == 4);
    CHECK(r.violations[0].excluded);
    CHECK(r.violations[1].excluded);
    CHECK(r.violations[0].severity == "warning");  // the board's for the type
    CHECK(r.included_severities == std::vector<std::string>{"error", "warning", "exclusion"});
    CHECK_THAT(json_of(r), ContainsSubstring("        {\n            \"comment\": \"checked \\\"by hand\\\"\",\n            \"description\": \"Clearance"));
    CHECK_THAT(json_of(r), ContainsSubstring("\"excluded\": true,\n            \"items\""));
    CHECK_THAT(text_of(r), ContainsSubstring("warning (excluded)\n"));
    CHECK_THAT(text_of(r), ContainsSubstring("\n    checked \"by hand\"\n"));
    CHECK_THAT(text_of(r), ContainsSubstring("Errors, Warnings, Exclusions"));

    opt = {};
    opt.warnings = false;
    r = report_on(b, rules, all, opt);
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].severity == "error");
    opt.errors = false;
    r = report_on(b, rules, all, opt);
    CHECK(r.violations.empty());
    CHECK_THAT(text_of(r), ContainsSubstring("** Report includes: None **"));
    CHECK_THAT(json_of(r), ContainsSubstring("\"included_severities\": [],"));
}

TEST_CASE("kicad report: ignored checks name what the project ignores and what HyperDRC lacks", "[kicad_report]") {
    const Board b = two_tracks();
    Rules rules = quiet_rules();
    rules.severities["track_width"] = "ignore";
    rules.severities["silk_overlap"] = "ignore";
    KicadReportOptions opt;
    opt.not_checked = {vt::kCreepage};
    const KicadReport r = report_on(b, rules, {}, opt);
    auto title = [&](const std::string& key) {
        for (const auto& c : r.ignored_checks)
            if (c.key == key) return c.description;
        return std::string();
    };
    CHECK(title("track_width") == "Track width");
    CHECK(title("silk_overlap") == "Silkscreen clearance");
    CHECK(title("solder_mask_bridge").empty());
    CHECK(title("courtyards_overlap").empty());
    CHECK(title("creepage") == "Creepage violation (not checked by HyperDRC)");
    CHECK(title("clearance").empty());
    CHECK(title("via_diameter").empty());  // KiCad never lists it
    CHECK(title("unresolved_variable").empty());
    CHECK(report_on(b, rules, {}).ignored_checks.size() == r.ignored_checks.size() - 1);
    rules.severities["unresolved_variable"] = "ignore";
    CHECK(report_on(b, rules, {}).ignored_checks.size() == r.ignored_checks.size());
}

TEST_CASE("kicad report: each list gets its own types, and an unknown type keeps its name", "[kicad_report]") {
    const Board b = two_tracks();
    const KicadReport r = report_on(b, quiet_rules(), {finding("unconnected_items", kBothTracks), finding("net_conflict", {{ItemKind::Track, 0}}),
                                                       finding("some_new_type", {{ItemKind::Track, 0}}), finding("missing_footprint", {})});
    REQUIRE(r.unconnected_items.size() == 1);
    REQUIRE(r.schematic_parity.size() == 2);
    REQUIRE(r.violations.size() == 1);
    CHECK(r.unconnected_items[0].description == "Missing connection between items");
    CHECK(r.schematic_parity[0].type == "net_conflict");
    CHECK(r.schematic_parity[1].items.empty());
    CHECK(r.violations[0].description == "some_new_type");
    CHECK_THAT(json_of(r), ContainsSubstring("\"items\": [],"));
}

TEST_CASE("kicad report: what each finding type says", "[kicad_report]") {
    const Board b = two_tracks();
    Rules rules = quiet_rules();
    const std::vector<ItemRef> one = {{ItemKind::Track, 0}};
    auto says = [&](const std::string& type, const std::vector<ItemRef>& items, double actual, double required) {
        return said(b, rules, finding(type, items, actual, required));
    };
    // The nets are in the order of the items, which is that of their ids.
    CHECK(says(vt::kShorting, kBothTracks, 0, 200000) == "Items shorting two nets (nets +5V and GND)");
    CHECK(says(vt::kTracksCrossing, kBothTracks, 0, 200000) == "Tracks crossing");
    CHECK(says(vt::kHolesColocated, kBothTracks, 0, 0) == "Drilled holes co-located");
    CHECK(says(vt::kHoleClearance, kBothTracks, 0, 0) ==
          "Hole clearance violation (board setup constraints hole clearance 0 mm; actual < 0)");
    CHECK(says(vt::kHoleClearance, kBothTracks, 100000, 250000) ==
          "Hole clearance violation (board setup constraints hole clearance 0.2500 mm; actual 0.1000 mm)");
    CHECK(says(vt::kEdgeClearance, kBothTracks, 0, 0) == "Board edge clearance violation");
    CHECK(says(vt::kEdgeClearance, kBothTracks, 1, 500000) ==
          "Board edge clearance violation (board setup constraints edge clearance 0.5000 mm; actual 1.000e-06 mm)");
    CHECK(says(vt::kHoleToHole, kBothTracks, 100000, 250000) ==
          "Drilled hole too close to other hole (board setup constraints min 0.2500 mm; actual 0.1000 mm)");
    CHECK(says(vt::kTrackWidth, one, 300000, 200000) == "Track width (board setup constraints max width 0.2000 mm; actual 0.3000 mm)");
    auto width = finding(vt::kTrackWidth, one, 100000, 200000);
    width.rule_label = "tuning profile 'Single'";
    CHECK(said(b, rules, width) == "Track width (board setup constraints min width 0.2000 mm; actual 0.1000 mm)");
    width.actual = 300000;
    CHECK(said(b, rules, width) == "Track width (tuning profile 'Single' max width 0.2000 mm; actual 0.3000 mm)");
    CHECK(says(vt::kViaDiameter, one, 100000, 200000) == "Via diameter (board setup constraints min diameter 0.2000 mm; actual 0.1000 mm)");
    CHECK(says(vt::kViaDiameter, one, 300000, 200000) == "Via diameter (board setup constraints max diameter 0.2000 mm; actual 0.3000 mm)");
    CHECK(says(vt::kDrill, one, 100000, 200000) == "Hole size out of range (board setup constraints min hole 0.2000 mm; actual 0.1000 mm)");
    CHECK(says(vt::kMicroviaDrill, one, 300000, 200000) ==
          "Micro via hole size out of range (board setup constraints max hole 0.2000 mm; actual 0.3000 mm)");
    CHECK(says(vt::kAnnular, one, 100000, 200000) == "Annular width (board setup constraints min annular width 0.2000 mm; actual 0.1000 mm)");
    CHECK(says(vt::kAnnular, one, 300000, 200000) == "Annular width (board setup constraints max annular width 0.2000 mm; actual 0.3000 mm)");
    CHECK(says(vt::kCreepage, kBothTracks, 100000.4, 200000) == "Creepage violation (board setup constraints creepage 0.2000 mm; actual 0.1000 mm)");
    CHECK(says(vt::kTrackSegmentLength, one, 100000, 200000) == "Track segment length (board setup constraints min length 0.2000 mm; actual 0.1000 mm)");
    CHECK(says(vt::kTrackSegmentLength, one, 300000, 200000) == "Track segment length (board setup constraints max length 0.2000 mm; actual 0.3000 mm)");
    CHECK(says(vt::kTrackAngle, kBothTracks, 45, 90) == "Track angle (board setup constraints min angle 90.000\xc2\xb0; actual 45.000\xc2\xb0)");
    CHECK(says(vt::kTrackAngle, kBothTracks, 135.00004, 135) == "Track angle (board setup constraints max angle 135\xc2\xb0; actual 135\xc2\xb0)");
    CHECK(says(vt::kTrackAngle, kBothTracks, 0.0001, 90) == "Track angle (board setup constraints min angle 90.000\xc2\xb0; actual 1.000e-04\xc2\xb0)");
    Violation both = finding(vt::kTrackAngle, kBothTracks, 60, 45);  // KiCad's text for a minimum of 120 with a maximum of 45
    both.under_min = true;
    CHECK(said(b, rules, both) == "Track angle (board setup constraints min angle 45.000\xc2\xb0; actual 60.000\xc2\xb0)");
    // Equal when rounded: KiCad then writes both in full.
    CHECK(says(vt::kTrackWidth, one, 199999, 200000) == "Track width (board setup constraints min width 0.2 mm; actual 0.199999 mm)");

    Violation area = finding(vt::kNotAllowed, {{ItemKind::Footprint, 0}});
    const Board f = read_board(Pcb().raw("(footprint \"R\" (layer \"F.Cu\") (at 1 2) (property \"Reference\" \"R1\"))").str());
    area.rule_label = "keepout area 'x'";
    KicadReport r = report_on(f, rules, {area});
    CHECK(r.violations[0].description == "Items not allowed (keepout area 'x')");
    CHECK(r.violations[0].rule == "keepout area 'x'");
    CHECK(r.violations[0].items[0].description == "Footprint R1");
    area.items = one;  // a track in a keepout: no detail
    CHECK(said(b, rules, area) == "Items not allowed");
}

TEST_CASE("kicad report: a custom rule is named", "[kicad_report]") {
    const Board b = two_tracks();
    Rules rules = quiet_rules();
    rules.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)\n(rule \"far\" (constraint clearance (min 0.3mm)))\n", {{"F.Cu"}, {"B.Cu"}}));
    Violation v = finding(vt::kClearance, kBothTracks, 150000, 300000);
    v.rule = 0;
    KicadReport r = report_on(b, rules, {v});
    CHECK(r.violations[0].description == "Clearance violation (rule 'far' clearance 0.3000 mm; actual 0.1500 mm)");
    CHECK_THAT(text_of(r), ContainsSubstring("\n    Rule: far; error\n"));
    // With a custom clearance rule KiCad names the net class for the other pairs.
    CHECK(said(b, rules, finding(vt::kClearance, kBothTracks, 150000)) ==
          "Clearance violation (netclass 'Default' clearance 0.2000 mm; actual 0.1500 mm)");
}

TEST_CASE("kicad report: an empty custom rule name is distinct from board setup and local override", "[kicad_report]") {
    const Board b = two_tracks();
    Rules rules = quiet_rules();
    rules.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1)\n"
        "(rule \"\" (constraint via_count (min 1) (max 2)))\n"
        "(rule \"\" (constraint track_width (min 0.3mm)))\n"
        "(rule \"\" (constraint disallow track))\n"
        "(rule \"\" (constraint diff_pair_gap (min 0.5mm)))\n",
        {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(rules.custom->errors.empty());

    const std::vector<ItemRef> one = {{ItemKind::Track, 0}};
    Violation few = finding(vt::kViaCount, one, 0, 1);
    few.rule = 0;
    Violation many = finding(vt::kViaCount, one, 4, 2);
    many.rule = 0;
    Violation width_custom = finding(vt::kTrackWidth, one, 250000, 300000);
    width_custom.rule = 1;
    Violation width_board = finding(vt::kTrackWidth, one, 150000, 200000);
    Violation barred = finding(vt::kNotAllowed, one);
    barred.rule = 2;
    barred.rule_label = "rule ''";
    Violation gap = finding(vt::kDiffPairGap, kBothTracks, 200000, 500000);
    gap.rule = 3;

    const KicadReport r = report_on(b, rules, {few, many, width_custom, width_board, barred, gap});
    REQUIRE(r.violations.size() == 6);
    CHECK(r.violations[0].description == "Too few vias on a connection (rule '' min count 1; actual 0)");
    CHECK(r.violations[0].has_rule);
    CHECK(r.violations[0].rule.empty());
    CHECK(r.violations[1].description == "Too many vias on a connection (rule '' max count 2; actual 4)");
    CHECK(r.violations[1].has_rule);
    CHECK(r.violations[2].description == "Track width (rule '' min width 0.3000 mm; actual 0.2500 mm)");
    CHECK(r.violations[2].has_rule);
    CHECK(r.violations[3].description == "Track width (board setup constraints min width 0.2000 mm; actual 0.1500 mm)");
    CHECK(r.violations[3].rule == "board setup constraints");
    CHECK(r.violations[4].description == "Items not allowed (rule '')");
    CHECK(r.violations[4].has_rule);
    CHECK(r.violations[5].description == "Differential pair gap out of range ( minimum gap 0.5000 mm; actual 0.2000 mm)");
    CHECK(r.violations[5].has_rule);

    const std::string rpt = text_of(r);
    CHECK_THAT(rpt, ContainsSubstring("[too_many_vias]: Too few vias on a connection (rule '' min count 1; actual 0)\n    Rule: ; error\n"));
    CHECK_THAT(rpt, ContainsSubstring("[too_many_vias]: Too many vias on a connection (rule '' max count 2; actual 4)\n    Rule: ; error\n"));
    CHECK_THAT(rpt, ContainsSubstring("[track_width]: Track width (rule '' min width 0.3000 mm; actual 0.2500 mm)\n    Rule: ; error\n"));
    CHECK_THAT(rpt, ContainsSubstring("[track_width]: Track width (board setup constraints min width 0.2000 mm; actual 0.1500 mm)\n    Rule: board setup constraints; error\n"));
    CHECK_THAT(rpt, ContainsSubstring("[items_not_allowed]: Items not allowed (rule '')\n    Rule: ; error\n"));
    CHECK_THAT(rpt, ContainsSubstring("[diff_pair_gap_out_of_range]: Differential pair gap out of range ( minimum gap 0.5000 mm; actual 0.2000 mm)\n    Rule: ; error\n"));
    CHECK_THAT(rpt, !ContainsSubstring("Local override"));
}

TEST_CASE("kicad report: where a clearance comes from", "[kicad_report]") {
    const Board b = two_tracks();
    const Violation close = finding(vt::kClearance, kBothTracks, 150000, 300000);
    Rules rules = quiet_rules();
    SECTION("the board's minimum") {
        rules.min_clearance = 300000;
        CHECK(said(b, rules, close) == "Clearance violation (board minimum clearance 0.3000 mm; actual 0.1500 mm)");
    }
    SECTION("a source that does not give the clearance is not named") {
        CHECK(said(b, rules, close) == "Clearance violation ( clearance 0.3000 mm; actual 0.1500 mm)");
    }
    SECTION("net classes") {
        rules.set_class_clearance("HV", 300000);
        rules.assignments["GND"] = {"HV"};
        CHECK(said(b, rules, close) == "Clearance violation ( clearance 0.3000 mm; actual 0.1500 mm)");
        // A class whose diff pair gap is under its clearance: KiCad evaluates every rule.
        rules.classes["HV"].diff_pair_gap = 100000;
        CHECK(said(b, rules, close) == "Clearance violation (netclass 'HV' clearance 0.3000 mm; actual 0.1500 mm)");
        rules.assignments["GND"] = {};
        rules.assignments["+5V"] = {"HV"};
        CHECK(said(b, rules, close) == "Clearance violation (netclass 'HV' clearance 0.3000 mm; actual 0.1500 mm)");
        rules.set_class_clearance("AA", 300000);
        rules.assignments["GND"] = {"AA"};  // equal clearances: the later name
        CHECK(said(b, rules, close) == "Clearance violation (netclass 'HV' clearance 0.3000 mm; actual 0.1500 mm)");
        const KicadReport r = report_on(b, rules, {finding(vt::kTracksCrossing, kBothTracks)});
        CHECK(r.violations[0].rule == "netclass 'HV'");
    }
    SECTION("a gap and a clearance from two classes of one net") {
        rules.set_class_clearance("HV", 300000);
        rules.classes["Gap"].diff_pair_gap = 100000;
        rules.classes["Gap"].priority = 5;
        rules.assignments["GND"] = {"HV", "Gap"};
        CHECK(said(b, rules, close) == "Clearance violation (netclass 'HV' clearance 0.3000 mm; actual 0.1500 mm)");
    }
    SECTION("one item has no use for a net class") {
        CHECK(said(b, rules, finding(vt::kClearance, {{ItemKind::Track, 0}})) == "Clearance violation ( clearance 0.2000 mm; actual 0.1000 mm)");
    }
}

TEST_CASE("kicad report: a differential pair's gap", "[kicad_report]") {
    Board b = two_tracks();
    b.nets[1] = "USB_P";
    b.nets[2] = "USB_N";
    Rules rules = quiet_rules();
    rules.default_diff_pair_gap = 120000;
    CHECK(said(b, rules, finding(vt::kClearance, kBothTracks, 100000, 120000)) ==
          "Clearance violation (netclass 'Default' (diff pair) clearance 0.1200 mm; actual 0.1000 mm)");
    rules.set_class_clearance("USB", 200000);
    rules.classes["USB"].diff_pair_gap = 150000;
    rules.assignments["USB_P"] = {"USB"};
    rules.assignments["USB_N"] = {"USB"};
    CHECK(said(b, rules, finding(vt::kClearance, kBothTracks, 100000, 150000)) ==
          "Clearance violation (netclass 'USB' (diff pair) clearance 0.1500 mm; actual 0.1000 mm)");
}

TEST_CASE("kicad report: the clearance of a pad, a footprint and a zone", "[kicad_report]") {
    Pcb p;
    p.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND", kId + "01");
    p.raw("(footprint \"R\" (layer \"F.Cu\") (at 0 2) (clearance 0.4) (property \"Reference\" \"R1\")"
          " (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net 2 \"+5V\") (clearance 0.6) (uuid \"" + kId + "02\"))"
          " (pad \"2\" smd rect (at 3 0) (size 1 1) (layers \"F.Cu\") (net 3 \"SIG\") (uuid \"" + kId + "03\")))");
    p.raw("(zone (net 2) (net_name \"+5V\") (layer \"F.Cu\") (uuid \"" + kId + "04\") (connect_pads (clearance 0.5))"
          " (polygon (pts (xy 20 20) (xy 30 20) (xy 30 30))))");
    const Board b = read_board(p.str());
    REQUIRE(b.pads.size() == 2);
    REQUIRE(b.zones.size() == 1);
    Rules rules = quiet_rules();
    const ItemRef track{ItemKind::Track, 0};
    CHECK(said(b, rules, finding(vt::kClearance, {track, {ItemKind::Pad, 0}}, 100000, 600000)) ==
          "Clearance violation (pad clearance 0.6000 mm; actual 0.1000 mm)");
    CHECK(said(b, rules, finding(vt::kClearance, {track, {ItemKind::Pad, 1}}, 100000, 400000)) ==
          "Clearance violation (footprint R1 clearance 0.4000 mm; actual 0.1000 mm)");
    CHECK(said(b, rules, finding(vt::kHoleClearance, {track, {ItemKind::Pad, 1}}, 100000, 400000)) ==
          "Hole clearance violation (footprint R1 clearance 0.4000 mm; actual 0.1000 mm)");
    rules.min_clearance = 700000;
    CHECK(said(b, rules, finding(vt::kClearance, {track, {ItemKind::Pad, 1}}, 100000, 700000)) ==
          "Clearance violation (board minimum clearance 0.7000 mm; actual 0.1000 mm)");
    rules.min_clearance = 0;
    // A zone is the second item, whatever the ids and the order of the finding.
    const KicadReport r = report_on(b, rules, {finding(vt::kClearance, {{ItemKind::Zone, 0}, track}, 100000, 500000)});
    CHECK(r.violations[0].description == "Clearance violation (zone clearance 0.5000 mm; actual 0.1000 mm)");
    CHECK(r.violations[0].items[0].description == "Track [GND] on F.Cu, length 10.0000 mm");
    CHECK(r.violations[0].items[1].description == "Zone [+5V] on F.Cu, priority 0");
    CHECK(r.violations[0].rule.empty());
    CHECK(place(b, {ItemKind::Zone, 0}).x == 20000000);
    // Two zones keep the order of the finding.
    const KicadReport zz = report_on(b, rules, {finding(vt::kClearance, {{ItemKind::Zone, 0}, {ItemKind::Zone, 0}}, 0, 500000)});
    CHECK(zz.violations[0].items.size() == 2);
}

TEST_CASE("kicad report: a finding names the net its item was checked with", "[kicad_report]") {
    Board b = two_tracks();
    b.nets.resize(3);
    b.nets.push_back("SIG");
    Violation v = finding(vt::kShorting, kBothTracks, 0);
    v.nets = {3, -1};  // the first track has another net than in the file
    const KicadReport r = report_on(b, quiet_rules(), {v});
    CHECK(r.violations[0].description == "Items shorting two nets (nets +5V and SIG)");
    CHECK(r.violations[0].items[1].description == "Track [SIG] on F.Cu, length 10.0000 mm");
    v.nets = {0, 2};
    CHECK(said(b, quiet_rules(), v) == "Items shorting two nets (nets +5V and <no net>)");
}

TEST_CASE("kicad report: tracks, arcs and vias", "[kicad_report]") {
    Pcb p(true, 2);
    p.arc(1, 0, 0, 1, -1, 0, 0.2, "In1.Cu", "GND").arc(1, 0, 0, -1, -1, 0, 0.2, "F.Cu", "");
    p.via(5, 6, 0.6, 0.3, "+5V").via(5, 6, 0.6, 0.3, "+5V", "F.Cu", "In1.Cu", "blind");
    p.via(5, 6, 0.6, 0.3, "+5V", "In1.Cu", "In2.Cu", "buried").via(5, 6, 0.6, 0.3, "", "F.Cu", "In1.Cu", "micro");
    const Board b = read_board(p.str());
    CHECK(item(b, {ItemKind::Track, 0}) == "Track (arc) [GND] on In1.Cu, length 3.1416 mm");
    CHECK(item(b, {ItemKind::Track, 1}) == "Track (arc) [<no net>] on F.Cu, length 3.1416 mm");
    CHECK(length(place(b, {ItemKind::Track, 0})) < 100);  // the centre
    REQUIRE(b.vias.size() == 4);
    CHECK(item(b, {ItemKind::Via, 0}) == "Via [+5V] on F.Cu - B.Cu");
    CHECK(item(b, {ItemKind::Via, 1}) == "Blind via [+5V] on F.Cu - In1.Cu");
    CHECK(item(b, {ItemKind::Via, 2}) == "Buried via [+5V] on In1.Cu - In2.Cu");
    CHECK(item(b, {ItemKind::Via, 3}) == "Micro via [<no net>] on F.Cu - In1.Cu");
    CHECK(place(b, {ItemKind::Via, 0}).y == 6000000);
}

TEST_CASE("kicad report: pads without copper use enabled layers in KiCad order", "[kicad_report]") {
    const auto b = read_board(R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (3 B.Mask user) (1 F.Mask user "Top mask"))
        (footprint "R" (layer "F.Cu") (at 0 0) (property "Reference" "J1")
            (pad "1" smd rect (at 0 0) (size 1 1) (layers "*.Mask"))
            (pad "2" smd rect (at 2 0) (size 1 1) (layers "B.Mask" "F.Paste" "Edge.Cuts"))
            (pad "3" smd rect (at 4 0) (size 1 1) (layers "F.Paste"))
            (pad "4" smd rect (at 6 0) (size 1 1) (layers "Edge.Cuts")))))");
    REQUIRE(b.pads.size() == 4);
    CHECK(item(b, {ItemKind::Pad, 0}) == "Pad [<no net>] of J1 on Top mask and others");
    CHECK(item(b, {ItemKind::Pad, 1}) == "Pad [<no net>] of J1 on B.Mask");
    CHECK(item(b, {ItemKind::Pad, 2}) == "Pad [<no net>] of J1 on no layers");
    CHECK(item(b, {ItemKind::Pad, 3}) == "Pad [<no net>] of J1 on Edge.Cuts");
}

TEST_CASE("kicad report: pads and footprints", "[kicad_report]") {
    Pcb p(true, 2);
    auto pad = [](const std::string& number, const std::string& kind, const std::string& layers, const std::string& more = "") {
        return " (pad \"" + number + "\" " + kind + " (at 0 0) (size 1 1) (layers " + layers + ")" + more + ")";
    };
    p.raw("(footprint \"R\" (layer \"F.Cu\") (at 3 4) (property \"Reference\" \"J1\")" + pad("1", "thru_hole circle", "\"*.Cu\"", " (drill 0.5) (net 1 \"GND\")") +
          pad("", "np_thru_hole circle", "\"*.Cu\"", " (drill 1)") + pad("2", "smd rect", "\"B.Cu\"") + pad("", "smd rect", "\"F.Cu\" \"B.Cu\"") +
          pad("4", "smd rect", "\"*.Cu\"") + ")");
    p.raw("(footprint \"R\" (layer \"F.Cu\") (at 7 8))");
    const Board b = read_board(p.str());
    REQUIRE(b.pads.size() == 5);
    CHECK(item(b, {ItemKind::Pad, 0}) == "PTH pad 1 [GND] of J1");
    CHECK(item(b, {ItemKind::Pad, 1}) == "NPTH pad of J1");
    CHECK(item(b, {ItemKind::Pad, 2}) == "Pad 2 [<no net>] of J1 on B.Cu");
    CHECK(item(b, {ItemKind::Pad, 3}) == "Pad [<no net>] of J1 on F.Cu and others");
    CHECK(item(b, {ItemKind::Pad, 4}) == "Pad 4 [<no net>] of J1 on all copper layers");
    CHECK(place(b, {ItemKind::Pad, 0}).x == 3000000);
    CHECK(item(b, {ItemKind::Footprint, 1}) == "Footprint <no reference designator>");
    CHECK(place(b, {ItemKind::Footprint, 1}).y == 8000000);
}

TEST_CASE("kicad report: zones and rule areas", "[kicad_report]") {
    Pcb p(true, 2);
    auto zone = [](const std::string& layers, const std::string& more) {
        return "(zone (net 1) (net_name \"GND\") (layers " + layers + ") " + more + " (polygon (pts (xy 0 0) (xy 9 0) (xy 9 9))))";
    };
    p.raw(zone("\"F.Cu\"", "(name \"plane\") (priority 3)")).raw(zone("\"F.Cu\" \"B.Cu\"", ""));
    p.raw(zone("\"F.Cu\" \"In1.Cu\" \"B.Cu\"", "")).raw(zone("\"*.Cu\"", ""));
    p.raw(zone("\"F.Cu\"", "(attr (teardrop (type padvia)))"));
    const std::string keepout = "(keepout (tracks not_allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))";
    p.raw(zone("\"F.Cu\"", keepout)).raw(zone("\"F.Cu\"", "(name \"quiet\") " + keepout));
    const Board b = read_board(p.str());
    std::vector<std::string> texts;
    for (int i = 0; i < static_cast<int>(b.zones.size()); ++i) texts.push_back(item(b, {ItemKind::Zone, i}));
    CHECK(texts == std::vector<std::string>{"Zone 'plane' [GND] on F.Cu, priority 3", "Zone [GND] on F.Cu and B.Cu, priority 0",
                                            "Zone [GND] on F.Cu, B.Cu and In1.Cu, priority 0", "Zone [GND] on F.Cu, B.Cu and 2 more, priority 0",
                                            "Teardrop [GND] on F.Cu", "Rule Area on F.Cu", "Rule area 'quiet' on F.Cu"});
}

TEST_CASE("kicad report: a straight arc is a segment at its start", "[kicad_report]") {
    Pcb p(false);
    p.raw("(gr_arc (start 0 0) (mid 10 -0.01) (end 20 0) (layer Edge.Cuts))");
    p.raw("(footprint F (layer F.Cu) (at 50 20 90) (property Reference E1)"
          " (fp_arc (start 1 2) (mid 2 2) (end 3 2) (layer Edge.Cuts)))");
    const Board b = read_board(p.str());
    REQUIRE(b.edges.size() == 2);
    CHECK(item(b, {ItemKind::Edge, 0}) == "Segment on Edge.Cuts");
    CHECK(length(place(b, {ItemKind::Edge, 0})) == 0);
    CHECK(item(b, {ItemKind::Edge, 1}) == "Segment of E1 on Edge.Cuts");
    CHECK(length(place(b, {ItemKind::Edge, 1}) - Vec{52e6, 19e6}) == 0);
}

TEST_CASE("kicad report: the board outline", "[kicad_report]") {
    const std::string rest = " (stroke (width 0.05) (type default)) (fill none) (layer \"Edge.Cuts\") (uuid \"" + kId + "09\"))";
    Pcb p;
    p.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND", kId + "01");
    p.raw("(gr_line (start 1 2) (end 5 2)" + rest).raw("(gr_arc (start 21 0) (mid 20 1) (end 19 0)" + rest);
    p.raw("(gr_circle (center 30 5) (end 31 5)" + rest).raw("(gr_rect (start 42 3) (end 40 1)" + rest);
    p.raw("(gr_poly (pts (xy 50 0) (xy 51 0) (xy 51 1))" + rest);
    p.raw("(footprint \"R\" (layer \"F.Cu\") (at 60 0 90) (property \"Reference\" \"E1\") (fp_rect (start 0 0) (end 2 1)" + rest + ")");
    p.raw("(footprint \"R\" (layer \"F.Cu\") (at 70 0 30) (property \"Reference\" \"E2\") (fp_rect (start 2 1) (end 0 0)" + rest +
          " (fp_arc (start 1 0) (mid 0 1) (end -1 0)" + rest + ")");
    const Board b = read_board(p.str());
    std::vector<std::string> texts;
    std::vector<Vec> at;
    for (std::size_t i = 0; i < b.edges.size(); ++i) {
        if (i && b.edges[i].item == b.edges[i - 1].item) {
            CHECK((b.edges[i].at.x == b.edges[i - 1].at.x && b.edges[i].at.y == b.edges[i - 1].at.y));  // one item, one position
            continue;
        }
        texts.push_back(item(b, {ItemKind::Edge, static_cast<int>(i)}));
        at.push_back(place(b, {ItemKind::Edge, static_cast<int>(i)}));
    }
    REQUIRE(texts == std::vector<std::string>{"Segment on Edge.Cuts", "Arc on Edge.Cuts", "Circle on Edge.Cuts", "Rectangle on Edge.Cuts",
                                              "Polygon on Edge.Cuts", "Rectangle of E1 on Edge.Cuts", "Polygon of E2 on Edge.Cuts",
                                              "Arc of E2 on Edge.Cuts"});
    auto near = [](Vec p, double x, double y) { return length(p - Vec{x * 1e6, y * 1e6}) < 100; };
    CHECK(near(at[0], 1, 2));
    CHECK(near(at[1], 20, 0));  // the centre
    CHECK(near(at[2], 30, 5));
    CHECK(near(at[3], 42, 3));
    CHECK(near(at[4], 50, 0));
    CHECK(near(at[5], 60, 0));
    CHECK(near(at[6], 70, 0));  // a turned rectangle: its corner with the least x and y
    CHECK(near(at[7], 70, 0));

    // KiCad names the outline first.
    Violation v = finding(vt::kEdgeClearance, {{ItemKind::Track, 0}, {ItemKind::Edge, 0}}, 100000, 500000);
    v.outline = 1;
    v.nets = {1, -1};
    const KicadReport r = report_on(b, quiet_rules(), {v});
    CHECK(r.violations[0].items[0].description == "Segment on Edge.Cuts");
    CHECK(r.violations[0].items[1].description == "Track [GND] on F.Cu, length 10.0000 mm");
}

TEST_CASE("kicad report: a Bezier and rounded rectangles use the position of the graphic", "[kicad_report]") {
    Pcb p(false);
    p.raw("(gr_curve (pts (xy 5 10) (xy 5 18) (xy 15 18) (xy 15 10)) (layer Edge.Cuts))");
    p.raw("(gr_rect (start 20 10) (end 0 0) (radius 2) (fill no) (layer Edge.Cuts))");
    p.raw("(footprint F (layer F.Cu) (at 50 20 30) (fp_rect (start 0 0) (end 10 5) (radius 1) (fill no) (layer Edge.Cuts)))");
    const Board b = read_board(p.str());
    REQUIRE(b.edges.size() == 17);
    CHECK(item(b, {ItemKind::Edge, 0}) == "Curve on Edge.Cuts");
    CHECK(place(b, {ItemKind::Edge, 0}).y == 10e6);
    CHECK(length(place(b, {ItemKind::Edge, 4}) - Vec{20e6, 10e6}) == 0);
    CHECK(length(place(b, {ItemKind::Edge, 10}) - b.edges[16].a) < 100);
}

TEST_CASE("kicad report: the board's own layer names", "[kicad_report]") {
    const Board b = read_board(
        "(kicad_pcb (version 20241229) (layers (0 \"F.Cu\" signal \"Top\") (2 \"B.Cu\" signal) (25 \"Edge.Cuts\" user \"Outline\")) (net 0 \"\")"
        " (segment (start 0 0) (end 1 0) (width 0.2) (layer \"F.Cu\") (net 0))"
        " (gr_line (start 1 2) (end 5 2) (stroke (width 0.05) (type default)) (layer \"Edge.Cuts\")))");
    CHECK(b.edge_user_name == "Outline");
    CHECK(item(b, {ItemKind::Track, 0}) == "Track [<no net>] on Top, length 1.0000 mm");
    CHECK(item(b, {ItemKind::Edge, 0}) == "Segment on Outline");
}

TEST_CASE("kicad report: the date is the local time when none is given", "[kicad_report]") {
    const KicadReport r = make_kicad_report(two_tracks(), quiet_rules(), DrcResult{}, "b.kicad_pcb");
    REQUIRE(r.date.size() == 19);
    CHECK(r.date[4] == '-');
    CHECK(r.date[10] == 'T');
    CHECK(r.date[13] == ':');
}

TEST_CASE("kicad report: courtyards_overlap orders footprints by UUID", "[kicad_report]") {
    Pcb p;
    p.raw("(footprint \"L:A\" (layer \"F.Cu\") (at 0 0) (uuid \"ffffffff-0000-4000-8000-000000000001\") (property \"Reference\" \"A\" (at 0 0) (layer \"F.SilkS\")))");
    p.raw("(footprint \"L:B\" (layer \"F.Cu\") (at 2 0) (uuid \"00000001-0000-4000-8000-000000000002\") (property \"Reference\" \"B\" (at 0 0) (layer \"F.SilkS\")))");
    const Board b = read_board(p.str());
    Violation v = finding(vt::kCourtyardsOverlap, {{ItemKind::Footprint, 0}, {ItemKind::Footprint, 1}}, 0, 0);
    const KicadReport r = report_on(b, quiet_rules(), {v});
    REQUIRE(r.violations.size() == 1);
    REQUIRE(r.violations[0].items.size() == 2);
    CHECK(r.violations[0].items[0].uuid == "00000001-0000-4000-8000-000000000002");
    CHECK(r.violations[0].items[1].uuid == "ffffffff-0000-4000-8000-000000000001");
}

TEST_CASE("kicad report: schematic parity descriptions use KiCad's message verbatim", "[kicad_report]") {
    Pcb p;
    p.raw("(footprint \"L:R\" (layer \"F.Cu\") (at 10 20) (uuid \"" + kId + "01\")"
          " (property \"Reference\" \"R1\" (at 0 0) (layer \"F.SilkS\"))"
          " (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net 1 \"A\") (uuid \"" + kId + "02\")))");
    const Board b = read_board(p.str());
    const std::vector<std::tuple<std::string, std::string, std::vector<ItemRef>>> cases = {
        {vt::kMissingFootprint, "Missing footprint R3 (3k3)", {}},
        {vt::kDuplicateFootprints, "Duplicate footprints", {{ItemKind::Footprint, 0}, {ItemKind::Footprint, 0}}},
        {vt::kExtraFootprint, "Extra footprint", {{ItemKind::Footprint, 0}}},
        {vt::kNetConflict, "Pad net (B) doesn't match net given by schematic (A)", {{ItemKind::Pad, 0}}},
        {vt::kSymbolMismatch, "Value (R5) doesn't match symbol value (2k2)", {{ItemKind::Footprint, 0}}},
        {vt::kFieldMismatch, "Missing symbol field 'MPN' in footprint", {{ItemKind::Footprint, 0}}},
        {vt::kFiltersMismatch, "hyperdrc:R doesn't match symbol's footprint filters (C_*)", {{ItemKind::Footprint, 0}}},
    };
    std::vector<Violation> found;
    for (const auto& [type, msg, items] : cases) {
        Violation v = finding(type, items, 0, 0);
        v.message = msg;
        v.severity = type == vt::kMissingFootprint ? "error" : "warning";
        found.push_back(std::move(v));
    }
    const KicadReport r = report_on(b, quiet_rules(), found);
    REQUIRE(r.violations.empty());
    REQUIRE(r.schematic_parity.size() == cases.size());
    for (const auto& [type, msg, _] : cases) {
        const auto it = std::find_if(r.schematic_parity.begin(), r.schematic_parity.end(),
                                     [&](const KicadFinding& f) { return f.type == type; });
        REQUIRE(it != r.schematic_parity.end());
        CHECK(it->description == msg);
    }
    const std::string text = text_of(r);
    CHECK_THAT(text, ContainsSubstring("[missing_footprint]: Missing footprint R3 (3k3)\n"));
    CHECK_THAT(text, ContainsSubstring("[net_conflict]: Pad net (B) doesn't match net given by schematic (A)\n"));
}

TEST_CASE("kicad report: footprint zones are omitted from violation items like BOARD::FillItemMap", "[kicad_report]") {
    Pcb p(false);
    p.raw(R"((zone (net 1) (net_name "A") (layer "F.Cu") (uuid "d0de6f5f-bfbf-5276-a5f1-9b29f6ebc976")
               (polygon (pts (xy 0 0) (xy 5 0) (xy 5 5) (xy 0 5))))
             (footprint "hyperdrc:FP" (layer "F.Cu") (at 0 0) (uuid "b2d384e5-fdf8-57be-ab98-01b0fec938fb")
               (property "Reference" "U1" (at 0 0) (layer "F.SilkS"))
               (zone (net 1) (net_name "A") (layer "F.Cu") (uuid "131406dc-7de4-5248-be42-018b2b7e7964")
                 (polygon (pts (xy 4 4) (xy 9 4) (xy 9 9) (xy 4 9))))
               (zone (net 1) (net_name "A") (layer "F.Cu") (uuid "13333a15-cf72-59a9-8ed9-e1f9728cabae")
                 (polygon (pts (xy 4 4) (xy 9 4) (xy 9 9) (xy 4 9))))))");
    const Board b = read_board(p.str());
    REQUIRE(b.zones.size() == 3);
    Violation mixed = finding(vt::kZonesIntersect, {{ItemKind::Zone, 0}, {ItemKind::Zone, 1}}, 0, 0);
    Violation both_fp = finding(vt::kZonesIntersect, {{ItemKind::Zone, 1}, {ItemKind::Zone, 2}}, 0, 0);
    const KicadReport r = report_on(b, quiet_rules(), {mixed, both_fp});
    REQUIRE(r.violations.size() == 2);
    REQUIRE(r.violations[0].items.size() == 1);
    CHECK(r.violations[0].items[0].uuid == "d0de6f5f-bfbf-5276-a5f1-9b29f6ebc976");
    CHECK(r.violations[1].items.empty());
}

TEST_CASE("Silkscreen and mask graphics have no net label in the KiCad report", "[kicad_report][silk]") {
    const auto b = read_board(R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (1 F.Mask user))
        (gr_line (start 1 2) (end 3 4) (layer F.SilkS) (width 0.1))
        (gr_line (start 3 4) (end 5 6) (layer F.Mask) (width 0.1))))");
    const auto v = finding(vt::kSilkMask, {{ItemKind::Graphic, 0}, {ItemKind::MaskGraphic, 0}}, 0, 0);
    const auto report = report_on(b, quiet_rules(), {v});
    const auto& items = report.violations.at(0).items;
    REQUIRE(items.size() == 2);
    CHECK(items[0].description == "Segment on F.Silkscreen");
    CHECK(items[1].description == "Segment on F.Mask");
}

TEST_CASE("Silk findings use the last pad with a given UUID", "[kicad_report][silk]") {
    const auto b = read_board(R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user))
        (footprint SW (layer F.Cu) (at 0 0) (property "Reference" "SW1" (at 0 0) (layer F.SilkS))
            (pad 4 thru_hole circle (at 1 2) (size 1.2 1.2) (drill 0.9) (layers *.Cu *.Mask)
                (uuid "00000000-0000-4000-8000-000000000001"))
            (pad 4 smd rect (at 3 4) (size 1 1.5) (layers F.Cu F.Mask)
                (uuid "00000000-0000-4000-8000-000000000001")))))");
    const auto v = finding(vt::kSilkMask, {{ItemKind::Text, 0}, {ItemKind::Pad, 0}}, 0, 0);
    const auto report = report_on(b, quiet_rules(), {v});
    const auto& pad = report.violations.at(0).items.at(1);
    CHECK(pad.pos.x == 3000000);
    CHECK(pad.pos.y == 4000000);
    CHECK(pad.description == "Pad 4 [<no net>] of SW1 on F.Cu");
}
