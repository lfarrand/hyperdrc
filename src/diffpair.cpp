// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9, pcbnew/drc/drc_test_provider_diff_pair_coupling.cpp.
#include "hd/diffpair.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>

#include "kicad_arc.hpp"
#include "kicad_arc_collide.hpp"
#include "kicad_int.hpp"
#include "track_checks.hpp"

namespace hd {
namespace {

using kicad_int::P;
using kicad_arc::ArcShape;

P point(Vec p) { return {std::llround(p.x), std::llround(p.y)}; }
Vec vec(P p) { return {static_cast<double>(p.x), static_cast<double>(p.y)}; }
P delta(P a, P b) { return {a.x - b.x, a.y - b.y}; }
std::int64_t product(P a, P b) { return a.x * b.x + a.y * b.y; }
std::int64_t determinant(P a, P b) { return a.x * b.y - a.y * b.x; }

struct Line {
    P a, d;
    std::int64_t square;

    explicit Line(const Track& t) : a(point(t.a)), d(delta(point(t.b), a)), square(product(d, d)) {}
    std::int64_t parameter(P p) const { return product(d, delta(p, a)); }
    P at(std::int64_t k) const {
        return {a.x + kicad_int::rescale(d.x, k, square), a.y + kicad_int::rescale(d.y, k, square)};
    }
    P project(P p) const { return at(parameter(p)); }
};

// SEG::Intersect(..., false, true) asks for an integer intersection of
// infinite lines. For nearly parallel tracks this can be outside the range
// of VECTOR2I. KiCad then tests the projected overlap (vme-wren).
bool intersect_lines(const Line& p, const Line& n) {
    const auto det = determinant(n.d, p.d), num = determinant(p.d, delta(n.a, p.a));
    if (det == 0) return num == 0;  // collinear
    auto fits = [&](std::int64_t start, std::int64_t step) {
        // The start is within 1 m. Reject very large offsets before rescale
        // so the quotient always fits in a signed 64-bit integer.
        if (std::abs(static_cast<double>(num) * static_cast<double>(step) / static_cast<double>(det)) > 4e9) return false;
        const auto value = start + kicad_int::rescale(num, step, det);
        return value >= std::numeric_limits<std::int32_t>::min() && value <= std::numeric_limits<std::int32_t>::max();
    };
    return fits(n.a.x, n.d.x) && fits(n.a.y, n.d.y);
}

std::optional<Coupling> straight(const Track& positive, const Track& negative) {
    const Line p(positive), n(negative);
    if (p.square <= 2 || n.square <= 2 || intersect_lines(p, n)) return {};
    auto lo = p.parameter(p.project(n.a)), hi = p.parameter(p.project(point(negative.b)));
    if (hi < lo) std::swap(lo, hi);
    if (lo >= p.square || hi <= 0) return {};
    const P a = p.at(std::max<std::int64_t>(0, lo)), b = p.at(std::min(p.square, hi));
    const P c = n.project(a), d = n.project(b);
    Coupling result;
    result.ends = {vec(a), vec(b), vec(c), vec(d)};
    // SEG::Length() returns (A - B).EuclideanNorm(), which rounds to whole nm.
    result.length = std::round(kicad_norm(vec(d) - vec(c)));
    // SEG::NearestPoints keeps the first pair at a tie. This decides which
    // line to test for intervening copper.
    if (auto at = kicad_int::intersection(a, b, c, d)) {
        result.p = result.n = vec(*at);
    } else {
        auto best = std::numeric_limits<std::int64_t>::max();
        auto take = [&](P x, P y) {
            const P diff = delta(x, y);
            const auto square = product(diff, diff);
            if (square < best) {
                best = square;
                result.p = vec(x);
                result.n = vec(y);
            }
        };
        take(a, kicad_int::nearest_point(c, d, a));
        take(b, kicad_int::nearest_point(c, d, b));
        take(kicad_int::nearest_point(a, b, c), c);
        take(kicad_int::nearest_point(a, b, d), d);
        result.gap = std::trunc(std::sqrt(best));
    }
    return result;
}

Vec rotate(Vec p, double degrees) {
    const double a = degrees * (std::numbers::pi / 180);
    const double c = std::cos(a), s = std::sin(a);
    return {std::round(p.x * c - p.y * s), std::round(p.x * s + p.y * c)};
}

struct Curve {
    Vec centre, a, mid, b;
    bool forward;
    double radius;

