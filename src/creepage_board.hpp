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
#include "kicad_groove.hpp"
#include "hd/drc.hpp"

namespace hd {

constexpr double kChordError = 100;  // nm: how far a chord may stray from its arc

struct CreepBody {
    // Even depths enclose board material. Every outline has the same index in these lists.
    std::vector<std::vector<Vec>> outlines;
    std::vector<std::size_t> outline_depth;
    std::vector<std::vector<bool>> outline_beziers;
    std::vector<std::vector<creep::BoundaryRun>> outline_runs;
    // Each outline owns its direct cutouts and unplated drills. The last list
    // holds drills outside all outlines and on boards without an outline.
    std::vector<std::vector<creep::Obstacle>> holes{1};

    void add_outline(std::vector<Vec> poly, std::size_t depth, std::vector<bool> beziers = {},
                     std::vector<creep::BoundaryRun> runs = {});
    // Outline pieces that didn't join up into loops (an open outline): the body is then
    // unbounded, which can only shorten paths.
    int open_pieces = 0;
    bool wide_join = false;  // Silk joined a gap larger than the creepage tolerance.
    std::string groove_unchecked;  // physical model, reason if a profile cannot be measured
    // Outline loops that cross or touch an outer board outline (malformed outline).
    int malformed_outlines = 0;
    // With `kicad_loops`: the outlines and the holes as KiCad's outline polygon has them.
    std::vector<creep::kicad::EdgeLoop> kicad_loops;
};

struct BodyOptions {
    bool kicad_loops = false;
    bool physical_grooves = false;
    bool silk = false;  // Use the board polygon's chord error on both sides of the edge.
};

CreepBody creep_body(const Board& b, double max_error, BodyOptions options = {});

// Join overlapping polygonal cutouts for the physical model. Return the
// number of groups that cannot be represented by simple obstacles.
std::size_t merge_physical_cutouts(CreepBody& body);

// The board's edge for KiCad's model with a minimum groove width: the items in KiCad's order
// (CollectBoardEdges) and the loops of `body`, which it takes.
creep::kicad::GrooveBoard groove_board(const Board& b, CreepBody& body, double max_error, double width, double max_weight);

// Index of the innermost outline around p, or body.outlines.size() outside all boards.
std::size_t outline_around(const CreepBody& body, Vec p);

// KiCad keeps each copper arc as one shape, including the rim of a circle.
creep::Piece kicad_arc_piece(const Board& b, ItemRef ref, const CoreShape& s);

// Copper as engine pieces on `face`: a point or segment core with its radius is a capsule, an
// arc a run of capsules over its chords (grown by their sagitta), a polygon one piece per
// ring plus capsules along its edges when it has a radius.
void add_pieces(const CoreShape& s, int face, std::vector<creep::Piece>& out);

}  // namespace hd
