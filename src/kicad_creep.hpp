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

#include <cstdint>
#include <optional>
#include <utility>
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

// SHAPE_ARC from a track, graphic or pad. Keep the original three points when available.
Piece arc_piece(const Arc& arc, double radius, Vec start, Vec mid, Vec end);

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

// ---- the minimum groove width (docs/PLAN.md, item 98) ----
//
// With m_MinGrooveWidth more than 0, KiCad lets a path go straight across a groove that is no
// wider than that value. It then keeps every point where a step meets the board's edge, and tests
// the distances between them. The functions below are the parts of that code, step for step.

// The square of the groove width that KiCad compares with (int GVSquared = g * g). It does not fit
// in 32 bits for a width above 46340 nm. The bits that stay are then read as a negative number by
// the Linux build and as a positive number by the macOS build (measured, KiCad 10.0.9).
struct GrooveSquare {
    std::int64_t linux_build = 0, macos_build = 0;
};
GrooveSquare groove_square(double width);

// SegmentIntersectsBoard, its last part: may a step cross the board's edge at these points? The
// points are sorted by y (KiCad's test for the x axis can never be true), then taken two by two:
// the squared distance of each two must be no more than `square`. An odd number: no.
bool groove_allows(std::vector<Vec> points, std::int64_t square);

// segments_intersect: the point where the step u-v meets the straight edge a-b, if they meet and
// share no end.
std::optional<Vec> edge_crossing(Vec u, Vec v, Vec a, Vec b);

// An arc of the board's edge as segmentIntersectsArc makes it again from its centre, radius and
// angles (SHAPE_ARC(centre, start, angle)): the start is cut to whole nm, thus the circle can be a
// nanometre from the drawn one. Angles in degrees; sweep is negative for a clockwise arc.
struct WallArc {
    Vec c;
    double r = 0, start = 0, sweep = 0;
};
WallArc wall_arc(Vec centre, double radius, double start, double end);

// segmentIntersectsCircle and segmentIntersectsArc: the points where the step u-v crosses the
// wall, but not those within 50 nm of its ends, are added to `out`.
void circle_crossings(Vec u, Vec v, const Circle& wall, std::vector<Vec>& out);
void arc_crossings(Vec u, Vec v, const WallArc& wall, std::vector<Vec>& out);

// An arc of the board's edge as KiCad's BE_SHAPE_ARC: p0 at angle `start`, p1 at angle `end`.
KicadArc edge_arc(Vec centre, Vec start, Vec end);

// CollectBoardEdges: the wall of an unplated slot (hole centre line a-b, radius r) as KiCad makes
// it: two straight sides and two half circles.
struct SlotWall {
    std::pair<Vec, Vec> side1, side2;
    KicadArc end_a, end_b;
};
SlotWall slot_wall(Vec a, Vec b, double r);

// BE_SHAPE_*::Paths: from one shape of the board's edge to another. The points are whole nm but
// for two circles, where KiCad keeps fractions. A candidate can have a weight that is not a number
// (a point on the rim, where KiCad subtracts squares in single precision).
std::vector<Connection> edge_point_point(Vec p, Vec q, double max_weight);
std::vector<Connection> edge_point_circle(Vec p, const Circle& c, double max_weight);
std::vector<Connection> edge_point_arc(Vec p, const KicadArc& a, double max_weight);
std::vector<Connection> edge_circle_circle(const Circle& c1, const Circle& c2, double max_weight);
std::vector<Connection> edge_circle_arc(const Circle& c, const KicadArc& a, double max_weight);
std::vector<Connection> edge_arc_arc(const KicadArc& a, const KicadArc& b, double max_weight);
// BE_SHAPE_ARC::IsThereATangentPassingThroughPoint: does the tangent from p touch the arc on its
// start side (first) and on its end side (second)?
std::pair<bool, bool> arc_tangents(const KicadArc& a, Vec p);

// CU_SHAPE_ARC::Paths(BE_SHAPE_CIRCLE) uses the copper arc alone.
std::vector<Connection> arc_hole(const KicadArc& a, double max_weight);
// CU_SHAPE_*::Paths(BE_SHAPE_ARC). a1 and a2 are KiCad's points.
std::vector<Connection> arc_rim(const KicadArc& a, const KicadArc& rim, double max_weight);
std::vector<Connection> circle_rim(const Circle& c, const KicadArc& rim, double max_weight);
std::vector<Connection> segment_rim(const Segment& s, const KicadArc& rim, double max_weight);

// ConnectChildren: the length along a round wall between two points of it. On a circle the shorter
// way (from the chord; not a number when that is longer than the diameter), on an arc the way that
// stays on the arc.
double circle_travel(double radius, Vec a, Vec b);
double arc_travel(const KicadArc& arc, Vec a, Vec b);

// ShortenChildDueToGV: KiCad does not let a path follow the last `width` of a round wall to its
// point of largest angle. The path leaves the wall at `leave` and goes straight. `to_b` tells
// which of the two points that is. `leave` is not a number for a width above the diameter.
struct GrooveSkip {
    Vec leave;
    bool to_b = true;
};
GrooveSkip groove_skip(Vec centre, double radius, Vec a, Vec b, double width);

// SHAPE_ARC::ConvertToPolyline for an arc of the board's outline: the points after `start`, up to
// and with `end`. `from` and `turn` in radians.
void arc_polyline(Vec centre, double radius, double from, double turn, Vec end, double max_error, std::vector<Vec>& out);

// The same with the arc first (a1 on the arc): KiCad's reversal of the above.
std::vector<Connection> arc_segment(const KicadArc& a, const Segment& s, double max_weight);
std::vector<Connection> arc_circle(const KicadArc& a, const Circle& c, double max_weight);
std::vector<Connection> circle_segment(const Circle& c, const Segment& s, double max_weight);

// KiCad's position and radius of a shape, for its first sifting of pairs (GetPos, GetRadius).
Vec position_of(const Segment& s);
double radius_of(const Segment& s);

}  // namespace hd::creep::kicad
