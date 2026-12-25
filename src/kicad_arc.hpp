// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: the circle that KiCad 10.0.9 measures an arc on (libs/kimath trigo.cpp and
// shape_arc.cpp, common/eda_shape.cpp). It is not the circle through the three points of the
// file. KiCad moves the centre to a multiple of 100 or 10 nm when that is in its estimate of the
// rounding error, and takes the radius from the start point. The copper can thus be tens of
// nanometres from the exact arc (nightly seed 103902843; tests/kicad/arc_centres).

#include <optional>

#include "hd/geometry.hpp"

namespace hd {

// KiCad measures vectors on an axis or a diagonal without hypot.
double kicad_norm(Vec v);
// The file reader converts collinear arcs and arcs with a centre outside the coordinate range.
bool kicad_straight_arc(Vec start, Vec mid, Vec end);
// PCB_ARC::GetLength in nm. The two turns at the midpoint each span at most half a circle.
double kicad_arc_length(Vec start, Vec mid, Vec end);

// The angle of a vector in degrees, (-180, 180] but for -180 on the axis (EDA_ANGLE(VECTOR2D)).
double kicad_angle_deg(Vec v);

// CalcArcCenter (its VECTOR2I form): the centre of the circle through three points, in whole nm.
Vec kicad_arc_center(Vec start, Vec mid, Vec end);

// The arc as SHAPE_ARC(start, mid, end) measures it (an arc track). False if the points are
// (nearly) collinear: the caller then uses the straight segment start-end, as with make_arc.
// Set the caller's flag if KiCad uses two chords for a very large arc. Never clear it.
bool make_kicad_arc(Vec start, Vec mid, Vec end, Arc& out, bool* large_arc = nullptr);

// KiCad makes a SHAPE_ARC of 360 degrees from a circle. True if the radius is so large that KiCad
// uses the two chords, which are both the diameter. KiCad rounds a placed centre and end to 1 nm.
bool kicad_large_circle(double radius);

// An arc of a graphic, which KiCad keeps as a centre and two ends (EDA_SHAPE::SetArcGeometry).
// It goes by increasing angle from `start`. KiCad exchanges the ends when the middle of that arc
// is more than a radius from the file's mid point: when the file's arc goes the other way, and
// also when its mid point is more than about 60 degrees from its middle. KiCad then has the rest
// of the circle, not the arc in the file.
struct DrawnArc {
    Vec centre, start, end;
};
DrawnArc drawn_arc(Vec start, Vec mid, Vec end);

// The three points of the SHAPE_ARC that KiCad makes from a graphic arc to measure it
// (EDA_SHAPE::makeEffectiveShapes): the middle and the end are the start turned about the centre.
struct ArcPoints {
    Vec start, mid, end;
};
ArcPoints shape_arc_points(const DrawnArc& a);

// SHAPE_ARC::Collide(SHAPE_CIRCLE, 0) as KiCad 10.0.9 decides it for connectivity between an arc
// track and a circle (via, round pad, or bore): nullopt when the arc is an effective line or
// outside KiCad's 32-bit range so the caller falls back to exact geometry.
std::optional<bool> kicad_arc_circle_collides(Vec start, Vec mid, Vec end, double width, Vec center, double radius);

}  // namespace hd
