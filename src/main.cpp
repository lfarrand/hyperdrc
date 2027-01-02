// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <csignal>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#endif

#include "hd/cli.hpp"

int main(int argc, char** argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i - 1] != "--creepage-table" || args[i] != "-") continue;
#ifdef _WIN32
        // Keep the same LF bytes as a CSV file. A detached process can
        // have a negative descriptor, which is invalid for _setmode.
        const int fd = _fileno(stdout);
        if (fd < 0 || _setmode(fd, _O_BINARY) == -1) {
            std::cerr << "hyperdrc: cannot write --creepage-table to stdout\n";
            return 1;
        }
#elif defined(SIGPIPE)
        // Let the CLI report a failed table write when the reader closes the pipe.
        std::signal(SIGPIPE, SIG_IGN);
#endif
        break;
    }
    return hd::run_cli(args, std::cout, std::cerr);
}
