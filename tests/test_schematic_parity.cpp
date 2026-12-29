// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Schematic parity: the footprints against a netlist. tests/kicad/schematic_parity.kicad_pcb
// compares the same types with KiCad.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <sstream>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/netlist.hpp"
#include "hd/report.hpp"

using namespace hd;
using Catch::Matchers::ContainsSubstring;

namespace {

std::string pad(const std::string& number, const std::string& net, const std::string& more = "") {
    return "(pad \"" + number + "\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\")" +
           (net.empty() ? "" : " (net \"" + net + "\")") + more + ")";
}

struct Fp {
    std::string reference = "R1", value = "10k", id = "Lib:R", more;
    std::string pads = pad("1", "/A") + pad("2", "/B");
};

int placed = 0;
std::string footprint(const Fp& f) {
    ++placed;
    return "(footprint \"" + f.id + "\" (layer \"F.Cu\") (uuid \"fp" + std::to_string(placed) + "\") (at " + std::to_string(placed * 10) +
           " 5) (property \"Reference\" \"" + f.reference + "\" (at 0 0) (layer \"F.SilkS\")) (property \"Value\" \"" + f.value +
           "\" (at 0 0) (layer \"F.Fab\")) " + f.more + f.pads + ")\n";
}

std::string board(const std::vector<Fp>& fps, const std::string& version = "20260206") {
    placed = 0;
    std::string s = "(kicad_pcb (version " + version + ") (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal))\n";
    for (const auto& f : fps) s += footprint(f);
    return s + "(gr_rect (start -100 -100) (end 100 100) (fill no) (layer \"Edge.Cuts\"))\n)\n";
}

struct Sym {
    std::string reference = "R1", value = "10k", id = "Lib:R", more;
    std::vector<std::pair<std::string, std::string>> pins{{"1", "/A"}, {"2", "/B"}};
    std::string filters;
};

std::string netlist(const std::vector<Sym>& syms) {
    std::string comps, parts, nets;
    int code = 0;
    for (const auto& s : syms) {
        comps += "(comp (ref \"" + s.reference + "\") (value \"" + s.value + "\") (footprint \"" + s.id + "\") (libsource (lib \"L\") (part \"" +
                 s.reference + "\")) " + s.more + ")";
        parts += "(libpart (lib \"L\") (part \"" + s.reference + "\") (footprints " + s.filters + "))";
        for (const auto& [pin, net] : s.pins)
            nets += "(net (code \"" + std::to_string(++code) + "\") (name \"" + net + "\") (node (ref \"" + s.reference + "\") (pin \"" + pin + "\")))";
    }
    return "(export (version \"E\") (components " + comps + ") (libparts " + parts + ") (nets " + nets + "))";
}

DrcResult check(const std::string& pcb, const std::string& net, Rules rules = {}) {
    rules.severities.emplace(vt::kFiltersMismatch, "warning");  // KiCad ignores this type by default
    const Netlist n = read_netlist(net);
    DrcOptions opt;
    opt.netlist = &n;
    return run_drc(read_board(pcb, nullptr, ReadFields::Yes), rules, opt);
}

// The findings as "type: message", without the copper findings of the overlapping pads.
std::vector<std::string> parity(const std::string& pcb, const std::string& net) {
    std::vector<std::string> out;
    for (const auto& v : check(pcb, net).violations)
        if (!v.message.empty()) out.push_back(v.type + ": " + v.message);
    return out;
}
using Found = std::vector<std::string>;

}  // namespace

TEST_CASE("a board that agrees with its schematic has no parity findings", "[parity]") {
    CHECK(parity(board({{}}), netlist({{}})).empty());
    CHECK(parity(board({}), netlist({})).empty());
}

TEST_CASE("without a netlist no parity check runs", "[parity]") {
    for (const auto& v : run_drc(read_board(board({{}, {}}), nullptr, ReadFields::Yes), Rules{}).violations) CHECK(v.message.empty());
}

