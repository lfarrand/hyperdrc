// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's creepage graph with a minimum groove width: see kicad_groove.hpp. The names of
// the KiCad functions are beside the code that follows them (pcbnew/drc/drc_creepage_utils.cpp).
#include "kicad_groove.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <queue>
#include <set>
#include <tuple>
#include <unordered_map>

#include "kicad_int.hpp"
#include "poly_index.hpp"

namespace hd::creep::kicad {
namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

kicad_int::P point(Vec v) { return {std::llround(v.x), std::llround(v.y)}; }
Vec whole(Vec v) { return {std::trunc(v.x), std::trunc(v.y)}; }  // VECTOR2I( VECTOR2D )
double norm2(Vec v) { return v.x * v.x + v.y * v.y; }

struct Box {
    double x0 = kInf, y0 = kInf, x1 = -kInf, y1 = -kInf;
    void add(Vec p, double r = 0) {
        x0 = std::min(x0, p.x - r);
        y0 = std::min(y0, p.y - r);
        x1 = std::max(x1, p.x + r);
        y1 = std::max(y1, p.y + r);
    }
    bool meets(const Box& o) const { return x0 <= o.x1 && o.x0 <= x1 && y0 <= o.y1 && o.y0 <= y1; }
    bool holds(const Box& o) const { return x0 <= o.x0 && y0 <= o.y0 && x1 >= o.x1 && y1 >= o.y1; }
    Box grown(double d) const { return {x0 - d, y0 - d, x1 + d, y1 + d}; }
};

// Lines and boxes by the cells of a square grid. A query gives each number one time, in
// increasing order.
class LineGrid {
public:
    LineGrid() = default;
    LineGrid(const Box& all, std::size_t count) {
        if (count == 0 || !(all.x1 >= all.x0)) return;
        box_ = all.grown(1000);
        const double w = box_.x1 - box_.x0, h = box_.y1 - box_.y0;
        cell_ = std::max({std::sqrt(w * h / static_cast<double>(count)), std::max(w, h) / 1024, 1.0});
        nx_ = static_cast<std::size_t>(w / cell_) + 1;
        ny_ = static_cast<std::size_t>(h / cell_) + 1;
        cells_.resize(nx_ * ny_);
    }
    void add_line(std::uint32_t id, Vec a, Vec b, double pad = 0) {
        along(a, b, pad + 1, [&](std::size_t c) { cells_[c].push_back(id); });
    }
    void add_box(std::uint32_t id, const Box& b) {
        cells(b, [&](std::size_t c) { cells_[c].push_back(id); });
    }
    std::vector<std::uint32_t> near_line(Vec a, Vec b, double pad) const {
        std::vector<std::uint32_t> out;
        if (!cells_.empty()) along(a, b, pad, [&](std::size_t c) { out.insert(out.end(), cells_[c].begin(), cells_[c].end()); });
        return single(std::move(out));
    }
    std::vector<std::uint32_t> near_box(const Box& b) const {
        std::vector<std::uint32_t> out;
        if (!cells_.empty()) cells(b, [&](std::size_t c) { out.insert(out.end(), cells_[c].begin(), cells_[c].end()); });
        return single(std::move(out));
    }

private:
    Box box_;
    double cell_ = 1;
    std::size_t nx_ = 0, ny_ = 0;
    std::vector<std::vector<std::uint32_t>> cells_;

