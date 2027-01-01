// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's creepage connections between copper shapes and to the board's edge, reproduced:
// see kicad_creep.hpp.
// Each function follows the KiCad function named beside it, step for step, including where it
// tests a point on the wrong shape: that is what KiCad measures.
#include "kicad_creep.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <numbers>
#include <span>

#include "kicad_arc.hpp"
#include "kicad_int.hpp"

namespace hd::creep::kicad {

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

// KiROUND, for coordinates KiCad holds as integers.
Vec rnd(Vec v) { return {std::round(v.x), std::round(v.y)}; }

// An int parameter given a double: C++ truncates toward zero.
double to_int(double v) { return std::trunc(v); }

// A VECTOR2I made from a VECTOR2D: each coordinate is truncated too, not rounded.
Vec to_int(Vec v) { return {std::trunc(v.x), std::trunc(v.y)}; }

double norm(Vec v) { return std::hypot(v.x, v.y); }
double norm2(Vec v) { return v.x * v.x + v.y * v.y; }

// VECTOR2I::Resize (an int length: the argument is truncated).
Vec resize(Vec v, double length) {
    const double len = to_int(length);
    if (v.x == 0 && v.y == 0) return {0, 0};
    double nx, ny;
    if (std::abs(v.x) == std::abs(v.y)) {
        nx = ny = std::abs(len) * std::numbers::sqrt2 / 2;
    } else {
        const double l2 = norm2(v);
        nx = std::sqrt(std::round(len * len * v.x * v.x / l2));
        ny = std::sqrt(std::round(len * len * v.y * v.y / l2));
    }
    const double s = len > 0 ? 1 : (len < 0 ? -1 : 0);
    return {(v.x < 0 ? -std::round(nx) : std::round(nx)) * s, (v.y < 0 ? -std::round(ny) : std::round(ny)) * s};
}

// VECTOR2D::Resize: a double length, and nothing is rounded.
Vec resize_exact(Vec v, double length) {
    if (v.x == 0 && v.y == 0) return {0, 0};
    if (std::abs(v.x) == std::abs(v.y)) {
        const double n = std::abs(length) * (std::numbers::sqrt2 / 2);
        return {std::copysign(n, v.x), std::copysign(n, v.y)};
    }
    const double l2 = norm2(v), len2 = length * length;
    return {std::copysign(std::sqrt(len2 * (v.x * v.x) / l2), v.x), std::copysign(std::sqrt(len2 * (v.y * v.y) / l2), v.y)};
}

Vec perpendicular(Vec v) { return {-v.y, v.x}; }  // VECTOR2::Perpendicular

std::vector<Connection> reversed(std::vector<Connection> v) {
    for (auto& c : v) std::swap(c.a1, c.a2);
    return v;
}

// CU_SHAPE_CIRCLE::GetRadius is an int.
double radius(const Circle& c) { return to_int(c.r); }

// VECTOR2I::EuclideanNorm returns whole nm. KiCad keeps the square root
// of a squared distance and the sum of the path weights in double precision.
double int_norm(Vec v) { return std::round(kicad_norm(v)); }

// How far along the segment p projects, as KiCad computes it (through the segment's angle).
double projection(const Segment& s, Vec p) {
    const double angle = angle_of_deg(s.b - s.a) * (std::numbers::pi / 180);
    return std::cos(angle) * (p.x - s.a.x) + std::sin(angle) * (p.y - s.a.y);
}

}  // namespace

Vec resized(Vec v, double length) { return resize(v, length); }

double angle_of_deg(Vec v) { return kicad_angle_deg(v); }

double angle_in_arc(const KicadArc& a, Vec p) {
    double angle = angle_of_deg(p - a.c);
    while (angle < a.start) angle += 360;
    while (angle > a.end + 360) angle -= 360;
    return angle;
}

