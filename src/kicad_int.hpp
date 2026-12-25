// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: KiCad 10.0.8's integer distances between straight shapes (libs/kimath SEG,
// SHAPE_CIRCLE and SHAPE_SEGMENT), ported step for step. KiCad decides whether two shapes
// collide from these squared distances, so at a tie within a nanometre on turned geometry
// (a nearest point rounded to whole nm, a squared distance rounded from a double) its answer
// can differ from the exact distance. The checker and the connectivity pass use them only
// there. Coordinates are whole nanometres.

#include <cstdint>
#include <optional>

namespace hd::kicad_int {

struct P {
    std::int64_t x = 0, y = 0;
    bool operator==(const P&) const = default;
};

// a * b / c rounded half away from zero, exactly (math/util.cpp rescale<int64_t>).
std::int64_t rescale(std::int64_t a, std::int64_t b, std::int64_t c);

// (|a| * |b| + add) / c, the quotient fitting 64 bits, without a 128-bit type: what rescale
// uses where the compiler has none (MSVC). Exposed for tests.
std::uint64_t mul_add_div_portable(std::uint64_t a, std::uint64_t b, std::uint64_t add, std::uint64_t c);

// The floor of the square root (isqrt).
std::int64_t isqrt(std::int64_t v);

// SEG::NearestPoint: the point of a-b nearest p, the projection rounded to whole nm.
P nearest_point(P a, P b, P p);

// SEG::SquaredDistance(VECTOR2I): from p to a-b, the interior case through a double.
std::int64_t squared_distance(P a, P b, P p);

// SEG::Intersects: whether a-b and c-d meet (endpoints and collinear overlap included).
bool intersects(P a, P b, P c, P d);

// SEG::Intersect: the point where they meet, to whole nm along c-d; the middle of a collinear
// overlap. Nothing when they do not meet.
std::optional<P> intersection(P a, P b, P c, P d);
// SEG::Intersect: the point where a-b meets c-d, in whole nm (the middle of the overlap of two
// segments on one line). False if they do not meet.
bool intersection(P a, P b, P c, P d, P& at);

// SEG::LineProject: p projected on the line through a and b (a itself when they are one point).
P line_project(P a, P b, P p);

// SEG::SquaredDistance(SEG).
std::int64_t squared_distance(P a, P b, P c, P d);

// The squared distance KiCad's Collide compares between two straight cores, each a point or
// a segment, and a point either a circle (SHAPE_CIRCLE: a via, a round pad) or not (a
// SHAPE_SEGMENT of no length). A circle against a segment takes the segment's nearest point
// (rounded); a segment against a segment SEG::SquaredDistance(SEG).
std::int64_t collide_squared(P a0, P a1, bool a_circle, P b0, P b1, bool b_circle);

// KiCad's Collide between two such shapes with half widths ha and hb and a clearance: the
// squared distance is 0 or under (clearance + ha + hb) squared.
bool collides(std::int64_t dist_sq, std::int64_t clearance, std::int64_t ha, std::int64_t hb);

// KiCad's actual distance is 0 (a short): the square root, truncated, no more than ha + hb.
bool touching(std::int64_t dist_sq, std::int64_t ha, std::int64_t hb);

}  // namespace hd::kicad_int
