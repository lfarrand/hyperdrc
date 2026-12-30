// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for KiCad's creepage graph with a minimum groove width (docs/PLAN.md item 98:
// src/kicad_groove.cpp and its functions in src/kicad_creep.cpp). Any bytes become a board of a
// rectangle, cutouts, round holes, slots and arcs of the edge (also ones that overlap or are outside
// it), and copper of three nets. Each connection joins finite points, its weight is at least 0 or
// not a number (as in KiCad), and it is the same twice. The distance between two nets is the same
// twice and in a new network, is not more than the target, and is the sum of its steps.
//   build-fuzz/fuzz/fuzz_kicad_groove
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <numbers>
#include <utility>
#include <vector>

#include "kicad_groove.hpp"

namespace {
namespace kc = hd::creep::kicad;
using hd::Vec;

struct Bytes {
    const std::uint8_t* p;
    std::size_t n, i = 0;
    double coord() {  // in a +-3.2768 mm box, on a whole 100 nm
        if (i + 2 > n) return 0;
        const auto v = static_cast<std::int16_t>(p[i] | (p[i + 1] << 8));
        i += 2;
        return v * 100.0;
    }
    int small(int m) { return i < n ? p[i++] % m : 0; }
    double size() { return small(64) * 10000.0; }
    double fine() { return 1000.0 + small(100) * 1000.0; }  // 1 to 100 um: about KiCad's limits
};

Vec pt(Bytes& b) {
    const double x = b.coord();
    return {x, b.coord()};
}

void twice(const std::vector<kc::Connection>& v, const std::vector<kc::Connection>& again) {
    if (v.size() != again.size()) std::abort();
    for (std::size_t k = 0; k < v.size(); ++k) {
        const kc::Connection &c = v[k], &d = again[k];
        if (!std::isfinite(c.a1.x) || !std::isfinite(c.a1.y) || !std::isfinite(c.a2.x) || !std::isfinite(c.a2.y)) std::abort();
        if (c.a1.x != d.a1.x || c.a1.y != d.a1.y || c.a2.x != d.a2.x || c.a2.y != d.a2.y) std::abort();
        if (std::isnan(c.weight) ? !std::isnan(d.weight) : c.weight != d.weight || c.weight < 0) std::abort();
    }
}

kc::EdgeItem side(Vec a, Vec b) {
    kc::EdgeItem e;
    e.points = {a, b};
    e.sides = {{a, b}};
    return e;
}

std::vector<Vec> rect(Vec a, Vec b) { return {a, {b.x, a.y}, b, {a.x, b.y}}; }

void polygon(kc::GrooveBoard& board, const std::vector<Vec>& points, bool outer) {
    kc::EdgeItem e;
    e.kind = kc::EdgeItem::Kind::Polygon;
    e.points = points;
    for (std::size_t i = 0; i < points.size(); ++i) e.sides.emplace_back(points[i], points[(i + 1) % points.size()]);
    board.items.push_back(e);
    board.loops.push_back({points, outer, outer ? -1 : 0});
}

kc::EdgeItem edge_arc(Vec centre, double r, double from, double to) {
    auto at = [&](double degrees) {
        const double t = degrees * std::numbers::pi / 180;
        return Vec{std::round(centre.x + r * std::cos(t)), std::round(centre.y + r * std::sin(t))};
    };
    kc::EdgeItem e;
    e.kind = kc::EdgeItem::Kind::Arc;
    e.arc = kc::edge_arc(centre, at(from), at(to));
    e.points = {e.arc.p0, e.arc.p1};
    return e;
}

hd::creep::Piece copper(Bytes& b) {
    hd::creep::Piece q;
    switch (b.small(4)) {
        case 0:
            q.a = q.b = pt(b);
            q.r = b.size();
            break;
        case 1: {
            const Vec a = pt(b);
            q.poly = rect(a, {a.x + 1000 + b.size(), a.y + 1000 + b.size()});
            break;
        }
        case 2:
            q.kicad_arc = true;
            q.a = pt(b);
            q.arc = kc::arc_of_track(q.a, pt(b), q.b = pt(b), b.size());
            q.r = q.arc.width / 2 + 2 * q.arc.r;
            break;
        default:
            q.a = pt(b);
            q.b = pt(b);
            q.r = b.size() / 2;
            q.stroke = true;
    }
    return q;
}
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    Bytes b{data, size};
    // A width of 0.001 to 0.1 mm, or a large one (the square is then more than 32 bits).
    kc::GrooveBoard board;
    board.width = b.small(2) ? b.fine() : 50000.0 * (1 + b.small(100));
    board.max_weight = 100000.0 * (1 + b.small(60));
    polygon(board, rect({-3.2e6, -3.2e6}, {3.2e6, 3.2e6}), true);
    std::vector<kc::Circle> circles;
    std::vector<hd::creep::KicadArc> arcs;
    std::vector<Vec> points;
    for (int left = 1 + b.small(5); left > 0; --left) {
        const Vec at = pt(b);
        switch (b.small(4)) {
            case 0:
                polygon(board, rect(at, {at.x + b.fine(), at.y + 1000 + b.size()}), false);
                points.push_back(at);
                break;
            case 1: {
                kc::EdgeItem e;
                e.kind = kc::EdgeItem::Kind::Circle;
                e.circle = {at, b.small(2) ? b.fine() / 2 : 1000 + b.size()};
                board.items.push_back(e);
                board.loops.push_back({kc::cutout_polygon(at, e.circle.r), false, 0});
                circles.push_back(e.circle);
                break;
            }
            case 2: {
                const Vec to = pt(b);
                const double r = b.fine() / 2;
                if (at.x == to.x && at.y == to.y) break;
                const kc::SlotWall w = kc::slot_wall(at, to, r);
                board.items.push_back(side(w.side1.first, w.side1.second));
                board.items.push_back(side(w.side2.first, w.side2.second));
                for (const hd::creep::KicadArc& end : {w.end_a, w.end_b}) {
                    kc::EdgeItem e;
                    e.kind = kc::EdgeItem::Kind::Arc;
                    e.arc = end;
                    e.points = {end.p0, end.p1};
                    board.items.push_back(e);
                    arcs.push_back(end);
                }
                board.loops.push_back({kc::hole_polygon(at, to, r), false, -1});
                break;
            }
            default: {
                const double r = 1000 + b.size(), from = b.small(24) * 15.0, turn = 15.0 * (1 + b.small(23));
                board.items.push_back(edge_arc(at, r, from, from + turn));
                arcs.push_back(board.items.back().arc);
            }
        }
    }
    const double most = board.max_weight;
    for (const auto& c : circles) {
        for (const auto& d : circles) twice(kc::edge_circle_circle(c, d, most), kc::edge_circle_circle(c, d, most));
        for (const auto& a : arcs) twice(kc::edge_circle_arc(c, a, most), kc::edge_circle_arc(c, a, most));
        for (Vec p : points) twice(kc::edge_point_circle(p, c, most), kc::edge_point_circle(p, c, most));
    }
    for (const auto& a : arcs) {
        for (const auto& d : arcs) twice(kc::edge_arc_arc(a, d, most), kc::edge_arc_arc(a, d, most));
        for (Vec p : points) twice(kc::edge_point_arc(p, a, most), kc::edge_point_arc(p, a, most));
    }
    for (Vec p : points)
        for (Vec q : points) twice(kc::edge_point_point(p, q, most), kc::edge_point_point(p, q, most));

