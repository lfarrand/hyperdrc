// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "creepage_board.hpp"
#include "kicad_creep.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <string>
#include <utility>

namespace hd {
namespace {

constexpr double kJoin = 1000;  // nm: outline pieces whose ends are this close join
constexpr double kPi = std::numbers::pi;
constexpr double kTwoPi = 2 * kPi;
constexpr double kCrossTol = 1.0;  // nm: boundary touch/crossing tolerance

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
    Vec a, b;
    Vec c;
    double r = 0, from = 0, turn = 0;
};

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
std::vector<Vec> chord_loop(const std::vector<Run>& runs, bool outer) {
    // Orientation first, from a fine sampling.
    const bool ccw = signed_area(rough_loop(runs)) > 0;
    std::vector<Vec> out;
    for (const Run& r : runs) {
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
    return out;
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
std::vector<Vec> kicad_loop(const std::vector<Run>& runs, double max_error) {
    std::vector<Vec> out{runs.front().a};
    for (const Run& r : runs) {
        if (r.arc) creep::kicad::arc_polyline(r.c, r.r, r.from, r.turn, r.b, max_error, out);
        else out.push_back(r.b);
    }
    if (length(out.back() - out.front()) <= kJoin) out.pop_back();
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

bool poly_crosses_circle(const std::vector<Vec>& poly, Vec c, double r) {
    bool any_near = false, any_out = false;
    for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        if (length(poly[i] - c) >= r - kCrossTol) any_out = true;
        if (closest_point_segment(c, poly[j], poly[i]).dist <= r + kCrossTol) any_near = true;
    }
    return any_near && any_out;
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

// Compute the exact outer boundary loop(s) of a union of overlapping simple polygons.
// Returns false if chaining encounters a degenerate non-manifold case.
bool union_polygons(const std::vector<std::vector<Vec>>& raw_polys, std::vector<std::vector<Vec>>& out) {
    std::vector<std::vector<Vec>> polys;
    polys.reserve(raw_polys.size());
    for (std::vector<Vec> p : raw_polys) {
        if (p.size() < 3) continue;
        if (signed_area(p) < 0) std::reverse(p.begin(), p.end());
        polys.push_back(std::move(p));
    }
    if (polys.empty()) return false;

    struct Seg {
        Vec a, b;
        std::size_t owner;
    };
    std::vector<Seg> segs;
    for (std::size_t pi = 0; pi < polys.size(); ++pi) {
        const auto& p = polys[pi];
        for (std::size_t i = 0; i < p.size(); ++i) {
            Vec a = p[i], b = p[(i + 1) % p.size()];
            if (length(b - a) > kCrossTol) segs.push_back({a, b, pi});
        }
    }

    auto inside_any = [&](Vec pt) {
        for (const auto& p : polys)
            if (inside(p, pt) && boundary_distance(p, pt) > 0.25) return true;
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
        const BBox bi = segment_box(u, v, kCrossTol);
        for (std::size_t j = 0; j < segs.size(); ++j) {
            if (segs[j].owner == segs[i].owner) continue;
            if (!bi.overlaps(segment_box(segs[j].a, segs[j].b, kCrossTol))) continue;
            const Vec a = segs[j].a, b = segs[j].b, e = b - a;
            const double den = cross(d, e);
            if (std::abs(den) > 1e-12 * length(d) * length(e)) {
                const double t = cross(a - u, e) / den, s = cross(a - u, d) / den;
                if (s >= -1e-9 && s <= 1.0 + 1e-9 && t > 1e-9 && t < 1.0 - 1e-9) ts.push_back(t);
            } else {
                for (Vec w : {a, b}) {
                    if (closest_point_segment(w, u, v).dist > kCrossTol) continue;
                    const double t = dot(w - u, d) / dd;
                    if (t > 1e-9 && t < 1.0 - 1e-9) ts.push_back(t);
                }
            }
        }
        std::sort(ts.begin(), ts.end());
        for (std::size_t k = 0; k + 1 < ts.size(); ++k) {
            if (ts[k + 1] - ts[k] < 1e-9) continue;
            const Vec pa = u + d * ts[k], pb = u + d * ts[k + 1];
            const double len = length(pb - pa);
            if (len <= kCrossTol) continue;
            const Vec mid = (pa + pb) * 0.5;
            if (inside_any(mid)) continue;
            // For a CCW polygon, the exterior is to the right of pa -> pb.
            const Vec right{(pb.y - pa.y) / len, -(pb.x - pa.x) / len};
            const double probe_d = std::min(10.0, len * 0.05);
            if (inside_any(mid + right * probe_d)) continue;
            // Deduplicate identical boundary pieces (collinear overlapping edges).
            bool dup = false;
            for (const DirEdge& ex : boundary)
                if (length(ex.a - pa) <= 2.0 && length(ex.b - pb) <= 2.0) {
                    dup = true;
                    break;
                }
            if (!dup) boundary.push_back({pa, pb, std::atan2(pb.y - pa.y, pb.x - pa.x), false});
        }
    }
    if (boundary.size() < 3) return false;

    constexpr double kSnap = 10.0;  // nm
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
            if (lu > 0 && lv > 0 && std::abs(cross(u, v)) <= 1e-7 * lu * lv && dot(u, v) > 0) continue;
            clean.push_back(p);
        }
        if (clean.size() >= 3 && signed_area(clean) > 0) loops.push_back(std::move(clean));
    }
    if (loops.empty()) return false;
    for (auto& l : loops) out.push_back(std::move(l));
    return true;
}
}  // namespace

CreepBody creep_body(const Board& b, double max_error, bool kicad_loops, bool physical_grooves) {
    CreepBody body;
    // Join the outline pieces into loops.
    const std::size_t n = b.edges.size();
    std::vector<bool> used(n, false);
    struct Loop {
        std::vector<Run> runs;
        bool circle = false;
        bool has_arc = false;
        Vec c;
        double r = 0;
    };
    std::vector<Loop> loops;
    for (std::size_t i = 0; i < n; ++i) {
        if (used[i]) continue;
        const EdgeSeg& e = b.edges[i];
        used[i] = true;
        if (e.curved && std::abs(e.geom.sweep) >= 2 * kPi - 1e-9) {
            loops.push_back({{}, true, true, e.geom.c, e.geom.r});
            continue;
        }
        Loop l;
        l.runs.push_back(run_of(e, false));
        l.has_arc = l.runs.back().arc;
        const Vec start = l.runs.front().a;
        bool closed = false;
        while (true) {
            const Vec end = l.runs.back().b;
            if (l.runs.size() > 1 && length(end - start) <= kJoin) {
                closed = true;
                break;
            }
            std::size_t best = n;
            bool rev = false;
            double bd = kJoin;
            for (std::size_t j = 0; j < n; ++j) {
                if (used[j]) continue;
                const EdgeSeg& f = b.edges[j];
                if (f.curved && std::abs(f.geom.sweep) >= 2 * kPi - 1e-9) continue;
                const Vec fa = f.curved ? f.geom.s : f.a, fb = f.curved ? f.geom.e : f.b;
                if (const double d = length(fa - end); d <= bd) {
                    bd = d;
                    best = j;
                    rev = false;
                }
                if (const double d = length(fb - end); d < bd) {
                    bd = d;
                    best = j;
                    rev = true;
                }
            }
            if (best == n) break;
            used[best] = true;
            l.runs.push_back(run_of(b.edges[best], rev));
            l.has_arc = l.has_arc || l.runs.back().arc;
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
            fine[i] = chord_loop(loops[i].runs, true);
            boxes[i] = poly_box(fine[i]);
            areas[i] = std::abs(signed_area(fine[i]));
        }
    }
    auto loop_crosses = [&](std::size_t i, std::size_t j) {
        if (!boxes_touch(boxes[i], boxes[j], kCrossTol)) return false;
        if (loops[i].circle && loops[j].circle) {
            const double d = length(loops[i].c - loops[j].c);
            return d <= loops[i].r + loops[j].r + kCrossTol && d >= std::abs(loops[i].r - loops[j].r) - kCrossTol;
        }
        if (loops[i].circle) return poly_crosses_circle(fine[j], loops[i].c, loops[i].r);
        if (loops[j].circle) return poly_crosses_circle(fine[i], loops[j].c, loops[j].r);
        return polys_cross(fine[i], fine[j]);
    };
    std::vector<std::vector<char>> cross_mat(nl, std::vector<char>(nl, 0));
    for (std::size_t i = 0; i < nl; ++i)
        for (std::size_t j = i + 1; j < nl; ++j)
            if (loop_crosses(i, j)) cross_mat[i][j] = cross_mat[j][i] = 1;

    auto holds = [&](std::size_t j, Vec p) {
        if (loops[j].circle) return length(p - loops[j].c) < loops[j].r;
        return fine[j].size() >= 3 && inside(fine[j], p);
    };
    std::vector<int> depth(nl, 0);
    for (std::size_t i = 0; i < nl; ++i) {
        const Vec probe = loops[i].circle ? polar(loops[i].c, loops[i].r, 0) : loops[i].runs.front().a;
        for (std::size_t j = 0; j < nl; ++j)
            if (j != i && !cross_mat[i][j] && holds(j, probe)) ++depth[i];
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
                if (u != best) is_outer[u] = 0;
        }
    }
    for (std::size_t i = 0; i < nl; ++i)
        if (is_outer[i])
            for (std::size_t j = 0; j < nl; ++j)
                if (!is_outer[j] && depth[j] % 2 == 1 && cross_mat[i][j]) ++body.malformed_outlines;