// CalcArcCenter (libs/kimath/src/geometry/trigo.cpp, 10.0.8), step for step: the centre of the
// circle through three points from the slopes of two chords, snapped to a multiple of 100 or
// 10 nm when that lies within the propagated rounding error. A whole circle (start == end) has
// its centre halfway to the mid.
Vec calc_arc_center_exact(Vec aStart, Vec aMid, Vec aEnd) {
    constexpr double kCoincidentRadius = 5.0;
    const auto [minX, maxX] = std::minmax({aStart.x, aMid.x, aEnd.x});
    const auto [minY, maxY] = std::minmax({aStart.y, aMid.y, aEnd.y});
    if (maxX - minX < kCoincidentRadius && maxY - minY < kCoincidentRadius)
        return {(aStart.x + aMid.x + aEnd.x) / 3.0, (aStart.y + aMid.y + aEnd.y) / 3.0};
    double yDelta_21 = aMid.y - aStart.y, xDelta_21 = aMid.x - aStart.x;
    double yDelta_32 = aEnd.y - aMid.y, xDelta_32 = aEnd.x - aMid.x;
    if ((xDelta_21 == 0.0 && yDelta_32 == 0.0) || (yDelta_21 == 0.0 && xDelta_32 == 0.0))
        return {(aStart.x + aEnd.x) / 2.0, (aStart.y + aEnd.y) / 2.0};
    if (xDelta_21 == 0.0) xDelta_21 = std::numeric_limits<double>::epsilon();
    if (xDelta_32 == 0.0) xDelta_32 = -std::numeric_limits<double>::epsilon();
    double aSlope = yDelta_21 / xDelta_21;
    double bSlope = yDelta_32 / xDelta_32;
    // VECTOR2D::EuclideanNorm, its 45-degree and on-axis cases included.
    auto enorm = [](double x, double y) {
        if (std::abs(x) == std::abs(y)) return std::abs(x) * 1.41421356237309504880;  // M_SQRT2
        if (x == 0) return std::abs(y);
        if (y == 0) return std::abs(x);
        return std::hypot(x, y);
    };
    const double daSlope = aSlope * enorm(0.5 / yDelta_21, 0.5 / xDelta_21);
    const double dbSlope = bSlope * enorm(0.5 / yDelta_32, 0.5 / xDelta_32);
    if (aSlope == bSlope) {
        if (aStart.x == aEnd.x && aStart.y == aEnd.y)
            return {(aStart.x + aMid.x) / 2.0, (aStart.y + aMid.y) / 2.0};  // 360 degrees
        aSlope += std::numeric_limits<double>::epsilon();  // collinear: a centre far away
        bSlope -= std::numeric_limits<double>::epsilon();
    }
    if (aSlope == 0.0) aSlope = 1e-10;
    if (bSlope == 0.0) bSlope = 1e-10;
    constexpr double h = 0.70710678118654752440;  // M_SQRT1_2
    const double abSlopeStartEndY = aSlope * bSlope * (aStart.y - aEnd.y);
    const double dabSlopeStartEndY = abSlopeStartEndY * std::sqrt((daSlope / aSlope * daSlope / aSlope) + (dbSlope / bSlope * dbSlope / bSlope) +
                                                                  (h / (aStart.y - aEnd.y) * h / (aStart.y - aEnd.y)));
    const double bSlopeStartMidX = bSlope * (aStart.x + aMid.x);
    const double dbSlopeStartMidX = bSlopeStartMidX * std::sqrt((dbSlope / bSlope * dbSlope / bSlope) + (h / (aStart.x + aMid.x) * h / (aStart.x + aMid.x)));
    const double aSlopeMidEndX = aSlope * (aMid.x + aEnd.x);
    const double daSlopeMidEndX = aSlopeMidEndX * std::sqrt((daSlope / aSlope * daSlope / aSlope) + (h / (aMid.x + aEnd.x) * h / (aMid.x + aEnd.x)));
    const double twiceBASlopeDiff = 2 * (bSlope - aSlope);
    const double dtwiceBASlopeDiff = 2 * std::sqrt(dbSlope * dbSlope + daSlope * daSlope);
    const double centerNumeratorX = abSlopeStartEndY + bSlopeStartMidX - aSlopeMidEndX;
    const double dCenterNumeratorX = std::sqrt(dabSlopeStartEndY * dabSlopeStartEndY + dbSlopeStartMidX * dbSlopeStartMidX + daSlopeMidEndX * daSlopeMidEndX);
    const double centerX = (abSlopeStartEndY + bSlopeStartMidX - aSlopeMidEndX) / twiceBASlopeDiff;
    const double dCenterX = centerX * std::sqrt((dCenterNumeratorX / centerNumeratorX * dCenterNumeratorX / centerNumeratorX) +
                                                (dtwiceBASlopeDiff / twiceBASlopeDiff * dtwiceBASlopeDiff / twiceBASlopeDiff));
    const double centerNumeratorY = ((aStart.x + aMid.x) / 2.0 - centerX);
    const double dCenterNumeratorY = std::sqrt(1.0 / 8.0 + dCenterX * dCenterX);
    const double centerFirstTerm = centerNumeratorY / aSlope;
    const double dcenterFirstTermY = centerFirstTerm * std::sqrt((dCenterNumeratorY / centerNumeratorY * dCenterNumeratorY / centerNumeratorY) +
                                                                 (daSlope / aSlope * daSlope / aSlope));
    const double centerY = centerFirstTerm + (aStart.y + aMid.y) / 2.0;
    const double dCenterY = std::sqrt(dcenterFirstTermY * dcenterFirstTermY + 1.0 / 8.0);
    const double rounded100CenterX = std::floor((centerX + 50.0) / 100.0) * 100.0;
    const double rounded100CenterY = std::floor((centerY + 50.0) / 100.0) * 100.0;
    const double rounded10CenterX = std::floor((centerX + 5.0) / 10.0) * 10.0;
    const double rounded10CenterY = std::floor((centerY + 5.0) / 10.0) * 10.0;
    if (std::abs(rounded100CenterX - centerX) < dCenterX && std::abs(rounded100CenterY - centerY) < dCenterY)
        return {rounded100CenterX, rounded100CenterY};
    if (std::abs(rounded10CenterX - centerX) < dCenterX && std::abs(rounded10CenterY - centerY) < dCenterY)
        return {rounded10CenterX, rounded10CenterY};
    return {centerX, centerY};
}

// The same, clamped and rounded to whole nm (the VECTOR2I overload).
Vec calc_arc_center(Vec start, Vec mid, Vec end) {
    auto clampround = [](double v) {
        constexpr double lo = -2147483648.0 + 100, hi = 2147483647.0 - 100;
        return std::round(std::clamp(v, lo, hi));
    };
    const Vec c = calc_arc_center_exact(start, mid, end);
    return {clampround(c.x), clampround(c.y)};
}

KicadArc arc_of_track(Vec start, Vec mid, Vec end, double width) {
    KicadArc k;
    k.p0 = start;
    k.p1 = end;
    k.width = to_int(width);
    k.c = kicad_arc_center(start, mid, end);
    // EDA_SHAPE keeps an arc running by increasing angle from its start: the ends are swapped
    // where the drawn one runs the other way (SetArcGeometry), then CalcArcAngles.
    auto angles = [&](Vec s, Vec e, double& a0, double& a1) {
        a0 = angle_of_deg(s - k.c);
        a1 = angle_of_deg(e - k.c);
        if (a1 == a0) a1 = a0 + 360;
        while (a1 < a0) a1 += 360;
    };
    Vec s = start, e = end;
    angles(s, e, k.start, k.end);
    double m = angle_of_deg(mid - k.c);
    while (m < k.start) m += 360;
    if (m > k.end) {
        std::swap(s, e);
        angles(s, e, k.start, k.end);
    }
    k.r = std::max(1.0, int_norm(s - k.c));
    return k;
}

Piece arc_piece(const Arc& arc, double radius, Vec start, Vec mid, Vec end) {
    Piece p;
    p.kicad_arc = true;
    p.a = rnd(start);
    p.b = rnd(end);
    p.arc = arc_of_track(p.a, rnd(mid), p.b, 2 * radius);
    // Bound the whole arc for the search and the choice of witness.
    const double half = arc.sweep / 2;
    p.r = radius + (half <= std::numbers::pi / 2 ? arc.r * (1 - std::cos(half)) : 2 * arc.r);
    return p;
}

// KiCad 10.0.9 builds each slot end from three integer points. SetArcGeometry
// calculates the centre again and can round it to the nearest 100 nm.
KicadArc slot_end(Vec centre, Vec axis, double radius) {
    const Vec side = resize(perpendicular(axis), radius);
    return arc_of_track(centre + side, centre - resize(axis, radius), centre - side, 0);
}

