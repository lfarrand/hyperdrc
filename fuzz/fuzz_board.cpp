// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness: any input must either be rejected with ParseError or read and checked
// without crashing, hanging or tripping the sanitizers. Half of the inputs are made by a change to
// a full S-expression (sexpr_mutator.hpp), the others by libFuzzer's own mutations. One check
// alone, on the board read for that check only, must give the findings that the full run has of
// its type.
//   cmake -S . -B build-fuzz -DHD_FUZZ=ON -DCMAKE_CXX_COMPILER=clang++ && cmake --build build-fuzz
//   build-fuzz/fuzz/fuzz_board fuzz/corpus
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "hd/board.hpp"
#include "hd/checks.hpp"
#include "hd/drc.hpp"
#include "hd/json.hpp"
#include "hd/length.hpp"
#include "hd/project.hpp"
#include "hd/report.hpp"
#include "hd/sexpr.hpp"
#include "text.hpp"
#include "utf8.hpp"

#include "sexpr_mutator.hpp"
#include "text_vars.hpp"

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
    // Exercise the glyph decoder and markup even when a mutation breaks
    // the surrounding board syntax. The reader validates UTF-8 first.
    if (size && size <= 512 && hd::valid_utf8(text)) {
        hd::Text label;
        label.width = label.height = 1000000;
        label.thickness = 125000;
        label.italic = data[0] & 1;
        label.mirrored = data[0] & 2;
        hd::TextLayout layout;
        layout.angle = data[0];
        hd::stroke_text(label, text, layout);
    }
    bool good = false;  // the whole board was read
    try {
        hd::Board b = hd::read_board(text);
        good = true;
        // Use the same input to mutate both saved values and references
        // to them. Rule expansion still sees the saved board properties.
        if (!b.cached_properties.empty()) hd::expand_rule_variables(text, b, hd::Rules{});
        hd::DrcOptions o;
        o.threads = 1;
        hd::Rules r;
        r.severities["track_not_centered_on_via"] = "error";  // off by default
        const hd::DrcResult full = hd::run_drc(b, r, o);
        const hd::Check& c = hd::all_checks()[size % hd::all_checks().size()];
        o.checks = hd::CheckSet::none();
        o.checks.add(c.type);
        const hd::Board part = hd::read_board(text, nullptr, 0, c.reads);
        std::vector<std::string> want, got;
        for (const auto& v : full.violations)
            if (std::string_view(v.type) == c.type) want.push_back(hd::describe(b, v));
        for (const auto& v : hd::run_drc(part, r, o).violations) got.push_back(hd::describe(part, v));
        if (got != want) std::abort();
        const auto conn = hd::compute_connectivity(b);
        if (!conn.graph.nodes.empty()) hd::net_length(b, conn, {}, conn.graph.nodes.front().net);
        if (b.pads.size() >= 2) hd::length_path(conn.graph, 0, 1);
    } catch (const hd::ParseError&) {
        if (good) std::abort();  // a part of a good board is good
    }
    try {
        hd::Rules r;
        std::vector<std::string> notes;
        hd::apply_project(hd::parse_json(text), r, notes);
        for (const auto& assignment : r.assignments)
            r.via_drill_for(assignment.first, false);
    } catch (const hd::JsonError&) {
    }
    return 0;
}
