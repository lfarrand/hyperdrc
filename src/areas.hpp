// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: the geometry behind rule areas (keepouts), courtyards and the custom-rule area
// functions, with KiCad's tolerances.
//
// KiCad tests an item against a rule area with the area's outline shrunk by the DRC epsilon,
// so copper that only touches the area (as a zone fill does along a keepout) doesn't count;
// tracks against a keepout that bars them use the outline as drawn, and an overlap of any
// depth counts. A courtyard is the closed outline its graphics make, shrunk by 5 um.

#include <functional>
#include <vector>

#include "core_shape.hpp"
#include "courtyard.hpp"
#include "hd/board.hpp"
#include "hd/polygon.hpp"

namespace hd {

// The courtyard of one side of a footprint (FOOTPRINT::BuildCourtyardCaches).
struct Courtyard {
    Polygon poly;           // every closed outline (even-odd: an outline inside another is a hole)
    Polygon first;          // the first outline only (what keepouts test, as KiCad's Outline(0))
    CourtyardContours contours;  // the same outlines and holes, as KiCad has them
    bool malformed = false;      // the graphics don't close, or cross (KiCad: "not a single, closed shape")
    bool empty() const { return poly.empty(); }
};

// Courtyard graphics to closed outlines (courtyard_contours). Any open chain: malformed, and
// an empty courtyard, as KiCad then uses none.
Courtyard build_courtyard(const std::vector<FpGraphic>& graphics);

// The distance from a core to a polygon's edges (the boundary only: 0 when they cross, and
// not 0 for a core well inside), or at least `limit`.
double boundary_distance(const CoreShape& s, const Polygon& p, double limit = kNoLimit);

// Whether the shape (core and radius) overlaps `area` shrunk by `eps`: some of it lies at
// least `eps` inside the area (touching the shrunk outline counts, as KiCad's Collide).
bool penetrates(const CoreShape& s, const Polygon& area, double eps);
// The same for a filled polygon.
bool penetrates(const Polygon& p, const Polygon& area, double eps);

// Tests a footprint graphic's stroke or filled shape with `hit` (returning on the first hit).
bool graphic_hits(const FpGraphic& g, const std::function<bool(const CoreShape&)>& hit);
// The same for a footprint graphic as drawn: its line, and its inside when it is filled.
bool penetrates(const FpGraphic& g, const Polygon& area, double eps);

// Whether the shape lies entirely inside `area` (on its outline counts as inside).
bool enclosed(const CoreShape& s, const Polygon& area);
bool enclosed(const Polygon& p, const Polygon& area);

// Whether a track (core and half width) overlaps `area` as drawn, by any amount: KiCad's
// keepout test for tracks (touching the outline doesn't count).
bool track_overlaps(const CoreShape& s, const Polygon& area, Closest* where = nullptr);

}  // namespace hd