TEST_CASE("two footprints with one reference", "[parity]") {
    Fp a, b, c, only;
    b.reference = "r1";  // upper and lower case alike
    only.more = "(attr board_only)";
    // The second and third are findings against the first. "r1" has no symbol: other checks
    // compare a reference as it is.
    const DrcResult r = check(board({a, b, c}), netlist({{}}));
    std::vector<std::vector<int>> items;
    for (const auto& v : r.violations) {
        if (v.type != vt::kDuplicateFootprints) continue;
        CHECK(v.message == "Duplicate footprints");
        CHECK(v.severity == "warning");
        items.push_back({v.items.at(0).index, v.items.at(1).index});
        CHECK(v.pos.x == (v.items[0].index + 1) * 10e6);
    }
    CHECK(items == std::vector<std::vector<int>>{{1, 0}, {2, 0}});
    CHECK(parity(board({a, b}), netlist({{}})) == Found{"duplicate_footprints: Duplicate footprints", "extra_footprint: Extra footprint"});
    // One that is only on the board is no duplicate of another, but another can be one of it.
    CHECK(parity(board({a, only}), netlist({{}})).empty());
    CHECK(parity(board({only, a}), netlist({{}})) == Found{"duplicate_footprints: Duplicate footprints"});
}

TEST_CASE("a symbol without a footprint, and a footprint without a symbol", "[parity]") {
    Sym r2;
    r2.reference = "R2";
    const DrcResult r = check(board({{}}), netlist({{}, r2}));
    REQUIRE(r.violations.size() == 2);  // with the short of the two pads, which overlap
    const Violation& v = r.violations[0].type == vt::kMissingFootprint ? r.violations[0] : r.violations[1];
    CHECK(v.message == "Missing footprint R2 (10k)");
    CHECK(v.items.empty());

    Fp h, only;
    h.reference = "H1";
    only.reference = "H2";
    only.more = "(attr exclude_from_bom board_only)";
    CHECK(parity(board({{}, h, only}), netlist({{}})) == Found{"extra_footprint: Extra footprint"});
}

TEST_CASE("a footprint that differs from its symbol", "[parity]") {
    Fp f;
    f.value = "22k";
    // KiCad's text shows the reference and the footprint's value here.
    CHECK(parity(board({f}), netlist({{}})) == Found{"footprint_symbol_mismatch: Value (R1) doesn't match symbol value (22k)"});
    f = {};
    f.id = "Other:R";
    CHECK(parity(board({f}), netlist({{}})) ==
          Found{"footprint_symbol_mismatch: Other:R doesn't match footprint given by symbol (Lib:R)"});
    Sym s;
    s.id = "";
    CHECK(parity(board({{}}), netlist({s})) == Found{"footprint_symbol_mismatch: Lib:R doesn't match footprint given by symbol ()"});

    const std::string attributes = "footprint_symbol_mismatch: Footprint attributes don't match symbol: ";
    const std::string dnp = attributes + "'Do not populate' settings differ";
    const std::string bom = attributes + "'Exclude from bill of materials' settings differ";
    f = {};
    f.more = "(attr smd dnp exclude_from_bom)";
    s = {};
    CHECK(parity(board({f}), netlist({s})) == Found{dnp, bom});
    s.more = "(property (name \"dnp\")) (property (name \"exclude_from_bom\"))";
    CHECK(parity(board({f}), netlist({s})).empty());
    CHECK(parity(board({{}}), netlist({s})) == Found{dnp, bom});
    f.more = "(attr virtual)";  // before KiCad 6: not in the BOM
    CHECK(parity(board({f}), netlist({s})) == Found{dnp});
}

