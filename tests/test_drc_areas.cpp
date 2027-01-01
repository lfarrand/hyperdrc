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
    return hd::test::ignore_dangling(r);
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

TEST_CASE("enclosedByArea needs a nonempty track polygon", "[drc][dru][area]") {
    Pcb p(false);
    p.raw(area("assembly", "\"F.Cu\"", 3, 3, 35, 26));
    p.segment(8, 6, 18, 6, 0.000001, "F.Cu", "thin");
    p.segment(8, 8, 18, 8, 0.000002, "F.Cu", "wide");
    p.arc(8, 16, 13, 11, 18, 16, 0.000001, "F.Cu", "curve");
    Board b = read_board(p.str());
    Rules r = with_rules(b, "(version 1)\n(rule fine (condition \"A.enclosedByArea('assembly')\") (constraint track_width (min 0.1mm)))\n");
    std::vector<int> tracks;
    for (const auto& v : check(b, r).violations) {
        if (v.type != "track_width") continue;
        REQUIRE(v.items.size() == 1);
        tracks.push_back(v.items.front().index);
    }
    std::sort(tracks.begin(), tracks.end());
    CHECK(tracks == std::vector<int>{1, 2});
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
    // A footprint's front courtyard is the one on its own side (KiCad: IsFlipped() ? B_Cu : F_Cu).
    CHECK(count("A.intersectsFrontCourtyard('U*')") == 2);
    CHECK(count("A.intersectsFrontCourtyard('U2')") == 1);
    CHECK(count("A.intersectsBackCourtyard('U*')") == 0);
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

TEST_CASE("enclosedByArea tests the outside via polygon at the project error", "[drc][dru][area]") {
    Pcb p(false);
    p.raw(R"((zone (net 0) (layers "F.Cu" "B.Cu") (name "fast")
        (keepout (vias allowed))
        (polygon (pts (xy 39.782199 45.187434) (xy 37.074431 48.386396)
                      (xy 33.875469 45.678628) (xy 36.583237 42.479666)))))");
    p.via(35, 44.5444, 0.25, 0.1, "V");
    const Board b = read_board(p.str());
    Rules r = with_rules(b, R"rule((version 1)
        (rule inside (condition "A.enclosedByArea('fast')") (constraint disallow via)))rule");
    r.max_error = 5000;
    CHECK(barred(check(b, r)).empty());
    r.max_error = 100;
    CHECK(barred(check(b, r)).size() == 1);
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

namespace {

// A pour whose fill is given apart from its outline.
std::string pour(const std::string& net, const std::string& layer, const std::string& outline, const std::string& fill,
                 const std::string& id) {
    return "(zone (net \"" + net + "\") (layer \"" + layer + "\") (uuid \"" + id + "\") (fill yes) (polygon " + outline +
           ") (filled_polygon (layer \"" + layer + "\") " + fill + "))";
}

// The uuids of the items of each finding of a type, under one rule.
std::vector<std::string> found(const Board& b, const std::string& rule, const std::string& type, int threads = 1) {
    std::vector<std::string> out;
    for (const Violation& v : check(b, with_rules(b, "(version 1)\n" + rule + "\n"), threads).violations) {
        if (v.type != type) continue;
        std::string s;
        for (const ItemRef& r : v.items) {
            const std::size_t i = static_cast<std::size_t>(r.index);
            const std::string id = r.kind == ItemKind::Track ? b.tracks[i].uuid : r.kind == ItemKind::Via ? b.vias[i].uuid
                                   : r.kind == ItemKind::Zone ? b.zones[i].uuid : r.kind == ItemKind::Pad ? b.pads[i].uuid
                                   : r.kind == ItemKind::Edge ? b.edges[i].uuid : b.footprints[i].uuid;
            s += (s.empty() ? "" : "+") + id;
        }
        out.push_back(s);
    }
    std::sort(out.begin(), out.end());
    return out;
}

using Found = std::vector<std::string>;

}  // namespace

TEST_CASE("'A' and 'B' as an area: a pour of the pair", "[drc][dru][area]") {
    // Three pours with the same fill, a track 0.4 mm left of each: inside the outline, crossing
    // it, and outside it.
    Pcb p(false, 2);
    p.raw(pour("P", "F.Cu", pts(0, 0, 8, 10), pts(2, 2, 6, 8), "in"));
    p.segment(1.5, 3, 1.5, 7, 0.2, "F.Cu", "T1", "t-in");
    p.raw(pour("P", "F.Cu", pts(11.5, 0, 18, 10), pts(12, 2, 16, 8), "cross"));
    p.segment(11.5, 3, 11.5, 7, 0.2, "F.Cu", "T2", "t-cross");
    p.raw(pour("P", "F.Cu", pts(22, 0, 28, 10), pts(22, 2, 26, 8), "out"));
    p.segment(21.5, 3, 21.5, 7, 0.2, "F.Cu", "T3", "t-out");
    Board b = read_board(p.str());
    auto under = [&](const std::string& cond, int threads = 1) {
        return found(b, "(rule x (condition \"" + cond + "\") (constraint clearance (min 0.5mm)))", "clearance", threads);
    };
    const Found meets{"t-cross+cross", "t-in+in"}, inside{"t-in+in"};
    for (int threads : {1, 4}) {
        CHECK(under("A.intersectsArea('B')", threads) == meets);
        CHECK(under("B.intersectsArea('A')", threads) == meets);
        CHECK(under("A.intersectsKeepout('B')", threads) == meets);
        CHECK(under("A.insideArea('B')", threads) == meets);
        CHECK(under("A.enclosedByArea('B')", threads) == inside);
    }
    CHECK(under("A.intersectsArea('A')").empty());
    CHECK(under("B.enclosedByArea('B')").empty());
    CHECK(under("A.intersectsCourtyard('B')").empty());
    CHECK(under("A.intersectsArea('B') && A.NetName == 'P'").empty());  // the pour isn't in the track
    CHECK(under("A.intersectsArea('B') && B.NetName == 'P'") == meets);
    CHECK(found(b, "(rule x (condition \"A.intersectsArea('A') || A.intersectsArea('B')\") (constraint disallow track zone))",
                "items_not_allowed").empty());  // one item: no pair
}

TEST_CASE("'A' and 'B' as an area: on the layer under test, and between pours", "[drc][dru][area]") {
    Pcb p(false, 2);
    p.raw("(via (at 5 5) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net \"V\") (uuid \"via\"))");
    p.raw(pour("P", "In1.Cu", pts(4, 0, 12, 10), pts(5.7, 2, 11, 8), "over"));
    p.raw(pour("P", "In2.Cu", pts(5.7, 2, 11, 8), pts(5.7, 2, 11, 8), "beside"));
    // Two pours, one in the corner of the other's L, 0.3 mm apart; outlines overlapping or not.
    auto ell = [](double x) {
        std::ostringstream s;
        s << "(pts (xy " << x << " 20) (xy " << x + 10 << " 20) (xy " << x + 10 << " 21) (xy " << x + 1 << " 21) (xy " << x + 1
          << " 30) (xy " << x << " 30))";
        return s.str();
    };
    p.raw(pour("Q", "F.Cu", pts(0, 20, 10, 30), ell(0), "l1"));
    p.raw(pour("R", "F.Cu", pts(3, 23, 7, 27), pts(1.3, 21.3, 6, 26), "s1"));
    p.raw(pour("Q", "F.Cu", ell(20), ell(20), "l2"));
    p.raw(pour("R", "F.Cu", pts(23, 23, 27, 27), pts(21.3, 21.3, 26, 26), "s2"));
    p.raw("(zone (net 0) (net_name \"\") (layers \"F.Cu\") (uuid \"none\") (name \"none\") (fill yes))");  // no outline
    Board b = read_board(p.str());
    auto under = [&](const std::string& cond) {
        return found(b, "(rule x (condition \"" + cond + "\") (constraint clearance (min 0.5mm)))", "clearance");
    };
    CHECK(under("A.intersectsArea('B') && A.NetName == 'V'") == Found{"via+over"});
    CHECK(under("A.intersectsArea('B') && A.NetName == 'R'") == Found{"l1+s1"});
    CHECK(under("A.intersectsKeepout('B') && A.NetName == 'R'") == Found{"l1+s1"});
    CHECK(under("A.enclosedByArea('B') && A.NetName == 'R'") == Found{"l1+s1"});
    CHECK(under("A.enclosedByArea('B') && A.NetName == 'Q'").empty());
}

TEST_CASE("'A' as a courtyard: a footprint's own", "[drc][dru][area]") {
    Pcb p(false);
    p.raw(fp("F", 5, 5, -2, -2, 2, 2));
    p.raw(fp("B", 15, 5, -2, -2, 2, 2, true));
    p.raw("(footprint \"L:X\" (layer \"F.Cu\") (uuid \"fp-X\") (at 25 5) (property \"Reference\" \"X\") (fp_rect (start -2 -2) (end 2 2) "
          "(stroke (width 0.05)) (layer \"B.CrtYd\")))");   // on the front, a courtyard on the back only, no pads
    p.raw("(footprint \"L:N\" (layer \"F.Cu\") (uuid \"fp-N\") (at 35 5) (property \"Reference\" \"N\") "
          "(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (uuid \"pad-N\")))");  // no courtyard
    Board b = read_board(p.str());
    auto under = [&](const std::string& cond) {
        return found(b, "(rule x (condition \"" + cond + "\") (constraint disallow footprint pad))", "items_not_allowed");
    };
    CHECK(under("A.intersectsCourtyard('A')") == Found{"fp-B", "fp-F", "fp-X"});
    CHECK(under("A.insideCourtyard('A')") == Found{"fp-B", "fp-F", "fp-X"});
    // The front courtyard is the footprint's own front: the back of the board for one placed there.
    CHECK(under("A.intersectsFrontCourtyard('A')") == Found{"fp-B", "fp-F"});
    CHECK(under("A.insideFrontCourtyard('A')") == Found{"fp-B", "fp-F"});
    CHECK(under("A.intersectsBackCourtyard('A')") == Found{"fp-X"});
    CHECK(under("A.insideBackCourtyard('A')") == Found{"fp-X"});
    CHECK(under("A.intersectsCourtyard('B')").empty());  // no other item, and not the footprint B
    CHECK(under("A.intersectsArea('A')").empty());
}

TEST_CASE("thin courtyards collapsed by shrink or triangulation do not hit footprint predicates", "[drc][areas]") {
    // Seeds 69, 170, 174: courtyards <= 10 um collapse to empty after the 5 um shrink;
    // a 10.01 um courtyard shrinks to 10 nm and produces zero triangles in KiCad, so
    // SHAPE_POLY_SET::Collide returns false for footprints (SH_COMPOUND) while a
    // straight track (SH_SEGMENT) still tests the shrunk polygon directly.
    Board b = read_board(R"((kicad_pcb (version 20240108) (layers (0 "F.Cu" signal) (2 "B.Cu" signal))
        (net 0 "") (net 1 "A")
        (gr_rect (start -10 -10) (end 50 30) (layer "Edge.Cuts"))
        (footprint "L:C" (layer "B.Cu") (at 5 5 180) (uuid "fp-sliver") (property "Reference" "C0") (attr allow_missing_courtyard)
            (fp_rect (start -2 -0.005005) (end 2 0.005005) (stroke (width 0.05)) (fill no) (layer "F.CrtYd")))
        (footprint "L:C" (layer "F.Cu") (at 15 5) (uuid "fp-8um") (property "Reference" "C1") (attr allow_missing_courtyard)
            (fp_rect (start -1 -0.004) (end 1 0.004) (stroke (width 0.05)) (fill no) (layer "B.CrtYd")))
        (footprint "L:C" (layer "F.Cu") (at 25 5) (uuid "fp-10um") (property "Reference" "C2") (attr allow_missing_courtyard)
            (fp_poly (pts (xy -2 -0.005) (xy 2 -0.005) (xy 2 0.005) (xy -2 0.005)) (stroke (width 0.05)) (fill no) (layer "B.CrtYd")))
        (footprint "L:C" (layer "F.Cu") (at 35 5) (uuid "fp-ok") (property "Reference" "C3") (attr allow_missing_courtyard)
            (fp_rect (start -1 -0.006) (end 1 0.006) (stroke (width 0.05)) (fill no) (layer "B.CrtYd")))
        (segment (start 4 5) (end 6 5) (width 0.2) (layer "F.Cu") (net 1) (uuid "trk-sliver"))
        (segment (start 14 5) (end 16 5) (width 0.2) (layer "F.Cu") (net 1) (uuid "trk-8um"))
    ))");
    auto disallow = [&](const std::string& cond, const std::string& what) {
        Rules r;
        r.custom = std::make_shared<RuleFile>(parse_rule_file(
            "(version 1) (rule p (condition \"" + cond + "\") (constraint disallow " + what + "))", {{"F.Cu"}, {"B.Cu"}}));
        std::vector<std::string> uuids;
        for (const Violation& v : run_drc(b, r).violations)
            if (v.type == vt::kNotAllowed) uuids.push_back(v.items.front().kind == ItemKind::Footprint
                                                                    ? b.footprints[static_cast<std::size_t>(v.items.front().index)].uuid
                                                                    : b.tracks[static_cast<std::size_t>(v.items.front().index)].uuid);
        return uuids;
    };
    CHECK(disallow("A.insideBackCourtyard('A')", "footprint") == std::vector<std::string>{"fp-ok"});
    CHECK(disallow("A.insideCourtyard('A')", "footprint") == std::vector<std::string>{"fp-ok"});
    CHECK(disallow("A.intersectsBackCourtyard('A')", "footprint") == std::vector<std::string>{"fp-ok"});
    // Straight track (SH_SEGMENT) still hits the 10 nm shrunk courtyard of C0, but not C1 (empty).
    CHECK(disallow("A.intersectsBackCourtyard('C0')", "track") == std::vector<std::string>{"trk-sliver"});
    CHECK(disallow("A.intersectsBackCourtyard('C1')", "track").empty());
}

