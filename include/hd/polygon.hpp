// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Polygons for pads and zone fills: rings of straight edges (an outer boundary and holes, or
// KiCad's "fractured" fills, where holes are joined to the outline by zero-width slits; both
// work, as inside means an odd number of crossings). Edges are straight because every
// polygon KiCad's DRC tests is: chamfered and trapezoid pads, custom pad shapes and zone fills
// are all polygons there too. Round shapes stay exact as a core plus a radius (a rounded
// rectangle is a rectangle and a radius, an oval a segment and a radius): see drc.cpp.
//
// Distances are exact, and 0 with a witness point when the shapes overlap or one contains
// the other. Large polygons (zone fills have 10^4 to 10^5 edges) get an edge index, so a test
// against one looks only at the edges near the other shape.

#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

#include "hd/geometry.hpp"

namespace hd {

class Polygon {
public:
    Polygon() = default;
    // Rings of points; each is closed implicitly (last point to first). Rings with fewer than
    // three points, and repeated points, are kept as given: they add degenerate edges, which
    // are harmless.
    explicit Polygon(std::vector<std::vector<Vec>> rings);

    const std::vector<std::vector<Vec>>& rings() const { return rings_; }
    const BBox& box() const { return box_; }
    std::size_t edge_count() const { return edges_.size(); }
    bool empty() const { return edges_.empty(); }

    // Four corners with alternate horizontal and vertical sides.
    bool axis_rectangle() const;

    // Inside (an odd number of boundary crossings) or on the boundary.
    bool contains(Vec p) const;

    // Edge i as a segment.
    Vec edge_a(std::size_t i) const { return edges_[i].a; }
    Vec edge_b(std::size_t i) const { return edges_[i].b; }

    // Indices of the edges whose bounding boxes overlap `b` (each once; order unspecified).
    void edges_near(const BBox& b, std::vector<std::uint32_t>& out) const;

    friend Closest closest_segment_polygon(Vec a, Vec b, const Polygon& poly, double limit);

private:
    struct Edge {
        Vec a, b;
    };
    std::vector<std::vector<Vec>> rings_;
    std::vector<Edge> edges_;
    BBox box_;

    // Index (built for polygons with many edges): a uniform grid of edge lists for proximity
    // queries, and horizontal bands of edge lists for point-in-polygon tests.
    struct Index {
        double cell = 1, band = 1;
        double inv_cell = 1, inv_band = 1;
        std::size_t nx = 1, ny = 1, nbands = 1;
        std::vector<std::uint32_t> cell_start, cell_edges;
        std::vector<std::uint32_t> band_start, band_edges;
    };
    std::shared_ptr<const Index> index_;
    void build_index(double perimeter);
};

// Exact distances to a polygon, with the closest points (pa on the first shape, pb on the
// second). When the shapes overlap, dist is 0 and pa == pb is a point both share. `limit`
// lets the search skip far edges: a result at or beyond the limit is only a lower bound (its
// points are then unspecified), so callers compare it with the limit.
constexpr double kNoLimit = std::numeric_limits<double>::infinity();
Closest closest_point_polygon(Vec p, const Polygon& poly, double limit = kNoLimit);
Closest closest_segment_polygon(Vec a, Vec b, const Polygon& poly, double limit = kNoLimit);
Closest closest_arc_polygon(const Arc& arc, const Polygon& poly, double limit = kNoLimit);
Closest closest_polygons(const Polygon& p, const Polygon& q, double limit = kNoLimit);

// Shapes for pads. Rotation is in degrees, counter-clockwise on the board as KiCad shows it
// (whose y axis points down, so the maths turns it clockwise); offsets are in the pad's frame.
Polygon rect_polygon(Vec centre, double width, double height, double rotation_deg);
// A rectangle with its corners cut by `chamfer` (a length along each edge) on the corners
// selected by `corners` (bit 0 top left, 1 top right, 2 bottom left, 3 bottom right, as
// KiCad's chamfer flags).
Polygon chamfered_rect_polygon(Vec centre, double width, double height, double chamfer, unsigned corners,
                               double rotation_deg);
// KiCad's trapezoid (PAD::buildEffectiveShape): delta.x > 0 makes the left side longer and
// the right side shorter by delta.x; delta.y > 0 makes the bottom (+y) wider and the top
// narrower by delta.y.
Polygon trapezoid_polygon(Vec centre, double width, double height, Vec delta, double rotation_deg);
// Rotate a point about the origin, KiCad's way (see above), then translate.
Vec rotate_board(Vec p, double rotation_deg);

}  // namespace hd
