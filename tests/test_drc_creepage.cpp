// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Creepage as a check (docs/PLAN.md, item 15): custom rules' creepage constraints, KiCad's model
// (--creepage-kicad) and the physical one (the default), and their bookkeeping.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <memory>
#include <sstream>
#include <string>

#include "creepage_board.hpp"
#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/constraints.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/report.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;

namespace {

constexpr double MM = 1e6;

std::vector<std::vector<std::string>> names(const Board& b) {
    std::vector<std::vector<std::string>> out;
    for (const auto& l : b.copper_layers) out.push_back({l});
    return out;
}

Rules with_rules(const Board& b, const std::string& text) {
    Rules r;
    r.hole_to_hole = r.hole_clearance = r.edge_clearance = 0;
    r.clearance = 0;
    hd::test::ignore_dangling(r);
    r.custom = std::make_shared<RuleFile>(parse_rule_file(text, names(b)));
    REQUIRE(r.custom->errors.empty());
    for (const auto& rule : r.custom->rules) {
        INFO(rule.name);
        CHECK(rule.applied());
    }
    return r;
}

DrcResult check(const Board& b, const Rules& r, bool kicad, bool creepage = true) {
    DrcOptions o;
    o.threads = 1;
    o.propagate_nets = false;
    o.creepage = creepage;
    o.creepage_kicad = kicad;
    return run_drc(b, r, o);
}

std::vector<Violation> creepage(const DrcResult& r) {
    std::vector<Violation> out;
    for (const auto& v : r.violations)
        if (v.type == "creepage") out.push_back(v);
    return out;
}

const std::string kHv = "(version 1)\n(rule hv (condition \"A.NetName == 'HV*' || B.NetName == 'HV*'\") (constraint creepage (min 6mm)))\n";

// A one-pad footprint (an SMD pad, or plated through every layer).
std::string pad(const std::string& ref, double x, double y, double w, double h, const std::string& net, const std::string& layers = "\"F.Cu\"",
                const std::string& kind = "smd", const std::string& extra = "") {
    std::ostringstream o;
    o << "(footprint \"L:" << ref << "\" (layer \"F.Cu\") (uuid \"fp-" << ref << "\") (at " << x << " " << y << ") (property \"Reference\" \""
      << ref << "\") (pad \"1\" " << kind << " rect (at 0 0) (size " << w << " " << h << ")" << extra << " (layers " << layers << ") (net \""
      << net << "\") (uuid \"pad-" << ref << "\")))";
    return o.str();
}

}  // namespace

TEST_CASE("creepage: rules parse and are applied", "[creepage][dru]") {
    RuleFile f = parse_rule_file("(version 1)\n(rule a (constraint creepage (min 2mm)))\n"
                                 "(rule b (condition \"A.NetName == 'X'\") (constraint creepage (min 3mm)))\n"
                                 "(rule c (condition \"A.Type == 'Pad'\") (constraint creepage (min 4mm)))\n"
                                 "(rule d (condition \"A.NetClass == 'HV' && B.inDiffPair('*')\") (constraint creepage (min 1mm)))\n"
                                 "(rule e (condition \"A.isPlated()\") (constraint creepage (min 1mm)))\n",
                                 {{"F.Cu"}, {"B.Cu"}});
    REQUIRE(f.errors.empty());
    REQUIRE(f.rules.size() == 5);
    for (const auto& r : f.rules) {
        INFO(r.name);
        CHECK(r.applied());
        REQUIRE(r.constraints.size() == 1);
        CHECK(r.constraints[0].type == Constraint::Creepage);
    }
    CHECK(f.rules[0].constraints[0].min == Approx(2 * MM));
    CHECK(std::string(constraint_name(Constraint::Creepage)) == "creepage");
    CHECK(constraint_checked(Constraint::Creepage));
    // Looks only at the nets, or at the items too.
    CHECK_FALSE(f.rules[1].condition->per_item);
    CHECK(f.rules[2].condition->per_item);
    CHECK_FALSE(f.rules[3].condition->per_item);
    CHECK(f.rules[4].condition->per_item);
}

TEST_CASE("creepage: the resolver's worst, conditional and bound", "[creepage][dru]") {
    Pcb p(false);
    p.segment(0, 0, 1, 0, 0.2, "F.Cu", "HV").segment(0, 5, 1, 5, 0.2, "F.Cu", "LV").segment(0, 9, 1, 9, 0.2, "F.Cu", "X");
    Board b = read_board(p.str());
    const int hv = b.net_id("HV"), lv = b.net_id("LV"), x = b.net_id("X");
    auto resolver_of = [&](const std::string& text, auto&& body) {
        Rules r = with_rules(b, text);
        struct World : RuleWorld {
            const Board& b;
            std::vector<std::string> none;
            explicit World(const Board& bb) : b(bb) {}
            std::string_view net_name(int n) const override { return b.nets[static_cast<std::size_t>(n)]; }
            const std::vector<std::string>& net_classes(int) const override { return none; }
            bool net_exists(std::string_view) const override { return true; }
            int copper_layers() const override { return static_cast<int>(b.copper_layers.size()); }
            std::vector<std::string_view> layer_names(int l) const override { return {b.copper_layers[static_cast<std::size_t>(l)]}; }
            std::string_view footprint_reference(int) const override { return ""; }
            std::string_view footprint_lib_id(int) const override { return ""; }
            std::string_view footprint_sheet(int) const override { return {}; }
            std::string_view group_name(int) const override { return {}; }
            int group_parent(int) const override { return -1; }
            std::string_view footprint_field(int, std::string_view) const override { return ""; }
            const std::vector<std::string>& footprint_classes(int) const override { return none; }
            double footprint_angle(int) const override { return 0; }
            std::optional<bool> area(AreaFn, std::string_view, const RuleItem&, int) const override { return false; }
            std::optional<bool> area_of(AreaFn, const RuleItem&, const RuleItem&, int) const override { return false; }
        } w(b);
        ConstraintResolver res(r, r.custom.get(), w);
        body(res);
    };
    // No condition: the last rule.
    resolver_of("(version 1)\n(rule a (constraint creepage (min 2mm)))\n(rule b (constraint creepage (min 1mm)))\n", [&](auto& res) {
        CHECK(res.worst(Constraint::Creepage) == Approx(2 * MM));
        CHECK_FALSE(res.has_conditional(Constraint::Creepage));
        CHECK(res.bound(Constraint::Creepage, hv, lv, 0) == Approx(1 * MM));
        CHECK(res.worst(Constraint::Clearance) == 0);
    });
    // Net conditions decide per pair; the rule after a sure match doesn't need to.
    resolver_of(kHv + "(rule lv (condition \"A.NetName == 'LV' && B.NetName == 'X'\") (constraint creepage (min 3mm)))\n", [&](auto& res) {
        CHECK(res.has_conditional(Constraint::Creepage));
        CHECK(res.bound(Constraint::Creepage, hv, lv, 0) == Approx(6 * MM));
        CHECK(res.bound(Constraint::Creepage, lv, x, 0) == Approx(3 * MM));
        CHECK(res.bound(Constraint::Creepage, x, lv, 0) == Approx(3 * MM));  // tried both ways round
        CHECK(res.bound(Constraint::Creepage, lv, lv, 0) == 0);
    });
    // A condition on the items might hold: it counts, and so do rules before it, until a sure one.
    resolver_of("(version 1)\n(rule base (constraint creepage (min 1mm)))\n"
                "(rule pads (condition \"A.Type == 'Pad'\") (constraint creepage (min 5mm)))\n"
                "(rule small (condition \"A.NetName == 'X'\") (constraint creepage (min 0.5mm)))\n",
                [&](auto& res) {
                    CHECK(res.bound(Constraint::Creepage, hv, lv, 0) == Approx(5 * MM));  // base or pads
                    CHECK(res.bound(Constraint::Creepage, x, lv, 0) == Approx(0.5 * MM));  // small, surely
                });
    // Layers rule a rule out, item conditions or not.
    resolver_of("(version 1)\n(rule outer_pads (layer outer) (condition \"A.Type == 'Pad'\") (constraint creepage (min 5mm)))\n"
                "(rule inner (layer inner) (constraint creepage (min 2mm)))\n",
                [&](auto& res) {
                    CHECK(res.bound(Constraint::Creepage, hv, lv, 0) == Approx(5 * MM));
                    CHECK(res.has_layered(Constraint::Creepage));
                    CHECK_FALSE(res.has_layered(Constraint::Clearance));
                });
    // A rule naming no layers asks the same on every layer.
    resolver_of("(version 1)\n(rule all (constraint creepage (min 2mm)))\n(rule c (layer outer) (constraint clearance (min 1mm)))\n",
                [&](auto& res) {
                    CHECK_FALSE(res.has_layered(Constraint::Creepage));
                    CHECK(res.has_layered(Constraint::Clearance));
                });
    // A constraint with only a maximum leaves an earlier minimum standing, where the rule
    // surely matches (a condition on the nets) and where it might (one on the items).
    resolver_of("(version 1)\n(rule base (constraint creepage (min 6mm)))\n"
                "(rule cap (condition \"A.Net != B.Net\") (constraint creepage (max 10mm)))\n",
                [&](auto& res) { CHECK(res.bound(Constraint::Creepage, hv, lv, 0) == Approx(6 * MM)); });
    resolver_of("(version 1)\n(rule base (constraint creepage (min 6mm)))\n"
                "(rule cap (condition \"A.Type == 'Pad'\") (constraint creepage (max 10mm)))\n"
                "(rule more (condition \"A.Type == 'Via'\") (constraint creepage (min 7mm)))\n",
                [&](auto& res) { CHECK(res.bound(Constraint::Creepage, hv, lv, 0) == Approx(7 * MM)); });
}

TEST_CASE("creepage: KiCad's model, a straight gap", "[creepage][drc]") {
    Pcb p(false);
    p.edge_rect(0, 0, 40, 30);
    p.segment(5, 5, 15, 5, 0.2, "F.Cu", "HV", "t-hv").segment(5, 10, 15, 10, 0.2, "F.Cu", "LV", "t-lv");
    p.segment(25, 5, 35, 5, 0.2, "F.Cu", "HV2", "t-hv2").segment(25, 12, 35, 12, 0.2, "F.Cu", "LV2", "t-lv2");  // 6.8: fine
    Board b = read_board(p.str());
    Rules r = with_rules(b, kHv);
    for (bool kicad : {true, false}) {
        INFO(kicad);
        DrcResult res = check(b, r, kicad);
        auto c = creepage(res);
        REQUIRE(c.size() == 1);
        CHECK(c[0].actual == Approx(4.8 * MM).margin(1));
        CHECK(c[0].required == Approx(6 * MM));
        CHECK(c[0].rule == 0);
        CHECK(c[0].layer == 0);
        CHECK(c[0].severity == "error");
        REQUIRE(c[0].items.size() == 2);
        CHECK(c[0].items[0].kind == ItemKind::Track);
        CHECK(b.tracks[static_cast<std::size_t>(c[0].items[0].index)].uuid == "t-hv");
        CHECK(b.tracks[static_cast<std::size_t>(c[0].items[1].index)].uuid == "t-lv");
        REQUIRE(c[0].path.size() >= 2);
        CHECK(c[0].path.front().y == Approx(5.1 * MM).margin(1));
        CHECK(c[0].path.back().y == Approx(9.9 * MM).margin(1));
        CHECK(res.creepage_pairs == 1);  // the other pairs are further apart than 6 mm
        CHECK(res.creepage_searches >= 1);
    }
    // Off: nothing checked.
    DrcResult off = check(b, r, false, false);
    CHECK(creepage(off).empty());
    CHECK(off.creepage_pairs == 0);
    // In the report: the description, the path, and the counts.
    DrcResult res = check(b, r, true);
    std::ostringstream o;
    write_json(o, b, r, res, "x", nullptr, false);
    CHECK_THAT(o.str(), ContainsSubstring("\"type\": \"creepage\""));
    CHECK_THAT(o.str(), ContainsSubstring("\"path\": [["));
    CHECK_THAT(o.str(), ContainsSubstring("\"creepage_searches\": "));
    CHECK_THAT(describe(b, creepage(res)[0]), ContainsSubstring("creepage: 4.800 mm < 6.000 mm on F.Cu"));
}

TEST_CASE("creepage: no creepage rule, or none above 0, checks nothing", "[creepage][drc]") {
    Pcb p(false);
    p.segment(5, 5, 15, 5, 0.2, "F.Cu", "HV").segment(5, 6, 15, 6, 0.2, "F.Cu", "LV");
    Board b = read_board(p.str());
    for (const char* text : {"(version 1)\n(rule c (constraint clearance (min 0.1mm)))\n",
                             "(version 1)\n(rule z (constraint creepage (min 0mm)))\n"}) {
        DrcResult res = check(b, with_rules(b, text), false);
        CHECK(creepage(res).empty());
        CHECK(res.creepage_searches == 0);
    }
    // Pairs further apart than any rule asks aren't searched.
    Pcb q(false);
    q.segment(5, 5, 15, 5, 0.2, "F.Cu", "HV").segment(5, 50, 15, 50, 0.2, "F.Cu", "LV");
    Board bq = read_board(q.str());
    DrcResult far = check(bq, with_rules(bq, kHv), false);
    CHECK(far.creepage_pairs == 0);
}

TEST_CASE("creepage: the rule that decides, severities, layers", "[creepage][drc]") {
    Pcb p(false, 2);
    p.edge_rect(0, 0, 60, 40);
    p.segment(5, 5, 15, 5, 0.2, "F.Cu", "HV1").segment(5, 10, 15, 10, 0.2, "F.Cu", "LV1");     // 4.8 < 6 (hv)
    p.segment(5, 20, 15, 20, 0.2, "F.Cu", "LV2").segment(5, 21, 15, 21, 0.2, "F.Cu", "LV3");   // 0.8 < 1 (base)
    p.segment(25, 5, 35, 5, 0.2, "F.Cu", "W1").segment(25, 10, 35, 10, 0.2, "F.Cu", "X1");     // warning
    p.segment(25, 20, 35, 20, 0.2, "F.Cu", "Q1").segment(25, 25, 35, 25, 0.2, "F.Cu", "X2");   // ignored
    p.segment(45, 5, 55, 5, 0.2, "In1.Cu", "O1").segment(45, 7, 55, 7, 0.2, "In1.Cu", "O2");   // outer rule: no
    p.segment(45, 20, 55, 20, 0.2, "B.Cu", "O3").segment(45, 22, 55, 22, 0.2, "B.Cu", "O4");   // 1.8 < 3
    Board b = read_board(p.str());
    Rules r = with_rules(b, "(version 1)\n(rule base (constraint creepage (min 1mm)))\n" + kHv.substr(12) +
                                "(rule warn (severity warning) (condition \"A.NetName == 'W*' || B.NetName == 'W*'\") (constraint creepage (min 6mm)))\n"
                                "(rule quiet (severity ignore) (condition \"A.NetName == 'Q*' || B.NetName == 'Q*'\") (constraint creepage (min 6mm)))\n"
                                "(rule outer (layer outer) (condition \"A.NetName == 'O*' && B.NetName == 'O*'\") (constraint creepage (min 3mm)))\n");
    for (bool kicad : {true, false}) {
        INFO(kicad);
        auto c = creepage(check(b, r, kicad));
        std::vector<std::pair<std::string, double>> got;
        for (const auto& v : c) got.emplace_back(r.custom->rules[static_cast<std::size_t>(v.rule)].name, std::round(v.actual / 1000));
        std::sort(got.begin(), got.end());
        CHECK(got == std::vector<std::pair<std::string, double>>{{"base", 800}, {"hv", 4800}, {"outer", 1800}, {"warn", 4800}});
        for (const auto& v : c)
            CHECK(v.severity == (r.custom->rules[static_cast<std::size_t>(v.rule)].name == "warn" ? "warning" : "error"));
    }
}

TEST_CASE("creepage: a track of a third net blocks KiCad's paths; the surface crosses it", "[creepage][drc]") {
    Pcb p(false);
    p.edge_rect(0, 0, 40, 30);
    p.raw(pad("P1", 20, 10, 1, 1, "HV")).raw(pad("P2", 20, 20, 1, 1, "LV"));
    p.segment(5, 15, 35, 15, 0.2, "F.Cu", "GND");
    Board b = read_board(p.str());
    Rules r = with_rules(b, "(version 1)\n(rule hv (condition \"A.NetName == 'HV' && B.NetName == 'LV'\") (constraint creepage (min 30mm)))\n");
    CHECK(creepage(check(b, r, true)).empty());
    auto c = creepage(check(b, r, false));
    REQUIRE(c.size() == 1);
    CHECK(c[0].actual == Approx(8.8 * MM).margin(1));
}

TEST_CASE("creepage: the physical surface goes over the board edge", "[creepage][drc]") {
    Pcb p(false);
    p.raw("(general (thickness 1))");
    p.edge_rect(0, 0, 20, 20);
    p.segment(5, 0.35, 15, 0.35, 0.2, "F.Cu", "HV").segment(5, 0.35, 15, 0.35, 0.2, "B.Cu", "LV");
    Board b = read_board(p.str());
    CHECK(b.thickness == Approx(1 * MM));
    Rules r = with_rules(b, kHv);
    CHECK(creepage(check(b, r, true)).empty());  // KiCad: different layers never meet
    auto c = creepage(check(b, r, false));
    REQUIRE(c.size() == 1);
    CHECK(c[0].actual == Approx((0.25 + 1 + 0.25) * MM).margin(1));
    CHECK(c[0].layer == 0);
    // A board without (general (thickness ...)) is KiCad's default, 1.6 mm.
    Pcb q(false);
    CHECK(read_board(q.str()).thickness == Approx(1.6 * MM));
}

TEST_CASE("creepage: plated pads on every layer are reported once", "[creepage][drc]") {
    Pcb p(false, 2);
    p.edge_rect(0, 0, 40, 30);
    p.raw(pad("J1", 10, 10, 1.6, 1.6, "HV", "\"*.Cu\"", "thru_hole", " (drill 0.8)"));
    p.raw(pad("J2", 14, 10, 1.6, 1.6, "LV", "\"*.Cu\"", "thru_hole", " (drill 0.8)"));
    Board b = read_board(p.str());
    Rules r = with_rules(b, kHv);
    for (bool kicad : {true, false}) {
        INFO(kicad);
        auto c = creepage(check(b, r, kicad));
        REQUIRE(c.size() == 1);
        CHECK(c[0].actual == Approx(2.4 * MM).margin(1));
        CHECK(c[0].items[0].kind == ItemKind::Pad);
        CHECK(c[0].items[1].kind == ItemKind::Pad);
    }
}