    static std::vector<std::uint32_t> single(std::vector<std::uint32_t> v) {
        std::sort(v.begin(), v.end());
        v.erase(std::unique(v.begin(), v.end()), v.end());
        return v;
    }
    static std::size_t index(double v, double from, double cell, std::size_t n) {
        return static_cast<std::size_t>(std::clamp((v - from) / cell, 0.0, static_cast<double>(n - 1)));
    }
    template <class F>
    void cells(const Box& b, F&& fn) const {
        if (!box_.meets(b)) return;
        const std::size_t x1 = index(b.x1, box_.x0, cell_, nx_), y1 = index(b.y1, box_.y0, cell_, ny_);
        for (std::size_t y = index(b.y0, box_.y0, cell_, ny_); y <= y1; ++y)
            for (std::size_t x = index(b.x0, box_.x0, cell_, nx_); x <= x1; ++x) fn(y * nx_ + x);
    }
    // The cells within `pad` of the line a-b, row by row.
    template <class F>
    void along(Vec a, Vec b, double pad, F&& fn) const {
        if (a.y > b.y) std::swap(a, b);
        Box all;
        all.add(a, pad);
        all.add(b, pad);
        if (!box_.meets(all)) return;
        const std::size_t last = index(all.y1, box_.y0, cell_, ny_);
        const double slope = b.y > a.y ? (b.x - a.x) / (b.y - a.y) : 0;
        for (std::size_t y = index(all.y0, box_.y0, cell_, ny_); y <= last; ++y) {
            const double lo = box_.y0 + cell_ * static_cast<double>(y) - pad - 1, hi = lo + cell_ + 2 * pad + 2;
            double xa = a.x, xb = b.x;
            if (b.y > a.y) {
                xa = a.x + slope * (std::clamp(lo, a.y, b.y) - a.y);
                xb = a.x + slope * (std::clamp(hi, a.y, b.y) - a.y);
            }
            if (xa > xb) std::swap(xa, xb);
            if (xa - pad > box_.x1 || xb + pad < box_.x0) continue;
            const std::size_t x1 = index(xb + pad + 1, box_.x0, cell_, nx_);
            for (std::size_t x = index(xa - pad - 1, box_.x0, cell_, nx_); x <= x1; ++x) fn(y * nx_ + x);
        }
    }
};

// A BE_SHAPE.
struct Wall {
    enum class Kind { Point, Circle, Arc } kind = Kind::Point;
    Vec at;        // the point, or the centre
    double r = 0;  // 0 for a point
    KicadArc arc{};
    Box box() const {
        Box b;
        b.add(at, r);
        return b;
    }
};

// GetPaths, between two BE_SHAPEs.
std::vector<Connection> wall_paths(const Wall& x, const Wall& y, double max_weight) {
    using K = Wall::Kind;
    auto turn = [](std::vector<Connection> v) {
        for (auto& c : v) std::swap(c.a1, c.a2);
        return v;
    };
    const Circle cx{x.at, x.r}, cy{y.at, y.r};
    if (x.kind == K::Point) {
        if (y.kind == K::Point) return edge_point_point(x.at, y.at, max_weight);
        if (y.kind == K::Circle) return edge_point_circle(x.at, cy, max_weight);
        return edge_point_arc(x.at, y.arc, max_weight);
    }
    if (y.kind == K::Point) return turn(wall_paths(y, x, max_weight));
    if (x.kind == K::Circle) return y.kind == K::Circle ? edge_circle_circle(cx, cy, max_weight) : edge_circle_arc(cx, y.arc, max_weight);
    return y.kind == K::Circle ? turn(edge_circle_arc(cy, x.arc, max_weight)) : edge_arc_arc(x.arc, y.arc, max_weight);
}

// GeneratePaths' first test of a pair, by position and radius.
bool in_reach(Vec p, double r1, Vec q, double r2, double max_weight) {
    const double t = max_weight + r1 + r2;
    return norm2(p - q) <= t * t;
}

// The graph's points and steps. A graph for a pair of nets has the graph of the board's edge under
// it and adds to it.
struct Graph {
    struct Node {
        int wall;
        Vec at;
    };
    struct Link {
        int to;
        double weight;
        double need;    // the target must be at least this (ConnectChildren's test on a circle)
        bool rim;       // along the wall, else straight
    };
    using Key = std::tuple<int, double, double>;

    const Graph* under = nullptr;
    int first = 0;
    std::vector<Node> nodes;
    std::map<Key, int> index;
    std::unordered_map<int, std::vector<Link>> links;
    std::unordered_map<int, std::vector<int>> rim;  // per round wall: the points that ConnectChildren joins
    std::set<int> skips;                            // points that have their step across the last of the wall

