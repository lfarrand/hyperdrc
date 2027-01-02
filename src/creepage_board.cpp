// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "creepage_board.hpp"
#include "kicad_creep.hpp"
#include "kicad_arc.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <limits>
#include <numbers>
#include <string>
#include <utility>

namespace hd {
namespace {

constexpr double kJoin = 1000;  // nm: outline pieces whose ends are this close join
constexpr double kPi = std::numbers::pi;
constexpr double kTwoPi = 2 * kPi;
constexpr double kCrossTol = 1.0;          // nm: boundary touch/crossing tolerance
constexpr double kBezierContactTol = 0.25; // nm: sub-tolerance flatness for Bezier contact checks

Vec polar(Vec c, double r, double a) { return {c.x + r * std::cos(a), c.y + r * std::sin(a)}; }

// The angle step for chords of a circle of radius r that stray at most e from it.
double chord_step(double r, double e) {
    if (r <= e) return kPi / 2;
    return std::min(kPi / 8, 2 * std::acos(1 - e / r));
}

bool inside(const std::vector<Vec>& poly, Vec p) {
    bool in = false;
    for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        const Vec a = poly[i], b = poly[j];
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) in = !in;
    }
    return in;
}

double boundary_distance(const std::vector<Vec>& poly, Vec p) {
    double d = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++)
        d = std::min(d, closest_point_segment(p, poly[j], poly[i]).dist);
    return d;
}

double signed_area(const std::vector<Vec>& p) {
    double s = 0;
    for (std::size_t i = 0, j = p.size() - 1; i < p.size(); j = i++) s += cross(p[j], p[i]);
    return s / 2;
}

// One piece of a loop, as travelled: a straight run, or an arc from angle `from` turning
// `turn` radians (positive counter-clockwise) round `c`.
struct Run {
    bool arc = false;
    bool from_cubic = false;
    Vec a, b;
    Vec c;
    double r = 0, from = 0, turn = 0;
};

struct Cubic {
    Vec a, c1, c2, b;
};

struct ContactPiece {
    enum class Kind : unsigned char { Segment, Arc, Cubic };
    Kind kind = Kind::Segment;
    Vec a, b;
    Arc geom;
    Cubic cubic;
    BBox box;
};

Arc run_arc(const Run& r) {
    Arc a;
    a.c = r.c;
    a.r = r.r;
    if (r.turn >= 0) {
        a.a0 = r.from;
        a.sweep = r.turn;
        a.s = r.a;
        a.e = r.b;
    } else {
        a.a0 = r.from + r.turn;
        a.sweep = -r.turn;
        a.s = r.b;
        a.e = r.a;
    }
    a.mid = polar(a.c, a.r, a.a0 + a.sweep * 0.5);
    return a;
}

BBox merge_box(const BBox& a, const BBox& b) {
    return {std::min(a.minx, b.minx), std::min(a.miny, b.miny), std::max(a.maxx, b.maxx), std::max(a.maxy, b.maxy)};
}

BBox cubic_box(const Cubic& q) {
    return {std::min({q.a.x, q.c1.x, q.c2.x, q.b.x}), std::min({q.a.y, q.c1.y, q.c2.y, q.b.y}),
            std::max({q.a.x, q.c1.x, q.c2.x, q.b.x}), std::max({q.a.y, q.c1.y, q.c2.y, q.b.y})};
}

double box_span(const BBox& b) { return std::max(b.maxx - b.minx, b.maxy - b.miny); }

// By the convex-hull property of cubic Beziers, every point on `q` lies within `tol` of chord `q.a -> q.b`.
bool cubic_flat(const Cubic& q, double tol) {
    return closest_point_segment(q.c1, q.a, q.b).dist <= tol && closest_point_segment(q.c2, q.a, q.b).dist <= tol;
}

std::pair<Cubic, Cubic> split_cubic(const Cubic& q) {
    const Vec ab = (q.a + q.c1) * 0.5, bc = (q.c1 + q.c2) * 0.5, cd = (q.c2 + q.b) * 0.5;
    const Vec abc = (ab + bc) * 0.5, bcd = (bc + cd) * 0.5;
    const Vec mid = (abc + bcd) * 0.5;
    return {{q.a, ab, abc, mid}, {mid, bcd, cd, q.b}};
}

bool inside_runs(const std::vector<creep::BoundaryRun>& runs, Vec p) {
    bool in = false;
    for (const creep::BoundaryRun& r : runs) {
        if ((r.a.y > p.y) == (r.b.y > p.y)) continue;
        double x_int = 0;
        if (!r.arc) {
            x_int = r.a.x + (r.b.x - r.a.x) * (p.y - r.a.y) / (r.b.y - r.a.y);
        } else {
            const double dy = p.y - r.c.y;
            const double dx = std::sqrt(std::max(0.0, r.r * r.r - dy * dy));
            x_int = std::cos(r.from + r.turn * 0.5) >= 0 ? r.c.x + dx : r.c.x - dx;
        }
        if (p.x < x_int) in = !in;
    }
    return in;
}

Run run_of(const EdgeSeg& e, bool reversed) {
    Run r;
    if (e.curved) {
        r.arc = true;
        r.c = e.geom.c;
        r.r = e.geom.r;
        r.a = reversed ? e.geom.e : e.geom.s;
        r.b = reversed ? e.geom.s : e.geom.e;
        r.from = reversed ? e.geom.a0 + e.geom.sweep : e.geom.a0;
        r.turn = reversed ? -e.geom.sweep : e.geom.sweep;
    } else {
        r.a = reversed ? e.b : e.a;
        r.b = reversed ? e.a : e.b;
    }
    return r;
}

