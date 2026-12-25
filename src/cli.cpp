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
  --report FILE             write the JSON report to FILE ("-" = stdout)
                            "complete" is false if a requested check was incomplete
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
  --creepage-kicad-groove   as --creepage-kicad, and a path goes straight across a groove no
                            wider than the project's minimum groove width. KiCad does this
                            only with EnableCreepageSlot=1 in its kicad_advanced file.
  --creepage-groove-um N    physical model only. Set the minimum groove width X in micrometres
                            (default: project value or 0). The path crosses a narrower slot
                            and includes the full crossing. At a V, it crosses the tip at X.
  --pollution-degree 1|2|3  set X to 250, 1000 or 1500 micrometres (IEC 60664-1).
                            Use only one of these two physical model options.
  --creepage-table FILE     write a CSV table of all searched creepage rule and net pairs
                            to FILE ("-" = stdout); columns are rule, net_a, net_b,
                            required_mm, distance_mm, margin_mm, layer
  --no-creepage             don't check creepage (its custom rules are then not applied)
  --threads N               threads for reading and checking (default: all cores, up to 8 to
                            read; output is the same for any N)
  --max-print N             violations listed on stdout (default 20, 0 = none)
  -q, --quiet               no summary on stdout
  -v, --verbose             notes and the time of each stage on stderr
  --timing                  add the time of each stage to the report ("timing", in seconds;
                            it describes the run, so it varies from run to run)
  -h, --help                this text
  --version                 print version

Exit codes: 0 no violations, 2 violations found, 3 no violations but some custom rules
not applied or not fully checked, or some zones not filled (the board isn't proven clean),
1 error, 64 bad command line.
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

struct Options {
    std::string input, report, project, creepage_table;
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
    long max_print = 20;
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
        } else if (a == "--creepage-table") {
            if (!value(o.creepage_table)) return usage_error("--creepage-table needs a file");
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
    if (o.groove_nm && (o.no_creepage || o.creepage_kicad))
        return usage_error("--creepage-groove-um and --pollution-degree require the physical creepage model");
    if (o.input.empty()) return usage_error("--input is required");
    if (o.no_project && !o.project.empty()) return usage_error("--project and --no-project are exclusive");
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

bool same_file(const std::string& a, const std::string& b) {
    std::error_code ec;
    if (fs::exists(a, ec) && fs::exists(b, ec)) return fs::equivalent(a, b, ec);
    return fs::weakly_canonical(a, ec) == fs::weakly_canonical(b, ec);
}

template <class Fn>
void write_atomic(const std::string& path, Fn&& write) {
    const std::string tmp = path + ".hyperdrc-tmp";
    std::error_code ec;
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (f) write(f);
        if (f) f.close();
        if (!f) {
            fs::remove(tmp, ec);
            throw std::runtime_error("cannot write " + path);
        }
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        throw std::runtime_error("cannot write " + path);
    }
}

}  // namespace