TEST_CASE("footprint filters", "[parity]") {
    Sym s;
    auto found = [&](const std::string& filters) {
        s.filters = filters;
        return parity(board({{}}), netlist({s}));
    };
    CHECK(found("").empty());
    CHECK(found("(fp)").empty());
    CHECK(found("(fp \"C*\") (fp \"r\")").empty());  // one is enough, in any case
    CHECK(found("(fp \"lib:*\")").empty());         // with a colon: the whole id
    CHECK(found("(fp \"C*\") (fp \"a b\\\\\") (fp \"other:R\")") ==
          Found{"footprint_filters_mismatch: Lib:R doesn't match symbol's footprint filters (C* a\\ b\\\\ other:R)"});
    CHECK(found("(fp \"Lib*\")").size() == 1);  // without a colon: only the name

    // KiCad doesn't run this check unless the project asks for it.
    const Netlist n = read_netlist(netlist({s}));
    DrcOptions opt;
    opt.netlist = &n;
    for (const auto& v : run_drc(read_board(board({{}}), nullptr, ReadFields::Yes), Rules{}, opt).violations) CHECK(v.message.empty());
}

TEST_CASE("the symbol's fields", "[parity]") {
    auto found = [](const std::string& fp_fields, const std::string& sym_fields) {
        Fp f;
        f.more = fp_fields;
        Sym s;
        s.more = "(fields (field (name \"Footprint\") \"x\") (field (name \"Reference\") \"x\") (field (name \"Value\") \"x\")"
                 " (field (name \"Component Class\") \"x\")" + sym_fields + ")";
        return parity(board({f}), netlist({s}));
    };
    CHECK(found("", "").empty());
    CHECK(found("(property \"MPN\" \"A\")", "(field (name \"MPN\") \"A\")").empty());
    CHECK(found("(property \"Extra\" \"A\")", "").empty());  // only the symbol's fields count
    CHECK(found("", "(field (name \"MPN\"))") == Found{"footprint_symbol_field_mismatch: Missing symbol field 'MPN' in footprint"});
    CHECK(found("(property \"MPN\" \"A\")", "(field (name \"MPN\") \"B\") (field (name \"Second\") \"B\")") ==
          Found{"footprint_symbol_field_mismatch: Field 'MPN' differs (PCB: 'A', Schematic: 'B')"});  // the first only
    // The default fields are there without a (property ...).
    CHECK(found("", "(field (name \"Datasheet\") \"~\") (field (name \"Description\"))").empty());
    CHECK(found("(property \"Datasheet\" \"~\")", "(field (name \"Datasheet\"))").empty());
    CHECK(found("", "(field (name \"Datasheet\") \"u\")") ==
          Found{"footprint_symbol_field_mismatch: Field 'Datasheet' differs (PCB: '', Schematic: 'u')"});
    CHECK(found("", "(field (name \"Description\") \"~\")") ==
          Found{"footprint_symbol_field_mismatch: Field 'Description' differs (PCB: '', Schematic: '~')"});
}

