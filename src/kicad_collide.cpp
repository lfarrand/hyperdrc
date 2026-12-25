// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// See kicad_collide.hpp. The names in the comments are KiCad's.
#include "kicad_collide.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

namespace hd::kicad_int {

namespace {

using Hit = std::optional<Collision>;
constexpr std::int64_t kFar = std::numeric_limits<std::int64_t>::max();

struct Seg {
    P a, b;
};

P operator+(P a, P b) { return {a.x + b.x, a.y + b.y}; }
P operator-(P a, P b) { return {a.x - b.x, a.y - b.y}; }
std::int64_t norm2(P p) { return p.x * p.x + p.y * p.y; }
std::int64_t square(std::int64_t v) { return v * v; }

// (int) sqrt(d): the root of a double, truncated.
std::int64_t root(std::int64_t v) { return static_cast<std::int64_t>(std::sqrt(static_cast<double>(v))); }

// VECTOR2I / 2: halves away from zero.
P middle(P a, P b) {
    auto half = [](std::int64_t v) { return (v + (v > 0) - (v < 0)) / 2; };
    return {half(a.x + b.x), half(a.y + b.y)};
}

// VECTOR2::EuclideanNorm
std::int64_t norm(P p) {
    const double x = std::abs(static_cast<double>(p.x)), y = std::abs(static_cast<double>(p.y));
    if (x == y) return std::llround(x * std::numbers::sqrt2);
    if (x == 0) return std::llround(y);
    if (y == 0) return std::llround(x);
    return std::llround(std::hypot(x, y));
}

// VECTOR2::Resize, to a length that is not negative.
P resize(P v, std::int64_t len) {
    if (v.x == 0 && v.y == 0) return {};
    double x = 0, y = 0;
    if (std::abs(v.x) == std::abs(v.y)) {
        x = y = static_cast<double>(len) * (std::numbers::sqrt2 / 2);
    } else {
        const std::int64_t xx = v.x * v.x, yy = v.y * v.y;
        x = std::sqrt(static_cast<double>(rescale(len * len, xx, xx + yy)));
        y = std::sqrt(static_cast<double>(rescale(len * len, yy, xx + yy)));
    }
    const std::int64_t rx = std::llround(x), ry = std::llround(y);
    return {v.x < 0 ? -rx : rx, v.y < 0 ? -ry : ry};
}

// The first point of CIRCLE::Intersect(SEG).
std::optional<P> circle_meets(P centre, std::int64_t radius, Seg s) {
    constexpr std::int64_t kPrecision = 4;  // SHAPE::MIN_PRECISION_IU
    // SEG::LineProject
    P m = s.a;
    const P d = s.b - s.a;
    if (const std::int64_t l2 = norm2(d)) {
        const P p = centre - s.a;
        const std::int64_t t = d.x * p.x + d.y * p.y;
        m = s.a + P{rescale(t, d.x, l2), rescale(t, d.y, l2)};
    }
    auto on = [&](P p) { return squared_distance(s.a, s.b, p) <= 3; };  // SEG::Contains
    const std::int64_t om = norm(m - centre);
    if (om > radius + kPrecision) return std::nullopt;
    if (om >= radius - kPrecision) return on(m) ? std::optional<P>(m) : std::nullopt;
    const P along = resize(d, root(radius * radius - om * om));
    if (on(m + along)) return m + along;
    if (on(m - along)) return m - along;
    return std::nullopt;
}

// SHAPE_CIRCLE::Collide(SEG)
Hit circle_seg(const Solid& c, Seg s, std::int64_t clearance) {
    const P pn = nearest_point(s.a, s.b, c.a);
    const std::int64_t d2 = norm2(pn - c.a);
    if (d2 != 0 && d2 >= square(clearance + c.size)) return std::nullopt;
    P at = pn;
    if (d2 == 0) at = circle_meets(c.a, c.size, s).value_or(pn);
    return Collision{std::max<std::int64_t>(0, root(d2) - c.size), at};
}

// SHAPE_SEGMENT::Collide(SEG), and of a point
Hit segment_seg(const Solid& w, Seg s, std::int64_t clearance) {
    const bool point = s.a == s.b;
    const std::int64_t half = (w.size + 1) / 2;
    const std::int64_t d2 = point ? squared_distance(w.a, w.b, s.a) : squared_distance(w.a, w.b, s.a, s.b);
    if (d2 != 0 && d2 >= square(half + clearance)) return std::nullopt;
    return Collision{std::max<std::int64_t>(0, root(d2) - half), point ? nearest_point(w.a, w.b, s.a) : nearest_point(w.a, w.b, s.a, s.b)};
}

// SHAPE_RECT's sides, in the order that its Collide functions use.
std::vector<Seg> sides(const Solid& r) {
    const P p0 = r.a, p1{r.a.x, r.b.y}, p2 = r.b, p3{r.b.x, r.a.y};
    return {{p0, p1}, {p1, p2}, {p2, p3}, {p3, p0}};
}
bool in_rect(const Solid& r, P p) { return p.x >= r.a.x && p.x <= r.b.x && p.y >= r.a.y && p.y <= r.b.y; }

// SHAPE_RECT::Collide(SEG)
Hit rect_seg(const Solid& r, Seg s, std::int64_t clearance) {
    if (in_rect(r, s.a)) return Collision{0, s.a};
    if (in_rect(r, s.b)) return Collision{0, s.b};
    std::int64_t best = kFar;
    P nearest;
    for (const Seg& side : sides(r)) {
        const std::int64_t d2 = squared_distance(side.a, side.b, s.a, s.b);
        if (d2 > best) continue;
        const P near = nearest_point(side.a, side.b, s.a, s.b);
        if (d2 < best || norm2(near - s.a) < norm2(nearest - s.a)) nearest = near;
        best = d2;
    }
    if (best != 0 && best >= square(clearance)) return std::nullopt;
    return Collision{root(best), nearest};
}

// The segments of a closed outline (a SHAPE_SIMPLE, or a SHAPE_RECT's Outline()).
std::vector<P> outline_of(const Solid& s) {
    if (s.kind == Solid::Kind::Simple) return s.pts;
    return {s.a, {s.b.x, s.a.y}, s.b, {s.a.x, s.b.y}};
}
std::vector<Seg> segments(const std::vector<P>& pts) {
    std::vector<Seg> out;
    for (std::size_t i = 0; i < pts.size(); ++i) out.push_back({pts[i], pts[(i + 1) % pts.size()]});
    return out;
}

// SHAPE_LINE_CHAIN_BASE::Collide(SEG)
Hit chain_seg(const std::vector<P>& pts, Seg s, std::int64_t clearance) {
    if (point_inside(pts, s.a)) return Collision{0, s.a};
    std::int64_t best = kFar;
    P nearest;
    for (const Seg& e : segments(pts)) {
        const std::int64_t d2 = squared_distance(e.a, e.b, s.a, s.b);
        if (d2 >= best) continue;
        nearest = nearest_point(e.a, e.b, s.a, s.b);
        best = d2;
        if (best == 0) break;
    }
    if (best != 0 && best >= square(clearance)) return std::nullopt;
    return Collision{root(best), nearest};
}

// Collide of a circle or a rectangle with an outline: segment by segment.
template <class F>
Hit shape_chain(P centre, const std::vector<P>& pts, std::int64_t clearance, F with) {
    if (point_inside(pts, centre)) return Collision{0, centre};
    Collision best{kFar, {}};
    for (const Seg& e : segments(pts)) {
        const Hit h = with(e);
        if (!h) continue;
        if (h->actual < best.actual) best = *h;
        if (best.actual == 0) break;
    }
    if (best.actual != 0 && best.actual >= clearance) return std::nullopt;
    return best;
}

// SEG::Collide(SEG): the distance, when they collide.
std::optional<std::int64_t> seg_seg(Seg a, Seg b, std::int64_t clearance) {
    if (a.a == a.b || b.a == b.b) {
        const std::int64_t d = isqrt(a.a == a.b ? squared_distance(b.a, b.b, a.a) : squared_distance(a.a, a.b, b.a));
        return d == 0 || d < clearance ? std::optional<std::int64_t>(d) : std::nullopt;
    }
    if (intersects(a.a, a.b, b.a, b.b)) return 0;
    std::int64_t best = kFar;
    for (std::int64_t d2 : {squared_distance(b.a, b.b, a.a), squared_distance(b.a, b.b, a.b), squared_distance(a.a, a.b, b.a),
                            squared_distance(a.a, a.b, b.b)})
        best = std::min(best, d2);
    if (best != 0 && best >= square(clearance)) return std::nullopt;
    return isqrt(best);
}

// Collide of two outlines.
Hit chain_chain(const std::vector<P>& a, const std::vector<P>& b, std::int64_t clearance) {
    if (!a.empty() && point_inside(b, a[0])) return Collision{0, a[0]};
    if (!b.empty() && point_inside(a, b[0])) return Collision{0, b[0]};
    std::vector<Seg> sa = segments(a), sb = segments(b);
    auto by_start = [](const Seg& x, const Seg& y) { return x.a.x < y.a.x || (x.a.x == y.a.x && x.a.y < y.a.y); };
    std::stable_sort(sa.begin(), sa.end(), by_start);
    std::stable_sort(sb.begin(), sb.end(), by_start);
    Collision best{kFar, {}};
    for (const Seg& x : sa)
        for (const Seg& y : sb) {
            const auto d = seg_seg(x, y, clearance);
            if (!d) continue;
            if (*d < best.actual) best = {*d, nearest_point(x.a, x.b, y.a, y.b)};
            if (best.actual == 0) break;
        }
    if (best.actual != 0 && best.actual >= clearance) return std::nullopt;
    return best;
}

// Collide of a shape with a SHAPE_SEGMENT: with its centre line, half its width further away.
template <class F>
Hit less_half(const Solid& wide, std::int64_t clearance, F with) {
    const std::int64_t half = wide.size / 2;
    Hit h = with(Seg{wide.a, wide.b}, clearance + half);
    if (h) h->actual = std::max<std::int64_t>(0, h->actual - half);
    return h;
}

// Collide(SHAPE_RECT, SHAPE_CIRCLE)
Hit rect_circle(const Solid& r, const Solid& c, std::int64_t clearance) {
    std::int64_t best = kFar;
    P nearest;
    for (const Seg& side : sides(r)) {
        const P pn = nearest_point(side.a, side.b, c.a);
        const std::int64_t d2 = norm2(pn - c.a);
        if (d2 >= best) continue;
        nearest = pn;
        best = d2;
        if (best == 0) break;
    }
    if (!in_rect(r, c.a) && best != 0 && best >= square(clearance + c.size)) return std::nullopt;
    return Collision{std::max<std::int64_t>(0, root(best) - c.size), nearest};
}

// collideSingleShapes
Hit single(const Solid& a, const Solid& b, std::int64_t clearance) {
    using K = Solid::Kind;
    if (a.kind == K::Segment && b.kind == K::Segment)
        return less_half(b, clearance, [&](Seg s, std::int64_t c) { return segment_seg(a, s, c); });
    // Any other pair with a segment has the segment second, whatever the order.
    if (a.kind == K::Segment) return single(b, a, clearance);
    if (b.kind == K::Segment)
        return less_half(b, clearance, [&](Seg s, std::int64_t c) {
            if (a.kind == K::Circle) return circle_seg(a, s, c);
            return a.kind == K::Rect ? rect_seg(a, s, c) : chain_seg(a.pts, s, c);
        });
    if (a.kind == K::Circle && b.kind == K::Circle) {
        const std::int64_t d2 = norm2(b.a - a.a);
        if (d2 != 0 && d2 >= square(clearance + a.size + b.size)) return std::nullopt;
        return Collision{std::max<std::int64_t>(0, root(d2) - a.size - b.size), middle(a.a, b.a)};
    }
    if (a.kind == K::Rect && b.kind == K::Circle) return rect_circle(a, b, clearance);
    if (a.kind == K::Circle && b.kind == K::Rect) return rect_circle(b, a, clearance);
    if (a.kind == K::Circle) return shape_chain(a.a, b.pts, clearance, [&](Seg s) { return circle_seg(a, s, clearance); });
    if (b.kind == K::Circle) return shape_chain(b.a, a.pts, clearance, [&](Seg s) { return circle_seg(b, s, clearance); });
    if (a.kind != b.kind) {
        const Solid& r = a.kind == K::Rect ? a : b;
        const Solid& o = a.kind == K::Rect ? b : a;
        // SHAPE_RECT::Centre: the low corner and half the size, truncated.
        const P centre{r.a.x + (r.b.x - r.a.x) / 2, r.a.y + (r.b.y - r.a.y) / 2};
        return shape_chain(centre, o.pts, clearance, [&](Seg s) { return rect_seg(r, s, clearance); });
    }
    return chain_chain(outline_of(a), outline_of(b), clearance);
}

}  // namespace

P nearest_point(P a, P b, P c, P d) {
    if (const auto p = intersection(a, b, c, d)) return *p;
    const P near_c = nearest_point(a, b, c), near_d = nearest_point(a, b, d);
    const std::pair<std::int64_t, P> at[] = {
        {norm2(nearest_point(c, d, a) - a), a}, {norm2(nearest_point(c, d, b) - b), b}, {norm2(near_c - c), near_c}, {norm2(near_d - d), near_d}};
    const std::pair<std::int64_t, P>* best = at;
    for (const auto& v : at)
        if (v.first < best->first) best = &v;
    return best->second;
}

bool point_inside(const std::vector<P>& outline, P p) {
    if (outline.size() < 3) return false;
    bool inside = false;
    for (std::size_t i = 0; i < outline.size(); ++i) {
        const P a = outline[i], b = outline[(i + 1) % outline.size()];
        if ((a.y >= p.y) == (b.y >= p.y)) continue;
        if (p.x - a.x < rescale(b.x - a.x, p.y - a.y, b.y - a.y)) inside = !inside;
    }
    return inside;
}

std::optional<Collision> collide(const std::vector<Solid>& a, const std::vector<Solid>& b, std::int64_t clearance) {
    Hit best;
    for (const Solid& x : a)
        for (const Solid& y : b) {
            const Hit h = single(x, y, clearance);
            if (h && (!best || h->actual < best->actual)) best = h;
            if (best && best->actual == 0) return best;
        }
    return best;
}

std::optional<P> collide_outline(const std::vector<P>& outline, const Solid& s) {
    if (outline.empty()) return std::nullopt;
    const bool circle = s.kind == Solid::Kind::Circle;
    if (point_inside(outline, s.a) && (circle || point_inside(outline, s.b))) return circle ? s.a : middle(s.a, s.b);
    std::int64_t best = kFar;
    P nearest;
    for (const Seg& e : segments(outline)) {
        const std::int64_t d2 = circle ? squared_distance(e.a, e.b, s.a) : squared_distance(e.a, e.b, s.a, s.b);
        if (d2 >= best) continue;
        best = d2;
        nearest = circle ? nearest_point(e.a, e.b, s.a) : nearest_point(e.a, e.b, s.a, s.b);
        if (best == 0) break;
    }
    if (best != 0 && best >= square(circle ? s.size : s.size / 2)) return std::nullopt;
    return nearest;
}

}  // namespace hd::kicad_int
