// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// See padstack.hpp. Ported from KiCad 10.0.9: pcbnew/pad.cpp (CheckPad, doCheckPad,
// IsOnCopperLayer), pcbnew/footprint.cpp (CheckNetTies) and common/eda_shape.cpp (hitTest).
//
// Four messages in KiCad's source can't come from a board file, and are not here: "SMD pad has
// a hole" (the parser takes the drill away), "negative corner radius" and "corner size will
// make pad circular" (it limits the ratio to 0..0.5), and "PTH pad hole not fully inside
// copper" (only the pad dialog asks for it).
#include "padstack.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "connection_width.hpp"
#include "core_shape.hpp"
#include "hd/polyset.hpp"
#include "kicad_arc.hpp"
#include "kicad_int.hpp"
#include "kicad_poly.hpp"
#include "sliver.hpp"

namespace hd {

namespace {

using kicad_poly::Region;
using kicad_poly::Rings;

// A pad this large in both directions has copper that rounding to whole nm can't take away.
constexpr double kSolid = 1000;

bool fits(const PadPrimitive& p) {
    using kicad_poly::fits;
    return !p.approximate && fits(p.a) && fits(p.b) && fits(p.mid) && p.width <= kicad_poly::kReach &&
           std::all_of(p.corners().begin(), p.corners().end(), [](Vec v) { return kicad_poly::fits(v); });
}

// EDA_SHAPE::computeArcBBox (common/eda_shape.cpp:1909): start, end, centre when filled, and
// each cardinal extremum crossed from t1 to t2 (both normalized to [0, 360)).
BBox compute_arc_bbox(const PadPrimitive& p) {
    const DrawnArc d = drawn_arc(p.a, p.mid, p.b);
    BBox b = segment_box(d.start, d.end, 0);
    auto merge = [&](Vec v) {
        b.minx = std::min(b.minx, v.x);
        b.miny = std::min(b.miny, v.y);
        b.maxx = std::max(b.maxx, v.x);
        b.maxy = std::max(b.maxy, v.y);
    };
    if (p.filled) merge(d.centre);
    const double radius = std::round(length(d.start - d.centre));
    auto norm360 = [](double a) { return a < 0 ? a + 360 : (a >= 360 ? 0.0 : a); };
    const double t1 = norm360(kicad_angle_deg(d.start - d.centre));
    const double t2 = norm360(kicad_angle_deg(d.end - d.centre));
    if (t2 > t1) {
        if (t1 < 0 && t2 > 0) merge({d.centre.x + radius, d.centre.y});
        if (t1 < 90 && t2 > 90) merge({d.centre.x, d.centre.y + radius});
        if (t1 < 180 && t2 > 180) merge({d.centre.x - radius, d.centre.y});
        if (t1 < 270 && t2 > 270) merge({d.centre.x, d.centre.y - radius});
    } else {
        if (t1 < 0 || t2 > 0) merge({d.centre.x + radius, d.centre.y});
        if (t1 < 90 || t2 > 90) merge({d.centre.x, d.centre.y + radius});
        if (t1 < 180 || t2 > 180) merge({d.centre.x - radius, d.centre.y});
        if (t1 < 270 || t2 > 270) merge({d.centre.x, d.centre.y - radius});
    }
    return b;
}

// Width and height of EDA_SHAPE::getBoundingBox.
Vec box_size(const PadPrimitive& p) {
    BBox b = segment_box(p.a, p.b, 0);
    switch (p.kind) {
        case PadPrimitive::Kind::Line:
        case PadPrimitive::Kind::Rect: break;
        case PadPrimitive::Kind::Arc: b = compute_arc_bbox(p); break;
        case PadPrimitive::Kind::Circle: b = segment_box(p.a, p.a, std::max(1.0, std::round(length(p.b - p.a)))); break;
        case PadPrimitive::Kind::Poly:
            if (p.corners().empty()) return {};
            b = segment_box(p.corners()[0], p.corners()[0], 0);
            for (Vec v : p.corners()) b = {std::min(b.minx, v.x), std::min(b.miny, v.y), std::max(b.maxx, v.x), std::max(b.maxy, v.y)};
            break;
    }
    const double w = 2 * half_of(p.width);
    return {b.maxx - b.minx + w, b.maxy - b.miny + w};
}

// Whether a pad's shape can be drawn as KiCad draws it.
bool can_draw(const Pad& p, const PadGeom& g) {
    using kicad_poly::fits;
    return fits(p.at) && fits(g.size) && fits(g.offset) && fits(g.delta) && fits(p.drill) &&
           std::all_of(g.primitives.begin(), g.primitives.end(), [](const auto& x) { return hd::fits(x); });
}

// What check_pad needs to know of one shape, and whether it can be worked out at all.
class PadChecker {
public:
    PadChecker(const Pad& p, double max_error) : p_(p), max_error_(max_error) {}

