// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Assertion rules: which items fail, as KiCad 10.0.9 decides it (tests/kicad/assertions has the
// same cases on a board that KiCad checks), and which rules HyperDRC can't check fully.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "assertions.hpp"
#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/report.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Matchers::ContainsSubstring;

namespace {

using Names = std::vector<std::string>;

std::string uuid(const Board& b, const ItemRef& r) {
    const auto i = static_cast<std::size_t>(r.index);
    switch (r.kind) {
        case ItemKind::Track: return b.tracks[i].uuid;
        case ItemKind::Via: return b.vias[i].uuid;
        case ItemKind::Edge: return b.edges[i].uuid;
        case ItemKind::Graphic: return b.graphics[i].uuid;
        case ItemKind::Pad: return b.pads[i].uuid;
        case ItemKind::Zone: return b.zones[i].uuid;
        case ItemKind::Footprint: return b.footprints[i].uuid;
        default: break;
    }
    return "";
}

DrcResult check_text(const Board& b, const std::string& rules_text, int threads = 1, const std::string& severity = "") {
    Rules r;
    hd::test::ignore_dangling(r);
    r.clearance = 0;
    r.hole_to_hole = r.hole_clearance = r.edge_clearance = 0;
    r.severities[vt::kInvalidOutline] = "ignore";
    r.severities[vt::kZonesIntersect] = "ignore";
    if (!severity.empty()) r.severities["assertion_failure"] = severity;
    std::vector<std::vector<std::string>> layers;
    for (const auto& l : b.copper_layers) layers.push_back({l});
    r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)\n" + rules_text, layers));
    REQUIRE(r.custom->errors.empty());
    DrcOptions o;
    o.threads = threads;
    o.propagate_nets = false;
    return run_drc(b, r, o);
}

struct Answer {
    Names failed;  // the uuids of the items, sorted
    bool partial = false;
};

// The items that fail `test`, of those that `condition` selects.
Answer failing(const Board& b, const std::string& condition, const std::string& test) {
    INFO(condition << " => " << test);
    const DrcResult r = check_text(b, "(rule r " + (condition.empty() ? "" : "(condition \"" + condition + "\") ") +
                                          "(constraint assertion \"" + test + "\"))\n");
    Answer a;
    for (const auto& v : r.violations)
        if (v.type == vt::kAssertion) a.failed.push_back(uuid(b, v.items.at(0)));
    std::sort(a.failed.begin(), a.failed.end());
    a.partial = !r.partial_rules.empty();
    return a;
}

// The same for a rule that HyperDRC can check fully.
Names fails(const Board& b, const std::string& condition, const std::string& test) {
    Answer a = failing(b, condition, test);
    INFO(condition << " => " << test);
    CHECK_FALSE(a.partial);
    return a.failed;
}

std::string rect(double x0, double y0, double x1, double y1) {
    std::ostringstream s;
    s << "(polygon (pts (xy " << x0 << " " << y0 << ") (xy " << x1 << " " << y0 << ") (xy " << x1 << " " << y1 << ") (xy " << x0 << " " << y1 << ")))";
    return s.str();
}

std::string area(const std::string& name, const std::string& layers, double x0, double y0, double x1, double y1) {
    return "(zone (net 0) (net_name \"\") (layers " + layers + ") (uuid \"" + name + "\") (name \"" + name +
           "\") (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed)) " + rect(x0, y0, x1, y1) + ")";
}

std::string pour(const std::string& id, const std::string& layers, const std::string& extra = "") {
    return "(zone (net \"N1\") " + layers + " (uuid \"" + id + "\") " + extra + " (fill yes) " + rect(41, 21, 44, 24) + ")";
}

