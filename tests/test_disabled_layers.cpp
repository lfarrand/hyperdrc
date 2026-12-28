// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Items on copper layers that the board does not use (item_on_disabled_layer, plan item 55), and
// what such items do in the other checks. The expected values are KiCad 10.0.9's; the fixture
// tests/kicad/disabled_layer.kicad_pcb holds the same cases for a comparison with KiCad itself.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/connectivity.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/report.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Matchers::ContainsSubstring;

namespace {

Rules rules0() {
    Rules r;
    hd::test::ignore_dangling(r);
    r.clearance = 200000;
    r.hole_to_hole = 0;
    r.hole_clearance = 0;
    r.edge_clearance = 0;
    return r;
}

DrcResult check(const Board& b, const Rules& r, int threads = 1) {
    DrcOptions o;
    o.threads = threads;
    o.propagate_nets = false;
    return run_drc(b, r, o);
}

// With custom rules, read the way the command line reads them.
DrcResult check(const Board& b, Rules r, const std::string& dru) {
    std::vector<std::vector<std::string>> names;
    for (const auto& l : b.copper_layers) names.push_back({l});
    r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)\n" + dru, names, b.disabled_layers));
    REQUIRE(r.custom->errors.empty());
    return check(b, r);
}

std::size_t count(const DrcResult& r, const std::string& type) {
    return static_cast<std::size_t>(std::count_if(r.violations.begin(), r.violations.end(), [&](const Violation& v) { return v.type == type; }));
}

// "kind label layer" of each disabled item, in file order.
std::vector<std::string> items(const Board& b) {
    std::vector<std::string> out;
    for (const auto& d : b.disabled_items) out.push_back(d.kind + " | " + d.label + " | " + std::string(b.layer_name(d.layer)));
    return out;
}

std::uint64_t mask(const Board& b, const std::vector<std::string>& layers) {
    std::uint64_t m = 0;
    for (const auto& l : layers) {
        REQUIRE(b.layer_index(l) >= 0);
        m |= std::uint64_t{1} << b.layer_index(l);
    }
    return m;
}

std::string zone(const std::string& layers, const std::string& fills, const std::string& keepout = "", const std::string& name = "") {
    const std::string square = "(pts (xy 0 0) (xy 10 0) (xy 10 10) (xy 0 10))";
    std::string s = "(zone (net " + std::string(keepout.empty() ? "1" : "0") + ") (layers " + layers + ") (uuid \"z\") (name \"" + name + "\") " +
                    keepout + " (polygon " + square + ")";
    if (!fills.empty()) s += " (filled_polygon (layer \"" + fills + "\") " + square + ")";
    return s + ")";
}

const std::string kBar = "(keepout (tracks not_allowed) (vias not_allowed) (pads allowed) (copperpour allowed) (footprints allowed))";

}  // namespace

TEST_CASE("disabled layers have an index and a name after the enabled ones", "[board][disabled]") {
    Board b = read_board(Pcb(true, 2).str());
    REQUIRE(b.copper_layers.size() == 4);
    REQUIRE(b.disabled_layers.size() == 28);
    CHECK(b.disabled_layers.front() == "In3.Cu");
    CHECK(b.disabled_layers.back() == "In30.Cu");
    CHECK(b.layer_index("In2.Cu") == 2);
    CHECK(b.layer_index("In3.Cu") == 4);
    CHECK(b.copper_index("In3.Cu") == -1);
    CHECK(b.layer_index("In31.Cu") == -1);
    CHECK(b.layer_name(3) == "B.Cu");
    CHECK(b.layer_name(4) == "In3.Cu");
    CHECK(b.layer_name(32).empty());
    CHECK(b.layer_name(-1).empty());
    CHECK_FALSE(b.disabled(3));
    CHECK(b.disabled(4));
    CHECK(b.enabled_mask() == 0xF);
    // A board that uses every layer has none.
    Board full = read_board(Pcb(true, 30).str());
    CHECK(full.disabled_layers.empty());
}

TEST_CASE("tracks, arcs and vias on a disabled layer", "[drc][disabled]") {
    Pcb p(true, 2);
    p.segment(0, 0, 5, 0, 0.2, "In5.Cu", "GND").arc(0, 5, 1, 6, 2, 5, 0.2, "In6.Cu", "GND").segment(0, 9, 5, 9, 0.2, "In2.Cu", "GND");
    p.raw("(segment (start 0 12) (end 5 12) (width 0.2) (layers \"In5.Cu\") (net 1))");
    p.via(10, 0, 0.6, 0.3, "GND", "F.Cu", "In5.Cu", "blind")
        .via(15, 0, 0.6, 0.3, "GND", "B.Cu", "In6.Cu", "blind")
        .via(20, 0, 0.6, 0.3, "GND", "In8.Cu", "In7.Cu", "buried")  // the first in stack order is named
        .via(25, 0, 0.6, 0.3, "GND", "F.Cu", "In5.Cu", "micro")
        .via(30, 0, 0.6, 0.3, "GND", "F.Cu", "In5.Cu")               // a through via goes from F.Cu to B.Cu
        .via(35, 0, 0.6, 0.3, "GND", "F.Cu", "In2.Cu", "blind");
    Board b = read_board(p.str());
    DrcResult r = check(b, rules0());
    std::vector<std::string> got;
    for (const auto& v : r.violations) {
        CHECK(v.type == vt::kDisabledLayer);
        CHECK(v.severity == "error");
        REQUIRE(v.items.size() == 1);
        got.push_back(std::string(kind_name(v.items[0].kind)) + std::to_string(v.items[0].index) + " " + std::string(b.layer_name(v.layer)));
    }
    std::sort(got.begin(), got.end());
    CHECK(got == std::vector<std::string>{"track0 In5.Cu", "track1 In6.Cu", "track3 In5.Cu", "via0 In5.Cu", "via1 In6.Cu", "via2 In7.Cu",
                                          "via3 In5.Cu"});
}

