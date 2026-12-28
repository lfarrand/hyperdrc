// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/cli.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <sstream>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "check_runner.hpp"
#include "file_text.hpp"
#include "hd/board.hpp"
#include "hd/checks.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/input.hpp"
#include "hd/json.hpp"
#include "hd/kicad_report.hpp"
#include "hd/netlist.hpp"
#include "hd/project.hpp"
#include "hd/report.hpp"
#include "hd/rules.hpp"
#include "hd/sexpr.hpp"
#include "hd/timing.hpp"
#include "incremental.hpp"

namespace fs = std::filesystem;

namespace hd {

namespace {

const char* kUsage = R"(hyperdrc 0.1.0 - HyperDRC: high-performance design rule checking for KiCad

Usage:
  hyperdrc --input board.kicad_pcb [--report report.json] [options]
  hyperdrc --input - (--project FILE | --no-project) [--rules FILE] [options] < board
  hyperdrc --watch board.kicad_pcb [options]
  hyperdrc --serve [options]

--serve speaks the versioned JSON Lines protocol (version 1, see docs/PROTOCOL.md):
  first request:  {"op":"hello","version":1}
  check request:  {"op":"check","input":"board.kicad_pcb"}
  check_text:     send a bounded byte count and explicit project and rules, then wait
                  for ready before sending board bytes (see docs/PROTOCOL.md)
  close request:  {"op":"quit"}
  Each reply is one JSON line with "ok" (true or false).
--watch checks the board and repeats when the board, project or rules change,
writing one JSON line per result with exit_code and report or error.

Checks project tuning profiles for missing names, track width, pair gap and clearance.
Checks tracks, arcs, vias, pads, copper graphics and zone fills against each other,
the board outline and rule areas (keepouts). Checks copper slivers (layer union including
supported copper graphics), zone intersections (outlines on shared enabled layers) and
minimum copper connection width (saved fills, tracks, vias and pads of the same net and layer).
Checks footprint courtyards, tracks on machined layers and, when enabled, track ends away
from via centres. Finds dangling tracks and vias and missing connections in each net. Checks
for isolated copper and starved thermal reliefs in stored fills, minimum and maximum via
counts for each net selected by a via_count rule, and for differential pairs checks the gap
between coupled tracks or arcs and the maximum uncoupled length. Checks text height, stroke
thickness and mirroring. Outline font thickness needs verified saved glyphs in a board text box.
Checks the board outline for gaps, crossings and text, and checks footprint types and net-tie
pad groups (enable footprint_type_mismatch in the project to check footprint types).
The report marks the check incomplete for unread copper, missing glyphs when a positive
minimum applies, unfilled zones, unknown items, scaled footprints, copper text or unsupported
graphics on a sliver layer, unsupported custom pad curves or ambiguous rules at a connection
neck, and overlapping zone outlines with a detail of 50 nm or less or a self-crossing within
1 nm of a different answer. Creepage omits graphics and text on copper layers and marks the
check incomplete. Length and skew rules check each selected net or path in distance units.
HyperDRC lists time limits as rules it cannot apply. The report also marks a check incomplete
when changing the search order changes the answer to a fromTo() call that a rule evaluates,
when track order changes a finding through a shared zone intersection,
for unsupported pad shapes in a combined annular width check,
for an outline arc in the format before KiCad 6, for machining or courtyards that
it cannot evaluate, and for parts of a file older than KiCad 6 that it does not read
(some arcs, zone fills and layer names, and the rules in the board file). Edge.Cuts
polygons and Bezier curves use KiCad's chords. The project sets the tolerance for Bezier curves.
A rounded rectangle on Edge.Cuts makes the check incomplete if it has a fill or if its
footprint angle is not a multiple of 90 degrees.

Rules come from the project file next to the board (board.kicad_pro), like KiCad, and the
custom rules from board.kicad_dru. If no project file exists, KiCad's default board setup
rules apply (0.2 mm track width, 0.5 mm via diameter, 0.3 mm via drill, 0.1 mm annular
width, 0.3 mm microvia diameter, 0.1 mm microvia drill, 0.2 mm clearance, 0.25 mm hole to
hole and hole clearance, 0.5 mm edge clearance). Conditions can use item properties such as
A.Pin_Type, A.Layer_Top and A.Start_X. Use fromTo() to select a path between pads. A custom
rule HyperDRC can't apply yet is listed in the notes and the report, and the exit code says
so. An assertion that can fail on an unread item (text, dimensions, graphics) also makes the
report incomplete. Any option below overrides the project.
The default JSON report shows exclusions from the project (drc_exclusions). They count only
with --severity-exclusions or --severity-all. The marker must match to 1 nm. If HyperDRC cannot
confirm the marker, the finding keeps its severity. JSON marks it "exclusion_unconfirmed".
The command-line summary and both KiCad formats give a warning on stderr in this case.
Distances are in micrometres.
  --input FILE              the board; "-" reads it from standard input. Then no file is found
                            by name: --project or --no-project is necessary, and custom rules
                            are read only from --rules
  --project FILE            read the rules from FILE instead
  --no-project              ignore the project: hyperdrc defaults (size checks off) plus the options below
  --rules FILE              read the custom rules from FILE, not from board.kicad_dru
  --no-custom-rules         ignore board.kicad_dru
  --clearance-um N          Default net class clearance (default 200)
  --min-clearance-um N      board-wide minimum clearance floor (default 0)
  --netclass NAME=N         clearance of net class NAME (repeatable)
  --net-class NET=NAME      assign net NET to class NAME (repeatable)
  --netclass-pattern PAT=NAME  nets matching PAT (a whole-name wildcard with * and ?, or an
                            ECMAScript regular expression; case-sensitive) are in class NAME
                            (repeatable). Unsupported wxRE_ADVANCED syntax and patterns beyond
                            256 characters outside the supported subset leave the check incomplete.
  --min-connection-um N     minimum copper connection width (default 0 = off)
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

Choose the checks. TYPES is a list with commas, and each option can be repeated:
  --only TYPES              check only these types
  --skip TYPES              check all types (or those of --only) except these
The findings of a type are the same as in a full run. The reader skips the items that no
selected check uses. A type that is not selected is not checked: the report lists it, and the
exit code is 3 when there are no violations. The types are:
@TYPES@

The board is checked against its schematic only when you give the schematic's netlist, which
KiCad writes (kicad-cli sch export netlist -o board.net board.kicad_sch):
  --netlist FILE            check the footprints, their fields and their nets against FILE, as
                            kicad-cli pcb drc --schematic-parity does

Other options:
  --report FILE             write the report to FILE ("-" = stdout). In HyperDRC's own format,
                            "complete" is false if a requested check was incomplete.
                            Protects the board, its adjacent project and rules, and files
                            given with --project, --rules, --netlist or --baseline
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
                            crossed for free
  --creepage-kicad-groove   use KiCad's model with EnableCreepageSlot=1 in kicad_advanced.
                            KiCad squares the width in 32 bits. The effective limit can be
                            smaller than the project's minimum groove width.
  --creepage-groove-um N    physical model only. Set the minimum groove width X in micrometres
                            (default: project value or 0). The path crosses a narrower slot
                            and includes the full crossing. For a V below 80 degrees,
                            the insulating link across the tip counts.
  --pollution-degree 1|2|3  set X to 250, 1000 or 1500 micrometres (IEC 60664-1).
                            Use only one of these two physical model options.
  --creepage-table FILE     write one CSV row per searched rule and net pair ("-" = stdout)
                            Columns are rule, net_a, net_b, required_mm, distance_mm,
                            margin_mm, layer. Out-of-range paths give lower bounds.
                            A margin of -0.000000 still fails the rule.
                            Use a separate output from --report. Both protect input files.
                            Cannot be used with --serve or --watch
  --no-creepage             don't check creepage (its custom rules are then not applied)
  --threads N               threads for reading and checking (default: all cores, up to 8 to
                            read; output is the same for any N)
  --max-print N             violations listed on stdout (default 20, 0 = none)
  --max-per-type N          list only the first N findings of each type, in the report and on
                            stdout (default: no limit; 0 = none, only their number). The
                            report gives the number removed for each type ("removed"); its
                            "counts" and the exit code still cover all of them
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
0 no violations, 2 violations found, 3 no violations but incomplete checks, 5 violations found
with --exit-code-violations, 1 error, 64 bad command line.
)";

// The names of the checks, in lines of at most 90 characters.
std::string type_lines() {
    std::string out, line = " ";
    for (const Check& c : all_checks()) {
        const std::string word = " " + std::string(c.type);
        if (line.size() + word.size() > 90) {
            out += line + "\n";
            line = " ";
        }
        line += word;
    }
    return out + line + "\n";
}

std::string usage_text() {
    std::string s = kUsage;
    const std::string mark = "@TYPES@\n";
    return s.replace(s.find(mark), mark.size(), type_lines());
}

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
    std::string input, report, project, custom_rules, baseline, netlist, creepage_table;
    std::optional<Format> format;  // not given: Json
    bool kicad_format() const { return format == Format::KicadJson || format == Format::KicadReport; }
    bool serve = false, watch = false;
    bool no_project = false;
    bool no_custom_rules = false;
    // Rule overrides, applied after the project: option name -> nm.
    std::vector<std::pair<std::string, double>> overrides;
    std::vector<std::pair<std::string, double>> class_clearances;
    std::vector<std::pair<std::string, std::string>> net_classes, class_patterns;
    int threads = 0;
    bool all_track_errors = false;
    bool keep_nets = false;
    bool no_creepage = false, creepage_kicad = false, creepage_kicad_groove = false;
    std::optional<double> groove_nm;
    CheckSet checks = CheckSet::all();
    bool selected = false;  // --only or --skip was given
    long max_print = 20;
    std::optional<std::size_t> max_per_type;
    std::optional<unsigned> severities;  // sev:: bits; empty: no --severity option
    bool exit_code_violations = false;
    bool quiet = false, verbose = false;
    bool timing = false;
    bool from_stdin() const { return !serve && !watch && input == "-"; }
};

