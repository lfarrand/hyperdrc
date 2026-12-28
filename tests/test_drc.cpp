// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <random>
#include <sstream>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/connectivity.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Approx;

namespace {
// Rules with the size checks off and the hole/edge rules small enough not to interfere.
Rules quiet_rules() {
    Rules r;
    r.clearance = 200000;
    r.hole_to_hole = 0;
    r.hole_clearance = 0;
    r.edge_clearance = 0;
    return r;
}

std::size_t count(const DrcResult& r, const std::string& type) {
    return static_cast<std::size_t>(std::count_if(r.violations.begin(), r.violations.end(), [&](const Violation& v) { return v.type == type; }));
}

DrcResult check(const std::string& text, const Rules& r, int threads = 1) {
    Board b = read_board(text);
    DrcOptions o;
    o.threads = threads;
    o.propagate_nets = false;  // these tests are about geometry: keep the nets as written
    return run_drc(b, r, o);
}
}  // namespace

TEST_CASE("item kind names", "[drc]") {
    CHECK(std::string(kind_name(ItemKind::Track)) == "track");
    CHECK(std::string(kind_name(ItemKind::Via)) == "via");
    CHECK(std::string(kind_name(ItemKind::Edge)) == "edge");
    CHECK(std::string(kind_name(ItemKind::Graphic)) == "graphic");
    CHECK(std::string(kind_name(static_cast<ItemKind>(42))) == "?");
}

// Each hole is in the copper of the other via, so the pair has two findings with an actual value
// of 0 at one point. The one that is reported must not depend on the sequence of the file.
TEST_CASE("a hole pair with two equal findings reports the same one in each file sequence", "[drc]") {
    Rules rules = quiet_rules();
    rules.hole_clearance = 200000;
    auto one = [&](Pcb& p) -> Pcb& { return p.via(0, 0, 1.0, 0.6, "GND"); };
    auto two = [&](Pcb& p) -> Pcb& { return p.via(0.2, 0, 0.6, 0.3, "+5V"); };
    Pcb ab, ba;
    two(one(ab));
    one(two(ba));
    DrcOptions o;
    o.all_track_errors = true;
    o.propagate_nets = false;
    std::vector<double> gaps;
    for (const Pcb* p : {&ab, &ba}) {
        DrcResult r = run_drc(read_board(p->str()), rules, o);
        REQUIRE(count(r, "hole_clearance") == 1);
        for (const Violation& v : r.violations) {
            if (v.type != "hole_clearance") continue;
            CHECK(v.actual == 0);
            gaps.push_back(v.gap);
        }
    }
    CHECK(gaps[0] == gaps[1]);
}

TEST_CASE("empty board has no violations", "[drc]") {
    DrcResult r = check(Pcb().str(), quiet_rules());
    CHECK(r.violations.empty());
    CHECK(r.shapes == 0);
}

TEST_CASE("track to track clearance", "[drc]") {
    Rules rules = quiet_rules();
    // 0.25 mm tracks 0.4 mm apart centre to centre: 0.15 mm gap < 0.2 mm.
    Pcb close;
    close.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND").segment(0, 0.4, 10, 0.4, 0.25, "F.Cu", "+5V");
    DrcResult r = check(close.str(), rules);
    REQUIRE(r.violations.size() == 1);
    const Violation& v = r.violations[0];
    CHECK(v.type == vt::kClearance);
    CHECK(v.actual == Approx(150000));
    CHECK(v.required == Approx(200000));
    CHECK(v.layer == 0);
    CHECK(v.pos.y == Approx(200000));
    REQUIRE(v.items.size() == 2);
    CHECK(v.items[0].kind == ItemKind::Track);
    CHECK(v.items[0].index == 0);
    CHECK(v.items[1].index == 1);
    CHECK(r.pairs_tested >= 1);

    // Exactly at clearance is legal (0.45 mm centres, 0.2 mm gap).
    Pcb exact;
    exact.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND").segment(0, 0.45, 10, 0.45, 0.25, "F.Cu", "+5V");
    CHECK(check(exact.str(), rules).violations.empty());

    // Same net never conflicts; different layers never conflict.
    Pcb same;
    same.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND").segment(0, 0.1, 10, 0.1, 0.25, "F.Cu", "GND");
    CHECK(check(same.str(), rules).violations.empty());
    Pcb layers;
    layers.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND").segment(0, 0, 10, 0, 0.25, "B.Cu", "+5V");
    CHECK(check(layers.str(), rules).violations.empty());

    // As in KiCad, two unconnected (no-net) items are the same net; no-net against a net is not.
    Pcb nonet;
    nonet.segment(0, 0, 10, 0, 0.25, "F.Cu", "").segment(0, 0.3, 10, 0.3, 0.25, "F.Cu", "");
    CHECK(check(nonet.str(), rules).violations.empty());
    Pcb mixed;
    mixed.segment(0, 0, 10, 0, 0.25, "F.Cu", "").segment(0, 0.3, 10, 0.3, 0.25, "F.Cu", "GND");
    CHECK(check(mixed.str(), rules).violations.size() == 1);

    // A zero clearance checks nothing, not even overlaps (KiCad's behaviour).
    Rules zero = quiet_rules();
    zero.clearance = 0;
    CHECK(check(mixed.str(), zero).violations.empty());
}

TEST_CASE("distance rules are relaxed by KiCad's DRC epsilon", "[drc]") {
    Rules rules = quiet_rules();
    Pcb within;  // 0.4 um short of the clearance: not a violation
    within.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND").segment(0, 0.3996, 10, 0.3996, 0.2, "F.Cu", "+5V");
    CHECK(check(within.str(), rules).violations.empty());
    Pcb beyond;  // 0.6 um short: a violation
    beyond.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND").segment(0, 0.3994, 10, 0.3994, 0.2, "F.Cu", "+5V");
    CHECK(check(beyond.str(), rules).violations.size() == 1);
    rules.epsilon = 0;
    CHECK(check(within.str(), rules).violations.size() == 1);
}