TEST_CASE("every other kind of board item on a disabled layer", "[board][disabled]") {
    const std::string at = " (layer \"In5.Cu\") (uuid \"u\"))";
    Pcb p(true, 2);
    p.raw("(gr_line (start 1 2) (end 3 4)" + at).raw("(gr_arc (start 1 2) (mid 2 3) (end 3 2)" + at).raw("(gr_circle (center 1 2) (end 3 4)" + at);
    p.raw("(gr_rect (start 1 2) (end 3 4)" + at).raw("(gr_poly (pts (xy 1 2) (xy 3 4) (xy 5 2))" + at);
    p.raw("(gr_curve (pts (xy 1 2) (xy 3 4) (xy 5 2) (xy 6 2))" + at);
    p.raw("(gr_text \"T\" (at 1 2)" + at).raw("(gr_text_box \"T\" (start 1 2) (end 3 4)" + at);
    p.raw("(gr_text \"T\" (at 1 2) (layer \"In5.Cu\" knockout) (uuid \"u\") (effects (hide yes)))");  // hidden counts too
    p.raw("(target plus (at 1 2) (size 3)" + at).raw("(barcode (at 1 2) (hide yes)" + at);
    p.raw("(gr_line (start 1 2) (end 3 4) (layers \"In5.Cu\" \"F.Mask\") (uuid \"u\"))");
    Board b = read_board(p.str());
    REQUIRE(b.disabled_items.size() == 12);
    for (const auto& d : b.disabled_items) {
        CHECK(b.layer_name(d.layer) == "In5.Cu");
        CHECK(d.uuid == "u");
        CHECK((d.kind == "gr_arc" ? (d.at.x == 2e6 && d.at.y == 2e6) : (d.at.x == 1e6 && d.at.y == 2e6)));
        CHECK(d.line > 0);
        CHECK(d.label == d.kind);
    }
    CHECK(b.disabled_items[8].kind == "gr_text");
    CHECK(b.disabled_items[10].kind == "barcode");
    CHECK(b.unread_copper == 0);  // it is no copper of this board
    CHECK(count(check(b, rules0()), vt::kDisabledLayer) == 12);
}

TEST_CASE("disabled knockout text meets the outline at its surround and leaves the glyph empty", "[board][disabled]") {
    auto board = [](const std::string& layer, int angle) {
        Pcb p(true, 2);
        p.edge_rect(0, 0, 20, 20);
        p.raw("(gr_text I (at 10 10 " + std::to_string(angle) + ") (layer " + layer + " knockout)"
              " (effects (font (size 2.1 2.1) (thickness 0.2)) (hide yes)))");
        p.raw("(gr_circle (center 10 10) (end 10 10.04) (layer Edge.Cuts) (uuid hole))");
        p.raw("(gr_circle (center 10.2 10) (end 10.2 10.04) (layer Edge.Cuts) (uuid surround))");
        return read_board(p.str());
    };
    auto r = rules0();
    r.edge_clearance = 20000;
    auto b = board("In5.Cu", 0);
    REQUIRE(b.unread_copper == 0);
    CHECK(b.copper_texts == 0);
    auto result = check(b, r);
    CHECK(count(result, vt::kDisabledLayer) == 1);
    REQUIRE(count(result, vt::kEdgeClearance) == 1);
    for (const auto& v : result.violations)
        if (v.type == vt::kEdgeClearance)
            CHECK(b.edges.at(static_cast<std::size_t>(v.items.at(v.outline).index)).uuid == "surround");
    CHECK(count(check(board("In5.Cu", 90), r), vt::kEdgeClearance) == 0);
    CHECK(board("In5.Cu", 45).unread_copper == 1);
    CHECK(board("F.Cu", 0).unread_copper == 1);
    REQUIRE_FALSE(b.texts.at(0).strokes.empty());
    auto thin = b;
    thin.texts.at(0).thickness = 0;
    CHECK_FALSE(check(thin, r).outline_not_checked.empty());
    b.texts.at(0).strokes.front().a.x = 3e9;
    CHECK_FALSE(check(b, r).outline_not_checked.empty());
}

TEST_CASE("a dimension is on the layer and has the uuid that its file gives last", "[board][disabled]") {
    auto dimension = [](const std::string& own, const std::string& text, const std::string& after = "") {
        return "(dimension (type aligned) (layer \"" + own + "\") (uuid \"d\") (pts (xy 1 2) (xy 3 4))" + text + after + ")";
    };
    auto read = [&](const std::string& d) { return read_board(Pcb(true, 2).raw(d).str()); };
    Board plain = read(dimension("In5.Cu", ""));
    REQUIRE(plain.disabled_items.size() == 1);
    CHECK(plain.disabled_items[0].uuid == "d");
    CHECK(plain.disabled_items[0].at.y == 2e6);
    Board text = read(dimension("F.Fab", " (gr_text \"5\" (at 2 3) (layer \"In6.Cu\") (uuid \"t\"))"));
    REQUIRE(text.disabled_items.size() == 1);
    CHECK(text.disabled_items[0].uuid == "t");
    CHECK(text.layer_name(text.disabled_items[0].layer) == "In6.Cu");
    CHECK(read(dimension("In5.Cu", " (gr_text \"5\" (at 2 3) (layer \"F.Fab\") (uuid \"t\"))")).disabled_items.empty());
    // A text with neither changes nothing; tokens after the text count again.
    CHECK(read(dimension("In5.Cu", " (gr_text \"5\" (at 2 3))")).disabled_items.at(0).uuid == "d");
    Board late = read(dimension("F.Fab", " (gr_text \"5\" (layer \"F.Fab\") (uuid \"t\"))", " (layer \"In7.Cu\") (uuid \"e\")"));
    REQUIRE(late.disabled_items.size() == 1);
    CHECK(late.disabled_items[0].uuid == "e");
    CHECK(late.layer_name(late.disabled_items[0].layer) == "In7.Cu");
}

