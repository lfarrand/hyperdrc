// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/cli.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <sstream>
#include <system_error>

#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/json.hpp"
#include "hd/kicad_report.hpp"
#include "hd/project.hpp"
#include "hd/report.hpp"
#include "hd/rules.hpp"
#include "hd/sexpr.hpp"
#include "hd/timing.hpp"

namespace fs = std::filesystem;

namespace hd {

namespace {

const char* kUsage = R"(hyperdrc 0.1.0 - HyperDRC: high-performance design rule checking for KiCad

Usage:
  hyperdrc --input board.kicad_pcb [--report report.json] [options]

Checks tracks, arcs, vias, pads and zone fills against each other, the board outline and
rule areas (keepouts), with KiCad's rules and semantics. Graphics and text on copper layers
are not checked yet (a creepage check then says it is not complete), nor zones KiCad hasn't
filled (the report says how many were skipped). The report marks a check incomplete
for arcs in Edge.Cuts polygons, arcs with equal ends, large-radius arcs that KiCad
measures as two chords, Edge.Cuts graphics that are not read (Bezier curves and
pre-KiCad-6 arcs), and parts of a file older than KiCad 6 that it does not read (some
arcs, zone fills and layer names, and the rules in the board file).

Rules come from the project file next to the board (board.kicad_pro), like KiCad, and the
custom rules from board.kicad_dru. A custom rule HyperDRC can't apply yet is listed in the
notes and the report, and the exit code says so. Any option below overrides the project.
The default JSON report shows exclusions from the project (drc_exclusions). They count only
with --severity-exclusions or --severity-all. The marker must match to 1 nm. If HyperDRC cannot
confirm the marker, the finding keeps its severity. JSON marks it "exclusion_unconfirmed".
Both KiCad formats give a warning on stderr in this case.
Distances are in micrometres.
  --project FILE            read the rules from FILE instead
  --no-project              ignore the project: hyperdrc defaults plus the options below
  --no-custom-rules         ignore board.kicad_dru
  --clearance-um N          Default net class clearance (default 200)
  --min-clearance-um N      board-wide minimum clearance floor (default 0)
  --netclass NAME=N         clearance of net class NAME (repeatable)
  --net-class NET=NAME      assign net NET to class NAME (repeatable)
  --netclass-pattern PAT=NAME  nets matching PAT (a whole-name wildcard with * and ?, or a
                            regular expression; case-sensitive) are in class NAME (repeatable)
  --min-track-width-um N    minimum track width (default 0 = not checked)
  --min-via-diameter-um N   minimum via diameter (default 0 = not checked)
  --min-drill-um N          minimum via drill (default 0 = not checked)
  --min-annular-um N        minimum via annular ring (default 0 = not checked)
  --hole-to-hole-um N       drill to drill, any nets (default 250; 0: no hole to hole
                            test, co-located holes included, unless a custom rule sets one)
  --hole-clearance-um N     drill to other-net copper (default 250)
  --edge-clearance-um N     copper to board outline (default 500)
  --epsilon-um N            distance rules are relaxed by this much (default 0.5, KiCad's
                            DRCEpsilon)

Other options:
  --report FILE             write the report to FILE ("-" = stdout). In HyperDRC's own format,
                            "complete" is false if a requested check was incomplete
  --format FORMAT           json (default), sarif (SARIF 2.1.0), kicad-json or kicad-report
                            Requires --report. KiCad formats omit exclusions by default
  --baseline FILE           compare with a previous HyperDRC JSON report. Only new findings
                            count for the exit code. Use with JSON or SARIF output only
  --all-track-errors        a pair with a copper finding also gets its hole clearance finding
                            (as kicad-cli pcb drc --all-track-errors)
  --keep-nets               keep every track's and via's net as in the file: copper of two
                            nets that touches is a short (KiCad first gives tracks and vias
                            the net of the pads they touch, and reports none there)
  --creepage-kicad          creepage as KiCad measures it: each copper layer alone, only the
                            two nets' copper, paths blocked by track centre lines. The default
                            is the physical surface: both outer faces joined over the board
                            edge and the walls of slots and unplated holes, other copper
                            crossed for free (never longer than KiCad's)
  --no-creepage             don't check creepage (its custom rules are then not applied)
  --threads N               threads for reading and checking (default: all cores, up to 8 to
                            read; output is the same for any N)
  --max-print N             violations listed on stdout (default 20, 0 = none)
  --severity-error          report the errors. The four --severity options are kicad-cli's and
                            can be combined; the report, stdout and the exit code then cover
                            only the severities named. Errors and warnings count by default
  --severity-warning        report the warnings
  --severity-exclusions     report the excluded findings, which then count as violations
  --severity-all            report all three
  --exit-code-violations    exit code 5 when there are violations, as kicad-cli (not 2)
  -q, --quiet               no summary on stdout
  -v, --verbose             notes and the time of each stage on stderr
  --timing                  add the time of each stage to the JSON report ("timing", in s;
                            it describes the run, so it varies from run to run)
  -h, --help                this text
  --version                 print version

Exit codes (exclusions count only if requested, and with --baseline only new findings count):
0 no violations, 2 violations found, 3 no violations but some custom rules not applied or not
fully checked, or some zones not filled (the board isn't proven clean), 5 violations found
with --exit-code-violations, 1 error, 64 bad command line.
)";

bool to_number(const std::string& s, double& v) {
    std::size_t pos = 0;
    try {
        v = std::stod(s, &pos);
    } catch (...) {
        return false;
    }
    return pos == s.size() && std::isfinite(v);
}

bool split_eq(const std::string& s, std::string& k, std::string& v) {
    auto p = s.rfind('=');
    if (p == std::string::npos || p == 0 || p + 1 == s.size()) return false;
    k = s.substr(0, p);
    v = s.substr(p + 1);
    return true;
}

enum class Format { Json, Sarif, KicadJson, KicadReport };

std::optional<Format> format_named(const std::string& name) {
    if (name == "json") return Format::Json;
    if (name == "sarif") return Format::Sarif;
    if (name == "kicad-json") return Format::KicadJson;
    if (name == "kicad-report") return Format::KicadReport;
    return std::nullopt;
}

struct Options {
    std::string input, report, project, baseline;
    std::optional<Format> format;  // not given: Json
    bool kicad_format() const { return format == Format::KicadJson || format == Format::KicadReport; }
    bool no_project = false;
    bool no_custom_rules = false;
    // Rule overrides, applied after the project: option name -> nm.
    std::vector<std::pair<std::string, double>> overrides;
    std::vector<std::pair<std::string, double>> class_clearances;
    std::vector<std::pair<std::string, std::string>> net_classes, class_patterns;
    int threads = 0;
    bool all_track_errors = false;
    bool keep_nets = false;
    bool no_creepage = false, creepage_kicad = false;
    long max_print = 20;
    std::optional<unsigned> severities;  // sev:: bits; empty: no --severity option
    bool exit_code_violations = false;
    bool quiet = false, verbose = false;
    bool timing = false;
};

double* rule_field(Rules& r, const std::string& opt) {
    static const std::map<std::string, double Rules::*> fields = {
        {"--clearance-um", &Rules::clearance},          {"--min-clearance-um", &Rules::min_clearance},
        {"--min-track-width-um", &Rules::min_track_width}, {"--min-via-diameter-um", &Rules::min_via_diameter},
        {"--min-drill-um", &Rules::min_drill},          {"--min-annular-um", &Rules::min_annular},
        {"--hole-to-hole-um", &Rules::hole_to_hole},    {"--hole-clearance-um", &Rules::hole_clearance},
        {"--edge-clearance-um", &Rules::edge_clearance}, {"--epsilon-um", &Rules::epsilon},
    };
    auto it = fields.find(opt);
    return it == fields.end() ? nullptr : &(r.*(it->second));
}

void apply_overrides(const Options& o, Rules& r) {
    for (const auto& [opt, nm] : o.overrides) *rule_field(r, opt) = nm;
    for (const auto& [name, nm] : o.class_clearances) {
        if (name == "Default") r.clearance = nm;
        else r.set_class_clearance(name, nm);
    }
    for (const auto& [net, cls] : o.net_classes) r.assignments[net].push_back(cls);
    for (const auto& [pat, cls] : o.class_patterns) r.add_pattern(pat, cls);
}

// Returns nullopt on success, or an exit code to return immediately.
std::optional<int> parse(const std::vector<std::string>& args, Options& o, std::ostream& out, std::ostream& err) {
    auto usage_error = [&](const std::string& msg) {
        err << "hyperdrc: " << msg << "\n(run hyperdrc --help for usage)\n";
        return kExitUsage;
    };
    constexpr double kMaxUm = 1e6;  // 1 m: anything larger is a typo
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto value = [&](std::string& v) -> bool {
            if (i + 1 >= args.size()) return false;
            v = args[++i];
            return true;
        };
        std::string v;
        if (a == "-h" || a == "--help") {
            out << kUsage;
            return kExitClean;
        }
        if (a == "--version") {
            out << "hyperdrc " << kVersion << "\n";
            return kExitClean;
        }
        if (a == "-q" || a == "--quiet") {
            o.quiet = true;
        } else if (a == "-v" || a == "--verbose") {
            o.verbose = true;
        } else if (a == "--timing") {
            o.timing = true;
        } else if (a == "--input") {
            if (!value(o.input)) return usage_error("--input needs a file");
        } else if (a == "--report") {
            if (!value(o.report)) return usage_error("--report needs a file");
        } else if (a == "--format") {
            if (!value(v) || !(o.format = format_named(v)))
                return usage_error("--format needs json, sarif, kicad-json or kicad-report");
        } else if (a == "--baseline") {
            if (!value(o.baseline) || o.baseline.empty()) return usage_error("--baseline needs a file");
        } else if (a == "--project") {
            if (!value(o.project)) return usage_error("--project needs a file");
        } else if (a == "--no-project") {
            o.no_project = true;
        } else if (a == "--no-custom-rules") {
            o.no_custom_rules = true;
        } else if (a == "--all-track-errors") {
            o.all_track_errors = true;
        } else if (a == "--keep-nets") {
            o.keep_nets = true;
        } else if (a == "--no-creepage") {
            o.no_creepage = true;
        } else if (a == "--creepage-kicad") {
            o.creepage_kicad = true;
        } else if (a == "--severity-all") {
            o.severities = sev::kAll;
        } else if (a == "--severity-error") {
            o.severities = o.severities.value_or(0) | sev::kError;
        } else if (a == "--severity-warning") {
            o.severities = o.severities.value_or(0) | sev::kWarning;
        } else if (a == "--severity-exclusions") {
            o.severities = o.severities.value_or(0) | sev::kExclusion;
        } else if (a == "--exit-code-violations") {
            o.exit_code_violations = true;
        } else if (Rules probe; rule_field(probe, a)) {
            double n = 0;
            if (!value(v) || !to_number(v, n) || n < 0 || n > kMaxUm)
                return usage_error(a + " needs a number of micrometres from 0 to 1000000");
            o.overrides.emplace_back(a, std::round(n * 1000));
        } else if (a == "--netclass") {
            std::string name, val;
            double n = 0;
            if (!value(v) || !split_eq(v, name, val) || !to_number(val, n) || n < 0 || n > kMaxUm)
                return usage_error("--netclass needs NAME=MICROMETRES");
            o.class_clearances.emplace_back(name, std::round(n * 1000));
        } else if (a == "--net-class") {
            std::string net, cls;
            if (!value(v) || !split_eq(v, net, cls)) return usage_error("--net-class needs NET=CLASS");
            o.net_classes.emplace_back(net, cls);
        } else if (a == "--netclass-pattern") {
            std::string pat, cls;
            if (!value(v) || !split_eq(v, pat, cls)) return usage_error("--netclass-pattern needs PATTERN=CLASS");
            o.class_patterns.emplace_back(pat, cls);
        } else if (a == "--threads") {
            double n = 0;
            if (!value(v) || !to_number(v, n) || n < 1 || n > 1024 || n != std::floor(n))
                return usage_error("--threads needs a whole number from 1 to 1024");
            o.threads = static_cast<int>(n);
        } else if (a == "--max-print") {
            double n = 0;
            if (!value(v) || !to_number(v, n) || n < 0 || n > 1e9 || n != std::floor(n))
                return usage_error("--max-print needs a whole number >= 0");
            o.max_print = static_cast<long>(n);
        } else {
            return usage_error("unknown option " + a);
        }
    }
    if (o.input.empty()) return usage_error("--input is required");
    if (o.no_project && !o.project.empty()) return usage_error("--project and --no-project are exclusive");
    if (o.kicad_format() && !o.baseline.empty())
        return usage_error("--baseline cannot be used with --format kicad-json or kicad-report. Use json or sarif.");
    if (o.format && o.report.empty()) return usage_error("--format needs --report");
    if (o.timing && o.format.value_or(Format::Json) != Format::Json)
        return usage_error("--timing is only for the json format");
    return std::nullopt;
}

// Read the custom rules, note what can't be applied; true if some can't (or the file is
// rejected), so the board can't be called clean.
bool load_custom_rules(const fs::path& path, const Board& b, Rules& rules, std::vector<std::string>& notes, bool creepage) {
    std::error_code ec;
    std::ifstream f(path, std::ios::binary);
    if (!f || !fs::is_regular_file(path, ec)) throw std::runtime_error("cannot read " + path.string());
    std::ostringstream text;
    text << f.rdbuf();
    std::vector<std::vector<std::string>> names;
    for (std::size_t l = 0; l < b.copper_layers.size(); ++l) {
        names.push_back({b.copper_layers[l]});
        if (l < b.copper_user_names.size() && !b.copper_user_names[l].empty()) names.back().push_back(b.copper_user_names[l]);
    }
    auto file = std::make_shared<RuleFile>(parse_rule_file(text.str(), names));
    if (!creepage)
        for (auto& r : file->rules)
            for (const auto& k : r.constraints)
                if (k.type == Constraint::Creepage) {
                    r.not_applied.push_back("creepage is not checked (--no-creepage)");
                    break;
                }
    const std::string name = path.filename().string();
    bool incomplete = false;
    if (!file->errors.empty()) {
        notes.push_back("custom rules in " + name + " not applied: KiCad rejects the file (" + file->errors.front() +
                        (file->errors.size() > 1 ? ", and " + std::to_string(file->errors.size() - 1) + " more" : std::string()) + ")");
        incomplete = true;  // what KiCad would make of it is unknown: fail closed
    } else {
        std::size_t applied = 0, not_applied = 0, other = 0;
        for (const auto& r : file->rules) {
            if (r.applied()) ++applied;
            else if (r.checked()) ++not_applied;
            else ++other;
        }
        notes.push_back("custom rules in " + name + ": " + std::to_string(applied) + " applied, " + std::to_string(not_applied) +
                        " not applied, " + std::to_string(other) + " only with constraints HyperDRC doesn't check");
        for (const auto& r : file->rules) {
            if (!r.checked() || r.applied()) continue;
            incomplete = true;
            notes.push_back("custom rule '" + r.name + "' (line " + std::to_string(r.line) + ") not applied: " + r.not_applied.front());
        }
    }
    rules.custom = std::move(file);
    return incomplete;
}

// The earlier report of --baseline. A pipe is a file too: --baseline <(git show main:drc.json).
Baseline load_baseline(const std::string& path) {
    std::error_code ec;
    std::ifstream f(path, std::ios::binary);
    std::ostringstream text;
    if (f && !fs::is_directory(path, ec)) text << f.rdbuf();
    else f.setstate(std::ios::badbit);
    if (f.bad()) throw std::runtime_error("cannot read the baseline " + path);
    return read_baseline(text.str(), path);
}

// The stages for -v, one per line, in milliseconds, after the report is written (formatting it
// is a stage; with no report it is 0).
std::string verbose_timing(const ReportTiming& t) {
    std::ostringstream o;
    char buf[96];
    o << "timing (ms):\n";
    for (std::size_t i = 0; i < kStageCount; ++i) {
        std::snprintf(buf, sizeof buf, "  %-20s %10.3f\n", kStageNames[i], t.stages.seconds[i] * 1e3);
        o << buf;
    }
    std::snprintf(buf, sizeof buf, "  %-20s %10.3f\n", "total", t.total * 1e3);
    o << buf;
    return o.str();
}

// The report in one of KiCad's formats. With `timing`, adds the time it takes to format it, as
// write_json does.
void write_kicad(std::ostream& os, const Options& o, const Board& b, const Rules& rules, const DrcResult& r, ReportTiming* timing) {
    const auto t0 = std::chrono::steady_clock::now();
    KicadReportOptions opt;
    if (o.severities) {
        opt.errors = (*o.severities & sev::kError) != 0;
        opt.warnings = (*o.severities & sev::kWarning) != 0;
        opt.exclusions = (*o.severities & sev::kExclusion) != 0;
    }
    if (o.no_creepage) opt.not_checked.push_back(vt::kCreepage);
    const KicadReport report = make_kicad_report(b, rules, r, o.input, opt);
    std::ostringstream text;
    if (o.format == Format::KicadJson) write_kicad_json(text, report);
    else write_kicad_text(text, report);
    if (timing) {
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        timing->stages[Stage::Write] += secs;
        timing->total += secs;
    }
    os << text.str();
}

bool same_file(const std::string& a, const std::string& b) {
    std::error_code ec;
    if (fs::exists(a, ec) && fs::exists(b, ec)) return fs::equivalent(a, b, ec);
    return fs::weakly_canonical(a, ec) == fs::weakly_canonical(b, ec);
}

}  // namespace

int run_cli(const std::vector<std::string>& args, std::ostream& out, std::ostream& err) {
    Options o;
    if (auto rc = parse(args, o, out, err)) return *rc;
    const std::string tmp = o.report + ".hyperdrc-tmp";
    if (!o.report.empty() && o.report != "-") {
        const auto overwrites = [&](const std::string& file) {
            return same_file(o.report, file) || same_file(tmp, file);
        };
        const std::string proj = o.project.empty() ? project_for(o.input).string() : o.project;
        if (overwrites(o.input) || overwrites(proj)) {
            err << "hyperdrc: --report must not name the input file or its project\n";
            return kExitUsage;
        }
        if (!o.baseline.empty() && overwrites(o.baseline)) {
            err << "hyperdrc: --report must not name the baseline: its new findings would be known in the next run\n";
            return kExitUsage;
        }
    }
    try {
        const auto t_start = std::chrono::steady_clock::now();
        ReportTiming timing;
        Board b = load_board(o.input, &timing.stages, static_cast<unsigned>(o.threads));
        StageTimer read_rules(&timing.stages, Stage::ReadRules);
        std::optional<Baseline> baseline;
        if (!o.baseline.empty()) baseline = load_baseline(o.baseline);
        Rules rules;
        std::vector<std::string> rule_notes;
        if (!o.no_project) {
            fs::path proj = o.project.empty() ? project_for(o.input) : fs::path(o.project);
            std::error_code ec;
            if (!o.project.empty() || fs::exists(proj, ec)) {
                load_project(proj, rules, rule_notes);
                rule_notes.insert(rule_notes.begin(), "rules from " + proj.string());
            } else {
                rule_notes.push_back("no project file " + proj.string() + "; using hyperdrc's default rules");
            }
        }
        apply_overrides(o, rules);
        bool incomplete = false;
        if (!o.no_custom_rules) {
            fs::path dru = fs::path(o.input).replace_extension(".kicad_dru");
            std::error_code ec;
            if (fs::exists(dru, ec)) {
                incomplete = load_custom_rules(dru, b, rules, rule_notes, !o.no_creepage);
                rules.custom_source = dru.filename().string();
            }
        }
        read_rules.stop();
        if (b.incomplete_geometry || b.unread_rules) incomplete = true;
        b.notes.insert(b.notes.begin(), rule_notes.begin(), rule_notes.end());
        // A copper zone KiCad hasn't filled has no copper to check yet: not proven clean.
        for (const auto& z : b.zones)
            if (!z.rule_area && !z.filled && z.layers) incomplete = true;
        // Creepage runs over all the copper there is, and other copper bridges a path: with
        // copper that is not read (graphics and text on copper layers) it isn't fully checked.
        if (!o.no_creepage && b.unread_copper > 0 && rules.custom) {
            bool asked = false;
            for (const auto& rule : rules.custom->rules)
                for (const auto& k : rule.constraints) asked = asked || (rule.applied() && k.type == Constraint::Creepage && k.min.value_or(0.0) > 0);
            if (asked) {
                incomplete = true;
                b.notes.push_back("creepage not fully checked: " + std::to_string(b.unread_copper) +
                                  " graphics or text item(s) on copper layers are not read, and a path can run through such copper");
            }
        }
        DrcOptions dopt;
        dopt.threads = o.threads;
        dopt.all_track_errors = o.all_track_errors;
        dopt.propagate_nets = !o.keep_nets;
        dopt.creepage = !o.no_creepage;
        dopt.creepage_kicad = o.creepage_kicad;
        // With a baseline, mark the known findings before some are left out: see mark_known.
        if (!baseline) dopt.severities = o.severities;
        DrcResult r = run_drc(b, rules, dopt);
        if (r.ambiguous_nets)
            b.notes.push_back(std::to_string(r.ambiguous_nets) +
                              " group(s) of touching copper of different nets with no pad: KiCad gives each the net of an "
                              "item it picks by memory layout (it can differ between runs); HyperDRC uses the first in the file");
        if (r.creepage_arcs_unchecked) {
            incomplete = true;
            b.notes.push_back("creepage not fully checked: " + std::to_string(r.creepage_arcs_unchecked) +
                              " arc(s) within reach of a curved board edge or hole, which KiCad's model joins in a way "
                              "--creepage-kicad doesn't reproduce (a path round that edge from the arc isn't searched)");
        }
        if (r.track_lengths_unchecked) {
            incomplete = true;
            b.notes.push_back("track_segment_length not fully checked: " + std::to_string(r.track_lengths_unchecked) +
                              " length(s) outside the signed 32-bit range in KiCad");
        }
        if (r.track_joints_unchecked) {
            incomplete = true;
            b.notes.push_back("track_angle not fully checked: " + std::to_string(r.track_joints_unchecked) +
                              " track joint(s) at a wrong angle are so near the edge of a custom pad, or so far from the "
                              "origin, that HyperDRC can't tell if KiCad finds them in the pad (it reports none there)");
        }
        if (baseline)
            if (const std::size_t n = mark_known(b, r, *baseline))
                b.notes.push_back(std::to_string(n) + " finding(s) have an item with no UUID in the board file: they can't be "
                                                      "compared with the baseline and count as new");
        if (baseline && o.severities) select_severities(r, *o.severities);
        // How many findings were left out, and how many of the unconfirmed exclusions are still in.
        const std::size_t hidden = count_severities(r, sev::kAll & ~o.severities.value_or(sev::kAll));
        const std::size_t unconfirmed = static_cast<std::size_t>(
            std::count_if(r.violations.begin(), r.violations.end(), [](const Violation& v) { return v.exclusion == Violation::kUnconfirmed; }));
        if (unconfirmed)
            b.notes.push_back(std::to_string(unconfirmed) +
                              " finding(s) named by a DRC exclusion in the project are still counted: HyperDRC can't work out "
                              "the exact position of KiCad's marker for them (zones, arcs, chamfered and custom pads, creepage "
                              "paths), so it can't tell if the exclusion still applies");
        // Exclusions are asked for, and one of the findings left out can be excluded in KiCad.
        if (r.exclusions_unconfirmed > unconfirmed && o.severities && (*o.severities & sev::kExclusion)) {
            incomplete = true;
            b.notes.push_back(std::to_string(r.exclusions_unconfirmed - unconfirmed) +
                              " finding(s) named by a DRC exclusion in the project are not reported: HyperDRC can't tell if the "
                              "exclusion still applies, so --severity-exclusions can miss them");
        }
        // What counts, less what the baseline knows. The total is not from the list, so a limit on the
        // list can't change it.
        const std::size_t known = count_known(r);
        const std::size_t fresh = count_severities(r, o.severities.value_or(sev::kError | sev::kWarning)) - known;
        timing.stages.merge(r.times);
        timing.total = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
        // Formatting the report is timed when the times are wanted (in the report or on stderr).
        ReportTiming* report_timing = (o.timing || o.verbose) ? &timing : nullptr;

        if (o.verbose) {
            for (const auto& n : b.notes) err << "note: " << n << "\n";
            err << "checked " << r.shapes << " shapes (" << r.pairs_tested << " pair tests) on " << r.threads_used
                << " thread(s) in " << r.seconds << " s\n";
        }
        auto write_report = [&](std::ostream& os) {
            if (o.kicad_format()) return write_kicad(os, o, b, rules, r, report_timing);
            if (o.format != Format::Sarif) return write_json(os, b, rules, r, o.input, report_timing, o.timing, !incomplete);
            const auto t0 = std::chrono::steady_clock::now();
            write_sarif(os, b, rules, r, o.input, !incomplete);
            const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            timing.stages[Stage::Write] += secs;
            timing.total += secs;
        };
        if (!o.report.empty()) {
            if (o.kicad_format() && r.exclusions_unconfirmed)
                err << "hyperdrc: warning: " << r.exclusions_unconfirmed
                    << " unconfirmed DRC exclusion(s). These findings retain their error or warning severity.\n";
            // HyperDRC's own report says what was not checked; KiCad's formats can't.
            if (incomplete && o.kicad_format())
                err << "hyperdrc: the check is not complete, and a report in KiCad's format can't say so (-v gives the reasons)\n";
            if (o.report == "-") {
                write_report(out);
            } else {
                // Write a temporary file next to the report and rename it into place, so a
                // failed write never leaves a truncated report behind.
                std::error_code ec;
                {
                    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
                    if (f) write_report(f);
                    if (f) f.close();
                    if (!f) {
                        fs::remove(tmp, ec);
                        throw std::runtime_error("cannot write " + o.report);
                    }
                }
                fs::rename(tmp, o.report, ec);
                if (ec) {
                    fs::remove(tmp, ec);
                    throw std::runtime_error("cannot write " + o.report);
                }
            }
        }
        if (o.verbose) err << verbose_timing(timing);
        if (!o.quiet && o.report != "-") {
            out << fresh << (baseline ? " new" : "") << " violation" << (fresh == 1 ? "" : "s");
            std::map<std::string, std::size_t> counts;
            for (const auto& v : r.violations)
                if (counted(r, v) && !v.known) ++counts[v.type];
            if (!counts.empty()) {
                out << " (";
                bool first = true;
                for (const auto& [t, n] : counts) {
                    out << (first ? "" : ", ") << t << ": " << n;
                    first = false;
                }
                out << ")";
            }
            if (baseline) out << ", " << known << " known in the baseline";
            if (const std::size_t n = r.violations.size() - count_new(r) - known) out << ", " << n << " excluded";
            out << "\n";
            long shown = 0;
            for (const auto& v : r.violations) {
                if (shown >= o.max_print) break;
                if (v.known || !counted(r, v)) continue;
                out << "  " << describe(b, v) << "\n";
                ++shown;
            }
            if (static_cast<long>(fresh) > shown && shown > 0)
                out << "  ... and " << (static_cast<long>(fresh) - shown) << " more\n";
            if (hidden) {
                out << "not reported (severity):";
                bool first = true;
                for (const auto& [severity, n] : r.by_severity) {
                    if (severity_bit(severity) & *o.severities) continue;
                    out << (first ? " " : ", ") << severity << ": " << n;
                    first = false;
                }
                out << "\n";
            }
            if (std::size_t n = zones_not_checked(b))
                out << "not checked yet: " << n << " zones (not filled)\n";
        }
        if (fresh) return o.exit_code_violations ? kExitKicadViolations : kExitViolations;
        return incomplete ? kExitIncomplete : kExitClean;
    } catch (const ParseError& e) {
        err << "hyperdrc: " << o.input << ": " << e.what() << "\n";
    } catch (const JsonError& e) {
        err << "hyperdrc: " << e.what() << "\n";
    } catch (const std::exception& e) {
        err << "hyperdrc: " << e.what() << "\n";
    }
    return kExitError;
}

}  // namespace hd
