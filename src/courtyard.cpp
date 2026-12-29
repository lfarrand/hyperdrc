// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "courtyard.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <set>
#include <tuple>
#include <utility>

#include "core_shape.hpp"
#include "hd/polyset.hpp"
#include "kicad_collide.hpp"
#include "kicad_creep.hpp"

namespace hd {

using kicad_int::P;

namespace {

using std::int64_t;

P to_p(Vec v) { return {std::llround(v.x), std::llround(v.y)}; }
Vec to_v(P p) { return {static_cast<double>(p.x), static_cast<double>(p.y)}; }

P operator-(P a, P b) { return {a.x - b.x, a.y - b.y}; }
int64_t cross_of(P a, P b) { return a.x * b.y - a.y * b.x; }
int64_t square(P v) { return v.x * v.x + v.y * v.y; }

// LexicographicalCompare(a, b) < 0.
bool before(P a, P b) { return a.x != b.x ? a.x < b.x : a.y < b.y; }

// EDA_ANGLE::Cos and ::Sin: exact at multiples of 45 degrees.
double cos_deg(double a) {
    a = std::fmod(a, 360.0);
    if (a < 0) a += 360;
    if (a == 0) return 1;
    if (a == 90 || a == 270) return 0;
    if (a == 180) return -1;
    if (a == 45 || a == 315) return std::numbers::sqrt2 / 2;
    if (a == 135 || a == 225) return -std::numbers::sqrt2 / 2;
    return std::cos(a * std::numbers::pi / 180);
}

double sin_deg(double a) { return cos_deg(a - 90); }

// The limits that keep the integer arithmetic within 64 bits, with kMaxCoordinate: the size of
// one courtyard (1 m), and the largest clearance measured in integers (100 mm).
constexpr int64_t kMaxExtent = 1'000'000'000;
constexpr int64_t kMaxIntegerLimit = 100'000'000;
constexpr int64_t kMaxLimit = 3'000'000'000;  // its square still fits

// ---- from graphics to contours (convert_shape_list_to_polygon.cpp) ----

struct Shape {
    enum class Kind : std::uint8_t { Line, Arc, Closed } kind = Kind::Line;
    int64_t half_width = -1;  // nonnegative for a line with an exact gap marker
    P start, end, mid;     // as KiCad keeps them (an arc runs by increasing angle)
    std::vector<P> pts;    // Closed: its contour
};

void append(std::vector<P>& out, P p) {
    if (out.empty() || !(out.back() == p)) out.push_back(p);
}

std::vector<Shape> shapes_of(const std::vector<FpGraphic>& graphics) {
    std::vector<Shape> out;
    for (const FpGraphic& g : graphics) {
        Shape s;
        s.half_width = courtyard_marker_line(g) ? std::llround(g.width) / 2 : -1;
        if (g.kind == "fp_rect" || g.kind == "fp_poly") {
            if (g.pts.empty()) continue;
            s.kind = Shape::Kind::Closed;
            for (Vec v : g.pts) append(s.pts, to_p(v));
            // An end of a line can meet a rectangle's corner. KiCad then takes the rectangle
            // into the chain of lines, where it adds nothing. A polygon has its ends at 0, 0.
            s.start = to_p(g.a);
            s.end = to_p(g.b);
        } else if (g.kind == "fp_circle") {
            s.kind = Shape::Kind::Closed;
            const P c = to_p(g.geom.c);
            const int64_t r = std::max<int64_t>(1, std::llround(g.geom.r));
            s.pts = arc_polyline({c.x + r, c.y}, {c.x - r, c.y}, {c.x + r, c.y}, kCourtyardShrink);
            s.start = c;
            s.end = g.mid ? to_p(*g.mid) : s.pts.front();
        } else if (g.kind == "fp_arc" && (g.curved || g.mid)) {
            s.kind = Shape::Kind::Arc;
            s.start = to_p(g.a);
            s.end = to_p(g.b);
            const double half = g.geom.a0 + g.geom.sweep / 2;
            s.mid = to_p(g.mid ? *g.mid : g.geom.c + Vec{std::cos(half), std::sin(half)} * g.geom.r);
            if (cross_of(s.mid - s.start, s.end - s.mid) < 0) std::swap(s.start, s.end);
        } else {
            s.start = to_p(g.a);
            s.end = to_p(g.b);
        }
        if (s.pts.size() > 1 && s.pts.front() == s.pts.back()) s.pts.pop_back();
        out.push_back(std::move(s));
    }
    return out;
}

bool in_range(const FpGraphic& g) {
    auto ok = [](Vec v) { return std::abs(v.x) < kMaxCoordinate && std::abs(v.y) < kMaxCoordinate; };
    if (g.kind == "fp_circle") return ok(g.geom.c) && g.geom.r < static_cast<double>(kMaxExtent) && (!g.mid || ok(*g.mid));
    return ok(g.a) && ok(g.b) && (!g.mid || ok(*g.mid)) && std::all_of(g.pts.begin(), g.pts.end(), ok);
}

bool close_enough(P a, P b) { return square(a - b) <= int64_t{kCourtyardChain} * kCourtyardChain; }
bool closer_to_first(P ref, P first, P second) { return square(ref - first) < square(ref - second); }

// The ends of all shapes, to find those near a point.
class Ends {
public:
    explicit Ends(const std::vector<Shape>& shapes) {
        for (std::size_t i = 0; i < shapes.size(); ++i) {
            ends_.push_back({shapes[i].start, 2 * i});
            ends_.push_back({shapes[i].end, 2 * i + 1});
        }
        std::sort(ends_.begin(), ends_.end(), [](const End& a, const End& b) { return a.p.x != b.p.x ? a.p.x < b.p.x : a.index < b.index; });
    }

    // findNeighbours: the nearest shape not used yet with an end near p, or -1. `consumed`
    // tells if a shape already used has an end there.
    int nearest(P p, std::size_t self, const std::vector<char>& used, bool& consumed) const {
        std::pair<int64_t, std::size_t> best{int64_t{kCourtyardChain} * kCourtyardChain, 0};  // strictly nearer than this
        int found = -1;
        consumed = false;
        for (auto it = std::lower_bound(ends_.begin(), ends_.end(), p.x - kCourtyardChain, [](const End& e, int64_t x) { return e.p.x < x; });
             it != ends_.end() && it->p.x <= p.x + kCourtyardChain; ++it) {
            const std::size_t shape = it->index / 2;
            if (shape == self || std::abs(it->p.y - p.y) > kCourtyardChain) continue;
            const std::pair<int64_t, std::size_t> d{square(it->p - p), it->index};
            if (used[shape]) {
                consumed |= d.first < int64_t{kCourtyardChain} * kCourtyardChain;
            } else if (d < best) {
                best = d;
                found = static_cast<int>(shape);
            }
        }
        return found;
    }

private:
    struct End {
        P p;
        std::size_t index;  // 2 * shape, + 1 for its end
    };
    std::vector<End> ends_;
};

// The eight ends nearest a point, in the order KiCad gets them. Ends at the same distance are
// common, and which of them comes first decides which gaps KiCad lists. That order follows
// from the tree KiCad searches (nanoflann's KDTreeSingleIndexAdaptor: ten points to a leaf).
// The tree and the search are thus the same here. nanoflann: BSD licence, copyright
// 2008-2009 Marius Muja and David G. Lowe, 2011-2025 Jose Luis Blanco.
class EndTree {
public:
    explicit EndTree(const std::vector<Shape>& shapes) {
        for (const Shape& s : shapes)
            for (P p : {s.start, s.end}) pts_.push_back({static_cast<double>(p.x), static_cast<double>(p.y)});
        order_.resize(pts_.size());
        std::iota(order_.begin(), order_.end(), std::size_t{0});
        Box box{pts_[0], pts_[0]};
        for (const Point& p : pts_) box.take(p);
        divide(0, pts_.size(), box);
    }

    // Shape numbers, nearest first. p is an end of a shape, so it is in the tree's box.
    std::vector<std::size_t> nearest(P p) const {
        Search s{{static_cast<double>(p.x), static_cast<double>(p.y)}, {0, 0}, {}};
        search(s, 0, 0);
        std::vector<std::size_t> out;
        for (const auto& [distance, index] : s.found) out.push_back(index / 2);
        return out;
    }

private:
    using Point = std::array<double, 2>;
    static constexpr std::size_t kLeaf = 10, kWanted = 8;
    struct Box {
        Point low, high;
        void take(const Point& p) {
            for (std::size_t d = 0; d < 2; ++d) {
                low[d] = std::min(low[d], p[d]);
                high[d] = std::max(high[d], p[d]);
            }
        }
    };
    struct Node {
        std::size_t left = 0, right = 0;    // a leaf: its range of order_
        std::size_t child[2] = {0, 0};      // 0: a leaf
        std::size_t axis = 0;
        double low = 0, high = 0;           // where the children end and begin along the axis
    };
    struct Search {
        Point at, away;
        std::vector<std::pair<double, std::size_t>> found;
        double worst() const { return found.size() < kWanted ? std::numeric_limits<double>::max() : found.back().first; }
    };

    // divideTree. `box` comes in as the area to split and goes out as the box of the points.
    std::size_t divide(std::size_t left, std::size_t right, Box& box) {
        const std::size_t id = nodes_.size();
        nodes_.push_back({});
        nodes_[id].left = left;
        nodes_[id].right = right;
        if (right - left <= kLeaf) {
            box = {pts_[order_[left]], pts_[order_[left]]};
            for (std::size_t i = left; i < right; ++i) box.take(pts_[order_[i]]);
            return id;
        }
        std::size_t axis = 0;
        double cut = 0;
        const std::size_t middle = split(left, right, box, axis, cut);
        Box low = box, high = box;
        low.high[axis] = high.low[axis] = cut;
        const std::size_t a = divide(left, middle, low), b = divide(middle, right, high);
        Node& n = nodes_[id];
        n.child[0] = a;
        n.child[1] = b;
        n.axis = axis;
        n.low = low.high[axis];
        n.high = high.low[axis];
        box = low;
        box.take(high.low);
        box.take(high.high);
        return id;
    }

