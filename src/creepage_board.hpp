// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: the board as the creepage engine sees it (docs/PLAN.md, item 15). The body is the
// board outline (Edge.Cuts loops) less its cutouts and unplated holes; copper becomes engine
// pieces. Curves are chorded on the side that can only shorten a path: outline arcs so the
// body grows, copper arcs so the conductor grows (each by at most kChordError).
#include <vector>

#include "core_shape.hpp"
#include "hd/board.hpp"
#include "hd/creepage.hpp"

namespace hd {

constexpr double kChordError = 100;  // nm: how far a chord may stray from its arc

struct CreepBody {
    // Closed outline loops that aren't inside another (the board, or several boards on one
    // panel), each a polygon whose arcs are chorded outside the board.
    std::vector<std::vector<Vec>> outlines;
    // Per outline, which edges are Bezier chords (empty for an ordinary loop).
    std::vector<std::vector<bool>> outline_beziers;
    // Holes through the board: Edge.Cuts loops inside an outline (polygons chorded inside the
    // cutout, or round holes), and unplated holes and slots.
    std::vector<creep::Obstacle> holes;
    // Outline pieces that didn't join up into loops (an open outline): the body is then
    // unbounded, which can only shorten paths.
    int open_pieces = 0;
};

CreepBody creep_body(const Board& b, double max_error);

// The outline in `body` around point p (the first containing it), or null.
const std::vector<Vec>* outline_around(const CreepBody& body, Vec p);

// Copper as engine pieces on `face`: a point or segment core with its radius is a capsule, an
// arc a run of capsules over its chords (grown by their sagitta), a polygon one piece per
// ring plus capsules along its edges when it has a radius.
void add_pieces(const CoreShape& s, int face, std::vector<creep::Piece>& out);

}  // namespace hd
