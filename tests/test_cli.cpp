// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstdio>
#include <filesystem>
#include <memory>
#include <random>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <tuple>

#include "fixtures.hpp"
#include "hd/cli.hpp"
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
    auto in = hd::test::write_tmp("cli_bad.kicad_pcb", bad_board());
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
    auto in4 = hd::test::write_tmp("cli_outline_curve.kicad_pcb", curve.str());
    Run oc = run({"--input", in4.string(), "-v", "--report", "-"});
    CHECK(oc.rc == kExitViolations);
    CHECK_THAT(oc.out, ContainsSubstring("\"complete\": true"));
    CHECK_THAT(oc.out, ContainsSubstring("copper_edge_clearance"));
    curve.segment(0, 0.3, 10, 0.3, 0.2, "F.Cu", "+5V");
    auto in5 = hd::test::write_tmp("cli_outline_curve_short.kicad_pcb", curve.str());
    Run ocv = run({"--input", in5.string(), "--report", "-"});
    CHECK(ocv.rc == kExitViolations);
    CHECK_THAT(ocv.out, ContainsSubstring("\"complete\": true"));

    // Rules that KiCad 5 kept in the board file, which are not read: the same.
    auto in6 = hd::test::write_tmp("cli_kicad5.kicad_pcb", "(kicad_pcb (version 20171130) (layers (0 F.Cu signal) (31 B.Cu signal))"
                                                           " (net_class Default \"\" (clearance 0.2)))");
    Run v5 = run({"--input", in6.string(), "-v"});
    CHECK(v5.rc == kExitIncomplete);
    CHECK_THAT(v5.err, ContainsSubstring("rules in the board file (KiCad 5) not read"));

    // --max-print limits the listing.
    Pcb many;
    for (int i = 0; i < 5; ++i) many.segment(0, i * 0.3, 10, i * 0.3, 0.2, "F.Cu", i % 2 ? "GND" : "+5V");
    auto in2 = hd::test::write_tmp("cli_many.kicad_pcb", many.str());
    Run lim = run({"--input", in2.string(), "--max-print", "2"});
    CHECK_THAT(lim.out, ContainsSubstring("4 violations"));
    CHECK_THAT(lim.out, ContainsSubstring("... and 2 more"));
    Run none = run({"--input", in2.string(), "--max-print", "0"});
    CHECK_THAT(none.out, !ContainsSubstring("... and"));
    CHECK_THAT(none.out, !ContainsSubstring("  clearance"));
}

TEST_CASE("cli net class options feed the rules", "[cli]") {
    Pcb p;
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND").segment(0, 1.0, 10, 1.0, 0.2, "F.Cu", "+5V");  // 0.8 mm gap
    auto in = hd::test::write_tmp("cli_class.kicad_pcb", p.str());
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
    auto in = hd::test::write_tmp("cli_alltrack.kicad_pcb", p.str());
    Run one = run({"--input", in.string(), "--no-project", "--keep-nets"});
    CHECK_THAT(one.out, ContainsSubstring("1 violation (shorting_items: 1)"));
    Run all = run({"--input", in.string(), "--no-project", "--all-track-errors", "--keep-nets"});
    CHECK_THAT(all.out, ContainsSubstring("2 violations (hole_clearance: 1, shorting_items: 1)"));
    // As KiCad: the via takes the track's net (or the track the via's), so nothing to report.
    Run kicad = run({"--input", in.string(), "--no-project"});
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
    CHECK_THAT(s.out, !ContainsSubstring("1 violation ("));  // stdout carries only the JSON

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
}

TEST_CASE("cli reads the project next to the board, or the one given", "[cli]") {
    Pcb p;
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND").segment(0, 1.0, 10, 1.0, 0.2, "F.Cu", "+5V");  // 0.8 mm gap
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
    // --no-project keeps HyperDRC defaults (size checks off)
    CHECK(run({"--input", no_pro.string(), "--no-project"}).rc == kExitClean);
    fs::remove(pro);
}

