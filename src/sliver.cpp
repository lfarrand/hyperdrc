// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9, TransformShapeToPolygon with zero clearance and ERROR_INSIDE.
#include "sliver.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
#include <numbers>
#include <stdexcept>

#include "curve_utils.hpp"
#include "graphic_outline.hpp"
#include "kicad_arc.hpp"
#include "track_checks.hpp"
#include "text_strokes.hpp"

namespace hd {
namespace {
using kicad_int::P;
using polyset::Point;
using polyset::Ring;
constexpr double low_def = 20000;  // ARC_LOW_DEF in nm

std::int32_t nm(double x) {
    if (!(x >= INT32_MIN && x <= INT32_MAX)) throw std::overflow_error("copper outside the KiCad range");
    // Saved fills and translated circle vertices usually have whole nm.
    const auto i = static_cast<std::int32_t>(x);
    return x == i ? i : static_cast<std::int32_t>(std::round(x));
}

P integer(Vec v) { return {nm(v.x), nm(v.y)}; }

void append(Ring& r, Vec p) {
    const Point q{nm(p.x), nm(p.y)};
    if (r.empty() || r.back() != q) r.push_back(q);
}

Ring ring(const std::vector<P>& points, Vec centre = {}) {
    Ring r;
    r.reserve(points.size());
    for (P p : points) append(r, centre + Vec{static_cast<double>(p.x), static_cast<double>(p.y)});
    return r;
}

void append(PolySet& out, PolySet parts) {
    out.insert(out.end(), std::make_move_iterator(parts.begin()), std::make_move_iterator(parts.end()));
}

void line(PolySet& out, Vec a, Vec b, double width, double error) {
    out.push_back({ring(oval_polygon(integer(a), integer(b), nm(width) / 2, error, 0)), {}});
}

// PCB_TEXT uses the bounds of the stroke polygons in text coordinates.
// PCB_TEXTBOX fills the box and adds the border only when it is enabled.
void text_copper(PolySet& out, const Text& t) {
    Vec a, b;
    const bool box = t.kind == Text::Box;
    const double angle = box ? 0 : text_draw_angle(t);
    if (box) {
        a = t.box_start;
        b = t.box_end;
    } else {
        if (t.strokes.empty()) return;
        a = {INT32_MAX, INT32_MAX};
        b = {INT32_MIN, INT32_MIN};
        for (const auto& stroke : t.strokes) {
            for (P p : oval_polygon(integer(stroke.a), integer(stroke.b), nm(stroke.radius), low_def, 0)) {
                const Vec v = kicad_rotate(Vec{double(p.x), double(p.y)} - t.at, -angle);
                a = {std::min(a.x, v.x), std::min(a.y, v.y)};
                b = {std::max(b.x, v.x), std::max(b.y, v.y)};
            }
        }
    }
    Ring corners;
    Vec prev{a.x, b.y};
    for (Vec p : {a, Vec{b.x, a.y}, b, prev}) {
        append(corners, box ? p : t.at + kicad_rotate(p, angle));
        if (box && t.sliver_border > 0) line(out, prev, p, t.sliver_border, low_def);
        prev = p;
    }
    out.push_back({std::move(corners), {}});
}

// Cached inside-error oval template for straight tracks on one layer.
struct LineCache {
    struct Caps {
        std::vector<P> right;
        std::vector<P> left;
    };
    std::map<std::int64_t, Caps> by_radius;