// Split arcs at cardinal angles (0, pi/2, pi, 3*pi/2) so each arc run is strictly monotone in
// x and y and spans at most a quarter turn.
std::vector<creep::BoundaryRun> cardinal_runs(const std::vector<Run>& runs) {
    std::vector<creep::BoundaryRun> out;
    constexpr double kQ = kPi / 2;
    for (const Run& r : runs) {
        if (!r.arc) {
            if (length(r.b - r.a) > 1e-6) out.push_back({false, r.a, r.b, {}, 0, 0, 0});
            continue;
        }
        if (!(r.r > 0) || !(std::abs(r.turn) > 1e-12)) continue;
        const double a0 = r.from, a1 = r.from + r.turn;
        std::vector<double> angs{a0};
        if (r.turn > 0) {
            const long long k0 = static_cast<long long>(std::floor(a0 / kQ + 1e-9)) + 1;
            const long long k1 = static_cast<long long>(std::ceil(a1 / kQ - 1e-9)) - 1;
            for (long long k = k0; k <= k1; ++k) angs.push_back(static_cast<double>(k) * kQ);
        } else {
            const long long k0 = static_cast<long long>(std::ceil(a0 / kQ - 1e-9)) - 1;
            const long long k1 = static_cast<long long>(std::floor(a1 / kQ + 1e-9)) + 1;
            for (long long k = k0; k >= k1; --k) angs.push_back(static_cast<double>(k) * kQ);
        }
        angs.push_back(a1);
        for (std::size_t k = 0; k + 1 < angs.size(); ++k) {
            const double t0 = angs[k], t1 = angs[k + 1];
            if (std::abs(t1 - t0) <= 1e-12) continue;
            const Vec pa = k == 0 ? r.a : polar(r.c, r.r, t0);
            const Vec pb = k + 2 == angs.size() ? r.b : polar(r.c, r.r, t1);
            out.push_back({true, pa, pb, r.c, r.r, t0, t1 - t0});
        }
    }
    return out;
}

std::vector<creep::BoundaryRun> circle_runs(Vec c, double r) {
    std::vector<creep::BoundaryRun> out;
    constexpr double kQ = kPi / 2;
    for (int k = 0; k < 4; ++k) {
        const double t0 = k * kQ;
        out.push_back({true, polar(c, r, t0), polar(c, r, t0 + kQ), c, r, t0, kQ});
    }
    return out;
}

// The loop sampled, arcs included (a round board drawn as two arcs has only two corners): for
// its orientation and for telling which loops are inside which.
std::vector<Vec> rough_loop(const std::vector<Run>& runs) {
    std::vector<Vec> rough;
    for (const Run& r : runs) {
        rough.push_back(r.a);
        if (r.arc)
            for (int k = 1; k < 8; ++k) rough.push_back(polar(r.c, r.r, r.from + r.turn * k / 8));
    }
    return rough;
}

// The loop's corners, arcs chorded: outside the circle (corners where tangents meet) when
// `outside`, else on it. The last point is not repeated.
std::vector<Vec> chord_loop(const std::vector<Run>& runs, bool outer, std::vector<bool>& beziers) {
    beziers.clear();
    // Orientation first, from a fine sampling.
    const bool ccw = signed_area(rough_loop(runs)) > 0;
    std::vector<Vec> out;
    for (const Run& r : runs) {
        if (r.from_cubic) {
            beziers.resize(out.size(), false);
            beziers.push_back(true);
        }
        out.push_back(r.a);
        if (!r.arc) continue;
        // The material is left of travel on a counter-clockwise outer loop and right of it on a
        // counter-clockwise cutout. The centre is in the material when the arc turns towards it;
        // then the chords go outside the circle, else on it.
        const bool turns_left = (r.turn > 0) == ccw;  // relative to a counter-clockwise loop
        const bool centre_in_material = outer ? turns_left : !turns_left;
        const double step = chord_step(r.r, kChordError);
        const int n = std::max(1, static_cast<int>(std::ceil(std::abs(r.turn) / step)));
        const double d = r.turn / n;
        if (centre_in_material) {
            const double far = r.r / std::cos(d / 2);
            for (int k = 0; k < n; ++k) out.push_back(polar(r.c, far, r.from + d * (k + 0.5)));
        } else {
            for (int k = 1; k < n; ++k) out.push_back(polar(r.c, r.r, r.from + d * k));
        }
    }
    if (!beziers.empty()) beziers.resize(out.size(), false);
    return out;
}

// KiCad truncates half of an odd drill size. At a physical groove limit that
// would let a path cross a hole of exactly the specified width. Keep both
// half dimensions until the slot ends have been placed.
creep::Obstacle physical_drill(const Pad& p) {
    if (!p.oblong) return {p.at, p.at, p.drill.x / 2, {}};
    const double r = std::min(p.drill.x, p.drill.y) / 2;
    const Vec d{p.drill.x / 2 - r, p.drill.y / 2 - r};
    const double c = kicad_cos(p.angle), s = kicad_sin(p.angle);
    const Vec half{d.x * c + d.y * s, d.y * c - d.x * s};
    return {p.at - half, p.at + half, r, {}};
}

// Do not decide a groove threshold from the chords of a round end. Two
// equal semicircles with tangent sides form the same slot as an oval drill.
bool round_slot(const std::vector<Run>& runs, creep::Obstacle& slot) {
    if (runs.size() != 4) return false;
    const std::size_t i = runs[0].arc ? 0 : 1;
    const Run& a = runs[i];
    const Run& b = runs[i + 2];
    const Run& s1 = runs[(i + 1) % 4];
    const Run& s2 = runs[(i + 3) % 4];
    if (!a.arc || !b.arc || s1.arc || s2.arc) return false;
    const Vec d = b.c - a.c;
    if (length(d) == 0 || a.r <= 0 || std::abs(a.r - b.r) > 1e-3 ||
        std::abs(std::abs(a.turn) - kPi) > 1e-9 || std::abs(a.turn - b.turn) > 1e-9) return false;
    const double r = 0.5 * (a.r + b.r);
    const Vec side = Vec{-d.y, d.x} * (std::copysign(r, a.turn) / length(d));
    if (length(a.a - a.c - side) > 1e-3 || length(a.b - a.c + side) > 1e-3 ||
        length(b.a - b.c + side) > 1e-3 || length(b.b - b.c - side) > 1e-3 ||
        length(s1.a - a.b) > 1e-3 || length(s1.b - b.a) > 1e-3 ||
        length(s2.a - b.b) > 1e-3 || length(s2.b - a.a) > 1e-3) return false;
    slot = {a.c, b.c, r, {}};
    return true;
}

// The loop as KiCad's outline polygon has it (doConvertOutlineToPolygon), arcs chorded.
std::vector<Vec> kicad_loop(const std::vector<Run>& runs, double max_error, double join = kJoin) {
    std::vector<Vec> out{runs.front().a};
    for (const Run& r : runs) {
        if (r.arc) creep::kicad::arc_polyline(r.c, r.r, r.from, r.turn, r.b, max_error, out);
        else out.push_back(r.b);
    }
    if (length(out.back() - out.front()) <= join) out.pop_back();
    return out;
}

