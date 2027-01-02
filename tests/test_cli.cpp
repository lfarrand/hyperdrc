// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cctype>
#include <cstdio>
#include <filesystem>
#include <iomanip>
#include <memory>
#include <random>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <tuple>

#include "fixtures.hpp"
#include "hd/cli.hpp"
#include "hd/json.hpp"
#include "hd/input.hpp"

using namespace hd;
using hd::test::Pcb;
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
struct CloseFile {
    void operator()(std::FILE* f) const { std::fclose(f); }
};
// As run(), with `text` on standard input.
Run run_stdin(std::vector<std::string> args, const std::string& text) {
    // A name of its own per process: ctest -j runs these cases at the same time.
    static const std::string name = "cli_stdin_" + std::to_string(std::random_device{}()) + ".bin";
    auto path = hd::test::write_tmp(name, text);
    std::unique_ptr<std::FILE, CloseFile> in(std::fopen(path.string().c_str(), "rb"));
    if (!in) throw std::runtime_error("cannot open " + path.string());
    std::ostringstream o, e;
    int rc = run_cli(args, in.get(), o, e);
    in.reset();
    fs::remove(path);
    return {rc, o.str(), e.str()};
}

// Writes the board and a project next to it that ignores the dangling types.
fs::path write_board(const std::string& name, const std::string& text) {
    fs::path in = hd::test::write_tmp(name, text);
    hd::test::write_tmp(hd::test::project_path(in).filename().string(), hd::test::kIgnoreDanglingProject);
    return in;
}
Pcb parallel_routes() {
    Pcb p;
    p.raw(R"((footprint "Test" (layer "F.Cu") (at 0 0) (property "Reference" "J1")
                (pad "1" smd circle (at 0 0) (size 2 2) (layers "F.Cu") (net 1 "GND"))
                (pad "2" smd circle (at 10 0) (size 2 2) (layers "F.Cu") (net 1 "GND"))))");
    p.segment(0, -0.5, 10, -0.5, 0.4, "F.Cu", "GND");
    p.segment(0, 0.5, 10, 0.5, 0.2, "F.Cu", "GND");
    return p;
}
std::string bad_board() {
    Pcb p;
    p.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND").segment(0, 0.4, 10, 0.4, 0.25, "F.Cu", "+5V");
    p.raw("(footprint \"R\" (layer \"F.Cu\")) (zone (net 1))");
    return p.str();
}
}  // namespace

TEST_CASE("cli help, version and usage errors", "[cli]") {
    Run h = run({"--help"});
    CHECK(h.rc == kExitClean);
    CHECK_THAT(h.out, ContainsSubstring("Usage:"));
    CHECK(run({"-h"}).rc == kExitClean);
    Run v = run({"--version"});
    CHECK(v.out == "hyperdrc 0.1.0\n");

    auto usage = [](std::vector<std::string> a, const std::string& msg) {
        Run r = run(a);
        CHECK(r.rc == kExitUsage);
        CHECK_THAT(r.err, ContainsSubstring(msg));
    };
    usage({}, "--input is required");
    usage({"--input"}, "--input needs a file");
    usage({"--input", "x", "--report"}, "--report needs a file");
    usage({"--input", "x", "--bogus"}, "unknown option --bogus");
    usage({"--input", "x", "--netlist"}, "--netlist needs a file");
    usage({"--input", "x", "--netlist", ""}, "--netlist needs a file");
    usage({"--input", "x", "--clearance-um"}, "--clearance-um needs");
    usage({"--input", "x", "--clearance-um", "abc"}, "--clearance-um needs");
    usage({"--input", "x", "--clearance-um", "-1"}, "--clearance-um needs");
    usage({"--input", "x", "--clearance-um", "1e7"}, "--clearance-um needs");
    usage({"--input", "x", "--clearance-um", "nan"}, "--clearance-um needs");
    usage({"--input", "x", "--clearance-um", "5x"}, "--clearance-um needs");
    usage({"--input", "x", "--netclass", "HV"}, "--netclass needs NAME=MICROMETRES");
    usage({"--input", "x", "--netclass", "=5"}, "--netclass needs");
    usage({"--input", "x", "--netclass", "HV="}, "--netclass needs");
    usage({"--input", "x", "--netclass", "HV=x"}, "--netclass needs");
    usage({"--input", "x", "--net-class", "GND"}, "--net-class needs NET=CLASS");
    usage({"--input", "x", "--netclass-pattern", "*"}, "--netclass-pattern needs PATTERN=CLASS");
    usage({"--input", "x", "--project"}, "--project needs a file");
    usage({"--input", "x", "--project", "p", "--no-project"}, "exclusive");
    usage({"--input", "x", "--rules"}, "--rules needs a file");
    usage({"--input", "x", "--rules", ""}, "--rules needs a file");
    usage({"--input", "x", "--project", ""}, "--project needs a file");
    usage({"--input", "x", "--rules", "r", "--no-custom-rules"}, "exclusive");
    usage({"--input", "x", "--epsilon-um", "-1"}, "--epsilon-um needs");
    usage({"--input", "x", "--threads", "0"}, "--threads needs");
    usage({"--input", "x", "--threads", "1.5"}, "--threads needs");
    usage({"--input", "x", "--threads"}, "--threads needs");
    usage({"--input", "x", "--max-print", "-1"}, "--max-print needs");
    usage({"--input", "x", "--max-print"}, "--max-print needs");
}

TEST_CASE("cli checks a board, prints a summary and exits 2 on violations", "[cli]") {
    auto in = write_board("cli_bad.kicad_pcb", bad_board());
    Run r = run({"--input", in.string(), "--threads", "2", "-v"});
    CHECK(r.rc == kExitViolations);
    CHECK_THAT(r.out, ContainsSubstring("1 violation (clearance: 1)"));
    CHECK_THAT(r.out, ContainsSubstring("  clearance: 0.150 mm < 0.200 mm on F.Cu"));
    CHECK_THAT(r.out, !ContainsSubstring("not checked yet"));  // a zone on no copper layer has nothing to check
    CHECK_THAT(r.err, ContainsSubstring("pair tests"));

    // A rule change makes it clean: exit 0.
    Run ok = run({"--input", in.string(), "--clearance-um", "100", "-q"});
    CHECK(ok.rc == kExitClean);
    CHECK(ok.out.empty());
    Run ok2 = run({"--input", in.string(), "--clearance-um", "100"});
    CHECK_THAT(ok2.out, ContainsSubstring("0 violations\n"));

    // A zone KiCad hasn't filled: not proven clean (exit 3), and said so.
    Pcb unfilled;
    unfilled.raw("(zone (net 1) (layer \"F.Cu\") (fill (thermal_gap 0.5)) (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1))))");
    auto in3 = hd::test::write_tmp("cli_unfilled.kicad_pcb", unfilled.str());
    Run uf = run({"--input", in3.string(), "-v"});
    CHECK(uf.rc == kExitIncomplete);
    CHECK_THAT(uf.out, ContainsSubstring("not checked yet: 1 zones (not filled)"));
    CHECK_THAT(uf.err, ContainsSubstring("note: 1 zones not filled: not checked"));

    // A straight Bezier edge is 0.05 mm from the track.
    Pcb curve;
    curve.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND");
    curve.raw("(gr_curve (pts (xy 0 0.15) (xy 3 0.15) (xy 6 0.15) (xy 10 0.15)) (layer \"Edge.Cuts\") (uuid \"c1\"))");
    auto in4 = write_board("cli_outline_curve.kicad_pcb", curve.str());
    Run oc = run({"--input", in4.string(), "-v", "--report", "-"});
    CHECK(oc.rc == kExitViolations);
    CHECK_THAT(oc.out, ContainsSubstring("\"complete\": true"));
    CHECK_THAT(oc.out, ContainsSubstring("copper_edge_clearance"));
    curve.segment(0, 0.3, 10, 0.3, 0.2, "F.Cu", "+5V");
    auto in5 = write_board("cli_outline_curve_short.kicad_pcb", curve.str());
    Run ocv = run({"--input", in5.string(), "--report", "-"});
    CHECK(ocv.rc == kExitViolations);
    CHECK_THAT(ocv.out, ContainsSubstring("\"complete\": true"));

    // Rules that KiCad 5 kept in the board file, which are not read: the same.
    auto in6 = hd::test::write_tmp("cli_kicad5.kicad_pcb", "(kicad_pcb (version 20171130) (layers (0 F.Cu signal) (31 B.Cu signal))"
                                                           " (gr_rect (start 0 0) (end 10 10) (layer Edge.Cuts))"
                                                           " (net_class Default \"\" (clearance 0.2)))");
    Run v5 = run({"--input", in6.string(), "-v"});
    CHECK(v5.rc == kExitIncomplete);
    CHECK_THAT(v5.err, ContainsSubstring("rules in the board file (KiCad 5) not read"));

    // A scaled footprint is not read: not proven clean (exit 3), and said so. Scale 1 is read.
    for (const char* scale : {"(scale 1 1)", "(scale 2 2)", "(scale 1)", "(scale 1 1 2)"}) {
        INFO(scale);
        const bool scaled = std::string(scale) != "(scale 1 1)";
        Pcb s;
        s.raw(std::string("(footprint \"S\" (layer \"F.Cu\") (transform (translate 5 6) (rotate 0) ") + scale +
              ") (pad \"1\" smd rect (at 1 0) (size 1 1) (layers \"F.Cu\")))");
        Run sr = run({"--input", hd::test::write_tmp("cli_scaled.kicad_pcb", s.str()).string(), "-v"});
        CHECK(sr.rc == (scaled ? kExitIncomplete : kExitClean));
        CHECK((sr.out.find("not checked yet: 1 scaled footprint(s)") != std::string::npos) == scaled);
        CHECK((sr.err.find("note: scaled footprint not read") != std::string::npos) == scaled);
    }

    // --max-print limits the listing.
    Pcb many;
    for (int i = 0; i < 5; ++i) many.segment(0, i * 0.3, 10, i * 0.3, 0.2, "F.Cu", i % 2 ? "GND" : "+5V");
    auto in2 = write_board("cli_many.kicad_pcb", many.str());
    Run lim = run({"--input", in2.string(), "--max-print", "2"});
    CHECK_THAT(lim.out, ContainsSubstring("4 violations"));
    CHECK_THAT(lim.out, ContainsSubstring("... and 2 more"));
    Run none = run({"--input", in2.string(), "--max-print", "0"});
    CHECK_THAT(none.out, !ContainsSubstring("... and"));
    CHECK_THAT(none.out, !ContainsSubstring("  clearance"));
}

TEST_CASE("cli checks long clearance patterns or reports an incomplete check", "[cli][rules]") {
    auto check = [](const std::string& net, const std::string& pattern) {
        Pcb pcb;
        pcb.via(0, 0, 0.6, 0.3, "SIG").via(0.91, 0, 0.6, 0.3, "GND");
        auto board = pcb.str();
        board.replace(board.find("SIG"), 3, net);
        const auto in = write_board("cli_regex_limit.kicad_pcb", board);
        return run({"--input", in.string(), "--netclass", "Strong=390", "--netclass-pattern",
                    pattern + "=Strong", "--report", "-"});
    };
    auto clearance = [](const Run& r) {
        CHECK(r.rc == kExitViolations);
        CHECK_THAT(r.out, ContainsSubstring("\"complete\": true"));
        CHECK_THAT(r.out, ContainsSubstring("\"type\": \"clearance\""));
        CHECK_THAT(r.out, ContainsSubstring("\"actual\": 0.310000"));
        CHECK_THAT(r.out, ContainsSubstring("\"required\": 0.390000"));
    };
    auto incomplete = [](const Run& r) {
        CHECK(r.rc == kExitIncomplete);
        CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
        CHECK_THAT(r.out, ContainsSubstring("regex or net name exceeds 256 characters"));
    };
    for (const std::string ch : {"A", "\xc3\xa9"}) {
        std::string net;
        for (int i = 0; i < 256; ++i) net += ch;
        clearance(check(net, ch + "+"));
        clearance(check(net + ch, ch + "+"));
        CHECK(check(net + "X", ch + "+").rc == kExitClean);
        incomplete(check(net + ch, ch + ".+"));
        clearance(check(net + "[1..2]", ch + "+[12]"));
        const auto vector = check(net + "[1..2]", ch + ".+[12]");
        incomplete(vector);
        CHECK_THAT(vector.out, !ContainsSubstring("unsupported bus expansion"));
        clearance(check(net, "G{" + net + "$ B}"));
        const auto group = check(net, "G{" + net + ".+ B}");
        incomplete(group);
        CHECK_THAT(group.out, !ContainsSubstring("unsupported bus expansion"));
    }
    const std::string a(255, 'A');
    clearance(check(a, a + "$"));
    clearance(check(a + "A", a + "A$"));
    incomplete(check(a + "A", a + "A."));
    clearance(check(a + "AA", "A*"));
    clearance(check(a + "[1..2]", "A+[12]"));
    const auto inherited = check(a + "[1..2]", "A.+[12]");
    CHECK(inherited.rc == kExitViolations);
    CHECK_THAT(inherited.out, ContainsSubstring("\"type\": \"clearance\""));
    // The full vector name exceeds 256 characters even though its members fit.
    CHECK_THAT(inherited.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(inherited.out, ContainsSubstring("regex or net name exceeds 256 characters"));
    CHECK_THAT(inherited.out, !ContainsSubstring("unsupported bus expansion"));
    const auto both = check("D[0..1000000]", a + "A.");
    incomplete(both);
    CHECK_THAT(both.out, ContainsSubstring("unsupported bus expansion"));
    clearance(check("A!", R"(G{A\041 B})"));
    clearance(check("AA[1..2]", R"(A\101[1..2])"));
}

TEST_CASE("cli checks a pre-KiCad-6 Edge.Cuts arc cleanly and reports edge clearance", "[cli][outline]") {
    Pcb pcb(false);
    pcb.raw("(gr_arc (start 20 20) (end 30 20) (angle 360) (stroke (width 0.05) (type solid)) (layer \"Edge.Cuts\") (uuid \"1\"))");
    const auto in = write_board("legacy_edge_arc_clean.kicad_pcb", pcb.str());
    const Run clean = run({"--input", in.string(), "--report", "-"});
    CHECK(clean.rc == kExitClean);
    CHECK_THAT(clean.out, ContainsSubstring("\"complete\": true"));
    CHECK_THAT(clean.out, !ContainsSubstring("pre-KiCad-6"));

    // Add a track near the arc and a custom assertion on the legacy arc item.
    pcb.segment(29.7, 19, 29.7, 21, 0.2, "F.Cu", "N1");
    const auto hit_in = write_board("legacy_edge_arc_hit.kicad_pcb", pcb.str());
    hd::test::write_tmp("legacy_edge_arc_hit.kicad_dru",
                        "(version 1)\n"
                        "(rule \"arc\" (condition \"A.Type == 'Graphic' && A.Layer == 'Edge.Cuts' && A.Shape == 'Arc' && A.Radius == 10mm\")"
                        " (constraint assertion \"A.Position_X == 21mm\"))\n");
    const Run hit = run({"--input", hit_in.string(), "--edge-clearance-um", "500", "--report", "-"});
    CHECK(hit.rc == kExitViolations);
    CHECK_THAT(hit.out, ContainsSubstring("\"complete\": true"));
    CHECK_THAT(hit.out, ContainsSubstring("\"type\": \"copper_edge_clearance\""));
    CHECK_THAT(hit.out, ContainsSubstring("\"type\": \"assertion_failure\""));
}

TEST_CASE("cli net class options feed the rules", "[cli]") {
    Pcb p;
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND").segment(0, 1.0, 10, 1.0, 0.2, "F.Cu", "+5V");  // 0.8 mm gap
    auto in = write_board("cli_class.kicad_pcb", p.str());
    CHECK(run({"--input", in.string()}).rc == kExitClean);
    CHECK(run({"--input", in.string(), "--netclass", "HV=1000", "--net-class", "+5V=HV"}).rc == kExitViolations);
    CHECK(run({"--input", in.string(), "--netclass", "HV=1000", "--netclass-pattern", "+5*=HV"}).rc == kExitViolations);
    CHECK(run({"--input", in.string(), "--min-clearance-um", "900"}).rc == kExitViolations);
    CHECK(run({"--input", in.string(), "--netclass", "Default=900"}).rc == kExitViolations);
    CHECK(run({"--input", in.string(), "--netclass", "HV=1000", "--netclass-pattern", "\\+5V=HV"}).rc == kExitViolations);
    // every size option parses
    Run sizes = run({"--input", in.string(), "--min-track-width-um", "250", "--min-via-diameter-um", "1", "--min-drill-um", "1",
                     "--min-annular-um", "1", "--hole-to-hole-um", "1", "--hole-clearance-um", "1", "--edge-clearance-um", "1",
                     "--epsilon-um", "0"});
    CHECK_THAT(sizes.out, ContainsSubstring("track_width: 2"));
}

TEST_CASE("cli --all-track-errors keeps a pair's hole clearance finding", "[cli]") {
    Pcb p;
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND").via(5, 0, 0.6, 0.3, "+5V");
    auto in = write_board("cli_alltrack.kicad_pcb", p.str());
    Run one = run({"--input", in.string(), "--keep-nets"});
    CHECK_THAT(one.out, ContainsSubstring("1 violation (shorting_items: 1)"));
    Run all = run({"--input", in.string(), "--all-track-errors", "--keep-nets"});
    CHECK_THAT(all.out, ContainsSubstring("2 violations (hole_clearance: 1, shorting_items: 1)"));
    // As KiCad: the via takes the track's net (or the track the via's), so nothing to report.
    Run kicad = run({"--input", in.string()});
    CHECK_THAT(kicad.out, ContainsSubstring("0 violations"));
}

TEST_CASE("cli notes copper of several nets that no pad settles", "[cli]") {
    Pcb p;
    p.via(10, 10, 0.8, 0.3, "GND").via(10, 10.5, 0.6, 0.3, "+5V");
    auto in = hd::test::write_tmp("cli_ambiguous.kicad_pcb", p.str());
    Run r = run({"--input", in.string(), "--no-project", "-v"});
    CHECK_THAT(r.err, ContainsSubstring("1 group(s) of touching copper of different nets with no pad"));
    CHECK_THAT(r.err, ContainsSubstring("HyperDRC uses the first in the file"));
    Run kept = run({"--input", in.string(), "--no-project", "-v", "--keep-nets"});
    CHECK_THAT(kept.err, !ContainsSubstring("group(s) of touching copper"));
}

TEST_CASE("cli writes the JSON report to a file or stdout", "[cli]") {
    auto in = hd::test::write_tmp("cli_report.kicad_pcb", bad_board());
    auto rep = hd::test::tmp_dir() / "cli_report.json";
    fs::remove(rep);
    Run r = run({"--input", in.string(), "--report", rep.string(), "-q"});
    CHECK(r.rc == kExitViolations);
    std::string j = hd::test::read_file(rep);
    CHECK_THAT(j, ContainsSubstring("\"type\": \"clearance\""));
    CHECK_FALSE(fs::exists(rep.string() + ".hyperdrc-tmp"));

    Run s = run({"--input", in.string(), "--report", "-"});
    CHECK_THAT(s.out, ContainsSubstring("\"violations\": ["));
    CHECK_THAT(s.out, !ContainsSubstring("violations ("));  // stdout carries only the JSON

    // The report may not overwrite the input, under any spelling of its path.
    Run same = run({"--input", in.string(), "--report", (in.parent_path() / "." / in.filename()).string()});
    CHECK(same.rc == kExitUsage);
    CHECK_THAT(same.err, ContainsSubstring("must not name the input"));
    CHECK_THAT(hd::test::read_file(in), ContainsSubstring("kicad_pcb"));
    // nor the project file, existing or not
    Run proj = run({"--input", in.string(), "--report", hd::test::project_path(in).string()});
    CHECK(proj.rc == kExitUsage);
    CHECK_FALSE(fs::exists(hd::test::project_path(in)));
    auto other = hd::test::write_tmp("named.kicad_pro", "{}");
    CHECK(run({"--input", in.string(), "--project", other.string(), "--report", other.string()}).rc == kExitUsage);
    CHECK(hd::test::read_file(other) == "{}");

    // Unwritable report: error, nothing left behind.
    auto bad = hd::test::tmp_dir() / "no-such-dir" / "r.json";
    Run w = run({"--input", in.string(), "--report", bad.string()});
    CHECK(w.rc == kExitError);
    CHECK_THAT(w.err, ContainsSubstring("cannot write"));
    // A directory in the way of the rename.
    auto dir = hd::test::tmp_dir() / "report-is-a-dir";
    fs::create_directories(dir / "child");
    Run d = run({"--input", in.string(), "--report", dir.string()});
    CHECK(d.rc == kExitError);
    CHECK_FALSE(fs::exists(dir.string() + ".hyperdrc-tmp"));
}

TEST_CASE("cli protects both projects when --project selects another file", "[cli]") {
    const auto board = hd::test::write_tmp("cli_projects.kicad_pcb", bad_board());
    const auto adjacent = hd::test::write_tmp("cli_projects.kicad_pro", "{}\r\n");
    const auto selected = hd::test::write_tmp("cli_selected.kicad_pro", "{}\n");
    const auto report = hd::test::tmp_dir() / "cli_projects.json";
    const fs::path tmp = report.string() + ".hyperdrc-tmp";
    fs::remove(report);
    fs::remove(tmp);
    auto protect = [&](const fs::path& output, const fs::path& project) {
        const Run r = run({"--input", board.string(), "--project", project.string(), "--report", output.string()});
        CHECK(r.rc == kExitUsage);
        CHECK_THAT(r.err, ContainsSubstring("must not name"));
        CHECK(hd::test::read_file(adjacent) == "{}\r\n");
        CHECK(hd::test::read_file(selected) == "{}\n");
    };
    for (const auto& file : {adjacent, selected}) {
        protect(file, selected);
        protect(file.parent_path() / "." / file.filename(), selected);
        fs::create_hard_link(file, report);
        protect(report, selected);
        CHECK(fs::equivalent(file, report));
        fs::remove(report);
        CHECK_FALSE(fs::exists(report));
    }
    fs::remove(adjacent);
    CHECK(run({"--input", board.string(), "--project", selected.string(), "--report", adjacent.string()}).rc == kExitUsage);
    CHECK_FALSE(fs::exists(adjacent));
}

TEST_CASE("cli protects the board's custom rules in every report format", "[cli]") {
    const auto in = hd::test::write_tmp("cli_protect.kicad_pcb", bad_board());
    const std::string rules = "(version 1)\r\n(rule test (constraint clearance (min 0.5mm)))\r\n";
    const auto dru = hd::test::write_tmp("cli_protect.kicad_dru", rules);
    const auto alias = dru.parent_path() / "." / dru.filename();
    const auto project = hd::test::write_tmp("cli_other.kicad_pro", "{}");
    const auto report = hd::test::tmp_dir() / "cli_protect.json";
    fs::remove(report);
    auto protect = [&](const fs::path& path, std::vector<std::string> options) {
        options.insert(options.end(), {"--input", in.string(), "--report", path.string()});
        const Run r = run(options);
        CHECK(r.rc == kExitUsage);
        CHECK_THAT(r.err, ContainsSubstring("custom rules"));
        CHECK(hd::test::read_file(dru) == rules);
        CHECK_FALSE(fs::exists(report));
    };
    protect(dru, {});
    protect(alias, {"--no-custom-rules"});
    protect(dru, {"--project", project.string()});
    fs::create_hard_link(dru, report);
    for (const auto& opts : {std::vector<std::string>{"--project", project.string()}, {"--no-project"}}) {
        std::vector<std::string> args = opts;
        args.insert(args.end(), {"--input", in.string(), "--report", report.string()});
        const Run r = run(args);
        CHECK(r.rc == kExitUsage);
        CHECK_THAT(r.err, ContainsSubstring("custom rules"));
        CHECK(hd::test::read_file(dru) == rules);
        CHECK(fs::equivalent(dru, report));
    }
    for (const char* format : {"json", "sarif", "kicad-json", "kicad-report"}) {
        INFO(format);
        for (const auto& path : {dru, alias, report}) {
            const Run r = run({"--format", format, "--input", in.string(), "--report", path.string()});
            CHECK(r.rc == kExitUsage);
            CHECK_THAT(r.err, ContainsSubstring("custom rules"));
            CHECK(hd::test::read_file(dru) == rules);
        }
    }
    fs::remove(report);
    const auto invalid = (hd::test::tmp_dir() / std::string(4097, 'x')).string();
    const Run failed = run({"--input", in.string(), "--report", invalid});
    CHECK(failed.rc == kExitError);
    CHECK_FALSE(failed.err.empty());
    CHECK(hd::test::read_file(dru) == rules);
    fs::remove(dru);
    CHECK(run({"--input", in.string(), "--report", dru.string()}).rc == kExitUsage);
    CHECK_FALSE(fs::exists(dru));
}

TEST_CASE("reports protect explicit inputs on stdin, adjacent files and the baseline", "[cli][baseline]") {
    const auto board = hd::test::write_tmp("mixed_guard.kicad_pcb", bad_board());
    const auto pro = hd::test::write_tmp("mixed_guard.kicad_pro", "{}");
    const auto dru = hd::test::write_tmp("mixed_guard.kicad_dru", "(version 1)");
    const auto project = hd::test::write_tmp("mixed_alt.kicad_pro", "{}");
    const auto rules = hd::test::write_tmp("mixed_alt.kicad_dru", "(version 1)");
    const auto base = hd::test::write_tmp("mixed_guard_base.json", "baseline must not be opened");
    const auto report = hd::test::tmp_dir() / "mixed_guard.json";
    const fs::path tmp = report.string() + ".hyperdrc-tmp";
    fs::remove(report);
    fs::remove(tmp);
    // Even with --project, protect the project next to the board.
    for (const auto& dest : {pro, pro.parent_path() / "." / pro.filename()}) {
        const auto r = run({"--input", board.string(), "--project", project.string(), "--report", dest.string()});
        CHECK(r.rc == kExitUsage);
        CHECK_THAT(r.err, ContainsSubstring("must not name"));
        CHECK(hd::test::read_file(pro) == "{}");
        CHECK_FALSE(fs::exists(dest.string() + ".hyperdrc-tmp"));
    }
    for (bool pipe : {false, true}) {
        const std::vector<std::string> args{"--input", pipe ? "-" : board.string(), "--project", project.string(), "--rules", rules.string(),
                                            "--baseline", base.string(), "--format", "sarif", "--report", report.string()};
        for (const auto& file : {board, pro, dru, project, rules, base}) {
            if (pipe && (file == board || file == pro || file == dru)) continue;
            const auto original = hd::test::read_file(file);
            CAPTURE(pipe, file);
            fs::create_hard_link(file, report);
            const Run r = pipe ? run_stdin(args, bad_board()) : run(args);
            CHECK(r.rc == kExitUsage);
            CHECK_THAT(r.err, ContainsSubstring("must not name"));
            CHECK(hd::test::read_file(file) == original);
            CHECK(fs::equivalent(file, report));
            fs::remove(report);
        }
    }
    // An unrelated file with the old .hyperdrc-tmp suffix is left intact by atomic writes.
    hd::test::write_tmp(tmp.filename().string(), "unrelated data");
    CHECK(run({"--input", board.string(), "--report", report.string()}).rc == kExitViolations);
    CHECK(hd::test::read_file(tmp) == "unrelated data");
    CHECK(fs::exists(report));
    fs::remove(report);
    fs::remove(tmp);
}

TEST_CASE("cli writes the report in KiCad's two formats", "[cli]") {
    auto in = write_board("cli_format.kicad_pcb", bad_board());
    auto rep = hd::test::tmp_dir() / "cli_format.out";
    fs::remove(rep);
    Run r = run({"--input", in.string(), "--report", rep.string(), "--format", "kicad-json", "-q"});
    CHECK(r.rc == kExitViolations);
    const std::string j = hd::test::read_file(rep);
    CHECK(j.rfind("{\n    \"$schema\": \"https://schemas.kicad.org/drc.v1.json\",\n", 0) == 0);
    CHECK_THAT(j, ContainsSubstring("\"source\": \"cli_format.kicad_pcb\""));
    CHECK_THAT(j, ContainsSubstring("\"type\": \"clearance\""));
    CHECK_FALSE(fs::exists(rep.string() + ".hyperdrc-tmp"));

    // On stdout: only the report. -v adds the time to write it to the stages on stderr.
    Run t = run({"--input", in.string(), "--format", "kicad-report", "--report", "-", "-v"});
    CHECK(t.rc == kExitViolations);
    CHECK(t.out.rfind("** Drc report for cli_format.kicad_pcb **\n", 0) == 0);
    CHECK_THAT(t.out, ContainsSubstring("** Found 1 DRC violations **\n[clearance]: Clearance violation"));
    CHECK_THAT(t.out, ContainsSubstring("** End of Report **\n"));
    CHECK_THAT(t.err, ContainsSubstring("write"));

    // The default is HyperDRC's own format, and can be named.
    Run own = run({"--input", in.string(), "--format", "json", "--report", "-", "--timing"});
    CHECK_THAT(own.out, ContainsSubstring("\"complete\": true"));

    // A check that is switched off is in the list of ignored checks.
    auto creepage_listed = [&](std::vector<std::string> more) {
        std::vector<std::string> args = {"--input", in.string(), "--format", "kicad-json", "--report", "-"};
        args.insert(args.end(), more.begin(), more.end());
        return run(args).out.find("\"key\": \"creepage\"") != std::string::npos;
    };
    CHECK_FALSE(creepage_listed({}));
    CHECK(creepage_listed({"--no-creepage"}));

    auto usage = [](std::vector<std::string> a, const std::string& msg) {
        Run u = run(a);
        CHECK(u.rc == kExitUsage);
        CHECK_THAT(u.err, ContainsSubstring(msg));
    };
    usage({"--input", in.string(), "--report", "-", "--format"}, "--format needs json, sarif, kicad-json or kicad-report");
    usage({"--input", in.string(), "--report", "-", "--format", "xml"}, "--format needs json, sarif, kicad-json or kicad-report");
    usage({"--input", in.string(), "--format", "kicad-json"}, "--format needs --report");
    usage({"--input", in.string(), "--report", "-", "--format", "kicad-json", "--timing"}, "--timing is only for the json format");
}

TEST_CASE("cli says that a report in KiCad's format does not show an incomplete check", "[cli]") {
    Pcb p;
    p.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND");
    auto in = write_board("cli_format_part.kicad_pcb", p.str());
    hd::test::write_tmp("cli_format_part.kicad_dru",
                        "(version 1)\n(rule odd (condition \"A.NoSuchField == 1\") (constraint clearance (min 0.1mm)))\n");
    Run k = run({"--input", in.string(), "--format", "kicad-json", "--report", "-", "-q"});
    CHECK(k.rc == kExitIncomplete);
    CHECK_THAT(k.err, ContainsSubstring("the check is not complete, and a report in KiCad's format can't say so"));
    Run own = run({"--input", in.string(), "--report", "-", "-q"});
    CHECK(own.rc == kExitIncomplete);
    CHECK_THAT(own.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(own.err, !ContainsSubstring("KiCad's format"));
}

TEST_CASE("cli reports unsupported overlapping pad shapes as incomplete", "[cli]") {
    Pcb p;
    p.edge_rect(-5, -5, 5, 5);
    p.raw(R"((footprint "L:J" (layer "F.Cu") (at 0 0)
        (pad "1" thru_hole custom (at 0 0) (size 1.6 1.6) (drill 0.8) (layers "*.Cu") (net "GND") (options (anchor circle)))
        (pad "1" thru_hole circle (at 1.2 0) (size 1.6 1.6) (drill 0.8) (layers "*.Cu") (net "GND"))))");
    const auto in = hd::test::write_tmp("annular_unsupported.kicad_pcb", p.str());
    hd::test::write_tmp("annular_unsupported.kicad_dru", "(version 1) (rule ring (constraint annular_width (max 2mm)))");
    const auto r = run({"--input", in.string(), "--report", "-", "--no-project"});
    CHECK(r.rc == kExitIncomplete);
    CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(r.out, ContainsSubstring("annular_width not fully checked"));
    CHECK_THAT(r.out, ContainsSubstring("\"annular_widths_unchecked\": 2"));
}

TEST_CASE("cli errors on unreadable or malformed boards", "[cli]") {
    Run missing = run({"--input", (hd::test::tmp_dir() / "nope.kicad_pcb").string()});
    CHECK(missing.rc == kExitError);
    CHECK_THAT(missing.err, ContainsSubstring("cannot open"));
    auto broken = hd::test::write_tmp("broken.kicad_pcb", "(kicad_pcb (segment");
    Run b = run({"--input", broken.string()});
    CHECK(b.rc == kExitError);
    CHECK_THAT(b.err, ContainsSubstring("broken.kicad_pcb: line 1: unterminated list"));
    auto escaped = hd::test::write_tmp("escaped.kicad_pcb", R"((kicad_pcb (net 1 "\xff")))");
    Run invalid = run({"--input", escaped.string(), "--report", "-"});
    CHECK(invalid.rc == kExitError);
    CHECK(invalid.out.empty());
    CHECK_THAT(invalid.err, ContainsSubstring("line 1: invalid UTF-8"));
    // The same byte without an escape, in the board and in its project.
    auto raw = hd::test::write_tmp("raw_byte.kicad_pcb", "(kicad_pcb (net 1 \"\xff\"))");
    Run r = run({"--input", raw.string(), "--report", "-"});
    CHECK(r.rc == kExitError);
    CHECK(r.out.empty());
    CHECK_THAT(r.err, ContainsSubstring("line 1: invalid UTF-8"));
    auto good = hd::test::write_tmp("byte_project.kicad_pcb", "(kicad_pcb)");
    hd::test::write_tmp("byte_project.kicad_pro", "{\"net_settings\": {\"classes\": [{\"name\": \"\xff\"}]}}");
    Run p = run({"--input", good.string(), "--report", "-"});
    CHECK(p.rc == kExitError);
    CHECK(p.out.empty());
    CHECK_THAT(p.err, ContainsSubstring("invalid UTF-8"));
}

TEST_CASE("cli reads the project next to the board, or the one given", "[cli]") {
    // Two closed loops 0.8 mm apart: no end dangles, so the board is clean without a project too.
    Pcb p;
    auto loop = [&p](double y0, double y1, const char* net) {
        p.segment(0, y0, 10, y0, 0.2, "F.Cu", net).segment(10, y0, 10, y1, 0.2, "F.Cu", net);
        p.segment(10, y1, 0, y1, 0.2, "F.Cu", net).segment(0, y1, 0, y0, 0.2, "F.Cu", net);
    };
    loop(-3, 0, "GND");
    loop(1, 4, "+5V");
    auto in = hd::test::write_tmp("proj_board.kicad_pcb", p.str());
    auto pro = hd::test::write_tmp("proj_board.kicad_pro",
                                   R"({"net_settings": {"classes": [{"name": "Default", "clearance": 0.2}, {"name": "HV", "clearance": 1.0}],
                                       "netclass_patterns": [{"netclass": "HV", "pattern": "+5*"}]}})");
    Run r = run({"--input", in.string(), "-v"});
    CHECK(r.rc == kExitViolations);
    CHECK_THAT(r.err, ContainsSubstring("note: rules from"));
    // the command line overrides the project
    CHECK(run({"--input", in.string(), "--netclass", "HV=100"}).rc == kExitClean);
    // --no-project ignores it
    CHECK(run({"--input", in.string(), "--no-project"}).rc == kExitClean);
    // an explicit project
    auto other = hd::test::write_tmp("other.kicad_pro", R"({"net_settings": {"classes": [{"name": "Default", "clearance": 0.9}]}})");
    CHECK(run({"--input", in.string(), "--project", other.string()}).rc == kExitViolations);
    // an explicit project that is missing or broken is an error
    Run missing = run({"--input", in.string(), "--project", (hd::test::tmp_dir() / "gone.kicad_pro").string()});
    CHECK(missing.rc == kExitError);
    CHECK_THAT(missing.err, ContainsSubstring("cannot open"));
    auto broken = hd::test::write_tmp("broken.kicad_pro", "{");
    Run bad = run({"--input", in.string(), "--project", broken.string()});
    CHECK(bad.rc == kExitError);
    CHECK_THAT(bad.err, ContainsSubstring("broken.kicad_pro: JSON offset"));
    // a board with no project says so and uses KiCad's default size rules
    auto lone = hd::test::write_tmp("lone.kicad_pcb", p.str());
    Run l = run({"--input", lone.string(), "-v"});
    CHECK_THAT(l.err, ContainsSubstring("no project file"));
    CHECK_THAT(l.err, ContainsSubstring("KiCad's default rules"));
    Pcb small_items;
    small_items.segment(0, 0, 10, 0, 0.15, "F.Cu", "GND").via(5, 5, 0.45, 0.25, "GND");
    auto no_pro = hd::test::write_tmp("no_pro_sizes.kicad_pcb", small_items.str());
    Run np = run({"--input", no_pro.string(), "-v"});
    CHECK(np.rc == kExitViolations);
    CHECK_THAT(np.out, ContainsSubstring("track_width: 1"));
    CHECK_THAT(np.out, ContainsSubstring("via_diameter: 1"));
    CHECK_THAT(np.out, ContainsSubstring("drill_out_of_range: 1"));
    Pcb micro;
    micro.raw(R"((via micro (at 0 0) (size 0.25) (drill 0.1) (layers "F.Cu" "B.Cu") (net 1)))");
    const auto uv = hd::test::write_tmp("no_pro_micro.kicad_pcb", micro.str());
    CHECK_THAT(run({"--input", uv.string(), "--only", "via_diameter"}).out, ContainsSubstring("via_diameter: 1"));
    CHECK_THAT(run({"--input", uv.string(), "--project", other.string(), "--only", "via_diameter"}).out, ContainsSubstring("0 violations"));
    // --no-project keeps HyperDRC defaults (size checks off)
    const auto defaults = run({"--input", no_pro.string(), "--no-project"});
    CHECK(defaults.rc == kExitViolations);
    CHECK_THAT(defaults.out, ContainsSubstring("track_dangling: 1") && ContainsSubstring("via_dangling: 1"));
    CHECK_THAT(defaults.out, !ContainsSubstring("track_width") && !ContainsSubstring("via_diameter"));
    fs::remove(pro);
}

