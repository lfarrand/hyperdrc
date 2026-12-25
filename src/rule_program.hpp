// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include "hd/dru.hpp"

namespace hd {

// A rule file can serve more than one board. Only the resolver owns board data.
struct RuleBindings;
std::shared_ptr<RuleBindings> bind_rules(const RuleWorld& world, const std::vector<const DruRule*>& rules,
                                         const DruRule* first, const std::vector<RuleItem>& items, std::size_t nets);
bool matches(const RuleBindings* bindings, std::size_t index, const Condition& condition, const RuleWorld& world,
             const RuleItem& a, const RuleItem* b, int layer, Constraint constraint);
bool possible(const RuleBindings* bindings, std::size_t index, const Condition& condition, const RuleWorld& world,
              const RuleItem& item, int side, int layer, Constraint constraint);

}  // namespace hd
