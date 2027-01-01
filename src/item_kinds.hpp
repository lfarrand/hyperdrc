// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The item kinds of a .kicad_pcb file: each keyword that KiCad 10.0.9 and KiCad 11.0.0-rc1
// accept directly in (kicad_pcb ...) and directly in (footprint ...). Each kind has one status.
// The reader gives a note for a kind that is not in these lists, and the board is then not
// proven clean.

#include <span>
#include <string_view>

namespace hd {

enum class KindStatus {
    Read,       // HyperDRC reads what the checks need from it
    NotCopper,  // it never has copper of its own: the reader skips it
    Noted,      // it can be on a copper layer or holds an unchecked KiCad 11 feature: a note says so
};

struct FileItemKind {
    std::string_view name;
    KindStatus status;
};

std::span<const FileItemKind> board_item_kinds();
std::span<const FileItemKind> footprint_item_kinds();

// The entry for a keyword, or nullptr when the kind is unknown.
const FileItemKind* board_item_kind(std::string_view keyword);
const FileItemKind* footprint_item_kind(std::string_view keyword);

}  // namespace hd