TEST_CASE("creepage: KiCad's reported slot cases, by hand", "[creepage][drc]") {
    // The boards tests/kicad/creep_rounded_slot, creep_two_slots and creep_joined_slots (plan
    // item 101).
    auto run = [&](Pcb& p, bool kicad, bool slots = false) {
        const Board b = read_board(p.str());
        auto c = creepage(check(b, with_rules(b, "(version 1)\n(rule all (constraint creepage (min 30mm)))\n"), kicad));
        if (slots && kicad) {
            // At 30 mm KiCad includes the unconnected pads of the two slots. Each
            // track is 1.5 mm from the nearer axis, less the two radii (0.5 and 0.25).
            REQUIRE(c.size() == 3);
            std::erase_if(c, [](const Violation& v) {
                if (v.items[0].kind != ItemKind::Pad && v.items[1].kind != ItemKind::Pad) return false;
                CHECK(std::abs(v.actual - 0.75 * MM) < 1);
                return true;
            });
        }
        REQUIRE(c.size() == 1);
        return c[0].actual / MM;
    };
    // An arc is given as chords, at most 100 nm from it and on the material's side of a slot:
    // the path is short of the true one by a few hundred nanometres at most, never long.
    constexpr double chords = 5e-4;
    auto check_path = [&](Pcb& p, double by_hand) {
        for (bool kicad : {true, false}) {
            const double d = run(p, kicad);
            INFO((kicad ? "KiCad's model " : "physical model ") << d << " by hand " << by_hand);
            CHECK(std::abs(d - by_hand) < chords);
        }
    };
    SECTION("issue 23578: a slot drawn as a rectangle with rounded corners") {
        // Pads 2 x 2 mm at x 6 and 18, y 15; the slot is x 11.5 to 12.5, y 10 to 20.
        auto board = [](const std::string& slot) {
            Pcb p(false);
            p.edge_rect(0, 0, 40, 30).raw(pad("P1", 6, 15, 2, 2, "HV")).raw(pad("P2", 18, 15, 2, 2, "LV"));
            p.raw("(gr_rect " + slot + " (fill no) (layer \"Edge.Cuts\") (uuid \"slot\"))");
            return p;
        };
        // From the pad's corner (7, 14) to the tangent point of a corner circle, round it by the
        // angle between the tangent and the slot's end, along the end, and the same down again.
        auto by_hand = [](double r) {
            const double dx = 11.5 + r - 7, dy = 14 - (10 + r), d = std::hypot(dx, dy);
            const double tangent = std::sqrt(d * d - r * r);
            const double turn = std::atan2(dy, dx) + std::asin(r / d);  // the tangent's slope
            return 2 * (tangent + r * turn) + (1 - 2 * r);
        };
        CHECK(by_hand(0.5) == Approx(12.8583).margin(5e-5));  // KiCad 10.0.9's answers
        CHECK(by_hand(0.2) == Approx(12.9666).margin(5e-5));
        CHECK(by_hand(0) == Approx(13.0416).margin(5e-5));
        for (const auto& [slot, r] : std::vector<std::pair<std::string, double>>{{"(start 11.5 10) (end 12.5 20) (radius 0.5)", 0.5},
                                                                                {"(start 12.5 20) (end 11.5 10) (radius 0.5)", 0.5},
                                                                                {"(start 11.5 10) (end 12.5 20) (radius 7)", 0.5},
                                                                                {"(start 11.5 10) (end 12.5 20) (radius 0.2)", 0.2},
                                                                                {"(start 11.5 10) (end 12.5 20) (radius 0)", 0},
                                                                                {"(start 11.5 10) (end 12.5 20)", 0}}) {
            INFO(slot);
            Pcb p = board(slot);
            check_path(p, by_hand(r));
        }
    }
    SECTION("issue 24523: between the ends of two parallel slots") {
        // Slots 6 x 1 mm: one ends at a half circle about (15, 14), the other at one about
        // (15, 15.5). Straight down 1.25 mm from the track, round the first circle until the
        // tangent that crosses to the other one, round that, and 1.25 mm down to the track.
        const std::string npth = "(pad \"\" np_thru_hole oval (at 0 0) (size 6 1) (drill oval 6 1) (layers \"*.Cu\")))";
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30);
        p.raw("(footprint \"L:H\" (layer \"F.Cu\") (at 17.5 14) " + npth).raw("(footprint \"L:H\" (layer \"F.Cu\") (at 12.5 15.5) " + npth);
        p.segment(13, 12.5, 17, 12.5, 0.5, "F.Cu", "HV").segment(13, 17, 17, 17, 0.5, "F.Cu", "LV");
        const double by_hand = 2 * 1.25 + std::sqrt(1.5 * 1.5 - 1) + 2 * 0.5 * std::asin(1 / 1.5);
        CHECK(by_hand == Approx(4.3478).margin(5e-5));  // KiCad 10.0.9's answer
        for (bool kicad : {true, false}) CHECK(run(p, kicad, true) == Approx(by_hand).margin(1e-6));  // slot ends are exact
    }
    SECTION("issue 24875: two rounded slots that overlap") {
        // They are one hole, with no path through the joint. An arc of each ends at (16, 14.35):
        // each slot is still a loop of its own. The path is round the left end of the first slot.
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30);
        p.raw("(gr_rect (start 10 14) (end 16 15.3) (radius 0.35) (fill no) (layer \"Edge.Cuts\") (uuid \"slot1\"))");
        p.raw("(gr_rect (start 15.6 13.35) (end 22 14.35) (radius 0.4) (fill no) (layer \"Edge.Cuts\") (uuid \"slot2\"))");
        p.segment(11, 12.5, 15.2, 12.5, 0.5, "F.Cu", "HV").segment(11, 16.8, 17, 16.8, 0.5, "F.Cu", "LV");
        // From the round end of the track about (11, 12.5) to the corner circle about
        // (10.35, 14.35), round it until the path goes straight down, and the same down again.
        const double r = 0.35, dx = 0.65, dy = 1.85, d = std::hypot(dx, dy);
        const double by_hand = 2 * (std::sqrt(d * d - r * r) - 0.25 + r * (std::atan2(dx, dy) + std::asin(r / d))) + 0.6;
        CHECK(by_hand == Approx(4.3209).margin(5e-5));  // KiCad 10.0.9's answer
        check_path(p, by_hand);
    }
}

TEST_CASE("creepage: holes, slots, cutouts and outlines", "[creepage][drc]") {
    auto run = [&](Pcb& p, bool kicad = true) {
        Board b = read_board(p.str());
        auto c = creepage(check(b, with_rules(b, "(version 1)\n(rule hv (condition \"A.NetName == 'HV'\") (constraint creepage (min 30mm)))\n"), kicad));
        return c.empty() ? -1.0 : c[0].actual / MM;
    };
    const double pads = 2 * 0.5;  // two 1 mm square pads, 6 mm apart centre to centre
    {
        // An unplated round hole on the line: round it.
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).raw(pad("P1", 10, 15, 1, 1, "HV")).raw(pad("P2", 16, 15, 1, 1, "LV"));
        p.raw("(footprint \"L:H\" (layer \"F.Cu\") (at 13 15) (pad \"\" np_thru_hole circle (at 0 0) (size 2 2) (drill 2) (layers \"*.Cu\")))");
        CHECK(run(p) > 6 - pads + 0.1);
        CHECK(run(p) < 8);
    }
    {
        // A routed slot (an Edge.Cuts rectangle inside the outline), corner to corner.
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).raw(pad("P1", 6, 15, 2, 2, "HV")).raw(pad("P2", 18, 15, 2, 2, "LV"));
        p.raw("(gr_rect (start 11.5 10) (end 12.5 20) (fill no) (layer \"Edge.Cuts\") (uuid \"slot\"))");
        CHECK(run(p) == Approx(2 * std::hypot(4.5, 4.0) + 1).margin(1e-6));
    }
    {
        // A notch with a round end, from lines and an arc: chords outside the board, so a
        // little short of the true path, never long.
        Pcb p(false);
        for (auto [x0, y0, x1, y1] : std::vector<std::array<double, 4>>{
                 {0, 0, 40, 0}, {40, 0, 40, 30}, {40, 30, 22, 30}, {18, 30, 0, 30}, {0, 30, 0, 0}, {22, 30, 22, 22}, {18, 22, 18, 30}}) {
            std::ostringstream o;
            o << "(gr_line (start " << x0 << " " << y0 << ") (end " << x1 << " " << y1 << ") (layer \"Edge.Cuts\"))";
            p.raw(o.str());
        }
        p.raw("(gr_arc (start 22 22) (mid 20 20) (end 18 22) (layer \"Edge.Cuts\"))");
        p.raw(pad("P1", 15, 28, 1, 1, "HV")).raw(pad("P2", 25, 28, 1, 1, "LV"));
        const double d = run(p);
        // From the pad corner (15.5, 27.5) along the tangent to the circle at (20, 22), r 2,
        // round it and back down to the other pad.
        const double t = std::sqrt(4.5 * 4.5 + 5.5 * 5.5 - 4);
        CHECK(d == Approx(18.3196).margin(2e-4));  // KiCad's answer (tests/kicad/creep_arcs)
        CHECK(d > 2 * t);
        // Open outline (a missing side): unbounded, so the straight line.
        Pcb q(false);
        q.raw("(gr_line (start 0 0) (end 40 0) (layer \"Edge.Cuts\"))").raw(pad("P1", 15, 28, 1, 1, "HV")).raw(pad("P2", 25, 28, 1, 1, "LV"));
        CHECK(run(q) == Approx(9).margin(1e-6));
    }
    {
        // A panel: a board with a square notch and a second board beside it. The pair is
        // bounded by its own board's outline, so round the notch, not straight across it.
        Pcb p(false);
        for (auto [x0, y0, x1, y1] : std::vector<std::array<double, 4>>{{0, 0, 40, 0},
                                                                         {40, 0, 40, 30},
                                                                         {40, 30, 22, 30},
                                                                         {22, 30, 22, 22},
                                                                         {22, 22, 18, 22},
                                                                         {18, 22, 18, 30},
                                                                         {18, 30, 0, 30},
                                                                         {0, 30, 0, 0}}) {
            std::ostringstream o;
            o << "(gr_line (start " << x0 << " " << y0 << ") (end " << x1 << " " << y1 << ") (layer \"Edge.Cuts\"))";
            p.raw(o.str());
        }
        p.raw("(gr_rect (start 50 0) (end 60 30) (fill no) (layer \"Edge.Cuts\") (uuid \"board-b\"))");
        p.raw(pad("P1", 15, 28, 1, 1, "HV")).raw(pad("P2", 25, 28, 1, 1, "LV"));
        const double around = 2 * std::hypot(2.5, 5.5) + 4;
        for (bool kicad : {true, false}) CHECK(run(p, kicad) == Approx(around).margin(1e-6));
        // The same with the other board first in the file.
        Pcb q(false);
        q.raw("(gr_rect (start 50 0) (end 60 30) (fill no) (layer \"Edge.Cuts\") (uuid \"board-a\"))");
        for (auto [x0, y0, x1, y1] : std::vector<std::array<double, 4>>{{0, 0, 40, 0},
                                                                         {40, 0, 40, 30},
                                                                         {40, 30, 22, 30},
                                                                         {22, 30, 22, 22},
                                                                         {22, 22, 18, 22},
                                                                         {18, 22, 18, 30},
                                                                         {18, 30, 0, 30},
                                                                         {0, 30, 0, 0}}) {
            std::ostringstream o;
            o << "(gr_line (start " << x0 << " " << y0 << ") (end " << x1 << " " << y1 << ") (layer \"Edge.Cuts\"))";
            q.raw(o.str());
        }
        q.raw(pad("P1", 15, 28, 1, 1, "HV")).raw(pad("P2", 25, 28, 1, 1, "LV"));
        CHECK(run(q) == Approx(around).margin(1e-6));
        // Copper outside every outline: unbounded, so straight across.
        Pcb o(false);
        o.edge_rect(0, 0, 10, 10).raw("(gr_rect (start 50 0) (end 60 30) (fill no) (layer \"Edge.Cuts\") (uuid \"board-b\"))");
        o.raw(pad("P1", 15, 28, 1, 1, "HV")).raw(pad("P2", 25, 28, 1, 1, "LV"));
        CHECK(run(o) == Approx(9).margin(1e-6));
    }
    {
        // A circle cut out of the board, and a round board.
        Pcb p(false);
        p.raw("(gr_circle (center 20 15) (end 40 15) (fill no) (layer \"Edge.Cuts\"))");
        p.raw("(gr_circle (center 20 15) (end 21 15) (fill no) (layer \"Edge.Cuts\"))");
        p.raw(pad("P1", 17, 15, 1, 1, "HV")).raw(pad("P2", 23, 15, 1, 1, "LV"));
        const double d = run(p);
        CHECK(d > 5);
        CHECK(d < 7);
    }
}

TEST_CASE("creepage: zone fills are conductors", "[creepage][drc]") {
    Pcb p(false);
    p.edge_rect(0, 0, 40, 30);
    p.raw("(zone (net \"HV\") (layer \"F.Cu\") (uuid \"z-hv\") (fill yes) (polygon (pts (xy 5 5) (xy 15 5) (xy 15 12) (xy 5 12))) "
          "(filled_polygon (layer \"F.Cu\") (pts (xy 5 5) (xy 15 5) (xy 15 12) (xy 5 12))))");
    p.segment(5, 16, 15, 16, 0.2, "F.Cu", "LV");
    Board b = read_board(p.str());
    for (bool kicad : {true, false}) {
        auto c = creepage(check(b, with_rules(b, kHv), kicad));
        REQUIRE(c.size() == 1);
        CHECK(c[0].actual == Approx(3.9 * MM).margin(1));
        CHECK(c[0].items[0].kind == ItemKind::Zone);
    }
}

TEST_CASE("creepage: of equal paths, the witness is the lowest uuid", "[creepage][drc]") {
    Pcb p(false);
    p.edge_rect(0, 0, 40, 30);
    p.segment(5, 10, 15, 10, 0.2, "F.Cu", "LV", "t-lv");
    p.segment(5, 5, 15, 5, 0.2, "F.Cu", "HV", "t-hv-b");
    p.segment(20, 10, 30, 10, 0.2, "F.Cu", "HV", "t-hv-a");  // also 4.8 away, end to end
    Board b = read_board(p.str());
    for (bool kicad : {true, false}) {
        auto c = creepage(check(b, with_rules(b, kHv), kicad));
        REQUIRE(c.size() == 1);
        std::string hv;
        for (const auto& it : c[0].items)
            if (b.tracks[static_cast<std::size_t>(it.index)].net == b.net_id("HV")) hv = b.tracks[static_cast<std::size_t>(it.index)].uuid;
        CHECK(hv == "t-hv-a");
    }
}

TEST_CASE("creepage: a full ring has no path to a round wall through its own caps", "[creepage][drc]") {
    Pcb p(false);
    p.edge_rect(0, 0, 60, 40);
    p.raw(R"((gr_circle (center 52.6 30) (end 52.75 30) (stroke (width 0.05)) (fill no) (layer "Edge.Cuts")))");
    p.raw(R"((footprint "L:P6" (layer "F.Cu") (at 50 30)
        (pad "1" smd custom (at 0 0) (size 0.4 0.4) (layers "F.Cu") (options (clearance outline) (anchor circle))
        (primitives (gr_circle (center 0 0) (end 2 0) (width 0.2) (fill no))) (net "A"))))");
    p.raw(R"((footprint "L:P7" (layer "F.Cu") (at 47.5 30)
        (pad "1" smd circle (at 0 0) (size 0.4 0.4) (layers "F.Cu") (net "B"))))");
    const Board b = read_board(p.str());
    const auto r = check(b, with_rules(b, "(version 1) (rule all (constraint creepage (min 1mm)))"), true);
    CHECK(r.creepage_arcs_unchecked == 0);
    const auto found = creepage(r);
    REQUIRE(found.size() == 1);
    CHECK(found.front().actual == Approx(200000));
}

TEST_CASE("creepage: rules without a condition, arcs, vias and zones as conductors", "[creepage][drc]") {
    // With no conditional rule KiCad resolves each pair with placeholder tracks of the two nets.
    Pcb p(false);
    p.edge_rect(0, 0, 60, 30);
    p.arc(5, 10, 10, 11.5, 15, 10, 0.2, "F.Cu", "A1");   // bulging towards the track: 1.3
    p.segment(5, 13, 15, 13, 0.2, "F.Cu", "B1");
    p.via(30, 10, 0.8, 0.4, "A2");                       // 4 - 0.4 - 0.1 = 3.5
    p.segment(25, 14, 35, 14, 0.2, "F.Cu", "B2");
    p.via(30, 20, 0.8, 0.4, "A2");                       // the same net again: a tie of its items
    p.raw("(zone (net \"A3\") (layer \"F.Cu\") (uuid \"z-1\") (fill yes) (polygon (pts (xy 45 5) (xy 55 5) (xy 55 8) (xy 45 8))) "
          "(filled_polygon (layer \"F.Cu\") (pts (xy 45 5) (xy 55 5) (xy 55 8) (xy 45 8))))");
    p.raw("(zone (net \"A3\") (layer \"F.Cu\") (uuid \"z-0\") (fill yes) (polygon (pts (xy 45 12) (xy 55 12) (xy 55 15) (xy 45 15))) "
          "(filled_polygon (layer \"F.Cu\") (pts (xy 45 12) (xy 55 12) (xy 55 15) (xy 45 15))))");
    p.segment(45, 10, 55, 10, 0.2, "F.Cu", "B3");        // 1.9 from both fills
    Board b = read_board(p.str());
    Rules r = with_rules(b, "(version 1)\n(rule all (constraint creepage (min 4mm)))\n");
    for (bool kicad : {true, false}) {
        INFO(kicad);
        auto c = creepage(check(b, r, kicad));
        std::vector<long> got;
        for (const auto& v : c) got.push_back(std::lround(v.actual / 1000));
        std::sort(got.begin(), got.end());
        // A1-B1, A2-B2, A3-B3, and between nets nearer than 4 mm (B1-A1 arcs aside, none).
        CHECK(std::count(got.begin(), got.end(), 1300) == 1);
        CHECK(std::count(got.begin(), got.end(), 3500) == 1);
        CHECK(std::count(got.begin(), got.end(), 1900) == 1);
        for (const auto& v : c)
            if (std::lround(v.actual / 1000) == 1900) {
                const auto zone = v.items[0].kind == ItemKind::Zone ? v.items[0] : v.items[1];
                CHECK(b.zones[static_cast<std::size_t>(zone.index)].uuid == "z-0");  // equal: the lower uuid
            }
    }
}

// ---- Cases found in review (pull request #16) ----

TEST_CASE("creepage: a floating conductor between far pads shortens the physical path", "[creepage][drc][review]") {
    // Two pads 12 mm apart with 10 mm of floating track between them: 1 mm + 1 mm over the
    // surface. The nets' direct gap is beyond the rule, so only a bound that knows of bridges
    // may drop the pair.
    Pcb p(false);
    p.edge_rect(0, 0, 40, 30);
    p.raw(pad("P1", 10, 15, 1, 1, "HV")).raw(pad("P2", 23, 15, 1, 1, "LV"));
    p.segment(11.6, 15, 21.4, 15, 0.2, "F.Cu", "FLOAT");
    Board b = read_board(p.str());
    Rules r = with_rules(b, kHv);
    {
        auto k = creepage(check(b, r, true));  // KiCad: HV to LV is 12 mm, the float passed by
        REQUIRE(k.size() == 1);
        CHECK(k[0].actual == Approx(1 * MM).margin(1));  // HV to the float
    }
    auto c = creepage(check(b, r, false));
    std::vector<long> got;
    for (const auto& v : c) got.push_back(std::lround(v.actual / 1000));
    std::sort(got.begin(), got.end());
    // HV to LV across the float (1 + 1), and HV to the float itself (1).
    CHECK(got == std::vector<long>{1000, 2000});
    // A chain of two floats, the second out of reach of both ends' boxes at the rule.
    Pcb q(false);
    q.edge_rect(0, 0, 60, 30);
    q.raw(pad("P1", 5, 15, 1, 1, "HV")).raw(pad("P2", 40, 15, 1, 1, "LV"));
    q.segment(6.6, 15, 16, 15, 0.2, "F.Cu", "F1").segment(17, 15, 27, 15, 0.2, "F.Cu", "F2").segment(28, 15, 38.4, 15, 0.2, "F.Cu", "F3");
    Board bq = read_board(q.str());
    auto cq = creepage(check(bq, with_rules(bq, "(version 1)\n(rule hv (condition \"A.NetName == 'HV' && B.NetName == 'LV'\") (constraint creepage (min 6mm)))\n"), false));
    REQUIRE(cq.size() == 1);
    CHECK(cq[0].actual == Approx((1 + 0.8 + 0.8 + 1) * MM).margin(1));
}

