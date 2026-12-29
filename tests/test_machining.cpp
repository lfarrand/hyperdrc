// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Backdrilled and post-machined vias and pads (docs/PLAN.md, item 84): which layers a bore
// reaches and how wide it is there, a track that ends on one, and what the clearance, edge and
// creepage checks take for the copper. The expected values are KiCad 10.0.9's own answers; the
// boards tests/kicad/backdrill and post_machining hold the same cases for the comparison.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <memory>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/cli.hpp"
#include "hd/connectivity.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/machining.hpp"
#include "hd/report.hpp"
#include "hd/sexpr.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;

namespace {

const std::string kBack = "(backdrill (size 0.7) (layers \"B.Cu\" \"In2.Cu\"))";

std::string back(const std::string& size) { return "(backdrill (size " + size + ") (layers \"B.Cu\" \"In2.Cu\"))"; }

// A 0.6 mm via with a 0.3 mm drill through all layers.
std::string via(double x, double y, const std::string& net, const std::string& machining, const std::string& uuid) {
    std::ostringstream o;
    o << "(via (at " << x << " " << y << ") (size 0.6) (drill 0.3) " << machining << " (layers \"F.Cu\" \"B.Cu\") (net \"" << net
      << "\") (uuid \"" << uuid << "\"))";
    return o.str();
}

std::string pad(const std::string& ref, double x, double y, const std::string& net, const std::string& machining,
                const std::string& body = "thru_hole circle (at 0 0) (size 0.6 0.6) (drill 0.3) (layers \"*.Cu\")") {
    std::ostringstream o;
    o << "(footprint \"L:" << ref << "\" (layer \"F.Cu\") (at " << x << " " << y << ") (property \"Reference\" \"" << ref << "\") (pad \"1\" "
      << body << " " << machining << (net.empty() ? "" : " (net \"" + net + "\")") << " (uuid \"" << ref << "\")))";
    return o.str();
}

// A 1.6 mm board of four copper layers.
Pcb four(const std::string& setup = "") {
    Pcb p(false, 2);
    p.raw("(general (thickness 1.6))");
    if (!setup.empty()) p.raw("(setup " + setup + ")");
    return p;
}

Bores one_via(const std::string& machining, const std::string& setup = "") {
    return read_board(four(setup).raw(via(0, 0, "A", machining, "v")).str()).vias.at(0).bores;
}

Rules bare_rules(double clearance = 200000) {
    Rules r;
    r.clearance = clearance;
    r.hole_to_hole = r.hole_clearance = r.edge_clearance = 0;
    hd::test::ignore_dangling(r);
    return r;
}

DrcResult check(const Board& b, const Rules& r = bare_rules(), bool kicad_creepage = false) {
    DrcOptions o;
    o.threads = 1;
    o.creepage_kicad = kicad_creepage;
    return run_drc(b, r, o);
}

std::vector<Violation> of(const DrcResult& r, const std::string& type) {
    std::vector<Violation> out;
    for (const auto& v : r.violations)
        if (v.type == type) out.push_back(v);
    return out;
}

bool has_note(const Board& b, const std::string& text) {
    return std::any_of(b.notes.begin(), b.notes.end(), [&](const std::string& n) { return n.find(text) != std::string::npos; });
}

}  // namespace

TEST_CASE("machining: the layers of a second drill", "[machining][board]") {
    const Bores b = one_via(kBack);
    CHECK(b.layers == 0b1100u);
    CHECK(b.size == 700000);
    CHECK(b.cut == std::vector<std::int64_t>{0, 0, 700000, 700000});
    CHECK_FALSE(b.on(1));
    CHECK(b.on(2));
    CHECK_FALSE(b.on(-1));
    CHECK_FALSE(b.on(64));
    // The layers may be given either way round, and from the front.
    CHECK(one_via("(backdrill (size 0.7) (layers \"In2.Cu\" \"B.Cu\"))").layers == 0b1100u);
    CHECK(one_via("(backdrill (size 0.7) (layers \"F.Cu\" \"In1.Cu\"))").layers == 0b0011u);
    // KiCad's DRC takes the drill's own size for a tertiary drill (its size is left out).
    const Bores t = one_via("(tertiary_drill (size 0.7) (layers \"F.Cu\" \"In1.Cu\"))");
    CHECK(t.layers == 0b0011u);
    CHECK(t.size == 0);
    // Both drills: the wider counts where they meet.
    const Bores both = one_via(back("0.5") + " (tertiary_drill (size 0.8) (layers \"In1.Cu\" \"In2.Cu\"))");
    CHECK(both.cut == std::vector<std::int64_t>{0, 800000, 800000, 500000});
    CHECK(both.size == 500000);
    // Nothing is cut without a size, without layers, or to a layer this board doesn't have.
    CHECK(one_via("(backdrill (layers \"B.Cu\" \"In2.Cu\"))").layers == 0);
    CHECK(one_via("(backdrill (size 0.7))").layers == 0);
    CHECK(one_via("(backdrill (size 0.7) (layers \"B.Cu\" \"In9.Cu\"))").layers == 0);
    CHECK(one_via("").cut.empty());
}

TEST_CASE("machining: a second drill to a layer that is not copper is noted", "[machining][board]") {
    const Board b = read_board(four().raw(via(0, 0, "A", "(backdrill (size 0.7) (layers \"B.Mask\" \"In2.Cu\"))", "v")).str());
    CHECK(b.incomplete_geometry);
    CHECK(has_note(b, "backdrill not fully checked: it starts or ends on a layer that is not copper (B.Mask)"));
    CHECK_FALSE(read_board(four().raw(via(0, 0, "A", kBack, "v")).str()).incomplete_geometry);
}

TEST_CASE("machining: counterbores and countersinks in the default stackup", "[machining][board]") {
    // Four 35 um copper layers and equal dielectrics of 0.48666 mm (the board has no solder
    // mask): In1.Cu is 0.539166 mm down from F.Cu, In2.Cu 1.060832 mm.
    CHECK(one_via("(front_post_machining counterbore (size 0.8) (depth 0.5))").layers == 0b0001u);
    const Bores c = one_via("(front_post_machining counterbore (size 0.8) (depth 0.6))");
    CHECK(c.layers == 0b0011u);
    CHECK(c.cut == std::vector<std::int64_t>{800000, 800000, 0, 0});
    CHECK(one_via("(back_post_machining counterbore (size 0.8) (depth 0.6))").layers == 0b1100u);
    CHECK(one_via("(front_post_machining counterbore (size 0.8))").layers == 0);  // no depth
    // A countersink narrows with depth, and with no depth ends where its taper closes.
    const Bores s = one_via("(front_post_machining countersink (size 1.2) (angle 90))");
    REQUIRE(s.layers == 0b0011u);
    CHECK(s.cut[0] == 1200000);
    CHECK(s.cut[1] == Approx(1200000 - 2 * 539166).margin(2));
    CHECK(s.size == 1200000);  // KiCad's DRC takes the width at the surface everywhere
    CHECK(one_via("(front_post_machining countersink (size 1) (angle 90))").layers == 0b0001u);
    CHECK(one_via("(front_post_machining countersink (size 1) (depth 0.6))").cut[1] == 1000000);  // no angle: straight
    CHECK(one_via("(front_post_machining countersink (size 1) (depth 0.6) (angle 179.9))").layers == 0b0001u);  // flat
    CHECK(one_via("(front_post_machining countersink (size 0) (depth 0.6) (angle 90))").layers == 0);
    CHECK_THROWS_AS(one_via("(front_post_machining spotface (size 1))"), ParseError);
    // Angles no tool has: the taper has no bound, or opens the wrong way.
    CHECK(one_via("(front_post_machining countersink (size 1) (angle 360))").layers == 0);
    CHECK(one_via("(front_post_machining countersink (size 1) (angle 540))").layers == 0);
    CHECK(one_via("(front_post_machining countersink (size 1) (depth 0.6) (angle 540))").layers == 0b0001u);
    CHECK(one_via("(front_post_machining countersink (size 1) (depth 0.6) (angle 180.1))").cut[0] == 1000000);
    CHECK_THROWS_AS(one_via("(back_post_machining countersink (size 1) (angle 1e9))"), ParseError);
}

