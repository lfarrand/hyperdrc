// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// See kicad_poly.hpp. The function names in the comments are KiCad 10.0.9's.
#include "kicad_poly.hpp"

#include "hd/polyset.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <set>

#include "kicad_arc.hpp"
#include "kicad_int.hpp"
#include "kicad_shapes.hpp"

namespace hd::kicad_poly {

namespace {

constexpr double kPi = std::numbers::pi;
constexpr double kInf = std::numeric_limits<double>::infinity();

Vec rounded(Vec p) { return {std::round(p.x), std::round(p.y)}; }
bool same(Vec a, Vec b) { return a.x == b.x && a.y == b.y; }
kicad_int::P ip(Vec v) { return {std::llround(v.x), std::llround(v.y)}; }

// CircleToEndSegmentDeltaRadius: how far outside a circle the corners of a polygon are when
// its sides touch the circle.
double corner_excess(double radius, int segments) {
    const double alpha = kPi / std::max(segments, 3);
    return std::round(std::abs(radius * (1 - 1 / std::cos(alpha))));
}

int circle_segments(double radius, double max_error, int min_segments) {
    const int n = std::max(min_segments, segment_count(radius, max_error));
    return (n + 7) / 8 * 8;  // a multiple of 8, so the sides align at 45 degrees
}

// VECTOR2I::Resize: the same direction with another length (negative: the other way).
Vec resize(Vec v, double len) {
    if (v.x == 0 && v.y == 0) return {};
    double x, y;
    if (std::abs(v.x) == std::abs(v.y)) {
        x = y = std::abs(len) * (std::numbers::sqrt2 / 2);
    } else {
        const kicad_int::P p = ip(v);
        const std::int64_t l = std::llround(len);
        const std::int64_t xx = p.x * p.x, yy = p.y * p.y;
        x = std::sqrt(static_cast<double>(kicad_int::rescale(l * l, xx, xx + yy)));
        y = std::sqrt(static_cast<double>(kicad_int::rescale(l * l, yy, xx + yy)));
    }
    const double sign = len > 0 ? 1 : len < 0 ? -1 : 0;
    return {(v.x < 0 ? -std::round(x) : std::round(x)) * sign, (v.y < 0 ? -std::round(y) : std::round(y)) * sign};
}

Vec perpendicular(Vec v) { return {-v.y, v.x}; }

// SEG::ReflectPoint: p on the other side of the line a-b.
Vec reflect(Vec a, Vec b, Vec p) {
    const kicad_int::P d = ip(b - a), q = ip(p - a);
    const std::int64_t l2 = d.x * d.x + d.y * d.y;
    if (l2 == 0) return p;
    const std::int64_t t = d.x * q.x + d.y * q.y;
    const Vec c = a + Vec{static_cast<double>(kicad_int::rescale(t, d.x, l2)), static_cast<double>(kicad_int::rescale(t, d.y, l2))};
    return c * 2 - p;
}

struct Corner {
    Vec at;
    double radius = 0;
};

// CornerListToPolygon with no inflation and the error inside.
std::vector<Vec> round_corners(const std::vector<Corner>& corners, double max_error) {
    std::vector<Vec> out;
    Vec incoming = corners.front().at - corners.back().at;
    for (std::size_t n = 0; n < corners.size(); ++n) {
        const Corner& cur = corners[n];
        const Vec outgoing = corners[(n + 1) % corners.size()].at - cur.at;
        if (cur.radius == 0) {
            out.push_back(cur.at);
            incoming = outgoing;
            continue;
        }
        double end_angle = 90, tan2 = 1;
        if (!((incoming.x == 0 && outgoing.y == 0) || (incoming.y == 0 && outgoing.x == 0))) {
            const double den = std::round(length(incoming)) * std::round(length(outgoing));
            const double turn = std::acos(std::clamp(dot(incoming, outgoing) / den, -1.0, 1.0));
            tan2 = std::tan((kPi - turn) / 2);
            end_angle = turn / (kPi / 180.0);
        }
        // The first and the last segment have the same length.
        const int segs = std::max(16, segment_count(cur.radius, max_error));
        const double delta = 360.0 / segs;
        double last = end_angle;
        while (last > delta) last -= delta;
        double pos = last == 0 ? delta : (delta + last) / 2;
        const Vec start = cur.at - resize(incoming, tan2 > 0 ? cur.radius / tan2 : 0);
        const Vec centre = start + resize(perpendicular(incoming), cur.radius);
        out.push_back(start);
        for (; pos < end_angle; pos += delta) out.push_back(kicad_rotate(start - centre, -pos) + centre);
        out.push_back(reflect(cur.at, centre, start));
        incoming = outgoing;
    }
    return out;
}

// CornerListRemoveDuplicates.
void remove_duplicates(std::vector<Corner>& c) {
    Vec prev = c.front().at;
    for (std::size_t i = c.size(); i-- > 0;) {
        if (same(c[i].at, prev)) c.erase(c.begin() + static_cast<std::ptrdiff_t>(i));
        else prev = c[i].at;
    }
}

// TransformRoundChamferedRectToPolygon, centred at 0 and not turned.
std::vector<Vec> chamfered_rect(Vec size, double radius, double ratio, unsigned chamfers, double max_error) {
    const double hx = std::round(size.x / 2), hy = std::round(size.y / 2);
    const double shorter = std::min(size.x, size.y);
    const double cut = chamfers ? std::clamp(std::round(ratio * shorter), 0.0, kReach) : 0;
    struct At {
        Vec p;
        unsigned flag;
        Vec to_prev, to_next;
    };
    const At at[4] = {{{-hx, -hy}, 1u, {0, 1}, {1, 0}}, {{hx, -hy}, 2u, {-1, 0}, {0, 1}},
                      {{hx, hy}, 8u, {0, -1}, {-1, 0}}, {{-hx, hy}, 4u, {1, 0}, {0, -1}}};
    std::vector<Corner> corners;
    int cuts = 0;
    for (const At& c : at) {
        if (!(chamfers & c.flag)) {
            corners.push_back({c.p, radius});
            continue;
        }
        ++cuts;
        if (cut == 0) {
            corners.push_back({c.p, 0});
        } else {
            corners.push_back({c.p + c.to_prev * cut, 0});
            corners.push_back({c.p + c.to_next * cut, 0});
        }
    }
    if (cuts > 1 && 2 * cut >= shorter) remove_duplicates(corners);
    if (corners.empty()) return {};
    return round_corners(corners, max_error);
}

// ConvertArcToPolyline( centre, radius, start angle, sweep ): angles in degrees.
void arc_points(std::vector<Vec>& out, Vec c, double radius, double start, double sweep, double max_error, Error error) {
    int n = 2;
    if (radius >= max_error) n = segment_count(radius, max_error, sweep) + 1;
    const double delta = sweep / n;
    auto at = [&](double r, double deg) { out.push_back(rounded({c.x + r * kicad_cos(deg), c.y + r * kicad_sin(deg)})); };
    if (error == Error::Inside) {
        double rot = start;
        for (int i = 0; i <= n; ++i, rot += delta) at(radius, rot);
        return;
    }
    const int whole = static_cast<int>(std::abs(std::round(n * 360.0 / sweep)));
    const double outer = radius + corner_excess(radius, whole);
    at(radius, start);
    double rot = start + delta / 2;
    for (int i = 0; i < n; ++i, rot += delta) at(outer, rot);
    at(radius, start + sweep);
}

// ARC_CHORD_PARAMS: an arc from its two ends and a point between them.
struct Chord {
    double radius, offset;  // the centre's distance from the chord, along (nx, ny)
    double half, sagitta;
    double ux, uy, nx, ny, mx, my;
    bool ok = false;

