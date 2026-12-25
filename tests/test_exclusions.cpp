// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// The DRC exclusions of the project file. The marker positions here are those of KiCad 10.0.9;
// tests/kicad/exclusions has the same cases for the comparison with kicad-cli.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <sstream>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/cli.hpp"
#include "hd/dru.hpp"
#include "hd/exclusions.hpp"
#include "hd/json.hpp"
#include "hd/project.hpp"
#include "hd/report.hpp"

using namespace hd;
using Catch::Matchers::ContainsSubstring;
using hd::test::Pcb;

namespace {
const std::string kNil(kNilUuid);
std::string id(int n) {
    std::string d = std::to_string(n);
    return "e1000000-0000-4000-8000-" + std::string(12 - d.size(), '0') + d;
}
std::string text(const std::string& type, long long x, long long y, const std::string& main, const std::string& aux = kNil) {
    return type + "|" + std::to_string(x) + "|" + std::to_string(y) + "|" + main + "|" + aux;
}
std::string via(int n, double x, double y, double size, double drill, int net) {
    std::ostringstream s;
    s << "(via (at " << x << " " << y << ") (size " << size << ") (drill " << drill << ") (layers \"F.Cu\" \"B.Cu\") (net " << net << ") (uuid \""
      << id(n) << "\"))";
    return s.str();
}
std::string edge_rect(int n) {
    return "(gr_rect (start 0 0) (end 80 50) (stroke (width 0.05) (type default)) (fill none) (layer \"Edge.Cuts\") (uuid \"" + id(n) + "\"))";
}
// A keepout for tracks and vias, 10 mm square.
std::string keepout(int n, double x, double y) {
    std::ostringstream s;
    s << "(zone (net 0) (net_name \"\") (layers \"F.Cu\" \"B.Cu\") (uuid \"" << id(n) << "\") (name \"k" << n << "\") (keepout (tracks not_allowed) "
      << "(vias not_allowed) (pads allowed) (copperpour allowed) (footprints allowed)) (polygon (pts (xy " << x << " " << y << ") (xy " << x + 10 << " " << y
      << ") (xy " << x + 10 << " " << y + 10 << ") (xy " << x << " " << y + 10 << "))))";
    return s.str();
}
struct Case {
    Rules rules;
    DrcOptions opt;
    Case() {
        rules.clearance = rules.hole_to_hole = 0;
        rules.min_clearance = rules.min_track_width = rules.min_via_diameter = rules.min_drill = rules.min_annular = 0;
        rules.hole_clearance = rules.edge_clearance = 0;
        opt.threads = 1;
    }
    DrcResult run(const Pcb& p, const std::vector<std::string>& exclusions) {
        rules.exclusions.clear();
        for (const auto& t : exclusions) {
            auto e = parse_exclusion(t);
            REQUIRE(e);
            e->comment = "why";
            rules.exclusions.push_back(*e);
        }
        return run_drc(read_board(p.str()), rules, opt);
    }
};
std::size_t excluded(const DrcResult& r, const std::string& type) {
    return static_cast<std::size_t>(std::count_if(r.violations.begin(), r.violations.end(), [&](const Violation& v) { return v.type == type && v.excluded(); }));
}
struct Run {
    int rc;
    std::string out, err;
};
Run cli(std::vector<std::string> args) {
    std::ostringstream o, e;
    const int rc = run_cli(args, o, e);
    return {rc, o.str(), e.str()};
}
Pcb thin_tracks() {
    Pcb p;
    p.segment(5, 5, 15, 5, 0.1, "F.Cu", "SIG", id(1)).segment(20, 5, 30, 5, 0.1, "F.Cu", "SIG", id(2));
    return p;
}
std::string project(const std::string& list) {
    return R"({"board": {"design_settings": {"rules": {"min_track_width": 0.15}, "drc_exclusions": [)" + list + "]}}}";
}
}  // namespace

