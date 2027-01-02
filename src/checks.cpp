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
        {vt::kAssertion, kAll},
        {vt::kClearance, kNetItems | kZoneFills | kText},
        {vt::kConnectionWidth, kNetItems | kZoneFills | kText},
        {vt::kEdgeClearance, kNetItems | kZoneFills | kOutline | kText},
        {vt::kCopperSliver, kNetItems | kZoneFills | kText},
        {vt::kCourtyardsOverlap, kNetItems | kCourtyards},
        {vt::kCreepage, kNetItems | kZoneFills | kOutline | kText},
        {vt::kDiffPairGap, kNetItems | kZoneFills | kText},
        {vt::kDiffPairUncoupled, kNetItems | kZoneFills | kText},
        {vt::kDrill, kNetItems},
        {vt::kDuplicateFootprints, kNetItems},
        {vt::kExtraFootprint, kNetItems},
        {vt::kFootprint, kNetItems},
        {vt::kFiltersMismatch, kNetItems},
        {vt::kFieldMismatch, kNetItems},
        {vt::kSymbolMismatch, kNetItems},
        {vt::kFootprintTypeMismatch, kNetItems},
        {vt::kGenericError, kNetItems | kText},
        {vt::kGenericWarning, kNetItems | kText},
        // Not reported for a pair that has a copper finding: it needs what clearance needs.
        {vt::kHoleClearance, kNetItems | kZoneFills | kText},
        {vt::kHoleToHole, kNetItems},
        {vt::kHolesColocated, kNetItems},
        {vt::kInvalidOutline, kAll},
        {vt::kIsolated, kNetItems | kZoneFills | kText},
        {vt::kDisabledLayer, kNetItems | kText},
        // A footprint is in a keepout by its courtyard, a zone by its fill.
        // A zone can reuse earlier edge, thermal and creepage rule queries.
        {vt::kNotAllowed, kNetItems | kZoneFills | kCourtyards | kOutline | kText},
        {vt::kLength, kNetItems | kText},
        {vt::kMalformedCourtyard, kNetItems | kCourtyards},
        {vt::kMicroviaDrill, kNetItems},
        {vt::kMirroredFront, kNetItems | kText},
        {vt::kMissingCourtyard, kNetItems | kCourtyards},
        {vt::kMissingFootprint, kNetItems},
        {vt::kMissingProfile, kNetItems},
        {vt::kNetConflict, kNetItems},
        {vt::kNonmirroredBack, kNetItems | kText},
        {vt::kNpthInCourtyard, kNetItems | kCourtyards},
        {vt::kPadstack, kNetItems},
        {vt::kPadstackInvalid, kNetItems},
        {vt::kPthInCourtyard, kNetItems | kCourtyards},
        // A footprint zone fill can join pads in different net-tie groups.
        {vt::kShorting, kNetItems | kText},
        {vt::kSilkEdge, kAll},
        {vt::kSilkMask, kAll},
        {vt::kSilkOverlap, kAll},
        {vt::kSkew, kNetItems | kText},
        {vt::kMaskBridge, kAll},
        {vt::kStarved, kNetItems | kText},
        {vt::kTextHeight, kNetItems | kText},
        {vt::kTextOnEdge, kNetItems | kOutline | kText},
        {vt::kTextThickness, kNetItems | kText},
        {vt::kPadWithoutHole, kNetItems},
        {vt::kViaCount, kNetItems | kZoneFills | kText},
        {vt::kTrackAngle, kNetItems},
        {vt::kTrackDangling, kNetItems | kZoneFills | kText},
        {vt::kViaCentre, kNetItems},
        {vt::kPostMachined, kNetItems},
        {vt::kTrackSegmentLength, kNetItems},
        {vt::kTrackWidth, kNetItems},
        {vt::kTracksCrossing, kNetItems},
        {vt::kUnconnected, kNetItems | kZoneFills | kText},
        {vt::kUnresolved, kNetItems | kText},
        {vt::kViaDangling, kNetItems | kZoneFills | kText},
        {vt::kViaDiameter, kNetItems},
        {vt::kZonesIntersect, kNetItems},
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
    for (const auto& rule : f.rules) {
        for (const auto& c : rule.constraints)
            if (c.disallow & (disallow::kTexts | disallow::kGraphics))
                r |= reads::kDrawings | reads::kText | reads::kCopperGraphics | reads::kOutline;
        for (const auto& k : rule.constraints)
            if (k.type == Constraint::SolderMaskExpansion || k.type == Constraint::SilkClearance || k.type == Constraint::Assertion)
                r |= reads::kMaskRuleGraphics;
        if (!rule.condition) continue;
        if (!rule.condition->path_calls.empty()) r |= reads::kNetItems | reads::kText;
        for (const auto& call : rule.condition->area_calls) {
            if (call.first >= AreaFn::IntersectsCourtyard) r |= reads::kCourtyards;
            if (call.first != AreaFn::IntersectsArea && call.first != AreaFn::IntersectsKeepout) continue;
            // Even an unselected provider can set the first intersection
            // answer for a later constraint on the same pour and layer.
            for (const auto& k : rule.constraints) {
                if (k.type == Constraint::Creepage) r |= reads::kOutline | reads::kText;
                if (k.type == Constraint::EdgeClearance) r |= reads::kOutline;
            }
        }
        if (!rule.condition->area_calls.empty()) {
            for (const auto& c : rule.constraints)
                if (c.type == Constraint::Creepage || c.type == Constraint::EdgeClearance) r |= reads::kOutline;
        }
        for (AreaFn fn : rule.condition->area_item_calls)
            if (fn >= AreaFn::IntersectsCourtyard) r |= reads::kCourtyards;
    }
    return r;
}

}  // namespace hd