TEST_CASE("circular/oval pads require triangles and multi-outline courtyards drop discarded outlines", "[drc][areas]") {
    // Reproducers: inversecircle, inverseoval, multitrack4000, mixedrect5005.
    Board b = read_board(R"((kicad_pcb (version 20241229) (layers (0 "F.Cu" signal) (2 "B.Cu" signal))
        (net 0 "") (net 1 "N1")
        (gr_rect (start -5 -5) (end 60 20) (layer "Edge.Cuts"))
        (footprint "L:S" (layer "F.Cu") (at 10 5) (uuid "fp-single") (property "Reference" "S1") (attr allow_missing_courtyard)
            (fp_rect (start -1.5 -0.005005) (end 1.5 0.005005) (stroke (width 0.05)) (fill no) (layer "B.CrtYd")))
        (footprint "L:P" (layer "F.Cu") (at 10 5) (uuid "fp-pads") (property "Reference" "P1") (attr allow_missing_courtyard)
            (pad "1" smd circle (at -0.5 0) (size 0.4 0.4) (layers "F.Cu") (uuid "pad-circle"))
            (pad "2" smd oval (at 0.5 0) (size 0.6 0.4) (layers "F.Cu") (uuid "pad-oval")))
        (footprint "L:M4" (layer "F.Cu") (at 25 5) (uuid "fp-m4") (property "Reference" "M4") (attr allow_missing_courtyard)
            (fp_rect (start 3 -1) (end 5 1) (stroke (width 0.05)) (fill no) (layer "B.CrtYd"))
            (fp_rect (start -1.5 -0.004) (end 1.5 0.004) (stroke (width 0.05)) (fill no) (layer "B.CrtYd")))
        (segment (start 24 5) (end 26 5) (width 0.2) (layer "F.Cu") (net 1) (uuid "trk-m4"))
        (via (at 25 5) (size 0.6) (drill 0.3) (layers "F.Cu" "B.Cu") (net 1) (uuid "via-m4"))
        (footprint "L:M5" (layer "F.Cu") (at 40 5) (uuid "fp-m5") (property "Reference" "M5") (attr allow_missing_courtyard)
            (fp_rect (start 3 -1) (end 5 1) (stroke (width 0.05)) (fill no) (layer "B.CrtYd"))
            (fp_rect (start -1.5 -0.005005) (end 1.5 0.005005) (stroke (width 0.05)) (fill no) (layer "B.CrtYd")))
        (footprint "L:MR" (layer "F.Cu") (at 40 5) (uuid "fp-mr") (property "Reference" "MR") (attr allow_missing_courtyard)
            (pad "1" smd rect (at 0 0) (size 0.4 0.4) (layers "F.Cu") (uuid "pad-m5-rect"))
            (pad "2" smd circle (at 4 0) (size 0.4 0.4) (layers "F.Cu") (uuid "pad-m5-surv")))
        (segment (start 39 5) (end 41 5) (width 0.2) (layer "F.Cu") (net 1) (uuid "trk-m5"))
        (arc (start 39 6) (mid 40 5) (end 41 6) (width 0.2) (layer "F.Cu") (net 1) (uuid "arc-m5"))
    ))");
    auto disallow = [&](const std::string& cond, const std::string& what) {
        Rules r;
        r.custom = std::make_shared<RuleFile>(parse_rule_file(
            "(version 1) (rule p (condition \"" + cond + "\") (constraint disallow " + what + "))", {{"F.Cu"}, {"B.Cu"}}));
        std::vector<std::string> uuids;
        for (const Violation& v : run_drc(b, r).violations) {
            if (v.type != vt::kNotAllowed) continue;
            const auto& it = v.items.front();
            if (it.kind == ItemKind::Pad) uuids.push_back(b.pads[static_cast<std::size_t>(it.index)].uuid);
            else if (it.kind == ItemKind::Track) uuids.push_back(b.tracks[static_cast<std::size_t>(it.index)].uuid);
            else if (it.kind == ItemKind::Via) uuids.push_back(b.vias[static_cast<std::size_t>(it.index)].uuid);
        }
        return uuids;
    };
    // Circular and oval pads use SHAPE_COMPOUND and do NOT hit a zero-triangle 10.01 um courtyard.
    CHECK(disallow("A.intersectsBackCourtyard('S1')", "pad").empty());
    CHECK(disallow("A.memberOfFootprint('P1') && !A.intersectsBackCourtyard('S1')", "pad") ==
          std::vector<std::string>{"pad-circle", "pad-oval"});
    // Multi-outline M4: 8 um outline collapses; track and via over it do NOT hit.
    CHECK(disallow("A.intersectsBackCourtyard('M4')", "track").empty());
    CHECK(disallow("A.intersectsBackCourtyard('M4')", "via").empty());
    // Multi-outline M5: 10.01 um outline has 0 triangles (rect pad and arc miss it, straight track hits it),
    // while the surviving 2 mm outline still hits pad-m5-surv!
    CHECK(disallow("A.intersectsBackCourtyard('M5')", "pad") == std::vector<std::string>{"pad-m5-surv"});
    CHECK(disallow("A.intersectsBackCourtyard('M5')", "track") == std::vector<std::string>{"trk-m5"});
}

TEST_CASE("hole in one courtyard outline does not restore a separate thin outline or a thin frame", "[drc][areas]") {
    // Reproducers: invholemixedrect5005, holemixedrect5005, holemixedcircle5005, plus 10 nm wall frame around a hole.
    Board b = read_board(R"((kicad_pcb (version 20241229) (layers (0 "F.Cu" signal) (2 "B.Cu" signal))
        (net 0 "") (net 1 "N1")
        (gr_rect (start -5 -5) (end 55 20) (layer "Edge.Cuts"))
        (footprint "L:H1" (layer "F.Cu") (at 15 5) (uuid "fp-h1") (property "Reference" "H1") (attr allow_missing_courtyard)
            (fp_rect (start 3 -1) (end 5 1) (stroke (width 0.05)) (fill no) (layer "B.CrtYd"))
            (fp_rect (start 3.4 -0.6) (end 4.6 0.6) (stroke (width 0.05)) (fill no) (layer "B.CrtYd"))
            (fp_rect (start -1.5 -0.005005) (end 1.5 0.005005) (stroke (width 0.05)) (fill no) (layer "B.CrtYd")))
        (footprint "L:X1" (layer "F.Cu") (at 15 5) (uuid "fp-x1") (property "Reference" "X1") (attr allow_missing_courtyard)
            (pad "1" smd rect (at 0 0) (size 0.4 0.4) (layers "F.Cu") (uuid "pad-sliver"))
            (pad "2" smd circle (at 4 0) (size 0.4 0.4) (layers "F.Cu") (uuid "pad-in-hole"))
            (pad "3" smd rect (at 4.8 0) (size 0.2 0.2) (layers "F.Cu") (uuid "pad-on-rim")))
        (footprint "L:F1" (layer "F.Cu") (at 35 5) (uuid "fp-f1") (property "Reference" "F1") (attr allow_missing_courtyard)
            (fp_rect (start -1.01001 -1.01001) (end 1.01001 1.01001) (stroke (width 0.05)) (fill no) (layer "B.CrtYd"))
            (fp_rect (start -1.00000 -1.00000) (end 1.00000 1.00000) (stroke (width 0.05)) (fill no) (layer "B.CrtYd")))
        (footprint "L:X2" (layer "F.Cu") (at 36.005 5) (uuid "fp-x2") (property "Reference" "X2") (attr allow_missing_courtyard)
            (pad "1" smd rect (at 0 0) (size 0.4 0.4) (layers "F.Cu") (uuid "pad-thin-frame")))
        (segment (start 14 5) (end 16 5) (width 0.2) (layer "F.Cu") (net 1) (uuid "trk-sliver"))
    ))");
    auto disallow = [&](const std::string& cond, const std::string& what) {
        Rules r;
        r.custom = std::make_shared<RuleFile>(parse_rule_file(
            "(version 1) (rule p (condition \"" + cond + "\") (constraint disallow " + what + "))", {{"F.Cu"}, {"B.Cu"}}));
        std::vector<std::string> uuids;
        for (const Violation& v : run_drc(b, r).violations) {
            if (v.type != vt::kNotAllowed) continue;
            const auto& it = v.items.front();
            if (it.kind == ItemKind::Pad) uuids.push_back(b.pads[static_cast<std::size_t>(it.index)].uuid);
            else if (it.kind == ItemKind::Track) uuids.push_back(b.tracks[static_cast<std::size_t>(it.index)].uuid);
        }
        return uuids;
    };
    // Only pad-on-rim hits H1: pad-sliver misses the discarded 10.01 um outline, and pad-in-hole sits in the hole.
    CHECK(disallow("A.memberOfFootprint('X1') && A.intersectsBackCourtyard('H1')", "pad") ==
          std::vector<std::string>{"pad-on-rim"});
    CHECK(disallow("A.memberOfFootprint('X1') && !A.intersectsBackCourtyard('H1')", "pad") ==
          std::vector<std::string>{"pad-sliver", "pad-in-hole"});
    // Straight track (SH_SEGMENT) still hits the 10 nm shrunk sliver of H1.
    CHECK(disallow("A.intersectsBackCourtyard('H1')", "track") == std::vector<std::string>{"trk-sliver"});
    // 10 nm wall frame around a hole produces zero triangles, so pad-thin-frame does not hit F1.
    CHECK(disallow("A.memberOfFootprint('X2') && A.intersectsBackCourtyard('F1')", "pad").empty());
    CHECK(disallow("A.memberOfFootprint('X2') && !A.intersectsBackCourtyard('F1')", "pad") ==
          std::vector<std::string>{"pad-thin-frame"});
}

