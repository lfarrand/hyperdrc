// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/creepage.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <queue>
#include <tuple>
#include <utility>

namespace hd::creep {
namespace {

// Lengths are nm held as doubles; a point closer than this to an obstacle's boundary is on it.
constexpr double kTol = 1e-3;
constexpr double kTwoPi = 2 * std::numbers::pi;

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
    double d = std::numeric_limits<double>::infinity();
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

// A conductor piece as capsules: (a, b, r) cores, plus the polygon when it is one.
struct Core {
    Vec a, b;
    double r = 0;
};

struct Group {
    std::vector<Core> cores;
    std::vector<const std::vector<Vec>*> polys;  // filled polygons: any point inside is on the conductor
};

Group make_group(const std::vector<Piece>& pieces) {
    Group g;
    for (const Piece& p : pieces) {
        if (p.poly.size() >= 3) {
            for (std::size_t i = 0, j = p.poly.size() - 1; i < p.poly.size(); j = i++) g.cores.push_back({p.poly[j], p.poly[i], 0});
            g.polys.push_back(&p.poly);
        } else if (p.poly.empty()) {
            g.cores.push_back({p.a, p.b, p.r});
        }
    }
    return g;
}

// From point p to the group: the length and the point reached, by the straight line to the
// nearest point of each core (the caller checks it is clear).
struct Reach {
    double len;
    Vec at;
};

void reaches_from_point(Vec p, const Group& g, std::vector<Reach>& out) {
    for (const auto* poly : g.polys)
        if (inside_polygon(*poly, p)) {
            out.push_back({0, p});
            return;
        }
    for (const Core& c : g.cores) {
        const Closest k = closest_point_segment(p, c.a, c.b);
        if (k.dist <= c.r) {
            out.push_back({0, p});
            continue;
        }
        out.push_back({k.dist - c.r, k.pb + unit(p - k.pb) * c.r});
    }
}

struct Node {
    Vec at;
    int circle = -1;   // the circle atom it lies on, or -1
    double angle = 0;  // on that circle
};

struct Edge {
    int to;
    double cost;
    Step step;  // as walked from the edge's origin
};

class Graph {
public:
    Graph(const Sheet& s, double limit) : sheet_(s), limit_(limit) {
        groups_.push_back(make_group(s.source));
        groups_.push_back(make_group(s.target));
        for (const auto& b : s.bridges) groups_.push_back(make_group(b));
        for (std::size_t g = 0; g < groups_.size(); ++g) nodes_.push_back({});  // group nodes 0..G-1
        collect_atoms();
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
    };

    const Sheet& sheet_;
    double limit_;
    std::vector<Group> groups_;
    std::vector<Node> nodes_;
    std::vector<int> points_;          // point atoms (node ids)
    std::vector<Circle> circles_;      // circle atoms
    std::vector<std::vector<int>> on_circle_;  // tangent nodes per circle
    std::vector<std::vector<Edge>> adj_;

    // A lower bound of the path length through p. The walk reaches p from the source or from a
    // bridge (bridges are free to cross) and leaves it for the target or a bridge, so each half is
    // at least the straight distance to the nearest of those conductors.
    double through(Vec p, double extra = 0) const {
        auto d = [&](const Group& g) {
            double best = std::numeric_limits<double>::infinity();
            for (const auto* poly : g.polys)
                if (inside_polygon(*poly, p)) return 0.0;
            for (const Core& c : g.cores) best = std::min(best, std::max(0.0, closest_point_segment(p, c.a, c.b).dist - c.r));
            return best;
        };
        double bridge = std::numeric_limits<double>::infinity();
        for (std::size_t g = 2; g < groups_.size(); ++g) bridge = std::min(bridge, d(groups_[g]));
        return std::min(d(groups_[0]), bridge) + std::min(d(groups_[1]), bridge) - 2 * extra;
    }
    bool useful(Vec p, double extra = 0) const { return through(p, extra) <= limit_ + kTol; }

    void add_point(Vec p) {
        if (!useful(p)) return;
        points_.push_back(static_cast<int>(nodes_.size()));
        nodes_.push_back({p});
    }

