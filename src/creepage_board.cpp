// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "creepage_board.hpp"
#include "kicad_creep.hpp"
#include "kicad_arc.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace hd {
namespace {

constexpr double kJoin = 1000;  // nm: outline pieces whose ends are this close join
constexpr double kPi = std::numbers::pi;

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
    bool bezier = false;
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
        if (r.bezier) {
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

}  // namespace

CreepBody creep_body(const Board& b, double max_error) {
    CreepBody body;
    // Join the outline pieces into loops.
    const std::size_t n = b.edges.size();
    std::vector<bool> used(n, false);
    struct Loop {
        std::vector<Run> runs;
        std::vector<bool> beziers;
        bool circle = false;
        Vec c;
        double r = 0;
    };
    std::vector<Loop> loops;
    for (std::size_t i = 0; i < n; ++i) {
        if (used[i]) continue;
        const EdgeSeg& e = b.edges[i];
        used[i] = true;
        if (e.curved && std::abs(e.geom.sweep) >= 2 * kPi - 1e-9) {
            loops.push_back({{}, {}, true, e.geom.c, e.geom.r});
            continue;
        }
        Loop l;
        auto append = [&](const EdgeSeg& edge, bool reverse) {
            if (!edge.controls) {
                l.runs.push_back(run_of(edge, reverse));
                return;
            }
            auto pts = bezier_points(edge.a, edge.controls->first, edge.controls->second, edge.b, max_error);
            if (reverse) std::reverse(pts.begin(), pts.end());
            for (std::size_t k = 1; k < pts.size(); ++k) l.runs.push_back({false, pts[k - 1], pts[k], {}, 0, 0, 0, true});
        };
        append(e, false);
        const Vec start = l.runs.front().a;
        int item = e.item;  // the graphic at the loop's end
        bool closed = false;
        while (true) {
            const Vec end = l.runs.back().b;
            if (l.runs.size() > 1 && length(end - start) <= kJoin) {
                closed = true;
                break;
            }
            std::size_t best = n;
            bool rev = false;
            // A piece of the same graphic goes before all others: a rectangle or a polygon is a
            // loop of its own, also where another graphic has a corner at the same point.
            double bd = 2 * kJoin + 1;
            for (std::size_t j = 0; j < n; ++j) {
                if (used[j]) continue;
                const EdgeSeg& f = b.edges[j];
                if (f.curved && std::abs(f.geom.sweep) >= 2 * kPi - 1e-9) continue;
                const Vec fa = f.curved ? f.geom.s : f.a, fb = f.curved ? f.geom.e : f.b;
                const double after = f.item == item ? 0 : kJoin + 1;
                if (const double d = length(fa - end); d <= kJoin && d + after <= bd) {
                    bd = d + after;
                    best = j;
                    rev = false;
                }
                if (const double d = length(fb - end); d < kJoin && d + after < bd) {
                    bd = d + after;
                    best = j;
                    rev = true;
                }
            }
            if (best == n) break;
            used[best] = true;
            item = b.edges[best].item;
            append(b.edges[best], rev);
        }
        if (closed && l.runs.size() >= 2) loops.push_back(std::move(l));
        else body.open_pieces += static_cast<int>(l.runs.size());
    }
    // A loop inside another (an odd number of others) is a cutout. Told by one point of the
    // loop against the others as they are: a circle exactly, a loop with arcs through chords
    // no further than kChordError outside it (a coarse polygon would put a small cutout near a
    // curved edge outside the board).
    std::vector<std::vector<Vec>> fine(loops.size());
    for (std::size_t i = 0; i < loops.size(); ++i)
        if (!loops[i].circle) fine[i] = chord_loop(loops[i].runs, true, loops[i].beziers);
    auto holds = [&](std::size_t j, Vec p) {
        if (loops[j].circle) return length(p - loops[j].c) < loops[j].r;
        return fine[j].size() >= 3 && inside(fine[j], p);
    };
    // Probe a point on the boundary. The centre of a round cutout can be on an island.
    auto probe = [&](std::size_t i) {
        return loops[i].circle ? polar(loops[i].c, loops[i].r, 0) : loops[i].runs.front().a;
    };
    std::vector<std::size_t> depth(loops.size());
    for (std::size_t i = 0; i < loops.size(); ++i) {
        const Vec p = probe(i);
        for (std::size_t j = 0; j < loops.size(); ++j)
            if (j != i && holds(j, p)) ++depth[i];
    }
    // Collect all material regions before assigning their children, in any file order.
    for (std::size_t i = 0; i < loops.size(); ++i) {
        if (depth[i] % 2 != 0) continue;
        if (loops[i].circle) {
            Run full;
            full.arc = true;
            full.c = loops[i].c;
            full.r = loops[i].r;
            full.a = full.b = probe(i);
            full.turn = 2 * kPi;
            fine[i] = chord_loop({full}, true, loops[i].beziers);
        }
        if (fine[i].size() < 3) continue;
        body.outlines.push_back(std::move(fine[i]));
        body.outline_beziers.push_back(std::move(loops[i].beziers));
        body.outline_depth.push_back(depth[i]);
    }
    body.holes.resize(body.outlines.size() + 1);
    for (std::size_t i = 0; i < loops.size(); ++i) {
        if (depth[i] % 2 == 0) continue;
        // The outer chords of a nested island can extend over the probe.
        // Only an outline one level above this cutout can own it.
        const Vec p = probe(i);
        std::size_t owner = body.outlines.size();
        for (std::size_t k = 0; k < body.outlines.size(); ++k) {
            if (body.outline_depth[k] + 1 == depth[i] && inside(body.outlines[k], p)) {
                owner = k;
                break;
            }
        }
        auto& holes = body.holes[owner];
        if (loops[i].circle) {
            holes.push_back({loops[i].c, loops[i].c, loops[i].r, {}, creep::kicad::cutout_polygon(loops[i].c, loops[i].r, max_error), max_error});
        } else {
            auto poly = chord_loop(loops[i].runs, false, loops[i].beziers);
            if (poly.size() < 3) continue;
            holes.push_back({{}, {}, 0, std::move(poly)});
            holes.back().beziers = std::move(loops[i].beziers);
        }
    }
    auto holes_at = [&](Vec p) -> auto& {
        return body.holes[body.outlines.size() == 1 ? 0 : outline_around(body, p)];
    };
    for (const Pad& p : b.pads)
        if (p.attr == PadAttr::NPTH && p.has_hole())
            holes_at(p.hole.a).push_back({p.hole.a, p.hole.b, p.hole.radius, {}, creep::kicad::hole_polygon(p.hole.a, p.hole.b, p.hole.radius, max_error), max_error});
    return body;
}

std::size_t outline_around(const CreepBody& body, Vec p) {
    const std::size_t count = body.outlines.size();
    std::size_t best = count;
    for (std::size_t i = 0; i < count; ++i)
        if ((best == count || body.outline_depth[i] > body.outline_depth[best]) && inside(body.outlines[i], p)) best = i;
    return best;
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