// CU_SHAPE_CIRCLE::Paths( CU_SHAPE_CIRCLE )
std::vector<Connection> circle_circle(const Circle& c1, const Circle& c2, double max_weight) {
    const double R1 = radius(c1), R2 = radius(c2);
    const Vec C1 = c1.c, C2 = c2.c;
    if (norm2(C1 - C2) < (R1 - R2) * (R1 - R2)) return {};
    const double weight = int_norm(C1 - C2) - R1 - R2;
    if (weight > max_weight || weight < 0) return {};
    return {{resize(C2 - C1, R1) + C1, resize(C1 - C2, R2) + C2, std::max(weight, 0.0)}};
}

// closestPointOnSegment (its parameter in single precision, as KiCad computes it).
static Vec closest_on_segment(Vec A, Vec B, Vec P) {
    if (A.x == B.x && A.y == B.y) return A;
    if (A.x == P.x && A.y == P.y) return A;
    const Vec AB = B - A, AP = P - A;
    // The quotient too is a float: 1 nm more or less where it is rounded.
    double t = static_cast<float>(AB.x * AP.x + AB.y * AP.y) / static_cast<float>(norm2(AB));
    t = std::max(0.0, std::min(1.0, t));
    // VECTOR2I times a double is a VECTOR2D, which KiCad cuts to whole nanometres.
    const Vec p = A + AB * t;
    return {std::trunc(p.x), std::trunc(p.y)};
}

// CU_SHAPE_SEGMENT::Paths( CU_SHAPE_SEGMENT ): only the ends' projections are compared, so
// crossing segments are not 0 apart.
std::vector<Connection> segment_segment(const Segment& s1, const Segment& s2, double max_weight) {
    const Vec A = s1.a, B = s1.b, C = s2.a, D = s2.b;
    const double h1 = s1.width / 2, h2 = s2.width / 2;
    const Vec P1 = closest_on_segment(A, B, C), P2 = closest_on_segment(A, B, D);
    const Vec P3 = closest_on_segment(C, D, A), P4 = closest_on_segment(C, D, B);
    double min_dist = norm2(P1 - C);
    Vec c1 = P1, c2 = C;
    if (const double d = norm2(P2 - D); d < min_dist) {
        min_dist = d;
        c1 = P2;
        c2 = D;
    }
    if (const double d = norm2(P3 - A); d < min_dist) {
        min_dist = d;
        c1 = A;
        c2 = P3;
    }
    if (const double d = norm2(P4 - B); d < min_dist) {
        min_dist = d;
        c1 = B;
        c2 = P4;
    }
    Connection pc{c1 + resize(c2 - c1, h1), c2 + resize(c1 - c2, h2), std::max(std::sqrt(min_dist) - h1 - h2, 0.0)};
    if (pc.weight <= max_weight) return {pc};
    return {};
}

Vec position_of(const Segment& s) { return rnd((s.a + s.b) * 0.5); }
double radius_of(const Segment& s) { return to_int(int_norm(s.a - s.b) / 2) + to_int(s.width / 2); }

std::vector<Connection> circle_segment(const Circle& c, const Segment& s, double max_weight) {
    return reversed(segment_circle(s, c, max_weight));
}

// CU_SHAPE_SEGMENT::Paths( CU_SHAPE_CIRCLE )
std::vector<Connection> segment_circle(const Segment& s, const Circle& c, double max_weight) {
    const Vec start = s.a, end = s.b;
    const double half = s.width / 2;
    const double track = angle_of_deg(end - start) * (std::numbers::pi / 180);
    const Vec p = c.c;
    const double length = int_norm(start - end);
    const double projected = std::cos(track) * (p.x - start.x) + std::sin(track) * (p.y - start.y);
    if (projected <= 0 || (start.x == end.x && start.y == end.y)) return circle_circle({start, half}, c, max_weight);
    if (projected >= length) return circle_circle({end, half}, c, max_weight);
    const double r = radius(c);
    const Vec d = end - start;
    const double side = d.x * (p.y - start.y) - d.y * (p.x - start.x) > 0 ? 1 : -1;
    Connection pc;
    pc.a1 = start + resize(d, projected) + resize(perpendicular(d), half) * side;
    pc.a2 = resize_exact(pc.a1 - p, r) + p;  // a1 is a VECTOR2D
    const double w2 = norm2(pc.a2 - pc.a1);
    if (!(w2 <= max_weight * max_weight)) return {};
    pc.weight = std::sqrt(w2);
    return {pc};
}

// CU_SHAPE_CIRCLE::Paths( CU_SHAPE_ARC )
std::vector<Connection> circle_arc(const Circle& c, const KicadArc& a, double max_weight) {
    const Vec cp = c.c, ap = a.c;
    const double cr = radius(c), ar = a.r;
    const Circle ring{ap, ar + a.width / 2};
    if (int_norm(cp - ap) > ar + cr) {
        const auto pcs = circle_circle(c, ring, max_weight);
        if (pcs.size() == 1 && angle_in_arc(a, pcs[0].a2) < a.end) return pcs;
    }
    const auto pcs1 = circle_circle(c, {a.p0, a.width / 2}, max_weight);
    const auto pcs2 = circle_circle(c, {a.p1, a.width / 2}, max_weight);
    const Connection* best = nullptr;
    for (const auto* pcs : {&pcs1, &pcs2})
        for (const Connection& pc : *pcs)
            if (!best || (best->weight > pc.weight && pc.weight > 0)) best = &pc;
    Connection pc3;
    if (norm2(cp - ap) < ar * ar && !(cp.x == ap.x && cp.y == ap.y) && angle_in_arc(a, cp) < a.end) {
        pc3.weight = std::max(ar - int_norm(cp - ap) - cr, 0.0);
        pc3.a1 = cp + resize(cp - ap, cr);
        pc3.a2 = ap + resize(cp - ap, ar - a.width / 2);
        if (!best || (best->weight > pc3.weight && pc3.weight > 0)) best = &pc3;
    }
    if (best && best->weight > 0) return {*best};
    return {};
}

// CU_SHAPE_SEGMENT::Paths( CU_SHAPE_ARC )
std::vector<Connection> segment_arc(const Segment& s, const KicadArc& a, double max_weight) {
    const double half1 = s.width / 2, half2 = a.width / 2;
    const auto pcs = segment_circle(s, {a.c, a.r + half2}, max_weight);
    if (pcs.empty()) return {};
    if (angle_in_arc(a, pcs[0].a1) < a.end) return {pcs[0]};
    std::vector<Connection> all;
    for (const auto& v : {segment_circle(s, {a.p0, half2}, max_weight), segment_circle(s, {a.p1, half2}, max_weight),
                          circle_arc({s.a, half1}, a, max_weight), circle_arc({s.b, half1}, a, max_weight)})
        all.insert(all.end(), v.begin(), v.end());
    const Connection* best = nullptr;
    for (const Connection& pc : all)
        if (!best || best->weight > pc.weight) best = &pc;
    if (best) return {*best};
    return {};
}