    explicit Graph(const Graph* base = nullptr) : under(base), first(base ? base->size() : 0) {}
    int size() const { return first + static_cast<int>(nodes.size()); }
    const Node& node(int i) const { return i < first ? under->node(i) : nodes[static_cast<std::size_t>(i - first)]; }
    int find(const Key& k) const {
        if (const auto it = index.find(k); it != index.end()) return it->second;
        return under ? under->find(k) : -1;
    }
    // AddNode: a point of a wall is one node.
    int add(int wall, Vec at) {
        const Key k{wall, at.x, at.y};
        if (const int i = find(k); i >= 0) return i;
        nodes.push_back({wall, at});
        return index[k] = size() - 1;
    }
    bool on_rim(int wall, int n) const {
        const auto it = rim.find(wall);
        return (it != rim.end() && std::find(it->second.begin(), it->second.end(), n) != it->second.end()) || (under && under->on_rim(wall, n));
    }
    bool skipped(int n) const { return skips.count(n) || (under && under->skipped(n)); }
    void link(int a, int b, double weight, double need, bool along) {
        if (!(weight >= 0)) return;  // Solve ignores a negative weight, and one that is not a number
        links[a].push_back({b, weight, need, along});
        links[b].push_back({a, weight, need, along});
    }
    template <class F>
    void each_link(int n, F&& fn) const {
        if (n < first) under->each_link(n, fn);
        if (const auto it = links.find(n); it != links.end())
            for (const Link& l : it->second) fn(l);
    }
};

}  // namespace

struct GrooveEdge::Impl {
    GrooveBoard board;
    GrooveSquare square;
    std::vector<Wall> walls;
    bool overlapping = false;  // m_hasOverlappingCutouts
    // The parts of the edge that a step can cross, by item.
    struct Part {
        Vec a, b;
        int item;
        int curve = -1;  // into `arcs`
        bool circle = false;
    };
    std::vector<Part> parts;
    std::vector<WallArc> arcs;
    LineGrid part_grid;
    // The outline polygon.
    std::vector<std::unique_ptr<PolyIndex>> inside;
    struct LoopSide {
        Vec a, b;
        int loop;
    };
    std::vector<LoopSide> loop_sides;
    LineGrid loop_grid;
    Graph graph[2];  // as KiCad's Linux build squares the width, and as the macOS build does
    bool two = false;  // they are different: both are in use

    explicit Impl(GrooveBoard b) : board(std::move(b)), square(groove_square(board.width)) {
        make_walls();
        make_parts();
        make_loops();
        two = square.linux_build != square.macos_build;
        connect(graph[0], square.linux_build);
        if (two) connect(graph[1], square.macos_build);
    }

    // TransformEdgeToCreepShapes and RemoveDuplicatedShapes.
    void make_walls() {
        std::vector<Box> cutouts;
        std::set<std::tuple<double, double, double>> seen;  // a point has radius 0
        for (const EdgeItem& e : board.items) {
            Box b;
            for (Vec p : e.points) {
                b.add(p);
                if (seen.insert({p.x, p.y, 0}).second) walls.push_back({Wall::Kind::Point, p, 0, {}});
            }
            if (e.kind == EdgeItem::Kind::Circle) {
                b.add(e.circle.c, e.circle.r);
                if (seen.insert({e.circle.c.x, e.circle.c.y, e.circle.r}).second) walls.push_back({Wall::Kind::Circle, e.circle.c, e.circle.r, {}});
            }
            if (e.kind == EdgeItem::Kind::Arc) walls.push_back({Wall::Kind::Arc, e.arc.c, e.arc.r, e.arc});
            if (e.kind == EdgeItem::Kind::Circle || e.kind == EdgeItem::Kind::Polygon) cutouts.push_back(b.grown(std::trunc(e.width / 2)));
        }
        std::sort(cutouts.begin(), cutouts.end(), [](const Box& p, const Box& q) { return p.x0 < q.x0; });
        for (std::size_t i = 0; i < cutouts.size() && !overlapping; ++i)
            for (std::size_t j = i + 1; j < cutouts.size() && cutouts[j].x0 <= cutouts[i].x1; ++j)
                if (cutouts[i].meets(cutouts[j]) && !cutouts[i].holds(cutouts[j]) && !cutouts[j].holds(cutouts[i])) {
                    overlapping = true;
                    break;
                }
    }

    void make_parts() {
        Box all;
        for (std::size_t i = 0; i < board.items.size(); ++i) {
            const EdgeItem& e = board.items[i];
            const int item = static_cast<int>(i);
            for (const auto& [a, b] : e.sides) {
                all.add(a);
                all.add(b);
                parts.push_back({a, b, item});
            }
            if (e.kind == EdgeItem::Kind::Circle) {
                all.add(e.circle.c, e.circle.r + 10);
                parts.push_back({e.circle.c, {e.circle.r, 0}, item, -1, true});
            }
            if (e.kind == EdgeItem::Kind::Arc) {
                const WallArc w = wall_arc(e.arc.c, e.arc.r, e.arc.start, e.arc.end);
                all.add(w.c, w.r + 10);
                parts.push_back({w.c, {w.r, 0}, item, static_cast<int>(arcs.size())});
                arcs.push_back(w);
            }
        }
        part_grid = LineGrid(all, parts.size());
        for (std::size_t i = 0; i < parts.size(); ++i) {
            const Part& p = parts[i];
            if (p.circle || p.curve >= 0) {
                Box b;
                b.add(p.a, p.b.x + 10);
                part_grid.add_box(static_cast<std::uint32_t>(i), b);
            } else {
                part_grid.add_line(static_cast<std::uint32_t>(i), p.a, p.b);
            }
        }
    }

