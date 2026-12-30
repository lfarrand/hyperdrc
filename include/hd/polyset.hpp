// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Polygon sets with straight edges in whole nanometres. No Clipper2 types cross this interface.
#include <compare>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace hd::polyset {

// A point in whole nanometres. KiCad holds board coordinates as 32-bit integers.
struct Point {
    std::int32_t x = 0, y = 0;
    friend bool operator==(const Point&, const Point&) = default;
    friend auto operator<=>(const Point&, const Point&) = default;
};

// A ring is closed implicitly: the last point joins the first.
using Ring = std::vector<Point>;

// One outline and its holes. The input rings can have either direction, can cross themselves and
// can be degenerate. In a result, outlines have a positive area and holes a negative area.
struct Region {
    Ring outline;
    std::vector<Ring> holes;
    friend bool operator==(const Region&, const Region&) = default;
};
using PolySet = std::vector<Region>;

enum class Op { Union, Intersection, Difference };

// `a` op `b`, with the non-zero fill rule. The regions and the points are in the order in which
// KiCad gives them. An operation that Clipper2 cannot complete is an exception
// (std::runtime_error), not an empty result. KiCad ignores that failure.
PolySet combine(Op op, const PolySet& a, const PolySet& b);

// The union of all regions of one set.
PolySet unite(const PolySet& a);

// Remove loops with non-positive winding from a single raw offset path.
PolySet positive_offset(const Ring& path);

// KiCad Simplify splits an outline at a narrow exterior connection before the union.
// Throws std::overflow_error if an outline spans more than INT32_MAX nm on either axis.
PolySet simplify(PolySet input);

// Offset each region as in KiCad Inflate. A negative distance shrinks the region.
// The error for round corners is in nm. Throws std::overflow_error for an output
// coordinate or distance magnitude outside the signed 32-bit range.
enum class Join { Round, Square, Miter, AllowAcute };
PolySet offset(const PolySet& input, std::int32_t distance, Join join = Join::Round, std::int32_t max_error = 5000);

// KiCad's outline-font thickness check, with the minimum in whole nm.
bool thin_glyph(const Region& glyph, std::int32_t minimum);

// The signed area of a ring in nm^2, summed in doubles.
double signed_area(const Ring& r);
// Outlines less holes, in nm^2. The set must be a result of combine() or unite().
double area(const PolySet& s);
std::size_t point_count(const PolySet& s);

}  // namespace hd::polyset

namespace hd {
using polyset::PolySet;
}  // namespace hd