    Chord(Vec s, Vec m, Vec e) {
        const Vec d = e - s, v = m - s;
        const double len = length(d), cr = cross(v, d);
        if (len <= 0 || cr == 0) return;
        sagitta = std::abs(cr) / len;
        half = len / 2;
        radius = (half * half + sagitta * sagitta) / (2 * sagitta);
        ux = d.x / len;
        uy = d.y / len;
        nx = cr < 0 ? uy : -uy;
        ny = cr < 0 ? -ux : ux;
        offset = radius - sagitta;
        mx = (s.x + e.x) * 0.5;
        my = (s.y + e.y) * 0.5;
        ok = radius > 0 && std::isfinite(radius);
    }
    double end_angle(double side) const {  // side -1: at the start, 1: at the end
        const double sin_half = half / radius, cos_half = offset / radius;
        return kicad_angle_deg({side * sin_half * ux - cos_half * nx, side * sin_half * uy - cos_half * ny});
    }
    double sweep() const {
        const double base = 2 * std::asin(std::clamp(half / radius, 0.0, 1.0));
        return sagitta > radius ? 2 * kPi - base : base;
    }
};

// ConvertArcToPolyline( start, mid, end ), moved from the arc by `offset`.
void arc_points(std::vector<Vec>& out, Vec s, Vec m, Vec e, double max_error, Error error, double offset) {
    const Chord k(s, m, e);
    const double sweep = k.ok ? k.sweep() : 0;
    if (sweep <= 0) {
        out.push_back(s);
        if (!same(s, e)) out.push_back(e);
        return;
    }
    const std::size_t before = out.size();
    bool overflow = false;
    auto at = [&](double alpha, double r) {
        const double u = r * std::sin(alpha), n = k.offset - r * std::cos(alpha);
        const Vec p{k.mx + k.ux * u + k.nx * n, k.my + k.uy * u + k.ny * n};
        // KiCad: an arc it cannot hold becomes the straight line.
        if (!(std::abs(p.x) <= 2147483647.0 && std::abs(p.y) <= 2147483647.0)) overflow = true;
        out.push_back(rounded(p));
    };
    const double r = k.radius + offset;
    const double seg_radius = std::round(std::min(std::abs(r), 2147483647.0));
    const double degrees = sweep / (kPi / 180.0);
    int n = 2;
    if (seg_radius >= max_error) n = segment_count(seg_radius, max_error, degrees) + 1;
    const double half = sweep / 2, delta = sweep / n;
    const double whole = std::abs(std::round(n * 360.0 / degrees));
    if (error == Error::Inside || whole <= 0) {
        for (int i = 0; i <= n; ++i) at(-half + delta * i, r);
    } else {
        const double outer = r + corner_excess(seg_radius, static_cast<int>(std::min(whole, 1e9)));
        at(-half, r);
        for (int i = 0; i < n; ++i) at(-half + delta * (i + 0.5), outer);
        at(half, r);
    }
    if (overflow) {
        out.resize(before);
        out.push_back(s);
        out.push_back(e);
    }
}

// Keeps the part of a convex polygon where sign * y <= limit.
std::vector<Vec> clip(const std::vector<Vec>& in, double sign, double limit) {
    std::vector<Vec> out;
    for (std::size_t i = 0; i < in.size(); ++i) {
        const Vec a = in[i], b = in[(i + 1) % in.size()];
        const double ya = sign * a.y, yb = sign * b.y;
        if (ya <= limit) out.push_back(a);
        if ((ya < limit && yb > limit) || (ya > limit && yb < limit))
            out.push_back(rounded({a.x + (b.x - a.x) * (limit - ya) / (yb - ya), sign * limit}));
    }
    return out;
}

void add(Rings& out, std::vector<Vec> pts, int group, bool hole = false) {
    if (pts.size() >= 3) out.push_back({std::move(pts), hole, group});
}

}  // namespace

int segment_count(double radius, double max_error, double degrees) {
    const double r = std::max(1.0, radius), e = std::max(1.0, max_error);
    double step = 180 / kPi * std::acos(1.0 - e / r) * 2;  // NaN when e > 2 r
    step = std::min(360.0 / 8, step);                      // (std::min then gives 45)
    return std::max(static_cast<int>(std::round(std::abs(degrees) / step)), 2);
}

std::vector<Vec> circle(Vec centre, double radius, double max_error, Error error, int min_segments) {
    const int n = circle_segments(radius, max_error, min_segments);
    if (error == Error::Outside) radius += corner_excess(radius, n);
    std::vector<Vec> out;
    const double delta = 360.0 / n;
    for (double a = delta / 2; a < 360; a += delta) out.push_back(kicad_rotate({radius, 0}, a) + centre);
    return out;
}

std::vector<Vec> oval(Vec a, Vec b, double width, double max_error, Error error, int min_segments) {
    const double half = half_of(width);
    double radius = half;
    const int n = circle_segments(radius, max_error, min_segments);
    const double delta = 360.0 / n;
    if (error == Error::Outside) radius += corner_excess(radius, n);
    if (b.x < a.x) std::swap(a, b);
    const double len = std::round(length(b - a));
    // Built along the x axis from 0 to len, then turned and moved.
    std::vector<Vec> pts{{len, radius}};
    for (double t = delta / 2; t < 180; t += delta) pts.push_back(kicad_rotate({0, radius}, t) + Vec{len, 0});
    pts.push_back({len, -radius});
    pts.push_back({0, -radius});
    for (double t = delta / 2; t < 180; t += delta) pts.push_back(kicad_rotate({0, -radius}, t));
    pts.push_back({0, radius});
    if (radius > half) pts = clip(clip(pts, 1, half), -1, half);  // no wider than the segment
    const double turn = -kicad_angle_deg(b - a);
    for (Vec& p : pts) p = kicad_rotate(p, turn) + a;
    return pts;
}

std::vector<Vec> arc(Vec start, Vec mid, Vec end, double width, double max_error, Error error) {
    const double bulge = std::round(closest_point_segment(mid, start, end).dist);
    if (bulge <= 1) return oval(start, end, width + bulge, max_error, error);
    Vec p0 = start, p1 = end;
    if (cross(mid - start, end - start) < 0) std::swap(p0, p1);
    const Chord k(p0, mid, p1);
    if (!k.ok) return oval(start, end, width, max_error, error);
    const double half = half_of(width);
    const Error other = error == Error::Inside ? Error::Outside : Error::Inside;
    std::vector<Vec> out;
    arc_points(out, p0, half, k.end_angle(-1) - 180, 180, max_error, error);
    arc_points(out, p0, mid, p1, max_error, error, half);
    arc_points(out, p1, half, k.end_angle(1), 180, max_error, error);
    if (k.radius - half > 0) arc_points(out, p1, mid, p0, max_error, other, -half);
    return out;
}

bool shape_arc(Vec start, Vec& mid, Vec end) {
    if (kicad_straight_arc(start, mid, end)) return false;
    const DrawnArc a = drawn_arc(start, mid, end);
    if (!same(a.start, start)) mid = shape_arc_points(a).mid;  // GetArcMid, when the ends are exchanged
    return true;
}

Arc ends_arc(Vec start, Vec mid, Vec end) {
    const DrawnArc d = drawn_arc(start, mid, end);
    Arc a;
    a.c = d.centre;
    a.s = d.start;
    a.e = d.end;
    a.mid = shape_arc_points(d).mid;
    a.r = std::round(length(a.s - a.c));
    const double from = kicad_angle_deg(a.s - a.c), turn = kicad_angle_deg(a.e - a.c) - from;
    a.a0 = from * (kPi / 180);
    a.sweep = (turn <= 0 ? turn + 360 : turn) * (kPi / 180);  // CalcArcAngles
    return a;
}

void append_arc(std::vector<Vec>& out, Vec start, Vec mid, Vec end) {
    constexpr double kMaxError = 1000;  // getArcPolygonizationMaxError
    const Vec c = kicad_arc_center(start, mid, end);
    double r = length(start - c);
    const double from = kicad_angle_deg(start - c);
    double sweep = 360;  // GetCentralAngle
    if (!same(start, end)) {
        sweep = kicad_angle_deg(end - c) - from;
        const bool ccw = cross(end - mid, start - mid) > 0;
        if (ccw && sweep < 0) sweep += 360;
        if (!ccw && sweep > 0) sweep -= 360;
    }
    out.push_back(start);
    if (r >= kMaxError / 2 && std::round(closest_point_segment(mid, start, end).dist) >= kMaxError / 2) {
        const double whole = std::trunc(r);
        const int n = segment_count(whole, kMaxError, sweep);
        // Half of the error is on each side of the arc, so the corners are outside it.
        r += corner_excess(whole, static_cast<int>(std::min(n * 360.0 / std::abs(sweep), 1e9))) / 2;
        for (int i = 1; i < 2 * n; i += 2) {
            const double a = from + sweep * i / (2 * n);
            out.push_back(rounded({c.x + r * kicad_cos(a), c.y + r * kicad_sin(a)}));
        }
    }
    out.push_back(end);
}

std::vector<Vec> grown(std::vector<Vec> pts, double amount, double max_error) {
    pts.erase(std::unique(pts.begin(), pts.end(), same), pts.end());
    while (pts.size() > 1 && same(pts.front(), pts.back())) pts.pop_back();
    if (doubled_area(pts) < 0) std::reverse(pts.begin(), pts.end());
    if (amount < 0.5 || pts.size() < 2) return pts;
    const std::size_t count = pts.size();
    std::vector<Vec> normal(count);
    for (std::size_t i = 0; i < count; ++i) {
        const Vec d = pts[(i + 1) % count] - pts[i];
        const double inv = 1.0 / std::sqrt(d.x * d.x + d.y * d.y);
        normal[i] = {d.y * inv, -(d.x * inv)};
    }
    const double steps = std::min<double>(std::max(6, segment_count(amount, max_error)), amount * kPi);
    const double step_sin = std::sin(2 * kPi / steps), step_cos = std::cos(2 * kPi / steps);
    std::vector<Vec> out;
    auto at = [&](Vec p, Vec d) { out.push_back({std::nearbyint(p.x + d.x), std::nearbyint(p.y + d.y)}); };
    for (std::size_t j = 0, k = count - 1; j < count; k = j, ++j) {
        const double sin_a = std::clamp(cross(normal[k], normal[j]), -1.0, 1.0), cos_a = dot(normal[j], normal[k]);
        Vec d = normal[k] * amount;
        at(pts[j], d);
        if (cos_a > -0.999 && sin_a < 0) {  // an inside corner: the loop it makes has winding number 0 or less
            out.push_back(pts[j]);
        } else {
            const int n = static_cast<int>(std::ceil(steps / (2 * kPi) * std::abs(std::atan2(sin_a, cos_a))));
            for (int i = 1; i < n; ++i) {
                d = {d.x * step_cos - step_sin * d.y, d.x * step_sin + d.y * step_cos};
                at(pts[j], d);
            }
        }
        at(pts[j], normal[j] * amount);
    }
    return out;
}

void graphic(const PadPrimitive& p, double max_error, Error error, int group, Rings& out) {
    const double width = p.width;
    auto sides = [&](const std::vector<Vec>& pts, double w) {
        for (std::size_t i = 0; i < pts.size(); ++i)
            add(out, oval(pts[i], pts[(i + 1) % pts.size()], w, max_error, error), group);
    };
    switch (p.kind) {
        case PadPrimitive::Kind::Line:
            add(out, oval(p.a, p.b, width, max_error, error), group);
            return;
        case PadPrimitive::Kind::Arc:
            add(out, arc(p.a, p.mid, p.b, width, max_error, error), group);
            return;
        case PadPrimitive::Kind::Circle: {
            const double r = std::max(1.0, std::round(length(p.b - p.a))), half = half_of(width);
            const double inner = r - half;
            if (p.filled || inner <= 0) {
                add(out, circle(p.a, r + half, max_error, error), group);
                return;
            }
            // A ring: the outer circle, and a hole with its error on the other side.
            add(out, circle(p.a, inner + width, max_error, error), group);
            add(out, circle(p.a, inner, max_error, error == Error::Inside ? Error::Outside : Error::Inside), group, true);
            return;
        }
        case PadPrimitive::Kind::Rect: {
            const std::vector<Vec> pts{p.a, {p.b.x, p.a.y}, p.b, {p.a.x, p.b.y}};
            if (p.filled) add(out, pts, group);
            if (width > 0 || !p.filled) sides(pts, width);
            return;
        }
        case PadPrimitive::Kind::Poly:
            if (p.corners().size() < 3) return;  // IsPolyShapeValid
            if (!p.filled) {
                sides(p.corners(), width);
            } else if (width <= 0) {
                add(out, p.corners(), group);
            } else {
                const double amount = half_of(width) + (error == Error::Outside ? max_error : 0);
                // EDA_SHAPE::TransformShapeToPolygon inflates filled polygons via ClipperOffset
                // (SHAPE_POLY_SET::Inflate), which drops reversed lobes of self-intersecting rings.
                const bool in_range = amount <= kReach &&
                                      std::all_of(p.corners().begin(), p.corners().end(), [](Vec v) { return fits(v); });
                if (in_range && amount >= 1) {
                    polyset::Ring ring;
                    ring.reserve(p.corners().size());
                    for (Vec v : p.corners())
                        ring.push_back({static_cast<std::int32_t>(std::round(v.x)), static_cast<std::int32_t>(std::round(v.y))});
                    const auto err = static_cast<std::int32_t>(std::clamp(std::round(max_error), 1.0, kReach));
                    for (const auto& region :
                         polyset::offset({{std::move(ring), {}}}, static_cast<std::int32_t>(std::trunc(amount)), polyset::Join::Round, err)) {
                        auto to_vecs = [](const polyset::Ring& r) {
                            std::vector<Vec> pts;
                            pts.reserve(r.size());
                            for (const auto& q : r) pts.push_back({static_cast<double>(q.x), static_cast<double>(q.y)});
                            return pts;
                        };
                        add(out, to_vecs(region.outline), group);
                        for (const auto& hole : region.holes) add(out, to_vecs(hole), group, true);
                    }
                } else {
                    out.push_back({grown(p.corners(), amount, max_error), false, group, true});
                }
            }
            return;
    }
}

Rings pad(const PadGeom& g, Vec pos, double angle_deg, double max_error) {
    const Vec at = pos + rounded(rotate_board(g.offset, angle_deg));  // ShapePos
    const double dx = half_of(g.size.x), dy = half_of(g.size.y);
    constexpr int kPadSegments = 16;
    Rings out;
    switch (g.shape) {
        case PadShapeKind::Circle:
        case PadShapeKind::Oval: {
            if (g.shape == PadShapeKind::Circle || dx == dy) {
                add(out, circle(at, dx, max_error, Error::Inside, kPadSegments), 0);
                return out;
            }
            const double half = std::min(dx, dy);
            const Vec d = kicad_rotate({dx - half, dy - half}, angle_deg);
            add(out, oval(at - d, at + d, half * 2, max_error, Error::Inside, kPadSegments), 0);
            return out;
        }
        case PadShapeKind::Rect:
        case PadShapeKind::Trapezoid: {
            const Vec d = g.shape == PadShapeKind::Trapezoid ? Vec{half_of(g.delta.x), half_of(g.delta.y)} : Vec{};
            // TransformTrapezoidToPolygon uses VECTOR2I / 2 for the size but
            // divides the two delta components as integers.
            const double x = std::round(g.size.x / 2), y = std::round(g.size.y / 2);
            add(out, {{-x + d.y, -y - d.x}, {x - d.y, -y + d.x}, {x + d.y, y - d.x}, {-x - d.y, y + d.x}}, 0);
            break;
        }
        case PadShapeKind::RoundRect:
        case PadShapeKind::ChamferedRect: {
            const double radius = std::round(std::min(g.size.x, g.size.y) * g.rratio);
            const bool cut = g.shape == PadShapeKind::ChamferedRect;
            add(out, chamfered_rect(g.size, radius, cut ? g.chamfer_ratio : 0, cut ? g.chamfers : 0, max_error), 0);
            break;
        }
        case PadShapeKind::Custom:  // MergePrimitivesAsPolygon
            if (g.anchor == PadShapeKind::Rect)
                add(out, {{-dx, -dy}, {-dx + g.size.x, -dy}, {-dx + g.size.x, -dy + g.size.y}, {-dx, -dy + g.size.y}}, 0);
            else
                add(out, circle({}, dx, max_error, Error::Inside), 0);
            for (PadPrimitive p : g.primitives) {
                if (p.proxy) continue;
                if (p.kind == PadPrimitive::Kind::Arc && !shape_arc(p.a, p.mid, p.b)) p.kind = PadPrimitive::Kind::Line;
                graphic(p, max_error, Error::Inside, 1, out);
            }
            break;
    }
    for (Ring& r : out)
        for (Vec& p : r.pts) p = kicad_rotate(p, angle_deg) + at;
    return out;
}

double doubled_area(const std::vector<Vec>& ring) {
    double a = 0;
    for (std::size_t i = 0; i < ring.size(); ++i) a += cross(ring[i] - ring[0], ring[(i + 1) % ring.size()] - ring[0]);
    return a;
}

Rest rest_outside(const std::vector<Vec>& ring, const std::vector<Vec>& hull) {
    const double area = doubled_area(hull);
    if (doubled_area(ring) == 0) return Rest::Nothing;
    if (area == 0) return Rest::Some;  // a hole of no size takes nothing away
    // The leftmost and the rightmost point of an outline at y, as Clipper's TopX rounds them.
    auto extent = [](const std::vector<Vec>& pts, double y) {
        std::pair<double, double> e{kInf, -kInf};
        auto add = [&](double x) { e = {std::min(e.first, x), std::max(e.second, x)}; };
        for (std::size_t i = 0; i < pts.size(); ++i) {
            Vec bot = pts[i], top = pts[(i + 1) % pts.size()];
            if (bot.y < top.y) std::swap(bot, top);
            if (y > bot.y || y < top.y) continue;
            if (y == bot.y) add(bot.x);
            if (y == top.y) add(top.x);
            if (y < bot.y && y > top.y) add(bot.x + std::nearbyint((top.x - bot.x) / (top.y - bot.y) * (y - bot.y)));
        }
        return e;
    };
    auto outside_at = [&](double y) {
        const auto r = extent(ring, y), h = extent(hull, y);
        return r.first < h.first || r.second > h.second;
    };
    auto any_outside = [&](const std::vector<Vec>& pts) { return std::any_of(pts.begin(), pts.end(), [&](Vec p) { return outside_at(p.y); }); };
    if (!any_outside(ring) && !any_outside(hull)) return Rest::Nothing;
    double most = 0;
    for (std::size_t i = 0; i < hull.size(); ++i) {
        const Vec a = hull[i], d = hull[(i + 1) % hull.size()] - a;
        const double len = length(d);
        for (Vec p : ring)
            if (len > 0) most = std::max(most, (area < 0 ? 1 : -1) * cross(d, p - a) / len);
    }
    return most < 1 ? Rest::Unsure : Rest::Some;
}

bool contains(const Rings& rings, Vec p) {
    // SHAPE_LINE_CHAIN_BASE::PointInside and SHAPE_POLY_SET::Collide, in whole nm: where a side
    // passes the point is rounded, and so is the side's point nearest to it.
    const kicad_int::P q = ip(p);
    int winding[2] = {0, 0};
    for (const Ring& r : rings) {
        const int turn = !r.raw && (doubled_area(r.pts) < 0) != r.hole ? -1 : 1;
        int own = 0;
        for (std::size_t i = 0; i < r.pts.size(); ++i) {
            const kicad_int::P a = ip(r.pts[i]), b = ip(r.pts[(i + 1) % r.pts.size()]);
            if (kicad_int::squared_distance(a, b, q) == 0) return true;
            if (a.y == b.y || (a.y >= q.y) == (b.y >= q.y)) continue;
            if (q.x - a.x < kicad_int::rescale(b.x - a.x, q.y - a.y, b.y - a.y)) own += a.y < b.y ? turn : -turn;
        }
        winding[r.group] += r.raw ? own > 0 : own;
    }
    return winding[0] != 0 || winding[1] != 0;
}

namespace {

// Lengths under this count as nothing (nm). All corners are whole nm; only crossing points
// and the edges' positions between corners are not.
constexpr double kTiny = 1e-3;

struct Edge {
    Vec lo, hi;    // lo.y < hi.y
    int turn;      // what crossing it from left to right adds to the winding number
    int group;
    int raw;       // which raw ring it is a side of, or -1
    double at(double y) const {
        if (y <= lo.y) return lo.x;
        if (y >= hi.y) return hi.x;
        return lo.x + (hi.x - lo.x) * ((y - lo.y) / (hi.y - lo.y));
    }
};

struct Sets {
    std::vector<int> parent;
    int make() {
        parent.push_back(static_cast<int>(parent.size()));
        return parent.back();
    }
    int find(int i) {
        while (parent[static_cast<std::size_t>(i)] != i) {
            int& p = parent[static_cast<std::size_t>(i)];
            p = parent[static_cast<std::size_t>(p)];
            i = p;
        }
        return i;
    }
    void join(int a, int b) {
        a = find(a);
        b = find(b);
        parent[static_cast<std::size_t>(std::max(a, b))] = std::min(a, b);  // the first one names the set
    }
};

}  // namespace

Region::Region(const Rings& rings, std::size_t limit) {
    std::vector<Edge> edges;
    std::vector<double> ys;
    std::vector<int> raw_winding;
    for (const Ring& r : rings) {
        // KiCad turns every outline one way and every hole the other way first.
        const int turn = !r.raw && (doubled_area(r.pts) < 0) != r.hole ? -1 : 1;
        const int raw = r.raw ? static_cast<int>(raw_winding.size()) : -1;
        if (r.raw) raw_winding.push_back(0);
        for (std::size_t i = 0; i < r.pts.size(); ++i) {
            const Vec a = r.pts[i], b = r.pts[(i + 1) % r.pts.size()];
            ys.push_back(a.y);
            if (a.y < b.y) edges.push_back({a, b, -turn, r.group, raw});
            else if (a.y > b.y) edges.push_back({b, a, turn, r.group, raw});
        }
    }
    auto unique_sorted = [](std::vector<double>& v) {
        std::sort(v.begin(), v.end());
        v.erase(std::unique(v.begin(), v.end(), [](double a, double b) { return b - a < 1e-6; }), v.end());
    };
    unique_sorted(ys);
    std::sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) { return a.lo.y < b.lo.y; });

    std::size_t work = 0;
    auto give_up = [&] {
        cells_.clear();
        components_ = slabs_ = 0;
        complete_ = false;
    };
    Sets sets;
    std::vector<const Edge*> active;
    std::size_t next = 0, prev_begin = 0, prev_end = 0;
    std::vector<double> cuts;
    std::vector<std::pair<double, const Edge*>> order;
    for (std::size_t s = 0; s + 1 < ys.size(); ++s) {
        const double y0 = ys[s], y1 = ys[s + 1];
        std::erase_if(active, [&](const Edge* e) { return e->hi.y <= y0; });
        for (; next < edges.size() && edges[next].lo.y <= y0; ++next) active.push_back(&edges[next]);
        // Sort by the position at y0, then at y1. Two edges cross between them when their
        // order at y1 is the other way: an insertion sort by that order finds each such pair.
        std::sort(active.begin(), active.end(), [&](const Edge* a, const Edge* b) {
            const double a0 = a->at(y0), b0 = b->at(y0);
            return a0 != b0 ? a0 < b0 : a->at(y1) < b->at(y1);
        });
        cuts.assign({y0, y1});
        order.clear();
        for (const Edge* e : active) {
            const double x1 = e->at(y1);
            order.emplace_back(x1, e);
            for (std::size_t i = order.size() - 1; i > 0 && order[i - 1].first > x1; --i) {
                const Edge* o = order[i - 1].second;
                const double before = e->at(y0) - o->at(y0), after = order[i - 1].first - x1;
                if (before + after > 0) cuts.push_back(y0 + (y1 - y0) * (before / (before + after)));
                std::swap(order[i - 1], order[i]);
                if (++work > limit) {
                    give_up();
                    return;
                }
            }
        }
        unique_sorted(cuts);
        if (cuts.size() < 2) cuts = {y0, y1};
        cuts.back() = y1;
        for (std::size_t c = 0; c + 1 < cuts.size(); ++c) {
            const double a = cuts[c], b = cuts[c + 1], mid = (a + b) / 2;
            work += active.size() + 1;
            if (work > limit) {
                give_up();
                return;
            }
            order.clear();
            for (const Edge* e : active) order.emplace_back(e->at(mid), e);
            std::sort(order.begin(), order.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
            const std::size_t begin = cells_.size();
            int w[2] = {0, 0};
            const Edge* left = nullptr;
            for (const auto& [x, e] : order) {
                const bool was = w[0] != 0 || w[1] != 0;
                if (e->raw < 0) {
                    w[e->group] += e->turn;
                } else {
                    int& own = raw_winding[static_cast<std::size_t>(e->raw)];
                    w[e->group] -= own > 0;
                    own += e->turn;
                    w[e->group] += own > 0;
                }
                const bool is = w[0] != 0 || w[1] != 0;
                if (was == is) continue;
                if (is) {
                    left = e;
                    continue;
                }
                const Cell cell{a, b, left->at(a), e->at(a), left->at(b), e->at(b), slabs_, 0,
                                static_cast<int>(left - edges.data()), static_cast<int>(e - edges.data())};
                // Two shapes that share this edge are one area.
                if (cells_.size() > begin && cell.l0 - cells_.back().r0 <= kTiny && cell.l1 - cells_.back().r1 <= kTiny) {
                    cells_.back().r0 = cell.r0;
                    cells_.back().r1 = cell.r1;
                    cells_.back().right = cell.right;
                } else {
                    cells_.push_back(cell);
                }
            }
            // Nothing left of a cell that has no width.
            cells_.erase(std::remove_if(cells_.begin() + static_cast<std::ptrdiff_t>(begin), cells_.end(),
                                        [](const Cell& k) { return k.r0 - k.l0 <= kTiny && k.r1 - k.l1 <= kTiny; }),
                         cells_.end());
            for (std::size_t i = begin; i < cells_.size(); ++i) cells_[i].component = sets.make();
            // Join with the cells of the slab before where they share more than a point.
            for (std::size_t p = prev_begin, q = begin; p < prev_end && q < cells_.size();) {
                const Cell &u = cells_[p], &v = cells_[q];
                if (std::min(u.r1, v.r0) - std::max(u.l1, v.l0) > kTiny) sets.join(u.component, v.component);
                if (u.r1 < v.r0) ++p;
                else ++q;
            }
            prev_begin = begin;
            prev_end = cells_.size();
            ++slabs_;
        }
    }
    // Number the components in the order their first cells come.
    std::vector<int> number(sets.parent.size(), -1);
    for (Cell& c : cells_) {
        int& n = number[static_cast<std::size_t>(sets.find(c.component))];
        if (n < 0) n = components_++;
        c.component = n;
    }
    if (components_ > 1 && !collapse_inscribed(limit - work)) give_up();
}