TEST_CASE("courtyard hole bridging matches KiCad horizontal leftward fracture", "[drc][areas]") {
    // Reproducers: invsinglecorner10, singlecorner10, corner10, nwcorner10, asym10, stagger10,
    // plus diamond10 (slanted edges), swcorner10, and singlecorner25 controls.
    Board b = read_board(R"((kicad_pcb (version 20241229) (layers (0 "F.Cu" signal) (2 "B.Cu" signal))
        (net 0 "")
        (gr_rect (start -5 -5) (end 120 20) (layer "Edge.Cuts"))
        (footprint "L:NW10" (layer "F.Cu") (at 10 5) (uuid "fp-nw10") (property "Reference" "NW10") (attr allow_missing_courtyard)
            (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.05)) (fill no) (layer "B.CrtYd"))
            (fp_rect (start -1.989990 -1.989990) (end 1 1) (stroke (width 0.05)) (fill no) (layer "B.CrtYd")))
        (footprint "L:XNW10" (layer "F.Cu") (at 10 5) (uuid "fp-xnw10") (property "Reference" "XNW10") (attr allow_missing_courtyard)
            (pad "1" smd rect (at -1.995 0) (size 0.12 0.12) (layers "F.Cu") (uuid "nw10-left"))
            (pad "2" smd rect (at 1.995 0) (size 0.12 0.12) (layers "F.Cu") (uuid "nw10-right"))
            (pad "3" smd rect (at 0 -1.995) (size 0.12 0.12) (layers "F.Cu") (uuid "nw10-top"))
            (pad "4" smd rect (at 0 1.995) (size 0.12 0.12) (layers "F.Cu") (uuid "nw10-bot"))
            (pad "5" smd rect (at 0 0) (size 0.12 0.12) (layers "F.Cu") (uuid "nw10-hole")))
        (footprint "L:NW25" (layer "F.Cu") (at 25 5) (uuid "fp-nw25") (property "Reference" "NW25") (attr allow_missing_courtyard)
            (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.05)) (fill no) (layer "B.CrtYd"))
            (fp_rect (start -1.989975 -1.989975) (end 1 1) (stroke (width 0.05)) (fill no) (layer "B.CrtYd")))
        (footprint "L:XNW25" (layer "F.Cu") (at 25 5) (uuid "fp-xnw25") (property "Reference" "XNW25") (attr allow_missing_courtyard)
            (pad "1" smd rect (at -1.995 0) (size 0.12 0.12) (layers "F.Cu") (uuid "nw25-left")))
        (footprint "L:SW10" (layer "F.Cu") (at 40 5) (uuid "fp-sw10") (property "Reference" "SW10") (attr allow_missing_courtyard)
            (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.05)) (fill no) (layer "B.CrtYd"))
            (fp_rect (start -1.989990 -1) (end 1 1.989990) (stroke (width 0.05)) (fill no) (layer "B.CrtYd")))
        (footprint "L:XSW10" (layer "F.Cu") (at 40 5) (uuid "fp-xsw10") (property "Reference" "XSW10") (attr allow_missing_courtyard)
            (pad "1" smd rect (at -1.995 0) (size 0.12 0.12) (layers "F.Cu") (uuid "sw10-left"))
            (pad "2" smd rect (at 1.995 0) (size 0.12 0.12) (layers "F.Cu") (uuid "sw10-right"))
            (pad "3" smd rect (at 0 -1.995) (size 0.12 0.12) (layers "F.Cu") (uuid "sw10-top"))
            (pad "4" smd rect (at 0 1.995) (size 0.12 0.12) (layers "F.Cu") (uuid "sw10-bot")))
        (footprint "L:ASYM10" (layer "F.Cu") (at 55 5) (uuid "fp-asym10") (property "Reference" "ASYM10") (attr allow_missing_courtyard)
            (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.05)) (fill no) (layer "B.CrtYd"))
            (fp_poly (pts (xy -1.989990 -1.989990) (xy 0.9 -1.989990) (xy 1 0.1) (xy -0.1 1) (xy -1.989990 1))
                (stroke (width 0.05)) (fill no) (layer "B.CrtYd")))
        (footprint "L:XASYM10" (layer "F.Cu") (at 55 5) (uuid "fp-xasym10") (property "Reference" "XASYM10") (attr allow_missing_courtyard)
            (pad "1" smd rect (at -1.995 0) (size 0.12 0.12) (layers "F.Cu") (uuid "asym10-left"))
            (pad "2" smd rect (at 1.995 0) (size 0.12 0.12) (layers "F.Cu") (uuid "asym10-right"))
            (pad "3" smd rect (at 0 -1.995) (size 0.12 0.12) (layers "F.Cu") (uuid "asym10-top"))
            (pad "4" smd rect (at 0 1.995) (size 0.12 0.12) (layers "F.Cu") (uuid "asym10-bot")))
        (footprint "L:STAG10" (layer "F.Cu") (at 70 5) (uuid "fp-stag10") (property "Reference" "STAG10") (attr allow_missing_courtyard)
            (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.05)) (fill no) (layer "B.CrtYd"))
            (fp_rect (start -1.989990 -1.989990) (end -0.005005 1) (stroke (width 0.05)) (fill no) (layer "B.CrtYd"))
            (fp_rect (start 0.005005 -1) (end 1.989990 1.989990) (stroke (width 0.05)) (fill no) (layer "B.CrtYd")))
        (footprint "L:XSTAG10" (layer "F.Cu") (at 70 5) (uuid "fp-xstag10") (property "Reference" "XSTAG10") (attr allow_missing_courtyard)
            (pad "1" smd rect (at -1.995 0) (size 0.12 0.12) (layers "F.Cu") (uuid "stag10-left"))
            (pad "2" smd rect (at 1.995 0) (size 0.12 0.12) (layers "F.Cu") (uuid "stag10-right"))
            (pad "3" smd rect (at 0 -1.995) (size 0.12 0.12) (layers "F.Cu") (uuid "stag10-top"))
            (pad "4" smd rect (at 0 1.995) (size 0.12 0.12) (layers "F.Cu") (uuid "stag10-bot"))
            (pad "5" smd rect (at 0 0) (size 0.12 0.12) (layers "F.Cu") (uuid "stag10-mid"))
            (pad "6" smd rect (at 0 0.7) (size 0.12 0.12) (layers "F.Cu") (uuid "stag10-up"))
            (pad "7" smd rect (at 0 -0.7) (size 0.12 0.12) (layers "F.Cu") (uuid "stag10-dn")))
        (footprint "L:DIA10" (layer "F.Cu") (at 85 5) (uuid "fp-dia10") (property "Reference" "DIA10") (attr allow_missing_courtyard)
            (fp_poly (pts (xy -2 0) (xy 0 -2) (xy 2 0) (xy 0 2)) (stroke (width 0.05)) (fill no) (layer "B.CrtYd"))
            (fp_poly (pts (xy -1.985844 0) (xy 0 -1.985844) (xy 1.985844 0) (xy 0 1.985844)) (stroke (width 0.05)) (fill no) (layer "B.CrtYd")))
        (footprint "L:XDIA10" (layer "F.Cu") (at 85 5) (uuid "fp-xdia10") (property "Reference" "XDIA10") (attr allow_missing_courtyard)
            (pad "1" smd rect (at 1 1) (size 0.12 0.12) (layers "F.Cu") (uuid "dia10-se"))
            (pad "2" smd rect (at -1 1) (size 0.12 0.12) (layers "F.Cu") (uuid "dia10-sw")))
    ))");
    auto hits = [&](const std::string& cond) {
        Rules r;
        r.custom = std::make_shared<RuleFile>(parse_rule_file(
            "(version 1) (rule p (condition \"" + cond + "\") (constraint disallow pad))", {{"F.Cu"}, {"B.Cu"}}));
        std::vector<std::string> uuids;
        for (const Violation& v : run_drc(b, r).violations)
            if (v.type == vt::kNotAllowed) uuids.push_back(b.pads[static_cast<std::size_t>(v.items.front().index)].uuid);
        return uuids;
    };
    // singlecorner10 / invsinglecorner10 / corner10 / nwcorner10: 10 nm left wall drops when bridged left.
    CHECK(hits("A.memberOfFootprint('XNW10') && A.intersectsBackCourtyard('NW10')") ==
          std::vector<std::string>{"nw10-right", "nw10-top", "nw10-bot"});
    CHECK(hits("A.memberOfFootprint('XNW10') && !A.intersectsBackCourtyard('NW10')") ==
          std::vector<std::string>{"nw10-left", "nw10-hole"});
    // singlecorner25 control: 25 nm left wall survives.
    CHECK(hits("A.memberOfFootprint('XNW25') && A.intersectsBackCourtyard('NW25')") ==
          std::vector<std::string>{"nw25-left"});
    // swcorner10 control: hole bridges from bottom-left (min y, min x last), keeping all 4 walls.
    CHECK(hits("A.memberOfFootprint('XSW10') && A.intersectsBackCourtyard('SW10')") ==
          std::vector<std::string>{"sw10-left", "sw10-right", "sw10-top", "sw10-bot"});
    // asym10: left wall drops, other three walls survive.
    CHECK(hits("A.memberOfFootprint('XASYM10') && A.intersectsBackCourtyard('ASYM10')") ==
          std::vector<std::string>{"asym10-right", "asym10-top", "asym10-bot"});
    // stagger10: two holes sorted left-to-right; left 10 nm wall drops, 6 pads hit.
    CHECK(hits("A.memberOfFootprint('XSTAG10') && A.intersectsBackCourtyard('STAG10')") ==
          std::vector<std::string>{"stag10-right", "stag10-top", "stag10-bot", "stag10-mid", "stag10-up", "stag10-dn"});
    // diamond10: slanted edges bridged via rescale_int drop all thin-frame triangles.
    CHECK(hits("A.memberOfFootprint('XDIA10') && A.intersectsBackCourtyard('DIA10')").empty());
}

