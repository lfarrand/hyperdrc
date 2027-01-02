// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Design rules, in nanometres. KiCad keeps them in the project file (.kicad_pro), not the
// board: see project.hpp. The command line can override every value.

#include <array>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "hd/exclusions.hpp"

namespace hd {

struct RuleFile;
struct ClassAssignments;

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

struct ViaDrills {
    std::optional<double> via, micro;
    int priority = -1;  // NETCLASS constructor, for projects with no priority field since schema 4
};

struct NetClass {
    static constexpr std::uint16_t kAllDefaultFields = (std::uint16_t{1} << 10) - 1;
    std::optional<double> clearance;      // unset: inherited from Default
    int priority = -1;                    // lower number = higher priority (NETCLASS default -1)
    std::optional<double> diff_pair_gap;  // a smaller gap overrides clearance within a pair
    std::optional<double> microvia_diameter;  // replaces the board's microvia minimum; unset: Default's
    unsigned parameters = 0;              // which of KiCad's parameters it sets, a bit each (below)
};

// The parameters a net's classes must set between them, or KiCad adds Default to the classes
// (NET_SETTINGS::addMissingDefaults), by their names in the .kicad_pro file. The bit after
// theirs is the tuning profile, wanted only when Default has one.
constexpr const char* kNetClassParameters[] = {"clearance", "track_width", "via_diameter", "via_drill", "microvia_diameter",
                                               "microvia_drill", "diff_pair_width", "diff_pair_gap", "wire_width", "bus_width"};
constexpr unsigned kTuningProfileBit = 1u << std::size(kNetClassParameters);

// What the classes of a net give it (Rules::values_for).
struct ClassValues {
    double clearance = 0;
    std::optional<double> diff_pair_gap;  // only when it is smaller than the clearance
};

struct NetClassPattern {
    std::string pattern;
    std::string netclass;
    std::shared_ptr<const std::regex> re;  // compiled ASCII regex, if available
    bool unsupported_syntax = false;       // wxRE_ADVANCED syntax not matched by ECMAScript
    std::size_t prefix = 0;  // leading bytes required by both the wildcard and the regex
};

struct Rules {
    double clearance = 200000;        // the Default net class's clearance
    double min_clearance = 0;         // board-wide floor under every class clearance
    double silk_clearance = 0;  // min_silk_clearance, nm. A negative value disables the check.
    double min_text_height = 800000;   // silkscreen only
    double min_text_thickness = 80000;
    double min_connection = 0;        // minimum width of a copper neck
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
    // In nm. The physical model and creepage_kicad_groove use this value.
    // At zero the path must go around every groove.
    double min_groove_width = 0;
    double mask_to_copper = 0;   // solder mask opening to other copper, nm
    double epsilon = kKicadDrcEpsilonNm;
    bool use_height_for_length_calcs = true;  // KiCad counts vias only with this setting on
    std::optional<double> default_diff_pair_gap;  // the Default class's diff pair gap
    bool default_tuning_profile = false;          // the Default class has a tuning profile
    bool default_has_diff_pair_gap = true;        // false only when project's Default class omits diff_pair_gap
    double max_error = 5000;          // chord error of the polygons KiCad makes of round shapes and outline arcs
    std::optional<double> default_microvia_diameter;  // the Default class's; unset: the board minimum

    std::string project_name;
    std::map<std::string, std::string> text_variables;
    bool custom_drawing_sheet = false;

    // Violation type -> "error", "warning" or "ignore" (KiCad's rule_severities). A type not
    // listed gets KiCad's default: a warning for hole_to_hole and holes_co_located, otherwise
    // an error. Ignored types are not reported.
    std::map<std::string, std::string> severities;

    std::map<std::string, NetClass> classes;                      // excluding Default
    int default_priority = std::numeric_limits<int>::max();       // Default netclass priority
    std::map<std::string, std::vector<std::string>> assignments;  // net -> explicit classes
    std::vector<NetClassPattern> patterns;
    std::map<std::string, ViaDrills> via_drills;  // including Default, if the project supplies it