TEST_CASE("a table and its cells are on the table's layer", "[board][disabled]") {
    auto table = [](const std::string& own, const std::string& cell) {
        return "(table (column_count 2) (uuid \"t\") (layer \"" + own + "\") (cells (table_cell \"a\" (start 1 2) (end 3 4) (layer \"" + cell +
               "\") (uuid \"c1\")) (table_cell \"b\" (start 3 2) (end 5 4) (layer \"" + cell + "\") (uuid \"c2\"))))";
    };
    Board b = read_board(Pcb(true, 2).raw(table("In5.Cu", "F.Cu")).str());
    CHECK(items(b) == std::vector<std::string>{"table | table | In5.Cu", "table_cell | table_cell | In5.Cu", "table_cell | table_cell | In5.Cu"});
    CHECK(b.disabled_items[2].uuid == "c2");
    CHECK(b.disabled_items[0].at.x == 1e6);
    CHECK(read_board(Pcb(true, 2).raw(table("F.Fab", "In5.Cu")).str()).disabled_items.empty());
    CHECK(read_board(Pcb(true, 2).raw("(table (layer \"In5.Cu\") (uuid \"t\"))").str()).disabled_items.size() == 1);
    // On an enabled copper layer: copper that is not read.
    CHECK(read_board(Pcb(true, 2).raw(table("F.Cu", "F.Cu")).str()).unread_copper == 1);
    CHECK(read_board(Pcb(true, 2).raw("(barcode (at 0 0) (layer \"F.Cu\") (hide yes))").str()).unread_copper == 1);
}

TEST_CASE("disabled text with and without an entry in KiCad's item map", "[board][disabled]") {
    const std::string on = " (at 1 0) (layer \"In5.Cu\") (uuid \"u\"))";
    const Board b = read_board(Pcb(true, 2).raw(
        "(footprint \"L:F\" (layer \"F.Cu\") (at 1 1) (uuid \"fp\") "
        "(property \"Reference\" \"R1\"" + on + "(property \"Value\" \"10k\" (hide yes)" + on +
        "(property \"Datasheet\" \"doc\"" + on + "(fp_text user \"hide\" (hide no)" + on +
        "(fp_text user \"hidden\" (effects (hide yes))" + on + "(fp_text user \"old\" hide" + on + ")").str());
    REQUIRE(b.disabled_items.size() == 6);
    for (std::size_t i = 0; i < 6; ++i)
        CHECK(b.disabled_items[i].kicad_unnamed == (i == 2 || i >= 4));
}

TEST_CASE("what a footprint has on a disabled layer", "[board][disabled]") {
    const std::string on = " (layer \"In5.Cu\") (uuid \"u\"))";
    const std::string body =
        "(property \"Reference\" \"R1\" (at 1 0)" + on + "(property \"Datasheet\" \"\" (at 1 0) (hide yes)" + on +
        "(property \"ki_fp_filters\" \"R_*\" (at 1 0)" + on + "(property \"Footprint\" \"L:F\" (at 1 0)" + on +
        "(property \"Sheetname\" \"S\" (at 1 0)" + on + "(fp_text user \"x\" (at 1 0)" + on + "(fp_text_box \"x\" (start 1 0) (end 2 1)" + on +
        "(fp_line (start 1 0) (end 2 0)" + on + "(fp_poly (pts (xy 1 0) (xy 2 0) (xy 2 1))" + on +
        "(fp_line (start 1 0) (end 2 0) (layers \"In5.Cu\" \"F.Mask\") (uuid \"u\"))"
        "(dimension (type aligned) (pts (xy 1 2) (xy 3 4))" + on +
        "(barcode (at 1 0)" + on + "(table (column_count 1) (cells (table_cell \"a\" (start 1 0) (end 2 1)" + on + ")" + on +
        "(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"In5.Cu\") (uuid \"pad\"))";
    const std::string text = Pcb(true, 2).raw("(footprint \"L:F\" (layer \"F.Cu\") (at 10 20 90) (uuid \"fp\") " + body + ")").str();
    Board b = read_board(text);
    CHECK(items(b) == std::vector<std::string>{
                          "property | property Reference of R1 | In5.Cu", "property | property Datasheet of R1 | In5.Cu",
                          "property | property Sheetname of R1 | In5.Cu", "fp_text | fp_text user of R1 | In5.Cu",
                          "fp_text_box | fp_text_box of R1 | In5.Cu", "fp_line | fp_line of R1 | In5.Cu", "fp_poly | fp_poly of R1 | In5.Cu",
                          "fp_line | fp_line of R1 | In5.Cu", "dimension | dimension of R1 | In5.Cu"});
    // Turned with the footprint, except a dimension, which the file keeps in board coordinates.
    CHECK((b.disabled_items[0].at.x == 10e6 && b.disabled_items[0].at.y == 19e6));
    CHECK((b.disabled_items[8].at.x == 1e6 && b.disabled_items[8].at.y == 2e6));
    CHECK(b.unread_copper == 0);
    CHECK(count(check(b, rules0()), vt::kDisabledLayer) == 9);  // none for the pad
    // Before file version 20230620, more names only carry data.
    std::string old = text;
    old.replace(old.find("20241229"), 8, "20221018");
    CHECK(read_board(old).disabled_items.size() == 8);
    // A footprint without a position still has its items; one without a reference gets a "?".
    Board lost = read_board(Pcb(true, 2).raw("(footprint \"L:F\" (layer \"F.Cu\") (fp_line (start 1 0) (end 2 0)" + on + ")").str());
    REQUIRE(lost.disabled_items.size() == 1);
    CHECK(lost.disabled_items[0].label == "fp_line of ?");
    // An enabled line is read. The dimension, table and barcode lack copper geometry.
    Board f = read_board(Pcb(true, 2)
                             .raw("(footprint \"L:F\" (layer \"F.Cu\") (at 0 0) (dimension (layer \"F.Cu\")) (table (layer \"F.Cu\")) (barcode (layer "
                                  "\"B.Cu\")) (fp_line (start 0 0) (end 1 0) (layers \"F.Cu\" \"F.Mask\")) (dimension (layer \"F.Fab\")))")
                             .str());
    CHECK(f.unread_copper == 3);
    REQUIRE(f.graphics.size() == 1);
    CHECK(f.graphics[0].layer == 0);
}

