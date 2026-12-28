// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Each item kind that KiCad 10.0.9 accepts in a board and in a footprint has a status, and a
// kind that is not in the lists gives a note and exit code 3 (docs/PLAN.md, item 86).
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/cli.hpp"
#include "item_kinds.hpp"
#include "hd/drc.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Matchers::ContainsSubstring;

namespace {

bool has_note(const Board& b, const std::string& s) {
    return std::any_of(b.notes.begin(), b.notes.end(), [&](const std::string& n) { return n.find(s) != std::string::npos; });
}

struct Run {
    int rc;
    std::string out, err;
};
Run check(const std::string& name, const std::string& text, std::vector<std::string> more = {}) {
    const auto in = hd::test::write_tmp(name, text);
    std::vector<std::string> args{"--input", in.string(), "--no-project"};
    args.insert(args.end(), more.begin(), more.end());
    std::ostringstream o, e;
    const int rc = run_cli(args, o, e);
    return {rc, o.str(), e.str()};
}

// One item of a kind, as KiCad writes it. `L` stands for the layer.
struct Sample {
    std::string kind, text;
    std::string note;  // on F.Cu (or always when !layer_based); empty for a kind that gives none
    bool layer_based = true;
};

std::string on_layer(std::string text, const std::string& layer) {
    for (std::size_t at = 0; (at = text.find("\"L\"", at)) != std::string::npos; at += layer.size() + 2)
        text.replace(at, 3, "\"" + layer + "\"");
    return text;
}

const std::string kTable =
    "(table (column_count 1) (uuid \"t\") (layer \"L\") (border (external yes) (header no) (stroke (width 0.1) (type solid)))"
    " (separators (rows no) (cols no)) (column_widths 5) (row_heights 3) (cells (table_cell \"a\" (start 0 0) (end 5 3)"
    " (margins 0 0 0 0) (span 1 1) (layer \"L\") (uuid \"tc\") (effects (font (size 1 1) (thickness 0.15))))))";
const std::string kBarcode =
    "(barcode (at 5 5 0) (layer \"L\") (size 4 4) (text \"X1\") (text_height 1) (type qr) (ecc_level L) (hide yes) (knockout no)"
    " (uuid \"b\"))";
const std::string kDimension =
    "(dimension (type aligned) (layer \"L\") (uuid \"d\") (pts (xy 0 0) (xy 5 0)) (height 2) (format (prefix \"\") (suffix \"\")"
    " (units 2) (units_format 1) (precision 4)) (style (thickness 0.1) (arrow_length 1) (text_position_mode 0)"
    " (arrow_direction outward) (extension_height 0.5) (extension_offset 0)) (gr_text \"5\" (at 2.5 1 0) (layer \"L\") (uuid \"dt\")"
    " (effects (font (size 1 1) (thickness 0.15)))))";

const std::string kDrillChart =
    "(drill_chart (uuid \"dc\") (layer \"L\") (units mm) (precision 3) (column (id size) (heading \"Size\"))"
    " (border (external yes) (header yes) (stroke (width 0.1) (type solid)))"
    " (cells (table_cell \"0.3\" (start 0 0) (end 5 3) (layer \"L\") (uuid \"dcc\"))))";
const std::string kStackupTable =
    "(stackup_table (uuid \"st\") (layer \"L\") (units mm) (precision 3) (column (id name) (heading \"Layer\"))"
    " (border (external yes) (header yes) (stroke (width 0.1) (type solid)))"
    " (cells (table_cell \"F.Cu\" (start 0 0) (end 5 3) (layer \"L\") (uuid \"stc\"))))";

const std::vector<Sample>& board_samples() {
    static const std::string text = "text on copper layers not checked yet";
    static const std::vector<Sample> s = {
        {"segment", "(segment (start 0 0) (end 1 0) (width 0.2) (layer \"F.Cu\") (net \"A\"))", ""},
        {"via", "(via (at 5 5) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net \"A\"))", ""},
        {"arc", "(arc (start 0 0) (mid 1 1) (end 2 0) (width 0.2) (layer \"F.Cu\") (net \"A\"))", ""},
        {"net", "(net 1 \"A\")", ""},
        {"footprint", "(footprint \"L:F\" (layer \"F.Cu\") (at 0 0))", ""},
        {"module", "(module F (layer \"F.Cu\") (at 0 0))", ""},
        {"zone", "(zone (net \"A\") (layer \"F.Cu\") (fill yes) (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1))))", ""},
        {"gr_line", "(gr_line (start 0 0) (end 1 0) (stroke (width 0.2) (type solid)) (layer \"L\"))", ""},
        {"gr_circle", "(gr_circle (center 0 0) (end 1 0) (stroke (width 0.2) (type solid)) (fill no) (layer \"L\"))", ""},
        {"gr_arc", "(gr_arc (start 0 0) (mid 1 1) (end 2 0) (stroke (width 0.2) (type solid)) (layer \"L\"))", ""},
        {"gr_poly", "(gr_poly (pts (xy 0 0) (xy 1 0) (xy 1 1)) (stroke (width 0.2) (type solid)) (fill yes) (layer \"L\"))", ""},
        {"gr_rect", "(gr_rect (start 0 0) (end 1 1) (stroke (width 0.2) (type solid)) (fill no) (layer \"L\"))", ""},
        {"gr_curve", "(gr_curve (pts (xy 0 0) (xy 1 0) (xy 1 1) (xy 2 1)) (stroke (width 0.2) (type solid)) (layer \"L\"))", ""},
        {"gr_ellipse", "(gr_ellipse (center 0 0) (major_radius 2) (minor_radius 1) (rotation_angle 0) (stroke (width 0.2) (type solid)) (layer \"L\"))",
         "ellipses on copper layers not checked yet"},
        {"gr_ellipse_arc",
         "(gr_ellipse_arc (center 0 0) (major_radius 2) (minor_radius 1) (rotation_angle 0) (start_angle 0) (end_angle 90) (stroke (width 0.2) (type solid)) (layer \"L\"))",
         "elliptical arcs on copper layers not checked yet"},
        {"gr_text", "(gr_text \"x\" (at 0 0 0) (layer \"L\") (effects (font (size 1 1))))", text},
        {"gr_text_box", "(gr_text_box \"x\" (start 0 0) (end 4 2) (layer \"L\"))", text},
        {"dimension", kDimension, "dimensions on copper layers not checked yet"},
        {"table", kTable, "tables on copper layers not checked yet"},
        {"drill_chart", kDrillChart, "drill charts on copper layers not checked yet"},
        {"stackup_table", kStackupTable, "stackup tables on copper layers not checked yet"},
        {"barcode", kBarcode, "barcodes on copper layers not checked yet"},
        {"target", "(target plus (at 5 5) (size 5) (width 0.15) (layer \"L\") (uuid \"g\"))", "targets on copper layers not checked yet"},
        {"net_chains", "(net_chains (net_chain (name \"C1\") (members (net \"A\") (net \"B\"))))", "net chains not checked yet", false},
        {"drill_map", "(drill_map (uuid \"dm\") (layer \"User.Drawings\") (offset 0 0) (size 2) (span all))", ""},
        {"grid_item", "(grid_item xy (at 0 0) (spacing 1 1) (extent 10 10) (uuid \"gi\"))", ""},
        {"constraint", "(constraint (type coincident) (uuid \"c1\") (members (member \"a\" start)))", ""},
        {"image", "(image (at 5 5) (layer \"L\") (data \"iVBORw0KGgo=\") (uuid \"i\"))", ""},
        {"point", "(point (at 5 5) (size 1) (layer \"L\") (uuid \"p\"))", ""},
        {"group", "(group \"g\" (uuid \"g\") (members \"a\"))", ""},
        {"generated", "(generated (uuid \"n\") (type tuning_pattern) (name \"x\") (layer \"L\") (members \"a\"))", ""},
        {"version", "(version 20260206)", ""},
        {"general", "(general (thickness 1.6) (legacy_teardrops no))", ""},
        {"layers", "(layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal))", ""},
        {"generator", "(generator \"pcbnew\")", ""},
        {"generator_version", "(generator_version \"10.0\")", ""},
        {"paper", "(paper \"A4\")", ""},
        {"page", "(page A4)", ""},
        {"host", "(host pcbnew 5.1)", ""},
        {"title_block", "(title_block (title \"t\"))", ""},
        {"setup", "(setup (pad_to_mask_clearance 0))", ""},
        {"property", "(property \"a\" \"b\")", ""},
        {"variants", "(variants (variant (name \"v\")))", ""},
        {"net_class", "(net_class Default \"\" (clearance 0.2))", ""},
        {"embedded_fonts", "(embedded_fonts no)", ""},
        {"embedded_files", "(embedded_files (file (name \"a\")))", ""},
    };
    return s;
}

const std::vector<Sample>& footprint_samples() {
    static const std::string text = "footprint text on copper layers not checked yet";
    static const std::vector<Sample> s = {
        {"fp_line", "(fp_line (start 0 0) (end 1 0) (stroke (width 0.2) (type solid)) (layer \"L\"))", ""},
        {"fp_rect", "(fp_rect (start 0 0) (end 1 1) (stroke (width 0.2) (type solid)) (fill no) (layer \"L\"))", ""},
        {"fp_circle", "(fp_circle (center 0 0) (end 1 0) (stroke (width 0.2) (type solid)) (fill no) (layer \"L\"))", ""},
        {"fp_arc", "(fp_arc (start 0 0) (mid 1 1) (end 2 0) (stroke (width 0.2) (type solid)) (layer \"L\"))", ""},
        {"fp_poly", "(fp_poly (pts (xy 0 0) (xy 1 0) (xy 1 1)) (stroke (width 0.2) (type solid)) (fill yes) (layer \"L\"))", ""},
        {"fp_curve", "(fp_curve (pts (xy 0 0) (xy 1 0) (xy 1 1) (xy 2 1)) (stroke (width 0.2) (type solid)) (layer \"L\"))", ""},
        {"fp_ellipse", "(fp_ellipse (center 0 0) (major_radius 2) (minor_radius 1) (rotation_angle 0) (stroke (width 0.2) (type solid)) (layer \"L\"))",
         "footprint ellipses on copper layers not checked yet"},
        {"fp_ellipse_arc",
         "(fp_ellipse_arc (center 0 0) (major_radius 2) (minor_radius 1) (rotation_angle 0) (start_angle 0) (end_angle 90) (stroke (width 0.2) (type solid)) (layer \"L\"))",
         "footprint elliptical arcs on copper layers not checked yet"},
        {"fp_text_box", "(fp_text_box \"x\" (start 0 0) (end 4 2) (layer \"L\"))", "footprint text on copper layers not checked yet"},
        {"property", "(property \"Value\" \"1k\" (at 0 0 0) (layer \"L\"))", text},
        {"fp_text", "(fp_text user \"x\" (at 0 0 0) (layer \"L\"))", text},
        {"dimension", kDimension, "footprint dimensions on copper layers not checked yet"},
        {"table", kTable, "footprint tables on copper layers not checked yet"},
        {"barcode", kBarcode, "footprint barcodes on copper layers not checked yet"},
        {"image", "(image (at 5 5) (layer \"L\") (data \"iVBORw0KGgo=\") (uuid \"i\"))", ""},
        {"point", "(point (at 5 5) (size 1) (layer \"L\") (uuid \"p\"))", ""},
        {"group", "(group \"g\" (uuid \"g\") (members \"a\"))", ""},
        {"pad", "(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\"))", ""},
        {"zone", "(zone (net 0) (layer \"F.Cu\") (keepout (tracks allowed)) (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1))))", ""},
        {"layer", "(layer \"F.Cu\")", ""},
        {"uuid", "(uuid \"u\")", ""},
        {"tstamp", "(tstamp 5F0A)", ""},
        {"tedit", "(tedit 5F0A)", ""},
        {"at", "(at 1 2 90)", ""},
        {"transform", "(transform (translate 1 2) (rotate 90))", ""},
        {"height", "(height 2.5)", ""},
        {"constraint", "(constraint (type coincident) (uuid \"c2\") (members (member \"a\" start)))", ""},
        {"custom_property", "(custom_property \"voltage\" \"400V\")", "custom properties not checked yet", false},
        {"attr", "(attr smd)", ""},
        {"path", "(path \"/a\")", ""},
        {"sheetfile", "(sheetfile \"a.kicad_sch\")", ""},
        {"sheetname", "(sheetname \"a\")", ""},
        {"model", "(model \"a.step\" (offset (xyz 0 0 0)))", ""},
        {"descr", "(descr \"d\")", ""},
        {"tags", "(tags \"t\")", ""},
        {"zone_connect", "(zone_connect 2)", ""},
        {"clearance", "(clearance 0.2)", ""},
        {"net_tie_pad_groups", "(net_tie_pad_groups \"1,2\")", ""},
        {"duplicate_pad_numbers_are_jumpers", "(duplicate_pad_numbers_are_jumpers no)", ""},
        {"jumper_pad_groups", "(jumper_pad_groups (\"1\" \"2\"))", ""},
        {"units", "(units (unit (name \"A\") (pins \"1\")))", ""},
        {"component_classes", "(component_classes (class \"c\"))", ""},
        {"embedded_fonts", "(embedded_fonts no)", ""},
        {"embedded_files", "(embedded_files (file (name \"a\")))", ""},
        {"solder_mask_margin", "(solder_mask_margin 0.1)", ""},
        {"solder_paste_margin", "(solder_paste_margin 0.1)", ""},
        {"solder_paste_margin_ratio", "(solder_paste_margin_ratio 0.1)", ""},
        {"solder_paste_ratio", "(solder_paste_ratio 0.1)", ""},
        {"locked", "(locked yes)", ""},
        {"placed", "(placed yes)", ""},
        {"stackup", "(stackup (layer \"F.Cu\") (layer \"B.Cu\"))", ""},
        {"private_layers", "(private_layers \"F.Fab\")", ""},
        {"variant", "(variant (name \"v\") (dnp yes))", ""},
        {"version", "(version 20260206)", ""},
        {"generator", "(generator \"pcbnew\")", ""},
        {"generator_version", "(generator_version \"10.0\")", ""},
        {"autoplace_cost90", "(autoplace_cost90 0)", ""},
        {"autoplace_cost180", "(autoplace_cost180 0)", ""},
        {"thermal_width", "(thermal_width 0.2)", ""},
        {"thermal_gap", "(thermal_gap 0.2)", ""},
    };
    return s;
}

std::string in_board(const std::string& item) { return Pcb(false).raw(item).str(); }
std::string in_footprint(const std::string& item) {
    return Pcb(false).raw("(footprint \"L:F\" (layer \"F.Cu\") (at 0 0) " + item + ")").str();
}

void check_samples(const std::vector<Sample>& samples, std::span<const FileItemKind> kinds, std::string (*wrap)(const std::string&)) {
    std::set<std::string> sampled;
    for (const Sample& s : samples) {
        INFO(s.kind);
        CHECK(sampled.insert(s.kind).second);
        const auto kind = std::find_if(kinds.begin(), kinds.end(), [&](const FileItemKind& k) { return k.name == s.kind; });
        REQUIRE(kind != kinds.end());
        CHECK((kind->status == KindStatus::Noted) == !s.note.empty());
        const std::size_t counted = s.note.empty() ? 0 : 1;  // a noted kind is not checked: not proven clean
        const Board copper = read_board(wrap(on_layer(s.text, "F.Cu")));
        CHECK_FALSE(has_note(copper, "unknown item kind"));
        CHECK(copper.items_not_checked == counted);
        if (s.layer_based) {
            CHECK(has_note(copper, "on copper layers not checked yet") == !s.note.empty());
            CHECK(copper.unread_copper == counted);
        } else {
            CHECK(copper.unread_copper == 0);
        }
        if (!s.note.empty()) CHECK(std::any_of(copper.notes.begin(), copper.notes.end(), [&](const std::string& n) { return n.rfind(s.note + " (at line", 0) == 0; }));
        if (s.layer_based) {
            // The same item on a silkscreen layer is not copper.
            const Board silk = read_board(wrap(on_layer(s.text, "F.SilkS")));
            CHECK_FALSE(has_note(silk, "unknown item kind"));
            CHECK_FALSE(has_note(silk, "on copper layers not checked yet"));
            CHECK(silk.items_not_checked == 0);
            CHECK(silk.unread_copper == 0);
        }
    }
    for (const FileItemKind& k : kinds) {
        INFO(k.name);
        CHECK(sampled.count(std::string(k.name)) == 1);  // each kind in the list has a sample
    }
    CHECK(sampled.size() == kinds.size());  // and no kind is in the list two times
}

}  // namespace

