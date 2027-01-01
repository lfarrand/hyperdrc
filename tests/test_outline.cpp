// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// invalid_outline and text_on_edge_cuts. KiCad 10.0.9 confirms positions through
// exclusions (tools/bench.py) or, for a missing outline, the board bounding box
// (tests/kicad/check_kicad.py).
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>
#include <sstream>

#include "../src/outline.hpp"
#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/project.hpp"
#include "hd/report.hpp"
#include "hd/sexpr.hpp"

using namespace hd;

namespace {

// Builds outline graphics; each one's uuid is its number, from 1.
class Edge {
public:
    explicit Edge(std::string kind = "gr", int first = 1) : k_(std::move(kind)), n_(first) {}
    Edge& line(double x0, double y0, double x1, double y1) { return add("line", "(start " + xy(x0, y0) + ") (end " + xy(x1, y1) + ")"); }
    Edge& box(double x0, double y0, double x1, double y1) {
        return line(x0, y0, x1, y0).line(x1, y0, x1, y1).line(x1, y1, x0, y1).line(x0, y1, x0, y0);
    }
    Edge& arc(double x0, double y0, double xm, double ym, double x1, double y1) {
        return add("arc", "(start " + xy(x0, y0) + ") (mid " + xy(xm, ym) + ") (end " + xy(x1, y1) + ")");
    }
    Edge& rect(double x0, double y0, double x1, double y1, const std::string& more = "") {
        return add("rect", "(start " + xy(x0, y0) + ") (end " + xy(x1, y1) + ") (fill no) " + more);
    }
    Edge& circle(double x, double y, double r, const std::string& fill = "(fill no)") {
        return add("circle", "(center " + xy(x, y) + ") (end " + xy(x + r, y) + ") " + fill);
    }
    Edge& points(const std::string& shape, std::initializer_list<std::pair<double, double>> pts, const std::string& more = "") {
        std::string s = "(pts";
        for (const auto& [x, y] : pts) s += " (xy " + xy(x, y) + ")";
        return add(shape, s + ") " + more);
    }
    Edge& raw(const std::string& s) {
        text_ += s + "\n";
        return *this;
    }
    // The text so far, in a footprint; the next graphic is a board one again.
    static std::string footprint(double x, double y, double angle, const std::string& children) {
        return "(footprint \"f\" (layer \"F.Cu\") (at " + xy(x, y) + " " + num(angle) + ")\n" + children + ")";
    }
    const std::string& text() const { return text_; }

private:
    std::string k_, text_;
    int n_;
    static std::string num(double v) {
        std::ostringstream o;
        o.precision(12);
        o << v;
        return o.str();
    }
    static std::string xy(double x, double y) { return num(x) + " " + num(y); }
    Edge& add(const std::string& shape, const std::string& body) {
        return raw("(" + k_ + "_" + shape + " " + body + " (stroke (width 0.05) (type solid)) (layer \"Edge.Cuts\") (uuid \"" + std::to_string(n_++) + "\"))");
    }
};

Board board(const std::string& items) { return read_board(hd::test::Pcb().raw(items).bare()); }

// The findings of the two types: "<detail> @x,y uuids", in mm to 3 decimals. `notes`: how many
// things about the outline the check says it doesn't decide.
std::vector<std::string> found(const std::string& items, const Rules& rules = {}, std::size_t notes = 0) {
    const Board b = board(items);
    std::vector<std::string> out;
    const DrcResult r = run_drc(b, rules);
    CHECK(r.outline_not_checked.size() == notes);
    for (const auto& v : r.violations) {
        if (v.type != std::string(vt::kInvalidOutline) && v.type != std::string(vt::kTextOnEdge)) continue;
        char pos[64];
        std::snprintf(pos, sizeof pos, " @%.3f,%.3f", v.pos.x / 1e6, v.pos.y / 1e6);
        std::string s = v.detail + pos;
        for (const auto& i : v.items)
            s += " " + (i.kind == ItemKind::Outline    ? b.outline[static_cast<std::size_t>(i.index)].uuid
                        : i.kind == ItemKind::EdgeText ? b.edge_texts[static_cast<std::size_t>(i.index)].uuid
                                                       : std::string(kind_name(i.kind)));
        out.push_back(s);
    }
    return out;
}

using Found = std::vector<std::string>;
const std::string kOpen = "(not a closed shape)", kCross = "(self-intersecting)";

}  // namespace

