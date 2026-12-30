// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// --baseline: a finding with the same type and items as one in an earlier report is known, and
// only the new findings count for the exit code.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <filesystem>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/cli.hpp"
#include "hd/drc.hpp"
#include "hd/json.hpp"
#include "hd/report.hpp"

using namespace hd;
using hd::test::Pcb;
using hd::test::read_file;
using hd::test::write_tmp;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;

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

const std::string kUnfilled = "(zone (net 1) (layer \"F.Cu\") (fill (thermal_gap 0.5)) (polygon (pts (xy 50 50) (xy 51 50) (xy 51 51))))";

// `pairs` pairs of tracks 0.15 mm apart, 5 mm from pair to pair: one clearance finding each. The
// tracks have the UUIDs "a0" and "b0", "a1" and "b1", ...
Pcb pairs(int n, int first = 0) {
    Pcb p;
    for (int i = first; i < first + n; ++i) {
        const std::string k = std::to_string(i);
        p.segment(0, 5 * i, 10, 5 * i, 0.25, "F.Cu", "GND", "a" + k).segment(0, 5 * i + 0.4, 10, 5 * i + 0.4, 0.25, "F.Cu", "+5V", "b" + k);
    }
    return p;
}

// The pair fixtures isolate clearance. Some cases supply their own severity or exclusion settings.
fs::path baseline_board(const std::string& name, const std::string& board) {
    const fs::path in = write_tmp(name + ".kicad_pcb", board);
    if (!fs::exists(hd::test::project_path(in))) write_tmp(name + ".kicad_pro", hd::test::kIgnoreDanglingProject);
    return in;
}

// A run of `board` with --report, and the report's file.
fs::path report_of(const std::string& name, const std::string& board, std::vector<std::string> args = {}, int rc = kExitViolations) {
    const fs::path in = baseline_board(name, board), rep = hd::test::tmp_dir() / (name + ".json");
    args.insert(args.begin(), {"--input", in.string(), "--report", rep.string()});
    CHECK(run(args).rc == rc);
    return rep;
}

// A run of `board` against `baseline`, with the report's "baseline" object and "known" fields.
struct Compared {
    Run run;
    std::string text;
    int fresh = -1, known = -1;
    std::vector<bool> marks;
};
Compared compared(const std::string& name, const std::string& board, const fs::path& baseline, std::vector<std::string> args = {}) {
    const fs::path in = baseline_board(name, board), rep = hd::test::tmp_dir() / (name + ".json");
    args.insert(args.begin(), {"--input", in.string(), "--report", rep.string(), "--baseline", baseline.string()});
    Compared c;
    c.run = run(args);
    INFO(c.run.err);
    c.text = read_file(rep);
    const Json j = parse_json(c.text);
    const Json* b = j.get("baseline");
    REQUIRE(b);
    CHECK(b->get("file")->string == baseline.string());
    c.fresh = static_cast<int>(b->get("new")->number);
    c.known = static_cast<int>(b->get("known")->number);
    for (const Json& v : j.get("violations")->array) {
        REQUIRE(v.get("known"));
        REQUIRE(v.get("known")->type == Json::Type::Bool);
        c.marks.push_back(v.get("known")->boolean);
    }
    return c;
}

std::string without_run_fields(const std::string& text) {
    return std::regex_replace(text, std::regex("\n  \"(seconds|threads|timing)\": [^\n]*"), "");
}

// A finding for mark_known, on tracks of `b`.
Violation finding(const char* type, std::vector<int> tracks, double x = 0, int layer = 0) {
    Violation v;
    v.type = type;
    v.pos = {x, 0};
    v.layer = layer;
    for (int t : tracks) v.items.push_back({ItemKind::Track, t});
    return v;
}
std::vector<bool> marks(const DrcResult& r) {
    std::vector<bool> out;
    for (const auto& v : r.violations) out.push_back(v.known);
    return out;
}
std::string report_text(const Board& b, const DrcResult& r) {
    std::ostringstream s;
    write_json(s, b, Rules{}, r, "b.kicad_pcb");
    return s.str();
}

}  // namespace