    void collect_atoms() {
        for (Vec v : sheet_.outline) add_point(v);
        for (const Obstacle& o : sheet_.obstacles) {
            if (o.poly.size() >= 3) {
                for (Vec v : o.poly) add_point(v);
            } else if (o.r > 0) {
                // A round hole is one circle; a slot's straight sides are the common tangents of
                // its two end circles.
                const bool round = o.a.x == o.b.x && o.a.y == o.b.y;
                if (useful(o.a, o.r)) circles_.push_back({o.a, o.r});
                if (!round && useful(o.b, o.r)) circles_.push_back({o.b, o.r});
            }
        }
        on_circle_.resize(circles_.size());
    }

    int tangent_node(int ci, Vec p) {
        const double a = angle_of(p - circles_[static_cast<std::size_t>(ci)].c);
        for (int n : on_circle_[static_cast<std::size_t>(ci)])
            if (std::abs(nodes_[static_cast<std::size_t>(n)].angle - a) < 1e-12) return n;
        const int id = static_cast<int>(nodes_.size());
        nodes_.push_back({p, ci, a});
        adj_.emplace_back();
        on_circle_[static_cast<std::size_t>(ci)].push_back(id);
        return id;
    }

    // Is the straight segment u-v clear of every obstacle and inside the outline?
    bool clear(Vec u, Vec v) const {
        if (length(v - u) <= kTol) return true;
        std::vector<double> ts{0, 1};
        auto cuts = [&](const std::vector<Vec>& poly) {
            for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) meet_params(u, v, poly[j], poly[i], ts);
        };
        if (sheet_.outline.size() >= 3) cuts(sheet_.outline);
        for (const Obstacle& o : sheet_.obstacles) {
            if (o.poly.size() >= 3) {
                cuts(o.poly);
            } else if (o.r > 0 && closest_segments(u, v, o.a, o.b).dist < o.r - kTol) {
                return false;
            }
        }
        std::sort(ts.begin(), ts.end());
        for (std::size_t i = 0; i + 1 < ts.size(); ++i) {
            if (ts[i + 1] - ts[i] < 1e-12) continue;
            const Vec m = u + (v - u) * ((ts[i] + ts[i + 1]) / 2);
            if (sheet_.outline.size() >= 3 && !inside_polygon(sheet_.outline, m) &&
                polygon_boundary_distance(sheet_.outline, m) > kTol)
                return false;
            for (const Obstacle& o : sheet_.obstacles)
                if (o.poly.size() >= 3 && inside_polygon(o.poly, m) && polygon_boundary_distance(o.poly, m) > kTol) return false;
        }
        return true;
    }