TEST_CASE("each board item kind has a status, and the reader obeys it", "[item_kinds]") {
    check_samples(board_samples(), board_item_kinds(), in_board);
}

TEST_CASE("each footprint item kind has a status, and the reader obeys it", "[item_kinds]") {
    check_samples(footprint_samples(), footprint_item_kinds(), in_footprint);
}

TEST_CASE("item kind lookup is by the whole keyword", "[item_kinds]") {
    REQUIRE(board_item_kind("barcode"));
    CHECK(board_item_kind("barcode")->status == KindStatus::Noted);
    CHECK(board_item_kind("image")->status == KindStatus::NotCopper);
    CHECK(footprint_item_kind("pad")->status == KindStatus::Read);
    for (const char* bad : {"", "bar", "barcodes", "Barcode", "fp_line", "pad"}) CHECK_FALSE(board_item_kind(bad));
    for (const char* bad : {"", "fp_", "fp_lines", "gr_line", "target", "generated"}) CHECK_FALSE(footprint_item_kind(bad));
}

TEST_CASE("an unknown item kind gives a note with its name", "[item_kinds]") {
    Pcb p(false);
    p.raw("(net_chain (layer \"F.Cu\") (at 0 0))");
    p.raw("(net_chain (layer \"F.SilkS\"))");  // the kind is unknown: its layer does not help
    p.raw("(Segment (start 0 0) (end 1 0) (width 0.2) (layer \"F.Cu\"))");  // KiCad's keywords are lower case
    p.raw("(\"via\" (at 0 0))");  // a string is not a keyword
    p.raw("()");
    p.raw("(footprint \"L:F\" (layer \"F.Cu\") (at 0 0) (fp_blob (layer \"F.Cu\")) (target plus (at 0 0) (layer \"F.Cu\"))"
          " (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (new_field 1)))");
    const Board b = read_board(p.str());
    CHECK(has_note(b, "unknown item kind 'net_chain' not checked (2 times, first at line 3)"));
    CHECK(has_note(b, "unknown item kind 'Segment' not checked (at line 5)"));
    CHECK(has_note(b, "unknown item kind '' not checked (2 times, first at line 6)"));
    CHECK(has_note(b, "unknown item kind 'fp_blob' in a footprint not checked (at line 8)"));
    CHECK(has_note(b, "unknown item kind 'target' in a footprint not checked (at line 8)"));  // KiCad: only on the board
    CHECK(b.items_not_checked == 7);
    CHECK(b.pads.size() == 1);  // the remainder of the footprint is read
    CHECK(b.tracks.empty());
}

