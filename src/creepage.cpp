// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/creepage.hpp"

#include "creepage_reference.hpp"
#include "kicad_creep.hpp"
#include "poly_index.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <numbers>
#include <optional>
#include <queue>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace hd::creep {
namespace {

// Lengths are nm held as doubles; a point closer than this to an obstacle's boundary is on it.
constexpr double kTol = 1e-3;
constexpr double kTwoPi = 2 * std::numbers::pi;
constexpr double kInf = std::numeric_limits<double>::infinity();

Vec unit(Vec v) {
    const double l = length(v);
    return l > 0 ? v * (1 / l) : Vec{1, 0};
}
Vec dir(double a) { return {std::cos(a), std::sin(a)}; }
double angle_of(Vec v) {
    double a = std::atan2(v.y, v.x);
    return a < 0 ? a + kTwoPi : a;
}

double polygon_signed_area(const std::vector<Vec>& poly) {
    double s = 0;
    for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) s += cross(poly[j], poly[i]);
    return s * 0.5;
}

Arc run_arc(const BoundaryRun& r) {
    if (r.turn >= 0) {
        double a0 = std::fmod(r.from, kTwoPi);
        if (a0 < 0) a0 += kTwoPi;
        return Arc{r.c, r.r, a0, r.turn, r.a, r.b};
    }
    double a0 = std::fmod(r.from + r.turn, kTwoPi);
    if (a0 < 0) a0 += kTwoPi;
    return Arc{r.c, r.r, a0, -r.turn, r.b, r.a};
}

double runs_signed_area(const std::vector<BoundaryRun>& runs) {
    double s = 0;
    for (const BoundaryRun& r : runs) {
        s += cross(r.a, r.b) * 0.5;
        if (r.arc && r.r > 0) s += 0.5 * r.r * r.r * (r.turn - std::sin(r.turn));
    }
    return s;
}

bool inside_runs(const std::vector<BoundaryRun>& runs, Vec p) {
    bool in = false;
    for (const BoundaryRun& r : runs) {
        if ((r.a.y > p.y) == (r.b.y > p.y)) continue;
        if (!r.arc) {
            if (p.x < (r.b.x - r.a.x) * (p.y - r.a.y) / (r.b.y - r.a.y) + r.a.x) in = !in;
        } else {
            // Each arc run is split at cardinal angles so it is y-monotone and lies on one
            // side of its centre x = r.c.x.
            const Vec mid = r.c + dir(r.from + r.turn * 0.5) * r.r;
            const double dy = p.y - r.c.y;
            const double dx = std::sqrt(std::max(0.0, r.r * r.r - dy * dy));
            const double ix = mid.x >= r.c.x ? r.c.x + dx : r.c.x - dx;
            if (p.x < ix) in = !in;
        }
    }
    return in;
}

double runs_boundary_distance(const std::vector<BoundaryRun>& runs, Vec p) {
    double d = kInf;
    for (const BoundaryRun& r : runs)
        d = std::min(d, r.arc ? closest_point_arc(p, run_arc(r)).dist : closest_point_segment(p, r.a, r.b).dist);
    return d;
}

bool angle_in_ccw(double a, double a0, double sweep, double tol = 1e-9) {
    double d = a - a0;
    d -= kTwoPi * std::floor(d / kTwoPi);
    return d <= sweep + tol || d >= kTwoPi - tol;
}
// Parameters t in (0, 1) where segment u-v meets segment a-b (touching included).
void meet_params(Vec u, Vec v, Vec a, Vec b, std::vector<double>& ts) {
    const Vec d = v - u, e = b - a;
    const double den = cross(d, e);
    if (std::abs(den) > 1e-12 * length(d) * length(e)) {
        const double t = cross(a - u, e) / den, s = cross(a - u, d) / den;
        if (s >= -1e-12 && s <= 1 + 1e-12 && t > 0 && t < 1) ts.push_back(t);
        return;
    }
    // Parallel: the ends of a-b projected onto u-v, if on its line.
    const double dd = dot(d, d);
    if (dd == 0) return;
    for (Vec w : {a, b}) {
        if (closest_point_segment(w, u, v).dist > kTol) continue;
        const double t = dot(w - u, d) / dd;
        if (t > 0 && t < 1) ts.push_back(t);
    }
}

void meet_run_params(Vec u, Vec v, const BoundaryRun& r, std::vector<double>& ts) {
    if (!r.arc) {
        meet_params(u, v, r.a, r.b, ts);
        return;
    }
    const Arc a = run_arc(r);
    const Vec d = v - u, m = u - a.c;
    const double qa = dot(d, d), qb = 2 * dot(m, d), qc = dot(m, m) - a.r * a.r;
    const double disc = qb * qb - 4 * qa * qc;
    if (!(qa > 0) || disc < 0) return;
    const double sd = std::sqrt(disc);
    for (double sgn : {-1.0, 1.0}) {
        const double t = (-qb + sgn * sd) / (2 * qa);
        if (t > 0 && t < 1 && angle_in_ccw(angle_of(u + d * t - a.c), a.a0, a.sweep, 1e-7)) ts.push_back(t);
    }
}

// Parameters u in (0, 1) along CCW arc `arc` where segment p-q crosses it.
void arc_meet_segment(const Arc& arc, Vec p, Vec q, std::vector<double>& ts) {
    if (!(arc.sweep > 0)) return;
    const Vec d = q - p, m = p - arc.c;
    const double qa = dot(d, d), qb = 2 * dot(m, d), qc = dot(m, m) - arc.r * arc.r;
    const double disc = qb * qb - 4 * qa * qc;
    if (!(qa > 0) || disc < 0) return;
    const double sd = std::sqrt(disc);
    for (double sgn : {-1.0, 1.0}) {
        const double t = (-qb + sgn * sd) / (2 * qa);
        if (t < -1e-9 || t > 1 + 1e-9) continue;
        const Vec pt = p + d * std::clamp(t, 0.0, 1.0);
        double turn = angle_of(pt - arc.c) - arc.a0;
        turn -= kTwoPi * std::floor(turn / kTwoPi);
        if (turn > 1e-9 && turn < arc.sweep - 1e-9) ts.push_back(turn / arc.sweep);
    }
}

void arc_meet_run(const Arc& arc, const BoundaryRun& r, std::vector<double>& ts) {
    if (!r.arc) {
        arc_meet_segment(arc, r.a, r.b, ts);
        return;
    }
    const Arc b = run_arc(r);
    const Vec delta = b.c - arc.c;
    const double d = length(delta);
    if (!(d > 1e-9) || d > arc.r + b.r + kTol || d < std::abs(arc.r - b.r) - kTol) return;
    const double x = (d * d + arc.r * arc.r - b.r * b.r) / (2 * d);
    const double h2 = std::max(0.0, arc.r * arc.r - x * x);
    const double h = std::sqrt(h2);
    const Vec u = delta * (1.0 / d), n{-u.y, u.x};
    for (double sgn : {-1.0, 1.0}) {
        const Vec pt = arc.c + u * x + n * (h * sgn);
        if (!angle_in_ccw(angle_of(pt - b.c), b.a0, b.sweep, 1e-7)) continue;
        double turn = angle_of(pt - arc.c) - arc.a0;
        turn -= kTwoPi * std::floor(turn / kTwoPi);
        if (turn > 1e-9 && turn < arc.sweep - 1e-9) ts.push_back(turn / arc.sweep);
    }
}

// Do segments u-v and p-q meet (cross, touch or overlap)? KiCad's model has its own test
// (kicad::crosses_track).
bool segments_meet(Vec u, Vec v, Vec p, Vec q) {
    return closest_segments(u, v, p, q).dist <= 0.5;
}

// The minimum of f over [lo, hi] by golden-section search (exact for a convex f), with its
// argument. Deterministic. Arguments are arclengths in nm. The stop is far finer than any
// length needs, because the legs to the point found are then tested against obstacles at
// kTol: 1e-4 to 1e-2 lose paths that touch a corner (49 to 50 of 2,690 fuzz inputs differ).
constexpr double kArgTol = 1e-6;
template <class F>
double golden_min(F&& f, double lo, double hi, double& arg, double tol = kArgTol) {
    double best = f(lo);
    arg = lo;
    if (!(hi - lo > tol)) return best;
    if (const double v = f(hi); v < best) {
        best = v;
        arg = hi;
    }
    constexpr double g = 0.6180339887498949;
    double a = lo, b = hi, c = b - g * (b - a), d = a + g * (b - a), fc = f(c), fd = f(d);
    for (int it = 0; it < 200 && b - a > tol; ++it) {
        if (fc <= fd) {
            b = d;
            d = c;
            fd = fc;
            c = b - g * (b - a);
            fc = f(c);
        } else {
            a = c;
            c = d;
            fc = fd;
            d = a + g * (b - a);
            fd = f(d);
        }
    }
    const double m = (a + b) / 2, fm = f(m);
    if (fm < best) {
        best = fm;
        arg = m;
    }
    return best;
}

// The minimum of f(s1, s2) over a box, for a jointly convex f, by nested golden-section searches
// over the whole box. (A search from the best point of a coarse grid is not enough: across a
// thin board the valley where the two points are opposite each other falls between grid points.)
template <class F>
double convex_min(F&& f, double lo1, double hi1, double lo2, double hi2, double& s1, double& s2, double tol = kArgTol) {
    golden_min(
        [&](double a) {
            double arg;
            return golden_min([&](double b) { return f(a, b); }, lo2, hi2, arg, tol);
        },
        lo1, hi1, s1, tol);
    golden_min([&](double b) { return f(s1, b); }, lo2, hi2, s2, tol);
    return f(s1, s2);
}

// A conductor on its faces as capsules: (a, b, r) cores, plus its filled polygons.
struct Core {
    Vec a, b;
    double r = 0;
    bool circle = false;  // for KiCad's model: a circle, not a segment of no length
    int piece = -1;       // index into the conductor's pieces
    bool has_parent_box = false;
    BBox parent_box{};
};

struct ArcRef {
    int piece = -1;
    const Piece* p = nullptr;
};

struct Group {
    std::vector<Core> cores[2];
    std::vector<const std::vector<Vec>*> polys[2];  // any point inside is on the conductor
    std::vector<ArcRef> arcs[2];                    // KiCad's arc tracks, reached KiCad's way
    bool on(int f) const { return !cores[f].empty() || !polys[f].empty() || !arcs[f].empty(); }
};

// How far x is from a KiCad arc track's copper (0 on it).
double arc_distance(const KicadArc& a, Vec x) {
    const double dc = length(x - a.c);
    double d = std::min(length(x - a.p0), length(x - a.p1));
    if (kicad::angle_in_arc(a, x) < a.end) d = std::min(d, std::abs(dc - a.r));
    return std::max(0.0, d - a.width / 2);
}

Group make_group(const std::vector<Piece>& pieces) {
    Group g;
    for (std::size_t idx = 0; idx < pieces.size(); ++idx) {
        const Piece& p = pieces[idx];
        const int pi = static_cast<int>(idx);
        if (p.face != 0 && p.face != 1) throw std::invalid_argument("creepage: a piece's face must be 0 (front) or 1 (back)");
        const auto f = static_cast<std::size_t>(p.face);
        if (p.kicad_arc) {
            g.arcs[f].push_back({pi, &p});
        } else if (p.poly.size() >= 3) {
            for (std::size_t i = 0, j = p.poly.size() - 1; i < p.poly.size(); j = i++)
                g.cores[f].push_back({p.poly[j], p.poly[i], 0, false, pi, p.has_parent_box, p.parent_box});
            g.polys[f].push_back(&p.poly);
        } else if (p.poly.empty()) {
            g.cores[f].push_back({p.a, p.b, p.r, !p.stroke && p.a.x == p.b.x && p.a.y == p.b.y, pi, p.has_parent_box, p.parent_box});
        }
    }
    return g;
}

// A box (empty: infinitely far from everything).
struct Box {
    double x0 = kInf, y0 = kInf, x1 = -kInf, y1 = -kInf;
    void add(Vec p, double r) {
        x0 = std::min(x0, p.x - r);
        y0 = std::min(y0, p.y - r);
        x1 = std::max(x1, p.x + r);
        y1 = std::max(y1, p.y + r);
    }
    double gap(const Box& o) const {
        const double dx = std::max({0.0, o.x0 - x1, x0 - o.x1}), dy = std::max({0.0, o.y0 - y1, y0 - o.y1});
        return std::hypot(dx, dy);
    }
};

// A wall: a closed loop in the plane (the board edge, a cutout, a hole or slot) as straight
// pieces and arcs, by arclength.
struct WallPiece {
    bool arc = false;
    bool cw = false;   // arc walked clockwise (from a0 + sweep down to a0)
    Vec a, e;          // straight: start and direction
    Arc circle;        // arc: centre, radius, start angle, sweep (CCW)
    double len = 0;    // arclength
    double start = 0;  // arclength of its start along the loop
    bool centre_in_board = false;
    double offset(double angle) const {
        double turn = angle - circle.a0;
        turn -= kTwoPi * std::floor(turn / kTwoPi);
        return (cw ? circle.sweep - turn : turn) * circle.r;
    }
    Vec board{};       // straight: the unit normal to the board's side, zero if not known
    Vec at(double s) const {
        return arc ? circle.c + dir(cw ? circle.a0 + circle.sweep - s / circle.r : circle.a0 + s / circle.r) * circle.r : a + e * s;
    }
    // A lower bound of the distance from point p to the piece.
    double distance(Vec p) const {
        return arc ? closest_point_arc(p, circle).dist : closest_point_segment(p, a, a + e * len).dist;
    }
    double distance(Vec p, Vec q) const {
        return arc ? closest_segment_arc(p, q, circle).dist : closest_segments(p, q, a, a + e * len).dist;
    }
};

Box piece_box(const WallPiece& w) {
    Box b;
    if (w.arc) {
        const BBox a = arc_box(w.circle, 0);
        b.add({a.minx, a.miny}, 0);
        b.add({a.maxx, a.maxy}, 0);
    } else {
        b.add(w.a, 0);
        b.add(w.a + w.e * w.len, 0);
    }
    return b;
}

struct Loop {
    std::vector<WallPiece> pieces;
    double perimeter = 0;
};

void add_straight(Loop& l, Vec a, Vec b) {
    WallPiece p;
    p.a = a;
    p.e = unit(b - a);
    p.len = length(b - a);
    p.start = l.perimeter;
    l.perimeter += p.len;
    l.pieces.push_back(p);
}

// A counter-clockwise arc from angle a0, split into quarter turns at most.
void add_arc(Loop& l, Vec c, double r, double a0, double sweep) {
    const int n = std::max(1, static_cast<int>(std::ceil(sweep / (std::numbers::pi / 2) - 1e-9)));
    for (int k = 0; k < n; ++k) {
        WallPiece p;
        p.arc = true;
        const double s0 = a0 + sweep * k / n, sw = sweep / n;
        p.circle = Arc{c, r, s0, sw, c + dir(s0) * r, c + dir(s0 + sw) * r};
        p.len = r * sw;
        p.start = l.perimeter;
        l.perimeter += p.len;
        l.pieces.push_back(p);
    }
}

// `hole`: the board is outside the polygon, not inside. The board's side of an edge is looked up
// near its ends and its middle, and left unknown where these differ (edges that cross).
Loop polygon_loop(const std::vector<Vec>& poly, bool hole) {
    Loop l;
    const PolyIndex index(poly);
    for (std::size_t i = 0; i < poly.size(); ++i) {
        add_straight(l, poly[i], poly[(i + 1) % poly.size()]);
        WallPiece& w = l.pieces.back();
        const Vec n{-w.e.y, w.e.x};
        const double off = std::min(10.0, w.len / 100);
        int left = 0, right = 0;
        for (double t : {0.05, 0.5, 0.95}) {
            left += index.inside(w.at(w.len * t) + n * off) != hole;
            right += index.inside(w.at(w.len * t) - n * off) != hole;
        }
        if (left == 3 && right == 0) w.board = n;
        if (left == 0 && right == 3) w.board = n * -1;
    }
    return l;
}

Loop runs_loop(const std::vector<BoundaryRun>& runs, bool hole) {
    const bool board_left = (runs_signed_area(runs) > 0) != hole;
    Loop l;
    for (const BoundaryRun& r : runs) {
        if (!r.arc) {
            if (length(r.b - r.a) <= 1e-6) continue;
            add_straight(l, r.a, r.b);
            WallPiece& w = l.pieces.back();
            w.board = Vec{-w.e.y, w.e.x} * (board_left ? 1 : -1);
            continue;
        }
        if (!(r.r > 0) || !(std::abs(r.turn) > 1e-12)) continue;
        WallPiece p;
        p.arc = true;
        p.cw = r.turn < 0;
        p.centre_in_board = board_left != p.cw;
        p.circle = run_arc(r);
        p.len = r.r * std::abs(r.turn);
        p.start = l.perimeter;
        l.perimeter += p.len;
        l.pieces.push_back(p);
    }
    return l;
}

Loop capsule_loop(const Obstacle& o) {
    Loop l;
    if (o.a.x == o.b.x && o.a.y == o.b.y) {
        add_arc(l, o.a, o.r, 0, kTwoPi);
        return l;
    }
    // Counter-clockwise: one side, round b's end, the other side, round a's end.
    const Vec u = unit(o.b - o.a), n{-u.y, u.x};
    add_straight(l, o.a - n * o.r, o.b - n * o.r);
    l.pieces.back().board = n * -1;
    add_arc(l, o.b, o.r, angle_of(n * -1), std::numbers::pi);
    add_straight(l, o.b + n * o.r, o.a + n * o.r);
    l.pieces.back().board = n;
    add_arc(l, o.a, o.r, angle_of(n), std::numbers::pi);
    return l;
}

struct Node {
    Vec at;
    int face = -1;     // -1 for a conductor's node (on both faces when it is)
    int circle = -1;   // the circle atom it lies on, or -1
    double angle = 0;  // on that circle
};

struct Edge {
    int to;
    double cost;
    int first, count;  // its steps in steps_, as walked from the edge's origin
    int from_piece = -1, to_piece = -1;  // KiCad's model: exact piece indices at conductor endpoints
};

// The surface's barriers, outline edges and obstacles on a grid, so a straight step is tested
// only against those whose box (grown by more than any tolerance a test uses) meets its own.
// Each item is found once per query, in no particular order: clear() only asks whether any
// blocks, and sorts the crossings it collects.
class BodyIndex {
public:
    enum Kind : std::uint8_t { kBarrier, kOutlineEdge, kOutlineRun, kObstacleEdge, kObstacleRun, kRound, kObstacle };
    struct Item {
        Kind kind;
        std::uint32_t a, b;  // barrier / edge index / obstacle, and the edge/run within an obstacle
    };