TEST_CASE("creepage: a rule on one outer layer is checked on that layer", "[creepage][drc][review]") {
    const std::string back = "(version 1)\n(rule back (layer \"B.Cu\") (constraint creepage (min 6mm)))\n";
    {
        // Net A has a pad on each face at one place; B's pad is on the back, 4 mm away. The
        // witness must be A's back pad whichever uuid sorts first.
        for (const char* front_ref : {"A0", "A9"}) {
            INFO(front_ref);
            Pcb p(false);
            p.edge_rect(0, 0, 40, 30);
            p.raw(pad(front_ref, 10, 15, 1, 1, "A")).raw(pad("A5", 10, 15, 1, 1, "A", "\"B.Cu\"")).raw(pad("B5", 15, 15, 1, 1, "B", "\"B.Cu\""));
            Board b = read_board(p.str());
            for (bool kicad : {true, false}) {
                INFO(kicad);
                auto c = creepage(check(b, with_rules(b, back), kicad));
                REQUIRE(c.size() == 1);
                CHECK(c[0].actual == Approx(4 * MM).margin(1));
                CHECK(c[0].layer == 1);
                for (const auto& it : c[0].items) CHECK(b.pads[static_cast<std::size_t>(it.index)].uuid != std::string("pad-") + front_ref);
            }
        }
    }
    {
        // Apart on each face: 1 mm on the front, where no rule asks anything, and 4 mm on the
        // back, where one asks 6.
        Pcb p(false);
        p.edge_rect(0, 0, 60, 30);
        p.raw(pad("A1", 10, 15, 1, 1, "A")).raw(pad("B1", 12, 15, 1, 1, "B"));
        p.raw(pad("A2", 40, 15, 1, 1, "A", "\"B.Cu\"")).raw(pad("B2", 45, 15, 1, 1, "B", "\"B.Cu\""));
        Board b = read_board(p.str());
        for (bool kicad : {true, false}) {
            INFO(kicad);
            auto c = creepage(check(b, with_rules(b, back), kicad));
            REQUIRE(c.size() == 1);
            CHECK(c[0].actual == Approx(4 * MM).margin(1));
            CHECK(c[0].layer == 1);
        }
        // Different amounts on the two faces: each face against its own.
        auto c = creepage(check(b, with_rules(b, "(version 1)\n(rule front (layer \"F.Cu\") (constraint creepage (min 0.5mm)))\n"
                                                 "(rule back (layer \"B.Cu\") (constraint creepage (min 6mm)))\n"), false));
        REQUIRE(c.size() == 1);
        CHECK(c[0].actual == Approx(4 * MM).margin(1));
    }
}

TEST_CASE("creepage: every board of a panel is searched", "[creepage][drc][review]") {
    // The same two nets on two boards: 9 mm apart on the one holding the lowest uuid, 4 mm on
    // the other.
    Pcb p(false);
    p.edge_rect(0, 0, 30, 30);
    p.raw("(gr_rect (start 40 0) (end 70 30) (fill no) (layer \"Edge.Cuts\") (uuid \"board-b\"))");
    p.raw(pad("A1", 5, 15, 1, 1, "HV")).raw(pad("B1", 15, 15, 1, 1, "LV"));
    p.raw(pad("A2", 50, 15, 1, 1, "HV")).raw(pad("B2", 55, 15, 1, 1, "LV"));
    Board b = read_board(p.str());
    for (bool kicad : {true, false}) {
        INFO(kicad);
        auto c = creepage(check(b, with_rules(b, kHv), kicad));
        REQUIRE(c.size() == 1);
        CHECK(c[0].actual == Approx(4 * MM).margin(1));
    }
    // Both too near: one finding on each board.
    for (bool kicad : {true, false}) {
        auto c = creepage(check(b, with_rules(b, "(version 1)\n(rule hv (condition \"A.NetName == 'HV'\") (constraint creepage (min 12mm)))\n"), kicad));
        CHECK(c.size() == 2);
    }
}

TEST_CASE("creepage: a floating pad joins opposite faces only through plating", "[creepage][drc][review]") {
    auto run = [](bool plated, bool same_face, double limit) {
        Pcb p(false);
        p.raw("(general (thickness 1.6))").edge_rect(0, 0, 40, 30);
        p.raw(pad("A1", 17.75, 15, 1, 1, "A"));
        p.raw(pad("B1", 22.25, 15, 1, 1, "B", same_face ? "\"F.Cu\"" : "\"B.Cu\""));
        p.raw(pad("N1", 20, 15, 3, 3, "", "\"*.Cu\"", plated ? "thru_hole" : "np_thru_hole", " (drill 1)"));
        Board b = read_board(p.str());
        Rules r = with_rules(b, "(version 1)\n(rule ab (condition \"A.NetName == 'A' && B.NetName == 'B'\") "
                                "(constraint creepage (min " + std::to_string(limit) + "mm)))\n");
        CHECK(creepage(check(b, r, true)).empty());
        return creepage(check(b, r, false));
    };
    // The two gaps cost 0.25 mm each. Only the unplated crossing also costs the wall thickness.
    CHECK(run(false, false, 2).empty());
    auto across = run(false, false, 3);
    REQUIRE(across.size() == 1);
    CHECK(across[0].actual == Approx(2.1 * MM).margin(1));
    auto plated = run(true, false, 2);
    REQUIRE(plated.size() == 1);
    CHECK(plated[0].actual == Approx(0.5 * MM).margin(1));
    auto along = run(false, true, 2);
    REQUIRE(along.size() == 1);
    CHECK(along[0].actual == Approx(0.5 * MM).margin(1));
}

TEST_CASE("creepage: a board inside a panel cutout has its own surface", "[creepage][drc][review]") {
    for (bool inner_first : {false, true}) {
        CAPTURE(inner_first);
        Pcb p(false);
        if (inner_first) p.edge_rect(20, 20, 80, 80);
        p.edge_rect(0, 0, 100, 100).edge_rect(10, 10, 90, 90);
        if (!inner_first) p.edge_rect(20, 20, 80, 80);
        p.raw(pad("A1", 45, 50, 1, 1, "HV")).raw(pad("B1", 50, 50, 1, 1, "LV"));
        for (bool kicad : {false, true}) {
            CAPTURE(kicad);
            Board b = read_board(p.str());
            auto c = creepage(check(b, with_rules(b, kHv), kicad));
            REQUIRE(c.size() == 1);
            CHECK(c[0].actual == Approx(4 * MM).margin(1));
        }
    }
}

TEST_CASE("creepage: a legacy arc with zero radius has no board surface", "[creepage][drc][outline]") {
    Pcb p(false);
    p.raw(R"((gr_arc (start 20 20) (end 20 20) (angle 90) (layer "Edge.Cuts") (width 0.05)))");
    const Board b = read_board(p.str());
    REQUIRE(b.edges.size() == 1);
    REQUIRE(b.edges.front().curved);
    REQUIRE(b.edges.front().geom.r == 0);
    const auto body = creep_body(b, 1000, {.kicad_loops = true, .physical_grooves = true});
    CHECK(body.open_pieces == 1);
    CHECK(body.outlines.empty());
    CHECK(body.outline_depth.empty());
    CHECK(body.outline_runs.empty());
    CHECK(body.outline_beziers.empty());
    CHECK(body.kicad_loops.empty());
    REQUIRE(body.holes.size() == 1);
    CHECK(body.holes.back().empty());
}

TEST_CASE("creepage: opposite quarter circles on one circle have separate walls", "[creepage][drc][overlap]") {
    Pcb p(false);
    p.edge_rect(0, 0, 40, 40);
    p.raw(R"((gr_arc (start 20 20) (end 30 20) (angle 90) (layer "Edge.Cuts") (width 0.05))
             (gr_line (start 20 30) (end 30 20) (layer "Edge.Cuts"))
             (gr_arc (start 20 20) (end 10 20) (angle 90) (layer "Edge.Cuts") (width 0.05))
             (gr_line (start 20 10) (end 10 20) (layer "Edge.Cuts")))");
    p.segment(19, 19, 19, 21, 0.5, "F.Cu", "A").segment(21, 19, 21, 21, 0.5, "B.Cu", "B");
    const Board b = read_board(p.str());
    const auto body = creep_body(b, 1000);
    REQUIRE(body.outlines.size() == 1);
    REQUIRE(body.holes.front().size() == 2);
    const auto r = check(b, with_rules(b, "(version 1) (rule cr (constraint creepage (min 20mm)))"), false);
    REQUIRE(creepage(r).size() == 1);
    CHECK(r.creepage_outlines_unchecked == 0);
}

TEST_CASE("creepage: a cutout union on a nested board keeps its own drills", "[creepage][drc][overlap]") {
    Pcb p(false);
    p.edge_rect(0, 0, 100, 100).edge_rect(5, 5, 95, 95).edge_rect(10, 10, 90, 90);
    p.edge_rect(30, 30, 70, 34).edge_rect(30, 66, 70, 70);
    p.edge_rect(31, 31, 33, 69).edge_rect(67, 31, 69, 69);
    p.raw(R"((footprint "L:H" (layer "F.Cu") (at 50 50)
              (pad "" np_thru_hole circle (at 0 0) (size 2 2) (drill 2) (layers "*.Cu"))))");
    p.raw(R"((footprint "L:OUT" (layer "F.Cu") (at 110 50)
              (pad "" np_thru_hole circle (at 0 0) (size 4 4) (drill 4) (layers "*.Cu"))))");
    auto body = creep_body(read_board(p.str()), 1000);
    REQUIRE(merge_physical_cutouts(body) == 0);
    REQUIRE(body.outlines.size() == 3);
    REQUIRE(body.outline_runs.size() == 3);
    REQUIRE(body.outline_beziers.size() == 3);
    REQUIRE(body.outline_depth.size() == 3);
    REQUIRE(body.holes.size() == 4);
    const auto island = outline_around(body, {50 * MM, 50 * MM});
    REQUIRE(island < body.outlines.size());
    CHECK(body.outline_depth[island] == 4);
    REQUIRE(body.holes[island].size() == 1);
    CHECK(body.holes[island].front().r == Approx(MM));
    REQUIRE(body.holes.back().size() == 1);
    CHECK(body.holes.back().front().r == Approx(2 * MM));
}

TEST_CASE("creepage: chords of an island cannot take its enclosing cutout", "[creepage][drc][review]") {
    Pcb p(false);
    p.edge_rect(0, 0, 100, 100);
    // The first arc starts at the left of the cutout. The island ends
    // 50 nm inside it, but the polygon of the island extends past that point.
    p.raw(R"((gr_arc (start 40 50) (mid 50 40) (end 60 50) (layer "Edge.Cuts"))
             (gr_arc (start 60 50) (mid 50 60) (end 40 50) (layer "Edge.Cuts"))
             (gr_circle (center 50 50) (end 59.99995 50) (layer "Edge.Cuts")))");
    const auto body = creep_body(read_board(p.str()), 1000);
    REQUIRE(body.outlines.size() == 2);
    const auto outer = outline_around(body, {5 * MM, 5 * MM});
    const auto island = outline_around(body, {50 * MM, 50 * MM});
    REQUIRE(outline_around(body, {40 * MM, 50 * MM}) == island);
    CHECK(body.holes[outer].size() == 1);
    CHECK(body.holes[island].empty());
}

TEST_CASE("creepage: each board owns its cutouts and unplated drills", "[creepage][drc][review]") {
    Pcb p(false);
    // The centre of the round cutout is on a second board, which has its own slot.
    // List the children first to check that the order of the loops does not matter.
    p.edge_rect(47, 45, 48, 55);
    p.raw(R"((gr_circle (center 50 50) (end 90 50) (layer "Edge.Cuts")))");
    p.edge_rect(0, 0, 100, 100).edge_rect(30, 30, 70, 70);
    p.edge_rect(110, 0, 150, 40);
    p.raw(R"((footprint "L:H1" (layer "F.Cu") (at 120 20)
              (pad "" np_thru_hole circle (at 0 0) (size 2 2) (drill 2) (layers "*.Cu"))))");
    p.raw(R"((footprint "L:H2" (layer "F.Cu") (at 60 60)
              (pad "" np_thru_hole oval (at 0 0) (size 4 1) (drill oval 4 1) (layers "*.Cu"))))");
    const auto body = creep_body(read_board(p.str()), 1000);
    REQUIRE(body.outlines.size() == 3);
    REQUIRE(body.holes.size() == 4);
    const auto outer = outline_around(body, {5 * MM, 5 * MM});
    const auto island = outline_around(body, {50 * MM, 50 * MM});
    const auto other = outline_around(body, {130 * MM, 20 * MM});
    REQUIRE(body.holes[outer].size() == 1);
    CHECK(body.holes[outer][0].r == Approx(40 * MM));
    REQUIRE(body.holes[island].size() == 2);
    CHECK(body.holes[island][0].poly.size() == 4);
    CHECK(body.holes[island][1].r == Approx(0.5 * MM));
    REQUIRE(body.holes[other].size() == 1);
    CHECK(body.holes[other][0].r == Approx(MM));
    CHECK(outline_around(body, {105 * MM, 5 * MM}) == body.outlines.size());
    CHECK(body.holes.back().empty());
}

TEST_CASE("creepage: floating copper with no net is not one conductor", "[creepage][drc][review]") {
    // A on the front and B on the back, each 0.25 mm from its own no-net pad, mid board: the
    // two no-net pads aren't joined, so there is no way from one face to the other near them.
    Pcb p(false);
    p.edge_rect(0, 0, 40, 30);
    p.raw(pad("A1", 20, 15, 1, 1, "A")).raw(pad("N1", 21.25, 15, 1, 1, ""));
    p.raw(pad("B1", 22.5, 15, 1, 1, "B", "\"B.Cu\"")).raw(pad("N2", 21.25, 15, 1, 1, "", "\"B.Cu\""));
    Board b = read_board(p.str());
    Rules r = with_rules(b, "(version 1)\n(rule ab (condition \"A.NetName == 'A' && B.NetName == 'B'\") (constraint creepage (min 2mm)))\n");
    CHECK(creepage(check(b, r, false)).empty());
    // A net to copper with no net is still measured, to the nearest such item.
    auto c = creepage(check(b, with_rules(b, "(version 1)\n(rule a (condition \"A.NetName == 'A' || B.NetName == 'A'\") (constraint creepage (min 2mm)))\n"), false));
    REQUIRE(c.size() == 1);
    CHECK(c[0].actual == Approx(0.25 * MM).margin(1));
    // A plated no-net pad through the board does join the faces.
    Pcb q(false);
    q.edge_rect(0, 0, 40, 30);
    q.raw(pad("A1", 20, 15, 1, 1, "A")).raw(pad("B1", 22.5, 15, 1, 1, "B", "\"B.Cu\""));
    q.raw(pad("N1", 21.25, 15, 1, 1, "", "\"*.Cu\"", "thru_hole", " (drill 0.5)"));
    Board bq = read_board(q.str());
    auto cq = creepage(check(bq, r, false));
    REQUIRE(cq.size() == 1);
    CHECK(cq[0].actual == Approx(0.5 * MM).margin(1));
}

TEST_CASE("creepage: a rule that sets only a maximum doesn't hide an earlier minimum", "[creepage][dru][review]") {
    Pcb p(false);
    p.edge_rect(0, 0, 40, 30);
    p.segment(5, 5, 15, 5, 0.2, "F.Cu", "HV").segment(5, 10, 15, 10, 0.2, "F.Cu", "LV");
    Board b = read_board(p.str());
    Rules r = with_rules(b, "(version 1)\n(rule base (constraint creepage (min 6mm)))\n"
                            "(rule cap (condition \"A.Net != B.Net\") (constraint creepage (max 10mm)))\n");
    for (bool kicad : {true, false}) {
        INFO(kicad);
        auto c = creepage(check(b, r, kicad));
        REQUIRE(c.size() == 1);
        CHECK(c[0].actual == Approx(4.8 * MM).margin(1));
    }
}

TEST_CASE("creepage: a Bezier contributes to KiCad's midpoint test only", "[creepage][drc]") {
    auto run = [](bool lens, int left, bool kicad, bool reverse = false) {
        Pcb p(false);
        p.edge_rect(0, 0, 20, 20);
        p.raw(lens ? R"((gr_curve (pts (xy 10 9) (xy 9 9) (xy 9 11) (xy 10 11)) (layer "Edge.Cuts")))"
                   : R"((gr_line (start 10 9) (end 10 11) (layer "Edge.Cuts")))");
        p.raw(R"((gr_curve (pts (xy 10 9) (xy 11 9) (xy 11 11) (xy 10 11)) (layer "Edge.Cuts")))");
        p.via(left, 10, 1, 0.3, "HV").via(12, 10, 1, 0.3, "LV");
        Board b = read_board(p.str());
        if (reverse) std::reverse(b.edges.begin(), b.edges.end());
        return creepage(check(b, with_rules(b, kHv), kicad));
    };
    // The straight side blocks the direct step and supplies both endpoints.
    for (bool reverse : {false, true}) {
        const auto bent = run(false, 8, true, reverse);
        REQUIRE(bent.size() == 1);
        CHECK(bent.front().actual == Approx(3472136).margin(1));
    }
    const auto physical = run(false, 8, false);
    REQUIRE(physical.size() == 1);
    CHECK(physical.front().actual == Approx(3484244).margin(1));
    // Two Beziers give no corners. The midpoint is in the hole at x=10,
    // on the board at x=9. The physical path still has to go around it.
    CHECK(run(true, 8, true).empty());
    const auto direct = run(true, 6, true);
    REQUIRE(direct.size() == 1);
    CHECK(direct.front().actual == Approx(5 * MM));
    const auto around = run(true, 6, false);
    REQUIRE(around.size() == 1);
    CHECK(around.front().actual > 5 * MM);
}

TEST_CASE("creepage: KiCad tests a step across a Bezier notch against the outer outline", "[creepage][drc]") {
    auto run = [](int left) {
        Pcb p(false);
        p.raw(R"((gr_line (start 0 0) (end 9 0) (layer "Edge.Cuts"))
                 (gr_curve (pts (xy 9 0) (xy 9 4) (xy 11 4) (xy 11 0)) (layer "Edge.Cuts"))
                 (gr_line (start 11 0) (end 20 0) (layer "Edge.Cuts"))
                 (gr_line (start 20 0) (end 20 20) (layer "Edge.Cuts"))
                 (gr_line (start 20 20) (end 0 20) (layer "Edge.Cuts"))
                 (gr_line (start 0 20) (end 0 0) (layer "Edge.Cuts")))");
        p.via(left, 1.5, 1, 0.3, "HV").via(12, 1.5, 1, 0.3, "LV");
        const Board b = read_board(p.str());
        return creepage(check(b, with_rules(b, kHv), true));
    };
    CHECK(run(8).empty());
    const auto direct = run(6);
    REQUIRE(direct.size() == 1);
    CHECK(direct.front().actual == Approx(5 * MM));
}

TEST_CASE("creepage: a round board drawn as two arcs has its cutout", "[creepage][drc][review]") {
    auto run = [&](const std::string& outline) {
        Pcb p(false);
        p.raw(outline);
        p.raw("(gr_circle (center 20 15) (end 21 15) (fill no) (layer \"Edge.Cuts\"))");
        p.raw(pad("P1", 17, 15, 1, 1, "HV")).raw(pad("P2", 23, 15, 1, 1, "LV"));
        Board b = read_board(p.str());
        auto c = creepage(check(b, with_rules(b, "(version 1)\n(rule hv (condition \"A.NetName == 'HV'\") (constraint creepage (min 30mm)))\n"), true));
        return c.empty() ? -1.0 : c[0].actual / MM;
    };
    const double circle = run("(gr_circle (center 20 15) (end 40 15) (fill no) (layer \"Edge.Cuts\"))");
    const double arcs = run("(gr_arc (start 0 15) (mid 20 -5) (end 40 15) (layer \"Edge.Cuts\")) (gr_arc (start 40 15) (mid 20 35) (end 0 15) (layer \"Edge.Cuts\"))");
    CHECK(circle > 5.05);  // round the 1 mm cutout, not the 5 mm straight through it
    CHECK(arcs == Approx(circle).margin(1e-3));
}

