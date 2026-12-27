// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// The courtyard checks: overlaps, pad holes in a courtyard, malformed and missing courtyards,
// and custom rules' courtyard_clearance.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/cli.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/report.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;

namespace {

std::string rect(double x0, double y0, double x1, double y1, const std::string& side = "F") {
    std::ostringstream s;
    s << "(fp_rect (start " << x0 << " " << y0 << ") (end " << x1 << " " << y1 << ") (layer \"" << side << ".CrtYd\"))";
    return s.str();
}

std::string line(double x0, double y0, double x1, double y1, const std::string& side = "F") {
    std::ostringstream s;
    s << "(fp_line (start " << x0 << " " << y0 << ") (end " << x1 << " " << y1 << ") (layer \"" << side << ".CrtYd\"))";
    return s.str();
}

std::string fp(const std::string& ref, double x, double y, const std::string& body) {
    std::ostringstream o;
    o << "(footprint \"L:" << ref << "\" (layer \"F.Cu\") (uuid \"fp-" << ref << "\") (at " << x << " " << y << ") (property \"Reference\" \""
      << ref << "\") " << body << ")";
    return o.str();
}

std::string pth(const std::string& more = "", const std::string& kind = "thru_hole") {
    return "(pad \"1\" " + kind + " circle (at 0 0) (size 1 1) (drill 0.8) (layers \"*.Cu\") " + more + ")";
}

const std::string kExempt = "(attr allow_missing_courtyard) ";

Rules rules0() {
    Rules r;
    r.clearance = r.hole_to_hole = r.hole_clearance = r.edge_clearance = 0;
    r.severities["missing_courtyard"] = "warning";
    return r;
}

Rules with_rules(const Board& b, const std::string& text) {
    std::vector<std::vector<std::string>> names;
    for (const auto& l : b.copper_layers) names.push_back({l});
    Rules r = rules0();
    r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)\n" + text, names));
    REQUIRE(r.custom->errors.empty());
    for (const auto& rule : r.custom->rules) CHECK(rule.not_applied.empty());
    return r;
}

DrcResult check(const Board& b, const Rules& r = rules0(), int threads = 1) {
    DrcOptions o;
    o.threads = threads;
    return run_drc(b, r, o);
}

// "type ref ref" for each courtyard finding, in the report's order.
std::vector<std::string> found(const Board& b, const DrcResult& r) {
    std::vector<std::string> out;
    for (const Violation& v : r.violations) {
        if (v.type.find("courtyard") == std::string::npos) continue;
        std::string s = v.type;
        for (const ItemRef& i : v.items) {
            const auto idx = static_cast<std::size_t>(i.index);
            s += " " + (i.kind == ItemKind::Pad ? b.footprints[static_cast<std::size_t>(b.pads[idx].footprint)].reference + ".pad" : b.footprints[idx].reference);
        }
        out.push_back(s);
    }
    return out;
}

using List = std::vector<std::string>;

}  // namespace

TEST_CASE("courtyards that overlap, each side for itself", "[drc][courtyard]") {
    Pcb p(false);
    p.raw(fp("A1", 0, 0, rect(-1, -1, 1, 1))).raw(fp("A2", 1.5, 0, rect(-1, -1, 1, 1)));
    p.raw(fp("B1", 10, 0, rect(-1, -1, 1, 1))).raw(fp("B2", 12, 0, rect(-1, -1, 1, 1)));       // a shared edge
    p.raw(fp("C1", 20, 0, rect(-1, -1, 1, 1))).raw(fp("C2", 20, 0, rect(-1, -1, 1, 1, "B")));  // one on each side
    const std::string both = rect(-1, -1, 1, 1) + rect(-1, -1, 1, 1, "B");
    p.raw(fp("D1", 30, 0, both)).raw(fp("D2", 31, 0, both));
    const Board b = read_board(p.str());
    const DrcResult r = check(b);
    CHECK(found(b, r) == List{"courtyards_overlap A1 A2", "courtyards_overlap D1 D2", "courtyards_overlap D1 D2"});
    const Violation& v = r.violations[0];
    CHECK(v.layer == kFrontCourtyard);
    CHECK(v.actual == 0);
    CHECK_THAT(describe(b, v), ContainsSubstring("courtyards_overlap: the courtyards overlap on F.CrtYd at (") && ContainsSubstring("footprint A1"));
    CHECK(r.violations[1].layer != r.violations[2].layer);
    CHECK(r.courtyards_unchecked == 0);

    Rules off = rules0();
    off.severities["courtyards_overlap"] = "ignore";
    CHECK(found(b, check(b, off)).empty());
}

