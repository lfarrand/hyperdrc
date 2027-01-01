// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <limits>
#include <random>
#include <stdexcept>
#include <sstream>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/connectivity.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/kicad_report.hpp"
#include "hd/report.hpp"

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
    return hd::test::ignore_dangling(r);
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
    CHECK(std::string(kind_name(ItemKind::Disabled)) == "disabled");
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
    CHECK(r.shapes == 4);  // the outline's sides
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
    hd::test::ignore_dangling(disabled);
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

TEST_CASE("KiCad rounds drill spacing after the co-location test", "[drc][kicad-ties]") {
    Rules rules = quiet_rules();
    rules.hole_to_hole = 300000;
    for (int step : {-1, 0, 1}) {
        CAPTURE(step);
        Pcb p;
        p.via(0, 0, 0.4, 0.300001, "GND").via((599499 + step) / 1e6, 0.0009, 0.4, 0.300001, "GND");
        const auto r = check(p.str(), rules);
        REQUIRE(r.violations.size() == (step < 0 ? 1 : 0));
        if (step < 0) {
            CHECK(r.violations[0].type == vt::kHoleToHole);
            CHECK(r.violations[0].actual == 299499);
            CHECK(r.violations[0].required == 300000);
        }
        Pcb close;
        close.via(0, 0, 0.4, 0.3, "GND").via((500 + step) / 1e6, 0, 0.4, 0.3, "GND");
        const auto pair = check(close.str(), rules);
        REQUIRE(pair.violations.size() == 1);
        CHECK(pair.violations[0].type == (step < 0 ? vt::kHolesColocated : vt::kHoleToHole));
        CHECK(pair.violations[0].actual == 0);
    }
    // The distance is less than 500 nm, but rounds to 500 nm.
    Pcb turned;
    turned.via(0, 0, 0.4, 0.3, "GND").via(0.000499, 0.000025, 0.4, 0.3, "GND");
    CHECK(count(check(turned.str(), rules), vt::kHolesColocated) == 1);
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

TEST_CASE("copper to the rounded corner of an outline rectangle", "[drc]") {
    Rules rules = quiet_rules();
    rules.edge_clearance = 500000;
    // Each rectangle as the board's outline, its corners given both ways; a via of 0.6 mm at x, y.
    const auto gap = [&](const std::string& corners, double x, double y) {
        Pcb p;
        p.raw("(gr_rect " + corners + " (stroke (width 0.05) (type solid)) (fill no) (layer \"Edge.Cuts\") (uuid \"g\"))");
        p.via(x, y, 0.6, 0.3, "GND");
        const DrcResult r = check(p.str(), rules);
        return r.violations.empty() ? -1.0 : r.violations[0].actual;
    };
    // 0.6 mm from a corner's arc of 5 mm: 4.4 mm from its centre, at (0.6, 0.8) of that.
    constexpr double ax = 5 - 2.64, ay = 5 - 3.52;
    for (const char* corners : {"(start 0 0) (end 40 30) (radius 5)", "(start 40 30) (end 0 0) (radius 5)"})
        for (const auto& [x, y] : {std::pair{ax, ay}, {40 - ax, ay}, {40 - ax, 30 - ay}, {ax, 30 - ay}}) {
            CAPTURE(corners, x, y);
            CHECK(gap(corners, x, y) == Approx(300000).margin(1));
        }
    CHECK(gap("(start 0 0) (end 40 30)", ax, ay) == -1);
    CHECK(gap("(start 0 0) (end 40 30) (radius 5)", 20, 0.6) == Approx(300000));  // a side
    CHECK(gap("(start 0 0) (end 40 30) (radius 5)", 0.6, 15) == Approx(300000));
    // As high, and as wide, as two radii (which is also the limit): half circles, or one circle.
    for (const char* corners : {"(start 0 0) (end 40 10) (radius 5)", "(start 0 0) (end 40 10) (radius 50)", "(start 0 0) (end 10 40) (radius 5)",
                                "(start 0 0) (end 10 10) (radius 5)"}) {
        CAPTURE(corners);
        CHECK(gap(corners, ax, ay) == Approx(300000).margin(1));
        CHECK(gap(corners, 0.6, 5) == Approx(300000).margin(1));
        CHECK(gap(corners, 5, 0.6) == Approx(300000).margin(1));
    }
    // Solid: inside it, but not in the corner that the arc cuts off (its line is near).
    Pcb p;
    p.edge_rect(-50, -50, 50, 50).via(5, 5, 0.6, 0.3, "GND").via(0.1, 0.1, 0.6, 0.3, "GND");
    p.raw("(gr_rect (start 0 0) (end 40 30) (radius 5) (stroke (width 0.05) (type solid)) (fill yes) (layer \"Edge.Cuts\") (uuid \"g\"))");
    CHECK(check(p.str(), rules).violations.size() == 1);
}

TEST_CASE("copper inside a solid outline graphic", "[drc]") {
    // tests/kicad/edge_areas has KiCad's answers. The copper is far from the lines.
    Rules rules = quiet_rules();
    rules.edge_clearance = 500000;
    const auto found = [&](const std::string& graphic) {
        Pcb p;
        p.edge_rect(-50, -50, 50, 50).segment(-1, 0, 1, 0, 0.2, "F.Cu", "GND").via(0, 2, 0.6, 0.3, "GND");
        p.raw("(" + graphic + " (stroke (width 0.05) (type solid)) (layer \"Edge.Cuts\") (uuid \"g\"))");
        const DrcResult r = check(p.str(), rules);
        for (const auto& v : r.violations) {
            CHECK(v.type == vt::kEdgeClearance);
            CHECK(v.actual == 0);
        }
        return r.violations.size();
    };
    const std::string poly = "gr_poly (pts (xy -9 -9) (xy 9 -9) (xy 9 9) (xy -9 9))", circle = "gr_circle (center 0 0) (end 9 0)",
                      rect = "gr_rect (start -9 -9) (end 9 9)";
    for (const std::string& g : {poly, circle, rect}) {
        CAPTURE(g);
        CHECK(found(g + " (fill yes)") == 2);
        CHECK(found(g + " (fill no)") == 0);
        // KiCad converts hatched Edge.Cuts rects and polys to segments, but keeps a hatched circle as a disc (filled_edge_cuts).
        CHECK(found(g + " (fill hatch)") == (g == circle ? 2 : 0));
    }
    // Without a fill flag a line width of 0 means solid, except for a polygon on this layer.
    for (const auto& [g, n] : {std::pair{poly, 0}, {circle, 2}, {rect, 2}}) {
        Pcb p;
        p.edge_rect(-50, -50, 50, 50).via(0, 2, 0.6, 0.3, "GND").via(2, 0, 0.6, 0.3, "GND").raw("(" + g + " (layer \"Edge.Cuts\"))");
        CHECK(static_cast<int>(check(p.str(), rules).violations.size()) == n);
    }
    // An arc in the boundary, and copper outside the area.
    CHECK(found("gr_poly (pts (arc (start -9 0) (mid 0 -9) (end 9 0)) (xy 0 9)) (fill yes)") == 2);
    CHECK(found("gr_poly (pts (xy 11 -9) (xy 19 -9) (xy 19 9)) (fill yes)") == 0);
    CHECK(found("gr_circle (center 20 0) (end 29 0) (fill yes)") == 0);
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
        REQUIRE(one.violations[i].items.size() == four.violations[i].items.size());  // one item when dangling, else two
        for (std::size_t k = 0; k < one.violations[i].items.size(); ++k)
            CHECK(one.violations[i].items[k].index == four.violations[i].items[k].index);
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
    CHECK(r.shapes == 6);  // and the outline's sides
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

TEST_CASE("filled Edge.Cuts graphics match KiCad copper_edge_clearance rules", "[drc][edge]") {
    Rules rules = quiet_rules();
    rules.edge_clearance = to_nm(0.5);

    auto run_edges = [&](const std::string& extra) {
        Pcb p(false);
        p.raw("(gr_rect (start 0 0) (end 100 100) (stroke (width 0.1)) (fill none) (layer \"Edge.Cuts\"))");
        p.raw(extra);
        DrcResult r = check(p.str(), rules);
        std::size_t n = 0;
        for (const auto& v : r.violations)
            if (v.type == vt::kEdgeClearance) ++n;
        return n;
    };

    // Solid gr_rect and legacy zero-width gr_rect report interior copper; hatched and fill-none do not.
    CHECK(run_edges("(gr_rect (start 10 10) (end 30 30) (stroke (width 0.1)) (fill solid) (layer \"Edge.Cuts\"))"
                    "(segment (start 15 20) (end 25 20) (width 0.4) (layer \"F.Cu\") (net 1))") == 1);
    CHECK(run_edges("(gr_rect (start 10 10) (end 30 30) (stroke (width 0)) (layer \"Edge.Cuts\"))"
                    "(segment (start 15 20) (end 25 20) (width 0.4) (layer \"F.Cu\") (net 1))") == 1);
    CHECK(run_edges("(gr_rect (start 10 10) (end 30 30) (stroke (width 0.1)) (fill hatch) (layer \"Edge.Cuts\"))"
                    "(segment (start 15 20) (end 25 20) (width 0.4) (layer \"F.Cu\") (net 1))") == 0);
    CHECK(run_edges("(gr_rect (start 10 10) (end 30 30) (stroke (width 0)) (fill none) (layer \"Edge.Cuts\"))"
                    "(segment (start 15 20) (end 25 20) (width 0.4) (layer \"F.Cu\") (net 1))") == 0);

    // Solid and hatched gr_circle report interior copper; fill-none does not.
    CHECK(run_edges("(gr_circle (center 20 20) (end 30 20) (stroke (width 0.1)) (fill yes) (layer \"Edge.Cuts\"))"
                    "(segment (start 18 20) (end 22 20) (width 0.4) (layer \"F.Cu\") (net 1))") == 1);
    CHECK(run_edges("(gr_circle (center 20 20) (end 30 20) (stroke (width 0.1)) (fill cross_hatch) (layer \"Edge.Cuts\"))"
                    "(segment (start 18 20) (end 22 20) (width 0.4) (layer \"F.Cu\") (net 1))") == 1);
    CHECK(run_edges("(gr_circle (center 20 20) (end 30 20) (stroke (width 0.1)) (fill none) (layer \"Edge.Cuts\"))"
                    "(segment (start 18 20) (end 22 20) (width 0.4) (layer \"F.Cu\") (net 1))") == 0);

    // Solid gr_poly (including concave and arc-segment poly) reports interior copper; hatched and default poly do not.
    CHECK(run_edges("(gr_poly (pts (xy 10 10) (xy 40 10) (xy 40 40) (xy 30 40) (xy 30 20) (xy 20 20) (xy 20 40) (xy 10 40))"
                    " (stroke (width 0.1)) (fill solid) (layer \"Edge.Cuts\"))"
                    "(segment (start 33 25) (end 37 25) (width 0.4) (layer \"F.Cu\") (net 1))"
                    "(segment (start 24 30) (end 26 30) (width 0.4) (layer \"F.Cu\") (net 1))") == 1);
    CHECK(run_edges("(gr_poly (pts (xy 10 10) (xy 30 10) (arc (start 30 10) (mid 35 20) (end 30 30)) (xy 10 30))"
                    " (stroke (width 0.1)) (fill solid) (layer \"Edge.Cuts\"))"
                    "(segment (start 18 20) (end 22 20) (width 0.4) (layer \"F.Cu\") (net 1))") == 1);
    CHECK(run_edges("(gr_poly (pts (xy 10 10) (xy 30 10) (xy 30 30) (xy 10 30)) (stroke (width 0.1)) (fill hatch) (layer \"Edge.Cuts\"))"
                    "(segment (start 15 20) (end 25 20) (width 0.4) (layer \"F.Cu\") (net 1))") == 0);
    CHECK(run_edges("(gr_poly (pts (xy 10 10) (xy 30 10) (xy 30 30) (xy 10 30)) (stroke (width 0)) (layer \"Edge.Cuts\"))"
                    "(segment (start 15 20) (end 25 20) (width 0.4) (layer \"F.Cu\") (net 1))") == 0);

    // Rotated footprint fp_rect, fp_circle, fp_poly and zone fill inside solid gr_rect.
    CHECK(run_edges("(footprint \"FP\" (layer \"F.Cu\") (at 30 30 30)"
                    " (fp_rect (start -5 -5) (end 5 5) (stroke (width 0.1)) (fill solid) (layer \"Edge.Cuts\"))"
                    " (fp_circle (center 20 0) (end 25 0) (stroke (width 0.1)) (fill solid) (layer \"Edge.Cuts\"))"
                    " (fp_poly (pts (xy -5 15) (xy 5 15) (xy 5 25) (xy -5 25)) (stroke (width 0.1)) (fill solid) (layer \"Edge.Cuts\")))"
                    "(segment (start 29 30) (end 31 30) (width 0.4) (layer \"F.Cu\") (net 1))"
                    "(segment (start 47 20) (end 48 20) (width 0.4) (layer \"F.Cu\") (net 1))"
                    "(segment (start 39 47) (end 41 47) (width 0.4) (layer \"F.Cu\") (net 1))") == 3);
    CHECK(run_edges("(gr_rect (start 10 10) (end 40 40) (stroke (width 0.1)) (fill solid) (layer \"Edge.Cuts\"))"
                    "(zone (net 1) (net_name \"GND\") (layer \"F.Cu\") (fill yes)"
                    " (polygon (pts (xy 15 15) (xy 25 15) (xy 25 25) (xy 15 25)))"
                    " (filled_polygon (layer \"F.Cu\") (pts (xy 15 15) (xy 25 15) (xy 25 25) (xy 15 25))))") == 1);
}

TEST_CASE("tracks_crossing follows KiCad SEG::intersects in UUID order", "[drc]") {
    Rules rules = quiet_rules();
    // A zero-length track inside a diagonal track's bounding box intersects in SEG::intersects
    // only when the zero-length track has the lower UUID (even when the copper gap exceeds clearance).
    Pcb hit(false);
    hit.segment(10, 10, 10, 10, 0.11, "F.Cu", "A", "00000000-0000-4000-8000-000000000001")
        .segment(10.8, 10, 10, 9.2, 0.3, "F.Cu", "B", "00000000-0000-4000-8000-000000000002");
    DrcResult rh = check(hit.str(), rules);
    REQUIRE(rh.violations.size() == 1);
    CHECK(rh.violations[0].type == vt::kTracksCrossing);

    Pcb miss(false);
    miss.segment(10, 10, 10, 10, 0.11, "F.Cu", "A", "00000000-0000-4000-8000-000000000002")
        .segment(10.8, 10, 10, 9.2, 0.3, "F.Cu", "B", "00000000-0000-4000-8000-000000000001");
    CHECK(check(miss.str(), rules).violations.empty());

    // A zero-length track inside a diagonal track's bounding box beyond m_DRCMaxClearance
    // is never visited by QueryColliding, so KiCad reports no crossing even with lower UUID.
    Pcb distant(false);
    distant.segment(10, 20, 10, 20, 0.25, "F.Cu", "A", "00000000-0000-4000-8000-000000000001")
        .segment(10, 10, 20, 20, 0.25, "F.Cu", "B", "00000000-0000-4000-8000-000000000002");
    CHECK(check(distant.str(), rules).violations.empty());

    // Raising m_DRCMaxClearance (e.g. via a zone clearance) brings a 2.5 mm gap into QueryColliding.
    Pcb mid(false);
    mid.segment(10, 10, 10, 10, 0.2, "F.Cu", "A", "00000000-0000-4000-8000-000000000001")
        .segment(13.8184, 10, 10, 6.1816, 0.2, "F.Cu", "B", "00000000-0000-4000-8000-000000000002");
    CHECK(check(mid.str(), rules).violations.empty());
    mid.raw("(zone (net \"A\") (layer \"B.Cu\") (uuid \"z1\") (connect_pads (clearance 3.0)) (fill yes) "
            "(polygon (pts (xy 0 0) (xy 2 0) (xy 2 2) (xy 0 2))))");
    DrcResult rm = check(mid.str(), rules);
    REQUIRE(rm.violations.size() == 1);
    CHECK(rm.violations[0].type == vt::kTracksCrossing);

    // Raising m_DRCMaxClearance via a physical_clearance or physical_hole_clearance custom rule
    // (even one whose condition matches no net) also brings a distant zero-length crossing into
    // QueryColliding, matching KiCad's copper_tree_clearance().
    const Board distant_board = read_board(distant.str());
    for (const char* constraint : {"physical_clearance", "physical_hole_clearance"}) {
        Rules phys = rules;
        const std::string dru = std::string("(version 1)\n(rule physical (condition \"A.NetName == 'ABSENT'\") (constraint ") +
                                constraint + " (min 8mm)))\n";
        phys.custom = std::make_shared<RuleFile>(parse_rule_file(dru, {}));
        REQUIRE(phys.custom->errors.empty());
        DrcResult rp = run_drc(distant_board, phys);
        REQUIRE(rp.violations.size() == 1);
        CHECK(rp.violations[0].type == vt::kTracksCrossing);
    }

    // Tracks outside the 1 m integer range fall back to floating-point centre-line distance.
    Pcb far(false);
    far.segment(2000, 0, 2010, 10, 0.2, "F.Cu", "A", "00000000-0000-4000-8000-000000000011")
        .segment(2000, 10, 2010, 0, 0.2, "F.Cu", "B", "00000000-0000-4000-8000-000000000012");
    DrcResult rf = check(far.str(), rules);
    REQUIRE(rf.violations.size() == 1);
    CHECK(rf.violations[0].type == vt::kTracksCrossing);
}

TEST_CASE("a pad near two edges of one footprint takes the first edge in drawing order", "[drc][edge]") {
    // Seed 104061978. KiCad visits the two arcs before it leaves this leaf of the edge tree.
    const std::string a = R"((fp_arc (start -1.965848 -0.830943) (mid -0.704281 0.163719) (end -1.397754 1.612857)
                               (stroke (width 0.1)) (layer "Edge.Cuts") (uuid "first")))";
    const std::string b = R"((fp_arc (start 0.182794 -2.126408) (mid 0.309228 -0.356816) (end 2.07882 -0.483249)
                               (stroke (width 0.05)) (layer "Edge.Cuts") (uuid "second")))";
    auto reported = [&](const std::string& arcs) {
        const auto board = read_board(Pcb().raw(R"((footprint "T" (layer "F.Cu") (at 45 55 30) )" + arcs +
            R"((pad "1" smd rect (at 0 0) (size 0.4 0.4) (layers "B.Cu"))))").str());
        Rules rules = quiet_rules();
        rules.edge_clearance = 500000;
        const auto result = run_drc(board, rules);
        REQUIRE(count(result, vt::kEdgeClearance) == 1);
        for (const auto& v : result.violations)
            if (v.type == vt::kEdgeClearance) {
                const auto edge = v.items.at(static_cast<std::size_t>(v.outline));
                return board.edges.at(static_cast<std::size_t>(edge.index)).uuid;
            }
        return std::string{};
    };
    CHECK(reported(a + b) == "first");
    CHECK(reported(b + a) == "second");
}