TEST_CASE("creepage: a small cutout near a curved board edge is a hole", "[creepage][drc][review]") {
    // A round board of radius 10 mm and a 0.1 mm round cutout at (9.7, 1.93), inside the board
    // but outside a coarse polygon of it, between two small pads: round the cutout, as round
    // the same hole drilled unplated, not straight across it. The edge drawn as a circle and
    // as two arcs.
    auto run = [&](const std::string& outline, const std::string& hole) {
        Pcb p(false);
        p.raw(outline).raw(hole);
        p.raw(pad("P1", 9.7, 1.73, 0.01, 0.01, "HV")).raw(pad("P2", 9.7, 2.13, 0.01, 0.01, "LV"));
        Board b = read_board(p.str());
        auto c = creepage(check(b, with_rules(b, "(version 1)\n(rule hv (condition \"A.NetName == 'HV'\") (constraint creepage (min 2mm)))\n"), true));
        return c.empty() ? -1.0 : c[0].actual / MM;
    };
    const std::string circle = "(gr_circle (center 0 0) (end 10 0) (fill no) (layer \"Edge.Cuts\"))";
    const std::string arcs = "(gr_arc (start -10 0) (mid 0 -10) (end 10 0) (layer \"Edge.Cuts\")) (gr_arc (start 10 0) (mid 0 10) (end -10 0) (layer \"Edge.Cuts\"))";
    const std::string cut = "(gr_circle (center 9.7 1.93) (end 9.8 1.93) (fill no) (layer \"Edge.Cuts\"))";
    const std::string drilled = "(footprint \"L:H\" (layer \"F.Cu\") (at 9.7 1.93) (pad \"\" np_thru_hole circle (at 0 0) (size 0.2 0.2) (drill 0.2) (layers \"*.Cu\")))";
    const double want = run(circle, drilled);
    CHECK(want > 0.39 + 0.02);  // 0.39 mm is straight across
    CHECK(run(circle, cut) == Approx(want).margin(1e-3));
    CHECK(run(arcs, cut) == Approx(want).margin(1e-3));
}

TEST_CASE("creepage: KiCad's model looks as far as the board's largest creepage rule", "[creepage][drc]") {
    // Issue #22 (tests/kicad creep_target and creep_target_alone): KiCad leaves an arc's half
    // width out when it sifts shapes by the limit, so whether it finds the 0.0635 mm between
    // this arc and this track depends on another rule's 3 mm, for nets that aren't there.
    auto run = [&](const std::string& more, bool kicad) {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30);
        p.arc(6.2, 5.4, 5.7629, 5.70147, 5.3, 5.3, 0.15, "F.Cu", "A");
        p.segment(4.79663, 5.62225, 5.20337, 5.62225, 0.15, "F.Cu", "B");
        Board b = read_board(p.str());
        std::vector<double> out;
        for (const auto& v : creepage(check(b, with_rules(b, "(version 1)\n(rule near (condition \"A.Net != B.Net\") (constraint creepage (min 0.1mm)))\n" + more), kicad)))
            out.push_back(v.actual / MM);
        return out;
    };
    const std::string far = "(rule far (condition \"A.NetName == 'HV*'\") (constraint creepage (min 3mm)))\n";
    CHECK(run("", true).empty());
    const auto found = run(far, true);
    REQUIRE(found.size() == 1);
    CHECK(found[0] == Approx(0.0635).margin(1e-4));
    CHECK(run("", false) == run(far, false));  // the surface distance doesn't depend on it
}

TEST_CASE("creepage: KiCad's model connects copper to holes and cutouts as KiCad does", "[creepage][drc]") {
    // Issue #22; tests/kicad creep_edge_copper pins KiCad's answers.
    auto run = [&](Pcb& p) {
        Board b = read_board(p.str());
        std::vector<double> out;
        for (const auto& v : creepage(check(b, with_rules(b, "(version 1)\n(rule all (condition \"A.Net != B.Net\") (constraint creepage (min 3mm)))\n"), true)))
            out.push_back(v.actual / MM);
        return out;
    };
    auto circle = [](double x, double y, double r) {
        std::ostringstream o;
        o << "(gr_circle (center " << x << " " << y << ") (end " << x + r << " " << y << ") (layer \"Edge.Cuts\"))";
        return o.str();
    };
    {
        // Vias whose centres are over the 3 mm limit from the cutout's centre: no path.
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).raw(circle(8, 10, 3));
        p.via(10.9002, 8.6476, 0.3, 0.1, "A").via(10.9002, 11.3524, 0.3, 0.1, "B");
        CHECK(run(p).empty());
    }
    {
        // A via over the cutout's wall: it reaches the wall at 0.
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).raw(circle(22, 10, 1.5));
        p.via(20.48, 10, 0.6, 0.3, "A").via(22, 7.9, 0.6, 0.3, "B");
        const auto d = run(p);
        REQUIRE(d.size() == 1);
        CHECK(d[0] == Approx(2.1195).margin(1e-4));
    }
    {
        // A track that ends inside an unplated hole.
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30);
        p.raw("(footprint \"L:H\" (layer \"F.Cu\") (at 16 10) (pad \"\" np_thru_hole circle (at 0 0) (size 1 1) (drill 1) (layers \"*.Cu\")))");
        p.segment(13, 10, 15.7, 10.1, 0.2, "F.Cu", "A").via(16.9, 10.3, 0.4, 0.2, "B");
        const auto d = run(p);
        REQUIRE(d.size() == 1);
        CHECK(d[0] == Approx(1.5379).margin(1e-4));
    }
    {
        // A track over a cutout's corner: out from the corner to the copper's side, not 0.
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).raw("(gr_rect (start 18 8) (end 20 12) (layer \"Edge.Cuts\"))");
        p.segment(15, 8.05, 18.1, 8.05, 0.2, "F.Cu", "A").segment(20.3, 7, 23, 7, 0.2, "F.Cu", "B");
        const auto d = run(p);
        REQUIRE(d.size() == 1);
        CHECK(d[0] == Approx(2.4580).margin(1e-4));
    }
    {
        // Along a cutout's side, under a third net's track (creep_edge_track).
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).raw("(gr_rect (start 15 10) (end 17 13) (layer \"Edge.Cuts\"))");
        p.segment(14, 7, 14, 9.5, 0.2, "F.Cu", "HV").segment(18, 9.5, 18, 13.5, 0.2, "F.Cu", "LV");
        p.segment(16, 9, 16, 11, 0.2, "F.Cu", "GND");
        Board b = read_board(p.str());
        bool seen = false;
        for (const auto& v : creepage(check(b, with_rules(b, kHv), true))) seen = seen || v.actual / MM == Approx(3.9180).margin(1e-4);
        CHECK(seen);
    }
}

TEST_CASE("creepage: KiCad's model at round walls and for tracks of no length", "[creepage][drc]") {
    // tests/kicad creep_round_walls and creep_zero_tracks pin KiCad's answers.
    auto run = [&](Pcb& p) {
        Board b = read_board(p.str());
        const auto v = creepage(check(b, with_rules(b, "(version 1)\n(rule all (condition \"A.Net != B.Net\") (constraint creepage (min 3mm)))\n"), true));
        return v.empty() ? -1.0 : v[0].actual / MM;
    };
    const std::string slot = "(footprint \"L:H\" (layer \"F.Cu\") (at 30 10 200.5) (pad \"\" np_thru_hole oval (at 0 0 200.5) ";
    {
        // Copper over a round cutout: the step's middle is inside KiCad's polygon, so no path.
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).raw("(gr_circle (center 20 10) (end 20.5 10) (layer \"Edge.Cuts\"))");
        p.via(19.818, 10.6783, 0.4, 0.2, "A").via(19.571, 9.5036, 0.8, 0.4, "B");
        CHECK(run(p) == -1);
    }
    {
        // Tracks across a slot.
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).raw(slot + "(size 0.9 0.6) (drill oval 0.9 0.6) (layers \"*.Cu\")))");
        p.segment(29.8452, 9.922, 27.1213, 11.179, 0.25, "F.Cu", "A").segment(30.3312, 9.529, 30.5234, 9.759, 0.25, "F.Cu", "B");
        CHECK(run(p) == -1);
    }
    {
        // A track of no length is a segment in KiCad, a via is a circle: one has no way past a
        // round cutout, the other has.
        for (const bool track : {true, false}) {
            Pcb p(false);
            p.edge_rect(0, 0, 40, 30).raw("(gr_circle (center 10 10) (end 11.5 10) (layer \"Edge.Cuts\"))");
            if (track) p.segment(9.4727, 7.8618, 9.4727, 7.8618, 0.1, "F.Cu", "A");
            else p.via(9.4727, 7.8618, 0.1, 0.05, "A");
            p.via(11.3032, 9.1082, 0.2, 0.1, "B");
            CHECK((run(p) == -1) == track);
        }
    }
    {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).raw(slot + "(size 2.3 2) (drill oval 2.3 2) (layers \"*.Cu\")))");
        p.segment(30.4685, 11.6822, 30.4685, 11.6822, 0.6, "F.Cu", "A").via(28.2324, 9.2569, 0.8, 0.4, "B");
        CHECK(run(p) == Approx(2.9474).margin(1e-4));
    }
    {
        // And to an arc track: none.
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30);
        p.segment(10.03, 9.7981, 10.03, 9.7981, 0.25, "F.Cu", "A").arc(10.688, 10.1124, 10.457, 10.639, 9.888, 10.7285, 0.2, "F.Cu", "B");
        CHECK(run(p) == -1);
    }
}

TEST_CASE("creepage: KiCad's model at a slot's sides and at cutouts without a polygon", "[creepage][drc]") {
    // tests/kicad creep_slot_sides and creep_small_cutouts pin KiCad's answers.
    auto run = [&](Pcb& p, double max_error) {
        Board b = read_board(p.str());
        Rules r = with_rules(b, "(version 1)\n(rule all (condition \"A.Net != B.Net\") (constraint creepage (min 2mm)))\n");
        r.max_error = max_error;
        const auto v = creepage(check(b, r, true));
        return v.empty() ? -1.0 : v[0].actual / MM;
    };
    {
        // Along the straight side of the slot, between the ends that KiCad gives it.
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).raw("(footprint \"L:H\" (layer \"F.Cu\") (at 10 10 30) (pad \"\" np_thru_hole oval (at 0 0 30) "
                                      "(size 1.3 1) (drill oval 1.3 1) (layers \"*.Cu\")))");
        p.via(8.717, 10.467, 0.2, 0.1, "A").via(10.52, 9.4253, 0.2, 0.1, "B");
        CHECK(run(p, 5000) == Approx(1.9760).margin(1e-4));
    }
    {
        // From a track to the end of a side, though two connections reach the end arc.
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).raw("(footprint \"L:H\" (layer \"F.Cu\") (at 30 10 200.5) (pad \"\" np_thru_hole oval (at 0 0 200.5) "
                                      "(size 0.9 0.6) (drill oval 0.9 0.6) (layers \"*.Cu\")))");
        p.segment(28.91645, 9.90733, 28.00295, 10.3142, 0.25, "F.Cu", "A").via(30.3431, 9.6434, 0.8, 0.4, "B");
        CHECK(run(p, 5000) == Approx(1.0196).margin(1e-4));
    }
    {
        // A cutout with a radius below half of max_error: only the crossings of the wall count.
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).raw("(gr_circle (center 10 10) (end 10.3 10) (layer \"Edge.Cuts\"))");
        p.via(10.281, 10.52, 0.4, 0.2, "A").segment(9.584, 9.801, 9.868, 9.9, 0.1, "F.Cu", "B");
        CHECK(run(p, 1000000) == Approx(0.8965).margin(1e-4));
    }
}

TEST_CASE("creepage: KiCad's model of steps within a nanometre of a track", "[creepage][drc]") {
    // tests/kicad creep_track_ends pins KiCad's answers.
    auto run = [&](Pcb& p) {
        Board b = read_board(p.str());
        const auto v = creepage(check(b, with_rules(b, "(version 1)\n(rule all (constraint creepage (min 1mm)))\n"), true));
        return v.empty() ? -1.0 : v[0].actual / MM;
    };
    const std::string pth = " (pad \"1\" thru_hole roundrect (at 0 0 ";
    {
        // The step to the pad's corner passes 0.145 nm from the track's end (seed 104056804).
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).segment(4.7124, 10.434735, 5.2876, 10.434735, 0.1, "F.Cu", "A");
        p.raw("(footprint \"L:P\" (layer \"B.Cu\") (at 5 10)" + pth + "0) (size 0.8 1) (drill 0.5) (layers \"*.Cu\") (roundrect_rratio 0.1)))");
        CHECK(run(p) == 0);
    }
    {
        // The nearest point of the pad's edge to the track's end is truncated, not rounded: the
        // step then has a length and leaves the track (seed 104059010).
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).segment(15, 10, 15.474069, 11.423116, 0.2, "F.Cu", "A");
        p.raw("(footprint \"L:P\" (layer \"F.Cu\") (at 14.684719 9.780153 30.7)" + pth +
              "30.7) (size 1 0.7) (drill 0.2) (layers \"*.Cu\") (roundrect_rratio 0) (chamfer_ratio 0.2) (chamfer top_left bottom_right)))");
        CHECK(run(p) == 0);
    }
    {
        // A via that touches the track's side: a step of no length, in the box of the track.
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).segment(24.82, 9.76, 25.18, 10.24, 0.2, "F.Cu", "A").via(25.3403, 9.8704, 0.5, 0.25, "B");
        CHECK(run(p) == -1);
    }
    // Tracks that end on an edge of a rect pad, whatever the pad's angle. KiCad's edges run round
    // the rectangle: the nearest point is exact on the right edge, so the step has no length and
    // the next path is 0.1079 mm; it is 1 nm lower on the left edge, 0 mm.
    for (const int angle : {0, 90, 180, 270})
        for (const int side : {1, -1}) {
            Pcb p(false);
            p.edge_rect(0, 0, 60, 30).segment(30 + side * 0.5, 5.23208, 30 + side * 2, 5.23208, 0.12, "F.Cu", "A");
            p.raw("(footprint \"L:P\" (layer \"F.Cu\") (at 30 5 " + std::to_string(angle) + ") (pad \"1\" smd rect (at 0 0 " +
                  std::to_string(angle) + (angle % 180 ? ") (size 0.8 1)" : ") (size 1 0.8)") + " (layers \"F.Cu\")))");
            CHECK(run(p) == Approx(side > 0 ? 0.1079 : 0).margin(1e-4));
        }
}

TEST_CASE("creepage: two equal shortest paths with different rules", "[creepage][drc]") {
    // Seed 103947560: a track and a pad, and two vias, both 0.0504 mm apart. The rule is for pads
    // only. KiCad measures one path for each pair of nets, and of equal paths it takes the one whose
    // node has the lowest heap address, so its answer for this file varies (parity_fuzz_ignore.json,
    // kicad_varies). HyperDRC must give one answer, whatever the order of the items or the threads.
    auto run = [](bool vias_first, const std::string& pad, int threads) {
        Pcb p(false);
        p.edge_rect(0, 0, 80, 60);
        auto vias = [&] {
            p.raw("(via (at 45 35) (size 0.8) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net \"D_P\") (uuid \"m-via-p\"))");
            p.raw("(via (at 45.7004 35) (size 0.5) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net \"N2\") (uuid \"m-via-n\"))");
        };
        if (vias_first) vias();
        p.raw("(footprint \"L:P\" (layer \"F.Cu\") (at 35 5 90) (pad \"1\" smd rect (at 0 0 90) (size 0.8 1) "
              "(layers \"F.Cu\") (net \"N2\") (uuid \"" + pad + "-pad\")))");
        p.segment(35.6104, 5.23208, 35.6104, 4.76792, 0.12, "F.Cu", "D_P", pad + "-track");
        if (!vias_first) vias();
        Board b = read_board(p.str());
        DrcOptions o;
        o.threads = threads;
        o.propagate_nets = false;
        o.creepage = o.creepage_kicad = true;
        const auto v = creepage(run_drc(b, with_rules(b, "(version 1)\n(rule c6 (layer \"F.Cu\") (condition \"A.Type == 'Pad'\") (constraint creepage (min 0.15mm)))\n"), o));
        if (!v.empty()) CHECK(v[0].actual / MM == Approx(0.0504).margin(1e-6));
        return v.size();
    };
    for (const bool vias_first : {true, false})
        for (const int threads : {1, 4}) {
            CHECK(run(vias_first, "a", threads) == 1);  // the pad's path has the lowest uuid
            CHECK(run(vias_first, "z", threads) == 0);  // the vias' path has it, and no rule
        }
}

TEST_CASE("creepage: KiCad's model of a round rect with no inner width or height", "[creepage][drc]") {
    // Issue #22, seed 103948442; tests/kicad creep_round_rects pins KiCad's answers.
    auto run = [&](double w, double h, double dx, double dy) {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30);
        std::string rr = pad("R", 10, 10, w, h, "A", "\"F.Cu\"", "smd", " (roundrect_rratio 0.5)"), c = pad("C", 10 + dx, 10 + dy, 0.8, 0.8, "B");
        rr.replace(rr.find(" rect "), 6, " roundrect ");
        c.replace(c.find(" rect "), 6, " circle ");
        p.raw(rr).raw(c);
        Board b = read_board(p.str());
        const auto v = creepage(check(b, with_rules(b, "(version 1)\n(rule all (condition \"A.Net != B.Net\") (constraint creepage (min 1mm)))\n"), true));
        return v.empty() ? -1.0 : v[0].actual / MM;
    };
    // Higher than wide: the strokes at both ends have no length and KiCad has none of them.
    CHECK(run(0.8, 1, 0, 0.7236) == -1);
    CHECK(run(0.8, 1, 0, -0.8983) == -1);
    CHECK(run(0.8, 1, 0, 0.3) == -1);
    CHECK(run(0.8, 1, 0.3, 0) == Approx(0.3).margin(1e-4));
    // Wider than high: one is left, at the first corner's end.
    CHECK(run(1, 0.8, 0.8983, 0) == Approx(0.1983).margin(1e-4));
}