BBox poly_box(const std::vector<Vec>& p) {
    constexpr double kInf = std::numeric_limits<double>::infinity();
    BBox b{kInf, kInf, -kInf, -kInf};
    for (Vec v : p) {
        b.minx = std::min(b.minx, v.x);
        b.miny = std::min(b.miny, v.y);
        b.maxx = std::max(b.maxx, v.x);
        b.maxy = std::max(b.maxy, v.y);
    }
    return b;
}

bool boxes_touch(const BBox& a, const BBox& b, double tol) {
    return a.minx <= b.maxx + tol && a.maxx + tol >= b.minx && a.miny <= b.maxy + tol && a.maxy + tol >= b.miny;
}

bool cubic_touches_noncubic(const Cubic& q, const ContactPiece& other, int depth = 0) {
    const BBox qb = cubic_box(q);
    if (!boxes_touch(qb, other.box, kCrossTol)) return false;
    const Vec mid{(qb.minx + qb.maxx) * 0.5, (qb.miny + qb.maxy) * 0.5};
    const double rad = length({qb.maxx - mid.x, qb.maxy - mid.y});
    const double dmid = other.kind == ContactPiece::Kind::Arc ? closest_point_arc(mid, other.geom).dist
                                                              : closest_point_segment(mid, other.a, other.b).dist;
    if (dmid > rad + kCrossTol) return false;
    if (depth >= 18 || cubic_flat(q, kBezierContactTol)) {
        const double tol = kCrossTol + kBezierContactTol;
        return other.kind == ContactPiece::Kind::Arc ? closest_segment_arc(q.a, q.b, other.geom).dist <= tol
                                                     : closest_segments(q.a, q.b, other.a, other.b).dist <= tol;
    }
    const auto [q0, q1] = split_cubic(q);
    return cubic_touches_noncubic(q0, other, depth + 1) || cubic_touches_noncubic(q1, other, depth + 1);
}

bool cubics_touch(const Cubic& x, const Cubic& y, int dx = 0, int dy = 0) {
    const BBox bx = cubic_box(x), by = cubic_box(y);
    if (!boxes_touch(bx, by, kCrossTol)) return false;
    const bool fx = dx >= 18 || cubic_flat(x, kBezierContactTol);
    const bool fy = dy >= 18 || cubic_flat(y, kBezierContactTol);
    if (fx && fy) return closest_segments(x.a, x.b, y.a, y.b).dist <= kCrossTol + 2 * kBezierContactTol;
    if (!fx && (fy || box_span(bx) >= box_span(by))) {
        const auto [x0, x1] = split_cubic(x);
        return cubics_touch(x0, y, dx + 1, dy) || cubics_touch(x1, y, dx + 1, dy);
    }
    const auto [y0, y1] = split_cubic(y);
    return cubics_touch(x, y0, dx, dy + 1) || cubics_touch(x, y1, dx, dy + 1);
}

bool pieces_touch(const ContactPiece& x, const ContactPiece& y) {
    if (!boxes_touch(x.box, y.box, kCrossTol)) return false;
    if (x.kind == ContactPiece::Kind::Cubic && y.kind == ContactPiece::Kind::Cubic) return cubics_touch(x.cubic, y.cubic);
    if (x.kind == ContactPiece::Kind::Cubic) return cubic_touches_noncubic(x.cubic, y);
    if (y.kind == ContactPiece::Kind::Cubic) return cubic_touches_noncubic(y.cubic, x);
    if (x.kind == ContactPiece::Kind::Arc && y.kind == ContactPiece::Kind::Arc) return closest_arcs(x.geom, y.geom).dist <= kCrossTol;
    if (x.kind == ContactPiece::Kind::Arc) return closest_segment_arc(y.a, y.b, x.geom).dist <= kCrossTol;
    if (y.kind == ContactPiece::Kind::Arc) return closest_segment_arc(x.a, x.b, y.geom).dist <= kCrossTol;
    return closest_segments(x.a, x.b, y.a, y.b).dist <= kCrossTol;
}

bool polys_cross(const std::vector<Vec>& a, const std::vector<Vec>& b) {
    for (std::size_t i = 0, pi = a.size() - 1; i < a.size(); pi = i++) {
        const BBox ba = segment_box(a[pi], a[i], kCrossTol);
        for (std::size_t j = 0, pj = b.size() - 1; j < b.size(); pj = j++) {
            const BBox bb = segment_box(b[pj], b[j], kCrossTol);
            if (!ba.overlaps(bb)) continue;
            if (closest_segments(a[pi], a[i], b[pj], b[j]).dist <= kCrossTol) return true;
        }
    }
    return false;
}

bool polys_overlap(const std::vector<Vec>& a, const BBox& ba, const std::vector<Vec>& b, const BBox& bb) {
    if (!boxes_touch(ba, bb, kCrossTol)) return false;
    if (polys_cross(a, b)) return true;
    if (!a.empty() && inside(b, a[0])) return true;
    if (!b.empty() && inside(a, b[0])) return true;
    return false;
}

