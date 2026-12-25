// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <functional>
#include <optional>
#include <string>

#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/rules.hpp"
#include "hd/timing.hpp"
#include "incremental.hpp"

namespace hd {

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
    int threads = 0;
    std::function<void(Rules&)> apply_overrides;
};

struct CheckOutput {
    Rules rules;
    DrcResult drc;
    bool incomplete = false;
    int exit_code = 0;
};

// Shared rule-loading, DRC execution, completeness tracking, and note collection
// used by both the CLI and the in-process C API so their reports match verbatim.
CheckOutput run_checked_board(Board& b, const CheckInput& in, BoardSession* session, Edits* edits, StageTimes* stages);

}  // namespace hd