TEST_CASE("large multi-hole courtyards (>500 edges) triangulate cleanly and un-triangulable courtyards fail closed", "[drc][areas]") {
    // Reproducers: inverse500, inverse501, direct501, bridge124, bridge125, plus a 600-edge outline.
    auto make_many_holes = [](int extra_holes, bool clip_last_corner) {
        std::string rects =
            " (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.05)) (fill no) (layer \"B.CrtYd\"))"
            " (fp_rect (start -1.989990 -1.989990) (end 1 1) (stroke (width 0.05)) (fill no) (layer \"B.CrtYd\"))";
        int added = 0;
        for (int j = 0; j < 32 && added < extra_holes; ++j) {
            for (int i = 0; i < 5 && added < extra_holes; ++i) {
                const double x = 1.12 + i * 0.16;
                const double y = -1.9 + j * 0.115;
                ++added;
                if (clip_last_corner && added == extra_holes) {
                    rects += " (fp_poly (pts (xy " + std::to_string(x) + " " + std::to_string(y) + ") (xy " +
                             std::to_string(x + 0.08) + " " + std::to_string(y) + ") (xy " + std::to_string(x + 0.08) +
                             " " + std::to_string(y + 0.06) + ") (xy " + std::to_string(x + 0.06) + " " +
                             std::to_string(y + 0.08) + ") (xy " + std::to_string(x) + " " + std::to_string(y + 0.08) +
                             ")) (stroke (width 0.05)) (fill no) (layer \"B.CrtYd\"))";
                } else {
                    rects += " (fp_rect (start " + std::to_string(x) + " " + std::to_string(y) + ") (end " +
                             std::to_string(x + 0.08) + " " + std::to_string(y + 0.08) +
                             ") (stroke (width 0.05)) (fill no) (layer \"B.CrtYd\"))";
                }
            }
        }
        return read_board(
            "(kicad_pcb (version 20241229) (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal)) (net 0 \"\")"
            " (gr_rect (start -5 -5) (end 30 20) (layer \"Edge.Cuts\"))"
            " (footprint \"L:C1\" (layer \"F.Cu\") (at 15 5) (uuid \"fp-c1\") (property \"Reference\" \"C1\")"
            "  (attr allow_missing_courtyard)" +
            rects +
            ")"
            " (footprint \"L:X1\" (layer \"F.Cu\") (at 15 5) (uuid \"fp-x1\") (property \"Reference\" \"X1\")"
            "  (attr allow_missing_courtyard)"
            "  (pad \"1\" smd rect (at -1.995 0) (size 0.12 0.12) (layers \"F.Cu\") (uuid \"pad-left\"))))");
    };
    // 123 extra holes = 500 edges (inverse500), clipped = 501 edges (inverse501), 150 extra holes = 608 edges.
    for (auto [n_holes, clip] : {std::pair{123, false}, std::pair{123, true}, std::pair{125, false}, std::pair{150, false}}) {
        CAPTURE(n_holes, clip);
        const Board b = make_many_holes(n_holes, clip);
        Rules inv_rules;
        inv_rules.custom = std::make_shared<RuleFile>(parse_rule_file(
            "(version 1) (rule p (condition \"A.memberOfFootprint('X1') && !A.intersectsBackCourtyard('C1')\") (constraint disallow pad))",
            {{"F.Cu"}, {"B.Cu"}}));
        const DrcResult inv = run_drc(b, inv_rules);
        CHECK(inv.courtyards_unchecked == 0);
        CHECK(barred(inv).size() == 1);

        Rules dir_rules;
        dir_rules.custom = std::make_shared<RuleFile>(parse_rule_file(
            "(version 1) (rule p (condition \"A.memberOfFootprint('X1') && A.intersectsBackCourtyard('C1')\") (constraint disallow pad))",
            {{"F.Cu"}, {"B.Cu"}}));
        const DrcResult dir = run_drc(b, dir_rules);
        CHECK(dir.courtyards_unchecked == 0);
        CHECK(barred(dir).empty());
    }
    // Fail-closed: a self-crossing bow-tie courtyard with near corners cannot be triangulated safely,
    // so querying it with a pad sets courtyards_unchecked and emits no spurious findings for either
    // direct or negated rules in both full runs and --only items_not_allowed.
    const Board bow = read_board(R"((kicad_pcb (version 20241229) (layers (0 "F.Cu" signal) (2 "B.Cu" signal)) (net 0 "")
        (gr_rect (start -5 -5) (end 30 20) (layer "Edge.Cuts"))
        (footprint "L:B1" (layer "F.Cu") (at 10 5) (uuid "fp-b1") (property "Reference" "B1") (attr allow_missing_courtyard)
            (fp_line (start 0 0) (end 4 4) (stroke (width 0.05)) (layer "B.CrtYd"))
            (fp_line (start 4 4) (end 4 2.00002) (stroke (width 0.05)) (layer "B.CrtYd"))
            (fp_line (start 4 2.00002) (end 4 2) (stroke (width 0.05)) (layer "B.CrtYd"))
            (fp_line (start 4 2) (end 4 0) (stroke (width 0.05)) (layer "B.CrtYd"))
            (fp_line (start 4 0) (end 0 4) (stroke (width 0.05)) (layer "B.CrtYd"))
            (fp_line (start 0 4) (end 0 0) (stroke (width 0.05)) (layer "B.CrtYd")))
        (footprint "L:X1" (layer "F.Cu") (at 10 5) (uuid "fp-x1") (property "Reference" "X1") (attr allow_missing_courtyard)
            (pad "1" smd rect (at 1 2) (size 0.4 0.4) (layers "F.Cu") (uuid "pad-bow")))
    ))");
    DrcOptions only_opt;
    only_opt.checks = CheckSet::none();
    only_opt.checks.add(vt::kNotAllowed);
    for (const char* cond : {"A.memberOfFootprint('X1') && A.intersectsBackCourtyard('B1')",
                             "A.memberOfFootprint('X1') && !A.intersectsBackCourtyard('B1')"}) {
        CAPTURE(cond);
        Rules bow_rules;
        bow_rules.custom = std::make_shared<RuleFile>(parse_rule_file(
            std::string("(version 1) (rule p (condition \"") + cond + "\") (constraint disallow pad))", {{"F.Cu"}, {"B.Cu"}}));
        const DrcResult full = run_drc(bow, bow_rules);
        CHECK(full.courtyards_unchecked >= 1);
        CHECK(barred(full).empty());
        const DrcResult only = run_drc(bow, bow_rules, only_opt);
        CHECK(only.courtyards_unchecked >= 1);
        CHECK(barred(only).empty());
    }
    // Boundary at 20,000 vs 20,001 edges (direct20000, direct20001, over):
    // 20,000 edges triangulates cleanly; 20,001 edges fails closed with 0 findings for both direct and negated rules.
    auto make_big_limit = [](bool over_limit) {
        std::string rects;
        rects.reserve(600000);
        rects += " (fp_rect (start -2 -2) (end 15 2) (stroke (width 0.05)) (fill no) (layer \"B.CrtYd\"))"
                 " (fp_rect (start -1.989990 -1.989990) (end 1 1) (stroke (width 0.05)) (fill no) (layer \"B.CrtYd\"))";
        int added = 0;
        for (int j = 0; j < 50 && added < 4998; ++j) {
            for (int i = 0; i < 100 && added < 4998; ++i) {
                const double x = 1.12 + i * 0.13, y = -1.9 + j * 0.076;
                ++added;
                if (over_limit && added == 4998) {
                    rects += " (fp_poly (pts (xy " + std::to_string(x) + " " + std::to_string(y) + ") (xy " +
                             std::to_string(x + 0.06) + " " + std::to_string(y) + ") (xy " + std::to_string(x + 0.06) +
                             " " + std::to_string(y + 0.026) + ") (xy " + std::to_string(x + 0.05) + " " +
                             std::to_string(y + 0.036) + ") (xy " + std::to_string(x) + " " + std::to_string(y + 0.036) +
                             ")) (stroke (width 0.05)) (fill no) (layer \"B.CrtYd\"))";
                } else {
                    rects += " (fp_rect (start " + std::to_string(x) + " " + std::to_string(y) + ") (end " +
                             std::to_string(x + 0.06) + " " + std::to_string(y + 0.036) +
                             ") (stroke (width 0.05)) (fill no) (layer \"B.CrtYd\"))";
                }
            }
        }
        return read_board(
            "(kicad_pcb (version 20241229) (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal)) (net 0 \"\")"
            " (gr_rect (start -5 -5) (end 35 20) (layer \"Edge.Cuts\"))"
            " (footprint \"L:C1\" (layer \"F.Cu\") (at 15 5) (uuid \"fp-c1\") (property \"Reference\" \"C1\")"
            "  (attr allow_missing_courtyard)" +
            rects +
            ")"
            " (footprint \"L:X1\" (layer \"F.Cu\") (at 15 5) (uuid \"fp-x1\") (property \"Reference\" \"X1\")"
            "  (attr allow_missing_courtyard)"
            "  (pad \"1\" smd rect (at -1.995 0) (size 0.12 0.12) (layers \"F.Cu\") (uuid \"pad-left\"))))");
    };
    Rules dir_rule, inv_rule;
    dir_rule.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1) (rule p (condition \"A.memberOfFootprint('X1') && A.intersectsBackCourtyard('C1')\") (constraint disallow pad))",
        {{"F.Cu"}, {"B.Cu"}}));
    inv_rule.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1) (rule p (condition \"A.memberOfFootprint('X1') && !A.intersectsBackCourtyard('C1')\") (constraint disallow pad))",
        {{"F.Cu"}, {"B.Cu"}}));
    const Board b20000 = make_big_limit(false);
    const DrcResult r20000_dir = run_drc(b20000, dir_rule);
    CHECK(r20000_dir.courtyards_unchecked == 0);
    CHECK(barred(r20000_dir).empty());
    const DrcResult r20000_inv = run_drc(b20000, inv_rule);
    CHECK(r20000_inv.courtyards_unchecked == 0);
    CHECK(barred(r20000_inv).size() == 1);

    const Board b20001 = make_big_limit(true);
    for (const Rules* rr : {&dir_rule, &inv_rule}) {
        const DrcResult full = run_drc(b20001, *rr);
        CHECK(full.courtyards_unchecked == 1);
        CHECK(barred(full).empty());
        const DrcResult only = run_drc(b20001, *rr, only_opt);
        CHECK(only.courtyards_unchecked == 1);
        CHECK(barred(only).empty());
    }
    // Kleene 3-valued boolean symmetry when an unknown courtyard is the left or right operand
    // (orleft/orright, notand/notandright, and either/eitherunknownfirst).
    for (const auto& [cond, want] : std::vector<std::pair<const char*, std::size_t>>{
             {"A.intersectsBackCourtyard('B1') || A.memberOfFootprint('X1')", 1},
             {"A.memberOfFootprint('X1') || A.intersectsBackCourtyard('B1')", 1},
             {"!(A.intersectsBackCourtyard('B1') && A.memberOfFootprint('Z9'))", 1},
             {"!(A.memberOfFootprint('Z9') && A.intersectsBackCourtyard('B1'))", 1},
             {"A.intersectsBackCourtyard('B1') && A.memberOfFootprint('Z9')", 0},
             {"A.memberOfFootprint('Z9') && A.intersectsBackCourtyard('B1')", 0},
             {"!(A.intersectsBackCourtyard('B1') || A.memberOfFootprint('Z9'))", 0},
             {"!(A.memberOfFootprint('Z9') || A.intersectsBackCourtyard('B1'))", 0},
             {"!(A.intersectsBackCourtyard('B1') && A.memberOfFootprint('X1'))", 0},
             {"!(A.memberOfFootprint('X1') && A.intersectsBackCourtyard('B1'))", 0},
         }) {
        CAPTURE(cond);
        Rules rr;
        rr.custom = std::make_shared<RuleFile>(parse_rule_file(
            std::string("(version 1) (rule p (condition \"") + cond + "\") (constraint disallow pad))", {{"F.Cu"}, {"B.Cu"}}));
        CHECK(barred(run_drc(bow, rr)).size() == want);
        CHECK(barred(run_drc(bow, rr, only_opt)).size() == want);
    }
    // One known hitting side + one unknown side on the same footprint (either vs eitherunknownfirst):
    // both side orders yield 1 finding and 0 unchecked courtyards.
    for (bool unknown_front : {false, true}) {
        CAPTURE(unknown_front);
        const std::string good_side = unknown_front ? "B.CrtYd" : "F.CrtYd";
        const std::string bad_side = unknown_front ? "F.CrtYd" : "B.CrtYd";
        const Board either = read_board(
            "(kicad_pcb (version 20241229) (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal)) (net 0 \"\")"
            " (gr_rect (start -5 -5) (end 30 20) (layer \"Edge.Cuts\"))"
            " (footprint \"L:B1\" (layer \"F.Cu\") (at 10 5) (uuid \"fp-b1\") (property \"Reference\" \"B1\") (attr allow_missing_courtyard)"
            "  (fp_rect (start 0 0) (end 4 4) (stroke (width 0.05)) (fill no) (layer \"" + good_side + "\"))"
            "  (fp_line (start 0 0) (end 4 4) (stroke (width 0.05)) (layer \"" + bad_side + "\"))"
            "  (fp_line (start 4 4) (end 4 2.00002) (stroke (width 0.05)) (layer \"" + bad_side + "\"))"
            "  (fp_line (start 4 2.00002) (end 4 2) (stroke (width 0.05)) (layer \"" + bad_side + "\"))"
            "  (fp_line (start 4 2) (end 4 0) (stroke (width 0.05)) (layer \"" + bad_side + "\"))"
            "  (fp_line (start 4 0) (end 0 4) (stroke (width 0.05)) (layer \"" + bad_side + "\"))"
            "  (fp_line (start 0 4) (end 0 0) (stroke (width 0.05)) (layer \"" + bad_side + "\")))"
            " (footprint \"L:X1\" (layer \"F.Cu\") (at 10 5) (uuid \"fp-x1\") (property \"Reference\" \"X1\") (attr allow_missing_courtyard)"
            "  (pad \"1\" smd rect (at 1 2) (size 0.4 0.4) (layers \"F.Cu\") (uuid \"pad-both\"))))");
        Rules er;
        er.custom = std::make_shared<RuleFile>(parse_rule_file(
            "(version 1) (rule p (condition \"A.intersectsCourtyard('B1')\") (constraint disallow pad))", {{"F.Cu"}, {"B.Cu"}}));
        const DrcResult full = run_drc(either, er);
        CHECK(full.courtyards_unchecked == 0);
        CHECK(barred(full).size() == 1);
        const DrcResult only = run_drc(either, er, only_opt);
        CHECK(only.courtyards_unchecked == 0);
        CHECK(barred(only).size() == 1);
    }
}

