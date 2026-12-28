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
#include "hd/polyset.hpp"
#include "kicad_arc.hpp"
#include "kicad_collide.hpp"
#include "kicad_poly.hpp"

namespace hd {

namespace {

using kicad_int::P;

constexpr double kDegree = std::numbers::pi / 180;  // EDA_ANGLE::DEGREES_TO_RADIANS

P to_p(Vec v) { return {std::llround(v.x), std::llround(v.y)}; }
Vec to_vec(P p) { return {static_cast<double>(p.x), static_cast<double>(p.y)}; }
P operator+(P a, P b) { return {a.x + b.x, a.y + b.y}; }
P operator-(P a, P b) { return {a.x - b.x, a.y - b.y}; }
P rotate(P p, double deg) { return to_p(kicad_rotate(to_vec(p), deg)); }

// Precomputes the exact trigonometric terms of kicad_rotate once per polygon.
struct Rotator {
    int quarter = -1;
    double s = 0, c = 1;

    explicit Rotator(double deg) {
        double d = std::fmod(deg, 360.0);
        if (d < 0) d += 360.0;
        if (d == 0.0) quarter = 0;
        else if (d == 90.0) quarter = 1;
        else if (d == 180.0) quarter = 2;
        else if (d == 270.0) quarter = 3;
        else {
            s = kicad_sin(d);
            c = kicad_cos(d);
        }
    }

    P operator()(P p) const {
        if (quarter == 0) return p;
        if (quarter == 1) return {p.y, -p.x};
        if (quarter == 2) return {-p.x, -p.y};
        if (quarter == 3) return {-p.y, p.x};
        const double x = static_cast<double>(p.x), y = static_cast<double>(p.y);
        return {std::llround(y * s + x * c), std::llround(y * c - x * s)};
    }
};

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

// CircleToEndSegmentDeltaRadius for an outer polygon.
std::int64_t radius_extension(std::int64_t radius, int count) {
    return std::llround(std::abs(static_cast<double>(radius) * (1 - 1 / std::cos(std::numbers::pi / count))));
}

// TransformCircleToPolygon, about the origin.
std::vector<P> circle_polygon(std::int64_t radius, double max_error, int minimum, bool outside) {
    std::vector<P> out;
    const int count = circle_segments(static_cast<double>(radius), max_error, minimum);
    const double delta = 360.0 / count;
    if (outside) radius += radius_extension(radius, count);
    for (double angle = delta / 2; angle < 360; angle += delta) out.push_back(rotate({radius, 0}, angle));
    return out;
}

// TransformOvalToPolygon: built along x from the origin, then turned and moved into place.
static std::vector<P> local_oval(std::int64_t len, std::int64_t radius, double max_error, int minimum, bool outside) {
    const auto halfwidth = radius;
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
    return out;
}

template <class Make>
static std::vector<P> placed_oval(P start, P end, Make make) {
    if (end.x < start.x) std::swap(start, end);
    const Vec along = to_vec(end - start);
    const Rotator rot(-kicad_angle_deg(along));
    const std::int64_t len = std::llround(kicad_norm(along));
    auto out = make(len);
    for (P& p : out) p = rot(p) + start;
    return out;
}

std::vector<P> oval_polygon(P start, P end, std::int64_t radius, double max_error, int minimum, bool outside) {
    return placed_oval(start, end, [&](std::int64_t len) { return local_oval(len, radius, max_error, minimum, outside); });
}

namespace {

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
        const int count = std::max(16, arc_segments(static_cast<double>(radius), max_error, 360));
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
    const std::int64_t chamfer = std::llround(std::clamp(c.chamfer_ratio * shorter, 0.0, 1e9));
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
            depth = solid_radius(c, part) - closest_segments(p, p, part.a, part.b).dist;
        }
        if (depth > unsure) return PadHit::Yes;
        near = near || depth >= -unsure;
    }
    return near ? PadHit::Unsure : PadHit::No;
}

}  // namespace

bool inside_pad_polygon(const std::vector<P>& poly, P p) { return point_inside(poly, p); }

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

namespace {
enum class PadOutline { HitTest, OutsideHitTest, Annulus, Neighbour };

std::vector<P> pad_outline(const PadCopper& c, Vec at, double angle, double max_error, PadOutline use) {
    // For the annular ring, PAD::TransformShapeToPolygon halves a VECTOR2I
    // for rectangles and trapezoids. It rounds both components. Circle and
    // oval radii and trapezoid deltas use integer division instead.
    const bool truncate = use == PadOutline::HitTest || use == PadOutline::OutsideHitTest ||
                          c.kind == PadShapeKind::Circle || c.kind == PadShapeKind::Oval;
    const auto half_size = [truncate](double size) { return std::llround(truncate ? half_of(size) : size / 2); };
    const std::int64_t hx = half_size(c.size.x), hy = half_size(c.size.y);
    const bool outside = use == PadOutline::Neighbour || use == PadOutline::OutsideHitTest;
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
            out = rounded_polygon(c, hx, hy, max_error, outside);
            break;
        }
        case PadShapeKind::Custom: return {};
    }
    const Rotator rot(angle);
    for (P& p : out) p = rot(p) + centre;
    return out;
}

}  // namespace

