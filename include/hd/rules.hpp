// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Design rules, in nanometres. KiCad keeps them in the project file (.kicad_pro), not the
// board: see project.hpp. The command line can override every value.

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hd {

struct RuleFile;

// KiCad's DRC epsilon (its advanced-config DRCEpsilon, 0.5 um): distance rules are relaxed
// by this much, so geometry that misses a rule by less is not a violation.
constexpr double kKicadDrcEpsilonNm = 500.0;

// KiCad stores geometry in nm and propagation rates in attoseconds per mm.
struct TuningProfile {
    struct Layer {
        std::string signal;
        int width = 0;
        int gap = 0;
        int delay = 0;
    };
    std::string name;
    bool differential = false;
    bool time_domain = false;
    int via_delay = 0;
    std::vector<Layer> layers;
    // Signal start and end, then drill start and end. The value is a time.
    std::map<std::array<std::string, 4>, int> overrides;
    int rate(std::string_view layer) const;
};

struct NetClass {
    static constexpr std::uint16_t kAllDefaultFields = (std::uint16_t{1} << 10) - 1;
    std::optional<double> clearance;      // unset: inherited from Default
    int priority = 0;                     // lower number = higher priority (KiCad 9)
    std::optional<double> diff_pair_gap;  // a smaller gap overrides clearance within a pair
    std::uint16_t defined_fields = 0;     // numeric fields set in .kicad_pro (NET_SETTINGS::addMissingDefaults)
};

struct NetClassPattern {
    std::string pattern;
    std::string netclass;
    std::shared_ptr<const std::regex> re;  // anchored regex form, if the pattern is valid regex
};

struct Rules {
    double clearance = 200000;        // the Default net class's clearance
    double min_clearance = 0;         // board-wide floor under every class clearance
    double min_track_width = 0;       // 0 = not checked
    int min_resolved_spokes = 2;
    double min_via_diameter = 0;      // 0 = not checked
    double min_drill = 0;             // via hole; 0 = not checked
    double min_annular = 0;           // via (size - drill) / 2; 0 = not checked
    double min_microvia_diameter = 0; // 0 = not checked
    double min_microvia_drill = 0;    // 0 = not checked
    double hole_to_hole = 250000;     // drill edge to drill edge, any nets; 0 = off unless a custom rule sets one
    double hole_clearance = 250000;   // drill edge to other-net copper; 0 = only holes cutting copper
    double edge_clearance = 500000;   // copper to board outline; 0 = only copper crossing it
    double epsilon = kKicadDrcEpsilonNm;
    bool use_height_for_length_calcs = true;  // KiCad counts vias only with this setting on
    double max_error = 5000;          // chord error of the polygons KiCad makes of round shapes
    std::optional<double> default_diff_pair_gap;  // the Default class's diff pair gap
    bool default_has_diff_pair_gap = true;        // false only when project's Default class omits diff_pair_gap

    // Violation type -> "error", "warning" or "ignore" (KiCad's rule_severities). A type not
    // listed gets KiCad's default: a warning for hole_to_hole and holes_co_located, otherwise
    // an error. Ignored types are not reported.
    std::map<std::string, std::string> severities;

    std::map<std::string, NetClass> classes;                      // excluding Default
    std::map<std::string, std::vector<std::string>> assignments;  // net -> explicit classes
    std::vector<NetClassPattern> patterns;

    std::map<std::string, std::string> tuning_by_class;
    std::vector<TuningProfile> profiles;
    // Geometry uses the first profile with this name. The delay cache uses the last.
    const TuningProfile* profile_for(const std::vector<std::string>& ordered_classes, bool delay = false) const;

    // Add or update a class; a new one gets the next priority after the existing ones.
    void set_class_clearance(const std::string& name, double clearance);
    // Add a net class pattern: matches as a whole-name regex or a whole-name wildcard
    // (* and ?), case-sensitive, like KiCad.
    void add_pattern(const std::string& pattern, const std::string& netclass);

    // The clearance KiCad would use for a net: of the classes it is assigned to or matches
    // (all of them, as KiCad 9 combines them), the highest-priority one that sets a clearance;
    // otherwise Default. Never below min_clearance. The empty net is always Default.
    double clearance_for(const std::string& net) const;
    // The same before the min_clearance floor (a custom rule overriding it isn't floored).
    double class_clearance_for(const std::string& net) const;
    // The classes a net belongs to: its explicit assignments plus every matching pattern,
    // without duplicates (empty: Default).
    std::vector<std::string> classes_of(const std::string& net) const;
    // KiCad's diff pair override: resolves the net's effective clearance and diff pair gap
    // across its classes in priority order (falling back to Default). If the effective gap
    // is smaller than the effective clearance, that gap applies between the net and its
    // partner. Returns the gap, or nullopt.
    std::optional<double> diff_pair_gap_for(const std::string& net) const;
    // The same before the min_clearance floor.
    std::optional<double> class_diff_pair_gap_for(const std::string& net) const;
    // Whether KiCad creates a named netclass diff-pair gap rule for this net.
    bool has_diff_pair_gap_rule(const std::string& net) const;
    // The classes of a net in KiCad's order for a composite class: by priority, then name.
    std::vector<std::string> classes_by_priority(const std::string& net) const;
    // KiCad's implicit-rule order for an effective netclass: bucket 0 = Default,
    // bucket 1 = single complete netclass, bucket 2 = composite netclass (including
    // ",Default" when any parameter is inherited from Default).
    std::pair<int, std::string> effective_netclass_order(const std::vector<std::string>& ordered_classes) const;
    // The severity of a violation type.
    const std::string& severity(const std::string& type) const;
    // The largest distance any rule can require (sizes the spatial grid), custom rules
    // included.
    double max_distance() const;
    // Whether KiCad runs its hole to hole test at all: only when some hole to hole constraint,
    // the board's or a custom rule's, is above 0 (DRC_ENGINE::QueryWorstConstraint). Without
    // one, co-located holes aren't reported either.
    bool hole_to_hole_tested() const;

    // Custom rules from the board's .kicad_dru (null: none), and the file's name.
    std::shared_ptr<const RuleFile> custom;
    std::string custom_source;
};

// KiCad-style wildcard over the whole text: '*' any run, '?' one character, case-sensitive.
bool wildcard_match(std::string_view pattern, std::string_view text);

// KiCad's diff pair naming: the net that pairs with `net` (USB_DP <-> USB_DN, CLK+ <->
// CLK-, D_P_1 <-> D_N_1: the last character that isn't a digit or '_' must be +, -, P or N).
bool diff_pair_partner(std::string_view net, std::string& partner);

// Round to whole nanometres, KiCad's internal unit.
double to_nm(double mm);

}  // namespace hd