double* rule_field(Rules& r, const std::string& opt) {
    static const std::map<std::string, double Rules::*> fields = {
        {"--clearance-um", &Rules::clearance},          {"--min-clearance-um", &Rules::min_clearance},
        {"--min-connection-um", &Rules::min_connection},
        {"--min-track-width-um", &Rules::min_track_width}, {"--min-via-diameter-um", &Rules::min_via_diameter},
        {"--min-drill-um", &Rules::min_drill},          {"--min-annular-um", &Rules::min_annular},
        {"--hole-to-hole-um", &Rules::hole_to_hole},    {"--hole-clearance-um", &Rules::hole_clearance},
        {"--edge-clearance-um", &Rules::edge_clearance}, {"--epsilon-um", &Rules::epsilon},
    };
    auto it = fields.find(opt);
    return it == fields.end() ? nullptr : &(r.*(it->second));
}

void apply_overrides(const Options& o, Rules& r) {
    if (o.groove_nm) r.min_groove_width = *o.groove_nm;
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
    std::optional<CheckSet> only;
    CheckSet skip;
    // Adds the types of a list with commas to `set`; an empty message when all are known.
    auto add_types = [](const std::string& list, CheckSet& set) -> std::string {
        std::istringstream in(list + ",");
        for (std::string t; std::getline(in, t, ',');) {
            if (t.empty()) return "has an empty type in '" + list + "'";
            if (!set.add(t)) return "'" + t + "' is not a type that HyperDRC checks. The types are:\n" + type_lines();
        }
        return "";
    };
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto value = [&](std::string& v) -> bool {
            if (i + 1 >= args.size()) return false;
            v = args[++i];
            return true;
        };
        std::string v;
        if (a == "-h" || a == "--help") {
            out << usage_text();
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
        } else if (a == "--serve") {
            o.serve = true;
        } else if (a == "--watch") {
            if (!o.input.empty() || !value(o.input) || o.input.empty()) return usage_error("--watch needs one board");
            o.watch = true;
        } else if (a == "--input") {
            if (o.watch) return usage_error("--watch and --input are exclusive");
            if (!value(o.input)) return usage_error("--input needs a file");
        } else if (a == "--report") {
            if (!value(o.report)) return usage_error("--report needs a file");
        } else if (a == "--creepage-table") {
            if (!value(o.creepage_table) || o.creepage_table.empty()) return usage_error("--creepage-table needs a file");
        } else if (a == "--format") {
            if (!value(v) || !(o.format = format_named(v)))
                return usage_error("--format needs json, sarif, kicad-json or kicad-report");
        } else if (a == "--baseline") {
            if (!value(o.baseline) || o.baseline.empty()) return usage_error("--baseline needs a file");
        } else if (a == "--project") {
            if (!value(o.project) || o.project.empty()) return usage_error("--project needs a file");
        } else if (a == "--netlist") {
            if (!value(o.netlist) || o.netlist.empty()) return usage_error("--netlist needs a file");
        } else if (a == "--no-project") {
            o.no_project = true;
        } else if (a == "--rules") {
            // An empty name (an unset shell variable) must not mean "no custom rules".
            if (!value(o.custom_rules) || o.custom_rules.empty()) return usage_error("--rules needs a file");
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
        } else if (a == "--creepage-kicad-groove") {
            o.creepage_kicad = o.creepage_kicad_groove = true;
        } else if (a == "--creepage-groove-um" || a == "--pollution-degree") {
            if (o.groove_nm) return usage_error("set the groove width only once with --creepage-groove-um or --pollution-degree");
            if (a == "--pollution-degree") {
                if (!value(v) || (v != "1" && v != "2" && v != "3"))
                    return usage_error("--pollution-degree needs 1, 2 or 3");
                o.groove_nm = v == "1" ? 250000 : v == "2" ? 1000000 : 1500000;
            } else {
                double n = 0;
                if (!value(v) || !to_number(v, n) || n < 0 || n > kMaxUm)
                    return usage_error(a + " needs a number of micrometres from 0 to 1000000");
                o.groove_nm = std::round(n * 1000);
            }
        } else if (a == "--only" || a == "--skip") {
            if (!value(v)) return usage_error(a + " needs a list of types");
            if (a == "--only" && !only) only = CheckSet::none();
            if (const std::string bad = add_types(v, a == "--only" ? *only : skip); !bad.empty()) return usage_error(a + ": " + bad);
            o.selected = true;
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
        } else if (a == "--max-per-type") {
            double n = 0;
            if (!value(v) || !to_number(v, n) || n < 0 || n > 1e9 || n != std::floor(n))
                return usage_error("--max-per-type needs a whole number >= 0");
            o.max_per_type = static_cast<std::size_t>(n);
        } else {
            return usage_error("unknown option " + a);
        }
    }
    if ((o.serve || o.watch) && !o.creepage_table.empty())
        return usage_error("--creepage-table cannot be used with --serve or --watch");
    if (o.serve && !o.input.empty()) return usage_error("--serve reads the board name from each request");
    if ((o.serve || o.watch) && !o.report.empty()) return usage_error("--serve and --watch write to stdout");
    if (!o.serve && o.input.empty()) return usage_error("--input is required");
    if (o.no_project && !o.project.empty()) return usage_error("--project and --no-project are exclusive");
    if (only) o.checks = *only;
    for (const char* t : skip.types()) o.checks.remove(t);
    if (o.groove_nm && (o.no_creepage || o.creepage_kicad))
        return usage_error("--creepage-groove-um and --pollution-degree require the physical creepage model");
    if (o.no_creepage) o.checks.remove(vt::kCreepage);
    if (o.checks.empty()) return usage_error("the options leave no check to run");
    if (o.no_custom_rules && !o.custom_rules.empty()) return usage_error("--rules and --no-custom-rules are exclusive");
    if (o.from_stdin() && o.project.empty() && !o.no_project)
        return usage_error("--input - needs --project FILE or --no-project (no file is found by name)");
    if (o.kicad_format() && !o.baseline.empty())
        return usage_error("--baseline cannot be used with --format kicad-json or kicad-report. Use json or sarif.");
    if (o.format && o.report.empty()) return usage_error("--format needs --report");
    if (o.timing && o.format.value_or(Format::Json) != Format::Json)
        return usage_error("--timing is only for the json format");
    return std::nullopt;
}