TEST_CASE("machining: depths follow the board's own stackup", "[machining][board]") {
    // In1.Cu is 35 + 60 + 40 + 17.5/2 um down from F.Cu, whatever the layers outside them.
    const std::string stack =
        "(stackup (layer \"F.SilkS\" (type \"Top Silk Screen\")) (layer \"F.Cu\" (type \"copper\") (thickness 0.035))"
        " (layer \"dielectric 1\" (type \"prepreg\") (thickness 0.06) addsublayer (thickness 0.04))"
        " (layer \"In1.Cu\" (type \"copper\") (thickness 0.0175)) (layer \"dielectric 2\" (type \"core\") (thickness 1.2))"
        " (layer \"In2.Cu\" (type \"copper\") (thickness 0.0175)) (layer \"dielectric 3\" (type \"prepreg\") (thickness 0.15))"
        " (layer \"B.Cu\" (type \"copper\") (thickness 0.035)))";
    auto layers = [&](const std::string& depth) {
        return one_via("(front_post_machining counterbore (size 0.8) (depth " + depth + "))", stack).layers;
    };
    CHECK(layers("0.14375") == 0b0001u);  // a layer exactly at the depth isn't reached
    CHECK(layers("0.143751") == 0b0011u);
    CHECK(layers("1.361250") == 0b0011u);
    CHECK(layers("1.361251") == 0b0111u);
    CHECK(one_via("(back_post_machining counterbore (size 0.8) (depth 0.193751))", stack).layers == 0b1100u);
    // A copper layer with no thickness has KiCad's default of 35 um; the rest after a layer that
    // comes twice is left out.
    const std::string twice = "(stackup (layer \"F.Cu\") (layer \"d1\" (thickness 0.1)) (layer \"In1.Cu\") (layer \"F.Cu\")"
                              " (layer \"d2\" (thickness 1)) (layer \"In2.Cu\") (layer \"B.Cu\"))";
    CHECK(one_via("(front_post_machining counterbore (size 0.8) (depth 0.1525))", twice).layers == 0b0001u);
    CHECK(one_via("(front_post_machining counterbore (size 0.8) (depth 0.17))", twice).layers == 0b0011u);
    CHECK(one_via("(front_post_machining counterbore (size 0.8) (depth 0.170001))", twice).layers == 0b1111u);  // the end of what is left
}

TEST_CASE("machining: distances through a stackup", "[machining]") {
    const Stackup s = Stackup::standard(4, 2, 1600000);
    CHECK(s.items.size() == 7);
    CHECK(s.items[1].sublayers[0] == 480000);
    CHECK(s.distance(0, 0, 4) == 0);
    CHECK(s.distance(0, 1, 4) == 35000 + 480000 + 17500);
    CHECK(s.distance(1, 0, 4) == s.distance(0, 1, 4));
    CHECK(s.distance(1, 2, 4) == 17500 + 480000 + 17500);
    CHECK(s.distance(0, 3, 4) == 3 * 480000 + 4 * 35000);
    CHECK(Stackup::standard(1, 0, 1600000).items.size() == 1);
    CHECK(Stackup{}.distance(0, 1, 2) == 0);
}

TEST_CASE("machining: a round pad's reach is that of KiCad's polygon", "[machining]") {
    // KiCad keeps a 0.6 mm pad at a 0.603 mm bore and counts it as gone at 0.606 mm.
    const std::int64_t reach = round_pad_reach(300000, 5000);
    CHECK(2 * reach > 603000);
    CHECK(2 * reach <= 606000);
    CHECK(round_pad_reach(0, 5000) >= 0);
    CHECK(round_pad_reach(300000, 0) >= 300000);
}

TEST_CASE("machining: a track that ends on each layer of a backdrilled via", "[machining][drc]") {
    Pcb p = four();
    p.raw(via(0, 0, "A", kBack, "v"));
    const char* layers[] = {"F.Cu", "In1.Cu", "In2.Cu", "B.Cu"};
    for (const char* l : layers) p.segment(3, 0, 0, 0, 0.2, l, "A", std::string("t-") + l);
    const Board b = read_board(p.str());
    const auto found = of(check(b), vt::kPostMachined);
    REQUIRE(found.size() == 2);
    for (std::size_t i = 0; i < 2; ++i) {
        CHECK(found[i].layer == static_cast<int>(i) + 2);
        CHECK(found[i].severity == "error");
        REQUIRE(found[i].items.size() == 2);
        CHECK(found[i].items[0].kind == ItemKind::Track);
        CHECK(b.tracks[static_cast<std::size_t>(found[i].items[0].index)].uuid == std::string("t-") + layers[i + 2]);
        CHECK(found[i].items[1].kind == ItemKind::Via);
        CHECK(found[i].pos.x == 0);  // at the via, not the track's other end
    }
    CHECK_THAT(describe(b, found[0]), ContainsSubstring("track_on_post_machined_layer: ends on a via or pad that is backdrilled"));
}