TEST_CASE("unknown item kinds are found in a file that several threads read", "[item_kinds]") {
    // Files of 4 MB and more use the parallel reader. The image is the bulk.
    const std::string image = "(image (at 0 0) (layer \"F.Cu\") (data \"" + std::string(std::size_t{5} << 20, 'A') + "\"))";
    const std::string tail = "(blob (layer \"F.Cu\"))";
    const Board small = read_board(Pcb(false).raw("(image (at 0 0))").raw(tail).raw(tail).str());
    const Board large = read_board(Pcb(false).raw(image).raw(tail).raw(tail).str());
    CHECK(small.notes == large.notes);
    CHECK(large.items_not_checked == 2);
}

TEST_CASE("barcodes, tables and dimensions on copper: layers of their parts", "[item_kinds]") {
    auto counted = [](const std::string& item) { return read_board(in_board(item)).items_not_checked; };
    CHECK(counted("(table (cells (table_cell \"a\")))") == 1);  // no layer: KiCad puts a table on F.Cu
    CHECK(counted("(barcode (at 0 0))") == 0);                    // and a barcode on User.Drawings
    CHECK(counted("(table (layer \"F.SilkS\") (cells (table_cell \"a\" (layer \"B.Cu\"))))") == 1);
    CHECK(counted("(dimension (type aligned) (layer \"F.SilkS\") (gr_text \"5\" (layer \"F.Cu\")))") == 1);
    CHECK(counted("(barcode (layer \"In7.Cu\"))") == 0);  // not a layer of this board
    CHECK(counted("(barcode (layer))") == 0);
    CHECK(counted("(barcode (layer (x)))") == 0);
    CHECK(counted("(barcode (text \"F.Cu\"))") == 0);  // a text, not a layer
}

