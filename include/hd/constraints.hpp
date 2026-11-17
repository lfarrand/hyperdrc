// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Which value of a constraint applies to an item or a pair of items, the way KiCad's
// DRC_ENGINE::EvalRules decides it: the implicit rules (board setup, net classes) first,
// then the custom rules in file order, each match overriding what came before it (min, opt
// and max separately). A clearance set by a custom rule is final; otherwise local
// clearances are taken into account and the board minimum is a floor.

#include <optional>
#include <string>
#include <vector>

#include "hd/dru.hpp"
#include "hd/rules.hpp"

namespace hd {

struct Resolved {
    std::optional<double> min, max;  // nm
    int rule = -1;                   // the custom rule that decided it (index), -1: board or net class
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

private:
    const Rules& rules_;
    const RuleWorld& world_;
    std::vector<const DruRule*> applied_;
    const DruRule* first_ = nullptr;
    bool layer_dependent_ = false;

    bool applies(const DruRule& r, Constraint c, const RuleItem& a, const RuleItem* b, int layer) const;
    double class_clearance(const RuleItem& it) const;
};

}  // namespace hd