TEST_CASE("cli applies custom rules, and says when it can't", "[cli]") {
    Pcb p;
    p.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND").segment(0, 0.4, 10, 0.4, 0.25, "F.Cu", "+5V");  // gap 0.15 < 0.2
    auto in = write_board("dru_board.kicad_pcb", p.str());
    auto dru = hd::test::tmp_dir() / "dru_board.kicad_dru";
    auto rules = [&](const std::string& text) { hd::test::write_tmp("dru_board.kicad_dru", text); };
    CHECK(run({"--input", in.string()}).rc == kExitViolations);

    // a rule relaxing the clearance between these nets: clean
    rules("(version 1)\n(rule relax (condition \"A.NetName == 'GND' && B.NetName == '+5V'\") (constraint clearance (min 0.1mm)))\n"
          "(rule lengths (constraint length (max 10mm)))\n");
    Run ok = run({"--input", in.string(), "-v"});
    CHECK(ok.rc == kExitClean);
    CHECK_THAT(ok.err, ContainsSubstring("custom rules in dru_board.kicad_dru: 2 applied, 0 not applied, 0 only with constraints"));
    CHECK(run({"--input", in.string(), "--no-custom-rules"}).rc == kExitViolations);

    // Solder mask constraints are applied without leaving the check incomplete.
    for (const std::string mask : {"bridged_mask", "solder_mask_expansion (opt 0.2mm)", "solder_mask_sliver (min 0.1mm)"}) {
        rules("(version 1) (rule mixed (constraint clearance (min 0.1mm)) (constraint " + mask + "))");
        Run ok_mask = run({"--input", in.string(), "--report", "-"});
        CHECK(ok_mask.rc == kExitClean);
        CHECK_THAT(ok_mask.out, ContainsSubstring("\"status\": \"applied\""));
        CHECK_THAT(ok_mask.out, ContainsSubstring("\"complete\": true"));
    }
    // Area conditions on solder mask constraints still fail closed.
    rules("(version 1) (rule relax (constraint clearance (min 0.1mm)))"
          " (rule mask_area (condition \"A.intersectsArea('Z')\") (constraint solder_mask_expansion (opt 0.2mm)))");
    Run area_mask = run({"--input", in.string(), "--report", "-"});
    CHECK(area_mask.rc == kExitIncomplete);
    CHECK_THAT(area_mask.out, ContainsSubstring("\"status\": \"not applied\""));
    CHECK_THAT(area_mask.out, ContainsSubstring("\"complete\": false"));

    // a rule tightening it: the violation names the rule, with the rule's severity
    rules("(version 1)\n(rule tight (severity warning) (constraint clearance (min 0.3mm)))\n");
    Run tight = run({"--input", in.string(), "--report", "-"});
    CHECK(tight.rc == kExitViolations);
    CHECK_THAT(tight.out, ContainsSubstring("\"rule\": \"tight\""));
    CHECK_THAT(tight.out, ContainsSubstring("\"severity\": \"warning\""));
    CHECK_THAT(tight.out, ContainsSubstring("\"required\": 0.300000"));
    CHECK_THAT(tight.out, ContainsSubstring("\"status\": \"applied\""));
    CHECK_THAT(tight.out, ContainsSubstring("\"complete\": true"));

    // a rule HyperDRC can't apply: listed, and the exit code says the board isn't proven clean
    rules("(version 1)\n(rule relax (condition \"A.NetName == 'GND' && B.NetName == '+5V'\") (constraint clearance (min 0.1mm)))\n"
          "(rule areas (condition \"A.inNetChain('bus')\") (constraint clearance (min 1mm)))\n");
    Run part = run({"--input", in.string(), "-v", "--report", "-"});
    CHECK(part.rc == kExitIncomplete);
    CHECK_THAT(part.err, ContainsSubstring("custom rule 'areas' (line 3) not applied: condition uses inNetChain()"));
    CHECK_THAT(part.out, ContainsSubstring("\"status\": \"not applied\""));
    CHECK_THAT(part.out, ContainsSubstring("\"complete\": false"));

    // a disallow rule is enforced: every track is barred
    rules("(version 1)\n(rule ban (constraint disallow track))\n");
    Run ban = run({"--input", in.string(), "--clearance-um", "100", "-v"});
    CHECK(ban.rc == kExitViolations);
    CHECK_THAT(ban.out, ContainsSubstring("2 violations (items_not_allowed: 2)"));
    CHECK_THAT(ban.out, ContainsSubstring("items_not_allowed: barred by rule 'ban'"));
    // The board has no text.
    rules("(version 1)\n(rule ban (constraint disallow text))\n");
    Run txt = run({"--input", in.string(), "--clearance-um", "100", "-v"});
    CHECK(txt.rc == kExitClean);
    CHECK_THAT(txt.err, ContainsSubstring("1 applied, 0 not applied"));

    // A rejected membership condition also disables the independent width rule.
    for (const std::string arg : {"1", "A.Reference", "''", ""}) {
        rules("(version 1)\n(rule good (constraint track_width (min 0.4mm)))\n"
              "(rule test (condition \"A.memberOfGroup(" + arg + ")\") (constraint track_width (min 0.5mm)))\n");
        Run rejected = run({"--input", in.string(), "--clearance-um", "100", "--report", "-", "-v"});
        CHECK(rejected.rc == kExitIncomplete);
        CHECK_THAT(rejected.err, ContainsSubstring("KiCad rejects the file"));
        CHECK_THAT(rejected.out, ContainsSubstring("\"complete\": false"));
    }

    // component classes: applied, unless the project's assignments can't be settled
    rules("(version 1)\n(rule cls (condition \"A.hasComponentClass('x')\") (constraint clearance (min 1mm)))\n");
    CHECK(run({"--input", in.string(), "--clearance-um", "100"}).rc == kExitClean);
    auto cls_pro = hd::test::write_tmp("dru_board.kicad_pro", R"({"board":{"design_settings":{"rule_severities":{"track_dangling":"ignore"}}}, "component_class_settings": {"assignments": [
        {"component_class": "x", "conditions_operator": "ALL", "conditions": {"FOOTPRINT_FIELD": {"primary": "f", "secondary": "v"}}}]}})");
    CHECK(run({"--input", in.string(), "--clearance-um", "100"}).rc == kExitClean);
    hd::test::write_tmp("dru_board.kicad_pro", R"j({"board":{"design_settings":{"rule_severities":{"track_dangling":"ignore"}}}, "component_class_settings": {"assignments": [
        {"component_class": "x", "conditions_operator": "ALL", "conditions": {"CUSTOM": {"primary": "A.fromTo('R1', 'R2')"}}}]}})j");
    Run cls = run({"--input", in.string(), "--clearance-um", "100", "-v"});
    CHECK(cls.rc == kExitIncomplete);
    CHECK_THAT(cls.err, ContainsSubstring("custom rule 'cls' (line 2) not applied: condition uses component classes, and the project's "
                                          "assignment of component class 'x' uses fromTo()"));
    hd::test::write_tmp(cls_pro.filename().string(), hd::test::kIgnoreDanglingProject);

    // a rule file KiCad would reject: no custom rule is applied
    rules("(version 1)\n(rule relax (constraint clearance (min 0.1)))\n(rule other (frob))\n");
    Run bad = run({"--input", in.string(), "-v", "--report", "-"});
    CHECK(bad.rc == kExitViolations);
    CHECK_THAT(bad.err, ContainsSubstring("not applied: KiCad rejects the file (line 2: rule 'relax': missing units for '0.1', and 1 more)"));
    CHECK_THAT(bad.out, ContainsSubstring("\"errors\": [\"line 2"));
    rules("(version 1)\n(rule other (frob))\n");
    Run bad1 = run({"--input", in.string(), "-v", "--clearance-um", "100"});
    CHECK(bad1.rc == kExitIncomplete);
    CHECK_THAT(bad1.err, ContainsSubstring("KiCad rejects the file (line 2: rule 'other': unrecognized item 'frob')"));
    rules("(version 1)\n(rule c (constraint creepage (min 1mm)) (frob))\n");
    CHECK(run({"--input", in.string(), "--clearance-um", "100"}).rc == kExitIncomplete);  // any error: fail closed
    rules("(rule");
    CHECK(run({"--input", in.string(), "--clearance-um", "100"}).rc == kExitIncomplete);

    // creepage: checked, in the physical model or KiCad's; --no-creepage leaves its rules not
    // applied, so the board isn't proven clean
    rules("(version 1)\n(rule hv (condition \"A.NetName == 'GND' || B.NetName == 'GND'\") (constraint creepage (min 1mm)))\n");
    Run cr = run({"--input", in.string(), "--clearance-um", "100", "--report", "-"});
    CHECK(cr.rc == kExitViolations);
    CHECK_THAT(cr.out, ContainsSubstring("\"type\": \"creepage\""));
    CHECK_THAT(cr.out, ContainsSubstring("\"actual\": 0.150000"));
    CHECK(run({"--input", in.string(), "--clearance-um", "100", "--creepage-kicad"}).rc == kExitViolations);
    Run nc = run({"--input", in.string(), "--clearance-um", "100", "--no-creepage", "-v", "--report", "-"});
    CHECK(nc.rc == kExitIncomplete);
    CHECK_THAT(nc.err, ContainsSubstring("custom rule 'hv' (line 2) not applied: creepage is not checked (--no-creepage)"));
    CHECK_THAT(nc.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(run({"--help"}).out, ContainsSubstring("--creepage-kicad"));

    // A physical rule can use an area condition. An unsupported selector
    // must still prevent a clean report.
    rules("(version 1)\n(rule p (condition \"A.intersectsArea('A')\") (constraint physical_clearance (min 1mm)))\n");
    Run supported = run({"--input", in.string(), "--clearance-um", "100", "-v", "--report", "-"});
    CHECK(supported.rc == 0);
    CHECK_THAT(supported.out, ContainsSubstring("\"complete\": true"));
    rules("(version 1)\n(rule p (condition \"A.intersectsArea('A') && A.inNetChain('bus')\") (constraint physical_clearance (min 1mm)))\n");
    Run area = run({"--input", in.string(), "--clearance-um", "100", "-v", "--report", "-"});
    CHECK(area.rc == kExitIncomplete);
    CHECK_THAT(area.err, ContainsSubstring("custom rule 'p' (line 2) not applied: condition uses inNetChain()"));
    CHECK_THAT(area.out, ContainsSubstring("\"complete\": false"));

    rules("(version 1)\n(rule p (condition \"A.intersectsArea('cut')\") (constraint physical_clearance (min 1mm)))\n");
    Run distance = run({"--input", in.string(), "--clearance-um", "100", "-v", "--report", "-"});
    CHECK(distance.rc == kExitClean);
    CHECK_THAT(distance.err, ContainsSubstring("1 applied, 0 not applied, 0 only with constraints"));
    CHECK_THAT(distance.out, ContainsSubstring("\"status\": \"applied\""));
    CHECK_THAT(distance.out, ContainsSubstring("\"complete\": true"));
    // an unreadable rule file is an error
    fs::remove(dru);
    fs::create_directory(dru);
    Run dir = run({"--input", in.string()});
    CHECK(dir.rc == kExitError);
    CHECK_THAT(dir.err, ContainsSubstring("cannot read"));
    fs::remove(dru);
    CHECK(run({"--input", in.string(), "--no-custom-rules"}).rc == kExitViolations);
}

