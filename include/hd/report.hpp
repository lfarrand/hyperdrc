// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
#include <map>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/rules.hpp"
#include "hd/timing.hpp"

namespace hd {

constexpr const char* kVersion = "0.1.0";

// Whether a finding of `r` counts as a violation: an excluded one only when --severity-exclusions
// asked for them (as in kicad-cli). A finding that the baseline knows counts here too.
bool counted(const DrcResult& r, const Violation& v);

// Violations per type, in type order: the findings that count, including those removed by the limit.
std::map<std::string, std::size_t> count_by_type(const DrcResult& r);
// All of them together.
std::size_t count_all(const DrcResult& r);

// The comment that the user gave for an excluded finding ("" if there is none).
const std::string& exclusion_comment(const Rules& rules, const Violation& v);

// The findings of an earlier JSON report, to tell the new ones from the known (hyperdrc --baseline).
struct Baseline {
    struct Finding {
        std::string type;
        std::vector<std::string> items;  // sorted lowercase UUIDs, or the name of a missing profile and its class
        std::string layer;
        Vec pos;                         // nm
        std::string severity;            // "exclusion" for an excluded finding
    };
    std::string file;  // the report's name, for messages and the new report
    std::vector<Finding> findings;
};

// Read a report that write_json made. Throws JsonError, with the file's name, for anything else.
Baseline read_baseline(std::string_view json, const std::string& file);

// Set Violation::known for each finding with the same type and items as one in the baseline, and
// DrcResult::baseline. Each finding in the baseline makes one finding known: with more findings
// than the baseline has for the same type and items, those at the same place are known first (and
// of these, those with the same severity), then the first ones. A finding that was excluded in the baseline and is not excluded now is new.
// Mark all the findings, before select_severities(): a finding that is left out must keep its
// place in the baseline, or a new one with the same items could take it. Returns the number of findings with an item that has no UUID: they can't be
// compared, so they are new.
std::size_t mark_known(const Board& b, DrcResult& r, const Baseline& base);

// The findings that count and are not known (all that count, without a baseline), and those that
// count and are known.
std::size_t count_new(const DrcResult& r);
std::size_t count_known(const DrcResult& r);

// One line per violation, e.g.
//   clearance: 0.150 mm < 0.200 mm on F.Cu at (10.000, 20.000) mm: track GND / via +5V
//   extra_footprint (warning): Extra footprint at (10.000, 20.000) mm: footprint R1
std::string describe(const Board& b, const Violation& v);

// Stage times for the report's "timing" object (hyperdrc --timing). `total` is the run's wall
// time up to the report; write_json measures the Write stage itself and adds it to both.
struct ReportTiming {
    StageTimes stages;
    double total = 0;
};

// The JSON report (schema in docs/USER_GUIDE.md). Distances and positions are in mm. It goes
// to `os` finding by finding: its text is not built in memory. With `timing`, the time taken to
// format the report (measured on its own, without writing) is added to
// timing->stages[Stage::Write] and to timing->total, and with `emit_timing` the report has a
// "timing" object. The CLI supplies the completion status, including checks skipped before run_drc.
void write_json(std::ostream& os, const Board& b, const Rules& rules, const DrcResult& r, const std::string& source,
                ReportTiming* timing = nullptr, bool emit_timing = true, std::optional<bool> complete = std::nullopt);

// Creepage design-review table as RFC 4180 CSV with LF line endings. Distances are in mm.
// Columns: rule,net_a,net_b,required_mm,distance_mm,margin_mm,layer.
void write_creepage_table(std::ostream& os, const Board& b, const DrcResult& r);

// The report as a SARIF 2.1.0 log, for GitHub's code scanning and other SARIF readers. Each
// finding type is a rule. A result's fingerprint comes from its type and the ids of its items, so
// it stays the same when other items move. `complete` is false when a requested check was not
// finished: the log then says that the run failed. The log has no times, so it is the same for
// every run. `source` is the path of the board; a relative path stays relative.
void write_sarif(std::ostream& os, const Board& b, const Rules& rules, const DrcResult& r, const std::string& source, bool complete);

// The "timing" object: {"total": s, "map_file": s, ...} with every stage, in stage order.
std::string timing_json(const ReportTiming& t);

// JSON string literal with escapes.
std::string json_string(const std::string& s);
// Zones HyperDRC doesn't check: rule areas (until they are), and zones KiCad hasn't filled.
std::size_t zones_not_checked(const Board& b);

// The custom rule behind a violation ("" if none).
std::string rule_name(const Rules& rules, const Violation& v);
// Whether every custom rule HyperDRC should check was applied (true without custom rules), and to
// every item it is about when the run's result is given (DrcResult::partial_rules).
bool custom_rules_complete(const Rules& rules, const DrcResult* r = nullptr);
// The "custom_rules" object of the JSON report ("null" without a rule file).
std::string custom_rules_json(const Rules& rules, const DrcResult* r = nullptr);

}  // namespace hd
