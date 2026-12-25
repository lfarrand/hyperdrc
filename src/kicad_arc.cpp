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
#include "kicad_int.hpp"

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

double kicad_arc_length(Vec start, Vec mid, Vec end) {
    const Vec c = kicad_arc_center(start, mid, end);
    const double radius = std::min(kicad_norm(start - c), 2147483647 / 2.0);
    // From the start to the mid and from the mid to the end, each to (-180, 180]: where the mid is
    // more than half a turn from an end, KiCad's length is that of a shorter arc.
    const double angle = normalize180(kicad_angle_deg(mid - c) - kicad_angle_deg(start - c)) + normalize180(kicad_angle_deg(end - c) - kicad_angle_deg(mid - c));
    return radius * std::abs(angle * kDegree);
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

std::optional<bool> kicad_arc_circle_collides(Vec start, Vec mid, Vec end, double width, Vec center, double radius) {
    if (effective_line(start, mid, end)) return std::nullopt;
    const Vec c1v = kicad_arc_center(start, mid, end);
    const double r1d = kicad_norm(start - c1v);
    constexpr double kBound = 5e8;
    if (r1d >= kLargeRadius || r1d > kBound) return std::nullopt;
    auto in_bound = [](Vec p) { return std::abs(p.x) <= kBound && std::abs(p.y) <= kBound; };
    if (!in_bound(start) || !in_bound(mid) || !in_bound(end) || !in_bound(c1v) || !in_bound(center) || radius < 0 || radius > kBound ||
        width < 0 || width > kBound)
        return std::nullopt;

    const std::int64_t cx = std::llround(c1v.x), cy = std::llround(c1v.y);
    const std::int64_t sx = std::llround(start.x), sy = std::llround(start.y);
    const std::int64_t mx = std::llround(mid.x), my = std::llround(mid.y);
    const std::int64_t ex = std::llround(end.x), ey = std::llround(end.y);
    const std::int64_t vx = std::llround(center.x), vy = std::llround(center.y);
    const std::int64_t r1 = static_cast<std::int64_t>(r1d);
    const std::int64_t r2 = static_cast<std::int64_t>(std::floor(radius));
    const std::int64_t hw = static_cast<std::int64_t>(std::floor(width / 2.0));
    if (cx == vx && cy == vy && r1d == static_cast<double>(r2)) return true;

    auto norm360 = [](double a) {
        while (a < -0.0) a += 360.0;
        while (a >= 360.0) a -= 360.0;
        return a;
    };
    const bool is_ccw = (ex - mx) * (sy - my) - (ey - my) * (sx - mx) > 0;
    const double sa = norm360(kicad_angle_deg({static_cast<double>(sx - cx), static_cast<double>(sy - cy)}));
    double ca = 360.0;
    if (sx != ex || sy != ey) {
        ca = kicad_angle_deg({static_cast<double>(ex - cx), static_cast<double>(ey - cy)}) -
             kicad_angle_deg({static_cast<double>(sx - cx), static_cast<double>(sy - cy)});
        if (is_ccw) {
            if (ca < 0.0) ca += 360.0;
        } else {
            if (ca > 0.0) ca -= 360.0;
        }
    }
    const double ea = sa + ca;
    auto slice = [&](std::int64_t px, std::int64_t py) {
        double phi = norm360(kicad_angle_deg({static_cast<double>(px - cx), static_cast<double>(py - cy)}));
        if (ca >= 0.0) {
            while (phi < sa) phi += 360.0;
            return phi >= sa && phi <= ea;
        }
        while (phi > sa) phi -= 360.0;
        return phi <= sa && phi >= ea;
    };

    // CIRCLE::Intersect(const CIRCLE&)
    const std::int64_t dcx = vx - cx, dcy = vy - cy;
    const std::int64_t d = std::llround(kicad_norm({static_cast<double>(dcx), static_cast<double>(dcy)}));
    if (d > 0 && d <= r1 + r2 && d >= std::abs(r1 - r2)) {
        const std::int64_t x = (d * d + r1 * r1 - r2 * r2) / (2 * d);
        const std::int64_t r1sq_xsq = r1 * r1 - x * x;
        if (r1sq_xsq >= 0) {
            const std::int64_t y = std::llround(std::sqrt(static_cast<double>(r1sq_xsq)));
            const double rot_deg = kicad_angle_deg({static_cast<double>(dcx), static_cast<double>(dcy)});
            const double s_rot = kicad_sin(-rot_deg), c_rot = kicad_cos(-rot_deg);
            auto check_sol = [&](std::int64_t sy_val) {
                const std::int64_t ix = cx + std::llround(static_cast<double>(sy_val) * s_rot + static_cast<double>(x) * c_rot);
                const std::int64_t iy = cy + std::llround(static_cast<double>(sy_val) * c_rot - static_cast<double>(x) * s_rot);
                return slice(ix, iy);
            };
            if (check_sol(y)) return true;
            if (y != 0 && check_sol(-y)) return true;
        }
    }

    // VECTOR2I::Resize
    auto resize_vec = [](std::int64_t dx, std::int64_t dy, std::int64_t new_len) -> std::pair<std::int64_t, std::int64_t> {
        if (dx == 0 && dy == 0) return {0, 0};
        double nx, ny;
        if (std::abs(dx) == std::abs(dy)) {
            nx = ny = static_cast<double>(std::abs(new_len)) * (std::numbers::sqrt2 / 2.0);
        } else {
            const std::int64_t x_sq = dx * dx, y_sq = dy * dy, l_sq = x_sq + y_sq;
            const std::int64_t len_sq = new_len * new_len;
            nx = std::sqrt(static_cast<double>(kicad_int::rescale(len_sq, x_sq, l_sq)));
            ny = std::sqrt(static_cast<double>(kicad_int::rescale(len_sq, y_sq, l_sq)));
        }
        const std::int64_t s = new_len > 0 ? 1 : (new_len < 0 ? -1 : 0);
        return {(dx < 0 ? -std::llround(nx) : std::llround(nx)) * s, (dy < 0 ? -std::llround(ny) : std::llround(ny)) * s};
    };
    auto nearest_on_circle = [&](std::int64_t pcx, std::int64_t pcy, std::int64_t pr, std::int64_t px, std::int64_t py) {
        std::int64_t dx = px - pcx, dy = py - pcy;
        if (dx == 0 && dy == 0) dx = 1;
        const auto [rx, ry] = resize_vec(dx, dy, pr);
        return std::pair<std::int64_t, std::int64_t>{pcx + rx, pcy + ry};
    };
    const auto [nx1, ny1] = nearest_on_circle(cx, cy, r1, vx, vy);
    std::int64_t best = std::numeric_limits<std::int64_t>::max();
    std::int64_t best_ax = 0, best_ay = 0, best_bx = 0, best_by = 0;
    const std::pair<std::int64_t, std::int64_t> cands[3] = {{sx, sy}, {ex, ey}, {nx1, ny1}};
    for (const auto& [px, py] : cands) {
        if (!slice(px, py)) continue;
        const auto [qx, qy] = nearest_on_circle(vx, vy, r2, px, py);
        const std::int64_t d2 = (px - qx) * (px - qx) + (py - qy) * (py - qy);
        if (d2 < best) {
            best = d2;
            best_ax = px;
            best_ay = py;
            best_bx = qx;
            best_by = qy;
        }
    }
    if (best == std::numeric_limits<std::int64_t>::max()) return false;
    if (best < hw * hw) return true;
    const auto [adx, ady] = resize_vec(best_bx - best_ax, best_by - best_ay, hw);
    return best_ax + adx == best_bx && best_ay + ady == best_by;
}

}  // namespace hd
