// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// libFuzzer harness for the netlist and the schematic parity checks: any netlist must either be
// rejected with ParseError or compared with a small board, without a crash, a hang or a
// sanitizer report.
//   build-fuzz/fuzz/fuzz_netlist fuzz/corpus_netlist
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/netlist.hpp"
#include "hd/sexpr.hpp"

namespace {
// The footprints of fuzz/corpus_netlist/small.net, with some differences.
constexpr std::string_view kBoard = R"((kicad_pcb (version 20260206) (layers (0 "F.Cu" signal) (2 "B.Cu" signal))
 (footprint "L:R_0805" (layer "F.Cu") (at 5 5) (property "Reference" "R1") (property "Value" "10k") (property "MPN" "A")
  (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net "/A")) (pad "2" smd rect (at 3 0) (size 1 1) (layers "F.Cu") (net "/B_1") (pintype "passive+no_connect")))
 (footprint "L:SOIC-8" (layer "F.Cu") (at 5 15) (attr dnp) (property "Reference" "u1") (property "Value" "X")
  (pad "A3" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net "unconnected-(U1-A3)_1")) (pad "" smd rect (at 3 0) (size 1 1) (layers "F.Cu") (net "/A")))
 (footprint "L:SOIC-8" (layer "F.Cu") (at 5 25) (property "Reference" "U1") (property "Value" "X"))))";
}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    static const hd::Board board = hd::read_board(kBoard, nullptr, hd::ReadFields::Yes);
    try {
        const hd::Netlist n = hd::read_netlist(std::string_view(reinterpret_cast<const char*>(data), size));
        hd::Rules rules;
        rules.severities[hd::vt::kFiltersMismatch] = "warning";
        hd::DrcOptions o;
        o.threads = 1;
        o.netlist = &n;
        hd::run_drc(board, rules, o);
    } catch (const hd::ParseError&) {
    }
    return 0;
}
