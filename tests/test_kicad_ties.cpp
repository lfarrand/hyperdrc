// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// What randomised parity against KiCad 10.0.8 (tools/parity_fuzz.py, docs/PLAN.md item 3) found
// where HyperDRC answered differently, each checked against kicad-cli on a board and pinned in
// tests/kicad (touching, fuzz_found, no_hole_to_hole): exactly touching copper, sub-nanometre
// shorts, the hole to hole test with no rule above 0, which net a cluster without pads takes,
// edge clearance rules on no layer, the outline's net in rule conditions, and the annular
// ring of a turned pad.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <numbers>
#include <string>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/connectivity.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/pad.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Approx;

namespace {

Rules zero_rules() {
    Rules r;
    r.clearance = 200000;
    r.hole_to_hole = 0;
    r.hole_clearance = 0;
    r.edge_clearance = 0;
    return hd::test::ignore_dangling(r);
}

DrcResult check(const std::string& text, const Rules& r) {
    DrcOptions o;
    o.threads = 1;
    return run_drc(read_board(text), r, o);
}

std::size_t count(const DrcResult& r, const std::string& type) {
    return static_cast<std::size_t>(
        std::count_if(r.violations.begin(), r.violations.end(), [&](const Violation& v) { return v.type == type; }));
}

std::string footprint(const std::string& ref, double x, double y, const std::string& pad) {
    return "(footprint \"L:" + ref + "\" (layer \"F.Cu\") (uuid \"fp-" + ref + "\") (at " + std::to_string(x) + " " +
           std::to_string(y) + ") (property \"Reference\" \"" + ref + "\") " + pad + ")";
}

Rules with_rules(const Board& b, Rules r, const std::string& text) {
    std::vector<std::vector<std::string>> names;
    for (const auto& l : b.copper_layers) names.push_back({l});
    r.custom = std::make_shared<RuleFile>(parse_rule_file(text, names));
    REQUIRE(r.custom->errors.empty());
    return r;
}

}  // namespace

TEST_CASE("a fully rounded rectangle uses KiCad's four corner strokes at the limit", "[drc][kicad-ties]") {
    // Seed 104070890. A duplicate at the right end gives a squared point
    // distance 16,289 nm^2 below the limit. The stroke is 38,661 nm^2 above it.
    Rules r = zero_rules();
    r.clearance = 300000;
    for (bool vertical : {false, true}) {
        for (int delta : {-1, 0, 1}) {
            CAPTURE(vertical, delta);
            const std::string spacing = std::to_string((799500 + delta) / 1e6);
            const std::string offset = vertical ? spacing + " 0" : "0 " + spacing;
            const std::string rounded = vertical ? "0.5 0.8" : "0.8 0.5";
            const std::string rect = vertical ? "0.5 1" : "1 0.5";
            Pcb p;
            p.raw("(footprint \"L:Q14\" (layer \"F.Cu\") (at 15 55 30)"
                  " (pad \"1\" smd roundrect (at 0 0 30) (size " + rounded +
                  ") (layers \"F.Cu\") (roundrect_rratio 0.5) (net 1 \"GND\"))"
                  " (pad \"2\" smd rect (at " + offset + " 30) (size " + rect +
                  ") (layers \"F.Cu\") (net 2 \"+5V\")))");
            const auto result = check(p.str(), r);
            CHECK(count(result, vt::kClearance) == (delta < 0 ? 1u : 0u));
        }
    }
}

