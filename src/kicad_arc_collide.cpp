// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "kicad_arc_collide.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

#include "kicad_arc.hpp"
#include "kicad_creep.hpp"
#include "kicad_int.hpp"

namespace hd::kicad_arc {

namespace {

using creep::kicad::resized;
using kicad_int::P;

constexpr double kFar = std::numeric_limits<double>::infinity();

bool same(Vec p, Vec q) { return p.x == q.x && p.y == q.y; }

double norm2(Vec v) { return v.x * v.x + v.y * v.y; }

// EDA_ANGLE(VECTOR2D), in degrees. The division (not a product with 180 / pi) matters: the
// angle test compares the last bits.
double angle(Vec v) {
    if (v.x == 0 && v.y == 0) return 0;
    if (v.y == 0) return v.x >= 0 ? 0 : -180;
    if (v.x == 0) return v.y >= 0 ? 90 : -90;
    if (v.x == v.y) return v.x >= 0 ? 45 : -135;
    if (v.x == -v.y) return v.x >= 0 ? -45 : 135;
    return std::atan2(v.y, v.x) / (std::numbers::pi / 180);
}

double normalized(double a) {
    while (a < 0) a += 360;
    while (a >= 360) a -= 360;
    return a;
}

// CIRCLE::NearestPoint and FurthestPoint, on whole nanometres.
Vec on_circle(Vec c, double r, Vec p) {
    Vec v = p - c;
    if (v.x == 0 && v.y == 0) v.x = 1;
    return resized(v, r) + c;
}
Vec across_circle(Vec c, double r, Vec p) {
    Vec v = c - p;
    if (v.x == 0 && v.y == 0) v.x = 1;
    return resized(v, r) + c;
}

// CIRCLE::Intersect(CIRCLE): 0, 1 or 2 points.
int intersect(Vec c1, double r1, Vec c2, double r2, std::array<Vec, 2>& out) {
    const Vec to = c2 - c1;
    const double d = std::round(length(to));
    if (d > r1 + r2 || d < std::abs(r1 - r2) || d == 0) return 0;
    const double x = std::trunc((d * d + r1 * r1 - r2 * r2) / (2 * d));
    const double left = r1 * r1 - x * x;
    if (left < 0) return 0;
    const double y = std::round(std::sqrt(left));
    const double turn = std::atan2(to.y, to.x), s = std::sin(turn), c = std::cos(turn);
    auto placed = [&](double u, double v) { return Vec{std::round(u * c - v * s), std::round(u * s + v * c)} + c1; };
    out[0] = placed(x, y);
    if (y == 0) return 1;
    out[1] = placed(x, -y);
    return 2;
}

P whole(Vec v) { return {std::llround(v.x), std::llround(v.y)}; }

// p's projection on the line a-b (SEG::LineProject), or its nearest point on the segment
// (SEG::NearestPoint), in whole nanometres.
Vec project(Vec a, Vec b, Vec p, bool on_segment) {
    const Vec d = b - a, v = p - a;
    const double l2 = norm2(d), t = d.x * v.x + d.y * v.y;
    if (l2 == 0) return a;
    if (on_segment && t < 0) return a;
    if (on_segment && t > l2) return b;
    if (l2 > 4e18 || std::sqrt(l2 * norm2(v)) > 4e18)  // beyond KiCad's coordinates
        return {a.x + std::round(t / l2 * d.x), a.y + std::round(t / l2 * d.y)};
    const P pd = whole(d), pv = whole(v);
    const std::int64_t len2 = pd.x * pd.x + pd.y * pd.y, dot = pd.x * pv.x + pd.y * pv.y;
    return {a.x + static_cast<double>(kicad_int::rescale(dot, pd.x, len2)), a.y + static_cast<double>(kicad_int::rescale(dot, pd.y, len2))};
}

// SEG::Contains(VECTOR2I).
bool contains(Vec a, Vec b, Vec p) {
    if (norm2(b - a) > 4e18 || norm2(p - a) > 4e18) return norm2(project(a, b, p, true) - p) <= 3;
    return kicad_int::squared_distance(whole(a), whole(b), whole(p)) <= 3;
}

// CIRCLE::Intersect(SEG): 0, 1 or 2 points.
int intersect(Vec c, double r, Vec a, Vec b, std::array<Vec, 2>& out) {
    constexpr double kPrecision = 4;  // SHAPE::MIN_PRECISION_IU
    const Vec m = project(a, b, c, false);
    const double om = std::round(length(m - c));
    if (om > r + kPrecision) return 0;
    int n = 0;
    auto take = [&](Vec p) {
        if (contains(a, b, p)) out[static_cast<std::size_t>(n++)] = p;
    };
    if (om >= r - kPrecision) {
        take(m);
    } else {
        const Vec v = resized(b - a, std::trunc(std::sqrt(r * r - om * om)));
        take(v + m);
        take(m - v);
    }
    return n;
}

}  // namespace

int circle_intersections(Vec c, double r, Vec a, Vec b, std::array<Vec, 2>& out) {
    return intersect(c, r, a, b, out);
}

ArcShape::ArcShape(Vec start, Vec mid, Vec end, double width)
    : start_(start), end_(end), half_(std::trunc(width / 2)), centre_(kicad_arc_center(start, mid, end)) {
    radius_ = std::sqrt(norm2(start - centre_));
    whole_ = std::trunc(radius_);
    const double sa = angle(start - centre_), ea = angle(end - centre_);
    start_angle_ = normalized(sa);
    end_angle_ = normalized(ea);
    central_ = 360;
    if (same(start, end)) return;
    central_ = ea - sa;
    const Vec v1 = end - mid, v2 = start - mid;
    if (v1.x * v2.y - v1.y * v2.x > 0) {  // IsCCW
        if (central_ < 0) central_ += 360;
    } else if (central_ > 0) {
        central_ -= 360;
    }
}

bool ArcShape::large() const { return radius_ >= std::numeric_limits<int>::max() / 2.0; }

bool ArcShape::in_slice(Vec p) const {
    const double last = start_angle_ + central_;
    double phi = normalized(angle(p - centre_));
    if (central_ >= 0) {
        while (phi < start_angle_) phi += 360;
        return phi <= last;
    }
    while (phi > start_angle_) phi -= 360;
    return phi >= last;
}

bool ArcShape::meets_circle(Vec c, double r) const {
    if (same(centre_, c) && radius_ == r) return true;
    std::array<Vec, 2> cross;
    const int n = intersect(centre_, whole_, c, r, cross);
    for (int i = 0; i < n; ++i)
        if (in_slice(cross[static_cast<std::size_t>(i)])) return true;
    double best = kFar;  // the start at least is within the angles
    Vec pa, pb;
    for (Vec p : {start_, end_, on_circle(centre_, whole_, c)}) {
        if (!in_slice(p)) continue;
        const Vec q = on_circle(c, r, p);
        const double d = norm2(p - q);
        if (d >= best) continue;
        best = d;
        pa = p;
        pb = q;
    }
    return best < half_ * half_ || same(pa + resized(pb - pa, half_), pb);
}

// SHAPE_ARC::NearestPoints(SHAPE_CIRCLE) -> (ptA + ptB) / 2 (integer truncation).
Vec ArcShape::circle_collision_point(Vec c, double r) const {
    if (same(centre_, c) && radius_ == r) return start_;
    std::array<Vec, 2> cross;
    const int n = intersect(centre_, whole_, c, r, cross);
    for (int i = 0; i < n; ++i)
        if (in_slice(cross[static_cast<std::size_t>(i)])) return cross[static_cast<std::size_t>(i)];
    double best = kFar;
    Vec pa = start_, pb = on_circle(c, r, start_);
    for (Vec p : {start_, end_, on_circle(centre_, whole_, c)}) {
        if (!in_slice(p)) continue;
        const Vec q = on_circle(c, r, p);
        const double d = norm2(p - q);
        if (d >= best) continue;
        best = d;
        pa = p;
        pb = q;
    }
    pa = pa + resized(pb - pa, half_);
    return {std::trunc((pa.x + pb.x) / 2), std::trunc((pa.y + pb.y) / 2)};
}

// SHAPE_ARC::Collide(VECTOR2I).
bool ArcShape::within(Vec p, double reach) const {
    double d = std::round(std::abs(whole_ - length(p - centre_)));
    if (!same(start_, end_)) {
        const double at = normalized(normalized(angle(p - centre_)) - start_angle_);
        const double last = normalized(end_angle_ - start_angle_);
        if (central_ > 0 ? at > last : at < last) d = std::round(std::min(length(p - start_), length(p - end_)));
    }
    return d <= reach + half_;
}

// SHAPE_ARC::Collide(SEG).
bool ArcShape::meets_segment(Vec a, Vec b, double r) const {
    if (central_ > 180 && norm2(start_ - end_) < r * r) {  // nearly a circle: the disc, or a gap well inside it
        const double inner = std::trunc(radius_ - r);
        if (norm2(a - centre_) < inner * inner && norm2(b - centre_) < inner * inner) return false;
        const double d = norm2(project(a, b, centre_, true) - centre_);
        return d == 0 || d < (r + whole_) * (r + whole_);
    }
    std::array<Vec, 2> cross;
    const int n = intersect(centre_, whole_, a, b, cross);
    for (int i = 0; i < n; ++i)
        if (within(cross[static_cast<std::size_t>(i)], r)) return true;
    for (Vec p : {centre_, start_, end_})
        if (within(project(a, b, p, true), r)) return true;
    return within(a, r) || within(b, r);
}

// SHAPE_ARC::NearestPoints(SEG).
ArcShape::Near ArcShape::nearest(Vec a, Vec b) const {
    std::array<Vec, 2> cross;
    const int n = intersect(centre_, whole_, a, b, cross);
    for (int i = 0; i < n; ++i) {
        const Vec p = cross[static_cast<std::size_t>(i)];
        if (in_slice(p)) return {p, p, 0};
    }
    Near best{{}, {}, kFar};
    auto take = [&](Vec u, Vec v) {
        const double d = norm2(u - v);
        if (d < best.d2) best = {u, v, d};
    };
    for (Vec p : {a, b})
        if (in_slice(p)) take(on_circle(centre_, whole_, p), p);
    for (Vec p : {start_, end_}) take(p, project(a, b, p, true));
    const Vec s = project(a, b, centre_, true);
    if (in_slice(s)) take(s, on_circle(centre_, whole_, s));
    best.a = best.a + resized(best.b - best.a, half_);
    best.d2 = best.d2 < half_ * half_ ? 0 : norm2(best.a - best.b);
    return best;
}

// SHAPE_ARC::NearestPoints(SHAPE_RECT): the first of the nearest sides, then the distance between
// its two points. When the arc's edge is past the side, they are not one point.
bool ArcShape::meets_rect(const BBox& r) const {
    const Vec c[4] = {{r.minx, r.miny}, {r.maxx, r.miny}, {r.maxx, r.maxy}, {r.minx, r.maxy}};
    Near best{{}, {}, kFar};
    for (std::size_t i = 0; i < 4; ++i) {
        const Near n = nearest(c[i], c[(i + 1) % 4]);
        if (n.d2 < best.d2) best = n;
    }
    return same(best.a, best.b);
}

Vec ArcShape::rect_collision_point(const BBox& r) const {
    const Vec c[4] = {{r.minx, r.miny}, {r.maxx, r.miny}, {r.maxx, r.maxy}, {r.minx, r.maxy}};
    Near best{{}, {}, kFar};
    for (std::size_t i = 0; i < 4; ++i) {
        const Near n = nearest(c[i], c[(i + 1) % 4]);
        if (n.d2 < best.d2) best = n;
    }
    return {std::trunc((best.a.x + best.b.x) / 2), std::trunc((best.a.y + best.b.y) / 2)};
}

double ArcShape::arc_length() const {
    return std::abs(central_) * (std::numbers::pi / 180) * radius_;
}

// SHAPE_ARC::NearestPoints(SHAPE_ARC).
double ArcShape::squared_distance(const ArcShape& o) const {
    double d = kFar;
    Vec u, v;
    auto closer = [&](Vec p, Vec q) {
        const double e = norm2(p - q);
        if (e < d) {
            d = e;
            u = p;
            v = q;
        }
    };
    auto adjusted = [&] {  // adjustForArcWidths
        u = u + resized(v - u, half_);
        v = v + resized(u - v, o.half_);
        return d < (half_ + o.half_) * (half_ + o.half_) ? 0.0 : norm2(u - v);
    };
    const double apart2 = norm2(centre_ - o.centre_);
    const double epsilon = std::round(std::min(radius_, o.radius_) / 1000);
    const bool colocated = apart2 < epsilon * epsilon;

    for (Vec p : {start_, end_})
        for (Vec q : {o.start_, o.end_}) closer(p, q);
    if (d == 0) return 0;
    // An end within the other's angles replaces a nearer pair.
    for (Vec p : {start_, end_}) {
        if (!o.in_slice(p)) continue;
        u = p;
        v = on_circle(o.centre_, o.whole_, p);
        d = norm2(u - v);
        if (colocated || d == 0) return d == 0 ? 0 : adjusted();
    }
    for (Vec p : {o.start_, o.end_}) {
        if (!in_slice(p)) continue;
        u = on_circle(centre_, whole_, p);
        v = p;
        d = norm2(u - v);
        if (colocated || d == 0) return d == 0 ? 0 : adjusted();
    }
    if (colocated) return d;  // the distance between two ends, without the widths

    std::array<Vec, 2> cross;
    const int n = intersect(centre_, whole_, o.centre_, o.whole_, cross);
    for (int i = 0; i < n; ++i) {
        const Vec p = cross[static_cast<std::size_t>(i)];
        if (in_slice(p) && o.in_slice(p)) return 0;
    }
    // The closest points of the two whole circles.
    const bool contained = apart2 < (radius_ - o.radius_) * (radius_ - o.radius_);
    const Vec p = contained && radius_ <= o.radius_ ? across_circle(centre_, whole_, o.centre_) : on_circle(centre_, whole_, o.centre_);
    const Vec q = contained && radius_ > o.radius_ ? across_circle(o.centre_, o.whole_, centre_) : on_circle(o.centre_, o.whole_, centre_);
    const bool p_in = in_slice(p), q_in = o.in_slice(q);
    if (p_in && q_in) {
        closer(p, q);
        return adjusted();
    }
    if (q_in)
        for (Vec e : {start_, end_}) closer(e, q);
    if (p_in)
        for (Vec e : {o.start_, o.end_}) closer(p, e);
    return adjusted();
}

}  // namespace hd::kicad_arc
