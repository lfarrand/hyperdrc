// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The reader for large files, apart from the choice to use it: for the tests and the fuzz
// target, which compare it with the plain reader on small texts.

#include <cstddef>
#include <deque>
#include <memory_resource>
#include <optional>
#include <string_view>

#include "hd/sexpr.hpp"

namespace hd {

// Board trees live only until the loader finishes. The caller keeps the arenas
// alive until after the tree. Each worker writes to its own arena.
using NodeArenas = std::deque<std::pmr::monotonic_buffer_resource>;
SNode parse_board_tree(std::string_view text, const ParseFilter& filter, StageTimes* times, unsigned threads, NodeArenas& arenas);

// Scans `text` for the elements of its top-level list, in `scan_chunks` parts, and builds them
// on `threads` threads (1 or more each). Nothing when the text is malformed, or has something
// the scan can't take: the plain reader must then read it. What it does return is the plain
// reader's tree, lines included. Sets `scan_seconds` (may be null) to the time of the scan.
std::optional<SNode> parse_in_parallel(std::string_view text, const ParseFilter& filter, unsigned threads, unsigned scan_chunks,
                                       double* scan_seconds, NodeArenas* arenas = nullptr);

// How many threads read a text of `bytes` bytes: `wanted`, or for 0 one for each of `cores`
// up to 8. Never more than one for each half MiB, and one below 4 MiB.
unsigned reader_threads(std::size_t bytes, unsigned wanted, unsigned cores);

}  // namespace hd