TEST_CASE("creepage: KiCad's model measures arc tracks and overlapping copper as KiCad does", "[creepage][drc]") {
    // PLAN section 3 (Lee's decision): --creepage-kicad reproduces KiCad 10.0.8 where its
    // distance is not the surface one (tests/kicad/creep_kicad_arcs pins KiCad's answers).
    auto run = [&](Pcb& p, const std::string& rule, bool kicad) {
        Board b = read_board(p.str());
        std::vector<double> out;
        for (const auto& v : creepage(check(b, with_rules(b, "(version 1)\n" + rule), kicad))) out.push_back(v.actual / MM);
        return out;
    };
    const std::string all = "(rule all (constraint creepage (min 1mm)))\n";
    {
        // A track crossing an arc's circle near its end: KiCad finds no path (parity_fuzz seed 119).
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30);
        p.arc(14.367868, 12.468093, 16.176874, 12.670813, 17.41325, 14.00684, 0.25, "F.Cu", "A");
        p.segment(15.614796, 12.885524, 16.116525, 13.102012, 0.3, "F.Cu", "B");
        CHECK(run(p, all, true).empty());
        const auto physical = run(p, all, false);
        REQUIRE(physical.size() == 1);
        CHECK(physical[0] == Approx(0.1324).margin(1e-4));
    }
    {
        // Two arcs whose rings face each other (seed 174): 0.2244 mm in KiCad's model, the
        // copper 0.149 mm apart.
        Pcb p(false);
        p.edge_rect(0, 0, 70, 40);
        p.arc(56.326071, 16.156619, 55.977563, 16.463079, 55.561056, 16.667767, 0.25, "F.Cu", "A");
        p.arc(53.664774, 13.367487, 53.623601, 16.597953, 56.812317, 16.078626, 0.15, "F.Cu", "B");
        const auto kicad = run(p, all, true);
        REQUIRE(kicad.size() == 1);
        CHECK(kicad[0] == Approx(0.2244).margin(1e-4));
        const auto physical = run(p, all, false);
        REQUIRE(physical.size() == 1);
        CHECK(physical[0] == Approx(0.1491).margin(1e-4));
    }
    {
        // Overlapping round pads: KiCad's circles that overlap have no path, so nothing; the
        // physical model calls them 0 apart. Two crossing tracks: KiCad compares only their
        // ends' projections, and that candidate runs along a centre line, which blocks it.
        std::string a = pad("P1", 10, 10, 1, 1, "A"), b = pad("P2", 10.9, 10, 1, 1, "B");
        for (std::string* s : {&a, &b}) s->replace(s->find("rect"), 4, "circle");
        Pcb q(false);
        q.edge_rect(0, 0, 40, 30).raw(a).raw(b);
        CHECK(run(q, all, true).empty());
        const auto physical = run(q, all, false);
        REQUIRE(physical.size() == 1);
        CHECK(physical[0] == 0);
        Pcb x(false);
        x.edge_rect(0, 0, 40, 30);
        x.segment(20, 10, 22, 10, 0.2, "F.Cu", "A").segment(21, 9, 21, 11, 0.2, "F.Cu", "B");
        CHECK(run(x, all, true).empty());
        CHECK(run(x, all, false) == std::vector<double>{0});
    }
    {
        // A round-rect pad is its edges' strokes in KiCad, not its inner rectangle: a track
        // inside the pad meets no edge of it, so KiCad finds nothing (parity_fuzz seed 367).
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30);
        std::string rr = pad("P1", 10, 10, 4, 4, "A", "\"F.Cu\"", "smd", " (roundrect_rratio 0.25)");
        rr.replace(rr.find(" rect "), 6, " roundrect ");
        p.raw(rr);
        p.segment(9.5, 10, 10.5, 10, 0.2, "F.Cu", "B");
        CHECK(run(p, all, true).empty());
        CHECK(run(p, all, false) == std::vector<double>{0});
    }
    {
        // A custom pad's stroked arc primitive is a SHAPE_ARC in KiCad, measured like an arc
        // track: KiCad finds nothing from it to this track; the copper is 0.5993 mm away
        // (parity_fuzz seed 1744).
        Pcb p(false);
        p.edge_rect(0, 0, 80, 60);
        p.raw("(footprint \"L:P25\" (layer \"F.Cu\") (uuid \"fp-P25\") (at 75 15 45) (property \"Reference\" \"P25\")"
              " (pad \"1\" smd custom (at 0 0 45) (size 0.4 0.4) (layers \"F.Cu\") (options (clearance outline) (anchor circle))"
              " (primitives (gr_poly (pts (xy -0.5 0.4) (xy 0.5 0.4) (arc (start 0.5 -0.3) (mid 0 -0.6) (end -0.5 -0.3)))"
              " (width 0) (fill yes)) (gr_arc (start 0.3 0.3) (mid 0.8 0.7) (end 1.2 0.4) (width 0.15)))"
              " (net \"A\") (uuid \"pad-P25\")))");
        p.segment(75.826508, 16.022826, 76.022826, 15.826508, 0.2, "F.Cu", "B");
        const std::string rule = "(rule c (condition \"A.Net != B.Net\") (constraint creepage (min 0.6mm)))\n";
        CHECK(run(p, rule, true).empty());
        const auto physical = run(p, rule, false);
        REQUIRE(physical.size() == 1);
        CHECK(physical[0] == Approx(0.5993).margin(1e-4));
    }
    {
        // A round-rect pad of ratio 0.5 whose inner rectangle is under 0.1 um across is a
        // circle in KiCad (PAD's effective shape): two that overlap have no path in KiCad's
        // model, like round pads; physically 0 apart.
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30);
        for (auto [ref, x, net] : {std::tuple{"P1", 10.0, "A"}, std::tuple{"P2", 10.9, "B"}}) {
            std::string rr = pad(ref, x, 10, 1, 1.0001, net, "\"F.Cu\"", "smd", " (roundrect_rratio 0.5)");
            rr.replace(rr.find(" rect "), 6, " roundrect ");
            p.raw(rr);
        }
        CHECK(run(p, all, true).empty());
        CHECK(run(p, all, false) == std::vector<double>{0});
    }
}

TEST_CASE("creepage: a drill removes copper only on the layers that it reaches", "[creepage][board]") {
    Pcb pcb(false, 2);
    pcb.raw("(via (at 0 0) (size 1) (drill 0.4) (layers F.Cu B.Cu) (net HV) "
            "(backdrill (size 1) (layers F.Cu In1.Cu)) (tertiary_drill (size 0.99) (layers B.Cu In2.Cu)))");
    for (const std::string layer : {"F.Cu", "In1.Cu", "In2.Cu", "B.Cu"})
        pcb.segment(-1, 1.5, 1, 1.5, 0.2, layer, layer);
    Board b = read_board(pcb.str());
    const Rules rules = with_rules(b, kHv);
    auto& bores = b.vias[0].bores;
    REQUIRE(bores.layers == 15);
    REQUIRE(bores.cut == std::vector<std::int64_t>{1000000, 1000000, 990000, 990000});
    CHECK(creepage(check(b, rules, true)).size() == 2);
    bores.cut[2] = bores.cut[3] = 1000000;
    CHECK(creepage(check(b, rules, true)).empty());
    CHECK(creepage(check(b, rules, false)).empty());
    bores = {};
    CHECK(creepage(check(b, rules, true)).size() == 4);
}

TEST_CASE("creepage: a pad uses the diameter of its outer polygon", "[creepage][board]") {
    for (const std::string shape : {"circle", "rect", "trapezoid", "oval"}) {
        Pcb pcb(false);
        std::string geometry = shape == "oval" ? " (size 1 1.2)" : " (size 1 1)";
        if (shape == "trapezoid") geometry += " (rect_delta 0.1 0)";
        pcb.raw("(footprint F (layer F.Cu) (at 0 0) (pad 1 thru_hole " + shape + geometry +
                " (drill 0.4) (layers *.Cu) (net HV) (backdrill (size 1) (layers F.Cu B.Cu))))");
        pcb.segment(-1, 1.5, 1, 1.5, 0.2, "F.Cu", "LV");
        Board b = read_board(pcb.str());
        const Rules rules = with_rules(b, kHv);
        auto& bores = b.pads[0].bores;
        REQUIRE(bores.layers == 3);
        CHECK(creepage(check(b, rules, true)).size() == 1);
        bores.size = 1200000;
        bores.cut.assign(2, bores.size);
        CHECK(creepage(check(b, rules, true)).empty() == (shape == "circle"));
        bores.size = 1500000;
        bores.cut.assign(2, bores.size);
        CHECK(creepage(check(b, rules, true)).empty());
        CHECK_FALSE(b.incomplete_geometry);
    }
}

namespace {

// KiCad's model with a minimum groove width (in mm); every pair of nets asks `need` mm.
DrcResult grooves(const Board& b, double width, double need, unsigned threads = 1, const std::string& more = "") {
    std::ostringstream rule;
    rule << "(version 1)\n(rule all (constraint creepage (min " << need << "mm)))\n" << more;
    Rules r = with_rules(b, rule.str());
    r.min_groove_width = width * MM;
    DrcOptions o;
    o.threads = threads;
    o.propagate_nets = false;
    o.creepage_kicad = o.creepage_kicad_groove = true;
    return run_drc(b, r, o);
}

std::string cut(double x0, double y0, double x1, double y1, const std::string& extra = "") {
    std::ostringstream o;
    o << "(gr_rect (start " << x0 << " " << y0 << ") (end " << x1 << " " << y1 << ") (layer \"Edge.Cuts\")" << extra << ")";
    return o.str();
}

std::string npth_oval(double x, double y, double w, double h) {
    std::ostringstream o;
    o << "(footprint \"L:S\" (layer \"F.Cu\") (uuid \"fp-s\") (at " << x << " " << y << ") (pad \"\" np_thru_hole oval (at 0 0) (size " << w << " " << h
      << ") (drill oval " << w << " " << h << ") (layers \"*.Cu\" \"*.Mask\") (uuid \"pad-s\")))";
    return o.str();
}

}  // namespace

TEST_CASE("creepage: a groove no wider than the project's minimum is crossed", "[creepage][drc][groove]") {
    // Two tracks 2.4 mm apart, 0.2 wide, with a cutout of 4 mm between them, from 1 mm above their
    // ends. The middle of the line between them, x = 11.2, is on the board: KiCad asks that too.
    auto board = [](double half) {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).raw(cut(11 - half, 10, 11 + half, 14));
        p.segment(10, 11, 10, 13, 0.2, "F.Cu", "A", "t-a").segment(12.4, 11, 12.4, 13, 0.2, "F.Cu", "B", "t-b");
        return read_board(p.str());
    };
    const Board narrow = board(0.015), wide = board(0.02);
    // 30 um: straight across, 2.4 - 0.2.
    DrcResult r = grooves(narrow, 0.1, 3);
    REQUIRE(creepage(r).size() == 1);
    CHECK(creepage(r)[0].actual == Approx(2.2 * MM).margin(2));
    CHECK(narrow.tracks[static_cast<std::size_t>(creepage(r)[0].items[0].index)].uuid == "t-a");
    CHECK(r.creepage_groove_unchecked.empty());
    CHECK(r.creepage_groove_unsettled == 0);
    // 40 um is over what KiCad's 32-bit square of 0.1 mm lets through (37.551 um): round the
    // cutout's end, hypot(0.98, 1) + 0.04 + hypot(1.38, 1) - 0.2. A width of 0: the same way round.
    r = grooves(wide, 0.1, 3);
    REQUIRE(creepage(r).size() == 1);
    CHECK(creepage(r)[0].actual == Approx((std::hypot(0.98, 1) + std::hypot(1.38, 1) - 0.16) * MM).margin(3));
    r = grooves(narrow, 0, 3);
    REQUIRE(creepage(r).size() == 1);
    CHECK(creepage(r)[0].actual == Approx((std::hypot(0.985, 1) + std::hypot(1.385, 1) - 0.17) * MM).margin(3));
    // 50 um: the square is negative in KiCad's Linux program and large in the macOS one. The shorter
    // distance is used, and the pair is counted.
    r = grooves(narrow, 0.05, 3);
    REQUIRE(creepage(r).size() == 1);
    CHECK(creepage(r)[0].actual == Approx(2.2 * MM).margin(2));
    CHECK(r.creepage_groove_unsettled == 1);
    // Any number of threads gives the same result.
    for (unsigned threads : {2u, 8u}) {
        const DrcResult m = grooves(narrow, 0.1, 3, threads);
        REQUIRE(creepage(m).size() == 1);
        CHECK(creepage(m)[0].actual == creepage(grooves(narrow, 0.1, 3))[0].actual);
    }
}

TEST_CASE("creepage: between two boards of a panel a narrow gap is a groove", "[creepage][drc][groove]") {
    // 30 um between the boards. The middle of the line, x = 20.55, is on the second board.
    Pcb p(false);
    p.edge_rect(0, 0, 20, 20).edge_rect(20.03, 0, 40, 20);
    p.segment(19.6, 8, 19.6, 12, 0.2, "F.Cu", "A").segment(21.5, 8, 21.5, 12, 0.2, "F.Cu", "B");
    const Board b = read_board(p.str());
    const auto c = creepage(grooves(b, 0.1, 3));
    REQUIRE(c.size() == 1);
    CHECK(c[0].actual == Approx(1.7 * MM).margin(2));
    CHECK(creepage(grooves(b, 0, 3)).empty());
}

TEST_CASE("creepage: where the groove width can't be used, the result says so", "[creepage][drc][groove]") {
    auto tracks = [](Pcb& p) { p.segment(10, 11, 10, 13, 0.2, "F.Cu", "A").segment(12, 11, 12, 13, 0.2, "F.Cu", "B"); };
    Pcb open(false);
    open.raw("(gr_line (start 0 0) (end 40 0) (layer \"Edge.Cuts\"))");
    tracks(open);
    DrcResult r = grooves(read_board(open.str()), 0.1, 3);
    CHECK_THAT(r.creepage_groove_unchecked, ContainsSubstring("outline is not closed"));
    CHECK(creepage(r).size() == 1);  // still measured, without the width
    CHECK(grooves(read_board(open.str()), 0, 3).creepage_groove_unchecked.empty());
    Pcb round(false);
    round.edge_rect(0, 0, 40, 30).raw(cut(20, 20, 25, 25, " (radius 1)"));
    tracks(round);
    const Board rb = read_board(round.str());
    r = grooves(rb, 0.1, 3);
    CHECK_THAT(r.creepage_groove_unchecked, ContainsSubstring("round corners"));
    CHECK(grooves(rb, 0, 3).creepage_groove_unchecked.empty());
}

TEST_CASE("creepage: KiCad's model counts an unplated pad with no copper left as copper", "[creepage][drc][groove]") {
    // A slot of 20 um, and its pad of the same size: KiCad has a net-less conductor there. The track
    // is 0.78 away, less half its width and the slot's: 0.67. (Seed 1418 of the generator.)
    // KiCad first compares the boxes of the two nets, and the box of "no net" does not have this pad:
    // two far tracks with no net make it large enough.
    auto distances = [](double need) {
        Pcb p(false);
        p.edge_rect(0, 0, 60, 60).raw(npth_oval(25, 35, 0.02, 0.62));
        p.segment(5, 5, 6, 5, 0.2, "F.Cu", "").segment(55, 55, 56, 55, 0.2, "F.Cu", "");
        p.segment(25.78, 34.7, 25.78, 35.7, 0.2, "F.Cu", "A").segment(23.525, 34.5, 23.525, 35.5, 0.15, "F.Cu", "B");
        std::vector<double> out;
        for (const auto& v : creepage(grooves(read_board(p.str()), 0.5, need))) out.push_back(std::round(v.actual / 1000) / 1000);
        std::sort(out.begin(), out.end());
        return out;
    };
    CHECK(distances(1.5) == std::vector<double>{0.67, 1.39});
    CHECK(distances(1.0) == std::vector<double>{0.67});
}

TEST_CASE("creepage: every padstack shape decides whether an unplated pad extends the net box", "[creepage][drc][groove]") {
    // Seed 5053. The back rectangle flashes even when the front circle excludes the
    // whole pad from connectivity. Only a box reaching the track admits the slot path.
    for (const std::string size : {"1.399999", "1.4", "1.400001"}) {
        CAPTURE(size);
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).segment(3, 26, 4, 26, 0.2, "B.Cu", "");
        p.raw("(footprint \"L:P\" (layer \"F.Cu\") (at 30 5) (pad \"\" np_thru_hole rect (at 0 0)"
              " (size 0.15 0.08) (drill oval 1.4 0.75) (layers \"B.Cu\" \"B.Mask\")"
              " (padstack (mode front_inner_back) (layer \"F.Cu\" (shape circle) (size " + size + " " + size + ")))))");
        p.raw(npth_oval(6, 5, 0.02, 3.02)).segment(7.31, 4.25, 7.31, 5.25, 0.3, "F.Cu", "A");
        const Board b = read_board(p.str());
        const auto r = with_rules(b, "(version 1)\n(rule gap (constraint creepage (min 1.5mm)))\n");
        const std::size_t expected = size == "1.400001" ? 1 : 0;
        CHECK(creepage(check(b, r, true)).size() == expected);
        CHECK(creepage(grooves(b, 0.2, 1.5)).size() == expected);
    }
}

TEST_CASE("creepage: a round drill on an unflashed layer is a zero-length segment", "[creepage][drc][groove]") {
    Pcb p(false, 2);
    p.edge_rect(0, 0, 40, 30).segment(19, 15.21, 21, 15.21, 0.2, "In1.Cu", "HV");
    p.raw(R"((footprint "L:P1" (layer "F.Cu") (at 20 15) (pad "1" thru_hole circle (at 0 0)
              (size 0.5 0.5) (drill 0.4) (layers "*.Cu" "*.Mask") (remove_unused_layers yes) (keep_end_layers yes))))");
    const Board b = read_board(p.str());
    for (const auto& paths : {creepage(check(b, with_rules(b, kHv), true)), creepage(grooves(b, 0.5, 1))}) {
        REQUIRE(paths.size() == 1);
        CHECK(paths.front().actual == 0);
    }
}

TEST_CASE("creepage: disabled or drilled-out copper extends the net box without adding a path", "[creepage][drc][groove]") {
    Pcb p(false);
    p.edge_rect(0, 0, 40, 30).segment(20.8, 14, 20.8, 16, 0.2, "B.Cu", "HV");
    p.raw(R"((footprint "L:H1" (layer "F.Cu") (at 20 15) (pad "" np_thru_hole circle (at 0 0)
              (size 0.5 0.5) (drill 0.5) (layers "*.Cu" "*.Mask"))))");
    // The hole alone does not extend the box of net zero. Both distant items must count.
    const std::string rule = "(version 1)\n(rule all (constraint creepage (min 1mm)))\n";
    auto paths = [&] {
        const Board b = read_board(p.str());
        const auto standard = creepage(check(b, with_rules(b, rule), true));
        const auto groove = creepage(grooves(b, 0.5, 1));
        REQUIRE(groove.size() == standard.size());
        if (!groove.empty()) CHECK(groove.front().actual == Approx(standard.front().actual).margin(1));
        return standard;
    };
    CHECK(paths().empty());
    SECTION("board graphic and pad on a disabled layer") {
        p.raw(R"((gr_circle (center 5 5) (end 6 5) (stroke (width 0.2)) (fill yes) (layer "In6.Cu")))");
        CHECK(paths().empty());
        p.raw(pad("P1", 35, 25, 1, 1, "", "\"In6.Cu\""));
    }
    SECTION("track and via on disabled layers") {
        p.segment(5, 5, 6, 5, 0.2, "In6.Cu", "");
        CHECK(paths().empty());
        p.via(35, 25, 0.6, 0.3, "", "In6.Cu", "In8.Cu", "buried");
    }
    SECTION("a pad with all copper removed by a backdrill") {
        p.segment(5, 5, 6, 5, 0.2, "B.Cu", "");
        CHECK(paths().empty());
        p.raw(R"((footprint "L:B1" (layer "F.Cu") (at 35 25) (pad "" np_thru_hole circle (at 0 0)
                  (size 0.6 0.6) (drill 0.3) (backdrill (size 0.7) (layers "B.Cu" "F.Cu")) (layers "*.Cu" "*.Mask"))))");
    }
    SECTION("a via with all copper removed by two bores") {
        p.segment(5, 5, 6, 5, 0.2, "B.Cu", "");
        CHECK(paths().empty());
        p.raw("(via (at 35 25) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (net \"\") "
              "(backdrill (size 0.6) (layers B.Cu B.Cu)) (tertiary_drill (size 0.6) (layers F.Cu F.Cu)))");
        // A path to the via would be shorter than the path to the unplated hole.
        p.segment(35.5, 24, 35.5, 26, 0.2, "B.Cu", "HV");
    }
    const auto found = paths();
    REQUIRE(found.size() == 1);
    CHECK(found[0].actual == Approx(0.45 * MM).margin(1));
    const Board b = read_board(p.str());
    CHECK(creepage(check(b, with_rules(b, kHv), false)).empty());
}

TEST_CASE("creepage: a custom rule for the board edge sees the pad of an unplated slot", "[drc][groove]") {
    // The slot is an edge, and the item is a pad (KiCad's A.Type).
    Pcb p(false);
    p.edge_rect(0, 0, 60, 60).raw(npth_oval(25, 35, 0.6, 2));
    p.segment(25.7, 34, 25.7, 36, 0.2, "F.Cu", "A");  // 0.3 from the slot
    const Board b = read_board(p.str());
    auto edge = [&](const char* type) {
        const std::string rule = std::string("(version 1)\n(rule e (condition \"A.Type == '") + type + "'\") (constraint edge_clearance (min 0.5mm)))\n";
        std::size_t n = 0;
        for (const auto& v : check(b, with_rules(b, rule), true).violations) n += v.type == "copper_edge_clearance";
        return n;
    };
    CHECK(edge("Pad") == 1);
    CHECK(edge("Graphic") == 0);
}

