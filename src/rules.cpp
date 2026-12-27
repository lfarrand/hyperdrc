// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/rules.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>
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
        constexpr int kMax = std::numeric_limits<int>::max();
        int next = 0;
        for (const auto& [n, cls] : classes)
            next = std::max(next, cls.priority < kMax ? cls.priority + 1 : kMax);
        NetClass nc;
        nc.priority = next;
        it = classes.emplace(name, nc).first;
    }
    it->second.clearance = c;
    it->second.parameters |= 1u;  // kNetClassParameters[0]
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

ClassValues Rules::class_values_for(const std::string& net) const {
    // The class that comes first in classes_by_priority of those that set a value: by priority,
    // then name (NET_SETTINGS::makeEffectiveNetclass).
    auto first = classes.end(), first_gap = classes.end();
    const auto before = [&](auto x, auto y) {
        return y == classes.end() || std::tie(x->second.priority, x->first) < std::tie(y->second.priority, y->first);
    };
    for (const auto& name : classes_of(net)) {
        auto it = classes.find(name);
        if (it == classes.end()) continue;
        if (it->second.clearance && before(it, first)) first = it;
        if (it->second.diff_pair_gap && before(it, first_gap)) first_gap = it;
    }
    ClassValues v;
    v.clearance = first != classes.end() ? *first->second.clearance : clearance;
    const std::optional<double> gap = first_gap != classes.end() ? first_gap->second.diff_pair_gap : default_diff_pair_gap;
    if (gap && *gap < v.clearance) v.diff_pair_gap = gap;
    return v;
}

ClassValues Rules::values_for(const std::string& net) const {
    ClassValues v = class_values_for(net);
    v.clearance = std::max(v.clearance, min_clearance);
    if (v.diff_pair_gap) v.diff_pair_gap = std::max(*v.diff_pair_gap, min_clearance);
    return v;
}

std::vector<std::string> Rules::classes_by_priority(const std::string& net) const {
    constexpr int kLast = std::numeric_limits<int>::max();
    std::vector<std::string> cls = classes_of(net);
    auto prio = [&](const std::string& n) {
        if (n == "Default") return kLast;
        auto it = classes.find(n);
        return it == classes.end() ? kLast - 1 : it->second.priority;  // not defined: just before Default
    };
    std::stable_sort(cls.begin(), cls.end(), [&](const std::string& x, const std::string& y) {
        return std::make_pair(prio(x), x) < std::make_pair(prio(y), y);
    });
    if (cls.empty() || std::find(cls.begin(), cls.end(), "Default") != cls.end()) return cls;
    unsigned missing = kTuningProfileBit - 1;
    if (default_tuning_profile) missing |= kTuningProfileBit;
    for (const std::string& n : cls)
        if (auto it = classes.find(n); it != classes.end()) missing &= ~it->second.parameters;
    if (missing) cls.emplace_back("Default");
    return cls;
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
    static const std::string kError = "error", kWarning = "warning";
    auto it = severities.find(type);
    if (it != severities.end()) return it->second;
    // KiCad's defaults (BOARD_DESIGN_SETTINGS) for a type the project doesn't list.
    if (type == "hole_to_hole" || type == "holes_co_located") return kWarning;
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

Rules Rules::kicad_defaults() {
    // KiCad 10.0.9 BOARD_DESIGN_SETTINGS constructor defaults (include/board_design_settings.h,
    // pcbnew/board_design_settings.cpp).
    Rules r;
    r.min_track_width = 200000;        // DEFAULT_TRACKMINWIDTH (0.2 mm)
    r.min_via_diameter = 500000;       // DEFAULT_VIASMINSIZE (0.5 mm)
    r.min_drill = 300000;              // DEFAULT_MINTHROUGHDRILL (0.3 mm)
    r.min_annular = 100000;            // (DEFAULT_VIASMINSIZE - DEFAULT_MINTHROUGHDRILL) / 2 (0.1 mm)
    r.min_microvia_diameter = 200000;  // DEFAULT_MICROVIASMINSIZE (0.2 mm)
    r.min_microvia_drill = 100000;     // DEFAULT_MICROVIASMINDRILL (0.1 mm)
    return r;
}

}  // namespace hd
