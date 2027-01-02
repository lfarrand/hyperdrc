// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The table of checks: one row for each finding type, with the item kinds that the check
// reads. The command line (--only, --skip), the reader and the checker all use this table, so
// a new check is one new row (docs/ARCHITECTURE.md, "Add a check").

#include <bitset>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>
#include <vector>

namespace hd {

struct RuleFile;

// A set of item kinds: what the reader builds, and what a check needs.
using Reads = std::uint32_t;
namespace reads {
inline constexpr Reads kTracks = 1u << 0;          // tracks and arc tracks
inline constexpr Reads kVias = 1u << 1;
inline constexpr Reads kPads = 1u << 2;            // pads and their holes
inline constexpr Reads kZones = 1u << 3;           // zones and rule areas: outline, net, settings
inline constexpr Reads kZoneFills = 1u << 4;       // the filled polygons of the zones
inline constexpr Reads kOutline = 1u << 5;         // Edge.Cuts graphics
inline constexpr Reads kCourtyards = 1u << 6;      // F.CrtYd and B.CrtYd graphics
inline constexpr Reads kCopperGraphics = 1u << 7;  // graphics on copper layers
inline constexpr Reads kText = 1u << 8;            // board and footprint text items
inline constexpr Reads kPhysical = 1u << 9;  // extra shapes for physical clearance rules
inline constexpr Reads kDrawings = 1u << 10;  // extra items for drawing rules
inline constexpr Reads kMaskRuleGraphics = 1u << 11;  // mask and silk rules and assertions
inline constexpr Reads kProjectText = 1u << 12;  // resolve surface text after we load the project
inline constexpr Reads kAll = ((1u << 9) - 1) | kMaskRuleGraphics;
// What decides the net of an item, and what a rule condition can see. A check that names a net
// or evaluates a custom rule needs all of it: pads and zone fills give their net to copper that
// touches them.
inline constexpr Reads kNetItems = kTracks | kVias | kPads | kZones | kZoneFills | kCopperGraphics;
}  // namespace reads

struct Check {
    const char* type;  // KiCad's name of the finding type (vt:: in drc.hpp)
    Reads reads;       // each item kind that can change a finding of this type
};

// Every check, in alphabetical order of type.
const std::vector<Check>& all_checks();

// A selection of checks.
class CheckSet {
public:
    static CheckSet all();
    static CheckSet none() { return {}; }

    // Adds or removes a type. False: there is no check of this type.
    bool add(std::string_view type) { return set(type, true); }
    bool remove(std::string_view type) { return set(type, false); }

    bool has(std::string_view type) const;
    bool any(std::initializer_list<std::string_view> types) const;
    bool empty() const { return bits_.none(); }

    // The item kinds that the selected checks read.
    Reads reads() const;
    // The types that are selected (or, with false, not selected), in table order.
    std::vector<const char*> types(bool selected = true) const;

private:
    static constexpr std::size_t kMax = 128;
    std::bitset<kMax> bits_;  // by row of all_checks()
    bool set(std::string_view type, bool on);
};

// The item kinds that the conditions of a rule file read, whichever checks are selected.
Reads rule_reads(const RuleFile& f);

}  // namespace hd
