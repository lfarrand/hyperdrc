// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// See kicad_marker.hpp.
#include "kicad_marker.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <utility>

#include "hd/exclusions.hpp"
#include "courtyard.hpp"
#include "item_shape.hpp"
#include "track_checks.hpp"
#include "kicad_arc.hpp"
#include "kicad_creep.hpp"

namespace hd {

using kicad_int::P;
using kicad_int::Solid;

namespace {

constexpr double kReach = 1e9;  // nm: KiCad's products of coordinates fit 64 bits

P to_p(Vec v) { return {std::llround(v.x), std::llround(v.y)}; }
std::int64_t whole(double v) { return std::llround(v); }
bool near_origin(Vec v) { return std::abs(v.x) <= kReach && std::abs(v.y) <= kReach; }
std::size_t at(int i) { return static_cast<std::size_t>(i); }

void add(Markers& out, const Marker& m) {
    auto same_item = [](ItemRef a, ItemRef b) { return a.kind == b.kind && a.index == b.index; };
    for (const Marker& o : out.list)
        if (std::string_view(o.type) == m.type && o.at == m.at && same_item(o.main, m.main) && same_item(o.aux, m.aux)) return;
    out.list.push_back(m);
}

bool is_track(ItemRef r) { return r.kind == ItemKind::Track || r.kind == ItemKind::Via; }

// PAD::SameLogicalPadAs
bool same_logical_pad(const Pad& x, const Pad& y) { return x.footprint == y.footprint && !x.number.empty() && x.number == y.number; }

}  // namespace

std::string item_uuid(const Board& b, ItemRef r) {
    switch (r.kind) {
        case ItemKind::Track: return canonical_uuid(b.tracks[at(r.index)].uuid);
        case ItemKind::Via: return canonical_uuid(b.vias[at(r.index)].uuid);
        case ItemKind::Edge: return canonical_uuid(b.edges[at(r.index)].uuid);
        case ItemKind::Pad: return canonical_uuid(b.pads[at(r.index)].uuid);
        case ItemKind::Zone: return canonical_uuid(b.zones[at(r.index)].uuid);
        case ItemKind::Graphic: return canonical_uuid(b.graphic_item(at(r.index)).uuid);
        case ItemKind::Text: return canonical_uuid(b.text_item(at(r.index)).uuid);
        case ItemKind::MaskGraphic: return canonical_uuid(b.mask_graphics[at(r.index)].uuid);
        case ItemKind::Disabled: return canonical_uuid(b.disabled_items[at(r.index)].uuid);
        case ItemKind::Outline: return canonical_uuid(b.outline[at(r.index)].uuid);
        case ItemKind::EdgeText: return canonical_uuid(b.edge_texts[at(r.index)].uuid);
        case ItemKind::Board: return std::string(kNilUuid);
        case ItemKind::Footprint: return canonical_uuid(b.footprints[at(r.index)].uuid);
    }
    return "";
}

bool MarkerFinder::in_reach(ItemRef r) const {
    switch (r.kind) {
        case ItemKind::Track: return near_origin(b_.tracks[at(r.index)].a) && near_origin(b_.tracks[at(r.index)].b);
        case ItemKind::Via: return near_origin(b_.vias[at(r.index)].at);
        case ItemKind::Pad: {
            const Pad& p = b_.pads[at(r.index)];
            for (const PadCopper& c : p.copper)
                if (!near_origin({c.box.minx, c.box.miny}) || !near_origin({c.box.maxx, c.box.maxy})) return false;
            return near_origin(p.at);
        }
        case ItemKind::Graphic: {
            const auto& g = b_.graphics[at(r.index)];
            // A rotated endpoint can cross a rounding tie even if the start is fixed.
            return (g.footprint < 0 || std::fmod(b_.footprints[at(g.footprint)].angle, 90.0) == 0) &&
                   std::all_of(g.geom.pts.begin(), g.geom.pts.end(), near_origin);
        }
        case ItemKind::Edge: return near_origin(b_.edges[at(r.index)].a) && near_origin(b_.edges[at(r.index)].b);
        default: return false;
    }
}

// DRC_TEST_PROVIDER_CREEPAGE searches from the lower net code to the higher one.
// Solve walks the path back from its destination. The destination pad is thus
// the first item, and the point on that pad is the position of the marker.
std::optional<MarkerFinder::PadPath> MarkerFinder::pad_path(ItemRef a, ItemRef b) const {
    if (a.kind != ItemKind::Pad || b.kind != ItemKind::Pad ||
        at(a.index) >= b_.pads.size() || at(b.index) >= b_.pads.size()) return std::nullopt;
    const Pad& x = b_.pads[at(a.index)];
    const Pad& y = b_.pads[at(b.index)];
    auto round_pad = [](const Pad& p) {
        if (p.attr != PadAttr::SMD || p.has_hole() || p.free || !p.net || !std::has_single_bit(p.layers) || p.copper.size() != 1) return false;
        const PadCopper& c = p.copper.front();
        return c.kind == PadShapeKind::Circle && c.offset.x == 0 && c.offset.y == 0 && c.size.x == c.size.y && c.size.x > 0 &&
               std::fmod(c.size.x, 2) == 0;
    };
    if (!round_pad(x) || !round_pad(y) || !in_reach(a) || !in_reach(b) || x.layers != y.layers || x.net == y.net) return std::nullopt;
    if (at(x.net) >= b_.nets.size() || at(y.net) >= b_.nets.size()) return std::nullopt;
    const auto& names = b_.declared_nets;
    const auto first = std::find(names.begin(), names.end(), b_.nets[at(x.net)]);
    const auto second = std::find(names.begin(), names.end(), b_.nets[at(y.net)]);
    if (first == names.end() || second == names.end()) return std::nullopt;

    const auto paths = creep::kicad::circle_circle({x.at, x.copper.front().size.x / 2}, {y.at, y.copper.front().size.x / 2},
                                                    std::numeric_limits<double>::max());
    if (paths.empty() || paths.front().weight <= 0) return std::nullopt;
    const P from = to_p(paths.front().a1), to = to_p(paths.front().a2);
    const Marker marker = first < second ? Marker{vt::kCreepage, to, b, a} : Marker{vt::kCreepage, from, a, b};
    return PadPath{marker, paths.front().weight, from, to};
}

std::optional<MarkerFinder::PadPath> MarkerFinder::pad_path(const Violation& v) const {
    if (v.items.size() != 2 || v.path.size() != 2) return std::nullopt;
    const auto path = pad_path(v.items[0], v.items[1]);
    if (!path || path->distance != v.actual || path->from != to_p(v.path.front()) || path->to != to_p(v.path.back())) return std::nullopt;
    return path;
}

Markers MarkerFinder::creepage(const Violation& v) const {
    const Markers unknown{{}, false};
    const auto path = pad_path(v);
    if (!path) return unknown;
    const ItemRef a = v.items[0], b = v.items[1];
    const Pad& x = b_.pads[at(a.index)];
    const Pad& y = b_.pads[at(b.index)];

    // The pads must be the only copper of these nets. A second witness can win
    // a tie in KiCad. Also rule out tracks that can block the direct path in
    // KiCad even when the physical model finds a straight path.
    auto either = [&](int n) { return n == x.net || n == y.net; };
    // Another copper drawing can give a shorter path or a different witness.
    if (b_.incomplete_geometry || b_.unread_copper || !b_.graphics.empty()) return unknown;
    for (const Pad& p : b_.pads)
        if (p.attr == PadAttr::NPTH || (&p != &x && &p != &y && either(p.net))) return unknown;
    for (const Zone& z : b_.zones)
        if (either(z.net)) return unknown;
    for (std::size_t i = 0; i < b_.vias.size(); ++i)
        if (either(b_.vias[i].net) || either(flash_.via_net[i])) return unknown;
    const BBox span = segment_box(x.at, y.at, 1);
    for (std::size_t i = 0; i < b_.tracks.size(); ++i) {
        const Track& t = b_.tracks[i];
        if (either(t.net) || either(flash_.track_net[i]) || t.arc || span.overlaps(segment_box(t.a, t.b, t.width / 2))) return unknown;
    }

    // A rectangular outline outside the reach of either pad leaves no competing
    // path by way of a corner.
    const auto real_edge = [](const EdgeSeg& e) { return e.margin_layer < 0; };
    if (std::count_if(b_.edges.begin(), b_.edges.end(), real_edge) != 4) return unknown;
    const auto first = std::find_if(b_.edges.begin(), b_.edges.end(), real_edge);
    if (first->kind != "gr_rect" || b_.edges.end() - first < 4 || first[3].item != first->item) return unknown;
    const BBox rect = segment_box(first->a, first[2].a, 0);
    const double rx = x.copper.front().size.x / 2, ry = y.copper.front().size.x / 2;
    const BBox reach = segment_box(x.at, y.at, v.actual + std::max(rx, ry) + 1);
    if (reach.minx <= rect.minx || reach.miny <= rect.miny || reach.maxx >= rect.maxx || reach.maxy >= rect.maxy) return unknown;
    return {{path->marker}, true};
}

int MarkerFinder::net(ItemRef r) const {
    if (r.kind == ItemKind::Track) return flash_.track_net[at(r.index)];
    if (r.kind == ItemKind::Via) return flash_.via_net[at(r.index)];
    if (r.kind == ItemKind::Graphic) return flash_.graphic_net[at(r.index)];
    return b_.pads[at(r.index)].net;
}

std::uint64_t MarkerFinder::layers(ItemRef r) const {
    const std::size_t n = b_.copper_layers.size();
    const std::uint64_t board = n >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << n) - 1;
    std::uint64_t m = 0;
    if (r.kind == ItemKind::Track) {
        m = std::uint64_t{1} << b_.tracks[at(r.index)].layer;
    } else if (r.kind == ItemKind::Graphic) {
        const int layer = b_.graphics[at(r.index)].layer;
        if (layer >= 0) m = std::uint64_t{1} << layer;
    } else if (r.kind == ItemKind::Via) {
        const Via& v = b_.vias[at(r.index)];
        for (int l = v.layer_from; l <= v.layer_to; ++l) m |= std::uint64_t{1} << l;
    } else {
        m = b_.pads[at(r.index)].layers;
    }
    return m & board;
}

