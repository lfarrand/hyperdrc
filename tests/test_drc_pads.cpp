// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Pads in the checker: copper, holes, the outline, and KiCad's pad-specific exemptions.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <string>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/connectivity.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/report.hpp"
#include "../src/track_checks.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;

namespace {

Rules rules0() {
    Rules r;
    r.clearance = 200000;
    r.hole_to_hole = 0;
    r.hole_clearance = 0;
    r.edge_clearance = 0;
    return r;
}

std::vector<std::vector<std::string>> names(const Board& b) {
    std::vector<std::vector<std::string>> out;
    for (const auto& l : b.copper_layers) out.push_back({l});
    return out;
}

std::size_t count(const DrcResult& r, const std::string& type) {
    return static_cast<std::size_t>(std::count_if(r.violations.begin(), r.violations.end(), [&](const Violation& v) { return v.type == type; }));
}

DrcResult check(const Board& b, const Rules& r, bool all = false) {
    DrcOptions o;
    o.threads = 1;
    o.all_track_errors = all;
    return run_drc(b, r, o);
}

// A footprint at (x, y) with the given pads (s-expressions).
std::string fp(const std::string& ref, double x, double y, const std::string& pads, const std::string& extra = "") {
    return "(footprint \"L:" + ref + "\" (layer \"F.Cu\") (at " + std::to_string(x) + " " + std::to_string(y) + ") " + extra +
           " (property \"Reference\" \"" + ref + "\") " + pads + ")";
}

std::string smd(const std::string& num, double x, double y, const std::string& net, double w = 1, double h = 1,
                const std::string& extra = "") {
    return "(pad \"" + num + "\" smd rect (at " + std::to_string(x) + " " + std::to_string(y) + ") (size " + std::to_string(w) + " " +
           std::to_string(h) + ") (layers \"F.Cu\")" + (net.empty() ? std::string() : " (net \"" + net + "\")") + " " + extra +
           " (uuid \"" + num + "-" + net + "-" + std::to_string(x) + "\"))";
}

std::string pth(const std::string& num, double x, double y, const std::string& net, double size, double drill,
                const std::string& extra = "") {
    return "(pad \"" + num + "\" thru_hole circle (at " + std::to_string(x) + " " + std::to_string(y) + ") (size " +
           std::to_string(size) + " " + std::to_string(size) + ") (drill " + std::to_string(drill) + ") (layers \"*.Cu\")" +
           (net.empty() ? std::string() : " (net \"" + net + "\")") + " " + extra + ")";
}

}  // namespace

TEST_CASE("pads against tracks: clearance, shorts, nets", "[drc][pads]") {
    Pcb p;
    p.raw(fp("R1", 0, 0, smd("1", 0, 0, "GND") + smd("2", 5, 0, "")));
    p.segment(-2, 0.65, 2, 0.65, 0.2, "F.Cu", "+5V", "t-near");   // 0.05 from pad 1: clearance
    p.segment(4.8, -2, 4.8, 2, 0.2, "F.Cu", "", "t-nonet");        // through the no-net pad: no-net vs no-net
    p.segment(0, -0.4, 0, -2, 0.2, "F.Cu", "GND", "t-same");       // into its own net's pad
    Board b = read_board(p.str());
    DrcResult r = check(b, rules0());
    CHECK(count(r, vt::kClearance) == 1);
    CHECK(count(r, vt::kShorting) == 0);
    REQUIRE(!r.violations.empty());
    const Violation& v = r.violations[0];
    CHECK(v.actual == Approx(50000).margin(1));
    CHECK(v.layer == 0);
    bool has_pad = std::any_of(v.items.begin(), v.items.end(), [](const ItemRef& i) { return i.kind == ItemKind::Pad; });
    CHECK(has_pad);
    CHECK_THAT(describe(b, v), ContainsSubstring("R1 pad 1 GND"));

    // A track over a pad of another net takes the pad's net (KiCad's net propagation)...
    Pcb prop;
    prop.raw(fp("R1", 0, 0, smd("1", 0, 0, "GND")));
    prop.segment(-2, 0, 2, 0, 0.2, "F.Cu", "+5V", "00-track");
    Board pb = read_board(prop.str());
    CHECK(check(pb, rules0()).violations.empty());
    CHECK(compute_connectivity(pb).track_net[0] == pb.net_id("GND"));
    // ...unless it also touches a pad of a third net: then a short (KiCad 10.0.8, whatever
    // the uuids).
    auto crossing = [](const std::string& pad_net, const std::string& uuid) {
        Pcb s;
        s.raw(fp("R1", 0, 0, smd("1", 0, 0, pad_net) + smd("2", 3, 0, "SIG")));
        s.segment(-2, 0, 4, 0, 0.2, "F.Cu", "+5V", uuid);
        return check(read_board(s.str()), rules0());
    };
    DrcResult rs = crossing("GND", "00-track");     // "00-track" < "1-GND-...": the pad decides
    CHECK(count(rs, vt::kShorting) == 2);
    // With the other pad without a net, the track takes SIG; over the no-net pad it is a short
    // too, whichever uuid is larger: KiCad's track test treats "no net" as a net of its own
    // (checked with kicad-cli 10.0.8 by tools/parity_fuzz.py; an earlier model made it a
    // clearance finding when the pad's uuid was the larger).
    DrcResult rt = crossing("", "00-track");
    CHECK(count(rt, vt::kShorting) == 1);
    CHECK(count(rt, vt::kClearance) == 0);
    DrcResult ru = crossing("", "zz-track");
    CHECK(count(ru, vt::kShorting) == 1);
}