    // middleSplit_: the axis and place of the cut. Returns where the second child starts.
    std::size_t split(std::size_t left, std::size_t right, const Box& box, std::size_t& axis, double& cut) {
        const double span = std::max(box.high[0] - box.low[0], box.high[1] - box.low[1]);
        double spread = -1, low = 0, high = 0;
        for (std::size_t d = 0; d < 2; ++d) {
            if (box.high[d] - box.low[d] < (1 - 0.00001) * span) continue;
            double lo = pts_[order_[left]][d], hi = lo;
            for (std::size_t i = left; i < right; ++i) {
                lo = std::min(lo, pts_[order_[i]][d]);
                hi = std::max(hi, pts_[order_[i]][d]);
            }
            if (hi - lo <= spread) continue;
            axis = d;
            spread = hi - lo;
            low = lo;
            high = hi;
        }
        cut = std::clamp((box.low[axis] + box.high[axis]) / 2, low, high);
        // planeSplit: those below the cut, those on it, those above it.
        const std::size_t below = part(left, left, right, [&](double v) { return v < cut; }, axis);
        const std::size_t upto = part(left, below, right, [&](double v) { return v <= cut; }, axis);
        const std::size_t half = left + (right - left) / 2;
        return below > half ? below : upto < half ? upto : half;
    }

    // Swaps the points from `from` until all that are `first` come first. Returns their end. As in
    // nanoflann, the search from the right stops at the first point of the whole range.
    template <class First>
    std::size_t part(std::size_t begin, std::size_t from, std::size_t end, First first, std::size_t axis) {
        std::size_t l = from, r = end - 1;
        for (;;) {
            while (l <= r && first(pts_[order_[l]][axis])) ++l;
            while (r > begin && l <= r && !first(pts_[order_[r]][axis])) --r;
            if (l > r || r == begin) return l;
            std::swap(order_[l], order_[r]);
            ++l;
            --r;
        }
    }

    // searchLevel. `least`: no point of the node is nearer than this (squared).
    void search(Search& s, std::size_t id, double least) const {
        const Node& n = nodes_[id];
        if (n.child[0] == 0) {
            const double worst = s.worst();
            for (std::size_t i = n.left; i < n.right; ++i) {
                const Point& p = pts_[order_[i]];
                const double dx = s.at[0] - p[0], dy = s.at[1] - p[1], d = dx * dx + dy * dy;
                if (d >= worst) continue;
                // After those at the same distance.
                const auto at = std::upper_bound(s.found.begin(), s.found.end(), d, [](double v, const auto& f) { return v < f.first; });
                s.found.insert(at, {d, order_[i]});
                if (s.found.size() > kWanted) s.found.pop_back();
            }
            return;
        }
        const double v = s.at[n.axis];
        const bool low_first = (v - n.low) + (v - n.high) < 0;
        const double far = v - (low_first ? n.high : n.low), cut = far * far;
        search(s, n.child[low_first ? 0 : 1], least);
        const double before = s.away[n.axis];
        least = least + cut - before;
        s.away[n.axis] = cut;
        if (least <= s.worst()) search(s, n.child[low_first ? 1 : 0], least);
        s.away[n.axis] = before;
    }

    std::vector<Point> pts_;
    std::vector<std::size_t> order_;  // the points by leaf: 2 * shape, + 1 for its end
    std::vector<Node> nodes_;
};

// report_gap: KiCad's messages for the two ends of an open chain, one for each pair of shapes.
class Gaps {
public:
    explicit Gaps(const std::vector<Shape>& shapes) : shapes_(shapes) {}

    void report(P at, std::vector<CourtyardMessage>& out) {
        if (!tree_) tree_.emplace(shapes_);
        const std::vector<std::size_t> near = tree_->nearest(at);
        const std::size_t a = near[0];
        const auto other = std::find_if(near.begin(), near.end(), [&](std::size_t i) { return i != a; });
        const std::size_t b = other == near.end() ? a : *other;  // a shape alone pairs with itself
        if (!listed_.insert(std::minmax(a, b)).second) return;
        const bool lone = a == b && shapes_[a].half_width < 0;
        out.push_back({CourtyardFault::Open, lone ? at : middle(shapes_[a], shapes_[b])});
    }

private:
    static std::vector<P> path(const Shape& s) {
        if (s.kind == Shape::Kind::Arc) return arc_polyline(s.start, s.mid, s.end, kCourtyardShrink);
        if (s.kind == Shape::Kind::Line) return {s.start, s.end};
        std::vector<P> ring = s.pts;
        ring.push_back(ring.front());
        return ring;
    }

    // The middle of the gap between two shapes.
    static P middle(const Shape& a, const Shape& b) {
        // report_gap calls SHAPE::NearestPoints even for a lone line.
        // Move the second point towards the already adjusted first point.
        if (a.half_width >= 0 && b.half_width >= 0) {
            P x = kicad_int::nearest_point(a.start, a.end, b.start, b.end);
            P y = kicad_int::nearest_point(b.start, b.end, x);
            x = x - kicad_int::resize(x - y, a.half_width);
            y = y - kicad_int::resize(y - x, b.half_width);
            return to_p((to_v(x) + to_v(y)) * 0.5);
        }
        const std::vector<P> p = path(a), q = path(b);
        Vec at = to_v(p[0]);
        double best = std::numeric_limits<double>::max();
        for (std::size_t i = 0; i + 1 < p.size(); ++i)
            for (std::size_t j = 0; j + 1 < q.size(); ++j) {
                const auto c = closest_segments(to_v(p[i]), to_v(p[i + 1]), to_v(q[j]), to_v(q[j + 1]));
                if (c.dist >= best) continue;
                best = c.dist;
                at = (c.pa + c.pb) * 0.5;
            }
        return to_p(at);
    }

    const std::vector<Shape>& shapes_;
    std::optional<EndTree> tree_;  // made when there is a gap
    std::set<std::pair<std::size_t, std::size_t>> listed_;
};

// processShapeSegment: the shape's points after `prev`, which moves to its far end.
void append_shape(std::vector<P>& contour, P& prev, const Shape& s) {
    if (s.kind == Shape::Kind::Line) {
        prev = closer_to_first(prev, s.start, s.end) ? s.end : s.start;
        append(contour, prev);
    } else if (s.kind == Shape::Kind::Arc) {
        if (!close_enough(prev, s.start) && !close_enough(prev, s.end)) return;
        const P end = closer_to_first(prev, s.end, s.start) ? s.start : s.end;
        for (P p : arc_polyline(prev, s.mid, end, kCourtyardShrink)) append(contour, p);
        prev = end;
    }
}

// The chain of open shapes from shapes[seed], as a contour; false when its ends do not meet.
bool chain_from(const std::vector<Shape>& shapes, std::size_t seed, const Ends& ends, std::vector<char>& used, std::vector<P>& contour,
                std::vector<CourtyardMessage>& messages) {
    std::vector<std::size_t> forward{seed}, backward;
    P front = shapes[seed].start, back = shapes[seed].end;
    // To the end of the chain. `other` is the chain's other end.
    auto extend = [&](std::vector<std::size_t>& chain, P from, P other) {
        P prev = from;
        std::size_t last = seed;
        bool consumed = false;
        for (int next; (next = ends.nearest(prev, last, used, consumed)) >= 0;) {
            last = static_cast<std::size_t>(next);
            used[last] = 1;
            chain.push_back(last);
            prev = closer_to_first(prev, shapes[last].start, shapes[last].end) ? shapes[last].end : shapes[last].start;
        }
        // The chain stops at a shape that is in a chain already.
        const bool closed = forward.size() + backward.size() > 1 && close_enough(prev, other);
        if (!closed && consumed) messages.push_back({CourtyardFault::Crossing, prev});
        return prev;
    };
    back = extend(forward, back, front);
    if (forward.size() == 1 || !close_enough(back, front)) extend(backward, front, back);
    std::vector<std::size_t> chain(backward.rbegin(), backward.rend());
    chain.insert(chain.end(), forward.begin(), forward.end());

    const Shape& first = shapes[chain.front()];
    P start = first.start;
    if (chain.size() > 1) {  // free_end: the end that does not join the second shape
        const Shape& second = shapes[chain[1]];
        auto gap = [&](P p) { return std::min(square(p - second.start), square(p - second.end)); };
        start = gap(first.start) <= gap(first.end) ? first.end : first.start;
    }
    contour.push_back(start);
    P prev = start;
    for (std::size_t i : chain) append_shape(contour, prev, shapes[i]);
    if (!close_enough(contour.front(), contour.back())) return false;
    if (contour.size() > 2 && !(contour.front() == contour.back())) contour.back() = contour.front();
    if (contour.size() > 1 && contour.front() == contour.back()) contour.pop_back();
    return true;
}

// SHAPE_LINE_CHAIN_BASE::PointInside.
bool point_inside(const auto& c, P p) {
    if (c.size() < 3) return false;
    bool inside = false;
    for (std::size_t i = 0; i < c.size(); ++i) {
        const P a = c[i], b = c[i + 1 < c.size() ? i + 1 : 0];
        if ((a.y >= p.y) == (b.y >= p.y)) continue;
        if (p.x - a.x < kicad_int::rescale(b.x - a.x, p.y - a.y, b.y - a.y)) inside = !inside;
    }
    return inside;
}

std::vector<Vec> ring_of(const std::vector<P>& pts) {
    std::vector<Vec> out;
    out.reserve(pts.size());
    for (P p : pts) out.push_back(to_v(p));
    return out;
}

// SEG::Intersect with aIgnoreEndpoints: where two segments meet, other than at an end of both.
std::optional<P> meet_inside(P a, P b, P c, P d) {
    if (!kicad_int::intersects(a, b, c, d)) return std::nullopt;
    const P dir1 = b - a, dir2 = d - c, offset = c - a;
    const int64_t det = cross_of(dir2, dir1);
    if (det != 0) {
        const int64_t p1 = cross_of(dir1, offset), p2 = cross_of(dir2, offset);
        if ((p1 == 0 || p1 == det) && (p2 == 0 || p2 == det)) return std::nullopt;
        return P{c.x + kicad_int::rescale(p1, dir2.x, det), c.y + kicad_int::rescale(p1, dir2.y, det)};
    }
    const bool x = std::abs(dir1.x) >= std::abs(dir1.y);
    const auto [min1, max1] = std::minmax({x ? a.x : a.y, x ? b.x : b.y});
    const auto [min2, max2] = std::minmax({x ? c.x : c.y, x ? d.x : d.y});
    const int64_t from = std::max(min1, min2), to = std::min(max1, max2);
    if (from == to && (from == min1 || from == max1) && (from == min2 || from == max2)) return std::nullopt;
    for (P p : {a, b, c, d})  // the overlap starts at one of the ends
        if ((x ? p.x : p.y) == from) return p;
    return a;
}

// The largest value in a range of an array.
class RangeMax {
public:
    explicit RangeMax(std::vector<int64_t> v) {
        rows_.push_back(std::move(v));
        for (std::size_t w = 1; 2 * w <= rows_[0].size(); w *= 2) {
            const std::vector<int64_t>& below = rows_.back();
            std::vector<int64_t> row(below.size() - w);
            for (std::size_t i = 0; i < row.size(); ++i) row[i] = std::max(below[i], below[i + w]);
            rows_.push_back(std::move(row));
        }
    }
    int64_t operator()(std::size_t from, std::size_t to) const {  // both included
        const std::size_t k = static_cast<std::size_t>(std::bit_width(to - from + 1)) - 1;
        return std::max(rows_[k][from], rows_[k][to + 1 - (std::size_t{1} << k)]);
    }

private:
    std::vector<std::vector<int64_t>> rows_;
};

// checkSelfIntersections: each place where two edges of the outlines and holes meet, other than at
// an end of both. KiCad sorts the edges and compares each with those after it, but stops at the
// first that starts farther from the board's origin than the edge ends (VECTOR2's operator>
// compares lengths). Thus KiCad does not find every intersection, and neither does this.
std::vector<P> self_intersections(const std::vector<CourtyardContour>& contours) {
    std::vector<P> out;
    struct Edge {
        P a, b;
    };
    std::vector<Edge> edges;
    for (const CourtyardContour& c : contours)
        for (std::size_t i = 0; i < c.pts.size(); ++i) {
            Edge e{c.pts[i], c.pts[i + 1 < c.pts.size() ? i + 1 : 0]};
            if (before(e.b, e.a)) std::swap(e.a, e.b);
            edges.push_back(e);
        }
    std::sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) { return a.a == b.a ? before(a.b, b.b) : before(a.a, b.a); });
    std::vector<std::vector<Vec>> rings;
    rings.reserve(edges.size());
    for (const Edge& e : edges) rings.push_back({to_v(e.a), to_v(e.b)});
    const Polygon all(std::move(rings));  // edges 2i and 2i + 1 are edge i, in both directions
    std::optional<RangeMax> start_length;
    std::vector<std::uint32_t> near;
    for (std::size_t i = 0; i < edges.size(); ++i) {
        const Edge& e = edges[i];
        all.edges_near(segment_box(to_v(e.a), to_v(e.b), 0), near);
        for (std::uint32_t k : near) {
            const std::size_t j = k / 2;
            if (k % 2 || j <= i) continue;
            const Edge& f = edges[j];
            const std::optional<P> at = e.a == f.a && e.b == f.b ? e.a : meet_inside(e.a, e.b, f.a, f.b);
            if (!at) continue;
            if (!start_length) {
                std::vector<int64_t> v;
                for (const Edge& g : edges) v.push_back(square(g.a));
                start_length.emplace(std::move(v));
            }
            if ((*start_length)(i + 1, j) > square(e.b)) continue;
            out.push_back(*at);
            if (out.size() == kMaxCrossings) return out;
        }
    }
    return out;
}