TEST_CASE("Fast and full pad readers keep the same mask layers and margins", "[drc][mask]") {
    // Putting size before at selects the full parser.
    const auto b = read_board(R"((kicad_pcb (version 20241229)
        (setup (pad_to_mask_clearance 0.05))
        (footprint "P" (solder_mask_margin 0.125)
          (pad "1" smd rect (at 1 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask") (uuid "a"))
          (pad "2" smd rect (size 1 1) (at 3 0 0) (layers "F.Cu" "F.Paste" "F.Mask") (uuid "b")))
        (footprint "Q"
          (pad "3" smd circle (at 5 0) (size 1 1) (layers "B.Cu" "B.Mask") (uuid "c"))
          (pad "4" smd circle (size 1 1) (at 7 0 0) (layers "B.Cu" "B.Mask") (uuid "d")))))");
    REQUIRE(b.pads.size() == 4);
    for (int face : {0, 1}) {
        const auto i = static_cast<std::size_t>(2 * face);
        CHECK(b.pads[i].mask == MaskSides{face == 0, face == 1});
        CHECK(b.pads[i].mask == b.pads[i + 1].mask);
        CHECK(b.pads[i].tech_layers == b.pads[i + 1].tech_layers);
        CHECK(b.pads[i].tech_layers == (face ? 0 : surface_bit::kPasteF));
        CHECK(b.pads[i].mask_expansion(face) == (face ? 50000 : 125000));
        CHECK(b.pads[i].mask_expansion(face) == b.pads[i + 1].mask_expansion(face));
    }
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
        // Single-layer (layer ...) tracks and arcs with explicit (solder_mask_margin ...) also
        // expand m_largestClearance on both front and back faces (PCB_TRACK::GetSolderMaskExpansion).
        const std::string fcu_seg_margin =
            R"((segment (start 20 0) (end 25 0) (width 0.2) (layer "F.Cu") (solder_mask_margin 1.0) (net 0)))";
        CHECK(count(check("(kicad_pcb (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0)) " + diag_pair + fcu_seg_margin + ")",
                          quiet_rules()),
                    vt::kMaskBridge) == 1);
        const std::string fcu_arc_margin =
            R"((arc (start 20 0) (mid 22 2) (end 24 0) (width 0.2) (layer "F.Cu") (solder_mask_margin 1.0) (net 0)))";
        CHECK(count(check("(kicad_pcb (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0)) " + diag_pair + fcu_arc_margin + ")",
                          quiet_rules()),
                    vt::kMaskBridge) == 1);
        const std::string bcu_seg_margin =
            R"((segment (start 20 0) (end 25 0) (width 0.2) (layer "B.Cu") (solder_mask_margin 1.0) (net 0)))";
        CHECK(count(check("(kicad_pcb (setup (pad_to_mask_clearance 0) (solder_mask_min_width 0)) " + diag_pair + bcu_seg_margin + ")",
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

TEST_CASE("Custom solder_mask_expansion precedence across board, footprint, pad, via, track and graphic", "[drc][mask]") {
    auto run = [](const std::string& setup, const std::string& body, const std::string& dru, double mask_to_copper = 0,
                  bool with_mask_layers = true) {
        const std::string layers = with_mask_layers
                                       ? R"((layers (0 "F.Cu" signal) (31 "B.Cu" signal) (38 "B.Mask" user) (39 "F.Mask" user)))"
                                       : R"((layers (0 "F.Cu" signal) (31 "B.Cu" signal)))";
        const std::string pcb = "(kicad_pcb (version 20241229) " + layers + " (setup " + setup + ") " + body + ")";
        Board b = read_board(pcb);
        Rules r;
        r.clearance = 0;
        r.mask_to_copper = mask_to_copper;
        if (!dru.empty()) {
            std::vector<std::vector<std::string>> names;
            for (const auto& l : b.copper_layers) names.push_back({l});
            auto f = std::make_shared<RuleFile>(parse_rule_file(dru, names, nullptr, {}, b.tech_layers));
            INFO((f->errors.empty() ? std::string() : f->errors[0]));
            REQUIRE(f->errors.empty());
            r.custom = std::move(f);
        }
        return count(run_drc(b, r, {1}), vt::kMaskBridge);
    };

    // Two 1x1 mm pads 0.35 mm apart (at x=0 and x=1.35); web min width 0.1 mm.
    // Board margin 0.05 -> limit = 0.1 + 0.05 + 0.05 = 0.2 < 0.35 (0 bridges).
    // Custom opt 0.25 -> limit = 0.1 + 0.25 + 0.25 = 0.6 > 0.35 (1 bridge).
    const std::string setup = "(pad_to_mask_clearance 0.05) (solder_mask_min_width 0.1)";
    const std::string two_pads =
        R"((footprint "T:P" (layer "F.Cu") (at 0 0) (property "Reference" "U1")
             (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A"))
             (pad "2" smd rect (at 1.35 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 2 "B"))))";

    // 1. Board default alone -> 0; custom rule with (opt ...) beats board default -> 1.
    CHECK(run(setup, two_pads, "") == 0);
    CHECK(run(setup, two_pads, "(version 1) (rule e (constraint solder_mask_expansion (opt 0.25mm)))") == 1);
    // 2. Severity ignore on solder_mask_expansion still applies opt.
    CHECK(run(setup, two_pads, "(version 1) (rule e (severity ignore) (constraint solder_mask_expansion (opt 0.25mm)))") == 1);
    // 3. Footprint rule (A.Type == 'Footprint') beats board default; pad rule beats footprint rule.
    CHECK(run(setup, two_pads,
              "(version 1) (rule fp (condition \"A.Type == 'Footprint' && A.Reference == 'U1'\") (constraint solder_mask_expansion (opt 0.25mm)))") == 1);
    CHECK(run(setup, two_pads,
              "(version 1)"
              "(rule fp (condition \"A.Type == 'Footprint'\") (constraint solder_mask_expansion (opt 0.25mm)))"
              "(rule pd (condition \"A.Type == 'Pad'\") (constraint solder_mask_expansion (opt 0.05mm)))") == 0);
    // 4. Local footprint override beats custom rules; local pad override (including explicit 0) beats footprint override and rules.
    const std::string fp_override =
        R"((footprint "T:P" (layer "F.Cu") (at 0 0) (property "Reference" "U1") (solder_mask_margin 0.05)
             (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A"))
             (pad "2" smd rect (at 1.35 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 2 "B"))))";
    CHECK(run(setup, fp_override, "(version 1) (rule e (constraint solder_mask_expansion (opt 0.25mm)))") == 0);
    const std::string pad_zero =
        R"((footprint "T:P" (layer "F.Cu") (at 0 0) (property "Reference" "U1") (solder_mask_margin 0.25)
             (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Mask") (solder_mask_margin 0) (net 1 "A"))
             (pad "2" smd rect (at 1.35 0) (size 1 1) (layers "F.Cu" "F.Mask") (solder_mask_margin 0) (net 2 "B"))))";
    CHECK(run(setup, pad_zero, "(version 1) (rule e (constraint solder_mask_expansion (opt 0.25mm)))") == 0);
    // 5. Rule matching pad (or footprint) with only (min ...) yields 0, not board default or footprint rule.
    const std::string big_setup = "(pad_to_mask_clearance 0.25) (solder_mask_min_width 0.1)";
    CHECK(run(big_setup, two_pads, "") == 1);
    CHECK(run(big_setup, two_pads, "(version 1) (rule e (condition \"A.Type == 'Pad'\") (constraint solder_mask_expansion (min 0.01mm)))") == 0);
    CHECK(run(big_setup, two_pads, "(version 1) (rule e (condition \"A.Type == 'Footprint'\") (constraint solder_mask_expansion (min 0.01mm)))") == 0);
    // 6. Layer scoping for pads: F.Mask / *.Mask / L.Layer match; F.Cu / outer / B.Mask do not.
    CHECK(run(setup, two_pads, "(version 1) (rule e (layer \"F.Mask\") (constraint solder_mask_expansion (opt 0.25mm)))") == 1);
    CHECK(run(setup, two_pads, "(version 1) (rule e (layer \"*.Mask\") (constraint solder_mask_expansion (opt 0.25mm)))") == 1);
    CHECK(run(setup, two_pads, "(version 1) (rule e (condition \"L.Layer == 'F.Mask'\") (constraint solder_mask_expansion (opt 0.25mm)))") == 1);
    CHECK(run(setup, two_pads, "(version 1) (rule e (layer \"F.Cu\") (constraint solder_mask_expansion (opt 0.25mm)))") == 0);
    CHECK(run(setup, two_pads, "(version 1) (rule e (layer outer) (constraint solder_mask_expansion (opt 0.25mm)))") == 0);
    CHECK(run(setup, two_pads, "(version 1) (rule e (layer \"B.Mask\") (constraint solder_mask_expansion (opt 0.25mm)))") == 0);
    // Absent F.Mask layer in (layers ...): unscoped rule still applies; layer-scoped rule does not match.
    CHECK(run(setup, two_pads, "(version 1) (rule e (constraint solder_mask_expansion (opt 0.25mm)))", 0, false) == 1);
    CHECK(run(setup, two_pads, "(version 1) (rule e (layer \"B.Mask\") (constraint solder_mask_expansion (opt 0.25mm)))", 0, false) == 0);
    // 7. Negative rule expansion shrinks pad openings; mask-only pad always has 0 expansion.
    CHECK(run(big_setup, two_pads, "(version 1) (rule e (constraint solder_mask_expansion (opt -0.25mm)))") == 0);
    const std::string nonopen_vs_open =
        R"((footprint "T:P" (layer "F.Cu") (at 0 0) (property "Reference" "U1")
             (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "A"))
             (pad "2" smd rect (at 1.35 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 2 "B"))))";
    CHECK(run(setup, nonopen_vs_open, "(version 1) (rule e (constraint solder_mask_expansion (opt 0.25mm)))") == 1);

    // 8. Vias: (layer "F.Cu") and unscoped rules apply; (layer "F.Mask") does not; min-only falls back to board default.
    const std::string two_vias =
        R"((via (at 0 0) (size 1) (drill 0.5) (layers "F.Cu" "B.Cu") (tenting (front no) (back yes)) (net 1))
           (via (at 1.35 0) (size 1) (drill 0.5) (layers "F.Cu" "B.Cu") (tenting (front no) (back yes)) (net 2)))";
    CHECK(run(setup, two_vias, "") == 0);
    CHECK(run(setup, two_vias, "(version 1) (rule v (layer \"F.Cu\") (condition \"A.Type == 'Via'\") (constraint solder_mask_expansion (opt 0.25mm)))") == 1);
    CHECK(run(setup, two_vias, "(version 1) (rule v (layer \"F.Mask\") (condition \"A.Type == 'Via'\") (constraint solder_mask_expansion (opt 0.25mm)))") == 0);
    CHECK(run(big_setup, two_vias, "(version 1) (rule v (condition \"A.Type == 'Via'\") (constraint solder_mask_expansion (opt -0.1mm)))") == 0);
    CHECK(run(big_setup, two_vias, "(version 1) (rule v (condition \"A.Type == 'Via'\") (constraint solder_mask_expansion (min 0.01mm)))") == 1);

    // 9. Open tracks: (layer "F.Cu") applies; (layer "F.Mask") does not; local override beats rule; min-only falls back.
    const std::string two_tracks =
        R"((segment (start 0 -1) (end 0 1) (width 0.5) (layers "F.Cu" "F.Mask") (net 1))
           (segment (start 0.85 -1) (end 0.85 1) (width 0.5) (layers "F.Cu" "F.Mask") (net 2)))";
    CHECK(run(setup, two_tracks, "") == 0);
    CHECK(run(setup, two_tracks, "(version 1) (rule t (layer \"F.Cu\") (condition \"A.Type == 'Track'\") (constraint solder_mask_expansion (opt 0.25mm)))") == 1);
    CHECK(run(setup, two_tracks, "(version 1) (rule t (layer \"F.Mask\") (condition \"A.Type == 'Track'\") (constraint solder_mask_expansion (opt 0.25mm)))") == 0);
    CHECK(run(big_setup, two_tracks, "(version 1) (rule t (condition \"A.Type == 'Track'\") (constraint solder_mask_expansion (min 0.01mm)))") == 1);
    const std::string track_local =
        R"((segment (start 0 -1) (end 0 1) (width 0.5) (layers "F.Cu" "F.Mask") (solder_mask_margin 0.05) (net 1))
           (segment (start 0.85 -1) (end 0.85 1) (width 0.5) (layers "F.Cu" "F.Mask") (solder_mask_margin 0.05) (net 2)))";
    CHECK(run(setup, track_local, "(version 1) (rule t (condition \"A.Type == 'Track'\") (constraint solder_mask_expansion (opt 0.25mm)))") == 0);

    // 10. Copper graphics (F.Cu+F.Mask) and mask-only graphics (F.Mask).
    const std::string cu_graphics =
        R"((gr_rect (start -0.5 -0.5) (end 0.5 0.5) (stroke (width 0)) (fill yes) (layers "F.Cu" "F.Mask") (net 1))
           (gr_rect (start 0.85 -0.5) (end 1.85 0.5) (stroke (width 0)) (fill yes) (layers "F.Cu" "F.Mask") (net 2)))";
    CHECK(run(setup, cu_graphics, "") == 0);
    CHECK(run(setup, cu_graphics, "(version 1) (rule g (layer \"F.Cu\") (condition \"A.Type == 'Graphic'\") (constraint solder_mask_expansion (opt 0.25mm)))") == 1);
    const std::string mask_graphic =
        R"((footprint "T:P" (layer "F.Cu") (at 0 0) (property "Reference" "U1")
             (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A"))
             (pad "2" smd rect (at 2 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 2 "B")))
           (gr_rect (start 0.8 -0.5) (end 1.2 0.5) (stroke (width 0)) (fill yes) (layer "F.Mask")))";
    CHECK(run(setup, mask_graphic, "") == 0);
    CHECK(run(setup, mask_graphic, "(version 1) (rule g (layer \"F.Mask\") (condition \"A.Type == 'Graphic'\") (constraint solder_mask_expansion (opt 0.25mm)))") == 1);

    // 11. B.Mask-only pad expansion rule: KiCad 10.0.9's m_largestClearance polls pads on F_Mask
    // only, so a B.Mask pair outside that search box is skipped unless another item widens it.
    const std::string back_pads =
        R"((footprint "T:P" (layer "B.Cu") (at 0 0) (property "Reference" "U1")
             (pad "1" smd rect (at 0 0) (size 1 1) (layers "B.Cu" "B.Mask") (net 1 "A"))
             (pad "2" smd rect (at 1.35 0) (size 1 1) (layers "B.Cu" "B.Mask") (net 2 "B"))))";
    const std::string back_rule =
        "(version 1) (rule b (layer \"B.Mask\") (condition \"A.Type == 'Footprint' && A.Reference == 'U1'\") "
        "(constraint solder_mask_expansion (opt 0.25mm)))";
    CHECK(run("(pad_to_mask_clearance 0)", back_pads, back_rule) == 0);
    const std::string far_front_pad =
        R"((footprint "T:F" (layer "F.Cu") (at 50 50) (property "Reference" "U2")
             (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Mask") (solder_mask_margin 0.25))))";
    CHECK(run("(pad_to_mask_clearance 0)", back_pads + far_front_pad, back_rule) == 1);

    // 12. SILK_CLEARANCE_CONSTRAINT (project min_silk_clearance and custom silk_clearance rules,
    // including ignore severity and MAXIMUM_CLEARANCE clamping), all-layer graphic mask margins,
    // and DRC_RTREE::QueryColliding shape collision on B.Mask-only expansion rules.
    auto run_silk = [](const std::string& setup_str, const std::string& body, const std::string& dru, double pro_silk = 0) {
        const std::string pcb =
            "(kicad_pcb (version 20241229) (layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal) (38 \"B.Mask\" user) (39 \"F.Mask\" user)) "
            "(setup " + setup_str + ") " + body + ")";
        Board b = read_board(pcb);
        Rules r;
        r.clearance = 0;
        r.silk_clearance = pro_silk;
        if (!dru.empty()) {
            std::vector<std::vector<std::string>> names;
            for (const auto& l : b.copper_layers) names.push_back({l});
            r.custom = std::make_shared<RuleFile>(parse_rule_file(dru, names, nullptr, {}, b.tech_layers));
        }
        return count(run_drc(b, r, {1}), vt::kMaskBridge);
    };
    const std::string back_gap40 =
        R"((footprint "T:P" (layer "B.Cu") (at 0 0) (property "Reference" "BM2")
             (pad "1" smd rect (at 0 0) (size 1 1) (layers "B.Cu" "B.Mask") (net 1 "A"))
             (pad "2" smd rect (at 1.4 0) (size 1 1) (layers "B.Cu" "B.Mask") (net 2 "B"))))";
    const std::string bmask_exp60 =
        "(version 1) (rule b (layer \"B.Mask\") (constraint solder_mask_expansion (opt 0.6mm)))";
    // Without silk clearance: largest = 2*0.05 + 0.1 = 0.2 < 0.4 -> 0 findings.
    CHECK(run_silk(setup, back_gap40, bmask_exp60) == 0);
    // Project min_silk_clearance = 0.5 mm raises largest to 0.5 > 0.4 -> 1 finding.
    CHECK(run_silk(setup, back_gap40, bmask_exp60, 500000) == 1);
    // Custom silk_clearance (min 0.5mm) raises largest -> 1; (severity ignore) still raises it -> 1.
    CHECK(run_silk(setup, back_gap40, bmask_exp60 + " (rule s (constraint silk_clearance (min 0.5mm)))") == 1);
    CHECK(run_silk(setup, back_gap40, bmask_exp60 + " (rule s (severity ignore) (constraint silk_clearance (min 0.5mm)))") == 1);
    // Custom silk_clearance with (opt ...) only or unitless (min ...) does not raise largest -> 0.
    CHECK(run_silk(setup, back_gap40, bmask_exp60 + " (rule s (constraint silk_clearance (opt 0.5mm)))") == 0);
    CHECK(run_silk(setup, back_gap40, bmask_exp60 + " (rule s (constraint silk_clearance (min 500000)))") == 0);
    // Rejected .kicad_dru with parse errors does not contribute silk_clearance.
    CHECK(run_silk(setup, back_gap40, bmask_exp60 + " (rule s (constraint silk_clearance (min 0.5mm))) (bad)", 0) == 0);
    // Diagonal B.Mask pair: bbox gap 0.25 < 0.30 = largest, Euclidean gap 0.3536 > 0.30 -> 0 findings.
    const std::string back_diag =
        R"((footprint "T:P" (layer "B.Cu") (at 0 0) (property "Reference" "BM2")
             (pad "1" smd rect (at 0 0) (size 1 1) (layers "B.Cu" "B.Mask") (net 1 "A"))
             (pad "2" smd rect (at 1.25 1.25) (size 1 1) (layers "B.Cu" "B.Mask") (net 2 "B"))))";
    const std::string setup_cap30 = "(pad_to_mask_clearance 0.05) (solder_mask_min_width 0.2)";
    CHECK(run_silk(setup_cap30, back_diag, bmask_exp60) == 0);
    // Raising largest above 0.3536 mm via silk_clearance admits the diagonal pair -> 1 finding.
    CHECK(run_silk(setup_cap30, back_diag, bmask_exp60, 400000) == 1);
    // Non-copper/non-mask graphics (gr_line and fp_line on F.SilkS, skipped or with local margin)
    // fold their solder mask expansion into m_largestClearance.
    const std::string gr_silk = R"((gr_line (start 20 20) (end 25 20) (stroke (width 0.1)) (layer "F.SilkS") (solder_mask_margin 0.25)))";
    CHECK(run_silk("(pad_to_mask_clearance 0) (solder_mask_min_width 0)", back_gap40, bmask_exp60) == 0);
    CHECK(run_silk("(pad_to_mask_clearance 0) (solder_mask_min_width 0)", back_gap40 + gr_silk, bmask_exp60) == 1);
    const std::string fzero_b60 =
        "(version 1) (rule f (layer \"F.Mask\") (constraint solder_mask_expansion (opt 0mm)))"
        " (rule b (layer \"B.Mask\") (constraint solder_mask_expansion (opt 0.6mm)))";
    const std::string fp_silk_skipped =
        R"((footprint "T:S" (layer "F.Cu") (at 50 50) (property "Reference" "S1")
             (fp_line (start 0 0) (end 1 0) (stroke (width 0.1)) (layer "F.SilkS"))))";
    CHECK(run_silk("(pad_to_mask_clearance 0.25) (solder_mask_min_width 0)", back_gap40, fzero_b60) == 0);
    CHECK(run_silk("(pad_to_mask_clearance 0.25) (solder_mask_min_width 0)", back_gap40 + fp_silk_skipped, fzero_b60) == 1);
    const std::string fp_silk_local =
        R"((footprint "T:S" (layer "F.Cu") (at 50 50) (property "Reference" "S1")
             (fp_line (start 0 0) (end 1 0) (stroke (width 0.1)) (layer "F.SilkS") (solder_mask_margin 0.25))))";
    CHECK(run_silk("(pad_to_mask_clearance 0) (solder_mask_min_width 0)", back_gap40 + fp_silk_local, bmask_exp60) == 1);

    // 13. Non-copper/non-mask shapes (F.Fab, F.SilkS, Edge.Cuts) and single-layer tracks/arcs
    // evaluate custom solder_mask_expansion rules into m_largestClearance unless a local
    // solder_mask_margin override is present (KiCad 10.0.9 pcb_shape.cpp:209-233, drc_engine.cpp:1291).
    auto run_other = [](const std::string& setup_str, const std::string& body, const std::string& dru) {
        const std::string pcb =
            "(kicad_pcb (version 20241229) (layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal) (37 \"F.SilkS\" user) "
            "(38 \"B.Mask\" user) (39 \"F.Mask\" user) (44 \"Edge.Cuts\" user) (49 \"F.Fab\" user)) "
            "(setup " + setup_str + ") " + body + ")";
        Board b = read_board(pcb);
        Rules r;
        r.clearance = 0;
        if (!dru.empty()) {
            std::vector<std::vector<std::string>> names;
            for (const auto& l : b.copper_layers) names.push_back({l});
            r.custom = std::make_shared<RuleFile>(parse_rule_file(dru, names, nullptr, {}, b.tech_layers));
            REQUIRE(r.custom->errors.empty());
        }
        return count(run_drc(b, r, {1}), vt::kMaskBridge);
    };
    const std::string neg_diag_pads =
        R"((footprint "T:P" (layer "F.Cu") (at 0 0) (property "Reference" "U1")
             (pad "1" smd rect (at 0 0) (size 2 2) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.9) (net 1 "A"))
             (pad "2" smd circle (at 1.55 1.55) (size 0.4 0.4) (layers "F.Cu" "F.Mask") (solder_mask_margin -0.2) (net 2 "B"))))";
    const std::string zero_setup = "(pad_to_mask_clearance 0) (solder_mask_min_width 0)";
    // AG1 reproducer 1: gr_line on F.Fab + custom rule on F.Fab.
    const std::string fab_gr = R"((gr_line (start 20 20) (end 22 20) (stroke (width 0.1)) (layer "F.Fab")))";
    CHECK(run_other(zero_setup, neg_diag_pads + fab_gr, "") == 0);
    CHECK(run_other(zero_setup, neg_diag_pads + fab_gr,
                    "(version 1) (rule big (layer \"F.Fab\") (constraint solder_mask_expansion (opt 1mm)))") == 1);
    // AG1 reproducer 2: skipped fp_line on F.SilkS + custom rule (unscoped, layer, footprint condition, and group).
    const std::string silk_fp =
        R"((footprint "T:S" (layer "F.Cu") (at 20 20) (property "Reference" "S1")
             (fp_line (start 0 0) (end 2 0) (stroke (width 0.1)) (layer "F.SilkS"))
             (fp_line (start 0 1) (end 2 1) (stroke (width 0.1)) (layer "F.SilkS"))))";
    CHECK(run_other(zero_setup, neg_diag_pads + silk_fp,
                    "(version 1) (rule big (constraint solder_mask_expansion (opt 1mm)))") == 1);
    CHECK(run_other(zero_setup, neg_diag_pads + silk_fp,
                    "(version 1) (rule big (layer \"F.SilkS\") (condition \"A.memberOfFootprint('S1') && A.Type == 'Graphic'\") "
                    "(constraint solder_mask_expansion (opt 1mm)))") == 1);
    const std::string silk_fp_grp =
        R"((footprint "T:S" (layer "F.Cu") (at 20 20) (property "Reference" "S1")
             (fp_line (start 0 0) (end 2 0) (stroke (width 0.1)) (layer "F.SilkS") (uuid "11111111-1111-1111-1111-111111111111"))
             (group "G1" (uuid "22222222-2222-2222-2222-222222222222") (members "11111111-1111-1111-1111-111111111111"))))";
    CHECK(run_other(zero_setup, neg_diag_pads + silk_fp_grp,
                    "(version 1) (rule big (condition \"A.memberOfGroup('G1')\") (constraint solder_mask_expansion (opt 1mm)))") == 1);
    // AG1 reproducer 3: gr_line on Edge.Cuts + custom rule.
    const std::string edge_gr = R"((gr_line (start 0 0) (end 30 0) (stroke (width 0.1)) (layer "Edge.Cuts")))";
    CHECK(run_other(zero_setup, neg_diag_pads + edge_gr,
                    "(version 1) (rule big (constraint solder_mask_expansion (opt 1mm)))") == 1);
    // Rect width condition on F.Fab gr_rect and F.SilkS fp_rect.
    const std::string fab_rect = R"((gr_rect (start 20 20) (end 25 22) (stroke (width 0.1)) (layer "F.Fab")))";
    CHECK(run_other(zero_setup, neg_diag_pads + fab_rect,
                    "(version 1) (rule big (layer \"F.Fab\") (condition \"A.Width == 5mm\") (constraint solder_mask_expansion (opt 1mm)))") == 1);
    const std::string silk_fp_rect =
        R"((footprint "T:S" (layer "F.Cu") (at 20 20) (property "Reference" "S1")
             (fp_rect (start 0 0) (end 5 2) (stroke (width 0.1)) (layer "F.SilkS"))))";
    CHECK(run_other(zero_setup, neg_diag_pads + silk_fp_rect,
                    "(version 1) (rule big (layer \"F.SilkS\") (condition \"A.Width == 5mm\") (constraint solder_mask_expansion (opt 1mm)))") == 1);
    // Local solder_mask_margin override on gr_line beats custom solder_mask_expansion rule (negative and zero).
    const std::string fab_local_neg = R"((gr_line (start 20 20) (end 22 20) (stroke (width 0.1)) (layer "F.Fab") (solder_mask_margin -0.5)))";
    CHECK(run_other(zero_setup, neg_diag_pads + fab_local_neg,
                    "(version 1) (rule big (layer \"F.Fab\") (constraint solder_mask_expansion (opt 1mm)))") == 0);
    const std::string fab_local_zero = R"((gr_line (start 20 20) (end 22 20) (stroke (width 0.1)) (layer "F.Fab") (solder_mask_margin 0)))";
    CHECK(run_other(zero_setup, neg_diag_pads + fab_local_zero,
                    "(version 1) (rule big (layer \"F.Fab\") (constraint solder_mask_expansion (opt 1mm)))") == 0);
    // Custom rule shrinking F.Fab gr_line from positive pad_to_mask_clearance down to 0 prevents false widening.
    CHECK(run_other("(pad_to_mask_clearance 0.5) (solder_mask_min_width 0)", neg_diag_pads + fab_gr,
                    "(version 1) (rule shrink (layer \"F.Fab\") (constraint solder_mask_expansion (opt 0mm)))") == 0);
    // Single-layer track and arc: local solder_mask_margin beats custom rule; without local override, custom rule applies.
    const std::string trk_local_neg = R"((segment (start 25 10) (end 30 10) (width 0.2) (layer "B.Cu") (solder_mask_margin -0.5) (net 0)))";
    const std::string arc_local_neg = R"((arc (start 25 15) (mid 27 17) (end 29 15) (width 0.2) (layer "F.Cu") (solder_mask_margin -0.5) (net 0)))";
    CHECK(run_other(zero_setup, neg_diag_pads + trk_local_neg + arc_local_neg,
                    "(version 1) (rule big (constraint solder_mask_expansion (opt 1mm)))") == 0);
    const std::string trk_no_local = R"((segment (start 25 10) (end 30 10) (width 0.2) (layer "B.Cu") (net 0)))";
    CHECK(run_other(zero_setup, neg_diag_pads + trk_no_local,
                    "(version 1) (rule big (layer \"B.Cu\") (condition \"A.Type == 'Track'\") (constraint solder_mask_expansion (opt 1mm)))") == 1);
    // Custom silk_clearance (min 600mm) is not clamped in QueryWorstConstraint (matches KiCad 10.0.9).
    const std::string wide_back =
        R"((footprint "T:P" (layer "B.Cu") (at 0 0) (property "Reference" "U1")
             (pad "1" smd rect (at 0 0) (size 1 1) (layers "B.Cu" "B.Mask") (net 1 "A"))
             (pad "2" smd rect (at 550 0) (size 1 1) (layers "B.Cu" "B.Mask") (net 2 "B"))))";
    CHECK(run_other(zero_setup, wide_back,
                    "(version 1) (rule b (layer \"B.Mask\") (constraint solder_mask_expansion (opt 300mm))) "
                    "(rule s (constraint silk_clearance (min 600mm)))") == 1);
}

