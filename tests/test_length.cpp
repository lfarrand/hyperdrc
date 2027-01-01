// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <filesystem>

#include "fixtures.hpp"
#include "hd/length.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/project.hpp"

using namespace hd;
using hd::test::Pcb;

namespace {

NetLength measure(const Pcb& pcb, const Rules& rules = {}) {
    const Board b = read_board(pcb.str());
    const auto result = net_length(b, compute_connectivity(b), rules, 1);
    REQUIRE(result);
    return *result;
}

const char* stack = R"((setup (stackup
  (layer "F.Mask" (thickness 0.03))
  (layer "F.Cu" (thickness 0.02))
  (layer "dielectric 1" (thickness 0.1 locked) addsublayer (thickness 0.2))
  (layer "In1.Cu" (thickness 0.030001))
  (layer "dielectric 2" (thickness 0.4))
  (layer "In2.Cu" (thickness 0.050001))
  (layer "dielectric 3" (thickness 0.5))
  (layer "B.Cu")
  (layer "F.Cu" (thickness 9)))))";

Pcb change_layer(const std::string& a, const std::string& b, const std::string& type = "") {
    Pcb p(false, 2);
    p.segment(0, 0, 5, 0, 0.1, a, "N").segment(5, 0, 10, 0, 0.1, b, "N");
    p.via(5, 0, 0.6, 0.3, "N", a, b, type);
    return p;
}

}  // namespace

TEST_CASE("net length: round each straight segment, truncate each arc", "[length]") {
    Pcb p(false);
    p.segment(0, 0, 1, 1, 0.1, "F.Cu", "N").segment(2, 0, 1, 1, 0.1, "F.Cu", "N");
    CHECK(measure(p).route == 2 * 1414214);
    p.arc(2, 0, 3, -1, 4, 0, 0.1, "F.Cu", "N");
    CHECK(measure(p).route == 2 * 1414214 + 3141592);
    p.arc(6, 0, 5, 1, 4, 0, 0.1, "F.Cu", "N");
    CHECK(measure(p).route == 2 * 1414214 + 2 * 3141592);
    Pcb shallow(false);
    shallow.arc(0, 0, 0.1, 0.0004, 0.2, 0, 0.01, "F.Cu", "N");
    CHECK(measure(shallow).route == 200000);
}

TEST_CASE("net length: the stack uses full outer foils and half inner end foils", "[length]") {
    CHECK(measure(change_layer("F.Cu", "In1.Cu", "micro").raw(stack)).height == 335000);
    CHECK(measure(change_layer("In1.Cu", "In2.Cu", "buried").raw(stack)).height == 440000);
    CHECK(measure(change_layer("In2.Cu", "B.Cu", "blind").raw(stack)).height == 560000);
    CHECK(measure(change_layer("B.Cu", "F.Cu").raw(stack)).height == 1335002);
    auto stub = change_layer("F.Cu", "F.Cu");
    stub.raw(stack);
    stub.via(8, 8, 0.6, 0.3, "N");
    CHECK(measure(stub).height == 0);
    CHECK(measure(stub).via_count == 2);
    auto p = change_layer("In1.Cu", "B.Cu");
    p.raw(stack);
    Rules rules;
    std::vector<std::string> notes;
    apply_project(parse_json(R"({"board":{"design_settings":{"rules":{"use_height_for_length_calcs":false}}}})"), rules, notes);
    CHECK(measure(p, rules).height == 0);
    CHECK(measure(p, rules).via_count == 0);
    CHECK(measure(p, rules).total() == 10000000);
}

TEST_CASE("net length: default stack, board thickness and unusable spans", "[length]") {
    auto p = change_layer("F.Cu", "B.Cu");
    p.raw("(general (thickness 1.8))");
    CHECK(measure(p).height == 1799999);
    for (const auto& s : {"(setup (stackup))", "(setup (stackup (layer F.Cu) (layer B.Cu)))"}) {
        auto malformed = change_layer("F.Cu", "B.Cu");
        malformed.raw(s);
        const Board b = read_board(malformed.str());
        CHECK_FALSE(net_length(b, compute_connectivity(b), {}, 1));
    }
    p.raw("(via (at 6 3) (size 1) (drill 0.5) (layers F.Cu B.Cu) (padstack (mode custom)) (net N))");
    const Board b = read_board(p.str());
    CHECK_FALSE(net_length(b, compute_connectivity(b), {}, 1));
}

