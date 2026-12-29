// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Internal: the markers that KiCad 10.0.9 makes for two items, with their positions to the
// nanometre and their items in KiCad's order. HyperDRC reports one finding for a pair of items,
// KiCad one marker for each test that fails; an exclusion in the project file names a marker.
//
// Ported from pcbnew/drc: testSingleLayerItemAgainstItem and testPadAgainstItem
// (drc_test_provider_copper_clearance.cpp), testHoleAgainstHole (.._hole_to_hole.cpp),
// testAgainstEdge (.._edge_clearance.cpp) and the keepouts (.._disallow.cpp).

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "hd/board.hpp"
#include "hd/connectivity.hpp"
#include "hd/drc.hpp"
#include "kicad_collide.hpp"

namespace hd {

// An item's uuid, as KiCad compares it (canonical_uuid).
std::string item_uuid(const Board& board, ItemRef r);

// The second item of a marker that has only one.
inline constexpr ItemRef kNoItem{ItemKind::Track, -1};

struct Marker {
    const char* type = nullptr;  // a vt:: name
    kicad_int::P at;
    ItemRef main, aux = kNoItem;
};

struct Markers {
    std::vector<Marker> list;
    // False: KiCad can make a marker here whose position is uncertain (an arc,
    // a tie between fill triangles, copper more than 1 m from the origin).
    bool complete = true;
};

// What the markers depend on besides the board: the checker's rules.
class MarkerRules {
public:
    virtual ~MarkerRules() = default;
    // The clearance between two items on a layer, in nm; nothing when a rule ignores the pair.
    virtual std::optional<std::int64_t> clearance(ItemRef a, ItemRef b, int layer) const = 0;
    virtual std::optional<std::int64_t> hole_clearance(ItemRef a, ItemRef b, int layer) const = 0;
    // DRC_ENGINE::IsNetTieExclusion
    virtual bool net_tie(int net, int layer, kicad_int::P at, ItemRef colliding) const = 0;
    virtual std::optional<std::int64_t> edge_clearance(ItemRef item, ItemRef edge) const = 0;

    std::int64_t epsilon = 0;
    double max_error = 0;
    bool shorts = true, clearances = true, holes = true;  // false: the type is ignored
    bool all_track_errors = false;
};

class MarkerFinder {
public:
    MarkerFinder(const Board& board, const Connectivity& flash, const MarkerRules& rules) : b_(board), flash_(flash), r_(rules) {}

    // Clearance, shorting, crossing and hole clearance markers of tracks, vias, pads and graphics.
    Markers copper(ItemRef a, ItemRef b) const;
    // Item against the stored fill. A tie in the zone tree can move the marker.
    Markers zone(const Violation& v) const;
    // A straight track and a routed or drawn arc with one collision point.
    std::optional<Marker> arc_clearance(const Violation& v) const;
    // A track with one connected backdrilled or post-machined item.
    Markers post_machined(const Violation& v) const;
    // The markers of two holes, of one type: hole_to_hole or holes_co_located.
    Markers holes(ItemRef a, ItemRef b, const char* type) const;
    // One marker for each piece of an outline graphic (or for the slot of an NPTH pad) that is too
    // near the item. KiCad reports the first one it finds, in an order that is not known here.
    Markers edge(ItemRef item, ItemRef edge) const;
    // An item against a keepout area.
    Markers keepout(ItemRef item, std::size_t zone) const;
    // Candidate only. Another pad can give the same distance, or a track can block this path.
    struct PadPath {
        Marker marker;
        double distance;
        kicad_int::P from, to;
    };
    std::optional<PadPath> pad_path(ItemRef a, ItemRef b) const;
    // The reported path must agree with the direct connection in both endpoints and distance.
    std::optional<PadPath> pad_path(const Violation& v) const;
    // A direct path between two isolated round pads. Other paths can have tied witnesses.
    Markers creepage(const Violation& v) const;
    // The position of an item, where a custom disallow rule puts its marker.
    kicad_int::P position(ItemRef item) const;

private:
    using Shape = std::vector<kicad_int::Solid>;

    const Board& b_;
    const Connectivity& flash_;
    const MarkerRules& r_;

    bool in_reach(ItemRef r) const;
    std::string uuid(ItemRef r) const { return item_uuid(b_, r); }
    int net(ItemRef r) const;
    std::uint64_t layers(ItemRef r) const;
    bool in_tree(ItemRef r, int layer) const;
    bool has_pad(ItemRef r, int layer) const;
    static std::optional<Shape> parts(const PadCopper& c);
    std::optional<Shape> pad_copper(const Pad& p, int layer) const;
    std::optional<Shape> shape(ItemRef r, int layer, bool queried) const;
    std::optional<kicad_int::Solid> hole(ItemRef r) const;
    std::int64_t less_epsilon(std::int64_t v) const { return v > r_.epsilon ? v - r_.epsilon : 0; }
    void track_test(ItemRef track, ItemRef other, int layer, Markers& out) const;
    void pad_test(ItemRef pad, ItemRef other, int layer, Markers& out) const;
};

}  // namespace hd
