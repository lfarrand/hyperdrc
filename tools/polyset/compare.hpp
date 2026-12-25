// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Reads the cases that kicad_union.py writes and compares polygon sets.

#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>

#include "hd/polyset.hpp"

namespace hd::polyset {

struct Case {
    std::string name;
    std::size_t items = 0;
    PolySet input;
    PolySet kicad_union;     // BooleanAdd with an empty set: Clipper2 alone
    PolySet kicad_simplify;  // Simplify(): KiCad's collinear split, then Clipper2
};

// Throws std::runtime_error for a file that is not complete or not correct.
std::vector<Case> read_cases(std::istream& in);

// The same set with each ring started at its lowest point, and holes and regions sorted. Two sets
// with equal canonical forms have the same rings with the same points.
PolySet canonical(PolySet s);

// How a set differs from a reference, from the best agreement to the worst.
enum class Match { Identical, SameRings, Different };
Match match(const PolySet& a, const PolySet& b);

// The area that only one of the two sets covers, in nm^2. Clipper2 drops a triangle that is less
// than 2 nm wide, so this can be 0 for sets that differ: see max_shift().
double difference_area(const PolySet& a, const PolySet& b);

// The largest distance, in nm, from a point of one set that the other set does not have to the
// nearest edge of that other set. 0 when all of those points are on the edges of the other set.
// It is infinite when one set only is empty.
double max_shift(const PolySet& a, const PolySet& b);

// Points of `result` that are not points of `input`: Clipper2 calculated and rounded them.
std::size_t calculated_points(const PolySet& input, const PolySet& result);

// The same regions in a different, repeatable order.
PolySet shuffled(PolySet s, std::uint32_t seed);

}  // namespace hd::polyset
