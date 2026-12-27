// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The schematic's netlist, in KiCad's S-expression format (`kicad-cli sch export netlist`).
// HyperDRC reads this file for the schematic parity checks. It does not read schematics.

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "hd/kicad_text.hpp"

namespace hd {

struct NetlistPin {
    std::string number;  // as in the schematic: can be a stacked pin, "[1,2]"
    std::string net;
};

struct NetlistComponent {
    std::string reference;
    std::string value;
    LibId footprint;                   // empty when the symbol gives none
    std::string library, part;         // the symbol (libsource)
    std::vector<std::pair<std::string, std::string>> fields;  // name and text, one per name
    bool dnp = false;                  // has the property "dnp"
    bool exclude_from_bom = false;     // has the property "exclude_from_bom"
    std::vector<std::string> filters;  // footprint filters of the symbol
    std::vector<NetlistPin> pins;      // in file order
};

struct Netlist {
    std::vector<NetlistComponent> components;  // in file order
};

// Parse the text of a netlist file. Throws ParseError when the text is not a complete KiCad
// S-expression netlist: a part that is missing must not look like a schematic without it.
Netlist read_netlist(std::string_view text);
// Read and parse a file. Throws std::runtime_error if it can't be read.
Netlist load_netlist(const std::filesystem::path& path);

}  // namespace hd
