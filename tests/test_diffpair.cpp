// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "hd/diffpair.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/json.hpp"
#include "hd/project.hpp"

using namespace hd;
using hd::test::Pcb;

namespace {
const std::string gap_rule = "(rule gap (constraint diff_pair_gap (min 0.4mm) (opt 0.5mm) (max 0.6mm)))";

Rules rules_for(const std::string& text) {
    Rules r;
    r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1) " + text, {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(r.custom->errors.empty());
    return r;
}

std::vector<Violation> gaps(const Board& board, const Rules& rules) {
    auto out = run_drc(board, rules).violations;
    std::erase_if(out, [](const Violation& v) { return v.type != vt::kDiffPairGap; });
    return out;
}

Pcb pair_board(double distance = 1) {
    Pcb b(false);
    b.segment(0, 0, 10, 0, 0.2, "F.Cu", "USB_P", "1");
    b.segment(8, distance, 1, distance, 0.2, "F.Cu", "USB_N", "2");
    return b;
}
}  // namespace

TEST_CASE("differential pair names and polarity", "[diffpair]") {
    const auto rules = rules_for(gap_rule);
    for (auto names : {std::pair{"USB_P", "USB_N"}, {"D+", "D-"}, {"TXP", "TXN"}, {"CLK+_2", "CLK-_2"}, {"P3_", "N3_"}}) {
        Pcb b(false);
        b.segment(4, 1, 0, 1, 0.2, "F.Cu", names.second).segment(0, 0, 5, 0, 0.2, "F.Cu", names.first);
        const auto found = gaps(read_board(b.str()), rules);
        REQUIRE(found.size() == 1);
        CHECK(found[0].items[0].index == 1);
        CHECK(found[0].items[1].index == 0);
        CHECK(found[0].pos.x == 2e6);
        CHECK(found[0].pos.y == 1e6);
    }
    Pcb b(false);
    b.segment(0, 0, 5, 0, 0.2, "F.Cu", "Dp").segment(0, 1, 5, 1, 0.2, "F.Cu", "Dn");
    CHECK(gaps(read_board(b.str()), rules).empty());
}

TEST_CASE("a gap uses the projected overlap of two parallel lines", "[diffpair]") {
    const Board board = read_board(pair_board().str());
    Track a = board.tracks[0], b = board.tracks[1];
    for (int i = 0; i < 4; ++i) {
        const auto part = coupled_tracks(a, b);
        REQUIRE(part);
        CHECK(part->gap == 800000);
        CHECK(part->length == 7e6);
        CHECK(part->p.x == (a.a.x == 0 ? 1e6 : 8e6));
        CHECK(part->n.x == part->p.x);
        std::swap(b.a, b.b);
        if (i == 1) std::swap(a.a, a.b);
    }
    b.width += 1;
    CHECK(coupled_tracks(a, b)->gap == 800000);
    b.b.y++;
    CHECK(coupled_tracks(a, b));  // intersection outside VECTOR2I
    b.b.y += 10000;
    CHECK_FALSE(coupled_tracks(a, b));
    b.b = {10e6, 1e6};
    b.a = {15e6, 1e6};
    CHECK_FALSE(coupled_tracks(a, b));
    b.a = {-5e6, 1e6};
    b.b.x = 0;
    CHECK_FALSE(coupled_tracks(a, b));
    b.b = b.a + Vec{1, 1};
    CHECK_FALSE(coupled_tracks(a, b));
    CHECK_FALSE(coupled_tracks(a, a));
    b = board.tracks[1];
    b.layer = 1;
    CHECK_FALSE(coupled_tracks(a, b));
    CHECK(track_hits(a, {1e6, 100000}));
    CHECK_FALSE(track_hits(a, {1e6, 100001}));
}

