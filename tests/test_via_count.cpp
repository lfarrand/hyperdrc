// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/project.hpp"
#include "hd/report.hpp"

using namespace hd;
using hd::test::Pcb;

namespace {
Rules counts(const std::string& text) {
    Rules r;
    hd::test::ignore_dangling(r);
    r.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)" + text,
                                          {{"F.Cu"}, {"In1.Cu"}, {"In2.Cu"}, {"B.Cu"}}));
    REQUIRE(r.custom->errors.empty());
    return r;
}

std::vector<Violation> findings(const Pcb& p, const Rules& r) {
    auto out = run_drc(read_board(p.str()), r, {1}).violations;
    std::erase_if(out, [](const Violation& v) { return v.type != vt::kViaCount; });
    return out;
}
}  // namespace

TEST_CASE("via_count takes unitless limits and rejects units and invalid values", "[via_count]") {
    CHECK(std::string(constraint_name(Constraint::ViaCount)) == "via_count");
    auto r = counts("(rule n (constraint via_count (min 0) (opt 1 + 1) (max 2.6)))");
    const auto& k = r.custom->rules[0].constraints.front();
    CHECK(k.min == 0);
    CHECK(k.opt == 2);
    CHECK(k.max == 3);
    for (auto text : {"1mm", "1mil", "", "bad", "2mm / 0"}) {
        const auto f = parse_rule_file(std::string("(version 1)(rule n (constraint via_count (max ") + text + ")))", {});
        CHECK_FALSE(f.errors.empty());
    }
    auto path = counts(R"rule((rule path (condition "A.fromTo('U1-1', 'U2-1')") (constraint via_count (max 0))))rule");
    CHECK(path.custom->rules[0].checked());
    CHECK(custom_rules_complete(path));
    CHECK(findings(Pcb(false).via(1, 0, 0.6, 0.3, "D"), path).empty());
}

TEST_CASE("via_count converts the final result as KiCad 10.0.9 does on Linux x86-64", "[via_count]") {
    constexpr int low = std::numeric_limits<int>::min(), high = std::numeric_limits<int>::max();
    const auto r = counts("(rule n (constraint via_count (min 2) (opt 0 / 0) (max 2 / 0)))");
    const auto& k = r.custom->rules.front().constraints.front();
    CHECK(k.min == 2);
    CHECK(k.opt == low);
    CHECK(k.max == low);
    const auto out = findings(Pcb(false).via(1, 0, 0.6, 0.3, "A"), r);
    REQUIRE(out.size() == 1);
    CHECK(out.front().required == low);
    CHECK(out.front().actual == 1);
    for (const auto* expr : {"0 / 0 / 0", "2 / 0 / 0", "-99999999999", "2 / -0", "-9999999999999999999"}) {
        CAPTURE(expr);
        const auto rule = counts(std::string("(rule n (constraint via_count (max ") + expr + ")))");
        const auto violations = findings(Pcb(false).via(1, 0, 0.6, 0.3, "A"), rule);
        REQUIRE(violations.size() == 1);
        CHECK(violations.front().required == low);
        CHECK(violations.front().actual == 1);
    }

    const auto limits = counts("(rule n (constraint via_count (min -2 / 0) (opt 2147483648) (max -2147483649)))");
    const auto& bounds = limits.custom->rules.front().constraints.front();
    CHECK(bounds.min == low);
    CHECK(bounds.opt == high);
    CHECK(bounds.max == low);
    const auto large = counts("(rule n (constraint via_count (min 9223372036854774784) (max 9223372036854775808)))");
    CHECK(large.custom->rules.front().constraints.front().min == high);
    CHECK(large.custom->rules.front().constraints.front().max == low);
    CHECK_FALSE(evaluate_number("2 / 0"));
    CHECK(parse_rule_file("(version 1)(rule n (constraint track_angle (max 2 / 0)))", {}).errors.empty());
}

TEST_CASE("via_count uses KiCad 10.0.9 Linux limits for division by zero", "[via_count]") {
    Pcb p(false);
    p.via(1, 0, 0.6, 0.3, "D");
    for (const std::string expr : {"2 / 0", "-2 / 0", "0 / 0", "0 / 0 / 0", "2 / 0 / 0",
                                   "-99999999999", "9223372036854775808", "-9999999999999999999"}) {
        CAPTURE(expr);
        for (const std::string minimum : {"", "(min 2)"}) {
            CAPTURE(minimum);
            const auto r = counts("(rule n (constraint via_count " + minimum + " (max " + expr + ")))");
            const auto out = findings(p, r);
            REQUIRE(out.size() == 1);
            CHECK(out.front().actual == 1);
            CHECK(out.front().required == std::numeric_limits<int>::min());
        }
    }
    CHECK(findings(p, counts("(rule n (constraint via_count (min 2 / 0)))")).empty());
    const auto edges = counts("(rule n (constraint via_count (min 9223372036854774784) (opt 0 / 0) (max 9223372036854775808)))");
    const auto& bounds = edges.custom->rules.front().constraints.front();
    CHECK(bounds.min == std::numeric_limits<int>::max());
    CHECK(bounds.opt == std::numeric_limits<int>::min());
    CHECK(bounds.max == std::numeric_limits<int>::min());
    CHECK_FALSE(evaluate_number("2 / 0"));
}

