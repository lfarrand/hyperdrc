// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/polygon.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace hd {

namespace {

// Polygons with more edges than this get an index.
constexpr std::size_t kIndexAbove = 48;

void grow(BBox& b, Vec p) {
    b.minx = std::min(b.minx, p.x);
    b.miny = std::min(b.miny, p.y);
    b.maxx = std::max(b.maxx, p.x);
    b.maxy = std::max(b.maxy, p.y);
}

BBox edge_box(Vec a, Vec b) { return segment_box(a, b, 0); }

BBox grown(const BBox& b, double r) { return {b.minx - r, b.miny - r, b.maxx + r, b.maxy + r}; }

void keep_min(Closest& best, const Closest& c) {
    if (c.dist < best.dist) best = c;
}

Closest swapped(const Closest& c) { return {c.dist, c.pb, c.pa}; }

Closest overlap_at(Vec p) { return {0.0, p, p}; }

Closest none() { return {kNoLimit, {}, {}}; }

}  // namespace

Polygon::Polygon(std::vector<std::vector<Vec>> rings) : rings_(std::move(rings)) {
    std::size_t count = 0;
    for (const auto& ring : rings_)
        if (ring.size() > 1) count += ring.size();
    edges_.reserve(count);
    bool first = true;
    for (const auto& r : rings_) {
        for (std::size_t i = 0; i < r.size(); ++i) {
            const Vec& a = r[i];
            const Vec& b = r[(i + 1) % r.size()];
            if (r.size() > 1) edges_.push_back({a, b});
            if (first) {
                box_ = {a.x, a.y, a.x, a.y};
                first = false;
            }
            grow(box_, a);
        }
    }
    if (edges_.size() > kIndexAbove) build_index();
}

// PAD::buildEffectiveShape selects SHAPE_RECT after it turns and rounds the
// four corners. Even a small rotation can leave the sides on the axes.
bool Polygon::axis_rectangle() const {
    if (rings_.size() != 1 || edges_.size() != 4) return false;
    const auto& p = rings_[0];
    return (p[0].y == p[1].y && p[1].x == p[2].x && p[2].y == p[3].y && p[3].x == p[0].x) ||
           (p[0].x == p[1].x && p[1].y == p[2].y && p[2].x == p[3].x && p[3].y == p[0].y);
}