TEST_CASE("Custom bridged_mask and solder_mask_sliver constraints match KiCad 10.0.9", "[drc][mask]") {
    auto run = [](const std::string& body, const std::string& dru, double mask_to_copper = 0) {
        const std::string pcb =
            "(kicad_pcb (version 20241229) (layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal) (38 \"B.Mask\" user) (39 \"F.Mask\" user)) "
            "(setup (pad_to_mask_clearance 0.05) (solder_mask_min_width 0.1)) " + body + ")";
        Board b = read_board(pcb);
        Rules r;
        r.clearance = 0;
        r.mask_to_copper = mask_to_copper;
        if (!dru.empty()) {
            std::vector<std::vector<std::string>> names;
            for (const auto& l : b.copper_layers) names.push_back({l});
            auto f = std::make_shared<RuleFile>(parse_rule_file(dru, names, nullptr, {}, b.tech_layers));
            INFO((f->errors.empty() ? std::string() : f->errors[0]));
            REQUIRE(f->errors.empty());
            r.custom = std::move(f);
        }
        return run_drc(b, r, {1});
    };

    const std::string pair =
        R"((footprint "T:P" (layer "F.Cu") (at 0 0) (property "Reference" "U1")
             (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A"))
             (pad "2" smd rect (at 1.1 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 2 "B"))))";

    // Both ignored -> suppressed; only one ignored -> reported; warning/exclusion -> still error; later error wins.
    CHECK(count(run(pair, ""), vt::kMaskBridge) == 1);
    CHECK(count(run(pair, "(version 1) (rule b (severity ignore) (constraint bridged_mask))"), vt::kMaskBridge) == 0);
    CHECK(count(run(pair, "(version 1) (rule b (condition \"A.Pad_Number == '1'\") (severity ignore) (constraint bridged_mask))"), vt::kMaskBridge) == 1);
    DrcResult warn = run(pair, "(version 1) (rule b (severity warning) (constraint bridged_mask))");
    REQUIRE(count(warn, vt::kMaskBridge) == 1);
    const auto mb = std::find_if(warn.violations.begin(), warn.violations.end(),
                                 [](const Violation& v) { return v.type == vt::kMaskBridge; });
    REQUIRE(mb != warn.violations.end());
    CHECK(mb->severity == "error");
    CHECK(count(run(pair, "(version 1) (rule b (severity exclusion) (constraint bridged_mask))"), vt::kMaskBridge) == 1);
    CHECK(count(run(pair, "(version 1) (rule b1 (severity ignore) (constraint bridged_mask)) (rule b2 (severity error) (constraint bridged_mask))"),
                vt::kMaskBridge) == 1);
    // Layer scoping and no footprint inheritance for bridged_mask.
    CHECK(count(run(pair, "(version 1) (rule b (layer \"F.Mask\") (severity ignore) (constraint bridged_mask))"), vt::kMaskBridge) == 0);
    CHECK(count(run(pair, "(version 1) (rule b (layer \"B.Mask\") (severity ignore) (constraint bridged_mask))"), vt::kMaskBridge) == 1);
    CHECK(count(run(pair, "(version 1) (rule b (condition \"A.Type == 'Footprint'\") (severity ignore) (constraint bridged_mask))"), vt::kMaskBridge) == 1);

    // Copper-to-aperture (covered track vs open pad): F.Mask alone does not ignore the track on F.Cu.
    const std::string trk_pad =
        R"((footprint "T:P" (layer "F.Cu") (at 0 0) (property "Reference" "U1")
             (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A")))
           (segment (start 0.65 -1) (end 0.65 1) (width 0.2) (layer "F.Cu") (net 2)))";
    // The pad expansion takes up the exact gap. Rule distances are in nm.
    CHECK(count(run(trk_pad, "", 0), vt::kMaskBridge) == 0);
    CHECK(count(run(trk_pad, "", 1), vt::kMaskBridge) == 1);
    CHECK(count(run(trk_pad, "", 50000), vt::kMaskBridge) == 1);
    CHECK(count(run(trk_pad, "(version 1) (rule b (layer \"F.Mask\") (severity ignore) (constraint bridged_mask))", 50000), vt::kMaskBridge) == 1);
    CHECK(count(run(trk_pad, "(version 1) (rule b (severity ignore) (constraint bridged_mask))", 50000), vt::kMaskBridge) == 0);

    // Mask-only apertures (graphic and text) are suppressed when ignored alone.
    const std::string mask_ap =
        R"((footprint "T:P" (layer "F.Cu") (at 0 0) (property "Reference" "U1")
             (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A"))
             (pad "2" smd rect (at 1.5 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 2 "B")))
           (gr_rect (start 0.45 -0.5) (end 1.05 0.5) (stroke (width 0)) (fill yes) (layer "F.Mask")))";
    CHECK(count(run(mask_ap, ""), vt::kMaskBridge) == 1);
    CHECK(count(run(mask_ap, "(version 1) (rule b (condition \"A.Type == 'Graphic'\") (severity ignore) (constraint bridged_mask))"), vt::kMaskBridge) == 0);

    const std::string mask_txt =
        R"((footprint "T:P" (layer "F.Cu") (at 0 0) (property "Reference" "U1")
             (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A"))
             (pad "2" smd rect (at 1.4 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 2 "B")))
           (gr_text "X" (at 0.7 0) (layer "F.Mask") (effects (font (size 1 1) (thickness 0.15)))))";
    CHECK(count(run(mask_txt, ""), vt::kMaskBridge) == 1);
    CHECK(count(run(mask_txt, "(version 1) (rule b (condition \"A.Type == 'Text'\") (severity ignore) (constraint bridged_mask))"), vt::kMaskBridge) == 0);

    // Pad vs zone fill is NOT suppressed by bridged_mask (severity ignore).
    const std::string pad_zone =
        R"((footprint "T:P" (layer "F.Cu") (at 0 0) (property "Reference" "U1")
             (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A")))
           (zone (net 2) (layer "F.Cu") (fill yes) (filled_polygon (layer "F.Cu") (pts (xy 0.52 -1) (xy 3 -1) (xy 3 1) (xy 0.52 1)))))";
    CHECK(count(run(pad_zone, "(version 1) (rule b (severity ignore) (constraint bridged_mask))", 50000), vt::kMaskBridge) == 1);

    // Via and copper graphic pairs are also suppressed when both sides are ignored.
    const std::string via_pair =
        R"((via (at 0 0) (size 1) (drill 0.5) (layers "F.Cu" "B.Cu") (tenting (front no) (back yes)) (net 1))
           (via (at 1.1 0) (size 1) (drill 0.5) (layers "F.Cu" "B.Cu") (tenting (front no) (back yes)) (net 2)))";
    CHECK(count(run(via_pair, "(version 1) (rule b (severity ignore) (constraint bridged_mask))"), vt::kMaskBridge) == 0);
    const std::string gr_pair =
        R"((gr_rect (start -0.5 -0.5) (end 0.5 0.5) (stroke (width 0)) (fill yes) (layers "F.Cu" "F.Mask") (net 1))
           (gr_rect (start 0.6 -0.5) (end 1.6 0.5) (stroke (width 0)) (fill yes) (layers "F.Cu" "F.Mask") (net 2)))";
    CHECK(count(run(gr_pair, "(version 1) (rule b (severity ignore) (constraint bridged_mask))"), vt::kMaskBridge) == 0);

    // solder_mask_sliver is parsed and applied, producing no extra findings in KiCad 10.0.9.
    const std::string wide_pair =
        R"((footprint "T:P" (layer "F.Cu") (at 0 0) (property "Reference" "U1")
             (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 1 "A"))
             (pad "2" smd rect (at 1.5 0) (size 1 1) (layers "F.Cu" "F.Mask") (net 2 "B"))))";
    CHECK(count(run(wide_pair, "(version 1) (rule s (constraint solder_mask_sliver (min 1mm)))"), vt::kMaskBridge) == 0);
}

