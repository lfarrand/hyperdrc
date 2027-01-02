// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <numbers>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/sexpr.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;

namespace {
bool has_note(const Board& b, const std::string& s) {
    return std::any_of(b.notes.begin(), b.notes.end(), [&](const std::string& n) { return n.find(s) != std::string::npos; });
}
}  // namespace

TEST_CASE("item IDs accept UUIDs and short hexadecimal timestamps", "[board]") {
    const std::string dashed = "01234567-89ab-CDEF-FeDc-bA9876543210";
    const std::array<unsigned char, 16> expected = {
        1, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef, 0xfe, 0xdc, 0xba, 0x98, 0x76, 0x54, 0x32, 0x10};
    CHECK(parse_item_id(dashed) == expected);
    CHECK(parse_item_id("{" + dashed + "}") == expected);
    CHECK(parse_item_id("0123456789abcdeffedcba9876543210") == expected);
    CHECK(parse_item_id("abc") == parse_item_id("00000000-0000-0000-0000-000000000abc"));
    CHECK(parse_item_id("DeAdBeEf") == parse_item_id("000000000000000000000000deadbeef"));
    CHECK(parse_item_id("0") == std::array<unsigned char, 16>{});
    for (const auto* bad : {"", "g", "100000000", "{abcd}", "1234567z"}) CHECK_FALSE(parse_item_id(bad));
    for (std::size_t i = 0; i < dashed.size(); ++i) {
        auto bad = dashed;
        bad[i] = bad[i] == '-' ? '0' : '\xff';
        CHECK_FALSE(parse_item_id(bad));
    }
}

TEST_CASE("copper layer order keys", "[board]") {
    int k = 0;
    CHECK(copper_order_key("F.Cu", k));
    CHECK(k == 0);
    CHECK(copper_order_key("In2.Cu", k));
    CHECK(k == 2);
    int b = 0;
    CHECK(copper_order_key("B.Cu", b));
    CHECK(b > 1000);
    CHECK_FALSE(copper_order_key("F.SilkS", k));
    CHECK_FALSE(copper_order_key("*.Cu", k));
    CHECK_FALSE(copper_order_key("In.Cu", k));
    CHECK_FALSE(copper_order_key("InX.Cu", k));
    CHECK_FALSE(copper_order_key("In0.Cu", k));
    CHECK_FALSE(copper_order_key("In12345.Cu", k));
}

TEST_CASE("reads layers in stack order whatever their numbers", "[board]") {
    // KiCad 9 numbers B.Cu as 2 and inner layers 4, 6, ...: order must come from the names.
    Board b = read_board(Pcb(true, 2).str());
    REQUIRE(b.copper_layers.size() == 4);
    CHECK(b.copper_layers[0] == "F.Cu");
    CHECK(b.copper_layers[1] == "In1.Cu");
    CHECK(b.copper_layers[2] == "In2.Cu");
    CHECK(b.copper_layers[3] == "B.Cu");
    CHECK(b.copper_index("In2.Cu") == 2);
    CHECK(b.copper_index("Edge.Cuts") == -1);
    CHECK(b.version == "20241229");
}

TEST_CASE("reads segments, arcs and vias with nets from a net table", "[board]") {
    Pcb p;
    p.segment(1, 2, 11, 2, 0.25, "F.Cu", "GND", "u1").arc(0, 0, 0.7071067811865476, 0.2928932188134524, 1, 1, 0.2, "B.Cu", "+5V")
        .via(5, 5, 0.6, 0.3, "SIG");
    Board b = read_board(p.str());
    REQUIRE(b.tracks.size() == 2);
    const Track& t = b.tracks[0];
    CHECK(t.a.x == 1e6);
    CHECK(t.b.x == 11e6);
    CHECK(t.width == 250000);
    CHECK(t.layer == 0);
    CHECK(b.nets[static_cast<std::size_t>(t.net)] == "GND");
    CHECK(t.uuid == "u1");
    CHECK_FALSE(t.arc);
    CHECK_FALSE(t.curved);
    const Track& a = b.tracks[1];
    CHECK(a.arc);
    CHECK(a.curved);
    CHECK(a.layer == 1);
    CHECK(a.geom.r == Approx(1e6));
    CHECK(a.geom.c.y == Approx(1e6));
    CHECK(b.nets[static_cast<std::size_t>(a.net)] == "+5V");
    REQUIRE(b.vias.size() == 1);
    CHECK(b.vias[0].size == Approx(600000));
    CHECK(b.vias[0].drill == Approx(300000));
    CHECK(b.vias[0].layer_from == 0);
    CHECK(b.vias[0].layer_to == 1);
    CHECK(b.nets[static_cast<std::size_t>(b.vias[0].net)] == "SIG");
    CHECK(b.nets[0].empty());
}

TEST_CASE("reads KiCad 10 style net names", "[board]") {
    Pcb p(false);
    p.segment(0, 0, 1, 0, 0.2, "F.Cu", "Net-(R1-Pad1)").segment(0, 1, 1, 1, 0.2, "F.Cu", "");
    Board b = read_board(p.str());
    CHECK(b.nets[static_cast<std::size_t>(b.tracks[0].net)] == "Net-(R1-Pad1)");
    CHECK(b.tracks[1].net == 0);
}

TEST_CASE("net edge cases", "[board]") {
    Pcb p;
    p.raw("(segment (start 0 0) (end 1 0) (width 0.2) (layer \"F.Cu\") (net 7))");   // not in table
    p.raw("(segment (start 0 1) (end 1 1) (width 0.2) (layer \"F.Cu\") (net 0))");   // no net
    p.raw("(segment (start 0 2) (end 1 2) (width 0.2) (layer \"F.Cu\"))");           // no net node
    p.raw("(segment (start 0 3) (end 1 3) (width 0.2) (layer \"F.Cu\") (net \"1\"))");  // quoted: a name
    Board b = read_board(p.str());
    CHECK(b.nets[static_cast<std::size_t>(b.tracks[0].net)] == "7");
    CHECK(has_note(b, "net number not in the net table"));
    CHECK(b.tracks[1].net == 0);
    CHECK(b.tracks[2].net == 0);
    CHECK(b.nets[static_cast<std::size_t>(b.tracks[3].net)] == "1");
    CHECK(b.tracks[3].net != b.net_id("GND"));
    // net without a table and the unquoted no-net code
    Board c = read_board("(kicad_pcb (layers (0 \"F.Cu\" signal)) (segment (start 0 0) (end 1 0) (width 0.2) (layer \"F.Cu\") (net 0)))");
    CHECK(c.tracks[0].net == 0);
    CHECK_THROWS_WITH(read_board("(kicad_pcb (segment (start 0 0) (end 1 0) (width 0.2) (layer \"F.Cu\") (net (x))))"),
                      ContainsSubstring("should be an atom"));
}

TEST_CASE("skips and notes what it can't use", "[board]") {
    Pcb p;
    p.raw("(segment (start 0 0) (end 1 0) (width 0.2) (layer \"F.SilkS\") (net 1))");
    p.raw("(segment (start 0 0) (end 1 0) (width 0.2) (layer \"F.SilkS\") (net 1))");
    p.raw("(arc (start 0 0) (mid 1 1) (end 2 0) (width 0.2) (layer \"F.Mask\") (net 1))");
    p.raw("(via (at 0 0) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"F.SilkS\") (net 1))");
    p.raw("(via (at 1 1) (size 0.6) (drill 0.3) (net 1))");
    p.raw("(via (at 2 2) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (padstack (mode front_inner_back)) (net 1))");
    p.raw("(footprint \"R\" (layer \"F.Cu\") (fp_line (start 0 0) (end 1 0) (layer \"Edge.Cuts\")) (fp_text reference \"R1\" (layer \"F.SilkS\")) (pad 1 smd rect (at 0 0) (size 1 1) (layers \"F.Cu\")))");
    p.raw("(module old (fp_line (start 0 0) (end 1 0) (layer \"F.SilkS\")) (fp_circle (center 0 0) (end 1 0)))");
    p.raw("(zone (net 1) (layer \"F.Cu\"))");
    p.raw("(gr_arc (start 0 0) (end 1 0) (angle 90) (layer \"Edge.Cuts\"))");
    p.raw("(footprint \"C\" (layer \"F.Cu\") (fp_arc (start 0 0) (end 1 0) (angle 90) (layer \"F.CrtYd\")))");
    p.raw("(gr_line (start 0 0) (end 1 0) (layer \"F.SilkS\"))");
    p.raw("(gr_text \"x\" (layer \"Edge.Cuts\"))");
    p.raw("stray-atom");
    Board b = read_board(p.str());
    CHECK(b.tracks.empty());
    REQUIRE(b.vias.size() == 2);
    CHECK(b.vias[0].layer_from == 0);
    CHECK(b.vias[0].layer_to == 1);
    REQUIRE(b.footprints.size() == 3);
    CHECK(b.footprints[0].reference == "R1");
    CHECK(b.pads.size() == 1);
    REQUIRE(b.zones.size() == 1);
    CHECK(b.zones[0].net == b.net_id("GND"));
    CHECK(b.edges.size() == 2);  // the footprint's Edge.Cuts line and the legacy Edge.Cuts arc
    CHECK(b.incomplete_geometry);  // the courtyard arc without a mid point is not read
    CHECK(has_note(b, "track on a layer that is not copper (F.SilkS) skipped (2 times, first at line"));
    CHECK(has_note(b, "arc track on a layer that is not copper (F.Mask)"));
    CHECK(has_note(b, "via with a layer that is not copper skipped"));
    CHECK(has_note(b, "via without two layers treated as through-hole"));
    // The inner padstack entry is checked even on this two-layer board.
    REQUIRE(b.vias[1].stack);
    CHECK(b.vias[1].stack->rule_layers == 0b111);
    CHECK(b.vias[1].size_on(b.layer_index("In1.Cu")) == 600000);
    CHECK_FALSE(has_note(b, "padstack"));
    CHECK_FALSE(has_note(b, "pads in"));
    CHECK(has_note(b, "1 zones not filled: not checked (fill them in KiCad, then check again)"));
    CHECK(has_note(b, "pre-KiCad-6 format"));
}

TEST_CASE("reads pre-KiCad-6 Edge.Cuts gr_arc and fp_arc", "[board]") {
    Pcb p(false);
    p.raw("(gr_arc (start 20 20) (end 30 20) (angle 90) (layer \"Edge.Cuts\") (width 0.05))");
    p.raw("(gr_arc (start 20 20) (end 30 20) (angle -90) (layer \"Edge.Cuts\") (width 0.05))");
    p.raw("(gr_arc (start 20 20) (end 30 20) (angle 360) (layer \"Edge.Cuts\") (width 0.05))");
    p.raw("(gr_arc (start 20 20) (end 30 20) (angle -360) (layer \"Edge.Cuts\") (width 0.05))");
    p.raw("(gr_arc (start 20 20) (end 30 20) (angle 0) (layer \"Edge.Cuts\") (width 0.05))");
    p.raw("(gr_arc (start 20 20) (end 30 20) (angle 720) (layer \"Edge.Cuts\") (width 0.05))");
    p.raw("(gr_arc (start 20 20) (end 30 20) (angle -720) (layer \"Edge.Cuts\") (width 0.05))");
    p.raw("(gr_arc (start 20 20) (end 30 20) (angle 359.5) (layer \"Edge.Cuts\") (width 0.05))");
    p.raw("(gr_arc (start 20 20) (end 30 20) (angle -359.5) (layer \"Edge.Cuts\") (width 0.05))");
    p.raw("(gr_arc (start 20 20) (end 30 20) (angle 450) (layer \"Edge.Cuts\") (width 0.05))");
    p.raw("(gr_arc (start 20 20) (end 30 20) (angle -450) (layer \"Edge.Cuts\") (width 0.05))");
    p.raw("(gr_arc (start 20 20) (end 25 20) (angle 0.01) (layer \"Edge.Cuts\") (width 0.05))");       // collinear: segment
    p.raw("(gr_arc (start 20 20) (end 23 20) (angle 0.000001) (layer \"Edge.Cuts\") (width 0.05))");   // rounds to full circle
    p.raw("(gr_arc (start 20 20) (end 20 20) (angle 90) (layer \"Edge.Cuts\") (width 0.05))");         // zero radius: full circle r=0
    p.raw("(footprint \"U1\" (layer \"F.Cu\") (at 50 40 90)"
          " (fp_arc (start 0 0) (end 2 0) (angle -90) (layer \"Edge.Cuts\") (width 0.1)))");
    const Board b = read_board(p.str());
    CHECK_FALSE(b.incomplete_geometry);
    CHECK(b.skipped_items == 0);
    REQUIRE(b.edges.size() == 15);
    REQUIRE(b.edge_shapes.size() == 15);
    // +90: start (30, 20) -> end (20, 30)
    CHECK(b.edges[0].curved);
    CHECK(b.edges[0].a.x == Catch::Approx(30e6));
    CHECK(b.edges[0].b.y == Catch::Approx(30e6));
    // -90: endpoints swapped -> start (20, 10), end (30, 20)
    CHECK(b.edges[1].curved);
    CHECK(b.edges[1].a.x == Catch::Approx(20e6));
    CHECK(b.edges[1].a.y == Catch::Approx(10e6));
    CHECK(b.edges[1].b.x == Catch::Approx(30e6));
    CHECK(b.edges[1].b.y == Catch::Approx(20e6));
    // 360, -360, 0, 720, -720, 0.000001: full circles
    for (std::size_t idx : {2u, 3u, 4u, 5u, 6u, 12u}) {
        CHECK(b.edges[idx].curved);
        CHECK(b.edges[idx].geom.sweep == Catch::Approx(2 * std::numbers::pi));
    }
    // 359.5 and -359.5: near-360 arcs
    CHECK(b.edges[7].curved);
    CHECK(b.edges[7].geom.sweep > std::numbers::pi);
    CHECK(b.edges[8].curved);
    CHECK(b.edges[8].geom.sweep > std::numbers::pi);
    // 450 matches +90; -450 matches -90
    CHECK(b.edges[9].a.x == Catch::Approx(b.edges[0].a.x));
    CHECK(b.edges[9].b.y == Catch::Approx(b.edges[0].b.y));
    CHECK(b.edges[10].a.y == Catch::Approx(b.edges[1].a.y));
    CHECK(b.edges[10].b.x == Catch::Approx(b.edges[1].b.x));
    // 0.01 deg on r=5 mm: collinear rounded points -> straight segment
    CHECK_FALSE(b.edges[11].curved);
    // zero radius: full circle of radius 0
    CHECK(b.edges[13].curved);
    CHECK(b.edges[13].geom.r == 0.0);
    CHECK(b.edges[13].geom.sweep == Catch::Approx(2 * std::numbers::pi));
    // rotated fp_arc: centre (50, 40), start (48, 40), end (50, 38)
    CHECK(b.edges[14].curved);
    CHECK(b.edges[14].a.x == Catch::Approx(48e6));
    CHECK(b.edges[14].a.y == Catch::Approx(40e6));
    CHECK(b.edges[14].b.x == Catch::Approx(50e6));
    CHECK(b.edges[14].b.y == Catch::Approx(38e6));
    CHECK(b.edges[14].drawn_centre.x == 50e6);
    CHECK(b.edges[14].drawn_centre.y == 40e6);
    CHECK(b.edges[14].drawn_start.x == 48e6);
    CHECK(b.edges[14].drawn_end.y == 38e6);
    CHECK(b.edge_shapes[14].legacy_arc);
    REQUIRE(b.edge_shapes[14].arc_centre.has_value());
    CHECK(b.edge_shapes[14].arc_centre->x == Catch::Approx(50e6));
    CHECK(b.edge_shapes[14].arc_centre->y == Catch::Approx(40e6));

    // Large finite angles normalize in O(1) via std::fmod (on both Edge.Cuts and copper graphics).
    {
        Pcb big(false);
        big.raw("(gr_arc (start 20 20) (end 30 20) (angle 721) (layer \"Edge.Cuts\"))");
        big.raw("(gr_arc (start 20 20) (end 30 20) (angle -721) (layer \"Edge.Cuts\"))");
        big.raw("(gr_arc (start 20 20) (end 30 20) (angle 1080) (layer \"Edge.Cuts\"))");
        big.raw("(gr_arc (start 20 20) (end 30 20) (angle -1080) (layer \"Edge.Cuts\"))");
        big.raw("(gr_arc (start 20 20) (end 30 20) (angle 810) (layer \"Edge.Cuts\"))");
        big.raw("(gr_arc (start 20 20) (end 30 20) (angle -810) (layer \"Edge.Cuts\"))");
        big.raw("(gr_arc (start 20 20) (end 30 20) (angle 1e12) (layer \"Edge.Cuts\"))");
        big.raw("(gr_arc (start 20 20) (end 30 20) (angle 1e300) (layer \"Edge.Cuts\"))");
        big.raw("(gr_arc (start 20 20) (end 30 20) (angle -1e300) (layer \"Edge.Cuts\"))");
        big.raw("(gr_arc (start 20 20) (end 30 20) (angle 721) (layer \"F.Cu\") (width 0.2))");
        big.raw("(gr_arc (start 20 20) (end 30 20) (angle 1e300) (layer \"F.Cu\") (width 0.2))");
        const Board bb = read_board(big.str());
        CHECK_FALSE(bb.incomplete_geometry);
        REQUIRE(bb.edges.size() == 9);
        REQUIRE(bb.graphics.size() == 2);
        // 1080 and -1080 normalize to full circles.
        CHECK(bb.edges[2].geom.sweep == Catch::Approx(2 * std::numbers::pi));
        CHECK(bb.edges[3].geom.sweep == Catch::Approx(2 * std::numbers::pi));
        // 810 matches +90; -810 matches -90.
        CHECK(bb.edges[4].a.x == Catch::Approx(b.edges[0].a.x));
        CHECK(bb.edges[4].b.y == Catch::Approx(b.edges[0].b.y));
        CHECK(bb.edges[5].a.y == Catch::Approx(b.edges[1].a.y));
        CHECK(bb.edges[5].b.x == Catch::Approx(b.edges[1].b.x));
        // 721 starts at (30, 20) and sweeps +1 deg; -721 swaps ends.
        CHECK(bb.edges[0].a.x == Catch::Approx(30e6));
        CHECK(bb.edges[0].b.y > 20e6);
        CHECK(bb.edges[1].b.x == Catch::Approx(30e6));
        CHECK(bb.edges[1].a.y < 20e6);
        // 1e12 and +-1e300 remain finite and normalized without hanging.
        for (std::size_t idx : {6u, 7u, 8u}) {
            CHECK(std::isfinite(bb.edges[idx].a.x));
            CHECK(std::isfinite(bb.edges[idx].b.y));
        }
    }
    Pcb missing(false);
    missing.raw("(gr_arc (start 20 20) (end 30 20) (layer \"Edge.Cuts\"))");
    CHECK_THROWS(read_board(missing.str()));
}

TEST_CASE("reads every kind of board outline", "[board]") {
    Pcb p;
    p.edge_rect(0, 0, 10, 5);
    p.raw("(gr_line (start 0 0) (end 0 -3) (layer \"Edge.Cuts\") (tstamp \"old-style\"))");
    p.raw("(gr_arc (start 1 0) (mid 0 1) (end -1 0) (layer \"Edge.Cuts\"))");
    p.raw("(gr_arc (start 1 0) (mid 2 0) (end 3 0) (layer \"Edge.Cuts\"))");  // collinear: a line
    p.raw("(gr_circle (center 20 20) (end 21 20) (fill no) (layer \"Edge.Cuts\"))");
    p.raw("(gr_poly (pts (xy 30 30) (xy 31 30) (arc (start 31 30) (mid 31.5 30.5) (end 31 31)) (xy 30 31) (junk)) (layer \"Edge.Cuts\"))");
    p.raw("(gr_poly (pts (arc (start 40 40) (mid 41 41) (end 40 42))) (layer \"Edge.Cuts\"))");
    p.raw("(gr_poly (pts (xy 50 50)) (layer \"Edge.Cuts\"))");               // degenerate: nothing
    p.raw("(gr_poly (pts (xy 60 60) (xy 61 60) (xy 60 60)) (layer \"Edge.Cuts\"))");  // closed already
    Board b = read_board(p.str());
    CHECK(b.edge_items == 9);
    std::size_t rect = 0, line = 0, arc = 0, circle = 0, poly = 0, curved = 0;
    for (const auto& e : b.edges) {
        rect += e.kind == "gr_rect";
        line += e.kind == "gr_line";
        arc += e.kind == "gr_arc";
        circle += e.kind == "gr_circle";
        poly += e.kind == "gr_poly";
        curved += e.curved;
    }
    CHECK(rect == 4);
    CHECK(line == 1);
    CHECK(arc == 2);
    CHECK(circle == 1);
    CHECK(poly == 3 + 26 + 36 + 1 + 2);  // Half circles of 0.5 and 1 mm give 26 and 36 chords.
    CHECK(curved == 2);
    auto it = std::find_if(b.edges.begin(), b.edges.end(), [](const EdgeSeg& e) { return e.kind == "gr_line"; });
    CHECK(it->uuid == "old-style");
    // edge items get distinct ids, the pieces of one item share theirs
    CHECK(b.edges.front().item == 0);
    CHECK(b.edges[3].item == 0);
    CHECK(it->item == 1);
    CHECK(b.skipped_items == 1);  // the polygon with one point
    CHECK(it->footprint == -1);
}