bool contours_meet(const std::vector<P>& a, const Polygon& b) {
    std::vector<std::uint32_t> near;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const P p = a[i], q = a[i + 1 < a.size() ? i + 1 : 0];
        b.edges_near(segment_box(to_v(p), to_v(q), 0), near);
        for (std::uint32_t e : near)
            if (kicad_int::intersects(p, q, to_p(b.edge_a(e)), to_p(b.edge_b(e)))) return true;
    }
    return false;
}

// ---- the shrunk area (Clipper2's ClipperOffset, for a polygon and miter joins) ----

double area_of(const std::vector<P>& c) {
    double sum = 0;
    for (std::size_t i = 0; i < c.size(); ++i) {
        const P a = c[i], b = c[i + 1 < c.size() ? i + 1 : 0];
        sum += static_cast<double>(a.x + b.x) * static_cast<double>(b.y - a.y);
    }
    return sum / 2;
}

double dot_of(Vec a, Vec b) { return a.x * b.x + a.y * b.y; }

Vec rounded(Vec v) { return {std::nearbyint(v.x), std::nearbyint(v.y)}; }

// The intersection of the lines a-b and c-d, held between a and b (GetLineIntersectPt).
Vec line_intersection(Vec a, Vec b, Vec c, Vec d, Vec parallel) {
    const Vec d1 = b - a, d2 = d - c;
    const double det = d1.y * d2.x - d2.y * d1.x;
    if (det == 0) return parallel;
    const double t = ((a.x - c.x) * d2.y - (a.y - c.y) * d2.x) / det;
    if (t <= 0) return a;
    if (t >= 1) return b;
    return a + d1 * t;
}

// One closed path moved by `delta` along its normals. The result crosses itself; the moved area
// is where its winding number is over 0.
std::vector<Vec> offset_path(const std::vector<P>& pts, double delta) {
    std::vector<Vec> path = ring_of(pts), norm, out;
    while (path.size() > 1 && path.back().x == path.front().x && path.back().y == path.front().y) path.pop_back();
    const std::size_t n = path.size();
    if (n < 2) return path;
    for (std::size_t i = 0; i < n; ++i) {
        const Vec d = path[i + 1 < n ? i + 1 : 0] - path[i];
        const double inv = 1.0 / std::sqrt(d.x * d.x + d.y * d.y);
        norm.push_back({d.y * inv, -d.x * inv});
    }
    constexpr double kMiterLimit = 2.0 / (2.0 * 2.0);
    for (std::size_t j = 0, k = n - 1; j < n; k = j, ++j) {
        const Vec nj = norm[j], nk = norm[k], p = path[j];
        const double sin_a = std::clamp(nj.y * nk.x - nk.y * nj.x, -1.0, 1.0);
        const double cos_a = dot_of(nj, nk);
        if (cos_a > -0.999 && sin_a * delta < 0) {
            out.push_back(rounded(p + nk * delta));
            out.push_back(p);
            out.push_back(rounded(p + nj * delta));
        } else if (cos_a > kMiterLimit - 1) {
            out.push_back(rounded(p + (nk + nj) * (delta / (cos_a + 1))));
        } else {  // DoSquare: the corner cut off at the distance delta
            Vec v = Vec{-nk.y, nk.x} + Vec{nj.y, -nj.x};
            const double h = std::sqrt(v.x * v.x + v.y * v.y);
            v = h < 1e-12 ? Vec{0, 0} : v * (1 / h);
            const Vec q = p + v * std::abs(delta);
            const Vec p1 = q + Vec{v.y, -v.x} * delta, p2 = q + Vec{-v.y, v.x} * delta;
            const Vec x = line_intersection(p1, p2, path[k] + nk * delta, p + nk * delta, q);
            out.push_back(rounded(x));
            out.push_back(rounded(q + (q - x)));
        }
    }
    return out;
}

// The rings of all contours moved by the shrink, as ClipperOffset moves them: each outline and its
// holes are a group. A group shrinks when its lowest contour goes round the right way. Clipper2
// skips contours with no area here (a bow tie with equal halves, a line there and back), and a
// group with no other grows, with all groups after it. A fault has mostly been found by then, but
// KiCad's search for crossings does not find all of them.
std::vector<std::vector<Vec>> shrunk_rings(const std::vector<CourtyardContour>& contours, const std::vector<std::vector<P>>& pts) {
    std::vector<std::vector<Vec>> out;
    double delta = -kCourtyardShrink;
    bool first_reversed = false;
    for (std::size_t from = 0, to; from < contours.size(); from = to) {
        for (to = from + 1; to < contours.size() && contours[to].hole;) ++to;
        std::optional<P> lowest;
        bool reversed = false;
        for (std::size_t i = from; i < to; ++i) {
            const double area = area_of(pts[i]);
            if (area == 0) continue;
            const P low = *std::min_element(pts[i].begin(), pts[i].end(), [](P a, P b) { return a.y != b.y ? a.y > b.y : a.x < b.x; });
            if (lowest && (low.y < lowest->y || (low.y == lowest->y && low.x >= lowest->x))) continue;
            lowest = low;
            reversed = area < 0;
        }
        if (!lowest) delta = std::abs(delta);
        if (from == 0) first_reversed = reversed;
        for (std::size_t i = from; i < to; ++i) out.push_back(offset_path(pts[i], reversed ? -delta : delta));
    }
    if (first_reversed)  // the union is then of what goes round the other way
        for (auto& ring : out) std::reverse(ring.begin(), ring.end());
    return out;
}

// How often the rings go around p (counter-clockwise in the plane's own sense).
int winding(const Polygon& rings, Vec p, std::vector<std::uint32_t>& near) {
    const BBox& b = rings.box();
    if (p.x > b.maxx || p.y < b.miny || p.y > b.maxy) return 0;
    rings.edges_near({p.x, p.y, b.maxx, p.y}, near);
    int n = 0;
    for (std::uint32_t e : near) {
        const Vec a = rings.edge_a(e), c = rings.edge_b(e);
        if ((a.y <= p.y) == (c.y <= p.y)) continue;
        const double side = cross(c - a, p - a);
        if (a.y <= p.y ? side > 0 : side < 0) n += a.y <= p.y ? 1 : -1;
    }
    return n;
}

// Clipper2's fill rules: Positive after an offset, NonZero for outlines as drawn.
bool filled(const Polygon& rings, bool as_drawn, Vec p, std::vector<std::uint32_t>& near) {
    const int n = winding(rings, p, near);
    return as_drawn ? n != 0 : n > 0;
}