std::vector<Region::Cell> Region::cells_of(int component, std::vector<std::vector<Gap>>& gaps) const {
    std::vector<Cell> own;
    for (const Cell& c : cells_)
        if (c.component == component) own.push_back(c);
    gaps.clear();
    if (own.empty()) return own;
    Sets sets;
    const int outside = sets.make();  // the first set, so its name stays 0
    std::vector<Gap> prev{{-kInf, kInf, -kInf, kInf, outside}};
    auto connect = [&](const std::vector<Gap>& below, const std::vector<Gap>& above) {
        for (std::size_t p = 0, q = 0; p < below.size() && q < above.size();) {
            if (std::min(below[p].r1, above[q].r0) - std::max(below[p].l1, above[q].l0) > kTiny) sets.join(below[p].set, above[q].set);
            if (below[p].r1 < above[q].r0) ++p;
            else ++q;
        }
    };
    for (std::size_t i = 0; i < own.size();) {
        std::vector<Gap> now;
        double l0 = -kInf, l1 = -kInf;
        std::size_t j = i;
        for (; j < own.size() && own[j].slab == own[i].slab; ++j) {
            now.push_back({l0, own[j].l0, l1, own[j].l1, j == i ? outside : sets.make()});
            l0 = own[j].r0;
            l1 = own[j].r1;
        }
        now.push_back({l0, kInf, l1, kInf, outside});
        connect(prev, now);
        gaps.push_back(now);
        prev = std::move(now);
        i = j;
    }
    connect(prev, {{-kInf, kInf, -kInf, kInf, outside}});
    for (auto& slab : gaps)
        for (Gap& g : slab) g.set = sets.find(g.set);
    return own;
}