    void make_loops() {
        Box all;
        for (std::size_t l = 0; l < board.loops.size(); ++l) {
            const auto& poly = board.loops[l].poly;
            inside.push_back(std::make_unique<PolyIndex>(poly));
            for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
                all.add(poly[i]);
                loop_sides.push_back({poly[j], poly[i], static_cast<int>(l)});
            }
        }
        loop_grid = LineGrid(all, loop_sides.size());
        for (std::size_t i = 0; i < loop_sides.size(); ++i) loop_grid.add_line(static_cast<std::uint32_t>(i), loop_sides[i].a, loop_sides[i].b);
    }

    // SHAPE_POLY_SET::Contains or PointOnEdge, with a tolerance: KiCad adds 1 nm to it.
    bool on_board(Vec p, double tolerance) const {
        std::vector<char> near(board.loops.size(), 0);
        const double t = tolerance + 1;
        for (std::uint32_t i : loop_grid.near_line(p, p, t + 1)) {
            const LoopSide& s = loop_sides[i];
            char& n = near[static_cast<std::size_t>(s.loop)];
            if (!n && static_cast<double>(kicad_int::squared_distance(point(s.a), point(s.b), point(p))) <= t * t) n = 1;
        }
        for (std::size_t o = 0; o < board.loops.size(); ++o) {
            if (!board.loops[o].outer || !(near[o] || inside[o]->inside(p))) continue;
            bool clear = true;
            for (std::size_t h = 0; h < board.loops.size() && clear; ++h) {
                const EdgeLoop& hole = board.loops[h];
                if (!hole.outer && (hole.owner < 0 || hole.owner == static_cast<int>(o))) clear = near[h] || !inside[h]->inside(p);
            }
            if (clear) return true;
        }
        return false;
    }

    // SegmentIntersectsBoard, then the middle of the step.
    bool allows(Vec a1, Vec a2, std::int64_t sq) const {
        const Vec u = whole(a1), v = whole(a2);
        std::vector<Vec> at;
        for (std::uint32_t i : part_grid.near_line(u, v, 10)) {
            const Part& p = parts[i];
            if (p.circle) circle_crossings(u, v, {p.a, p.b.x}, at);
            else if (p.curve >= 0) arc_crossings(u, v, arcs[static_cast<std::size_t>(p.curve)], at);
            else if (const auto x = edge_crossing(u, v, p.a, p.b)) at.push_back(*x);
        }
        return groove_allows(std::move(at), sq) && on_board(whole((a1 + a2) * 0.5), 100);
    }

    // ConnectChildren: the way along wall w between two of its points.
    void connect_rim(Graph& g, int w, int n1, int n2) const {
        const Wall& wall = walls[static_cast<std::size_t>(w)];
        const Vec a = g.node(n1).at, b = g.node(n2).at;
        const bool arc = wall.kind == Wall::Kind::Arc;
        if (overlapping && !rim_on_board(wall, a, b)) return;
        const double weight = arc ? arc_travel(wall.arc, a, b) : circle_travel(wall.r, a, b);
        if (!(weight > board.width)) return;  // KiCad: "this path will be shorted by another one"
        // ShortenChildDueToGV
        const GrooveSkip skip = groove_skip(wall.at, wall.r, a, b, board.width);
        const int top = skip.to_b ? n2 : n1, other = skip.to_b ? n1 : n2;
        // A width above the diameter: KiCad converts a value that is not a number, and gets the same
        // point each time. The centre stands for it (no path meets it in another way).
        const Vec leave = std::isnan(skip.leave.x) ? wall.at : skip.leave;
        const int s = g.add(w, leave);
        g.link(other, s, weight - board.width, arc ? 0 : weight, true);
        if (!g.skipped(top)) {
            g.skips.insert(top);
            g.link(s, top, board.width, 0, false);
        }
    }

    // The test for cutouts that overlap: part of a wall can be in the other cutout.
    bool rim_on_board(const Wall& w, Vec a, Vec b) const {
        double from, turn;
        if (w.kind == Wall::Kind::Arc) {
            from = angle_in_arc(w.arc, a);
            turn = angle_in_arc(w.arc, b) - from;
        } else {
            from = angle_of_deg(a - w.at);
            turn = angle_of_deg(b - w.at) - from;
            while (turn > 180) turn -= 360;
            while (turn < -180) turn += 360;
        }
        for (int i = 0; i <= 8; ++i) {
            const double at = (from + turn * i / 8) * (std::numbers::pi / 180);
            if (!on_board(whole({w.at.x + w.r * std::cos(at), w.at.y + w.r * std::sin(at)}), board.max_error + 1000)) return false;
        }
        return true;
    }

    // Puts a point on a round wall's list, and joins it to those that are there.
    void add_to_rim(Graph& g, int w, int n) const {
        if (g.on_rim(w, n)) return;
        for (const Graph* at = &g; at; at = at->under)
            if (const auto it = at->rim.find(w); it != at->rim.end()) {
                const std::vector<int> others = it->second;
                for (int m : others) connect_rim(g, w, m, n);
            }
        g.rim[w].push_back(n);
    }

    // GeneratePaths( maxConstraint, Edge_Cuts )
    void connect(Graph& g, std::int64_t sq) const {
        for (std::size_t w = 0; w < walls.size(); ++w)
            if (walls[w].kind == Wall::Kind::Point) g.add(static_cast<int>(w), walls[w].at);
        std::vector<std::pair<int, int>> rims;  // in the order found: every point is there before the first is joined
        for (std::size_t i = 0; i < walls.size(); ++i)
            for (std::size_t j = i + 1; j < walls.size(); ++j) {
                const Wall &x = walls[i], &y = walls[j];
                if (!in_reach(x.at, x.r, y.at, y.r, board.max_weight)) continue;
                for (const Connection& pc : wall_paths(x, y, board.max_weight)) {
                    if (!allows(pc.a1, pc.a2, sq)) continue;
                    const int a = g.add(static_cast<int>(i), whole(pc.a1)), b = g.add(static_cast<int>(j), whole(pc.a2));
                    if (x.kind != Wall::Kind::Point) rims.emplace_back(static_cast<int>(i), a);
                    if (y.kind != Wall::Kind::Point) rims.emplace_back(static_cast<int>(j), b);
                    g.link(a, b, pc.weight, 0, false);
                }
            }
        for (const auto& [w, n] : rims) add_to_rim(g, w, n);
    }
};

