// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Rule areas in the checker: keepouts (items_not_allowed), custom disallow rules, and the
// area and courtyard functions of custom rule conditions.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <sstream>
#include <string>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/report.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;

namespace {

Rules rules0() {
    Rules r;
    r.clearance = 200000;
    r.hole_to_hole = 0;
    r.hole_clearance = 0;
    r.edge_clearance = 0;
    return r;
}

std::vector<std::vector<std::string>> names(const Board& b) {
    std::vector<std::vector<std::string>> out;
    for (const auto& l : b.copper_layers) out.push_back({l});
    return out;
}

DrcResult check(const Board& b, const Rules& r, int threads = 1) {
    DrcOptions o;
    o.threads = threads;
    o.propagate_nets = false;
    return run_drc(b, r, o);
}

std::vector<Violation> barred(const DrcResult& r) {
    std::vector<Violation> out;
    for (const auto& v : r.violations)
        if (v.type == "items_not_allowed") out.push_back(v);
    return out;
}

std::string pts(double x0, double y0, double x1, double y1) {
    std::ostringstream s;
    s << "(pts (xy " << x0 << " " << y0 << ") (xy " << x1 << " " << y0 << ") (xy " << x1 << " " << y1 << ") (xy " << x0 << " "
      << y1 << "))";
    return s.str();
}

// A rule area; `bars`: the keepout items not allowed (tracks vias pads copperpour footprints).
std::string area(const std::string& name, const std::string& layers, double x0, double y0, double x1, double y1,
                 const std::string& bars = "", const std::string& uuid = "") {
    std::string k = "(keepout";
    for (const char* w : {"tracks", "vias", "pads", "copperpour", "footprints"})
        k += std::string(" (") + w + (bars.find(w) != std::string::npos ? " not_allowed)" : " allowed)");
    k += ")";
    return "(zone (net 0) (net_name \"\") (layers " + layers + ") (uuid \"" + (uuid.empty() ? "area-" + name : uuid) + "\")" +
           (name.empty() ? std::string() : " (name \"" + name + "\")") + " " + k + " (polygon " + pts(x0, y0, x1, y1) + "))";
}

// A footprint with one 1x1 mm SMD pad at its origin and a courtyard rectangle (local coordinates).
std::string fp(const std::string& ref, double x, double y, double cx0, double cy0, double cx1, double cy1, bool back = false,
               const std::string& extra = "") {
    const std::string s = back ? "B" : "F";
    std::ostringstream o;
    o << "(footprint \"L:" << ref << "\" (layer \"" << s << ".Cu\") (uuid \"fp-" << ref << "\") (at " << x << " " << y
      << ") (property \"Reference\" \"" << ref << "\") (fp_rect (start " << cx0 << " " << cy0 << ") (end " << cx1 << " " << cy1
      << ") (layer \"" << s << ".CrtYd\")) (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"" << s << ".Cu\") (uuid \"pad-" << ref
      << "\")) " << extra << ")";
    return o.str();
}

Rules with_rules(const Board& b, const std::string& text) {
    Rules r = rules0();
    r.custom = std::make_shared<RuleFile>(parse_rule_file(text, names(b)));
    REQUIRE(r.custom->errors.empty());
    for (const auto& rule : r.custom->rules) {
        INFO(rule.name);
        CHECK(rule.not_applied.empty());
    }
    return r;
}

}  // namespace

TEST_CASE("keepouts bar tracks they cross, on their layers", "[drc][keepout]") {
    Pcb p(false);
    p.raw(area("t", "\"F.Cu\"", 5, 5, 15, 15, "tracks"));
    p.raw(area("t2", "\"F.Cu\"", 8, 8, 12, 12, "tracks"));  // a second keepout the same track crosses
    p.segment(2, 10, 18, 10, 0.2, "F.Cu", "A", "cross");
    p.segment(2, 4.9, 18, 4.9, 0.2, "F.Cu", "B", "touch");  // copper ends on the outline
    p.segment(2, 12, 18, 12, 0.2, "B.Cu", "C", "other");
    Board b = read_board(p.str());
    DrcResult r = check(b, rules0());
    auto v = barred(r);
    REQUIRE(v.size() == 1);  // one finding per track
    CHECK(v[0].items[0].kind == ItemKind::Track);
    CHECK(v[0].items[0].index == 0);
    CHECK(v[0].layer == 0);
    CHECK(rule_name(rules0(), v[0]).find("keepout area 't") == 0);
    CHECK_THAT(describe(b, v[0]), ContainsSubstring("items_not_allowed: barred by keepout area 't"));
}