TEST_CASE("layers that aren't copper: names, zones on them, and what was skipped", "[board]") {
    Board b = read_board(
        "(kicad_pcb (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal) (5 \"F.SilkS\" user) (1 \"F.Mask\" user \"Green\") (39 \"User.1\" user))"
        " (zone (layer \"F.SilkS\")) (zone (layers \"F&B.Cu\" \"*.Mask\" \"F.Mask\")) (zone (layers \"F&B.CrtYd\")) (zone (layer \"B.Cu\"))"
        " (footprint \"L:A\" (layer \"F.Cu\") (at 0 0) (fp_line (start 0 0) (end 1 0) (layer \"Edge.Cuts\")))"
        " (gr_line (start 0 0) (end 1 0) (layer \"Edge.Cuts\"))"
        " (segment (start 0 0) (end 1 0) (width 0.2) (layer \"F.SilkS\"))"
        " (via (at 0 0) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"F.Mask\"))"
        " (gr_curve (pts (xy 0 0) (xy 1 1) (xy 2 1) (xy 3 0)) (layer \"Edge.Cuts\")))");
    using P = std::pair<std::string, std::string>;
    REQUIRE(b.tech_layers.size() >= 4);
    CHECK(b.tech_layers[0] == P("F.SilkS", "F.Silkscreen"));  // KiCad's standard name
    CHECK(b.tech_layers[1] == P("F.Mask", "Green"));          // the board's own
    CHECK(b.tech_layers[2] == P("User.1", ""));
    CHECK(b.tech_layers[static_cast<std::size_t>(b.edge_layer)].first == "Edge.Cuts");  // though the board doesn't list it
    auto names = [&](std::size_t z) {
        std::vector<std::string> out;
        for (int l : b.zones.at(z).tech_layers) out.push_back(b.tech_layers[static_cast<std::size_t>(l)].first);
        return out;
    };
    CHECK(names(0) == std::vector<std::string>{"F.SilkS"});
    CHECK(b.zones[0].layers == 0);
    CHECK(names(1) == std::vector<std::string>{"F.Mask", "B.Mask"});  // each once
    CHECK(b.zones[1].layers == 3);
    CHECK(names(2) == std::vector<std::string>{"F.CrtYd", "B.CrtYd"});
    CHECK(names(3).empty());
    REQUIRE(b.edges.size() == 3);
    CHECK(std::count_if(b.edges.begin(), b.edges.end(), [](const EdgeSeg& e) { return e.footprint == 0; }) == 1);
    CHECK(std::count_if(b.edges.begin(), b.edges.end(), [](const EdgeSeg& e) { return e.footprint == -1; }) == 2);
    CHECK(std::count_if(b.edges.begin(), b.edges.end(), [](const EdgeSeg& e) { return e.controls.has_value(); }) == 1);
    CHECK(b.skipped_items == 2);  // the track and the via
}

TEST_CASE("outline items keep what KiCad's creepage model needs", "[board][groove]") {
    Pcb p;
    // A half circle about (10, 10) in the two directions: the ends are by increasing angle.
    p.raw("(gr_arc (start 11 10) (mid 10 11) (end 9 10) (stroke (width 0.1) (type default)) (layer \"Edge.Cuts\"))");
    p.raw("(gr_arc (start 9 10) (mid 10 11) (end 11 10) (stroke (width 0.1) (type default)) (layer \"Edge.Cuts\"))");
    p.raw("(gr_circle (center 20 20) (end 21 20) (stroke (width 0.2) (type default)) (layer \"Edge.Cuts\"))");
    p.raw("(gr_rect (start 30 30) (end 32 34) (radius 0.5) (stroke (width 0) (type default)) (layer \"Edge.Cuts\"))");
    const Board b = read_board(p.str());
    REQUIRE(b.edges.size() == 11);
    auto at = [](Vec v, double x, double y) { return v.x == x * 1e6 && v.y == y * 1e6; };
    for (std::size_t i : {0u, 1u}) {
        CHECK(at(b.edges[i].drawn_centre, 10, 10));
        CHECK(at(b.edges[i].drawn_start, 11, 10));
        CHECK(at(b.edges[i].drawn_end, 9, 10));
        CHECK(b.edges[i].width == 100000);
    }
    CHECK((at(b.edges[2].drawn_centre, 20, 20) && at(b.edges[2].drawn_start, 21, 20)));
    CHECK(b.edges[2].width == 200000);
    for (std::size_t i = 3; i < b.edges.size(); ++i) CHECK(b.edges[i].corner_radius == 500000);
    CHECK(b.edges[2].corner_radius == 0);
}

TEST_CASE("an outline rectangle with rounded corners", "[board][footprint]") {
    // Sides and arcs as KiCad divides it, in a ring: each piece ends where the next one starts.
    auto ring = [](const Board& b) {
        for (std::size_t i = 0; i < b.edges.size(); ++i) {
            const Vec end = b.edges[i].b, next = b.edges[(i + 1) % b.edges.size()].a;
            CHECK(length(end - next) == 0);
        }
        CHECK(b.edge_items == 1);
    };
    auto rect = [](const std::string& body) {
        Pcb p;
        p.raw("(gr_rect " + body + " (layer \"Edge.Cuts\") (uuid \"r\"))");
        return read_board(p.str());
    };
    // The arcs: centre and radius (to 10 nm: the three points are whole nanometres) and the
    // direction of the middle of each.
    auto arcs = [](const Board& b) {
        std::vector<std::array<double, 5>> out;
        for (const auto& e : b.edges) {
            if (!e.curved) continue;
            const double t = e.geom.a0 + e.geom.sweep / 2;
            auto to = [](double v, double unit) { return std::round(v / unit) * unit; };
            const Arc& g = e.geom;
            out.push_back({to(g.c.x, 10) / 1e6, to(g.c.y, 10) / 1e6, to(g.r, 10) / 1e6, std::round(std::cos(t) * 100) / 100, std::round(std::sin(t) * 100) / 100});
        }
        std::sort(out.begin(), out.end());
        return out;
    };
    using Arcs = std::vector<std::array<double, 5>>;
    const Arcs quarters = {{2, 3, 1, -0.71, -0.71}, {2, 6, 1, -0.71, 0.71}, {10, 3, 1, 0.71, -0.71}, {10, 6, 1, 0.71, 0.71}};
    for (const char* ends : {"(start 1 2) (end 11 7)", "(start 11 7) (end 1 2)", "(start 1 7) (end 11 2)"}) {
        INFO(ends);
        const Board b = rect(std::string(ends) + " (radius 1) (fill no)");
        ring(b);
        CHECK(b.edges.size() == 8);
        CHECK(arcs(b) == quarters);
        CHECK_FALSE(b.incomplete_geometry);
        for (const auto& e : b.edges)
            if (e.curved) CHECK(e.geom.sweep == Approx(std::numbers::pi / 2));
    }
    // Two half circles when a side has no straight part. The radius is at most half a side.
    for (const char* radius : {"2", "9"}) {
        const Board wide = rect(std::string("(start 0 0) (end 10 4) (fill no) (radius ") + radius + ")");
        ring(wide);
        CHECK(wide.edges.size() == 4);
        CHECK(arcs(wide) == Arcs{{2, 2, 2, -1, 0}, {8, 2, 2, 1, 0}});
        const Board tall = rect(std::string("(start 0 0) (end 4 10) (fill no) (radius ") + radius + ")");
        ring(tall);
        CHECK(tall.edges.size() == 4);
        CHECK(arcs(tall) == Arcs{{2, 2, 2, 0, -1}, {2, 8, 2, 0, 1}});
        const Board round = rect(std::string("(start 0 0) (end 4 4) (fill no) (radius ") + radius + ")");
        ring(round);
        CHECK(round.edges.size() == 2);
        CHECK(arcs(round) == Arcs{{2, 2, 2, -1, 0}, {2, 2, 2, 1, 0}});
    }
    // An odd width in nanometres: KiCad cuts half of it down, and a side of 1 nm stays.
    const Board odd = rect("(start 0 0) (end 4.000001 10) (radius 3) (fill no)");
    ring(odd);
    CHECK(odd.edges.size() == 8);
    // No rounding: the plain rectangle.
    for (const char* radius : {"", "(radius 0)", "(radius -1)", "(radius 0.0000001)"}) {
        const Board b = rect(std::string("(start 0 0) (end 4 10) ") + radius);
        ring(b);
        CHECK(b.edges.size() == 4);
        CHECK(arcs(b).empty());
    }
    // In a footprint. Turned by 90 degrees, KiCad turns the corners and divides the result.
    auto in_footprint = [](const char* at) {
        Pcb p;
        p.raw(std::string("(footprint \"F\" (layer \"F.Cu\") (at ") + at +
              ") (fp_rect (start 0 0) (end 10 5) (radius 1) (stroke (width 0.05) (type solid)) (fill no) (layer \"Edge.Cuts\")))");
        return read_board(p.str());
    };
    const Board turned = in_footprint("20 30 90");  // x 20 to 25, y 20 to 30
    ring(turned);
    CHECK(arcs(turned) == Arcs{{21, 21, 1, -0.71, -0.71}, {21, 29, 1, -0.71, 0.71}, {24, 21, 1, 0.71, -0.71}, {24, 29, 1, 0.71, 0.71}});
    CHECK_FALSE(turned.incomplete_geometry);
    // At another angle KiCad makes a polygon, and a filled rectangle is measured as one: the arcs
    // stay, but the board is not certified.
    const Board askew = in_footprint("20 30 30");
    ring(askew);
    CHECK(arcs(askew).size() == 4);
    const Board filled = rect("(start 1 2) (end 11 7) (radius 1) (stroke (width 0.05) (type solid)) (fill yes)");
    CHECK(arcs(filled) == quarters);
    for (const Board* b : {&askew, &filled}) {
        CHECK(b->incomplete_geometry);
        CHECK(has_note(*b, "rounded Edge.Cuts rectangle not fully checked"));
    }
}

TEST_CASE("the last explicit graphic width wins, including legacy widths", "[board][graphic]") {
    const auto b = read_board(R"((kicad_pcb (version 20241229)
        (layers (0 F.Cu signal) (2 B.Cu signal) (27 Margin user))
        (gr_line (start 0 0) (end 1 0) (width 0.4) (stroke (type solid)) (layer Margin))
        (gr_line (start 0 1) (end 1 1) (width 0.4) (stroke (width 0.8)) (layer Margin))
        (gr_line (start 0 2) (end 1 2) (stroke (width 0.8)) (width 0.4) (layer Margin))
        (gr_rect (start 0 3) (end 1 4) (width 0.4) (stroke (width 0)) (fill yes) (layer F.Cu))))");
    REQUIRE(b.edges.size() == 3);
    CHECK(b.edges[0].width == 400000);
    CHECK(b.edges[1].width == 800000);
    CHECK(b.edges[2].width == 400000);
    REQUIRE(b.graphics.size() == 1);
    CHECK(b.graphics[0].geom.width == 0);
}

TEST_CASE("negative graphic strokes follow KiCad fill and default width rules", "[board][graphic]") {
    Pcb p;
    p.raw(R"((gr_line (start 2 3) (end 3 4) (width -0.5) (layer "F.Cu"))
        (gr_rect (start 5 5) (end 7 7) (stroke (width -0.000001)) (layer "F.Cu"))
        (gr_rect (start 8 8) (end 9 9) (stroke (width 0)) (layer "F.Cu"))
        (footprint "test" (at 10 10) (layer "F.Cu")
          (fp_poly (pts (xy 0 0) (xy 1 0) (xy 0 1)) (stroke (width -0.000001)) (fill yes) (layer "F.SilkS"))))");
    const auto b = read_board(p.str(), nullptr, 0, reads::kAll | reads::kDrawings);
    REQUIRE(b.graphics.size() == 3);
    CHECK(b.graphics[0].geom.width == 100000);
    CHECK(b.graphics[1].geom.width == 100000);
    CHECK_FALSE(b.graphics[1].geom.filled);
    CHECK(b.graphics[2].geom.filled);
    CHECK(b.graphics[2].geom.width == 0);
    const auto polygon = std::find_if(b.drawings.begin(), b.drawings.end(), [](const Drawing& g) { return g.kind == "fp_poly"; });
    REQUIRE(polygon != b.drawings.end());
    CHECK(polygon->geom.width == 0);
    CHECK(polygon->geom.filled);
}

TEST_CASE("board-level errors", "[board]") {
    CHECK_THROWS_WITH(read_board("(kicad_sch)"), ContainsSubstring("not a KiCad board"));
    CHECK_THROWS_WITH(read_board("(kicad_pcb (segment (end 1 0) (width 0.2) (layer \"F.Cu\")))"),
                      ContainsSubstring("'segment' is missing (start)"));
    CHECK_THROWS_WITH(read_board("(kicad_pcb (via (at 0 0) (size 0.6)))"), ContainsSubstring("missing (drill)"));
    CHECK_THROWS_WITH(read_board("(kicad_pcb (segment (start a 0) (end 1 0) (width 0.2) (layer \"F.Cu\")))"),
                      ContainsSubstring("expected a number"));
    CHECK_THROWS_WITH(read_board("(kicad_pcb (segment (start 1e7 0) (end 1 0) (width 0.2) (layer \"F.Cu\")))"),
                      ContainsSubstring("'start' value out of range"));
    CHECK_THROWS_WITH(read_board("(kicad_pcb (segment (start 0 0) (end 1 0) (width -0.2) (layer \"F.Cu\")))"),
                      ContainsSubstring("'width' must not be negative"));
    // no layer table: assume two layers and say so
    Board b = read_board("(kicad_pcb (segment (start 0 0) (end 1 0) (width 0.2) (layer \"B.Cu\")))");
    CHECK(b.copper_layers.size() == 2);
    CHECK(b.tracks[0].layer == 1);
    CHECK(has_note(b, "no copper layers declared"));
    // malformed layer entries are ignored
    Board c = read_board("(kicad_pcb (layers x (0) (0 \"F.Cu\" signal) (0 \"F.Cu\" signal)))");
    CHECK(c.copper_layers.size() == 1);
}

TEST_CASE("load_board reads files and reports missing ones", "[board]") {
    auto path = hd::test::write_tmp("load.kicad_pcb", Pcb().segment(0, 0, 1, 0, 0.2, "F.Cu", "GND").str());
    Board b = load_board(path);
    CHECK(b.tracks.size() == 1);
    CHECK_THROWS_WITH(load_board(hd::test::tmp_dir() / "does-not-exist.kicad_pcb"), ContainsSubstring("cannot open"));
}

TEST_CASE("via types, layer spans and unused-layer modes follow KiCad", "[board]") {
    Pcb p(true, 2);  // F.Cu, In1.Cu, In2.Cu, B.Cu
    p.raw("(via (at 0 0) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"In1.Cu\") (net 1))");  // unmarked: through
    p.raw("(via blind (at 1 0) (size 0.6) (drill 0.3) (layers \"In2.Cu\" \"F.Cu\") (net 1))");
    p.raw("(via buried (at 2 0) (size 0.6) (drill 0.3) (layers \"In1.Cu\" \"In2.Cu\") (net 1))");
    p.raw("(via micro (at 3 0) (size 0.3) (drill 0.1) (layers \"F.Cu\" \"In1.Cu\") (net 1))");
    p.raw("(via (at 4 0) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (remove_unused_layers yes) (keep_end_layers yes)"
          " (zone_layer_connections \"In2.Cu\" \"F.SilkS\" (x)) (net 1))");
    p.raw("(via (at 5 0) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (remove_unused_layers) (keep_end_layers no) (net 1))");
    p.raw("(via (at 6 0) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (remove_unused_layers no) (start_end_only yes) (net 1))");
    Board b = read_board(p.str());
    REQUIRE(b.vias.size() == 7);
    CHECK(b.vias[0].type == ViaType::Through);
    CHECK((b.vias[0].layer_from == 0 && b.vias[0].layer_to == 3));
    CHECK((b.vias[0].drill_start == 0 && b.vias[0].drill_end == 3));
    CHECK((b.vias[0].layers == 0xF && b.vias[0].span == 0xF));
    CHECK(b.vias[1].type == ViaType::Blind);
    CHECK((b.vias[1].layer_from == 0 && b.vias[1].layer_to == 2));
    CHECK(b.vias[2].type == ViaType::Buried);
    CHECK((b.vias[2].layer_from == 1 && b.vias[2].layer_to == 2));
    CHECK(b.vias[3].type == ViaType::Micro);
    CHECK(b.vias[3].micro);
    CHECK(b.vias[0].unused == UnusedLayers::KeepAll);
    CHECK(b.vias[4].unused == UnusedLayers::RemoveExceptStartEnd);
    CHECK(b.vias[4].zone_connections == 4u);  // In2.Cu only; non-copper names and lists are ignored
    CHECK(b.vias[5].unused == UnusedLayers::RemoveAll);
    CHECK(b.vias[6].unused == UnusedLayers::StartEndOnly);
}

namespace {
std::string with_version(std::string text, const std::string& v) {
    auto at = text.find("(version 20241229)");
    return text.replace(at, 18, "(version " + v + ")");
}
const Pad& pad_numbered(const Board& b, const std::string& n) {
    for (const auto& p : b.pads)
        if (p.number == n) return p;
    throw std::runtime_error("no pad " + n);
}
}  // namespace

TEST_CASE("footprints: placement, reference, attributes and overrides", "[board][footprint]") {
    Pcb p(true, 2);
    p.raw(R"X((footprint "Lib:R_0603" (layer "F.Cu") (uuid "fp-1") (at 10 20 90)
        (property "Reference" "R7" (at 0 -1 90) (layer "F.SilkS"))
        (property "Value" "10k" (at 0 1 90) (layer "F.Fab"))
        (attr smd dnp) (clearance 0.3) (zone_connect 2)
        (net_tie_pad_groups "1, 2" "3,4 ,5" "")
        (fp_line (start -1 0) (end 1 0) (stroke (width 0.1) (type solid)) (layer "F.SilkS"))
        (fp_rect (start -2 -1) (end 2 1) (stroke (width 0.05) (type solid)) (fill no) (layer "F.CrtYd") (uuid "crt"))
        (fp_line (start -2 -1) (end 2 -1) (stroke (width 0.05)) (layer "B.CrtYd"))
        (fp_arc (start 0 -1) (mid 1 0) (end 0 1) (width 0.05) (layer "F.CrtYd"))
        (fp_arc (start 0 -1) (end 0 1) (angle 90) (width 0.05) (layer "F.CrtYd"))
        (fp_circle (center 0 0) (end 0.5 0) (width 0.05) (fill yes) (layer "F.CrtYd"))
        (fp_poly (pts (xy 0 0) (xy 1 0) (arc (start 1 0) (mid 1.5 0.5) (end 1 1))) (width 0.05) (layer "F.CrtYd"))
        (fp_curve (pts (xy 0 0) (xy 1 0) (xy 1 1) (xy 0 1)) (layer "F.CrtYd"))
        (fp_line (start 3 0) (end 4 0) (stroke (width 0.1)) (layer "Edge.Cuts"))
        (fp_curve (pts (xy 0 0) (xy 1 0) (xy 1 1) (xy 0 1)) (layer "Edge.Cuts"))
        (fp_line (start 3 0) (end 4 0) (stroke (width 0.2)) (layer "F.Cu"))
        (fp_text user "x" (at 0 0) (layer "B.Cu"))
        (zone (net 0) (layer "F.Cu"))
        (model "x.wrl")
        (pad "1" smd rect (at -1 0 90) (size 1 0.5) (layers "F.Cu" "F.Mask") (net 1 "GND") (uuid "pad-1"))
        (pad "2" smd rect (at 1 0 180) (size 1 0.5) (layers "F.Cu") (net "+5V") (clearance 0.15) (zone_connect 0))
    ))X");
    Board b = read_board(p.str());
    REQUIRE(b.footprints.size() == 1);
    const Footprint& f = b.footprints[0];
    CHECK(f.reference == "R7");
    CHECK(f.lib_id == "Lib:R_0603");
    CHECK(f.uuid == "fp-1");
    CHECK(f.at.x == 10e6);
    CHECK(f.angle == 90);
    CHECK_FALSE(f.back);
    CHECK(f.has_attribute("dnp"));
    CHECK_FALSE(f.has_attribute("board_only"));
    REQUIRE(f.clearance);
    CHECK(*f.clearance == 300000);
    CHECK(f.zone_connect == 2);
    REQUIRE(f.net_tie_groups.size() == 3);  // the empty one keeps KiCad's group numbering
    CHECK(f.net_tie_groups[0] == std::vector<std::string>{"1", "2"});
    CHECK(f.net_tie_groups[1] == std::vector<std::string>{"3", "4", "5"});
    CHECK(f.net_tie_groups[2].empty());
    CHECK(f.net_tie_group("4") == 1);
    CHECK(f.net_tie_group("9") == -1);
    CHECK(f.first_pad == 0);
    CHECK(f.pad_count == 2);
    // Courtyards: rect, arc, circle and poly on the front (the old arc and the curve skipped).
    REQUIRE(f.courtyard[0].size() == 4);
    CHECK(f.courtyard[1].size() == 1);
    const FpGraphic& rect = f.courtyard[0][0];
    REQUIRE(rect.pts.size() == 4);
    CHECK(rect.pts[0].x == Approx(9e6));  // (-2, -1) turned 90 degrees: (-1, 2), then moved
    CHECK(rect.pts[0].y == Approx(22e6));
    CHECK(rect.uuid == "crt");
    CHECK(f.courtyard[0][1].curved);
    CHECK(f.courtyard[0][2].curved);
    CHECK(f.courtyard[0][2].filled);
    CHECK(f.courtyard[0][2].geom.r == Approx(0.5e6));
    const auto& polygon = f.courtyard[0][3].pts;
    REQUIRE(polygon.size() > 3);
    // KiCad turns the arc into chords before it places the footprint.
    CHECK(polygon.back().x == Approx(11e6));
    CHECK(polygon.back().y == Approx(19e6));
    // The footprint's outline graphic joins the board outline, placed.
    REQUIRE(b.edges.size() == 2);
    CHECK(b.edges[0].a.x == Approx(10e6));
    CHECK(b.edges[0].a.y == Approx(17e6));
    CHECK(b.edges[0].kind == "fp_line");
    // Pads: position relative to the footprint, angle as in the file (board frame).
    REQUIRE(b.pads.size() == 2);
    const Pad& p1 = b.pads[0];
    CHECK(p1.at.x == Approx(10e6));
    CHECK(p1.at.y == Approx(21e6));
    CHECK(p1.angle == 90);
    CHECK(p1.net == b.net_id("GND"));
    CHECK(p1.uuid == "pad-1");
    CHECK(p1.layers == 1u);
    CHECK_FALSE(p1.clearance);
    CHECK(b.pads[1].net == b.net_id("+5V"));
    REQUIRE(b.pads[1].clearance);
    CHECK(*b.pads[1].clearance == 150000);
    CHECK(b.pads[1].zone_connect == 0);
    CHECK_FALSE(has_note(b, "footprint text on copper layers not checked yet"));
    CHECK(has_note(b, "footprint arc in the pre-KiCad-6 format"));
    CHECK(has_note(b, "footprint graphic 'fp_curve' skipped"));
    CHECK_FALSE(has_note(b, "outline graphic 'fp_curve' skipped"));
    REQUIRE(b.edges[1].controls);
    CHECK(b.edges[1].controls->first.y == Approx(19e6));
    CHECK(b.incomplete_geometry);  // the pre-KiCad-6 fp_arc on F.CrtYd was skipped
    CHECK_FALSE(has_note(b, "arc in a footprint polygon read as short chords"));
}

