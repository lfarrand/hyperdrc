// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The creepage engine (docs/PLAN.md, item 14): the shortest path along the board's insulating
// surface from one conductor to another, around the places the path can't go, with other
// conductors as free bridges. Exact, not a raster: a visibility graph searched with Dijkstra
// from the source and cut off at a limit. Lengths in nm.
//
// The surface is the board's two outer faces (front 0, back 1) joined by its walls: the board
// edge and the walls of cutouts, slots and unplated holes, each `thickness` high. On a face a
// path is straight segments that wrap round circular obstacles (holes, slot ends) along their
// arcs and turn at polygon corners. A wall is a developable band, so crossing one from the
// point at arclength s1 along its loop to the point at s2 costs exactly sqrt(ds^2 + T^2); where
// the path meets the wall is minimised numerically (convex for point and disc ends, to well
// under 1 nm). A conductor with pieces on both faces (a via, a plated hole) joins them: its
// group is one node, so changing face there is free.
//
// Straight edges, circles, and circular-arc boundary runs are exact. Overlapping obstacles
// block each other's interior vertices, arcs, and wall crossings, so a path cannot cut across
// an overlapping void. When an arc is supplied only as chords inside an obstacle, it can only
// shorten a path on a face; on a wall, chords outside an arc lengthen that wall by at most
// tan(a/2) / (a/2) for chord angle a.

#include <cstddef>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "hd/geometry.hpp"