    explicit Curve(const Track& t)
        : centre(t.geom.c), a(t.a), mid(t.mid), b(t.b), forward(cross(b - a, mid - a) < 0),
          radius(kicad_norm(a - centre)) {
        if (!forward) std::swap(a, b);
    }

    // KiCad rotates the three integer points and finds the centre again.
    ArcShape turn(double angle) const {
        auto turn_point = [&](Vec p) { return centre + rotate(p - centre, -angle); };
        return {turn_point(a), turn_point(mid), turn_point(b), 0};
    }

    ArcShape clip(double start, double span, Vec& middle) const {
        const Vec offset = rotate({radius, 0}, forward ? start : start + span);
        const double sweep = forward ? span : -span;
        middle = centre + rotate(offset, sweep / 2);
        return {centre + offset, middle, centre + rotate(offset, sweep), 0};
    }
};

std::optional<Coupling> curved(const Track& positive, const Track& negative) {
    if (!positive.curved || !negative.curved || kicad_arc_length(positive.a, positive.mid, positive.b) <= 2 ||
        kicad_arc_length(negative.a, negative.mid, negative.b) <= 2) return {};
    const Curve p(positive), n(negative);
    const double distance = length(p.centre - n.centre);
    const double half = std::max(p.radius, n.radius) / 2;
    if (distance >= positive.width || distance > half || std::abs(p.radius - n.radius) > half) return {};
    const double origin = ArcShape(p.a, p.mid, p.b, 0).start_angle();
    const auto first = p.turn(origin), second = n.turn(origin);
    const double start = second.start_angle();
    const double span = std::min(first.end_angle(), second.end_angle()) - start;
    if (span <= 0.001) return {};  // default MinParallelAngle in degrees
    Coupling result;
    const auto pc = p.clip(origin + start, span, result.p);
    const auto nc = n.clip(origin + start, span, result.n);
    if (pc.arc_length() < 1 || nc.arc_length() < 1) return {};
    result.length = std::trunc(nc.arc_length());
    result.gap = std::trunc(std::sqrt(pc.squared_distance(nc)));
    return result;
}

}  // namespace

bool track_hits(const Track& t, Vec at) {
    if (t.curved) {
        const double r = t.width / 2;
        if (kicad_norm(at - t.a) <= r || kicad_norm(at - t.b) <= r) return true;
        return std::abs(std::trunc(kicad_norm(at - t.geom.c)) - t.geom.r) <= r && angle_in(t.geom, at);
    }
    const double r = std::trunc(t.width / 2);
    if (!segment_box(t.a, t.b, r).overlaps(segment_box(at, at, 0))) return false;
    if (!joint_in_reach(t)) return closest_point_segment(at, t.a, t.b).dist <= r;
    return static_cast<double>(kicad_int::squared_distance(point(t.a), point(t.b), point(at))) < (r + 1) * (r + 1);
}

std::optional<Coupling> coupled_tracks(const Track& positive, const Track& negative) {
    if (positive.layer != negative.layer || positive.arc != negative.arc) return {};
    auto result = positive.arc ? curved(positive, negative) : straight(positive, negative);
    if (result) result->gap -= std::trunc((positive.width + negative.width) / 2);
    return result;
}

std::optional<double> uncoupled_length(const Board& board, const std::vector<int>& positive,
                                       const std::vector<int>& negative, double coupled) {
    // KiCad adds each GetLength() to an int. Drop the fraction on each
    // track or arc, before adding the next one. Keep the sums wide here.
    auto total = [&](const std::vector<int>& tracks) {
        double sum = 0;
        for (int i : tracks) sum += track_length(board.tracks[i]);
        return sum;
    };
    const double p = total(positive), n = total(negative);
    constexpr double limit = std::numeric_limits<int>::max();
    if (!(p <= limit && n <= limit && coupled <= limit)) return {};
    return std::max(p, n) - coupled;
}

}  // namespace hd