TEST_CASE("pads against pads: nets, logical pads, net ties", "[drc][pads]") {
    Pcb p;
    // Two pads of other nets 0.1 mm apart; no-net pads are checked against each other too.
    p.raw(fp("R1", 0, 0, smd("1", 0, 0, "GND") + smd("2", 1.1, 0, "+5V")));
    p.raw(fp("R2", 0, 10, smd("1", 0, 0, "") + smd("2", 1.1, 0, "")));
    p.raw(fp("R3", 0, 20, smd("1", 0, 0, "GND") + smd("2", 1.1, 0, "GND")));
    // Overlapping pads of other nets: a short; one without a net: a clearance violation.
    p.raw(fp("R4", 0, 30, smd("1", 0, 0, "GND") + smd("2", 0.5, 0, "+5V")));
    p.raw(fp("R5", 0, 40, smd("1", 0, 0, "GND") + smd("2", 0.5, 0, "")));
    Board b = read_board(p.str());
    DrcResult r = check(b, rules0());
    CHECK(count(r, vt::kClearance) == 3);  // R1, R2, R5
    CHECK(count(r, vt::kShorting) == 1);   // R4

    // One logical pad (same number) on two nets: a short, if both are real nets.
    Pcb l;
    l.raw(fp("U1", 0, 0, smd("5", 0, 0, "GND") + smd("5", 1.15, 0, "+5V")));
    l.raw(fp("U2", 0, 10, smd("5", 0, 0, "GND") + smd("5", 1.15, 0, "")));
    l.raw(fp("U3", 0, 20, smd("5", 0, 0, "unconnected-(U3-Pad5)") + smd("5", 1.15, 0, "/x/unconnected-(U3-Pad5b)")));
    l.raw(fp("U4", 0, 30, smd("5", 0, 0, "GND") + smd("5", 9, 0, "+5V")));  // too far apart to be looked at
    DrcResult rl = check(read_board(l.str()), rules0());
    CHECK(count(rl, vt::kShorting) == 1);
    CHECK(rl.violations.size() == 1);
    Rules no_shorts = rules0();
    no_shorts.severities["shorting_items"] = "ignore";
    CHECK(check(read_board(l.str()), no_shorts).violations.empty());

    // Net-tie pads may touch.
    Pcb t;
    t.raw(fp("NT1", 0, 0, smd("1", 0, 0, "GND") + smd("2", 0.8, 0, "+5V"), "(net_tie_pad_groups \"1,2\")"));
    t.raw(fp("NT2", 0, 10, smd("1", 0, 0, "GND") + smd("2", 0.8, 0, "+5V"), "(net_tie_pad_groups \"1\" \"2\")"));
    DrcResult rt = check(read_board(t.str()), rules0());
    // NT2's pads are in different groups, but KiCad still lets them touch: the collision is
    // where a tie pad of the pad's own net is (DRC_ENGINE::IsNetTieExclusion).
    CHECK(rt.violations.empty());
    Pcb n;
    n.raw(fp("NT3", 0, 0, smd("1", 0, 0, "GND") + smd("2", 0.8, 0, "+5V"), "(net_tie_pad_groups \"\")"));  // not a tie
    CHECK(check(read_board(n.str()), rules0()).violations.size() == 1);
    // A track of the tie's net running into the other tie pad is allowed where its own pad is.
    Pcb e;
    e.raw(fp("NT1", 0, 0, smd("1", 0, 0, "GND") + smd("2", 0.8, 0, "+5V"), "(net_tie_pad_groups \"1,2\")"));
    e.segment(-1, 0, 0.35, 0, 0.2, "F.Cu", "GND", "trk");
    CHECK(check(read_board(e.str()), rules0()).violations.empty());
}

TEST_CASE("pad clearance overrides beat rules, floored by the board minimum", "[drc][pads]") {
    Rules r = rules0();
    r.min_clearance = 100000;
    Pcb p;
    p.raw(fp("R1", 0, 0, smd("1", 0, 0, "GND", 1, 1, "(clearance 0.5)")));
    p.segment(-2, 0.9, 2, 0.9, 0.2, "F.Cu", "+5V");  // 0.3 from the pad: fine by the net class, not by the pad
    p.raw(fp("R2", 0, 10, smd("1", 0, 0, "GND")) );
    p.segment(-2, 10.9, 2, 10.9, 0.2, "F.Cu", "+5V");
    p.raw(fp("R3", 0, 20, smd("1", 0, 0, "GND"), "(clearance 0.4)"));  // the footprint's override
    p.segment(-2, 20.9, 2, 20.9, 0.2, "F.Cu", "+5V");
    p.raw(fp("R4", 0, 30, smd("1", 0, 0, "GND", 1, 1, "(clearance 0.01)")));  // floored at 0.1
    p.segment(-2, 30.65, 2, 30.65, 0.2, "F.Cu", "+5V");                        // 0.05 apart
    Board b = read_board(p.str());
    // A custom rule relaxing everything: the overrides still win.
    r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1) (rule all (constraint clearance (min 0.01mm)))", names(b)));
    DrcResult res = check(b, r);
    REQUIRE(res.violations.size() == 3);
    CHECK(res.violations[0].required == Approx(500000));
    CHECK(res.violations[1].required == Approx(400000));
    CHECK(res.violations[2].required == Approx(100000));
}

TEST_CASE("holes of pads: plated and not, against tracks, vias and pads", "[drc][pads]") {
    Rules r = rules0();
    r.hole_clearance = 250000;
    Pcb p(true, 2);
    // A non-plated hole whose drill takes the whole pad has no copper: only its hole counts.
    p.raw(fp("H1", 0, 0, "(pad \"\" np_thru_hole circle (at 0 0) (size 1 1) (drill 1) (layers \"*.Cu\") (uuid \"np\"))"));
    p.segment(-2, 0.7, 2, 0.7, 0.2, "In1.Cu", "GND", "t1");  // 0.1 from the hole edge
    // A plated pad's hole near another pad (0.3 from its copper, 0.2 short of its hole)
    p.raw(fp("J1", 0, 10, pth("1", 0, 0, "GND", 1.6, 0.8) + pth("2", 1.9, 0, "+5V", 1.0, 0.5)));
    Board b = read_board(p.str());
    DrcResult res = check(b, r);
    CHECK(count(res, vt::kHoleClearance) >= 1);
    CHECK(count(res, vt::kClearance) == 0);

    // Pad copper against a pad hole needs a clearance to keep (KiCad's pad test).
    Rules none = rules0();
    none.clearance = 0;
    none.min_clearance = 0;
    Pcb q;
    q.raw(fp("J1", 0, 0, pth("1", 0, 0, "GND", 1.6, 0.8) + smd("2", 0.9, 0, "+5V", 0.4, 0.4)));
    CHECK(count(check(read_board(q.str()), none), vt::kHoleClearance) == 0);
    // ...and a pad's copper never against its own logical pad's hole.
    Pcb same;
    same.raw(fp("J1", 0, 0, pth("1", 0, 0, "GND", 1.6, 0.8) + smd("1", 0.9, 0, "+5V", 0.4, 0.4)));
    Rules hc = rules0();
    hc.hole_clearance = 300000;
    CHECK(count(check(read_board(same.str()), hc), vt::kHoleClearance) == 0);
}

