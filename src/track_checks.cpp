// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's track angle and track length, step for step. See track_checks.hpp.
#include "track_checks.hpp"
#include "connection_width.hpp"
#include <stdexcept>
#include <utility>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

#include "hd/geometry.hpp"
#include "hd/pad.hpp"
#include "hd/polygon.hpp"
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

}  // namespace

int arc_segments(double radius, double max_error, double degrees) {
    const double r = std::max(1.0, radius), err = std::max(1.0, max_error);
    const double increment = std::min(360.0 / 8, 180 / std::numbers::pi * std::acos(1.0 - err / r) * 2);
    return std::max(static_cast<int>(std::round(degrees / increment)), 2);
}

// Round up to a multiple of eight. A pad needs at least 16 segments.
static int circle_segments(double radius, double error, int minimum) {
    return (std::max(minimum, arc_segments(radius, error, 360)) + 7) / 8 * 8;
}

static double correction(double radius, double segments) {
    return std::round(std::abs(radius * (1 - 1 / std::cos(std::numbers::pi / std::max(3.0, segments)))));
}

// TransformCircleToPolygon, about the origin.
std::vector<P> circle_polygon(std::int64_t radius, double max_error, int minimum, bool outside) {
    std::vector<P> out;
    const int count = circle_segments(static_cast<double>(radius), max_error, minimum);
    const double delta = 360.0 / count;
    if (outside) radius += std::llround(correction(static_cast<double>(radius), count));
    for (double angle = delta / 2; angle < 360; angle += delta) out.push_back(rotate({radius, 0}, angle));
    return out;
}

// TransformOvalToPolygon: built along x from the origin, then turned and moved into place.
std::vector<P> oval_polygon(P start, P end, std::int64_t radius, double max_error, int minimum, bool outside) {
    if ((end - start).x < 0) std::swap(start, end);
    const auto halfwidth = radius;
    const Vec along = to_vec(end - start);
    const double turn = -kicad_angle_deg(along);
    const std::int64_t len = std::llround(kicad_norm(along));
    const int count = circle_segments(static_cast<double>(radius), max_error, minimum);
    const double delta = 360.0 / count;
    if (outside) radius += std::llround(correction(static_cast<double>(radius), count));
    std::vector<P> out{{len, radius}};
    for (double angle = delta / 2; angle < 180; angle += delta) out.push_back(rotate({0, radius}, angle) + P{len, 0});
    out.push_back({len, -radius});
    out.push_back({0, -radius});
    for (double angle = delta / 2; angle < 180; angle += delta) out.push_back(rotate({0, -radius}, angle));
    out.push_back({0, radius});
    if (outside) {
        // Cut the expanded ends at the true width before turning the oval.
        if (radius > INT32_MAX - 2) throw std::overflow_error("oval too wide for KiCad");
        const auto h = static_cast<std::int32_t>(halfwidth);
        const auto left = static_cast<std::int32_t>(-radius - 2);
        if (len + radius + 2 > INT32_MAX) throw std::overflow_error("track too long for KiCad");
        const auto right = static_cast<std::int32_t>(len + radius + 2);
        polyset::Ring ring;
        for (P p : out) ring.push_back({static_cast<std::int32_t>(p.x), static_cast<std::int32_t>(p.y)});
        const polyset::Ring box{{left, h}, {left, -h}, {right, -h}, {right, h}};
        const auto cut = polyset::combine(polyset::Op::Intersection, {{ring, {}}}, {{box, {}}});
        out.clear();
        if (!cut.empty())
            for (auto p : cut.front().outline) out.push_back({p.x, p.y});
    }
    for (P& p : out) p = rotate(p, turn) + start;
    return out;
}