    void link(int a, int b, Vec pa, Vec pb, double cost) {
        if (cost > limit_ + kTol || !clear(pa, pb)) return;
        Step s{pa, pb, false, {}, 0, cost};
        adj_[static_cast<std::size_t>(a)].push_back({b, cost, s});
        Step r{pb, pa, false, {}, 0, cost};
        adj_[static_cast<std::size_t>(b)].push_back({a, cost, r});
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

    void edges_point_group(int pn, Vec p, int g) {
        std::vector<Reach> rs;
        reaches_from_point(p, groups_[static_cast<std::size_t>(g)], rs);
        for (const Reach& r : rs) link(pn, g, p, r.at, r.len);
    }

    void edges_circle_group(int ci, int g) {
        const Circle& C = circles_[static_cast<std::size_t>(ci)];
        for (const Core& k : groups_[static_cast<std::size_t>(g)].cores) {
            // Tangents from the core's ends, stopped at the conductor.
            for (Vec e : {k.a, k.b}) {
                Vec t[2];
                const int n = point_tangents(e, C.c, C.r, t);
                for (int i = 0; i < n; ++i) {
                    const double d = length(e - t[i]);
                    if (d <= k.r) continue;
                    const Vec at = e + unit(t[i] - e) * k.r;
                    if (closest_point_segment(at, k.a, k.b).dist < k.r - kTol) continue;  // the line leaves through the capsule's side
                    link(tangent_node(ci, t[i]), g, t[i], at, d - k.r);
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
                link(tangent_node(ci, t), g, t, foot + unit(t - foot) * k.r, dist - k.r);
            }
        }
    }

    void build_edges() {
        const int G = static_cast<int>(groups_.size());
        // Conductor to conductor, straight.
        for (int g = 0; g < G; ++g)
            for (int h = g + 1; h < G; ++h)
                for (const Core& x : groups_[static_cast<std::size_t>(g)].cores) {
                    for (const auto* poly : groups_[static_cast<std::size_t>(h)].polys)
                        if (inside_polygon(*poly, x.a)) link(g, h, x.a, x.a, 0);
                    for (const Core& y : groups_[static_cast<std::size_t>(h)].cores) {
                        const Closest k = closest_segments(x.a, x.b, y.a, y.b);
                        const double len = std::max(0.0, k.dist - x.r - y.r);
                        const Vec u = unit(k.pb - k.pa);
                        link(g, h, k.pa + u * std::min(x.r, k.dist), k.pb - u * std::min(y.r, k.dist), len);
                    }
                    for (const auto* poly : groups_[static_cast<std::size_t>(g)].polys)
                        for (const Core& y : groups_[static_cast<std::size_t>(h)].cores)
                            if (inside_polygon(*poly, y.a)) link(g, h, y.a, y.a, 0);
                }
        // Point atoms.
        for (std::size_t i = 0; i < points_.size(); ++i) {
            const int pn = points_[i];
            const Vec p = nodes_[static_cast<std::size_t>(pn)].at;
            for (int g = 0; g < G; ++g) edges_point_group(pn, p, g);
            for (std::size_t j = i + 1; j < points_.size(); ++j) {
                const Vec q = nodes_[static_cast<std::size_t>(points_[j])].at;
                link(pn, points_[j], p, q, length(q - p));
            }
            for (std::size_t c = 0; c < circles_.size(); ++c) {
                Vec t[2];
                const int n = point_tangents(p, circles_[c].c, circles_[c].r, t);
                for (int k = 0; k < n; ++k) link(pn, tangent_node(static_cast<int>(c), t[k]), p, t[k], length(t[k] - p));
            }
        }
        // Circle atoms: to conductors and to each other (the four common tangents).
        for (std::size_t c = 0; c < circles_.size(); ++c) {
            for (int g = 0; g < G; ++g) edges_circle_group(static_cast<int>(c), g);
            for (std::size_t e = c + 1; e < circles_.size(); ++e) {
                const Circle &A = circles_[c], &B = circles_[e];
                const double d = length(B.c - A.c), phi = angle_of(B.c - A.c);
                for (int inner = 0; inner < 2; ++inner) {
                    const double rr = inner ? A.r + B.r : A.r - B.r;
                    if (d <= std::abs(rr)) continue;
                    const double al = std::acos(rr / d);
                    for (double s : {1.0, -1.0}) {
                        const Vec n = dir(phi + s * al);
                        const Vec pa = A.c + n * A.r, pb = B.c + n * (inner ? -B.r : B.r);
                        link(tangent_node(static_cast<int>(c), pa), tangent_node(static_cast<int>(e), pb), pa, pb, length(pb - pa));
                    }
                }
            }
        }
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
                adj_[static_cast<std::size_t>(a)].push_back({b, len, {pa, pb, true, circles_[c].c, circles_[c].r, len}});
                adj_[static_cast<std::size_t>(b)].push_back({a, len, {pb, pa, true, circles_[c].c, circles_[c].r, len}});
            }
        }
    }

    Result dijkstra() const {
        const std::size_t n = nodes_.size();
        std::vector<double> dist(n, std::numeric_limits<double>::infinity());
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
        for (int v = 1; v != 0 && r.path.size() <= n;) {
            const auto [u, i] = from[static_cast<std::size_t>(v)];
            r.path.push_back(adj_[static_cast<std::size_t>(u)][i].step);
            v = u;
        }
        std::reverse(r.path.begin(), r.path.end());
        return r;
    }
};

}  // namespace

Result shortest(const Sheet& sheet, double limit) {
    if (sheet.source.empty() || sheet.target.empty() || !(limit >= 0)) return {};
    Graph g(sheet, limit);
    return g.solve();
}

}  // namespace hd::creep
