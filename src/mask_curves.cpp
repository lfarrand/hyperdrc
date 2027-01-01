// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "mask_curves.hpp"

#include "curve_utils.hpp"
#include "hd/graphic.hpp"
#include "kicad_arc.hpp"

namespace hd {
namespace {
using namespace polyset;

Ring mask_outline(const PadPrimitive& p) {
    Ring path;
    std::size_t i = 0;
    for (const auto& arc : p.arcs) {
        while (i < arc.begin) curve::append(path, curve::point(p.pts.at(i++)));
        for (Point v : arc_chain(curve::point(arc.start), curve::point(arc.mid), curve::point(arc.finish),
                                 0, static_cast<int>(kOutlineArcError)))
            curve::append(path, v);
        i = arc.end;
    }
    while (i < p.pts.size()) curve::append(path, curve::point(p.pts[i++]));
    return path;
}

bool has_holes(const PolySet& set) {
    return std::any_of(set.begin(), set.end(), [](const Region& r) { return !r.holes.empty(); });
}
}  // namespace

std::optional<PolySet> custom_mask_opening(const PadGeom& pad, Vec at, double angle, int clearance, int max_error) {
    using namespace polyset;
    if (pad.incomplete_primitives) return std::nullopt;
    const CurveOptions opt{max_error, ErrorSide::Outside};
    const auto size = curve::point(pad.size);
    const int x = size.x / 2, y = size.y / 2;
    if (x <= 0 || y <= 0) return std::nullopt;
    PolySet anchor, parts;
    if (pad.anchor == PadShapeKind::Rect) {
        anchor.push_back({{{-x, -y}, {size.x - x, -y}, {size.x - x, size.y - y}, {-x, size.y - y}}, {}});
    } else {
        anchor.push_back({circle({}, x, opt), {}});
    }
    // PAD::MergePrimitivesAsPolygon works in the pad frame. The stroke
    // width is still the full width here, including its low bit.
    unsigned remaining_chords = 0;
    for (const auto& p : pad.primitives) {
        if (remaining_chords) {
            --remaining_chords;
            continue;
        }
        if (p.proxy) continue;
        const int width = curve::integer(p.width);
        if (width < 0) return std::nullopt;
        if (p.kind == PadPrimitive::Kind::Arc) {
            if (p.a.x == p.b.x && p.a.y == p.b.y) return std::nullopt;
            // EDA_SHAPE::GetArcMid retains the file midpoint only while
            // SetArcGeometry has kept the endpoints in their original order.
            const auto arc = drawn_arc(p.a, p.mid, p.b);
            const bool swapped = arc.start.x != p.a.x || arc.start.y != p.a.y;
            const Vec mid = swapped ? shape_arc_points(arc).mid : p.mid;
            for (auto& r : stroke_arc(curve::point(arc.start), curve::point(mid), curve::point(arc.end), width, opt))
                parts.push_back(std::move(r));
        } else if (!p.controls.empty()) {
            if (p.controls.size() != 4 || !p.arcs.empty() || width <= 0) return std::nullopt;
            const auto pt = [&](std::size_t i) { return curve::point(p.controls[i]); };
            remaining_chords = 2;
            for (auto& r : stroke_bezier(pt(0), pt(1), pt(2), pt(3), width, opt))
                parts.push_back(std::move(r));
        } else if (p.kind == PadPrimitive::Kind::Line) {
            for (auto& r : oval(curve::point(p.a), curve::point(p.b), width, opt))
                parts.push_back(std::move(r));
        } else if (p.kind == PadPrimitive::Kind::Poly && p.filled && !width) {
            auto path = mask_outline(p);
            if (path.size() < 3) return std::nullopt;
            parts.push_back({std::move(path), {}});
        } else {
            return std::nullopt;
        }
    }
    parts = simplify(std::move(parts));
    if (!parts.empty()) anchor = simplify(combine(Op::Union, anchor, parts));
    // Fracture joins holes to the outline. Retain the warning until we
    // can reproduce those cuts both before and after the offset.
    if (has_holes(anchor)) return std::nullopt;
    const Vec centre = at + kicad_rotate(pad.offset, angle);
    for (auto& region : anchor)
        for (Point& v : region.outline) v = curve::point(centre + kicad_rotate(curve::vec(v), angle));

    // PAD::TransformShapeToPolygon adds the error even for a shrink.
    const int distance = curve::integer(double(clearance) + max_error);
    auto opening = simplify(offset(anchor, distance, Join::Round, max_error));
    if (has_holes(opening)) return std::nullopt;
    return opening;
}

}  // namespace hd
