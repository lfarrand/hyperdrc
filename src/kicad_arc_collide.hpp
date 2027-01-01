// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: KiCad 10.0.9's test of an arc (a track, or a stroke in a custom pad) against the other
// shapes with no clearance, ported step for step from libs/kimath (SHAPE_ARC::Collide and
// NearestPoints, shape_collisions.cpp). KiCad measures an arc that is a line to the nanometre as
// a segment before this test: the caller does that (kicad_effective_line, item_shape.hpp).
//
// It is not the exact distance. What KiCad does not connect although the copper overlaps:
// - A rectangle on the axes (SHAPE_RECT: most pads), unless the arc's centre line crosses its
//   outline. An arc fully in the pad and an arc of which only the edge is on the pad are apart.
//   A crossing is lost too when half the arc's width reaches an earlier side of the rectangle.
// - A circle (a via, a round pad) that only the arc's far end cap touches: by rounding, the angle
//   test loses that end of about one arc in six. An arc fully in a large circle, far from its
//   outline, is apart also.
// - Another arc about the same centre, unless an end of one is within the angles of the other.
//
// It can also say yes where there is a gap. KiCad finds where two circles cross from distances
// in whole nanometres. On an arc of radius R that moves the crossing along the arc by up to about
// sqrt(8 R) nm: 0.3 um and more past the end of an arc of 10 mm.

#include <array>

#include "hd/geometry.hpp"

namespace hd::kicad_arc {

// CIRCLE::Intersect(SEG), including the tolerance at a tangent.
int circle_intersections(Vec c, double r, Vec a, Vec b, std::array<Vec, 2>& out);

// A SHAPE_ARC: drawn from `start` through `mid` to `end`, or a whole circle when start == end.
class ArcShape {
public:
    ArcShape(Vec start, Vec mid, Vec end, double width);

    // KiCad uses two chords from a radius of 1.07 m, which is not ported: don't use the tests below.
    bool large() const;
    Vec centre() const { return centre_; }
    double radius() const { return radius_; }
    double sweep_degrees() const { return central_; }

    // Is p within the angles of the arc (sliceContainsPoint)?
    bool in_slice(Vec p) const;

    // SHAPE_ARC::Collide(VECTOR2I) uses the truncated circle radius. Touching counts.
    bool within(Vec p, double reach) const;

    // Does the arc's copper overlap the shape?
    bool meets_circle(Vec c, double r) const;
    bool meets_segment(Vec a, Vec b, double r) const;  // of half width r; touching counts
    bool meets_rect(const BBox& r) const;              // with a width and a height
    // KiCad's Collide(SHAPE_ARC, SHAPE_CIRCLE/SHAPE_RECT) aLocation: (ptA + ptB) / 2 in whole nm.
    Vec circle_collision_point(Vec c, double r) const;
    Vec rect_collision_point(const BBox& r) const;
    // KiCad's answer can depend on the order: *this is the shape whose Collide it calls.
    double squared_distance(const ArcShape& o) const;
    bool meets_arc(const ArcShape& o) const { return squared_distance(o) == 0; }
    double start_angle() const { return start_angle_; }
    double end_angle() const { return end_angle_; }
    double arc_length() const;

private:
    // The points nearest each other, a on the arc's edge, and their squared distance: 0 when they
    // overlap, though a and b then differ unless the centre line crosses.
    struct Near {
        Vec a, b;
        double d2;
    };
    Near nearest(Vec a, Vec b) const;

    Vec start_, end_;
    double half_;
    Vec centre_;
    double radius_, whole_;             // m_radius, and as a CIRCLE's (an int)
    double start_angle_, end_angle_;    // degrees, [0, 360)
    double central_;                    // GetCentralAngle
};

}  // namespace hd::kicad_arc
