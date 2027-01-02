// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9's board outline test, step for step: see outline.hpp. Names in comments are the
// KiCad functions each part follows.
#include "outline.hpp"

#include "hd/polyset.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace hd {

namespace ks = kicad_shapes;
using kicad_int::P;
using ks::Box;
using ks::Chain;
using ks::Part;

namespace {

constexpr std::int64_t kSmallest = 1000;    // minSizeForValideGraphics: 1 um
constexpr std::int64_t kChaining = 10000;   // BOARD::GetOutlinesChainingEpsilon: 10 um
constexpr int kBuildError = 50000;          // testOutline's own arc to chord error: 50 um

bool less(P a, P b) { return std::tie(a.x, a.y) < std::tie(b.x, b.y); }  // LexicographicalCompare < 0
P operator+(P a, P b) { return {a.x + b.x, a.y + b.y}; }
std::int64_t dist2(P a, P b) { return (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y); }
Vec vec(P p) { return {static_cast<double>(p.x), static_cast<double>(p.y)}; }
bool close_enough(P a, P b) { return dist2(a, b) <= kChaining * kChaining; }
bool closer_to_first(P ref, P first, P second) { return dist2(ref, first) < dist2(ref, second); }

P whole(Vec v) {
    // Before the conversion: a coordinate in the file can be up to 1 km, which still fits.
    const P p{std::llround(v.x), std::llround(v.y)};
    ks::require_in_range(p);
    return p;
}

// ---- PCB_SHAPE, as KiCad has it after reading and placing it ----

struct Shape {
    enum class Kind { Segment, Rect, Circle, Arc, Bezier, Poly };
    using Fill = OutlineGraphic::Fill;
    Kind kind = Kind::Segment;
    // A polygon's two are not its own: (0, 0), or for a rectangle turned into one its corners
    // before placement. KiCad's search for the next graphic of a chain sees them all the same.
    P start, end;
    P c1, c2, centre;                    // Bezier control points; an arc's centre
    struct {
        P start, mid, end, centre;
    } given;                             // m_arcMidData
    Chain poly{true};
    std::int64_t width = 0, corner_radius = 0;
    Fill fill = Fill::None;
    int footprint = -1;

    bool closed_kind() const { return kind == Kind::Poly || kind == Kind::Circle || kind == Kind::Rect; }

    double arc_angle() const {  // GetArcAngle
        const double from = ks::angle_of(vec(start) - vec(centre));
        double to = ks::angle_of(vec(end) - vec(centre));
        if (to == from) to = from + 360.0;
        while (to < from) to += 360.0;
        return to - from;
    }

    P arc_mid() const {  // GetArcMid
        if (given.start == start && given.end == end && given.centre == centre) return given.mid;
        return ks::rotate(start, centre, -arc_angle() / 2.0);
    }

    std::int64_t radius() const { return std::max<std::int64_t>(1, ks::kiround(ks::norm({end.x - start.x, end.y - start.y}))); }

    std::array<P, 4> corners() const { return {start, P{end.x, start.y}, end, P{start.x, end.y}}; }

    void set_arc(P s, P m, P e) {  // SetArcOrSegment, SetArcGeometry
        start = s;
        end = e;
        if (ks::is_straight_arc(s, m, e)) {
            kind = Kind::Segment;
            return;
        }
        kind = Kind::Arc;
        centre = ks::arc_centre(s, m, e);
        given = {};
        const P mid = arc_mid();
        given = {s, m, e, centre};
        const Vec d = vec(mid) - vec(m), r = vec(mid) - vec(centre);
        if (dot(d, d) > dot(r, r)) std::swap(start, end);
    }

    void set_legacy_arc(P c, P s, double angle) {  // SetArcAngleAndEnd
        if (!std::isfinite(angle)) throw ks::Unsupported{"an arc angle out of range"};
        kind = Kind::Arc;
        centre = c;
        start = s;
        double turn = std::fmod(angle, 360.0);  // Normalize720
        if (angle <= -360.0 && turn == 0.0) turn = -360.0;
        end = ks::rotate(s, c, -turn);
        if (angle < 0.0) std::swap(start, end);
    }

    void rotate(double angle) {  // EDA_SHAPE::rotate about the origin
        const auto turn = [&](P& p) { p = ks::rotate(p, angle); };
        switch (kind) {
            case Kind::Arc:
                for (P* p : {&centre, &given.start, &given.mid, &given.end, &given.centre}) turn(*p);
                break;
            case Kind::Bezier:
                turn(c1);
                turn(c2);
                break;
            case Kind::Rect:
                if (ks::is_cardinal(angle)) break;
                kind = Kind::Poly;  // the two points stay as they are
                poly = ks::round_rect(start, end.x - start.x, end.y - start.y, corner_radius, ks::kArcHighDef, false);
                poly.rotate(angle);
                return;
            case Kind::Poly:
                poly.rotate(angle);
                return;
            case Kind::Segment:
            case Kind::Circle:
                break;
        }
        turn(start);
        turn(end);
    }

    void move(P by) {  // EDA_SHAPE::move
        if (kind == Kind::Poly) {
            poly.move(by);
            return;
        }
        for (P* p : {&start, &end, &c1, &c2, &centre, &given.start, &given.mid, &given.end, &given.centre}) *p = *p + by;
    }

    void check_range() const {
        for (const P& p : {start, end, c1, c2}) ks::require_in_range(p);
        for (const P& p : poly.points()) ks::require_in_range(p);
        if (width > ks::kMaxCoord) throw ks::Unsupported{"a line over 0.5 m wide"};
        if (kind == Kind::Circle && radius() > ks::kMaxCoord) throw ks::Unsupported{"a circle with a radius over 0.5 m"};
        if (kind == Kind::Arc &&
            std::max<std::int64_t>({std::abs(centre.x), std::abs(centre.y),
                                    static_cast<std::int64_t>(std::llround(ks::norm({start.x - centre.x, start.y - centre.y})))}) >
                ks::kMaxRadius)
            throw ks::Unsupported{"an arc with a radius over 1 m"};
    }

