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

static constexpr double kDegree = std::numbers::pi / 180;  // EDA_ANGLE::DEGREES_TO_RADIANS

double kicad_angle_deg(Vec v) {
    if (v.x == 0 && v.y == 0) return 0;
    if (v.y == 0) return v.x >= 0 ? 0 : -180;
    if (v.x == 0) return v.y >= 0 ? 90 : -90;
    if (v.x == v.y) return v.x >= 0 ? 45 : -135;
    if (v.x == -v.y) return v.x >= 0 ? -45 : 135;
    return std::atan2(v.y, v.x) / kDegree;  // not * 180 / pi: the last bit decides which way half a turn goes
}

double kicad_norm(Vec v) {
    const double x = std::abs(v.x), y = std::abs(v.y);
    if (x == y) return x * std::numbers::sqrt2;
    if (x == 0) return y;
    if (y == 0) return x;
    return std::hypot(x, y);
}

// The centre comes from the slopes of two chords. It is snapped to a multiple of 100 or 10 nm
// when that lies within the propagated rounding error, then clamped and rounded to whole nm (the
// VECTOR2I overload). A whole circle (start == end) has its centre halfway to the mid.
static Vec arc_center_before_clamp(Vec aStart, Vec aMid, Vec aEnd) {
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
    const double daSlope = aSlope * kicad_norm({0.5 / yDelta_21, 0.5 / xDelta_21});
    const double dbSlope = bSlope * kicad_norm({0.5 / yDelta_32, 0.5 / xDelta_32});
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

namespace {

// KiCad's coordinates are 32-bit integers, and an arc's centre keeps 100 nm from their ends.
constexpr double kMinCenter = -2147483648.0 + 100, kMaxCenter = 2147483647.0 - 100;

// EDA_ANGLE::Normalize180: to (-180, 180].
double normalize180(double deg) {
    while (deg <= -180) deg += 360;
    while (deg > 180) deg -= 360;
    return deg;
}

}  // namespace

Vec kicad_arc_center(Vec start, Vec mid, Vec end) {
    const Vec c = arc_center_before_clamp(start, mid, end);
    return {std::round(std::clamp(c.x, kMinCenter, kMaxCenter)), std::round(std::clamp(c.y, kMinCenter, kMaxCenter))};
}

bool kicad_straight_arc(Vec start, Vec mid, Vec end) {
    if (start.x == end.x && start.y == end.y) return false;
    // Kahan's determinant of the two chords from the start: 0 only for collinear points.
    const Vec b = mid - start, c = end - start;
    const double w = b.y * c.x;
    const double e = std::fma(-b.y, c.x, w);
    const double f = std::fma(b.x, c.y, -w);
    if (f + e == 0) return true;
    const Vec o = arc_center_before_clamp(start, mid, end);
    return !(o.x >= kMinCenter && o.x <= kMaxCenter && o.y >= kMinCenter && o.y <= kMaxCenter);
}

// PCB_ARC::GetAngle adds two signed turns. If one turn exceeds 180 degrees,
// the result can run the other way round the circle from SHAPE_ARC.
static double track_angle(Vec start, Vec mid, Vec end, Vec c) {
    const double middle = kicad_angle_deg(mid - c);
    return normalize180(middle - kicad_angle_deg(start - c)) + normalize180(kicad_angle_deg(end - c) - middle);
}

double kicad_arc_length(Vec start, Vec mid, Vec end) {
    const Vec c = kicad_arc_center(start, mid, end);
    const double radius = std::min(kicad_norm(start - c), 2147483647 / 2.0);
    return radius * std::abs(track_angle(start, mid, end, c) * kDegree);
}

bool kicad_arc_hit(Vec start, Vec mid, Vec end, Vec p, double reach) {
    if (kicad_norm(p - start) <= reach || kicad_norm(p - end) <= reach) return true;
    const Vec c = kicad_arc_center(start, mid, end);
    const double radius = std::min(kicad_norm(start - c), 2147483647 / 2.0);
    if (std::abs(std::round(kicad_norm(p - c)) - radius) > reach) return false;
    const double angle = track_angle(start, mid, end, c);
    double from = kicad_angle_deg(start - c);
    if (from < 0) from += 360;
    double turn = kicad_angle_deg(p - c) - from;
    while (turn < 0) turn += 360;
    if (turn >= 360) turn -= 360;
    return angle < 0 ? turn >= 360 + angle : turn <= angle;
}

// SEG::ApproxCollinear with its default threshold of 1 nm.
bool kicad_effective_line(Vec start, Vec mid, Vec end) {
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

bool kicad_large_circle(double radius) { return radius >= kLargeRadius; }

bool make_kicad_arc(Vec start, Vec mid, Vec end, Arc& out) {
    if (start.x == end.x && start.y == end.y && (mid.x != start.x || mid.y != start.y)) {
        const Vec c = kicad_arc_center(start, mid, end);
        out = full_circle(c, length(start - c));
        out.s = out.e = start;
        out.mid = mid;
        out.a0 = std::atan2(start.y - c.y, start.x - c.x);
        return true;
    }
    if (!make_arc(start, mid, end, out)) return false;
    // KiCad does not use the circle of an arc that is a line to the nanometre: it measures the
    // chord. The exact arc stays, within a nanometre or so of it; the rounded centre can be far off.
    out.line = kicad_effective_line(start, mid, end);
    if (out.line) return true;
    const Vec c = kicad_arc_center(start, mid, end);
    const double r = length(start - c);
    out.c = c;
    out.r = r;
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

// RotatePoint(point, centre, -angle), then KiROUND.
Vec kicad_turn(Vec p, Vec centre, double deg) {
    const double s = kicad_sin(-deg), c = kicad_cos(-deg);
    const Vec v = p - centre;
    return {std::round(v.y * s + v.x * c + centre.x), std::round(v.y * c - v.x * s + centre.y)};
}

static Vec turned_start(const DrawnArc& a, double deg) { return kicad_turn(a.start, a.centre, deg); }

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

// SHAPE_LINE_CHAIN::Append uses ARC_HIGH_DEF / 5. The first and last
// chords span half an increment. Move the other vertices out by half the error.
std::vector<Vec> polygon_arc_points(Vec s, Vec m, Vec e) {
    constexpr double error = 1000;
    if (cross(m - s, e - s) == 0 && (s.x != e.x || s.y != e.y)) return {s, e};
    const Vec c = kicad_arc_center(s, m, e);
    const double r = length(s - c);
    const double from = kicad_angle_deg(s - c);
    double turn = kicad_angle_deg(e - c) - from;
    if (s.x == e.x && s.y == e.y) turn = 360;
    else if (cross(e - m, s - m) > 0) {
        if (turn < 0) turn += 360;
    } else if (turn > 0) turn -= 360;
    std::vector<Vec> points{s};
    const double radius = std::floor(r);
    if (turn != 0 && r >= error / 2 && closest_point_segment(m, s, e).dist >= error / 2) {
        const double step = std::min(45.0, 180 / std::numbers::pi * std::acos(1 - error / radius) * 2);
        const int count = std::max(2, static_cast<int>(std::round(std::abs(turn) / step)));
        const double full = std::max(3.0, std::floor(count * 360.0 / std::abs(turn)));
        const double extra = std::round(std::abs(radius * (1 - 1 / std::cos(std::numbers::pi / full))));
        for (int i = 1; i < 2 * count; i += 2) {
            const double angle = (from < 0 ? from + 360 : from) + turn * i / (2 * count);
            const double distance = r + extra / 2;
            points.push_back({std::round(c.x + distance * kicad_cos(angle)), std::round(c.y + distance * kicad_sin(angle))});
        }
    }
    points.push_back(e);
    return points;
}

namespace {

// BEZIER_POLY::GetPoly for the four control points of gr_curve and fp_curve.
struct Cubic {
    Vec a, b, c, d;

    std::pair<Cubic, Cubic> split(double t) const {
        auto lerp = [&](Vec x, Vec y) { return x + (y - x) * t; };
        const Vec l = lerp(a, b), mid = lerp(b, c), r = lerp(c, d);
        const Vec ll = lerp(l, mid), rr = lerp(mid, r), join = lerp(ll, rr);
        return {{a, l, ll, join}, {join, rr, r, d}};
    }

    bool flat(double error) const {
        const Vec v = d - a;
        const double x = cross(v, b - a), y = cross(v, c - a);
        if (dot(v, v) == 0) return false;
        const double inverse = 1 / dot(v, v);
        const double f = x * y > 0 ? 0.75 : 4.0 / 9;
        return x * x * inverse * (f * f) <= error * error && y * y * inverse * (f * f) <= error * error;
    }

    // numberOfInflectionPoints can rule out a split before the quadratic test.
    bool may_bend() const {
        const Vec u = b - a, v = c - b, w = d - c;
        if (cross(u, v) * cross(v, w) < 0) return true;
        return cross(u, v) * cross(u, w) <= 0 && (dot(u, v) > 0) == (dot(v, w) > 0);
    }

    int bends(double& first) const {
        const Vec u = a * -1 + b * 3 - c * 3 + d, v = a * 3 - b * 6 + c * 3, w = a * -3 + b * 3;
        const double x = 3 * cross(u, v), y = 3 * cross(u, w), z = cross(v, w);
        const double disc = y * y - 4 * x * z;
        if (x == 0 || disc < 0) return 0;
        const double h = std::sqrt(disc);
        double t = (-y + h) / (2 * x), s = (-y - h) / (2 * x);
        if (t > s) std::swap(t, s);
        first = t > 0 && t < 1 ? t : s;
        if (first <= 0 || first >= 1) return 0;
        return s < 1 && s - first > 0.00001 ? 2 : 1;
    }

    void halve(std::vector<Vec>& out, double error) const {
        if (a.x == d.x && a.y == d.y) return;
        if (flat(error)) {
            out.push_back(d);
            return;
        }
        auto [left, right] = split(0.5);
        left.halve(out, error);
        right.halve(out, error);
    }

    void approximate(std::vector<Vec>& out, double error) const {
        Cubic rest = *this;
        while (!rest.flat(error)) {
            const Vec v = rest.b - rest.a;
            const double len = length(v);
            const double deviation = len < 1e-3 ? 0 : std::abs(v.y / len * rest.c.x - v.x / len * rest.c.y + cross(rest.b, rest.a) / len);
            const double t = deviation == 0 ? 2 : 2 * std::sqrt(error / (3 * deviation));
            if (t > 1) {
                rest.halve(out, error);
                return;
            }
            auto [left, right] = rest.split(t);
            left.halve(out, error);
            rest = right;
        }
        out.push_back(d);
    }
};
}  // namespace

std::vector<Vec> bezier_points(Vec a, Vec b, Vec c, Vec d, double error) {
    error = std::clamp(std::round(error), 100.0, 1e6);
    const Cubic curve{a, b, c, d};
    std::vector<Vec> out{a};
    double t = 0;
    const int bends = curve.may_bend() ? curve.bends(t) : 0;
    if (!bends) curve.approximate(out, error);
    else {
        auto [left, right] = curve.split(t);
        left.approximate(out, error);
        if (bends == 1) right.approximate(out, error);
        else if (right.bends(t)) {
            auto [middle, end] = right.split(t);
            middle.halve(out, error);
            end.approximate(out, error);
        } else out.push_back(d);
    }
    if (out.size() == 1) out.push_back(d);
    for (Vec& p : out) p = {std::round(p.x), std::round(p.y)};
    return out;
}

}  // namespace hd
