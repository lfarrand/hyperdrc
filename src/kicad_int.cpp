// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's integer distances (libs/kimath/src/geometry/seg.cpp, math/util.cpp,
// geometry/shape_circle.h, shape_segment.h, shape_arc.cpp and shape_collisions.cpp).
#include "kicad_int.hpp"

#include "core_shape.hpp"
#include "kicad_arc.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <numbers>

namespace hd::kicad_int {

std::uint64_t mul_add_div_portable(std::uint64_t a, std::uint64_t b, std::uint64_t add, std::uint64_t c) {
    // Long multiplication in 32-bit halves, then long division one bit at a time.
    const std::uint64_t a0 = a & 0xffffffffu, a1 = a >> 32, b0 = b & 0xffffffffu, b1 = b >> 32;
    const std::uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    const std::uint64_t mid = (p00 >> 32) + (p01 & 0xffffffffu) + (p10 & 0xffffffffu);
    std::uint64_t lo = (p00 & 0xffffffffu) | (mid << 32);
    std::uint64_t hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
    const std::uint64_t before = lo;
    lo += add;
    hi += lo < before;
    std::uint64_t q = 0, r = 0;
    for (int i = 127; i >= 0; --i) {
        const bool top = (r >> 63) != 0;
        r = (r << 1) | ((i >= 64 ? hi >> (i - 64) : lo >> i) & 1u);
        q <<= 1;
        if (top || r >= c) {
            r -= c;
            q |= 1u;
        }
    }
    return q;
}

namespace {

std::uint64_t mul_add_div(std::uint64_t a, std::uint64_t b, std::uint64_t add, std::uint64_t c) {
#if defined(__SIZEOF_INT128__)
    __extension__ typedef unsigned __int128 u128;  // (__extension__: not ISO, and said so)
    const u128 n = static_cast<u128>(a) * b + add;
    return static_cast<std::uint64_t>(n / c);
#else
    return mul_add_div_portable(a, b, add, c);
#endif
}

std::uint64_t magnitude(std::int64_t v) { return v < 0 ? 0 - static_cast<std::uint64_t>(v) : static_cast<std::uint64_t>(v); }

std::int64_t cross(P u, P v) { return u.x * v.y - u.y * v.x; }
std::int64_t dot(P u, P v) { return u.x * v.x + u.y * v.y; }
P sub(P u, P v) { return {u.x - v.x, u.y - v.y}; }
std::int64_t norm2(P u) { return dot(u, u); }

}  // namespace

std::int64_t rescale(std::int64_t a, std::int64_t b, std::int64_t c) {
    // KiCad: (n + c/2) / c, or (n - c/2) / c where n and c differ in sign, truncated: half away
    // from zero.
    const bool negative = (a != 0 && b != 0 && ((a < 0) != (b < 0))) != (c < 0);
    const std::uint64_t m = mul_add_div(magnitude(a), magnitude(b), magnitude(c) / 2, magnitude(c));
    return negative ? -static_cast<std::int64_t>(m) : static_cast<std::int64_t>(m);
}

std::int64_t isqrt(std::int64_t v) {
    if (v <= 0) return 0;
    auto r = static_cast<std::int64_t>(std::sqrt(static_cast<double>(v)));
    while (r * r > v) --r;
    while (r < 3037000499 && (r + 1) * (r + 1) <= v) ++r;
    return r;
}

P resize(P v, std::int64_t new_len) {
    if ((v.x == 0 && v.y == 0) || new_len == 0) return {0, 0};
    const std::uint64_t ux = magnitude(v.x), uy = magnitude(v.y), ul = magnitude(new_len);
    double nx = 0, ny = 0;
    if (ux == uy) {
        nx = ny = static_cast<double>(ul) * (std::numbers::sqrt2 / 2);
    } else if (ux <= (1ULL << 31) && uy <= (1ULL << 31) && ul <= (1ULL << 31)) {
        const std::uint64_t x2 = ux * ux, y2 = uy * uy, l2 = x2 + y2, nl2 = ul * ul;
        nx = std::sqrt(static_cast<double>(mul_add_div(nl2, x2, l2 / 2, l2)));
        ny = std::sqrt(static_cast<double>(mul_add_div(nl2, y2, l2 / 2, l2)));
    } else {
        const double len = std::hypot(static_cast<double>(ux), static_cast<double>(uy));
        nx = static_cast<double>(ul) * (static_cast<double>(ux) / len);
        ny = static_cast<double>(ul) * (static_cast<double>(uy) / len);
    }
    const std::int64_t rx = v.x < 0 ? -std::llround(nx) : std::llround(nx);
    const std::int64_t ry = v.y < 0 ? -std::llround(ny) : std::llround(ny);
    const std::int64_t s = new_len < 0 ? -1 : 1;
    return {rx * s, ry * s};
}

P nearest_point(P a, P b, P p) {
    const P d = sub(b, a);
    const std::int64_t l2 = norm2(d);
    if (l2 == 0) return a;
    const std::int64_t t = dot(d, sub(p, a));
    if (t < 0) return a;
    if (t > l2) return b;
    return {a.x + rescale(t, d.x, l2), a.y + rescale(t, d.y, l2)};
}

std::int64_t squared_distance(P a, P b, P p) {
    const P ab = sub(b, a), ap = sub(p, a);
    const std::int64_t e = dot(ap, ab);
    if (e <= 0) return norm2(ap);
    const std::int64_t f = norm2(ab);
    if (e >= f) return norm2(sub(p, b));
    const double g = static_cast<double>(norm2(ap)) - (static_cast<double>(e) * static_cast<double>(e)) / static_cast<double>(f);
    if (g < 0 || g > static_cast<double>(std::numeric_limits<std::int64_t>::max())) return 0;
    return std::llround(g);
}

bool intersects(P a, P b, P c, P d) {
    if (std::max(a.x, b.x) < std::min(c.x, d.x) || std::max(c.x, d.x) < std::min(a.x, b.x) || std::max(a.y, b.y) < std::min(c.y, d.y) ||
        std::max(c.y, d.y) < std::min(a.y, b.y))
        return false;
    const P dir1 = sub(b, a), dir2 = sub(d, c), offset = sub(c, a);
    const std::int64_t det = cross(dir2, dir1);
    if (det == 0) {
        if (cross(dir1, offset) != 0) return false;  // parallel, not collinear
        // Collinear: overlap on the axis of the larger extent (checkCollinearOverlap).
        const bool use_x = std::abs(dir1.x) >= std::abs(dir1.y);
        const std::int64_t s0 = use_x ? a.x : a.y, s1 = use_x ? b.x : b.y, t0 = use_x ? c.x : c.y, t1 = use_x ? d.x : d.y;
        return std::max(s0, s1) >= std::min(t0, t1) && std::max(t0, t1) >= std::min(s0, s1);
    }
    const std::int64_t p2 = cross(dir2, offset), p1 = cross(dir1, offset);
    if (det > 0) return !(p1 < 0 || p1 > det || p2 < 0 || p2 > det);
    return !(p1 > 0 || p1 < det || p2 > 0 || p2 < det);
}

std::optional<P> intersection(P a, P b, P c, P d) {
    if (!intersects(a, b, c, d)) return std::nullopt;
    const P dir1 = sub(b, a), dir2 = sub(d, c), offset = sub(c, a);
    const std::int64_t det = cross(dir2, dir1);
    if (det != 0) {
        const std::int64_t t = cross(dir1, offset);
        return P{c.x + rescale(t, dir2.x, det), c.y + rescale(t, dir2.y, det)};
    }
    // Collinear (checkCollinearOverlap): the middle of the overlap on the axis of a-b's larger
    // extent, and a-b's other coordinate there.
    const bool use_x = std::abs(dir1.x) >= std::abs(dir1.y);
    auto along = [&](P p) { return use_x ? p.x : p.y; };
    auto across = [&](P p) { return use_x ? p.y : p.x; };
    const std::int64_t lo = std::max(std::min(along(a), along(b)), std::min(along(c), along(d)));
    const std::int64_t hi = std::min(std::max(along(a), along(b)), std::max(along(c), along(d)));
    const std::int64_t s = (lo + hi) / 2;
    const std::int64_t extent = along(b) - along(a);
    const std::int64_t o = across(a) + (extent ? rescale(s - along(a), across(b) - across(a), extent) : 0);
    return use_x ? P{s, o} : P{o, s};
}

bool intersection(P a, P b, P c, P d, P& at) {
    auto hit = intersection(a, b, c, d);
    if (!hit) return false;
    at = *hit;
    return true;
}

P line_project(P a, P b, P p) {
    const P d = sub(b, a);
    const std::int64_t l2 = norm2(d);
    if (l2 == 0) return a;
    const std::int64_t t = dot(d, sub(p, a));
    return {a.x + rescale(t, d.x, l2), a.y + rescale(t, d.y, l2)};
}

std::int64_t squared_distance(P a, P b, P c, P d) {
    if (a == b) return squared_distance(c, d, a);
    if (c == d) return squared_distance(a, b, c);
    if (intersects(a, b, c, d)) return 0;
    std::int64_t m = std::numeric_limits<std::int64_t>::max();
    for (const P& v : {sub(nearest_point(c, d, a), a), sub(nearest_point(c, d, b), b), sub(nearest_point(a, b, c), c), sub(nearest_point(a, b, d), d)})
        m = std::min(m, norm2(v));
    return m;
}

std::int64_t collide_squared(P a0, P a1, bool a_circle, P b0, P b1, bool b_circle) {
    // A circle against anything straight: the other's nearest point to its centre (SHAPE_CIRCLE::
    // Collide(SEG); against a circle the centres, exactly).
    if (a_circle) return norm2(sub(nearest_point(b0, b1, a0), a0));
    if (b_circle) return norm2(sub(nearest_point(a0, a1, b0), b0));
    // SHAPE_SEGMENT::Collide(SEG): a point through SEG::SquaredDistance(VECTOR2I).
    if (b0 == b1) return squared_distance(a0, a1, b0);
    return squared_distance(a0, a1, b0, b1);
}

bool collides(std::int64_t dist_sq, std::int64_t clearance, std::int64_t ha, std::int64_t hb) {
    const std::int64_t m = clearance + ha + hb;
    return dist_sq == 0 || dist_sq < m * m;
}

// testHoleAgainstHole rounds the centre distance before it subtracts the
// radii. Each odd drill diameter loses half a nanometre in getHoleShape.
std::int64_t hole_gap(const CoreShape& a, const CoreShape& b) {
    return std::max<std::int64_t>(0, std::llround(kicad_norm(a.a - b.a)) - kicad_half(a.r) - kicad_half(b.r));
}

bool touching(std::int64_t dist_sq, std::int64_t ha, std::int64_t hb) {
    return static_cast<std::int64_t>(std::sqrt(static_cast<double>(dist_sq))) - ha - hb <= 0;
}

namespace {

using I = std::int64_t;
P ip(Vec p) { return {std::llround(p.x), std::llround(p.y)}; }
Vec vec(P p) { return {static_cast<double>(p.x), static_cast<double>(p.y)}; }
P add(P a, P b) { return {a.x + b.x, a.y + b.y}; }
I sq(I n) { return n * n; }
I norm(P p) { return std::llround(kicad_norm(vec(p))); }

P on_circle(P c, I r, P p, bool far = false) {
    P d = far ? sub(c, p) : sub(p, c);
    if (d == P{}) d.x = 1;
    return add(c, hd::kicad_int::resize(d, r));
}

// CIRCLE::Intersect. The centre distance is rounded, x is truncated and y is rounded.
template<class Contains>
bool circles_meet(P a, I r, P b, I s, Contains contains) {
    const I d = norm(sub(b, a));
    if (!d || d > r + s || d < std::abs(r - s)) return false;
    const I x = (sq(d) + sq(r) - sq(s)) / (2 * d);
    const I y = std::llround(std::sqrt(sq(r) - sq(x)));
    const double turn = -kicad_angle_deg(vec(sub(b, a)));
    for (I h : {y, -y})
        if (contains(add(a, ip(kicad_rotate(vec({x, h}), turn))))) return true;
    return false;
}

double normal(double a) { return a < 0 ? a + 360 : a; }

struct Ring {
    P c, s, e;
    I r, width;
    double start, turn;
    explicit Ring(const CoreShape& shape) {
        const Arc& arc = shape.arc;
        c = ip(arc.c);
        s = ip(arc.reversed ? arc.e : arc.s);
        e = ip(arc.reversed ? arc.s : arc.e);
        r = static_cast<I>(arc.r);
        width = kicad_half(shape.r);
        start = kicad_angle_deg(vec(sub(s, c)));
        turn = kicad_angle_deg(vec(sub(e, c))) - start;
        if (s == e) turn = 360;
        else if (arc.reversed && turn > 0) turn -= 360;
        else if (!arc.reversed && turn < 0) turn += 360;
        start = normal(start);
    }

