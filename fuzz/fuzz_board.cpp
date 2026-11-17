// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness: any input must either be rejected with ParseError or read and checked
// without crashing, hanging or tripping the sanitizers.
//   cmake -S . -B build-fuzz -DHD_FUZZ=ON -DCMAKE_CXX_COMPILER=clang++ && cmake --build build-fuzz
//   build-fuzz/fuzz/fuzz_board fuzz/corpus
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/json.hpp"
#include "hd/project.hpp"
#include "hd/sexpr.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    std::string_view text(reinterpret_cast<const char*>(data), size);
    try {
        hd::Board b = hd::read_board(text);
        hd::DrcOptions o;
        o.threads = 1;
        hd::run_drc(b, hd::Rules{}, o);
    } catch (const hd::ParseError&) {
    }
    try {
        hd::Rules r;
        std::vector<std::string> notes;
        hd::apply_project(hd::parse_json(text), r, notes);
    } catch (const hd::JsonError&) {
    }
    return 0;
}
