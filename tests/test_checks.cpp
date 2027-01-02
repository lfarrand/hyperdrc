// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// The table of checks, and --only and --skip: a selected type gives the findings of a full run,
// and the reader skips what no selected check reads.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/checks.hpp"
#include "hd/cli.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/json.hpp"
#include "hd/report.hpp"
#include "hd/sexpr.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;

namespace {
struct Run {
    int rc;
    std::string out, err;
};
Run run(std::vector<std::string> args) {
    std::ostringstream o, e;
    int rc = run_cli(args, o, e);
    return {rc, o.str(), e.str()};
}

// Types as text: two equal literals can have different addresses.
std::vector<std::string> names(const std::vector<const char*>& types) { return {types.begin(), types.end()}; }

// The findings of one type in a report, as written (one line each). The last one has no comma.
std::vector<std::string> findings(const std::string& report, const std::string& type) {
    std::vector<std::string> out;
    const std::string start = "    {\"type\": \"" + type + "\", ";
    std::istringstream in(report);
    for (std::string line; std::getline(in, line);) {
        if (line.rfind(start, 0) != 0) continue;
        if (line.back() == ',') line.pop_back();
        out.push_back(line);
    }
    return out;
}

// Every type alone gives the findings of that type in the full run. Returns the types that the
// full run found.
std::set<std::string> same_alone(const fs::path& board, std::vector<std::string> options) {
    INFO(board.string());
    std::vector<std::string> args = {"--input", board.string(), "--report", "-", "--threads", "2"};
    args.insert(args.end(), options.begin(), options.end());
    const Run full = run(args);
    REQUIRE(full.rc != kExitError);
    REQUIRE(full.rc != kExitUsage);
    std::set<std::string> found;
    for (const Check& c : all_checks()) {
        INFO(c.type);
        std::vector<std::string> alone = args;
        alone.insert(alone.end(), {"--only", c.type});
        const Run r = run(alone);
        const auto want = findings(full.out, c.type);
        CHECK(findings(r.out, c.type) == want);
        // The JSON list includes exclusions. Only active findings cause exit 2.
        const bool active = std::any_of(want.begin(), want.end(), [](const std::string& row) {
            return !parse_json(row).get("excluded");
        });
        // An ambiguous path takes precedence over active findings.
        const bool ambiguous = r.out.find("\"ambiguous_paths\": true") != std::string::npos;
        CHECK(r.rc == (active && !ambiguous ? kExitViolations : kExitIncomplete));
        for (const Check& other : all_checks())
            if (std::strcmp(other.type, c.type) != 0) CHECK(findings(r.out, other.type).empty());
        if (!want.empty()) found.insert(c.type);
        std::vector<std::string> skip = args;
        skip.insert(skip.end(), {"--skip", c.type});
        const Run rest = run(skip);
        REQUIRE(rest.rc != kExitError);
        REQUIRE(rest.rc != kExitUsage);
        for (const Check& other : all_checks()) {
            const auto expected = std::strcmp(other.type, c.type) ? findings(full.out, other.type) : std::vector<std::string>{};
            CHECK(findings(rest.out, other.type) == expected);
        }
    }
    return found;
}

// A board with one or more items of each kind, and findings of most types.
std::string full_board() {
    Pcb p(true, 1);
    p.edge_rect(0, 0, 40, 30);
    p.segment(5, 5, 15, 5, 0.1, "F.Cu", "GND", "t1").segment(5, 5.2, 15, 5.2, 0.2, "F.Cu", "+5V", "t2");  // clearance, width
    p.segment(5, 2, 10, 2, 0.2, "F.Cu", "GND", "a1").segment(10, 2, 8, 3, 0.2, "F.Cu", "GND", "a2");        // acute track angle
    p.segment(20, 5, 24, 9, 0.2, "F.Cu", "GND", "x1").segment(20, 9, 24, 5, 0.2, "F.Cu", "+5V", "x2");    // crossing
    p.segment(0.2, 12, 0.2, 20, 0.2, "B.Cu", "SIG", "edge");                                              // edge clearance
    p.arc(5, 10, 6, 11, 7, 10, 0.2, "F.Cu", "SIG");
    p.via(10, 15, 0.5, 0.4, "GND").via(10.6, 15, 0.5, 0.4, "GND");  // hole to hole, sizes
    p.via(14, 15, 0.6, 0.3, "GND").via(14, 15, 0.6, 0.3, "GND");    // co-located
    p.via(17, 15, 0.3, 0.05, "GND", "F.Cu", "In1.Cu", "micro");
    p.via(20, 15, 1.0, 0.5, "+5V").segment(19, 15.62, 21, 15.62, 0.2, "F.Cu", "SIG", "near");
    p.raw("(footprint \"L:U1\" (layer \"F.Cu\") (uuid \"fp1\") (at 30 15) (property \"Reference\" \"U1\" (at 0 0) (layer \"F.Cu\"))"
          " (fp_rect (start -3 -3) (end 3 3) (stroke (width 0.05)) (layer \"F.CrtYd\") (uuid \"cy\"))"
          " (fp_line (start -1 -2) (end 1 -2) (stroke (width 0.2)) (layer \"F.Cu\") (uuid \"cug\"))"
          " (fp_circle (center 0 2.5) (end 0.2 2.5) (stroke (width 0.05)) (layer \"Edge.Cuts\") (uuid \"cut\"))"
          " (fp_text user \"T\" (at 0 0) (layer \"F.Cu\") (uuid \"cut2\"))"
          " (pad \"1\" thru_hole circle (at 0 0) (size 0.6 0.6) (drill 0.5) (layers \"*.Cu\") (net 1 \"GND\") (uuid \"p1\"))"
          " (pad \"2\" smd rect (at 0.6 0) (size 0.6 0.6) (layers \"F.Cu\") (net 2 \"+5V\") (uuid \"p2\"))"
          " (zone (net 0) (net_name \"\") (layer \"F.Cu\") (uuid \"fz\") (name \"in\") (keepout (tracks allowed) (vias not_allowed)"
          " (pads allowed) (copperpour allowed) (footprints allowed)) (polygon (pts (xy 33 20) (xy 34 20) (xy 34 21)))))");
    p.raw("(zone (net 3) (net_name \"SIG\") (layer \"F.Cu\") (uuid \"pour\") (connect_pads (clearance 0.2)) (fill yes)"
          " (polygon (pts (xy 5 20) (xy 15 20) (xy 15 25) (xy 5 25)))"
          " (filled_polygon (layer \"F.Cu\") (pts (xy 5 20) (xy 15 20) (xy 15 25) (xy 5 25))))");
    p.segment(4, 26, 16, 26, 1.9, "F.Cu", "GND", "overpour").via(8, 22, 0.6, 0.3, "GND");
    p.raw("(zone (net 0) (net_name \"\") (layers \"F.Cu\" \"B.Cu\") (uuid \"keep\") (name \"k\") (keepout (tracks not_allowed)"
          " (vias not_allowed) (pads allowed) (copperpour not_allowed) (footprints not_allowed))"
          " (polygon (pts (xy 26 12) (xy 28 12) (xy 28 18) (xy 26 18))))");
    p.segment(25, 13, 27.5, 13, 0.2, "B.Cu", "SIG", "barred");
    p.raw("(gr_text \"copper\" (at 35 25) (layer \"F.Cu\") (uuid \"txt\"))");
    p.raw("(gr_line (start 35 26) (end 36 26) (stroke (width 0.2)) (layer \"B.Cu\") (uuid \"cl\"))");
    p.raw(R"((gr_text "front" (at 35 27) (layer "F.SilkS") (effects (font (size 0.5 0.5) (thickness 0.05)) (justify mirror))))");
    p.raw(R"((gr_text "back" (at 35 28) (layer "B.SilkS")))");
    // KiCad checks mirroring only on enabled layers.
    std::string text = p.str();
    text.insert(text.find("(25 \"Edge.Cuts\""), "(5 F.SilkS user) (7 B.SilkS user) ");
    return text;
}

const char* const kSizes[] = {"--min-track-width-um", "150", "--min-via-diameter-um", "550", "--min-drill-um", "350", "--min-annular-um", "100"};
}  // namespace