TEST_CASE("outline: a closed outline has no finding", "[outline]") {
    CHECK(found(Edge().box(10, 10, 40, 30).text()).empty());
    CHECK(found(Edge().rect(10, 10, 40, 30).circle(25, 20, 3).text()).empty());
    // Lines and a curve, and arcs, drawn either way round.
    CHECK(found(Edge().line(10, 10, 40, 10).points("curve", {{40, 10}, {45, 15}, {35, 25}, {40, 30}}).line(10, 30, 40, 30).line(10, 30, 10, 10).text()).empty());
    CHECK(found(Edge().line(10, 10, 40, 10).arc(40, 30, 50, 20, 40, 10).line(40, 30, 10, 30).arc(10, 30, 0, 20, 10, 10).text()).empty());
    // An island in a cutout.
    CHECK(found(Edge().rect(10, 10, 60, 60).rect(20, 20, 50, 50, "(radius 2)").circle(35, 35, 5).text()).empty());
}

TEST_CASE("outline: an open outline names its two ends", "[outline]") {
    CHECK(found(Edge().line(10, 10, 40, 10).line(40, 10, 40, 30).line(40, 30, 10, 30).text()) == Found{kOpen + " (gap 19.9500 mm) @10.000,20.000 1 3"});
    // Alone, a graphic is both of the two items.
    CHECK(found(Edge().line(10, 10, 40, 10).text()) == Found{kOpen + " @25.000,10.000 1 1"});
    CHECK(found(Edge().arc(10, 10, 20, 20, 30, 10).text()) == Found{kOpen + " @20.000,15.000 1 1"});
    CHECK(found(Edge().line(10, 10, 40, 10).arc(40, 10, 50, 20, 40, 30).line(40, 30, 10, 30).arc(10, 30.2, 0, 20, 10, 10).text()) ==
          Found{kOpen + " @10.000,30.000 4 3"});
    CHECK(found(Edge().box(10, 10, 40, 30).raw(Edge::footprint(20, 20, 30, Edge("fp", 5).line(0, 0, 3, 0).line(3, 0, 3, 3).text())).text()) ==
          Found{kOpen + " @22.598,19.250 5 6"});
}

TEST_CASE("outline: ends up to 10 um apart are joined", "[outline]") {
    const auto gap = [](double mm) {
        return found(Edge().line(10, 10, 40, 10).line(40, 10, 40, 30).line(40, 30, 10, 30).line(10, 30, 10, 10 + mm).text());
    };
    CHECK(gap(0.005).empty());
    CHECK(gap(0.01).empty());
    CHECK(gap(0.011) == Found{kOpen + " @10.000,10.005 1 4"});  // their widths overlap: no gap to give
    CHECK(gap(1) == Found{kOpen + " (gap 0.9500 mm) @10.000,10.500 1 4"});
}

TEST_CASE("outline: an outline that crosses itself", "[outline]") {
    CHECK(found(Edge().line(10, 10, 40, 30).line(40, 30, 40, 10).line(40, 10, 10, 30).line(10, 30, 10, 10).text()) == Found{kCross + " @25.000,20.000 1"});
    CHECK(found(Edge().points("poly", {{10, 10}, {40, 30}, {40, 10}, {10, 30}}, "(fill no)").text()) == Found{kCross + " @25.000,20.000 1"});
    CHECK(found(Edge().rect(10, 10, 30, 30).rect(20, 20, 40, 40).text()) == Found{kCross + " @25.000,25.000 1 2"});
    CHECK(found(Edge().rect(10, 10, 30, 30).box(28, 15, 33, 18).text()) == Found{kCross + " @29.000,15.000 1 2"});
    CHECK(found(Edge().rect(10, 10, 30, 30).circle(30, 20, 3).text()) == Found{kCross + " @28.500,20.000 1 2", kCross + " @30.000,22.987 1"});
    // KiCad can report two graphics twice, and both findings stay.
    CHECK(found(Edge().rect(10, 10, 40, 30, "(radius 3)").circle(40, 20, 2).text()) ==
          Found{kCross + " @39.000,20.000 1 2", kCross + " @39.000,20.000 1 2", kCross + " @40.000,22.026 1"});
}