    BodyIndex(const Surface& s, double limit) {
        std::vector<Box>& boxes = boxes_;
        std::vector<std::tuple<Vec, Vec, double>> shape;  // a segment and its reach; no reach: by box
        auto add = [&](Kind k, std::uint32_t a, std::uint32_t b, Vec p, Vec q, double r) {
            Box bx;
            bx.add(p, r);
            bx.add(q, r);
            items_.push_back({k, a, b});
            boxes.push_back(bx);
            shape.emplace_back(p, q, r);
        };
        auto add_run = [&](Kind k, std::uint32_t o, std::uint32_t i, const BoundaryRun& r, double reach) {
            if (!r.arc) {
                add(k, o, i, r.a, r.b, reach);
                return;
            }
            const BBox ab = arc_box(run_arc(r), reach);
            Box bx{ab.minx, ab.miny, ab.maxx, ab.maxy};
            items_.push_back({k, o, i});
            boxes.push_back(bx);
            shape.emplace_back(Vec{}, Vec{}, -1.0);
        };
        constexpr double kReach = 1;  // > every tolerance a test uses (0.5 for barriers, kTol)
        for (std::size_t i = 0; i < s.barriers.size(); ++i)
            add(kBarrier, static_cast<std::uint32_t>(i), 0, s.barriers[i].first, s.barriers[i].second, kReach);
        auto edges = [&](Kind k, std::uint32_t o, const std::vector<Vec>& poly) {
            for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++)
                add(k, o, static_cast<std::uint32_t>(i), poly[j], poly[i], kReach);
        };
        if (!s.kicad && !s.outline_runs.empty()) {
            for (std::size_t i = 0; i < s.outline_runs.size(); ++i)
                add_run(kOutlineRun, 0, static_cast<std::uint32_t>(i), s.outline_runs[i], kReach);
        } else if (s.outline.size() >= 3) {
            edges(kOutlineEdge, 0, s.outline);
        }
        for (std::size_t o = 0; o < s.obstacles.size(); ++o) {
            const Obstacle& ob = s.obstacles[o];
            const auto oi = static_cast<std::uint32_t>(o);
            if (!s.kicad && !ob.runs.empty()) {
                Box bx;
                for (std::size_t i = 0; i < ob.runs.size(); ++i) {
                    const BoundaryRun& r = ob.runs[i];
                    add_run(kObstacleRun, oi, static_cast<std::uint32_t>(i), r, kReach);
                    if (r.arc) {
                        const BBox ab = arc_box(run_arc(r), kReach);
                        bx.add({ab.minx, ab.miny}, 0);
                        bx.add({ab.maxx, ab.maxy}, 0);
                    } else {
                        bx.add(r.a, kReach);
                        bx.add(r.b, kReach);
                    }
                }
                items_.push_back({kObstacle, oi, 0});
                boxes.push_back(bx);
                shape.emplace_back(Vec{}, Vec{}, -1.0);
            } else if (ob.poly.size() >= 3) {
                edges(kObstacleEdge, oi, ob.poly);
                Box bx;
                for (Vec v : ob.poly) bx.add(v, kReach);
                items_.push_back({kObstacle, oi, 0});
                boxes.push_back(bx);
                shape.emplace_back(Vec{}, Vec{}, -1.0);
            } else if (ob.poly.empty() && ob.r > 0) {
                add(kRound, oi, 0, ob.a, ob.b, ob.r + kReach + ob.kicad_error);
            }
        }
        // On small surfaces a single probe can walk hundreds of cells to
        // find a handful of edges. Test their boxes directly instead.
        if (items_.empty() || (!s.kicad && items_.size() <= 16)) return;
        seen_.assign(items_.size(), 0);
        double x0 = kInf, y0 = kInf, x1 = -kInf, y1 = -kInf;
        for (const Box& b : boxes) {
            x0 = std::min(x0, b.x0);
            y0 = std::min(y0, b.y0);
            x1 = std::max(x1, b.x1);
            y1 = std::max(y1, b.y1);
        }
        // Fine cells, walked along a step rather than over its box, so a long step sees only
        // the items near its line.
        (void)limit;
        const double extent = std::max({x1 - x0, y1 - y0, 1.0});
        cell_ = std::max(extent / 512, 1.0);
        x0_ = x0;
        y0_ = y0;
        nx_ = static_cast<std::size_t>((x1 - x0) / cell_) + 1;
        ny_ = static_cast<std::size_t>((y1 - y0) / cell_) + 1;
        cells_.assign(nx_ * ny_, {});
        for (std::size_t i = 0; i < items_.size(); ++i) {
            const auto add_to = [&](std::size_t k) { cells_[k].push_back(static_cast<std::uint32_t>(i)); };
            const auto& [p, q, r] = shape[i];
            if (r < 0) cells(boxes[i].x0, boxes[i].y0, boxes[i].x1, boxes[i].y1, add_to);
            else along(p, q, r, add_to);
        }
    }

    // Every item whose box meets the box of u-v.
    template <class F>
    void near(Vec u, Vec v, F&& fn) const {
        if (items_.empty()) return;
        const double x0 = std::min(u.x, v.x), y0 = std::min(u.y, v.y), x1 = std::max(u.x, v.x), y1 = std::max(u.y, v.y);
        auto overlaps = [&](const Box& b) { return b.x0 <= x1 && b.x1 >= x0 && b.y0 <= y1 && b.y1 >= y0; };
        if (cells_.empty()) {
            for (std::size_t i = 0; i < items_.size(); ++i)
                if (overlaps(boxes_[i])) fn(items_[i]);
            return;
        }
        if (++epoch_ == 0) {  // wrapped: forget every mark
            std::fill(seen_.begin(), seen_.end(), 0);
            epoch_ = 1;
        }
        along(u, v, 1, [&](std::size_t k) {
            for (std::uint32_t i : cells_[k]) {
                if (seen_[i] == epoch_) continue;
                seen_[i] = epoch_;
                if (overlaps(boxes_[i])) hits_.push_back(i);
            }
        });
        std::vector<std::uint32_t> hits;
        hits.swap(hits_);
        for (std::uint32_t i : hits) fn(items_[i]);
        hits.clear();
        hits_.swap(hits);
    }

private:
    // Every cell within r of segment u-v (and a few more), each once: column by column, the
    // rows the segment spans across the column's width grown by r.
    template <class F>
    void along(Vec u, Vec v, double r, F&& fn) const {
        if (u.x > v.x) std::swap(u, v);
        auto ix = [&](double x) { return static_cast<std::size_t>(std::clamp((x - x0_) / cell_, 0.0, static_cast<double>(nx_ - 1))); };
        auto iy = [&](double y) { return static_cast<std::size_t>(std::clamp((y - y0_) / cell_, 0.0, static_cast<double>(ny_ - 1))); };
        const double dx = v.x - u.x;
        auto y_at = [&](double x) { return dx > 0 ? u.y + (v.y - u.y) * std::clamp((x - u.x) / dx, 0.0, 1.0) : u.y; };
        for (std::size_t c = ix(u.x - r), ce = ix(v.x + r); c <= ce; ++c) {
            const double cx0 = x0_ + cell_ * static_cast<double>(c), cx1 = cx0 + cell_;
            // The segment's rows over [cx0 - r, cx1 + r] (clamped to it, so its ends count).
            const double ya = y_at(cx0 - r), yb = y_at(cx1 + r);
            const double lo = std::min({ya, yb, dx > 0 ? kInf : std::min(u.y, v.y)}) - r - 1, hi = std::max({ya, yb, dx > 0 ? -kInf : std::max(u.y, v.y)}) + r + 1;
            for (std::size_t y = iy(lo), ye = iy(hi); y <= ye; ++y) fn(y * nx_ + c);
        }
    }

    template <class F>
    void cells(double x0, double y0, double x1, double y1, F&& fn) const {
        auto ix = [&](double x) { return static_cast<std::size_t>(std::clamp((x - x0_) / cell_, 0.0, static_cast<double>(nx_ - 1))); };
        auto iy = [&](double y) { return static_cast<std::size_t>(std::clamp((y - y0_) / cell_, 0.0, static_cast<double>(ny_ - 1))); };
        for (std::size_t y = iy(y0); y <= iy(y1); ++y)
            for (std::size_t x = ix(x0); x <= ix(x1); ++x) fn(y * nx_ + x);
    }

    std::vector<Item> items_;
    std::vector<Box> boxes_;  // each item's, grown
    double cell_ = 1, x0_ = 0, y0_ = 0;
    std::size_t nx_ = 1, ny_ = 1;
    std::vector<std::vector<std::uint32_t>> cells_;
    mutable std::vector<std::uint32_t> seen_, hits_;
    mutable std::uint32_t epoch_ = 0;
};

// Change the region available on each face only. Keep the original loops for
// travel between faces. A link is insulating, so every step still costs its
// full length. In particular, a link is neither copper nor a new vertical wall.
struct Grooves {
    Surface face;
    std::vector<Vec> bends;
    bool unchecked = false;

    static bool parallel(Vec a, Vec b) {
        const double l = length(a) * length(b);
        return l > 0 && std::abs(cross(a, b)) <= 1e-9 * l;
    }

    static bool perpendicular(Vec a, Vec b) {
        const double l = length(a) * length(b);
        return l > 0 && std::abs(dot(a, b)) <= 1e-9 * l;
    }

    // IEC 60664-1 bridges a V-groove only when the included angle is less than 80 degrees.
    bool is_vee(Vec a, Vec b) {
        static const double kCos80 = std::cos(80.0 * std::numbers::pi / 180.0);
        const double scale = length(a) * length(b);
        const double difference = dot(a, b) - kCos80 * scale;
        // Allow for rounding of the products and lengths. A wider tolerance
        // can hide a real angle below 80 degrees even at integer coordinates.
        if (std::abs(difference) > 4 * std::numeric_limits<double>::epsilon() * scale)
            return difference > 0;
        // The tangent of 80 degrees is irrational. Integer vectors cannot
        // make that exact angle, so an unresolved comparison is incomplete.
        auto integral = [](Vec v) { return std::trunc(v.x) == v.x && std::trunc(v.y) == v.y; };
        if (integral(a) && integral(b)) unchecked = true;
        return false;
    }

    // The link across a V removes as much of its contour as possible. For
    // distances a and b along the sides and included angle t, its square is
    // (a+b)^2 sin^2(t/2) + (a-b)^2 cos^2(t/2). Thus a = b unless the shorter
    // side ends first. In that case intersect the other side with a circle
    // of radius X about that end.
    void vee(std::vector<Vec>& out, Vec left, Vec tip, Vec right, double x) {
        const double l = length(left - tip), r = length(right - tip);
        const Vec u = unit(left - tip), v = unit(right - tip);
        if (l > 0 && r > 0 && !is_vee(left - tip, right - tip)) {
            out.push_back(tip);
            return;
        }
        const double span = length(u - v);
        if (span == 0 || l == 0 || r == 0) {
            unchecked = true;
            out.push_back(tip);
            return;
        }
        if (length(right - left) <= x) return;
        double a = x / span, b = a;
        const double s = std::min(l, r);
        if (a > s) {
            const double h = cross(u, v) * s;
            const double far = s * dot(u, v) + std::sqrt(std::max(0.0, x * x - h * h));
            a = l < r ? l : far;
            b = r < l ? r : far;
        }
        auto end = [&](Vec p) {
            out.push_back(p);
            bends.push_back(p);
        };
        if (a < l) end(tip + u * a);
        if (b < r) end(tip + v * b);
    }

    // Splitting a straight side into several drawing items must not turn a
    // slot into two Vs. Keep the original vertices on the actual walls.
    static void join_straights(std::vector<Vec>& p) {
        if (p.size() < 3) return;
        auto same = [](Vec a, Vec b) { return a.x == b.x && a.y == b.y; };
        p.erase(std::unique(p.begin(), p.end(), same), p.end());
        if (same(p.front(), p.back())) p.pop_back();
        std::vector<Vec> out;
        for (std::size_t i = 0; i < p.size(); ++i) {
            const Vec a = p[i] - p[(i + p.size() - 1) % p.size()], b = p[(i + 1) % p.size()] - p[i];
            if (cross(a, b) != 0 || dot(a, b) < 0) out.push_back(p[i]);
        }
        if (out.size() >= 3) p = std::move(out);
    }

    // A groove in an outline starts and ends at the two lips. The turns
    // between the lips go into the material, independent of winding.
    void outline(std::vector<Vec>& p, double x) {
        const auto n = p.size();
        if (n < 3) return;
        double area = 0;
        for (std::size_t i = 1; i + 1 < n; ++i) area += cross(p[i] - p[0], p[i + 1] - p[0]);
        auto at = [&](std::size_t i) { return p[i % n]; };
        auto inward = [&](std::size_t i) {
            return cross(at(i) - at(i + n - 1), at(i + 1) - at(i)) * area < 0;
        };
        std::size_t start = 0;
        while (start < n && inward(start)) ++start;
        std::vector<Vec> out;
        for (std::size_t i = start; i < start + n;) {
            out.push_back(at(i));
            std::size_t j = i + 1;
            while (j < start + n && inward(j)) ++j;
            if (j == i + 2) {
                vee(out, at(i), at(i + 1), at(j), x);
            } else if (j > i + 2) {
                const Vec a = at(i + 1) - at(i), b = at(j - 1) - at(j);
                const Vec mouth = at(j) - at(i), bottom = at(j - 1) - at(i + 1);
                const bool slot = j == i + 3 && parallel(a, b) && dot(a, b) > 0 &&
                                  perpendicular(a, mouth) && perpendicular(a, bottom);
                if (!slot) unchecked = true;
                if (!slot || std::abs(cross(a, mouth)) >= x * length(a))
                    for (auto k = i + 1; k < j; ++k) out.push_back(at(k));
            }
            i = j;
        }
        if (out.size() >= 3) p = std::move(out);
        else unchecked = true;
    }

    void cutout(std::vector<Vec>& p, double x) {
        if (p.size() < 3) return;
        // Test the perpendicular width first for all cutouts, including
        // triangles. Equality leaves the slot in the visibility graph.
        for (std::size_t i = 0; i < p.size(); ++i) {
            const Vec d = p[(i + 1) % p.size()] - p[i];
            double lo = 0, hi = 0;
            const double limit = x * length(d);
            for (Vec q : p) {
                const double t = cross(d, q - p[i]);
                lo = std::min(lo, t);
                hi = std::max(hi, t);
                if (hi - lo >= limit) break;
            }
            if (hi - lo < limit) {
                p.clear();
                return;
            }
        }
        if (p.size() == 3) {
            // All three altitudes are at least x > 0, so the triangle is non-degenerate.
            // Bridge every corner with an included angle less than 80 degrees independently
            // of vertex order. Fail closed when two corner links overlap on an edge.
            double cut[3] = {0, 0, 0};
            Vec u[3], v[3];
            for (std::size_t k = 0; k < 3; ++k) {
                const Vec prev = p[(k + 2) % 3], tip = p[k], next = p[(k + 1) % 3];
                u[k] = unit(prev - tip);
                v[k] = unit(next - tip);
                if (is_vee(prev - tip, next - tip)) cut[k] = x / length(u[k] - v[k]);
            }
            for (std::size_t k = 0; k < 3; ++k) {
                const double side = length(p[(k + 1) % 3] - p[k]);
                if (cut[k] + cut[(k + 1) % 3] > side + 1e-6) {
                    unchecked = true;
                    return;
                }
            }
            std::vector<Vec> out;
            auto push = [&](Vec q, bool bend) {
                if (!out.empty() && length(q - out.back()) <= 1e-6) return;
                out.push_back(q);
                if (bend) bends.push_back(q);
            };
            for (std::size_t k = 0; k < 3; ++k) {
                if (cut[k] == 0) {
                    push(p[k], false);
                } else {
                    push(p[k] + u[k] * cut[k], true);
                    push(p[k] + v[k] * cut[k], true);
                }
            }
            if (out.size() > 1 && length(out.front() - out.back()) <= 1e-6) out.pop_back();
            p = std::move(out);
            return;
        }
        const bool rect = p.size() == 4 &&
                          parallel(p[1] - p[0], p[3] - p[2]) && dot(p[1] - p[0], p[3] - p[2]) < 0 &&
                          parallel(p[2] - p[1], p[0] - p[3]) && dot(p[2] - p[1], p[0] - p[3]) < 0 &&
                          perpendicular(p[1] - p[0], p[2] - p[1]);
        if (!rect) unchecked = true;
    }

    explicit Grooves(const Surface& s) {
        const double x = s.min_groove_width;
        face.outline = s.outline;
        face.barriers = s.barriers;
        if (s.outline_runs.empty()) {
            join_straights(face.outline);
            outline(face.outline, x);
        } else {
            // A circular rim has no groove. Its chords would move the point
            // at which a path can reach the wall. Other curved profiles
            // still need a width test that works on the exact runs.
            face.outline_runs = s.outline_runs;
            const auto& first = s.outline_runs.front();
            for (const auto& run : s.outline_runs)
                if (!run.arc || run.c.x != first.c.x || run.c.y != first.c.y || run.r != first.r)
                    unchecked = true;
        }
        face.obstacles.reserve(s.obstacles.size());
        for (const auto& o : s.obstacles) {
            if (!o.runs.empty()) unchecked = true;
            // A polygon has no radius, even if the caller set the capsule
            // fields. Removing it must not uncover a second obstacle.
            const double r = o.poly.empty() && 2 * o.r >= x ? o.r : 0;
            face.obstacles.push_back({o.a, o.b, r, o.poly});
            auto& p = face.obstacles.back().poly;
            join_straights(p);
            cutout(p, x);
        }
    }
};

class Graph {
public:
    // Between the surface's source and target, or (`network` given) between any two of the
    // conductors in it, each the node of its index.
    Graph(const Surface& s, double limit, const std::vector<std::vector<Piece>>* network = nullptr,
          const std::vector<std::pair<std::size_t, std::size_t>>* only = nullptr, bool prune_boundary = true)
        : surface_(s), limit_(limit), network_(network != nullptr), prune_boundary_(prune_boundary) {
        if (only && !only->empty()) {
            partners_.resize(network ? network->size() : 0);
            for (const auto& [a, b] : *only)
                if (a < partners_.size() && b < partners_.size()) {
                    partners_[a].push_back(static_cast<int>(b));
                    partners_[b].push_back(static_cast<int>(a));
                }
        }
        if (network) {
            for (const auto& c : *network) groups_.push_back(make_group(c));
        } else {
            groups_.push_back(make_group(s.source));
            groups_.push_back(make_group(s.target));
            for (const auto& b : s.bridges) groups_.push_back(make_group(b));
        }
        prune_cores();
        face_box_.resize(groups_.size());
        for (std::size_t g = 0; g < groups_.size(); ++g)
            for (int f = 0; f < 2; ++f) {
                for (const Core& c : groups_[g].cores[f]) {
                    face_box_[g][f].add(c.a, c.r);
                    face_box_[g][f].add(c.b, c.r);
                }
                for (const auto* poly : groups_[g].polys[f])
                    for (Vec v : *poly) face_box_[g][f].add(v, 0);
                for (const ArcRef& ar : groups_[g].arcs[f]) {
                    face_box_[g][f].add(ar.p->a, ar.p->r);
                    face_box_[g][f].add(ar.p->b, ar.p->r);
                }
            }
        build_grid();
        for (std::size_t g = 0; g < groups_.size(); ++g) nodes_.push_back({});  // group nodes 0..G-1
        for (int f = 0; f < 2; ++f)
            for (const Group& g : groups_) active_[f] = active_[f] || g.on(f);
        build_loops();
        for (int f = 0; f < 2; ++f)
            if (active_[f]) collect_atoms(f);
        adj_.resize(nodes_.size());
    }

    Result solve() {
        build_edges();
        return dijkstra(0, 1, limit_);
    }
    void build() { build_edges(); }
    std::size_t unreached() const { return unreached_; }
    bool grooves_unchecked() const { return grooves_ && grooves_->unchecked; }
    std::size_t overlap_walls_unchecked() const { return overlap_walls_unchecked_; }

private:
    struct Circle {
        Vec c;
        double r;
        int face;
        int loop;      // the wall it belongs to
        int obstacle;  // index into surface_.obstacles, or -1 for an outline concave arc
        Vec side;      // a slot's end: from its centre to where one of the slot's sides starts, so
                       // that {-side.y, side.x} points away from the slot's middle
        bool kicad_wall;  // Obstacle::kicad_error is given
        Vec offset{};     // from the arc centre to the centre of the drill at this end
        bool bounded = false;      // exact arc atom spanning [a0, a0 + sweep] CCW
        double a0 = 0, sweep = kTwoPi;
        bool angle_on(double a) const { return !bounded || angle_in_ccw(a, a0, sweep, 1e-7); }
    };
    struct Point {
        int node;
        int loop = -1, vertex = -1;  // the wall loop and vertex it is a corner of
        bool has_cone = false;       // physical mode: unit incident boundary directions at this reflex corner
        Vec e1{}, e2{};
    };

