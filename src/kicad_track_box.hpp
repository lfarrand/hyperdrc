// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <algorithm>
#include <cmath>

#include "hd/board.hpp"
#include "kicad_arc.hpp"

namespace hd {

inline bool chord_track(const Track& track) {
    return track.curved && !track.geom.line && kicad_large_circle(track.geom.r);
}

// KiCad 10.0.9, SHAPE_ARC::update_values and BBox, SHAPE_SEGMENT::BBox,
// PCB_TRACK::GetBoundingBox. For a large arc and a segment the boxes decide
// which pairs can collide. The arc tests a point on its own chord even when
// the segment is far away. Connectivity uses the board item box on both
// sides. The copper R-tree stores the shape box and queries the item box.
inline BBox chord_track_box(const Track& t, bool board_item, double clearance = 0) {
    const double half = std::ceil(t.width / 2);
    BBox box = segment_box(t.a, t.b, 0);
    double grow = half + clearance;
    if (t.curved && !t.geom.line) {
        box.minx = std::min(box.minx, t.geom.mid.x);
        box.maxx = std::max(box.maxx, t.geom.mid.x);
        box.miny = std::min(box.miny, t.geom.mid.y);
        box.maxy = std::max(box.maxy, t.geom.mid.y);
        if (t.width != 0) grow += 1;
    }
    if (board_item && t.arc) grow += half;
    // PCB_TRACK returns a half-open rectangle. The R-tree uses both ends.
    const double end = grow + (board_item ? 1 : 0);
    return {box.minx - grow, box.miny - grow, box.maxx + end, box.maxy + end};
}

// PCB_TRACK::GetBoundingBox for board extents and CN_ITEM::BBox.
inline BBox board_track_box(const Track& t) {
    if (!t.curved || t.geom.line || chord_track(t)) return chord_track_box(t, true);
    // For other arcs KiCad rounds the radius before it tests the extrema.
    Arc arc = t.geom;
    arc.r = std::round(arc.r);
    const double grow = t.width > 0 ? 2 * std::ceil(t.width / 2) + 1 : 0;
    const BBox box = arc_box(arc, grow);
    return {std::round(box.minx), std::round(box.miny), std::round(box.maxx) + 1, std::round(box.maxy) + 1};
}

}  // namespace hd