// Whether KiCad's search finds the item on a layer: a pad's hole goes through all of them.
bool MarkerFinder::in_tree(ItemRef r, int layer) const {
    return (layers(r) >> layer & 1u) || (r.kind == ItemKind::Pad && b_.pads[at(r.index)].has_hole());
}

// FlashLayer
bool MarkerFinder::has_pad(ItemRef r, int layer) const {
    if (r.kind == ItemKind::Via) return flash_.via[at(r.index)] >> layer & 1u;
    if (r.kind == ItemKind::Pad) return flash_.pad[at(r.index)] >> layer & 1u;
    return true;
}

// EDA_SHAPE::makeEffectiveShapes keeps the filled area before the strokes.
// Equal distances retain the first part. A custom pad starts with its anchor.
std::optional<MarkerFinder::Shape> MarkerFinder::parts(const PadCopper& c) {
    Shape out;
    for (const auto& part : c.parts) {
        if (part.curved) return std::nullopt;
        const P a = to_p(part.a), b = to_p(part.b);
        if (part.poly >= 0) {
            const auto& rings = c.polys[at(part.poly)].rings();
            if (rings.size() != 1 || rings[0].size() < 3) return std::nullopt;
            std::vector<P> pts;
            for (Vec v : rings[0]) pts.push_back(to_p(v));
            if (part.rect) {
                const auto& box = c.polys[at(part.poly)].box();
                out.push_back(Solid::rect(to_p({box.minx, box.miny}), to_p({box.maxx, box.maxy})));
            } else {
                out.push_back(Solid::simple(pts));
            }
            if (part.radius > 0)
                for (std::size_t i = 0; i < pts.size(); ++i)
                    out.push_back(Solid::segment(pts[i], pts[(i + 1) % pts.size()], whole(2 * part.radius)));
        } else if (part.stroke || a != b) {
            out.push_back(Solid::segment(a, b, whole(2 * part.radius)));
        } else {
            out.push_back(Solid::circle(a, whole(part.radius)));
        }
    }
    if (out.empty()) return std::nullopt;
    return out;
}