TEST_CASE("the table of checks is in order and covers every item kind", "[checks]") {
    const auto& t = all_checks();
    REQUIRE(t.size() > 1);
    for (std::size_t i = 1; i < t.size(); ++i) {
        INFO(t[i].type);
        CHECK(std::string(t[i - 1].type) < t[i].type);  // alphabetical, each type once
    }
    for (const Check& c : t) {
        INFO(c.type);
        CHECK(c.reads != 0);
        CHECK((c.reads & ~reads::kAll) == 0);
        // Findings name nets, and custom rules look at nets: these come from all of the net items.
        CHECK((c.reads & reads::kNetItems) == reads::kNetItems);
    }
    CHECK(CheckSet::all().reads() == reads::kAll);  // a full run reads everything; no kind is unused
}

TEST_CASE("cli: track width uses the net that a pad gives a track through copper graphics", "[checks][cli]") {
    Pcb p(false);
    p.raw(R"((footprint "L:F" (layer "F.Cu") (at 0 0)
               (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net "A") (uuid "p"))))");
    p.raw(R"((gr_line (start 0 0) (end 3 0) (stroke (width 0.2) (type solid)) (layer "F.Cu") (net "B") (uuid "g")))");
    p.segment(3, 0, 5, 0, 0.2, "F.Cu", "C", "track");
    auto in = hd::test::write_tmp("graphic_width.kicad_pcb", p.str());
    auto dru = hd::test::write_tmp("graphic_width.kicad_dru",
                                   R"((version 1) (rule wide (condition "A.NetName == 'A'") (constraint track_width (min 0.3mm))))");
    const Run full = run({"--input", in.string(), "--no-project", "--report", "-"});
    const Run width = run({"--input", in.string(), "--no-project", "--report", "-", "--only", "track_width"});
    const Run kept = run({"--input", in.string(), "--no-project", "--report", "-", "--only", "track_width", "--keep-nets"});
    fs::remove(dru);
    REQUIRE(findings(full.out, vt::kTrackWidth).size() == 1);
    CHECK(width.rc == kExitViolations);
    CHECK(findings(width.out, vt::kTrackWidth) == findings(full.out, vt::kTrackWidth));
    CHECK(kept.rc == kExitIncomplete);
    CHECK(findings(kept.out, vt::kTrackWidth).empty());
}

TEST_CASE("a selection of checks", "[checks]") {
    CheckSet s = CheckSet::none();
    CHECK(s.empty());
    CHECK(s.reads() == 0);
    CHECK_FALSE(s.add("no_such_type"));
    CHECK_FALSE(s.remove("no_such_type"));
    CHECK_FALSE(s.has("no_such_type"));
    CHECK(s.empty());
    CHECK(s.add(vt::kTrackWidth));
    CHECK(s.has("track_width"));
    CHECK_FALSE(s.has(vt::kClearance));
    CHECK(s.any({vt::kClearance, vt::kTrackWidth}));
    CHECK_FALSE(s.any({vt::kClearance, vt::kCreepage}));
    CHECK_FALSE(s.any({}));
    CHECK(s.reads() == reads::kNetItems);
    CHECK(names(s.types()) == std::vector<std::string>{vt::kTrackWidth});
    CHECK(s.types(false).size() == all_checks().size() - 1);
    CHECK(s.remove(vt::kTrackWidth));
    CHECK(s.empty());
    CHECK(CheckSet::all().types(false).empty());
}

TEST_CASE("the reader skips the item kinds that are not asked for", "[checks]") {
    const std::string text = full_board();
    // The same board as a large file, which is read on several threads.
    std::string large = text;
    large.insert(large.rfind(')'), "(generated \"" + std::string(std::size_t{5} << 20, 'x') + "\")");
    for (const std::string* t : std::initializer_list<const std::string*>{&text, &large}) {
        INFO(t->size());
        const Board all = read_board(*t);
        CHECK(all.read == reads::kAll);
        REQUIRE((!all.tracks.empty() && !all.vias.empty() && !all.pads.empty() && !all.edges.empty()));
        REQUIRE(all.zones.size() == 3);
        REQUIRE(all.footprints.size() == 1);
        REQUIRE(all.footprints[0].courtyard[0].size() == 1);
        REQUIRE(all.unread_copper == 0);
        REQUIRE(all.copper_texts == 3);
        REQUIRE(all.graphics.size() == 2);
        REQUIRE_FALSE(all.texts.empty());
        auto fills = [](const Board& b) {
            std::size_t n = 0;
            for (const Zone& z : b.zones) n += z.fills.size();
            return n;
        };
        REQUIRE(fills(all) == 1);
        for (int k = 0; (Reads{1} << k) <= reads::kAll; ++k) {
            const Reads kind = Reads{1} << k;
            for (const Reads what : {kind, reads::kAll & ~kind}) {
                INFO("kind " << k << (what == kind ? " alone" : " left out"));
                const Board b = read_board(*t, nullptr, 0, what);
                CHECK(b.read == what);
                auto count = [&](Reads r, std::size_t n) { return what & r ? n : std::size_t{0}; };
                CHECK(b.tracks.size() == count(reads::kTracks, all.tracks.size()));
                CHECK(b.vias.size() == count(reads::kVias, all.vias.size()));
                CHECK(b.pads.size() == count(reads::kPads, all.pads.size()));
                CHECK(b.edges.size() == count(reads::kOutline, all.edges.size()));
                CHECK(b.zones.size() == count(reads::kZones | reads::kZoneFills, 3));
                CHECK(fills(b) == count(reads::kZoneFills, 1));
                CHECK(b.unread_copper == 0);
                CHECK(b.copper_texts == count(reads::kText, all.copper_texts));
                CHECK(b.texts.size() == count(reads::kText, all.texts.size()));
                CHECK(b.graphics.size() == count(reads::kCopperGraphics, all.graphics.size()));
                CHECK(b.copper_layers == all.copper_layers);
                if (b.footprints.empty()) continue;
                CHECK(b.footprints[0].reference == "U1");
                CHECK(b.footprints[0].courtyard[0].size() == count(reads::kCourtyards, 1));
            }
        }
        CHECK(read_board(*t, nullptr, 0, reads::kTracks | reads::kVias).footprints.empty());
    }
}