    PadFaults run() {
        on_copper_ = on_copper_layer();
        if (p_.checked_shapes.empty()) check_shape(p_.geoms[0]);
        for (std::uint8_t i : p_.checked_shapes) check_shape(p_.geoms[i]);
        check_kind();
        return std::move(out_);
    }

private:
    const Pad& p_;
    double max_error_;
    bool on_copper_ = false;
    PadFaults out_;

    void padstack(const char* message) { out_.found.push_back({vt::kPadstack, message}); }
    void invalid(const char* message) { out_.found.push_back({vt::kPadstackInvalid, message}); }
    bool flag(unsigned f) const { return (p_.layer_flags & f) != 0; }

    // PAD::IsOnCopperLayer: an NPTH pad whose hole takes all of a round or oval shape is not.
    bool on_copper_layer() const {
        if (p_.attr == PadAttr::NPTH) {
            auto no_ring = [&](const PadGeom& g) {
                if (g.offset.x != 0 || g.offset.y != 0 || g.size.x > p_.drill.x) return false;
                return g.shape == PadShapeKind::Circle || (g.shape == PadShapeKind::Oval && g.size.y <= p_.drill.y);
            };
            if (p_.checked_shapes.empty() && no_ring(p_.geoms[0])) return false;
            for (std::uint8_t i : p_.checked_shapes)
                if (no_ring(p_.geoms[i])) return false;
        }
        return p_.has_copper_layer();
    }

    // The size KiCad takes for a custom pad: the box around the pad's copper on every layer and
    // its hole (with no hole, the pad's position).
    Vec custom_size() const {
        BBox b = segment_box(p_.at, p_.at, 0);
        if (p_.drill.x > 0) {
            const HoleShape h = build_pad_hole(p_.drill, p_.oblong, p_.at, p_.angle);
            b = segment_box(h.a, h.b, h.radius);
        }
        auto merge = [&](const BBox& box) {
            b = {std::min(b.minx, box.minx), std::min(b.miny, box.miny), std::max(b.maxx, box.maxx), std::max(b.maxy, box.maxy)};
        };
        for (const PadCopper& c : p_.copper) {
            merge(c.box);
            // SHAPE_ARC::BBox rounds the radius and adds 1 nm beyond the
            // rounded half width of a stroke. This can leave paste at a tie.
            for (const PadPart& part : c.parts) {
                if (!part.curved || part.radius == 0) continue;
                Arc arc = part.geom;
                arc.r = std::round(arc.r);
                merge(arc_box(arc, std::round(part.radius) + 1));
            }
        }
        return {std::round(b.maxx - b.minx), std::round(b.maxy - b.miny)};
    }

    // Whether the shape always has copper at its own centre and out to its size: true for the
    // simple shapes, whatever their corners.
    static bool simple(const PadGeom& g) {
        const bool cut = g.shape == PadShapeKind::ChamferedRect && g.chamfer_ratio > 0.4;
        return g.shape != PadShapeKind::Custom && g.shape != PadShapeKind::Trapezoid && !cut && g.size.x >= kSolid &&
               (g.size.y >= kSolid || g.shape == PadShapeKind::Circle);
    }