std::vector<Region::Cell> Region::outline(int component) const {
    // A gap that no path joins to the outside is a hole, and is filled.
    std::vector<std::vector<Gap>> gaps;
    const std::vector<Cell> own = cells_of(component, gaps);
    std::vector<Cell> out;
    std::size_t g = 0;
    for (std::size_t i = 0; i < own.size(); ++g) {
        const int slab = own[i].slab;
        for (std::size_t k = 0; i < own.size() && own[i].slab == slab; ++i, ++k) {
            if (k > 0 && gaps[g][k].set != 0) {
                out.back().r0 = own[i].r0;
                out.back().r1 = own[i].r1;
                out.back().right = own[i].right;
            } else {
                out.push_back(own[i]);
            }
        }
    }
    return out;
}

namespace {

// Calls slanted(cell) for each cell and level(a, b) for each horizontal part of the cells' edge.
template <class F, class G>
void walk_edge(const std::vector<Region::Cell>& cells, F slanted, G level_side) {
    // The parts of the line at y that only one of two sets of intervals covers.
    using Spans = std::vector<std::pair<double, double>>;
    auto level = [&](double y, const Spans& a, const Spans& b) {
        std::vector<std::pair<double, int>> ends;
        for (auto [l, r] : a) ends.insert(ends.end(), {{l, 1}, {r, -1}});
        for (auto [l, r] : b) ends.insert(ends.end(), {{l, 2}, {r, -2}});
        std::sort(ends.begin(), ends.end(), [](const auto& u, const auto& v) { return u.first < v.first; });
        int in_a = 0, in_b = 0;
        for (std::size_t i = 0; i + 1 < ends.size(); ++i) {
            if (std::abs(ends[i].second) == 1) in_a += ends[i].second;
            else in_b += ends[i].second / 2;
            if ((in_a > 0) != (in_b > 0) && ends[i + 1].first - ends[i].first > kTiny)
                level_side(Vec{ends[i].first, y}, Vec{ends[i + 1].first, y});
        }
    };
    Spans below;
    double y = 0;
    for (std::size_t i = 0; i < cells.size();) {
        Spans bottom, top;
        const std::size_t first = i;
        for (; i < cells.size() && cells[i].slab == cells[first].slab; ++i) {
            const Region::Cell& c = cells[i];
            slanted(c);
            bottom.emplace_back(c.l0, c.r0);
            top.emplace_back(c.l1, c.r1);
        }
        if (first > 0 && cells[first].slab != cells[first - 1].slab + 1) {  // an empty slab between
            level(y, below, {});
            below.clear();
        }
        level(cells[first].y0, below, bottom);
        below = std::move(top);
        y = cells[first].y1;
    }
    level(y, below, {});
}

std::vector<std::pair<Vec, Vec>> boundary_sides(const std::vector<Region::Cell>& cells) {
    std::vector<std::pair<Vec, Vec>> out;
    // The part of each ring's side that the slab before ended with: its slab and its place in out.
    std::map<std::pair<int, bool>, std::pair<int, std::size_t>> open;
    auto add_part = [&](int edge, bool right, int slab, Vec a, Vec b) {
        const auto it = open.find({edge, right});
        if (it != open.end() && it->second.first == slab - 1) {
            out[it->second.second].second = b;
            it->second.first = slab;
        } else {
            open[{edge, right}] = {slab, out.size()};
            out.emplace_back(a, b);
        }
    };
    walk_edge(
        cells,
        [&](const Region::Cell& c) {
            add_part(c.left, false, c.slab, {c.l0, c.y0}, {c.l1, c.y1});
            add_part(c.right, true, c.slab, {c.r0, c.y0}, {c.r1, c.y1});
        },
        [&](Vec a, Vec b) { out.emplace_back(a, b); });
    return out;
}

}  // namespace

