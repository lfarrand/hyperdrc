// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The DRC exclusions of a KiCad project (board.design_settings.drc_exclusions).
//
// KiCad writes one text for each finding that a user excluded: the type, the position of its
// marker in nm, and the uuids of its first and second item, with '|' between them
// (PCB_MARKER::SerializeToString). A finding is excluded when its own text is the same, so a marker
// that moves by 1 nm, or has its two items in the other order, is a new finding.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hd {

struct Json;

struct Exclusion {
    std::string type;         // as in the report: "clearance", "track_width", ...
    std::int64_t x = 0, y = 0;  // the marker, nm
    std::string main, aux;    // canonical uuids of its items; kNilUuid where there is none
    std::string comment;      // what the user wrote, or ""
    std::string layer{};      // starved_thermal includes the copper layer
};

inline constexpr std::string_view kNilUuid = "00000000-0000-0000-0000-000000000000";

// A uuid as KiCad compares it: lower case, and 8 hex digits or fewer (a KiCad 5 timestamp) put at
// the end of a nil uuid. "" for text that is not a uuid: KiCad gives such an item a new random one
// each time it reads the file, so no exclusion can name it.
std::string canonical_uuid(std::string_view text);

// One serialized exclusion. Nothing when it is not complete, or when KiCad does not keep it.
std::optional<Exclusion> parse_exclusion(std::string_view text);

// All exclusions of a `drc_exclusions` value: [text, comment] pairs, or plain texts (before KiCad
// 8). Sorted, each text once (the last comment counts, as in KiCad). `skipped` counts the entries
// that parse_exclusion() did not accept.
std::vector<Exclusion> read_exclusions(const Json& list, std::size_t* skipped = nullptr);

}  // namespace hd