TEST_CASE("pad holes in another footprint's courtyard", "[drc][courtyard]") {
    Pcb p(false);
    p.raw(fp("U1", 0, 0, rect(-2, -2, 2, 2) + pth()));                      // its own hole
    p.raw(fp("H1", 1, 1, kExempt + pth()));
    p.raw(fp("H2", -1, 1, kExempt + pth("", "np_thru_hole")));
    p.raw(fp("H3", 1, -1, kExempt + pth("(property pad_prop_heatsink)")));
    p.raw(fp("H4", 2.395, 0, kExempt + pth()));                             // touches the shrunk courtyard
    p.raw(fp("S1", -1, -1, kExempt + "(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\"))"));
    p.via(0, 1, 0.6, 0.3, "A");
    p.raw(fp("U2", 10, 0, rect(-2, -2, 2, 2) + rect(-2, -2, 2, 2, "B")));  // both sides: one finding
    p.raw(fp("H5", 10, 0, kExempt + pth()));
    p.raw(fp("U3", 20, 0, rect(-2, -2, 2, 2, "B")));                       // a hole goes through to the back
    p.raw(fp("H6", 20, 0, kExempt + pth()));
    const Board b = read_board(p.str());
    const DrcResult r = check(b);
    List got = found(b, r);
    std::sort(got.begin(), got.end());
    CHECK(got == List{"npth_inside_courtyard H2.pad U1", "pth_inside_courtyard H1.pad U1", "pth_inside_courtyard H5.pad U2", "pth_inside_courtyard H6.pad U3"});
    for (const Violation& v : r.violations)
        if (v.type == "pth_inside_courtyard") CHECK_THAT(describe(b, v), ContainsSubstring("a pad's hole is inside another footprint's courtyard on "));

    Rules off = rules0();
    off.severities["pth_inside_courtyard"] = "ignore";
    CHECK(found(b, check(b, off)) == List{"npth_inside_courtyard H2.pad U1"});
    off.severities["npth_inside_courtyard"] = off.severities["courtyards_overlap"] = "ignore";
    CHECK(found(b, check(b, off)).empty());
}

TEST_CASE("malformed and missing courtyards", "[drc][courtyard]") {
    Pcb p(false);
    const std::string open = line(-1, -1, 1, -1) + line(1, -1, 1, 1) + line(1, 1, -1, 1);
    p.raw(fp("O1", 0, 0, open));                                             // the fourth side is not there
    p.raw(fp("G1", 1, 0, rect(-1, -1, 1, 1)));                               // an open one overlaps nothing
    p.raw(fp("X1", 10, 0, line(-1, -1, 1, 1) + line(1, 1, 1, -1) + line(1, -1, -1, 1) + line(-1, 1, -1, -1)));
    p.raw(fp("G2", 9.5, 0, rect(-0.2, -0.2, 0.2, 0.2)));                     // in one half of the bow tie
    p.raw(fp("N1", 20, 0, ""));
    p.raw(fp("N2", 30, 0, kExempt));
    p.raw(fp("N3", 40, 0, rect(-1, -0.004, 1, 0.004)));                      // the shrink leaves nothing
    p.raw(fp("O2", 50, 0, rect(-1, -1, 1, 1) + line(-1, -1, 1, -1, "B")));   // good in front, open behind
    p.raw(fp("G3", 51, 0, rect(-1, -1, 1, 1)));
    const Board b = read_board(p.str());
    const DrcResult r = check(b);
    List got = found(b, r);
    std::sort(got.begin(), got.end());
    CHECK(got == List{"courtyards_overlap O2 G3", "courtyards_overlap X1 G2", "malformed_courtyard O1", "malformed_courtyard O1", "malformed_courtyard O2", "malformed_courtyard X1",
                      "missing_courtyard N1", "missing_courtyard N3"});
    for (const Violation& v : r.violations) {
        const std::string text = describe(b, v);
        if (v.type == "missing_courtyard") {
            CHECK(v.severity == "warning");
            CHECK_THAT(text, ContainsSubstring("missing_courtyard (warning): the footprint has no courtyard at (" ));
        }
        if (v.type == "malformed_courtyard" && text.find("X1") != std::string::npos) CHECK_THAT(text, ContainsSubstring("malformed (self-intersecting) on F.CrtYd"));
        if (v.type == "malformed_courtyard" && text.find("O2") != std::string::npos) CHECK_THAT(text, ContainsSubstring("malformed (not a closed shape) on B.CrtYd"));
    }
    Rules plain = rules0();
    plain.severities.erase("missing_courtyard");  // KiCad's default: ignored
    plain.severities["malformed_courtyard"] = "ignore";
    CHECK(found(b, check(b, plain)).size() == 2);
}