    // What KiCad finds of the shape's copper outside of the hole.
    kicad_poly::Rest copper_left(const PadGeom& g) const {
        using kicad_poly::Rest;
        const HoleShape h = effective_pad_hole(p_);
        // Copper that is longer than the hole in one direction can't be all inside it. (The
        // polygon of a hole is larger than the hole, by less than a tenth.)
        const double hole = 1.2 * std::max(p_.drill.x, p_.drill.y) + kSolid;
        const double longest = g.shape == PadShapeKind::Circle ? g.size.x : std::max(g.size.x, g.size.y);
        if (simple(g) && longest > hole) return Rest::Some;
        const std::vector<Vec> hull = kicad_poly::oval(h.a, h.b, h.radius * 2, max_error_, kicad_poly::Error::Outside);
        auto to_polyset = [](const std::vector<Vec>& pts) {
            polyset::Ring out;
            out.reserve(pts.size());
            for (Vec p : pts) out.push_back({static_cast<std::int32_t>(std::llround(p.x)), static_cast<std::int32_t>(std::llround(p.y))});
            return polyset::PolySet{{std::move(out), {}}};
        };
        Rest rest = Rest::Nothing;
        for (const auto& r : kicad_poly::pad(g, p_.at, p_.angle, max_error_)) {
            Rest one = r.hole ? Rest::Nothing : kicad_poly::rest_outside(r.pts, hull);
            if (one == Rest::Unsure)
                one = polyset::combine(polyset::Op::Difference, to_polyset(r.pts), to_polyset(hull)).empty() ? Rest::Nothing
                                                                                                             : Rest::Some;
            if (one == Rest::Some) return one;
        }
        return rest;
    }

    // PAD::doCheckPad: one layer's shape.
    void check_shape(const PadGeom& g) {
        const bool custom = g.shape == PadShapeKind::Custom;
        const Vec size = custom ? custom_size() : g.size;
        if (!custom && (size.x <= 0 || (size.y <= 0 && g.shape != PadShapeKind::Circle))) invalid("(Pad must have a positive size)");
        const bool drawn = can_draw(p_, g);

        if (on_copper_ && p_.drill.x > 0) {
            if (p_.drill.x <= 4 || p_.drill.y <= 4) invalid("(PTH pad hole size must be larger than 0.000004 mm)");
            if (!drawn) {
                out_.complete = false;
            } else if (p_.attr == PadAttr::PTH) {
                if (copper_left(g) == kicad_poly::Rest::Nothing) padstack("(PTH pad hole leaves no copper)");
            } else if (!(simple(g) && g.offset.x == 0 && g.offset.y == 0)) {
                if (!kicad_poly::contains(kicad_poly::pad(g, p_.at, p_.angle, max_error_), p_.at)) padstack("(pad hole not inside pad shape)");
            }
        }
        if (p_.clearance.value_or(0) < 0) padstack("(negative local clearance values have no effect)");
        if (p_.mask_margin.value_or(0) < 0) {
            const double m = -*p_.mask_margin;
            if (custom) {
                for (const PadPrimitive& x : g.primitives) {
                    const Vec box = box_size(x);
                    if (m <= box.x && m <= box.y) continue;
                    padstack("(negative solder mask clearance is larger than some shape primitives; results may be surprising)");
                    break;
                }
            } else if (m > size.x || m > size.y) {
                padstack("(negative solder mask clearance is larger than pad; no solder mask will be generated)");
            }
        }
        auto no_paste = [&](double s) { return s + p_.paste_margin.value_or(0) + std::round(s * p_.paste_ratio.value_or(0)) <= 0; };
        if (no_paste(size.x) || no_paste(size.y))
            padstack("(negative solder paste margin is larger than pad; no solder paste mask will be generated)");
        if (g.shape == PadShapeKind::ChamferedRect) {
            if (g.chamfer_ratio < 0) invalid("(negative corner chamfer is not allowed)");
            else if (g.chamfer_ratio > 50) invalid("(corner chamfer is too large)");
        } else if (g.shape == PadShapeKind::Trapezoid) {
            if (std::abs(g.delta.x) > g.size.y || std::abs(g.delta.y) > g.size.x) invalid("(trapezoid delta is too large)");
        } else if (custom && std::any_of(g.primitives.begin(), g.primitives.end(), [](const auto& x) { return !x.proxy; })) {
            if (!drawn) {
                out_.complete = false;
                return;
            }
            // A filled polygon can cross itself. KiCad simplifies the primitives
            // before adding the anchor. Rounding at a crossing can join or split
            // outlines that a single sweep of all the edges counts differently.
            if (std::any_of(g.primitives.begin(), g.primitives.end(), [](const auto& x) {
                    return !x.proxy && x.kind == PadPrimitive::Kind::Poly && x.filled;
                })) {
                try {
                    if (merge_pad_primitives(g, max_error_).size() > 1)
                        invalid("(custom pad shape must resolve to a single polygon)");
                } catch (const std::invalid_argument&) {
                    out_.complete = false;
                } catch (const std::runtime_error&) {
                    out_.complete = false;
                }
                return;
            }
            PadGeom own = g;  // MergePrimitivesAsPolygon works in the pad's own frame
            own.offset = {};
            const Region merged(kicad_poly::pad(own, {}, 0, max_error_));
            if (!merged.complete()) out_.complete = false;
            if (merged.components() > 1) invalid("(custom pad shape must resolve to a single polygon)");
        }
    }

