// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's integer shapes, step for step: see kicad_shapes.hpp. Each function follows the
// KiCad function named beside it (libs/kimath/src/geometry unless it says otherwise).
#include "kicad_shapes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <numbers>

#include "kicad_creep.hpp"

namespace hd::kicad_shapes {

using kicad_int::isqrt;
using kicad_int::nearest_point;
using kicad_int::rescale;

namespace {

constexpr std::int64_t kFar = std::numeric_limits<std::int64_t>::max();
constexpr double kDegree = std::numbers::pi / 180.0;  // DEGREES_TO_RADIANS

P operator+(P a, P b) { return {a.x + b.x, a.y + b.y}; }
P operator-(P a, P b) { return {a.x - b.x, a.y - b.y}; }
std::int64_t cross(P a, P b) { return a.x * b.y - a.y * b.x; }
std::int64_t dot(P a, P b) { return a.x * b.x + a.y * b.y; }
std::int64_t norm2(P a) { return dot(a, a); }
Vec vec(P p) { return {static_cast<double>(p.x), static_cast<double>(p.y)}; }

double sin_deg(double a) {  // EDA_ANGLE::Sin
    const double d = normalized(a);
    if (d == 0.0 || d == 180.0) return 0.0;
    if (d == 45.0 || d == 135.0) return std::numbers::sqrt2 / 2;
    if (d == 225.0 || d == 315.0) return -std::numbers::sqrt2 / 2;
    if (d == 90.0) return 1.0;
    if (d == 270.0) return -1.0;
    return std::sin(a * kDegree);
}

double cos_deg(double a) {  // EDA_ANGLE::Cos
    const double d = normalized(a);
    if (d == 0.0) return 1.0;
    if (d == 180.0) return -1.0;
    if (d == 90.0 || d == 270.0) return 0.0;
    if (d == 45.0 || d == 315.0) return std::numbers::sqrt2 / 2;
    if (d == 135.0 || d == 225.0) return -std::numbers::sqrt2 / 2;
    return std::cos(a * kDegree);
}

// RotatePoint (trigo.cpp), not rounded.
Vec rotate_exact(Vec p, double deg) {
    const double a = normalized(deg);
    if (a == 0.0) return p;
    if (a == 90.0) return {p.y, -p.x};
    if (a == 180.0) return {-p.x, -p.y};
    if (a == 270.0) return {-p.y, p.x};
    const double s = sin_deg(a), c = cos_deg(a);
    return {p.y * s + p.x * c, p.y * c - p.x * s};
}

// GetArcToSegmentCount (geometry_utils.cpp).
int arc_segment_count(int radius, int max_error, double angle) {
    radius = std::max(1, radius);
    max_error = std::max(1, max_error);
    const double rel = static_cast<double>(max_error) / radius;
    double increment = 180 / std::numbers::pi * std::acos(1.0 - rel) * 2;
    increment = std::min(360.0 / 8, increment);  // (NaN, for an error over twice the radius, gives 45)
    return static_cast<int>(std::max<std::int64_t>(kiround(std::fabs(angle) / increment), 2));
}

// CircleToEndSegmentDeltaRadius (geometry_utils.cpp).
int end_segment_delta(int radius, int segments) {
    if (segments <= 2) segments = 3;
    const double alpha = std::numbers::pi / segments;
    return static_cast<int>(kiround(std::abs(radius * (1 - 1 / std::cos(alpha)))));
}

// CIRCLE (circle.cpp): the radius is an int.
struct Disc {
    P c;
    std::int64_t r = 0;