TEST_CASE("exclusions: uuids as KiCad compares them", "[exclusions]") {
    CHECK(canonical_uuid("E1000000-0000-4000-8000-00000000000A") == "e1000000-0000-4000-8000-00000000000a");
    CHECK(canonical_uuid("e100000000004000800000000000000a") == "e1000000-0000-4000-8000-00000000000a");
    CHECK(canonical_uuid("5C2A1B3D") == "00000000-0000-0000-0000-00005c2a1b3d");  // a KiCad 5 timestamp
    CHECK(canonical_uuid("1") == "00000000-0000-0000-0000-000000000001");
    for (const char* bad : {"", "edge-rect", "g", "123456789", "e1000000x0000-4000-8000-00000000000a", "e1000000-0000-4000-8000-00000000000z"})
        CHECK(canonical_uuid(bad).empty());
}

TEST_CASE("exclusions: one serialized text", "[exclusions]") {
    const auto e = parse_exclusion(text("clearance", -5, 10200000, id(1), id(2)));
    REQUIRE(e);
    CHECK(e->type == "clearance");
    CHECK((e->x == -5 && e->y == 10200000));
    CHECK((e->main == id(1) && e->aux == id(2)));
    CHECK(e->comment.empty());
    CHECK(parse_exclusion(text("track_width", -2147483648LL, 2147483647LL, id(1))));

    for (const std::string& bad : {std::string(), std::string("clearance"), "clearance|1|2|" + id(1), text("", 1, 2, id(1)), text("x", 2147483648LL, 2, id(1)),
                                   "x|1.5|2|" + id(1) + "|" + kNil, "x||2|" + id(1) + "|" + kNil, "x|-|2|" + id(1) + "|" + kNil,
                                   "x|12345678901|2|" + id(1) + "|" + kNil, text("x", 1, 2, "no uuid"), text("x", 1, 2, id(1), ""),
                                   text("via_diameter", 1, 2, id(1))})
        CHECK_FALSE(parse_exclusion(bad));

    // The types whose text has more or other fields.
    const auto sliver = parse_exclusion(text("copper_sliver", 1, 2, id(1), "F.Cu"));
    REQUIRE(sliver);
    CHECK(sliver->aux == kNil);
    const auto open = parse_exclusion("unconnected_items|1|2|F.Cu|3|" + id(1) + "|" + id(2));
    REQUIRE(open);
    CHECK((open->main == id(1) && open->aux == id(2)));
    CHECK(parse_exclusion(text("unconnected_items", 1, 2, id(3), id(4)))->main == id(3));
}

TEST_CASE("exclusions: the list in the project, in both forms", "[exclusions]") {
    const std::string a = text("track_width", 1, 2, id(1)), b = text("clearance", 1, 2, id(1), id(2));
    std::size_t skipped = 0;
    const auto list = read_exclusions(parse_json("[\"" + a + "\", [\"" + b + "\", \"first\"], [\"" + b + "\", \"last | \\u00b5\"], \"" + b +
                                                 "\", [\"" + a + "\"], 5, [], [7, \"x\"], {}, null, \"bad\"]"),
                                      &skipped);
    REQUIRE(list.size() == 2);  // sorted, each one once
    CHECK((list[0].type == "clearance" && list[0].comment == "last | \xc2\xb5"));
    CHECK((list[1].type == "track_width" && list[1].comment.empty()));
    CHECK(skipped == 6);
    CHECK(read_exclusions(parse_json("{}")).empty());

    Rules r;
    std::vector<std::string> notes;
    apply_project(parse_json(project("\"" + a + "\", \"" + text("via_diameter", 1, 2, id(1)) + "\"")), r, notes);
    CHECK(r.exclusions.size() == 1);
    REQUIRE(notes.size() == 1);
    CHECK_THAT(notes[0], ContainsSubstring("1 DRC exclusion in the project not used"));
}

TEST_CASE("exclusions: a finding matches at its exact position only", "[exclusions]") {
    Case c;
    c.rules.min_track_width = 150000;
    const auto r = c.run(thin_tracks(), {text("track_width", 10000000, 5000000, id(1)), text("track_width", 25000001, 5000000, id(2))});
    REQUIRE(r.violations.size() == 2);
    CHECK(r.excluded == 1);
    CHECK(r.exclusions_unconfirmed == 0);
    CHECK(r.violations[0].excluded());
    CHECK(exclusion_comment(c.rules, r.violations[0]) == "why");
    CHECK(r.violations[1].exclusion == Violation::kNotExcluded);  // its marker is 1 nm away
    CHECK(exclusion_comment(c.rules, r.violations[1]).empty());
    CHECK(count_by_type(r) == std::map<std::string, std::size_t>{{"track_width", 1}});
    // Another type, another item.
    CHECK(c.run(thin_tracks(), {text("clearance", 10000000, 5000000, id(1)), text("track_width", 10000000, 5000000, id(3))}).excluded == 0);
}