    std::size_t expanded_patterns = 0;
    bool bus_patterns_unchecked = false;
    bool incomplete = false;  // The project assigns net chains that the checker cannot apply.
    bool has_long_regex = false;
    bool has_unsupported_regex = false;
    bool regex_unchecked(const std::string& net) const;
    bool regex_syntax_unchecked(const std::string& net) const;
    bool bus_unchecked(const std::string& net) const;

    // PCB_VIA::GetDrillValue for a zero drill. Missing class fields give
    // -1 nm. An explicit zero stays zero. No value means unresolved.
    std::optional<double> via_drill_for(const std::string& net, bool micro) const;

    std::map<std::string, std::string> tuning_by_class;
    std::vector<TuningProfile> profiles;
    // Geometry uses the first profile with this name. The delay cache uses the last.
    const TuningProfile* profile_for(const std::vector<std::string>& ordered_classes, bool delay = false) const;

    // Add or update a class; a new one gets the next priority after the existing ones.
    void set_class_clearance(const std::string& name, double clearance);
    // Add a net class pattern: matches as an anchored regex or a whole-name wildcard
    // (* and ?), case-sensitive, like KiCad.
    void add_pattern(const std::string& pattern, const std::string& netclass);

    // The clearance and the diff pair gap KiCad would use for a net. Each comes from the
    // highest-priority class that sets it, of all the classes that the net is assigned to or
    // matches (as KiCad 9 combines them), otherwise from Default. Of two classes with the same
    // priority, the first by name comes first. The gap is there only when it is smaller than
    // the clearance: it then applies between the net and its partner. Neither is below
    // min_clearance. The empty net is always Default.
    ClassValues values_for(const std::string& net) const;
    // The same before the min_clearance floor (a custom rule overriding it isn't floored).
    ClassValues class_values_for(const std::string& net) const;
    // The classes a net belongs to: its explicit assignments plus every matching pattern,
    // without duplicates (empty: Default).
    std::vector<std::string> classes_of(const std::string& net) const;
    // Thin wrappers around values_for() / class_values_for().
    double clearance_for(const std::string& net) const { return values_for(net).clearance; }
    double class_clearance_for(const std::string& net) const { return class_values_for(net).clearance; }
    std::optional<double> diff_pair_gap_for(const std::string& net) const { return values_for(net).diff_pair_gap; }
    std::optional<double> class_diff_pair_gap_for(const std::string& net) const { return class_values_for(net).diff_pair_gap; }
    // Whether KiCad creates a named netclass diff-pair gap rule for this net.
    bool has_diff_pair_gap_rule(const std::string& net) const;
    // The classes of a net in KiCad's order for a composite class: by priority, then name, and
    // Default last when the others leave a parameter unset. Empty: in no class (Default).
    std::vector<std::string> classes_by_priority(const std::string& net) const;
    // The minimum microvia diameter of a net in `names` (classes_by_priority of the net; empty: in
    // no class). KiCad's net class rule replaces the board's minimum, also with a smaller value:
    // the first class that sets a microvia diameter, otherwise Default's. When Default sets none
    // either, a net without a class keeps the board's minimum, and a net with a class has no
    // minimum (0). A class's microvia drill is only KiCad's preferred size: the board's drill
    // minimum stays.
    double min_microvia_diameter_in(const std::vector<std::string>& names) const;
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

    // KiCad 10.0.9 BOARD_DESIGN_SETTINGS defaults (used when no .kicad_pro exists, and as the
    // starting point for any key a project file omits).
    static Rules kicad_defaults();
    // The findings that the user excluded in KiCad, from the project file: sorted, each one once.
    std::vector<Exclusion> exclusions;
    // The project's component class assignments (null: none).
    std::shared_ptr<const ClassAssignments> class_assignments;
};

// KiCad-style wildcard over the whole text: '*' any run, '?' one character, case-sensitive.
bool wildcard_match(std::string_view pattern, std::string_view text);

// KiCad's diff pair naming: the net that pairs with `net` (USB_DP <-> USB_DN, CLK+ <->
// CLK-, D_P_1 <-> D_N_1: the last character that isn't a digit or '_' must be +, -, P or N).
bool diff_pair_partner(std::string_view net, std::string& partner);

// Round to whole nanometres, KiCad's internal unit.
double to_nm(double mm);

}  // namespace hd
