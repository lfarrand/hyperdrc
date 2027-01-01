// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// KiCad's copper connectivity, as far as its DRC depends on it.
//
// Two items are connected when their copper touches on a copper layer both are on, unless
// neither may change its net and their nets differ (pads, and vias marked free, keep theirs).
// A via or plated pad set to remove unused layers counts as its bare hole on the layers where
// it may lose its pad (CN_CONNECTIVITY_ALGO, connectivity_algo.cpp).
//
// Zones: each island of a zone's fill, on each layer, is connected to the tracks, vias, pads and
// board graphics whose copper overlaps it on that layer, and to the islands of other zones of its net that it
// touches. The islands of one zone are never connected to each other directly. A track, board graphic or
// non-free via is connected to an island of any net; a pad only to one of its own. Zones
// don't propagate nets, but a via that touches nothing except zones takes the net of one.
//
// Net propagation: before it checks anything, KiCad gives every track, arc, board graphic and non-free via
// the net of the pads it is connected to (RecalculateRatsnest -> PropagateNets), unless those
// pads disagree. Copper of two nets touching without a pad to settle it ends up on one net,
// which one depending on KiCad's memory layout; here that of the first item in the file. So
// KiCad, and HyperDRC, report no short there.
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
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "hd/board.hpp"

namespace hd {

enum class CopperKind : std::uint8_t { Track, Via, Pad, Graphic, Island };

struct CopperNode {
    CopperKind kind = CopperKind::Track;
    int index = 0;             // index into the board array for this kind (zones for an island)
    int fill = -1;             // an island: into Zone::fills
    std::uint64_t layers = 0;  // the copper layers it is on
    int first_layer = -1;      // the first layer KiCad files it under (CN_ITEM::Layer), -1 for none
    int net = 0;               // after propagation
    int cluster = -1;          // copper of one net joined together, zones included; -1 without a net
};

// The board's copper and what touches what. Tracks come first, then vias, pads, graphics and islands,
// each in board order, so the graph doesn't depend on the order of the search.
struct CopperGraph {
    std::vector<CopperNode> nodes;
    std::size_t tracks = 0, vias = 0, pads = 0;
    int clusters = 0;  // CopperNode::cluster runs from 0 to clusters - 1
    // The neighbours of node i are links[start[i]] to links[start[i + 1]], in node order. Two
    // neighbours can have different nets (a track of one net on a zone of another).
    std::vector<std::size_t> start;
    std::vector<std::uint32_t> links;

    std::uint32_t track(std::size_t i) const { return static_cast<std::uint32_t>(i); }
    std::uint32_t via(std::size_t i) const { return static_cast<std::uint32_t>(tracks + i); }
    std::uint32_t pad(std::size_t i) const { return static_cast<std::uint32_t>(tracks + vias + i); }
    std::span<const std::uint32_t> neighbours(std::uint32_t node) const {
        return {links.data() + start[node], start[node + 1] - start[node]};
    }
};

enum class IslandState { Connected, Single, Isolated };
// One entry per zone and stored fill. A single connection affects the thermal check.
std::vector<std::vector<IslandState>> island_states(const Board& b, const CopperGraph& graph);

// Graph nodes on the paths selected by KiCad's fromTo rule function, including both pads.
// On request, compare graph order with reverse order and up to 24 trials of
// the live queue in each connected component. Each trial orders up to eight
// distinct competing nodes. Pad pairs in one component share the same order.
// Each changed item is represented by one graph node, including zones with several islands.
// When a component hits the competitor or trial cap, `uncertain` receives all
// reachable items except the endpoint pads and zones always selected elsewhere.
std::vector<std::uint32_t> from_to(const Board& b, const CopperGraph& g, std::string_view from, std::string_view to,
                                   std::vector<std::uint32_t>* changed = nullptr,
                                   std::vector<std::uint32_t>* uncertain = nullptr);
std::vector<std::uint32_t> copper_path(const CopperGraph& g, std::uint32_t start, std::uint32_t end);

struct RatsnestResult {
    struct Edge {
        std::uint32_t source, target;  // indices in CopperGraph::nodes
        Vec pos;
    };
    std::vector<Edge> edges;
    std::vector<std::vector<std::uint32_t>> clusters;  // only nets with missing connections
};

RatsnestResult find_unconnected(const Board& b, const CopperGraph& g);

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
    std::vector<int> graphic_net;     // per graphic: its net after propagation (0 in a footprint)
    std::vector<std::uint64_t> via;   // per via: copper layers where it has its pad
    std::vector<std::uint64_t> pad;   // per pad: copper layers where it has copper
    std::vector<int> free_pad_net;    // per pad: the one net of the tracks and vias touching a free pad, else -1
    std::vector<BoredEnd> bored_ends; // by track, then vias before pads, each in file order
    // The (track, via) pairs that are connected, sorted. Only when compute_connectivity is asked
    // for them.
    std::vector<std::pair<int, int>> track_vias;
    std::size_t renetted = 0;         // tracks, vias and graphics whose net propagation changed
    // Clusters of copper of several nets with no pad to decide: KiCad gives each the net of the
    // item it holds first in memory (a std::set of pointers), so its answer for them can change
    // from run to run; HyperDRC takes the first in the file.
    std::size_t ambiguous = 0;
    // Pairs of tracks that connect, by their overlapping copper (track indices, the lower first,
    // sorted). Only when asked for.
    std::vector<std::pair<int, int>> track_links;
    CopperGraph graph;
};

// `propagate`: false keeps every item's own net (connections and flashing then use those).
// `track_links`: fill Connectivity::track_links.
// `track_vias`: fill Connectivity::track_vias.
Connectivity compute_connectivity(const Board& b, bool propagate = true, bool track_links = false, bool track_vias = false);

// KiCad's short net name (after the last '/').
std::string_view short_net_name(std::string_view net);

}  // namespace hd