// PAD::buildEffectiveShape, for the shapes that it does not make of arcs.
std::optional<MarkerFinder::Shape> MarkerFinder::pad_copper(const Pad& p, int layer) const {
    const PadCopper& c = p.copper_on(layer);
    const P centre = to_p(p.at + kicad_rotate(c.offset, p.angle));
    auto place = [&](double x, double y) {
        const P q = to_p(kicad_rotate({x, y}, p.angle));
        return P{centre.x + q.x, centre.y + q.y};
    };
    double hx = half_of(c.size.x), hy = half_of(c.size.y);
    switch (c.kind) {
        case PadShapeKind::Circle: return Shape{Solid::circle(centre, whole(hx))};
        case PadShapeKind::Oval: {
            if (c.size.x == c.size.y) return Shape{Solid::circle(centre, whole(hx))};
            const double hw = std::min(hx, hy);
            const P d = to_p(kicad_rotate({hx - hw, hy - hw}, p.angle));
            return Shape{Solid::segment({centre.x - d.x, centre.y - d.y}, {centre.x + d.x, centre.y + d.y}, 2 * whole(hw))};
        }
        case PadShapeKind::Rect:
        case PadShapeKind::Trapezoid:
        case PadShapeKind::RoundRect: break;
        case PadShapeKind::ChamferedRect: {
            auto pts = pad_polygon(c, p.at, p.angle, r_.max_error);
            if (pts.size() < 3) return std::nullopt;
            return Shape{Solid::simple(std::move(pts))};
        }
        case PadShapeKind::Custom: return parts(c);
    }
    const double r = c.kind == PadShapeKind::RoundRect ? std::round(std::min(c.size.x, c.size.y) * c.rratio) : 0;
    Vec td{};
    if (r > 0) {
        hx -= r;
        hy -= r;
        if (hx < 100 && hy < 100) return Shape{Solid::circle(centre, whole(r))};
    } else if (c.kind == PadShapeKind::Trapezoid) {
        td = {half_of(c.delta.x), half_of(c.delta.y)};
    }
    std::vector<P> k;
    for (P q : {place(-hx - td.y, hy + td.x), place(hx + td.y, hy - td.x), place(hx - td.y, -hy + td.x), place(-hx + td.y, -hy - td.x)})
        if (k.empty() || !(k.back() == q)) k.push_back(q);  // SHAPE_LINE_CHAIN::Append
    if (k.size() < 3) return std::nullopt;
    Shape out;
    const bool flat = k.size() == 4 && ((k[0].y == k[1].y && k[1].x == k[2].x && k[2].y == k[3].y && k[3].x == k[0].x) ||
                                        (k[0].x == k[1].x && k[1].y == k[2].y && k[2].x == k[3].x && k[3].y == k[0].y));
    if (flat) out.push_back(Solid::rect({std::min(k[0].x, k[2].x), std::min(k[0].y, k[2].y)}, {std::max(k[0].x, k[2].x), std::max(k[0].y, k[2].y)}));
    else out.push_back(Solid::simple(k));
    if (r > 0) {
        if (k.size() != 4) return std::nullopt;
        for (std::size_t i = 0; i < 4; ++i) out.push_back(Solid::segment(k[i], k[(i + 1) % 4], 2 * whole(r)));
    }
    return out;
}