TEST_CASE("the pads' nets", "[parity]") {
    auto found = [](const std::string& pads, std::vector<std::pair<std::string, std::string>> pins) {
        Fp f;
        f.pads = pads;
        Sym s;
        s.pins = std::move(pins);
        return parity(board({f}), netlist({s}));
    };
    const std::string t = "net_conflict: ";
    CHECK(found(pad("1", "/A") + pad("1", "/A"), {{"1", "/A"}}).empty());
    CHECK(found(pad("1", "/B"), {{"1", "/A"}}) == Found{t + "Pad net (/B) doesn't match net given by schematic (/A)"});
    CHECK(found(pad("1", ""), {{"1", "/A"}}) == Found{t + "Pad missing net given by schematic (/A)"});
    CHECK(found(pad("1", "/A") + pad("", "/A"), {{"1", "/A"}}) == Found{t + "No corresponding pin found in schematic"});
    CHECK(found(pad("", "") + pad("9", ""), {}).empty());
    CHECK(found(pad("1", "/A"), {{"1", "/A"}, {"2", "/B"}, {"3", "unconnected-(R1-Pad3)"}}) ==
          Found{t + "No pad found for pin 2 (/B) in schematic", t + "No pad found for pin 3 in schematic"});
    // Several pads of one unconnected pin have nets that KiCad made from the pin's.
    CHECK(found(pad("1", "unconnected-(R1-Pad1)_1"), {{"1", "unconnected-(R1-Pad1)"}}).empty());
    CHECK(found(pad("1", "/A_1", " (pintype \"passive+no_connect\")"), {{"1", "/A"}}).empty());
    CHECK(found(pad("1", "/A_1"), {{"1", "/A"}}).size() == 1);
    // A stacked pin stands for each of its numbers, but has no pad of its own.
    CHECK(found(pad("1", "/A") + pad("3", "/A"), {{"[1-3]", "/A"}}) == Found{t + "No pad found for pin [1-3] (/A) in schematic"});
    // The first pin that a number belongs to counts, also when a later one is exactly that number.
    CHECK(found(pad("1", "/A") + pad("2", "/B"), {{"[1,2]", "/A"}, {"2", "/B"}}) ==
          Found{t + "Pad net (/B) doesn't match net given by schematic (/A)", t + "No pad found for pin [1,2] (/A) in schematic"});
    CHECK(found(pad("1", "/A") + pad("2", "/B"), {{"2", "/B"}, {"[1,2]", "/A"}}).size() == 1);
    // Holes without copper and pads without copper have no number and no net of the schematic.
    CHECK(found(pad("1", "/A") + "(pad \"2\" np_thru_hole circle (at 5 0) (size 1 1) (drill 1) (layers \"*.Cu\") (net \"/B\"))"
                                 "(pad \"3\" smd rect (at 7 0) (size 1 1) (layers \"F.Paste\") (net \"/B\"))",
                {{"1", "/A"}}).empty());
    CHECK(found("(pad \"1\" smd rect (at 7 0) (size 1 1) (layers \"F.Paste\"))", {{"1", "/A"}}) ==
          Found{t + "No pad found for pin 1 (/A) in schematic"});
}

TEST_CASE("a net conflict names the pad and gives the footprint's position", "[parity]") {
    Fp f;
    f.pads = "(pad \"1\" smd rect (at 3 0) (size 1 1) (layers \"F.Cu\") (net \"/B\") (uuid \"p1\"))";
    Sym s;
    s.pins = {{"1", "/A"}};
    const std::string pcb = board({f});
    const DrcResult r = check(pcb, netlist({s}));
    REQUIRE(r.violations.size() == 1);
    const Violation& v = r.violations[0];
    REQUIRE(v.items.size() == 1);
    CHECK(v.items[0].kind == ItemKind::Pad);
    CHECK(v.pos.x == 10e6);
    CHECK(v.pos.y == 5e6);
    const Board b = read_board(pcb);
    CHECK(describe(b, v) == "net_conflict (warning): Pad net (/B) doesn't match net given by schematic (/A) at (10.000, 5.000) mm:"
                            " R1 pad 1 /B (line 2)");
    std::ostringstream js;
    write_json(js, b, Rules{}, r, "b");
    CHECK_THAT(js.str(), ContainsSubstring("\"message\": \"Pad net (/B) doesn't match net given by schematic (/A)\""));
    CHECK_THAT(js.str(), ContainsSubstring("\"uuid\": \"p1\""));
}

TEST_CASE("a finding is one line, whatever a field says", "[parity]") {
    Fp f;
    f.more = "(property \"Note\" \"a\\nb\")";
    Sym s;
    s.more = "(fields (field (name \"Note\") \"c\"))";
    const std::string pcb = board({f});
    for (const auto& v : check(pcb, netlist({s})).violations) {
        CHECK(describe(read_board(pcb), v).find('\n') == std::string::npos);
        if (!v.message.empty()) CHECK_THAT(v.message, ContainsSubstring("PCB: 'a\nb'"));
    }
    Violation missing;
    missing.type = vt::kMissingFootprint;
    missing.message = "Missing footprint R9 (1k)";
    CHECK(describe(Board{}, missing) == "missing_footprint: Missing footprint R9 (1k)");
}

