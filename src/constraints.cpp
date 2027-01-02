// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/constraints.hpp"
#include "hd/drc.hpp"

#include "rule_program.hpp"

#include <algorithm>
#include <map>
#include <string>

namespace hd {

ConstraintResolver::ConstraintResolver(const Rules& rules, const RuleFile* custom, const RuleWorld& world)
    : rules_(rules), world_(world) {
    // KiCad's fast clearance path skips the tuning rules unless a class
    // narrows the clearance for a pair or an explicit clearance rule exists.
    // Raw netclasses only trigger this when they set both gap and clearance;
    // board nets' effective/composite netclasses inherit defaults in cache_nets().
    if (!rules.profiles.empty()) {
        profile_clearance_ = rules.default_diff_pair_gap && *rules.default_diff_pair_gap < rules.clearance;
        for (const auto& [name, nc] : rules.classes)
            if (nc.diff_pair_gap && nc.clearance && *nc.diff_pair_gap < *nc.clearance) profile_clearance_ = true;
    }
    if (!custom || !custom->errors.empty()) return;  // KiCad rejects a rule file with errors
    first_ = custom->rules.data();
    for (const auto& r : custom->rules) {
        if (!r.applied() || r.only_assertions()) continue;  // assertions: see assertions.hpp
        applied_.push_back(&r);
        for (const auto& k : r.constraints)
            if (k.type == Constraint::Clearance) profile_clearance_ = true;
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
                if (!r.layers.enabled() || (layer >= 0 && !r.layers.names(layer))) break;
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

// KiCad: a rule whose layers don't include the layer under test is skipped, and so is one
// naming no enabled layer at all.
bool ConstraintResolver::on_layer(const DruRule& r, int layer) {
    if (!r.layers.enabled()) return false;
    return layer < 0 || r.layers.names(layer);
}

bool ConstraintResolver::applies(const DruRule& r, Constraint c, const RuleItem& a, const RuleItem* b, int layer) const {
    // KiCad: a rule whose layers don't include the layer under test is skipped, and so is one
    // naming no enabled layer at all.
    if (!r.layers.any) {
        if (layer >= kTechLayer ||
            (layer >= world_.copper_layers() && (c == Constraint::TextHeight || c == Constraint::TextThickness))) {
            if (!r.layers.non_copper) return false;
            if (layer < kTechnicalBase && !r.layers.copper && !world_.enabled_layer_matches(r.layers.source)) return false;
            const auto names = world_.layer_names(layer);
            if (std::none_of(names.begin(), names.end(), [&](auto name) { return kicad_matches(r.layers.source, name); })) return false;
        } else if (!on_layer(r, layer)) return false;
        if (r.layers.copper == 0 && !r.layers.non_copper) return false;
    }
    if (!r.condition) return true;
    return matches(bindings_.get(), &r - first_, *r.condition, world_, a, b, layer, c);
}

std::optional<Resolved> ConstraintResolver::disallowed(const RuleItem& a, std::uint32_t mask, std::uint64_t layers,
                                                       int copper_layers) const {
    // The last matching rule wins, including ignore. A later match can
    // settle the answer even if an earlier rule needs unavailable geometry.
    for (auto p = applied_.rbegin(); p != applied_.rend(); ++p) {
        const DruRule& r = **p;
        if (std::none_of(r.constraints.begin(), r.constraints.end(), [&](const auto& k) {
                return k.type == Constraint::Disallow && (k.disallow & mask);
            })) continue;
        if (!r.layers.enabled()) continue;
        if (!r.layers.any) {
            std::uint64_t mine = layers & ~(kFront | kBack);
            if ((layers & kFront) && copper_layers > 0) mine |= 1u;
            if ((layers & kBack) && copper_layers > 1) mine |= std::uint64_t{1} << (copper_layers - 1);
            if (!((r.layers.copper | r.layers.disabled) & mine)) {
                if (!r.layers.non_copper || (!r.layers.copper && !world_.enabled_layer_matches(r.layers.source))) continue;
                auto matches = [&](int layer) {
                    if (layer < kTechLayer) return false;
                    for (auto name : world_.layer_names(layer))
                        if (kicad_matches(r.layers.source, name)) return true;
                    return false;
                };
                if (!(layers & (kFront | kBack)) && !matches(a.layer) && !matches(a.mask_layer)) continue;
            }
        }
        if (r.condition) {
            // A drawing can have a mask opening absent from the cached copper item.
            const bool match = matches(a.drawing_areas ? nullptr : bindings_.get(), &r - first_, *r.condition, world_, a, nullptr, -1, Constraint::Disallow);
            if (a.unknown_area && *a.unknown_area) return std::nullopt;
            if (!match) continue;
        }
        Resolved res;
        res.rule = static_cast<int>(&r - first_);
        res.severity = r.severity;
        return res;
    }
    return std::nullopt;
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
        const ClassValues values = rules_.class_values_for(name);
        clearance_[i] = values.clearance;
        if (!rules_.profiles.empty() && values.diff_pair_gap) profile_clearance_ = true;
        std::string other;
        if (!diff_pair_partner(name, other)) continue;
        auto it = ids.find(other);
        if (it == ids.end()) continue;
        partner_[i] = it->second;
        pair_gap_[i] = values.diff_pair_gap;
    }
}

double ConstraintResolver::class_clearance(const RuleItem& it) const {
    if (!it.connected) return 0;  // KiCad: only a connected item has a net class
    if (it.net == 0) return rules_.clearance;
    if (it.net > 0 && static_cast<std::size_t>(it.net) < clearance_.size()) return clearance_[static_cast<std::size_t>(it.net)];
    return rules_.class_values_for(std::string(world_.net_name(it.net))).clearance;
}

double ConstraintResolver::class_microvia_diameter(const RuleItem& it) const {
    // A net assigned to Default does have a class, which matters when Default sets no value.
    if (world_.only_default_class(it.net)) return rules_.min_microvia_diameter_in({"Default"});
    return rules_.min_microvia_diameter_in(world_.net_classes(it.net));
}

// DRC_ENGINE::loadImplicitRules adds the profile after the net classes.
// A later valid entry on the same signal layer wins for each constraint.
void ConstraintResolver::apply_profile(Resolved& res, Constraint c, const RuleItem& a, const RuleItem* b) const {
    if (!a.connected || a.layer < 0) return;
    if (c != Constraint::TrackWidth && c != Constraint::DiffPairGap && c != Constraint::Clearance) return;
    if (c == Constraint::Clearance && !profile_clearance_) return;
    const auto* p = rules_.profile_for(world_.net_classes(a.net));
    if (!p || (!p->differential && c != Constraint::TrackWidth)) return;
    if (p->differential && !tuning_pair(world_, a, b, c)) return;
    const auto names = world_.layer_names(a.layer);
    for (const auto& entry : p->layers) {
        if (entry.width <= 0 || (p->differential && entry.gap <= 0)) continue;
        if (std::find(names.begin(), names.end(), entry.signal) == names.end()) continue;
        if (c == Constraint::Clearance) {
            if (entry.gap >= class_clearance(a)) continue;
            res.min = entry.gap;
        } else {
            const bool width = c == Constraint::TrackWidth;
            res.max = width ? entry.width : entry.gap;
            res.min = std::max(*res.max, width ? rules_.min_track_width : rules_.min_clearance);
        }
        res.profile = p;
        res.severity = rules_.severity("tuning_profile_track_geometries");
    }
}

Resolved ConstraintResolver::resolve(Constraint c, const RuleItem& a, const RuleItem* b, int layer) const {
    Resolved res;
    // KiCad skips a disabled check before it marks a pair as reported.
    // A different physical check can still apply on a later layer.
    if ((c == Constraint::PhysicalClearance && rules_.severity(vt::kClearance) == "ignore") ||
        (c == Constraint::PhysicalHoleClearance && rules_.severity(vt::kHoleClearance) == "ignore")) return res;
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
                if (diff_pair_partner(na, pa) && pa == nb) g = rules_.class_values_for(na).diff_pair_gap;
                if (diff_pair_partner(nb, pb) && pb == na)
                    if (auto gb = rules_.class_values_for(nb).diff_pair_gap) g = std::max(g.value_or(0.0), *gb);
                if (g) v = *g;
            }
            res.min = v;
            break;
        }
        case Constraint::HoleClearance: res.min = rules_.hole_clearance; break;
        case Constraint::EdgeClearance: res.min = rules_.edge_clearance; break;
        case Constraint::HoleToHole: res.min = rules_.hole_to_hole; break;
        // A net class specifies the preferred routing gap. Only the board
        // minimum limits the gap until a custom rule sets a different value.
        case Constraint::DiffPairGap: res.min = rules_.min_clearance; break;
        case Constraint::ConnectionWidth: res.min = rules_.min_connection; break;
        case Constraint::SilkClearance: {
            // The edge provider passes UNDEFINED_LAYER. The silk provider
            // passes the target layer. The implicit rule names silk only.
            const auto names = world_.layer_names(layer);
            if ((layer < 0 || (!names.empty() && (names.front() == "F.SilkS" || names.front() == "B.SilkS"))) &&
                world_.enabled_layer_matches("*.SilkS"))
                res.min = rules_.silk_clearance;
            break;
        }
        case Constraint::TextHeight:
        case Constraint::TextThickness: {
            const auto names = world_.layer_names(layer);
            if (!names.empty() && (names.front() == "F.SilkS" || names.front() == "B.SilkS") &&
                world_.enabled_layer_matches("*.SilkS"))
                res.min = c == Constraint::TextHeight ? rules_.min_text_height : rules_.min_text_thickness;
            break;
        }
        case Constraint::TrackWidth: res.min = rules_.min_track_width; break;
        case Constraint::ViaDiameter:
            res.min = a.type == RuleItemType::Via && a.via_type == 3 ? class_microvia_diameter(a) : rules_.min_via_diameter;
            break;
        case Constraint::HoleSize:
            // (A net class's drill sizes are KiCad's preferred values; they don't move the minimum.)
            res.min = a.type == RuleItemType::Via && a.via_type == 3 ? rules_.min_microvia_drill : rules_.min_drill;
            break;
        case Constraint::MinSpokes: res.min = rules_.min_resolved_spokes; break;
        case Constraint::AnnularWidth: res.min = rules_.min_annular; break;
        default: break;
    }
    if (!rules_.profiles.empty()) {
        // KiCad adds Default first, then complete single netclasses, then
        // composite netclasses (including ",Default" when defaults are added).
        // Either member of the pair can match. The last matching rule wins.
        const RuleItem* first = &a;
        const RuleItem* last = b;
        if (last && rules_.effective_netclass_order(world_.net_classes(first->net)) >
                        rules_.effective_netclass_order(world_.net_classes(last->net)))
            std::swap(first, last);
        apply_profile(res, c, *first, last);
        if (last) apply_profile(res, c, *last, first);
    }
    // The custom rules, in file order: each match overrides.
    for (std::size_t i = 0; i < applied_.size(); ++i) {
        const DruRule& r = *applied_[i];
        for (const auto& k : r.constraints) {
            if (k.type != c) continue;
            if (!applies(r, c, a, b, layer)) break;
            // The count provider reads both bounds from the chosen rule.
            if (c == Constraint::ViaCount) res = {};
            if (k.min) res.min = k.min;
            if (k.opt) res.opt = k.opt;
            if (k.max) res.max = k.max;
            res.profile = nullptr;
            res.rule = static_cast<int>(applied_[i] - first_);
            res.severity = r.severity;
            break;
        }
    }
    // Physical constraints have no electrical floor or net class override.
    if ((c == Constraint::PhysicalClearance || c == Constraint::PhysicalHoleClearance) && res.min)
        res.min = std::min(*res.min, 500e6);  // KiCad's MAXIMUM_CLEARANCE
    if (res.rule >= 0) return res;  // a custom rule's value is final
    if (c == Constraint::Clearance) {
        // Local clearances (zones) raise the implicit value; then the board minimum.
        double v = res.min.value_or(0.0);
        v = std::max(v, a.local_clearance);
        if (b) v = std::max(v, b->local_clearance);
        const double required = std::max(v, rules_.min_clearance);
        if (res.profile && required > res.min.value_or(0)) {
            res.profile = nullptr;
            res.severity.clear();
        }
        res.min = required;
    }
    return res;
}

}  // namespace hd