// The void is to the left of each directed edge. For clipping, include
// the exterior of the board as a clockwise loop. A clockwise result is
// board material, including any island inside the union of the cutouts.
bool union_polygons(std::vector<std::vector<Vec>>& polys, const std::vector<Vec>* outline,
                    std::vector<std::vector<Vec>>& out) {
    const std::size_t exterior = polys.size();
    if (outline) polys.push_back(*outline);
    for (std::size_t i = 0; i < polys.size(); ++i) {
        auto& p = polys[i];
        const double area = signed_area(p);
        if (area == 0) return false;
        if ((area < 0) != (i == exterior)) std::reverse(p.begin(), p.end());
    }
    // Intersections of the same two sides can differ by roundoff. Keep
    // the tolerance below 1 nm even for a long edge next to a narrow gap.
    constexpr double kSnap = 1e-4;

    struct Seg {
        Vec a, b;
        std::size_t owner;
    };
    std::vector<Seg> segs;
    for (std::size_t pi = 0; pi < polys.size(); ++pi) {
        const auto& p = polys[pi];
        for (std::size_t i = 0; i < p.size(); ++i) {
            Vec a = p[i], b = p[(i + 1) % p.size()];
            if (length(b - a) > kSnap) segs.push_back({a, b, pi});
        }
    }

    // After splitting at all intersections the midpoint decides the
    // whole span. Opposite coincident sides are internal to the union.
    // Keep the first copy of coincident sides with the same direction.
    auto hidden = [&](Vec mid, Vec direction, std::size_t owner) {
        for (std::size_t i = 0; i < polys.size(); ++i) {
            if (i == owner) continue;
            const auto& p = polys[i];
            bool shared = false;
            for (std::size_t j = 0, k = p.size() - 1; j < p.size(); k = j++) {
                if (closest_point_segment(mid, p[k], p[j]).dist > kSnap) continue;
                if (i < owner || dot(direction, p[j] - p[k]) < 0) return true;
                shared = true;
            }
            if (!shared && inside(p, mid) != (i == exterior)) return true;
        }
        return false;
    };

    struct DirEdge {
        Vec a, b;
        double ang = 0;
        bool used = false;
    };
    std::vector<DirEdge> boundary;
    for (std::size_t i = 0; i < segs.size(); ++i) {
        const Vec u = segs[i].a, v = segs[i].b, d = v - u;
        const double dd = dot(d, d);
        if (!(dd > 0)) continue;
        std::vector<double> ts{0.0, 1.0};
        const BBox bi = segment_box(u, v, kSnap);
        for (std::size_t j = 0; j < segs.size(); ++j) {
            if (segs[j].owner == segs[i].owner) continue;
            if (!bi.overlaps(segment_box(segs[j].a, segs[j].b, kSnap))) continue;
            const Vec a = segs[j].a, b = segs[j].b, e = b - a;
            const double den = cross(d, e);
            if (std::abs(den) > 1e-12 * length(d) * length(e)) {
                const double t = cross(a - u, e) / den, s = cross(a - u, d) / den;
                if (s >= 0 && s <= 1 && t > 0 && t < 1) ts.push_back(t);
            } else {
                for (Vec w : {a, b}) {
                    if (closest_point_segment(w, u, v).dist > kSnap) continue;
                    const double t = dot(w - u, d) / dd;
                    if (t > 0 && t < 1) ts.push_back(t);
                }
            }
        }
        std::sort(ts.begin(), ts.end());
        for (std::size_t k = 0; k + 1 < ts.size(); ++k) {
            const Vec pa = u + d * ts[k], pb = u + d * ts[k + 1];
            if (length(pb - pa) <= kSnap || hidden((pa + pb) * 0.5, d, segs[i].owner)) continue;
            boundary.push_back({pa, pb, std::atan2(d.y, d.x), false});
        }
    }
    if (boundary.size() < 3) return false;

    std::vector<std::vector<Vec>> loops;
    for (std::size_t start = 0; start < boundary.size(); ++start) {
        if (boundary[start].used) continue;
        std::vector<Vec> ring;
        std::size_t cur = start;
        const Vec origin = boundary[start].a;
        bool closed = false;
        for (std::size_t step = 0; step <= boundary.size(); ++step) {
            boundary[cur].used = true;
            ring.push_back(boundary[cur].a);
            const Vec end = boundary[cur].b;
            if (length(end - origin) <= kSnap && ring.size() >= 3) {
                closed = true;
                break;
            }
            // Pick the outgoing edge at `end` with the sharpest right turn (keeps outermost loop).
            std::size_t best = boundary.size();
            double best_turn = std::numeric_limits<double>::infinity();
            const double back_ang = boundary[cur].ang + kPi;
            for (std::size_t j = 0; j < boundary.size(); ++j) {
                if (boundary[j].used || length(boundary[j].a - end) > kSnap) continue;
                double turn = boundary[j].ang - back_ang;
                turn -= kTwoPi * std::floor(turn / kTwoPi);
                if (turn < 1e-12) turn += kTwoPi;
                if (turn < best_turn) {
                    best_turn = turn;
                    best = j;
                }
            }
            if (best == boundary.size()) break;
            cur = best;
        }
        if (!closed) return false;
        // Remove collinear interior points along merged straight edges.
        std::vector<Vec> clean;
        for (std::size_t i = 0; i < ring.size(); ++i) {
            const Vec prev = ring[(i + ring.size() - 1) % ring.size()];
            const Vec p = ring[i];
            const Vec next = ring[(i + 1) % ring.size()];
            const Vec u = p - prev, v = next - p;
            const double lu = length(u), lv = length(v);
            if (lu > 0 && lv > 0 && std::abs(cross(u, v)) <= kSnap * (lu + lv) && dot(u, v) > 0) continue;
            clean.push_back(p);
        }
        if (clean.size() < 3 || signed_area(clean) == 0) return false;
        loops.push_back(std::move(clean));
    }
    if (loops.empty()) return false;
    for (auto& l : loops) out.push_back(std::move(l));
    return true;
}
}  // namespace

void CreepBody::add_outline(std::vector<Vec> poly, std::size_t depth, std::vector<bool> beziers,
                            std::vector<creep::BoundaryRun> runs) {
    outlines.push_back(std::move(poly));
    outline_depth.push_back(depth);
    outline_beziers.push_back(std::move(beziers));
    outline_runs.push_back(std::move(runs));
    holes.emplace(holes.end() - 1);
}