TEST_CASE("Hidden mask fields do not form solder mask bridges, while text boxes and gr_text do", "[drc][mask]") {
    for (const char* mw : {"0", "0.2"}) {
        const auto b = read_board(std::string(R"((kicad_pcb (version 20241229)
            (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (1 F.Mask user) (25 Edge.Cuts user))
            (net 0 "") (net 1 A) (net 2 B)
            (setup (pad_to_mask_clearance 0) (solder_mask_min_width )") + mw + R"())
            (gr_rect (start 0 0) (end 60 30) (stroke (width 0.05) (type default)) (fill no) (layer Edge.Cuts))
            (segment (start 8 9.7) (end 12 9.7) (width 0.2) (layer F.Cu) (net 1))
            (segment (start 8 10.3) (end 12 10.3) (width 0.2) (layer F.Cu) (net 2))
            (segment (start 18 9.7) (end 22 9.7) (width 0.2) (layer F.Cu) (net 1))
            (segment (start 18 10.3) (end 22 10.3) (width 0.2) (layer F.Cu) (net 2))
            (segment (start 28 9.7) (end 32 9.7) (width 0.2) (layer F.Cu) (net 1))
            (segment (start 28 10.3) (end 32 10.3) (width 0.2) (layer F.Cu) (net 2))
            (segment (start 38 9.7) (end 42 9.7) (width 0.2) (layer F.Cu) (net 1))
            (segment (start 38 10.3) (end 42 10.3) (width 0.2) (layer F.Cu) (net 2))
            (segment (start 48 9.7) (end 52 9.7) (width 0.2) (layer F.Cu) (net 1))
            (segment (start 48 10.3) (end 52 10.3) (width 0.2) (layer F.Cu) (net 2))
            (footprint F (layer F.Cu) (at 10 10)
                (property "UserProp" "I" (at 0 0) (layer F.Mask) (hide yes) (effects (font (size 2 2) (thickness 0.3))))
                (fp_text user "I" (at 10 0) (layer F.Mask) hide (effects (font (size 2 2) (thickness 0.3))))
                (fp_text_box "I" (start 19 -1) (end 21 1) (layer F.Mask) (border yes) (stroke (width 0.2))
                    (effects (font (size 1.5 1.5) (thickness 0.2)) (hide yes))))
            (gr_text "I" (at 40 10) (layer F.Mask) (effects (font (size 2 2) (thickness 0.3)) (hide yes)))
            (gr_text_box "I" (start 49 9) (end 51 11) (layer F.Mask) (border no)
                (effects (font (size 1.5 1.5) (thickness 0.2)) (hide yes)))))");
        Rules r;
        r.clearance = 0;
        const auto res = run_drc(b, r);
        const auto bridges = std::count_if(res.violations.begin(), res.violations.end(),
                                           [](const Violation& v) { return v.type == vt::kMaskBridge; });
        // Only fp_text_box, gr_text and gr_text_box bridge the two tracks; hidden property
        // and fp_text user are skipped as invisible PCB_FIELD_T items.
        CHECK(bridges == 3);
    }
}