TEST_CASE("a quote inside a skipped atom does not hide the items after it", "[checks]") {
    // A quote starts a string only at the start of a token (KiCad's lexer). A scan that takes the
    // one in ab"c for a string goes past the segment, up to the next quote.
    Pcb p;
    p.raw("(gr_line ab\"c (start 0 1) (end 1 1) (layer F.Cu))").segment(0, 0, 10, 0, 0.1, "F.Cu", "GND", "after");
    p.raw("(gr_line (start 0 2) (end 1 2) (layer \"F.Cu\"))");
    p.raw("(gr_line \"a(\"b\"c (start 0 3) (end 1 3) (layer \"F.Cu\"))").segment(0, 5, 10, 5, 0.1, "F.Cu", "GND", "last");
    std::string large = p.str();  // and on the path for large files
    large.insert(large.rfind(')'), "(generated \"" + std::string(std::size_t{5} << 20, 'x') + "\")");
    for (const std::string& t : {p.str(), large})
        for (const Reads what : {reads::kAll, reads::kNetItems, reads::kTracks}) {
            INFO(t.size() << " bytes, reads " << what);
            const Board b = read_board(t, nullptr, 0, what);
            REQUIRE(b.tracks.size() == 2);
            CHECK(b.tracks[0].uuid == "after");
            CHECK(b.tracks[1].uuid == "last");
        }
}

TEST_CASE("a quote inside a footprint graphic atom does not hide a later copper layer", "[checks]") {
    // Regression for fuzz_board crash-3a395e2f: keep_in_footprint must match scan::starts_string
    // so an unquoted atom containing '"' (like GND") does not swallow a later (layer "F.Cu").
    Pcb p;
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND", "t1");
    p.raw(R"((footprint "L:U" (layer "F.Cu") (at 0 0)
        (fp_line (start 0 0.25) (end 10 0.25) (stroke (width 0.2))
            (layer "F.CrtYd" "" GND") (layer "F.Cu"))
        (fp_line (start 0 2) (end 10 2) (stroke (width 0.2))
            (layer "F.CrtYd") ("layer" "F.Cu"))))");
    const std::string text = p.str();
    const Board full = read_board(text);
    REQUIRE(full.graphics.size() == 2);
    const Board partial = read_board(text, nullptr, 0, reads::kNetItems | reads::kZoneFills | reads::kText);
    CHECK(partial.graphics.size() == 2);
    DrcOptions o;
    o.threads = 1;
    const DrcResult rf = run_drc(full, Rules{}, o);
    o.checks = CheckSet::none();
    o.checks.add(vt::kClearance);
    const DrcResult rp = run_drc(partial, Rules{}, o);
    std::vector<std::string> want, got;
    for (const auto& v : rf.violations)
        if (std::string_view(v.type) == vt::kClearance) want.push_back(describe(full, v));
    for (const auto& v : rp.violations) got.push_back(describe(partial, v));
    REQUIRE_FALSE(want.empty());
    CHECK(got == want);
}

TEST_CASE("missing outline marker uses the displayed text including an empty marker", "[checks][outline]") {
    Rules rules;
    rules.text_variables["LABEL"] = "AA";
    rules.text_variables["WHEN"] = "${CURRENT_DATE}";
    auto marker = [&](const std::string& value, bool complete = true) {
        Pcb p;
        p.raw("(gr_text \"" + value + R"(" (at 12 14) (layer "F.Fab")
             (effects (font (size 1 1) (thickness 0.15)) (justify left top))))");
        const auto result = run_drc(read_board(p.bare()), rules);
        CHECK(result.outline_not_checked.empty() == complete);
        for (const auto& v : result.violations)
            if (v.type == vt::kInvalidOutline) return v.pos;
        FAIL("missing outline finding absent");
        return Vec{};
    };
    // KiCad 10.0.9 GetBoundingBox().Centre(), in nm.
    for (const auto* text : {"${DRC_WARNING}", "${DRC_ERROR msg}", ""}) {
        CAPTURE(text);
        const Vec p = marker(text);
        CHECK(p.x == 12225000);
        CHECK(p.y == 14186750);
    }
    const Vec label = marker("${LABEL}");
    CHECK(label.x == 12982143);
    CHECK(label.y == 14601750);
    CHECK(marker("${LAYER}").x == 14125000);
    CHECK(marker("${BOGUS}").x == 15791667);
    CHECK(marker("x${DRC_WARNING}").x == 12529762);
    CHECK(marker("~{ABC}").x == 13553571);
    CHECK(marker("~{ABC}").y == 14722583);
    CHECK(marker("a^{2}").y == 14634950);
    CHECK(marker("a_{2}").x == 12978333);
    CHECK(marker("a_{2}").y == 14601750);
    CHECK(marker("A\\nB").x == 12625000);
    CHECK(marker("A\\nB").y == 15406722);
    CHECK(marker("A\\n~{X}").y == 15406722);
    CHECK(marker("~{}").y == 14224250);
    for (const auto* text : {"${WHEN}", "~{ABC", "a^{b_{2}}", "@{1+1}", "Ω"}) {
        CAPTURE(text);
        marker(text, false);
    }
}

TEST_CASE("Margin is checked separately from the outline in a selected edge run", "[checks][edge]") {
    Pcb p;
    p.edge_rect(0, 0, 30, 30);
    p.raw(R"((gr_line (start 2 0.1) (end 10 0.1) (stroke (width 0.4)) (layer "Margin"))
           (footprint "T" (layer "F.Cu") (at 15 10 90)
             (fp_line (start 0 0) (end 0 5) (stroke (width 0.6)) (layer "Margin"))))");
    p.via(5, 0.5, 0.6, 0.3, "GND");
    p.segment(16, 10.6, 18, 10.6, 0.2, "F.Cu", "GND");
    Rules rules;
    rules.edge_clearance = 300000;
    DrcOptions only;
    only.checks = CheckSet::none();
    only.checks.add(vt::kEdgeClearance);
    for (auto mask : {reads::kAll, only.checks.reads()}) {
        const Board b = read_board(p.str(), nullptr, 0, mask);
        CHECK(b.outline.size() == 1);
        CHECK(b.edge_items == 1);
        REQUIRE(b.edges.size() == 6);
        CHECK(b.edges[4].margin_layer >= 0);
        CHECK(b.edges[5].footprint == 0);
        auto result = run_drc(b, rules, mask == reads::kAll ? DrcOptions{} : only);
        std::vector<double> gaps;
        for (const auto& v : result.violations) {
            CHECK(v.type != vt::kInvalidOutline);
            if (v.type == vt::kEdgeClearance) gaps.push_back(v.actual);
        }
        std::sort(gaps.begin(), gaps.end());
        CHECK(gaps == std::vector<double>{0, 200000, 200000});
    }
    Pcb margin;
    margin.raw(R"((gr_curve (pts (xy 10 10) (xy 11 10) (xy 12 10) (xy 13 10))
                    (stroke (width 0.5)) (layer "Margin")))");
    const auto b = read_board(margin.bare());
    REQUIRE(b.edges.size() == 1);
    CHECK(b.edges[0].a.x == 10000000);
    CHECK(b.edges[0].b.x == 13000000);
    CHECK(b.outline.empty());
}