TEST_CASE("exclusions: a pair matches in KiCad's order only", "[exclusions]") {
    Case c;
    c.rules.clearance = 200000;
    // The item with the higher uuid comes first in the file: the order is by uuid.
    Pcb p;
    p.segment(5, 10.3, 15, 10.3, 0.2, "F.Cu", "+5V", id(2)).segment(5, 10, 15, 10, 0.2, "F.Cu", "GND", id(1));
    CHECK(c.run(p, {text("clearance", 5000000, 10000000, id(1), id(2))}).excluded == 1);
    const auto reversed = c.run(p, {text("clearance", 5000000, 10000000, id(2), id(1))});
    CHECK(reversed.excluded == 0);
    CHECK(reversed.exclusions_unconfirmed == 0);
    CHECK(c.run(p, {text("clearance", 5000000, 10000001, id(1), id(2))}).excluded == 0);
    CHECK(c.run(p, {text("shorting_items", 5000000, 10000000, id(1), id(2))}).excluded == 0);
}

TEST_CASE("exclusions: copper and hole clearance of one pair", "[exclusions]") {
    Case c;
    c.rules.clearance = 200000;
    c.rules.hole_clearance = 250000;
    Pcb p;
    p.segment(20, 30, 30, 30, 0.2, "F.Cu", "GND", id(1)).raw(via(2, 25, 30.45, 0.5, 0.3, 2));
    const std::string gap = text("clearance", 25000000, 30000000, id(1), id(2)), hole = text("hole_clearance", 25000000, 30000000, id(1), id(2));
    REQUIRE(c.run(p, {}).violations.size() == 1);
    // KiCad stops at the clearance finding, so an exclusion for the hole is for no finding.
    CHECK(c.run(p, {gap}).excluded == 1);
    CHECK(c.run(p, {hole}).excluded == 0);
    // With --all-track-errors KiCad continues: each is a finding of its own.
    c.opt.all_track_errors = true;
    const auto r = c.run(p, {gap});
    CHECK(r.violations.size() == 2);
    CHECK(excluded(r, "clearance") == 1);
    CHECK(excluded(r, "hole_clearance") == 0);
}

TEST_CASE("exclusions: vias, holes and the board edge", "[exclusions]") {
    Case c;
    c.rules.hole_to_hole = 250000;
    c.rules.min_drill = 200000;
    c.rules.min_annular = 100000;
    c.rules.edge_clearance = 500000;
    Pcb p;
    p.raw(edge_rect(99)).raw(via(31, 40, 10, 0.5, 0.3, 1)).raw(via(32, 40.5, 10, 0.5, 0.3, 1)).raw(via(33, 45, 10, 0.5, 0.15, 1));
    p.raw(via(34, 50, 10, 0.4, 0.25, 1)).raw(via(35, 60, 10, 0.5, 0.3, 1)).raw(via(36, 60, 10, 0.5, 0.3, 1)).raw(via(41, 0.6, 30, 0.5, 0.3, 1));
    p.segment(0.4, 40, 10, 40, 0.2, "F.Cu", "GND", id(42));
    const std::vector<std::string> all{
        text("hole_to_hole", 40000000, 10000000, id(31), id(32)), text("drill_out_of_range", 45000000, 10000000, id(33)),
        text("annular_width", 50000000, 10000000, id(34)),        text("holes_co_located", 60000000, 10000000, id(35), id(36)),
        text("copper_edge_clearance", 0, 30000000, id(99), id(41)), text("copper_edge_clearance", 400000, 40000000, id(99), id(42))};
    const auto r = c.run(p, all);
    CHECK(r.violations.size() == all.size());
    CHECK(r.excluded == all.size());
    const auto none = c.run(p, {text("hole_to_hole", 40500000, 10000000, id(32), id(31)), text("copper_edge_clearance", 0, 30000000, id(41), id(99)),
                                text("copper_edge_clearance", 0, 30000000, id(98), id(41))});
    CHECK(none.excluded == 0);
    CHECK(none.exclusions_unconfirmed == 0);
}