TEST_CASE("footprints on the back, old reference text, legacy net ties and clearances", "[board][footprint]") {
    Pcb p;
    p.raw(R"X((footprint "NetTie" (layer "B.Cu") (at 1 2) (tags "net tie, short") (clearance 0) (zone_connect 1e300)
        (fp_text reference "NT1" (at 0 0) (layer "B.SilkS"))
        (pad "1" smd circle (at 0 0) (size 1 1) (layers "B.Cu") (clearance 0))
        (pad "2" smd circle (size 1 1) (layers "B.Cu"))
    ))X");
    Board b = read_board(with_version(p.str(), "20220101"));
    REQUIRE(b.footprints.size() == 1);
    const Footprint& f = b.footprints[0];
    CHECK(f.back);
    CHECK(f.reference == "NT1");
    CHECK_FALSE(f.clearance);  // before KiCad 9, 0 meant "not set"
    CHECK(f.zone_connect == -1);  // not one of KiCad's values
    CHECK_FALSE(b.pads[0].clearance);
    REQUIRE(f.net_tie_groups.size() == 1);
    CHECK(f.net_tie_groups[0] == std::vector<std::string>{"1", "2"});
    CHECK(b.pads[1].at.x == 1e6);  // no (at): the footprint's anchor
    CHECK(b.pads[1].layers == 2u);

    Board now = read_board(p.str());  // KiCad 9 and later: 0 is a real override, and no keyword net ties
    REQUIRE(now.footprints[0].clearance);
    CHECK(*now.footprints[0].clearance == 0);
    REQUIRE(now.pads[0].clearance);
    CHECK(now.footprints[0].net_tie_groups.empty());
}

TEST_CASE("footprints: legacy net ties append a group using the pad numbers as written", "[board][footprint]") {
    auto read = [](const std::string& number, const std::string& tags) {
        Pcb p;
        p.raw("(footprint \"NetTie\" (layer F.Cu) (at 0 0) " + tags +
              " (net_tie_pad_groups \"1\") (pad \"1\" smd rect (at 0 0) (size 1 1) (layers F.Cu))"
              " (pad \"" + number + "\" smd rect (at 2 0) (size 1 1) (layers F.Cu)))");
        return read_board(with_version(p.str(), "20220815")).footprints.at(0);
    };
    const std::string tags = "(tags \"net tie\")";
    const auto both = read("2", tags);
    REQUIRE(both.net_tie_groups.size() == 2);
    CHECK(both.net_tie_group("1") == 1);
    CHECK(both.net_tie_group("2") == 1);
    CHECK(read("", tags).net_tie_group("") == -1);
    const auto comma = read("2,3", tags);
    CHECK(comma.net_tie_group("2,3") == -1);
    CHECK(comma.net_tie_group("3") == 1);
    CHECK(read("2", tags + " (tags \"other\")").net_tie_group("2") == -1);
}

TEST_CASE("pad types, drills, layer sets and options", "[board][footprint]") {
    Pcb p(true, 2);
    p.raw(R"X((footprint "X" (layer "F.Cu") (at 0 0)
        (pad "1" thru_hole circle (at 0 0) (size 1.6 1.6) (drill 0.8) (layers "*.Cu" "*.Mask") (remove_unused_layers) (keep_end_layers) (zone_layer_connections "In1.Cu" "Nope.Cu"))
        (pad "2" thru_hole oval (at 5 0) (size 2 1) (drill oval 1.2 0.6 (offset 0.1 0)) (layers "*In.Cu"))
        (pad "3" thru_hole circle (at 10 0) (size 1 1) (layers "F&B.Cu"))
        (pad "4" smd rect (at 15 0) (size 1 1) (drill 0.5) (layers "F.Cu" "In7.Cu"))
        (pad "5" np_thru_hole circle (at 20 0) (size 1 1) (drill 1) (layers "*.Cu"))
        (pad "6" connect rect (at 25 0) (size 1 1) (layers "F.Cu"))
        (pad "7" non_component rect (at 30 0) (size 1 1) (layers "F.Cu"))
        (pad "8" smd custom (at 35 0) (size 0.5 0.5) (layers "F.Cu") (options (clearance convexhull) (anchor rect))
            (primitives (gr_line (start 0 0) (end 1 0) (stroke (width 0.2))) (gr_bbox (start 0 0) (end 1 1))
                        (gr_arc (start 0 0) (end 1 0) (angle 90)) (gr_rect (start 0 0) (end 1 1) (radius 0.1) (fill yes))
                        (gr_poly (pts (xy 0 0) (xy 1 0) (arc (start 1 0) (mid 1.5 0.5) (end 1 1)))) (gr_curve (pts (xy 0 0) (xy 1 1) (xy 2 1) (xy 3 0)))
                        (gr_text "?") (gr_line (start 0 1) (end 1 1))
                        (gr_arc (start 0 0) (mid 0.5 0.5) (end 1 0) (width 0.1)) (gr_circle (center 0 0) (end 0.2 0) (fill none))
                        (gr_poly (pts (xy 0 0) (xy 1 0) (arc (start 1 0) (mid 1.5 0) (end 2 0))) (fill no) (width 0.1))))
        (pad "9" thru_hole roundrect (at 40 0) (size 2 1) (drill 0.5) (layers "*.Cu") (roundrect_rratio 0.9) (backdrill (size 1)))
        (pad "10" smd rect (at 45 0) (size 1 1) (layers "F.Mask"))
        (pad "11" smd roundrect (at 50 0) (size 1 1) (layers "F.Cu") (chamfer_ratio 0.2) (chamfer top_left bottom_right junk))
        (pad "12" smd roundrect (at 55 0) (size 1 1) (layers "F.Cu") (chamfer_ratio 0) (chamfer))
        (pad "13" smd trapezoid (at 60 0) (size 1 1) (rect_delta 0.2 0) (layers "F.Cu"))
    ))X");
    Board b = read_board(p.str());
    REQUIRE(b.pads.size() == 13);
    const Pad& pth = pad_numbered(b, "1");
    CHECK(pth.attr == PadAttr::PTH);
    CHECK(pth.layers == 0b1111u);
    CHECK(pth.drill.x == 800000);
    CHECK(pth.has_hole());
    CHECK(pth.hole.radius == 400000);
    CHECK(pth.unused == UnusedLayers::RemoveExceptStartEnd);
    CHECK(pth.zone_connections == 0b10u);
    CHECK(pth.on_layer(3));
    CHECK_FALSE(pth.on_layer(64));
    CHECK_FALSE(pth.on_layer(-1));
    const Pad& slot = pad_numbered(b, "2");
    CHECK(slot.layers == 0b1111u);  // FOOTPRINT::FixUpPadsForBoard expands PTH pads onto all copper layers
    CHECK(slot.oblong);
    CHECK(slot.drill.x == 1200000);
    CHECK(slot.drill.y == 600000);
    CHECK(slot.hole.a.x == Approx(4.7e6));  // the hole stays at the pad; the offset moves the copper
    CHECK(slot.copper[0].parts[0].a.x == Approx(4.6e6));
    const Pad& nodrill = pad_numbered(b, "3");
    CHECK(nodrill.layers == 0b1111u);  // expanded onto all copper layers without a footprint (stackup ...)
    CHECK(nodrill.drill.x == 1);       // KiCad gives a through-hole pad without a drill a 1 nm one
    const Pad& smd = pad_numbered(b, "4");
    CHECK_FALSE(smd.has_hole());  // SMD pads have no hole, whatever the file says
    CHECK(smd.layers == 1u);      // In7.Cu isn't on this board
    const Pad& npth = b.pads[4];
    CHECK(npth.attr == PadAttr::NPTH);
    CHECK(npth.number.empty());
    CHECK(pad_numbered(b, "6").attr == PadAttr::Connector);
    CHECK(pad_numbered(b, "7").attr == PadAttr::SMD);
    const Pad& custom = pad_numbered(b, "8");
    CHECK(custom.convex_hull_clearance);
    CHECK(custom.copper[0].kind == PadShapeKind::Custom);
    // anchor + line + rect + poly + 3 Bezier chords + the default-width line + arc + ring + an
    // unfilled 4-point polygon (its collinear arc is two points) as 4 segments
    CHECK(custom.copper[0].parts.size() == 14);
    const Pad& rr = pad_numbered(b, "9");
    CHECK(rr.copper[0].parts.size() == 1);
    CHECK(rr.copper[0].parts[0].radius == 500000);  // the ratio is capped at 0.5
    CHECK(pad_numbered(b, "11").copper[0].kind == PadShapeKind::ChamferedRect);
    CHECK(pad_numbered(b, "11").copper[0].rratio == 0.25);
    CHECK(pad_numbered(b, "12").copper[0].kind == PadShapeKind::RoundRect);
    CHECK(pad_numbered(b, "13").copper[0].kind == PadShapeKind::Trapezoid);
    CHECK(has_note(b, "non-component pad read as an SMD pad"));
    CHECK(has_note(b, "custom pad arc in the pre-KiCad-6 format skipped"));
    CHECK(has_note(b, "custom pad rectangle with rounded corners read with square corners"));
    CHECK(has_note(b, "arc in a custom pad polygon read as short chords"));
    CHECK(has_note(b, "custom pad Bezier curve read as its control points"));
    CHECK(has_note(b, "custom pad primitive 'gr_text' skipped"));
    CHECK(rr.bores.layers == 0);  // a backdrill with no layers cuts nothing
    CHECK(has_note(b, "pad on no copper layer of this board"));

    // A footprint with a custom (stackup ...) keeps each PTH pad's declared copper layers.
    Pcb custom_stack(true, 2);
    custom_stack.raw(R"X((footprint "Y" (layer "F.Cu") (at 0 0)
        (stackup (layer "F.Cu") (layer "B.Cu"))
        (pad "1" thru_hole oval (at 0 0) (size 2 1) (drill oval 1.2 0.6) (layers "*In.Cu"))
        (pad "2" thru_hole circle (at 5 0) (size 1 1) (drill 0.5) (layers "F&B.Cu"))
    ))X");
    Board cb = read_board(custom_stack.str());
    REQUIRE(cb.pads.size() == 2);
    CHECK(cb.pads[0].layers == 0b0110u);
    CHECK(cb.pads[1].layers == 0b1001u);
}

TEST_CASE("padstacks: per-layer shapes", "[board][footprint]") {
    Pcb p(true, 2);
    p.raw(R"X((footprint "X" (layer "F.Cu") (at 0 0)
        (pad "1" thru_hole circle (at 0 0) (size 1.4 1.4) (drill 0.7) (layers "*.Cu")
            (padstack (mode front_inner_back) (layer "F.Cu" (shape rect) (size 1.5 1.5))
                      (layer "Inner" (shape circle) (size 0.9 0.9)) (layer "B.Cu" (shape oval) (size 1.6 1.2) (offset 0.1 0))))
        (pad "2" thru_hole circle (at 5 0) (size 1.4 1.4) (drill 0.7) (layers "*.Cu")
            (padstack (mode front_inner_back) (layer "Inner" (shape rect) (size 0.9 0.9))))
        (pad "3" thru_hole circle (at 10 0) (size 1.4 1.4) (drill 0.7) (layers "*.Cu")
            (padstack (mode custom) (layer "In1.Cu" (shape oval) (size 1.5 0.9)) (layer "Bogus.Cu" (shape rect)) (layer)))
    ))X");
    Board b = read_board(p.str());
    REQUIRE(b.pads.size() == 3);
    const Pad& fib = b.pads[0];
    REQUIRE(fib.copper.size() == 3);
    CHECK(fib.copper_on(0).kind == PadShapeKind::Rect);
    CHECK(fib.copper_on(1).kind == PadShapeKind::Circle);
    CHECK(fib.copper_on(2).kind == PadShapeKind::Circle);
    CHECK(fib.copper_on(3).kind == PadShapeKind::Oval);
    CHECK(fib.copper_on(3).parts[0].a.x == Approx(-100000));  // offset 0.1, oval half length 0.2
    CHECK(fib.copper_on(99).kind == PadShapeKind::Rect);       // out of range: the pad's own shape
    const Pad& inner_only = b.pads[1];
    CHECK(inner_only.copper_on(0).kind == PadShapeKind::Circle);
    CHECK(inner_only.copper_on(1).kind == PadShapeKind::Rect);
    CHECK(inner_only.copper_on(3).kind == PadShapeKind::Rect);  // no back entry: the inner one
    const Pad& custom = b.pads[2];
    CHECK(custom.copper_on(1).kind == PadShapeKind::Oval);
    CHECK(custom.copper_on(2).kind == PadShapeKind::Circle);
    CHECK(custom.copper_on(3).kind == PadShapeKind::Circle);
}

TEST_CASE("drawing bounds skip malformed and quoted footprint heads on a board without an outline", "[board][footprint]") {
    Pcb p;
    p.raw(R"((footprint""L (layer "F.Cu") (at 90 90))
             ("footprint" "t:quoted" (layer "F.Cu") (at 80 80))
             (footprint "t:valid" (layer "F.Cu") (at 10 20)
               (fp_line (start 0 0) (end 1 0) (stroke (width 0.2)) (layer "F.SilkS"))))");
    const auto b = read_board(p.bare());
    REQUIRE(b.footprints.size() == 1);
    REQUIRE(b.drawing_bounds);
    CHECK(b.drawing_bounds->minx == 9761875);  // The default Value extends beyond the line.
    CHECK(b.drawing_bounds->maxx == 11100000);
    CHECK(b.items_not_checked == 2);
}

TEST_CASE("footprint transforms, newer files and malformed pads", "[board][footprint]") {
    Pcb p;
    p.raw(R"X((footprint "T" (layer "F.Cu") (transform (translate 5 6) (rotate 180))
        (pad "1" smd rect (at 1 0 180) (size 1 1) (layers "F.Cu"))))X");
    p.raw(R"X((footprint "S" (layer "F.Cu") (transform (translate 5 6) (scale 2 2))
        (pad "1" smd rect (at 1 0) (size 1 1) (layers "F.Cu"))
        (fp_line (start 0 0) (end 1 0) (layer "Edge.Cuts"))))X");
    Board b = read_board(with_version(p.str(), "20260700"));
    REQUIRE(b.pads.size() == 1);
    CHECK(b.pads[0].at.x == Approx(4e6));
    CHECK(b.pads[0].at.y == Approx(6e6));
    CHECK(b.footprints.size() == 2);
    CHECK(b.edges.empty());
    CHECK(b.sliver_unread == UINT64_MAX);
    CHECK(has_note(b, "scaled footprint not read"));
    CHECK(b.scaled_footprints == 1);
    CHECK_FALSE(has_note(b, "newer than KiCad"));
    CHECK(has_note(read_board(with_version(p.str(), "20270101")), "newer than KiCad 11"));

    // One axis is enough, and a scale without its two numbers is not taken for 1.
    for (auto [scale, scaled] : {std::pair{"(scale 1 1)", false}, {"(scale 1 2)", true}, {"(scale 0.5 1)", true},
                                 {"(scale 2)", true}, {"(scale)", true}, {"(scale 1 1 2)", true}}) {
        INFO(scale);
        Pcb s;
        s.raw(std::string("(footprint \"S\" (layer \"F.Cu\") (transform (translate 5 6) ") + scale +
              ") (pad \"1\" smd rect (at 1 0) (size 1 1) (layers \"F.Cu\")))");
        Board sb = read_board(with_version(s.str(), "20260616"));
        CHECK(sb.scaled_footprints == (scaled ? 1u : 0u));
        CHECK(sb.pads.size() == (scaled ? 0u : 1u));
        CHECK(has_note(sb, "scaled footprint not read") == scaled);
    }

    // A second scale must not be hidden by the first. A model scale is unrelated.
    for (auto [fields, skip] : {
             std::pair{"(transform (scale 1 1) (scale 2 2))", true},
             {"(transform (scale 2 2) (scale 1 1))", true},
             {"(transform (scale 1 1) (scale 1 1))", true},
             {"(transform (scale 1 1)) (transform (scale 2 2))", true},
             {"(transform (scale 2 2)) (transform (scale 1 1))", true},
             {"(scale 2 2)", true},
             {"(scale 1 1) (transform (scale 1 1))", true},
             {R"((model "part.step" (scale (xyz 2 2 2))))", false}}) {
        INFO(fields);
        Pcb s;
        s.raw(std::string(R"((footprint "S" (layer "F.Cu") )") + fields +
              R"( (pad "1" smd rect (at 1 0) (size 1 1) (layers "F.Cu"))))");
        Board sb = read_board(s.str());
        CHECK(sb.scaled_footprints == (skip ? 1u : 0u));
        CHECK(sb.pads.size() == (skip ? 0u : 1u));
    }

    Pcb bad;
    bad.raw("(footprint \"X\" (pad \"1\" weird rect (at 0 0)))");
    CHECK_THROWS_WITH(read_board(bad.str()), ContainsSubstring("unknown pad type 'weird'"));
    Pcb bad2;
    bad2.raw("(footprint \"X\" (pad \"1\" smd hexagon (at 0 0)))");
    CHECK_THROWS_WITH(read_board(bad2.str()), ContainsSubstring("unknown pad shape 'hexagon'"));
    // KiCad makes a pad with a size of 0 or less 1 um. A negative drill is no hole.
    Pcb odd;
    odd.raw("(footprint \"X\" (pad \"1\" smd rect (at 0 0) (size -1 1)) (pad \"2\" thru_hole circle (at 5 0) (size 1 1) (drill -1)))");
    const Board n = read_board(odd.str());
    CHECK(pad_numbered(n, "1").geoms.at(0).size.x == 1000);
    CHECK(pad_numbered(n, "1").geoms.at(0).size.y == 1000);
    CHECK_FALSE(pad_numbered(n, "2").has_hole());
}

TEST_CASE("footprint filter keeps what matters and skips the rest", "[board][footprint]") {
    Pcb p;
    p.raw(R"X((footprint "X" (layer "F.Cu")
        (fp_line (start 0 0) (end 1 0) (layer "F.SilkS"))
        (fp_line (start 0 0) (end 1 0))
        (property "Value" "x" (layer "F.Fab"))
        (property "Reference" "U1" (layer "F.SilkS"))))X");
    Board b = read_board(p.str());
    REQUIRE(b.footprints.size() == 1);
    CHECK(b.footprints[0].reference == "U1");
    CHECK(b.footprints[0].courtyard[0].empty());
}

TEST_CASE("a graphic's layer field with any white space", "[board][footprint][courtyard]") {
    for (const char* layer : {"(layer \"F.CrtYd\")", "(layer  \"F.CrtYd\")", "(layer\n\t\"F.CrtYd\" )", "( layer \"F.CrtYd\")", "(layer F.CrtYd)", "(layer\tF.CrtYd\n)"}) {
        Pcb p(false);
        p.raw(std::string("(footprint \"L:P\" (layer \"F.Cu\") (uuid \"u\") (at 0 0) (fp_line (start 0 0) (end 1 0) (uuid \"layer\") ") + layer + ") (fp_line (start 0 0) (end 1 0) (layer  \"F.SilkS\")))");
        INFO(layer);
        CHECK(read_board(p.str()).footprints[0].courtyard[0].size() == 1);
    }
    // A zone's fill, which is read from the text.
    for (const char* layer : {"(layer \"F.Cu\")", "(layer   \"F.Cu\")", "(layer\n\t\tF.Cu\n)", "(layer F.Cu \r\n)", "( layer \"F.Cu\")",
                              R"((layer "\x46.Cu"))", "\n\t# (layer \"B.Cu\")\n (layer F.Cu)"}) {
        Pcb p(false);
        p.raw(std::string("(zone (net 0) (net_name \"\") (layer \"F.Cu\") (uuid \"z\") (polygon (pts (xy 0 0) (xy 9 0) (xy 9 9))) (filled_polygon ") + layer +
              " (pts (xy 0 0) (xy 9 0) (xy 9 9))))");
        INFO(layer);
        const Board board = read_board(p.str());
        REQUIRE(board.zones.size() == 1);
        REQUIRE(board.zones[0].fills.size() == 1);
        CHECK(board.zones[0].fills[0].layer == board.copper_index("F.Cu"));
    }
}