TEST_CASE("cli: an unknown item kind keeps the board from being clean", "[item_kinds][cli]") {
    const Run r = check("kind_unknown.kicad_pcb", in_board("(blob (layer \"F.Cu\"))"), {"-v"});
    CHECK(r.rc == kExitIncomplete);
    CHECK_THAT(r.err, ContainsSubstring("note: unknown item kind 'blob' not checked (at line 3)"));
    CHECK_THAT(r.out, ContainsSubstring("0 violations\nnot checked yet: 1 items (the report's notes name their kinds; -v shows them)\n"));
    // The report has the note and the count, for each number of threads.
    const Run one = check("kind_unknown.kicad_pcb", in_board("(blob (layer \"F.Cu\"))"), {"--report", "-", "--threads", "1"});
    CHECK(one.rc == kExitIncomplete);
    CHECK_THAT(one.out, ContainsSubstring("\"items_not_checked\": 1"));
    CHECK_THAT(one.out, ContainsSubstring("\"unknown item kind 'blob' not checked (at line 3)\""));
    // In a footprint too.
    CHECK(check("kind_unknown_fp.kicad_pcb", in_footprint("(fp_blob (layer \"F.Cu\"))")).rc == kExitIncomplete);
    // A violation has priority over an incomplete check.
    Pcb bad(false);
    bad.segment(0, 0, 10, 0, 0.25, "F.Cu", "A").segment(0, 0.3, 10, 0.3, 0.25, "F.Cu", "B").raw("(blob)");
    CHECK(check("kind_unknown_bad.kicad_pcb", bad.str()).rc == kExitViolations);
}