TEST_CASE("net length: the active via span uses selected endpoints and the connected pad side", "[length]") {
    auto p = change_layer("F.Cu", "B.Cu");
    p.raw(stack);
    p.raw("(footprint X (layer F.Cu) (at 5 0) (pad 1 smd rect (size 1 1) (layers F.Cu) (net N)))");
    const Board b = read_board(p.str());
    const auto c = compute_connectivity(b);
    const auto& g = c.graph;
    std::array selection{g.via(0), g.track(1), g.track(1)};
    auto len = measure_length(b, c, {}, selection);
    REQUIRE(len);
    CHECK(len->route == 5000000);
    CHECK(len->height == 1335002);
    std::reverse(selection.begin(), selection.end());
    const auto reversed = measure_length(b, c, {}, selection);
    REQUIRE(reversed);
    CHECK(reversed->total() == len->total());
    p.raw("(footprint Y (layer B.Cu) (at 5 0) (pad 1 thru_hole circle (size 1 1) (drill 0.4) (layers *.Cu) (net N)))");
    Board ambiguous = read_board(p.str());
    const auto both = compute_connectivity(ambiguous);
    CHECK_FALSE(net_length(ambiguous, both, {}, 1));
    for (int missing : {-1, static_cast<int>(ambiguous.footprints.size())}) {
        ambiguous.pads.back().footprint = missing;
        CHECK_FALSE(measure_length(ambiguous, both, {}, selection));
    }
}

TEST_CASE("net length: a pad replaces each terminal bend with a straight path to its centre", "[length]") {
    for (bool reverse : {false, true}) {
        Pcb p(false);
        if (reverse) p.segment(0.5, 5, 0.5, 0, 0.2, "F.Cu", "N");
        p.segment(0, 0, 0.5, 0, 0.2, "F.Cu", "N");
        if (!reverse) p.segment(0.5, 0, 0.5, 5, 0.2, "F.Cu", "N");
        p.raw("(footprint X (layer F.Cu) (at 0 0) (pad 1 smd rect (size 2 2) (layers F.Cu) (die_length 0.75) (net N)))");
        const auto length = measure(p);
        CHECK(length.route == 5118034);
        CHECK(length.pad_to_die == 750000);
        CHECK(length.total() == 5868034);
    }
    Pcb inside(false);
    inside.raw("(footprint X (layer F.Cu) (at 0 0) (pad 1 smd circle (size 2 2) (layers F.Cu) (net N)))");
    inside.segment(0, 0, 0.5, 0, 0.2, "F.Cu", "N");
    CHECK(measure(inside).route == 500000);
    inside.segment(0.5, 0, 0.5, 5, 0.2, "F.Cu", "N");
    CHECK(measure(inside).route > 5100000);
    Pcb custom(false);
    custom.raw("(footprint F (layer F.Cu) (at 0 0) (pad 1 smd custom (size 1 1) (layers F.Cu) (net N)))");
    custom.segment(0, 0, 2, 0, 0.2, "F.Cu", "N");
    const Board b = read_board(custom.str());
    CHECK_FALSE(net_length(b, compute_connectivity(b), {}, 1));
}

TEST_CASE("net length: clipping an arc at either end retains the rest of the arc", "[length]") {
    for (bool reverse : {false, true}) {
        Pcb p(false);
        p.arc(reverse ? 6 : 0, 0, 3, -3, reverse ? 0 : 6, 0, 0.2, "F.Cu", "N");
        p.raw("(footprint F (layer F.Cu) (at 0 0) (pad 1 smd rect (size 2 2) (layers F.Cu) (net N)))");
        // The first point of the remaining arc sets the radius.
        CHECK(measure(p).route == (reverse ? 9420128 : 9421014));
        Pcb via(false);
        via.arc(reverse ? 6 : 0, 0, 3, -3, reverse ? 0 : 6, 0, 0.2, "F.Cu", "N");
        via.via(0, 0, 1.6, 0.4, "N");
        CHECK(measure(via).route < 9424777);
    }
}