TEST_CASE("a footprint misses a courtyard whose triangles disappear", "[drc][dru][area]") {
    Pcb p(false);
    for (int nm : {5005, 5025, 5026}) {
        const std::string half = "0.00" + std::to_string(nm);
        p.raw("(footprint L:X (layer B.Cu) (uuid fp-" + std::to_string(nm) + ") (at 25 5 180) "
              "(fp_rect (start -2 -" + half + ") (end 2 " + half + ") (stroke (width 0.05)) (layer F.CrtYd)))");
    }
    const auto rule = R"rule((rule x (condition "A.insideBackCourtyard('A')") (constraint disallow footprint)))rule";
    CHECK(found(read_board(p.str()), rule, "items_not_allowed") == Found{"fp-5025", "fp-5026"});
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
    p.raw("(footprint \"L:H\" (layer \"F.Cu\") (at 5 0) (property \"Reference\" \"H2\" (at 0 -3)) "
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
    // a pad is in its footprint's group, unless a group inside the footprint has it
    CHECK(found("A.memberOfGroup('in')") == Found{"footprint U1", "footprint U3", "pad U1", "track 0", "via 0"});
    CHECK(found("A.memberOfGroup('out')") == found("A.memberOfGroup('in')"));
    CHECK(found("A.memberOfGroup('pins')") == Found{"pad U3"});
    for (const std::string name : {"in", "out", "pins", "p?ns", "IN", "none"}) {  // KiCad's old name for it
        INFO(name);
        CHECK(found("A.memberOf('" + name + "')") == found("A.memberOfGroup('" + name + "')"));
    }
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

TEST_CASE("non-copper filled zones in keepouts report items_not_allowed", "[drc][keepout][zone]") {
    Pcb p(false);
    // Keepouts on B.SilkS and *.Mask disallowing zone fills.
    p.raw("(zone (net 0) (layer \"B.SilkS\") (uuid \"ko1\") (name \"bsilk\") "
          "(keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour not_allowed) (footprints allowed)) "
          "(polygon " + pts(5, 5, 15, 15) + "))");
    p.raw("(zone (net 0) (layers \"*.Mask\") (uuid \"ko2\") (name \"masks\") "
          "(keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour not_allowed) (footprints allowed)) "
          "(polygon " + pts(25, 5, 35, 15) + "))");
    // Filled B.SilkS zone inside ko1: hit.
    p.raw("(zone (net 0) (layer \"B.SilkS\") (uuid \"z_hit_silk\") (fill yes) (filled_areas_thickness no) "
          "(polygon " + pts(6, 6, 14, 14) + ") (filled_polygon (layer \"B.SilkS\") " + pts(7, 7, 13, 13) + "))");
    // Unfilled B.SilkS zone inside ko1: no hit.
    p.raw("(zone (net 0) (layer \"B.SilkS\") (uuid \"z_unfilled\") (filled_areas_thickness no) "
          "(polygon " + pts(6, 6, 14, 14) + "))");
    // Filled F.SilkS zone at same location: wrong layer, no hit.
    p.raw("(zone (net 0) (layer \"F.SilkS\") (uuid \"z_wrong_layer\") (fill yes) (filled_areas_thickness no) "
          "(polygon " + pts(6, 6, 14, 14) + ") (filled_polygon (layer \"F.SilkS\") " + pts(7, 7, 13, 13) + "))");
    // Filled B.SilkS zone merely touching ko1 at x=15: no hit (deflated by epsilon).
    p.raw("(zone (net 0) (layer \"B.SilkS\") (uuid \"z_touch\") (fill yes) (filled_areas_thickness no) "
          "(polygon " + pts(15, 5, 20, 15) + ") (filled_polygon (layer \"B.SilkS\") " + pts(15, 5, 20, 15) + "))");
    // Filled F.Mask zone inside *.Mask ko2: hit.
    p.raw("(zone (net 0) (layer \"F.Mask\") (uuid \"z_hit_mask\") (fill yes) (filled_areas_thickness no) "
          "(polygon " + pts(26, 6, 34, 14) + ") (filled_polygon (layer \"F.Mask\") " + pts(27, 7, 33, 13) + "))");
    const Board b = read_board(p.str());
    const DrcResult res = check(b, Rules{});
    std::vector<std::string> hit_uuids;
    for (const Violation& v : barred(res)) {
        REQUIRE(v.items.size() == 1);
        REQUIRE(v.items[0].kind == ItemKind::Zone);
        CHECK(v.layer == -1);
        hit_uuids.push_back(b.zones[static_cast<std::size_t>(v.items[0].index)].uuid);
    }
    std::sort(hit_uuids.begin(), hit_uuids.end());
    CHECK(hit_uuids == std::vector<std::string>{"z_hit_mask", "z_hit_silk"});
}

TEST_CASE("Thermal and creepage conditions share the first zone answer", "[drc][area][keepout]") {
    const auto dir = std::filesystem::path(__FILE__).parent_path() / "kicad";
    const auto board = load_board(dir / "zone_query_paths.kicad_pcb");
    auto rules = with_rules(board, hd::test::read_file(dir / "zone_query_paths.kicad_dru"));
    rules.severities.erase("starved_thermal");
    rules.min_resolved_spokes = 2;
    DrcOptions opt;
    opt.creepage_kicad = true;
    for (int threads : {1, 4}) {
        opt.threads = threads;
        std::vector<int> thermal, creep;
        for (const auto& v : run_drc(board, rules, opt).violations)
            for (const auto& item : v.items)
                if (item.kind == ItemKind::Zone) {
                    if (v.type == "starved_thermal") thermal.push_back(item.index);
                    if (v.type == "creepage") creep.push_back(item.index);
                }
        CHECK(thermal == std::vector<int>{4});
        CHECK(creep == std::vector<int>{2});
    }
}

TEST_CASE("Only evaluated thermal and creepage calls can prime a later disallow", "[drc][area][keepout]") {
    const auto dir = std::filesystem::path(__FILE__).parent_path() / "kicad";
    const auto board = load_board(dir / "zone_query_paths.kicad_pcb");
    const auto hits = [&](std::string first, std::string second, bool skip, bool thermal = true, bool creep = true) {
        std::string text = "(version 1)\n";
        for (const std::string name : {"spoke0", "path0"}) {
            const auto call = [&](const std::string& fn) { return "A.intersects" + fn + "('" + name + "')"; };
            const auto condition = skip ? "A.Type == 'Via' && " + call(first) : call(first) + " && A.Type == 'Via'";
            const auto constraint = name == "spoke0" ? "min_resolved_spokes 1" : "creepage (min 4mm)";
            text += "(rule deny (condition \"" + call(second) + "\") (constraint disallow zone))\n";
            text += "(rule ask (condition \"" + condition + "\") (constraint " + constraint + "))\n";
        }
        auto rules = with_rules(board, text);
        if (thermal) rules.severities.erase("starved_thermal");
        DrcOptions opt;
        opt.creepage_kicad = true;
        opt.creepage = creep;
        opt.threads = 1;
        const auto count = barred(run_drc(board, rules, opt)).size();
        opt.checks = CheckSet::none();
        opt.checks.add(vt::kNotAllowed);
        const auto only = run_drc(board, rules, opt);
        CHECK(barred(only).size() == count);
        CHECK(only.creepage_searches == 0);
        CHECK(only.violations.size() == count);
        return count;
    };
    CHECK(hits("Area", "Keepout", false) == 2);
    CHECK(hits("Area", "Keepout", true) == 0);
    CHECK(hits("Keepout", "Area", false) == 0);
    CHECK(hits("Keepout", "Area", true) == 2);
    CHECK(hits("Area", "Keepout", false, false) == 1);
    CHECK(hits("Area", "Keepout", false, true, false) == 1);
}

TEST_CASE("Zone outline and fill tests share the first result on each layer", "[drc][area][keepout]") {
    const auto dir = std::filesystem::path(__FILE__).parent_path() / "kicad";
    const auto b = load_board(dir / "zone_query_mixed.kicad_pcb");
    const auto rules = with_rules(b, hd::test::read_file(dir / "zone_query_mixed.kicad_dru"));
    for (int threads : {1, 4}) {
        std::vector<int> tracks;
        for (const auto& v : check(b, rules, threads).violations)
            if (v.type == "clearance")
                for (const auto& item : v.items)
                    if (item.kind == ItemKind::Track) tracks.push_back(item.index);
        std::sort(tracks.begin(), tracks.end());
        CHECK(tracks == std::vector<int>{1, 2, 3});
    }
}

TEST_CASE("Zone assertions share area answers with later clearance and keepout checks", "[drc][area][keepout]") {
    const auto dir = std::filesystem::path(__FILE__).parent_path() / "kicad";
    const auto b = load_board(dir / "zone_query_assertion.kicad_pcb");
    auto rules = with_rules(b, hd::test::read_file(dir / "zone_query_assertion.kicad_dru"));
    const auto result = check(b, rules);
    REQUIRE(barred(result).size() == 1);
    CHECK(std::count_if(result.violations.begin(), result.violations.end(),
                        [](const auto& v) { return v.type == vt::kAssertion; }) == 1);
    DrcOptions opt;
    opt.checks = CheckSet::none();
    opt.checks.add(vt::kNotAllowed);
    CHECK(barred(run_drc(b, rules, opt)).size() == 1);
    rules.severities["assertion_failure"] = "ignore";
    CHECK(barred(check(b, rules)).empty());

    // The condition can seed the cache even when the assertion passes.
    const auto pass = with_rules(b, R"dru((version 1)
        (rule pass (condition "A.intersectsArea('area3')") (constraint assertion "A.Type == 'Zone'")))dru");
    CHECK(barred(check(b, pass)).size() == 1);
    const auto skip = with_rules(b, R"dru((version 1)
        (rule skip (condition "A.Type == 'Track'") (constraint assertion "!A.intersectsArea('area3')")))dru");
    CHECK(barred(check(b, skip)).empty());

    // A fill miss from the assertion prevents the later outline query
    // from relaxing the track clearance from 0.2 mm to 0.12 mm.
    const auto track = load_board(dir / "zone_query_track.kicad_pcb");
    const auto fill = with_rules(track, hd::test::read_file(dir / "zone_query_track.kicad_dru") +
        R"dru((rule fill (condition "A.Type == 'Zone'") (constraint assertion "!A.intersectsKeepout('cut')")))dru");
    const auto r = check(track, fill);
    REQUIRE(r.violations.size() == 1);
    CHECK(r.violations.front().type == vt::kClearance);
}

TEST_CASE("A failed condition can record a zone query for a later rule", "[drc][area][keepout]") {
    const auto dir = std::filesystem::path(__FILE__).parent_path() / "kicad";
    auto b = load_board(dir / "zone_query_track.kicad_pcb");
    REQUIRE(b.zones.size() == 2);
    REQUIRE(b.zones[1].name == "cut");
    const std::string outline = "A.intersectsArea('cut')";
    const std::string fill = "A.intersectsKeepout('" + b.zones[1].uuid + "')";
    auto rule = [](const std::string& name, const std::string& condition) {
        return "(rule " + name + " (condition \"" + condition + "\") (constraint clearance (min 0.12mm)))\n";
    };
    auto hits = [&](const std::string& text) {
        const auto r = check(b, with_rules(b, "(version 1)\n" + text));
        return std::count_if(r.violations.begin(), r.violations.end(), [](const auto& v) { return v.type == "clearance"; });
    };
    const auto ask_outline = rule("outline", outline + " && A.Type == 'Via'");
    const auto ask_fill = rule("fill", fill + " && A.Type == 'Via'");
    CHECK(hits(ask_outline + rule("q", fill)) == 0);
    CHECK(hits(rule("q", fill) + ask_outline) == 1);
    CHECK(hits(ask_fill + rule("q", outline)) == 1);
    CHECK(hits(rule("q", outline) + ask_fill) == 0);
    CHECK(hits(rule("skip", "A.Type == 'Via' && " + fill) + rule("q", outline)) == 0);
    CHECK(hits(rule("skip", "A.Type == 'Via' && " + outline) + rule("q", fill)) == 1);
    const auto disallow = "(version 1) (rule deny (condition \"" + outline + "\") (constraint disallow zone))";
    CHECK(barred(check(b, with_rules(b, disallow))).empty());
    b.zones[1].no_pours = false;
    CHECK(barred(check(b, with_rules(b, disallow))).size() == 1);
}

TEST_CASE("zone assertions prime the shared outline and fill answer in rule order", "[drc][area][keepout]") {
    const auto dir = std::filesystem::path(__FILE__).parent_path() / "kicad";
    const auto board = load_board(dir / "zone_query_mask_assertion.kicad_pcb");
    const std::string outline = R"rule((rule a (condition "A.Type == 'Zone'") (constraint assertion "!A.intersectsArea('cut')")))rule";
    const std::string fill = R"rule((rule f (condition "A.Type == 'Zone'") (constraint assertion "!A.intersectsKeepout('cut')")))rule";
    auto hits = [&](const std::string& text) {
        return count_by_type(check(board, with_rules(board, "(version 1) " + text)));
    };
    auto first = hits(outline + fill);
    CHECK(first[vt::kAssertion] == 2);
    CHECK(first[vt::kNotAllowed] == 1);
    auto second = hits(fill + outline);
    CHECK(second[vt::kAssertion] == 0);
    CHECK(second[vt::kNotAllowed] == 0);
    auto ignored = hits("(rule i (severity ignore) " + fill.substr(8) + outline);
    CHECK(ignored[vt::kAssertion] == 0);
    CHECK(ignored[vt::kNotAllowed] == 0);
    auto skipped = hits(R"rule((rule s (condition "A.Type == 'Via'") (constraint assertion "!A.intersectsKeepout('cut')")))rule" + outline);
    CHECK(skipped[vt::kAssertion] == 1);
    CHECK(skipped[vt::kNotAllowed] == 1);
}

TEST_CASE("A clearance query can set the zone keepout result", "[drc][area][keepout]") {
    // KiCad 10.0.9 on Ubuntu, nightly seed 104063293.
    Pcb p(false, 2);
    p.raw(area("cut", "\"In1.Cu\"", 5, 5, 10, 10, "copperpour"));
    p.raw("(zone (net 0) (layers \"F.Cu\" \"In1.Cu\") (uuid \"pour\") (fill yes) (polygon " + pts(9, 6, 15, 9) +
          ") (filled_polygon (layer \"In1.Cu\") " + pts(10, 6, 15, 9) + "))");
    auto cases = [&](const std::string& layer, const std::string& condition) {
        const auto b = read_board(p.str());
        const auto rules = with_rules(b, "(version 1) (rule q (layer \"" + layer + "\") (condition \"" +
                                       condition + "\") (constraint clearance (min 0.12mm)))");
        return barred(check(b, rules));
    };
    const std::string ask = "A.intersectsArea('cut')";
    CHECK(cases("In1.Cu", ask).empty());
    p.segment(17, 7, 19, 7, 0.2, "In1.Cu", "D", "far");
    CHECK(cases("In1.Cu", ask).empty());
    p.segment(10.5, 7, 14, 7, 0.2, "In1.Cu", "D", "near");
    CHECK(cases("F.Cu", ask).empty());
    CHECK(cases("In1.Cu", "A.Type == 'Track' || " + ask).empty());
    const auto hits = cases("In1.Cu", ask);
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].items.front().kind == ItemKind::Zone);
}