TEST_CASE("copper graphics and text that are not read are counted", "[board][review]") {
    // On the board and in footprints. Hidden footprint text is not copper, but KiCad 10 shows all
    // board text. An item without a layer is on F.Cu. Other layers don't count.
    Pcb p(false);
    p.raw("(gr_line (start 0 0) (end 5 0) (stroke (width 0.2)) (layer \"F.Cu\") (uuid \"g1\"))");
    p.raw("(gr_poly (pts (xy 0 0) (xy 1 0) (xy 1 1)) (layer \"B.Cu\") (uuid \"g2\"))");
    p.raw("(gr_curve (pts (xy 0 0) (xy 1 0) (xy 1 1) (xy 2 1)) (layer \"F.Cu\") (uuid \"g3\"))");
    p.raw("(gr_line (start 0 0) (end 5 0) (layer \"F.SilkS\") (uuid \"g4\"))");
    p.raw("(gr_text \"HV\" (at 5 5) (layer \"F.Cu\") (uuid \"t1\") (effects (font (size 1 1))))");
    p.raw("(gr_text \"hidden\" (at 5 5) (layer \"F.Cu\") (uuid \"t2\") (effects (font (size 1 1)) (hide yes)))");
    p.raw("(gr_text \"old hidden\" (at 5 5) (layer \"F.Cu\") hide (uuid \"t3\"))");
    p.raw("(gr_text \"shown\" (at 5 5) (layer \"B.Cu\") (uuid \"t4\") (hide no))");
    p.raw("(gr_text \"silk\" (at 5 5) (layer \"F.SilkS\") (uuid \"t5\"))");
    p.raw("(gr_text_box \"box\" (start 0 0) (end 4 2) (layer \"F.Cu\") (uuid \"t6\"))");
    p.raw("(dimension (type aligned) (layer \"F.Cu\") (uuid \"d1\") (pts (xy 0 0) (xy 5 0)))");
    p.raw("(gr_text \"no layer\" (at 5 5) (uuid \"t7\"))");
    p.raw("(gr_text \"hide\" (at 5 5) (layer \"F.Cu\") (uuid \"t8\"))");  // a text that says "hide" is shown
    p.raw("(footprint \"L:F\" (layer \"F.Cu\") (at 20 20) (uuid \"fp\")"
          " (property \"Reference\" \"R1\" (at 0 0) (layer \"F.Cu\") (uuid \"p1\"))"
          " (property \"Value\" \"1k\" (at 0 1) (layer \"F.Cu\") (hide yes) (uuid \"p2\"))"
          " (fp_text user \"x\" (at 0 2) (layer \"B.Cu\") (uuid \"p3\"))"
          " (fp_line (start 0 0) (end 1 0) (stroke (width 0.2)) (layer \"F.Cu\") (uuid \"l1\"))"
          " (fp_line (start 0 0) (end 1 0) (stroke (width 0.2)) (layer \"F.SilkS\") (uuid \"l2\")))");
    Board b = read_board(p.bare());
    CHECK(b.graphics.size() == 4);
    CHECK_FALSE(has_note(b, "graphics on copper layers"));
    // Board: 6 texts, 1 text box, 1 dimension. Footprint: 2 visible texts.
    CHECK(b.unread_copper == 1);
    CHECK(b.copper_texts == 9);
    CHECK(b.items_not_checked == 1);
    CHECK_FALSE(has_note(b, "text on copper layers not checked yet"));
    CHECK(has_note(b, "dimensions on copper layers not checked yet (at line"));
    CHECK_FALSE(has_note(b, "footprint text on copper layers not checked yet"));
    CHECK(b.edges.empty());
    // None: nothing to say.
    Pcb q(false);
    q.segment(0, 0, 1, 0, 0.2, "F.Cu", "A");
    Board clean = read_board(q.str());
    CHECK(clean.unread_copper == 0);
    CHECK_FALSE(has_note(clean, "not checked yet"));
    // Read the four control points. KiCad rejects a curve with fewer points.
    Pcb e(false);
    e.raw("(gr_curve (pts (xy 0 0) (xy 1 0) (xy 1 1) (xy 2 1)) (layer \"Edge.Cuts\") (uuid \"c1\"))");
    Board curve = read_board(e.str());
    REQUIRE(curve.edges.size() == 1);
    REQUIRE(curve.edges.front().controls);
    CHECK_FALSE(curve.incomplete_geometry);
    e.raw("(gr_curve (pts (xy 0 0) (xy 1 0)) (layer \"Edge.Cuts\"))");
    CHECK_THROWS_WITH(read_board(e.str()), ContainsSubstring("'gr_curve' needs 4 points"));
    CHECK_FALSE(clean.incomplete_geometry);
    CHECK(curve.unread_copper == 0);
}

namespace {
// The names of the groups that an item is in, the inner one first: "a < b".
std::string groups_of(const Board& b, int group) {
    std::string out;
    for (int g = group; g >= 0; g = b.groups[static_cast<std::size_t>(g)].parent)
        out += (g == group ? "" : " < ") + b.groups[static_cast<std::size_t>(g)].name;
    return out;
}
}  // namespace

TEST_CASE("groups: each item, a group in a group, and members that come later", "[board][groups]") {
    Pcb p(false);
    p.raw("(group \"outer\" (uuid \"a1\") (members \"a2\" \"f1\" \"b9\"))");
    p.raw("(group \"\" (uuid \"a2\") (locked yes) (members \"1\" \"2\" \"3\" \"4\" \"5\"))");
    p.segment(0, 0, 1, 0, 0.2, "F.Cu", "A", "1").segment(0, 1, 1, 1, 0.2, "F.Cu", "A", "6");
    p.raw("(via (at 5 5) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net \"A\") (uuid \"2\"))");
    p.raw("(zone (net \"A\") (layer \"F.Cu\") (uuid \"3\") (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1))))");
    p.raw("(gr_line (start 0 0) (end 9 0) (layer \"Edge.Cuts\") (uuid \"7\"))");
    p.raw("(gr_rect (start 0 0) (end 9 9) (layer \"Edge.Cuts\") (uuid \"4\"))");  // four pieces
    p.raw("(gr_line (start 0 0) (end 9 0) (layer \"F.Cu\") (uuid \"b9\"))").raw("(gr_line (start 0 1) (end 9 1) (layer \"F.Cu\") (uuid \"ba\"))");
    p.raw("(arc (start 0 0) (mid 1 1) (end 2 0) (width 0.2) (layer \"F.Cu\") (net \"A\") (uuid \"5\"))");
    p.raw("(footprint \"L:F\" (layer \"F.Cu\") (at 0 0) (uuid \"f1\") (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (uuid \"8\")))");
    const Board b = read_board(p.str());
    REQUIRE(b.groups.size() == 2);
    REQUIRE(b.tracks.size() == 3);
    CHECK(groups_of(b, b.tracks[0].group) == " < outer");
    CHECK(b.tracks[1].group == -1);
    CHECK(groups_of(b, b.tracks[2].group) == " < outer");
    CHECK(groups_of(b, b.vias[0].group) == " < outer");
    CHECK(groups_of(b, b.zones[0].group) == " < outer");
    REQUIRE(b.edges.size() == 5);
    for (const EdgeSeg& e : b.edges) CHECK(groups_of(b, e.group) == (e.uuid == "4" ? " < outer" : ""));
    CHECK(groups_of(b, b.footprints[0].group) == "outer");
    REQUIRE(b.graphics.size() == 2);
    CHECK(groups_of(b, b.graphics[0].group) == "outer");
    CHECK(b.graphics[1].group == -1);
    CHECK(b.pads[0].group == -1);  // its footprint is in the group, not the pad itself
}

TEST_CASE("groups: one inside a footprint has only items of that footprint", "[board][groups]") {
    Pcb p(false);
    p.segment(0, 0, 1, 0, 0.2, "F.Cu", "A", "1");
    p.raw("(footprint \"L:F\" (layer \"F.Cu\") (at 0 0) (uuid \"f1\")"
          " (fp_line (start 0 0) (end 4 0) (layer \"Edge.Cuts\") (uuid \"b1\"))"
          " (fp_line (start 0 1) (end 4 1) (layer \"F.Cu\") (uuid \"b5\")) (fp_line (start 0 2) (end 4 2) (layer \"F.Cu\") (uuid \"b6\"))"
          " (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (uuid \"b2\"))"
          " (pad \"2\" smd rect (at 2 0) (size 1 1) (layers \"F.Cu\") (uuid \"b3\"))"
          " (zone (net \"\") (layer \"F.Cu\") (uuid \"b4\") (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1))))"
          " (group \"pins\" (uuid \"a1\") (members \"b1\" \"b2\" \"b4\" \"b5\" \"1\" \"f1\")))");
    p.raw("(group \"board\" (uuid \"a2\") (members \"b2\" \"b3\" \"b6\" \"a1\" \"1\"))");
    const Board b = read_board(p.str());
    CHECK(b.edges[0].footprint == 0);
    CHECK(groups_of(b, b.edges[0].group) == "pins");
    CHECK(groups_of(b, b.pads[0].group) == "pins");
    CHECK(b.pads[1].group == -1);
    CHECK(groups_of(b, b.zones[0].group) == "pins");
    REQUIRE(b.graphics.size() == 2);
    CHECK(groups_of(b, b.graphics[0].group) == "pins");
    CHECK(b.graphics[1].group == -1);
    CHECK(b.footprints[0].group == -1);
    CHECK(groups_of(b, b.tracks[0].group) == "board");
}

TEST_CASE("groups: odd data gives what KiCad makes of it", "[board][groups]") {
    Pcb p(false);
    const std::string full = "0000beef-0000-4000-8000-0000000000aa";
    p.segment(0, 0, 1, 0, 0.2, "F.Cu", "A", "1")
        .segment(0, 1, 1, 1, 0.2, "F.Cu", "A", "2")
        .segment(0, 2, 1, 2, 0.2, "F.Cu", "A", "3")
        .segment(0, 3, 1, 3, 0.2, "F.Cu", "A", "4")
        .segment(0, 4, 1, 4, 0.2, "F.Cu", "A", "abc123")  // an id of KiCad 5
        .segment(0, 5, 1, 5, 0.2, "F.Cu", "A", full)
        .segment(0, 6, 1, 6, 0.2, "F.Cu", "A", "not-an-id")
        .segment(0, 7, 1, 7, 0.2, "F.Cu", "A", "d1")  // the id of a group too
        .segment(0, 8, 1, 8, 0.2, "F.Cu", "A", "9")   // two tracks with one id: the last has it
        .segment(0, 9, 1, 9, 0.2, "F.Cu", "A", "9");
    // two groups that name each other, and one that names itself: no loop
    p.raw("(group \"a\" (uuid \"a1\") (members \"1\" \"a2\"))").raw("(group \"b\" (uuid \"a2\") (members \"2\" \"a1\"))");
    p.raw("(group \"self\" (uuid \"a3\") (members \"a3\"))");
    // two groups with one id: the last one has the members of both
    p.raw("(group \"c\" (uuid \"a4\") (members \"3\"))").raw("(group \"d\" (uuid \"a4\") (members \"4\"))");
    p.raw("(group \"ids\" (id \"a5\") (members \"00000000-0000-0000-0000-000000ABC123\" \"{0000BEEF-0000-4000-8000-0000000000AA}\""
          " \"not-an-id\" \"\" \"0000beef-0000-4000-8000_0000000000aa\" \"d1\" \"9\"))");
    p.raw("(group \"has d1\" (uuid \"d1\") (members))");
    p.raw("(group \"no members\" (uuid \"a6\"))").raw("(group)").raw("(group \"no id\" (members \"7\"))");
    const Board b = read_board(p.str());
    REQUIRE(b.groups.size() == 10);
    REQUIRE(b.tracks.size() == 10);
    const char* want[] = {"a", "b < a", "d", "d", "ids", "ids", "", "", "", "ids"};
    for (std::size_t i = 0; i < b.tracks.size(); ++i) {
        INFO(i);
        CHECK(groups_of(b, b.tracks[i].group) == want[i]);
    }
    CHECK(b.groups[2].parent == -1);
    CHECK(groups_of(b, 6) == "has d1 < ids");  // the group has the id, not the track
}

TEST_CASE("groups: member lists accumulate and plain groups use the last identifier", "[board][groups]") {
    Pcb p(false);
    for (int i = 1; i <= 5; ++i) p.segment(0, i, 1, i, 0.2, "F.Cu", "A", std::to_string(i));
    p.raw(R"((group "a" (uuid "a1") (members) (members "1") (id "b1") (members "2")))")
        .raw(R"((group "b" (id "a2") (uuid "a3") (uuid "b2") (members "3")))")
        .raw(R"((generated (id "b3") (type tuning_pattern) (members "4") (members "5")))")
        .raw(R"((group "parent" (uuid "c1") (members "b1" "b2" "b3")))")
        .raw(R"((group "old" (uuid "c2") (members "a1" "a2" "a3")))");
    const Board b = read_board(p.str());
    REQUIRE(b.tracks.size() == 5);
    CHECK(groups_of(b, b.tracks[0].group) == "a < parent");
    CHECK(groups_of(b, b.tracks[1].group) == "a < parent");
    CHECK(groups_of(b, b.tracks[2].group) == "b < parent");
    CHECK(groups_of(b, b.tracks[3].group) == "Tuning Pattern < parent");
    CHECK(groups_of(b, b.tracks[4].group) == "Tuning Pattern < parent");
}

TEST_CASE("groups: the last group to name an item has it, a tuning pattern after the others", "[board][groups]") {
    Pcb p(false);
    p.segment(0, 0, 1, 0, 0.2, "F.Cu", "A", "1").segment(0, 1, 1, 1, 0.2, "F.Cu", "A", "2");
    p.raw("(generated (uuid \"a1\") (type tuning_pattern) (name \"mine\") (layer \"F.Cu\") (members \"1\"))");
    p.raw("(group \"first\" (uuid \"a2\") (members \"1\" \"2\"))").raw("(group \"second\" (uuid \"a3\") (members \"2\" \"a1\"))");
    const Board b = read_board(p.str());
    CHECK(groups_of(b, b.tracks[0].group) == "Tuning Pattern < second");
    CHECK(groups_of(b, b.tracks[1].group) == "second");
}

TEST_CASE("the sheet of a footprint, and the property that had it before KiCad 8", "[board]") {
    auto sheet = [](const std::string& version, const std::string& what) {
        const Board b = read_board("(kicad_pcb (version " + version + ") (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal))"
                                   " (footprint \"L:F\" (layer \"F.Cu\") (at 0 0) " + what + "))");
        return b.footprints.at(0).sheet;
    };
    CHECK(sheet("20241229", "(sheetname \"/power/buck/\") (sheetfile \"x.kicad_sch\")") == "/power/buck/");
    CHECK(sheet("20241229", "").empty());
    CHECK(sheet("20241229", "(sheetname)").empty());
    CHECK(sheet("20241229", "(property \"Sheetname\" \"/old/\")").empty());  // an ordinary field
    CHECK(sheet("20221018", "(property \"Sheetname\" \"/old/\")") == "/old/");
    CHECK(sheet("20221018", "(property \"Sheet name\" \"/old/\")") == "/old/");
    CHECK(sheet("20221018", R"((property "Sheetname" "/a/" (layer "F.Fab") (hide yes)))") == "/a/");
    CHECK(sheet("20221018", R"((property "Sheet name" "/b/" (layer "B.SilkS") (effects (hide yes))))") == "/b/");
    CHECK(sheet("20221018", "(property \"Sheetfile\" \"x.kicad_sch\")").empty());
}

TEST_CASE("a footprint property is hidden only by its own settings", "[board]") {
    auto visible = [](const std::string& setting) {
        Pcb p;
        p.raw(R"((footprint "L:F" (layer "F.Cu") (at 0 0) (property "Value" "R" (at 1 1) (layer "F.Fab") )"
              + setting + "))");
        return read_board(p.str()).texts.size();
    };
    CHECK(visible("(effects (hide yes))") == 0);
    CHECK(visible("(effects (font)) (other (hide yes))") == 1);
    CHECK(visible("(effects_extra (hide yes))") == 1);
    // A quotation mark inside a word cannot hide the next list.
    CHECK(visible(R"((hide yes) x" (hide no) y")") == 1);
}

TEST_CASE("a segment parse error keeps the file line number", "[board]") {
    try {
        read_board("(kicad_pcb\n\n(segment\n (start 0 0)\n (layer \"\xff\")))");
        FAIL("invalid UTF-8 accepted");
    } catch (const ParseError& e) {
        CHECK(e.line() == 5);
        CHECK_THAT(e.what(), ContainsSubstring("line 5: invalid UTF-8"));
    }
}

// ---- the formats of KiCad 5 to 9 (docs/PLAN.md, item 115) ----

namespace {
// A board of an older file format: Pcb writes the format of KiCad 9.
std::string old_board(long version, const std::string& items, const std::string& layers = "(0 \"F.Cu\" signal) (31 \"B.Cu\" signal)") {
    return "(kicad_pcb (version " + std::to_string(version) + ")\n (layers " + layers + ")\n " + items + ")\n";
}
}  // namespace

TEST_CASE("old formats: teardrop values without their opening bracket are read as KiCad reads them", "[board][formats]") {
    // KiCad 9 wrote this for a pad. The extra ')' ends the footprint and the board too early.
    const std::string broken =
        "(footprint \"L:R\" (layer \"F.Cu\") (uuid \"fp\") (at 10 10) (descr \"a \\\" ) filter_ratio\")\n"
        " (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net 1 \"GND\")\n"
        "  (teardrops (best_length_ratio 0.5) (max_length 1) (curved_edges no)filter_ratio 0.9)\n"
        "   (enabled yes)) (uuid \"pad-1\"))\n"
        " (pad \"2\" smd rect (at 2 0) (size 1 1) (layers \"F.Cu\") (net 2 \"+5V\") (uuid \"pad-2\")))";
    const std::string zone =
        "(zone (net 1) (net_name \"GND\") (layer \"F.Cu\") (uuid \"z\") (filled_areas_thickness no) (fill yes)"
        " (polygon (pts (xy 0 0) (xy 5 0) (xy 5 5))) (filled_polygon (layer \"F.Cu\") (pts (xy 1 1) (xy 4 1) (xy 4 4))))";
    Pcb p;
    p.raw(broken).raw(zone);
    Board b = read_board(p.str());
    REQUIRE(b.pads.size() == 2);
    CHECK(b.pads[0].uuid == "pad-1");
    CHECK(b.pads[1].uuid == "pad-2");
    REQUIRE(b.zones.size() == 1);
    REQUIRE(b.zones[0].fills.size() == 1);  // read from the corrected text, at its new position
    CHECK(b.zones[0].fills[0].poly.box().minx == Approx(1e6));
    CHECK(b.zones[0].fills[0].poly.box().maxx == Approx(4e6));
    CHECK(b.zones[0].line == 9);  // the lines are those of the file
    CHECK_FALSE(b.incomplete_geometry);
    // Any other text after the board is an error as before, and so is a second fault.
    CHECK_THROWS_WITH(read_board(Pcb().str() + "filter_rati 0.9)"), ContainsSubstring("unexpected data after top-level list"));
    CHECK_THROWS_WITH(read_board(p.str() + ")"), ContainsSubstring("unexpected data after top-level list"));
    CHECK_THROWS_AS(read_board("(kicad_pcb (a \"\\"), ParseError);
}

TEST_CASE("old formats: a KiCad 5 time is the id that KiCad gives the item", "[board][formats]") {
    auto id = [](const std::string& field) {
        Board b = read_board(old_board(20211014, "(segment (start 0 0) (end 1 0) (width 0.2) (layer \"F.Cu\") (net 0) " + field + ")"));
        return b.tracks.at(0).uuid;
    };
    CHECK(id("(tstamp 5A3BC0D1)") == "00000000-0000-0000-0000-00005a3bc0d1");
    CHECK(id("(tstamp ABC)") == "00000000-0000-0000-0000-000000000abc");
    CHECK(id("(tstamp 0)") == "00000000-0000-0000-0000-000000000000");
    CHECK(id("(tstamp 86e98949-1b38-4f6f-8aae-3dcbab10ed0c)") == "86e98949-1b38-4f6f-8aae-3dcbab10ed0c");
    CHECK(id("(tstamp not-hex)") == "not-hex");
    CHECK(id("(tstamp \"\")").empty());
    CHECK(id("(tstamp)").empty());
    CHECK(id("(tstamp (x))").empty());
    CHECK(id("(uuid (x))").empty());
    CHECK(id("").empty());
}

TEST_CASE("old formats: overbars in net names", "[board][formats]") {
    auto name = [](long version, const std::string& net) {
        Board b = read_board(old_board(version, "(net 0 \"\") (net 1 \"" + net + "\") (segment (start 0 0) (end 1 0) (width 0.2) (layer \"F.Cu\") (net 1))"));
        return b.nets.at(static_cast<std::size_t>(b.tracks.at(0).net));
    };
    CHECK(name(20210605, "~RESET~") == "~{RESET}");
    CHECK(name(20210605, "/~RESET") == "/~{RESET}");
    CHECK(name(20210605, "R~/W~X") == "R~{/W}X");
    CHECK(name(20210605, "~A B") == "~{A} B");
    CHECK(name(20210605, "Net-(U1-~CS)") == "Net-(U1-~{CS})");
    CHECK(name(20210605, "A~~B") == "A~B");
    CHECK(name(20210605, "~") == "~");
    CHECK(name(20210605, "~{RESET}") == "~{RESET}");
    CHECK(name(20210605, "A~~{B}") == "A~~{B}");
    CHECK(name(20210606, "~RESET~") == "~RESET~");
}

TEST_CASE("old formats: overbars in footprint fields and text require effects before 20210606", "[board][formats]") {
    auto field = [](long version, const std::string& body, std::string_view name) {
        Board b = read_board(old_board(version, body));
        REQUIRE(b.footprints.size() == 1);
        for (const FootprintField& f : b.footprints[0].fields)
            if (f.name == name) return f.text;
        return std::string("<missing>");
    };
    const std::string fp_val =
        "(footprint \"L:F\" (layer \"F.Cu\") (at 0 0)"
        " (fp_text reference \"~U1~\" (at 0 0) (layer \"F.SilkS\") (effects (font (size 1 1))))"
        " (fp_text value \"~CLK~\" (at 0 2) (layer \"F.Fab\") (hide yes) (effects (font (size 1 1)))))";
    CHECK(field(20210605, fp_val, "Value") == "~{CLK}");
    CHECK(field(20210605, fp_val, "Reference") == "~{U1}");
    CHECK(field(20210525, fp_val, "Value") == "~{CLK}");
    CHECK(field(20210606, fp_val, "Value") == "~CLK~");
    CHECK(field(20221018, fp_val, "Value") == "~CLK~");

    const std::string fp_no_effects =
        "(footprint \"L:F\" (layer \"F.Cu\") (at 0 0)"
        " (fp_text reference \"F1\" (at 0 0) (layer \"F.SilkS\"))"
        " (fp_text value \"~CLK~\" (at 0 2) (layer \"F.Fab\") (hide yes)))";
    CHECK(field(20210605, fp_no_effects, "Value") == "~CLK~");

    const std::string fp_prop =
        "(footprint \"L:F\" (layer \"F.Cu\") (at 0 0)"
        " (property \"Voltage\" \"~CLK~\" (at 0 2) (layer \"F.Fab\") (hide yes) (effects (font (size 1 1))))"
        " (property \"ki_description\" \"~RAW~\"))";
    CHECK(field(20210525, fp_prop, "Voltage") == "~{CLK}");
    CHECK(field(20210525, fp_prop, "Description") == "~RAW~");
    CHECK(field(20210606, fp_prop, "Voltage") == "~CLK~");

    const std::string legacy_mod =
        "(module \"L:F\" (layer \"F.Cu\") (tstamp 5A3BC0A1) (at 0 0)"
        " (fp_text reference \"F1\" (at 0 0) (layer \"F.SilkS\") (effects (font (size 1 1))))"
        " (fp_text value \"~CLK~\" (at 0 2) (layer \"F.Fab\") hide (effects (font (size 1 1))))"
        " (fp_text user \"~EN~\" (at 0 4) (layer \"F.Fab\") hide (effects (font (size 1 1)))))";
    CHECK(field(20171130, legacy_mod, "Value") == "~{CLK}");
    CHECK(field(20171130, legacy_mod, "Field4") == "~{EN}");

    // %V expands before overbar conversion, as in KiCad's parsePCB_TEXT.
    const std::string fp_var =
        "(footprint \"L:F\" (layer \"F.Cu\") (at 0 0)"
        " (fp_text value \"~%V~\" (at 0 2) (layer \"F.Fab\") (hide yes) (effects (font (size 1 1)))))";
    CHECK(field(20210605, fp_var, "Value") == "~{${VALUE}}~{}");

    // Visible gr_text also converts when (effects ...) is present before 20210606.
    Board b_old = read_board(old_board(20210605,
        "(gr_text \"~CLK~\" (at 0 0) (layer \"F.SilkS\") (effects (font (size 1 1))))"
        " (gr_text \"~CLK~\" (at 5 0) (layer \"F.SilkS\"))"));
    REQUIRE(b_old.texts.size() == 2);
    CHECK(b_old.texts[0].value == "~{CLK}");
    CHECK(b_old.texts[1].value == "~CLK~");
}