TEST_CASE("baseline: no new finding", "[baseline][cli]") {
    const fs::path base = report_of("bl_same_base", pairs(2).str());
    const Compared c = compared("bl_same", pairs(2).str(), base);
    CHECK(c.run.rc == kExitClean);
    CHECK(c.run.out == "0 new violations, 2 known in the baseline\n");
    CHECK(c.fresh == 0);
    CHECK(c.known == 2);
    CHECK(c.marks == std::vector<bool>{true, true});
    // The report still has every finding and count.
    CHECK_THAT(c.text, ContainsSubstring("\"counts\": {\"clearance\": 2}"));
}

TEST_CASE("baseline: a change of severity keeps the finding known", "[baseline][cli]") {
    const std::string board = pairs(1).str();
    for (const std::string before : {"warning", "error"}) {
        const std::string after = before == "warning" ? "error" : "warning";
        CAPTURE(before, after);
        auto project = [](const std::string& severity) {
            const std::string name = "bl_edit_" + severity;
            write_tmp(name + ".kicad_pro", R"({"board":{"design_settings":{"rule_severities":{"track_dangling":"ignore","clearance":")" +
                                              severity + R"("}}}})");
            return name;
        };
        const auto base = report_of(project(before), board);
        CHECK(read_baseline(read_file(base), base.string()).findings.at(0).severity == before);
        const auto current = compared(project(after), board, base);
        CHECK(current.run.rc == kExitClean);
        CHECK(current.fresh == 0);
        CHECK(current.known == 1);
        CHECK(read_baseline(current.text, "after.json").findings.at(0).severity == after);
    }
    CHECK_THAT(run({"--help"}).out, ContainsSubstring("tools/edit_diff.py --help"));
}

TEST_CASE("baseline: one new finding", "[baseline][cli]") {
    const fs::path base = report_of("bl_new_base", pairs(2).str());
    const Compared c = compared("bl_new", pairs(3).str(), base);
    CHECK(c.run.rc == kExitViolations);
    CHECK(c.fresh == 1);
    CHECK(c.known == 2);
    CHECK(c.marks == std::vector<bool>{true, true, false});
    // Only the new finding is listed.
    CHECK_THAT(c.run.out, ContainsSubstring("1 new violation (clearance: 1), 2 known in the baseline\n  clearance: 0.150 mm < 0.200 mm on F.Cu at ("));
    CHECK_THAT(c.run.out, ContainsSubstring(", 10."));
    CHECK(std::count(c.run.out.begin(), c.run.out.end(), '\n') == 2);
}

TEST_CASE("baseline: a corrected finding", "[baseline][cli]") {
    const fs::path base = report_of("bl_fixed_base", pairs(3).str());
    const Compared c = compared("bl_fixed", pairs(1, 1).str(), base);
    CHECK(c.run.rc == kExitClean);
    CHECK(c.fresh == 0);
    CHECK(c.known == 1);
    const Compared all = compared("bl_fixed_all", pairs(0).str(), base);
    CHECK(all.run.rc == kExitClean);
    CHECK(all.run.out == "0 new violations, 0 known in the baseline\n");
    CHECK(all.fresh == 0);
    CHECK(all.known == 0);
}

TEST_CASE("baseline: an empty baseline makes every finding new", "[baseline][cli]") {
    const fs::path base = report_of("bl_empty_base", pairs(0).str(), {}, kExitClean);
    const Compared c = compared("bl_empty", pairs(2).str(), base);
    CHECK(c.run.rc == kExitViolations);
    CHECK(c.fresh == 2);
    CHECK(c.known == 0);
}

TEST_CASE("baseline: only the type and the items decide", "[baseline][cli]") {
    const fs::path base = report_of("bl_id_base", pairs(1).str());
    // The two tracks moved, came nearer, swapped places in the file, and have capital letters in
    // their UUIDs. The severity changed too.
    Pcb moved;
    moved.segment(3, 7.3, 13, 7.3, 0.25, "B.Cu", "+5V", "B0").segment(3, 7, 13, 7, 0.25, "B.Cu", "GND", "A0");
    write_tmp("bl_moved.kicad_pro", R"({"board": {"design_settings": {"rule_severities": {"clearance": "warning", "track_dangling": "ignore"}}}})");
    const Compared same = compared("bl_moved", moved.str(), base, {"--clearance-um", "200"});
    CHECK(same.run.rc == kExitClean);
    CHECK(same.known == 1);
    CHECK_THAT(same.text, ContainsSubstring("\"severity\": \"warning\", \"known\": true"));

    // A different item: new.
    Pcb other;
    other.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND", "a0").segment(0, 0.4, 10, 0.4, 0.25, "F.Cu", "+5V", "b9");
    const Compared item = compared("bl_other_item", other.str(), base);
    CHECK(item.run.rc == kExitViolations);
    CHECK(item.fresh == 1);

    // A different type for the same items: new.
    Pcb crossing;
    crossing.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND", "a0").segment(5, -5, 5, 5, 0.25, "F.Cu", "+5V", "b0");
    const Compared type = compared("bl_other_type", crossing.str(), base, {"--keep-nets"});
    CHECK(type.run.rc == kExitViolations);
    CHECK(type.known == 0);
    CHECK_THAT(type.run.out, ContainsSubstring("tracks_crossing: 1"));
}

