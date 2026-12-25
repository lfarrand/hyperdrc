// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Custom design rules: KiCad's .kicad_dru files. The reader takes the rule file language
// ((version), (rule name (layer ...) (severity ...) (condition "...") (constraint ...))), and
// the condition language is compiled to a flat program and evaluated with KiCad's semantics:
// || binds tighter than &&, string == is case-insensitive and a wildcard match when the
// right-hand literal has * or ?, a property an item doesn't have is "undefined" (equal to
// nothing, and unequal to nothing either), and conditions are tried both ways round.
//
// Conditions see the board only through RuleWorld, so the checker decides what each item
// exposes. Anything HyperDRC can't evaluate is recorded on the rule, which is then "not
// applied": never silently dropped and never half-applied.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hd {

// The constraint types HyperDRC applies, and Other for the rest (kept so a rule's scope is
// known). Names as in the rule file.
enum class Constraint : std::uint8_t {
    Clearance,
    HoleClearance,
    EdgeClearance,
    HoleToHole,
    TrackWidth,
    ViaDiameter,
    HoleSize,
    AnnularWidth,
    Disallow,
    PhysicalClearance,
    PhysicalHoleClearance,
    Creepage,
    TrackAngle,          // degrees
    TrackSegmentLength,
    Assertion,
    Other,
};
const char* constraint_name(Constraint c);
// Whether HyperDRC checks this constraint type (Other and the physical ones: not yet).
bool constraint_checked(Constraint c);

// Disallow flags, as KiCad's (DRC_DISALLOW_*).
namespace disallow {
inline constexpr std::uint32_t kThroughVias = 1u << 0;
inline constexpr std::uint32_t kMicroVias = 1u << 1;
inline constexpr std::uint32_t kBlindVias = 1u << 2;
inline constexpr std::uint32_t kBuriedVias = 1u << 3;
inline constexpr std::uint32_t kTracks = 1u << 4;
inline constexpr std::uint32_t kPads = 1u << 5;
inline constexpr std::uint32_t kZones = 1u << 6;
inline constexpr std::uint32_t kTexts = 1u << 7;
inline constexpr std::uint32_t kGraphics = 1u << 8;
inline constexpr std::uint32_t kHoles = 1u << 9;
inline constexpr std::uint32_t kFootprints = 1u << 10;
// KiCad's DRC_DISALLOW_VIAS: a keepout's vias are through vias only.
inline constexpr std::uint32_t kVias = kThroughVias;
// "via" in a rule file: every kind of via (KiCad 10.0.9's rule parser).
inline constexpr std::uint32_t kAnyVia = kThroughVias | kMicroVias | kBlindVias | kBuriedVias;
}  // namespace disallow

// What a condition can ask about one item. The checker fills one per item (or per kind of
// item: conditions see nothing else, so items with equal RuleItems get equal answers).
enum class RuleItemType : std::uint8_t { Track, Arc, Via, Pad, Zone, Footprint, Graphic, Other };

inline constexpr int kNoLayerProperty = -1;
inline constexpr int kManyLayers = -2;
inline constexpr int kTechLayer = 64;  // the first id of the layers that are not copper

// What HyperDRC does not know about an item (RuleItem::unknown). Only holds() looks at it.
namespace unknown {
inline constexpr unsigned kNet = 1u << 0;
inline constexpr unsigned kWidth = 1u << 1;
inline constexpr unsigned kFootprint = 1u << 2;   // whether it is in a footprint or a group, and which
inline constexpr unsigned kCourtyards = 1u << 3;  // a courtyard function that says no can be wrong
inline constexpr unsigned kEnclosed = 1u << 4;    // enclosedByArea()
}  // namespace unknown

