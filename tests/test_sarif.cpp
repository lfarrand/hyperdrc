// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// The SARIF report (--format sarif). tests/python/test_sarif.py compares it with the schema.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <filesystem>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "hd/cli.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/json.hpp"
#include "hd/report.hpp"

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

std::string text(const Board& b, const DrcResult& r, const std::string& source = "board.kicad_pcb", bool complete = true, const Rules& rules = {}) {
    std::ostringstream os;
    write_sarif(os, b, rules, r, source, complete);
    return os.str();
}
// The one run of a log.
Json sarif(const Board& b, const DrcResult& r, const std::string& source = "board.kicad_pcb", bool complete = true, const Rules& rules = {}) {
    return parse_json(text(b, r, source, complete, rules)).get("runs")->array.at(0);
}
const std::string& str(const Json* j) { return j->string; }
const std::string& fingerprint(const Json& result) { return str(result.get("partialFingerprints")->get("primaryLocationLineHash")); }
const Json* place(const Json& location) { return location.get("physicalLocation"); }

// A finding of two items of the board, which need not be a true one.
Violation finding(const char* type, std::vector<ItemRef> items, const std::string& severity = "error") {
    Violation v;
    v.type = type;
    v.items = std::move(items);
    v.severity = severity;
    return v;
}
constexpr ItemRef track(int i) { return {ItemKind::Track, i}; }

Rules size_rules() {
    Rules r;
    return hd::test::ignore_dangling(r);
}

// Two tracks 0.1 mm apart (on lines 4 and 5), and a third one far from them, at y = far.
Board tracks(double far = 20, bool third_first = false) {
    Pcb p;
    if (third_first) p.segment(0, far, 10, far, 0.2, "F.Cu", "SIG", "c");
    p.segment(0, 0, 10, 0, 0.2, "F.Cu", "GND", "a").segment(0, 0.3, 10, 0.3, 0.2, "F.Cu", "+5V", "b");
    if (!third_first) p.segment(0, far, 10, far, 0.2, "F.Cu", "SIG", "c");
    return read_board(p.str());
}
}  // namespace

TEST_CASE("a SARIF log has the fields that readers need", "[sarif]") {
    const Board b = tracks();
    const std::string log = text(b, run_drc(b, size_rules()));
    const Json j = parse_json(log);
    CHECK(str(j.get("version")) == "2.1.0");
    CHECK_THAT(str(j.get("$schema")), ContainsSubstring("sarif-schema-2.1.0.json"));
    REQUIRE(j.get("runs")->array.size() == 1);
    const Json& r = j.get("runs")->array[0];
    CHECK(str(r.get("columnKind")) == "utf16CodeUnits");
    CHECK(str(r.get("tool")->get("driver")->get("name")) == "HyperDRC");
    CHECK(str(r.get("tool")->get("driver")->get("version")) == kVersion);
    REQUIRE(r.get("results")->array.size() == 1);

    const Json& result = r.get("results")->array[0];
    CHECK(str(result.get("ruleId")) == "clearance");
    CHECK(str(result.get("level")) == "error");
    CHECK_THAT(str(result.get("message")->get("text")), ContainsSubstring("clearance: 0.100 mm < 0.200 mm on F.Cu"));
    // The first item is the location, and the other item is a related location.
    REQUIRE(result.get("locations")->array.size() == 1);
    REQUIRE(result.get("relatedLocations")->array.size() == 1);
    const Json &first = result.get("locations")->array[0], &second = result.get("relatedLocations")->array[0];
    CHECK(str(place(first)->get("artifactLocation")->get("uri")) == "board.kicad_pcb");
    CHECK(place(first)->get("region")->get("startLine")->number == b.tracks[0].line);
    CHECK(place(second)->get("region")->get("startLine")->number == b.tracks[1].line);
    CHECK(str(first.get("message")->get("text")) == "track GND");
    CHECK(str(second.get("message")->get("text")) == "track +5V");
    CHECK(str(first.get("properties")->get("uuid")) == "a");
    CHECK(second.get("id")->number == 1);
    CHECK(str(result.get("properties")->get("layer")) == "F.Cu");
    CHECK(result.get("properties")->get("pos")->array.size() == 2);
    CHECK(str(result.get("properties")->get("rule")).empty());
    CHECK(result.get("suppressions") == nullptr);
}

