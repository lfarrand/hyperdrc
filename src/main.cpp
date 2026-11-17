// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <iostream>
#include <string>
#include <vector>

#include "hd/cli.hpp"

int main(int argc, char** argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    return hd::run_cli(args, std::cout, std::cerr);
}