TEST_CASE("pads and the board outline", "[drc][pads]") {
    Rules r = rules0();
    r.edge_clearance = 500000;
    Pcb p;
    p.edge_rect(0, 0, 50, 50);
    p.raw(fp("A", 2, 0.3, smd("1", 0, 0, "GND")));                                                    // 0.3 - 0.5 inside: too close
    p.raw(fp("B", 10, 0.3, "(pad \"1\" connect rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net \"GND\"))"));  // connectors may
    p.raw(fp("C", 20, 0.3, "(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (property pad_prop_castellated) (net \"GND\"))"));
    // A non-plated slot is outline: copper keeps the edge clearance from it.
    p.raw(fp("D", 30, 20, "(pad \"\" np_thru_hole oval (at 0 0) (size 1 2) (drill oval 1 2) (layers \"*.Cu\"))"));
    p.segment(30.9, 15, 30.9, 25, 0.2, "F.Cu", "GND", "near-slot");                                // 0.3 from the slot
    Board b = read_board(p.str());
    DrcResult res = check(b, r);
    CHECK(count(res, vt::kEdgeClearance) == 2);
    bool slot = false;
    for (const auto& v : res.violations)
        for (const auto& i : v.items) slot = slot || (i.kind == ItemKind::Pad && b.pads[static_cast<std::size_t>(i.index)].attr == PadAttr::NPTH);
    CHECK(slot);

    // A track may leave the board through a castellated pad's hole.
    Pcb c;
    c.edge_rect(0, 0, 50, 50);
    c.raw(fp("C", 20, 0, "(pad \"1\" thru_hole circle (at 0 0) (size 1.5 1.5) (drill 1) (layers \"*.Cu\") (property pad_prop_castellated) (net \"GND\"))"));
    c.segment(20, 3, 20, 0, 0.2, "F.Cu", "GND");
    CHECK(count(check(read_board(c.str()), r), vt::kEdgeClearance) == 0);
}

TEST_CASE("vias and pads lose their pad on unconnected layers", "[drc][pads][connectivity]") {
    Rules r = rules0();
    // A through via 0.8/0.4 on four layers, connected on F.Cu only; a track on In1.Cu 0.55 from
    // its centre: 0.05 from the pad, 0.25 from the bare hole (0.2 required).
    auto board = [](const std::string& via_extra, const std::string& in1 = "") {
        Pcb p(true, 2);
        p.raw("(via (at 0 0) (size 0.8) (drill 0.4) (layers \"F.Cu\" \"B.Cu\") " + via_extra + " (net 1) (uuid \"v\"))");
        p.segment(0, 0, 5, 0, 0.2, "F.Cu", "GND", "t-gnd");
        p.segment(-3, 0.55, 3, 0.55, 0.2, "In1.Cu", "+5V", "t-other");
        if (!in1.empty()) p.raw(in1);
        return read_board(p.str());
    };
    Board keep = board("");
    DrcResult rk = check(keep, r);
    REQUIRE(rk.violations.size() == 1);
    CHECK(rk.violations[0].gap == Approx(50000).margin(1));
    Board removed = board("(remove_unused_layers yes)");
    Connectivity f = compute_connectivity(removed);
    CHECK(f.via[0] == 0b0001u);
    CHECK(check(removed, r).violations.empty());
    // Kept on its start and end layers; forced by a zone connection; connected on In1.Cu by a track.
    CHECK(compute_connectivity(board("(remove_unused_layers yes) (keep_end_layers yes)")).via[0] == 0b1001u);
    CHECK(compute_connectivity(board("(remove_unused_layers yes) (zone_layer_connections \"In2.Cu\")")).via[0] == 0b0101u);
    CHECK(compute_connectivity(board("(remove_unused_layers yes)", "(segment (start 0 0) (end 0 -3) (width 0.2) (layer \"In2.Cu\") (net 1))"))
              .via[0] == 0b0101u);
    // A via connected to another via counts on every layer that one spans.
    CHECK(compute_connectivity(board("(remove_unused_layers yes)", "(via (at 0.3 0) (size 0.8) (drill 0.4) (layers \"F.Cu\" \"B.Cu\") (net 1))"))
              .via[0] == 0b1111u);
    CHECK(compute_connectivity(board("(start_end_only yes)")).via[0] == 0b1001u);

    // Plated pads the same way, and a pad doesn't connect within its footprint.
    Pcb p(true, 2);
    p.raw(fp("J1", 0, 0, pth("1", 0, 0, "GND", 1.6, 0.8, "(remove_unused_layers yes)") + smd("2", 0.5, 0, "GND", 0.5, 0.5)));
    p.raw(fp("J2", 10, 0, pth("1", 0, 0, "GND", 1.6, 0.8, "(remove_unused_layers yes) (keep_end_layers yes)")));
    p.raw(fp("J3", 20, 0, pth("1", 0, 0, "GND", 1.6, 0.8, "(remove_unused_layers yes)") + pth("2", 30, 0, "GND", 1.6, 0.8)));
    p.segment(20, 0, 20, 3, 0.2, "In1.Cu", "GND");
    p.raw(fp("H", 40, 0, "(pad \"\" np_thru_hole circle (at 0 0) (size 1.2 1.2) (drill 0.8) (layers \"*.Cu\"))" +
                         std::string("(pad \"\" np_thru_hole oval (at 3 0) (size 1 2) (drill oval 1 2) (layers \"*.Cu\"))") +
                         "(pad \"\" np_thru_hole oval (at 6 0) (size 1 2) (drill 1) (layers \"*.Cu\"))"));
    Board pb = read_board(p.str());
    Connectivity pf = compute_connectivity(pb);
    CHECK(pf.pad[0] == 0);       // J1 pad 1: its SMD neighbour is in the same footprint
    CHECK(pf.pad[1] == 1u);      // the SMD pad itself
    CHECK(pf.pad[2] == 0b1001u); // J2: outer layers kept
    CHECK(pf.pad[3] == 0b0010u); // J3 pad 1: the track on In1.Cu
    CHECK(pf.pad[4] == 0b1111u);
    CHECK(pf.pad[5] == 0b1111u); // a ring around the hole: copper
    CHECK(pf.pad[6] == 0);       // the slot takes the whole pad
    CHECK(pf.pad[7] == 0b1111u); // a round drill in an oval pad leaves copper
}