TEST_CASE("cli: an item that is not checked on copper keeps the board from being clean", "[item_kinds][cli]") {
    auto each = [](const std::vector<Sample>& samples, std::string (*wrap)(const std::string&)) {
        for (const Sample& s : samples) {
            if (s.note.empty()) continue;
            INFO(s.kind);
            // Use the front for the incomplete check. Unmirrored back text is a violation.
            const Run copper = check("kind_copper.kicad_pcb", wrap(on_layer(s.text, "F.Cu")), {"-v"});
            CHECK(copper.rc == kExitIncomplete);
            CHECK_THAT(copper.err, ContainsSubstring("note: " + s.note));
            CHECK_THAT(copper.out, ContainsSubstring("not checked yet: 1 items"));
            if (s.layer_based) {
                const Run silk = check("kind_silk.kicad_pcb", wrap(on_layer(s.text, "B.SilkS")), {"-v"});
                CHECK(silk.rc == kExitClean);
                CHECK_THAT(silk.out, !ContainsSubstring("not checked yet"));
            }
            // A violation has priority: exit code 2, and the report still has the count.
            std::string text = wrap(on_layer(s.text, "B.Cu"));
            text.insert(text.rfind(')'), "(segment (start 0 0) (end 10 0) (width 0.25) (layer \"F.Cu\") (net \"A\"))"
                                         "(segment (start 0 0.3) (end 10 0.3) (width 0.25) (layer \"F.Cu\") (net \"B\"))");
            const Run both = check("kind_bad.kicad_pcb", text, {"--report", "-"});
            CHECK(both.rc == kExitViolations);
            CHECK_THAT(both.out, ContainsSubstring("\"items_not_checked\": 1"));
        }
    };
    each(board_samples(), in_board);
    each(footprint_samples(), in_footprint);
    const Run back = check("kind_back.kicad_pcb", in_board(R"((gr_text "X" (layer B.Cu)))"), {"--report", "-"});
    CHECK(back.rc == kExitViolations);
    CHECK_THAT(back.out, ContainsSubstring("nonmirrored_text_on_back_layer"));
    CHECK_THAT(back.out, ContainsSubstring("\"complete\": false"));
}

