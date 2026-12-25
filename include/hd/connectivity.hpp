// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// KiCad's copper connectivity, as far as its DRC depends on it.
//
// Two items are connected when their copper touches on a copper layer both are on, unless
// neither may change its net and their nets differ (pads, and vias marked free, keep theirs).
// A via or plated pad set to remove unused layers counts as its bare hole on the layers where
// it may lose its pad. Zones play no part here (CN_CONNECTIVITY_ALGO, connectivity_algo.cpp).
//
// Net propagation: before it checks anything, KiCad gives every track, arc and non-free via
// the net of the pads it is connected to (RecalculateRatsnest -> PropagateNets), unless those
// pads disagree. Copper of two nets touching without a pad to settle it ends up on one net,
// which one depending on KiCad's memory layout; here the most common net, then the lowest
// net number. So KiCad, and HyperDRC, report no short there.
//
// Flashing: a via or plated pad set to remove unused layers keeps its pad only where an item
// of its net connected to it reaches that layer (PCB_VIA::FlashLayer, PAD::FlashLayer). Where
// it has no pad, KiCad's DRC tests its bare hole with the copper clearance.
//
// On a layer a backdrill, counterbore or countersink reaches, a via or pad counts as the bore's
// circle, whatever its copper there (GetEffectiveShape).
//
// Free pads (pin type free, on an unconnected-(...) net) take the net of the first track that
// touches them: the net that does, when only one does.

#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

#include "hd/board.hpp"

namespace hd {

// A track or arc connected to a via or pad on a layer where that is backdrilled or
// post-machined.
struct BoredEnd {
    int track = 0;     // index into Board::tracks
    bool pad = false;  // `index` is into Board::pads, else Board::vias
    int index = 0;
};

struct Connectivity {
    std::vector<int> track_net;       // per track: its net after propagation
    std::vector<int> via_net;         // per via: its net after propagation
    std::vector<std::uint64_t> via;   // per via: copper layers where it has its pad
    std::vector<std::uint64_t> pad;   // per pad: copper layers where it has copper
    std::vector<int> free_pad_net;    // per pad: the one net of the tracks and vias touching a free pad, else -1
    std::vector<BoredEnd> bored_ends; // by track, then vias before pads, each in file order
    // The (track, via) pairs that are connected, sorted. Only when compute_connectivity is asked
    // for them.
    std::vector<std::pair<int, int>> track_vias;
    std::size_t renetted = 0;         // tracks and vias whose net propagation changed
    // Clusters of copper of several nets with no pad to decide: KiCad gives each the net of the
    // item it holds first in memory (a std::set of pointers), so its answer for them can change
    // from run to run; HyperDRC takes the first in the file.
    std::size_t ambiguous = 0;
    // Pairs of tracks that connect, by their overlapping copper (track indices, the lower first,
    // sorted). Only when asked for.
    std::vector<std::pair<int, int>> track_links;
};

// `propagate`: false keeps every item's own net (connections and flashing then use those).
// `track_links`: fill Connectivity::track_links.
// `track_vias`: fill Connectivity::track_vias.
Connectivity compute_connectivity(const Board& b, bool propagate = true, bool track_links = false, bool track_vias = false);

// KiCad's short net name (after the last '/').
std::string_view short_net_name(std::string_view net);

}  // namespace hd