TEST_CASE("free pads take the net of the track touching them", "[drc][pads][connectivity]") {
    auto board = [](const std::string& tracks) {
        Pcb p;
        p.raw(fp("U1", 0, 0, "(pad \"1\" thru_hole circle (at 0 0) (size 1.5 1.5) (drill 0.8) (layers \"*.Cu\") "
                             "(net \"unconnected-(U1-Pad1)\") (pintype \"free\"))"));
        p.raw(tracks);
        return read_board(p.str());
    };
    Board one = board("(segment (start 0 0) (end 3 0) (width 0.2) (layer \"F.Cu\") (net 1))");
    Connectivity c1 = compute_connectivity(one);
    CHECK(c1.free_pad_net[0] == c1.track_net[0]);
    CHECK(check(one, rules0()).violations.empty());
    // Two nets touching it, both held by pads elsewhere (so neither track changes its net):
    // KiCad lets whichever track it meets first through; HyperDRC can't tell which, and reports both.
    Board two = board("(segment (start 0 0) (end 3 0) (width 0.2) (layer \"F.Cu\") (net 1)) "
                      "(segment (start 0 0) (end 0 3) (width 0.2) (layer \"B.Cu\") (net 2)) " +
                      fp("A", 3, 0, smd("1", 0, 0, "GND")) + fp("B", 0, 3, "(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"B.Cu\") (net \"+5V\"))"));
    CHECK(compute_connectivity(two).free_pad_net[0] == -1);
    CHECK(check(two, rules0()).violations.size() == 2);
    // A second track of the pad's new net is exempt only where it overlaps the pad, as the
    // first does. Touching it (a gap of exactly 0) or 0.6 nm off, it isn't connected in KiCad
    // and is a short (kicad-cli, KiCad 10.0.8; tests/kicad pad_rules P15, P16).
    const std::string first = "(segment (start 0 0) (end 3 0) (width 0.2) (layer \"F.Cu\") (net 1)) ";
    for (const auto& [start, end, shorts] : {std::tuple{"0.5 0.6", "1.1 1.4", 0u}, std::tuple{"0.51 0.68", "1.11 1.48", 1u},
                                             std::tuple{"0.510001 0.68", "1.110001 1.48", 1u}}) {
        Board b = board(first + "(segment (start " + start + ") (end " + end + ") (width 0.2) (layer \"F.Cu\") (net 1))");
        std::size_t n = 0;
        for (const auto& v : check(b, rules0()).violations) n += v.type == std::string(vt::kShorting);
        CHECK(n == shorts);
    }
    CHECK(short_net_name("/a/b/c") == "c");
}

TEST_CASE("a tie within a nanometre on turned copper is decided as KiCad's integers decide it", "[drc][connectivity]") {
    // parity_fuzz seed 561, with ties allowed on turned geometry: a track ending 0.0116 nm off a
    // round pad of another net by the exact distance. KiCad's nearest point, rounded to whole
    // nm, puts it inside (kicad_int.hpp), so KiCad joins it to the pad and it takes the pad's
    // net: nothing to report. 1 um further out it is a clearance violation (kicad-cli, 10.0.8).
    for (const auto& [start, end, found] : {std::tuple{"44.176618 44.691586", "44.132224 44.858431", 0u},
                                            std::tuple{"44.175652 44.691329", "44.131258 44.858174", 1u}}) {
        Pcb p;
        p.raw(fp("P28", 45, 45, "(pad \"1\" thru_hole circle (at 0 0) (size 1.5 1.5) (drill 0.5) (layers \"*.Cu\") (net \"GND\"))"));
        p.raw(std::string("(segment (start ") + start + ") (end " + end + ") (width 0.25) (layer \"F.Cu\") (net 2))");
        Board b = read_board(p.str());
        const DrcResult r = check(b, rules0());
        CHECK(r.violations.size() == found);
        CHECK(count(r, vt::kShorting) == 0);
    }
    CHECK(short_net_name("plain") == "plain");
}

TEST_CASE("custom rules see pads", "[drc][pads]") {
    Pcb p;
    p.raw(fp("R1", 0, 0, smd("1", 0, 0, "GND")));
    p.raw(fp("R2", 0, 10, smd("1", 0, 0, "GND")));
    p.segment(-2, 0.9, 2, 0.9, 0.2, "F.Cu", "+5V");
    p.segment(-2, 10.9, 2, 10.9, 0.2, "F.Cu", "+5V");
    Board b = read_board(p.str());
    Rules r = rules0();
    r.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1) (rule pads (condition \"A.Type == 'Pad' && A.memberOfFootprint('R1')\") (constraint clearance (min 0.5mm)))",
        names(b)));
    DrcResult res = check(b, r);
    REQUIRE(res.violations.size() == 1);
    CHECK(res.violations[0].rule == 0);
    CHECK(b.pads[0].footprint == 0);
}

