// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The checker: a uniform-grid broad phase over every copper, hole and outline shape, then
// exact narrow-phase distance tests, spread over worker threads. The result is sorted, so it
// is identical for any thread count.

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "hd/board.hpp"
#include "hd/checks.hpp"
#include "hd/geometry.hpp"
#include "hd/netlist.hpp"
#include "hd/outline_font.hpp"
#include "hd/rules.hpp"

namespace hd {

// Violation types, named as in `kicad-cli pcb drc --format json` so reports can be compared.
// Each one has its row in the table of checks (src/checks.cpp).
namespace vt {
inline constexpr const char* kMaskBridge = "solder_mask_bridge";
inline constexpr const char* kClearance = "clearance";
inline constexpr const char* kShorting = "shorting_items";
inline constexpr const char* kTracksCrossing = "tracks_crossing";
inline constexpr const char* kHoleClearance = "hole_clearance";
inline constexpr const char* kHoleToHole = "hole_to_hole";
inline constexpr const char* kHolesColocated = "holes_co_located";
inline constexpr const char* kEdgeClearance = "copper_edge_clearance";
inline constexpr const char* kConnectionWidth = "connection_width";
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
inline constexpr const char* kCopperSliver = "copper_sliver";
inline constexpr const char* kTrackAngle = "track_angle";
inline constexpr const char* kTrackSegmentLength = "track_segment_length";
inline constexpr const char* kZonesIntersect = "zones_intersect";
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
inline constexpr const char* kTrackDangling = "track_dangling";
inline constexpr const char* kIsolated = "isolated_copper";
inline constexpr const char* kStarved = "starved_thermal";
inline constexpr const char* kUnconnected = "unconnected_items";
inline constexpr const char* kViaCount = "too_many_vias";
inline constexpr const char* kViaDangling = "via_dangling";
inline constexpr const char* kUnresolved = "unresolved_variable";
inline constexpr const char* kGenericWarning = "generic_warning";
inline constexpr const char* kGenericError = "generic_error";
inline constexpr const char* kSilkOverlap = "silk_overlap";
inline constexpr const char* kSilkMask = "silk_over_copper";
inline constexpr const char* kSilkEdge = "silk_edge_clearance";
inline constexpr const char* kTextHeight = "text_height";
inline constexpr const char* kTextThickness = "text_thickness";
inline constexpr const char* kMirroredFront = "mirrored_text_on_front_layer";
inline constexpr const char* kNonmirroredBack = "nonmirrored_text_on_back_layer";
inline constexpr const char* kCourtyardsOverlap = "courtyards_overlap";
inline constexpr const char* kPthInCourtyard = "pth_inside_courtyard";
inline constexpr const char* kNpthInCourtyard = "npth_inside_courtyard";
inline constexpr const char* kMalformedCourtyard = "malformed_courtyard";
inline constexpr const char* kMissingCourtyard = "missing_courtyard";
inline constexpr const char* kPostMachined = "track_on_post_machined_layer";
inline constexpr const char* kViaCentre = "track_not_centered_on_via";  // ignored unless the project gives it a severity
}  // namespace vt

// Violation::layer for a finding on F.CrtYd or B.CrtYd (no copper layer has these).
inline constexpr int kFrontCourtyard = -2;
inline constexpr int kBackCourtyard = -3;

// The severities of findings, as a set of bits (kicad-cli's --severity-* options).
namespace sev {
inline constexpr unsigned kError = 1, kWarning = 2, kExclusion = 4;
inline constexpr unsigned kAll = kError | kWarning | kExclusion;
}  // namespace sev

enum class ItemKind { Track, Via, Edge, Pad, Zone, Footprint, Disabled, Outline, EdgeText, Board, Graphic, Text, MaskGraphic };

struct ItemRef {
    ItemKind kind = ItemKind::Track;
    // Into Board::tracks, Board::vias, Board::edges (first piece of the item), Board::pads,
    // Board::zones, Board::footprints, Board::disabled_items, Board::outline, Board::edge_texts,
    // Board::graphics or Board::texts; 0 for the board.
    int index = 0;
};

struct Violation {
    std::string type;
    double actual = 0;    // nm: a size, or a distance clamped at 0 as KiCad reports it (track_angle and copper_sliver:
                          // this, gap and required are degrees; starved_thermal and too_many_vias use whole counts)
    double gap = 0;       // nm: the distance before clamping (negative: the items overlap)
    double required = 0; // nm
    int layer = -1;       // layer index, -1 for several layers, or a courtyard constant
    // The project file's exclusion that covers it: an index into Rules::exclusions, or one of these.
    // Unconfirmed: the rule or marker is uncertain, or an exclusion names a tied creepage path.
    // The finding stays in the count.
    static constexpr int kNotExcluded = -1, kUnconfirmed = -2;
    int exclusion = kNotExcluded;
    // Missing profiles have no copper layers. Keep the two names outside
    // the finding so that board findings do not need more space.
    union {
        std::uint64_t layer_mask = 0;  // internal: copper layers where this finding applies
        std::size_t missing_profile;   // kMissingProfile only, index into DrcResult::missing_profiles
    };
    Vec pos;              // where to look, nm (track_dangling: the end that isn't connected)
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
    // Keep the two net-tie part indices in existing alignment gaps. See exempt below.
    int tie_ord1 = 0;
    // Else the implicit rule's name, when it has one ("keepout area 'x'"). An assertion failure:
    // the rule and its expression.
    std::string rule_label;
    std::string rule_severity;       // that rule's severity, if it sets one
    std::vector<Vec> path;           // creepage path or the two ends of a copper neck
    std::string detail;              // a finding that is not a distance: what is wrong, as KiCad says it
    // Per item: the net it was checked with where that can differ from the file's (a track's,
    // via's or graphic's net after propagation), else -1. The report names these; empty: the
    // file's nets.
    std::vector<int> nets;
    // Schematic parity, padstack, footprint or net-tie findings (actual and required are 0):
    // what differs or is wrong, in KiCad's words. "" for all others. A finding about a footprint
    // not on the board has no items and no position.
    std::string message;
    int part = 0;                    // counts the findings with the same items and type, from 1
    int ignored_spokes = 0;  // spokes to a fill connected to this pad alone
    // Inside run_drc only: two parts that meet where a net tie allows it. It decides for the pair
    // when nothing of the pair is closer (or earlier in SHAPE_COMPOUND order at equal distance);
    // never in the result.
    bool exempt = false;
    // Only while checking: near a bore, where KiCad doesn't look (see DrcResult), and the copper
    // layers it is on (bit i is Board::copper_layers[i]).
    bool unreported = false;
    bool physical = false;  // physical rules use separate search and marker order
    bool internal_clearance = false;  // within a single outline, not between zone islands
    int tie_ord2 = 0;
    std::uint64_t layers = 0;
    // Excluded in the project file, or by a custom rule with (severity exclusion). Such a finding
    // is not a violation: KiCad does not count it and does not fail for it.
    bool excluded() const { return exclusion >= 0 || rule_severity == "exclusion"; }
};

struct CreepageRow {
    int rule = -1;          // custom rule index into Rules::custom->rules
    std::string rule_name;  // custom rule name
    int net_a = 0;          // net indices, ordered by net name
    int net_b = 0;
    double required = 0;    // necessary distance, nm
    bool found = false;     // true if a path within `limit` was found
    double distance = 0;    // shortest path found, nm (valid when `found` is true)
    double limit = 0;       // search limit used, nm (used when `found` is false)
    int layer = -1;         // copper layer index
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
    // joins the outer faces over the board's walls and crosses other copper for free. It goes
    // around a straight slot at the minimum width. KiCad can cross at equality.
    bool creepage_kicad = false;
    // With creepage_kicad: use Rules::min_groove_width, as KiCad does only when its advanced option
    // EnableCreepageSlot is on.
    bool creepage_kicad_groove = false;
    // Record one row per searched creepage rule and net pair in DrcResult::creepage_table.
    bool creepage_table = false;
    // For the tests: the reference that the per-item margins are compared with. Every box is
    // grown by half of the largest distance any rule can require, and no pair is refused by its
    // boxes. Slower, with the same findings; only `pairs_tested` differs.
    bool uniform_margins = false;
    // Keep only the first N findings of each type, in the result's order (0: none, only their
    // number). DrcResult::removed counts the rest. Empty: keep all of them.
    std::optional<std::size_t> max_per_type;
    // The finding types to report. Work that only the other types need is not done. The findings
    // of a selected type are the same as in a run with every type.
    CheckSet checks = CheckSet::all();
    // The severities to report (sev:: bits). DrcResult::by_severity counts the others too.
    // Empty: report all of them.
    std::optional<unsigned> severities;
    // The schematic's netlist, for the schematic parity checks (null: they are not run).
    const Netlist* netlist = nullptr;
    // Optional outline font files, directories and Fontconfig resolution
    // (requires -DHD_OUTLINE_FONTS=ON). Empty by default: unresolved outline
    // glyphs stay fail-closed.
    FontOptions fonts;
};

// Items in one cluster in a split net. KiCad can display a zone that
// touches a member of the cluster instead of that member.
struct SplitCluster {
    int net;
    std::vector<ItemRef> items;
    std::vector<int> zone_links;
};

struct DrcResult {
    // A skew report also names the reference net and its length. Only skew needs this data.
    struct SkewTarget {
        int net;
        std::int64_t length;
    };
    std::map<std::pair<int, int>, SkewTarget> skew_targets;  // by rule and measured net
    struct MissingProfile {
        std::string net_class, name;
    };
    std::vector<MissingProfile> missing_profiles;
    std::vector<SplitCluster> split_clusters;
    std::vector<Violation> violations;  // the findings of the severities asked for, the excluded ones too
    std::vector<CreepageRow> creepage_table;  // populated when DrcOptions::creepage_table is true
    std::optional<unsigned> severities;              // DrcOptions::severities, as asked
    // The next three are for all the findings, also those of the severities not asked for.
    std::map<std::string, std::size_t> by_severity;  // an excluded finding is an "exclusion"
    std::size_t excluded = 0;
    std::size_t exclusions_unconfirmed = 0;  // how many have Violation::kUnconfirmed
    std::optional<std::size_t> max_per_type;     // DrcOptions::max_per_type, as asked
    std::map<std::string, std::size_t> removed;  // per type, the findings that limit left out
    std::map<std::string, std::size_t> removed_new;  // counted findings outside the baseline
    std::map<std::string, std::size_t> removed_known;  // counted findings in the baseline
    CheckSet checks = CheckSet::all();           // the types that were checked
    std::size_t shapes = 0;        // shapes in the broad phase
    std::size_t pairs_tested = 0;  // narrow-phase tests run
    int threads_used = 1;
    double seconds = 0;
    StageTimes times;              // the check stages (connectivity to sort); the rest are 0
    bool ambiguous_paths = false;  // An evaluated fromTo() call changed its answer in another order.
    std::size_t ambiguous_nets = 0;  // Connectivity::ambiguous: clusters whose net KiCad picks by memory layout
    std::size_t creepage_pairs = 0;     // net pairs within the largest creepage of each other
    std::size_t creepage_searches = 0;  // shortest-path searches run for them
    // KiCad's model: arc tracks (and custom pads' arcs) within reach of a curved board edge or
    // hole, which KiCad joins in a way HyperDRC doesn't reproduce: creepage not fully checked.
    std::size_t creepage_arcs_unchecked = 0;
    // Malformed outlines or overlapping cutouts that the physical model cannot represent
    // (an island of board material or curved walls on a two-sided board).
    std::size_t creepage_outlines_unchecked = 0;
    std::size_t sliver_layers_unchecked = 0;  // Layers with missing copper geometry.
    // Track joints at a wrong angle that HyperDRC can't tell to be in a pad or out of it, as KiCad
    // does (it reports none in a pad): the track_angle rules are not fully checked.
    bool thermals_unchecked = false;
    bool ambiguous_zone_queries = false;  // Another track asking first changes a reported finding.
    std::size_t track_joints_unchecked = 0;
    std::size_t net_lengths_unchecked = 0;  // Rule and net pairs with unsupported geometry.
    std::size_t pair_lengths_unchecked = 0;  // Overflow or unread copper that can change the coupled length.
    std::size_t pair_gaps_unchecked = 0;  // Coordinates outside the integer range or a custom pad boundary.
    std::size_t via_drills_unchecked = 0;  // No usable drill in the effective net class.
    std::size_t annular_widths_unchecked = 0;  // Same-number pads outside the polygon calculation.
    bool silk_knockout_unchecked = false;
    std::size_t mask_faces_unchecked = 0;  // Healed mask outside KiCad's range or with uncertain curves.
    std::size_t mask_faces_sampled = 0;    // Subset with sampled arcs or uncertain custom pads.
    std::size_t track_lengths_unchecked = 0;  // Length outside KiCad's signed 32-bit range.
    // Schematic parity: footprints whose pads HyperDRC doesn't read, so their nets are not checked.
    std::size_t parity_unchecked = 0;
    // Custom rules (by index) that were applied but not to every item they can be about, and why:
    // the board isn't proven clean.
    std::vector<std::pair<int, std::string>> partial_rules;
    std::vector<std::string> outline_not_checked;  // parts of the outline test not evaluated, and why
    std::size_t pads_unchecked = 0;      // pads whose shape is too large or too complex for the padstack check
    // Net-tie footprints whose combined copper outlines or zone fills need further checks.
    std::size_t net_ties_unchecked = 0;
    std::size_t text_variables_unchecked = 0;
    std::size_t text_thickness_unchecked = 0;
    // With font options, identify incomplete items even when other fonts resolved.
    std::vector<std::string> text_thickness_unchecked_uuids;
    // Footprints with a courtyard that HyperDRC can't make as KiCad does: their courtyard
    // checks are not complete.
    std::size_t courtyards_unchecked = 0;
    // Pairs closer than their rule asks that KiCad does not report because one of them is
    // backdrilled or post-machined: its pad's copper outside a bore narrower than the pad, or a
    // bore so wide that KiCad doesn't look that far from the pad. A via or pad that meets a rule
    // area which bars it, only in one of these two ways, counts as one.
    std::size_t bores_unreported = 0;
    // Bored vias and pads whose creepage is not fully checked: in the physical model, where the
    // copper is gone and a path could run down the bore to what is left of the barrel; in
    // KiCad's, where a bore and a pad that isn't round are too close in size to say if KiCad
    // counts the pad as gone.
    std::size_t creepage_bores_unchecked = 0;
    // For creepage_kicad_groove, the searches for which KiCad's Linux and macOS builds do not get the
    // same distance (the shorter one is used). For either model, why the width was not used, or not in
    // full, on this board (empty: it was). In both cases creepage is not fully checked.
    std::size_t creepage_groove_unsettled = 0;
    std::string creepage_groove_unchecked;
    bool connection_width_unchecked = false;  // unsupported geometry or ambiguous rule
    // Zone pairs with no answer for zones_intersect: an outline has details of 50 nm or less, which
    // KiCad can drop, or crosses itself within 1 nm of the other (same_in_kicad, zone_outline.hpp).
    std::size_t zone_pairs_unchecked = 0;
    std::optional<std::string> baseline;  // the report that mark_known compared the findings with
    bool physical_unchecked = false;  // a physical rule can select geometry outside the reader's scope
    std::size_t disallow_unchecked = 0;  // a condition needs geometry we cannot build
};

// Throws std::logic_error when `board` was read without an item kind that a selected check or a
// custom rule reads (Board::read). Invalid net indices, footprint pad ranges,
// pad shapes, outline indices and enabled layer counts throw std::invalid_argument.
DrcResult run_drc(const Board& board, const Rules& rules, const DrcOptions& opt = {});

// Apply the list limit after baseline matching and severity selection.
void limit_per_type(DrcResult& res, std::size_t n);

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