TEST_CASE("machining: a pad with the same shape on two inner layers is bored on only one", "[machining][connectivity]") {
    Pcb p = four();
    p.raw(pad("P1", 0, 0, "A", back("1"), R"(thru_hole circle (at 0 0) (size 0.6 0.6) (drill 0.3) (layers "*.Cu")
        (padstack (mode front_inner_back) (layer "Inner" (shape circle) (size 0.8 0.8)) (layer "B.Cu" (shape rect) (size 0.6 0.6))))"));
    for (const char* layer : {"In1.Cu", "In2.Cu"}) {
        p.arc(0, 0, 20, 0.1, 40, 0, 0.2, layer, "A");
        p.segment(-0.65, -1, -0.65, 1, 0.2, layer, "B", layer);
    }
    const Board b = read_board(p.str());
    const auto r = check(b);
    const auto ends = of(r, vt::kPostMachined);
    REQUIRE(ends.size() == 1);
    CHECK(ends.front().layer == 2);
    REQUIRE(ends.front().items.size() == 2);
    CHECK(ends.front().items.front().index == 2);
    // The trace on In1.Cu is 0.15 mm from the pad. On In2.Cu it is 0.05 mm from the bore.
    const auto gaps = of(r, vt::kClearance);
    REQUIRE(gaps.size() == 2);
    CHECK(gaps[0].layer != gaps[1].layer);
    for (const auto& gap : gaps) {
        CHECK((gap.layer == 1 || gap.layer == 2));
        CHECK(gap.actual == (gap.layer == 1 ? 150000 : 50000));
    }
}

TEST_CASE("machining: one finding per track, for vias, pads and arcs", "[machining][drc]") {
    Pcb p = four();
    p.raw(via(0, 0, "A", kBack, "v1")).raw(via(10, 0, "A", kBack, "v2"));
    p.segment(0, 0, 10, 0, 0.2, "B.Cu", "A", "both");
    p.raw(pad("J1", 0, 5, "B", kBack)).segment(0, 5, 3, 5, 0.2, "In2.Cu", "B", "to-pad").segment(0, 5, 3, 5, 0.2, "F.Cu", "B", "front");
    p.raw(via(20, 0, "C", kBack, "v3")).arc(20, 0, 22, 2, 24, 0, 0.2, "B.Cu", "C");
    const Board b = read_board(p.str());
    const auto found = of(check(b), vt::kPostMachined);
    REQUIRE(found.size() == 3);
    CHECK(found[0].items.size() == 3);  // both vias are named
    CHECK(b.pads[static_cast<std::size_t>(found[1].items[1].index)].footprint >= 0);
    CHECK(found[1].items[1].kind == ItemKind::Pad);
    CHECK(b.tracks[static_cast<std::size_t>(found[2].items[0].index)].curved);
}

TEST_CASE("machining: a pad that isn't plated through is found on its first copper layer only", "[machining][drc]") {
    const std::string ring = "np_thru_hole circle (at 0 0) (size 1 1) (drill 0.6) (layers \"*.Cu\")";
    const std::string hole = "np_thru_hole circle (at 0 0) (size 0.6 0.6) (drill 0.6) (layers \"*.Cu\")";
    const std::string front = "(front_post_machining counterbore (size 1.2) (depth 0.6))";  // F.Cu and In1.Cu
    Pcb p = four();
    p.raw(pad("M1", 0, 0, "", front, ring)).raw(pad("M2", 0, 10, "", front, hole)).raw(pad("M3", 0, 20, "", kBack, ring));
    for (double y : {0., 10., 20.})
        for (const char* layer : {"F.Cu", "In1.Cu", "In2.Cu", "B.Cu"}) p.segment(0, y, 3, y, 0.2, layer, "D", std::string(layer) + std::to_string(y));
    const Board b = read_board(p.str());
    REQUIRE(b.pads.size() == 3);
    CHECK(b.pads[0].bores.on(0));
    CHECK(b.pads[0].bores.on(1));
    const auto found = of(check(b), vt::kPostMachined);
    REQUIRE(found.size() == 1);  // a pad that is all hole isn't connected to anything
    CHECK(found[0].layer == 0);
    CHECK(found[0].items[1].index == 0);
}

TEST_CASE("connectivity: a pad that isn't plated through gives its net to tracks on its first copper layer", "[machining][connectivity]") {
    for (const char* kind : {"np_thru_hole circle (at 0 0) (size 1 1) (drill 0.6)", "smd circle (at 0 0) (size 1 1)",
                             "connect circle (at 0 0) (size 1 1)", "thru_hole circle (at 0 0) (size 1 1) (drill 0.6)"}) {
        Pcb p = four();
        p.raw(pad("M1", 0, 0, "A", "", std::string(kind) + " (layers \"*.Cu\")"));
        p.segment(0, 0, 3, 0, 0.2, "F.Cu", "", "front").segment(0, 0, 3, 0, 0.2, "In2.Cu", "", "inner");
        const Board b = read_board(p.str());
        const Connectivity c = compute_connectivity(b);
        INFO(kind);
        CHECK(c.track_net[0] == b.pads[0].net);
        CHECK(c.track_net[1] == (b.pads[0].attr == PadAttr::PTH ? b.pads[0].net : 0));
    }
}

TEST_CASE("machining: a track that only meets the bore outside the pad's box isn't connected", "[machining][drc]") {
    // The track overlaps the 0.9 mm bore but passes 0.05 mm outside the 0.6 mm pad: a short.
    const Board b = read_board(four().raw(via(0, 0, "A", back("0.9"), "0")).segment(-2, 0.45, 2, 0.45, 0.2, "In2.Cu", "B", "1").str());
    const DrcResult r = check(b);
    CHECK(of(r, vt::kPostMachined).empty());
    CHECK(of(r, vt::kShorting).size() == 1);
}

TEST_CASE("machining: clearance is measured from the bore", "[machining][drc]") {
    auto gap = [](const std::string& item, double y, const char* layer, const std::string& uuid) {
        return check(read_board(four().raw(item).segment(-2, y, 2, y, 0.2, layer, "B", uuid).str()));
    };
    // 0.05 mm from a 0.9 mm bore, 0.2 mm from the pad: found on the bored layers only.
    for (const char* layer : {"F.Cu", "In1.Cu"}) CHECK(gap(via(0, 0, "A", back("0.9"), "0"), 0.6, layer, "1").violations.empty());
    for (const char* layer : {"In2.Cu", "B.Cu"}) {
        const auto v = of(gap(via(0, 0, "A", back("0.9"), "0"), 0.6, layer, "1"), vt::kClearance);
        REQUIRE(v.size() == 1);
        CHECK(v[0].actual == Approx(50000));
    }
    CHECK(of(gap(pad("0", 0, 0, "A", back("0.9")), 0.6, "In2.Cu", "1"), vt::kClearance).size() == 1);
    // A bore narrower than the pad: KiCad doesn't test the ring of copper that is left. That is
    // no finding, but the check isn't complete.
    const DrcResult ring = gap(via(0, 0, "A", back("0.4"), "0"), 0.55, "In2.Cu", "1");
    CHECK(ring.violations.empty());
    CHECK(ring.bores_unreported == 1);
    CHECK(gap(via(0, 0, "A", back("0.4"), "0"), 0.7, "In2.Cu", "1").bores_unreported == 0);
    CHECK(gap(via(0, 0, "A", back("0.9"), "0"), 0.6, "In2.Cu", "1").bores_unreported == 0);
    // An unused pad: the item KiCad finds (the higher uuid) counts as its hole, the one it looks
    // from as its bore. A pad is never the one it looks from.
    const std::string unused = "(remove_unused_layers yes) (keep_end_layers no) " + back("0.9");
    CHECK(of(gap(via(0, 0, "A", unused, "0"), 0.6, "In2.Cu", "1"), vt::kClearance).size() == 1);
    CHECK(of(gap(via(0, 0, "A", unused, "2"), 0.6, "In2.Cu", "1"), vt::kClearance).empty());
    CHECK(of(gap(pad("0", 0, 0, "A", unused), 0.6, "In2.Cu", "1"), vt::kClearance).empty());
}

TEST_CASE("machining: a via queries a graphic in either UUID order", "[machining][graphic][drc]") {
    auto gap = [](const std::string& id, const std::string& size, const char* layer, double y, const Rules& rules) {
        const std::string unused = "(remove_unused_layers yes) (keep_end_layers no) " + back(size);
        std::ostringstream line;
        line << "(gr_line (start -1 " << y << ") (end 1 " << y << ") (stroke (width 0.1) (type solid)) (layer \"" << layer
             << "\") (net \"B\") (uuid \"1\"))";
        return check(read_board(four().raw(via(0, 0, "A", unused, id)).raw(line.str()).str()), rules);
    };
    for (const char* id : {"0", "2"}) {
        const auto found = of(gap(id, "0.9", "In2.Cu", 0.6, bare_rules()), vt::kClearance);
        REQUIRE(found.size() == 1);
        CHECK(found.front().layer == 2);
        CHECK(found.front().actual == Approx(100000));
        CHECK(of(gap(id, "0.9", "In1.Cu", 0.6, bare_rules()), vt::kClearance).empty());
        const DrcResult far = gap(id, "8", "In2.Cu", 4.15, bare_rules());
        CHECK(of(far, vt::kClearance).empty());
        CHECK(far.bores_unreported == 1);
    }
    const std::string line = R"((gr_line (start -1 0.5) (end 1 0.5) (stroke (width 0.1) (type solid)) (layer "B.Cu") (net "B") (uuid "1")))";
    const Board narrow = read_board(four().raw(via(0, 0, "A", back("0.4"), "0")).raw(line).str());
    CHECK(check(narrow).bores_unreported == 1);
    Rules disabled = bare_rules();
    disabled.severities[vt::kClearance] = "ignore";
    CHECK(check(narrow, disabled).bores_unreported == 0);
}

TEST_CASE("machining: a short on one layer and a clearance on another are two findings", "[machining][drc]") {
    // 0.2 mm between the pads; the bore of one reaches the other from the back.
    auto both = [](const std::string& x, const std::string& y) {
        const DrcResult r = check(read_board(four().raw(x).raw(y).str()), bare_rules(250000));
        return std::pair{of(r, vt::kShorting).size(), of(r, vt::kClearance).size()};
    };
    const std::pair<std::size_t, std::size_t> one_each{1, 1};
    CHECK(both(via(0, 0, "A", back("1.1"), "0"), via(0.8, 0, "B", "", "1")) == one_each);
    CHECK(both(pad("0", 0, 0, "A", back("1.1")), pad("1", 0.8, 0, "B", "")) == one_each);
    CHECK(both(via(0, 0, "A", back("1.1"), "0"), pad("1", 0.8, 0, "B", "")) == one_each);
    // Bored on every layer: only the short.
    CHECK(both(via(0, 0, "A", "(backdrill (size 1.1) (layers \"F.Cu\" \"B.Cu\"))", "0"), via(0.8, 0, "B", "", "1")) == std::pair<std::size_t, std::size_t>{1, 0});
}

TEST_CASE("machining: a bore out of KiCad's reach is counted, not reported", "[machining][drc]") {
    // KiCad looks 2 mm (twice its largest clearance, at least 1 mm) from the pad's box.
    auto at = [](const std::string& size, double y) {
        return check(read_board(four().raw(via(0, 0, "A", back(size), "0")).segment(-9, y, 9, y, 0.2, "In2.Cu", "B", "1").str()));
    };
    CHECK(of(at("3", 1.65), vt::kClearance).size() == 1);
    const DrcResult far = at("8", 4.15);
    CHECK(far.violations.empty());
    CHECK(far.bores_unreported == 1);
}

TEST_CASE("machining: the board edge and pours near a bore", "[machining][drc]") {
    Rules r = bare_rules();
    r.edge_clearance = 200000;
    auto edge = [&](double y, const std::string& size, const std::string& layers) {
        return check(read_board(four().edge_rect(-20, 0, 20, 40).raw(via(0, y, "A", "(backdrill (size " + size + ") (layers " + layers + "))", "0")).str()), r);
    };
    // KiCad tests the shape on F.Cu.
    CHECK(of(edge(0.7, "1.3", "\"F.Cu\" \"In1.Cu\""), vt::kEdgeClearance).size() == 1);
    CHECK(edge(0.7, "1.3", "\"B.Cu\" \"In2.Cu\"").violations.empty());
    CHECK(edge(2, "3.9", "\"F.Cu\" \"In1.Cu\"").bores_unreported == 1);
    // The ring outside a bore narrower than its pad, 0.1 mm from the edge: counted, but not for a
    // castellated or connector pad, which has no edge test at all.
    auto ring = [&](const std::string& kind, const std::string& property) {
        const std::string body = kind + " circle (at 0 0) (size 1 1) (drill 0.5) (layers \"*.Cu\")" + property;
        return check(read_board(four().edge_rect(-20, 0, 20, 40).raw(pad("P", 0, 0.6, "A", "(backdrill (size 0.6) (layers \"F.Cu\" \"In1.Cu\"))", body)).str()), r);
    };
    CHECK(ring("thru_hole", "").bores_unreported == 1);
    CHECK(ring("thru_hole", " (property pad_prop_castellated)").bores_unreported == 0);
    CHECK(ring("connect", "").bores_unreported == 0);

    auto pour = [](const std::string& size, const std::string& y) {
        const std::string pts = "(pts (xy -2 " + y + ") (xy 2 " + y + ") (xy 2 3) (xy -2 3))";
        return check(read_board(four().raw(via(0, 0, "A", back(size), "0"))
                                    .raw("(zone (net_name \"B\") (net \"B\") (layer \"In2.Cu\") (uuid \"z\") (polygon " + pts +
                                         ") (filled_polygon (layer \"In2.Cu\") " + pts + "))")
                                    .str()));
    };
    CHECK(of(pour("0.4", "0.25"), vt::kClearance).size() == 1);
    CHECK(of(pour("1", "0.49"), vt::kClearance).size() == 1);
    CHECK(of(pour("1", "0.51"), vt::kClearance).empty());  // outside the pad's box and clearance
    CHECK(pour("1", "0.51").bores_unreported == 1);
}

TEST_CASE("machining: creepage where a bore removed the copper", "[machining][drc][creepage]") {
    // A via or pad 1.4 mm from a track on In2.Cu; both cut away from the back.
    auto run = [](const std::string& item, bool kicad) {
        const Board b = read_board(four().edge_rect(-20, -20, 20, 20).raw(item).segment(1.5, -1, 1.5, 1, 0.2, "In2.Cu", "LV", "t").str());
        Rules r = bare_rules(0);
        r.custom = std::make_shared<RuleFile>(parse_rule_file(
            "(version 1)\n(rule hv (condition \"A.NetName == 'HV' && B.NetName == 'LV'\") (constraint creepage (min 2mm)))\n",
            {{"F.Cu"}, {"In1.Cu"}, {"In2.Cu"}, {"B.Cu"}}));
        REQUIRE(r.custom->errors.empty());
        return check(b, r, kicad);
    };
    auto distance = [&](const std::string& item) {
        const auto v = of(run(item, true), vt::kCreepage);
        return v.size() == 1 ? v[0].actual / 1e6 : -1.0;
    };
    // KiCad's model: a via counts at its full width until its bore takes all of it.
    CHECK(distance(via(0, 0, "HV", "", "v")) == Approx(1.1));
    CHECK(distance(via(0, 0, "HV", back("0.4"), "v")) == Approx(1.1));
    CHECK(distance(via(0, 0, "HV", "(remove_unused_layers yes) (keep_end_layers no)", "v")) == Approx(1.1));
    CHECK(distance(via(0, 0, "HV", back("0.6"), "v")) == -1);
    // A pad counts as its bore.
    CHECK(distance(pad("P", 0, 0, "HV", back("0.4"))) == Approx(1.2));
    CHECK(distance(pad("P", 0, 0, "HV", back("0.603"))) == Approx(1.0985));
    CHECK(distance(pad("P", 0, 0, "HV", back("0.606"))) == -1);
    const std::string rect = "thru_hole rect (at 0 0) (size 0.6 0.6) (drill 0.3) (layers \"*.Cu\")";
    CHECK(distance(pad("P", 0, 0, "HV", back("0.848"), rect)) == Approx(0.976));
    CHECK(distance(pad("P", 0, 0, "HV", back("0.85"), rect)) == -1);
    // A rounded pad's polygon is not known closely enough at such a bore.
    const std::string rounded = "thru_hole roundrect (at 0 0) (size 0.6 0.6) (drill 0.3) (layers \"*.Cu\") (roundrect_rratio 0.25)";
    CHECK(run(pad("P", 0, 0, "HV", back("0.732"), rounded), true).creepage_bores_unchecked == 1);
    CHECK(run(pad("P", 0, 0, "HV", back("0.9"), rounded), true).creepage_bores_unchecked == 0);

    // The physical model: the copper a bore leaves, and a note where it is gone near other copper.
    const DrcResult gone = run(via(0, 0, "HV", back("0.6"), "v"), false);
    CHECK(of(gone, vt::kCreepage).empty());
    CHECK(gone.creepage_bores_unchecked == 1);
    const DrcResult ring = run(via(0, 0, "HV", back("0.4"), "v"), false);
    REQUIRE(of(ring, vt::kCreepage).size() == 1);
    CHECK(of(ring, vt::kCreepage)[0].actual / 1e6 == Approx(1.1));
    CHECK(ring.creepage_bores_unchecked == 0);
    // A pour near it counts as a track does, unless it has the same net or is out of reach.
    auto pour = [&](const std::string& net, const std::string& y) {
        const std::string pts = "(pts (xy -1 " + y + ") (xy 1 " + y + ") (xy 1 4) (xy -1 4))";
        return run(via(0, 9, "HV", back("0.6"), "v") + "(zone (net_name \"" + net + "\") (net \"" + net + "\") (layer \"In2.Cu\") (uuid \"z\") (polygon " + pts +
                       ") (filled_polygon (layer \"In2.Cu\") " + pts + "))", false).creepage_bores_unchecked;
    };
    CHECK(pour("LV", "7.7") == 1);
    CHECK(pour("HV", "7.7") == 0);
    CHECK(pour("LV", "6") == 0);
}

TEST_CASE("creepage: KiCad's model takes the shape of an unplated pad that is all hole", "[machining][drc][creepage]") {
    // A track 0.1 mm from the 1 mm hole on each layer, and other copper with no net at `x`.
    auto layers = [](const std::string& machining, double x) {
        Pcb p = four();
        p.edge_rect(-20, -20, 20, 20).raw(pad("N", 0, 0, "", machining, "np_thru_hole circle (at 0 0) (size 1 1) (drill 1) (layers \"*.Cu\")"));
        for (const char* layer : {"F.Cu", "In1.Cu", "In2.Cu", "B.Cu"}) p.segment(-3, -0.65, 3, -0.65, 0.1, layer, "D", std::string("d-") + layer);
        p.segment(x, -0.2, x, 4, 0.2, "F.Cu", "", "none");
        const Board b = read_board(p.str());
        Rules r = bare_rules(0);
        r.custom = std::make_shared<RuleFile>(
            parse_rule_file("(version 1)\n(rule c (constraint creepage (min 0.45mm)))\n", {{"F.Cu"}, {"In1.Cu"}, {"In2.Cu"}, {"B.Cu"}}));
        REQUIRE(r.custom->errors.empty());
        std::vector<int> out;
        for (const Violation& v : of(check(b, r, true), vt::kCreepage)) {
            CHECK(v.actual / 1e6 == Approx(0.1));
            out.push_back(v.layer);
        }
        std::sort(out.begin(), out.end());
        return out;
    };
    CHECK(layers("", -2) == std::vector<int>{0, 1, 2, 3});
    CHECK(layers(back("0.8"), -2) == std::vector<int>{0, 1});  // the bore's circle is inside the hole
    // KiCad first compares the boxes round the two nets, and such a pad isn't in its net's box.
    CHECK(layers("", 10).empty());
}

TEST_CASE("machining: a pair's finding doesn't depend on the order it is found in", "[machining][drc]") {
    // Two pads that overlap on every layer, bored from opposite sides (parity fuzz seed 68): a
    // finding per set of layers, all at one place, with the same distance of 0.
    const std::string a = "thru_hole circle (at 0 0) (size 0.45 0.45) (drill 0.2) (layers \"*.Cu\")";
    const std::string c = "thru_hole circle (at 0 0) (size 0.8 0.8) (drill 0.4) (layers \"*.Cu\") (remove_unused_layers yes) (keep_end_layers yes)";
    Pcb p = four();
    for (int i = 0; i < 40; ++i) {
        const std::string n = std::to_string(i);
        p.raw(pad("P" + n, 3 * i, 0, "A" + n, "(back_post_machining counterbore (size 0.5) (depth 0.846))", a));
        p.raw(pad("Q" + n, 3 * i, 0.55, "B" + n, "(front_post_machining counterbore (size 0.9) (depth 0.891))", c));
    }
    const Board b = read_board(p.str());
    auto shorts = [&](int threads) {
        DrcOptions o;
        o.threads = threads;
        std::vector<std::tuple<int, int, double, double, int>> out;
        for (const Violation& v : of(run_drc(b, bare_rules(), o), vt::kShorting))
            out.emplace_back(v.items[0].index, v.items[1].index, v.gap, v.required, v.layer);
        return out;
    };
    const auto one = shorts(1);
    REQUIRE(one.size() == 40);
    double deepest = 0;
    for (const auto& s : one) deepest = std::min(deepest, std::get<2>(s));
    for (const auto& s : one) CHECK(std::get<2>(s) == Approx(deepest).margin(2));  // the deepest of each pair
    for (int k = 0; k < 10; ++k) CHECK(shorts(8) == one);
}

TEST_CASE("machining: rule areas near a bore", "[machining][drc]") {
    // An area on one layer that bars vias and pads, `gap` from the centre of a 0.6 mm via or pad.
    auto area = [](const std::string& item, double gap, const std::string& layer) {
        std::ostringstream z;
        z << "(zone (net 0) (net_name \"\") (layer \"" << layer << "\") (uuid \"z\") (keepout (tracks allowed) (vias not_allowed) (pads not_allowed)"
          << " (copperpour allowed) (footprints allowed)) (polygon (pts (xy " << gap << " -0.5) (xy 2 -0.5) (xy 2 0.5) (xy " << gap << " 0.5))))";
        const DrcResult r = check(read_board(four().raw(item).raw(z.str()).str()));
        return std::pair{of(r, vt::kNotAllowed).size(), r.bores_unreported};
    };
    using P = std::pair<std::size_t, std::size_t>;
    for (bool is_pad : {false, true}) {
        auto item = [&](const std::string& machining) { return is_pad ? pad("P", 0, 0, "A", machining) : via(0, 0, "A", machining, "P"); };
        CHECK(area(item(""), 0.25, "In2.Cu") == P{1, 0});
        CHECK(area(item(back("0.9")), 0.25, "In2.Cu") == P{1, 0});
        // Outside the pad's box KiCad doesn't see that the bore meets it: counted.
        CHECK(area(item(back("0.9")), 0.35, "In2.Cu") == P{0, 1});
        CHECK(area(item(back("0.9")), 0.35, "In1.Cu") == P{0, 0});
        CHECK(area(item(back("0.9")), 0.5, "In2.Cu") == P{0, 0});
        // Nor that the copper outside a narrower bore does.
        CHECK(area(item(back("0.4")), 0.17, "In2.Cu") == P{1, 0});
        CHECK(area(item(back("0.4")), 0.25, "In2.Cu") == P{0, 1});
        CHECK(area(item(back("0.4")), 0.25, "In1.Cu") == P{1, 0});
    }
}

TEST_CASE("machining: hole clearance from a via's hole to a pad's bore", "[machining][drc]") {
    // 0.1 mm from the bore of an unused pad to the via's hole: KiCad looks from the pad there.
    Rules r = bare_rules();
    r.hole_clearance = 200000;
    const std::string unused = "(remove_unused_layers yes) (keep_end_layers no) ";
    auto run = [&](const std::string& machining) {
        return of(check(read_board(four().raw(pad("P", 0, 0, "A", unused + machining)).raw(via(0.7, 0, "B", unused, "v")).str()), r), vt::kHoleClearance);
    };
    const auto v = run(back("0.9"));
    REQUIRE(v.size() == 1);
    CHECK(v[0].actual == Approx(100000));
    CHECK(run("").empty());
}

TEST_CASE("machining: a net tie's bored pad is the bore", "[machining][drc]") {
    auto tie = [](const std::string& size) {
        const std::string pads =
            "(footprint \"L:NT\" (layer \"F.Cu\") (at 0 0) (property \"Reference\" \"NT\") (net_tie_pad_groups \"1,2\")"
            " (pad \"1\" thru_hole circle (at 0 0) (size 2 2) (drill 0.3) (layers \"*.Cu\") (net \"A\") (uuid \"p1\"))"
            " (pad \"2\" thru_hole circle (at 1.4 0) (size 1 1) (drill 0.3) (layers \"*.Cu\") (net \"B\") (uuid \"p2\") " + back(size) + "))";
        // Pad 2's track ends inside pad 1, which is allowed where pad 2 covers the place.
        return of(check(read_board(four().raw(pads).segment(0.95, 0, 5, 0, 0.2, "In2.Cu", "B", "0").str())), vt::kShorting).size();
    };
    CHECK(tie("2") == 0);  // the bore covers it, and stands for the pad
    CHECK(tie("0.6") == 1);
}

TEST_CASE("machining: the command line reports it and exits 2, or 3 where a pair isn't reported", "[machining][cli]") {
    auto run = [](const std::string& name, const Pcb& board, std::vector<std::string> args) {
        const auto path = hd::test::write_tmp(name, board.str());
        // The loose ends are intentional. This test isolates the machining exit codes.
        hd::test::write_tmp(hd::test::project_path(path).filename().string(), hd::test::kIgnoreDanglingProject);
        args.insert(args.begin(), {"--input", path.string()});
        std::ostringstream out, err;
        const int rc = run_cli(args, out, err);
        return std::pair{rc, out.str() + err.str()};
    };
    Pcb ends = four();
    ends.raw(via(0, 0, "A", kBack, "v1")).raw(via(5, 0, "A", kBack, "v2")).segment(0, 0, 5, 0, 0.2, "B.Cu", "A", "t");
    const auto [rc, text] = run("bored.kicad_pcb", ends, {});
    CHECK(rc == kExitViolations);
    CHECK_THAT(text, ContainsSubstring("track_on_post_machined_layer"));

    Pcb clean = four();
    clean.raw(via(0, 0, "A", kBack, "v1")).segment(0, 0, 5, 0, 0.2, "F.Cu", "A", "t");
    CHECK(run("bored_clean.kicad_pcb", clean, {}).first == kExitClean);

    Pcb ring = four();
    ring.raw(via(0, 0, "A", back("0.4"), "0")).segment(-2, 0.55, 2, 0.55, 0.2, "In2.Cu", "B", "1");
    const auto [rc3, text3] = run("bored_ring.kicad_pcb", ring, {"--clearance-um", "200", "-v"});
    CHECK(rc3 == kExitIncomplete);
    CHECK_THAT(text3, ContainsSubstring("1 pair(s) closer than the rules allow at a backdrilled or post-machined via or pad"));
}

TEST_CASE("machining: copper clearance on one layer does not hide hole clearance on another", "[machining][drc]") {
    // Two PTH pads 0.8 mm apart with a 0.7 mm backdrill on pad 1 (r=0.35) and a 0.6 mm backdrill
    // on pad 2 (r=0.30, drill=0.25 -> r=0.125). Default clearance is 0.10 mm (gap 0.15 mm passes
    // on F.Cu), a custom B.Cu rule asks 0.50 mm clearance, and hole_clearance asks 0.35 mm
    // (actual 0.325 mm on both layers -> F.Cu remains after B.Cu is covered by clearance).
    const std::string p1 = pad("P1", 0, 0, "A", "(backdrill (size 0.7) (layers \"B.Cu\" \"F.Cu\")) (remove_unused_layers yes) (keep_end_layers yes)",
                               "thru_hole circle (at 0 0) (size 0.6 0.6) (drill 0.4) (layers \"*.Cu\")");
    const std::string p2 = pad("P2", 0.8, 0, "B", "(backdrill (size 0.6) (layers \"B.Cu\" \"F.Cu\")) (remove_unused_layers yes) (keep_end_layers yes)",
                               "thru_hole circle (at 0 0) (size 0.6 0.6) (drill 0.25) (layers \"*.Cu\")");
    const Board b = read_board(four().raw(p1).raw(p2).str());
    Rules r = bare_rules(100000);
    r.hole_clearance = 350000;
    std::vector<std::vector<std::string>> names;
    for (const auto& l : b.copper_layers) names.push_back({l});
    r.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1)\n"
        "(rule r_back (severity warning) (layer \"B.Cu\") (condition \"A.Pad_Type == 'Through-hole'\") (constraint clearance (min 0.5mm)))\n",
        names));
    REQUIRE(r.custom->errors.empty());
    const DrcResult res = check(b, r);
    const auto clr = of(res, vt::kClearance);
    const auto hole = of(res, vt::kHoleClearance);
    REQUIRE(clr.size() == 1);
    CHECK(clr[0].layer == 3);  // B.Cu only
    REQUIRE(hole.size() == 1);
    CHECK(hole[0].layer == 0);  // F.Cu remains uncovered by B.Cu clearance

    // A short on F.Cu only (B.Cu clearance ignored by rule) still leaves B.Cu hole clearance.
    const Board b2 = read_board(four()
                                    .raw(pad("S1", 0, 0, "A", "", "thru_hole circle (at 0 0) (size 0.8 0.8) (drill 0.3) (layers \"*.Cu\")"))
                                    .raw(pad("S2", 0.6, 0, "B", "", "thru_hole circle (at 0 0) (size 0.8 0.8) (drill 0.3) (layers \"*.Cu\")"))
                                    .str());
    Rules r2 = bare_rules(100000);
    r2.hole_clearance = 250000;
    r2.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1)\n"
        "(rule no_back (severity ignore) (layer \"B.Cu\") (constraint clearance (min 0.1mm)))\n",
        names));
    REQUIRE(r2.custom->errors.empty());
    const DrcResult res2 = check(b2, r2);
    CHECK(of(res2, vt::kShorting).size() == 1);
    const auto hole2 = of(res2, vt::kHoleClearance);
    REQUIRE(hole2.size() == 1);
    CHECK(hole2[0].layer == 3);
}