void Polygon::build_index() {
    auto ix = std::make_shared<Index>();
    const double w = box_.maxx - box_.minx, h = box_.maxy - box_.miny;
    const double n = static_cast<double>(edges_.size());
    // About two edges per cell along the boundary: cell side ~ perimeter / n.
    double perimeter = 0;
    for (const auto& e : edges_) perimeter += length(e.b - e.a);
    ix->cell = std::max({perimeter / n * 2, std::max(w, h) / 4096, 1.0});
    ix->nx = static_cast<std::size_t>(std::floor(w / ix->cell)) + 1;
    ix->ny = static_cast<std::size_t>(std::floor(h / ix->cell)) + 1;
    while (static_cast<double>(ix->nx) * static_cast<double>(ix->ny) > 8 * n + 64) {
        ix->cell *= 2;
        ix->nx = static_cast<std::size_t>(std::floor(w / ix->cell)) + 1;
        ix->ny = static_cast<std::size_t>(std::floor(h / ix->cell)) + 1;
    }
    auto cx = [&](double x) {
        return static_cast<std::size_t>(std::clamp(std::floor((x - box_.minx) / ix->cell), 0.0, static_cast<double>(ix->nx - 1)));
    };
    auto cy = [&](double y) {
        return static_cast<std::size_t>(std::clamp(std::floor((y - box_.miny) / ix->cell), 0.0, static_cast<double>(ix->ny - 1)));
    };
    const std::size_t ncell = ix->nx * ix->ny;
    ix->cell_start.assign(ncell + 1, 0);
    std::vector<std::uint32_t> fill;
    for (int pass = 0; pass < 2; ++pass) {
        if (pass == 1) {
            for (std::size_t c = 0; c < ncell; ++c) ix->cell_start[c + 1] += ix->cell_start[c];
            ix->cell_edges.resize(ix->cell_start.back());
            fill.assign(ix->cell_start.begin(), ix->cell_start.end() - 1);
        }
        for (std::size_t i = 0; i < edges_.size(); ++i) {
            BBox b = edge_box(edges_[i].a, edges_[i].b);
            for (std::size_t y = cy(b.miny); y <= cy(b.maxy); ++y)
                for (std::size_t x = cx(b.minx); x <= cx(b.maxx); ++x) {
                    std::size_t c = y * ix->nx + x;
                    if (pass == 0) ++ix->cell_start[c + 1];
                    else ix->cell_edges[fill[c]++] = static_cast<std::uint32_t>(i);
                }
        }
    }
    // Bands for point-in-polygon: about sqrt(n) of them.
    ix->nbands = std::max<std::size_t>(1, static_cast<std::size_t>(std::sqrt(n)));
    ix->band = std::max(h / static_cast<double>(ix->nbands), 1.0);
    ix->nbands = static_cast<std::size_t>(std::floor(h / ix->band)) + 1;
    auto band_of = [&](double y) {
        return static_cast<std::size_t>(std::clamp(std::floor((y - box_.miny) / ix->band), 0.0, static_cast<double>(ix->nbands - 1)));
    };
    ix->band_start.assign(ix->nbands + 1, 0);
    for (int pass = 0; pass < 2; ++pass) {
        if (pass == 1) {
            for (std::size_t c = 0; c < ix->nbands; ++c) ix->band_start[c + 1] += ix->band_start[c];
            ix->band_edges.resize(ix->band_start.back());
            fill.assign(ix->band_start.begin(), ix->band_start.end() - 1);
        }
        for (std::size_t i = 0; i < edges_.size(); ++i) {
            const Edge& e = edges_[i];
            if (e.a.y == e.b.y) continue;  // a horizontal edge never crosses a horizontal ray
            for (std::size_t bnd = band_of(std::min(e.a.y, e.b.y)); bnd <= band_of(std::max(e.a.y, e.b.y)); ++bnd) {
                if (pass == 0) ++ix->band_start[bnd + 1];
                else ix->band_edges[fill[bnd]++] = static_cast<std::uint32_t>(i);
            }
        }
    }
    index_ = std::move(ix);
}

void Polygon::edges_near(const BBox& q, std::vector<std::uint32_t>& out) const {
    out.clear();
    if (!q.overlaps(box_)) return;
    if (!index_) {
        for (std::size_t i = 0; i < edges_.size(); ++i)
            if (edge_box(edges_[i].a, edges_[i].b).overlaps(q)) out.push_back(static_cast<std::uint32_t>(i));
        return;
    }
    const Index& ix = *index_;
    auto cx = [&](double x) {
        return static_cast<std::size_t>(std::clamp(std::floor((x - box_.minx) / ix.cell), 0.0, static_cast<double>(ix.nx - 1)));
    };
    auto cy = [&](double y) {
        return static_cast<std::size_t>(std::clamp(std::floor((y - box_.miny) / ix.cell), 0.0, static_cast<double>(ix.ny - 1)));
    };
    for (std::size_t y = cy(q.miny); y <= cy(q.maxy); ++y)
        for (std::size_t x = cx(q.minx); x <= cx(q.maxx); ++x) {
            std::size_t c = y * ix.nx + x;
            for (std::uint32_t k = ix.cell_start[c]; k < ix.cell_start[c + 1]; ++k) {
                std::uint32_t e = ix.cell_edges[k];
                if (edge_box(edges_[e].a, edges_[e].b).overlaps(q)) out.push_back(e);
            }
        }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
}