// A footprint on one side with an SMD pad ("<ref>.1"), a through-hole pad 3 mm beside it
// ("<ref>.2") and a courtyard round both.
std::string fp(const std::string& ref, double x, double y, bool back, const std::string& extra = "") {
    const std::string s = back ? "B" : "F";
    std::ostringstream o;
    o << "(footprint \"L:" << ref << "\" (layer \"" << s << ".Cu\") (uuid \"" << ref << "\") (at " << x << " " << y
      << ") (property \"Reference\" \"" << ref << "\") (fp_rect (start -2 -2) (end 5 2) (layer \"" << s << ".CrtYd\"))"
      << " (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"" << s << ".Cu\") (uuid \"" << ref << ".1\"))"
      << " (pad \"2\" thru_hole circle (at 3 0) (size 1.6 1.6) (drill 0.8) (layers \"*.Cu\") (net \"N1\") (uuid \"" << ref << ".2\")) " << extra << ")";
    return o.str();
}

std::string via(const std::string& id, double x, double y, double size, const std::string& from, const std::string& to, const std::string& type = "") {
    std::ostringstream o;
    o << "(via " << type << " (at " << x << " " << y << ") (size " << size << ") (drill 0.3) (layers \"" << from << "\" \"" << to
      << "\") (net \"N1\") (uuid \"" << id << "\"))";
    return o.str();
}

// Every kind of item that HyperDRC reads, on four copper layers.
Board board() {
    Pcb p(false, 2);
    p.edge_rect(0, 0, 60, 40);
    p.segment(20, 20, 25, 20, 0.2, "F.Cu", "N1", "tf").segment(20, 22, 25, 22, 0.3, "B.Cu", "N1", "tb").segment(20, 24, 25, 24, 0.2, "In1.Cu", "", "ti");
    p.raw(via("vt", 20, 5, 0.6, "F.Cu", "B.Cu")).raw(via("vb", 24, 5, 0.5, "In1.Cu", "In2.Cu", "buried")).raw(via("vm", 28, 5, 0.6, "B.Cu", "In2.Cu", "micro"));
    p.raw(fp("RF", 10, 10, false)).raw(fp("RB", 10, 20, true));
    p.raw(pour("zf", "(layer \"F.Cu\")")).raw(pour("zm", "(layers \"F.Cu\" \"In1.Cu\")")).raw(pour("zs", "(layer \"F.SilkS\")"));
    p.raw(pour("zt", "(layer \"B.Cu\")", "(attr (teardrop (type padvia)))"));
    p.raw(area("af", "\"F.Cu\"", 1, 1, 30, 30)).raw(area("ab", "\"B.Cu\"", 1, 1, 30, 30)).raw(area("afb", "\"F.Cu\" \"B.Cu\"", 1, 1, 30, 30));
    return read_board(p.str());
}

}  // namespace

TEST_CASE("an assertion that is true, one that is false and one with an unknown property", "[drc][assertion]") {
    const Board b = board();
    CHECK(fails(b, "A.Type == 'Via'", "A.Hole >= 0.3mm").empty());
    CHECK(fails(b, "A.Type == 'Via'", "A.Diameter >= 0.6mm") == Names{"vb"});
    CHECK(fails(b, "A.Type == 'Via'", "A.Width > 0mm") == Names{"vb", "vm", "vt"});  // a via has no Width
    CHECK(fails(b, "A.Type == 'Via'", "").empty());                                   // KiCad: a blank test holds
    const RuleFile f = parse_rule_file("(version 1) (rule r (constraint assertion \"A.Bogus == 1\") (constraint clearance (min 1mm)))", {{"F.Cu"}});
    CHECK(f.errors.empty());
    REQUIRE(f.rules.size() == 1);
    CHECK_FALSE(f.rules[0].applied());  // nor is its clearance
    CHECK_THAT(f.rules[0].not_applied.at(0), ContainsSubstring("assertion uses property A.Bogus"));
}