std::vector<Connection> arc_segment(const KicadArc& a, const Segment& s, double max_weight) {
    return reversed(segment_arc(s, a, max_weight));
}

std::vector<Connection> arc_circle(const KicadArc& a, const Circle& c, double max_weight) {
    return reversed(circle_arc(c, a, max_weight));
}

// CU_SHAPE_ARC::Paths( CU_SHAPE_ARC )
std::vector<Connection> arc_arc(const KicadArc& a, const KicadArc& b, double max_weight) {
    Connection best{{}, {}, kInf};
    const Circle csc1{a.c, a.r + a.width / 2}, csc2{b.c, b.r + b.width / 2};
    const Circle csc3{a.p0, a.width / 2}, csc4{a.p1, a.width / 2}, csc5{b.p0, b.width / 2}, csc6{b.p1, b.width / 2};
    for (const auto& pcs : {circle_circle(csc1, csc2, max_weight), arc_circle(a, csc2, max_weight), circle_arc(csc1, b, max_weight)})
        for (const Connection& pc : pcs)
            if (angle_in_arc(a, pc.a1) < a.end && angle_in_arc(b, pc.a2) < b.end && best.weight > pc.weight) best = pc;
    for (const auto& pcs : {arc_circle(a, csc5, max_weight), arc_circle(a, csc6, max_weight), circle_arc(csc3, b, max_weight),
                            circle_arc(csc4, b, max_weight)})
        for (const Connection& pc : pcs)
            if (best.weight > pc.weight) best = pc;
    if (best.weight != kInf) return {best};
    return {};
}

// CU_SHAPE_CIRCLE::Paths( BE_SHAPE_POINT )
std::vector<Connection> circle_point(const Circle& c, Vec p, double max_weight) {
    const double R = radius(c);
    const double weight = int_norm(c.c - p) - R;
    if (weight > max_weight) return {};
    return {{c.c + resize(p - c.c, R), p, std::max(weight, 0.0)}};
}

// CU_SHAPE_ARC::Paths( BE_SHAPE_POINT )
std::vector<Connection> arc_point(const KicadArc& a, Vec p, double max_weight) {
    if (angle_in_arc(a, p) < a.end) {
        if (norm2(p - a.c) > a.r * a.r) return circle_point({a.c, a.r + a.width / 2}, p, max_weight);
        Connection pc;
        pc.weight = std::max((a.r - a.width / 2) - int_norm(p - a.c), 0.0);
        pc.a1 = resize(p - a.c, a.r - a.width / 2) + a.c;
        pc.a2 = p;
        if (pc.weight > 0 && pc.weight < max_weight) return {pc};
        return {};
    }
    const Vec nearest = norm2(p - a.p0) > norm2(p - a.p1) ? a.p1 : a.p0;
    return circle_point({nearest, a.width / 2}, p, max_weight);
}

// CU_SHAPE_SEGMENT::Paths( BE_SHAPE_POINT )
std::vector<Connection> segment_point(const Segment& s, Vec p, double max_weight) {
    const double half = s.width / 2, len = int_norm(s.a - s.b);
    const double projected = projection(s, p);
    Vec at;
    if (projected <= 0) {
        at = s.a + resize(p - s.a, half);
    } else if (projected >= len) {
        at = s.b + resize(p - s.b, half);
    } else {
        const double pos = (norm2(s.a - p) - norm2(s.b - p)) / (2 * len) + len / 2;
        at = s.a + resize(s.b - s.a, pos);
        at = at + resize(p - at, half);
    }
    const double w2 = norm2(p - at);
    if (w2 > max_weight * max_weight) return {};
    return {{at, p, std::sqrt(w2)}};
}

// CU_SHAPE_CIRCLE::Paths( BE_SHAPE_CIRCLE )
std::vector<Connection> circle_hole(const Circle& c, const Circle& hole, double max_weight) {
    const double R1 = radius(c), R2 = radius(hole);
    const Vec d = hole.c - c.c;
    const double dist = int_norm(d);
    if (dist > max_weight || dist == 0) return {};
    const double towards = std::atan2(d.y, d.x);
    auto polar = [](Vec o, double r, double a) { return Vec{o.x + r * std::cos(a), o.y + r * std::sin(a)}; };
    auto polar_int = [](Vec o, double r, double a) { return Vec{o.x + to_int(r * std::cos(a)), o.y + to_int(r * std::sin(a))}; };
    if (dist <= R2) {  // the copper's centre is in the hole: the gap along the radius, twice
        const double weight = std::max(R2 - dist - R1, 0.0);
        if (weight > max_weight) return {};
        const double a = towards + std::numbers::pi;
        const Connection pc{polar(c.c, R1, a), polar(hole.c, R2, a), weight, polar_int(c.c, R1, a), polar_int(hole.c, R2, a)};
        return {pc, pc};
    }
    const double weight = std::sqrt(dist * dist - R2 * R2) - R1;
    if (weight > max_weight) return {};
    // The points from the exact distance, so that the line touches the hole and doesn't cut it.
    const double sine = std::min(R2 / norm(d), 1.0), theta = std::asin(sine), psi = std::acos(sine);
    const double w = std::max(weight, 0.0), back = towards + std::numbers::pi;
    const double theta_int = std::asin(R2 / dist), psi_int = std::acos(R2 / dist);
    return {{polar(c.c, R1, towards + theta), polar(hole.c, R2, back - psi), w, polar_int(c.c, R1, towards + theta_int), polar_int(hole.c, R2, back - psi_int)},
            {polar(c.c, R1, towards - theta), polar(hole.c, R2, back + psi), w, polar_int(c.c, R1, towards - theta_int), polar_int(hole.c, R2, back + psi_int)}};
}

namespace {

// GetArcToSegmentCount, for a whole circle.
int circle_segments(double r, double max_error) {
    // KiCad uses at least eight segments. Limit the ratio before acos when the
    // project tolerance exceeds the diameter of a drill.
    const double ratio = std::min(2.0, std::max(1.0, max_error) / std::max(1.0, r));
    const double step = std::min(360.0 / 8, 180 / std::numbers::pi * std::acos(1 - ratio) * 2);
    return std::max(static_cast<int>(std::round(360 / step)), 2);
}

}  // namespace

