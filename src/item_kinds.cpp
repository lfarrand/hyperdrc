// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "item_kinds.hpp"

namespace hd {

namespace {

using enum KindStatus;

// From parseBOARD_unchecked, parseHeader and parseFOOTPRINT_unchecked in
// pcb_io_kicad_sexpr_parser.cpp at tags 10.0.9 and 11.0.0-rc1. The lookup is a linear scan, so
// the kinds that are most frequent in KiCad's demo boards come first. docs/ARCHITECTURE.md has
// the same lists, and tests/python/test_docs.py compares them.
constexpr FileItemKind kBoard[] = {
    {"segment", Read},
    {"via", Read},
    {"arc", Read},
    {"net", Read},
    {"footprint", Read},
    {"gr_line", Read},
    {"gr_text", Noted},
    {"zone", Read},
    {"gr_circle", Read},
    {"generated", Read},  // a group; KiCad 11 via_stitch and via_stack generators are noted
    {"gr_arc", Read},
    {"gr_poly", Read},
    {"gr_rect", Read},
    {"gr_curve", Read},
    {"gr_ellipse", Noted},
    {"gr_ellipse_arc", Noted},
    {"gr_text_box", Noted},
    {"dimension", Noted},
    {"table", Noted},
    {"drill_chart", Noted},    // KiCad 11 generated table (PCB_TABLE subclass)
    {"stackup_table", Noted},  // KiCad 11 generated table (PCB_TABLE subclass)
    {"barcode", Noted},
    {"target", Noted},          // KiCad tests one on a copper layer against zones
    {"net_chains", Noted},      // KiCad 11 net chain definitions (not checked yet)
    {"drill_map", NotCopper},   // KiCad 11 enforces documentation layers only
    {"grid_item", NotCopper},   // KiCad 11 local snapping grid
    {"constraint", NotCopper},  // KiCad 11 geometric sketch constraint
    {"image", NotCopper},       // KiCad's DRC ignores a reference image on each layer
    {"point", NotCopper},       // KiCad: "they have no physical presence"
    {"group", Read},
    {"version", Read},
    {"general", Read},
    {"layers", Read},
    {"generator", NotCopper},
    {"generator_version", NotCopper},
    {"paper", NotCopper},
    {"title_block", NotCopper},
    {"setup", Read},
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
    {"property", Noted},
    {"pad", Read},
    {"fp_text", Noted},
    {"layer", Read},
    {"uuid", Read},
    {"at", Read},
    {"embedded_fonts", NotCopper},
    {"attr", Read},
    {"path", NotCopper},
    {"sheetfile", NotCopper},
    {"sheetname", Read},
    {"model", NotCopper},
    {"descr", Read},
    {"fp_rect", Read},
    {"fp_circle", Read},
    {"fp_arc", Read},
    {"tags", Read},
    {"fp_poly", Read},
    {"fp_curve", Read},
    {"fp_ellipse", Noted},
    {"fp_ellipse_arc", Noted},
    {"fp_text_box", Noted},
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
    {"component_classes", Read},
    {"embedded_files", NotCopper},
    {"solder_mask_margin", NotCopper},
    {"solder_paste_margin", Read},
    {"solder_paste_margin_ratio", Read},
    {"locked", Read},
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
    {"solder_paste_ratio", Read},
    {"thermal_width", NotCopper},
    {"thermal_gap", NotCopper},
    // KiCad 11 footprint tokens.
    {"transform", Read},
    {"height", NotCopper},
    {"constraint", NotCopper},
    {"custom_property", Noted},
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