TEST_CASE("pad holes: hole to hole, co-located, sizes", "[drc][pads][holes]") {
    Rules r = rules0();
    r.hole_to_hole = 500000;
    r.min_drill = 300000;
    Pcb p(true, 2);
    p.raw(fp("H1", 0, 0, pth("1", 0, 0, "GND", 1.2, 0.8) + pth("2", 1.1, 0, "+5V", 1.2, 0.8)));
    p.raw(fp("H2", 10, 0, pth("1", 0, 0, "GND", 1.2, 0.8)));
    p.via(10.85, 0, 0.6, 0.3, "GND");
    // Slots: milled, not drilled, so not hole to hole.
    p.raw(fp("H3", 20, 0, "(pad \"1\" thru_hole oval (at 0 0) (size 1.2 2) (drill oval 0.8 1.6) (layers \"*.Cu\") (net \"GND\"))"
                         "(pad \"2\" thru_hole oval (at 1.1 0) (size 1.2 2) (drill oval 0.8 1.6) (layers \"*.Cu\") (net \"+5V\"))"));
    // Two microvias: laser drilled, not tested against each other.
    p.via(30, 0, 0.3, 0.1, "GND", "F.Cu", "In1.Cu", "micro").via(30.25, 0, 0.3, 0.1, "+5V", "F.Cu", "In1.Cu", "micro");
    // A pad drilled where another is.
    p.raw(fp("H4", 40, 0, pth("1", 0, 0, "GND", 1.6, 1.0) + pth("2", 0, 0, "GND", 1.2, 1.0)));
    // Sizes: a hole and a slot's narrow side too small; an NPTH too big for the custom rule.
    p.raw(fp("S1", 50, 0, pth("1", 0, 0, "GND", 0.8, 0.25) +
                         "(pad \"2\" thru_hole oval (at 3 0) (size 1 2) (drill oval 0.25 1.5) (layers \"*.Cu\") (net \"GND\"))"
                         "(pad \"\" np_thru_hole circle (at 6 0) (size 3 3) (drill 3) (layers \"*.Cu\"))"));
    Board b = read_board(p.str());
    r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1) (rule big (condition \"A.Type == 'Pad'\") (constraint hole_size (max 2.5mm)))", names(b)));
    DrcResult res = check(b, r);
    CHECK(count(res, vt::kHoleToHole) == 2);       // H1's pads, H2 and the via
    CHECK(count(res, vt::kHolesColocated) == 1);   // H4
    CHECK(count(res, vt::kDrill) == 3);
    for (const auto& v : res.violations)
        if (v.type == std::string(vt::kDrill) && v.required == Approx(2500000)) CHECK(v.actual == Approx(3000000));
}

TEST_CASE("a maximum annular width also applies to pads with the same number", "[drc][pads][holes]") {
    const auto offset = [](int x, int number) {
        return "(pad " + std::to_string(number) + " thru_hole circle (at " + std::to_string(x) +
               R"( 0) (size 1.6 1.6) (drill 0.8 (offset 0.3 0)) (layers "*.Cu") (net "GND")))";
    };
    Pcb p;
    p.raw(fp("J1", 0, 0, offset(0, 1) + offset(4, 1)));
    p.raw(fp("J2", 10, 0, offset(0, 1) + offset(4, 2)));
    p.raw(fp("J3", 20, 0, offset(0, 1)));
    p.raw(fp("J4", 30, 0, offset(0, 1) + offset(0, 1)));
    const Board b = read_board(p.str());
    for (bool minimum : {false, true}) {
        Rules r = rules0();
        r.min_annular = 0;
        const std::string bounds = minimum ? "(min 0.02mm) (max 0.05mm)" : "(max 0.05mm)";
        r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1) (rule ring (constraint annular_width " + bounds + "))", names(b)));
        std::vector<int> flagged;
        for (const auto& v : check(b, r).violations) {
            if (v.type != std::string(vt::kAnnular)) continue;
            const int index = v.items.at(0).index;
            flagged.push_back(index);
            CHECK(v.actual == (index < 5 ? 96148 : 0));
            CHECK(v.required == (index < 5 ? 50000 : 20000));
        }
        std::sort(flagged.begin(), flagged.end());
        CHECK(flagged == (minimum ? std::vector<int>{0, 1, 2, 3, 4, 5, 6} : std::vector<int>{0, 1, 2, 3, 4}));
    }
}

TEST_CASE("the annular width reaches the combined outline of offset round pads", "[drc][pads][holes]") {
    Pcb p;
    p.raw(fp("J5", 40, 0,
             R"((pad 1 thru_hole circle (at 0 0) (size 1.6 1.6) (drill 0.8 (offset 0.3 0)) (layers "*.Cu") (net "GND")))"
             R"((pad 1 thru_hole circle (at 1.2 0) (size 1.6 1.6) (drill 0.8 (offset 0.3 0)) (layers "*.Cu") (net "GND")))"));
    const Board b = read_board(p.str());
    REQUIRE(b.pads.size() == 2);
    // KiCad 10.0.9 reports each width at a maximum 1 nm lower, and accepts equality.
    CHECK(combined_pad_annulus(b.pads[0], 0, {&b.pads[1]}, 5000) == 96148);
    CHECK(combined_pad_annulus(b.pads[1], 0, {&b.pads[0]}, 5000) == 206499);
    Rules r = rules0();
    r.min_annular = 0;
    r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1) (rule overlap (constraint annular_width (max 0.18mm)))", names(b)));
    const auto result = check(b, r);
    REQUIRE(count(result, vt::kAnnular) == 1);
    for (const auto& v : result.violations) {
        if (v.type != std::string(vt::kAnnular)) continue;
        CHECK(v.items.at(0).index == 1);
        CHECK(v.actual == 206499);
        CHECK(v.required == 180000);
    }
    Pad other = b.pads[1];
    other.at.x = 5e8;
    CHECK_FALSE(combined_pad_annulus(b.pads[0], 0, {&other}, 5000));
    other = b.pads[1];
    other.copper[0].kind = PadShapeKind::Custom;
    CHECK_FALSE(combined_pad_annulus(other, 0, {&b.pads[0]}, 5000));
    CHECK_FALSE(combined_pad_annulus(b.pads[0], 0, {&other}, 5000));
}