bool Polygon::contains(Vec p) const {
    if (edges_.empty() || p.x < box_.minx || p.x > box_.maxx || p.y < box_.miny || p.y > box_.maxy) return false;
    bool inside = false;
    // On the boundary counts as inside.
    auto on_edge = [&](const Edge& e) {
        if (p.x < std::min(e.a.x, e.b.x) || p.x > std::max(e.a.x, e.b.x) || p.y < std::min(e.a.y, e.b.y) ||
            p.y > std::max(e.a.y, e.b.y))
            return false;
        return cross(e.b - e.a, p - e.a) == 0;
    };
    auto test = [&](const Edge& e) {
        // Most edges are fully above or below p: p isn't on them and its ray doesn't cross them.
        if ((e.a.y > p.y && e.b.y > p.y) || (e.a.y < p.y && e.b.y < p.y)) return false;
        if (on_edge(e)) return true;
        if ((e.a.y > p.y) != (e.b.y > p.y)) {
            double x = e.a.x + (p.y - e.a.y) * (e.b.x - e.a.x) / (e.b.y - e.a.y);
            if (x > p.x) inside = !inside;
        }
        return false;
    };
    if (!index_) {
        for (const auto& e : edges_)
            if (test(e)) return true;
        return inside;
    }
    const Index& ix = *index_;
    std::size_t bnd = static_cast<std::size_t>(std::clamp(std::floor((p.y - box_.miny) / ix.band), 0.0, static_cast<double>(ix.nbands - 1)));
    for (std::uint32_t k = ix.band_start[bnd]; k < ix.band_start[bnd + 1]; ++k)
        if (test(edges_[ix.band_edges[k]])) return true;
    if (!inside) {
        // A horizontal edge through p is skipped by the bands: check it for "on the boundary".
        thread_local std::vector<std::uint32_t> near;
        near.clear();
        edges_near({p.x, p.y, p.x, p.y}, near);
        for (std::uint32_t e : near)
            if (on_edge(edges_[e])) return true;
    }
    return inside;
}

// The search box around a shape for edges within `limit`; the whole polygon when there is
// no limit.
namespace {
BBox search_box(const BBox& shape, const Polygon& poly, double limit) {
    if (!std::isfinite(limit)) return grown(poly.box(), 1);
    return grown(shape, limit);
}
}  // namespace

Closest closest_point_polygon(Vec p, const Polygon& poly, double limit) {
    if (poly.contains(p)) return overlap_at(p);
    Closest best = none();
    std::vector<std::uint32_t> near;
    poly.edges_near(search_box({p.x, p.y, p.x, p.y}, poly, limit), near);
    for (std::uint32_t e : near) keep_min(best, closest_point_segment(p, poly.edge_a(e), poly.edge_b(e)));
    return best;
}

Closest closest_segment_polygon(Vec a, Vec b, const Polygon& poly, double limit) {
    if (poly.contains(a)) return overlap_at(a);
    Closest best = none();
    thread_local std::vector<std::uint32_t> near;  // kept between calls: there are many
    poly.edges_near(search_box(segment_box(a, b, 0), poly, limit), near);
    for (std::uint32_t e : near) {
        keep_min(best, closest_segments(a, b, poly.edge_a(e), poly.edge_b(e)));
        if (best.dist == 0) break;
    }
    return best;
}

Closest closest_arc_polygon(const Arc& arc, const Polygon& poly, double limit) {
    if (poly.contains(arc.s)) return overlap_at(arc.s);
    Closest best = none();
    std::vector<std::uint32_t> near;
    poly.edges_near(search_box(arc_box(arc, 0), poly, limit), near);
    for (std::uint32_t e : near) {
        keep_min(best, swapped(closest_segment_arc(poly.edge_a(e), poly.edge_b(e), arc)));
        if (best.dist == 0) break;
    }
    return best;
}

// MSVC 19.52 (Visual Studio 2026, toolset 14.52) miscompiles this function at /O2: with an
// indexed polygon it misses edges that cross, so overlapping polygons come out apart
// (tests/test_polygon.cpp, "distances to polygons match dense sampling" and "a search limit
// skips far edges"). Found on GitHub's windows-2025-vs2026 image 20261116; 19.51 is correct,
// as are GCC and Clang. Containment, closest_segments and edges_near each give the right
// answer on their own, the inner loop is not vectorised, and the infinity tests are not the
// cause; turning the optimiser off for this function alone fixes it, so that is done for
// MSVC 19.52 and later (its callees stay optimised). Remove when a later MSVC is shown
// correct.
#if defined(_MSC_VER) && !defined(__clang__) && _MSC_VER >= 1952
#pragma optimize("", off)
#define HD_MSVC_1952_OPTIMIZE_OFF 1
#endif
Closest closest_polygons(const Polygon& p, const Polygon& q, double limit) {
    // Walk the polygon with fewer edges; look up the other's near edges.
    const bool flip = p.edge_count() > q.edge_count();
    const Polygon& small = flip ? q : p;
    const Polygon& big = flip ? p : q;
    Closest best = none();
    if (small.empty() || big.empty()) return best;
    // Containment: when no edges cross, each ring lies wholly inside or outside the other
    // polygon, so one vertex per ring decides it.
    for (const auto& ring : small.rings())
        if (!ring.empty() && best.dist > 0 && big.contains(ring[0])) best = overlap_at(ring[0]);
    for (const auto& ring : big.rings())
        if (!ring.empty() && best.dist > 0 && small.contains(ring[0])) best = overlap_at(ring[0]);
    if (best.dist > 0) {
        std::vector<std::uint32_t> near;
        for (std::size_t i = 0; i < small.edge_count() && best.dist > 0; ++i) {
            Vec a = small.edge_a(i), b = small.edge_b(i);
            double reach = std::isfinite(limit) ? std::min(limit, best.dist) : best.dist;
            big.edges_near(std::isfinite(reach) ? grown(segment_box(a, b, 0), reach) : grown(big.box(), 1), near);
            for (std::uint32_t e : near) keep_min(best, closest_segments(a, b, big.edge_a(e), big.edge_b(e)));
        }
    }
    return flip ? swapped(best) : best;
}
#if defined(HD_MSVC_1952_OPTIMIZE_OFF)
#pragma optimize("", on)
#undef HD_MSVC_1952_OPTIMIZE_OFF
#endif