TEST_CASE("overlapping copper is a short or a crossing", "[drc]") {
    Rules rules = quiet_rules();
    Pcb cross;
    cross.segment(0, 0, 10, 10, 0.2, "F.Cu", "GND").segment(0, 10, 10, 0, 0.2, "F.Cu", "+5V");
    DrcResult rc = check(cross.str(), rules);
    REQUIRE(rc.violations.size() == 1);
    CHECK(rc.violations[0].type == vt::kTracksCrossing);
    CHECK(rc.violations[0].actual == 0);
    CHECK(rc.violations[0].pos.x == Approx(5e6));
    Pcb touch;  // a T junction is a crossing too
    touch.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND").segment(5, 0, 5, 5, 0.2, "F.Cu", "+5V");
    CHECK(check(touch.str(), rules).violations[0].type == vt::kTracksCrossing);
    Pcb overlap;  // parallel, copper overlapping, centre lines apart
    overlap.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND").segment(0, 0.1, 10, 0.1, 0.2, "F.Cu", "+5V");
    DrcResult ro = check(overlap.str(), rules);
    REQUIRE(ro.violations.size() == 1);
    CHECK(ro.violations[0].type == vt::kShorting);
    Rules disabled = rules;
    disabled.severities["shorting_items"] = "ignore";
    CHECK(count(check(overlap.str(), disabled), vt::kClearance) == 1);
    CHECK(count(check(cross.str(), disabled), vt::kTracksCrossing) == 1);
    disabled.severities["clearance"] = "ignore";
    CHECK(check(cross.str(), disabled).violations.empty());
    disabled.severities.clear();
    disabled.severities["clearance"] = "ignore";
    CHECK(count(check(cross.str(), disabled), vt::kTracksCrossing) == 1);
    disabled.severities["hole_clearance"] = "ignore";
    CHECK(check(cross.str(), disabled).violations.empty());
    CHECK(check(overlap.str(), disabled).violations.empty());
    Pcb via;  // a via on another net's track: short, and no separate hole finding for the pair
    via.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND").via(5, 0, 0.6, 0.3, "+5V");
    DrcResult rv = check(via.str(), rules);
    REQUIRE(rv.violations.size() == 1);
    CHECK(rv.violations[0].type == vt::kShorting);
    // With all track errors (kicad-cli --all-track-errors) the pair keeps both findings.
    DrcOptions all;
    all.threads = 1;
    all.all_track_errors = true;
    all.propagate_nets = false;
    DrcResult ra = run_drc(read_board(via.str()), rules, all);
    REQUIRE(ra.violations.size() == 2);
    CHECK(ra.violations[0].type == vt::kHoleClearance);
    CHECK(ra.violations[1].type == vt::kShorting);
}

TEST_CASE("clearance uses the larger of the two net classes and the floor", "[drc]") {
    Pcb p;
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND").segment(0, 1.0, 10, 1.0, 0.2, "F.Cu", "+5V");  // 0.8 mm gap
    Rules rules = quiet_rules();
    CHECK(check(p.str(), rules).violations.empty());
    rules.set_class_clearance("HV", 1000000);
    rules.assignments["+5V"] = {"HV"};
    DrcResult r = check(p.str(), rules);
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].required == Approx(1000000));
    Rules floor = quiet_rules();
    floor.min_clearance = 900000;
    CHECK(check(p.str(), floor).violations.size() == 1);
}

TEST_CASE("via clearance, hole clearance and hole to hole", "[drc]") {
    Rules rules = quiet_rules();
    // Via of another net next to a track: copper clearance.
    Pcb p;
    p.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND").via(5, 0.5, 0.6, 0.3, "+5V");  // gap 0.5-0.125-0.3 = 0.075
    DrcResult r = check(p.str(), rules);
    REQUIRE(count(r, vt::kClearance) == 1);
    CHECK(r.violations[0].actual == Approx(75000));
    CHECK(r.violations[0].layer == 0);
    CHECK(r.violations[0].items[1].kind == ItemKind::Via);

    // Hole clearance: drill edge to other-net copper. 1.0 mm from the track: gap to the hole
    // 1.0 - 0.125 - 0.15 = 0.725 mm.
    Pcb h;
    h.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND").via(5, 1.0, 0.6, 0.3, "+5V");
    Rules hr = quiet_rules();
    hr.hole_clearance = 800000;
    DrcResult hres = check(h.str(), hr);
    CHECK(count(hres, vt::kHoleClearance) == 1);
    CHECK(count(hres, vt::kClearance) == 0);
    // A via's own hole never conflicts with its copper, nor with same-net copper.
    Pcb own;
    own.via(5, 5, 0.6, 0.3, "GND").segment(5, 5, 9, 5, 0.25, "F.Cu", "GND");
    CHECK(check(own.str(), hr).violations.empty());

    // Hole to hole applies across nets and within one net.
    Pcb hh;
    hh.via(0, 0, 0.6, 0.3, "GND").via(0.5, 0, 0.6, 0.3, "GND");  // holes 0.2 mm apart, copper overlaps (same net)
    Rules hhr = quiet_rules();
    hhr.hole_to_hole = 250000;
    DrcResult hhres = check(hh.str(), hhr);
    CHECK(count(hhres, vt::kHoleToHole) == 1);
    CHECK(count(hhres, vt::kClearance) == 0);
    CHECK(hhres.violations[0].layer == -1);  // both span every layer
    hhr.hole_to_hole = 0;
    CHECK(check(hh.str(), hhr).violations.empty());

    // At the limit (the rule less the 500 nm epsilon) nothing is found, and nearer than it is
    // (tests/kicad/hole_spacing_limit). Radii 0.15 mm, so the limit is 0.5995 mm between centres.
    hhr.hole_to_hole = 300000;
    const struct {
        double x, y;
        std::size_t found;
    } limit[] = {{0.5995, 0, 0},
                 {0.599499, 0, 1},
                 {0.372655, 0.469597, 1},     // 5.97 nm nearer, at an angle
                 {-0.513710, -0.309046, 0}};  // 5.96 nm farther
    for (const auto& at : limit) {
        CAPTURE(at.x, at.y);
        Pcb lp;
        lp.via(0, 0, 0.4, 0.3, "GND").via(at.x, at.y, 0.4, 0.3, "GND");
        CHECK(count(check(lp.str(), hhr), vt::kHoleToHole) == at.found);
    }
    hhr.hole_to_hole = 0;

    // Holes at the same place are their own finding, whatever the rule's value, but only when
    // some hole to hole rule above 0 exists: without one KiCad 10.0.8 skips its hole to hole
    // test, co-located holes included (QueryWorstConstraint; tools/parity_fuzz.py found it).
    Pcb co;
    co.via(0, 0, 0.6, 0.3, "GND").via(0.0002, 0, 0.6, 0.3, "GND");
    CHECK(check(co.str(), hhr).violations.empty());
    hhr.hole_to_hole = 1000;
    DrcResult cores = check(co.str(), hhr);
    REQUIRE(cores.violations.size() == 1);
    CHECK(cores.violations[0].type == vt::kHolesColocated);
    hhr.hole_to_hole = 0;

    // A zero hole clearance still catches a hole cutting other-net copper.
    Pcb cut;
    cut.via(0, 0, 0.3, 0.3, "GND").segment(-1, 0.2, 1, 0.2, 0.2, "B.Cu", "+5V");
    Rules cutr = quiet_rules();
    cutr.clearance = 0;
    DrcResult cutres = check(cut.str(), cutr);
    REQUIRE(cutres.violations.size() == 1);
    CHECK(cutres.violations[0].type == vt::kHoleClearance);
    CHECK(cutres.violations[0].layer == 1);
}

