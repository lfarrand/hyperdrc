// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/constraints.hpp"

#include <algorithm>

namespace hd {

ConstraintResolver::ConstraintResolver(const Rules& rules, const RuleFile* custom, const RuleWorld& world)
    : rules_(rules), world_(world) {
    if (!custom || !custom->errors.empty()) return;  // KiCad rejects a rule file with errors
    first_ = custom->rules.data();
    for (const auto& r : custom->rules) {
        if (!r.applied()) continue;
        applied_.push_back(&r);
        if (!r.layers.any) layer_dependent_ = true;
        if (r.condition && r.condition->uses_layer) layer_dependent_ = true;
    }
}

bool ConstraintResolver::has_custom(Constraint c) const {
    for (const DruRule* r : applied_)
        for (const auto& k : r->constraints)
            if (k.type == c) return true;
    return false;
}

double ConstraintResolver::max_distance() const {
    double m = 0;
    for (const DruRule* r : applied_)
        for (const auto& k : r->constraints)
            if ((k.type == Constraint::Clearance || k.type == Constraint::HoleClearance || k.type == Constraint::EdgeClearance ||
                 k.type == Constraint::HoleToHole) &&
                k.min)
                m = std::max(m, *k.min);
    return m;
}

bool ConstraintResolver::applies(const DruRule& r, Constraint c, const RuleItem& a, const RuleItem* b, int layer) const {
    // KiCad: a rule whose layers don't include the layer under test is skipped, and so is one
    // naming no enabled layer at all.
    if (!r.layers.any) {
        if (layer >= 0 && !(layer < 64 && (r.layers.copper >> layer & 1u))) return false;
        if (r.layers.copper == 0 && !r.layers.non_copper) return false;
    }
    if (!r.condition) return true;
    return evaluate(*r.condition, world_, a, b, layer, c);
}

double ConstraintResolver::class_clearance(const RuleItem& it) const {
    if (!it.connected || it.net == 0) return rules_.clearance;
    return rules_.class_clearance_for(std::string(world_.net_name(it.net)));
}

Resolved ConstraintResolver::resolve(Constraint c, const RuleItem& a, const RuleItem* b, int layer) const {
    Resolved res;
    // The implicit rules.
    switch (c) {
        case Constraint::Clearance: {
            double v = class_clearance(a);
            if (b) v = std::max(v, class_clearance(*b));
            // A class's narrower diff pair gap replaces its clearance between partners.
            if (b && a.connected && b->connected && a.net && b->net) {
                std::string pa, pb;
                const std::string na(world_.net_name(a.net)), nb(world_.net_name(b->net));
                std::optional<double> g;
                if (diff_pair_partner(na, pa) && pa == nb) g = rules_.class_diff_pair_gap_for(na);
                if (diff_pair_partner(nb, pb) && pb == na)
                    if (auto gb = rules_.class_diff_pair_gap_for(nb)) g = std::max(g.value_or(0.0), *gb);
                if (g) v = *g;
            }
            res.min = v;
            break;
        }
        case Constraint::HoleClearance: res.min = rules_.hole_clearance; break;
        case Constraint::EdgeClearance: res.min = rules_.edge_clearance; break;
        case Constraint::HoleToHole: res.min = rules_.hole_to_hole; break;
        case Constraint::TrackWidth: res.min = rules_.min_track_width; break;
        case Constraint::ViaDiameter:
            res.min = a.type == RuleItemType::Via && a.via_type == 3 ? rules_.min_microvia_diameter : rules_.min_via_diameter;
            break;
        case Constraint::HoleSize:
            res.min = a.type == RuleItemType::Via && a.via_type == 3 ? rules_.min_microvia_drill : rules_.min_drill;
            break;
        case Constraint::AnnularWidth: res.min = rules_.min_annular; break;
        default: break;
    }
    // The custom rules, in file order: each match overrides.
    for (std::size_t i = 0; i < applied_.size(); ++i) {
        const DruRule& r = *applied_[i];
        for (const auto& k : r.constraints) {
            if (k.type != c) continue;
            if (!applies(r, c, a, b, layer)) break;
            if (k.min) res.min = k.min;
            if (k.max) res.max = k.max;
            res.rule = static_cast<int>(applied_[i] - first_);
            res.severity = r.severity;
            break;
        }
    }
    if (res.rule >= 0) return res;  // a custom rule's value is final
    if (c == Constraint::Clearance) {
        // Local clearances (zones) raise the implicit value; then the board minimum.
        double v = res.min.value_or(0.0);
        v = std::max(v, a.local_clearance);
        if (b) v = std::max(v, b->local_clearance);
        res.min = std::max(v, rules_.min_clearance);
    }
    return res;
}

}  // namespace hd