TEST_CASE("copper with a mask opening names its layers in a list", "[board][disabled]") {
    Pcb p;
    p.raw("(segment (start 0 0) (end 1 0) (width 0.2) (layers \"B.Cu\" \"B.Mask\") (net 1))");
    p.raw("(gr_line (start 0 0) (end 1 0) (layers \"F.Cu\" \"F.Mask\"))");
    Board b = read_board(p.str());
    REQUIRE(b.tracks.size() == 1);
    CHECK(b.tracks[0].layer == 1);
    CHECK(b.unread_copper == 0);
    REQUIRE(b.graphics.size() == 1);
    CHECK(b.graphics[0].layer == 0);
    CHECK_THROWS(read_board(Pcb().raw("(segment (start 0 0) (end 1 0) (width 0.2) (layers \"F.Mask\" (x)) (net 1))").str()));
    CHECK_THROWS(read_board(Pcb().raw("(segment (start 0 0) (end 1 0) (width 0.2) (net 1))").str()));
}

TEST_CASE("the layers of a via with a disabled end", "[board][disabled]") {
    struct Row {
        int inner;
        std::string from, to;
        std::vector<std::string> layers, pads;  // GetLayerSet; those between the ends too
    };
    const std::vector<Row> rows = {
        {2, "F.Cu", "In5.Cu", {"F.Cu", "In1.Cu", "In2.Cu", "B.Cu"}, {"F.Cu", "In1.Cu", "In2.Cu"}},
        {2, "In5.Cu", "F.Cu", {"F.Cu", "In1.Cu", "In2.Cu", "B.Cu"}, {"F.Cu", "In1.Cu", "In2.Cu"}},
        {2, "In5.Cu", "B.Cu", {"In5.Cu", "In6.Cu", "In7.Cu", "In8.Cu"}, {"In5.Cu", "In6.Cu", "In7.Cu", "In8.Cu"}},
        {2, "In5.Cu", "In7.Cu", {"In5.Cu", "In6.Cu", "In7.Cu"}, {"In5.Cu", "In6.Cu", "In7.Cu"}},
        {2, "In2.Cu", "In5.Cu", {"In2.Cu", "B.Cu", "In1.Cu"}, {"In2.Cu"}},
        {2, "In1.Cu", "In2.Cu", {"In1.Cu", "In2.Cu"}, {"In1.Cu", "In2.Cu"}},
        {0, "F.Cu", "In5.Cu", {"F.Cu", "B.Cu"}, {"F.Cu"}},
        {0, "In30.Cu", "B.Cu", {"In30.Cu"}, {"In30.Cu"}},
    };
    for (const Row& row : rows) {
        INFO(row.inner << " " << row.from << " " << row.to);
        Board b = read_board(Pcb(true, row.inner).via(0, 0, 0.6, 0.3, "GND", row.from, row.to, "blind").str());
        REQUIRE(b.vias.size() == 1);
        CHECK(b.vias[0].layers == mask(b, row.layers));
        CHECK((b.vias[0].layers & b.vias[0].span) == mask(b, row.pads));
    }
    Board t = read_board(Pcb(true, 2).via(0, 0, 0.6, 0.3, "GND", "In1.Cu", "In5.Cu").str());
    CHECK((t.vias.at(0).layer_from == 0 && t.vias[0].layer_to == 3));
    CHECK(t.vias[0].layers == 0xF);
    // KiCad's LAYER_RANGE::Contains: from end to end, as many layers as that takes.
    Board s = read_board(Pcb(true, 0).via(0, 0, 0.6, 0.3, "GND", "In28.Cu", "B.Cu", "blind").via(1, 0, 0.6, 0.3, "GND", "F.Cu", "In2.Cu", "blind").str());
    CHECK(s.vias.at(0).span == mask(s, {"In28.Cu", "In29.Cu", "In30.Cu", "B.Cu"}));
    CHECK(s.vias.at(1).span == mask(s, {"F.Cu", "In1.Cu", "In2.Cu"}));
}