TEST_CASE("touching at a required distance of 0: only shapes measured from their outline collide",
          "[drc][kicad-ties]") {
    Rules r = zero_rules();
    auto edge = [&](const std::string& item) {
        Pcb p;
        p.edge_rect(0, 0, 50, 50).raw(item);
        return count(check(p.str(), r), vt::kEdgeClearance);
    };
    // A track and a via add their radius to KiCad's threshold: touching the edge isn't a
    // collision; 1 nm over it is.
    CHECK(edge("(segment (start 10 0.1) (end 12 0.1) (width 0.2) (layer \"F.Cu\") (net 1))") == 0);
    CHECK(edge("(segment (start 10 0.099999) (end 12 0.099999) (width 0.2) (layer \"F.Cu\") (net 1))") == 1);
    CHECK(edge("(via (at 10 0.3) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net 1))") == 0);
    CHECK(edge("(via (at 10 0.299999) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net 1))") == 1);
    // A round pad too; a rectangular one is measured from its outline, so touching collides.
    CHECK(edge(footprint("C", 10, 0.5, "(pad \"1\" smd circle (at 0 0) (size 1 1) (layers \"F.Cu\") (net 1 \"GND\"))")) == 0);
    CHECK(edge(footprint("R", 10, 0.5, "(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net 1 \"GND\"))")) == 1);
    // An arc track is measured from its outline as well.
    CHECK(edge("(arc (start 9 1.1) (mid 10 0.1) (end 11 1.1) (width 0.2) (layer \"F.Cu\") (net 1))") == 1);
    // An unfilled circle on the outline is an arc in KiCad: a via touching it collides, a track
    // doesn't. Without width or fill, KiCad auto-fills the circle as a SHAPE_CIRCLE (adds radius),
    // so a touching via doesn't collide.
    const std::string hole = "(gr_circle (center 25 25) (end 26 25) (stroke (width 0.1)) (fill none) (layer \"Edge.Cuts\") (uuid \"c\"))";
    CHECK(edge(hole + " (via (at 25 23.7) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net 1))") == 1);
    CHECK(edge(hole + " (segment (start 24 23.9) (end 26 23.9) (width 0.2) (layer \"F.Cu\") (net 1))") == 0);
    CHECK(edge(hole + " (segment (start 24 23.900001) (end 26 23.900001) (width 0.2) (layer \"F.Cu\") (net 1))") == 1);
    const std::string filled_hole = "(gr_circle (center 25 25) (end 26 25) (layer \"Edge.Cuts\") (uuid \"c2\"))";
    CHECK(edge(filled_hole + " (via (at 25 23.7) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net 1))") == 0);

    // Hole clearance 0: a hole adds its radius, so touching it isn't a collision.
    auto npth = [&](const std::string& item) {
        Pcb p;
        p.edge_rect(0, 0, 50, 50)
            .raw(footprint("H", 25, 30, "(pad \"\" np_thru_hole circle (at 0 0) (size 1 1) (drill 1) (layers \"*.Cu\"))"))
            .raw(item);
        return count(check(p.str(), r), vt::kHoleClearance);
    };
    CHECK(npth("(segment (start 24 29.4) (end 26 29.4) (width 0.2) (layer \"F.Cu\") (net 1))") == 0);
    CHECK(npth("(segment (start 24 29.400001) (end 26 29.400001) (width 0.2) (layer \"F.Cu\") (net 1))") == 1);
    CHECK(npth("(via (at 25 29.2) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net 1))") == 0);
}

TEST_CASE("touching copper of other nets is a short, whichever side has no net", "[drc][kicad-ties]") {
    Rules r = zero_rules();
    auto pair = [&](const std::string& na, const std::string& nb, const std::string& ua, const std::string& ub) {
        Pcb p;
        p.segment(0, 0, 0, 4, 0.2, "F.Cu", na, ua).segment(0.2, 0, 0.2, 4, 0.2, "F.Cu", nb, ub);
        return check(p.str(), r);
    };
    for (const auto& [na, nb] : {std::pair<std::string, std::string>{"GND", ""}, {"", "GND"}, {"GND", "+5V"}}) {
        for (bool first_smaller : {true, false}) {
            INFO(na << " / " << nb << (first_smaller ? " (first uuid smaller)" : ""));
            DrcResult res = pair(na, nb, first_smaller ? "a" : "z", first_smaller ? "z" : "a");
            CHECK(count(res, vt::kShorting) == 1);
            CHECK(count(res, vt::kClearance) == 0);
        }
    }
    // Two pads still need a net each.
    Pcb pads;
    pads.raw(footprint("P", 0, 0,
                       "(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net 1 \"GND\")) "
                       "(pad \"2\" smd rect (at 1 0) (size 1 1) (layers \"F.Cu\"))"));
    DrcResult pr = check(pads.str(), r);
    CHECK(count(pr, vt::kShorting) == 0);
    CHECK(count(pr, vt::kClearance) == 1);
}

