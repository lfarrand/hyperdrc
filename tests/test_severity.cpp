// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// kicad-cli's --severity options and --exit-code-violations (PLAN item 108). KiCad's own answers
// are held by tests/kicad/check_severity.py.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <filesystem>
#include <sstream>

#include "fixtures.hpp"
#include "hd/cli.hpp"
#include "hd/drc.hpp"
#include "hd/json.hpp"

using namespace hd;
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

// Pairs of tracks 0.1 mm apart: an error, a warning and an exclusion, as asked.
std::string board_with(const std::string& name, int errors, int warnings, int exclusions, const std::string& more_rules = "") {
    hd::test::Pcb p;
    double y = 0;
    auto pairs = [&](int n, double width) {
        for (int i = 0; i < n; ++i, y += 5) p.segment(0, y, 10, y, width, "F.Cu", "GND").segment(0, y + width + 0.1, 10, y + width + 0.1, width, "F.Cu", "+5V");
    };
    pairs(errors, 0.2);
    pairs(warnings, 0.3);
    pairs(exclusions, 0.4);
    hd::test::write_tmp(name + ".kicad_dru",
                        "(version 1)\n(rule warn (severity warning) (condition \"A.Width == 0.3mm\") (constraint clearance (min 0.2mm)))\n"
                        "(rule accept (severity exclusion) (condition \"A.Width == 0.4mm\") (constraint clearance (min 0.2mm)))\n" + more_rules);
    hd::test::write_tmp(name + ".kicad_pro", hd::test::kIgnoreDanglingProject);
    return hd::test::write_tmp(name + ".kicad_pcb", p.str()).string();
}

// The severities of the findings in a report, in order.
std::string listed(const Json& report) {
    std::string s;
    for (const Json& v : report.get("violations")->array) s += v.get("severity")->string.substr(0, 1);
    return s;
}
std::string names(const Json& report) {
    std::string s;
    for (const Json& v : report.get("included_severities")->array) s += v.string.substr(0, 1);
    return s;
}
}  // namespace

TEST_CASE("cli --severity options choose what is reported and counted", "[cli][severity]") {
    const std::string in = board_with("sev_mix", 3, 2, 1);
    struct Case {
        std::vector<std::string> options;
        std::string included, found;
    };
    const std::vector<Case> cases = {
        {{"--severity-error"}, "e", "eee"},
        {{"--severity-warning"}, "w", "ww"},
        {{"--severity-exclusions"}, "e", "e"},  // "exclusion"
        {{"--severity-error", "--severity-warning"}, "ew", "eeeww"},
        {{"--severity-exclusions", "--severity-warning"}, "we", "wwe"},
        {{"--severity-all"}, "ewe", "eeewwe"},
        {{"--severity-all", "--severity-error"}, "ewe", "eeewwe"},
        {{"--severity-error", "--severity-all"}, "ewe", "eeewwe"},
    };
    for (const Case& c : cases) {
        std::vector<std::string> args = {"--input", in, "--report", "-"};
        args.insert(args.end(), c.options.begin(), c.options.end());
        CAPTURE(c.options);
        Run r = run(args);
        CHECK(r.rc == kExitViolations);
        const Json j = parse_json(r.out);
        CHECK(names(j) == c.included);
        CHECK(listed(j) == c.found);
        CHECK(j.get("counts")->get("clearance")->number == static_cast<double>(c.found.size()));
        // All the findings by severity, also those that are not listed.
        const Json* all = j.get("severity_counts");
        CHECK(all->get("error")->number == 3);
        CHECK(all->get("warning")->number == 2);
        CHECK(all->get("exclusion")->number == 1);
        args.push_back("--exit-code-violations");
        Run k = run(args);
        CHECK(k.rc == kExitKicadViolations);
        CHECK(listed(parse_json(k.out)) == c.found);
    }
}