TEST_CASE("footprint layers use the parsed item", "[item_kinds]") {
    for (const char* body : {"(table (column_count 1))", "(barcode (layer F.Cu))", "(dimension (layer F.Cu))",
                             "(fp_text_box \"text (layer F.SilkS)\" (start 0 0) (end 1 1))"}) {
        INFO(body);
        const Run r = check("unread_footprint.kicad_pcb", in_footprint(body), {"--report", "-"});
        CHECK(r.rc == kExitIncomplete);
        CHECK_THAT(r.out, ContainsSubstring("\"items_not_checked\": 1"));
        CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
    }
    for (const char* layer : {"", "(layer  \"F.Cu\")", "(layer \t\"F.Cu\")", "(layers F.Mask)", "(layers B.Cu) (layer F.Cu)"}) {
        INFO(layer);
        const Board b = read_board(in_footprint(std::string("(fp_line (start 0 0) (end 1 0) ") + layer + ")"));
        REQUIRE(b.graphics.size() == 1);
        CHECK(b.graphics[0].layer == 0);
    }
    for (const char* layer : {"(layer \"F.SilkS\") ( layer F.Cu)", "(layer \"B.Fab\") (\nlayer F.Cu)",
                              "(layer \"User.9\") (\tlayers F.Mask F.Cu)"}) {
        INFO(layer);
        const Board b = read_board(in_footprint(std::string("(fp_line (start 0 0) (end 1 0) ") + layer + ")"));
        REQUIRE(b.graphics.size() == 1);
        CHECK(b.graphics[0].layer == 0);
    }
    // Skip a single user layer. A later field can still put the graphic on copper.
    for (const char* layer : {"User.9", "User.12"}) {
        const std::string line = std::string("(fp_line (start 0 0) (end 1 0) (layer \"") + layer + "\")";
        CHECK(read_board(in_footprint(line + ")")).graphics.empty());
        CHECK(read_board(in_footprint(line + " (layer F.Cu))")).graphics.size() == 1);
    }
    CHECK(read_board(in_board("(gr_line (start 0 0) (end 1 0) (layers F.Cu) (layer F.SilkS))")).graphics.empty());
}

TEST_CASE("graphics select the last copper layer in KiCad order before checking the stack", "[item_kinds]") {
    for (bool fp : {false, true}) {
        auto check_layer = [fp](int inner, const std::string& fields, int expected) {
            CAPTURE(fp, inner, fields, expected);
            std::string item = fp ? "(fp_line " : "(gr_line ";
            item += "(start 0 0) (end 1 0) " + fields + ")";
            if (fp) item = "(footprint \"L:F\" (layer F.Cu) (at 0 0) " + item + ")";
            const Board b = read_board(Pcb(false, inner).raw(item).str());
            if (fp && expected < 0) {
                CHECK(b.graphics.empty());
            } else {
                REQUIRE(b.graphics.size() == 1);
                CHECK(b.graphics[0].layer == expected);
                CHECK(b.graphics[0].disabled_layer.empty() == (expected >= 0));
            }
        };
        for (const char* fields : {"(layers *.Cu)", "(layers *In.Cu)", "(layers *In.Cu B.Cu F.Cu)"}) {
            check_layer(0, fields, -1);
            check_layer(2, fields, -1);
            check_layer(30, fields, 30);
        }
        for (int i = 1; i <= 14; ++i)
            check_layer(14, "(layers F&B.Cu Inner" + std::to_string(i) + ".Cu)", 15 - i);
        check_layer(2, "(layers Inner14.Cu F&B.Cu)", 1);
        check_layer(2, "(layers Inner1.Cu F&B.Cu)", -1);
        check_layer(2, "(layers Inner14.Cu In2.Cu)", 2);
        check_layer(2, "(layers In2.Cu In1.Cu B.Cu)", 2);
        check_layer(2, "(layers F&B.Cu F.Cu)", 3);
        check_layer(2, "(layers *.Cu) (layer F.Cu)", 0);
        check_layer(2, "(layers *.Cu) (layers B.Cu) (layers F.Mask)", 3);
    }
}