TEST_CASE("items survive a missing parent footprint in the checker and reports", "[drc][bounds]") {
    Pcb pcb;
    pcb.raw(R"((footprint "X" (layer F.Cu) (at 0 0)
        (fp_text user "tiny" (layer F.Cu) (effects (font (size 0.2 0.2))))
        (fp_line (start 0 0) (end 2 0) (layer F.Cu) (width 0.2))
        (fp_line (start 0 0) (end 0 2) (layer Edge.Cuts) (width 0.1))
        (pad "1" thru_hole circle (at 0 0) (size 1 1) (drill 0.4) (layers "*.Cu") (net 1))
        (pad "2" smd rect (at 0.2 0) (size 1 1) (layers F.Cu) (net 2))
        (zone (layer F.Cu) (keepout (pads not_allowed))
              (polygon (pts (xy -1 -1) (xy 1 -1) (xy 1 1) (xy -1 1))))))");
    Board b = read_board(pcb.str());
    REQUIRE(b.footprints.size() == 1);
    REQUIRE(b.texts.size() == 1);
    REQUIRE(b.graphics.size() == 1);
    REQUIRE(b.edges.size() == 1);
    REQUIRE(b.pads.size() == 2);
    REQUIRE(b.zones.size() == 1);
    SECTION("clear the parent list, leaving all five kinds of child behind") {
        b.footprints.clear();
    }
    SECTION("a nonempty list can also be too short") {
        b.texts[0].footprint = b.graphics[0].footprint = b.edges[0].footprint = 1;
        b.pads[0].footprint = b.pads[1].footprint = b.zones[0].footprint = 1;
    }
    auto rules = quiet_rules();
    rules.edge_clearance = 100000;
    rules.custom = std::make_shared<RuleFile>(parse_rule_file(
        R"((version 1) (rule tiny (condition "!A.Locked") (constraint text_height (min 1mm))))", {}));
    REQUIRE(rules.custom->errors.empty());
    const auto result = run_drc(b, rules);
    CHECK(count(result, vt::kTextHeight) == 1);
    CHECK(count(result, vt::kShorting) >= 1);
    CHECK(count(result, vt::kNotAllowed) == 2);
    std::ostringstream json;
    write_json(json, b, rules, result, "missing-parent");
    CHECK(json.str().find("? pad 1") != std::string::npos);
    CHECK_FALSE(make_kicad_report(b, rules, result, "missing-parent").violations.empty());
}