TEST_CASE("keepouts bar through vias, pads, pours and footprints", "[drc][keepout]") {
    Pcb p(false, 2);
    p.raw(area("v", "\"In1.Cu\"", 25, 5, 35, 15, "vias"));
    p.via(28, 8, 0.6, 0.3, "D");                                 // through: barred
    p.via(32, 12, 0.6, 0.3, "E", "F.Cu", "In1.Cu", "blind");     // blind: not a "via" to KiCad
    p.via(35.3, 10, 0.6, 0.3, "F");                              // touches the outline
    p.via(30, 30, 0.6, 0.3, "G");                                // far away
    p.raw(area("p", "\"F.Cu\"", 45, 5, 55, 15, "pads"));
    p.raw(fp("R1", 50, 10, -1, -1, 1, 1));                       // its pad: barred (the footprint isn't)
    p.raw(fp("R2", 55.5, 12, -1, -1, 1, 1));                     // pad touching the outline
    p.raw(area("f", "\"F.Cu\"", 65, 5, 75, 15, "footprints"));
    p.raw(fp("U1", 64, 10, -4, -1, 2, 1));                       // courtyard reaches in: barred
    p.raw(fp("U2", 70, 18, -2, -4, 2, 0, true));                 // on the back: the keepout is F.Cu only
    p.raw(fp("U5", 60, 30, -1, -1, 1, 1));                       // far away
    // A footprint's own keepout bars other footprints, never its own.
    p.raw(fp("U3", 85, 10, -3, -2, 3, 2, false, area("", "\"F.Cu\"", 82, 8, 88, 12, "footprints")));
    p.raw(fp("U4", 85, 15, -2, -4, 2, 1));
    // A stale fill reaching into a pour keepout; an unfilled pour over it.
    p.raw(area("z", "\"In2.Cu\"", 20, 30, 40, 50, "copperpour"));
    p.raw("(zone (net \"GND\") (layer \"In2.Cu\") (uuid \"stale\") (fill yes) (polygon " + pts(15, 45, 25, 52) +
          ") (filled_polygon (layer \"In2.Cu\") " + pts(15, 45, 25, 52) + "))");
    p.raw("(zone (net \"GND\") (layer \"In2.Cu\") (uuid \"hugging\") (fill yes) (polygon " + pts(5, 30, 20, 50) +
          ") (filled_polygon (layer \"In2.Cu\") " + pts(5, 30, 20, 50) + "))");
    p.raw("(zone (net \"GND\") (layer \"In2.Cu\") (uuid \"unfilled\") (polygon " + pts(25, 35, 35, 45) + "))");
    Board b = read_board(p.str());
    DrcResult r = check(b, rules0());
    auto v = barred(r);
    std::vector<std::string> got;
    for (const Violation& x : v) {
        const ItemRef& it = x.items[0];
        switch (it.kind) {
            case ItemKind::Via: got.push_back("via " + b.vias[static_cast<std::size_t>(it.index)].uuid + b.nets[static_cast<std::size_t>(b.vias[static_cast<std::size_t>(it.index)].net)]); break;
            case ItemKind::Pad: got.push_back("pad " + b.pads[static_cast<std::size_t>(it.index)].uuid); break;
            case ItemKind::Footprint: got.push_back("footprint " + b.footprints[static_cast<std::size_t>(it.index)].reference); break;
            case ItemKind::Zone: got.push_back("zone " + b.zones[static_cast<std::size_t>(it.index)].uuid); break;
            default: got.push_back("?");
        }
    }
    std::sort(got.begin(), got.end());
    CHECK(got == std::vector<std::string>{"footprint U1", "footprint U4", "pad pad-R1", "via D", "zone stale"});
    for (const Violation& x : v)
        if (x.items[0].kind == ItemKind::Footprint && b.footprints[static_cast<std::size_t>(x.items[0].index)].reference == "U4") {
            CHECK(x.rule_label == "keepout area of U3");
            CHECK(x.layer == 0);
            CHECK_THAT(describe(b, x), ContainsSubstring("footprint U4"));
        }
}

TEST_CASE("keepouts: teardrops count as tracks, malformed courtyards as none", "[drc][keepout]") {
    Pcb p(false);
    p.raw(area("t", "\"F.Cu\"", 0, 0, 10, 10, "tracks footprints"));
    p.raw("(zone (net \"A\") (layer \"F.Cu\") (uuid \"drop\") (attr (teardrop (type padvia))) (fill yes) (polygon " + pts(4, 4, 6, 6) +
          ") (filled_polygon (layer \"F.Cu\") " + pts(4, 4, 6, 6) + "))");
    // Courtyard lines that don't close.
    p.raw("(footprint \"L:M\" (layer \"F.Cu\") (at 5 5) (property \"Reference\" \"M1\") (fp_line (start -1 -1) (end 1 -1) (layer \"F.CrtYd\")))");
    Board b = read_board(p.str());
    auto v = barred(check(b, rules0()));
    REQUIRE(v.size() == 1);
    CHECK(v[0].items[0].kind == ItemKind::Zone);
}