CreepBody creep_body(const Board& b, double max_error, BodyOptions options) {
    const auto [kicad_loops, physical_grooves, silk] = options;
    CreepBody body;
    // BOARD::GetOutlinesChainingEpsilon joins gaps up to 10 um. Keep
    // footprint cutouts when another contour has a gap in this range.
    const double join = silk ? 10000 : kJoin;
    // Join the outline pieces into loops.
    const std::size_t n = b.edges.size();
    std::vector<bool> used(n, false);
    for (std::size_t i = 0; i < n; ++i) used[i] = b.edges[i].margin_layer >= 0;
    struct Loop {
        std::vector<Run> runs;
        std::vector<bool> beziers;
        std::vector<Cubic> cubics;
        bool circle = false;
        bool has_arc = false;
        bool off_semicircle = false;
        Vec c;
        double r = 0;
    };
    std::vector<Loop> loops;
    for (std::size_t i = 0; i < n; ++i) {
        if (used[i]) continue;
        const EdgeSeg& e = b.edges[i];
        used[i] = true;
        if (e.curved && std::abs(e.geom.sweep) >= 2 * kPi - 1e-9) {
            // A legacy arc can have its start at the centre. It encloses no material.
            if (!(e.geom.r > 0)) {
                ++body.open_pieces;
                continue;
            }
            loops.push_back({{}, {}, {}, true, true, false, e.geom.c, e.geom.r});
            continue;
        }
        Loop l;
        auto append = [&](const EdgeSeg& edge, bool reverse) {
            if (!edge.controls) {
                l.runs.push_back(run_of(edge, reverse));
                l.has_arc = l.has_arc || edge.curved;
                l.off_semicircle = l.off_semicircle || edge.off_semicircle;
                return;
            }
            l.cubics.push_back({edge.a, edge.controls->first, edge.controls->second, edge.b});
            // A chord can hide a change of width below the project tolerance.
            // A cubic stays on its chord if both controls are on the segment.
            if (physical_grooves) {
                const Vec d = edge.b - edge.a;
                auto on_chord = [&](Vec p) {
                    const Vec v = p - edge.a;
                    // As in kicad_straight_arc, keep the product error for long edges.
                    const double w = v.y * d.x;
                    const double det = std::fma(v.x, d.y, -w) + std::fma(-v.y, d.x, w);
                    return det == 0 && dot(v, p - edge.b) <= 0;
                };
                if (!on_chord(edge.controls->first) || !on_chord(edge.controls->second))
                    body.groove_unchecked = "the minimum groove width cannot be checked on a Bezier curve";
            }
            auto pts = bezier_points(edge.a, edge.controls->first, edge.controls->second, edge.b, max_error);
            if (reverse) std::reverse(pts.begin(), pts.end());
            for (std::size_t k = 1; k < pts.size(); ++k) l.runs.push_back({false, true, pts[k - 1], pts[k], {}});
        };
        append(e, false);
        const Vec start = l.runs.front().a;
        int item = e.item;  // the graphic at the loop's end
        bool closed = false;
        while (true) {
            const Vec end = l.runs.back().b;
            const double gap = length(end - start);
            // KiCad processes a closed graphic whole. A tiny rectangle
            // can come within the silk join tolerance after only two sides.
            bool more_sides = false;
            if (silk && l.runs.size() > 1 && gap > 0 && gap <= join) {
                for (std::size_t j = i + 1; j < n; ++j)
                    if (!used[j] && b.edges[j].item == item) {
                        more_sides = true;
                        break;
                    }
            }
            if (l.runs.size() > 1 && gap <= join && !more_sides) {
                if (gap > kJoin) body.wide_join = true;
                closed = true;
                break;
            }
            std::size_t best = n;
            bool rev = false;
            // A piece of the same graphic goes before all others: a rectangle or a polygon is a
            // loop of its own, also where another graphic has a corner at the same point.
            double bd = 2 * join + 1;
            for (std::size_t j = 0; j < n; ++j) {
                if (used[j]) continue;
                const EdgeSeg& f = b.edges[j];
                if (f.curved && std::abs(f.geom.sweep) >= 2 * kPi - 1e-9) continue;
                const Vec fa = f.curved ? f.geom.s : f.a, fb = f.curved ? f.geom.e : f.b;
                const double after = f.item == item ? 0 : join + 1;
                if (const double d = length(fa - end); d <= join && d + after <= bd) {
                    bd = d + after;
                    best = j;
                    rev = false;
                }
                if (const double d = length(fb - end); d < join && d + after < bd) {
                    bd = d + after;
                    best = j;
                    rev = true;
                }
            }
            if (best == n) break;
            used[best] = true;
            item = b.edges[best].item;
            const auto next = l.runs.size();
            append(b.edges[best], rev);
            if (silk && next < l.runs.size() && length(l.runs[next].a - end) > kJoin) body.wide_join = true;
        }
        if (closed && l.runs.size() >= 2) loops.push_back(std::move(l));
        else body.open_pieces += static_cast<int>(l.runs.size());
    }
    // A loop inside an odd number of non-crossing loops is a cutout. Counting only non-crossing
    // containers prevents overlapping cutouts from misclassifying each other as outer outlines
    // when one cutout's probe point lies inside another cutout.
    const std::size_t nl = loops.size();
    std::vector<std::vector<Vec>> fine(nl);
    std::vector<BBox> boxes(nl);
    std::vector<double> areas(nl, 0.0);
    for (std::size_t i = 0; i < nl; ++i) {
        if (loops[i].circle) {
            boxes[i] = {loops[i].c.x - loops[i].r, loops[i].c.y - loops[i].r, loops[i].c.x + loops[i].r, loops[i].c.y + loops[i].r};
            areas[i] = kPi * loops[i].r * loops[i].r;
        } else {
            fine[i] = chord_loop(loops[i].runs, true, loops[i].beziers);
            areas[i] = std::abs(signed_area(fine[i]));
            constexpr double kInf = std::numeric_limits<double>::infinity();
            BBox box{kInf, kInf, -kInf, -kInf};
            for (const Run& r : loops[i].runs) {
                if (r.from_cubic) continue;
                box = merge_box(box, r.arc ? arc_box(run_arc(r), 0) : segment_box(r.a, r.b, 0));
            }
            for (const Cubic& q : loops[i].cubics) box = merge_box(box, cubic_box(q));
            boxes[i] = box;
        }
    }
    // Build exact contact primitives lazily, only for loops whose bounding boxes touch another loop.
    std::vector<std::vector<ContactPiece>> pieces(nl);
    std::vector<char> have_pieces(nl, 0);
    auto loop_pieces = [&](std::size_t i) -> const std::vector<ContactPiece>& {
        if (have_pieces[i]) return pieces[i];
        have_pieces[i] = 1;
        auto& out = pieces[i];
        if (loops[i].circle) {
            out.push_back({ContactPiece::Kind::Arc, {}, {}, full_circle(loops[i].c, loops[i].r), {}, boxes[i]});
            return out;
        }
        for (const Run& r : loops[i].runs) {
            if (r.from_cubic) continue;
            if (r.arc) {
                const Arc g = run_arc(r);
                out.push_back({ContactPiece::Kind::Arc, {}, {}, g, {}, arc_box(g, 0)});
            } else {
                out.push_back({ContactPiece::Kind::Segment, r.a, r.b, {}, {}, segment_box(r.a, r.b, 0)});
            }
        }
        for (const Cubic& q : loops[i].cubics)
            out.push_back({ContactPiece::Kind::Cubic, {}, {}, {}, q, cubic_box(q)});
        return out;
    };
    auto loop_crosses = [&](std::size_t i, std::size_t j) {
        if (!boxes_touch(boxes[i], boxes[j], kCrossTol)) return false;
        if (loops[i].circle && loops[j].circle) {
            const double d = length(loops[i].c - loops[j].c);
            return d <= loops[i].r + loops[j].r + kCrossTol && d >= std::abs(loops[i].r - loops[j].r) - kCrossTol;
        }
        const auto& pa = loop_pieces(i);
        const auto& pb = loop_pieces(j);
        for (const ContactPiece& a : pa)
            for (const ContactPiece& b : pb)
                if (pieces_touch(a, b)) return true;
        return false;
    };
    std::vector<std::vector<char>> cross_mat(nl, std::vector<char>(nl, 0));
    for (std::size_t i = 0; i < nl; ++i)
        for (std::size_t j = i + 1; j < nl; ++j)
            if (loop_crosses(i, j)) cross_mat[i][j] = cross_mat[j][i] = 1;

    std::vector<std::vector<creep::BoundaryRun>> arc_runs(nl);
    std::vector<char> have_arc_runs(nl, 0);
    auto holds = [&](std::size_t j, Vec p) {
        if (loops[j].circle) return length(p - loops[j].c) < loops[j].r;
        if (loops[j].has_arc) {
            if (!have_arc_runs[j]) {
                have_arc_runs[j] = 1;
                arc_runs[j] = cardinal_runs(loops[j].runs);
            }
            return inside_runs(arc_runs[j], p);
        }
        return fine[j].size() >= 3 && inside(fine[j], p);
    };
    auto probe = [&](std::size_t i) {
        return loops[i].circle ? polar(loops[i].c, loops[i].r, 0) : loops[i].runs.front().a;
    };
    std::vector<std::size_t> depth(nl, 0);
    std::vector<std::size_t> parent(nl, nl);
    for (std::size_t i = 0; i < nl; ++i) {
        const Vec point = probe(i);
        for (std::size_t j = 0; j < nl; ++j)
            if (j != i && !cross_mat[i][j] && holds(j, point)) ++depth[i];
    }
    std::vector<char> is_outer(nl, 0);
    for (std::size_t i = 0; i < nl; ++i) is_outer[i] = (depth[i] % 2 == 0) ? 1 : 0;

    // Even-depth loops that cross or touch each other (for example, a cutout intersecting or
    // tangent to the outer board outline) form a malformed outline. Keep the largest loop as
    // the outer outline, treat smaller crossing loops as cutout obstacles so the physical model
    // cannot cut across a notch void, and flag `malformed_outlines` so the run fails closed.
    std::vector<char> seen_comp(nl, 0);
    for (std::size_t i = 0; i < nl; ++i) {
        if (!is_outer[i] || seen_comp[i]) continue;
        std::vector<std::size_t> comp{i};
        seen_comp[i] = 1;
        for (std::size_t k = 0; k < comp.size(); ++k) {
            const std::size_t u = comp[k];
            for (std::size_t v = 0; v < nl; ++v)
                if (is_outer[v] && !seen_comp[v] && cross_mat[u][v]) {
                    seen_comp[v] = 1;
                    comp.push_back(v);
                }
        }
        if (comp.size() > 1) {
            body.malformed_outlines += static_cast<int>(comp.size() - 1);
            std::size_t best = comp[0];
            for (std::size_t u : comp)
                if (areas[u] > areas[best] || (areas[u] == areas[best] && u < best)) best = u;
            for (std::size_t u : comp)
                if (u != best) {
                    is_outer[u] = 0;
                    parent[u] = best;
                }
        }
    }
    for (std::size_t i = 0; i < nl; ++i)
        if (is_outer[i])
            for (std::size_t j = 0; j < nl; ++j)
                if (!is_outer[j] && depth[j] % 2 == 1 && cross_mat[i][j]) ++body.malformed_outlines;

    // Collect the material first. A cutout can precede its parent in the file.
    std::vector<std::size_t> outline_loop;
    for (std::size_t i = 0; i < nl; ++i) {
        if (!is_outer[i]) continue;
        Loop& l = loops[i];
        if (silk && (l.circle || l.has_arc)) {
            fine[i] = l.circle ? creep::kicad::cutout_polygon(l.c, l.r, max_error) : kicad_loop(l.runs, max_error, join);
        } else if (l.circle) {
            Run full;
            full.arc = true;
            full.c = l.c;
            full.r = l.r;
            full.a = full.b = probe(i);
            full.turn = 2 * kPi;
            fine[i] = chord_loop({full}, true, l.beziers);
        } else if (physical_grooves && l.has_arc) {
            body.groove_unchecked = "the minimum groove width cannot be checked on a curved outline or cutout";
        }
        if (fine[i].size() < 3) continue;
        outline_loop.push_back(i);
        std::vector<creep::BoundaryRun> runs;
        if (l.circle) runs = circle_runs(l.c, l.r);
        else if (l.has_arc) runs = cardinal_runs(l.runs);
        body.add_outline(std::move(fine[i]), depth[i], std::move(l.beziers), std::move(runs));
    }
    for (std::size_t i = 0; i < nl; ++i) {
        if (is_outer[i]) continue;
        Loop& l = loops[i];
        // A chord on a nested island can cover the probe. Only its direct
        // parent can own a cutout. A crossing loop already has a parent.
        std::size_t owner = body.outlines.size();
        for (std::size_t k = 0; k < outline_loop.size(); ++k) {
            const auto j = outline_loop[k];
            if (parent[i] == j || (body.outline_depth[k] + 1 == depth[i] && !cross_mat[i][j] &&
                                   inside(body.outlines[k], probe(i)))) {
                parent[i] = j;
                owner = k;
                break;
            }
        }
        auto& holes = body.holes[owner];
        if (l.circle) {
            holes.push_back({l.c, l.c, l.r, {}, creep::kicad::cutout_polygon(l.c, l.r, max_error), max_error});
            continue;
        }
        if (physical_grooves && l.has_arc) {
            creep::Obstacle slot;
            if (!l.off_semicircle && round_slot(l.runs, slot)) {
                holes.push_back(std::move(slot));
                continue;
            }
            body.groove_unchecked = "the minimum groove width cannot be checked on a curved outline or cutout";
        }
        // The edge provider searches the nearest point on BOARD::GetBoardPolygonOutlines.
        // A chord can be farther than the hit tolerance from the original arc.
        auto poly = silk && l.has_arc ? kicad_loop(l.runs, max_error, join) : chord_loop(l.runs, false, l.beziers);
        if (poly.size() < 3) continue;
        creep::Obstacle ob{{}, {}, 0, std::move(poly)};
        ob.beziers = std::move(l.beziers);
        if (l.has_arc) ob.runs = cardinal_runs(l.runs);
        holes.push_back(std::move(ob));
    }
    auto drill_owner = [&](const Pad& p) {
        return body.outlines.size() == 1 ? std::size_t{0} : outline_around(body, p.hole.a);
    };
    for (const Pad& p : b.pads) {
        if (p.attr != PadAttr::NPTH || !p.has_hole()) continue;
        auto& holes = body.holes[drill_owner(p)];
        if (physical_grooves)
            holes.push_back(physical_drill(p));
        else
            holes.push_back({p.hole.a, p.hole.b, p.hole.radius, {}, creep::kicad::hole_polygon(p.hole.a, p.hole.b, p.hole.radius, max_error), max_error});
    }
    if (physical_grooves && (body.open_pieces || body.outlines.empty()))
        body.groove_unchecked = "the board outline is not closed";

    if (!kicad_loops) return body;
    for (std::size_t i = 0; i < loops.size(); ++i) {
        const Loop& l = loops[i];
        creep::kicad::EdgeLoop k;
        k.outer = is_outer[i] != 0;
        k.poly = l.circle ? creep::kicad::cutout_polygon(l.c, l.r, max_error) : kicad_loop(l.runs, max_error);
        if (parent[i] < nl) k.owner = static_cast<int>(parent[i]);
        body.kicad_loops.push_back(std::move(k));
    }
    // KiCad subtracts unplated drills from the whole panel for the groove graph.
    for (const Pad& p : b.pads)
        if (p.attr == PadAttr::NPTH && p.has_hole())
            body.kicad_loops.push_back({creep::kicad::hole_polygon(p.hole.a, p.hole.b, p.hole.radius, max_error), false, -1});
    return body;
}

