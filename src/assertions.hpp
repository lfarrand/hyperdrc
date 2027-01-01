// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Assertion rules (DRC_TEST_PROVIDER_MISC::testAssertions and DRC_ENGINE::ProcessAssertions):
// every item that a rule's condition selects must make the rule's expression true. As in KiCad,
// each rule stands alone (no rule overrides another), the rule's (layer ...) does not limit it,
// and L.Layer is the item's own layer.
//
// KiCad asks this of every item on the board, including text, dimensions and graphics.
// unread_items() represents items without full assertion data. A rule that can fail on one is
// not fully checked, and the caller must say so.

#include <string>
#include <vector>

#include "hd/board.hpp"
#include "hd/dru.hpp"
#include "hd/rules.hpp"

namespace hd {

struct AssertionRule {
    int index = 0;  // into RuleFile::rules
    const DruRule* rule = nullptr;
    const Condition* test = nullptr;
};

// The assertions to check: none when the board ignores the violation type, and none of a rule
// that isn't applied or has the severity ignore.
// Cache replay includes ignored rules. KiCad evaluates them before filtering findings.
std::vector<AssertionRule> assertion_rules(const Rules& rules, bool include_ignored = false);

enum class Asserted { Pass, Fail, Unknown };
// `layer` is the item's own layer, for L.Layer and the area functions.
Asserted check_assertion(const AssertionRule& r, const RuleWorld& w, const RuleItem& item, int layer);

// One item for each kind that HyperDRC does not read, on each layer where the board can have it.
std::vector<RuleItem> unread_items(const Board& b);

// Why a rule is not fully checked, from the kinds of item it can't be answered for.
std::string partial_reason(const std::vector<std::string>& kinds, bool skipped_items);

}  // namespace hd
