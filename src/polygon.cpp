// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/polygon.hpp"
#include "curve_utils.hpp"
#include "kicad_arc.hpp"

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

inline bool edge_overlaps(Vec a, Vec b, const BBox& q) {
    return !((a.x < q.minx && b.x < q.minx) || (a.x > q.maxx && b.x > q.maxx) ||
             (a.y < q.miny && b.y < q.miny) || (a.y > q.maxy && b.y > q.maxy));
}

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

namespace {
inline std::size_t grid_bin(double v, double origin, double inv_step, std::size_t limit) {
    const double d = (v - origin) * inv_step;
    // The grids and bands are bounded. Clamp queries outside the polygon
    // before converting the coordinate to a signed integer.
    const auto last = static_cast<int>(limit - 1);
    return static_cast<int>(std::min(std::max(0.0, d), static_cast<double>(last)));
}
}  // namespace

void Polygon::build_index() {
    // An edge can occur in several cells or bands. If the table offsets
    // do not fit, leave the index empty and use the direct edge tests.
    const auto offsets = [](std::vector<std::uint32_t>& counts) {
        for (std::size_t i = 1; i < counts.size(); ++i) {
            if (counts[i] > UINT32_MAX - counts[i - 1]) return false;
            counts[i] += counts[i - 1];
        }
        return true;
    };
    auto ix = std::make_shared<Index>();
    const double w = box_.maxx - box_.minx, h = box_.maxy - box_.miny;
    const double n = static_cast<double>(edges_.size());
    // About two edges per cell along the boundary: cell side ~ perimeter / n.
    double perimeter = 0;
    for (const auto& e : edges_) perimeter += std::max(std::abs(e.b.x - e.a.x), std::abs(e.b.y - e.a.y));
    ix->cell = std::max({perimeter / n * 2, std::max(w, h) / 4096, 1.0});
    ix->nx = static_cast<std::size_t>(std::floor(w / ix->cell)) + 1;
    ix->ny = static_cast<std::size_t>(std::floor(h / ix->cell)) + 1;
    while (static_cast<double>(ix->nx) * static_cast<double>(ix->ny) > 8 * n + 64) {
        ix->cell *= 2;
        ix->nx = static_cast<std::size_t>(std::floor(w / ix->cell)) + 1;
        ix->ny = static_cast<std::size_t>(std::floor(h / ix->cell)) + 1;
    }
    ix->inv_cell = 1.0 / ix->cell;
    const std::size_t ncell = ix->nx * ix->ny;
    ix->cell_start.assign(ncell + 1, 0);
    // Fine horizontal bands for point-in-polygon: ~8 edges per band, capped at 16384.
    const std::size_t target_bands = std::clamp<std::size_t>(edges_.size() / 8, 16, 16384);
    ix->band = std::max(h / static_cast<double>(target_bands), 1.0);
    ix->nbands = static_cast<std::size_t>(std::floor(h / ix->band)) + 1;
    ix->inv_band = 1.0 / ix->band;
    ix->band_start.assign(ix->nbands + 1, 0);

    struct Span {
        std::uint32_t x0, x1, y0, y1, b0, b1;
    };
    const auto spans = std::make_unique_for_overwrite<Span[]>(edges_.size());
    std::size_t ei = 0;
    for (const auto& ring : rings_) {
        const std::size_t m = ring.size();
        if (m <= 1) continue;
        auto gx = static_cast<std::uint32_t>(grid_bin(ring[0].x, box_.minx, ix->inv_cell, ix->nx));
        auto gy = static_cast<std::uint32_t>(grid_bin(ring[0].y, box_.miny, ix->inv_cell, ix->ny));
        auto gb = static_cast<std::uint32_t>(grid_bin(ring[0].y, box_.miny, ix->inv_band, ix->nbands));
        const std::uint32_t first_gx = gx, first_gy = gy, first_gb = gb;
        for (std::size_t j = 0; j < m; ++j) {
            const bool last = (j + 1 == m);
            const Vec& a = ring[j];
            const Vec& b = last ? ring[0] : ring[j + 1];
            const std::uint32_t ngx = last ? first_gx : static_cast<std::uint32_t>(grid_bin(b.x, box_.minx, ix->inv_cell, ix->nx));
            const std::uint32_t ngy = last ? first_gy : static_cast<std::uint32_t>(grid_bin(b.y, box_.miny, ix->inv_cell, ix->ny));
            const std::uint32_t ngb = last ? first_gb : static_cast<std::uint32_t>(grid_bin(b.y, box_.miny, ix->inv_band, ix->nbands));
            const auto [x0, x1] = std::minmax(gx, ngx);
            const auto [y0, y1] = std::minmax(gy, ngy);
            std::uint32_t b0 = 1, b1 = 0;
            if (a.y != b.y) {
                if (gb <= ngb) {
                    b0 = gb;
                    b1 = ngb;
                } else {
                    b0 = ngb;
                    b1 = gb;
                }
                for (std::uint32_t bnd = b0; bnd <= b1; ++bnd) ++ix->band_start[bnd + 1];
            }
            spans[ei++] = {x0, x1, y0, y1, b0, b1};
            if (x0 == x1 && y0 == y1) {
                ++ix->cell_start[std::size_t{y0} * ix->nx + x0 + 1];
            } else {
                for (std::uint32_t y = y0; y <= y1; ++y) {
                    const std::size_t row = std::size_t{y} * ix->nx;
                    for (std::uint32_t x = x0; x <= x1; ++x) ++ix->cell_start[row + x + 1];
                }
            }
            gx = ngx;
            gy = ngy;
            gb = ngb;
        }
    }
    if (!offsets(ix->cell_start) || !offsets(ix->band_start)) return;
    ix->cell_edges.resize(ix->cell_start.back());
    std::vector<std::uint32_t> fill(ix->cell_start.begin(), ix->cell_start.end() - 1);
    for (std::size_t i = 0; i < edges_.size(); ++i) {
        const Span& s = spans[i];
        const auto idx = static_cast<std::uint32_t>(i);
        if (s.x0 == s.x1 && s.y0 == s.y1) {
            ix->cell_edges[fill[std::size_t{s.y0} * ix->nx + s.x0]++] = idx;
        } else {
            for (std::uint32_t y = s.y0; y <= s.y1; ++y) {
                const std::size_t row = std::size_t{y} * ix->nx;
                for (std::uint32_t x = s.x0; x <= s.x1; ++x) ix->cell_edges[fill[row + x]++] = idx;
            }
        }
    }
    ix->band_edges.resize(ix->band_start.back());
    fill.assign(ix->band_start.begin(), ix->band_start.end() - 1);
    for (std::size_t i = 0; i < edges_.size(); ++i) {
        const Span& s = spans[i];
        const auto idx = static_cast<std::uint32_t>(i);
        for (std::uint32_t bnd = s.b0; bnd <= s.b1; ++bnd) ix->band_edges[fill[bnd]++] = idx;
    }
    index_ = std::move(ix);
}