    // PCB_IO_KICAD_SEXPR_PARSER::parsePCB_SHAPE.
    static Shape read(const OutlineGraphic& g) {
        using K = OutlineGraphic::Kind;
        Shape s;
        s.width = std::llround(g.width);
        s.fill = g.fill;
        s.footprint = g.footprint;
        switch (g.kind) {
            case K::Segment:
            case K::Circle:
                s.kind = g.kind == K::Circle ? Kind::Circle : Kind::Segment;
                s.start = whole(g.a);
                s.end = whole(g.b);
                break;
            case K::Rect: {
                s.kind = Kind::Rect;
                s.start = whole(g.a);
                s.end = whole(g.b);
                if (g.footprint < 0) {  // a footprint's rectangle keeps its corners as given
                    const P a = s.start, b = s.end;
                    s.start = {std::min(a.x, b.x), std::min(a.y, b.y)};
                    s.end = {std::max(a.x, b.x), std::max(a.y, b.y)};
                }
                const std::int64_t half = std::min(std::abs(s.end.x - s.start.x), std::abs(s.end.y - s.start.y)) / 2;
                s.corner_radius = std::clamp<std::int64_t>(std::llround(g.corner_radius), 0, half);
                break;
            }
            case K::Arc:
                s.set_arc(whole(g.a), whole(g.c1), whole(g.b));
                break;
            case K::LegacyArc:
                s.set_legacy_arc(whole(g.a), whole(g.b), g.sweep);
                break;
            case K::Bezier:
                s.kind = Kind::Bezier;
                s.start = whole(g.a);
                s.c1 = whole(g.c1);
                s.c2 = whole(g.c2);
                s.end = whole(g.b);
                break;
            case K::Poly:
                s.kind = Kind::Poly;
                for (const auto& n : g.nodes) {
                    if (n.arc) s.poly.append(ks::ShapeArc::through(whole(n.a), whole(n.mid), whole(n.b), 0), ks::kArcHighDef / 5);
                    else s.poly.append(whole(n.a));
                }
                break;
        }
        s.check_range();
        if (g.footprint >= 0) {
            s.rotate(g.angle);
            s.move(whole(g.at));
            s.check_range();
        }
        return s;
    }

    std::vector<P> curve(int max_error) const { return ks::bezier_polyline(start, c1, c2, end, max_error); }

    // EDA_SHAPE::makeEffectiveShapes.
    std::vector<Part> parts(int max_error) const {
        std::vector<Part> out;
        const bool solid = fill != Fill::None;
        switch (kind) {
            case Kind::Segment:
                out.push_back(Part::segment(start, end, width));
                break;
            case Kind::Arc:
                out.push_back(Part::outline_arc(centre, start, arc_angle(), width));
                break;
            case Kind::Circle:
                if (solid) out.push_back(Part::circle(start, radius()));
                if (width > 0 || !solid) out.push_back(Part::of_arc(ks::ShapeArc::about(start, end, 360.0, width)));
                break;
            case Kind::Bezier: {
                const auto pts = curve(max_error);
                for (std::size_t i = 1; i < pts.size(); ++i) out.push_back(Part::segment(pts[i - 1], pts[i], width));
                break;
            }
            case Kind::Rect: {
                if (corner_radius > 0) {
                    const Chain c = ks::round_rect(start, end.x - start.x, end.y - start.y, corner_radius, max_error, false);
                    if (solid) out.push_back(Part::polygon(c));
                    if (width <= 0 && solid) break;
                    std::set<std::size_t> done;
                    for (std::size_t i = 0; i < c.segment_count(); ++i) {
                        if (!c.is_arc_segment(i)) {
                            const auto [p, q] = c.segment(i);
                            out.push_back(Part::segment(p, q, width));
                        } else if (const std::size_t k = c.arc_index(i); done.insert(k).second) {
                            ks::ShapeArc a = c.arc(k);
                            a.width = width;
                            out.push_back(Part::of_arc(a));
                        }
                    }
                    break;
                }
                const auto c = corners();
                if (solid) {
                    Part p;
                    p.kind = Part::Kind::Polygon;
                    p.pts.assign(c.begin(), c.end());
                    out.push_back(p);
                }
                if (width > 0 || !solid)
                    for (std::size_t i = 0; i < 4; ++i) out.push_back(Part::segment(c[i], c[(i + 1) % 4], width));
                break;
            }
            case Kind::Poly:
                if (solid) out.push_back(Part::polygon(poly));
                if (width > 0 || fill != Fill::Solid)
                    for (std::size_t i = 0; i < poly.segment_count(); ++i) out.push_back(Part::segment(poly.segment(i).first, poly.segment(i).second, width));
                break;
        }
        return out;
    }
};

// ---- PCB_SHAPE_ENDPOINTS_ADAPTOR and its two searches ----

struct Neighbours {
    int available = -1, consumed = -1;
};

class Ends {
public:
    Ends(const std::vector<Shape>& shapes, const std::vector<int>& list) {
        for (const int s : list)
            for (const P& p : {shapes[idx(s)].start, shapes[idx(s)].end}) {
                points_.push_back(p);
                owner_.push_back(s);
            }
        by_x_.resize(points_.size());
        std::iota(by_x_.begin(), by_x_.end(), std::size_t{0});
        std::sort(by_x_.begin(), by_x_.end(), [&](std::size_t a, std::size_t b) { return points_[a].x < points_[b].x; });
    }

