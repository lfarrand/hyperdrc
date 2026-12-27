// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Design rules from a KiCad project file (.kicad_pro): the board-wide constraints under
// board.design_settings.rules, the net classes under net_settings, and the component class
// assignments under component_class_settings.

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "hd/json.hpp"
#include "hd/rules.hpp"

namespace hd {

struct Board;

// Compile custom rules for the layers and item kinds in this board.
RuleFile parse_board_rules(std::string_view text, const Board& board, const ClassAssignments* assignments = nullptr);

// Apply a parsed project to `rules`; anything read approximately goes to `notes`.
void apply_project(const Json& project, Rules& rules, std::vector<std::string>& notes);

// Read, parse and apply a project file. Throws std::runtime_error / JsonError.
void load_project(const std::filesystem::path& path, Rules& rules, std::vector<std::string>& notes);

// The project next to a board: same name, .kicad_pro extension.
std::filesystem::path project_for(const std::filesystem::path& board);

}  // namespace hd
