// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Large reports: --max-per-type, and the report written without a copy of its text in memory.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <streambuf>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/cli.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/json.hpp"
#include "hd/report.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Matchers::ContainsSubstring;

namespace {

struct Run {
    int rc;
    std::string out, err;
};
Run run(std::vector<std::string> args) {
    std::ostringstream o, e;
    int rc = run_cli(args, o, e);
    return {rc, o.str(), e.str()};
}

// 14 parallel tracks, each on its own net and 0.1 mm from the next, and small vias: findings of
// several types, and one creepage finding for each of the 91 pairs of nets (more than the
// checker holds before it trims to a small limit).
std::string crowded_board() {
    Pcb p(false);
    p.edge_rect(-5, -5, 45, 15);
    for (int i = 0; i < 14; ++i) {
        const std::string net = "N" + std::to_string(i);
        p.segment(0, i * 0.3, 10, i * 0.3, 0.2, "F.Cu", net, "trk-" + std::to_string(i));
        p.via(20 + i, 5, 0.4, 0.3, net);
    }
    return p.str();
}
const char* const kCreepRule = "(version 1)\n(rule creep (constraint creepage (min 8mm)))\n";

struct Crowded {
    Board board = read_board(crowded_board());
    Rules rules;
    Crowded() {
        rules.min_via_diameter = 500000;
        rules.min_annular = 100000;
        std::vector<std::vector<std::string>> layers;
        for (const auto& l : board.copper_layers) layers.push_back({l});
        rules.custom = std::make_shared<RuleFile>(parse_rule_file(kCreepRule, layers));
    }
    DrcResult check(std::optional<std::size_t> limit, int threads, bool kicad) const {
        DrcOptions o;
        o.threads = threads;
        o.creepage_kicad = kicad;
        o.max_per_type = limit;
        return run_drc(board, rules, o);
    }
};

// Each finding of the report as text, by type, in report order.
std::map<std::string, std::vector<std::string>> findings(const Crowded& c, const DrcResult& r) {
    std::ostringstream js;
    write_json(js, c.board, c.rules, r, "x");
    std::map<std::string, std::vector<std::string>> out;
    std::istringstream lines(js.str());
    const std::string start = "    {\"type\": \"";
    for (std::string line; std::getline(lines, line);) {
        if (line.rfind(start, 0) != 0) continue;
        if (line.back() == ',') line.pop_back();
        out[line.substr(start.size(), line.find('"', start.size()) - start.size())].push_back(line);
    }
    return out;
}

// A stream that keeps the text and the size of the largest piece it was given.
class Pieces : public std::streambuf {
public:
    std::string text;
    std::size_t largest = 0;

private:
    int_type overflow(int_type c) override {
        if (!traits_type::eq_int_type(c, traits_type::eof())) text += traits_type::to_char_type(c);
        return traits_type::not_eof(c);
    }
    std::streamsize xsputn(const char* s, std::streamsize n) override {
        text.append(s, static_cast<std::size_t>(n));
        largest = std::max(largest, static_cast<std::size_t>(n));
        return n;
    }
};

}  // namespace

TEST_CASE("a limit per type keeps the first findings of a full run and counts the others", "[limits]") {
    const Crowded c;
    for (const bool kicad : {false, true}) {
        INFO("kicad model " << kicad);
        const DrcResult full = c.check(std::nullopt, 1, kicad);
        CHECK_FALSE(full.max_per_type);
        CHECK(full.removed.empty());
        CHECK(count_all(full) == full.violations.size());
        const auto all = findings(c, full);
        REQUIRE(all.size() >= 4);
        REQUIRE(all.at(vt::kClearance).size() == 13);
        REQUIRE(all.at(vt::kCreepage).size() >= (kicad ? 13u : 91u));
        for (const std::size_t limit : {0u, 1u, 3u, 13u, 14u, 90u, 1000u})
            for (const int threads : {1, 3}) {
                INFO("limit " << limit << ", threads " << threads);
                const DrcResult r = c.check(limit, threads, kicad);
                CHECK(r.max_per_type == limit);
                const auto some = findings(c, r);
                for (const auto& [type, want] : all) {
                    INFO(type);
                    const std::size_t n = std::min(limit, want.size());
                    const auto it = some.find(type);
                    const std::vector<std::string> got = it == some.end() ? std::vector<std::string>{} : it->second;
                    CHECK(got == std::vector<std::string>(want.begin(), want.begin() + static_cast<std::ptrdiff_t>(n)));
                    const auto cut = r.removed.find(type);
                    CHECK((cut == r.removed.end() ? 0 : cut->second) == want.size() - n);
                }
                CHECK(some.size() == (limit ? all.size() : 0));
                CHECK(count_by_type(r) == count_by_type(full));
                CHECK(count_all(r) == full.violations.size());
                CHECK(r.creepage_searches == full.creepage_searches);
            }
    }
}

TEST_CASE("a limit counts nothing of a type the board ignores", "[limits]") {
    Crowded c;
    c.rules.severities[vt::kCreepage] = "ignore";
    const DrcResult r = c.check(1, 2, false);
    CHECK(count_by_type(r).count(vt::kCreepage) == 0);
    CHECK(r.removed.count(vt::kCreepage) == 0);
    CHECK(r.removed.at(vt::kClearance) == 12);
}