std::string read_rule_text(const fs::path& path) {
    std::error_code ec;
    std::ifstream f(path, std::ios::binary);
    if (!f || !fs::is_regular_file(path, ec)) throw std::runtime_error("cannot read " + path.string());
    std::ostringstream text;
    text << f.rdbuf();
    return text.str();
}

std::optional<std::string> read_optional_file(const fs::path& path, bool required = false) {
    std::error_code ec;
    if (!required && !fs::exists(path, ec)) return std::nullopt;
    return std::string(FileText(path).view());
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

// The custom rules next to a board: same name, .kicad_dru extension.
fs::path rules_for(const fs::path& board) { return fs::path(board).replace_extension(".kicad_dru"); }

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
    for (const char* type : r.checks.types(false)) opt.not_checked.push_back(type);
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

std::FILE* open_exclusive(const fs::path& p) {
#if defined(_WIN32)
    return ::_wfopen(p.c_str(), L"wbx");
#else
    return std::fopen(p.c_str(), "wbx");
#endif
}

bool same_link_entry(const fs::path& a, const fs::path& b) {
#if !defined(_WIN32)
    struct stat sa {}, sb {};
    return ::lstat(a.c_str(), &sa) == 0 && ::lstat(b.c_str(), &sb) == 0 &&
           sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
#else
    std::error_code ec;
    return fs::exists(a, ec) && !ec && fs::exists(b, ec) && !ec && fs::equivalent(a, b, ec) && !ec;
#endif
}

bool is_missing_error(const std::error_code& ec) {
    return ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory;
}

// Collect the normalized entry, every intermediate symlink, and the final target (bounded hops).
// Throws on symlink loops or unexpected filesystem errors so checks fail closed.
std::vector<fs::path> collect_chain(const fs::path& p) {
    std::vector<fs::path> entries;
    constexpr int kMaxHops = 40;
    fs::path cur = p;
    for (int hop = 0; hop <= kMaxHops; ++hop) {
        auto strip_trailing = [](fs::path& path) {
            while (!path.empty() && path.filename().empty() && path != path.root_path()) path = path.parent_path();
        };
        // Do not call lexically_normal() before resolving directory symlinks: alias/../f must follow alias first.
        fs::path norm = fs::absolute(cur);
        strip_trailing(norm);
        const fs::path parent = norm.parent_path();
        if (!parent.empty() && parent != norm) {
            std::error_code ec;
            const fs::path cparent = fs::weakly_canonical(parent, ec);
            if (ec && ec != std::errc::not_a_directory) throw fs::filesystem_error("cannot check path", parent, ec);
            if (!ec) {
                norm = (cparent / norm.filename()).lexically_normal();
                strip_trailing(norm);
            }
        }
        entries.push_back(norm);
        std::error_code ec;
        const fs::file_status st = fs::symlink_status(norm, ec);
        if (ec) {
            if (is_missing_error(ec)) return entries;
            throw fs::filesystem_error("cannot check path", norm, ec);
        }
        if (!fs::is_symlink(st)) return entries;
        if (hop == kMaxHops) throw std::runtime_error("cannot resolve symbolic link " + p.string());
        const fs::path target = fs::read_symlink(norm);
        cur = target.is_absolute() ? target : (norm.parent_path() / target);
    }
    return entries;
}

// Probe whether two missing paths in equivalent directories alias on this filesystem
// (such as APFS Unicode case-folding or NFD/NFC normalization, or NTFS case-insensitivity).
bool probe_same_missing(const fs::path& create_path, const fs::path& other_path) {
    errno = 0;
    std::FILE* f = open_exclusive(create_path);
    if (!f) {
        const int err = errno;
        if (err == EACCES || err == EROFS || err == EPERM || err == ENOENT || err == ENOTDIR) return false;
        throw std::runtime_error("cannot check output path " + create_path.string());
    }
    std::fclose(f);
    struct Guard {
        fs::path path;
        ~Guard() {
            std::error_code ec;
            fs::remove(path, ec);
        }
    } guard{create_path};
    std::error_code ec;
    const fs::file_status ost = fs::symlink_status(other_path, ec);
    if (is_missing_error(ec) || ost.type() == fs::file_type::not_found) return false;
    if (ec) throw fs::filesystem_error("cannot check path", other_path, ec);
    return same_link_entry(create_path, other_path) || fs::equivalent(create_path, other_path);
}

bool same_entry(const fs::path& a, const fs::path& b) {
    if (a == b) return true;
    std::error_code eca, ecb;
    const fs::file_status sa = fs::symlink_status(a, eca);
    const fs::file_status sb = fs::symlink_status(b, ecb);
    const bool a_missing = is_missing_error(eca) || sa.type() == fs::file_type::not_found;
    const bool b_missing = is_missing_error(ecb) || sb.type() == fs::file_type::not_found;
    if (eca && !a_missing) throw fs::filesystem_error("cannot check path", a, eca);
    if (ecb && !b_missing) throw fs::filesystem_error("cannot check path", b, ecb);
    if (!a_missing && !b_missing) {
        if (same_link_entry(a, b)) return true;
        return fs::exists(a) && fs::exists(b) && fs::equivalent(a, b);
    }
    if (a_missing != b_missing) return false;
    const fs::path pa = a.parent_path(), pb = b.parent_path();
    if (pa.empty() || pb.empty() || !fs::exists(pa) || !fs::exists(pb) || !fs::equivalent(pa, pb)) return false;
    return probe_same_missing(a, b);
}

// Stop before writing if a path cannot be checked. The CLI catches filesystem errors.
bool same_file(const fs::path& a, const fs::path& b) {
    const auto ca = collect_chain(a), cb = collect_chain(b);
    for (const fs::path& pa : ca)
        for (const fs::path& pb : cb)
            if (same_entry(pa, pb)) return true;
    return false;
}

class FileBuf : public std::streambuf {
    std::FILE* f_;
public:
    explicit FileBuf(std::FILE* f) : f_(f) {}
protected:
    int_type overflow(int_type c) override {
        if (c == traits_type::eof()) return traits_type::not_eof(c);
        return std::fputc(c, f_) == EOF ? traits_type::eof() : c;
    }
    std::streamsize xsputn(const char* s, std::streamsize n) override {
        return n <= 0 ? 0 : static_cast<std::streamsize>(std::fwrite(s, 1, static_cast<std::size_t>(n), f_));
    }
};

// Creates a new exclusive temporary file next to `path`, writes through it, and renames it into
// place so a failed write never truncates `path` and no existing file (including inputs) is clobbered.
template <class WriteFn>
void write_report_atomic(const std::string& path, const std::vector<std::string>& inputs, WriteFn&& write_fn) {
    static std::atomic<std::uint64_t> seq{0};
#ifdef _WIN32
    const auto pid = static_cast<unsigned long>(::_getpid());
#else
    const auto pid = static_cast<unsigned long>(::getpid());
#endif
    std::string tmp;
    int fd = -1;
    for (int attempt = 0; attempt < 1024; ++attempt) {
        tmp = path + ".hyperdrc-tmp-" + std::to_string(pid) + "-" + std::to_string(++seq);
        bool clashes = false;
        for (const auto& f : inputs)
            if (same_file(tmp, f)) {
                clashes = true;
                break;
            }
        if (clashes) continue;
#ifdef _WIN32
        fd = ::_wopen(fs::path(tmp).c_str(), _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
        fd = ::open(tmp.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
#endif
        if (fd >= 0) break;
        if (errno != EEXIST) throw std::runtime_error("cannot write " + path);
    }
    if (fd < 0) throw std::runtime_error("cannot write " + path);

    std::error_code ec;
#ifdef _WIN32
    std::FILE* fp = ::_fdopen(fd, "wb");
#else
    std::FILE* fp = ::fdopen(fd, "wb");
#endif
    if (!fp) {
#ifdef _WIN32
        ::_close(fd);
#else
        ::close(fd);
#endif
        fs::remove(tmp, ec);
        throw std::runtime_error("cannot write " + path);
    }

    bool ok = false;
    try {
        FileBuf buf(fp);
        std::ostream os(&buf);
        write_fn(os);
        os.flush();
        ok = static_cast<bool>(os) && !std::ferror(fp);
    } catch (...) {
        std::fclose(fp);
        fs::remove(tmp, ec);
        throw;
    }
    if (std::fclose(fp) != 0 || !ok) {
        fs::remove(tmp, ec);
        throw std::runtime_error("cannot write " + path);
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        throw std::runtime_error("cannot write " + path);
    }
}

struct Session {
    BoardSession reader;
    std::string path;
    bool from_text = false;
    std::optional<std::string> project, custom;
    std::vector<std::string> notes;
};

constexpr int kUnchanged = -1;

int check(const Options& o, std::ostream& out, std::ostream& err, const std::vector<std::string>& inputs,
          Session* session = nullptr, std::FILE* input = nullptr, std::optional<std::string_view> text = std::nullopt) {
    std::string reading = (o.from_stdin() || text) ? std::string("standard input") : o.input;
    try {
        const auto t_start = std::chrono::steady_clock::now();
        ReportTiming timing;
        Board once;
        Edits edits;
        const fs::path proj = o.project.empty() ? project_for(o.input) : fs::path(o.project);
        const fs::path dru = o.custom_rules.empty() ? rules_for(o.input) : fs::path(o.custom_rules);
        std::optional<std::string> project;
        std::optional<std::string> custom;
        const auto threads = static_cast<unsigned>(o.threads);

        if (session) {
            StageTimer read_files(&timing.stages, Stage::ReadRules);
            project = o.no_project ? std::nullopt : read_optional_file(proj, !o.project.empty());
            custom = o.no_custom_rules || ((o.from_stdin() || text) && o.custom_rules.empty())
                         ? std::nullopt
                         : read_optional_file(dru, !o.custom_rules.empty());
            Reads what = o.checks.reads();
            if (custom && what != reads::kAll) what |= rule_reads(parse_rule_file(*custom, {}));
            if (!o.netlist.empty() && what != reads::kAll) what |= reads::kNetItems;
            read_files.stop();

            StageTimer map(&timing.stages, Stage::MapFile);
            std::optional<FileText> file;
            if (!text) file.emplace(o.input);
            const auto bytes = text ? *text : file->view();
            map.stop();
            if (session->path != o.input || session->from_text != text.has_value()) *session = {};
            session->from_text = text.has_value();
            const bool same = session->project == project && session->custom == custom;
            if (o.watch && same && o.baseline.empty() && o.netlist.empty() && session->reader.cache &&
                !session->reader.text.empty() && session->reader.text == bytes)
                return kUnchanged;
            session->reader.board.notes = session->notes;
            edits = session->reader.read(bytes, &timing.stages, threads, what);
            edits.local = same && edits.local;
            session->notes = session->reader.board.notes;
            session->path = o.input;
            session->project = project;
            session->custom = custom;
        } else {
            std::error_code dru_ec;
            const bool custom_rules = !o.no_custom_rules && (!o.custom_rules.empty() || (!o.from_stdin() && fs::exists(dru, dru_ec)));
            Reads what = o.checks.reads();
            if (custom_rules) {
                StageTimer t(&timing.stages, Stage::ReadRules);
                custom = read_rule_text(dru);
                if (what != reads::kAll) what |= rule_reads(parse_rule_file(*custom, {}));
            }
            if (!o.netlist.empty() && what != reads::kAll) what |= reads::kNetItems;
            once = o.from_stdin() ? load_board(input, &timing.stages, threads, what)
                                  : load_board(o.input, &timing.stages, threads, what);
            if (!o.no_project) {
                StageTimer t(&timing.stages, Stage::ReadRules);
                project = read_optional_file(proj, !o.project.empty());
            }
        }

        Board& b = session ? session->reader.board : once;
        const bool was_local = edits.local;
        const std::size_t parsed_elements = edits.parsed;

        std::optional<Baseline> baseline;
        if (!o.baseline.empty()) {
            StageTimer t(&timing.stages, Stage::ReadRules);
            baseline = load_baseline(o.baseline);
        }
        std::optional<Netlist> netlist;
        std::string netlist_note;
        if (!o.netlist.empty()) {
            StageTimer read(&timing.stages, Stage::ReadNetlist);
            reading = o.netlist;
            netlist = load_netlist(o.netlist);
            netlist_note = "schematic parity checked against " + fs::path(o.netlist).filename().string() + ": " +
                           std::to_string(netlist->components.size()) + " symbols";
        }
        CheckInput in;
        in.project_text = &project;
        in.custom_text = &custom;
        in.project_name = proj.string();
        in.custom_rules_name = dru.filename().string();
        in.no_project = o.no_project;
        in.all_track_errors = o.all_track_errors;
        in.keep_nets = o.keep_nets;
        in.no_creepage = o.no_creepage;
        in.creepage_kicad = o.creepage_kicad;
        in.creepage_kicad_groove = o.creepage_kicad_groove;
        in.creepage_table = !o.creepage_table.empty();
        in.threads = o.threads;
        in.checks = o.checks;
        in.selected = o.selected;
        in.max_per_type = o.max_per_type;
        in.severities = o.severities;
        in.baseline = baseline ? &*baseline : nullptr;
        in.netlist = netlist ? &*netlist : nullptr;
        in.netlist_note = std::move(netlist_note);
        in.exit_code_violations = o.exit_code_violations;
        in.apply_overrides = [&](Rules& r) { apply_overrides(o, r); };

        CheckOutput checked = run_checked_board(b, in, session ? &session->reader : nullptr, session ? &edits : nullptr, &timing.stages);
        const Rules& rules = checked.rules;
        const DrcResult& r = checked.drc;
        const bool incomplete = checked.incomplete;
        if (session && o.verbose)
            err << (was_local ? "local" : "full") << " check, " << parsed_elements << " elements parsed\n";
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
        const bool summary = !o.quiet && o.report != "-" && o.creepage_table != "-";
        if ((summary || o.kicad_format()) && r.exclusions_unconfirmed)
            err << "hyperdrc: warning: " << r.exclusions_unconfirmed
                << " unconfirmed DRC exclusion(s). These findings retain their error or warning severity.\n";
        if (!o.report.empty()) {
            // HyperDRC's own report says what was not checked; KiCad's formats can't.
            if (incomplete && o.kicad_format())
                err << "hyperdrc: the check is not complete, and a report in KiCad's format can't say so (-v gives the reasons)\n";
            if (o.report == "-") {
                write_report(out);
            } else {
                write_report_atomic(o.report, inputs, [&](std::ostream& f) { write_report(f); });
            }
        }
        if (!o.creepage_table.empty()) {
            auto write_table = [&](std::ostream& os) { write_creepage_table(os, b, r); };
            if (o.creepage_table == "-") {
                write_table(out);
                if (!out.flush()) throw std::runtime_error("cannot write --creepage-table to stdout");
            } else {
                // Creating the report can introduce an alias, such as a Windows short name.
                if (!o.report.empty() && o.report != "-" && same_file(o.creepage_table, o.report))
                    throw std::runtime_error("--creepage-table must not name the same file as --report");
                write_report_atomic(o.creepage_table, inputs, write_table);
            }
        }
        if (o.verbose) err << verbose_timing(timing);
        if (summary) {
            out << checked.fresh << (baseline ? " new" : "") << " violation" << (checked.fresh == 1 ? "" : "s");
            auto counts = r.removed_new;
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
            if (baseline) out << ", " << checked.known << " known in the baseline";
            if (const std::size_t n = o.severities ? 0 : r.excluded) out << ", " << n << " excluded";
            out << "\n";
            long shown = 0;
            for (const auto& v : r.violations) {
                if (shown >= o.max_print) break;
                if (v.known || !counted(r, v)) continue;
                out << "  " << describe(b, v) << "\n";
                ++shown;
            }
            if (static_cast<long>(checked.fresh) > shown && shown > 0)
                out << "  ... and " << (static_cast<long>(checked.fresh) - shown) << " more\n";
            if (checked.hidden) {
                out << "not reported (severity):";
                bool first = true;
                for (const auto& [severity, n] : r.by_severity) {
                    if (severity_bit(severity) & *o.severities) continue;
                    out << (first ? " " : ", ") << severity << ": " << n;
                    first = false;
                }
                out << "\n";
            }
            if (!r.removed.empty()) {
                out << "removed by --max-per-type " << *o.max_per_type << ":";
                bool first = true;
                for (const auto& [t, n] : r.removed) {
                    out << (first ? " " : ", ") << t << ": " << n;
                    first = false;
                }
                out << "\n";
            }
            if (std::size_t n = zones_not_checked(b))
                out << "not checked yet: " << n << " zones (not filled)\n";
            if (b.scaled_footprints > 0)
                out << "not checked yet: " << b.scaled_footprints << " scaled footprint(s) (pads and graphics not read)\n";
            if (b.items_not_checked)
                out << "not checked yet: " << b.items_not_checked << " items (the report's notes name their kinds; -v shows them)\n";
            if (o.selected && !r.checks.types(false).empty()) {
                out << "not checked (not selected):";
                for (const char* t : r.checks.types(false)) out << " " << t;
                out << "\n";
            }
        }
        return checked.exit_code;
    } catch (const ParseError& e) {
        err << "hyperdrc: " << reading << ": " << e.what() << "\n";
    } catch (const JsonError& e) {
        err << "hyperdrc: " << e.what() << "\n";
    } catch (const std::exception& e) {
        err << "hyperdrc: " << e.what() << "\n";
    }
    return kExitError;
}

constexpr int kServeProtocolVersion = 1;
constexpr std::size_t kMaxServeLineBytes = 65536;
constexpr std::size_t kMaxBoardBytes = 256 * 1024 * 1024;

bool valid_path(const Json* value) {
    return value && value->is_string() && !value->string.empty() && value->string.find('\0') == std::string::npos;
}

// No sidecar discovery for a byte stream. A null explicitly disables that input.
bool text_header(const Json& request, Options& o, std::size_t& size) {
    const auto* count = request.get("bytes");
    const auto* project = request.get("project");
    const auto* rules = request.get("rules");
    if (request.object.size() != 4 || !count || !count->is_number() || !std::isfinite(count->number) ||
        count->number < 1 || count->number > kMaxBoardBytes || std::floor(count->number) != count->number ||
        !project || !(project->is_null() || valid_path(project)) || !rules || !(rules->is_null() || valid_path(rules)))
        return false;
    // Do not silently override a project or rule selection made on the command line.
    if (!o.project.empty() || o.no_project || !o.custom_rules.empty() || o.no_custom_rules) return false;
    size = static_cast<std::size_t>(count->number);
    o.input = "-";
    o.project = project->string;
    o.no_project = project->is_null();
    o.custom_rules = rules->string;
    o.no_custom_rules = rules->is_null();
    return true;
}

// Read one line up to '\n' or EOF, keeping at most `limit` bytes.
// If the line exceeds `limit` bytes, drain to '\n' or EOF and set `oversized` to true.
bool read_line_limited(std::FILE* in, std::string& line, std::size_t limit, bool& oversized) {
    line.clear();
    oversized = false;
    bool got_any = false;
    for (;;) {
        const int ch = std::fgetc(in);
        if (ch == EOF) return got_any;
        got_any = true;
        if (ch == '\n') return true;
        if (line.size() < limit) line.push_back(static_cast<char>(ch));
        else oversized = true;
    }
}

std::string trim_trailing_newlines(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

void write_serve_error(std::ostream& out, std::string_view code, const std::string& message,
                       std::string_view op = {}, bool include_versions = false) {
    const std::string clean = trim_trailing_newlines(message);
    out << "{\"ok\":false";
    if (!op.empty()) out << ",\"op\":" << json_string(std::string(op));
    out << ",\"exit_code\":1,\"code\":" << json_string(std::string(code))
        << ",\"error\":" << json_string(clean.empty() ? std::string(code) : clean);
    if (include_versions) out << ",\"supported_versions\":[" << kServeProtocolVersion << "]";
    out << "}\n";
}

int serve_loop(Options o, std::FILE* in, std::ostream& out, std::ostream& err) {
    o.report = "-";
    Session session;
    const std::vector<std::string> no_inputs;
    bool negotiated = false;
    std::string line;
    bool oversized = false;
    while (read_line_limited(in, line, kMaxServeLineBytes, oversized)) {
        auto fail = [&](std::string_view code, const std::string& message, std::string_view op = {},
                        bool include_versions = false) -> std::optional<int> {
            session = {};
            write_serve_error(out, code, message, op, include_versions);
            if (!out.flush() || !negotiated) return kExitError;
            return std::nullopt;
        };
        if (oversized) {
            if (auto rc = fail("invalid_request",
                               "request line exceeds " + std::to_string(kMaxServeLineBytes) + " bytes"))
                return *rc;
            continue;
        }
        Json request;
        try {
            request = parse_json(line);
        } catch (const JsonError& e) {
            if (auto rc = fail("invalid_request", e.what())) return *rc;
            continue;
        }
        if (!request.is_object()) {
            if (auto rc = fail("invalid_request", "request must be a JSON object")) return *rc;
            continue;
        }
        const Json* op_val = request.get("op");
        if (!op_val || !op_val->is_string() || op_val->string.empty()) {
            if (auto rc = fail("invalid_request", "request requires a nonempty string 'op'")) return *rc;
            continue;
        }
        const std::string& op = op_val->string;
        if (!negotiated) {
            if (op != "hello") {
                return *fail("handshake_required",
                             "first request must be hello with version " + std::to_string(kServeProtocolVersion));
            }
            const Json* ver = request.get("version");
            if (!ver || request.object.size() != 2 || !ver->is_number() || !std::isfinite(ver->number) ||
                std::floor(ver->number) != ver->number || std::abs(ver->number) > 1e15) {
                return *fail("invalid_request", "hello requires integer 'version' and no other fields", "hello");
            }
            if (ver->number != static_cast<double>(kServeProtocolVersion)) {
                std::ostringstream msg;
                msg << "unsupported protocol version " << static_cast<long long>(ver->number)
                    << "; supported versions: " << kServeProtocolVersion;
                return *fail("unsupported_version", msg.str(), "hello", true);
            }
            negotiated = true;
            out << "{\"ok\":true,\"op\":\"hello\",\"version\":" << kServeProtocolVersion
                << ",\"hyperdrc_version\":" << json_string(kVersion) << "}\n";
            if (!out.flush()) return kExitError;
            continue;
        }
        if (op == "hello") {
            if (auto rc = fail("invalid_request", "handshake already completed", "hello")) return *rc;
            continue;
        }
        if (op == "quit") {
            if (request.object.size() != 1) {
                if (auto rc = fail("invalid_request", "quit accepts no extra fields", "quit")) return *rc;
                continue;
            }
            out << "{\"ok\":true,\"op\":\"quit\"}\n";
            return out.flush() ? kExitClean : kExitError;
        }
        Options current = o;
        std::optional<std::string> text;
        if (op == "check_text") {
            std::size_t size = 0;
            if (!text_header(request, current, size)) {
                if (auto rc = fail("invalid_request", "check_text needs bytes (1..268435456), project and rules "
                                   "and no project or rule options on the command line", op)) return *rc;
                continue;
            }
            text.emplace(size, '\0');
            out << "{\"ok\":true,\"op\":\"check_text\",\"ready\":true,\"bytes\":" << size << "}\n";
            if (!out.flush()) return kExitError;
            // Once accepted, a short body or missing delimiter loses framing.
            // Never interpret a suffix of the board as another request.
            if (std::fread(text->data(), 1, size, in) != size || std::fgetc(in) != '\n') {
                fail("invalid_request", "short check_text body or missing LF delimiter", op);
                return kExitError;
            }
        } else if (op == "check") {
            const Json* input = request.get("input");
            if (request.object.size() != 2 || !valid_path(input)) {
                if (auto rc = fail("invalid_request", "check requires nonempty string 'input' and no other fields", op))
                    return *rc;
                continue;
            }
            current.input = input->string;
        } else {
            if (auto rc = fail("unknown_op", "unknown op " + json_string(op))) return *rc;
            continue;
        }
        std::ostringstream body, diagnostics;
        const int code = check(current, body, diagnostics, no_inputs, &session, nullptr, text);
        if (code == kExitError) {
            if (auto rc = fail("check_failed", diagnostics.str(), op)) return *rc;
        } else {
            err << diagnostics.str();
            auto json = body.str();
            std::erase(json, '\n');  // Newlines in strings are already escaped.
            out << "{\"ok\":true,\"op\":" << json_string(op) << ",\"exit_code\":" << code << ",\"report\":" << json << "}\n";
            if (!out.flush()) return kExitError;
        }
    }
    return std::ferror(in) ? kExitError : kExitClean;
}

int watch_loop(Options o, std::ostream& out, std::ostream& err) {
    o.report = "-";
    Session session;
    const std::vector<std::string> no_inputs;
    std::string last_error;
    for (;;) {
        std::ostringstream body, diagnostics;
        const int code = check(o, body, diagnostics, no_inputs, &session);
        if (code == kExitError) {
            session = {};
            const auto message = diagnostics.str();
            if (message != last_error) out << "{\"exit_code\":1,\"error\":" << json_string(message) << "}\n";
            last_error = message;
        } else if (code != kUnchanged) {
            last_error.clear();
            err << diagnostics.str();
            auto json = body.str();
            std::erase(json, '\n');  // Newlines in strings are already escaped.
            out << "{\"exit_code\":" << code << ",\"report\":" << json << "}\n";
        }
        if (!out.flush()) return kExitError;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

}  // namespace

int run_cli(const std::vector<std::string>& args, std::ostream& out, std::ostream& err) {
    return run_cli(args, stdin, out, err);
}

int run_cli(const std::vector<std::string>& args, std::FILE* in, std::ostream& out, std::ostream& err) {
    Options o;
    if (auto rc = parse(args, o, out, err)) return *rc;
    if (o.serve) {
        // Select binary mode before reading even the first JSON header. The CRT
        // can buffer bytes beyond a line, translate CRLF and stop at control-Z.
        if (!binary_input(in)) {
            err << "hyperdrc: cannot read standard input\n";
            return kExitError;
        }
        return serve_loop(o, in, out, err);
    }
    if (o.watch) return watch_loop(o, out, err);
    if (o.report == "-" && o.creepage_table == "-") {
        err << "hyperdrc: --report and --creepage-table cannot both write to stdout\n";
        return kExitUsage;
    }
    // Protect all inputs and both output paths, including aliases of missing files.
    std::vector<std::string> paths;
    const auto file = [](const std::string& path) { return !path.empty() && path != "-"; };
    if (file(o.report) || file(o.creepage_table)) {
        if (!o.from_stdin()) {
            paths.push_back(o.input);
            paths.push_back(project_for(o.input).string());
            paths.push_back(rules_for(o.input).string());
        }
        if (!o.project.empty()) paths.push_back(o.project);
        if (!o.custom_rules.empty()) paths.push_back(o.custom_rules);
        if (!o.netlist.empty()) paths.push_back(o.netlist);
        if (!o.baseline.empty()) paths.push_back(o.baseline);
        auto safe = [&](const char* flag, const std::string& dest) {
            if (!file(dest)) return true;
            for (const auto& path : paths) {
                if (!same_file(dest, path)) continue;
                err << "hyperdrc: " << flag << " must not name ";
                if (path == o.netlist) err << "the netlist\n";
                else if (path == o.baseline) err << "the baseline: its new findings would be known in the next run\n";
                else err << "the input file, its project or its custom rules\n";
                return false;
            }
            return true;
        };
        try {
            if (!safe("--report", o.report) || !safe("--creepage-table", o.creepage_table)) return kExitUsage;
            if (file(o.report) && file(o.creepage_table) && same_file(o.creepage_table, o.report)) {
                err << "hyperdrc: --creepage-table must not name the same file as --report\n";
                return kExitUsage;
            }
        } catch (const std::exception& e) {
            err << "hyperdrc: " << e.what() << '\n';
            return kExitError;
        }
        // A unique temporary file must also avoid the other output and its symlink targets.
        if (file(o.report)) paths.push_back(o.report);
        if (file(o.creepage_table)) paths.push_back(o.creepage_table);
    }
    return check(o, out, err, paths, nullptr, in);
}

}  // namespace hd
