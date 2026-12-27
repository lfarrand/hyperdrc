// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// 2D geometry in nanometres (KiCad's internal unit), held as doubles. Arcs are exact: no
// polyline approximation, so distances to them are as precise as to straight segments.

#include <algorithm>
#include <cmath>

namespace hd {

struct Vec {
    double x = 0, y = 0;
};
inline Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y}; }
inline Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y}; }
inline Vec operator*(Vec a, double s) { return {a.x * s, a.y * s}; }
inline double dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y; }
inline double cross(Vec a, Vec b) { return a.x * b.y - a.y * b.x; }
inline double length(Vec a) { return std::sqrt(a.x * a.x + a.y * a.y); }  // board values: no overflow

struct BBox {
    double minx = 0, miny = 0, maxx = 0, maxy = 0;
    bool overlaps(const BBox& o) const { return minx <= o.maxx && o.minx <= maxx && miny <= o.maxy && o.miny <= maxy; }
};
// Bounding box of segment ab, grown by r on every side.
inline BBox segment_box(Vec a, Vec b, double r) {
    return {std::min(a.x, b.x) - r, std::min(a.y, b.y) - r, std::max(a.x, b.x) + r, std::max(a.y, b.y) + r};
}

// A circular arc: counter-clockwise from angle a0 through `sweep` radians (0 < sweep <= 2pi)
// around c. s and e are its end points (kept exactly as given, not recomputed).
struct Arc {
    Vec c;
    double r = 0;
    double a0 = 0, sweep = 0;
    Vec s, e;
    Vec mid{};  // Keep the original chords and their order for KiCad collisions.
    bool reversed = false;
    bool line = false;  // SHAPE_ARC::IsEffectiveLine
};

// The arc from `start` through `mid` to `end`; false if the points are (nearly) collinear,
// in which case the caller treats it as the straight segment start-end.
bool make_arc(Vec start, Vec mid, Vec end, Arc& out);
// A full circle (starting and ending at angle 0).
Arc full_circle(Vec centre, double radius);
// Whether the direction from the centre to p lies within the arc's sweep.
bool angle_in(const Arc& arc, Vec p);
// Bounding box of an arc grown by r.
BBox arc_box(const Arc& arc, double r);

// Distance between two shapes and the closest point on each. A degenerate segment (a0 == a1)
// is a point.
struct Closest {
    double dist = 0;
    Vec pa, pb;
};
Closest closest_point_segment(Vec p, Vec a, Vec b);
Closest closest_segments(Vec a0, Vec a1, Vec b0, Vec b1);
Closest closest_point_arc(Vec p, const Arc& arc);
Closest closest_segment_arc(Vec a, Vec b, const Arc& arc);
Closest closest_arcs(const Arc& x, const Arc& y);

// Circle through three points; false if they are (nearly) collinear.
bool circle_through(Vec a, Vec b, Vec c, Vec& centre, double& radius);

}  // namespace hd
