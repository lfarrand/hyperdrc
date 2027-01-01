// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Dangling tracks and vias (hd/dangling.hpp): every kind of end, KiCad's rule for vias, and the
// findings as the checker reports them. tests/kicad/dangling.kicad_pcb compares the same cases
// with KiCad.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/dangling.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/report.hpp"

using namespace hd;
using hd::test::Pcb;

namespace {

std::vector<Dangling> find(const Pcb& p) {
    const Board b = read_board(p.str());
    return find_dangling(b, compute_connectivity(b));
}

// The indices of the dangling tracks (or vias).
std::vector<int> which(const Pcb& p, bool via = false) {
    std::vector<int> out;
    for (const Dangling& d : find(p))
        if (d.via == via) out.push_back(d.index);
    return out;
}
using Which = std::vector<int>;

std::string pad(double x, double y, const std::string& more = "smd rect", const std::string& layers = "\"F.Cu\"") {
    std::ostringstream s;
    s << "(footprint \"t:t\" (layer \"F.Cu\") (at 0 0) (pad \"1\" " << more << " (at " << x << " " << y << ") (size 1 1) "
      << (more.rfind("thru_hole", 0) == 0 ? "(drill 0.5) " : "") << "(layers " << layers << ") (net 1 \"GND\")))";
    return s.str();
}

std::string zone(double x0, double y0, double x1, double y1, const std::string& layer, const std::string& more = "") {
    std::ostringstream pts;
    pts << "(pts (xy " << x0 << " " << y0 << ") (xy " << x1 << " " << y0 << ") (xy " << x1 << " " << y1 << ") (xy " << x0 << " " << y1 << "))";
    return "(zone (net 1) (net_name \"GND\") (layer \"" + layer + "\") (hatch edge 0.5) (connect_pads (clearance 0.2)) (min_thickness 0.25)"
           " (fill yes) (polygon (pts (xy -100 -100) (xy 100 -100) (xy 100 100) (xy -100 100)))"
           " (filled_polygon (layer \"" + layer + "\") " + pts.str() + ")" + more + ")";
}

}  // namespace

TEST_CASE("a track end in air dangles, and the finding is at that end", "[dangling]") {
    Pcb p;
    p.raw(pad(0, 0)).segment(0, 0, 5, 0, 0.2, "F.Cu", "GND").segment(5, 10, 0, 0, 0.2, "F.Cu", "GND").segment(20, 1, 25, 1, 0.2, "F.Cu", "");
    const auto d = find(p);
    REQUIRE(d.size() == 3);
    CHECK((d[0].pos.x == 5e6 && d[0].pos.y == 0));
    CHECK((d[1].pos.x == 5e6 && d[1].pos.y == 10e6));
    CHECK((d[2].pos.x == 20e6 && d[2].pos.y == 1e6));  // neither end: the start; a net isn't needed
}

TEST_CASE("a track between two connected ends doesn't dangle", "[dangling]") {
    Pcb p;
    p.raw(pad(0, 0)).raw(pad(10, 0));
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND");   // pad to pad
    p.segment(0, 0, 0, 5, 0.2, "F.Cu", "GND");    // pad to a track's end
    p.segment(0, 5, 5, 0, 0.2, "F.Cu", "GND");    // a track's end to a track's middle
    CHECK(which(p).empty());
}

TEST_CASE("a track can end on a via or in a zone", "[dangling]") {
    Pcb p;
    p.via(0, 0, 0.6, 0.3, "GND").segment(0, 0, 5, 0, 0.2, "F.Cu", "GND").segment(0, 0, 5, 1, 0.2, "B.Cu", "GND");
    p.raw(zone(4, -1, 6, 0.5, "F.Cu"));
    CHECK(which(p) == Which{1});  // the zone is on F.Cu only
    CHECK(which(p, true).empty());
}

