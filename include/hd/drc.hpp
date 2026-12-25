// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The checker: a uniform-grid broad phase over every copper, hole and outline shape, then
// exact narrow-phase distance tests, spread over worker threads. The result is sorted, so it
// is identical for any thread count.

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "hd/board.hpp"
#include "hd/geometry.hpp"
#include "hd/netlist.hpp"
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
inline constexpr const char* kTrackAngle = "track_angle";
inline constexpr const char* kTrackSegmentLength = "track_segment_length";
inline constexpr const char* kDisabledLayer = "item_on_disabled_layer";
inline constexpr const char* kInvalidOutline = "invalid_outline";
inline constexpr const char* kTextOnEdge = "text_on_edge_cuts";
inline constexpr const char* kFootprint = "footprint";
inline constexpr const char* kFootprintTypeMismatch = "footprint_type_mismatch";
inline constexpr const char* kPadstack = "padstack";
inline constexpr const char* kPadstackInvalid = "padstack_invalid";
inline constexpr const char* kPadWithoutHole = "through_hole_pad_without_hole";
// Schematic parity: only checked with a netlist (DrcOptions::netlist).
inline constexpr const char* kDuplicateFootprints = "duplicate_footprints";
inline constexpr const char* kMissingFootprint = "missing_footprint";
inline constexpr const char* kExtraFootprint = "extra_footprint";
inline constexpr const char* kNetConflict = "net_conflict";
inline constexpr const char* kSymbolMismatch = "footprint_symbol_mismatch";
inline constexpr const char* kFiltersMismatch = "footprint_filters_mismatch";
inline constexpr const char* kFieldMismatch = "footprint_symbol_field_mismatch";
inline constexpr const char* kAssertion = "assertion_failure";
}  // namespace vt

// Graphic: copper drawn in a net-tie footprint.
enum class ItemKind { Track, Via, Edge, Pad, Zone, Footprint, Disabled, Outline, EdgeText, Board, Graphic };

struct ItemRef {
    ItemKind kind = ItemKind::Track;
    // Into Board::tracks, Board::vias, Board::edges (first piece of the item), Board::pads,
    // Board::zones, Board::footprints, Board::disabled_items, Board::outline, Board::edge_texts
    // or Board::net_tie_copper; 0 for the board.
    int index = 0;
};

struct Violation {
    std::string type;
    double actual = 0;    // nm: a size, or a distance clamped at 0 as KiCad reports it (track_angle:
                          // this, gap and required are degrees)
    double gap = 0;       // nm: the distance before clamping (negative: the items overlap)
    double required = 0; // nm
    int layer = -1;       // copper layer index (Board::layer_name), or -1 when it applies to several
    Vec pos;              // where to look, nm
    std::vector<ItemRef> items;
    int outline = -1;     // copper_edge_clearance: which of `items` is the outline piece (an
                          // Edge.Cuts graphic, or an NPTH slot acting as one)
    std::string severity = "error";  // from the rules: "error" or "warning"
    int rule = -1;                   // the custom rule that set the requirement (index), or -1
    // Else the implicit rule's name, when it has one ("keepout area 'x'"). An assertion failure:
    // the rule and its expression.
    std::string rule_label;
    std::string rule_severity;       // that rule's severity, if it sets one
    std::vector<Vec> path;           // creepage: the path found, as the points it runs through
    std::string detail;              // a finding that is not a distance: what is wrong, as KiCad says it
    // Per item: the net it was checked with where that can differ from the file's (a track's or
    // via's net after propagation), else -1. The report names these; empty: the file's nets.
    std::vector<int> nets;
    // Schematic parity, padstack, footprint or net-tie findings (actual and required are 0):
    // what differs or is wrong, in KiCad's words. "" for all others. A finding about a footprint
    // not on the board has no items and no position.
    std::string message;
    int part = 0;                    // counts the findings with the same items and type, from 1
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
    // The schematic's netlist, for the schematic parity checks (null: they are not run). The
    // board must be read with ReadFields::Yes.
    const Netlist* netlist = nullptr;
};

struct DrcResult {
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
    std::size_t track_joints_unchecked = 0;
    std::size_t track_lengths_unchecked = 0;  // Length outside KiCad's signed 32-bit range.
    // Schematic parity: footprints whose pads HyperDRC doesn't read, so their nets are not checked.
    std::size_t parity_unchecked = 0;
    // Custom rules (by index) that were applied but not to every item they can be about, and why:
    // the board isn't proven clean.
    std::vector<std::pair<int, std::string>> partial_rules;
    std::vector<std::string> outline_not_checked;  // parts of the outline test not evaluated, and why
    std::size_t pads_unchecked = 0;      // pads whose shape is too large or too complex for the padstack check
    std::size_t net_ties_unchecked = 0;  // net-tie footprints with copper that the net-tie check can't use
};

DrcResult run_drc(const Board& board, const Rules& rules, const DrcOptions& opt = {});

const char* kind_name(ItemKind k);

}  // namespace hd