TEST_CASE("a SARIF log of a board with no findings has an empty list of results", "[sarif]") {
    const Board b = read_board(Pcb().str());
    const Json r = sarif(b, run_drc(b, size_rules()));
    REQUIRE(r.get("results") != nullptr);
    CHECK(r.get("results")->is_array());
    CHECK(r.get("results")->array.empty());
    CHECK(r.get("invocations")->array.at(0).get("executionSuccessful")->boolean);
}

TEST_CASE("each finding type is one SARIF rule", "[sarif]") {
    Board b = tracks();
    Rules rules;
    rules.severities = {{"clearance", "warning"}, {"creepage", "ignore"}};
    DrcResult r;
    const std::vector<const char*> types = {vt::kClearance,    vt::kShorting,   vt::kTracksCrossing, vt::kHoleClearance, vt::kHoleToHole,
                                            vt::kHolesColocated, vt::kEdgeClearance, vt::kTrackWidth, vt::kNotAllowed,  vt::kViaDiameter,
                                            vt::kDrill,        vt::kMicroviaDrill, vt::kAnnular,    vt::kCreepage,       vt::kTrackAngle,
                                            vt::kTrackSegmentLength, vt::kCourtyardsOverlap, vt::kPthInCourtyard, vt::kNpthInCourtyard,
                                            vt::kMalformedCourtyard, vt::kMissingCourtyard, vt::kPostMachined, vt::kViaCentre,
                                            vt::kGenericError, vt::kGenericWarning, vt::kUnresolved};
    for (const char* t : types) r.violations.push_back(finding(t, {track(0)}));
    r.violations.push_back(finding("some_new_type", {track(0)}));  // no text for it: still a rule
    const Json j = sarif(b, r, "x", true, rules);
    const auto& list = j.get("tool")->get("driver")->get("rules")->array;
    REQUIRE(list.size() == types.size() + 1);
    std::set<std::string> ids;
    for (const Json& rule : list) {
        const std::string id = str(rule.get("id"));
        CAPTURE(id);
        CHECK(ids.insert(id).second);
        for (const char* key : {"shortDescription", "fullDescription", "help"}) CHECK_FALSE(str(rule.get(key)->get("text")).empty());
        const bool described = str(rule.get("shortDescription")->get("text")) != id;
        CHECK(described == (id != "some_new_type"));
        const Json* config = rule.get("defaultConfiguration");
        if (id == "creepage" || id == "missing_courtyard" || id == "track_not_centered_on_via") {
            CHECK_FALSE(config->get("enabled")->boolean);
            CHECK(config->get("level") == nullptr);
        } else {
            const bool warning = id == "clearance" || id == "hole_to_hole" || id == "holes_co_located" || id == "generic_warning";
            CHECK(str(config->get("level")) == (warning ? "warning" : "error"));
        }
    }
    for (const Json& result : j.get("results")->array)
        CHECK(str(list.at(static_cast<std::size_t>(result.get("ruleIndex")->number)).get("id")) == str(result.get("ruleId")));
    // The rules do not depend on what was found.
    CHECK(sarif(b, DrcResult{}).get("tool")->get("driver")->get("rules")->array.size() == types.size());
}