TEST_CASE("physical grooves: use the full drill width at an odd nanometre limit", "[creepage][groove][drc]") {
    // Both probe ends lie on the diameter through the round end of the slot.
    // The two tangents have length t. Each arc spans atan(r / t).
    constexpr double radius = 500000.5, d = 2 * MM;
    const double t = std::sqrt(d * d - radius * radius);
    const double around = 2 * (t + radius * std::atan(radius / t) - 0.1 * MM);
    for (const auto& hole : {
             R"((footprint "L:H" (layer "F.Cu") (at 10 10) (pad "" np_thru_hole circle (at 0 0)
                    (size 1.000001 1.000001) (drill 1.000001) (layers "*.Cu" "*.Mask"))))",
             R"((footprint "L:H" (layer "F.Cu") (at 10 8) (pad "" np_thru_hole oval (at 0 0 -90)
                    (size 5.000001 1.000001) (drill oval 5.000001 1.000001) (layers "*.Cu" "*.Mask"))))"}) {
        Pcb p(false);
        p.edge_rect(0, 0, 30, 30).raw(hole);
        p.segment(7, 10, 8, 10, 0.2, "F.Cu", "A").segment(12, 10, 13, 10, 0.2, "F.Cu", "B");
        const Board b = read_board(p.str());
        Rules r = with_rules(b, "(version 1) (rule all (constraint creepage (min 5mm)))");
        for (double limit : {MM, MM + 1, MM + 2}) {
            CAPTURE(hole, limit);
            r.min_groove_width = limit;
            const DrcResult result = check(b, r, false);
            CHECK(result.creepage_groove_unchecked.empty());
            const auto paths = creepage(result);
            REQUIRE(paths.size() == 1);
            CHECK(std::abs(paths[0].actual - (limit > 2 * radius ? 3.8 * MM : around)) < 1);
        }
    }
}

TEST_CASE("physical grooves: measure an Edge.Cuts slot before making chords", "[creepage][groove][drc]") {
    Pcb p(false);
    p.edge_rect(0, 0, 40, 30);
    p.raw(R"((gr_line (start 10 8) (end 10 16) (layer "Edge.Cuts"))
             (gr_arc (start 10 16) (mid 10.5 16.5) (end 11 16) (layer "Edge.Cuts"))
             (gr_line (start 11 16) (end 11 8) (layer "Edge.Cuts"))
             (gr_arc (start 11 8) (mid 10.5 7.5) (end 10 8) (layer "Edge.Cuts")))");
    p.segment(8, 11, 8, 13, 0.2, "F.Cu", "A").segment(13, 11, 13, 13, 0.2, "F.Cu", "B");
    const Board b = read_board(p.str());
    Rules r = with_rules(b, "(version 1)\n(rule all (constraint creepage (min 5mm)))");
    r.min_groove_width = MM;
    auto result = run_drc(b, r);
    CHECK(result.creepage_groove_unchecked.empty());
    CHECK(creepage(result).empty());
    r.min_groove_width += 1;
    result = run_drc(b, r);
    CHECK(result.creepage_groove_unchecked.empty());
    REQUIRE(creepage(result).size() == 1);
    CHECK(std::abs(creepage(result)[0].actual - 4.8 * MM) < 1);

    p.raw(R"((gr_arc (start 20 20) (mid 21 19) (end 22 20) (layer "Edge.Cuts"))
             (gr_line (start 22 20) (end 20 20) (layer "Edge.Cuts")))");
    CHECK_THAT(run_drc(read_board(p.str()), r).creepage_groove_unchecked, ContainsSubstring("curved"));

    // Unequal semicircle radii in an Edge.Cuts slot fail closed as curved.
    Pcb q(false);
    q.edge_rect(0, 0, 40, 30);
    q.raw(R"((gr_line (start 10 8) (end 10 16) (layer "Edge.Cuts"))
             (gr_arc (start 10 16) (mid 10.5 16.5) (end 11 16) (layer "Edge.Cuts"))
             (gr_line (start 11 16) (end 11.2 8) (layer "Edge.Cuts"))
             (gr_arc (start 11.2 8) (mid 10.6 7.4) (end 10 8) (layer "Edge.Cuts")))");
    q.segment(8, 11, 8, 13, 0.2, "F.Cu", "A").segment(13, 11, 13, 13, 0.2, "F.Cu", "B");
    const Board qb = read_board(q.str());
    Rules qr = with_rules(qb, "(version 1)\n(rule all (constraint creepage (min 5mm)))");
    qr.min_groove_width = MM;
    CHECK_THAT(run_drc(qb, qr).creepage_groove_unchecked, ContainsSubstring("curved"));
}

TEST_CASE("physical grooves: keep a 1 nm offset at the middle of a large slot end", "[creepage][groove][drc]") {
    // The dot product is dx². At a radius of 100 mm the rounded products
    // can cancel. Rotate the slot to test the error in either product.
    for (const std::string offset : {"0", "0.000001", "-0.000001", "0.000002"}) {
        for (bool vertical : {false, true}) {
            CAPTURE(offset, vertical);
            Pcb p(false);
            p.edge_rect(-200, -200, 200, 200);
            if (vertical) {
                p.raw(R"((gr_arc (start 0 -100) (mid -100 )" + offset + R"() (end 0 100) (layer "Edge.Cuts"))
                         (gr_line (start 0 100) (end 4 100) (layer "Edge.Cuts"))
                         (gr_arc (start 4 100) (mid 104 0) (end 4 -100) (layer "Edge.Cuts"))
                         (gr_line (start 4 -100) (end 0 -100) (layer "Edge.Cuts")))");
            } else {
                p.raw(R"((gr_arc (start -100 0) (mid )" + offset + R"( -100) (end 100 0) (layer "Edge.Cuts"))
                         (gr_line (start 100 0) (end 100 4) (layer "Edge.Cuts"))
                         (gr_arc (start 100 4) (mid 0 104) (end -100 4) (layer "Edge.Cuts"))
                         (gr_line (start -100 4) (end -100 0) (layer "Edge.Cuts")))");
            }
            p.segment(17, 160, 18, 160, 0.2, "F.Cu", "A").segment(22, 160, 23, 160, 0.2, "F.Cu", "B");
            const Board b = read_board(p.str());
            Rules r = with_rules(b, "(version 1) (rule gap (constraint creepage (min 8mm)))");
            r.min_groove_width = MM;
            const auto result = check(b, r, false);
            CHECK(result.creepage_groove_unchecked.empty() == (offset == "0"));
            const auto paths = creepage(result);
            REQUIRE(paths.size() == 1);
            CHECK(std::abs(paths[0].actual - 3.8 * MM) < 1);
        }
    }
}

TEST_CASE("physical grooves: check Bezier controls before flattening a slot wall", "[creepage][groove][drc]") {
    // The slot is 1 mm wide at both ends. A 1 nm offset of one control
    // narrows it between the ends, but the project tolerance hides the bow.
    for (const auto& [controls, straight] : {
             std::pair{"(xy 10 10) (xy 10 14)", true},
             std::pair{"(xy 10.000001 10) (xy 10 14)", false},
             std::pair{"(xy 10 10) (xy 10.000001 14)", false},
             std::pair{"(xy 10 7) (xy 10 14)", false}}) {
        CAPTURE(controls);
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30);
        p.raw(std::string("(gr_curve (pts (xy 10 8) ") + controls + R"( (xy 10 16)) (layer "Edge.Cuts"))
              (gr_line (start 10 16) (end 11 16) (layer "Edge.Cuts"))
              (gr_line (start 11 16) (end 11 8) (layer "Edge.Cuts"))
              (gr_line (start 11 8) (end 10 8) (layer "Edge.Cuts")))");
        p.segment(7, 12, 8.5, 12, 0.2, "F.Cu", "A").segment(12.5, 12, 14, 12, 0.2, "F.Cu", "B");
        const Board b = read_board(p.str());
        Rules r = with_rules(b, "(version 1) (rule gap (constraint creepage (min 4mm)))");
        CHECK(check(b, r, false).creepage_groove_unchecked.empty());
        r.min_groove_width = MM;
        CHECK(check(b, r, true).creepage_groove_unchecked.empty());
        const auto result = check(b, r, false);
        if (straight) {
            CHECK(result.creepage_groove_unchecked.empty());
            CHECK(creepage(result).empty());
        } else {
            CHECK_THAT(result.creepage_groove_unchecked, ContainsSubstring("Bezier"));
        }
        r.min_groove_width += 1;
        const auto wider = check(b, r, false);
        CHECK(wider.creepage_groove_unchecked.empty() == straight);
        REQUIRE(creepage(wider).size() == 1);
        CHECK(std::abs(creepage(wider)[0].actual - 3.8 * MM) < 1);
    }
}

TEST_CASE("creepage: overlapping cutouts, malformed outlines, and rounded edges", "[creepage][drc][overlap]") {
    auto run_res = [&](Pcb& p, const std::string& rule, bool kicad) {
        Board b = read_board(p.str());
        return check(b, with_rules(b, "(version 1)\n" + rule), kicad);
    };
    const std::string r60 = "(rule cr (constraint creepage (min 60mm)))\n";

    // 1. Overlapping rectangular cutouts (second cutout starts inside the first):
    //    both KiCad and physical models measure 35.3945 mm (complete, no unchecked outlines).
    {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 40);
        p.edge_rect(12, 10, 22, 25);
        p.edge_rect(18, 15, 28, 30);
        p.segment(5, 18, 5, 22, 0.5, "F.Cu", "A").segment(35, 18, 35, 22, 0.5, "F.Cu", "B");
        const DrcResult rk = run_res(p, r60, true), rp = run_res(p, r60, false);
        CHECK(rk.creepage_outlines_unchecked == 0);
        CHECK(rp.creepage_outlines_unchecked == 0);
        REQUIRE(creepage(rk).size() == 1);
        REQUIRE(creepage(rp).size() == 1);
        CHECK(creepage(rk)[0].actual / MM == Approx(35.3945).margin(1e-3));
        CHECK(creepage(rp)[0].actual / MM == Approx(35.3945).margin(1e-3));
    }

    // 2. Two-sided wall crossing over overlapping rectangular cutouts: merged polygon union
    //    gives the exact physical distance without walking across the overlapping void.
    {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 40);
        p.edge_rect(12, 10, 22, 25);
        p.edge_rect(18, 15, 28, 30);
        p.segment(10, 16, 10, 18, 0.5, "F.Cu", "A").segment(30, 22, 30, 24, 0.5, "B.Cu", "B");
        const DrcResult rp = run_res(p, r60, false);
        CHECK(rp.creepage_outlines_unchecked == 0);
        REQUIRE(creepage(rp).size() == 1);
        // Must go around the merged union, not straight through cutout 2 (~24.97 mm).
        CHECK(creepage(rp)[0].actual / MM > 30.0);
    }

    // 3. Round cutout overlapped by a rectangular cutout: neither model cuts across the rect
    //    along the circle's arc (exact 31.0 mm).
    {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 40);
        p.raw("(gr_circle (center 20 20) (end 26 20) (stroke (width 0.1)) (fill none) (layer \"Edge.Cuts\"))");
        p.edge_rect(19, 8, 21, 32);
        std::string pa = pad("P1", 10, 20, 1, 1, "A"), pb = pad("P2", 30, 20, 1, 1, "B");
        for (std::string* s : {&pa, &pb}) s->replace(s->find("rect"), 4, "circle");
        p.raw(pa).raw(pb);
        const DrcResult rk = run_res(p, r60, true), rp = run_res(p, r60, false);
        REQUIRE(creepage(rk).size() == 1);
        REQUIRE(creepage(rp).size() == 1);
        CHECK(creepage(rk)[0].actual / MM == Approx(31.0).margin(1e-3));
        CHECK(creepage(rp)[0].actual / MM == Approx(31.0).margin(1e-3));
    }

    // 4. Cutout intersecting the outer board outline (notch): fails closed
    //    (creepage_outlines_unchecked > 0) and does not cut straight through the notch void.
    {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 40);
        p.edge_rect(15, -5, 25, 25);
        p.segment(8, 10, 8, 12, 0.5, "F.Cu", "A").segment(32, 10, 32, 12, 0.5, "F.Cu", "B");
        const DrcResult rp = run_res(p, r60, false);
        CHECK(rp.creepage_outlines_unchecked > 0);
        REQUIRE(creepage(rp).size() == 1);
        CHECK(creepage(rp)[0].actual / MM > 35.0);  // straight across notch would be 23.5 mm
    }

    // 5. Cutout tangent to the outer board outline: also flagged as malformed outline.
    {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 40);
        p.edge_rect(15, 0, 25, 25);
        p.segment(8, 10, 8, 12, 0.5, "F.Cu", "A").segment(32, 10, 32, 12, 0.5, "F.Cu", "B");
        const DrcResult rp = run_res(p, r60, false);
        CHECK(rp.creepage_outlines_unchecked > 0);
        REQUIRE(creepage(rp).size() == 1);
        CHECK(creepage(rp)[0].actual / MM > 33.0);
    }

    // 6. Rounded-corner outer board + rounded-end cutout slot on a two-sided board:
    //    exact physical creepage with BoundaryRun arcs, complete and fast.
    {
        Pcb p(false);
        const double r = 5.0, w = 60.0, h = 60.0, s2 = r * (1.0 - std::sqrt(0.5));
        p.raw("(gr_line (start 5 0) (end 55 0) (stroke (width 0.1)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_arc (start 55 0) (mid " + std::to_string(w - s2) + " " + std::to_string(s2) +
              ") (end 60 5) (stroke (width 0.1)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 60 5) (end 60 55) (stroke (width 0.1)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_arc (start 60 55) (mid " + std::to_string(w - s2) + " " + std::to_string(h - s2) +
              ") (end 55 60) (stroke (width 0.1)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 55 60) (end 5 60) (stroke (width 0.1)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_arc (start 5 60) (mid " + std::to_string(s2) + " " + std::to_string(h - s2) +
              ") (end 0 55) (stroke (width 0.1)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 0 55) (end 0 5) (stroke (width 0.1)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_arc (start 0 5) (mid " + std::to_string(s2) + " " + std::to_string(s2) +
              ") (end 5 0) (stroke (width 0.1)) (layer \"Edge.Cuts\"))");
        // Rounded-end cutout slot inside the board: straights + semicircles of radius 4 mm.
        p.raw("(gr_line (start 25 26) (end 35 26) (stroke (width 0.1)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_arc (start 35 26) (mid 39 30) (end 35 34) (stroke (width 0.1)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 35 34) (end 25 34) (stroke (width 0.1)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_arc (start 25 34) (mid 21 30) (end 25 26) (stroke (width 0.1)) (layer \"Edge.Cuts\"))");
        p.segment(41, 30, 44, 30, 0.5, "F.Cu", "A").segment(41, 30, 44, 30, 0.5, "B.Cu", "B");
        const DrcResult rp = run_res(p, "(rule cr (constraint creepage (min 10mm)))\n", false);
        CHECK(rp.creepage_outlines_unchecked == 0);
        REQUIRE(creepage(rp).size() == 1);
        // Through the rounded slot end at (39, 30): (41 - 0.25 - 39) * 2 + 1.6 = 5.1 mm.
        CHECK(creepage(rp)[0].actual / MM == Approx(5.1).margin(1e-3));
    }
}

TEST_CASE("creepage: overlapping cutouts and malformed outlines with groove widths", "[creepage][drc][overlap][groove]") {
    // 1. Cutout crossing outer outline fails closed in physical groove width AND --creepage-kicad-groove.
    {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 40);
        p.edge_rect(18, -2, 22, 20);  // crosses top outer edge
        p.segment(10, 10, 10, 15, 0.4, "F.Cu", "A").segment(30, 10, 30, 15, 0.4, "F.Cu", "B");
        Board b = read_board(p.str());
        Rules r;
        r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)\n(rule cr (constraint creepage (min 30mm)))\n", {{"F.Cu"}, {"B.Cu"}}));
        r.min_groove_width = 0.2 * MM;

        DrcOptions phys;
        phys.threads = 1;
        phys.creepage_kicad = false;
        const DrcResult rp = run_drc(b, r, phys);
        CHECK(rp.creepage_outlines_unchecked > 0);

        DrcOptions kg;
        kg.threads = 1;
        kg.creepage_kicad = true;
        kg.creepage_kicad_groove = true;
        const DrcResult rg = run_drc(b, r, kg);
        CHECK(rg.creepage_outlines_unchecked > 0);
    }

    // 2. Overlapping rectangular cutouts in physical creepage with min_groove_width > 0:
    //    merged union is evaluated cleanly.
    {
        Pcb p(false);
        p.edge_rect(0, 0, 60, 60);
        p.edge_rect(15, 20, 21, 35);
        p.edge_rect(18, 25, 24, 40);
        p.segment(12, 26, 12, 34, 0.4, "F.Cu", "A").segment(27, 26, 27, 34, 0.4, "F.Cu", "B");
        Board b = read_board(p.str());
        Rules r;
        r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)\n(rule cr (constraint creepage (min 40mm)))\n", {{"F.Cu"}, {"B.Cu"}}));
        r.min_groove_width = 0.2 * MM;

        DrcOptions opt;
        opt.threads = 1;
        opt.creepage_kicad = false;
        const DrcResult res = run_drc(b, r, opt);
        CHECK(res.creepage_outlines_unchecked == 0);
        REQUIRE(creepage(res).size() == 1);
    }
}

TEST_CASE("creepage: intersecting slots enclose an island of board material", "[creepage][drc][overlap]") {
    Pcb p(false);
    p.edge_rect(0, 0, 40, 40);
    p.edge_rect(8, 8, 32, 12);
    p.edge_rect(8, 28, 32, 32);
    p.edge_rect(9, 9, 11, 31);
    p.edge_rect(29, 9, 31, 31);
    p.segment(16, 18, 16, 22, 0.5, "F.Cu", "A").segment(24, 18, 24, 22, 0.5, "F.Cu", "B");
    const Board b = read_board(p.str());
    const Rules r = with_rules(b, "(version 1) (rule cr (constraint creepage (min 10mm)))");
    for (bool kicad : {false, true}) {
        const auto result = check(b, r, kicad);
        CHECK(result.creepage_outlines_unchecked == 0);
        const auto findings = creepage(result);
        REQUIRE(findings.size() == 1);
        CHECK(findings[0].actual == Approx(7.5 * MM).margin(1));
    }
}

TEST_CASE("creepage: an island has its own walls and cutouts", "[creepage][drc][overlap]") {
    Pcb p(false);
    p.edge_rect(0, 0, 40, 40);
    p.edge_rect(8, 8, 32, 12).edge_rect(8, 28, 32, 32);
    p.edge_rect(9, 9, 11, 31).edge_rect(29, 9, 31, 31);
    p.segment(13, 18, 13, 22, 0.5, "F.Cu", "A");
    auto run = [&] {
        const Board b = read_board(p.str());
        const auto r = check(b, with_rules(b, "(version 1) (rule cr (constraint creepage (min 40mm)))"), false);
        CHECK(r.creepage_outlines_unchecked == 0);
        return creepage(r);
    };
    SECTION("the inside wall is 1.75 mm from each face's copper") {
        p.segment(13, 18, 13, 22, 0.5, "B.Cu", "B");
        const auto paths = run();
        REQUIRE(paths.size() == 1);
        CHECK(std::abs(paths.front().actual - 5.1 * MM) < 1);
    }
    SECTION("no route from the island to the surrounding board") {
        p.segment(7, 18, 7, 22, 0.5, "F.Cu", "B");
        CHECK(run().empty());
    }
    SECTION("a cutout inside the island still blocks the path") {
        p.edge_rect(19, 16, 21, 24);
        p.segment(27, 18, 27, 22, 0.5, "F.Cu", "B");
        const auto paths = run();
        REQUIRE(paths.size() == 1);
        CHECK(std::abs(paths.front().actual - (2 * std::hypot(6., 2.) + 1.5) * MM) < 1);
    }
}