TEST_CASE("custom disallow rules: kinds, layers, severities, holes", "[drc][dru][keepout]") {
    Pcb p(false, 2);
    p.via(10, 10, 0.6, 0.3, "A");                               // through
    p.via(20, 10, 0.6, 0.3, "B", "F.Cu", "In1.Cu", "blind");    // blind (one outer end)
    p.via(30, 10, 0.6, 0.3, "C", "In1.Cu", "In2.Cu", "blind");  // buried (no outer end)
    p.via(40, 10, 0.3, 0.1, "D", "F.Cu", "In1.Cu", "micro");
    p.via(60, 10, 0.6, 0.3, "Z", "F.Cu", "B.Cu", "blind");      // "blind" outer to outer: a through via to KiCad
    p.segment(0, 20, 10, 20, 0.2, "B.Cu", "E");
    p.raw(fp("U1", 50, 10, -1, -1, 1, 1, true));
    Board b = read_board(p.str());
    auto types = [&](const std::string& rule) {
        Rules r = with_rules(b, "(version 1)\n" + rule + "\n");
        std::vector<std::string> out;
        for (const Violation& v : barred(check(b, r))) {
            std::string what = kind_name(v.items[0].kind);
            if (v.items[0].kind == ItemKind::Via) what += " " + b.nets[static_cast<std::size_t>(b.vias[static_cast<std::size_t>(v.items[0].index)].net)];
            out.push_back(what);
        }
        std::sort(out.begin(), out.end());
        return out;
    };
    CHECK(types("(rule x (constraint disallow via))") == std::vector<std::string>{"via A", "via B", "via C", "via D", "via Z"});
    CHECK(types("(rule x (constraint disallow through_via))") == std::vector<std::string>{"via A", "via Z"});
    CHECK(types("(rule x (constraint disallow blind_via))") == std::vector<std::string>{"via B"});
    CHECK(types("(rule x (constraint disallow buried_via))") == std::vector<std::string>{"via C"});
    CHECK(types("(rule x (constraint disallow micro_via))") == std::vector<std::string>{"via D"});
    CHECK(types("(rule x (constraint disallow hole))") == std::vector<std::string>{"via A", "via B", "via C", "via D", "via Z"});
    CHECK(types("(rule x (constraint disallow track))") == std::vector<std::string>{"track"});
    CHECK(types("(rule x (constraint disallow pad))") == std::vector<std::string>{"pad"});
    CHECK(types("(rule x (constraint disallow footprint))") == std::vector<std::string>{"footprint"});
    CHECK(types("(rule x (layer \"F.Cu\") (constraint disallow track))").empty());     // the track is on B.Cu
    CHECK(types("(rule x (layer \"B.Cu\") (constraint disallow track footprint))") == std::vector<std::string>{"footprint", "track"});
    CHECK(types("(rule x (layer \"F.Cu\") (constraint disallow footprint))").empty());  // its courtyard is on the back
    CHECK(types("(rule x (layer \"B.CrtYd\") (constraint disallow footprint))") == std::vector<std::string>{"footprint"});
    CHECK(types("(rule x (constraint disallow track) (condition \"A.NetName == 'X'\"))").empty());
    CHECK(types("(rule x (severity ignore) (constraint disallow track))").empty());
    // A later rule that doesn't bar it doesn't lift an earlier one; one that matches decides.
    CHECK(types("(rule x (constraint disallow track))\n(rule y (constraint disallow via))") ==
          std::vector<std::string>{"track", "via A", "via B", "via C", "via D", "via Z"});
    Rules r = with_rules(b, "(version 1)\n(rule a (constraint disallow track))\n(rule b (severity warning) (constraint disallow track))\n");
    auto v = barred(check(b, r));
    REQUIRE(v.size() == 1);
    CHECK(rule_name(r, v[0]) == "b");
    CHECK(v[0].severity == "warning");
    CHECK_THAT(describe(b, v[0]), ContainsSubstring("barred by rule 'b'"));
}

TEST_CASE("a rule on the fields of a footprint", "[drc][dru]") {
    Pcb p(false);
    auto part = [&](const std::string& ref, int x, const std::string& voltage) {
        p.raw("(footprint \"L:X\" (layer \"F.Cu\") (at " + std::to_string(x) + " 10) (property \"Reference\" \"" + ref + "\")" + voltage +
              " (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net \"N\")))");
    };
    part("R1", 10, "(property \"Voltage\" \"230V\")");
    part("R2", 20, "(property \"Voltage\" \"12V\")");
    part("R3", 30, "");
    part("R4", 40, "(property \"Voltage\" \"230V\")");
    Board b = read_board(p.str());
    auto found = [&](const std::string& condition, const std::string& what) {
        Rules r = with_rules(b, "(version 1)\n(rule x (condition \"" + condition + "\") (constraint disallow " + what + "))\n");
        std::vector<int> out;
        for (int threads : {1, 4}) {
            DrcResult res = check(b, r, threads);
            std::vector<int> now;
            for (const Violation& v : barred(res)) now.push_back(v.items[0].index);
            if (threads == 1) out = now;
            else CHECK(now == out);
        }
        return out;
    };
    CHECK(found("A.getField('Voltage') == '230V'", "footprint") == std::vector<int>{0, 3});
    CHECK(found("A.getField('Voltage') != '230V'", "footprint") == std::vector<int>{1, 2});
    CHECK(found("A.getField('Voltage') == '230V'", "pad").empty());        // a pad has no fields
    CHECK(found("A.getField('Voltage') == ''", "pad").size() == 4);
}

