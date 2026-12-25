// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Mutation fuzzing in the unit tests: random edits of a valid board must either parse and
// check cleanly or throw ParseError, never crash or throw anything else.
#include <catch2/catch_test_macros.hpp>

#include <random>
#include <string>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/netlist.hpp"
#include "hd/sexpr.hpp"

using namespace hd;

namespace {
std::string seed_board() {
    hd::test::Pcb p(true, 1);
    p.edge_rect(0, 0, 30, 30)
        .segment(1, 1, 20, 1, 0.25, "F.Cu", "GND")
        .segment(1, 1.4, 20, 1.4, 0.25, "In1.Cu", "+5V")
        .arc(5, 5, 6, 6, 7, 5, 0.2, "B.Cu", "SIG")
        .via(10, 10, 0.6, 0.3, "GND")
        .via(10.5, 10, 0.6, 0.3, "+5V", "F.Cu", "In1.Cu");
    p.raw("(gr_circle (center 15 15) (end 16 15) (fill no) (layer \"Edge.Cuts\"))");
    p.segment(1, 3, 20, 3, 0.25, "F.Cu", "SIG", "1").raw("(group \"g\" (uuid \"a1\") (members \"1\" \"a2\"))");
    p.raw("(footprint \"L:F\" (layer \"F.Cu\") (at 25 25) (uuid \"f1\") (sheetname \"/a/b/\") (pad \"1\" smd rect (at 0 0) (size 1 1)"
          " (layers \"F.Cu\") (uuid \"2\")) (group \"in\" (uuid \"a3\") (members \"2\")))");
    p.raw("(generated (uuid \"a2\") (type tuning_pattern) (members \"f1\" \"a1\"))");
    p.raw("(gr_poly (pts (xy 2 2) (xy 3 2) (arc (start 3 2) (mid 3.5 2.5) (end 3 3))) (layer \"Edge.Cuts\"))");
    return p.str();
}
}  // namespace

TEST_CASE("mutated boards never crash the reader or checker", "[fuzz]") {
    const std::string seed = seed_board();
    REQUIRE_NOTHROW(run_drc(read_board(seed), Rules{}));
    std::mt19937 rng(20261117);
    const std::string alphabet = "()\" \n0123456789.-eE\\abcxyz";
    std::size_t parsed = 0, rejected = 0;
    for (int iter = 0; iter < 3000; ++iter) {
        std::string s = seed;
        int edits = 1 + static_cast<int>(rng() % 4);
        for (int e = 0; e < edits; ++e) {
            if (s.empty()) break;
            std::size_t at = rng() % s.size();
            switch (rng() % 4) {
                case 0: s.erase(at, 1 + rng() % 8); break;
                case 1: s.insert(at, 1, alphabet[rng() % alphabet.size()]); break;
                case 2: s[at] = alphabet[rng() % alphabet.size()]; break;
                default: s.insert(at, s.substr(rng() % s.size(), rng() % 40)); break;
            }
        }
        try {
            Board b = read_board(s);
            DrcOptions o;
            o.threads = 1 + static_cast<int>(rng() % 3);
            run_drc(b, Rules{}, o);
            ++parsed;
        } catch (const ParseError&) {
            ++rejected;
        }
    }
    CHECK(parsed > 100);
    CHECK(rejected > 100);
}

