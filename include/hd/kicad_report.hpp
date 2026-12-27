// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// HyperDRC's findings as a KiCad DRC report: the JSON format of KiCad's
// resources/schemas/drc.v1.json and its text report, as `kicad-cli pcb drc` writes them
// (pcbnew/drc/drc_report.cpp, common/rc_item.cpp). make_kicad_report() builds the report's
// content with KiCad's words; the two writers only format it. docs/USER_GUIDE.md, section 6b,
// lists what a reader must know.

#include <ostream>
#include <string>
#include <vector>

#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/rules.hpp"

namespace hd {

// The KiCad release whose report formats and texts these are ("kicad_version" in the JSON).
constexpr const char* kKicadVersion = "10.0.9";

struct KicadReportOptions {
    // Which findings to include (kicad-cli's --severity-... options). KiCad's default leaves
    // the excluded ones out.
    bool errors = true, warnings = true, exclusions = false;
    // Finding types this run did not check, besides those HyperDRC never checks ("creepage"
    // with --no-creepage).
    std::vector<std::string> not_checked;
    std::string date;  // YYYY-MM-DDTHH:MM:SS; empty: now, local time
};

struct KicadReportItem {
    std::string uuid;  // always a valid one (the schema needs it)
    std::string description;
    Vec pos;           // nm
};

struct KicadFinding {
    std::string type, description;
    std::string severity;  // "error" or "warning"
    std::string rule;      // the rule behind it, for the text report
    bool has_rule = false; // false: "Local override" (a custom rule named "" has has_rule = true)
    bool excluded = false;
    std::string comment;   // the exclusion's
    std::vector<KicadReportItem> items;  // two at most, as in KiCad's reports
};

struct KicadIgnoredCheck {
    std::string key, description;
};

struct KicadReport {
    std::string source;  // the board's file name, without its folder
    std::string date;
    std::vector<std::string> included_severities;  // "error", "warning", "exclusion"
    std::vector<KicadFinding> violations, unconnected_items, schematic_parity;
    // The types the project ignores, and those HyperDRC doesn't check, which say so.
    std::vector<KicadIgnoredCheck> ignored_checks;
};

KicadReport make_kicad_report(const Board& b, const Rules& rules, const DrcResult& r, const std::string& source,
                              const KicadReportOptions& opt = {});

void write_kicad_json(std::ostream& os, const KicadReport& r);
void write_kicad_text(std::ostream& os, const KicadReport& r);

// Parts of the above, for the tests.
// KiCad's text of a length: "0.2000 mm" (MessageTextFromValue).
std::string kicad_length(double nm);
// A net name as KiCad shows it: "{slash}" is "/" (UnescapeString).
std::string kicad_unescape(const std::string& s);
// The id KiCad gives an item for the text in the file (KIID): the same id in lower case, or
// the 8 digits of a KiCad 5 time stamp in the last group; the nil id for anything else, where
// KiCad makes a random one.
std::string kicad_uuid(const std::string& s);

}  // namespace hd
