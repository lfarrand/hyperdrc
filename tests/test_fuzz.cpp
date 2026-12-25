// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// Mutation fuzzing in the unit tests: random edits of a valid board must either parse and
// check cleanly or throw ParseError, never crash or throw anything else.
#include <catch2/catch_test_macros.hpp>

#include <random>
#include <sstream>
#include <string>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/json.hpp"
#include "hd/report.hpp"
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
    p.raw("(gr_circle (center 15 15) (end 16 15) (layer \"Edge.Cuts\"))");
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
        " (constraint clearance (min 0.3mm)))\n";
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

TEST_CASE("mutated baselines are compared or rejected, never a crash", "[fuzz][baseline]") {
    const Board b = read_board(hd::test::Pcb()
                                   .segment(0, 0, 10, 0, 0.25, "F.Cu", "GND", "a0").segment(0, 0.4, 10, 0.4, 0.25, "F.Cu", "+5V", "b0")
                                   .segment(0, 5, 10, 5, 0.25, "F.Cu", "GND", "a1").segment(0, 5.4, 10, 5.4, 0.25, "F.Cu", "+5V", "b1").str());
    DrcResult r = run_drc(b, Rules{});
    REQUIRE(r.violations.size() == 2);
    std::ostringstream js;
    write_json(js, b, Rules{}, r, "b.kicad_pcb");
    const std::string seed = js.str();
    std::mt19937 rng(24122026);
    const std::string alphabet = "{}[]\",:\\ \n0123456789.-eEtfnu";
    std::size_t read = 0, rejected = 0, fresh = 0;
    for (int iter = 0; iter < 3000; ++iter) {
        std::string s = seed;
        for (int e = 1 + static_cast<int>(rng() % 3); e > 0; --e) {
            const std::size_t at = rng() % s.size();
            switch (rng() % 3) {
                case 0: s.erase(at, 1 + rng() % 8); break;
                case 1: s.insert(at, 1, alphabet[rng() % alphabet.size()]); break;
                default: s[at] = alphabet[rng() % alphabet.size()]; break;
            }
        }
        try {
            const Baseline base = read_baseline(s, "base.json");
            REQUIRE(mark_known(b, r, base) == 0);
            fresh += count_new(r);
            ++read;
        } catch (const JsonError& e) {
            REQUIRE(std::string(e.what()).rfind("base.json: ", 0) == 0);
            ++rejected;
        }
    }
    CHECK(read > 100);
    CHECK(rejected > 100);
    CHECK(fresh > 0);
}