TEST_CASE("cli without a --severity option reports as before", "[cli][severity]") {
    const std::string in = board_with("sev_default", 1, 1, 1);
    Run r = run({"--input", in, "--report", "-"});
    CHECK(r.rc == kExitViolations);
    const Json j = parse_json(r.out);
    CHECK(listed(j) == "ewe");
    CHECK(j.get("included_severities") == nullptr);
    CHECK(j.get("severity_counts") == nullptr);
    CHECK_THAT(run({"--input", in}).out, !ContainsSubstring("not reported"));
    // An excluded finding is in the report, but it is not a violation.
    CHECK(j.get("counts")->get("clearance")->number == 2);
    CHECK(run({"--input", board_with("sev_x", 0, 0, 1)}).rc == kExitClean);
}

TEST_CASE("cli --exit-code-violations gives kicad-cli's exit codes", "[cli][severity]") {
    const std::string error = board_with("sev_e", 1, 0, 0), warning = board_with("sev_w", 0, 1, 0), exclusion = board_with("sev_x", 0, 0, 1),
                      clean = board_with("sev_none", 0, 0, 0);
    auto rc = [](const std::string& in, std::vector<std::string> options) {
        options.insert(options.begin(), {"--input", in, "-q"});
        const int plain = run(options).rc;
        options.push_back("--exit-code-violations");
        return std::make_pair(plain, run(options).rc);
    };
    using P = std::pair<int, int>;  // without and with --exit-code-violations
    CHECK(rc(error, {}) == P{2, 5});
    CHECK(rc(warning, {}) == P{2, 5});
    CHECK(rc(exclusion, {}) == P{0, 0});  // an exclusion counts only when it is asked for, as in KiCad
    CHECK(rc(clean, {}) == P{0, 0});
    CHECK(rc(warning, {"--severity-error"}) == P{0, 0});
    CHECK(rc(error, {"--severity-warning"}) == P{0, 0});
    CHECK(rc(exclusion, {"--severity-error", "--severity-warning"}) == P{0, 0});
    CHECK(rc(exclusion, {"--severity-exclusions"}) == P{2, 5});
    CHECK(rc(exclusion, {"--severity-all"}) == P{2, 5});
    CHECK(rc(clean, {"--severity-all"}) == P{0, 0});
    CHECK(rc((hd::test::tmp_dir() / "sev_missing.kicad_pcb").string(), {}) == P{1, 1});
    CHECK(rc(error, {"--severity-ignore"}) == P{64, 64});
}

TEST_CASE("cli --severity options never hide that a run is incomplete", "[cli][severity]") {
    const std::string in = board_with("sev_part", 0, 1, 0, "(rule areas (condition \"A.inNetChain('bus')\") (constraint clearance (min 1mm)))\n");
    CHECK(run({"--input", in, "--severity-error", "--exit-code-violations"}).rc == kExitIncomplete);
    CHECK(run({"--input", in, "--severity-warning", "--exit-code-violations"}).rc == kExitKicadViolations);
}

TEST_CASE("cli names the severities it left out on stdout", "[cli][severity]") {
    const std::string in = board_with("sev_out", 1, 2, 1);
    Run r = run({"--input", in, "--severity-warning"});
    CHECK_THAT(r.out, ContainsSubstring("2 violations (clearance: 2)"));
    CHECK_THAT(r.out, ContainsSubstring("not reported (severity): error: 1, exclusion: 1\n"));
    CHECK_THAT(run({"--input", in, "--severity-all"}).out, !ContainsSubstring("not reported"));
    CHECK(run({"--input", in, "--severity-warning", "-q"}).out.empty());
}

