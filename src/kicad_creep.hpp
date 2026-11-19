// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.8's creepage connections where a copper arc track is one end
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
};

// KiCad's angle of a vector, in degrees, (-180, 180] (EDA_ANGLE(VECTOR2D)).
double angle_of_deg(Vec v);
// CU_SHAPE_ARC::AngleBetweenStartAndEnd: the angle of p about the arc's centre, brought to
// [start, end + 360]; within the arc when below `end`.
double angle_in_arc(const KicadArc& a, Vec p);

// The arc as KiCad builds it from a track drawn from `start` through `mid` to `end`.
KicadArc arc_of_track(Vec start, Vec mid, Vec end, double width);

std::vector<Connection> circle_circle(const Circle& c1, const Circle& c2, double max_weight);
std::vector<Connection> segment_segment(const Segment& s1, const Segment& s2, double max_weight);
std::vector<Connection> segment_circle(const Segment& s, const Circle& c, double max_weight);
std::vector<Connection> circle_arc(const Circle& c, const KicadArc& a, double max_weight);
std::vector<Connection> segment_arc(const Segment& s, const KicadArc& a, double max_weight);
std::vector<Connection> arc_arc(const KicadArc& a, const KicadArc& b, double max_weight);
std::vector<Connection> circle_point(const Circle& c, Vec p, double max_weight);
std::vector<Connection> arc_point(const KicadArc& a, Vec p, double max_weight);

// The same with the arc first (a1 on the arc): KiCad's reversal of the above.
std::vector<Connection> arc_segment(const KicadArc& a, const Segment& s, double max_weight);
std::vector<Connection> arc_circle(const KicadArc& a, const Circle& c, double max_weight);
std::vector<Connection> circle_segment(const Circle& c, const Segment& s, double max_weight);

// KiCad's position and radius of a shape, for its first sifting of pairs (GetPos, GetRadius).
Vec position_of(const Segment& s);
double radius_of(const Segment& s);

}  // namespace hd::creep::kicad