namespace hd::creep {

// A copper arc track as KiCad's creepage check holds it (CU_SHAPE_ARC): the centre and radius
// (rounded to the nanometre), the angles it runs between in degrees (start <= end, increasing
// angle, KiCad's y-down frame), the track's two ends as drawn, and its width.
struct KicadArc {
    Vec c;
    double r = 0;
    double start = 0, end = 0;
    Vec p0, p1;
    double width = 0;
};

// A piece of conductor on one face: a capsule (every point within r of segment a-b; a == b is
// a disc) or, when `poly` is not empty, a filled polygon (its outline, any orientation; r is
// ignored). A `poly` of one or two points is not a shape and the piece is ignored.
//
// With `kicad_arc`, the piece is a copper arc track for KiCad's model, and it is reached only
// the way KiCad 10.0.9 reaches one (kicad_creep.hpp); a, b and r are then a capsule round the
// whole arc, for boxes and witnesses only.
struct Piece {
    Vec a, b;
    double r = 0;
    std::vector<Vec> poly;
    int face = 0;  // 0 front, 1 back; anything else is rejected
    bool kicad_arc = false;
    KicadArc arc{};
    // For KiCad's model: KiCad holds this capsule as a segment even when a == b (a track or a
    // stroke of no length), and connects that differently from a circle.
    bool stroke = false;
    // For KiCad's model: the parent item's GetBoundingBox(), which for a bored pad or via does
    // not include its bore (CREEPAGE_GRAPH::GeneratePaths parent-bbox filter).
    bool has_parent_box = false;
    BBox parent_box{};
};

// One piece of an exact closed boundary loop (outline or cutout): a straight segment from a
// to b, or a circular arc around c of radius r turning `turn` radians from `from` (positive
// counter-clockwise). Arc pieces must be split at cardinal angles (0, pi/2, pi, 3*pi/2) so
// each arc is monotone in x and y and spans at most a quarter turn.
struct BoundaryRun {
    bool arc = false;
    Vec a, b;
    Vec c;
    double r = 0;
    double from = 0, turn = 0;
};

// Somewhere the path can't go, through the whole board: a capsule (a round hole when a == b, a
// slot otherwise) or a polygon (a cutout, three points or more), or exact boundary runs (for
// curved cutouts in the physical model). Anything else (r <= 0, a polygon of fewer than three
// points and no runs) is ignored. Each has a wall.
struct Obstacle {
    Vec a, b;
    double r = 0;
    std::vector<Vec> poly;
    // A capsule's polygon in KiCad's board outline (kicad::cutout_polygon, hole_polygon), for
    // Surface::kicad only: a straight step is then tested against the wall as KiCad tests it,
    // its crossings against the true wall and its middle against this. KiCad has no polygon for a
    // round cutout with a radius below half its maximum error: then only the crossings count.
    std::vector<Vec> kicad_poly{};
    double kicad_error = 0;  // nm, KiCad's maximum error for that polygon. 0: tested exactly
    // When present, entry i marks the side from poly[i] to the next vertex
    // as a Bezier chord. KiCad uses these only for the midpoint test.
    std::vector<bool> beziers{};
    // Exact straight and cardinal-split arc pieces for a curved cutout in the physical model.
    // Ignored when Surface::kicad is true.
    std::vector<BoundaryRun> runs{};
};

struct Surface {
    std::vector<Vec> outline;            // the board's outline (inside is allowed); empty: unbounded
    // Exact straight and cardinal-split arc pieces for a curved board outline in the physical
    // model. When non-empty and `kicad` is false, this replaces `outline`.
    std::vector<BoundaryRun> outline_runs;
    std::vector<Obstacle> obstacles;
    double thickness = 0;                // the board's, for its walls (>= 0)
    std::vector<Piece> source, target;   // the two conductors
    std::vector<std::vector<Piece>> bridges;  // other conductors: crossing one costs nothing
    // Lines a path may not cross or touch, and may not bend round either (KiCad's creepage
    // check blocks paths at the centre lines of tracks on the layer, and only bends paths at
    // board edges and at the two nets' copper). With `kicad`, a step from one point of the
    // board's edge to another may cross them, as in KiCad. Leave empty for the physical surface.
    std::vector<std::pair<Vec, Vec>> barriers;
    // KiCad's model: conductors reach each other, and the edge's corners and round holes, only by
    // KiCad 10.0.9's candidate connections between their shapes (kicad_creep.hpp; segments,
    // circles and arc tracks), so overlapping or crossing copper is measured as KiCad measures
    // it, not as 0.
    bool kicad = false;
    std::vector<bool> outline_beziers{};  // as Obstacle::beziers, for outline
    // Physical model only, in nm. Cross narrower slots on a face. Retain
    // the actual walls for changes of face. Zero disables this rule.
    double min_groove_width = 0;
};

constexpr int kWall = -1;       // Step::face of a step across a wall
constexpr int kConductor = -2;  // Step::face of a step through a conductor: free, length 0

// One step of a path: a straight segment from `from` to `to`, or an arc along the circle
// (centre, radius) from `from` to `to` (radius > 0; the shorter way the path takes), on a face;
// or across a wall (face kWall) from `from` on one face's rim to `to` on the other's; or
// through a conductor (face kConductor, length 0) from where the path reaches it to where it
// leaves, so that a path is continuous.
struct Step {
    Vec from, to;
    bool arc = false;
    Vec centre;
    double radius = 0;
    double length = 0;
    int face = 0;
};

struct Result {
    bool found = false;                  // a path no longer than the limit exists
    double distance = std::numeric_limits<double>::infinity();
    std::vector<Step> path;              // from the source to the target
    // The pieces of the source and of the target the path starts and ends on (indices into
    // Surface::source and Surface::target; the lowest index when several are equally close).
    int source_piece = -1, target_piece = -1;
    bool grooves_unchecked = false;  // see Network::grooves_unchecked
};

// The shortest path from the source to the target no longer than `limit` (paths longer than
// the limit are not explored). Deterministic: equal inputs give equal results. Throws
// std::invalid_argument for a piece on a face other than 0 or 1, or a thickness that is
// negative or not a number.
Result shortest(const Surface& surface, double limit);

// Many searches on one surface: every conductor is a node, built once (with the largest limit
// any search will use); a search from one to another crosses the rest for free, exactly as
// shortest() with the others as bridges (or, asked to, ignores them). The surface's outline,
// obstacles, thickness and barriers are used; its own source, target and bridges are not.
class Network {
public:
    // `only`, when not empty: the only pairs that will be searched, all without bridges, so
    // links straight between other conductors are not made (searching any other pair, or
    // with bridges, throws std::logic_error).
    Network(const Surface& body, std::vector<std::vector<Piece>> conductors, double limit,
            std::vector<std::pair<std::size_t, std::size_t>> only = {});
    ~Network();
    Network(const Network&) = delete;
    Network& operator=(const Network&) = delete;
    // From conductor a to conductor b, no longer than `limit` (capped at the network's).
    // Result::source_piece and target_piece index conductors a and b. Without `bridges`, the
    // other conductors are neither crossed nor in the way, as in KiCad's model: exactly
    // shortest() with a and b alone.
    Result shortest(std::size_t a, std::size_t b, double limit, bool bridges = true) const;
    // From conductor a to each (conductor, limit) in one search: each answer is the one
    // shortest(a, b, limit, bridges) gives.
    std::vector<Result> shortest(std::size_t a, const std::vector<std::pair<std::size_t, double>>& targets, bool bridges = true) const;
    // KiCad's model: arc pieces within the limit of a curved board edge or hole on their face.
    // KiCad joins such an arc to that wall by connections HyperDRC doesn't reproduce (they
    // test the arc against its own end caps), so a path round the wall is not fully checked.
    std::size_t kicad_unreached() const;
    // At least one groove has a profile the physical model cannot evaluate.
    bool grooves_unchecked() const;
    // Physical model: overlapping curved or mixed obstacles on a two-sided board whose shared
    // wall seam is not merged into one loop (wall crossings through the overlap are blocked,
    // and the run is marked not fully checked).
    std::size_t overlap_walls_unchecked() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace hd::creep