TEST_CASE("the report is written in small pieces, with and without its timing", "[limits][report]") {
    const Crowded c;
    const DrcResult r = c.check(std::nullopt, 1, false);
    Pieces plain, timed;
    std::ostream p(&plain), t(&timed);
    write_json(p, c.board, c.rules, r, "x");
    ReportTiming timing;
    write_json(t, c.board, c.rules, r, "x", &timing);
    CHECK(p.good());
    CHECK(t.good());
    CHECK(timing.stages[Stage::Write] > 0);
    // No piece comes near the size of the report: its text was never held as a whole.
    REQUIRE(plain.text.size() > 40000);
    CHECK(plain.largest < 2000);
    CHECK(timed.largest < 2000);
    // The timing is one line more, and nothing else.
    const std::string line = "  \"timing\": " + timing_json(timing) + ",\n";
    const std::size_t at = timed.text.find(line);
    REQUIRE(at != std::string::npos);
    CHECK(timed.text.erase(at, line.size()) == plain.text);
    CHECK(parse_json(plain.text).get("violations")->array.size() == r.violations.size());
}

TEST_CASE("hyperdrc --max-per-type", "[limits][cli]") {
    auto in = hd::test::write_tmp("limits.kicad_pcb", crowded_board());
    auto pro = hd::test::write_tmp("limits.kicad_pro",
        R"({"board":{"design_settings":{"rules":{"min_track_width":0,"min_via_diameter":0,"min_via_annular_width":0,"min_through_hole_diameter":0},"rule_severities":{"track_dangling":"ignore","via_dangling":"ignore","unconnected_items":"ignore","isolated_copper":"ignore","starved_thermal":"ignore"}}}})");
    hd::test::write_tmp("limits.kicad_dru", kCreepRule);
    const std::vector<std::string> base{"--input", in.string(), "--project", pro.string()};
    auto with = [&](std::vector<std::string> more) {
        more.insert(more.begin(), base.begin(), base.end());
        return run(more);
    };
    const Run full = with({"--report", "-"});
    CHECK(full.rc == kExitViolations);
    CHECK_THAT(full.out, !ContainsSubstring("\"removed\""));
    CHECK_THAT(full.out, !ContainsSubstring("\"max_per_type\""));
    const Json all = parse_json(full.out);
    CHECK(all.get("counts")->get("creepage")->number == 91);

    const Run lim = with({"--report", "-", "--max-per-type", "2"});
    CHECK(lim.rc == kExitViolations);
    const Json some = parse_json(lim.out);
    CHECK(some.get("max_per_type")->number == 2);
    CHECK(some.get("counts")->get("creepage")->number == 91);  // all that were found
    CHECK(some.get("counts")->get("clearance")->number == 13);
    CHECK(some.get("removed")->get("creepage")->number == 89);
    CHECK(some.get("removed")->get("clearance")->number == 11);
    CHECK(some.get("violations")->array.size() == 2 * some.get("counts")->object.size());

    // A limit that removes nothing says so, and the findings are those of a run without it.
    const Run high = with({"--report", "-", "--max-per-type", "91"});
    CHECK_THAT(high.out, ContainsSubstring("\"max_per_type\": 91,\n  \"removed\": {},\n"));
    CHECK(high.out.substr(high.out.find("\"violations\"")) == full.out.substr(full.out.find("\"violations\"")));

    // On stdout: the total, the findings kept, and the number removed.
    const Run text = with({"--max-per-type", "2", "--max-print", "1", "--no-custom-rules"});
    CHECK(text.rc == kExitViolations);
    CHECK_THAT(text.out, ContainsSubstring("clearance: 13"));
    CHECK_THAT(text.out, ContainsSubstring("  ... and "));
    CHECK_THAT(text.out, ContainsSubstring("removed by --max-per-type 2: clearance: 11"));
    CHECK_THAT(with({"--max-per-type", "91"}).out, !ContainsSubstring("removed by"));

    // 0 lists nothing, and the board is still not clean.
    const Run none = with({"--max-per-type", "0", "--report", "-"});
    CHECK(none.rc == kExitViolations);
    CHECK_THAT(none.out, ContainsSubstring("\"violations\": []"));
    CHECK(parse_json(none.out).get("removed")->get("creepage")->number == 91);
    const Run quiet = with({"--max-per-type", "0", "-q"});
    CHECK(quiet.rc == kExitViolations);
    CHECK(quiet.out.empty());
    // A clean board stays clean.
    const Run clean = with({"--max-per-type", "0", "--no-custom-rules", "--clearance-um", "10"});
    CHECK(clean.rc == kExitClean);
    CHECK_THAT(clean.out, ContainsSubstring("0 violations\n"));

    for (const char* bad : {"-1", "1.5", "x", "2e9"}) {
        const Run r = with({"--max-per-type", bad});
        CHECK(r.rc == kExitUsage);
        CHECK_THAT(r.err, ContainsSubstring("--max-per-type needs a whole number"));
    }
    CHECK(with({"--max-per-type"}).rc == kExitUsage);
    CHECK_THAT(run({"--help"}).out, ContainsSubstring("--max-per-type N"));
}