TEST_CASE("assertions see each item as KiCad does", "[drc][assertion]") {
    const Board b = board();
    // A.Type: a teardrop is a track.
    CHECK(fails(b, "A.Type == 'Track'", "1 == 2") == Names{"tb", "tf", "ti", "zt"});
    CHECK(fails(b, "A.Type == 'Zone'", "1 == 2") == Names{"ab", "af", "afb", "zf", "zm", "zs"});
    CHECK(fails(b, "A.Type == 'Footprint'", "1 == 2") == Names{"RB", "RF"});
    CHECK(fails(b, "A.Type == 'Graphic' && A.Layer == 'Edge.Cuts'", "1 == 2") == Names{"edge-rect"});
    // The size of each track, not of the first of its kind.
    CHECK(fails(b, "A.Type == 'Track'", "A.Width >= 0.25mm") == Names{"tf", "ti", "zt"});
    // A.Layer: a pad has its footprint's; a zone on two layers has one that equals no layer.
    CHECK(fails(b, "A.Type == 'Pad'", "A.Layer == 'F.Cu'") == Names{"RB.1", "RB.2"});
    CHECK(fails(b, "A.Type == 'Footprint'", "A.Layer == 'F.Cu'") == Names{"RB"});
    CHECK(fails(b, "A.Type == 'Zone'", "A.Layer == 'F.Cu'") == Names{"ab", "afb", "zm", "zs"});
    CHECK(fails(b, "A.Type == 'Zone'", "A.Layer != 'F.Cu'") == Names{"af", "zf"});
    CHECK(fails(b, "A.Type == 'Zone' && A.Layer == 'F.Silkscreen'", "1 == 2") == Names{"zs"});  // KiCad's name for F.SilkS
    CHECK(fails(b, "A.Type == 'Via'", "A.Layer != 'F.Cu'") == Names{"vb", "vm", "vt"});
    // L.Layer: the item's own; a via's first; F.Cu for every pad.
    CHECK(fails(b, "A.Type == 'Pad'", "L.Layer == 'F.Cu'").empty());
    CHECK(fails(b, "A.Type == 'Via'", "L.Layer == 'In*.Cu'") == Names{"vt"});
    CHECK(fails(b, "A.Type == 'Track'", "L.Layer == 'In1.Cu'") == Names{"tb", "tf", "zt"});
    CHECK(fails(b, "A.Type == 'Zone'", "L.Layer != 'F.Cu'") == Names{"af", "zf"});
    // Nets: a graphic and a zone on no copper layer have net 0, a footprint has none.
    CHECK(fails(b, "A.Type == 'Graphic' && A.Layer == 'Edge.Cuts'", "A.NetName == '' && A.NetClass == 'Default' && A.Net == 0").empty());
    CHECK(fails(b, "A.Type == 'Zone'", "A.NetName == 'N1'") == Names{"ab", "af", "afb", "zs"});
    CHECK(fails(b, "A.Type == 'Footprint'", "A.NetName == ''") == Names{"RB", "RF"});
    // The parent footprint: a footprint has its own reference, but isn't a member of itself.
    CHECK(fails(b, "A.Type == 'Pad'", "A.memberOfFootprint('RF')") == Names{"RB.1", "RB.2"});
    CHECK(fails(b, "A.Type == 'Footprint'", "A.Reference == 'RF'") == Names{"RB"});
    CHECK(fails(b, "A.Type == 'Footprint'", "A.memberOfFootprint('RF')") == Names{"RB", "RF"});
    // Item B is no item.
    CHECK(fails(b, "A.Type == 'Via'", "B.Type != 'Via'") == Names{"vb", "vm", "vt"});
    CHECK(fails(b, "B.Type == 'Via'", "1 == 2").empty());
}

TEST_CASE("area functions in assertions: on the item's own layer, every pad on F.Cu", "[drc][assertion][area]") {
    const Board b = board();
    CHECK(fails(b, "A.Type == 'Pad'", "A.intersectsArea('af')") == Names{"RB.1"});   // shares no layer with it
    CHECK(fails(b, "A.Type == 'Pad'", "A.intersectsArea('ab')") == Names{"RB.1", "RB.2", "RF.1", "RF.2"});
    CHECK(fails(b, "A.Type == 'Pad'", "A.intersectsArea('afb')").empty());
    CHECK(fails(b, "A.Type == 'Pad'", "A.enclosedByArea('ab')") == Names{"RF.1"});   // needs only a shared layer
    CHECK(fails(b, "A.Type == 'Via'", "A.intersectsArea('af')") == Names{"vb", "vm"});
    CHECK(fails(b, "A.Type == 'Track'", "A.intersectsArea('af')") == Names{"tb", "ti", "zt"});
    CHECK(fails(b, "A.Type == 'Footprint'", "A.intersectsArea('af')") == Names{"RB"});
    CHECK(fails(b, "A.Type == 'Graphic' && A.Layer == 'Edge.Cuts'", "!A.intersectsArea('af')").empty());
    // The front courtyard is the one on the footprint's own side.
    CHECK(fails(b, "A.Type == 'Pad'", "A.intersectsCourtyard('RB')") == Names{"RF.1", "RF.2"});
    CHECK(fails(b, "A.Type == 'Pad'", "A.intersectsFrontCourtyard('RB')") == Names{"RF.1", "RF.2"});
    CHECK(fails(b, "A.Type == 'Pad'", "!A.intersectsBackCourtyard('RB')").empty());
}