TEST_CASE("cli lists the limits of differential pair checks", "[cli][diffpair]") {
    Pcb board(false);
    board.segment(0, 0, 5, 0, 0.2, "F.Cu", "D+").segment(0, 1, 5, 1, 0.2, "F.Cu", "D-");
    const auto path = write_board("diff_limits.kicad_pcb", board.str());
    hd::test::write_tmp("diff_limits.kicad_dru", "(version 1)(rule length (constraint diff_pair_uncoupled (max 3mm)))");
    const auto length = run({"--input", path.string(), "-v"});
    CHECK(length.rc == kExitClean);
    board.raw("(gr_line (start 0 0.5) (end 4 0.5) (layer F.Cu) (width 0.1))");
    write_board("diff_limits.kicad_pcb", board.str());
    // The line blocks coupling. With an unread shape the gap cannot be decided.
    const auto line = run({"--input", path.string(), "-v", "--report", "-"});
    CHECK(line.rc == kExitViolations);
    CHECK_THAT(line.out, ContainsSubstring("\"complete\": true"));
    CHECK_THAT(line.out, ContainsSubstring("\"type\": \"diff_pair_uncoupled_length_too_long\""));
    Pcb gap(false);
    gap.segment(0, 0, 5, 0, 0.2, "F.Cu", "D+").segment(0, 1, 5, 1, 0.2, "F.Cu", "D-");
    gap.raw("(gr_rect (start 1 0.4) (end 3 0.6) (layer F.Cu) (fill))");
    write_board("diff_limits.kicad_pcb", gap.str());
    const auto blocked = run({"--input", path.string(), "-v"});
    CHECK(blocked.rc == kExitIncomplete);
    CHECK_THAT(blocked.err, ContainsSubstring("diff_pair_uncoupled not fully checked"));
    hd::test::write_tmp("diff_limits.kicad_dru", "(version 1)(rule gap (constraint diff_pair_gap (max 0.6mm)))");
    CHECK_THAT(run({"--input", path.string(), "-v"}).err, ContainsSubstring("can block a gap"));
    Pcb far(false);
    far.segment(1001, 0, 1005, 0, 0.2, "F.Cu", "D+").segment(1001, 1, 1005, 1, 0.2, "F.Cu", "D-");
    write_board("diff_limits.kicad_pcb", far.str());
    CHECK_THAT(run({"--input", path.string(), "-v"}).err, ContainsSubstring("coordinate outside the integer range"));
}

TEST_CASE("cli: KiCad's creepage model is not fully checked where an arc meets a curved edge", "[cli][review]") {
    // An arc track and a track of another net with a round NPTH hole between them: a path must
    // go round the hole. KiCad joins an arc to such a wall its own way (testing the arc against
    // its own end caps), which --creepage-kicad doesn't reproduce, so it finds nothing here and
    // must not say clean. The physical model finds the 4.95 mm path (kicad-cli finds nothing).
    auto board = [](bool hole) {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30);
        if (hole)
            p.raw("(footprint \"L:H1\" (layer \"F.Cu\") (uuid \"fp-h1\") (at 20 15) (pad \"\" np_thru_hole circle (at 0 0)"
                  " (size 3 3) (drill 3) (layers \"*.Cu\" \"*.Mask\") (uuid \"pad-h1\")))");
        p.arc(17.5, 14.2, 17.3, 15, 17.5, 15.8, 0.25, "F.Cu", "A");
        p.segment(22.5, 14.2, 22.5, 15.8, 0.25, "F.Cu", "B");
        return p.str();
    };
    auto in = write_board("creep_arc_hole.kicad_pcb", board(true));
    hd::test::write_tmp("creep_arc_hole.kicad_dru", "(version 1)\n(rule all (constraint creepage (min 6mm)))\n");
    Run kicad = run({"--input", in.string(), "-v", "--creepage-kicad"});
    CHECK(kicad.rc == kExitIncomplete);
    CHECK_THAT(kicad.err, ContainsSubstring("creepage not fully checked: 1 arc(s) within reach of a curved board edge or hole"));
    // An independent width violation takes precedence in the exit code.
    Run both = run({"--input", in.string(), "--creepage-kicad", "--min-track-width-um", "300", "--report", "-", "--timing"});
    CHECK(both.rc == kExitViolations);
    CHECK_THAT(both.out, ContainsSubstring("\"units\": \"mm\",\n  \"complete\": false"));
    Run physical = run({"--input", in.string(), "-v"});
    CHECK(physical.rc == kExitViolations);
    CHECK_THAT(physical.err, !ContainsSubstring("arc(s) within reach"));
    // Without the hole there is no curved wall: no note.
    auto open = write_board("creep_arc_open.kicad_pcb", board(false));
    hd::test::write_tmp("creep_arc_open.kicad_dru", "(version 1)\n(rule all (constraint creepage (min 6mm)))\n");
    Run plain = run({"--input", open.string(), "-v", "--creepage-kicad", "--report", "-"});
    CHECK(plain.rc == kExitViolations);
    CHECK_THAT(plain.out, ContainsSubstring("\"units\": \"mm\",\n  \"complete\": true"));
    CHECK_THAT(plain.err, !ContainsSubstring("arc(s) within reach"));
}

TEST_CASE("cli: assertions, and an assertion that isn't fully checked", "[cli]") {
    Pcb p(false);
    p.edge_rect(0, 0, 40, 30).segment(5, 5, 9, 5, 0.2, "F.Cu", "A", "t");
    auto in = write_board("assert_board.kicad_pcb", p.str());
    auto rules = [&](const std::string& condition, const std::string& test) {
        hd::test::write_tmp("assert_board.kicad_dru", "(version 1)\n(rule wide " + condition + " (constraint assertion \"" + test + "\"))\n");
        return run({"--input", in.string(), "-v", "--report", (hd::test::tmp_dir() / "assert_board.json").string()});
    };
    auto report = [] { return hd::test::read_file(hd::test::tmp_dir() / "assert_board.json"); };
    const std::string tracks = "(condition \"A.Type == 'Track'\")";
    CHECK(rules(tracks, "A.Width >= 0.2mm").rc == kExitClean);
    CHECK_THAT(report(), ContainsSubstring("\"complete\": true") && ContainsSubstring("\"status\": \"applied\""));
    Run bad = rules(tracks, "A.Width >= 0.3mm");
    CHECK(bad.rc == kExitViolations);
    CHECK_THAT(bad.out, ContainsSubstring("assertion_failure: rule 'wide' asserts A.Width >= 0.3mm on F.Cu at (5.000, 5.000) mm: track A"));
    CHECK_THAT(report(), ContainsSubstring("\"rule\": \"wide\""));
    // Without a condition the rule is also about text, which isn't read: not clean.
    Run part = rules("", "A.Width >= 0.2mm");
    CHECK(part.rc == kExitIncomplete);
    CHECK_THAT(part.err, ContainsSubstring("custom rule 'wide' (line 2) not fully checked: the assertion can fail on items"));
    CHECK_THAT(report(), ContainsSubstring("\"complete\": false") && ContainsSubstring("\"status\": \"partly applied\", \"why\": [\"the assertion"));
    CHECK(rules(tracks, "A.Bogus == 1").rc == kExitIncomplete);
    CHECK_THAT(report(), ContainsSubstring("\"status\": \"not applied\""));

    p.raw("(gr_line (start 2 3) (end 3 4) (layer Eco1.User) (solder_mask_margin 0.1))");
    write_board("assert_board.kicad_pcb", p.str());
    CHECK(rules("(condition \"A.Type == 'Graphic' && A.Layer == 'Eco1.User'\")", "1 == 2").rc == kExitIncomplete);
    CHECK_THAT(report(), ContainsSubstring("\"complete\": false") && ContainsSubstring("\"status\": \"partly applied\""));
}

TEST_CASE("cli: a closed loop of four graphics has one net-tie outline", "[cli]") {
    // A pad inside a box that four lines of a net-tie footprint make together.
    auto board = [](const char* groups) {
        std::string f = std::string("(footprint \"L:NT\" (layer \"F.Cu\") (uuid \"fp\") (at 10 10) (net_tie_pad_groups ") + groups + ")";
        for (const char* x : {"0", "8"})
            f += std::string(" (pad \"") + (*x == '0' ? "1" : "2") + "\" smd rect (at " + x + " 0) (size 0.5 0.5) (layers \"F.Cu\") (net \"A\"))";
        for (const char* l : {"(start -2 -2) (end 2 -2)", "(start 2 -2) (end 2 2)", "(start 2 2) (end -2 2)", "(start -2 2) (end -2 -2)"})
            f += std::string(" (fp_line ") + l + " (stroke (width 0.2)) (layer \"F.Cu\"))";
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).raw(f + ")");
        return p.str();
    };
    auto in = write_board("net_tie_box.kicad_pcb", board("\"1\""));
    Run r = run({"--input", in.string(), "-v"});
    CHECK(r.rc == 0);  // only pad 1 lies within the outer contour
    CHECK(r.err.find("net-tie pad groups not fully checked") == std::string::npos);
    in = hd::test::write_tmp("net_tie_box.kicad_pcb", board("\"\""));  // no net tie
    CHECK(run({"--input", in.string(), "-v"}).rc == 0);
}

TEST_CASE("cli: groove paths and incomplete creepage searches on the compared boards", "[cli][groove]") {
    auto check = [](const char* name, bool groove, const char* warning = nullptr) {
        CAPTURE(name);
        const auto board = fs::path(HD_TEST_KICAD) / (std::string(name) + ".kicad_pcb");
        const Run r = run({"--input", board.string(), groove ? "--creepage-kicad-groove" : "--creepage-kicad", "--report", "-"});
        CHECK(r.rc == kExitViolations);
        if (warning) {
            CHECK_THAT(r.out, ContainsSubstring("\"units\": \"mm\",\n  \"complete\": false"));
            CHECK_THAT(r.out, ContainsSubstring(std::string("creepage not fully checked: ") + warning));
        } else {
            CHECK_THAT(r.out, ContainsSubstring("\"units\": \"mm\",\n  \"complete\": true"));
            CHECK_THAT(r.out, !ContainsSubstring("creepage not fully checked"));
        }
        return r.out;
    };
    CHECK_THAT(check("creep_groove_arcs", true), ContainsSubstring("\"creepage\": 6"));
    const auto walls = check("creep_groove_walls", true);
    CHECK_THAT(walls, ContainsSubstring("\"actual\": 6.1754"));
    CHECK_THAT(walls, ContainsSubstring("\"actual\": 7.7613"));  // The nearer side of P4 wins.
    CHECK_THAT(check("creep_unflashed_hole", true), ContainsSubstring("\"type\": \"creepage\", \"severity\": \"error\", \"actual\": 0.000000"));
    CHECK_THAT(check("creep_bored_box", true), ContainsSubstring("\"actual\": 1.393248"));
    CHECK_THAT(check("creep_groove_arc_wall", true), ContainsSubstring("\"actual\": 7.426977"));
    CHECK_THAT(check("creep_groove_guard", true), ContainsSubstring("\"actual\": 1.800000"));
    // A direct finding still takes precedence over the incomplete search in the exit code.
    CHECK_THAT(check("creep_groove_open", true, "the board outline is not closed"), ContainsSubstring("\"actual\": 1.000000"));
    CHECK_THAT(check("creep_groove_round", true, "the groove width check does not support rectangles with round corners"), ContainsSubstring("\"actual\": 1.000000"));
    CHECK_THAT(check("creep_arc_hole", false), ContainsSubstring("\"actual\": 1.800000"));
    CHECK_THAT(check("creep_outline_overlap", false, "1 board outline or cutout overlap(s) cannot be modelled fully"), ContainsSubstring("\"actual\": 1.000000"));
    CHECK_THAT(check("creep_panel_outside", false), ContainsSubstring("\"actual\": 1.000000"));
    CHECK_THAT(check("creep_copper_text", false), ContainsSubstring("\"actual\": 1.000000"));
}

TEST_CASE("cli: a minimum groove width in the project", "[cli][groove]") {
    // A 30 um cutout between two tracks 2.4 mm apart: 2.2 mm straight across it, 2.94 round its end.
    auto write = [](const char* mm, const char* outline = "") {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).raw("(gr_rect (start 10.985 10) (end 11.015 14) (layer \"Edge.Cuts\"))").raw(outline);
        p.segment(10, 11, 10, 13, 0.2, "F.Cu", "A").segment(12.4, 11, 12.4, 13, 0.2, "F.Cu", "B");
        hd::test::write_tmp("narrow.kicad_pro", std::string(R"({"board": {"design_settings": {
            "rule_severities": {"track_dangling": "ignore"}, "rules": {"min_groove_width": )") + mm + "}}}}");
        return hd::test::write_tmp("narrow.kicad_pcb", p.str());
    };
    auto rule = [](const char* mm) { hd::test::write_tmp("narrow.kicad_dru", std::string("(version 1)\n(rule c (constraint creepage (min ") + mm + "mm)))\n"); };
    rule("2.5");
    auto in = write("0.1");
    // The flag chooses KiCad's model and uses the width.
    Run r = run({"--input", in.string(), "-v", "--creepage-kicad-groove"});
    CHECK(r.rc == kExitViolations);
    CHECK_THAT(r.out, ContainsSubstring("creepage: 2.200 mm < 2.500 mm"));
    CHECK_THAT(r.err, !ContainsSubstring("groove"));
    // KiCad's model without it: as KiCad is delivered, which does not use the width.
    r = run({"--input", in.string(), "-v", "--creepage-kicad"});
    CHECK(r.rc == kExitClean);
    CHECK_THAT(r.err, ContainsSubstring("the project's minimum groove width is not used"));
    // The physical model uses the project width, including an explicit zero override.
    r = run({"--input", in.string(), "-v", "--report", "-"});
    CHECK(r.rc == kExitViolations);
    CHECK_THAT(r.err, !ContainsSubstring("creepage not fully checked"));
    CHECK_THAT(r.out, ContainsSubstring("\"complete\": true"));
    CHECK(run({"--input", in.string(), "--creepage-groove-um", "0"}).rc == kExitClean);
    CHECK(run({"--input", in.string(), "--creepage-groove-um", "30"}).rc == kExitClean);
    CHECK(run({"--input", in.string(), "--creepage-groove-um", "30.001"}).rc == kExitViolations);
    // The 30 um gap at equality is open to KiCad's path, but closed to the physical path.
    // A partial check without a finding exits with kExitIncomplete. Check both neighbours.
    for (const auto& [width, kicad, physical] : {
             std::tuple{"0.029999", kExitIncomplete, kExitIncomplete},
             std::tuple{"0.030000", kExitViolations, kExitIncomplete},
             std::tuple{"0.030001", kExitViolations, kExitViolations}}) {
        CAPTURE(width);
        in = write(width);
        CHECK(run({"--input", in.string(), "--only", "creepage", "--creepage-kicad-groove"}).rc == kicad);
        CHECK(run({"--input", in.string(), "--only", "creepage"}).rc == physical);
    }
    // A width for which KiCad's programs do not agree: the shorter distance, and a note.
    in = write("0.05");
    r = run({"--input", in.string(), "-v", "--creepage-kicad-groove", "--report", "-"});
    CHECK(r.rc == kExitViolations);
    CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(r.err, ContainsSubstring("creepage not fully checked: for 1 pair(s) of nets KiCad's Linux and macOS programs"));
    r = run({"--input", in.string(), "--skip", "creepage", "--creepage-kicad-groove", "-v"});
    CHECK(r.rc == kExitIncomplete);
    CHECK_THAT(r.err, !ContainsSubstring("groove"));
    // An outline for which the width is not used.
    rule("1.5");
    in = write("0.1", "(gr_line (start 50 0) (end 60 0) (layer \"Edge.Cuts\"))");
    r = run({"--input", in.string(), "-v", "--creepage-kicad-groove", "--report", "-"});
    CHECK(r.rc == kExitViolations);  // invalid_outline is reported alongside the incomplete creepage check
    CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(r.err, ContainsSubstring("creepage not fully checked: the board outline is not closed"));
    CHECK(run({"--input", in.string(), "--skip", "invalid_outline", "--creepage-kicad-groove"}).rc == kExitIncomplete);
    CHECK(run({"--input", in.string(), "--skip", "invalid_outline"}).rc == kExitIncomplete);
    // No note without a width, without a creepage rule, or with creepage off.
    in = write("0");
    CHECK(run({"--input", in.string(), "--creepage-kicad-groove"}).rc == kExitClean);
    CHECK_THAT(run({"--input", in.string(), "-v"}).err, !ContainsSubstring("groove"));
    in = write("0.1");
    hd::test::write_tmp("narrow.kicad_dru", "(version 1)\n(rule c (constraint clearance (min 0.1mm)))\n");
    CHECK_THAT(run({"--input", in.string(), "-v"}).err, !ContainsSubstring("groove"));
    const auto help = run({"--help"}).out;
    CHECK_THAT(help, ContainsSubstring("--creepage-kicad-groove"));
    CHECK_THAT(help, ContainsSubstring("KiCad squares the width in 32 bits."));
}

TEST_CASE("cli: IEC 60664-1 pollution degrees set the exact threshold", "[cli][groove]") {
    hd::test::write_tmp("degree.kicad_pro", hd::test::kIgnoreDanglingProject);
    hd::test::write_tmp("degree.kicad_dru", "(version 1)\n(rule c (constraint creepage (min 4.5mm)))\n");
    for (const auto& [degree, width] : {std::pair{"1", 250000}, {"2", 1000000}, {"3", 1500000}}) {
        for (int delta : {-1, 0, 1}) {
            CAPTURE(degree, delta);
            Pcb p(false);
            p.edge_rect(0, 0, 30, 30);
            std::ostringstream slot;
            slot << "(gr_rect (start 10 5) (end " << std::fixed << std::setprecision(6)
                 << 10 + (width + delta) / 1e6 << " 19) (layer \"Edge.Cuts\"))";
            p.raw(slot.str());
            p.segment(8, 11, 8, 13, 0.2, "F.Cu", "A").segment(12.5, 11, 12.5, 13, 0.2, "F.Cu", "B");
            const auto in = hd::test::write_tmp("degree.kicad_pcb", p.str());
            const Run r = run({"--input", in.string(), "--pollution-degree", degree});
            CHECK(r.rc == (delta < 0 ? kExitViolations : kExitClean));
            if (delta < 0) CHECK_THAT(r.out, ContainsSubstring("creepage: 4.300 mm < 4.500 mm"));
        }
    }
}

TEST_CASE("cli: reject ambiguous or invalid physical groove settings", "[cli][groove]") {
    const std::string width = "--creepage-groove-um", degree = "--pollution-degree";
    for (const auto& flag : {width, degree}) {
        CHECK_THAT(run({"--help"}).out, ContainsSubstring(flag));
        CHECK(run({"--input", "x", flag}).rc == kExitUsage);
        for (const char* bad : {"-1", "nan", "inf", "1mm", "1000001", ""})
            CHECK(run({"--input", "x", flag, bad}).rc == kExitUsage);
        for (const auto& other : {width, degree})
            CHECK(run({"--input", "x", flag, "1", other, "2"}).rc == kExitUsage);
        for (const char* mode : {"--no-creepage", "--creepage-kicad", "--creepage-kicad-groove"}) {
            CHECK(run({"--input", "x", mode, flag, "1"}).rc == kExitUsage);
            CHECK(run({"--input", "x", flag, "1", mode}).rc == kExitUsage);
        }
    }
    for (const char* bad : {"0", "4", "2.0", "1.5", "01"})
        CHECK(run({"--input", "x", degree, bad}).rc == kExitUsage);
}

TEST_CASE("cli: overlapping curved walls cannot give a clean two-sided check", "[cli][creepage]") {
    Pcb p(false);
    p.edge_rect(0, 0, 40, 40);
    p.raw(R"((gr_circle (center 18 20) (end 22 20) (layer "Edge.Cuts"))
             (gr_circle (center 22 20) (end 26 20) (layer "Edge.Cuts")))");
    p.segment(12, 19, 12, 21, 0.2, "F.Cu", "A").segment(28, 19, 28, 21, 0.2, "B.Cu", "B");
    const auto in = hd::test::write_tmp("curved_walls.kicad_pcb", p.str());
    hd::test::write_tmp("curved_walls.kicad_pro", hd::test::kIgnoreDanglingProject);
    hd::test::write_tmp("curved_walls.kicad_dru", "(version 1) (rule cr (constraint creepage (min 16mm)))");
    const Run r = run({"--input", in.string(), "--skip", "invalid_outline", "-v", "--report", "-"});
    CHECK(r.rc == kExitIncomplete);
    CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(r.err, ContainsSubstring("board outline or cutout overlap"));
}

TEST_CASE("cli: malformed board outlines fail closed in creepage", "[cli][creepage]") {
    hd::test::Pcb p(false);
    p.edge_rect(0, 0, 40, 40);
    p.edge_rect(15, -5, 25, 25);  // crosses the outer outline
    p.segment(8, 10, 8, 12, 0.5, "F.Cu", "A").segment(32, 10, 32, 12, 0.5, "F.Cu", "B");
    auto in = hd::test::write_tmp("creep_malformed.kicad_pcb", p.str());
    hd::test::write_tmp("creep_malformed.kicad_pro", hd::test::kIgnoreDanglingProject);
    hd::test::write_tmp("creep_malformed.kicad_dru", "(version 1)\n(rule cr (constraint creepage (min 10mm)))\n");
    Run r = run({"--input", in.string(), "-v", "--report", "-"});
    CHECK(r.rc == kExitViolations);  // invalid_outline is reported alongside the incomplete creepage check
    CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(r.err, ContainsSubstring("creepage not fully checked:"));
    CHECK_THAT(r.err, ContainsSubstring("board outline or cutout overlap"));
    CHECK(run({"--input", in.string(), "--skip", "invalid_outline"}).rc == kExitIncomplete);
}