TEST_CASE("an end counts as connected within half the track's width", "[dangling]") {
    // Both tracks cross the pad's side at x = 0.5; the end is 0.1 mm past it, or 1 nm less.
    for (const auto& [x, dangles] : {std::pair{0.6, true}, std::pair{0.599999, false}}) {
        std::ostringstream s;
        s.precision(9);
        s << "(segment (start " << x << " 0) (end 5 0) (width 0.2) (layer \"F.Cu\") (net 1))";
        Pcb p;
        p.raw(pad(0, 0)).raw(pad(5, 0)).raw(s.str());
        CHECK(which(p).size() == (dangles ? 1u : 0u));
    }
    // A track that runs over a pad and past it on both sides is connected, but at neither end.
    Pcb over;
    over.raw(pad(0, 0)).segment(-2, 0, 2, 0, 0.2, "F.Cu", "GND");
    CHECK(which(over) == Which{0});
}

TEST_CASE("both ends on one item", "[dangling]") {
    Pcb in_pad, in_via, in_zone, in_track;
    in_pad.raw(pad(0, 0)).segment(-0.2, 0, 0.2, 0, 0.1, "F.Cu", "GND");
    in_via.via(0, 0, 0.6, 0.3, "GND").segment(-0.1, 0, 0.1, 0, 0.1, "F.Cu", "GND");
    in_zone.raw(zone(-1, -1, 1, 1, "F.Cu")).segment(-0.2, 0, 0.2, 0, 0.1, "F.Cu", "GND");
    in_track.raw(pad(0, 0)).raw(pad(9, 0)).segment(0, 0, 9, 0, 0.5, "F.Cu", "GND").segment(4, 0, 4.2, 0, 0.1, "F.Cu", "GND");
    CHECK(which(in_pad).empty());
    CHECK(which(in_via).empty());
    CHECK(which(in_zone).empty());
    // Another track counts for one end: the start only when it is nearer that track's ends.
    auto d = find(in_track);
    REQUIRE(d.size() == 1);
    CHECK(d[0].index == 1);
    CHECK(d[0].pos.x == 4.2e6);
    // A second track at the other end settles it.
    in_track.raw(pad(4.2, 5)).segment(4.2, 0, 4.2, 5, 0.2, "F.Cu", "GND");
    d = find(in_track);
    CHECK(d.empty());
}

TEST_CASE("one graphic can connect only one end of a track", "[dangling][graphic]") {
    for (bool reverse : {false, true}) {
        CAPTURE(reverse);
        Pcb p;
        p.segment(reverse ? 4 : 2, 0, reverse ? 2 : 4, 0, 0.2, "F.Cu", "GND");
        p.raw("(gr_line (start 0 0) (end 4 0) (width 0.2) (layer F.Cu) (net 1))");
        const auto d = find(p);
        REQUIRE(d.size() == 1);
        CHECK(d[0].pos.x == 4e6);  // GetPosition() is the line's start, not the nearest end
        p.raw(pad(4, 0));
        CHECK(find(p).empty());
    }
    Pcb tie;
    tie.segment(-1, 0, 1, 0, 0.2, "F.Cu", "GND");
    tie.raw("(gr_circle (center 0 0) (end 1 0) (width 0.2) (fill yes) (layer F.Cu) (net 1))");
    const auto d = find(tie);
    REQUIRE(d.size() == 1);
    CHECK(d[0].pos.x == -1e6);
}

TEST_CASE("two islands of one zone join a track's ends", "[dangling]") {
    Pcb p;
    p.raw(zone(-1, -1, 1, 1, "F.Cu", " (filled_polygon (layer \"F.Cu\") (pts (xy 4 -1) (xy 6 -1) (xy 6 1) (xy 4 1)))"
                                     " (filled_polygon (layer \"B.Cu\") (pts (xy 8 -1) (xy 9 -1) (xy 9 1) (xy 8 1)))"));
    p.segment(0, 0, 5, 0, 0.2, "F.Cu", "GND").segment(0, 0, 8.5, 0.5, 0.2, "F.Cu", "GND");
    CHECK(which(p) == Which{1});
}

