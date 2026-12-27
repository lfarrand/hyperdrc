// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/pad.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "kicad_arc.hpp"

namespace hd {

namespace {

// KiCad's KiROUND: to nearest, halves away from zero.
double kiround(double v) { return std::round(v); }

void grow(BBox& b, const BBox& o, bool& first) {
    if (first) {
        b = o;
        first = false;
        return;
    }
    b.minx = std::min(b.minx, o.minx);
    b.miny = std::min(b.miny, o.miny);
    b.maxx = std::max(b.maxx, o.maxx);
    b.maxy = std::max(b.maxy, o.maxy);
}

class Builder {
public:
    Builder(Vec centre, double angle) : centre_(centre), angle_(angle) {}

    // Pad-frame point to board coordinates.
    Vec place(Vec p) const { return rotate_board(p, angle_) + centre_; }

    void point(Vec p, double r) { add({p, p, false, {}, -1, r, true, false}); }
    void segment(Vec a, Vec b, double r) { add({a, b, false, {}, -1, r, false, false}); }
    // An arc given in the pad's frame, which KiCad turns into a SHAPE_ARC there and then places.
    void arc(Vec s, Vec m, Vec e, double r) {
        const ArcPoints q = shape_arc_points(drawn_arc(s, m, e));
        const Vec a = place(q.start), b = place(q.end);
        Arc g;
        if ((make_arc(s, m, e, g) || (s.x == e.x && s.y == e.y)) && make_kicad_arc(a, place(q.mid), b, g)) add({a, b, true, g, -1, r, false, false});
        else segment(place(s), place(e), r);
    }
    // A whole ring starting at `start` (KiCad's SHAPE_ARC(centre, end point, 360 degrees): its
    // ends, where creepage tests the end caps, are the circle's end point).
    void full_circle_ring(Vec c, Vec start, double r) {
        Arc g = full_circle(c, length(start - c));
        g.mid = c * 2 - start;
        g.a0 = std::atan2(start.y - c.y, start.x - c.x);
        g.s = g.e = start;
        add({g.s, g.e, true, g, -1, r, false, false});
    }
    void polygon(std::vector<Vec> pts, double r, bool axis_rect = false) {
        out_.polys.emplace_back(std::vector<std::vector<Vec>>{std::move(pts)});
        PadPart p;
        p.a = p.b = out_.polys.back().rings()[0].empty() ? Vec{} : out_.polys.back().rings()[0][0];
        p.poly = static_cast<int>(out_.polys.size()) - 1;
        p.radius = r;
        p.axis_rect = axis_rect;
        add(p);
    }

    PadCopper take(PadShapeKind kind) {
        out_.kind = kind;
        return std::move(out_);
    }

private:
    Vec centre_;
    double angle_;
    PadCopper out_;
    bool first_ = true;

    void add(const PadPart& p) {
        BBox b;
        if (p.poly >= 0) {
            const BBox& pb = out_.polys[static_cast<std::size_t>(p.poly)].box();
            b = {pb.minx - p.radius, pb.miny - p.radius, pb.maxx + p.radius, pb.maxy + p.radius};
        } else if (p.curved) {
            b = arc_box(p.geom, p.radius);
        } else {
            b = segment_box(p.a, p.b, p.radius);
        }
        grow(out_.box, b, first_);
        out_.parts.push_back(p);
    }
};

// Rectangle corners in KiCad's order for half size (hx, hy) and trapezoid half delta td.
std::vector<Vec> rect_corners(double hx, double hy, Vec td) {
    return {{-hx - td.y, hy + td.x}, {hx + td.y, hy - td.x}, {hx - td.y, -hy + td.x}, {-hx + td.y, -hy - td.x}};
}

// KiCad's chamfered rectangle (TransformRoundChamferedRectToPolygon), with its remaining
// round corners exact: each becomes a notch to the corner circle's centre in the polygon,
// plus that circle.
void chamfered_rect(Builder& out, Vec size, double radius, double ratio, unsigned chamfers) {
    const double hx = half_of(size.x), hy = half_of(size.y);
    const double shorter = std::min(size.x, size.y);
    const double chamfer = chamfers ? std::max(0.0, kiround(ratio * shorter)) : 0.0;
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
            // PAD::buildEffectiveShape: when the four turned corners form an axis-aligned
            // rectangle, KiCad builds a SHAPE_RECT instead of a SHAPE_SIMPLE polygon.
            const bool axis_rect =
                (pts[0].y == pts[1].y && pts[1].x == pts[2].x && pts[2].y == pts[3].y && pts[3].x == pts[0].x) ||
                (pts[0].x == pts[1].x && pts[1].y == pts[2].y && pts[2].x == pts[3].x && pts[3].y == pts[0].y);
            out.polygon(std::move(pts), r, axis_rect);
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
            out.arc(p.a, p.mid, p.b, hw);
            return;
        case PadPrimitive::Kind::Circle: {
            const double radius = length(p.b - p.a);
            if (p.filled) {
                out.point(out.place(p.a), radius + hw);
                if (hw > 0 && kicad_large_circle(radius)) out.full_circle_ring(out.place(p.a), out.place(p.b), hw);
            } else out.full_circle_ring(out.place(p.a), out.place(p.b), hw);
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
        for (const auto& p : g.primitives) primitive(out, p);
    } else {
        basic_shape(out, g.shape, g);
    }
    PadCopper c = out.take(g.shape);
    c.size = g.size;
    c.offset = g.offset;
    c.chamfer_ratio = g.chamfer_ratio;
    c.rratio = g.rratio;
    c.chamfers = g.chamfers;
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