TEST_CASE("cli: only unread copper items make the creepage check incomplete", "[cli][review]") {
    // Two pads 9 mm apart with a floating copper line between them, drawn in a footprint:
    // the physical path crosses that line and reports a creepage violation, while KiCad's model
    // excludes footprint drawings and stays clean. Neither reports "creepage not fully checked".
    auto board = [](bool graphic) {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30);
        for (auto [ref, x, net] : {std::tuple<const char*, double, const char*>{"P1", 10, "HV"}, {"P2", 20, "LV"}}) {
            std::ostringstream o;
            o << "(footprint \"L:" << ref << "\" (layer \"F.Cu\") (uuid \"fp-" << ref << "\") (at " << x << " 15) (pad \"1\" smd rect (at 0 0)"
              << " (size 1 1) (layers \"F.Cu\") (net \"" << net << "\") (uuid \"pad-" << ref << "\")))";
            p.raw(o.str());
        }
        if (graphic)
            p.raw("(footprint \"L:G\" (layer \"F.Cu\") (uuid \"fp-g\") (at 15 15) (fp_line (start -3.5 0) (end 3.5 0) (stroke (width 0.2))"
                  " (layer \"F.Cu\") (uuid \"line\")))");
        return p.str();
    };
    const std::string hv = "(version 1)\n(rule hv (condition \"A.NetName == 'HV'\") (constraint creepage (min 6mm)))\n";
    auto in = hd::test::write_tmp("creep_unread.kicad_pcb", board(true));
    hd::test::write_tmp("creep_unread.kicad_dru", hv);
    const Run physical = run({"--input", in.string(), "--no-project", "-v"});
    CHECK(physical.rc == kExitViolations);
    CHECK_THAT(physical.err, !ContainsSubstring("creepage not fully checked"));
    const Run kicad = run({"--input", in.string(), "--no-project", "-v", "--creepage-kicad"});
    CHECK(kicad.rc == kExitClean);
    CHECK_THAT(kicad.err, !ContainsSubstring("creepage not fully checked"));
    // No creepage note when creepage isn't asked for: no creepage rule, one that asks nothing, or
    // one that is not applied. The clearance check includes this graphic.
    hd::test::write_tmp("creep_unread.kicad_dru", "(version 1)\n(rule c (constraint clearance (min 0.1mm)))\n");
    Run none = run({"--input", in.string(), "--no-project", "-v"});
    CHECK(none.rc == kExitClean);
    CHECK_THAT(none.err, !ContainsSubstring("footprint graphics on copper layers not checked yet"));
    CHECK_THAT(none.err, !ContainsSubstring("creepage not fully checked"));
    hd::test::write_tmp("creep_unread.kicad_dru", "(version 1)\n(rule z (constraint creepage (min 0mm)))\n(rule m (constraint creepage (max 9mm)))\n");
    Run nothing = run({"--input", in.string(), "--no-project", "-v"});
    CHECK(nothing.rc == kExitClean);
    CHECK_THAT(nothing.err, !ContainsSubstring("creepage not fully checked"));
    hd::test::write_tmp("creep_unread.kicad_dru", hv);
    Run off = run({"--input", in.string(), "--no-project", "-v", "--no-creepage"});
    CHECK(off.rc == kExitIncomplete);  // the rule is not applied: said on its own
    CHECK_THAT(off.err, !ContainsSubstring("creepage not fully checked"));
    Run no_rules = run({"--input", in.string(), "--no-project", "--no-custom-rules", "-v"});
    CHECK(no_rules.rc == kExitClean);
    CHECK_THAT(no_rules.err, !ContainsSubstring("creepage not fully checked"));
    // Clean on a board whose copper is all read.
    auto clean = hd::test::write_tmp("creep_read.kicad_pcb", board(false));
    hd::test::write_tmp("creep_read.kicad_dru", hv);
    CHECK(run({"--input", clean.string(), "--no-project"}).rc == kExitClean);
    // Unsupported text and graphics keep the check incomplete.
    for (const auto* item : {
             R"((gr_text "I" (at 15 15) (layer F.Cu knockout) (uuid "txt")))",
             R"((gr_rect (start 13 14) (end 17 16) (stroke (width 0.2)) (fill) (layer F.Cu) (uuid "bad")))"}) {
        auto unread = board(false);
        unread.insert(unread.rfind(')'), item);
        hd::test::write_tmp("creep_read.kicad_pcb", unread);
        for (const auto* option : {"--creepage-kicad", "--all-track-errors"}) {
            const Run result = run({"--input", clean.string(), "--no-project", "-v", option});
            CHECK(result.rc == kExitIncomplete);
            CHECK_THAT(result.err, ContainsSubstring("creepage not fully checked: 1 graphics or text item(s)"));
        }
    }
    // A stroke label can shorten the physical creepage path.
    auto label = board(false);
    label.insert(label.rfind(')'), R"((gr_text "I" (at 15 15) (layer F.Cu)))");
    hd::test::write_tmp("creep_read.kicad_pcb", label);
    const Run text = run({"--input", clean.string(), "--no-project", "-v"});
    CHECK(text.rc == kExitViolations);
    CHECK_THAT(text.err, !ContainsSubstring("creepage not fully checked: 1 graphics or text item(s)"));
}

TEST_CASE("cli protects the netlist and other inputs from both report paths", "[cli]") {
    const auto board = hd::test::write_tmp("cli_alias.kicad_pcb", Pcb().str());
    const auto project = hd::test::write_tmp("cli_alias.kicad_pro", "{}");
    const auto rules = hd::test::write_tmp("cli_alias.kicad_dru", "(version 1)\r\n");
    const auto net = hd::test::write_tmp("cli_alias.net", "(export (components) (nets))\r\n");
    const auto report = hd::test::tmp_dir() / "cli_alias.json";
    const fs::path tmp = report.string() + ".hyperdrc-tmp";
    fs::remove(report);
    fs::remove(tmp);
    auto reject = [&](const fs::path& input, const fs::path& output, const fs::path& netlist) {
        const auto bytes = hd::test::read_file(input);
        REQUIRE_FALSE(bytes.empty());
        const Run r = run({"--input", board.string(), "--netlist", netlist.string(), "--report", output.string()});
        CHECK(r.rc == kExitUsage);
        CHECK_THAT(r.err, ContainsSubstring(input == net ? "netlist" : "input file"));
        CHECK(hd::test::read_file(input) == bytes);
    };
    auto preserve_tmp = [&](const fs::path& input, const fs::path& netlist) {
        const auto bytes = hd::test::read_file(input);
        REQUIRE_FALSE(bytes.empty());
        const Run r = run({"--input", board.string(), "--netlist", netlist.string(), "--report", report.string()});
        CHECK(r.rc == kExitClean);
        CHECK(fs::exists(report));
        CHECK(hd::test::read_file(input) == bytes);
        fs::remove(report);
    };
    reject(net, net.parent_path() / "." / net.filename(), net);
    for (const auto& input : {net, board, project, rules}) {
        fs::create_hard_link(input, report);
        reject(input, report, net);
        CHECK(fs::equivalent(input, report));
        fs::remove(report);
        CHECK_FALSE(fs::exists(report));
        // Exclusive temp files (<report>.hyperdrc-tmp-<pid>-<seq>) leave an existing .hyperdrc-tmp alias untouched.
        fs::create_hard_link(input, tmp);
        preserve_tmp(input, net);
        CHECK(fs::equivalent(input, tmp));
        fs::remove(tmp);
    }
    hd::test::write_tmp(tmp.filename().string(), hd::test::read_file(net));
    preserve_tmp(tmp, tmp.parent_path() / "." / tmp.filename());
    fs::remove(tmp);
#ifndef _WIN32
    fs::create_symlink(fs::absolute(net), report);
    reject(net, report, net);
    CHECK(fs::is_symlink(report));
    fs::remove(report);
    fs::create_symlink(fs::absolute(net), tmp);
    preserve_tmp(net, net);
    CHECK(fs::is_symlink(tmp));
    fs::remove(tmp);
#endif
    CHECK(run({"--input", board.string(), "--netlist", net.string(), "--report", report.string()}).rc == kExitClean);
    CHECK(fs::exists(report));
    CHECK_FALSE(fs::exists(tmp));
}

TEST_CASE("cli --netlist runs the schematic parity checks", "[cli]") {
    const std::string head = "(kicad_pcb (version 20260206) (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal))\n";
    const std::string fp = "(footprint \"L:R\" (layer \"F.Cu\") (at 5 5)%s (property \"Reference\" \"R1\") (property \"Value\" \"10k\")"
                           " (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net \"/A\")))";
    auto board_with = [&](const std::string& more) {
        return head + std::string(fp).replace(fp.find("%s"), 2, more) + " (gr_rect (start 0 0) (end 20 20) (fill no) (layer \"Edge.Cuts\")))";
    };
    auto net_of = [](const std::string& ref) {
        return "(export (components (comp (ref \"" + ref + "\") (value \"10k\") (footprint \"L:R\")))"
               " (nets (net (code \"1\") (name \"/A\") (node (ref \"" + ref + "\") (pin \"1\")))))";
    };
    const std::string board = hd::test::write_tmp("parity.kicad_pcb", board_with("")).string();
    const std::string same = hd::test::write_tmp("same.net", net_of("R1")).string();
    const std::string other = hd::test::write_tmp("other.net", net_of("R2")).string();

    Run r = run({"--input", board, "--netlist", same, "-v"});
    CHECK(r.rc == kExitClean);
    CHECK_THAT(r.err, ContainsSubstring("note: schematic parity checked against same.net: 1 symbols"));

    r = run({"--input", board, "--netlist", other});
    CHECK(r.rc == kExitViolations);
    CHECK_THAT(r.out, ContainsSubstring("2 violations (extra_footprint: 1, missing_footprint: 1)"));
    CHECK_THAT(r.out, ContainsSubstring("missing_footprint (warning): Missing footprint R2 (10k)\n"));
    CHECK(run({"--input", board}).rc == kExitClean);  // not asked for

    // The error names the file that is wrong.
    const std::string bad = hd::test::write_tmp("bad.net", "(export (components))").string();
    r = run({"--input", board, "--netlist", bad});
    CHECK(r.rc == kExitError);
    CHECK_THAT(r.err, ContainsSubstring("bad.net: line 1: the netlist has no (nets)"));
    CHECK(run({"--input", board, "--netlist", bad + "-missing"}).rc == kExitError);
    r = run({"--input", bad, "--netlist", same});
    CHECK_THAT(r.err, ContainsSubstring("bad.net: line 1: not a KiCad board"));

    r = run({"--input", board, "--netlist", same, "--report", same});
    CHECK(r.rc == kExitUsage);
    CHECK_THAT(r.err, ContainsSubstring("--report must not name the netlist"));
    CHECK(hd::test::read_file(same) == net_of("R1"));

    // A footprint whose pads are not read can't be compared: not clean.
    const std::string scaled = hd::test::write_tmp("scaled.kicad_pcb", board_with(" (transform (translate 5 5) (scale 2 2))")).string();
    r = run({"--input", scaled, "--netlist", same, "-v"});
    CHECK(r.rc == kExitIncomplete);
    CHECK_THAT(r.err, ContainsSubstring("schematic parity not fully checked: the pads of 1 scaled footprint(s)"));
}

TEST_CASE("cli: a pad or a net tie that can't be fully checked keeps the exit code from 0", "[cli][padstack]") {
    auto check = [](const std::string& body, std::vector<std::string> more = {}) {
        Pcb p(false);
        p.raw("(footprint \"T\" (layer \"F.Cu\") (at 10 10) " + body + ")");
        auto in = hd::test::write_tmp("pads_unread.kicad_pcb", p.str());
        more.insert(more.begin(), {"--input", in.string(), "--no-project", "-v"});
        return run(more);
    };
    const std::string pads = "(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\")) (pad \"2\" smd rect (at 3 0) (size 1 1) (layers \"F.Cu\")) "
                             "(net_tie_pad_groups \"1,2\")";
    const Run clean = check(pads);
    CHECK(clean.rc == kExitClean);
    CHECK_THAT(clean.err, !ContainsSubstring("not fully checked"));
    const Run text = check(pads + " (fp_text user \"X\" (at 6 0) (layer \"F.Cu\"))");
    CHECK(text.rc == kExitIncomplete);
    CHECK_THAT(text.err, ContainsSubstring("net-tie pad groups not fully checked: 1 net-tie footprint(s)"));
    const std::string curve = "(pad \"1\" smd custom (at 0 0) (size 1 1) (layers \"F.Cu\") (options (anchor circle)) "
                              "(primitives (gr_curve (pts (xy 0 0) (xy 1 1) (xy 2 1) (xy 2 0)) (width 0.1))))";
    const Run pad = check(curve);
    CHECK(pad.rc == kExitIncomplete);
    CHECK_THAT(pad.err, ContainsSubstring("padstacks not fully checked: 1 pad(s)"));
    // With a finding the exit code is 2, and the note is still there.
    const Run both = check(curve + " (pad \"2\" thru_hole circle (at 5 0) (size 1 1) (drill 0) (layers \"*.Cu\"))");
    CHECK(both.rc == kExitViolations);
    CHECK_THAT(both.out, ContainsSubstring("through_hole_pad_without_hole: 1"));
    CHECK_THAT(both.err, ContainsSubstring("padstacks not fully checked"));
}

TEST_CASE("Custom rules can supply drawing keywords through text variables", "[cli][text]") {
    const auto path = hd::test::write_tmp("cli_drawing_var.kicad_pcb", R"(
         (kicad_pcb (version 20241229)
             (layers (0 "F.Cu" signal) (2 "B.Cu" signal) (35 "F.Fab" user))
             (title_block (title "disallow"))
             (gr_rect (start 0 0) (end 20 20) (layer Edge.Cuts))
             (footprint "Lib:R" (at 10 10) (layer "F.Cu")
               (property "Reference" "R1" (at 0 0) (layer "F.SilkS"))
               (property "Value" "graphic" (at 0 1) (layer "F.Fab") (hide yes))
               (fp_line (start 0 0) (end 1 0) (stroke (width 0.1)) (layer "F.Fab") (uuid "g1")))))");
    hd::test::write_tmp("cli_drawing_var.kicad_pro", R"({"text_variables":{"BAN":"disallow","REST":"allow","TYPE":"graphic"}})");
    auto check = [&](const std::string& type) {
        hd::test::write_tmp("cli_drawing_var.kicad_dru", "(version 1)\n(rule ban (layer F.Fab) (constraint " + type + "))");
        return run({"--input", path.string(), "--report", "-", "-q"});
    };
    for (const std::string syntax : {"disallow graphic", "disallow \"graphic\"", R"(disallow "graphi\143")",
                                      "\n# comment\n disallow\tgraphic", "${BAN} graphic", "dis${REST} \"${TYPE}\"",
                                      "${TITLE} graphic", "disallow ${R1:VALUE}", "dis@{}allow graphic",
                                      "dis${}allow graphic", "dis${DRC_WARNING ignored}allow graphic"}) {
        CAPTURE(syntax);
        const auto r = check(syntax);
        CHECK(r.rc == kExitViolations);
        CHECK_THAT(r.out, ContainsSubstring("items_not_allowed"));
        CHECK_THAT(r.out, ContainsSubstring("g1"));
    }
    for (const std::string syntax : {"Disallow graphic", "\"disallow\" graphic", "${UNKNOWN} graphic"})
        CHECK(check(syntax).rc == kExitIncomplete);
    const auto unsupported = check("${CURRENT_DATE} graphic");
    CHECK(unsupported.rc == kExitIncomplete);
    CHECK_THAT(unsupported.out, ContainsSubstring("custom rule text variables not fully checked"));
}

TEST_CASE("A project variable can override a saved board property with an empty value", "[cli][text]") {
    const auto path = hd::test::write_tmp("cli_saved.kicad_pcb", R"(
        (kicad_pcb (version 20241229)
            (layers (0 "F.Cu" signal) (2 "B.Cu" signal) (35 "F.Fab" user))
            (gr_rect (start -2 -2) (end 5 5) (layer Edge.Cuts))
            (property "TAIL" "allow") (property "KIND" "Graphic")
            (gr_line (start 0 0) (end 1 0) (stroke (width 0.1)) (layer "F.Fab") (uuid "g1"))))");
    hd::test::write_tmp("cli_saved.kicad_dru", R"((version 1)
        (rule ban (layer F.Fab) (condition "A.Type == '${KIND}'") (constraint dis${TAIL} graphic)))");
    for (const auto& value : {"Track", ""}) {
        CAPTURE(value);
        hd::test::write_tmp("cli_saved.kicad_pro", std::string(R"({"text_variables":{"KIND":")") + value + R"("}})");
        CHECK(run({"--input", path.string()}).rc == kExitClean);
        const auto r = run({"--input", path.string(), "--no-project", "--report", "-"});
        CHECK(r.rc == kExitViolations);
        CHECK_THAT(r.out, ContainsSubstring("items_not_allowed"));
    }
}

TEST_CASE("Physical rules request technical graphics and fail closed on text", "[cli][physical]") {
    Pcb p;
    p.raw(R"((gr_line (start 0 0) (end 1 0) (stroke (width 0.1)) (layer "F.Fab") (uuid "g1"))
             (gr_line (start 0 .2) (end 1 .2) (stroke (width 0.1)) (layer "F.Fab") (uuid "g2"))
             (gr_text "note" (at 0 0) (layer "B.Fab")))");
    auto path = hd::test::write_tmp("cli_physical.kicad_pcb", p.str());
    hd::test::write_tmp("cli_physical.kicad_dru", "(version 1) (rule fab (layer F.Fab) (constraint physical_clearance (min 0.2mm)))");
    Run r = run({"--input", path.string(), "--report", "-"});
    REQUIRE(r.rc == 2);
    CHECK_THAT(r.out, ContainsSubstring("F.Fab"));
    CHECK_THAT(r.out, ContainsSubstring("g2"));
    hd::test::write_tmp("cli_physical.kicad_dru", "(version 1) (rule fab (layer B.Fab) (constraint physical_clearance (min 0.2mm)))");
    Run t = run({"--input", path.string(), "--report", "-"});
    CHECK(t.rc == 3);
    CHECK_THAT(t.out, ContainsSubstring("physical clearance not fully checked"));
}

TEST_CASE("cli: machining on a pad or via with no nearby copper is fully checked", "[cli]") {
    for (const std::string field : {"backdrill (size 1) (layers F.Cu B.Cu)", "tertiary_drill (size 1) (layers B.Cu F.Cu)",
                                    "front_post_machining counterbore (size 1) (depth 0.2)",
                                    "back_post_machining countersink (size 1) (angle 90)"}) {
        for (bool via : {false, true}) {
            Pcb p;
            if (via)
                p.raw("(via (at 1 2) (size 1) (drill 0.5) (layers F.Cu B.Cu) (" + field + "))");
            else
                p.raw("(footprint F (layer F.Cu) (at 0 0) (pad 1 thru_hole circle (size 1 1) (drill 0.5) (layers *.Cu) (" + field + ")))");
            const auto path = hd::test::write_tmp("cli_machining.kicad_pcb", p.str());
            const Run result = run({"--input", path.string(), "--report", "-"});
            CHECK(result.rc == kExitClean);
            CHECK_THAT(result.out, ContainsSubstring("\"complete\": true"));
            CHECK_THAT(result.out, !ContainsSubstring((via ? "via " : "pad ") + field.substr(0, field.find(' ')) + " not fully checked"));
        }
    }
}

TEST_CASE("cli --rules names the custom rules file", "[cli]") {
    auto in = write_board("rules_opt.kicad_pcb", bad_board());  // gap 0.15 < 0.2
    const auto beside = hd::test::write_tmp("rules_opt.kicad_dru", "(version 1)\n(rule ban (constraint disallow track))\n");
    auto other = hd::test::write_tmp("rules_other.kicad_dru", "(version 1)\n(rule relax (constraint clearance (min 0.1mm)))\n");
    // The named file replaces the one next to the board.
    Run r = run({"--input", in.string(), "--rules", other.string(), "-v"});
    CHECK(r.rc == kExitClean);
    CHECK_THAT(r.err, ContainsSubstring("custom rules in rules_other.kicad_dru: 1 applied"));
    CHECK_THAT(r.err, !ContainsSubstring("rules_opt.kicad_dru"));
    // A named file that is missing is an error, not a run without custom rules.
    Run gone = run({"--input", in.string(), "--no-project", "--rules", (hd::test::tmp_dir() / "gone.kicad_dru").string()});
    CHECK(gone.rc == kExitError);
    CHECK_THAT(gone.err, ContainsSubstring("cannot read"));
    // The report may not overwrite a rule file: the named one, or the one next to the board.
    for (const auto& [rep, extra] : {std::pair<fs::path, std::vector<std::string>>{other, {"--rules", other.string()}},
                                     {beside, {}}, {beside, {"--rules", other.string()}}, {beside, {"--no-custom-rules"}}}) {
        const std::string before = hd::test::read_file(rep);
        std::vector<std::string> args{"--input", in.string(), "--no-project", "--report", rep.string()};
        args.insert(args.end(), extra.begin(), extra.end());
        Run same = run(args);
        CHECK(same.rc == kExitUsage);
        CHECK_THAT(same.err, ContainsSubstring("must not name"));
        CHECK(hd::test::read_file(rep) == before);
    }
    fs::remove(beside);
}

TEST_CASE("cli --input - gives the report of the same board in a file", "[cli][stdin]") {
    // Everything but the input's own name and the fields about the run ("seconds").
    auto same_fields = [](const std::string& s) {
        return std::regex_replace(std::regex_replace(s, std::regex("\n  \"source\": [^\n]*"), ""), std::regex("\n  \"seconds\": [^\n]*"), "");
    };
    auto pro = hd::test::write_tmp("stdin_rules.kicad_pro", R"({"net_settings": {"classes": [{"name": "Default", "clearance": 0.3}]}})");
    auto dru = hd::test::write_tmp("stdin_rules.kicad_dru", "(version 1)\n(rule w (constraint track_width (min 0.3mm)))\n");
    std::string crlf = bad_board();
    for (std::size_t at = 0; (at = crlf.find('\n', at)) != std::string::npos; at += 2) crlf.replace(at, 1, "\r\n");
    // Larger than the parallel reader's threshold (4 MB) and than one read, with a line number,
    // a control-Z (the end of a Windows text stream) and UTF-8 in a string on the way.
    Pcb big;
    big.raw("(gr_text \"\x1a \xc2\xb5\" (at 0 0) (layer \"F.SilkS\"))");
    big.raw("(gr_text \"" + std::string(std::size_t{5} << 20, 'x') + "\" (at 0 0) (layer \"F.SilkS\"))");
    big.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND", "a").segment(0, 0.4, 10, 0.4, 0.25, "F.Cu", "+5V", "b");
    int n = 0;
    for (const std::string& text : {bad_board(), crlf, big.str()}) {
        INFO("board " << n);
        auto in = hd::test::write_tmp("stdin_same" + std::to_string(n++) + ".kicad_pcb", text);
        for (const std::vector<std::string>& opts :
             {std::vector<std::string>{"--project", pro.string(), "--rules", dru.string()}, {"--no-project"}, {"--project", pro.string()},
              {"--no-project", "--rules", dru.string(), "--only", "track_width"}}) {
            std::vector<std::string> args{"--threads", "2", "--report", "-", "--input"};
            args.insert(args.end(), opts.begin(), opts.end());
            args.insert(args.begin() + 5, in.string());
            Run file = run(args);
            args[5] = "-";
            Run piped = run_stdin(args, text);
            CHECK(file.rc == kExitViolations);
            CHECK(piped.rc == file.rc);
            CHECK(piped.err == file.err);
            CHECK(same_fields(piped.out) == same_fields(file.out));
            CHECK_THAT(piped.out, ContainsSubstring("\n  \"source\": \"-\","));
        }
    }
}

TEST_CASE("cli --input - finds no file by name", "[cli][stdin]") {
    // Usage: the caller must say which project, or none; --rules alone does not.
    for (const std::vector<std::string>& more : {std::vector<std::string>{}, {"--rules", "r.kicad_dru"}, {"--no-custom-rules"}}) {
        std::vector<std::string> args{"--input", "-"};
        args.insert(args.end(), more.begin(), more.end());
        Run r = run_stdin(args, bad_board());
        CHECK(r.rc == kExitUsage);
        CHECK_THAT(r.err, ContainsSubstring("--input - needs --project FILE or --no-project"));
    }
    CHECK(run_stdin({"--input", "-", "--project", "p", "--no-project"}, bad_board()).rc == kExitUsage);
    // A rule file beside the project is not picked up: only --rules names one.
    auto pro = hd::test::write_tmp("stdin_beside.kicad_pro", "{}");
    auto dru = hd::test::write_tmp("stdin_beside.kicad_dru", "(version 1)\n(rule ban (constraint disallow track))\n");
    Run r = run_stdin({"--input", "-", "--project", pro.string(), "--report", "-"}, bad_board());
    CHECK_THAT(r.out, ContainsSubstring("\"custom_rules\": null"));
    // The list of enabled checks includes the type even when there is no violation.
    const auto ban = ContainsSubstring("\"type\": \"items_not_allowed\"");
    CHECK_THAT(r.out, !ban);
    Run named = run_stdin({"--input", "-", "--project", pro.string(), "--rules", dru.string(), "--report", "-"}, bad_board());
    CHECK_THAT(named.out, ban);
    // Nor is a file that the name "-" would lead to ("-.kicad_dru" in the current folder).
    const fs::path trap = "-.kicad_dru";
    REQUIRE_FALSE(fs::exists(trap));
    std::ofstream(trap) << "(version 1)\n(rule ban (constraint disallow track))\n";
    Run t = run_stdin({"--input", "-", "--no-project", "--report", "-"}, bad_board());
    fs::remove(trap);
    CHECK_THAT(t.out, ContainsSubstring("\"custom_rules\": null"));
    // The report still may not overwrite the files that are named.
    for (const auto& f : {pro, dru}) {
        Run same = run_stdin({"--input", "-", "--project", pro.string(), "--rules", dru.string(), "--report", f.string()}, bad_board());
        CHECK(same.rc == kExitUsage);
        CHECK_THAT(same.err, ContainsSubstring("must not name"));
    }
    CHECK(hd::test::read_file(pro) == "{}");
    // A file whose name is "-" can still be checked, by its path.
    const fs::path dash = "-";
    REQUIRE_FALSE(fs::exists(dash));
    std::ofstream(dash, std::ios::binary) << bad_board();
    Run d = run({"--input", "./-", "--no-project"});
    fs::remove(dash);
    CHECK(d.rc == kExitViolations);
}

TEST_CASE("cli --input - fails on empty, cut and unreadable input", "[cli][stdin]") {
    const std::vector<std::string> args{"--input", "-", "--no-project", "--report", "-"};
    Run empty = run_stdin(args, "");
    CHECK(empty.rc == kExitError);
    CHECK_THAT(empty.err, ContainsSubstring("standard input: no board: the input is empty"));
    CHECK(empty.out.empty());
    Run blank = run_stdin(args, " \n");
    CHECK(blank.rc == kExitError);
    CHECK_THAT(blank.err, ContainsSubstring("standard input: line 2: "));
    // A board cut at any byte before its last ')' is an error, never a clean report.
    std::string text = bad_board();
    const std::size_t end = text.rfind(')');
    for (std::size_t len = 1; len <= end; ++len) {
        Run cut = run_stdin(args, text.substr(0, len));
        if (cut.rc != kExitError || !cut.out.empty()) FAIL_CHECK("cut at byte " << len << " gives exit code " << cut.rc);
    }
    CHECK_THAT(run_stdin(args, text.substr(0, end)).err, ContainsSubstring("standard input: line "));
    // Two boards one after the other are an error too.
    CHECK(run_stdin(args, text + text).rc == kExitError);
    // A stream that can't be read (open only for writing).
    std::unique_ptr<std::FILE, CloseFile> bad(std::fopen((hd::test::tmp_dir() / "write_only").string().c_str(), "wb"));
    REQUIRE(bad);
    std::ostringstream o, e;
    CHECK(run_cli(args, bad.get(), o, e) == kExitError);
    CHECK_THAT(e.str(), ContainsSubstring("cannot read standard input"));
    CHECK(o.str().empty());
}

TEST_CASE("read_stream returns every byte at the sizes round its parts", "[cli][stdin]") {
    constexpr std::size_t kPart = std::size_t{1} << 20;
    const fs::path path = hd::test::tmp_dir() / "stream.bin";
    for (std::size_t size : {std::size_t{0}, std::size_t{1}, kPart - 1, kPart, kPart + 1, 2 * kPart, 3 * kPart + 7}) {
        std::string text(size, '\0');
        for (std::size_t i = 0; i < size; ++i) text[i] = static_cast<char>((i * 31 + (i >> 11)) & 0xff);
        std::ofstream(path, std::ios::binary) << text;
        std::unique_ptr<std::FILE, CloseFile> in(std::fopen(path.string().c_str(), "rb"));
        REQUIRE(in);
        INFO("size " << size);
        CHECK((read_stream(in.get()) == text));  // the extra brackets: do not print megabytes
    }
}

TEST_CASE("cli --timing and -v cover the read of standard input", "[cli][stdin]") {
    Run r = run_stdin({"--input", "-", "--no-project", "--report", "-", "--timing", "-v"}, bad_board());
    CHECK(r.rc == kExitViolations);
    CHECK_THAT(r.out, ContainsSubstring("\"map_file\": "));
    CHECK_THAT(r.out, !ContainsSubstring("\"map_file\": 0.000000000,"));
    CHECK_THAT(r.err, ContainsSubstring("map_file"));
}

TEST_CASE("cli report write uses an exclusive temp file and preserves inputs named .hyperdrc-tmp", "[cli]") {
    const fs::path dir = hd::test::tmp_dir() / "report_tmp_guard";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    const fs::path pcb = dir / "board.kicad_pcb";
    const fs::path report = dir / "report.json";
    const fs::path dru = dir / "report.json.hyperdrc-tmp";
    const std::string dru_text = "(version 1)\n(rule keep_me (constraint clearance (min 0.25mm)))\n";
    {
        std::ofstream(pcb, std::ios::binary) << bad_board();
        std::ofstream(dru, std::ios::binary) << dru_text;
    }
    Run r = run({"--input", pcb.string(), "--no-project", "--rules", dru.string(), "--report", report.string()});
    CHECK(r.rc == kExitViolations);
    REQUIRE(fs::exists(report));
    REQUIRE(fs::exists(dru));
    CHECK(hd::test::read_file(dru) == dru_text);
    CHECK_THAT(hd::test::read_file(report), ContainsSubstring("\"keep_me\""));
    fs::remove_all(dir, ec);
}

TEST_CASE("cli --netclass handles a project netclass at INT_MAX priority without overflow", "[cli]") {
    const fs::path dir = hd::test::tmp_dir() / "cli_int_max_prio";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    const fs::path pcb = dir / "max.kicad_pcb";
    const fs::path pro = dir / "max.kicad_pro";
    {
        std::ofstream(pcb, std::ios::binary) << bad_board();
        std::ofstream(pro, std::ios::binary)
            << R"({"net_settings":{"meta":{"version":4},"classes":[{"name":"Default","clearance":0.2,"priority":2147483647},{"name":"Zero","clearance":0.15,"priority":2147483647}]}})";
    }
    Run r = run({"--input", pcb.string(), "--project", pro.string(), "--netclass", "Extra=200", "-q"});
    CHECK(r.rc == kExitViolations);
    fs::remove_all(dir, ec);
}

TEST_CASE("cli notes that a dangling item can end on a copper graphic", "[cli]") {
    auto board = [](bool graphic, bool loose) {
        Pcb p;
        p.edge_rect(0, 0, 40, 30);
        if (loose) p.segment(10, 10, 20, 10, 0.25, "F.Cu", "GND");
        if (graphic) p.raw("(gr_rect (start 20 9) (end 25 11) (fill) (stroke (width 0.2) (type solid)) (layer \"F.Cu\") (uuid \"g\"))");
        return p.str();
    };
    auto note = [&](bool graphic, bool loose) {
        auto in = hd::test::write_tmp("dangling_note.kicad_pcb", board(graphic, loose));
        Run r = run({"--input", in.string(), "--no-project", "-v"});
        CHECK(r.rc == (loose ? kExitViolations : graphic ? kExitIncomplete : kExitClean));
        CHECK((r.err.find("unconnected_items not fully checked") != std::string::npos) == graphic);
        return r.err.find("dangling items not fully checked") != std::string::npos;
    };
    CHECK(note(true, true));
    CHECK_FALSE(note(false, true));  // all copper is read
    CHECK_FALSE(note(true, false));  // nothing is dangling
    Pcb rect;
    rect.segment(0, 0, 1, 0, 0.2, "F.Cu", "GND");
    rect.raw(R"((gr_rect (start 1 -1) (end 3 1) (stroke (width 0.2) (type solid)) (fill yes) (layer "F.Cu") (net 1)))");
    auto in = hd::test::write_tmp("dangling_rect.kicad_pcb", rect.str());
    Run r = run({"--input", in.string(), "--no-project", "-v"});
    CHECK(r.rc == kExitViolations);
    CHECK_THAT(r.err, !ContainsSubstring("dangling items not fully checked"));
    CHECK_THAT(r.err, !ContainsSubstring("unconnected_items not fully checked"));
}

TEST_CASE("cli: dangling checks use the copper graph when unconnected_items is ignored", "[cli][review]") {
    auto check = [](const std::string& graphic, bool via, bool ignore) {
        Pcb p;
        p.edge_rect(0, 0, 60, 20);
        if (via) {
            p.via(20, 10, 0.8, 0.4, "GND");
        } else {
            p.segment(10, 10, 20, 10, 0.25, "F.Cu", "GND");
            p.raw(R"((footprint "P" (layer "F.Cu") (at 10 10)
                     (pad "1" smd circle (at 0 0) (size 0.8 0.8) (layers "F.Cu") (net 1 "GND"))))");
        }
        p.raw("(" + graphic + R"( (stroke (width 0.2) (type solid)) (layer "F.Cu") (net 1)))");
        auto in = hd::test::write_tmp("dangling_graphic.kicad_pcb", p.str());
        std::string project = R"({"board":{"design_settings":{"rule_severities":{"unconnected_items":"ignore")";
        if (ignore) project += R"(,"track_dangling":"ignore","via_dangling":"ignore")";
        hd::test::write_tmp("dangling_graphic.kicad_pro", project + "}}}}");
        return run({"--input", in.string(), "--report", "-"});
    };
    // KiCad 10.0.9 connects the track to both the line and the solid rectangle.
    const std::string line = "gr_line (start 20 10) (end 25 10)";
    const std::string curve = "gr_curve (pts (xy 20 10) (xy 21 11) (xy 23 11) (xy 25 10))";
    const std::string unknown = "gr_rect (start 20 9) (end 25 11) (fill)";
    for (const auto& r : {check(unknown, false, false), check(unknown, true, false)}) {
        CHECK(r.rc != kExitClean);
        CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
        CHECK_THAT(r.out, ContainsSubstring("dangling items not fully checked"));
        CHECK_THAT(r.out, !ContainsSubstring("unconnected_items not fully checked"));
    }
    const auto via = check(curve, true, false);
    CHECK(via.rc == kExitViolations);
    CHECK_THAT(via.out, ContainsSubstring("via_dangling"));
    CHECK_THAT(via.out, ContainsSubstring("\"complete\": true"));
    for (const auto& r : {check("gr_rect (start 20 9) (end 25 11) (fill yes)", false, false), check(line, false, true),
                          check(line, false, false), check(curve, false, false)}) {
        CHECK(r.rc == kExitClean);
        CHECK_THAT(r.out, ContainsSubstring("\"complete\": true"));
        CHECK_THAT(r.out, !ContainsSubstring("dangling items not fully checked"));
    }
}