TEST_CASE("missing outline marker uses the dimension label and extension lines", "[checks][outline]") {
    const Board b = load_board(fs::path(HD_TEST_KICAD) / "outline_dimension.kicad_pcb");
    const auto result = run_drc(b, Rules{});
    CHECK(result.outline_not_checked.empty());
    const auto marker = std::ranges::find(result.violations, vt::kInvalidOutline, &Violation::type);
    REQUIRE(marker != result.violations.end());
    CHECK(marker->pos.x == 76500000);
    CHECK(marker->pos.y == 35275875);
    const auto text = std::ranges::find(result.violations, vt::kTextOnEdge, &Violation::type);
    REQUIRE(text != result.violations.end());
    CHECK(text->pos.x == 75000000);
    CHECK(text->pos.y == 35000000);

    const auto above = load_board(fs::path(HD_TEST_KICAD) / "outline_dimension_above.kicad_pcb");
    REQUIRE(above.texts.size() == 1);
    CHECK(above.texts.front().value == "3 (mm)");
    REQUIRE(above.edge_texts.size() == 1);
    CHECK(above.edge_texts.front().text == above.texts.front().value);
    const auto other = run_drc(above, Rules{});
    CHECK(other.outline_not_checked.empty());
    const auto upper = std::ranges::find(other.violations, vt::kInvalidOutline, &Violation::type);
    REQUIRE(upper != other.violations.end());
    CHECK(upper->pos.x == 76500000);
    CHECK(upper->pos.y == 33275875);

    // The reader accepts fractional numbers. Precision truncates to zero,
    // so the only zero in the label is the integer part.
    const auto fractional = read_board(R"((kicad_pcb (version 20241229)
        (dimension (type aligned) (layer "Edge.Cuts") (pts (xy 0 0) (xy 0.1 0))
          (format (units 2) (precision 0.5) (suppress_zeroes yes))
          (gr_text "0" (at 0 0) (layer "Edge.Cuts")))))");
    REQUIRE(fractional.edge_texts.size() == 1);
    CHECK(fractional.edge_texts.front().text == "0 mm");
}

TEST_CASE("the missing outline marker includes the aligned dimension label", "[checks][outline]") {
    const auto board = load_board(fs::path(HD_TEST_KICAD) / "outline_dimension_label.kicad_pcb");
    REQUIRE(board.texts.size() == 1);
    CHECK(board.texts[0].value == "3.0000 mm");
    const auto result = run_drc(board, Rules{});
    CHECK(result.outline_not_checked.empty());
    const auto it = std::find_if(result.violations.begin(), result.violations.end(),
                                 [](const Violation& v) { return v.type == vt::kInvalidOutline; });
    REQUIRE(it != result.violations.end());
    CHECK(it->pos.x == 6500000);
    CHECK(it->pos.y == 5275875);
}

TEST_CASE("missing outline marker bounds text boxes, tables, and interior dimensions", "[checks][outline]") {
    const std::string hdr = "(kicad_pcb (version 20240108) (layers (0 \"F.Cu\" signal) (37 \"F.SilkS\" user) (44 \"Edge.Cuts\" user)) ";
    DrcOptions o;
    o.threads = 1;
    // Text box + interior dimension inside a larger track span: complete.
    const Board b_in = read_board(
        hdr +
        R"((segment (start 0 0) (end 50 50) (width 0.2) (layer "F.Cu") (net 0))
           (gr_text_box "b" (start 5 5) (end 10 8) (layer "F.SilkS") (uuid "11111111-1111-1111-1111-111111111111")
             (effects (font (size 1 1) (thickness 0.15))) (stroke (width 0.1) (type solid)))
           (dimension (type aligned) (layer "F.SilkS") (uuid "33333333-3333-3333-3333-333333333333")
             (pts (xy 20 20) (xy 23 20)) (height 1) (format (prefix "") (suffix "") (units 2) (units_format 1) (precision 4))
             (style (thickness 0.1) (arrow_length 1) (extension_height 0.5) (extension_offset 0.5))
             (gr_text "3" (at 20 19 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15)))))
           ))");
    const DrcResult res_in = run_drc(b_in, Rules{}, o);
    CHECK(res_in.outline_not_checked.empty());
    CHECK(std::any_of(res_in.violations.begin(), res_in.violations.end(),
                      [](const Violation& v) { return std::string_view(v.type) == vt::kInvalidOutline; }));

    // A lone dimension whose extent may set the board box still fails closed.
    const Board b_out = read_board(
        hdr +
        R"((dimension (type aligned) (layer "F.SilkS") (uuid "44444444-4444-4444-4444-444444444444")
             (pts (xy 20 20) (xy 23 20)) (height 1) (format (prefix "") (suffix "") (units 2) (units_format 1) (precision 4))
             (style (thickness 0.1) (arrow_length 1) (extension_height 0.5) (extension_offset 0.5))
             (gr_text "3" (at 20 19 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15)))))
           ))");
    const DrcResult res_out = run_drc(b_out, Rules{}, o);
    CHECK_FALSE(res_out.outline_not_checked.empty());
}

TEST_CASE("a rotated zero-height fp_rect leaves the copper check complete", "[checks][graphic]") {
    Pcb p;
    p.raw(R"((gr_rect (start 0 0) (end 80 60) (stroke (width 0.05)) (fill no) (layer "Edge.Cuts")))");
    p.raw(R"((footprint "fuzz:T" (layer "F.Cu") (at 45 5 30)
        (net_tie_pad_groups "1,2")
        (fp_rect (start 1.15 -1.2) (end -1.8 -1.2) (stroke (width 0.1) (type solid)) (fill no) (layer "B.Cu") (uuid "22222222-2222-2222-2222-222222222222"))
        (pad "1" smd circle (at -1.5 0 30) (size 0.7 0.7) (layers "F.Cu" "F.Mask"))
        (pad "2" thru_hole rect (at 0.1 0 30) (size 0.7 0.7) (drill 0.25) (layers "*.Cu" "*.Mask"))))");
    const Board b = read_board(p.str());
    CHECK(b.unread_copper == 0);
    CHECK(b.graphics.empty());
    CHECK(b.net_tie_copper.empty());
    REQUIRE(b.footprints.size() == 1);
    CHECK_FALSE(b.footprints[0].tie_unread);
    CHECK(b.items_not_checked == 0);
}
TEST_CASE("the checker refuses a board that was read without what a check needs", "[checks]") {
    DrcOptions o;
    o.threads = 1;
    const std::string text = full_board();
    const Board partial = read_board(text, nullptr, 0, reads::kNetItems);
    CHECK_THROWS_AS(run_drc(partial, Rules{}, o), std::logic_error);
    o.checks = CheckSet::none();
    o.checks.add(vt::kHoleToHole);
    const DrcResult r = run_drc(partial, Rules{}, o);
    CHECK_FALSE(r.violations.empty());
    CHECK(names(r.checks.types()) == std::vector<std::string>{vt::kHoleToHole});
    // A courtyard condition needs the courtyards, whatever the check.
    Rules rules;
    rules.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1)\n(rule c (condition \"A.intersectsCourtyard('U1')\") (constraint hole_to_hole (min 1mm)))\n", {{"F.Cu"}, {"In1.Cu"}, {"B.Cu"}}));
    CHECK_THROWS_AS(run_drc(partial, rules, o), std::logic_error);
    CHECK_NOTHROW(run_drc(read_board(text, nullptr, 0, reads::kNetItems | reads::kCourtyards), rules, o));
}

