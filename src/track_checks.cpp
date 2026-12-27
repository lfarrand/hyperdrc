// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's track angle and track length, step for step. See track_checks.hpp.
#include "track_checks.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

#include "hd/geometry.hpp"
#include "hd/pad.hpp"
#include "hd/polygon.hpp"
#include "hd/polyset.hpp"
#include "kicad_arc.hpp"

namespace hd {

namespace {

using kicad_int::P;

constexpr double kDegree = std::numbers::pi / 180;  // EDA_ANGLE::DEGREES_TO_RADIANS

P to_p(Vec v) { return {std::llround(v.x), std::llround(v.y)}; }
Vec to_vec(P p) { return {static_cast<double>(p.x), static_cast<double>(p.y)}; }
P operator+(P a, P b) { return {a.x + b.x, a.y + b.y}; }
P operator-(P a, P b) { return {a.x - b.x, a.y - b.y}; }
P rotate(P p, double deg) { return to_p(kicad_rotate(to_vec(p), deg)); }

// VECTOR2D::Resize(1): a unit vector, exact on the axes and equal in x and y at 45 degrees; 0 for a
// track of no length.
Vec unit(P v) {
    if (v.x == 0 && v.y == 0) return {};
    const Vec d = to_vec(v);
    double x = std::numbers::sqrt2 / 2, y = x;
    if (std::abs(d.x) != std::abs(d.y)) {
        const double xx = d.x * d.x, yy = d.y * d.y, sum = xx + yy;
        x = std::sqrt(xx / sum);
        y = std::sqrt(yy / sum);
    }
    return {d.x < 0 ? -x : x, d.y < 0 ? -y : y};
}

// GetArcToSegmentCount for a whole circle.
int circle_segments(double radius, double max_error) {
    const double r = std::max(1.0, radius), err = std::max(1.0, max_error);
    const double increment = std::min(360.0 / 8, 180 / std::numbers::pi * std::acos(1.0 - err / r) * 2);
    return std::max(static_cast<int>(std::round(360.0 / increment)), 2);
}

// The segments of a round pad's circle: 16 at least, and a multiple of 8.
int pad_circle_segments(double radius, double max_error) { return (std::max(16, circle_segments(radius, max_error)) + 7) / 8 * 8; }

// CircleToEndSegmentDeltaRadius for an outer polygon.
std::int64_t radius_extension(std::int64_t radius, int count) {
    return std::llround(std::abs(static_cast<double>(radius) * (1 - 1 / std::cos(std::numbers::pi / count))));
}

// TransformCircleToPolygon, about the origin.
std::vector<P> circle_polygon(std::int64_t radius, double max_error, bool outside = false) {
    std::vector<P> out;
    const int count = pad_circle_segments(static_cast<double>(radius), max_error);
    const double delta = 360.0 / count;
    if (outside) radius += radius_extension(radius, count);
    for (double angle = delta / 2; angle < 360; angle += delta) out.push_back(rotate({radius, 0}, angle));
    return out;
}

// TransformOvalToPolygon: built along x from the origin, then turned and moved into place.
std::vector<P> oval_polygon(P start, P end, std::int64_t radius, double max_error, int minimum = 16, bool outside = false) {
    if ((end - start).x < 0) std::swap(start, end);
    const Vec along = to_vec(end - start);
    const double turn = -kicad_angle_deg(along);
    const std::int64_t len = std::llround(kicad_norm(along));
    const int count = std::max(minimum, circle_segments(static_cast<double>(radius), max_error));
    const int segments = (count + 7) / 8 * 8;
    const double delta = 360.0 / segments;
    const auto half_width = radius;
    if (outside) radius += radius_extension(radius, segments);
    std::vector<P> out{{len, radius}};
    for (double angle = delta / 2; angle < 180; angle += delta) out.push_back(rotate({0, radius}, angle) + P{len, 0});
    out.push_back({len, -radius});
    out.push_back({0, -radius});
    for (double angle = delta / 2; angle < 180; angle += delta) out.push_back(rotate({0, -radius}, angle));
    out.push_back({0, radius});
    if (radius > half_width) {
        // TransformOvalToPolygon clips the extended ends to the original
        // width before rotation. Only the combined outline needs this
        // outer shape, with dimensions limited to 500 mm.
        polyset::Region shape;
        for (P v : out) shape.outline.push_back({static_cast<std::int32_t>(v.x), static_cast<std::int32_t>(v.y)});
        const auto left = static_cast<std::int32_t>(-radius - 2);
        const auto right = static_cast<std::int32_t>(len + radius + 2);
        const auto r = static_cast<std::int32_t>(half_width);
        const polyset::Region box{{{left, r}, {left, -r}, {right, -r}, {right, r}}, {}};
        const auto clipped = polyset::combine(polyset::Op::Intersection, {shape}, {box});
        if (clipped.size() != 1) return {};
        out.clear();
        for (const auto& point : clipped.front().outline) out.push_back({point.x, point.y});
    }
    for (P& p : out) p = rotate(p, turn) + start;
    return out;
}

struct Corner {
    P at;
    std::int64_t radius = 0;
};

// CornerListToPolygon, for corners in clockwise order whose round ones are square: all that a round
// or chamfered rectangle has. False when a round corner is not.
bool corner_polygon(const std::vector<Corner>& corners, double max_error, bool outside, std::vector<P>& out) {
    auto sign = [](std::int64_t v) { return static_cast<std::int64_t>((v > 0) - (v < 0)); };
    const std::size_t n = corners.size();
    for (std::size_t i = 0; i < n; ++i) {
        const auto& [at, radius] = corners[i];
        if (!radius) {
            out.push_back(at);
            continue;
        }
        const P in = at - corners[(i + n - 1) % n].at, next = corners[(i + 1) % n].at - at;
        if (!((in.x == 0 && next.y == 0 && in.y != 0) || (in.y == 0 && next.x == 0 && in.x != 0))) return false;
        const P dir{sign(in.x), sign(in.y)};
        const P start{at.x - dir.x * radius, at.y - dir.y * radius};
        const P centre{start.x - dir.y * radius, start.y + dir.x * radius};
        // SEG::ReflectPoint across the diagonal. The point lies on the
        // incoming line. Halve its distance to the corner before mirroring.
        const auto reflect = [&](P p) {
            const P d = p - at;
            const auto half = kicad_int::rescale(1, d.x * dir.x + d.y * dir.y, 2);
            const P foot{at.x + (dir.x + dir.y) * half, at.y + (dir.y - dir.x) * half};
            return P{2 * foot.x - p.x, 2 * foot.y - p.y};
        };
        const int count = std::max(16, circle_segments(static_cast<double>(radius), max_error));
        const double step = 360.0 / count;
        double last = 90;
        while (last > step) last -= step;
        double angle = last == 0 ? step : (step + last) / 2, stop = 90;
        P origin = start - centre, end = at;
        if (!outside) {
            out.push_back(start);
            end = reflect(start);
        } else {
            // ERROR_OUTSIDE extends the arc and clips it against the two
            // straight sides. The incoming side is an infinite line.
            const auto extra = radius_extension(radius, count);
            origin = origin + P{dir.y * extra, -dir.x * extra};
            P prev = centre + origin;
            while (angle < stop) {
                const P pt = centre + rotate(origin, -angle);
                angle += step;
                if (dir.x * (pt.y - at.y) - dir.y * (pt.x - at.x) > 0) {
                    const P edge = pt - prev;
                    const auto t = dir.x ? at.y - prev.y : at.x - prev.x;
                    const auto extent = dir.x ? edge.y : edge.x;
                    const P cross = prev + P{kicad_int::rescale(t, edge.x, extent), kicad_int::rescale(t, edge.y, extent)};
                    out.push_back(cross);
                    out.push_back(pt);
                    end = reflect(cross);
                    break;
                }
                stop -= step;
                prev = pt;
            }
        }
        for (; angle < stop; angle += step) out.push_back(rotate(origin, -angle) + centre);
        out.push_back(end);
    }
    return true;
}

std::vector<P> rounded_polygon(const PadCopper& c, std::int64_t hx, std::int64_t hy, double max_error, bool outside) {
    const double shorter = std::min(c.size.x, c.size.y);
    const std::int64_t radius = std::llround(shorter * c.rratio);
    const unsigned chamfers = c.kind == PadShapeKind::ChamferedRect ? c.chamfers : 0;
    const std::int64_t chamfer = std::max<std::int64_t>(0, std::llround(c.chamfer_ratio * shorter));
    // Clockwise from the top left: the corner, its flag (PadGeom::chamfers) and the way the
    // edge before it and the edge after it run.
    const struct {
        P at;
        unsigned flag;
        P in, next;
    } square[4] = {{{-hx, -hy}, 1u, {0, -1}, {1, 0}},
                   {{hx, -hy}, 2u, {1, 0}, {0, 1}},
                   {{hx, hy}, 8u, {0, 1}, {-1, 0}},
                   {{-hx, hy}, 4u, {-1, 0}, {0, -1}}};
    std::vector<Corner> corners;
    for (const auto& s : square) {
        if (!(chamfers & s.flag)) {
            corners.push_back({s.at, radius});
        } else if (chamfer == 0) {
            corners.push_back({s.at, 0});
        } else {
            corners.push_back({{s.at.x - s.in.x * chamfer, s.at.y - s.in.y * chamfer}, 0});
            corners.push_back({{s.at.x + s.next.x * chamfer, s.at.y + s.next.y * chamfer}, 0});
        }
    }
    std::vector<P> out;
    if (!corner_polygon(corners, max_error, outside, out)) return {};
    return out;
}

// SHAPE_LINE_CHAIN_BASE::PointInside: crossings of a ray to the right, so of a rectangle's edges
// the left and the bottom one are inside and the right and the top one are not.
bool point_inside(const std::vector<P>& poly, P p) {
    if (poly.size() < 3) return false;
    bool inside = false;
    for (std::size_t i = 0; i < poly.size(); ++i) {
        const P a = poly[i], b = poly[(i + 1) % poly.size()];
        if ((a.y >= p.y) == (b.y >= p.y)) continue;
        if (p.x - a.x < kicad_int::rescale(b.x - a.x, p.y - a.y, b.y - a.y)) inside = !inside;
    }
    return inside;
}

// A custom pad's copper is the union of its anchor and primitives. KiCad makes a polygon of each,
// with chords inside the round ones, and joins them. Only near an edge can that union differ from
// the exact shape: by the chord error where it is round or has a line width, else by rounding.
PadHit custom_hit(const PadCopper& c, Vec p, double max_error) {
    bool near = false;
    for (const PadPart& part : c.parts) {
        double depth = 0;  // how far inside the part (negative: outside)
        double unsure = 2 * max_error + 2;
        if (part.poly >= 0) {
            const Polygon& poly = c.polys[static_cast<std::size_t>(part.poly)];
            double edge = kNoLimit;
            for (const auto& ring : poly.rings())
                for (std::size_t i = 0; i < ring.size(); ++i)
                    edge = std::min(edge, closest_segments(p, p, ring[i], ring[(i + 1) % ring.size()]).dist);
            depth = (poly.contains(p) ? edge : -edge) + part.radius;
            if (part.radius == 0) unsure = 2;
        } else if (part.curved) {
            depth = part.radius - closest_segment_arc(p, p, part.geom).dist;
        } else {
            depth = part.radius - closest_segments(p, p, part.a, part.b).dist;
        }
        if (depth > unsure) return PadHit::Yes;
        near = near || depth >= -unsure;
    }
    return near ? PadHit::Unsure : PadHit::No;
}

}  // namespace

std::optional<TrackJoint> track_joint(const Track& ta, const Track& tb) {
    const P a0 = to_p(ta.a), a1 = to_p(ta.b), b0 = to_p(tb.a), b1 = to_p(tb.b);
    const std::optional<P> at = kicad_int::intersection(a0, a1, b0, b1);
    if (!at) return std::nullopt;
    // Each direction points away from the joint when the joint is an end of the track. Else it is
    // the track's own, and an obtuse angle less 90 degrees is what KiCad reports.
    bool below_90 = false;
    auto direction = [&](P start, P end) {
        Vec d = unit(end - start);
        if (end == *at) d = d * -1;
        else if (!(start == *at)) below_90 = true;
        return d;
    };
    const Vec da = direction(a0, a1), db = direction(b0, b1);
    // Keep this dot product uncontracted (-ffp-contract=off) and unclamped to match KiCad 10.0.9
    // on x86-64 (EDA_ANGLE::Arccos(direction.Dot(other_direction))).
    double angle = std::acos(da.x * db.x + da.y * db.y) / kDegree;
    if (below_90 && angle > 90) angle -= 90;
    return TrackJoint{*at, angle};
}

bool joint_in_reach(const Track& t) {
    constexpr double kReach = 1e9;
    return std::abs(t.a.x) <= kReach && std::abs(t.a.y) <= kReach && std::abs(t.b.x) <= kReach && std::abs(t.b.y) <= kReach;
}

double track_length(const Track& t) {
    return std::trunc(t.arc ? kicad_arc_length(t.a, t.mid, t.b) : kicad_norm(t.b - t.a));
}

std::vector<P> pad_polygon(const PadCopper& c, Vec at, double angle, double max_error) {
    const std::int64_t hx = to_p({half_of(c.size.x), 0}).x, hy = to_p({half_of(c.size.y), 0}).x;
    const P centre = to_p(at) + rotate(to_p(c.offset), angle);  // PAD::ShapePos
    std::vector<P> out;
    switch (c.kind) {
        case PadShapeKind::Circle:
        case PadShapeKind::Oval: {
            if (hx == hy || c.kind == PadShapeKind::Circle) {
                out = circle_polygon(hx, max_error);
                for (P& p : out) p = p + centre;
                return out;
            }
            const std::int64_t r = std::min(hx, hy);
            const P half = rotate({hx - r, hy - r}, angle);
            return oval_polygon(centre - half, centre + half, r, max_error);
        }
        case PadShapeKind::Rect:
        case PadShapeKind::Trapezoid: {
            const bool trapezoid = c.kind == PadShapeKind::Trapezoid;
            const std::int64_t dx = trapezoid ? to_p({half_of(c.delta.x), 0}).x : 0, dy = trapezoid ? to_p({half_of(c.delta.y), 0}).x : 0;
            out = {{-hx + dy, -hy - dx}, {hx - dy, -hy + dx}, {hx + dy, hy - dx}, {-hx - dy, hy + dx}};
            break;
        }
        case PadShapeKind::RoundRect:
        case PadShapeKind::ChamferedRect: {
            out = rounded_polygon(c, hx, hy, max_error, false);
            break;
        }
        case PadShapeKind::Custom: return {};
    }
    for (P& p : out) p = rotate(p, angle) + centre;
    return out;
}

// PAD::BuildEffectivePolygon(ERROR_OUTSIDE) measures every layer from the hole centre.
std::optional<double> pad_bounding_diameter(const Pad& pad, double max_error) {
    double reach = std::round(std::max(pad.drill.x, pad.drill.y) / 2);
    for (const PadCopper& c : pad.copper) {
        if (c.kind == PadShapeKind::Circle) {
            const P offset = rotate(to_p(c.offset), pad.angle);
            for (P v : circle_polygon(to_p({half_of(c.size.x), 0}).x, max_error, true))
                reach = std::max(reach, std::round(kicad_norm(to_vec(v + offset))));
        } else if (c.kind == PadShapeKind::Rect || c.kind == PadShapeKind::Trapezoid) {
            for (P v : pad_polygon(c, pad.at, pad.angle, max_error))
                reach = std::max(reach, std::round(kicad_norm(to_vec(v) - pad.at)));
        } else {
            return std::nullopt;
        }
    }
    return 2 * reach;
}

namespace {
struct DrillSlot {
    P a, b;
    std::int64_t radius;
};

// PAD::BuildEffectiveShapes divides the drill vector by two with KiROUND.
// The circle's copper radius uses integer division instead.
DrillSlot drill_slot(const Pad& pad) {
    const P pos = to_p(pad.at);
    const auto hx = std::llround(pad.drill.x / 2), hy = std::llround(pad.drill.y / 2);
    const auto radius = pad.oblong ? std::min(hx, hy) : hx;
    const P half = pad.oblong ? rotate({hx - radius, hy - radius}, pad.angle) : P{};
    return {pos - half, pos + half, radius};
}

double ring_width(const std::vector<P>& poly, const DrillSlot& slot) {
    const auto& [slot_a, slot_b, half_width] = slot;
    // SEG::NearestPoint(const SEG&) in KiCad 10.0.9 (libs/kimath/src/geometry/seg.cpp).
    auto nearest_seg_point = [](P a0, P a1, P b0, P b1) -> P {
        if (const auto hit = kicad_int::intersection(a0, a1, b0, b1)) return *hit;
        const P o[4] = {
            kicad_int::nearest_point(b0, b1, a0),
            kicad_int::nearest_point(b0, b1, a1),
            kicad_int::nearest_point(a0, a1, b0),
            kicad_int::nearest_point(a0, a1, b1),
        };
        const P out[4] = {a0, a1, o[2], o[3]};
        const P from[4] = {a0, a1, b0, b1};
        int best = 0;
        std::int64_t best_d2 = std::numeric_limits<std::int64_t>::max();
        for (int i = 0; i < 4; ++i) {
            const P d = o[i] - from[i];
            const std::int64_t d2 = d.x * d.x + d.y * d.y;
            if (d2 < best_d2) {
                best_d2 = d2;
                best = i;
            }
        }
        return out[best];
    };

    // SHAPE_POLY_SET::NearestPoints(SHAPE_SEGMENT*) and VECTOR2I::EuclideanNorm.
    std::int64_t min_d2 = std::numeric_limits<std::int64_t>::max();
    P best_a{}, best_b{};
    for (std::size_t k = 0; k < poly.size(); ++k) {
        const P e0 = poly[k], e1 = poly[(k + 1) % poly.size()];
        const P pt_a = nearest_seg_point(e0, e1, slot_a, slot_b);
        P pt_b = kicad_int::nearest_point(slot_a, slot_b, pt_a);
        pt_b = pt_b + kicad_int::resize(pt_a - pt_b, half_width);
        const P d = pt_b - pt_a;
        const std::int64_t d2 = d.x * d.x + d.y * d.y;
        if (d2 < min_d2) {
            min_d2 = d2;
            best_a = pt_a;
            best_b = pt_b;
        }
    }
    return std::round(kicad_norm(to_vec(best_a - best_b)));
}

}  // namespace

std::optional<double> pad_annulus(const Pad& pad, int layer, double max_error) {
    if (!pad.has_hole()) return std::nullopt;
    const PadCopper& c = pad.copper_on(layer);
    constexpr double kPosReach = 1e9, kSizeReach = 5e8;
    if (std::max(std::abs(pad.at.x), std::abs(pad.at.y)) > kPosReach ||
        std::max({std::abs(c.offset.x), std::abs(c.offset.y), c.size.x, c.size.y,
                  std::abs(c.delta.x), std::abs(c.delta.y), pad.drill.x, pad.drill.y}) > kSizeReach)
        return std::nullopt;
    const std::vector<P> poly = pad_polygon(c, pad.at, pad.angle, max_error);
    if (poly.size() < 3) return std::nullopt;
    const P pos = to_p(pad.at);
    // SHAPE_POLY_SET::Collide(pos, 0): inside or on an outline edge.
    bool on_pad = point_inside(poly, pos);
    for (std::size_t k = 0; !on_pad && k < poly.size(); ++k)
        if (kicad_int::squared_distance(poly[k], poly[(k + 1) % poly.size()], pos) == 0) on_pad = true;
    if (!on_pad) return 0.0;

    return ring_width(poly, drill_slot(pad));
}

// DRC_TEST_PROVIDER_ANNULAR_WIDTH::getPadAnnulusPts. KiCad draws this pad
// inside its copper and the others outside, then subtracts their drill holes.
std::optional<double> combined_pad_annulus(const Pad& pad, int layer, const std::vector<const Pad*>& same, double max_error) {
    if (!pad.has_hole()) return std::nullopt;
    const P pos = to_p(pad.at);
    const DrillSlot slot = drill_slot(pad);
    PolySet copper, holes;
    const auto add = [&](PolySet& set, const std::vector<P>& points, P centre) {
        polyset::Ring ring;
        for (P v : points) {
            v = v + centre;
            // Limit coordinate differences before the integer distance tests.
            if (std::abs(v.x) > 500000000 || std::abs(v.y) > 500000000) return false;
            ring.push_back({static_cast<std::int32_t>(v.x), static_cast<std::int32_t>(v.y)});
        }
        set.push_back({std::move(ring), {}});
        return true;
    };
    const auto draw = [&](const Pad& p, bool other) {
        const auto& c = p.copper_on(layer);
        if (c.size.x < 2 || c.size.y < 2 || std::max({c.size.x, c.size.y, p.drill.x, p.drill.y}) > 5e8) return false;
        const P at = to_p(p.at);
        if (std::abs(at.x) > 500000000 || std::abs(at.y) > 500000000) return false;
        const P centre = at + rotate(to_p(c.offset), p.angle);
        if (c.kind == PadShapeKind::Circle || c.kind == PadShapeKind::Oval) {
            const auto hx = to_p({half_of(c.size.x), 0}).x, hy = to_p({half_of(c.size.y), 0}).x;
            if (c.kind == PadShapeKind::Circle || hx == hy) {
                if (!add(copper, circle_polygon(hx, max_error, other), centre)) return false;
            } else {
                const auto r = std::min(hx, hy);
                const P half = rotate({hx - r, hy - r}, p.angle);
                const auto oval = oval_polygon(centre - half, centre + half, r, max_error, 16, other);
                if (oval.empty() || !add(copper, oval, {})) return false;
            }
        } else if (c.kind == PadShapeKind::Rect || c.kind == PadShapeKind::Trapezoid) {
            // TransformTrapezoidToPolygon halves the size vector with rounding.
            const auto hx = std::llround(c.size.x / 2), hy = std::llround(c.size.y / 2);
            const auto dx = c.kind == PadShapeKind::Trapezoid ? std::llround(half_of(c.delta.x)) : 0;
            const auto dy = c.kind == PadShapeKind::Trapezoid ? std::llround(half_of(c.delta.y)) : 0;
            std::vector<P> corners{{-hx + dy, -hy - dx}, {hx - dy, -hy + dx}, {hx + dy, hy - dx}, {-hx - dy, hy + dx}};
            for (P& v : corners) v = rotate(v, p.angle);
            if (!add(copper, corners, centre)) return false;
        } else if (c.kind == PadShapeKind::RoundRect || c.kind == PadShapeKind::ChamferedRect) {
            auto corners = rounded_polygon(c, std::llround(c.size.x / 2), std::llround(c.size.y / 2), max_error, other);
            if (corners.empty()) return false;
            for (P& v : corners) v = rotate(v, p.angle);
            if (!add(copper, corners, centre)) return false;
        } else {
            return false;
        }
        if (!other || !p.has_hole()) return true;
        const DrillSlot hole = drill_slot(p);
        return add(holes, oval_polygon(hole.a, hole.b, hole.radius, max_error, 0), {});
    };
    if (!draw(pad, false)) return std::nullopt;
    for (const Pad* p : same)
        if (!draw(*p, true)) return std::nullopt;
    const auto outline = polyset::combine(polyset::Op::Difference, copper, holes);
    bool inside = false, boundary = false;
    double width = std::numeric_limits<double>::infinity();
    // NearestPoints on a polygon set visits all edges, including the holes.
    for (const auto& region : outline) {
        const auto visit = [&](const polyset::Ring& ring) {
            std::vector<P> points;
            for (const auto& q : ring) points.push_back({q.x, q.y});
            if (point_inside(points, pos)) inside = !inside;
            for (std::size_t i = 0; i < points.size(); ++i)
                if (kicad_int::squared_distance(points[i], points[(i + 1) % points.size()], pos) == 0) boundary = true;
            if (points.size() >= 3) width = std::min(width, ring_width(points, slot));
        };
        visit(region.outline);
        for (const auto& hole : region.holes) visit(hole);
    }
    if (!inside && !boundary) return 0;
    if (!std::isfinite(width)) return std::nullopt;
    return width;
}

PadHit pad_hit(const Pad& pad, P p, double max_error) {
    // The hole, first of all: SHAPE_SEGMENT::Collide with no clearance. Without one it is a point at
    // the pad's position.
    if (p == to_p(pad.at)) return PadHit::Yes;
    if (pad.has_hole() && closest_segments(to_vec(p), to_vec(p), pad.hole.a, pad.hole.b).dist < pad.hole.radius) return PadHit::Yes;
    // PAD::GetBoundingRadius, to whole nm: a point exactly on the far corner of a pad can be outside
    // it. Round shapes get a polygon outside the exact shape there, which no point in them reaches.
    const bool square = std::all_of(pad.copper.begin(), pad.copper.end(), [](const PadCopper& c) {
        return c.kind == PadShapeKind::Rect || c.kind == PadShapeKind::Trapezoid;
    });
    if (square) {
        double reach = 0;
        for (const PadCopper& c : pad.copper)
            for (P v : pad_polygon(c, pad.at, pad.angle, max_error)) reach = std::max(reach, std::round(kicad_norm(to_vec(v) - pad.at)));
        const Vec d = to_vec(p) - pad.at;
        if (d.x * d.x + d.y * d.y > reach * reach) return PadHit::No;
    }
    // Then every shape the pad has, also those of the layers the point is not on.
    bool unsure = false;
    for (const PadCopper& c : pad.copper) {
        PadHit hit = PadHit::No;
        const std::vector<P> poly = pad_polygon(c, pad.at, pad.angle, max_error);
        if (poly.empty()) {
            hit = custom_hit(c, to_vec(p), max_error);
        } else if (point_inside(poly, p)) {
            hit = PadHit::Yes;
        }
        if (hit == PadHit::Yes) return hit;
        unsure = unsure || hit == PadHit::Unsure;
    }
    return unsure ? PadHit::Unsure : PadHit::No;
}

PadFinder::PadFinder(const Board& board, double max_error) : board_(board), max_error_(max_error) {
    // A margin for what KiCad's polygons add to the exact shape: rounding only, but custom shapes
    // are not sure this near to it.
    const double margin = 2 * max_error + 4;
    for (std::size_t i = 0; i < board.pads.size(); ++i) {
        const Pad& p = board.pads[i];
        BBox box{p.at.x, p.at.y, p.at.x, p.at.y};
        auto add = [&](const BBox& b) {
            box = {std::min(box.minx, b.minx), std::min(box.miny, b.miny), std::max(box.maxx, b.maxx), std::max(box.maxy, b.maxy)};
        };
        for (const PadCopper& c : p.copper)
            if (!c.parts.empty()) add(c.box);
        if (p.has_hole()) add(segment_box(p.hole.a, p.hole.b, p.hole.radius));
        entries_.push_back({{box.minx - margin, box.miny - margin, box.maxx + margin, box.maxy + margin}, 0, static_cast<int>(i)});
    }
    std::sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) { return a.box.minx < b.box.minx; });
    double far = -kNoLimit;
    for (Entry& e : entries_) e.max_before = far = std::max(far, e.box.maxx);
}

PadHit PadFinder::at(P p, int layer) const {
    const Vec v = to_vec(p);
    PadHit found = PadHit::No;
    auto it = std::upper_bound(entries_.begin(), entries_.end(), v.x, [](double x, const Entry& e) { return x < e.box.minx; });
    while (it != entries_.begin()) {
        --it;
        if (it->max_before < v.x) break;  // nor does any pad before it reach the point
        if (it->box.maxx < v.x || it->box.miny > v.y || it->box.maxy < v.y) continue;
        const Pad& pad = board_.pads[static_cast<std::size_t>(it->pad)];
        if (!pad.on_layer(layer)) continue;
        const PadHit hit = pad_hit(pad, p, max_error_);
        if (hit == PadHit::Yes) return hit;
        if (hit == PadHit::Unsure) found = hit;
    }
    return found;
}

}  // namespace hd