GrooveEdge::GrooveEdge(GrooveBoard board) : impl_(std::make_unique<Impl>(std::move(board))) {}
GrooveEdge::~GrooveEdge() = default;
bool GrooveEdge::allows(Vec a1, Vec a2) const { return impl_->allows(a1, a2, impl_->square.linux_build); }
bool GrooveEdge::on_board(Vec p, double tolerance) const { return impl_->on_board(p, tolerance); }

namespace {

// A CU_SHAPE.
struct Copper {
    enum class Kind { Segment, Circle, Arc } kind = Kind::Segment;
    Segment segment{};
    Circle circle{};
    const KicadArc* arc = nullptr;
    Vec at;        // GetPos
    double r = 0;  // GetRadius
    Box box;
    int piece = 0;
};

std::vector<Copper> copper_of(const std::vector<Piece>& pieces) {
    std::vector<Copper> out;
    auto segment = [&](Vec a, Vec b, double r, int piece) {
        Copper c;
        c.segment = {a, b, 2 * r};
        c.at = position_of(c.segment);
        c.r = radius_of(c.segment);
        c.box.add(a, r);
        c.box.add(b, r);
        c.piece = piece;
        out.push_back(c);
    };
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        const Piece& p = pieces[i];
        const int piece = static_cast<int>(i);
        if (p.kicad_arc) {
            Copper c;
            c.kind = Copper::Kind::Arc;
            c.arc = &p.arc;
            c.at = p.arc.c;
            c.r = std::trunc(p.arc.r);
            c.box.add(p.arc.c, p.arc.r + p.arc.width / 2);
            c.piece = piece;
            out.push_back(c);
        } else if (p.poly.size() >= 3) {
            for (std::size_t k = 0, j = p.poly.size() - 1; k < p.poly.size(); j = k++) segment(p.poly[j], p.poly[k], 0, piece);
        } else if (p.poly.empty() && !p.stroke && p.a.x == p.b.x && p.a.y == p.b.y) {
            Copper c;
            c.kind = Copper::Kind::Circle;
            c.circle = {p.a, p.r};
            c.at = p.a;
            c.r = std::trunc(p.r);
            c.box.add(p.a, p.r);
            c.piece = piece;
            out.push_back(c);
        } else if (p.poly.empty()) {
            segment(p.a, p.b, p.r, piece);
        }
    }
    return out;
}

