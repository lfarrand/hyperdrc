// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <csignal>
#include <iostream>
#include <string>
#include <vector>

#include "hd/cli.hpp"

int main(int argc, char** argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
#ifdef SIGPIPE
    // Let the CLI report a failed table write when the reader closes the pipe.
    for (std::size_t i = 1; i < args.size(); ++i)
        if (args[i - 1] == "--creepage-table" && args[i] == "-") std::signal(SIGPIPE, SIG_IGN);
#endif
    return hd::run_cli(args, std::cout, std::cerr);
}