    void add(PolySet& out, Vec a, Vec b, double width) {
        P start = integer(a), end = integer(b);
        const std::int64_t radius = nm(width) / 2;
        if (end.x < start.x) std::swap(start, end);
        const Vec along{static_cast<double>(end.x - start.x), static_cast<double>(end.y - start.y)};
        const double turn = -kicad_angle_deg(along);
        const std::int64_t len = std::llround(kicad_norm(along));
        auto it = by_radius.find(radius);
        if (it == by_radius.end()) {
            const int count = (arc_segments(static_cast<double>(radius), low_def, 360) + 7) / 8 * 8;
            const double delta = 360.0 / count;
            auto rot = [](P p, double deg) {
                const Vec r = kicad_rotate({static_cast<double>(p.x), static_cast<double>(p.y)}, deg);
                return P{std::llround(r.x), std::llround(r.y)};
            };
            Caps caps;
            caps.right.push_back({0, radius});
            for (double angle = delta / 2; angle < 180; angle += delta) caps.right.push_back(rot({0, radius}, angle));
            caps.right.push_back({0, -radius});
            caps.left.push_back({0, -radius});
            for (double angle = delta / 2; angle < 180; angle += delta) caps.left.push_back(rot({0, -radius}, angle));
            caps.left.push_back({0, radius});
            it = by_radius.emplace(radius, std::move(caps)).first;
        }
        double d = std::fmod(turn, 360.0);
        if (d < 0) d += 360.0;
        const int quarter = d == 0.0 ? 0 : d == 90.0 ? 1 : d == 180.0 ? 2 : d == 270.0 ? 3 : -1;
        const double s = quarter < 0 ? kicad_sin(d) : 0.0;
        const double c = quarter < 0 ? kicad_cos(d) : 1.0;
        Ring r;
        r.reserve(it->second.right.size() + it->second.left.size());
        auto emit = [&](P p) {
            P rp;
            if (quarter == 0) rp = p;
            else if (quarter == 1) rp = {p.y, -p.x};
            else if (quarter == 2) rp = {-p.x, -p.y};
            else if (quarter == 3) rp = {-p.y, p.x};
            else {
                const double x = static_cast<double>(p.x), y = static_cast<double>(p.y);
                rp = {std::llround(y * s + x * c), std::llround(y * c - x * s)};
            }
            const std::int64_t gx = rp.x + start.x, gy = rp.y + start.y;
            if (!std::in_range<std::int32_t>(gx) || !std::in_range<std::int32_t>(gy))
                throw std::overflow_error("copper outside the KiCad range");
            const Point q{static_cast<std::int32_t>(gx), static_cast<std::int32_t>(gy)};
            if (r.empty() || r.back() != q) r.push_back(q);
        };
        for (P p : it->second.right) emit({p.x + len, p.y});
        for (P p : it->second.left) emit(p);
        out.push_back({std::move(r), {}});
    }
};

void circle(PolySet& out, Vec at, double radius, double error, double hole = 0) {
    const auto make = [&](double r, polyset::ErrorSide side) {
        // The converter closes the path explicitly. Keep each vertex once in a ring.
        auto path = polyset::circle({}, nm(r), {nm(error), side});
        if (path.size() > 1) path.pop_back();
        for (auto& p : path) p = polyset::curve::point(at + polyset::curve::vec(p));
        return path;
    };
    out.push_back({make(radius, polyset::ErrorSide::Inside), {}});
    if (hole > 0) out.back().holes.push_back(make(hole, polyset::ErrorSide::Outside));
}

void arc(PolySet& out, Vec a, Vec mid, Vec b, double width, double error) {
    using polyset::curve::point;
    append(out, polyset::stroke_arc(point(a), point(mid), point(b), nm(width), {nm(error), polyset::ErrorSide::Inside}));
}

// Board drawings and custom pad primitives use EDA_SHAPE.
void graphic(PolySet& out, const PadPrimitive& p, double error) {
    using Kind = PadPrimitive::Kind;
    if (p.kind == Kind::Line) return line(out, p.a, p.b, p.width, error);
    if (p.kind == Kind::Arc) return arc(out, p.a, p.mid, p.b, p.width, error);
    if (p.kind == Kind::Circle) {
        const double radius = std::round(kicad_norm(p.b - p.a)), half = half_of(p.width);
        const double hole = p.filled ? 0 : radius - half;
        return circle(out, p.a, hole > 0 ? hole + p.width : radius + half, error, hole);
    }
    Ring r;
    if (p.kind == Kind::Rect && p.pts.empty()) {
        for (Vec q : {p.a, Vec{p.b.x, p.a.y}, p.b, Vec{p.a.x, p.b.y}}) append(r, q);
    } else {
        for (Vec q : (p.sliver_pts.empty() ? p.pts : p.sliver_pts)) append(r, q);
    }
    if (p.filled && p.kind == Kind::Poly && p.width > 0) {
        append(out, polyset::offset({{std::move(r), {}}}, nm(p.width) / 2, polyset::Join::Round, nm(error)));
        return;
    }
    if (!p.filled || p.width > 0) {
        for (std::size_t i = 0; i < r.size(); ++i) {
            const Point a = r[i], b = r[(i + 1) % r.size()];
            out.push_back({ring(oval_polygon({a.x, a.y}, {b.x, b.y}, nm(p.width) / 2, error, 0)), {}});
        }
    }
    if (p.filled) out.push_back({std::move(r), {}});
}

// PCB_SHAPE::TransformShapeToPolygon passes includeFill=false. EDA_SHAPE
// treats hatching as solid in that mode. Use the same placed drawing as
// the other copper checks, including rectangles rotated into polygons.
void drawing(PolySet& out, const GraphicGeom& g) {
    using polyset::curve::point;
    const auto& pts = g.pts;
    if (g.shape == GraphicShape::Poly && pts.size() < 3) return;  // IsPolyShapeValid
    const Vec a = pts[0], b = pts[1];
    PadPrimitive p;
    p.width = g.width;
    p.filled = g.filled;
    p.a = a;
    p.b = b;
    switch (g.shape) {
        case GraphicShape::Line: return line(out, a, b, g.width, low_def);
        case GraphicShape::Arc: {
            if (g.arc_reversed && g.arc_centre) {
                const auto mid = shape_arc_points({*g.arc_centre, pts[2], a}).mid;
                return arc(out, pts[2], mid, a, g.width, low_def);
            }
            return arc(out, a, b, pts[2], g.width, low_def);
        }
        case GraphicShape::Curve:
            return append(out, polyset::stroke_bezier(point(a), point(b), point(pts[2]), point(pts[3]),
                                                      nm(g.width), polyset::copper_sliver));
        case GraphicShape::Circle: p.kind = PadPrimitive::Kind::Circle; break;
        case GraphicShape::Poly:
            p.kind = PadPrimitive::Kind::Poly;
            p.pts = pts;
            break;
        case GraphicShape::Rect:
            if (g.corner_radius <= 0) {
                p.kind = PadPrimitive::Kind::Rect;
                break;
            }
            if (g.filled) {
                const Vec centre{std::floor((a.x + b.x) / 2), std::floor((a.y + b.y) / 2)};
                const Vec size{std::abs(a.x - b.x), std::abs(a.y - b.y)};
                out.push_back({polyset::round_rect(point(centre), point(size), nm(g.corner_radius), 0,
                                                   polyset::copper_sliver, nm(g.width) / 2), {}});
                return;
            }
            // Stroke each corner once, even when the last arc closes the chain.
            const auto chain = rect_chain(a, b, g.corner_radius, low_def);
            const auto& v = chain.points;
            for (std::size_t i = 0; i < v.size();) {
                const auto corner = std::ranges::find(chain.arcs, i, &OutlineArc::first);
                if (corner == chain.arcs.end()) {
                    line(out, v[i], v[(i + 1) % v.size()], g.width, low_def);
                    ++i;
                } else {
                    arc(out, v[i], corner->mid, v[(i + corner->segments) % v.size()], g.width, low_def);
                    i += corner->segments;
                }
            }
            return;
    }
    graphic(out, p, low_def);
}

}  // namespace

// PAD::MergePrimitivesAsPolygon uses the project's error for the anchor
// and primitives. It joins them in the pad frame before it places the pad.
PolySet merge_pad_primitives(const PadGeom& g, double error) {
    PolySet anchor, parts;
    if (g.anchor == PadShapeKind::Rect) {
        const auto x = nm(g.size.x), y = nm(g.size.y);
        anchor.push_back({{{-x / 2, -y / 2}, {x - x / 2, -y / 2}, {x - x / 2, y - y / 2}, {-x / 2, y - y / 2}}, {}});
    } else {
        circle(anchor, {}, half_of(g.size.x), error);
    }
    for (const PadPrimitive& p : g.primitives) {
        if (p.proxy) continue;
        if (p.kind == PadPrimitive::Kind::Arc) {
            // SetArcGeometry can swap the ends. GetArcMid then loses the cached file midpoint.
            const auto d = drawn_arc(p.a, p.mid, p.b);
            const Vec mid = d.start.x == p.a.x && d.start.y == p.a.y ? p.mid : shape_arc_points(d).mid;
            arc(parts, d.start, mid, d.end, p.width, error);
        } else {
            graphic(parts, p, error);
        }
    }
    parts = polyset::simplify(std::move(parts));
    if (!parts.empty()) {
        // Fracture splits an edge at each cut. Those vertices survive rotation
        // and can change both the nearest point and the angle at the next tip.
        auto merged = polyset::combine(polyset::Op::Union, anchor, parts);
        anchor.clear();
        for (Ring& r : polyset::fracture(std::move(merged))) anchor.push_back({std::move(r), {}});
    }
    return anchor;
}

PolySet custom_pad_polygon(const PadGeom& g, const Pad& pad, double error) {
    PolySet anchor = merge_pad_primitives(g, error);
    const Vec centre = pad.at + kicad_rotate(g.offset, pad.angle);
    for (auto& region : anchor)
        for (Point& p : region.outline)
            p = polyset::curve::point(centre + kicad_rotate(polyset::curve::vec(p), pad.angle));
    return anchor;
}

// SHAPE_LINE_CHAIN::Append and SHAPE_ARC::ConvertToPolyline. A polygon
// arc has zero width. Its first and last points stay on the circle.
bool append_polygon_arc(std::vector<Vec>& points, Vec start, Vec mid, Vec end) {
    using polyset::curve::point;
    try {
        for (Point p : polyset::arc_chain(point(start), point(mid), point(end), 0, 1000)) {
            if (points.empty() || points.back().x != p.x || points.back().y != p.y)
                points.push_back(polyset::curve::vec(p));
        }
    } catch (const std::overflow_error&) {
        return false;
    }
    return true;
}

std::optional<PolySet> layer_copper(const Board& board, int layer, double max_error, ZonePlaneIndex* planes,
                                    int fill_layer) {
    if (fill_layer < 0) fill_layer = layer;
    if (layer < 0 || layer >= 64 || ((board.sliver_unread >> layer) & 1)) return {};
    PolySet out;
    std::vector<std::size_t> cache_ids;
    try {
        // forEachGeometryItem visits tracks and vias in file order.
        LineCache line_cache;
        std::size_t track = 0;
        const auto tracks_to = [&](std::size_t end) {
            while (track < end && track < board.tracks.size()) {
                const Track& t = board.tracks[track++];
                if (t.layer != layer) continue;
                if (t.arc) arc(out, t.a, t.mid, t.b, t.width, low_def);
                else line_cache.add(out, t.a, t.b, t.width);
            }
        };
        // The file can alternate drill types. Cache each radius on this
        // layer. Pads and vias have different minimum segment counts.
        std::map<std::int32_t, std::vector<P>> via_circles, pad_circles;
        for (const Via& v : board.vias) {
            tracks_to(static_cast<std::size_t>(v.preceding_tracks));
            if (layer < v.layer_from || layer > v.layer_to) continue;
            const auto radius = nm(half_of(v.size_on(layer)));
            auto [it, added] = via_circles.try_emplace(radius);
            if (added) it->second = circle_polygon(radius, low_def, 0);
            out.push_back({ring(it->second, v.at), {}});
        }
        tracks_to(board.tracks.size());

        // Board drawings and fills precede footprints. Each footprint has
        // its pads first, then its drawings, then its own zones.
        std::vector<const CopperGraphic*> drawings;
        std::vector<std::size_t> zones;
        for (const CopperGraphic& g : board.graphics)
            if (g.layer == layer) drawings.push_back(&g);
        for (std::size_t zi = 0; zi < board.zones.size(); ++zi)
            if (!board.zones[zi].rule_area) zones.push_back(zi);
        std::stable_sort(drawings.begin(), drawings.end(),
                         [](const CopperGraphic* a, const CopperGraphic* b) { return a->footprint < b->footprint; });
        std::stable_sort(zones.begin(), zones.end(), [&](std::size_t a, std::size_t b) {
            return board.zones[a].footprint < board.zones[b].footprint;
        });
        std::vector<const Text*> texts;
        for (const Text& t : board.texts)
            if (t.layer == layer && (!t.hidden || t.kind == Text::Box)) texts.push_back(&t);
        std::stable_sort(texts.begin(), texts.end(), [](const Text* a, const Text* b) { return a->footprint < b->footprint; });
        auto text = texts.begin();
        auto g = drawings.begin();
        auto z = zones.begin();
        auto pad = board.pads.begin();
        for (int owner = -1; owner < static_cast<int>(board.footprints.size()); ++owner) {
            while (pad != board.pads.end() && pad->footprint == owner) {
                const Pad& p = *pad++;
                if (!p.has_hole() && !p.on_layer(layer)) continue;
                if (p.copper.empty()) return {};
                const PadCopper& c = p.copper_on(layer);
                nm(c.size.x);
                nm(c.size.y);
                if (c.kind == PadShapeKind::Custom) {
                    if (!c.custom) return {};
                    append(out, custom_pad_polygon(*c.custom, p, max_error));
                } else if (c.kind == PadShapeKind::Circle && c.offset.x == 0 && c.offset.y == 0) {
                    // PAD::ShapePos rounds the centre before placing the circle.
                    auto [it, added] = pad_circles.try_emplace(nm(half_of(c.size.x)));
                    if (added) it->second = pad_copper_polygon(c, {}, 0, low_def);
                    out.push_back({ring(it->second, {std::round(p.at.x), std::round(p.at.y)}), {}});
                } else {
                    auto points = pad_copper_polygon(c, p.at, p.angle, low_def);
                    if (points.empty()) return {};
                    out.push_back({ring(points), {}});
                }
            }
            while (g != drawings.end() && (*g)->footprint == owner) drawing(out, (*g++)->geom);
            while (text != texts.end() && (*text)->footprint == owner) text_copper(out, **text++);
            while (z != zones.end() && board.zones[*z].footprint == owner) {
                const std::size_t zi = *z++;
                const Zone& zone = board.zones[zi];
                for (std::size_t fi = 0; fi < zone.fills.size(); ++fi) {
                    const ZoneFill& f = zone.fills[fi];
                    if (f.layer != fill_layer) continue;
                    if (zone.thick_outline) return {};
                    const std::size_t ring_base = planes ? planes->base[zi][fi] : 0;
                    const auto& rings = f.poly.rings();
                    for (std::size_t ri = 0; ri < rings.size(); ++ri) {
                        if (planes && planes->cache.slots[ring_base + ri].plane) {
                            cache_ids.resize(out.size(), SIZE_MAX);
                            cache_ids.push_back(ring_base + ri);
                            out.emplace_back();
                            continue;
                        }
                        const auto& points = rings[ri];
                        // Convert each saved vertex once. Keep the first
                        // point in each run of equal rounded coordinates.
                        Ring r(points.size());
                        auto end = r.begin();
                        for (Vec p : points) {
                            const Point q{nm(p.x), nm(p.y)};
                            if (end == r.begin() || end[-1] != q) *end++ = q;
                        }
                        r.erase(end, r.end());
                        if (planes) {
                            cache_ids.resize(out.size(), SIZE_MAX);
                            cache_ids.push_back(r.size() == points.size() ? ring_base + ri : SIZE_MAX);
                        }
                        out.push_back({std::move(r), {}});
                    }
                }
            }
        }
        if (pad != board.pads.end() || g != drawings.end() || z != zones.end()) return {};
        if (planes) {
            if (!cache_ids.empty()) cache_ids.resize(out.size(), SIZE_MAX);
            return polyset::simplify_cached(std::move(out), &planes->cache, cache_ids);
        }
        return polyset::simplify(std::move(out));
    } catch (const std::invalid_argument&) {
        return {};
    } catch (const std::runtime_error&) {
        return {};
    }
}

}  // namespace hd
