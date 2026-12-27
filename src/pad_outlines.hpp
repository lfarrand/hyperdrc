// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <unordered_map>

#include "hd/connectivity.hpp"

namespace hd {

// PAD::buildEffectiveShape uses the project tolerance for the round corners
// left on a chamfered pad. Connectivity and clearance use the same chords.
// Other checks can still use the original pad geometry.
using PadOutlines = std::unordered_map<const PadCopper*, Polygon>;
PadOutlines pad_outlines(const Board& board, double max_error);
Connectivity compute_connectivity(const Board& b, bool propagate, bool track_links, const PadOutlines& outlines,
                                  bool track_vias = false, unsigned threads = 1);

}  // namespace hd