TEST_CASE("copper on a disabled layer meets no other copper, only the outline and the size rules", "[drc][disabled]") {
    Rules r = rules0();
    r.edge_clearance = 500000;
    r.min_track_width = 150000;
    Pcb p(true, 2);
    p.edge_rect(0, 0, 40, 40).segment(5, 0.3, 9, 0.3, 0.1, "In5.Cu", "GND").segment(7, 0.2, 7, 4, 0.2, "In5.Cu", "+5V");
    p.segment(7, 3, 9, 3, 0.2, "F.Cu", "SIG");
    Board b = read_board(p.str());
    DrcResult res = check(b, r);
    CHECK(count(res, vt::kEdgeClearance) == 2);
    CHECK(count(res, vt::kTrackWidth) == 1);
    CHECK(count(res, vt::kDisabledLayer) == 2);
    CHECK(res.violations.size() == 5);
    for (const auto& v : res.violations) CHECK(b.layer_name(v.layer) == "In5.Cu");
    // Zones: one only there is tested against the outline, one with an enabled layer is not there.
    const std::string fill = "In5.Cu";
    CHECK(count(check(read_board(Pcb(true, 2).edge_rect(-0.2, -5, 40, 40).raw(zone("\"In5.Cu\"", fill)).str()), r), vt::kEdgeClearance) == 1);
    CHECK(count(check(read_board(Pcb(true, 2).edge_rect(-0.2, -5, 40, 40).raw(zone("\"F.Cu\" \"In5.Cu\"", fill)).str()), r), vt::kEdgeClearance) == 0);
    // No via of another net in a fill there is a finding, though the via is on that layer.
    r.hole_clearance = 250000;
    const DrcResult in = check(
        read_board(Pcb(true, 2).raw(zone("\"In5.Cu\"", fill)).via(5, 5, 0.6, 0.3, "+5V", "In5.Cu", "B.Cu", "blind").str()), r);
    CHECK(in.violations.size() == 1);
    CHECK(count(in, vt::kDisabledLayer) == 1);
}

TEST_CASE("disabled copper keeps its anchors but does not connect the fill", "[drc][disabled]") {
    Pcb p(true, 2);
    p.edge_rect(-5, -5, 40, 40).raw(zone("\"In5.Cu\"", "In5.Cu"));
    p.segment(1, 1, 4, 1, 0.2, "In5.Cu", "GND").segment(4, 1, 8, 1, 0.2, "In5.Cu", "GND");
    p.via(15, 0, 0.6, 0.3, "GND", "In7.Cu", "In8.Cu", "buried");
    const Board b = read_board(p.str());
    const DrcResult r = check(b, Rules{});
    CHECK(count(r, vt::kIsolated) == 1);
    CHECK(count(r, vt::kUnconnected) == 2);
    CHECK(count(r, vt::kTrackDangling) == 2);
    CHECK(count(r, vt::kViaDangling) == 1);
}

TEST_CASE("a via with a disabled end: pads, holes and connections", "[drc][disabled]") {
    // A track on `layer` of another net, 0.05 mm from the via's pad and 0.2 mm from its hole.
    auto beside = [](const std::string& from, const std::string& to, const std::string& layer) {
        Rules r = rules0();
        r.hole_clearance = 250000;
        Board b = read_board(Pcb(true, 2).via(5, 5, 0.6, 0.3, "GND", from, to, "blind").segment(4, 5.45, 6, 5.45, 0.2, layer, "+5V").str());
        DrcResult res = check(b, r);
        return std::to_string(count(res, vt::kClearance)) + std::to_string(count(res, vt::kHoleClearance));
    };
    CHECK(beside("F.Cu", "In5.Cu", "F.Cu") == "10");  // one finding for a pair of items on a layer
    CHECK(beside("F.Cu", "In5.Cu", "In2.Cu") == "10");
    CHECK(beside("F.Cu", "In5.Cu", "B.Cu") == "01");  // on the layer, but past its end: only a hole
    CHECK(beside("In5.Cu", "B.Cu", "B.Cu") == "00");
    CHECK(beside("In5.Cu", "In7.Cu", "In1.Cu") == "00");

    // Holes 0.2 mm apart: tested when the two vias have a layer in common, a disabled one too.
    auto holes = [](const std::string& f1, const std::string& t1, const std::string& f2, const std::string& t2) {
        Rules r = rules0();
        r.hole_to_hole = 250000;
        Pcb p(true, 2);
        p.via(5, 5, 0.4, 0.3, "GND", f1, t1, "blind").via(5.5, 5, 0.4, 0.3, "GND", f2, t2, "blind");
        return count(check(read_board(p.str()), r), vt::kHoleToHole);
    };
    CHECK(holes("In5.Cu", "B.Cu", "In5.Cu", "In6.Cu") == 1);
    CHECK(holes("In5.Cu", "B.Cu", "F.Cu", "In5.Cu") == 0);
    CHECK(holes("F.Cu", "In5.Cu", "F.Cu", "In1.Cu") == 1);

    // The net of a pad goes along a via between its ends only.
    auto joined = [](const std::string& layer) {
        Pcb p(true, 2);
        p.segment(0, 5, 5, 5, 0.2, "F.Cu", "").via(5, 5, 0.6, 0.3, "", "F.Cu", "In5.Cu", "blind").segment(5, 5, 9, 5, 0.2, layer, "");
        p.raw("(footprint \"R\" (layer \"F.Cu\") (at 9 5) (pad \"1\" thru_hole circle (at 0 0) (size 1 1) (drill 0.5) (layers \"*.Cu\") (net 1)))");
        const Connectivity c = compute_connectivity(read_board(p.str()), true);
        return c.track_net.at(0) == 1 && c.via_net.at(0) == 1;
    };
    CHECK(joined("In1.Cu"));
    CHECK_FALSE(joined("B.Cu"));
    CHECK_FALSE(joined("In5.Cu"));
}

