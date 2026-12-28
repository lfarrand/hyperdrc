// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <map>

#include "hd/board.hpp"
#include "hd/polyset.hpp"
#include "kicad_int.hpp"

namespace hd {

struct Neck {
    Vec a, b;
};

// KiCad 10.0.9 POLYGON_TEST. Input is one outline from polyset::fracture.
// The limit is the rule minimum less the allowance for both sides.
std::vector<Neck> copper_necks(const polyset::Ring& ring, double limit);

// Local to one connection width check. These polygons use the same error
// and error side on every layer. Retain the unit-length oval templates and
// via circles keyed by radius; any length >= 1 shifts right-cap points in x.
struct OutlineCache {
    struct TrackTemplate {
        std::vector<kicad_int::P> points;
        std::int64_t expanded = 0;
    };
    std::map<std::int64_t, TrackTemplate> tracks;
    std::map<std::int64_t, std::vector<kicad_int::P>> tracks_zero;
    std::map<std::int64_t, std::vector<kicad_int::P>> vias;
};

polyset::Ring track_outline(const Track& t, OutlineCache* cache = nullptr,
                            polyset::CurveOptions options = polyset::connection_width);
polyset::Ring union_pad_outline(const PadCopper& c, const Pad& pad, polyset::CurveOptions options);
polyset::Ring via_outline(const Via& v, int layer = -1, OutlineCache* cache = nullptr);
inline polyset::Ring via_outline(const Via& v, OutlineCache* cache) { return via_outline(v, -1, cache); }
std::vector<polyset::Ring> pad_outlines(const Pad& pad, int layer, double error);
std::vector<polyset::Ring> custom_outlines(const PadCopper& c, Vec at, double angle, double error, bool outside);
polyset::Ring copper_ring(const std::vector<Vec>& points);

}  // namespace hd