TEST_CASE("what the conditions of a rule file read", "[checks]") {
    auto of = [](const std::string& condition) {
        // Without layer names, as the command line calls it before it reads the board.
        return rule_reads(parse_rule_file("(version 1)\n(rule r (layer \"Top\") (condition \"" + condition + "\") (constraint clearance (min 1mm)))\n", {}));
    };
    CHECK(of("A.fromTo('U1-1', 'J1-1')") == (reads::kNetItems | reads::kText));
    CHECK(of("A.NetName == 'GND'") == 0);
    const auto zone_reads = [](const std::string& type) {
        return rule_reads(parse_rule_file("(version 1) (rule r (condition \"A.intersectsKeepout('x')\") (constraint " +
                                          type + " (min 1mm)))", {}));
    };
    CHECK(zone_reads("creepage") == (reads::kOutline | reads::kText));
    CHECK(zone_reads("edge_clearance") == reads::kOutline);
    CHECK(of("A.intersectsArea('x') || A.enclosedByArea('y') || A.insideArea('z')") == 0);
    for (const char* f : {"intersectsCourtyard", "insideCourtyard", "intersectsFrontCourtyard", "INTERSECTSBACKCOURTYARD"})
        CHECK(of("A.Type == 'Via' && B." + std::string(f) + "('U1')") == reads::kCourtyards);
    CHECK(rule_reads(parse_rule_file("(version 1)\n(rule r (constraint clearance (min 1mm)))\n", {})) == 0);
    CHECK(rule_reads(parse_rule_file("(rule", {})) == 0);
}

TEST_CASE("cli: each type alone gives the findings of a full run", "[checks][cli]") {
    auto in = hd::test::write_tmp("checks_full.kicad_pcb", full_board());
    auto dru = hd::test::write_tmp("checks_full.kicad_dru",
                                   "(version 1)\n(rule cr (condition \"A.NetName == 'GND'\") (constraint creepage (min 0.4mm)))\n"
                                   "(rule yard (condition \"A.intersectsCourtyard('U1')\") (constraint annular_width (min 0.2mm)))\n"
                                   "(rule both (condition \"A.NetName == 'SIG'\") (constraint clearance (min 0.25mm)) (constraint creepage (min 0.3mm)))\n"
                                   "(rule ang (constraint track_angle (min 90)))\n"
                                   "(rule len (constraint track_segment_length (max 5mm)))\n");
    std::vector<std::string> opts(std::begin(kSizes), std::end(kSizes));
    opts.push_back("--no-project");
    auto found = same_alone(in, opts);
    opts.insert(opts.end(), {"--all-track-errors", "--keep-nets", "--creepage-kicad"});
    found.merge(same_alone(in, opts));  // with --keep-nets, tracks of two nets can cross
    // These checks need project settings, selected paths, differential pairs, courtyards, machining,
    // assertions, disabled layers, outline faults, padstacks, footprint faults, schematic parity or thermal pads.
    for (const char* fixture : {"tuning", "lengths", "skews", "diff_pairs", "via_counts", "thermals", "via_types",
                                "courtyards", "post_machining", "via_centre", "assertions", "disabled_layer",
                                "outline_faults", "outline_none", "padstacks", "footprint_faults",
                                "slivers", "connection_width", "zones_intersect",
                                "text_variables", "physical", "disallow_drawings", "silk", "mask"})
        found.merge(same_alone(fs::path(HD_TEST_KICAD) / (std::string(fixture) + ".kicad_pcb"), {}));
    const fs::path sp_pcb = hd::test::write_tmp(
        "checks_parity.kicad_pcb",
        "(kicad_pcb (version 20260206) (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal))\n"
        " (footprint \"Lib:Wrong\" (layer \"F.Cu\") (uuid \"fp1\") (at 10 5)\n"
        "  (property \"Reference\" \"R1\" (at 0 0) (layer \"F.SilkS\"))\n"
        "  (property \"Value\" \"20k\" (at 0 0) (layer \"F.Fab\"))\n"
        "  (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net \"/WRONG\")))\n"
        " (footprint \"Lib:R\" (layer \"F.Cu\") (uuid \"fp2\") (at 20 5)\n"
        "  (property \"Reference\" \"R1\" (at 0 0) (layer \"F.SilkS\"))\n"
        "  (property \"Value\" \"10k\" (at 0 0) (layer \"F.Fab\"))\n"
        "  (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net \"/A\")))\n"
        " (footprint \"Lib:R\" (layer \"F.Cu\") (uuid \"fp3\") (at 30 5)\n"
        "  (property \"Reference\" \"R3\" (at 0 0) (layer \"F.SilkS\"))\n"
        "  (property \"Value\" \"10k\" (at 0 0) (layer \"F.Fab\"))\n"
        "  (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net \"/A\")))\n"
        " (gr_rect (start 0 0) (end 40 20) (fill no) (layer \"Edge.Cuts\")))\n");
    const fs::path sp_pro = hd::test::write_tmp(
        "checks_parity.kicad_pro",
        R"({"board":{"design_settings":{"rule_severities":{"footprint_filters_mismatch":"warning"}}}})");
    const fs::path sp_net = hd::test::write_tmp(
        "checks_parity.net",
        "(export (version \"E\")\n"
        " (components\n"
        "  (comp (ref \"R1\") (value \"10k\") (footprint \"Lib:R\") (fields (field (name \"MPN\") \"A\")) (libsource (lib \"L\") (part \"R1\")))\n"
        "  (comp (ref \"R2\") (value \"10k\") (footprint \"Lib:R\") (libsource (lib \"L\") (part \"R2\"))))\n"
        " (libparts\n"
        "  (libpart (lib \"L\") (part \"R1\") (footprints (fp \"R_*\")))\n"
        "  (libpart (lib \"L\") (part \"R2\") (footprints (fp \"R_*\"))))\n"
        " (nets (net (code \"1\") (name \"/A\") (node (ref \"R1\") (pin \"1\")))))\n");
    found.merge(same_alone(sp_pcb, {"--project", sp_pro.string(), "--netlist", sp_net.string()}));
    fs::remove(sp_pcb);
    fs::remove(sp_pro);
    fs::remove(sp_net);
    for (const Check& c : all_checks()) {
        INFO(c.type);
        CHECK(found.count(c.type) == 1);
    }
    fs::remove(dru);
}

// The boards that are compared with KiCad, in two parts so that ctest can run them side by side.
static void fixture_boards(bool creepage) {
    std::set<std::string> found;
    std::size_t boards = 0;
    std::vector<fs::path> paths;
    for (const auto& e : fs::directory_iterator(HD_TEST_KICAD))
        if (e.path().extension() == ".kicad_pcb") paths.push_back(e.path());
    std::sort(paths.begin(), paths.end());
    for (const auto& p : paths) {
        if ((p.filename().string().rfind("creep_", 0) == 0) != creepage) continue;
        ++boards;
        found.merge(same_alone(p, {"--creepage-kicad", "--all-track-errors"}));
    }
    CHECK(boards > 10);
    CHECK(found.size() >= (creepage ? 1u : 10u));
}
TEST_CASE("cli: each type alone, on the KiCad fixture boards", "[checks][cli]") { fixture_boards(false); }
TEST_CASE("cli: each type alone, on the KiCad creepage boards", "[checks][cli]") { fixture_boards(true); }

