// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/dangling.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "item_shape.hpp"
#include "kicad_poly.hpp"

namespace hd {

namespace {

// KiCad's getMinDist returns int, truncating VECTOR2I::Distance (double) to whole nanometres.
double whole_distance(Vec p, Vec q) { return std::trunc(length(p - q)); }

struct Ends {
    bool start = false, end = false;
};

class Finder {
public:
    Finder(const Board& b, const Connectivity& c, double max_error) : b_(b), c_(c), max_error_(max_error) {}

    bool track_dangles(std::size_t i, Vec& pos) {
        const Track& t = b_.tracks[i];
        // KiCad rounds half the width to whole nanometres, half up.
        const double reach = std::floor(t.width / 2 + 0.5);
        bool start = false, end = false;
        for (std::uint32_t k : c_.graph.neighbours(c_.graph.track(i))) {
            const CopperNode& n = c_.graph.nodes[k];
            const Ends hit = ends_on(t, reach, n);
            if (hit.start && hit.end) {
                if (n.kind != CopperKind::Track && n.kind != CopperKind::Graphic) return false;
                // KiCad's getMinDist uses both ends of a track but only GetPosition()
                // of a graphic, even when several strokes of the graphic touch the track.
                const auto index = static_cast<std::size_t>(n.index);
                auto nearest = [&](Vec p) {
                    if (n.kind == CopperKind::Graphic) return whole_distance(graphic_position(b_.graphics[index].geom), p);
                    const Track& o = b_.tracks[index];
                    return std::min(whole_distance(o.a, p), whole_distance(o.b, p));
                };
                (nearest(t.a) < nearest(t.b) ? start : end) = true;
            } else {
                start = start || hit.start;
                end = end || hit.end;
            }
            if (start && end) return false;
        }
        pos = start ? t.b : t.a;
        return true;
    }

    bool via_dangles(std::size_t i) const {
        const std::uint32_t node = c_.graph.via(i);
        const auto near = c_.graph.neighbours(node);
        if (near.empty()) return c_.graph.nodes[node].net > 0;
        const int first = c_.graph.nodes[near[0]].first_layer;
        return std::all_of(near.begin(), near.end(), [&](std::uint32_t k) { return c_.graph.nodes[k].first_layer == first; });
    }

private:
    const Board& b_;
    const Connectivity& c_;
    double max_error_;
    std::vector<CoreShape> shapes_;

    static CoreShape disc(Vec at, double r) {
        CoreShape s;
        s.a = s.b = at;
        s.r = r;
        return s;
    }

    // Which ends of t have the node's copper within `reach`, on the track's layer?
    Ends ends_on(const Track& t, double reach, const CopperNode& n) {
        const auto i = static_cast<std::size_t>(n.index);
        const CoreShape start = disc(t.a, reach), end = disc(t.b, reach);
        shapes_.clear();
        switch (n.kind) {
            case CopperKind::Graphic: graphic_shapes(b_.graphics.at(i), shapes_); break;
            case CopperKind::Island: {
                // Every island of the zone on the layer counts, not only the connected one.
                Ends hit;
                for (const ZoneFill& f : b_.zones.at(i).fills) {
                    if (f.layer != t.layer || f.poly.empty()) continue;
                    CoreShape fill;
                    fill.poly = &f.poly;
                    hit.start = hit.start || overlap(start, fill);
                    hit.end = hit.end || overlap(end, fill);
                }
                return hit;
            }
            case CopperKind::Track: {
                const Track& o = b_.tracks.at(i);
                if (o.curved) {
                    // TestTrackEndpointDangling calls Collide(point) on the other arc.
                    // Its integer circle can put both ends within reach (seed 2027045308).
                    if (!o.geom.line && !kicad_large_circle(o.geom.r)) {
                        const kicad_arc::ArcShape arc(o.a, o.mid, o.b, o.width);
                        return {arc.within(t.a, reach), arc.within(t.b, reach)};
                    }
                    const double r = reach + std::floor(o.width / 2);
                    return {std::round(closest_point_arc(t.a, o.geom).dist) <= r, std::round(closest_point_arc(t.b, o.geom).dist) <= r};
                }
                CoreShape segment = track_shape(o);
                segment.r = std::floor((o.width + 1) / 2);  // SHAPE_SEGMENT::Collide
                auto hit = [&](const CoreShape& tip) {
                    // A shared endpoint has zero distance, even for a zero-width track.
                    const Vec p = tip.a;
                    if ((p.x == o.a.x && p.y == o.a.y) || (p.x == o.b.x && p.y == o.b.y)) return true;
                    return overlap(segment, tip);
                };
                return {hit(start), hit(end)};
            }
            // A via or a plated pad without its pad on this layer is its bare hole.
            case CopperKind::Via: {
                const Via& v = b_.vias.at(i);
                const CoreShape via = v.bores.on(t.layer) ? bore_core(v) : via_shape(v, !(c_.via[i] >> t.layer & 1u), t.layer);
                return {overlap(via, start), overlap(via, end)};
            }
            case CopperKind::Pad: {
                const Pad& p = b_.pads.at(i);
                if (p.bores.on(t.layer)) {
                    shapes_.push_back(bore_core(p));
                    break;
                }
                const auto l = static_cast<std::size_t>(t.layer);
                const bool bare = p.attr == PadAttr::PTH && !(c_.pad[i] >> t.layer & 1u);
                const int variant = l < p.layer_shape.size() ? p.layer_shape[l] : 0;
                const auto index = static_cast<std::size_t>(variant);
                if (!bare && index < p.geoms.size() && p.geoms[index].shape == PadShapeKind::ChamferedRect) {
                    // PAD::buildEffectiveShape uses the project tolerance on the uncut corners.
                    auto rings = kicad_poly::pad(p.geoms[index], p.at, p.angle, max_error_);
                    if (!rings.empty()) {
                        const Polygon outline({std::move(rings.front().pts)});
                        CoreShape pad;
                        pad.poly = &outline;
                        return {overlap(start, pad), overlap(end, pad)};
                    }
                }
                pad_shapes(p, bare ? -1 : variant, shapes_);
                break;
            }
        }
        auto on = [&](const CoreShape& e) {
            return std::any_of(shapes_.begin(), shapes_.end(), [&](const CoreShape& s) { return overlap(s, e); });
        };
        return {on(start), on(end)};
    }
};

}  // namespace

std::vector<Dangling> find_dangling(const Board& b, const Connectivity& c, double max_error) {
    if (b.tracks.size() != c.graph.tracks || b.vias.size() != c.graph.vias)
        throw std::invalid_argument("board and copper graph have different track or via counts");
    std::vector<Dangling> out;
    Finder f(b, c, max_error);
    Vec pos;
    for (std::size_t i = 0; i < b.tracks.size(); ++i)
        if (f.track_dangles(i, pos)) out.push_back({false, static_cast<int>(i), pos});
    for (std::size_t i = 0; i < b.vias.size(); ++i)
        if (f.via_dangles(i)) out.push_back({true, static_cast<int>(i), b.vias[i].at});
    return out;
}

}  // namespace hd