TEST_CASE("exclusions: an item near two outline pieces needs an exclusion for each", "[exclusions]") {
    // KiCad stops at one of the two, and which one depends on its search tree.
    Case c;
    c.rules.edge_clearance = 500000;
    auto line = [](int n, const std::string& from, const std::string& to) {
        return "(gr_line (start " + from + ") (end " + to + ") (stroke (width 0.05) (type default)) (layer \"Edge.Cuts\") (uuid \"" + id(n) + "\"))";
    };
    Pcb p;
    p.raw(line(91, "0 0", "80 0")).raw(line(92, "80 0", "80 50")).raw(line(94, "0 50", "0 0"));
    // The far side is an arc, for which no marker position is known. It does not matter here.
    p.raw("(gr_arc (start 80 50) (mid 40 55) (end 0 50) (stroke (width 0.05) (type default)) (layer \"Edge.Cuts\") (uuid \"" + id(93) + "\"))");
    // Neither does a slot 3 m away, which KiCad tests as an outline piece too.
    p.raw("(footprint \"f\" (layer \"F.Cu\") (uuid \"" + id(95) + "\") (at -2100 -2100) (pad \"\" np_thru_hole oval (at 0 0) (size 2 1) (drill oval 2 1) "
          "(layers \"*.Cu\" \"*.Mask\") (uuid \"" + id(96) + "\")))");
    p.raw(via(41, 0.6, 0.6, 0.5, 0.3, 1));
    const std::string top = text("copper_edge_clearance", 600000, 0, id(91), id(41)), left = text("copper_edge_clearance", 0, 600000, id(94), id(41));
    REQUIRE(c.run(p, {}).violations.size() == 1);
    for (const auto& one : {top, left}) {
        const auto r = c.run(p, {one});
        CHECK(r.excluded == 0);
        CHECK(r.exclusions_unconfirmed == 1);
    }
    CHECK(c.run(p, {top, left}).excluded == 1);
    // 1 nm away from each marker: a new finding.
    const auto moved = c.run(p, {text("copper_edge_clearance", 600001, 0, id(91), id(41)), text("copper_edge_clearance", 0, 600001, id(94), id(41))});
    CHECK(moved.excluded == 0);
    CHECK(moved.exclusions_unconfirmed == 0);
}

// Each position in this project is KiCad's own: kicad-cli 10.0.9 excludes every one of these findings.
TEST_CASE("exclusions: pads and holes, on the fixture exclusion_pads", "[exclusions]") {
    const std::filesystem::path board = std::filesystem::path(HD_TEST_KICAD) / "exclusion_pads.kicad_pcb";
    const Board b = load_board(board);
    Rules rules;
    std::vector<std::string> notes;
    load_project(project_for(board), rules, notes);
    DrcOptions opt;
    opt.threads = 1;
    opt.all_track_errors = true;
    REQUIRE(rules.exclusions.size() == 27);
    const auto all = run_drc(b, rules, opt);
    CHECK(all.violations.size() == 26);  // a pad and a via have two markers for their holes
    CHECK(all.excluded == 26);
    CHECK(all.exclusions_unconfirmed == 0);
    opt.all_track_errors = false;
    const auto first = run_drc(b, rules, opt);
    CHECK(first.excluded == first.violations.size());
    CHECK(first.violations.size() == 24);

    // Each one that moves by 1 nm is a new finding, and no other one changes.
    opt.all_track_errors = true;
    for (std::size_t i = 0; i < rules.exclusions.size(); ++i) {
        Rules moved = rules;
        ++moved.exclusions[i].y;
        const auto r = run_drc(b, moved, opt);
        CAPTURE(moved.exclusions[i].type, moved.exclusions[i].main);
        CHECK(r.excluded == 25);
        CHECK(r.exclusions_unconfirmed == 0);
    }
}