TEST_CASE("a gap under 1 nm is a short: KiCad truncates the actual gap to whole nm", "[drc][kicad-ties]") {
    Rules r = zero_rules();
    r.clearance = 100000;
    // Seed 4 of tools/parity_fuzz.py: two turned tracks 0.41 nm apart.
    // (Written out: the fixture builder prints 6 significant digits.)
    Pcb p;
    p.raw("(segment (start 13.211662 34.465418) (end 16.788338 35.534582) (width 0.12) (layer \"B.Cu\") (net 1) (uuid \"b\"))")
        .raw("(segment (start 13.172997 34.594763) (end 16.471811 35.580868) (width 0.15) (layer \"B.Cu\") (net 0) (uuid \"z\"))");
    DrcResult res = check(p.str(), r);
    REQUIRE(res.violations.size() == 1);
    CHECK(res.violations[0].type == std::string(vt::kShorting));
    CHECK(res.violations[0].gap > 0);
    CHECK(res.violations[0].gap < 1);
    // 1 nm apart (exactly, on the axes) is a clearance finding.
    Pcb q;
    q.segment(0, 0, 4, 0, 0.2, "F.Cu", "GND").segment(0, 0.200001, 4, 0.200001, 0.2, "F.Cu", "+5V");
    DrcResult rq = check(q.str(), r);
    REQUIRE(rq.violations.size() == 1);
    CHECK(rq.violations[0].type == std::string(vt::kClearance));
}

TEST_CASE("no hole to hole rule above 0: KiCad doesn't test holes at all", "[drc][kicad-ties]") {
    Pcb p;
    p.edge_rect(-5, -5, 5, 5).via(0, 0, 0.6, 0.3, "GND").via(0.0002, 0, 0.6, 0.3, "GND");
    Board b = read_board(p.str());
    Rules r = zero_rules();
    CHECK_FALSE(r.hole_to_hole_tested());
    CHECK(run_drc(b, r).violations.empty());
    // A custom rule above 0, even one that doesn't apply here, turns the test on.
    Rules c = with_rules(b, r, "(version 1)\n(rule h (condition \"A.NetName == 'X'\") (constraint hole_to_hole (min 0.1mm)))");
    CHECK(c.hole_to_hole_tested());
    DrcResult rc = run_drc(b, c);
    REQUIRE(rc.violations.size() == 1);
    CHECK(rc.violations[0].type == std::string(vt::kHolesColocated));
    // A rule of 0 doesn't, and a file with errors is ignored.
    CHECK_FALSE(with_rules(b, r, "(version 1)\n(rule h (constraint hole_to_hole (min 0mm)))").hole_to_hole_tested());
    Rules bad = r;
    bad.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1) (rule h (constraint hole_to_hole (min 1mm))", {}));
    REQUIRE_FALSE(bad.custom->errors.empty());
    CHECK_FALSE(bad.hole_to_hole_tested());
    Rules board = r;
    board.hole_to_hole = 1;
    CHECK(board.hole_to_hole_tested());
}

TEST_CASE("a cluster without pads takes the net of its first item in the file", "[drc][connectivity][kicad-ties]") {
    auto nets = [](bool gnd_first) {
        Pcb p;
        if (gnd_first) p.via(10, 10, 0.8, 0.3, "GND").via(10, 10.5, 0.6, 0.3, "+5V").via(10, 11, 0.6, 0.3, "+5V");
        else p.via(10, 10, 0.8, 0.3, "+5V").via(10, 10.5, 0.6, 0.3, "GND").via(10, 11, 0.6, 0.3, "GND");
        // a pad without a net touching them changes nothing
        p.raw(footprint("N", 10, 9.6, "(pad \"1\" smd rect (at 0 0) (size 0.4 0.4) (layers \"F.Cu\"))"));
        Board b = read_board(p.str());
        Connectivity c = compute_connectivity(b);
        return std::make_pair(b, c);
    };
    {
        auto [b, c] = nets(true);
        CHECK(c.via_net[0] == b.net_id("GND"));
        CHECK(c.via_net[1] == b.net_id("GND"));  // not the majority (+5V)
        CHECK(c.via_net[2] == b.net_id("GND"));
    }
    {
        auto [b, c] = nets(false);
        CHECK(c.via_net[2] == b.net_id("+5V"));
        // KiCad's own choice here depends on memory layout: counted, so the report can say so.
        CHECK(c.ambiguous == 1);
        DrcOptions o;
        CHECK(run_drc(b, zero_rules(), o).ambiguous_nets == 1);
    }
    // A track before the vias in the file decides; with a pad of a net, the pad does.
    Pcb t;
    t.segment(9, 10, 11, 10, 0.25, "F.Cu", "SIG").via(10, 10, 0.6, 0.3, "GND").via(10, 10.4, 0.6, 0.3, "GND");
    Board tb = read_board(t.str());
    CHECK(compute_connectivity(tb).via_net[1] == tb.net_id("SIG"));
    t.raw(footprint("P", 10, 10.8, "(pad \"1\" smd rect (at 0 0) (size 0.4 0.4) (layers \"F.Cu\") (net 2 \"+5V\"))"));
    Board pb = read_board(t.str());
    Connectivity pc = compute_connectivity(pb);
    CHECK(pc.track_net[0] == pb.net_id("+5V"));
    CHECK(pc.via_net[0] == pb.net_id("+5V"));
    CHECK(pc.ambiguous == 0);  // a pad decides
    // One net only, or nets kept as in the file: nothing ambiguous.
    Pcb one;
    one.via(10, 10, 0.6, 0.3, "GND").via(10, 10.4, 0.6, 0.3, "GND").via(10, 10.8, 0.6, 0.3, "");
    CHECK(compute_connectivity(read_board(one.str())).ambiguous == 0);
    CHECK(compute_connectivity(tb, false).ambiguous == 0);
}