    // findNeighbours: the nearest shape with an end nearer than the chaining distance that is
    // free, and the nearest that is taken, not counting `self`.
    template <class Taken>
    Neighbours neighbours(int self, P at, Taken taken) const {
        std::vector<std::pair<std::int64_t, std::size_t>> near;
        auto it = std::lower_bound(by_x_.begin(), by_x_.end(), at.x - kChaining, [&](std::size_t i, std::int64_t x) { return points_[i].x < x; });
        for (; it != by_x_.end() && points_[*it].x <= at.x + kChaining; ++it)
            if (std::abs(points_[*it].y - at.y) <= kChaining)
                if (const std::int64_t d = dist2(points_[*it], at); d < kChaining * kChaining) near.emplace_back(d, *it);
        std::sort(near.begin(), near.end());
        Neighbours out;
        for (const auto& [d, i] : near) {
            if (owner_[i] == self) continue;
            int& slot = taken(owner_[i]) ? out.consumed : out.available;
            if (slot < 0) slot = owner_[i];
        }
        return out;
    }

    // report_gap's two shapes: the nearest end's, and the next one's that is another shape's.
    std::pair<int, int> nearest_two(P at) {
        if (!tree_) tree_.emplace(points_);
        const auto found = tree_->nearest(at, 8);
        const int a = owner_[found.front()];
        for (const std::size_t i : found)
            if (owner_[i] != a) return {a, owner_[i]};
        return {a, a};
    }

    static std::size_t idx(int i) { return static_cast<std::size_t>(i); }

private:
    std::vector<P> points_;
    std::vector<int> owner_;
    std::vector<std::size_t> by_x_;
    std::optional<NearestEnds> tree_;
};

struct EdgeLess {
    bool operator()(const std::pair<P, P>& a, const std::pair<P, P>& b) const {
        return std::tie(a.first.x, a.first.y, a.second.x, a.second.y) < std::tie(b.first.x, b.first.y, b.second.x, b.second.y);
    }
};
using Owners = std::map<std::pair<P, P>, int, EdgeLess>;

// The polygons of an outline build: whether it worked, and the closed rings used.
struct Built {
    bool ok = false;
    std::size_t outlines = 0;
    std::vector<Chain> rings;       // the outlines and holes
    std::vector<std::size_t> owners;  // outer ring index for each hole

    void append_to(PolySet& regions) const {
        const auto base = regions.size();
        for (std::size_t i = 0; i < rings.size(); ++i) {
            auto& ring = i < outlines ? regions.emplace_back().outline
                                      : regions[base + owners[i - outlines]].holes.emplace_back();
            for (P p : rings[i].points())
                ring.push_back({static_cast<std::int32_t>(p.x), static_cast<std::int32_t>(p.y)});
        }
    }
};

class OutlineTest {
public:
    OutlineTest(const Board& board, int max_error) : board_(board), max_error_(max_error) {
        shapes_.reserve(board.outline.size());
        for (const auto& g : board.outline) shapes_.push_back(Shape::read(g));
        parts_.resize(shapes_.size());
    }

    OutlineResult run(bool collect_rings) {
        test_graphics();
        out_.build_failed = !build_board(collect_rings);
        if (out_.build_failed && !handled_) out_.no_outline = true;
        return std::move(out_);
    }

private:
    const Board& board_;
    int max_error_;
    std::vector<Shape> shapes_;
    struct Effective {
        std::vector<Part> parts;
        Box box;
    };
    std::vector<std::optional<Effective>> parts_;
    OutlineResult out_;
    bool handled_ = false;
    std::optional<std::pair<int, int>> closest_;

    static std::size_t idx(int i) { return static_cast<std::size_t>(i); }
    const Shape& shape(int i) const { return shapes_[idx(i)]; }

    const Effective& effective(int i) {
        auto& e = parts_[idx(i)];
        if (!e) {
            e.emplace();
            e->parts = shape(i).parts(max_error_);
            for (const Part& p : e->parts) e->box.add(p.box());
        }
        return *e;
    }

    // findClosestOutlineGap: the two graphics nearest each other, the first such pair in
    // KiCad's order; (-1, -1) with fewer than two.
    std::pair<int, int> closest_pair() {
        if (closest_) return *closest_;
        closest_.emplace(-1, -1);
        std::int64_t best = std::numeric_limits<std::int32_t>::max();
        const int n = static_cast<int>(shapes_.size());
        for (int i = 0; i < n && best > 0; ++i)
            for (int j = i + 1; j < n && best > 0; ++j) {
                const Effective &a = effective(i), &b = effective(j);
                // No nearer than their boxes are (2 nm for the rounding).
                const std::int64_t dx = std::max(a.box.lo.x - b.box.hi.x, b.box.lo.x - a.box.hi.x);
                const std::int64_t dy = std::max(a.box.lo.y - b.box.hi.y, b.box.lo.y - a.box.hi.y);
                if (std::max(dx, dy) > best + 2) continue;
                P pa, pb;
                if (!ks::nearest_points(a.parts, b.parts, pa, pb)) continue;
                const std::int64_t d = ks::norm_int({pa.x - pb.x, pa.y - pb.y});
                if (d >= best) continue;
                best = d;
                closest_.emplace(i, j);
            }
        return *closest_;
    }