// GetEffectiveHoleShape
std::optional<Solid> MarkerFinder::hole(ItemRef r) const {
    if (r.kind == ItemKind::Via) {
        const Via& v = b_.vias[at(r.index)];
        return Solid::segment(to_p(v.at), to_p(v.at), whole(v.drill));
    }
    if (r.kind != ItemKind::Pad || !b_.pads[at(r.index)].has_hole()) return std::nullopt;
    const HoleShape& h = b_.pads[at(r.index)].hole;
    return Solid::segment(to_p(h.a), to_p(h.b), 2 * whole(h.radius));
}

// An item's copper on a layer, or its hole where it has no pad. A via with no pad there is a circle
// when KiCad starts from it (`queried`), and a segment of no length when it finds it.
std::optional<MarkerFinder::Shape> MarkerFinder::shape(ItemRef r, int layer, bool queried) const {
    if (r.kind == ItemKind::Track) {
        const Track& t = b_.tracks[at(r.index)];
        if (t.arc) return std::nullopt;
        return Shape{Solid::segment(to_p(t.a), to_p(t.b), whole(t.width))};
    }
    if (r.kind == ItemKind::Via) {
        const Via& v = b_.vias[at(r.index)];
        if (has_pad(r, layer)) return Shape{Solid::circle(to_p(v.at), whole(half_of(v.size)))};
        if (queried) return Shape{Solid::circle(to_p(v.at), whole(half_of(v.drill)))};
        return Shape{*hole(r)};
    }
    if (r.kind == ItemKind::Graphic) return parts(b_.graphics[at(r.index)].copper);
    if (has_pad(r, layer)) return pad_copper(b_.pads[at(r.index)], layer);
    if (const auto h = hole(r)) return Shape{*h};
    return std::nullopt;
}

void MarkerFinder::track_test(ItemRef track, ItemRef other, int layer, Markers& out) const {
    // A footprint graphic has a null net pointer. A connected item on net 0 still has a net.
    auto has_net = [&](ItemRef r) { return r.kind != ItemKind::Graphic || b_.graphics[at(r.index)].footprint < 0; };
    if ((net(track) == net(other) && has_net(track) == has_net(other)) || !in_tree(other, layer)) return;
    auto item_shape = shape(track, layer, true), other_shape = shape(other, layer, false);
    // An NPTH pad with no copper on the layer: only its hole counts.
    const bool no_copper = other.kind == ItemKind::Pad && !has_pad(other, layer) && b_.pads[at(other.index)].attr == PadAttr::NPTH;
    if (!item_shape || !other_shape) {
        out.complete = false;
        return;
    }
    ItemRef item = track;
    if (uuid(item) > uuid(other)) {
        std::swap(item, other);
        std::swap(item_shape, other_shape);
    }
    if (!no_copper && (r_.clearances || r_.shorts)) {
        const auto required = r_.clearance(item, other, layer);
        if (required && *required > 0) {
            if (item.kind == ItemKind::Track && other.kind == ItemKind::Track) {
                const Solid &s = (*item_shape)[0], &o = (*other_shape)[0];
                if (const auto p = kicad_int::intersection(s.a, s.b, o.a, o.b)) {
                    add(out, {vt::kTracksCrossing, *p, item, other});
                    return;
                }
            }
            const auto hit = kicad_int::collide(*item_shape, *other_shape, less_epsilon(*required));
            if (hit && !(has_net(item) && r_.net_tie(net(item), layer, hit->at, other)) &&
                !(has_net(other) && r_.net_tie(net(other), layer, hit->at, item))) {
                // KiCad tests the second net pointer after sorting by UUID.
                const bool is_short = hit->actual == 0 && has_net(other) && r_.shorts;
                if (is_short || r_.clearances) {
                    add(out, {is_short ? vt::kShorting : vt::kClearance, hit->at, item, other});
                    if (!r_.all_track_errors) return;
                }
            }
        }
    }
    if (!r_.holes) return;
    const std::pair<ItemRef, const Shape*> copper[] = {{item, &*item_shape}, {other, &*other_shape}};
    for (int i = 0; i < 2; ++i) {
        const ItemRef a = copper[i].first, b = copper[1 - i].first;
        const auto h = hole(b);
        if (!h || (b.kind == ItemKind::Via && !(layers(b) >> layer & 1u))) continue;
        const P centre{(h->a.x + h->b.x) / 2, (h->a.y + h->b.y) / 2};
        if (net(b) && r_.net_tie(net(b), layer, centre, a)) continue;
        const auto required = r_.hole_clearance(b, a, layer);
        if (!required) continue;
        if (const auto hit = kicad_int::collide(*copper[i].second, {*h}, less_epsilon(*required))) {
            add(out, {vt::kHoleClearance, hit->at, a, b});
            return;
        }
    }
}