TEST_CASE("creepage takes a via on the layers between its ends", "[drc][creepage][disabled]") {
    // A track 0.5 mm from the via's pad and 0.65 mm from its hole. Two copper layers.
    auto gaps = [](const std::string& via, const std::string& layer, bool kicad) {
        Board b = read_board(Pcb().edge_rect(-20, -20, 20, 20).raw("(via " + via + " (at 0 0) (size 0.6) (drill 0.3) (net 1))")
                                 .segment(-1, 0.9, 1, 0.9, 0.2, layer, "+5V").str());
        Rules r = rules0();
        r.clearance = 0;
        std::vector<std::vector<std::string>> names{{"F.Cu"}, {"B.Cu"}};
        r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1) (rule c (constraint creepage (min 0.8mm)))", names, b.disabled_layers));
        DrcOptions o;
        o.threads = 1;
        o.creepage_kicad = kicad;
        std::string out;
        for (const auto& v : run_drc(b, r, o).violations)
            if (v.type == vt::kCreepage) out += std::to_string(std::lround(v.actual / 1000)) + " ";
        return out;
    };
    const std::string up = "blind (layers \"F.Cu\" \"In5.Cu\")", down = "blind (layers \"In5.Cu\" \"B.Cu\")";
    const std::string bare = "(layers \"F.Cu\" \"B.Cu\") (remove_unused_layers yes)";
    for (bool kicad : {true, false}) {
        CHECK(gaps(up, "F.Cu", kicad) == "500 ");
        CHECK(gaps(up, "B.Cu", kicad).empty());
        CHECK(gaps(down, "B.Cu", kicad) == "500 ");
        CHECK(gaps(down, "F.Cu", kicad).empty());
    }
    // Without its unused pads only the barrel is there, but KiCad measures from the pad.
    CHECK(gaps(bare, "F.Cu", true) == "500 ");
    CHECK(gaps(bare, "F.Cu", false) == "650 ");
}

TEST_CASE("custom rules and disabled layers", "[dru][disabled]") {
    Pcb p(true, 2);
    p.segment(0, 0, 5, 0, 0.2, "In5.Cu", "GND").segment(0, 5, 5, 5, 0.2, "In2.Cu", "GND").via(10, 0, 0.6, 0.3, "GND", "In5.Cu", "B.Cu", "blind");
    const Board b = read_board(p.str());
    auto widths = [&](const std::string& head) { return count(check(b, rules0(), "(rule r " + head + " (constraint track_width (min 0.5mm)))"), vt::kTrackWidth); };
    CHECK(widths("") == 2);
    CHECK(widths("(layer inner)") == 2);
    CHECK(widths("(layer \"In*.Cu\")") == 2);
    CHECK(widths("(layer outer)") == 0);
    CHECK(widths("(layer \"In2.Cu\")") == 1);
    CHECK(widths("(layer \"In5.Cu\")") == 0);  // KiCad: a rule for no enabled layer applies nowhere
    CHECK(widths("(condition \"A.Layer == 'In5.Cu'\")") == 1);
    CHECK(widths("(condition \"A.existsOnLayer('In5.Cu')\")") == 1);
    auto barred = [&](const std::string& head, const std::string& what) {
        return count(check(b, rules0(), "(rule r " + head + " (constraint disallow " + what + "))"), vt::kNotAllowed);
    };
    CHECK(barred("(layer \"In*.Cu\")", "track") == 2);
    CHECK(barred("(layer \"In*.Cu\")", "via") == 1);
    CHECK(barred("(layer \"B.Cu\")", "via") == 0);
    CHECK(barred("(layer \"In5.Cu\")", "track via") == 0);
    CHECK(barred("(condition \"A.existsOnLayer('In5.Cu')\")", "track via") == 2);
    // A pad on every copper layer is on the disabled ones as well.
    Board pad = read_board(Pcb(true, 2)
                               .raw("(footprint \"R\" (layer \"F.Cu\") (at 0 0) (pad \"1\" thru_hole circle (at 0 0) (size 1 1) (drill 0.5) (layers \"*.Cu\") (net 1)))")
                               .str());
    CHECK(count(check(pad, rules0(), "(rule r (condition \"A.existsOnLayer('In5.Cu')\") (constraint disallow pad))"), vt::kNotAllowed) == 1);
}