    // testOutline's error handler.
    void fault(std::string what, int a, int b, P at) {
        handled_ = true;
        if (a < 0) std::swap(a, b);
        OutlineFault f;
        if (a < 0) {
            std::tie(a, b) = closest_pair();
            if (a < 0) at = {};
        }
        if (a >= 0 && b >= 0) {
            // Overlapping boxes decide the marker without a nearest-point test.
            const auto box = [&](int i) {
                const Shape& s = shape(i);
                if (s.kind == Shape::Kind::Arc) return ks::arc_box(s.centre, s.start, s.arc_angle(), s.width);
                return effective(i).box;
            };
            const Box x = box(a), y = a == b ? x : box(b);
            const P lo{std::max(x.lo.x, y.lo.x), std::max(x.lo.y, y.lo.y)}, hi{std::min(x.hi.x, y.hi.x), std::min(x.hi.y, y.hi.y)};
            P pa, pb;
            if (x.valid && y.valid && lo.x < hi.x && lo.y < hi.y) {
                at = {lo.x + (hi.x - lo.x) / 2, lo.y + (hi.y - lo.y) / 2};
            } else if (ks::nearest_points(effective(a).parts, effective(b).parts, pa, pb)) {
                f.gap = static_cast<double>(ks::norm_int({pa.x - pb.x, pa.y - pb.y}));
                at = ks::half_way(pa, pb);
            }
        }
        f.what = std::move(what);
        f.pos = vec(at);
        f.a = a;
        f.b = b;
        out_.faults.push_back(std::move(f));
    }

    // ---- contours ----

    static void own_chain(const std::vector<P>& pts, int s, Owners& owners) {
        for (std::size_t i = 1; i < pts.size(); ++i) owners[{pts[i - 1], pts[i]}] = s;
    }

    // processClosedShape. (Arcs kept as arcs change nothing here: only points are used.)
    void add_closed(int i, Chain& contour, Owners& owners, int max_error) const {
        const Shape& s = shape(i);
        switch (s.kind) {
            case Shape::Kind::Poly:
                for (const P& p : s.poly.points()) contour.append(p);
                own_chain(s.poly.points(), i, owners);
                break;
            case Shape::Kind::Circle:
                contour.append(ks::ShapeArc::about(s.start, s.start + P{s.radius(), 0}, 360.0, 0), max_error);
                contour.set_closed();
                own_chain(contour.points(), i, owners);
                break;
            default:
                if (s.corner_radius > 0) {
                    contour.append(ks::round_rect(s.start, s.end.x - s.start.x, s.end.y - s.start.y, s.corner_radius, max_error_, true));
                    own_chain(contour.points(), i, owners);
                } else {
                    const auto c = s.corners();
                    for (const P& p : c) contour.append(p);
                    own_chain({c.begin(), c.end()}, i, owners);
                }
                break;
        }
        contour.clear_arcs();
        contour.set_closed();
    }

    // processShapeSegment.
    void add_open(int i, Chain& contour, P& prev, Owners& owners, int max_error) const {
        const Shape& s = shape(i);
        const bool forward = closer_to_first(prev, s.start, s.end);
        if (s.kind == Shape::Kind::Segment) {
            const P next = forward ? s.end : s.start;
            contour.append(next);
            owners[{prev, next}] = i;
            prev = next;
        } else if (s.kind == Shape::Kind::Arc) {
            if (!close_enough(prev, s.start) && !close_enough(prev, s.end)) return;
            const P next = closer_to_first(prev, s.end, s.start) ? s.start : s.end;
            Chain c;
            const P mid = s.arc_mid();
            // SHAPE_ARC::ConvertToPolyline uses one chord when the middle
            // point rounds onto it. No circle centre is needed in this case.
            if (kicad_int::intersects(prev, next, mid, mid)) {
                c.append(prev);
                c.append(next);
            } else {
                c.append(ks::ShapeArc::through(prev, mid, next, 0), max_error);
                c.clear_arcs();
            }
            own_chain(c.points(), i, owners);
            contour.append(c);
            prev = next;
        } else if (s.kind == Shape::Kind::Bezier) {
            auto pts = s.curve(max_error);
            if (!forward) std::reverse(pts.begin(), pts.end());
            for (const P& p : pts) {
                if (prev == p) continue;
                contour.append(p);
                owners[{prev, p}] = i;
                prev = p;
            }
            prev = forward ? s.end : s.start;
        }
    }

    // free_end: the end of `first` that does not join `second`.
    P free_end(int first, int second) const {
        const Shape &a = shape(first), &b = shape(second);
        const auto gap = [&](P p) { return std::min(dist2(p, b.start), dist2(p, b.end)); };
        return gap(a.start) <= gap(a.end) ? a.end : a.start;
    }

    // extendChain in both builds: the graphics joined end to end with `seed`. `taken` tells
    // whether a graphic is used, `take` marks it; `clash` is told of a used graphic at an end
    // that does not close the chain.
    struct Joined {
        std::deque<int> chain;
        bool closed = false;
    };
    template <class Taken, class Take, class Clash>
    Joined join(int seed, const Ends& ends, Taken taken, Take take, Clash clash) const {
        Joined j;
        j.chain.push_back(seed);
        P front = shape(seed).start, back = shape(seed).end;
        for (const bool forward : {true, false}) {
            int curr = forward ? j.chain.back() : j.chain.front();
            P prev = forward ? back : front;
            for (;;) {
                const Neighbours next = ends.neighbours(curr, prev, taken);
                if (next.available >= 0) {
                    curr = next.available;
                    take(curr);
                    if (forward) j.chain.push_back(curr);
                    else j.chain.push_front(curr);
                    const Shape& s = shape(curr);
                    prev = closer_to_first(prev, s.start, s.end) ? s.end : s.start;
                    continue;
                }
                if (j.chain.size() > 1 && close_enough(prev, forward ? front : back)) j.closed = true;
                else if (next.consumed >= 0) clash(curr, next.consumed, prev);
                (forward ? back : front) = prev;
                break;
            }
            if (j.closed) break;
        }
        return j;
    }