std::vector<Vec> cutout_polygon(Vec c, double r, double max_error) {
    const double R = to_int(r);
    if (R < max_error / 2) return {};
    const int n = circle_segments(R, max_error);
    // CircleToEndSegmentDeltaRadius: half of it goes on each side of the circle.
    const double out = R + std::round(std::abs(R * (1 - 1 / std::cos(std::numbers::pi / std::max(n, 3))))) / 2;
    std::vector<Vec> poly{{c.x + R, c.y}};
    for (int k = 0; k < n; ++k) {
        const double a = 2 * std::numbers::pi * (k + 0.5) / n;
        poly.push_back(rnd({c.x + out * std::cos(a), c.y + out * std::sin(a)}));
    }
    return poly;
}

// TransformOvalToPolygon( ERROR_INSIDE )
std::vector<Vec> hole_polygon(Vec a, Vec b, double r, double max_error) {
    const double R = to_int(r), len = int_norm(b - a);
    // Unlike an outline arc, TransformOvalToPolygon keeps even the smallest hole.
    if (R <= 0) return {};
    const int n = (circle_segments(R, max_error) + 7) / 8 * 8;
    const Vec u = len > 0 ? (b - a) * (1 / norm(b - a)) : Vec{1, 0};
    std::vector<Vec> poly;
    auto add = [&](double x, double y) { poly.push_back(rnd(a + u * std::round(x) + perpendicular(u) * std::round(y))); };
    for (double s : {1.0, -1.0}) {  // the end at b, then the one at a
        const double end = s > 0 ? len : 0;
        add(end, s * R);
        for (int k = 0; k < n / 2; ++k) {
            const double t = 2 * std::numbers::pi * (k + 0.5) / n;
            add(end + s * R * std::sin(t), s * R * std::cos(t));
        }
        add(end, -s * R);
    }
    return poly;
}

bool crosses_track(Vec u, Vec v, Vec p, Vec q) {
    auto whole = [](Vec w) { return kicad_int::P{static_cast<std::int64_t>(w.x), static_cast<std::int64_t>(w.y)}; };
    return kicad_int::intersects(whole(u), whole(v), whole(p), whole(q));
}

bool crosses_edge(Vec u, Vec v, Vec p, Vec q) {
    u = to_int(u);
    v = to_int(v);
    p = to_int(p);
    q = to_int(q);
    if (norm2(u - p) == 0 || norm2(u - q) == 0 || norm2(v - p) == 0 || norm2(v - q) == 0) return false;
    return crosses_track(u, v, p, q);
}

bool crosses_wall(Vec u, Vec v, Vec a, Vec b, double r) {
    u = to_int(u);
    v = to_int(v);
    const Vec d = v - u;
    const double len2 = norm2(d), R = to_int(r);
    if (len2 == 0) return false;
    // segmentIntersectsCircle and segmentIntersectsArc: a crossing within 50 nm of an end is a
    // touch. `out`: an arc's middle direction, for a slot's half circle.
    auto round_end = [&](Vec c, Vec out, double rad) {
        // CIRCLE::IntersectLine, a tangent within SHAPE::MIN_PRECISION_IU.
        const Vec m = rnd(u + d * (dot(c - u, d) / len2));
        const double off = int_norm(m - c);
        if (off > rad + 4) return false;
        const double half = off >= rad - 4 ? 0 : to_int(std::sqrt(rad * rad - off * off));
        for (double s : {1.0, -1.0}) {
            const Vec p = m + resize(d, half) * s;
            const double along = dot(p - u, d);  // beyond an end is within 50 nm of it or not on the step
            if (along >= 0 && along <= len2 && dot(p - c, out) >= 0 && norm2(p - u) > 50 * 50 && norm2(p - v) > 50 * 50) return true;
        }
        return false;
    };
    if (a.x == b.x && a.y == b.y) return round_end(a, {}, R);
    const auto arcA = slot_end(a, b - a, R), arcB = slot_end(b, a - b, R);
    if (round_end(arcA.c, a - b, arcA.r) || round_end(arcB.c, b - a, arcB.r)) return true;
    // The slot's sides: segments_intersect, none where the two share an end.
    const Vec side = arcA.p0 - a;
    for (double s : {1.0, -1.0}) {
        const Vec p = rnd(a + side * s), q = rnd(b + side * s);
        auto same = [](Vec x, Vec y) { return norm2(x - y) <= 2; };
        if (same(u, p) || same(u, q) || same(v, p) || same(v, q)) continue;
        const double c1 = cross(d, p - u), c2 = cross(d, q - u), c3 = cross(q - p, u - p), c4 = cross(q - p, v - p);
        if (c1 * c2 <= 0 && c3 * c4 <= 0 && !(c1 == 0 && c2 == 0)) return true;
    }
    return false;
}

namespace {

kicad_int::P point(Vec v) { return {std::llround(v.x), std::llround(v.y)}; }
Vec vec(kicad_int::P p) { return {static_cast<double>(p.x), static_cast<double>(p.y)}; }

double radians(double deg) { return deg * (std::numbers::pi / 180); }

// VECTOR2D::Resize( 1 ), its 45 degree case included.
Vec unit_of(Vec v) {
    if (v.x == 0 && v.y == 0) return {0, 0};
    if (std::abs(v.x) == std::abs(v.y)) return {std::copysign(std::numbers::sqrt2 / 2, v.x), std::copysign(std::numbers::sqrt2 / 2, v.y)};
    const double l2 = norm2(v);
    return {std::copysign(std::sqrt(v.x * v.x / l2), v.x), std::copysign(std::sqrt(v.y * v.y / l2), v.y)};
}

// CIRCLE::IntersectLine: where the line through u and v meets the circle (one point for a
// tangent within SHAPE::MIN_PRECISION_IU).
std::vector<Vec> line_circle(Vec u, Vec v, Vec c, double r) {
    const Vec m = vec(kicad_int::line_project(point(u), point(v), point(c)));
    const double R = to_int(r), off = int_norm(m - c);
    if (off > R + 4) return {};
    if (off >= R - 4) return {m};
    const Vec half = resize(v - u, to_int(std::sqrt(R * R - off * off)));
    return {half + m, m - half};
}

// Which of the points where a step meets a wall count: on the step (SEG::Contains), and not
// within 50 nm of its ends, where a step is allowed to touch.
bool crosses_at(Vec u, Vec v, Vec p) {
    return kicad_int::squared_distance(point(u), point(v), point(p)) <= 3 && norm2(p - u) > 50 * 50 && norm2(p - v) > 50 * 50;
}

bool meets_arc(Vec u, Vec v, const KicadArc& a) {
    std::vector<Vec> at;
    arc_crossings({to_int(u.x), to_int(u.y)}, {to_int(v.x), to_int(v.y)}, wall_arc(a.c, to_int(a.r), a.start, a.end), at);
    return !at.empty();
}

}  // namespace

