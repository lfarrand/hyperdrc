// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: KiCad 10.0.9's integer distances for segments, circles, polygons and arcs.
// KiCad rounds nearest points and distances to whole nm. At a tie, the result can
// differ from the geometric distance. Arc pairs, rings and large radii can also
// select different points away from a tie.

#include <cstdint>
#include <optional>

namespace hd {
struct CoreShape;
struct GraphicGeom;
}
namespace hd::kicad_int {

// KiCad returns the collision decision and the distance in whole nm together.
// The distance can depend on the clearance. A missing result uses the geometric gap.
struct Hit {
    bool hit = false;
    std::int64_t actual = 0;
};
std::optional<Hit> arc_collision(const CoreShape& a, const CoreShape& b, double gap, double clearance);

// Also handle polygons, including the stroked sides of a round rectangle.
std::optional<Hit> collision(const CoreShape& a, const CoreShape& b, double gap, double clearance);

// A filled graphic against a segment. Connectivity requests no actual distance.
std::optional<Hit> graphic_chain_hit(const GraphicGeom& g, const CoreShape& poly, const CoreShape& line,
                                     double limit, bool need_actual);

// KiCad checks only round drills. Each radius is a whole number of nm.
std::int64_t hole_gap(const CoreShape& a, const CoreShape& b);

struct P {
    std::int64_t x = 0, y = 0;
    bool operator==(const P&) const = default;
};

// The clearance marker for a straight track whose near end faces an arc.
std::optional<P> arc_segment_marker(const CoreShape& arc, const CoreShape& segment, std::int64_t limit, double actual);
// Collision point that KiCad uses to test a net-tie pad for an exemption.
std::optional<P> arc_pad_position(const CoreShape& arc, const CoreShape& pad, double clearance);

// a * b / c rounded half away from zero, exactly (math/util.cpp rescale<int64_t>).
std::int64_t rescale(std::int64_t a, std::int64_t b, std::int64_t c);

// (|a| * |b| + add) / c, the quotient fitting 64 bits, without a 128-bit type: what rescale
// uses where the compiler has none (MSVC). Exposed for tests.
std::uint64_t mul_add_div_portable(std::uint64_t a, std::uint64_t b, std::uint64_t add, std::uint64_t c);

// The floor of the square root (isqrt).
std::int64_t isqrt(std::int64_t v);

// VECTOR2I::Resize: scales v to length |new_len| (reversed when new_len < 0), rounded half away
// from zero, with the 45-degree shortcut and rescale(new_len^2, x^2, x^2+y^2) as in KiCad.
P resize(P v, std::int64_t new_len);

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