    const Surface& surface_;
    double limit_;
    std::vector<std::vector<int>> partners_;  // when not empty: the only groups each links straight to
    std::optional<Grooves> grooves_ = !surface_.kicad && surface_.min_groove_width > 0
        ? std::optional<Grooves>(std::in_place, surface_) : std::nullopt;
    const Surface& face_ = grooves_ ? grooves_->face : surface_;
    BodyIndex body_{face_, limit_};
    bool network_ = false;  // any two conductors, not a source and a target
    bool prune_boundary_;  // false only for shortest_unpruned
    bool use_outline_runs_ = !face_.kicad && !face_.outline_runs.empty();
    bool active_[2] = {false, false};  // faces with copper on them
    std::vector<Group> groups_;
    std::vector<std::array<Box, 2>> face_box_;  // per group and face, after pruning
    std::vector<Loop> loops_;
    std::vector<int> loop_obstacle_;   // per loop: -1 for outline, or index into surface_.obstacles
    std::vector<char> loop_overlaps_;  // per loop: true if it overlaps another obstacle or outline
    std::vector<int> obstacle_loop_;   // per obstacle, its loop or -1
    int outline_loop_ = -1;
    std::vector<Node> nodes_;
    std::vector<Point> points_;        // point atoms
    std::vector<std::pair<int, int>> point_circle_links_;  // (point node, circle index) 0-cost joins
    struct Rim {
        int circle, vertex;
        Vec at;
    };
    std::vector<Rim> arc_rims_;  // smooth joins reached directly across their own wall
    std::size_t unreached_ = 0;        // KiCad's model: arcs within reach of a curved wall
    std::size_t overlap_walls_unchecked_ = 0;  // physical model: unmerged curved overlap on two-sided walls
    std::vector<Circle> circles_;      // circle atoms
    std::vector<std::map<double, int>> on_circle_;  // tangent nodes per circle, by angle
    std::vector<std::vector<Edge>> adj_;
    std::vector<Step> steps_;

    // A lower bound of the path length through p. The walk reaches p from the source or from a
    // bridge (bridges are free to cross) and leaves it for the target or a bridge, so each half is
    // at least the straight distance to the nearest of those conductors on either face (a wall
    // only lengthens a path, and the plan view of a path is no longer than the path).
    // (Cores further than the limit, plus `extra`, can't bring it under the limit, so only
    // those nearer are looked at.)
    double through(Vec p, double extra = 0) const {
        double ds = kInf, dt = kInf, bridge = kInf;
        auto take = [&](std::size_t g, double d) {
            if (g == 0) ds = std::min(ds, d);
            else if (g == 1) dt = std::min(dt, d);
            else bridge = std::min(bridge, d);
        };
        for (std::size_t g = 0; g < groups_.size(); ++g)
            for (int f = 0; f < 2; ++f)
                for (const auto* poly : groups_[g].polys[f])
                    if (inside(*poly, p)) take(g, 0);
        for (int f = 0; f < 2; ++f)
            near_cores(f, p.x, p.y, p.x, p.y, limit_ + extra + kTol, [&](const CoreRef& r) {
                take(static_cast<std::size_t>(r.g), std::max(0.0, closest_point_segment(p, r.c->a, r.c->b).dist - r.c->r));
            });
        for (std::size_t g = 0; g < groups_.size(); ++g)
            for (int f = 0; f < 2; ++f)
                for (const ArcRef& a : groups_[g].arcs[f]) take(g, arc_distance(a.p->arc, p));
        if (network_) return 2 * std::min({ds, dt, bridge}) - 2 * extra;  // either end may be any conductor
        return std::min(ds, bridge) + std::min(dt, bridge) - 2 * extra;
    }
    bool useful(Vec p, double extra = 0) const { return !prune_boundary_ || through(p, extra) <= limit_ + kTol; }

    bool walls() const { return active_[0] && active_[1]; }

    // Point in polygon, through an index for big rings (built once per ring).
    mutable std::map<const std::vector<Vec>*, std::unique_ptr<PolyIndex>> poly_index_;
    bool inside(const std::vector<Vec>& poly, Vec p) const {
        if (poly.size() < 32) return inside_polygon(poly, p);
        auto& idx = poly_index_[&poly];
        if (!idx) idx = std::make_unique<PolyIndex>(poly);
        return idx->inside(p);
    }

    // The straight distance from x to the group's copper on face f, and the point reached (the
    // caller checks the line is clear).
    std::pair<double, Vec> group_reach(const Group& g, int f, Vec x) const { return group_reach(g.cores[f], g.polys[f], x); }
    std::pair<double, Vec> group_reach(const std::vector<Core>& cores, const std::vector<const std::vector<Vec>*>& polys, Vec x) const {
        for (const auto* poly : polys)
            if (inside(*poly, x)) return {0, x};
        double best = kInf;
        Vec at = x;
        for (const Core& c : cores) {
            const Closest k = closest_point_segment(x, c.a, c.b);
            if (k.dist <= c.r) return {0, x};
            if (k.dist - c.r < best) {
                best = k.dist - c.r;
                at = k.pb + unit(x - k.pb) * c.r;
            }
        }
        return {best, at};
    }

    // A path no longer than the limit leaves a conductor's core for another conductor no further
    // than the limit away (in plan, which is never longer than along the surface), so a core
    // further than that from every other conductor's box takes no part. Big copper (a zone fill
    // with thousands of edges) keeps only its edges near the others. Polygons stay whole for
    // the inside tests.
    void prune_cores() {
        std::vector<Box> boxes(groups_.size());
        for (std::size_t g = 0; g < groups_.size(); ++g)
            for (int f = 0; f < 2; ++f)
                for (const Core& c : groups_[g].cores[f]) {
                    boxes[g].add(c.a, c.r);
                    boxes[g].add(c.b, c.r);
                }
        for (std::size_t g = 0; g < groups_.size(); ++g)
            for (int f = 0; f < 2; ++f)
                for (const ArcRef& ar : groups_[g].arcs[f]) {
                    boxes[g].add(ar.p->a, ar.p->r);
                    boxes[g].add(ar.p->b, ar.p->r);
                }
        for (std::size_t g = 0; g < groups_.size(); ++g)
            for (int f = 0; f < 2; ++f) {
                auto& cores = groups_[g].cores[f];
                std::erase_if(cores, [&](const Core& c) {
                    Box b;
                    b.add(c.a, c.r);
                    b.add(c.b, c.r);
                    for (std::size_t h = 0; h < groups_.size(); ++h)
                        if (h != g && b.gap(boxes[h]) <= limit_ + kTol) return false;
                    return true;
                });
            }
    }

    bool use_ob_runs(const Obstacle& o) const { return !face_.kicad && !grooves_ && !o.runs.empty(); }

    bool outside_outline_geom(const Surface& s, bool use_runs, Vec p) const {
        if (use_runs) return !inside_runs(s.outline_runs, p) && runs_boundary_distance(s.outline_runs, p) > kTol;
        if (s.outline.size() >= 3) return !inside(s.outline, p) && polygon_boundary_distance(s.outline, p) > kTol;
        return false;
    }

    bool in_obstacle_geom(const Obstacle& o, Vec p) const {
        if (use_ob_runs(o)) return inside_runs(o.runs, p) && runs_boundary_distance(o.runs, p) > kTol;
        if (o.poly.size() >= 3) return inside(o.poly, p) && polygon_boundary_distance(o.poly, p) > kTol;
        if (o.poly.empty() && o.r > 0) return closest_point_segment(p, o.a, o.b).dist < o.r - kTol;
        return false;
    }

    bool outside_outline(Vec p) const { return outside_outline_geom(face_, use_outline_runs_, p); }

    bool in_obstacle(std::size_t k, Vec p) const { return in_obstacle_geom(face_.obstacles[k], p); }

    bool in_other_obstacle(Vec p, int skip_obstacle) const {
        for (std::size_t k = 0; k < face_.obstacles.size(); ++k)
            if (static_cast<int>(k) != skip_obstacle && in_obstacle(k, p)) return true;
        return false;
    }

    bool in_other_surface_obstacle(Vec p, int skip_obstacle) const {
        for (std::size_t k = 0; k < surface_.obstacles.size(); ++k)
            if (static_cast<int>(k) != skip_obstacle && in_obstacle_geom(surface_.obstacles[k], p)) return true;
        return false;
    }

    static bool locally_supporting(const Point& pt, Vec p, Vec q) {
        if (!pt.has_cone) return true;
        const Vec v = q - p;
        const double vv = dot(v, v);
        if (vv <= kTol * kTol) return true;
        return cross(v, pt.e1) * cross(v, pt.e2) >= -1e-9 * vv;
    }

    static Box loop_box(const Loop& L) {
        Box bx;
        for (const WallPiece& w : L.pieces) {
            const Box pb = piece_box(w);
            bx.add({pb.x0, pb.y0}, 0);
            bx.add({pb.x1, pb.y1}, 0);
        }
        return bx;
    }

    void build_loops() {
        if (use_outline_runs_) {
            outline_loop_ = static_cast<int>(loops_.size());
            loops_.push_back(runs_loop(surface_.outline_runs, false));
            loop_obstacle_.push_back(-1);
        } else if (surface_.outline.size() >= 3) {
            outline_loop_ = static_cast<int>(loops_.size());
            loops_.push_back(polygon_loop(surface_.outline, false));
            loop_obstacle_.push_back(-1);
        }
        for (std::size_t k = 0; k < surface_.obstacles.size(); ++k) {
            const Obstacle& o = surface_.obstacles[k];
            if (use_ob_runs(o)) {
                obstacle_loop_.push_back(static_cast<int>(loops_.size()));
                loops_.push_back(runs_loop(o.runs, true));
                loop_obstacle_.push_back(static_cast<int>(k));
            } else if (o.poly.size() >= 3) {
                obstacle_loop_.push_back(static_cast<int>(loops_.size()));
                loops_.push_back(polygon_loop(o.poly, true));
                loop_obstacle_.push_back(static_cast<int>(k));
            } else if (o.poly.empty() && o.r > 0) {
                obstacle_loop_.push_back(static_cast<int>(loops_.size()));
                loops_.push_back(capsule_loop(o));
                loop_obstacle_.push_back(static_cast<int>(k));
            } else {
                obstacle_loop_.push_back(-1);
            }
        }
        loop_overlaps_.assign(loops_.size(), 0);
        if (loops_.size() < 2) return;
        std::vector<Box> lbox(loops_.size());
        for (std::size_t i = 0; i < loops_.size(); ++i) lbox[i] = loop_box(loops_[i]);
        auto piece_near = [](const WallPiece& a, const WallPiece& b) {
            if (piece_box(a).gap(piece_box(b)) > kTol) return false;
            if (!a.arc && !b.arc) return closest_segments(a.a, a.a + a.e * a.len, b.a, b.a + b.e * b.len).dist <= kTol;
            if (!a.arc && b.arc) return closest_segment_arc(a.a, a.a + a.e * a.len, b.circle).dist <= kTol;
            if (a.arc && !b.arc) return closest_segment_arc(b.a, b.a + b.e * b.len, a.circle).dist <= kTol;
            // Two arcs on the same circle can have separate sweeps.
            return closest_arcs(a.circle, b.circle).dist <= kTol;
        };
        auto loops_touch_or_overlap = [&](std::size_t i, std::size_t j) {
            if (lbox[i].gap(lbox[j]) > kTol) return false;
            for (const WallPiece& a : loops_[i].pieces)
                for (const WallPiece& b : loops_[j].pieces)
                    if (piece_near(a, b)) return true;
            // Also check containment of a sample point.
            if (!loops_[i].pieces.empty() && !loops_[j].pieces.empty()) {
                const int oi = loop_obstacle_[i], oj = loop_obstacle_[j];
                const Vec pi = loops_[i].pieces[0].at(0), pj = loops_[j].pieces[0].at(0);
                if (oj >= 0 && in_obstacle_geom(surface_.obstacles[static_cast<std::size_t>(oj)], pi)) return true;
                if (oi >= 0 && in_obstacle_geom(surface_.obstacles[static_cast<std::size_t>(oi)], pj)) return true;
            }
            return false;
        };
        auto near_any_copper = [&](const Box& bx) {
            for (const auto& fb : face_box_)
                if (bx.gap(fb[0]) <= limit_ + kTol || bx.gap(fb[1]) <= limit_ + kTol) return true;
            return false;
        };
        for (std::size_t i = 0; i < loops_.size(); ++i)
            for (std::size_t j = i + 1; j < loops_.size(); ++j) {
                if (!loops_touch_or_overlap(i, j)) continue;
                loop_overlaps_[i] = loop_overlaps_[j] = 1;
                if (!surface_.kicad && walls() && loop_obstacle_[i] >= 0 && loop_obstacle_[j] >= 0) {
                    Box u = lbox[i];
                    u.add({lbox[j].x0, lbox[j].y0}, 0);
                    u.add({lbox[j].x1, lbox[j].y1}, 0);
                    if (near_any_copper(u)) ++overlap_walls_unchecked_;
                }
            }
    }

    int add_point(Vec p, int f, int loop, int vertex, bool has_cone = false, Vec e1 = {}, Vec e2 = {}) {
        if (!useful(p)) return -1;
        const int id = static_cast<int>(nodes_.size());
        points_.push_back({id, loop, vertex, prune_boundary_ && has_cone, e1, e2});
        nodes_.push_back({p, f});
        return id;
    }