Vec rotate_board(Vec p, double deg) {
    // KiCad's RotatePoint (trigo.cpp, y axis down): the angle normalised to [0, 360), exact
    // at multiples of 45 degrees (EDA_ANGLE::Sin, Cos), the result rounded to whole nm.
    double a = std::fmod(deg, 360.0);
    if (a < 0) a += 360.0;
    if (a == 0) return p;
    if (a == 90) return {p.y, -p.x};
    if (a == 180) return {-p.x, -p.y};
    if (a == 270) return {-p.y, p.x};
    constexpr double h = 0.70710678118654752440;  // M_SQRT1_2
    double s = 0, c = 0;
    if (a == 45) s = h, c = h;
    else if (a == 135) s = h, c = -h;
    else if (a == 225) s = -h, c = -h;
    else if (a == 315) s = -h, c = h;
    else {
        // EDA_ANGLE::AsRadians forms the conversion factor first. At half
        // a nanometre the other order can move a footprint marker by 1 nm.
        const double r = a * (std::numbers::pi / 180.0);
        s = std::sin(r);
        c = std::cos(r);
    }
    return {std::round(p.y * s + p.x * c), std::round(p.y * c - p.x * s)};
}

namespace {
Polygon placed(std::vector<Vec> pts, Vec centre, double rot) {
    for (auto& v : pts) v = rotate_board(v, rot) + centre;
    return Polygon({std::move(pts)});
}
}  // namespace

Polygon rect_polygon(Vec centre, double w, double h, double rot) {
    double x = w / 2, y = h / 2;
    return placed({{-x, -y}, {x, -y}, {x, y}, {-x, y}}, centre, rot);
}

Polygon chamfered_rect_polygon(Vec centre, double w, double h, double c, unsigned corners, double rot) {
    double x = w / 2, y = h / 2;
    c = std::clamp(c, 0.0, std::min(w, h) / 2);
    std::vector<Vec> pts;
    auto corner = [&](bool cut, Vec at, Vec before, Vec after) {
        if (cut && c > 0) {
            pts.push_back(at + before * c);
            pts.push_back(at + after * c);
        } else {
            pts.push_back(at);
        }
    };
    // Clockwise on screen from the top left; y grows downwards.
    corner(corners & 1u, {-x, -y}, {0, 1}, {1, 0});   // top left
    corner(corners & 2u, {x, -y}, {-1, 0}, {0, 1});   // top right
    corner(corners & 8u, {x, y}, {0, -1}, {-1, 0});   // bottom right
    corner(corners & 4u, {-x, y}, {1, 0}, {0, -1});   // bottom left
    return placed(std::move(pts), centre, rot);
}

Polygon trapezoid_polygon(Vec centre, double w, double h, Vec delta, double rot) {
    double x = w / 2, y = h / 2, dx = delta.x / 2, dy = delta.y / 2;
    // KiCad's corners, in its order (PAD::buildEffectiveShape).
    return placed({{-x - dy, y + dx}, {x + dy, y - dx}, {x - dy, -y + dx}, {-x + dy, -y - dx}}, centre, rot);
}

}  // namespace hd