// The pieces of the rings' edges with the filled area on one side only: the left (x to y).
std::vector<std::pair<P, P>> boundary_of(const Polygon& rings, bool as_drawn) {
    struct Cut {
        double t;
        P p;
    };
    const std::size_t n = rings.edge_count();
    std::vector<std::vector<Cut>> cuts(n);
    std::vector<P> from(n), to(n);
    for (std::size_t i = 0; i < n; ++i) {
        from[i] = to_p(rings.edge_a(i));
        to[i] = to_p(rings.edge_b(i));
        cuts[i] = {{0, from[i]}, {1, to[i]}};
    }
    // Where p is along edge i (0 to 1), for a p on its line.
    auto along = [&](std::size_t i, P p) {
        const Vec d = to_v(to[i] - from[i]);
        return dot_of(to_v(p - from[i]), d) / dot_of(d, d);
    };
    std::vector<std::uint32_t> near;
    for (std::size_t i = 0; i < n; ++i) {
        if (from[i] == to[i]) continue;
        rings.edges_near(segment_box(rings.edge_a(i), rings.edge_b(i), 0), near);
        for (std::uint32_t j : near) {
            if (j <= i || from[j] == to[j] || !kicad_int::intersects(from[i], to[i], from[j], to[j])) continue;
            const P di = to[i] - from[i], dj = to[j] - from[j], offset = from[j] - from[i];
            const int64_t det = cross_of(di, dj);
            if (det == 0) {  // on one line: each is cut at the other's ends
                for (P p : {from[j], to[j]})
                    if (const double t = along(i, p); t > 0 && t < 1) cuts[i].push_back({t, p});
                for (P p : {from[i], to[i]})
                    if (const double t = along(j, p); t > 0 && t < 1) cuts[j].push_back({t, p});
                continue;
            }
            const int64_t ni = cross_of(offset, dj), nj = cross_of(offset, di);
            const double ti = static_cast<double>(ni) / static_cast<double>(det), tj = static_cast<double>(nj) / static_cast<double>(det);
            P p;
            if (ni == 0) p = from[i];
            else if (ni == det) p = to[i];
            else if (nj == 0) p = from[j];
            else if (nj == det) p = to[j];
            else {  // Clipper2 cuts the fraction off
                const Vec x = to_v(from[i]) + to_v(di) * ti;
                p = {static_cast<int64_t>(x.x), static_cast<int64_t>(x.y)};
            }
            cuts[i].push_back({ti, p});
            cuts[j].push_back({tj, p});
        }
    }
    std::vector<std::pair<P, P>> out;
    for (std::size_t i = 0; i < n; ++i) {
        if (from[i] == to[i]) continue;
        std::sort(cuts[i].begin(), cuts[i].end(), [](const Cut& a, const Cut& b) { return a.t < b.t; });
        const Vec a = to_v(from[i]), d = to_v(to[i] - from[i]);
        const Vec unit = Vec{-d.y, d.x} * (1.0 / length(d));
        for (std::size_t k = 0; k + 1 < cuts[i].size(); ++k) {
            const Cut &c0 = cuts[i][k], &c1 = cuts[i][k + 1];
            if (c0.p == c1.p) continue;
            const Vec m = a + d * ((c0.t + c1.t) / 2);
            // Step less than the distance from m to any other edge so a thin self-intersecting
            // notch at a concave corner or tangent arc join is sampled inside the notch.
            double clearance = 0.25;
            rings.edges_near(segment_box(m, m, 0.5), near);
            for (std::uint32_t e : near) {
                const double dist = closest_point_segment(m, rings.edge_a(e), rings.edge_b(e)).dist;
                if (dist > 1e-6) clearance = std::min(clearance, dist * 0.25);
            }
            const Vec normal = unit * std::max(clearance, 1e-5);
            const bool left = filled(rings, as_drawn, m + normal, near);
            if (left == filled(rings, as_drawn, m - normal, near)) continue;
            if (left) out.push_back({c0.p, c1.p});
            else out.push_back({c1.p, c0.p});
        }
    }
    return out;
}

// A point of each connected group of pieces.
std::vector<Vec> part_samples(const std::vector<std::pair<P, P>>& pieces) {
    std::map<std::pair<int64_t, int64_t>, std::size_t> ids;
    std::vector<std::size_t> parent;
    std::vector<P> points;
    auto id = [&](P p) {
        auto [it, added] = ids.try_emplace({p.x, p.y}, parent.size());
        if (added) {
            parent.push_back(parent.size());
            points.push_back(p);
        }
        return it->second;
    };
    auto root = [&](std::size_t i) {
        while (parent[i] != i) i = parent[i] = parent[parent[i]];
        return i;
    };
    for (const auto& [a, b] : pieces) {
        const std::size_t ra = root(id(a)), rb = root(id(b));
        parent[std::max(ra, rb)] = std::min(ra, rb);
    }
    std::vector<Vec> out;
    for (std::size_t i = 0; i < parent.size(); ++i)
        if (parent[i] == i) out.push_back(to_v(points[i]));
    return out;
}

// ---- KiCad's triangles (VERTEX_SET, POLYGON_TRIANGULATION) ----

// A corner this near the one before it is left out, and a triangle with a side whose square is
// under kSmallSide (nm).
constexpr int64_t kNearCorner = 50, kSmallSide = 1000;
// Twice kNearCorner is as far as the triangles can be from the outline, with room for rounding.
constexpr double kTriangleError = 2 * kNearCorner;
// More than a corner moves when Clipper2 rounds it (nm).
constexpr double kRounding = 2;

// Are two corners of the boundary, not at the same place, so near that KiCad can leave one out?
bool has_near_corners(const std::vector<std::pair<P, P>>& pieces) {
    auto column = [](P p) { return p.x >= 0 ? p.x / kNearCorner : -((kNearCorner - 1 - p.x) / kNearCorner); };
    std::vector<std::pair<int64_t, P>> points;
    points.reserve(pieces.size());
    for (const auto& piece : pieces) points.push_back({column(piece.first), piece.first});  // each corner starts a piece
    auto less = [](const std::pair<int64_t, P>& a, const std::pair<int64_t, P>& b) {
        return std::tie(a.first, a.second.y, a.second.x) < std::tie(b.first, b.second.y, b.second.x);
    };
    std::sort(points.begin(), points.end(), less);
    points.erase(std::unique(points.begin(), points.end()), points.end());
    constexpr int64_t kLowest = std::numeric_limits<int64_t>::min();
    for (const auto& [c, p] : points)
        for (int64_t other : {c, c + 1})
            for (auto it = std::lower_bound(points.begin(), points.end(), std::pair{other, P{kLowest, p.y - kNearCorner}}, less);
                 it != points.end() && it->first == other && it->second.y <= p.y + kNearCorner; ++it)
                if (!(it->second == p) && square(it->second - p) <= kNearCorner * kNearCorner) return true;
    return false;
}

// The closed rings the pieces make, or nothing when they do not close. `touching` tells if a
// corner is there more than once.
std::vector<std::vector<P>> rings_of(std::vector<std::pair<P, P>> pieces, bool& touching) {
    std::multimap<std::pair<int64_t, int64_t>, P> next;
    auto key = [](P p) { return std::pair{p.x, p.y}; };
    auto order = [&](const std::pair<P, P>& a, const std::pair<P, P>& b) {
        return std::pair{key(a.first), key(a.second)} < std::pair{key(b.first), key(b.second)};
    };
    std::sort(pieces.begin(), pieces.end(), order);
    pieces.erase(std::unique(pieces.begin(), pieces.end()), pieces.end());
    touching = false;
    for (const auto& [a, b] : pieces) {
        touching |= next.count(key(a)) > 0;
        next.insert({key(a), b});
    }
    std::vector<std::vector<P>> out;
    while (!next.empty()) {
        std::vector<P>& ring = out.emplace_back();
        const auto [x, y] = next.begin()->first;
        P at{x, y};
        do {
            const auto it = next.find(key(at));
            if (it == next.end()) return {};
            ring.push_back(at);
            at = it->second;
            next.erase(it);
        } while (!(at == ring.front()));
    }
    return out;
}

using Triangle = std::array<P, 3>;

// The triangles KiCad cuts a ring into, added to `out`: createList and earcutList, up to the point
// where KiCad finds no ear and adds corners. Then the result is not known, and this is false. The
// ring starts at KiCad's first corner.
constexpr std::size_t kMostTriCorners = 20000;