TEST_CASE("the type of an excluded finding is a SARIF rule too", "[sarif][exclusions]") {
    // Excluded findings do not count, but they are results: each needs its rule.
    const Board b = tracks();
    DrcResult r;
    r.violations = {finding("some_new_type", {track(0)}), finding("other_new_type", {track(1)}), finding("some_new_type", {track(2)})};
    r.violations[0].exclusion = 0;
    REQUIRE(count_by_type(r).size() == 2);
    r.violations[1].exclusion = r.violations[2].exclusion = 0;
    REQUIRE(count_by_type(r).empty());
    const Json j = sarif(b, r);
    const auto& rules = j.get("tool")->get("driver")->get("rules")->array;
    const auto& results = j.get("results")->array;
    REQUIRE(results.size() == 3);
    std::multiset<std::string> ids;
    for (const Json& rule : rules) ids.insert(str(rule.get("id")));
    CHECK(ids.count("some_new_type") == 1);
    CHECK(ids.count("other_new_type") == 1);
    for (const Json& result : results) {
        CHECK(str(rules.at(static_cast<std::size_t>(result.get("ruleIndex")->number)).get("id")) == str(result.get("ruleId")));
        CHECK(result.get("suppressions")->array.size() == 1);
    }
}

TEST_CASE("a SARIF result gives a line only when the reader knows it", "[sarif]") {
    Board b = tracks();
    b.tracks[0].line = 0;
    DrcResult r;
    r.violations = {finding(vt::kClearance, {track(0), track(1)}), finding(vt::kClearance, {})};
    const Json j = sarif(b, r);
    const auto& results = j.get("results")->array;
    CHECK(place(results[0].get("locations")->array[0])->get("region") == nullptr);
    CHECK(place(results[0].get("relatedLocations")->array[0])->get("region") != nullptr);
    // A finding with no items still has the board as its location.
    REQUIRE(results[1].get("locations")->array.size() == 1);
    CHECK(str(place(results[1].get("locations")->array[0])->get("artifactLocation")->get("uri")) == "board.kicad_pcb");
    CHECK(results[1].get("relatedLocations") == nullptr);
}

TEST_CASE("a SARIF fingerprint comes from the type and the items", "[sarif]") {
    auto first = [](const Board& b) {
        const Json j = sarif(b, run_drc(b, size_rules()));
        REQUIRE(j.get("results")->array.size() == 1);
        return fingerprint(j.get("results")->array[0]);
    };
    const std::string print = first(tracks());
    CHECK(print.size() == 18);
    CHECK(print.substr(16) == ":1");
    CHECK(print == first(tracks()));
    // An item that is not related moves, or comes first in the file, so that the lines change.
    CHECK(print == first(tracks(25)));
    CHECK(print == first(tracks(25, true)));

    // The type, each item and nothing else count. The order of the items does not.
    const Board b = tracks();
    auto of = [&](std::vector<Violation> vs) {
        DrcResult r;
        r.violations = std::move(vs);
        std::vector<std::string> out;
        const Json j = sarif(b, r);
        for (const Json& x : j.get("results")->array) out.push_back(fingerprint(x));
        return out;
    };
    const std::string same = of({finding(vt::kClearance, {track(0), track(1)})})[0];
    CHECK(same == print);
    CHECK(of({finding(vt::kClearance, {track(1), track(0)}, "warning")})[0] == same);
    CHECK(of({finding(vt::kShorting, {track(0), track(1)})})[0] != same);
    CHECK(of({finding(vt::kClearance, {track(0), track(2)})})[0] != same);
    CHECK(of({finding(vt::kClearance, {track(0)})})[0] != same);
    // Two findings of the same items (on two layers) are numbered, also with others between them.
    const auto more = of({finding(vt::kClearance, {track(0), track(1)}), finding(vt::kClearance, {track(0), track(2)}),
                          finding(vt::kClearance, {track(1), track(0)})});
    CHECK(more[0] == same);
    CHECK(more[1].substr(16) == ":1");
    CHECK(more[2] == same.substr(0, 16) + ":2");
}