TEST_CASE("outline: a graphic too many", "[outline]") {
    CHECK(found(Edge().box(10, 10, 40, 30).line(10, 10, 40, 10).text()) ==
          Found{kCross + " @25.000,10.000 5 1", kCross + " @10.000,10.000 1 4", kOpen + " @10.000,10.000 1 4", kOpen + " @40.000,10.000 1 2"});
    CHECK(found(Edge().box(10, 10, 40, 30).line(40, 10, 45, 5).text()) ==
          Found{kCross + " @40.000,10.000 5 1", kOpen + " @40.000,10.000 1 2", kOpen + " @40.000,10.000 5 1"});
}

TEST_CASE("outline: very small graphics", "[outline]") {
    CHECK(found(Edge()
                    .box(10, 10, 40, 30)
                    .circle(20, 20, 0.0005)
                    .rect(22, 20, 22.0005, 20.0005)
                    .line(24, 20, 24.0005, 20)
                    .arc(26, 20, 26.0002, 20.0002, 26.0004, 20)
                    .text()) == Found{"(circle has null or very small radius: 500 nm) @20.000,20.000 5",
                                      "(rectangle has null or very small size: 707 nm) @22.000,20.000 6",
                                      "(segment has null or very small length: 500 nm) @24.000,20.000 7",
                                      "(arc has null or very small size: 566 nm) @26.000,20.000 8", kCross + " @24.000,20.000 7 7",
                                      kCross + " @40.000,10.000 1 2"});
}

TEST_CASE("outline: a fault that names no graphic", "[outline]") {
    // Found by fuzz_outline: no two graphics here have a distance, so KiCad names none, at (0, 0).
    const Board b = board(Edge().points("poly", {{-12, -12}}, "(fill no)").points("curve", {{-12, -12}, {-12, -12}, {-12, -12}, {-12, -12}}).text());
    const DrcResult r = run_drc(b, {}, {});
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].items.empty());
    CHECK(r.violations[0].detail == kCross);
    CHECK((r.violations[0].pos.x == 0 && r.violations[0].pos.y == 0));
}

TEST_CASE("outline: a footprint's own outline", "[outline]") {
    const std::string rest = Edge().box(10, 10, 40, 30).text();
    const auto slot = [](double x, double pad) {
        return Edge::footprint(x, 20, 30, Edge("fp", 5).rect(-1, -1, 1, 1).text() + "(pad \"1\" smd rect (at " + std::to_string(pad) + " 0 30) (size 1 1) (layers \"F.Cu\"))");
    };
    CHECK(found(rest + slot(20, 4)).empty());
    CHECK(found(rest + slot(40, -4)) == Found{kCross + " (gap 8.5917 mm) @40.183,14.317 5 1"});
    CHECK(found(rest + Edge::footprint(20, 20, 0, Edge("fp", 5).circle(-1, 0, 2).circle(1, 0, 2).text())) == Found{kCross + " @20.000,20.000 5 6"});
    // A pad that only touches the footprint's outline: KiCad decides from its polygon of the pad.
    const DrcResult r = run_drc(board(rest + slot(20, 1.5)), Rules{});
    CHECK(r.outline_not_checked.size() == 1);
    // 0.2 um into it is no doubt for a square pad, and in doubt for a round one.
    CHECK(found(rest + slot(20, 1.4998)).empty());
    CHECK(found(rest + Edge::footprint(20, 20, 30, Edge("fp", 5).rect(-1, -1, 1, 1).text() + "(pad \"1\" smd circle (at 1.4998 0) (size 1 1) (layers \"F.Cu\"))"), {}, 1).empty());
}