    // Collect atoms from exact straight/arc BoundaryRuns in the physical model.
    void collect_runs_atoms(const std::vector<BoundaryRun>& runs, int f, int loop, int obstacle, bool is_outer) {
        if (runs.empty()) return;
        const bool ccw = runs_signed_area(runs) > 0;
        const std::size_t n = runs.size();
        auto run_tan = [](const BoundaryRun& r, bool at_end) {
            if (!r.arc) return unit(r.b - r.a);
            const double ang = at_end ? r.from + r.turn : r.from;
            const Vec rad = dir(ang);
            return r.turn >= 0 ? Vec{-rad.y, rad.x} : Vec{rad.y, -rad.x};
        };
        // Identify reflex arcs (concave on outer outline, convex on cutout) and merge adjacent
        // co-circular pieces into one bounded Circle atom.
        auto is_reflex_arc = [&](const BoundaryRun& r) {
            if (!r.arc || !(r.r > 0) || !(std::abs(r.turn) > 1e-12)) return false;
            const bool turns_left = (r.turn > 0) == ccw;
            const bool centre_in_material = is_outer ? turns_left : !turns_left;
            return !prune_boundary_ || !centre_in_material;
        };
        std::vector<int> run_circle(n, -1);
        std::vector<char> arc_visited(n, 0);
        for (std::size_t i = 0; i < n; ++i) {
            if (arc_visited[i] || !is_reflex_arc(runs[i])) continue;
            // Walk backward to the start of a contiguous co-circular chain (unless full circle).
            auto same_arc = [&](std::size_t a, std::size_t b) {
                if (!is_reflex_arc(runs[b])) return false;
                return length(runs[a].c - runs[b].c) <= 1.0 && std::abs(runs[a].r - runs[b].r) <= 1.0 &&
                       (runs[a].turn > 0) == (runs[b].turn > 0) && length(runs[a].b - runs[b].a) <= 10.0;
            };
            std::size_t start = i;
            for (std::size_t step = 0; step < n; ++step) {
                const std::size_t prev = (start + n - 1) % n;
                if (prev == i || !same_arc(prev, start)) break;
                start = prev;
            }
            std::vector<std::size_t> chain;
            double total_turn = 0;
            std::size_t cur = start;
            for (std::size_t step = 0; step < n; ++step) {
                if (arc_visited[cur]) break;
                arc_visited[cur] = 1;
                chain.push_back(cur);
                total_turn += runs[cur].turn;
                const std::size_t next = (cur + 1) % n;
                if (next == start || !same_arc(cur, next)) break;
                cur = next;
            }
            const BoundaryRun& first = runs[chain.front()];
            const double sweep = std::min(kTwoPi, std::abs(total_turn));
            if (!useful(first.c, first.r)) continue;
            double a0 = total_turn >= 0 ? first.from : first.from + total_turn;
            a0 = std::fmod(a0, kTwoPi);
            if (a0 < 0) a0 += kTwoPi;
            const bool full = sweep >= kTwoPi - 1e-7;
            const int ci = static_cast<int>(circles_.size());
            circles_.push_back({first.c, first.r, f, loop, obstacle, {}, false, {}, !full, a0, full ? kTwoPi : sweep});
            for (std::size_t idx : chain) run_circle[idx] = ci;
        }
        // Sharp reflex junctions between runs become Point atoms (and link at 0 cost to any
        // incident bounded Circle atom).
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t prev = (i + n - 1) % n;
            const Vec p = runs[i].a;
            const Vec t_in = run_tan(runs[prev], true), t_out = run_tan(runs[i], false);
            const double z = cross(t_in, t_out);
            const bool reflex = is_outer ? (ccw ? z < -1e-7 : z > 1e-7) : (ccw ? z > 1e-7 : z < -1e-7);
            // Two tangent arcs of different radii have no common tangent
            // of positive length at the join. Link their nodes explicitly.
            const bool arc_join = run_circle[i] >= 0 && run_circle[prev] >= 0 && run_circle[i] != run_circle[prev];
            const bool rim_only = prune_boundary_ && !reflex && !arc_join;
            const int ci = run_circle[i] >= 0 ? run_circle[i] : run_circle[prev];
            if (rim_only && (!walls() || ci < 0 || !useful(p))) continue;
            if ((!is_outer && outside_outline(p)) || in_other_obstacle(p, obstacle)) continue;
            if (rim_only) {
                // A smooth join is no turn on a face. A path can still
                // leave the wall here and continue along the arc. The
                // ordinary tangent search excludes the wall's own circles.
                arc_rims_.push_back({ci, static_cast<int>(i), p});
                continue;
            }
            const int pn = add_point(p, f, loop, static_cast<int>(i), true, t_in * -1.0, t_out);
            if (pn < 0) continue;
            if (run_circle[prev] >= 0) point_circle_links_.emplace_back(pn, run_circle[prev]);
            if (run_circle[i] >= 0 && run_circle[i] != run_circle[prev]) point_circle_links_.emplace_back(pn, run_circle[i]);
        }
    }

    void collect_poly_atoms(const std::vector<Vec>& poly, int f, int loop, int obstacle, bool is_outer) {
        const std::size_t n = poly.size();
        if (n < 3) return;
        const bool ccw = polygon_signed_area(poly) > 0;
        for (std::size_t i = 0; i < n; ++i) {
            const Vec p = poly[i];
            if (surface_.kicad) {
                // KiCad uses Bezier chords only to test the midpoint of a path.
                const auto& flags = is_outer ? surface_.outline_beziers
                                             : surface_.obstacles[static_cast<std::size_t>(obstacle)].beziers;
                if (flags.size() == n && flags[(i + n - 1) % n] && flags[i]) continue;
            }
            if ((!is_outer && outside_outline(p)) || in_other_obstacle(p, obstacle)) continue;
            if (surface_.kicad || grooves_) {
                add_point(p, f, loop, static_cast<int>(i));
                continue;
            }
            const Vec prev = poly[(i + n - 1) % n], next = poly[(i + 1) % n];
            const Vec u = p - prev, v = next - p;
            const double lu = length(u), lv = length(v);
            if (!(lu > 0) || !(lv > 0)) continue;
            const double z = cross(u, v) / (lu * lv);
            const bool reflex = is_outer ? (ccw ? z < -1e-9 : z > 1e-9) : (ccw ? z > 1e-9 : z < -1e-9);
            if (prune_boundary_ && !reflex) continue;
            add_point(p, f, loop, static_cast<int>(i), true, (prev - p) * (1.0 / lu), (next - p) * (1.0 / lv));
        }
    }

    void collect_atoms(int f) {
        if (grooves_)
            for (Vec p : grooves_->bends) add_point(p, f, -1, -1);
        if (outline_loop_ >= 0) {
            if (use_outline_runs_) collect_runs_atoms(surface_.outline_runs, f, outline_loop_, -1, true);
            else collect_poly_atoms(surface_.outline, f, outline_loop_, -1, true);
        }
        for (std::size_t k = 0; k < surface_.obstacles.size(); ++k) {
            const Obstacle& o = surface_.obstacles[k];
            const int loop = obstacle_loop_[k];
            if (loop < 0) continue;
            if (use_ob_runs(o)) {
                collect_runs_atoms(o.runs, f, loop, static_cast<int>(k), false);
            } else if (o.poly.size() >= 3) {
                collect_poly_atoms(o.poly, f, loop, static_cast<int>(k), false);
            } else if (face_.obstacles[k].r > 0) {
                // A round hole is one circle; a slot's straight sides are the common tangents of
                // its two end circles.
                const bool round = o.a.x == o.b.x && o.a.y == o.b.y;
                const Vec u = round ? Vec{} : unit(o.b - o.a), side{-u.y * o.r, u.x * o.r};
                const bool kicad_wall = o.kicad_error > 0;
                auto add_end = [&](Vec p, Vec q, Vec direction) {
                    if (!useful(p, o.r)) return;
                    if (!round && surface_.kicad && kicad_wall) {
                        const auto arc = kicad::slot_end(p, q - p, o.r);
                        circles_.push_back({arc.c, arc.r, f, loop, static_cast<int>(k), arc.p0 - p, kicad_wall, p - arc.c});
                    } else {
                        circles_.push_back({p, o.r, f, loop, static_cast<int>(k), direction, kicad_wall});
                    }
                };
                add_end(o.a, o.b, side);
                if (!round) add_end(o.b, o.a, side * -1.0);
            }
        }
        on_circle_.resize(circles_.size());
    }

    // The node at p on circle ci (made once per angle).
    int tangent_node(int ci, Vec p) {
        const Circle& C = circles_[static_cast<std::size_t>(ci)];
        const double a = angle_of(p - C.c);
        auto& on = on_circle_[static_cast<std::size_t>(ci)];
        auto it = on.lower_bound(a - 1e-12);
        if (it != on.end() && it->first <= a + 1e-12) return it->second;
        const int id = static_cast<int>(nodes_.size());
        nodes_.push_back({p, C.face, ci, a});
        adj_.emplace_back();
        on.emplace(a, id);
        return id;
    }

    // Is the straight segment u-v clear of every obstacle and inside the outline? The board's
    // body is the same on both faces.
    bool clear(Vec u, Vec v, bool barriers = true) const {
        bool blocked = false;
        const bool point = length(v - u) <= kTol;
        // A step of no length (in whole nm) meets each track whose box it is in
        // (kicad::crosses_track), also far from the track, where the grid does not look.
        if (barriers && surface_.kicad && length(v - u) < 2)
            for (const auto& [p, q] : surface_.barriers)
                if (kicad::crosses_track(u, v, p, q)) return false;
        std::vector<double> ts{0, 1};
        std::vector<std::uint32_t> polys;  // obstacle polygons near the step
        auto edge = [&](const std::vector<Vec>& poly, const std::vector<bool>& beziers, std::uint32_t i) {
            const std::size_t j = i == 0 ? poly.size() - 1 : i - 1;
            if (surface_.kicad && beziers.size() == poly.size()) {
                // SegmentIntersectsBoard tests the other sides of this loop,
                // but never the Bezier itself. Shared endpoints are allowed.
                if (!beziers[j]) blocked = kicad::crosses_edge(u, v, poly[j], poly[i]);
            } else {
                meet_params(u, v, poly[j], poly[i], ts);
            }
        };
        body_.near(u, v, [&](const BodyIndex::Item& it) {
            if (blocked) return;
            switch (it.kind) {
            case BodyIndex::kBarrier: {
                const auto& [p, q] = surface_.barriers[it.a];
                blocked = barriers && (surface_.kicad ? kicad::crosses_track(u, v, p, q) : segments_meet(u, v, p, q));
                break;
            }
            case BodyIndex::kOutlineEdge:
                if (!point) edge(face_.outline, face_.outline_beziers, it.b);
                break;
            case BodyIndex::kOutlineRun:
                if (!point) meet_run_params(u, v, face_.outline_runs[it.b], ts);
                break;
            case BodyIndex::kObstacleEdge:
                if (!point) edge(face_.obstacles[it.a].poly, face_.obstacles[it.a].beziers, it.b);
                break;
            case BodyIndex::kObstacleRun:
                if (!point) meet_run_params(u, v, face_.obstacles[it.a].runs[it.b], ts);
                break;
            case BodyIndex::kRound: {
                const Obstacle& o = face_.obstacles[it.a];
                if (surface_.kicad && o.kicad_error > 0) {
                    // PATH_CONNECTION::isValid: no crossing of the wall, and the middle not in
                    // the hole's polygon by more than 100 nm.
                    const Vec m = (u + v) * 0.5;
                    blocked = kicad::crosses_wall(u, v, o.a, o.b, o.r) ||
                              (inside(o.kicad_poly, m) && polygon_boundary_distance(o.kicad_poly, m) > 100);
                    break;
                }
                blocked = !point && closest_segments(u, v, o.a, o.b).dist < o.r - kTol;
                break;
            }
            case BodyIndex::kObstacle: polys.push_back(it.a); break;
            }
        });
        if (blocked) return false;
        // PATH_CONNECTION::isValid tests the whole step's midpoint against
        // the board polygon, which *does* include the Bezier chords.
        auto outside = [&](const std::vector<Vec>& poly, const std::vector<bool>& beziers, bool hole, Vec m) {
            double tol = kTol;
            if (surface_.kicad && beziers.size() == poly.size()) {
                m = {std::trunc((u.x + v.x) / 2), std::trunc((u.y + v.y) / 2)};
                tol = 100;
            } else if (point) {
                return false;
            }
            return inside(poly, m) == hole && polygon_boundary_distance(poly, m) > tol;
        };
        std::sort(ts.begin(), ts.end());
        for (std::size_t i = 0; i + 1 < ts.size(); ++i) {
            if (ts[i + 1] - ts[i] < 1e-12) continue;
            const Vec m = u + (v - u) * ((ts[i] + ts[i + 1]) / 2);
            if (surface_.kicad) {
                if (surface_.outline.size() >= 3 && outside(surface_.outline, surface_.outline_beziers, false, m)) return false;
                for (std::uint32_t o : polys) {
                    const auto& obstacle = surface_.obstacles[o];
                    if (outside(obstacle.poly, obstacle.beziers, true, m)) return false;
                }
                continue;
            }
            if (outside_outline(m)) return false;
            for (std::uint32_t o : polys)
                if (in_obstacle(o, m)) return false;
        }
        return true;
    }

    // Is the CCW circular arc from a0 spanning da along circle atom ci clear of every other
    // obstacle and inside the board outline?
    bool arc_clear(int ci, double a0, double da) const {
        const Circle& C = circles_[static_cast<std::size_t>(ci)];
        if (!(da > 1e-12) || !(C.r > 0)) return true;
        const Vec s = C.c + dir(a0) * C.r, e = C.c + dir(a0 + da) * C.r;
        const Arc arc{C.c, C.r, a0, da, s, e};
        const BBox ab = arc_box(arc, kTol);
        // For a slot's end cap, reject an arc that cuts through the slot's own interior.
        if (C.obstacle >= 0) {
            const Obstacle& self = face_.obstacles[static_cast<std::size_t>(C.obstacle)];
            if (self.poly.empty() && !use_ob_runs(self) && (self.a.x != self.b.x || self.a.y != self.b.y)) {
                const Vec other = length(C.c + C.offset - self.a) < length(C.c + C.offset - self.b) ? self.b : self.a;
                const Vec axis = other - (C.c + C.offset);
                for (int step = 1; step <= 3; ++step) {
                    const Vec pt = C.c + dir(a0 + da * step / 4.0) * C.r;
                    if (dot(pt - (C.c + C.offset), axis) > kTol && closest_point_segment(pt, self.a, self.b).dist < self.r - kTol)
                        return false;
                }
            }
        }
        std::vector<double> ts{0.0, 1.0};
        if (use_outline_runs_) {
            for (const BoundaryRun& r : face_.outline_runs) arc_meet_run(arc, r, ts);
        } else if (face_.outline.size() >= 3) {
            for (std::size_t i = 0, j = face_.outline.size() - 1; i < face_.outline.size(); j = i++)
                if (segment_box(face_.outline[j], face_.outline[i], kTol).overlaps(ab))
                    arc_meet_segment(arc, face_.outline[j], face_.outline[i], ts);
        }
        std::vector<std::size_t> near_obs;
        for (std::size_t k = 0; k < face_.obstacles.size(); ++k) {
            if (static_cast<int>(k) == C.obstacle) continue;
            const Obstacle& o = face_.obstacles[k];
            if (use_ob_runs(o)) {
                bool hit = false;
                for (const BoundaryRun& r : o.runs) {
                    const BBox rb = r.arc ? arc_box(run_arc(r), kTol) : segment_box(r.a, r.b, kTol);
                    if (rb.overlaps(ab)) {
                        hit = true;
                        arc_meet_run(arc, r, ts);
                    }
                }
                if (hit || in_obstacle(k, C.c + dir(a0 + da * 0.5) * C.r)) near_obs.push_back(k);
            } else if (o.poly.size() >= 3) {
                BBox ob{kInf, kInf, -kInf, -kInf};
                for (Vec v : o.poly) {
                    ob.minx = std::min(ob.minx, v.x);
                    ob.miny = std::min(ob.miny, v.y);
                    ob.maxx = std::max(ob.maxx, v.x);
                    ob.maxy = std::max(ob.maxy, v.y);
                }
                if (!BBox{ob.minx - kTol, ob.miny - kTol, ob.maxx + kTol, ob.maxy + kTol}.overlaps(ab)) continue;
                near_obs.push_back(k);
                for (std::size_t i = 0, j = o.poly.size() - 1; i < o.poly.size(); j = i++)
                    if (segment_box(o.poly[j], o.poly[i], kTol).overlaps(ab))
                        arc_meet_segment(arc, o.poly[j], o.poly[i], ts);
            } else if (o.poly.empty() && o.r > 0) {
                if (closest_segment_arc(o.a, o.b, arc).dist < o.r - kTol) return false;
            }
        }
        std::sort(ts.begin(), ts.end());
        for (std::size_t i = 0; i + 1 < ts.size(); ++i) {
            if (ts[i + 1] - ts[i] < 1e-12) continue;
            const Vec m = C.c + dir(a0 + da * ((ts[i] + ts[i + 1]) * 0.5)) * C.r;
            if (outside_outline(m)) return false;
            for (std::size_t k : near_obs)
                if (in_obstacle(k, m)) return false;
        }
        return true;
    }

    void add_edge(int a, int b, double cost, const std::vector<Step>& fwd, int pa = -1, int pb = -1) {
        const int n = static_cast<int>(fwd.size());
        const int fa = surface_.kicad ? pa : -1, fb = surface_.kicad ? pb : -1;
        adj_[static_cast<std::size_t>(a)].push_back({b, cost, static_cast<int>(steps_.size()), n, fa, fb});
        steps_.insert(steps_.end(), fwd.begin(), fwd.end());
        adj_[static_cast<std::size_t>(b)].push_back({a, cost, static_cast<int>(steps_.size()), n, fb, fa});
        for (int i = n - 1; i >= 0; --i) {
            Step s = fwd[static_cast<std::size_t>(i)];
            std::swap(s.from, s.to);
            steps_.push_back(s);
        }
    }

    // Can a straight step from pa to pb costing `cost` be on a path?
    bool usable(Vec pa, Vec pb, double cost) const { return cost <= limit_ + kTol && clear(pa, pb); }
    void add_straight(int a, int b, Vec pa, Vec pb, double cost, int f, int piece_a = -1, int piece_b = -1) {
        add_edge(a, b, cost, {Step{pa, pb, false, {}, 0, cost, f}}, piece_a, piece_b);
    }
    void link(int a, int b, Vec pa, Vec pb, double cost, int f, int piece_a = -1, int piece_b = -1) {
        if (usable(pa, pb, cost)) add_straight(a, b, pa, pb, cost, f, piece_a, piece_b);
    }
    // The same from board edge to board edge. KiCad makes those steps once for all layers
    // (GeneratePaths on Edge_Cuts) and tests them against no track.
    bool usable_edge(Vec pa, Vec pb) const { return length(pb - pa) <= limit_ + kTol && clear(pa, pb, !surface_.kicad); }

    // ---- Conductor cores on a grid, so a query sees only those that can be within the limit ----
    struct CoreRef {
        int g, f;
        const Core* c;
    };
    std::vector<CoreRef> refs_;
    double cell_ = 1, gx0_ = 0, gy0_ = 0;
    std::size_t nx_ = 1, ny_ = 1;
    std::vector<std::vector<std::uint32_t>> cells_;
    mutable std::vector<std::uint32_t> seen_;
    mutable std::uint32_t epoch_ = 0;
    mutable std::vector<std::vector<std::uint32_t>> hit_buffers_;  // one per nesting depth of near_cores
    mutable std::size_t depth_ = 0;

    void build_grid() {
        double x0 = kInf, y0 = kInf, x1 = -kInf, y1 = -kInf;
        for (std::size_t g = 0; g < groups_.size(); ++g)
            for (int f = 0; f < 2; ++f)
                for (const Core& c : groups_[g].cores[f]) {
                    refs_.push_back({static_cast<int>(g), f, &c});
                    x0 = std::min({x0, c.a.x - c.r, c.b.x - c.r});
                    y0 = std::min({y0, c.a.y - c.r, c.b.y - c.r});
                    x1 = std::max({x1, c.a.x + c.r, c.b.x + c.r});
                    y1 = std::max({y1, c.a.y + c.r, c.b.y + c.r});
                }
        seen_.assign(refs_.size(), 0);
        if (refs_.empty()) return;
        cell_ = std::max({limit_, (x1 - x0) / 512, (y1 - y0) / 512, 1.0});
        gx0_ = x0;
        gy0_ = y0;
        nx_ = static_cast<std::size_t>((x1 - x0) / cell_) + 1;
        ny_ = static_cast<std::size_t>((y1 - y0) / cell_) + 1;
        cells_.assign(nx_ * ny_, {});
        for (std::size_t i = 0; i < refs_.size(); ++i) {
            const Core& c = *refs_[i].c;
            each_cell(std::min(c.a.x, c.b.x) - c.r, std::min(c.a.y, c.b.y) - c.r, std::max(c.a.x, c.b.x) + c.r,
                      std::max(c.a.y, c.b.y) + c.r, [&](std::size_t k) { cells_[k].push_back(static_cast<std::uint32_t>(i)); });
        }
    }
    template <class F>
    void each_cell(double x0, double y0, double x1, double y1, F&& fn) const {
        if (cells_.empty()) return;
        auto ix = [&](double x) { return static_cast<std::size_t>(std::clamp((x - gx0_) / cell_, 0.0, static_cast<double>(nx_ - 1))); };
        auto iy = [&](double y) { return static_cast<std::size_t>(std::clamp((y - gy0_) / cell_, 0.0, static_cast<double>(ny_ - 1))); };
        if (x1 < gx0_ - cell_ || y1 < gy0_ - cell_ || x0 > gx0_ + cell_ * static_cast<double>(nx_ + 1) ||
            y0 > gy0_ + cell_ * static_cast<double>(ny_ + 1))
            return;
        for (std::size_t y = iy(y0); y <= iy(y1); ++y)
            for (std::size_t x = ix(x0); x <= ix(x1); ++x) fn(y * nx_ + x);
    }
    // Every core on face f whose box comes within `reach` of the box (x0, y0)-(x1, y1), each
    // once, in index order unless `ordered` is false; only of groups min_group to max_group.
    template <class F>
    void near_cores(int f, double x0, double y0, double x1, double y1, double reach, F&& fn, int min_group = 0, bool ordered = true,
                    int max_group = std::numeric_limits<int>::max()) const {
        if (refs_.empty()) return;
        if (++epoch_ == 0) {  // wrapped: forget every mark
            std::fill(seen_.begin(), seen_.end(), 0);
            epoch_ = 1;
        }
        if (hit_buffers_.size() <= depth_) hit_buffers_.resize(depth_ + 1);
        std::vector<std::uint32_t>& hits = hit_buffers_[depth_];
        hits.clear();
        each_cell(x0 - reach, y0 - reach, x1 + reach, y1 + reach, [&](std::size_t k) {
            for (std::uint32_t i : cells_[k]) {
                const CoreRef& r = refs_[i];
                if (seen_[i] == epoch_ || r.f != f || r.g < min_group || r.g > max_group) continue;
                seen_[i] = epoch_;
                const Core& c = *r.c;
                if (std::min(c.a.x, c.b.x) - c.r > x1 + reach || std::max(c.a.x, c.b.x) + c.r < x0 - reach ||
                    std::min(c.a.y, c.b.y) - c.r > y1 + reach || std::max(c.a.y, c.b.y) + c.r < y0 - reach)
                    continue;
                hits.push_back(i);
            }
        });
        if (ordered) std::sort(hits.begin(), hits.end());
        // A callback may query again (one buffer per depth); index afresh, as the buffers may move.
        const std::size_t mine = depth_++;
        for (std::size_t k = 0; k < hit_buffers_[mine].size(); ++k) fn(refs_[hit_buffers_[mine][k]]);
        --depth_;
    }

    // Tangent points on circle (c, r) of the lines from p.
    int point_tangents(Vec p, Vec c, double r, Vec out[2]) const {
        const double d = length(p - c);
        if (d < r - kTol) return 0;
        if (d <= r + kTol) {
            out[0] = p;
            return 1;
        }
        if (surface_.kicad) {
            const double base = angle_of(p - c), al = std::acos(r / d);
            out[0] = c + dir(base + al) * r;
            out[1] = c + dir(base - al) * r;
        } else {
            // The two tangent points are reflections in the line through c and p.
            // Form both from the same projection. Separate angle conversions can
            // make one of two equal paths shorter on only one platform.
            const Vec radius = (p - c) * (r / d);
            const Vec along = radius * (r / d);
            const Vec across = Vec{-radius.y, radius.x} * (std::sqrt((d - r) * (d + r)) / d);
            out[0] = c + (along + across);
            out[1] = c + (along - across);
        }
        return 2;
    }

    // From point atom pn at p to each conductor on face f: straight to the nearest point of each
    // core near enough, or nothing at all when p is inside the conductor's polygon.
    void edges_point_groups(const Point& pt, Vec p, int f) {
        const int pn = pt.node;
        const auto F = static_cast<std::size_t>(f);
        std::vector<char> in_poly(groups_.size(), 0);
        for (std::size_t g = 0; g < groups_.size() && !surface_.kicad; ++g)  // KiCad has no inside
            for (const auto* poly : groups_[g].polys[F])
                if (!in_poly[g] && inside(*poly, p)) {
                    in_poly[g] = 1;
                    link(pn, static_cast<int>(g), p, p, 0, f);
                }
        // Crossing a conductor is free, so of the straight links to one only the shortest clear
        // one matters.
        std::vector<std::tuple<int, double, Vec, int>> cand;  // group, length, where it lands, piece
        near_cores(f, p.x, p.y, p.x, p.y, limit_ + kTol, [&](const CoreRef& r) {
            if (in_poly[static_cast<std::size_t>(r.g)]) return;
            const Core& c = *r.c;
            if (surface_.kicad) {
                for (const auto& pc : kicad_point_links(c, p)) cand.emplace_back(r.g, pc.weight, pc.a1, c.piece);
                return;
            }
            const Closest k = closest_point_segment(p, c.a, c.b);
            if (k.dist <= c.r) cand.emplace_back(r.g, 0.0, p, c.piece);
            else if (k.dist - c.r <= limit_ + kTol) {
                const Vec at = k.pb + unit(p - k.pb) * c.r;
                if (locally_supporting(pt, p, at)) cand.emplace_back(r.g, k.dist - c.r, at, c.piece);
            }
        });
        std::stable_sort(cand.begin(), cand.end(), [](const auto& x, const auto& y) {
            return std::tie(std::get<0>(x), std::get<1>(x)) < std::tie(std::get<0>(y), std::get<1>(y));
        });
        int done = -1;
        for (const auto& [g, len, at, piece] : cand) {
            if (g == done || !usable(p, at, len)) continue;
            add_straight(pn, g, p, at, len, f, -1, piece);
            done = g;
        }
    }

    void edges_circle_groups(int ci) {
        const Circle& C = circles_[static_cast<std::size_t>(ci)];
        near_cores(C.face, C.c.x - C.r, C.c.y - C.r, C.c.x + C.r, C.c.y + C.r, limit_ + kTol, [&](const CoreRef& r) {
            edges_circle_core(ci, r.g, *r.c);
        });
    }

    // CREEPAGE_GRAPH::GeneratePaths filters parent pairs by parent->GetBoundingBox() before
    // generating connections. For a bored pad or via that box does not include the bore.
    bool kicad_parents_near(bool has_a, const BBox& ba, bool has_b, const BBox& bb) const {
        if (!has_a || !has_b) return true;
        const double max_d = std::trunc(limit_);
        const double dx = std::max({0.0, bb.minx - ba.maxx, ba.minx - bb.maxx});
        const double dy = std::max({0.0, bb.miny - ba.maxy, ba.miny - bb.maxy});
        if (dx > max_d || dy > max_d) return false;
        if (max_d <= 3e9) {
            const std::int64_t ix = static_cast<std::int64_t>(std::llround(dx));
            const std::int64_t iy = static_cast<std::int64_t>(std::llround(dy));
            const std::int64_t im = static_cast<std::int64_t>(max_d);
            return ix * ix + iy * iy <= im * im;
        }
        return dx * dx + dy * dy <= max_d * max_d;
    }

    // KiCad's connections from a core to a round hole or cutout (kicad_creep.hpp), or to a slot's
    // end: KiCad holds a slot as two half circles and four points, the ends of its sides.
    void edges_circle_core_kicad(int ci, int g, const Core& k) {
        const Circle C = circles_[static_cast<std::size_t>(ci)];
        if (!kicad_parents_near(k.has_parent_box, k.parent_box, true, {C.c.x - C.r, C.c.y - C.r, C.c.x + C.r, C.c.y + C.r})) return;
        auto add = [&](Vec wall, Vec copper, double weight) {
            if (weight <= limit_ + kTol && clear(wall, copper))
                add_straight(tangent_node(ci, wall), g, wall, copper, weight, C.face, -1, k.piece);
        };
        const kicad::Circle hole{C.c, C.r};
        const bool slot = C.side.x != 0 || C.side.y != 0;
        const Vec start = C.c + C.offset + C.side, end = C.c + C.offset - C.side;
        KicadArc cap{};
        if (slot) {
            cap.c = C.c;
            cap.start = kicad::angle_of_deg(start - C.c);
            cap.end = kicad::angle_of_deg(end - C.c);
            if (cap.end < cap.start) cap.end += 360;
        }
        for (const auto& pc : k.circle ? kicad::circle_hole({k.a, k.r}, hole, limit_) : kicad::segment_hole({k.a, k.b, 2 * k.r}, hole, limit_)) {
            // The rounded point also determines the angle on the arc (ConnectChildren).
            const Vec wall = C.kicad_wall ? pc.k2 : pc.a2;
            if (slot && kicad::angle_in_arc(cap, wall) >= cap.end) continue;
            add(wall, C.kicad_wall ? pc.k1 : pc.a1, pc.weight);
        }
        // KiCad holds the ends of the slot's sides as points too, whatever the arc offers.
        if (!slot) return;
        for (Vec p : {start, end})
            for (const auto& pc : kicad_point_links(k, p)) add(pc.a2, pc.a1, pc.weight);
    }

    void edges_circle_core(int ci, int g, const Core& k) {
        if (surface_.kicad) return edges_circle_core_kicad(ci, g, k);
        const Circle& C = circles_[static_cast<std::size_t>(ci)];
        {
            // Tangents from the core's ends, stopped at the conductor.
            for (Vec e : {k.a, k.b}) {
                Vec t[2];
                const int n = point_tangents(e, C.c, C.r, t);
                for (int i = 0; i < n; ++i) {
                    if (!C.angle_on(angle_of(t[i] - C.c))) continue;
                    const double d = length(e - t[i]);
                    if (d <= k.r) continue;
                    const Vec at = e + unit(t[i] - e) * k.r;
                    if (closest_point_segment(at, k.a, k.b).dist < k.r - kTol) continue;  // the line leaves through the capsule's side
                    if (usable(t[i], at, d - k.r)) add_straight(tangent_node(ci, t[i]), g, t[i], at, d - k.r, C.face);
                }
            }
            // Perpendicular to the core's side: leaving the circle tangentially where its radius
            // runs along the core, so the tangent line meets the core at a right angle.
            const Vec d = k.b - k.a;
            if (length(d) <= 0) return;
            const Vec u = unit(d);
            for (double sgn : {1.0, -1.0}) {
                const Vec t = C.c + u * (C.r * sgn);
                if (!C.angle_on(angle_of(t - C.c))) continue;
                const double s = dot(t - k.a, u);
                if (s <= 0 || s >= length(d)) continue;
                const Vec foot = k.a + u * s;
                const double dist = length(t - foot);
                if (dist <= k.r) continue;
                const Vec at = foot + unit(t - foot) * k.r;
                if (usable(t, at, dist - k.r)) add_straight(tangent_node(ci, t), g, t, at, dist - k.r, C.face);
            }
        }
    }

    // KiCad's arc tracks (KiCad's model only): KiCad's own candidate connections from each arc
    // to every other conductor's shapes and to the board edge's points, kept where clear, as
    // KiCad's GeneratePaths keeps them. Pairs are first sifted as KiCad sifts them: by the
    // distance between the shapes' positions against the limit plus both radii.
    bool may_link(int g, int h) const {  // a network built for some pairs links only those
        if (partners_.empty()) return true;
        const auto& p = partners_[static_cast<std::size_t>(g)];
        return std::find(p.begin(), p.end(), h) != p.end();
    }
    // KiCad's candidate connections between a core and a point of the board's edge.
    std::vector<kicad::Connection> kicad_point_links(const Core& k, Vec p) const {
        return k.circle ? kicad::circle_point({k.a, k.r}, p, limit_) : kicad::segment_point({k.a, k.b, 2 * k.r}, p, limit_);
    }
    // KiCad's candidate connections between two cores, after KiCad's sifting by parent box,
    // position and radius.
    std::vector<kicad::Connection> kicad_links(const Core& x, const Core& y) const {
        if (!kicad_parents_near(x.has_parent_box, x.parent_box, y.has_parent_box, y.parent_box)) return {};
        const bool cx = x.circle, cy = y.circle;
        const kicad::Segment sx{x.a, x.b, 2 * x.r}, sy{y.a, y.b, 2 * y.r};
        const kicad::Circle ox{x.a, x.r}, oy{y.a, y.r};
        const Vec px = cx ? ox.c : kicad::position_of(sx), py = cy ? oy.c : kicad::position_of(sy);
        const double rx = cx ? std::trunc(ox.r) : kicad::radius_of(sx), ry = cy ? std::trunc(oy.r) : kicad::radius_of(sy);
        const double t = limit_ + rx + ry;
        if (dot(px - py, px - py) > t * t) return {};
        if (cx && cy) return kicad::circle_circle(ox, oy, limit_);
        if (cx) return kicad::circle_segment(ox, sy, limit_);
        if (cy) return kicad::segment_circle(sx, oy, limit_);
        return kicad::segment_segment(sx, sy, limit_);
    }
    void add_connections(int g, int h, const std::vector<kicad::Connection>& pcs, int f, int pg = -1, int ph = -1) {
        for (const kicad::Connection& pc : pcs)
            if (usable(pc.a1, pc.a2, pc.weight)) add_straight(g, h, pc.a1, pc.a2, pc.weight, f, pg, ph);
    }
    void edges_kicad_arcs(int f) {
        const auto F = static_cast<std::size_t>(f);
        auto near_enough = [&](Vec p, double r1, Vec q, double r2) {
            const double t = limit_ + r1 + r2;
            return dot(p - q, p - q) <= t * t;
        };
        for (std::size_t g = 0; g < groups_.size(); ++g)
            for (const ArcRef& ar : groups_[g].arcs[F]) {
                const Piece* pa = ar.p;
                const KicadArc& A = pa->arc;
                const int gi = static_cast<int>(g);
                // Other conductors' segments and circles.
                near_cores(f, A.c.x - A.r, A.c.y - A.r, A.c.x + A.r, A.c.y + A.r, A.width / 2 + limit_ + kTol, [&](const CoreRef& y) {
                    if (y.g == gi || !may_link(gi, y.g)) return;
                    const Core& c = *y.c;
                    if (!kicad_parents_near(pa->has_parent_box, pa->parent_box, c.has_parent_box, c.parent_box)) return;
                    if (c.circle) {
                        const kicad::Circle k{c.a, c.r};
                        if (near_enough(A.c, A.r, k.c, std::trunc(k.r)))
                            add_connections(gi, y.g, kicad::arc_circle(A, k, limit_), f, ar.piece, c.piece);
                    } else {
                        const kicad::Segment k{c.a, c.b, 2 * c.r};
                        if (near_enough(A.c, A.r, kicad::position_of(k), kicad::radius_of(k)))
                            add_connections(gi, y.g, kicad::arc_segment(A, k, limit_), f, ar.piece, c.piece);
                    }
                });
                // The board edge's points.
                for (const Point& pt : points_) {
                    const Node& P = nodes_[static_cast<std::size_t>(pt.node)];
                    if (P.face != f || !near_enough(A.c, A.r, P.at, 0)) continue;
                    add_connections(gi, pt.node, kicad::arc_point(A, P.at, limit_), f, ar.piece, -1);
                }
            }
        // Curved walls (circle atoms) within reach: KiCad connects an arc to them its own way,
        // which isn't reproduced here (Network::kicad_unreached).
        for (std::size_t g = 0; g < groups_.size(); ++g)
            for (const ArcRef& ar : groups_[g].arcs[F]) {
                const KicadArc& A = ar.p->arc;
                for (const Circle& w : circles_)
                    if (w.face == f && near_enough(A.c, A.r + A.width / 2, w.c, w.r)) {
                        // CU_SHAPE_ARC::Paths(BE_SHAPE_CIRCLE) tests the arc
                        // against its own outer circle and end caps. If none of
                        // those gives a path, there is no connection left to
                        // check. A slot end also tests its two endpoints.
                        if (w.side.x == 0 && w.side.y == 0 &&
                            kicad::arc_circle(A, {A.c, A.r + A.width / 2}, limit_).empty() &&
                            kicad::arc_circle(A, {A.p0, A.width / 2}, limit_).empty() &&
                            ((A.p0.x == A.p1.x && A.p0.y == A.p1.y) ||
                             kicad::arc_circle(A, {A.p1, A.width / 2}, limit_).empty()))
                            continue;
                        ++unreached_;
                        break;
                    }
            }
        // Arcs of two conductors, swept by x (sifted pairs are no further apart in x than the
        // limit plus both radii). KiCad takes a pair in an order of its own; this takes the
        // earlier conductor's arc first.
        std::vector<std::pair<int, ArcRef>> all;
        for (std::size_t g = 0; g < groups_.size(); ++g)
            for (const ArcRef& ar : groups_[g].arcs[F]) all.emplace_back(static_cast<int>(g), ar);
        std::sort(all.begin(), all.end(), [](const auto& x, const auto& y) {
            const double kx = x.second.p->arc.c.x - x.second.p->arc.r, ky = y.second.p->arc.c.x - y.second.p->arc.r;
            return kx != ky ? kx < ky : x.first != y.first ? x.first < y.first : x.second.p < y.second.p;
        });
        for (std::size_t i = 0; i < all.size(); ++i) {
            const KicadArc& A = all[i].second.p->arc;
            for (std::size_t j = i + 1; j < all.size(); ++j) {
                const KicadArc& B = all[j].second.p->arc;
                if (B.c.x - B.r > A.c.x + A.r + limit_) break;
                auto [g, h] = std::pair{all[i].first, all[j].first};
                if (g == h || !may_link(g, h) || !near_enough(A.c, A.r, B.c, B.r)) continue;
                if (!kicad_parents_near(all[i].second.p->has_parent_box, all[i].second.p->parent_box,
                                        all[j].second.p->has_parent_box, all[j].second.p->parent_box))
                    continue;
                if (g < h) add_connections(g, h, kicad::arc_arc(A, B, limit_), f, all[i].second.piece, all[j].second.piece);
                else add_connections(h, g, kicad::arc_arc(B, A, limit_), f, all[j].second.piece, all[i].second.piece);
            }
        }
    }

    void edges_on_face(int f) {
        const auto F = static_cast<std::size_t>(f);
        // Conductor to conductor. One inside the other's polygon (its edges may all have been
        // pruned), then straight between cores near each other.
        for (std::size_t g = 0; g < groups_.size(); ++g)
            for (const auto* poly : groups_[g].polys[F]) {
                double x0 = kInf, y0 = kInf, x1 = -kInf, y1 = -kInf;
                for (Vec v : *poly) {
                    x0 = std::min(x0, v.x);
                    y0 = std::min(y0, v.y);
                    x1 = std::max(x1, v.x);
                    y1 = std::max(y1, v.y);
                }
                if (surface_.kicad) continue;  // KiCad has no inside: only shapes' edges meet
                near_cores(f, x0, y0, x1, y1, 0, [&](const CoreRef& r) {
                    if (static_cast<std::size_t>(r.g) != g && inside(*poly, r.c->a)) link(static_cast<int>(g), r.g, r.c->a, r.c->a, 0, f);
                });
            }
        // Straight between cores near each other: crossing a conductor is free, so of the links
        // between two only the shortest clear one matters.
        struct Cand {
            int g, h;
            double len;
            Vec pa, pb;
            std::uint32_t xi, yi;  // the two cores (indices into refs_)
            int px = -1, py = -1;  // conductor piece indices
        };
        auto make = [&](std::uint32_t xi, std::uint32_t yi, Cand& out) {
            const CoreRef &x = refs_[xi], &y = refs_[yi];
            const Core &cx = *x.c, &cy = *y.c;
            if (surface_.kicad) {
                // KiCad's candidate connection between the two shapes (at most one), never
                // shorter than their gap, so the box test above still holds.
                const std::vector<kicad::Connection> pcs = kicad_links(cx, cy);
                if (pcs.empty()) return false;
                const kicad::Connection* m = &pcs.front();
                for (const auto& pc : pcs)
                    if (pc.weight < m->weight) m = &pc;
                out = {x.g, y.g, m->weight, m->a1, m->a2, xi, yi, cx.piece, cy.piece};
                return true;
            }
            const Closest k = closest_segments(cx.a, cx.b, cy.a, cy.b);
            const double len = std::max(0.0, k.dist - cx.r - cy.r);
            if (len > limit_ + kTol) return false;
            const Vec u = unit(k.pb - k.pa);
            out = {x.g, y.g, len, k.pa + u * std::min(cx.r, k.dist), k.pb - u * std::min(cy.r, k.dist), xi, yi, cx.piece, cy.piece};
            return true;
        };
        // Taken in core order (x, then y), the first of equally short links: the least
        // (len, x, y), so the cores can be met in any order.
        auto before = [](const Cand& p, const Cand& q) { return std::tie(p.len, p.xi, p.yi) < std::tie(q.len, q.xi, q.yi); };
        std::vector<std::size_t> start(groups_.size() + 1, refs_.size());  // each group's run in refs_
        for (std::size_t i = refs_.size(); i-- > 0;) start[static_cast<std::size_t>(refs_[i].g)] = i;
        for (std::size_t g = groups_.size(); g-- > 0;) start[g] = std::min(start[g], start[g + 1]);
        std::vector<int> slot(groups_.size(), -1);
        std::vector<Cand> best;
        std::vector<char> partner(groups_.size(), 1);  // may g link to h?
        for (std::size_t g = 0; g < groups_.size(); ++g) {
            const std::size_t from = start[g], to = start[g + 1];
            if (!partners_.empty()) {
                std::fill(partner.begin(), partner.end(), char{0});
                for (int h : partners_[g]) partner[static_cast<std::size_t>(h)] = 1;
            }
            // The best link to each later group h. A core can't beat the best so far to h if
            // its box is further away.
            for (std::size_t i = from; i < to; ++i) {
                const CoreRef& x = refs_[i];
                if (x.f != f) continue;
                const Core& cx = *x.c;
                near_cores(
                    f, std::min(cx.a.x, cx.b.x), std::min(cx.a.y, cx.b.y), std::max(cx.a.x, cx.b.x), std::max(cx.a.y, cx.b.y), cx.r + limit_ + kTol,
                    [&](const CoreRef& y) {
                        if (y.g <= x.g || !partner[static_cast<std::size_t>(y.g)]) return;
                        int& sl = slot[static_cast<std::size_t>(y.g)];
                        if (sl >= 0) {
                            const Core& cy = *y.c;
                            const double dx = std::max({0.0, std::min(cy.a.x, cy.b.x) - std::max(cx.a.x, cx.b.x), std::min(cx.a.x, cx.b.x) - std::max(cy.a.x, cy.b.x)});
                            const double dy = std::max({0.0, std::min(cy.a.y, cy.b.y) - std::max(cx.a.y, cx.b.y), std::min(cx.a.y, cx.b.y) - std::max(cy.a.y, cy.b.y)});
                            if (std::hypot(dx, dy) - cx.r - cy.r > best[static_cast<std::size_t>(sl)].len) return;
                        }
                        Cand c;
                        if (!make(static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(&y - refs_.data()), c)) return;
                        if (sl < 0) {
                            sl = static_cast<int>(best.size());
                            best.push_back(c);
                        } else if (before(c, best[static_cast<std::size_t>(sl)])) {
                            best[static_cast<std::size_t>(sl)] = c;
                        }
                    },
                    x.g + 1, false);
            }
            std::sort(best.begin(), best.end(), [](const Cand& p, const Cand& q) { return p.h < q.h; });
            std::vector<int> blocked;
            for (const Cand& c : best) {
                if (usable(c.pa, c.pb, c.len)) add_straight(c.g, c.h, c.pa, c.pb, c.len, f, c.px, c.py);
                else blocked.push_back(c.h);
                slot[static_cast<std::size_t>(c.h)] = -1;
            }
            best.clear();
            // Where the best is blocked: every link to those h, tried shortest first.
            if (!blocked.empty()) {
                std::vector<char> want(groups_.size(), 0);
                for (int h : blocked) want[static_cast<std::size_t>(h)] = 1;
                std::vector<Cand> all;
                for (std::size_t i = from; i < to; ++i) {
                    const CoreRef& x = refs_[i];
                    if (x.f != f) continue;
                    const Core& cx = *x.c;
                    near_cores(
                        f, std::min(cx.a.x, cx.b.x), std::min(cx.a.y, cx.b.y), std::max(cx.a.x, cx.b.x), std::max(cx.a.y, cx.b.y), cx.r + limit_ + kTol,
                        [&](const CoreRef& y) {
                            if (!want[static_cast<std::size_t>(y.g)]) return;
                            Cand c;
                            if (make(static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(&y - refs_.data()), c)) all.push_back(c);
                        },
                        blocked.front(), false, blocked.back());
                }
                std::sort(all.begin(), all.end(), [&](const Cand& p, const Cand& q) { return p.h < q.h || (p.h == q.h && before(p, q)); });
                for (std::size_t k = 0; k < all.size();) {
                    std::size_t e = k;
                    bool done = false;
                    for (; e < all.size() && all[e].h == all[k].h; ++e) {
                        if (done || !usable(all[e].pa, all[e].pb, all[e].len)) continue;
                        add_straight(all[e].g, all[e].h, all[e].pa, all[e].pb, all[e].len, f, all[e].px, all[e].py);
                        done = true;
                    }
                    k = e;
                }
            }
        }
        edges_kicad_arcs(f);
        // Point atoms.
        for (std::size_t i = 0; i < points_.size(); ++i) {
            const Point& pt = points_[i];
            const int pn = pt.node;
            const Node& P = nodes_[static_cast<std::size_t>(pn)];
            if (P.face != f) continue;
            const Vec p = P.at;
            edges_point_groups(pt, p, f);
            for (std::size_t j = i + 1; j < points_.size(); ++j) {
                const Point& qt = points_[j];
                const Node& Q = nodes_[static_cast<std::size_t>(qt.node)];
                if (Q.face != f) continue;
                if (!locally_supporting(pt, p, Q.at) || !locally_supporting(qt, Q.at, p)) continue;
                if (usable_edge(p, Q.at)) add_straight(pn, qt.node, p, Q.at, length(Q.at - p), f);
            }
            for (std::size_t c = 0; c < circles_.size(); ++c) {
                if (circles_[c].face != f) continue;
                Vec t[2];
                const int n = point_tangents(p, circles_[c].c, circles_[c].r, t);
                for (int k = 0; k < n; ++k) {
                    if (!circles_[c].angle_on(angle_of(t[k] - circles_[c].c))) continue;
                    if (!locally_supporting(pt, p, t[k])) continue;
                    if (usable_edge(p, t[k])) add_straight(pn, tangent_node(static_cast<int>(c), t[k]), p, t[k], length(t[k] - p), f);
                }
            }
        }
        // Circle atoms: to conductors and to each other (the four common tangents).
        for (std::size_t c = 0; c < circles_.size(); ++c) {
            if (circles_[c].face != f) continue;
            edges_circle_groups(static_cast<int>(c));
            for (std::size_t e = c + 1; e < circles_.size(); ++e) {
                if (circles_[e].face != f) continue;
                const Circle &A = circles_[c], &B = circles_[e];
                if (surface_.kicad && A.kicad_wall && A.loop == B.loop) {
                    // The two ends of one slot. KiCad's sides run between the ends of the arcs. The
                    // circles' tangents are some nm away and can cross those sides.
                    for (double s : {1.0, -1.0}) {
                        const Vec pa = A.c + A.offset + A.side * s, pb = B.c + B.offset - B.side * s;
                        if (usable_edge(pa, pb))
                            add_straight(tangent_node(static_cast<int>(c), pa), tangent_node(static_cast<int>(e), pb), pa, pb, length(pb - pa), f);
                    }
                    continue;
                }
                const double d = length(B.c - A.c), phi = angle_of(B.c - A.c);
                for (int inner = 0; inner < 2; ++inner) {
                    const double rr = inner ? A.r + B.r : A.r - B.r;
                    if (d <= std::abs(rr)) continue;
                    const double al = std::acos(rr / d);
                    for (double s : {1.0, -1.0}) {
                        const Vec n = dir(phi + s * al);
                        const Vec pa = A.c + n * A.r, pb = B.c + n * (inner ? -B.r : B.r);
                        if (!A.angle_on(angle_of(pa - A.c)) || !B.angle_on(angle_of(pb - B.c))) continue;
                        if (usable_edge(pa, pb))
                            add_straight(tangent_node(static_cast<int>(c), pa), tangent_node(static_cast<int>(e), pb), pa, pb, length(pb - pa), f);
                    }
                }
            }
        }
    }

    // ---- Walls ----

    // Where a path can come from to a wall on one face: a point atom, a circle atom (leaving it
    // along a tangent) or a conductor.
    struct End {
        enum Kind { kPoint, kCircle, kGroup } kind;
        int id;    // node (point, conductor) or circle index
        Vec p;     // the point atom's position
        int loop = -1, vertex = -1;  // a point atom on a wall loop: where it is a corner
        bool fixed_only = false;     // an arc join has no straight leg on the face
    };

    std::vector<End> wall_ends(int f, int loop) {
        std::vector<End> out;
        for (const Point& p : points_) {
            const Node& n = nodes_[static_cast<std::size_t>(p.node)];
            if (n.face == f) out.push_back({End::kPoint, p.node, n.at, p.loop, p.vertex});
        }
        for (const Rim& rim : arc_rims_) {
            const Circle& c = circles_[static_cast<std::size_t>(rim.circle)];
            if (c.face == f && c.loop == loop)
                out.push_back({End::kPoint, tangent_node(rim.circle, rim.at), rim.at, loop, rim.vertex, true});
        }
        for (std::size_t c = 0; c < circles_.size(); ++c)
            if (circles_[c].face == f && circles_[c].loop != loop) out.push_back({End::kCircle, static_cast<int>(c), {}});
        for (std::size_t g = 0; g < groups_.size(); ++g)
            if (groups_[g].on(f)) out.push_back({End::kGroup, static_cast<int>(g), {}});
        return out;
    }

    // One convex part of an end's length to a point of a wall piece, over the arclength range
    // [lo, hi]: one core of a conductor, a stretch of the piece inside one of its polygons
    // (length 0 there), or an end that is convex as a whole (a point, a circle).
    //   lb: the least the length can be anywhere on the piece.
    //   [i0, i1]: the arclengths where it can be as little as lb. Outside, it grows by at
    //   least as much as the point moves away, which is as much as the wall step can save: a
    //   core's ends projected onto a straight piece, widened by lb + r (the distance to a point
    //   s along the wall from that projection is at least s - r). Everywhere, for an arc.
    //   [c0, c1]: from the first to the last place in the range whose straight way to the
    //   copper was tested and is clear (none where c0 > c1); set by reachable() only.
    struct WallCand {
        enum Kind { kWhole, kCore, kInside } kind = kWhole;
        Core core;
        double lo = 0, hi = 0, lb = 0, i0 = -kInf, i1 = kInf;
        double c0 = kInf, c1 = -kInf;
    };

    // Both faces have the same obstacles. A corner's reachable ranges on one
    // wall piece depend only on its position and the interval searched (the
    // whole piece or a fixed end). Cache the ranges, never the graph nodes.
    using PointRanges = std::map<std::tuple<double, double, double, double>, std::vector<WallCand>>;

    // A group's copper on one face near a wall piece.
    //   cores: those that can be nearest to some point of the piece within the limit: their
    //   distance to the piece is at most both the limit and the most any core is from all of it.
    //   polys: the polygons whose box meets the piece's.
    //   least, omitted: the least distance of any core to the piece, and of any core that is
    //   within the limit and not in `cores`.
    //   all: every core within the limit and polygon as reachable() leaves them, made when first
    //   needed. The nearest copper is not enough where something in the way cuts it off from
    //   the wall: then copper further away gives the crossing.
    struct Local {
        std::vector<Core> cores;
        std::vector<const std::vector<Vec>*> polys;
        double least = kInf, omitted = kInf;
        std::unique_ptr<std::vector<WallCand>> all;
    };
    mutable std::map<const std::vector<Vec>*, Box> poly_box_;
    const Box& poly_box(const std::vector<Vec>* poly) const {
        auto [it, fresh] = poly_box_.try_emplace(poly);
        if (fresh)
            for (Vec v : *poly) it->second.add(v, 0);
        return it->second;
    }
    Local local_group(const Group& g, int f, const WallPiece& w) const {
        Local out;
        const Box pb = piece_box(w);
        for (const auto* poly : g.polys[f]) {
            if (poly_box(poly).gap(pb) <= kTol) out.polys.push_back(poly);
        }
        const Vec w0 = w.at(0);
        double cap = limit_;
        std::vector<double> lb(g.cores[f].size());
        for (std::size_t k = 0; k < g.cores[f].size(); ++k) {
            const Core& c = g.cores[f][k];
            lb[k] = w.distance(c.a, c.b) - c.r;
            cap = std::min(cap, closest_point_segment(w0, c.a, c.b).dist - c.r + w.len);
        }
        for (std::size_t k = 0; k < g.cores[f].size(); ++k) {
            out.least = std::min(out.least, std::max(0.0, lb[k]));
            if (lb[k] <= cap + kTol) {
                out.cores.push_back(g.cores[f][k]);
            } else if (lb[k] <= limit_ + kTol) {
                out.omitted = std::min(out.omitted, std::max(0.0, lb[k]));
            }
        }
        if (!out.polys.empty()) out.least = 0;
        return out;
    }

    // The length from the end to x on face f (infinite where it can't be reached straight);
    // `local`, for a group, is its copper near the piece x is on.
    double end_length(const End& e, int f, Vec x, const Local* local = nullptr) const {
        switch (e.kind) {
        case End::kPoint: return length(x - e.p);
        case End::kCircle: {
            const Circle& C = circles_[static_cast<std::size_t>(e.id)];
            const double d = length(x - C.c);
            if (d < C.r - kTol) return kInf;
            return std::sqrt(std::max(0.0, d * d - C.r * C.r));
        }
        case End::kGroup:
            return local ? group_reach(local->cores, local->polys, x).first : group_reach(groups_[static_cast<std::size_t>(e.id)], f, x).first;
        }
        return kInf;
    }

    // A lower bound of end_length over a wall piece.
    double end_bound(const End& e, int f, const WallPiece& w) const {
        switch (e.kind) {
        case End::kPoint: return w.distance(e.p);
        case End::kCircle: {
            const Circle& C = circles_[static_cast<std::size_t>(e.id)];
            return std::max(0.0, w.distance(C.c) - C.r);
        }
        case End::kGroup: return piece_box(w).gap(face_box_[static_cast<std::size_t>(e.id)][f]);
        }
        return kInf;
    }

    // The ways the end reaches x on face f in a straight line: (node, point left from, length).
    struct Leg {
        int node;
        Vec from;
        double len;
    };
    void end_legs(const End& e, int f, Vec x, std::vector<Leg>& out) {
        switch (e.kind) {
        case End::kPoint: out.push_back({e.id, e.p, length(x - e.p)}); break;
        case End::kCircle: {
            const Circle& C = circles_[static_cast<std::size_t>(e.id)];
            Vec t[2];
            const int n = point_tangents(x, C.c, C.r, t);
            for (int i = 0; i < n; ++i)
                if (C.angle_on(angle_of(t[i] - C.c)) && clear(t[i], x)) out.push_back({tangent_node(e.id, t[i]), t[i], length(x - t[i])});
            break;
        }
        case End::kGroup: {
            const auto [len, at] = group_reach(groups_[static_cast<std::size_t>(e.id)], f, x);
            out.push_back({e.id, at, len});
            break;
        }
        }
    }

    // The arclength range of an end on a piece: the whole piece, or only the corner when the
    // end is that corner of this loop (a path that turns there and goes over the wall).
    static bool end_range(const End& e, int loop, const Loop& L, std::size_t i, bool fixed, double& lo, double& hi) {
        lo = 0;
        hi = L.pieces[i].len;
        if (!fixed) return !e.fixed_only;
        if (e.kind != End::kPoint || e.loop != loop) return false;
        const auto n = L.pieces.size(), v = static_cast<std::size_t>(e.vertex);
        if (i == v) {
            hi = 0;
            return true;
        }
        if ((i + 1) % n == v) {
            lo = hi;
            return true;
        }
        return false;
    }

    // Wall crossings between the same two nodes: only the shortest (the first of equals) can be
    // on a path, so only it is kept. Dijkstra relaxes strictly, so among parallel edges the
    // first shortest was the one a path took; nothing else depends on edge order.
    struct WallEdge {
        int a, b;
        double cost;
        std::vector<Step> steps;
    };
    std::vector<WallEdge> wall_kept_;
    std::unordered_map<std::uint64_t, std::size_t> wall_at_;
    void add_wall_edge(int a, int b, double cost, std::vector<Step>&& steps) {
        const auto lo = static_cast<std::uint64_t>(std::min(a, b)), hi = static_cast<std::uint64_t>(std::max(a, b));
        const auto [it, fresh] = wall_at_.try_emplace(lo << 32 | hi, wall_kept_.size());
        if (fresh) {
            wall_kept_.push_back({a, b, cost, std::move(steps)});
        } else if (cost < wall_kept_[it->second].cost) {
            wall_kept_[it->second] = {a, b, cost, std::move(steps)};
        }
    }

    // No crossing between these ends is of use unless it is shorter than this: the limit, or the
    // crossing kept between their nodes (a circle's node is only known once crossed).
    double wall_cutoff(const End& ea, const End& eb) const {
        if (ea.kind == End::kCircle || eb.kind == End::kCircle) return limit_ + kTol;
        const auto lo = static_cast<std::uint64_t>(std::min(ea.id, eb.id)), hi = static_cast<std::uint64_t>(std::max(ea.id, eb.id));
        const auto it = wall_at_.find(lo << 32 | hi);
        return it == wall_at_.end() ? limit_ + kTol : std::min(limit_ + kTol, wall_kept_[it->second].cost);
    }

    void wall_edges() {
        wall_edges_found();
        for (const WallEdge& e : wall_kept_) add_edge(e.a, e.b, e.cost, e.steps);
        wall_kept_.clear();
        wall_at_.clear();
    }

    // Cut a wall at each intersection before minimising the crossing. If the minimum
    // is in a void, the nearest point on the remaining wall can be an intersection.
    // Each missing stretch separates two spans. A crossing must stay on one span,
    // including when it passes the start of the loop.
    struct WallSpan {
        double lo, hi;
        int region;
    };
    struct ExposedWall {
        std::vector<std::vector<WallSpan>> spans;
        int gaps = 0;
    };
    ExposedWall exposed_wall(std::size_t li) const {
        ExposedWall out;
        if (!loop_overlaps_[li]) return out;
        const int ob = loop_obstacle_[li];
        for (const WallPiece& w : loops_[li].pieces) {
            auto& spans = out.spans.emplace_back();
            std::vector<double> ts{0, 1};
            const Box box = piece_box(w);
            for (std::size_t j = 0; j < loops_.size(); ++j) {
                if (j == li || !loop_overlaps_[j]) continue;
                for (const WallPiece& other : loops_[j].pieces) {
                    if (box.gap(piece_box(other)) > kTol) continue;
                    const Arc& c = other.circle;
                    const BoundaryRun r{other.arc, other.at(0), other.at(other.len), c.c, c.r, c.a0, c.sweep};
                    if (w.arc) arc_meet_run(w.circle, r, ts);
                    else meet_run_params(w.a, w.at(w.len), r, ts);
                }
            }
            if (w.cw)
                for (double& t : ts) t = 1 - t;
            std::sort(ts.begin(), ts.end());
            for (std::size_t i = 1; i < ts.size(); ++i) {
                const double lo = ts[i - 1] * w.len, hi = ts[i] * w.len;
                if (hi <= lo) continue;
                const Vec mid = w.at((lo + hi) / 2);
                if ((ob >= 0 && outside_outline_geom(surface_, use_outline_runs_, mid)) || in_other_surface_obstacle(mid, ob))
                    ++out.gaps;
                else
                    spans.push_back({lo, hi, out.gaps});
            }
        }
        return out;
    }

    void wall_edges_found() {
        const double T = surface_.thickness;
        for (std::size_t li = 0; li < loops_.size(); ++li) {
            const Loop& L = loops_[li];
            const int loop = static_cast<int>(li);
            const ExposedWall wall = exposed_wall(li);
            const std::vector<End> ends[2] = {wall_ends(0, loop), wall_ends(1, loop)};
            // Lower bounds of each end's straight length to each piece.
            const std::size_t np = L.pieces.size();
            // For groups, tighter: each group's nearest core within the limit of each piece
            // (from the grid), or 0 where one of its polygons' boxes meets the piece's.
            std::vector<std::vector<std::pair<int, double>>> core_near[2];
            for (int f = 0; f < 2; ++f) {
                core_near[f].resize(np);
                for (std::size_t i = 0; i < np; ++i) {
                    const WallPiece& w = L.pieces[i];
                    const Box pb = piece_box(w);
                    auto& out = core_near[f][i];
                    near_cores(f, pb.x0, pb.y0, pb.x1, pb.y1, limit_ + kTol, [&](const CoreRef& r) {
                        out.emplace_back(r.g, std::max(0.0, w.distance(r.c->a, r.c->b) - r.c->r));
                    });
                    std::sort(out.begin(), out.end());
                    // Keep each group's least.
                    out.erase(std::unique(out.begin(), out.end(), [](const auto& x, const auto& y) { return x.first == y.first; }), out.end());
                }
            }
            auto group_bound = [&](int g, int f, std::size_t i) {
                const WallPiece& w = L.pieces[i];
                const double coarse = end_bound({End::kGroup, g, {}}, f, w);
                if (coarse > limit_ + kTol) return coarse;
                const Box pb = piece_box(w);
                for (const auto* poly : groups_[static_cast<std::size_t>(g)].polys[f]) {
                    if (poly_box(poly).gap(pb) <= kTol) return 0.0;
                }
                const auto& cn = core_near[f][i];
                const auto it = std::lower_bound(cn.begin(), cn.end(), std::pair<int, double>{g, -kInf});
                return it != cn.end() && it->first == g ? std::max(coarse, it->second) : std::max(coarse, 2 * limit_ + 1);
            };
            std::vector<double> bound[2];
            for (int f = 0; f < 2; ++f)
                for (const End& e : ends[f])
                    for (std::size_t i = 0; i < np; ++i)
                        bound[f].push_back(e.kind == End::kGroup ? group_bound(e.id, f, i) : end_bound(e, f, L.pieces[i]));
            // A piece no path within the limit can reach: from the source or a bridge, and on to
            // the target or a bridge (by boxes, either face).
            std::vector<char> far(np, 0);
            for (std::size_t i = 0; i < np; ++i) {
                const Box pb = piece_box(L.pieces[i]);
                auto gap_to = [&](std::size_t g) { return std::min(pb.gap(face_box_[g][0]), pb.gap(face_box_[g][1])); };
                double bridge = kInf;
                for (std::size_t g = network_ ? 0 : 2; g < groups_.size(); ++g) bridge = std::min(bridge, gap_to(g));
                far[i] = network_ ? 2 * bridge > limit_ + kTol
                                  : std::min(gap_to(0), bridge) + std::min(gap_to(1), bridge) > limit_ + kTol;
            }
            std::vector<PointRanges> point_ranges(np);
            // Each group end's copper near each piece, made when first needed.
            std::vector<std::unique_ptr<Local>> near[2] = {std::vector<std::unique_ptr<Local>>(ends[0].size() * np),
                                                           std::vector<std::unique_ptr<Local>>(ends[1].size() * np)};
            auto local = [&](int f, std::size_t e, std::size_t p) -> Local* {
                const End& end = ends[f][e];
                if (end.kind != End::kGroup) return nullptr;
                auto& slot = near[f][e * np + p];
                if (!slot) slot = std::make_unique<Local>(local_group(groups_[static_cast<std::size_t>(end.id)], f, L.pieces[p]));
                return slot.get();
            };
            for (std::size_t i = 0; i < np; ++i)
                for (std::size_t j = 0; j < np; ++j)
                    for (int wrap = -1; wrap <= 1; ++wrap) {
                        if (far[i] || far[j]) continue;
                        const WallPiece &A = L.pieces[i], &B = L.pieces[j];
                        // ds = (B.start + s2) - (A.start + s1) + wrap * perimeter.
                        const double base = B.start - A.start + wrap * L.perimeter;
                        const double dlo = base - A.len, dhi = base + B.len;
                        const double dmin = dlo <= 0 && dhi >= 0 ? 0 : std::min(std::abs(dlo), std::abs(dhi));
                        const double across = std::sqrt(dmin * dmin + T * T);
                        if (across > limit_ + kTol) continue;
                        for (std::size_t a = 0; a < ends[0].size(); ++a) {
                            const double ba = bound[0][a * np + i];
                            if (ba + across > limit_ + kTol) continue;
                            for (std::size_t b = 0; b < ends[1].size(); ++b) {
                                if (ba + across + bound[1][b * np + j] > limit_ + kTol) continue;
                                const End &ea = ends[0][a], &eb = ends[1][b];
                                if (ea.kind == End::kGroup && eb.kind == End::kGroup && ea.id == eb.id) continue;
                                if (ba + across + bound[1][b * np + j] >= wall_cutoff(ea, eb)) continue;
                                for (int fa = 0; fa < 2; ++fa)
                                    for (int fb = 0; fb < 2; ++fb) {
                                        double lo1, hi1, lo2, hi2;
                                        if (!end_range(ea, loop, L, i, fa, lo1, hi1) || !end_range(eb, loop, L, j, fb, lo2, hi2)) continue;
                                        Local *na = local(0, a, i), *nb = local(1, b, j);
                                        if (wall.spans.empty()) {
                                            cross_wall(ea, eb, A, B, base, lo1, hi1, lo2, hi2, na, nb, point_ranges[i], point_ranges[j]);
                                            continue;
                                        }
                                        for (const WallSpan& x : wall.spans[i])
                                            for (const WallSpan& y : wall.spans[j]) {
                                                if (x.region != y.region + wrap * wall.gaps) continue;
                                                if (x.hi < lo1 || x.lo > hi1 || y.hi < lo2 || y.lo > hi2) continue;
                                                cross_wall(ea, eb, A, B, base, std::max(x.lo, lo1), std::min(x.hi, hi1),
                                                           std::max(y.lo, lo2), std::min(y.hi, hi2), na, nb, point_ranges[i], point_ranges[j]);
                                            }
                                    }
                            }
                        }
                    }
        }
    }

    // The arclengths in [lo, hi] of wall piece W from which the straight way to the capsule
    // (a, b, r) does not go into the void behind W, as ranges on each of which the distance to
    // the capsule is convex, each given to `fn(lo, hi)`. False if they are not all of [lo, hi].
    //   A straight piece: the distance is convex on all of it. Copper that is partly behind it
    //   is reached from where the piece runs over the copper, and from the side where the
    //   nearest copper is in front; copper fully behind it only from the first.
    //   An arc round a void: the distance is convex just where the nearest point is in
    //   front of the arc's tangent. That changes only where the tangent goes through an end of
    //   the core or is square to it, and at the ends of the arc's runs over the copper.
    template <class F>
    static bool wall_ranges(const WallPiece& W, Vec a, Vec b, double r, double lo, double hi, F&& fn) {
        const Vec d = b - a;
        const double L = length(d);
        const Vec e = L > 0 ? d * (1 / L) : Vec{};
        // At a convex board corner the copper can approach from inside the circle.
        if (!(hi > lo) || W.centre_in_board) {
            fn(lo, hi);
            return true;
        }
        if (!W.arc) {
            const double da = dot(a - W.a, W.board), db = dot(b - W.a, W.board);  // 0 if the side is not known
            if (da >= -kTol && db >= -kTol) {
                fn(lo, hi);
                return true;
            }
            // Where W runs over the capsule: over a disc at an end, or over its straight part.
            double q0 = kInf, q1 = -kInf;
            auto over = [&](double s0, double s1) {
                q0 = std::min(q0, s0);
                q1 = std::max(q1, s1);
            };
            for (Vec p : {a, b}) {
                const double h = cross(W.e, p - W.a), s = dot(p - W.a, W.e);
                if (std::abs(h) <= r) over(s - std::sqrt(r * r - h * h), s + std::sqrt(r * r - h * h));
            }
            const double turn = cross(e, W.e), along = dot(e, W.e), h0 = cross(e, W.a - a), at0 = dot(e, W.a - a);
            if (std::abs(turn) > 1e-12) {
                double s0 = (-r - h0) / turn, s1 = (r - h0) / turn;
                if (s0 > s1) std::swap(s0, s1);
                if (std::abs(along) > 1e-12) {
                    const double f0 = -at0 / along, f1 = (L - at0) / along;
                    s0 = std::max(s0, std::min(f0, f1));
                    s1 = std::min(s1, std::max(f0, f1));
                }
                if (s0 <= s1) over(s0, s1);
            }
            if (std::max(da, db) > 0) {
                // One end is in front: the nearest copper is, on that end's side of the crossing.
                const double front = da > db ? -along : along;
                (front >= 0 ? q1 : q0) = front >= 0 ? kInf : -kInf;
            }
            q0 = std::max(q0, lo);
            q1 = std::min(q1, hi);
            if (q0 <= q1) fn(q0, q1);
            return false;
        }
        const Vec c = W.circle.c;
        const double R = W.circle.r;
        std::vector<double> ts{lo, hi};
        auto add = [&](double angle) {
            const double s = W.offset(angle);
            if (s > lo && s < hi) ts.push_back(s);
        };
        auto sides = [&](double middle, double cosine) {
            if (!(std::abs(cosine) <= 1)) return;
            add(middle - std::acos(cosine));
            add(middle + std::acos(cosine));
        };
        for (Vec p : {a, b}) {
            const double m = length(p - c);
            if (!(m > 0)) continue;
            sides(angle_of(p - c), (R - kTol) / m);
            if (r > 0) sides(angle_of(p - c), (m * m + R * R - r * r) / (2 * m * R));
            if (L == 0) break;
        }
        if (L > 0) {
            add(angle_of(e));
            add(angle_of(e * -1));
            const Vec n{-e.y, e.x};
            const double h = dot(a - c, n);
            for (double side : {h - r, h + r})
                if (std::abs(side) <= R) sides(angle_of(n), side / R);
        }
        std::sort(ts.begin(), ts.end());
        double from = kInf;
        bool whole = true;
        for (std::size_t i = 0; i + 1 < ts.size(); ++i) {
            const Vec x = W.at((ts[i] + ts[i + 1]) / 2);
            const Closest k = closest_point_segment(x, a, b);
            if (k.dist <= r + kTol || dot(k.pb - c, x - c) >= (R - kTol) * R) {
                from = std::min(from, ts[i]);
                continue;
            }
            whole = false;
            if (from < kInf) fn(from, ts[i]);
            from = kInf;
        }
        if (from < kInf) fn(from, hi);
        return whole;
    }

    // The same for the tangents to circle C, whose length has one minimum on each range given
    // (it is convex, or grows by more than the wall step can save).
    template <class F>
    static void wall_ranges(const WallPiece& W, const Circle& C, double lo, double hi, F&& fn) {
        std::vector<double> ts{lo, hi};
        auto add = [&](double s) {
            if (s > lo && s < hi) ts.push_back(s);
        };
        double front = -kInf;  // arc: the least cosine from C's direction in front of a tangent
        const Vec to = W.arc ? C.c - W.circle.c : Vec{};
        const double m = length(to);
        if (!W.arc) {
            const double h = cross(W.e, C.c - W.a), s = dot(C.c - W.a, W.e);
            if (std::abs(h) < C.r) {
                add(s - std::sqrt(C.r * C.r - h * h));
                add(s + std::sqrt(C.r * C.r - h * h));
            }
        } else if (m > 0) {
            const double R = W.circle.r;
            front = (R - C.r - kTol) / m;
            for (double cosine : {front, (m * m + R * R - C.r * C.r) / (2 * m * R)}) {
                if (!(std::abs(cosine) <= 1)) continue;
                for (double side : {-1.0, 1.0}) {
                    add(W.offset(angle_of(to) + side * std::acos(cosine)));
                }
            }
        }
        std::sort(ts.begin(), ts.end());
        for (std::size_t i = 0; i + 1 < ts.size(); ++i) {
            const Vec x = W.at((ts[i] + ts[i + 1]) / 2);
            if (length(x - C.c) < C.r - kTol) continue;
            if (W.arc && !W.centre_in_board && dot(x - W.circle.c, to) < front * m * W.circle.r) continue;
            fn(ts[i], ts[i + 1]);
        }
    }

    // The convex parts of an end's length to piece W on [lo, hi]. For a conductor: of the
    // `cores` and `polys` given. False if a core is behind some of W (see wall_ranges).
    bool wall_cands(const End& e, int f, const WallPiece& W, double lo, double hi, const std::vector<Core>* cores,
                    const std::vector<const std::vector<Vec>*>* polys, std::vector<WallCand>& out) const {
        if (e.kind != End::kGroup || !cores || !polys) {
            auto put = [&](double q0, double q1) { out.push_back({WallCand::kWhole, {}, q0, q1, end_bound(e, f, W)}); };
            if (e.kind == End::kCircle) wall_ranges(W, circles_[static_cast<std::size_t>(e.id)], lo, hi, put);
            else wall_ranges(W, e.p, e.p, 0, lo, hi, put);
            return true;
        }
        bool whole = true;
        for (const Core& c : *cores) {
            WallCand k{WallCand::kCore, c, lo, hi, std::max(0.0, W.distance(c.a, c.b) - c.r)};
            if (k.lb > limit_ + kTol) continue;
            if (!W.arc) {
                const double pa = dot(c.a - W.a, W.e), pb = dot(c.b - W.a, W.e), free = k.lb + c.r;
                k.i0 = std::min(pa, pb) - free;
                k.i1 = std::max(pa, pb) + free;
            }
            const bool all = wall_ranges(W, c.a, c.b, c.r, lo, hi, [&](double q0, double q1) {
                k.lo = q0;
                k.hi = q1;
                out.push_back(k);
            });
            whole = whole && all;
        }
        if (!(hi > lo)) return whole;
        // Where the piece runs inside the conductor's polygons: between the places it meets
        // their edges (as fractions of [lo, hi]).
        const Vec u = W.at(lo), v = W.at(hi);
        for (const auto* poly : *polys) {
            std::vector<double> ts{0, 1};
            for (std::size_t i = 0, j = poly->size() - 1; i < poly->size(); j = i++) {
                const Vec p = (*poly)[j], q = (*poly)[i];
                if (!W.arc) {
                    meet_params(u, v, p, q, ts);
                    continue;
                }
                // The edge against the arc's circle, then the angle along the arc.
                const Vec d = q - p, m = p - W.circle.c;
                const double qa = dot(d, d), qb = 2 * dot(m, d), qc = dot(m, m) - W.circle.r * W.circle.r;
                const double disc = qb * qb - 4 * qa * qc;
                if (!(qa > 0) || disc < 0) continue;
                for (double sign : {-1.0, 1.0}) {
                    const double t = (-qb + sign * std::sqrt(disc)) / (2 * qa);
                    if (t < 0 || t > 1) continue;
                    const double s = W.offset(angle_of(p + d * t - W.circle.c));
                    const double at = (s - lo) / (hi - lo);
                    if (at > 0 && at < 1) ts.push_back(at);
                }
            }
            std::sort(ts.begin(), ts.end());
            for (std::size_t i = 0; i + 1 < ts.size(); ++i) {
                if (ts[i + 1] - ts[i] < 1e-12) continue;
                const double z0 = lo + (hi - lo) * ts[i], z1 = lo + (hi - lo) * ts[i + 1];
                if (!inside(*poly, W.at((z0 + z1) / 2))) continue;
                out.push_back({WallCand::kInside, {}, z0, z1, 0, W.arc ? -kInf : z0, W.arc ? kInf : z1});
            }
        }
        return whole;
    }
    double wall_cand_length(const WallCand& k, const End& e, int f, Vec x) const {
        switch (k.kind) {
        case WallCand::kCore: return std::max(0.0, closest_point_segment(x, k.core.a, k.core.b).dist - k.core.r);
        case WallCand::kInside: return 0;
        case WallCand::kWhole: break;
        }
        return end_length(e, f, x);
    }

    // What keeps the straight way from x on a wall to `to` from being clear, as (item, the
    // deepest or crossing point): holes, and edges of the board or a cutout.
    struct Blocker {
        int kind;
        std::uint32_t a, b;
        Vec at;
    };
    void blockers(Vec x, Vec to, std::vector<Blocker>& out) const {
        out.clear();
        const Vec d = to - x;
        const double len = length(d);
        body_.near(x, to, [&](const BodyIndex::Item& it) {
            if (it.kind == BodyIndex::kRound) {
                const Obstacle& o = face_.obstacles[it.a];
                if (!o.kicad_poly.empty()) return;
                const Closest k = closest_segments(x, to, o.a, o.b);
                if (k.dist < o.r - kTol) out.push_back({it.kind, it.a, 0, k.pa});
                return;
            }
            if (it.kind != BodyIndex::kOutlineEdge && it.kind != BodyIndex::kObstacleEdge) return;
            const auto& poly = it.kind == BodyIndex::kOutlineEdge ? face_.outline : face_.obstacles[it.a].poly;
            const Vec p = poly[it.b == 0 ? poly.size() - 1 : it.b - 1], q = poly[it.b] - p;
            const double den = cross(d, q);
            if (den == 0) return;
            const double t = cross(p - x, q) / den, s = cross(p - x, d) / den;
            if (t * len > 1 && (1 - t) * len > 1 && s >= 0 && s <= 1) out.push_back({it.kind, it.a, it.b, x + d * t});
        });
    }

    // The parts of a point's or a core's range from which its straight way over the board may
    // be clear. A part is left out only on proof: at both its ends the same hole or edge is in
    // the way. The straight ways from between them lie between those two and don't cross them,
    // so they cross the line that joins the two places blocked, and that line is all within the
    // hole (which is convex) or the edge. Other parts are halved, down to 1/1024 of the range.
    // A path that only just gets past the thing in the way touches its corner or its side, and
    // is found from there too.
    void reachable(const End& e, const WallPiece& W, const WallCand& k, std::vector<WallCand>& out) const {
        if (k.kind == WallCand::kInside) {
            out.push_back(k);
            return;
        }
        const Vec a = k.kind == WallCand::kCore ? k.core.a : e.p, b = k.kind == WallCand::kCore ? k.core.b : e.p;
        const double r = k.kind == WallCand::kCore ? k.core.r : 0;
        struct Probe {
            double s;
            Vec x, foot;
            bool open;
            std::vector<Blocker> by;
        };
        auto probe = [&](double s) {
            Probe p{s, W.at(s), {}, true, {}};
            const Closest n = closest_point_segment(p.x, a, b);
            p.foot = n.pb;
            if (n.dist <= r) return p;
            const Vec to = n.pb + unit(p.x - n.pb) * r;
            p.open = clear(to, p.x);
            if (!p.open) blockers(p.x, to, p.by);
            return p;
        };
        auto shut = [&](const Probe& p, const Probe& q) {
            const double sp = cross(b - a, p.x - a), sq = cross(b - a, q.x - a);
            if (length(p.foot - q.foot) > kTol && !((sp > 0 && sq > 0) || (sp < 0 && sq < 0))) return false;
            for (const Blocker& m : p.by)
                for (const Blocker& n : q.by) {
                    if (m.kind != n.kind || m.a != n.a || m.b != n.b) continue;
                    if (!W.arc || closest_point_segment(W.circle.c, m.at, n.at).dist >= W.circle.r) return true;
                }
            return false;
        };
        WallCand part = k;
        bool any = false;
        auto keep = [&](const Probe& p, const Probe& q) {
            if (!any) {
                any = true;
                part = k;
                part.lo = p.s;
            }
            part.hi = q.s;
            for (const Probe* z : {&p, &q}) {
                if (!z->open) continue;
                part.c0 = std::min(part.c0, z->s);
                part.c1 = std::max(part.c1, z->s);
            }
        };
        auto walk = [&](auto&& self, const Probe& p, const Probe& q, int depth) -> void {
            if ((p.open && q.open) || depth == 0) return keep(p, q);
            if (!p.open && !q.open && shut(p, q)) {
                if (any) out.push_back(part);
                any = false;
                return;
            }
            if (p.s == q.s) return keep(p, q);  // subdividing a fixed end repeats this probe
            const Probe m = probe((p.s + q.s) / 2);
            self(self, p, m, depth - 1);
            self(self, m, q, depth - 1);
        };
        walk(walk, probe(k.lo), probe(k.hi), 10);
        if (any) out.push_back(part);
    }

    void cross_wall(const End& ea, const End& eb, const WallPiece& A, const WallPiece& B, double base, double lo1,
                    double hi1, double lo2, double hi2, Local* na, Local* nb, PointRanges& points_a, PointRanges& points_b) {
        const double T = surface_.thickness;
        // The crossing from A.at(s1) to B.at(s2) as graph edges, with each end's straight legs
        // that are clear; `ka` and `kb` are the parts of the ends it was found for. Returns the
        // least total length added (infinite: none was clear). `only`: a conductor is reached
        // at the core found, not also at its copper nearest to that point.
        auto emit = [&](double s1, double s2, const WallCand& ka, const WallCand& kb, bool only) {
            const Vec x1 = A.at(s1), x2 = B.at(s2);
            const double ds = base + s2 - s1, across = std::sqrt(ds * ds + T * T);
            std::vector<Leg> la, lb;
            for (const auto& [k, e, f, x, legs] : {std::tuple<const WallCand&, const End&, int, Vec, std::vector<Leg>&>{ka, ea, 0, x1, la}, {kb, eb, 1, x2, lb}}) {
                if (!only || k.kind != WallCand::kCore) end_legs(e, f, x, legs);
                // Also straight to the piece the minimum was found for: the conductor's nearest
                // copper at that point may be another piece, across something in the way.
                if (k.kind != WallCand::kCore) continue;
                const Closest c = closest_point_segment(x, k.core.a, k.core.b);
                if (c.dist > k.core.r) legs.push_back({e.id, c.pb + unit(x - c.pb) * k.core.r, c.dist - k.core.r});
                else if (only) legs.push_back({e.id, x, 0});
            }
            double least = kInf;
            for (const Leg& p : la) {
                if (!clear(p.from, x1)) continue;
                for (const Leg& q : lb) {
                    if (!clear(x2, q.from) || p.node == q.node) continue;
                    const double total = p.len + across + q.len;
                    if (total > limit_ + kTol) continue;
                    std::vector<Step> st;
                    if (p.len > 0) st.push_back({p.from, x1, false, {}, 0, p.len, 0});
                    st.push_back({x1, x2, false, {}, 0, across, kWall});
                    if (q.len > 0) st.push_back({x2, q.from, false, {}, 0, q.len, 1});
                    add_wall_edge(p.node, q.node, total, std::move(st));
                    least = std::min(least, total);
                }
            }
            return least;
        };
        // A conductor's distance is the least over its pieces, which is not convex along the
        // wall. Part by part it is convex, so the answer is the least over the pairs of parts,
        // taken in the order of a lower bound of each and stopped when no pair left can beat the
        // best crossing found whose legs are clear. Of a pair whose shortest crossing is blocked
        // only paths that turn at the thing in the way are left, and those are found from there.
        // `lost` is the least length of a crossing that was blocked.
        double best = wall_cutoff(ea, eb), lost = kInf;
        auto search = [&](const std::vector<WallCand>& ca, const std::vector<WallCand>& cb, bool only, int give_up) {
            struct Pair {
                double bound;
                std::uint32_t a, b;
            };
            std::vector<Pair> pairs;
            for (std::uint32_t i = 0; i < ca.size(); ++i)
                for (std::uint32_t j = 0; j < cb.size(); ++j) {
                    const WallCand &x = ca[i], &y = cb[j];
                    if (x.lb + y.lb + T > best) continue;
                    // The least |ds| their ranges allow, and the least their copper allows without
                    // paying more than it saves (see WallCand).
                    const double dlo = base + y.lo - x.hi, dhi = base + y.hi - x.lo;
                    const double range = dlo <= 0 && dhi >= 0 ? 0 : std::min(std::abs(dlo), std::abs(dhi));
                    const double apart = std::max({0.0, base + y.i0 - x.i1, x.i0 - (base + y.i1)});
                    const double d = std::max(range, apart);
                    const double bound = x.lb + y.lb + std::sqrt(d * d + T * T);
                    if (bound <= best) pairs.push_back({bound, i, j});
                }
            std::stable_sort(pairs.begin(), pairs.end(), [](const Pair& p, const Pair& q) { return p.bound < q.bound; });
            for (const Pair& pr : pairs) {
                if (pr.bound > best) break;
                if (give_up == 0) {
                    lost = 0;  // not known
                    break;
                }
                const WallCand &x = ca[pr.a], &y = cb[pr.b];
                auto one = [&](double t1, double t2) {
                    const double ds = base + t2 - t1;
                    return wall_cand_length(x, ea, 0, A.at(t1)) + std::sqrt(ds * ds + T * T) + wall_cand_length(y, eb, 1, B.at(t2));
                };
                double t1, t2;
                // Most pairs lose by far, and a coarse search is enough to see that. To kCoarse in
                // each argument it is off by at most 2 * kCoarse for the inner search (the length
                // changes by at most 2 per argument), and by 1.6 times that for each step of the
                // outer one misled by it: under 80 * kCoarse for the 25 steps a 20 mm piece takes.
                // (Not for tangents, whose length can change faster.)
                constexpr double kCoarse = 100;
                if (ea.kind != End::kCircle && eb.kind != End::kCircle &&
                    convex_min(one, x.lo, x.hi, y.lo, y.hi, t1, t2, kCoarse) > best + 200 * kCoarse)
                    continue;
                const double v = convex_min(one, x.lo, x.hi, y.lo, y.hi, t1, t2);
                if (!(v <= best)) continue;
                if (const double got = emit(t1, t2, x, y, only); got <= best) {
                    best = got;
                    continue;
                }
                lost = std::min(lost, v);
                --give_up;
                // Between the places known to be clear: a crossing, if a little longer than one
                // that turns, so that the pairs left are held against a good length.
                if (!only || !(x.c0 <= x.c1) || !(y.c0 <= y.c1)) continue;
                if (convex_min(one, x.c0, x.c1, y.c0, y.c1, t1, t2) <= best) best = std::min(best, emit(t1, t2, x, y, only));
            }
        };
        std::vector<WallCand> ca, cb;
        const bool wa = wall_cands(ea, 0, A, lo1, hi1, na ? &na->cores : nullptr, na ? &na->polys : nullptr, ca);
        const bool wb = wall_cands(eb, 1, B, lo2, hi2, nb ? &nb->cores : nullptr, nb ? &nb->polys : nullptr, cb);
        if (!na && !nb) {
            for (const WallCand& x : ca)
                for (const WallCand& y : cb) {
                    best = wall_cutoff(ea, eb);
                    search({x}, {y}, false, 1);
                }
            return;
        }
        // First with the copper that can be nearest. That is all there is to do when nothing was
        // in the way: the shortest crossing to any copper goes to the nearest copper. So it is if
        // no copper left out can be nearer than the crossing found.
        search(ca, cb, false, 8);
        const double least_a = na ? na->least : end_bound(ea, 0, A), least_b = nb ? nb->least : end_bound(eb, 1, B);
        const double rest = std::min((na ? na->omitted : kInf) + least_b, least_a + (nb ? nb->omitted : kInf)) + T;
        if (lost >= best - kTol && ((wa && wb) || rest >= best)) return;
        // Then with all copper within the limit that can be reached.
        auto all = [&](const End& e, int f, const WallPiece& W, double lo, double hi, Local* n, PointRanges& points,
                       const std::vector<WallCand>& candidates, std::vector<WallCand>& own) -> const std::vector<WallCand>& {
            if (e.kind == End::kCircle) return candidates;
            if (e.kind == End::kPoint) {
                auto [it, fresh] = points.try_emplace({e.p.x, e.p.y, lo, hi});
                if (fresh)
                    for (const WallCand& k : candidates) reachable(e, W, k, it->second);
                return it->second;
            }
            // The cached candidates cover a whole piece. A clipped span has its own bounds.
            const bool cache = n && lo == 0 && hi == W.len;
            if (cache && n->all) return *n->all;
            std::vector<WallCand> found;
            wall_cands(e, f, W, lo, hi, n ? &groups_[static_cast<std::size_t>(e.id)].cores[f] : nullptr, n ? &n->polys : nullptr, found);
            for (const WallCand& k : found) reachable(e, W, k, own);
            if (!cache) return own;
            n->all = std::make_unique<std::vector<WallCand>>(std::move(own));
            return *n->all;
        };
        std::vector<WallCand> own_a, own_b;
        const std::vector<WallCand>& ra = all(ea, 0, A, lo1, hi1, na, points_a, ca, own_a);
        if (ra.empty()) return;
        const std::vector<WallCand>& rb = all(eb, 1, B, lo2, hi2, nb, points_b, cb, own_b);
        search(ra, rb, true, std::numeric_limits<int>::max());
    }

    void build_edges() {
        for (int f = 0; f < 2; ++f)
            if (active_[f]) edges_on_face(f);
        if (walls()) wall_edges();
        // Join corners and shared arc endpoints to their circle atoms at zero cost.
        for (const auto& [pn, ci] : point_circle_links_) {
            const Node& P = nodes_[static_cast<std::size_t>(pn)];
            const int tn = tangent_node(ci, P.at);
            add_edge(pn, tn, 0.0, {});
        }
        // Along each circle, between neighbouring tangent points. Not tested against barriers:
        // KiCad's path round a hole crosses a track's centre line that runs through the hole
        // (tests/kicad/creep_hole_track pins its answer), and the physical surface has none.
        // Tested against other obstacles and the board outline so an arc cannot cut through an
        // overlapping cutout or leave the board.
        for (std::size_t c = 0; c < circles_.size(); ++c) {
            const Circle& C = circles_[c];
            std::vector<int> ns;
            for (const auto& [angle, n] : on_circle_[c]) ns.push_back(n);
            if (ns.size() < 2) continue;
            if (C.bounded) {
                std::sort(ns.begin(), ns.end(), [&](int x, int y) {
                    auto rel = [&](int id) {
                        double a = nodes_[static_cast<std::size_t>(id)].angle - C.a0;
                        a -= kTwoPi * std::floor((a + 1e-6) / kTwoPi);
                        return a;
                    };
                    return rel(x) < rel(y);
                });
            }
            const std::size_t edge_count = C.bounded ? ns.size() - 1 : ns.size();
            for (std::size_t i = 0; i < edge_count; ++i) {
                const int a = ns[i], b = ns[(i + 1) % ns.size()];
                const double aa = nodes_[static_cast<std::size_t>(a)].angle;
                double da = nodes_[static_cast<std::size_t>(b)].angle - aa;
                if (da < 0) da += kTwoPi;
                if (C.bounded && da > C.sweep + 1e-6) continue;
                const double len = C.r * da;
                if (len > limit_ + kTol) continue;
                if (!arc_clear(static_cast<int>(c), aa, da)) continue;
                const Vec pa = nodes_[static_cast<std::size_t>(a)].at, pb = nodes_[static_cast<std::size_t>(b)].at;
                add_edge(a, b, len, {Step{pa, pb, true, C.c, C.r, len, C.face}});
            }
        }
    }