void Polygon::edges_near(const BBox& q, std::vector<std::uint32_t>& out) const {
    out.clear();
    if (!q.overlaps(box_)) return;
    if (!index_) {
        for (std::size_t i = 0; i < edges_.size(); ++i)
            if (edge_overlaps(edges_[i].a, edges_[i].b, q)) out.push_back(static_cast<std::uint32_t>(i));
        return;
    }
    const Index& ix = *index_;
    const std::size_t x0 = grid_bin(q.minx, box_.minx, ix.inv_cell, ix.nx);
    const std::size_t x1 = grid_bin(q.maxx, box_.minx, ix.inv_cell, ix.nx);
    const std::size_t y0 = grid_bin(q.miny, box_.miny, ix.inv_cell, ix.ny);
    const std::size_t y1 = grid_bin(q.maxy, box_.miny, ix.inv_cell, ix.ny);
    if (x0 == x1 && y0 == y1) {
        const std::size_t c = y0 * ix.nx + x0;
        for (std::uint32_t k = ix.cell_start[c]; k < ix.cell_start[c + 1]; ++k) {
            const std::uint32_t e = ix.cell_edges[k];
            if (edge_overlaps(edges_[e].a, edges_[e].b, q)) out.push_back(e);
        }
        return;  // single cell: indices are already strictly increasing and unique
    }
    for (std::size_t y = y0; y <= y1; ++y)
        for (std::size_t x = x0; x <= x1; ++x) {
            const std::size_t c = y * ix.nx + x;
            for (std::uint32_t k = ix.cell_start[c]; k < ix.cell_start[c + 1]; ++k) {
                const std::uint32_t e = ix.cell_edges[k];
                if (edge_overlaps(edges_[e].a, edges_[e].b, q)) out.push_back(e);
            }
        }
    if (out.size() > 1) {
        if (out.size() <= 16) {
            for (std::size_t i = 1; i < out.size(); ++i) {
                const std::uint32_t v = out[i];
                std::size_t j = i;
                while (j > 0 && out[j - 1] > v) {
                    out[j] = out[j - 1];
                    --j;
                }
                out[j] = v;
            }
        } else {
            std::sort(out.begin(), out.end());
        }
        out.erase(std::unique(out.begin(), out.end()), out.end());
    }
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
    const std::size_t bnd = grid_bin(p.y, box_.miny, ix.inv_band, ix.nbands);
    for (std::uint32_t k = ix.band_start[bnd]; k < ix.band_start[bnd + 1]; ++k)
        if (test(edges_[ix.band_edges[k]])) return true;
    if (!inside) {
        // Horizontal edges are skipped by the bands: check the single cell containing p.
        const std::size_t cx = grid_bin(p.x, box_.minx, ix.inv_cell, ix.nx);
        const std::size_t cy = grid_bin(p.y, box_.miny, ix.inv_cell, ix.ny);
        const std::size_t c = cy * ix.nx + cx;
        for (std::uint32_t k = ix.cell_start[c]; k < ix.cell_start[c + 1]; ++k) {
            const Edge& e = edges_[ix.cell_edges[k]];
            if (e.a.y == p.y && e.b.y == p.y && p.x >= std::min(e.a.x, e.b.x) && p.x <= std::max(e.a.x, e.b.x))
                return true;
        }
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
    thread_local std::vector<std::uint32_t> near;
    poly.edges_near(search_box({p.x, p.y, p.x, p.y}, poly, limit), near);
    for (std::uint32_t e : near) {
        const Vec ea = poly.edge_a(e), eb = poly.edge_b(e);
        if (best.dist < kNoLimit) {
            const double d = best.dist;
            if ((ea.x < p.x - d && eb.x < p.x - d) || (ea.x > p.x + d && eb.x > p.x + d) ||
                (ea.y < p.y - d && eb.y < p.y - d) || (ea.y > p.y + d && eb.y > p.y + d))
                continue;
        }
        keep_min(best, closest_point_segment(p, ea, eb));
    }
    return best;
}

Closest closest_segment_polygon(Vec a, Vec b, const Polygon& poly, double limit) {
    if (poly.contains(a)) return overlap_at(a);
    Closest best = none();
    const BBox sbox = segment_box(a, b, 0);
    thread_local std::vector<std::uint32_t> near;  // kept between calls: there are many
    poly.edges_near(search_box(sbox, poly, limit), near);
    for (std::uint32_t e : near) {
        const Vec ea = poly.edge_a(e), eb = poly.edge_b(e);
        if (best.dist < kNoLimit) {
            const double d = best.dist;
            if ((ea.x < sbox.minx - d && eb.x < sbox.minx - d) || (ea.x > sbox.maxx + d && eb.x > sbox.maxx + d) ||
                (ea.y < sbox.miny - d && eb.y < sbox.miny - d) || (ea.y > sbox.maxy + d && eb.y > sbox.maxy + d))
                continue;
        }
        keep_min(best, closest_segments(a, b, ea, eb));
        if (best.dist == 0) break;
    }
    return best;
}

Closest closest_arc_polygon(const Arc& arc, const Polygon& poly, double limit) {
    if (poly.contains(arc.s)) return overlap_at(arc.s);
    Closest best = none();
    thread_local std::vector<std::uint32_t> near;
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
        thread_local std::vector<std::uint32_t> near;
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

namespace hd::polyset {

// SHAPE_ARC::ConvertToPolyline. This uses CalcArcCenter. The outline
// of a stroked arc uses the chord and sagitta instead (polyset.cpp).
std::vector<Point> arc_chain(Point start, Point mid, Point end, int width, int max_error) {
    using namespace curve;
    if (width < 0) throw std::invalid_argument("negative arc width");
    const int height = curve::distance(start, mid, end);
    const Vec a = vec(start), b = vec(end), m = vec(mid);
    Ring path{start};
    const double half = std::max(1.0, max_error / 2.0);
    if (height >= half) {
        const Vec c = kicad_arc_center(a, m, b);
        const double r = length(a - c), outer = r + width / 2.0;
        if (outer >= half) {
            const double angle = kicad_angle_deg(a - c);
            double turn = start == end ? 360 : kicad_angle_deg(b - c) - angle;
            if (start != end) {
                const auto x = std::int64_t{end.x} - mid.x, y = std::int64_t{end.y} - mid.y;
                const bool ccw = x * (std::int64_t{start.y} - mid.y) > y * (std::int64_t{start.x} - mid.x);
                if (ccw && turn < 0) turn += 360;
                if (!ccw && turn > 0) turn -= 360;
            }
            const int radius = integer(std::trunc(outer));
            const int n = segments(radius, max_error, turn);
            const int full = integer(std::trunc(n * 360.0 / std::abs(turn)));
            const double draw = r + correction(radius, full) / 2.0;
            const double first = angle < 0 ? angle + 360 : angle;
            for (int i = 1; i < 2 * n; i += 2)
                append(path, polar(c, draw, first + turn * i / (2 * n)));
        }
    }
    append(path, end);
    return path;
}

namespace {
// BEZIER_POLY. Board curves have four control points. Keep the intermediate
// points as doubles through all subdivisions. Only GetPoly rounds them.
struct Cubic {
    Vec a, b, c, d;

    bool flat(double error) const {
        const Vec chord = d - a;
        const double x = cross(chord, b - a), y = cross(chord, c - a);
        if (chord.x == 0 && chord.y == 0) return false;
        const double inv = 1 / dot(chord, chord);
        const double scale = x * y > 0 ? 0.75 : 4.0 / 9;
        const double f = scale * scale;
        return x * x * inv * f <= error * error && y * y * inv * f <= error * error;
    }

    std::pair<Cubic, Cubic> split(double t) const {
        const Vec l = a + (b - a) * t, m = b + (c - b) * t, r = c + (d - c) * t;
        const Vec p = l + (m - l) * t, q = m + (r - m) * t;
        const Vec z = p + (q - p) * t;
        return {{a, l, p, z}, {z, q, r, d}};
    }

    bool can_inflect() const {
        const Vec x = b - a, y = c - b, z = d - c;
        if (cross(x, y) * cross(y, z) < 0) return true;
        if (cross(x, y) * cross(x, z) > 0) return false;
        return (dot(x, y) > 0) == (dot(y, z) > 0);
    }

    // Return the first interior root and the number of distinct roots.
    std::pair<double, int> inflections() const {
        const Vec x = a * -1 + b * 3 - c * 3 + d, y = a * 3 - b * 6 + c * 3, z = a * -3 + b * 3;
        const double u = 3 * cross(x, y), v = 3 * cross(x, z), w = cross(y, z);
        const double det = v * v - 4 * u * w;
        if (det < 0 || u == 0) return {};
        const double root = std::sqrt(det);
        double t = (-v + root) / (2 * u), s = (-v - root) / (2 * u);
        if (t > s) std::swap(t, s);
        if (t > 0 && t < 1) return {t, s < 1 && s - t > 0.00001 ? 2 : 1};
        return s > 0 && s < 1 ? std::pair{s, 1} : std::pair<double, int>{};
    }

    double deviation() const {
        const Vec delta = b - a;
        const double sq = dot(delta, delta);
        if (sq < 1e-6) return 0;
        const double len = std::sqrt(sq);
        return std::abs(delta.y / len * c.x + (-delta.x / len) * c.y + (b.x * a.y - a.x * b.y) / len);
    }

    void bisect(Ring& path, double error) const {
        if (a.x == d.x && a.y == d.y) return;
        if (flat(error)) {
            path.push_back(curve::point(d));
            return;
        }
        const auto [l, r] = split(0.5);
        l.bisect(path, error);
        r.bisect(path, error);
    }

    // Hain's parabolic approximation, with bisection for a non-flat
    // leading part or a split past the end of the curve.
    void approximate(Ring& path, double error) const {
        Cubic current = *this;
        while (!current.flat(error)) {
            const double dev = current.deviation();
            if (dev == 0) return current.bisect(path, error);
            const double t = 2 * std::sqrt(error / (3 * dev));
            if (t > 1) return current.bisect(path, error);
            auto [left, right] = current.split(t);
            left.bisect(path, error);
            current = right;
        }
        path.push_back(curve::point(current.d));
    }
};
}  // namespace

std::vector<Point> bezier(Point start, Point c1, Point c2, Point end, int max_error) {
    const double error = max_error > 0 ? max_error : 10;
    const Cubic cubic{curve::vec(start), curve::vec(c1), curve::vec(c2), curve::vec(end)};
    Ring path{start};
    const auto [t, count] = cubic.can_inflect() ? cubic.inflections() : std::pair<double, int>{};
    if (!count) {
        cubic.approximate(path, error);
    } else {
        const auto [first, rest] = cubic.split(t);
        first.approximate(path, error);
        if (count == 1) {
            rest.approximate(path, error);
        } else {
            // Recalculate the second root on the remaining piece.
            const auto [next, found] = rest.inflections();
            if (!found) {
                path.push_back(end);
            } else {
                const auto [middle, last] = rest.split(next);
                middle.bisect(path, error);
                last.approximate(path, error);
            }
        }
    }
    return path;
}

}  // namespace hd::polyset
