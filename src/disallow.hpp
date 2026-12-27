// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include "hd/board.hpp"
#include "hd/dru.hpp"

namespace hd::disallow {

// The disallow flag of a via's kind. KiCad has no file token for buried vias: a blind or
// buried one is blind when exactly one end is an outer layer, buried when neither is, and
// a through via (for these rules) when both are.
inline std::uint32_t via_kind(const Board& board, const Via& v) {
    if (v.micro || v.type == ViaType::Micro) return kMicroVias;
    if (v.type == ViaType::Through) return kThroughVias;
    const int last = static_cast<int>(board.copper_layers.size()) - 1;
    const bool a = v.layer_from == 0 || v.layer_from == last, b = v.layer_to == 0 || v.layer_to == last;
    if (a != b) return kBlindVias;
    return a ? kThroughVias : kBuriedVias;
}

}  // namespace hd::disallow