TEST_CASE("machining: unflashed NPTH pad bore tests via holes, not copper or zones", "[machining][drc]") {
    // Seed 104064933: an all-hole NPTH pad (size == drill == 0.45) with a 1.05 mm backdrill on
    // B.Cu and 1.05 mm tertiary drill on F.Cu tests its bore against a nearby via's hole, but
    // produces no copper clearance against another pad, track, or zone.
    const std::string npth = pad("H1", 0, 0, "",
                                 "(backdrill (size 1.05) (layers \"B.Cu\" \"B.Cu\")) (tertiary_drill (size 1.05) (layers \"F.Cu\" \"F.Cu\"))",
                                 "np_thru_hole circle (at 0 0) (size 0.45 0.45) (drill 0.45) (layers \"*.Cu\")");
    Rules r = bare_rules(200000);
    r.hole_clearance = 200000;
    // Against a via at 0.67 mm (bore r=0.525, via drill r=0.20 -> overlaps via hole).
    {
        const Board b = read_board(four().raw(npth).raw(via(0.67, 0, "A", "", "v1")).str());
        const DrcResult res = check(b, r);
        CHECK(of(res, vt::kClearance).empty());
        CHECK(of(res, vt::kShorting).empty());
        const auto hole = of(res, vt::kHoleClearance);
        REQUIRE(hole.size() == 1);
        CHECK(hole[0].actual == Approx(0));
    }
    // Against another pad at 0.90 mm (outside NPTH drill 0.225 + pad r 0.3 + 0.20 = 0.725, inside
    // NPTH bore 0.525 + pad r 0.3 + 0.20 = 1.025): no clearance or hole_clearance.
    {
        const Board b = read_board(four().raw(npth).raw(pad("P2", 0.9, 0, "A", "")).str());
        const DrcResult res = check(b, r);
        CHECK(of(res, vt::kClearance).empty());
        CHECK(of(res, vt::kHoleClearance).empty());
    }
    // Against a copper zone on B.Cu at x=0.50..2.0 (outside NPTH drill 0.225 + 0.20 = 0.425,
    // inside NPTH bore 0.525 + 0.20 = 0.725): no copper clearance from the unflashed NPTH bore.
    {
        const std::string zone =
            "(zone (net 1) (net_name \"A\") (layer \"B.Cu\") (uuid \"z1\") (polygon (pts (xy 0.5 -1) (xy 2 -1) (xy 2 1) (xy 0.5 1)))"
            " (filled_polygon (layer \"B.Cu\") (pts (xy 0.5 -1) (xy 2 -1) (xy 2 1) (xy 0.5 1))))";
        const Board b = read_board(four().raw(npth).raw(zone).str());
        const DrcResult res = check(b, r);
        CHECK(of(res, vt::kClearance).empty());
        CHECK(of(res, vt::kHoleClearance).empty());
    }
    // Seed 176: an unflashed backdrilled NPTH pad is not placed into the creepage copper box on
    // its own, so a nearby track with a creepage rule reports no creepage finding.
    {
        const Board b = read_board(four().edge_rect(-20, -20, 20, 20)
                                       .raw(npth)
                                       .segment(0.7, -1, 0.7, 1, 0.2, "B.Cu", "A", "t1")
                                       .str());
        Rules cr = bare_rules(0);
        cr.custom = std::make_shared<RuleFile>(
            parse_rule_file("(version 1)\n(rule c (layer \"B.Cu\") (condition \"A.NetName == 'A'\") (constraint creepage (min 3mm)))\n",
                            {{"F.Cu"}, {"In1.Cu"}, {"In2.Cu"}, {"B.Cu"}}));
        REQUIRE(cr.custom->errors.empty());
        CHECK(of(check(b, cr, true), vt::kCreepage).empty());
    }
    // Seed 68: two PTH pads counterbored from opposite sides with copper findings on every layer
    // suppress hole_clearance on all layers even though deduplication keeps one shorting finding.
    {
        const std::string a = "thru_hole circle (at 0 0) (size 0.45 0.45) (drill 0.2) (layers \"*.Cu\")";
        const std::string c = "thru_hole circle (at 0 0) (size 0.8 0.8) (drill 0.4) (layers \"*.Cu\") (remove_unused_layers yes) (keep_end_layers yes)";
        const Board b = read_board(four()
                                       .raw(pad("P1", 0, 0, "A", "(back_post_machining counterbore (size 0.5) (depth 0.846))", a))
                                       .raw(pad("P2", 0, 0.5794, "B", "(front_post_machining counterbore (size 0.9) (depth 0.891))", c))
                                       .str());
        Rules r68 = bare_rules(450000);
        r68.hole_clearance = 200000;
        const DrcResult res = check(b, r68);
        CHECK(of(res, vt::kShorting).size() == 1);
        CHECK(of(res, vt::kHoleClearance).empty());
    }
}