bool add_triangles(const std::vector<P>& ring, std::vector<Triangle>& out) {
    constexpr std::size_t kNone = static_cast<std::size_t>(-1);
    struct Corner {
        double x, y;
        P p;
        std::size_t prev, next;
        std::uint32_t z = 0;
        std::size_t prev_z = kNone, next_z = kNone;
    };
    const std::size_t n = ring.size();
    double sum = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const Vec a = to_v(ring[i]), b = to_v(ring[i + 1 < n ? i + 1 : 0]);
        sum += (b.x - a.x) * (b.y + a.y);
    }
    std::vector<Corner> v;
    for (std::size_t i = 0; i < n; ++i) {
        const P p = ring[sum > 0 ? n - 1 - i : i];
        if (!v.empty() && square(p - v.back().p) <= kNearCorner * kNearCorner) continue;
        v.push_back({static_cast<double>(p.x), static_cast<double>(p.y), p, 0, 0});
    }
    if (v.size() > 1 && v.back().p == v.front().p) v.erase(v.begin());
    if (v.size() < 3) return true;
    double minx = v[0].x, maxx = v[0].x, miny = v[0].y, maxy = v[0].y;
    for (std::size_t i = 0; i < v.size(); ++i) {
        v[i].prev = (i + v.size() - 1) % v.size();
        v[i].next = (i + 1) % v.size();
        minx = std::min(minx, v[i].x);
        maxx = std::max(maxx, v[i].x);
        miny = std::min(miny, v[i].y);
        maxy = std::max(maxy, v[i].y);
    }
    auto z_code = [&](double x, double y) -> std::uint32_t {
        const double lx = maxx > minx ? std::clamp((x - minx) / (maxx - minx), 0.0, 1.0) : 0.0;
        const double ly = maxy > miny ? std::clamp((y - miny) / (maxy - miny), 0.0, 1.0) : 0.0;
        auto spread = [](std::uint32_t k) {
            k = (k | (k << 8)) & 0x00FF00FFu;
            k = (k | (k << 4)) & 0x0F0F0F0Fu;
            k = (k | (k << 2)) & 0x33333333u;
            k = (k | (k << 1)) & 0x55555555u;
            return k;
        };
        return spread(static_cast<std::uint32_t>(lx * 32767.0)) | (spread(static_cast<std::uint32_t>(ly * 32767.0)) << 1);
    };
    std::vector<std::size_t> z_order(v.size());
    std::iota(z_order.begin(), z_order.end(), 0);
    for (std::size_t i = 0; i < v.size(); ++i) v[i].z = z_code(v[i].x, v[i].y);
    std::sort(z_order.begin(), z_order.end(), [&](std::size_t a, std::size_t b) {
        return std::tie(v[a].z, v[a].x, v[a].y, a) < std::tie(v[b].z, v[b].x, v[b].y, b);
    });
    for (std::size_t k = 0; k < z_order.size(); ++k) {
        if (k > 0) v[z_order[k]].prev_z = z_order[k - 1];
        if (k + 1 < z_order.size()) v[z_order[k]].next_z = z_order[k + 1];
    }
    auto area = [&](std::size_t p, std::size_t q, std::size_t r) {
        return (v[q].y - v[p].y) * (v[r].x - v[q].x) - (v[q].x - v[p].x) * (v[r].y - v[q].y);
    };
    auto in_triangle = [&](std::size_t p, std::size_t a, std::size_t b, std::size_t c) {
        auto side = [&](std::size_t s, std::size_t t) { return (v[s].x - v[p].x) * (v[t].y - v[p].y) - (v[t].x - v[p].x) * (v[s].y - v[p].y); };
        return side(c, a) >= 0 && side(a, b) >= 0 && side(b, c) >= 0;
    };
    auto is_ear = [&](std::size_t b) {
        const std::size_t a = v[b].prev, c = v[b].next;
        if (area(a, b, c) >= 0) return false;
        const double tx0 = std::min({v[a].x, v[b].x, v[c].x}), ty0 = std::min({v[a].y, v[b].y, v[c].y});
        const double tx1 = std::max({v[a].x, v[b].x, v[c].x}), ty1 = std::max({v[a].y, v[b].y, v[c].y});
        const std::uint32_t min_z = z_code(tx0, ty0), max_z = z_code(tx1, ty1);
        auto blocks = [&](std::size_t p) {
            return p != a && p != c && in_triangle(p, a, b, c) && area(v[p].prev, p, v[p].next) >= 0;
        };
        for (std::size_t p = v[b].prev_z; p != kNone && v[p].z >= min_z; p = v[p].prev_z)
            if (blocks(p)) return false;
        for (std::size_t p = v[b].next_z; p != kNone && v[p].z <= max_z; p = v[p].next_z)
            if (blocks(p)) return false;
        return true;
    };
    auto sign = [](double a) { return (a > 0) - (a < 0); };
    auto between = [&](std::size_t p, std::size_t q, std::size_t r) {
        return v[q].x <= std::max(v[p].x, v[r].x) && v[q].x >= std::min(v[p].x, v[r].x) && v[q].y <= std::max(v[p].y, v[r].y) && v[q].y >= std::min(v[p].y, v[r].y);
    };
    auto cross_over = [&](std::size_t p1, std::size_t q1, std::size_t p2, std::size_t q2) {
        const int s1 = sign(area(p1, q1, p2)), s2 = sign(area(p1, q1, q2)), s3 = sign(area(p2, q2, p1)), s4 = sign(area(p2, q2, q1));
        return (s1 != s2 && s3 != s4) || (s1 == 0 && between(p1, p2, q1)) || (s2 == 0 && between(p1, q2, q1)) || (s3 == 0 && between(p2, p1, q2)) ||
               (s4 == 0 && between(p2, q1, q2));
    };
    auto locally_inside = [&](std::size_t a, std::size_t b) {
        const std::size_t an = v[a].next, ap = v[a].prev;
        if (area(ap, a, an) < 0) return area(a, b, an) >= 0 && area(a, ap, b) >= 0;
        return area(a, b, ap) < 0 || area(a, an, b) < 0;
    };
    auto remove = [&](std::size_t i) {
        v[v[i].prev].next = v[i].next;
        v[v[i].next].prev = v[i].prev;
        if (v[i].prev_z != kNone) v[v[i].prev_z].next_z = v[i].next_z;
        if (v[i].next_z != kNone) v[v[i].next_z].prev_z = v[i].prev_z;
    };
    std::size_t at = v.size() - 1, stop = at;
    while (v[at].prev != v[at].next) {
        const std::size_t prev = v[at].prev, next = v[at].next, after = v[next].next;
        if (is_ear(at)) {
            const P a = v[prev].p, b = v[at].p, c = v[next].p;
            if (square(a - b) >= kSmallSide && square(c - b) >= kSmallSide && square(c - a) >= kSmallSide) out.push_back({a, b, c});
            remove(at);
            at = stop = v[next].next;
        } else if (prev != after && cross_over(prev, at, next, after) && locally_inside(prev, after) && locally_inside(after, prev)) {
            out.push_back({v[prev].p, v[at].p, v[after].p});
            remove(next);
            remove(at);
            at = stop = after;
        } else {
            at = next;
            if (at == stop) return false;
        }
    }
    return true;
}

// The corners of an axis-aligned rectangle drawn as four points: {min, max}.
std::optional<std::pair<P, P>> plain_rectangle(const std::vector<P>& c) {
    if (c.size() != 4) return std::nullopt;
    const bool x_first = c[0].y == c[1].y && c[1].x == c[2].x && c[2].y == c[3].y && c[3].x == c[0].x;
    const bool y_first = c[0].x == c[1].x && c[1].y == c[2].y && c[2].x == c[3].x && c[3].y == c[0].y;
    if (!x_first && !y_first) return std::nullopt;
    return std::pair{P{std::min(c[0].x, c[2].x), std::min(c[0].y, c[2].y)}, P{std::max(c[0].x, c[2].x), std::max(c[0].y, c[2].y)}};
}

BBox grown(const BBox& b, double g) { return {b.minx - g, b.miny - g, b.maxx + g, b.maxy + g}; }

// The squared distance between a-b and c-d, as KiCad finds it (SEG::SquaredDistance).
int64_t distance_squared(Vec a, Vec b, Vec c, Vec d, int64_t limit) {
    if (limit <= kMaxIntegerLimit) return kicad_int::squared_distance(to_p(a), to_p(b), to_p(c), to_p(d));
    const double dist = std::min(closest_segments(a, b, c, d).dist, static_cast<double>(kMaxLimit));
    return std::llround(dist * dist);
}

// A circle uses SHAPE_ARC::ConvertToPolyline. Reject ties in the
// segment count, radius correction or vertex rounding. With r <= 100 mm,
// 0.00001 nm covers the error in the double products and sums. KiCad
// handles the cardinal directions exactly, including a half-nm radius.
bool stable_circle(const FpGraphic& g, std::size_t vertices) {
    const Vec c = g.geom.c;
    const double r = g.geom.r;
    if (!g.mid || (g.mid->x != c.x && g.mid->y != c.y) || r < 100000 || r > 1e8) return false;
    const auto tie = [](double x) { return std::abs(x - std::round(x)) >= 0.5 - 1e-5; };
    const double count = std::numbers::pi / std::acos(1 - kCourtyardShrink / r);
    const int n = static_cast<int>(std::lround(count));
    if (tie(count) || vertices != static_cast<std::size_t>(n + 1)) return false;
    const double correction = r * (1 / std::cos(std::numbers::pi / n) - 1);
    if (tie(correction)) return false;
    const double draw = r + std::round(correction) / 2;
    for (int i = 1; i < 2 * n; i += 2) {
        const double angle = 180.0 * i / n;
        if (std::fmod(angle, 90.0) == 0) continue;
        if (tie(c.x + draw * cos_deg(angle)) || tie(c.y + draw * sin_deg(angle))) return false;
    }
    return true;
}

// Only simple contours with exact placement and known triangle order.
// For a marker we need Clipper2's original vertex order after the shrink.
std::vector<Triangle> marker_triangles(const Footprint& fp, int side) {
    const auto& g = fp.courtyard[side];
    if (fp.courtyard_unread[side] || std::fmod(fp.angle, 90.0) != 0) return {};
    const bool circle = g.size() == 1 && g.front().kind == "fp_circle";
    const bool lines = g.size() == 4 && std::all_of(g.begin(), g.end(), [](const FpGraphic& x) { return x.kind == "fp_line"; });
    if (!circle && !lines && !(g.size() == 1 && g.front().kind == "fp_rect")) return {};
    const auto c = courtyard_contours(g);
    if (c.unknown || c.fault != CourtyardFault::None || c.contours.size() != 1) return {};
    const auto& pts = c.contours.front().pts;
    if (circle ? !stable_circle(g.front(), pts.size()) : !plain_rectangle(pts)) return {};
    polyset::Region shape;
    for (P p : pts) {
        if (std::abs(p.x) > kMaxExtent || std::abs(p.y) > kMaxExtent) return {};
        shape.outline.push_back({static_cast<std::int32_t>(p.x), static_cast<std::int32_t>(p.y)});
    }
    // cacheTriangulation(false) calls Fracture(), including Simplify().
    // The second union can change which corner starts the first triangle.
    const auto shrunk = polyset::simplify(polyset::offset({shape}, -kCourtyardShrink, polyset::Join::Miter));
    if (shrunk.size() != 1 || !shrunk.front().holes.empty()) return {};
    std::vector<P> ring;
    for (const auto p : shrunk.front().outline) ring.push_back({p.x, p.y});
    if (ring.size() < 3) return {};
    for (std::size_t i = 0; i < ring.size(); ++i)
        if (square(ring[i] - ring[(i + 1) % ring.size()]) <= kNearCorner * kNearCorner) return {};
    std::vector<Triangle> triangles;
    if (!add_triangles(ring, triangles)) return {};
    return triangles;
}

}  // namespace

