// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// A board's text from a stream (hyperdrc --input -).

#include <cstdio>
#include <string>

#include "hd/board.hpp"
#include "hd/timing.hpp"

namespace hd {

// Preserve all input bytes (including CR LF and control-Z) on Windows.
bool binary_input(std::FILE* in);

// Everything from `in` to its end, byte for byte (on Windows the stream is put in binary
// mode first). Throws std::runtime_error if reading fails.
std::string read_stream(std::FILE* in);

// As load_board, from a stream. The read is timed as Stage::MapFile, so with a pipe that stage
// includes the wait for the writer. Throws std::runtime_error if the stream can't be read or
// is empty, ParseError on malformed text.
Board load_board(std::FILE* in, StageTimes* times = nullptr, unsigned threads = 0, Reads what = reads::kAll);

}  // namespace hd