TEST_CASE("edge clearance rules apply on no particular layer, and the outline has net 0",
          "[drc][custom-rules][kicad-ties]") {
    // A buried via on In1/In2 near the outline, and an F.Cu-only rule for its net: KiCad
    // evaluates edge clearance on no layer, so the rule applies.
    Pcb p(true, 2);
    p.edge_rect(0, 0, 20, 20).via(10, 0.6, 0.6, 0.3, "GND", "In1.Cu", "In2.Cu", "buried");
    Board b = read_board(p.str());
    Rules r = with_rules(b, zero_rules(),
                         "(version 1)\n(rule e (layer \"F.Cu\") (condition \"A.NetName == 'GND'\") (constraint edge_clearance (min 0.5mm)))");
    DrcResult res = run_drc(b, r);
    REQUIRE(res.violations.size() == 1);
    CHECK(res.violations[0].type == std::string(vt::kEdgeClearance));
    CHECK(res.violations[0].required == Approx(500000));

    // "A.Net != B.Net" holds between a track and the outline (a PCB_SHAPE, net 0), so a rule
    // using it relaxes the board's 0.5 mm.
    Pcb q;
    q.edge_rect(0, 0, 20, 20).segment(5, 0.2, 8, 0.2, 0.15, "F.Cu", "GND");
    Board qb = read_board(q.str());
    Rules base = zero_rules();
    base.edge_clearance = 500000;
    CHECK(run_drc(qb, base).violations.size() == 1);
    Rules relaxed = with_rules(qb, base, "(version 1)\n(rule n (condition \"A.Net != B.Net\") (constraint edge_clearance (min 0.1mm)))");
    CHECK(run_drc(qb, relaxed).violations.empty());
}

constexpr double kSqrt1_2 = std::numbers::sqrt2 / 2;  // KiCad's M_SQRT1_2

TEST_CASE("a turned pad's annular ring is measured between rounded turned points, as in KiCad",
          "[drc][pads][kicad-ties]") {
    CHECK(kicad_sin(0) == 0.0);
    CHECK(kicad_sin(45) == kSqrt1_2);
    CHECK(kicad_sin(-90) == -1.0);
    CHECK(kicad_sin(135) == kSqrt1_2);
    CHECK(kicad_sin(180) == 0.0);
    CHECK(kicad_sin(225) == -kSqrt1_2);
    CHECK(kicad_sin(450) == 1.0);
    CHECK(kicad_sin(30) == Approx(0.5));
    CHECK(kicad_cos(0) == 1.0);
    CHECK(kicad_cos(90) == 0.0);
    CHECK(kicad_cos(180) == -1.0);
    CHECK(kicad_cos(-45) == kSqrt1_2);
    CHECK(kicad_cos(135) == -kSqrt1_2);
    CHECK(kicad_cos(60) == Approx(0.5));
    // 0.8 mm pad, 0.6 mm drill: 0.1 mm on the axes, 1 nm short at 67.6 degrees (seed 568).
    for (double a : {0.0, 90.0, 180.0, 270.0, -90.0}) CHECK(kicad_rotated_distance({-300000, 0}, {-400000, 0}, a) == 100000);
    CHECK(kicad_rotated_distance({-300000, 0}, {-400000, 0}, 67.6) == 99999);
    CHECK(kicad_rotated_distance({-300000, 0}, {-400000, 0}, 45) == 100000);  // the 45 degree shortcut
    CHECK(kicad_rotated_distance({0, -300000}, {0, -400000}, 30) == Approx(100000).margin(1));

    Rules r = zero_rules();
    r.min_annular = 100000;
    auto annular = [&](double angle) {
        Pcb p;
        p.raw("(footprint \"L:A\" (layer \"F.Cu\") (uuid \"fa\") (at 10 10 " + std::to_string(angle) +
              ") (property \"Reference\" \"A\") (pad \"1\" thru_hole circle (at 0 0 " + std::to_string(angle) +
              ") (size 0.8 0.8) (drill 0.6) (layers \"*.Cu\") (net 1 \"GND\")))");
        return count(check(p.str(), r), vt::kAnnular);
    };
    CHECK(annular(0) == 0);
    CHECK(annular(67.6) == 1);

    // Seed 104061373: rotated trapezoid pad (1 x 0.7 mm, delta 0 x 0.2 mm, 0.2 mm drill).
    // At 0 degrees the annular width is 0.250000 mm; at 103.2 degrees KiCad's integer polygon
    // and NearestPoints give 0.249999 mm (1 nm below 0.25 mm).
    Rules trap_rules = zero_rules();
    trap_rules.min_annular = 250000;
    auto trap_annular = [&](double angle) {
        Pcb p;
        p.raw("(footprint \"L:J32\" (layer \"F.Cu\") (uuid \"fj\") (at 35 15 " + std::to_string(angle) +
              ") (property \"Reference\" \"J32\") (pad \"1\" thru_hole trapezoid (at 0 0 " + std::to_string(angle) +
              ") (size 1 0.7) (drill 0.2) (rect_delta 0 0.2) (layers \"*.Cu\") (net 1 \"HV1\")))");
        return check(p.str(), trap_rules);
    };
    CHECK(count(trap_annular(0), vt::kAnnular) == 0);
    const DrcResult trap_hit = trap_annular(103.2);
    REQUIRE(count(trap_hit, vt::kAnnular) == 1);
    CHECK(trap_hit.violations[0].actual == 249999.0);
}