std::vector<P> arc_polyline(P s, P m, P e, int max_error) {
    const Vec c = creep::kicad::arc_of_track(to_v(s), to_v(m), to_v(e), 0).c;
    double r = length(to_v(s) - c);
    const double start = creep::kicad::angle_of_deg(to_v(s) - c);
    double sweep = 360;
    if (!(s == e)) {
        sweep = creep::kicad::angle_of_deg(to_v(e) - c) - start;
        if (cross_of(e - m, s - m) > 0) {
            if (sweep < 0) sweep += 360;
        } else if (sweep > 0) {
            sweep -= 360;
        }
    }
    const double half = std::max(1.0, max_error / 2.0);
    int n = 0;
    double error = r;
    if (r >= half && static_cast<double>(kicad_int::isqrt(kicad_int::squared_distance(s, e, m))) >= half) {
        const int ir = std::max(1, static_cast<int>(std::min(r, 2147483647.0)));
        const double step = std::min(360.0 / 8, 180 / std::numbers::pi * std::acos(1.0 - static_cast<double>(std::max(1, max_error)) / ir) * 2);
        n = std::max(2, static_cast<int>(std::lround(std::abs(sweep) / step)));
        const int around = static_cast<int>(std::min(n * 360.0 / std::abs(sweep), 1e9));
        error = std::round(std::abs(ir * (1 - 1 / std::cos(std::numbers::pi / (around <= 2 ? 3 : around)))));
    }
    r += error / 2;
    n *= 2;
    std::vector<P> out{s};
    for (int i = 1; i < n; i += 2) {
        const double a = start + sweep * i / n;
        append(out, to_p(c + Vec{r * cos_deg(a), r * sin_deg(a)}));
    }
    append(out, e);
    return out;
}

bool courtyard_marker_line(const FpGraphic& g) {
    auto near = [](Vec p) { return std::abs(p.x) <= kMaxExtent && std::abs(p.y) <= kMaxExtent; };
    return g.kind == "fp_line" && near(g.a) && near(g.b) && g.width >= 0 && g.width <= kMaxIntegerLimit;
}

CourtyardContours courtyard_contours(const std::vector<FpGraphic>& graphics) {
    CourtyardContours out;
    if (!std::all_of(graphics.begin(), graphics.end(), in_range)) {
        out.unknown = true;
        return out;
    }
    const std::vector<Shape> shapes = shapes_of(graphics);
    std::vector<std::vector<P>> contours;
    bool open = false;
    {
        const Ends ends(shapes);
        Gaps gaps(shapes);
        std::vector<char> used(shapes.size(), 0);
        for (std::size_t i = 0; i < shapes.size(); ++i) {
            if (used[i]) continue;
            used[i] = 1;
            std::vector<P> contour;
            if (shapes[i].kind == Shape::Kind::Closed) {
                contour = shapes[i].pts;
            } else if (!chain_from(shapes, i, ends, used, contour, out.messages)) {
                open = true;
                gaps.report(contour.front(), out.messages);
                gaps.report(contour.back(), out.messages);
            }
            contours.push_back(std::move(contour));
        }
    }
    if (open) {
        out.fault = CourtyardFault::Open;
        return out;
    }
    if (contours.empty()) return out;

    P lo = contours[0][0], hi = lo;
    for (const auto& c : contours) {
        if (c.size() < 2) out.unknown = true;  // Clipper2 makes a 10 um square of a single point
        for (P p : c) {
            lo = {std::min(lo.x, p.x), std::min(lo.y, p.y)};
            hi = {std::max(hi.x, p.x), std::max(hi.y, p.y)};
        }
    }
    if (hi.x - lo.x > kMaxExtent || hi.y - lo.y > kMaxExtent) out.unknown = true;
    if (out.unknown) return out;

    // A single rectangle with four distinct corners has no holes or crossings.
    // A flat rectangle can retrace an edge. Keep the full test for it.
    if (contours.size() == 1 && lo.x < hi.x && lo.y < hi.y && plain_rectangle(contours.front())) {
        out.contours.push_back({std::move(contours.front()), 0, false});
        return out;
    }

    // buildContourHierarchy: an even number of contours around one makes it an outline, an odd
    // number a hole.
    const std::size_t n = contours.size();
    std::vector<Polygon> polys;
    polys.reserve(n);
    for (const auto& c : contours) polys.emplace_back(std::vector<std::vector<Vec>>{ring_of(c)});
    std::vector<std::vector<std::size_t>> parents(n);
    bool nested = false, meeting = false;
    for (std::size_t i = 0; i < n; ++i)
        for (std::size_t j = 0; j < n; ++j) {
            if (j == i || !polys[i].box().overlaps(polys[j].box())) continue;
            if (point_inside(contours[j], contours[i][0])) parents[i].push_back(j);
            if (j > i && !meeting) meeting = contours_meet(contours[i], polys[j]);
        }
    for (const auto& p : parents) nested |= !p.empty();
    // KiCad cuts contours that meet out of each other with a polygon union when one is inside
    // another. (When none is, it only looks for self-intersections.)
    if (meeting && nested) out.unknown = true;

    std::vector<int> outline_of(n, -1);
    int outlines = 0;
    for (std::size_t i = 0; i < n; ++i)
        if (parents[i].size() % 2 == 0) outline_of[i] = outlines++;
    std::vector<std::vector<std::size_t>> members(static_cast<std::size_t>(outlines));
    for (std::size_t i = 0; i < n; ++i)
        if (outline_of[i] >= 0) members[static_cast<std::size_t>(outline_of[i])].push_back(i);
    for (std::size_t i = 0; i < n; ++i) {
        if (outline_of[i] >= 0) continue;
        for (std::size_t j : parents[i])
            if (parents[j].size() + 1 == parents[i].size()) {
                // Contours that meet can give a parent that is a hole itself: unknown already.
                if (outline_of[j] >= 0) members[static_cast<std::size_t>(outline_of[j])].push_back(i);
                break;
            }
    }
    for (std::size_t o = 0; o < members.size(); ++o)
        for (std::size_t k = 0; k < members[o].size(); ++k)
            out.contours.push_back({std::move(contours[members[o][k]]), static_cast<int>(o), k > 0});
    if (!out.unknown)
        for (P at : self_intersections(out.contours)) {
            out.fault = CourtyardFault::Crossing;
            out.messages.push_back({CourtyardFault::Crossing, at});
        }
    return out;
}

std::vector<Triangle> rectangle_triangles(const std::vector<Vec>& pts, bool simplify) {
    std::vector<P> ring;
    for (Vec v : pts) {
        if (std::abs(v.x) > kMaxExtent || std::abs(v.y) > kMaxExtent) return {};
        append(ring, to_p(v));
    }
    if (ring.size() > 1 && ring.front() == ring.back()) ring.pop_back();
    if (!plain_rectangle(ring)) return {};
    if (simplify) {
        polyset::Region rect;
        for (P p : ring) rect.outline.push_back({static_cast<std::int32_t>(p.x), static_cast<std::int32_t>(p.y)});
        const auto result = polyset::simplify({rect});
        if (result.size() != 1) return {};
        ring.clear();
        for (auto p : result.front().outline) ring.push_back({p.x, p.y});
    }
    std::vector<Triangle> out;
    if (!add_triangles(ring, out) || out.size() != 2) return {};
    return out;
}

std::optional<P> courtyard_marker(const Footprint& a, const Footprint& b, int side) {
    if (side != 0 && side != 1) return std::nullopt;
    const auto first = marker_triangles(a, side), second = marker_triangles(b, side);
    // SHAPE_POLY_SET::Collide keeps the first equal minimum. A calls B
    // with a triangle, then B calls that triangle with its own triangle.
    auto segments = [](const Triangle& t) {
        std::array<std::pair<P, P>, 3> edges{{{t[0], t[1]}, {t[1], t[2]}, {t[2], t[0]}}};
        std::sort(edges.begin(), edges.end(), [](const auto& x, const auto& y) { return before(x.first, y.first); });
        return edges;
    };
    for (const auto& x : first) {
        for (const auto& y : second) {
            // Collide(SHAPE_LINE_CHAIN_BASE, SHAPE_LINE_CHAIN_BASE)
            if (point_inside(y, x[0])) return x[0];
            if (point_inside(x, y[0])) return y[0];
            for (auto [p, q] : segments(x)) {
                for (auto [r, s] : segments(y)) {
                    if (const auto hit = kicad_int::intersection(p, q, r, s)) return hit;
                    // SEG::Collide can also round a near miss to zero.
                    // SEG::NearestPoint then uses a different calculation.
                    if (!kicad_int::squared_distance(p, q, r) || !kicad_int::squared_distance(p, q, s) ||
                        !kicad_int::squared_distance(r, s, p) || !kicad_int::squared_distance(r, s, q))
                        return std::nullopt;
                }
            }
        }
    }
    return std::nullopt;
}

CourtyardRegion::CourtyardRegion(const CourtyardContours& c) {
    if (c.unknown || c.contours.empty()) return;
    as_drawn_ = c.fault != CourtyardFault::None;
    std::vector<std::pair<P, P>> pieces;
    if (const auto r = c.contours.size() == 1 && !as_drawn_ ? plain_rectangle(c.contours[0].pts) : std::nullopt) {
        const P lo{r->first.x + kCourtyardShrink, r->first.y + kCourtyardShrink}, hi{r->second.x - kCourtyardShrink, r->second.y - kCourtyardShrink};
        if (lo.x >= hi.x || lo.y >= hi.y) return;
        const P corner[4] = {lo, {hi.x, lo.y}, hi, {lo.x, hi.y}};
        for (int i = 0; i < 4; ++i) pieces.push_back({corner[i], corner[(i + 1) % 4]});
        loops_ = Polygon({{to_v(corner[0]), to_v(corner[1]), to_v(corner[2]), to_v(corner[3])}});
    } else {
        std::vector<std::vector<P>> pts;
        for (const CourtyardContour& k : c.contours) {
            pts.push_back(k.pts);
            if ((area_of(k.pts) >= 0) == k.hole) std::reverse(pts.back().begin(), pts.back().end());
        }
        std::vector<std::vector<Vec>> rings;
        if (as_drawn_) {
            std::vector<std::vector<Vec>> outline;
            for (std::size_t i = 0; i < pts.size(); ++i) {
                rings.push_back(ring_of(pts[i]));
                outline.push_back(rings.back());
                if (i + 1 == pts.size() || !c.contours[i + 1].hole) drawn_.emplace_back(std::exchange(outline, {}));
            }
        } else {
            rings = shrunk_rings(c.contours, pts);
        }
        loops_ = Polygon(std::move(rings));
        pieces = boundary_of(loops_, as_drawn_);
        // Clipper2 discards zero-area / two-vertex degenerate rings left when a thin courtyard
        // shrinks to a sliver (nightly seed 104060097).
        if (!as_drawn_ && !pieces.empty()) {
            bool touching = false;
            const std::vector<std::vector<P>> closed = rings_of(pieces, touching);
            if (!closed.empty()) {
                std::vector<std::pair<P, P>> kept;
                for (const std::vector<P>& ring : closed) {
                    if (ring.size() < 3 || area_of(ring) == 0) continue;
                    for (std::size_t i = 0; i < ring.size(); ++i)
                        kept.push_back({ring[i], ring[(i + 1) % ring.size()]});
                }
                pieces = std::move(kept);
                if (pieces.empty()) loops_ = Polygon();
            }
        }
    }
    set_pieces(pieces);
    find_triangles(pieces);
}