TEST_CASE("cli: --only and --skip choose the checks", "[checks][cli]") {
    Pcb p;
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND").segment(0, 0.3, 10, 0.3, 0.2, "F.Cu", "+5V");  // clearance and two widths
    auto in = hd::test::write_tmp("checks_cli.kicad_pcb", p.str());
    auto pro = hd::test::write_tmp("checks_cli.kicad_pro", hd::test::kIgnoreDanglingProject);
    auto with = [&](std::vector<std::string> more) {
        std::vector<std::string> a = {"--input", in.string(), "--project", pro.string(), "--min-track-width-um", "250"};
        a.insert(a.end(), more.begin(), more.end());
        return run(a);
    };
    const Run full = with({});
    CHECK_THAT(full.out, ContainsSubstring("3 violations (clearance: 1, track_width: 2)"));
    CHECK_THAT(full.out, !ContainsSubstring("not selected"));
    const Run full_json = with({"--report", "-"});
    CHECK_THAT(full_json.out, ContainsSubstring("\"not_checked\": []}"));

    const Run width = with({"--only", "track_width"});
    CHECK(width.rc == kExitViolations);
    CHECK_THAT(width.out, ContainsSubstring("2 violations (track_width: 2)"));
    CHECK_THAT(width.out, ContainsSubstring("not checked (not selected): annular_width assertion_failure clearance connection_width copper_edge_clearance copper_sliver courtyards_overlap "));
    CHECK_THAT(with({"--skip", "track_width"}).out, ContainsSubstring("1 violation (clearance: 1)"));
    // Lists, repeated options, and the two together.
    CHECK_THAT(with({"--only", "track_width,clearance"}).out, ContainsSubstring("3 violations"));
    CHECK_THAT(with({"--only", "track_width", "--only", "clearance"}).out, ContainsSubstring("3 violations"));
    CHECK_THAT(with({"--skip", "track_width", "--skip", "clearance"}).out, ContainsSubstring("0 violations"));
    CHECK_THAT(with({"--skip", "clearance", "--only", "track_width,clearance"}).out, ContainsSubstring("2 violations"));

    // No findings of the selected types: the board is not proven clean, and the report says why.
    const Run none = with({"--only", "creepage", "--report", "-"});
    CHECK(none.rc == kExitIncomplete);
    const Json j = parse_json(none.out);
    const Json* checks = j.get("checks");
    REQUIRE(checks);
    CHECK_THAT(none.out, ContainsSubstring("\"checks\": {\"checked\": [\"creepage\"], \"not_checked\": [\"annular_width\", \"assertion_failure\", \"clearance\", "));
    CHECK(with({"--only", "creepage", "-q"}).out.empty());
    // Every type by name is a full run.
    std::string every;
    for (const Check& c : all_checks()) every += (every.empty() ? "" : ",") + std::string(c.type);
    CHECK(run({"--input", in.string(), "--project", pro.string(), "--clearance-um", "50", "--only", every}).rc == kExitClean);
    CHECK(run({"--input", in.string(), "--project", pro.string(), "--clearance-um", "50"}).rc == kExitClean);

    // --no-creepage takes creepage out as before: without a creepage rule the board can be clean.
    const Run nc = run({"--input", in.string(), "--project", pro.string(), "--clearance-um", "50", "--no-creepage", "--report", "-"});
    CHECK(nc.rc == kExitClean);
    CHECK_THAT(nc.out, ContainsSubstring("\"not_checked\": [\"creepage\"]"));

    auto usage = [&](std::vector<std::string> more, const std::string& msg) {
        const Run r = with(more);
        CHECK(r.rc == kExitUsage);
        CHECK_THAT(r.err, ContainsSubstring(msg));
    };
    usage({"--only"}, "--only needs a list of types");
    usage({"--skip"}, "--skip needs a list of types");
    usage({"--only", ""}, "empty type");
    usage({"--only", "clearance,,creepage"}, "empty type");
    usage({"--only", "clearance,"}, "empty type");
    usage({"--only", "solder_mask_sliver"}, "--only: 'solder_mask_sliver' is not a type that HyperDRC checks");
    usage({"--skip", "Clearance"}, "microvia_drill_out_of_range");  // the message lists the types
    usage({"--only", "clearance", "--skip", "clearance"}, "leave no check to run");
    usage({"--only", "creepage", "--no-creepage"}, "leave no check to run");
    usage({"--skip", every}, "leave no check to run");

    const std::string help = run({"--help"}).out;
    CHECK_THAT(help, !ContainsSubstring("@TYPES@"));
    for (const Check& c : all_checks()) CHECK_THAT(help, ContainsSubstring(" " + std::string(c.type)));
}

TEST_CASE("cli: a type that was not selected still decides what a selected one reports", "[checks][cli]") {
    // The track is a short with the via's pad, and it is too near the via's hole. KiCad gives
    // only the short, so the hole clearance check alone finds nothing.
    Pcb p;
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND").via(5, 0.3, 0.6, 0.3, "+5V");
    auto in = hd::test::write_tmp("checks_pair.kicad_pcb", p.str());
    const std::vector<std::string> args = {"--input", in.string(), "--no-project", "--keep-nets", "--only", "hole_clearance"};
    CHECK(run(args).rc == kExitIncomplete);
    auto all = args;
    all.push_back("--all-track-errors");
    CHECK_THAT(run(all).out, ContainsSubstring("1 violation (hole_clearance: 1)"));
    // A pair with a short has no clearance finding.
    CHECK(run({"--input", in.string(), "--no-project", "--keep-nets", "--only", "clearance"}).rc == kExitIncomplete);
}

TEST_CASE("cli: a selection leaves the rules of the other checks alone", "[checks][cli]") {
    // One rule with a clearance and a creepage constraint: without the creepage check its
    // clearance still applies.
    Pcb p;
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND").segment(0, 1, 10, 1, 0.2, "F.Cu", "+5V");
    p.raw("(gr_text \"t\" (at 0 5) (layer \"F.Cu\" knockout) (uuid \"txt\"))");
    auto in = hd::test::write_tmp("checks_rule.kicad_pcb", p.str());
    auto pro = hd::test::write_tmp("checks_rule.kicad_pro", hd::test::kIgnoreDanglingProject);
    auto dru = hd::test::write_tmp("checks_rule.kicad_dru", "(version 1)\n(rule r (constraint clearance (min 0.9mm)) (constraint creepage (min 0.5mm)))\n");
    const Run r = run({"--input", in.string(), "--project", pro.string(), "-v", "--skip", "creepage"});
    CHECK(r.rc == kExitViolations);
    CHECK_THAT(r.out, ContainsSubstring("1 violation (clearance: 1)"));
    CHECK_THAT(r.err, ContainsSubstring("1 applied, 0 not applied"));
    CHECK_THAT(r.err, !ContainsSubstring("creepage not fully checked"));
    CHECK_THAT(run({"--input", in.string(), "--project", pro.string(), "-v", "--only", "creepage"}).err, ContainsSubstring("creepage not fully checked"));
    // A rule file that cannot be read stays an error.
    fs::remove(dru);
    fs::create_directory(dru);
    const Run dir = run({"--input", in.string(), "--no-project", "--only", "track_width"});
    CHECK(dir.rc == kExitError);
    CHECK_THAT(dir.err, ContainsSubstring("cannot read"));
    fs::remove(dru);
}