TEST_CASE("items with no id in the file have a fingerprint from their names", "[sarif]") {
    auto of = [](const std::string& net) {
        const Board b = read_board(Pcb().segment(0, 0, 10, 0, 0.2, "F.Cu", net).segment(0, 0.3, 10, 0.3, 0.2, "F.Cu", "+5V").str());
        DrcResult r;
        r.violations = {finding(vt::kClearance, {track(0), track(1)})};
        const Json j = sarif(b, r);
        return fingerprint(j.get("results")->array[0]);
    };
    CHECK(of("GND") == of("GND"));
    CHECK(of("GND") != of("SIG"));
}

TEST_CASE("SARIF levels and suppressions follow the severities", "[sarif]") {
    const Board b = tracks();
    Rules rules;
    rules.severities = {{"clearance", "warning"}};
    DrcResult r;
    r.violations = {finding(vt::kClearance, {track(0)}), finding(vt::kClearance, {track(1)}, "warning")};
    Json j = sarif(b, r, "x", true, rules);
    CHECK(str(j.get("results")->array[0].get("level")) == "error");
    CHECK(str(j.get("results")->array[1].get("level")) == "warning");
    CHECK(j.get("results")->array[0].get("suppressions") == nullptr);
    // An excluded finding keeps the severity of the board. Then every result has the list.
    r.violations.push_back(finding(vt::kClearance, {track(2)}, "warning"));
    r.violations.back().rule_severity = "exclusion";  // by a custom rule: no comment
    r.violations.push_back(finding(vt::kShorting, {track(2)}));
    r.violations.back().exclusion = 1;  // by the project
    r.violations.push_back(finding(vt::kShorting, {track(1)}));
    r.violations.back().exclusion = Violation::kUnconfirmed;
    rules.exclusions.resize(2);
    rules.exclusions[1].comment = "a \"net tie\" {R1}";
    j = sarif(b, r, "x", true, rules);
    const auto& results = j.get("results")->array;
    CHECK(results[0].get("suppressions")->array.empty());
    CHECK(results[1].get("suppressions")->array.empty());
    REQUIRE(results[2].get("suppressions")->array.size() == 1);
    CHECK(str(results[2].get("suppressions")->array[0].get("kind")) == "external");
    CHECK(str(results[2].get("suppressions")->array[0].get("status")) == "accepted");
    CHECK(results[2].get("suppressions")->array[0].get("justification") == nullptr);
    REQUIRE(results[3].get("suppressions")->array.size() == 1);
    CHECK(str(results[3].get("suppressions")->array[0].get("justification")) == "a \"net tie\" {R1}");  // as the user wrote it
    CHECK(str(results[2].get("level")) == "warning");
    CHECK(str(results[3].get("level")) == "error");
    // An exclusion that is not confirmed suppresses nothing.
    CHECK(results[4].get("suppressions")->array.empty());
    CHECK(results[4].get("properties")->get("exclusion_unconfirmed")->boolean);
    CHECK(results[3].get("properties")->get("exclusion_unconfirmed") == nullptr);
}

TEST_CASE("a SARIF log says when the check is not complete", "[sarif]") {
    Board b = tracks();
    b.notes = {"a note", "a \"second\" note"};
    auto notifications = [&](bool complete) {
        const Json j = sarif(b, DrcResult{}, "x", complete);
        const Json& i = j.get("invocations")->array.at(0);
        CHECK(i.get("executionSuccessful")->boolean == complete);
        std::vector<std::string> out;
        for (const Json& n : i.get("toolExecutionNotifications")->array) out.push_back(str(n.get("level")) + ": " + str(n.get("message")->get("text")));
        return out;
    };
    CHECK(notifications(true) == std::vector<std::string>{"note: a note", "note: a \"second\" note"});
    const auto part = notifications(false);
    REQUIRE(part.size() == 3);
    CHECK_THAT(part[0], ContainsSubstring("error: The check is not complete"));
    CHECK(part[2] == "note: a \"second\" note");
    b.notes.clear();
    CHECK(notifications(true).empty());
    CHECK(notifications(false).size() == 1);
}

