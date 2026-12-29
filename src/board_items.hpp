// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <functional>

#include "hd/board.hpp"

namespace hd {

// Placed text and drawings can outlive their optional parent in an edited
// Board. Keep their geometry, but never inherit data from a missing parent.
inline const Footprint* parent_footprint(const Board& board, int index) {
    if (index < 0 || static_cast<std::size_t>(index) >= board.footprints.size()) return nullptr;
    return &board.footprints[static_cast<std::size_t>(index)];
}

// Visit each placed line during mask expansion without retaining a second geometry tree.
void visit_deferred_lines(const CopperGraphic& group, const std::function<void(const CopperGraphic&)>& visit);

}  // namespace hd