TEST_CASE("exclusions: pads, outlines and distances with no known position", "[exclusions]") {
    Case c;
    c.rules.clearance = 200000;
    c.rules.edge_clearance = 500000;
    auto pad = [](int n, double x, double y, int net, const std::string& shape, const std::string& more) {
        std::ostringstream s;
        s << "(footprint \"f\" (layer \"F.Cu\") (uuid \"" << id(n + 100) << "\") (at " << x << " " << y << ") (pad \"1\" smd " << shape
          << " (at 0 0) (size 1 1) (layers \"F.Cu\") " << more << " (net " << net << " \"N\") (uuid \"" << id(n) << "\")))";
        return s.str();
    };
    auto unconfirmed = [&](const Pcb& p, const std::string& type, int main, int aux) {
        const auto r = c.run(p, {text(type, 1, 1, id(main), id(aux))});
        CHECK(r.violations.size() == 1);
        CHECK(r.excluded == 0);
        return r.exclusions_unconfirmed == 1;
    };
    const std::string chamfered = "(roundrect_rratio 0.1) (chamfer_ratio 0.2) (chamfer top_left)";
    Pcb p;
    p.raw(pad(1, 10, 10, 1, "roundrect", chamfered)).raw(pad(2, 11.1, 10, 2, "rect", ""));
    CHECK(unconfirmed(p, "clearance", 1, 2));
    Pcb far;  // KiCad's integers are 32 bits wide; past 1 m the products here could be too large
    far.segment(1500, 10, 1510, 10, 0.2, "F.Cu", "GND", id(1)).segment(1500, 10.3, 1510, 10.3, 0.2, "F.Cu", "+5V", id(2));
    CHECK(unconfirmed(far, "clearance", 1, 2));
    // KiCad does not put the corners of a footprint's rectangle in order.
    Pcb rect;
    rect.raw("(footprint \"f\" (layer \"F.Cu\") (uuid \"" + id(98) + "\") (at 0 0) (fp_rect (start 0 0) (end 80 50) (stroke (width 0.05) (type default)) "
             "(fill none) (layer \"Edge.Cuts\") (uuid \"" + id(99) + "\")))");
    rect.segment(0.4, 20, 10, 20, 0.2, "F.Cu", "GND", id(1));
    CHECK(unconfirmed(rect, "copper_edge_clearance", 99, 1));
    Pcb chamfer;
    chamfer.raw(edge_rect(99)).raw(pad(1, 0.8, 20, 1, "roundrect", chamfered));
    CHECK(unconfirmed(chamfer, "copper_edge_clearance", 99, 1));
    // No front copper and no drill. There is no shape for KiCad's marker on the first layer.
    Pcb no_drill;
    no_drill.raw(edge_rect(99)).raw("(footprint \"f\" (layer \"F.Cu\") (uuid \"" + id(101) + "\") (at 0.8 20) "
                                   "(pad \"1\" thru_hole circle (at 0 0) (size 1 1) (drill 0) (layers \"B.Cu\") (uuid \"" + id(1) + "\")))");
    CHECK(unconfirmed(no_drill, "copper_edge_clearance", 99, 1));
}

TEST_CASE("exclusions: keepouts and custom rules that allow no track", "[exclusions]") {
    Case c;
    Pcb p;
    p.raw(keepout(71, 60, 10)).raw(keepout(72, 30, 10));
    // One track in both areas: a marker for each. Then a via in one.
    p.segment(35, 15, 65, 15, 0.2, "F.Cu", "GND", id(61)).raw(via(62, 65, 18, 0.5, 0.3, 1));
    const std::string right = text("items_not_allowed", 60000000, 15000000, id(61)), left = text("items_not_allowed", 40000000, 15000000, id(61));
    const std::string in = text("items_not_allowed", 65000000, 18000000, id(62));
    CHECK(c.run(p, {}).violations.size() == 2);
    CHECK(c.run(p, {right, left, in}).excluded == 2);
    CHECK(c.run(p, {right, in}).excluded == 1);
    // KiCad puts the marker of a custom rule at the start of a track.
    c.rules.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1) (rule r (condition \"A.NetName == '+5V'\") (constraint disallow track))", {{"F.Cu"}, {"B.Cu"}}));
    Pcb q;
    q.segment(5, 5, 15, 5, 0.2, "F.Cu", "+5V", id(63));
    CHECK(c.run(q, {text("items_not_allowed", 5000000, 5000000, id(63))}).excluded == 1);
    CHECK(c.run(q, {text("items_not_allowed", 10000000, 5000000, id(63))}).excluded == 0);
}

