// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
#include <cstdio>
#include <ostream>
#include <string>
#include <vector>

namespace hd {

// Exit codes
constexpr int kExitClean = 0;       // no violations
constexpr int kExitError = 1;       // failure (no report written)
constexpr int kExitViolations = 2;  // checked, violations found
constexpr int kExitIncomplete = 3;  // no violations found, but not everything was checked
constexpr int kExitKicadViolations = 5;  // violations found, with --exit-code-violations (as kicad-cli)
constexpr int kExitUsage = 64;      // bad command line

// `in` is what "--input -" reads; it is not touched otherwise.
int run_cli(const std::vector<std::string>& args, std::FILE* in, std::ostream& out, std::ostream& err);
// As above, with the process's standard input.
int run_cli(const std::vector<std::string>& args, std::ostream& out, std::ostream& err);

}  // namespace hd
