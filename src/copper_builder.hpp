// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: collects the parts of an item's copper (a pad's, pad.cpp; a graphic's, graphic.cpp)
// and their box.

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "hd/pad.hpp"
#include "kicad_arc.hpp"

namespace hd {

class CopperBuilder {
public:
    void point(Vec p, double r) { add({p, p, false, {}, -1, r, {}}); }
    void segment(Vec a, Vec b, double r) { add({a, b, false, {}, -1, r, {}}); }
    // A segment that KiCad holds as one (SHAPE_SEGMENT) even where its ends meet.
    void stroke(Vec a, Vec b, double r) {
        PadPart p{a, b, false, {}, -1, r, {}};
        p.stroke = true;
        add(p);
    }
    void arc(Vec s, Vec m, Vec e, double r) {
        Arc g;
        if (make_kicad_arc(s, m, e, g)) add({s, e, true, g, -1, r, m});
        else segment(s, e, r);
    }
    // A whole ring starting at `start` (KiCad's SHAPE_ARC(centre, end point, 360 degrees): its
    // ends, where creepage tests the end caps, are the circle's end point).
    void full_circle_ring(Vec c, Vec start, double r) {
        Arc g = full_circle(c, length(start - c));
        g.mid = c * 2 - start;
        g.a0 = std::atan2(start.y - c.y, start.x - c.x);
        g.s = g.e = start;
        add({g.s, g.e, true, g, -1, r, g.mid});
    }
    void polygon(std::vector<Vec> pts, double r, bool rect = false) {
        out_.polys.emplace_back(std::vector<std::vector<Vec>>{std::move(pts)});
        PadPart p;
        p.a = p.b = out_.polys.back().rings()[0].empty() ? Vec{} : out_.polys.back().rings()[0][0];
        p.poly = static_cast<int>(out_.polys.size()) - 1;
        p.radius = r;
        p.rect = rect;
        add(p);
    }

    PadCopper take(PadShapeKind kind) {
        out_.kind = kind;
        return std::move(out_);
    }

protected:
    PadCopper out_;
    bool first_ = true;

    void add(const PadPart& p) {
        BBox b;
        if (p.poly >= 0) {
            const BBox& pb = out_.polys[static_cast<std::size_t>(p.poly)].box();
            b = {pb.minx - p.radius, pb.miny - p.radius, pb.maxx + p.radius, pb.maxy + p.radius};
        } else if (p.curved) {
            b = arc_box(p.geom, p.radius);
        } else {
            b = segment_box(p.a, p.b, p.radius);
        }
        if (first_) out_.box = b;
        first_ = false;
        out_.box = {std::min(out_.box.minx, b.minx), std::min(out_.box.miny, b.miny), std::max(out_.box.maxx, b.maxx),
                    std::max(out_.box.maxy, b.maxy)};
        out_.parts.push_back(p);
    }
};

}  // namespace hd
