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

    // One logical pad (same number) on two nets: a short, if the pad with the lower uuid has a
    // net (in U2 it has none; below, in U5 and U6, the uuids are given).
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
    auto logical = [](const std::string& with_net, const std::string& without) {
        auto pad = [](double x, const std::string& net, const std::string& uuid) {
            return "(pad \"5\" smd rect (at " + std::to_string(x) + " 0) (size 1 1) (layers \"F.Cu\")" + net + " (uuid \"" + uuid + "\"))";
        };
        Pcb u;
        u.raw(fp("U5", 0, 0, pad(0, " (net \"GND\")", with_net) + pad(1.15, "", without)));
        u.raw(fp("U6", 0, 10, pad(0, "", without + "b") + pad(1.15, " (net \"GND\")", with_net + "b")));
        return count(check(read_board(u.str()), rules0()), vt::kShorting);
    };
    CHECK(logical("a", "b") == 2);
    CHECK(logical("b", "a") == 0);
    // KiCad looks 1 mm far, or as far as the largest clearance of the board, whatever its kind.
    auto apart = [](double gap, const std::string& extra = "", const std::string& rule = "") {
        Pcb u;
        u.raw(fp("U7", 0, 0, smd("5", 0, 0, "GND", 1, 1, extra) + smd("5", 1 + gap, 0, "+5V")));
        const Board board = read_board(u.str());
        Rules rules = rules0();
        if (!rule.empty()) rules.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1) (rule x (constraint " + rule + "))", names(board)));
        return count(check(board, rules), vt::kShorting);
    };
    CHECK(apart(0.9) == 1);
    CHECK(apart(0.999999) == 1);
    CHECK(apart(1) == 0);
    CHECK(apart(2.4) == 0);
    CHECK(apart(2.4, "(clearance 2.5)") == 1);
    CHECK(apart(2.4, "", "physical_clearance (min 2.5mm)") == 1);
    CHECK(apart(2.4, "", "physical_hole_clearance (min 2.5mm)") == 1);
    // Not in a net-tie group: its pads may be on more than one net.
    Pcb group;
    group.raw(fp("U9", 0, 0, smd("5", 0, 0, "GND") + smd("5", 1.9, 0, "+5V") + smd("6", 0, 3, "GND"), "(net_tie_pad_groups \"5,6\")"));
    CHECK(check(read_board(group.str()), rules0()).violations.empty());
    // Only neighbours: of two pads on each net, the two in the middle.
    Pcb row;
    row.raw(fp("U8", 0, 0, smd("5", 0, 0, "GND") + smd("5", 1.9, 0, "GND") + smd("5", 3.8, 0, "+5V") + smd("5", 5.7, 0, "+5V")));
    CHECK(count(check(read_board(row.str()), rules0()), vt::kShorting) == 1);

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
            if (pad.number == "4") CHECK(v.actual == Approx(96100).margin(50));  // KiCad's polygon is inside the circle
        }
    std::sort(flagged.begin(), flagged.end());
    CHECK(flagged == std::vector<std::string>{"A1-1", "A1-2", "A1-4", "A1-6", "A1-7", "A2-1", "A2-1", "A2-3"});
}

// Every width here is from kicad-cli 10.0.9's report for the same pad.
TEST_CASE("pad annular rings: KiCad's polygons, and layers that the board does not have", "[drc][pads][holes]") {
    auto width = [](const std::string& pad, const std::string& rule = "annular_width (min 2mm)") {
        Pcb p;
        p.raw(fp("A", 0, 0, pad));
        const Board b = read_board(p.str());
        Rules r = rules0();
        r.min_annular = 0;
        r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1) (rule x " + (rule[0] == '(' ? rule : "(constraint " + rule + ")") + ")", names(b)));
        for (const auto& v : check(b, r).violations)
            if (v.type == std::string(vt::kAnnular)) return v.actual;
        return -1.0;
    };
    auto pad = [](const std::string& shape, const std::string& size, const std::string& drill, const std::string& extra = "") {
        return "(pad \"1\" thru_hole " + shape + " (at 0 0) (size " + size + ") (drill " + drill + ") (layers \"*.Cu\") " + extra + ")";
    };
    const std::string bar = "(options (clearance outline) (anchor circle)) (primitives (gr_poly (pts (xy 0 -0.4) (xy 1.2 -0.4)"
                            " (xy 1.2 0.4) (xy 0 0.4)) (width 0) (fill yes)))";
    CHECK(width(pad("custom", "1 1", "0.6", bar)) == Approx(195700).margin(50));
    // The hole comes out of the copper: KiCad's width is not 0.
    CHECK(width(pad("custom", "0.2 0.2", "0.6 (offset 0.05 0)", bar)) == Approx(103100).margin(50));
    CHECK(width(pad("oval", "2 1", "oval 0.4 1.4 (offset 0.1 0)")) == 0);
    // The copper goes round an empty part. KiCad joins that hole to the outline with a cut, and
    // the cut is a side of the copper too (seed 411 of the parity generator).
    const std::string loop = "(options (clearance outline) (anchor circle)) (primitives (gr_poly (pts (xy 1.3 0.4) (xy -0.8 0.6)"
                             " (xy -0.8 -0.5) (xy -1.3 0.194592) (xy 0.3 -0.89) (xy -0.7 -1.1) (xy -0.59 -0.09)) (width 0.3) (fill no)))";
    CHECK(width(pad("custom", "1 1.59", "0.6", loop)) == Approx(38600).margin(50));
    // A trapezoid that crosses itself keeps its long sides (seed 489).
    CHECK(width(pad("trapezoid", "1.53 0.5", "1", "(rect_delta 0.99 0)")) == Approx(265000).margin(50));
    // In7.Cu is a layer of the padstack, though not of the board: a rule for F.Cu is not for it.
    const std::string in7 = pad("circle", "1 1", "0.5", "(padstack (mode custom) (layer \"In7.Cu\" (shape circle) (size 0.6 0.6) (offset 0.01 0)))");
    CHECK(width(in7) == Approx(37400).margin(50));
    CHECK(width(in7, "(layer \"F.Cu\") (constraint annular_width (min 2mm))") == Approx(250000));
}