namespace {

struct Corner {
    P at;
    std::int64_t radius = 0;
};

// CornerListToPolygon, for corners in clockwise order whose round ones are square: all that a round
// or chamfered rectangle has. False when a round corner is not.
bool corner_polygon(const std::vector<Corner>& corners, double max_error, std::vector<P>& out, bool outside) {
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
        // The arc's end: its start mirrored in the line from the corner to the centre
        // (SEG::ReflectPoint), the projection rounded to whole nm.
        // The projection is halfway along the diagonal. Do not square the
        // radius here. The reader also accepts sizes beyond KiCad's range.
        const P d = centre - at;
        const P foot{at.x + kicad_int::rescale(1, d.x, 2), at.y + kicad_int::rescale(1, d.y, 2)};
        P end{2 * foot.x - start.x, 2 * foot.y - start.y};

        const double step = 360.0 / std::max(16, arc_segments(static_cast<double>(radius), max_error, 360));
        double last = 90;
        while (last > step) last -= step;
        double angle = last == 0 ? step : (step + last) / 2, stop = 90;
        P origin = start - centre;
        if (outside) {
            // Clip the first chord at the incoming edge, then reflect the cut
            // in the corner bisector. Do not let the chord extend past the pad.
            const auto extra = std::llround(correction(static_cast<double>(radius), 360 / step));
            origin = origin + P{dir.y * extra, -dir.x * extra};
            P prev = origin + centre;
            end = at;
            while (angle < stop) {
                const P p = rotate(origin, -angle) + centre;
                angle += step;
                if (dir.x * (p.y - at.y) > dir.y * (p.x - at.x)) {
                    const P edge = p - prev;
                    const P cut = dir.x ? P{prev.x + kicad_int::rescale(edge.x, at.y - prev.y, edge.y), at.y}
                                        : P{at.x, prev.y + kicad_int::rescale(edge.y, at.x - prev.x, edge.x)};
                    out.push_back(cut);
                    out.push_back(p);
                    const auto proj = sign(d.x) * (cut.x - at.x) + sign(d.y) * (cut.y - at.y);
                    end = {2 * (at.x + kicad_int::rescale(proj, d.x, 2 * radius)) - cut.x,
                           2 * (at.y + kicad_int::rescale(proj, d.y, 2 * radius)) - cut.y};
                    break;
                }
                stop -= step;
                prev = p;
            }
        } else {
            out.push_back(start);
        }
        for (; angle < stop; angle += step) out.push_back(rotate(origin, -angle) + centre);
        out.push_back(end);
    }
    return true;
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

std::vector<P> pad_polygon(const PadCopper& c, Vec at, double angle, double max_error, bool outside) {
    const std::int64_t hx = to_p({half_of(c.size.x), 0}).x, hy = to_p({half_of(c.size.y), 0}).x;
    const P centre = to_p(at) + rotate(to_p(c.offset), angle);  // PAD::ShapePos
    std::vector<P> out;
    switch (c.kind) {
        case PadShapeKind::Circle:
        case PadShapeKind::Oval: {
            if (hx == hy || c.kind == PadShapeKind::Circle) {
                out = circle_polygon(hx, max_error, 16, outside);
                for (P& p : out) p = p + centre;
                return out;
            }
            const std::int64_t r = std::min(hx, hy);
            const P half = rotate({hx - r, hy - r}, angle);
            return oval_polygon(centre - half, centre + half, r, max_error, 16, outside);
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
            if (!corner_polygon(corners, max_error, out, outside)) return {};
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
            for (P v : circle_polygon(to_p({half_of(c.size.x), 0}).x, max_error, 16, true))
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

    // PAD::BuildEffectiveShapes: integer slot segment and half width.
    const std::int64_t hx = to_p({half_of(pad.drill.x), 0}).x;
    const std::int64_t hy = to_p({half_of(pad.drill.y), 0}).x;
    const std::int64_t half_width = pad.oblong ? std::min(hx, hy) : hx;
    const P half_len = pad.oblong ? rotate({hx - half_width, hy - half_width}, pad.angle) : P{0, 0};
    const P slot_a = pos - half_len, slot_b = pos + half_len;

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

namespace {

constexpr double high_def = 5000;  // ARC_HIGH_DEF, independent of the project setting

polyset::Point checked(P p) {
    if (!std::in_range<std::int32_t>(p.x) || !std::in_range<std::int32_t>(p.y))
        throw std::overflow_error("copper outside the KiCad coordinate range");
    return {static_cast<std::int32_t>(p.x), static_cast<std::int32_t>(p.y)};
}

polyset::Ring ring_of(const std::vector<P>& points, P offset = {}) {
    polyset::Ring ring;
    for (P p : points) {
        const auto q = checked(p + offset);
        if (ring.empty() || q != ring.back()) ring.push_back(q);
    }
    return ring;
}

// TransformArcToPolygon and ConvertArcToPolyline. The centre comes from the
// chord and sagitta here. It need not be the centre used in a clearance test.
polyset::Ring arc_polygon(Vec a, Vec mid, Vec b, double width) {
    if (cross(mid - a, b - a) < 0) std::swap(a, b);
    const double chord = length(b - a);
    const double rise = chord ? cross(mid - a, b - a) / chord : 0;
    const double distance = std::round(closest_segments(mid, mid, a, b).dist);
    if (distance <= 1 || rise <= 0)
        return ring_of(oval_polygon(to_p(a), to_p(b), std::llround(half_of(width + (distance <= 1 ? distance : 0))),
                                    high_def, 0, true));
    const Vec u{(b.x - a.x) / chord, (b.y - a.y) / chord}, normal{-u.y, u.x};
    const double half = chord / 2, radius = (half * half + rise * rise) / (2 * rise);
    const double offset = radius - rise, r = half_of(width);
    const double base = 2 * std::asin(std::min(half / radius, 1.0));
    const double angle = rise > radius ? 2 * std::numbers::pi - base : base;
    const double degrees = angle / kDegree;
    std::vector<P> points;
    auto append = [&](Vec p) {
        if (!(std::abs(p.x) <= INT32_MAX && std::abs(p.y) <= INT32_MAX))
            throw std::overflow_error("arc outside the KiCad coordinate range");
        points.push_back(to_p(p));
    };
    auto cap = [&](Vec at, double start) {
        const int n = r >= high_def ? arc_segments(r, high_def, 180) + 1 : 2;
        const double delta = 180.0 / n, outer = r + correction(r, n * 2);
        auto put = [&](double t, double size) { append(at + Vec{kicad_cos(t), kicad_sin(t)} * size); };
        put(start, r);
        double t = start + delta / 2;
        for (int i = 0; i < n; ++i, t += delta) put(t, outer);
        put(start + 180, r);
    };
    auto side = [&](bool outside) {
        const double size = outside ? radius + r : radius - r;
        const double rounded = std::round(std::min(size, static_cast<double>(INT32_MAX)));
        const int n = rounded >= high_def ? arc_segments(rounded, high_def, degrees) + 1 : 2;
        const double delta = angle / n;
        auto put = [&](double t, double effective) {
            const double along = effective * std::sin(t) * (outside ? 1 : -1);
            append((a + b) * 0.5 + u * along + normal * (offset - effective * std::cos(t)));
        };
        if (outside) {
            const double outer = size + correction(rounded, std::round(n * 360.0 / degrees));
            put(-angle / 2, size);
            for (int i = 0; i < n; ++i) put(-angle / 2 + delta * (i + 0.5), outer);
            put(angle / 2, size);
        } else {
            for (int i = 0; i <= n; ++i) put(-angle / 2 + delta * i, size);
        }
    };
    cap(a, kicad_angle_deg(u * (-half / radius) - normal * (offset / radius)) - 180);
    side(true);
    cap(b, kicad_angle_deg(u * (half / radius) - normal * (offset / radius)));
    if (radius > r) side(false);
    return ring_of(points);
}

}  // namespace

polyset::Ring copper_ring(const std::vector<Vec>& points) {
    polyset::Ring ring;
    for (Vec p : points) ring.push_back(checked(to_p(p)));
    return ring;
}

polyset::Ring track_outline(const Track& t) {
    if (t.arc) return arc_polygon(t.a, t.mid, t.b, t.width);
    return ring_of(oval_polygon(to_p(t.a), to_p(t.b), std::llround(half_of(t.width)), high_def, 0, true));
}

polyset::Ring via_outline(const Via& v) {
    return ring_of(circle_polygon(std::llround(half_of(v.size)), high_def, 0, true), to_p(v.at));
}

// PAD::MergePrimitivesAsPolygon. Join the primitives in the pad frame.
// Rotate only after the union, then inflate for ERROR_OUTSIDE.
std::vector<polyset::Ring> custom_outlines(const PadCopper& c, Vec at, double angle, double error, bool outside) {
    const auto& g = *c.custom;
    const auto hx = half_of(g.size.x), hy = half_of(g.size.y);
    PolySet anchor, parts;
    auto circle = [&](Vec centre, double radius, bool outer) {
        return ring_of(circle_polygon(std::llround(radius), error, 0, outer), to_p(centre));
    };
    if (g.anchor == PadShapeKind::Rect) {
        const auto x = g.size.x - hx, y = g.size.y - hy;
        anchor.push_back({copper_ring({{-hx, -hy}, {x, -hy}, {x, y}, {-hx, y}}), {}});
    } else {
        anchor.push_back({circle({}, hx, outside), {}});
    }
    auto stroke = [&](Vec a, Vec b, double w) {
        parts.push_back({ring_of(oval_polygon(to_p(a), to_p(b), std::llround(half_of(w)), error, 0, outside)), {}});
    };
    for (const auto& p : g.primitives) {
        using Kind = PadPrimitive::Kind;
        if (p.kind == Kind::Arc || p.approximate) throw std::runtime_error("unsupported custom pad curve");
        if (p.kind == Kind::Line) {
            stroke(p.a, p.b, p.width);
        } else if (p.kind == Kind::Circle) {
            const auto radius = std::round(kicad_norm(p.b - p.a)), half = half_of(p.width);
            const bool hole = !p.filled && radius > half;
            polyset::Region region{circle(p.a, radius + (hole ? p.width - half : half), outside), {}};
            if (hole) region.holes.push_back(circle(p.a, radius - half, !outside));
            for (auto& ring : polyset::fracture({std::move(region)})) parts.push_back({std::move(ring), {}});
        } else {
            const bool rect = p.kind == Kind::Rect;
            const auto points = rect ? std::vector<Vec>{p.a, {p.b.x, p.a.y}, p.b, {p.a.x, p.b.y}} : p.pts;
            if (p.filled) {
                PolySet shape{{copper_ring(points), {}}};
                if (!rect && p.width > 0) {
                    const double dist = half_of(p.width) + (outside ? error : 0);
                    if (!(dist >= 0 && dist <= INT32_MAX && error >= 0 && error <= INT32_MAX))
                        throw std::overflow_error("custom pad stroke outside the KiCad coordinate range");
                    shape = polyset::offset(shape, static_cast<std::int32_t>(dist),
                                            polyset::Join::Round, static_cast<std::int32_t>(error));
                }
                for (auto& part : shape) parts.push_back(std::move(part));
            }
            if (!p.filled || (rect && p.width > 0))
                for (std::size_t i = 0; i < points.size(); ++i) stroke(points[i], points[(i + 1) % points.size()], p.width);
        }
    }
    const auto local = polyset::combine(polyset::Op::Union, anchor, polyset::simplify(std::move(parts)));
    const auto centre = to_p(at) + rotate(to_p(c.offset), angle);
    PolySet placed;
    for (auto& ring : polyset::fracture(local)) {
        for (auto& p : ring) p = checked(rotate({p.x, p.y}, angle) + centre);
        placed.push_back({std::move(ring), {}});
    }
    if (outside) placed = polyset::offset(placed, 5000);
    return polyset::fracture(std::move(placed));
}

std::vector<polyset::Ring> pad_outlines(const Pad& pad, int layer, double error) {
    const auto& c = pad.copper_on(layer);
    if (c.custom) return custom_outlines(c, pad.at, pad.angle, error, true);
    auto r = ring_of(pad_polygon(c, pad.at, pad.angle, high_def, true));
    if (r.empty()) throw std::runtime_error("invalid pad outline");
    return {std::move(r)};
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
