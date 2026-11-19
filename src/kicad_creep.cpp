// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.8's creepage connections with copper arc tracks, reproduced: see kicad_creep.hpp.
// Each function follows the KiCad function named beside it, step for step, including where it
// tests a point on the wrong shape: that is what KiCad measures.
#include "kicad_creep.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace hd::creep::kicad {

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

// KiROUND, for coordinates KiCad holds as integers.
Vec rnd(Vec v) { return {std::round(v.x), std::round(v.y)}; }

// An int parameter given a double: C++ truncates toward zero.
double to_int(double v) { return std::trunc(v); }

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

Vec perpendicular(Vec v) { return {-v.y, v.x}; }  // VECTOR2::Perpendicular

std::vector<Connection> reversed(std::vector<Connection> v) {
    for (auto& c : v) std::swap(c.a1, c.a2);
    return v;
}

// CU_SHAPE_CIRCLE::GetRadius is an int.
double radius(const Circle& c) { return to_int(c.r); }

}  // namespace

double angle_of_deg(Vec v) {
    if (v.x == 0 && v.y == 0) return 0;
    if (v.y == 0) return v.x >= 0 ? 0 : -180;
    if (v.x == 0) return v.y >= 0 ? 90 : -90;
    if (v.x == v.y) return v.x >= 0 ? 45 : -135;
    if (v.x == -v.y) return v.x >= 0 ? -45 : 135;
    return std::atan2(v.y, v.x) * 180 / std::numbers::pi;
}

double angle_in_arc(const KicadArc& a, Vec p) {
    double angle = angle_of_deg(p - a.c);
    while (angle < a.start) angle += 360;
    while (angle > a.end + 360) angle -= 360;
    return angle;
}

KicadArc arc_of_track(Vec start, Vec mid, Vec end, double width) {
    KicadArc k;
    k.p0 = start;
    k.p1 = end;
    k.width = to_int(width);
    // The circumcentre (CalcArcCenter, rounded).
    const double ax = start.x, ay = start.y, bx = mid.x, by = mid.y, cx = end.x, cy = end.y;
    const double d = 2 * (ax * (by - cy) + bx * (cy - ay) + cx * (ay - by));
    Vec c;
    if (d == 0) {
        c = {(ax + cx) / 2, (ay + cy) / 2};
    } else {
        const double a2 = ax * ax + ay * ay, b2 = bx * bx + by * by, c2 = cx * cx + cy * cy;
        c = {(a2 * (by - cy) + b2 * (cy - ay) + c2 * (ay - by)) / d, (a2 * (cx - bx) + b2 * (ax - cx) + c2 * (bx - ax)) / d};
    }
    k.c = rnd(c);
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
    k.r = std::max(1.0, std::round(norm(s - k.c)));
    return k;
}

// CU_SHAPE_CIRCLE::Paths( CU_SHAPE_CIRCLE )
std::vector<Connection> circle_circle(const Circle& c1, const Circle& c2, double max_weight) {
    const double R1 = radius(c1), R2 = radius(c2);
    const Vec C1 = c1.c, C2 = c2.c;
    if (norm2(C1 - C2) < (R1 - R2) * (R1 - R2)) return {};
    const double weight = norm(C1 - C2) - R1 - R2;
    if (weight > max_weight || weight < 0) return {};
    return {{resize(C2 - C1, R1) + C1, resize(C1 - C2, R2) + C2, std::max(weight, 0.0)}};
}

// closestPointOnSegment (its parameter in single precision, as KiCad computes it).
static Vec closest_on_segment(Vec A, Vec B, Vec P) {
    if (A.x == B.x && A.y == B.y) return A;
    if (A.x == P.x && A.y == P.y) return A;
    const Vec AB = B - A, AP = P - A;
    double t = static_cast<double>(static_cast<float>(AB.x * AP.x + AB.y * AP.y)) / static_cast<double>(static_cast<float>(norm2(AB)));
    t = std::max(0.0, std::min(1.0, t));
    return rnd(A + AB * t);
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
double radius_of(const Segment& s) { return to_int(norm(s.a - s.b) / 2) + to_int(s.width / 2); }

std::vector<Connection> circle_segment(const Circle& c, const Segment& s, double max_weight) {
    return reversed(segment_circle(s, c, max_weight));
}

// CU_SHAPE_SEGMENT::Paths( CU_SHAPE_CIRCLE )
std::vector<Connection> segment_circle(const Segment& s, const Circle& c, double max_weight) {
    const Vec start = s.a, end = s.b;
    const double half = s.width / 2;
    const double track = angle_of_deg(end - start) * std::numbers::pi / 180;
    const Vec p = c.c;
    const double length = norm(start - end);
    const double projected = std::cos(track) * (p.x - start.x) + std::sin(track) * (p.y - start.y);
    if (projected <= 0 || (start.x == end.x && start.y == end.y)) return circle_circle({start, half}, c, max_weight);
    if (projected >= length) return circle_circle({end, half}, c, max_weight);
    const double r = radius(c);
    const Vec d = end - start;
    const double side = d.x * (p.y - start.y) - d.y * (p.x - start.x) > 0 ? 1 : -1;
    Connection pc;
    pc.a1 = start + resize(d, projected) + resize(perpendicular(d), half) * side;
    pc.a2 = resize(pc.a1 - p, r) + p;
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
    if (norm(cp - ap) > ar + cr) {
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
        pc3.weight = std::max(ar - norm(cp - ap) - cr, 0.0);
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
    const double weight = norm(c.c - p) - R;
    if (weight > max_weight) return {};
    return {{c.c + resize(p - c.c, R), p, std::max(weight, 0.0)}};
}

// CU_SHAPE_ARC::Paths( BE_SHAPE_POINT )
std::vector<Connection> arc_point(const KicadArc& a, Vec p, double max_weight) {
    if (angle_in_arc(a, p) < a.end) {
        if (norm2(p - a.c) > a.r * a.r) return circle_point({a.c, a.r + a.width / 2}, p, max_weight);
        Connection pc;
        pc.weight = std::max((a.r - a.width / 2) - norm(p - a.c), 0.0);
        pc.a1 = resize(p - a.c, a.r - a.width / 2) + a.c;
        pc.a2 = p;
        if (pc.weight > 0 && pc.weight < max_weight) return {pc};
        return {};
    }
    const Vec nearest = norm2(p - a.p0) > norm2(p - a.p1) ? a.p1 : a.p0;
    return circle_point({nearest, a.width / 2}, p, max_weight);
}

}  // namespace hd::creep::kicad
