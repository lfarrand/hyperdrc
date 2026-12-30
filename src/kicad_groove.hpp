// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's creepage graph with a minimum groove width (CREEPAGE_GRAPH with m_minGrooveWidth
// more than 0, pcbnew/drc/drc_creepage_utils.cpp), for --creepage-kicad-groove (docs/PLAN.md, item
// 98). A step may go straight across a groove no wider than that value, and a path that follows a
// round wall leaves it before the end and goes straight.
//
// The engine of creepage.hpp does not do this: it removes steps that cannot be part of a shortest
// path, and that is not correct here. KiCad's shortened wall steps meet in shared points, so a
// step can depend on points that are not on the path. This graph thus has every step that KiCad
// makes between the shapes of the board's edge. It is used only when the width is more than 0.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "hd/creepage.hpp"
#include "kicad_creep.hpp"

namespace hd::creep::kicad {

// One item of the board's edge as KiCad holds it: a graphic on Edge.Cuts, or a part of the wall of
// an unplated hole. Coordinates are whole nanometres.
struct EdgeItem {
    enum class Kind { Segment, Polygon, Circle, Arc };
    Kind kind = Kind::Segment;
    std::vector<Vec> points;                 // Segment: its ends. Polygon (a rectangle too): its corners
    std::vector<std::pair<Vec, Vec>> sides;  // the straight sides, in the order KiCad tests them
    Circle circle;
    KicadArc arc;  // from edge_arc
    double width = 0;  // the line width: KiCad's box of the item includes it
};

// A closed line of the board's outline polygon. A point is on the board if it is in an outer loop
// and in none of that loop's holes.
struct EdgeLoop {
    std::vector<Vec> poly;
    bool outer = false;
    int owner = -1;  // a hole: the index of the outer loop it is in, or -1 for a hole through all of them
};

struct GrooveBoard {
    std::vector<EdgeItem> items;
    std::vector<EdgeLoop> loops;
    double max_error = kMaxError;  // the project's, nm
    double width = 0;              // the minimum groove width, nm (more than 0)
    double max_weight = 0;         // the largest creepage that any rule asks for
};

// The steps between the shapes of the board's edge, made one time for all layers and nets.
class GrooveEdge {
public:
    explicit GrooveEdge(GrooveBoard board);
    ~GrooveEdge();
    GrooveEdge(const GrooveEdge&) = delete;
    GrooveEdge& operator=(const GrooveEdge&) = delete;

    // PATH_CONNECTION::isValid without its test of the tracks: does the step cross only grooves
    // that are narrow enough, and is its middle on the board? Exposed for tests.
    bool allows(Vec a1, Vec a2) const;
    bool on_board(Vec p, double tolerance) const;

    struct Impl;
    const Impl& impl() const { return *impl_; }

private:
    std::unique_ptr<Impl> impl_;
};

// The searches on one copper layer.
class GrooveNetwork {
public:
    // `barriers`: the centre lines of the layer's straight tracks. `limit`: the largest target of a
    // search. `one_target`: a rule has a condition, and KiCad then makes every graph with the limit,
    // not with the target of the pair.
    GrooveNetwork(std::shared_ptr<const GrooveEdge> edge, std::vector<std::pair<Vec, Vec>> barriers,
                  std::vector<std::vector<Piece>> conductors, double limit, bool one_target);
    ~GrooveNetwork();
    GrooveNetwork(const GrooveNetwork&) = delete;
    GrooveNetwork& operator=(const GrooveNetwork&) = delete;

    // KiCad's distance from conductor a to conductor b, no longer than `target`.
    Result shortest(std::size_t a, std::size_t b, double target);

    // Copper arcs near a round wall: see creep::Network::kicad_unreached.
    std::size_t unreached() const;
    // Searches for which KiCad's Linux and macOS builds do not agree (GrooveSquare). The shorter
    // distance is the answer.
    std::size_t unsettled() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace hd::creep::kicad
