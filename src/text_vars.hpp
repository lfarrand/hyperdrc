// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "hd/drc.hpp"

namespace hd {
bool custom_sheet_available(std::string name, const std::filesystem::path& project_dir, const Rules& rules);
std::optional<std::string> measured_text(const Text& item, const Board& board, const Rules& rules, bool measuring = true);
std::string displayed_text(const Text& item, const Board& board, const Rules& rules);
void check_text_variables(const Board& board, const Rules& rules, DrcResult& result);
std::optional<std::string> expand_rule_variables(std::string_view text, const Board& board, const Rules& rules);
}