TEST_CASE("via_count groups each selected net including disconnected vias", "[via_count]") {
    Pcb p(false, 2);
    p.via(0, 0, 0.6, 0.3, "A").via(4, 0, 0.6, 0.3, "A", "F.Cu", "In1.Cu", "blind")
     .via(8, 0, 0.6, 0.3, "A", "In1.Cu", "In2.Cu", "buried")
     .via(12, 0, 0.3, 0.1, "A", "In2.Cu", "B.Cu", "micro").via(16, 0, 0.6, 0.3, "B");
    auto r = counts("(rule n (constraint via_count (min 1) (opt 2) (max 4)))");
    CHECK(findings(p, r).empty());
    r = counts("(rule n (constraint via_count (max 3)))");
    const auto out = findings(p, r);
    REQUIRE(out.size() == 1);
    CHECK(out[0].required == 3);
    CHECK(out[0].actual == 4);
    CHECK(out[0].items.size() == 4);
    CHECK(out[0].severity == "error");
    r.severities[vt::kViaCount] = "warning";
    const auto warn = findings(p, r);
    REQUIRE(warn.size() == 1);
    CHECK(warn[0].severity == "warning");
    r.severities[vt::kViaCount] = "ignore";
    CHECK(findings(p, r).empty());
    CHECK(findings(p, counts("(rule n (constraint via_count (opt 2)))")).empty());
    const auto inner = findings(p, counts("(rule n (layer inner) (constraint via_count (max 1)))"));
    REQUIRE(inner.size() == 1);
    CHECK(inner[0].actual == 2);
    CHECK(inner[0].layer == 1);
}

TEST_CASE("a net with no via can fail the minimum", "[via_count]") {
    Pcb p(false, 2);
    p.segment(1, 1, 3, 1, 0.2, "F.Cu", "LINE").arc(5, 0, 6, 1, 7, 0, 0.2, "F.Cu", "ARC");
    p.raw("(footprint U (at 12 1) (pad 1 smd rect (size 1 1) (layers B.Cu) (net PAD)))");
    const auto r = counts("(rule n (constraint via_count (min 1)))");
    const auto out = findings(p, r);
    REQUIRE(out.size() == 3);
    for (const auto& v : out) {
        CHECK(v.actual == 0);
        CHECK(v.required == 1);
    }
    CHECK(findings(p, counts("(rule n (condition \"A.Type == 'Via'\") (constraint via_count (min 1)))")).empty());
    CHECK(findings(Pcb(false), r).empty());
    const auto front = findings(p, counts("(rule front (layer \"F.Cu\") (constraint via_count (min 1)))"));
    CHECK(front.size() == 3);  // The pad on B.Cu uses F.Cu for this check.
}

TEST_CASE("the chosen rule supplies both limits and severity for the selected items", "[via_count]") {
    Pcb p(false, 2);
    p.via(0, 0, 0.6, 0.3, "A").via(3, 0, 0.6, 0.3, "B").via(6, 0, 0.6, 0.3, "C");
    auto r = counts(R"rule(
      (rule none (constraint via_count (max 0)))
      (rule relax (condition "A.NetName == 'A'") (constraint via_count (min 1)))
      (rule skip (condition "A.NetName == 'B'") (severity ignore) (constraint via_count (max 0)))
      (rule warn (condition "A.NetName == 'C'") (severity warning) (constraint via_count (min 2))))rule");
    const auto out = findings(p, r);
    REQUIRE(out.size() == 1);
    CHECK(out[0].rule == 3);
    CHECK(out[0].severity == "warning");
    CHECK(out[0].items.front().index == 2);
    CHECK(out[0].actual == 1);
}

TEST_CASE("a length or skew constraint can select an item for a combined rule", "[via_count]") {
    Pcb p(false, 2);
    p.via(0, 0, 0.6, 0.3, "A").via(3, 0, 0.6, 0.3, "A");
    const std::string both = "(rule both (constraint via_count (max 1)) (constraint length (max 40mm)) (constraint skew (max 4mm)))";
    const std::string count = "(rule other (constraint via_count (max 0)))";
    const auto out = findings(p, counts(both + count));
    REQUIRE(out.size() == 2);
    CHECK(out[0].actual == 2);
    CHECK(out[1].actual == 2);
    const std::string path = R"rule((rule path (condition "A.fromTo('U1-1', 'U2-1')") (constraint length (max 5mm))))rule";
    CHECK(custom_rules_complete(counts(both + count + path)));
    CHECK(custom_rules_complete(counts(path + both + count)));
    CHECK(findings(p, counts(both + count + "(rule take (constraint length (max 8mm)) (constraint skew (max 1mm)))")).size() == 1);
}

TEST_CASE("via count in the project and the report uses whole counts", "[via_count]") {
    Pcb p(false, 2);
    p.via(1, 1, 0.6, 0.3, "A").via(4, 1, 0.6, 0.3, "A");
    auto r = counts("(rule n (constraint via_count (min 1) (max 1)))");
    const Board b = read_board(p.str());
    auto check = [&](int actual, const std::string& words) {
        const auto result = run_drc(b, r);
        REQUIRE(result.violations.size() == 1);
        CHECK(result.violations.front().actual == actual);
        std::ostringstream json;
        write_json(json, b, r, result, "test");
        CHECK(json.str().find(words) != std::string::npos);
        CHECK(json.str().find("\"actual\": " + std::to_string(actual) + ",") != std::string::npos);
        CHECK(json.str().find("\"required\": 1,") != std::string::npos);
    };
    check(2, "too many vias (2 > 1)");
    std::vector<std::string> notes;
    apply_project(parse_json(R"({"board":{"design_settings":{"rules":{"use_height_for_length_calcs":false}}}})"), r, notes);
    check(0, "too few vias (0 < 1)");
}