TEST_CASE("blind vias only meet copper on the layers they span", "[drc]") {
    Rules rules = quiet_rules();
    Pcb p(true, 2);
    p.via(5, 0, 0.6, 0.3, "+5V", "F.Cu", "In1.Cu", "blind").segment(0, 0, 10, 0, 0.25, "B.Cu", "GND").segment(0, 0, 10, 0, 0.25, "In1.Cu", "GND");
    DrcResult r = check(p.str(), rules);
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].layer == 1);
    CHECK(r.violations[0].type == vt::kShorting);
    // Unmarked, the same via is through-hole, as in KiCad: it meets the B.Cu track too.
    Pcb t(true, 2);
    t.via(5, 0, 0.6, 0.3, "+5V", "F.Cu", "In1.Cu").segment(0, 0, 10, 0, 0.25, "B.Cu", "GND").segment(0, 0, 10, 0, 0.25, "In1.Cu", "GND");
    CHECK(check(t.str(), rules).violations.size() == 2);
}

TEST_CASE("arcs are checked exactly", "[drc]") {
    Rules rules = quiet_rules();
    // A semicircle of radius 2 mm around the origin and a via of another net inside it.
    Pcb p;
    p.arc(2, 0, 0, 2, -2, 0, 0.2, "F.Cu", "GND").via(0, 1.6, 0.4, 0.2, "+5V");
    DrcResult r = check(p.str(), rules);
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].items[0].kind == ItemKind::Track);
    CHECK(r.violations[0].type == vt::kClearance);
    CHECK(r.violations[0].actual == Approx(100000).margin(1));  // 2 - 1.6 - 0.1 - 0.2
    // Exactly at clearance, for an arc that a polyline would get wrong: no violation.
    Pcb q;
    q.arc(2, 0, 0, 2, -2, 0, 0.2, "F.Cu", "GND").via(0, 1.5, 0.4, 0.2, "+5V");  // gap 0.2
    CHECK(check(q.str(), rules).violations.empty());
    // An arc crossing another net's track is a short, never a "crossing" (KiCad: straight only).
    Pcb x;
    x.arc(2, 0, 0, 2, -2, 0, 0.2, "F.Cu", "GND").segment(0, 0, 0, 5, 0.2, "F.Cu", "+5V");
    DrcResult rx = check(x.str(), rules);
    REQUIRE(rx.violations.size() == 1);
    CHECK(rx.violations[0].type == vt::kShorting);
    // Two arcs of different nets.
    Pcb aa;
    aa.arc(2, 0, 0, 2, -2, 0, 0.2, "F.Cu", "GND").arc(2.3, 0, 0, 2.3, -2.3, 0, 0.2, "F.Cu", "+5V");  // gap 0.1
    DrcResult ra = check(aa.str(), rules);
    REQUIRE(ra.violations.size() == 1);
    CHECK(ra.violations[0].actual == Approx(100000).margin(1));
    // A collinear "arc" is checked as the straight segment it is.
    Pcb flat;
    flat.arc(0, 0, 5, 0, 10, 0, 0.2, "F.Cu", "GND").segment(0, 0.35, 10, 0.35, 0.2, "F.Cu", "+5V");
    CHECK(check(flat.str(), rules).violations.size() == 1);
}

TEST_CASE("copper to board edge", "[drc]") {
    Rules rules = quiet_rules();
    rules.edge_clearance = 500000;
    Pcb p;
    p.edge_rect(0, 0, 20, 20).segment(1, 0.3, 19, 0.3, 0.2, "F.Cu", "GND").via(10, 10, 0.6, 0.3, "GND");
    DrcResult r = check(p.str(), rules);
    REQUIRE(r.violations.size() == 1);  // the track along the top edge; corners don't duplicate it
    const Violation& v = r.violations[0];
    CHECK(v.type == vt::kEdgeClearance);
    CHECK(v.actual == Approx(200000));
    CHECK(v.layer == 0);
    CHECK(v.items[1].kind == ItemKind::Edge);
    // A via near the outline: its copper is checked, its hole is not.
    Pcb q;
    q.edge_rect(0, 0, 20, 20).via(0.5, 10, 0.6, 0.3, "GND");
    DrcResult rq = check(q.str(), rules);
    REQUIRE(rq.violations.size() == 1);
    CHECK(rq.violations[0].layer == -1);
}

TEST_CASE("size checks run only when their rule is set", "[drc]") {
    Pcb p;
    p.segment(0, 0, 1, 0, 0.1, "F.Cu", "GND").arc(5, 0, 6, 1, 7, 0, 0.1, "F.Cu", "GND").via(10, 10, 0.4, 0.3, "GND");
    Rules off = quiet_rules();
    CHECK(check(p.str(), off).violations.empty());
    Rules on = quiet_rules();
    on.min_track_width = 150000;
    on.min_via_diameter = 500000;
    on.min_drill = 350000;
    on.min_annular = 100000;
    DrcResult r = check(p.str(), on);
    CHECK(count(r, vt::kTrackWidth) == 2);
    CHECK(count(r, vt::kViaDiameter) == 1);
    CHECK(count(r, vt::kDrill) == 1);
    CHECK(count(r, vt::kAnnular) == 1);
    auto ann = std::find_if(r.violations.begin(), r.violations.end(), [](const Violation& v) { return v.type == vt::kAnnular; });
    CHECK(ann->actual == Approx(50000));
    // Microvias have their own size minimums (and drill violation type), as in KiCad; the
    // annular ring minimum applies to them too.
    Pcb micro;
    micro.raw("(via micro (at 0 0) (size 0.2) (drill 0.1) (layers \"F.Cu\" \"B.Cu\") (net 1))");
    DrcResult rm = check(micro.str(), on);
    REQUIRE(rm.violations.size() == 1);
    CHECK(rm.violations[0].type == vt::kAnnular);
    on.min_microvia_diameter = 250000;
    on.min_microvia_drill = 150000;
    DrcResult rm2 = check(micro.str(), on);
    CHECK(count(rm2, vt::kViaDiameter) == 1);
    CHECK(count(rm2, vt::kMicroviaDrill) == 1);
    CHECK(count(rm2, vt::kDrill) == 0);
    // The ring is measured as KiCad does, from whole-nm halves: (600001 - 300000) / 2 rounds down.
    Pcb odd;
    odd.raw("(via (at 0 0) (size 0.600001) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net 1))");
    Rules ring = quiet_rules();
    ring.min_annular = 150001;
    DrcResult ro = check(odd.str(), ring);
    REQUIRE(ro.violations.size() == 1);
    CHECK(ro.violations[0].actual == 150000);
}

