// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// The DRC exclusions of the project file. The marker positions here are those of KiCad 10.0.9;
// tests/kicad/exclusions has the same cases for the comparison with kicad-cli.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cstdint>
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
        hd::test::ignore_dangling(rules);
        rules.severities[vt::kInvalidOutline] = "ignore";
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
    return R"({"board": {"design_settings": {"rules": {"min_track_width": 0.15}, "rule_severities": {"track_dangling": "ignore", "unconnected_items": "ignore"}, "drc_exclusions": [)" + list + "]}}}";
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
    CHECK(sliver->layer == "F.Cu");
    const auto sliver_back = parse_exclusion(text("copper_sliver", 1, 2, kNil, "B.Cu"));
    REQUIRE(sliver_back);
    CHECK(sliver_back->layer == "B.Cu");
    const auto sliver_bad_layer = parse_exclusion(text("copper_sliver", 1, 2, kNil, "Other"));
    REQUIRE(sliver_bad_layer);
    CHECK(sliver_bad_layer->layer == "F.Cu");
    const auto thermal = text("starved_thermal", 1, 2, id(1), id(2));
    const auto legacy = parse_exclusion(thermal);
    REQUIRE(legacy);
    CHECK(legacy->layer == "F.Cu");
    for (const std::string layer : {"", "Other", "f.cu", "F.SilkS", "Dwgs.User", "User.01", "User.46",
                                    "In.Cu", "In01.Cu", "In63.Cu", "In123.Cu", "Inx.Cu", "B.Cu|extra"}) {
        CAPTURE(layer);
        const auto marker = parse_exclusion(thermal + "|" + layer);
        REQUIRE(marker);
        CHECK(marker->layer == "F.Cu");
    }
    for (const std::string layer : {"B.Cu", "In1.Cu", "In62.Cu", "F.Mask", "F.Silkscreen", "User.Drawings",
                                    "Rescue", "User.1", "User.45"}) {
        CAPTURE(layer);
        const auto marker = parse_exclusion(thermal + "|" + layer);
        REQUIRE(marker);
        CHECK(marker->layer == layer);
    }
    const auto layers = read_exclusions(parse_json("[\"" + thermal + "|F.Cu\", \"" + thermal + "|B.Cu\"]"));
    REQUIRE(layers.size() == 2);
    CHECK(layers[0].layer == "B.Cu");
    CHECK(layers[1].layer == "F.Cu");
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

TEST_CASE("exclusions: a footprint polygon can clear the copper marker but leave the hole active", "[exclusions][graphic]") {
    const auto path = std::filesystem::path(HD_TEST_KICAD) / "exclusion_graphic_pad.kicad_pcb";
    Board b = load_board(path);
    Rules rules;
    std::vector<std::string> notes;
    load_project(project_for(path), rules, notes);
    REQUIRE(rules.exclusions.size() == 1);
    DrcOptions opt;
    for (bool all : {false, true}) {
        CAPTURE(all);
        opt.all_track_errors = all;
        const auto r = run_drc(b, rules, opt);
        REQUIRE(r.violations.size() == (all ? 2 : 1));
        CHECK(r.exclusions_unconfirmed == 0);
        CHECK(excluded(r, vt::kClearance) == 1);
        CHECK(excluded(r, vt::kHoleClearance) == 0);
        if (all) CHECK(r.violations.back().type == vt::kHoleClearance);
    }

    // With the graphic first, the pad supplies the second net pointer, even on net 0.
    std::swap(b.graphics.at(0).uuid, b.pads.at(0).uuid);
    rules.exclusions.front().type = vt::kShorting;
    for (int net : {1, 0}) {
        CAPTURE(net);
        b.pads.at(0).net = net;
        const auto r = run_drc(b, rules, opt);
        CHECK(excluded(r, vt::kShorting) == 1);
    }
}

TEST_CASE("exclusions: net zero exempts the pad copper and leaves the hole marker", "[exclusions][pads]") {
    const auto path = std::filesystem::path(HD_TEST_KICAD) / "net_zero_ties.kicad_pcb";
    const auto board = load_board(path);
    Rules rules;
    std::vector<std::string> notes;
    load_project(project_for(path), rules, notes);
    REQUIRE(rules.exclusions.size() == 1);
    const auto exact = run_drc(board, rules, {});
    CHECK(excluded(exact, vt::kHoleClearance) == 1);
    CHECK(exact.exclusions_unconfirmed == 0);
    ++rules.exclusions.front().x;
    const auto moved = run_drc(board, rules, {});
    CHECK(moved.excluded == 0);
    CHECK(moved.exclusions_unconfirmed == 0);
}

