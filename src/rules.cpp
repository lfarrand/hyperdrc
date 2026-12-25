// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/rules.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "hd/dru.hpp"

namespace hd {

namespace {
constexpr std::size_t kMaxRegexLength = 256;
}  // namespace

double to_nm(double mm) { return std::round(mm * 1e6); }

bool wildcard_match(std::string_view p, std::string_view t) {
    // Iterative matcher with single-star backtracking: linear in practice, no recursion.
    std::size_t pi = 0, ti = 0, star = std::string_view::npos, mark = 0;
    while (ti < t.size()) {
        if (pi < p.size() && (p[pi] == '?' || (p[pi] != '*' && p[pi] == t[ti]))) {
            ++pi;
            ++ti;
        } else if (pi < p.size() && p[pi] == '*') {
            star = pi++;
            mark = ti;
        } else if (star != std::string_view::npos) {
            pi = star + 1;
            ti = ++mark;
        } else {
            return false;
        }
    }
    while (pi < p.size() && p[pi] == '*') ++pi;
    return pi == p.size();
}

void Rules::set_class_clearance(const std::string& name, double c) {
    auto it = classes.find(name);
    if (it == classes.end()) {
        int next = 0;
        for (const auto& [n, cls] : classes) next = std::max(next, cls.priority + 1);
        NetClass nc;
        nc.priority = next;
        it = classes.emplace(name, nc).first;
    }
    it->second.clearance = c;
}

void Rules::add_pattern(const std::string& pattern, const std::string& netclass) {
    NetClassPattern p{pattern, netclass, nullptr};
    // std::regex recurses per character; keep hostile project files from exhausting the stack.
    if (pattern.size() > kMaxRegexLength) {
        patterns.push_back(std::move(p));
        return;
    }
    try {
        // KiCad anchors the regex form; std::regex_match needs the whole name to match anyway.
        p.re = std::make_shared<const std::regex>(pattern, std::regex::ECMAScript);
    } catch (const std::regex_error&) {
        // Not a valid regex: the wildcard form still applies.
    }
    patterns.push_back(std::move(p));
}

std::vector<std::string> Rules::classes_of(const std::string& net) const {
    std::vector<std::string> out;
    auto add = [&](const std::string& c) {
        if (std::find(out.begin(), out.end(), c) == out.end()) out.push_back(c);
    };
    if (net.empty()) return out;
    if (auto it = assignments.find(net); it != assignments.end())
        for (const auto& name : it->second) add(name);
    for (const auto& p : patterns)
        if (wildcard_match(p.pattern, net) || (p.re && net.size() <= kMaxRegexLength && std::regex_match(net, *p.re)))
            add(p.netclass);
    return out;
}

double Rules::class_clearance_for(const std::string& net) const {
    double c = clearance;
    const NetClass* best = nullptr;
    for (const auto& name : classes_of(net)) {
        auto it = classes.find(name);
        if (it == classes.end() || !it->second.clearance) continue;
        if (!best || it->second.priority < best->priority) best = &it->second;
    }
    if (best) c = *best->clearance;
    return c;
}

double Rules::clearance_for(const std::string& net) const { return std::max(class_clearance_for(net), min_clearance); }

std::vector<std::string> Rules::classes_by_priority(const std::string& net) const {
    std::vector<std::string> cls = classes_of(net);
    auto prio = [&](const std::string& n) {
        if (n == "Default") return std::numeric_limits<int>::max();
        auto it = classes.find(n);
        return it == classes.end() ? std::numeric_limits<int>::max() - 1 : it->second.priority;
    };
    std::stable_sort(cls.begin(), cls.end(), [&](const std::string& x, const std::string& y) {
        return std::make_pair(prio(x), x) < std::make_pair(prio(y), y);
    });
    return cls;
}

std::pair<int, std::string> Rules::effective_netclass_order(const std::vector<std::string>& ordered_classes) const {
    if (ordered_classes.empty() || (ordered_classes.size() == 1 && ordered_classes[0] == "Default"))
        return {0, "Default"};
    constexpr std::uint16_t kNumeric = NetClass::kAllDefaultFields;
    constexpr std::uint16_t kProfile = static_cast<std::uint16_t>(1u << 10);
    const std::uint16_t needed = tuning_by_class.count("Default") ? static_cast<std::uint16_t>(kNumeric | kProfile) : kNumeric;
    std::uint16_t have = 0;
    bool has_default = false;
    for (const auto& name : ordered_classes) {
        if (name == "Default") {
            have |= needed;
            has_default = true;
            continue;
        }
        auto it = classes.find(name);
        if (it != classes.end()) {
            have |= it->second.defined_fields;
            if (it->second.clearance) have |= static_cast<std::uint16_t>(1u << 0);
            if (it->second.diff_pair_gap) have |= static_cast<std::uint16_t>(1u << 7);
        }
        if (tuning_by_class.count(name)) have |= kProfile;
    }
    const bool added_default = (have & needed) != needed;
    if (ordered_classes.size() == 1 && !added_default) return {1, ordered_classes[0]};
    std::string joined;
    for (std::size_t i = 0; i < ordered_classes.size(); ++i) {
        if (i) joined += ',';
        joined += ordered_classes[i];
    }
    if (added_default && !has_default) joined += ",Default";
    return {2, std::move(joined)};
}

std::optional<double> Rules::diff_pair_gap_for(const std::string& net) const {
    std::optional<double> g = class_diff_pair_gap_for(net);
    if (g) return std::max(*g, min_clearance);
    return std::nullopt;
}

std::optional<double> Rules::class_diff_pair_gap_for(const std::string& net) const {
    std::optional<double> gap;
    double clr = clearance;
    bool have_clr = false;
    for (const auto& name : classes_by_priority(net)) {
        auto it = classes.find(name);
        if (it == classes.end()) continue;
        if (!have_clr && it->second.clearance) {
            clr = *it->second.clearance;
            have_clr = true;
        }
        if (!gap && it->second.diff_pair_gap) gap = it->second.diff_pair_gap;
    }
    if (!gap) gap = default_diff_pair_gap;
    if (gap && *gap < clr) return *gap;
    return std::nullopt;
}

bool Rules::has_diff_pair_gap_rule(const std::string& net) const {
    // KiCad creates a named netclass diff-pair rule iff effectiveNetclass->HasDiffPairGap().
    // Any non-Default constituent sets m_diffPairGap via NET_SETTINGS::addMissingDefaults;
    // Default alone has it unless the project's Default class omitted diff_pair_gap.
    for (const auto& name : classes_of(net))
        if (name != "Default" && classes.count(name)) return true;
    return default_has_diff_pair_gap;
}

bool diff_pair_partner(std::string_view net, std::string& partner) {
    std::size_t i = net.size();
    while (i > 0 && ((net[i - 1] >= '0' && net[i - 1] <= '9') || net[i - 1] == '_')) --i;
    if (i == 0) return false;
    char c = net[i - 1], other;
    switch (c) {
        case '+': other = '-'; break;
        case '-': other = '+'; break;
        case 'P': other = 'N'; break;
        case 'N': other = 'P'; break;
        default: return false;
    }
    partner = std::string(net.substr(0, i - 1)) + other + std::string(net.substr(i));
    return true;
}

const TuningProfile* Rules::profile_for(const std::vector<std::string>& ordered_classes, bool delay) const {
    auto chosen = tuning_by_class.end();
    for (const auto& name : ordered_classes) {
        chosen = tuning_by_class.find(name);
        if (chosen != tuning_by_class.end()) break;
    }
    if (chosen == tuning_by_class.end()) chosen = tuning_by_class.find("Default");
    if (chosen == tuning_by_class.end()) return nullptr;
    const TuningProfile* found = nullptr;
    for (const auto& p : profiles) {
        if (p.name != chosen->second) continue;
        found = &p;
        if (!delay) break;
    }
    return found;
}

const std::string& Rules::severity(const std::string& type) const {
    static const std::string kError = "error", kWarning = "warning";
    auto it = severities.find(type);
    if (it != severities.end()) return it->second;
    // KiCad's defaults (BOARD_DESIGN_SETTINGS) for a type the project doesn't list.
    if (type == "tuning_profile_track_geometries") {
        static const std::string ignore = "ignore";
        return ignore;
    }
    if (type == "missing_tuning_profile") return kWarning;
    if (type == "hole_to_hole" || type == "holes_co_located" || type == "track_dangling" || type == "via_dangling" ||
        type == "isolated_copper") return kWarning;
    return kError;
}

double Rules::max_distance() const {
    double m = std::max({clearance, min_clearance, hole_to_hole, hole_clearance, edge_clearance});
    for (const auto& [k, v] : classes)
        if (v.clearance) m = std::max(m, *v.clearance);
    if (custom && custom->errors.empty())
        for (const auto& r : custom->rules)
            if (r.applied())
                for (const auto& c : r.constraints)
                    if (c.min && (c.type == Constraint::Clearance || c.type == Constraint::HoleClearance ||
                                  c.type == Constraint::EdgeClearance || c.type == Constraint::HoleToHole))
                        m = std::max(m, *c.min);
    return m;
}

bool Rules::hole_to_hole_tested() const {
    if (hole_to_hole > 0) return true;
    if (custom && custom->errors.empty())
        for (const auto& r : custom->rules)
            for (const auto& c : r.constraints)
                if (c.type == Constraint::HoleToHole && c.min && *c.min > 0) return true;
    return false;
}

}  // namespace hd