TEST_CASE("results are identical for any thread count and match brute force", "[drc]") {
    // A random board dense enough to produce plenty of violations of each kind.
    std::mt19937 rng(12345);
    std::uniform_real_distribution<double> pos(0, 30), len(-3, 3);
    std::uniform_int_distribution<int> net(0, 3), lay(0, 1);
    const char* nets[] = {"", "GND", "+5V", "SIG"};
    const char* layers[] = {"F.Cu", "B.Cu"};
    Pcb p;
    p.edge_rect(-1, -1, 31, 31);
    // Draw in a fixed order: argument evaluation order differs between compilers.
    for (int i = 0; i < 300; ++i) {
        double x = pos(rng), y = pos(rng), dx = len(rng), dy = len(rng);
        const char* l = layers[lay(rng)];
        const char* n = nets[net(rng)];
        p.segment(x, y, x + dx, y + dy, 0.2, l, n);
    }
    for (int i = 0; i < 60; ++i) {
        double x = pos(rng), y = pos(rng);
        p.via(x, y, 0.6, 0.3, nets[net(rng)]);
    }
    // Standard libraries differ in their distributions too: make sure every kind occurs.
    p.via(40, 40, 0.6, 0.3, "GND").via(40.5, 40, 0.6, 0.3, "GND");  // holes 0.2 apart
    p.segment(-0.8, 10, -0.8, 12, 0.2, "F.Cu", "SIG");                // 0.1 from the edge
    Rules rules;
    std::string text = p.str();
    Board b = read_board(text);
    DrcOptions o1, o4, o0;
    o1.threads = 1;
    o4.threads = 4;
    o0.threads = 0;
    o1.propagate_nets = o4.propagate_nets = o0.propagate_nets = false;
    DrcResult one = run_drc(b, rules, o1);
    DrcResult four = run_drc(b, rules, o4);
    DrcResult all = run_drc(b, rules, o0);
    CHECK(four.threads_used == 4);
    CHECK(all.threads_used >= 1);
    REQUIRE(one.violations.size() == four.violations.size());
    REQUIRE(one.violations.size() == all.violations.size());
    for (std::size_t i = 0; i < one.violations.size(); ++i) {
        CHECK(one.violations[i].type == four.violations[i].type);
        CHECK(one.violations[i].actual == four.violations[i].actual);
        CHECK(one.violations[i].items[0].index == four.violations[i].items[0].index);
        CHECK(one.violations[i].items[1].index == four.violations[i].items[1].index);
    }
    CHECK(one.pairs_tested == four.pairs_tested);

    // Brute force track-track clearance over all pairs must find the same pairs.
    std::size_t brute = 0;
    for (std::size_t i = 0; i < b.tracks.size(); ++i)
        for (std::size_t j = i + 1; j < b.tracks.size(); ++j) {
            const Track& s = b.tracks[i];
            const Track& t = b.tracks[j];
            if (s.layer != t.layer || s.net == t.net) continue;
            double gap = closest_segments(s.a, s.b, t.a, t.b).dist - s.width / 2 - t.width / 2;
            if (gap < rules.clearance - rules.epsilon) ++brute;
        }
    std::size_t tt = static_cast<std::size_t>(std::count_if(one.violations.begin(), one.violations.end(), [](const Violation& v) {
        return (v.type == vt::kClearance || v.type == vt::kShorting || v.type == vt::kTracksCrossing) &&
               v.items[0].kind == ItemKind::Track && v.items[1].kind == ItemKind::Track;
    }));
    CHECK(tt == brute);
    CHECK(brute > 10);
    CHECK(count(one, vt::kHoleToHole) > 0);
    CHECK(count(one, vt::kEdgeClearance) > 0);
}

TEST_CASE("one huge sparse board stays within the cell budget", "[drc]") {
    Pcb p;
    p.segment(0, 0, 0.1, 0, 0.1, "F.Cu", "GND").segment(5000, 5000, 5000.1, 5000, 0.1, "F.Cu", "+5V");
    DrcResult r = check(p.str(), quiet_rules());
    CHECK(r.violations.empty());
    CHECK(r.shapes == 2);
}

// KiCad tests a pair on each layer and gives each finding the severity of that layer's rule.
// HyperDRC gives one finding for the pair: an error if one layer has an error.
TEST_CASE("a pair on several layers keeps the highest severity", "[drc][dru]") {
    struct Found {
        std::string type, severity;
        double required;
        bool operator==(const Found& o) const { return type == o.type && severity == o.severity && required == o.required; }
    };
    auto found = [](const Pcb& p, const std::string& rules_text, const std::string& board_severity = "") {
        Board b = read_board(p.str());
        Rules r = quiet_rules();
        if (!board_severity.empty()) r.severities["clearance"] = board_severity;
        r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)\n" + rules_text, {{"F.Cu"}, {"In1.Cu"}, {"B.Cu"}}));
        REQUIRE(r.custom->errors.empty());
        std::vector<Found> out;
        for (int threads : {1, 8}) {
            DrcOptions o;
            o.threads = threads;
            std::vector<Found> now;
            for (const Violation& v : run_drc(b, r, o).violations) now.push_back({v.type, v.severity, v.required});
            if (threads == 1) out = now;
            CHECK(out == now);
        }
        return out;
    };
    using List = std::vector<Found>;
    auto rule = [](const std::string& layer, const std::string& severity, const std::string& what, const std::string& min) {
        return "(rule \"" + layer + " " + what + "\" (layer \"" + layer + "\")" + (severity.empty() ? "" : " (severity " + severity + ")") +
               " (constraint " + what + " (min " + min + ")))\n";
    };
    // Vias of 0.6 mm with the given gap between them, on F.Cu, In1.Cu and B.Cu.
    auto vias = [](double gap) {
        Pcb p(true, 1);
        p.via(0, 0, 0.6, 0.3, "GND").via(0.6 + gap, 0, 0.6, 0.3, "+5V");
        return p;
    };
    const std::string small_error = rule("F.Cu", "error", "clearance", "0.3mm");
    const std::string large_warning = rule("B.Cu", "warning", "clearance", "0.5mm");
    const std::string c = vt::kClearance, h = vt::kHoleClearance;
    // Both rules are broken: an error with its own minimum, in both orders of the rules.
    CHECK(found(vias(0.25), small_error + large_warning) == List{{c, "error", 300000}});
    CHECK(found(vias(0.25), large_warning + small_error) == List{{c, "error", 300000}});
    // Only the larger minimum is broken: its warning. No rule is broken: nothing.
    CHECK(found(vias(0.4), small_error + large_warning) == List{{c, "warning", 500000}});
    CHECK(found(vias(0.6), small_error + large_warning).empty());
    // A layer without a rule has the board's severity (In1.Cu, with the class clearance of 0.2 mm).
    CHECK(found(vias(0.15), large_warning) == List{{c, "error", 200000}});
    CHECK(found(vias(0.15), large_warning, "warning") == List{{c, "warning", 500000}});
    // So does a rule without a severity.
    CHECK(found(vias(0.25), rule("F.Cu", "", "clearance", "0.3mm") + large_warning) == List{{c, "error", 300000}});
    // The layer that is ignored gives no finding.
    CHECK(found(vias(0.25), rule("F.Cu", "ignore", "clearance", "0.3mm") + large_warning) == List{{c, "warning", 500000}});
    CHECK(found(vias(0.25), rule("F.Cu", "ignore", "clearance", "0.7mm") + large_warning) ==
          List{{c, "warning", 500000}});
    // Two errors: the larger minimum.
    CHECK(found(vias(0.25), small_error + rule("B.Cu", "error", "clearance", "0.4mm")) == List{{c, "error", 400000}});
    // Copper to hole: the gap is 0.15 mm larger.
    const std::string holes = rule("F.Cu", "error", "hole_clearance", "0.5mm") + rule("B.Cu", "warning", "hole_clearance", "0.7mm");
    CHECK(found(vias(0.25), holes) == List{{h, "error", 500000}});
    CHECK(found(vias(0.45), holes) == List{{h, "warning", 700000}});
    CHECK(found(vias(0.6), holes).empty());
    // Fills of one zone on two layers are separate shapes: the finding on B.Cu is nearer to the
    // via, but the one on F.Cu is the error.
    Pcb z(true, 1);
    z.via(0, 0, 0.6, 0.3, "GND");
    z.raw("(zone (net 2) (net_name \"+5V\") (layers \"F.Cu\" \"B.Cu\") (uuid \"z\") (fill yes) (polygon (pts (xy 0.4 -2) (xy 3 -2) (xy 3 2) (xy 0.4 2)))"
          " (filled_polygon (layer \"F.Cu\") (pts (xy 0.55 -2) (xy 3 -2) (xy 3 2) (xy 0.55 2)))"
          " (filled_polygon (layer \"B.Cu\") (pts (xy 0.5 -2) (xy 3 -2) (xy 3 2) (xy 0.5 2))))");
    CHECK(found(z, small_error + large_warning) == List{{c, "error", 300000}});
    CHECK(found(z, rule("F.Cu", "warning", "clearance", "0.3mm") + large_warning) == List{{c, "warning", 500000}});
}