TEST_CASE("differential gap limits use the DRC epsilon and the actual pair", "[diffpair]") {
    const auto rules = rules_for(gap_rule);
    for (int delta : {-501, -500, 0, 500, 501}) {
        const auto low = gaps(read_board(pair_board(0.6 + delta / 1e6).str()), rules);
        const auto high = gaps(read_board(pair_board(0.8 + delta / 1e6).str()), rules);
        CHECK(low.size() == (delta < -500 ? 1 : 0));
        CHECK(high.size() == (delta > 500 ? 1 : 0));
        if (!low.empty()) {
            CHECK(low[0].required == 400000);
            CHECK(low[0].actual == 399499);
        }
    }
    const auto b = read_board(pair_board().str());
    Rules implicit;
    implicit.default_diff_pair_gap = 1e6;
    CHECK(gaps(b, implicit).empty());  // a routing target
    implicit.min_clearance = 9e5;
    const auto found = gaps(b, implicit);
    REQUIRE(found.size() == 1);
    CHECK(found[0].rule_label == "netclass 'Default' (diff pair)");
    implicit.assignments["USB_P"] = {"USB"};
    implicit.classes["USB"].diff_pair_gap = 1e6;
    auto named = gaps(b, implicit);
    REQUIRE(named.size() == 1);
    CHECK(named[0].rule_label == "netclass 'USB' (diff pair)");
    CHECK(gaps(b, rules_for(gap_rule + R"rule((rule relax (condition "AB.isCoupledDiffPair()")
          (constraint diff_pair_gap (max 1mm))))rule")).empty());
    CHECK(gaps(b, rules_for("(rule skip (severity ignore) (constraint diff_pair_gap (max 0.1mm)))")).empty());
    auto ignored = rules;
    ignored.severities[vt::kDiffPairGap] = "ignore";
    CHECK(gaps(b, ignored).empty());
    const auto warning = gaps(b, rules_for("(rule warn (severity warning) (constraint diff_pair_gap (max 0.6mm)))"));
    REQUIRE(warning.size() == 1);
    CHECK(warning[0].severity == "warning");
    CHECK(warning[0].required == 600000);
}

TEST_CASE("the first item on a pair selects the initial gap rule", "[diffpair]") {
    const auto rules = rules_for(gap_rule + "(rule via (condition \"A.Type == 'Via'\") (constraint diff_pair_gap (max 2mm)))");
    Pcb b(false);
    b.via(20, 0, 0.6, 0.3, "USB_N");
    b.segment(0, 0, 10, 0, 0.2, "F.Cu", "USB_P").segment(8, 1, 1, 1, 0.2, "F.Cu", "USB_N");
    CHECK(gaps(read_board(b.str()), rules).empty());
    CHECK(gaps(read_board(pair_board().via(20, 0, 0.6, 0.3, "USB_N").str()), rules).size() == 1);
}

TEST_CASE("the uncoupled length rule can cause a second gap report", "[diffpair]") {
    auto b = pair_board();
    const auto rules = rules_for(gap_rule + "(rule length (constraint diff_pair_uncoupled (max 9mm)))");
    CHECK(gaps(read_board(b.str()), rules).size() == 2);
    CHECK(gaps(read_board(b.str()), rules_for(gap_rule + "(rule length (constraint diff_pair_uncoupled (max 10mm)))")).size() == 1);
    b.segment(0, 5, 10, 5, 0.2, "B.Cu", "USB_P").segment(0, 5.7, 10, 5.7, 0.2, "B.Cu", "USB_N");
    CHECK(gaps(read_board(b.str()), rules).size() == 2);
    auto large = read_board(pair_board().str());
    large.tracks[0].a.x = -1.1e9;
    CHECK(run_drc(large, rules_for(gap_rule)).pair_gaps_unchecked == 1);
}

TEST_CASE("intervening copper and tuning patterns exclude a pair", "[diffpair]") {
    const auto rules = rules_for(gap_rule);
    auto check = [&](const Pcb& pcb) { return gaps(read_board(pcb.str()), rules).size(); };
    CHECK(check(pair_board().segment(0, 0.5, 10, 0.5, 0.2, "F.Cu", "X")) == 0);
    CHECK(check(pair_board().segment(0, 0.5, 10, 0.5, 0.2, "B.Cu", "X")) == 1);
    CHECK(check(pair_board().segment(1, 0, 1, 0.5, 0.2, "F.Cu", "USB_P")) == 1);
    CHECK(check(pair_board().via(1, 0.5, 0.4, 0.2, "X")) == 0);
    CHECK(check(pair_board().raw("(footprint X (at 1 0.5) (pad 1 smd rect (at 0 0) (size 0.2 0.2) (layers F.Cu)))")) == 0);
    CHECK(check(pair_board().raw("(footprint X (at 1 1) (pad 1 smd rect (at 0 0) (size 0.5 0.5) (layers F.Cu) (net USB_N)))")) == 1);
    CHECK(check(pair_board().raw("(generated (uuid a) (type tuning_pattern) (members 1))")) == 0);
    CHECK(check(pair_board().raw("(group \"Tuning Pattern\" (uuid a) (members 1))")) == 1);
    CHECK(check(pair_board().raw("(gr_rect (start 0.5 0.4) (end 2 0.6) (fill yes) (layer F.Cu))")) == 0);
}

TEST_CASE("differential arcs use the common sweep and the negative arc midpoint", "[diffpair]") {
    Pcb b(false);
    b.arc(5, 0, 0, 5, -5, 0, 0.2, "F.Cu", "A+").arc(-6, 0, 0, 6, 6, 0, 0.2, "F.Cu", "A-");
    const auto board = read_board(b.str());
    const auto found = gaps(board, rules_for(gap_rule));
    REQUIRE(found.size() == 1);
    CHECK(found[0].actual == 8e5);
    CHECK(found[0].pos.y == 6e6);
    const auto& a = board.tracks[0];
    CHECK(track_hits(a, a.a));
    CHECK(track_hits(a, a.mid));
    CHECK_FALSE(track_hits(a, {0, -5e6}));
    b.segment(-1, 5.5, 1, 5.5, 0.2, "F.Cu", "X");
    CHECK(gaps(read_board(b.str()), rules_for(gap_rule)).empty());
    auto another = [&](double x, double r, double y) {
        Pcb q(false);
        q.arc(x + r, 0, x, y, x - r, 0, 0.2, "F.Cu", "A-");
        return read_board(q.str()).tracks.front();
    };
    CHECK_FALSE(coupled_tracks(a, another(0.2, 6, 6)));
    CHECK_FALSE(coupled_tracks(a, another(0, 12, 12)));
    CHECK_FALSE(coupled_tracks(a, another(0, 6, -6)));
    CHECK_FALSE(coupled_tracks(a, read_board(pair_board().str()).tracks[0]));
}

namespace {
const std::string length_rule = "(rule tails (constraint diff_pair_uncoupled (max 2mm)))";

std::vector<Violation> lengths(const Pcb& b, const Rules& rules) {
    auto out = run_drc(read_board(b.str()), rules).violations;
    std::erase_if(out, [](const Violation& v) { return v.type != vt::kDiffPairUncoupled; });
    return out;
}
}  // namespace

TEST_CASE("a pair can have one or two uncoupled parts", "[diffpair]") {
    const auto rules = rules_for(gap_rule + length_rule);
    Pcb one(false);
    one.segment(0, 0, 10, 0, 0.2, "F.Cu", "D+").segment(0, 0.7, 8, 0.7, 0.2, "F.Cu", "D-");
    CHECK(lengths(one, rules).empty());
    auto below = rules_for("(rule near (constraint diff_pair_uncoupled (max 1.999999mm)))");
    const auto single = lengths(one, below);
    REQUIRE(single.size() == 1);
    CHECK(single[0].actual == 2e6);
    CHECK(single[0].required == 1999999);
    const auto two = lengths(pair_board(0.7), rules);
    REQUIRE(two.size() == 1);
    CHECK(two[0].actual == 3e6);
    CHECK(two[0].required == 2e6);
    CHECK(two[0].rule == 1);
    CHECK(two[0].severity == "error");
    CHECK(two[0].pos.x == 8e6);
    CHECK(two[0].pos.y == 7e5);
    REQUIRE(two[0].items.size() == 2);
    CHECK(two[0].items[0].index == 0);
    CHECK(two[0].items[1].index == 1);
    CHECK(lengths(pair_board(0.8005), rules).at(0).actual == 3e6);
    CHECK(lengths(pair_board(0.800501), rules).at(0).actual == 10e6);
    CHECK(lengths(pair_board(0.7).via(1, 0.35, 0.2, 0.1, "X"), rules).at(0).actual == 10e6);
}

TEST_CASE("length and gap rules can be ignored independently", "[diffpair]") {
    auto rules = rules_for(gap_rule + length_rule);
    rules.severities[vt::kDiffPairGap] = "ignore";
    rules.severities[vt::kDiffPairUncoupled] = "warning";
    const auto found = lengths(pair_board(), rules);
    REQUIRE(found.size() == 1);
    CHECK(found[0].severity == "warning");
    CHECK(found[0].actual == 10e6);
    rules.severities[vt::kDiffPairUncoupled] = "ignore";
    CHECK(lengths(pair_board(), rules).empty());
    const auto quiet = rules_for("(rule quiet (severity ignore) (constraint diff_pair_gap (max 0.1mm)))" + length_rule);
    CHECK(lengths(pair_board(), quiet).at(0).actual == 3e6);
    for (auto opt : {"(severity ignore) (constraint diff_pair_uncoupled (max 0mm))",
                     "(constraint diff_pair_uncoupled (min 1mm))", "(constraint diff_pair_uncoupled (max -1mm))"})
        CHECK(lengths(pair_board(), rules_for(std::string("(rule r ") + opt + ")")).empty());
    const auto large = rules_for("(rule r (constraint diff_pair_uncoupled (max 2200mm)))");
    CHECK(large.custom->rules.front().constraints.front().max == 2147483647);
    CHECK(lengths(pair_board(), large).empty());
}

TEST_CASE("a one-sided pair keeps the first two items and marks the first", "[diffpair]") {
    auto rules = rules_for("(rule one (condition \"A.NetName == 'USB_P'\") (severity warning)"
                           " (constraint diff_pair_uncoupled (max 0mm)))");
    auto b = pair_board();
    b.segment(10, 0, 12, 0, 0.2, "F.Cu", "USB_P").segment(12, 0, 15, 0, 0.2, "F.Cu", "USB_P");
    const auto found = lengths(b, rules);
    REQUIRE(found.size() == 1);
    CHECK(found[0].actual == 15e6);
    CHECK(found[0].severity == "warning");
    CHECK(found[0].pos.x == 0);
    REQUIRE(found[0].items.size() == 2);
    CHECK(found[0].items[1].index == 2);

    Pcb via(false);
    via.segment(0, 0, 5, 0, 0.2, "F.Cu", "D+").via(1, 1, 0.6, 0.3, "D-");
    const auto trailing = lengths(via, rules_for(length_rule));
    REQUIRE(trailing.size() == 1);
    CHECK(trailing[0].actual == 5e6);
    CHECK(trailing[0].items.at(1).kind == ItemKind::Via);
    CHECK(trailing[0].pos.y == 1e6);
    CHECK(trailing[0].layer == 0);
    CHECK(lengths(pair_board().raw("(generated (uuid a) (type tuning_pattern) (members 1))"),
                  rules_for(length_rule)).at(0).actual == 7e6);
}

TEST_CASE("a coupled arc subtracts only the negative sweep length", "[diffpair]") {
    Pcb b(false);
    b.arc(6, 0, 0, 6, -6, 0, 0.2, "B.Cu", "A+").arc(-5, 0, 0, 5, 5, 0, 0.2, "B.Cu", "A-");
    const auto found = lengths(b, rules_for(length_rule));
    REQUIRE(found.size() == 1);
    CHECK(found[0].actual == 18849555 - 15707963);
    CHECK(found[0].pos.x == 0);
    CHECK(found[0].pos.y == 0);
    CHECK(found[0].layer == 1);
}

TEST_CASE("uncoupled lengths truncate per track and reject integer overflow", "[diffpair]") {
    auto board = read_board(pair_board().str());
    board.tracks[0].b = {2, 2};
    CHECK(uncoupled_length(board, {0, 0}, {}, 0) == 4);
    CHECK_FALSE(uncoupled_length(board, {}, {}, 2147483648.0));
    board.tracks[0].b = {900e6, 0};
    CHECK_FALSE(uncoupled_length(board, {0, 0, 0}, {}, 0));
    board.tracks[0].a.x = -1.1e9;
    CHECK(run_drc(board, rules_for(length_rule)).pair_lengths_unchecked == 1);
}

TEST_CASE("the first length rule applies when the gap rule is ignored", "[diffpair]") {
    const auto rules = rules_for(R"rules(
        (rule quiet (severity ignore) (constraint diff_pair_gap (max 0.5mm)))
        (rule first (condition "A.NetName == '*+'") (constraint diff_pair_uncoupled (max 1mm)))
        (rule second (condition "A.NetName == '*-'") (constraint diff_pair_uncoupled (min 0mm)))
    )rules");
    Pcb b(false);
    b.segment(5, 5, 15, 5, 0.2, "F.Cu", "E+").segment(5, 6, 12, 6, 0.2, "F.Cu", "E-");
    b.segment(5, 15, 12, 15, 0.2, "F.Cu", "F-").segment(5, 16, 15, 16, 0.2, "F.Cu", "F+");
    const auto found = lengths(b, rules);
    REQUIRE(found.size() == 1);
    CHECK(found[0].actual == 3e6);
    CHECK(found[0].items.at(0).index == 0);
    const auto blank = rules_for("(rule \"\" (constraint diff_pair_gap (max 0.5mm)))" + length_rule);
    CHECK(lengths(b, blank).empty());
    CHECK(gaps(read_board(b.str()), blank).size() == 2);
}

TEST_CASE("diagonal coupled segments round their length to whole nm", "[diffpair]") {
    Pcb b(false);
    b.segment(5, 5, 6, 6, 0.2, "F.Cu", "D+")
        .segment(6, 6, 8, 6, 0.2, "F.Cu", "D+")
        .segment(5.5, 4.5, 6.5, 5.5, 0.2, "F.Cu", "D-");
    const Board board = read_board(b.str());
    const auto part = coupled_tracks(board.tracks[0], board.tracks[2]);
    REQUIRE(part);
    CHECK(part->length == 1414214);
    const std::string max_gap = "(rule g (constraint diff_pair_gap (max 0.6mm)))";
    CHECK(lengths(b, rules_for(max_gap + "(rule u (constraint diff_pair_uncoupled (max 1.999999mm)))")).empty());
    const auto fail = lengths(b, rules_for(max_gap + "(rule u (constraint diff_pair_uncoupled (max 1.999998mm)))"));
    REQUIRE(fail.size() == 1);
    CHECK(fail[0].actual == 1999999);
    CHECK(fail[0].required == 1999998);

    // Non-45-degree diagonal also rounds via hypot (sqrt(5) mm -> 2236068 nm).
    Pcb steep(false);
    steep.segment(0, 0, 1, 2, 0.2, "F.Cu", "S+").segment(0.8, -0.4, 1.8, 1.6, 0.2, "F.Cu", "S-");
    const Board sb = read_board(steep.str());
    const auto sp = coupled_tracks(sb.tracks[0], sb.tracks[1]);
    REQUIRE(sp);
    CHECK(sp->length == 2236068);
}

TEST_CASE("missing default diff_pair_gap suppresses uncoupled checks unless a named gap rule exists", "[diffpair]") {
    auto apply = [](const std::string& json_text, const std::string& dru_text) {
        Rules r = rules_for(dru_text);
        std::vector<std::string> notes;
        apply_project(parse_json(json_text), r, notes);
        return r;
    };
    const std::string uncoupled_only = "(rule u (constraint diff_pair_uncoupled (max 1mm)))";
    const std::string with_custom_gap = "(rule g (constraint diff_pair_gap (max 0.6mm)))" + uncoupled_only;
    Pcb b(false);
    b.segment(5, 5, 10, 5, 0.2, "F.Cu", "D+")
        .segment(10, 5, 13, 5, 0.2, "F.Cu", "D+")
        .segment(13, 5, 15, 5, 0.2, "F.Cu", "D+");
    b.raw("\t(net 2 \"D-\")");

    // Default omits diff_pair_gap: KiCad creates no named netclass diff-pair rule.
    const std::string no_dpg = R"json({
        "net_settings": {
            "classes": [{"name": "Default", "clearance": 0.0, "priority": 2147483647}]
        }
    })json";
    Rules r_none = apply(no_dpg, uncoupled_only);
    CHECK_FALSE(r_none.default_has_diff_pair_gap);
    CHECK_FALSE(r_none.has_diff_pair_gap_rule("D+"));
    CHECK(lengths(b, r_none).empty());

    // Board minimum clearance > 0 names the gap rule "board minimum", so both gap and uncoupled run.
    // The failing uncoupled check repeats the gap report, both with no netclass rule label.
    r_none.min_clearance = 500000;
    CHECK(lengths(b, r_none).size() == 1);
    Pcb close(false);
    close.segment(0, 0, 10, 0, 0.2, "F.Cu", "D+").segment(0, 0.5, 10, 0.5, 0.2, "F.Cu", "D-");
    const auto g_none = gaps(read_board(close.str()), r_none);
    REQUIRE(g_none.size() == 2);
    CHECK(g_none[0].rule_label.empty());
    CHECK(g_none[1].rule_label.empty());

    // A custom named diff_pair_gap rule restores the uncoupled check.
    CHECK(lengths(b, apply(no_dpg, with_custom_gap)).size() == 1);

    // A defined non-Default netclass still gets a named diff-pair rule in KiCad.
    const std::string custom_class = R"json({
        "net_settings": {
            "classes": [
                {"name": "Default", "clearance": 0.0, "priority": 2147483647},
                {"name": "HS", "clearance": 0.2, "priority": 0}
            ],
            "netclass_assignments": {"D+": ["HS"], "D-": ["HS"]}
        }
    })json";
    Rules r_cls = apply(custom_class, uncoupled_only);
    CHECK_FALSE(r_cls.default_has_diff_pair_gap);
    CHECK(r_cls.has_diff_pair_gap_rule("D+"));
    CHECK(lengths(b, r_cls).size() == 1);

    // An undefined netclass falls back to Default and stays unnamed.
    const std::string undef_class = R"json({
        "net_settings": {
            "classes": [{"name": "Default", "clearance": 0.0, "priority": 2147483647}],
            "netclass_assignments": {"D+": ["Ghost"], "D-": ["Ghost"]}
        }
    })json";
    Rules r_undef = apply(undef_class, uncoupled_only);
    CHECK_FALSE(r_undef.has_diff_pair_gap_rule("D+"));
    CHECK(lengths(b, r_undef).empty());

    // Default with diff_pair_gap set, or no Default entry in classes: named rule exists.
    const std::string has_dpg = R"json({
        "net_settings": {
            "classes": [{"name": "Default", "clearance": 0.0, "diff_pair_gap": 0.25, "priority": 2147483647}]
        }
    })json";
    CHECK(lengths(b, apply(has_dpg, uncoupled_only)).size() == 1);
    const std::string no_default = R"json({"net_settings": {"classes": []}})json";
    CHECK(lengths(b, apply(no_default, uncoupled_only)).size() == 1);
}