TEST_CASE("drill fields update one drill in file order", "[machining][board]") {
    const Bores split = one_via("(backdrill (size 0.4) (size 0.7)) (backdrill (layers B.Cu In2.Cu))");
    CHECK(split.layers == 0b1100u);
    CHECK(split.size == 700000);
    const Bores both = one_via("(tertiary_drill (layers F.Cu In1.Cu) (layers In2.Cu B.Cu)) (tertiary_drill (size 0.8))");
    CHECK(both.layers == 0b1100u);
    CHECK(both.size == 0);
    const Bores surface = one_via("(back_post_machining counterbore (size 0.9)) (back_post_machining counterbore (depth 0.8) (depth 0.3))");
    CHECK(surface.layers == 0b1000u);
    CHECK(surface.size == 900000);
    const auto p = read_board(four().raw(pad("P", 0, 0, "A", "(backdrill (size 0.8)) (backdrill (layers F.Cu In1.Cu))")).str());
    CHECK(p.pads.at(0).bores.layers == 0b0011u);

    // SetLayerPair clears a drill size if its stop layer is absent at that point.
    CHECK(one_via("(backdrill (size 0.8)) (layers F.Cu B.Cu) (backdrill (layers F.Cu In2.Cu))").layers == 0);
    CHECK(one_via("(backdrill (size 0.8) (layers F.Cu In3.Cu)) (layers F.Cu B.Cu) (backdrill (layers F.Cu In2.Cu))").layers == 0);
    CHECK(one_via("(backdrill (size 0.8) (layers F.Cu In3.Cu)) (backdrill (layers F.Cu In2.Cu))").layers == 0b0111u);
}

