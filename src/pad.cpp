// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/pad.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "copper_builder.hpp"
#include "kicad_arc.hpp"

namespace hd {

namespace {

// KiCad's KiROUND: to nearest, halves away from zero.
double kiround(double v) { return std::round(v); }

// A pad's copper, in the pad's frame.
class Builder : public CopperBuilder {
public:
    Builder(Vec centre, double angle) : centre_(centre), angle_(angle) {}

    // Pad-frame point to board coordinates.
    Vec place(Vec p) const { return rotate_board(p, angle_) + centre_; }

    // An arc given in the pad's frame, which KiCad turns into a SHAPE_ARC there and then places.
    void primitive_arc(Vec s, Vec m, Vec e, double r) {
        const ArcPoints q = shape_arc_points(drawn_arc(s, m, e));
        const Vec a = place(q.start), b = place(q.end);
        const Vec mid = place(q.mid);
        Arc g;
        if ((make_arc(s, m, e, g) || (s.x == e.x && s.y == e.y)) && make_kicad_arc(a, mid, b, g))
            add({a, b, true, g, -1, r, mid, false});
        else segment(place(s), place(e), r);
    }

private:
    Vec centre_;
    double angle_;
};

// Rectangle corners in KiCad's order for half size (hx, hy) and trapezoid half delta td.
std::vector<Vec> rect_corners(double hx, double hy, Vec td) {
    return {{-hx - td.y, hy + td.x}, {hx + td.y, hy - td.x}, {hx - td.y, -hy + td.x}, {-hx + td.y, -hy - td.x}};
}

// A cut longer than any board: a ratio far over 1 (KiCad reads any) can't overflow later.
constexpr double kMaxChamfer = 1e9;

// Are the four corners, placed, those of a rectangle on the axes? KiCad then has a SHAPE_RECT, not
// a polygon (PAD::buildEffectiveShape). Without a width or a height it has fewer corners (a chain
// drops repeated points), and is a polygon.
bool on_axes(const std::vector<Vec>& c) {
    if (c[0].x == c[2].x || c[0].y == c[2].y) return false;
    return (c[0].y == c[1].y && c[1].x == c[2].x && c[2].y == c[3].y && c[3].x == c[0].x) ||
           (c[0].x == c[1].x && c[1].y == c[2].y && c[2].x == c[3].x && c[3].y == c[0].y);
}

// KiCad's chamfered rectangle (TransformRoundChamferedRectToPolygon), with its remaining
// round corners exact: each becomes a notch to the corner circle's centre in the polygon,
// plus that circle.
void chamfered_rect(Builder& out, Vec size, double radius, double ratio, unsigned chamfers) {
    const double hx = half_of(size.x), hy = half_of(size.y);
    const double shorter = std::min(size.x, size.y);
    const double chamfer = chamfers ? std::clamp(kiround(ratio * shorter), 0.0, kMaxChamfer) : 0.0;
    // Corners clockwise on screen from the top left, with KiCad's flag bit for each and the
    // unit vectors along the edges leaving it (towards the previous and next corner).
    struct Corner {
        Vec at;
        unsigned flag;
        Vec to_prev, to_next;
    };
    const Corner corners[4] = {{{-hx, -hy}, 1u, {0, 1}, {1, 0}},
                               {{hx, -hy}, 2u, {-1, 0}, {0, 1}},
                               {{hx, hy}, 8u, {0, -1}, {-1, 0}},
                               {{-hx, hy}, 4u, {1, 0}, {0, -1}}};
    std::vector<Vec> pts;
    std::vector<Vec> circles;
    for (const auto& c : corners) {
        if (chamfers & c.flag) {
            if (chamfer > 0) {
                pts.push_back(out.place(c.at + c.to_prev * chamfer));
                pts.push_back(out.place(c.at + c.to_next * chamfer));
            } else {
                pts.push_back(out.place(c.at));
            }
        } else if (radius > 0) {
            Vec centre = c.at + (c.to_prev + c.to_next) * radius;
            pts.push_back(out.place(c.at + c.to_prev * radius));
            pts.push_back(out.place(centre));
            pts.push_back(out.place(c.at + c.to_next * radius));
            circles.push_back(out.place(centre));
        } else {
            pts.push_back(out.place(c.at));
        }
    }
    out.polygon(std::move(pts), 0);
    for (Vec c : circles) out.point(c, radius);
}

void basic_shape(Builder& out, PadShapeKind shape, const PadGeom& g) {
    const Vec size = g.size;
    switch (shape) {
        case PadShapeKind::Circle:
            out.point(out.place({}), half_of(size.x));
            return;
        case PadShapeKind::Oval: {
            if (size.x == size.y) {
                out.point(out.place({}), half_of(size.x));
                return;
            }
            const double hx = half_of(size.x), hy = half_of(size.y);
            const double hw = std::min(hx, hy);
            const Vec half_len{hx - hw, hy - hw};
            out.segment(out.place(half_len * -1), out.place(half_len), hw);
            return;
        }
        case PadShapeKind::Rect:
        case PadShapeKind::Trapezoid:
        case PadShapeKind::RoundRect: {
            double r = shape == PadShapeKind::RoundRect ? kiround(std::min(size.x, size.y) * g.rratio) : 0;
            double hx = half_of(size.x), hy = half_of(size.y);
            Vec td{};
            if (r > 0) {
                hx -= r;
                hy -= r;
                constexpr double kMinLen = 100;  // KiCad: a round rect this close to a circle is one
                if (hx < kMinLen && hy < kMinLen) {
                    out.point(out.place({}), r);
                    return;
                }
            } else if (shape == PadShapeKind::Trapezoid) {
                td = {std::trunc(g.delta.x / 2), std::trunc(g.delta.y / 2)};
            }
            std::vector<Vec> pts = rect_corners(hx, hy, td);
            // PAD::buildEffectiveShape appends corners to SHAPE_LINE_CHAIN before
            // rotation. Append skips consecutive duplicates. CPoint wraps the
            // remaining points to draw four strokes. A zero-length stroke uses
            // a different distance calculation at a clearance limit (104070890).
            if (r > 0 && hx == 0) pts = {pts[0], pts[2], pts[0], pts[2]};
            if (r > 0 && hy == 0) pts = {pts[0], pts[1], pts[0], pts[0]};
            for (auto& p : pts) p = out.place(p);
            const bool rect = on_axes(pts);
            out.polygon(std::move(pts), r, rect);
            return;
        }
        case PadShapeKind::ChamferedRect:
            chamfered_rect(out, size, kiround(std::min(size.x, size.y) * g.rratio), g.chamfer_ratio, g.chamfers);
            return;
        case PadShapeKind::Custom:
            return;  // handled by the caller
    }
}

void primitive(Builder& out, const PadPrimitive& p) {
    const double hw = p.width / 2;
    switch (p.kind) {
        case PadPrimitive::Kind::Line:
            out.segment(out.place(p.a), out.place(p.b), hw);
            return;
        case PadPrimitive::Kind::Arc:
            out.primitive_arc(p.a, p.mid, p.b, hw);
            return;
        case PadPrimitive::Kind::Circle: {
            const double radius = length(p.b - p.a);
            // As EDA_SHAPE::makeEffectiveShapes: a disc and its stroke are two shapes, and the
            // stroke is a ring that KiCad measures from its centre line.
            if (p.filled) out.point(out.place(p.a), radius);
            if (hw > 0 || !p.filled) {
                // SHAPE_ARC::Rotate turns the two ends of the diameter separately.
                // Rebuild the ring after rounding them, as SHAPE_ARC::Move does.
                const Vec start = out.place(p.b);
                out.arc(start, out.place(p.a * 2 - p.b), start, hw);
            }
            return;
        }
        case PadPrimitive::Kind::Rect: {
            std::vector<Vec> pts{p.a, {p.b.x, p.a.y}, p.b, {p.a.x, p.b.y}};
            for (auto& v : pts) v = out.place(v);
            if (p.filled) {
                out.polygon(std::move(pts), hw);
            } else {
                for (std::size_t i = 0; i < 4; ++i) out.segment(pts[i], pts[(i + 1) % 4], hw);
            }
            return;
        }
        case PadPrimitive::Kind::Poly: {
            if (p.pts.empty()) return;
            std::vector<Vec> pts = p.pts;
            for (auto& v : pts) v = out.place(v);
            if (p.filled) {
                out.polygon(std::move(pts), hw);
            } else {
                for (std::size_t i = 0; i < pts.size(); ++i) out.segment(pts[i], pts[(i + 1) % pts.size()], hw);
            }
            return;
        }
    }
}

}  // namespace

PadCopper build_pad_copper(const PadGeom& g, Vec pos, double angle) {
    // The copper is centred on the pad position moved by its offset, turned with the pad.
    Builder out(pos + rotate_board(g.offset, angle), angle);
    if (g.shape == PadShapeKind::Custom) {
        PadGeom anchor = g;
        anchor.rratio = 0;
        basic_shape(out, g.anchor == PadShapeKind::Rect ? PadShapeKind::Rect : PadShapeKind::Circle, anchor);
        for (const auto& p : g.primitives)
            if (!p.proxy) primitive(out, p);
    } else {
        basic_shape(out, g.shape, g);
    }
    PadCopper c = out.take(g.shape);
    if (g.shape == PadShapeKind::Custom) c.custom = std::make_shared<PadGeom>(g);
    c.size = g.size;
    c.offset = g.offset;
    c.chamfer_ratio = g.chamfer_ratio;
    c.rratio = g.rratio;
    c.chamfers = g.chamfers;
    c.custom_spokes = g.custom_spokes;
    c.delta = g.delta;
    return c;
}

HoleShape build_pad_hole(Vec drill, bool oblong, Vec pos, double angle) {
    const double hx = half_of(drill.x), hy = half_of(drill.y);
    HoleShape h;
    Vec half_len{};
    if (!oblong) {
        h.radius = hx;
    } else {
        h.radius = std::min(hx, hy);
        half_len = {hx - h.radius, hy - h.radius};
    }
    half_len = rotate_board(half_len, angle);
    h.a = pos - half_len;
    h.b = pos + half_len;
    return h;
}

namespace {
// KiCad's M_SQRT1_2 (halving a double is exact, so this equals it).
constexpr double kSqrt1_2 = std::numbers::sqrt2 / 2;
}  // namespace

double solid_radius(const PadCopper& copper, const PadPart& part) {
    if (part.poly >= 0 || part.curved || part.a.x != part.b.x || part.a.y != part.b.y) return part.radius;
    double out = part.radius;
    for (const PadPart& ring : copper.parts)
        if (ring.curved && std::abs(ring.geom.sweep) >= 2 * std::numbers::pi && ring.geom.c.x == part.a.x && ring.geom.c.y == part.a.y &&
            ring.geom.r - ring.radius <= part.radius)
            out = std::max(out, ring.geom.r + ring.radius);
    return out;
}

double kicad_sin(double deg) {
    double d = std::fmod(deg, 360.0);
    if (d < 0) d += 360.0;
    if (d == 0.0 || d == 180.0) return 0.0;
    if (d == 45.0 || d == 135.0) return kSqrt1_2;
    if (d == 225.0 || d == 315.0) return -kSqrt1_2;
    if (d == 90.0) return 1.0;
    if (d == 270.0) return -1.0;
    return std::sin(d * (std::numbers::pi / 180.0));  // EDA_ANGLE::AsRadians: the constant first
}

double kicad_cos(double deg) {
    double d = std::fmod(deg, 360.0);
    if (d < 0) d += 360.0;
    if (d == 0.0) return 1.0;
    if (d == 180.0) return -1.0;
    if (d == 90.0 || d == 270.0) return 0.0;
    if (d == 45.0 || d == 315.0) return kSqrt1_2;
    if (d == 135.0 || d == 225.0) return -kSqrt1_2;
    return std::cos(d * (std::numbers::pi / 180.0));
}

Vec kicad_rotate(Vec p, double deg) {
    double d = std::fmod(deg, 360.0);
    if (d < 0) d += 360.0;
    if (d == 0.0) return p;
    if (d == 90.0) return {p.y, -p.x};
    if (d == 180.0) return {-p.x, -p.y};
    if (d == 270.0) return {-p.y, p.x};
    const double s = kicad_sin(d), c = kicad_cos(d);
    return {std::round(p.y * s + p.x * c), std::round(p.y * c - p.x * s)};  // KiROUND: half away from 0
}

double kicad_rotated_distance(Vec a, Vec b, double angle_deg) {
    const Vec ra = kicad_rotate(a, angle_deg), rb = kicad_rotate(b, angle_deg);
    const double x = std::abs(ra.x - rb.x), y = std::abs(ra.y - rb.y);
    if (x == y) return std::round(x * std::numbers::sqrt2);  // EuclideanNorm's 45 degree shortcut
    if (x == 0) return y;
    if (y == 0) return x;
    return std::round(std::hypot(x, y));
}

}  // namespace hd