    for (std::size_t i = 0; i < nl; ++i) {
        const bool outer = is_outer[i] != 0;
        if (loops[i].circle) {
            if (outer) {
                Run full;
                full.arc = true;
                full.c = loops[i].c;
                full.r = loops[i].r;
                full.a = full.b = polar(full.c, full.r, 0);
                full.turn = 2 * kPi;
                body.outlines.push_back(chord_loop({full}, true));
                body.outline_runs.push_back(circle_runs(loops[i].c, loops[i].r));
            } else {
                body.holes.push_back({loops[i].c, loops[i].c, loops[i].r, {}, creep::kicad::cutout_polygon(loops[i].c, loops[i].r, max_error), max_error});
            }
            continue;
        }
        if (physical_grooves && std::any_of(loops[i].runs.begin(), loops[i].runs.end(), [](const Run& r) { return r.arc; })) {
            creep::Obstacle slot;
            if (!outer && round_slot(loops[i].runs, slot)) {
                body.holes.push_back(std::move(slot));
                continue;
            }
            body.groove_unchecked = "the minimum groove width cannot be checked on a curved outline or cutout";
        }
        std::vector<Vec> poly = outer ? fine[i] : chord_loop(loops[i].runs, false);  // fine[i] is still needed for later loops
        if (poly.size() < 3) continue;
        if (outer) {
            body.outlines.push_back(std::move(poly));
            body.outline_runs.push_back(loops[i].has_arc ? cardinal_runs(loops[i].runs) : std::vector<creep::BoundaryRun>{});
        } else {
            creep::Obstacle ob{{}, {}, 0, std::move(poly)};
            if (loops[i].has_arc) ob.runs = cardinal_runs(loops[i].runs);
            body.holes.push_back(std::move(ob));
        }
    }
    // Unplated holes go through the board.
    for (const Pad& p : b.pads)
        if (p.attr == PadAttr::NPTH && p.has_hole())
            body.holes.push_back({p.hole.a, p.hole.b, p.hole.radius, {}, creep::kicad::hole_polygon(p.hole.a, p.hole.b, p.hole.radius, max_error), max_error});
    if (physical_grooves && (body.open_pieces || body.outlines.empty()))
        body.groove_unchecked = "the board outline is not closed";

