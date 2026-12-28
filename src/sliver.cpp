// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad 10.0.9, TransformShapeToPolygon with zero clearance and ERROR_INSIDE.
#include "sliver.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <stdexcept>

#include "connection_width.hpp"
#include "curve_utils.hpp"
#include "kicad_arc.hpp"
#include "track_checks.hpp"

namespace hd {
namespace {
using polyset::Point;
using polyset::Ring;
constexpr double low_def = polyset::copper_sliver.max_error;

std::int32_t nm(double x) {
    if (!(x >= INT32_MIN && x <= INT32_MAX)) throw std::overflow_error("copper outside the KiCad range");
    return static_cast<std::int32_t>(std::round(x));
}

void append(Ring& r, Vec p) {
    const Point q{nm(p.x), nm(p.y)};
    if (r.empty() || r.back() != q) r.push_back(q);
}

void append(PolySet& out, PolySet parts) {
    out.insert(out.end(), std::make_move_iterator(parts.begin()), std::make_move_iterator(parts.end()));
}

polyset::CurveOptions inside(double error) { return {nm(error), polyset::ErrorSide::Inside}; }

void line(PolySet& out, Vec a, Vec b, double width, double error) {
    append(out, polyset::oval(polyset::curve::point(a), polyset::curve::point(b), nm(width), inside(error)));
}

void circle(PolySet& out, Vec at, double radius, double error, double hole = 0) {
    const auto centre = polyset::curve::point(at);
    out.push_back({polyset::circle(centre, nm(radius), inside(error)), {}});
    if (hole > 0) out.back().holes.push_back(polyset::circle(centre, nm(hole), {nm(error), polyset::ErrorSide::Outside}));
}

// Board drawings and custom pad primitives use EDA_SHAPE.
void graphic(PolySet& out, const PadPrimitive& p, double error) {
    using Kind = PadPrimitive::Kind;
    if (p.kind == Kind::Line) return line(out, p.a, p.b, p.width, error);
    if (p.kind == Kind::Arc)
        return append(out, polyset::stroke_arc(polyset::curve::point(p.a), polyset::curve::point(p.mid),
                                               polyset::curve::point(p.b), nm(p.width), inside(error)));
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
            append(out, polyset::oval(a, b, nm(p.width), inside(error)));
        }
    }
    if (p.filled) out.push_back({std::move(r), {}});
}

// PAD::MergePrimitivesAsPolygon uses the project's error for the anchor
// and primitives. It joins them in the pad frame before it places the pad.
PolySet custom_pad(const PadCopper& c, const Pad& pad, double error) {
    PolySet anchor, parts;
    if (c.anchor == PadShapeKind::Rect) {
        const auto x = nm(c.size.x), y = nm(c.size.y);
        anchor.push_back({{{-x / 2, -y / 2}, {x - x / 2, -y / 2}, {x - x / 2, y - y / 2}, {-x / 2, y - y / 2}}, {}});
    } else {
        circle(anchor, {}, half_of(c.size.x), error);
    }
    for (const PadPrimitive& p : c.primitives)
        if (!p.proxy) graphic(parts, p, error);
    if (!parts.empty()) anchor = polyset::combine(polyset::Op::Union, anchor, polyset::simplify(std::move(parts)));
    const Vec centre = pad.at + kicad_rotate(c.offset, pad.angle);
    const auto place = [&](Ring& r) {
        for (Point& p : r) {
            const Vec v = centre + kicad_rotate({static_cast<double>(p.x), static_cast<double>(p.y)}, pad.angle);
            p = {nm(v.x), nm(v.y)};
        }
    };
    for (auto& region : anchor) {
        place(region.outline);
        for (Ring& h : region.holes) place(h);
    }
    return anchor;
}
}  // namespace

// SHAPE_LINE_CHAIN::Append and SHAPE_ARC::ConvertToPolyline. A polygon
// arc has zero width. Its first and last points stay on the circle.
bool append_polygon_arc(std::vector<Vec>& points, Vec start, Vec mid, Vec end) {
    using namespace polyset::curve;
    try {
        for (auto v : polyset::arc_chain(point(start), point(mid), point(end), 0, 1000))
            append_outline_point(points, vec(v));
        return true;
    } catch (const std::overflow_error&) {
        return false;
    }
}

