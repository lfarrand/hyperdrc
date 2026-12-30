// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/input.hpp"

#include <stdexcept>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace hd {

bool binary_input(std::FILE* in) {
    if (!in) return false;
#ifdef _WIN32
    // Text mode would turn CR LF into LF and stop at a control-Z. A process started without a
    // standard input has a negative file number, which _setmode must not be given.
    const int fd = _fileno(in);
    return fd >= 0 && _setmode(fd, _O_BINARY) != -1;
#else
    return true;
#endif
}

std::string read_stream(std::FILE* in) {
    if (!binary_input(in)) throw std::runtime_error("cannot read standard input");
    // A pipe has no length: read parts of one size, then join them, releasing each. A buffer
    // that grows would hold up to twice the text (a large board is 85 MB).
    constexpr std::size_t kPart = std::size_t{1} << 20;
    std::vector<std::string> parts;
    std::size_t total = 0;
    for (std::size_t n = kPart; n == kPart; total += n) {
        parts.emplace_back(kPart, '\0');
        n = std::fread(parts.back().data(), 1, kPart, in);  // less than asked: the end, or an error
        parts.back().resize(n);
    }
    if (std::ferror(in)) throw std::runtime_error("cannot read standard input");
    std::string text;
    text.reserve(total);
    for (auto& p : parts) {
        text += p;
        std::string().swap(p);
    }
    return text;
}

Board load_board(std::FILE* in, StageTimes* times, unsigned threads, Reads what) {
    StageTimer read(times, Stage::MapFile);
    std::string text = read_stream(in);
    read.stop();
    if (text.empty()) throw std::runtime_error("standard input: no board: the input is empty");
    Board b = read_board(text, times, threads, what);
    StageTimer release(times, Stage::MapFile);
    std::string().swap(text);
    return b;
}

}  // namespace hd
