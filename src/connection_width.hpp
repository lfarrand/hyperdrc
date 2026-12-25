// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include "hd/board.hpp"
#include "hd/polyset.hpp"

namespace hd {

struct Neck {
    Vec a, b;
};

// KiCad 10.0.9 POLYGON_TEST. Input is one outline from polyset::fracture.
// The limit is the rule minimum less the allowance for both sides.
std::vector<Neck> copper_necks(const polyset::Ring& ring, double limit);

polyset::Ring track_outline(const Track& t);
polyset::Ring via_outline(const Via& v);
std::vector<polyset::Ring> pad_outlines(const Pad& pad, int layer, double error);
std::vector<polyset::Ring> custom_outlines(const PadCopper& c, Vec at, double angle, double error, bool outside);
polyset::Ring copper_ring(const std::vector<Vec>& points);

}  // namespace hd