CourtyardRegion::CourtyardRegion(const std::vector<Triangle>& triangles) : as_drawn_(true) {
    std::vector<std::vector<Vec>> rings;
    std::vector<std::pair<P, P>> pieces;
    for (const Triangle& t : triangles) {
        rings.push_back({to_v(t[0]), to_v(t[1]), to_v(t[2])});
        for (std::size_t i = 0; i < 3; ++i) pieces.push_back({t[i], t[(i + 1) % 3]});
    }
    loops_ = Polygon(std::move(rings));
    set_pieces(pieces);
}

void CourtyardRegion::set_pieces(const std::vector<std::pair<P, P>>& pieces) {
    samples_ = part_samples(pieces);
    std::vector<std::vector<Vec>> edges;
    edges.reserve(pieces.size());
    for (const auto& [a, b] : pieces) edges.push_back({to_v(a), to_v(b)});
    edges_ = Polygon(std::move(edges));
}

// The area inside the pieces that is `by` nm or more from them; nothing when they do not close.
CourtyardRegion CourtyardRegion::inside(const std::vector<std::pair<P, P>>& pieces, double by) {
    bool touching = false;
    std::vector<std::vector<Vec>> rings;
    for (const std::vector<P>& ring : rings_of(pieces, touching)) rings.push_back(offset_path(ring, -by));
    CourtyardRegion out;
    out.loops_ = Polygon(std::move(rings));
    out.set_pieces(boundary_of(out.loops_, false));
    return out;
}

// KiCad's triangles for the area in the pieces, when it is one or more rings that do not touch
// and are no holes. Clipper2 gives each ring so that its area is over 0 and its last corner is the
// one with the lowest y (then the highest x): true for 3,822 of 3,822 random outlines in KiCad.
std::optional<CourtyardRegion> CourtyardRegion::triangles_of(const std::vector<std::pair<P, P>>& pieces) {
    if (pieces.size() > kMostTriCorners) return std::nullopt;
    bool touching = false;
    std::vector<std::vector<P>> rings = rings_of(pieces, touching);
    if (touching || (rings.empty() && !pieces.empty())) return std::nullopt;
    std::vector<Triangle> triangles;
    for (std::vector<P>& ring : rings) {
        if (area_of(ring) <= 0) return std::nullopt;
        const auto last = std::min_element(ring.begin(), ring.end(), [](P a, P b) { return a.y != b.y ? a.y < b.y : a.x > b.x; });
        std::rotate(ring.begin(), last + 1, ring.end());
        if (!add_triangles(ring, triangles)) return std::nullopt;
    }
    return CourtyardRegion(triangles);
}

// KiCad 10.0.9 rescale(int, int, int) (libs/kimath/src/math/util.cpp:66).
static int64_t rescale_int(int64_t num, int64_t val, int64_t den) {
    const int64_t prod = num * val;
    return ((prod < 0) != (den < 0)) ? (prod - den / 2) / den : (prod + den / 2) / den;
}

// KiCad 10.0.9 SHAPE_POLY_SET::fractureSingleCacheFriendly (shape_poly_set.cpp:1235):
// bridge each hole horizontally left from its leftmost vertex and split the nearest edge.
static bool fracture_holes(const std::vector<P>& outer, const std::vector<std::vector<P>>& holes, std::vector<P>& out) {
    if (holes.empty()) {
        out = outer;
        return true;
    }
    struct Edge {
        P p1, p2;
        int next = 0;
        bool matches(int64_t y) const { return (y >= p1.y || y >= p2.y) && (y <= p1.y || y <= p2.y); }
    };
    struct PathInfo {
        int index = 0;
        int leftmost = 0;
        int64_t x = 0;
        int64_t y_or_bridge = 0;
    };
    std::vector<const std::vector<P>*> paths;
    paths.reserve(1 + holes.size());
    paths.push_back(&outer);
    for (const auto& h : holes) paths.push_back(&h);
    std::size_t total = 0;
    for (const auto* p : paths) total += p->size();
    std::vector<Edge> edges;
    edges.reserve(total + paths.size() * 3);
    std::vector<PathInfo> info;
    info.reserve(paths.size());
    for (int pi = 0; pi < static_cast<int>(paths.size()); ++pi) {
        const auto& pts = *paths[static_cast<std::size_t>(pi)];
        int64_t x_min = std::numeric_limits<int64_t>::max(), y_min = x_min;
        int leftmost = 0;
        for (int i = 0; i < static_cast<int>(pts.size()); ++i) {
            const P pt = pts[static_cast<std::size_t>(i)];
            if (pt.x < x_min) {
                x_min = pt.x;
                leftmost = i;
            }
            if (pt.y < y_min) y_min = pt.y;
        }
        info.push_back({pi, leftmost, x_min, y_min});
    }
    std::sort(info.begin() + 1, info.end(), [](const PathInfo& a, const PathInfo& b) {
        return a.x != b.x ? a.x < b.x : a.y_or_bridge < b.y_or_bridge;
    });
    int edge_index = 0;
    for (std::size_t k = 0; k < info.size(); ++k) {
        const auto& pts = *paths[static_cast<std::size_t>(info[k].index)];
        const int provoking = edge_index;
        for (std::size_t i = 0; i + 1 < pts.size(); ++i) edges.push_back({pts[i], pts[i + 1], ++edge_index});
        edges.push_back({pts.back(), pts.front(), provoking});
        ++edge_index;
        if (k > 0) {
            info[k].index = provoking;
            info[k].y_or_bridge = edge_index;
            edge_index += 3;
            edges.resize(static_cast<std::size_t>(edge_index));
        }
    }
    for (std::size_t k = 1; k < info.size(); ++k) {
        const int provoking = info[k].index, hole_edge = provoking + info[k].leftmost;
        const int bridge = static_cast<int>(info[k].y_or_bridge);
        const P m = edges[static_cast<std::size_t>(hole_edge)].p1;
        int64_t min_dist = std::numeric_limits<int64_t>::max(), x_nearest = 0;
        int nearest = -1;
        for (int i = 0; i < provoking; ++i) {
            const Edge& e = edges[static_cast<std::size_t>(i)];
            if (!e.matches(m.y)) continue;
            const int64_t xi = e.p1.y == e.p2.y ? std::max(e.p1.x, e.p2.x)
                                                : e.p1.x + rescale_int(e.p2.x - e.p1.x, m.y - e.p1.y, e.p2.y - e.p1.y);
            const int64_t dist = m.x - xi;
            if (dist >= 0 && dist < min_dist) {
                min_dist = dist;
                x_nearest = xi;
                nearest = i;
            }
        }
        if (nearest < 0) return false;
        const P split{x_nearest, m.y};
        edges[static_cast<std::size_t>(bridge)] = {split, m, hole_edge};
        edges[static_cast<std::size_t>(bridge + 1)] = {m, split, bridge + 2};
        edges[static_cast<std::size_t>(bridge + 2)] = {split, edges[static_cast<std::size_t>(nearest)].p2,
                                                       edges[static_cast<std::size_t>(nearest)].next};
        edges[static_cast<std::size_t>(nearest)].p2 = split;
        edges[static_cast<std::size_t>(nearest)].next = bridge;
        int last = hole_edge;
        while (edges[static_cast<std::size_t>(last)].next != hole_edge) last = edges[static_cast<std::size_t>(last)].next;
        edges[static_cast<std::size_t>(last)].next = bridge + 1;
    }
    out.clear();
    out.reserve(edges.size());
    for (int idx = 0;;) {
        out.push_back(edges[static_cast<std::size_t>(idx)].p1);
        idx = edges[static_cast<std::size_t>(idx)].next;
        if (idx == 0) break;
    }
    return true;
}