static std::size_t merge_cutouts(CreepBody& body, std::size_t owner, bool clip) {
    auto& obstacles = body.holes[owner];
    std::vector<std::size_t> poly_idx;
    std::vector<BBox> poly_boxes;
    for (std::size_t i = 0; i < obstacles.size(); ++i) {
        const auto& h = obstacles[i];
        if (h.poly.size() >= 3 && h.runs.empty() && h.r == 0) {
            poly_idx.push_back(i);
            poly_boxes.push_back(poly_box(h.poly));
        }
    }
    // A malformed outline still makes the check incomplete. Clip the
    // physical walls to the board when the outer loop has straight sides.
    const std::size_t np = poly_idx.size();
    std::size_t unchecked = 0;
    std::vector<bool> seen(np), replaced(obstacles.size());
    std::vector<creep::Obstacle> holes;
    std::vector<std::vector<Vec>> islands;
    for (std::size_t i = 0; i < np; ++i) {
        if (seen[i]) continue;
        std::vector<std::size_t> component{i};
        seen[i] = true;
        // Include every polygon in the difference when clipping the board.
        for (std::size_t k = 0; k < component.size(); ++k) {
            const std::size_t u = component[k];
            for (std::size_t j = i + 1; j < np; ++j) {
                if (seen[j]) continue;
                if (!clip && !polys_overlap(obstacles[poly_idx[u]].poly, poly_boxes[u],
                                            obstacles[poly_idx[j]].poly, poly_boxes[j])) continue;
                seen[j] = true;
                component.push_back(j);
            }
        }
        if (component.size() < 2 && !clip) continue;
        std::vector<std::vector<Vec>> group, merged;
        for (std::size_t c : component) group.push_back(obstacles[poly_idx[c]].poly);
        if (!union_polygons(group, clip ? &body.outlines.front() : nullptr, merged)) {
            ++unchecked;
            continue;
        }
        if (clip && std::none_of(merged.begin(), merged.end(), [](const auto& p) { return signed_area(p) < 0; })) {
            ++unchecked;
            continue;
        }
        for (std::size_t c : component) replaced[poly_idx[c]] = true;
        for (auto& poly : merged) {
            if (signed_area(poly) < 0) islands.push_back(std::move(poly));
            else holes.push_back({{}, {}, 0, std::move(poly)});
        }
    }
    if (holes.empty() && islands.empty()) return unchecked;
    for (std::size_t i = 0; i < obstacles.size(); ++i)
        if (!replaced[i]) holes.push_back(std::move(obstacles[i]));
    obstacles.clear();
    if (islands.empty()) {
        obstacles = std::move(holes);
        return unchecked;
    }
    // Process the largest region first. If clipping split the board, the
    // largest part replaces its outline. The other regions get their own walls.
    std::stable_sort(islands.begin(), islands.end(), [](const auto& a, const auto& b) {
        return signed_area(a) > signed_area(b);
    });
    if (clip) {
        body.outlines[owner] = std::move(islands.back());
        body.outline_beziers[owner].clear();
        islands.pop_back();
    }
    const auto first = body.outlines.size();
    const std::size_t depth = owner < first ? body.outline_depth[owner] : 0;
    // Adding an outline moves the last (unbounded) list. Do not use the
    // obstacles reference after this point.
    for (auto it = islands.rbegin(); it != islands.rend(); ++it) {
        auto level = depth + 2;
        for (std::size_t k = first; k < body.outlines.size(); ++k)
            if (inside(body.outlines[k], it->front())) level = body.outline_depth[k] + 2;
        body.add_outline(std::move(*it), level);
    }
    // Only new islands can take a hole from this owner. Other outlines
    // already have their direct children, even at sub-chord distances.
    for (auto& hole : holes) {
        const Vec p = hole.poly.empty() ? hole.a : hole.poly.front();
        std::size_t target = owner < first ? owner : body.outlines.size();
        for (std::size_t k = first; k < body.outlines.size(); ++k)
            if (inside(body.outlines[k], p)) target = k;
        body.holes[target].push_back(std::move(hole));
    }
    return unchecked;
}