bool Region::collapse_inscribed(std::size_t remaining) {
    // Clipper2 Path2ContainsPath1: if all vertices of an island are on the hole
    // boundary, the test never sees an inside point. KiCad counts only the
    // enclosing outline. One vertex inside the hole can change this (seed 159).
    const auto count = static_cast<std::size_t>(components_);
    struct Bounds {
        double left = kInf, right = -kInf, low = kInf, high = -kInf;
        Vec inside;
    };
    std::vector<Bounds> boxes(count);
    for (const Cell& cell : cells_) {
        Bounds& box = boxes[static_cast<std::size_t>(cell.component)];
        box.left = std::min({box.left, cell.l0, cell.l1});
        box.right = std::max({box.right, cell.r0, cell.r1});
        box.low = std::min(box.low, cell.y0);
        box.high = std::max(box.high, cell.y1);
        box.inside = {(cell.l0 + cell.r0 + cell.l1 + cell.r1) / 4, (cell.y0 + cell.y1) / 2};
    }
    auto covers = [](const Cell& cell, Vec v) {
        if (v.y < cell.y0 - kTiny || v.y > cell.y1 + kTiny) return false;
        const double t = std::clamp((v.y - cell.y0) / (cell.y1 - cell.y0), 0.0, 1.0);
        return v.x >= cell.l0 + t * (cell.l1 - cell.l0) - kTiny &&
               v.x <= cell.r0 + t * (cell.r1 - cell.r0) + kTiny;
    };

    Sets merge;
    for (int i = 0; i < components_; ++i) merge.make();
    for (int inner = 0; inner < components_; ++inner) {
        const Bounds& a = boxes[static_cast<std::size_t>(inner)];
        // An enclosing outline must start in an earlier slab. Components are
        // numbered in order of their first slab.
        for (int outer = 0; outer < inner; ++outer) {
            if (!remaining) return false;
            --remaining;
            const Bounds& b = boxes[static_cast<std::size_t>(outer)];
            if (a.left < b.left - kTiny || a.right > b.right + kTiny ||
                a.low < b.low - kTiny || a.high > b.high + kTiny)
                continue;
            // A box alone cannot distinguish a hole from an open recess.
            if (remaining < 2 * cells_.size()) return false;
            remaining -= 2 * cells_.size();
            const auto filled = outline(outer);
            if (std::none_of(filled.begin(), filled.end(), [&](const Cell& c) { return covers(c, a.inside); })) continue;
            const auto sides = boundary_sides(outline(inner));
            if (sides.empty()) continue;
            bool inscribed = true;
            for (const auto& [p, q] : sides) {
                if (remaining < 2 * cells_.size()) return false;
                remaining -= 2 * cells_.size();
                auto touches = [&](Vec v) {
                    return std::any_of(cells_.begin(), cells_.end(), [&](const Cell& c) {
                        return c.component == outer && covers(c, v);
                    });
                };
                if (!touches(p) || !touches(q)) {
                    inscribed = false;
                    break;
                }
            }
            if (inscribed) {
                merge.join(inner, outer);
                break;
            }
        }
    }
    std::vector<int> number(count, -1);
    components_ = 0;
    for (Cell& cell : cells_) {
        int& n = number[static_cast<std::size_t>(merge.find(cell.component))];
        if (n < 0) n = components_++;
        cell.component = n;
    }
    return true;
}