TEST_CASE("area functions in rule conditions", "[drc][dru][area]") {
    Pcb p(false);
    p.raw(area("fast", "\"F.Cu\" \"B.Cu\"", 5, 5, 25, 25, "", "0000aaaa-0000-4000-8000-000000000001"));
    p.raw(area("other", "\"B.Cu\"", 5, 5, 25, 25));
    p.segment(8, 10, 20, 10, 0.2, "F.Cu", "A1").segment(8, 10.35, 20, 10.35, 0.2, "F.Cu", "A2");  // inside
    p.segment(8, 30, 20, 30, 0.2, "F.Cu", "A3").segment(8, 30.35, 20, 30.35, 0.2, "F.Cu", "A4");  // outside
    p.segment(10, 20, 30, 20, 0.25, "F.Cu", "A5");                                                // crosses its edge
    Board b = read_board(p.str());
    auto count = [](const DrcResult& r, const std::string& t) {
        return std::count_if(r.violations.begin(), r.violations.end(), [&](const Violation& v) { return v.type == t; });
    };
    CHECK(count(check(b, rules0()), "clearance") == 2);
    Rules fast = with_rules(b, "(version 1)\n(rule fast (condition \"A.intersectsArea('fast') && B.intersectsArea('fast')\") "
                               "(constraint clearance (min 0.1mm)))\n");
    DrcResult r = check(b, fast);
    CHECK(count(r, "clearance") == 1);
    CHECK(count(check(b, fast, 4), "clearance") == 1);
    // By uuid, by wildcard, and an area on another layer.
    CHECK(count(check(b, with_rules(b, "(version 1)\n(rule u (condition \"A.intersectsArea('0000aaaa-0000-4000-8000-000000000001')\") (constraint clearance (min 0.1mm)))\n")), "clearance") == 1);
    CHECK(count(check(b, with_rules(b, "(version 1)\n(rule u (condition \"A.intersectsArea('00000000-0000-0000-0000-000000000000')\") (constraint clearance (min 0.1mm)))\n")), "clearance") == 2);
    CHECK(count(check(b, with_rules(b, "(version 1)\n(rule w (condition \"A.intersectsArea('f*')\") (constraint clearance (min 0.1mm)))\n")), "clearance") == 1);
    CHECK(count(check(b, with_rules(b, "(version 1)\n(rule o (condition \"A.intersectsArea('other')\") (constraint clearance (min 0.1mm)))\n")), "clearance") == 2);
    // enclosedByArea: the crossing track isn't enclosed.
    Rules thick = with_rules(b, "(version 1)\n(rule thick (condition \"A.enclosedByArea('fast')\") (constraint track_width (min 0.3mm)))\n");
    CHECK(count(check(b, thick), "track_width") == 2);
    // intersectsKeepout is the same for tracks.
    Rules keep = with_rules(b, "(version 1)\n(rule k (condition \"A.insideArea('fast')\") (constraint track_width (min 0.3mm)))\n");
    CHECK(count(check(b, keep), "track_width") == 3);
}

TEST_CASE("courtyard functions in rule conditions", "[drc][dru][area]") {
    Pcb p(false);
    p.raw(fp("U1", 50, 15, -5, -3, 5, 3));
    p.raw(fp("U2", 50, 40, -5, -3, 5, 3, true));
    p.segment(48, 13, 54, 13, 0.2, "F.Cu", "B1").segment(48, 13.5, 54, 13.5, 0.2, "F.Cu", "B2");   // in U1's courtyard
    p.segment(48, 38, 54, 38, 0.2, "B.Cu", "C1").segment(48, 38.5, 54, 38.5, 0.2, "B.Cu", "C2");   // in U2's (back)
    p.segment(48, 25, 54, 25, 0.2, "F.Cu", "D1").segment(48, 25.5, 54, 25.5, 0.2, "F.Cu", "D2");   // in neither
    Board b = read_board(p.str());
    auto count = [&](const std::string& cond) {
        Rules r = with_rules(b, "(version 1)\n(rule c (condition \"" + cond + "\") (constraint clearance (min 0.5mm)))\n");
        const DrcResult res = check(b, r);
        return std::count_if(res.violations.begin(), res.violations.end(), [](const Violation& v) { return v.type == "clearance"; });
    };
    CHECK(count("A.intersectsCourtyard('U1')") == 1);
    CHECK(count("A.intersectsCourtyard('U*')") == 2);
    CHECK(count("A.intersectsFrontCourtyard('U*')") == 1);
    CHECK(count("A.intersectsBackCourtyard('U*')") == 1);
    CHECK(count("A.intersectsBackCourtyard('U1')") == 0);
    CHECK(count("A.intersectsCourtyard('L:U2')") == 1);  // by library id
    CHECK(count("A.intersectsCourtyard('X9')") == 0);
}