public:
    // The shortest path from node `src` to node `dst` no longer than `cutoff` (<= the limit).
    // Without `bridges`, other conductors are passed by, not crossed (KiCad's model).
    Result dijkstra(int src, int dst, double cutoff, bool bridges = true) const {
        return std::move(dijkstra(src, {{dst, cutoff}}, bridges)[0]);
    }

    // From node `src` to each (node, cutoff) at once: each answer is the one the search for it
    // alone gives. Nodes are settled in (distance, index) order whatever else is queued, and a
    // predecessor changes only for a strictly shorter distance, so the path to a target is
    // fixed once the target is settled; nodes beyond its cutoff can't improve it.
    std::vector<Result> dijkstra(int src, const std::vector<std::pair<int, double>>& dsts, bool bridges) const {
        const int G = static_cast<int>(groups_.size());
        const std::size_t n = nodes_.size();
        // Work space kept between searches (per thread), reset where it was touched.
        struct Work {
            std::vector<double> dist;
            std::vector<std::pair<int, std::size_t>> from;  // previous node, edge index there
            std::vector<std::size_t> touched;
            std::vector<char> want;
        };
        thread_local Work w;
        if (w.dist.size() < n) {
            w.dist.assign(n, kInf);
            w.from.assign(n, {-1, 0});
            w.want.assign(n, 0);
        }
        double cutoff = 0;
        std::size_t left = 0;
        for (const auto& [d, c] : dsts) {
            cutoff = std::max(cutoff, c);
            auto& m = w.want[static_cast<std::size_t>(d)];
            if (!m) ++left;
            m = 1;
        }
        auto touch = [&](std::size_t v) {
            if (w.dist[v] == kInf) w.touched.push_back(v);
        };
        using QE = std::tuple<double, int>;
        std::priority_queue<QE, std::vector<QE>, std::greater<QE>> q;
        touch(static_cast<std::size_t>(src));
        w.dist[static_cast<std::size_t>(src)] = 0;
        q.push({0.0, src});
        while (!q.empty() && left > 0) {
            auto [d, u] = q.top();
            q.pop();
            const auto U = static_cast<std::size_t>(u);
            if (d > w.dist[U]) continue;
            if (w.want[U] == 1) {
                w.want[U] = 2;
                --left;
            }
            if (!bridges && u < G && u != src) continue;
            const auto& es = adj_[U];
            for (std::size_t i = 0; i < es.size(); ++i) {
                const double nd = d + es[i].cost;
                const auto v = static_cast<std::size_t>(es[i].to);
                if (nd > cutoff + kTol) continue;
                // Strictly shorter only: replacing a predecessor on a tie could close a loop
                // through zero-length edges (touching conductors). Ties go to the node settled
                // first, which is deterministic.
                if (nd < w.dist[v]) {
                    touch(v);
                    w.dist[v] = nd;
                    w.from[v] = {u, i};
                    q.push({nd, es[i].to});
                }
            }
        }
        std::vector<Result> out;
        out.reserve(dsts.size());
        for (const auto& [dst, cut] : dsts) out.push_back(path_to(src, dst, cut, w.dist, w.from));
        for (std::size_t v : w.touched) {
            w.dist[v] = kInf;
            w.from[v] = {-1, 0};
        }
        w.touched.clear();
        for (const auto& [d, c] : dsts) w.want[static_cast<std::size_t>(d)] = 0;
        return out;
    }