TEST_CASE("invalid board indices fail before derived tables use them", "[drc][bounds]") {
    Pcb pcb;
    pcb.edge_rect(0, 0, 10, 10).segment(1, 1, 2, 1, 0.2, "F.Cu", "GND").via(2, 1, 1, 0.4, "GND");
    pcb.raw(R"((footprint "X" (layer F.Cu) (at 1 1)
                (pad "1" smd rect (size 1 1) (layers F.Cu) (net 1))))");
    Board b = read_board(pcb.str());
    auto& fp = b.footprints.at(0);
    SECTION("pad vector shortened") { b.pads.clear(); }
    SECTION("negative start") { fp.first_pad = -1; }
    SECTION("negative count") { fp.pad_count = -1; }
    SECTION("signed overflow") { fp.first_pad = std::numeric_limits<int>::max(); }
    SECTION("track net") { b.tracks.at(0).net = -1; }
    SECTION("via net") { b.vias.at(0).net = static_cast<int>(b.nets.size()); }
    SECTION("pad net") { b.pads.at(0).net = 42; }
    SECTION("zone net") { b.zones.emplace_back().net = 42; }
    SECTION("graphic net") { b.graphics.emplace_back().net = 42; }
    SECTION("deleted net table") { b.nets.clear(); }
    SECTION("outline index") { b.edges.at(0).item = -1; }
    SECTION("deleted outline fill") {
        b.edges.at(0).filled = true;
        b.edges.at(0).fill_poly = 0;
    }
    SECTION("missing outline area owner") { b.edge_areas.push_back({1, {}, {}, 0}); }
    SECTION("layer count") { b.tech_layers.clear(); b.enabled_other_layers = 1; }
    SECTION("missing pad shape") { b.pads.at(0).copper.clear(); }
    SECTION("padstack index") { b.pads.at(0).layer_shape = {1}; }
    CHECK_THROWS_AS(run_drc(b, quiet_rules()), std::invalid_argument);
}