TEST_CASE("parity findings follow the severities of the project", "[parity]") {
    Rules rules;
    rules.severities[vt::kExtraFootprint] = "error";
    rules.severities[vt::kMissingFootprint] = "ignore";
    Sym s;
    s.reference = "R2";
    std::string seen;
    for (const auto& v : check(board({{}}), netlist({s}), rules).violations)
        if (!v.message.empty()) seen += v.type + " " + v.severity + "\n";
    CHECK(seen == "extra_footprint error\n");
}

TEST_CASE("footprints of older files", "[parity]") {
    const std::string head = "(footprint \"Lib:R\" (layer \"F.Cu\") (at 1 1) ";
    auto old = [&](const std::string& version, const std::string& items) {
        return "(kicad_pcb (version " + version + ") (layers (0 F.Cu signal) (31 B.Cu signal)) (net 0 \"\") (net 1 \"~RST~\")\n" + head + items + "))";
    };
    Sym s;
    s.pins = {{"1", "~{RST}"}};
    s.value = "${REFERENCE} ~{V}";
    s.more = "(fields (field (name \"Description\") \"d\") (field (name \"Field4\") \"hid\") (field (name \"MPN\") \"m\"))";
    const std::string texts = "(fp_text reference locked \"R1\" (at 0 0) (layer F.SilkS) (effects))"
                              "(fp_text value \"%R ~V~\" (at 0 0) (layer F.Fab) (effects))"
                              "(fp_text user hid (at 0 0) (layer F.Fab) hide (effects)) (fp_text user \"shown\" (at 0 0) (layer F.Fab) (effects))"
                              "(property \"ki_description\" \"d\") (property \"ki_keywords\" \"k\") (property \"Sheetname\" \"x\") (property \"MPN\" \"m\")"
                              "(pad 1 smd rect (at 0 0) (size 1 1) (layers F.Cu) (net 1 \"~RST~\"))";
    CHECK(parity(old("20200101", texts), netlist({s})).empty());
    CHECK(read_board(old("20200101", texts)).footprints.at(0).reference == "R1");

    std::string escaped = old("20210108", texts);
    for (auto pos = escaped.find("~RST~"); pos != std::string::npos; pos = escaped.find("~RST~"))
        escaped.replace(pos, 5, "A~~B");
    s.pins = {{"1", "A~B"}};
    CHECK(parity(escaped, netlist({s})).empty());

    // From KiCad 8 those properties are fields like any other. ki_fp_filters and Footprint never are.
    const Board b = read_board(old("20241229", "(property \"Reference\" \"R1\") (property \"Sheetname\" \"x\") (property \"ki_fp_filters\" \"f\")"
                                               "(property \"Footprint\" \"f\") (property \"MPN\" \"1\") (property \"MPN\" \"2\")"),
                               nullptr, ReadFields::Yes);
    const auto& fp = b.footprints.at(0);
    CHECK(fp.fields.size() == 6);
    CHECK(fp.find_field("ki_fp_filters") == nullptr);
    CHECK(fp.find_field("Footprint") == nullptr);
    CHECK(fp.field("Sheetname") == "x");
    CHECK(fp.field("MPN") == "2");
}

TEST_CASE("a footprint whose pads are not read is reported as not compared", "[parity]") {
    Fp f;
    f.more = "(transform (translate 5 5) (scale 2 2))";
    const DrcResult r = check(board({f}), netlist({{}}));
    CHECK(r.violations.empty());  // no "No pad found for pin 1"
    CHECK(r.parity_unchecked == 1);
    std::ostringstream out;
    write_json(out, read_board(board({f})), Rules{}, r, "b");
    CHECK(out.str().find("\"parity_unchecked\": 1") != std::string::npos);
    CHECK(check(board({{}}), netlist({{}})).parity_unchecked == 0);
}
