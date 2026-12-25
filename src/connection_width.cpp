// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "connection_width.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <tuple>

#include "track_checks.hpp"

namespace hd {
namespace {
using polyset::Point;
using polyset::Ring;

// KiCad VERTEX_SET. Interleave the two 15-bit coordinates. Ties in distance
// are decided by the search order, first up, then down in Morton order.
std::uint32_t spread(double v, double lo, double hi) {
    auto x = static_cast<std::uint32_t>(std::clamp((v - lo) / (hi - lo), 0.0, 1.0) * 32767);
    x = (x | (x << 8)) & 0x00ff00ffu;
    x = (x | (x << 4)) & 0x0f0f0f0fu;
    x = (x | (x << 2)) & 0x33333333u;
    return (x | (x << 1)) & 0x55555555u;
}

Vec vec(Point p) { return {static_cast<double>(p.x), static_cast<double>(p.y)}; }

double area(Vec a, Vec b, Vec c) {
    return (b.y - a.y) * (c.x - b.x) - (b.x - a.x) * (c.y - b.y);
}

struct Vertex {
    Vec p;
    std::size_t prev, next, rank = 0;
    std::uint32_t z = 0;
    bool used = false;
};

}  // namespace

std::vector<Neck> copper_necks(const Ring& ring, double limit) {
    const auto n = ring.size();
    if (n < 3 || limit <= 0) return {};
    Vec lo = vec(ring.front()), hi = lo;
    double winding = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const Vec a = vec(ring[i]), b = vec(ring[(i + 1) % n]);
        winding += (b.x - a.x) * (b.y + a.y);
        lo = {std::min(a.x, lo.x), std::min(a.y, lo.y)};
        hi = {std::max(a.x, hi.x), std::max(a.y, hi.y)};
    }
    if (lo.x == hi.x || lo.y == hi.y) return {};
    auto morton = [&](double x, double y) { return spread(x, lo.x, hi.x) | (spread(y, lo.y, hi.y) << 1); };
    std::vector<Vertex> v(n);
    std::vector<std::size_t> order(n);
    std::iota(order.begin(), order.end(), std::size_t{0});
    for (std::size_t i = 0; i < n; ++i) {
        const Vec p = vec(ring[i]);
        v[i] = {p, (i + n - 1) % n, (i + 1) % n, 0, morton(p.x, p.y)};
        if (winding > 0) std::swap(v[i].prev, v[i].next);
    }
    std::sort(order.begin(), order.end(), [&](auto a, auto b) {
        return std::tie(v[a].z, ring[a], a) < std::tie(v[b].z, ring[b], b);
    });
    for (std::size_t k = 0; k < n; ++k) v[order[k]].rank = k;

    // Follow the original boundary at the two ends of a fracture. KiCad
    // uses different tests for forward and backward steps.
    auto step = [&](std::size_t i, bool forward) {
        const auto j = forward ? v[i].next : v[i].prev;
        if (ring[i].y == ring[j].y) {
            for (auto k : {v[i].rank + 1, v[i].rank - 1}) {
                if (k >= n || ring[order[k]] != ring[i]) continue;
                const Vertex& twin = v[order[k]];
                if (!forward) return twin.prev;
                if (ring[j] == ring[twin.prev]) return twin.next;
            }
        }
        return j;
    };
    auto inside = [&](std::size_t i, std::size_t j) {
        const Vec a = v[i].p, b = v[j].p, prev = v[step(i, false)].p, next = v[step(i, true)].p;
        if (area(prev, a, next) < 0) return area(a, b, next) >= 0 && area(a, prev, b) >= 0;
        return area(a, b, prev) < 0 || area(a, next, b) < 0;
    };
    auto substantial = [&](std::size_t a, std::size_t b) {
        for (bool forward : {true, false}) {
            bool x = false, y = false;
            auto i = step(a, forward);
            std::size_t count = 0;
            while (ring[i] != ring[b] && ring[i] != ring[a] && !(x && y)) {
                if (++count >= n) return false;
                x |= std::abs(v[i].p.x - v[a].p.x) > limit;
                y |= std::abs(v[i].p.y - v[a].p.y) > limit;
                i = step(i, forward);
            }
            if (ring[i] != ring[a] && !(x && y)) return false;
        }
        return true;
    };

    std::vector<Neck> out;
    const auto root = winding > 0 ? n - 1 : 0;
    for (auto i = v[root].next; i != root; i = v[i].next) {
        if (v[i].used || inside(v[i].prev, v[i].next)) continue;
        const Vec p = v[i].p;
        const auto low = morton(p.x - limit, p.y - limit), high = morton(p.x + limit, p.y + limit);
        auto match = n;
        double best = limit * limit;
        auto test = [&](std::size_t j) {
            if (i + 1 == j || j + 1 == i) return;
            const Vec d = v[j].p - p;
            const double squared = d.x * d.x + d.y * d.y;
            if (squared > 0 && squared < best && inside(j, i) && substantial(j, i) && substantial(i, j)) {
                best = squared;
                match = j;
            }
        };
        for (auto k = v[i].rank + 1; k < n && v[order[k]].z <= high; ++k) test(order[k]);
        for (auto k = v[i].rank; k > 0 && v[order[k - 1]].z >= low; --k) test(order[k - 1]);
        // Test for reuse only after the nearest point has been selected.
        if (match == n || v[match].used) continue;
        out.push_back({p, v[match].p});
        for (auto k : {i, match}) v[k].used = v[v[k].prev].used = v[v[k].next].used = true;
    }
    return out;
}

}  // namespace hd