TEST_CASE("net length: branches, disconnected pieces, and a path chosen by two pads", "[length]") {
    Pcb p(false);
    p.segment(0, 0, 5, 0, 0.1, "F.Cu", "N").segment(5, 0, 9, 0, 0.1, "F.Cu", "N")
        .segment(5, 0, 5, 3, 0.1, "F.Cu", "N").segment(20, 0, 21, 0, 0.1, "F.Cu", "N")
        .segment(30, 0, 31, 0, 0.1, "F.Cu", "Other");
    for (auto pos : {"0 0", "9 0", "20 0"})
        p.raw(std::string("(footprint X (layer F.Cu) (at ") + pos + ") (pad 1 smd rect (size 1 1) (layers F.Cu) (net N)))");
    const Board b = read_board(p.str());
    const auto c = compute_connectivity(b);
    const auto& g = c.graph;
    const auto total = net_length(b, c, {}, 1);
    REQUIRE(total);
    CHECK(total->total() == 13000000);
    auto path = length_path(g, 0, 1);
    REQUIRE(path == std::vector{g.pad(0), g.track(0), g.track(1), g.pad(1)});
    const auto selected = measure_length(b, c, {}, path);
    REQUIRE(selected);
    CHECK(selected->total() == 9000000);
    CHECK(length_path(g, 0, 0).empty());
    CHECK(length_path(g, 0, 2).empty());
    CHECK(length_path(g, 0, 3).empty());
    path.push_back(g.track(4));
    CHECK_FALSE(measure_length(b, c, {}, path));
    path.back() = static_cast<std::uint32_t>(g.nodes.size());
    CHECK_FALSE(measure_length(b, c, {}, path));
}

TEST_CASE("net length: a zone bridge joins two tracks but adds no distance", "[length]") {
    const auto file = std::filesystem::path(__FILE__).parent_path() / "length" / "length_probe.kicad_pcb";
    auto b = load_board(file);
    const auto c = compute_connectivity(b);
    auto measured = [&](const char* name) {
        const auto result = net_length(b, c, {}, b.net_id(name));
        REQUIRE(result);
        return *result;
    };
    CHECK(measured("Bridge").total() == 12000000);
    CHECK(measured("Through").height == 1580000);
    CHECK(measured("Blind").height == 532500);
    CHECK(measured("Micro").height == 532500);
    CHECK(measured("Offset").total() == 7461713);
    CHECK(measured("Branch").total() == 11000000);
    CHECK(measured("Die").total() == 5868034);
    CHECK(measured("Arc").total() == 9424777);
    CHECK(length_path(c.graph, 0, 1).empty());
}

TEST_CASE("net length: a second path can replace the first one", "[length]") {
    // The two pads touch. The island also touches both pads. The first
    // arrival leaves the queue before the island if the pad has the lower id.
    CopperGraph g;
    g.pads = 2;
    g.nodes = {{CopperKind::Pad, 0}, {CopperKind::Pad, 1}, {CopperKind::Island, 0}};
    for (auto& node : g.nodes) node.net = 1;
    g.start = {0, 2, 4, 6};
    g.links = {1, 2, 0, 2, 0, 1};
    CHECK(length_path(g, 0, 1) == std::vector<std::uint32_t>{0, 2, 1});
    std::swap(g.links[2], g.links[3]);
    CHECK(length_path(g, 0, 1) == std::vector<std::uint32_t>{0, 1});
    for (auto& node : g.nodes) node.net = -1;
    CHECK(length_path(g, 0, 1).empty());
    for (auto& node : g.nodes) node.net = 1;
    g.start = {0, 1, 2, 4};
    g.links = {2, 2, 0, 1};
    CHECK(length_path(g, 0, 1).empty());
}

TEST_CASE("net length: unsupported coordinates and layers do not give a length", "[length]") {
    Pcb p(false);
    p.arc(0, 0, 3, -3, 6, 0, 0.1, "F.Cu", "N");
    auto b = read_board(p.str());
    const auto c = compute_connectivity(b);
    b.tracks[0].mid.x = 1000000001;
    CHECK_FALSE(net_length(b, c, {}, 1));
    b.tracks[0].mid.x = 3000000;
    b.tracks[0].layer = 64;
    CHECK_FALSE(net_length(b, c, {}, 1));
    b.tracks[0].layer = -1;
    CHECK_FALSE(net_length(b, c, {}, 1));
}

