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

// KiCad 10.0.9 takes the error in nm. The union check selects its side.
// Connection width uses high definition. Slivers use low definition.
// For the solder mask pass the board's max_error and ErrorSide::Outside.
enum class ErrorSide { Inside, Outside };
struct CurveOptions {
    int max_error = 5000;
    ErrorSide side = ErrorSide::Inside;
};
inline constexpr CurveOptions connection_width{5000, ErrorSide::Outside};
inline constexpr CurveOptions copper_sliver{20000, ErrorSide::Inside};

// Keep the vertices in KiCad order, including an explicit closing point
// where KiCad writes one. The minimum for a round or oval pad is 16.
// Sizes and widths are in nm. Invalid dimensions throw std::invalid_argument.
// Values outside KiCad's integer range throw std::overflow_error, except
// where KiCad replaces a stroke edge with the chord or limits its count.
Ring circle(Point centre, int radius, CurveOptions options = {}, int min_segments = 0);
PolySet oval(Point a, Point b, int width, CurveOptions options = {}, int min_segments = 0);
Ring round_rect(Point centre, Point size, int radius, double degrees, CurveOptions options = {}, int inflate = 0);
PolySet stroke_arc(Point start, Point mid, Point end, int width, CurveOptions options = {});
PolySet stroke_bezier(Point start, Point c1, Point c2, Point end, int width, CurveOptions options = {});

// Open paths. SHAPE_LINE_CHAIN::Append splits the error across the arc.
// The width contributes to the segment count and the radial correction.
std::vector<Point> arc_chain(Point start, Point mid, Point end, int width, int max_error = 5000);
std::vector<Point> bezier(Point start, Point c1, Point c2, Point end, int max_error = 5000);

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

// KiCad tests the outer contours after simplify(). Lengths are in nm, angles in degrees.
inline constexpr double sliver_angle = 20;
struct Sliver {
    Point tip;
    double angle;
    friend bool operator==(const Sliver&, const Sliver&) = default;
};
std::vector<Sliver> slivers(const PolySet& copper);

// Simplify and join each hole to the outline by two coincident horizontal edges.
// Throws if a hole cannot be joined.
std::vector<Ring> fracture(PolySet input);

// Offset each region as in KiCad Inflate. A negative distance shrinks the region.
// The error for round corners is in nm. Throws std::overflow_error for an output
// coordinate or distance magnitude outside the signed 32-bit range.
enum class Join { Round, Square, Miter, AllowAcute };
PolySet offset(const PolySet& input, std::int32_t distance, Join join = Join::Round, std::int32_t max_error = 5000);

// KiCad's outline-font thickness check, with the minimum in whole nm.
bool thin_glyph(const Region& glyph, std::int32_t minimum);
bool thin_glyph(const PolySet& glyph, std::int32_t minimum);

// The signed area of a ring in nm^2, summed in doubles.
double signed_area(const Ring& r);
// Outlines less holes, in nm^2. The set must be a result of combine() or unite().
double area(const PolySet& s);
std::size_t point_count(const PolySet& s);

}  // namespace hd::polyset

namespace hd {
using polyset::PolySet;
}  // namespace hd
