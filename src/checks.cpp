// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/checks.hpp"

#include <stdexcept>
#include <string>

#include "hd/drc.hpp"
#include "hd/dru.hpp"

namespace hd {

const std::vector<Check>& all_checks() {
    using namespace reads;
    // Alphabetical, one row for each type (tests/test_checks.cpp). tools/bench.py has the same
    // types in TYPES (tests/python/test_tools.py).
    static const std::vector<Check> table = {
        {vt::kAnnular, kNetItems},
        {vt::kClearance, kNetItems | kZoneFills | kCopperGraphics},
        {vt::kEdgeClearance, kNetItems | kZoneFills | kOutline | kCopperGraphics},
        {vt::kCreepage, kNetItems | kZoneFills | kOutline | kCopperGraphics},
        {vt::kDrill, kNetItems},
        // Not reported for a pair that has a copper finding: it needs what clearance needs.
        {vt::kHoleClearance, kNetItems | kZoneFills | kCopperGraphics},
        {vt::kHoleToHole, kNetItems},
        {vt::kHolesColocated, kNetItems},
        // A footprint is in a keepout by its courtyard, a zone by its fill.
        {vt::kNotAllowed, kNetItems | kZoneFills | kCourtyards},
        {vt::kMicroviaDrill, kNetItems},
        {vt::kShorting, kNetItems | kCopperGraphics},
        {vt::kTrackAngle, kNetItems},
        {vt::kTrackSegmentLength, kNetItems},
        {vt::kTrackWidth, kNetItems},
        {vt::kTracksCrossing, kNetItems},
        {vt::kViaDiameter, kNetItems},
    };
    return table;
}

namespace {
// The row of a type, or the number of rows when there is none.
std::size_t row_of(std::string_view type) {
    const auto& t = all_checks();
    std::size_t i = 0;
    while (i < t.size() && type != t[i].type) ++i;
    return i;
}
}  // namespace

CheckSet CheckSet::all() {
    CheckSet s;
    if (all_checks().size() > kMax) throw std::logic_error("CheckSet::kMax is too small for the table of checks");
    for (std::size_t i = 0; i < all_checks().size(); ++i) s.bits_.set(i);
    return s;
}

bool CheckSet::set(std::string_view type, bool on) {
    const std::size_t i = row_of(type);
    if (i == all_checks().size()) return false;
    bits_.set(i, on);
    return true;
}

bool CheckSet::has(std::string_view type) const {
    const std::size_t i = row_of(type);
    return i < all_checks().size() && bits_.test(i);
}

bool CheckSet::any(std::initializer_list<std::string_view> types) const {
    for (std::string_view t : types)
        if (has(t)) return true;
    return false;
}

Reads CheckSet::reads() const {
    Reads r = 0;
    for (std::size_t i = 0; i < all_checks().size(); ++i)
        if (bits_.test(i)) r |= all_checks()[i].reads;
    return r;
}

std::vector<const char*> CheckSet::types(bool selected) const {
    std::vector<const char*> out;
    for (std::size_t i = 0; i < all_checks().size(); ++i)
        if (bits_.test(i) == selected) out.push_back(all_checks()[i].type);
    return out;
}

Reads rule_reads(const RuleFile& f) {
    Reads r = 0;
    for (const auto& rule : f.rules)
        if (rule.condition)
            for (const auto& call : rule.condition->area_calls)
                if (call.first >= AreaFn::IntersectsCourtyard) r |= reads::kCourtyards;
    return r;
}

}  // namespace hd
