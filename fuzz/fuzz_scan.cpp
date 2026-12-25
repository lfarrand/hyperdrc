// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for the scan of a board file's structure and the parallel reader
// (docs/PLAN.md, item 5). fuzz_board never gets there: its inputs are far below the 4 MiB from
// which a file is read on several threads. Any bytes: the wide and the 8-byte masks are the
// scalar one's, the elements found in any number of chunks are those of the byte at a time
// scan, and the tree is the plain reader's.
//   build-fuzz/fuzz/fuzz_scan fuzz/corpus
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string_view>

#include "hd/sexpr.hpp"
#include "scan.hpp"
#include "scan_reference.hpp"
#include "sexpr_parallel.hpp"

namespace {
bool keep(std::string_view kw) { return kw.size() % 4 != 0; }
bool keep_nested(std::string_view, std::string_view kw, std::string_view) { return kw.size() % 3 != 0; }
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    for (std::size_t i = 0; i + hd::scan::kBlock <= size; i += 61) {
        const std::uint64_t want = hd::scan::mask_scalar(text.data() + i);
        if (hd::scan::mask_swar(text.data() + i) != want || hd::scan::mask_wide(text.data() + i) != want) std::abort();
    }
    const hd::test::Reference want = hd::test::reference_scan(text);
    for (unsigned chunks = 1; chunks <= 4; ++chunks) {
        const auto got = hd::scan::top_level(text, chunks);
        if (got ? !want.top || got->line != want.top->line || got->elements != want.top->elements : want.top && !want.quote_in_word) std::abort();
    }
    hd::ParseFilter f;
    f.top = keep;
    f.parents[0] = "footprint";
    f.parents[1] = "zone";
    f.nested = keep_nested;
    for (const hd::ParseFilter& filter : {hd::ParseFilter{}, f}) {
        const std::optional<hd::SNode> got = hd::parse_in_parallel(text, filter, 2, 3, nullptr);
        if (!got) continue;
        try {
            if (!hd::test::same_tree(*got, hd::parse_sexpr(text, filter))) std::abort();
        } catch (const hd::ParseError&) {
            std::abort();  // the plain reader refuses what the parallel one read
        }
    }
    return 0;
}