private:
    Result path_to(int src, int dst, double cutoff, const std::vector<double>& dist, const std::vector<std::pair<int, std::size_t>>& from) const {
        const std::size_t n = nodes_.size();
        Result r;
        const auto D = static_cast<std::size_t>(dst);
        if (!(dist[D] <= cutoff + kTol)) return r;
        r.found = true;
        r.distance = dist[D];
        for (int v = dst, hops = 0; v != src && static_cast<std::size_t>(hops) <= n; ++hops) {
            const auto [u, i] = from[static_cast<std::size_t>(v)];
            const Edge& e = adj_[static_cast<std::size_t>(u)][i];
            if (v == dst && e.to_piece >= 0) r.target_piece = e.to_piece;
            if (u == src && e.from_piece >= 0) r.source_piece = e.from_piece;
            for (int k = e.count - 1; k >= 0; --k) r.path.push_back(steps_[static_cast<std::size_t>(e.first + k)]);
            v = u;
        }
        std::reverse(r.path.begin(), r.path.end());
        // Crossing a conductor is free and may leave it elsewhere: say so, so the path joins up.
        std::vector<Step> joined;
        for (const Step& s : r.path) {
            if (!joined.empty() && length(s.from - joined.back().to) > kTol)
                joined.push_back({joined.back().to, s.from, false, {}, 0, 0, kConductor});
            joined.push_back(s);
        }
        r.path = std::move(joined);
        return r;
    }
};

}  // namespace

