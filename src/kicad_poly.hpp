// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: the polygons KiCad 10.0.9 makes from round shapes (libs/kimath
// convert_basic_shapes_to_polygon.cpp, EDA_SHAPE::TransformShapeToPolygon and
// PAD::TransformShapeToPolygon), ported step by step, and the union of such polygons. KiCad's
// padstack and net-tie checks work on these polygons and not on the exact shapes, so the
// checks here do too (padstack.hpp). Coordinates are whole nanometres.

#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

#include "hd/geometry.hpp"
#include "hd/pad.hpp"

namespace hd::kicad_poly {

// One closed ring of a polygon. Rings of one `group` are combined first (a point is in the
// group when the winding number of its rings there is not 0); the union is of all groups.
struct Ring {
    std::vector<Vec> pts;
    bool hole = false;   // turns the other way: it takes copper away from a ring around it
    int group = 0;       // 0 or 1
    bool raw = false;    // an offset path as it was drawn: its area is where its own winding
                         // number is above 0, and counts as one ring in the group
};
using Rings = std::vector<Ring>;

// Where the polygon's error is: inside the shape (its corners are on the shape's edge) or
// outside it (its sides touch the edge). KiCad's ERROR_INSIDE and ERROR_OUTSIDE.
enum class Error { Inside, Outside };

// The largest size or coordinate these functions take, in nm (1 m; KiCad's own limit is
// 2.1 m). Callers check it: `fits` for points.
inline constexpr double kReach = 1e9;
inline bool fits(Vec p) { return std::abs(p.x) <= kReach && std::abs(p.y) <= kReach; }

// GetArcToSegmentCount: how many segments an arc of `degrees` needs.
int segment_count(double radius, double max_error, double degrees = 360);

// TransformCircleToPolygon, TransformOvalToPolygon (a segment a-b with round ends; the result
// is convex) and TransformArcToPolygon.
std::vector<Vec> circle(Vec centre, double radius, double max_error, Error error, int min_segments = 0);
std::vector<Vec> oval(Vec a, Vec b, double width, double max_error, Error error, int min_segments = 0);
std::vector<Vec> arc(Vec start, Vec mid, Vec end, double width, double max_error, Error error);

// A pad's shape on one layer (PAD::TransformShapeToPolygon with no clearance and the error
// inside), at board position `pos`, turned by `angle_deg`. A custom pad's anchor is group 0
// and its primitives group 1.
Rings pad(const PadGeom& g, Vec pos, double angle_deg, double max_error);

// EDA_SHAPE::SetArcOrSegment: the arc KiCad makes from a file's three points. False: it is a
// straight line. KiCad takes the middle point as half way along the arc. Where the point is too
// far from there, KiCad draws the other part of the circle, and so do we.
bool shape_arc(Vec start, Vec& mid, Vec end);

// The same arc as KiCad's bounding box and hit test have it: from its ends and its centre, without
// the middle point (which shape_arc can leave a little outside of the arc).
Arc ends_arc(Vec start, Vec mid, Vec end);

// SHAPE_LINE_CHAIN::Append( SHAPE_ARC ): the corners KiCad gives to an arc in a polygon's
// outline, its ends included. (Here the middle point can be anywhere on the arc.)
void append_arc(std::vector<Vec>& out, Vec start, Vec mid, Vec end);

// The path of a filled polygon grown by `amount` with round corners (SHAPE_POLY_SET::Inflate,
// Clipper2's ClipperOffset): a Ring with `raw` set. It crosses itself at inside corners.
std::vector<Vec> grown(std::vector<Vec> pts, double amount, double max_error);

// Appends one graphic (EDA_SHAPE::TransformShapeToPolygon) to `out`.
void graphic(const PadPrimitive& p, double max_error, Error error, int group, Rings& out);

// The area rings enclose, as a set of trapezoids between horizontal lines.
class Region {
public:
    struct Cell {
        double y0, y1;          // y0 < y1
        double l0, r0, l1, r1;  // left and right at y0 and at y1
        int slab;               // cells of one slab share y0 and y1; slabs go up in y
        int component;
        int left, right;        // which of the rings' sides these are (counted by the region)
    };

