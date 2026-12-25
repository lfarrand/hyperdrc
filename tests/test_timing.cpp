// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Stage timings: hyperdrc --timing, -v, and the pieces that measure them.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <thread>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/cli.hpp"
#include "hd/drc.hpp"
#include "hd/json.hpp"
#include "hd/report.hpp"
#include "hd/sexpr.hpp"
#include "hd/timing.hpp"

using namespace hd;
using Catch::Matchers::ContainsSubstring;
namespace fs = std::filesystem;

namespace {

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream s;
    s << f.rdbuf();
    return s.str();
}

std::string rect(double x0, double y0, double x1, double y1) {
    std::ostringstream s;
    s << "(pts (xy " << x0 << " " << y0 << ") (xy " << x1 << " " << y0 << ") (xy " << x1 << " " << y1 << ") (xy " << x0
      << " " << y1 << "))";
    return s.str();
}

// A board big enough that the stages, not the glue between them, are the run's time: a few
// thousand tracks and vias, some of them too close, and filled zones.
std::string busy_board() {
    hd::test::Pcb p;
    p.edge_rect(-1, -1, 201, 201);
    for (int i = 0; i < 60; ++i)
        for (int j = 0; j < 40; ++j) {
            const double x = i * 3.3, y = j * 5.0;
            p.segment(x, y, x + 2.5, y, 0.2, (i + j) % 2 ? "F.Cu" : "B.Cu", (i % 3 == 0) ? "GND" : "+5V");
            if (j % 4 == 0) p.via(x + 2.9, y + 0.15, 0.6, 0.3, "SIG");
        }
    for (int k = 0; k < 6; ++k) {
        const double y0 = 201 + k * 4.0;
        p.raw("(zone (net 1) (layer \"B.Cu\") (uuid \"z" + std::to_string(k) + "\") (fill yes) (polygon " +
              rect(0, y0, 200, y0 + 3) + ") (filled_polygon (layer \"B.Cu\") " + rect(0, y0, 200, y0 + 3) + "))");
    }
    return p.str();
}

struct Run {
    int rc;
    std::string out, err;
};
Run run(std::vector<std::string> args) {
    std::ostringstream o, e;
    int rc = run_cli(args, o, e);
    return {rc, o.str(), e.str()};
}

// The report without the fields that describe the run itself.
std::string without_run_fields(std::string report) {
    static const std::regex fields(R"re(\n  "(seconds|threads|timing)": [^\n]*)re");
    return std::regex_replace(report, fields, "");
}

}  // namespace

TEST_CASE("stage names, timers and merging", "[timing]") {
    std::set<std::string> names(kStageNames.begin(), kStageNames.end());
    CHECK(names.size() == kStageCount);  // unique
    CHECK(std::string(kStageNames[static_cast<std::size_t>(Stage::MapFile)]) == "map_file");
    CHECK(std::string(kStageNames[static_cast<std::size_t>(Stage::Write)]) == "write");
    CHECK(std::string(kStageNames[static_cast<std::size_t>(Stage::SingleItemChecks)]) == "single_item_checks");
    CHECK(is_check_stage(Stage::Connectivity));
    CHECK(is_check_stage(Stage::Sort));
    CHECK_FALSE(is_check_stage(Stage::ReadRules));
    CHECK_FALSE(is_check_stage(Stage::Write));

    StageTimes t;
    {
        StageTimer none(nullptr, Stage::Parse);  // no times: nothing to do
        none.stop();
    }
    {
        StageTimer s(&t, Stage::Parse);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        s.stop();
        const double once = t[Stage::Parse];
        CHECK(once >= 0.002);
        s.stop();  // a second stop adds nothing, nor does the destructor
        CHECK(t[Stage::Parse] == once);
    }
    const double parse = t[Stage::Parse];
    {
        StageTimer s(&t, Stage::Sort);  // stopped by the destructor
    }
    CHECK(t[Stage::Sort] >= 0);
    StageTimes u;
    u[Stage::Parse] = 1.0;
    u[Stage::Zones] = 0.5;
    t.merge(u);
    CHECK(t[Stage::Parse] == parse + 1.0);
    CHECK(t[Stage::Zones] == 0.5);
    const StageTimes& ct = t;
    CHECK(ct[Stage::Zones] == 0.5);
}