TEST_CASE("reports reject stale item and split cluster zone indices", "[drc][bounds]") {
    Board b;
    const int net = b.net_id("N");
    b.zones.resize(1);
    DrcResult result;
    std::ostringstream json;
    SECTION("split cluster zone") {
        result.split_clusters.push_back({net, {}, {1}});
    }
    SECTION("zone finding") {
        auto& v = result.violations.emplace_back();
        v.type = vt::kClearance;
        v.severity = "error";
        v.items = {{ItemKind::Zone, 0}, {ItemKind::Zone, 1}};
        CHECK_THROWS_AS(make_kicad_report(b, {}, result, "stale"), std::out_of_range);
    }
    CHECK_THROWS_AS(write_json(json, b, {}, result, "stale"), std::out_of_range);
}

TEST_CASE("pre-KiCad-6 Edge.Cuts rings follow KiCad's edge R-tree rejection", "[drc][edge]") {
    // A 0.2 mm near-360 ring with board edge clearance 0.5 mm and a custom rule at 1.0 mm
    // (m_largestEdgeClearance = 1.0 mm). A track whose endpoints are within 1.1 - 0.2 = 0.9 mm
    // of the centre is dropped by m_edgesTree.QueryColliding, while a two-part custom pad with
    // one part inside the blind zone and another part colliding outside still reports.
    auto make = [](const std::string& extra_copper) {
        Pcb p(false);
        p.edge_rect(0, 0, 80, 60);
        p.raw("(gr_arc (start 20 20) (end 20.2 20) (angle 359) (layer \"Edge.Cuts\") (width 0.05) (uuid \"ring\"))");
        p.raw("(gr_arc (start 40 20) (end 40 20) (angle 90) (layer \"Edge.Cuts\") (width 0.05) (uuid \"zero\"))");
        p.raw(extra_copper);
        return read_board(p.str());
    };
    Rules rules = quiet_rules();
    rules.edge_clearance = 500000;
    rules.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1)\n"
        "(rule \"wide\" (condition \"A.Type == 'Graphic' && A.Position_X == 70mm\") (constraint edge_clearance (min 1.0mm)))\n",
        {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(rules.custom->errors.empty());

    // Track in the 0.2 mm ring's blind zone at m_largestEdgeClearance = 1.0 mm + track near zero-radius ring: both skipped.
    {
        const Board b = make(
            "(segment (start 20.6 19.8) (end 20.6 20.2) (width 0.2) (layer \"F.Cu\") (net 1) (uuid \"t1\"))"
            "(segment (start 40.25 19.8) (end 40.25 20.2) (width 0.1) (layer \"F.Cu\") (net 1) (uuid \"t2\"))");
        CHECK(count(run_drc(b, rules), vt::kEdgeClearance) == 0);
    }
    // Without the 1.0 mm rule, edge_look_margin = 0.5 mm (in = 0.6 - 0.2 = 0.4 mm < 0.632 mm), so t1 reports.
    {
        Rules plain = quiet_rules();
        plain.edge_clearance = 500000;
        const Board b = make("(segment (start 20.6 19.8) (end 20.6 20.2) (width 0.2) (layer \"F.Cu\") (net 1) (uuid \"t1\"))");
        CHECK(count(run_drc(b, plain), vt::kEdgeClearance) == 1);
    }
    // Custom pad with one segment inside the ring's blind zone and a second segment hitting the ring at edge_look_margin.
    {
        const Board b = make(
            "(footprint \"U1\" (layer \"F.Cu\") (at 20 20 0)"
            " (pad \"1\" smd custom (at 0 0) (size 0.1 0.1) (layers \"F.Cu\") (net 1 \"GND\")"
            "  (primitives"
            "   (gr_line (start 0.6 -0.2) (end 0.6 0.2) (width 0.2))"
            "   (gr_line (start 0.5 -1.1) (end 0.5 1.1) (width 0.2)))))");
        CHECK(count(run_drc(b, rules), vt::kEdgeClearance) == 1);
    }
    // Multi-part copper graphic (unfilled gr_rect) with one side inside the blind zone and another outside hitting the ring.
    {
        const Board b = make(
            "(gr_rect (start 20.6 19.8) (end 21.3 20.2) (stroke (width 0.2) (type solid)) (fill none) (layer \"F.Cu\") (uuid \"g1\"))");
        CHECK(count(run_drc(b, rules), vt::kEdgeClearance) == 1);
    }
}

