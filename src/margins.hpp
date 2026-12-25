// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: how far each item's box is grown for the broad phase.
//
// The broad phase tests two shapes only when their grown boxes meet, so it may miss no pair
// that a rule can report. With d(a, b) the most any rule can require between a and b, that
// holds when
//
//     m(a) + m(b) >= d(a, b)        for every a and b that are tested against each other.
//
// It isn't needed that both margins are d/2. Each requirement is shared out by itself, and an
// item's margin is the largest of its shares, so the sum holds for each requirement and
// therefore for the largest:
//
// - Clearance from the board and net classes is max(u(a), u(b)), u(x) being item x's own. Each
//   item gets u(x) - f, with f half of the least u of any item. As u(x) >= 2f, every item gets
//   at least f, and u(a) + u(b) - 2f >= max(u(a), u(b)).
// - Hole clearance is one number h for the whole board. The hole gets all of it, the copper
//   none: a hole lies inside its pad, whose box is about as large anyway.
// - Hole to hole is one number too, and each hole gets half.
// - Copper to edge clearance: the outline gets the largest any rule asks, the copper none.
//   The outline is few shapes.
// - A custom rule with distance d matches a pair only with one item on its A side and the other
//   on its B side (ConstraintResolver::reaches). So it is enough that every item of both sides
//   gets d/2, or that every item of one side gets d less what all the others have in any case.
//   Whichever grows the boxes least is taken: a rule "8 mm from HV to anything" then widens the
//   HV items only.
// - A pad's own clearance (or its footprint's) replaces the rules for every pair the pad is in,
//   so the pad gets all of it, less what all the others have (pad_copper, pad_hole).

#include <vector>

#include "hd/constraints.hpp"
#include "hd/dru.hpp"
#include "hd/rules.hpp"

namespace hd {

struct MarginItems {
    const std::vector<RuleItem>& items;
    std::vector<double> clearance;      // per item: the board's or its net class's, nm
    std::vector<std::size_t> copper;    // per item: its copper shapes and zone fills
    std::vector<std::size_t> holes;     // per item: its hole shapes
};

struct Margins {
    std::vector<double> copper;  // per item: its copper shapes, and a zone's fills
    std::vector<double> hole;    // per item: its hole shapes
    double edge = 0;             // the board outline's pieces
    double copper_rest = 0;      // what every copper shape has at least
    double hole_rest = 0;        // what every hole has at least

    // For a pad with a clearance of its own, and for its hole.
    double pad_copper(std::size_t item, double own) const;
    double pad_hole(std::size_t item, double own) const;
};

Margins item_margins(const Rules& rules, const ConstraintResolver& resolver, const MarginItems& in);

}  // namespace hd