TEST_CASE("outline: no outline is a finding about the board", "[outline]") {
    CHECK(found("") == Found{"(no edges found on Edge.Cuts layer) @0.000,0.000 board"});
    CHECK(found("(segment (start 10 10) (end 20 14) (width 0.2) (layer \"F.Cu\") (net 0))") ==
          Found{"(no edges found on Edge.Cuts layer) @15.000,12.000 board"});
    // Text on the layer is no outline.
    CHECK(found("(gr_text \"x\" (at 1 2) (layer \"Edge.Cuts\") (uuid \"t\"))") ==
          Found{"(no edges found on Edge.Cuts layer) @1.000,2.000 board", "text on Edge.Cuts @1.000,2.000 t"});
    CHECK(found(R"((gr_line (start 10 20) (end 50 40) (stroke (width 0.2)) (layer F.SilkS)))") ==
          Found{"(no edges found on Edge.Cuts layer) @30.000,30.000 board"});
    CHECK(found(R"((gr_rect (start 10 20) (end 20 40) (width 0.2) (layer F.Cu))
                   (footprint T (layer F.Cu) (at 40 30)
                     (fp_circle (center 5 0) (end 10 0) (width 0.2) (layer F.Fab))))") ==
          Found{"(no edges found on Edge.Cuts layer) @30.000,30.000 board"});
    CHECK(found(R"((segment (start 10 10) (end 30 10) (width 0.25) (layer F.Cu))
                   (gr_text "t" (at 20 20) (layer F.SilkS) (effects (font (size 1 1) (thickness 0.15)))))") ==
          Found{"(no edges found on Edge.Cuts layer) @20.000,15.362 board"});
    CHECK(found(R"((gr_text "x" (at 1 2) (layer F.SilkS) (effects (font (face "Other")))))", {}, 1) ==
          Found{"(no edges found on Edge.Cuts layer) @1.000,2.000 board"});
}

TEST_CASE("outline: a lone circle needs no intersections", "[outline]") {
    const auto single = run_drc(board(Edge().circle(700, 0, 1100).text()), Rules{});
    CHECK(single.outline_not_checked.empty());
    CHECK(single.violations.empty());
    const auto beyond = run_drc(board(Edge().circle(1500, 0, 1100).text()), Rules{});
    CHECK(beyond.outline_not_checked.size() == 1);
    CHECK(found(Edge().circle(0, 0, 0.001).text()) ==
          Found{"(circle has null or very small radius: 1000 nm) @0.000,0.000 1"});
}

TEST_CASE("outline: crossed cutouts and coordinate limits", "[outline]") {
    // A cutout that starts inside the board and crosses its edge: KiCad cuts it out of the board
    // with polygon operations.
    DrcResult r = run_drc(board(Edge().rect(10, 10, 40, 30).circle(12, 20, 3).text()), Rules{});
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].detail == kCross);
    CHECK(r.outline_not_checked.empty());
    // The crossing holes become one. A separate island inside another hole remains.
    const auto nested = Edge().rect(0, 0, 50, 50).rect(2, 2, 8, 8).rect(5, 5, 10, 10)
                                    .rect(20, 20, 40, 40).rect(22, 22, 25, 25).text();
    const auto joined = check_outline(board(nested), 5000, true);
    CHECK(joined.not_checked.empty());
    CHECK(joined.outer_count == 2);
    CHECK(joined.rings.size() == 4);
    // Too far out, or too large an arc, for the arithmetic.
    for (const auto& e : {Edge().rect(0, 0, 600, 10).text(), Edge().circle(0, 0, 499).circle(-400, 0, 700).text(),
                          Edge().arc(0, 0, 100, 3.3, 200, 0).text()}) {
        r = run_drc(board(e), Rules{});
        CHECK(r.outline_not_checked.size() == 1);
    }
}

TEST_CASE("outline: before KiCad 6", "[outline]") {
    // An arc was its centre, start and angle.
    const std::string half = "(gr_arc (start 10 10) (end 15 10) (angle 180) (layer \"Edge.Cuts\") (width 0.05) (tstamp 1))";
    CHECK(found(half + "(gr_line (start 5 10) (end 15 10) (layer \"Edge.Cuts\") (width 0.05) (tstamp 2))").empty());
    CHECK(found("(gr_arc (start 10 10) (end 15 10) (angle -180) (layer \"Edge.Cuts\") (width 0.05) (tstamp 1))"
                "(gr_line (start 5 10) (end 15 10) (layer \"Edge.Cuts\") (width 0.05) (tstamp 2))").empty());
    CHECK(found(half) == Found{kOpen + " @10.000,12.500 00000000-0000-0000-0000-000000000001 00000000-0000-0000-0000-000000000001"});
}

