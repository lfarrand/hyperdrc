// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for the creepage engine (docs/PLAN.md, items 14 and 15): any bytes become a
// board surface (outline, holes, slots, cutouts, a thickness, conductors and bridges on either
// face, sometimes barriers) and a limit. A network of the same conductors answers the same. A path found is no longer than the limit, its steps add up to its distance and
// join end to end, it is never shorter than the straight gap between the conductors in plan,
// the same input gives the same answer, a larger limit finds the same distance, and with
// nothing in the way on one face the distance is the straight gap. A conductor of several pieces
// is as near as the nearest pair of single pieces (item 100): copper that is cut off from a wall
// hides no other copper.
//   build-fuzz/fuzz/fuzz_creepage
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <vector>

#include "../src/creepage_board.hpp"
#include "hd/creepage.hpp"

namespace {
struct Bytes {
    const std::uint8_t* p;
    std::size_t n, i = 0;
    double coord() {  // in a +-32.768 mm box, on a whole um
        if (i + 2 > n) return 0;
        std::int16_t v = static_cast<std::int16_t>(p[i] | (p[i + 1] << 8));
        i += 2;
        return v * 1000.0;
    }
    double size() { return i < n ? (p[i++] % 64) * 50000.0 : 0; }
    int small(int m) { return i < n ? p[i++] % m : 0; }
};

hd::Vec pt(Bytes& b) { return {b.coord(), b.coord()}; }

std::vector<hd::Vec> poly(Bytes& b) {
    std::vector<hd::Vec> v(3 + static_cast<std::size_t>(b.small(4)));
    for (auto& q : v) q = pt(b);
    return v;
}

hd::creep::Piece piece(Bytes& b) {
    hd::creep::Piece p;
    p.face = b.small(2);
    if (b.small(4) == 0) {
        p.poly = poly(b);
    } else {
        p.a = pt(b);
        p.b = b.small(2) ? p.a : pt(b);
        p.r = b.size();
    }
    return p;
}

// The straight gap between two conductors' capsule cores (polygons: their edges): a lower bound.
double gap(const std::vector<hd::creep::Piece>& x, const std::vector<hd::creep::Piece>& y) {
    auto cores = [](const std::vector<hd::creep::Piece>& ps) {
        std::vector<hd::creep::Piece> out;
        for (const auto& p : ps) {
            if (p.poly.size() >= 3)
                for (std::size_t i = 0, j = p.poly.size() - 1; i < p.poly.size(); j = i++) out.push_back({p.poly[j], p.poly[i], 0, {}});
            else if (p.poly.empty()) out.push_back(p);
        }
        return out;
    };
    // A point of one conductor inside a polygon of the other: they overlap.
    auto inside = [](const std::vector<hd::Vec>& poly, hd::Vec p) {
        bool in = false;
        for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
            const hd::Vec a = poly[i], c = poly[j];
            if ((a.y > p.y) != (c.y > p.y) && p.x < (c.x - a.x) * (p.y - a.y) / (c.y - a.y) + a.x) in = !in;
        }
        return in;
    };
    for (const auto* pair : {&x, &y}) {
        const auto& other = pair == &x ? y : x;
        for (const auto& p : *pair)
            if (p.poly.size() >= 3)
                for (const auto& c : cores(other))
                    if (inside(p.poly, c.a) || inside(p.poly, c.b)) return 0;
    }
    double best = std::numeric_limits<double>::infinity();
    for (const auto& a : cores(x))
        for (const auto& c : cores(y)) best = std::min(best, std::max(0.0, hd::closest_segments(a.a, a.b, c.a, c.b).dist - a.r - c.r));
    return best;
}
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    Bytes b{data, size};
    hd::creep::Surface s;
    if (b.small(2)) s.outline = poly(b);
    s.thickness = b.small(5) * 400000.0;
    for (int k = b.small(5); k > 0; --k) {
        hd::creep::Obstacle o;
        if (b.small(3) == 0) {
            o.poly = poly(b);
        } else {
            o.a = pt(b);
            o.b = b.small(2) ? o.a : pt(b);
            o.r = b.size() + 1000;
        }
        s.obstacles.push_back(o);
    }
    for (int k = 1 + b.small(2); k > 0; --k) s.source.push_back(piece(b));
    for (int k = 1 + b.small(2); k > 0; --k) s.target.push_back(piece(b));
    for (int k = b.small(3); k > 0; --k) s.bridges.push_back({piece(b)});
    for (int k = b.small(3) == 2 ? 1 + b.small(2) : 0; k > 0; --k) s.barriers.emplace_back(pt(b), pt(b));
    const double limit = b.small(200) * 500000.0;
    s.min_groove_width = b.size();

    // Also exercise the physical union with crossing and degenerate
    // polygons. Keep the original search below as a test of raw obstacles.
    if (!s.obstacles.empty()) {
        hd::CreepBody body;
        if (!s.outline.empty()) {
            body.add_outline(s.outline, 0);
            body.malformed_outlines = 1;  // include the exterior in the union
        }
        body.holes.front() = s.obstacles;
        hd::merge_physical_cutouts(body);
        const auto n = body.outlines.size();
        if (body.outline_runs.size() != n || body.outline_beziers.size() != n ||
            body.outline_depth.size() != n || body.holes.size() != n + 1) std::abort();
        for (const auto& outline : body.outlines) {
            if (outline.size() < 3) std::abort();
            for (hd::Vec v : outline)
                if (!std::isfinite(v.x) || !std::isfinite(v.y)) std::abort();
        }
    }

    const hd::creep::Result r = hd::creep::shortest(s, limit);
    const hd::creep::Result again = hd::creep::shortest(s, limit);
    if (r.found != again.found || (r.found && r.distance != again.distance)) std::abort();
    // The same search through a network of every conductor gives the same answer.
    {
        std::vector<std::vector<hd::creep::Piece>> cs = {s.source, s.target};
        for (const auto& g : s.bridges) cs.push_back(g);
        const hd::creep::Network net(s, cs, limit);
        const hd::creep::Result n = net.shortest(0, 1, limit);
        if (n.found != r.found || (r.found && std::abs(n.distance - r.distance) > 1)) std::abort();
        // Without bridges, the others are neither crossed nor in the way (KiCad's model).
        hd::creep::Surface alone = s;
        alone.bridges.clear();
        const hd::creep::Result a = hd::creep::shortest(alone, limit);
        const hd::creep::Result na = net.shortest(0, 1, limit, false);
        if (na.found != a.found || (a.found && std::abs(na.distance - a.distance) > 1)) std::abort();
        if (a.found && r.found && r.distance > a.distance + 1) std::abort();  // bridges never lengthen
        // Built only for KiCad's searches from conductor 0: the same answers, and other
        // searches refused.
        {
            std::vector<std::pair<std::size_t, std::size_t>> only;
            for (std::size_t t = 1; t < cs.size(); ++t) only.emplace_back(t, 0);
            const hd::creep::Network kicad(s, cs, limit, only);
            for (std::size_t t = 1; t < cs.size(); ++t) {
                const hd::creep::Result x = kicad.shortest(0, t, limit, false), y = net.shortest(0, t, limit, false);
                if (x.found != y.found || x.distance != y.distance || x.path.size() != y.path.size() || x.target_piece != y.target_piece)
                    std::abort();
            }
            bool refused = false;
            try {
                (void)kicad.shortest(0, 1, limit, true);
            } catch (const std::logic_error&) {
                refused = true;
            }
            if (!refused && !cs[1].empty() && !cs[0].empty() && limit >= 0) std::abort();
        }
        // One search to many targets answers each exactly as its own search does.
        for (bool bridges : {true, false}) {
            std::vector<std::pair<std::size_t, double>> targets;
            for (std::size_t t = 1; t < cs.size(); ++t) targets.emplace_back(t, limit * static_cast<double>(1 + t % 3) / 3);
            targets.emplace_back(0, limit);  // itself: no answer
            const std::vector<hd::creep::Result> many = net.shortest(0, targets, bridges);
            if (many.size() != targets.size() || many.back().found) std::abort();
            for (std::size_t k = 0; k + 1 < targets.size(); ++k) {
                const hd::creep::Result one = net.shortest(0, targets[k].first, targets[k].second, bridges);
                const hd::creep::Result& m = many[k];
                if (one.found != m.found || one.distance != m.distance || one.path.size() != m.path.size() ||
                    one.source_piece != m.source_piece || one.target_piece != m.target_piece)
                    std::abort();
                for (std::size_t i = 0; i < one.path.size(); ++i)
                    if (hd::length(one.path[i].from - m.path[i].from) != 0 || hd::length(one.path[i].to - m.path[i].to) != 0) std::abort();
            }
        }
    }
    // Without bridges, a path between two conductors is a path between one piece of each. (A
    // barrier's end is no corner to turn at, so with barriers the least is not defined by pieces.)
    if (s.bridges.empty() && s.barriers.empty() && s.source.size() + s.target.size() > 2) {
        double best = std::numeric_limits<double>::infinity();
        for (const auto& x : s.source)
            for (const auto& y : s.target) {
                hd::creep::Surface one = s;
                one.source = {x};
                one.target = {y};
                if (const hd::creep::Result q = hd::creep::shortest(one, limit); q.found) best = std::min(best, q.distance);
            }
        const double mine = r.found ? r.distance : std::numeric_limits<double>::infinity();
        // At the limit itself one search may just miss what the other finds.
        if (std::min(mine, best) < limit - 2 && !(std::abs(mine - best) <= 2)) std::abort();
    }
    if (!r.found) return 0;
    if (r.source_piece < 0 || r.target_piece < 0) std::abort();
    if (!(r.distance >= 0) || r.distance > limit + 1) std::abort();
    double sum = 0;
    for (const auto& st : r.path) sum += st.length;
    if (std::abs(sum - r.distance) > 1e-6 * (1 + r.distance)) std::abort();
    for (std::size_t k = 1; k < r.path.size(); ++k)
        if (hd::length(r.path[k].from - r.path[k - 1].to) > 1) std::abort();
    if (s.bridges.empty() && r.distance < gap(s.source, s.target) - 1) std::abort();
    const hd::creep::Result wide = hd::creep::shortest(s, limit * 2 + 1);
    if (!wide.found || std::abs(wide.distance - r.distance) > 1) std::abort();
    bool one_face = true;
    for (const auto* g : {&s.source, &s.target})
        for (const auto& q : *g) one_face = one_face && q.face == s.source[0].face;
    // (A barrier can block the straight gap's own line and leave a longer one, so not then.)
    if (one_face && s.outline.empty() && s.obstacles.empty() && s.bridges.empty() && s.barriers.empty() &&
        std::abs(r.distance - gap(s.source, s.target)) > 1)
        std::abort();
    return 0;
}