GrooveSquare groove_square(double width) {
    const auto g = static_cast<std::uint32_t>(std::max(0.0, to_int(width)));
    const std::uint32_t low = g * g;
    return {static_cast<std::int32_t>(low), static_cast<std::int64_t>(low)};
}

namespace {

// Linux KiCad 10.0.9 compares only y. The order of equal crossings changes
// which gaps have to fit. Reproduce its libstdc++ partition order explicitly
// so the answer is independent of the library used to build HyperDRC.
void order_crossings(std::span<Vec> p, int depth) {
    if (p.size() <= 16) {
        std::stable_sort(p.begin(), p.end(), [](Vec a, Vec b) { return a.y > b.y; });
        return;
    }
    if (depth == 0) {
        // Introsort's fallback builds a min-heap. Promote the right child
        // on ties, then move the displaced value back up on strict wins.
        auto sift = [&](std::size_t i, std::size_t n) {
            const auto root = i;
            const Vec value = p[i];
            while (i < n / 2) {
                auto child = 2 * i + 1;
                if (child + 1 < n && p[child + 1].y <= p[child].y) ++child;
                p[i] = p[child];
                i = child;
            }
            while (i > root && p[(i - 1) / 2].y > value.y) {
                p[i] = p[(i - 1) / 2];
                i = (i - 1) / 2;
            }
            p[i] = value;
        };
        for (auto i = p.size() / 2; i > 0; --i) sift(i - 1, p.size());
        for (auto n = p.size(); n > 1; --n) {
            std::swap(p[0], p[n - 1]);
            sift(0, n - 1);
        }
        return;
    }

    // Median of the second, middle and last crossings. Choose the middle
    // when all three tie. The other two bound the inward scans.
    Vec& a = p[1];
    Vec& b = p[p.size() / 2];
    Vec& c = p.back();
    Vec& pivot = a.y > b.y ? (b.y > c.y ? b : a.y > c.y ? c : a)
                           : (a.y > c.y ? a : b.y > c.y ? c : b);
    std::swap(p.front(), pivot);
    std::size_t left = 1, right = p.size() - 1;
    for (;;) {
        while (p[left].y > p.front().y) ++left;
        while (p[right].y < p.front().y) --right;
        if (left >= right) break;
        std::swap(p[left++], p[right--]);
    }
    order_crossings(p.first(left), depth - 1);
    order_crossings(p.subspan(left), depth - 1);
}

}  // namespace

bool groove_allows(std::vector<Vec> points, std::int64_t square) {
    if (points.size() % 2 != 0) return false;
    if (points.size() > 2) order_crossings(points, 2 * (static_cast<int>(std::bit_width(points.size())) - 1));
    for (std::size_t i = 0; i < points.size(); i += 2)
        if (norm2(points[i] - points[i + 1]) > static_cast<double>(square)) return false;
    return true;
}

std::optional<Vec> edge_crossing(Vec u, Vec v, Vec a, Vec b) {
    const auto p1 = point(u), q1 = point(v), p2 = point(a), q2 = point(b);
    if (p1 == p2 || p1 == q2 || q1 == p2 || q1 == q2) return std::nullopt;
    kicad_int::P at;
    if (!kicad_int::intersection(p1, q1, p2, q2, at)) return std::nullopt;
    return vec(at);
}

WallArc wall_arc(Vec centre, double radius, double start, double end) {
    const double a = radians(start);
    const Vec p0 = centre + Vec{to_int(radius * std::cos(a)), to_int(radius * std::sin(a))};
    const Vec mid = kicad_turn(p0, centre, (end - start) / 2), p1 = kicad_turn(p0, centre, end - start);
    WallArc w;
    w.c = kicad_arc_center(p0, mid, p1);
    w.r = norm(p0 - w.c);
    const double from = angle_of_deg(p0 - w.c);
    w.start = from < 0 ? from + 360 : from;
    if (p0.x == p1.x && p0.y == p1.y) {
        w.sweep = 360;
        return w;
    }
    w.sweep = angle_of_deg(p1 - w.c) - from;
    if (cross(p1 - mid, p0 - mid) > 0) {
        if (w.sweep < 0) w.sweep += 360;
    } else if (w.sweep > 0) {
        w.sweep -= 360;
    }
    return w;
}

void circle_crossings(Vec u, Vec v, const Circle& wall, std::vector<Vec>& out) {
    for (Vec p : line_circle(u, v, wall.c, wall.r))
        if (crosses_at(u, v, p)) out.push_back(p);
}

void arc_crossings(Vec u, Vec v, const WallArc& wall, std::vector<Vec>& out) {
    if ((u.x == v.x && u.y == v.y) || wall.r >= std::numeric_limits<int>::max() / 2.0) return;
    for (Vec p : line_circle(u, v, wall.c, wall.r)) {
        // SHAPE_ARC::sliceContainsPoint
        double phi = angle_of_deg(p - wall.c);
        if (phi < 0) phi += 360;
        const double end = wall.start + wall.sweep;
        if (wall.sweep >= 0) {
            while (phi < wall.start) phi += 360;
            if (phi > end) continue;
        } else {
            while (phi > wall.start) phi -= 360;
            if (phi < end) continue;
        }
        if (crosses_at(u, v, p)) out.push_back(p);
    }
}

KicadArc edge_arc(Vec centre, Vec start, Vec end) {
    KicadArc k;
    k.c = centre;
    k.p0 = start;
    k.p1 = end;
    k.r = std::max(1.0, std::round(norm(start - centre)));  // EDA_SHAPE::GetRadius
    k.start = angle_of_deg(start - centre);                 // EDA_SHAPE::CalcArcAngles
    k.end = angle_of_deg(end - centre);
    if (k.end == k.start) k.end = k.start + 360;
    while (k.end < k.start) k.end += 360;
    return k;
}

