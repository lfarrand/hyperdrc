// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: the board as the creepage engine sees it (docs/PLAN.md, item 15). The body is the
// board outline (Edge.Cuts loops) less its cutouts and unplated holes; copper becomes engine
// pieces. Curves are chorded on the side that can only shorten a path: outline arcs so the
// body grows, copper arcs so the conductor grows (each by at most kChordError).
#include <string>
#include <vector>

#include "core_shape.hpp"
#include "hd/board.hpp"
#include "hd/creepage.hpp"
#include "hd/drc.hpp"
#include "kicad_groove.hpp"

namespace hd {

constexpr double kChordError = 100;  // nm: how far a chord may stray from its arc

struct CreepBody {
    // Closed outline loops that aren't inside another (the board, or several boards on one
    // panel), each a polygon whose arcs are chorded outside the board.
    std::vector<std::vector<Vec>> outlines;
    // Exact cardinal-split boundary runs for each outline (same size as `outlines`; empty entry
    // when the outline has no arcs), used by the physical model.
    std::vector<std::vector<creep::BoundaryRun>> outline_runs;
    // Holes through the board: Edge.Cuts loops inside an outline (polygons chorded inside the
    // cutout, with exact `runs` when curved, or round holes), and unplated holes and slots.
    std::vector<creep::Obstacle> holes;
    // Outline pieces that didn't join up into loops (an open outline): the body is then
    // unbounded, which can only shorten paths.
    int open_pieces = 0;
    std::string groove_unchecked;  // physical model, reason if a profile cannot be measured
    // Outline loops that cross or touch an outer board outline (malformed outline).
    int malformed_outlines = 0;
    // With `kicad_loops`: the outlines and the holes as KiCad's outline polygon has them.
    std::vector<creep::kicad::EdgeLoop> kicad_loops;
};

CreepBody creep_body(const Board& b, double max_error, bool kicad_loops = false, bool physical_grooves = false);

// Join overlapping polygonal cutouts for the physical model. Return the
// number of groups that cannot be represented by simple obstacles.
std::size_t merge_physical_cutouts(CreepBody& body);

// The board's edge for KiCad's model with a minimum groove width: the items in KiCad's order
// (CollectBoardEdges) and the loops of `body`, which it takes.
creep::kicad::GrooveBoard groove_board(const Board& b, CreepBody& body, double max_error, double width, double max_weight);

// The outline in `body` around point p (the first containing it), or null.
const std::vector<Vec>* outline_around(const CreepBody& body, Vec p);

// KiCad keeps each copper arc as one shape, including the rim of a circle.
creep::Piece kicad_arc_piece(const Board& b, ItemRef ref, const CoreShape& s);

// Copper as engine pieces on `face`: a point or segment core with its radius is a capsule, an
// arc a run of capsules over its chords (grown by their sagitta), a polygon one piece per
// ring plus capsules along its edges when it has a radius.
void add_pieces(const CoreShape& s, int face, std::vector<creep::Piece>& out);

}  // namespace hd