TEST_CASE("outline: polygons with arcs, fills and turned rectangles", "[outline]") {
    const std::string rest = Edge().box(10, 10, 60, 60).text();
    const std::string arcs = "(gr_poly (pts (xy 20 20) (xy 30 20) (arc (start 30 20) (mid 32 22) (end 30 24)) (xy 20 24)) (stroke (width 0) (type solid)) (fill yes) "
                             "(layer \"Edge.Cuts\") (uuid \"5\"))";
    CHECK(found(rest + arcs).empty());
    CHECK(found(rest + arcs + Edge("gr", 6).circle(20, 22, 1, "(fill yes)").text()).size() == 1);
    CHECK(found(rest + Edge("gr", 5).circle(20, 22, 1, "(fill hatch)").text()).empty());
    CHECK(found(rest + Edge::footprint(35, 35, 45, Edge("fp", 5).rect(3, 2, -3, -2, "(radius 1)").text())).empty());
    CHECK(found(rest + Edge::footprint(35, 35, 90, Edge("fp", 5).rect(-3, -2, 3, 2, "(radius 1)").points("curve", {{4, 0}, {6, 2}, {8, 2}, {10, 0}}).text()))
              .size() == 1);
    CHECK_THROWS_AS(board(Edge().points("curve", {{0, 0}, {1, 1}}).text()), ParseError);
}

TEST_CASE("outline: severities and the project's arc error", "[outline]") {
    const std::string open = Edge().line(10, 10, 40, 10).text() + "(gr_text \"x\" (at 1 2) (layer \"Edge.Cuts\") (uuid \"t\"))";
    Rules rules;
    rules.severities = {{vt::kInvalidOutline, "ignore"}, {vt::kTextOnEdge, "warning"}};
    const DrcResult r = run_drc(board(open), rules);
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations[0].severity == "warning");
    rules.severities = {{vt::kTextOnEdge, "ignore"}};
    CHECK(found(open, rules) == Found{kOpen + " @25.000,10.000 1 1"});
    std::vector<std::string> notes;
    const auto max_error = [&](const std::string& v) {
        Rules p;
        apply_project(parse_json("{\"board\": {\"design_settings\": {\"rules\": {\"max_error\": " + v + "}}}}"), p, notes);
        return p.max_error;
    };
    CHECK(max_error("0.01") == 10000);
    CHECK(max_error("0.00001") == 5000);  // out of KiCad's range: its default
    CHECK(max_error("2") == 5000);
}

