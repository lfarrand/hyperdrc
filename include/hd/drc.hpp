// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The checker: a uniform-grid broad phase over every copper, hole and outline shape, then
// exact narrow-phase distance tests, spread over worker threads. The result is sorted, so it
// is identical for any thread count.

#include <cstddef>
#include <string>
#include <vector>

#include "hd/board.hpp"
#include "hd/geometry.hpp"
#include "hd/rules.hpp"

namespace hd {

// Violation types, named as in `kicad-cli pcb drc --format json` so reports can be compared.
namespace vt {
inline constexpr const char* kClearance = "clearance";
inline constexpr const char* kShorting = "shorting_items";
inline constexpr const char* kTracksCrossing = "tracks_crossing";
inline constexpr const char* kHoleClearance = "hole_clearance";
inline constexpr const char* kHoleToHole = "hole_to_hole";
inline constexpr const char* kHolesColocated = "holes_co_located";
inline constexpr const char* kEdgeClearance = "copper_edge_clearance";
inline constexpr const char* kTrackWidth = "track_width";
inline constexpr const char* kNotAllowed = "items_not_allowed";
inline constexpr const char* kViaDiameter = "via_diameter";
inline constexpr const char* kDrill = "drill_out_of_range";
inline constexpr const char* kMicroviaDrill = "microvia_drill_out_of_range";
inline constexpr const char* kAnnular = "annular_width";
inline constexpr const char* kCreepage = "creepage";
inline constexpr const char* kLength = "length_out_of_range";
inline constexpr const char* kMissingProfile = "missing_tuning_profile";
inline constexpr const char* kSkew = "skew_out_of_range";
inline constexpr const char* kDiffPairUncoupled = "diff_pair_uncoupled_length_too_long";
inline constexpr const char* kDiffPairGap = "diff_pair_gap_out_of_range";
inline constexpr const char* kTrackAngle = "track_angle";
inline constexpr const char* kTrackSegmentLength = "track_segment_length";
inline constexpr const char* kTrackDangling = "track_dangling";
inline constexpr const char* kIsolated = "isolated_copper";
inline constexpr const char* kStarved = "starved_thermal";
inline constexpr const char* kUnconnected = "unconnected_items";
inline constexpr const char* kViaCount = "too_many_vias";
inline constexpr const char* kViaDangling = "via_dangling";
}  // namespace vt

enum class ItemKind { Track, Via, Edge, Pad, Zone, Footprint, Graphic };

struct ItemRef {
    ItemKind kind = ItemKind::Track;
    int index = 0;  // into Board::tracks, Board::vias, Board::edges (first piece of the item) Board::pads or Board::zones
};

struct Violation {
    std::string type;
    double actual = 0;    // nm: a size, or a distance clamped at 0 as KiCad reports it (track_angle:
                          // this, gap and required are degrees; starved_thermal and too_many_vias use whole counts)
    double gap = 0;       // nm: the distance before clamping (negative: the items overlap)
    double required = 0; // nm
    int layer = -1;       // copper layer index, or -1 when it applies to several
    Vec pos;              // where to look, nm (track_dangling: the end that isn't connected)
    std::vector<ItemRef> items;
    int outline = -1;     // copper_edge_clearance: which of `items` is the outline piece (an
                          // Edge.Cuts graphic, or an NPTH slot acting as one)
    std::string severity = "error";  // from the rules: "error", "warning" (or "exclusion")
    int rule = -1;                   // the custom rule that set the requirement (index), or -1
    std::string rule_label;          // else the implicit rule's name, when it has one ("keepout area 'x'")
    std::string rule_severity;       // that rule's severity, if it sets one
    std::vector<Vec> path;           // creepage: the path found, as the points it runs through
    // Per item: the net it was checked with where that can differ from the file's (a track's or
    // via's net after propagation), else -1. The report names these; empty: the file's nets.
    std::vector<int> nets;
    int ignored_spokes = 0;  // spokes to a fill connected to this pad alone
};

struct DrcOptions {
    int threads = 0;      // 0 = all hardware threads
    // KiCad's "Report all errors for each track" (kicad-cli --all-track-errors): a pair with a
    // copper finding also gets its hole clearance finding. Off, like KiCad's default, a pair
    // gets one of them. Every pair is reported either way (KiCad without the option stops at
    // the first finding per track and layer, in an order HyperDRC can't reproduce).
    bool all_track_errors = false;
    // KiCad gives tracks and vias the net of the pads they touch before it checks anything
    // (see connectivity.hpp), so copper of two nets that touches with no pad to settle it is
    // never reported. Off: every item keeps the net in the file, and such copper is a short.
    bool propagate_nets = true;
    // Creepage (custom rules' creepage constraints). Off: not checked, and the caller reports
    // those rules as not applied.
    bool creepage = true;
    // KiCad's model of creepage instead of the physical one: each copper layer alone, only
    // the two nets' copper, track centre lines blocking paths. The physical one (default)
    // joins the outer faces over the board's walls and crosses other copper for free, so it is
    // never longer.
    bool creepage_kicad = false;
    // For the tests: the reference that the per-item margins are compared with. Every box is
    // grown by half of the largest distance any rule can require, and no pair is refused by its
    // boxes. Slower, with the same findings; only `pairs_tested` differs.
    bool uniform_margins = false;
};

// Items in one cluster in a split net. KiCad can display a zone that
// touches a member of the cluster instead of that member.
struct SplitCluster {
    int net;
    std::vector<ItemRef> items;
    std::vector<int> zone_links;
};

struct DrcResult {
    std::vector<SplitCluster> split_clusters;
    std::vector<Violation> violations;
    std::size_t shapes = 0;        // shapes in the broad phase
    std::size_t pairs_tested = 0;  // narrow-phase tests run
    int threads_used = 1;
    double seconds = 0;
    StageTimes times;              // the check stages (connectivity to sort); the rest are 0
    std::size_t ambiguous_nets = 0;  // Connectivity::ambiguous: clusters whose net KiCad picks by memory layout
    std::size_t creepage_pairs = 0;     // net pairs within the largest creepage of each other
    std::size_t creepage_searches = 0;  // shortest-path searches run for them
    // KiCad's model: arc tracks (and custom pads' arcs) within reach of a curved board edge or
    // hole, which KiCad joins in a way HyperDRC doesn't reproduce: creepage not fully checked.
    std::size_t creepage_arcs_unchecked = 0;
    // Track joints at a wrong angle that HyperDRC can't tell to be in a pad or out of it, as KiCad
    // does (it reports none in a pad): the track_angle rules are not fully checked.
    bool thermals_unchecked = false;
    std::size_t track_joints_unchecked = 0;
    std::size_t net_lengths_unchecked = 0;  // Rule and net pairs with unsupported geometry.
    std::size_t pair_lengths_unchecked = 0;  // Overflow or unread copper that can change the coupled length.
    std::size_t pair_gaps_unchecked = 0;  // Coordinates outside the integer range or a custom pad boundary.
    std::size_t track_lengths_unchecked = 0;  // Length outside KiCad's signed 32-bit range.
};

DrcResult run_drc(const Board& board, const Rules& rules, const DrcOptions& opt = {});

const char* kind_name(ItemKind k);

}  // namespace hd