SlotWall slot_wall(Vec a, Vec b, double r) {
    const Vec axis = b - a, side = resize(perpendicular(axis), r), out = resize(axis, r);
    const DrawnArc at_a = drawn_arc(a + side, a - out, a - side), at_b = drawn_arc(b - side, b + out, b + side);
    return {{a + side, b + side}, {a - side, b - side}, edge_arc(at_a.centre, at_a.start, at_a.end), edge_arc(at_b.centre, at_b.start, at_b.end)};
}

std::vector<Connection> edge_point_point(Vec p, Vec q, double max_weight) {
    const double w2 = norm2(p - q);
    if (w2 > max_weight * max_weight) return {};
    return {{p, q, std::sqrt(w2)}};
}

std::vector<Connection> edge_point_circle(Vec p, const Circle& c, double max_weight) {
    const double R = radius(c);
    if (R <= 0) return {};
    const double d2 = norm2(p - c.c);
    const float single = static_cast<float>(R);
    const double w2 = d2 - static_cast<double>(single * single);
    if (w2 > max_weight * max_weight) return {};
    const Vec u = unit_of(p - c.c), n = perpendicular(u);
    const double along = R * R / std::sqrt(d2), off = std::sqrt(R * R - along * along);
    // From a point in the circle KiCad gets no tangent point (it converts a value that is not a
    // number to an int). No path to it can be used: its weight is not a number too.
    if (!(off >= 0)) return {};
    const double w = std::sqrt(w2);
    const Vec t1 = u * along + n * off + c.c, t2 = u * along - n * off + c.c;
    return {{p, {to_int(t1.x), to_int(t1.y)}, w}, {p, {to_int(t2.x), to_int(t2.y)}, w}};
}

std::pair<bool, bool> arc_tangents(const KicadArc& a, Vec p) {
    const double R = a.r;
    const Vec v = p - a.c;
    if (norm2(v) <= R * R) return {false, false};
    const double at = radians(angle_in_arc(a, p)), from = radians(a.start), to = radians(a.end);
    const bool large = a.end - a.start > 180, beside = at >= to || at <= from;
    const double s = std::cos(from) * v.x + std::sin(from) * v.y, e = std::cos(to) * v.x + std::sin(to) * v.y;
    bool start_point = s >= R;
    if (large) start_point = start_point && e <= R;
    start_point = start_point || (e <= R && beside);
    bool end_point = e >= R;
    if (large) end_point = end_point && s <= R;
    end_point = end_point || (s <= R && beside);
    return {!start_point, !end_point};
}

std::vector<Connection> edge_point_arc(Vec p, const KicadArc& a, double max_weight) {
    const auto [first, second] = arc_tangents(a, p);
    const Circle ring{a.c, a.r};
    if (first && second) return edge_point_circle(p, ring, max_weight);
    std::vector<Connection> out;
    auto add = [&](bool tangent, std::size_t which, Vec corner) {
        const auto pcs = tangent ? edge_point_circle(p, ring, max_weight) : edge_point_point(p, corner, max_weight);
        if (!tangent) out.insert(out.end(), pcs.begin(), pcs.end());
        else if (pcs.size() > 1) out.push_back(pcs[which]);
    };
    add(first, 1, a.p0);
    add(second, 0, a.p1);
    return out;
}

std::vector<Connection> edge_circle_circle(const Circle& c1, const Circle& c2, double max_weight) {
    const double R1 = radius(c1), R2 = radius(c2);
    const Vec p1 = c1.c, p2 = c2.c, u = unit_of(p2 - p1), n = perpendicular(u);
    const double d2 = norm2(p2 - p1), D = std::sqrt(d2);
    std::vector<Connection> out;
    // sgn 1: the two straight tangents. sgn -1: the two that cross between the circles.
    for (double sgn : {1.0, -1.0}) {
        const double k = R1 - sgn * R2, w2 = d2 - k * k;
        if (!(w2 <= max_weight * max_weight)) continue;
        const double along = k / D, off = std::sqrt(1 - along * along);
        if (!(off >= 0)) continue;  // one circle in the other: no such line, and a weight that is not a number
        const double w = std::sqrt(w2);
        for (double side : {1.0, -1.0}) {
            const Vec out_dir = u * along + n * (off * side);
            out.push_back({p1 + out_dir * R1, p2 + out_dir * (R2 * sgn), w});
        }
    }
    return out;
}

std::vector<Connection> edge_circle_arc(const Circle& c, const KicadArc& a, double max_weight) {
    if (int_norm(c.c - a.c) + a.r < radius(c)) return {};  // the arc is in the circle
    std::vector<Connection> out;
    for (const Connection& pc : edge_circle_circle(c, {a.c, a.r}, max_weight))
        if (angle_in_arc(a, {to_int(pc.a2.x), to_int(pc.a2.y)}) <= a.end) out.push_back(pc);
    if (out.size() == 4) return out;
    for (Vec corner : {a.p0, a.p1})
        for (const Connection& pc : reversed(edge_point_circle(corner, c, max_weight)))
            if (!meets_arc(pc.a1, pc.a2, a)) out.push_back(pc);
    return out;
}

std::vector<Connection> edge_arc_arc(const KicadArc& a, const KicadArc& b, double max_weight) {
    if (int_norm(a.c - b.c) + b.r < a.r) return {};  // the second is in the first
    std::vector<Connection> out;
    for (const Connection& pc : reversed(edge_circle_arc({b.c, b.r}, a, max_weight)))
        if (angle_in_arc(b, {to_int(pc.a2.x), to_int(pc.a2.y)}) <= b.end) out.push_back(pc);
    for (const Connection& pc : edge_circle_arc({a.c, a.r}, b, max_weight))
        if (angle_in_arc(a, {to_int(pc.a1.x), to_int(pc.a1.y)}) <= a.end) out.push_back(pc);
    return out;
}

namespace {

// The common part of circle_rim and segment_rim: KiCad's connections to the whole circle whose
// end is on the arc, and those to the arc's ends if there are fewer than two.
std::vector<Connection> to_rim(const std::vector<Connection>& ring, const std::vector<Connection>& first, const std::vector<Connection>& last,
                               const KicadArc& rim) {
    std::vector<Connection> out;
    for (const Connection& pc : ring)
        if (angle_in_arc(rim, pc.k2) < rim.end) out.push_back({pc.k1, pc.k2, pc.weight});
    if (out.size() >= 2) return out;
    for (const auto* pcs : {&first, &last})
        for (const Connection& pc : *pcs)
            if (!meets_arc(pc.a1, pc.a2, rim)) out.push_back(pc);
    return out;
}

}  // namespace