// GetPaths, between two CU_SHAPEs.
std::vector<Connection> copper_paths(const Copper& x, const Copper& y, double max_weight) {
    using K = Copper::Kind;
    switch (x.kind) {
        case K::Arc:
            if (y.kind == K::Arc) return arc_arc(*x.arc, *y.arc, max_weight);
            return y.kind == K::Circle ? arc_circle(*x.arc, y.circle, max_weight) : arc_segment(*x.arc, y.segment, max_weight);
        case K::Circle:
            if (y.kind == K::Arc) return circle_arc(x.circle, *y.arc, max_weight);
            return y.kind == K::Circle ? circle_circle(x.circle, y.circle, max_weight) : circle_segment(x.circle, y.segment, max_weight);
        default:
            if (y.kind == K::Arc) return segment_arc(x.segment, *y.arc, max_weight);
            return y.kind == K::Circle ? segment_circle(x.segment, y.circle, max_weight) : segment_segment(x.segment, y.segment, max_weight);
    }
}

// GetPaths, from a CU_SHAPE to a BE_SHAPE. The points are KiCad's.
std::vector<Connection> copper_wall_paths(const Copper& x, const Wall& w, double max_weight) {
    using K = Copper::Kind;
    if (w.kind == Wall::Kind::Point) {
        if (x.kind == K::Arc) return arc_point(*x.arc, w.at, max_weight);
        return x.kind == K::Circle ? circle_point(x.circle, w.at, max_weight) : segment_point(x.segment, w.at, max_weight);
    }
    if (x.kind == K::Arc) return {};  // GrooveNetwork::unreached
    if (w.kind == Wall::Kind::Arc) return x.kind == K::Circle ? circle_rim(x.circle, w.arc, max_weight) : segment_rim(x.segment, w.arc, max_weight);
    auto out = x.kind == K::Circle ? circle_hole(x.circle, {w.at, w.r}, max_weight) : segment_hole(x.segment, {w.at, w.r}, max_weight);
    for (Connection& c : out) {
        c.a1 = c.k1;
        c.a2 = c.k2;
    }
    return out;
}

}  // namespace

struct GrooveNetwork::Impl {
    std::shared_ptr<const GrooveEdge> edge;
    std::vector<std::pair<Vec, Vec>> barriers;
    LineGrid barrier_grid;
    std::vector<std::vector<Piece>> conductors;
    std::vector<std::vector<Copper>> copper;
    std::vector<std::optional<LineGrid>> copper_grid;
    double limit = 0;
    bool one_target = false;
    std::size_t unreached = 0, unsettled = 0;

    // A step from a net to the board's edge.
    struct Leg {
        int wall;
        Vec at, copper;
        double weight;
        int piece;
    };
    std::map<std::tuple<std::size_t, double, int>, std::vector<Leg>> legs;  // by conductor, target and build

    // PATH_CONNECTION::isValid on a copper layer.
    bool allows(Vec a1, Vec a2, std::int64_t sq) const {
        const auto u = point(whole(a1)), v = point(whole(a2));
        for (std::uint32_t i : barrier_grid.near_line(whole(a1), whole(a2), 1))
            if (kicad_int::intersects(u, v, point(barriers[i].first), point(barriers[i].second))) return false;
        return edge->impl().allows(a1, a2, sq);
    }