    // The points of a chain, from its free end.
    void trace(const std::deque<int>& chain, Chain& contour, Owners& owners, int max_error) const {
        P prev = chain.size() > 1 ? free_end(chain[0], chain[1]) : shape(chain[0]).start;
        contour.append(prev);
        for (const int s : chain) add_open(s, contour, prev, owners, max_error);
    }

    // ---- TestBoardOutlinesGraphicItems ----

    void test_graphics() {
        const int n = static_cast<int>(shapes_.size());
        const auto small = [&](int i, const char* what, std::int64_t size) {
            if (size <= kSmallest) fault(std::string("(") + what + ": " + std::to_string(size) + " nm)", i, -1, shape(i).start);
        };
        const auto dist = [](P a, P b) { return ks::norm_int({b.x - a.x, b.y - a.y}); };
        for (int i = 0; i < n; ++i) {
            const Shape& s = shape(i);
            if (s.kind == Shape::Kind::Rect) small(i, "rectangle has null or very small size", dist(s.start, s.end));
            else if (s.kind == Shape::Kind::Circle) small(i, "circle has null or very small radius", s.radius());
            else if (s.kind == Shape::Kind::Segment) small(i, "segment has null or very small length", dist(s.start, s.end));
            else if (s.kind == Shape::Kind::Arc) small(i, "arc has null or very small size", dist(s.start, s.arc_mid()) + dist(s.arc_mid(), s.end));
        }

        struct Closed {
            int owner;
            Chain contour;
            Box box;
        };
        std::vector<Closed> closed;
        const auto add = [&](int owner, Chain c) {
            const Box b = c.box();
            closed.push_back({owner, std::move(c), b});
        };
        std::vector<int> open;
        for (int i = 0; i < n; ++i) {
            if (!shape(i).closed_kind()) {
                open.push_back(i);
                continue;
            }
            Chain c;
            Owners unused;
            add_closed(i, c, unused, max_error_);
            add(i, std::move(c));
        }
        // buildChainedClosedContour. KiCad walks these in the order of their addresses, which is
        // the file's order in practice (each graphic is allocated as it is read).
        const Ends ends(shapes_, open);
        std::vector<char> gone(shapes_.size(), 0);
        std::vector<int> visited(shapes_.size(), -1);
        for (const int seed : open) {
            if (gone[idx(seed)]) continue;
            visited[idx(seed)] = seed;
            const Joined j = join(
                seed, ends, [&](int s) { return gone[idx(s)] || visited[idx(s)] == seed; }, [&](int s) { visited[idx(s)] = seed; }, [](int, int, P) {});
            Chain c;
            if (j.closed) {
                Owners unused;
                trace(j.chain, c, unused, max_error_);
            }
            if (c.size() < 3) {
                gone[idx(seed)] = 1;
                continue;
            }
            if (c.points().front() != c.points().back()) c.set_last(c.points().front());
            c.set_closed();
            for (const int s : j.chain) gone[idx(s)] = 1;
            add(j.chain.front(), std::move(c));
        }
        for (std::size_t i = 0; i < closed.size(); ++i)
            for (std::size_t k = i + 1; k < closed.size(); ++k)
                if (closed[i].contour.meets(closed[k].contour, closed[i].box, closed[k].box))
                    fault("(self-intersecting)", closed[i].owner, closed[k].owner, closed[i].contour.points().front());
    }

    // ---- doConvertOutlineToPolygon ----

    // `report`: KiCad's error handler is set (not for a footprint's own outline).
    Built convert(const std::vector<int>& list, bool report, int error) {
        Built built;
        Owners owners;
        const auto owner_of = [&](P a, P b) {
            const auto it = owners.find({a, b});
            return it == owners.end() ? -1 : it->second;
        };
        Ends ends(shapes_, list);
        std::vector<char> used(shapes_.size(), 0);
        std::set<std::pair<int, int>> reported;
        std::vector<Chain> contours;
        const auto report_gap = [&](P at) {
            if (!report) return;
            const auto [a, b] = ends.nearest_two(at);
            if (!reported.insert(std::minmax(a, b)).second) return;
            P pa, pb;
            fault("(not a closed shape)", a, b, ks::nearest_points(effective(a).parts, effective(b).parts, pa, pb) ? ks::half_way(pa, pb) : at);
        };
        for (const int seed : list) {
            if (used[idx(seed)]) continue;
            used[idx(seed)] = 1;
            Chain& c = contours.emplace_back();
            if (shape(seed).closed_kind()) {
                add_closed(seed, c, owners, error);
                continue;
            }
            const Joined j = join(
                seed, ends, [&](int s) { return used[idx(s)] != 0; }, [&](int s) { used[idx(s)] = 1; },
                [&](int curr, int taken, P at) {
                    if (report) fault("(self-intersecting)", curr, taken, at);
                });
            trace(j.chain, c, owners, error);
            const P first = c.points().front(), last = c.points().back();
            if (!close_enough(first, last)) {
                report_gap(first);
                report_gap(last);
                continue;
            }
            if (first != last && c.size() > 2) {
                const P before = c.points()[c.size() - 2];
                const int owner = owner_of(before, last);
                c.set_last(first);
                owners[{before, first}] = owner;
            }
            c.set_closed();
        }
        for (const Chain& c : contours)
            if (!c.closed()) return built;
        assemble(contours, built);
        built.ok = self_intersections(built.rings, owner_of, report);
        return built;
    }