TEST_CASE("copper graphics and text: the forms of the layer", "[item_kinds]") {
    auto on_board = [](const std::string& item) { return read_board(in_board(item)).items_not_checked; };
    auto in_fp = [](const std::string& item) { return read_board(in_footprint(item)).items_not_checked; };
    // KiCad writes (layers ...) for copper with a solder mask opening.
    for (const char* l : {"(layers \"F.Cu\" \"F.Mask\")", "(layers \"F.Mask\" \"B.Cu\")", "(layers \"*.Cu\")", "(layers \"F&B.Cu\")",
                          "(layers F.Cu F.Mask)", "(layer F.Cu)", "(layer \"F.Cu\" knockout)"}) {
        INFO(l);
        const std::size_t count = std::string(l) == "(layers \"*.Cu\")" ? 0 : 1;
        CHECK(read_board(in_board(std::string("(gr_rect (start 0 0) (end 1 1) ") + l + ")")).graphics.size() == 1);
        CHECK(on_board(std::string("(gr_text \"x\" (at 0 0) ") + l + ")") == 1);
        CHECK(on_board(std::string("(barcode (at 0 0) ") + l + ")") == 1);
        CHECK(read_board(in_footprint(std::string("(fp_rect (start 0 0) (end 1 1) ") + l + ")")).graphics.size() == count);
        CHECK(in_fp(std::string("(fp_text user \"x\" (at 0 0) ") + l + ")") == 1);
        CHECK(in_fp(std::string("(property \"Reference\" \"R1\" (at 0 0) ") + l + ")") == 1);
    }
    for (const char* l : {"(layers \"F.Mask\" \"F.Paste\")", "(layers)", "(layer)", "(layers (x \"F.Cu\"))", "(layer \"In7.Cu\")"}) {
        INFO(l);
        CHECK(on_board(std::string("(gr_rect (start 0 0) (end 1 1) ") + l + ")") == 0);
        CHECK(in_fp(std::string("(fp_rect (start 0 0) (end 1 1) ") + l + ")") == 0);
        CHECK(in_fp(std::string("(fp_text user \"x\" (at 0 0) ") + l + ")") == 0);
    }
    // No layer: kicad-cli 10.0.9 tests graphics and board text on F.Cu, and footprint text not.
    CHECK(read_board(in_board("(gr_line (start 0 0) (end 1 0))")).graphics.size() == 1);
    CHECK(on_board("(gr_text \"x\" (at 0 0))") == 1);
    CHECK(read_board(in_footprint("(fp_line (start 0 0) (end 1 0))")).graphics.size() == 1);
    CHECK(in_fp("(fp_text user \"x\" (at 0 0))") == 0);
    // Hidden text: KiCad 10 shows and tests all board text; only a footprint's text can be hidden.
    CHECK(on_board("(gr_text \"x\" (at 0 0) (layer \"F.Cu\") (effects (hide yes)))") == 1);
    const Board hidden = read_board(in_footprint("(fp_text user \"x\" (at 0 0) (layer \"F.Cu\") (hide yes))"));
    CHECK(hidden.items_not_checked == 0);
    CHECK_FALSE(has_note(hidden, "not checked yet"));
    // Only the unread text counts.
    const Board many = read_board(in_footprint("(fp_line (start 0 0) (end 1 0) (layer \"F.Cu\")) (fp_line (start 0 0) (end 1 0) (layer \"B.Cu\"))"
                                               " (fp_text user \"x\" (at 0 0) (layer \"F.Cu\"))"));
    CHECK(many.items_not_checked == 1);
    CHECK(many.graphics.size() == 2);
    CHECK_FALSE(has_note(many, "footprint graphics on copper layers not checked yet (at line"));
    CHECK(has_note(many, "footprint text on copper layers not checked yet (at line"));
}