TEST_CASE("cli applies custom rules, and says when it can't", "[cli]") {
    Pcb p;
    p.segment(0, 0, 10, 0, 0.25, "F.Cu", "GND").segment(0, 0.4, 10, 0.4, 0.25, "F.Cu", "+5V");  // gap 0.15 < 0.2
    auto in = hd::test::write_tmp("dru_board.kicad_pcb", p.str());
    auto dru = hd::test::tmp_dir() / "dru_board.kicad_dru";
    auto rules = [&](const std::string& text) { hd::test::write_tmp("dru_board.kicad_dru", text); };
    CHECK(run({"--input", in.string()}).rc == kExitViolations);

    // a rule relaxing the clearance between these nets: clean
    rules("(version 1)\n(rule relax (condition \"A.NetName == 'GND' && B.NetName == '+5V'\") (constraint clearance (min 0.1mm)))\n"
          "(rule lengths (constraint length (max 10mm)))\n");
    Run ok = run({"--input", in.string(), "-v"});
    CHECK(ok.rc == kExitClean);
    CHECK_THAT(ok.err, ContainsSubstring("custom rules in dru_board.kicad_dru: 1 applied, 0 not applied, 1 only with constraints"));
    CHECK(run({"--input", in.string(), "--no-custom-rules"}).rc == kExitViolations);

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
          "(rule areas (condition \"A.fromTo('U1-1', 'U2-1')\") (constraint clearance (min 1mm)))\n");
    Run part = run({"--input", in.string(), "-v", "--report", "-"});
    CHECK(part.rc == kExitIncomplete);
    CHECK_THAT(part.err, ContainsSubstring("custom rule 'areas' (line 3) not applied: condition uses fromTo()"));
    CHECK_THAT(part.out, ContainsSubstring("\"status\": \"not applied\""));
    CHECK_THAT(part.out, ContainsSubstring("\"complete\": false"));

    // a disallow rule is enforced: every track is barred
    rules("(version 1)\n(rule ban (constraint disallow track))\n");
    Run ban = run({"--input", in.string(), "--clearance-um", "100", "-v"});
    CHECK(ban.rc == kExitViolations);
    CHECK_THAT(ban.out, ContainsSubstring("2 violations (items_not_allowed: 2)"));
    CHECK_THAT(ban.out, ContainsSubstring("items_not_allowed: barred by rule 'ban'"));
    // ... but texts and graphics aren't read, so a rule barring them isn't applied
    rules("(version 1)\n(rule ban (constraint disallow text))\n");
    Run txt = run({"--input", in.string(), "--clearance-um", "100", "-v"});
    CHECK(txt.rc == kExitIncomplete);
    CHECK_THAT(txt.err, ContainsSubstring("custom rule 'ban' (line 2) not applied: disallow text or graphic"));

    // A rejected membership condition also disables the independent width rule.
    for (const std::string arg : {"1", "A.Reference", "''", ""}) {
        rules("(version 1)\n(rule good (constraint track_width (min 0.4mm)))\n"
              "(rule test (condition \"A.memberOfGroup(" + arg + ")\") (constraint track_width (min 0.5mm)))\n");
        Run rejected = run({"--input", in.string(), "--clearance-um", "100", "--report", "-", "-v"});
        CHECK(rejected.rc == kExitIncomplete);
        CHECK_THAT(rejected.err, ContainsSubstring("KiCad rejects the file"));
        CHECK_THAT(rejected.out, ContainsSubstring("\"complete\": false"));
    }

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

    // an unreadable rule file is an error
    fs::remove(dru);
    fs::create_directory(dru);
    Run dir = run({"--input", in.string()});
    CHECK(dir.rc == kExitError);
    CHECK_THAT(dir.err, ContainsSubstring("cannot read"));
    fs::remove(dru);
    CHECK(run({"--input", in.string(), "--no-custom-rules"}).rc == kExitViolations);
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
    auto in = hd::test::write_tmp("creep_arc_hole.kicad_pcb", board(true));
    hd::test::write_tmp("creep_arc_hole.kicad_dru", "(version 1)\n(rule all (constraint creepage (min 6mm)))\n");
    Run kicad = run({"--input", in.string(), "--no-project", "-v", "--creepage-kicad"});
    CHECK(kicad.rc == kExitIncomplete);
    CHECK_THAT(kicad.err, ContainsSubstring("creepage not fully checked: 1 arc(s) within reach of a curved board edge or hole"));
    // An independent width violation takes precedence in the exit code.
    Run both = run({"--input", in.string(), "--no-project", "--creepage-kicad", "--min-track-width-um", "300",
                    "--report", "-", "--timing"});
    CHECK(both.rc == kExitViolations);
    CHECK_THAT(both.out, ContainsSubstring("\"units\": \"mm\",\n  \"complete\": false"));
    Run physical = run({"--input", in.string(), "--no-project", "-v"});
    CHECK(physical.rc == kExitViolations);
    CHECK_THAT(physical.err, !ContainsSubstring("arc(s) within reach"));
    // Without the hole there is no curved wall: no note.
    auto open = hd::test::write_tmp("creep_arc_open.kicad_pcb", board(false));
    hd::test::write_tmp("creep_arc_open.kicad_dru", "(version 1)\n(rule all (constraint creepage (min 6mm)))\n");
    Run plain = run({"--input", open.string(), "--no-project", "-v", "--creepage-kicad", "--report", "-"});
    CHECK(plain.rc == kExitViolations);
    CHECK_THAT(plain.out, ContainsSubstring("\"units\": \"mm\",\n  \"complete\": true"));
    CHECK_THAT(plain.err, !ContainsSubstring("arc(s) within reach"));
}