    // buildContourHierarchy, findCrossingContours, addOutlinesToPolygon and addHolesToPolygon.
    static void assemble(std::vector<Chain>& contours, Built& built) {
        const std::size_t n = contours.size();
        std::vector<Box> boxes;
        for (const Chain& c : contours) boxes.push_back(c.box());
        std::vector<std::vector<std::size_t>> parents(n);
        std::vector<char> crosses(n, 0);
        for (std::size_t i = 0; i < n; ++i) {
            if (contours[i].size() == 0) continue;
            for (std::size_t j = 0; j < n; ++j) {
                if (j != i && contours[j].contains(contours[i].points().front(), boxes[j])) parents[i].push_back(j);
                if (j > i && contours[i].meets(contours[j], boxes[i], boxes[j])) crosses[i] = crosses[j] = 1;
            }
        }
        const bool any_cross = std::find(crosses.begin(), crosses.end(), 1) != crosses.end();
        std::vector<char> keep(n, 0);
        for (std::size_t i = 0; i < n; ++i) {
            if (contours[i].size() == 0 || parents[i].size() % 2 != 0) continue;
            if (!parents[i].empty() && crosses[i]) continue;
            keep[i] = 1;
            ++built.outlines;
        }
        // When contours cross, KiCad subtracts the union of the nested cutout
        // walls, then restores islands. Without nested contours leave crossings
        // alone so checkSelfIntersections can still report the original edges.
        if (any_cross && std::any_of(parents.begin(), parents.end(), [](const auto& p) { return !p.empty(); })) {
            PolySet outlines, cutouts, islands;
            for (std::size_t i = 0; i < n; ++i) {
                polyset::Region region;
                for (P p : contours[i].points())
                    region.outline.push_back({static_cast<std::int32_t>(p.x), static_cast<std::int32_t>(p.y)});
                if (keep[i]) outlines.push_back(region);
                if (!parents[i].empty()) (keep[i] ? islands : cutouts).push_back(std::move(region));
            }
            try {
                if (!cutouts.empty()) outlines = polyset::combine(polyset::Op::Difference, outlines, polyset::simplify(std::move(cutouts)));
                if (!islands.empty()) outlines = polyset::combine(polyset::Op::Union, outlines, polyset::simplify(std::move(islands)));
            } catch (const std::runtime_error&) {
                throw ks::Unsupported{"crossing contours that could not be combined"};
            }
            built.outlines = outlines.size();
            auto add = [&](const polyset::Ring& ring) {
                Chain& chain = built.rings.emplace_back();
                for (auto p : ring) chain.append(P{p.x, p.y});
                chain.set_closed();
            };
            for (const auto& region : outlines) add(region.outline);
            for (std::size_t i = 0; i < outlines.size(); ++i)
                for (const auto& hole : outlines[i].holes) {
                    add(hole);
                    built.owners.push_back(i);
                }
            return;
        }
        std::vector<std::size_t> outer_index(n);
        for (std::size_t i = 0; i < n; ++i) {
            if (!keep[i]) continue;
            outer_index[i] = built.rings.size();
            built.rings.push_back(std::move(contours[i]));
        }
        for (std::size_t i = 0; i < n; ++i) {
            if (parents[i].size() % 2 != 1) continue;
            for (const std::size_t p : parents[i])
                if (parents[p].size() == parents[i].size() - 1) {
                    built.rings.push_back(std::move(contours[i]));
                    built.owners.push_back(outer_index[p]);
                    break;
                }
        }
    }

    // checkSelfIntersections; true when there are none.
    template <class OwnerOf>
    bool self_intersections(const std::vector<Chain>& rings, OwnerOf owner_of, bool report) {
        std::vector<std::pair<P, P>> segs;
        for (const Chain& c : rings)
            for (std::size_t i = 0; i < c.segment_count(); ++i) {
                auto [a, b] = c.segment(i);
                if (less(b, a)) std::swap(a, b);
                segs.emplace_back(a, b);
            }
        std::sort(segs.begin(), segs.end(), EdgeLess{});
        const auto norm2 = [](P p) { return p.x * p.x + p.y * p.y; };
        bool ok = true;
        for (std::size_t i = 0; i < segs.size(); ++i) {
            const auto& [a, b] = segs[i];
            for (std::size_t j = i + 1; j < segs.size(); ++j) {
                const auto& [c, d] = segs[j];
                // KiCad's `seg2.A > seg1.B` compares the distances to the origin, so it stops
                // early, and misses a crossing, on part of a board far from it. The other limit
                // (no later segment reaches this one) only saves time.
                if (norm2(c) > norm2(b) || c.x > b.x) break;
                const bool same = a == c && b == d;
                const auto at = same ? std::optional(a) : ks::intersect(a, b, c, d, true);
                if (!at) continue;
                ok = false;
                if (report) fault("(self-intersecting)", owner_of(a, b), owner_of(c, d), *at);
            }
        }
        return ok;
    }

    // ---- BuildBoardPolygonOutlines ----

    bool build_board(bool collect_rings) {
        // GetBoardPolygonOutlines uses the project error. testOutline uses
        // 50 um, which can change whether a curved contour crosses itself.
        const int error = collect_rings ? max_error_ : kBuildError;
        bool success = false;
        PolySet cutouts;
        std::vector<int> rest;
        for (std::size_t i = 0; i < shapes_.size();) {
            std::size_t end = i;
            std::vector<int> own;
            while (end < shapes_.size() && shapes_[end].footprint == shapes_[i].footprint) own.push_back(static_cast<int>(end++));
            i = end;
            const int fp = shape(own.front()).footprint;
            if (board_.footprint_at(fp)) {
                const Built b = convert(own, false, error);
                success = b.ok;
                // A footprint's closed outline is a cutout, and no part of the board's, when a
                // pad lies outside it or it has several.
                if (success && (b.outlines > 1 || copper_outside(fp, b))) {
                    if (collect_rings) b.append_to(cutouts);
                    continue;
                }
            }
            rest.insert(rest.end(), own.begin(), own.end());
        }
        if (rest.empty()) {
            if (!cutouts.empty()) out_.clipped.emplace();
            return success;
        }
        const Built b = convert(rest, true, error);
        if (collect_rings) {
            // BuildBoardPolygonOutlines subtracts even disjoint footprint
            // cutouts. They never create board material of their own.
            if (!cutouts.empty()) {
                PolySet board;
                b.append_to(board);
                try {
                    out_.clipped = polyset::combine(polyset::Op::Difference, board, polyset::simplify(std::move(cutouts)));
                } catch (const std::runtime_error&) {
                    throw ks::Unsupported{"footprint cutouts that could not be subtracted"};
                }
            }
            out_.outer_count = b.outlines;
            for (const auto& c : b.rings) {
                auto& ring = out_.rings.emplace_back();
                for (P p : c.points()) ring.push_back(vec(p));
            }
        }
        return b.ok;
    }

