// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Which value of a constraint applies to an item or a pair of items, the way KiCad's
// DRC_ENGINE::EvalRules decides it: the implicit rules (board setup, net classes) first,
// then the custom rules in file order, each match overriding what came before it (min, opt
// and max separately). A clearance set by a custom rule is final; otherwise local
// clearances are taken into account and the board minimum is a floor.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "hd/dru.hpp"
#include "hd/rules.hpp"

namespace hd {

struct Resolved {
    std::optional<double> min, opt, max;  // nm
    int rule = -1;                   // the custom rule that decided it (index), -1: board or net class
    const TuningProfile* profile = nullptr;
    std::string severity;            // that rule's severity; "" = the board's for the violation type
};

class ConstraintResolver {
public:
    // `custom` may be null. Only rules that can be applied are used; the caller reports the
    // others.
    ConstraintResolver(const Rules& rules, const RuleFile* custom, const RuleWorld& world);

    // Whether an applied custom rule has a constraint of this type.
    bool has_custom(Constraint c) const;
    // Whether any applied custom rule depends on the layer (a (layer ...) item, or a condition
    // using a layer).
    bool layer_dependent() const { return layer_dependent_; }

    // `layer` is the copper layer being checked, or -1 when the check isn't about one layer.
    Resolved resolve(Constraint c, const RuleItem& a, const RuleItem* b, int layer) const;

    // The largest distance an applied custom rule can require (sizes the spatial grid).
    double max_distance() const;
    // The largest min of constraint c from an applied custom rule (0: none).
    double worst(Constraint c) const;
    // Whether an applied custom rule with constraint c has a condition (KiCad's
    // DRC_ENGINE::HasConditionalConstraint).
    bool has_conditional(Constraint c) const;
    // Whether an applied rule with a constraint of this type names layers (so it can ask
    // different amounts on different layers of the same items).
    bool has_layered(Constraint c) const;
    // An upper bound of resolve(c, a, b, layer).min over every item a of net `na` and b of net
    // `nb` (0 where no rule applies; implicit values are not included, so use it for
    // constraints that have none, like creepage). Conditions that look only at nets are
    // evaluated with placeholder tracks of those nets on `layer`, as KiCad does; a condition
    // that looks at the items might hold, so its rule counts.
    double bound(Constraint c, int na, int nb, int layer) const;

    // Each applied custom rule with a constraint c whose min is above `above`, and which items
    // can be on its A and B side in some pair, on some layer: two items the rule matches always
    // have one on each side. The other item is unknown, so the masks can hold too many items,
    // never too few. In rule order.
    struct Reach {
        double distance = 0;               // the min
        std::vector<char> side[2];         // per item of `items`: may be item A, item B
    };
    std::vector<Reach> reaches(Constraint c, const std::vector<RuleItem>& items, double above) const;

    // The last applied custom rule disallowing item `a` (whose kind is `mask`, a disallow::
    // flag, and which is on `layers`: copper layers, plus kFront/kBack for a footprint with
    // a courtyard on that side), as KiCad's DISALLOW evaluation: a rule counts when it
    // disallows that kind, one of its layers is the item's, and its condition holds for A
    // alone. nullopt: none.
    static constexpr std::uint64_t kFront = std::uint64_t{1} << 62, kBack = std::uint64_t{1} << 61;
    std::optional<Resolved> disallowed(const RuleItem& a, std::uint32_t mask, std::uint64_t layers, int copper_layers) const;
    bool has_disallow() const { return has_custom(Constraint::Disallow); }

    // Look up each net's class clearance and diff pair partner once (nets 1..count-1, by the
    // world's names), so resolving doesn't match net class patterns again for every pair.
    void cache_nets(int count);

    // Bind after net propagation and area classification, before starting workers.
    // The items must keep their values and indices until the end of the check.
    void cache_items(std::vector<RuleItem>& items);

private:
    std::shared_ptr<struct RuleBindings> bindings_;
    const Rules& rules_;
    const RuleWorld& world_;
    std::vector<const DruRule*> applied_;
    const DruRule* first_ = nullptr;
    bool layer_dependent_ = false;
    bool profile_clearance_ = false;
    void apply_profile(Resolved& res, Constraint c, const RuleItem& a, const RuleItem* b) const;
    std::vector<double> clearance_;                // per net (cache_nets), -1: not cached
    std::vector<int> partner_;                     // diff pair partner net, -1: none
    std::vector<std::optional<double>> pair_gap_;  // its class's diff pair gap

    static bool on_layer(const DruRule& r, int layer);
    bool applies(const DruRule& r, Constraint c, const RuleItem& a, const RuleItem* b, int layer) const;
    double class_clearance(const RuleItem& it) const;
    double class_microvia_diameter(const RuleItem& it) const;
};

}  // namespace hd