TEST_CASE("concentric arcs connect in either operand order, as in KiCad connectivity",
          "[drc][connectivity][kicad-ties]") {
    // Seeds 104060059, 104061006, 104063396, 104063752 and 104064375 from parity-nightly:
    // SHAPE_ARC::NearestPoints(SHAPE_ARC) returns false in (A, B) order and true in (B, A) order.
    // KiCad's CN_VISITOR tests both orders once BBox() clears m_dirty, so connectivity joins them.
    struct ArcPair {
        const char* seed;
        const char* a;
        const char* b;
    };
    const ArcPair cases[] = {
        {"104060059",
         "(arc (start 64.236665 34.188636) (mid 65.503004 34.006029) (end 66.105843 35.134544) (width 0.2) (layer \"B.Cu\") (net 0) (uuid \"a\"))",
         "(arc (start 66.310787 34.908176) (mid 65.391395 33.745646) (end 63.974029 34.17904) (width 0.2) (layer \"B.Cu\") (net 1) (uuid \"b\"))"},
        {"104061006",
         "(arc (start 33.403782 15.077476) (mid 34.54122 13.469172) (end 36.375727 14.186802) (width 0.12) (layer \"F.Cu\") (net 1) (uuid \"a\"))",
         "(arc (start 36.013979 13.613023) (mid 33.865108 13.710086) (end 33.495192 15.829102) (width 0.12) (layer \"F.Cu\") (net 2) (uuid \"b\"))"},
        {"104063396",
         "(arc (start 4.298803 16.848244) (mid 3.16302 14.269804) (end 5.759014 13.174738) (width 0.3) (layer \"F.Cu\") (net 1) (uuid \"a\"))",
         "(arc (start 5.854463 12.943675) (mid 2.89964 14.260358) (end 4.377435 17.137988) (width 0.2) (layer \"F.Cu\") (net 2) (uuid \"b\"))"},
        {"104063752",
         "(arc (start 44.527711 3.475817) (mid 46.134549 3.877952) (end 46.518857 5.489147) (width 0.12) (layer \"F.Cu\") (net 1) (uuid \"a\"))",
         "(arc (start 46.196778 3.681464) (mid 45.620675 3.330995) (end 44.955561 3.219877) (width 0.25) (layer \"F.Cu\") (net 0) (uuid \"b\"))"},
        {"104064375",
         "(arc (start 55.353081 37.122581) (mid 54.43956 37.07748) (end 53.6273 36.657018) (width 0.15) (layer \"B.Cu\") (net 1) (uuid \"a\"))",
         "(arc (start 55.905585 37.1704) (mid 55.272035 37.335961) (end 54.617395 37.320416) (width 0.25) (layer \"B.Cu\") (net 2) (uuid \"b\"))"},
    };
    const Rules r = zero_rules();
    for (const ArcPair& tc : cases) {
        for (bool swap : {false, true}) {
            INFO("seed " << tc.seed << (swap ? " (swapped)" : ""));
            Pcb p;
            p.edge_rect(0, 0, 80, 60);
            p.raw(swap ? tc.b : tc.a).raw(swap ? tc.a : tc.b);
            const Board b = read_board(p.str());
            const Connectivity cn = compute_connectivity(b, true);
            REQUIRE(cn.track_net.size() == 2);
            CHECK(cn.track_net[0] == cn.track_net[1]);
            const DrcResult res = run_drc(b, r);
            CHECK(count(res, vt::kClearance) == 0);
            CHECK(count(res, vt::kShorting) == 0);
        }
    }
    // Concentric arcs separated by 0.05 mm do not connect and still report clearance.
    Pcb apart;
    apart.edge_rect(0, 0, 80, 60);
    apart.raw("(arc (start 40 29) (mid 41 30) (end 40 31) (width 0.2) (layer \"F.Cu\") (net 1) (uuid \"a\"))")
        .raw("(arc (start 40 28.75) (mid 41.25 30) (end 40 31.25) (width 0.2) (layer \"F.Cu\") (net 2) (uuid \"b\"))");
    const Board ab = read_board(apart.str());
    const Connectivity acn = compute_connectivity(ab, true);
    CHECK(acn.track_net[0] != acn.track_net[1]);
    CHECK(count(run_drc(ab, r), vt::kClearance) == 1);
}

