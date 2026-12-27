// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include "hd/connectivity.hpp"
#include "hd/rules.hpp"

namespace hd {

// KiCad 10.0.9 matched-length DRC, in whole nm and attoseconds.
// A missing result means the selection or its geometry cannot be measured.
struct NetLength {
    std::int64_t route = 0;
    std::int64_t height = 0;
    std::int64_t pad_to_die = 0;
    int via_count = 0;  // KiCad counts vias only when via height is enabled

    std::int64_t route_delay = 0;
    std::int64_t via_delay = 0;
    std::int64_t pad_delay = 0;

    std::int64_t delay() const { return route_delay + via_delay + pad_delay; }
    std::int64_t total() const { return route + height + pad_to_die; }
};

// KiCad's track length in nm for a delay in attoseconds. Zero if the rate is unavailable.
std::int64_t length_for_delay(const TuningProfile& profile, std::string_view layer, std::int64_t delay);

// Use the graph from compute_connectivity on the same board. A rule supplies a
// set of graph node indices from one net. A zone or graphic adds no length.
std::optional<NetLength> measure_length(const Board& board, const Connectivity& connectivity,
                                        const Rules& rules, std::span<const std::uint32_t> nodes);

// All branches and disconnected pieces of the net after net propagation.
std::optional<NetLength> net_length(const Board& board, const Connectivity& connectivity,
                                    const Rules& rules, int net);

// fromTo path between two pad indices. KiCad orders tied neighbours by
// address. Use graph order for a repeatable choice. An empty path means no
// connection. Rule selection and precedence are separate operations.
std::vector<std::uint32_t> length_path(const CopperGraph& graph, std::size_t from, std::size_t to);

// The graph nodes on any path that matches the two fromTo arguments.
std::vector<bool> length_paths(const Board& board, const CopperGraph& graph,
                               std::string_view from, std::string_view to);

}  // namespace hd