TEST_CASE("baseline: a check that is not complete stays not complete", "[baseline][cli]") {
    const std::string board = pairs(1).raw(kUnfilled).str();
    const fs::path base = report_of("bl_open_base", board);
    const Compared known = compared("bl_open", board, base);
    CHECK(known.run.rc == kExitIncomplete);
    CHECK_THAT(known.run.out, ContainsSubstring("not checked yet: 1 zones (not filled)"));
    CHECK_THAT(known.text, ContainsSubstring("\"complete\": false"));
    const Compared fresh = compared("bl_open_new", pairs(2).raw(kUnfilled).str(), base);
    CHECK(fresh.run.rc == kExitViolations);
    CHECK_THAT(fresh.text, ContainsSubstring("\"complete\": false"));
}

TEST_CASE("baseline: an item without a UUID makes a finding new", "[baseline][cli]") {
    Pcb p;  // the first pair has one UUID, the second has none
    p.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND", "a0").segment(0, 0.4, 10, 0.4, 0.25, "F.Cu", "+5V");
    p.segment(0, 5, 10, 5, 0.25, "F.Cu", "GND").segment(0, 5.4, 10, 5.4, 0.25, "F.Cu", "+5V");
    const fs::path base = report_of("bl_noid_base", p.str());
    const Compared c = compared("bl_noid", p.str(), base, {"-v"});
    CHECK(c.run.rc == kExitViolations);
    CHECK(c.fresh == 2);
    const std::string note = "2 finding(s) have an item with no UUID in the board file: they can't be compared with the baseline and count as new";
    CHECK_THAT(c.run.err, ContainsSubstring("note: " + note));
    CHECK_THAT(c.text, ContainsSubstring(note));
    CHECK_THAT(compared("bl_noid_none", pairs(1).str(), base).text, !ContainsSubstring("no UUID"));
}

TEST_CASE("baseline: --max-print counts the new findings", "[baseline][cli]") {
    const fs::path base = report_of("bl_print_base", pairs(3).str());
    const std::string board = pairs(6).str();
    const Compared two = compared("bl_print", board, base, {"--max-print", "2"});
    CHECK_THAT(two.run.out, ContainsSubstring("3 new violations (clearance: 3), 3 known in the baseline\n"));
    CHECK_THAT(two.run.out, ContainsSubstring(", 15."));  // the first new one, not the first one
    CHECK_THAT(two.run.out, ContainsSubstring("  ... and 1 more\n"));
    CHECK_THAT(compared("bl_print", board, base, {"--max-print", "3"}).run.out, !ContainsSubstring("more"));
    CHECK(compared("bl_print", board, base, {"-q"}).run.out.empty());
}

TEST_CASE("baseline: the report is the same for any thread count", "[baseline][cli]") {
    const fs::path base = report_of("bl_threads_base", pairs(20).str());
    const std::string board = pairs(30, 5).str();
    const Compared one = compared("bl_threads", board, base, {"--threads", "1"});
    CHECK(one.known == 15);
    CHECK(one.fresh == 15);
    for (const char* n : {"2", "7"}) {
        const Compared many = compared("bl_threads", board, base, {"--threads", n, "--timing"});
        CHECK(without_run_fields(many.text) == without_run_fields(one.text));
        CHECK(many.run.out == one.run.out);
        CHECK_THAT(many.text, ContainsSubstring("\n  \"timing\": "));
    }
}