TEST_CASE("courtyards that differ from KiCad's triangles by too little to tell are not checked", "[drc][courtyard]") {
    // Corners 20 nm apart in a hole's outline, and an overlap of 50 nm.
    const std::string ring = rect(0, 0, 4, 4) + "(fp_poly (pts (xy 1 1) (xy 3 1) (xy 3 2) (xy 3 2.00002) (xy 3 3) (xy 1 3)) (layer \"F.CrtYd\"))";
    for (const auto& [x, unknown] : {std::pair{3.98995, true}, std::pair{3.98, false}}) {
        Pcb p(false);
        p.raw(fp("R1", 0, 0, ring));
        p.raw("(footprint \"L:E\" (layer \"F.Cu\") (uuid \"fp-E1\") (at 0 0) (property \"Reference\" \"E1\") (fp_rect (start " + std::to_string(x) +
              " 1) (end 6 2) (layer \"F.CrtYd\")))");
        const Board b = read_board(p.str());
        const DrcResult r = check(b);
        CHECK(r.courtyards_unchecked == (unknown ? 2u : 0u));
        CHECK(found(b, r).size() == (unknown ? 0u : 1u));
    }
}

TEST_CASE("a malformed courtyard on either side takes the footprint out of every area", "[drc][courtyard][keepout]") {
    Pcb p(false);
    p.raw("(zone (net 0) (net_name \"\") (layers \"F.Cu\") (uuid \"k\") (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) "
          "(footprints not_allowed)) (polygon (pts (xy -3 -3) (xy 13 -3) (xy 13 3) (xy -3 3))))");
    p.raw(fp("O1", 0, 0, rect(-1, -1, 1, 1) + line(-1, -1, 1, -1, "B")));
    p.raw(fp("G1", 10, 0, rect(-1, -1, 1, 1)));
    const Board b = read_board(p.str());
    int barred = 0;
    for (const Violation& v : check(b).violations)
        if (v.type == "items_not_allowed") {
            ++barred;
            CHECK(b.footprints[static_cast<std::size_t>(v.items[0].index)].reference == "G1");
        }
    CHECK(barred == 1);
}

TEST_CASE("courtyard_clearance rules", "[drc][courtyard][dru]") {
    Pcb p(false);
    p.raw(fp("N1", 0, 0, rect(-1, -1, 1, 1))).raw(fp("N2", 2.4, 0, rect(-1, -1, 1, 1)));    // 0.41 mm after the shrink
    p.raw(fp("O1", 10, 0, rect(-1, -1, 1, 1))).raw(fp("O2", 11, 0, rect(-1, -1, 1, 1) + pth()));
    const std::string back = rect(-1, -1, 1, 1, "B");
    p.raw(fp("K1", 20, 0, back)).raw(fp("K2", 22.4, 0, back));
    const Board b = read_board(p.str());
    const std::string hole = "pth_inside_courtyard O2.pad O1", over = "courtyards_overlap O1 O2";
    CHECK(found(b, check(b)) == List{over, hole});

    SECTION("a wider clearance, with the rule's severity") {
        const Rules r = with_rules(b, "(rule wide (severity warning) (condition \"A.Reference == 'N1'\") (constraint courtyard_clearance (min 0.5mm)))");
        const DrcResult d = check(b, r);
        CHECK(found(b, d) == List{"courtyards_overlap N1 N2", over, hole});
        const Violation& v = d.violations[0];
        CHECK(v.actual == Approx(410000));
        CHECK(v.required == Approx(500000));
        CHECK(v.severity == "warning");
        CHECK(rule_name(r, v).find("wide") != std::string::npos);
        CHECK_THAT(describe(b, v), ContainsSubstring("0.410 mm < 0.500 mm on F.CrtYd"));
    }
    SECTION("exactly the clearance is enough") {
        CHECK(found(b, check(b, with_rules(b, "(rule at (constraint courtyard_clearance (min 0.41mm)))"))).size() == 2);
        CHECK(found(b, check(b, with_rules(b, "(rule over (constraint courtyard_clearance (min 0.410001mm)))"))).size() == 4);
    }
    SECTION("a layer") {
        CHECK(found(b, check(b, with_rules(b, "(rule rear (layer \"B.Cu\") (constraint courtyard_clearance (min 0.5mm)))"))) ==
              List{over, "courtyards_overlap K1 K2", hole});
    }
    SECTION("below 0, or ignored: neither overlaps nor holes") {
        CHECK(found(b, check(b, with_rules(b, "(rule neg (condition \"A.Reference == 'O1'\") (constraint courtyard_clearance (min -1mm)))"))).empty());
        CHECK(found(b, check(b, with_rules(b, "(rule off (severity ignore) (condition \"A.Reference == 'O2'\") (constraint courtyard_clearance (min 1mm)))"))).empty());
    }
}