TEST_CASE("rule areas and disabled layers", "[drc][keepout][disabled]") {
    auto barred = [](const std::string& area) {
        Pcb p(true, 2);
        p.raw(area).segment(2, 5, 5, 5, 0.2, "In5.Cu", "GND").segment(2, 6, 5, 6, 0.2, "In7.Cu", "GND").via(7, 5, 0.6, 0.3, "GND");
        return count(check(read_board(p.str()), rules0()), vt::kNotAllowed);
    };
    // KiCad takes a board area off its disabled layers unless it has no other; it keeps those of
    // a footprint's area. A keepout with no enabled layer bars the tracks on its layers and nothing
    // else: the through via is free of it.
    CHECK(barred(zone("\"*.Cu\"", "", kBar)) == 1);
    CHECK(barred(zone("\"In5.Cu\"", "", kBar)) == 1);
    CHECK(barred(zone("\"In5.Cu\" \"In7.Cu\"", "", kBar)) == 2);
    CHECK(barred("(footprint \"R\" (layer \"F.Cu\") (at 0 0) " + zone("\"*.Cu\"", "", kBar) + ")") == 3);
    CHECK(barred("(footprint \"R\" (layer \"F.Cu\") (at 0 0) " + zone("\"In5.Cu\"", "", kBar) + ")") == 1);
    // A named area on a disabled layer holds what is there.
    const std::string open = "(keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))";
    Pcb p(true, 2);
    p.raw(zone("\"In5.Cu\"", "", open, "named")).segment(2, 5, 5, 5, 0.2, "In5.Cu", "GND").segment(2, 7, 5, 7, 0.2, "In2.Cu", "GND");
    CHECK(count(check(read_board(p.str()), rules0(), "(rule r (condition \"A.intersectsArea('named')\") (constraint disallow track))"),
                vt::kNotAllowed) == 1);
    // A copper zone only there is seen by a disallow rule.
    Board z = read_board(Pcb(true, 2).raw(zone("\"In5.Cu\"", "In5.Cu")).str());
    DrcResult r = check(z, rules0(), "(rule r (layer inner) (constraint disallow zone))");
    REQUIRE(count(r, vt::kNotAllowed) == 1);
    CHECK(count(r, vt::kDisabledLayer) == 0);
    CHECK(z.layer_name(r.violations[0].layer) == "In5.Cu");
}

TEST_CASE("a rule area on a disabled layer meets the pad of a via there", "[drc][disabled]") {
    // The area ends at x = 10. The via's pad reaches 0.3 mm from its centre, its hole 0.15 mm.
    auto inside = [](double x, const std::string& from, const std::string& to, const std::string& unused, double size = 0.6) {
        const std::string open = "(keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))";
        Pcb p(true, 2);
        p.raw(zone("\"In5.Cu\"", "", open, "named"));
        p.raw("(via blind (at " + std::to_string(x) + " 5) (size " + std::to_string(size) + ") (drill 0.3) (layers \"" + from + "\" \"" + to + "\") " + unused + " (net 1))");
        return count(check(read_board(p.str()), rules0(), "(rule r (condition \"A.intersectsArea('named')\") (constraint disallow via))"),
                     vt::kNotAllowed);
    };
    const std::string removed = "(remove_unused_layers yes) (keep_end_layers no)", ends = "(remove_unused_layers yes) (keep_end_layers yes)";
    // KiCad 10.0.9 gives the same answer for each of these vias.
    CHECK(inside(10.2, "In5.Cu", "B.Cu", "") == 1);
    CHECK(inside(10.2, "In5.Cu", "B.Cu", removed) == 0);
    CHECK(inside(10.2, "In5.Cu", "B.Cu", ends) == 1);
    CHECK(inside(10.1, "In5.Cu", "B.Cu", removed) == 1);  // the hole
    CHECK(inside(10.2, "In4.Cu", "In7.Cu", "") == 1);
    CHECK(inside(10.2, "In4.Cu", "In7.Cu", ends) == 0);  // In5.Cu is not an end
    CHECK(inside(10.2, "F.Cu", "In7.Cu", "") == 0);      // KiCad's layers for it: F, In1, In2, B
    // A pad much larger than its hole: no distance that a rule requires closes the gap.
    CHECK(inside(10.9, "In5.Cu", "B.Cu", "", 2) == 1);
    CHECK(inside(11.1, "In5.Cu", "B.Cu", "", 2) == 0);
}

TEST_CASE("each disabled layer has its own width rule, up to In30.Cu on two copper layers", "[drc][dru][disabled]") {
    // Layer indices 2 to 31 on a board that uses two. A table by layer that has room for the
    // enabled ones only gives a wrong answer here, or reads past its end.
    Pcb p;
    std::string dru = "(rule via (condition \"A.Type == 'Via'\") (constraint via_diameter (min 0.7mm)))\n";
    for (int k = 1; k <= 30; ++k) {
        const std::string layer = "In" + std::to_string(k) + ".Cu";
        p.segment(0, k, 5, k, 0.2, layer, "GND");
        // The minimum is above the width on the odd layers only, and different on each layer.
        dru += "(rule w" + std::to_string(k) + " (condition \"A.Layer == '" + layer + "'\") (constraint track_width (min " +
               std::to_string(k % 2 ? 0.2 + 0.01 * k : 0.2 - 0.005 * k) + "mm)))\n";
    }
    p.segment(0, 40, 5, 40, 0.2, "F.Cu", "GND").segment(0, 41, 5, 41, 0.2, "B.Cu", "GND").via(10, 0, 0.6, 0.3, "GND");
    const Board b = read_board(p.str());
    REQUIRE(b.copper_layers.size() == 2);
    REQUIRE(b.layer_index("In30.Cu") == 31);
    const DrcResult res = check(b, rules0(), dru);
    CHECK(count(res, vt::kDisabledLayer) == 30);
    CHECK(count(res, vt::kTrackWidth) == 15);
    CHECK(count(res, vt::kViaDiameter) == 1);
    for (const auto& v : res.violations) {
        if (v.type != std::string(vt::kTrackWidth)) continue;
        const int k = v.layer - 1;
        CAPTURE(k);
        CHECK(k % 2 == 1);
        CHECK(b.layer_name(v.layer) == "In" + std::to_string(k) + ".Cu");
        CHECK(std::abs(v.required - (200000 + 10000 * k)) < 1);
    }
}