TEST_CASE("net names cannot change the text of a SARIF message", "[sarif]") {
    Board b = tracks();
    b.nets[static_cast<std::size_t>(b.tracks[0].net)] = "~{RESET}";
    b.nets[static_cast<std::size_t>(b.tracks[1].net)] = "[x](http://example.com){0}\"";
    b.notes = {"net {1}"};
    DrcResult r;
    r.violations = {finding(vt::kClearance, {track(0), track(1)})};
    const Json j = sarif(b, r);
    const std::string message = str(j.get("results")->array[0].get("message")->get("text"));
    CHECK_THAT(message, ContainsSubstring("~{{RESET}}"));                             // braces are doubled
    CHECK_THAT(message, ContainsSubstring("[x] (http://example.com){{0}}\""));        // not a link
    CHECK(str(j.get("invocations")->array[0].get("toolExecutionNotifications")->array[0].get("message")->get("text")) == "net {{1}}");
}

TEST_CASE("the path of the board is a URI in a SARIF log", "[sarif]") {
    Board b = tracks();
    DrcResult r;
    r.violations = {finding(vt::kClearance, {track(0)})};
    struct Where {
        std::string uri;
        bool relative;
    };
    auto of = [&](const std::string& source) {
        const Json j = sarif(b, r, source);
        const Json* a = place(j.get("results")->array[0].get("locations")->array[0])->get("artifactLocation");
        const bool relative = a->get("uriBaseId") != nullptr;
        CHECK((j.get("originalUriBaseIds") != nullptr) == relative);
        return Where{str(a->get("uri")), relative};
    };
    CHECK(of("boards/a.kicad_pcb").uri == "boards/a.kicad_pcb");
    CHECK(of("boards/a.kicad_pcb").relative);
    CHECK(of("./boards//./a.kicad_pcb").uri == "boards/a.kicad_pcb");
    CHECK(of("my board #1 100%.kicad_pcb").uri == "my%20board%20%231%20100%25.kicad_pcb");
    // An absolute path, and a path with "..", which SARIF does not allow.
    const fs::path dir = fs::weakly_canonical(hd::test::tmp_dir());
    const Where absolute = of((dir / "a b.kicad_pcb").string());
    CHECK_FALSE(absolute.relative);
    CHECK(absolute.uri.rfind("file:///", 0) == 0);
    CHECK_THAT(absolute.uri, ContainsSubstring("/a%20b.kicad_pcb"));
    CHECK(of((dir / "x" / ".." / "a b.kicad_pcb").string()).uri == absolute.uri);
    const Where up = of("../a.kicad_pcb");
    CHECK_FALSE(up.relative);
    CHECK(up.uri.rfind("file:///", 0) == 0);
    CHECK(up.uri.find("..") == std::string::npos);
#ifdef _WIN32
    CHECK(of("boards\\a.kicad_pcb").uri == "boards/a.kicad_pcb");
    CHECK(of("C:\\pcb\\a:b.kicad_pcb").uri == "file:///C:/pcb/a%3Ab.kicad_pcb");
    CHECK(of("\\\\server\\share\\a.kicad_pcb").uri == "file://server/share/a.kicad_pcb");
#else
    CHECK(of("a:b\\c.kicad_pcb").uri == "a%3Ab%5Cc.kicad_pcb");
    CHECK(of("/pcb/\xC3\xA9.kicad_pcb").uri == "file:///pcb/%C3%A9.kicad_pcb");
#endif
}

