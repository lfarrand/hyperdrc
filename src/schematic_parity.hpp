// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Schematic parity: the board's footprints against the schematic's netlist, as KiCad 10.0.9
// checks them (drc_test_provider_schematic_parity.cpp).

#include <cstddef>
#include <vector>

#include "hd/drc.hpp"

namespace hd {

// Adds the findings of the seven parity types to `out`, in KiCad's order. The board must be read
// with ReadFields::Yes. Returns the number of footprints with a symbol whose pads HyperDRC does
// not read: the nets of those are not checked.
std::size_t schematic_parity(const Board& board, const Netlist& netlist, std::vector<Violation>& out);

}  // namespace hd