TEST_CASE("exclusions: a footprint graphic cannot claim the net zero tie in either UUID order", "[exclusions][graphic]") {
    Case c;
    c.rules.clearance = 200000;
    for (int drawing : {1, 3}) {
        CAPTURE(drawing);
        Pcb p;
        p.raw(R"((footprint "T" (layer "F.Cu") (at 5 10) (net_tie_pad_groups "1,2")
                   (pad "1" smd rect (at 0 0) (size 1.2 1) (layers "F.Cu"))
                   (pad "2" smd circle (at 1.1 0) (size 1 1) (layers "F.Cu") (net "GND") (uuid ")"
              + id(2) + R"("))))");
        p.raw(R"((footprint "G" (layer "F.Cu") (at 5 10)
                   (fp_line (start -2 0) (end 0.4 0) (stroke (width 0.2) (type solid)) (layer "F.Cu") (uuid ")"
              + id(drawing) + R"("))))");
        const auto marker = text("clearance", 5400000, 10000000, id(std::min(drawing, 2)), id(std::max(drawing, 2)));
        CHECK(excluded(c.run(p, {marker}), vt::kClearance) == 1);
    }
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
    hd::test::ignore_dangling(rules);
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
    c.rules.severities[vt::kPadWithoutHole] = "ignore";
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
    CHECK_FALSE(unconfirmed(p, "clearance", 1, 2));
    Pcb far;  // KiCad's integers are 32 bits wide; past 1 m the products here could be too large
    far.segment(1500, 10, 1510, 10, 0.2, "F.Cu", "GND", id(1)).segment(1500, 10.3, 1510, 10.3, 0.2, "F.Cu", "+5V", id(2));
    CHECK(unconfirmed(far, "clearance", 1, 2));
    // KiCad does not put the corners of a footprint's rectangle in order.
    Pcb rect;
    rect.raw("(footprint \"f\" (layer \"F.Cu\") (uuid \"" + id(98) + "\") (at 0 0) (fp_rect (start 0 0) (end 80 50) (stroke (width 0.05) (type default)) "
             "(fill none) (layer \"Edge.Cuts\") (uuid \"" + id(99) + "\")))");
    rect.segment(0.4, 20, 10, 20, 0.2, "F.Cu", "GND", id(1));
    CHECK(unconfirmed(rect, "copper_edge_clearance", 99, 1));
    // An oval has four pieces, but two are arcs. A Bezier is not the line between its ends.
    Pcb oval;
    oval.raw("(gr_rect (start 0 0) (end 10 4) (radius 2) (fill no) (layer Edge.Cuts) (uuid " + id(99) + "))");
    oval.segment(4, 0.4, 6, 0.4, 0.2, "F.Cu", "GND", id(1));
    CHECK(unconfirmed(oval, "copper_edge_clearance", 99, 1));
    Pcb curve;
    curve.raw("(gr_curve (pts (xy 5 10) (xy 5 18) (xy 15 18) (xy 15 10)) (layer Edge.Cuts) (uuid " + id(99) + "))");
    curve.segment(9, 16.25, 11, 16.25, 0.2, "F.Cu", "GND", id(1));
    CHECK(unconfirmed(curve, "copper_edge_clearance", 99, 1));
    Pcb chamfer;
    chamfer.raw(edge_rect(99)).raw(pad(1, 0.8, 20, 1, "roundrect", chamfered));
    CHECK_FALSE(unconfirmed(chamfer, "copper_edge_clearance", 99, 1));
    // A back-only plated pad with no drill, with and without a footprint stackup.
    Pcb no_drill;
    no_drill.raw(edge_rect(99)).raw("(footprint \"f\" (layer \"F.Cu\") (uuid \"" + id(101) + "\") (at 0.8 20) "
                                   "(pad \"1\" thru_hole circle (at 0 0) (size 1 1) (drill 0) (layers \"B.Cu\") (uuid \"" + id(1) + "\")))");
    // Without a footprint stackup, KiCad expands the PTH pad to both layers.
    // Its front marker is known and does not match the position (1, 1).
    CHECK_FALSE(unconfirmed(no_drill, "copper_edge_clearance", 99, 1));
    Pcb back_only;
    back_only.raw(edge_rect(99)).raw(R"((footprint "f" (layer "F.Cu") (at 0.8 20) (stackup (layer "F.Cu") (layer "B.Cu"))
        (pad "1" thru_hole circle (at 0 0) (size 1 1) (drill 0) (layers "B.Cu") (uuid ")" + id(1) + "\")))");
    CHECK(unconfirmed(back_only, "copper_edge_clearance", 99, 1));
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

TEST_CASE("exclusions: KiCad puts the marker of a direct path on the later net", "[exclusions][creepage]") {
    Case c;
    c.rules.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1) (rule r (constraint creepage (min 4mm)))", {{"F.Cu"}, {"B.Cu"}}));
    auto pad = [](int n, int x, const std::string& net, const std::string& shape = "circle") {
        return "(footprint \"P\" (layer \"F.Cu\") (at " + std::to_string(x) + " 35) (pad \"1\" smd " + shape +
               " (at 0 0) (size 1 1) (layers \"F.Cu\") (net " + net + ") (uuid \"" + id(n) + "\")))";
    };
    const auto left = pad(1, 55, "1"), right = pad(2, 59, "2");
    const auto exact = text("creepage", 58500000, 35000000, id(2), id(1));
    for (const auto& [kicad, groove] : {std::pair{false, false}, std::pair{true, false}, std::pair{true, true}}) {
        CAPTURE(groove);
        c.opt.creepage_kicad = kicad;
        c.opt.creepage_kicad_groove = groove;
        c.rules.min_groove_width = groove ? 30000 : 0;
        for (bool reverse : {false, true}) {
            CAPTURE(kicad, reverse);
            Pcb p;
            p.raw(edge_rect(99)).raw(reverse ? right : left).raw(reverse ? left : right);
            const auto hit = c.run(p, {exact});
            REQUIRE(excluded(hit, "creepage") == 1);
            CHECK(hit.exclusions_unconfirmed == 0);
            for (const auto& miss : {text("creepage", 58500001, 35000000, id(2), id(1)),
                                     text("creepage", 58500000, 35000000, id(1), id(2)),
                                     text("creepage", 55500000, 35000000, id(1), id(2))}) {
                const auto active = c.run(p, {miss});
                CHECK(active.exclusions_unconfirmed == 0);
                CHECK(count_by_type(active).at("creepage") == 1);
            }
        }
    }
    c.opt.creepage_kicad_groove = false;
    c.rules.min_groove_width = 0;
    auto uncertain = [&](const Pcb& p) {
        const auto r = c.run(p, {exact});
        CHECK(r.exclusions_unconfirmed == 1);
        CHECK(excluded(r, "creepage") == 0);
        CHECK(count_by_type(r).at("creepage") >= 1);
    };
    Pcb named(false);
    uncertain(named.raw(edge_rect(99)).raw(pad(1, 55, "\"GND\"")).raw(pad(2, 59, "\"+5V\"")));
    Pcb graphic;
    uncertain(graphic.raw(edge_rect(99)).raw(left).raw(right).raw(
        R"((gr_line (start 42 35) (end 44 35) (stroke (width 0.2) (type default)) (layer "F.Cu") (net 1)))"));
    Pcb extra;
    uncertain(extra.raw(edge_rect(99)).raw(left).raw(right).raw(pad(3, 42, "1")));
    // The distant pad has a direct marker on the same nets, but its gap is larger.
    CHECK(c.run(extra, {text("creepage", 58500000, 35000000, id(2), id(3))}).exclusions_unconfirmed == 0);
    Pcb square;
    uncertain(square.raw(edge_rect(99)).raw(pad(1, 55, "1", "rect")).raw(right));
    Pcb near_edge;
    uncertain(near_edge.edge_rect(0, 0, 60, 50).raw(left).raw(right));
    Pcb route;
    uncertain(route.raw(edge_rect(99)).raw(left).raw(right).segment(40, 35, 42, 35, 0.2, "F.Cu", "GND", id(3)));
    Pcb hole;
    uncertain(hole.raw(edge_rect(99)).raw(left).raw(right).raw(via(3, 42, 35, 0.5, 0.3, 1)));
}

TEST_CASE("exclusions: a rotation tie keeps either marker active", "[exclusions][graphic]") {
    // KiCad 10.0.9 rounds the start to 117955 nm on Ubuntu amd64 and
    // 117956 nm on macOS arm64. Both machines must report the same point.
    Case c;
    c.rules.custom = std::make_shared<RuleFile>(parse_rule_file(
        R"((version 1) (rule deny (layer outer) (constraint disallow graphic)))", {{"F.Cu"}, {"B.Cu"}}));
    for (const std::string shape : {"fp_line (start 0 2) (end 2 2)", "fp_arc (start 0 4) (mid -2 2) (end 0 0)"}) {
        CAPTURE(shape);
        Pcb p;
        p.raw("(footprint \"F\" (layer F.Cu) (at 65 -72 3.38113823989054) (" + shape +
              " (width 0.2) (layer F.Cu) (uuid \"" + id(1) + "\")))");
        for (const int x : {65117955, 65117956}) {
            const auto r = c.run(p, {text("items_not_allowed", x, -70003481, id(1))});
            REQUIRE(r.violations.size() == 1);
            CHECK(r.violations.front().pos.x == 65117955);
            CHECK(r.violations.front().pos.y == -70003481);
            CHECK(r.excluded == 0);
            CHECK(r.exclusions_unconfirmed == 1);
            CHECK(count_by_type(r).at("items_not_allowed") == 1);
        }
        CHECK(c.run(p, {}).exclusions_unconfirmed == 0);
    }
}

TEST_CASE("exclusions: a closing arc changes the first vertex of a disallowed polygon", "[exclusions][graphic]") {
    Case c;
    c.rules.custom = std::make_shared<RuleFile>(parse_rule_file(
        R"((version 1) (rule deny (layer outer) (condition "A.Shape == 'Polygon'") (constraint disallow graphic)))",
        {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(custom_rules_complete(c.rules));
    auto check = [&](const Pcb& p, int x, int y, int old_y) {
        CAPTURE(x, y, old_y);
        auto verify = [&](const std::string& marker, bool expected) {
            const auto result = c.run(p, {marker});
            REQUIRE(result.violations.size() == 1);
            CHECK(result.exclusions_unconfirmed == 0);
            CHECK(result.violations.front().excluded() == expected);
        };
        verify(text("items_not_allowed", x, y, id(1)), true);
        verify(text("items_not_allowed", x, old_y, id(1)), false);
        verify(text("items_not_allowed", x + 1, y, id(1)), false);
        verify(text("items_not_allowed", x, y, kNil, id(1)), false);
    };
    const std::string end = " (stroke (width 0.2) (type solid)) (fill no) (layer F.Cu) (uuid \"" + id(1) + "\"))";
    Pcb rect, clamped, board_poly, fp_poly;
    check(rect.raw("(footprint \"R3\" (layer F.Cu) (at 32 9 45) (fp_rect (start 1 1) (end 3 3) (radius 0.2)" + end + ")"),
          33555635, 9141421, 8858579);
    check(clamped.raw("(footprint \"R5\" (layer F.Cu) (at 50 9 45) (fp_rect (start 2.999999 1) (end 1 3) (radius 1.5)" + end + ")"),
          52121320, 9707106, 8292894);
    const std::string points = " (pts (xy 10 5) (xy 14 5) (xy 14 11) (xy 10 11) (arc (start 10 11) (mid 7 8) (end 10 5)))";
    check(board_poly.raw("(gr_poly" + points + end), 10000000, 11000000, 5000000);
    check(fp_poly.raw("(footprint \"P1\" (layer F.Cu) (at 15 0) (fp_poly" + points + end + ")"), 25000000, 11000000, 5000000);
}

TEST_CASE("exclusions: graphic and text markers in the same project as a class assignment", "[exclusions][cli]") {
    const auto board = std::filesystem::path(HD_TEST_KICAD) / "class_exclusions.kicad_pcb";
    const auto all = cli({"--input", board.string(), "--report", "-", "-q"});
    REQUIRE(all.rc == kExitViolations);  // dangling items and a missing connection
    CHECK_THAT(all.out, ContainsSubstring("\"excluded\": 8, \"unconfirmed\": 0"));
    std::string project = hd::test::read_file(project_for(board));
    for (const auto* pos : {"30000000|8000000|", "50000000|8000000|"}) {
        const auto start = project.find(pos);
        REQUIRE(start != std::string::npos);
        project[start + 7] = '1';  // move just this marker by 1 nm
    }
    const auto moved = hd::test::write_tmp("moved_class_exclusions.kicad_pro", project);
    const auto active = cli({"--input", board.string(), "--project", moved.string(), "--report", "-", "-q"});
    CHECK(active.rc == kExitViolations);
    CHECK_THAT(active.out, ContainsSubstring("\"excluded\": 6, \"unconfirmed\": 0"));
    CHECK_THAT(active.out, ContainsSubstring("\"items_not_allowed\": 1") && ContainsSubstring("\"mirrored_text_on_front_layer\": 1"));
}

TEST_CASE("exclusions: a disallowed footprint arc uses its placed centre", "[exclusions][graphic]") {
    const auto board = std::filesystem::path(HD_TEST_KICAD) / "rule_arc_properties.kicad_pcb";
    const Board b = load_board(board);
    Rules rules;
    std::vector<std::string> notes;
    load_project(project_for(board), rules, notes);
    const auto dru = hd::test::read_file(board.parent_path() / "rule_arc_properties.kicad_dru");
    rules.custom = std::make_shared<RuleFile>(parse_rule_file(dru, {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(rules.exclusions.size() == 3);
    DrcOptions opt;
    opt.threads = 1;
    auto check = [&](int expected) {
        const auto result = run_drc(b, rules, opt);
        REQUIRE(result.violations.size() == 11);
        CHECK(result.exclusions_unconfirmed == 0);
        CHECK(excluded(result, "items_not_allowed") == static_cast<std::size_t>(expected));
    };
    check(2);
    --rules.exclusions[1].x;  // move the third half circle's marker back by 1 nm
    check(3);
    for (auto& e : rules.exclusions) ++e.y;
    check(0);
    for (auto& e : rules.exclusions) {
        --e.y;
        std::swap(e.main, e.aux);
    }
    check(0);
}

TEST_CASE("exclusions: a rotation tie at an arc end does not move its centre", "[exclusions][graphic]") {
    const auto board = std::filesystem::path(HD_TEST_KICAD) / "straight_graphics.kicad_pcb";
    const auto r = cli({"--input", board.string(), "--report", "-", "-q"});
    CHECK(r.rc == kExitViolations);
    CHECK_THAT(r.out, ContainsSubstring("\"excluded\": 2, \"unconfirmed\": 2"));
    CHECK_THAT(r.out, ContainsSubstring("\"comment\": \"Arc centre\""));
    CHECK_THAT(r.out, ContainsSubstring("\"comment\": \"Rotated line start\""));
}

TEST_CASE("exclusions: arc clearance markers at the chord limit", "[exclusions][graphic]") {
    Case c;
    c.rules.clearance = 200000;
    for (const std::string kind : {"arc", "gr_arc", "fp_arc"}) {
        CAPTURE(kind);
        Pcb p;
        const std::string arc = "(" + kind + " (start 8 5.85025) (mid 4 6) (end 8 6.14975) (width 0.2) (layer F.Cu)" +
                                (kind == "fp_arc" ? "" : " (net 2)") + " (uuid \"" + id(1) + "\"))";
        p.raw(kind == "fp_arc" ? "(footprint \"F\" (layer F.Cu) (at 0 0) " + arc + ")" : arc);
        p.segment(3.25, 6, 3.65, 6, 0.2, "F.Cu", "GND", id(2));
        const auto exact = c.run(p, {text("clearance", 3999994, 6000000, id(1), id(2))});
        CHECK(excluded(exact, "clearance") == 1);
        CHECK(exact.exclusions_unconfirmed == 0);
        for (const auto& marker : {text("clearance", 3999995, 6000000, id(1), id(2)),
                                  text("clearance", 3999994, 5999999, id(1), id(2)),
                                  text("clearance", 3999994, 6000000, id(2), id(1))}) {
            const auto r = c.run(p, {marker});
            REQUIRE(r.violations.size() == 1);
            CHECK(r.excluded == 0);
            CHECK(r.exclusions_unconfirmed == 0);
            CHECK(count_by_type(r).at("clearance") == 1);
        }
        CHECK(c.run(p, {text("clearance", 3999994, 6000000, id(1), id(3))}).exclusions_unconfirmed == 0);
    }
}

TEST_CASE("exclusions: a rotated footprint arc can mark the segment or the arc", "[exclusions][graphic]") {
    const auto board = std::filesystem::path(HD_TEST_KICAD) / "arc_ties.kicad_pcb";
    const Board b = load_board(board);
    Rules rules;
    std::vector<std::string> notes;
    load_project(project_for(board), rules, notes);
    REQUIRE(rules.exclusions.size() == 5);
    DrcOptions opt;
    opt.threads = 1;
    auto check = [&](std::size_t expected) {
        const auto result = run_drc(b, rules, opt);
        CHECK(result.exclusions_unconfirmed == 0);
        CHECK(excluded(result, "clearance") == expected);
        CHECK(count_by_type(result).at("clearance") == 24 - expected);
    };
    check(4);
    for (auto& e : rules.exclusions)
        if (e.y == 25000000) --e.x;
    check(5);
    for (auto& e : rules.exclusions) {
        if (e.y == 46250000) --e.y;  // 299499 nm chord, on the segment
        if (e.y == 45999999) ++e.y;  // 299501 nm chord, on the arc
    }
    check(3);
    for (auto& e : rules.exclusions) std::swap(e.main, e.aux);
    check(0);
}

TEST_CASE("exclusions: the arc centre can be over a metre away and the disc smaller than the limit", "[exclusions]") {
    const auto path = std::filesystem::path(HD_TEST_KICAD) / "large_arc.kicad_pcb";
    const Board board = load_board(path);
    Rules rules;
    std::vector<std::string> notes;
    load_project(project_for(path), rules, notes);
    REQUIRE(rules.exclusions.size() == 2);
    auto check = [&](std::size_t expected) {
        const auto r = run_drc(board, rules, {});
        CHECK(r.exclusions_unconfirmed == 0);
        CHECK(excluded(r, vt::kClearance) == expected);
    };
    check(0);
    for (auto& e : rules.exclusions) {
        if (e.x == 30000000) e.y = 15047999;
        else --e.x;
    }
    check(2);
    for (auto& e : rules.exclusions) ++e.x;
    check(0);
}

TEST_CASE("exclusions: two possible track endpoints keep the arc finding active", "[exclusions][graphic]") {
    Case c;
    c.rules.clearance = 200000;
    Pcb p;
    p.raw("(gr_arc (start 8 5.85025) (mid 4 6) (end 8 6.14975) (width 0.2) (layer F.Cu) (net 2) (uuid \"" + id(1) + "\"))");
    p.segment(3.62, 6, 3.65, 6, 0.2, "F.Cu", "GND", id(2));
    const auto r = c.run(p, {text("clearance", 3999994, 6000000, id(1), id(2))});
    REQUIRE(r.violations.size() == 1);
    CHECK(r.excluded == 0);
    CHECK(r.exclusions_unconfirmed == 1);
    CHECK(count_by_type(r).at("clearance") == 1);
}

TEST_CASE("exclusions: an equal path can end on a different pad", "[exclusions][creepage]") {
    const auto board = std::filesystem::path(HD_TEST_KICAD) / "exclusion_creepage_tie.kicad_pcb";
    const Board b = load_board(board);
    Rules rules;
    std::vector<std::string> notes;
    load_project(project_for(board), rules, notes);
    hd::test::ignore_dangling(rules);
    const auto dru = hd::test::read_file(board.parent_path() / "exclusion_creepage_tie.kicad_dru");
    rules.custom = std::make_shared<RuleFile>(parse_rule_file(dru, {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(rules.exclusions.size() == 2);
    for (const auto& [kicad, groove] : {std::pair{false, false}, std::pair{true, false}, std::pair{true, true}}) {
        CAPTURE(kicad, groove);
        DrcOptions opt;
        opt.threads = 1;
        opt.creepage_kicad = kicad;
        opt.creepage_kicad_groove = groove;
        rules.min_groove_width = groove ? 30000 : 0;
        const auto all = run_drc(b, rules, opt);
        REQUIRE(all.violations.size() == 1);
        const Violation& v = all.violations.front();
        REQUIRE(v.type == "creepage");
        REQUIRE(v.actual == 3000000);
        CHECK(all.excluded == 0);
        CHECK(all.exclusions_unconfirmed == 1);

        auto witness = [&](const Exclusion& e) {
            return std::any_of(v.items.begin(), v.items.end(), [&](ItemRef i) {
                return i.kind == ItemKind::Pad && b.pads[static_cast<std::size_t>(i.index)].uuid == e.aux;
            });
        };
        // Either marker alone must leave a warning active, even with a severity filter.
        for (const Exclusion& marker : rules.exclusions) {
            CAPTURE(marker.aux, witness(marker));
            Rules warning = rules;
            warning.exclusions = {marker};
            warning.severities["creepage"] = "warning";
            DrcOptions only_warnings = opt;
            only_warnings.severities = sev::kWarning;
            const auto active = run_drc(b, warning, only_warnings);
            REQUIRE(active.violations.size() == 1);
            CHECK(active.violations.front().severity == "warning");
            CHECK(active.violations.front().exclusion == Violation::kUnconfirmed);
            CHECK(count_by_type(active).at("creepage") == 1);
        }

        // Keep only the exclusion for the path that HyperDRC did not select.
        Rules one = rules;
        std::erase_if(one.exclusions, witness);
        REQUIRE(one.exclusions.size() == 1);
        const auto tie = run_drc(b, one, opt);
        CHECK(tie.excluded == 0);
        CHECK(tie.exclusions_unconfirmed == 1);
        CHECK(count_by_type(tie).at("creepage") == 1);

        // The other marker must still have its exact position and item order.
        Exclusion& e = one.exclusions.front();
        ++e.x;
        CHECK(run_drc(b, one, opt).exclusions_unconfirmed == 0);
        --e.x;
        std::swap(e.main, e.aux);
        CHECK(run_drc(b, one, opt).exclusions_unconfirmed == 0);
        e.main = id(77);
        CHECK(run_drc(b, one, opt).exclusions_unconfirmed == 0);
    }
}

TEST_CASE("exclusions: the fixture has fifteen excluded and forty-four active findings", "[exclusions][cli]") {
    const auto board = std::filesystem::path(HD_TEST_KICAD) / "exclusions.kicad_pcb";
    const auto result = cli({"--input", board.string(), "--all-track-errors", "--creepage-kicad", "--report", "-", "-q"});
    REQUIRE(result.rc == kExitViolations);
    CHECK_THAT(result.out, ContainsSubstring("\"excluded\": 15, \"unconfirmed\": 0"));
    CHECK_THAT(result.out, ContainsSubstring("\"comment\": \"coated\""));
    const auto report = parse_json(result.out);
    REQUIRE(report.get("violations")->array.size() == 59);
    CHECK(std::count_if(report.get("violations")->array.begin(), report.get("violations")->array.end(),
                        [](const Json& v) { return !v.get("excluded"); }) == 44);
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

TEST_CASE("exclusions: exact anchors and copper collisions, then each displaced by 1 nm", "[exclusions]") {
    for (const auto* name : {"exclusion_anchors", "exclusion_shapes"}) {
        CAPTURE(name);
        const auto path = std::filesystem::path(HD_TEST_KICAD) / (std::string(name) + ".kicad_pcb");
        const auto board = load_board(path);
        Rules rules;
        std::vector<std::string> notes;
        load_project(project_for(path), rules, notes);
        const bool anchors = std::string_view(name) == "exclusion_anchors";
        if (anchors) {
            const auto dru = hd::test::read_file(path.parent_path() / "exclusion_anchors.kicad_dru");
            rules.custom = std::make_shared<RuleFile>(parse_rule_file(dru, {{"F.Cu"}, {"In1.Cu"}, {"In2.Cu"}, {"B.Cu"}}));
        }
        const auto n = rules.exclusions.size();
        REQUIRE(n == (anchors ? 17 : 14));
        DrcOptions opt;
        opt.all_track_errors = true;
        opt.threads = 1;
        auto check = [&](std::size_t expected) {
            const auto r = run_drc(board, rules, opt);
            REQUIRE(r.violations.size() == n + (anchors ? 2 : 1));
            CHECK(r.excluded == expected);
            CHECK(r.exclusions_unconfirmed == 0);
            for (const auto& v : r.violations)
                if (v.excluded()) CHECK_FALSE(exclusion_comment(rules, v).empty());
        };
        check(n);
        for (auto& e : rules.exclusions) {
            CAPTURE(e.type, e.x, e.y);
            ++e.x;
            check(n - 1);
            --e.x;
            std::swap(e.main, e.aux);
            check(e.type == vt::kUnconnected ? n : n - 1);
            std::swap(e.main, e.aux);
        }
        opt.threads = 4;
        check(n);
        for (auto& e : rules.exclusions) --e.y;
        check(0);
    }
}

TEST_CASE("exclusions: the table cell owns the text marker", "[exclusions]") {
    // KiCad 10.0.9 accepts this marker but omits the cell in its JSON items array.
    const auto board = read_board(R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user "F.Silkscreen") (25 Edge.Cuts user))
        (gr_rect (start 0 0) (end 100 100) (stroke (width 0.1)) (fill no) (layer "Edge.Cuts"))
        (table (column_count 1) (uuid "00000001") (layer "F.SilkS") (column_widths 10) (row_heights 5)
         (cells (table_cell "Small" (start 45 42) (end 55 47) (span 1 1) (layer "F.SilkS") (uuid "00000002")
                 (effects (font (size 0.5 0.5) (thickness 0.1))))))))");
    Rules rules;
    rules.min_text_height = 750000;
    auto check = [&](int x, const std::string& uid) {
        const auto e = parse_exclusion(text("text_height", x, 42000000, uid));
        REQUIRE(e);
        rules.exclusions = {*e};
        const auto r = run_drc(board, rules, {});
        REQUIRE(r.violations.size() == 1);
        CHECK(r.exclusions_unconfirmed == 0);
        return r.excluded;
    };
    CHECK(check(45000000, "00000002") == 1);
    CHECK(check(45000001, "00000002") == 0);
    CHECK(check(45000000, "00000001") == 0);
}

TEST_CASE("exclusions: backdrill reaches a track whose ends both miss the original hole", "[exclusions]") {
    const auto path = std::filesystem::path(HD_TEST_KICAD) / "bore_ends.kicad_pcb";
    const auto board = load_board(path);
    Rules rules;
    std::vector<std::string> notes;
    load_project(project_for(path), rules, notes);
    const auto original = run_drc(board, rules, {});
    for (const auto& v : original.violations) {
        if (v.type != vt::kPostMachined) continue;
        REQUIRE(v.items.size() == 2);
        const auto& t = board.tracks.at(v.items[0].index);
        const auto& other = v.items[1];
        const bool pad = other.kind == ItemKind::Pad;
        const auto& uid = pad ? board.pads.at(other.index).uuid : board.vias.at(other.index).uuid;
        const auto e = parse_exclusion(text(v.type, pad ? 19140000 : 7140000, 5140000, t.uuid, uid));
        REQUIRE(e);
        rules.exclusions.push_back(*e);
    }
    REQUIRE(rules.exclusions.size() == 2);
    CHECK(run_drc(board, rules, {}).excluded == 2);
    for (auto& e : rules.exclusions) ++e.x;
    CHECK(run_drc(board, rules, {}).excluded == 0);
}

TEST_CASE("exclusions: a track can name either off-centre via", "[exclusions]") {
    Case c;
    c.rules.severities[vt::kViaCentre] = "error";
    Pcb p;
    p.raw(via(1, 10, 5, 0.6, 0.3, 1)).raw(via(2, 15, 5, 0.6, 0.3, 1));
    p.segment(10.1, 5, 14.9, 5, 0.2, "F.Cu", "GND", id(3));
    for (int i : {1, 2}) {
        const auto r = c.run(p, {text(vt::kViaCentre, i == 1 ? 10100000 : 14900000, 5000000, id(3), id(i))});
        CHECK(r.exclusions_unconfirmed == 1);
        CHECK(r.excluded == 0);
    }
    CHECK(c.run(p, {text(vt::kViaCentre, 10100000, 5000000, id(3), id(4))}).exclusions_unconfirmed == 0);
}

TEST_CASE("exclusions: one missing connection at a unique source", "[exclusions]") {
    Case c;
    c.rules.severities[vt::kUnconnected] = "error";
    Pcb p;
    p.raw(via(1, 20, 5, 0.6, 0.3, 1)).raw(via(2, 10, 5, 0.6, 0.3, 1));
    const auto marker = text(vt::kUnconnected, 10000000, 5000000, id(1), id(2));
    CHECK(c.run(p, {marker}).excluded == 1);
    CHECK(c.run(p, {text(vt::kUnconnected, 20000000, 5000000, id(1), id(2))}).excluded == 0);
    CHECK(c.run(p, {marker, text(vt::kUnconnected, 10000000, 5000000, id(2), id(1))}).exclusions_unconfirmed == 1);
    p.raw(via(3, 30, 5, 0.6, 0.3, 1));
    const auto r = c.run(p, {marker});
    CHECK(r.excluded == 0);
    CHECK(r.exclusions_unconfirmed == 1);
}

TEST_CASE("exclusions: courtyard markers require the exact point and UUID order", "[exclusions][courtyard]") {
    const auto path = std::filesystem::path(HD_TEST_KICAD) / "courtyard_markers.kicad_pcb";
    const Board board = load_board(path);
    Rules rules;
    std::vector<std::string> notes;
    load_project(project_for(path), rules, notes);
    REQUIRE(rules.exclusions.size() == 8);
    auto check = [&](std::size_t count) {
        const auto r = run_drc(board, rules, {});
        REQUIRE(r.violations.size() == 8);
        CHECK(excluded(r, vt::kCourtyardsOverlap) == count);
        CHECK(r.exclusions_unconfirmed == 0);
    };
    check(4);
    // Project loading sorts the markers. Correct each stale marker by position.
    for (auto& e : rules.exclusions) {
        if (e.x == 26995001) --e.x;
        if (e.y == 6504999) ++e.y;
        if (e.main > e.aux) std::swap(e.main, e.aux);
        if (e.x == 29905000) e.x = 38035000;
    }
    check(8);
    for (auto& e : rules.exclusions) ++e.x;
    check(0);
}

TEST_CASE("exclusions: a turned courtyard stays active as unconfirmed", "[exclusions]") {
    Pcb p;
    p.edge_rect(0, 0, 30, 30);
    p.raw("(footprint \"L:A\" (layer \"F.Cu\") (at 10 10) (uuid \"" + id(1) + "\") (property \"Reference\" \"A\" (at 0 0) (layer \"F.SilkS\"))"
          " (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.05)) (layer \"F.CrtYd\")))");
    p.raw("(footprint \"L:B\" (layer \"F.Cu\") (at 12 10 30) (uuid \"" + id(2) + "\") (property \"Reference\" \"B\" (at 0 0) (layer \"F.SilkS\"))"
          " (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.05)) (layer \"F.CrtYd\")))");
    const auto board = hd::test::write_tmp("unconfirmed_courtyard.kicad_pcb", p.str());
    hd::test::write_tmp("unconfirmed_courtyard.kicad_pro",
                        R"({"board": {"design_settings": {"drc_exclusions": [[")" +
                        text(vt::kCourtyardsOverlap, 11000000, 10000000, id(1), id(2)) + R"(", "intentional"]]}}})");
    const Run r = cli({"--input", board.string(), "--report", "-"});
    CHECK(r.rc == kExitViolations);
    CHECK_THAT(r.out, ContainsSubstring("\"type\": \"courtyards_overlap\""));
    CHECK_THAT(r.out, ContainsSubstring("\"exclusion_unconfirmed\": true") && !ContainsSubstring("\"excluded\": true"));
    CHECK_THAT(r.out, ContainsSubstring("\"unconfirmed\": 1}"));
}

TEST_CASE("exclusions: missing_footprint at the origin covers every missing footprint", "[exclusions][parity]") {
    Pcb p;
    p.edge_rect(0, 0, 30, 30);
    const auto board = hd::test::write_tmp("missing_fp_excl.kicad_pcb", p.str());
    const auto netlist = hd::test::write_tmp(
        "missing_fp_excl.net",
        "(export (version \"E\")"
        " (components"
        "  (comp (ref \"R3\") (value \"3k3\") (footprint \"hyperdrc:R\") (libsource (lib \"L\") (part \"R3\")))"
        "  (comp (ref \"R4\") (value \"no footprint\") (libsource (lib \"L\") (part \"R4\")))"
        " )"
        " (libparts"
        "  (libpart (lib \"L\") (part \"R3\") (footprints))"
        "  (libpart (lib \"L\") (part \"R4\") (footprints))"
        " )"
        " (nets))");
    const std::string nil = "00000000-0000-0000-0000-000000000000";
    hd::test::write_tmp(
        "missing_fp_excl.kicad_pro",
        R"({"board": {"design_settings": {"rule_severities": {"missing_footprint": "error"}, "drc_exclusions": [")" +
            text(vt::kMissingFootprint, 0, 0, nil, nil) + R"("]}}})");
    const Run excl = cli({"--input", board.string(), "--netlist", netlist.string(), "--severity-exclusions", "--report", "-", "-q"});
    CHECK(excl.rc == kExitViolations);
    CHECK_THAT(excl.out, ContainsSubstring("\"complete\": true"));
    CHECK_THAT(excl.out, ContainsSubstring("\"missing_footprint\": 2"));
    CHECK_THAT(excl.out, ContainsSubstring("\"excluded\": 2"));
    CHECK_THAT(excl.out, ContainsSubstring("\"unconfirmed\": 0"));
    const Run active = cli({"--input", board.string(), "--netlist", netlist.string(), "--report", "-", "-q"});
    CHECK(active.rc == kExitClean);
    // A 1 nm shift or a non-nil item id does not exclude missing_footprint.
    for (const auto& wrong : {text(vt::kMissingFootprint, 1, 0, nil, nil), text(vt::kMissingFootprint, 0, 0, id(1), nil)}) {
        hd::test::write_tmp(
            "missing_fp_excl.kicad_pro",
            R"({"board": {"design_settings": {"rule_severities": {"missing_footprint": "error"}, "drc_exclusions": [")" + wrong + R"("]}}})");
        const Run r = cli({"--input", board.string(), "--netlist", netlist.string(), "--severity-exclusions", "--report", "-", "-q"});
        CHECK(r.rc == kExitClean);
        CHECK_THAT(r.out, ContainsSubstring("\"excluded\": 0"));
    }
}

// The index of the exclusion goes where the struct had padding: a report of many findings must not grow.
TEST_CASE("exclusions: a finding has the size it had before", "[exclusions]") {
    struct Before {
        std::string type;
        double actual, gap, required;
        int layer;
        std::uint64_t layer_mask;
        Vec pos;
        std::vector<ItemRef> items;
        int outline;
        std::string severity;
        int rule;
        std::string rule_label, rule_severity;
        std::string detail;
        std::vector<Vec> path;
        std::vector<int> nets;
        std::string message;
        int part;
        int ignored_spokes;
        bool exempt;
        bool unreported;
        std::uint64_t layers;
    };
    CHECK(sizeof(Violation) == sizeof(Before));
}