TEST_CASE("Only a pour queried by the clearance rule can set its keepout result", "[drc][area][keepout]") {
    const auto dir = std::filesystem::path(__FILE__).parent_path() / "kicad";
    auto b = load_board(dir / "zone_query_both.kicad_pcb");
    REQUIRE(b.zones.size() == 3);
    REQUIRE(b.zones[1].fills.size() == 2);
    const auto hits = [&](const std::string& condition) {
        const auto r = with_rules(b, "(version 1) (rule q (condition \"" + condition + "\") (constraint clearance (min 0.12mm)))");
        return barred(check(b, r));
    };
    // The two separate islands span the other pour only when taken together.
    const std::string ask = "A.intersectsArea('cut')";
    const auto found = hits(ask);
    REQUIRE(found.size() == 1);
    REQUIRE(found[0].items.size() == 1);
    CHECK(found[0].items.front().index == 1);
    CHECK(hits("A.NetName == 'D' && B.intersectsArea('cut')").size() == 1);
    // A is the other zone. A true result prevents a second evaluation with B first.
    CHECK(hits(ask + " || A.NetName == 'D'").empty());
    CHECK(hits("A.NetName == 'D' || " + ask).empty());
    SECTION("No shared layer") {
        b.zones[0].layers = 1;
        b.zones[0].fills[0].layer = 0;
        CHECK(hits(ask).empty());
    }
    SECTION("No fill on the shared layer") {
        b.zones[0].fills.clear();
        CHECK(hits(ask).empty());
    }
    SECTION("A split fill on different layers does not span the other pour") {
        b.zones[1].layers |= 1;
        b.zones[1].fills[0].layer = 0;
        CHECK(hits(ask).empty());
    }
    SECTION("The same net does not need a clearance query") {
        b.zones[0].net = b.zones[1].net;
        CHECK(hits(ask).empty());
    }
    SECTION("The outline that enters the keepout comes first") {
        std::swap(b.zones[0], b.zones[1]);
        CHECK(hits(ask + " || A.NetName == 'D'").size() == 1);
    }
}

TEST_CASE("The clearance query uses the copper item's rule properties", "[drc][area][keepout]") {
    Pcb p(false);
    p.raw(area("cut", "\"F.Cu\"", 5, 5, 10, 10, "copperpour"));
    p.raw("(zone (net 0) (layer \"F.Cu\") (uuid \"pour\") (fill yes) (polygon " + pts(9, 6, 15, 9) +
          ") (filled_polygon (layer \"F.Cu\") " + pts(10, 6, 15, 9) + "))");
    std::string condition;
    SECTION("A graphic with no net can query a pour without a net") {
        p.raw("(gr_line (start 11 7) (end 13 7) (stroke (width 0.2) (type default)) (layer \"F.Cu\") (uuid \"g\"))");
        condition = "A.Type == 'Graphic'";
    }
    SECTION("The flashed via supplies the rule key") {
        p.via(12, 7, 0.6, 0.3, "D");
        condition = "A.Type == 'Via' && A.Position_X == 12mm";
    }
    SECTION("The pad supplies its number") {
        p.raw(fp("J1", 12, 7, -1, -1, 1, 1));
        condition = "A.Pad_Number == '1'";
    }
    SECTION("Only the nearby track has the requested start position") {
        p.segment(20, 7, 21, 7, 0.2, "F.Cu", "D", "far");
        p.segment(11, 7, 12, 7, 0.2, "F.Cu", "D", "near");
        condition = "A.Start_X == 11mm";
    }
    const auto b = read_board(p.str());
    auto rules = with_rules(b, "(version 1) (rule q (severity ignore) (condition \"" + condition +
                               " && B.intersectsArea('cut')\") (constraint clearance (min 0.12mm)))");
    // Ignoring the result of a rule still evaluates its condition. Turning
    // off the clearance check in the project prevents the query itself.
    const auto found = barred(check(b, rules));
    REQUIRE(found.size() == 1);
    REQUIRE(found[0].items.size() == 1);
    CHECK(found[0].items.front().kind == ItemKind::Zone);
    rules.severities["clearance"] = "ignore";
    CHECK(barred(check(b, rules)).empty());
}

TEST_CASE("Copper and physical clearance queries use different exclusions", "[drc][area][keepout]") {
    Pcb p(false);
    p.raw(area("cut", "\"F.Cu\"", 5, 5, 10, 10, "copperpour"));
    p.raw("(zone (net \"D\") (layer \"F.Cu\") (uuid \"pour\") (fill yes) (polygon " + pts(9, 6, 15, 9) +
          ") (filled_polygon (layer \"F.Cu\") " + pts(10, 6, 15, 9) + "))");
    auto hits = [&](const std::string& type, const std::string& condition, const std::string& disabled = "") {
        const auto board = read_board(p.str());
        auto rules = with_rules(board, "(version 1) (rule q (condition \"" + condition + "\") (constraint " + type + " (min 0.12mm)))");
        if (!disabled.empty()) rules.severities[disabled] = "ignore";
        return barred(check(board, rules)).size();
    };
    const std::string self = "A.intersectsArea('cut')";
    const std::string pair = "A.Type == 'Via' && B.intersectsArea('cut')";
    CHECK(hits("physical_clearance", self, "clearance") == 1);
    CHECK(hits("physical_clearance", pair) == 0);
    CHECK(hits("physical_hole_clearance", self) == 0);
    p.via(12, 7, 0.6, 0.3, "D");
    CHECK(hits("clearance", pair) == 0);
    CHECK(hits("hole_clearance", pair) == 0);
    CHECK(hits("physical_clearance", pair) == 1);
    CHECK(hits("physical_clearance", pair, "clearance") == 0);
    CHECK(hits("physical_hole_clearance", pair) == 1);
    CHECK(hits("physical_hole_clearance", pair, "hole_clearance") == 0);
    p.via(14, 7, 0.6, 0.3, "E");
    CHECK(hits("hole_clearance", pair, "clearance") == 1);
    CHECK(hits("hole_clearance", pair, "hole_clearance") == 0);
}

TEST_CASE("Keepouts reuse only the zone queries made by enabled checks", "[drc][area][keepout]") {
    const auto dir = std::filesystem::path(__FILE__).parent_path() / "kicad";
    const auto board = load_board(dir / "zone_query_providers.kicad_pcb");
    auto rules = with_rules(board, hd::test::read_file(dir / "zone_query_providers.kicad_dru"));
    rules.severities.erase("starved_thermal");  // undo the default in ignore_dangling
    const auto hits = [&](const std::string& disabled, bool only = false, bool creepage = true) {
        auto r = rules;
        if (!disabled.empty()) r.severities[disabled] = "ignore";
        DrcOptions opt;
        opt.creepage_kicad = true;
        opt.threads = 1;
        opt.creepage = creepage;
        if (only) {
            opt.checks = CheckSet::none();
            opt.checks.add(vt::kNotAllowed);
        }
        const auto result = run_drc(board, r, opt);
        if (only) {
            CHECK(result.creepage_pairs == 0);
            CHECK(result.creepage_searches == 0);
            CHECK(result.removed.empty());
            CHECK_FALSE(result.thermals_unchecked);
            CHECK(result.violations.size() == barred(result).size());
        }
        std::vector<int> found;
        for (const auto& v : barred(result)) {
            REQUIRE(v.items.size() == 1);
            REQUIRE(v.items.front().kind == ItemKind::Zone);
            found.push_back(v.items.front().index);
        }
        std::sort(found.begin(), found.end());
        return found;
    };
    // Each pour precedes its keepout. The first three pads are on the
    // pour's net. Only the fourth pad has a creepage path to its pour.
    for (const auto* disabled : {"", "starved_thermal", "creepage", "copper_edge_clearance"})
        CHECK(hits(disabled, true) == hits(disabled));
    CHECK(hits("", true, false) == std::vector<int>{0, 2, 4, 8});
    CHECK(hits("") == std::vector<int>{0, 2, 4, 6, 8});
    CHECK(hits("starved_thermal") == std::vector<int>{6, 8});
    CHECK(hits("creepage") == std::vector<int>{0, 2, 4, 8});
    CHECK(hits("copper_edge_clearance") == std::vector<int>{0, 2, 4, 6});
}