// FOOTPRINT::CheckNetTies uses only the outer rings of the simplified copper.
// Keep Clipper's vertex order. On a distance tie the first segment determines
// which item is named, even when that item is on the opposite copper layer.
std::vector<Polygon> tie_outlines(const Rings& rings) {
    PolySet paths;
    for (const Ring& ring : rings) {
        polyset::Ring path;
        path.reserve(ring.pts.size());
        for (Vec p : ring.pts)
            path.push_back({static_cast<std::int32_t>(std::round(p.x)), static_cast<std::int32_t>(std::round(p.y))});
        if (ring.raw) {
            // Inflate discards negative loops before the non-zero union
            // with other drawings in FOOTPRINT::CheckNetTies (seed 502).
            for (auto& region : polyset::positive_offset(path)) paths.push_back(std::move(region));
        } else if (ring.hole && !paths.empty()) paths.back().holes.push_back(std::move(path));
        else paths.push_back({std::move(path), {}});
    }
    std::vector<Polygon> result;
    for (const auto& region : polyset::simplify(std::move(paths))) {
        std::vector<Vec> points;
        points.reserve(region.outline.size());
        for (auto p : region.outline) points.push_back({static_cast<double>(p.x), static_cast<double>(p.y)});
        result.emplace_back(std::vector<std::vector<Vec>>{std::move(points)});
    }
    return result;
}

