// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: KiCad 10.0.9's integer shapes (libs/kimath), ported step for step for the outline
// check (src/outline.cpp, docs/PLAN.md item 54): angles, arcs as polylines, Bezier curves as
// polylines, line chains with arcs, rounded rectangles, and the nearest points of two shapes.
// KiCad picks the items and the position of an `invalid_outline` finding from these, so an
// exact distance is not sufficient. Coordinates are whole nanometres, angles are degrees.
//
// KiCad's coordinates are 32-bit. A shape that gets near that limit is not evaluated: the
// functions throw Unsupported, and the caller reports the outline as not fully checked.

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "hd/geometry.hpp"
#include "kicad_int.hpp"

namespace hd::kicad_shapes {

using kicad_int::P;

struct Unsupported {
    const char* what;
};

// The largest coordinate evaluated (0.5 m from the origin), and the largest radius and centre
// coordinate of an arc (1 m). All distances then fit in KiCad's 32 bits and all products in 64.
constexpr std::int64_t kMaxCoord = 500000000;
constexpr std::int64_t kMaxRadius = 1000000000;
// Throws Unsupported if p is farther than kMaxCoord from the origin on an axis.
void require_in_range(P p);

// SHAPE_ARC::DefaultAccuracyForPCB, ARC_HIGH_DEF: the largest arc to chord error, nm.
constexpr int kArcHighDef = 5000;

// ---- numbers and angles ----

std::int64_t kiround(double v);           // KiROUND: half away from zero
P half_way(P a, P b);                     // ( a + b ) / 2: rounded, half away from zero
double norm(P v);                         // VECTOR2D::EuclideanNorm of a whole vector
std::int64_t norm_int(P v);               // VECTOR2I::EuclideanNorm
using kicad_int::resize;                 // VECTOR2I::Resize
double angle_of(Vec v);                   // EDA_ANGLE( VECTOR2D )
double normalized(double deg);            // EDA_ANGLE::Normalize: [0, 360)
bool is_cardinal(double deg);             // EDA_ANGLE::IsCardinal
P rotate(P p, double deg);                // RotatePoint about the origin
P rotate(P p, P centre, double deg);
// SEG::Intersect: the point where a-b and c-d meet, or none.
std::optional<P> intersect(P a, P b, P c, P d, bool ignore_endpoints);

// BOX2I: nothing (valid == false), or a closed box.
struct Box {
    P lo, hi;
    bool valid = false;
    void add(P p);
    void add(const Box& b);
    void inflate(std::int64_t d);
    bool contains(P p) const;
};

// ---- arcs, circles and curves ----

struct ShapeArc {  // SHAPE_ARC
    P start, mid, end, centre;
    double radius = 0;
    std::int64_t width = 0;
    static ShapeArc through(P start, P mid, P end, std::int64_t width);
    static ShapeArc about(P centre, P start, double angle, std::int64_t width);
    double start_angle() const;
    double central_angle() const;
    bool slice_contains(P p) const;
    Box box() const;
};

// The effective arc box for an outline marker, including arcs with a very large radius.
Box arc_box(P centre, P start, double angle, std::int64_t width);

// CalcArcCenter( VECTOR2I ): the rounded centre of the circle through three points.
P arc_centre(P start, P mid, P end);
// IsStraightArc: KiCad reads such an arc as the segment start-end.
bool is_straight_arc(P start, P mid, P end);
// SHAPE_ARC::ConvertToPolyline.
std::vector<P> arc_polyline(const ShapeArc& a, int max_error);
// BEZIER_POLY::GetPoly of a cubic curve.
std::vector<P> bezier_polyline(P start, P c1, P c2, P end, int max_error);

// ---- SHAPE_LINE_CHAIN ----

class Chain {
public:
    explicit Chain(bool closed = false) : closed_(closed) {}
    const std::vector<P>& points() const { return pts_; }
    std::size_t size() const { return pts_.size(); }
    bool closed() const { return closed_; }
    std::size_t segment_count() const;
    std::pair<P, P> segment(std::size_t i) const;
    void append(P p);                               // skipped if equal to the last point
    void append(const Chain& other);
    void append(const ShapeArc& arc, int max_error);
    void set_closed();                              // a last point equal to the first goes
    void set_last(P p) { pts_.back() = p; }
    void rotate(double deg);
    void move(P by);
    void clear_arcs();
    bool is_arc_segment(std::size_t i) const;
    std::size_t arc_index(std::size_t i) const;     // of an arc segment
    const ShapeArc& arc(std::size_t i) const { return arcs_[i]; }
    Box box() const;
    bool contains(P p, const Box& own) const;       // PointInside( p, 0 ); own: box()
    // SHAPE_LINE_CHAIN::Intersect != 0: whether any segments meet (touching counts). own and
    // theirs: the two boxes, which a caller with many chains keeps.
    bool meets(const Chain& other, const Box& own, const Box& theirs) const;

private:
    static constexpr int kPoint = -1;               // SHAPE_IS_PT
    std::vector<P> pts_;
    std::vector<std::pair<int, int>> shapes_;       // per point, the arcs it is on
    std::vector<ShapeArc> arcs_;
    bool closed_ = false;
    int arc_at(std::size_t i) const;
    bool shared(std::size_t i) const;
    bool arc_start(std::size_t i) const;
    void merge_ends();
    void fix_rotation();
};

// ROUNDRECT::TransformToPolygon: the outline of a rectangle with rounded corners.
Chain round_rect(P pos, std::int64_t w, std::int64_t h, std::int64_t radius, int max_error, bool normalize);

// ---- effective shapes ----

// One part of a graphic's effective shape: a stroked segment, a stroked arc, a disc, or a
// polygon (its boundary only, as KiCad's nearest points see it).
struct Part {
    enum class Kind { Segment, Arc, Circle, Polygon };
    Kind kind = Kind::Segment;
    P a, b;                    // Segment; Circle: the centre is a
    std::int64_t width = 0;    // Segment
    std::int64_t radius = 0;   // Circle
    ShapeArc arc;
    std::vector<P> pts;        // Polygon
    static Part segment(P a, P b, std::int64_t width);
    static Part circle(P c, std::int64_t r);
    static Part of_arc(const ShapeArc& arc);
    static Part outline_arc(P centre, P start, double angle, std::int64_t width);
    static Part polygon(const Chain& c);
    Box box() const;
};

// SHAPE::NearestPoints between two compounds of such parts; false when there are none.
bool nearest_points(const std::vector<Part>& a, const std::vector<Part>& b, P& pa, P& pb);

}  // namespace hd::kicad_shapes