TEST_CASE("a track end touches the integer circle of another arc", "[dangling]") {
    auto arcs = [](const std::string& x) {
        Pcb p;
        p.raw("(via (at 43.903145 26.879492) (size 0.8) (drill 0.2) (layers F.Cu B.Cu) (net 1))");
        p.raw("(arc (start " + x + " 26.830872) (mid 45.252196 27.443597) (end 43.77057 27.126799) (width 0.12) (layer F.Cu) (net 1))");
        p.raw("(arc (start 42.388528 24.836627) (mid 43.938904 27.391767) (end 46.873663 26.826435) (width 0.2) (layer F.Cu) (net 1))");
        return which(p);
    };
    // The via connects the far end. At the start the two half widths total 160000 nm.
    CHECK(arcs("46.637888") == Which{1});
    CHECK(arcs("46.637887") == Which{0, 1});
}

TEST_CASE("arcs and tracks of no length", "[dangling]") {
    Pcb p;
    p.raw(pad(0, 0)).raw(pad(4, 0));
    p.arc(0, 0, 2, 2, 4, 0, 0.2, "F.Cu", "GND");        // pad to pad
    p.arc(0, 0, 2, -2, 4, -3, 0.2, "F.Cu", "GND");      // its end is in air
    p.segment(2, 2, 2, 5, 0.2, "F.Cu", "GND");          // starts on the arc's middle, ends in air
    p.segment(0, 0, 0, 0, 0.2, "F.Cu", "GND");          // no length, in a pad
    p.segment(20, 20, 20, 20, 0.2, "F.Cu", "GND");      // no length, in air
    const auto d = find(p);
    REQUIRE(d.size() == 3);
    CHECK(d[0].index == 1);
    CHECK((d[1].index == 2 && d[1].pos.y == 5e6));
    CHECK(d[2].index == 4);
}

TEST_CASE("a via dangles when it is connected on fewer than two layers", "[dangling]") {
    Pcb p(true, 2);
    p.via(0, 0, 0.6, 0.3, "GND").via(5, 0, 0.6, 0.3, "");              // 0 alone; 1 alone without a net
    p.via(10, 0, 0.6, 0.3, "GND").segment(10, 0, 12, 0, 0.2, "F.Cu", "GND");  // 2: one layer
    p.via(20, 0, 0.6, 0.3, "GND").segment(20, 0, 22, 0, 0.2, "F.Cu", "GND").segment(20, 0, 22, 0, 0.2, "In2.Cu", "GND");  // 3
    p.via(30, 0, 0.6, 0.3, "GND", "F.Cu", "In1.Cu", "blind").segment(30, 0, 32, 0, 0.2, "In1.Cu", "GND");  // 4: one layer
    p.via(40, 0, 0.6, 0.3, "GND", "In1.Cu", "In2.Cu", "buried")
        .segment(40, 0, 42, 0, 0.2, "In1.Cu", "GND").segment(40, 0, 42, 0, 0.2, "In2.Cu", "GND");          // 5
    p.via(50, 0, 0.6, 0.3, "GND", "F.Cu", "In1.Cu", "blind").segment(50, 0, 52, 0, 0.2, "B.Cu", "GND");    // 6: out of its span
    CHECK(which(p, true) == Which{0, 2, 4, 6});
}

TEST_CASE("a via connected through zones", "[dangling]") {
    Pcb p(true, 2);
    p.via(0, 0, 0.6, 0.3, "GND").raw(zone(-1, -1, 21, 1, "In1.Cu"));
    p.via(10, 0, 0.6, 0.3, "GND").segment(10, 0, 12, 0, 0.2, "F.Cu", "GND");
    p.via(20, 0, 0.6, 0.3, "GND").raw(zone(19, -1, 21, 1, "In2.Cu"));
    CHECK(which(p, true) == Which{0});
}

TEST_CASE("a plated pad and a through via count as the front layer", "[dangling]") {
    Pcb p;
    p.raw(pad(0, 0, "thru_hole circle", "\"*.Cu\"")).via(0.6, 0, 0.6, 0.3, "GND");  // only the pad, on both layers
    p.segment(0.6, 0, 3, 0, 0.2, "F.Cu", "GND");                                     // and a front track
    CHECK(which(p, true) == Which{0});
    p.segment(0.6, 0, 3, 1, 0.2, "B.Cu", "GND");
    CHECK(which(p, true).empty());
}