TEST_CASE("a layer name with escapes is the layer that KiCad reads", "[item_kinds]") {
    // KiCad 10.0.9 decodes a string before it looks up the layer (tests/kicad/escaped_layers).
    for (const char* name : {"B\\x2eCu", "B\\056Cu", "\\x42.Cu", "\\102.C\\165", "B.C\\u"}) {
        INFO(name);
        const std::string layer = std::string("(layer \"") + name + "\")";
        const bool copper = std::string(name) != "B.C\\u";  // no escape of KiCad: another name
        for (const std::string& item : {"(fp_text user \"x\" (at 0 0) " + layer + ")", "(property \"Value\" \"x\" (at 0 0) " + layer + ")",
                                        "(property \"Reference\" \"R1\" (at 0 0) " + layer + ")",
                                        "(fp_text_box \"x\" (start 0 0) (end 1 1) " + layer + ")"}) {
            INFO(item);
            const Board b = read_board(in_footprint(item));
            CHECK(b.items_not_checked == (copper ? 1 : 0));
            CHECK(has_note(b, "footprint text on copper layers not checked yet") == copper);
        }
        CHECK(read_board(in_board("(gr_text \"x\" (at 0 0) " + layer + ")")).items_not_checked == (copper ? 1 : 0));
        for (const Board& b : {read_board(in_board("(gr_line (start 0 0) (end 1 0) " + layer + ")")),
                               read_board(in_footprint("(fp_line (start 0 0) (end 1 0) " + layer + ")"))}) {
            REQUIRE(b.graphics.size() == (copper ? 1 : 0));
            if (copper) CHECK(b.graphics[0].layer == 1);
        }
        const std::string zone = "(zone (net \"A\") (layers \"F&B.Cu\") (uuid \"z\") (fill yes) (polygon (pts (xy 0 0) (xy 9 0) (xy 9 9)))"
                                 " (filled_polygon " + layer + " (pts (xy 0 0) (xy 9 0) (xy 9 9))))";
        for (const Board& b : {read_board(in_board(zone)), read_board(in_footprint(zone))}) {
            REQUIRE(b.zones.size() == 1);
            REQUIRE(b.zones[0].fills.size() == (copper ? 1 : 0));
            if (!copper) continue;
            CHECK(b.zones[0].fills[0].layer == 1);
            CHECK(b.zones[0].fills[0].poly.rings()[0].size() == 3);
        }
    }
    // Text on copper, spelled in this way, keeps the board from being clean.
    const Run r = check("escaped_text.kicad_pcb", in_footprint("(fp_text user \"x\" (at 0 0) (layer \"F\\x2eCu\"))"), {"--report", "-"});
    CHECK(r.rc == kExitIncomplete);
    CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
}

TEST_CASE("a zone fill's layer: other forms of the field, and none", "[item_kinds]") {
    auto fills = [](const std::string& layer, const std::string& of_zone = "(layer \"B.Cu\")") {
        return read_board(in_board("(zone (net \"A\") " + of_zone + " (uuid \"z\") (fill yes) (polygon (pts (xy 0 0) (xy 9 0) (xy 9 9)))"
                                   " (filled_polygon " + layer + " (pts (xy 0 0) (xy 9 0) (xy 9 9))))")).zones[0].fills;
    };
    for (const char* layer : {"(layer \"B.Cu\")", "(layer B.Cu)", "( layer \"B.Cu\")", "(\nlayer B.Cu)"}) {
        INFO(layer);
        REQUIRE(fills(layer).size() == 1);
        CHECK(fills(layer)[0].layer == 1);
    }
    // KiCad 5 wrote no layer: the fill is on the zone's (first) layer.
    REQUIRE(fills("").size() == 1);
    CHECK(fills("")[0].layer == 1);
    CHECK(fills("", "(layers \"F&B.Cu\")").at(0).layer == 0);
    CHECK(fills("", "(layer \"F.Mask\")").empty());
    CHECK(fills("(layer)").empty());
    CHECK(fills("(layer \"F.Mask\")").empty());
}

TEST_CASE("a scaled footprint is not checked, and it counts", "[item_kinds]") {
    const Board b = read_board(Pcb(false).raw("(footprint \"L:F\" (layer \"F.Cu\") (transform (translate 1 1) (scale 2 2))"
                                              " (fp_line (start 0 0) (end 1 0) (layer \"F.Cu\")) (fp_line (start 0 0) (end 1 0) (layer \"F.CrtYd\"))"
                                              " (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\")))").str());
    CHECK(b.items_not_checked == 2);  // the footprint, and its graphic on copper
    CHECK(b.unread_copper == 1);
    CHECK(b.pads.empty());
    CHECK(b.footprints.at(0).courtyard[0].empty());
}

TEST_CASE("KiCad 11 fields do not count an unknown parent twice", "[item_kinds][kicad11]") {
    for (const auto& text : {in_board("(future (custom_property k v))"), in_footprint("(future (custom_property k v))")}) {
        for (const Reads what : {reads::kAll, reads::kVias}) {
            const Board b = read_board(text, nullptr, 1, what);
            CHECK(b.items_not_checked == 1);
            CHECK(has_note(b, "unknown item kind 'future'"));
            CHECK_FALSE(has_note(b, "custom properties"));
        }
    }
}
