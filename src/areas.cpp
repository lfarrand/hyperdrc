// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "areas.hpp"

#include <algorithm>
#include <cmath>

namespace hd {

namespace {

BBox grown(const BBox& b, double g) { return {b.minx - g, b.miny - g, b.maxx + g, b.maxy + g}; }

BBox joined(const BBox& a, const BBox& b) {
    return {std::min(a.minx, b.minx), std::min(a.miny, b.miny), std::max(a.maxx, b.maxx), std::max(a.maxy, b.maxy)};
}

// Points along an arc (start to end, as stored), chords at most `max_error` from it.
std::vector<Vec> arc_points(const Arc& a, double max_error) {
    const double r = std::max(a.r, 1.0);
    const double e = std::clamp(max_error, 1.0, r);
    const double step = 2 * std::acos(1 - e / r);
    const int n = std::clamp(static_cast<int>(std::ceil(a.sweep / std::max(step, 1e-6))), 1, 4096);
    std::vector<Vec> out;
    out.reserve(static_cast<std::size_t>(n) + 1);
    for (int i = 0; i <= n; ++i) {
        const double t = a.a0 + a.sweep * i / n;
        out.push_back({a.c.x + a.r * std::cos(t), a.c.y + a.r * std::sin(t)});
    }
    out.front() = a.s;
    out.back() = a.e;
    return out;
}

// Signed distance of p from the line through a-b (positive: left of a->b).
double side(Vec a, Vec b, Vec p) {
    const double l = length(b - a);
    return l > 0 ? cross(b - a, p - a) / l : 0;
}

// Two segments cross each other properly: each one's ends lie more than 1 nm either side of
// the other's line (collinear or merely touching edges don't count).
bool proper_cross(Vec a0, Vec a1, Vec b0, Vec b1) {
    const double o1 = side(a0, a1, b0), o2 = side(a0, a1, b1);
    if (!((o1 > 1 && o2 < -1) || (o1 < -1 && o2 > 1))) return false;
    const double o3 = side(b0, b1, a0), o4 = side(b0, b1, a1);
    return (o3 > 1 && o4 < -1) || (o3 < -1 && o4 > 1);
}

// The edges of `p` whose boxes meet `box` (a large fill near a small area: only a few).
std::vector<std::uint32_t> edges_in(const Polygon& p, const BBox& box) {
    std::vector<std::uint32_t> out;
    p.edges_near(box, out);
    return out;
}

bool any_proper_cross(const Polygon& p, const Polygon& q) {
    const bool flip = p.edge_count() > q.edge_count();
    const Polygon& small = flip ? q : p;
    const Polygon& big = flip ? p : q;
    std::vector<std::uint32_t> near;
    for (std::uint32_t i : edges_in(small, big.box())) {
        const Vec a = small.edge_a(i), b = small.edge_b(i);
        near.clear();
        big.edges_near(segment_box(a, b, 0), near);
        for (std::uint32_t j : near)
            if (proper_cross(a, b, big.edge_a(j), big.edge_b(j))) return true;
    }
    return false;
}

double point_boundary_distance(Vec v, const Polygon& p, double limit) {
    CoreShape s;
    s.a = s.b = v;
    return boundary_distance(s, p, limit);
}

// Some vertex of `p` lies at least `depth` inside `q`. (Every vertex starts an edge, so the
// edges near q find the vertices that can be inside it.)
bool vertex_inside(const Polygon& p, const Polygon& q, double depth) {
    const BBox& qb = q.box();
    for (std::uint32_t i : edges_in(p, qb)) {
        const Vec v = p.edge_a(i);
        if (qb.minx <= v.x && v.x <= qb.maxx && qb.miny <= v.y && v.y <= qb.maxy && q.contains(v) &&
            point_boundary_distance(v, q, depth) >= depth)
            return true;
    }
    return false;
}

// An edge of `p` crosses into `q` and reaches `depth` inside it: the point along the edge,
// past the crossing, as far from the crossed edge as `depth` (or the edge's end, if nearer)
// is that far from q's whole outline.
bool deep_cross(const Polygon& p, const Polygon& q, double depth) {
    std::vector<std::uint32_t> near;
    for (std::uint32_t i : edges_in(p, q.box())) {
        const Vec a = p.edge_a(i), b = p.edge_b(i);
        near.clear();
        q.edges_near(segment_box(a, b, 0), near);
        for (std::uint32_t j : near) {
            const Vec c = q.edge_a(j), d = q.edge_b(j);
            if (!proper_cross(a, b, c, d)) continue;
            const Vec ab = b - a, cd = d - c;
            const double den = cross(ab, cd);
            const Vec x = a + ab * (cross(c - a, cd) / den);
            const double sine = std::abs(den) / (length(ab) * length(cd));
            const double reach = depth / std::max(sine, 1e-9) + 2;
            for (Vec e : {a, b}) {
                const Vec dir = e - x;
                const double len = length(dir);
                const Vec y = len <= reach ? e : x + dir * (reach / len);
                if (q.contains(y) && point_boundary_distance(y, q, depth) >= depth) return true;
            }
        }
    }
    return false;
}

// Outlines that run together (one polygon on top of another, or sharing part of an edge): a
// point just inside the middle of an edge of one polygon (of p when `from_p`, else of q) that
// is inside the other too and `depth` inside q.
bool edge_inside(const Polygon& p, const Polygon& q, double depth, bool from_p) {
    const Polygon& inner = from_p ? p : q;  // the polygon whose edges are tried
    const Polygon& other = from_p ? q : p;
    for (std::uint32_t i : edges_in(inner, other.box())) {
        const Vec a = inner.edge_a(i), b = inner.edge_b(i);
        const double l = length(b - a);
        if (l <= 0) continue;
        const Vec m = (a + b) * 0.5;
        const Vec n{-(b.y - a.y) / l, (b.x - a.x) / l};
        for (double side : {1.0, -1.0}) {
            const Vec y = m + n * (side * (depth + 1));
            if (!inner.contains(y) || !other.contains(y)) continue;
            if (point_boundary_distance(y, q, depth) >= depth) return true;
        }
    }
    return false;
}

// The filled polygons overlap by at least `depth` (measured inside `q`) somewhere: a vertex of
// one that deep inside the other, an edge of p crossing that deep into q, or outlines running
// together with that much overlap beside them. (KiCad shrinks the area by the depth and asks
// whether anything is left to touch; this finds the same overlaps without building the
// shrunk polygon.)
bool deep_overlap(const Polygon& p, const Polygon& q, double depth) {
    if (depth <= 0) return true;
    return vertex_inside(p, q, depth) || vertex_inside(q, p, depth) || deep_cross(p, q, depth) ||
           edge_inside(p, q, depth, false) || edge_inside(p, q, depth, true);
}

}  // namespace

Courtyard build_courtyard(const std::vector<FpGraphic>& graphics, double max_error, double chain_eps) {
    Courtyard out;
    struct Ring {
        std::size_t first;  // the graphic it starts from (KiCad's outline order)
        std::vector<Vec> pts;
    };
    std::vector<Ring> rings;
    struct Piece {
        std::size_t graphic;
        std::vector<Vec> pts;
        bool used = false;
    };
    std::vector<Piece> open;
    for (std::size_t i = 0; i < graphics.size(); ++i) {
        const FpGraphic& g = graphics[i];
        if (g.kind == "fp_rect" || g.kind == "fp_poly") {
            if (g.pts.size() >= 3) rings.push_back({i, g.pts});
            else if (g.pts.size() == 2) open.push_back({i, g.pts});
        } else if (g.kind == "fp_circle") {
            if (g.geom.r > 0) {
                std::vector<Vec> pts = arc_points(g.geom, max_error);
                pts.pop_back();  // the start again
                rings.push_back({i, std::move(pts)});
            }
        } else if (g.kind == "fp_arc" && g.curved) {
            std::vector<Vec> pts = arc_points(g.geom, max_error);
            if (length(pts.front() - g.a) > length(pts.back() - g.a)) std::reverse(pts.begin(), pts.end());
            open.push_back({i, std::move(pts)});
        } else if (g.kind == "fp_line" || g.kind == "fp_arc") {
            open.push_back({i, {g.a, g.b}});
        }
    }
    for (std::size_t k = 0; k < open.size(); ++k) {
        if (open[k].used) continue;
        open[k].used = true;
        std::vector<Vec> chain = open[k].pts;
        bool closed = false;
        for (;;) {
            if (chain.size() >= 3 && length(chain.back() - chain.front()) <= chain_eps) {
                closed = true;
                break;
            }
            bool grew = false;
            for (auto& q : open) {
                if (q.used) continue;
                if (length(q.pts.front() - chain.back()) <= chain_eps) {
                    chain.insert(chain.end(), q.pts.begin() + 1, q.pts.end());
                } else if (length(q.pts.back() - chain.back()) <= chain_eps) {
                    chain.insert(chain.end(), q.pts.rbegin() + 1, q.pts.rend());
                } else {
                    continue;
                }
                q.used = true;
                grew = true;
                break;
            }
            if (!grew) break;
        }
        if (!closed) {
            out.malformed = true;
            return out;
        }
        chain.pop_back();  // the start again (within the chaining distance)
        rings.push_back({open[k].graphic, std::move(chain)});
    }
    if (rings.empty()) return out;
    std::stable_sort(rings.begin(), rings.end(), [](const Ring& a, const Ring& b) { return a.first < b.first; });
    std::vector<std::vector<Vec>> all;
    for (auto& r : rings) all.push_back(r.pts);
    out.first = Polygon({rings.front().pts});
    out.poly = Polygon(std::move(all));
    return out;
}

double boundary_distance(const CoreShape& s, const Polygon& p, double limit) {
    double best = limit;
    if (p.empty()) return best;
    CoreShape bare = s;
    bare.r = 0;
    const BBox core = core_box(bare, 0);
    const BBox look = std::isfinite(limit) ? grown(core, limit) : grown(joined(core, p.box()), 1);
    std::vector<std::uint32_t> near;
    p.edges_near(look, near);
    if (s.poly) {
        std::vector<std::uint32_t> mine;
        for (std::uint32_t j : near) {
            const Vec a = p.edge_a(j), b = p.edge_b(j);
            mine.clear();
            s.poly->edges_near(std::isfinite(best) ? segment_box(a, b, best) : grown(s.poly->box(), 1), mine);
            for (std::uint32_t i : mine) {
                best = std::min(best, closest_segments(s.poly->edge_a(i), s.poly->edge_b(i), a, b).dist);
                if (best == 0) return 0;
            }
        }
        return best;
    }
    for (std::uint32_t j : near) {
        const Vec a = p.edge_a(j), b = p.edge_b(j);
        const double d = s.curved ? closest_segment_arc(a, b, s.arc).dist : closest_segments(s.a, s.b, a, b).dist;
        best = std::min(best, d);
        if (best == 0) return 0;
    }
    return best;
}

bool penetrates(const CoreShape& s, const Polygon& area, double eps) {
    if (area.empty() || !core_box(s, 0).overlaps(area.box())) return false;
    CoreShape a;
    a.poly = &area;
    const Closest c = closest_cores(s, a, s.r + 1);
    if (c.dist > 0) return c.dist <= s.r - eps;
    if (s.r >= eps) return true;
    // A thin shape: some of it must lie eps - r inside.
    if (s.poly) return deep_overlap(*s.poly, area, eps - s.r);
    if (boundary_distance(s, area, eps) >= eps - s.r) return true;  // wholly inside, deep enough
    // It crosses the outline: an end inside, deep enough, will do.
    const Vec ends[2] = {s.curved ? s.arc.s : s.a, s.curved ? s.arc.e : s.b};
    for (Vec v : ends)
        if (area.contains(v) && point_boundary_distance(v, area, eps) >= eps - s.r) return true;
    return false;
}

bool penetrates(const Polygon& p, const Polygon& area, double eps) {
    if (p.empty() || area.empty() || !p.box().overlaps(area.box())) return false;
    if (closest_polygons(p, area, 1).dist > 0) return false;
    return deep_overlap(p, area, eps);
}

bool penetrates(const FpGraphic& g, const Polygon& area, double eps) {
    CoreShape s;
    s.r = g.width / 2;
    if (!g.pts.empty()) {  // a rectangle or a polygon
        if (g.filled) {
            const Polygon inside({g.pts});
            s.poly = &inside;
            return penetrates(s, area, eps);
        }
        for (std::size_t i = 0; i < g.pts.size(); ++i) {
            s.a = g.pts[i];
            s.b = g.pts[(i + 1) % g.pts.size()];
            if (penetrates(s, area, eps)) return true;
        }
        return false;
    }
    if (g.kind == "fp_circle" && g.filled) {
        s.a = s.b = g.geom.c;
        s.r += g.geom.r;
    } else {
        s.a = g.a;
        s.b = g.b;
        s.curved = g.curved;
        s.arc = g.geom;
    }
    return penetrates(s, area, eps);
}

bool enclosed(const CoreShape& s, const Polygon& area) {
    if (area.empty()) return false;
    if (s.poly) {
        if (s.poly->empty() || !enclosed(*s.poly, area)) return false;
        return s.r <= 1 || boundary_distance(s, area, s.r) >= s.r - 1;
    }
    const Vec probe = s.curved ? s.arc.s : s.a;
    if (!area.contains(probe)) return false;
    if (s.r <= 1) {
        const Vec end = s.curved ? s.arc.e : s.b;
        if (!area.contains(end)) return false;
        Polygon line({{probe, end}});
        return !any_proper_cross(line, area);
    }
    return boundary_distance(s, area, s.r) >= s.r - 1;
}

bool enclosed(const Polygon& p, const Polygon& area) {
    if (p.empty() || area.empty()) return false;
    const BBox& b = p.box();
    const BBox& a = area.box();
    if (b.minx < a.minx - 1 || b.miny < a.miny - 1 || b.maxx > a.maxx + 1 || b.maxy > a.maxy + 1) return false;
    for (const auto& ring : p.rings())
        for (Vec v : ring)
            if (!area.contains(v)) return false;
    if (any_proper_cross(p, area)) return false;
    // A hole of the area inside the shape.
    return !vertex_inside(area, p, 1);
}

bool track_overlaps(const CoreShape& s, const Polygon& area, Closest* where) {
    if (area.empty() || !core_box(s, 0).overlaps(area.box())) return false;
    CoreShape a;
    a.poly = &area;
    const Closest c = closest_cores(s, a, s.r + 1);
    if (!(c.dist < s.r || c.dist == 0)) return false;
    if (where) *where = c;
    return true;
}

}  // namespace hd