std::size_t merge_physical_cutouts(CreepBody& body) {
    const auto count = body.outlines.size();
    const bool clip = body.malformed_outlines && count == 1 && body.outline_runs.front().empty();
    std::size_t unchecked = 0;
    for (std::size_t i = 0; i < count; ++i) unchecked += merge_cutouts(body, i, clip);
    return unchecked + merge_cutouts(body, body.outlines.size(), false);
}

creep::kicad::GrooveBoard groove_board(const Board& b, CreepBody& body, double max_error, double width, double max_weight) {
    using creep::kicad::EdgeItem;
    creep::kicad::GrooveBoard g;
    g.loops = std::move(body.kicad_loops);
    g.max_error = max_error;
    g.width = width;
    g.max_weight = max_weight;
    auto whole = [](Vec v) { return Vec{std::round(v.x), std::round(v.y)}; };
    auto circle = [](Vec c, double r) {
        EdgeItem e;
        e.kind = EdgeItem::Kind::Circle;
        e.circle = {c, r};
        return e;
    };
    auto arc = [](const creep::KicadArc& a) {
        EdgeItem e;
        e.kind = EdgeItem::Kind::Arc;
        e.arc = a;
        return e;
    };
    auto side = [](std::pair<Vec, Vec> s) {
        EdgeItem e;
        e.points = {s.first, s.second};
        e.sides = {s};
        return e;
    };
    for (const bool footprints : {false, true})
        for (std::size_t i = 0, end; i < b.edges.size(); i = end) {
            const EdgeSeg& s = b.edges[i];
            for (end = i + 1; end < b.edges.size() && b.edges[end].item == s.item;) ++end;
            if (s.margin_layer >= 0 || (s.kind.substr(0, 3) == "fp_") != footprints) continue;
            const std::string shape = s.kind.substr(3);
            EdgeItem e;
            // TransformEdgeToCreepShapes and the crossing test ignore Beziers.
            // Their chords still bound the board in g.loops.
            if (s.controls) continue;
            if (shape == "circle") {
                e = circle(s.drawn_centre, std::max(1.0, std::round(length(s.drawn_start - s.drawn_centre))));
            } else if (shape == "arc" && s.curved) {
                e = arc(creep::kicad::edge_arc(s.drawn_centre, s.drawn_start, s.drawn_end));
            } else if (shape == "line" || shape == "arc") {  // SetArcOrSegment
                e = side({whole(s.a), whole(s.b)});
            } else {
                e.kind = EdgeItem::Kind::Polygon;
                for (std::size_t k = i; k < end; ++k) e.points.push_back(whole(b.edges[k].a));
                const std::size_t n = e.points.size();
                // KiCad goes round a rectangle the other way, and starts a polygon with its last side.
                for (std::size_t k = 0; k < n; ++k)
                    e.sides.push_back(shape == "rect" ? std::pair{e.points[(n - k) % n], e.points[n - k - 1]} : std::pair{e.points[(k + n - 1) % n], e.points[k]});
            }
            e.width = s.width;
            g.items.push_back(std::move(e));
        }
    for (const Pad& p : b.pads) {
        if (p.attr != PadAttr::NPTH || !p.has_hole()) continue;
        const Vec from = whole(p.hole.a), to = whole(p.hole.b);
        const double r = std::trunc(p.hole.radius);
        const std::size_t first = g.items.size();
        if (from.x == to.x && from.y == to.y) {
            g.items.push_back(circle(from, r));
        } else {
            const auto w = creep::kicad::slot_wall(from, to, r);
            for (EdgeItem& e : std::array{side(w.side1), side(w.side2), arc(w.end_a), arc(w.end_b)}) g.items.push_back(std::move(e));
        }
        for (std::size_t i = first; i < g.items.size(); ++i) g.items[i].width = 100000;  // PCB_SHAPE's default line, 0.1 mm
    }
    return g;
}