TEST_CASE("the reader times its scan, parse, board and fills", "[timing]") {
    // Small text: read on one thread, so there is no separate scan.
    StageTimes t;
    ParseFilter f;
    SNode n = parse_sexpr("(a (b c) (d))", f, &t);
    CHECK(n.size() == 3);
    CHECK(t[Stage::Scan] == 0);
    CHECK(t[Stage::Parse] >= 0);
    CHECK(parse_sexpr("(a)", f, nullptr).size() == 1);  // no times wanted

    // 4 MiB and more on a machine with several cores: the scan is timed on its own.
    std::string big = "(kicad_pcb";
    while (big.size() < (std::size_t{5} << 20)) big += " (gr_line (start 0 0) (end 1 1) (layer \"F.SilkS\"))";
    big += ")";
    StageTimes tb;
    SNode nb = parse_sexpr(big, f, &tb);
    CHECK(nb.size() > 1000);
    if (std::thread::hardware_concurrency() > 1) CHECK(tb[Stage::Scan] > 0);
    else CHECK(tb[Stage::Scan] == 0);
    CHECK(tb[Stage::Parse] > 0);
    // A big file the parallel reader rejects: the plain reader's error, and no stale scan time.
    StageTimes te;
    CHECK_THROWS_AS(parse_sexpr(big + ")", f, &te), ParseError);

    StageTimes tr;
    Board b = read_board(busy_board(), &tr);
    CHECK(b.zones.size() == 6);
    CHECK(tr[Stage::ReadFills] > 0);
    CHECK(tr[Stage::BuildBoard] > 0);
    CHECK(tr[Stage::Parse] > 0);
    CHECK(tr[Stage::MapFile] == 0);  // no file: read_board is given the text

    auto path = hd::test::write_tmp("timing_board.kicad_pcb", busy_board());
    StageTimes tl;
    Board bl = load_board(path, &tl);
    CHECK(bl.tracks.size() == b.tracks.size());
    CHECK(tl[Stage::MapFile] > 0);
    CHECK(tl[Stage::ReadFills] > 0);
    // Without times: the same board.
    CHECK(load_board(path).tracks.size() == b.tracks.size());
}

TEST_CASE("run_drc times the check stages and they make up its seconds", "[timing]") {
    Board b = read_board(busy_board());
    Rules rules;
    DrcOptions opt;
    opt.threads = 2;
    DrcResult r = run_drc(b, rules, opt);
    CHECK_FALSE(r.violations.empty());
    double check = 0;
    for (std::size_t i = 0; i < kStageCount; ++i) {
        const Stage s = static_cast<Stage>(i);
        CHECK(r.times[s] >= 0);
        if (is_check_stage(s)) check += r.times[s];
        else CHECK(r.times[s] == 0);  // reading and writing are not run_drc's
    }
    CHECK(r.times[Stage::NarrowPhase] > 0);
    CHECK(r.times[Stage::Zones] > 0);
    CHECK(r.times[Stage::BuildShapes] > 0);
    CHECK(std::abs(check - r.seconds) <= 0.1 * r.seconds);
}

TEST_CASE("timing_json and write_json with timing", "[timing][report]") {
    ReportTiming t;
    t.total = 1.5;
    t.stages[Stage::MapFile] = 0.25;
    const std::string j = timing_json(t);
    CHECK_THAT(j, ContainsSubstring("{\"total\": 1.500000000, \"map_file\": 0.250000000, \"scan\": 0.000000000"));
    CHECK_THAT(j, ContainsSubstring("\"write\": 0.000000000}"));
    Json parsed = parse_json(j);
    CHECK(parsed.object.size() == kStageCount + 1);

    Board b = read_board(busy_board());
    Rules rules;
    DrcResult r = run_drc(b, rules);
    std::ostringstream plain, timed, measured;
    write_json(plain, b, rules, r, "x.kicad_pcb");
    // Measured but not emitted: the plain report, and the write time recorded.
    ReportTiming quiet;
    write_json(measured, b, rules, r, "x.kicad_pcb", &quiet, false);
    CHECK(measured.str() == plain.str());
    CHECK(quiet.stages[Stage::Write] > 0);
    CHECK(quiet.total == quiet.stages[Stage::Write]);
    CHECK_THAT(plain.str(), !ContainsSubstring("\"timing\""));
    ReportTiming rt;
    rt.total = 0.125;
    write_json(timed, b, rules, r, "x.kicad_pcb", &rt);
    CHECK(rt.stages[Stage::Write] > 0);
    CHECK(rt.total > 0.125);  // formatting is added to the total
    // The same report with one more line, right after "threads".
    CHECK(without_run_fields(timed.str()) == without_run_fields(plain.str()));
    CHECK_THAT(timed.str(), ContainsSubstring("\"threads\": " + std::to_string(r.threads_used) + ",\n  \"timing\": {\"total\": "));
    Json report = parse_json(timed.str());
    REQUIRE(report.get("timing"));
    CHECK(report.get("timing")->get("write")->number == rt.stages[Stage::Write]);
}