TEST_CASE("old formats: the name of a zone's net wins over its number", "[board][formats]") {
    Board b = read_board(old_board(20171130, "(net 0 \"\") (net 1 GND) (net 2 VCC)"
                                             " (zone (net 1) (net_name VCC) (layer F.Cu) (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1))))"
                                             " (zone (net 1) (net_name GND) (layer F.Cu) (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1))))"
                                             " (zone (net 1) (net_name \"\") (layer F.Cu) (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1))))"
                                             " (zone (net 1) (net_name NEW) (layer F.Cu) (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1))))"));
    REQUIRE(b.zones.size() == 4);
    CHECK(b.nets[static_cast<std::size_t>(b.zones[0].net)] == "VCC");
    CHECK(b.nets[static_cast<std::size_t>(b.zones[1].net)] == "GND");
    CHECK(b.nets[static_cast<std::size_t>(b.zones[2].net)] == "GND");
    CHECK(b.nets[static_cast<std::size_t>(b.zones[3].net)] == "NEW");
}

TEST_CASE("old formats: an old overbar in a zone's net name stays, as in KiCad", "[board][formats]") {
    // KiCad 10.0.9 converts the net table and not the zone's name, and then adds a net for it
    // (tests/python/test_old_formats.py, test_zone_overbar_with_kicad).
    auto zone_net = [](const std::string& name) {
        Board b = read_board(old_board(20210424, "(net 0 \"\") (net 1 \"~RESET~\")"
                                                 " (segment (start 0 0) (end 1 0) (width 0.2) (layer \"F.Cu\") (net 1))"
                                                 " (zone (net 1) (net_name \"" + name + "\") (layer F.Cu) (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1))))"));
        CHECK(b.nets.at(static_cast<std::size_t>(b.tracks.at(0).net)) == "~{RESET}");
        return b.nets.at(static_cast<std::size_t>(b.zones.at(0).net));
    };
    CHECK(zone_net("~RESET~") == "~RESET~");
    CHECK(zone_net("~{RESET}") == "~{RESET}");
    CHECK(zone_net("") == "~{RESET}");  // no name: the number applies
}

TEST_CASE("old formats: fills without a layer, and fills that KiCad makes larger", "[board][formats]") {
    auto zone = [](const std::string& fields, const std::string& layer = "") {
        return "(zone (net 0) (net_name \"\") (layer B.Cu) " + fields +
               " (fill yes) (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1))) (filled_polygon " + layer + "(pts (xy 0 0) (xy 1 0) (xy 1 1))))";
    };
    // KiCad 5: a fill has no layer. It is on the zone's layer.
    Board b = read_board(old_board(20211014, zone("(filled_areas_thickness no)")));
    REQUIRE(b.zones.at(0).fills.size() == 1);
    CHECK(b.zones[0].fills[0].layer == 1);
    CHECK_FALSE(b.incomplete_geometry);
    b = read_board(old_board(20211014, "(footprint \"L:F\" (layer \"F.Cu\") (at 0 0) " + zone("(filled_areas_thickness no)") + ")"));
    REQUIRE(b.zones.at(0).fills.size() == 1);
    CHECK(b.zones[0].fills[0].layer == 1);
    // A layer that is not on the board is not the zone's layer.
    b = read_board(old_board(20211014, zone("(filled_areas_thickness no)", "(layer \"In1.Cu\") ")));
    CHECK(b.zones.at(0).fills.empty());

    auto larger = [&](long version, const std::string& fields) {
        Board z = read_board(old_board(version, zone(fields)));
        CHECK(z.incomplete_geometry == has_note(z, "zone fill drawn with a thick outline"));
        return z.incomplete_geometry;
    };
    CHECK(larger(20171130, "(min_thickness 0.25)"));
    CHECK(larger(20241229, ""));
    CHECK(larger(20241229, "(filled_areas_thickness yes)"));
    CHECK_FALSE(larger(20241229, "(filled_areas_thickness no)"));
    CHECK_FALSE(larger(20241229, "(min_thickness 0)"));
    CHECK_FALSE(larger(20250210, ""));
    CHECK_FALSE(larger(20250210, "(filled_areas_thickness yes)"));
    CHECK_FALSE(larger(20241229, "(keepout (tracks not_allowed))"));
    CHECK(read_board(old_board(20171130, "(zone (net 0) (layer F.Cu) (fill yes) (fill_segments (pts (xy 0 0) (xy 1 0))))")).incomplete_geometry);
}

TEST_CASE("old formats: what is not read is not proven clean", "[board][formats]") {
    CHECK_FALSE(read_board(old_board(20211014, "")).incomplete_geometry);
    // Arcs given by their centre and an angle: read on Edge.Cuts, skipped on courtyards and custom pads.
    const std::string arc = "arc (start 0 0) (end 1 0) (angle 90) (layer ";
    const Board edge_arc = read_board(old_board(20171130, "(gr_" + arc + "Edge.Cuts))"));
    CHECK_FALSE(edge_arc.incomplete_geometry);
    REQUIRE(edge_arc.edges.size() == 1);
    CHECK(edge_arc.edges[0].curved);
    CHECK(read_board(old_board(20171130, "(module M (layer F.Cu) (at 0 0) (fp_" + arc + "F.CrtYd)))")).incomplete_geometry);
    CHECK_FALSE(read_board(old_board(20171130, "(module M (layer F.Cu) (at 0 0) (fp_" + arc + "F.SilkS)))")).incomplete_geometry);
    CHECK(read_board(old_board(20171130, "(module M (layer F.Cu) (at 0 0) (pad 1 smd custom (at 0 0) (size 1 1) (layers F.Cu)"
                                         " (primitives (gr_arc (start 0 0) (end 1 0) (angle 90) (width 0.1)))))")).incomplete_geometry);
    // Copper layers that the user renamed.
    Board b = read_board(old_board(20171130, "", "(0 Top signal) (1 GND_plane power) (31 B.Cu signal) (44 Edge.Cuts user) (45 Margin)"));
    CHECK(b.incomplete_geometry);
    CHECK(b.copper_layers.size() == 1);
    CHECK(has_note(b, "copper layer 'Top' with a KiCad 5 name not read"));
    CHECK(has_note(b, "copper layer 'GND_plane' with a KiCad 5 name not read"));
    CHECK_FALSE(has_note(b, "Edge.Cuts"));
    // A user layer of a later file can have the type of a copper layer.
    CHECK_FALSE(read_board(old_board(20241229, "", "(0 \"F.Cu\" signal) (2 \"B.Cu\" signal) (39 \"User.1\" signal)")).incomplete_geometry);
    // Rules in the board file: KiCad does not use those of the project.
    for (const char* rules : {"(net_class Default \"\" (clearance 0.2))", "(setup (max_error 0.005))", "(setup (pcbplotparams) (trace_min 0.2))"}) {
        Board r = read_board(old_board(20171130, rules));
        CHECK(r.unread_rules);
        CHECK(has_note(r, "rules in the board file (KiCad 5) not read"));
    }
    CHECK_FALSE(read_board(old_board(20211014, "(setup (stackup) (pad_to_mask_clearance 0) (grid_origin 0 0) (pcbplotparams))")).unread_rules);
}

TEST_CASE("the simple footprint fields and the full tree give the same pads", "[board][footprint]") {
    // An older module uses the full tree. A footprint with the same fields can
    // read the common fields directly. Put the placement after the pads.
    const std::string fields = R"pcb("L:X"
        (pad "1" smd roundrect (at 1 -2 90) (size 1.2 2) (layers "B.Cu" "B.Mask" "B.Paste")
            (roundrect_rratio 0.8) (net 1 "ignored") (pinfunction "a(b)") (pintype "free") (uuid "one"))
        (pad "2" smd oval (at 2 0) (size 1 2) (layers "F.Cu") (net "1") (uuid "two"))
        (pad "3" smd circle (at 1 0) (size 1 1) (layers "B.Cu") (net 9) (uuid "three"))
        (pad "4" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net "a\"b") (uuid "four"))
        (pad "5" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "B.Cu") (uuid "five"))
        (layer "B.Cu") (uuid "first") (uuid "second") (at 10 20 90) (at 1 1)
    )pcb";
    auto read = [&](const std::string& kind) {
        return read_board("(kicad_pcb (net 1 \"GND\") (" + kind + " " + fields + "))");
    };
    const Board direct = read("footprint"), tree = read("module");
    REQUIRE(direct.footprints.size() == 1);
    CHECK(direct.footprints.front().back);
    CHECK(direct.footprints.front().uuid == "first");
    CHECK(direct.notes == tree.notes);
    CHECK(direct.nets == tree.nets);
    REQUIRE(direct.pads.size() == 5);
    REQUIRE(tree.pads.size() == direct.pads.size());
    for (std::size_t i = 0; i < direct.pads.size(); ++i) {
        const Pad& a = direct.pads[i];
        const Pad& b = tree.pads[i];
        CHECK(a.number == b.number);
        CHECK(a.line == b.line);
        CHECK(a.uuid == b.uuid);
        CHECK(a.net == b.net);
        CHECK(a.layers == b.layers);
        CHECK(a.free == b.free);
        CHECK(a.at.x == b.at.x);
        CHECK(a.at.y == b.at.y);
        CHECK(a.angle == b.angle);
        CHECK(a.corner_ratio == b.corner_ratio);
        CHECK(a.corner_ratio == (i == 0 ? 0.5 : 0.25));
        CHECK(a.copper.at(0).rratio == b.copper.at(0).rratio);
        CHECK(a.copper.at(0).kind == b.copper.at(0).kind);
        CHECK(a.copper.at(0).size.x == b.copper.at(0).size.x);
        CHECK(a.copper.at(0).size.y == b.copper.at(0).size.y);
    }
}

TEST_CASE("direct footprint lines keep the geometry, groups and layer order of the full tree", "[board][footprint]") {
    const std::string fields = R"pcb("X" (at 3 4 33)
        (fp_line (start 1 -2) (end 3 4) (stroke (width 0.15) (type solid))
            (layer "F.SilkS") (uuid "FEED0000-0000-4000-8000-000000000001"))
        (fp_line (start 1 -2) (end 3 4) (stroke (width 0.01) (type solid))
            (layer "B.CrtYd") (uuid "feed0000-0000-4000-8000-000000000002"))
        (fp_line (start 1 -2) (end 3 4) (stroke (width 1e-6) (type solid))
            (layer "F.Fab") (uuid "12340000-0000-4000-8000-000000000001"))
        (fp_line (start 0 0) (end 0 0) (stroke (width 0.2) (type solid)) (layer "Cmts.User") (uuid "other"))
        (group "lines" (members "feed0000000040008000000000000001"))
    )pcb";
    auto read = [&](const std::string& kind) {
        return read_board("(kicad_pcb (setup (pad_to_mask_clearance -0.1)) (" + kind + " " + fields + "))");
    };
    const auto direct = read("footprint"), tree = read("module");
    CHECK(direct.notes == tree.notes);
    CHECK(direct.tech_layers == tree.tech_layers);
    CHECK(direct.shape_mask_margin == tree.shape_mask_margin);
    REQUIRE(direct.surface.size() == 3);
    REQUIRE(tree.surface.size() == direct.surface.size());
    CHECK(groups_of(direct, direct.surface[0].group) == "lines");
    CHECK(direct.surface[1].group == -1);
    CHECK(direct.surface[2].group == -1);
    auto same = [](const CopperGraphic& a, const CopperGraphic& b) {
        CHECK(a.kind == b.kind);
        CHECK(a.layer == b.layer);
        CHECK(a.uuid == b.uuid);
        CHECK(a.line == b.line);
        CHECK(a.footprint == b.footprint);
        CHECK(a.mask_margin == b.mask_margin);
        CHECK(a.geom.width == b.geom.width);
        REQUIRE(a.geom.pts.size() == 2);
        REQUIRE(b.geom.pts.size() == 2);
        for (std::size_t i = 0; i < 2; ++i) {
            CHECK(a.geom.pts[i].x == b.geom.pts[i].x);
            CHECK(a.geom.pts[i].y == b.geom.pts[i].y);
        }
        CHECK(a.copper.parts.size() == b.copper.parts.size());
    };
    for (std::size_t i = 0; i < 3; ++i) same(direct.surface[i], tree.surface[i]);
    REQUIRE(direct.other_graphics.size() == 1);
    REQUIRE(tree.other_graphics.size() == 1);
    same(direct.other_graphics.front(), tree.other_graphics.front());
    const auto& side = direct.footprints.at(0).courtyard[1];
    REQUIRE(side.size() == 1);
    CHECK(side[0].a.x == tree.footprints.at(0).courtyard[1].at(0).a.x);
    CHECK(side[0].b.y == tree.footprints.at(0).courtyard[1].at(0).b.y);
    CHECK(side[0].uuid == direct.surface[1].uuid);
}

TEST_CASE("footprint line exceptions still use the full reader", "[board][footprint]") {
    auto read = [](const std::string& width, const std::string& id, const std::string& extra) {
        return read_board("(kicad_pcb (footprint X (fp_line (start 0 0) (end 1 0) (stroke\n"
                          "(width " + width + ") (type solid)) (layer \"F.SilkS\")\n(uuid \"" + id + "\")" + extra + ")))");
    };
    CHECK_THROWS_WITH(read("bad", "g", ""), ContainsSubstring("line 2: 'width' expected a number"));
    CHECK_THROWS_WITH(read("0.1", "g\xff", ""), ContainsSubstring("line 3: invalid UTF-8"));
    CHECK(read("0.1", "g\\x31", "").surface.at(0).uuid == "g1");
    CHECK(read("0.1", "g", "(solder_mask_margin 0.3)").surface.at(0).mask_margin == 300000);
    CHECK(read("0", "g", "").surface.at(0).geom.width == 100000);
    CHECK(read_board("(kicad_pcb (footprint (fp_line (start 1 2) (end 3 4) (layer User.1))))", nullptr, 0,
                     reads::kAll & ~reads::kMaskRuleGraphics).other_graphics.empty());
}

TEST_CASE("a bad simple field still gives the original error and line", "[board][footprint]") {
    const std::string pad = R"pcb((kicad_pcb (footprint "L"
        (pad "1" smd rect (at 1 0)
        (size bad 1) (layers "F.Cu") (uuid "p")))))pcb";
    CHECK_THROWS_WITH(read_board(pad), "line 3: 'size' expected a number, got 'bad'");
    CHECK_THROWS_WITH(read_board("(kicad_pcb (footprint X (at 1\n 1000001)))"), "line 2: 'at' value out of range");
    CHECK_THROWS_WITH(read_board("(kicad_pcb (footprint X (at 1 2\n bad)))"), "line 2: 'at' expected a number, got 'bad'");
}

TEST_CASE("fill layers ignore comment lines and whitespace around the name", "[board][zone]") {
    const std::string text = R"pcb(# Unmatched punctuation in a comment (("
(kicad_pcb (net 1 "A#1")
    (zone (net 1) (layer F.Cu)
        (filled_polygon
          # (layer "B.Cu") (pts (xy 4 5))
          (layer
            F.Cu   ) (pts (xy 0 0) (xy 1 0) (xy 0 1)))
        (filled_polygon (layer "B\x2eCu") (pts (xy 0 0)
           # (xy 2 2)
           (xy 1 0) (xy 0 1)))))
# No final newline)pcb";
    for (unsigned threads : {1u, 4u}) {
        const Board b = read_board(std::string(4 << 20, ' ') + text, nullptr, threads);
        REQUIRE(b.zones.size() == 1);
        const auto& zone = b.zones.front();
        CHECK(zone.line == 3);
        CHECK(b.nets.at(static_cast<std::size_t>(zone.net)) == "A#1");
        REQUIRE(zone.fills.size() == 2);
        CHECK(zone.fills[0].layer == b.copper_index("F.Cu"));
        CHECK(zone.fills[1].layer == b.copper_index("B.Cu"));
        CHECK(zone.fills[1].poly.rings().front().size() == 3);
    }
    CHECK_THROWS_WITH(read_board("# header\n(kicad_pcb\n\t# )\n(segment))"), "line 4: 'segment' is missing (start)");
}

TEST_CASE("zone fills keep every point across whitespace and comments", "[board][zone]") {
    const std::string zone = R"pcb((zone (layer F.Cu)
        (filled_polygon (layer F.Cu)
            (pts (xy 0 0) (xy 2 0) (
              # (xy 9 9)
              xy 2 1) (xy 0 1)))
        (filled_polygon (layer F.Cu) (
            pts ( xy 0 0) ( xy 2 0) ( xy 2 1) ( xy 0 1)))))pcb";
    for (unsigned threads : {1u, 4u}) {
        const Board b = read_board("(kicad_pcb (version 20250210)" + std::string(4 << 20, ' ') + zone + ")", nullptr, threads);
        REQUIRE(b.zones.at(0).fills.size() == 2);
        for (const auto& fill : b.zones[0].fills) {
            const auto& ring = fill.poly.rings().at(0);
            REQUIRE(ring.size() == 4);
            CHECK(ring[2].x == 2e6);
            CHECK(ring[2].y == 1e6);
        }
        CHECK_FALSE(b.incomplete_geometry);
    }
    // parseOutlinePoints also accepts arcs. Never use a triangle made
    // from just the three straight vertices of such a fill.
    const Board arc = read_board(R"pcb((kicad_pcb (zone (layer F.Cu)
        (filled_polygon (layer F.Cu) (pts (xy 0 0) (xy 2 0)
            (arc (start 2 0) (mid 3 1) (end 2 2)) (xy 0 2))))))pcb");
    CHECK(arc.incomplete_geometry);
    CHECK(arc.zones.at(0).fills.empty());
    CHECK(has_note(arc, "vertex other than xy"));
}

TEST_CASE("only a complete xy keyword starts a fill point", "[board][zone]") {
    const std::string start = "(kicad_pcb (version 20250210)" + std::string(4 << 20, ' ') +
        "(zone (layer F.Cu) (filled_polygon (layer F.Cu) (pts (xy\t0 0) (xy 2 0) (xy\n0 1)))\n"
        "(filled_polygon (layer B.Cu) (pts (xy 0 0) (xy 2 0) (xy 2 1) ";
    for (unsigned threads : {1u, 8u}) {
        for (const auto* vertex : {"(x 0 1)", "(ay 0 1)", "(xz 0 1)", "(xyz 0 1)", "(xy0 0 1)"}) {
            CAPTURE(threads, vertex);
            const Board board = read_board(start + vertex + "))))", nullptr, threads);
            CHECK(board.incomplete_geometry);
            CHECK(has_note(board, "vertex other than xy"));
            const auto& fills = board.zones.at(0).fills;
            REQUIRE(fills.size() == 1);
            CHECK(fills.front().layer == board.copper_index("F.Cu"));
            CHECK(fills.front().poly.edge_count() == 3);
        }
        for (const auto* vertex : {"(xy)", "(xy 0)", "(xy 0 bad)", "( xy 0 bad)"}) {
            CAPTURE(threads, vertex);
            CHECK_THROWS_WITH(read_board(start + vertex + "))))", nullptr, threads),
                              "line 3: filled_polygon: bad coordinate");
        }
    }
}

TEST_CASE("parallel fills keep file order and the first error", "[board][zone]") {
    const std::string start = "(kicad_pcb\n" + std::string(4 << 20, ' ') + "\n";
    const std::string a = "(filled_polygon (layer F.Cu) (pts (xy 0 0) (xy 1 0) (xy 1 1)))";
    const std::string b = "(filled_polygon (layer B.Cu) (pts (xy 1 1) (xy 2 1) (xy 1 2)))";
    const std::string bad = "(filled_polygon (layer F.Cu) (pts (xy 1 bad)))";
    const std::string small = "(filled_polygon (layer F.Cu) (pts (xy 1 1)))";
    for (unsigned threads : {1u, 8u}) {
        const Board board = read_board(start + "(zone " + a + small + b + ")(zone " + b + "))", nullptr, threads);
        REQUIRE(board.zones.size() == 2);
        REQUIRE(board.zones[0].fills.size() == 2);
        CHECK(board.zones[0].fills[0].layer == 0);
        CHECK(board.zones[0].fills[1].layer == 1);
        CHECK(board.zones[0].fills[1].poly.edge_a(0).x == 1e6);
        REQUIRE(board.zones[1].fills.size() == 1);
        CHECK(board.zones[1].fills[0].layer == 1);
        CHECK_THROWS_WITH(read_board(start + "(zone " + a + "\n" + bad + "\n" + bad + "))", nullptr, threads),
                          "line 4: filled_polygon: bad coordinate");
        CHECK_THROWS_WITH(read_board(start + "(segment) (zone " + bad + bad + "))", nullptr, threads),
                          "line 3: 'segment' is missing (start)");
    }
    CHECK(read_board(start + "(zone " + b + "))", nullptr, 8).zones.at(0).fills.size() == 1);
}