    P nearest(P p) const {
        P v = p - c;
        if (v == P{}) v.x = 1;
        return resize(v, r) + c;
    }
    P furthest(P p) const {
        P v = c - p;
        if (v == P{}) v.x = 1;
        return resize(v, r) + c;
    }
    std::vector<P> meet(const Disc& o) const {
        const P v = o.c - c;
        const std::int64_t d = norm_int(v), r1 = r, r2 = o.r;
        if (d > r1 + r2 || d < std::abs(r1 - r2) || d == 0) return {};
        const std::int64_t x = (d * d + r1 * r1 - r2 * r2) / (2 * d);
        const std::int64_t y2 = r1 * r1 - x * x;
        if (y2 < 0) return {};
        const std::int64_t y = kiround(std::sqrt(static_cast<double>(y2)));
        const double turn = -angle_of(vec(v));
        std::vector<P> out{rotate({x, y}, turn) + c};
        if (y != 0) out.push_back(rotate({x, -y}, turn) + c);
        return out;
    }
    std::vector<P> meet(P a, P b) const {  // Intersect( SEG )
        constexpr std::int64_t kPrecision = 4;  // SHAPE::MIN_PRECISION_IU
        const P d = b - a;
        const std::int64_t l2 = norm2(d);
        P m = a;  // SEG::LineProject
        if (l2 != 0) {
            const std::int64_t t = dot(d, c - a);
            m = {a.x + rescale(t, d.x, l2), a.y + rescale(t, d.y, l2)};
        }
        const std::int64_t om = norm_int(m - c);
        std::vector<P> line;
        if (om > r + kPrecision) return {};
        if (om >= r - kPrecision) {
            line = {m};
        } else {
            const auto half = static_cast<std::int64_t>(std::sqrt(static_cast<double>(r * r - om * om)));
            const P v = resize(d, half);
            line = {v + m, m - v};
        }
        std::erase_if(line, [&](P p) { return kicad_int::squared_distance(a, b, p) > 3; });  // SEG::Contains
        return line;
    }
};

Disc disc_of(const ShapeArc& a) { return {a.centre, static_cast<std::int64_t>(a.radius)}; }

// SHAPE_ARC::update_values, less the box.
ShapeArc with_centre(ShapeArc a) {
    a.centre = arc_centre(a.start, a.mid, a.end);
    if (std::abs(a.centre.x) > kMaxRadius || std::abs(a.centre.y) > kMaxRadius) throw Unsupported{"an arc with a centre over 1 m away"};
    const Vec d = vec(a.start) - vec(a.centre);
    a.radius = std::sqrt(d.x * d.x + d.y * d.y);
    if (a.radius > static_cast<double>(kMaxRadius)) throw Unsupported{"an arc with a radius over 1 m"};
    return a;
}

}  // namespace

void require_in_range(P p) {
    if (std::abs(p.x) > kMaxCoord || std::abs(p.y) > kMaxCoord) throw Unsupported{"a coordinate over 0.5 m from the origin"};
}

std::int64_t kiround(double v) { return std::llround(std::clamp(v, -2147483648.0, 2147483647.0)); }

P half_way(P a, P b) { return {kiround(static_cast<double>(a.x + b.x) / 2.0), kiround(static_cast<double>(a.y + b.y) / 2.0)}; }

double norm(P v) {
    const double x = static_cast<double>(std::abs(v.x)), y = static_cast<double>(std::abs(v.y));
    if (x == y) return x * std::numbers::sqrt2;
    if (x == 0) return y;
    if (y == 0) return x;
    return std::hypot(x, y);
}

std::int64_t norm_int(P v) { return std::llround(norm(v)); }

double angle_of(Vec v) {
    if (v.x == 0.0 && v.y == 0.0) return 0;
    if (v.y == 0.0) return v.x >= 0 ? 0.0 : -180.0;
    if (v.x == 0.0) return v.y >= 0.0 ? 90.0 : -90.0;
    if (v.x == v.y) return v.x >= 0.0 ? 45.0 : -135.0;
    if (v.x == -v.y) return v.x >= 0.0 ? -45.0 : 135.0;
    return std::atan2(v.y, v.x) / kDegree;
}

double normalized(double deg) {
    if (!(std::abs(deg) < 1e6)) deg = std::fmod(deg, 360.0);  // (no such angle comes from a board)
    while (deg < -0.0) deg += 360.0;
    while (deg >= 360.0) deg -= 360.0;
    return deg;
}

bool is_cardinal(double deg) {
    double a = normalized(deg);
    while (a >= 90.0) a -= 90.0;
    return a == 0.0;
}

P rotate(P p, double deg) {
    const Vec v = rotate_exact(vec(p), deg);
    return {kiround(v.x), kiround(v.y)};
}

P rotate(P p, P centre, double deg) { return rotate(p - centre, deg) + centre; }

std::optional<P> intersect(P a, P b, P c, P d, bool ignore_endpoints) {
    if (std::max(a.x, b.x) < std::min(c.x, d.x) || std::max(c.x, d.x) < std::min(a.x, b.x) || std::max(a.y, b.y) < std::min(c.y, d.y) ||
        std::max(c.y, d.y) < std::min(a.y, b.y))
        return std::nullopt;
    const P dir1 = b - a, dir2 = d - c, offset = c - a;
    const std::int64_t det = cross(dir2, dir1);
    if (det == 0) {
        if (cross(dir1, offset) != 0) return std::nullopt;
        // SEG::checkCollinearOverlap, on the axis of the larger extent.
        const bool use_x = std::abs(dir1.x) >= std::abs(dir1.y);
        const auto on = [&](P p) { return use_x ? p.x : p.y; };
        const auto off = [&](P p) { return use_x ? p.y : p.x; };
        const std::int64_t lo1 = std::min(on(a), on(b)), hi1 = std::max(on(a), on(b)), lo2 = std::min(on(c), on(d)), hi2 = std::max(on(c), on(d));
        if (hi1 < lo2 || hi2 < lo1) return std::nullopt;
        const std::int64_t from = std::max(lo1, lo2), to = std::min(hi1, hi2);
        if (ignore_endpoints && from == to && (from == lo1 || from == hi1) && (from == lo2 || from == hi2)) return std::nullopt;
        const std::int64_t at = (from + to) / 2;
        std::int64_t other = off(a);
        if (on(a) != on(b)) other += rescale(at - on(a), off(b) - off(a), on(b) - on(a));
        return use_x ? P{at, other} : P{other, at};
    }
    const std::int64_t p2 = cross(dir2, offset), p1 = cross(dir1, offset);
    if (det > 0 ? (p1 < 0 || p1 > det || p2 < 0 || p2 > det) : (p1 > 0 || p1 < det || p2 > 0 || p2 < det)) return std::nullopt;
    if (ignore_endpoints && (p1 == 0 || p1 == det) && (p2 == 0 || p2 == det)) return std::nullopt;
    return P{c.x + rescale(p1, dir2.x, det), c.y + rescale(p1, dir2.y, det)};
}

// ---- Box ----

void Box::add(P p) {
    if (!valid) {
        lo = hi = p;
        valid = true;
        return;
    }
    lo = {std::min(lo.x, p.x), std::min(lo.y, p.y)};
    hi = {std::max(hi.x, p.x), std::max(hi.y, p.y)};
}

void Box::add(const Box& b) {
    if (!b.valid) return;
    add(b.lo);
    add(b.hi);
}

void Box::inflate(std::int64_t d) {
    lo = {lo.x - d, lo.y - d};
    hi = {hi.x + d, hi.y + d};
}

bool Box::contains(P p) const { return valid && p.x >= lo.x && p.x <= hi.x && p.y >= lo.y && p.y <= hi.y; }

// ---- arcs and curves ----

P arc_centre(P start, P mid, P end) {
    const Vec c = creep::kicad::calc_arc_center(vec(start), vec(mid), vec(end));
    return {std::llround(c.x), std::llround(c.y)};
}

bool is_straight_arc(P start, P mid, P end) {
    if (start == end) return false;
    if (cross(mid - start, end - start) == 0) return true;
    const Vec c = creep::kicad::calc_arc_center_exact(vec(start), vec(mid), vec(end));
    constexpr double lo = -2147483648.0 + 100, hi = 2147483647.0 - 100;
    return !(c.x >= lo && c.x <= hi && c.y >= lo && c.y <= hi);
}

ShapeArc ShapeArc::through(P start, P mid, P end, std::int64_t width) {
    ShapeArc a;
    a.start = start;
    a.mid = mid;
    a.end = end;
    a.width = width;
    return with_centre(a);
}

static ShapeArc arc_points(P centre, P start, double angle, std::int64_t width) {
    const Vec c = vec(centre), from = vec(start) - c;
    const Vec mid = rotate_exact(from, -angle / 2.0) + c, end = rotate_exact(from, -angle) + c;
    return {start, {kiround(mid.x), kiround(mid.y)}, {kiround(end.x), kiround(end.y)}, {}, 0, width};
}

ShapeArc ShapeArc::about(P centre, P start, double angle, std::int64_t width) {
    return with_centre(arc_points(centre, start, angle, width));
}

Box arc_box(P centre, P start, double angle, std::int64_t width) {
    const ShapeArc a = arc_points(centre, start, angle, width);
    // SHAPE_ARC::update_values skips the quadrant points at INT_MAX / 2.
    // The rounded points alone give the box. Keep the range checks for distances.
    const Vec d = vec(start) - vec(arc_centre(start, a.mid, a.end));
    if (std::sqrt(dot(d, d)) < std::numeric_limits<std::int32_t>::max() / 2.0) return with_centre(a).box();
    Box b;
    for (P p : {start, a.mid, a.end}) b.add(p);
    if (width) b.inflate((width + 1) / 2 + 1);
    return b;
}

double ShapeArc::start_angle() const { return normalized(angle_of(vec(start - centre))); }

double ShapeArc::central_angle() const {
    if (start == end) return 360.0;
    double a = angle_of(vec(end - centre)) - angle_of(vec(start - centre));
    if (cross(end - mid, start - mid) > 0) {  // IsCCW
        if (a < 0.0) a += 360.0;
    } else if (a > 0.0) {
        a -= 360.0;
    }
    return a;
}

bool ShapeArc::slice_contains(P p) const {
    const double sa = start_angle(), ca = central_angle(), ea = sa + ca;
    double phi = normalized(angle_of(vec(p - centre)));
    if (ca >= 0.0) {
        while (phi < sa) phi += 360.0;
        return phi <= ea;
    }
    while (phi > sa) phi -= 360.0;
    return phi >= ea;
}

Box ShapeArc::box() const {
    Box b;
    for (const P& p : {start, mid, end}) b.add(p);
    double from = start_angle(), to = from + central_angle();
    if (from > to) std::swap(from, to);
    const std::int64_t r = kiround(radius);
    const std::array<P, 4> quadrant{P{r, 0}, P{0, r}, P{-r, 0}, P{0, -r}};
    for (int q = static_cast<int>(std::ceil(from / 90.0)); q <= static_cast<int>(std::floor(to / 90.0)); ++q)
        b.add(centre + quadrant[static_cast<std::size_t>(((q % 4) + 4) % 4)]);
    if (width != 0) b.inflate(kiround(static_cast<double>(width) / 2.0) + 1);
    return b;
}

std::vector<P> arc_polyline(const ShapeArc& a, int max_error) {
    double r = a.radius;
    const double sa = a.start_angle(), ca = a.central_angle();
    const double half_error = std::max(1.0, max_error / 2.0);
    const double external = r + static_cast<double>(a.width) / 2.0;
    int n = 0;
    double effective = external;
    if (!(external < half_error || static_cast<double>(isqrt(kicad_int::squared_distance(a.start, a.end, a.mid))) < half_error)) {
        n = arc_segment_count(static_cast<int>(external), max_error, ca);
        effective = end_segment_delta(static_cast<int>(external), static_cast<int>(n * 360.0 / std::fabs(ca)));
    }
    r += effective / 2;
    n *= 2;
    Chain out;
    out.append(a.start);
    for (int i = 1; i < n; i += 2) {
        const double at = sa + (ca * i) / n;
        out.append(P{kiround(static_cast<double>(a.centre.x) + r * cos_deg(at)), kiround(static_cast<double>(a.centre.y) + r * sin_deg(at))});
    }
    out.append(a.end);
    return out.points();
}

// ---- BEZIER_POLY (libs/kimath/src/bezier_curves.cpp), cubic curves ----

namespace {

struct Cubic {
    std::array<Vec, 4> p;