TEST_CASE("length: the last matching rule selects each piece before measurement", "[length]") {
    Pcb p(false);
    p.segment(0, 0, 2, 0, 0.2, "F.Cu", "N").segment(2, 0, 5, 0, 0.2, "F.Cu", "N")
        .segment(10, 0, 14, 0, 0.2, "B.Cu", "N");
    const Board b = read_board(p.str());
    Rules rules;
    auto check = [&](const std::string& text) {
        rules.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)" + text, {{"F.Cu"}, {"B.Cu"}}));
        REQUIRE(rules.custom->errors.empty());
        auto result = run_drc(b, rules);
        CHECK(result.net_lengths_unchecked == 0);
        std::erase_if(result.violations, [](const auto& v) { return v.type != vt::kLength; });
        return result.violations;
    };
    const std::string range = "(rule range (constraint length (min 9mm) (max 9mm)))";
    CHECK(check(range).empty());
    CHECK(check(range + "(rule target (constraint length (opt 1mm)))").empty());
    CHECK(check(range + "(rule upper (constraint length (max 10mm)))").empty());
    CHECK(check("(rule lower (constraint length (min 8mm) (max 10mm)))").empty());
    auto low = check("(rule lower (severity warning) (constraint length (min 9.000001mm)))");
    REQUIRE(low.size() == 1);
    CHECK(low[0].severity == "warning");
    CHECK(low[0].actual == 9000000);
    CHECK(low[0].required == 9000001);
    CHECK(low[0].items.size() == 2);
    auto high = check("(rule upper (constraint length (max 8.999999mm)))");
    REQUIRE(high.size() == 1);
    CHECK(high[0].required == 8999999);
    CHECK(high[0].actual == 9000000);
    auto split = check(range + "(rule back (layer B.Cu) (severity ignore) (constraint length (max 1mm)))");
    REQUIRE(split.size() == 1);
    CHECK(split.front().actual == 5000000);
    rules.severities[vt::kLength] = "ignore";
    CHECK(check("(rule any (constraint length (max 0mm)))").empty());
}

TEST_CASE("length: fromTo selects a path and excludes a branch", "[length]") {
    auto path = std::filesystem::path(__FILE__).parent_path() / "kicad" / "lengths.kicad_pcb";
    const Board b = load_board(path);
    auto c = compute_connectivity(b);
    auto nodes = length_paths(b, c.graph, "u1-*", "U2");
    CHECK(std::count(nodes.begin(), nodes.end(), true) == 4);
    CHECK(nodes[c.graph.pad(0)]);
    CHECK(nodes[c.graph.pad(1)]);
    CHECK_FALSE(nodes[c.graph.track(10)]);
    for (const char* name : {"U1*", "missing", "*", "U2"}) {
        nodes = length_paths(b, c.graph, name, "U2");
        CHECK(std::count(nodes.begin(), nodes.end(), true) == 0);
    }
    Rules rules;
    rules.custom = std::make_shared<RuleFile>(parse_rule_file(
        R"rules((version 1) (rule r (condition "A.fromTo('U1-1','U2')") (constraint length (max 9mm))))rules", {}));
    const auto result = run_drc(b, rules);
    auto it = std::find_if(result.violations.begin(), result.violations.end(), [](const auto& v) { return v.type == vt::kLength; });
    REQUIRE(it != result.violations.end());
    CHECK(it->actual == 10000000);
    REQUIRE(it->items.size() == 2);
    CHECK(it->items[0].index == 8);
    CHECK(it->items[1].index == 9);
}