TEST_CASE("zone indexes use the right points after the reader releases the file", "[board][zone][file]") {
    std::string text = "(kicad_pcb\n" + std::string(4 << 20, ' ');
    const std::string triangle = "(filled_polygon (layer B.Cu) (pts (xy 0 0) (xy 1 0) (xy 1 1)))";
    text += "(footprint X (at 5 5) (zone " + triangle + "))";
    for (int y = 1; y <= 12; ++y) {
        text += "(zone (filled_polygon (layer F.Cu) (pts (xy 1 1)))";
        text += "(filled_polygon (layer F.Mask) (pts (xy 0 0) (xy 1 0) (xy 1 1)))";
        text += "(filled_polygon (layer F.Cu) (pts";
        for (int x = 0; x <= 60; ++x)
            text += "(xy " + std::to_string(x) + " " + std::to_string(y) + ")";
        text += "(xy 60 20) (xy 0 20)))" + triangle + ")";
    }
    const auto path = hd::test::write_tmp("zone_indexes.kicad_pcb", text + ")");
    for (unsigned threads : {1u, 8u}) {
        const Board board = load_board(path, nullptr, threads);
        REQUIRE(board.zones.size() == 13);
        REQUIRE(board.zones.front().fills.size() == 1);
        CHECK(board.zones.front().fills.front().poly.edge_count() == 3);
        for (std::size_t i = 1; i < board.zones.size(); ++i) {
            const auto& fills = board.zones[i].fills;
            REQUIRE(fills.size() == 2);
            CHECK(fills[0].layer == 0);
            const Polygon& poly = fills[0].poly;
            REQUIRE(poly.edge_count() == 63);
            CHECK(poly.contains({30e6, 15e6}));
            CHECK(closest_point_polygon({30e6, 0}, poly).dist == static_cast<double>(i) * 1e6);
            CHECK(fills[1].layer == 1);
            CHECK(fills[1].poly.edge_count() == 3);
        }
    }
}

TEST_CASE("unused drill spans do not affect the next via", "[board]") {
    for (const bool skipped : {false, true}) {
        hd::test::Pcb p;
        if (skipped)
            p.raw("(via (at 1 2) (size 1) (drill 0.4) (layers F.Cu Bad) (backdrill (size 1) (layers F.Cu B.Cu)))");
        p.raw("(via (at 3 4) (size 1) (drill 0.4) (layers F.Cu B.Cu) (backdrill (size 1) (layers In1.Cu B.Cu)))");
        const Board b = read_board(p.str());
        REQUIRE(b.vias.size() == 1);
        CHECK(b.vias.front().bores.layers == 0);
        CHECK(b.incomplete_geometry == skipped);
        CHECK(b.skipped_items == (skipped ? 1 : 0));
    }
}

TEST_CASE("non-copper zone layers, wildcards and fills", "[board][zone]") {
    CHECK(non_copper_layer_index("B.SilkS") == 4);
    CHECK(non_copper_layer_index("B.Silkscreen") == 4);
    CHECK(non_copper_layer_index("F.SilkS") == 5);
    CHECK(non_copper_layer_index("F.Silkscreen") == 5);
    CHECK(non_copper_layer_index("B.Mask") == 6);
    CHECK(non_copper_layer_index("F.Mask") == 7);
    CHECK(non_copper_layer_index("Dwgs.User") == 8);
    CHECK(non_copper_layer_index("User.Drawings") == 8);
    CHECK(non_copper_layer_index("User.1") == 18);
    CHECK(non_copper_layer_index("User.45") == 62);
    CHECK(non_copper_layer_index("User.0") == -1);
    CHECK(non_copper_layer_index("User.46") == -1);
    CHECK(non_copper_layer_index("User.x") == -1);
    CHECK(non_copper_layer_index("User.123") == -1);
    CHECK(non_copper_layer_index("F.Cu") == -1);
    CHECK(non_copper_layer_index("Unknown.Layer") == -1);

    const std::string text =
        "(kicad_pcb (version 20241229) (layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal) (36 \"B.SilkS\" user))\n"
        "  (zone (layers \"*.Adhes\" \"*.Paste\" \"*.SilkS\" \"*.Mask\" \"*.CrtYd\" \"*.Fab\" \"F&B.Silkscreen\" \"*.Unknown\")"
        "    (keepout (copperpour not_allowed)) (polygon (pts (xy 0 0) (xy 10 0) (xy 10 10) (xy 0 10))))\n"
        "  (zone (layer \"B.SilkS\") (fill yes) (polygon (pts (xy 1 1) (xy 9 1) (xy 9 9) (xy 1 9)))"
        "    (filled_polygon (layer \"B.SilkS\") (pts (xy 2 2) (xy 8 2) (xy 8 8) (xy 2 8)))"
        "    (filled_polygon (pts (xy 3 3) (xy 7 3) (xy 7 7) (xy 3 7))))\n"
        "  (zone (layer \"B.Mask\") (fill yes) (polygon (pts (xy 1 1) (xy 9 1) (xy 9 9) (xy 1 9)))"
        "    (filled_polygon (layer B.Mask) (pts (xy 2 2) (xy 8 2) (xy 8 8) (xy 2 8))))\n"
        ")\n";
    for (unsigned threads : {1u, 4u}) {
        const Board b = read_board(text, nullptr, threads);
        REQUIRE(b.zones.size() == 3);
        const std::uint64_t want_wild = (std::uint64_t{1} << 0) | (std::uint64_t{1} << 1) |
                                        (std::uint64_t{1} << 2) | (std::uint64_t{1} << 3) |
                                        (std::uint64_t{1} << 4) | (std::uint64_t{1} << 5) |
                                        (std::uint64_t{1} << 6) | (std::uint64_t{1} << 7) |
                                        (std::uint64_t{1} << 14) | (std::uint64_t{1} << 15) |
                                        (std::uint64_t{1} << 16) | (std::uint64_t{1} << 17);
        CHECK(b.zones[0].other_layers == want_wild);
        CHECK(b.zones[0].layers == 0);
        CHECK(b.zones[1].other_layers == (std::uint64_t{1} << 4));
        REQUIRE(b.zones[1].other_fills.size() == 2);
        CHECK(b.zones[1].other_fills[0].layer == 4);
        CHECK(b.zones[1].other_fills[1].layer == 4);
        CHECK(b.zones[1].fills.empty());
        REQUIRE(b.zones[2].other_fills.size() == 1);
        CHECK(b.zones[2].other_fills[0].layer == 6);
    }
}

TEST_CASE("filled_polygon falls back to full parsing on whitespace after '(' or non-xy vertices", "[board][zone]") {
    const std::string spaced =
        "(kicad_pcb (version 20241229) (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal) (5 \"F.SilkS\" user))\n"
        "  (zone (net 1) (net_name \"GND\") (layer \"F.Cu\") (filled_areas_thickness no) (fill yes)\n"
        "    (polygon (pts (xy 0 0) (xy 10 0) (xy 10 10) (xy 0 10)))\n"
        "    (filled_polygon (layer \"F.Cu\") (pts ( xy 0 0) ( xy 10 0) ( xy 10 10) ( xy 0 10))))\n"
        "  (zone (net 0) (layer \"F.SilkS\") (fill yes)\n"
        "    (polygon (pts (xy 0 0) (xy 5 0) (xy 5 5) (xy 0 5)))\n"
        "    (filled_polygon ( layer \"F.SilkS\") (pts ( xy 1 1) ( xy 4 1) ( xy 4 4) ( xy 1 4))))\n"
        ")\n";
    for (unsigned threads : {1u, 4u}) {
        const Board b = read_board(spaced, nullptr, threads);
        CHECK_FALSE(b.incomplete_geometry);
        REQUIRE(b.zones.size() == 2);
        REQUIRE(b.zones[0].fills.size() == 1);
        CHECK(b.zones[0].fills[0].layer == 0);
        CHECK(b.zones[0].fills[0].poly.edge_count() == 4);
        REQUIRE(b.zones[1].other_fills.size() == 1);
        CHECK(b.zones[1].other_fills[0].layer == 5);
        CHECK(b.zones[1].other_fills[0].poly.edge_count() == 4);
    }

    const std::string arc_fill =
        "(kicad_pcb (version 20241229) (layers (0 \"F.Cu\" signal))\n"
        "  (zone (net 1) (layer \"F.Cu\") (fill yes)\n"
        "    (polygon (pts (xy 0 0) (xy 10 0) (xy 10 10)))\n"
        "    (filled_polygon (layer \"F.Cu\") (pts (xy 0 0) (arc (start 0 0) (mid 5 5) (end 10 0)) (xy 10 10))))\n"
        ")\n";
    const Board bad = read_board(arc_fill);
    CHECK(bad.incomplete_geometry);
    CHECK(has_note(bad, "zone fill with a vertex other than xy not checked"));
    CHECK(bad.zones.at(0).fills.empty());
}

namespace {
// The one footprint of a board of this version, with this content.
Footprint footprint_with(const std::string& body, const std::string& version = "20241229") {
    Pcb p;
    p.raw("(footprint \"L:F\" (layer \"F.Cu\") (at 1 1)\n" + body + ")");
    Board b = read_board(with_version(p.str(), version));
    REQUIRE(b.footprints.size() == 1);
    return b.footprints[0];
}
std::vector<std::string> field_names(const Footprint& f) {
    std::vector<std::string> out;
    for (const auto& x : f.fields) out.push_back(x.name);
    return out;
}
using Names = std::vector<std::string>;
}  // namespace

TEST_CASE("footprint fields", "[board][footprint]") {
    Footprint f = footprint_with(R"X(
        (property "Reference" "U3" (at 0 0) (layer "F.SilkS"))
        (property "Value" "10µF \"x\" (a)" (at 0 0) (layer "F.Fab") (hide yes))
        (property "Voltage" "230V" (at 0 0) (layer "F.Fab") (hide yes) (effects (font (size 1 1))))
        (property "Empty" "")
        (property "On copper" "c" (at 0 0) (layer "F.Cu"))
        (property "Voltage" "400V")
        (property "voltage" "12V")
        (property "ki_fp_filters" "C_*") (property "Footprint" "L:F")
        (property "Sheetname" "kept") (property "No text")
        (property Bare text))X");
    CHECK(f.reference == "U3");
    CHECK(field_names(f) == Names{"Reference", "Value", "Datasheet", "Description", "Voltage", "Empty", "On copper", "voltage", "Sheetname", "Bare"});
    CHECK(f.field("Reference") == "U3");
    CHECK(f.field("Value") == "10µF \"x\" (a)");
    CHECK(f.field("Voltage") == "400V");  // the last one of that name
    CHECK(f.field("voltage") == "12V");
    CHECK(f.field("On copper") == "c");
    CHECK(f.field("Bare") == "text");
    CHECK(f.field("Empty").empty());
    CHECK(f.field("Datasheet").empty());
    CHECK(f.field("VOLTAGE").empty());
    CHECK(f.field("Footprint").empty());
    CHECK(f.field("").empty());
    CHECK(field_names(footprint_with("")) == Names{"Reference", "Value", "Datasheet", "Description"});
}

TEST_CASE("footprint fields without a name are numbered from 42", "[board][footprint]") {
    Footprint f = footprint_with(R"X((property "A" "a") (property "" "b") (property "" "c") (property "Field43" "d"))X");
    CHECK(field_names(f) == Names{"Reference", "Value", "Datasheet", "Description", "A", "Field43", "Field44"});
    CHECK(f.field("Field43") == "d");
    CHECK(f.field("Field44") == "c");
}

TEST_CASE("footprint fields of older files", "[board][footprint]") {
    const std::string body = R"X(
        (property "Sheetfile" "a.kicad_sch") (property "Sheet file" "a") (property "Sheetname" "n") (property "Sheet name" "n")
        (property "ki_keywords" "k") (property "ki_locked" "") (property "ki_description" "A part") (property "Tol" "1%")
        (fp_text reference "R1" (at 0 0) (layer "F.SilkS"))
        (fp_text value locked "%R 4k7 %V%V" (at 0 0) (layer "F.Fab"))
        (fp_text user "shown, does not hide" (at 0 0) (layer "F.Fab"))
        (fp_text user "h1" (at 0 0) (layer "F.Fab") hide)
        (fp_text user locked "h2" (at 0 0) (layer "F.Cu") (hide yes))
        (fp_text user "h3" (at 0 0) (layer "F.Fab") (effects (font (size 1 1)) hide))
        (fp_text user "h4" (at 0 0) (layer "F.Fab") (hide no)))X";
    Footprint f = footprint_with(body, "20221018");
    CHECK(f.reference == "R1");
    CHECK(f.field("Value") == "${REFERENCE} 4k7 ${VALUE}${VALUE}");
    CHECK(f.field("Description") == "A part");
    CHECK(field_names(f) == Names{"Reference", "Value", "Datasheet", "Description", "Tol", "Field5", "Field6", "Field7"});
    CHECK(f.field("Field5") == "h1");
    CHECK(f.field("Field6") == "h2");
    CHECK(f.field("Field7") == "h3");
    // from KiCad 8 on, those properties are fields
    f = footprint_with(body, "20240108");
    CHECK(f.field("ki_description") == "A part");
    CHECK(f.field("Sheet file") == "a");
    CHECK(f.field("Description").empty());
    CHECK(f.fields.size() == 4 + 8 + 3);
}

TEST_CASE("rounded Edge.Cuts corner arcs round midpoints to whole nm like KiCad", "[board][edge]") {
    hd::test::Pcb p;
    p.raw(R"((gr_rect (start 0 0) (end 80 60) (radius 2) (stroke (width 0.05)) (fill no) (layer "Edge.Cuts")))");
    const Board b = read_board(p.str());
    // Four straight sides and four corner arcs; each corner arc's midpoint is KiROUNDed before CalcArcCenter.
    int arcs = 0;
    for (const auto& e : b.edges) {
        if (!e.curved) continue;
        ++arcs;
        CHECK(e.geom.mid.x == std::round(e.geom.mid.x));
        CHECK(e.geom.mid.y == std::round(e.geom.mid.y));
    }
    CHECK(arcs == 4);
}

TEST_CASE("non-cardinally rotated zero-size fp_rect is empty copper, while empty fp_poly stays unread", "[board][graphic]") {
    {
        hd::test::Pcb p;
        p.raw(R"((footprint "t:NT" (layer "F.Cu") (at 20 20 30)
            (net_tie_pad_groups "1" "2")
            (fp_rect (start -1.8 -0.5) (end -0.63 -0.5) (stroke (width 0.2)) (fill no) (layer "F.Cu"))
            (fp_rect (start 1.7 -0.7) (end 1.7 1.5) (stroke (width 0.2)) (fill yes) (layer "B.Cu"))
            (pad "1" smd rect (at -1 0 30) (size 0.8 0.8) (layers "F.Cu"))
            (pad "2" smd rect (at 1 0 30) (size 0.8 0.8) (layers "F.Cu"))))");
        const Board b = read_board(p.str());
        CHECK(b.graphics.empty());
        CHECK(b.unread_copper == 0);
        CHECK(b.items_not_checked == 0);
        REQUIRE(b.footprints.size() == 1);
        CHECK_FALSE(b.footprints[0].tie_unread);
    }
    {
        hd::test::Pcb p;
        p.raw(R"((footprint "t:E" (layer "F.Cu") (at 20 20 30)
            (net_tie_pad_groups "1" "2")
            (fp_poly (pts) (stroke (width 0.2)) (fill yes) (layer "F.Cu"))
            (pad "1" smd rect (at -1 0 30) (size 0.8 0.8) (layers "F.Cu"))
            (pad "2" smd rect (at 1 0 30) (size 0.8 0.8) (layers "F.Cu"))))");
        const Board b = read_board(p.str());
        CHECK(b.unread_copper == 1);
        CHECK(b.items_not_checked == 1);
        REQUIRE(b.footprints.size() == 1);
        CHECK(b.footprints[0].tie_unread);
    }
}

TEST_CASE("footprint line filter preserves source lines and copper", "[board][scan]") {
    const auto drawing = [](const std::string& layer, const std::string& uuid) {
        return "(fp_line\n\t\t\t(start -1.25 0)\n\t\t\t(end 3 4)\n\t\t\t(stroke\n\t\t\t\t(width 0.1)"
               "\n\t\t\t\t(type solid)\n\t\t\t)\n\t\t\t(layer \"" + layer + "\")\n\t\t\t(uuid \"" + uuid + "\")\n\t\t)";
    };
    const std::string id = "01234567-89ab-cdef-0123-456789abcdef";
    const std::string start = "(kicad_pcb (version 20241229) (footprint \"R\" (layer \"F.Cu\") (at 0 0) ";
    for (const std::string layer : {"User.1", "User.12", "F.SilkS", "B.Fab"}) {
        auto text = start + drawing(layer, id) + "\n\t\t" + drawing("F.Fab", id) + "\n\t\t" + drawing("F.Cu", id) +
                    ")\n(segment (start 1 1) (end 3 1) (width 0.3) (layer \"F.Cu\")))";
        const Board board = read_board(text);
        REQUIRE(board.graphics.size() == 1);
        REQUIRE(board.tracks.size() == 1);
        CHECK(board.tracks[0].line == 31);
    }
    auto malformed = start + drawing("F.Fab", id);
    malformed.resize(malformed.find(id) + 12);
    CHECK_THROWS_AS(read_board(malformed), ParseError);
    auto extra = start + drawing("User.12", id);
    extra.insert(extra.size() - 1, "(layer \"F.Cu\")");
    CHECK(read_board(extra + "))").graphics.size() == 1);
}

TEST_CASE("KiCad 11 board formats preserve copper and flag unsupported silkscreen", "[board][kicad11]") {
    for (const char* ver : {"20251101", "20260410", "20260508", "20260512", "20260513", "20260616", "20260816",
                            "20260830", "20260831", "20261031"}) {
        INFO(ver);
        Pcb p(false, 2);
        p.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND", "t1");
        p.via(5, 5, 0.6, 0.3, "GND");
        p.edge_rect(-5, -5, 20, 20);
        p.raw(R"X((footprint "R:R_0603" (layer "F.Cu") (uuid "fp1")
            (transform (translate 10 10) (rotate 90) (scale 1 1))
            (height 0.55)
            (attr smd exclude_from_sim)
            (property "Reference" "R1" (at 0 -1 90) (layer "F.SilkS"))
            (model (type extruded) (uuid "b1") (overall_height 0.55) (body_pcb_gap 0.05) (layer "F.Fab")
                   (material plastic) (color unspecified) (offset (xyz 0 0 0)) (scale (xyz 1 1 1)) (rotate (xyz 0 0 0)))
            (constraint (type coincident) (uuid "fc1") (members (member "p1" start)))
            (fp_line (start -1 0) (end 1 0) (stroke (width 0.1) (type solid)) (start_shape none) (end_shape none) (layer "F.Cu"))
            (fp_ellipse (center 0 0) (major_radius 1) (minor_radius 0.5) (rotation_angle 0) (stroke (width 0.1)) (layer "F.SilkS"))
            (fp_ellipse_arc (center 0 0) (major_radius 1) (minor_radius 0.5) (rotation_angle 0) (start_angle 0) (end_angle 90) (layer "F.Fab"))
            (pad "1" smd rect (at -1 0 90) (size 1 0.5) (layers "F.Cu") (net "GND") (uuid "p1"))))X");
        p.raw(R"X((zone (net "GND") (layer "F.Cu") (uuid "z1")
            (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))
            (placement (enabled yes) (link "lk1" (placement yes) (routing yes) (anchor "fp1")))
            (polygon (pts (xy 0 0) (xy 2 0) (xy 2 2)))))X");
        p.raw(R"X((zone (net "GND") (layer "F.Cu") (uuid "z2") (fill yes)
            (polygon (pts (xy 12 12) (xy 15 12) (xy 15 15)))
            (filled_polygon (layer "F.Cu") (island yes) (pts (xy 12 12) (xy 15 12) (xy 15 15)))))X");
        p.raw("(gr_ellipse (center 1 1) (major_radius 2) (minor_radius 1) (rotation_angle 15) (layer \"F.SilkS\"))");
        p.raw("(gr_ellipse_arc (center 1 1) (major_radius 2) (minor_radius 1) (rotation_angle 15) (start_angle 0) (end_angle 180) (layer \"F.Fab\"))");
        p.raw("(gr_line (start 0 0) (end 2 0) (stroke (width 0.2)) (start_shape arrow (length 1) (width 0.5)) (layer \"F.SilkS\"))");
        p.raw("(drill_chart (uuid \"dc1\") (layer \"F.Fab\") (units mm) (precision 3) (cells (table_cell \"0.3\" (layer \"F.Fab\"))))");
        p.raw("(stackup_table (uuid \"st1\") (layer \"Dwgs.User\") (units mm) (precision 3) (cells (table_cell \"F.Cu\" (layer \"Dwgs.User\"))))");
        p.raw("(drill_map (uuid \"dm1\") (layer \"User.Drawings\") (offset 0 0) (size 2) (span all) (outline_slots yes) (guide_cross no))");
        p.raw("(grid_item xy (at 0 0) (spacing 1 1) (extent 10 10) (angle 0) (priority 1) (tick_interval 5) (uuid \"g1\"))");
        p.raw("(grid_item polar (at 5 5) (spacing 1 15) (extent 10 360) (uuid \"g2\"))");
        p.raw("(constraint (type horizontal) (uuid \"c1\") (members (member \"t1\" start) (member \"t1\" end)) (driving yes))");
        p.raw("(net_chains)");
        const Board b = read_board(with_version(p.str(), ver));
        CHECK(b.version == ver);
        CHECK(has_note(b, "fp_ellipse on F.SilkS"));
        CHECK(has_note(b, "gr_ellipse on F.SilkS"));
        CHECK(has_note(b, "gr_line on F.SilkS"));
        CHECK(b.items_not_checked == 3);
        CHECK(b.unread_copper == 0);
        CHECK_FALSE(b.incomplete_geometry);
        REQUIRE(b.footprints.size() == 1);
        CHECK(b.footprints[0].has_attribute("exclude_from_sim"));
        REQUIRE(b.pads.size() == 1);
        CHECK(b.pads[0].at.x == Approx(10e6));
        CHECK(b.pads[0].at.y == Approx(11e6));
        REQUIRE(b.zones.size() == 2);
        CHECK(b.zones[1].fills.size() == 1);
    }
}