TEST_CASE("a via keeps the drill pair set at the layers field", "[machining][board]") {
    const auto read = [](const std::string& fields) {
        return read_board(four().raw("(via (at 0 0) (size 0.6) (drill 0.3) " + fields + " (net 0))").str());
    };
    const auto edited = read("(layers F.Cu In3.Cu) (drill 0.5)");
    REQUIRE_FALSE(edited.incomplete_geometry);
    CHECK(edited.vias.at(0).drill_end == 3);
    CHECK(edited.vias.at(0).drill == 500000);
    CHECK(read("(layers F.Cu In1.Cu) blind").vias.at(0).layer_to == 3);
    CHECK(read("blind (layers F.Cu In1.Cu) (layers In2.Cu F.Cu)").vias.at(0).layer_to == 2);
    const auto stale = read("blind (layers F.Cu In3.Cu)");
    REQUIRE_FALSE(stale.incomplete_geometry);
    CHECK(stale.vias.at(0).layer_to == stale.layer_index("In3.Cu"));
    CHECK(stale.vias.at(0).drill_end == stale.layer_index("In3.Cu"));
    CHECK(stale.vias.at(0).layers == 0b1111);
    CHECK(stale.vias.at(0).span == 0b10111);
    CHECK(read("(layers F.Cu F.Mask)").incomplete_geometry);
    CHECK(read("(layers F.Cu B.Cu) (drill 0)").vias.at(0).drill == 0);
    CHECK_FALSE(read("(layers F.Cu B.Cu) (drill 0) (drill 0.3)").incomplete_geometry);
}