void MarkerFinder::pad_test(ItemRef pad, ItemRef other, int layer, Markers& out) const {
    const Pad& p = b_.pads[at(pad.index)];
    const Pad* q = other.kind == ItemKind::Pad ? &b_.pads[at(other.index)] : nullptr;
    if (other.kind == ItemKind::Track || !in_tree(other, layer)) return;
    bool copper = q != nullptr, holes = r_.holes && (p.has_hole() || !q || q->has_hole());
    const bool one_pad = q && same_logical_pad(p, *q);
    if (const auto* fp = b_.footprint_at(p.footprint); fp && q && p.footprint == q->footprint) {
        const int g = fp->net_tie_group(p.number);
        if (g >= 0 && g == fp->net_tie_group(q->number)) copper = false;
    }
    if (p.attr == PadAttr::NPTH && !has_pad(pad, layer)) copper = false;
    if (q && q->attr == PadAttr::NPTH && !has_pad(other, layer)) copper = false;
    const int na = p.net, nb = net(other);
    if (nb && na == nb) return;
    if (one_pad) {
        auto unconnected = [&](int n) { return at(n) < b_.nets.size() && short_net_name(b_.nets[at(n)]).rfind("unconnected-(", 0) == 0; };
        if (copper && r_.shorts && na && !(unconnected(na) && unconnected(nb))) add(out, {vt::kShorting, to_p(q->at), pad, other});
        return;
    }
    if (!copper && !holes) return;
    const auto shape_p = shape(pad, layer, true), shape_q = shape(other, layer, true);
    if (!shape_p || !shape_q) {
        out.complete = false;
        return;
    }
    // An NPTH pad with no copper on the layer has no shape here, and its hole counts alone.
    const bool bare = p.attr == PadAttr::NPTH && !has_pad(pad, layer);
    if (copper && (r_.clearances || r_.shorts)) {
        const auto required = r_.clearance(pad, other, layer);
        if (required && *required > 0) {
            const auto hit = kicad_int::collide(*shape_p, *shape_q, less_epsilon(*required));
            if (hit && !r_.net_tie(na, layer, hit->at, other)) {
                const bool is_short = hit->actual == 0 && na && nb && r_.shorts;
                if (is_short || r_.clearances) {
                    add(out, {is_short ? vt::kShorting : vt::kClearance, hit->at, pad, other});
                    return;
                }
            }
        }
    }
    if (!holes) return;
    const auto required = r_.hole_clearance(pad, other, layer);
    if (!required || *required <= 0) return;
    auto test = [&](ItemRef a, const Shape& sa, ItemRef b) {
        const auto hit = kicad_int::collide(sa, {*hole(b)}, less_epsilon(*required));
        if (hit) add(out, {vt::kHoleClearance, hit->at, a, b});
        return hit.has_value();
    };
    if (q) {
        if (q->has_hole() && has_pad(pad, layer) && test(pad, *shape_p, other)) return;
        if (p.has_hole() && has_pad(other, layer)) test(other, *shape_q, pad);
    } else if (!bare && (layers(other) >> layer & 1u)) {
        test(pad, *shape_p, other);
    }
}

std::optional<Marker> MarkerFinder::arc_clearance(const Violation& v) const {
    if (v.items.size() != 2 || v.layer < 0 || !(v.actual > 0 && v.required > 0 && v.required <= kReach)) return std::nullopt;
    auto straight = [&](ItemRef r) { return r.kind == ItemKind::Track && !b_.tracks[at(r.index)].arc; };
    ItemRef line = v.items[0], curve = v.items[1];
    if (!straight(line)) std::swap(line, curve);
    if (!straight(line)) return std::nullopt;
    CoreShape arc;
    if (curve.kind == ItemKind::Track && b_.tracks[at(curve.index)].arc) {
        arc = track_shape(b_.tracks[at(curve.index)]);
    } else if (curve.kind == ItemKind::Graphic) {
        if (at(curve.index) >= b_.graphics.size()) return std::nullopt;
        const auto& g = b_.graphics[at(curve.index)];
        if (g.geom.shape != GraphicShape::Arc || g.geom.legacy_arc || g.copper.parts.size() != 1) return std::nullopt;
        if (g.geom.position_uncertain || g.geom.arc_end_uncertain) return std::nullopt;
        arc = core_of(g.copper, g.copper.parts.front());
    } else {
        return std::nullopt;
    }
    const auto pos = kicad_int::arc_segment_marker(arc, track_shape(b_.tracks[at(line.index)]), less_epsilon(whole(v.required)), v.actual);
    if (!pos) return std::nullopt;
    const auto a = uuid(line), b = uuid(curve);
    if (a.empty() || b.empty() || a == b) return std::nullopt;
    if (a > b) std::swap(line, curve);
    return Marker{vt::kClearance, *pos, line, curve};
}