TEST_CASE("cli applies fromTo to routed pads and reports a malformed call", "[cli]") {
    Pcb p;
    p.raw(R"((footprint "Test" (layer "F.Cu") (at 0 0) (property "Reference" "J1")
                (pad "1" smd circle (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "GND"))
                (pad "2" smd circle (at 10 0) (size 1 1) (layers "F.Cu") (net 1 "GND"))))");
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND");
    auto in = write_board("from_to.kicad_pcb", p.str());
    auto check = [&](const std::string& args) {
        hd::test::write_tmp("from_to.kicad_dru",
            "(version 1) (rule route (condition \"A.fromTo(" + args + ")\") (constraint track_width (min 0.4mm)))");
        return run({"--input", in.string(), "-v", "--report", "-"});
    };
    Run hit = check("'j1-1', 'J1-2'");
    CHECK(hit.rc == kExitViolations);
    CHECK_THAT(hit.out, ContainsSubstring("\"rule\": \"route\""));
    CHECK_THAT(hit.out, ContainsSubstring("\"complete\": true"));
    CHECK(check("'J1-1', 'MISSING'").rc == kExitClean);
    Run invalid = check("'J1-1'");
    CHECK(invalid.rc == kExitIncomplete);
    CHECK_THAT(invalid.err, ContainsSubstring("KiCad rejects the file"));
    CHECK_THAT(invalid.err, ContainsSubstring("missing argument to fromTo()"));

    // An assertion can use a path in the expression itself, with no other path rules.
    auto assertion = [&] {
        hd::test::write_tmp("from_to.kicad_dru",
            R"dru((version 1) (rule route (condition "A.Type == 'Track'") (constraint assertion "!A.fromTo('J1-1', 'J1-2')")))dru");
        return run({"--input", in.string(), "-v", "--report", "-"});
    };
    const Run routed = assertion();
    CHECK(routed.rc == kExitViolations);
    CHECK_THAT(routed.out, ContainsSubstring("assertion_failure"));
    CHECK_THAT(routed.out, ContainsSubstring("\"complete\": true"));

    // The project ignores unconnected_items. A missing connection still changes fromTo.
    p.raw(R"((gr_rect (start 0 0) (end 10 1) (fill) (stroke (width 0.2) (type solid)) (layer "F.Cu")))");
    write_board("from_to.kicad_pcb", p.str());
    Run unread = check("'J1-1', 'J1-2'");
    CHECK(unread.rc == kExitIncomplete);
    CHECK_THAT(unread.err, ContainsSubstring("fromTo() needs board graphics"));
    CHECK_THAT(unread.out, ContainsSubstring("\"complete\": false"));
    const Run partial = assertion();
    CHECK(partial.rc == kExitIncomplete);
    CHECK_THAT(partial.err, ContainsSubstring("fromTo() needs board graphics"));
    CHECK_THAT(partial.out, ContainsSubstring("\"complete\": false"));
}

TEST_CASE("cli cannot call a board clean when fromTo depends on search order", "[cli][length]") {
    Pcb p = parallel_routes();
    auto in = write_board("path_order.kicad_pcb", p.str());
    auto check = [&](const std::string& width) {
        hd::test::write_tmp("path_order.kicad_dru",
            R"rule((version 1) (rule route (condition "A.fromTo('J1-1', 'J1-2')"))rule"
            " (constraint track_width (min " + width + "mm)))"
            " (rule missing (condition \"A.fromTo('X', 'Y')\") (constraint track_width (min 2mm)))");
        return run({"--input", in.string(), "--report", "-"});
    };
    hd::test::write_tmp("path_order.kicad_dru",
        R"rule((version 1) (rule plane (condition "A.fromTo('J1-1', 'J1-2')") (constraint disallow zone)))rule");
    CHECK(run({"--input", in.string()}).rc == kExitClean);
    auto clean = check("0.3");
    CHECK(clean.rc == kExitIncomplete);
    CHECK_THAT(clean.out, ContainsSubstring("fromTo() selected different items"));
    CHECK_THAT(clean.out, ContainsSubstring("\"complete\": false"));
    auto hit = check("0.5");
    CHECK(hit.rc == kExitIncomplete);
    CHECK_THAT(hit.out, ContainsSubstring("\"ambiguous_paths\": true"));
    CHECK(run({"--input", in.string(), "--exit-code-violations"}).rc == kExitIncomplete);
    CHECK_THAT(hit.out, ContainsSubstring("\"rule\": \"route\""));
    CHECK_THAT(hit.out, ContainsSubstring("\"complete\": false"));
}

TEST_CASE("cli reports ambiguous fromTo calls in assertion conditions and tests", "[cli][length]") {
    const auto in = write_board("path_assertion.kicad_pcb", parallel_routes().str());
    const std::string call = "A.fromTo('J1-1', 'J1-2')";
    const std::string track = "A.Type == 'Track'";
    auto check = [&](const std::string& condition, const std::string& test, bool ambiguous) {
        CAPTURE(condition, test);
        hd::test::write_tmp("path_assertion.kicad_dru",
            "(version 1) (rule route (condition \"" + condition + "\") (constraint assertion \"" + test + "\"))");
        const auto result = run({"--input", in.string(), "--report", "-"});
        CHECK(result.rc == (ambiguous ? kExitIncomplete : kExitClean));
        CHECK_THAT(result.out, ContainsSubstring(ambiguous ? "\n  \"complete\": false" : "\n  \"complete\": true"));
        CHECK((result.out.find("\"ambiguous_paths\": true") != std::string::npos) == ambiguous);
    };
    check(track + " && " + call, track, true);
    check(track, call, true);
    check(track, track + " || " + call, false);
}

TEST_CASE("cli checks path order only when the rule reads the changed item", "[cli][length]") {
    Pcb p = parallel_routes();
    const auto in = write_board("path_condition.kicad_pcb", p.str());
    const std::string call = "A.fromTo('J1-1', 'J1-2')";
    auto check = [&](const std::string& expr, const std::string& constraint, bool warn,
                     const std::string& layer = "F.Cu", const std::string& tail = "") {
        CAPTURE(expr, constraint, layer, tail);
        hd::test::write_tmp("path_condition.kicad_dru",
            "(version 1) (rule route (layer " + layer + ") (condition \"" + expr +
            "\") (constraint " + constraint + "))" + tail);
        const auto result = run({"--input", in.string(), "--report", "-"});
        CHECK((result.out.find("fromTo() selected different items") != std::string::npos) == warn);
        if (warn) CHECK_THAT(result.out, ContainsSubstring("\"complete\": false"));
        if (constraint == "physical_clearance (min 0.8mm)")
            CHECK_THAT(result.out, ContainsSubstring("\"clearance\": 5"));
        return result.rc;
    };
    const std::string width = "track_width (min 0.1mm)";
    CHECK(check(call, width, true) == kExitIncomplete);
    CHECK(check(call, width, false, "B.Cu") == kExitClean);
    CHECK(check("A.NetName == 'OTHER' && " + call, width, false) == kExitClean);
    CHECK(check("A.Type == 'Track' || " + call, width, false) == kExitClean);
    CHECK(check("A.fromTo('X','Y') && " + call, width, false) == kExitClean);
    CHECK(check(call, "via_diameter (min 0.1mm)", false) == kExitClean);
    CHECK(check(call, "disallow track", false, "F.Cu",
                " (rule override (severity ignore) (constraint disallow track))") == kExitClean);
    CHECK(check(call, width, false, "F.Cu", " (rule rejected (constraint BAD))") == kExitIncomplete);
    CHECK(check("A.inNetChain('bus') && " + call, width, false) == kExitIncomplete);
    // Only one of these tracks is on the graph-order path. Check both orders.
    CHECK(check("A.Width == 0.2mm && " + call, width, true) == kExitIncomplete);
    CHECK(check("A.Width == 0.4mm && " + call, width, true) == kExitIncomplete);
    // Both routes touch the terminal pads. Physical clearance tests the same net.
    CHECK(check(call, "physical_clearance (min 0.8mm)", true) == kExitIncomplete);
    // The other route can set a larger clearance. Only the narrow track
    // lies within 0.8 mm of the pad. Its gap exceeds the default clearance.
    const std::string clearance = "clearance (min 0.8mm)";
    const std::string alternate = "A.Width == 0.2mm && " + call;
    CHECK(check(alternate, clearance, false) == kExitClean);
    p.raw(R"((footprint "Test" (layer "F.Cu") (at 5 1.35) (property "Reference" "J2")
                (pad "1" smd circle (at 0 0) (size 0.4 0.4) (layers "F.Cu") (net 2 "+5V"))))");
    write_board("path_condition.kicad_pcb", p.str());
    CHECK(check(alternate, clearance, true) == kExitIncomplete);
    CHECK(check("B.Width == 0.2mm && B.fromTo('J1-1', 'J1-2')", clearance, true) == kExitIncomplete);
    CHECK(check("A.Width == 0.7mm && " + call, clearance, false) == kExitClean);
}

TEST_CASE("cli checks fromTo when a physical area query can affect a keepout", "[cli][length][keepout]") {
    Pcb p(true, 2);
    p.raw(R"((footprint "Test" (layer "F.Cu") (at 15 10) (property "Reference" "J1")
                (pad "1" smd rect (at 0 0) (size 1 4) (layers "F.Cu") (net 1 "GND"))
                (pad "2" smd rect (at 0 0) (size 1 4) (layers "B.Cu") (net 1 "GND"))))");
    p.via(15, 9, 0.6, 0.3, "GND").via(15, 11, 0.6, 0.3, "GND");
    p.raw(R"((zone (net 0) (layers "In1.Cu") (name "cut") (keepout (copperpour not_allowed))
                (polygon (pts (xy 4 3) (xy 10 3) (xy 10 17) (xy 4 17)))))");
    auto in = write_board("path_area.kicad_pcb", p.str());
    const std::string a = "A.Type == 'Via' && A.fromTo('J1-1','J1-2')";
    const std::string query = a + " && B.intersectsArea('cut')";
    auto check = [&](const std::string& condition, bool asked, bool distance = false) {
        for (const auto* kind : {"physical_clearance", "physical_hole_clearance"}) {
            CAPTURE(kind, condition);
            hd::test::write_tmp("path_area.kicad_dru",
                "(version 1) (rule route (layer In1.Cu) (condition \"" + condition +
                "\") (constraint " + kind + " (min 0.12mm)))");
            auto r = run({"--input", in.string(), "--report", "-"});
            CHECK(r.rc == ((asked || distance) ? kExitIncomplete : kExitClean));
            CHECK((r.out.find("fromTo() selected different items") != std::string::npos) == (asked || distance));
            CHECK((r.out.find("\"type\": \"items_not_allowed\"") != std::string::npos) == asked);
            CHECK_THAT(r.out, ContainsSubstring((asked || distance) ? "\"complete\": false" : "\"complete\": true"));
        }
    };
    check(query, false);  // No saved pour.
    // The outline enters the keepout. The saved fill stops at its boundary.
    p.raw(R"((zone (net 0) (layer "In1.Cu") (filled_areas_thickness no) (fill yes)
                (polygon (pts (xy 9 4) (xy 20 4) (xy 20 16) (xy 9 16)))
                (filled_polygon (layer "In1.Cu") (pts (xy 10 4) (xy 20 4) (xy 20 7) (xy 12 7)
                    (xy 12 13) (xy 20 13) (xy 20 16) (xy 10 16)))))");
    write_board("path_area.kicad_pcb", p.str());
    check(a, false, true);  // The physical check reads the path even without an area call.
    check("A.Type == 'Track' && " + query, false);
    check(query, true);
    // A failed zone read stops both calls. A skipped read stops neither.
    const std::string gap = "B.Thermal_Relief_Gap == null";
    check("B.Type == 'Zone' && (" + gap + " || (" + query + "))", false);
    check("(B.Type == 'Zone' || " + gap + ") && " + query, true);
    check(query + " && " + gap, true);  // Both calls precede the failed read.
    check("B.Type == 'Via' && B.fromTo('J1-1','J1-2') && A.intersectsArea('cut')", true);
}

TEST_CASE("cli detects a fromTo route missed in both forward and reverse order", "[cli][length]") {
    Pcb p;
    p.raw(R"((footprint "Test" (layer "F.Cu") (at 0 0) (property "Reference" "J1")
        (pad "1" smd rect (at 0 0) (size 2 5) (layers "F.Cu") (net 1 "GND"))
        (pad "2" smd rect (at 10 0) (size 2 5) (layers "F.Cu") (net 1 "GND"))))");
    p.segment(0, 0, 10, 0, 0.4, "F.Cu", "GND");
    p.segment(5, 1.5, 10, 0, 0.2, "F.Cu", "GND");
    p.segment(0, 1, 5, 1.5, 0.4, "F.Cu", "GND");
    auto check = [&](const std::string& call) {
        CAPTURE(call);
        const auto in = write_board("path_fork.kicad_pcb", p.str());
        hd::test::write_tmp("path_fork.kicad_dru",
            "(version 1) (rule route (condition \"" + call + "\") (constraint track_width (min 0.3mm)))");
        const auto result = run({"--input", in.string(), "--report", "-"});
        CHECK(result.rc == kExitIncomplete);
        CHECK_THAT(result.out, ContainsSubstring("fromTo() selected different items"));
        CHECK_THAT(result.out, ContainsSubstring("\"complete\": false"));
    };
    check("A.fromTo('J1-2','J1-1')");

    // The wildcard matches both routes. Each has its own queue order.
    p.raw(R"((footprint "Test" (layer "F.Cu") (at 0 15) (property "Reference" "K1")
        (pad "1" smd rect (at 0 0) (size 2 5) (layers "F.Cu") (net 2 "+5V"))
        (pad "2" smd rect (at 10 0) (size 2 5) (layers "F.Cu") (net 2 "+5V"))))");
    p.segment(0, 15, 10, 15, 0.4, "F.Cu", "+5V");
    p.segment(5, 16.5, 10, 15, 0.2, "F.Cu", "+5V");
    p.segment(0, 16, 5, 16.5, 0.4, "F.Cu", "+5V");
    check("A.fromTo('?1-2','?1-1')");
}