TEST_CASE("zero drills follow the propagated net without changing the input board", "[machining][class_drill]") {
    auto p = four();
    p.via(0, 0, 0.6, 0, "A").raw(pad("P", 0, 0, "B", "", "smd circle (at 0 0) (size 1 1) (layers F.Cu)"));
    p.via(4, 0, 0.6, 0, "A", "F.Cu", "In1.Cu", "micro");
    const Board b = read_board(p.str());
    Rules r = bare_rules();
    r.assignments["A"] = {"Power"};
    r.via_drills["Power"] = {390000, 120000, 1};
    r.via_drills["Default"] = {220000, 140000, 2};
    r.min_drill = r.min_microvia_drill = 400000;
    const auto after = check(b, r);
    CHECK(after.via_drills_unchecked == 0);
    CHECK(of(after, vt::kDrill).at(0).actual == 220000);
    CHECK(of(after, vt::kMicroviaDrill).at(0).actual == 120000);
    DrcOptions keep;
    keep.propagate_nets = false;
    CHECK(of(run_drc(b, r, keep), vt::kDrill).at(0).actual == 390000);
    CHECK(b.vias.at(0).drill == 0);
    CHECK(b.vias.at(1).drill == 0);
    r.via_drills["Default"].via.reset();
    const auto missing = check(b, r);
    CHECK(missing.via_drills_unchecked == 0);
    CHECK(of(missing, vt::kDrill).at(0).actual == -1);
    r.via_drills["Default"].via = -2;
    CHECK(check(b, r).via_drills_unchecked == 1);
}

