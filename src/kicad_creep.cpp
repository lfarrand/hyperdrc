// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's creepage connections between copper shapes and to the board's edge, reproduced:
// see kicad_creep.hpp.
// Each function follows the KiCad function named beside it, step for step, including where it
// tests a point on the wrong shape: that is what KiCad measures.
#include "kicad_creep.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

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

// VECTOR2D::Resize: nothing is rounded.
Vec resize_exact(Vec v, double length) {
    if (v.x == 0 && v.y == 0) return {0, 0};
    if (std::abs(v.x) == std::abs(v.y)) return Vec{v.x < 0 ? -1.0 : 1.0, v.y < 0 ? -1.0 : 1.0} * (length * std::numbers::sqrt2 / 2);
    const double l2 = norm2(v);
    const double nx = std::sqrt(length * length * (v.x * v.x) / l2), ny = std::sqrt(length * length * (v.y * v.y) / l2);
    return {v.x < 0 ? -nx : nx, v.y < 0 ? -ny : ny};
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
    // The quotient is a float too.
    double t = static_cast<double>(static_cast<float>(AB.x * AP.x + AB.y * AP.y) / static_cast<float>(norm2(AB)));
    t = std::max(0.0, std::min(1.0, t));
    return to_int(A + AB * t);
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
    pc.a2 = resize_exact(pc.a1 - p, r) + p;  // pc.a1 is a VECTOR2D here, unlike in the other functions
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
