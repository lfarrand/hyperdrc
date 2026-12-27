// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "connection_width.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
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

// The search visits at most nine cells. Collisions in the hash table
// only add candidates. The exact distance test rejects distant vertices.
struct Vertex {
    std::uint32_t prev, next;
    std::uint32_t step_prev, step_next;
    std::uint8_t used = 0;
    std::uint8_t convex = 0;
};

struct CellNode {
    std::int32_t x, y;
    std::uint32_t idx;
};

int quadrant(std::int64_t dx, std::int64_t dy) {
    if (dy >= 0) return dx > 0 ? 0 : (dy > 0 ? 1 : 2);
    return dx < 0 ? 2 : 3;
}

}  // namespace

std::vector<Neck> copper_necks(const Ring& ring, double limit) {
    const auto n = ring.size();
    if (n < 3 || !(limit > 0)) return {};
    std::int32_t minx = ring[0].x, maxx = minx, miny = ring[0].y, maxy = miny;
    double winding = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const Point a = ring[i], b = ring[i + 1 == n ? 0 : i + 1];
        winding += (static_cast<double>(b.x) - a.x) * (static_cast<double>(b.y) + a.y);
        minx = std::min(minx, a.x);
        maxx = std::max(maxx, a.x);
        miny = std::min(miny, a.y);
        maxy = std::max(maxy, a.y);
    }
    if (minx == maxx || miny == maxy) return {};

    // Strictly convex simple polygons (turning number 1, no duplicate or
    // reflex vertices) have locallyInside(prev, next) true at every vertex,
    // so KiCad rejects every vertex before searching for a match.
    const std::int64_t span_x = static_cast<std::int64_t>(maxx) - minx;
    const std::int64_t span_y = static_cast<std::int64_t>(maxy) - miny;
    if (winding != 0 && span_x <= 1000000000 && span_y <= 1000000000) {
        bool convex = true;
        int total_dq = 0;
        const bool cw = winding > 0;
        for (std::size_t i = 0; i < n; ++i) {
            const Point p = ring[i ? i - 1 : n - 1];
            const Point a = ring[i];
            const Point q = ring[i + 1 == n ? 0 : i + 1];
            const std::int64_t ux = static_cast<std::int64_t>(a.x) - p.x;
            const std::int64_t uy = static_cast<std::int64_t>(a.y) - p.y;
            const std::int64_t vx = static_cast<std::int64_t>(q.x) - a.x;
            const std::int64_t vy = static_cast<std::int64_t>(q.y) - a.y;
            const std::int64_t cross_uv = ux * vy - uy * vx;
            if (cw ? (cross_uv >= 0) : (cross_uv <= 0)) {
                convex = false;
                break;
            }
            const Vec vp = vec(cw ? q : p), va = vec(a), vq = vec(cw ? p : q);
            if (!(area(vp, va, vq) < 0)) {
                convex = false;
                break;
            }
            const int qu = quadrant(ux, uy), qv = quadrant(vx, vy);
            total_dq += cw ? ((qu - qv) & 3) : ((qv - qu) & 3);
        }
        if (convex && total_dq == 4) return {};
    }

    const Vec lo{static_cast<double>(minx), static_cast<double>(miny)};
    const Vec hi{static_cast<double>(maxx), static_cast<double>(maxy)};
    // A power of two at least radius so every query touches at most 2x2..3x3 cells with cheap shifts.
    const auto radius = static_cast<std::int64_t>(std::ceil(std::min(limit, static_cast<double>(UINT32_MAX))));
    const auto shift = std::bit_width(static_cast<std::uint64_t>(radius));
    const auto cell = [shift](std::int64_t x) { return x >> shift; };
    const auto n32 = static_cast<std::uint32_t>(n);
    const std::size_t nbuckets = std::bit_ceil(n * 2);
    const std::size_t mask = nbuckets - 1;
    const auto bucket = [mask](std::int64_t x, std::int64_t y) {
        return ((static_cast<std::uint64_t>(x) * 0x9e3779b1u) ^
                (static_cast<std::uint64_t>(y) * 0x85ebca77u)) & mask;
    };

    // Build contiguous CSR hash buckets (decreasing index order per bucket)
    // for cache-friendly 3x3 cell scans without pointer chasing.
    std::vector<std::uint32_t> offset(nbuckets + 1, 0);
    std::vector<std::uint32_t> b_of(n);
    for (std::uint32_t i = 0; i < n32; ++i) {
        const auto h = static_cast<std::uint32_t>(bucket(cell(ring[i].x), cell(ring[i].y)));
        b_of[i] = h;
        ++offset[h + 1];
    }
    for (std::size_t h = 0; h < nbuckets; ++h) offset[h + 1] += offset[h];
    std::vector<CellNode> nodes(n);
    {
        std::vector<std::uint32_t> cursor(offset.begin(), offset.begin() + static_cast<std::ptrdiff_t>(nbuckets));
        // Fill in decreasing index order to preserve chain order for twin lookup.
        for (std::uint32_t i = n32; i-- > 0;) {
            const auto pos = cursor[b_of[i]]++;
            nodes[pos] = {ring[i].x, ring[i].y, i};
        }
    }

    // Precompute oriented links, bridge-aware step_prev/step_next, and convexity.
    std::vector<Vertex> v(n);
    const bool cw = winding > 0;
    for (std::uint32_t i = 0; i < n32; ++i) {
        std::uint32_t prev = i ? i - 1 : n32 - 1;
        std::uint32_t next = i + 1 == n32 ? 0u : i + 1;
        if (cw) std::swap(prev, next);
        v[i].prev = prev;
        v[i].next = next;
        v[i].step_prev = prev;
        v[i].step_next = next;
    }
    // Follow the original boundary at the two ends of a fracture. KiCad
    // uses different tests for forward and backward steps.
    for (std::uint32_t i = 0; i < n32; ++i) {
        const std::uint32_t prev = v[i].prev, next = v[i].next;
        const bool horz_prev = ring[i].y == ring[prev].y;
        const bool horz_next = ring[i].y == ring[next].y;
        if (!horz_prev && !horz_next) continue;
        const auto h = b_of[i];
        const std::uint32_t b0 = offset[h], b1 = offset[h + 1];
        if (b1 - b0 <= 1) continue;
        std::uint32_t after = n32, before = n32;
        for (std::uint32_t p = b0; p < b1; ++p) {
            if (nodes[p].x != ring[i].x || nodes[p].y != ring[i].y) continue;
            const std::uint32_t k = nodes[p].idx;
            if (k > i) after = k;
            if (k < i) {
                before = k;
                break;
            }
        }
        if (after == n32 && before == n32) continue;
        if (horz_prev) {
            for (std::uint32_t k : {after, before}) {
                if (k != n32) {
                    v[i].step_prev = v[k].prev;
                    break;
                }
            }
        }
        if (horz_next) {
            for (std::uint32_t k : {after, before}) {
                if (k != n32 && ring[next] == ring[v[k].prev]) {
                    v[i].step_next = v[k].next;
                    break;
                }
            }
        }
    }
    for (std::uint32_t i = 0; i < n32; ++i) {
        v[i].convex = area(vec(ring[v[i].step_prev]), vec(ring[i]), vec(ring[v[i].step_next])) < 0 ? 1 : 0;
    }

    // Morton order only decides equal distances. Look upwards first,
    // then downwards. Equal coordinates occur together in index order.
    const auto key = [&](std::uint32_t i) {
        const Point p = ring[i];
        const auto z = spread(p.x, lo.x, hi.x) | (spread(p.y, lo.y, hi.y) << 1);
        return std::tuple{z, p, static_cast<std::size_t>(i)};
    };
    const auto earlier = [&](std::uint32_t i, std::uint32_t j, std::uint32_t old) {
        const auto a = key(i), b = key(j), c = key(old);
        if (a < b) return c < a || b < c;
        return c < a && c < b;
    };

    auto inside = [&](std::uint32_t i, std::uint32_t j) {
        const Vec a = vec(ring[i]), b = vec(ring[j]);
        const Vec prev = vec(ring[v[i].step_prev]), next = vec(ring[v[i].step_next]);
        if (v[i].convex) return area(a, b, next) >= 0 && area(a, prev, b) >= 0;
        return area(a, b, prev) < 0 || area(a, next, b) < 0;
    };
    auto substantial = [&](std::uint32_t a, std::uint32_t b) {
        for (bool forward : {true, false}) {
            bool x = false, y = false;
            auto i = forward ? v[a].step_next : v[a].step_prev;
            std::size_t count = 0;
            while (ring[i] != ring[b] && ring[i] != ring[a] && !(x && y)) {
                if (++count >= n) return false;
                x |= std::abs(static_cast<double>(ring[i].x) - ring[a].x) > limit;
                y |= std::abs(static_cast<double>(ring[i].y) - ring[a].y) > limit;
                i = forward ? v[i].step_next : v[i].step_prev;
            }
            if (ring[i] != ring[a] && !(x && y)) return false;
        }
        return true;
    };

    std::vector<Neck> out;
    const auto root = cw ? n32 - 1 : 0u;
    const double limit2 = limit * limit;
    const bool exact_i64 = radius <= 67000000;  // 2 * radius^2 < 2^53: exact match to IEEE-754 double
    const std::int64_t limit2_i64 = exact_i64 ? static_cast<std::int64_t>(std::floor(limit2)) : 0;
    const bool limit2_is_int = exact_i64 && static_cast<double>(limit2_i64) == limit2;
    const auto u_two_r = static_cast<std::uint64_t>(radius) * 2;
    for (auto i = v[root].next; i != root; i = v[i].next) {
        if (v[i].used || inside(v[i].prev, v[i].next)) continue;
        const Point pi = ring[i];
        const Vec p = vec(pi);
        auto match = n32;
        double best = limit2;
        std::int64_t best_i64 = limit2_i64;
        const std::uint32_t j_lo = i ? i - 1 : 0u;
        const std::uint32_t j_span = i ? 2u : 1u;
        const auto y0 = cell(static_cast<std::int64_t>(pi.y) - radius);
        const auto y1 = cell(static_cast<std::int64_t>(pi.y) + radius);
        const auto x0 = cell(static_cast<std::int64_t>(pi.x) - radius);
        const auto x1 = cell(static_cast<std::int64_t>(pi.x) + radius);
        for (auto y = y0; y <= y1; ++y) {
            const std::uint64_t y_hash = static_cast<std::uint64_t>(y) * 0x85ebca77u;
            for (auto x = x0; x <= x1; ++x) {
                const auto h = ((static_cast<std::uint64_t>(x) * 0x9e3779b1u) ^ y_hash) & mask;
                const std::uint32_t b0 = offset[h], b1 = offset[h + 1];
                for (std::uint32_t pos = b0; pos < b1; ++pos) {
                    const CellNode& nd = nodes[pos];
                    const std::int64_t dx = static_cast<std::int64_t>(nd.x) - pi.x;
                    if (static_cast<std::uint64_t>(dx + radius) > u_two_r) continue;
                    const std::int64_t dy = static_cast<std::int64_t>(nd.y) - pi.y;
                    if (static_cast<std::uint64_t>(dy + radius) > u_two_r) continue;
                    const std::uint32_t j = nd.idx;
                    // Consecutive input indices share an edge. Keep the
                    // closing pair, as in KiCad's search by input index.
                    if (j - j_lo <= j_span) continue;
                    if (exact_i64) {
                        const std::int64_t sq = dx * dx + dy * dy;
                        if (sq <= 0 || sq > best_i64) continue;
                        if (sq == best_i64 && (match == n32 ? limit2_is_int : !earlier(i, j, match))) continue;
                        if (inside(j, i) && substantial(j, i) && substantial(i, j)) {
                            best_i64 = sq;
                            match = j;
                        }
                    } else {
                        const double ddx = static_cast<double>(dx), ddy = static_cast<double>(dy);
                        const double squared = ddx * ddx + ddy * ddy;
                        if (squared <= 0 || squared > best) continue;
                        if (squared == best && (match == n32 || !earlier(i, j, match))) continue;
                        if (inside(j, i) && substantial(j, i) && substantial(i, j)) {
                            best = squared;
                            match = j;
                        }
                    }
                }
            }
        }
        // Test for reuse only after the nearest point has been selected.
        if (match == n32 || v[match].used) continue;
        out.push_back({p, vec(ring[match])});
        for (auto k : {i, match}) v[k].used = v[v[k].prev].used = v[v[k].next].used = 1;
    }
    return out;
}

}  // namespace hd