TEST_CASE("minimum annular width still applies when the pad diameter determines the ring", "[drc][pads][holes]") {
    Pcb p;
    p.raw(fp("J8", 0, 0, pth("1", 0, 0, "GND", 1.6, 0.8) + pth("1", 1.4, 0, "GND", 1.6, 0.8)));
    const Board b = read_board(p.str());
    Rules r = rules0();
    r.min_annular = 400000;
    CHECK(count(check(b, r), vt::kAnnular) == 0);
    r.min_annular = 401000;
    const auto result = check(b, r);
    CHECK(count(result, vt::kAnnular) == 2);
    for (const auto& v : result.violations)
        if (v.type == std::string(vt::kAnnular)) CHECK(v.actual == 400000);
}

TEST_CASE("a distant rectangle does not change the ring of two overlapping pads", "[drc][pads][holes]") {
    Pcb p;
    p.raw(fp("A1", 0, 15,
             R"((pad 4 thru_hole circle (at 9 0) (size 1.6 1.6) (drill 0.8 (offset 0.3 0)) (layers "*.Cu") (net "GND")))"
             R"((pad 4 thru_hole circle (at 10.2 0) (size 1.6 1.6) (drill 0.8 (offset 0.3 0)) (layers "*.Cu") (net "GND")))"
             R"((pad 4 thru_hole rect (at 18 0) (size 1.6 1.6) (drill 0.8 (offset 0.3 0)) (layers "*.Cu") (net "GND")))"));
    const Board b = read_board(p.str());
    REQUIRE(b.pads.size() == 3);
    for (const std::string minimum : {"", "(min 0.02mm)"}) {
        for (const std::string maximum : {"0.098", "0.18"}) {
            Rules r = rules0();
            r.min_annular = 0;
            const auto text = "(version 1) (rule test (constraint annular_width " + minimum + " (max " + maximum + "mm)))";
            r.custom = std::make_shared<RuleFile>(parse_rule_file(text, names(b)));
            const auto result = check(b, r);
            CHECK(result.annular_widths_unchecked == 0);
            CHECK(count(result, vt::kAnnular) == (maximum == "0.098" ? 2 : 1));
            for (const auto& v : result.violations) {
                if (v.type != std::string(vt::kAnnular)) continue;
                CHECK(v.items.at(0).index != 0);
                CHECK(v.actual == (v.items.at(0).index == 1 ? 206499 : 100000));
            }
        }
    }
}

TEST_CASE("round the size of an odd pad before turning its annular ring", "[drc][pads][holes]") {
    // annular_odd. The offsets and the drill also have to turn about the same point.
    const auto ring = [](const std::string& shape, const std::string& extra, int width) {
        Pcb p;
        p.raw(fp("J1", 0, 0, "(pad 1 thru_hole " + shape +
                 R"( (at 0 0 43) (size 1.600001 1.899999) (drill 0.531735 (offset -0.205246 -0.021692))
                 (layers "*.Cu") (net "GND") )" + extra + ")"));
        const Board b = read_board(p.str());
        REQUIRE(b.pads.size() == 1);
        CHECK(pad_annulus(b.pads[0], 0, 5000) == width);
        CHECK(combined_pad_annulus(b.pads[0], 0, {}, 5000) == width);
    };
    ring("rect", "", 328887);
    ring("trapezoid", "(rect_delta 0.04 0)", 328887);
    ring("roundrect", "(roundrect_rratio 0.25)", 328888);
    ring("roundrect", "(roundrect_rratio 0.25) (chamfer_ratio 0.35) (chamfer top_left bottom_right)", 328888);
}

TEST_CASE("combined pad outlines clip rounded corners and keep chamfers", "[drc][pads][holes]") {
    // KiCad 10.0.9 accepts these maxima and reports each ring 1 nm below.
    for (const bool chamfer : {false, true}) {
        const std::string corner = chamfer ? "(roundrect_rratio 0.25) (chamfer_ratio 0.17) (chamfer top_left)" : "(roundrect_rratio 0.3)";
        Pcb p;
        p.raw(fp("J5", 40, 0, pth("1", 0, 0, "GND", 0.5, 0.2) +
                 R"((pad 1 smd roundrect (at 0.6 0.6) (size 2 2) (layers "F.Cu") (net "GND") )" + corner + ")"));
        const Board b = read_board(p.str());
        REQUIRE(b.pads.size() == 2);
        CHECK(combined_pad_annulus(b.pads[0], 0, {&b.pads[1]}, 5000) == (chamfer ? 225269 : 219577));
    }
}

TEST_CASE("coincident drills remove both annular rings in chamfered pads", "[drc][pads][holes]") {
    // RoyalBlue54L-Feather, J2. The third pad overlaps both.
    Pcb p;
    const std::string pad = R"((pad 1 thru_hole roundrect (at 0 0) (size 1.7 1.7) (drill 1)
        (layers "*.Cu") (roundrect_rratio 0) (chamfer_ratio 0.25) (chamfer top_left) (net "GND")))";
    p.raw(fp("J2", 0, 0, pad + pad +
             R"((pad 1 thru_hole rect (at 0 -1.27) (size 1.7 1.7) (drill 1) (layers "*.Cu") (net "GND")))"));
    const Board b = read_board(p.str());
    REQUIRE(b.pads.size() == 3);
    Rules r = rules0();
    r.min_annular = 50000;
    const auto result = check(b, r);
    CHECK(result.annular_widths_unchecked == 0);
    CHECK(count(result, vt::kAnnular) == 2);
    for (const auto& v : result.violations)
        if (v.type == std::string(vt::kAnnular)) CHECK(v.actual == 0);
}