TEST_CASE("area functions for pads, vias, zones and footprints", "[drc][dru][area]") {
    Pcb p(false);
    p.raw(area("box", "\"F.Cu\" \"B.Cu\"", 0, 0, 20, 20));
    p.raw(area("frame", "\"F.Cu\"", 30, 0, 50, 20));
    p.via(5, 5, 0.6, 0.3, "V1");
    p.raw(fp("R1", 10, 10, -1, -1, 1, 1));
    p.raw("(zone (net \"Z\") (layer \"F.Cu\") (uuid \"pour\") (fill yes) (polygon " + pts(2, 12, 8, 18) +
          ") (filled_polygon (layer \"F.Cu\") " + pts(2, 12, 8, 18) + "))");
    p.raw(fp("U9", 40, 10, -2, -2, 2, 2));
    Board b = read_board(p.str());
    auto barred_by = [&](const std::string& rule) {
        Rules r = with_rules(b, "(version 1)\n" + rule + "\n");
        std::vector<std::string> out;
        for (const Violation& v : barred(check(b, r))) out.push_back(kind_name(v.items[0].kind));
        std::sort(out.begin(), out.end());
        return out;
    };
    CHECK(barred_by("(rule x (condition \"A.intersectsArea('box')\") (constraint disallow via pad zone footprint))") ==
          std::vector<std::string>{"footprint", "pad", "via", "zone"});
    CHECK(barred_by("(rule x (condition \"A.enclosedByArea('box')\") (constraint disallow via pad zone footprint))") ==
          std::vector<std::string>{"footprint", "pad", "via", "zone"});
    CHECK(barred_by("(rule x (condition \"A.intersectsKeepout('box')\") (constraint disallow zone))") == std::vector<std::string>{"zone"});
    CHECK(barred_by("(rule x (condition \"A.intersectsArea('frame')\") (constraint disallow via pad zone footprint))") ==
          std::vector<std::string>{"footprint", "pad"});
    CHECK(barred_by("(rule x (condition \"A.intersectsCourtyard('R1')\") (constraint disallow pad))") == std::vector<std::string>{"pad"});
    CHECK(barred_by("(rule x (condition \"A.intersectsCourtyard('U9')\") (constraint disallow footprint))") ==
          std::vector<std::string>{"footprint"});
    CHECK(barred_by("(rule x (condition \"A.intersectsCourtyard('R1')\") (constraint disallow zone))").empty());
    CHECK(barred_by("(rule x (condition \"A.intersectsArea('nothing')\") (constraint disallow via))").empty());
}

TEST_CASE("enclosedByArea: an area on one layer, an item on several", "[drc][dru][area]") {
    // KiCad asks only that the area share a layer with the item; on another layer the item's
    // shape there must still lie inside the outline.
    Pcb p(false);
    p.raw(area("front", "\"F.Cu\"", 0, 0, 10, 10));
    p.via(5, 5, 0.6, 0.3, "V");
    p.segment(5.6, 2, 5.6, 8, 0.2, "B.Cu", "T");  // 0.2 mm from the via, on B.Cu
    Board b = read_board(p.str());
    Rules r = with_rules(b, "(version 1)\n(rule e (condition \"A.enclosedByArea('front')\") (constraint clearance (min 0.5mm)))\n");
    DrcResult res = check(b, r);
    REQUIRE(res.violations.size() == 1);
    CHECK(res.violations[0].type == "clearance");
    CHECK(res.violations[0].layer == 1);
    CHECK(res.violations[0].required == Approx(5e5));
    Rules i = with_rules(b, "(version 1)\n(rule i (condition \"A.intersectsArea('front')\") (constraint clearance (min 0.5mm)))\n");
    CHECK(check(b, i).violations.empty());  // intersectsArea needs the area on the layer under test
}

TEST_CASE("area functions the checker can't answer leave the rule not applied", "[dru][area]") {
    RuleFile f = parse_rule_file("(version 1)\n(rule a (condition \"A.intersectsArea('A')\") (constraint clearance (min 1mm)))\n"
                                 "(rule b (condition \"A.intersectsCourtyard('B')\") (constraint clearance (min 1mm)))\n",
                                 {{"F.Cu"}, {"B.Cu"}});
    REQUIRE(f.rules.size() == 2);
    CHECK_FALSE(f.rules[0].applied());
    CHECK_THAT(f.rules[0].not_applied[0], ContainsSubstring("intersectsArea('A')"));
    CHECK_FALSE(f.rules[1].applied());
}

TEST_CASE("area conditions are evaluated on every layer of a pair", "[drc][dru][area]") {
    // Two through vias inside an area on B.Cu only: the rule holds on B.Cu, not F.Cu.
    Pcb p(false);
    p.raw(area("back", "\"B.Cu\"", 0, 0, 10, 10));
    p.via(5, 5, 0.6, 0.3, "A");
    p.via(5.9, 5, 0.6, 0.3, "B");  // 0.3 mm apart
    Board b = read_board(p.str());
    Rules r = with_rules(b, "(version 1)\n(rule x (condition \"A.intersectsArea('back')\") (constraint clearance (min 0.5mm)))\n");
    DrcResult res = check(b, r);
    REQUIRE(res.violations.size() == 1);
    CHECK(res.violations[0].required == Approx(5e5));
}

TEST_CASE("a pad matching a pad keepout's outline is in it", "[drc][keepout]") {
    Pcb p(false);
    p.raw(area("p", "\"F.Cu\"", 49.5, 9.5, 50.5, 10.5, "pads"));  // exactly the pad below
    p.raw(fp("R1", 50, 10, -1, -1, 1, 1));
    Board b = read_board(p.str());
    auto v = barred(check(b, rules0()));
    REQUIRE(v.size() == 1);
    CHECK(v[0].items[0].kind == ItemKind::Pad);
}