TEST_CASE("many courtyards: each pair once, the same for any thread count", "[drc][courtyard]") {
    Pcb p(false);
    std::size_t want = 0;
    constexpr int n = 14;
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j) {
            std::ostringstream ref;
            ref << "R" << i << "x" << j;
            p.raw(fp(ref.str(), i * 1.5, j * 3, rect(-1, -1, 1, 1)));
            want += i + 1 < n;
        }
    p.raw(fp("BIG", 50, 20, rect(-25, -25, 25, 25)));  // spans many cells and touches none of the others
    const Board b = read_board(p.str());
    const DrcResult one = check(b);
    CHECK(found(b, one).size() == want);
    const auto text = [&](const DrcResult& r) {
        std::string s;
        for (const Violation& v : r.violations) s += describe(b, v) + "\n";
        return s;
    };
    CHECK(text(one) == text(check(b, rules0(), 4)));
}

TEST_CASE("a courtyard that is not read as KiCad reads it is listed as not checked", "[drc][courtyard][cli]") {
    const std::string curve = "(fp_curve (pts (xy -1 -1) (xy 0 -2) (xy 1 -2) (xy 1 -1)) (layer \"F.CrtYd\"))";
    const std::string round = "(fp_rect (start -1 -1) (end 1 1) (radius 0.2) (layer \"F.CrtYd\"))";
    const std::string text = "(fp_text user \"x\" (at 0 0) (layer \"F.CrtYd\"))";
    for (const auto& [body, bad] : {std::pair{curve, true}, std::pair{round, true}, std::pair{rect(0, 0, 2, 2) + rect(1, 1, 3, 3), true},
                                    std::pair{text + rect(-1, -1, 1, 1), false}}) {
        Pcb p(false);
        p.raw(fp("U1", 5, 5, body));
        p.edge_rect(-20, -20, 30, 30);
        const Board b = read_board(p.str());
        const DrcResult r = check(b);
        INFO(body);
        CHECK(r.courtyards_unchecked == (bad ? 1u : 0u));
        CHECK(found(b, r).empty());

        const auto board = hd::test::write_tmp("courtyard_unread.kicad_pcb", p.str());
        const auto report = hd::test::tmp_dir() / "courtyard_unread.json";
        std::ostringstream out, err;
        const int rc = run_cli({"--input", board.string(), "--report", report.string()}, out, err);
        CHECK(rc == (bad ? kExitIncomplete : kExitClean));
        const bool noted = hd::test::read_file(report).find("courtyards not fully checked: 1 footprint(s)") != std::string::npos;
        CHECK(noted == bad);
        CHECK_THAT(hd::test::read_file(report), ContainsSubstring(bad ? "\"courtyards_not_checked\": 1" : "\"courtyards_not_checked\": 0"));
    }
    // With every courtyard check off, there is nothing left unchecked.
    Pcb p(false);
    p.raw(fp("U1", 5, 5, curve));
    Rules off;
    for (const char* t : {"courtyards_overlap", "pth_inside_courtyard", "npth_inside_courtyard", "malformed_courtyard"}) off.severities[t] = "ignore";
    CHECK(check(read_board(p.str()), off).courtyards_unchecked == 0);
}

TEST_CASE("an arc in a courtyard polygon is placed after KiCad's lines are made of it", "[board][courtyard]") {
    Pcb p(false);
    p.raw("(footprint \"L:P\" (layer \"F.Cu\") (uuid \"u\") (at 10 0 90) (property \"Reference\" \"P\") (fp_poly (pts (xy -1 0) "
          "(arc (start 0 -1) (mid 1 0) (end 0 1))) (layer \"F.CrtYd\")))");
    const Board b = read_board(p.str());
    REQUIRE(b.footprints[0].courtyard[0].size() == 1);
    const auto& pts = b.footprints[0].courtyard[0][0].pts;
    CHECK(pts.size() > 20);
    double top = 0;
    for (const Vec& v : pts) top = std::min(top, v.y);
    CHECK(top == Approx(-1e6).margin(600));  // the arc's middle points up once turned
}