TEST_CASE("the front layer decides overlap but the combined ring includes back pads", "[drc][pads][holes]") {
    for (bool back : {false, true}) {
        for (bool offset : {false, true}) {
            Pcb p;
            const std::string drill = offset ? "0.8 (offset 0.3 0)" : "0.8";
            const std::string layer = back ? "B.Cu" : "F.Cu";
            p.raw(fp("J", 0, 0,
                     "(pad 1 thru_hole circle (at 0 0) (size 1.6 1.6) (drill " + drill + R"() (layers "*.Cu") (net "GND")))" +
                     "(pad 1 smd rect (at 0 0) (size 2.4 2.4) (layers " + layer + R"() (net "GND")))"));
            const Board b = read_board(p.str());
            Rules r = rules0();
            r.min_annular = 0;
            r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1) (rule ring (constraint annular_width (max 0.5mm)))", names(b)));
            const auto result = check(b, r);
            CHECK(result.annular_widths_unchecked == 0);
            CHECK(count(result, vt::kAnnular) == (back && !offset ? 0 : 1));
            for (const auto& v : result.violations)
                if (v.type == std::string(vt::kAnnular)) CHECK(v.actual == 800000);
        }
    }
}

TEST_CASE("combined pad rings measure oval copper with round drills and slots", "[drc][pads][holes]") {
    for (const bool slot : {false, true}) {
        const auto pad = [slot](bool second) {
            const std::string shape = slot || second ? "oval" : "circle";
            return "(pad 4 thru_hole " + shape + " (at " + (second ? "1.2" : "0") + " 0) (size 1.6 " +
                   (slot || second ? "2" : "1.6") + ") (drill " + (slot ? "oval 0.8 1" : "0.8") +
                   R"( (offset 0.3 0)) (layers "*.Cu") (net "GND")))";
        };
        Pcb p;
        p.raw(fp("A1", 9, 15, pad(false) + pad(true)));
        const Board b = read_board(p.str());
        REQUIRE(b.pads.size() == 2);
        CHECK(combined_pad_annulus(b.pads[1], 0, {&b.pads[0]}, 5000) == (slot ? 295392 : 322031));
        Rules r = rules0();
        r.min_annular = 0;
        r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1) (rule ring (constraint annular_width (max 0.18mm)))", names(b)));
        const auto result = check(b, r);
        CHECK(result.annular_widths_unchecked == 0);
        CHECK(count(result, vt::kAnnular) == 1);
    }
}

TEST_CASE("combined pad outlines use slot ends and rounded drill radii", "[drc][pads][holes]") {
    const auto pad = [](const std::string& shape, const std::string& at, const std::string& drill) {
        return "(pad 1 thru_hole " + shape + " (at " + at + " 0) (size 1.6 1.6) (drill " + drill +
               R"( (offset 0.3 0)) (layers "*.Cu") (net "GND")))";
    };
    for (const auto& drill : {"0.8", "0.800001", "oval 0.8 0.6"}) {
        Pcb p;
        p.raw(fp("J", 0, 0, pad("circle", "0", drill) + pad("circle", "1.2", drill)));
        const Board b = read_board(p.str());
        const bool odd = std::string(drill) == "0.800001";
        CHECK(combined_pad_annulus(b.pads[0], 0, {&b.pads[1]}, 5000) == (odd ? 96147 : 96148));
        CHECK(combined_pad_annulus(b.pads[1], 0, {&b.pads[0]}, 5000) == (b.pads[1].oblong ? 264257 : odd ? 206498 : 206499));
    }
    Pcb p;
    p.raw(fp("J10", 0, 0, pad("circle", "0", "0.8") + pad("rect", "1.2", "0.8")));
    const Board b = read_board(p.str());
    CHECK(combined_pad_annulus(b.pads[0], 0, {&b.pads[1]}, 5000) == 96148);
    CHECK(combined_pad_annulus(b.pads[1], 0, {&b.pads[0]}, 5000) == 400000);
}

TEST_CASE("pad annular rings", "[drc][pads][holes]") {
    Rules r = rules0();
    r.min_annular = 150000;
    Pcb p;
    p.raw(fp("A1", 0, 0,
             pth("1", 0, 0, "GND", 1.0, 0.8) +                                                        // 0.1
             "(pad \"2\" thru_hole rect (at 3 0) (size 1.6 1.0) (drill 0.8) (layers \"*.Cu\") (net \"GND\"))" +  // 0.1 on the narrow side
             "(pad \"3\" thru_hole oval (at 6 0 30) (size 2 1.1) (drill 0.8) (layers \"*.Cu\") (net \"GND\"))" + // 0.15: fine
             "(pad \"4\" thru_hole circle (at 9 0) (size 1.6 1.6) (drill 0.8 (offset 0.3 0)) (layers \"*.Cu\") (net \"GND\"))" +  // 0.1
             "(pad \"5\" thru_hole custom (at 12 0) (size 1 1) (drill 0.6) (layers \"*.Cu\") (net \"GND\") (options (anchor circle))"
             " (primitives (gr_poly (pts (xy 0 -0.4) (xy 1.2 -0.4) (xy 1.2 0.4) (xy 0 0.4)) (width 0) (fill yes))))" +  // 0.2: fine
             "(pad \"6\" thru_hole custom (at 15 0) (size 0.8 0.8) (drill 0.6) (layers \"*.Cu\") (net \"GND\") (options (anchor circle))"
             " (primitives (gr_circle (center 5 0) (end 5.2 0) (width 0) (fill yes))))" +             // 0.1 around the hole
             "(pad \"7\" thru_hole roundrect (at 18 0) (size 1 1) (drill 0.6) (layers \"*.Cu\") (net \"GND\")"
             " (chamfer_ratio 0.4) (chamfer top_left))"));                                            // measured: the cut corner
    // Same-number pads: one sharing the hole leaves no ring; one beside a round pad doesn't matter.
    p.raw(fp("A2", 0, 10, pth("1", 0, 0, "GND", 1.6, 1.0) + pth("1", 0, 0, "GND", 1.2, 1.0) +
                          pth("2", 3, 0, "GND", 1.6, 0.8) + "(pad \"2\" smd rect (at 3.6 0) (size 0.6 0.6) (layers \"F.Cu\") (net \"GND\"))" +
                          "(pad \"3\" thru_hole rect (at 6 0) (size 1.0 1.6) (drill 0.8) (layers \"*.Cu\") (net \"GND\"))" +
                          "(pad \"3\" smd rect (at 6 0.5) (size 0.6 0.6) (layers \"F.Cu\") (net \"GND\"))"));
    Board b = read_board(p.str());
    DrcResult res = check(b, r);
    std::vector<std::string> flagged;
    for (const auto& v : res.violations)
        if (v.type == std::string(vt::kAnnular)) {
            const Pad& pad = b.pads[static_cast<std::size_t>(v.items[0].index)];
            flagged.push_back(b.footprints[static_cast<std::size_t>(pad.footprint)].reference + "-" + pad.number);
            if (pad.number == "4") CHECK(v.actual == 96148);  // KiCad 10.0.9 TransformShapeToPolygon(ERROR_INSIDE): 0.0961 mm
        }
    std::sort(flagged.begin(), flagged.end());
    CHECK(flagged == std::vector<std::string>{"A1-1", "A1-2", "A1-4", "A1-6", "A1-7", "A2-1", "A2-1", "A2-3"});
}

