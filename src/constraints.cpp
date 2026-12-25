// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/constraints.hpp"

#include "rule_program.hpp"

#include <algorithm>
#include <map>
#include <string>

namespace hd {

ConstraintResolver::ConstraintResolver(const Rules& rules, const RuleFile* custom, const RuleWorld& world)
    : rules_(rules), world_(world) {
    if (!custom || !custom->errors.empty()) return;  // KiCad rejects a rule file with errors
    first_ = custom->rules.data();
    for (const auto& r : custom->rules) {
        if (!r.applied()) continue;
        applied_.push_back(&r);
        if (!r.layers.any) layer_dependent_ = true;
        // (Area functions answer per layer too: the checker sees to that, per item.)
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

double ConstraintResolver::worst(Constraint c) const {
    double m = 0;
    for (const DruRule* r : applied_)
        for (const auto& k : r->constraints)
            if (k.type == c && k.min) m = std::max(m, *k.min);
    return m;
}

bool ConstraintResolver::has_conditional(Constraint c) const {
    for (const DruRule* r : applied_)
        for (const auto& k : r->constraints)
            if (k.type == c && r->condition) return true;
    return false;
}

bool ConstraintResolver::has_layered(Constraint c) const {
    for (const DruRule* r : applied_)
        for (const auto& k : r->constraints)
            if (k.type == c && !r->layers.any) return true;
    return false;
}

double ConstraintResolver::bound(Constraint c, int na, int nb, int layer) const {
    RuleItem a, b;
    a.type = b.type = RuleItemType::Track;
    a.connected = b.connected = true;
    a.net = na;
    b.net = nb;
    a.layer = b.layer = layer;
    if (layer >= 0 && layer < 64) a.layers = b.layers = std::uint64_t{1} << layer;
    // The last rule that matches decides: walking back from the end, every rule that might
    // match counts, until one that surely does.
    double m = 0;
    for (std::size_t i = applied_.size(); i-- > 0;) {
        const DruRule& r = *applied_[i];
        for (const auto& k : r.constraints) {
            if (k.type != c) continue;
            bool sure = false;
            if (r.condition && r.condition->per_item) {
                // Might match: only the layers can rule it out.
                if (!r.layers.any) {
                    if (layer >= 0 && !(layer < 64 && (r.layers.copper >> layer & 1u))) break;
                    if (r.layers.copper == 0 && !r.layers.non_copper) break;
                }
            } else {
                if (!applies(r, c, a, &b, layer)) break;
                sure = true;
            }
            // A constraint without a minimum (only a maximum) leaves the minimum of the rules
            // before it standing, as resolve() does: keep looking.
            if (k.min) {
                m = std::max(m, *k.min);
                if (sure) return m;
            }
            break;
        }
    }
    return m;
}

std::vector<ConstraintResolver::Reach> ConstraintResolver::reaches(Constraint c, const std::vector<RuleItem>& items,
                                                                   double above) const {
    // The copper layers a pair can be tested on: the enabled ones, and any other that an item is
    // on (the index of a disabled layer is after the enabled ones).
    const int enabled = world_.copper_layers();
    std::uint64_t copper = enabled >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << enabled) - 1;
    for (const RuleItem& it : items) copper |= it.layers;
    std::vector<Reach> out;
    for (const DruRule* r : applied_) {
        // As in resolve(), a rule's first constraint of the type is the one that counts.
        const auto k = std::find_if(r->constraints.begin(), r->constraints.end(), [&](const RuleConstraint& x) { return x.type == c; });
        if (k == r->constraints.end() || !k->min || !(*k->min > above)) continue;
        // The layers it can be tested on (-1: none in particular). The answer changes with them
        // only for L.Layer and the area functions; else one of them stands for all.
        std::vector<int> layers;
        const bool varies = r->condition && (r->condition->uses_test_layer || r->condition->geometry);
        for (int l = -1; l < 64 && (varies || layers.empty()); ++l)
            if ((l < 0 || (copper >> l & 1u)) && on_layer(*r, l)) layers.push_back(l);
        if (layers.empty()) continue;
        Reach reach;
        reach.distance = *k->min;
        for (int side = 0; side < 2; ++side) {
            auto& mask = reach.side[side];
            mask.assign(items.size(), r->condition ? 0 : 1);
            if (!r->condition) continue;
            for (std::size_t i = 0; i < items.size(); ++i)
                mask[i] = std::any_of(layers.begin(), layers.end(), [&](int l) {
                    return possible(bindings_.get(), r - first_, *r->condition, world_, items[i], side, l, c);
                });
        }
        out.push_back(std::move(reach));
    }
    return out;
}

Resolved ConstraintResolver::bound_resolved(Constraint c, int na, int nb, int layer) const {
    RuleItem a, b;
    a.type = b.type = RuleItemType::Track;
    a.connected = b.connected = true;
    a.net = na;
    b.net = nb;
    a.layer = b.layer = layer;
    if (layer >= 0 && layer < 64) a.layers = b.layers = std::uint64_t{1} << layer;
    Resolved best;
    double m = 0;
    bool any_per_item = false;
    for (std::size_t i = applied_.size(); i-- > 0;) {
        const DruRule& r = *applied_[i];
        for (const auto& k : r.constraints) {
            if (k.type != c) continue;
            bool sure = false;
            if (r.condition && r.condition->per_item) {
                if (!on_layer(r, layer)) break;
                any_per_item = true;
            } else {
                if (!applies(r, c, a, &b, layer)) break;
                sure = true;
            }
            if (k.min) {
                if (r.severity != "ignore" && *k.min > m) {
                    m = *k.min;
                    best.min = m;
                    best.rule = static_cast<int>(applied_[i] - first_);
                    best.severity = r.severity;
                }
                if (sure) return any_per_item ? best : resolve(c, a, &b, layer);
            }
            break;
        }
    }
    return any_per_item ? best : resolve(c, a, &b, layer);
}

// KiCad: a rule whose layers don't include the layer under test is skipped, and so is one
// naming no enabled layer at all.
bool ConstraintResolver::on_layer(const DruRule& r, int layer) {
    if (r.layers.any) return true;
    if (layer >= 0 && !(layer < 64 && (r.layers.copper >> layer & 1u))) return false;
    return r.layers.copper != 0 || r.layers.non_copper;
}

bool ConstraintResolver::applies(const DruRule& r, Constraint c, const RuleItem& a, const RuleItem* b, int layer) const {
    if (!on_layer(r, layer)) return false;
    if (!r.condition) return true;
    return matches(bindings_.get(), &r - first_, *r.condition, world_, a, b, layer, c);
}

std::optional<Resolved> ConstraintResolver::disallowed(const RuleItem& a, std::uint32_t mask, std::uint64_t layers,
                                                       int copper_layers) const {
    std::optional<Resolved> out;
    const std::uint64_t front = copper_layers > 0 ? 1u : 0u;
    const std::uint64_t back = copper_layers > 1 ? std::uint64_t{1} << (copper_layers - 1) : 0u;
    for (const DruRule* r : applied_)
        for (const auto& k : r->constraints) {
            if (k.type != Constraint::Disallow || !(k.disallow & mask)) continue;
            if (!r->layers.any) {
                // KiCad: the rule's layers must meet the item's; a footprint with a courtyard
                // is on that side's layers as well.
                std::uint64_t mine = layers & ~(kFront | kBack);
                if (layers & kFront) mine |= front;
                if (layers & kBack) mine |= back;
                if (!(r->layers.copper & mine) && !(r->layers.non_copper && (layers & (kFront | kBack)))) break;
            }
            if (r->condition && !matches(bindings_.get(), r - first_, *r->condition, world_, a, nullptr, -1, Constraint::Disallow)) break;
            Resolved res;
            res.rule = static_cast<int>(r - first_);
            res.severity = r->severity;
            out = res;
            break;
        }
    return out;
}

void ConstraintResolver::cache_items(std::vector<RuleItem>& items) {
    if (applied_.empty()) return;
    for (std::size_t i = 0; i < items.size(); ++i) items[i].cache_index = static_cast<int>(i);
    bindings_ = bind_rules(world_, applied_, first_, items, clearance_.size());
}

void ConstraintResolver::cache_nets(int count) {
    const std::size_t n = static_cast<std::size_t>(std::max(count, 1));
    clearance_.assign(n, -1);
    partner_.assign(n, -1);
    pair_gap_.assign(n, std::nullopt);
    std::map<std::string, int, std::less<>> ids;
    for (std::size_t i = 1; i < n; ++i) ids.emplace(std::string(world_.net_name(static_cast<int>(i))), static_cast<int>(i));
    for (std::size_t i = 1; i < n; ++i) {
        const std::string name(world_.net_name(static_cast<int>(i)));
        clearance_[i] = rules_.class_clearance_for(name);
        std::string other;
        if (!diff_pair_partner(name, other)) continue;
        auto it = ids.find(other);
        if (it == ids.end()) continue;
        partner_[i] = it->second;
        pair_gap_[i] = rules_.class_diff_pair_gap_for(name);
    }
}

double ConstraintResolver::class_clearance(const RuleItem& it) const {
    if (!it.connected || it.net == 0) return rules_.clearance;
    if (it.net > 0 && static_cast<std::size_t>(it.net) < clearance_.size()) return clearance_[static_cast<std::size_t>(it.net)];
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
            const auto cached = [&](int net) { return net > 0 && static_cast<std::size_t>(net) < partner_.size(); };
            if (b && a.connected && b->connected && a.net && b->net && cached(a.net) && cached(b->net)) {
                std::optional<double> g;
                if (partner_[static_cast<std::size_t>(a.net)] == b->net) g = pair_gap_[static_cast<std::size_t>(a.net)];
                if (partner_[static_cast<std::size_t>(b->net)] == a.net)
                    if (auto gb = pair_gap_[static_cast<std::size_t>(b->net)]) g = std::max(g.value_or(0.0), *gb);
                if (g) v = *g;
            } else if (b && a.connected && b->connected && a.net && b->net) {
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
