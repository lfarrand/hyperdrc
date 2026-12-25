// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "creepage_board.hpp"
#include "kicad_creep.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <string>
#include <utility>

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

}  // namespace

CreepBody creep_body(const Board& b, double max_error, bool kicad_loops, bool physical_grooves) {
    CreepBody body;
    // Join the outline pieces into loops.
    const std::size_t n = b.edges.size();
    std::vector<bool> used(n, false);
    struct Loop {
        std::vector<Run> runs;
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
            loops.push_back({{}, true, e.geom.c, e.geom.r});
            continue;
        }
        Loop l;
        l.runs.push_back(run_of(e, false));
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
        if (!loops[i].circle) fine[i] = chord_loop(loops[i].runs, true);
    auto holds = [&](std::size_t j, Vec p) {
        if (loops[j].circle) return length(p - loops[j].c) < loops[j].r;
        return fine[j].size() >= 3 && inside(fine[j], p);
    };
    std::vector<int> depths(loops.size(), 0);
    for (std::size_t i = 0; i < loops.size(); ++i) {
        const Vec probe = loops[i].circle ? polar(loops[i].c, loops[i].r, 0) : loops[i].runs.front().a;
        int& depth = depths[i];
        for (std::size_t j = 0; j < loops.size(); ++j)
            if (j != i && holds(j, probe)) ++depth;
        const bool outer = depth % 2 == 0;
        if (loops[i].circle) {
            if (outer) {
                Run full;
                full.arc = true;
                full.c = loops[i].c;
                full.r = loops[i].r;
                full.a = full.b = polar(full.c, full.r, 0);
                full.turn = 2 * kPi;
                body.outlines.push_back(chord_loop({full}, true));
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
        if (outer) body.outlines.push_back(std::move(poly));
        else body.holes.push_back({{}, {}, 0, std::move(poly)});
    }
    // Unplated holes go through the board.
    for (const Pad& p : b.pads)
        if (p.attr == PadAttr::NPTH && p.has_hole())
            body.holes.push_back({p.hole.a, p.hole.b, p.hole.radius, {}, creep::kicad::hole_polygon(p.hole.a, p.hole.b, p.hole.radius, max_error), max_error});
    if (physical_grooves && (body.open_pieces || body.outlines.empty()))
        body.groove_unchecked = "the board outline is not closed";
    if (!kicad_loops) return body;
    for (std::size_t i = 0; i < loops.size(); ++i) {
        const Loop& l = loops[i];
        creep::kicad::EdgeLoop k;
        k.outer = depths[i] % 2 == 0;
        k.poly = l.circle ? creep::kicad::cutout_polygon(l.c, l.r, max_error) : kicad_loop(l.runs, max_error);
        // The outer loop round a hole is the one just outside it.
        if (!k.outer)
            for (std::size_t j = 0; j < loops.size(); ++j)
                if (j != i && depths[j] == depths[i] - 1 && holds(j, l.circle ? polar(l.c, l.r, 0) : l.runs.front().a)) k.owner = static_cast<int>(j);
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