std::shared_ptr<const CourtyardRegion> CourtyardRegion::build_tri_region(const std::vector<std::pair<P, P>>& pieces, bool& unknown) {
    unknown = false;
    bool touching = false;
    std::vector<std::vector<P>> rings = rings_of(pieces, touching);
    if (touching || rings.empty()) {
        unknown = true;
        return nullptr;
    }
    struct Group {
        std::vector<P> outer;
        double area = 0;
        Polygon poly;
        std::vector<std::vector<P>> holes;
    };
    std::vector<Group> groups;
    std::vector<std::vector<P>> holes;
    for (std::vector<P>& r : rings) {
        const double a = area_of(r);
        if (a > 0) {
            Polygon poly({ring_of(r)});
            groups.push_back({std::move(r), a, std::move(poly), {}});
        } else if (a < 0) {
            holes.push_back(std::move(r));
        }
    }
    for (std::vector<P>& h : holes) {
        const Vec pt = to_v(h.front());
        Group* owner = nullptr;
        for (Group& g : groups)
            if (g.poly.contains(pt) && (!owner || g.area < owner->area)) owner = &g;
        if (owner) owner->holes.push_back(std::move(h));
    }
    std::vector<std::vector<Vec>> kept_rings;
    std::vector<std::pair<P, P>> kept_pieces;
    auto push_ring = [&](const std::vector<P>& r) {
        kept_rings.push_back(ring_of(r));
        for (std::size_t i = 0; i < r.size(); ++i) kept_pieces.push_back({r[i], r[(i + 1) % r.size()]});
    };
    auto push_tri = [&](Triangle t) {
        if (cross_of(t[1] - t[0], t[2] - t[0]) < 0) std::swap(t[1], t[2]);
        kept_rings.push_back({to_v(t[0]), to_v(t[1]), to_v(t[2])});
        for (int i = 0; i < 3; ++i) kept_pieces.push_back({t[i], t[(i + 1) % 3]});
    };
    for (Group& g : groups) {
        std::vector<std::pair<P, P>> gp;
        auto add_edges = [&](const std::vector<P>& r) {
            for (std::size_t i = 0; i < r.size(); ++i) gp.push_back({r[i], r[(i + 1) % r.size()]});
        };
        add_edges(g.outer);
        for (const auto& h : g.holes) add_edges(h);
        if (!has_near_corners(gp)) {
            push_ring(g.outer);
            for (const auto& h : g.holes) push_ring(h);
            continue;
        }
        if (gp.size() <= kMostTriCorners) {
            const auto o_last = std::min_element(g.outer.begin(), g.outer.end(), [](P a, P b) { return a.y != b.y ? a.y < b.y : a.x > b.x; });
            std::rotate(g.outer.begin(), o_last + 1, g.outer.end());
            for (std::vector<P>& h : g.holes) {
                const auto h_last = std::min_element(h.begin(), h.end(), [](P a, P b) { return a.y != b.y ? a.y < b.y : a.x < b.x; });
                std::rotate(h.begin(), h_last + 1, h.end());
            }
            std::vector<P> combined;
            std::vector<Triangle> tris;
            if (fracture_holes(g.outer, g.holes, combined) && add_triangles(combined, tris)) {
                for (const Triangle& t : tris) push_tri(t);
                continue;
            }
        }
        unknown = true;
        return nullptr;
    }
    auto out = std::make_shared<CourtyardRegion>();
    out->loops_ = Polygon(std::move(kept_rings));
    out->set_pieces(kept_pieces);
    return out;
}

void CourtyardRegion::find_triangles(const std::vector<std::pair<P, P>>& pieces) {
    if (!has_near_corners(pieces)) return;
    near_corners_ = true;
    if (auto triangles = triangles_of(pieces)) {
        triangles_.push_back(std::move(*triangles));
        if (std::all_of(pieces.begin(), pieces.end(), [](const auto& p) { return p.first.x == p.second.x || p.first.y == p.second.y; })) return;
        // A turned part that is a few nm wide can be lost in Clipper2 when it rounds the corners.
        std::vector<std::pair<P, P>> narrower;
        const CourtyardRegion less = inside(pieces, kRounding);
        for (std::size_t e = 0; e < less.edges_.edge_count(); e += 2) narrower.push_back({to_p(less.edges_.edge_a(e)), to_p(less.edges_.edge_b(e))});
        if ((triangles = triangles_of(narrower))) {
            triangles_.push_back(std::move(*triangles));
            return;
        }
        triangles_.clear();
    }
    // Not known: between the outline and the area the triangles cover for certain.
    outline_too_ = true;
    triangles_.push_back(inside(pieces, kTriangleError));
    tri_region_ = build_tri_region(pieces, tri_unknown_);
}

bool CourtyardRegion::triangulated_empty() const { return active(true).empty(); }

const CourtyardRegion& CourtyardRegion::active(bool triangulated) const {
    if (triangulated && near_corners_) {
        if (!outline_too_ && !triangles_.empty()) return triangles_.front();
        if (tri_region_) return *tri_region_;
    }
    return *this;
}

bool CourtyardRegion::collides_poly(const Polygon& p, double radius) const {
    if (empty() || p.empty() || !grown(p.box(), radius).overlaps(box())) return false;
    for (Vec v : samples_)
        if (p.contains(v)) return true;
    const BBox look = grown(box(), radius);
    std::vector<std::uint32_t> p_edges, r_edges;
    p.edges_near(look, p_edges);
    for (std::uint32_t i : p_edges)
        if (contains(p.edge_a(i))) return true;
    const int64_t lim = std::min<int64_t>(static_cast<int64_t>(std::floor(radius)), kMaxLimit);
    for (std::uint32_t i : p_edges) {
        const Vec a = p.edge_a(i), b = p.edge_b(i);
        r_edges.clear();
        edges_.edges_near(segment_box(a, b, radius + 1), r_edges);
        for (std::uint32_t j : r_edges) {
            if (j % 2) continue;
            const int64_t d2 = distance_squared(a, b, edges_.edge_a(j), edges_.edge_b(j), lim);
            if (d2 == 0 || d2 < lim * lim) return true;
        }
    }
    return false;
}

bool CourtyardRegion::collides_here(const CoreShape& s) const {
    if (empty()) return false;
    const BBox sb = core_box(s, 0);
    if (!sb.overlaps(box())) return false;
    if (s.poly) return collides_poly(*s.poly, s.r);
    if (s.curved) {
        if (contains(s.arc.s) || contains(s.arc.e)) return true;
        std::vector<std::uint32_t> near;
        edges_.edges_near(grown(sb, 1), near);
        for (std::uint32_t e : near) {
            if (e % 2) continue;
            const double dist = closest_segment_arc(edges_.edge_a(e), edges_.edge_b(e), s.arc).dist;
            if (dist == 0 || dist < s.r) return true;
        }
        return false;
    }
    return squared_distance(to_p(s.a), to_p(s.b), static_cast<int64_t>(std::floor(s.r))).has_value();
}

bool CourtyardRegion::collides(const CoreShape& s, bool triangulated) const { return active(triangulated).collides_here(s); }

bool CourtyardRegion::collides(const Polygon& p, bool triangulated) const { return active(triangulated).collides_poly(p, 0); }

bool CourtyardRegion::contains(Vec p) const {
    std::vector<std::uint32_t> near;
    return !empty() && filled(loops_, as_drawn_, p, near);
}

std::optional<int64_t> CourtyardRegion::squared_distance(P a, P b, int64_t limit, Vec* at) const {
    limit = std::min(limit, kMaxLimit);
    const double reach = static_cast<double>(limit) + 1;
    const BBox look = segment_box(to_v(a), to_v(b), reach);
    if (empty() || !box().overlaps(look)) return std::nullopt;
    std::optional<int64_t> best;
    auto take = [&](int64_t d2, Vec where) {
        if ((d2 != 0 && d2 >= limit * limit) || (best && *best <= d2)) return;
        best = d2;
        if (at) *at = where;
    };
    std::vector<std::uint32_t> near;
    auto edges_of = [&](const Polygon& poly, std::uint32_t every) {
        poly.edges_near(look, near);
        for (std::uint32_t e : near) {
            if (best && *best == 0) break;
            if (e % every) continue;
            const Vec c = poly.edge_a(e), d = poly.edge_b(e);
            const int64_t d2 = distance_squared(c, d, to_v(a), to_v(b), limit);
            if (d2 == 0 || d2 < limit * limit) take(d2, closest_segments(c, d, to_v(a), to_v(b)).pa);
        }
    };
    if (as_drawn_ && !drawn_.empty()) {
        for (const Polygon& outline : drawn_) {
            if (outline.contains(to_v(a))) take(0, to_v(a));
            edges_of(outline, 1);
        }
    } else {
        if (contains(to_v(a))) take(0, to_v(a));
        edges_of(edges_, 2);  // each piece is there in both directions
    }
    return best;
}

std::optional<int64_t> CourtyardRegion::squared_distance(const CourtyardRegion& other, int64_t limit, Vec* at) const {
    limit = std::min(limit, kMaxLimit);
    const double reach = static_cast<double>(limit) + 1;
    if (edges_.empty() || other.edges_.empty() || !grown(box(), reach).overlaps(other.box())) return std::nullopt;
    for (Vec v : samples_)
        if (other.contains(v)) {
            if (at) *at = v;
            return 0;
        }
    for (Vec v : other.samples_)
        if (contains(v)) {
            if (at) *at = v;
            return 0;
        }
    std::optional<int64_t> best;
    std::vector<std::uint32_t> mine, theirs;
    edges_.edges_near(grown(other.box(), reach), mine);
    for (std::uint32_t i : mine) {
        if (i % 2) continue;
        const Vec a = edges_.edge_a(i), b = edges_.edge_b(i);
        other.edges_.edges_near(segment_box(a, b, reach), theirs);
        for (std::uint32_t j : theirs) {
            if (j % 2) continue;
            const Vec c = other.edges_.edge_a(j), d = other.edges_.edge_b(j);
            const int64_t d2 = distance_squared(a, b, c, d, limit);
            if ((d2 != 0 && d2 >= limit * limit) || (best && *best <= d2)) continue;
            best = d2;
            if (at) *at = closest_segments(a, b, c, d).pa;
            if (d2 == 0) return best;
        }
    }
    return best;
}

CourtyardOverlap overlap_of(const CourtyardRegion& a, const CourtyardRegion& b, int64_t limit) {
    CourtyardOverlap out;
    out.d2 = a.squared_distance(b, limit, &out.at);
    if (!a.near_corners_ && !b.near_corners_) return out;
    if (!out.d2 && !a.squared_distance(b, std::max<int64_t>(limit, 0) + 2 * static_cast<int64_t>(kTriangleError))) return out;
    // Not known when what the triangles can cover gives different answers.
    const auto each = [](const CourtyardRegion& r) {
        std::vector<const CourtyardRegion*> v;
        if (!r.near_corners_ || r.outline_too_) v.push_back(&r);
        for (const CourtyardRegion& t : r.triangles_) v.push_back(&t);
        return v;
    };
    bool first = true;
    for (const CourtyardRegion* x : each(a))
        for (const CourtyardRegion* y : each(b)) {
            Vec at;
            const auto d2 = x->squared_distance(*y, limit, &at);
            if (!first && d2.has_value() != out.d2.has_value()) return {false, std::nullopt, {}};
            if (first || (d2 && *d2 < *out.d2)) out = {true, d2, at};
            first = false;
        }
    return out;
}

}  // namespace hd
