// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include "hd/graphic.hpp"

namespace hd {

// KiCad uses the first vertex of a closed polygon for its position.
// Keep track of an arc at that vertex while adding points to the outline.
struct GraphicOutline {
    std::vector<Vec> points;
    std::vector<OutlineArc> arcs;
    bool starts_with_arc = false;
    bool overflow = false;

    void arc(Vec start, Vec mid, Vec end, double error = kOutlineArcError);
};

// Keep the corner arcs for the stroke of an unfilled rounded rectangle.
GraphicOutline rect_chain(Vec corner, Vec opposite, double radius, double max_error);

}  // namespace hd