    bool flat(double max_error) const {
        const Vec delta = p[3] - p[0], d21 = p[1] - p[0], d31 = p[2] - p[0];
        const double c1 = cross(delta, d21), c2 = cross(delta, d31);
        const double inv = 1.0 / dot(delta, delta);
        const double d1 = (c1 * c1) * inv, d2 = (c2 * c2) * inv;
        const double factor = c1 * c2 > 0.0 ? 3.0 / 4.0 : 4.0 / 9.0;
        const double f2 = factor * factor, tol = max_error * max_error;
        return d1 * f2 <= tol && d2 * f2 <= tol;
    }

    bool nan() const {
        return std::any_of(p.begin(), p.end(), [](Vec v) { return std::isnan(v.x) || std::isnan(v.y); });
    }

    void subdivide(double t, Cubic& left, Cubic& right) const {
        const Vec l1 = p[0] + (p[1] - p[0]) * t, tmp = p[1] + (p[2] - p[1]) * t, l2 = l1 + (tmp - l1) * t;
        const Vec r2 = p[2] + (p[3] - p[2]) * t, r1 = tmp + (r2 - tmp) * t, shared = l2 + (r1 - l2) * t;
        left.p = {p[0], l1, l2, shared};
        right.p = {shared, r1, r2, p[3]};
    }