TEST_CASE("every assertion rule counts, whatever its layer, with its own severity", "[drc][assertion]") {
    const Board b = board();
    const std::string via = "(condition \"A.Type == 'Via' && A.Via_Type == 'Buried'\") ";
    const std::string rules = "(rule a (layer \"F.Cu\") " + via + "(constraint assertion \"1 == 2\"))\n(rule b (severity warning) " + via +
                              "(constraint assertion \"0\"))\n(rule c (severity exclusion) " + via + "(constraint assertion \"'x'\"))\n(rule d (severity ignore) " +
                              via + "(constraint assertion \"0\"))\n";
    const DrcResult r = check_text(b, rules);
    REQUIRE(r.violations.size() == 3);
    CHECK((r.violations[0].rule == 0 && r.violations[0].severity == "error"));
    CHECK((r.violations[1].rule == 1 && r.violations[1].severity == "warning"));
    CHECK((r.violations[2].rule == 2 && r.violations[2].severity == "error"));  // KiCad reports an error
    CHECK(r.partial_rules.empty());
    CHECK(describe(b, r.violations[0]) == "assertion_failure: rule 'a' asserts 1 == 2 at (24.000, 5.000) mm: via N1 (line " +
                                              std::to_string(b.vias[1].line) + ")");
    // The report is the same for any number of threads.
    const DrcResult r4 = check_text(b, rules, 4);
    REQUIRE(r4.violations.size() == 3);
    for (std::size_t i = 0; i < 3; ++i) CHECK(describe(b, r4.violations[i]) == describe(b, r.violations[i]));
    // A type that the board ignores is not run: no finding, and nothing left unchecked.
    const DrcResult off = check_text(b, rules + "(rule all (constraint assertion \"1 == 2\"))\n", 1, "ignore");
    CHECK(off.violations.empty());
    CHECK(off.partial_rules.empty());
    CHECK(check_text(b, rules, 1, "warning").violations.at(0).severity == "warning");
}

TEST_CASE("a rule that can fail on an item HyperDRC doesn't read is only partly applied", "[drc][assertion]") {
    const Board b = board();
    const DrcResult all = check_text(b, "(rule all (constraint assertion \"A.Type != 'Via'\"))\n(rule none (constraint assertion \"1 == 2\"))\n");
    REQUIRE(all.partial_rules.size() == 1);  // text isn't a via: the first rule holds for it
    CHECK(all.partial_rules[0].first == 1);
    CHECK_THAT(all.partial_rules[0].second, ContainsSubstring("(Text, Text Box, Table, Table Cell, Dimension, Leader, Target, Barcode, Graphic)"));
    // What selects no text, or no graphic but the outline, is answered in full.
    CHECK_FALSE(failing(b, "A.NetClass == 'HV'", "A.Width > 1mm").partial);
    CHECK_FALSE(failing(b, "A.Type == 'Pad' || A.Diameter > 0mm", "1 == 2").partial);
    CHECK(failing(b, "A.Type == 'Graphic'", "1 == 2").partial);
    CHECK(failing(b, "A.Layer == 'F.SilkS'", "1 == 2").partial);
    CHECK(failing(b, "A.Reference == 'RF'", "1 == 2").partial);
    CHECK(failing(b, "A.memberOfFootprint('RF')", "1 == 2").partial);
    CHECK(failing(b, "A.intersectsArea('af')", "1 == 2").partial);
    // A comparison on unread text or a drawing cannot rule it out.
    CHECK(failing(b, "A.Type == 'Text' && A.Height >= 1mm", "1 == 2").partial);
    CHECK(failing(b, "A.Type == 'Text' && A.Thickness > 0mm", "1 == 2").partial);
    CHECK(failing(b, "A.Type == 'Graphic' && A.Line_Width > 0mm", "1 == 2").partial);
    // The footprint's silkscreen could meet a courtyard. A yes from its pads is sure.
    const std::string edge = "A.Type == 'Graphic' && A.Layer == 'Edge.Cuts'";
    CHECK(fails(b, edge, "A.Width == 60mm && A.Line_Width == 0.05mm && A.Shape == 'Rectangle'").empty());
    CHECK(failing(b, edge, "A.intersectsCourtyard('RF')").partial);
    const Answer crt = failing(b, "A.Type == 'Footprint'", "A.intersectsCourtyard('RF')");
    CHECK(crt.partial);
    CHECK(crt.failed.empty());
    CHECK(fails(b, "A.Type == 'Footprint'", "A.intersectsCourtyard('R*')").empty());
}

