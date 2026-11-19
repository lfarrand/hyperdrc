// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/creepage.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <queue>
#include <stdexcept>
#include <tuple>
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

bool inside_polygon(const std::vector<Vec>& poly, Vec p) {
    bool in = false;
    for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        const Vec a = poly[i], b = poly[j];
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) in = !in;
    }
    return in;
}

double polygon_boundary_distance(const std::vector<Vec>& poly, Vec p) {
    double d = kInf;
    for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++)
        d = std::min(d, closest_point_segment(p, poly[j], poly[i]).dist);
    return d;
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

// The minimum of f over [lo, hi] by golden-section search (exact for a convex f), with its
// argument. Deterministic.
template <class F>
double golden_min(F&& f, double lo, double hi, double& arg) {
    double best = f(lo);
    arg = lo;
    if (!(hi - lo > 1e-6)) return best;
    if (const double v = f(hi); v < best) {
        best = v;
        arg = hi;
    }
    constexpr double g = 0.6180339887498949;
    double a = lo, b = hi, c = b - g * (b - a), d = a + g * (b - a), fc = f(c), fd = f(d);
    for (int it = 0; it < 200 && b - a > 1e-6; ++it) {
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

// The minimum of f(s1, s2) over a box: a coarse grid finds the basin, nested golden-section
// searches refine it (exact for a jointly convex f).
template <class F>
double box_min(F&& f, double lo1, double hi1, double lo2, double hi2, double& s1, double& s2) {
    constexpr int N = 12;
    const double st1 = (hi1 - lo1) / N, st2 = (hi2 - lo2) / N;
    double best = kInf;
    s1 = lo1;
    s2 = lo2;
    for (int i = 0; i <= N; ++i)
        for (int j = 0; j <= N; ++j) {
            const double a = i == N ? hi1 : lo1 + st1 * i, b = j == N ? hi2 : lo2 + st2 * j;
            if (const double v = f(a, b); v < best) {
                best = v;
                s1 = a;
                s2 = b;
            }
        }
    const double a0 = std::max(lo1, s1 - st1), a1 = std::min(hi1, s1 + st1);
    const double b0 = std::max(lo2, s2 - st2), b1 = std::min(hi2, s2 + st2);
    double r1 = s1, r2 = s2;
    const double v = golden_min(
        [&](double a) {
            double arg;
            return golden_min([&](double b) { return f(a, b); }, b0, b1, arg);
        },
        a0, a1, r1);
    golden_min([&](double b) { return f(r1, b); }, b0, b1, r2);
    if (v < best) {
        best = f(r1, r2);
        s1 = r1;
        s2 = r2;
    }
    return best;
}

// A conductor on its faces as capsules: (a, b, r) cores, plus its filled polygons.
struct Core {
    Vec a, b;
    double r = 0;
};

struct Group {
    std::vector<Core> cores[2];
    std::vector<const std::vector<Vec>*> polys[2];  // any point inside is on the conductor
    bool on(int f) const { return !cores[f].empty(); }
};

Group make_group(const std::vector<Piece>& pieces) {
    Group g;
    for (const Piece& p : pieces) {
        if (p.face != 0 && p.face != 1) throw std::invalid_argument("creepage: a piece's face must be 0 (front) or 1 (back)");
        const auto f = static_cast<std::size_t>(p.face);
        if (p.poly.size() >= 3) {
            for (std::size_t i = 0, j = p.poly.size() - 1; i < p.poly.size(); j = i++) g.cores[f].push_back({p.poly[j], p.poly[i], 0});
            g.polys[f].push_back(&p.poly);
        } else if (p.poly.empty()) {
            g.cores[f].push_back({p.a, p.b, p.r});
        }
    }
    return g;
}

// The straight distance from x to the group's copper on face f, and the point reached (the
// caller checks the line is clear).
std::pair<double, Vec> group_reach(const Group& g, int f, Vec x) {
    for (const auto* poly : g.polys[f])
        if (inside_polygon(*poly, x)) return {0, x};
    double best = kInf;
    Vec at = x;
    for (const Core& c : g.cores[f]) {
        const Closest k = closest_point_segment(x, c.a, c.b);
        if (k.dist <= c.r) return {0, x};
        if (k.dist - c.r < best) {
            best = k.dist - c.r;
            at = k.pb + unit(x - k.pb) * c.r;
        }
    }
    return {best, at};
}

// From point p to the group on face f: the length and the point reached, by the straight line
// to the nearest point of each core (the caller checks it is clear).
struct Reach {
    double len;
    Vec at;
};

void reaches_from_point(Vec p, const Group& g, int f, std::vector<Reach>& out) {
    for (const auto* poly : g.polys[f])
        if (inside_polygon(*poly, p)) {
            out.push_back({0, p});
            return;
        }
    for (const Core& c : g.cores[f]) {
        const Closest k = closest_point_segment(p, c.a, c.b);
        if (k.dist <= c.r) {
            out.push_back({0, p});
            continue;
        }
        out.push_back({k.dist - c.r, k.pb + unit(p - k.pb) * c.r});
    }
}

// A wall: a closed loop in the plane (the board edge, a cutout, a hole or slot) as straight
// pieces and counter-clockwise arcs, by arclength.
struct WallPiece {
    bool arc = false;
    Vec a, e;          // straight: start and direction
    Arc circle;        // arc: centre, radius, start angle, sweep
    double len = 0;    // arclength
    double start = 0;  // arclength of its start along the loop
    Vec at(double s) const {
        return arc ? circle.c + dir(circle.a0 + s / circle.r) * circle.r : a + e * s;
    }
    // A lower bound of the distance from point p to the piece.
    double distance(Vec p) const {
        return arc ? closest_point_arc(p, circle).dist : closest_point_segment(p, a, a + e * len).dist;
    }
    double distance(Vec p, Vec q) const {
        return arc ? closest_segment_arc(p, q, circle).dist : closest_segments(p, q, a, a + e * len).dist;
    }
};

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

Loop polygon_loop(const std::vector<Vec>& poly) {
    Loop l;
    for (std::size_t i = 0; i < poly.size(); ++i) add_straight(l, poly[i], poly[(i + 1) % poly.size()]);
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
    add_arc(l, o.b, o.r, angle_of(n * -1), std::numbers::pi);
    add_straight(l, o.b + n * o.r, o.a + n * o.r);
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
};

class Graph {
public:
    Graph(const Surface& s, double limit) : surface_(s), limit_(limit) {
        groups_.push_back(make_group(s.source));
        groups_.push_back(make_group(s.target));
        for (const auto& b : s.bridges) groups_.push_back(make_group(b));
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
        return dijkstra();
    }

private:
    struct Circle {
        Vec c;
        double r;
        int face;
        int loop;  // the wall it belongs to
    };
    struct Point {
        int node;
        int loop = -1, vertex = -1;  // the wall loop and vertex it is a corner of
    };

    const Surface& surface_;
    double limit_;
    bool active_[2] = {false, false};  // faces with copper on them
    std::vector<Group> groups_;
    std::vector<Loop> loops_;
    std::vector<int> obstacle_loop_;   // per obstacle, its loop or -1
    int outline_loop_ = -1;
    std::vector<Node> nodes_;
    std::vector<Point> points_;        // point atoms
    std::vector<Circle> circles_;      // circle atoms
    std::vector<std::vector<int>> on_circle_;  // tangent nodes per circle
    std::vector<std::vector<Edge>> adj_;
    std::vector<Step> steps_;

    // A lower bound of the path length through p. The walk reaches p from the source or from a
    // bridge (bridges are free to cross) and leaves it for the target or a bridge, so each half is
    // at least the straight distance to the nearest of those conductors on either face (a wall
    // only lengthens a path, and the plan view of a path is no longer than the path).
    double through(Vec p, double extra = 0) const {
        auto d = [&](const Group& g) {
            double best = kInf;
            for (int f = 0; f < 2; ++f) {
                for (const auto* poly : g.polys[f])
                    if (inside_polygon(*poly, p)) return 0.0;
                for (const Core& c : g.cores[f])
                    best = std::min(best, std::max(0.0, closest_point_segment(p, c.a, c.b).dist - c.r));
            }
            return best;
        };
        double bridge = kInf;
        for (std::size_t g = 2; g < groups_.size(); ++g) bridge = std::min(bridge, d(groups_[g]));
        return std::min(d(groups_[0]), bridge) + std::min(d(groups_[1]), bridge) - 2 * extra;
    }
    bool useful(Vec p, double extra = 0) const { return through(p, extra) <= limit_ + kTol; }

    bool walls() const { return active_[0] && active_[1]; }

    void build_loops() {
        if (surface_.outline.size() >= 3) {
            outline_loop_ = static_cast<int>(loops_.size());
            loops_.push_back(polygon_loop(surface_.outline));
        }
        for (const Obstacle& o : surface_.obstacles) {
            if (o.poly.size() >= 3) {
                obstacle_loop_.push_back(static_cast<int>(loops_.size()));
                loops_.push_back(polygon_loop(o.poly));
            } else if (o.poly.empty() && o.r > 0) {
                obstacle_loop_.push_back(static_cast<int>(loops_.size()));
                loops_.push_back(capsule_loop(o));
            } else {
                obstacle_loop_.push_back(-1);
            }
        }
    }

    void add_point(Vec p, int f, int loop, int vertex) {
        if (!useful(p)) return;
        points_.push_back({static_cast<int>(nodes_.size()), loop, vertex});
        nodes_.push_back({p, f});
    }

    void collect_atoms(int f) {
        for (std::size_t i = 0; i < surface_.outline.size() && outline_loop_ >= 0; ++i)
            add_point(surface_.outline[i], f, outline_loop_, static_cast<int>(i));
        for (std::size_t k = 0; k < surface_.obstacles.size(); ++k) {
            const Obstacle& o = surface_.obstacles[k];
            const int loop = obstacle_loop_[k];
            if (o.poly.size() >= 3) {
                for (std::size_t i = 0; i < o.poly.size(); ++i) add_point(o.poly[i], f, loop, static_cast<int>(i));
            } else if (loop >= 0) {
                // A round hole is one circle; a slot's straight sides are the common tangents of
                // its two end circles.
                const bool round = o.a.x == o.b.x && o.a.y == o.b.y;
                if (useful(o.a, o.r)) circles_.push_back({o.a, o.r, f, loop});
                if (!round && useful(o.b, o.r)) circles_.push_back({o.b, o.r, f, loop});
            }
        }
        on_circle_.resize(circles_.size());
    }

    int tangent_node(int ci, Vec p) {
        const Circle& C = circles_[static_cast<std::size_t>(ci)];
        const double a = angle_of(p - C.c);
        for (int n : on_circle_[static_cast<std::size_t>(ci)])
            if (std::abs(nodes_[static_cast<std::size_t>(n)].angle - a) < 1e-12) return n;
        const int id = static_cast<int>(nodes_.size());
        nodes_.push_back({p, C.face, ci, a});
        adj_.emplace_back();
        on_circle_[static_cast<std::size_t>(ci)].push_back(id);
        return id;
    }

    // Is the straight segment u-v clear of every obstacle and inside the outline? The board's
    // body is the same on both faces.
    bool clear(Vec u, Vec v) const {
        if (length(v - u) <= kTol) return true;
        std::vector<double> ts{0, 1};
        auto cuts = [&](const std::vector<Vec>& poly) {
            for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) meet_params(u, v, poly[j], poly[i], ts);
        };
        if (surface_.outline.size() >= 3) cuts(surface_.outline);
        for (const Obstacle& o : surface_.obstacles) {
            if (o.poly.size() >= 3) {
                cuts(o.poly);
            } else if (o.poly.empty() && o.r > 0 && closest_segments(u, v, o.a, o.b).dist < o.r - kTol) {
                return false;
            }
        }
        std::sort(ts.begin(), ts.end());
        for (std::size_t i = 0; i + 1 < ts.size(); ++i) {
            if (ts[i + 1] - ts[i] < 1e-12) continue;
            const Vec m = u + (v - u) * ((ts[i] + ts[i + 1]) / 2);
            if (surface_.outline.size() >= 3 && !inside_polygon(surface_.outline, m) &&
                polygon_boundary_distance(surface_.outline, m) > kTol)
                return false;
            for (const Obstacle& o : surface_.obstacles)
                if (o.poly.size() >= 3 && inside_polygon(o.poly, m) && polygon_boundary_distance(o.poly, m) > kTol) return false;
        }
        return true;
    }

    void add_edge(int a, int b, double cost, const std::vector<Step>& fwd) {
        const int n = static_cast<int>(fwd.size());
        adj_[static_cast<std::size_t>(a)].push_back({b, cost, static_cast<int>(steps_.size()), n});
        steps_.insert(steps_.end(), fwd.begin(), fwd.end());
        adj_[static_cast<std::size_t>(b)].push_back({a, cost, static_cast<int>(steps_.size()), n});
        for (int i = n - 1; i >= 0; --i) {
            Step s = fwd[static_cast<std::size_t>(i)];
            std::swap(s.from, s.to);
            steps_.push_back(s);
        }
    }

    void link(int a, int b, Vec pa, Vec pb, double cost, int f) {
        if (cost > limit_ + kTol || !clear(pa, pb)) return;
        add_edge(a, b, cost, {Step{pa, pb, false, {}, 0, cost, f}});
    }

    // Tangent points on circle (c, r) of the lines from p.
    static int point_tangents(Vec p, Vec c, double r, Vec out[2]) {
        const double d = length(p - c);
        if (d < r - kTol) return 0;
        if (d <= r + kTol) {
            out[0] = p;
            return 1;
        }
        const double base = angle_of(p - c), al = std::acos(r / d);
        out[0] = c + dir(base + al) * r;
        out[1] = c + dir(base - al) * r;
        return 2;
    }

    void edges_point_group(int pn, Vec p, int g, int f) {
        std::vector<Reach> rs;
        reaches_from_point(p, groups_[static_cast<std::size_t>(g)], f, rs);
        for (const Reach& r : rs) link(pn, g, p, r.at, r.len, f);
    }

    void edges_circle_group(int ci, int g) {
        const Circle& C = circles_[static_cast<std::size_t>(ci)];
        for (const Core& k : groups_[static_cast<std::size_t>(g)].cores[C.face]) {
            // Tangents from the core's ends, stopped at the conductor.
            for (Vec e : {k.a, k.b}) {
                Vec t[2];
                const int n = point_tangents(e, C.c, C.r, t);
                for (int i = 0; i < n; ++i) {
                    const double d = length(e - t[i]);
                    if (d <= k.r) continue;
                    const Vec at = e + unit(t[i] - e) * k.r;
                    if (closest_point_segment(at, k.a, k.b).dist < k.r - kTol) continue;  // the line leaves through the capsule's side
                    link(tangent_node(ci, t[i]), g, t[i], at, d - k.r, C.face);
                }
            }
            // Perpendicular to the core's side: leaving the circle tangentially where its radius
            // runs along the core, so the tangent line meets the core at a right angle.
            const Vec d = k.b - k.a;
            if (length(d) <= 0) continue;
            const Vec u = unit(d);
            for (double sgn : {1.0, -1.0}) {
                const Vec t = C.c + u * (C.r * sgn);
                const double s = dot(t - k.a, u);
                if (s <= 0 || s >= length(d)) continue;
                const Vec foot = k.a + u * s;
                const double dist = length(t - foot);
                if (dist <= k.r) continue;
                link(tangent_node(ci, t), g, t, foot + unit(t - foot) * k.r, dist - k.r, C.face);
            }
        }
    }

    void edges_on_face(int f) {
        const int G = static_cast<int>(groups_.size());
        const auto F = static_cast<std::size_t>(f);
        // Conductor to conductor, straight.
        for (int g = 0; g < G; ++g)
            for (int h = g + 1; h < G; ++h)
                for (const Core& x : groups_[static_cast<std::size_t>(g)].cores[F]) {
                    for (const auto* poly : groups_[static_cast<std::size_t>(h)].polys[F])
                        if (inside_polygon(*poly, x.a)) link(g, h, x.a, x.a, 0, f);
                    for (const Core& y : groups_[static_cast<std::size_t>(h)].cores[F]) {
                        const Closest k = closest_segments(x.a, x.b, y.a, y.b);
                        const double len = std::max(0.0, k.dist - x.r - y.r);
                        const Vec u = unit(k.pb - k.pa);
                        link(g, h, k.pa + u * std::min(x.r, k.dist), k.pb - u * std::min(y.r, k.dist), len, f);
                    }
                    for (const auto* poly : groups_[static_cast<std::size_t>(g)].polys[F])
                        for (const Core& y : groups_[static_cast<std::size_t>(h)].cores[F])
                            if (inside_polygon(*poly, y.a)) link(g, h, y.a, y.a, 0, f);
                }
        // Point atoms.
        for (std::size_t i = 0; i < points_.size(); ++i) {
            const int pn = points_[i].node;
            const Node& P = nodes_[static_cast<std::size_t>(pn)];
            if (P.face != f) continue;
            const Vec p = P.at;
            for (int g = 0; g < G; ++g) edges_point_group(pn, p, g, f);
            for (std::size_t j = i + 1; j < points_.size(); ++j) {
                const Node& Q = nodes_[static_cast<std::size_t>(points_[j].node)];
                if (Q.face == f) link(pn, points_[j].node, p, Q.at, length(Q.at - p), f);
            }
            for (std::size_t c = 0; c < circles_.size(); ++c) {
                if (circles_[c].face != f) continue;
                Vec t[2];
                const int n = point_tangents(p, circles_[c].c, circles_[c].r, t);
                for (int k = 0; k < n; ++k) link(pn, tangent_node(static_cast<int>(c), t[k]), p, t[k], length(t[k] - p), f);
            }
        }
        // Circle atoms: to conductors and to each other (the four common tangents).
        for (std::size_t c = 0; c < circles_.size(); ++c) {
            if (circles_[c].face != f) continue;
            for (int g = 0; g < G; ++g) edges_circle_group(static_cast<int>(c), g);
            for (std::size_t e = c + 1; e < circles_.size(); ++e) {
                if (circles_[e].face != f) continue;
                const Circle &A = circles_[c], &B = circles_[e];
                const double d = length(B.c - A.c), phi = angle_of(B.c - A.c);
                for (int inner = 0; inner < 2; ++inner) {
                    const double rr = inner ? A.r + B.r : A.r - B.r;
                    if (d <= std::abs(rr)) continue;
                    const double al = std::acos(rr / d);
                    for (double s : {1.0, -1.0}) {
                        const Vec n = dir(phi + s * al);
                        const Vec pa = A.c + n * A.r, pb = B.c + n * (inner ? -B.r : B.r);
                        link(tangent_node(static_cast<int>(c), pa), tangent_node(static_cast<int>(e), pb), pa, pb, length(pb - pa), f);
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
    };

    std::vector<End> wall_ends(int f, int loop) const {
        std::vector<End> out;
        for (const Point& p : points_) {
            const Node& n = nodes_[static_cast<std::size_t>(p.node)];
            if (n.face == f) out.push_back({End::kPoint, p.node, n.at, p.loop, p.vertex});
        }
        for (std::size_t c = 0; c < circles_.size(); ++c)
            if (circles_[c].face == f && circles_[c].loop != loop) out.push_back({End::kCircle, static_cast<int>(c), {}});
        for (std::size_t g = 0; g < groups_.size(); ++g)
            if (groups_[g].on(f)) out.push_back({End::kGroup, static_cast<int>(g), {}});
        return out;
    }

    // The length from the end to x on face f (infinite where it can't be reached straight).
    double end_length(const End& e, int f, Vec x) const {
        switch (e.kind) {
        case End::kPoint: return length(x - e.p);
        case End::kCircle: {
            const Circle& C = circles_[static_cast<std::size_t>(e.id)];
            const double d = length(x - C.c);
            if (d < C.r - kTol) return kInf;
            return std::sqrt(std::max(0.0, d * d - C.r * C.r));
        }
        case End::kGroup: return group_reach(groups_[static_cast<std::size_t>(e.id)], f, x).first;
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
        case End::kGroup: {
            const Group& g = groups_[static_cast<std::size_t>(e.id)];
            for (const auto* poly : g.polys[f])
                if (inside_polygon(*poly, w.at(0)) || inside_polygon(*poly, w.at(w.len))) return 0;
            double best = kInf;
            for (const Core& c : g.cores[f]) best = std::min(best, std::max(0.0, w.distance(c.a, c.b) - c.r));
            return best;
        }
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
                if (clear(t[i], x)) out.push_back({tangent_node(e.id, t[i]), t[i], length(x - t[i])});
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
        if (!fixed) return true;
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

    void wall_edges() {
        const double T = surface_.thickness;
        for (std::size_t li = 0; li < loops_.size(); ++li) {
            const Loop& L = loops_[li];
            const int loop = static_cast<int>(li);
            const std::vector<End> ends[2] = {wall_ends(0, loop), wall_ends(1, loop)};
            // Lower bounds of each end's straight length to each piece.
            std::vector<double> bound[2];
            for (int f = 0; f < 2; ++f)
                for (const End& e : ends[f])
                    for (const WallPiece& w : L.pieces) bound[f].push_back(end_bound(e, f, w));
            const std::size_t np = L.pieces.size();
            for (std::size_t i = 0; i < np; ++i)
                for (std::size_t j = 0; j < np; ++j)
                    for (int wrap = -1; wrap <= 1; ++wrap) {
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
                                for (int fa = 0; fa < 2; ++fa)
                                    for (int fb = 0; fb < 2; ++fb) {
                                        double lo1, hi1, lo2, hi2;
                                        if (!end_range(ea, loop, L, i, fa, lo1, hi1) || !end_range(eb, loop, L, j, fb, lo2, hi2)) continue;
                                        cross_wall(ea, eb, A, B, base, lo1, hi1, lo2, hi2);
                                    }
                            }
                        }
                    }
        }
    }

    void cross_wall(const End& ea, const End& eb, const WallPiece& A, const WallPiece& B, double base, double lo1,
                    double hi1, double lo2, double hi2) {
        const double T = surface_.thickness;
        auto cost = [&](double s1, double s2) {
            const double ds = base + s2 - s1;
            return end_length(ea, 0, A.at(s1)) + std::sqrt(ds * ds + T * T) + end_length(eb, 1, B.at(s2));
        };
        double s1, s2;
        const double best = box_min(cost, lo1, hi1, lo2, hi2, s1, s2);
        if (!(best <= limit_ + kTol)) return;
        const Vec x1 = A.at(s1), x2 = B.at(s2);
        const double ds = base + s2 - s1, across = std::sqrt(ds * ds + T * T);
        std::vector<Leg> la, lb;
        end_legs(ea, 0, x1, la);
        end_legs(eb, 1, x2, lb);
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
                add_edge(p.node, q.node, total, st);
            }
        }
    }

    void build_edges() {
        for (int f = 0; f < 2; ++f)
            if (active_[f]) edges_on_face(f);
        if (walls()) wall_edges();
        // Along each circle, between neighbouring tangent points.
        for (std::size_t c = 0; c < circles_.size(); ++c) {
            auto& ns = on_circle_[c];
            std::sort(ns.begin(), ns.end(), [&](int a, int b) {
                return nodes_[static_cast<std::size_t>(a)].angle < nodes_[static_cast<std::size_t>(b)].angle;
            });
            for (std::size_t i = 0; i < ns.size() && ns.size() > 1; ++i) {
                const int a = ns[i], b = ns[(i + 1) % ns.size()];
                double da = nodes_[static_cast<std::size_t>(b)].angle - nodes_[static_cast<std::size_t>(a)].angle;
                if (da < 0) da += kTwoPi;
                const double len = circles_[c].r * da;
                if (len > limit_ + kTol) continue;
                const Vec pa = nodes_[static_cast<std::size_t>(a)].at, pb = nodes_[static_cast<std::size_t>(b)].at;
                add_edge(a, b, len, {Step{pa, pb, true, circles_[c].c, circles_[c].r, len, circles_[c].face}});
            }
        }
    }

    Result dijkstra() const {
        const std::size_t n = nodes_.size();
        std::vector<double> dist(n, kInf);
        std::vector<std::pair<int, std::size_t>> from(n, {-1, 0});  // previous node, edge index there
        using QE = std::tuple<double, int>;
        std::priority_queue<QE, std::vector<QE>, std::greater<QE>> q;
        dist[0] = 0;
        q.push({0.0, 0});
        while (!q.empty()) {
            auto [d, u] = q.top();
            q.pop();
            if (d > dist[static_cast<std::size_t>(u)]) continue;
            if (u == 1) break;
            const auto& es = adj_[static_cast<std::size_t>(u)];
            for (std::size_t i = 0; i < es.size(); ++i) {
                const double nd = d + es[i].cost;
                const auto v = static_cast<std::size_t>(es[i].to);
                if (nd > limit_ + kTol) continue;
                // Strictly shorter only: replacing a predecessor on a tie could close a loop
                // through zero-length edges (touching conductors). Ties go to the node settled
                // first, which is deterministic.
                if (nd < dist[v]) {
                    dist[v] = nd;
                    from[v] = {u, i};
                    q.push({nd, es[i].to});
                }
            }
        }
        Result r;
        if (!(dist[1] <= limit_ + kTol)) return r;
        r.found = true;
        r.distance = dist[1];
        for (int v = 1, hops = 0; v != 0 && static_cast<std::size_t>(hops) <= n; ++hops) {
            const auto [u, i] = from[static_cast<std::size_t>(v)];
            const Edge& e = adj_[static_cast<std::size_t>(u)][i];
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

Result shortest(const Surface& surface, double limit) {
    if (!(surface.thickness >= 0)) throw std::invalid_argument("creepage: the board's thickness must be 0 or more");
    if (surface.source.empty() || surface.target.empty() || !(limit >= 0)) {
        // Still reject bad pieces: a caller's mistake is not "no path".
        make_group(surface.source);
        make_group(surface.target);
        return {};
    }
    Graph g(surface, limit);
    return g.solve();
}

}  // namespace hd::creep