struct RuleItem {
    RuleItemType type = RuleItemType::Other;
    bool connected = false;  // tracks, vias, pads, copper zones (a net, possibly "no net")
    int net = 0;             // board net id; 0 = no net
    // What A.Layer gives: a copper layer (enabled or disabled), or kTechLayer + n for a layer
    // that is not copper. kNoLayerProperty: the item has no Layer (vias). kManyLayers: it has
    // one that equals no layer (a zone on several layers). A pad has its footprint's side, as in KiCad.
    int layer = kNoLayerProperty;
    std::uint64_t layers = 0;  // copper layers it is on, disabled ones included
    std::uint32_t absent_inner = 0;  // extra absent inner layers for tests: bit n is In<n>.Cu
    int via_type = -1;       // ViaType as int, for vias
    double width = -1;       // tracks: width, nm
    double diameter = -1;    // vias: diameter, nm
    double hole = -1;        // vias: drill, nm
    int footprint = -1;      // parent footprint (or itself), -1 = none
    int group = -1;          // the group it is in, else its parent footprint's; -1 = none
    int pad_type = -1;       // pads: 0 through-hole, 1 SMD, 2 edge connector, 3 NPTH
    int pad_shape = -1;      // pads: 0 circle, 1 rect, 2 oval, 3 trapezoid, 4 round-rect, 5 chamfered, 6 custom
    std::string_view pad_number;
    int fab_property = -1;   // pads: Pad::fab_property
    int zone = -1;           // zones: board zone index
    double local_clearance = -1;  // zones: their own clearance (max'ed with the implicit rules), nm; -1 none
    int id = -1;             // the checker's own id for the item, passed back to RuleWorld
    int cache_index = -1;    // index in the immutable array passed to cache_items, else -1
    int area_class = -1;     // the checker's answers to the area functions for this item (see RuleWorld::area)
    std::string_view type_name = {};  // what A.Type gives, when it isn't the name of `type`
    unsigned unknown = 0;    // unknown:: flags
};

// Area and courtyard functions (geometry-dependent): the checker answers them.
enum class AreaFn : std::uint8_t {
    IntersectsArea,        // intersectsArea('name')
    EnclosedByArea,        // enclosedByArea('name')
    IntersectsKeepout,     // intersectsKeepout('name') and the deprecated insideArea('name')
    IntersectsCourtyard,   // intersectsCourtyard('ref') and insideCourtyard
    IntersectsFrontCourtyard,
    IntersectsBackCourtyard,
};

class RuleWorld {
public:
    virtual ~RuleWorld() = default;
    virtual std::string_view net_name(int net) const = 0;
    // The net's classes, highest priority first; empty for a net in no class (Default).
    virtual const std::vector<std::string>& net_classes(int net) const = 0;
    // The net is assigned to Default and to no other class (net_classes leaves that out).
    virtual bool only_default_class(int /*net*/) const { return false; }
    virtual bool net_exists(std::string_view name) const = 0;
    virtual int copper_layers() const = 0;
    // Names a layer goes by (canonical, and the board's own name if it has one). Copper layers
    // by index, disabled copper layers starting at copper_layers(), the others from kTechLayer.
    virtual std::vector<std::string_view> layer_names(int layer) const = 0;
    virtual std::string_view footprint_reference(int fp) const = 0;
    virtual std::string_view footprint_lib_id(int fp) const = 0;
    virtual std::string_view footprint_sheet(int fp) const = 0;
    virtual std::string_view group_name(int group) const = 0;
    virtual int group_parent(int group) const = 0;  // the group that it is in, or -1
    // Area and courtyard tests; nullopt when the checker can't answer (the rule is then not
    // applied, which compile-time checks normally catch first).
    virtual std::optional<bool> area(AreaFn fn, std::string_view arg, const RuleItem& item, int layer) const = 0;
};

// One compiled condition expression.
struct Program;

struct Condition {
    std::string text;
    std::shared_ptr<const Program> root;
    std::string error;                     // a syntax error: KiCad rejects the whole rule file
    std::vector<std::string> unsupported;  // properties or functions HyperDRC can't evaluate yet
    bool geometry = false;                 // uses area or courtyard functions
    bool uses_b = false;                   // refers to item B (B. or AB.)
    bool uses_footprint = false;           // memberOfFootprint, memberOfSheet, Reference, ...
    bool uses_group = false;               // memberOfGroup
    bool uses_sizes = false;               // Width, Diameter or Hole
    bool uses_layer = false;               // Layer, L.Layer or existsOnLayer()
    bool uses_test_layer = false;          // L.Layer: the layer under test, not one of the item's
    // Looks at the item itself, not only at its net: any property or function other than
    // NetName, NetClass, Net, inDiffPair, isCoupledDiffPair, hasNetclass and hasExactNetclass.
    // Otherwise every item of a net gets the same answer.
    bool per_item = false;
    // Every area or courtyard function call: (function, argument), each once.
    std::vector<std::pair<AreaFn, std::string>> area_calls;
};

Condition compile_condition(std::string_view text);

