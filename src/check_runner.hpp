// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>

#include "hd/board.hpp"
#include "hd/checks.hpp"
#include "hd/drc.hpp"
#include "hd/netlist.hpp"
#include "hd/report.hpp"
#include "hd/rules.hpp"
#include "hd/timing.hpp"
#include "incremental.hpp"

namespace hd {

// Extra board items that the rule file can use, before variable expansion.
Reads custom_reads(const std::string& text, Reads what);

struct CheckInput {
    const std::optional<std::string>* project_text = nullptr;
    const std::optional<std::string>* custom_text = nullptr;
    std::string project_name;
    std::string custom_rules_name;
    bool no_project = false;
    bool all_track_errors = false;
    bool keep_nets = false;
    bool no_creepage = false;
    bool creepage_kicad = false;
    bool creepage_kicad_groove = false;
    int threads = 0;
    CheckSet checks = CheckSet::all();
    bool selected = false;
    std::optional<std::size_t> max_per_type;
    std::optional<unsigned> severities;
    const Baseline* baseline = nullptr;
    const Netlist* netlist = nullptr;
    std::string netlist_note;
    bool exit_code_violations = false;
    std::function<void(Rules&)> apply_overrides;
};

struct CheckOutput {
    Rules rules;
    DrcResult drc;
    bool incomplete = false;
    int exit_code = 0;
    std::size_t fresh = 0;
    std::size_t known = 0;
    std::size_t hidden = 0;
};

// Shared rule-loading, DRC execution, completeness tracking, and note collection
// used by both the CLI (one-shot, --watch, --serve) and the in-process C API so
// their reports match verbatim.
CheckOutput run_checked_board(Board& b, const CheckInput& in, BoardSession* session, Edits* edits, StageTimes* stages);

}  // namespace hd
