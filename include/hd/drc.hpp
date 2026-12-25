// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The checker: a uniform-grid broad phase over every copper, hole and outline shape, then
// exact narrow-phase distance tests, spread over worker threads. The result is sorted, so it
// is identical for any thread count.

#include <cstddef>
#include <map>
#include <optional>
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
inline constexpr const char* kTrackAngle = "track_angle";
inline constexpr const char* kTrackSegmentLength = "track_segment_length";
}  // namespace vt

// The severities of findings, as a set of bits (kicad-cli's --severity-* options).
namespace sev {
inline constexpr unsigned kError = 1, kWarning = 2, kExclusion = 4;
inline constexpr unsigned kAll = kError | kWarning | kExclusion;
}  // namespace sev

enum class ItemKind { Track, Via, Edge, Pad, Zone, Footprint };

struct ItemRef {
    ItemKind kind = ItemKind::Track;
    int index = 0;  // into Board::tracks, Board::vias, Board::edges (first piece of the item) Board::pads or Board::zones
};

struct Violation {
    std::string type;
    double actual = 0;    // nm: a size, or a distance clamped at 0 as KiCad reports it (track_angle:
                          // this, gap and required are degrees)
    double gap = 0;       // nm: the distance before clamping (negative: the items overlap)
    double required = 0; // nm
    int layer = -1;       // copper layer index, or -1 when it applies to several
    // The project file's exclusion that covers it: an index into Rules::exclusions, or one of these.
    // Unconfirmed: an exclusion names its type and its items, but the position of KiCad's marker is
    // not known here, so the finding stays in the count.
    static constexpr int kNotExcluded = -1, kUnconfirmed = -2;
    int exclusion = kNotExcluded;
    Vec pos;              // where to look, nm
    std::vector<ItemRef> items;
    int outline = -1;     // copper_edge_clearance: which of `items` is the outline piece (an
                          // Edge.Cuts graphic, or an NPTH slot acting as one)
    bool known = false;   // the baseline has this finding (mark_known in report.hpp)
    // The value also fails the minimum, though `required` is the maximum: a rule set whose minimum
    // is above its maximum. KiCad's text then says "min" with the maximum's value.
    bool under_min = false;
    bool hole_first = false;  // hole_clearance: reverse the pair for KiCad's copper-first report
    std::string severity = "error";  // from the rules: "error" or "warning"
    int rule = -1;                   // the custom rule that set the requirement (index), or -1
    std::string rule_label;          // else the implicit rule's name, when it has one ("keepout area 'x'")
    std::string rule_severity;       // that rule's severity, if it sets one
    std::vector<Vec> path;           // creepage: the path found, as the points it runs through
    // Per item: the net it was checked with where that can differ from the file's (a track's or
    // via's net after propagation), else -1. The report names these; empty: the file's nets.
    std::vector<int> nets;

    // Excluded in the project file, or by a custom rule with (severity exclusion). Such a finding
    // is not a violation: KiCad does not count it and does not fail for it.
    bool excluded() const { return exclusion >= 0 || rule_severity == "exclusion"; }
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
    // The severities to report (sev:: bits). DrcResult::by_severity counts the others too.
    // Empty: report all of them.
    std::optional<unsigned> severities;
};

struct DrcResult {
    std::vector<Violation> violations;  // the findings of the severities asked for, the excluded ones too
    std::optional<unsigned> severities;              // DrcOptions::severities, as asked
    // The next three are for all the findings, also those of the severities not asked for.
    std::map<std::string, std::size_t> by_severity;  // an excluded finding is an "exclusion"
    std::size_t excluded = 0;
    std::size_t exclusions_unconfirmed = 0;  // how many have Violation::kUnconfirmed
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
    std::optional<std::string> baseline;  // the report that mark_known compared the findings with
};

DrcResult run_drc(const Board& board, const Rules& rules, const DrcOptions& opt = {});

// The sev:: bit of a severity's name. A name that is not known counts as an error.
unsigned severity_bit(const std::string& severity);
// The sev:: bit of a finding: kExclusion if it is excluded, whatever its severity on the board.
unsigned severity_bit(const Violation& v);
// Keep only the findings of these severities (run_drc does it for DrcOptions::severities).
void select_severities(DrcResult& r, unsigned severities);
// How many findings have one of these severities (sev:: bits), reported or not.
std::size_t count_severities(const DrcResult& r, unsigned severities);

const char* kind_name(ItemKind k);

}  // namespace hd
