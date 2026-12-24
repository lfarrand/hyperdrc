// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's arc geometry, step for step: see kicad_arc.hpp. CMakeLists.txt compiles this
// file without fused multiply-add: the centre of some arcs changes with the last bit.
#include "kicad_arc.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

#include "hd/pad.hpp"

namespace hd {

double kicad_angle_deg(Vec v) {
    if (v.x == 0 && v.y == 0) return 0;
    if (v.y == 0) return v.x >= 0 ? 0 : -180;
    if (v.x == 0) return v.y >= 0 ? 90 : -90;
    if (v.x == v.y) return v.x >= 0 ? 45 : -135;
    if (v.x == -v.y) return v.x >= 0 ? -45 : 135;
    return std::atan2(v.y, v.x) / (std::numbers::pi / 180);
}

// The centre comes from the slopes of two chords. It is snapped to a multiple of 100 or 10 nm
// when that lies within the propagated rounding error, then clamped and rounded to whole nm (the
// VECTOR2I overload). A whole circle (start == end) has its centre halfway to the mid.
Vec kicad_arc_center(Vec aStart, Vec aMid, Vec aEnd) {
    auto finish = [](Vec c) {
        auto clampround = [](double v) {
            constexpr double lo = -2147483648.0 + 100, hi = 2147483647.0 - 100;
            return std::round(std::clamp(v, lo, hi));
        };
        return Vec{clampround(c.x), clampround(c.y)};
    };
    constexpr double kCoincidentRadius = 5.0;
    const auto [minX, maxX] = std::minmax({aStart.x, aMid.x, aEnd.x});
    const auto [minY, maxY] = std::minmax({aStart.y, aMid.y, aEnd.y});
    if (maxX - minX < kCoincidentRadius && maxY - minY < kCoincidentRadius)
        return finish({(aStart.x + aMid.x + aEnd.x) / 3.0, (aStart.y + aMid.y + aEnd.y) / 3.0});
    double yDelta_21 = aMid.y - aStart.y, xDelta_21 = aMid.x - aStart.x;
    double yDelta_32 = aEnd.y - aMid.y, xDelta_32 = aEnd.x - aMid.x;
    if ((xDelta_21 == 0.0 && yDelta_32 == 0.0) || (yDelta_21 == 0.0 && xDelta_32 == 0.0))
        return finish({(aStart.x + aEnd.x) / 2.0, (aStart.y + aEnd.y) / 2.0});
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
            return finish({(aStart.x + aMid.x) / 2.0, (aStart.y + aMid.y) / 2.0});  // 360 degrees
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
        return finish({rounded100CenterX, rounded100CenterY});
    if (std::abs(rounded10CenterX - centerX) < dCenterX && std::abs(rounded10CenterY - centerY) < dCenterY)
        return finish({rounded10CenterX, rounded10CenterY});
    return finish({centerX, centerY});
}

// SHAPE_ARC::IsEffectiveLine: the two chords run on in one line, to the nanometre
// (SEG::ApproxCollinear with its default threshold of 1 nm).
static bool effective_line(Vec start, Vec mid, Vec end) {
    Vec from = start, a = mid - start, b = end - mid, p0 = mid, p1 = end;  // the longer chord is the line
    const bool on = dot(a, b) > 0;
    if (dot(a, a) < dot(b, b)) {
        from = mid;
        a = b;
        p0 = start;
        p1 = mid;
    }
    const double len2 = dot(a, a);
    if (len2 == 0) return false;
    auto off = [&](Vec p) {
        const double det = cross(a, p - from);
        return std::round(det * det / len2);
    };
    return on && off(p0) <= 1 && off(p1) <= 1;
}

// From a radius of 1.07 m KiCad measures the chords start-mid and mid-end (SHAPE_ARC::Collide).
static constexpr double kLargeRadius = std::numeric_limits<int>::max() / 2.0;

bool kicad_large_circle(double radius) { return radius >= kLargeRadius - 2; }

bool make_kicad_arc(Vec start, Vec mid, Vec end, Arc& out, bool* large_arc) {
    if (!make_arc(start, mid, end, out)) return false;
    // KiCad does not use the circle of an arc that is a line to the nanometre: it measures the
    // chord. The exact arc stays, within a nanometre or so of it; the rounded centre can be far off.
    if (effective_line(start, mid, end)) return true;
    const Vec c = kicad_arc_center(start, mid, end);
    const double r = length(start - c);
    // The two chords are not reproduced (docs/PLAN.md, item 26): the exact arc stays.
    if (r >= kLargeRadius) {
        if (large_arc) *large_arc = true;
        return true;
    }
    out.c = c;
    out.r = r;  // CIRCLE cuts it to an int, and the distance is then rounded: ties are not done here
    // make_arc set s and e so that the arc is counter-clockwise from s.
    auto angle = [&](Vec p) { return std::atan2(p.y - c.y, p.x - c.x); };
    out.a0 = angle(out.s);
    out.sweep = angle(out.e) - out.a0;
    if (out.sweep <= 0) out.sweep += 2 * std::numbers::pi;
    return true;
}

// EDA_SHAPE::GetArcAngle: from the start to the end by increasing angle; equal ends are a ring.
static double arc_angle_deg(const DrawnArc& a) {
    const double from = kicad_angle_deg(a.start - a.centre);
    double to = kicad_angle_deg(a.end - a.centre);
    if (to == from) to = from + 360;
    while (to < from) to += 360;
    return to - from;
}

// The start turned by `deg` about the centre: RotatePoint(point, centre, -angle), then KiROUND.
static Vec turned_start(const DrawnArc& a, double deg) {
    const double s = kicad_sin(-deg), c = kicad_cos(-deg);
    const Vec v = a.start - a.centre;
    return {std::round(v.y * s + v.x * c + a.centre.x), std::round(v.y * c - v.x * s + a.centre.y)};
}

DrawnArc drawn_arc(Vec start, Vec mid, Vec end) {
    DrawnArc a{kicad_arc_center(start, mid, end), start, end};
    const Vec middle = turned_start(a, arc_angle_deg(a) / 2), off = middle - mid, radius = middle - a.centre;
    if (dot(off, off) > dot(radius, radius)) std::swap(a.start, a.end);
    return a;
}

ArcPoints shape_arc_points(const DrawnArc& a) {
    const double turn = arc_angle_deg(a);
    return {a.start, turned_start(a, turn / 2), turned_start(a, turn)};
}

}  // namespace hd