TEST_CASE("assertions fail closed on graphics on copper, other layers and skipped items", "[drc][assertion]") {
    auto with = [](const std::string& extra) {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 40).segment(5, 5, 9, 5, 0.2, "F.Cu", "N1", "t").raw(fp("RF", 10, 10, false)).raw(area("af", "\"F.Cu\"", 1, 1, 30, 30)).raw(extra);
        return read_board(p.str());
    };
    const std::string line = "(gr_line (start 1 35) (end 5 35) (stroke (width 0.2)) (layer \"F.Cu\") (net \"N1\") (uuid \"g\"))";
    const Board plain = with(""), copper = with(line);
    CHECK_FALSE(failing(plain, "A.NetName == 'N1'", "A.Width < 1mm").partial);
    CHECK(fails(copper, "A.NetName == 'N1'", "A.Width < 1mm").empty());
    CHECK(fails(copper, "A.NetName == 'N1'", "A.Type != 'Graphic'") == Names{"g"});
    CHECK(fails(copper, "A.hasNetclass('X') && A.Type == 'Graphic'", "1 == 2").empty());
    CHECK_FALSE(failing(plain, "A.Type == 'Footprint'", "A.enclosedByArea('af')").partial);
    CHECK(failing(copper, "A.Type == 'Footprint'", "A.enclosedByArea('af')").partial);
    // An area on a layer that isn't copper: the mask of a pad could be in it.
    const Board mask = with(area("am", "\"*.Mask\" \"F&B.SilkS\"", 1, 1, 30, 30));
    CHECK(mask.zones.back().tech_layers.size() == 4);
    CHECK(failing(mask, "A.Type == 'Pad'", "!A.intersectsArea('am')").partial);
    CHECK_FALSE(failing(mask, "A.Type == 'Pad'", "!A.intersectsArea('af')").partial);
    // A paste-only pad: its shape isn't kept.
    const Board paste = with("(footprint \"L:P\" (layer \"F.Cu\") (uuid \"P\") (at 10 10) (pad \"\" smd rect (at 0 0) (size 1 1) (layers \"F.Paste\") (uuid \"P.1\")))");
    CHECK(failing(paste, "A.Type == 'Pad'", "A.intersectsCourtyard('RF')").partial);
    CHECK(fails(paste, "A.Type == 'Pad'", "A.existsOnLayer('F.Cu')") == Names{"P.1"});
    // A curve supplies one graphic. Only a skipped item makes the via rule incomplete.
    const Board curve = with("(gr_curve (pts (xy 1 1) (xy 2 2) (xy 3 1) (xy 4 1)) (layer \"Edge.Cuts\") (uuid \"c\"))");
    CHECK(curve.skipped_items == 0);
    CHECK(fails(curve, "A.Type == 'Via'", "1 == 2").empty());
    // The implicit F.CrtYd layer includes the footprint rectangle. Its
    // assertion data are incomplete. The two outline items are fully checked.
    const auto all_graphics = failing(curve, "A.Type == 'Graphic'", "1 == 2");
    CHECK(all_graphics.partial);
    CHECK(all_graphics.failed == Names{"c", "edge-rect"});
    CHECK(fails(curve, "A.Type == 'Graphic' && A.Layer == 'Edge.Cuts'", "1 == 2") == all_graphics.failed);
    const Board skipped = with(R"((gr_poly (pts (xy 1 1)) (layer "Edge.Cuts")))");
    CHECK(skipped.skipped_items == 1);
    const DrcResult r = check_text(skipped, "(rule v (condition \"A.Type == 'Via'\") (constraint assertion \"1 == 2\"))\n");
    REQUIRE(r.partial_rules.size() == 1);
    CHECK(r.partial_rules[0].second == "some items of the board were skipped (see the notes)");
    CHECK(partial_reason({"Text"}, true) == "the assertion can fail on items that HyperDRC doesn't read, or reads only in part (Text); "
                                            "some items of the board were skipped (see the notes)");
}