TEST_CASE("skew: group bounds, reference tie-breaking, and severities", "[length][skew]") {
    Pcb p(false);
    // A = 10 mm, B = 8 mm, C = 10 mm, D = 9.5 mm.
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "A")
        .segment(0, 2, 4, 2, 0.2, "F.Cu", "B").segment(4, 2, 8, 2, 0.2, "F.Cu", "B")
        .segment(0, 4, 10, 4, 0.2, "F.Cu", "C")
        .segment(0, 6, 9.5, 6, 0.2, "F.Cu", "D");
    const Board b = read_board(p.str());
    auto run = [&](const std::string& text, Rules rules = {}) {
        rules.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1)" + text, {{"F.Cu"}, {"B.Cu"}}));
        REQUIRE(rules.custom->errors.empty());
        auto result = run_drc(b, rules);
        CHECK(result.net_lengths_unchecked == 0);
        std::erase_if(result.violations, [](const auto& v) { return v.type != vt::kSkew; });
        return result.violations;
    };
    // opt only produces no findings.
    CHECK(run("(rule opt_only (constraint skew (opt 0.5mm)))").empty());
    // Exact boundary: max = 2mm (B is -2mm: ok), min = 0mm (C is 0mm: ok).
    CHECK(run("(rule exact (constraint skew (min 0mm) (max 2mm)))").empty());
    // Group min 0.5mm, max 1mm: A is reference (first alphabetically among 10mm),
    // B fails max (-2mm), C fails min (0mm), D is -0.5mm (passes both).
    auto grp = run("(rule grp (severity warning) (constraint skew (min 0.5mm) (max 1mm)))");
    REQUIRE(grp.size() == 2);
    // Both have exactly one witness item.
    CHECK(grp[0].items.size() == 1);
    CHECK(grp[1].items.size() == 1);
    CHECK(grp[0].severity == "warning");
    CHECK(grp[1].severity == "warning");
    bool saw_b = false, saw_c = false;
    for (const auto& v : grp) {
        const std::string& net = b.nets[b.tracks[v.items[0].index].net];
        if (net == "B") {
            saw_b = true;
            CHECK(v.actual == -2000000);
            CHECK(v.required == 1000000);
        } else if (net == "C") {
            saw_c = true;
            CHECK(v.actual == 0);
            CHECK(v.required == 500000);
        }
    }
    CHECK(saw_b);
    CHECK(saw_c);
    // Max precedence over min when min > max (e.g. min 3mm, max 1mm: B has |skew|=2 > 1 -> max).
    auto both_fail = run("(rule prec (condition \"A.NetName == 'A' || A.NetName == 'B'\") (constraint skew (min 3mm) (max 1mm)))");
    REQUIRE(both_fail.size() == 1);
    CHECK(both_fail[0].actual == -2000000);
    CHECK(both_fail[0].required == 1000000);
    // Negative max reports even the reference entry.
    auto neg = run("(rule neg (condition \"A.NetName == 'A'\") (constraint skew (max -0.1mm)))");
    REQUIRE(neg.size() == 1);
    CHECK(neg[0].actual == 0);
    CHECK(neg[0].required == -100000);
    // Rule with severity ignore removes matching items from earlier rule.
    auto ign = run("(rule grp (constraint skew (max 1mm))) (rule drop_b (severity ignore) (condition \"A.NetName == 'B'\") (constraint skew (max 1mm)))");
    CHECK(ign.empty());
    // Board-level severity ignore suppresses all skew findings.
    Rules ignored;
    ignored.severities[vt::kSkew] = "ignore";
    CHECK(run("(rule grp (constraint skew (max 0mm)))", ignored).empty());
}

TEST_CASE("skew: within_diff_pairs pairs by netcode and skips unpaired nets", "[length][skew]") {
    Pcb p(false);
    // Netcode order: DP- (1), DP+ (2), U_P (3), U_N (4), SOLO (5), HALF+ (6).
    p.segment(0, 0, 8, 0, 0.2, "F.Cu", "DP-")
        .segment(0, 2, 8, 2, 0.2, "F.Cu", "DP+")
        .segment(0, 4, 10, 4, 0.2, "F.Cu", "U_P")
        .segment(0, 6, 7, 6, 0.2, "F.Cu", "U_N")
        .segment(0, 8, 1, 8, 0.2, "F.Cu", "SOLO")
        .segment(0, 10, 2, 10, 0.2, "F.Cu", "HALF+");
    const Board b = read_board(p.str());
    Rules rules;
    rules.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1) (rule dp (constraint skew (min 0.5mm) (max 1mm) (within_diff_pairs)))", {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(rules.custom->errors.empty());
    auto result = run_drc(b, rules);
    std::erase_if(result.violations, [](const auto& v) { return v.type != vt::kSkew; });
    // DP- and DP+ are equal (8mm): DP- has lower netcode so DP+ fails min skew.
    // U_P (10mm) and U_N (7mm): U_N fails max skew (-3mm).
    // SOLO and HALF+ have no matched partner: no findings.
    REQUIRE(result.violations.size() == 2);
    std::map<std::string, std::pair<double, double>> got;
    for (const auto& v : result.violations) {
        REQUIRE(v.items.size() == 1);
        got[b.nets[b.tracks[v.items[0].index].net]] = {v.actual, v.required};
    }
    CHECK(got.at("DP+") == std::pair<double, double>{0.0, 500000.0});
    CHECK(got.at("U_N") == std::pair<double, double>{-3000000.0, 1000000.0});
}

