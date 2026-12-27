// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// The reader of KiCad's S-expression netlist.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <string>

#include "fixtures.hpp"
#include "hd/netlist.hpp"
#include "hd/sexpr.hpp"

using namespace hd;
using Catch::Matchers::ContainsSubstring;

TEST_CASE("a netlist as kicad-cli writes it", "[netlist]") {
    const Netlist n = read_netlist(R"((export (version "E")
  (design (source "/x/board.kicad_sch") (tool "Eeschema 10.0.9"))
  (components
    (comp (ref "R1") (value "10k") (footprint "Resistor_SMD:R_0805") (datasheet "~")
      (fields (field (name "Footprint") "Resistor_SMD:R_0805") (field (name "Datasheet")) (field (name "MPN") "A \"1\""))
      (libsource (lib "Device") (part "R") (description "Resistor"))
      (property (name "Sheetname") (value "Root")) (property (name "dnp")) (property (name "ki_keywords") (value "R res"))
      (sheetpath (names "/") (tstamps "/")) (tstamps "11")
      (units (unit (name "A") (pins (pin (num "1")) (pin (num "2"))))))
    (comp (ref "U1") (value "X") (property (name "exclude_from_bom")) (libsource (lib "L") (part "Old"))))
  (libparts
    (libpart (lib "Device") (part "R") (footprints (fp "R_*") (fp) (fp "Res*")) (pins (pin (num "1") (name "") (type "passive"))))
    (libpart (lib "L") (part "New") (aliases (alias "Old")) (footprints (fp "SO*")))
    (libpart (lib "Other") (part "R") (footprints (fp "no"))))
  (libraries (library (logical "Device") (uri "/x")))
  (nets
    (net (code "1") (name "/A") (class "Default") (node (ref "R1") (pin "1") (pintype "passive")) (node (ref "#PWR1") (pin "1")))
    (net (code "2") (name "") (node (ref "R1") (pin "2")) (node (ref "U1") (pin "[1,2]")))
    (net (code "0") (name "no") (node (ref "U1") (pin "9"))))))");
    REQUIRE(n.components.size() == 2);
    const NetlistComponent& r = n.components[0];
    CHECK(r.reference == "R1");
    CHECK(r.value == "10k");
    CHECK(r.footprint.format() == "Resistor_SMD:R_0805");
    CHECK(r.library == "Device");
    CHECK(r.part == "R");
    CHECK(r.dnp);
    CHECK_FALSE(r.exclude_from_bom);
    REQUIRE(r.fields.size() == 3);
    CHECK(r.fields[1] == std::pair<std::string, std::string>("Datasheet", ""));
    CHECK(r.fields[2] == std::pair<std::string, std::string>("MPN", "A \"1\""));
    CHECK(r.filters == std::vector<std::string>{"R_*", "Res*"});
    REQUIRE(r.pins.size() == 2);
    CHECK(r.pins[0].net == "/A");
    CHECK(r.pins[1].number == "2");
    CHECK(r.pins[1].net == "N-000002");  // KiCad's name for a net without one
    const NetlistComponent& u = n.components[1];
    CHECK(u.footprint.format().empty());
    CHECK(u.exclude_from_bom);
    CHECK_FALSE(u.dnp);
    CHECK(u.filters == std::vector<std::string>{"SO*"});  // through the alias
    REQUIRE(u.pins.size() == 1);                          // not the one of net 0
    CHECK(u.pins[0].number == "[1,2]");
}

TEST_CASE("a field that is there twice keeps its place and its last text", "[netlist]") {
    const Netlist n = read_netlist(
        "(export (components (comp (ref A) (fields (field (name X) \"1\") (field (name Y) \"2\") (field (name X) \"3\") (field (name \"\") \"4\"))"
        " (fields (field (name Y) \"5\") (field (name Z) bare))) (comp (ref A) (value 2))) (nets (net (code 1) (name N) (node (ref A) (pin 1)))))");
    REQUIRE(n.components.size() == 2);
    const std::vector<std::pair<std::string, std::string>> want{{"X", "3"}, {"Y", "5"}, {"Z", ""}};  // only a quoted text counts
    CHECK(n.components[0].fields == want);
    CHECK(n.components[0].pins.size() == 1);  // a pin goes to the first symbol with its reference
    CHECK(n.components[1].pins.empty());
}

TEST_CASE("what is not a complete netlist is rejected", "[netlist]") {
    auto rejects = [](const std::string& text, const std::string& why) {
        INFO(text);
        std::string message;
        try {
            read_netlist(text);
        } catch (const ParseError& e) {
            message = e.what();
        }
        CHECK_THAT(message, ContainsSubstring(why));
    };
    rejects("(kicad_pcb (version 1))", "not a KiCad netlist");
    rejects("(export (version E) (nets))", "no (components)");
    rejects("(export (version E) (components))", "no (nets)");  // an incomplete export is not a schematic without nets
    rejects("(export (components (comp (value 1))) (nets))", "missing (ref)");
    rejects("(export (components (comp (ref))) (nets))", "line 1");
    rejects("(export (components (comp (ref A) (footprint \"a\\\\b:c\"))) (nets))", "invalid footprint id");
    rejects("(export (components (comp (ref A) (property (value 1)))) (nets))", "missing (name)");
    rejects("(export (components) (nets (net (name N))))", "missing (code)");
    rejects("(export (components) (nets (net (code 1) (node (pin 1)))))", "missing (ref)");
    rejects("(export (components) (nets (net (code 1) (node (ref A)))))", "missing (pin)");
    CHECK_THROWS_AS(read_netlist("(export (components) (nets"), ParseError);
    CHECK_THROWS_AS(read_netlist("<?xml version=\"1.0\"?><export/>"), ParseError);
    CHECK_THROWS_AS(read_netlist(""), ParseError);
    CHECK(read_netlist("(export (components) (nets))").components.empty());
}

TEST_CASE("a netlist file that can't be read is an error", "[netlist]") {
    const auto path = hd::test::write_tmp("ok.net", "(export (components (comp (ref R1))) (nets))");
    CHECK(load_netlist(path).components.size() == 1);
    CHECK_THROWS_AS(load_netlist(hd::test::tmp_dir() / "no-such.net"), std::runtime_error);
    CHECK_THROWS_AS(load_netlist(hd::test::tmp_dir()), std::runtime_error);
}