    // The rest of PAD::CheckPad: the pad's kind against its layers, hole and property.
    void check_kind() {
        const bool front = flag(Pad::kFrontCu), back = flag(Pad::kBackCu);
        const bool pth = p_.attr == PadAttr::PTH, npth = p_.attr == PadAttr::NPTH;
        if (!front && !back && (p_.drill.x != 0 || p_.drill.y != 0) && !npth)
            padstack("(plated through holes normally have a copper pad on at least one outer layer)");
        switch (p_.fab_property) {
            case 1: if (p_.attr != PadAttr::SMD) padstack("('BGA' property is for SMD pads)"); break;
            case 2:
            case 3: if (npth) padstack("('fiducial' pads are normally plated)"); break;
            case 4: if (npth) padstack("('testpoint' pads are normally plated)"); break;
            case 5: if (npth) padstack("('heatsink' pads are normally plated)"); break;
            case 6: if (!pth) padstack("('castellated' pads are normally PTH)"); break;
            case 7: if (!pth) padstack("('mechanical' pads are normally PTH)"); break;
            case 8:  // HasDrilledHole: a round hole
                if (!pth || !p_.has_hole() || p_.drill.x != p_.drill.y) padstack("('press-fit' pads are normally PTH with round holes)");
                break;
            default: break;
        }
        if (pth || npth) {
            if (p_.drill.x <= 0 || (p_.drill.y <= 0 && p_.oblong)) out_.found.push_back({vt::kPadWithoutHole, ""});
            return;
        }
        if (p_.attr == PadAttr::Connector && flag(Pad::kFrontPaste | Pad::kBackPaste))
            padstack("(connector pads normally have no solder paste; use a SMD pad instead)");
        if (front && back) {
            padstack("(SMD pad has copper on both sides of the board)");
        } else if (front || back) {
            if (flag(front ? Pad::kBackMask : Pad::kFrontMask)) padstack("(SMD pad has copper and mask layers on different sides of the board)");
            else if (flag(front ? Pad::kBackPaste : Pad::kFrontPaste)) padstack("(SMD pad has copper and paste layers on different sides of the board)");
        } else if (flag(Pad::kInnerCu)) {
            padstack("(SMD pad has no outer layers)");
        }
    }
};

// TestSegmentHit (trigo.cpp): `reach` in whole nm.
bool segment_hit(Vec p, Vec a, Vec b, double reach) { return closest_point_segment(p, a, b).dist < std::trunc(reach) + 1; }

// SHAPE_POLY_SET::CollideEdge includes equality at the limit. For a filled
// shape, SHAPE_POLY_SET::Collide uses a strict comparison outside the polygon.
bool collide_edge(Vec p, const std::vector<Vec>& pts, double reach, bool filled) {
    // check_net_tie bounds every coordinate by kReach, so dx² + dy² <= 8e18.
    auto to_p = [](Vec v) -> kicad_int::P {
        return {static_cast<std::int64_t>(std::llround(v.x)), static_cast<std::int64_t>(std::llround(v.y))};
    };
    const kicad_int::P q = to_p(p);
    const std::int64_t r = static_cast<std::int64_t>(std::trunc(reach));
    for (std::size_t i = 0; i < pts.size(); ++i) {
        const auto d2 = kicad_int::squared_distance(to_p(pts[i]), to_p(pts[(i + 1) % pts.size()]), q);
        if (filled ? d2 < r * r : d2 <= r * r) return true;
    }
    return false;
}

// EDA_SHAPE::hitTest with an accuracy of 1 nm. The point is on the edge of one layer's copper, and
// the shape can be on another layer (KiCad does not look at the layer), so it can be inside.
bool hit(const Board& board, const NetTieCopper& item, Vec p) {
    const PadPrimitive& g = item.shape;
    const double reach = 1 + g.width / 2;
    auto in = [&](const std::vector<Vec>& pts) { return kicad_poly::contains({{pts, false, 0}}, p); };
    switch (g.kind) {
        case PadPrimitive::Kind::Line: return segment_hit(p, g.a, g.b, reach);
        case PadPrimitive::Kind::Arc: {
            if (length(p - g.a) <= reach || length(p - g.b) <= reach) return true;
            // EDA_SHAPE::rotate turns the original centre and both ends.
            // A new fit through the placed points can move the stroke.
            const auto& geom = board.graphics.at(static_cast<std::size_t>(item.graphic)).geom;
            DrawnArc arc{geom.arc_centre.value(), g.a, g.b};
            if (geom.arc_reversed) std::swap(arc.start, arc.end);
            const Arc a = kicad_poly::ends_arc(arc);
            return std::abs(length(p - a.c) - a.r) <= reach && angle_in(a, p);
        }
        case PadPrimitive::Kind::Circle: {
            const double out = length(p - g.a) - std::round(length(g.b - g.a));
            return (g.filled ? out : std::abs(out)) <= reach;
        }
        case PadPrimitive::Kind::Rect: {
            const std::vector<Vec> c{g.a, {g.b.x, g.a.y}, g.b, {g.a.x, g.b.y}};
            if (g.filled) return collide_edge(p, c, reach, true) || in(c);
            for (std::size_t i = 0; i < 4; ++i)
                if (segment_hit(p, c[i], c[(i + 1) % 4], reach)) return true;
            return false;
        }
        case PadPrimitive::Kind::Poly: return collide_edge(p, g.corners(), reach, g.filled) || (g.filled && in(g.corners()));
    }
    return false;
}

// ZONE::HitTest: a corner of the zone's outline within 0.2 mm or a side within 0.1 mm.
bool hit(const Zone& z, Vec p) {
    for (const auto& ring : z.outline) {
        for (std::size_t i = 0; i < ring.size(); ++i)
            if (closest_point_segment(p, ring[i], ring[(i + 1) % ring.size()]).dist <= 100000) return true;
        for (Vec v : ring)
            if (length(v - p) <= 200000) return true;
    }
    return false;
}

// Whether a pad's copper meets a filled outline (PAD::GetEffectiveShape): where a plated pad has no
// copper this is its hole. Each other pad has its shape, also on a layer that it is not on.
bool meets(const Pad& p, int layer, bool copper, const Polygon& outline) {
    auto shape_meets = [&](const CoreShape& s) {
        if (!outline.box().overlaps(core_box(s, 1))) return false;
        CoreShape c;
        c.poly = &outline;
        const double d = closest_cores(s, c).dist;
        return d <= 0.01 || d < s.r - 0.01;
    };
    if (!copper && p.attr == PadAttr::PTH) {
        CoreShape h;
        h.a = p.hole.a;
        h.b = p.hole.b;
        h.r = p.hole.radius;
        return shape_meets(h);
    }
    const PadCopper& c = p.copper_on(layer);
    return std::any_of(c.parts.begin(), c.parts.end(), [&](const PadPart& part) { return shape_meets(core_of(c, part)); });
}

}  // namespace

HoleShape effective_pad_hole(const Pad& pad) {
    const Vec pos{std::round(pad.at.x), std::round(pad.at.y)};
    // VECTOR2I / 2 rounds both components, including odd drill sizes.
    const double hx = std::round(pad.drill.x / 2), hy = std::round(pad.drill.y / 2);
    const double half_width = pad.oblong ? std::min(hx, hy) : hx;
    const Vec half_len = pad.oblong ? kicad_rotate({hx - half_width, hy - half_width}, pad.angle) : Vec{};
    return {pos - half_len, pos + half_len, half_width};
}

PadFaults check_pad(const Pad& pad, double max_error) { return PadChecker(pad, max_error).run(); }

std::optional<Rings> custom_pad_rings(const Pad& pad, const PadGeom& g, double max_error,
                                      std::optional<std::int32_t> half_gap) {
    Rings rings;
    auto append = [&](const polyset::Ring& outline) {
        auto& pts = rings.emplace_back().pts;
        pts.reserve(outline.size());
        for (auto v : outline) pts.push_back({double(v.x), double(v.y)});
    };
    try {
        if (half_gap) {
            // TransformShapeToPolygon uses the project tolerance for the
            // primitives and ARC_LOW_DEF for the final thermal offset.
            constexpr std::int32_t low_def = 20000;
            const auto outlines = custom_outlines(g, pad.at, pad.angle, max_error, true, *half_gap, low_def);
            if (!outlines.empty()) append(outlines.front());  // KiCad tests Outline(0)
        } else {
            for (const auto& region : custom_pad_polygon(g, pad, max_error)) append(region.outline);
        }
        return rings;
    } catch (const std::invalid_argument&) {
        return std::nullopt;
    } catch (const std::runtime_error&) {
        return std::nullopt;
    }
}

std::optional<double> pad_annulus(const Pad& pad, const PadGeom& g, double max_error) {
    if (!pad.has_hole() || !can_draw(pad, g)) return std::nullopt;
    Rings board_rings;
    if (g.shape == PadShapeKind::Custom) {
        auto rings = custom_pad_rings(pad, g, max_error);
        if (!rings) return std::nullopt;
        board_rings = std::move(*rings);
    } else {
        board_rings = kicad_poly::pad(g, pad.at, pad.angle, max_error);
    }
    // Bound the actual polygon, including stroked or turned primitives. Relative
    // to the drill centre, the slot ends are within 0.5 m and each vertex must
    // be within 1 m on each axis. Squared distances then fit in int64_t.
    for (const auto& ring : board_rings)
        for (Vec v : ring.pts)
            if (!kicad_poly::fits(v - pad.at)) return std::nullopt;
    if (!kicad_poly::contains(board_rings, pad.at)) return 0;
    const HoleShape slot = effective_pad_hole(pad);
    return kicad_poly::annulus(board_rings, slot.a, slot.b, slot.radius);
}

TieShorts check_net_tie(const Board& board, const Footprint& f, const std::vector<std::uint64_t>& pad_copper, double max_error) {
    TieShorts out;
    // The copper items in KiCad's order: graphics, then zones.
    std::vector<ItemRef> items;
    for (int i = f.first_tie_copper; i < f.first_tie_copper + f.tie_copper_count; ++i) items.push_back({ItemKind::Graphic, i});
    for (int i = f.first_zone; i < f.first_zone + f.zone_count; ++i)
        if (const Zone& z = board.zones[static_cast<std::size_t>(i)]; !z.rule_area && z.layers) items.push_back({ItemKind::Zone, i});
    if (items.empty() || f.pad_count < 2) return out;
    // The hit test can select a graphic on any layer. Check all of them before
    // taking integer distances to the midpoint of two pads.
    for (int i = f.first_tie_copper; i < f.first_tie_copper + f.tie_copper_count; ++i)
        if (const auto& tie = board.net_tie_copper[static_cast<std::size_t>(i)];
            !fits(tie.shape) || (tie.shape.kind == PadPrimitive::Kind::Arc &&
                (static_cast<std::size_t>(tie.graphic) >= board.graphics.size() ||
                 !board.graphics[static_cast<std::size_t>(tie.graphic)].geom.arc_centre))) {
            out.complete = false;
            return out;
        }
    for (int i = f.first_pad; i < f.first_pad + f.pad_count; ++i)
        if (!kicad_poly::fits(board.pads[static_cast<std::size_t>(i)].at)) {
            out.complete = false;
            return out;
        }

    for (const char* name : {"F.Cu", "In1.Cu", "B.Cu"}) {  // KiCad looks at these three layers only
        const int layer = board.layer_index(name);
        if (layer < 0 || layer >= 64) continue;
        const std::uint64_t on = std::uint64_t{1} << layer;
        Rings rings;
        bool usable = true;
        for (const ItemRef& r : items) {
            if (r.kind == ItemKind::Zone) {
                const Zone& z = board.zones[static_cast<std::size_t>(r.index)];
                for (const ZoneFill& fill : z.fills)
                    if (fill.layer == layer) {
                        rings.push_back({fill.poly.rings()[0], false, 0});
                        if (z.thick_outline) out.complete = false;  // KiCad grows this fill, HyperDRC does not
                    }
            } else if (const NetTieCopper& c = board.net_tie_copper[static_cast<std::size_t>(r.index)]; c.layers & on) {
                kicad_poly::graphic(c.shape, max_error, kicad_poly::Error::Outside, 0, rings);
            }
        }
        for (const auto& r : rings) usable = usable && std::all_of(r.pts.begin(), r.pts.end(), [](Vec v) { return kicad_poly::fits(v); });
        if (!usable) {
            out.complete = false;
            continue;
        }
        for (const auto& outline : kicad_poly::tie_outlines(rings)) {
            int first = -1, group = -1;
            for (int i = f.first_pad; i < f.first_pad + f.pad_count; ++i) {
                const Pad& p = board.pads[static_cast<std::size_t>(i)];
                // The connectivity pass only flashes enabled layers. On a disabled
                // inner layer PAD::FlashLayer still keeps an unconditional annulus.
                const bool has_copper = board.disabled(layer) ? (p.disabled & on) && p.unused == UnusedLayers::KeepAll
                        : i < static_cast<int>(pad_copper.size()) && (pad_copper[static_cast<std::size_t>(i)] & on);
                if (!meets(p, layer, has_copper, outline)) continue;
                const int g = f.net_tie_group(p.number);
                if (first < 0) {
                    first = i;
                    group = g;
                    continue;
                }
                if (g >= 0 && g == group) continue;
                TieShort s;
                s.first_pad = first;
                s.pad = i;
                s.layer = layer;
                const Vec mid = (board.pads[static_cast<std::size_t>(first)].at + p.at) * 0.5;
                s.pos = kicad_poly::nearest_on_outline(outline, {std::round(mid.x), std::round(mid.y)});
                for (const ItemRef& r : items) {
                    const auto k = static_cast<std::size_t>(r.index);
                    if (r.kind == ItemKind::Zone ? hit(board.zones[k], s.pos) : hit(board, board.net_tie_copper[k], s.pos)) {
                        s.copper = r;
                        break;
                    }
                }
                out.found.push_back(s);
            }
        }
    }
    return out;
}

}  // namespace hd