TEST_CASE("mutated rule files never crash the reader or the checker", "[fuzz]") {
    const std::string seed =
        "(version 1)\n# c\n(rule \"a\" (layer outer) (severity warning)\n"
        " (condition \"A.NetClass == 'HS*' && (B.Type == 'Via' || !A.inDiffPair('USB_D')) && L.Layer == 'F.Cu'\")\n"
        " (constraint clearance (min 0.1mm)) (constraint hole_size (min 2 * 0.1mm) (max 1mm)))\n"
        "(rule b (layer inner) (condition \"AB.isCoupledDiffPair() || A.Width < 0.15mm || A.Via_Type == 'Micro'\")\n"
        " (constraint track_width (min 4mil) (max 0.01in)) (constraint annular_width (min 0.1mm)))\n"
        "(rule c (condition \"A.memberOfGroup('g*') || A.memberOfSheet('/a/?/') || B.memberOfSheetOrChildren('/a')\")\n"
        " (constraint clearance (min 0.3mm)))\n"
        "(rule d (condition \"A.Type == 'Via'\") (constraint assertion \"A.Hole > 0.1mm && !A.intersectsArea('x*') || A.Width != 1\"))\n";
    const Board b = read_board(seed_board());
    std::mt19937 rng(17112026);
    const std::string alphabet = "()\"' \n0123456789.-|&!=<>*?ABL_mminabc#";
    std::size_t clean = 0, errors = 0;
    for (int iter = 0; iter < 2000; ++iter) {
        std::string s = seed;
        int edits = 1 + static_cast<int>(rng() % 4);
        for (int e = 0; e < edits; ++e) {
            if (s.empty()) break;
            std::size_t at = rng() % s.size();
            switch (rng() % 4) {
                case 0: s.erase(at, 1 + rng() % 8); break;
                case 1: s.insert(at, 1, alphabet[rng() % alphabet.size()]); break;
                case 2: s[at] = alphabet[rng() % alphabet.size()]; break;
                default: s.insert(at, s.substr(rng() % s.size(), rng() % 40)); break;
            }
        }
        auto f = std::make_shared<RuleFile>(parse_rule_file(s, {{"F.Cu"}, {"In1.Cu"}, {"B.Cu"}}));
        (f->errors.empty() ? clean : errors)++;
        Rules r;
        r.custom = f;
        REQUIRE_NOTHROW(run_drc(b, r, {1}));
        REQUIRE_NOTHROW(compile_condition(s));
    }
    CHECK(clean > 50);
    CHECK(errors > 50);
}

TEST_CASE("mutated netlists never crash the reader or the parity checks", "[fuzz]") {
    const std::string seed =
        "(export (version \"E\") (components (comp (ref \"R1\") (value \"10k\") (footprint \"L:R\")"
        " (fields (field (name \"MPN\") \"A\")) (libsource (lib \"D\") (part \"R\")) (property (name \"dnp\"))))"
        " (libparts (libpart (lib \"D\") (part \"R\") (footprints (fp \"R_*\") (fp \"L:?\"))))"
        " (nets (net (code \"1\") (name \"/A\") (node (ref \"R1\") (pin \"[1,3-5]\"))) (net (code \"2\") (name \"\") (node (ref \"R1\") (pin \"2\")))))";
    const Board b = read_board(
        "(kicad_pcb (version 20260206) (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal)) (footprint \"L:R\" (layer \"F.Cu\") (at 1 1)"
        " (property \"Reference\" \"R1\") (property \"Value\" \"10k\") (property \"MPN\" \"B\")"
        " (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net \"/A\")) (pad \"2\" smd rect (at 3 0) (size 1 1) (layers \"F.Cu\"))))",
        nullptr, ReadFields::Yes);
    Rules rules;
    rules.severities[vt::kFiltersMismatch] = "warning";
    std::mt19937 rng(20261223);
    const std::string alphabet = "()\" \n0123456789[]-,:*?~\\abR";
    std::size_t parsed = 0, rejected = 0;
    for (int iter = 0; iter < 3000; ++iter) {
        std::string s = seed;
        const int edits = 1 + static_cast<int>(rng() % 4);
        for (int e = 0; e < edits; ++e) {
            if (s.empty()) break;
            const std::size_t at = rng() % s.size();
            switch (rng() % 4) {
                case 0: s.erase(at, 1 + rng() % 8); break;
                case 1: s.insert(at, 1, alphabet[rng() % alphabet.size()]); break;
                case 2: s[at] = alphabet[rng() % alphabet.size()]; break;
                default: s.insert(at, s.substr(rng() % s.size(), rng() % 40)); break;
            }
        }
        try {
            const Netlist n = read_netlist(s);
            DrcOptions o;
            o.threads = 1;
            o.netlist = &n;
            run_drc(b, rules, o);
            ++parsed;
        } catch (const ParseError&) {
            ++rejected;
        }
    }
    CHECK(parsed > 100);
    CHECK(rejected > 100);
}