TEST_CASE("cli limits fromTo order warnings to the kinds a constraint checks", "[cli][length]") {
    auto check = [](const Pcb& board, const std::string& constraint, int expected, const std::string& second = "") {
        CAPTURE(constraint, second);
        auto in = write_board("path_kind.kicad_pcb", board.str());
        std::string rule = R"rule((version 1) (rule route (condition "A.fromTo('J1-1', 'J1-2')"))rule";
        rule += " (constraint " + constraint + ")";
        if (!second.empty()) rule += " (constraint " + second + ")";
        hd::test::write_tmp("path_kind.kicad_dru", rule + ")");
        auto result = run({"--input", in.string(), "--report", "-"});
        CHECK(result.rc == expected);
        bool warned = result.out.find("fromTo() selected different items") != std::string::npos;
        CHECK(warned == (expected != kExitClean));
        CHECK_THAT(result.out, ContainsSubstring(warned ? "\"complete\": false" : "\"complete\": true"));
    };
    // Two parallel pads connect the endpoints on the same layer.
    Pcb pads;
    pads.raw(R"((footprint "Test" (layer "F.Cu") (at 0 0) (property "Reference" "J1")
        (pad "1" smd rect (at 0 0) (size 2 5) (layers "F.Cu") (net 1 "GND"))
        (pad "2" smd rect (at 10 0) (size 2 5) (layers "F.Cu") (net 1 "GND"))
        (pad "3" smd rect (at 5 1) (size 10 1) (layers "F.Cu") (net 1 "GND"))
        (pad "4" smd rect (at 5 -1) (size 10 1) (layers "F.Cu") (net 1 "GND"))))");
    for (auto kind : {"disallow hole", "via_diameter (min 1mm)", "via_dangling", "hole_size (min 1mm)",
                      "annular_width (min 1mm)", "hole_to_hole (min 1mm)", "diff_pair_gap (min 1mm)",
                      "diff_pair_uncoupled (max 1mm)"})
        check(pads, kind, kExitClean);
    check(pads, "disallow pad", kExitIncomplete);

    // Either through via connects the front pad to the back pad.
    Pcb vias;
    vias.raw(R"((footprint "Test" (layer "F.Cu") (at 0 0) (property "Reference" "J1")
        (pad "1" smd rect (at 0 0) (size 2 5) (layers "F.Cu") (net 1 "GND"))
        (pad "2" smd rect (at 0 0) (size 2 5) (layers "B.Cu") (net 1 "GND"))))");
    vias.via(0, -1, 0.6, 0.3, "GND").via(0, 1, 0.6, 0.3, "GND");
    for (auto kind : {"disallow blind_via", "disallow buried_via", "disallow micro_via", "track_width (min 1mm)",
                      "track_segment_length (min 1mm)", "track_angle (min 1)", "text_height (min 1mm)",
                      "text_thickness (min 1mm)"})
        check(vias, kind, kExitClean);
    for (auto kind : {"disallow via", "disallow hole", "via_diameter (min 1mm)", "hole_size (min 1mm)",
                      "annular_width (min 1mm)"})
        check(vias, kind, kExitIncomplete);
    // Both vias have the same net. The clearance check skips this pair.
    check(vias, "clearance (min 1mm)", kExitClean);
    // A condition used for track width can also apply to the via diameter.
    check(vias, "via_diameter (min 1mm)", kExitIncomplete, "track_width (min 1mm)");
}

TEST_CASE("cli marks ambiguous track order on shared zone queries incomplete", "[cli][area][keepout]") {
    const auto dir = std::filesystem::path(__FILE__).parent_path() / "kicad";
    const auto base_pcb = hd::test::read_file(dir / "zone_query_tracks.kicad_pcb");
    const auto pro_ignore = R"({
  "board": {
    "design_settings": {
      "rule_severities": {
        "isolated_copper": "ignore",
        "track_dangling": "ignore",
        "unconnected_items": "ignore"
      }
    }
  }
}
)";
    auto run_zone = [&](const std::string& stem, const std::string& pcb, const std::string& dru) {
        auto in = write_board(stem + ".kicad_pcb", pcb);
        hd::test::write_tmp(stem + ".kicad_dru", dru);
        hd::test::write_tmp(stem + ".kicad_pro", pro_ignore);
        return run({"--input", in.string(), "--report", "-"});
    };
    const std::string dru_outline =
        "(version 1)\n"
        "(rule outline (condition \"B.NetName == 'probe' && A.intersectsArea('cut')\") (constraint clearance (min 0.12mm)))\n"
        "(rule fill (condition \"B.NetName == 'D' && A.intersectsKeepout('cut')\") (constraint clearance (min 0.12mm)))\n";
    const std::string dru_fill =
        "(version 1)\n"
        "(rule fill (condition \"B.NetName == 'probe' && A.intersectsKeepout('cut')\") (constraint clearance (min 0.12mm)))\n"
        "(rule outline (condition \"B.NetName == 'D' && A.intersectsArea('cut')\") (constraint clearance (min 0.12mm)))\n";

    // Stable multi-track board: cache flips but gap 0.21 mm passes both rules.
    const auto stable = run_zone("zone_track_stable", base_pcb, dru_outline);
    CHECK(stable.rc == kExitClean);
    CHECK_THAT(stable.out, ContainsSubstring("\"complete\": true"));
    CHECK_THAT(stable.out, !ContainsSubstring("Zone rules not fully checked"));

    // Tight gap (0.1205 mm): clean in board order, clearance error in alternative order -> exit 3.
    std::string tight = base_pcb;
    for (std::size_t pos = 0; (pos = tight.find("7.31", pos)) != std::string::npos;) tight.replace(pos, 4, "7.2205");
    const auto clean_amb = run_zone("zone_track_clean_amb", tight, dru_outline);
    CHECK(clean_amb.rc == kExitIncomplete);
    CHECK_THAT(clean_amb.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(clean_amb.out, ContainsSubstring("Zone rules not fully checked."));

    // Violation in board order, clean in alternative order -> exit 2 and incomplete.
    const auto hit_amb = run_zone("zone_track_hit_amb", tight, dru_fill);
    CHECK(hit_amb.rc == kExitViolations);
    CHECK_THAT(hit_amb.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(hit_amb.out, ContainsSubstring("Zone rules not fully checked."));
}

TEST_CASE("cli: report net lengths that cannot be checked", "[cli][length]") {
    Pcb p(false);
    p.segment(0, 0, 2, 0, 0.2, "F.Cu", "N");
    p.raw("(footprint X (layer F.Cu) (at 0 0) (pad 1 smd custom (size 1 1) (layers F.Cu) (net N)))");
    auto in = write_board("cannot_measure.kicad_pcb", p.str());
    hd::test::write_tmp("cannot_measure.kicad_dru", "(version 1) (rule r (constraint length (max 5mm)))");
    auto result = run({"--input", in.string(), "-v", "--report", "-"});
    CHECK(result.rc == kExitIncomplete);
    CHECK_THAT(result.err, ContainsSubstring("length_out_of_range not fully checked"));
    CHECK_THAT(result.out, ContainsSubstring("\"net_lengths_unchecked\": 1"));
    hd::test::write_tmp("cannot_measure.kicad_dru", "(version 1) (rule r (constraint length (min 5ps)))");
    result = run({"--input", in.string(), "-v"});
    CHECK(result.rc == kExitIncomplete);
    CHECK_THAT(result.err, ContainsSubstring("propagation delay"));
    hd::test::write_tmp("cannot_measure.kicad_dru", "(version 1) (rule r (constraint skew (max 5ps)))");
    result = run({"--input", in.string(), "-v"});
    CHECK(result.rc == kExitIncomplete);
    CHECK_THAT(result.err, ContainsSubstring("propagation delay"));

    Pcb sk(false);
    sk.segment(0, 0, 10, 0, 0.2, "F.Cu", "A").segment(0, 2, 8, 2, 0.2, "F.Cu", "B");
    auto skin = write_board("skew_cli.kicad_pcb", sk.str());
    hd::test::write_tmp("skew_cli.kicad_dru", "(version 1) (rule r (constraint skew (min 0.5mm) (max 1mm)))");
    result = run({"--input", skin.string(), "--report", "-"});
    CHECK(result.rc == kExitViolations);
    CHECK_THAT(result.out, ContainsSubstring("\"type\": \"skew_out_of_range\""));
    CHECK_THAT(result.out, ContainsSubstring("max 1.000000 mm"));
    hd::test::write_tmp("skew_cli.kicad_dru", "(version 1) (rule r (constraint skew (min 3mm)))");
    result = run({"--input", skin.string(), "--report", "-"});
    CHECK(result.rc == kExitViolations);
    CHECK_THAT(result.out, ContainsSubstring("min 3.000000 mm"));
}

TEST_CASE("cli: unread copper graphics make fromTo length checks incomplete", "[cli][length]") {
    auto make_board = [](bool graphic) {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30);
        p.raw(R"((footprint "L:U1" (layer "F.Cu") (uuid "fp1") (at 10 15) (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "S") (uuid "p1"))))");
        p.raw(R"((footprint "L:U2" (layer "F.Cu") (uuid "fp2") (at 20 15) (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "S") (uuid "p2"))))");
        p.segment(10, 15, 20, 15, 0.2, "F.Cu", "S");
        if (graphic) p.raw(R"((gr_rect (start 12 20) (end 18 21) (fill) (stroke (width 0.2) (type solid)) (layer "F.Cu") (uuid "g1")))");
        return p.str();
    };
    // Isolate fromTo() from both connectivity checks on this track.
    const std::string pro_ignore_unconnected = R"({
      "board": { "design_settings": { "rule_severities": { "unconnected_items": "ignore", "track_dangling": "ignore" } } }
    })";
    const std::string dru_from_to = "(version 1)\n(rule r (condition \"A.fromTo('U1-1', 'U2-1')\") (constraint length (max 20mm)))\n";
    const std::string dru_plain = "(version 1)\n(rule r (condition \"A.NetName == 'S'\") (constraint length (max 20mm)))\n";

    auto in = hd::test::write_tmp("fromto_unread.kicad_pcb", make_board(true));
    hd::test::write_tmp("fromto_unread.kicad_pro", pro_ignore_unconnected);
    hd::test::write_tmp("fromto_unread.kicad_dru", dru_from_to);
    Run r = run({"--input", in.string(), "-v", "--report", "-"});
    CHECK(r.rc == kExitIncomplete);
    CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(r.err, ContainsSubstring("fromTo() needs board graphics"));
    CHECK_THAT(r.err, !ContainsSubstring("unconnected_items not fully checked"));

    // The plain length rule still applies. The unsupported graphic keeps the board incomplete.
    hd::test::write_tmp("fromto_unread.kicad_dru", dru_plain);
    Run plain = run({"--input", in.string(), "-v", "--report", "-"});
    CHECK(plain.rc == kExitIncomplete);
    CHECK_THAT(plain.err, !ContainsSubstring("fromTo() needs board graphics"));

    // Not when the board has no unread copper graphics.
    hd::test::write_tmp("fromto_unread.kicad_pcb", make_board(false));
    hd::test::write_tmp("fromto_unread.kicad_dru", dru_from_to);
    Run clean = run({"--input", in.string(), "-v", "--report", "-"});
    CHECK(clean.rc == kExitClean);
    CHECK_THAT(clean.out, ContainsSubstring("\"complete\": true"));
    CHECK_THAT(clean.err, !ContainsSubstring("fromTo() needs board graphics"));
}

TEST_CASE("cli distinguishes a missing class drill from zero and an unsupported assignment", "[cli][class_drill]") {
    const auto in = write_board("class_drill.kicad_pcb", Pcb().via(0, 0, 0.6, 0, "A").str());
    const auto project = hd::test::project_path(in).filename().string();
    auto check = [&]() { return run({"--input", in.string(), "--report", "-"}); };
    CHECK(check().rc == kExitClean);
    hd::test::write_tmp(project, R"({"board":{"design_settings":{"rule_severities":{"via_dangling":"ignore"}}},
        "net_settings":{"classes":[{"name":"Default"}]}})");
    const auto missing = check();
    CHECK(missing.rc == kExitViolations);
    CHECK_THAT(missing.out, ContainsSubstring("\"actual\": -0.000001"));
    CHECK_THAT(missing.out, ContainsSubstring("\"complete\": true"));
    hd::test::write_tmp(project, R"({"board":{"design_settings":{"rules":{"min_through_hole_diameter":0},"rule_severities":{"via_dangling":"ignore"}}},
        "net_settings":{"classes":[{"name":"Default","via_drill":0}]}})");
    CHECK(check().rc == kExitClean);
    hd::test::write_tmp(project, R"({"board":{"design_settings":{"rule_severities":{"via_dangling":"ignore"}}},
        "net_settings":{"netclass_patterns":[{"pattern":"A[0..1000000]","netclass":"Limit"}]}})");
    const auto unsupported = check();
    CHECK(unsupported.rc == kExitIncomplete);
    CHECK_THAT(unsupported.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(unsupported.out, ContainsSubstring("unsupported bus expansion"));
    CHECK_THAT(unsupported.out, ContainsSubstring("via drill from the net class not checked"));
}

TEST_CASE("cli fails closed on unsupported wxRE_ADVANCED netclass regex syntax", "[cli][rules]") {
    auto run_case = [&](const std::string& stem, const std::string& net, const std::string& pattern) {
        Pcb p(false);
        p.edge_rect(-5, -5, 10, 10);
        p.via(0, 0, 0.6, 0.3, net);
        p.via(0.91, 0, 0.6, 0.3, "Ref");
        const auto in = write_board(stem + ".kicad_pcb", p.str());
        const auto pro = hd::test::project_path(in).filename().string();
        hd::test::write_tmp(pro,
            R"({"board":{"design_settings":{"rule_severities":{"via_dangling":"ignore"}}},"net_settings":{"meta":{"version":4},"classes":[{"name":"Default","clearance":0.2,"priority":2147483647},{"name":"Strong","priority":1,"clearance":0.39}],"netclass_patterns":[{"netclass":"Strong","pattern":")" +
            pattern + R"("}]}})");
        return run({"--input", in.string(), "--report", "-"});
    };
    for (const auto& [name, net, pat] : std::vector<std::tuple<std::string, std::string, std::string>>{
             {"scoped_ci", "AbC", "(?i:abc)"},
             {"lookbehind", "DEF", "DEF(?<=F)"},
             {"quote_lit", "I.", "I\\\\Q.\\\\E"},
             {"inline_ci", "MM", "M(?i)m"},
             {"posix_cls", "HA", "H[[:alpha:]]"},
             {"pcre_nl", "LZ", "L\\\\R"},
             {"bus_member", "D[0..1]", "(?i:d0)"},
         }) {
        CAPTURE(name, net, pat);
        const auto r = run_case("re_" + name, net, pat);
        CHECK(r.rc == kExitIncomplete);
        CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
        CHECK_THAT(r.out, ContainsSubstring("net class assignments not fully checked: unsupported regex syntax"));
    }
    // Mutually invalid regex (unclosed '(') stays complete and matches literally.
    const auto invalid = run_case("re_invalid_lit", "R(Ω", "R(Ω");
    CHECK(invalid.rc == kExitViolations);
    CHECK_THAT(invalid.out, ContainsSubstring("\"complete\": true"));
    CHECK_THAT(invalid.out, !ContainsSubstring("unsupported regex syntax"));
}

TEST_CASE("cli emits pair_gaps_unchecked and pair_lengths_unchecked in JSON stats", "[cli][diffpair]") {
    Pcb p(false);
    p.edge_rect(-5, -5, 25, 25);
    p.segment(0, 0, 5, 0, 0.2, "F.Cu", "D+");
    p.segment(0, 0.6, 5, 0.6, 0.2, "F.Cu", "D-");
    const auto in = write_board("dp_stats.kicad_pcb", p.str());
    hd::test::write_tmp("dp_stats.kicad_pro",
                        R"({"board":{"design_settings":{"rule_severities":{"track_dangling":"ignore"}}}})");
    hd::test::write_tmp("dp_stats.kicad_dru",
                        "(version 1)\n"
                        "(rule g (constraint diff_pair_gap (min 0.2mm) (max 0.5mm)))\n"
                        "(rule l (constraint diff_pair_uncoupled (max 2mm)))\n");
    const auto clean = run({"--input", in.string(), "--report", "-"});
    CHECK(clean.rc == kExitClean);
    CHECK_THAT(clean.out, ContainsSubstring("\"pair_gaps_unchecked\": 0, \"pair_lengths_unchecked\": 0"));

    // Coordinates outside signed 32-bit nm mark both counters nonzero and report incomplete.
    Pcb big(false);
    big.edge_rect(-5, -5, 25, 25);
    big.segment(-1100, 0, 900, 0, 0.2, "F.Cu", "D+");
    big.segment(-1100, 0.4, 900, 0.4, 0.2, "F.Cu", "D-");
    const auto big_in = write_board("dp_stats_big.kicad_pcb", big.str());
    hd::test::write_tmp("dp_stats_big.kicad_pro",
                        R"({"board":{"design_settings":{"rule_severities":{"track_dangling":"ignore","copper_edge_clearance":"ignore"}}}})");
    hd::test::write_tmp("dp_stats_big.kicad_dru",
                        "(version 1)\n"
                        "(rule g (constraint diff_pair_gap (min 0.2mm) (max 0.5mm)))\n"
                        "(rule l (constraint diff_pair_uncoupled (max 2mm)))\n");
    const auto inc = run({"--input", big_in.string(), "--report", "-"});
    CHECK(inc.rc == kExitIncomplete);
    CHECK_THAT(inc.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(inc.out, !ContainsSubstring("\"pair_gaps_unchecked\": 0"));
    CHECK_THAT(inc.out, !ContainsSubstring("\"pair_lengths_unchecked\": 0"));
}

TEST_CASE("cli: sliver check cannot clear a layer with unread copper text", "[cli][sliver]") {
    Pcb p(false);
    p.raw(R"((gr_text "RF" (layer "B.Cu" knockout)))");
    auto in = hd::test::write_tmp("sliver_text.kicad_pcb", p.str());
    Run r = run({"--input", in.string(), "--no-project", "--only", "copper_sliver", "-v"});
    CHECK(r.rc == kExitIncomplete);
    CHECK_THAT(r.err, ContainsSubstring("copper_sliver not fully checked"));
}

TEST_CASE("cli reports ambiguous length and skew even with an independent finding", "[cli][length]") {
    const auto dir = std::filesystem::path(__FILE__).parent_path() / "kicad";
    const auto in = write_board("route_limits.kicad_pcb", hd::test::read_file(dir / "from_to_cap.kicad_pcb"));
    hd::test::write_tmp("route_limits.kicad_pro", hd::test::read_file(dir / "from_to_cap.kicad_pro"));
    for (const std::string constraint : {"length", "skew"}) {
        const std::string call = "A.fromTo('J?-1', 'U?-1')";
        auto check = [&](const std::string& expr, bool ambiguous) {
            CAPTURE(expr, constraint);
            hd::test::write_tmp("route_limits.kicad_dru",
                "(version 1) (rule route (condition \"" + expr + "\") (constraint " + constraint + " (max 25mm)))"
                " (rule fixed (condition \"A.fromTo('J2-1','U2-1')\") (constraint length (max 9mm)))");
            auto result = run({"--input", in.string(), "--report", "-"});
            CHECK(result.rc == (ambiguous ? kExitIncomplete : kExitViolations));
            CHECK_THAT(result.out, ContainsSubstring("\"rule\": \"fixed\""));
            CHECK_THAT(result.out, ContainsSubstring(ambiguous ? "\"complete\": false" : "\"complete\": true"));
        };
        check(call, true);
        check("A.Type == 'Pad' && " + call, false);
        check("A.NetName == 'FIXED' && " + call, false);
        check("A.fromTo('X','Y') && " + call, false);
    }
}

TEST_CASE("cli fails closed on five-track and nine-track fromTo forks", "[cli]") {
    auto make_fork_board = [](int inner_tracks) {
        std::string pcb =
            "(kicad_pcb (version 20241229) (layers (0 \"F.Cu\" signal) (25 \"Edge.Cuts\" user))\n"
            "  (net 1 \"BRANCH\")\n"
            "  (gr_rect (start -5 -12) (end 25 12) (stroke (width 0.05)) (fill no) (layer \"Edge.Cuts\") (uuid \"e0\"))\n"
            "  (footprint \"U\" (layer \"F.Cu\") (at 0 0) (uuid \"f1\") (property \"Reference\" \"U1\")\n"
            "    (pad \"1\" smd rect (at 0 0) (size 1 20) (layers \"F.Cu\") (net 1 \"BRANCH\") (uuid \"p1\")))\n"
            "  (footprint \"J\" (layer \"F.Cu\") (at 20 0) (uuid \"f2\") (property \"Reference\" \"J1\")\n"
            "    (pad \"1\" smd rect (at 0 0) (size 1 20) (layers \"F.Cu\") (net 1 \"BRANCH\") (uuid \"p2\")))\n"
            "  (segment (start 0 -8) (end 20 -8) (width 0.4) (layer \"F.Cu\") (net 1) (uuid \"outer0\"))\n";
        for (int i = 0; i < inner_tracks; ++i) {
            const double y = -6.0 + i * 1.5;
            pcb += "  (segment (start 0 " + std::to_string(y) + ") (end 20 " + std::to_string(y) +
                   ") (width 0.2) (layer \"F.Cu\") (net 1) (uuid \"in" + std::to_string(i) + "\"))\n";
        }
        pcb += "  (segment (start 0 8) (end 20 8) (width 0.4) (layer \"F.Cu\") (net 1) (uuid \"outer1\"))\n)\n";
        return pcb;
    };
    const auto fork_in = write_board("fork_cap.kicad_pcb", make_fork_board(3));
    hd::test::write_tmp("fork_cap.kicad_pro", "{}");
    hd::test::write_tmp("fork_cap.kicad_dru",
                        "(version 1)\n(rule narrow (condition \"A.Width == 0.2mm && A.fromTo('U1-1','J1-1')\") "
                        "(constraint track_width (min 0.3mm)))\n");
    for (int inner : {3, 7}) {
        hd::test::write_tmp("fork_cap.kicad_pcb", make_fork_board(inner));
        Run r = run({"--input", fork_in.string(), "--report", "-"});
        CHECK(r.rc == kExitIncomplete);
        CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
        CHECK_THAT(r.out, ContainsSubstring("fromTo() selected different items"));
    }
}

TEST_CASE("cli: KiCad 11 placement changes expose shorts and rotated text", "[cli][kicad11]") {
    const auto rules = hd::test::write_tmp("k11_angle.kicad_dru", R"(
        (version 1)
        (rule "rotated" (condition "A.Orientation == 90deg") (constraint text_height (min 2mm)))
        (rule "barred" (condition "A.Orientation == 90deg") (constraint disallow text)))");
    const auto board = R"((kicad_pcb (version 20261031)
        (layers (0 "F.Cu" signal) (2 "B.Cu" signal) (5 "F.SilkS" user) (25 "Edge.Cuts" user))
        (gr_rect (start 0 0) (end 30 30) (layer "Edge.Cuts"))
        (footprint "A" (layer "F.Cu") (transform (translate 10 10) (rotate 90)) (at 5 5)
            (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net "A"))
            (fp_text_box "tx" (start -1 -1) (end 1 1) (angle 0) (layer "F.SilkS")
                (effects (font (size 1 1) (thickness 0.1)))))
        (footprint "B" (layer "F.Cu") (transform (translate 5 5))
            (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net "B")))))";
    for (const std::string type : {"shorting_items", "text_height", "items_not_allowed"}) {
        CAPTURE(type);
        const Run r = run_stdin({"--input", "-", "--no-project", "--rules", rules.string(),
                                 "--only", type, "--report", "-"}, board);
        REQUIRE(r.rc == kExitViolations);
        CHECK_THAT(r.out, ContainsSubstring("\"type\": \"" + type + "\""));
        if (type == "text_height") CHECK_THAT(r.out, ContainsSubstring("\"rule\": \"rotated\""));
    }
}

TEST_CASE("cli: physical clearance on a transformed text box needs glyph geometry", "[cli][kicad11][physical]") {
    const auto board = R"((kicad_pcb (version 20261031)
        (layers (0 "F.Cu" signal) (2 "B.Cu" signal) (35 "F.Fab" user) (33 "B.Fab" user) (25 "Edge.Cuts" user))
        (gr_rect (start 0 0) (end 30 30) (layer Edge.Cuts))
        (footprint F (layer F.Cu) (transform (translate 10 20) (rotate 90))
            (fp_text_box "Box" (start 0 0) (end 6 4) (layer F.Fab) (effects (font (size 1 1)))))))";
    for (const std::string layer : {"F.Fab", "B.Fab"}) {
        CAPTURE(layer);
        const auto rules = hd::test::write_tmp("k11_gap.kicad_dru", "(version 1) (rule gap (layer " + layer +
                                                ") (constraint physical_clearance (min 0.2mm)))");
        const auto r = run_stdin({"--input", "-", "--no-project", "--rules", rules.string(), "--report", "-"}, board);
        CHECK(r.rc == (layer == "F.Fab" ? kExitIncomplete : kExitClean));
        CHECK((r.out.find("physical clearance not fully checked") != std::string::npos) == (layer == "F.Fab"));
    }
}

