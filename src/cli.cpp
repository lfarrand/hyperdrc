// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/cli.hpp"
#include "text_vars.hpp"
#include "text.hpp"
#include "text_strokes.hpp"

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
#include "netclass_bus.hpp"

namespace fs = std::filesystem;

namespace hd {

namespace {

const char* kUsage = R"(hyperdrc 0.1.0 - HyperDRC: high-performance design rule checking for KiCad

Usage:
  hyperdrc --input board.kicad_pcb [--report report.json] [options]
  hyperdrc --input - (--project FILE | --no-project) [--rules FILE] [options] < board

Checks project tuning profiles for missing names, track width, pair gap and clearance.
Checks silkscreen overlap, edge clearance, mask openings and solder mask bridges.
Silkscreen checks include axis-aligned stroke-font knockout labels.
Uses custom silk and mask rules. Knockouts, missing glyphs and unsupported layouts
or mask shapes can make the check incomplete.
Checks tracks, arcs, vias, pads, copper graphics, stroke text and zone fills against each other,
the board outline and rule areas (keepouts). Checks copper slivers (layer union including
supported copper graphics), zone intersections (outlines on shared enabled layers) and
minimum copper connection width (saved fills, tracks, vias and pads of the same net and layer).
Checks footprint courtyards, tracks on machined layers and, when enabled, track ends away
from via centres. Finds dangling tracks and vias and missing connections in each net. Checks
for isolated copper and starved thermal reliefs in stored fills, minimum and maximum via
counts for each net selected by a via_count rule, and for differential pairs checks the gap
between coupled tracks or arcs and the maximum uncoupled length. Checks text height, stroke
thickness and mirroring. Outline font thickness uses verified saved glyphs in a board text box
or exact font files when built with -DHD_OUTLINE_FONTS=ON.
Checks unresolved text variables, DRC_WARNING and DRC_ERROR markers. Custom rules can
set physical clearances or disallow text and graphics on selected layers.
Checks the board outline for gaps, crossings and text, and checks footprint types and net-tie
pad groups (enable footprint_type_mismatch in the project to check footprint types).
The report marks the check incomplete for unread copper, missing glyphs when a positive
minimum applies, unfilled zones, unknown items, scaled footprints, unchecked KiCad 11 features,
unsupported text or graphics on a sliver layer, unsupported custom pad curves or ambiguous
rules at a connection neck, and zone pairs where a detail of 50 nm or less or a 1 nm shift
at a self-crossing can change the result. Both creepage models use board graphics.
The physical model also uses footprint drawings. Length and skew rules check each
selected net or path in distance units.
HyperDRC lists time limits as rules it cannot apply. The report also marks a check incomplete
when changing the search order changes the answer to a fromTo() call that a rule evaluates,
when track order changes a finding through a shared zone intersection,
for unsupported pad shapes in a combined annular width check,
for machining or courtyards that it cannot evaluate, and for parts of a file older than
KiCad 6 that it does not read (some arcs, zone fills and layer names, and the rules in
the board file). Edge.Cuts arcs (including the pre-KiCad-6 format), polygons and
Bezier curves use KiCad's geometry and chords. The project sets the tolerance for Bezier curves.
A rounded rectangle on Edge.Cuts makes the check incomplete if it has a fill or if its
footprint angle is not a multiple of 90 degrees. With no outline, the check is incomplete
if text bounds needed for the marker cannot be determined.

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
  --edge-clearance-um N     copper to Edge.Cuts and Margin (default 500)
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
                            Protects the board, its adjacent project and rules, input fonts
                            and files given with --project, --rules, --netlist or --baseline
  --format FORMAT           json (default), sarif (SARIF 2.1.0), kicad-json or kicad-report
                            Requires --report. KiCad formats omit exclusions by default
  --baseline FILE           compare with a previous HyperDRC JSON report. Only new findings
                            count for the exit code. Use with JSON or SARIF output only.
                            A known warning can become an error. To see changes and
                            findings that disappeared, use tools/edit_diff.py --help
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
                            A margin of -0.000000 still fails the rule. CSV rows end in LF.
                            Use a separate output from --report. Both protect input files.
  --no-creepage             don't check creepage (its custom rules are then not applied)
  --font FACE=FILE          map outline font FACE to exact font FILE (repeatable;
                            requires a build with -DHD_OUTLINE_FONTS=ON)
  --font-file FILE          add exact outline font FILE without system fonts (repeatable;
                            requires a build with -DHD_OUTLINE_FONTS=ON)
  --font-dir DIR            add outline font files from DIR without system fonts (repeatable;
                            requires a build with -DHD_OUTLINE_FONTS=ON)
  --fontconfig              resolve outline fonts with system Fontconfig as KiCad 10.0.9 does
                            (requires a build with -DHD_OUTLINE_FONTS=ON)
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
An ambiguous fromTo() call gives 3 even when the report contains violations.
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
    FontOptions fonts;
    long max_print = 20;
    std::optional<std::size_t> max_per_type;
    std::optional<unsigned> severities;  // sev:: bits; empty: no --severity option
    bool exit_code_violations = false;
    bool quiet = false, verbose = false;
    bool timing = false;
    bool from_stdin() const { return input == "-"; }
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
        } else if (a == "--input") {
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
        } else if (a == "--font") {
            if (!value(v)) return usage_error("--font needs FACE=FILE");
            const auto eq = v.find('=');
            if (eq == std::string::npos || eq == 0 || eq + 1 == v.size())
                return usage_error("--font needs FACE=FILE");
            if (!has_outline_font_support())
                return usage_error("--font requires a build with -DHD_OUTLINE_FONTS=ON");
            o.fonts.face_files.emplace_back(v.substr(0, eq), v.substr(eq + 1));
        } else if (a == "--font-file") {
            if (!value(v) || v.empty()) return usage_error("--font-file needs a file");
            if (!has_outline_font_support())
                return usage_error("--font-file requires a build with -DHD_OUTLINE_FONTS=ON");
            o.fonts.font_files.push_back(std::move(v));
        } else if (a == "--font-dir") {
            if (!value(v) || v.empty()) return usage_error("--font-dir needs a directory");
            if (!has_outline_font_support())
                return usage_error("--font-dir requires a build with -DHD_OUTLINE_FONTS=ON");
            o.fonts.font_dirs.push_back(std::move(v));
        } else if (a == "--fontconfig") {
            if (!has_outline_font_support())
                return usage_error("--fontconfig requires a build with -DHD_OUTLINE_FONTS=ON");
            o.fonts.use_fontconfig = true;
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
    if (o.input.empty()) return usage_error("--input is required");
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

// Variables can supply part or all of a constraint name.
Reads custom_reads(const std::string& text, Reads what) {
    if (text.find("${") != text.npos || text.find("@{") != text.npos || text.find("{dollar}") != text.npos)
        return reads::kAll | reads::kPhysical | reads::kDrawings;
    Reads extra = what == reads::kAll ? 0 : rule_reads(parse_rule_file(text, {}));
    if (text.find("physical_") != text.npos || text.find("mechanical_") != text.npos)
        extra |= reads::kAll | reads::kPhysical;
    // Quoted item names can contain escapes.
    if (text.find("disallow") != text.npos &&
        (text.find("graphic") != text.npos || text.find("text") != text.npos || text.find('\\') != text.npos))
        extra |= reads::kDrawings | reads::kOutline | reads::kText | reads::kCopperGraphics;
    return extra;
}

// Read the custom rules, note what can't be applied; true if some can't (or the file is
// rejected), so the board can't be called clean.
bool load_custom_rules(const fs::path& path, const std::string& text, const Board& b, Rules& rules,
                       std::vector<std::string>& notes, bool creepage) {
    auto file = std::make_shared<RuleFile>(parse_board_rules(text, b, rules.class_assignments.get()));
    if (!creepage)
        for (auto& r : file->rules)
            for (const auto& k : r.constraints)
                if (k.type == Constraint::Creepage) {
                    r.not_applied.push_back("creepage is not checked (--no-creepage)");
                    break;
                }
    if (b.unread_connections)
        for (auto& r : file->rules)
            if ((r.condition && !r.condition->path_calls.empty()) ||
                std::any_of(r.constraints.begin(), r.constraints.end(), [](const RuleConstraint& k) {
                    return k.test && !k.test->path_calls.empty();
                }))
                r.not_applied.push_back("fromTo() needs board graphics on copper layers that were not read");
    const std::string name = path.filename().string();
    bool incomplete = false;
    if (!file->errors.empty()) {
        notes.push_back("custom rules in " + name + " not applied: KiCad rejects the file (" + file->errors.front() +
                        (file->errors.size() > 1 ? ", and " + std::to_string(file->errors.size() - 1) + " more" : std::string()) + ")");
        incomplete = true;  // what KiCad would make of it is unknown: fail closed
    } else {
        std::uint16_t bad_silk_targets = b.unsupported_silk_targets;
        for (const Text& t : b.texts) {
            if ((t.hidden && t.kind != Text::Box) || t.layer < kTechLayer) continue;
            const auto idx = static_cast<std::size_t>(t.layer - kTechLayer);
            if (idx >= b.tech_layers.size()) continue;
            const std::uint16_t bit = surface_layer_bit(b.tech_layers[idx].first);
            if (!(bit & (surface_bit::kExtraTargets | surface_bit::kMargin | surface_bit::kEdgeCuts))) continue;
            if (t.unsupported_silk_target || t.kind == Text::Dimension || t.kind == Text::Leader || t.kind == Text::Cell)
                bad_silk_targets |= bit;
        }
        std::size_t applied = 0, not_applied = 0, other = 0;
        for (const auto& r : file->rules) {
            if (r.applied()) {
                ++applied;
                // Fail closed if a silk_clearance rule targets a non-copper layer
                // that holds unsupported text, graphics or zones.
                if (bad_silk_targets) {
                    for (const auto& k : r.constraints) {
                        if (k.type != Constraint::SilkClearance) continue;
                        for (const auto& [layer, alias] : b.tech_layers) {
                            if (!(surface_layer_bit(layer) & bad_silk_targets)) continue;
                            if (!r.layers.any && !kicad_matches(r.layers.source, layer) &&
                                (alias.empty() || !kicad_matches(r.layers.source, alias))) continue;
                            notes.push_back("custom rule '" + r.name + "': silk overlap with unsupported items on " + layer +
                                            " not fully checked");
                            incomplete = true;
                            break;
                        }
                    }
                }
            }
            else if (r.incomplete()) ++not_applied;
            else ++other;
        }
        notes.push_back("custom rules in " + name + ": " + std::to_string(applied) + " applied, " + std::to_string(not_applied) +
                        " not applied, " + std::to_string(other) + " only with constraints HyperDRC doesn't check");
        for (const auto& r : file->rules) {
            if (!r.incomplete()) continue;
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

}  // namespace

int run_cli(const std::vector<std::string>& args, std::ostream& out, std::ostream& err) {
    return run_cli(args, stdin, out, err);
}

int run_cli(const std::vector<std::string>& args, std::FILE* in, std::ostream& out, std::ostream& err) {
    Options o;
    if (auto rc = parse(args, o, out, err)) return *rc;
    if (o.report == "-" && o.creepage_table == "-") {
        err << "hyperdrc: --report and --creepage-table cannot both write to stdout\n";
        return kExitUsage;
    }
    // Protect the inputs and both outputs, including aliases of missing files.
    std::vector<std::string> inputs;
    const auto file = [](const std::string& path) { return !path.empty() && path != "-"; };
    if (file(o.report) || file(o.creepage_table)) {
        if (!o.from_stdin()) {
            inputs.push_back(o.input);
            inputs.push_back(project_for(o.input).string());
            inputs.push_back(rules_for(o.input).string());
        }
        if (!o.project.empty()) inputs.push_back(o.project);
        if (!o.custom_rules.empty()) inputs.push_back(o.custom_rules);
        if (!o.netlist.empty()) inputs.push_back(o.netlist);
        if (!o.baseline.empty()) inputs.push_back(o.baseline);
        auto safe = [&](const char* flag, const std::string& dest) {
            if (!file(dest)) return true;
            for (const auto& path : inputs) {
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
#ifdef HD_HAS_OUTLINE_FONTS
        if (o.fonts.enabled()) {
            const auto first_font = inputs.size();
            for (const auto& mapping : o.fonts.face_files) inputs.push_back(mapping.second);
            inputs.insert(inputs.end(), o.fonts.font_files.begin(), o.fonts.font_files.end());
            try {
                // Only an existing file can be a font discovered by Fontconfig.
                std::error_code ec;
                const bool discover = !o.fonts.font_dirs.empty() || o.fonts.use_fontconfig;
                for (const auto& output : {o.report, o.creepage_table}) {
                    if (!file(output)) continue;
                    if (std::any_of(inputs.begin() + first_font, inputs.end(),
                                [&](const auto& path) { return same_file(output, path); }) ||
                    (discover && fs::is_regular_file(output, ec) && OutlineFontRenderer(o.fonts).pool_contains_file(output))) {
                    err << "hyperdrc: " << (output == o.report ? "--report" : "--creepage-table") << " must not name an input font\n";
                    return kExitUsage;
                    }
                }
            } catch (const std::runtime_error& e) {
                err << "hyperdrc: " << e.what() << "\n";
                return kExitError;
            }
        }
#endif
        // A unique temporary file must also avoid the other output and its symlink targets.
        if (file(o.report)) inputs.push_back(o.report);
        if (file(o.creepage_table)) inputs.push_back(o.creepage_table);
    }
    std::string reading = o.from_stdin() ? std::string("standard input") : o.input;
    try {
        const auto t_start = std::chrono::steady_clock::now();
        ReportTiming timing;
        const fs::path dru = o.custom_rules.empty() ? rules_for(o.input) : fs::path(o.custom_rules);
        std::error_code dru_ec;
        const bool custom_rules = !o.no_custom_rules && (!o.custom_rules.empty() || (!o.from_stdin() && fs::exists(dru, dru_ec)));
        // Local mask margins always count. Mask and silk rules can need
        // other graphics. Assertions also need their layer names.
        Reads what = o.checks.reads() & ~reads::kMaskRuleGraphics;
        // Use the same text to select board items and to apply the rules.
        std::string rule_text;
        if (custom_rules) {
            StageTimer t(&timing.stages, Stage::ReadRules);
            rule_text = read_rule_text(dru);
            what |= custom_reads(rule_text, what);
        }
        if (!o.netlist.empty() && what != reads::kAll) what |= reads::kNetItems;
        what |= reads::kProjectText;
        const auto threads = static_cast<unsigned>(o.threads);
        Board b = o.from_stdin() ? load_board(in, &timing.stages, threads, what) : load_board(o.input, &timing.stages, threads, what);
        StageTimer read_rules(&timing.stages, Stage::ReadRules);
        std::optional<Baseline> baseline;
        if (!o.baseline.empty()) baseline = load_baseline(o.baseline);
        Rules rules;
        std::vector<std::string> rule_notes;
        if (!o.no_project) {
            rules = Rules::kicad_defaults();
            fs::path proj = o.project.empty() ? project_for(o.input) : fs::path(o.project);
            std::error_code ec;
            if (!o.project.empty() || fs::exists(proj, ec)) {
                load_project(proj, rules, rule_notes);
                rule_notes.insert(rule_notes.begin(), "rules from " + proj.string());
            } else {
                // With no project, KiCad's Default net class supplies DEFAULT_UVIA_DIAMETER
                // after the board minimum (DRC_ENGINE::loadImplicitRules, 10.0.9).
                rules.min_microvia_diameter = 300000;
                rule_notes.push_back("no project file " + proj.string() + "; using KiCad's default rules");
            }
        }
        apply_overrides(o, rules);
        set_max_error(b, rules.max_error);
        // A project variable can change the width of text on either face.
        std::unique_ptr<OutlineFontRenderer> silk_fonts;
        for (auto& t : b.texts) {
            if (!t.pending_silk && !(t.unsupported_silk_target && t.kind == Text::Plain)) continue;
            bool available = false;
            if (t.outline && t.pending_silk && o.fonts.enabled()) {
                if (!silk_fonts) silk_fonts = std::make_unique<OutlineFontRenderer>(o.fonts);
                if (auto glyphs = silk_fonts->render_text(t)) {
                    for (auto& glyph : *glyphs)
                        for (auto& region : glyph) t.glyphs.push_back(std::move(region));
                    available = true;
                }
            } else if (!t.outline && t.value.find("${") != t.value.npos) {
                if (const auto shown = measured_text(t, b, rules)) {
                    TextLayout style;
                    style.angle = text_draw_angle(t);
                    style.horizontal = t.horizontal == "Left" ? -1 : t.horizontal == "Right" ? 1 : 0;
                    style.vertical = t.vertical == "Top" ? -1 : t.vertical == "Bottom" ? 1 : 0;
                    style.spacing = t.line_spacing;
                    available = stroke_text(t, *shown, style, true).empty();
                }
            }
            if (t.pending_silk && !available) {
                ++b.items_not_checked;
                const auto& layer = b.tech_layers.at(static_cast<std::size_t>(t.layer - kTechLayer)).first;
                b.notes.push_back(std::string(t.outline ? "outline font text" : "text with variables") + " on " + layer +
                                  ": silkscreen clearance not fully checked (at line " + std::to_string(t.line) + ")");
            }
            if (available) t.unsupported_silk_target = false;
            t.pending_silk = false;
        }
        bool incomplete = o.selected && !o.checks.types(false).empty();
        if (custom_rules) {
            std::optional<std::string> expanded;
            if (rule_text.find("${") != rule_text.npos || rule_text.find("@{") != rule_text.npos || rule_text.find("{dollar}") != rule_text.npos) {
                expanded = expand_rule_variables(rule_text, b, rules);
                if (!expanded) {
                    incomplete = true;
                    rule_notes.push_back("custom rule text variables not fully checked");
                }
            }
            if (load_custom_rules(dru, expanded ? *expanded : rule_text, b, rules, rule_notes, !o.no_creepage)) incomplete = true;
            rules.custom_source = dru.filename().string();
        }
        read_rules.stop();
        if (b.incomplete_geometry || b.unread_rules || rules.incomplete) incomplete = true;
        bool regex_limit = false;
        bool regex_syntax = false;
        bool unsupported_bus = rules.bus_patterns_unchecked;
        for (const auto& net : b.nets) {
            if (regex_limit && regex_syntax && unsupported_bus) break;
            if (!regex_limit && rules.regex_unchecked(net)) regex_limit = true;
            if (!regex_syntax && rules.regex_syntax_unchecked(net)) regex_syntax = true;
            const auto issues = netclass_bus::check(rules, net);
            if (issues.unsupported) unsupported_bus = true;
            if (issues.regex_limit) regex_limit = true;
            if (issues.regex_syntax) regex_syntax = true;
        }
        if (regex_limit) {
            incomplete = true;
            b.notes.push_back("net class assignments not fully checked: regex or net name exceeds 256 characters");
        }
        if (regex_syntax) {
            incomplete = true;
            b.notes.push_back("net class assignments not fully checked: unsupported regex syntax");
        }
        if (unsupported_bus) {
            incomplete = true;
            b.notes.push_back("net class assignments not fully checked: unsupported bus expansion");
        }
        std::optional<Netlist> netlist;
        if (!o.netlist.empty()) {
            StageTimer read(&timing.stages, Stage::ReadNetlist);
            reading = o.netlist;
            netlist = load_netlist(o.netlist);
            rule_notes.push_back("schematic parity checked against " + fs::path(o.netlist).filename().string() + ": " +
                                 std::to_string(netlist->components.size()) + " symbols");
        }
        if (b.unread_connections && rules.severity(vt::kUnconnected) != "ignore") {
            incomplete = true;
            b.notes.push_back("unconnected_items not fully checked: board graphics on copper layers can connect items");
        }
        b.notes.insert(b.notes.begin(), rule_notes.begin(), rule_notes.end());
        // A copper zone KiCad hasn't filled has no copper to check yet: not proven clean.
        for (const auto& z : b.zones)
            if (!z.rule_area && !z.filled && z.layers) incomplete = true;
        if (b.items_not_checked) incomplete = true;
        // The other checks still omit outline fonts. Creepage can use verified
        // board text boxes when every saved glyph has a single outline.
        std::size_t left_out = b.unread_copper;
        for (const Text& t : b.texts)
            if (left_out && t.stroke_box_end && static_cast<std::size_t>(t.layer) < b.copper_layers.size() && !t.glyphs.empty() &&
                std::all_of(t.glyphs.begin(), t.glyphs.end(), [](const auto& glyph) { return glyph.holes.empty(); }))
                --left_out;
        if (o.checks.has(vt::kCreepage) && !o.no_creepage && rules.custom) {
            bool asked = false;
            for (const auto& rule : rules.custom->rules)
                for (const auto& k : rule.constraints) asked = asked || (rule.applied() && k.type == Constraint::Creepage && k.min.value_or(0.0) > 0);
            if (asked && rules.min_groove_width > 0 && o.creepage_kicad && !o.creepage_kicad_groove)
                b.notes.push_back("the project's minimum groove width is not used: KiCad uses it only with its advanced option "
                                  "EnableCreepageSlot (--creepage-kicad-groove)");
            if (asked && left_out > 0) {
                incomplete = true;
                b.notes.push_back("creepage not fully checked: " + std::to_string(left_out) +
                                  " graphics or text item(s) on copper layers have unread geometry in the creepage search");
            }
        }
        DrcOptions dopt;
        dopt.creepage_table = !o.creepage_table.empty();
        dopt.threads = o.threads;
        dopt.fonts = o.fonts;
        dopt.all_track_errors = o.all_track_errors;
        dopt.propagate_nets = !o.keep_nets;
        dopt.creepage = !o.no_creepage;
        dopt.creepage_kicad = o.creepage_kicad;
        dopt.creepage_kicad_groove = o.creepage_kicad_groove;
        if (!baseline && rules.exclusions.empty()) dopt.max_per_type = o.max_per_type;
        dopt.checks = o.checks;
        // With a baseline, mark the known findings before some are left out: see mark_known.
        if (!baseline) dopt.severities = o.severities;
        if (netlist) dopt.netlist = &*netlist;
        DrcResult r = run_drc(b, rules, dopt);
        if (r.ambiguous_paths) {
            incomplete = true;
            b.notes.push_back("fromTo() selected different items in another search order or reached the search limit. "
                              "KiCad can select a different path. HyperDRC used graph order.");
        }
        if (r.parity_unchecked) {
            incomplete = true;
            b.notes.push_back("schematic parity not fully checked: the pads of " + std::to_string(r.parity_unchecked) +
                              " scaled footprint(s) are not read, so their nets are not compared");
        }
        if (r.ambiguous_nets)
            b.notes.push_back(std::to_string(r.ambiguous_nets) +
                              " group(s) of touching copper of different nets with no pad: KiCad gives each the net of an "
                              "item it picks by memory layout (it can differ between runs); HyperDRC uses the first in the file");
        if (r.text_variables_unchecked) {
            incomplete = true;
            b.notes.push_back("text variables not fully checked for " + std::to_string(r.text_variables_unchecked) +
                              " item(s), including any custom drawing sheet");
        }
        if (r.disallow_unchecked) {
            incomplete = true;
            b.notes.push_back("disallow not fully checked for " + std::to_string(r.disallow_unchecked) +
                              " items: area conditions need unsupported text, table or barcode geometry");
        }
        if (r.physical_unchecked) {
            incomplete = true;
            b.notes.push_back("physical clearance not fully checked: unsupported geometry on a selected layer");
        }
        if (r.silk_knockout_unchecked) {
            incomplete = true;
            b.notes.push_back("knockout text: silkscreen clearance not fully checked (polygon construction failed)");
        }
        if (r.mask_faces_unchecked) {
            incomplete = true;
            if (r.mask_faces_sampled)
                b.notes.push_back("silk_over_copper not fully checked: the healed mask uses sampled arcs or uncertain custom pads on " +
                                  std::to_string(r.mask_faces_sampled) + " face(s)");
            if (const auto failed = r.mask_faces_unchecked - r.mask_faces_sampled)
                b.notes.push_back("silk_over_copper not fully checked: could not construct the healed mask on " +
                                  std::to_string(failed) + " face(s)");
        }
        if (r.text_thickness_unchecked) {
            incomplete = true;
            b.notes.push_back("text_thickness not fully checked for " + std::to_string(r.text_thickness_unchecked) +
                              " text items with outline fonts");
        }
        if (r.net_ties_unchecked) {
            incomplete = true;
            b.notes.push_back("net-tie pad groups not fully checked: " + std::to_string(r.net_ties_unchecked) +
                              " net-tie footprint(s) with a complex copper outline or an unsupported zone fill");
        }
        if (r.creepage_arcs_unchecked) {
            incomplete = true;
            b.notes.push_back("creepage not fully checked: " + std::to_string(r.creepage_arcs_unchecked) +
                              " arc(s) within reach of a curved board edge or hole, which KiCad's model joins in a way "
                              "--creepage-kicad doesn't reproduce (a path round that edge from the arc isn't searched)");
        }
        if (r.ambiguous_zone_queries) {
            incomplete = true;
            b.notes.push_back("Zone rules not fully checked. KiCad can reuse different intersectsArea() and "
                              "intersectsKeepout() answers depending on which track runs first. "
                              "HyperDRC reports the findings in board order.");
        }
        if (r.thermals_unchecked) {
            incomplete = true;
            b.notes.push_back("starved_thermal not fully checked: unsupported custom pad, outline, gap or coordinate range");
        }
        if (b.unread_connections && !b.zones.empty() &&
            (rules.severity(vt::kIsolated) != "ignore" || rules.severity(vt::kStarved) != "ignore")) {
            incomplete = true;
            b.notes.push_back("zone connections not fully checked: copper graphics can connect fills or add spokes");
        }
        if (r.net_lengths_unchecked) {
            incomplete = true;
            b.notes.push_back("length_out_of_range not fully checked: cannot measure " +
                              std::to_string(r.net_lengths_unchecked) + " net length(s) with this geometry (also applies to skew_out_of_range)");
        }
        if (b.unread_copper > 0 &&
            std::any_of(r.violations.begin(), r.violations.end(), [](const Violation& v) { return v.type == vt::kDiffPairGap; })) {
            incomplete = true;
            b.notes.push_back("diff_pair_gap not fully checked: graphics or text on copper layers can block a gap");
        }
        if (r.pair_gaps_unchecked) {
            incomplete = true;
            b.notes.push_back("diff_pair_gap not fully checked: coordinate outside the integer range or a custom pad boundary");
        }
        if (r.pair_lengths_unchecked) {
            incomplete = true;
            b.notes.push_back("diff_pair_uncoupled not fully checked: integer range, uncertain gap or unread copper");
        }
        if (r.via_drills_unchecked) {
            incomplete = true;
            b.notes.push_back("via drill from the net class not checked for " +
                              std::to_string(r.via_drills_unchecked) + " via(s)");
        }
        if (r.annular_widths_unchecked) {
            incomplete = true;
            b.notes.push_back("annular_width not fully checked: " + std::to_string(r.annular_widths_unchecked) +
                              " pad layer(s) outside the supported shapes or coordinate range");
        }
        if (r.creepage_outlines_unchecked) {
            incomplete = true;
            b.notes.push_back("creepage not fully checked: " + std::to_string(r.creepage_outlines_unchecked) +
                              " board outline or cutout overlap(s) cannot be modelled fully");
        }
        if (!r.creepage_groove_unchecked.empty()) {
            incomplete = true;
            b.notes.push_back("creepage not fully checked: " + r.creepage_groove_unchecked);
        }
        if (r.creepage_groove_unsettled) {
            incomplete = true;
            b.notes.push_back("creepage not fully checked: for " + std::to_string(r.creepage_groove_unsettled) +
                              " pair(s) of nets KiCad's Linux and macOS programs get different distances with this minimum groove "
                              "width (its square does not fit in KiCad's number); HyperDRC uses the shorter distance");
        }
        if (r.track_lengths_unchecked) {
            incomplete = true;
            b.notes.push_back("track_segment_length not fully checked: " + std::to_string(r.track_lengths_unchecked) +
                              " length(s) outside the signed 32-bit range in KiCad");
        }
        if (r.connection_width_unchecked) {
            incomplete = true;
            b.notes.push_back("connection_width not fully checked: unsupported copper geometry or ambiguous rule at a neck");
        }
        if (r.zone_pairs_unchecked) {
            incomplete = true;
            b.notes.push_back("zones_intersect not fully checked: " + std::to_string(r.zone_pairs_unchecked) +
                              " zone pair(s) with an outline detail (an edge, a tip, a neck or a gap) of 50 nm or less, or with an outline "
                              "that crosses itself and is within 1 nm of a different answer");
        }
        if (r.sliver_layers_unchecked) {
            incomplete = true;
            b.notes.push_back("copper_sliver not fully checked: missing copper geometry on " +
                              std::to_string(r.sliver_layers_unchecked) + " layer(s)");
        }
        if (r.track_joints_unchecked) {
            incomplete = true;
            b.notes.push_back("track_angle not fully checked: " + std::to_string(r.track_joints_unchecked) +
                              " track joint(s) at a wrong angle are so near the edge of a custom pad, or so far from the "
                              "origin, that HyperDRC can't tell if KiCad finds them in the pad (it reports none there)");
        }
        for (const auto& [i, why] : r.partial_rules) {
            incomplete = true;
            const DruRule& rule = rules.custom->rules[static_cast<std::size_t>(i)];
            b.notes.push_back("custom rule '" + rule.name + "' (line " + std::to_string(rule.line) + ") not fully checked: " + why);
        }
        for (const auto& why : r.outline_not_checked) {
            incomplete = true;
            b.notes.push_back("board outline not fully checked: " + why);
        }
        if (r.pads_unchecked) {
            incomplete = true;
            b.notes.push_back("padstacks not fully checked: " + std::to_string(r.pads_unchecked) +
                              " pad(s) with a shape that is too large, too complex or read approximately, or with a hole "
                              "that leaves copper less than 1 nm wide");
        }
        // A board graphic can connect a track or via even when the project
        // ignores unconnected_items. Do not certify a partial graph.
        if (b.unread_connections &&
            ((!b.tracks.empty() && rules.severity(vt::kTrackDangling) != "ignore") ||
             (!b.vias.empty() && rules.severity(vt::kViaDangling) != "ignore"))) {
            incomplete = true;
            b.notes.push_back("dangling items not fully checked: a board graphic on a copper layer can connect a track or via");
        }
        if (r.courtyards_unchecked) {
            incomplete = true;
            b.notes.push_back("courtyards not fully checked: " + std::to_string(r.courtyards_unchecked) +
                              " footprint(s) with a courtyard HyperDRC can't make as KiCad does (a curve, a rounded rectangle, "
                              "an arc in the pre-KiCad-6 format, a scaled footprint, or nested outlines that cross), or an overlap that "
                              "depends on corners 50 nm or less apart");
        }
        if (r.bores_unreported) {
            incomplete = true;
            b.notes.push_back(std::to_string(r.bores_unreported) +
                              " pair(s) closer than the rules allow at a backdrilled or post-machined via or pad, which KiCad "
                              "doesn't report: the rest of a pad outside a narrower bore, or a bore much wider than its pad "
                              "(the other of the pair can be a rule area that bars the via or pad)");
        }
        if (r.creepage_bores_unchecked) {
            incomplete = true;
            b.notes.push_back("creepage not fully checked: " + std::to_string(r.creepage_bores_unchecked) +
                              (o.creepage_kicad ? " pad(s) with a bore so close to the pad's size that KiCad may or may not count the pad as removed"
                                                : " backdrilled or post-machined via(s) or pad(s) near other copper (a path down the bore to "
                                                  "what is left of the plating isn't searched)"));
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
                              " finding(s) named by a DRC exclusion are still counted. "
                              "HyperDRC cannot confirm which rule or marker KiCad uses.");
        // Exclusions are asked for, and one of the findings left out can be excluded in KiCad.
        if (r.exclusions_unconfirmed > unconfirmed && o.severities && (*o.severities & sev::kExclusion)) {
            incomplete = true;
            b.notes.push_back(std::to_string(r.exclusions_unconfirmed - unconfirmed) +
                              " finding(s) named by a DRC exclusion are not reported. HyperDRC cannot confirm the "
                              "exclusion, so --severity-exclusions can miss them");
        }
        // What counts, less what the baseline knows. The total is not from the list, so a limit on the
        // list can't change it.
        if (o.max_per_type && !dopt.max_per_type) limit_per_type(r, *o.max_per_type);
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
            out << fresh << (baseline ? " new" : "") << " violation" << (fresh == 1 ? "" : "s");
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
            if (baseline) out << ", " << known << " known in the baseline";
            if (const std::size_t n = o.severities ? 0 : r.excluded) out << ", " << n << " excluded";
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
        // A different path can change the verdict. Keep all graph-order findings.
        if (r.ambiguous_paths) return kExitIncomplete;
        if (fresh) return o.exit_code_violations ? kExitKicadViolations : kExitViolations;
        return incomplete ? kExitIncomplete : kExitClean;
    } catch (const ParseError& e) {
        err << "hyperdrc: " << reading << ": " << e.what() << "\n";
    } catch (const JsonError& e) {
        err << "hyperdrc: " << e.what() << "\n";
    } catch (const std::exception& e) {
        err << "hyperdrc: " << e.what() << "\n";
    }
    return kExitError;
}

}  // namespace hd
