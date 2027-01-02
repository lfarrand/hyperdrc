// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The copper of a graphic (gr_* on the board, fp_* in a footprint) as KiCad's DRC sees it
// (EDA_SHAPE::makeEffectiveShapes in common/eda_shape.cpp, KiCad 10.0.9), held like a pad's
// copper: a union of parts, each a core and a radius.
//
//   line         a segment with half the stroke width as its radius
//   arc          an exact arc with that radius (a segment where KiCad reads a straight one)
//   circle       filled: a disc; stroked: a ring
//   rectangle    filled: a polygon; stroked: four segments, and arcs at rounded corners
//   polygon      filled: a polygon; stroked: a segment for each side
//   curve        a chain of segments through the points KiCad flattens the Bezier to
//
// KiCad flattens three things, and so does this file, point for point: Bezier curves and the
// rounded corners of a filled (or turned) rectangle, within the board's max error, and arcs in
// the outline of a polygon, within a fixed 1 um.

#include <optional>
#include <string_view>
#include <vector>

#include "hd/geometry.hpp"
#include "hd/pad.hpp"
#include "hd/polygon.hpp"

namespace hd {

inline constexpr double kDefaultMaxError = 5000;  // nm: KiCad's ARC_HIGH_DEF
inline constexpr double kOutlineArcError = 1000;  // nm: SHAPE_LINE_CHAIN's own, ARC_HIGH_DEF / 5

enum class GraphicShape { Line, Arc, Circle, Rect, Poly, Curve };

// SHAPE_LINE_CHAIN retains the arc behind a run of polygon chords. Its
// endpoints are vertices of the chain. Placement also turns its midpoint.
struct OutlineArc {
    std::size_t first, segments;
    Vec mid;
};

// A graphic's shape, in whole nm.
struct GraphicGeom {
    GraphicShape shape = GraphicShape::Line;
    // Line: its ends. Arc: start, mid, end. Circle: centre, a point on it. Rect: two opposite
    // corners. Poly: the outline, closed implicitly, its arcs already points. Curve: the four
    // control points.
    std::vector<Vec> pts;
    double width = 0;          // stroke
    double corner_radius = 0;  // Rect
    bool filled = false;       // solid or hatched: KiCad's DRC takes a hatched shape as solid
    bool locked = false, soldermask = false;
    std::optional<double> mask_margin = {};
    std::string_view style = "Solid", fill = "None";
    // The endpoint properties of a polygon are zero unless it was a footprint rectangle.
    Vec poly_start{}, poly_end{};
    // KiCad places the arc centre separately. Its start can be the last file point.
    std::optional<Vec> arc_centre = {};
    bool arc_reversed = false, legacy_arc = false;
    // A rotation tie can move the marker, or only the arc's copper.
    bool position_uncertain = false, arc_end_uncertain = false;
    bool outline_overflow = false;  // the mask union needs KiCad integer vertices
    std::vector<OutlineArc> outline_arcs;
};

// KiCad's IsStraightArc: an arc it reads as the segment from start to end.
bool is_straight_arc(Vec start, Vec mid, Vec end);

// Add an arc to a polygon outline as KiCad does (SHAPE_ARC::ConvertToPolyline): the ends on the
// arc, the points between them spread about it so the chords are within max_error of it.
void append_outline_arc(std::vector<Vec>& outline, Vec start, Vec mid, Vec end, double max_error = kOutlineArcError);
// Add a point, unless it is the last one again (SHAPE_LINE_CHAIN::Append).
void append_outline_point(std::vector<Vec>& outline, Vec p);

// The points KiCad draws a cubic Bezier through (BEZIER_POLY::GetPoly), the ends included.
std::vector<Vec> flatten_bezier(Vec start, Vec control1, Vec control2, Vec end, double max_error);

// The outline of a rectangle with rounded corners (ROUNDRECT::TransformToPolygon); empty for a
// rectangle of no width or height.
std::vector<Vec> round_rect_outline(Vec corner, Vec opposite, double radius, double max_error);

// CheckNetTies uses the corrected outlines for both grouping and finding
// the nearest edge. An empty result means that the outline is unsupported.
// Keep tied points when the order after simplification is unknown.
Polygon line_outline(const GraphicGeom& line, double max_error);
bool convex_outlines_meet(const Polygon& a, const Polygon& b);
std::vector<Vec> union_witnesses(const GraphicGeom& first, const GraphicGeom& second, Vec point,
                                 const Polygon& left, const Polygon& right);
std::vector<Vec> outline_witnesses(const std::vector<Vec>& ring, Vec point);

// Turn a graphic about the origin and move it, as KiCad places a footprint's graphics: every
// point rounded to whole nm. A rectangle not turned by a multiple of 90 degrees becomes a
// polygon.
void place_graphic(GraphicGeom& g, Vec at, double angle_deg);

// KiCad's position of a graphic (EDA_SHAPE::getPosition), where a disallow finding is marked.
Vec graphic_position(const GraphicGeom& g);

// PCB_SHAPE::GetConnectionPoints in KiCad 10.0.9, for the ratsnest.
std::vector<Vec> graphic_anchors(const GraphicGeom& g);

// Whether the copper depends on the board's max error.
bool uses_max_error(const GraphicGeom& g);

PadCopper build_graphic_copper(const GraphicGeom& g, double max_error = kDefaultMaxError);

}  // namespace hd