TEST_CASE("KiCad 11 footprint placements follow file order", "[board][kicad11]") {
    auto placed = [](const std::string& fields, double x, double y, double angle) {
        CAPTURE(fields);
        const auto text = Pcb(false).raw("(footprint F (layer F.Cu) " + fields +
            " (pad 1 smd rect (at 1 0) (size 1 1) (layers F.Cu)))").str();
        const auto b = read_board(with_version(text, "20261031"));
        REQUIRE(b.footprints.size() == 1);
        CHECK(b.footprints.front().angle == angle);
        REQUIRE(b.pads.size() == 1);
        CHECK(b.pads.front().at.x == x * 1e6);
        CHECK(b.pads.front().at.y == y * 1e6);
        CHECK(b.items_not_checked == 0);
    };
    placed("(transform (translate 1 2) (rotate 180) (translate 5 6) (rotate 90))", 5, 5, 90);
    placed("(at 5 6 90) (transform (rotate 180))", -1, 0, 180);
    placed("(at 5 6 90) (transform (translate 2 3))", 3, 3, 0);
    // The simple header reader takes (at ...). A newline forces the tree reader.
    for (const std::string at : {"(at ", "(at\n"}) {
        const auto prefix = "(transform (translate 8 9) (rotate 90)) " + at;
        placed(prefix + "5 6)", 5, 5, 90);
        placed(prefix + "5 6 0)", 6, 6, 0);
        placed(prefix + "5 6 180) (at 3 4)", 2, 4, 180);
    }
    CHECK_THROWS_AS(placed("(transform (translate 2 3) (translate bad 4))", 0, 0, 0), ParseError);
    CHECK_THROWS_AS(placed("(transform (rotate bad) (rotate 90))", 0, 0, 0), ParseError);
}

TEST_CASE("KiCad 11 uses the final generator type for notes and group membership", "[board][kicad11]") {
    for (const auto& [types, note] : {
             std::pair{"(type tuning_pattern) (type via_stitch)", "via stitching"},
             {"(type tuning_pattern) (type via_stitch) (guarded_net_name SIG)", "guard zones"},
             {"(type tuning_pattern) (type via_stack)", "microvia stacks"},
             {"(type tuning_pattern) (type future)", "generated item type 'future'"},
             {"(type tuning_pattern) (type \"\")", "generated item without a type"},
             {"(type via_stitch) (type tuning_pattern)", ""}}) {
        CAPTURE(types);
        Pcb p(false);
        p.segment(0, 1, 1, 1, 0.2, "F.Cu", "A", "1")
            .raw(std::string("(generated (uuid a1) ") + types + " (name G) (members 1))");
        for (const Reads what : {reads::kAll, reads::kTracks, reads::kVias}) {
            const auto b = read_board(with_version(p.str(), "20261031"), nullptr, 1, what);
            const bool tuning = *note == '\0';
            CHECK(b.items_not_checked == (tuning ? 0 : 1));
            if (!tuning) CHECK(has_note(b, note));
            REQUIRE(b.groups.size() == 1);
            CHECK(b.groups.front().tuning == tuning);
            if (what & reads::kTracks) {
                REQUIRE(b.tracks.size() == 1);
                CHECK(b.tracks.front().group == 0);
            }
        }
    }
}

TEST_CASE("KiCad 11 footprint text boxes use absolute board angles for rules", "[board][kicad11]") {
    const auto text = Pcb(false).raw(R"(
        (footprint F (layer F.Cu) (transform (translate 1 2) (rotate 30) (translate 10 20) (rotate -90))
            (fp_text_box "a" (start 0 0) (end 2 1) (layer F.SilkS))
            (fp_text_box "b" (start 0 2) (end 2 3) (angle 120) (layer F.SilkS))
            (fp_text user "c" (at 0 4 120) (layer F.SilkS)))
        (gr_text_box "d" (start 0 6) (end 2 7) (angle 120) (layer F.SilkS)))").str();
    const auto b = read_board(with_version(text, "20261031"));
    REQUIRE(b.texts.size() == 4);
    CHECK(b.texts[0].angle == 270);
    CHECK(b.texts[0].box_angle == 270);
    CHECK(b.texts[0].box_start.x == 10e6);
    CHECK(b.texts[0].box_start.y == 20e6);
    CHECK(b.texts[0].box_end.x == 9e6);
    CHECK(b.texts[0].box_end.y == 22e6);
    CHECK(b.texts[1].angle == 30);
    CHECK(b.texts[1].box_angle == 30);
    CHECK(b.texts[2].angle == 120);
    CHECK(b.texts[3].angle == 120);
}

TEST_CASE("KiCad 11 unchecked features fail closed with notes", "[board][kicad11]") {
    auto k11 = [](const std::string& body) {
        Pcb p(false, 2);
        p.raw(body);
        return read_board(with_version(p.str(), "20261031"));
    };

    SECTION("via stitching, guard zones, microvia stacks and unknown generators") {
        const Board b = k11(R"X(
            (via (at 1 1) (size 0.5) (drill 0.25) (layers "F.Cu" "B.Cu") (net "GND") (uuid "1"))
            (via micro (at 2 2) (size 0.3) (drill 0.1) (layers "F.Cu" "In1.Cu") (net "SIG") (uuid "2"))
            (via (at 3 3) (size 0.5) (drill 0.25) (layers "F.Cu" "B.Cu") (net "GND") (uuid "3"))
            (generated (uuid "a1") (type via_stitch) (name "STITCH_1") (layer "F.Cu")
                (pitch 2) (layout 0) (mode 0) (net_name "GND")
                (excluded_grid_cells (cells (ij 0 1) (ij 2 3)))
                (outline (pts (xy 0 0) (xy 5 0) (xy 5 5)))
                (templates (template (name "via") (via (at 0 0) (size 0.5) (drill 0.25) (layers "F.Cu" "B.Cu") (net "GND"))))
                (members "1"))
            (generated (uuid "a2") (type via_stitch) (name "") (layer "F.Cu")
                (mode 1) (net_name "GND") (guarded_net_name "CLK") (members "3"))
            (generated (uuid "a3") (type via_stack) (name "STACK_1") (layer "F.Cu")
                (start_layer "F.Cu") (end_layer "In2.Cu") (style "stacked") (filled yes) (capped yes)
                (templates (template (name "hop0") (via micro (at 0 0) (size 0.3) (drill 0.1) (layers "F.Cu" "In1.Cu"))))
                (members "2"))
            (generated (uuid "a4") (type via_stack) (name "") (layer "F.Cu") (members))
            (generated (uuid "a5") (type future_gen) (name "") (layer "F.Cu") (members))
        )X");
        // Template vias inside (templates ...) must not become board vias.
        CHECK(b.vias.size() == 3);
        CHECK(b.items_not_checked == 5);
        CHECK(b.unread_copper == 0);
        CHECK(has_note(b, "via stitching not checked yet"));
        CHECK(has_note(b, "guard zones not checked yet"));
        CHECK(has_note(b, "microvia stacks not checked yet (2 times"));
        CHECK(has_note(b, "generated item type 'future_gen' not checked yet"));
        CHECK(groups_of(b, b.vias[0].group) == "STITCH_1");
        CHECK(groups_of(b, b.vias[1].group) == "STACK_1");
        CHECK(groups_of(b, b.vias[2].group) == "Via Stitch");
        REQUIRE(b.groups.size() == 5);
        CHECK(b.groups[3].name == "Via Stack");
        CHECK(b.groups[4].name == "future_gen");
    }

    SECTION("copper thieving zones") {
        const Board b = k11(R"X(
            (zone (net "") (layer "F.Cu") (uuid "tz1")
                (fill yes (mode thieving) (thieving (type dots) (size 0.5) (gap 0.5) (width 0.1) (stagger yes) (orientation 45)))
                (polygon (pts (xy 0 0) (xy 10 0) (xy 10 10)))
                (filled_polygon (layer "F.Cu") (pts (xy 1 1) (xy 2 1) (xy 2 2))))
            (zone (net "") (layer "B.Cu") (uuid "tz2")
                (fill yes (thieving (type squares) (size 0.5) (gap 0.5)))
                (polygon (pts (xy 0 0) (xy 10 0) (xy 10 10))))
        )X");
        REQUIRE(b.zones.size() == 2);
        CHECK(b.zones[0].fills.size() == 1);
        CHECK(b.items_not_checked == 2);
        CHECK(has_note(b, "copper thieving zones not checked yet (2 times"));
    }

    SECTION("net chains") {
        const Board b = k11(R"X(
            (net_chains
                (net_chain (name "SPI_CLK") (members (net "A") (net "B")) (terminal_pad "p1") (terminal_pad "p2"))
                (net_chain (name "SPI_MOSI") (members (member (net 1)) (member (net 2)))))
        )X");
        CHECK(b.items_not_checked == 2);
        CHECK(b.unread_copper == 0);
        CHECK(has_note(b, "net chains not checked yet (2 times"));
    }

    SECTION("ellipses, elliptical arcs and line endings on copper, outline and courtyard") {
        const Board b = k11(R"X(
            (gr_ellipse (center 0 0) (major_radius 2) (minor_radius 1) (rotation_angle 0) (layer "F.Cu"))
            (gr_ellipse_arc (center 0 0) (major_radius 2) (minor_radius 1) (rotation_angle 0) (start_angle 0) (end_angle 90) (layer "Edge.Cuts"))
            (gr_line (start 0 0) (end 5 0) (stroke (width 0.2)) (start_shape arrow (length 1) (width 0.5)) (layer "F.Cu"))
            (gr_line (start 0 0) (end 5 0) (stroke (width 0.2)) (end_shape circle (length 1) (width 0.5)) (layer "Edge.Cuts"))
            (footprint "L:E" (layer "F.Cu") (transform (translate 10 10) (rotate 0) (scale 1 1))
                (fp_ellipse (center 0 0) (major_radius 2) (minor_radius 1) (rotation_angle 0) (layer "B.Cu"))
                (fp_ellipse_arc (center 0 0) (major_radius 2) (minor_radius 1) (rotation_angle 0) (start_angle 0) (end_angle 90) (layer "Edge.Cuts"))
                (fp_ellipse (center 0 0) (major_radius 2) (minor_radius 1) (rotation_angle 0) (layer "F.CrtYd"))
                (fp_ellipse_arc (center 0 0) (major_radius 2) (minor_radius 1) (rotation_angle 0) (start_angle 0) (end_angle 90) (layer "B.CrtYd"))
                (fp_line (start 0 0) (end 2 0) (stroke (width 0.2)) (end_shape square (length 0.5) (width 0.5)) (layer "F.Cu")))
        )X");
        CHECK(b.incomplete_geometry);
        CHECK(b.unread_copper == 4);
        CHECK(b.items_not_checked == 9);
        CHECK(has_note(b, "ellipses on copper layers not checked yet"));
        CHECK(has_note(b, "footprint ellipses on copper layers not checked yet"));
        CHECK(has_note(b, "graphic line endings on copper layers not checked yet (2 times"));
        CHECK(has_note(b, "outline graphic 'gr_ellipse_arc' skipped"));
        CHECK(has_note(b, "outline graphic 'fp_ellipse_arc' skipped"));
        CHECK(has_note(b, "outline graphic line endings not checked yet"));
        CHECK(has_note(b, "footprint graphic 'fp_ellipse' skipped"));
        CHECK(has_note(b, "footprint graphic 'fp_ellipse_arc' skipped"));
    }

    SECTION("unsupported shapes cannot clear a sliver, margin or drawing check") {
        const auto copper = k11("(gr_ellipse (layer B.Cu)) (drill_chart (layer F.Cu))");
        // The two inner layers stay readable. F.Cu and B.Cu are bits 0 and 3.
        CHECK(copper.sliver_unread == 0b1001);
        const auto margin = k11("(footprint R (layer F.Cu) (fp_ellipse (layer Margin)))");
        CHECK(margin.incomplete_geometry);
        CHECK(margin.items_not_checked == 1);
        const auto text = Pcb(false).raw("(gr_ellipse (layer F.Fab)) (stackup_table (layer B.Fab))").str();
        const auto drawings = read_board(text, nullptr, 1, reads::kAll | reads::kDrawings | reads::kPhysical);
        CHECK(drawings.items_not_checked == 1);
        CHECK(has_note(drawings, "drawing 'gr_ellipse' skipped"));
        CHECK(drawings.unread_technical != 0);
    }

    SECTION("generated tables default to F.Cu when no layer is given") {
        const Board b = k11("(drill_chart (uuid \"dc\")) (stackup_table (uuid \"st\"))");
        CHECK(b.unread_copper == 2);
        CHECK(b.items_not_checked == 2);
        CHECK(has_note(b, "drill charts on copper layers not checked yet"));
        CHECK(has_note(b, "stackup tables on copper layers not checked yet"));
    }

    SECTION("generated documentation tables feed text checks and disallow text") {
        const std::string text = Pcb(false).raw(R"X(
            (drill_chart (uuid "00000000-0000-0000-0000-0000000000dc") (layer "F.Fab")
                (cells (table_cell "0.3" (at 1 1) (layer "F.Fab") (effects (font (size 0.1 0.1))))))
            (stackup_table (uuid "00000000-0000-0000-0000-000000000057") (layer "B.Fab")
                (cells (table_cell "F.Cu" (at 2 2) (layer "B.Fab") (effects (font (size 0.2 0.2))))))
        )X").str();
        const Board b = read_board(text, nullptr, 1, reads::kAll | reads::kDrawings);
        CHECK(b.items_not_checked == 0);
        REQUIRE(b.texts.size() == 2);
        CHECK(b.texts[0].kind == Text::Cell);
        CHECK(b.texts[0].height == Approx(100000.0));
        CHECK(b.texts[1].kind == Text::Cell);
        CHECK(b.texts[1].height == Approx(200000.0));
        REQUIRE(b.extra_texts.size() == 2);
        CHECK(b.extra_texts[0].kind == Text::Table);
        CHECK(b.extra_texts[1].kind == Text::Table);
        CHECK(b.other_uuids.size() == 2);
    }

    SECTION("footprint line endings mark courtyard and net-tie geometry unread") {
        const Board b = k11(R"X(
            (footprint "NT" (layer "F.Cu") (at 0 0) (net_tie_pad_groups "1,2")
                (fp_line (start 0 0) (end 1 0) (stroke (width 0.2)) (start_shape arrow) (layer "F.Cu"))
                (fp_line (start 0 0) (end 1 0) (stroke (width 0.1)) (end_shape arrow) (layer "F.CrtYd"))
                (fp_line (start 0 0) (end 1 0) (stroke (width 0.1)) (start_shape arrow) (layer "B.CrtYd")))
        )X");
        REQUIRE(b.footprints.size() == 1);
        CHECK(b.footprints[0].tie_unread);
        CHECK(b.footprints[0].courtyard_unread[0]);
        CHECK(b.footprints[0].courtyard_unread[1]);
        CHECK(b.footprints[0].courtyard[0].empty());
        CHECK(b.footprints[0].courtyard[1].empty());
    }

    SECTION("custom properties across board and footprint items") {
        const Board b = k11(R"X(
            (segment (start 0 0) (end 1 0) (width 0.2) (layer "F.Cu") (net "A") (custom_property "k" "v"))
            (arc (start 0 0) (mid 1 1) (end 2 0) (width 0.2) (layer "F.Cu") (net "A") (custom_property "k" "v"))
            (via (at 5 5) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net "A") (custom_property "k" "v"))
            (gr_line (start 0 0) (end 1 0) (layer "F.SilkS") (custom_property "k" "v"))
            (gr_ellipse (center 0 0) (major_radius 1) (minor_radius 0.5) (layer "F.SilkS") (custom_property "k" "v"))
            (gr_text "hi" (at 0 0) (layer "F.SilkS") (custom_property "k" "v"))
            (table (layer "F.Fab") (custom_property "k" "v"))
            (zone (net "A") (layer "F.Cu") (fill yes) (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1))) (custom_property "k" "v"))
            (group "g" (uuid "g1") (custom_property "k" "v"))
            (generated (uuid "g2") (type tuning_pattern) (custom_property "k" "v"))
            (footprint "L:C" (layer "F.Cu") (at 0 0) (custom_property "k" "v")
                (property "Value" "10k" (at 0 0) (layer "F.Fab") (custom_property "k" "v"))
                (fp_line (start 0 0) (end 1 0) (layer "F.SilkS") (custom_property "k" "v"))
                (fp_text_box "tb" (start 0 0) (end 1 1) (layer "F.SilkS") (custom_property "k" "v"))
                (fp_ellipse (center 0 0) (major_radius 1) (minor_radius 0.5) (layer "F.SilkS") (custom_property "k" "v"))
                (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (custom_property "k" "v")))
        )X");
        CHECK(b.items_not_checked == 18);  // 16 properties and two ellipses on silk
        CHECK(b.unread_copper == 0);
        CHECK(has_note(b, "custom properties not checked yet (16 times"));
    }

    SECTION("non_component pads fail closed") {
        const Board b = k11("(footprint \"L:NC\" (layer \"F.Cu\") (at 0 0) (pad \"1\" non_component rect (at 0 0) (size 1 1) (drill 0.5) (layers \"F.Cu\")))");
        REQUIRE(b.pads.size() == 1);
        CHECK(b.pads[0].attr == PadAttr::SMD);
        CHECK_FALSE(b.pads[0].has_hole());
        CHECK(b.items_not_checked == 1);
        CHECK(has_note(b, "non-component pad read as an SMD pad"));
    }

    SECTION("custom pad unsupported primitives and courtyard/primitive line endings fail closed") {
        const Board b = k11(R"X(
            (footprint "L:K11P" (layer "F.Cu") (at 10 10)
                (fp_line (start -1 -1) (end 1 -1) (stroke (width 0.05)) (start_shape arrow (length 0.5) (width 0.5)) (layer "F.CrtYd"))
                (fp_arc (start 1 -1) (mid 2 0) (end 1 1) (stroke (width 0.05)) (end_shape circle (length 0.5) (width 0.5)) (layer "B.CrtYd"))
                (pad "1" smd custom (at 0 0) (size 1 1) (layers "F.Cu")
                    (options (clearance outline) (anchor rect))
                    (primitives
                        (gr_line (start 0 0) (end 2 0) (stroke (width 0.2)) (start_shape arrow (length 0.5) (width 0.5)))
                        (gr_arc (start 0 0) (mid 1 1) (end 2 0) (stroke (width 0.2)) (end_shape square (length 0.5) (width 0.5)))
                        (gr_ellipse (center 0 0) (major_radius 1) (minor_radius 0.5) (rotation_angle 0))
                        (gr_ellipse_arc (center 0 0) (major_radius 1) (minor_radius 0.5) (rotation_angle 0) (start_angle 0) (end_angle 90)))))
        )X");
        CHECK(b.incomplete_geometry);
        CHECK(b.items_not_checked == 6);
        CHECK(has_note(b, "courtyard graphic line endings not checked yet (2 times"));
        CHECK(has_note(b, "custom pad primitive line endings not checked yet (2 times"));
        CHECK(has_note(b, "custom pad primitive 'gr_ellipse' skipped"));
        CHECK(has_note(b, "custom pad primitive 'gr_ellipse_arc' skipped"));

        // (start_shape none) / (end_shape none) do not mark the board incomplete.
        const Board clean = k11(R"X(
            (footprint "L:K11N" (layer "F.Cu") (at 10 10)
                (fp_line (start -1 -1) (end 1 -1) (stroke (width 0.05)) (start_shape none) (end_shape none) (layer "F.CrtYd"))
                (pad "1" smd custom (at 0 0) (size 1 1) (layers "F.Cu")
                    (options (clearance outline) (anchor rect))
                    (primitives (gr_line (start 0 0) (end 2 0) (stroke (width 0.2)) (start_shape none) (end_shape none)))))
        )X");
        CHECK_FALSE(clean.incomplete_geometry);
        CHECK(clean.items_not_checked == 0);
    }

    SECTION("parallel reader (> 4 MB) matches small reader on KiCad 11 tokens") {
        const std::string pad_bulk = "(image (at 0 0) (layer \"F.SilkS\") (data \"" + std::string(std::size_t{5} << 20, 'A') + "\"))";
        const std::string k11_tail = "(net_chains (net_chain (name \"C1\") (members (net \"A\"))))"
                                     "(generated (uuid \"a1\") (type via_stack) (members))";
        const Board small = k11("(image (at 0 0))" + k11_tail);
        const Board large = k11(pad_bulk + k11_tail);
        CHECK(small.notes == large.notes);
        CHECK(large.items_not_checked == 2);
    }
}

TEST_CASE("KiCad 11 upgrade inventory preserves the saved copper and text", "[board][kicad11]") {
    const auto file = std::filesystem::path(HD_SOURCE_DIR) / "fuzz/corpus/kicad11_inventory.kicad_pcb";
    const auto text = hd::test::read_file(file);
    // Exercise the 43 lists from the RC1 upgrade together, then omit each
    // metadata field in turn. None may replace the saved tracks or fills.
    auto check = [](const std::string& pcb) {
        const auto b = read_board(pcb);
        CHECK(b.notes.empty());
        CHECK(b.items_not_checked == 0);
        REQUIRE(b.pads.size() == 1);
        CHECK(b.pads.front().at.x == 5e6);
        CHECK(b.pads.front().at.y == 5e6);
        REQUIRE(b.tracks.size() == 1);
        CHECK(groups_of(b, b.tracks.front().group) == "Tuning Pattern");
        REQUIRE(b.zones.size() == 1);
        CHECK(b.zones.front().hatch);
        CHECK(b.zones.front().fills.size() == 1);
        REQUIRE(b.texts.size() == 2);
        CHECK(b.texts.front().keep_upright == (pcb.find("(unlocked yes)") == std::string::npos));
        CHECK(b.texts.back().kind == Text::Dimension);
    };
    REQUIRE_THAT(text, ContainsSubstring("(transform (translate 5 6) (rotate 90) (scale 1 1))"));
    check(text);
    for (const std::string field : {
             "(copper_finish \"ENIG\")", "(dielectric_constraints no)", "(dielectric_model djordjevic_sarkar)",
             "(epsilon_r 4.5)", "(loss_tangent 0.02)", "(material \"FR4\")", "(spec_frequency 1)",
             "(pngantialias yes)", "(pngdpi 600)", "(hatch_border_algorithm min_thickness)", "(hatch_orientation 45)",
             "(arrow_direction outward)", "(keep_text_aligned yes)", "(unlocked yes)",
             "(corner_radius_percent 80)", "(initial_side \"right\")", "(is_time_domain no)", "(last_diff_pair_gap 0.18)",
             "(last_netname \"SIG\")", "(last_status \"tuned\")", "(last_track_width 0.2)", "(last_tuning_length 5)",
             "(max_amplitude 1)", "(min_amplitude 0.2)", "(min_spacing 0.6)", "(origin (xy 5 5))",
             "(override_custom_rules no)", "(rounded yes)", "(single_sided no)",
             "(target_delay 30)", "(target_delay_max 31)", "(target_delay_min 29)",
             "(target_length 5)", "(target_length_max 5.1)", "(target_length_min 4.9)",
             "(target_skew 0)", "(target_skew_max 0.1)", "(target_skew_min -0.1)", "(tuning_mode \"single\")"}) {
        CAPTURE(field);
        auto without = text;
        const auto pos = without.find(field);
        REQUIRE(pos != std::string::npos);
        check(without.erase(pos, field.size()));
    }
}