Markers MarkerFinder::copper(ItemRef a, ItemRef b) const {
    Markers out;
    const std::string ua = uuid(a), ub = uuid(b);
    if (ua.empty() || ub.empty() || !in_reach(a) || !in_reach(b)) {
        out.complete = false;
        return out;
    }
    if (ua > ub) std::swap(a, b);  // KiCad starts from the lower uuid, or from the track
    if (is_track(b) && !is_track(a)) std::swap(a, b);
    // Graphic pairs and graphic/pad pairs run through testSingleLayerItemAgainstItem.
    if (a.kind == ItemKind::Pad && b.kind == ItemKind::Graphic) std::swap(a, b);
    if (is_track(a) || a.kind == ItemKind::Graphic)
        for (std::uint64_t m = layers(a); m; m &= m - 1) track_test(a, b, std::countr_zero(m), out);
    // A pad is tested against pads and vias too. With a via that adds a hole clearance.
    const ItemRef pad = is_track(a) ? b : a, other = is_track(a) ? a : b;
    if (pad.kind == ItemKind::Pad && other.kind != ItemKind::Track)
        for (std::uint64_t m = layers(pad); m; m &= m - 1) pad_test(pad, other, std::countr_zero(m), out);
    return out;
}

// DRC_TEST_PROVIDER_CONNECTIVITY::Run. HitTest checks the original item
// across all layers. If neither endpoint hits, use the chord midpoint even
// for an arc. A pad's tessellated boundary can disagree with its ideal shape.
Markers MarkerFinder::post_machined(const Violation& v) const {
    const ItemRef track = v.items[0], other = v.items[1];
    const auto& t = b_.tracks[at(track.index)];
    if (!in_reach(track) || !in_reach(other)) return {{}, false};
    auto hit = [&](Vec p) -> std::optional<bool> {
        if (other.kind == ItemKind::Via) {
            const auto& via = b_.vias[at(other.index)];
            const Vec d = p - via.at;
            const double r = half_of(via.widest());
            return d.x * d.x + d.y * d.y <= r * r;
        }
        const auto result = pad_hit(b_.pads[at(other.index)], to_p(p), r_.max_error);
        if (result == PadHit::Unsure) return std::nullopt;
        return result == PadHit::Yes;
    };
    P point = to_p((t.a + t.b) * 0.5);
    for (Vec p : {t.a, t.b}) {
        const auto inside = hit(p);
        if (!inside) return {{}, false};
        if (*inside) {
            point = to_p(p);
            break;
        }
    }
    return {{{vt::kPostMachined, point, track, other}}, true};
}

Markers MarkerFinder::holes(ItemRef a, ItemRef b, const char* type) const {
    Markers out;
    const std::string ua = uuid(a), ub = uuid(b);
    if (ua.empty() || ub.empty()) {
        out.complete = false;
        return out;
    }
    const bool swap = ua > ub;
    auto mark = [&](Vec centre) { add(out, {type, to_p(centre), swap ? b : a, swap ? a : b}); };
    // Each via that is not a micro via looks for holes, in file order, then each pad. A pair is
    // tested once in each of the two passes.
    ItemRef first = a, second = b;
    if (a.kind == b.kind && b.index < a.index) std::swap(first, second);
    for (ItemRef r : {first, second})
        if (r.kind == ItemKind::Via && !b_.vias[at(r.index)].micro) {
            mark(b_.vias[at(r.index)].at);
            break;
        }
    for (ItemRef r : {first, second})
        if (r.kind == ItemKind::Pad) {
            mark(b_.pads[at(r.index)].at);
            break;
        }
    return out;
}