TEST_CASE("NPTH slots as outline: one finding per pad, whatever the pad order", "[drc][edge]") {
    // A 1 x 3 mm NPTH slot and two 0.4 mm pads 0.3 mm from it, slot first or last.
    const std::string slot = "(footprint \"L:S\" (layer \"F.Cu\") (at 0 0) (property \"Reference\" \"S1\") "
                             "(pad \"\" np_thru_hole oval (at 0 0) (size 1 3) (drill oval 1 3) (layers \"*.Cu\")))";
    const std::string pads = "(footprint \"L:P\" (layer \"F.Cu\") (at 0 0) (property \"Reference\" \"P1\") "
                             "(pad \"1\" smd rect (at -1 0) (size 0.4 0.4) (layers \"F.Cu\")) "
                             "(pad \"2\" smd rect (at 1 0) (size 0.4 0.4) (layers \"F.Cu\")))";
    for (bool slot_first : {true, false}) {
        Pcb p(false);
        p.raw(slot_first ? slot : pads);
        p.raw(slot_first ? pads : slot);
        Board b = read_board(p.str());
        Rules r = rules0();
        r.edge_clearance = 500000;
        DrcResult res = check(b, r);
        const auto n = std::count_if(res.violations.begin(), res.violations.end(),
                                     [](const Violation& v) { return v.type == "copper_edge_clearance"; });
        INFO("slot first: " << slot_first);
        CHECK(n == 2);
    }
}

TEST_CASE("custom rules see the component classes of footprints", "[drc][classes]") {
    auto cls = [](const std::string& names) { return "(component_classes " + names + ")"; };
    Pcb p(false);
    p.raw(fp("N1", 10, 10, -2, -2, 2, 2));
    p.raw(fp("C1", 20, 10, -2, -2, 2, 2, false, cls("(class \"one\")")));
    p.raw(fp("C2", 30, 10, -2, -2, 2, 2, false, cls("(class \"two\") (class \"one\")")));
    p.raw(fp("B1", 40, 10, -2, -2, 2, 2, true, cls("(class) (class (x)) (other \"one\")")));
    p.via(21.5, 10, 0.6, 0.3, "V").via(11.5, 10, 0.6, 0.3, "V");
    Board b = read_board(p.str());
    REQUIRE(b.footprints.size() == 4);
    CHECK(b.footprints[0].component_classes.empty());
    CHECK(b.footprints[1].component_classes == std::vector<std::string>{"one"});
    CHECK(b.footprints[2].component_classes == std::vector<std::string>{"two", "one"});
    CHECK(b.footprints[3].component_classes.empty());

    auto found = [&](const std::string& condition, const std::string& what, std::shared_ptr<const ClassAssignments> a = nullptr) {
        Rules r = with_rules(b, "(version 1) (rule x (condition \"" + condition + "\") (constraint disallow " + what + "))");
        r.class_assignments = std::move(a);
        const std::size_t n = barred(check(b, r)).size();
        CHECK(barred(check(b, r, 4)).size() == n);
        return n;
    };
    CHECK(found("A.hasComponentClass('one')", "pad") == 2);
    CHECK(found("A.ComponentClass == 'one,two'", "pad") == 1);
    CHECK(found("A.ComponentClass == ''", "pad") == 2);
    CHECK(found("A.hasComponentClass('two')", "footprint") == 1);
    CHECK(found("A.memberOfFootprint('C1')", "footprint") == 0);  // KiCad: a footprint isn't in itself
    CHECK(found("A.intersectsCourtyard('${Class:one}')", "via") == 1);
    CHECK(found("A.intersectsCourtyard('${Class:two}')", "via") == 0);

    auto a = std::make_shared<ClassAssignments>();
    a->list.push_back({"back", compile_condition("A.Layer == 'B.Cu'", ConditionFor::Assignment)});
    a->list.push_back({"two", compile_condition("A.Reference == '*1' && A.Orientation == 0 deg", ConditionFor::Assignment)});
    CHECK(found("A.hasComponentClass('back')", "pad", a) == 1);
    CHECK(found("A.hasComponentClass('two')", "pad", a) == 4);
    CHECK(found("A.ComponentClass == 'back,two'", "pad", a) == 1);
}

TEST_CASE("KiCad's footprint angles run from -180 to 180", "[drc][classes]") {
    for (const auto& [at, angle] : {std::pair{"0", "0"}, {"90", "90"}, {"180", "180"}, {"-180", "180"}, {"270", "-90"}, {"-270", "90"}, {"450", "90"}}) {
        Pcb p(false);
        p.raw(std::string("(footprint \"L:R\" (layer \"F.Cu\") (at 0 0 ") + at +
              ") (property \"Reference\" \"R1\") (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\")))");
        Board b = read_board(p.str());
        Rules r = with_rules(b, "(version 1) (rule x (condition \"A.hasComponentClass('t')\") (constraint disallow pad))");
        auto a = std::make_shared<ClassAssignments>();
        a->list.push_back({"t", compile_condition(std::string("A.Orientation == ") + angle + " deg", ConditionFor::Assignment)});
        r.class_assignments = a;
        INFO(at);
        CHECK(barred(check(b, r)).size() == 1);
    }
}