TEST_CASE("reports name the disabled layer and the item", "[report][disabled]") {
    Pcb p(true, 2);
    p.segment(0, 0, 5, 0, 0.2, "In5.Cu", "GND", "trk").raw("(gr_text \"T\" (at 1 2) (layer \"In6.Cu\") (uuid \"txt\"))");
    p.raw(zone("\"In5.Cu\"", "In5.Cu"));
    p.raw("(footprint \"R\" (layer \"F.Cu\") (at 0 0) (property \"Datasheet\" \"d\" (at 0 0) (layer \"In5.Cu\") (uuid \"ds\")))");
    Board b = read_board(p.str());
    Rules rules = rules0();
    std::vector<std::vector<std::string>> names;
    for (const auto& l : b.copper_layers) names.push_back({l});
    rules.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1) (rule r (layer inner) (constraint disallow zone))", names, b.disabled_layers));
    DrcResult r = check(b, rules);
    std::string all;
    for (const auto& v : r.violations) all += describe(b, v) + "\n";
    CHECK_THAT(all, ContainsSubstring("item_on_disabled_layer: the board does not use this copper layer: In5.Cu at ("));
    CHECK_THAT(all, ContainsSubstring("In6.Cu at (1.000, 2.000) mm: gr_text"));
    std::ostringstream js;
    write_json(js, b, rules, r, "b.kicad_pcb");
    CHECK_THAT(js.str(), ContainsSubstring("\"kind\": \"gr_text\""));
    CHECK_THAT(js.str(), ContainsSubstring("\"uuid\": \"txt\", \"line\": " + std::to_string(b.disabled_items[0].line) + "}"));
    CHECK_THAT(js.str(), ContainsSubstring("\"uuid\": \"ds\", \"line\": " + std::to_string(b.disabled_items[1].line) + ", \"kicad_unnamed\": true}"));
    CHECK_THAT(js.str(), ContainsSubstring("\"kind\": \"zone\""));
    CHECK_THAT(js.str(), ContainsSubstring("\"layer\": \"In5.Cu\""));
}

TEST_CASE("the findings are the same for any number of threads", "[drc][disabled]") {
    Pcb p(true, 2);
    for (int i = 0; i < 40; ++i) {
        p.segment(i, 0, i, 5, 0.2, i % 2 ? "In5.Cu" : "F.Cu", "GND").via(i, 7, 0.6, 0.3, i % 3 ? "GND" : "+5V", "F.Cu", "In5.Cu", "blind");
        p.raw("(gr_line (start 1 2) (end 3 4) (layer \"In7.Cu\") (uuid \"g" + std::to_string(i) + "\"))");
    }
    const Board b = read_board(p.str());
    auto text = [&](int threads) {
        std::string s;
        for (const auto& v : check(b, rules0(), threads).violations) s += describe(b, v) + "\n";
        return s;
    };
    const std::string one = text(1);
    CHECK_THAT(one, ContainsSubstring("In7.Cu"));
    CHECK(text(4) == one);
}

TEST_CASE("a pair that shorts on inner layers and violates bare-hole clearance on B.Cu reports both", "[drc][disabled]") {
    // Seed 104060567: a blind via In1.Cu..In29.Cu on a 6-layer board flashes In1..In4 (shorting the
    // neighbouring through via at 0.475 mm) and exposes its 0.4 mm bare hole on B.Cu (0.05 mm gap <
    // 0.1 mm clearance). KiCad reports both shorting_items and clearance.
    Rules r = rules0();
    r.clearance = 100000;
    r.min_clearance = 100000;
    Pcb p(true, 4);
    p.via(15, 15, 0.45, 0.3, "", "F.Cu", "B.Cu").via(15, 15.475, 0.5, 0.4, "N3", "In1.Cu", "In29.Cu", "blind");
    const Board b = read_board(p.str());
    const DrcResult res = check(b, r);
    CHECK(count(res, vt::kShorting) == 1);
    CHECK(count(res, vt::kClearance) == 1);
    for (const auto& v : res.violations) {
        if (v.type == vt::kClearance) {
            CHECK(b.layer_name(v.layer) == "B.Cu");
            CHECK(std::abs(v.actual - 50000) < 1);
        }
    }
    // On a single layer, a custom pad whose two parts both short and violate clearance against a
    // neighbouring pad still produces only shorting_items. The anchor ends at 0.25 mm,
    // leaving 0.05 mm to pad 2, while the line crosses pad 2.
    Pcb same;
    same.raw(R"((footprint "U1" (layer "F.Cu") (at 0 0)
        (pad "1" smd custom (at 0 0) (size 0.5 0.5) (layers "F.Cu") (net 1) (options (clearance outline) (anchor circle))
             (primitives (gr_line (start 0 0) (end 1.0 0) (width 0.4))))
        (pad "2" smd rect (at 0.5 0) (size 0.4 0.4) (layers "F.Cu") (net 2))))");
    const DrcResult same_res = check(read_board(same.str()), r);
    CHECK(count(same_res, vt::kShorting) == 1);
    CHECK(count(same_res, vt::kClearance) == 0);
}