Markers MarkerFinder::edge(ItemRef item, ItemRef edge) const {
    Markers out;
    std::optional<Shape> s;
    // KiCad tests a via or pad with its shape on its first padstack layer.
    if (item.kind == ItemKind::Pad) {
        const Pad& p = b_.pads[at(item.index)];
        if (p.layer_shape.empty()) s = p.attr == PadAttr::PTH ? shape(item, 0, true) : pad_copper(p, 0);
    } else if (is_track(item) || item.kind == ItemKind::Graphic) {
        s = shape(item, 0, true);
    }
    const auto required = r_.edge_clearance(item, edge);
    if (!s || !required || !in_reach(item)) {
        out.complete = false;
        return out;
    }
    // What is far away has no marker, whatever its shape.
    BBox reach{1e300, 1e300, -1e300, -1e300};
    auto grow = [&](P p, std::int64_t by) {
        const double x = static_cast<double>(p.x), y = static_cast<double>(p.y), r = static_cast<double>(by + *required + 1);
        reach = {std::min(reach.minx, x - r), std::min(reach.miny, y - r), std::max(reach.maxx, x + r), std::max(reach.maxy, y + r)};
    };
    for (const Solid& part : *s) {
        for (P p : part.pts) grow(p, 0);
        if (part.kind != Solid::Kind::Simple) grow(part.a, part.size), grow(part.b, part.size);
    }
    auto near = [&](const EdgeSeg* e) {
        const double radius = e->margin_layer >= 0 ? e->width / 2 : 0;
        if (e->curved) return reach.overlaps(arc_box(e->geom, radius));
        BBox box = segment_box(e->a, e->b, radius);
        // The Bezier curve can come closer than the segment between its ends.
        if (e->controls) {
            for (Vec p : {e->controls->first, e->controls->second}) {
                box.minx = std::min(box.minx, p.x - radius);
                box.maxx = std::max(box.maxx, p.x + radius);
                box.miny = std::min(box.miny, p.y - radius);
                box.maxy = std::max(box.maxy, p.y + radius);
            }
        }
        return reach.overlaps(box);
    };
    auto hole_box = [&](std::size_t pad) {
        const HoleShape& h = b_.pads[pad].hole;
        return segment_box(h.a, h.b, h.radius + 1);
    };
    auto test = [&](const Solid& piece) {
        const auto hit = kicad_int::collide(*s, {piece}, less_epsilon(*required));
        if (!hit) return;
        // A track can leave the board in the hole of a castellated pad.
        if (item.kind == ItemKind::Track)
            for (std::size_t i = 0; i < b_.pads.size(); ++i) {
                const Vec p{static_cast<double>(hit->at.x), static_cast<double>(hit->at.y)};
                if (!b_.pads[i].castellated || !b_.pads[i].has_hole() || !hole_box(i).overlaps(segment_box(p, p, 0))) continue;
                const auto h = hole({ItemKind::Pad, static_cast<int>(i)});
                if (h && kicad_int::collide({*h}, {Solid::segment(hit->at, hit->at, 0)}, 0)) return;
            }
        add(out, {vt::kEdgeClearance, hit->at, edge, item});
    };
    if (edge.kind == ItemKind::Pad) {
        if (reach.overlaps(hole_box(at(edge.index)))) test(*hole(edge));
        return out;
    }
    const int graphic = b_.edges[at(edge.index)].item;
    std::vector<const EdgeSeg*> pieces;
    for (std::size_t i = at(edge.index); i < b_.edges.size() && b_.edges[i].item == graphic; ++i) pieces.push_back(&b_.edges[i]);
    const auto width = pieces.front()->margin_layer >= 0 ? whole(pieces.front()->width) : 0;
    if (pieces.front()->margin_layer >= 0 && pieces.front()->filled) {
        // A solid interior can collide even when none of the sides is close.
        const auto& e = *pieces.front();
        const auto box = e.fill_poly >= 0 ? b_.edge_polys.at(at(e.fill_poly)).box() : arc_box(e.geom, 0);
        if (reach.overlaps(box) || std::any_of(pieces.begin(), pieces.end(), near)) out.complete = false;
        return out;
    }
    if (std::none_of(pieces.begin(), pieces.end(), near)) return out;
    if (pieces[0]->kind.ends_with("rect")) {
        // KiCad's four sides of a rectangle, from its low corner to its high corner. It does not
        // order the corners of a footprint's rectangle.
        // An oval also has four pieces. Two of them are arcs.
        if (pieces.size() != 4 || pieces[0]->footprint >= 0 ||
            std::any_of(pieces.begin(), pieces.end(), [](const EdgeSeg* e) { return e->curved; })) {
            out.complete = false;
            return out;
        }
        if (!near_origin(pieces[0]->a) || !near_origin(pieces[2]->a)) {
            out.complete = false;
            return out;
        }
        const P u = to_p(pieces[0]->a), v = to_p(pieces[2]->a);
        const P lo{std::min(u.x, v.x), std::min(u.y, v.y)}, hi{std::max(u.x, v.x), std::max(u.y, v.y)};
        const std::pair<P, P> sides[] = {{lo, {lo.x, hi.y}}, {lo, {hi.x, lo.y}}, {{hi.x, lo.y}, hi}, {{lo.x, hi.y}, hi}};
        for (const auto& [from, to] : sides) test(Solid::segment(from, to, width));
        return out;
    }
    for (const EdgeSeg* e : pieces) {
        if (!near(e)) continue;
        if (e->curved || e->controls || e->kind.ends_with("arc") || !near_origin(e->a) || !near_origin(e->b)) out.complete = false;
        else test(Solid::segment(to_p(e->a), to_p(e->b), width));
    }
    return out;
}