TEST_CASE("footprint graphic with repeated layer fields matches full read under every check", "[checks]") {
    // Regression for fuzz_board crash-f6b0ed05: fp_rect has (layer "Edge.Cuts") followed by
    // (layer "B.CrtYd"). Loader::read_footprint takes the first layer, so keep_in_footprint
    // must agree across every selective Reads mask.
    const std::string crash_board = R"pcb((kicad_pcb (version 20241229) (generator "pcbnew")
 (at -1 0 33)
 (net 0 "") (net 1 "GND")
 (segment (start 0 0) (end 3 0) (width 0.2) (layer "F.Cu") (net 1))
 (footprint "L:X" (layer "B.Cu") (property "Reference" "U1" (at 0 0) (layer "B.SilkS")) (size 1.2 0.8)
  (at 1 2 33)
  (fp_rect (start -2 -1)(at 2 0 33) (end 2 1) (layer "Edge.Cuts") (layer "B.CrtYd"))

  (pad "1" thru_hole oval (layers "*.Cu") (size 1.6 0.9) (drill oval 1 0.5 (offset 0.1 0)) (layers "*.Cu" "*.Mask") (net 1 "GND"))
  (pad "2" smd roundrect  (size 1.4 1) (layers "B.Cu") (roundrect_rratio 0.2) (chamfer_ratio 0.2) )
  (pad "3" smd trapezoid (at 2 0 33)  (rect_delta 0.3 0) (layers "B.Cu"))

  (pad "5" thru_hole circle (at 4 0 33) (size 1.4 1.4)  (layers (0 "F.Cu" signal) (4 "In1.Cu" signdl) (2 "B.Cu" signal) )
   )))
)pcb";
    const Board full_b = read_board(crash_board);
    DrcOptions o;
    o.threads = 1;
    const DrcResult full = run_drc(full_b, Rules{}, o);
    for (const Check& c : all_checks()) {
        INFO(c.type);
        o.checks = CheckSet::none();
        o.checks.add(c.type);
        const Board part = read_board(crash_board, nullptr, 0, c.reads);
        std::vector<std::string> want, got;
        for (const auto& v : full.violations)
            if (std::string_view(v.type) == c.type) want.push_back(describe(full_b, v));
        for (const auto& v : run_drc(part, Rules{}, o).violations) got.push_back(describe(part, v));
        CHECK(got == want);
    }

    // Verify Loader::read_footprint also gates outline, courtyard and copper graphics by Reads.
    const std::string multi = R"pcb((kicad_pcb (version 20241229) (net 0 "")
        (footprint "L:Y" (layer "F.Cu") (at 0 0)
            (fp_rect (start -1 -1) (end 1 1) (layer "Edge.Cuts") (layer "F.CrtYd"))
            (fp_rect (start -2 -2) (end 2 2) (layer "F.CrtYd") (layer "Edge.Cuts"))
            (fp_line (start 0 0) (end 1 0) (layer "F.SilkS") (layer "F.Cu")))))pcb";
    const Board b_out = read_board(multi, nullptr, 0, reads::kOutline);
    CHECK(b_out.edges.size() == 4);
    CHECK(b_out.footprints[0].courtyard[0].empty());
    CHECK(b_out.unread_copper == 0);
    const Board b_cy = read_board(multi, nullptr, 0, reads::kCourtyards);
    CHECK(b_cy.edges.empty());
    CHECK(b_cy.footprints[0].courtyard[0].size() == 1);
    CHECK(b_cy.unread_copper == 0);
    const Board b_cu = read_board(multi, nullptr, 0, reads::kCopperGraphics);
    CHECK(b_cu.edges.empty());
    CHECK(b_cu.footprints[0].courtyard[0].empty());
    CHECK(b_cu.graphics.size() == 1);
    const Board b_none = read_board(multi, nullptr, 0, reads::kTracks);
    CHECK(b_none.edges.empty());
    CHECK(b_none.footprints.empty());
    CHECK(b_none.graphics.empty());

    // Regression for fuzz_board crash-b7dd8dea: a nested (stroke (layer "Edge.Cuts")) or a
    // quoted "(layer \"F.SilkS\")" inside fp_line is not a direct-child (layer ...) field; the
    // graphic defaults to F.Cu and must stay present under every selective Reads mask.
    const std::string nested = R"pcb((kicad_pcb (version 20241229) (net 0 "") (net 1 "GND")
        (footprint "L:X" (layer "B.Cu") (at 1 2 33) (clearance 0.2)
            (fp_line (start 3 0) (end 4 0) (stroke (layer "Edge.Cuts")) (width 0.1))
            (fp_line (start 3 0) (end 4 0) (uuid "(layer \"F.SilkS\")") (width 0.1))
            (pad "5" thru_hole circle (at 4 0 33) (size 1.4 1.4) (drill 0.7) (layers "*.Cu")))))pcb";
    const Board nested_full = read_board(nested);
    const DrcResult nested_drc = run_drc(nested_full, Rules{}, DrcOptions{1});
    for (const Check& c : all_checks()) {
        INFO(c.type);
        DrcOptions co;
        co.threads = 1;
        co.checks = CheckSet::none();
        co.checks.add(c.type);
        const Board part = read_board(nested, nullptr, 0, c.reads);
        std::vector<std::string> want, got;
        for (const auto& v : nested_drc.violations)
            if (std::string_view(v.type) == c.type) want.push_back(describe(nested_full, v));
        for (const auto& v : run_drc(part, Rules{}, co).violations) got.push_back(describe(part, v));
        CHECK(got == want);
    }
}

TEST_CASE("footprint property with wide whitespace before Reference matches full run under --only", "[checks]") {
    const std::string spaces(48, ' ');
    const std::string pcb =
        "(kicad_pcb (version 20221018) (generator \"pcbnew\")\n"
        " (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal))\n"
        " (net 0 \"\") (net 1 \"A\") (net 2 \"B\")\n"
        " (footprint \"L:U1\" (layer \"F.Cu\") (at 10 10) (uuid \"fp1\")\n"
        "  (property" + spaces + "\"Reference\" \"U1\" (at 0 0) (layer \"F.SilkS\"))\n"
        "  (property" + spaces + "\"Sheetname\" \"/Power\" (at 0 0) (layer \"F.SilkS\"))\n"
        "  (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net 1 \"A\") (uuid \"p1\"))\n"
        "  (pad \"2\" smd rect (at 1.3 0) (size 1 1) (layers \"F.Cu\") (net 2 \"B\") (uuid \"p2\")))\n"
        ")\n";
    const std::string dru =
        "(version 1)\n"
        "(rule ref_clr (condition \"A.memberOfFootprint('U1')\") (constraint clearance (min 0.5mm)))\n"
        "(rule sheet_disallow (condition \"A.memberOfSheet('/Power')\") (constraint disallow pad))\n";
    const fs::path in = hd::test::write_tmp("checks_ws_ref.kicad_pcb", pcb);
    const fs::path dru_p = hd::test::write_tmp("checks_ws_ref.kicad_dru", dru);
    const Run full = run({"--input", in.string(), "--no-project", "--report", "-", "--all-track-errors", "--creepage-kicad"});
    REQUIRE(full.rc == kExitViolations);
    const auto want_clr = findings(full.out, vt::kClearance);
    const auto want_dis = findings(full.out, vt::kNotAllowed);
    REQUIRE(want_clr.size() == 1);
    REQUIRE(want_dis.size() == 2);
    const Run only_clr = run({"--input", in.string(), "--no-project", "--report", "-", "--all-track-errors", "--creepage-kicad", "--only", vt::kClearance});
    const Run only_dis = run({"--input", in.string(), "--no-project", "--report", "-", "--all-track-errors", "--creepage-kicad", "--only", vt::kNotAllowed});
    CHECK(only_clr.rc == kExitViolations);
    CHECK(only_dis.rc == kExitViolations);
    CHECK(findings(only_clr.out, vt::kClearance) == want_clr);
    CHECK(findings(only_dis.out, vt::kNotAllowed) == want_dis);
    fs::remove(in);
    fs::remove(dru_p);
}