    const std::vector<Leg>& legs_of(std::size_t c, double target, int build, std::int64_t sq) {
        const auto [it, fresh] = legs.try_emplace({c, target, build});
        if (!fresh) return it->second;
        const auto& walls = edge->impl().walls;
        for (std::size_t w = 0; w < walls.size(); ++w) {
            const Wall& wall = walls[w];
            const Box near = wall.box().grown(target + 2);
            std::vector<Leg> found;
            for (const Copper& k : copper[c]) {
                if (!k.box.meets(near) || !in_reach(k.at, k.r, wall.at, wall.r, target)) continue;
                for (const Connection& pc : copper_wall_paths(k, wall, target)) found.push_back({static_cast<int>(w), pc.a2, pc.a1, pc.weight, k.piece});
            }
            // Of the steps to a corner only the shortest is of use. On a round wall each one counts:
            // the points it makes there change the steps along the wall.
            const bool corner = wall.kind == Wall::Kind::Point;
            if (corner) std::stable_sort(found.begin(), found.end(), [](const Leg& a, const Leg& b) { return a.weight < b.weight; });
            for (const Leg& l : found)
                if (allows(l.copper, l.at, sq)) {
                    it->second.push_back(l);
                    if (corner) break;
                }
        }
        return it->second;
    }

    const LineGrid& grid_of(std::size_t c) {
        auto& g = copper_grid[c];
        if (!g) {
            Box all;
            for (const Copper& k : copper[c]) {
                all.add({k.box.x0, k.box.y0});
                all.add({k.box.x1, k.box.y1});
            }
            g.emplace(all, copper[c].size());
            for (std::size_t i = 0; i < copper[c].size(); ++i) {
                const Copper& k = copper[c][i];
                if (k.kind == Copper::Kind::Segment) g->add_line(static_cast<std::uint32_t>(i), k.segment.a, k.segment.b, k.segment.width / 2);
                else g->add_box(static_cast<std::uint32_t>(i), k.box);
            }
        }
        return *g;
    }

    // Straight from copper to copper.
    void direct(std::size_t a, std::size_t b, double target, std::int64_t sq, Result& best) {
        struct Candidate {
            Connection pc;
            int from, to;
        };
        std::vector<Candidate> found;
        const LineGrid& grid = grid_of(b);
        for (const Copper& x : copper[a])
            for (std::uint32_t i : grid.near_box(x.box.grown(target + 2))) {
                const Copper& y = copper[b][i];
                if (!x.box.grown(target + 2).meets(y.box) || !in_reach(x.at, x.r, y.at, y.r, target)) continue;
                for (const Connection& pc : copper_paths(x, y, target))
                    if (pc.weight >= 0) found.push_back({pc, x.piece, y.piece});
            }
        std::stable_sort(found.begin(), found.end(), [](const Candidate& p, const Candidate& q) { return p.pc.weight < q.pc.weight; });
        for (const Candidate& c : found) {
            if (!(c.pc.weight < best.distance)) return;
            if (!allows(c.pc.a1, c.pc.a2, sq)) continue;
            best = {true, c.pc.weight, {Step{c.pc.a1, c.pc.a2, false, {}, 0, c.pc.weight, 0}}, c.from, c.to};
            return;
        }
    }