// How far point x is from a piece's copper (0 inside it).
static double piece_distance(const Piece& p, Vec x) {
    if (p.kicad_arc) return arc_distance(p.arc, x);
    if (p.poly.size() >= 3) return inside_polygon(p.poly, x) ? 0 : polygon_boundary_distance(p.poly, x);
    if (!p.poly.empty()) return kInf;
    return std::max(0.0, closest_point_segment(x, p.a, p.b).dist - p.r);
}

// The piece of `ps` nearest to x (the lowest index of equally near ones), among those on
// `face` when it is 0 or 1 and any are: where a net has copper at one place on both faces, the
// path's end is on the face it runs on.
static int nearest_piece(const std::vector<Piece>& ps, Vec x, int face) {
    const bool known = face == 0 || face == 1;
    for (int pass = 0; pass < 2; ++pass) {
        int best = -1;
        double d = kInf;
        for (std::size_t i = 0; i < ps.size(); ++i) {
            if (pass == 0 && known && ps[i].face != face) continue;
            const double e = piece_distance(ps[i], x);
            if (e < d - kTol) {
                d = e;
                best = static_cast<int>(i);
            }
        }
        if (best >= 0 || !known) return best;
    }
    return -1;
}

// The face a path leaves its source on (`front`) or reaches its target on: its first or last
// step's, or, when that step is straight over a wall from copper at the rim, the other face
// from the step beyond it. -1 when the path doesn't say.
static int end_face(const std::vector<Step>& path, bool front) {
    if (path.empty()) return -1;
    const std::size_t n = path.size(), i = front ? 0 : n - 1;
    if (path[i].face == 0 || path[i].face == 1) return path[i].face;
    if (path[i].face != kWall || n < 2) return -1;
    const Step& next = path[front ? 1 : n - 2];
    return next.face == 0 || next.face == 1 ? 1 - next.face : -1;
}