TEST_CASE("skew: combined length and skew rule and incomplete measurement", "[length][skew]") {
    Pcb p(false);
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "P+")
        .segment(0, 2, 6, 2, 0.2, "F.Cu", "P-")
        .segment(0, 4, 5, 4, 0.2, "F.Cu", "Q");
    const Board b = read_board(p.str());
    Rules rules;
    rules.custom = std::make_shared<RuleFile>(parse_rule_file(R"rules((version 1)
        (rule both (condition "A.inDiffPair('P')") (constraint length (min 8mm)) (constraint skew (max 1mm) (within_diff_pairs)))
        (rule extra_skew (condition "A.NetName == 'P-' || A.NetName == 'Q'") (constraint skew (max 0.5mm))))rules", {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(rules.custom->errors.empty());
    auto result = run_drc(b, rules);
    // Rule 'both' gets P+ and P- via length (and P+ via skew): P- fails both length (<8mm) and skew (-4mm).
    // Rule 'extra_skew' gets P- and Q via skew: Q fails skew (-1mm).
    int len_n = 0, skew_n = 0;
    for (const auto& v : result.violations) {
        if (v.type == vt::kLength) ++len_n;
        if (v.type == vt::kSkew) ++skew_n;
    }
    CHECK(len_n == 1);
    CHECK(skew_n == 2);

    // Unmeasurable custom pad fails closed for skew too.
    Pcb bad(false);
    bad.segment(0, 0, 5, 0, 0.2, "F.Cu", "A")
        .segment(0, 2, 5, 2, 0.2, "F.Cu", "B")
        .raw("(footprint X (layer F.Cu) (at 0 0) (pad 1 smd custom (size 1 1) (layers F.Cu) (net A)))");
    const Board bb = read_board(bad.str());
    Rules sr;
    sr.custom = std::make_shared<RuleFile>(parse_rule_file("(version 1) (rule s (constraint skew (max 0.1mm)))", {{"F.Cu"}, {"B.Cu"}}));
    auto br = run_drc(bb, sr);
    CHECK(br.net_lengths_unchecked == 1);
    CHECK(std::none_of(br.violations.begin(), br.violations.end(), [](const auto& v) { return v.type == vt::kSkew; }));

    // Skew difference exceeding KiCad's signed 32-bit int range (> 2147.483647 mm) fails closed.
    Pcb huge(false);
    huge.segment(0, 0, 900, 0, 0.2, "F.Cu", "LONG")
        .segment(900, 0, 900, 900, 0.2, "F.Cu", "LONG")
        .segment(900, 900, 0, 900, 0.2, "F.Cu", "LONG")
        .segment(0, 2, 1, 2, 0.2, "F.Cu", "SHORT");
    const Board hb = read_board(huge.str());
    auto hr = run_drc(hb, sr);
    CHECK(hr.net_lengths_unchecked == 1);
    CHECK(std::none_of(hr.violations.begin(), hr.violations.end(), [](const auto& v) { return v.type == vt::kSkew; }));
}

TEST_CASE("length cannot infer a through pad side after its footprint disappears", "[length][bounds]") {
    Pcb p(false);
    p.via(5, 0, 0.6, 0.3, "N").segment(5, 0, 10, 0, 0.1, "B.Cu", "N");
    p.raw(R"((footprint X (layer F.Cu) (at 5 0)
        (pad 1 thru_hole circle (size 1 1) (drill 0.4) (layers "*.Cu") (net N))))");
    Board b = read_board(p.str());
    const auto c = compute_connectivity(b);
    REQUIRE(net_length(b, c, {}, 1));
    SECTION("missing parent") { b.footprints.clear(); }
    SECTION("missing track") { b.tracks.clear(); }
    SECTION("missing via") { b.vias.clear(); }
    SECTION("missing pad") { b.pads.clear(); }
    CHECK_FALSE(net_length(b, c, {}, 1));
}
