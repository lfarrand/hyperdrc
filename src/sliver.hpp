// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <optional>

#include "hd/board.hpp"
#include "hd/polyset.hpp"

namespace hd {

// The line chain KiCad reads for an arc in a polygon. False outside its coordinate range.
bool append_polygon_arc(std::vector<Vec>& points, Vec start, Vec mid, Vec end);

// Join all nets on one layer for the copper sliver check. No value means
// the layer has copper that we cannot include in the union.
std::optional<PolySet> layer_copper(const Board& board, int layer, double max_error);

}  // namespace hd
