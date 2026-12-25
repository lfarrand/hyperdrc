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
#include "text.hpp"
#include "utf8.hpp"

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