TEST_CASE("creepage: exact curved outline contact catches tangent and sub-100nm crossings", "[creepage][drc][overlap]") {
    auto run_board = [](const Pcb& p, bool kicad) {
        const Board b = read_board(p.str());
        return check(b, with_rules(b, "(version 1)\n(rule cr (constraint creepage (min 1mm)))\n"), kicad);
    };
    auto round_outer = [](Pcb& p) {
        p.raw("(gr_arc (start 5 10) (mid 15 0) (end 25 10) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_arc (start 25 10) (mid 15 20) (end 5 10) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw(pad("P1", 10, 10, 1, 1, "A")).raw(pad("P2", 12, 8, 1, 1, "B"));
    };

    // 1. Circle cutout inside two-arc outer outline: tangent (0 nm), 40 nm crossing,
    //    and separated controls (50 nm inside and 200 um inside).
    for (const auto& [cx, cy, malformed] : std::vector<std::tuple<std::string, std::string, bool>>{
             {"18.000000", "14.000000", true},   // arc0: internally tangent (gap = 0 nm)
             {"18.119965", "13.907201", true},   // crossA2: crosses outer arc by 40.1 nm
             {"17.999970", "13.999960", false},  // 50 nm inside: exact arc containment keeps it valid
             {"17.800000", "13.800000", false},  // ~285 um inside: well separated control
         }) {
        CAPTURE(cx, cy, malformed);
        Pcb p(false);
        round_outer(p);
        const double ex = std::stod(cx) + 5.0;
        p.raw("(gr_circle (center " + cx + " " + cy + ") (end " + std::to_string(ex) + " " + cy +
              ") (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        for (bool kicad : {false, true}) {
            const DrcResult res = run_board(p, kicad);
            CHECK((res.creepage_outlines_unchecked > 0) == malformed);
        }
    }

    // 2. Arc-arc contact: cutout built from two semicircles (r = 5 mm) inside the two-arc outer outline.
    for (const auto& [cx, cy, malformed] : std::vector<std::tuple<double, double, bool>>{
             {18.0, 14.0, true},          // tangent at (21, 18)
             {18.000012, 14.000016, true}, // 20 nm crossing
             {17.5, 13.5, false},         // well separated
         }) {
        CAPTURE(cx, cy, malformed);
        Pcb p(false);
        round_outer(p);
        auto fmt = [](double v) {
            char buf[64];
            std::snprintf(buf, sizeof buf, "%.6f", v);
            return std::string(buf);
        };
        p.raw("(gr_arc (start " + fmt(cx - 5) + " " + fmt(cy) + ") (mid " + fmt(cx) + " " + fmt(cy - 5) + ") (end " +
              fmt(cx + 5) + " " + fmt(cy) + ") (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_arc (start " + fmt(cx + 5) + " " + fmt(cy) + ") (mid " + fmt(cx) + " " + fmt(cy + 5) + ") (end " +
              fmt(cx - 5) + " " + fmt(cy) + ") (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        CHECK((run_board(p, false).creepage_outlines_unchecked > 0) == malformed);
    }

    // 3. Arc-segment contact: rectangular cutout touching/crossing the curved outer arc,
    //    and curved cutout touching a straight outer edge.
    for (const auto& [y_top, malformed] : std::vector<std::pair<double, bool>>{
             {0.0, true},         // tangent to top of outer arc at (15, 0)
             {-0.000030, true},   // crosses outer arc by 30 nm
             {0.2, false},        // separated by 200 um
         }) {
        CAPTURE(y_top, malformed);
        Pcb p(false);
        round_outer(p);
        p.edge_rect(14.5, y_top, 15.5, 4.0);
        CHECK((run_board(p, false).creepage_outlines_unchecked > 0) == malformed);
    }
    {
        // Straight outer rectangle with curved two-arc cutout tangent to top edge vs separated.
        for (const auto& [cy, malformed] : std::vector<std::pair<double, bool>>{{5.0, true}, {5.2, false}}) {
            Pcb p(false);
            p.edge_rect(0, 0, 30, 30);
            p.raw("(gr_arc (start 10 " + std::to_string(cy) + ") (mid 15 " + std::to_string(cy - 5) + ") (end 20 " +
                  std::to_string(cy) + ") (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
            p.raw("(gr_arc (start 20 " + std::to_string(cy) + ") (mid 15 " + std::to_string(cy + 5) + ") (end 10 " +
                  std::to_string(cy) + ") (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
            p.raw(pad("P1", 5, 15, 1, 1, "A")).raw(pad("P2", 25, 15, 1, 1, "B"));
            CHECK((run_board(p, false).creepage_outlines_unchecked > 0) == malformed);
        }
    }

    // 4. Bezier outline contact: cubic top edge dips to exact (10, 3) at t = 0.5.
    //    Tangent (y = 3.0) and 30 nm crossing (y = 2.99997) fail closed; separated (y = 3.1) stays valid.
    for (const auto& [y_top, malformed] : std::vector<std::pair<double, bool>>{
             {3.0, true},
             {2.99997, true},
             {3.1, false},
         }) {
        CAPTURE(y_top, malformed);
        Pcb p(false);
        p.raw("(gr_curve (pts (xy 0 0) (xy 0 4) (xy 20 4) (xy 20 0)) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 20 0) (end 20 20) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 20 20) (end 0 20) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 0 20) (end 0 0) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.edge_rect(9.0, y_top, 11.0, 8.0);
        p.raw(pad("P1", 4, 15, 1, 1, "A")).raw(pad("P2", 16, 15, 1, 1, "B"));
        CHECK((run_board(p, false).creepage_outlines_unchecked > 0) == malformed);
    }

    // 5. Double-Bezier outlines (separated like doublecurve, overlapping-box separated,
    //    tangent, and 30 nm crossing) plus Bezier-vs-circle contact.
    {
        // Separated large double-Bezier (80 mm outer + 45 mm inner, 12 mm apart).
        Pcb p(false);
        p.raw("(gr_curve (pts (xy 0 0) (xy 0 6) (xy 80 6) (xy 80 0)) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 80 0) (end 80 80) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 80 80) (end 0 80) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 0 80) (end 0 0) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_curve (pts (xy 23 18) (xy 23 23) (xy 68 23) (xy 68 18)) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 68 18) (end 68 45) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 68 45) (end 23 45) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 23 45) (end 23 18) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw(pad("P1", 10, 10, 1, 1, "A")).raw(pad("P2", 12, 8, 1, 1, "B"));
        CHECK(run_board(p, false).creepage_outlines_unchecked == 0);
        CHECK(run_board(p, true).creepage_outlines_unchecked == 0);
    }
    // Two Beziers with overlapping convex-hull boxes: outer dips to (10, 3), inner bows up to (10, y_peak).
    for (const auto& [y_base, malformed] : std::vector<std::pair<double, bool>>{
             {6.0, true},       // inner peak at (10, 3.0): tangent
             {5.99997, true},   // inner peak at (10, 2.99997): 30 nm crossing
             {6.1, false},      // inner peak at (10, 3.1): overlapping boxes (y=2..6 vs y=0..4), 100 um separated
         }) {
        CAPTURE(y_base, malformed);
        Pcb p(false);
        p.raw("(gr_curve (pts (xy 0 0) (xy 0 4) (xy 20 4) (xy 20 0)) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 20 0) (end 20 20) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 20 20) (end 0 20) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 0 20) (end 0 0) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        const double ctrl = y_base - 4.0;
        p.raw("(gr_curve (pts (xy 6 " + std::to_string(y_base) + ") (xy 6 " + std::to_string(ctrl) + ") (xy 14 " +
              std::to_string(ctrl) + ") (xy 14 " + std::to_string(y_base) + ")) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 14 " + std::to_string(y_base) + ") (end 14 10) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 14 10) (end 6 10) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 6 10) (end 6 " + std::to_string(y_base) + ") (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw(pad("P1", 4, 15, 1, 1, "A")).raw(pad("P2", 16, 15, 1, 1, "B"));
        CHECK((run_board(p, false).creepage_outlines_unchecked > 0) == malformed);
    }
    // Bezier outer edge vs circular cutout: tangent (cy=5, r=2), 30 nm crossing (cy=4.99997), separated (cy=5.2).
    for (const auto& [cy, malformed] : std::vector<std::pair<double, bool>>{
             {5.0, true},
             {4.99997, true},
             {5.2, false},
         }) {
        CAPTURE(cy, malformed);
        Pcb p(false);
        p.raw("(gr_curve (pts (xy 0 0) (xy 0 4) (xy 20 4) (xy 20 0)) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 20 0) (end 20 20) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 20 20) (end 0 20) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_line (start 0 20) (end 0 0) (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw("(gr_circle (center 10 " + std::to_string(cy) + ") (end 12 " + std::to_string(cy) +
              ") (stroke (width 0.05)) (layer \"Edge.Cuts\"))");
        p.raw(pad("P1", 4, 15, 1, 1, "A")).raw(pad("P2", 16, 15, 1, 1, "B"));
        CHECK((run_board(p, false).creepage_outlines_unchecked > 0) == malformed);
    }
}


TEST_CASE("creepage table: a failing pair and two pairs beyond the search limit", "[creepage][drc][creepage_table]") {
    // The gap between NetA and NetB is 2.8 mm. Both paths to NetC must go round the long slot.
    Pcb p(false);
    p.edge_rect(0, 0, 50, 30);
    p.edge_rect(10.5, 0.5, 11.5, 29.5);
    p.segment(5, 14, 5, 16, 0.2, "F.Cu", "NetB");
    p.segment(8, 14, 8, 16, 0.2, "F.Cu", "NetA");
    p.segment(13, 14, 13, 16, 0.2, "F.Cu", "NetC");
    const Board b = read_board(p.str());
    const Rules r = with_rules(b,
        "(version 1)\n"
        "(rule r_base (constraint creepage (min 4mm)))\n"
        "(rule r_wide (condition \"A.Width > 1mm\") (constraint creepage (min 8mm)))\n"
        "(rule r_ignore (severity ignore) (condition \"A.Width > 5mm\") (constraint creepage (min 10mm)))\n");

    // Disabled by default.
    {
        DrcOptions opt;
        opt.threads = 1;
        CHECK(run_drc(b, r, opt).creepage_table.empty());
    }
    // Ignored creepage severity produces no table rows.
    {
        Rules ig = r;
        ig.severities[vt::kCreepage] = "ignore";
        DrcOptions opt;
        opt.threads = 1;
        opt.creepage_table = true;
        CHECK(run_drc(b, ig, opt).creepage_table.empty());
    }
    for (int mode : {0, 1, 2}) {
        CAPTURE(mode);
        DrcOptions opt;
        opt.threads = 1;
        opt.creepage_kicad = mode != 0;
        opt.creepage_table = true;
        Rules rules = r;
        const DrcResult res = run_drc(b, rules, opt);
        REQUIRE(!res.creepage_table.empty());

        // Every failing creepage violation in the report agrees with its table row.
        const auto findings = creepage(res);
        REQUIRE(findings.size() == 1);
        const auto it_ab = std::find_if(res.creepage_table.begin(), res.creepage_table.end(), [&](const CreepageRow& row) {
            return b.nets[static_cast<std::size_t>(row.net_a)] == "NetA" &&
                   b.nets[static_cast<std::size_t>(row.net_b)] == "NetB";
        });
        REQUIRE(it_ab != res.creepage_table.end());
        CHECK(it_ab->found);
        CHECK(it_ab->rule_name == "r_base");
        CHECK(it_ab->required == Approx(4.0 * MM));
        CHECK(it_ab->distance == Approx(findings[0].actual).margin(1));
        CHECK(it_ab->distance < it_ab->required);

        // Unfound pair across the long slot produces a "more than" row: r_wide (A.Width > 1mm) and
        // r_ignore (A.Width > 5mm) do not match these 0.2 mm tracks, so the actual applicable rule is
        // r_base (4 mm) while the search proved no path within the 10 mm bound (margin > 6 mm).
        const auto it_ac = std::find_if(res.creepage_table.begin(), res.creepage_table.end(), [&](const CreepageRow& row) {
            return b.nets[static_cast<std::size_t>(row.net_a)] == "NetA" &&
                   b.nets[static_cast<std::size_t>(row.net_b)] == "NetC";
        });
        REQUIRE(it_ac != res.creepage_table.end());
        CHECK_FALSE(it_ac->found);
        CHECK(it_ac->rule_name == "r_base");
        CHECK(it_ac->required == Approx(4.0 * MM));
        CHECK(it_ac->limit == Approx(10.0 * MM));

        std::ostringstream csv;
        write_creepage_table(csv, b, res);
        CHECK(csv.str() ==
              "rule,net_a,net_b,required_mm,distance_mm,margin_mm,layer\n"
              "r_base,NetA,NetB,4.000000,2.800000,-1.200000,F.Cu\n"
              "r_base,NetA,NetC,4.000000,more than 10.000000,more than 6.000000,F.Cu\n"
              "r_base,NetB,NetC,4.000000,more than 10.000000,more than 6.000000,F.Cu\n");
    }
}

TEST_CASE("creepage table: exact and positive margins up to the search limit", "[creepage][drc][creepage_table]") {
    for (double gap : {4.0, 5.0, 8.0}) {
        Pcb p(false);
        p.edge_rect(0, 0, 30, 20);
        p.segment(5, 8, 5, 12, 0.2, "F.Cu", "Z");
        p.segment(5.2 + gap, 8, 5.2 + gap, 12, 0.2, "F.Cu", "A");
        const Board b = read_board(p.str());
        Rules rules = with_rules(b, "(version 1)\n(rule base (constraint creepage (min 4mm)))\n"
                                    "(rule wide (condition \"A.Width > 1mm\") (constraint creepage (min 8mm)))\n");
        for (int mode : {0, 1, 2}) {
            CAPTURE(gap, mode);
            DrcOptions opt;
            opt.creepage_table = true;
            opt.creepage_kicad = mode != 0;
            const DrcResult res = run_drc(b, rules, opt);
            CHECK(creepage(res).empty());
            REQUIRE(res.creepage_table.size() == 1);
            const auto& row = res.creepage_table.front();
            REQUIRE(row.found);
            CHECK(row.limit == 8 * MM);
            CHECK(row.distance == gap * MM);
            CHECK(row.distance - row.required == (gap - 4) * MM);
        }
    }
}

TEST_CASE("creepage table: multi-layer tightest row, floating copper, and RFC 4180 quoting", "[creepage][drc][creepage_table]") {
    // Two layers: F.Cu has a tighter gap (2 mm) than B.Cu (3.5 mm), plus an unfound pair across
    // a long slot within the 5 mm box bound, plus floating (no-net) copper in the physical model.
    Pcb p(false);
    p.edge_rect(0, 0, 60, 30);
    p.edge_rect(10.0, 0.5, 11.0, 29.5);
    p.segment(5, 14, 5, 16, 0.2, "F.Cu", "A,1");
    p.segment(7.2, 14, 7.2, 16, 0.2, "F.Cu", "B\\\"2");
    p.segment(5, 14, 5, 16, 0.2, "B.Cu", "A,1");
    p.segment(8.7, 14, 8.7, 16, 0.2, "B.Cu", "B\\\"2");
    // Within 5 mm box gap of B"2 (12.0 - 8.7 = 3.3 mm), separated by the 29 mm slot -> unfound.
    p.segment(12.0, 14, 12.0, 16, 0.2, "F.Cu", "C3");
    p.segment(12.0, 14, 12.0, 16, 0.2, "B.Cu", "C3");
    // Floating (no-net) track near A,1 on F.Cu (found: 1.3 mm).
    p.segment(3.5, 14, 3.5, 16, 0.2, "F.Cu", "");
    const Board b = read_board(p.str());
    const Rules r = with_rules(b,
        "(version 1)\n"
        "(rule \"r,q\" (layer \"F.Cu\") (constraint creepage (min 5mm)))\n"
        "(rule \"r,q\" (layer \"B.Cu\") (constraint creepage (min 3mm)))\n");

    DrcOptions opt;
    opt.threads = 1;
    opt.creepage_kicad = false;
    opt.creepage_table = true;
    const DrcResult res = run_drc(b, r, opt);
    REQUIRE(!res.creepage_table.empty());

    std::ostringstream csv;
    write_creepage_table(csv, b, res);
    const std::string text = csv.str();
    // RFC 4180 quoting for commas and double quotes in rule and net names.
    CHECK_THAT(text, ContainsSubstring("\"r,q\",\"A,1\",\"B\"\"2\",5.000000,2.000000,-3.000000,F.Cu\n"));
    // Floating (no-net) copper produces a row with empty net_a.
    CHECK_THAT(text, ContainsSubstring("\"r,q\",,\"A,1\",5.000000,1.300000,-3.700000,F.Cu\n"));
    // Unfound pair across slot produces "more than".
    CHECK_THAT(text, ContainsSubstring("\"r,q\",\"B\"\"2\",C3,5.000000,more than 5.000000,more than 0.000000,F.Cu\n"));

    // Also check KiCad mode keeps the tightest per-layer row for the same rule index.
    opt.creepage_kicad = true;
    const DrcResult k_res = run_drc(b, r, opt);
    std::ostringstream k_csv;
    write_creepage_table(k_csv, b, k_res);
    CHECK_THAT(k_csv.str(), ContainsSubstring("\"r,q\",\"A,1\",\"B\"\"2\",5.000000,2.000000,-3.000000,F.Cu\n"));
}

TEST_CASE("creepage table: inapplicable via-only or impossible per-item rules never replace applicable rules", "[creepage][drc][creepage_table]") {
    // A slot separates the tracks of A and B.
    Pcb p(false);
    p.edge_rect(0, 0, 40, 30);
    p.edge_rect(0.5, 6, 39.5, 7);
    p.segment(5, 5, 15, 5, 0.2, "F.Cu", "A");
    p.segment(5, 10, 15, 10, 0.2, "F.Cu", "B");
    const Board tracks_only = read_board(p.str());

    const std::string base_rule = "(version 1)\n(rule all (constraint creepage (min 5mm)))\n";
    for (const std::string& extra : {
             std::string("(rule vias_only (condition \"A.Type == 'Via'\") (constraint creepage (min 8mm)))\n"),
             std::string("(rule impossible (condition \"A.Width > 100mm\") (constraint creepage (min 8mm)))\n"),
         }) {
        const Rules r = with_rules(tracks_only, base_rule + extra);
        for (bool kicad : {false, true}) {
            CAPTURE(extra, kicad);
            DrcOptions opt;
            opt.threads = 1;
            opt.creepage_kicad = kicad;
            opt.creepage_table = true;
            const DrcResult res = run_drc(tracks_only, r, opt);
            CHECK(creepage(res).empty());
            REQUIRE(res.creepage_table.size() == 1);
            CHECK(res.creepage_table[0].rule_name == "all");
            CHECK(res.creepage_table[0].required == Approx(5.0 * MM));
            CHECK_FALSE(res.creepage_table[0].found);
            CHECK(res.creepage_table[0].limit == Approx(8.0 * MM));
            std::ostringstream csv;
            write_creepage_table(csv, tracks_only, res);
            CHECK_THAT(csv.str(), ContainsSubstring("all,A,B,5.000000,more than 8.000000,more than 3.000000,F.Cu\n"));
        }
    }

    // With ONLY a via-only rule and no vias on the board, no row is emitted.
    {
        const Rules via_only = with_rules(tracks_only,
            "(version 1)\n(rule vias_only (condition \"A.Type == 'Via'\") (constraint creepage (min 8mm)))\n");
        DrcOptions opt;
        opt.threads = 1;
        opt.creepage_table = true;
        CHECK(run_drc(tracks_only, via_only, opt).creepage_table.empty());
    }

    // When a via IS actually present on net A (and tracks on both faces), vias_only applies and appears.
    p.via(10, 5, 0.8, 0.4, "A");
    p.segment(5, 10, 15, 10, 0.2, "B.Cu", "B");
    const Board with_via = read_board(p.str());
    const Rules r_via = with_rules(with_via,
        base_rule + "(rule vias_only (condition \"A.Type == 'Via'\") (constraint creepage (min 8mm)))\n");
    for (bool kicad : {false, true}) {
        CAPTURE(kicad);
        DrcOptions opt;
        opt.threads = 1;
        opt.creepage_kicad = kicad;
        opt.creepage_table = true;
        const DrcResult res = run_drc(with_via, r_via, opt);
        REQUIRE(res.creepage_table.size() == 1);
        CHECK(res.creepage_table[0].rule_name == "vias_only");
        CHECK(res.creepage_table[0].required == Approx(8.0 * MM));
        CHECK_FALSE(res.creepage_table[0].found);
        CHECK(res.creepage_table[0].limit == Approx(8.0 * MM));
    }
}


TEST_CASE("creepage: copper drawings shorten paths in both models and are deterministic", "[creepage][graphic]") {
    // 1. Floating board line, filled rect, and footprint line bridge a 12 mm gap down to 2 mm
    //    in the physical model, while KiCad's model skips other-net/footprint bridges for HV-LV.
    const std::string hv_lv = R"((version 1)
        (rule gap (condition "A.NetName == 'HV' && B.NetName == 'LV'") (constraint creepage (min 6mm))))";
    for (const auto* drawing : {
             R"((gr_line (start 11.6 15) (end 21.4 15) (layer F.Cu) (stroke (width 0.2))))",
             R"((gr_rect (start 11.5 14) (end 21.5 16) (layer F.Cu) (stroke (width 0)) (fill yes)))",
             R"((footprint F (layer F.Cu) (at 16.5 15) (fp_line (start -4.9 0) (end 4.9 0) (layer F.Cu) (stroke (width 0.2)))))"}) {
        INFO(drawing);
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30);
        p.raw(pad("P1", 10, 15, 1, 1, "HV")).raw(pad("P2", 23, 15, 1, 1, "LV")).raw(drawing);
        const Board b = read_board(p.str());
        const Rules r = with_rules(b, hv_lv);
        CHECK(creepage(check(b, r, true)).empty());
        const auto c = creepage(check(b, r, false));
        REQUIRE(c.size() == 1);
        CHECK(c[0].actual == Approx(2 * MM).margin(1));
        CHECK(c[0].items[0].kind == ItemKind::Pad);
        CHECK(c[0].items[1].kind == ItemKind::Pad);
    }

    // 2. A board graphic connected to HV (net propagated by touching P1) shortens the HV->LV
    //    creepage path in physical and --creepage-kicad models.
    {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30);
        p.raw(pad("P1", 10, 15, 1, 1, "HV")).raw(pad("P2", 23, 15, 1, 1, "LV"));
        p.raw(R"((gr_line (start 10 15) (end 20 15) (layer F.Cu) (stroke (width 0.2)) (uuid "bridge")))");
        const Board b = read_board(p.str());
        Rules r = with_rules(b, hv_lv);
        for (bool kicad : {false, true}) {
            CAPTURE(kicad);
            DrcOptions o1;
            o1.threads = 1;
            o1.creepage_kicad = kicad;
            DrcOptions o4 = o1;
            o4.threads = 4;
            const auto r1 = creepage(run_drc(b, r, o1));
            const auto r4 = creepage(run_drc(b, r, o4));
            REQUIRE(r1.size() == 1);
            REQUIRE(r4.size() == 1);
            CHECK(r1[0].actual == Approx(2.4 * MM).margin(1));
            CHECK(r4[0].actual == r1[0].actual);
            CHECK(r1[0].items[0].kind == ItemKind::Graphic);
            CHECK(r1[0].items[1].kind == ItemKind::Pad);
            CHECK(r1[0].nets[0] == r4[0].nets[0]);
            CHECK(r1[0].nets[1] == r4[0].nets[1]);
        }
    }
}

TEST_CASE("creepage: graphic arcs, rings, filled discs, zero-length lines and curves in KiCad mode", "[creepage][graphic]") {
    for (const auto& [shape, expected_mm] : {
             std::pair{"gr_arc (start 7 24) (mid 8 23) (end 9 24) (stroke (width 0.2))", 1.8},
             {"gr_arc (start 7 24) (mid 7.04 23.72) (end 9 24) (stroke (width 0.2))", 2.8},  // ends swapped to bottom half
             {"gr_circle (center 8 24) (end 9 24) (stroke (width 0.2)) (fill no)", 1.8},
             {"gr_circle (center 8 24) (end 9 24) (stroke (width 0)) (fill yes)", 1.9},
             {"gr_line (start 8 23) (end 8 23) (stroke (width 0.2))", 1.8},
             {"gr_poly (pts (xy 7 25) (xy 8 23) (xy 9 25)) (stroke (width 0.2)) (fill yes)", 1.8},
             {"gr_curve (pts (xy 7 24) (xy 7.5 22.8) (xy 8.5 22.8) (xy 9 24)) (stroke (width 0.2))", 1.9},
         }) {
        INFO(shape);
        Pcb p(false);
        p.segment(7, 21, 9, 21, 0.2, "B.Cu", "T");
        p.raw(std::string("(") + shape + " (layer B.Cu) (net G) (uuid curve))");
        const Board b = read_board(p.str());
        const auto r = with_rules(b, R"((version 1)
            (rule drawing (condition "A.Type == 'Graphic'") (constraint creepage (min 3.5mm))))");
        const auto c = creepage(check(b, r, true));
        REQUIRE(c.size() == 1);
        CHECK(c[0].actual == Approx(expected_mm * MM).margin(25000));
        CHECK(c[0].layer == 1);
        CHECK(c[0].items[1].kind == ItemKind::Graphic);
        CHECK(c[0].nets[1] == b.graphics[0].net);
    }
}

TEST_CASE("creepage: a board text box supplies a border but does not extend KiCad's net box", "[creepage][text]") {
    Pcb p(false);
    p.segment(19, 10, 21, 10, 0.2, "F.Cu", "A");
    p.raw(R"((gr_text_box "[V]" (start 17 11) (end 23 15) (layer F.Cu) (uuid box)
            (stroke (width 0.2)) (margins 0.4 0.4 0.4 0.4) (effects (font (size 2.1 2.1) (thickness 0.2)))))");
    auto run = [&](bool kicad) {
        const Board b = read_board(p.str());
        return creepage(check(b, with_rules(b, "(version 1)(rule all (constraint creepage (min 3mm)))"), kicad));
    };
    CHECK(run(true).empty());
    const auto physical = run(false);
    REQUIRE(physical.size() == 1);
    CHECK(physical.front().actual == Approx(0.8 * MM).margin(1));
    p.raw(R"((gr_line (start 4 2) (end 5 2) (layer F.Cu) (stroke (width 0.2)) (uuid g)))");
    CHECK(run(true).empty());
    p.raw(R"((gr_line (start 30 22) (end 31 22) (layer B.Cu) (stroke (width 0.2)) (uuid h)))");
    const auto k = run(true);
    REQUIRE(k.size() == 1);
    CHECK(k[0].actual == Approx(0.8 * MM).margin(1));
    CHECK(k[0].items[0].kind == ItemKind::Text);
    CHECK(k[0].items[0].index == 0);
}

TEST_CASE("creepage: a physical path must cross the gap between separate saved glyphs", "[creepage][text]") {
    Pcb p(false);
    p.edge_rect(0, 0, 40, 30);
    p.raw(pad("P1", 10, 15, 1, 1, "HV")).raw(pad("P2", 23, 15, 1, 1, "LV"));
    p.raw(R"((gr_text_box "II" (start 11 13) (end 22 17) (layer F.Cu) (uuid label)
            (effects (font (face "FreeMono") (size 1 1)))
            (render_cache "II" 0
                (polygon (pts (xy 11.5 14) (xy 15.5 14) (xy 15.5 16) (xy 11.5 16)))
                (polygon (pts (xy 17.5 14) (xy 21.5 14) (xy 21.5 16) (xy 17.5 16))))))");
    const Board b = read_board(p.str());
    const Rules r = with_rules(b, R"((version 1)
        (rule gap (condition "A.NetName == 'HV' && B.NetName == 'LV'") (constraint creepage (min 6mm))))");
    CHECK(creepage(check(b, r, true)).empty());
    const auto separate = creepage(check(b, r, false));
    REQUIRE(separate.size() == 1);
    CHECK(separate[0].actual == Approx(4 * MM).margin(1));
}

TEST_CASE("creepage: design-review table records failing, passing, and beyond-limit pairs", "[creepage][drc][creepage_table]") {
    Pcb p(false, 2);
    p.edge_rect(0, 0, 120, 60);
    // Failing pair on F.Cu: Z_HV vs A_LV, 4.8 mm < 6.0 mm (net_a must be A_LV, net_b Z_HV).
    p.segment(5, 5, 15, 5, 0.2, "F.Cu", "Z_HV", "t-hv").segment(5, 10, 15, 10, 0.2, "F.Cu", "A_LV", "t-lv");
    // Passing pair on F.Cu: searched because of per-item pad rule (6 mm), track-to-track is 4.8 mm >= 3 mm base rule.
    p.segment(25, 5, 35, 5, 0.2, "F.Cu", "P1", "t-p1").segment(25, 10, 35, 10, 0.2, "F.Cu", "P2", "t-p2");
    // Beyond-limit pair separated by a tall slot: straight-line 4 mm <= 6 mm, surface path > 12 mm.
    p.raw(pad("S1", 50, 15, 1, 1, "S1")).raw(pad("S2", 55, 15, 1, 1, "S2"));
    p.raw("(gr_rect (start 52 5) (end 53 25) (layer \"Edge.Cuts\") (uuid \"slot-s\"))");
    // Multi-layer pair on both F.Cu (4.8 mm) and B.Cu (2.8 mm) under the same rule: tightest (B.Cu, 2.8 mm) wins.
    p.segment(70, 5, 80, 5, 0.2, "F.Cu", "M1").segment(70, 10, 80, 10, 0.2, "F.Cu", "M2");
    p.segment(70, 5, 80, 5, 0.2, "B.Cu", "M1").segment(70, 8, 80, 8, 0.2, "B.Cu", "M2");
    // Back-only beyond-limit pair (slot between them on B.Cu only) to verify B.Cu layer attribution.
    p.segment(95, 15, 96, 15, 0.2, "B.Cu", "B1").segment(98.5, 15, 99.5, 15, 0.2, "B.Cu", "B2");
    p.raw("(gr_rect (start 97 5) (end 97.5 25) (layer \"Edge.Cuts\") (uuid \"slot-b\"))");
    // Ignored rule pair: must not appear in table or violations.
    p.segment(5, 40, 15, 40, 0.2, "F.Cu", "Q1").segment(5, 45, 15, 45, 0.2, "F.Cu", "Q2");
    // Special characters in net and rule names (comma and quote), plus no-net copper.
    p.segment(30, 40, 40, 40, 0.2, "F.Cu", "N,1").segment(30, 42, 40, 42, 0.2, "F.Cu", "N\\\"2");
    p.segment(55, 40, 65, 40, 0.2, "F.Cu", "").segment(55, 42, 65, 42, 0.2, "F.Cu", "FLO");

    const Board b = read_board(p.str());
    const Rules r = with_rules(
        b,
        "(version 1)\n"
        "(rule base (constraint creepage (min 3mm)))\n"
        "(rule hv (condition \"A.NetName == 'Z_HV' || B.NetName == 'Z_HV'\") (constraint creepage (min 6mm)))\n"
        "(rule pads (layer \"F.Cu\") (condition \"A.Type == 'Pad' && (A.NetName == 'P*' || A.NetName == 'S*')\") "
        "(constraint creepage (min 6mm)))\n"
        "(rule quiet (severity ignore) (condition \"A.NetName == 'Q*' || B.NetName == 'Q*'\") (constraint creepage (min 6mm)))\n"
        "(rule \"r,special\\\"name\" (condition \"A.NetName == 'N,1' || B.NetName == 'N,1'\") (constraint creepage (min 4mm)))\n");

    // Without creepage_table: table stays empty and violations are identical.
    for (bool kicad : {true, false}) {
        INFO(kicad);
        DrcOptions o_off;
        o_off.threads = 1;
        o_off.propagate_nets = false;
        o_off.creepage_kicad = kicad;
        DrcOptions o_on = o_off;
        o_on.creepage_table = true;
        const DrcResult off = run_drc(b, r, o_off);
        const DrcResult on = run_drc(b, r, o_on);
        CHECK(off.creepage_table.empty());
        CHECK(on.violations.size() == off.violations.size());
        REQUIRE_FALSE(on.creepage_table.empty());

        auto find_row = [&](const std::string& rule, const std::string& na, const std::string& nb) -> const CreepageRow* {
            for (const auto& row : on.creepage_table) {
                if (row.rule_name == rule && b.nets[static_cast<std::size_t>(row.net_a)] == na &&
                    b.nets[static_cast<std::size_t>(row.net_b)] == nb)
                    return &row;
            }
            return nullptr;
        };

        // Failing pair agrees with violation and orders nets lexicographically (A_LV < Z_HV).
        const CreepageRow* hv = find_row("hv", "A_LV", "Z_HV");
        REQUIRE(hv != nullptr);
        CHECK(hv->found);
        CHECK(hv->required == Approx(6 * MM));
        CHECK(hv->distance == Approx(4.8 * MM).margin(1));
        CHECK(hv->layer == 0);

        // Passing pair (tracks under base rule 3 mm, searched up to 6 mm because of pads rule).
        const CreepageRow* pass = find_row("base", "P1", "P2");
        REQUIRE(pass != nullptr);
        CHECK(pass->found);
        CHECK(pass->required == Approx(3 * MM));
        CHECK(pass->distance == Approx(4.8 * MM).margin(1));
        CHECK(pass->distance > pass->required);

        // Beyond-limit pair separated by a slot.
        const CreepageRow* slot = find_row("pads", "S1", "S2");
        REQUIRE(slot != nullptr);
        CHECK_FALSE(slot->found);
        CHECK(slot->required == Approx(6 * MM));
        CHECK(slot->limit == Approx(6 * MM));
        CHECK(slot->layer == 0);

        // Multi-layer pair under base rule picks tighter B.Cu (2.8 mm vs 4.8 mm).
        const CreepageRow* ml = find_row("base", "M1", "M2");
        REQUIRE(ml != nullptr);
        CHECK(ml->found);
        CHECK(ml->distance == Approx(2.8 * MM).margin(1));
        CHECK(b.copper_layers[static_cast<std::size_t>(ml->layer)] == "B.Cu");

        // Back-only beyond-limit pair attributes B.Cu.
        const CreepageRow* back = find_row("base", "B1", "B2");
        REQUIRE(back != nullptr);
        CHECK_FALSE(back->found);
        CHECK(b.copper_layers[static_cast<std::size_t>(back->layer)] == "B.Cu");

        // Ignored rule pair is absent.
        CHECK(find_row("quiet", "Q1", "Q2") == nullptr);

        // No-net copper pair ("", "FLO") is present.
        const CreepageRow* fl = find_row("base", "", "FLO");
        REQUIRE(fl != nullptr);
        CHECK(fl->found);
        CHECK(fl->distance == Approx(1.8 * MM).margin(1));

        // Special characters in rule and net names are CSV-escaped per RFC 4180.
        std::ostringstream csv;
        write_creepage_table(csv, b, on);
        CHECK_THAT(csv.str(), ContainsSubstring("rule,net_a,net_b,required_mm,distance_mm,margin_mm,layer\n"));
        CHECK_THAT(csv.str(), ContainsSubstring("hv,A_LV,Z_HV,6.000000,4.800000,-1.200000,F.Cu\n"));
        CHECK_THAT(csv.str(), ContainsSubstring("base,P1,P2,3.000000,4.800000,1.800000,F.Cu\n"));
        CHECK_THAT(csv.str(), ContainsSubstring("pads,S1,S2,6.000000,more than 6.000000,more than 0.000000,F.Cu\n"));
        CHECK_THAT(csv.str(), ContainsSubstring("\"r,special\"\"name\",\"N\"\"2\",\"N,1\",4.000000,1.800000,-2.200000,F.Cu\n"));
        CHECK_THAT(csv.str(), ContainsSubstring("base,,FLO,3.000000,1.800000,-1.200000,F.Cu\n"));

        // Every creepage violation in the report has a matching failing row in the table.
        for (const auto& v : creepage(on)) {
            REQUIRE(v.items.size() == 2);
            std::string na = b.nets[static_cast<std::size_t>(v.nets[0])];
            std::string nb = b.nets[static_cast<std::size_t>(v.nets[1])];
            if (na > nb) std::swap(na, nb);
            const CreepageRow* row = find_row(rule_name(r, v), na, nb);
            REQUIRE(row != nullptr);
            CHECK(row->found);
            CHECK(row->distance <= v.actual + 1e-6);
            CHECK(row->distance < row->required);
        }
    }

    // Board-wide creepage severity "ignore": table is empty, matching the report.
    Rules ignored = r;
    ignored.severities[vt::kCreepage] = "ignore";
    DrcOptions o_ign;
    o_ign.threads = 1;
    o_ign.propagate_nets = false;
    o_ign.creepage_table = true;
    const DrcResult res_ign = run_drc(b, ignored, o_ign);
    CHECK(creepage(res_ign).empty());
    CHECK(res_ign.creepage_table.empty());
}

TEST_CASE("creepage: table merges beyond-limit pairs across layers and handles per-item rules", "[creepage][drc][creepage_table]") {
    // Two layers where a pair has no path within the search limit on either layer, and a per-item
    // rule raises the search limit on one layer (or on a disabled/empty layer set).
    Pcb p(false, 2);
    p.edge_rect(0, 0, 50, 30);
    p.raw(pad("A", 10, 15, 1, 1, "A", "\"*.Cu\"", "thru_hole", " (drill 0.5)"));
    p.raw(pad("B", 16, 15, 1, 1, "B", "\"*.Cu\"", "thru_hole", " (drill 0.5)"));
    p.raw("(gr_rect (start 12.5 2) (end 13.5 28) (layer \"Edge.Cuts\") (uuid \"slot-full\"))");
    const Board b = read_board(p.str());
    const Rules r = with_rules(
        b,
        "(version 1)\n"
        "(rule base (constraint creepage (min 5mm)))\n"
        "(rule inner_pad (layer \"In1.Cu\") (condition \"A.Type == 'Pad'\") (constraint creepage (min 7mm)))\n"
        "(rule ign_pad (layer \"B.Cu\") (severity ignore) (condition \"A.Type == 'Pad'\") (constraint creepage (min 8mm)))\n");
    DrcOptions o;
    o.threads = 1;
    o.propagate_nets = false;
    o.creepage_kicad = true;
    o.creepage_table = true;
    const DrcResult res = run_drc(b, r, o);
    REQUIRE_FALSE(res.creepage_table.empty());
    bool saw_base = false, saw_inner = false;
    for (const auto& row : res.creepage_table) {
        if (row.rule_name == "base") {
            saw_base = true;
            CHECK_FALSE(row.found);
            CHECK(row.required == Approx(5 * MM));
            CHECK(row.limit == Approx(5 * MM));
            CHECK(row.layer == 0);
        }
        if (row.rule_name == "inner_pad") {
            saw_inner = true;
            CHECK_FALSE(row.found);
            CHECK(row.required == Approx(7 * MM));
            CHECK(row.limit == Approx(7 * MM));
            CHECK(b.copper_layers[static_cast<std::size_t>(row.layer)] == "In1.Cu");
        }
    }
    CHECK(saw_base);
    CHECK(saw_inner);
}