TEST_CASE("baseline: without the option nothing changes, and a compared report is a baseline too", "[baseline][cli]") {
    const fs::path base = report_of("bl_chain_base", pairs(1).str());
    const std::string plain = read_file(base);
    CHECK_THAT(plain, !ContainsSubstring("baseline"));
    CHECK_THAT(plain, !ContainsSubstring("known"));

    // The report of a compared run has all the findings: as a baseline it makes them all known.
    const Compared second = compared("bl_chain", pairs(2).str(), base);
    CHECK(second.fresh == 1);
    const Compared third = compared("bl_chain3", pairs(2).str(), hd::test::tmp_dir() / "bl_chain.json");
    CHECK(third.run.rc == kExitClean);
    CHECK(third.known == 2);
    // Less the marks, it is the report of a run with no baseline.
    std::string text = std::regex_replace(second.text, std::regex("\n  \"baseline\": [^\n]*|, \"known\": (true|false)"), "");
    report_of("bl_chain", pairs(2).str());
    CHECK(without_run_fields(text) == without_run_fields(read_file(hd::test::tmp_dir() / "bl_chain.json")));
}

TEST_CASE("baseline: an excluded finding is not new, and is new when its exclusion is gone", "[baseline][cli][exclusions]") {
    const std::string ids = "00000000-0000-0000-0000-0000000000a0|00000000-0000-0000-0000-0000000000b0";
    auto project = [&](const std::string& name, bool exclude) {
        write_tmp(name + ".kicad_pro", std::string(R"({"board": {"design_settings": {"rule_severities": {"track_dangling": "ignore", "unconnected_items": "ignore"}, "drc_exclusions": [)") + (exclude ? "\"clearance|0|0|" + ids + "\"" : "") + "]}}}");
    };
    // The two baselines: with the finding as a violation, and with the finding excluded.
    project("bl_ex_none", false);
    project("bl_ex_all", true);
    const std::string board = pairs(1).str();
    const fs::path violation = report_of("bl_ex_none", board, {"--clearance-um", "200"}), excluded = report_of("bl_ex_all", board, {"--clearance-um", "200"}, kExitClean);

    // Excluded now: it does not count, with any baseline. It is not one of the known violations.
    project("bl_ex", true);
    for (const fs::path& base : {violation, excluded}) {
        const Compared c = compared("bl_ex", board, base, {"--clearance-um", "200"});
        CHECK(c.run.rc == kExitClean);
        CHECK(c.run.out == "0 new violations, 0 known in the baseline, 1 excluded\n");
        CHECK((c.fresh == 0 && c.known == 0));
        CHECK(c.marks == std::vector<bool>{true});
        // With --severity-exclusions it counts, and the baseline has it.
        CHECK(compared("bl_ex", board, base, {"--clearance-um", "200", "--severity-exclusions"}).run.rc == kExitClean);
    }
    // An excluded finding that the baseline does not have is a violation only if it is asked for.
    const fs::path empty = report_of("bl_ex_empty", pairs(0).str(), {}, kExitClean);
    CHECK(compared("bl_ex", board, empty, {"--clearance-um", "200"}).run.rc == kExitClean);
    CHECK(compared("bl_ex", board, empty, {"--clearance-um", "200", "--severity-exclusions", "--exit-code-violations"}).run.rc == kExitKicadViolations);

    // Not excluded now: the baseline did not count it, so it is new.
    project("bl_ex", false);
    CHECK(compared("bl_ex", board, violation, {"--clearance-um", "200"}).run.rc == kExitClean);
    const Compared gone = compared("bl_ex", board, excluded, {"--clearance-um", "200"});
    CHECK(gone.run.rc == kExitViolations);
    CHECK(gone.fresh == 1);
    for (const char* n : {"bl_ex", "bl_ex_none", "bl_ex_all"}) fs::remove(hd::test::tmp_dir() / (std::string(n) + ".kicad_pro"));
}