namespace {
DrcResult check(const std::string& text, const Rules& rules, int threads = 1) {
    DrcOptions o;
    o.threads = threads;
    return run_drc(read_board(text), rules, o);
}
Rules sizes_off() {
    Rules r;
    r.severities["unconnected_items"] = "ignore";
    r.min_track_width = r.min_via_diameter = r.min_drill = r.min_annular = r.edge_clearance = r.hole_to_hole = 0;
    return r;
}
std::string severity_of(const DrcResult& r, const std::string& type, int index) {
    for (const auto& v : r.violations)
        if (v.type == type && v.items[0].index == index) return v.severity;
    return "none";
}
}  // namespace

TEST_CASE("dangling findings: layer, text and severity", "[dangling][drc]") {
    Pcb p(true, 2);
    p.segment(0, 0, 5, 0, 0.2, "In1.Cu", "GND").via(9, 0, 0.6, 0.3, "GND", "In1.Cu", "In2.Cu", "buried");
    const Board b = read_board(p.str());
    Rules rules = sizes_off();
    DrcResult r = check(p.str(), rules);
    REQUIRE(r.violations.size() == 2);
    CHECK(r.violations[0].type == "track_dangling");
    CHECK(r.violations[0].severity == "warning");  // KiCad's default
    CHECK(r.violations[1].severity == "warning");
    CHECK(describe(b, r.violations[0]) == "track_dangling (warning): an end is not connected on In1.Cu at (0.000, 0.000) mm: track GND (line 4)");
    CHECK(describe(b, r.violations[1]) ==
          "via_dangling (warning): connected on fewer than two layers on In1.Cu at (9.000, 0.000) mm: via GND (line 5)");
    rules.severities["track_dangling"] = "error";
    rules.severities["via_dangling"] = "ignore";
    r = check(p.str(), rules);
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].severity == "error");
    rules.severities["track_dangling"] = "ignore";
    CHECK(check(p.str(), rules).violations.empty());
}

