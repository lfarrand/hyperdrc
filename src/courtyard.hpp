// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: a footprint's courtyard as KiCad 10.0.9 makes it, and the distances its courtyard
// test compares (FOOTPRINT::BuildCourtyardCaches, ConvertOutlineToPolygon and
// SHAPE_POLY_SET::Inflate, ported step for step in whole nanometres).
//
// Two steps. courtyard_contours() chains the graphics of one side into closed outlines and
// holes, and says when they are malformed. CourtyardRegion shrinks them by 5 um. KiCad gets the
// shrunk outlines from a polygon union (Clipper2). Only exclusion markers need this union. CourtyardRegion keeps the parts
// of the shifted edges that have the shrunk courtyard on one side only. These parts are the
// boundary, and distances and containment need nothing more.
//
// For the overlap of two courtyards KiCad compares the triangles it cuts them into, not the
// outlines. It leaves out a corner that is 50 nm or less from the one before it, and a triangle
// with a side under 32 nm. So a courtyard can be too thin to overlap anything. overlap_of() does the
// same for a courtyard that has two corners this near each other. For the others the outlines and
// the triangles are the same area.

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "hd/board.hpp"
#include "hd/polygon.hpp"
#include "kicad_int.hpp"

namespace hd {

struct CoreShape;

// KiCad's largest error when it draws an arc as straight lines, and the distance by which it
// shrinks a courtyard (nm).
constexpr int kCourtyardShrink = 5000;
// The largest distance between two ends that KiCad joins (nm).
constexpr int kCourtyardChain = 20000;

// The largest coordinate KiCad has (32 bits), a little less (nm).
constexpr double kMaxCoordinate = 2'147'000'000;

// The arc from s through m to e as the straight lines KiCad draws (SHAPE_ARC::
// ConvertToPolyline), both ends included. When s and e are the same point: the full circle.
std::vector<kicad_int::P> arc_polyline(kicad_int::P s, kicad_int::P m, kicad_int::P e, int max_error);

enum class CourtyardFault : std::uint8_t {
    None,
    Open,        // KiCad's "(not a closed shape)"
    Crossing,    // KiCad's "(self-intersecting)"
};

struct CourtyardMessage {
    CourtyardFault fault = CourtyardFault::None;
    kicad_int::P at;
};

// The most crossings that are listed for one side. (KiCad has no limit here.)
constexpr std::size_t kMaxCrossings = 10000;

struct CourtyardContour {
    std::vector<kicad_int::P> pts;  // closed: the first point is not given again
    int outline = 0;                // the outline this is, or the outline it is a hole of
    bool hole = false;
};

struct CourtyardContours {
    std::vector<CourtyardContour> contours;  // outlines in KiCad's order, each before its holes
    CourtyardFault fault = CourtyardFault::None;  // what makes this side malformed
    // Each message KiCad gives as it makes this side. A side that is not malformed can have
    // some too: KiCad shows them when the footprint's other side is malformed.
    std::vector<CourtyardMessage> messages;
    // KiCad's result is not known: the graphics hold something HyperDRC does not read, or KiCad
    // makes the outlines with polygon operations that HyperDRC does not have.
    bool unknown = false;
};

// Whole-nm gap markers use products of two coordinate differences.
bool courtyard_marker_line(const FpGraphic& g);

CourtyardContours courtyard_contours(const std::vector<FpGraphic>& graphics);

// CacheTriangulation for a single rectangle. Keepouts are simplified first.
std::vector<std::array<kicad_int::P, 3>> rectangle_triangles(const std::vector<Vec>& pts, bool simplify);

// Zero-clearance overlap, in KiCad's footprint UUID order. No value if the
// position of the first triangle collision is uncertain.
std::optional<kicad_int::P> courtyard_marker(const Footprint& a, const Footprint& b, int side);

// The area one side's courtyard covers in KiCad's test: the contours shrunk by 5 um. KiCad does
// not shrink contours that cross themselves: against another courtyard they cover all they go
// round (their union, nonzero winding), and against a hole each outline covers the points with
// an odd number of its edges on one side (so not the middle of a five-pointed star).
struct CourtyardOverlap {
    bool known = true;  // false: KiCad's answer can depend on what HyperDRC does not have
    std::optional<std::int64_t> d2;  // the squared distance (0 for an overlap), if under the limit
    Vec at;
};

class CourtyardRegion {
public:
    CourtyardRegion() = default;
    explicit CourtyardRegion(const CourtyardContours& c);