    double third_deviation() const {
        const Vec d = p[1] - p[0];
        const double len_sq = dot(d, d);
        if (len_sq < 1e-6) return 0.0;
        const double len = std::sqrt(len_sq);
        const double r = (p[1].y - p[0].y) / len, s = (p[0].x - p[1].x) / len, u = (p[1].x * p[0].y - p[0].x * p[1].y) / len;
        return std::abs(r * p[2].x + s * p[2].y + u);
    }

    // 0, 1, or -1: "potentially 2 or 0".
    int inflections() const {
        const Vec d21 = p[1] - p[0], d32 = p[2] - p[1], d43 = p[3] - p[2];
        if (cross(d21, d32) * cross(d32, d43) < 0.0) return 1;
        if (cross(d21, d32) * cross(d21, d43) > 0.0) return 0;
        return (dot(d21, d32) > 0.0) != (dot(d32, d43) > 0.0) ? 0 : -1;
    }

    int find_inflections(double& t1, double& t2) const {
        const Vec A{-p[0].x + 3 * p[1].x - 3 * p[2].x + p[3].x, -p[0].y + 3 * p[1].y - 3 * p[2].y + p[3].y};
        const Vec B{3 * p[0].x - 6 * p[1].x + 3 * p[2].x, 3 * p[0].y - 6 * p[1].y + 3 * p[2].y};
        const Vec C{-3 * p[0].x + 3 * p[1].x, -3 * p[0].y + 3 * p[1].y};
        const double a = 3 * cross(A, B), b = 3 * cross(A, C), c = cross(B, C), r2 = b * b - 4 * a * c;
        t1 = t2 = 0.0;
        if (!(r2 >= 0.0 && a != 0.0)) return 0;
        const double r = std::sqrt(r2);
        double u = (-b + r) / (2 * a), v = (-b - r) / (2 * a);
        const bool in_u = u > 0.0 && u < 1.0, in_v = v > 0.0 && v < 1.0;
        if (in_u && in_v) {
            if (u > v) std::swap(u, v);
            t1 = u;
            t2 = v;
            return v - u > 0.00001 ? 2 : 1;
        }
        if (!in_u && !in_v) return 0;
        t1 = in_u ? u : v;
        return 1;
    }
};

class Flattener {
public:
    Flattener(std::vector<Vec>& out, double max_error) : out_(out), err_(max_error) {}

    void curve(const Cubic& c) {
        out_.push_back(c.p[0]);
        double t1 = 0, t2 = 0;
        const int n = c.inflections() == 0 ? 0 : c.find_inflections(t1, t2);
        if (n == 0) return parabolic(c);
        Cubic first, rest;
        c.subdivide(t1, first, rest);
        parabolic(first);
        if (n == 1) return parabolic(rest);
        if (rest.find_inflections(t1, t2) == 0) {
            out_.push_back(rest.p[3]);
            return;
        }
        Cubic second, third;
        rest.subdivide(t1, second, third);
        recursive(second);
        parabolic(third);
    }

private:
    std::vector<Vec>& out_;
    double err_;
    int steps_ = 0;

    // KiCad has no limit: a curve that never gets flat (a NaN) would not end.
    void step() {
        if (++steps_ > 1000000) throw Unsupported{"a Bezier curve with too many parts"};
    }

