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

#include "kicad_arc.hpp"
#include "track_checks.hpp"

namespace hd {
namespace {
using kicad_int::P;
using polyset::Point;
using polyset::Ring;
constexpr double low_def = 20000;  // ARC_LOW_DEF in nm

std::int32_t nm(double x) {
    if (!(x >= INT32_MIN && x <= INT32_MAX)) throw std::overflow_error("copper outside the KiCad range");
    return static_cast<std::int32_t>(std::round(x));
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

double correction(double radius, double count) {
    return std::round(std::abs(radius * (1 - 1 / std::cos(std::numbers::pi / std::max(3.0, count)))));
}

void circle(PolySet& out, Vec at, double radius, double error, double hole = 0) {
    const auto make = [&](double r, bool outside) {
        double rad = static_cast<double>(nm(r));
        const int count = (arc_segments(rad, error, 360) + 7) / 8 * 8;
        if (outside) rad = static_cast<double>(nm(rad + correction(rad, count)));
        const double delta = 360.0 / count;
        Ring pts;
        pts.reserve(static_cast<std::size_t>(count));
        for (double angle = delta / 2; angle < 360; angle += delta) append(pts, at + kicad_rotate({rad, 0}, angle));
        return pts;
    };
    out.push_back({make(radius, false), {}});
    if (hole > 0) out.back().holes.push_back(make(hole, true));
}

// TransformArcToPolygon uses the height above the chord even when the mid
// point is off centre. It puts the error of the inner edge outside its circle.
void arc(PolySet& out, Vec a, Vec mid, Vec b, double width, double error) {
    for (Vec d : {b - a, mid - a, mid - b})
        if (std::max(std::abs(d.x), std::abs(d.y)) > INT32_MAX) throw std::overflow_error("arc span outside the KiCad range");
    const auto dist2 = kicad_int::squared_distance(integer(a), integer(b), integer(mid));
    if (dist2 < 4 || cross(mid - a, b - a) == 0) {
        line(out, a, b, width + (dist2 > 0 && dist2 < 4 ? 1 : 0), error);
        return;
    }
    if (cross(mid - a, b - a) < 0) std::swap(a, b);
    const double chord = length(b - a);
    const double height = cross(mid - a, b - a) / chord;
    const double half = chord / 2, radius = (half * half + height * height) / (2 * height);
    const double offset = radius - height, stroke = half_of(width);
    const Vec u{(b.x - a.x) / chord, (b.y - a.y) / chord}, normal{-u.y, u.x};
    double sweep = 2 * std::asin(std::min(1.0, half / radius));
    if (height > radius) sweep = 2 * std::numbers::pi - sweep;
    const double degrees = sweep / (std::numbers::pi / 180);
    Ring r;
    const auto cap = [&](Vec centre, double angle) {
        const int count = stroke < error ? 2 : arc_segments(stroke, error, 180) + 1;
        for (int i = 0; i <= count; ++i, angle += 180.0 / count)
            append(r, centre + Vec{stroke * kicad_cos(angle), stroke * kicad_sin(angle)});
    };
    const auto edge = [&](bool inner) {
        const double rad = radius + (inner ? -stroke : stroke);
        const double rounded = std::round(std::min(rad, static_cast<double>(INT32_MAX)));
        const int n = rounded < error ? 2 : arc_segments(rounded, error, degrees) + 1;
        const double step = sweep / n;
        const auto add = [&](double angle, double size) {
            const double along = size * std::sin(angle);
            append(r, (a + b) * 0.5 + u * (inner ? -along : along) + normal * (offset - size * std::cos(angle)));
        };
        if (inner) {
            const double outer = rad + correction(rounded, std::round(n * 360.0 / degrees));
            add(-sweep / 2, rad);
            for (int i = 0; i < n; ++i) add(-sweep / 2 + step * (i + 0.5), outer);
            add(sweep / 2, rad);
        } else {
            for (int i = 0; i <= n; ++i) add(-sweep / 2 + step * i, rad);
        }
    };
    cap(a, kicad_angle_deg(u * (-half / radius) - normal * (offset / radius)) - 180);
    edge(false);
    cap(b, kicad_angle_deg(u * (half / radius) - normal * (offset / radius)));
    if (radius > stroke) edge(true);
    out.push_back({std::move(r), {}});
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
    constexpr double accuracy = 1000;  // ARC_HIGH_DEF / 5
    const auto add = [&](Vec p) {
        if (points.empty() || points.back().x != p.x || points.back().y != p.y) points.push_back(p);
    };
    add(start);
    for (Vec d : {start, mid, end, end - start, mid - start, mid - end})
        if (std::max(std::abs(d.x), std::abs(d.y)) > INT32_MAX) return false;
    const Vec c = kicad_arc_center(start, mid, end);
    const double radius = length(start - c);
    if (radius >= accuracy / 2 && kicad_int::squared_distance(integer(start), integer(end), integer(mid)) >= 500 * 500) {
        double from = kicad_angle_deg(start - c);
        double sweep = kicad_angle_deg(end - c) - from;
        if (start.x == end.x && start.y == end.y) sweep = 360;
        else if (cross(end - mid, start - mid) > 0) {
            if (sweep < 0) sweep += 360;
        } else if (sweep > 0) {
            sweep -= 360;
        }
        if (from < 0) from += 360;
        if (sweep == 0 || radius > INT32_MAX) return false;
        const double r = std::trunc(radius);
        const int count = arc_segments(r, accuracy, std::abs(sweep));
        const double full = std::trunc(count * 360.0 / std::abs(sweep));
        const double outer = radius + correction(r, full) / 2;
        for (int i = 1; i < 2 * count; i += 2) {
            const double a = from + sweep * i / (2 * count);
            add({std::round(c.x + outer * kicad_cos(a)), std::round(c.y + outer * kicad_sin(a))});
        }
    }
    add(end);
    return true;
}

std::optional<PolySet> layer_copper(const Board& board, int layer, double max_error, ZonePlaneIndex* planes) {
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
        // Consecutive vias often have the same diameter. Retain only
        // the last low-definition circle. Check the range after placement
        // for every via, including those that reuse the circle.
        std::vector<P> via_circle;
        std::int32_t last_radius = 0;
        for (const Via& v : board.vias) {
            tracks_to(static_cast<std::size_t>(v.preceding_tracks));
            if (layer < v.layer_from || layer > v.layer_to) continue;
            const auto radius = nm(half_of(v.size_on(layer)));
            if (via_circle.empty() || radius != last_radius) {
                via_circle = circle_polygon(radius, low_def, 0);
                last_radius = radius;
            }
            out.push_back({ring(via_circle, v.at), {}});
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
                    auto points = pad_polygon(c, p.at, p.angle, low_def);
                    if (points.empty()) return {};
                    out.push_back({ring(points), {}});
                }
            }
            while (g != drawings.end() && (*g)->footprint == owner) {
                const SliverGraphic& sg = **g++;
                if (sg.curve) {
                    const auto pts = bezier_points(sg.shape.pts[0], sg.shape.pts[1], sg.shape.pts[2], sg.shape.pts[3], low_def);
                    for (std::size_t i = 1; i < pts.size(); ++i) line(out, pts[i - 1], pts[i], sg.shape.width, low_def);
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
