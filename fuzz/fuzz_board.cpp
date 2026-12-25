// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness: any input must either be rejected with ParseError or read and checked
// without crashing, hanging or tripping the sanitizers. Half of the inputs are made by a change to
// a full S-expression (sexpr_mutator.hpp), the others by libFuzzer's own mutations.
//   cmake -S . -B build-fuzz -DHD_FUZZ=ON -DCMAKE_CXX_COMPILER=clang++ && cmake --build build-fuzz
//   build-fuzz/fuzz/fuzz_board fuzz/corpus
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/json.hpp"
#include "hd/length.hpp"
#include "hd/project.hpp"
#include "hd/sexpr.hpp"
#include "sexpr_mutator.hpp"

extern "C" std::size_t LLVMFuzzerMutate(std::uint8_t* data, std::size_t size, std::size_t max_size);

extern "C" std::size_t LLVMFuzzerCustomMutator(std::uint8_t* data, std::size_t size, std::size_t max_size, unsigned int seed) {
    if (seed % 2 == 0) {
        const std::string_view text(reinterpret_cast<const char*>(data), size);
        const std::string out = hd::fuzz::mutate_sexpr(text, max_size, seed / 2);
        if (!out.empty()) {
            std::copy(out.begin(), out.end(), data);
            return out.size();
        }
    }
    return LLVMFuzzerMutate(data, size, max_size);  // also for a project, which is JSON
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    std::string_view text(reinterpret_cast<const char*>(data), size);
    try {
        hd::Board b = hd::read_board(text);
        hd::DrcOptions o;
        o.threads = 1;
        hd::run_drc(b, hd::Rules{}, o);
        const auto c = hd::compute_connectivity(b);
        if (!c.graph.nodes.empty()) hd::net_length(b, c, {}, c.graph.nodes.front().net);
        if (b.pads.size() >= 2) hd::length_path(c.graph, 0, 1);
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