    void recursive(const Cubic& c) {
        std::vector<Cubic> stack{c};
        while (!stack.empty()) {
            step();
            const Cubic top = stack.back();
            stack.pop_back();
            if (top.p[3].x == top.p[0].x && top.p[3].y == top.p[0].y) continue;
            if (top.flat(err_)) {
                out_.push_back(top.p[3]);
                continue;
            }
            Cubic left, right;
            top.subdivide(0.5, left, right);
            stack.push_back(right);
            stack.push_back(left);
        }
    }

    void parabolic(Cubic c) {
        for (;;) {
            step();
            if (c.nan()) return;
            if (c.flat(err_)) {
                out_.push_back(c.p[3]);
                return;
            }
            const double t = 2 * std::sqrt(err_ / (3.0 * c.third_deviation()));
            if (t > 1.0) return recursive(c);
            Cubic first, rest;
            c.subdivide(t, first, rest);
            if (first.flat(err_)) {
                out_.push_back(first.p[3]);
            } else {
                recursive(first);
            }
            c = rest;
        }
    }
};

}  // namespace

std::vector<P> bezier_polyline(P start, P c1, P c2, P end, int max_error) {
    std::vector<Vec> pts;
    Flattener(pts, max_error <= 0 ? 10.0 : max_error).curve({{vec(start), vec(c1), vec(c2), vec(end)}});
    std::vector<P> out;
    out.reserve(pts.size());
    for (const Vec& v : pts) out.push_back({kiround(v.x), kiround(v.y)});
    return out;
}

// ---- SHAPE_LINE_CHAIN (shape_line_chain.cpp) ----

std::size_t Chain::segment_count() const { return pts_.empty() ? 0 : pts_.size() - (closed_ ? 0 : 1); }

std::pair<P, P> Chain::segment(std::size_t i) const { return {pts_[i], pts_[i + 1 < pts_.size() ? i + 1 : 0]}; }

bool Chain::shared(std::size_t i) const { return i < shapes_.size() && shapes_[i].first != kPoint && shapes_[i].second != kPoint; }

int Chain::arc_at(std::size_t i) const { return shared(i) ? shapes_[i].second : shapes_[i].first; }

std::size_t Chain::arc_index(std::size_t i) const { return static_cast<std::size_t>(arc_at(i)); }

bool Chain::is_arc_segment(std::size_t i) const {
    if (shapes_.empty()) return false;
    std::size_t next = i + 1;
    if (next > shapes_.size() - 1) {
        if (next != shapes_.size() || !closed_ || !shared(0)) return false;
        next = 0;
    }
    return shapes_[i] != std::pair(kPoint, kPoint) && arc_at(i) == shapes_[next].first;
}

bool Chain::arc_start(std::size_t i) const {
    if (!is_arc_segment(i)) return false;
    return shared(i) || arcs_[arc_index(i)].start == pts_[i];
}

void Chain::fix_rotation() {
    if (shapes_.size() <= 1) return;
    std::size_t turns = 0;
    while (arc_at(0) != kPoint && !arc_start(0)) {
        std::rotate(pts_.rbegin(), pts_.rbegin() + 1, pts_.rend());
        std::rotate(shapes_.rbegin(), shapes_.rbegin() + 1, shapes_.rend());
        if (turns++ > shapes_.size()) return;
    }
}

void Chain::merge_ends() {
    if (!closed_ || pts_.size() < 2 || pts_.front() != pts_.back()) return;
    if (const int last = arc_at(shapes_.size() - 1); last != kPoint) {
        shapes_.front().second = shapes_.front().first;
        shapes_.front().first = last;
    }
    pts_.pop_back();
    shapes_.pop_back();
    fix_rotation();
}

void Chain::append(P p) {
    if (!pts_.empty() && pts_.back() == p) return;
    pts_.push_back(p);
    shapes_.emplace_back(kPoint, kPoint);
}

void Chain::append(const Chain& other) {
    if (other.pts_.empty()) return;
    const int base = static_cast<int>(arcs_.size());
    arcs_.insert(arcs_.end(), other.arcs_.begin(), other.arcs_.end());
    const auto shifted = [&](std::pair<int, int> s) {
        if (s.first != kPoint) s.first += base;
        if (s.second != kPoint) s.second += base;
        return s;
    };
    if (pts_.empty() || other.pts_[0] != pts_.back()) {
        pts_.push_back(other.pts_[0]);
        shapes_.push_back(shifted(other.shapes_[0]));
    } else if (other.is_arc_segment(0)) {
        auto& last = shapes_.back();
        (last == std::pair(kPoint, kPoint) ? last.first : last.second) = other.shapes_[0].first + base;
    }
    for (std::size_t i = 1; i < other.pts_.size(); ++i) {
        pts_.push_back(other.pts_[i]);
        shapes_.push_back(shifted(other.shapes_[i]));
    }
    merge_ends();
}

void Chain::append(const ShapeArc& arc, int max_error) {
    Chain c;
    for (const P& p : arc_polyline(arc, max_error)) c.append(p);
    if (c.pts_.size() > 2) {
        c.arcs_.push_back(arc);
        c.arcs_.back().width = 0;
        for (auto& s : c.shapes_) s.first = 0;
    }
    append(c);
}

void Chain::set_closed() {
    closed_ = true;
    merge_ends();
}

void Chain::rotate(double deg) {
    for (P& p : pts_) p = kicad_shapes::rotate(p, deg);
    for (ShapeArc& a : arcs_)
        a = ShapeArc::through(kicad_shapes::rotate(a.start, deg), kicad_shapes::rotate(a.mid, deg), kicad_shapes::rotate(a.end, deg), a.width);
}

void Chain::move(P by) {
    for (P& p : pts_) p = p + by;
    for (ShapeArc& a : arcs_) a = ShapeArc::through(a.start + by, a.mid + by, a.end + by, a.width);
}

void Chain::clear_arcs() {
    arcs_.clear();
    std::fill(shapes_.begin(), shapes_.end(), std::pair(kPoint, kPoint));
}

Box Chain::box() const {
    Box b;
    for (const P& p : pts_) b.add(p);
    return b;
}

bool Chain::contains(P p, const Box& own) const {
    if (!closed_ || pts_.size() < 3 || !own.contains(p)) return false;
    bool inside = false;
    for (std::size_t i = 0; i < pts_.size(); ++i) {
        const auto [p1, p2] = segment(i);
        const P diff = p2 - p1;
        if (diff.y == 0) continue;
        const std::int64_t d = rescale(diff.x, p.y - p1.y, diff.y);
        if ((p1.y >= p.y) != (p2.y >= p.y) && p.x - p1.x < d) inside = !inside;
    }
    return inside;
}

bool Chain::meets(const Chain& other, const Box& a, const Box& b) const {
    const std::size_t n = segment_count(), m = other.segment_count();
    if (n == 0 || m == 0) return false;
    if (a.hi.x < b.lo.x || b.hi.x < a.lo.x || a.hi.y < b.lo.y || b.hi.y < a.lo.y) return false;
    std::vector<std::size_t> order(m);
    for (std::size_t i = 0; i < m; ++i) order[i] = i;
    const auto min_x = [&](std::size_t i) { return std::min(other.segment(i).first.x, other.segment(i).second.x); };
    std::sort(order.begin(), order.end(), [&](std::size_t i, std::size_t j) { return min_x(i) < min_x(j); });
    for (std::size_t i = 0; i < n; ++i) {
        const auto [p, q] = segment(i);
        if (std::max(p.x, q.x) < b.lo.x || std::min(p.x, q.x) > b.hi.x || std::max(p.y, q.y) < b.lo.y || std::min(p.y, q.y) > b.hi.y) continue;
        for (const std::size_t j : order) {
            if (min_x(j) > std::max(p.x, q.x)) break;
            const auto [r, s] = other.segment(j);
            if (kicad_int::intersects(p, q, r, s)) return true;
        }
    }
    return false;
}

// ---- ROUNDRECT::TransformToPolygon (roundrect.cpp, shape_utils.cpp) ----

Chain round_rect(P pos, std::int64_t w, std::int64_t h, std::int64_t radius, int max_error, bool normalize) {
    if (normalize || w < 0 || h < 0) {
        if (w < 0) pos.x += w, w = -w;
        if (h < 0) pos.y += h, h = -h;
    }
    radius = std::clamp<std::int64_t>(radius, 0, std::min(w, h) / 2);
    max_error /= 5;
    Chain out(true);
    const std::int64_t xe = w - 2 * radius, ye = h - 2 * radius;
    if (w <= 0 || h <= 0) return out;
    if (radius == 0) {
        for (const P& p : {pos, pos + P{w, 0}, pos + P{w, h}, pos + P{0, h}}) out.append(p);
        return out;
    }
    const P r{radius, radius};
    if (xe == 0 && ye == 0) {
        out.append(ShapeArc::about(pos + r, pos + P{0, radius}, 360.0, 0), max_error);
        out.set_closed();
        return out;
    }
    const auto arc = [&](P centre, P from, double angle) { out.append(ShapeArc::about(pos + r + centre, pos + r + centre + from, angle, 0), max_error); };
    if (xe > 0) {
        out.append(pos + P{radius, 0});
        out.append(pos + P{radius + xe, 0});
        if (ye > 0) {
            arc({xe, 0}, {0, -radius}, 90.0);
            out.append(pos + P{w, radius + ye});
            arc({xe, ye}, {radius, 0}, 90.0);
        } else {
            arc({xe, 0}, {0, -radius}, 180.0);
        }
        out.append(pos + P{radius, h});
        if (ye > 0) {
            arc({0, ye}, {0, radius}, 90.0);
            out.append(pos + P{0, radius});
            arc({0, 0}, {-radius, 0}, 90.0);
        } else {
            arc({0, 0}, {0, radius}, 180.0);
        }
    } else {
        out.append(pos + P{0, radius});
        arc({0, 0}, {-radius, 0}, 180.0);
        out.append(pos + P{w, radius + ye});
        arc({0, ye}, {radius, 0}, 180.0);
    }
    out.set_closed();
    return out;
}

// ---- nearest points (shape_nearest_points.cpp, shape_arc.cpp) ----

Part Part::segment(P a, P b, std::int64_t width) {
    Part p;
    p.kind = Kind::Segment;
    p.a = a;
    p.b = b;
    p.width = width;
    return p;
}

Part Part::circle(P c, std::int64_t r) {
    Part p;
    p.kind = Kind::Circle;
    p.a = c;
    p.radius = r;
    return p;
}

Part Part::of_arc(const ShapeArc& arc) {
    Part p;
    p.kind = Kind::Arc;
    p.arc = arc;
    return p;
}

Part Part::outline_arc(P centre, P start, double angle, std::int64_t width) {
    const ShapeArc a = arc_points(centre, start, angle, width);
    // The marker search can visit every graphic, including a chord traced by
    // OutlineTest::add_open. Fitting a circle to its rounded points gives a
    // spurious distant centre. Keep full circles (equal ends) as arcs.
    if (a.start != a.end && kicad_int::intersects(a.start, a.end, a.mid, a.mid))
        return segment(a.start, a.end, width);
    return of_arc(with_centre(a));
}

Part Part::polygon(const Chain& c) {
    Part p;
    p.kind = Kind::Polygon;
    p.pts = c.points();
    return p;
}

Box Part::box() const {
    Box out;
    switch (kind) {
        case Kind::Segment:
            out.add(a);
            out.add(b);
            out.inflate((width + 1) / 2);
            break;
        case Kind::Circle:
            out.add(a);
            out.inflate(radius);
            break;
        case Kind::Arc:
            return arc.box();
        case Kind::Polygon:
            for (const P& p : pts) out.add(p);
            break;
    }
    return out;
}

namespace {

using Pair = std::pair<P, P>;  // the point on the first shape, then on the second

std::int64_t square_gap(const Pair& p) { return norm2(p.second - p.first); }

void step_toward(P& p, P to, std::int64_t width) { p = p + resize(to - p, width / 2); }

// SEG::NearestPoint( SEG ): the point of a-b nearest c-d.
P nearest_on(P a, P b, P c, P d) {
    if (const auto p = intersect(a, b, c, d, false)) return *p;
    const P n2 = nearest_point(a, b, c), n3 = nearest_point(a, b, d);
    const std::array<P, 4> out{a, b, n2, n3};
    const std::array<std::int64_t, 4> dist{norm2(nearest_point(c, d, a) - a), norm2(nearest_point(c, d, b) - b), norm2(n2 - c), norm2(n3 - d)};
    return out[static_cast<std::size_t>(std::min_element(dist.begin(), dist.end()) - dist.begin())];
}

Pair segment_segment(P a, P b, P c, P d) {
    const P p = nearest_on(a, b, c, d);
    return {p, nearest_point(c, d, p)};
}

Pair circle_segment(P c, std::int64_t r, P a, P b) {
    const P on = nearest_point(a, b, c);
    if (on == c) {
        const P d = b - a;
        return {c + resize({-d.y, d.x}, r), on};
    }
    return {c + resize(on - c, r), on};
}

Pair circle_circle(P c1, std::int64_t r1, P c2, std::int64_t r2) {
    const P d = c2 - c1;
    if (norm_int(d) == 0) return {c1 + P{r1, 0}, c2 + P{r2, 0}};
    return {c1 + resize(d, r1), c2 - resize(d, r2)};
}

// The best pair so far, by the strict comparison KiCad uses.
struct Best {
    std::int64_t dist = kFar;
    Pair at;
    void offer(P a, P b) { offer(a, b, norm2(a - b)); }
    void offer(P a, P b, std::int64_t d) {
        if (d >= dist) return;
        dist = d;
        at = {a, b};
    }
    // The end of SHAPE_ARC::NearestPoints: the first point moves out by half the arc's width.
    void widen(std::int64_t width) {
        step_toward(at.first, at.second, width);
        dist = dist < (width / 2) * (width / 2) ? 0 : square_gap(at);
    }
};

Best arc_circle(const ShapeArc& a, P c, std::int64_t r) {
    if (a.centre == c && a.radius == static_cast<double>(r)) return {0, {a.start, a.start}};
    const Disc own = disc_of(a), other{c, r};
    for (const P& p : own.meet(other))
        if (a.slice_contains(p)) return {0, {p, p}};
    Best best;
    for (const P& p : {a.start, a.end, own.nearest(c)})
        if (a.slice_contains(p)) best.offer(p, other.nearest(p));
    best.widen(a.width);
    return best;
}

Best arc_segment(const ShapeArc& a, P s, P e) {
    const Disc own = disc_of(a);
    for (const P& p : own.meet(s, e))
        if (a.slice_contains(p)) return {0, {p, p}};
    Best best;
    for (const P& p : {s, e})
        if (a.slice_contains(p)) best.offer(own.nearest(p), p);
    for (const P& p : {a.start, a.end}) best.offer(p, nearest_point(s, e, p));
    // (KiCad swaps the two points here.)
    if (const P p = nearest_point(s, e, a.centre); a.slice_contains(p)) best.offer(p, own.nearest(p));
    best.widen(a.width);
    return best;
}

Best arc_arc(const ShapeArc& a, const ShapeArc& b) {
    const Disc da = disc_of(a), db = disc_of(b);
    const std::int64_t centres = norm2(a.centre - b.centre), eps = kiround(std::min(a.radius, b.radius) / 1000);
    const bool colocated = centres < eps * eps;
    const std::array<P, 2> ends_a{a.start, a.end}, ends_b{b.start, b.end};
    Best best;
    const auto widen = [&] {
        step_toward(best.at.first, best.at.second, a.width);
        step_toward(best.at.second, best.at.first, b.width);
        const std::int64_t reach = a.width / 2 + b.width / 2;
        best.dist = best.dist < reach * reach ? 0 : square_gap(best.at);
        return best;
    };
    for (const P& p : ends_a)
        for (const P& q : ends_b) {
            best.offer(p, q);
            if (best.dist == 0) return best;
        }
    // An end in the other's slice replaces the pair found so far, nearer or not.
    for (const P& p : ends_a)
        if (b.slice_contains(p)) {
            best = {};
            best.offer(p, db.nearest(p));
            if (best.dist == 0) return best;
            if (colocated) return widen();
        }
    for (const P& q : ends_b)
        if (a.slice_contains(q)) {
            best = {};
            best.offer(da.nearest(q), q);
            if (best.dist == 0) return best;
            if (colocated) return widen();
        }
    if (colocated) return best;
    for (const P& p : da.meet(db))
        if (a.slice_contains(p) && b.slice_contains(p)) return {0, {p, p}};
    const bool contained = static_cast<double>(centres) < (a.radius - b.radius) * (a.radius - b.radius);
    const P pa = contained && a.radius <= b.radius ? da.furthest(b.centre) : da.nearest(b.centre);
    const P pb = contained && a.radius > b.radius ? db.furthest(a.centre) : db.nearest(a.centre);
    const bool in_a = a.slice_contains(pa), in_b = b.slice_contains(pb);
    if (in_a && in_b) {
        best.offer(pa, pb);
        return widen();
    }
    if (in_b)
        for (const P& p : ends_a) best.offer(p, pb);
    if (in_a)
        for (const P& q : ends_b) best.offer(pa, q);
    return widen();
}

Pair swapped(Pair p) { return {p.second, p.first}; }

// nearestPointsSingleShapes; none for a polygon with no points.
std::optional<Pair> nearest_pair(const Part& a, const Part& b) {
    using K = Part::Kind;
    // KiCad has one function for a circle and a segment, an arc and any other shape, and a
    // polygon and any other shape, and swaps the result for the other order.
    const auto reversed = [&]() -> std::optional<Pair> {
        const auto p = nearest_pair(b, a);
        return p ? std::optional(swapped(*p)) : std::nullopt;
    };
    Best best;
    const auto edges = [](const std::vector<P>& pts, auto&& f) {
        for (std::size_t i = 0; i < pts.size(); ++i) f(pts[i], pts[i + 1 < pts.size() ? i + 1 : 0]);
    };
    const auto found = [&]() -> std::optional<Pair> { return best.dist == kFar ? std::nullopt : std::optional(best.at); };
    switch (a.kind) {
        case K::Segment:
            if (b.kind == K::Arc) return reversed();
            if (b.kind == K::Segment) {
                Pair p = segment_segment(a.a, a.b, b.a, b.b);
                step_toward(p.first, p.second, a.width);
                step_toward(p.second, p.first, b.width);
                return p;
            }
            if (b.kind == K::Circle) {
                Pair p = swapped(circle_segment(b.a, b.radius, a.a, a.b));
                step_toward(p.first, p.second, a.width);
                return p;
            }
            edges(b.pts, [&](P c, P d) {
                const Pair p = segment_segment(a.a, a.b, c, d);
                best.offer(p.first, p.second);
            });
            if (best.dist != kFar) step_toward(best.at.first, best.at.second, a.width);
            return found();
        case K::Circle:
            if (b.kind == K::Arc || b.kind == K::Segment) return reversed();
            if (b.kind == K::Circle) return circle_circle(a.a, a.radius, b.a, b.radius);
            edges(b.pts, [&](P c, P d) {
                const Pair p = circle_segment(a.a, a.radius, c, d);
                best.offer(p.first, p.second);
            });
            return found();
        case K::Arc:
            if (b.kind == K::Arc) return arc_arc(a.arc, b.arc).at;
            if (b.kind == K::Circle) return arc_circle(a.arc, b.a, b.radius).at;
            if (b.kind == K::Segment) {
                Pair p = arc_segment(a.arc, b.a, b.b).at;
                step_toward(p.second, p.first, b.width);
                return p;
            }
            edges(b.pts, [&](P c, P d) {
                const Best p = arc_segment(a.arc, c, d);
                best.offer(p.at.first, p.at.second, p.dist);
            });
            return found();
        case K::Polygon:
            if (b.kind != K::Polygon) return reversed();
            edges(a.pts, [&](P c, P d) {
                edges(b.pts, [&](P e, P f) {
                    const Pair p = segment_segment(c, d, e, f);
                    best.offer(p.first, p.second);
                });
            });
            return found();
    }
    return std::nullopt;
}

}  // namespace

bool nearest_points(const std::vector<Part>& a, const std::vector<Part>& b, P& pa, P& pb) {
    Best best;
    for (const Part& x : a)
        for (const Part& y : b)
            if (const auto p = nearest_pair(x, y)) best.offer(p->first, p->second);
    if (best.dist == kFar) return false;
    pa = best.at.first;
    pb = best.at.second;
    return true;
}

}  // namespace hd::kicad_shapes