// DRC_RTREE::QueryColliding visits the triangles of the fill. Its first
// minimum wins. Only accept an order-independent point on one small fill.
Markers MarkerFinder::zone(const Violation& v) const {
    const Markers unknown{{}, false};
    const ItemRef item = v.items[0], zone = v.items[1];
    if (zone.kind != ItemKind::Zone || !in_reach(item) || v.layer < 0 || !(v.required > 0 && v.required <= kReach)) return unknown;
    const auto& z = b_.zones[at(zone.index)];
    if (z.thick_outline || z.fills.size() != 1 || z.fills[0].layer != v.layer) return unknown;
    const auto& fill = z.fills[0].poly;
    if (!fill.axis_rectangle() || fill.box().maxx - fill.box().minx >= 1e7 || fill.box().maxy - fill.box().miny >= 1e7)
        return unknown;  // KiCad partitions large polygons into a 10 mm grid.
    auto s = shape(item, v.layer, true);
    if (v.type == vt::kHoleClearance) {
        const auto h = hole(item);
        if (!h) return unknown;
        s = Shape{*h};
    }
    if (!s) return unknown;
    std::optional<kicad_int::Collision> best;
    bool tie = false;
    for (const auto& t : rectangle_triangles(fill.rings()[0], false)) {
        const auto hit = kicad_int::collide(*s, {Solid::simple({t[0], t[1], t[2]})}, less_epsilon(whole(v.required)));
        if (!hit) continue;
        if (!best || hit->actual < best->actual) {
            best = hit;
            tie = false;
        } else if (hit->actual == best->actual && hit->at != best->at) {
            tie = true;
        }
    }
    if (!best || tie || best->actual != whole(v.actual)) return unknown;
    return {{{v.type.c_str(), best->at, item, zone}}, true};
}

Markers MarkerFinder::keepout(ItemRef item, std::size_t zone) const {
    Markers out;
    if (zone >= b_.zones.size()) return {{}, false};
    const auto& rings = b_.zones[zone].outline;
    out.complete = in_reach(item) && rings.size() == 1 && std::all_of(rings[0].begin(), rings[0].end(), near_origin);
    if (item.kind == ItemKind::Pad && out.complete) {
        // A pad is a compound even when round. SHAPE_POLY_SET::Collide
        // tests it against triangles in order, unlike a bare via circle.
        const auto& p = b_.pads[at(item.index)];
        const auto triangles = rectangle_triangles(rings[0], true);
        if (triangles.empty() || !p.layer_shape.empty() || p.attr != PadAttr::SMD) return {{}, false};
        const auto copper = pad_copper(p, 0);
        if (!copper) return {{}, false};
        for (const auto& t : triangles) {
            const auto hit = kicad_int::collide(*copper, {Solid::simple({t[0], t[1], t[2]})}, 0);
            if (hit) return {{{vt::kNotAllowed, hit->at, item, kNoItem}}, true};
        }
        return {{}, false};
    }
    out.complete = out.complete && is_track(item);
    auto s = out.complete ? shape(item, 0, true) : std::nullopt;
    if (!s) {
        out.complete = false;
        return out;
    }
    std::vector<P> outline;
    for (Vec v : rings[0]) outline.push_back(to_p(v));
    if (item.kind == ItemKind::Via) (*s)[0].size = whole(half_of(b_.vias[at(item.index)].size));
    // The checker says that they touch. KiCad marks a via at its centre when Collide does not.
    if (const auto p = kicad_int::collide_outline(outline, (*s)[0])) add(out, {vt::kNotAllowed, *p, item, kNoItem});
    else if (item.kind == ItemKind::Via) add(out, {vt::kNotAllowed, position(item), item, kNoItem});
    return out;
}

P MarkerFinder::position(ItemRef r) const {
    switch (r.kind) {
        case ItemKind::Track: {
            const Track& t = b_.tracks[at(r.index)];
            return to_p(t.arc ? kicad_arc_center(t.a, t.mid, t.b) : t.a);
        }
        case ItemKind::Via: return to_p(b_.vias[at(r.index)].at);
        case ItemKind::Pad: return to_p(b_.pads[at(r.index)].at);
        case ItemKind::Graphic: return to_p(graphic_position(b_.graphic_item(at(r.index)).geom));
        case ItemKind::Text: return to_p(b_.text_item(at(r.index)).at);
        case ItemKind::MaskGraphic: return to_p(graphic_position(b_.mask_graphics[at(r.index)].geom));
        case ItemKind::Disabled: return to_p(b_.disabled_items[at(r.index)].at);
        case ItemKind::Outline: return to_p(b_.outline[at(r.index)].a);
        case ItemKind::EdgeText: return to_p(b_.edge_texts[at(r.index)].at);
        case ItemKind::Board: return {};
        case ItemKind::Footprint: return to_p(b_.footprints[at(r.index)].at);
        case ItemKind::Zone: {
            const auto& rings = b_.zones[at(r.index)].outline;
            return rings.empty() || rings[0].empty() ? P{} : to_p(rings[0][0]);
        }
        case ItemKind::Edge: break;
    }
    return {};
}

}  // namespace hd