std::optional<PadPrimitive> sliver_text_hull(const Text& text) {
    try {
        PolySet ink;
        for (const auto& s : text.strokes) line(ink, s.a, s.b, text.thickness, low_def);
        const auto glyphs = polyset::simplify(std::move(ink));
        double angle = text.angle;
        if (text.keep_upright) {
            angle = std::fmod(angle, 180.0);
            if (angle > 90) angle -= 180;
            if (angle <= -90) angle += 180;
        }
        Vec lo{INT32_MAX, INT32_MAX}, hi{INT32_MIN, INT32_MIN};
        for (const auto& glyph : glyphs) {
            for (Point point : glyph.outline) {
                const Vec q = kicad_rotate(polyset::curve::vec(point) - text.at, -angle);
                lo.x = std::min(lo.x, q.x);
                lo.y = std::min(lo.y, q.y);
                hi.x = std::max(hi.x, q.x);
                hi.y = std::max(hi.y, q.y);
            }
        }
        if (lo.x > hi.x || lo.y > hi.y) return {};
        PadPrimitive hull;
        hull.kind = PadPrimitive::Kind::Poly;
        hull.filled = true;
        for (Vec p : {lo, Vec{hi.x, lo.y}, hi, Vec{lo.x, hi.y}})
            hull.pts.push_back(text.at + kicad_rotate(p, angle));
        return hull;
    } catch (const std::overflow_error&) {
        return {};
    }
}

std::optional<PolySet> layer_copper(const Board& board, int layer, double max_error, ZonePlaneIndex* planes) {
    if (layer < 0 || layer >= 64 || ((board.sliver_unread >> layer) & 1)) return {};
    PolySet out;
    std::vector<std::size_t> cache_ids;
    try {
        // forEachGeometryItem visits tracks and vias in file order.
        OutlineCache line_cache;
        std::size_t track = 0;
        const auto tracks_to = [&](std::size_t end) {
            while (track < end && track < board.tracks.size()) {
                const Track& t = board.tracks[track++];
                if (t.layer != layer) continue;
                out.push_back({track_outline(t, &line_cache, polyset::copper_sliver), {}});
            }
        };
        // Consecutive vias often have the same diameter. Retain only
        // the last low-definition circle. Check the range after placement
        // for every via, including those that reuse the circle.
        Ring via_circle;
        std::int32_t last_radius = 0;
        for (const Via& v : board.vias) {
            tracks_to(static_cast<std::size_t>(v.preceding_tracks));
            if (layer < v.layer_from || layer > v.layer_to) continue;
            const auto radius = nm(half_of(v.size_on(layer)));
            if (via_circle.empty() || radius != last_radius) {
                via_circle = polyset::circle({}, radius, polyset::copper_sliver);
                last_radius = radius;
            }
            Ring path;
            path.reserve(via_circle.size());
            for (Point p : via_circle) append(path, v.at + polyset::curve::vec(p));
            out.push_back({std::move(path), {}});
        }
        tracks_to(board.tracks.size());

        // Board drawings and fills precede footprints. Each footprint has
        // its pads first, then its drawings, then its own zones.
        std::vector<const SliverGraphic*> drawings;
        std::vector<std::size_t> zones;
        for (const SliverGraphic& g : board.sliver_graphics)
            if (g.layer == layer) drawings.push_back(&g);
        for (std::size_t zi = 0; zi < board.zones.size(); ++zi)
            if (!board.zones[zi].rule_area) zones.push_back(zi);
        std::stable_sort(drawings.begin(), drawings.end(),
                         [](const SliverGraphic* a, const SliverGraphic* b) { return a->footprint < b->footprint; });
        std::stable_sort(zones.begin(), zones.end(), [&](std::size_t a, std::size_t b) {
            return board.zones[a].footprint < board.zones[b].footprint;
        });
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
                    append(out, custom_pad(c, p, max_error));
                } else {
                    auto points = union_pad_outline(c, p, polyset::copper_sliver);
                    if (points.empty()) return {};
                    out.push_back({std::move(points), {}});
                }
            }
            while (g != drawings.end() && (*g)->footprint == owner) {
                const SliverGraphic& sg = **g++;
                if (sg.curve) {
                    const auto pt = [&](std::size_t i) { return polyset::curve::point(sg.shape.pts[i]); };
                    append(out, polyset::stroke_bezier(pt(0), pt(1), pt(2), pt(3), nm(sg.shape.width), polyset::copper_sliver));
                } else {
                    graphic(out, sg.shape, low_def);
                }
            }
            while (z != zones.end() && board.zones[*z].footprint == owner) {
                const std::size_t zi = *z++;
                const Zone& zone = board.zones[zi];
                for (std::size_t fi = 0; fi < zone.fills.size(); ++fi) {
                    const ZoneFill& f = zone.fills[fi];
                    if (f.layer != layer) continue;
                    if (zone.thick_outline) return {};
                    const std::size_t ring_base = planes ? planes->base[zi][fi] : 0;
                    const auto& rings = f.poly.rings();
                    for (std::size_t ri = 0; ri < rings.size(); ++ri) {
                        const auto& points = rings[ri];
                        Ring r;
                        r.reserve(points.size());
                        for (Vec p : points) append(r, p);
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
        if (planes && !cache_ids.empty()) {
            cache_ids.resize(out.size(), SIZE_MAX);
            return polyset::simplify_cached(std::move(out), &planes->cache, cache_ids);
        }
        return polyset::simplify(std::move(out));
    } catch (const std::overflow_error&) {
        return {};
    }
}

}  // namespace hd