    std::vector<std::vector<hd::creep::Piece>> nets(3);
    for (int left = 3 + b.small(4), k = 0; k < left; ++k) nets[static_cast<std::size_t>(k % 3)].push_back(copper(b));
    std::vector<std::pair<Vec, Vec>> barriers;
    if (b.small(2)) {
        const Vec a = pt(b);
        barriers.emplace_back(a, pt(b));
    }
    const bool one_target = b.small(2);
    const auto edge = std::make_shared<const kc::GrooveEdge>(board);
    kc::GrooveNetwork net(edge, barriers, nets, most, one_target);
    kc::GrooveNetwork fresh(std::make_shared<const kc::GrooveEdge>(board), barriers, nets, most, one_target);
    for (const auto& [from, to] : {std::pair<std::size_t, std::size_t>{0, 1}, {0, 2}, {1, 2}}) {
        const double target = most * (1 + b.small(4)) / 4;
        const hd::creep::Result r = net.shortest(from, to, target);
        const hd::creep::Result again = net.shortest(from, to, target), other = fresh.shortest(from, to, target);
        for (const auto* x : {&again, &other})
            if (x->found != r.found || (r.found && x->distance != r.distance)) std::abort();
        if (!r.found) continue;
        if (!(r.distance >= 0) || r.distance > target + 1 || r.path.empty()) std::abort();
        double sum = 0;
        for (const auto& st : r.path) sum += st.length;
        if (std::abs(sum - r.distance) > 1e-6 * (1 + r.distance)) std::abort();
    }
    return 0;
}
