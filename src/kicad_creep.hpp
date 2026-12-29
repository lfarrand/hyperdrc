// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's creepage connections from a copper shape (a segment, a circle or an arc track)
// to another, or to a round hole or a corner of the board's edge
// (pcbnew/drc/drc_creepage_utils.cpp, the CU_SHAPE_*::Paths functions), reproduced as KiCad
// computes them, for --creepage-kicad (docs/PLAN.md, item 15). They are not the surface
// distance: KiCad tests an arc's ring and its two end caps separately and keeps one candidate,
// so it can miss a nearer point or measure from the wrong side. Positions are rounded to the
// nanometre where KiCad keeps integer coordinates.
#pragma once

#include <vector>

#include "hd/creepage.hpp"
#include "hd/geometry.hpp"

namespace hd::creep::kicad {

// CU_SHAPE_SEGMENT: a straight piece of copper of a width (0 for a polygon's edge).
struct Segment {
    Vec a, b;
    double width = 0;
};

// CU_SHAPE_CIRCLE.
struct Circle {
    Vec c;
    double r = 0;
};

// One candidate connection: from a1 (on the first shape) to a2 (on the second), weighing
// `weight` (KiCad's PATH_CONNECTION).
struct Connection {
    Vec a1, a2;
    double weight = 0;
    Vec k1{}, k2{};  // circle_hole and segment_hole only: a1 and a2 as KiCad rounds them
};

// KiCad's angle of a vector, in degrees, (-180, 180] (EDA_ANGLE(VECTOR2D)).
double angle_of_deg(Vec v);
// CU_SHAPE_ARC::AngleBetweenStartAndEnd: the angle of p about the arc's centre, brought to
// [start, end + 360]; within the arc when below `end`.
double angle_in_arc(const KicadArc& a, Vec p);

// KiCad's centre of the circle through three points (CalcArcCenter): as computed, and clamped
// and rounded to whole nm (its VECTOR2I overload).
Vec calc_arc_center_exact(Vec start, Vec mid, Vec end);
Vec calc_arc_center(Vec start, Vec mid, Vec end);
// VECTOR2I::Resize: v with a length of `length`, truncated to a whole number, both coordinates
// rounded.
Vec resized(Vec v, double length);

// The arc as KiCad builds it from a track drawn from `start` through `mid` to `end`.
KicadArc arc_of_track(Vec start, Vec mid, Vec end, double width);

// The semicircle at one end of an unplated slot. The axis points towards the other end.
KicadArc slot_end(Vec centre, Vec axis, double radius);

std::vector<Connection> circle_circle(const Circle& c1, const Circle& c2, double max_weight);
std::vector<Connection> segment_segment(const Segment& s1, const Segment& s2, double max_weight);
std::vector<Connection> segment_circle(const Segment& s, const Circle& c, double max_weight);
std::vector<Connection> circle_arc(const Circle& c, const KicadArc& a, double max_weight);
std::vector<Connection> segment_arc(const Segment& s, const KicadArc& a, double max_weight);
std::vector<Connection> arc_arc(const KicadArc& a, const KicadArc& b, double max_weight);
std::vector<Connection> circle_point(const Circle& c, Vec p, double max_weight);
std::vector<Connection> arc_point(const KicadArc& a, Vec p, double max_weight);
std::vector<Connection> segment_point(const Segment& s, Vec p, double max_weight);

// To a round cutout or a round unplated hole in the board (BE_SHAPE_CIRCLE): none or two, one
// for each side of it, a1 on the copper and a2 on the wall. These aren't the surface distance
// either: copper whose centre is further from the hole's centre than max_weight has none, and
// copper over the wall weighs 0. The weights are KiCad's; a1 and a2 are exact, so that a path
// joins up at the wall. KiCad's own points, k1 and k2, can be a nanometre inside the hole. They
// decide wall crossings and the angles for travel along the wall.
std::vector<Connection> circle_hole(const Circle& c, const Circle& hole, double max_weight);
std::vector<Connection> segment_hole(const Segment& s, const Circle& hole, double max_weight);

// The polygon KiCad's board outline has for a round cutout (SHAPE_ARC::ConvertToPolyline: on both
// sides of the circle) and for an unplated hole from a to b (PAD::TransformHoleToPolygon: inside
// it), at the project's maximum error.
constexpr double kMaxError = 5000;  // nm, ARC_HIGH_DEF
std::vector<Vec> cutout_polygon(Vec c, double r, double max_error = kMaxError);
std::vector<Vec> hole_polygon(Vec a, Vec b, double r, double max_error = kMaxError);

// Does the step u-v meet the centre line p-q of a track (PATH_CONNECTION::isValid)? KiCad cuts the
// step's ends to whole nm toward zero and then uses SEG::Intersects, which has no tolerance: a step
// that ends 0.2 nm from the line does not meet it. A step of no length meets each line whose
// bounding box it is in, because KiCad then finds the two segments on one line.
bool crosses_track(Vec u, Vec v, Vec p, Vec q);

// SegmentIntersectsBoard excludes shared endpoints of straight edges.
bool crosses_edge(Vec u, Vec v, Vec p, Vec q);

// Does the step u-v cross the wall of a round hole (a == b) or slot, other than at the step's own
// ends (SegmentIntersectsBoard)? A step may touch the wall, and may end up to 50 nm past it.
bool crosses_wall(Vec u, Vec v, Vec a, Vec b, double r);

// The same with the arc first (a1 on the arc): KiCad's reversal of the above.
std::vector<Connection> arc_segment(const KicadArc& a, const Segment& s, double max_weight);
std::vector<Connection> arc_circle(const KicadArc& a, const Circle& c, double max_weight);
std::vector<Connection> circle_segment(const Circle& c, const Segment& s, double max_weight);

// KiCad's position and radius of a shape, for its first sifting of pairs (GetPos, GetRadius).
Vec position_of(const Segment& s);
double radius_of(const Segment& s);

}  // namespace hd::creep::kicad
