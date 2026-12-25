// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include "hd/connectivity.hpp"

namespace hd {

struct Spokes {
    int count = 0;
    int ignored = 0;
    Vec pos;
    bool unchecked = false;
};

// Test the stored fill at half the thermal gap. The spoke width is a refill setting.
Spokes count_spokes(const Board& b, const CopperGraph& graph, std::size_t pad, const Zone& zone,
                    const std::vector<IslandState>& states, int layer, double gap, double minimum, double error);

}  // namespace hd