TEST_CASE("hyperdrc --timing: every stage in the report, adding up to the run", "[timing][cli]") {
    auto in = hd::test::write_tmp("timing_cli.kicad_pcb", busy_board());
    auto rep = hd::test::tmp_dir() / "timing_cli.json";
    auto rep1 = hd::test::tmp_dir() / "timing_cli1.json";

    Run plain = run({"--input", in.string(), "--report", rep.string(), "-q"});
    CHECK(plain.rc == kExitViolations);
    const std::string plain_text = read_file(rep);
    CHECK_THAT(plain_text, !ContainsSubstring("\"timing\""));

    Run r = run({"--input", in.string(), "--report", rep.string(), "-q", "--timing", "--threads", "2"});
    CHECK(r.rc == kExitViolations);
    const std::string text = read_file(rep);
    Json j = parse_json(text);
    const Json* timing = j.get("timing");
    REQUIRE(timing);
    REQUIRE(timing->is_object());
    CHECK(timing->object.size() == kStageCount + 1);
    double all = 0, check = 0;
    for (std::size_t i = 0; i < kStageCount; ++i) {
        const Json* v = timing->get(kStageNames[i]);
        REQUIRE(v);
        REQUIRE(v->is_number());
        CHECK(v->number >= 0);
        all += v->number;
        if (is_check_stage(static_cast<Stage>(i))) check += v->number;
    }
    const double total = timing->get("total")->number;
    const double seconds = j.get("seconds")->number;
    CHECK(total > 0);
    // The stages are the whole run, and the check stages are the checker's "seconds".
    CHECK(std::abs(all - total) <= 0.1 * total);
    CHECK(std::abs(check - seconds) <= 0.1 * seconds);
    for (const char* busy : {"map_file", "parse", "build_board", "read_fills", "narrow_phase", "zones", "write"})
        CHECK(timing->get(busy)->number > 0);

    // Only the run's own fields differ: the same report on one thread, with or without timing.
    Run one = run({"--input", in.string(), "--report", rep1.string(), "-q", "--timing", "--threads", "1"});
    CHECK(one.rc == kExitViolations);
    CHECK(without_run_fields(read_file(rep1)) == without_run_fields(text));
    CHECK(without_run_fields(plain_text) == without_run_fields(text));

    // The reader too: on one thread there is no scan for the others' work, even for a large file.
    std::string big = busy_board();
    big.insert(big.rfind(')'), std::string(std::size_t{4} << 20, ' '));
    auto large = hd::test::write_tmp("timing_large.kicad_pcb", big);
    for (const char* threads : {"1", "3"}) {
        Run l = run({"--input", large.string(), "--report", "-", "-q", "--timing", "--threads", threads});
        CHECK(l.rc == kExitViolations);
        const Json lj = parse_json(l.out);
        CHECK((lj.get("timing")->get("scan")->number > 0) == (std::string(threads) != "1"));
    }

    // To stdout too.
    Run out = run({"--input", in.string(), "--report", "-", "--timing"});
    CHECK_THAT(out.out, ContainsSubstring("\"timing\": {\"total\": "));
    parse_json(out.out);
}

TEST_CASE("hyperdrc -v prints the stage times", "[timing][cli]") {
    auto in = hd::test::write_tmp("timing_verbose.kicad_pcb", busy_board());
    Run r = run({"--input", in.string(), "-v", "-q"});
    CHECK(r.rc == kExitViolations);
    CHECK_THAT(r.err, ContainsSubstring("timing (ms):\n  map_file "));
    for (const char* name : kStageNames) CHECK_THAT(r.err, ContainsSubstring(std::string("  ") + name + " "));
    CHECK_THAT(r.err, ContainsSubstring("  total "));
    // No report written: formatting it took no time.
    CHECK(std::regex_search(r.err, std::regex(R"(\n  write +0\.000\n)")));
    // With a report: formatting it is timed, the report has no timing object, and the notes
    // come before the times.
    auto rep = hd::test::tmp_dir() / "timing_verbose.json";
    Run w = run({"--input", in.string(), "-v", "-q", "--report", rep.string()});
    CHECK(w.rc == kExitViolations);
    CHECK_FALSE(std::regex_search(w.err, std::regex(R"(\n  write +0\.000\n)")));
    CHECK_THAT(read_file(rep), !ContainsSubstring("\"timing\""));
    CHECK(w.err.find("note: ") < w.err.find("timing (ms):"));
    // A report that can't be written: the notes are still printed, then the error.
    Run bad = run({"--input", in.string(), "-v", "-q", "--report", (hd::test::tmp_dir() / "no-such-dir" / "r.json").string()});
    CHECK(bad.rc == kExitError);
    CHECK_THAT(bad.err, ContainsSubstring("note: "));
    CHECK_THAT(bad.err, ContainsSubstring("cannot write"));
    CHECK_THAT(bad.err, !ContainsSubstring("timing (ms):"));
    CHECK_THAT(run({"--help"}).out, ContainsSubstring("--timing"));
}