TEST_CASE("exclusions: a position that is not known keeps the finding in the count", "[exclusions]") {
    Case c;
    c.rules.clearance = 200000;
    Pcb p;
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND", id(1));
    p.raw("(arc (start 0 2.3) (mid 5 0.3) (end 10 2.3) (width 0.2) (layer \"F.Cu\") (net 2) (uuid \"" + id(2) + "\"))");
    const auto r = c.run(p, {text("clearance", 5000000, 0, id(1), id(2))});
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].exclusion == Violation::kUnconfirmed);
    CHECK_FALSE(r.violations[0].excluded());
    CHECK((r.excluded == 0 && r.exclusions_unconfirmed == 1));
    CHECK(count_by_type(r).at("clearance") == 1);
    // Without an exclusion for these two items it is an ordinary finding.
    CHECK(c.run(p, {text("clearance", 5000000, 0, id(1), id(3))}).exclusions_unconfirmed == 0);

    // Creepage: KiCad takes one of the paths with the same length, and it is not known which.
    c.rules.clearance = 0;
    c.rules.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1) (rule r (constraint creepage (min 4mm)))", {{"F.Cu"}, {"B.Cu"}}));
    Pcb q;
    q.raw(edge_rect(99)).segment(5, 5, 15, 5, 0.2, "F.Cu", "GND", id(1)).segment(5, 8, 15, 8, 0.2, "F.Cu", "+5V", id(2));
    const auto creep = c.run(q, {text("creepage", 5000000, 7900000, id(2), id(1))});
    REQUIRE(creep.violations.size() == 1);
    CHECK(creep.violations[0].exclusion == Violation::kUnconfirmed);
}

TEST_CASE("exclusions: a custom rule with severity exclusion", "[exclusions]") {
    Case c;
    c.rules.severities["track_width"] = "warning";
    c.rules.custom = std::make_shared<RuleFile>(
        parse_rule_file("(version 1) (rule r (severity exclusion) (constraint track_width (min 0.3mm)))", {{"F.Cu"}, {"B.Cu"}}));
    const auto r = c.run(thin_tracks(), {});
    REQUIRE(r.violations.size() == 2);
    CHECK(r.excluded == 2);
    CHECK(r.violations[0].severity == "warning");  // the board's
    CHECK(count_by_type(r).empty());
    CHECK(exclusion_comment(c.rules, r.violations[0]).empty());
    CHECK(exclusion_comment(c.rules, c.run(thin_tracks(), {text("track_width", 10000000, 5000000, id(1))}).violations[0]) == "why");
}

TEST_CASE("exclusions: an excluded finding has the board's severity, not its rule's", "[exclusions]") {
    Case c;
    c.rules.custom = std::make_shared<RuleFile>(
        parse_rule_file("(version 1) (rule r (severity warning) (constraint track_width (min 0.3mm)))", {{"F.Cu"}, {"B.Cu"}}));
    const auto r = c.run(thin_tracks(), {text("track_width", 10000000, 5000000, id(1))});
    REQUIRE(r.violations.size() == 2);
    for (const auto& v : r.violations) CHECK(v.severity == (v.excluded() ? "error" : "warning"));
    CHECK(r.excluded == 1);
}

TEST_CASE("exclusions: the same result for every number of threads", "[exclusions]") {
    Case c;
    c.rules.min_track_width = 150000;
    Pcb p;
    std::vector<std::string> list;
    for (int i = 0; i < 60; ++i) {
        p.segment(5, i, 15, i, 0.1, "F.Cu", "SIG", id(i + 1));
        if (i % 2) list.push_back(text("track_width", 10000000, i * 1000000L, id(i + 1)));
    }
    auto states = [&](int threads) {
        c.opt.threads = threads;
        std::vector<int> out;
        for (const auto& v : c.run(p, list).violations) out.push_back(v.exclusion);
        return out;
    };
    const auto one = states(1);
    CHECK(std::count(one.begin(), one.end(), Violation::kNotExcluded) == 30);
    CHECK(states(2) == one);
    CHECK(states(5) == one);
}