    // Solve, with KiCad's graph for the pair.
    Result solve(std::size_t a, std::size_t b, double cutoff, int build) {
        const auto& e = edge->impl();
        const std::int64_t sq = build ? e.square.macos_build : e.square.linux_build;
        const double target = one_target ? limit : cutoff;
        Result best;
        direct(a, b, target, sq, best);
        const auto &out = legs_of(a, target, build, sq), &in = legs_of(b, target, build, sq);
        if (out.empty() || in.empty()) return kept(best, cutoff);
        Graph g(&e.graph[build]);
        std::vector<std::pair<int, const Leg*>> starts;
        std::unordered_map<int, const Leg*> ends;
        std::vector<std::pair<int, int>> rims;
        for (const auto* legs_in : {&out, &in})
            for (const Leg& l : *legs_in) {
                const int n = g.add(l.wall, l.at);
                if (e.walls[static_cast<std::size_t>(l.wall)].kind != Wall::Kind::Point) rims.emplace_back(l.wall, n);
                if (!(l.weight >= 0)) continue;
                if (legs_in == &out) {
                    starts.emplace_back(n, &l);
                } else if (const auto [it, fresh] = ends.try_emplace(n, &l); !fresh && l.weight < it->second->weight) {
                    it->second = &l;
                }
            }
        for (const auto& [w, n] : rims) e.add_to_rim(g, w, n);

        struct Reached {
            double d = kInf;
            int from = -1;
            const Leg* leg = nullptr;
            Graph::Link via{};
        };
        std::vector<Reached> at(static_cast<std::size_t>(g.size()));
        using Entry = std::pair<double, int>;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<>> queue;
        for (const auto& [n, l] : starts)
            if (Reached& r = at[static_cast<std::size_t>(n)]; l->weight < r.d) {
                r = {l->weight, -1, l, {}};
                queue.emplace(r.d, n);
            }
        int last = -1;
        double shortest = best.distance;
        while (!queue.empty()) {
            const auto [d, n] = queue.top();
            queue.pop();
            if (d >= shortest || d > cutoff) break;
            if (d > at[static_cast<std::size_t>(n)].d) continue;
            if (const auto it = ends.find(n); it != ends.end() && d + it->second->weight < shortest) {
                shortest = d + it->second->weight;
                last = n;
            }
            g.each_link(n, [&](const Graph::Link& l) {
                Reached& r = at[static_cast<std::size_t>(l.to)];
                if (l.need > target || !(d + l.weight < r.d)) return;
                r = {d + l.weight, n, nullptr, l};
                queue.emplace(r.d, l.to);
            });
        }
        if (last < 0) return kept(best, cutoff);
        Result r;
        r.found = true;
        r.distance = shortest;
        const Leg* end = ends.at(last);
        r.target_piece = end->piece;
        r.path.push_back({g.node(last).at, end->copper, false, {}, 0, end->weight, 0});
        for (int n = last;;) {
            const Reached& here = at[static_cast<std::size_t>(n)];
            const Vec to = g.node(n).at;
            if (here.leg) {
                r.source_piece = here.leg->piece;
                r.path.push_back({here.leg->copper, to, false, {}, 0, here.leg->weight, 0});
                break;
            }
            const Wall& w = e.walls[static_cast<std::size_t>(g.node(n).wall)];
            r.path.push_back({g.node(here.from).at, to, here.via.rim, here.via.rim ? w.at : Vec{}, here.via.rim ? w.r : 0, here.via.weight, 0});
            n = here.from;
        }
        std::reverse(r.path.begin(), r.path.end());
        return kept(r, cutoff);
    }
    static Result kept(const Result& r, double cutoff) { return r.found && r.distance <= cutoff ? r : Result{}; }
};

GrooveNetwork::GrooveNetwork(std::shared_ptr<const GrooveEdge> edge, std::vector<std::pair<Vec, Vec>> barriers,
                             std::vector<std::vector<Piece>> conductors, double limit, bool one_target)
    : impl_(std::make_unique<Impl>()) {
    Impl& m = *impl_;
    m.edge = std::move(edge);
    m.barriers = std::move(barriers);
    m.conductors = std::move(conductors);
    m.limit = limit;
    m.one_target = one_target;
    Box all;
    for (const auto& [a, b] : m.barriers) {
        all.add(a);
        all.add(b);
    }
    m.barrier_grid = LineGrid(all, m.barriers.size());
    for (std::size_t i = 0; i < m.barriers.size(); ++i) m.barrier_grid.add_line(static_cast<std::uint32_t>(i), m.barriers[i].first, m.barriers[i].second);
    for (const auto& c : m.conductors) m.copper.push_back(copper_of(c));
    m.copper_grid.resize(m.conductors.size());
    for (const auto& c : m.copper)
        for (const Copper& k : c)
            if (k.kind == Copper::Kind::Arc)
                for (const Wall& w : m.edge->impl().walls)
                    if (w.kind != Wall::Kind::Point && in_reach(k.at, k.r + k.arc->width / 2, w.at, w.r, limit)) {
                        ++m.unreached;
                        break;
                    }
}
GrooveNetwork::~GrooveNetwork() = default;

Result GrooveNetwork::shortest(std::size_t a, std::size_t b, double target) {
    Impl& m = *impl_;
    if (a >= m.copper.size() || b >= m.copper.size() || a == b || m.copper[a].empty() || m.copper[b].empty() || !(target > 0)) return {};
    Result r = m.solve(a, b, target, 0);
    if (!m.edge->impl().two) return r;
    Result other = m.solve(a, b, target, 1);
    if (r.found == other.found && !(std::abs(r.distance - other.distance) > 1)) return r;
    ++m.unsettled;
    return other.distance < r.distance ? other : r;
}

std::size_t GrooveNetwork::unreached() const { return impl_->unreached; }
std::size_t GrooveNetwork::unsettled() const { return impl_->unsettled; }

}  // namespace hd::creep::kicad