TEST_CASE("pads and zones keep the inner layers that the board does not have", "[drc][assertion]") {
    auto pad = [](const std::string& id, const std::string& layers) {
        return "(pad \"" + id + "\" thru_hole circle (at 0 0) (size 1 1) (drill 0.5) (layers " + layers + ") (uuid \"" + id + "\"))";
    };
    Pcb p(false);  // two copper layers
    p.edge_rect(0, 0, 40, 40).raw("(via (at 5 5) (size 0.6) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net 0) (uuid \"v\"))");
    p.raw("(footprint \"L:P\" (layer \"F.Cu\") (uuid \"P\") (at 10 10) " + pad("all", "\"*.Cu\"") + pad("inner", "\"F&B.Cu\" \"*In.Cu\"") +
          pad("one", "\"F&B.Cu\" \"In3.Cu\"") + pad("sides", "\"F&B.Cu\"") + ")");
    // The board's own zones lose them, unless no layer is left. A footprint's zones do not.
    p.raw(area("zall", "\"*.Cu\"", 1, 1, 30, 30)).raw(area("zone3", "\"F.Cu\" \"In3.Cu\"", 1, 1, 30, 30)).raw(area("zinner", "\"*In.Cu\"", 1, 1, 30, 30));
    p.raw("(footprint \"L:Z\" (layer \"F.Cu\") (uuid \"Z\") (at 0 0) " + area("fpzone", "\"F.Cu\" \"In3.Cu\"", 1, 1, 30, 30) + ")");
    const Board b = read_board(p.str());
    CHECK(b.pads[0].absent_inner == 0x7FFFFFFEu);
    CHECK(b.pads[2].absent_inner == 1u << 3);
    CHECK(fails(b, "A.Type == 'Pad'", "A.existsOnLayer('In3.Cu')") == Names{"sides"});
    CHECK(fails(b, "A.Type == 'Pad'", "A.existsOnLayer('In30.Cu')") == Names{"one", "sides"});
    CHECK(fails(b, "A.Type == 'Via'", "A.existsOnLayer('In*.Cu')") == Names{"v"});  // a via has the board's layers only
    CHECK(fails(b, "A.Type == 'Zone'", "A.existsOnLayer('In3.Cu')") == Names{"zall", "zone3"});
    CHECK(fails(b, "A.Type == 'Zone'", "A.Layer == 'F.Cu'") == Names{"fpzone", "zall", "zinner"});
}