namespace {
// Two pairs of tracks with ids, 0.1 mm apart: "gap" (straight) and "arc" (one track is an arc, whose
// marker HyperDRC does not know). `exclusions` goes into the project.
std::string board_with_ids(const std::string& name, const std::string& exclusions, bool arc) {
    hd::test::Pcb p;
    if (arc) p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND", "a1").raw("(arc (start 0 2.3) (mid 5 0.3) (end 10 2.3) (width 0.2) (layer \"F.Cu\") (net 2) (uuid \"a2\"))");
    else p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND", "a1").segment(0, 0.3, 10, 0.3, 0.2, "F.Cu", "+5V", "a2");
    hd::test::write_tmp(name + ".kicad_pro",
                        "{\"board\": {\"design_settings\": {\"rules\": {\"min_clearance\": 0.2}, \"rule_severities\": {\"track_dangling\": \"ignore\", \"unconnected_items\": \"ignore\"}, \"drc_exclusions\": [" + exclusions + "]}}}");
    return hd::test::write_tmp(name + ".kicad_pcb", p.str()).string();
}
const std::string kIds = "00000000-0000-0000-0000-0000000000a1|00000000-0000-0000-0000-0000000000a2";
}  // namespace

TEST_CASE("cli --severity options and an exclusion of the project", "[cli][severity][exclusions]") {
    const std::string in = board_with_ids("sev_pro", "[\"clearance|0|0|" + kIds + "\", \"coated\"]", false);
    auto check = [&](std::vector<std::string> options, int plain, int kicad, std::size_t found, std::size_t counted) {
        CAPTURE(options);
        options.insert(options.begin(), {"--input", in, "--report", "-"});
        const Run r = run(options);
        CHECK(r.rc == plain);
        const Json j = parse_json(r.out);
        CHECK(j.get("violations")->array.size() == found);
        for (const Json& v : j.get("violations")->array) {
            CHECK(v.get("excluded")->boolean);
            CHECK(v.get("comment")->string == "coated");
        }
        const Json* n = j.get("counts")->get("clearance");
        CHECK((n ? n->number : 0) == static_cast<double>(counted));
        CHECK(j.get("exclusions")->get("excluded")->number == 1);  // also when it is not in the list
        CHECK(j.get("complete")->boolean);
        options.push_back("--exit-code-violations");
        CHECK(run(options).rc == kicad);
    };
    check({}, 0, 0, 1, 0);
    check({"--severity-error"}, 0, 0, 0, 0);
    check({"--severity-exclusions"}, 2, 5, 1, 1);
    check({"--severity-all"}, 2, 5, 1, 1);
    CHECK_THAT(run({"--input", in, "--severity-error"}).out, ContainsSubstring("0 violations\nnot reported (severity): exclusion: 1\n"));
    CHECK_THAT(run({"--input", in, "--severity-exclusions"}).out, ContainsSubstring("1 violation (clearance: 1)\n  clearance: "));
    fs::remove(hd::test::tmp_dir() / "sev_pro.kicad_pro");
}

TEST_CASE("cli --severity-exclusions is not complete when an exclusion is not confirmed", "[cli][severity][exclusions]") {
    const std::string in = board_with_ids("sev_unsure", "\"clearance|0|0|" + kIds + "\"", true);
    auto check = [&](const std::vector<std::string>& options, int rc, const std::string& note) {
        CAPTURE(options);
        std::vector<std::string> args{"--input", in, "-v"};
        args.insert(args.end(), options.begin(), options.end());
        const Run r = run(args);
        CHECK(r.rc == rc);
        for (const std::string n : {"are still counted", "can miss them"}) CHECK((r.err.find(n) != std::string::npos) == (n == note));
    };
    // The finding is an error for HyperDRC, and can be an exclusion for KiCad.
    check({}, kExitViolations, "are still counted");
    check({"--severity-error"}, kExitViolations, "are still counted");
    check({"--severity-all"}, kExitViolations, "are still counted");
    check({"--severity-exclusions"}, kExitIncomplete, "can miss them");
    check({"--severity-exclusions", "--exit-code-violations"}, kExitIncomplete, "can miss them");
    check({"--severity-exclusions", "--severity-warning"}, kExitIncomplete, "can miss them");
    check({"--severity-warning"}, kExitClean, "");  // an error or an exclusion: in no case a warning
    CHECK_THAT(run({"--input", in, "--severity-exclusions", "--report", "-"}).out, ContainsSubstring("\"complete\": false"));
    fs::remove(hd::test::tmp_dir() / "sev_unsure.kicad_pro");
}

TEST_CASE("severity bits and counts", "[severity]") {
    CHECK(severity_bit("error") == sev::kError);
    CHECK(severity_bit("warning") == sev::kWarning);
    CHECK(severity_bit("exclusion") == sev::kExclusion);
    CHECK(severity_bit("something new") == sev::kError);
    Violation v;
    v.severity = "warning";
    CHECK(severity_bit(v) == sev::kWarning);
    v.exclusion = Violation::kUnconfirmed;
    CHECK(severity_bit(v) == sev::kWarning);
    v.exclusion = 0;
    CHECK(severity_bit(v) == sev::kExclusion);
    DrcResult r;
    CHECK(count_severities(r, sev::kAll) == 0);
    r.by_severity = {{"error", 4}, {"exclusion", 1}, {"warning", 2}};
    CHECK(count_severities(r, sev::kAll) == 7);
    CHECK(count_severities(r, sev::kError | sev::kExclusion) == 5);
    CHECK(count_severities(r, 0) == 0);
}

TEST_CASE("KiCad reports select exclusions with their project comments", "[cli][severity][exclusions]") {
    const std::string in = board_with_ids("sev_formats", "[\"clearance|0|0|" + kIds + "\", \"coated\"]", false);
    for (const std::string fmt : {"kicad-json", "kicad-report"}) {
        CAPTURE(fmt);
        const Run plain = run({"--input", in, "--format", fmt, "--report", "-"});
        CHECK(plain.rc == kExitClean);
        CHECK_THAT(plain.out, !ContainsSubstring("coated"));
        const Run selected = run({"--input", in, "--format", fmt, "--report", "-", "--severity-exclusions", "--exit-code-violations"});
        CHECK(selected.rc == kExitKicadViolations);
        CHECK(selected.err.empty());
        CHECK_THAT(selected.out, ContainsSubstring("coated"));
        if (fmt == "kicad-json") {
            const Json j = parse_json(selected.out);
            CHECK(names(j) == "e");
            REQUIRE(j.get("violations")->array.size() == 1);
            CHECK(j.get("violations")->array.front().get("excluded")->boolean);
        } else {
            CHECK_THAT(selected.out, ContainsSubstring("** Report includes: Exclusions **"));
            CHECK_THAT(selected.out, ContainsSubstring("error (excluded)"));
        }
    }
}

TEST_CASE("KiCad reports warn about unconfirmed exclusions even in quiet mode", "[cli][severity][exclusions]") {
    const std::string in = board_with_ids("sev_uncertain", "\"clearance|0|0|" + kIds + "\"", true);
    const Run summary = run({"--input", in});
    CHECK(summary.rc == kExitViolations);
    CHECK_THAT(summary.err, ContainsSubstring("warning: 1 unconfirmed DRC exclusion"));
    CHECK(run({"--input", in, "-q"}).err.empty());
    for (const std::string fmt : {"kicad-json", "kicad-report"}) {
        CAPTURE(fmt);
        const Run r = run({"--input", in, "--report", "-", "--format", fmt, "-q"});
        CHECK(r.rc == kExitViolations);
        CHECK_THAT(r.err, ContainsSubstring("warning: 1 unconfirmed DRC exclusion"));
        CHECK_THAT(r.out, ContainsSubstring("Clearance violation") && !ContainsSubstring("excluded"));
        const Run filtered = run({"--input", in, "--report", "-", "--format", fmt, "--severity-exclusions"});
        CHECK(filtered.rc == kExitIncomplete);
        CHECK_THAT(filtered.err, ContainsSubstring("unconfirmed DRC exclusion") && ContainsSubstring("not complete"));
        CHECK_THAT(filtered.out, !ContainsSubstring("Clearance violation"));
    }
}