TEST_CASE("text on Edge.Cuts", "[outline]") {
    const std::string rest = Edge().box(0, 0, 90, 90).text();
    const std::string on = " (layer \"Edge.Cuts\") (uuid \"t\")", size = " (effects (font (size 1 1) (thickness 0.15)))";
    const auto at = [](const std::string& where) { return Found{"text on Edge.Cuts @" + where + " t"}; };
    CHECK(found(rest + "(gr_text \"x\" (at 15 16 45)" + on + size + ")") == at("15.000,16.000"));
    CHECK(found(rest + "(gr_text \"x\" (at 15 16)" + on + " (effects (font (size 1 1)) (hide yes)))") == at("15.000,16.000"));
    CHECK(found(rest + "(gr_text \"x\" (at 15 16) (layer \"F.SilkS\"))").empty());
    CHECK(found(rest + "(gr_text_box \"x\" (start 15 18) (end 22 23)" + on + ")") == at("15.000,18.000"));
    CHECK(found(rest + "(gr_text_box \"x\" (pts (xy 15 18) (xy 17 16) (xy 19 18) (xy 17 20)) (angle 45)" + on + ")") == at("15.000,18.000"));
    CHECK(found(rest + "(dimension (type aligned)" + on + " (pts (xy 3 4) (xy 9 4)) (height 1))") == at("3.000,4.000"));
    // A dimension has the layer and uuid of its own text, when that comes last.
    CHECK(found(rest + "(dimension (type aligned) (layer \"F.Fab\") (uuid \"d\") (pts (xy 3 4) (xy 9 4)) (gr_text \"6\" (at 6 3)" + on + "))") == at("3.000,4.000"));
    CHECK(found(rest + "(dimension (type aligned) (gr_text \"6\" (at 6 3) (layer \"F.Fab\") (uuid \"d\"))" + on + " (pts (xy 3 4) (xy 9 4)))") == at("3.000,4.000"));
    CHECK(found(rest + "(dimension (type aligned)" + on + " (pts (xy 3 4) (xy 9 4)) (gr_text \"6\" (at 6 3) (layer \"F.Fab\")))").empty());
    CHECK(found(rest + "(dimension 6 (width 0.1)" + on + " (feature1 (pts (xy 3 5) (xy 9 4))))") == at("3.000,5.000"));
    CHECK(found(rest + "(table (column_count 1)" + on + " (cells (table_cell \"a\" (start 5 6) (end 7 8)) (table_cell \"b\" (start 7 6) (end 9 8))))") == at("5.000,6.000"));
    CHECK(found(rest + "(table (column_count 1)" + on + ")") == at("0.000,0.000"));
    CHECK(found(rest + "(barcode (at 7 8 0)" + on + ")") == at("7.000,8.000"));

    const auto fp = [&](double angle, const std::string& child) { return found(rest + Edge::footprint(30, 20, angle, child)); };
    CHECK(fp(30, "(property \"Reference\" \"R1\" (at 1 2 0)" + on + ")") == at("31.866,21.232"));
    CHECK(fp(30, "(property \"My\" \"v\" (at 1 4 0)" + on + " (hide yes))") == at("32.866,22.964"));
    CHECK(fp(30, "(fp_text user \"y\" (at 0 5 0)" + on + ")") == at("32.500,24.330"));
    CHECK(fp(0, "(property \"ki_fp_filters\" \"v\" (at 1 4 0)" + on + ")").empty());
    CHECK(fp(90, "(dimension (type aligned)" + on + " (pts (xy 1 0) (xy 9 4)))") == at("30.000,19.000"));
    // KiCad doesn't look for these two in a footprint.
    CHECK(fp(0, "(barcode (at 7 8 0)" + on + ")").empty());
    CHECK(fp(0, "(table" + on + ")").empty());
    // A text box keeps its first corner, until the turned box is level again.
    const std::string tb = "(fp_text_box \"b\" (start 1 2) (end 4 3)" + on;
    CHECK(fp(0, tb + ")") == at("31.000,22.000"));
    CHECK(fp(90, tb + ")") == at("32.000,19.000"));
    CHECK(fp(30, tb + ")") == at("31.866,21.232"));
}

TEST_CASE("outline findings in the report", "[outline]") {
    const Board b = board(Edge().line(10, 10, 40, 10).line(40, 10, 40, 30).line(40, 30, 10, 30).text() + "(gr_text \"x\" (at 1 2) (layer \"Edge.Cuts\") (uuid \"t\"))");
    const DrcResult r = run_drc(b, Rules{});
    REQUIRE(r.violations.size() == 2);
    CHECK(describe(b, r.violations[0]) == "invalid_outline: (not a closed shape) (gap 19.9500 mm) at (10.000, 20.000) mm: gr_line (line 4) / gr_line (line 6)");
    std::ostringstream o;
    write_json(o, b, Rules{}, r, "b");
    CHECK(o.str().find("\"items\": [{\"kind\": \"edge\", \"net\": \"\", \"layer\": \"Edge.Cuts\", \"uuid\": \"1\", \"line\": 4}") != std::string::npos);
    CHECK(o.str().find("{\"kind\": \"text\", \"net\": \"\", \"layer\": \"Edge.Cuts\", \"uuid\": \"t\", \"line\": 7}") != std::string::npos);
    const Board none = board("");
    CHECK(describe(none, run_drc(none, Rules{}).violations.at(0)) == "invalid_outline: (no edges found on Edge.Cuts layer) at (0.000, 0.000) mm: board");
}

