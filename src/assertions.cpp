// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "assertions.hpp"

#include "hd/drc.hpp"

namespace hd {

std::vector<AssertionRule> assertion_rules(const Rules& rules, bool include_ignored) {
    std::vector<AssertionRule> out;
    if (!rules.custom || !rules.custom->errors.empty() || rules.severity(vt::kAssertion) == "ignore") return out;
    const auto& all = rules.custom->rules;
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (!all[i].applied() || (!include_ignored && all[i].severity == "ignore")) continue;
        for (const auto& k : all[i].constraints)
            if (k.test) out.push_back({static_cast<int>(i), &all[i], &*k.test});
    }
    return out;
}

Asserted check_assertion(const AssertionRule& r, const RuleWorld& w, const RuleItem& item, int layer) {
    const Tri selected = r.rule->condition ? holds(*r.rule->condition, w, item, layer, Constraint::Assertion) : Tri::True;
    if (selected == Tri::False) return Asserted::Pass;
    const Tri ok = holds(*r.test, w, item, layer, Constraint::Assertion);
    if (ok == Tri::True) return Asserted::Pass;
    return selected == Tri::True && ok == Tri::False ? Asserted::Fail : Asserted::Unknown;
}

std::vector<RuleItem> unread_items(const Board& b) {
    // The items that KiCad's forEachGeometryItem() visits and HyperDRC does not read, by the name
    // that A.Type gives. Text boxes and table cells are shapes in KiCad, so they have a net (none).
    static const struct {
        const char* name;
        bool connected;
    } kKinds[] = {{"Text", false}, {"Text Box", true}, {"Table", false}, {"Table Cell", true}, {"Dimension", false},
                  {"Leader", false}, {"Target", false}, {"Barcode", false}, {"Graphic", true}};
    std::vector<RuleItem> out;
    for (const auto& kind : kKinds) {
        const bool graphic = std::string_view(kind.name) == "Graphic";
        RuleItem it;
        it.type = graphic ? RuleItemType::Graphic : RuleItemType::Other;
        it.type_name = kind.name;
        it.connected = kind.connected;
        it.unknown = unknown::kWidth | unknown::kFootprint | unknown::kCourtyards | unknown::kEnclosed;
        for (int l = 0; l < static_cast<int>(b.tech_layers.size()); ++l) {
            if (graphic && l == b.edge_layer) continue;  // the board outline is read
            it.layer = kTechLayer + l;
            out.push_back(it);
        }
        if (graphic && b.unread_copper == 0) continue;
        if (graphic) it.unknown |= unknown::kNet;  // a graphic on copper can have a net
        for (int l = 0; l < static_cast<int>(b.copper_layers.size()) && l < 64; ++l) {
            it.layer = l;
            it.layers = std::uint64_t{1} << l;
            out.push_back(it);
        }
    }
    return out;
}

std::string partial_reason(const std::vector<std::string>& kinds, bool skipped_items) {
    std::string s;
    if (!kinds.empty()) {
        s = "the assertion can fail on items that HyperDRC doesn't read, or reads only in part (";
        for (std::size_t i = 0; i < kinds.size(); ++i) s += (i ? ", " : "") + kinds[i];
        s += ")";
    }
    if (skipped_items) s += std::string(s.empty() ? "" : "; ") + "some items of the board were skipped (see the notes)";
    return s;
}

}  // namespace hd