TEST_CASE("baseline: with --severity options", "[baseline][cli][severity]") {
    // Two pairs of tracks with the same UUIDs, as in a file that was merged by hand: a warning for the
    // thin pair and an error for the thick one. The two findings have the same type and items.
    Pcb p;
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND", "a0").segment(0, 0.35, 10, 0.35, 0.2, "F.Cu", "+5V", "b0");
    p.segment(0, 5, 10, 5, 0.3, "F.Cu", "GND", "a0").segment(0, 5.45, 10, 5.45, 0.3, "F.Cu", "+5V", "b0");
    auto rules = [](const std::string& name) {
        write_tmp(name + ".kicad_dru", "(version 1)\n(rule w (severity warning) (condition \"A.Width == 0.2mm\") (constraint clearance (min 0.2mm)))\n"
                                       "(rule e (condition \"A.Width == 0.3mm\") (constraint clearance (min 0.2mm)))\n");
    };
    for (const char* n : {"bl_sev", "bl_sev_all", "bl_sev_w", "bl_sev_e"}) rules(n);
    const std::string board = p.str();
    const fs::path all = report_of("bl_sev_all", board), warning = report_of("bl_sev_w", board, {"--severity-warning"}),
                   error = report_of("bl_sev_e", board, {"--severity-error"});
    struct Case {
        fs::path base;
        std::vector<std::string> options;
        int rc, fresh, known;
    };
    const std::vector<Case> cases = {
        {all, {}, kExitClean, 0, 2},
        {all, {"--severity-error"}, kExitClean, 0, 1},
        {warning, {}, kExitViolations, 1, 1},
        {warning, {"--severity-warning"}, kExitClean, 0, 1},
        // The warning, which is left out, is the known one: it must not hide the error.
        {warning, {"--severity-error"}, kExitViolations, 1, 0},
        {warning, {"--severity-error", "--exit-code-violations"}, kExitKicadViolations, 1, 0},
        {error, {"--severity-warning"}, kExitViolations, 1, 0},
        {error, {"--severity-error"}, kExitClean, 0, 1},
        {error, {"--severity-exclusions"}, kExitClean, 0, 0},
    };
    for (const Case& k : cases) {
        CAPTURE(k.base.string(), k.options);
        const Compared c = compared("bl_sev", board, k.base, k.options);
        CHECK(c.run.rc == k.rc);
        CHECK(c.fresh == k.fresh);
        CHECK(c.known == k.known);
        CHECK(c.marks.size() == static_cast<std::size_t>(k.fresh + k.known));
        // stdout and the exit code agree with the report.
        CHECK_THAT(c.run.out, ContainsSubstring(std::to_string(k.fresh) + " new violation") && ContainsSubstring(std::to_string(k.known) + " known in the baseline"));
        const Json j = parse_json(c.text);
        CHECK((j.get("included_severities") != nullptr) == !k.options.empty());

        // A limit on the report must not change which duplicate is known.
        auto options = k.options;
        options.insert(options.end(), {"--max-per-type", "0"});
        const Compared limited = compared("bl_sev", board, k.base, options);
        CHECK(limited.run.rc == k.rc);
        CHECK(limited.known == k.known);
        CHECK(limited.fresh == k.fresh);
        CHECK(limited.marks.empty());
        if (k.known + k.fresh) {
            const Json trimmed = parse_json(limited.text);
            REQUIRE(trimmed.get("removed")->get("clearance"));
            CHECK(trimmed.get("removed")->get("clearance")->number == k.known + k.fresh);
            CHECK(trimmed.get("counts")->get("clearance")->number == k.known + k.fresh);
        }
    }
}

TEST_CASE("baseline: --format sarif marks each result", "[baseline][cli][sarif]") {
    const fs::path base = report_of("bl_sarif_base", pairs(2).str());
    write_tmp("bl_sarif.kicad_pro", hd::test::kIgnoreDanglingProject);
    const std::string in = write_tmp("bl_sarif.kicad_pcb", pairs(3).str()).string();
    auto states = [&](std::vector<std::string> options) {
        options.insert(options.begin(), {"--input", in, "--report", "-", "--format", "sarif"});
        const Run r = run(options);
        CHECK(r.rc == kExitViolations);
        std::vector<std::string> out;
        const Json report = parse_json(r.out);
        for (const Json& v : report.get("runs")->array.at(0).get("results")->array) {
            const Json* s = v.get("baselineState");
            out.push_back(s ? s->string : "");
        }
        return out;
    };
    CHECK(states({}) == std::vector<std::string>{"", "", ""});
    CHECK(states({"--baseline", base.string()}) == std::vector<std::string>{"unchanged", "unchanged", "new"});
    // A SARIF file is not a baseline.
    const std::string sarif = (hd::test::tmp_dir() / "bl_sarif.sarif").string();
    CHECK(run({"--input", in, "--report", sarif, "--format", "sarif", "-q"}).rc == kExitViolations);
    CHECK(run({"--input", in, "--baseline", sarif}).rc == kExitError);
}