    bool empty() const { return loops_.empty() || (edges_.empty() && !as_drawn_); }
    // True when KiCad's triangulation has no triangles (empty after 5 um shrink, or every
    // corner dropped by the 50 nm / 32 nm filter in CacheTriangulation).
    bool triangulated_empty() const;
    bool triangulation_unknown() const { return tri_unknown_; }
    const BBox& box() const { return as_drawn_ ? loops_.box() : edges_.box(); }

    // The squared distance between two courtyards, or from the hole axis a-b to one: 0 when they
    // touch or overlap. Only distances below `limit` nm are looked for: nullopt when there is
    // none. `at` gets a point of this courtyard there.
    std::optional<std::int64_t> squared_distance(const CourtyardRegion& other, std::int64_t limit, Vec* at = nullptr) const;
    std::optional<std::int64_t> squared_distance(kicad_int::P a, kicad_int::P b, std::int64_t limit, Vec* at = nullptr) const;

    // Is p in the area that is tested against another courtyard?
    bool contains(Vec p) const;

    // Whether a shape or polygon collides with this courtyard region, using KiCad's triangles
    // when `triangulated` is true (SHAPE_POLY_SET::Collide uses triangles for every shape
    // except SH_SEGMENT and SH_CIRCLE).
    bool collides(const CoreShape& s, bool triangulated) const;
    bool collides(const Polygon& p, bool triangulated) const;

    // KiCad's test of two courtyards against each other: nearer than `limit` nm, or an overlap.
    friend CourtyardOverlap overlap_of(const CourtyardRegion& a, const CourtyardRegion& b, std::int64_t limit);

private:
    using Triangle = std::array<kicad_int::P, 3>;
    explicit CourtyardRegion(const std::vector<Triangle>& triangles);
    void set_pieces(const std::vector<std::pair<kicad_int::P, kicad_int::P>>& pieces);
    static CourtyardRegion inside(const std::vector<std::pair<kicad_int::P, kicad_int::P>>& pieces, double by);
    static std::optional<CourtyardRegion> triangles_of(const std::vector<std::pair<kicad_int::P, kicad_int::P>>& pieces);
    static std::shared_ptr<const CourtyardRegion> build_tri_region(const std::vector<std::pair<kicad_int::P, kicad_int::P>>& pieces,
                                                                 bool& unknown);
    void find_triangles(const std::vector<std::pair<kicad_int::P, kicad_int::P>>& pieces);
    const CourtyardRegion& active(bool triangulated) const;
    bool collides_here(const CoreShape& s) const;
    bool collides_poly(const Polygon& p, double radius) const;

    bool as_drawn_ = false;       // the contours cross themselves: not shrunk
    Polygon loops_;               // the contours as shifted (or drawn); they can cross themselves
    std::vector<Polygon> drawn_;  // the same per outline with its holes, for contours as drawn
    Polygon edges_;               // the boundary: a two-point ring for each piece
    std::vector<Vec> samples_;    // a point of each separate part of the boundary
    // For a courtyard with corners very near each other: the area of KiCad's triangles. When they
    // are not known: the least and (with `outline_too_`) the most they can cover.
    bool near_corners_ = false;
    bool outline_too_ = false;
    bool tri_unknown_ = false;
    std::vector<CourtyardRegion> triangles_;
    // Per-outline filtered region for collides(..., true) when outline_too_ is set (e.g. a
    // courtyard has both an outline with a hole and a separate thin outline).
    std::shared_ptr<const CourtyardRegion> tri_region_;
};

CourtyardOverlap overlap_of(const CourtyardRegion& a, const CourtyardRegion& b, std::int64_t limit);

}  // namespace hd