TEST_CASE("outline: a legacy arc can have its midpoint on the chord", "[outline]") {
    const auto items = Edge().rect(0, 0, 80, 10)
        .raw(R"((gr_arc (start 25 5) (end 27 5) (angle 0.01) (layer "Edge.Cuts") (width 0.2) (uuid "2")))")
        .raw(R"((gr_arc (start 35 5) (end 37 5) (angle -0.01) (layer "Edge.Cuts") (width 0.2) (uuid "3")))")
        .text();
    CHECK(found(items) == Found{"(arc has null or very small size: 349 nm) @27.000,5.000 2",
                                "(arc has null or very small size: 349 nm) @37.000,5.000 3",
                                kCross + " @27.000,5.000 2 2", kCross + " @37.000,5.000 3 3"});
}

TEST_CASE("outline: a reversed short chord needs the closest pair for its marker", "[outline]") {
    const auto items = Edge().rect(0, 0, 80, 10)
        .raw(R"((gr_arc (start 25 5) (end 27 7) (angle 0.01) (layer "Edge.Cuts") (width 0.2) (uuid "2")))")
        .raw(R"((gr_arc (start 35 5) (end 37 5) (angle -0.01) (layer "Edge.Cuts") (width 0.2) (uuid "3")))")
        .text();
    CHECK(found(items) == Found{"(arc has null or very small size: 494 nm) @27.000,7.000 2",
                                "(arc has null or very small size: 349 nm) @37.000,5.000 3",
                                kCross + " @27.000,7.000 1 2", kCross + " @37.000,5.000 3 3"});
}

TEST_CASE("outline: legacy arc angles normalize arbitrary finite turns and reject non-finite", "[outline]") {
    for (double angle : {360.0, -360.0, 720.0, -720.0, 1080.0, -1080.0}) {
        CAPTURE(angle);
        const std::string item =
            "(gr_arc (start 20 20) (end 30 20) (angle " + std::to_string(angle) +
            ") (stroke (width 0.05) (type solid)) (layer \"Edge.Cuts\") (uuid \"1\"))";
        CHECK(found(item).empty());
    }
    for (double angle : {90.0, 450.0, 810.0}) {
        CAPTURE(angle);
        const std::string item =
            "(gr_arc (start 20 20) (end 30 20) (angle " + std::to_string(angle) +
            ") (stroke (width 0.05) (type solid)) (layer \"Edge.Cuts\") (uuid \"1\"))" +
            Edge("gr", 2).line(20, 30, 20, 20).line(20, 20, 30, 20).text();
        CHECK(found(item).empty());
    }
    for (double angle : {-90.0, -450.0, -810.0}) {
        CAPTURE(angle);
        const std::string item =
            "(gr_arc (start 20 20) (end 30 20) (angle " + std::to_string(angle) +
            ") (stroke (width 0.05) (type solid)) (layer \"Edge.Cuts\") (uuid \"1\"))" +
            Edge("gr", 2).line(20, 10, 20, 20).line(20, 20, 30, 20).text();
        CHECK(found(item).empty());
    }
    // Extreme finite angles (721, -721, 1e12, +-1e300) normalize in O(1) without hanging or throwing.
    for (const auto* large : {"721", "-721", "1e12", "1e300", "-1e300"}) {
        CAPTURE(large);
        const std::string item =
            std::string("(gr_arc (start 20 20) (end 30 20) (angle ") + large +
            ") (stroke (width 0.05) (type solid)) (layer \"Edge.Cuts\") (uuid \"1\"))";
        const DrcResult r = run_drc(board(item), Rules{});
        CHECK(r.outline_not_checked.empty());
    }
    for (double bad : {std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
                       std::numeric_limits<double>::quiet_NaN()}) {
        CAPTURE(bad);
        Board b = board("");
        OutlineGraphic g;
        g.kind = OutlineGraphic::Kind::LegacyArc;
        g.kind_name = "gr_arc";
        g.uuid = "1";
        g.a = {20e6, 20e6};
        g.b = {30e6, 20e6};
        g.sweep = bad;
        b.outline.push_back(g);
        const DrcResult r = run_drc(b, Rules{});
        REQUIRE(r.outline_not_checked.size() == 1);
        CHECK(r.outline_not_checked[0] == "the board outline has an arc angle out of range");
    }
}
