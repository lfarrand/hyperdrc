// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
#include <map>
#include <optional>
#include <ostream>
#include <string>

#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/rules.hpp"
#include "hd/timing.hpp"

namespace hd {

constexpr const char* kVersion = "0.1.0";

// Violations found per type, in type order: those in the result and those that
// DrcOptions::max_per_type removed.
std::map<std::string, std::size_t> count_by_type(const DrcResult& r);
// All of them together.
std::size_t count_all(const DrcResult& r);

// One line per violation, e.g.
//   clearance: 0.150 mm < 0.200 mm on F.Cu at (10.000, 20.000) mm: track GND / via +5V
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

// The "timing" object: {"total": s, "map_file": s, ...} with every stage, in stage order.
std::string timing_json(const ReportTiming& t);

// JSON string literal with escapes.
std::string json_string(const std::string& s);
// Zones HyperDRC doesn't check: rule areas (until they are), and zones KiCad hasn't filled.
std::size_t zones_not_checked(const Board& b);

// The custom rule behind a violation ("" if none).
std::string rule_name(const Rules& rules, const Violation& v);
// Whether every custom rule HyperDRC should check was applied (true without custom rules).
bool custom_rules_complete(const Rules& rules);
// The "custom_rules" object of the JSON report ("null" without a rule file).
std::string custom_rules_json(const Rules& rules);

}  // namespace hd