    // Merge overlapping polygonal cutouts for the physical model so two-sided walls follow the
    // true union boundary.
    std::vector<std::size_t> poly_idx;
    std::vector<BBox> poly_boxes;
    for (std::size_t i = 0; i < body.holes.size(); ++i) {
        const auto& h = body.holes[i];
        if (h.poly.size() >= 3 && h.runs.empty() && h.r == 0) {
            poly_idx.push_back(i);
            poly_boxes.push_back(poly_box(h.poly));
        }
    }
    bool any_poly_overlap = false;
    const std::size_t np = poly_idx.size();
    std::vector<std::vector<char>> pov(np, std::vector<char>(np, 0));
    for (std::size_t i = 0; i < np; ++i)
        for (std::size_t j = i + 1; j < np; ++j)
            if (polys_overlap(body.holes[poly_idx[i]].poly, poly_boxes[i], body.holes[poly_idx[j]].poly, poly_boxes[j])) {
                pov[i][j] = pov[j][i] = 1;
                any_poly_overlap = true;
            }
    if (any_poly_overlap) {
        std::vector<char> merged_src(body.holes.size(), 0);
        std::vector<char> vis(np, 0);
        for (std::size_t i = 0; i < np; ++i) {
            if (vis[i]) continue;
            std::vector<std::size_t> comp{i};
            vis[i] = 1;
            for (std::size_t k = 0; k < comp.size(); ++k) {
                for (std::size_t j = 0; j < np; ++j)
                    if (!vis[j] && pov[comp[k]][j]) {
                        vis[j] = 1;
                        comp.push_back(j);
                    }
            }
            if (comp.size() < 2) continue;
            std::vector<std::vector<Vec>> group;
            for (std::size_t c : comp) group.push_back(body.holes[poly_idx[c]].poly);
            std::vector<std::vector<Vec>> merged;
            if (union_polygons(group, merged)) {
                for (std::size_t c : comp) merged_src[poly_idx[c]] = 1;
                for (auto& mp : merged) body.physical_holes.push_back({{}, {}, 0, std::move(mp)});
            } else {
                ++body.malformed_outlines;
            }
        }
        for (std::size_t i = 0; i < body.holes.size(); ++i)
            if (!merged_src[i]) body.physical_holes.push_back(body.holes[i]);
    }
    if (!kicad_loops) return body;
    for (std::size_t i = 0; i < loops.size(); ++i) {
        const Loop& l = loops[i];
        creep::kicad::EdgeLoop k;
        k.outer = is_outer[i] != 0;
        k.poly = l.circle ? creep::kicad::cutout_polygon(l.c, l.r, max_error) : kicad_loop(l.runs, max_error);
        // The outer loop round a hole is the one just outside it.
        if (!k.outer)
            for (std::size_t j = 0; j < loops.size(); ++j)
                if (j != i && !cross_mat[i][j] && depth[j] == depth[i] - 1 &&
                    holds(j, l.circle ? polar(l.c, l.r, 0) : l.runs.front().a))
                    k.owner = static_cast<int>(j);
        body.kicad_loops.push_back(std::move(k));  // the index is the loop's: an empty polygon holds no point
    }
    for (const Pad& p : b.pads)
        if (p.attr == PadAttr::NPTH && p.has_hole())
            body.kicad_loops.push_back({creep::kicad::hole_polygon(p.hole.a, p.hole.b, p.hole.radius, max_error), false, -1});
    return body;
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
            if ((s.kind.substr(0, 3) == "fp_") != footprints) continue;
            const std::string shape = s.kind.substr(3);
            EdgeItem e;
            if (shape == "circle") {
                e = circle(s.drawn_centre, std::max(1.0, std::round(length(s.drawn_start - s.drawn_centre))));
            } else if (shape == "arc") {
                e = arc(creep::kicad::edge_arc(s.drawn_centre, s.drawn_start, s.drawn_end));
            } else if (shape == "line") {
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

const std::vector<Vec>* outline_around(const CreepBody& body, Vec p) {
    for (const auto& o : body.outlines)
        if (inside(o, p)) return &o;
    return nullptr;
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