    bool contains(P p) const {
        double t = normal(kicad_angle_deg(vec(sub(p, c))));
        if (turn >= 0) return (t < start ? t + 360 : t) <= start + turn;
        return (t > start ? t - 360 : t) >= start + turn;
    }

    bool disc(I clearance) const { return turn > 180 && norm2(sub(s, e)) < sq(clearance); }

    // SHAPE_ARC::Collide(point) uses the double form of CIRCLE::NearestPoint.
    Vec nearest(Vec v, double l2) const {
        auto component = [&](double x) {
            const double size = std::abs(v.x) == std::abs(v.y) ? static_cast<double>(r) * 0.70710678118654752440
                                                              : std::sqrt(static_cast<double>(sq(r)) * (x * x) / l2);
            return x < 0 ? -size : size;
        };
        return (l2 ? Vec{component(v.x), component(v.y)} : Vec{double(r), 0}) + vec(c);
    }

    I distance(P p, P* location = nullptr) const {
        const Vec v = vec(sub(p, c));
        const double l2 = dot(v, v);
        const Vec point = nearest(v, l2);
        I dist = std::llround(kicad_norm(point - vec(p)));
        // VECTOR2D to VECTOR2I truncates. For a rounded distance of zero
        // SHAPE_ARC rotates an integer radius to the candidate's angle.
        if (location) {
            *location = dist ? P{static_cast<I>(point.x), static_cast<I>(point.y)}
                             : add(c, ip(kicad_rotate(vec({r, 0}), -kicad_angle_deg(v))));
        }
        if (!dist) dist = std::llround(kicad_norm(vec(sub(s, c))) - std::sqrt(l2));
        if (s != e) {
            const double t = normal(normal(kicad_angle_deg(v)) - start);
            const double end = normal(normal(kicad_angle_deg(vec(sub(e, c)))) - start);
            if (turn > 0 ? t > end : t < end) {
                const I ds = norm(sub(p, s)), de = norm(sub(p, e));
                if (location) *location = ds < de ? s : e;
                dist = std::min(ds, de);
            }
        }
        return dist;
    }
};

template<class Test>
bool arc_intersection(const Ring& a, P p, P q, Test test) {
    // CIRCLE::Intersect(SEG) starts with the projection onto the infinite line.
    const P u = sub(q, p);
    const I n = norm2(u), t = dot(u, sub(a.c, p));
    const P m = n ? add(p, {rescale(t, u.x, n), rescale(t, u.y, n)}) : p;
    const I d = norm(sub(m, a.c));
    if (d <= a.r + 4) {
        const P offset = d >= a.r - 4 ? P{} : resize(u, isqrt(sq(a.r) - sq(d)));
        for (P x : {add(m, offset), sub(m, offset)})
            if (squared_distance(p, q, x) <= 3 && test(x)) return true;
    }
    return false;
}

// SHAPE_ARC::Collide(SEG) tests candidates in order. It keeps the last hit and
// stops only when the point touches the arc, before it subtracts the segment radius.
Hit segment_hit(const Ring& a, P mid, P p, P q, I half, I limit, P* location = nullptr) {
    const I clearance = limit + half;
    Hit hit;
    auto test = [&](I d) {
        if (d > clearance + a.width) return false;
        hit = {true, std::max<I>(0, d - a.width - half)};
        return d <= a.width;
    };
    const double radius = kicad_norm(vec(sub(a.c, a.s)));
    if (kicad_large_circle(radius)) {
        for (P x : {nearest_point(p, q, a.s), nearest_point(p, q, mid), nearest_point(p, q, a.e),
                    nearest_point(a.s, mid, p), nearest_point(a.s, mid, q), nearest_point(mid, a.e, p),
                    nearest_point(mid, a.e, q), p, q}) {
            if (test(isqrt(std::min(squared_distance(a.s, mid, x), squared_distance(mid, a.e, x))))) break;
        }
        return hit;
    }
    if (a.disc(clearance)) {
        const I inner = sq(static_cast<I>(radius - static_cast<double>(clearance)));
        if (norm2(sub(p, a.c)) < inner && norm2(sub(q, a.c)) < inner) return {};
        const I d = norm2(sub(nearest_point(p, q, a.c), a.c));
        return {collides(d, clearance, a.r, 0), std::max<I>(0, isqrt(d) - a.r - half)};
    }

    auto candidate = [&](P x) {
        P point;
        const I d = a.distance(x, location ? &point : nullptr);
        if (location && d <= clearance + a.width) *location = point;
        return test(d);
    };
    if (arc_intersection(a, p, q, candidate)) return hit;
    for (P x : {nearest_point(p, q, a.c), nearest_point(p, q, a.s), nearest_point(p, q, a.e), p, q})
        if (candidate(x)) break;
    return hit;
}

struct Pair {
    P x{}, y{};
    I distance = std::numeric_limits<I>::max();

