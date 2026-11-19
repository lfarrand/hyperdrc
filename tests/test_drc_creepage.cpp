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
            std::optional<bool> area(AreaFn, std::string_view, const RuleItem&, int) const override { return false; }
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
                });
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
        p.raw("(gr_rect (start 11.5 10) (end 12.5 20) (layer \"Edge.Cuts\") (uuid \"slot\"))");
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
        p.raw("(gr_rect (start 50 0) (end 60 30) (layer \"Edge.Cuts\") (uuid \"board-b\"))");
        p.raw(pad("P1", 15, 28, 1, 1, "HV")).raw(pad("P2", 25, 28, 1, 1, "LV"));
        const double around = 2 * std::hypot(2.5, 5.5) + 4;
        for (bool kicad : {true, false}) CHECK(run(p, kicad) == Approx(around).margin(1e-6));
        // The same with the other board first in the file.
        Pcb q(false);
        q.raw("(gr_rect (start 50 0) (end 60 30) (layer \"Edge.Cuts\") (uuid \"board-a\"))");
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
        o.edge_rect(0, 0, 10, 10).raw("(gr_rect (start 50 0) (end 60 30) (layer \"Edge.Cuts\") (uuid \"board-b\"))");
        o.raw(pad("P1", 15, 28, 1, 1, "HV")).raw(pad("P2", 25, 28, 1, 1, "LV"));
        CHECK(run(o) == Approx(9).margin(1e-6));
    }
    {
        // A circle cut out of the board, and a round board.
        Pcb p(false);
        p.raw("(gr_circle (center 20 15) (end 40 15) (layer \"Edge.Cuts\"))");
        p.raw("(gr_circle (center 20 15) (end 21 15) (layer \"Edge.Cuts\"))");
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