std::size_t outline_around(const CreepBody& body, Vec p) {
    const std::size_t count = body.outlines.size();
    std::size_t best = count;
    for (std::size_t i = 0; i < count; ++i) {
        if (best != count && body.outline_depth[i] <= body.outline_depth[best]) continue;
        const auto& o = body.outlines[i];
        if (inside(o, p) || (body.outline_depth[i] > 0 && boundary_distance(o, p) <= 1e-3)) best = i;
    }
    return best;
}

creep::Piece kicad_arc_piece(const Board& b, ItemRef ref, const CoreShape& s) {
    if (ref.kind == ItemKind::Track) {
        const Track& t = b.tracks[static_cast<std::size_t>(ref.index)];
        if (t.arc) return creep::kicad::arc_piece(s.arc, s.r, t.a, t.mid, t.b);
    }
    const Arc& a = s.arc;
    const Vec mid = s.mid ? *s.mid : polar(a.c, a.r, a.a0 + a.sweep / 2);
    return creep::kicad::arc_piece(a, s.r, s.mid ? s.a : a.s, mid, s.mid ? s.b : a.e);
}

void add_pieces(const CoreShape& s, int face, std::vector<creep::Piece>& out) {
    if (s.poly) {
        for (const auto& ring : s.poly->rings()) {
            if (ring.size() < 3) continue;
            creep::Piece p;
            p.poly = ring;
            p.face = face;
            out.push_back(p);
            if (s.r > 0)
                for (std::size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) out.push_back({ring[j], ring[i], s.r, {}, face});
        }
        return;
    }
    if (!s.curved) {
        out.push_back({s.a, s.b, s.r, {}, face});
        return;
    }
    const Arc& a = s.arc;
    const double step = chord_step(a.r, kChordError);
    const int n = std::max(1, static_cast<int>(std::ceil(a.sweep / step)));
    const double d = a.sweep / n, sag = a.r * (1 - std::cos(d / 2));
    Vec prev = polar(a.c, a.r, a.a0);
    for (int k = 1; k <= n; ++k) {
        const Vec next = polar(a.c, a.r, a.a0 + d * k);
        out.push_back({prev, next, s.r + sag, {}, face});
        prev = next;
    }
}

}  // namespace hd