int run_cli(const std::vector<std::string>& args, std::ostream& out, std::ostream& err) {
    Options o;
    if (auto rc = parse(args, o, out, err)) return *rc;
    const std::string proj = o.project.empty() ? project_for(o.input).string() : o.project;
    const std::string dru_path = fs::path(o.input).replace_extension(".kicad_dru").string();
    if (!o.report.empty() && o.report != "-") {
        if (same_file(o.report, o.input) || same_file(o.report, proj)) {
            err << "hyperdrc: --report must not name the input file or its project\n";
            return kExitUsage;
        }
    }
    if (!o.creepage_table.empty()) {
        if (o.creepage_table == "-" && o.report == "-") {
            err << "hyperdrc: --report and --creepage-table cannot both write to stdout\n";
            return kExitUsage;
        }
        if (o.creepage_table != "-") {
            if (same_file(o.creepage_table, o.input) || same_file(o.creepage_table, proj) ||
                same_file(o.creepage_table, dru_path)) {
                err << "hyperdrc: --creepage-table must not name the input file, its project or its rule file\n";
                return kExitUsage;
            }
            if (!o.report.empty() && o.report != "-" && same_file(o.creepage_table, o.report)) {
                err << "hyperdrc: --creepage-table must not name the same file as --report\n";
                return kExitUsage;
            }
        }
    }
    try {
        const auto t_start = std::chrono::steady_clock::now();
        ReportTiming timing;
        Board b = load_board(o.input, &timing.stages, static_cast<unsigned>(o.threads));
        StageTimer read_rules(&timing.stages, Stage::ReadRules);
        Rules rules;
        std::vector<std::string> rule_notes;
        if (!o.no_project) {
            const fs::path proj_path = o.project.empty() ? project_for(o.input) : fs::path(o.project);
            std::error_code ec;
            if (!o.project.empty() || fs::exists(proj_path, ec)) {
                load_project(proj_path, rules, rule_notes);
                rule_notes.insert(rule_notes.begin(), "rules from " + proj_path.string());
            } else {
                rule_notes.push_back("no project file " + proj_path.string() + "; using hyperdrc's default rules");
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
        bool creepage_asked = false;
        if (!o.no_creepage && rules.custom)
            for (const auto& rule : rules.custom->rules)
                for (const auto& k : rule.constraints)
                    creepage_asked = creepage_asked || (rule.applied() && k.type == Constraint::Creepage && k.min.value_or(0.0) > 0);
        if (creepage_asked && b.unread_copper > 0) {
            incomplete = true;
            b.notes.push_back("creepage not fully checked: " + std::to_string(b.unread_copper) +
                              " graphics or text item(s) on copper layers are not read, and a path can run through such copper");
        }
        if (creepage_asked && rules.min_groove_width > 0 && o.creepage_kicad && !o.creepage_kicad_groove)
            b.notes.push_back("the project's minimum groove width is not used: KiCad uses it only with its advanced option "
                              "EnableCreepageSlot (--creepage-kicad-groove)");
        DrcOptions dopt;
        dopt.threads = o.threads;
        dopt.all_track_errors = o.all_track_errors;
        dopt.propagate_nets = !o.keep_nets;
        dopt.creepage = !o.no_creepage;
        dopt.creepage_kicad = o.creepage_kicad;
        dopt.creepage_kicad_groove = o.creepage_kicad_groove;
        dopt.creepage_table = !o.creepage_table.empty();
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
        if (r.creepage_outlines_unchecked) {
            incomplete = true;
            b.notes.push_back("creepage not fully checked: " + std::to_string(r.creepage_outlines_unchecked) +
                              " board outline or cutout overlap(s) are malformed or not fully modelled across two-sided walls");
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
        timing.stages.merge(r.times);
        timing.total = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
        // Formatting the report is timed when the times are wanted (in the report or on stderr).
        ReportTiming* report_timing = (o.timing || o.verbose) ? &timing : nullptr;

        if (o.verbose) {
            for (const auto& n : b.notes) err << "note: " << n << "\n";
            err << "checked " << r.shapes << " shapes (" << r.pairs_tested << " pair tests) on " << r.threads_used
                << " thread(s) in " << r.seconds << " s\n";
        }
        if (!o.report.empty()) {
            if (o.report == "-") {
                write_json(out, b, rules, r, o.input, report_timing, o.timing, !incomplete);
            } else {
                write_atomic(o.report, [&](std::ostream& f) {
                    write_json(f, b, rules, r, o.input, report_timing, o.timing, !incomplete);
                });
            }
        }
        if (!o.creepage_table.empty()) {
            if (o.creepage_table == "-") {
                write_creepage_table(out, b, r);
            } else {
                write_atomic(o.creepage_table, [&](std::ostream& f) { write_creepage_table(f, b, r); });
            }
        }
        if (o.verbose) err << verbose_timing(timing);
        if (!o.quiet && o.report != "-" && o.creepage_table != "-") {
            out << r.violations.size() << " violation" << (r.violations.size() == 1 ? "" : "s");
            auto counts = count_by_type(r);
            if (!counts.empty()) {
                out << " (";
                bool first = true;
                for (const auto& [t, n] : counts) {
                    out << (first ? "" : ", ") << t << ": " << n;
                    first = false;
                }
                out << ")";
            }
            out << "\n";
            long shown = 0;
            for (const auto& v : r.violations) {
                if (shown >= o.max_print) break;
                out << "  " << describe(b, v) << "\n";
                ++shown;
            }
            if (static_cast<long>(r.violations.size()) > shown && shown > 0)
                out << "  ... and " << (static_cast<long>(r.violations.size()) - shown) << " more\n";
            if (std::size_t n = zones_not_checked(b))
                out << "not checked yet: " << n << " zones (not filled)\n";
        }
        if (!r.violations.empty()) return kExitViolations;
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