Vec nearest_on_outline(const Polygon& outline, Vec p) {
    using kicad_int::P;
    const auto& pts = outline.rings().front();
    const P query = ip(p);
    P best{};
    std::int64_t distance = std::numeric_limits<std::int64_t>::max();
    for (std::size_t i = 0; i < pts.size(); ++i) {
        const P start = ip(pts[i]), end = ip(pts[(i + 1) % pts.size()]);
        const auto d = kicad_int::isqrt(kicad_int::squared_distance(start, end, query));
        if (d < distance) {
            distance = d;
            best = kicad_int::nearest_point(start, end, query);
        }
    }
    return {static_cast<double>(best.x), static_cast<double>(best.y)};
}

std::vector<std::pair<Vec, Vec>> Region::sides() const {
    return boundary_sides(cells_);
}

std::vector<std::pair<Vec, Vec>> Region::cuts() const {
    // One slab's part of a hole's left side, and the copper on the left of it.
    struct Left {
        Vec top, bottom;            // the hole's side at y0 and at y1
        double copper0, copper1;    // where the copper starts at y0 and at y1
    };
    std::vector<std::pair<Vec, Vec>> out;
    for (int component = 0; component < components_; ++component) {
        std::vector<std::vector<Gap>> gaps;
        const std::vector<Cell> own = cells_of(component, gaps);
        std::map<int, std::vector<Left>> holes;
        std::size_t i = 0;
        for (const auto& slab : gaps) {
            // Gap k is on the right of cell k - 1. The last gap is always outside.
            for (std::size_t k = 1; k + 1 < slab.size(); ++k) {
                const Cell& c = own[i + k - 1];
                if (slab[k].set != 0) holes[slab[k].set].push_back({rounded({c.r0, c.y0}), rounded({c.r1, c.y1}), c.l0, c.l1});
            }
            i += slab.size() - 1;
        }
        for (const auto& [set, sides] : holes) {
            const double top = sides.front().top.y;  // slabs go up in y
            double x = kInf;
            for (const Left& s : sides) x = std::min({x, s.top.x, s.bottom.x});
            // The corners at x, from the top down. Where one upright side goes on in the next
            // slab, there is no corner.
            std::set<double> corners, starts, ends;
            for (const Left& s : sides) {
                if (s.top.x == x) corners.insert(s.top.y);
                if (s.bottom.x == x) corners.insert(s.bottom.y);
                if (s.top.x != x || s.bottom.x != x || s.top.y == s.bottom.y) continue;
                starts.insert(s.top.y);
                ends.insert(s.bottom.y);
            }
            std::erase_if(corners, [&](double y) { return starts.count(y) && ends.count(y); });
            // Clipper gives a hole's corners from its top down the left side, with the top one
            // last, and Fracture takes the first of the leftmost corners.
            const double y = corners.size() > 1 && *corners.begin() == top ? *std::next(corners.begin()) : *corners.begin();
            double to = -kInf;
            for (const Left& s : sides) {
                if (s.top.x == x && s.top.y == y) to = std::max(to, s.copper0);
                if (s.bottom.x == x && s.bottom.y == y) to = std::max(to, s.copper1);
            }
            out.emplace_back(rounded({to, y}), Vec{x, y});
        }
    }
    return out;
}

