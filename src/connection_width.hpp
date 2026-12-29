// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <map>
#include <tuple>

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

// A length >= 1 shifts the unit oval's right cap in x. Only tracks
// take caller-selected curve options. Via circles always use one setting.
struct OutlineCache {
    using TrackKey = std::tuple<int, int, polyset::ErrorSide>;  // radius, tolerance, error side
    struct TrackTemplate {
        std::vector<kicad_int::P> points;
        std::int64_t expanded = 0;
    };
    std::map<TrackKey, TrackTemplate> tracks;
    std::map<TrackKey, std::vector<kicad_int::P>> tracks_zero;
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