TEST_CASE("cli --format chooses the format of the report", "[cli][sarif]") {
    Pcb p;
    for (int i = 0; i < 12; ++i) p.segment(0, i * 0.3, 10, i * 0.3, 0.2, "F.Cu", i % 2 ? "GND" : "+5V", "t" + std::to_string(i));
    hd::test::write_tmp("sarif.kicad_pro", hd::test::kIgnoreDanglingProject);
    const std::string in = hd::test::write_tmp("sarif.kicad_pcb", p.str()).string();
    const Run r = run({"--input", in, "--report", "-", "--format", "sarif"});
    CHECK(r.rc == kExitViolations);
    CHECK(parse_json(r.out).get("runs")->array[0].get("results")->array.size() == 11);
    // The same log for each run and number of threads: it has no times.
    CHECK(run({"--input", in, "--report", "-", "--format", "sarif", "--threads", "1"}).out == r.out);
    CHECK(run({"--input", in, "--report", "-", "--format", "sarif", "--threads", "7", "-v"}).out == r.out);
    // A file has the same text, and stdout then has the summary.
    const std::string file = (hd::test::tmp_dir() / "sarif.sarif").string();
    const Run f = run({"--input", in, "--report", file, "--format", "sarif"});
    CHECK(f.rc == kExitViolations);
    CHECK_THAT(f.out, ContainsSubstring("11 violations (clearance: 11)"));
    CHECK(hd::test::read_file(file) == r.out);
    // json is the default.
    CHECK(parse_json(run({"--input", in, "--report", "-"}).out).get("violations") != nullptr);
    CHECK(parse_json(run({"--input", in, "--report", "-", "--format", "json", "--timing"}).out).get("timing") != nullptr);

    auto usage = [&](std::vector<std::string> args, const std::string& message) {
        args.insert(args.begin(), {"--input", in});
        const Run u = run(args);
        CHECK(u.rc == kExitUsage);
        CHECK_THAT(u.err, ContainsSubstring(message));
    };
    usage({"--report", "-", "--format"}, "--format needs json, sarif, kicad-json or kicad-report");
    usage({"--report", "-", "--format", "SARIF"}, "--format needs json, sarif, kicad-json or kicad-report");
    usage({"--format", "sarif"}, "--format needs --report");
    usage({"--report", "-", "--format", "sarif", "--timing"}, "--timing is only for the json format");
    CHECK_THAT(run({"--help"}).out, ContainsSubstring("--format FORMAT"));
}

TEST_CASE("cli marks a SARIF log of an incomplete check", "[cli][sarif]") {
    hd::test::write_tmp("sarif_part.kicad_pro", hd::test::kIgnoreDanglingProject);
    const std::string in = hd::test::write_tmp("sarif_part.kicad_pcb", Pcb().segment(0, 0, 10, 0, 0.2, "F.Cu", "GND").str()).string();
    hd::test::write_tmp("sarif_part.kicad_dru", "(version 1)\n(rule r (condition \"A.inNetChain('bus')\") (constraint clearance (min 1mm)))\n");
    const Run r = run({"--input", in, "--report", "-", "--format", "sarif"});
    CHECK(r.rc == kExitIncomplete);
    const Json j = parse_json(r.out);
    const Json& i = j.get("runs")->array[0].get("invocations")->array[0];
    CHECK_FALSE(i.get("executionSuccessful")->boolean);
    CHECK_THAT(r.out, ContainsSubstring("custom rule 'r' (line 2) not applied"));
}

TEST_CASE("SARIF properties distinguish an empty custom rule name from board setup", "[sarif]") {
    const Board b = tracks();
    Rules rules;
    rules.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1)\n(rule \"\" (constraint track_width (min 0.3mm)))\n", {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(custom_rules_complete(rules));
    DrcResult r;
    Violation custom = finding(vt::kTrackWidth, {track(0)});
    custom.rule = 0;
    Violation setup = finding(vt::kTrackWidth, {track(1)});
    r.violations = {custom, setup};
    const Json j = sarif(b, r, "x", true, rules);
    const auto& results = j.get("results")->array;
    REQUIRE(results.size() == 2);
    CHECK(str(results[0].get("properties")->get("rule")).empty());
    REQUIRE(results[0].get("properties")->get("rule_index") != nullptr);
    CHECK(results[0].get("properties")->get("rule_index")->number == 0);
    CHECK(str(results[1].get("properties")->get("rule")).empty());
    CHECK(results[1].get("properties")->get("rule_index") == nullptr);
}
