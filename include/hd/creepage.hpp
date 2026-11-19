// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The creepage engine (docs/PLAN.md, item 14): the shortest path along an insulating surface
// from one conductor to another, around the places the path can't go, with other conductors
// as free bridges. Exact, not a raster: a tangent visibility graph whose atoms are points and
// circles, searched with Dijkstra from the source and cut off at a limit. Lengths in nm.
//
// This first slice is one flat sheet (one face of the board). Paths along it are straight
// segments, which may wrap round circular obstacles (holes, slot ends) along their arcs and
// turn at polygon corners. Straight edges and circles are exact; an arc that isn't a whole
// circle must be given as chords inside the obstacle (the caller's job), which can only
// shorten a path. Overlapping obstacles are not merged: a path may follow a circle's boundary
// through another obstacle, which again can only shorten it. So the engine can report a
// distance too short (a false finding), never one too long (a missed finding).

#include <cstddef>
#include <limits>
#include <string>
#include <vector>

#include "hd/geometry.hpp"

namespace hd::creep {

// A piece of conductor: a capsule (every point within r of segment a-b; a == b is a disc) or,
// when `poly` is not empty, a filled polygon (its outline, any orientation; r is ignored). A
// `poly` of one or two points is not a shape and the piece is ignored.
struct Piece {
    Vec a, b;
    double r = 0;
    std::vector<Vec> poly;
};

// Somewhere the path can't go: a capsule (a round hole when a == b, a slot otherwise) or a
// polygon (a cutout, three points or more). Anything else (r <= 0, a polygon of fewer than
// three points) is ignored.
struct Obstacle {
    Vec a, b;
    double r = 0;
    std::vector<Vec> poly;
};

struct Sheet {
    std::vector<Vec> outline;            // the board's outline (inside is allowed); empty: unbounded
    std::vector<Obstacle> obstacles;
    std::vector<Piece> source, target;   // the two conductors
    std::vector<std::vector<Piece>> bridges;  // other conductors: crossing one costs nothing
};

// One step of a path: a straight segment from `from` to `to`, or an arc along the circle
// (centre, radius) from `from` to `to` (radius > 0; the shorter way the path takes).
struct Step {
    Vec from, to;
    bool arc = false;
    Vec centre;
    double radius = 0;
    double length = 0;
};

struct Result {
    bool found = false;                  // a path no longer than the limit exists
    double distance = std::numeric_limits<double>::infinity();
    std::vector<Step> path;              // from the source to the target
};

// The shortest path from the source to the target no longer than `limit` (paths longer than
// the limit are not explored). Deterministic: equal inputs give equal results.
Result shortest(const Sheet& sheet, double limit);

}  // namespace hd::creep