TEST_CASE("footprint reference with leading spaces is kept under --only", "[checks][cli]") {
    const std::string spaces(48, ' ');
    const std::string pcb =
        "(kicad_pcb (version 20241229) (generator \"pcbnew\")\n"
        "  (layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal))\n"
        "  (net 0 \"\") (net 1 \"A\") (net 2 \"B\")\n"
        "  (footprint \"L:R\" (layer \"F.Cu\") (at 0 0)\n"
        "    (property" + spaces + "\"Reference\" \"R_WARN\" (at 0 0) (layer \"F.SilkS\"))\n"
        "    (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net 1 \"A\") (uuid \"p1\"))\n"
        "    (pad \"2\" smd rect (at 1.15 0) (size 1 1) (layers \"F.Cu\") (net 2 \"B\") (uuid \"p2\")))\n"
        "  (footprint \"L:U\" (layer \"F.Cu\") (at 10 0)\n"
        "    (fp_text" + spaces + "reference \"U_WARN\" (at 0 0) (layer \"F.SilkS\"))\n"
        "    (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net 1 \"A\") (uuid \"p3\"))\n"
        "    (pad \"2\" smd rect (at 1.3 0) (size 1 1) (layers \"F.Cu\") (net 2 \"B\") (uuid \"p4\"))))\n";
    const std::string dru =
        "(version 1)\n"
        "(rule warn_ref (severity warning) (condition \"A.Reference == 'R_WARN' || A.Reference == 'U_WARN'\")"
        " (constraint clearance (min 0.5mm)))\n";

    const Board partial = read_board(pcb, nullptr, 0, reads::kPads | reads::kNetItems);
    REQUIRE(partial.footprints.size() == 2);
    CHECK(partial.footprints[0].reference == "R_WARN");
    CHECK(partial.footprints[1].reference == "U_WARN");

    const auto in = hd::test::write_tmp("checks_ref_spaces.kicad_pcb", pcb);
    const auto rules = hd::test::write_tmp("checks_ref_spaces.kicad_dru", dru);
    const Run full = run({"--input", in.string(), "--rules", rules.string(), "--no-project", "--report", "-"});
    const Run only = run({"--input", in.string(), "--rules", rules.string(), "--no-project", "--only", "clearance",
                          "--report", "-"});
    CHECK(full.rc == kExitViolations);
    CHECK(only.rc == kExitViolations);
    const Json full_json = parse_json(full.out);
    const Json only_json = parse_json(only.out);
    auto collect = [](const Json& j, bool only_clearance) {
        const Json* viols = j.get("violations");
        REQUIRE(viols != nullptr);
        std::vector<std::string> out;
        for (const auto& v : viols->array) {
            REQUIRE(v.get("type") != nullptr);
            REQUIRE(v.get("severity") != nullptr);
            REQUIRE(v.get("rule") != nullptr);
            REQUIRE(v.get("description") != nullptr);
            if (!only_clearance && v.get("type")->string != "clearance") continue;
            CHECK(v.get("type")->string == "clearance");
            CHECK(v.get("severity")->string == "warning");
            CHECK(v.get("rule")->string == "warn_ref");
            out.push_back(v.get("description")->string);
        }
        return out;
    };
    const auto full_v = collect(full_json, false);
    const auto only_v = collect(only_json, true);
    CHECK(full_v.size() == 2);
    CHECK(only_v == full_v);
}

TEST_CASE("net-tie exemption filtering stays identical across selective checks", "[checks]") {
    const std::string pcb =
        "(kicad_pcb (version 20241229) (generator \"pcbnew\")\n"
        "  (layers (0 \"F.Cu\" signal) (31 \"B.Cu\" signal))\n"
        "  (net 0 \"\") (net 1 \"GND\")\n"
        "  (footprint \"L:X\" (layer \"B.Cu\") (at 1 2 33) (clearance 0.2) (net_tie_pad_groups \"1,2\")\n"
        "    (fp_line (start 3 0) (end 4 0) (layer \"Edge.Cuts\"))\n"
        "    (pad \"1\" thru_hole oval (at -1 0 33) (size 1.6 0.9) (drill oval 1 0.5 (offset 0.1 0)) (layers \"*.Cu\" \"*.Mask\") (net 1 \"GND\"))\n"
        "    (pad \"2\" smd roundrect (at 1 0 123) (size 1.4 1) (layers \"B.Cu\") (roundrect_rratio 0.2) (chamfer_ratio 0.2) (chamfer top_left))\n"
        "    (pad \"4\" smd custom (size 0.5 0.5) (layers \"B.Cu\") (options (anchor rect))\n"
        "      (primitives (gr_poly (pts (xy 0 0) (xy 1 0) (xy 1 1)) (layers \"B.Cu\")) (gr_arc (start 0 0) (mid 0.5 0.5) (end 1 0))))\n"
        // Pad 2 exempts the contact with pad 4 even on net zero. Keep a
        // separate clearance outside the tie to check the selected report.
        "    (pad \"6\" smd rect (at 8 0 33) (size 1 1) (layers \"B.Cu\"))\n"
        "    (pad \"7\" smd rect (at 9.1 0 33) (size 1 1) (layers \"B.Cu\"))\n"
        "    (pad \"5\" thru_hole circle (at 4 0 33) (size 1.4 1.4) (drill 0.7) (layers \"*.Cu\"))))\n";
    const Board full_board = read_board(pcb);
    DrcOptions opt;
    opt.threads = 1;
    const DrcResult full = run_drc(full_board, Rules{}, opt);
    for (const char* type : {vt::kClearance, vt::kHoleClearance}) {
        INFO(type);
        std::vector<std::string> want, got;
        for (const auto& v : full.violations)
            if (v.type == type) want.push_back(describe(full_board, v));
        DrcOptions one = opt;
        one.checks = CheckSet::none();
        one.checks.add(type);
        const Board part = read_board(pcb, nullptr, 0, one.checks.reads());
        for (const auto& v : run_drc(part, Rules{}, one).violations) got.push_back(describe(part, v));
        CHECK(want.size() == 1);
        CHECK(got == want);
    }
}