TEST_CASE("cli: KiCad 11 boards, projects and custom rules fail closed on unchecked features", "[cli][kicad11]") {
    Pcb p(false);
    p.edge_rect(0, 0, 20, 20);
    p.segment(5, 5, 10, 5, 0.25, "F.Cu", "A", "t1")
        .segment(10, 5, 5, 10, 0.25, "F.Cu", "A")
        .segment(5, 10, 5, 5, 0.25, "F.Cu", "A");
    p.raw("(grid_item xy (at 0 0) (spacing 1 1) (extent 10 10) (uuid \"gi\"))");
    p.raw("(drill_map (uuid \"dm\") (layer \"User.Drawings\") (offset 0 0) (size 2) (span all))");
    std::string text = p.str();
    text.replace(text.find("20241229"), 8, "20261031");

    auto clean_pcb = hd::test::write_tmp("k11_clean.kicad_pcb", text);
    hd::test::write_tmp("k11_clean.kicad_pro", R"({"net_settings": {"classes": [{"name": "Default", "clearance": 0.2}], "net_chain_classes": {}, "net_chain_netclasses": {}}})");
    const Run ok = run({"--input", clean_pcb.string(), "--report", "-"});
    CHECK(ok.rc == kExitClean);
    CHECK_THAT(ok.out, ContainsSubstring("\"complete\": true"));

    // KiCad 11 project with net_chain_netclasses (string, array, or object) fails closed (exit 3),
    // while empty arrays and empty objects stay complete (exit 0).
    auto chain_pro = hd::test::write_tmp("k11_chain.kicad_pro",
                                         R"({"net_settings": {"classes": [{"name": "Default", "clearance": 0.2}, {"name": "HV", "clearance": 1.0}], "net_chain_netclasses": {"CH1": "HV"}}})");
    const Run proj_inc = run({"--input", clean_pcb.string(), "--project", chain_pro.string(), "--report", "-", "-v"});
    CHECK(proj_inc.rc == kExitIncomplete);
    CHECK_THAT(proj_inc.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(proj_inc.err, ContainsSubstring("net chain netclass assignments are not applied yet"));

    auto chain_arr_pro = hd::test::write_tmp("k11_chain_arr.kicad_pro",
                                             R"({"net_settings": {"classes": [{"name": "Default", "clearance": 0.2}], "net_chain_netclasses": {"CH1": ["HV"]}}})");
    const Run proj_arr = run({"--input", clean_pcb.string(), "--project", chain_arr_pro.string(), "--report", "-"});
    CHECK(proj_arr.rc == kExitIncomplete);
    CHECK_THAT(proj_arr.out, ContainsSubstring("\"complete\": false"));

    auto chain_obj_pro = hd::test::write_tmp("k11_chain_obj.kicad_pro",
                                             R"({"net_settings": {"classes": [{"name": "Default", "clearance": 0.2}], "net_chain_classes": {"CH1": {"class": "HS"}}}})");
    const Run proj_obj = run({"--input", clean_pcb.string(), "--project", chain_obj_pro.string(), "--report", "-"});
    CHECK(proj_obj.rc == kExitIncomplete);
    CHECK_THAT(proj_obj.out, ContainsSubstring("\"complete\": false"));

    auto chain_empty_pro = hd::test::write_tmp("k11_chain_empty.kicad_pro",
                                               R"({"net_settings": {"classes": [{"name": "Default", "clearance": 0.2}], "net_chain_classes": [], "net_chain_netclasses": {"CH1": []}}})");
    const Run proj_empty = run({"--input", clean_pcb.string(), "--project", chain_empty_pro.string(), "--report", "-"});
    CHECK(proj_empty.rc == kExitClean);
    CHECK_THAT(proj_empty.out, ContainsSubstring("\"complete\": true"));

    // KiCad 11 board whose only unchecked feature is a courtyard ellipse or elliptical arc fails closed (exit 3).
    for (const char* crtyd_item : {
             "(fp_ellipse (center 0 0) (major_radius 2) (minor_radius 1) (rotation_angle 0) (layer \"F.CrtYd\"))",
             "(fp_ellipse_arc (center 0 0) (major_radius 2) (minor_radius 1) (rotation_angle 0) (start_angle 0) (end_angle 90) (layer \"B.CrtYd\"))"}) {
        Pcb ce(false);
        ce.edge_rect(0, 0, 20, 20);
        ce.raw(std::string("(footprint \"L:CE\" (layer \"F.Cu\") (at 10 10) ") + crtyd_item + ")");
        std::string ce_text = ce.str();
        ce_text.replace(ce_text.find("20241229"), 8, "20261031");
        auto ce_pcb = hd::test::write_tmp("k11_crtyd_ellipse.kicad_pcb", ce_text);
        const Run cr = run({"--input", ce_pcb.string(), "--no-project", "--report", "-", "-v"});
        CHECK(cr.rc == kExitIncomplete);
        CHECK_THAT(cr.out, ContainsSubstring("\"complete\": false"));
        CHECK_THAT(cr.out, ContainsSubstring("\"items_not_checked\": 1"));
    }

    // KiCad 11 board with unchecked feature (thieving zone + net_chains) fails closed, and is deterministic across thread counts.
    Pcb inc(false);
    inc.edge_rect(0, 0, 20, 20);
    inc.segment(5, 5, 10, 5, 0.25, "F.Cu", "A", "t1")
        .segment(10, 5, 5, 10, 0.25, "F.Cu", "A")
        .segment(5, 10, 5, 5, 0.25, "F.Cu", "A");
    inc.raw("(zone (net \"\") (layer \"F.Cu\") (uuid \"tz\") (fill yes (mode thieving) (thieving (type dots) (size 0.5) (gap 0.5))) (polygon (pts (xy 12 12) (xy 15 12) (xy 15 15))))");
    inc.raw("(net_chains (net_chain (name \"CH1\") (members (net \"A\"))))");
    std::string inc_text = inc.str();
    inc_text.replace(inc_text.find("20241229"), 8, "20261031");
    auto inc_pcb = hd::test::write_tmp("k11_inc.kicad_pcb", inc_text);
    const Run r1 = run({"--input", inc_pcb.string(), "--no-project", "--report", "-", "--threads", "1"});
    const Run r8 = run({"--input", inc_pcb.string(), "--no-project", "--report", "-", "--threads", "8"});
    CHECK(r1.rc == kExitIncomplete);
    CHECK(r8.rc == kExitIncomplete);
    CHECK_THAT(r1.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(r1.out, ContainsSubstring("\"items_not_checked\": 2"));

    // KiCad 11 custom rule using customProperty() fails closed (not applied -> exit 3).
    auto dru_pcb = hd::test::write_tmp("k11_dru.kicad_pcb", text);
    hd::test::write_tmp("k11_dru.kicad_dru",
                        "(version 1)\n(rule cp (condition \"A.hasCustomProperty('hv')\") (constraint clearance (min 1mm)))\n");
    const Run dru_r = run({"--input", dru_pcb.string(), "--no-project", "--report", "-", "-v"});
    CHECK(dru_r.rc == kExitIncomplete);
    CHECK_THAT(dru_r.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(dru_r.err, ContainsSubstring("hasCustomProperty"));

    // KiCad 11 custom pad unsupported primitive, courtyard line endings, and custom pad line endings fail closed (exit 3).
    for (const char* fp_body : {
             "(pad \"1\" smd custom (at 0 0) (size 1 1) (layers \"F.Cu\") (options (clearance outline) (anchor rect)) "
             "(primitives (gr_ellipse (center 0 0) (major_radius 1) (minor_radius 0.5) (rotation_angle 0))))",
             "(fp_line (start -1 -1) (end 1 -1) (stroke (width 0.05)) (start_shape arrow (length 0.5) (width 0.5)) (layer \"F.CrtYd\"))"
             "(fp_line (start 1 -1) (end 0 1) (stroke (width 0.05)) (layer \"F.CrtYd\"))"
             "(fp_line (start 0 1) (end -1 -1) (stroke (width 0.05)) (layer \"F.CrtYd\"))",
             "(pad \"1\" smd custom (at 0 0) (size 1 1) (layers \"F.Cu\") (options (clearance outline) (anchor rect)) "
             "(primitives (gr_line (start 0 0) (end 2 0) (stroke (width 0.2)) (start_shape arrow (length 0.5) (width 0.5)))))"}) {
        Pcb k11_fp(false);
        k11_fp.edge_rect(0, 0, 20, 20);
        k11_fp.raw(std::string("(footprint \"L:K11FC\" (layer \"F.Cu\") (at 10 10) ") + fp_body + ")");
        std::string fc_text = k11_fp.str();
        fc_text.replace(fc_text.find("20241229"), 8, "20261031");
        auto fc_pcb = hd::test::write_tmp("k11_fail_closed.kicad_pcb", fc_text);
        CAPTURE(fp_body);
        const Run fc = run({"--input", fc_pcb.string(), "--no-project", "--report", "-", "-v"});
        CHECK(fc.rc == kExitIncomplete);
        CHECK_THAT(fc.out, ContainsSubstring("\"complete\": false"));
        CHECK_THAT(fc.out, ContainsSubstring("\"items_not_checked\": 1"));
    }
}

TEST_CASE("cli: KiCad 11 notes survive --only", "[cli][kicad11]") {
    const auto file = (fs::path(HD_SOURCE_DIR) / "fuzz/corpus/kicad11.kicad_pcb").string();
    for (const bool selected : {false, true}) {
        CAPTURE(selected);
        std::vector<std::string> args{"--threads", "8", "--no-project"};
        if (selected) args.insert(args.end(), {"--only", "track_width"});
        auto once = args;
        once.insert(once.end(), {"--input", file, "--report", "-"});
        const Run checked = run(once);
        REQUIRE(checked.rc == kExitIncomplete);
        CHECK_THAT(checked.out, ContainsSubstring("\"complete\": false"));
        CHECK_THAT(checked.out, ContainsSubstring("\"items_not_checked\": 11"));
    }
}

TEST_CASE("cli: KiCad 11 generated tables on disabled copper, Edge.Cuts or silk make the check incomplete", "[cli][kicad11]") {
    for (const std::string layer : {"In1.Cu", "Edge.Cuts", "F.SilkS"}) {
        CAPTURE(layer);
        Pcb p(false);
        p.edge_rect(0, 0, 20, 20);
        p.raw("(drill_chart (layer " + layer + "))"
              "(stackup_table (layer F.SilkS) (cells (table_cell x (layer " + layer + "))))");
        const auto r = run_stdin({"--input", "-", "--no-project", "--report", "-"}, p.str());
        CHECK(r.rc == kExitIncomplete);
        CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
        CHECK_THAT(r.out, ContainsSubstring("\"items_not_checked\": 2"));
    }
}

TEST_CASE("cli: --creepage-table writes deterministic CSV across thread counts and agrees with report", "[cli][creepage_table]") {
    const auto board = fs::path(HD_TEST_KICAD) / "creep_gap.kicad_pcb";
    const auto csv_path = hd::test::tmp_dir() / "creep_table_out.csv";
    const auto rep_path = hd::test::tmp_dir() / "creep_table_rep.json";

    for (const char* mode : {"", "--creepage-kicad"}) {
        CAPTURE(mode);
        std::string baseline_csv;
        for (const char* threads : {"1", "2", "4", "8"}) {
            fs::remove(csv_path);
            fs::remove(rep_path);
            std::vector<std::string> args{"--input", board.string(), "--threads", threads,
                                          "--report", rep_path.string(), "--creepage-table", csv_path.string()};
            if (*mode) args.push_back(mode);
            const Run r = run(args);
            CHECK(r.rc == kExitViolations);
            const std::string text = hd::test::read_file(csv_path);
            CHECK_THAT(text, ContainsSubstring("rule,net_a,net_b,required_mm,distance_mm,margin_mm,layer\n"));
            CHECK(text.find('\r') == std::string::npos);
            if (baseline_csv.empty()) {
                baseline_csv = text;
                // Every creepage violation distance in the JSON report must appear in the table.
                const Json rep = parse_json(hd::test::read_file(rep_path));
                std::size_t found = 0;
                for (const Json& v : rep.object.at("violations").array) {
                    if (v.object.at("type").string != "creepage") continue;
                    ++found;
                    const auto& items = v.object.at("items").array;
                    REQUIRE(items.size() == 2);
                    auto a = items[0].object.at("net").string, b = items[1].object.at("net").string;
                    if (b < a) std::swap(a, b);
                    const double required = v.object.at("required").number, actual = v.object.at("actual").number;
                    std::ostringstream row;
                    row << v.object.at("rule").string << ',' << a << ',' << b << ',' << std::fixed << std::setprecision(6)
                        << required << ',' << actual << ',' << actual - required << ',';
                    CHECK_THAT(text, ContainsSubstring(row.str()));
                }
                CHECK(found > 0);
            } else {
                CHECK(text == baseline_csv);
            }
        }
        // The choice of report format and the selection of creepage alone leave the table unchanged.
        for (const char* format : {"json", "sarif", "kicad-json", "kicad-report"}) {
            CAPTURE(format);
            std::vector<std::string> args{"--input", board.string(), "--only", "creepage", "--report", "-",
                                          "--format", format, "--creepage-table", csv_path.string()};
            if (*mode) args.push_back(mode);
            fs::remove(csv_path);
            const Run r = run(args);
            CHECK(r.rc == kExitViolations);
            CHECK_FALSE(r.out.empty());
            CHECK_THAT(r.out, !ContainsSubstring("rule,net_a,net_b,"));
            CHECK(hd::test::read_file(csv_path) == baseline_csv);
        }
        // Writing to stdout ("-") suppresses summary and matches the file byte for byte.
        std::vector<std::string> stdout_args{"--input", board.string(), "--threads", "1", "--creepage-table", "-"};
        if (*mode) stdout_args.push_back(mode);
        const Run std_run = run(stdout_args);
        CHECK(std_run.rc == kExitViolations);
        CHECK(std_run.out == baseline_csv);
    }

    // Header-only CSV when creepage is disabled or not selected; exit code is unchanged.
    fs::remove(csv_path);
    const Run no_creep = run({"--input", board.string(), "--no-creepage", "--creepage-table", csv_path.string()});
    CHECK(hd::test::read_file(csv_path) == "rule,net_a,net_b,required_mm,distance_mm,margin_mm,layer\n");
    CHECK(no_creep.rc == run({"--input", board.string(), "--no-creepage"}).rc);

    fs::remove(csv_path);
    const Run only_clr = run({"--input", board.string(), "--only", "clearance", "--creepage-table", csv_path.string()});
    CHECK(hd::test::read_file(csv_path) == "rule,net_a,net_b,required_mm,distance_mm,margin_mm,layer\n");
    CHECK(only_clr.rc == run({"--input", board.string(), "--only", "clearance"}).rc);

    // --help mentions --creepage-table.
    CHECK_THAT(run({"--help"}).out, ContainsSubstring("--creepage-table FILE"));
    fs::remove(csv_path);
    fs::remove(rep_path);
}

TEST_CASE("cli: creepage margins keep the sign of a sub-nm shortfall", "[cli][creepage_table]") {
    const auto board = fs::path(HD_TEST_KICAD) / "creep_ties.kicad_pcb";
    for (bool kicad : {false, true}) {
        CAPTURE(kicad);
        std::vector<std::string> args{"--input", board.string(), "--creepage-table", "-"};
        if (kicad) args.push_back("--creepage-kicad");
        const Run r = run(args);
        REQUIRE(r.rc == kExitViolations);
        // Only the KiCad model rounds the centre distance for circles and segment ends.
        const std::string margin = kicad ? "0.000000" : "-0.000000";
        CHECK_THAT(r.out, ContainsSubstring("all,A1,B1,0.400000,0.400000," + margin + ",B.Cu\n"));
        CHECK_THAT(r.out, ContainsSubstring("all,C1,D1,0.400000,0.400000," + margin + ",F.Cu\n"));
        CHECK_THAT(r.out, ContainsSubstring("all,E1,F1,0.400000,0.400000,-0.000000,F.Cu\n"));
        CHECK_THAT(r.out, ContainsSubstring("all,E0,F0,0.400000,0.399999,-0.000001,F.Cu\n"));
        args.insert(args.end(), {"--threads", "1"});
        CHECK(run(args).out == r.out);
    }
}

TEST_CASE("cli: --creepage-table - reports write and flush failures", "[cli][creepage_table]") {
    const auto board = write_board("cli_table_clean.kicad_pcb", Pcb{}.str());
    const std::vector<std::string> args{"--input", board.string(), "--creepage-table", "-"};
    const Run clean = run(args);
    REQUIRE(clean.rc == kExitClean);
    struct FailedFlush : std::stringbuf {
        int sync() override { return -1; }
    } buffer;
    std::ostream out(&buffer);
    std::ostringstream err;
    SECTION("buffered output fails only at flush") {
        CHECK(run_cli(args, out, err) == kExitError);
        CHECK(buffer.str() == clean.out);
    }
    SECTION("the first write fails") {
        struct Blocked : std::streambuf {} blocked;
        out.rdbuf(&blocked);
        CHECK(run_cli(args, out, err) == kExitError);
    }
    CHECK_THAT(err.str(), ContainsSubstring("cannot write --creepage-table to stdout"));
}

TEST_CASE("cli: --creepage-table protects inputs, report, baseline and temporary files", "[cli][creepage_table]") {
    const auto board = hd::test::write_tmp("ct_guard.kicad_pcb", bad_board());
    const auto pro = hd::test::write_tmp("ct_guard.kicad_pro", "{}");
    const auto dru = hd::test::write_tmp("ct_guard.kicad_dru", "(version 1)\n(rule g (constraint creepage (min 2mm)))\n");
    const auto alt_pro = hd::test::write_tmp("ct_alt.kicad_pro", "{}");
    const auto alt_dru = hd::test::write_tmp("ct_alt.kicad_dru", "(version 1)\n(rule g (constraint creepage (min 2mm)))\n");
    const auto base = hd::test::write_tmp("ct_base.json", "baseline must not be overwritten");
    const auto rep = hd::test::tmp_dir() / "ct_rep.json";
    const auto table = hd::test::tmp_dir() / "ct_table.csv";
    const fs::path table_tmp = table.string() + ".hyperdrc-tmp";
    fs::remove(rep);
    fs::remove(table);
    fs::remove(table_tmp);

    // Missing or empty argument.
    CHECK(run({"--input", board.string(), "--creepage-table"}).rc == kExitUsage);
    CHECK(run({"--input", board.string(), "--creepage-table", ""}).rc == kExitUsage);

    for (const auto& args : std::vector<std::vector<std::string>>{
             {"--input", board.string(), "--format", "json", "--creepage-table", table.string()}}) {
        const Run r = run(args);
        CHECK(r.rc == kExitUsage);
        CHECK(r.out.empty());
        CHECK_FALSE(fs::exists(table));
    }
    // Cannot share stdout with --report -.
    {
        const Run r = run({"--input", board.string(), "--report", "-", "--creepage-table", "-"});
        CHECK(r.rc == kExitUsage);
        CHECK_THAT(r.err, ContainsSubstring("cannot both write to stdout"));
    }

    const Run collision = run({"--input", board.string(), "--report", rep.string(), "--creepage-table", rep.string()});
    CHECK(collision.rc == kExitUsage);
    CHECK_THAT(collision.err, ContainsSubstring("must not name the same file as --report"));
    CHECK_FALSE(fs::exists(rep));

    // The writer appends a process ID and sequence number. The old fixed suffix is a valid name.
    for (const auto& flag : {"--report", "--creepage-table"}) {
        hd::test::write_tmp(table_tmp.filename().string(), "(version 1)\n");
        CHECK(run({"--input", board.string(), "--rules", table_tmp.string(), flag, table.string()}).rc == kExitViolations);
        CHECK(hd::test::read_file(table_tmp) == "(version 1)\n");
        fs::remove(table);
        fs::remove(table_tmp);
    }

    // Filesystem-level aliasing (ASCII case, Unicode case, Unicode NFD/NFC) must be rejected before
    // writing when the OS treats the two paths as the same file, while distinct names continue to work.
    struct AliasPair {
        const char* first;
        const char* second;
    };
    const AliasPair alias_pairs[] = {
        {"CaseOut", "caseout"},
        {"R\xC3\x89SUM\xC3\x89", "r\xC3\xA9sum\xC3\xA9"},         // RÉSUMÉ vs résumé (UTF-8)
        {"caf\xC3\xA9", "cafe\xCC\x81"},                          // café (NFC) vs cafe + U+0301 (NFD)
    };
    for (const auto& pair : alias_pairs) {
        CAPTURE(pair.first, pair.second);
        const auto a = hd::test::tmp_dir() / pair.first;
        const auto b = hd::test::tmp_dir() / pair.second;
        fs::remove(a);
        fs::remove(b);
        const auto probe_a = hd::test::write_tmp(std::string("p_") + pair.first, "x");
        const auto probe_b = hd::test::tmp_dir() / (std::string("p_") + pair.second);
        std::error_code pec;
        const bool aliases = fs::exists(probe_b, pec) && !pec && fs::equivalent(probe_a, probe_b, pec) && !pec;
        fs::remove(probe_a, pec);

        const Run r = run({"--input", board.string(), "--report", a.string(), "--creepage-table", b.string()});
        if (aliases) {
            CHECK(r.rc == kExitUsage);
            CHECK_THAT(r.err, ContainsSubstring("must not name the same file as --report"));
            CHECK_FALSE(fs::exists(a));
            CHECK_FALSE(fs::exists(b));

            // An existing file at one alias must stay untouched when the other alias collides with it.
            hd::test::write_tmp(pair.first, "keep existing");
            const Run r_keep = run({"--input", board.string(), "--report", a.string(), "--creepage-table", b.string()});
            CHECK(r_keep.rc == kExitUsage);
            CHECK_THAT(r_keep.err, ContainsSubstring("must not name the same file as --report"));
            CHECK(hd::test::read_file(a) == "keep existing");
            fs::remove(a);
        } else {
            CHECK(r.rc == kExitViolations);
            CHECK(fs::exists(a));
            CHECK(fs::exists(b));
            CHECK_THAT(hd::test::read_file(a), ContainsSubstring("\"violations\""));
            CHECK_THAT(hd::test::read_file(b), ContainsSubstring("rule,net_a,net_b,"));
            fs::remove(a);
            fs::remove(b);
        }
    }

    // Distinct non-existent names in the same directory still write both JSON and CSV cleanly.
    {
        const auto a = hd::test::tmp_dir() / "ct_distinct_a";
        const auto b = hd::test::tmp_dir() / "ct_distinct_b";
        fs::remove(a);
        fs::remove(b);
        const Run r = run({"--input", board.string(), "--report", a.string(), "--creepage-table", b.string()});
        CHECK(r.rc == kExitViolations);
        CHECK_THAT(hd::test::read_file(a), ContainsSubstring("\"violations\""));
        CHECK_THAT(hd::test::read_file(b), ContainsSubstring("rule,net_a,net_b,"));
        fs::remove(a);
        fs::remove(b);
    }

#if !defined(_WIN32)
    // A dangling symlink at --creepage-table pointing to --report must be caught at preflight
    // without touching either path.
    {
        const auto target = hd::test::tmp_dir() / "ct_sym_target.json";
        const auto link = hd::test::tmp_dir() / "ct_sym_link.csv";
        fs::remove(target);
        fs::remove(link);
        fs::create_symlink(target, link);
        const Run r = run({"--input", board.string(), "--report", target.string(), "--creepage-table", link.string()});
        CHECK(r.rc == kExitUsage);
        CHECK_THAT(r.err, ContainsSubstring("must not name the same file as --report"));
        CHECK_FALSE(fs::exists(target));
        CHECK(fs::is_symlink(fs::symlink_status(link)));
        fs::remove(link);
        fs::remove(target);
    }

    // Dangling sidecar symlinks (.kicad_pro and .kicad_dru) must be protected against exact names,
    // filesystem case aliases, missing targets in another directory, and symlinked parent directories.
    {
        const auto sdir = hd::test::tmp_dir() / "ct_dangling_sidecars";
        fs::remove_all(sdir);
        fs::create_directories(sdir / "sub");
        fs::create_directory_symlink("sub", sdir / "alias");
        const auto sboard = sdir / "demo.kicad_pcb";
        {
            std::ofstream os(sboard, std::ios::binary);
            os << bad_board();
        }
        const auto probe_u = sdir / "CaseProbe";
        {
            std::ofstream os(probe_u, std::ios::binary);
            os << "x";
        }
        std::error_code pec;
        const bool ci = fs::exists(sdir / "caseprobe", pec) && !pec && fs::equivalent(probe_u, sdir / "caseprobe", pec) && !pec;
        fs::remove(probe_u, pec);

        for (const char* ext : {"kicad_pro", "kicad_dru"}) {
            const auto sidecar = sdir / (std::string("demo.") + ext);
            const auto target = sdir / "sub" / (std::string("saved.") + ext);
            fs::remove(sidecar);
            fs::remove(target);
            fs::create_symlink(fs::path("sub") / (std::string("saved.") + ext), sidecar);

            std::vector<fs::path> blocked{
                sidecar,
                target,
                sdir / "alias" / (std::string("saved.") + ext),
            };
            if (ci) {
                std::string upper = std::string("DEMO.") + ext;
                for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                blocked.push_back(sdir / upper);
                std::string tupper = std::string("SAVED.") + ext;
                for (char& c : tupper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                blocked.push_back(sdir / "sub" / tupper);
            }
            for (const char* flag : {"--report", "--creepage-table"}) {
                for (const auto& out_path : blocked) {
                    CAPTURE(ext, flag, out_path);
                    const Run r = run({"--input", sboard.string(), flag, out_path.string()});
                    CHECK(r.rc == kExitUsage);
                    CHECK_THAT(r.err, ContainsSubstring("must not name"));
                    CHECK(fs::is_symlink(fs::symlink_status(sidecar)));
                    CHECK_FALSE(fs::exists(sidecar));
                    CHECK_FALSE(fs::exists(target));
                }
            }
            fs::remove(sidecar);
        }

        // Symlink loop fails closed for both output paths and sidecars.
        const auto loop_a = sdir / "loop_a";
        const auto loop_b = sdir / "loop_b";
        fs::create_symlink("loop_b", loop_a);
        fs::create_symlink("loop_a", loop_b);
        for (const char* flag : {"--report", "--creepage-table"}) {
            const Run r = run({"--input", sboard.string(), flag, loop_a.string()});
            CHECK(r.rc == kExitError);
            CHECK_THAT(r.err, ContainsSubstring("cannot resolve symbolic link"));
        }
        // Symlink loop on a sidecar also fails closed without writing output.
        const auto loop_dru = sdir / "demo.kicad_dru";
        const auto out_ok = sdir / "out_loop.csv";
        fs::create_symlink("loop_a", loop_dru);
        const Run r_side = run({"--input", sboard.string(), "--creepage-table", out_ok.string()});
        CHECK(r_side.rc == kExitError);
        CHECK_THAT(r_side.err, ContainsSubstring("cannot resolve symbolic link"));
        CHECK_FALSE(fs::exists(out_ok));
        fs::remove(loop_dru);
        fs::remove(loop_a);
        fs::remove(loop_b);
        fs::remove_all(sdir);
    }

    // POSIX ".." after a directory symlink (alias/../file where alias -> real/sub) must resolve
    // alias before applying ".." for board, project, rules, output-vs-output, and dangling link targets.
    {
        const auto ddir = hd::test::tmp_dir() / "ct_dotdot_symlink";
        fs::remove_all(ddir);
        fs::create_directories(ddir / "real" / "sub");
        fs::create_directory_symlink(fs::path("real") / "sub", ddir / "alias");
        const auto dboard = ddir / "real" / "via.kicad_pcb";
        const auto dpro = ddir / "real" / "via.kicad_pro";
        const auto ddru = ddir / "real" / "via.kicad_dru";
        {
            std::ofstream os(dboard, std::ios::binary);
            os << bad_board();
        }
        {
            std::ofstream os(dpro, std::ios::binary);
            os << "{}";
        }
        {
            std::ofstream os(ddru, std::ios::binary);
            os << "(version 1)\n(rule g (constraint creepage (min 2mm)))\n";
        }
        const auto dboard_orig = hd::test::read_file(dboard);
        const auto dpro_orig = hd::test::read_file(dpro);
        const auto ddru_orig = hd::test::read_file(ddru);

        for (const char* flag : {"--report", "--creepage-table"}) {
            for (const char* ext : {"kicad_pcb", "kicad_pro", "kicad_dru"}) {
                const auto dest = ddir / "alias" / ".." / (std::string("via.") + ext);
                CAPTURE(flag, ext, dest);
                const Run r = run({"--input", dboard.string(), flag, dest.string()});
                CHECK(r.rc == kExitUsage);
                CHECK_THAT(r.err, ContainsSubstring("must not name"));
            }
        }
        CHECK(hd::test::read_file(dboard) == dboard_orig);
        CHECK(hd::test::read_file(dpro) == dpro_orig);
        CHECK(hd::test::read_file(ddru) == ddru_orig);

        // Output-vs-output collision through alias/..
        {
            const auto rep_real = ddir / "real" / "via.json";
            const auto tbl_alias = ddir / "alias" / ".." / "via.json";
            const Run r = run({"--input", dboard.string(), "--report", rep_real.string(), "--creepage-table", tbl_alias.string()});
            CHECK(r.rc == kExitUsage);
            CHECK_THAT(r.err, ContainsSubstring("must not name the same file as --report"));
            CHECK_FALSE(fs::exists(rep_real));
        }

        // Dangling rules symlink whose target uses ../alias/../via.link
        {
            fs::remove(ddru);
            fs::create_symlink("../alias/../via.link", ddru);
            const auto link_target = ddir / "real" / "via.link";
            for (const char* flag : {"--report", "--creepage-table"}) {
                CAPTURE(flag);
                const Run r = run({"--input", dboard.string(), flag, link_target.string()});
                CHECK(r.rc == kExitUsage);
                CHECK_THAT(r.err, ContainsSubstring("must not name"));
                CHECK_FALSE(fs::exists(link_target));
                CHECK(fs::is_symlink(fs::symlink_status(ddru)));
            }
        }
        fs::remove_all(ddir);
    }
#endif

    // Protect the board, both sets of project and rule files, the netlist and the baseline.
    const auto netlist = hd::test::write_tmp("ct_netlist.net", "do not overwrite");
    for (bool pipe : {false, true}) {
        const std::vector<std::string> args{"--input", pipe ? "-" : board.string(), "--netlist", netlist.string(),
                                            "--project", alt_pro.string(),
                                            "--rules", alt_dru.string(), "--baseline", base.string(),
                                            "--creepage-table", table.string()};
        for (const auto& file : {board, pro, dru, alt_pro, alt_dru, base, netlist}) {
            if (pipe && (file == board || file == pro || file == dru)) continue;
            const auto original = hd::test::read_file(file);
            CAPTURE(pipe, file);
            fs::create_hard_link(file, table);
            const Run r = pipe ? run_stdin(args, bad_board()) : run(args);
            CHECK(r.rc == kExitUsage);
            CHECK_THAT(r.err, ContainsSubstring("--creepage-table must not name"));
            CHECK(hd::test::read_file(file) == original);
            fs::remove(table);
        }
    }

    hd::test::write_tmp(table_tmp.filename().string(), "keep me");
    CHECK(run({"--input", board.string(), "--creepage-table", table.string()}).rc == kExitViolations);
    CHECK(hd::test::read_file(table_tmp) == "keep me");
    CHECK(fs::exists(table));
    fs::remove(table);
    fs::remove(table_tmp);

    // Unwritable destination (an existing directory) fails cleanly and removes its temp file.
    const auto dir = hd::test::tmp_dir() / "ct_is_a_dir";
    fs::create_directories(dir);
    const Run bad_dest = run({"--input", board.string(), "--creepage-table", dir.string()});
    CHECK(bad_dest.rc == kExitError);
    CHECK_THAT(bad_dest.err, ContainsSubstring("cannot write"));
    bool leftover = false;
    for (const auto& entry : fs::directory_iterator(dir.parent_path()))
        if (entry.path().filename().string().starts_with("ct_is_a_dir.hyperdrc-tmp-")) leftover = true;
    CHECK_FALSE(leftover);
    fs::remove(dir);
}

TEST_CASE("cli applies silk rules for extra target layers and fails closed on unsupported targets", "[cli][silk]") {
    const auto in = hd::test::write_tmp("silk_rule.kicad_pcb", R"((kicad_pcb
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (35 F.Fab user))
        (gr_rect (start -5 -5) (end 25 25) (layer Edge.Cuts) (width 0.05))
          (gr_line (start 0 0) (end 1 1) (width 0.1) (layer F.SilkS))
        (footprint X (layer F.Cu) (at 5 0)
            (fp_line (start 0 0) (end 1 0) (width 0.1) (layer F.Fab)))))");
    hd::test::write_tmp("silk_rule.kicad_dru", "(version 1)(rule fab (layer F.Fab) (constraint silk_clearance (min 0.2mm)))");
    CHECK(run({"--input", in.string(), "--no-project"}).rc == kExitClean);
    const auto bad = hd::test::write_tmp("silk_rule_bad.kicad_pcb", R"((kicad_pcb
        (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (35 F.Fab user))
        (gr_rect (start -5 -5) (end 25 25) (layer Edge.Cuts) (width 0.05))
          (gr_line (start 0 0) (end 1 1) (width 0.1) (layer F.SilkS))
        (gr_text "A" (at 5 0) (layer F.Fab) (effects (font (face "outline"))))))");
    hd::test::write_tmp("silk_rule_bad.kicad_dru", "(version 1)(rule fab (layer F.Fab) (constraint silk_clearance (min 0.2mm)))");
    const Run report = run({"--input", bad.string(), "--no-project", "-v"});
    CHECK(report.rc == kExitIncomplete);
    CHECK_THAT(report.err, ContainsSubstring("silk overlap with unsupported items on F.Fab not fully checked"));
    hd::test::write_tmp("silk_rule_bad.kicad_dru", "(version 1)(rule front (layer F.SilkS) (constraint silk_clearance (min 0.2mm)))");
    CHECK(run({"--input", bad.string(), "--no-project"}).rc == kExitClean);
}

TEST_CASE("The shared arc converter completes a healed mask without a contact", "[cli][silk][mask]") {
    const auto input = hd::test::write_tmp("cli_mask_arcs.kicad_pcb", R"(
        (kicad_pcb (version 20241229)
          (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (1 F.Mask user))
          (setup (solder_mask_min_width 0.2))
          (gr_rect (start -5 -5) (end 25 25) (layer Edge.Cuts) (width 0.05))
          (gr_line (start 1 1) (end 2 1) (width 0.2) (layer F.SilkS))
          (gr_arc (start 10 0) (mid 11 1) (end 12 0) (width 0.2) (layer F.Mask))
          (gr_arc (start 14 0) (mid 15 1) (end 16 0) (width 0.2) (layer F.Mask))))");
    const auto r = run({"--input", input.string(), "--report", "-", "-q"});
    CHECK(r.rc == kExitClean);
    CHECK_THAT(r.out, ContainsSubstring("\"complete\": true"));
    CHECK_THAT(r.out, ContainsSubstring("\"mask_faces_unchecked\": 0"));
    CHECK(r.out.find("could not construct the healed mask") == std::string::npos);
}

TEST_CASE("A custom cubic without a silk contact still needs a geometry check", "[cli][silk][mask]") {
    const auto input = hd::test::write_tmp("cli_mask_cubic.kicad_pcb", R"(
        (kicad_pcb (version 20241229)
          (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (1 F.Mask user))
          (setup (solder_mask_min_width 0.2))
          (gr_rect (start -5 -5) (end 25 25) (layer Edge.Cuts) (width 0.05))
          (gr_line (start 1 1) (end 2 1) (width 0.2) (layer F.SilkS))
          (footprint X (layer F.Cu) (at 10 10)
            (pad 1 smd custom (at 0 0) (size 0.4 0.4) (layers F.Cu F.Mask)
              (options (anchor circle))
              (primitives (gr_curve (pts (xy 0 0) (xy 1 1) (xy 1 2) (xy 2 1)) (width 0.1)))))))");
    const auto r = run({"--input", input.string(), "--report", "-", "-q"});
    CHECK(r.rc == kExitIncomplete);
    CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(r.out, ContainsSubstring("\"mask_faces_unchecked\": 1"));
    CHECK_THAT(r.out, ContainsSubstring("custom pad Bezier curve read as its control points"));
}

TEST_CASE("An out-of-range mask opening keeps the report incomplete", "[cli][silk][mask]") {
    const auto in = hd::test::write_tmp("cli_mask_range.kicad_pcb", R"(
        (kicad_pcb (version 20241229)
          (layers (0 F.Cu signal) (2 B.Cu signal) (5 F.SilkS user) (1 F.Mask user))
          (setup (solder_mask_min_width 0.2))
          (gr_line (start 1 1) (end 2 1) (width 0.2) (layer F.SilkS))
          (gr_rect (start -5 -5) (end 25 25) (layer Edge.Cuts) (width 0.05))
          (gr_line (start 2146 1) (end 2147.4 1) (width 0.2) (layer F.Mask))))");
    const auto r = run({"--input", in.string(), "--report", "-", "-q"});
    CHECK(r.rc == kExitIncomplete);
    CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(r.out, ContainsSubstring("\"mask_faces_unchecked\": 1"));
    CHECK_THAT(r.out, ContainsSubstring("could not construct the healed mask"));
    CHECK_THAT(r.out, ContainsSubstring("silk_over_copper not fully checked"));
}

TEST_CASE("cli reports missing copper text geometry as incomplete", "[cli][text]") {
    for (const auto& item : {
             R"((gr_text "A" (at 5 5) (layer F.Cu knockout)))",
             R"((gr_text "A" (at 5 5) (layer F.Cu) (effects (font (face "outline") (size 1 1)))))",
             R"((gr_text_box "A" (start 1 1) (end 6 6) (angle 30) (layer F.Cu)))"}) {
        Pcb p(false);
        p.raw(R"((gr_rect (start -5 -5) (end 25 25) (layer Edge.Cuts) (width 0.05)))");
        p.raw(item);
        const auto in = hd::test::write_tmp("incomplete_text.kicad_pcb", p.str());
        const auto r = run({"--input", in.string(), "--no-project", "--report", "-", "-q"});
        CHECK(r.rc == kExitIncomplete);
        CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
    }
}

TEST_CASE("cli: KiCad 11 generated documentation tables run text and disallow-text checks", "[cli][kicad11]") {
    const std::string pcb = R"PCB((kicad_pcb (version 20261031) (generator pcbnew)
        (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (37 "F.SilkS" user) (44 "Edge.Cuts" user) (49 "F.Fab" user))
        (gr_rect (start 0 0) (end 20 20) (stroke (width 0.1)) (layer "Edge.Cuts"))
        (drill_chart (uuid "00000000-0000-0000-0000-0000000000dc") (layer "F.Fab")
            (cells (table_cell "small" (at 5 5) (layer "F.Fab") (effects (font (size 0.1 0.1) (thickness 0.05))))))
        (stackup_table (uuid "00000000-0000-0000-0000-000000000057") (layer "F.SilkS")
            (cells (table_cell "tiny" (at 10 10) (layer "F.SilkS") (effects (font (size 0.1 0.1) (thickness 0.05)))))))
    )PCB";
    const auto dru = hd::test::write_tmp("gen_table_checks.kicad_dru",
                                         "(version 1)\n"
                                         "(rule fab_height (layer \"F.Fab\") (constraint text_height (min 0.5mm)))\n"
                                         "(rule no_text (layer \"F.Fab\") (condition \"A.Type == 'Table'\") (constraint disallow text))\n");
    const auto full = run_stdin({"--input", "-", "--no-project", "--rules", dru.string(), "--report", "-"}, pcb);
    CHECK(full.rc == kExitViolations);
    CHECK_THAT(full.out, ContainsSubstring("\"items_not_checked\": 1"));
    CHECK_THAT(full.out, ContainsSubstring("stackup_table on F.SilkS: silkscreen clearance not fully checked"));
    CHECK_THAT(full.out, ContainsSubstring("\"text_height\": 2"));
    CHECK_THAT(full.out, ContainsSubstring("\"items_not_allowed\": 1"));

    const auto only_text = run_stdin({"--input", "-", "--no-project", "--rules", dru.string(), "--only", "text_height", "--report", "-"}, pcb);
    CHECK_THAT(only_text.out, ContainsSubstring("\"text_height\": 2"));

    const auto only_disallow = run_stdin({"--input", "-", "--no-project", "--rules", dru.string(), "--only", "items_not_allowed", "--report", "-"}, pcb);
    CHECK(only_disallow.rc == kExitViolations);
    CHECK_THAT(only_disallow.out, ContainsSubstring("\"items_not_allowed\": 1"));
}