TEST_CASE("pad_annulus matches KiCad 10.0.9 slow-path integer arithmetic", "[drc][pads][holes]") {
    Pcb p;
    p.raw(fp("T1", 35, 15,
             "(pad \"1\" thru_hole trapezoid (at 0 0 103.2) (size 1 0.7) (drill 0.2) (rect_delta 0 0.2) (layers \"*.Cu\") (net \"GND\"))",
             ""));
    p.raw(fp("T2", 20, 10,
             "(pad \"1\" thru_hole rect (at 0 0 37.5) (size 1.0 0.8) (drill oval 0.6 0.3 (offset 0.05 0.02)) (layers \"*.Cu\") (net \"GND\"))"));
    p.raw(fp("T3", 30, 10,
             "(pad \"1\" thru_hole trapezoid (at 0 0 103.2) (size 1.0 0.7) (drill oval 0.5 0.2) (rect_delta 0 0.2) (layers \"*.Cu\") (net \"GND\"))"));
    p.raw(fp("T4", 40, 10,
             "(pad \"1\" thru_hole rect (at 0 0) (size 0.5 1.0) (drill 0.4 (offset 0.15 0)) (layers \"*.Cu\") (net \"GND\"))"));
    p.raw(fp("T5", 50, 10,
             "(pad \"1\" thru_hole rect (at 0 0) (size 0.5 0.5) (drill 0.4 (offset 0.3 0)) (layers \"*.Cu\") (net \"GND\"))"));
    p.raw(fp("T6", 60, 10,
             "(pad \"1\" thru_hole rect (at 0 0) (size 0.5 0.5) (drill 0.4 (offset 0.25 0)) (layers \"*.Cu\") (net \"GND\"))"));
    p.raw(fp("T7", 70, 10,
             "(pad \"1\" thru_hole roundrect (at 0 0 17.3) (size 1.0 1.0) (drill 0.2) (roundrect_rratio 0.25) (chamfer_ratio 0.4) (chamfer top_left) (layers \"*.Cu\") (net \"GND\"))"));
    p.raw(fp("T8", 80, 10,
             "(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net \"GND\"))"));
    p.raw(fp("T9", 90, 10,
             "(pad \"1\" thru_hole custom (at 0 0) (size 1 1) (drill 0.4) (layers \"*.Cu\") (net \"GND\") (options (anchor circle)))"));
    // The distant pad does not change the width at the trapezoid.
    p.raw(fp("T10", 10, 30,
             "(pad \"1\" thru_hole trapezoid (at 0 0 103.2) (size 1 0.7) (drill 0.2) (rect_delta 0 0.2) (layers \"*.Cu\") (net \"GND\"))"
             "(pad \"1\" smd rect (at 10 0) (size 1 1) (layers \"F.Cu\") (net \"GND\"))"));
    Board b = read_board(p.str());
    CHECK(pad_annulus(b.pads[0], 0, 5000) == 249999.0);
    CHECK(pad_annulus(b.pads[1], 0, 5000) == 150000.0);
    CHECK(pad_annulus(b.pads[2], 0, 5000).value() == Approx(236533).margin(2));
    CHECK(pad_annulus(b.pads[3], 0, 5000) == 100000.0);  // KiCad overshoots ptB when hole protrudes
    CHECK(pad_annulus(b.pads[4], 0, 5000) == 0.0);       // hole centre outside pad
    CHECK(pad_annulus(b.pads[5], 0, 5000) == 0.0);       // hole centre on pad left edge
    Pad right_edge = b.pads[5];
    right_edge.copper[0].offset.x = -right_edge.copper[0].offset.x;
    CHECK(pad_annulus(right_edge, 0, 5000) == 0.0);      // hole centre on pad right edge
    CHECK(pad_annulus(b.pads[6], 0, 5000).value() == Approx(324264).margin(2));
    CHECK_FALSE(pad_annulus(b.pads[7], 0, 5000).has_value());  // no hole
    CHECK_FALSE(pad_annulus(b.pads[8], 0, 5000).has_value());  // custom pad falls back
    Pad far = b.pads[0];
    far.at.x = 2e9;
    CHECK_FALSE(pad_annulus(far, 0, 5000).has_value());        // position out of KiCad range
    Pad huge = b.pads[0];
    huge.copper[0].size.x = 6e8;
    CHECK_FALSE(pad_annulus(huge, 0, 5000).has_value());       // size out of KiCad range

    Rules r = rules0();
    r.min_annular = 250000;
    const DrcResult res = check(b, r);
    std::size_t t10_hits = 0;
    for (const auto& v : res.violations)
        if (v.type == std::string(vt::kAnnular) && b.pads[static_cast<std::size_t>(v.items[0].index)].footprint == 9) ++t10_hits;
    CHECK(t10_hits == 1);
}