std::vector<P> pad_polygon(const PadCopper& c, Vec at, double angle, double max_error, bool outside) {
    return pad_outline(c, at, angle, max_error, outside ? PadOutline::OutsideHitTest : PadOutline::HitTest);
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
    std::vector<std::pair<Vec, Vec>> edges;
    edges.reserve(poly.size());
    for (std::size_t i = 0; i < poly.size(); ++i)
        edges.emplace_back(to_vec(poly[i]), to_vec(poly[(i + 1) % poly.size()]));
    return kicad_poly::annulus_edges(edges, to_vec(slot.a), to_vec(slot.b), static_cast<double>(slot.radius));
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
    const std::vector<P> poly = pad_outline(c, pad.at, pad.angle, max_error, PadOutline::Annulus);
    if (poly.size() < 3) return std::nullopt;
    const P pos = to_p(pad.at);
    // SHAPE_POLY_SET::Collide(pos, 0): inside or on an outline edge.
    bool on_pad = kicad_int::point_inside(poly, pos);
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
    const auto add = [&](PolySet& set, const std::vector<P>& points) {
        polyset::Ring ring;
        for (P v : points) {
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
        const auto use = other ? PadOutline::Neighbour : PadOutline::Annulus;
        const auto points = pad_outline(c, p.at, p.angle, max_error, use);
        if (points.empty() || !add(copper, points)) return false;
        if (!other || !p.has_hole()) return true;
        const DrillSlot hole = drill_slot(p);
        return add(holes, oval_polygon(hole.a, hole.b, hole.radius, max_error, 0));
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
            if (kicad_int::point_inside(points, pos)) inside = !inside;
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

namespace {

constexpr double high_def = 5000;  // ARC_HIGH_DEF, independent of the project setting

polyset::Point checked(P p) {
    if (!std::in_range<std::int32_t>(p.x) || !std::in_range<std::int32_t>(p.y))
        throw std::overflow_error("copper outside the KiCad coordinate range");
    return {static_cast<std::int32_t>(p.x), static_cast<std::int32_t>(p.y)};
}

polyset::Ring ring_of(const std::vector<P>& points, P offset = {}) {
    polyset::Ring ring;
    ring.reserve(points.size());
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
    ring.reserve(points.size());
    for (Vec p : points) ring.push_back(checked(to_p(p)));
    return ring;
}

polyset::Ring track_outline(const Track& t, OutlineCache* cache) {
    if (t.arc) return arc_polygon(t.a, t.mid, t.b, t.width);
    const std::int64_t radius = std::llround(half_of(t.width));
    if (!cache || radius <= 0)
        return ring_of(oval_polygon(to_p(t.a), to_p(t.b), radius, high_def, 0, true));
    P start = to_p(t.a), end = to_p(t.b);
    if (end.x < start.x) std::swap(start, end);
    const Vec along = to_vec(end - start);
    const Rotator rot(-kicad_angle_deg(along));
    const std::int64_t len = std::llround(kicad_norm(along));
    if (len == 0) {
        auto it = cache->tracks_zero.find(radius);
        if (it == cache->tracks_zero.end())
            it = cache->tracks_zero.emplace(radius, local_oval(0, radius, high_def, 0, true)).first;
        polyset::Ring ring;
        ring.reserve(it->second.size());
        for (P p : it->second) {
            const auto q = checked(rot(p) + start);
            if (ring.empty() || q != ring.back()) ring.push_back(q);
        }
        return ring;
    }
    auto it = cache->tracks.find(radius);
    if (it == cache->tracks.end()) {
        const int count = circle_segments(static_cast<double>(radius), high_def, 0);
        const std::int64_t expanded = radius + std::llround(correction(static_cast<double>(radius), count));
        if (expanded > INT32_MAX - 2) throw std::overflow_error("oval too wide for KiCad");
        if (len + expanded + 2 > INT32_MAX) throw std::overflow_error("track too long for KiCad");
        it = cache->tracks.emplace(radius, OutlineCache::TrackTemplate{local_oval(1, radius, high_def, 0, true), expanded}).first;
    } else if (len + it->second.expanded + 2 > INT32_MAX) {
        throw std::overflow_error("track too long for KiCad");
    }
    const std::int64_t shift = len - 1;
    polyset::Ring ring;
    ring.reserve(it->second.points.size());
    for (P p : it->second.points) {
        if (p.x >= 1) p.x += shift;
        const auto q = checked(rot(p) + start);
        if (ring.empty() || q != ring.back()) ring.push_back(q);
    }
    return ring;
}

polyset::Ring via_outline(const Via& v, int layer, OutlineCache* cache) {
    const double size = layer >= 0 ? v.size_on(layer) : v.size;
    const auto radius = std::llround(half_of(size));
    if (!cache) return ring_of(circle_polygon(radius, high_def, 0, true), to_p(v.at));
    auto it = cache->vias.find(radius);
    if (it == cache->vias.end())
        it = cache->vias.emplace(radius, circle_polygon(radius, high_def, 0, true)).first;
    return ring_of(it->second, to_p(v.at));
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
        if (p.proxy) continue;
        using Kind = PadPrimitive::Kind;
        if (p.approximate || !p.chords.empty()) throw std::runtime_error("unsupported custom pad curve");
        // EDA_SHAPE can exchange the ends and recompute the midpoint.
        Vec mid = p.mid;
        if (p.kind == Kind::Line || (p.kind == Kind::Arc && !kicad_poly::shape_arc(p.a, mid, p.b))) {
            stroke(p.a, p.b, p.width);
        } else if (p.kind == Kind::Arc) {
            if (!kicad_poly::fits(p.a) || !kicad_poly::fits(mid) || !kicad_poly::fits(p.b) || p.width > kicad_poly::kReach)
                throw std::overflow_error("custom pad arc outside the supported coordinate range");
            // The width test draws outside the stroke, the hit test inside.
            const auto side = outside ? kicad_poly::Error::Outside : kicad_poly::Error::Inside;
            parts.push_back({copper_ring(kicad_poly::arc(p.a, mid, p.b, p.width, error, side)), {}});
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
        } else if (kicad_int::point_inside(poly, p)) {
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