TEST_CASE("severities label or drop violations", "[drc]") {
    Pcb p;
    p.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND").segment(0, 0.3, 10, 0.3, 0.1, "F.Cu", "+5V");  // gap 0.125
    Rules rules = quiet_rules();
    rules.min_track_width = 150000;
    rules.severities["clearance"] = "warning";
    DrcResult r = check(p.str(), rules);
    REQUIRE(r.violations.size() == 2);
    CHECK(r.violations[0].type == vt::kClearance);
    CHECK(r.violations[0].severity == "warning");
    CHECK(r.violations[1].severity == "error");
    rules.severities["track_width"] = "ignore";
    DrcResult ri = check(p.str(), rules);
    REQUIRE(ri.violations.size() == 1);
    CHECK(ri.violations[0].type == vt::kClearance);
}

TEST_CASE("a class's diff pair gap replaces the clearance within the pair only", "[drc]") {
    Pcb p(false);
    p.segment(0, 0, 10, 0, 0.1, "F.Cu", "USB_DP").segment(0, 0.25, 10, 0.25, 0.1, "F.Cu", "USB_DN");  // gap 0.15
    p.segment(0, -0.25, 10, -0.25, 0.1, "F.Cu", "OTHER");                                              // gap 0.15
    Rules rules = quiet_rules();
    DrcResult plain = check(p.str(), rules);
    CHECK(plain.violations.size() == 2);
    NetClass usb;
    usb.clearance = 200000;
    usb.diff_pair_gap = 150000;
    rules.classes["USB"] = usb;
    rules.add_pattern("USB_D?", "USB");
    DrcResult r = check(p.str(), rules);
    REQUIRE(r.violations.size() == 1);  // only OTHER against USB_DP
    CHECK(r.violations[0].required == 200000);
}

TEST_CASE("net propagation: touching copper takes the pads' net, or one net", "[drc][connectivity]") {
    Rules rules = quiet_rules();
    Pcb p;
    // Two tracks of other nets crossing, and a via of a third net on one of them: one net.
    p.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND").segment(5, -3, 5, 3, 0.25, "F.Cu", "+5V").via(10, 0, 0.6, 0.3, "SIG");
    Board b = read_board(p.str());
    CHECK(run_drc(b, rules).violations.empty());
    Connectivity c = compute_connectivity(b);
    CHECK(c.renetted == 2);
    CHECK(c.track_net[0] == c.track_net[1]);
    CHECK(c.via_net[0] == c.track_net[0]);
    DrcOptions keep;
    keep.propagate_nets = false;
    CHECK(run_drc(b, rules, keep).violations.size() == 2);
    // A free via keeps its net: it doesn't join a track of another net.
    Pcb f;
    f.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND");
    f.raw("(via (at 5 0) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (free yes) (net 2))");
    Board fb = read_board(f.str());
    CHECK(compute_connectivity(fb).via_net[0] == fb.vias[0].net);
    CHECK(fb.vias[0].free);
}

TEST_CASE("Mask expansion follows pad, footprint and board settings", "[drc][mask]") {
    const auto b = read_board(R"((kicad_pcb (version 20241229)
        (setup (pad_to_mask_clearance 0.05) (solder_mask_min_width 0.1) (tenting front))
        (footprint "P" (solder_mask_margin 0.125)
          (pad "1" smd circle (size 1 1) (layers "F.Cu" "F.Mask"))
          (pad "2" smd rect (size 1 2) (layers "B.Cu" "B.Mask") (solder_mask_margin 0))
          (pad "3" smd rect (size 1 0.5) (layers "B.Cu" "B.Mask") (solder_mask_margin -1))
          (pad "4" smd rect (size 1 1) (layers "*.Mask")))
        (footprint "Q" (pad "1" smd circle (size 1 1) (layers "F.Cu" "F.Mask")))
        (via (at 1 2) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu"))
        (via (at 3 4) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (tenting (front no) (back yes)))))");
    CHECK(b.mask_min_width == 100000);
    CHECK(b.pads[0].mask_expansion(0) == 125000);
    CHECK(b.pads[1].mask_expansion(1) == 0);
    CHECK(b.pads[2].mask_expansion(1) == -250000);
    CHECK(b.pads[3].mask_expansion(0) == 0);
    CHECK(b.pads[3].mask == MaskSides{true, true});
    CHECK(b.pads[4].mask_expansion(0) == 50000);
    CHECK(b.vias[0].tented == MaskSides{true, false});
    CHECK(b.vias[1].tented == MaskSides{false, true});
    const auto old = read_board(R"((kicad_pcb (version 20240201) (setup (pad_to_mask_clearance 0.04))
        (footprint "P" (solder_mask_margin 0) (pad "1" smd circle (size 1 1) (layers "F.Cu") (solder_mask_margin 0)))))");
    CHECK(old.pads[0].mask_expansion(0) == 40000);
}

