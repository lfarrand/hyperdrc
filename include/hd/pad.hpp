// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Pad copper and holes as KiCad's DRC sees them (PAD::buildEffectiveShape and
// BuildEffectiveShapes in pcbnew/pad.cpp), built in board coordinates.
//
// A pad's copper on a layer is a union of parts. Each part is every point within `radius` of
// a core: a point, a segment, an exact arc or a polygon. That keeps round shapes exact, as
// KiCad's DRC does: a circle is a point and a radius, an oval a segment and a radius, a
// rounded rectangle a rectangle and a radius, and a custom pad's line primitives are
// segments with half their width as the radius. The only shape KiCad itself approximates is
// the chamfered rectangle, whose remaining round corners it turns into a polygon whose
// vertices lie on the arc (error inside, at most the board's max error); here each such
// corner is exact (a notched polygon and a circle), so a gap may read up to that error
// (5 µm by default) smaller than KiCad's on those corners.

#include <cmath>
#include <memory>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "hd/geometry.hpp"
#include "hd/polygon.hpp"

namespace hd {

enum class PadAttr { PTH, SMD, Connector, NPTH };
enum class PadShapeKind { Circle, Rect, Oval, Trapezoid, RoundRect, ChamferedRect, Custom };

// One custom-pad primitive, in the pad's own frame (before its rotation and position).
struct PadPrimitive {
    enum class Kind { Line, Arc, Circle, Rect, Poly };
    Kind kind = Kind::Line;
    Vec a, b, mid;            // Line a-b; Arc a-mid-b; Circle centre a, a point on it b; Rect corners a, b
    std::vector<Vec> pts;     // Poly
    std::vector<Vec> chords;  // Poly with arcs: the corners KiCad gives it (pts follows the arcs more closely)
    std::vector<Vec> sliver_pts;  // Poly with arcs: stored points for copper_sliver
    double width = 0;         // stroke width
    bool filled = false;      // Circle, Rect, Poly
    bool proxy = false;       // gr_bbox, gr_vector: not copper, but KiCad's mask margin check sees it
    bool approximate = false; // read as another shape (a note says so): KiCad's own checks can't use it
    const std::vector<Vec>& corners() const { return chords.empty() ? pts : chords; }  // KiCad's
    // The pair checks use the chords in pts. For the mask, replace each
    // range [begin, end) with KiCad's outline at its own tolerance.
    struct OutlineArc {
        std::size_t begin, end;
        Vec start, mid, finish;
    };
    std::vector<OutlineArc> arcs;
    std::vector<Vec> controls;  // first chord of a cubic, for the mask union
};

// Everything that shapes a pad's copper on one layer, in the pad's own frame (as in the
// file): size, the offset of the copper from the hole, and the shape's parameters.
struct PadGeom {
    PadShapeKind shape = PadShapeKind::Circle;
    Vec size;                 // nm
    Vec offset;               // copper centre relative to the pad position, unrotated
    Vec delta;                // trapezoid rect_delta
    double rratio = 0;        // round-rect radius ratio
    double chamfer_ratio = 0; // as the file gives it (KiCad doesn't limit it)
    unsigned chamfers = 0;    // bit 0 top left, 1 top right, 2 bottom left, 3 bottom right
    PadShapeKind anchor = PadShapeKind::Circle;  // custom pads: Circle or Rect
    int custom_spokes = 0;    // gr_vector proxies
    bool sliver_incomplete = false;  // unsupported custom pad primitive for copper_sliver
    std::vector<PadPrimitive> primitives;        // custom pads
    bool incomplete_primitives = false;
};

struct PadPart {
    Vec a, b;                 // point (a == b) or segment
    bool curved = false;      // an arc: geom (a and b are its ends)
    Arc geom;
    int poly = -1;            // >= 0: the core is PadCopper::polys[poly]
    double radius = 0;
    Vec mid{};                // an arc: the point KiCad draws it through
    bool rect = false;        // KiCad holds the polygon as a rectangle on the axes (SHAPE_RECT)
    bool stroke = false;      // a stroke: KiCad's SHAPE_SEGMENT even where a == b
};

// The copper of a pad on one layer, or of a graphic (graphic.hpp).
struct PadCopper {
    PadShapeKind kind = PadShapeKind::Circle;
    int custom_spokes = 0;
    // Keep the original custom shapes. KiCad joins them before it turns the pad.
    PadShapeKind anchor = PadShapeKind::Circle;
    std::vector<PadPrimitive> primitives;
    Vec size;                 // as given
    Vec offset;               // as given (pad frame)
    double chamfer_ratio = 0; // as given
    double rratio = 0;        // as given
    unsigned chamfers = 0;    // as given
    Vec delta;                // as given
    std::vector<PadPart> parts;
    std::vector<Polygon> polys;
    BBox box;                 // of all parts, radii included
    std::shared_ptr<const PadGeom> custom;  // before placement, for the connection width union
};

// How far solid copper reaches from a part's core. A filled circle with a stroke is a disc and a
// ring about its edge (as in KiCad): for the disc, the outer edge of that ring.
double solid_radius(const PadCopper& copper, const PadPart& part);

// KiCad's half of an integer size (C++ integer division, so odd sizes round toward zero).
inline double half_of(double v) { return std::trunc(v / 2); }

// KiCad's sine and cosine of an angle in degrees (EDA_ANGLE::Sin, Cos): exact at multiples of
// 45 degrees, std::sin and std::cos of the angle in radians otherwise.
double kicad_sin(double deg);
double kicad_cos(double deg);

// KiCad's RotatePoint of a point in whole nm about the origin, by an angle in degrees: rounded to
// whole nm, exact at multiples of 90 degrees.
Vec kicad_rotate(Vec p, double deg);

// The distance KiCad measures between two points given relative to a pad's centre after
// turning both by the pad's angle: each turned and rounded to whole nm (RotatePoint), the
// distance rounded too (VECTOR2I::EuclideanNorm). KiCad's annular width test measures a
// turned pad's ring this way, so a ring exactly at the minimum can come out 1 nm short.
double kicad_rotated_distance(Vec a, Vec b, double angle_deg);

// The copper of a pad at board position `pos` with board-frame rotation `angle_deg`.
PadCopper build_pad_copper(const PadGeom& g, Vec pos, double angle_deg);

// A drilled hole: every point within `radius` of segment a-b (a == b for a round hole).
struct HoleShape {
    Vec a, b;
    double radius = 0;
};
// KiCad's hole for drill size (x, y): round when !oblong, else a slot along the longer side,
// rotated with the pad. The hole is at the pad position (the copper offset doesn't move it).
HoleShape build_pad_hole(Vec drill, bool oblong, Vec pos, double angle_deg);

}  // namespace hd