TEST_CASE("the outline graphics and slots of a footprint know its component classes", "[drc][classes]") {
    Pcb p(false);
    auto cutout = [](const std::string& ref, double x, const std::string& extra) {
        std::ostringstream o;
        o << "(footprint \"L:" << ref << "\" (layer \"F.Cu\") (at " << x << " 0) (property \"Reference\" \"" << ref << "\") " << extra
          << " (fp_circle (center 0 0) (end 1 0) (layer \"Edge.Cuts\") (uuid \"c" << ref << "\"))"
          << " (pad \"\" np_thru_hole oval (at 5 0) (size 1 2) (drill oval 1 2) (layers \"*.Cu\") (uuid \"s" << ref << "\")))";
        return o.str();
    };
    p.raw(cutout("E1", 0, "(component_classes (class \"cutout\"))"));
    p.raw(cutout("E2", 20, ""));
    for (double x : {0.0, 5.0, 20.0, 25.0}) p.segment(x - 0.5, 1.7, x + 0.5, 1.7, 0.2, "F.Cu", "T");  // 0.6 away
    p.edge_rect(-10, -10, 40, 10);
    Board b = read_board(p.str());
    const auto of = [&](int f) { return std::count_if(b.edges.begin(), b.edges.end(), [&](const EdgeSeg& e) { return e.footprint == f; }); };
    CHECK(of(0) > 0);
    CHECK(of(1) == of(0));
    CHECK(of(-1) == 4);
    Rules r = with_rules(b, "(version 1) (rule c (condition \"A.hasComponentClass('cutout')\") (constraint edge_clearance (min 1mm)))");
    for (int threads : {1, 4}) {
        const DrcResult res = check(b, r, threads);
        REQUIRE(res.violations.size() == 2);
        for (const auto& v : res.violations) {
            CHECK(v.type == "copper_edge_clearance");
            CHECK(v.actual == Approx(600000).margin(30000));
            CHECK(v.pos.x < to_nm(12));
        }
    }
    // To a rule, a milled slot is its pad, not a graphic (checked with KiCad 10.0.9).
    for (const auto& [type, n] : {std::pair{"Pad", 2}, {"Graphic", 2}}) {
        INFO(type);
        const DrcResult res = check(b, with_rules(b, std::string("(version 1) (rule t (condition \"A.Type == '") + type + "'\") (constraint edge_clearance (min 1mm)))"));
        CHECK(res.violations.size() == static_cast<std::size_t>(n));
        for (const auto& v : res.violations) {
            REQUIRE(v.outline >= 0);
            CHECK((v.items[static_cast<std::size_t>(v.outline)].kind == ItemKind::Pad) == (std::string(type) == "Pad"));
        }
    }
}

TEST_CASE("an NPTH hole with no pad around it connects nothing", "[drc][connectivity]") {
    // Two tracks of different nets ending in a 2 mm hole with a 2 mm pad: KiCad leaves them
    // unconnected (different nets, so 0.1 mm apart is a clearance violation).
    Pcb p(false);
    p.raw("(footprint \"L:H\" (layer \"F.Cu\") (at 0 0) (property \"Reference\" \"H1\") "
          "(pad \"\" np_thru_hole circle (at 0 0) (size 2 2) (drill 2) (layers \"*.Cu\")))");
    p.segment(-0.05, 0.5, -0.05, 5, 0.1, "F.Cu", "A");
    p.segment(0.15, 0.5, 0.15, 5, 0.1, "F.Cu", "B");
    Board b = read_board(p.str());
    DrcOptions o;
    o.threads = 1;  // nets propagated, as by default
    DrcResult r = run_drc(b, rules0(), o);
    CHECK(std::count_if(r.violations.begin(), r.violations.end(), [](const Violation& v) { return v.type == "clearance"; }) == 1);
}

TEST_CASE("a pad's hole goes through the board, but meets zones only on the pad's layers", "[drc][holes]") {
    // An NPTH pad on F.Cu only, a B.Cu track 0.1 mm from its hole: KiCad reports the hole
    // clearance on B.Cu. A B.Cu pour over the same hole: not tested (not the pad's layer).
    Pcb p(false);
    p.raw("(footprint \"L:H\" (layer \"F.Cu\") (at 5 0) (property \"Reference\" \"H2\") "
          "(pad \"\" np_thru_hole circle (at 0 0) (size 0.8 0.8) (drill 0.8) (layers \"F.Cu\" \"F.Mask\")))");
    p.segment(5.55, -3, 5.55, 3, 0.1, "B.Cu", "A");
    p.raw("(zone (net \"G\") (layer \"B.Cu\") (uuid \"z\") (fill yes) (polygon (pts (xy 3 -1) (xy 5.2 -1) (xy 5.2 1) (xy 3 1))) "
          "(filled_polygon (layer \"B.Cu\") (pts (xy 3 -1) (xy 5.2 -1) (xy 5.2 1) (xy 3 1))))");
    Board b = read_board(p.str());
    Rules r = rules0();
    r.hole_clearance = 200000;
    DrcResult res = check(b, r);
    REQUIRE(res.violations.size() == 1);
    CHECK(res.violations[0].type == "hole_clearance");
    CHECK(res.violations[0].layer == 1);
    CHECK(res.violations[0].items[0].kind == ItemKind::Track);
}

