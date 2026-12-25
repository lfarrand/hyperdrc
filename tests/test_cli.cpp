// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <filesystem>
#include <iomanip>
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

    // A Bezier curve in the outline is not read. The board is not proven clean, and a finding
    // elsewhere gives its own exit code.
    Pcb curve;
    curve.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND");
    curve.raw("(gr_curve (pts (xy 0 0.15) (xy 3 0.15) (xy 6 0.15) (xy 10 0.15)) (layer \"Edge.Cuts\") (uuid \"c1\"))");
    auto in4 = hd::test::write_tmp("cli_outline_curve.kicad_pcb", curve.str());
    Run oc = run({"--input", in4.string(), "-v", "--report", "-"});
    CHECK(oc.rc == kExitIncomplete);
    CHECK_THAT(oc.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(oc.err, ContainsSubstring("outline graphic 'gr_curve' skipped"));
    curve.segment(0, 0.3, 10, 0.3, 0.2, "F.Cu", "+5V");
    auto in5 = hd::test::write_tmp("cli_outline_curve_short.kicad_pcb", curve.str());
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
    // a board with no project says so
    auto lone = hd::test::write_tmp("lone.kicad_pcb", p.str());
    Run l = run({"--input", lone.string(), "-v"});
    CHECK_THAT(l.err, ContainsSubstring("no project file"));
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

TEST_CASE("cli: a minimum groove width in the project", "[cli][groove]") {
    // A 30 um cutout between two tracks 2.4 mm apart: 2.2 mm straight across it, 2.94 round its end.
    auto write = [](const char* mm, const char* outline = "") {
        Pcb p(false);
        p.edge_rect(0, 0, 40, 30).raw("(gr_rect (start 10.985 10) (end 11.015 14) (layer \"Edge.Cuts\"))").raw(outline);
        p.segment(10, 11, 10, 13, 0.2, "F.Cu", "A").segment(12.4, 11, 12.4, 13, 0.2, "F.Cu", "B");
        hd::test::write_tmp("narrow.kicad_pro", std::string(R"({"board": {"design_settings": {"rules": {"min_groove_width": )") + mm + "}}}}");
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
    // A width for which KiCad's programs do not agree: the shorter distance, and a note.
    in = write("0.05");
    r = run({"--input", in.string(), "-v", "--creepage-kicad-groove", "--report", "-"});
    CHECK(r.rc == kExitViolations);
    CHECK_THAT(r.out, ContainsSubstring("\"complete\": false"));
    CHECK_THAT(r.err, ContainsSubstring("creepage not fully checked: for 1 pair(s) of nets KiCad's Linux and macOS programs"));
    // An outline for which the width is not used.
    rule("1.5");
    in = write("0.1", "(gr_line (start 50 0) (end 60 0) (layer \"Edge.Cuts\"))");
    r = run({"--input", in.string(), "-v", "--creepage-kicad-groove"});
    CHECK(r.rc == kExitIncomplete);
    CHECK_THAT(r.err, ContainsSubstring("creepage not fully checked: the board outline is not closed"));
    CHECK(run({"--input", in.string()}).rc == kExitIncomplete);
    // No note without a width, without a creepage rule, or with creepage off.
    in = write("0");
    CHECK(run({"--input", in.string(), "--creepage-kicad-groove"}).rc == kExitClean);
    CHECK_THAT(run({"--input", in.string(), "-v"}).err, !ContainsSubstring("groove"));
    in = write("0.1");
    hd::test::write_tmp("narrow.kicad_dru", "(version 1)\n(rule c (constraint clearance (min 0.1mm)))\n");
    CHECK_THAT(run({"--input", in.string(), "-v"}).err, !ContainsSubstring("groove"));
    CHECK_THAT(run({"--help"}).out, ContainsSubstring("--creepage-kicad-groove"));
}

TEST_CASE("cli: IEC 60664-1 pollution degrees set the exact threshold", "[cli][groove]") {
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
            const Run r = run({"--input", in.string(), "--no-project", "--pollution-degree", degree});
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

TEST_CASE("cli: --creepage-table writes deterministic CSV matching findings and handles errors", "[cli][creepage]") {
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
    Run no_cr = run({"--input", in.string(), "--no-project", "--no-creepage", "--creepage-table", tbl.string(), "-q"});
    CHECK(no_cr.rc == kExitIncomplete);
    CHECK(hd::test::read_file(tbl) == "rule,net_a,net_b,required_mm,distance_mm,margin_mm,layer\n");
    Run no_dru = run({"--input", in.string(), "--no-project", "--no-custom-rules", "--creepage-table", tbl.string(), "-q"});
    CHECK(no_dru.rc == kExitClean);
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

TEST_CASE("cli: malformed board outlines fail closed in creepage", "[cli][creepage]") {
    hd::test::Pcb p(false);
    p.edge_rect(0, 0, 40, 40);
    p.edge_rect(15, -5, 25, 25);  // crosses the outer outline
    p.segment(8, 10, 8, 12, 0.5, "F.Cu", "A").segment(32, 10, 32, 12, 0.5, "F.Cu", "B");
    auto in = hd::test::write_tmp("creep_malformed.kicad_pcb", p.str());
    hd::test::write_tmp("creep_malformed.kicad_dru", "(version 1)\n(rule cr (constraint creepage (min 10mm)))\n");
    Run r = run({"--input", in.string(), "--no-project", "-v"});
    CHECK(r.rc == kExitIncomplete);
    CHECK_THAT(r.err, ContainsSubstring("creepage not fully checked:"));
    CHECK_THAT(r.err, ContainsSubstring("board outline or cutout overlap"));
}