// Evaluate for items A and B (B may be null) on copper layer `layer` (-1: no particular
// layer), as KiCad does: (A, B), then (B, A) if that fails. `constraint` matters only to
// isCoupledDiffPair().
bool evaluate(const Condition& c, const RuleWorld& w, const RuleItem& a, const RuleItem* b, int layer,
              Constraint constraint = Constraint::Other);

// Whether the condition can hold for a pair with `x` as its item A (side 0) or B (side 1) and
// any item at all as the other one, on `layer`. Three-valued logic: what looks at the other
// item is unknown, and only an answer that is false whatever the unknowns are is "no". So it
// never says no for a pair that evaluate() accepts in that order, and may say yes for one it
// refuses.
bool may_hold(const Condition& c, const RuleWorld& w, const RuleItem& x, int side, int layer,
              Constraint constraint = Constraint::Other);

// The item's type, as A.Type gives it.
std::string_view item_type_name(const RuleItem& it);

// Whether the expression holds for item A alone, in three-valued logic: Unknown when the answer
// depends on something that HyperDRC does not know (RuleItem::unknown, or no answer from
// RuleWorld::area). A blank expression holds, as in KiCad.
enum class Tri : std::uint8_t { False, True, Unknown };
Tri holds(const Condition& c, const RuleWorld& w, const RuleItem& a, int layer, Constraint constraint);

// A numeric expression with units, as in (min 0.2mm): the value in nm (mm, mil, in), or as
// written for unitless numbers. nullopt if it isn't one.
std::optional<double> evaluate_number(std::string_view text);

struct RuleConstraint {
    Constraint type = Constraint::Other;
    std::string name;  // as written
    std::optional<double> min, opt, max;  // nm
    std::uint32_t disallow = 0;
    std::optional<Condition> test;  // assertion: the expression
};

// Where a rule applies: (layer outer|inner|NAME), else everywhere.
struct RuleLayers {
    bool any = true;                  // no (layer ...) item
    std::uint64_t copper = 0;         // the copper layers it names
    std::uint64_t disabled = 0;       // the disabled copper layers it names (Board::disabled_layers)
    bool non_copper = false;          // it names a non-copper layer (enabled on the board)
    std::string source;               // as written

    // KiCad skips a rule that names no enabled layer. A rule that names one counts for an item on
    // a disabled layer too, if it names that layer.
    bool enabled() const { return any || copper != 0 || non_copper; }
    bool names(int layer) const { return any || (layer >= 0 && layer < 64 && ((copper | disabled) >> layer & 1u) != 0); }
};

struct DruRule {
    std::string name;
    int line = 0;
    RuleLayers layers;
    std::string severity;             // "", "error", "warning", "ignore" or "exclusion"
    std::vector<RuleConstraint> constraints;
    std::optional<Condition> condition;
    // Why the rule can't be applied (empty: it can, or it has nothing HyperDRC checks).
    std::vector<std::string> not_applied;
    bool checked() const;             // has a constraint of a type HyperDRC checks
    bool applied() const { return checked() && not_applied.empty(); }
    // Only assertions: the rule sets no distance, size or keepout.
    bool only_assertions() const;
};

struct RuleFile {
    int version = 0;
    std::vector<DruRule> rules;
    std::vector<std::string> errors;  // problems with the file itself (KiCad would reject it)
};

// Parse rule file text. Copper layer names resolve (layer ...) items (index order); names
// not in it are matched against KiCad's non-copper layers. Never throws: problems go to
// RuleFile::errors or the rule's not_applied list.
RuleFile parse_rule_file(std::string_view text, const std::vector<std::vector<std::string>>& copper_layer_names,
                         const std::vector<std::string>& disabled_layer_names = {});

// KiCad's wildcard match, '*' and '?'. Case-sensitive: wxString::Matches with its differences
// from a usual wildcard match ('?' after '*' matches nothing too, and it does not try again after
// a '?' or a character that does not match). Not case-sensitive: WildCompareString, a usual one.
bool kicad_matches(std::string_view pattern, std::string_view text, bool case_sensitive = true);

// KiCad's diff pair suffix match: polarity (+1 for P/+, -1 for N/-, 0 for none), the
// complementary net and the base name (DRC_ENGINE::MatchDpSuffix).
int match_dp_suffix(std::string_view net, std::string& complement, std::string& base);

}  // namespace hd