    void keep(P a, P b, bool replace = false) {
        const I d = norm2(sub(a, b));
        if (replace || d < distance) *this = {a, b, d};
    }

    // Move the second point towards the adjusted first point.
    I adjusted(I a, I b) const {
        if (!distance || distance < sq(a + b)) return 0;
        const P left = add(x, resize(sub(y, x), a));
        const P right = add(y, resize(sub(left, y), b));
        return norm2(sub(left, right));
    }
};

I circle_distance(const Ring& a, P c, I r) {
    if (circles_meet(a.c, a.r, c, r, [&](P p) { return a.contains(p); })) return 0;
    Pair best;
    for (P p : {a.s, a.e, on_circle(a.c, a.r, c)})
        if (a.contains(p)) best.keep(p, on_circle(c, r, p));
    return best.adjusted(a.width, 0);
}

// SHAPE_ARC::NearestPoints(arc). Each endpoint in the other sweep replaces
// the previous pair. For close centres the first such endpoint decides.
I arc_distance(const Ring& a, const Ring& b, double ar, double br) {
    const I centres = norm2(sub(a.c, b.c));
    const bool close = centres < sq(std::llround(std::min(ar, br) / 1000));
    Pair best;
    for (P p : {a.s, a.e})
        for (P q : {b.s, b.e}) best.keep(p, q);
    if (!best.distance) return 0;
    for (P p : {a.s, a.e}) {
        if (!b.contains(p)) continue;
        best.keep(p, on_circle(b.c, b.r, p), true);
        if (close || !best.distance) return best.adjusted(a.width, b.width);
    }
    for (P q : {b.s, b.e}) {
        if (!a.contains(q)) continue;
        best.keep(on_circle(a.c, a.r, q), q, true);
        if (close || !best.distance) return best.adjusted(a.width, b.width);
    }
    if (close) return best.distance;
    if (circles_meet(a.c, a.r, b.c, b.r, [&](P p) { return a.contains(p) && b.contains(p); })) return 0;
    const bool inside = static_cast<double>(centres) < (ar - br) * (ar - br);
    const P x = on_circle(a.c, a.r, b.c, inside && ar < br);
    const P y = on_circle(b.c, b.r, a.c, inside && ar > br);
    if (a.contains(x) && b.contains(y)) best.keep(x, y);
    else if (b.contains(y)) {
        for (P p : {a.s, a.e}) best.keep(p, y);
    } else if (a.contains(x)) {
        for (P q : {b.s, b.e}) best.keep(x, q);
    }
    return best.adjusted(a.width, b.width);
}

// SHAPE_ARC::NearestPoints(SEG) adjusts the first point for the stroke.
// When the projection of the centre wins, that point is on the segment.
Pair arc_side(const Ring& a, P p, P q, bool& overlap) {
    Pair best;
    if (arc_intersection(a, p, q, [&](P x) {
            if (!a.contains(x)) return false;
            best = {x, x, 0};
            return true;
        })) return best;
    for (P x : {p, q})
        if (a.contains(x)) best.keep(on_circle(a.c, a.r, x), x);
    for (P x : {a.s, a.e}) best.keep(x, nearest_point(p, q, x));
    const P x = nearest_point(p, q, a.c);
    if (a.contains(x)) best.keep(x, on_circle(a.c, a.r, x));
    overlap = best.distance < sq(a.width);
    best.x = add(best.x, resize(sub(best.y, best.x), a.width));
    best.distance = norm2(sub(best.x, best.y));
    return best;
}

// SHAPE_RECT::Outline starts at the top left. The line chain ranks an
// overlap as zero and keeps the first such side. SHAPE_ARC then measures
// the adjusted points again, even when the stroke went past that side.
Pair arc_rect_pair(const Ring& arc, const BBox& box) {
    const P lo = ip({box.minx, box.miny}), hi = ip({box.maxx, box.maxy});
    P from = lo;
    Pair best;
    for (P to : {P{hi.x, lo.y}, hi, P{lo.x, hi.y}, lo}) {
        bool overlap = false;
        const Pair side = arc_side(arc, from, to, overlap);
        if (overlap || !side.distance) return side;
        if (side.distance < best.distance) best = side;
        from = to;
    }
    return best;
}

}  // namespace

std::optional<P> arc_segment_marker(const CoreShape& arc, const CoreShape& segment, I limit, double actual) {
    if (!arc.curved || arc.arc.line || segment.curved || !(arc.arc.r > 0 && !kicad_large_circle(arc.arc.r)) ||
        !(limit > 0 && arc.r >= 1 && segment.r >= 1 && static_cast<double>(limit) + arc.r + segment.r <= 1e9))
        return std::nullopt;
    // A shallow arc can have its centre outside the board. Bound the
    // differences used in the integer products, including those to the centre.
    for (Vec v : {arc.arc.s, arc.arc.e, arc.arc.mid, segment.a, segment.b})
        if (!(std::abs(v.x) <= 1e9 && std::abs(v.y) <= 1e9 &&
              std::abs(v.x - arc.arc.c.x) <= 2e9 && std::abs(v.y - arc.arc.c.y) <= 2e9)) return std::nullopt;

    const Ring a(arc);
    if (a.r != static_cast<I>(kicad_norm(vec(sub(a.s, a.c))))) return std::nullopt;
    const I half = kicad_half(segment.r), clearance = limit + half;
    P p = ip(segment.a), q = ip(segment.b);
    if (norm2(sub(q, a.c)) < norm2(sub(p, a.c))) std::swap(p, q);
    // The segment runs away from the circle. It cannot cross the arc.
    const I d = norm2(sub(p, a.c));
    if (dot(sub(q, p), sub(p, a.c)) <= 0 || d <= sq(a.r + half + a.width)) return std::nullopt;
    if (a.disc(clearance)) {
        // SHAPE_CIRCLE puts the marker on the segment, without the arc width.
        // The inner radius test squares the difference even when negative.
        const I inner = static_cast<I>(arc.arc.r - static_cast<double>(clearance));
        if (norm2(sub(q, a.c)) < sq(inner) || !collides(d, clearance, a.r, 0) || static_cast<double>(isqrt(d) - a.r - half) != actual)
            return std::nullopt;
        return p;
    }

    // All three projections must give the same endpoint. The far end must
    // miss, so the last hit is the same in either order of the segment.
    const I reach = clearance + a.width;
    if (norm2(sub(q, a.c)) <= sq(a.r + reach + 1) || !a.contains(p)) return std::nullopt;
    // Stay clear of both end caps. Outside the sweep KiCad can use the
    // nearer end of the arc instead of the projection onto the circle.
    for (P end : {a.s, a.e})
        if (dot(sub(q, p), sub(p, end)) < 0 || norm2(sub(p, end)) <= sq(reach + 1)) return std::nullopt;
    const I gap = a.distance(p) - a.width - half;
    if (gap <= 0 || gap > limit || static_cast<double>(gap) != actual) return std::nullopt;
    const Vec v = vec(sub(p, a.c));
    const Vec pos = a.nearest(v, dot(v, v));
    // VECTOR2I truncates the absolute coordinates after the translation.
    return P{static_cast<I>(pos.x), static_cast<I>(pos.y)};
}

// SHAPE_ARC::Collide reports the point on the arc for its last colliding
// candidate. A closed line chain keeps the first side at the least distance.
std::optional<P> arc_pad_position(const CoreShape& arc, const CoreShape& pad, double clearance) {
    if (!arc.curved || arc.arc.line || pad.curved || pad.circle || kicad_large_circle(arc.arc.r)) return std::nullopt;
    if (!(clearance >= 0 && clearance + arc.r + pad.r <= 1e9)) return std::nullopt;
    for (const BBox& box : {core_box(arc, 0), core_box(pad, 0)})
        if (box.minx < -1e9 || box.miny < -1e9 || box.maxx > 1e9 || box.maxy > 1e9) return std::nullopt;
    const BBox pad_box = core_box(pad, 0);
    const double dx = std::max(std::abs(arc.arc.c.x - pad_box.minx), std::abs(arc.arc.c.x - pad_box.maxx));
    const double dy = std::max(std::abs(arc.arc.c.y - pad_box.miny), std::abs(arc.arc.c.y - pad_box.maxy));
    if (arc.arc.r + std::hypot(dx, dy) > 3e9) return std::nullopt;
    const Ring ring(arc);
    const I limit = std::llround(clearance), half = kicad_half(pad.r);
    if (pad.rect && pad.poly && !half) {
        const Pair pair = arc_rect_pair(ring, pad_box);
        if (pair.distance && pair.distance >= sq(limit)) return std::nullopt;
        // VECTOR2I::operator/ uses KiROUND, including at negative half units.
        return ip(vec(add(pair.x, pair.y)) * 0.5);
    }
    // The full-circle case projects the centre onto the segment instead.
    if (ring.turn > 180 && norm2(sub(ring.s, ring.e)) < sq(limit + half)) return std::nullopt;
    if (pad.poly && pad.poly->contains(vec(ring.s))) return ring.s;
    std::optional<P> result;
    I best = std::numeric_limits<I>::max();
    auto side = [&](Vec a, Vec b) {
        P point;
        const Hit h = segment_hit(ring, ip(arc.arc.mid), ip(a), ip(b), half, limit, &point);
        if (h.hit && h.actual < best) {
            best = h.actual;
            result = point;
        }
    };
    if (pad.poly) {
        for (std::size_t i = 0; i < pad.poly->edge_count() && best; ++i)
            side(pad.poly->edge_a(i), pad.poly->edge_b(i));
    } else {
        side(pad.a, pad.b);
    }
    return result;
}

std::optional<Hit> arc_collision(const CoreShape& a, const CoreShape& b, double gap, double clearance) {
    if ((!a.curved && !b.curved) || a.poly || b.poly) return std::nullopt;
    const bool first = a.curved && !a.arc.line, second = b.curved && !b.arc.line;
    const CoreShape& p = first ? a : b;
    const CoreShape& q = first ? b : a;
    // Truncating a radius, moving the two points and rounding their distance
    // can add several nm. For two arcs KiCad can select a different endpoint.
    // A nearly closed arc can also switch to the full-circle test. It
    // omits the arc width and can change the answer away from a tie.
    const bool ring_test = first != second && !q.circle && kicad_ring_sweep(p.arc)
                           && length(p.arc.s - p.arc.e) < clearance + q.r;
    // For a segment inside the limit, the last candidate that collides can
    // give a different actual distance from the geometric minimum.
    // For a circle, sliceContainsPoint can reject the nearer endpoint
    // after angle rounding, even well inside the clearance (2027026818).
    const bool inside = first != second && gap < clearance;
    if (!(first && second) && !ring_test && !inside && !kicad_large_circle(p.arc.r) && std::abs(gap) > 4 && std::abs(gap - clearance) > 4)
        return std::nullopt;
    // A board can contain coordinates outside KiCad's range. Bound differences
    // before multiplying them. Large circles can still use the diameter test.
    const bool chords = first != second && !q.circle && kicad_large_circle(p.arc.r);
    if (!(std::abs(clearance) + a.r + b.r <= 1e9)) return std::nullopt;
    const Vec mid = p.curved ? p.arc.mid : p.a;
    const auto [xmin, xmax] = std::minmax({p.a.x, p.b.x, q.a.x, q.b.x, mid.x});
    const auto [ymin, ymax] = std::minmax({p.a.y, p.b.y, q.a.y, q.b.y, mid.y});
    if (std::hypot(xmax - xmin, ymax - ymin) > 3e9) return std::nullopt;
    if (!chords && (first || second)) {
        const Vec centre = p.arc.c;
        const double reach = first && second ? length(centre - q.arc.c) + q.arc.r
                                             : std::max(length(centre - q.a), length(centre - q.b)) + q.r;
        if (p.arc.r + reach > 3e9) return std::nullopt;
    }
    const I limit = std::llround(clearance);
    if (!first && !second) {
        const I d = collide_squared(ip(a.a), ip(a.b), a.circle, ip(b.a), ip(b.b), b.circle);
        const I ha = kicad_half(a.r), hb = kicad_half(b.r);
        return Hit{collides(d, limit, ha, hb), std::max<I>(0, isqrt(d) - ha - hb)};
    }
    const Ring ring(p);
    if (!(first && second) && !q.circle)
        return segment_hit(ring, ip(p.arc.mid), ip(q.a), ip(q.b), kicad_half(q.r), limit);
    // NearestPoints returns the shared start before rounding either point.
    if (q.circle && ring.c == ip(q.a) && p.arc.r == static_cast<double>(kicad_half(q.r))) return Hit{true, 0};
    const I d = q.circle ? circle_distance(ring, ip(q.a), kicad_half(q.r))
                         : arc_distance(ring, Ring(q), p.arc.r, q.arc.r);
    return Hit{d == 0 || d < sq(limit), std::llround(std::sqrt(static_cast<double>(d)))};
}

namespace {

// SEG::Collide (two line chains) rounds each squared point distance.
// SEG::SquaredDistance(SEG) instead rounds the projected points themselves.
I chain_distance(P a, P b, P c, P d) {
    if (a == b || c == d) return squared_distance(a, b, c, d);
    if (intersects(a, b, c, d)) return 0;
    return std::min({squared_distance(a, b, c), squared_distance(a, b, d),
                     squared_distance(c, d, a), squared_distance(c, d, b)});
}

// A positive radius on a polygon represents a filled core and a stroke on
// each side. Near its outer boundary the strokes decide the collision.
Hit polygon_hit(const CoreShape& poly, const CoreShape& other, I limit) {
    const Polygon& outline = *poly.poly;
    const I side = kicad_half(poly.r), half = kicad_half(other.r);
    const I reach = limit + side + half;
    I best = std::numeric_limits<I>::max();
    std::vector<std::uint32_t> near;
    if (other.curved && !other.arc.line) {
        // KiCad checks the arc start inside a closed line chain before it tests
        // the sides. SHAPE_RECT tests only the sides (copper_graphics R5 and R6).
        if (!poly.rect && outline.contains(other.arc.s)) return {true, 0};
        const Ring arc(other);
        // A round rectangle is a compound shape. Even when a side tests
        // a disc, the inner rectangle still tests the original arc.
        if (poly.rect && (!side || limit < 0 || arc.disc(limit + side))) {
            const I d = arc_rect_pair(arc, outline.box()).distance;
            const Hit core{!d || d < sq(limit), std::llround(std::sqrt(static_cast<double>(d)))};
            if (!side || !d || (limit < 0 && core.hit)) return core;
            if (core.hit) best = core.actual;
        }
        // On a large arc a projection onto either chord can hit, even
        // for an edge outside the arc box. KiCad visits the whole chain.
        const bool chords = limit < 0 || kicad_large_circle(other.arc.r);
        if (!chords) outline.edges_near(core_box(other, static_cast<double>(limit + side + 4)), near);
        const auto count = chords ? outline.edge_count() : near.size();
        for (std::size_t i = 0; i < count && best; ++i) {
            const auto e = chords ? i : near[i];
            const P a = ip(outline.edge_a(e)), b = ip(outline.edge_b(e));
            const Hit h = segment_hit(arc, ip(other.arc.mid), a, b, side, limit);
            // SHAPE_SIMPLE checks the minimum again. A stroked side is a
            // SHAPE_SEGMENT and accepts equality in the arc test itself.
            if (h.hit && (side || !h.actual || h.actual < limit)) best = std::min(best, h.actual);
        }
        return best == std::numeric_limits<I>::max() ? Hit{} : Hit{true, best};
    }
    const bool chains = other.poly && !side && !half && poly.rect == other.rect;
    auto check = [&](Vec start, Vec end) {
        outline.edges_near(segment_box(start, end, static_cast<double>(reach + 2)), near);
        const P c = ip(start), d = ip(end);
        for (auto e : near) {
            const P a = ip(outline.edge_a(e)), b = ip(outline.edge_b(e));
            const I dist = chains ? chain_distance(a, b, c, d) : collide_squared(a, b, false, c, d, other.circle);
            best = std::min(best, dist);
        }
    };
    if (other.poly) {
        for (std::size_t i = 0; i < other.poly->edge_count() && best; ++i)
            check(other.poly->edge_a(i), other.poly->edge_b(i));
    } else {
        check(other.a, other.b);
    }
    if (!collides(best, limit, side, half)) return {};
    return {true, std::max<I>(0, isqrt(best) - side - half)};
}

}  // namespace

std::optional<Hit> collision(const CoreShape& a, const CoreShape& b, double gap, double clearance) {
    if (!a.poly && !b.poly) return arc_collision(a, b, gap, clearance);
    const double band = a.curved || b.curved ? 4 : 2;
    const bool arc_rect = (a.rect && (!a.r || clearance < 0) && b.curved && !b.arc.line) ||
                          (b.rect && (!b.r || clearance < 0) && a.curved && !a.arc.line);
    if (clearance < 0 && !arc_rect) return std::nullopt;
    // The last colliding point of a rounded side can change the reported
    // distance even when the gap is well below the clearance.
    const bool arc_border = gap > 0 && gap < clearance && ((a.rect && a.r && b.curved && !b.arc.line) ||
                                                         (b.rect && b.r && a.curved && !a.arc.line));
    const bool chords = !arc_rect && ((a.curved && !a.arc.line && kicad_large_circle(a.arc.r)) ||
                                      (b.curved && !b.arc.line && kicad_large_circle(b.arc.r)));
    // Round rectangles have four stroked sides. Each side adds its radius
    // to the clearance before SHAPE_ARC::Collide decides to test a disc.
    const auto disc = [clearance](const CoreShape& arc, const CoreShape& pad) {
        return pad.rect && pad.r > 0 && arc.curved && !arc.arc.line && kicad_ring_sweep(arc.arc) &&
               length(arc.arc.s - arc.arc.e) < clearance + pad.r;
    };
    // Each stroked side uses SHAPE_ARC::Collide(SEG). Its last colliding
    // candidate can leave clearance even when the nearest one overlaps.
    const bool stroked = (a.poly && a.r > 0 && b.curved) || (b.poly && b.r > 0 && a.curved);
    if (!chords && !arc_border && !(arc_rect && (gap < 0 || clearance < 0)) &&
        !(stroked && gap < clearance) && !disc(a, b) && !disc(b, a)) {
        if (std::abs(gap) > band && std::abs(gap - clearance) > band) return std::nullopt;
        // A core inside the other core, or two edges that cross.
        if (!arc_rect && gap + a.r + b.r <= 0) return Hit{true, 0};
    }
    if (!(std::abs(clearance) + a.r + b.r <= 1e9)) return std::nullopt;
    // Bound all products as in kicad_tie. Use the larger polygon's edge index.
    const bool flip = !a.poly || (b.poly && a.poly->edge_count() < b.poly->edge_count());
    const CoreShape& p = flip ? b : a;
    const CoreShape& q = flip ? a : b;
    for (const BBox& box : {core_box(p, 0), core_box(q, 0)})
        if (box.minx < -1e9 || box.miny < -1e9 || box.maxx > 1e9 || box.maxy > 1e9) return std::nullopt;
    if (q.curved && !q.arc.line && (p.rect || !kicad_large_circle(q.arc.r))) {
        // An intersection with the infinite line can be on the far side
        // of the circle. Bound its distance to every edge endpoint.
        const BBox& box = p.poly->box();
        const Vec c = q.arc.c;
        const double dx = std::max(std::abs(c.x - box.minx), std::abs(c.x - box.maxx));
        const double dy = std::max(std::abs(c.y - box.miny), std::abs(c.y - box.maxy));
        if (q.arc.r + std::hypot(dx, dy) > 3e9) return std::nullopt;
    }
    return polygon_hit(p, q, std::llround(clearance));
}

}  // namespace hd::kicad_int