TEST_CASE("baseline: command line errors", "[baseline][cli]") {
    auto usage = [](std::vector<std::string> args, const std::string& msg) {
        const Run r = run(args);
        CHECK(r.rc == kExitUsage);
        CHECK_THAT(r.err, ContainsSubstring(msg));
    };
    usage({"--input", "x", "--baseline"}, "--baseline needs a file");
    usage({"--input", "x", "--baseline", ""}, "--baseline needs a file");  // an unset variable in a script

    // The report must not replace the baseline: the new findings would be known in the next run.
    write_tmp("bl_usage.kicad_pro", hd::test::kIgnoreDanglingProject);
    const std::string board = pairs(1).str(), in = write_tmp("bl_usage.kicad_pcb", board).string();
    const fs::path base = report_of("bl_usage_base", board);
    const std::string before = read_file(base), msg = "--report must not name the baseline";
    usage({"--input", in, "--baseline", base.string(), "--report", base.string()}, msg);
    usage({"--input", in, "--baseline", base.string(), "--report", (base.parent_path() / "." / base.filename()).string()}, msg);
    CHECK(read_file(base) == before);
    const std::string none = (hd::test::tmp_dir() / "bl_usage_none.json").string();
    fs::remove(none);
    usage({"--input", in, "--baseline", none, "--report", none}, msg);
    CHECK_FALSE(fs::exists(none));
    CHECK_THAT(run({"--input", in, "--baseline", base.string(), "--report", "-"}).out, ContainsSubstring("\"new\": 0, \"known\": 1}"));
    CHECK_THAT(run({"--help"}).out, ContainsSubstring("--baseline FILE"));
}

