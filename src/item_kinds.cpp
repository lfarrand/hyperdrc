// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "item_kinds.hpp"

namespace hd {

namespace {

using enum KindStatus;

// From parseBOARD_unchecked, parseHeader and parseFOOTPRINT_unchecked in
// pcb_io_kicad_sexpr_parser.cpp at the tag 10.0.9. The lookup is a linear scan, so the kinds
// that are most frequent in KiCad's demo boards come first. docs/ARCHITECTURE.md has the same
// lists, and tests/python/test_docs.py compares them.
constexpr FileItemKind kBoard[] = {
    {"segment", Read},
    {"via", Read},
    {"arc", Read},
    {"net", Read},
    {"footprint", Read},
    {"gr_line", Read},
    {"gr_text", Read},
    {"zone", Read},
    {"gr_circle", Read},
    {"generated", Read},  // a group; its members are items of their own in the file
    {"gr_arc", Read},
    {"gr_poly", Read},
    {"gr_rect", Read},
    {"gr_curve", Read},
    {"gr_text_box", Read},
    {"dimension", Noted},
    {"table", Noted},
    {"barcode", Noted},
    {"target", Noted},     // KiCad tests one on a copper layer against zones
    {"image", NotCopper},  // KiCad's DRC ignores a reference image on each layer
    {"point", NotCopper},  // KiCad: "they have no physical presence"
    {"group", Read},
    {"version", Read},
    {"general", Read},
    {"layers", Read},
    {"generator", NotCopper},
    {"generator_version", NotCopper},
    {"paper", NotCopper},
    {"title_block", NotCopper},
    {"setup", NotCopper},
    {"property", NotCopper},
    {"variants", NotCopper},
    {"embedded_fonts", NotCopper},
    {"embedded_files", NotCopper},
    // Only in older files. KiCad 10 reads them and does not write them.
    {"module", Read},
    {"net_class", NotCopper},
    {"page", NotCopper},
    {"host", NotCopper},
};

constexpr FileItemKind kFootprint[] = {
    {"fp_line", Read},
    {"property", Read},
    {"pad", Read},
    {"fp_text", Read},
    {"layer", Read},
    {"uuid", Read},
    {"at", Read},
    {"embedded_fonts", NotCopper},
    {"attr", Read},
    {"path", NotCopper},
    {"sheetfile", NotCopper},
    {"sheetname", Read},
    {"model", NotCopper},
    {"descr", NotCopper},
    {"fp_rect", Read},
    {"fp_circle", Read},
    {"fp_arc", Read},
    {"tags", Read},
    {"fp_poly", Read},
    {"fp_curve", Read},
    {"fp_text_box", Read},
    {"dimension", Noted},
    {"table", Noted},
    {"barcode", Noted},
    {"zone", Read},
    {"zone_connect", Read},
    {"clearance", Read},
    {"net_tie_pad_groups", Read},
    {"image", NotCopper},
    {"point", NotCopper},
    {"group", Read},
    {"duplicate_pad_numbers_are_jumpers", NotCopper},
    {"jumper_pad_groups", NotCopper},
    {"units", NotCopper},
    {"component_classes", NotCopper},
    {"embedded_files", NotCopper},
    {"solder_mask_margin", NotCopper},
    {"solder_paste_margin", NotCopper},
    {"solder_paste_margin_ratio", NotCopper},
    {"locked", NotCopper},
    {"placed", NotCopper},
    {"stackup", Read},  // the footprint's own layers: kept for the pad checks of item 58
    {"private_layers", NotCopper},
    {"variant", NotCopper},
    {"version", NotCopper},
    {"generator", NotCopper},
    {"generator_version", NotCopper},
    // Only in older files. KiCad 10 reads them and does not write them.
    {"tstamp", Read},
    {"tedit", NotCopper},
    {"autoplace_cost90", NotCopper},
    {"autoplace_cost180", NotCopper},
    {"solder_paste_ratio", NotCopper},
    {"thermal_width", NotCopper},
    {"thermal_gap", NotCopper},
    // Only in files newer than KiCad 10.
    {"transform", Read},
};

const FileItemKind* find_kind(std::span<const FileItemKind> kinds, std::string_view keyword) {
    for (const FileItemKind& k : kinds)
        if (k.name == keyword) return &k;
    return nullptr;
}

}  // namespace

std::span<const FileItemKind> board_item_kinds() { return kBoard; }
std::span<const FileItemKind> footprint_item_kinds() { return kFootprint; }

const FileItemKind* board_item_kind(std::string_view keyword) { return find_kind(kBoard, keyword); }
const FileItemKind* footprint_item_kind(std::string_view keyword) { return find_kind(kFootprint, keyword); }

}  // namespace hd