TEST_CASE("diff_pair_checks skips tracks and vias on disabled copper layers (seed 4975)", "[diffpair]") {
    // Reproduces pr57-4975.zip / fuzz4975.kicad_pcb directly from parsed board text (no post-parse
    // mutation): two parallel D_N/D_P tracks on disabled layer In3.Cu of a 2-layer board (F.Cu, B.Cu).
    // KiCad 10.0.9 reports 2 track_dangling warnings on In3.Cu and 0 diff_pair_gap_out_of_range
    // (forEachGeometryItem(..., LSET::AllCuMask(GetCopperLayerCount()), ...) skips disabled layers).
    const std::string pcb = R"pcb((kicad_pcb
        (version 20260206)
        (generator "pcbnew")
        (layers (0 "F.Cu" signal) (2 "B.Cu" signal) (25 "Edge.Cuts" user))
        (gr_rect (start 0 0) (end 80 60) (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts") (uuid "20f155db-0afe-5b68-a0af-7442df671156"))
        (segment (start 66.673536 35) (end 63.326464 35) (width 0.25) (layer "In3.Cu") (net "D_N") (uuid "da883e81-db42-5164-b253-5da07b4e29b4"))
        (segment (start 66.673536 34.6996) (end 62.909352 34.6996) (width 0.25) (layer "In3.Cu") (net "D_P") (uuid "2eeeeccf-1b4e-5c30-ac93-e401733ccc2c"))
    ))pcb";
    const Board b = read_board(pcb);
    REQUIRE(b.copper_layers.size() == 2);
    REQUIRE(b.tracks.size() == 2);
    CHECK(b.items_not_checked == 0);
    CHECK(b.tracks[0].layer >= 2);
    CHECK(b.tracks[1].layer == b.tracks[0].layer);

    Rules r;
    r.min_clearance = 100000;
    r.default_diff_pair_gap = 100000;
    r.default_has_diff_pair_gap = true;
    r.severities[vt::kTrackDangling] = "warning";

    const DrcResult full = run_drc(b, r);
    int dangling = 0, dp_gap = 0;
    for (const auto& v : full.violations) {
        if (v.type == vt::kTrackDangling) ++dangling;
        if (v.type == vt::kDiffPairGap) ++dp_gap;
    }
    CHECK(dangling == 2);
    CHECK(dp_gap == 0);

    // Sanity check: on enabled F.Cu, the same geometry triggers 1 diff_pair_gap_out_of_range.
    Board enabled = b;
    enabled.tracks[0].layer = 0;
    enabled.tracks[1].layer = 0;
    DrcOptions only_dp;
    only_dp.checks = CheckSet::none();
    only_dp.checks.add(vt::kDiffPairGap);
    only_dp.checks.add(vt::kDiffPairUncoupled);
    CHECK(run_drc(enabled, r, only_dp).violations.size() == 1);

    // A track on a non-copper layer fails closed (items_not_checked > 0).
    const Board bad = read_board(
        "(kicad_pcb (version 20260206) (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal)) "
        "(segment (start 0 0) (end 5 0) (width 0.2) (layer \"F.SilkS\") (net \"N\")))");
    CHECK(bad.tracks.empty());
    CHECK(bad.items_not_checked == 1);

    // Disabled-layer pads, existsOnLayer, keepouts, and blind/buried vias with disabled endpoints
    // match KiCad 10.0.9 (pr57-disabled-repro).
    const std::string disabled_pcb = R"pcb((kicad_pcb
        (version 20260206)
        (generator "pcbnew")
        (layers (0 "F.Cu" signal) (2 "B.Cu" signal) (25 "Edge.Cuts" user))
        (gr_rect (start 0 0) (end 80 60) (stroke (width 0.05) (type default)) (fill no) (layer "Edge.Cuts"))
        (segment (start 10 10) (end 20 10) (width 0.25) (layer "In3.Cu") (net "N1"))
        (footprint "X" (layer "F.Cu") (at 20 10)
            (property "Reference" "U1" (at 0 0) (layer "F.SilkS"))
            (pad "1" smd rect (at 0 0) (size 2 2) (layers "In3.Cu") (net "N1"))
            (pad "2" smd rect (at 5 0) (size 1 1) (layers "F.Mask") (net "N1"))
            (pad "3" np_thru_hole circle (at 10 0) (size 1 1) (drill 1) (layers "In3.Cu") (net "N1")))
        (segment (start 35 10) (end 45 10) (width 0.25) (layer "In3.Cu") (net "K1"))
        (zone (net "") (layer "In3.Cu") (hatch edge 0.5) (connect_pads (clearance 0.2)) (min_thickness 0.1)
            (keepout (tracks not_allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))
            (fill yes) (polygon (pts (xy 30 5) (xy 50 5) (xy 50 15) (xy 30 15))))
        (segment (start 35 25) (end 45 25) (width 0.25) (layer "In3.Cu") (net "K2"))
        (zone (net "") (layers "*.Cu") (hatch edge 0.5) (connect_pads (clearance 0.2)) (min_thickness 0.1)
            (keepout (tracks not_allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))
            (fill yes) (polygon (pts (xy 30 20) (xy 50 20) (xy 50 30) (xy 30 30))))
        (segment (start 55 10) (end 60 10) (width 0.25) (layer "In3.Cu") (net "B1"))
        (via blind (at 60 10) (size 0.6) (drill 0.3) (layers "In3.Cu" "F.Cu") (net "B1"))
        (segment (start 55 30) (end 60 30) (width 0.25) (layer "In3.Cu") (net "B2"))
        (via buried (at 60 30) (size 0.6) (drill 0.3) (layers "In3.Cu" "In5.Cu") (net "B2"))
    ))pcb";
    const Board db = read_board(disabled_pcb);
    CHECK(db.items_not_checked == 0);
    CHECK_FALSE(db.incomplete_geometry);
    Rules dr;
    dr.severities[vt::kTrackDangling] = "warning";
    dr.severities[vt::kViaDangling] = "warning";
    dr.severities[vt::kUnconnected] = "error";
    dr.severities[vt::kMissingCourtyard] = "ignore";
    dr.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1)\n"
        "(rule \"ex\" (condition \"A.existsOnLayer('In3.Cu') && A.NetName == 'K2'\") (constraint disallow track))\n"
        "(rule \"wild\" (condition \"A.existsOnLayer('*.Cu') && A.NetName == 'B2'\") (constraint disallow via))\n",
        {{"F.Cu"}, {"B.Cu"}}));
    const DrcResult dres = run_drc(db, dr);
    int d_unconn = 0, d_vdang = 0, d_disallow = 0;
    for (const auto& v : dres.violations) {
        if (v.type == vt::kUnconnected) ++d_unconn;
        if (v.type == vt::kViaDangling) ++d_vdang;
        if (v.type == vt::kNotAllowed) ++d_disallow;
    }
    CHECK(d_unconn == 3);    // N1 (pad1-track only; pad2 F.Mask & pad3 NPTH skipped), B1, B2
    CHECK(d_vdang == 2);     // blind + buried
    CHECK(d_disallow == 3);  // K1 (In3.Cu keepout), K2 (ex rule; *.Cu keepout trimmed), B2 (wild rule)

    // A via whose layer_from is on a disabled layer is also skipped and does not select a rule.
    Pcb pv(false);
    pv.via(20, 0, 0.6, 0.3, "USB_N");
    pv.segment(0, 0, 10, 0, 0.2, "F.Cu", "USB_P").segment(8, 1, 1, 1, 0.2, "F.Cu", "USB_N");
    Board bv = read_board(pv.str());
    bv.vias[0].layer_from = bv.vias[0].layer_to = 2;
    const auto r_via = rules_for(gap_rule + "(rule via (condition \"A.Type == 'Via'\") (constraint diff_pair_gap (max 2mm)))");
    CHECK(run_drc(bv, r_via, only_dp).violations.size() == 1);
}
