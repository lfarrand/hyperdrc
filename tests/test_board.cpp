// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>

#include "fixtures.hpp"
#include "hd/board.hpp"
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
    p.raw("(footprint \"R\" (layer \"F.Cu\") (fp_line (start 0 0) (end 1 0) (layer \"Edge.Cuts\")) (fp_text reference \"R1\" (layer \"F.SilkS\")) (pad 1 smd rect))");
    p.raw("(module old (fp_line (start 0 0) (end 1 0) (layer \"F.SilkS\")) (fp_circle (center 0 0) (end 1 0)))");
    p.raw("(zone (net 1) (layer \"F.Cu\"))");
    p.raw("(gr_arc (start 0 0) (end 1 0) (angle 90) (layer \"Edge.Cuts\"))");
    p.raw("(gr_line (start 0 0) (end 1 0) (layer \"F.SilkS\"))");
    p.raw("(gr_text \"x\" (layer \"Edge.Cuts\"))");
    p.raw("stray-atom");
    Board b = read_board(p.str());
    CHECK(b.tracks.empty());
    REQUIRE(b.vias.size() == 2);
    CHECK(b.vias[0].layer_from == 0);
    CHECK(b.vias[0].layer_to == 1);
    CHECK(b.footprints == 2);
    CHECK(b.zones == 1);
    CHECK(b.edges.empty());
    CHECK(has_note(b, "track on a layer that is not copper (F.SilkS) skipped (2 times, first at line"));
    CHECK(has_note(b, "arc track on a layer that is not copper (F.Mask)"));
    CHECK(has_note(b, "via with a layer that is not copper skipped"));
    CHECK(has_note(b, "via without two layers treated as through-hole"));
    CHECK(has_note(b, "padstack"));
    CHECK(has_note(b, "2 footprints not checked yet"));
    CHECK(has_note(b, "1 zones not checked yet"));
    CHECK(has_note(b, "pre-KiCad-6 format"));
}

TEST_CASE("reads every kind of board outline", "[board]") {
    Pcb p;
    p.edge_rect(0, 0, 10, 5);
    p.raw("(gr_line (start 0 0) (end 0 -3) (layer \"Edge.Cuts\") (tstamp \"old-style\"))");
    p.raw("(gr_arc (start 1 0) (mid 0 1) (end -1 0) (layer \"Edge.Cuts\"))");
    p.raw("(gr_arc (start 1 0) (mid 2 0) (end 3 0) (layer \"Edge.Cuts\"))");  // collinear: a line
    p.raw("(gr_circle (center 20 20) (end 21 20) (layer \"Edge.Cuts\"))");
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
    CHECK(poly == 4 + 2 + 2);  // 3 lines + arc + closing; arc + closing; two lines
    CHECK(curved == 1 + 1 + 1 + 1);
    auto it = std::find_if(b.edges.begin(), b.edges.end(), [](const EdgeSeg& e) { return e.kind == "gr_line"; });
    CHECK(it->uuid == "old-style");
    // edge items get distinct ids, the pieces of one item share theirs
    CHECK(b.edges.front().item == 0);
    CHECK(b.edges[3].item == 0);
    CHECK(it->item == 1);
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
    CHECK((b.vias[0].drill_start == 0 && b.vias[0].drill_end == 1));
    CHECK(b.vias[1].type == ViaType::Blind);
    CHECK((b.vias[1].layer_from == 0 && b.vias[1].layer_to == 2));
    CHECK(b.vias[2].type == ViaType::Buried);
    CHECK((b.vias[2].layer_from == 1 && b.vias[2].layer_to == 2));
    CHECK(b.vias[3].type == ViaType::Micro);
    CHECK(b.vias[3].micro);
    CHECK(b.vias[0].unused == UnusedLayers::KeepAll);
    CHECK(b.vias[4].unused == UnusedLayers::RemoveExceptStartEnd);
    CHECK(b.vias[4].zone_layers == 4u);  // In2.Cu only; non-copper names and lists are ignored
    CHECK(b.vias[5].unused == UnusedLayers::RemoveAll);
    CHECK(b.vias[6].unused == UnusedLayers::StartEndOnly);
}