TEST_CASE("cli: creepage is not fully checked while copper graphics or text are unread", "[cli][review]") {
    // Two pads 9 mm apart with a floating copper line between them, drawn in a footprint: that
    // line isn't read, so the 6 mm creepage rule finds nothing, and the run must not say clean.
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
    for (const char* model : {"--creepage-kicad", "-q"}) {
        INFO(model);
        Run r = run({"--input", in.string(), "--no-project", "-v", model});
        CHECK(r.rc == kExitIncomplete);
        CHECK_THAT(r.err, ContainsSubstring("creepage not fully checked: 1 graphics or text item(s) on copper layers are not read"));
    }
    // Not when creepage isn't asked for: no creepage rule, one that asks nothing, or one that
    // isn't applied.
    hd::test::write_tmp("creep_unread.kicad_dru", "(version 1)\n(rule c (constraint clearance (min 0.1mm)))\n");
    Run none = run({"--input", in.string(), "--no-project", "-v"});
    CHECK(none.rc == kExitClean);
    CHECK_THAT(none.err, !ContainsSubstring("creepage not fully checked"));
    hd::test::write_tmp("creep_unread.kicad_dru", "(version 1)\n(rule z (constraint creepage (min 0mm)))\n(rule m (constraint creepage (max 9mm)))\n");
    CHECK(run({"--input", in.string(), "--no-project"}).rc == kExitClean);
    hd::test::write_tmp("creep_unread.kicad_dru", hv);
    Run off = run({"--input", in.string(), "--no-project", "-v", "--no-creepage"});
    CHECK(off.rc == kExitIncomplete);  // the rule is not applied: said on its own
    CHECK_THAT(off.err, !ContainsSubstring("creepage not fully checked"));
    CHECK(run({"--input", in.string(), "--no-project", "--no-custom-rules"}).rc == kExitClean);
    // Nor on a board whose copper is all read.
    auto clean = hd::test::write_tmp("creep_read.kicad_pcb", board(false));
    hd::test::write_tmp("creep_read.kicad_dru", hv);
    CHECK(run({"--input", clean.string(), "--no-project"}).rc == kExitClean);
}

TEST_CASE("cli: machining on a pad or via prevents a clean report", "[cli]") {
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
            CHECK(result.rc == kExitIncomplete);
            CHECK_THAT(result.out, ContainsSubstring("\"complete\": false"));
            CHECK_THAT(result.out, ContainsSubstring((via ? "via " : "pad ") + field.substr(0, field.find(' ')) + " not fully checked"));
        }
    }
}

TEST_CASE("cli --rules names the custom rules file", "[cli]") {
    auto in = hd::test::write_tmp("rules_opt.kicad_pcb", bad_board());  // gap 0.15 < 0.2
    const auto beside = hd::test::write_tmp("rules_opt.kicad_dru", "(version 1)\n(rule ban (constraint disallow track))\n");
    auto other = hd::test::write_tmp("rules_other.kicad_dru", "(version 1)\n(rule relax (constraint clearance (min 0.1mm)))\n");
    // The named file replaces the one next to the board.
    Run r = run({"--input", in.string(), "--no-project", "--rules", other.string(), "-v"});
    CHECK(r.rc == kExitClean);
    CHECK_THAT(r.err, ContainsSubstring("custom rules in rules_other.kicad_dru: 1 applied"));
    CHECK_THAT(r.err, !ContainsSubstring("rules_opt.kicad_dru"));
    // A named file that is missing is an error, not a run without custom rules.
    Run gone = run({"--input", in.string(), "--no-project", "--rules", (hd::test::tmp_dir() / "gone.kicad_dru").string()});
    CHECK(gone.rc == kExitError);
    CHECK_THAT(gone.err, ContainsSubstring("cannot read"));
    // The report may not overwrite a rule file: the named one, or the one next to the board.
    for (const auto& [rep, extra] : {std::pair<fs::path, std::vector<std::string>>{other, {"--rules", other.string()}}, {beside, {}}}) {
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