    // Computes the union. When the work is more than `limit` steps, complete() is false and
    // the region is empty: the caller must report that it did not do its check.
    explicit Region(const Rings& rings, std::size_t limit = kDefaultLimit);
    static constexpr std::size_t kDefaultLimit = 50'000'000;

    bool complete() const { return complete_; }
    // How many separate polygons the union has (KiCad's OutlineCount). Parts that only touch
    // at a point are separate, except an island inscribed in a hole (collapse_inscribed).
    int components() const { return components_; }
    const std::vector<Cell>& cells() const { return cells_; }

    // One component with its holes filled: what KiCad gets from only its outer outline.
    std::vector<Cell> outline(int component) const;

    // The sides of the union's polygons and of their holes (CIterateSegmentsWithHoles). A side
    // of a ring that goes in and out of the other rings gives one side for each part.
    std::vector<std::pair<Vec, Vec>> sides() const;

    // The cuts that SHAPE_POLY_SET::Fracture makes to join each hole to its polygon: a level line
    // from the hole's leftmost corner to the nearest side on its left, in whole nm.
    std::vector<std::pair<Vec, Vec>> cuts() const;

private:
    // The space between one component's cells in a slab, and the set of joined spaces it is in.
    struct Gap {
        double l0, r0, l1, r1;
        int set;  // 0: joined to the outside
    };
    // The cells of one component, and for each of its slabs the gaps from left to right.
    std::vector<Cell> cells_of(int component, std::vector<std::vector<Gap>>& gaps) const;
    bool collapse_inscribed(std::size_t remaining);

    std::vector<Cell> cells_;
    int components_ = 0;
    int slabs_ = 0;
    bool complete_ = true;
};

// KiCad's Simplify, keeping only outer rings in Clipper order. Inputs must fit kReach.
std::vector<Polygon> tie_outlines(const Rings& rings);
// The first nearest point on an outer ring, to whole nm.
Vec nearest_on_outline(const Polygon& outline, Vec p);

// Whether p (whole nm) is in the area of the rings or on an edge, in KiCad's integer
// arithmetic: a point less than a nanometre from a sloping edge can count as on it.
bool contains(const Rings& rings, Vec p);

// KiCad's annular width of a pad that isn't simple (getPadAnnulusPts): the least difference
// between the hole's radius and the distance of a side of the copper from the hole's middle line
// a-b, in KiCad's integer arithmetic (SHAPE_POLY_SET::NearestPoints(SHAPE_SEGMENT*)). For a hole
// all in the copper it is the narrowest ring. A hole that comes out of the copper can have a
// large width too. Copper with a hole of its own (only a custom pad has that) has one more side:
// the cut that joins the hole to the outline. Nothing when the region has too much work.
std::optional<double> annulus(const Rings& copper, Vec a, Vec b, double radius);

// The same from explicit board-coordinate outline edges (rounded to whole nm).
double annulus_edges(const std::vector<std::pair<Vec, Vec>>& edges, Vec a, Vec b, double radius);

// Twice the area of a ring, with its sign.
double doubled_area(const std::vector<Vec>& ring);

// Whether KiCad's BooleanSubtract leaves something of `ring` (corners in whole nm) when it takes
// the convex ring `hull` away. Clipper compares the sides at the height of each corner, in whole
// nm: where no side of the ring is outside there, nothing is left. A rest of less than 1 nm can
// also become nothing when Clipper rounds its corners: Unsure.
enum class Rest { Nothing, Some, Unsure };
Rest rest_outside(const std::vector<Vec>& ring, const std::vector<Vec>& hull);

}  // namespace hd::kicad_poly
