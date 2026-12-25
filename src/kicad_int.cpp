// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.8's integer distances (libs/kimath/src/geometry/seg.cpp, math/util.cpp,
// geometry/shape_circle.h, shape_segment.h), step for step. See kicad_int.hpp.
#include "kicad_int.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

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
    while ((r + 1) * (r + 1) <= v) ++r;
    return r;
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

bool touching(std::int64_t dist_sq, std::int64_t ha, std::int64_t hb) {
    return static_cast<std::int64_t>(std::sqrt(static_cast<double>(dist_sq))) - ha - hb <= 0;
}

}  // namespace hd::kicad_int