double annulus_edges(const std::vector<std::pair<Vec, Vec>>& edges, Vec a, Vec b, double radius) {
    using kicad_int::P;
    const P slot_a = ip(a), slot_b = ip(b);
    const std::int64_t half_width = static_cast<std::int64_t>(std::llround(radius));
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
            const P d{o[i].x - from[i].x, o[i].y - from[i].y};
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
    for (const auto& [p, q] : edges) {
        const P e0 = ip(p), e1 = ip(q);
        const P pt_a = nearest_seg_point(e0, e1, slot_a, slot_b);
        P pt_b = kicad_int::nearest_point(slot_a, slot_b, pt_a);
        const P delta = kicad_shapes::resize({pt_a.x - pt_b.x, pt_a.y - pt_b.y}, half_width);
        pt_b = {pt_b.x + delta.x, pt_b.y + delta.y};
        const P d{pt_b.x - pt_a.x, pt_b.y - pt_a.y};
        const std::int64_t d2 = d.x * d.x + d.y * d.y;
        if (d2 < min_d2) {
            min_d2 = d2;
            best_a = pt_a;
            best_b = pt_b;
        }
    }
    if (min_d2 == std::numeric_limits<std::int64_t>::max()) return 0;
    return static_cast<double>(kicad_shapes::norm_int({best_a.x - best_b.x, best_a.y - best_b.y}));
}

std::optional<double> annulus(const Rings& copper, Vec a, Vec b, double radius) {
    std::vector<std::pair<Vec, Vec>> edges;
    if (copper.size() == 1) {
        // KiCad makes no union of one polygon: a trapezoid that crosses itself keeps its sides.
        const std::vector<Vec>& pts = copper[0].pts;
        edges.reserve(pts.size());
        for (std::size_t i = 0; i < pts.size(); ++i) edges.emplace_back(pts[i], pts[(i + 1) % pts.size()]);
    } else {
        const Region region(copper);
        if (!region.complete()) return std::nullopt;
        const auto sides = region.sides();
        const auto cuts = region.cuts();
        edges.reserve(sides.size() + cuts.size());
        for (const auto& [p, q] : sides) edges.emplace_back(rounded(p), rounded(q));
        for (const auto& [p, q] : cuts) edges.emplace_back(p, q);
    }
    return annulus_edges(edges, a, b, radius);
}

}  // namespace hd::kicad_poly