TEST_CASE("Physical clearance queries precede copper clearance across item types", "[drc][area][keepout]") {
    Pcb p(false);
    p.segment(12.4, 2, 12.4, 8, 0.2, "F.Cu", "N2");
    p.via(12.8, 14, 0.8, 0.4, "N1");
    p.raw("(zone (net \"N1\") (layer \"F.Cu\") (uuid \"pour\") (fill yes) (polygon " + pts(0, 0, 20, 20) +
          ") (filled_polygon (layer \"F.Cu\") " + pts(0, 0, 12, 20) + "))");
    p.raw(area("K", "\"F.Cu\"", 15, 5, 19, 15, "copperpour"));
    const auto board = read_board(p.str());
    for (const std::string& phys : {
             "(rule \"r_phole\" (condition \"A.intersectsKeepout('K')\") (constraint physical_hole_clearance (min 0.1mm)))",
             "(rule \"r_phys\" (condition \"A.Type == 'Via' && B.intersectsKeepout('K')\") (constraint physical_clearance (min 0.1mm)))",
         }) {
        CAPTURE(phys);
        const auto rules = with_rules(
            board,
            "(version 1) (rule \"r_area\" (condition \"A.Type == 'Track' && B.intersectsArea('K')\") (constraint clearance (min 0.6mm))) " + phys);
        const auto res = check(board, rules);
        CHECK(barred(res).empty());
        CHECK(std::none_of(res.violations.begin(), res.violations.end(),
                           [](const Violation& v) { return v.type == "clearance"; }));
    }
}

TEST_CASE("Multi-layer pours keep layer-specific and layerless keepout answers distinct", "[drc][area][keepout]") {
    Pcb p(false);
    p.segment(1, 20.5, 3, 20.5, 0.2, "F.Cu", "GND");
    p.segment(1, 20.5, 3, 20.5, 0.2, "B.Cu", "GND");
    p.raw("(zone (net \"SIG\") (layers \"F.Cu\" \"B.Cu\") (uuid \"pour\") (fill yes) (polygon " + pts(0, 0, 20, 20) +
          ") (filled_polygon (layer \"F.Cu\") " + pts(0, 0, 15, 20) +
          ") (filled_polygon (layer \"B.Cu\") " + pts(0, 0, 4, 20) + "))");
    p.raw(area("K", "\"B.Cu\"", 6, 6, 14, 14, ""));
    p.raw(area("K2", "\"F.Cu\"", 16, 16, 19, 19, "copperpour"));
    const auto board = read_board(p.str());
    {
        // Specific-layer clearance on F.Cu tests the pour's F.Cu fill against B.Cu keepout K.
        const auto rules = with_rules(board, "(version 1) (rule \"keepout_K\" (condition \"A.intersectsKeepout('K')\") (constraint clearance (min 1.0mm)))");
        const auto res = check(board, rules);
        const auto clr = std::count_if(res.violations.begin(), res.violations.end(),
                                       [](const Violation& v) { return v.type == "clearance"; });
        CHECK(clr == 1);
    }
    {
        // Layerless disallow checks only layers shared with K (B.Cu), even when K2 triggers sharing on F.Cu.
        const auto rules = with_rules(
            board,
            "(version 1) (rule \"area_K2\" (condition \"A.intersectsArea('K2')\") (constraint clearance (min 0.2mm))) "
            "(rule \"dis_K\" (condition \"A.intersectsKeepout('K')\") (constraint disallow zone))");
        const auto found = barred(check(board, rules));
        REQUIRE(found.size() == 1);
        CHECK(found[0].rule < 0);
        CHECK(found[0].rule_label.find("K2") != std::string::npos);
    }
    {
        // A B.Cu keepout miss cached before disallow clears the layerless intersectsArea answer on B.Cu.
        const auto rules = with_rules(
            board,
            "(version 1) (rule \"keepout_K\" (condition \"A.intersectsKeepout('K')\") (constraint clearance (min 1.0mm))) "
            "(rule \"dis_area_K\" (condition \"A.intersectsArea('K')\") (constraint disallow zone))");
        CHECK(barred(check(board, rules)).empty());
    }
}