TEST_CASE("Mask web ties, net ties and footprint exceptions", "[drc][mask]") {
    const auto pcb = [](std::string settings, std::string attr, std::string x) {
        return "(kicad_pcb (setup (pad_to_mask_clearance 0.05) (solder_mask_min_width 0.1) " + settings +
               ") (footprint P " + attr + R"( (pad "1" smd circle (size 1 1) (layers F.Cu F.Mask) (net A))
                  (pad "2" smd circle (size 1 1) (at )" + x + " 0) (layers F.Cu F.Mask) (net B))))";
    };
    Rules r = quiet_rules();
    r.severities[vt::kMaskBridge] = "warning";
    auto result = check(pcb("", "", "1.199999"), r);
    REQUIRE(count(result, vt::kMaskBridge) == 1);
    CHECK(result.violations.back().severity == "warning");
    CHECK(count(check(pcb("", "", "1.2"), r), vt::kMaskBridge) == 0);
    CHECK(count(check(pcb("", "(attr allow_soldermask_bridges)", "1.1"), r), vt::kMaskBridge) == 0);
    CHECK(count(check(pcb("(allow_soldermask_bridges_in_footprints yes)", "", "1.1"), r), vt::kMaskBridge) == 0);
    CHECK(count(check(pcb("", "(net_tie_pad_groups \"1,2\")", "1.1"), r), vt::kMaskBridge) == 0);
    r.severities[vt::kMaskBridge] = "ignore";
    CHECK(count(check(pcb("", "", "1.1"), r), vt::kMaskBridge) == 0);
}

TEST_CASE("Mask-only graphics and text identify both exposed nets on one face", "[drc][mask]") {
    const std::string tracks = R"(
        (segment (start -2 -1) (end 2 -1) (width 0.2) (layer F.Cu) (net A))
        (segment (start -2 1) (end 2 1) (width 0.2) (layer F.Cu) (net B))
        (segment (start -2 0) (end 2 0) (width 0.2) (layer B.Cu) (net C)))";
    for (const auto* opening : {
             R"((gr_text "I" (at 0 0) (layer F.Mask) (effects (font (size 3 3) (thickness 0.3)))))",
             R"((footprint P (fp_rect (start -1 -2) (end 1 2) (fill yes) (layer F.Mask))))",
             R"((footprint P (pad "" smd rect (at 0 0) (size 2 4) (layers F.Mask))))",
             R"pcb((footprint P (pad "1" smd rect (size 2 4) (layers F.Cu F.Mask) (pintype free) (net "unconnected-(P-Pad1)"))))pcb"}) {
        const std::string pcb = "(kicad_pcb " + tracks + opening + ")";
        auto result = check(pcb, quiet_rules());
        REQUIRE(count(result, vt::kMaskBridge) == 1);
        for (const auto& v : result.violations) {
            if (v.type != vt::kMaskBridge) continue;
            REQUIRE(v.items.size() == 3);
            CHECK(v.items[1].index == 0);
            CHECK(v.items[2].index == 1);
        }
    }
    const auto b = read_board(R"((kicad_pcb (gr_text "X" (at 0 0) (layer B.Mask knockout))))");
    CHECK(b.items_not_checked == 1);
    const auto table = read_board("(kicad_pcb (table (layer F.Mask)))");
    CHECK(table.items_not_checked == 1);
    CHECK(table.unread_copper == 0);
    CHECK_THROWS(read_board("(kicad_pcb (segment (start 0 0) (end 0 1) (width 1) (layers B.Mask)))"));
    CHECK_THROWS(read_board("(kicad_pcb (segment (start 0 0) (end 0 1) (width 1) (layers F.Cu B.Mask)))"));
}

TEST_CASE("Open tracks, tented vias, bare holes and zone fills use the correct mask gap", "[drc][mask]") {
    const std::string pad = R"((kicad_pcb (setup (solder_mask_min_width 0.2) (tenting none))
        (footprint P (pad "1" smd circle (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net A))) )";
    auto bridges = [&](const char* item, double clearance = 0) {
        auto r = quiet_rules();
        r.mask_to_copper = clearance;
        return count(check(pad + item + ")", r), vt::kMaskBridge);
    };
    CHECK(bridges("(segment (start 0.85 -1) (end 0.85 1) (width 0.2) (layers F.Cu F.Mask) (solder_mask_margin 0.1) (net B))") == 1);
    CHECK(bridges("(gr_line (start 0.85 -1) (end 0.85 1) (width 0.2) (layers F.Cu F.Mask) (solder_mask_margin 0.1) (net B))") == 1);
    CHECK(bridges("(via (at 0.9 0) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (net B))") == 1);
    CHECK(bridges("(via (at 0.9 0) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (tenting front) (net B))") == 0);
    CHECK(bridges(R"((footprint H (pad "" np_thru_hole circle (at 0.7 0) (size 1 1) (drill 1) (layers *.Cu *.Mask))))") == 1);
    const char* zone = R"((zone (net B) (layer F.Cu) (fill yes)
        (filled_polygon (layer F.Cu) (pts (xy 0.55 -1) (xy 2 -1) (xy 2 1) (xy 0.55 1)))))";
    CHECK(bridges(zone, 50000) == 0);
    CHECK(bridges(zone, 50001) == 1);
}