// The pieces of `source` and `target` that path `r` starts and ends on.
static void witnesses(Result& r, const std::vector<Piece>& source, const std::vector<Piece>& target) {
    if (!r.found || r.path.empty()) return;
    if (r.source_piece >= 0 && r.target_piece >= 0) return;
    if (r.path.size() == 1 && r.path[0].face == kWall && r.source_piece < 0 && r.target_piece < 0) {
        // Straight over a wall from copper at the rim to copper at the rim: on opposite faces,
        // and the path does not say which. The faces whose copper is nearer to the two ends.
        double least = kInf;
        for (int f = 0; f < 2; ++f) {
            const int a = nearest_piece(source, r.path[0].from, f), b = nearest_piece(target, r.path[0].to, 1 - f);
            if (a < 0 || b < 0) continue;
            const auto A = static_cast<std::size_t>(a), B = static_cast<std::size_t>(b);
            const double off = piece_distance(source[A], r.path[0].from) + piece_distance(target[B], r.path[0].to) +
                               (source[A].face == f && target[B].face == 1 - f ? 0 : 1);
            if (off < least - kTol) {
                least = off;
                r.source_piece = a;
                r.target_piece = b;
            }
        }
        return;
    }
    if (r.source_piece < 0) r.source_piece = nearest_piece(source, r.path.front().from, end_face(r.path, true));
    if (r.target_piece < 0) r.target_piece = nearest_piece(target, r.path.back().to, end_face(r.path, false));
}

Result shortest_unpruned(const Surface& surface, double limit) {
    return Graph(surface, limit, nullptr, nullptr, false).solve();
}

Result shortest(const Surface& surface, double limit) {
    if (!(surface.thickness >= 0)) throw std::invalid_argument("creepage: the board's thickness must be 0 or more");
    if (surface.source.empty() || surface.target.empty() || !(limit >= 0)) {
        // Still reject bad pieces: a caller's mistake is not "no path".
        make_group(surface.source);
        make_group(surface.target);
        return {};
    }
    Graph g(surface, limit);
    Result r = g.solve();
    r.grooves_unchecked = g.grooves_unchecked();
    witnesses(r, surface.source, surface.target);
    return r;
}

struct Network::Impl {
    Surface body;
    std::vector<std::vector<Piece>> conductors;
    double limit;
    std::vector<std::pair<std::size_t, std::size_t>> only;  // sorted (lower, higher)
    std::unique_ptr<Graph> graph;
};

Network::Network(const Surface& body, std::vector<std::vector<Piece>> conductors, double limit,
                 std::vector<std::pair<std::size_t, std::size_t>> only)
    : impl_(std::make_unique<Impl>()) {
    for (auto& [a, b] : only)
        if (a > b) std::swap(a, b);
    std::sort(only.begin(), only.end());
    only.erase(std::unique(only.begin(), only.end()), only.end());
    impl_->only = std::move(only);
    if (!(body.thickness >= 0)) throw std::invalid_argument("creepage: the board's thickness must be 0 or more");
    impl_->body.outline = body.outline;
    impl_->body.outline_beziers = body.outline_beziers;
    impl_->body.outline_runs = body.outline_runs;
    impl_->body.obstacles = body.obstacles;
    impl_->body.thickness = body.thickness;
    impl_->body.barriers = body.barriers;
    impl_->body.kicad = body.kicad;
    impl_->body.min_groove_width = body.min_groove_width;
    impl_->conductors = std::move(conductors);
    impl_->limit = std::max(0.0, limit);
    if (!(limit >= 0)) {
        for (const auto& c : impl_->conductors) make_group(c);  // still reject bad pieces
        impl_->conductors.clear();
    }
    impl_->graph = std::make_unique<Graph>(impl_->body, impl_->limit, &impl_->conductors, &impl_->only);
    impl_->graph->build();
}

Network::~Network() = default;

bool Network::grooves_unchecked() const { return impl_->graph->grooves_unchecked(); }

std::size_t Network::kicad_unreached() const { return impl_->graph->unreached(); }
std::size_t Network::overlap_walls_unchecked() const { return impl_->graph->overlap_walls_unchecked(); }

Result Network::shortest(std::size_t a, std::size_t b, double limit, bool bridges) const {
    return std::move(shortest(a, {{b, limit}}, bridges)[0]);
}

std::vector<Result> Network::shortest(std::size_t a, const std::vector<std::pair<std::size_t, double>>& targets, bool bridges) const {
    const auto& cs = impl_->conductors;
    std::vector<Result> out(targets.size());
    if (a >= cs.size() || cs[a].empty()) return out;
    std::vector<std::pair<int, double>> dsts;
    std::vector<std::size_t> which;
    for (std::size_t k = 0; k < targets.size(); ++k) {
        const auto [b, limit] = targets[k];
        if (b >= cs.size() || a == b || cs[b].empty() || !(limit >= 0)) continue;
        dsts.emplace_back(static_cast<int>(b), std::min(limit, impl_->limit));
        which.push_back(k);
    }
    if (dsts.empty()) return out;
    if (!impl_->only.empty())
        for (const auto& [b, c] : dsts) {
            const auto bb = static_cast<std::size_t>(b);
            const std::pair<std::size_t, std::size_t> p{std::min(a, bb), std::max(a, bb)};
            if (bridges || !std::binary_search(impl_->only.begin(), impl_->only.end(), p))
                throw std::logic_error("creepage: this network was built for other searches");
        }
    std::vector<Result> rs = impl_->graph->dijkstra(static_cast<int>(a), dsts, bridges);
    for (std::size_t k = 0; k < rs.size(); ++k) {
        Result& r = rs[k];
        witnesses(r, cs[a], cs[static_cast<std::size_t>(dsts[k].first)]);
        r.grooves_unchecked = grooves_unchecked();
        out[which[k]] = std::move(r);
    }
    return out;
}

}  // namespace hd::creep
