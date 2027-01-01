// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <optional>
#include <vector>

#include "hd/board.hpp"
#include "hd/polyset.hpp"
#include "polyset_cache.hpp"

namespace hd {

// Per-board table mapping each non-keepout zone fill ring to a unique PlaneCache slot.
struct ZonePlaneIndex {
    std::vector<std::vector<std::size_t>> base;
    polyset::PlaneCache cache;

    explicit ZonePlaneIndex(const Board& board) : base(board.zones.size()) {
        std::size_t total = 0;
        for (std::size_t z = 0; z < board.zones.size(); ++z) {
            if (board.zones[z].rule_area) continue;
            base[z].resize(board.zones[z].fills.size());
            for (std::size_t f = 0; f < board.zones[z].fills.size(); ++f) {
                base[z][f] = total;
                total += board.zones[z].fills[f].poly.rings().size();
            }
        }
        cache = polyset::PlaneCache(total);
    }
};

// The line chain KiCad reads for an arc in a polygon. False outside its coordinate range.
bool append_polygon_arc(std::vector<Vec>& points, Vec start, Vec mid, Vec end);

// PAD::MergePrimitivesAsPolygon in pad coordinates, before placement.
PolySet merge_pad_primitives(const PadGeom& g, double error);

// PAD::TransformShapeToPolygon with zero clearance and ERROR_INSIDE.
// Keep the cuts through the copper for the annular width and sliver checks.
PolySet custom_pad_polygon(const PadGeom& g, const Pad& pad, double error);

// Join all nets on one layer for the copper sliver check. No value means
// the layer has copper that we cannot include in the union.
// Only use a different fill layer when plane_sources has proved equal fills.
std::optional<PolySet> layer_copper(const Board& board, int layer, double max_error, ZonePlaneIndex* planes = nullptr,
                                    int fill_layer = -1);

}  // namespace hd