TEST_CASE("baseline: a file that is not a HyperDRC report is an error", "[baseline][cli]") {
    const std::string in = write_tmp("bl_bad.kicad_pcb", pairs(1).str()).string();
    const fs::path rep = hd::test::tmp_dir() / "bl_bad_out.json";
    auto error = [&](const std::string& file, const std::string& msg) {
        fs::remove(rep);
        const Run r = run({"--input", in, "--baseline", file, "--report", rep.string()});
        INFO(r.err);
        CHECK(r.rc == kExitError);
        CHECK(r.out.empty());
        CHECK_THAT(r.err, ContainsSubstring(msg));
        CHECK_THAT(r.err, ContainsSubstring(file));
        CHECK_FALSE(fs::exists(rep));
    };
    error((hd::test::tmp_dir() / "bl_absent.json").string(), "cannot read the baseline");
    error(hd::test::tmp_dir().string(), "cannot read the baseline");

    auto text = [&](const std::string& body, const std::string& msg) { error(write_tmp("bl_bad.json", body).string(), msg); };
    text("", "JSON offset 0: unexpected end of input");
    text("(kicad_pcb)", "JSON offset 0");
    const std::string good = read_file(report_of("bl_bad_base", pairs(1).str()));
    text(good.substr(0, good.size() / 2), "JSON offset");
    text("[]", "not a HyperDRC report: \"hyperdrc_version\"");
    text(R"({"$schema": "https://schemas.kicad.org/drc.v1.json", "violations": []})", "not a HyperDRC report: \"hyperdrc_version\"");
    text(R"({"hyperdrc_version": 1, "violations": []})", "\"hyperdrc_version\"");
    text(R"({"hyperdrc_version": "0.1.0"})", "not a HyperDRC report: \"violations\"");
    text(R"({"hyperdrc_version": "0.1.0", "violations": {}})", "\"violations\"");
    auto finding_text = [&](const std::string& f, const std::string& msg) {
        const std::string ok = R"({"type": "clearance", "layer": "F.Cu", "pos": [1, 2], "items": [{"uuid": "a"}]})";
        text(R"({"hyperdrc_version": "0.1.0", "violations": [)" + ok + ", " + f + "]}", "not a HyperDRC report: finding 2: " + msg);
    };
    finding_text(R"({"type":"x","layer":"","pos":[0,0],"items":[],"severity":1})", "\"severity\"");
    finding_text(R"({"type":"x","layer":"","pos":[0,0],"items":[],"excluded":"true"})", "\"excluded\"");
    finding_text("7", "\"type\"");
    finding_text(R"({"type": 1, "layer": "", "pos": [1, 2], "items": []})", "\"type\"");
    finding_text(R"({"type": "x", "pos": [1, 2], "items": []})", "\"layer\"");
    finding_text(R"({"type": "x", "layer": "", "pos": 1, "items": []})", "\"pos\"");
    finding_text(R"({"type": "x", "layer": "", "pos": [1], "items": []})", "\"pos\"");
    finding_text(R"({"type": "x", "layer": "", "pos": [1, "2"], "items": []})", "\"pos\"");
    finding_text(R"({"type": "x", "layer": "", "pos": ["1", 2], "items": []})", "\"pos\"");
    finding_text(R"({"type": "x", "layer": "", "pos": [1, 2]})", "\"items\"");
    finding_text(R"({"type": "x", "layer": "", "pos": [1, 2], "items": [{"kind": "via"}]})", "\"uuid\"");
    finding_text(R"({"type": "x", "layer": "", "pos": [1, 2], "items": ["a"]})", "\"uuid\"");
}

TEST_CASE("mark_known: each finding of the baseline makes one finding known", "[baseline]") {
    Pcb p;
    for (int i = 0; i < 4; ++i) p.segment(0, i, 5, i, 0.2, "F.Cu", "GND", "t" + std::to_string(i));
    const Board b = read_board(p.str());

    // Two findings of one type on the same items (two joints of two arcs, say).
    DrcResult old;
    old.violations = {finding("angle", {0, 1}, 1e6), finding("angle", {1, 0}, 2e6), finding("width", {2}, 5e6)};
    const Baseline base = read_baseline(report_text(b, old), "base.json");
    REQUIRE(base.findings.size() == 3);

    // The same number: all known, wherever they are.
    DrcResult r;
    r.violations = {finding("angle", {0, 1}, 8e6), finding("angle", {0, 1}, 9e6)};
    CHECK(mark_known(b, r, base) == 0);
    CHECK(marks(r) == std::vector<bool>{true, true});
    CHECK(count_new(r) == 0);
    CHECK(r.baseline == "base.json");

    // One more: the new one is the one at a new place. The place is right to the nanometre.
    r.violations = {finding("angle", {0, 1}, 1.5e6), finding("angle", {0, 1}, 2e6), finding("angle", {0, 1}, 1e6 + 0.4)};
    mark_known(b, r, base);
    CHECK(marks(r) == std::vector<bool>{false, true, true});
    CHECK(count_new(r) == 1);
    // On a different layer it is a different place.
    r.violations = {finding("angle", {0, 1}, 1e6, 1), finding("angle", {0, 1}, 1e6), finding("angle", {0, 1}, 2e6)};
    mark_known(b, r, base);
    CHECK(marks(r) == std::vector<bool>{false, true, true});
    // With no place to go by, the first ones are known.
    r.violations = {finding("angle", {0, 1}, 7e6), finding("angle", {0, 1}, 2e6), finding("angle", {0, 1}, 8e6)};
    mark_known(b, r, base);
    CHECK(marks(r) == std::vector<bool>{true, true, false});

    // One item is not two items, and the marks of an earlier call do not stay.
    r.violations = {finding("width", {2, 2}, 5e6), finding("width", {2}, 5e6), finding("width", {3}, 5e6)};
    for (auto& v : r.violations) v.known = true;
    mark_known(b, r, base);
    CHECK(marks(r) == std::vector<bool>{false, true, false});

    // A finding with no item can't be compared.
    DrcResult none;
    none.violations = {finding("width", {})};
    CHECK(mark_known(b, none, read_baseline(report_text(b, none), "n.json")) == 1);
    CHECK(count_new(none) == 1);
}

TEST_CASE("KiCad formats reject a baseline before reading either file", "[cli][baseline]") {
    for (const std::string fmt : {"kicad-json", "kicad-report"}) {
        CAPTURE(fmt);
        const Run r = run({"--input", "absent.kicad_pcb", "--baseline", "old.json", "--report", "-", "--format", fmt});
        CHECK(r.rc == kExitUsage);
        CHECK(r.out.empty());
        CHECK_THAT(r.err, ContainsSubstring("--baseline") && ContainsSubstring(fmt) && ContainsSubstring("json or sarif"));
    }
}