TEST_CASE("Negative solder mask margins follow KiCad collision and shrunk-box rules", "[drc][mask]") {
    auto run_pair = [](const std::string& setup, const std::string& pads, double mask_to_copper = 0) {
        auto r = quiet_rules();
        r.mask_to_copper = mask_to_copper;
        return count(check("(kicad_pcb (setup " + setup + ") " + pads + ")", r), vt::kMaskBridge);
    };
    const std::string neg_setup = "(pad_to_mask_clearance -0.2) (solder_mask_min_width 0.1)";

    // Rect vs rect (limit = -0.3): only PointInside(top-left vertex 0) collides.
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd rect (at 1 0) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 0);
    CHECK(run_pair("(solder_mask_min_width 0.05)",
                   R"((footprint P (pad "1" smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (solder_mask_margin 0.1) (net A))
                      (pad "2" smd rect (at 1 0) (size 1 1) (layers F.Cu F.Mask) (solder_mask_margin -0.2) (net B))))") == 0);
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd rect (at 0.1 0) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 0);
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd rect (at 0.1 0.1) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 1);
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd rect (at 0.1 -0.1) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 0);
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd rect (at -0.1 -0.1) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 1);

    // Rotated rect vs rotated rect, and upright rect vs rotated rect.
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd rect (at 0 0 45) (size 1 1) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd rect (at 1.414213 0 45) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 0);
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd rect (at 0 0 45) (size 1 1) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd rect (at 0 0.2 45) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 1);
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd rect (at 1.2 0 45) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 1);

    // Roundrect vs roundrect, rect, and circle.
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd roundrect (at 0 0) (size 1 1) (roundrect_rratio 0.25) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd roundrect (at 1 0) (size 1 1) (roundrect_rratio 0.25) (layers F.Cu F.Mask) (net B))))") == 0);
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd roundrect (at 0 0) (size 1 1) (roundrect_rratio 0.25) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd roundrect (at 0.69 0) (size 1 1) (roundrect_rratio 0.25) (layers F.Cu F.Mask) (net B))))") == 1);
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd roundrect (at 0 0) (size 1 1) (roundrect_rratio 0.05) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd roundrect (at 1 0) (size 1 1) (roundrect_rratio 0.05) (layers F.Cu F.Mask) (net B))))") == 1);
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd roundrect (at 0 0) (size 1 1) (roundrect_rratio 0.25) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd rect (at 1 0) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 0);
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd roundrect (at 0 0) (size 1 1) (roundrect_rratio 0.25) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd rect (at 0.78 0) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 1);
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd roundrect (at 0 0) (size 1 1) (roundrect_rratio 0.25) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd circle (at 1 0) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 0);
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd roundrect (at 0 0) (size 1 1) (roundrect_rratio 0.25) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd circle (at 0.65 0) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 1);

    // Circle vs circle, rect vs circle, and rotated rect vs circle.
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd circle (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd circle (at 1 0) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 0);
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd circle (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd circle (at 0.65 0) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 1);
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd circle (at 1 0) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 0);
    CHECK(run_pair(neg_setup,
                   R"((footprint P (pad "1" smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd circle (at 0.65 0) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 1);
    CHECK(run_pair("(pad_to_mask_clearance -0.4) (solder_mask_min_width 0.1)",
                   R"((footprint P (pad "1" smd rect (at 0 0 45) (size 1 1) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd circle (at 1.207 0) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 0);
    CHECK(run_pair("(pad_to_mask_clearance -0.4) (solder_mask_min_width 0.1)",
                   R"((footprint P (pad "1" smd rect (at 0 0 45) (size 1 1) (layers F.Cu F.Mask) (net A))
                      (pad "2" smd circle (at 0.807 0) (size 1 1) (layers F.Cu F.Mask) (net B))))") == 1);

    // Zone shrunk-box filtering: normal, collapsed point, collapsed segment, and rotated rect.
    const std::string z_setup = "(pad_to_mask_clearance -0.2) (solder_mask_min_width 0)";
    auto zone = [](double x1, double y1, double x2, double y2) {
        return "(zone (net B) (layer F.Cu) (fill yes) (filled_polygon (layer F.Cu) (pts "
               "(xy " + std::to_string(x1) + " " + std::to_string(y1) + ") "
               "(xy " + std::to_string(x2) + " " + std::to_string(y1) + ") "
               "(xy " + std::to_string(x2) + " " + std::to_string(y2) + ") "
               "(xy " + std::to_string(x1) + " " + std::to_string(y2) + "))))";
    };
    const std::string rpad = R"((footprint P (pad "1" smd rect (at 0 0) (size 1 1) (layers F.Cu F.Mask) (net A))))";
    CHECK(run_pair(z_setup, rpad + zone(0.45, -1, 4, 1)) == 0);
    CHECK(run_pair(z_setup, rpad + zone(0.301, -1, 4, 1)) == 0);
    CHECK(run_pair(z_setup, rpad + zone(0.3, -1, 4, 1)) == 1);
    CHECK(run_pair(z_setup, rpad + zone(0.25, -1, 4, 1)) == 1);
    const std::string small_pad = R"((footprint P (pad "1" smd rect (at 0 0) (size 0.4 0.4) (layers F.Cu F.Mask) (net A))))";
    CHECK(run_pair(z_setup, small_pad + zone(0.01, -1, 4, 1)) == 0);
    CHECK(run_pair(z_setup, small_pad + zone(0.0, -1, 4, 1)) == 1);
    const std::string rot_pad = R"((footprint P (pad "1" smd rect (at 0 0 45) (size 1 1) (layers F.Cu F.Mask) (net A))))";
    CHECK(run_pair(z_setup, rot_pad + zone(0.4, -1, 4, 1)) == 0);
    CHECK(run_pair(z_setup, rot_pad + zone(-0.5, 0.2, 2, 2)) == 1);
    CHECK(run_pair(z_setup, rot_pad + zone(0.1, -0.1, 3, 1)) == 1);

    // Curved arc graphic against negative-margin pad.
    CHECK(run_pair(z_setup,
                   rpad + R"((gr_arc (start -1 0) (mid 0 0) (end 1 0.5) (stroke (width 0.2)) (layer F.Cu) (net B)))") == 1);

    // Broad-phase negative clearance depends on KiCad's m_largestClearance and QueryColliding
    // shape collision guard (drc_test_provider_solder_mask.cpp:912-947, drc_rtree.h:320):
    // Rect 2x2 (margin -0.9) vs circle 0.4 (margin -0.2) has limit = -1.1 mm (|limit+r| = 0.9 mm).
    // At center-to-center (1.5, 0), copper gap is 0.3 mm; at diagonal (1.25, 1.25), bbox dx=dy=0.05
    // overlaps within 0.3 mm while Euclidean gap is ~0.1536 mm (and at (1.3, 1.3), gap is ~0.224 mm).
    const std::string neg_pair = R"(
        (footprint P
            (pad "1" smd rect (at 0 0) (size 2 2) (layers F.Cu F.Mask) (solder_mask_margin -0.9) (net A))
            (pad "2" smd circle (at 1.5 0) (size 0.4 0.4) (layers F.Cu F.Mask) (solder_mask_margin -0.2) (net B))))";
    // Without positive m_largestClearance, KiCad's R-tree does not reach gap 0.3 mm -> 0 findings.
    CHECK(run_pair("(pad_to_mask_clearance 0) (solder_mask_min_width 0)", neg_pair) == 0);
    // A distant pad with +0.6 mm margin raises m_largestClearance to 1.2 mm -> 1 finding.
    CHECK(run_pair("(pad_to_mask_clearance 0) (solder_mask_min_width 0)",
                   neg_pair + R"((footprint Q (pad "1" smd rect (at 50 0) (size 1 1) (layers F.Cu F.Mask) (solder_mask_margin 0.6) (net C))))") == 1);
    // min_silk_clearance and custom silk_clearance also raise m_largestClearance -> 1 finding.
    {
        auto r = quiet_rules();
        r.silk_clearance = 400000;
        CHECK(count(check("(kicad_pcb (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0)) " + neg_pair + ")", r),
                    vt::kMaskBridge) == 1);
    }
    {
        auto r = quiet_rules();
        r.custom = std::make_shared<RuleFile>(parse_rule_file(
            R"((version 1) (rule s (constraint silk_clearance (min 0.4mm))))", {{"F.Cu"}, {"B.Cu"}}));
        CHECK(count(check("(kicad_pcb (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0)) " + neg_pair + ")", r),
                    vt::kMaskBridge) == 1);
    }
    // Diagonal bbox overlap outside Euclidean m_largestClearance (0.2 mm) must NOT report an extra:
    // Pad 1 rect [-1, 1] x [-1, 1], Pad 2 circle center (1.3, 1.3) r=0.2 -> Euclidean dist to corner (1, 1)
    // is sqrt(0.09+0.09) = 0.4243 mm -> gap = 0.2243 mm > 0.2 mm, even though bbox gap dx=dy=0.1 <= 0.2 mm.
    {
        const std::string diag_pair = R"(
            (footprint P
                (pad "1" smd rect (at 0 0) (size 2 2) (layers F.Cu F.Mask) (solder_mask_margin -0.9) (net A))
                (pad "2" smd circle (at 1.3 1.3) (size 0.4 0.4) (layers F.Cu F.Mask) (solder_mask_margin -0.2) (net B))))";
        auto r = quiet_rules();
        r.silk_clearance = 200000;  // m_largestClearance = 0.2 mm < 0.2243 mm
        CHECK(count(check("(kicad_pcb (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0)) " + diag_pair + ")", r),
                    vt::kMaskBridge) == 0);
        r.silk_clearance = 250000;  // m_largestClearance = 0.25 mm > 0.2243 mm
        CHECK(count(check("(kicad_pcb (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0)) " + diag_pair + ")", r),
                    vt::kMaskBridge) == 1);
        // An ignored custom silk_clearance rule still expands m_largestClearance via QueryWorstConstraint.
        auto r_ign = quiet_rules();
        r_ign.custom = std::make_shared<RuleFile>(parse_rule_file(
            R"((version 1) (rule ign (severity ignore) (constraint silk_clearance (min 2mm))))", {{"F.Cu"}, {"B.Cu"}}));
        CHECK(count(check("(kicad_pcb (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0)) " + diag_pair + ")", r_ign),
                    vt::kMaskBridge) == 1);
        // A rejected .kicad_dru with syntax errors does not expand m_largestClearance.
        auto r_err = quiet_rules();
        r_err.custom = std::make_shared<RuleFile>(parse_rule_file(
            R"((version 1) (rule big (constraint silk_clearance (min 2mm))) (rule bad (bogus_token 1)))",
            {{"F.Cu"}, {"B.Cu"}}));
        REQUIRE_FALSE(r_err.custom->errors.empty());
        CHECK(count(check("(kicad_pcb (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0)) " + diag_pair + ")", r_err),
                    vt::kMaskBridge) == 0);
        // Non-copper gr_line and fp_line shapes fold board.mask_margin (or explicit solder_mask_margin) into m_largestClearance.
        const std::string gr_silk = R"((gr_line (start 0 0) (end 5 0) (stroke (width 0.15)) (layer "F.SilkS")))";
        CHECK(count(check("(kicad_pcb (setup (pad_to_mask_clearance 0.8) (solder_mask_min_width 0)) " + diag_pair + gr_silk + ")",
                          quiet_rules()),
                    vt::kMaskBridge) == 1);
        const std::string fp_silk = R"(
            (footprint P
                (pad "1" smd rect (at 0 0) (size 2 2) (layers F.Cu F.Mask) (solder_mask_margin -0.9) (net A))
                (pad "2" smd circle (at 1.3 1.3) (size 0.4 0.4) (layers F.Cu F.Mask) (solder_mask_margin -0.2) (net B))
                (fp_line (start -5 -5) (end 5 -5) (stroke (width 0.15)) (layer "F.SilkS"))))";
        CHECK(count(check("(kicad_pcb (setup (pad_to_mask_clearance 0.8) (solder_mask_min_width 0)) " + fp_silk + ")",
                          quiet_rules()),
                    vt::kMaskBridge) == 1);
        const std::string fp_silk_override = R"(
            (footprint P
                (pad "1" smd rect (at 0 0) (size 2 2) (layers F.Cu F.Mask) (solder_mask_margin -0.9) (net A))
                (pad "2" smd circle (at 1.3 1.3) (size 0.4 0.4) (layers F.Cu F.Mask) (solder_mask_margin -0.2) (net B))
                (fp_line (start -5 -5) (end 5 -5) (stroke (width 0.15)) (layer "F.SilkS") (solder_mask_margin 0.8))))";
        CHECK(count(check("(kicad_pcb (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0)) " + fp_silk_override + ")",
                          quiet_rules()),
                    vt::kMaskBridge) == 1);
    }
}