TEST_CASE("Track order ambiguity on shared zone intersections is flagged only when findings change",
          "[drc][area][keepout]") {
    const auto dir = std::filesystem::path(__FILE__).parent_path() / "kicad";
    const auto make_board = [&](double probe_x0, double probe_x1, double d_y, const std::string& probe_layer = "In1.Cu",
                                const std::string& pour_net = "", bool swap = false, bool third_probe = false) {
        Pcb p(false, 2);
        p.edge_rect(0, 0, 25, 20);
        auto add_probe = [&](double y, const std::string& uid) {
            p.segment(probe_x0, y, probe_x1, y, 0.2, probe_layer, "probe", uid);
        };
        auto add_d = [&]() { p.segment(14, d_y, 16, d_y, 0.2, "In1.Cu", "D", "track-d"); };
        if (swap) {
            add_d();
            add_probe(10, "track-p1");
        } else {
            add_probe(10, "track-p1");
            add_d();
        }
        if (third_probe) add_probe(11, "track-p2");
        const std::string net_tok = pour_net.empty() ? "(net 0) (net_name \"\")" : "(net \"" + pour_net + "\")";
        p.raw("(zone " + net_tok +
              " (layer \"In1.Cu\") (uuid \"pour-1\") (hatch edge 0.5) (priority 2) (connect_pads (clearance 0.2))"
              " (min_thickness 0.25) (filled_areas_thickness no) (fill yes)"
              " (polygon (pts (xy 9 4) (xy 20 4) (xy 20 16) (xy 9 16)))"
              " (filled_polygon (layer \"In1.Cu\") (pts (xy 10 4) (xy 20 4) (xy 20 7) (xy 12 7)"
              " (xy 12 13) (xy 20 13) (xy 20 16) (xy 10 16))))");
        p.raw("(zone (net 0) (net_name \"\") (layers \"In1.Cu\") (uuid \"10d0f6d9-d79f-54f6-9eff-3bad42c52b3b\")"
              " (name \"cut\") (hatch edge 0.5) (connect_pads (clearance 0)) (min_thickness 0.25)"
              " (filled_areas_thickness no) (keepout (tracks allowed) (vias allowed) (pads allowed)"
              " (copperpour allowed) (footprints allowed)) (placement (enabled no) (sheetname \"\"))"
              " (fill (thermal_gap 0.5) (thermal_bridge_width 0.5))"
              " (polygon (pts (xy 4 3) (xy 10 3) (xy 10 17) (xy 4 17))))");
        return read_board(p.str());
    };
    const std::string cut_uuid = "10d0f6d9-d79f-54f6-9eff-3bad42c52b3b";
    const std::string outline_first =
        "(version 1)\n"
        "(rule q (condition \"B.NetName == 'probe' && A.intersectsArea('cut')\") (constraint clearance (min 0.12mm)))\n"
        "(rule second (condition \"B.NetName == 'D' && A.intersectsKeepout('" + cut_uuid + "')\") (constraint clearance (min 0.12mm)))\n";
    const std::string fill_first =
        "(version 1)\n"
        "(rule q (condition \"B.NetName == 'probe' && A.intersectsKeepout('" + cut_uuid + "')\") (constraint clearance (min 0.12mm)))\n"
        "(rule second (condition \"B.NetName == 'D' && A.intersectsArea('cut')\") (constraint clearance (min 0.12mm)))\n";

    auto run_case = [](const Board& b, const std::string& dru, int threads = 1) {
        auto rules = with_rules(b, dru);
        DrcOptions opt;
        opt.threads = threads;
        opt.all_track_errors = true;
        return run_drc(b, rules, opt);
    };
    auto clearances = [](const DrcResult& r) {
        return std::count_if(r.violations.begin(), r.violations.end(),
                             [](const Violation& v) { return v.type == "clearance"; });
    };

    SECTION("Genuine two-track and three-track ambiguities") {
        const auto near = make_board(14, 16, 7.2205);
        for (int threads : {1, 4}) {
            const auto out = run_case(near, outline_first, threads);
            CHECK(out.ambiguous_zone_queries);
            CHECK(clearances(out) == 0);
            const auto fill = run_case(near, fill_first, threads);
            CHECK(fill.ambiguous_zone_queries);
            CHECK(clearances(fill) == 1);
        }
        // Swapped board order reports the other answer and still flags ambiguity.
        const auto swapped = make_board(14, 16, 7.2205, "In1.Cu", "", true);
        const auto sw_out = run_case(swapped, outline_first);
        CHECK(sw_out.ambiguous_zone_queries);
        CHECK(clearances(sw_out) == 1);
        const auto sw_fill = run_case(swapped, fill_first);
        CHECK(sw_fill.ambiguous_zone_queries);
        CHECK(clearances(sw_fill) == 0);

        // Evaluated before a failed conjunct still primes the cache.
        const std::string asked_false =
            "(version 1)\n"
            "(rule q (condition \"B.NetName == 'probe' && A.intersectsArea('cut') && B.Type == 'Via'\") (constraint clearance (min 0.12mm)))\n"
            "(rule second (condition \"B.NetName == 'D' && A.intersectsKeepout('cut')\") (constraint clearance (min 0.12mm)))\n";
        CHECK(run_case(near, asked_false).ambiguous_zone_queries);

        // Beyond the zone outline yet within KiCad's 1 mm m_DRCMaxClearance.
        CHECK(run_case(make_board(21, 23, 7.2205), outline_first).ambiguous_zone_queries);

        // Both orders fail clearance, but either required limit or rule name changes.
        const auto closer = make_board(14, 16, 7.11);
        CHECK(run_case(closer, outline_first).ambiguous_zone_queries);
        const std::string same_limit =
            "(version 1)\n"
            "(rule q (condition \"B.NetName == 'probe' && A.intersectsArea('cut')\") (constraint clearance (min 0.2mm)))\n"
            "(rule second (condition \"B.NetName == 'D' && A.intersectsKeepout('cut')\") (constraint clearance (min 0.2mm)))\n";
        CHECK(run_case(closer, same_limit).ambiguous_zone_queries);

        // Three tracks [probe, D, probe] still allow D to run first.
        CHECK(run_case(make_board(14, 16, 7.2205, "In1.Cu", "", false, true), outline_first).ambiguous_zone_queries);

        // Harmless clearances flipping a downstream disallow finding.
        const std::string disallow_down =
            "(version 1)\n"
            "(rule q (condition \"B.NetName == 'probe' && A.intersectsArea('cut')\") (constraint clearance (min 0.12mm)))\n"
            "(rule second (condition \"B.NetName == 'D' && A.intersectsKeepout('cut')\") (constraint clearance (min 0.12mm)))\n"
            "(rule deny (condition \"A.intersectsArea('cut')\") (constraint disallow zone))\n";
        const auto down = run_case(make_board(14, 16, 7.31), disallow_down);
        CHECK(down.ambiguous_zone_queries);
        CHECK(barred(down).size() == 1);
    }

    SECTION("Combined flips across two areas require moving multiple candidates ahead") {
        Pcb p(false, 2);
        p.edge_rect(0, 0, 28, 20);
        p.segment(14, 9, 16, 9, 0.2, "In1.Cu", "P0", "t0");
        p.segment(14, 10, 16, 10, 0.2, "In1.Cu", "P1", "t1");
        p.segment(14, 11, 16, 11, 0.2, "In1.Cu", "P2", "t2");
        p.raw("(footprint \"P\" (layer \"In1.Cu\") (at 15 7.2205) (uuid \"fp-d\")"
              " (pad \"1\" smd rect (at 0 0) (size 2 0.2) (layers \"In1.Cu\") (net \"D\") (uuid \"pad-d\")))");
        p.raw("(zone (net 0) (net_name \"\") (layer \"In1.Cu\") (uuid \"pour-2a\") (hatch edge 0.5) (priority 2)"
              " (connect_pads (clearance 0.2)) (min_thickness 0.25) (filled_areas_thickness no) (fill yes)"
              " (polygon (pts (xy 9 4) (xy 20 4) (xy 20 16) (xy 9 16)))"
              " (filled_polygon (layer \"In1.Cu\") (pts (xy 10 4) (xy 19 4) (xy 19 7) (xy 12 7)"
              " (xy 12 13) (xy 19 13) (xy 19 16) (xy 10 16))))");
        p.raw("(zone (net 0) (net_name \"\") (layers \"In1.Cu\") (uuid \"cut1-u\") (name \"cut1\") (hatch edge 0.5)"
              " (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))"
              " (polygon (pts (xy 4 3) (xy 10 3) (xy 10 17) (xy 4 17))))");
        p.raw("(zone (net 0) (net_name \"\") (layers \"In1.Cu\") (uuid \"cut2-u\") (name \"cut2\") (hatch edge 0.5)"
              " (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))"
              " (polygon (pts (xy 19 3) (xy 24 3) (xy 24 17) (xy 19 17))))");
        const auto board = read_board(p.str());
        // Needs [t1, t2, t0] (forward combined alternatives): neither t1 alone nor t2 alone suffices.
        const std::string combined =
            "(version 1)\n"
            "(rule r0 (condition \"B.NetName == 'P0' && A.intersectsArea('cut1') && A.intersectsArea('cut2')\") (constraint clearance (min 0.12mm)))\n"
            "(rule r1 (condition \"B.NetName == 'P1' && A.intersectsKeepout('cut1')\") (constraint clearance (min 0.12mm)))\n"
            "(rule r2 (condition \"B.NetName == 'P2' && A.intersectsKeepout('cut2')\") (constraint clearance (min 0.12mm)))\n"
            "(rule rd (condition \"B.NetName == 'D' && !A.intersectsArea('cut1') && !A.intersectsArea('cut2')\") (constraint clearance (min 0.12mm)))\n";
        CHECK(run_case(board, combined).ambiguous_zone_queries);
        // Needs [t2, t1, t0] (reverse combined alternatives): t1 before t2 still seeds cut2 = true.
        const std::string reverse_combined =
            "(version 1)\n"
            "(rule r0 (condition \"B.NetName == 'P0' && A.intersectsArea('cut1') && A.intersectsArea('cut2')\") (constraint clearance (min 0.12mm)))\n"
            "(rule r1 (condition \"B.NetName == 'P1' && (A.intersectsKeepout('cut1') || A.intersectsArea('cut2'))\") (constraint clearance (min 0.12mm)))\n"
            "(rule r2 (condition \"B.NetName == 'P2' && A.intersectsKeepout('cut2')\") (constraint clearance (min 0.12mm)))\n"
            "(rule rd (condition \"B.NetName == 'D' && !A.intersectsArea('cut1') && !A.intersectsArea('cut2')\") (constraint clearance (min 0.12mm)))\n";
        CHECK(run_case(board, reverse_combined).ambiguous_zone_queries);
    }

    SECTION("Subset of two out of three alternative tracks and fail-closed active-track bound") {
        auto make_multi = [](int n_alt) {
            Pcb p(false, 2);
            p.edge_rect(0, 0, 25, 20);
            for (int i = 0; i <= n_alt; ++i)
                p.segment(14, 7.6 + 0.5 * i, 16, 7.6 + 0.5 * i, 0.2, "In1.Cu", "P" + std::to_string(i),
                          "tr-" + std::to_string(i));
            p.raw("(zone (net 0) (net_name \"\") (layer \"In1.Cu\") (uuid \"pour-m\") (hatch edge 0.5) (priority 2)"
                  " (connect_pads (clearance 0.2)) (min_thickness 0.25) (filled_areas_thickness no) (fill yes)"
                  " (polygon (pts (xy 9 4) (xy 20 4) (xy 20 16) (xy 9 16)))"
                  " (filled_polygon (layer \"In1.Cu\") (pts (xy 10 4) (xy 20 4) (xy 20 7) (xy 12 7)"
                  " (xy 12 13) (xy 20 13) (xy 20 16) (xy 10 16))))");
            for (int i = 1; i <= n_alt; ++i) {
                p.raw("(zone (net 0) (net_name \"\") (layers \"In1.Cu\") (uuid \"cut-" + std::to_string(i) + "\")"
                      " (name \"cut" + std::to_string(i) + "\") (hatch edge 0.5)"
                      " (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))"
                      " (polygon (pts (xy 4 3) (xy 10 3) (xy 10 17) (xy 4 17))))");
            }
            return read_board(p.str());
        };
        const auto board3 = make_multi(3);
        const std::string base3 =
            "(version 1)\n"
            "(rule q01 (condition \"B.NetName == 'P0' && A.intersectsArea('cut1')\") (constraint clearance (min 0.12mm)))\n"
            "(rule q11 (condition \"B.NetName == 'P1' && A.intersectsKeepout('cut1')\") (constraint clearance (min 0.12mm)))\n"
            "(rule q02 (condition \"B.NetName == 'P0' && A.intersectsArea('cut2')\") (constraint clearance (min 0.12mm)))\n"
            "(rule q22 (condition \"B.NetName == 'P2' && A.intersectsKeepout('cut2')\") (constraint clearance (min 0.12mm)))\n"
            "(rule q03 (condition \"B.NetName == 'P0' && A.intersectsArea('cut3')\") (constraint clearance (min 0.12mm)))\n"
            "(rule q33 (condition \"B.NetName == 'P3' && A.intersectsKeepout('cut3')\") (constraint clearance (min 0.12mm)))\n";
        // Only the 2-of-3 subset [P2, P3] before P0 before P1 triggers deny (cut1=true, cut2=false, cut3=false).
        const std::string subset_deny =
            base3 +
            "(rule deny (condition \"A.intersectsArea('cut1') && !A.intersectsArea('cut2') && !A.intersectsArea('cut3')\") (constraint disallow zone))\n";
        const auto hit = run_case(board3, subset_deny);
        CHECK(hit.ambiguous_zone_queries);
        CHECK(barred(hit).empty());
        // Without deny, all 8 reachable cache states leave findings identical -> complete.
        CHECK_FALSE(run_case(board3, base3).ambiguous_zone_queries);

        // Six active conflicting tracks exceed the exhaustive bound -> fail closed.
        const auto board5 = make_multi(5);
        std::string dru5 = "(version 1)\n";
        for (int i = 1; i <= 5; ++i) {
            const std::string s = std::to_string(i);
            dru5 += "(rule q0" + s + " (condition \"B.NetName == 'P0' && A.intersectsArea('cut" + s + "')\") (constraint clearance (min 0.12mm)))\n";
            dru5 += "(rule q" + s + s + " (condition \"B.NetName == 'P" + s + "' && A.intersectsKeepout('cut" + s + "')\") (constraint clearance (min 0.12mm)))\n";
        }
        CHECK(run_case(board5, dru5).ambiguous_zone_queries);
    }

    SECTION("Stable single-track and multi-track controls stay complete") {
        // Stable committed fixtures.
        for (const char* name : {"zone_query_track", "zone_query_mixed", "zone_query_paths", "zone_query_tracks"}) {
            const auto b = load_board(dir / (std::string(name) + ".kicad_pcb"));
            const auto r = run_case(b, hd::test::read_file(dir / (std::string(name) + ".kicad_dru")));
            CAPTURE(name);
            CHECK_FALSE(r.ambiguous_zone_queries);
        }
        const auto near = make_board(14, 16, 7.2205);
        // Same query in both rules.
        const std::string same_fill =
            "(version 1)\n"
            "(rule q (condition \"B.NetName == 'probe' && A.intersectsKeepout('cut')\") (constraint clearance (min 0.12mm)))\n"
            "(rule second (condition \"B.NetName == 'D' && A.intersectsKeepout('cut')\") (constraint clearance (min 0.12mm)))\n";
        const std::string same_outline =
            "(version 1)\n"
            "(rule q (condition \"B.NetName == 'probe' && A.intersectsArea('cut')\") (constraint clearance (min 0.12mm)))\n"
            "(rule second (condition \"B.NetName == 'D' && A.intersectsArea('cut')\") (constraint clearance (min 0.12mm)))\n";
        CHECK_FALSE(run_case(near, same_fill).ambiguous_zone_queries);
        CHECK_FALSE(run_case(near, same_outline).ambiguous_zone_queries);
        // Short circuits skip the conflicting query.
        const std::string skip_first =
            "(version 1)\n"
            "(rule q (condition \"B.Type == 'Via' && A.intersectsArea('cut')\") (constraint clearance (min 0.12mm)))\n"
            "(rule second (condition \"B.NetName == 'D' && A.intersectsKeepout('cut')\") (constraint clearance (min 0.12mm)))\n";
        const std::string unreached =
            "(version 1)\n"
            "(rule q (condition \"B.NetName == 'probe' && (A.intersectsKeepout('cut') && A.intersectsArea('cut'))\") (constraint clearance (min 0.12mm)))\n"
            "(rule second (condition \"B.NetName == 'D' && A.intersectsKeepout('cut')\") (constraint clearance (min 0.12mm)))\n";
        const std::string common_first =
            "(version 1)\n"
            "(rule previous (condition \"A.intersectsKeepout('cut')\") (constraint clearance (min 0.2mm)))\n"
            "(rule q (condition \"B.NetName == 'probe' && A.intersectsArea('cut')\") (constraint clearance (min 0.12mm)))\n"
            "(rule second (condition \"B.NetName == 'D' && A.intersectsKeepout('cut')\") (constraint clearance (min 0.12mm)))\n";
        const std::string other_area =
            "(version 1)\n"
            "(rule q (condition \"B.NetName == 'probe' && A.intersectsArea('absent')\") (constraint clearance (min 0.12mm)))\n"
            "(rule second (condition \"B.NetName == 'D' && A.intersectsKeepout('cut')\") (constraint clearance (min 0.12mm)))\n";
        CHECK_FALSE(run_case(near, skip_first).ambiguous_zone_queries);
        CHECK_FALSE(run_case(near, unreached).ambiguous_zone_queries);
        CHECK_FALSE(run_case(near, common_first).ambiguous_zone_queries);
        CHECK_FALSE(run_case(near, other_area).ambiguous_zone_queries);
        // Far track (> 1 mm outside zone bbox), other layer, same net, and no-effect gap.
        CHECK_FALSE(run_case(make_board(22, 23, 7.2205), outline_first).ambiguous_zone_queries);
        CHECK_FALSE(run_case(make_board(14, 16, 7.2205, "F.Cu"), outline_first).ambiguous_zone_queries);
        CHECK_FALSE(run_case(make_board(14, 16, 7.2205, "In2.Cu"), outline_first).ambiguous_zone_queries);
        CHECK_FALSE(run_case(make_board(14, 16, 7.2205, "In1.Cu", "probe"), outline_first).ambiguous_zone_queries);
        CHECK_FALSE(run_case(make_board(14, 16, 7.31), outline_first).ambiguous_zone_queries);

        // Earlier thermal provider seeds the answer before track clearances.
        Pcb th(false, 2);
        th.edge_rect(0, 0, 25, 20);
        th.segment(14, 10, 16, 10, 0.2, "In1.Cu", "probe");
        th.segment(14, 7.2205, 16, 7.2205, 0.2, "In1.Cu", "D");
        th.raw("(footprint \"T1\" (layer \"In1.Cu\") (at 11 5.5) (uuid \"fp-th\")"
               " (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"In1.Cu\") (net \"P\") (uuid \"pad-th\")))");
        th.raw("(zone (net \"P\") (layer \"In1.Cu\") (uuid \"pour-th\") (fill yes)"
               " (polygon (pts (xy 9 4) (xy 20 4) (xy 20 16) (xy 9 16)))"
               " (filled_polygon (layer \"In1.Cu\") (pts (xy 10 4) (xy 20 4) (xy 20 7) (xy 12 7)"
               " (xy 12 13) (xy 20 13) (xy 20 16) (xy 10 16))))");
        th.raw("(zone (net 0) (net_name \"\") (layers \"In1.Cu\") (uuid \"cut-th\") (name \"cut\")"
               " (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))"
               " (polygon (pts (xy 4 3) (xy 10 3) (xy 10 17) (xy 4 17))))");
        const auto th_board = read_board(th.str());
        auto th_rules = with_rules(th_board,
            "(version 1)\n"
            "(rule th (condition \"A.intersectsArea('cut')\") (constraint min_resolved_spokes 1))\n"
            "(rule q (condition \"B.NetName == 'probe' && A.intersectsArea('cut')\") (constraint clearance (min 0.12mm)))\n"
            "(rule second (condition \"B.NetName == 'D' && A.intersectsKeepout('cut')\") (constraint clearance (min 0.12mm)))\n");
        th_rules.severities.erase("starved_thermal");
        DrcOptions th_opt;
        th_opt.threads = 1;
        CHECK_FALSE(run_drc(th_board, th_rules, th_opt).ambiguous_zone_queries);
    }
}
