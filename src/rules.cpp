// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/rules.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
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
        auto it = classes.find(n);
        return it == classes.end() ? std::numeric_limits<int>::max() : it->second.priority;
    };
    std::stable_sort(cls.begin(), cls.end(), [&](const std::string& x, const std::string& y) {
        return std::make_pair(prio(x), x) < std::make_pair(prio(y), y);
    });
    return cls;
}

double Rules::min_microvia_diameter_in(const std::vector<std::string>& names) const {
    if (names.empty()) return default_microvia_diameter.value_or(min_microvia_diameter);
    for (const auto& name : names)
        if (auto it = classes.find(name); it != classes.end() && it->second.microvia_diameter) return *it->second.microvia_diameter;
    // KiCad completes the net's class from Default (NET_SETTINGS::addMissingDefaults). A value
    // that Default doesn't have is copied as -1 there, which no via is smaller than.
    return default_microvia_diameter.value_or(0.0);
}

std::optional<double> Rules::diff_pair_gap_for(const std::string& net) const {
    std::optional<double> g = class_diff_pair_gap_for(net);
    if (g) return std::max(*g, min_clearance);
    return std::nullopt;
}

std::optional<double> Rules::class_diff_pair_gap_for(const std::string& net) const {
    std::vector<std::string> cls = classes_of(net);
    std::optional<double> gap, clr;
    if (cls.empty() || (cls.size() == 1 && cls[0] == "Default")) {
        gap = default_diff_pair_gap;
        clr = clearance;
    } else if (cls.size() == 1) {
        auto it = classes.find(cls[0]);
        if (it == classes.end()) return std::nullopt;
        gap = it->second.diff_pair_gap;
        clr = it->second.clearance;
    }
    if (gap && clr && *gap < *clr) return *gap;
    return std::nullopt;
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

const std::string& Rules::severity(const std::string& type) const {
    static const std::string kError = "error", kWarning = "warning", kIgnore = "ignore";
    auto it = severities.find(type);
    if (it != severities.end()) return it->second;
    // KiCad's defaults (BOARD_DESIGN_SETTINGS) for a type the project doesn't list.
    static const std::set<std::string, std::less<>> kWarnings = {
        "hole_to_hole", "holes_co_located", "padstack",
        "duplicate_footprints", "missing_footprint", "extra_footprint", "net_conflict",
        "footprint_symbol_mismatch", "footprint_symbol_field_mismatch"};
    if (kWarnings.count(type)) return kWarning;
    if (type == "footprint_filters_mismatch" || type == "footprint_type_mismatch") return kIgnore;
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