TEST_CASE("KiCad 11 corpus keeps each unchecked item when checks are selected", "[board][kicad11]") {
    const auto board = std::filesystem::path(HD_SOURCE_DIR) / "fuzz/corpus/kicad11.kicad_pcb";
    for (const Reads what : {reads::kAll, reads::kTracks, reads::kVias, reads::kPads, reads::kText, reads::kZones}) {
        CAPTURE(what);
        const auto b = load_board(board, nullptr, 8, what);
        CHECK(b.version == "20261031");
        CHECK(b.items_not_checked == 11);
        CHECK(has_note(b, "gr_ellipse_arc on F.SilkS"));
        CHECK(has_note(b, "fp_ellipse on F.SilkS"));
        CHECK(b.unread_copper == 2);
        CHECK_FALSE(has_note(b, "unknown item kind"));
        for (const char* note : {"custom properties not checked yet (2 times", "ellipses on copper", "graphic line endings",
                                 "copper thieving zones", "non-component pad", "guard zones", "microvia stacks", "net chains"})
            CHECK(has_note(b, note));
        CHECK(b.tracks.size() == ((what & reads::kTracks) ? 2 : 0));
        CHECK(b.vias.size() == ((what & reads::kVias) ? 1 : 0));
        CHECK(b.pads.size() == ((what & reads::kPads) ? 2 : 0));
    }
}

TEST_CASE("KiCad 11 fields on otherwise skipped items are not hidden by fast paths", "[board][kicad11]") {
    const auto text = Pcb(false).raw(R"PCB(
        (image (data "custom_property") (custom_property "a" "1"))
        (point (custom_property "b" "2"))
        (constraint (type horizontal) (custom_property "c" "3"))
        (grid_item xy (custom_property "d" "4"))
        (drill_map (layer "F.Fab") (custom_property "e" "5"))
        (stackup_table (layer "F.Fab") (cells (table_cell "x" (custom_property "f" "6"))))
        (footprint "L:F" (layer F.Cu) (at 0 0)
            (property "Value" "R" (layer "F.Fab") (hide yes) (custom_property "g" "7"))
            (fp_line (start 0 0) (end 1 0) (layer "F.SilkS") (custom_property "h" "8"))
            (constraint (custom_property "i" "9"))
            (zone (layer F.Cu) (fill yes (mode thieving)))
            (pad "1" smd custom (at 0 0) (size 1 1) (layers F.Cu)
                (padstack (mode custom) (layer F.Cu (primitives (gr_ellipse (center 1 1)))))))
        (footprint "L:scaled" (layer F.Cu) (transform (scale 1 0.5))))PCB").str();
    for (const Reads what : {reads::kAll, reads::kVias, reads::kText}) {
        CAPTURE(what);
        const auto b = read_board(text, nullptr, 1, what);
        CHECK(b.items_not_checked == 12);
        CHECK(has_note(b, "custom properties not checked yet (9 times"));
        CHECK(has_note(b, "copper thieving zones"));
        CHECK(has_note(b, "custom pad primitive 'gr_ellipse' skipped"));
        CHECK(b.scaled_footprints == 1);
        CHECK(b.incomplete_geometry);
    }
}

TEST_CASE("KiCad 11 custom properties inside pad primitives and via templates are counted", "[board][kicad11]") {
    const auto pcb = Pcb(false).raw(R"PCB(
        (footprint F (layer F.Cu) (at 0 0)
            (pad "1" smd custom (at 0 0) (size 1 1) (layers F.Cu)
                (primitives (gr_line (start 0 0) (end 1 1) (width 0.1) (custom_property k v)))))
        (generated (uuid "a") (type via_stack)
            (templates (template (name "v") (via micro (at 0 0) (size 0.3) (drill 0.1)
                (layers F.Cu In1.Cu) (custom_property key value)))) (members "b")))PCB").str();
    for (const Reads what : {reads::kAll, reads::kVias, reads::kText}) {
        const auto b = read_board(with_version(pcb, "20261031"), nullptr, 1, what);
        CHECK(b.vias.empty());
        CHECK(b.items_not_checked == 3);
        CHECK(has_note(b, "microvia stacks"));
        CHECK(has_note(b, "custom properties not checked yet (2 times"));
    }
}

TEST_CASE("KiCad 11 simulation, image, setup and placement metadata add no unchecked items", "[board][kicad11]") {
    const auto text = Pcb(false).raw(R"PCB(
        (setup (stackup (layer "dielectric 1" (type "core") (thickness 1.5)
                (dielectric_model djordjevic_sarkar) (spec_frequency 1)))
            (drill_symbol_profile (name "A") (default_marks (mark circle)) (freeze_assignments yes)))
        (image (layer F.Cu) (rotate 45) (opacity 0.5) (data "custom_property"))
        (grid_item polar (affects (placement yes) (routing no) (cursor yes)))
        (footprint "L:F" (layer F.Cu) (transform (translate 1 2) (rotate 90) (scale 1 1))
            (property "Value" "(custom_property a b)" (layer F.Fab) (hide yes))
            (model "m.step" (scale (xyz 3 4 5)))
            (pad "1" smd rect (at 0 0) (size 1 1) (layers F.Cu) (sim_electrical_type source))
            (pad "2" smd rect (at 0 2) (size 1 1) (layers F.Cu) (sim_electrical_type sink))))PCB").str();
    for (const Reads what : {reads::kAll, reads::kVias, reads::kText}) {
        const auto b = read_board(with_version(text, "20261031"), nullptr, 1, what);
        CHECK(b.items_not_checked == 0);
        CHECK(b.notes.empty());
    }
}

TEST_CASE("KiCad 11 bold stroke thickness uses the base width from 20260826", "[board][kicad11]") {
    const auto pcb = Pcb(false).raw(R"(
        (gr_text "a" (at 1 1) (layer F.SilkS) (effects (font (size 1 1) (bold yes) (thickness 0.1))))
        (gr_text "b" (at 2 1) (layer F.SilkS) (effects (font (size 1 1) (bold yes) (thickness 0.2))))
        (gr_text "c" (at 3 1) (layer F.SilkS) (effects (font (size 1 1) (bold yes))))
        (gr_text "d" (at 4 1) (layer F.SilkS) (effects (font (face "Arial") (size 1 1) (bold yes) (thickness 0.1)))))").str();
    for (const auto version : {"20260825", "20260826", "20261031"}) {
        const auto b = read_board(with_version(pcb, version));
        REQUIRE(b.texts.size() == 4);
        const bool base_width = b.version >= "20260826";
        CHECK(b.texts[0].thickness == (base_width ? 160000 : 100000));
        CHECK(b.texts[1].thickness == (base_width ? 250000 : 200000));
        CHECK(b.texts[2].thickness == 200000);
        CHECK(b.texts[3].thickness == 100000);
    }
}

TEST_CASE("KiCad 11 disabled copper graphics are counted even when filtered", "[board][kicad11]") {
    const auto pcb = Pcb(false).raw("(gr_ellipse (layer In7.Cu)) (footprint F (layer F.Cu) (fp_ellipse_arc (layer In7.Cu)))").str();
    for (const Reads what : {reads::kAll, reads::kText, reads::kVias}) {
        const auto b = read_board(pcb, nullptr, 1, what);
        CHECK(b.items_not_checked == 2);
        CHECK(has_note(b, "gr_ellipse on a disabled copper layer"));
        CHECK(has_note(b, "fp_ellipse_arc on a disabled copper layer"));
    }
}

TEST_CASE("KiCad 11 generated tables check the layers of the table and its cells", "[board][kicad11]") {
    for (const std::string kind : {"drill_chart", "stackup_table"}) {
        for (const Reads what : {reads::kAll, reads::kVias}) {
            const auto table = [&](const std::string& layer, const std::string& cell) {
                const auto text = Pcb(false).raw("(" + kind + " (layer " + layer + ") (cells "
                    "(table_cell first (layer F.SilkS)) (table_cell second (layer " + cell + "))))").str();
                return read_board(text, nullptr, 1, what);
            };
            CAPTURE(kind, what);
            const Board silk = table("F.SilkS", "F.SilkS");
            CHECK(silk.items_not_checked == 1);
            CHECK(has_note(silk, "silkscreen clearance not fully checked"));
            const Board mask = table("B.Mask", "F.Fab");
            CHECK(mask.items_not_checked == 1);
            CHECK(has_note(mask, "solder mask bridges not fully checked"));
            for (const std::string layer : {"In1.Cu", "Edge.Cuts", "F.Cu"}) {
                for (bool cell : {false, true}) {
                    CAPTURE(layer, cell);
                    const Board b = cell ? table("F.SilkS", layer) : table(layer, "F.SilkS");
                    CHECK(b.items_not_checked == 1);
                    CHECK(b.unread_copper == (layer == "F.Cu" ? 1 : 0));
                    CHECK(has_note(b, layer == "F.Cu" ? "on copper layers" : "on " + layer));
                }
            }
        }
    }
}

TEST_CASE("KiCad 11 custom properties need no version header or minimum file size", "[board][kicad11]") {
    const std::string tail = R"PCB(
        (segment (start 0 0) (end 1 0) (width 0.2) (layer F.Cu) (custom_property a b))
        (footprint F (layer F.Cu) (at 0 0)
            (fp_line (start 0 0) (end 1 0) (layer F.SilkS) (custom_property c d)))))PCB";
    for (const Reads what : {reads::kAll, reads::kText, reads::kVias}) {
        CAPTURE(what);
        const auto small = read_board("(kicad_pcb " + tail, nullptr, 1, what);
        const auto large = read_board("(kicad_pcb " + std::string(std::size_t{4} << 20, ' ') + tail, nullptr, 4, what);
        CHECK(small.items_not_checked == 2);
        CHECK(has_note(small, "custom properties not checked yet (2 times"));
        CHECK(large.items_not_checked == 2);
        CHECK(large.notes == small.notes);
    }
}

TEST_CASE("filtered reads stay monotonic with full reads on skipped items containing KiCad 11 tokens",
          "[board][kicad11]") {
    const std::string generator_case =
        "(kicad_pcb (generator \"pcbnew\"bad (pad \"4\" smd custom (primitives (gr_poly (pts (xy 0 0)))))))";
    const std::string model_case =
        "(kicad_pcb (footprint \"U1\" (layer \"F.Cu\") (at 0 0) (model \"m\"bad (scale (xyz 1 1 1)))))";
    const std::string fill_case =
        "(kicad_pcb (zone (net 1) (layer \"F.Cu\") (filled_polygon \"bad\"x (scale 2))))";
    const std::string sheetfile_case =
        "(kicad_pcb (footprint \"U1\" (layer \"F.Cu\") (at 0 0) (sheetfile \"bad\"x (scale 2))))";
    const std::string fp_silk_case =
        "(kicad_pcb (footprint \"U1\" (layer \"F.Cu\") (at 0 0) "
        "(fp_line (start 0 0) (end 1 0) (layer \"F.SilkS\") \"bad\"x (start_shape arrow))))";
    const std::string hidden_prop_case =
        "(kicad_pcb (footprint \"U1\" (layer \"F.Cu\") (at 0 0) "
        "(property \"Reference\" \"R1\" (layer \"F.Fab\") (hide yes) (foo \"bad\"x) (scale 2))))";
    const std::string sheetfile_bad_escape =
        "(kicad_pcb (footprint \"U1\" (layer \"F.Cu\") (at 0 0) (sheetfile \"bad\\z\" (scale 2))))";
    const std::string fp_silk_bad_escape =
        "(kicad_pcb (footprint \"U1\" (layer \"F.Cu\") (at 0 0) "
        "(fp_line (start 0 0) (end 1 0) (layer \"F.SilkS\") \"bad\\z\" (start_shape arrow))))";
    for (const std::string& text : {generator_case, model_case, fill_case, sheetfile_case, fp_silk_case,
                                    hidden_prop_case, sheetfile_bad_escape, fp_silk_bad_escape}) {
        CAPTURE(text);
        const Board full = read_board(text);
        for (const Reads what : {reads::kTracks, reads::kVias, reads::kPads, reads::kText, reads::kOutline}) {
            CAPTURE(what);
            const Board part = read_board(text, nullptr, 1, what);
            CHECK(part.items_not_checked == full.items_not_checked);
            if (text != fill_case) CHECK(part.notes == full.notes);
        }
    }
}

TEST_CASE("fast-skipped KiCad 8/9 hidden footprint properties keep fields and line numbers", "[board][sexpr]") {
    const std::string pcb =
        "(kicad_pcb\n"
        "\t(version 20241229)\n"
        "\t(layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal))\n"
        "\t(net 1 \"GND\")\n"
        "\t(footprint \"R_0402\"\n"
        "\t\t(layer \"F.Cu\")\n"
        "\t\t(at 10 20)\n"
        "\t\t(property \"Reference\" \"R1\"\n"
        "\t\t\t(at 0 -1 0)\n"
        "\t\t\t(unlocked yes)\n"
        "\t\t\t(layer \"F.SilkS\")\n"
        "\t\t\t(hide yes)\n"
        "\t\t\t(uuid \"00000000-0000-0000-0000-000000000001\")\n"
        "\t\t\t(effects\n"
        "\t\t\t\t(font\n"
        "\t\t\t\t\t(size 1 1)\n"
        "\t\t\t\t\t(thickness 0.15)\n"
        "\t\t\t\t)\n"
        "\t\t\t\t(justify mirror)\n"
        "\t\t\t)\n"
        "\t\t)\n"
        "\t\t(property \"Value\" \"10k\"\n"
        "\t\t\t(at 0 1 0)\n"
        "\t\t\t(layer \"B.Fab\")\n"
        "\t\t\t(hide yes)\n"
        "\t\t\t(uuid \"00000000-0000-0000-0000-000000000002\")\n"
        "\t\t\t(effects\n"
        "\t\t\t\t(font\n"
        "\t\t\t\t\t(size 1 1)\n"
        "\t\t\t\t\t(thickness 0.15)\n"
        "\t\t\t\t)\n"
        "\t\t\t)\n"
        "\t\t)\n"
        "\t\t(property \"EscapedTag\" \"x\" (layer \"F.Fab\") (hide yes) (tag \"hello\\\\world0123456789\") (effects (font (size 1 1))))\n"
        "\t\t(property \"LongTag\" \"y\" (layer \"F.Fab\") (hide yes) (tag \"01234567890123456789\") (effects (font (size 1 1))))\n"
        "\t\t(property \"NoThick\" \"z\"\n"
        "\t\t\t(at 0 3 0)\n"
        "\t\t\t(layer \"F.Fab\")\n"
        "\t\t\t(hide yes)\n"
        "\t\t\t(uuid \"00000000-0000-0000-0000-000000000003\")\n"
        "\t\t\t(effects\n"
        "\t\t\t\t(font\n"
        "\t\t\t\t\t(size 1 1)\n"
        "\t\t\t\t)\n"
        "\t\t\t)\n"
        "\t\t)\n"
        "\t\t(property \"LongKey_0123456789_abcdef\" \"LongVal_0123456789_abcdef\"\n"
        "\t\t\t(at 0.1234567890123456 2.1234567890123456 0)\n"
        "\t\t\t(layer \"B.SilkS\")\n"
        "\t\t\t(hide yes)\n"
        "\t\t\t(uuid \"00000000-0000-0000-0000-000000000004\")\n"
        "\t\t\t(effects\n"
        "\t\t\t\t(font\n"
        "\t\t\t\t\t(size 1 1)\n"
        "\t\t\t\t\t(thickness 0.15)\n"
        "\t\t\t\t)\n"
        "\t\t\t)\n"
        "\t\t)\n"
        "\t)\n"
        "\t(zone (net 1) (net_name \"GND\") (layer \"F.Cu\") (polygon (pts (xy 150 250) (xy 160 250) (xy 160 260)))\n"
        "\t\t(filled_polygon (layer \"F.Cu\") (pts (xy 153.558434 253.120535) (xy 154.558434 253.120535) (xy 154.558434 254.120535))))\n"
        "\t(segment (start 0 0) (end 1 0) (width 0.2) (layer \"F.Cu\") (net 0))\n"
        ")\n";
    for (const Reads what : {reads::kAll, reads::kTracks | reads::kPads, reads::kAll | reads::kMaskRuleGraphics}) {
        CAPTURE(what);
        const Board b = read_board(pcb, nullptr, 1, what);
        REQUIRE(b.footprints.size() == 1);
        CHECK(b.footprints[0].reference == "R1");
        CHECK(b.footprints[0].field("Value") == "10k");
        CHECK(b.footprints[0].field("LongKey_0123456789_abcdef") == "LongVal_0123456789_abcdef");
        CHECK(b.footprints[0].field("EscapedTag") == "x");
        CHECK(b.footprints[0].field("LongTag") == "y");
        CHECK(b.footprints[0].field("NoThick") == "z");
        REQUIRE(b.tracks.size() == 1);
        CHECK(b.tracks[0].line == 62);
    }
}

TEST_CASE("non-canonical whitespace and escapes in hidden properties are never dropped", "[board][sexpr]") {
    const std::string pcb =
        "(kicad_pcb\n"
        "\t(version 20241229)\n"
        "\t(layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal))\n"
        "\t(net 1 \"GND\")\n"
        "\t(footprint \"R_0402\"\n"
        "\t\t(layer \"F.Cu\")\n"
        "\t\t(at 10 20)\n"
        "\t\t( property \"Reference\" \"R1\"\n"
        "\t\t\t(at 0 -1 0)\n"
        "\t\t\t(layer \"F.SilkS\")\n"
        "\t\t\t(hide yes)\n"
        "\t\t\t(uuid \"00000000-0000-0000-0000-000000000011\")\n"
        "\t\t\t(effects\n"
        "\t\t\t\t(font\n"
        "\t\t\t\t\t(size 1 1)\n"
        "\t\t\t\t\t(thickness 0.15)\n"
        "\t\t\t\t)\n"
        "\t\t\t)\n"
        "\t\t)\n"
        "\t\t( property \"Value\" \"10k\"\n"
        "\t\t\t(at 0 1 0)\n"
        "\t\t\t(layer \"F.Fab\")\n"
        "\t\t\t(hide yes)\n"
        "\t\t\t(uuid \"00000000-0000-0000-0000-000000000012\")\n"
        "\t\t\t(effects\n"
        "\t\t\t\t(font\n"
        "\t\t\t\t\t(size 1 1)\n"
        "\t\t\t\t\t(thickness 0.15)\n"
        "\t\t\t\t)\n"
        "\t\t\t)\n"
        "\t\t)\n"
        "\t\t(  property\t\"TabProp\"\n\"tab_val\"\n"
        "\t\t\t(at 0 2 0)\n"
        "\t\t\t(layer \"F.Fab\")\n"
        "\t\t\t(hide yes)\n"
        "\t\t\t(uuid \"00000000-0000-0000-0000-000000000013\")\n"
        "\t\t\t(effects\n"
        "\t\t\t\t(font\n"
        "\t\t\t\t\t(size 1 1)\n"
        "\t\t\t\t\t(thickness 0.15)\n"
        "\t\t\t\t)\n"
        "\t\t\t)\n"
        "\t\t)\n"
        "\t\t(property \"SpacedHide\" \"sh_val\"\n"
        "\t\t\t(at 0 3 0)\n"
        "\t\t\t(layer \"F.Fab\")\n"
        "\t\t\t( hide yes)\n"
        "\t\t\t(uuid \"00000000-0000-0000-0000-000000000014\")\n"
        "\t\t\t(effects\n"
        "\t\t\t\t(font\n"
        "\t\t\t\t\t(size 1 1)\n"
        "\t\t\t\t\t(thickness 0.15)\n"
        "\t\t\t\t)\n"
        "\t\t\t)\n"
        "\t\t)\n"
        "\t\t(property \"Escaped\" \"10\\\"k\"\n"
        "\t\t\t(at 0 4 0)\n"
        "\t\t\t(layer \"F.Fab\")\n"
        "\t\t\t(hide yes)\n"
        "\t\t\t(uuid \"00000000-0000-0000-0000-000000000015\")\n"
        "\t\t\t(effects\n"
        "\t\t\t\t(font\n"
        "\t\t\t\t\t(size 1 1)\n"
        "\t\t\t\t\t(thickness 0.15)\n"
        "\t\t\t\t)\n"
        "\t\t\t)\n"
        "\t\t)\n"
        "\t\t( fp_line\n"
        "\t\t\t(start 0 0)\n"
        "\t\t\t(end 1 0)\n"
        "\t\t\t(stroke\n"
        "\t\t\t\t(width 0.1)\n"
        "\t\t\t\t(type solid)\n"
        "\t\t\t)\n"
        "\t\t\t(layer \"F.Fab\")\n"
        "\t\t\t(uuid \"00000000-0000-0000-0000-000000000016\")\n"
        "\t\t)\n"
        "\t)\n"
        ")\n";
    const std::string dru_text =
        "(version 1)\n"
        "(rule no_10k\n"
        "  (constraint disallow footprint)\n"
        "  (condition \"A.getField('Value') == '10k'\"))\n";
    for (const Reads what : {reads::kAll, reads::kTracks | reads::kPads, reads::kAll | reads::kMaskRuleGraphics}) {
        CAPTURE(what);
        Board b = read_board(pcb, nullptr, 1, what);
        REQUIRE(b.footprints.size() == 1);
        CHECK(b.footprints[0].reference == "R1");
        CHECK(b.footprints[0].field("Value") == "10k");
        CHECK(b.footprints[0].field("TabProp") == "tab_val");
        CHECK(b.footprints[0].field("SpacedHide") == "sh_val");
        CHECK(b.footprints[0].field("Escaped") == "10\"k");
        if (what == reads::kAll) {
            Rules rules;
            rules.custom = std::make_shared<RuleFile>(parse_rule_file(dru_text, {{"F.Cu"}, {"B.Cu"}}));
            REQUIRE(rules.custom->errors.empty());
            const DrcResult rep = run_drc(b, rules);
            int disallowed = 0;
            for (const auto& v : rep.violations)
                if (v.type == vt::kNotAllowed) ++disallowed;
            CHECK(disallowed == 1);
        }
    }
}