TEST_CASE("assertions see board and footprint drawings on disabled copper", "[drc][assertion]") {
    const Board b = read_board(Pcb().raw(R"(
        (gr_line (start 5 5) (end 10 5) (layer In1.Cu) (uuid board))
        (footprint T (layer F.Cu) (at 10 15) (fp_line (start 0 0) (end 5 0) (layer In1.Cu) (uuid fp)))
    )").str());
    CHECK(fails(b, "A.Type == 'Graphic' && A.existsOnLayer('In1.Cu')", "1 == 2") == Names{"board", "fp"});
    CHECK(fails(b, "A.Type == 'Graphic' && A.Layer == 'In1.Cu'", "A.existsOnLayer('F.Cu')") == Names{"board", "fp"});
}

TEST_CASE("disabled and assertion markers share the routed arc centre", "[drc][assertion]") {
    const Board b = read_board(Pcb().arc(30, 20, 35, 15, 40, 20, 0.2, "In1.Cu", "GND").str());
    const auto result = check_text(b, R"((rule arc (condition "A.Type == 'Track'") (constraint assertion "1 == 2")))");
    REQUIRE(result.violations.size() == 2);
    CHECK(result.violations[0].type == vt::kAssertion);
    CHECK(result.violations[1].type == vt::kDisabledLayer);
    for (const auto& v : result.violations) {
        CHECK(v.pos.x == 35000000);
        CHECK(v.pos.y == 20000000);
    }
}

TEST_CASE("an outline graphic is one item, with its footprint", "[drc][assertion]") {
    Pcb p(false);
    p.edge_rect(0, 0, 40, 40);
    p.raw("(gr_circle (center 20 30) (end 22 30) (stroke (width 0.1)) (fill no) (layer \"Edge.Cuts\") (uuid \"hole\"))");
    p.raw(fp("RF", 10, 10, false, "(fp_line (start 0 5) (end 3 5) (stroke (width 0.1)) (layer \"Edge.Cuts\") (uuid \"slot\"))"));
    const Board b = read_board(p.str());
    const std::string edge = "A.Type == 'Graphic' && A.Layer == 'Edge.Cuts'";
    CHECK(fails(b, edge, "A.Width == 0mm") == Names{"edge-rect"});
    CHECK(fails(b, edge, "A.Line_Width == 0.1mm") == Names{"edge-rect"});
    CHECK(fails(b, edge, "A.Reference == 'RF'") == Names{"edge-rect", "hole"});
    CHECK(fails(b, edge, "A.memberOfFootprint('RF')") == Names{"edge-rect", "hole"});
    const DrcResult r = check_text(b, "(rule e (condition \"" + edge + "\") (constraint assertion \"A.Net > 0\"))\n");
    REQUIRE(r.violations.size() == 3);
    CHECK((r.violations[1].pos.x == 20e6 && r.violations[1].pos.y == 30e6));  // the centre, as KiCad
}

TEST_CASE("assertions see each item's own group and sheet", "[drc][assertion]") {
    Pcb p(false);
    p.edge_rect(0, 0, 40, 40).segment(5, 5, 9, 5, 0.2, "F.Cu", "N1", "t1").segment(5, 8, 9, 8, 0.2, "F.Cu", "N1", "t2");
    p.raw(fp("RF", 10, 15, false, "(sheetname \"/power/\") (fp_line (start 0 5) (end 3 5) (stroke (width 0.1)) (layer \"Edge.Cuts\") (uuid \"slot\"))"));
    p.raw(fp("RB", 10, 25, true, "(sheetname \"/io/\")"));
    // KiCad compares ids as uuids, so the members need real ones.
    const std::string g = "00000000-0000-4000-8000-0000000000";
    p.raw("(segment (start 5 11) (end 9 11) (width 0.2) (layer \"F.Cu\") (net \"N1\") (uuid \"" + g + "01\"))");
    p.raw("(group \"Buck\" (uuid \"" + g + "02\") (members \"" + g + "01\"))");
    const Board b = read_board(p.str());
    CHECK(fails(b, "A.Type == 'Track'", "A.memberOfGroup('B*')") == Names{"t1", "t2"});  // each track, though they look alike
    CHECK(fails(b, "A.Type == 'Pad'", "A.memberOfSheet('/power')") == Names{"RB.1", "RB.2"});
    CHECK(fails(b, "A.Type == 'Footprint'", "A.memberOfSheetOrChildren('/power')") == Names{"RB"});
    CHECK(fails(b, "A.Type == 'Graphic' && A.Layer == 'Edge.Cuts'", "A.memberOfSheet('/power')") == Names{"edge-rect"});
    // Text can be in a group or in a footprint, and HyperDRC doesn't read which.
    CHECK(failing(b, "A.memberOfGroup('B*')", "1 == 2").partial);
    CHECK(failing(b, "A.memberOfSheet('/io')", "1 == 2").partial);
}

TEST_CASE("an outline assertion marks the placed arc centre", "[drc][assertion]") {
    Pcb p(false);
    p.edge_rect(0, 0, 60, 36);
    p.raw(R"((footprint "L:A" (layer "F.Cu") (at 45 16 30)
        (fp_arc (start -2 0) (mid 0 2) (end 2.000003 0)
            (stroke (width 0.2) (type solid)) (layer "Edge.Cuts") (uuid "placed"))))");
    const Board b = read_board(p.str());
    const auto result = check_text(b, R"((rule centre
        (condition "A.Type == 'Graphic' && A.Layer == 'Edge.Cuts' && A.Shape == 'Arc'")
        (constraint assertion "1 == 2")))");
    CHECK(result.partial_rules.empty());
    REQUIRE(result.violations.size() == 1);
    const auto& v = result.violations.front();
    REQUIRE(v.type == vt::kAssertion);
    CHECK(uuid(b, v.items.at(0)) == "placed");
    CHECK((v.pos.x == 45000001 && v.pos.y == 15999997));
}

