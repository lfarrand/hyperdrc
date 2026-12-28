// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <cstdlib>
#include "edit_sequence.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0) return 0;
    const unsigned mode = data[0] % 4u;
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
    } else if (mode == 2) {
        hd::test::ZoneEditSequence seq;
        for (std::size_t i = 1; i < size && i < 65; ++i) {
            auto text = seq.change(data[i]);
            if (!seq.compare(text, seq.session.read(text))) std::abort();
        }
    } else {
        hd::test::CreepEditSequence seq((data[0] & 4u) != 0, (data[0] & 8u) != 0);
        if (data[0] & 16u) {
            seq.rules.min_groove_width = 1500000;
            seq.options.creepage_kicad_groove = seq.options.creepage_kicad;
        }
        for (std::size_t i = 1; i < size && i <= 48; ++i) {
            auto text = seq.change(data[i]);
            if (!seq.compare(text, seq.session.read(text))) std::abort();
        }
    }
    return 0;
}