TEST_CASE("filled rounded gr_rect broad-phase box covers exact rectangle bounds", "[drc][edge]") {
    // Seed 2470: chorded outline sags ~510 nm inside y = 0.299499 mm, past the 0.3 mm edge limit,
    // while round_rect_hit measures exact 299,499 nm.
    Pcb p;
    p.raw(R"((gr_rect (start 0 0) (end 40 20) (stroke (width 0.05)) (fill no) (layer "Edge.Cuts")))");
    p.raw(R"((gr_rect (start 12.988443 2.848701) (end 11.869779 0.299499) (radius 0.559332)
        (stroke (width 0) (type solid)) (fill yes) (layer "F.Cu") (net 1)))");
    Rules rules = quiet_rules();
    rules.edge_clearance = 300000;
    const DrcResult r = check(p.str(), rules);
    CHECK(count(r, vt::kEdgeClearance) == 1);
}

TEST_CASE("net-tie compound sub-shape order and KiCad collision positions", "[drc][net_tie]") {
    auto run_fp = [](const std::string& fp) {
        Pcb p;
        p.raw("(net 1 \"A\") (net 2 \"B\")");
        p.raw(fp);
        Rules rules = quiet_rules();
        rules.clearance = 200000;
        return check(p.str(), rules);
    };
    // 1. Filled fp_rect + stroke overlapping a circle pad: filled polygon (sub_order 0) is exempt
    // at actual == 0 and suppresses the stroke segments (sub_order 1..4) at actual == 0.
    {
        const DrcResult r = run_fp(R"((footprint "t:T1" (layer "F.Cu") (at 10 10 0)
            (net_tie_pad_groups "1,2")
            (fp_rect (start -0.2 -0.2) (end 0.2 1.2) (stroke (width 0.1)) (fill yes) (layer "F.Cu") (uuid "00000000-0000-0000-0000-000000000001"))
            (pad "1" smd circle (at 0 0 0) (size 1 1) (layers "F.Cu") (net 1 "A") (uuid "00000000-0000-0000-0000-000000000002"))
            (pad "2" smd circle (at 3 0 0) (size 1 1) (layers "F.Cu") (net 2 "B") (uuid "00000000-0000-0000-0000-000000000003"))))");
        CHECK(count(r, vt::kShorting) == 0);
        CHECK(count(r, vt::kClearance) == 0);
    }
    // 2. Non-exempt earlier stroke beats later exempt stroke at equal actual == 0.
    {
        const DrcResult r = run_fp(R"((footprint "t:T1b" (layer "F.Cu") (at 10 10 0)
            (net_tie_pad_groups "1")
            (fp_poly (pts (xy 0.52 -0.2) (xy 0.52 0.2) (xy 0 0.2) (xy 0 -0.2))
                (stroke (width 0.1)) (fill no) (layer "F.Cu") (uuid "00000000-0000-0000-0000-000000000001"))
            (pad "1" smd rect (at 0 0 0) (size 1 1) (layers "F.Cu") (net 1 "A") (uuid "00000000-0000-0000-0000-000000000002"))))");
        // Stroke 0 (x=0.52) is outside the rect pad [x <= 0.5], while stroke 2 (x=0) is inside;
        // stroke 0 has actual == 0 with aLocation on the rect pad boundary (exempt) -> no short.
        CHECK(count(r, vt::kShorting) == 0);
    }
    // 3. Rotated rect pad (SHAPE_SIMPLE) vs fp_line (SHAPE_SEGMENT): aLocation on polygon (inside pad -> exempt).
    {
        const DrcResult r = run_fp(R"((footprint "t:T2" (layer "F.Cu") (at 10 10 30)
            (net_tie_pad_groups "1")
            (fp_line (start 0.68 -0.2) (end 0.68 0.2) (stroke (width 0.1)) (layer "F.Cu") (uuid "00000000-0000-0000-0000-000000000001"))
            (pad "1" smd rect (at 0 0 30) (size 1 1) (layers "F.Cu") (net 1 "A") (uuid "00000000-0000-0000-0000-000000000002"))))");
        CHECK(count(r, vt::kClearance) == 0);
    }
    // 4. Filled fp_poly vs oval pad: aLocation on fp_poly (outside pad -> clearance).
    {
        const DrcResult r = run_fp(R"((footprint "t:T3" (layer "F.Cu") (at 10 10 0)
            (net_tie_pad_groups "1")
            (fp_poly (pts (xy 0.62 -0.2) (xy 1.2 -0.2) (xy 1.2 0.2) (xy 0.62 0.2))
                (stroke (width 0)) (fill yes) (layer "F.Cu") (uuid "00000000-0000-0000-0000-000000000001"))
            (pad "1" smd oval (at 0 0 0) (size 1 0.6) (layers "F.Cu") (net 1 "A") (uuid "00000000-0000-0000-0000-000000000002"))))");
        CHECK(count(r, vt::kClearance) == 1);
    }
    // 5. Poly vs Poly UUID ordering: lower-UUID polygon owns aLocation (pad lower -> exempt, poly lower -> clearance).
    auto poly_vs_poly = [&](const char* poly_uuid, const char* pad_uuid) {
        return count(run_fp(std::string(R"((footprint "t:T4" (layer "F.Cu") (at 10 10 30)
            (net_tie_pad_groups "1")
            (fp_poly (pts (xy 0.62 -0.2) (xy 1.2 -0.2) (xy 1.2 0.2) (xy 0.62 0.2))
                (stroke (width 0)) (fill yes) (layer "F.Cu") (uuid ")") + poly_uuid + R"("))
            (pad "1" smd rect (at 0 0 30) (size 1 1) (layers "F.Cu") (net 1 "A") (uuid ")" + pad_uuid + R"("))))"), vt::kClearance);
    };
    CHECK(poly_vs_poly("00000000-0000-0000-0000-000000000002", "00000000-0000-0000-0000-000000000001") == 0);
    CHECK(poly_vs_poly("00000000-0000-0000-0000-000000000001", "00000000-0000-0000-0000-000000000002") == 1);
    // 6. Unrounded SHAPE_RECT vs filled fp_poly: SHAPE_RECT owns aLocation regardless of UUID order -> exempt.
    CHECK(count(run_fp(R"((footprint "t:T5" (layer "F.Cu") (at 10 10 0)
        (net_tie_pad_groups "1")
        (fp_poly (pts (xy 0.62 -0.2) (xy 1.2 -0.2) (xy 1.2 0.2) (xy 0.62 0.2))
            (stroke (width 0)) (fill yes) (layer "F.Cu") (uuid "00000000-0000-0000-0000-000000000001"))
        (pad "1" smd rect (at 0 0 0) (size 1 1) (layers "F.Cu") (net 1 "A") (uuid "00000000-0000-0000-0000-000000000002"))))"), vt::kClearance) == 0);
    // 7. fp_arc vs axis-aligned roundrect overshoot (seed 961): stroke wins and places aLocation on the arc -> short/clearance.
    {
        const DrcResult r = run_fp(R"((footprint "t:T6" (layer "F.Cu") (at 15 45 0)
            (net_tie_pad_groups "1")
            (fp_arc (start 0.42182 -1.2) (mid -1.6 -1) (end -1.4 1.7) (stroke (width 0.32019)) (layer "F.Cu") (uuid "ba7caf30-5cd9-5659-b102-268740b0379a"))
            (pad "1" thru_hole roundrect (at -1.600306 -0.33612 0) (size 1.01481 0.926903) (drill 0.250001) (layers "*.Cu") (roundrect_rratio 0.25) (net 1 "A") (uuid "7ffbe3a3-143a-5be3-af60-846cb0bae3b0"))))");
        CHECK(count(r, vt::kClearance) == 1);
    }
    // 8. Ring (fp_circle stroke) vs circle and rect pads: stroke half-width shifts ptA before
    // averaging (ptA + ptB) / 2 (ring0 filled circle, ring1 unfilled circle, ring2 rect pad).
    {
        const auto check_ring = [&](const char* fill, const char* pad_shape) {
            return run_fp(std::string(R"((footprint "t:R" (layer "F.Cu") (at 6 6 0)
                (net_tie_pad_groups "1" "2")
                (fp_circle (center 0.77 0) (end 0.52 0) (stroke (width 0.1)) (fill )") + fill +
                R"() (layer "F.Cu") (uuid "67fd5250-ea56-53df-9bc8-4fdb4e912f60"))
                (pad "2" smd circle (at 3 0 0) (size 1 1) (layers "F.Cu") (net 2 "B") (uuid "7089b6a5-0393-590b-b3e6-c4b286dae8e9"))
                (pad "1" smd )" + pad_shape +
                R"( (at 0 0 0) (size 1 1) (layers "F.Cu") (net 1 "A") (uuid "e0979279-64f2-55bb-a02a-e8f78c4470e4"))))");
        };
        const DrcResult r0 = check_ring("yes", "circle");
        CHECK(count(r0, vt::kShorting) == 0);
        CHECK(count(r0, vt::kClearance) == 0);
        const DrcResult r1 = check_ring("no", "circle");
        CHECK(count(r1, vt::kShorting) == 0);
        CHECK(count(r1, vt::kClearance) == 0);
        const DrcResult r2 = check_ring("no", "rect");
        CHECK(count(r2, vt::kShorting) == 0);
        CHECK(count(r2, vt::kClearance) == 0);
    }
}