TEST_CASE("an assertion rule doesn't change the other checks", "[drc][assertion]") {
    Pcb p(false);
    p.segment(5, 5, 9, 5, 0.2, "F.Cu", "A", "a").segment(5, 5.4, 9, 5.4, 0.2, "F.Cu", "B", "b");
    const Board b = read_board(p.str());
    const std::string clear = "(rule c (constraint clearance (min 0.3mm)))\n";
    const DrcResult one = check_text(b, clear + "(rule a (condition \"A.Type == 'Track'\") (constraint assertion \"A.Width > 0.1mm\"))\n");
    REQUIRE(one.violations.size() == 1);
    CHECK(one.violations[0].type == "clearance");
    CHECK(one.violations[0].rule == 0);
    // Both kinds of constraint in one rule.
    const DrcResult both = check_text(b, "(rule c (condition \"A.Type == 'Track'\") (constraint clearance (min 0.3mm)) (constraint assertion \"A.NetName == 'A'\"))\n");
    REQUIRE(both.violations.size() == 2);
    CHECK(both.violations[0].type == "assertion_failure");
    CHECK(uuid(b, both.violations[0].items[0]) == "b");
    CHECK(both.violations[1].type == "clearance");
}

TEST_CASE("assertions remain partial on drawings on undeclared user layers", "[drc][assertion]") {
    for (const std::string layer : {"Eco1.User", "Cmts.User", "User.1"}) {
        const std::string rule = "(rule user (condition \"A.Type == 'Graphic' && A.Layer == '" + layer +
                                 "'\") (constraint assertion \"1 == 2\"))";
        Rules rules;
        rules.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)" + rule, {}));
        REQUIRE(rules.custom->errors.empty());
        const auto what = (reads::kAll & ~reads::kMaskRuleGraphics) | rule_reads(*rules.custom);
        for (bool footprint : {false, true}) {
            for (bool local : {false, true}) {
                CAPTURE(layer, footprint, local);
                std::string line = footprint ? "(fp_line" : "(gr_line";
                line += " (start 1 1) (end 2 2) (stroke (width 0.1) (type solid)) (layer \"" + layer + "\")";
                if (local) line += " (solder_mask_margin 0.1)";
                line += ")";
                if (footprint) line = "(footprint X (layer F.Cu) (at 0 0) " + line + ")";
                const Board b = read_board("(kicad_pcb (layers (0 F.Cu signal) (2 B.Cu signal)) " + line + ")", nullptr, 0, what);
                const auto result = run_drc(b, rules);
                REQUIRE(result.partial_rules.size() == 1);
                CHECK_THAT(result.partial_rules.front().second, ContainsSubstring("Graphic"));
                CHECK_FALSE(custom_rules_complete(rules, &result));
            }
        }
    }
}