// CU_SHAPE_ARC::Paths(BE_SHAPE_CIRCLE) tests the copper arc against
// its own outer circle and end caps. KiCad 10.0.9 ignores the hole's
// centre and radius here, even when the returned point is off the wall.
std::vector<Connection> arc_hole(const KicadArc& a, double max_weight) {
    std::vector<Connection> out;
    for (const auto& pc : arc_circle(a, {a.c, a.r + a.width / 2}, max_weight))
        if (angle_in_arc(a, pc.a2) < a.end) out.push_back(pc);
    for (Vec cap : {a.p0, a.p1})
        for (const auto& pc : arc_circle(a, {cap, a.width / 2}, max_weight)) out.push_back(pc);
    return out;
}

std::vector<Connection> arc_rim(const KicadArc& a, const KicadArc& rim, double max_weight) {
    auto ring = arc_hole(a, max_weight);
    for (auto& pc : ring) {
        pc.k1 = pc.a1;
        pc.k2 = pc.a2;
    }
    return to_rim(ring, arc_point(a, rim.p0, max_weight), arc_point(a, rim.p1, max_weight), rim);
}

std::vector<Connection> circle_rim(const Circle& c, const KicadArc& rim, double max_weight) {
    return to_rim(circle_hole(c, {rim.c, rim.r}, max_weight), circle_point(c, rim.p0, max_weight), circle_point(c, rim.p1, max_weight), rim);
}

std::vector<Connection> segment_rim(const Segment& s, const KicadArc& rim, double max_weight) {
    return to_rim(segment_hole(s, {rim.c, rim.r}, max_weight), segment_point(s, rim.p0, max_weight), segment_point(s, rim.p1, max_weight), rim);
}

double circle_travel(double r, Vec a, Vec b) { return r * 2 * std::asin(norm(a - b) / (2 * r)); }

double arc_travel(const KicadArc& arc, Vec a, Vec b) { return std::abs(arc.r * radians(angle_in_arc(arc, b) - angle_in_arc(arc, a))); }

GrooveSkip groove_skip(Vec centre, double r, Vec a, Vec b, double width) {
    auto angle = [&](Vec p) {
        const double deg = angle_of_deg(p - centre);
        return deg < 0 ? deg + 360 : deg;
    };
    const double a1 = angle(a), a2 = angle(b), top = a1 > a2 ? a1 : a2;
    // asin of a float: the angle has single precision, and that can move `leave` by a nanometre.
    const float ratio = static_cast<float>(width) / static_cast<float>(2 * r);
    const double half = static_cast<double>(std::asin(ratio)) / (std::numbers::pi / 180);
    const double at = radians(top - (half + half));
    return {{to_int(centre.x + r * std::cos(at)), to_int(centre.y + r * std::sin(at))}, top == a2};
}

void arc_polyline(Vec centre, double r, double from, double turn, Vec end, double max_error, std::vector<Vec>& out) {
    const double R = to_int(r), half = std::max(1.0, max_error / 2);
    const double sag = r * (1 - std::cos(std::min(std::abs(turn), 2 * std::numbers::pi) / 2));
    if (r >= half && sag >= half) {
        const double degrees = std::abs(turn) * 180 / std::numbers::pi;
        const double ratio = std::max(1.0, max_error) / std::max(1.0, R);
        const double step = std::min(360.0 / 8, 180 / std::numbers::pi * std::acos(1 - std::min(2.0, ratio)) * 2);
        const int n = std::max(static_cast<int>(std::round(degrees / step)), 2);
        const int around = std::max(static_cast<int>(n * 360.0 / degrees), 3);
        const double out_r = r + std::round(std::abs(R * (1 - 1 / std::cos(std::numbers::pi / around)))) / 2;
        for (int i = 1; i < 2 * n; i += 2) {
            const double at = from + turn * i / (2 * n);
            out.push_back(rnd({centre.x + out_r * std::cos(at), centre.y + out_r * std::sin(at)}));
        }
    }
    out.push_back(end);
}

// CU_SHAPE_SEGMENT::Paths( BE_SHAPE_CIRCLE )
std::vector<Connection> segment_hole(const Segment& s, const Circle& hole, double max_weight) {
    const Vec d = s.b - s.a;
    const double half = s.width / 2, R = radius(hole), len = int_norm(d);
    // Where the hole's two sides project on the segment.
    const double middle = projection(s, hole.c), pos1 = middle - R, pos2 = middle + R;
    const double side = d.x * (hole.c.y - s.a.y) - d.y * (hole.c.x - s.a.x) > 0 ? 1 : -1;
    // Square off the segment to one side of the hole (sgn -1: the segment's start side).
    auto square = [&](double pos, double sgn) {
        const Vec on_track = s.a + resize(d, pos) + resize(perpendicular(d), half) * side;
        const Vec on_hole = hole.c + resize(d, R) * sgn;
        const double w2 = norm2(on_hole - on_track);
        const Vec u = d * (1 / norm(d));
        return std::pair{w2 < max_weight * max_weight,
                         Connection{s.a + u * pos + perpendicular(u) * (half * side), hole.c + u * (R * sgn), std::sqrt(w2), on_track, on_hole}};
    };
    const bool in1 = pos1 >= 0 && pos1 <= len, in2 = pos2 >= 0 && pos2 <= len;
    if (pos2 < 0) return circle_hole({s.a, half}, hole, max_weight);
    if (pos1 > len) return circle_hole({s.b, half}, hole, max_weight);
    if (len == 0) return {};
    std::vector<Connection> out;
    if (in1 && in2) {  // KiCad tests the first side's weight for both
        if (const auto [ok, pc] = square(pos1, -1); ok) {
            out = {pc, square(pos2, 1).second};
            out.back().weight = pc.weight;  // KiCad replaces both endpoints but retains this weight
        }
    } else if (in1) {
        const auto pcs = circle_hole({s.b, half}, hole, max_weight);
        if (pcs.size() < 2) return {};
        out.push_back(pcs[side == 1 ? 1 : 0]);
        if (const auto [ok, pc] = square(pos1, -1); ok) out.push_back(pc);
    } else if (in2) {
        const auto pcs = circle_hole({s.a, half}, hole, max_weight);
        if (pcs.size() < 2) return {};
        out.push_back(pcs[side == 1 ? 0 : 1]);
        if (const auto [ok, pc] = square(pos2, 1); ok) out.push_back(pc);
    }
    return out;  // none where the hole is wider than the segment on both sides
}

}  // namespace hd::creep::kicad