TEST_CASE("large arc searches use the track UUID and board clearance", "[drc][kicad-ties]") {
    // KiCad 10.0.9, large_arc_search. A pad fixes the net after propagation.
    Pcb p;
    p.edge_rect(0, 0, 60, 20).arc(10, 10, 30, 10.1, 50, 10, 0.2, "F.Cu", "GND")
        .segment(19.99, 9.3, 20.01, 9.3, 0.2, "F.Cu", "+5V", "b")
        .raw(footprint("P", 10, 10, "(pad \"1\" smd circle (at 0 0) (size 0.08 0.08) (layers \"F.Cu\") (net 1 \"GND\"))"));
    Board b = read_board(p.str());
    REQUIRE(b.tracks.size() == 2);
    const Rules r = zero_rules();
    Rules wide = r;
    wide.clearance = 1500000;
    const Rules physical = with_rules(b, r, "(version 1) (rule wide (constraint physical_clearance (min 1.5mm)))");
    for (bool reverse : {false, true}) {
        if (reverse) std::swap(b.tracks[0], b.tracks[1]);
        Track& arc = b.tracks[reverse ? 1 : 0];
        Track& segment = b.tracks[reverse ? 0 : 1];
        for (bool uniform : {false, true}) {
            DrcOptions opt;
            opt.threads = 1;
            opt.uniform_margins = uniform;
            auto shorts = [&](int y, const Rules& rules) {
                segment.a.y = segment.b.y = y;
                return count(run_drc(b, rules, opt), vt::kShorting);
            };
            CAPTURE(reverse, uniform);
            arc.uuid = "a";
            CHECK(shorts(9300000, r) == 1);
            CHECK(shorts(9699998, r) == 0);  // the segment takes the net of the pad
            CHECK(shorts(9699997, r) == 1);
            CHECK(shorts(7699999, r) == 1);
            CHECK(shorts(7699998, r) == 0);
            CHECK(shorts(6699999, wide) == 1);
            CHECK(shorts(6699998, wide) == 0);
            CHECK(shorts(6699999, physical) == 1);
            b.pads[0].clearance = 1500000;
            CHECK(shorts(6699999, r) == 1);
            b.pads[0].clearance.reset();
            arc.uuid = "c";
            CHECK(shorts(7799998, r) == 1);
            CHECK(shorts(7799997, r) == 0);
        }
    }
}

TEST_CASE("a ring in a net tie uses the adjusted distance and collision point", "[drc][ties]") {
    auto rules = zero_rules();
    rules.clearance = 150000;
    const auto text = hd::test::read_file(std::filesystem::path(HD_TEST_KICAD) / "graphic_tie_ring.kicad_pcb");
    const auto result = check(text, rules);
    REQUIRE(count(result, vt::kClearance) == 1);
    for (const auto& v : result.violations) {
        if (v.type != vt::kClearance) continue;
        CHECK(v.layer == 1);
        CHECK(v.actual == 50931);
        CHECK(v.required == 150000);
    }
}