TEST_CASE("cli: KiCad 11 footprint line endings count unchecked courtyards and net ties", "[cli][kicad11]") {
    Pcb p(false);
    p.edge_rect(0, 0, 20, 20);
    p.raw(R"X(
        (footprint "NT" (layer "F.Cu") (at 5 5) (net_tie_pad_groups "1,2")
            (pad "1" smd rect (at -1 0) (size 0.5 0.5) (layers "F.Cu"))
            (pad "2" smd rect (at 1 0) (size 0.5 0.5) (layers "F.Cu"))
            (fp_line (start -1 0) (end 1 0) (stroke (width 0.2)) (start_shape arrow) (layer "F.Cu"))
            (fp_line (start -2 -2) (end 2 2) (stroke (width 0.1)) (end_shape arrow) (layer "F.CrtYd")))
    )X");
    const auto r = run_stdin({"--input", "-", "--no-project", "--report", "-"}, p.str());
    CHECK(r.rc == kExitIncomplete);
    CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(r.out, ContainsSubstring("\"courtyards_not_checked\": 1"));
    CHECK_THAT(r.out, ContainsSubstring("\"net_ties_not_checked\": 1"));
}

TEST_CASE("cli: --creepage-table writes deterministic CSV matching findings and handles errors", "[cli][creepage][creepage_table]") {
    CHECK_THAT(run({"--help"}).out, ContainsSubstring("--creepage-table"));

    // Usage errors.
    auto usage = [](std::vector<std::string> a, const std::string& msg) {
        Run r = run(a);
        CHECK(r.rc == kExitUsage);
        CHECK_THAT(r.err, ContainsSubstring(msg));
    };
    usage({"--input", "x", "--creepage-table"}, "--creepage-table needs a file");
    usage({"--input", "x", "--report", "-", "--creepage-table", "-"}, "cannot both write to stdout");

    Pcb p(false);
    p.edge_rect(0, 0, 60, 30);
    p.segment(5, 5, 15, 5, 0.2, "F.Cu", "HV").segment(5, 10, 15, 10, 0.2, "F.Cu", "LV");  // 4.8 < 6 (fail)
    p.segment(25, 5, 35, 5, 0.2, "F.Cu", "A").segment(25, 10, 35, 10, 0.2, "F.Cu", "B");  // 4.8 >= 2 (pass)
    p.raw("(footprint \"L:S1\" (layer \"F.Cu\") (at 45 15) (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net \"S1\")))");
    p.raw("(footprint \"L:S2\" (layer \"F.Cu\") (at 50 15) (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net \"S2\")))");
    p.raw("(gr_rect (start 47 5) (end 48 25) (layer \"Edge.Cuts\") (uuid \"slot\"))");
    auto in = hd::test::write_tmp("cli_ctable.kicad_pcb", p.str());
    auto dru = hd::test::write_tmp(
        "cli_ctable.kicad_dru",
        "(version 1)\n"
        "(rule base (constraint creepage (min 2mm)))\n"
        "(rule hv (condition \"A.NetName == 'HV' || B.NetName == 'HV'\") (constraint creepage (min 6mm)))\n"
        "(rule pads (condition \"A.Type == 'Pad' && (A.NetName == 'A' || A.NetName == 'S1')\") (constraint creepage (min 6mm)))\n");
    auto rep = hd::test::tmp_dir() / "cli_ctable.json";
    auto tbl = hd::test::tmp_dir() / "cli_ctable.csv";
    fs::remove(rep);
    fs::remove(tbl);

    // Overwrite guards: input, project, dru, and report.
    usage({"--input", in.string(), "--creepage-table", in.string()}, "must not name the input");
    usage({"--input", in.string(), "--creepage-table", hd::test::project_path(in).string()}, "must not name the input");
    usage({"--input", in.string(), "--creepage-table", dru.string()}, "must not name the input");
    usage({"--input", in.string(), "--report", rep.string(), "--creepage-table", rep.string()}, "same file as --report");

    // Unwritable target: missing directory and directory in the way.
    auto bad = hd::test::tmp_dir() / "no-such-ctable-dir" / "t.csv";
    Run w = run({"--input", in.string(), "--no-project", "--creepage-table", bad.string()});
    CHECK(w.rc == kExitError);
    CHECK_THAT(w.err, ContainsSubstring("cannot write"));
    auto dir = hd::test::tmp_dir() / "ctable-is-a-dir";
    fs::create_directories(dir / "child");
    Run d = run({"--input", in.string(), "--no-project", "--creepage-table", dir.string()});
    CHECK(d.rc == kExitError);
    CHECK_FALSE(fs::exists(dir.string() + ".hyperdrc-tmp"));

    // Run with both --report and --creepage-table in physical and KiCad models.
    for (const bool kicad : {false, true}) {
        INFO(kicad);
        std::vector<std::string> base_args{"--input", in.string(), "--no-project", "--report", rep.string(), "-q"};
        if (kicad) base_args.push_back("--creepage-kicad");
        Run without = run(base_args);
        CHECK(without.rc == kExitViolations);
        const std::string json_without = hd::test::read_file(rep);

        std::vector<std::string> with_args = base_args;
        with_args.push_back("--creepage-table");
        with_args.push_back(tbl.string());
        Run with = run(with_args);
        CHECK(with.rc == kExitViolations);
        CHECK_FALSE(fs::exists(tbl.string() + ".hyperdrc-tmp"));
        const std::string csv = hd::test::read_file(tbl);
        CHECK_THAT(csv, ContainsSubstring("rule,net_a,net_b,required_mm,distance_mm,margin_mm,layer\n"));
        CHECK_THAT(csv, ContainsSubstring("base,A,B,2.000000,4.800000,2.800000,F.Cu\n"));
        CHECK_THAT(csv, ContainsSubstring("hv,HV,LV,6.000000,4.800000,-1.200000,F.Cu\n"));
        CHECK_THAT(csv, ContainsSubstring("pads,S1,S2,6.000000,more than 6.000000,more than 0.000000,F.Cu\n"));
        // Verify fixed row sequence: base comes before hv, which comes before pads.
        CHECK(csv.find("base,A,B,") < csv.find("hv,HV,LV,"));
        CHECK(csv.find("hv,HV,LV,") < csv.find("pads,S1,S2,"));
        // Findings in JSON report are unchanged.
        const std::string json_with = hd::test::read_file(rep);
        CHECK(json_with.find("\"violations\": [") != std::string::npos);
        CHECK(json_with.substr(json_with.find("\"violations\": [")) ==
              json_without.substr(json_without.find("\"violations\": [")));
    }

    // Stdout mode ("-") writes only the CSV table and no summary.
    Run to_stdout = run({"--input", in.string(), "--no-project", "--creepage-table", "-"});
    CHECK(to_stdout.rc == kExitViolations);
    CHECK(to_stdout.out == hd::test::read_file(tbl));
    CHECK_THAT(to_stdout.out, !ContainsSubstring("violation"));

    // Board with no creepage rules (or --no-creepage): writes header only and keeps normal exit codes.
    // The four standalone tracks produce dangling-track findings (exit 2) with or without CSV output.
    Run no_cr_plain = run({"--input", in.string(), "--no-project", "--no-creepage", "-q"});
    Run no_cr = run({"--input", in.string(), "--no-project", "--no-creepage", "--creepage-table", tbl.string(), "-q"});
    CHECK(no_cr.rc == kExitViolations);
    CHECK(no_cr.rc == no_cr_plain.rc);
    CHECK(hd::test::read_file(tbl) == "rule,net_a,net_b,required_mm,distance_mm,margin_mm,layer\n");
    Run no_dru_plain = run({"--input", in.string(), "--no-project", "--no-custom-rules", "-q"});
    Run no_dru = run({"--input", in.string(), "--no-project", "--no-custom-rules", "--creepage-table", tbl.string(), "-q"});
    CHECK(no_dru.rc == kExitViolations);
    CHECK(no_dru.rc == no_dru_plain.rc);
    CHECK(hd::test::read_file(tbl) == "rule,net_a,net_b,required_mm,distance_mm,margin_mm,layer\n");

    // 1 vs 8 threads byte-identical table output on a real fixture board, in both models.
    const fs::path fixture = fs::path(__FILE__).parent_path() / "kicad" / "creep_layers.kicad_pcb";
    auto t1 = hd::test::tmp_dir() / "fixture_ctable_1.csv";
    auto t8 = hd::test::tmp_dir() / "fixture_ctable_8.csv";
    for (const bool kicad : {false, true}) {
        INFO(kicad);
        std::vector<std::string> a1{"--input", fixture.string(), "--threads", "1", "--creepage-table", t1.string(), "-q"};
        std::vector<std::string> a8{"--input", fixture.string(), "--threads", "8", "--creepage-table", t8.string(), "-q"};
        if (kicad) {
            a1.push_back("--creepage-kicad");
            a8.push_back("--creepage-kicad");
        }
        CHECK(run(a1).rc == run(a8).rc);
        const std::string c1 = hd::test::read_file(t1);
        const std::string c8 = hd::test::read_file(t8);
        CHECK(c1 == c8);
        CHECK(c1.size() > std::string("rule,net_a,net_b,required_mm,distance_mm,margin_mm,layer\n").size());
    }
}