TEST_CASE("exclusions: exit code, summary and report", "[exclusions][cli]") {
    const auto board = hd::test::write_tmp("exclusions.kicad_pcb", thin_tracks().str());
    const auto pro = hd::test::project_path(board);
    const auto report = hd::test::tmp_dir() / "exclusions.json";
    const std::string first = "[\"" + text("track_width", 10000000, 5000000, id(1)) + "\", \"thin \\\"on purpose\\\"\"]";
    const std::string second = "\"" + text("track_width", 25000000, 5000000, id(2)) + "\"";  // the old form
    const std::vector<std::string> args{"--input", board.string(), "--report", report.string()};

    hd::test::write_tmp("exclusions.kicad_pro", project(first));
    Run r = cli(args);
    CHECK(r.rc == kExitViolations);
    CHECK_THAT(r.out, ContainsSubstring("1 violation (track_width: 1), 1 excluded\n"));
    CHECK_THAT(r.out, ContainsSubstring("(25.000, 5.000)") && !ContainsSubstring("(10.000, 5.000)"));
    std::string json = hd::test::read_file(report);
    CHECK_THAT(json, ContainsSubstring("\"excluded\": true, \"comment\": \"thin \\\"on purpose\\\"\""));
    CHECK_THAT(json, ContainsSubstring("\"exclusions\": {\"in_project\": 1, \"excluded\": 1, \"unconfirmed\": 0}"));
    CHECK_THAT(json, ContainsSubstring("\"counts\": {\"track_width\": 1}"));
    CHECK_NOTHROW(parse_json(json));

    hd::test::write_tmp("exclusions.kicad_pro", project(first + ", " + second));
    r = cli(args);
    CHECK(r.rc == kExitClean);
    CHECK_THAT(r.out, ContainsSubstring("0 violations, 2 excluded\n"));

    std::vector<std::string> bare = args;
    bare.insert(bare.end(), {"--no-project", "--min-track-width-um", "150"});
    CHECK(cli(bare).rc == kExitViolations);
    std::filesystem::remove(pro);
}

TEST_CASE("exclusions: an unconfirmed one is in the report, the notes and the exit code", "[exclusions][cli]") {
    Pcb p;
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND", id(1));
    p.raw("(arc (start 0 2.3) (mid 5 0.3) (end 10 2.3) (width 0.2) (layer \"F.Cu\") (net 2) (uuid \"" + id(2) + "\"))");
    const auto board = hd::test::write_tmp("unconfirmed.kicad_pcb", p.str());
    hd::test::write_tmp("unconfirmed.kicad_pro", R"({"board": {"design_settings": {"rules": {"min_clearance": 0.2}, "drc_exclusions": [")" +
                                                     text("clearance", 5000000, 0, id(1), id(2)) + "\"]}}}");
    const Run r = cli({"--input", board.string(), "--report", "-"});
    CHECK(r.rc == kExitViolations);
    CHECK_THAT(r.out, ContainsSubstring("\"exclusion_unconfirmed\": true") && !ContainsSubstring("\"excluded\": true"));
    CHECK_THAT(r.out, ContainsSubstring("\"unconfirmed\": 1}") && ContainsSubstring("1 finding(s) named by a DRC exclusion"));
}

// The index of the exclusion goes where the struct had padding: a report of many findings must not grow.
TEST_CASE("exclusions: a finding has the size it had before", "[exclusions]") {
    struct Before {
        std::string type;
        double actual, gap, required;
        int layer;
        Vec pos;
        std::vector<ItemRef> items;
        int outline;
        std::string severity;
        int rule;
        std::string rule_label, rule_severity;
        std::vector<Vec> path;
        std::vector<int> nets;
    };
    CHECK(sizeof(Violation) == sizeof(Before));
}