    std::string footprint_name(int i) const {
        const Footprint& fp = board_.footprints[idx(i)];
        return "footprint " + (fp.reference.empty() ? "at line " + std::to_string(fp.line) : fp.reference);
    }

    // isCopperOutside: whether a pad has no copper inside the outline, on some layer.
    bool copper_outside(int index, const Built& b) {
        const Footprint& fp = board_.footprints[idx(index)];
        std::vector<std::vector<Vec>> rings;
        for (const Chain& c : b.rings) {
            auto& r = rings.emplace_back();
            for (const P& p : c.points()) r.push_back(vec(p));
        }
        const Polygon outline(std::move(rings));
        bool unsure = false;
        for (int i = fp.first_pad; i < fp.first_pad + fp.pad_count; ++i)
            for (const PadCopper& c : board_.pads[idx(i)].copper) {
                const int in = pad_inside(c, outline);
                if (in < 0) return true;
                unsure = unsure || in == 0;
            }
        if (unsure)
            out_.not_checked.push_back(footprint_name(index) + "'s own outline only touches a pad: whether KiCad takes it as a cutout is not worked out");
        return false;
    }

    // 1: the pad's copper and the outline share an area, -1: they share none, 0: too close to
    // tell from KiCad's polygon of the pad (inside the exact shape by up to its error).
    int pad_inside(const PadCopper& copper, const Polygon& outline) const {
        const double unsure = max_error_ + 10.0;
        int best = -1;
        for (const PadPart& p : copper.parts) {
            const Polygon* poly = p.poly >= 0 ? &copper.polys[idx(p.poly)] : nullptr;
            const Closest c = poly       ? closest_polygons(*poly, outline)
                              : p.curved ? closest_arc_polygon(p.geom, outline)
                                         : closest_segment_polygon(p.a, p.b, outline);
            if (c.dist > p.radius + 10.0) continue;
            if (c.dist < p.radius - unsure || (poly && overlap(*poly, outline))) return 1;
            best = 0;
        }
        return best;
    }

    // Whether two polygons that touch share an area for certain: a corner of one is well inside
    // the other, or two edges cross with their ends well apart (over 10 nm).
    static bool overlap(const Polygon& p, const Polygon& q) {
        const auto well_inside = [](const Polygon& a, const Polygon& b) {
            for (std::size_t i = 0; i < a.edge_count(); ++i) {
                const Vec v = a.edge_a(i);
                if (!b.contains(v)) continue;
                double d = kNoLimit;
                for (std::size_t j = 0; j < b.edge_count(); ++j) d = std::min(d, closest_point_segment(v, b.edge_a(j), b.edge_b(j)).dist);
                if (d > 10) return true;
            }
            return false;
        };
        if (well_inside(p, q) || well_inside(q, p)) return true;
        for (std::size_t i = 0; i < p.edge_count(); ++i)
            for (std::size_t j = 0; j < q.edge_count(); ++j) {
                const Vec a = p.edge_a(i), b = p.edge_b(i), c = q.edge_a(j), d = q.edge_b(j);
                const auto across = [](Vec s, Vec e, Vec v, Vec w) {
                    const double len = length(e - s), h = cross(e - s, v - s), k = cross(e - s, w - s);
                    return h * k < 0 && std::min(std::abs(h), std::abs(k)) > 10 * len;
                };
                if (across(a, b, c, d) && across(c, d, a, b)) return true;
            }
        return false;
    }
};

}  // namespace

OutlineResult check_outline(const Board& board, int max_error, bool collect_rings) {
    // TestBoardOutlinesGraphicItems checks a circle's radius and compares
    // distinct contours. A single board circle is already closed. If the
    // circle and its chords fit KiCad's coordinates, no pairwise arithmetic
    // is needed, even outside the smaller range of our intersection tests.
    if (!collect_rings && board.outline.size() == 1) {
        const auto& g = board.outline.front();
        if (g.kind == OutlineGraphic::Kind::Circle && g.footprint < 0) {
            const double radius = std::round(length(g.b - g.a));
            const double error = std::max(max_error, kBuildError);
            const double extent = std::max(std::abs(g.a.x), std::abs(g.a.y)) + radius + error + g.width;
            if (radius > kSmallest && radius > error && extent <= std::numeric_limits<std::int32_t>::max()) return {};
        }
    }
    try {
        return OutlineTest(board, max_error).run(collect_rings);
    } catch (const ks::Unsupported& e) {
        OutlineResult r;
        r.not_checked.push_back(std::string("the board outline has ") + e.what);
        return r;
    }
}

// ---- nanoflann (thirdparty/nanoflann, KDTreeSingleIndexAdaptor in two dimensions) ----

namespace {
constexpr std::size_t kLeaf = 10;  // leaf_max_size
}

NearestEnds::NearestEnds(std::vector<P> points) : points_(std::move(points)), order_(points_.size()) {
    std::iota(order_.begin(), order_.end(), std::size_t{0});
    if (points_.empty()) return;
    for (int a = 0; a < 2; ++a) {
        root_.low[a] = root_.high[a] = at(0, a);
        for (std::size_t i = 1; i < order_.size(); ++i) {
            root_.low[a] = std::min(root_.low[a], at(i, a));
            root_.high[a] = std::max(root_.high[a], at(i, a));
        }
    }
    divide(0, order_.size(), root_);
}

