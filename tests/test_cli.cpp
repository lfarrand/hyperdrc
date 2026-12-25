// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <filesystem>
#include <sstream>
#include <tuple>

#include "fixtures.hpp"
#include "hd/cli.hpp"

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
// Writes the board and a project next to it that ignores the dangling types.
fs::path write_board(const std::string& name, const std::string& text) {
    fs::path in = hd::test::write_tmp(name, text);
    hd::test::write_tmp(hd::test::project_path(in).filename().string(), hd::test::kIgnoreDanglingProject);
    return in;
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

    // A Bezier curve in the outline is not read. The board is not proven clean, and a finding
    // elsewhere gives its own exit code.
    Pcb curve;
    curve.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND");
    curve.raw("(gr_curve (pts (xy 0 0.15) (xy 3 0.15) (xy 6 0.15) (xy 10 0.15)) (layer \"Edge.Cuts\") (uuid \"c1\"))");
    auto in4 = write_board("cli_outline_curve.kicad_pcb", curve.str());
    Run oc = run({"--input", in4.string(), "-v", "--report", "-"});
    CHECK(oc.rc == kExitIncomplete);
    CHECK_THAT(oc.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(oc.err, ContainsSubstring("outline graphic 'gr_curve' skipped"));
    curve.segment(0, 0.3, 10, 0.3, 0.2, "F.Cu", "+5V");
    auto in5 = write_board("cli_outline_curve_short.kicad_pcb", curve.str());
    Run ocv = run({"--input", in5.string(), "--report", "-"});
    CHECK(ocv.rc == kExitViolations);
    CHECK_THAT(ocv.out, ContainsSubstring("\"complete\": false"));

    // Rules that KiCad 5 kept in the board file, which are not read: the same.
    auto in6 = hd::test::write_tmp("cli_kicad5.kicad_pcb", "(kicad_pcb (version 20171130) (layers (0 F.Cu signal) (31 B.Cu signal))"
                                                           " (net_class Default \"\" (clearance 0.2)))");
    Run v5 = run({"--input", in6.string(), "-v"});
    CHECK(v5.rc == kExitIncomplete);
    CHECK_THAT(v5.err, ContainsSubstring("rules in the board file (KiCad 5) not read"));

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
    // a board with no project says so
    auto lone = hd::test::write_tmp("lone.kicad_pcb", p.str());
    Run l = run({"--input", lone.string(), "-v"});
    CHECK_THAT(l.err, ContainsSubstring("no project file"));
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
          "(rule areas (condition \"A.getField('Part') == 'test'\") (constraint clearance (min 1mm)))\n");
    Run part = run({"--input", in.string(), "-v", "--report", "-"});
    CHECK(part.rc == kExitIncomplete);
    CHECK_THAT(part.err, ContainsSubstring("custom rule 'areas' (line 3) not applied: condition uses getField()"));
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

TEST_CASE("cli lists the limits of differential pair checks", "[cli][diffpair]") {
    Pcb board(false);
    board.segment(0, 0, 5, 0, 0.2, "F.Cu", "D+").segment(0, 1, 5, 1, 0.2, "F.Cu", "D-");
    const auto path = write_board("diff_limits.kicad_pcb", board.str());
    hd::test::write_tmp("diff_limits.kicad_dru", "(version 1)(rule length (constraint diff_pair_uncoupled (max 3mm)))");
    const auto length = run({"--input", path.string(), "-v"});
    CHECK(length.rc == kExitClean);
    board.raw("(gr_line (start 0 0.5) (end 4 0.5) (layer F.Cu) (width 0.1))");
    write_board("diff_limits.kicad_pcb", board.str());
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


TEST_CASE("cli notes that a dangling item can end on a copper graphic", "[cli]") {
    auto board = [](bool graphic, bool loose) {
        Pcb p;
        p.edge_rect(0, 0, 40, 30);
        if (loose) p.segment(10, 10, 20, 10, 0.25, "F.Cu", "GND");
        if (graphic) p.raw("(gr_line (start 20 10) (end 25 10) (stroke (width 0.2) (type solid)) (layer \"F.Cu\") (uuid \"g\"))");
        return p.str();
    };
    auto note = [&](bool graphic, bool loose) {
        auto in = hd::test::write_tmp("dangling_note.kicad_pcb", board(graphic, loose));
        Run r = run({"--input", in.string(), "--no-project", "-v"});
        CHECK(r.rc == (loose ? kExitViolations : graphic ? kExitIncomplete : kExitClean));
        CHECK((r.err.find("unconnected_items not fully checked") != std::string::npos) == graphic);
        return r.err.find("dangling items: 1 graphics or text item(s) on copper layers are not read") != std::string::npos;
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
    CHECK_THAT(r.err, !ContainsSubstring("dangling items:"));
    CHECK_THAT(r.err, !ContainsSubstring("unconnected_items not fully checked"));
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

    // The project ignores unconnected_items. A missing connection still changes fromTo.
    p.raw(R"((gr_line (start 0 0) (end 10 0) (stroke (width 0.2) (type solid)) (layer "F.Cu")))");
    write_board("from_to.kicad_pcb", p.str());
    Run unread = check("'J1-1', 'J1-2'");
    CHECK(unread.rc == kExitIncomplete);
    CHECK_THAT(unread.err, ContainsSubstring("fromTo() needs board graphics"));
    CHECK_THAT(unread.out, ContainsSubstring("\"complete\": false"));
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
        if (graphic) p.raw(R"((gr_line (start 12 20) (end 18 20) (stroke (width 0.2) (type solid)) (layer "F.Cu") (uuid "g1")))");
        return p.str();
    };
    const std::string pro_ignore_unconnected = R"({
      "board": { "design_settings": { "rule_severities": { "unconnected_items": "ignore" } } }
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

    // Not when no applied length rule uses fromTo().
    hd::test::write_tmp("fromto_unread.kicad_dru", dru_plain);
    Run plain = run({"--input", in.string(), "-v", "--report", "-"});
    CHECK(plain.rc == kExitClean);
    CHECK_THAT(plain.err, !ContainsSubstring("fromTo() needs board graphics"));

    // Not when the board has no unread copper graphics.
    hd::test::write_tmp("fromto_unread.kicad_pcb", make_board(false));
    hd::test::write_tmp("fromto_unread.kicad_dru", dru_from_to);
    Run clean = run({"--input", in.string(), "-v", "--report", "-"});
    CHECK(clean.rc == kExitClean);
    CHECK_THAT(clean.out, ContainsSubstring("\"complete\": true"));
    CHECK_THAT(clean.err, !ContainsSubstring("fromTo() needs board graphics"));
}
