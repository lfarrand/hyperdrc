// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <cstdlib>
#include "edit_sequence.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0) return 0;
    const unsigned mode = data[0] % 3u;
    if (mode == 0) {
        hd::test::EditSequence seq;
        for (std::size_t i = 1; i < size && i < 65; ++i) {
            auto text = seq.change(data[i]);
            if (!seq.compare(text, seq.session.read(text))) std::abort();
        }
    } else if (mode == 1) {
        hd::test::ReachFuzzSequence seq;
        for (std::size_t i = 1; i < size && i < 33; ++i) {
            auto text = seq.change(data[i]);
            if (!seq.compare(text, seq.session.read(text))) std::abort();
        }
    } else {
        hd::test::ZoneEditSequence seq;
        for (std::size_t i = 1; i < size && i < 65; ++i) {
            auto text = seq.change(data[i]);
            if (!seq.compare(text, seq.session.read(text))) std::abort();
        }
    }
    return 0;
}
