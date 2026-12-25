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
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <system_error>
#include <thread>

#include "check_runner.hpp"
#include "file_text.hpp"
#include "incremental.hpp"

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
  hyperdrc --watch board.kicad_pcb [options]
  hyperdrc --serve [options]

--serve speaks the versioned JSON Lines protocol (version 1, see docs/PROTOCOL.md):
  first request:  {"op":"hello","version":1}
  check request:  {"op":"check","input":"board.kicad_pcb"}
  close request:  {"op":"quit"}
  Each reply is one JSON line with "ok" (true or false) and "op", "report", or "error".
--watch checks the board and repeats when the board, project or rules change,
writing one JSON line per result with exit_code and report or error.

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
    std::string input, report, project;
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
    bool no_creepage = false, creepage_kicad = false;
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
    if (o.serve && !o.input.empty()) return usage_error("--serve reads the board name from each request");
    if ((o.serve || o.watch) && !o.report.empty()) return usage_error("--serve and --watch write to stdout");
    if (!o.serve && o.input.empty()) return usage_error("--input is required");
    if (o.no_project && !o.project.empty()) return usage_error("--project and --no-project are exclusive");
    return std::nullopt;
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

struct Session {
    BoardSession reader;
    std::string path;
    std::optional<std::string> project, custom;
    std::vector<std::string> notes;
};

std::optional<std::string> read_optional(const fs::path& path, bool required = false) {
    if (!required && !fs::exists(path)) return std::nullopt;
    return std::string(FileText(path).view());
}

constexpr int kUnchanged = -1;

int check(const Options& o, std::ostream& out, std::ostream& err, Session* session = nullptr) {
    try {
        const auto t_start = std::chrono::steady_clock::now();
        ReportTiming timing;
        Board once;
        Edits edits;
        StageTimer read_files(&timing.stages, Stage::ReadRules);
        const fs::path proj = o.project.empty() ? project_for(o.input) : fs::path(o.project);
        const auto dru = fs::path(o.input).replace_extension(".kicad_dru");
        const auto project = o.no_project ? std::nullopt : read_optional(proj, !o.project.empty());
        const auto custom = o.no_custom_rules ? std::nullopt : read_optional(dru);
        read_files.stop();
        if (session) {
            StageTimer map(&timing.stages, Stage::MapFile);
            FileText file(o.input);
            map.stop();
            if (session->path != o.input) *session = {};
            const bool same = session->project == project && session->custom == custom;
            if (o.watch && same && session->reader.cache && !session->reader.text.empty() && session->reader.text == file.view()) return kUnchanged;
            session->reader.board.notes = session->notes;
            edits = session->reader.read(file.view(), &timing.stages, static_cast<unsigned>(o.threads));
            edits.local = same && edits.local;
            session->notes = session->reader.board.notes;
            session->path = o.input;
            session->project = project;
            session->custom = custom;
        } else {
            once = load_board(o.input, &timing.stages, static_cast<unsigned>(o.threads));
        }
        Board& b = session ? session->reader.board : once;
        const bool was_local = edits.local;
        const std::size_t parsed_elements = edits.parsed;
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
        in.threads = o.threads;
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
        if (!o.report.empty()) {
            if (o.report == "-") {
                write_json(out, b, rules, r, o.input, report_timing, o.timing, !incomplete);
            } else {
                // Write a temporary file next to the report and rename it into place, so a
                // failed write never leaves a truncated report behind.
                const std::string tmp = o.report + ".hyperdrc-tmp";
                std::error_code ec;
                {
                    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
                    if (f) write_json(f, b, rules, r, o.input, report_timing, o.timing, !incomplete);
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

constexpr int kServeProtocolVersion = 1;
constexpr std::size_t kMaxServeLineBytes = 65536;

// Read one line up to '\n' or EOF, keeping at most `limit` bytes.
// If the line exceeds `limit` bytes, drain to '\n' or EOF and set `oversized` to true.
bool read_line_limited(std::istream& in, std::string& line, std::size_t limit, bool& oversized) {
    line.clear();
    oversized = false;
    bool got_any = false;
    for (;;) {
        const int ch = in.get();
        if (ch == std::char_traits<char>::eof()) return got_any;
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

int serve_loop(Options o, std::istream& in, std::ostream& out, std::ostream& err) {
    o.report = "-";
    Session session;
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
        if (op != "check") {
            if (auto rc = fail("unknown_op", "unknown op " + json_string(op))) return *rc;
            continue;
        }
        const Json* input = request.get("input");
        if (!input || request.object.size() != 2 || !input->is_string() || input->string.empty() ||
            input->string.find('\0') != std::string::npos) {
            if (auto rc = fail("invalid_request",
                               "check requires nonempty string 'input' and no other fields", "check"))
                return *rc;
            continue;
        }
        o.input = input->string;
        std::ostringstream body, diagnostics;
        const int code = check(o, body, diagnostics, &session);
        if (code == kExitError) {
            if (auto rc = fail("check_failed", diagnostics.str(), "check")) return *rc;
        } else {
            err << diagnostics.str();
            auto json = body.str();
            std::erase(json, '\n');  // Newlines in strings are already escaped.
            out << "{\"ok\":true,\"op\":\"check\",\"exit_code\":" << code << ",\"report\":" << json << "}\n";
            if (!out.flush()) return kExitError;
        }
    }
    return in.bad() ? kExitError : kExitClean;
}

int watch_loop(Options o, std::ostream& out, std::ostream& err) {
    o.report = "-";
    Session session;
    std::string last_error;
    for (;;) {
        std::ostringstream body, diagnostics;
        const int code = check(o, body, diagnostics, &session);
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
    Options o;
    if (auto rc = parse(args, o, out, err)) return *rc;
    if (o.serve) return serve_loop(o, std::cin, out, err);
    if (o.watch) return watch_loop(o, out, err);
    if (!o.report.empty() && o.report != "-") {
        const std::string proj = o.project.empty() ? project_for(o.input).string() : o.project;
        if (same_file(o.report, o.input) || same_file(o.report, proj)) {
            err << "hyperdrc: --report must not name the input file or its project\n";
            return kExitUsage;
        }
    }
    return check(o, out, err);
}

}  // namespace hd