TEST_CASE("a net class drill changes hole spacing and annular width", "[machining][class_drill]") {
    const Board b = read_board(four().via(0, 0, 0.6, 0, "").via(1, 0, 0.6, 0.3, "").str());
    Rules r = bare_rules();
    r.min_annular = 130000;
    r.hole_to_hole = 680000;
    const auto small = check(b, r);
    CHECK(small.via_drills_unchecked == 0);
    CHECK(of(small, vt::kHoleToHole).empty());
    CHECK(of(small, vt::kAnnular).empty());
    r.via_drills["Default"].via = 400000;
    const auto large = check(b, r);
    CHECK(of(large, vt::kHoleToHole).at(0).actual == 650000);
    CHECK(of(large, vt::kAnnular).at(0).actual == 100000);
}

TEST_CASE("creepage: post-machined pad witness and parent-box filter match KiCad", "[machining][creepage]") {
    auto six = [] {
        Pcb p(false, 4);
        p.raw("(general (thickness 1.6))");
        p.edge_rect(0, 0, 80, 60);
        return p;
    };
    auto with_dru = [](const std::string& dru) {
        Rules r = bare_rules();
        r.custom = std::make_shared<RuleFile>(parse_rule_file(
            "(version 1)\n" + dru, {{"F.Cu"}, {"In1.Cu"}, {"In2.Cu"}, {"In3.Cu"}, {"In4.Cu"}, {"B.Cu"}}));
        return r;
    };
    // Seed 104070195: front counterbore makes B92 overlap B95 on F.Cu, so F.Cu reports (track, B95)
    // and B.Cu independently reports (B92, B95).
    {
        Pcb p = six();
        p.raw(pad("B92", 55, 55, "N4", "",
                  "thru_hole circle (at 0 0) (size 0.45 0.45) (drill 0.25) "
                  "(front_post_machining counterbore (size 0.45) (depth 0.04)) "
                  "(layers \"*.Cu\") (remove_unused_layers yes) (keep_end_layers no)"));
        p.raw(pad("B95", 55.287318, 54.531014, "N1", "",
                  "thru_hole circle (at 0 0) (size 0.8 0.8) (drill 0.3) "
                  "(front_post_machining countersink (size 0.8) (angle 120)) "
                  "(layers \"*.Cu\") (remove_unused_layers yes) (keep_end_layers yes)"));
        p.segment(55, 55, 54.288851, 56.160801, 0.25, "F.Cu", "N4");
        const Board b = read_board(p.str());
        const DrcResult res = check(b, with_dru("(rule c1 (severity warning) (condition \"A.Type == 'Pad'\") (constraint creepage (min 0.08mm)))"), true);
        const auto cr = of(res, vt::kCreepage);
        REQUIRE(cr.size() == 2);
        CHECK(cr[0].layer != cr[1].layer);
    }
    // Seed 104071134: countersunk NPTH pad's parent box (r=0.4 mm) is > 0.3 mm from the In2.Cu track,
    // so KiCad's GeneratePaths skips it at 0.3 mm and reports it at 1.0 mm.
    {
        Pcb p = six();
        p.raw(pad("B70", 65, 15, "", "",
                  "np_thru_hole circle (at 0 0) (size 0.8 0.8) (drill 0.8) "
                  "(front_post_machining countersink (size 1.4) (angle 60)) "
                  "(layers \"*.Cu\")"));
        p.segment(65, 15, 63.68581, 15, 0.25, "F.Cu", "");
        p.segment(35.185076, 14.155379, 34.357865, 17.930471, 0.25, "B.Cu", "N3");
        p.segment(66.099999, 13.5, 66.099999, 16.5, 0.2, "In2.Cu", "N3");
        const Board b = read_board(p.str());
        CHECK(of(check(b, with_dru("(rule c3 (severity warning) (layer inner) (condition \"A.Type == 'Pad'\") (constraint creepage (min 0.3mm)))"), true), vt::kCreepage).empty());
        CHECK(of(check(b, with_dru("(rule c3 (severity warning) (layer inner) (condition \"A.Type == 'Pad'\") (constraint creepage (min 1.0mm)))"), true), vt::kCreepage).size() == 1);
    }
}

TEST_CASE("machining: a via drill sees an unflashed NPTH pad on the layers they share", "[machining][drc]") {
    // Seed 104078831. Only F.Cu reaches the pad counterbore, outside the blind via's span.
    auto gaps = [](const std::string& size, double clearance, const std::string& drill = "0.4") {
        Pcb p(false, 4);
        p.raw("(general (thickness 1.6))");
        p.raw(pad("B60", 74.3, 55, "", "(front_post_machining counterbore (size 1.4) (depth 0.19))",
                  "np_thru_hole circle (at 0 0) (size " + size + " " + size + ") (drill 0.8) (layers \"*.Cu\")"));
        p.raw("(via blind (at 75 55) (size 0.6) (drill " + drill + ") (front_post_machining counterbore (size 0.6) (depth 0.907))"
              " (layers \"In1.Cu\" \"B.Cu\") (net \"\") (uuid \"via\"))");
        Rules r = bare_rules();
        r.hole_clearance = clearance;
        return of(check(read_board(p.str()), r), vt::kHoleClearance);
    };
    const auto full = gaps("0.8", 250000);
    REQUIRE(full.size() == 1);
    CHECK(full.front().layers == 0b111110u);
    CHECK(full.front().actual == 100000);
    const auto smaller = gaps("0.6", 250000);
    REQUIRE(smaller.size() == 1);
    CHECK(smaller.front().actual == 200000);
    CHECK(gaps("0.4", 250000).empty());
    CHECK(gaps("0.8", 100500).empty());
    CHECK(gaps("0.8", 100500, "0.400001").empty());  // the via drill radius truncates
    CHECK(gaps("0.8", 100500, "0.400002").size() == 1);
    CHECK(gaps("0.8", 0).empty());
}
