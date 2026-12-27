// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: KiCad 10.0.9's test for copper zones that intersect (`zones_intersect`, the same-net
// branch of testZonesToZones in pcbnew/drc/drc_test_provider_copper_clearance.cpp). KiCad compares
// the zones' outlines, not their fills. It makes the union of each outline's rings, cuts it into
// triangles, and calls two zones a hit when two triangles overlap or touch. The same answer comes
// from the rings themselves, with no union: see ZoneOutline.

#include <optional>
#include <vector>

#include "hd/geometry.hpp"
#include "hd/polygon.hpp"
#include "kicad_int.hpp"

namespace hd {

// Appends an outline's arc as KiCad reads it: a chain of whole-nm points, its chords up to 0.5 um
// on each side of the arc (SHAPE_LINE_CHAIN::Append(SHAPE_ARC), SHAPE_ARC::ConvertToPolyline).
void append_kicad_arc(std::vector<Vec>& ring, Vec start, Vec mid, Vec end);

// A zone's outline as the area KiCad's union gives it: ring 0 wound one way and every other ring
// (a hole) the other way, and an area is copper where the winding number is not zero. So a hole
// removes copper inside ring 0, and adds copper where it runs past it, as in KiCad. An edge with no
// copper on either side (a hole's edge along the outline, a spike) is not part of the union.
class ZoneOutline {
public:
    explicit ZoneOutline(std::vector<std::vector<Vec>> rings);

    // KiCad compares two zones only when the boxes of their first rings meet.
    const BBox& box() const { return box_; }
    const Polygon& polygon() const { return poly_; }

    // What makes KiCad's triangles differ from the area. Found once, when it is first needed (not
    // from two threads).
    struct Detail {
        // Two corners of the union, or a corner and an edge, are apart by 50 nm or less: the
        // triangles can leave out a part.
        bool small = false;
        // Two edges cross between whole nm: the union has its corner there up to 0.71 nm away.
        bool rounded = false;
    };
    const Detail& detail() const;

    // Whether p is copper or on the border of copper (the closed area).
    bool covers(Vec p) const;

private:
    Detail find_detail() const;

    Polygon poly_;
    BBox box_;
    mutable std::optional<Detail> detail_;
};

// A point two outlines share, or nothing when they are apart. Touching counts, at an edge or a
// corner: KiCad's integer distance between two edges is 0 (kicad_int.hpp), so the point can be up
// to 0.7 nm from one of them.
std::optional<Vec> outlines_meet(const ZoneOutline& a, const ZoneOutline& b);

// Whether KiCad's answer for two zones is sure to be that of outlines_meet, `meet`. It is not when an
// outline has a small detail, or a rounded corner and an answer that a move of 1 nm changes.
bool same_in_kicad(const ZoneOutline& a, const ZoneOutline& b, bool meet);

// KiCad 10.0.9's exact SHAPE_POLY_SET::Collide(zoneB, 0, &actual, &pt) marker position for two
// intersecting zone outlines (in KiCad's m_DRCCopperZones order: a before b). Returns nullopt when
// either outline needs self-touching splits or fallback triangulation so exclusions fail closed.
std::optional<kicad_int::P> kicad_zones_intersect_pos(const std::vector<std::vector<Vec>>& a,
                                                      const std::vector<std::vector<Vec>>& b);

}  // namespace hd