TEST_CASE("Hidden mask text boxes bridge copper items while hidden fields do not", "[drc][mask]") {
    const std::string base = R"pcb((kicad_pcb (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0))
        (footprint P (layer F.Cu) (at 20 20)
            (pad "1" smd rect (at 0 0) (size 2 2) (layers F.Cu) (net A))
            (pad "2" smd rect (at 4 0) (size 2 2) (layers F.Cu) (net B))))pcb";
    // Hidden fp_text_box on F.Mask bridges both pads -> 1 finding.
    const std::string fp_box = R"pcb(
        (footprint Q (layer F.Cu) (at 20 20)
            (fp_text_box "M" (start 0 -0.5) (end 4 0.5) (layer F.Mask) (border yes) (stroke (width 0.3) (type solid))
                (effects (font (size 1 1) (thickness 0.2)) (hide yes)))))pcb";
    CHECK(count(check(base + fp_box + ")", quiet_rules()), vt::kMaskBridge) == 1);
    // Hidden gr_text_box on F.Mask bridges both pads -> 1 finding.
    const std::string gr_box = R"pcb(
        (gr_text_box "M" (start 20 19.5) (end 24 20.5) (layer F.Mask) (border yes) (stroke (width 0.3) (type solid))
            (effects (font (size 1 1) (thickness 0.2)) (hide yes))))pcb";
    CHECK(count(check(base + gr_box + ")", quiet_rules()), vt::kMaskBridge) == 1);
    // Hidden property (PCB_FIELD) on F.Mask is skipped by KiCad -> 0 findings.
    const std::string hid_prop = R"pcb(
        (footprint R (layer F.Cu) (at 20 20)
            (property "Reference" "MMMMM" (at 2 0) (layer F.Mask) (hide yes)
                (effects (font (size 1.5 1.5) (thickness 0.3))))))pcb";
    CHECK(count(check(base + hid_prop + ")", quiet_rules()), vt::kMaskBridge) == 0);
}