// The coordinate of the point at place i of the order.
double NearestEnds::at(std::size_t i, int axis) const {
    const P& p = points_[order_[i]];
    return static_cast<double>(axis == 0 ? p.x : p.y);
}

// divideTree: the node's index; `box` becomes the box of its points.
int NearestEnds::divide(std::size_t from, std::size_t to, Range& box) {
    const auto self = nodes_.size();
    nodes_.emplace_back();
    if (to - from <= kLeaf) {
        nodes_[self].from = from;
        nodes_[self].to = to;
        for (int a = 0; a < 2; ++a) {
            box.low[a] = box.high[a] = at(from, a);
            for (std::size_t i = from + 1; i < to; ++i) {
                box.low[a] = std::min(box.low[a], at(i, a));
                box.high[a] = std::max(box.high[a], at(i, a));
            }
        }
        return static_cast<int>(self);
    }
    int axis = 0;
    double value = 0;
    const std::size_t middle = from + split(from, to - from, box, axis, value);
    Range left = box, right = box;
    left.high[axis] = value;
    right.low[axis] = value;
    const int l = divide(from, middle, left), r = divide(middle, to, right);
    Node& n = nodes_[self];
    n.child[0] = l;
    n.child[1] = r;
    n.axis = axis;
    n.low = left.high[axis];
    n.high = right.low[axis];
    for (int a = 0; a < 2; ++a) {
        box.low[a] = std::min(left.low[a], right.low[a]);
        box.high[a] = std::max(left.high[a], right.high[a]);
    }
    return static_cast<int>(self);
}

// middleSplit_ and planeSplit.
std::size_t NearestEnds::split(std::size_t from, std::size_t count, const Range& box, int& axis, double& value) {
    const double widest = std::max(box.high[0] - box.low[0], box.high[1] - box.low[1]);
    double max_spread = -1, low = 0, high = 0;
    for (int a = 0; a < 2; ++a) {
        if (box.high[a] - box.low[a] < (1 - 0.00001) * widest) continue;
        double lo = at(from, a), hi = lo;
        for (std::size_t i = 1; i < count; ++i) {
            lo = std::min(lo, at(from + i, a));
            hi = std::max(hi, at(from + i, a));
        }
        if (hi - lo <= max_spread) continue;
        axis = a;
        max_spread = hi - lo;
        low = lo;
        high = hi;
    }
    value = std::clamp((box.low[axis] + box.high[axis]) / 2, low, high);
    // Points under the value go left, then those equal to it: two passes from both ends.
    std::size_t left = 0;
    const auto pass = [&](auto stays_left) {
        std::size_t right = count - 1;
        for (;;) {
            while (left <= right && stays_left(at(from + left, axis))) ++left;
            while (right && left <= right && !stays_left(at(from + right, axis))) --right;
            if (left > right || !right) break;
            std::swap(order_[from + left], order_[from + right]);
            ++left;
            --right;
        }
        return left;
    };
    const std::size_t under = pass([&](double v) { return v < value; });
    const std::size_t up_to = pass([&](double v) { return v <= value; });
    if (under > count / 2) return under;
    return up_to < count / 2 ? up_to : count / 2;
}

struct NearestEnds::Search {
    double q[2];
    double side[2] = {0, 0};  // dists: the squared distance to the current box on each axis
    std::size_t k;
    std::vector<std::pair<double, std::size_t>> best;  // KNNResultSet

    double worst() const { return best.size() < k ? std::numeric_limits<double>::max() : best.back().first; }
    void add(double d, std::size_t i) {
        // After those at the same distance.
        const auto at = std::upper_bound(best.begin(), best.end(), d, [](double v, const auto& e) { return v < e.first; });
        best.insert(at, {d, i});
        if (best.size() > k) best.pop_back();
    }
};

void NearestEnds::search(Search& s, int node, double min_dist) const {
    const Node& n = nodes_[static_cast<std::size_t>(node)];
    if (n.child[0] < 0) {
        const double worst = s.worst();  // (read once, before the leaf)
        for (std::size_t i = n.from; i < n.to; ++i) {
            const double dx = s.q[0] - at(i, 0), dy = s.q[1] - at(i, 1), d = dx * dx + dy * dy;
            if (d < worst) s.add(d, order_[i]);
        }
        return;
    }
    const double v = s.q[n.axis], to_low = v - n.low, to_high = v - n.high;
    const int first = to_low + to_high < 0 ? 0 : 1;
    const double cut = first == 0 ? to_high * to_high : to_low * to_low;
    search(s, n.child[first], min_dist);
    const double before = s.side[n.axis];
    min_dist += cut - before;
    if (min_dist <= s.worst()) {
        s.side[n.axis] = cut;
        search(s, n.child[1 - first], min_dist);
        s.side[n.axis] = before;
    }
}

std::vector<std::size_t> NearestEnds::nearest(P p, std::size_t k) const {
    std::vector<std::size_t> out;
    if (points_.empty() || k == 0) return out;
    Search s;
    s.q[0] = static_cast<double>(p.x);
    s.q[1] = static_cast<double>(p.y);
    s.k = k;
    double d = 0;
    for (int a = 0; a < 2; ++a) {
        const double off = std::max({root_.low[a] - s.q[a], s.q[a] - root_.high[a], 0.0});
        s.side[a] = off * off;
        d += s.side[a];
    }
    search(s, 0, d);
    for (const auto& [dist, i] : s.best) out.push_back(i);
    return out;
}

}  // namespace hd
