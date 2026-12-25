// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: where KiCad 10.0.9 says that two shapes collide (libs/kimath shape_collisions.cpp),
// ported step for step. KiCad puts a finding's marker there, and an exclusion in the project file
// matches a marker only at exactly the same position. Straight shapes only: not arcs, and not zone
// fills, which KiCad tests triangle by triangle.
//
// Coordinates are whole nanometres within +-1 m, where all products fit 64 bits.

#include <cstdint>
#include <optional>
#include <vector>

#include "kicad_int.hpp"

namespace hd::kicad_int {

struct Solid {
    enum class Kind {
        Circle,   // SHAPE_CIRCLE: centre a, radius size
        Segment,  // SHAPE_SEGMENT: a-b, width size
        Rect,     // SHAPE_RECT: corners a (the low one) and b
        Simple,   // SHAPE_SIMPLE: the closed outline pts
    };
    Kind kind = Kind::Circle;
    P a, b;
    std::int64_t size = 0;
    std::vector<P> pts;

    static Solid circle(P centre, std::int64_t radius) { return {Kind::Circle, centre, centre, radius, {}}; }
    static Solid segment(P a, P b, std::int64_t width) { return {Kind::Segment, a, b, width, {}}; }
    static Solid rect(P low, P high) { return {Kind::Rect, low, high, 0, {}}; }
    static Solid simple(std::vector<P> pts) { return {Kind::Simple, {}, {}, 0, std::move(pts)}; }
};

struct Collision {
    std::int64_t actual = 0;  // the distance, 0 when they touch
    P at;
};

// SEG::NearestPoint(SEG): the point of a-b nearest c-d.
P nearest_point(P a, P b, P c, P d);

// SHAPE_LINE_CHAIN_BASE::PointInside, for a closed outline: crossings of a ray to the right, so of a
// rectangle's edges the left and the bottom one are inside and the right and the top one are not.
bool point_inside(const std::vector<P>& outline, P p);

// SHAPE::Collide of two shapes, each one solid or a pad's several (SHAPE_COMPOUND). The order of
// the two can change the point. Nothing when they are at least `clearance` apart.
std::optional<Collision> collide(const std::vector<Solid>& a, const std::vector<Solid>& b, std::int64_t clearance);

// SHAPE_POLY_SET::Collide of a polygon with no holes and a circle or a segment, with no clearance.
std::optional<P> collide_outline(const std::vector<P>& outline, const Solid& s);

}  // namespace hd::kicad_int