TEST_CASE("a via_dangling rule sets a via's severity or drops its finding", "[dangling][drc]") {
    Pcb p;
    p.via(0, 0, 0.6, 0.3, "GND").via(5, 0, 0.6, 0.3, "+5V").via(10, 0, 0.6, 0.3, "SIG").segment(20, 0, 25, 0, 0.2, "F.Cu", "GND");
    Rules rules = sizes_off();
    auto file = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1)\n(rule stitch (severity ignore) (condition \"A.NetName == 'GND'\") (constraint via_dangling))\n"
        "(rule power (severity error) (condition \"A.NetName == '+5V'\") (constraint via_dangling))\n"
        "(rule back (layer \"B.Cu\") (severity error) (constraint via_dangling))",
        {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(file->errors.empty());
    for (const auto& r : file->rules) CHECK(r.applied());
    CHECK(std::string(constraint_name(Constraint::ViaDangling)) == "via_dangling");
    rules.custom = file;
    const DrcResult r = check(p.str(), rules);
    CHECK(severity_of(r, "via_dangling", 0) == "none");
    CHECK(severity_of(r, "via_dangling", 1) == "error");
    CHECK(severity_of(r, "via_dangling", 2) == "warning");  // a via's layer is its first: no rule for B.Cu
    CHECK(severity_of(r, "track_dangling", 0) == "warning");
}

TEST_CASE("short track tie-breaker truncates endpoint distances as KiCad does", "[dangling]") {
    // Seed 104060160: both ends of track 0 lie inside tracks 1 and 2. Track 2's nearest endpoint
    // is 49999.909 nm from start and 50000.136 nm from end. Truncation gives 49999 < 50000
    // (connects start), while track 1 ties at 901387 == 901387 (connects end): not dangling.
    Pcb extra;
    extra.raw("(segment (start 5.690985 12.029303) (end 5.66833 12.126703) (width 0.1) (layer \"B.Cu\") (net 1))")
        .raw("(segment (start 6.556257 12.281901) (end 4.803059 11.874106) (width 0.25) (layer \"B.Cu\") (net 1))")
        .raw("(segment (start 5.679658 12.078003) (end 4.86626 15.574978) (width 0.25) (layer \"B.Cu\") (net 1))");
    CHECK(which(extra) == Which{1, 2});

    // Seed 104062447: track 2's endpoints are 901387.420 and 901387.503 nm from track 0's ends.
    // Truncation ties them (901387 == 901387, connecting end), and track 1 also ties at 50000:
    // track 2 dangles at its start.
    Pcb missed(true, 2);
    missed.raw("(segment (start 2.318248 3.381913) (end 3.651796 2.172926) (width 0.1) (layer \"In2.Cu\") (net 1))")
        .raw("(segment (start 5.872843 5.962772) (end 2.985022 2.777419) (width 0.1) (layer \"In2.Cu\") (net 1))")
        .raw("(segment (start 3.018605 2.814462) (end 2.951439 2.740376) (width 0.1) (layer \"In2.Cu\") (net 1))");
    CHECK(which(missed) == Which{0, 1, 2});
}

TEST_CASE("dangling findings don't depend on the thread count", "[dangling][drc]") {
    Pcb p(true, 2);
    for (int i = 0; i < 300; ++i) {
        p.segment(i % 20, i / 20, i % 20 + (i % 3) * 0.5, i / 20 + 0.4, 0.15, i % 2 ? "F.Cu" : "In1.Cu", "GND");
        if (i % 4 == 0) p.via(i % 20 + 0.2, i / 20 + 0.2, 0.5, 0.2, "GND");
    }
    p.raw(zone(0, 0, 9, 9, "F.Cu")).raw(zone(5, 5, 20, 15, "In2.Cu"));
    const Board b = read_board(p.str());
    const DrcResult one = check(p.str(), sizes_off(), 1);
    CHECK(std::count_if(one.violations.begin(), one.violations.end(), [](const auto& v) { return v.type == "track_dangling"; }) > 20);
    for (int threads : {2, 7}) {
        const DrcResult many = check(p.str(), sizes_off(), threads);
        REQUIRE(many.violations.size() == one.violations.size());
        for (std::size_t i = 0; i < one.violations.size(); ++i) CHECK(describe(b, many.violations[i]) == describe(b, one.violations[i]));
    }
}

TEST_CASE("a track end can connect to a bore outside the original pad or via", "[dangling][machining]") {
    // The centre is 0.396 mm from the track end. Only the 0.45 mm bore
    // reaches it. The pad radius is 0.3 mm and the track half width is 0.05 mm.
    for (bool via : {true, false}) {
        for (const std::string layer : {"In1.Cu", "In2.Cu"}) {
            CAPTURE(via, layer);
            Pcb p(true, 2);
            const std::string bore = "(backdrill (size 0.9) (layers B.Cu In2.Cu))";
            if (via)
                p.raw("(via (at 0 0) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (net 1) " + bore + ")");
            else
                p.raw("(footprint P (layer F.Cu) (at 0 0) (pad 1 thru_hole circle (size 0.6 0.6) (drill 0.3) "
                      "(layers *.Cu) (net 1 GND) " + bore + "))");
            p.segment(0.28, 0.28, 4, 0, 0.1, layer, "GND").raw(pad(4, 0, "thru_hole circle", "*.Cu"));
            CHECK(which(p) == (layer == "In2.Cu" ? Which{} : Which{0}));
        }
    }
}

TEST_CASE("chamfered pad ends use the project error on the remaining round corners", "[dangling]") {
    Pcb pcb;
    pcb.segment(14.6, 5.4, 15.2, 4.8, 0.1, "F.Cu", "GND");
    pcb.raw(R"((footprint "C1" (layer "F.Cu") (at 15 5)
                 (pad "1" smd roundrect (at -0.258563 -0.447129 45) (size 1.5 1) (layers "F.Cu")
                   (roundrect_rratio 0.2) (chamfer_ratio 0.2) (chamfer top_left bottom_right) (net 1 "GND"))))");
    const Board board = read_board(pcb.str());
    const auto connectivity = compute_connectivity(board);
    const auto ends = find_dangling(board, connectivity, 5000);
    REQUIRE(ends.size() == 1);
    CHECK(ends.front().pos.x == 14600000);
    CHECK(ends.front().pos.y == 5400000);
    CHECK(find_dangling(board, connectivity, 1000).empty());
}