TEST_CASE("group and sheet membership in the checker", "[drc][dru][groups]") {
    Pcb p(false);
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "A", "1").segment(0, 5, 10, 5, 0.2, "F.Cu", "A", "2");
    p.raw("(via (at 20 0) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net \"A\") (uuid \"3\"))").via(25, 0, 0.6, 0.3, "A");
    auto part = [&](const std::string& ref, const std::string& uuid, double x, const std::string& extra) {
        p.raw("(footprint \"L:F\" (layer \"F.Cu\") (uuid \"" + uuid + "\") (at " + std::to_string(x) + " 20) (property \"Reference\" \"" + ref +
              "\") (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (uuid \"" + uuid + "1\")) " + extra + ")");
    };
    part("U1", "f1", 0, "(sheetname \"/power/\")");
    part("U2", "f2", 10, "(sheetname \"/power/buck/\")");
    part("U3", "f3", 20, "(group \"pins\" (uuid \"a3\") (members \"f31\"))");
    p.raw("(group \"in\" (uuid \"a1\") (members \"1\" \"3\" \"f1\" \"f3\"))").raw("(group \"out\" (uuid \"a2\") (members \"a1\"))");
    const Board b = read_board(p.str());
    auto found = [&](const std::string& condition) {
        const Rules r = with_rules(b, "(version 1) (rule x (condition \"" + condition + "\") (constraint disallow track via pad footprint))");
        std::vector<std::string> out;
        for (const Violation& v : barred(check(b, r))) {
            const auto i = static_cast<std::size_t>(v.items[0].index);
            const ItemKind k = v.items[0].kind;
            std::string what = kind_name(k);
            if (k == ItemKind::Pad) what += " " + b.footprints[static_cast<std::size_t>(b.pads[i].footprint)].reference;
            else if (k == ItemKind::Footprint) what += " " + b.footprints[i].reference;
            else what += " " + std::to_string(i);
            out.push_back(what);
        }
        std::sort(out.begin(), out.end());
        return out;
    };
    using Found = std::vector<std::string>;
    // a pad is in its footprint's group, unless a group inside the footprint has it
    CHECK(found("A.memberOfGroup('in')") == Found{"footprint U1", "footprint U3", "pad U1", "track 0", "via 0"});
    CHECK(found("A.memberOfGroup('out')") == found("A.memberOfGroup('in')"));
    CHECK(found("A.memberOfGroup('pins')") == Found{"pad U3"});
    CHECK(found("A.memberOfSheet('/power')") == Found{"footprint U1", "pad U1"});
    CHECK(found("A.memberOfSheetOrChildren('/power')") == Found{"footprint U1", "footprint U2", "pad U1", "pad U2"});
    CHECK(found("A.memberOfSheet('/')") == Found{"footprint U3", "pad U3"});
}

TEST_CASE("outline graphics and slots as items of a group and of a footprint", "[drc][dru][groups]") {
    // Tracks 0.7 mm from the middle of four outlines: a line in a group, a line, a line of U1 and
    // a slot of U1.
    Pcb p(false);
    p.raw("(gr_line (start 0 0) (end 0 5) (layer \"Edge.Cuts\") (uuid \"1\"))").raw("(gr_line (start 10 0) (end 10 5) (layer \"Edge.Cuts\") (uuid \"2\"))");
    p.raw("(footprint \"L:F\" (layer \"F.Cu\") (uuid \"f1\") (at 20 0) (property \"Reference\" \"U1\") (sheetname \"/io/\")"
          " (fp_line (start 0 0) (end 0 5) (layer \"Edge.Cuts\") (uuid \"3\"))"
          " (pad \"\" np_thru_hole oval (at 10 2.5) (size 1 5) (drill oval 1 5) (layers \"*.Cu\" \"*.Mask\") (uuid \"4\")))");
    p.raw("(group \"edges\" (uuid \"a1\") (members \"1\"))").raw("(group \"parts\" (uuid \"a2\") (members \"f1\"))");
    for (double x : {0.7, 10.7, 20.7, 31.2}) p.segment(x, 1, x, 4, 0.2, "F.Cu", "A");
    const Board b = read_board(p.str());
    auto near = [&](const std::string& condition) {
        const Rules r = with_rules(b, "(version 1) (rule x (condition \"" + condition + "\") (constraint edge_clearance (min 1mm)))");
        std::vector<double> x;
        for (const Violation& v : check(b, r).violations)
            if (v.type == "copper_edge_clearance") x.push_back(std::floor(v.pos.x / 1e7) * 10);
        std::sort(x.begin(), x.end());
        return x;
    };
    CHECK(near("A.memberOfGroup('edges')") == std::vector<double>{0});
    CHECK(near("A.memberOfGroup('parts')") == std::vector<double>{20, 30});
    CHECK(near("A.memberOfSheet('/io')") == std::vector<double>{20, 30});
    CHECK(near("A.memberOfFootprint('U1')") == std::vector<double>{20, 30});
    CHECK(near("A.Type == 'Pad'") == std::vector<double>{30});  // to a rule the slot is a pad
}
