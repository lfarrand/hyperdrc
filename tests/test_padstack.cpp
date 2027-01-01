// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// KiCad's checks of a pad's own definition (padstack, padstack_invalid,
// through_hole_pad_without_hole) and of a net tie's drawn copper. Every expected message was
// seen in kicad-cli 10.0.9's report for the same pad; tests/kicad/padstacks compares them again.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "../src/kicad_poly.hpp"
#include "../src/padstack.hpp"
#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/connectivity.hpp"
#include "hd/drc.hpp"
#include "hd/json.hpp"
#include "hd/project.hpp"
#include "hd/report.hpp"

using namespace hd;
using hd::test::Pcb;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;

namespace {

using Messages = std::vector<std::string>;

Board board_with(const std::string& body, const std::string& extra = "", int inner = 2) {
    return read_board(Pcb(true, inner).raw("(footprint \"T\" (layer \"F.Cu\") (at 10 10) " + extra + " " + body + ")").str());
}

// The findings for one pad, as "type message".
Messages found(const std::string& pad, const std::string& extra = "") {
    const Board b = board_with(pad, extra);
    REQUIRE(b.pads.size() == 1);
    const PadFaults f = check_pad(b.pads[0], Rules{}.max_error);
    CHECK(f.complete);
    Messages out;
    for (const PadFault& x : f.found) out.push_back(std::string(x.type) + (*x.message ? " " : "") + x.message);
    return out;
}

Messages one(const char* m) { return {m}; }

const std::string kAll = "(layers \"*.Cu\" \"*.Mask\")", kFront = "(layers \"F.Cu\" \"F.Mask\" \"F.Paste\")";

std::string pth(const std::string& shape, const std::string& drill, const std::string& extra = "", const std::string& size = "1 1") {
    return "(pad \"1\" thru_hole " + shape + " (at 0 0) (size " + size + ") " + drill + " " + kAll + " " + extra + ")";
}
std::string npth(const std::string& shape, const std::string& drill, const std::string& extra = "") {
    return "(pad \"\" np_thru_hole " + shape + " (at 0 0) (size 1 1) " + drill + " " + kAll + " " + extra + ")";
}
std::string smd(const std::string& shape, const std::string& extra = "", const std::string& layers = kFront, const std::string& size = "1 1") {
    return "(pad \"1\" smd " + shape + " (at 0 0) (size " + size + ") " + layers + " " + extra + ")";
}
std::string on(const std::string& layers) { return smd("rect", "", "(layers " + layers + ")"); }
std::string custom(const std::string& primitives, const std::string& extra = "") {
    return smd("custom", "(options (clearance outline) (anchor circle)) (primitives " + primitives + ") " + extra, kFront, "0.4 0.4");
}

constexpr const char* kSize = "padstack_invalid (Pad must have a positive size)";
constexpr const char* kTinyHole = "padstack_invalid (PTH pad hole size must be larger than 0.000004 mm)";
constexpr const char* kNoCopper = "padstack (PTH pad hole leaves no copper)";
constexpr const char* kOutside = "padstack (pad hole not inside pad shape)";
constexpr const char* kClearance = "padstack (negative local clearance values have no effect)";
constexpr const char* kMask = "padstack (negative solder mask clearance is larger than pad; no solder mask will be generated)";
constexpr const char* kMaskParts =
    "padstack (negative solder mask clearance is larger than some shape primitives; results may be surprising)";
constexpr const char* kPaste = "padstack (negative solder paste margin is larger than pad; no solder paste mask will be generated)";
constexpr const char* kChamferLow = "padstack_invalid (negative corner chamfer is not allowed)";
constexpr const char* kChamferHigh = "padstack_invalid (corner chamfer is too large)";
constexpr const char* kDelta = "padstack_invalid (trapezoid delta is too large)";
constexpr const char* kIslands = "padstack_invalid (custom pad shape must resolve to a single polygon)";
constexpr const char* kNoOuter = "padstack (plated through holes normally have a copper pad on at least one outer layer)";
constexpr const char* kNoHole = "through_hole_pad_without_hole";

std::size_t count(const DrcResult& r, const std::string& type) {
    return static_cast<std::size_t>(std::count_if(r.violations.begin(), r.violations.end(), [&](const Violation& v) { return v.type == type; }));
}

}  // namespace

TEST_CASE("A polygon lobe can split off or join a custom pad", "[padstack]") {
    const auto path = std::filesystem::path(__FILE__).parent_path() / "kicad" / "pad_polygon_lobes.kicad_pcb";
    const auto b = load_board(path);
    REQUIRE(b.pads.size() == 2);
    const auto result = run_drc(b, Rules{});
    REQUIRE(count_by_type(result).at(vt::kPadstackInvalid) == 1);
    for (const auto& v : result.violations) {
        if (v.type != vt::kPadstackInvalid) continue;
        REQUIRE(v.items.size() == 1);
        CHECK(b.pads.at(static_cast<std::size_t>(v.items.front().index)).at.x == 5000000);
    }
}

TEST_CASE("padstack: a sound pad of each kind has no finding", "[padstack]") {
    CHECK(found(pth("circle", "(drill 0.5)")).empty());
    CHECK(found(pth("rect", "(drill oval 0.7 0.4)")).empty());
    CHECK(found(npth("circle", "(drill 1)")).empty());  // the usual mounting hole: no copper at all
    CHECK(found(npth("oval", "(drill oval 1 1)")).empty());
    CHECK(found(npth("rect", "(drill 0.5)")).empty());
    CHECK(found(npth("rect", "")).empty());  // no (drill): KiCad gives it a 30 mil hole
    CHECK(found(smd("roundrect", "(roundrect_rratio 60)")).empty());  // KiCad limits the ratio to 0..0.5
    CHECK(found(smd("roundrect", "(roundrect_rratio -1)")).empty());
    CHECK(found(smd("rect", "(drill 0.5)")).empty());                 // and takes an SMD pad's drill away
    CHECK(found(custom("(gr_line (start 0 0) (end 1 0) (width 0.2))")).empty());
    CHECK(found(custom("")).empty());
}

TEST_CASE("padstack: the front layer overrides the radius of the uncut corners", "[padstack]") {
    for (double ratio : {0.0, 0.0725, 0.25}) {
        CAPTURE(ratio);
        const std::string field = ratio == 0.25 ? "" : "(roundrect_rratio " + std::to_string(ratio) + ")";
        const auto board = board_with(pth("rect", "(drill oval 1.2 1.3)",
            "(padstack (mode front_inner_back) (layer F.Cu (shape roundrect) (size 0.7 1.2) " + field +
            " (chamfer_ratio 0.2785) (chamfer top_right bottom_left)) (layer Inner (shape rect) (size 2 2))"
            " (layer B.Cu (shape rect) (size 2 2)))"));
        const Pad& p = board.pads.at(0);
        CHECK(p.corner_ratio == ratio);
        CHECK(p.copper_on(0).rratio == ratio);
        CHECK(check_pad(p, 5000).found.size() == (ratio == 0.25 ? 1 : 0));
    }
}

TEST_CASE("padstack: holes", "[padstack]") {
    CHECK(found(pth("circle", "")) == one(kTinyHole));  // a plated pad without (drill) has a 1 nm hole
    CHECK(found(pth("circle", "(drill (offset 0.1 0))")) == one(kTinyHole));
    CHECK(found(pth("circle", "(drill 0)")) == one(kNoHole));
    CHECK(found(pth("circle", "(drill -0.5)")) == Messages{kNoHole});
    CHECK(found(npth("circle", "(drill 0)")) == one(kNoHole));
    CHECK(found(pth("oval", "(drill oval 0.5 0)")) == Messages{kTinyHole, kNoHole});
    CHECK(found(pth("oval", "(drill 0.5 0)")) == one(kTinyHole));  // round: only the first size counts
    CHECK(found(pth("circle", "(drill 0.000004)")) == one(kTinyHole));
    CHECK(found(pth("circle", "(drill 0.000005)")).empty());
    CHECK(found(pth("circle", "(drill 1)")) == one(kNoCopper));
    CHECK(found(pth("circle", "(drill 1.2)")) == one(kNoCopper));
    CHECK(found(pth("circle", "(drill 0.9)")).empty());
    CHECK(found(pth("rect", "(drill 1)")).empty());        // the corners are left
    CHECK(found(pth("rect", "(drill 1.5)")) == one(kNoCopper));
    CHECK(found(pth("rect", "(drill oval 2 1.2)")) == one(kNoCopper));
    CHECK(found(pth("circle", "(drill 1 (offset 0.2 0))")).empty());
    CHECK(found(npth("rect", "(drill 0.5 (offset 2 0))")) == one(kOutside));
    CHECK(found(npth("rect", "(drill 0.5 (offset 0.5 0))")).empty());  // on the edge
    CHECK(found(npth("circle", "(drill 0.5 (offset 2 0))")) == one(kOutside));
    // The hole takes a round pad's size but not its place: there is copper, and not at the hole.
    CHECK(found(npth("circle", "(drill 1 (offset 2 0))")) == one(kOutside));
}

TEST_CASE("padstack: sizes, margins and corners", "[padstack]") {
    // KiCad makes a pad without a size 1 um: only the margins can be wrong then.
    CHECK(found(smd("rect", "", kFront, "0 1")).empty());
    CHECK(found(smd("rect", "", kFront, "-1 1")).empty());
    CHECK(found(smd("rect", "(clearance -0.1)")) == one(kClearance));
    CHECK(found(smd("rect", "(solder_mask_margin -1.1)")) == one(kMask));
    CHECK(found(smd("rect", "(solder_mask_margin -1)")).empty());
    CHECK(found(smd("rect", "(solder_paste_margin -1)")) == one(kPaste));
    CHECK(found(smd("rect", "(solder_paste_margin -0.999999)")).empty());
    CHECK(found(smd("rect", "(solder_paste_margin -0.5) (solder_paste_margin_ratio -0.5)")) == one(kPaste));
    CHECK(found(smd("roundrect", "(chamfer_ratio -0.1) (chamfer top_left)")) == one(kChamferLow));
    CHECK(found(smd("roundrect", "(chamfer_ratio 60) (chamfer top_left)")) == one(kChamferHigh));
    CHECK(found(smd("roundrect", "(chamfer_ratio 1) (chamfer top_left)")).empty());
    CHECK(found(smd("trapezoid", "(rect_delta 1 0)")).empty());
    CHECK(found(smd("trapezoid", "(rect_delta 1.000001 0)")) == one(kDelta));
    CHECK(found(smd("trapezoid", "(rect_delta 0 -1.1)")) == one(kDelta));
}

TEST_CASE("padstack: paste on a rotated ring uses both ends of its diameter", "[padstack]") {
    auto ring = [](const std::string& margin) {
        return found("(pad \"1\" smd custom (at 0 0 246.3) (size 0.8 0.15) " + kFront +
                     " (options (clearance outline) (anchor rect)) (primitives (gr_line (start 0 0) (end -0.608907 -1.4) (width 0.1))"
                     " (gr_circle (center -0.608907 -1.4) (end -0.008907 -1.4) (width 0.1) (fill no))) (solder_paste_margin " + margin + "))");
    };
    // The rotated radius rounds to 600000 nm. The box adds 50001 nm on each side.
    CHECK(ring("-1.300001").empty());
    CHECK(ring("-1.300002") == one(kPaste));
}

TEST_CASE("padstack: custom pads", "[padstack]") {
    auto rect = [](const std::string& a, const std::string& b) { return "(gr_rect (start " + a + ") (end " + b + ") (width 0) (fill yes))"; };
    CHECK(found(custom(rect("1 0", "2 1"))) == one(kIslands));
    CHECK(found(custom(rect("0 0", "1 1") + rect("1 0", "2 1"))).empty());                 // a shared side
    CHECK(found(custom(rect("0 0", "1 1") + rect("1 1", "2 2"))) == one(kIslands));        // only a corner
    CHECK(found(custom(rect("0 0", "1 1") + rect("1.000001 0", "2 1"))) == one(kIslands)); // 1 nm apart
    CHECK(found(custom("(gr_circle (center 0 0) (end 1 0) (width 0.1) (fill no))")) == one(kIslands));  // the anchor in a ring
    CHECK(found(custom("(gr_bbox (start 5 5) (end 6 6))")).empty());                      // not copper
    CHECK(found(custom("(gr_line (start 0 0) (end 1 0) (width 0.2))", "(solder_mask_margin -0.3)")) == one(kMaskParts));
    CHECK(found(custom("(gr_line (start 0 0) (end 1 1) (width 0.2))", "(solder_mask_margin -0.3)")).empty());
    CHECK(found(custom("(gr_bbox (start 0 0) (end 0.1 0.1))", "(solder_mask_margin -0.3)")) == one(kMaskParts));  // seen here
    CHECK(found(custom("(gr_circle (center 0 0) (end 0.1 0) (width 0) (fill yes))", "(solder_mask_margin -0.3)")) == one(kMaskParts));
    CHECK(found(custom("(gr_arc (start 0 0) (mid 0.5 0.1) (end 1 0) (width 0.1))", "(solder_mask_margin -0.3)")) == one(kMaskParts));
    CHECK(found(custom("(gr_poly (pts (xy 0 0) (xy 1 0) (xy 0 1)) (width 0) (fill yes))", "(solder_mask_margin -0.3)")).empty());
    CHECK(found(custom("(gr_poly (pts) (width 0) (fill yes))", "(solder_mask_margin -0.3)")) == one(kMaskParts));
    // An arc in a polygon has KiCad's own corners: half a micrometre outside the arc.
    auto dome = [](const std::string& gap) {
        return "(gr_poly (pts (xy 0 0) (arc (start 1 0) (mid 1.5 0.5) (end 1 1)) (xy 0 1)) (width 0) (fill yes)) (gr_rect (start " + gap +
               " 0) (end 3 1) (width 0) (fill yes))";
    };
    CHECK(found(custom(dome("1.5"))).empty());
    CHECK(found(custom(dome("1.501"))) == one(kIslands));
    // A custom pad's size is the box round all its copper, here 1.2 by 0.4 mm.
    CHECK(found(custom("(gr_line (start 0 0) (end 0.9 0) (width 0.2))", "(solder_paste_margin -0.4)")) == one(kPaste));
    CHECK(found(custom("(gr_line (start 0 0) (end 0.9 0) (width 0.2))", "(solder_paste_margin -0.39)")).empty());
    // The arc box adds 1 nm after rounding the half width. The anchor sets the lower bound.
    const std::string arc = "(gr_arc (start 0 0) (mid 0.4 0.4) (end 0.8 0) (width 0.100001))";
    CHECK(found(custom(arc, "(solder_paste_margin -0.650001)")).empty());
    CHECK(found(custom(arc, "(solder_paste_margin -0.650002)")) == one(kPaste));
    // A plated custom pad: its hole can leave a part of it.
    const std::string body = "(options (clearance outline) (anchor rect)) (primitives (gr_line (start 0 0) (end 2 0) (width 0.2)))";
    CHECK(found(pth("custom", "(drill 1)", body, "0.5 0.5")).empty());
    CHECK(found(pth("custom", "(drill 5)", body, "0.5 0.5")) == one(kNoCopper));
    CHECK(found(npth("custom", "(drill 0.3)", body)).empty());
}

TEST_CASE("padstack: what KiCad expects of each kind of pad", "[padstack]") {
    auto prop = [](const std::string& p) { return "(property pad_prop_" + p + ")"; };
    CHECK(found(npth("rect", "(drill 0.5)", prop("fiducial_glob"))) == one("padstack ('fiducial' pads are normally plated)"));
    CHECK(found(npth("rect", "(drill 0.5)", prop("fiducial_loc"))) == one("padstack ('fiducial' pads are normally plated)"));
    CHECK(found(npth("rect", "(drill 0.5)", prop("testpoint"))) == one("padstack ('testpoint' pads are normally plated)"));
    CHECK(found(npth("rect", "(drill 0.5)", prop("heatsink"))) == one("padstack ('heatsink' pads are normally plated)"));
    CHECK(found(smd("rect", prop("castellated"))) == one("padstack ('castellated' pads are normally PTH)"));
    CHECK(found(smd("rect", prop("mechanical"))) == one("padstack ('mechanical' pads are normally PTH)"));
    CHECK(found(pth("rect", "(drill 0.5)", prop("bga"))) == one("padstack ('BGA' property is for SMD pads)"));
    const Messages pressfit = one("padstack ('press-fit' pads are normally PTH with round holes)");
    CHECK(found(smd("rect", prop("pressfit"))) == pressfit);
    CHECK(found(pth("rect", "(drill oval 0.6 0.4)", prop("pressfit"))) == pressfit);
    for (const char* p : {"fiducial_glob", "testpoint", "heatsink", "castellated", "mechanical", "pressfit"})
        CHECK(found(pth("rect", "(drill 0.5)", prop(p))).empty());
    CHECK(found(smd("rect", prop("bga"))).empty());

    CHECK(found(on("\"*.Cu\"")) == one("padstack (SMD pad has copper on both sides of the board)"));
    CHECK(found(on("\"F&B.Cu\"")) == one("padstack (SMD pad has copper on both sides of the board)"));
    const Messages mask = one("padstack (SMD pad has copper and mask layers on different sides of the board)");
    const Messages paste = one("padstack (SMD pad has copper and paste layers on different sides of the board)");
    CHECK(found(on("\"F.Cu\" \"B.Mask\"")) == mask);
    CHECK(found(on("\"B.Cu\" \"F.Mask\" \"F.Paste\"")) == mask);  // the mask first, and only it
    CHECK(found(on("\"F.Cu\" \"*.Paste\"")) == paste);
    CHECK(found(on("\"B.Cu\" \"F.Paste\"")) == paste);
    CHECK(found(on("\"B.Cu\" \"B.Mask\" \"B.Paste\"")).empty());
    const Messages inner = one("padstack (SMD pad has no outer layers)");
    CHECK(found(on("\"In1.Cu\"")) == inner);
    CHECK(found(on("\"*In.Cu\"")) == inner);
    CHECK(found(on("\"In9.Cu\"")) == inner);  // not a layer of this board
    CHECK(found(on("\"F.Paste\"")).empty());  // no copper: an opening in the stencil
    const Messages connector = one("padstack (connector pads normally have no solder paste; use a SMD pad instead)");
    CHECK(found("(pad \"1\" connect rect (at 0 0) (size 1 1) " + kFront + ")") == connector);
    CHECK(found("(pad \"1\" connect rect (at 0 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\"))").empty());
    CHECK(found("(pad \"1\" connect rect (at 0 0) (size 1 1) (layers \"B.Cu\" \"F.Paste\"))") == Messages{connector[0], paste[0]});
}

TEST_CASE("padstack: a plated pad is on every copper layer, unless its footprint has its own layers", "[padstack]") {
    const std::string inner = "(pad \"1\" thru_hole circle (at 0 0) (size 1 1) (drill 0.5) (layers \"In1.Cu\"))";
    CHECK(found(inner).empty());
    CHECK(board_with(inner).pads[0].layers == 0b1111u);
    const std::string stackup = "(stackup (layer \"F.Cu\") (layer \"In1.Cu\") (layer \"In2.Cu\") (layer \"B.Cu\"))";
    CHECK(found(inner, stackup) == one(kNoOuter));
    CHECK(board_with(inner, stackup).pads[0].layers == 0b0010u);
    CHECK(found("(pad \"1\" thru_hole circle (at 0 0) (size 1 1) (drill 0.5) (layers \"F.Mask\"))", stackup) == one(kNoOuter));
}

TEST_CASE("padstack: each layer of a padstack is checked", "[padstack]") {
    auto stack = [](const std::string& mode, const std::string& layers) { return "(padstack (mode " + mode + ") " + layers + ")"; };
    const std::string back = "(layer \"B.Cu\" (shape rect) (size 1 1))";
    // Front, inner and back are always three, whatever the file gives.
    CHECK(found(smd("rect", "(clearance -0.1) " + stack("front_inner_back", ""))) == Messages(3, kClearance));
    CHECK(found(smd("rect", "(clearance -0.1) " + stack("custom", back))) == Messages(2, kClearance));
    CHECK(found(smd("rect", "(clearance -0.1) " + stack("custom", "(layer \"In9.Cu\" (size 1 1))"))) == Messages(2, kClearance));
    // The front has the pad's own shape, not the inner one.
    const std::string small_inner = "(layer \"Inner\" (shape rect) (size 0.2 0.2)) (layer \"B.Cu\" (shape rect) (size 1 1))";
    CHECK(found(smd("rect", "(solder_mask_margin -0.5) " + stack("front_inner_back", small_inner))).size() == 1);
    // A layer starts from a round pad of size 0, not from the pad's shape.
    CHECK(found(smd("rect", stack("custom", "(layer \"B.Cu\" (shape rect))"))) == Messages{kSize, kPaste});
    CHECK(found(pth("rect", "(drill 0.5)", stack("custom", "(layer \"B.Cu\")"))) == Messages{kSize, kNoCopper, kPaste});
    // A hole of 1 nm is too small, and it takes no copper away.
    CHECK(found(pth("roundrect", "(drill 0.000001)", "(roundrect_rratio 0.2)")).size() == 1);
    // The same layer again goes on from what it was; a clearance on another layer is not used.
    CHECK(found(smd("rect", stack("custom", back + "(layer \"B.Cu\" (clearance -0.1))"))).empty());
    CHECK(found(smd("rect", stack("custom", "(layer \"F.Cu\" (clearance -0.1))"))) == one(kClearance));
    // Two layers have the fault: two findings, and both are in the report.
    const Board b = board_with(pth("circle", "(drill 0.9)",
                                   stack("custom", "(layer \"In1.Cu\" (shape circle) (size 0.8 0.8)) (layer \"B.Cu\" (shape circle) (size 0.8 0.8))")));
    Rules rules;
    const DrcResult r = run_drc(b, rules);
    CHECK(count(r, vt::kPadstack) == 2);
}

TEST_CASE("padstack: findings, their severity and the report", "[padstack]") {
    const Board b = board_with(pth("circle", "(drill 0)", "(clearance -0.1)") + smd("roundrect", "(chamfer_ratio 60)"));
    Rules rules;
    const DrcResult r = run_drc(b, rules);
    REQUIRE(r.violations.size() == 3);
    CHECK(r.violations[0].type == vt::kPadstack);
    CHECK(r.violations[0].severity == "warning");  // KiCad's default for this one
    CHECK(r.violations[1].type == vt::kPadstackInvalid);
    CHECK(r.violations[1].severity == "error");
    CHECK(r.violations[2].type == vt::kPadWithoutHole);
    CHECK(r.violations[2].severity == "error");
    CHECK(r.violations[2].pos.x == 10000000);
    CHECK_THAT(describe(b, r.violations[0]), ContainsSubstring("padstack (warning): padstack is questionable (negative local"));
    CHECK_THAT(describe(b, r.violations[1]), ContainsSubstring("padstack is not valid (corner chamfer is too large)"));
    CHECK_THAT(describe(b, r.violations[2]), ContainsSubstring("through hole pad has no hole at (10.000, 10.000)"));
    std::ostringstream os;
    write_json(os, b, rules, r, "x");
    CHECK_THAT(os.str(), ContainsSubstring("\"message\": \"(corner chamfer is too large)\""));
    rules.severities[vt::kPadstack] = "ignore";
    rules.severities[vt::kPadstackInvalid] = "warning";
    const DrcResult less = run_drc(b, rules);
    REQUIRE(less.violations.size() == 2);
    CHECK(less.violations[0].severity == "warning");
}

TEST_CASE("only editable project severities control CheckPads", "[padstack]") {
    const Board b = board_with(pth("circle", "(drill 0.000004)"));
    Rules rules;
    std::vector<std::string> notes;
    apply_project(parse_json(R"({"board":{"design_settings":{"rule_severities":{
        "padstack_invalid":"ignore","assertion_failure":"ignore","via_diameter":"warning",
        "generic_warning":"error","generic_error":"ignore","padstack":"ignore"}}}})"), rules, notes);
    CHECK(rules.severities.size() == 1);
    CHECK(rules.severity(vt::kPadstack) == "ignore");
    CHECK(count(run_drc(b, rules), vt::kPadstackInvalid) == 1);
    rules.severities[vt::kPadWithoutHole] = "ignore";
    CHECK(count(run_drc(b, rules), vt::kPadstackInvalid) == 0);
    rules.severities[vt::kPadstack] = "warning";
    CHECK(count(run_drc(b, rules), vt::kPadstackInvalid) == 1);
}

TEST_CASE("net ties check the disabled first inner layer, including the plated annulus", "[padstack]") {
    const std::string pads = R"(
        (pad 1 thru_hole circle (at 0 0) (size 2 2) (drill 0.8) (layers *.Cu *.Mask) (net 1 GND))
        (pad 2 thru_hole circle (at 5 0) (size 2 2) (drill 0.8) (layers *.Cu *.Mask) (net 2 +5V))
    )";
    auto shorts = [&](const std::string& layer, const std::string& groups, const std::string& body) {
        const Board b = board_with(body, "(net_tie_pad_groups " + groups + ") (fp_line (start 0 0.75) (end 5 0.75)"
                                  " (stroke (width 0.2)) (layer " + layer + "))", 0);
        return count(run_drc(b, Rules{}), vt::kShorting);
    };
    CHECK(shorts("In1.Cu", "1 2", pads) == 1);
    CHECK(shorts("In2.Cu", "1 2", pads) == 0);
    CHECK(shorts("In1.Cu", "1,2", pads) == 0);
    std::string smaller = pads;
    smaller.insert(smaller.find("(net 1"), "(padstack (mode custom) (layer In1.Cu (shape circle) (size 1 1))) ");
    CHECK(shorts("In1.Cu", "1 2", smaller) == 0);
}

TEST_CASE("padstack: a shape too large for the check is counted, not passed over", "[padstack]") {
    const Board b = board_with(pth("rect", "(drill 1100)", "", "1200 1200") +
                               custom("(gr_line (start 0 0) (end 2000 0) (width 0.2))"));
    CHECK_FALSE(check_pad(b.pads[0], 5000).complete);
    CHECK_FALSE(check_pad(b.pads[1], 5000).complete);
    const DrcResult r = run_drc(b, Rules{});
    CHECK(r.pads_unchecked == 2);
    std::ostringstream os;
    write_json(os, b, Rules{}, r, "x");
    CHECK_THAT(os.str(), ContainsSubstring("\"pads_not_checked\": 2, \"net_ties_not_checked\": 0"));
    // With both editable types ignored nothing is checked, so nothing is left undecided.
    Rules off;
    for (const char* t : {vt::kPadstack, vt::kPadstackInvalid}) off.severities[t] = "ignore";
    CHECK(run_drc(b, off).pads_unchecked == 2);
    off.severities[vt::kPadWithoutHole] = "ignore";
    CHECK(run_drc(b, off).pads_unchecked == 0);
    // A shape that is read as another one can't answer KiCad's question.
    const Board round = board_with(custom("(gr_rect (start 0 0) (end 1 1) (radius 0.1) (width 0) (fill yes))"));
    CHECK_FALSE(check_pad(round.pads[0], 5000).complete);
}

TEST_CASE("padstack: the project's max error, and KiCad's limits for it", "[padstack]") {
    auto read = [](const std::string& v) {
        Rules r;
        std::vector<std::string> notes;
        apply_project(parse_json("{\"board\": {\"design_settings\": {\"rules\": {\"max_error\": " + v + "}}}}"), r, notes);
        return r.max_error;
    };
    CHECK(read("0.02") == 20000);
    CHECK(read("0.0001") == 100);
    CHECK(read("0.00005") == 5000);
    CHECK(read("2") == 5000);
    // Two discs whose polygons touch only when the polygons are close to round.
    const std::string discs = "(gr_circle (center 0.79 0) (end 1.19 0) (width 0) (fill yes))";
    const Board b = board_with(smd("custom", "(options (anchor circle)) (primitives " + discs + ")", kFront, "0.8 0.8"));
    CHECK(check_pad(b.pads[0], 1000).found.empty());
    CHECK(check_pad(b.pads[0], 100000).found.size() == 1);
}

TEST_CASE("a negative clearance override leaves only the board minimum", "[padstack][drc]") {
    // KiCad: any override that isn't 0 replaces the net class, and is raised to the minimum.
    auto gaps = [](const std::string& own, const std::string& other, double minimum) {
        Pcb p;
        auto at = [](double x, const std::string& net, const std::string& c) {
            return "(footprint \"T\" (layer \"F.Cu\") (at " + std::to_string(x) + " 0) (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net " +
                   net + ") " + c + "))";
        };
        p.raw(at(0, "1", own)).raw(at(1.08, "2", other)).segment(-0.68, -1, -0.68, 1, 0.2, "F.Cu", "+5V");
        Rules r;
        r.min_clearance = minimum;
        return count(run_drc(read_board(p.str()), r), vt::kClearance);
    };
    CHECK(gaps("", "", 0) == 2);  // 0.08 mm on both sides, against the class's 0.2 mm
    CHECK(gaps("(clearance -0.1)", "", 0) == 0);
    CHECK(gaps("(clearance -0.1)", "", 0.1e6) == 2);
    CHECK(gaps("(clearance -0.1)", "(clearance 0.3)", 0) == 1);  // the larger of the two
    CHECK(gaps("", "(clearance -0.2)", 0) == 1);
}

namespace {

std::string tie_pads(const std::string& a = "1", const std::string& b = "2", const std::string& layers = "(layers \"F.Cu\")") {
    return "(pad \"" + a + "\" smd rect (at 0 0) (size 1 1) " + layers + " (uuid \"p1\")) (pad \"" + b +
           "\" smd rect (at 2 0) (size 1 1) (layers \"F.Cu\") (uuid \"p2\"))";
}
std::string bar(const std::string& layer = "F.Cu", const std::string& from = "0 0", const std::string& to = "2 0") {
    return "(fp_line (start " + from + ") (end " + to + ") (stroke (width 0.2)) (layer \"" + layer + "\") (uuid \"bar\"))";
}
const std::string kApart = "(net_tie_pad_groups \"1\" \"2\")";

// Each short of the one footprint, as "item first-pad pad".
Messages ties(const std::string& body, const std::string& groups = kApart, const std::string& at = "") {
    const Board b = read_board(Pcb(true, 2).raw("(footprint \"T\" (layer \"F.Cu\") (at 10 10 " + at + ") " + groups + " " + body + ")").str());
    const Footprint& f = b.footprints.at(0);
    std::vector<std::uint64_t> copper;
    for (const Pad& p : b.pads) copper.push_back(p.layers);
    const TieShorts t = check_net_tie(b, f, copper, 5000);
    CHECK(t.complete);
    Messages out;
    for (const TieShort& s : t.found) {
        std::string item = "-";
        if (s.copper) item = s.copper->kind == ItemKind::Zone ? "zone" : b.net_tie_copper.at(static_cast<std::size_t>(s.copper->index)).uuid;
        out.push_back(item + " " + b.pads.at(static_cast<std::size_t>(s.first_pad)).number + " " + b.pads.at(static_cast<std::size_t>(s.pad)).number);
    }
    return out;
}

}  // namespace

TEST_CASE("net ties: drawn copper that joins pads of no common group", "[padstack][net_tie]") {
    CHECK(ties(tie_pads() + bar(), "(net_tie_pad_groups \"1,2\")").empty());
    CHECK(ties(tie_pads() + bar()) == one("bar 1 2"));
    CHECK(ties(tie_pads("1", "3") + bar(), "(net_tie_pad_groups \"1,2\")") == one("bar 1 3"));
    CHECK(ties(tie_pads("3", "3") + bar(), "(net_tie_pad_groups \"1,2\")") == one("bar 3 3"));  // in no group: never allowed
    CHECK(ties(tie_pads() + bar("F.Cu", "0 0", "1 0")).empty());  // reaches one pad only
    CHECK(ties(tie_pads() + bar("F.Cu", "0.6 0", "1.4 0")) == one("bar 1 2"));   // touches both
    CHECK(ties(tie_pads() + bar("F.Cu", "0.61 0", "1.4 0")).empty());
    CHECK(ties(tie_pads() + bar("B.Cu")) == one("bar 1 2"));     // KiCad doesn't ask for the pads' layers
    CHECK(ties(tie_pads() + bar("In1.Cu")) == one("bar 1 2"));
    CHECK(ties(tie_pads() + bar("In2.Cu")).empty());             // and only looks at these three
    CHECK(ties(tie_pads() + bar() + bar("B.Cu")).size() == 2);
    CHECK(ties(tie_pads()).empty());
    CHECK(ties(tie_pads() + bar() + "(pad \"3\" smd rect (at 1 0) (size 0.1 0.1) (layers \"F.Cu\"))", "(net_tie_pad_groups \"1\" \"2,3\")") ==
          Messages{"bar 1 2", "bar 1 3"});
}

TEST_CASE("net ties: every kind of drawn copper", "[padstack][net_tie]") {
    const std::string end = " (layer \"F.Cu\") (uuid \"g\"))";
    const std::string solid = " (stroke (width 0.2)) (fill yes)", open = " (stroke (width 0.2)) (fill no)";
    const Messages g = one("g 1 2");
    CHECK(ties(tie_pads() + "(fp_rect (start 0 -0.2) (end 2 0.2)" + solid + end) == g);
    CHECK(ties(tie_pads() + "(fp_rect (start 0 -1) (end 2 1)" + open + end) == g);
    CHECK(ties(tie_pads() + "(fp_rect (start 0 -0.2) (end 2 0.2)" + solid + end, kApart, "30") == one("- 1 2"));  // a polygon now: see below
    CHECK(ties(tie_pads() + "(fp_circle (center 1 0) (end 4 0)" + open + end) == g);  // round both, and touches neither
    CHECK(ties(tie_pads() + "(fp_circle (center 1 0) (end 2 0)" + solid + end) == g);
    CHECK(ties(tie_pads() + "(fp_poly (pts (xy 0 0) (xy 2 0) (xy 1 1.5)) (stroke (width 0)) (fill yes)" + end) == g);
    // The nearest point is on KiCad's polygon, which is outside the shape by its error: it names no graphic.
    CHECK(ties(tie_pads() + "(fp_poly (pts (xy 0.3 0) (xy 1.7 0) (xy 1 1.5)) (stroke (width 0.2)) (fill yes)" + end) == one("- 1 2"));
    CHECK(ties(tie_pads() + "(fp_arc (start 0 0) (mid 1 -1) (end 2 0) (stroke (width 0.2))" + end) == one("- 1 2"));
    const std::string fill = "(filled_polygon (layer \"F.Cu\") (pts (xy 10 9.9) (xy 12 9.9) (xy 12 10.1) (xy 10 10.1)))";
    const std::string zone = "(zone (net 1) (layer \"F.Cu\") (filled_areas_thickness no) (polygon (pts (xy 10 9.9) (xy 12 9.9) (xy 12 10.1) (xy 10 10.1))) " + fill + ")";
    CHECK(ties(tie_pads() + zone) == one("zone 1 2"));
    // KiCad asks each graphic for the point, whatever its layer: here the one behind it.
    const std::string front = tie_pads() + "(fp_poly (pts (xy 0.3 0) (xy 1.7 0) (xy 1 1.5)) (stroke (width 0.2)) (fill yes)" + end;
    const std::string behind = " (stroke (width 0)) (fill yes) (layer \"B.Cu\") (uuid \"u\"))";
    for (const char* shape : {"(fp_rect (start -5 -5) (end 7 5)", "(fp_circle (center 1 0) (end 6 0)", "(fp_poly (pts (xy -5 -5) (xy 7 -5) (xy 7 5) (xy -5 5))"}) {
        CAPTURE(shape);
        CHECK(ties(front + shape + behind) == Messages{"u 1 2", "u 1 2"});
    }
    // A keepout is no copper.
    CHECK(ties(tie_pads() + "(zone (net 0) (layer \"F.Cu\") (keepout (tracks not_allowed)) (polygon (pts (xy 10 9) (xy 12 9) (xy 12 11))))").empty());
    // Plated pads without copper on the layer count as their holes.
    const std::string holes = "(pad \"1\" thru_hole circle (at 0 0) (size 1 1) (drill 0.5) (layers \"*.Cu\")) "
                              "(pad \"2\" thru_hole circle (at 2 0) (size 1 1) (drill 0.5) (layers \"*.Cu\"))";
    const Board b = read_board(Pcb(true, 2).raw("(footprint \"T\" (layer \"F.Cu\") (at 0 0) " + kApart + holes + bar("In1.Cu", "0.4 0", "1.6 0") + ")").str());
    CHECK(check_net_tie(b, b.footprints[0], {0b1111, 0b1111}, 5000).found.size() == 1);
    CHECK(check_net_tie(b, b.footprints[0], {0b1001, 0b1001}, 5000).found.empty());
    // An unplated pad has its shape on each layer, also with no copper there (kicad-cli 10.0.9).
    const std::string unplated = "(pad \"\" np_thru_hole circle (at 2 0) (size 1 1) (drill 0.4) (layers \"*.Mask\"))";
    CHECK(ties("(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\"))" + unplated + bar("F.Cu", "0 0", "1.5 0")) == one("bar 1 "));
}

TEST_CASE("net ties: a board with one or two copper layers gives each short once", "[padstack][net_tie]") {
    // KiCad 10.0.9 does not open a file with one copper layer. HyperDRC does.
    for (const char* back : {"", "(2 \"B.Cu\" signal)"}) {
        CAPTURE(back);
        const Board b = read_board("(kicad_pcb (version 20241229) (generator \"x\") (layers (0 \"F.Cu\" signal) " + std::string(back) +
                                   " (25 \"Edge.Cuts\" user)) (net 0 \"\") (footprint \"T\" (layer \"F.Cu\") (at 10 10) " + kApart +
                                   tie_pads() + bar() + "))");
        REQUIRE(b.copper_layers.size() == (*back ? 2 : 1));
        const TieShorts t = check_net_tie(b, b.footprints.at(0), {1, 1}, 5000);
        CHECK(t.complete);
        CHECK(t.found.size() == 1);
        CHECK(count(run_drc(b, Rules{}), vt::kShorting) == 1);
    }
}

TEST_CASE("net ties: when a footprint is one", "[padstack][net_tie]") {
    auto tie = [](const std::string& groups) { return board_with(tie_pads(), groups).footprints[0].net_tie; };
    CHECK_FALSE(tie(""));
    CHECK_FALSE(tie("(net_tie_pad_groups \"\")"));
    CHECK(tie("(net_tie_pad_groups \",\")"));  // text, though no pad number
    CHECK(tie("(net_tie_pad_groups \"1, 2\")"));
    CHECK(board_with(tie_pads() + bar()).net_tie_copper.empty());
}

TEST_CASE("net ties: the finding, and copper that can't be checked", "[padstack][net_tie]") {
    const Board b = board_with(tie_pads() + bar(), kApart);
    const DrcResult r = run_drc(b, Rules{});
    CHECK(r.net_ties_unchecked == 0);
    REQUIRE(count(r, vt::kShorting) == 1);
    const Violation& v = r.violations[0];
    REQUIRE(v.items.size() == 3);
    CHECK(v.items[0].kind == ItemKind::Graphic);
    CHECK(std::string(kind_name(v.items[0].kind)) == "graphic");
    CHECK(v.layer == 0);
    CHECK_THAT(describe(b, v), ContainsSubstring("net-tie copper joins pads that no net-tie group allows on F.Cu"));
    CHECK_THAT(describe(b, v), ContainsSubstring("fp_line"));
    std::ostringstream os;
    write_json(os, b, Rules{}, r, "x");
    CHECK_THAT(os.str(), ContainsSubstring("{\"kind\": \"graphic\", \"net\": \"\", \"layer\": \"F.Cu\", \"uuid\": \"bar\""));
    auto unchecked = [](const std::string& extra) { return run_drc(board_with(tie_pads() + bar() + extra, kApart), Rules{}).net_ties_unchecked; };
    CHECK(unchecked("(fp_text user \"X\" (at 0 0) (layer \"F.Cu\"))") == 1);
    CHECK(unchecked("(fp_curve (pts (xy 0 0) (xy 1 1) (xy 2 1) (xy 2 0)) (stroke (width 0.2)) (layer \"F.Cu\"))") == 1);
    CHECK(unchecked("(fp_arc (start 0 0) (end 1 0) (angle 90) (width 0.2) (layer \"F.Cu\"))") == 1);
    CHECK(unchecked("(fp_line (start 0 0) (end 2000 0) (stroke (width 0.2)) (layer \"F.Cu\"))") == 1);
    CHECK(unchecked("(fp_text user \"X\" (at 0 0) (layer \"F.SilkS\"))") == 0);
    // KiCad grows the zone fills of an older file, unless the file says no.
    auto zone = [](const std::string& more) {
        return "(zone (net 1) (layer \"F.Cu\") (min_thickness 0.2) " + more + " (polygon (pts (xy 0 0) (xy 1 0) (xy 1 1))) " +
               "(filled_polygon (layer \"F.Cu\") (pts (xy 0 0) (xy 1 0) (xy 1 1))))";
    };
    CHECK(unchecked(zone("")) == 1);
    CHECK(unchecked(zone("(filled_areas_thickness no)")) == 0);
    Rules off;
    off.severities[vt::kShorting] = "ignore";
    const DrcResult none = run_drc(board_with(tie_pads() + bar() + "(fp_text user \"X\" (at 6 0) (layer \"F.Cu\"))", kApart), off);
    CHECK(none.violations.empty());
    CHECK(none.net_ties_unchecked == 0);
}

TEST_CASE("footprints: the declared type and the types of the pads", "[footprint]") {
    const auto surface = smd("rect"), plated = pth("circle", "(drill 0.5)");
    const std::string expect_tht = "(expected 'Through hole'; actual 'SMD')";
    const std::string expect_smd = "(expected 'SMD'; actual 'Through hole')";
    Rules rules;
    CHECK(rules.severity(vt::kFootprintTypeMismatch) == "ignore");
    CHECK(count(run_drc(board_with(plated, "(attr smd)"), rules), vt::kFootprintTypeMismatch) == 0);
    rules.severities[vt::kFootprintTypeMismatch] = "warning";
    auto mismatch = [&](const std::string& attr, const std::string& pads) {
        const auto b = board_with(pads, "(attr " + attr + ")");
        const auto result = run_drc(b, rules);
        CHECK(count(result, vt::kFootprintTypeMismatch) <= 1);
        for (const auto& v : result.violations)
            if (v.type == vt::kFootprintTypeMismatch) {
                CHECK(v.severity == "warning");
                CHECK_THAT(describe(b, v), ContainsSubstring("Footprint component type doesn't match footprint pads"));
                return v.message;
            }
        return std::string{};
    };
    for (const auto& pads : {std::string{}, surface, plated, surface + plated, plated + surface}) {
        CAPTURE(pads);
        CHECK(mismatch("", pads).empty());
        CHECK(mismatch("board_only exclude_from_bom", pads).empty());
        CHECK(mismatch("smd", pads) == (pads.find("thru_hole") != std::string::npos ? expect_tht : ""));
        CHECK(mismatch("through_hole", pads) == (pads == surface ? expect_smd : ""));
    }
    CHECK(mismatch("smd exclude_from_bom", plated) == expect_tht);
    CHECK(mismatch("through_hole board_only dnp", surface) == expect_smd);
    CHECK(mismatch("smd through_hole", plated) == expect_tht);
    CHECK(mismatch("smd through_hole", surface) == "(expected 'SMD'; actual 'SMD')");
    CHECK(mismatch("through_hole", "(pad 1 smd rect (size 1 1))") == expect_smd);
    CHECK(mismatch("through_hole", on("\"F.Paste\"")).empty());
    CHECK(mismatch("through_hole", on("\"In1.Cu\"")) == expect_smd);
    CHECK(mismatch("through_hole", "(pad 5 connect rect (size 1 1) (layers F.Cu))").empty());
    CHECK(mismatch("smd", npth("circle", "(drill 0.5)")).empty());
    CHECK(mismatch("smd", pth("circle", "(drill 0)")) == expect_tht);
    for (const std::string property : {"fiducial_glob", "fiducial_loc", "heatsink", "castellated", "mechanical"}) {
        CAPTURE(property);
        const auto prop = "(property pad_prop_" + property + ")";
        CHECK(mismatch("smd", surface + pth("circle", "(drill 0.5)", prop)).empty());
        CHECK(mismatch("through_hole", smd("rect", prop)).empty());
    }
    for (const std::string property : {"pad_prop_bga", "pad_prop_testpoint", "pad_prop_pressfit", "pad_prop_mechanical none"}) {
        CAPTURE(property);
        CHECK(mismatch("through_hole", smd("rect", "(property " + property + ")")) == expect_smd);
    }
}

TEST_CASE("footprints: legacy files can imply a through-hole attribute", "[footprint]") {
    auto legacy = [](const std::string& version, const std::string& attr) {
        std::string text = Pcb().raw("(module \"T\" (layer F.Cu) " + attr + ")").str();
        text.replace(text.find("20241229"), 8, version);
        return read_board(text).footprints.at(0).has_attribute("through_hole");
    };
    CHECK(legacy("20200825", ""));
    CHECK(legacy("20200825", "(attr allow_missing_courtyard)"));
    CHECK_FALSE(legacy("20200825", "(attr virtual)"));
    CHECK_FALSE(legacy("20200826", ""));
}

TEST_CASE("footprints: KiCad checks each distinct group number once, even with shorts disabled", "[footprint]") {
    const auto b = read_board(Pcb(true, 2).raw(R"((footprint "T" (layer "B.Cu") (at 3 4) (uuid "f")
        (attr board_only) (attr through_hole)
        (net_tie_pad_groups " 1, X , ,1,Z,X " "A\\,B, Z") (net_tie_pad_groups "1,Y")
        (pad "1" smd rect (size 1 1) (layers "B.Cu"))
        (pad "A,B" smd rect (size 1 1) (at 2 0) (layers "B.Cu"))))").str());
    Rules rules;
    rules.severities[vt::kShorting] = "ignore";
    rules.severities[vt::kFootprintTypeMismatch] = "error";
    const auto result = run_drc(b, rules);
    REQUIRE(result.violations.size() == 4);
    for (const auto& v : result.violations) {
        REQUIRE(v.items.size() == 1);
        CHECK(v.items[0].kind == ItemKind::Footprint);
        CHECK(v.items[0].index == 0);
        CHECK(v.pos.x == 3e6);
        CHECK(v.pos.y == 4e6);
        CHECK(v.layer == 3);
        CHECK(v.severity == "error");
    }
    for (std::size_t i = 0; i < 3; ++i) {
        const auto& v = result.violations[i];
        CHECK(v.type == vt::kFootprint);
        CHECK(v.message == std::string("(net-tie pad group contains unknown pad number ") + "XYZ"[i] + ")");
        CHECK_THAT(describe(b, v), ContainsSubstring("Footprint is not valid"));
    }
    CHECK(result.violations.back().type == vt::kFootprintTypeMismatch);
    rules.severities[vt::kFootprint] = "ignore";
    CHECK(run_drc(b, rules).violations.size() == 1);
    CHECK(count(run_drc(board_with("", "(net_tie_pad_groups \"X\")"), Rules{}), vt::kFootprint) == 1);
    const auto scaled = board_with(smd("rect"), "(transform (scale 2 2)) (net_tie_pad_groups \"1\")");
    CHECK(scaled.incomplete_geometry);
    CHECK(count(run_drc(scaled, Rules{}), vt::kFootprint) == 0);
}

TEST_CASE("the front padstack layer can set the radius of a chamfered pad", "[padstack][annular]") {
    auto read = [](const std::string& ratio) {
        return board_with(R"((pad "1" thru_hole circle (at 0 0 45) (size 0.7 0.7) (drill 1.2) (layers "*.Cu")
            (padstack (mode custom) (layer "F.Cu" (shape roundrect) (size 0.7 0.7) )" + ratio +
            R"( (chamfer_ratio 0.4515) (chamfer top_right bottom_right bottom_left)))))");
    };
    const auto b = read("(roundrect_rratio 0.0144)");
    const auto& p = b.pads.at(0);
    CHECK(p.corner_ratio == 0.0144);
    CHECK(pad_annulus(p, p.geoms.at(0), 5000) == 109952);
    CHECK(read("(roundrect_rratio 0)").pads.at(0).geoms.at(0).rratio == 0);
    CHECK(read("").pads.at(0).geoms.at(0).rratio == 0.25);
}

TEST_CASE("pad_annulus: 45-degree rotated trapezoid and custom pads match KiCad integer rounding", "[padstack][annular]") {
    // Seed 104064958: 45-degree trapezoid (1 x 0.7 mm, delta 0 x 0.2 mm, 0.2 mm drill) gives
    // 249,999 nm (1 nm below 0.25 mm) in KiCad 10.0.9's board-coordinate integer polygon.
    const Board trap = read_board(Pcb().raw(
        R"((footprint "J39" (layer "B.Cu") (at 14.853451 44.651575 45)
            (pad "1" thru_hole trapezoid (at 0 0 45) (size 1 0.7) (drill 0.2) (layers "*.Cu" "*.Mask") (rect_delta 0 0.2))))").str());
    const auto trap_w = pad_annulus(trap.pads.at(0), trap.pads[0].geoms[0], 5000);
    REQUIRE(trap_w.has_value());
    CHECK(*trap_w == 249999.0);

    // Seed 104062232: 45-degree custom pad (rect anchor 0.9 x 1.4 mm, oval drill 0.7 x 0.46 mm)
    // gives 99,999 nm (1 nm below 0.10 mm) in KiCad 10.0.9.
    const Board cust = read_board(Pcb().raw(
        R"((footprint "D52" (layer "B.Cu") (at 45 15 45)
            (pad "1" thru_hole custom (at 0 0 45) (size 0.9 1.4) (drill oval 0.7 0.46) (layers "F&B.Cu" "*.Mask")
                 (options (clearance outline) (anchor rect))
                 (primitives (gr_line (start 1.2 1.135253) (end -1.5 0.8) (width 0.245303))))))").str());
    const auto cust_w = pad_annulus(cust.pads.at(0), cust.pads[0].geoms[0], 5000);
    REQUIRE(cust_w.has_value());
    CHECK(*cust_w == 99999.0);

    // Coordinates beyond the signed 64-bit safe range fail closed (nullopt) rather than overflowing.
    const Board far = read_board(Pcb().raw(
        R"((footprint "F1" (layer "F.Cu") (at 3000 0 0)
            (pad "1" thru_hole trapezoid (at 0 0 0) (size 1 0.7) (drill 0.2) (layers "*.Cu") (rect_delta 0 0.2))))").str());
    CHECK_FALSE(pad_annulus(far.pads.at(0), far.pads[0].geoms[0], 5000).has_value());
}

TEST_CASE("padstack: custom pad with bridged self-intersecting polygon resolves to one polygon", "[padstack]") {
    // Seed 104062478: a filled self-intersecting gr_poly whose opposite-winding lobe is bridged by
    // an unfilled gr_poly stroke resolves to one outline in KiCad 10.0.9 (no padstack_invalid).
    const std::string prim1 = "(gr_poly (pts (xy 1.21 1.247009) (xy 1.077909 0.8) (xy -1.4 -0.6) (xy -0.1 -1.2)) (width 0.2) (fill no))";
    const std::string prim2 = "(gr_poly (pts (xy 0.91 -0.476934) (xy -0.72 -1.14012) (xy -0.7 -0.58) (xy -0.169562 -1.25) (xy 0.79 0.7)) (width 0) (fill yes))";
    auto check_prims = [&](const std::string& prims) {
        const Board b = read_board(Pcb().raw(
            "(footprint \"D64\" (layer \"F.Cu\") (at 25 35 46.5) (pad \"\" np_thru_hole custom (at 0 0 46.5) (size 1.2 1.1) "
            "(drill 0.6 (offset 0.5 0.6)) (layers \"F.Cu\") (options (clearance outline) (anchor circle)) (primitives " +
            prims + ")))").str());
        return check_pad(b.pads.at(0), 5000);
    };
    const auto both = check_prims(prim1 + " " + prim2);
    CHECK(both.complete);
    CHECK(std::none_of(both.found.begin(), both.found.end(), [](const auto& f) { return std::string_view(f.type) == vt::kPadstackInvalid; }));
    // Without the bridging stroke, the self-intersecting polygon splits into more than one outline.
    const auto alone = check_prims(prim2);
    CHECK(alone.complete);
    CHECK(std::any_of(alone.found.begin(), alone.found.end(), [](const auto& f) { return std::string_view(f.type) == vt::kPadstackInvalid; }));

    // Seed 159: a self-intersecting gr_poly whose opposite-winding sliver keeps one vertex
    // strictly inside the enclosing hole remains a second outline (padstack_invalid).
    const Board s159 = read_board(Pcb().raw(
        R"((footprint "D34" (layer "F.Cu") (at 15 35 45)
            (pad "" np_thru_hole custom (at 0 0 45) (size 1.344747 0.336266) (drill oval 0.3 0.31 (offset 0.24 -0.45))
                 (layers "F.Cu") (options (clearance outline) (anchor rect))
                 (primitives
                     (gr_poly (pts (xy 0.8 -0.880218) (xy -1.065631 -0.65) (xy -1.4 -1.4)) (width 0) (fill no))
                     (gr_rect (start -1.243108 0.76) (end -0.2 -0.59) (width 0.2) (fill yes))
                     (gr_poly (pts (xy -0.51 -0.75) (xy 0.104843 -1.333834) (xy 0.449737 0.4) (xy -0.7 -1.02)) (width 0) (fill yes))))))").str());
    const auto r159 = check_pad(s159.pads.at(0), 5000);
    CHECK(r159.complete);
    CHECK(std::any_of(r159.found.begin(), r159.found.end(), [](const auto& f) { return std::string_view(f.type) == vt::kPadstackInvalid; }));
}

TEST_CASE("net ties: the witness can miss the stroke by one nanometre", "[padstack][net_tie]") {
    // Seed 104061684. In KiCad 10.0.9 the nearest point on the front outline
    // misses its stroke. The back polygon contains it.
    const Board b = read_board(Pcb().raw(R"((footprint "T" (layer "F.Cu") (at 15 55 30)
        (net_tie_pad_groups "1" "2")
        (fp_poly (pts (xy -1.404525 -0.1) (xy 0.9 -1.73) (xy -1.15 1.359531) (xy -0.5 1.2))
                 (stroke (width 0.1)) (fill no) (layer "F.Cu") (uuid "front"))
        (fp_poly (pts (xy -1.2 0.6) (xy 0.4 1.55) (xy -1.2 -0.39) (xy -0.03357 -0.3))
                 (stroke (width 0)) (fill no) (layer "B.Cu") (uuid "back"))
        (pad "1" smd circle (at -1.682156 -0.320391 30) (size 0.615233 0.860992) (layers "F.Cu"))
        (pad "2" thru_hole oval (at 0.064025 0.208188 30) (size 0.897353 0.947392) (drill 0.250001) (layers "*.Cu"))))").str());
    const auto shorts = check_net_tie(b, b.footprints.at(0), {1, 3}, 5000);
    REQUIRE(shorts.complete);
    REQUIRE(shorts.found.size() == 1);
    const auto& hit = shorts.found.front();
    CHECK(hit.pos.x == 13880986);
    CHECK(hit.pos.y == 55176202);
    REQUIRE(hit.copper);
    CHECK(b.net_tie_copper.at(static_cast<std::size_t>(hit.copper->index)).uuid == "back");
}

TEST_CASE("a pad outside the integer range has no estimated annulus", "[padstack][annular]") {
    Rules r;
    r.min_annular = 500000;
    const auto b = board_with(pth("trapezoid", "(drill 0.2)", "(rect_delta 0 0.2)"));
    CHECK(count(run_drc(b, r), vt::kAnnular) == 1);
    Board far = b;
    far.pads[0].at.x = 1.1e9;
    const auto res = run_drc(far, r);
    CHECK(res.pads_unchecked == 1);
    CHECK(count(res, vt::kAnnular) == 0);
    const auto tie = board_with(tie_pads() + bar(), kApart);
    Board arc = board_with(tie_pads() + R"((fp_arc (start 0 0) (mid 1 -1) (end 2 0) (width 0.2) (layer "F.Cu")))", kApart);
    arc.graphics.at(0).geom.arc_centre.reset();
    CHECK_FALSE(check_net_tie(arc, arc.footprints.at(0), {1, 1}, 5000).complete);
    Board distant = tie;
    distant.pads[1].at.y = -1.1e9;
    CHECK_FALSE(check_net_tie(distant, distant.footprints.at(0), {1, 1}, 5000).complete);
}

TEST_CASE("trapezoid and drill half sizes round odd nanometres up", "[padstack][annular]") {
    const Board b = board_with(R"(
        (pad "1" thru_hole trapezoid (at 0 0) (size 1 0.7) (drill 0.400001) (layers "*.Cu") (rect_delta 0 0.2))
        (pad "2" thru_hole trapezoid (at 3 0) (size 1 0.700001) (drill 0.400001) (layers "*.Cu") (rect_delta 0 0.2)))");
    REQUIRE(b.pads.size() == 2);
    CHECK(pad_annulus(b.pads[0], b.pads[0].geoms[0], 5000) == 149999);
    CHECK(pad_annulus(b.pads[1], b.pads[1].geoms[0], 5000) == 150000);
}

TEST_CASE("net ties: a hit at exactly the reach depends on the fill", "[padstack][net_tie]") {
    const std::string filled = R"((fp_rect (start 1.000001 -1) (end 1.4 1)
        (stroke (width 0)) (fill yes) (layer "B.Cu") (uuid "rect")))";
    const std::string stroke = R"((fp_poly (pts (xy 1.100001 -1) (xy 1.3 -1) (xy 1.3 1) (xy 1.100001 1))
        (stroke (width 0.2)) (fill no) (layer "B.Cu") (uuid "poly")))";
    CHECK(ties(tie_pads() + filled + bar()) == one("bar 1 2"));
    CHECK(ties(tie_pads() + stroke + bar()) == one("poly 1 2"));
}

TEST_CASE("net ties: KiCad's integer witnesses on unfilled copper", "[padstack][net_tie]") {
    // Reduced from the original nightly boards. Each first witness misses all
    // graphics by KiCad's 1 nm hit test. The second on 104062543 hits its polygon.
    auto check = [](const std::string& footprint, Vec pos, bool second = false) {
        const Board b = read_board(Pcb().raw(footprint).str());
        std::vector<std::uint64_t> copper;
        for (const Pad& p : b.pads) copper.push_back(p.layers);
        const auto shorts = check_net_tie(b, b.footprints.at(0), copper, 5000);
        REQUIRE(shorts.complete);
        REQUIRE(shorts.found.size() == (second ? 2u : 1u));
        CHECK(shorts.found[0].pos.x == pos.x);
        CHECK(shorts.found[0].pos.y == pos.y);
        CHECK_FALSE(shorts.found[0].copper);
        if (second) CHECK(shorts.found[1].copper);
    };
    // 104099818. The placed centre puts the witness 37 nm outside the arc.
    check(R"((footprint "T1" (layer "F.Cu") (at 75 15 242)
        (net_tie_pad_groups "1" "2")
        (fp_arc (start -1.8 -0.369097) (mid -0.088257 0.1) (end -0.75 -1.35)
            (stroke (width 0.1)) (layer "F.Cu"))
        (fp_line (start 0.8 -0.874406) (end -1.85 -0.339204) (stroke (width 0.1)) (layer "F.Cu"))
        (pad "1" smd circle (at -1.65923 0.356028 242) (size 0.574873 0.574873) (layers "F.Cu"))
        (pad "2" smd circle (at 0.00301 -0.377344 242) (size 0.959094 0.959094) (layers "F.Cu"))))", {74875985, 14036177});
    // 104060704
    check(R"((footprint "fuzz:T41" (layer "F.Cu") (at 65 25 189.9)
        (net_tie_pad_groups "1" "2" "X,X")
        (fp_poly (pts (xy -1.43 -1) (xy -1.4 0.4) (xy -1.123697 -1.57) (xy 0.970797 0.711359) (xy 1.16 -0.7))
            (stroke (width 0.2)) (fill no) (layer "F.Cu"))
        (fp_arc (start -0.21 0.8) (mid -0.6 1.6) (end -1.6 -1.2)
            (stroke (width 0.4)) (layer "F.Cu"))
        (fp_poly (pts (xy -1.06 -0.41) (xy 0.6 -0.05) (xy 0.05 1.55) (xy -0.36 -0.1) (xy -1.46 -0.07))
            (stroke (width 0.3)) (fill no) (layer "F.Cu"))
        (pad "1" thru_hole circle (at -1.643793 0.27689 189.9) (size 0.811995 0.733842) (drill 0.250001) (layers "*.Cu" "*.Mask"))
        (pad "2" smd rect (at 0.097529 0.009583 189.9) (size 0.98409 1.032385) (layers "F.Cu" "F.Mask"))))", {65753265, 24806221});
    // 104062360
    check(R"((footprint "fuzz:T32" (layer "F.Cu") (at 55 35 0)
        (net_tie_pad_groups "1" "2,3" "X,X")
        (fp_line (start 0.2 -1.3) (end -0.79 1.749301)
            (stroke (width 0.1)) (layer "F.Cu"))
        (fp_poly (pts (xy 1.503446 -1.8) (xy 0.8 -1.1) (xy -0.39 -0.5) (xy -1.6 0.9))
            (stroke (width 0)) (fill no) (layer "F.Cu"))
        (pad "1" thru_hole circle (at -1.509461 0.002704 0) (size 0.987965 0.96626) (drill 0.250001) (layers "*.Cu" "*.Mask"))
        (pad "2" thru_hole roundrect (at 0.142774 -0.13239 0) (size 0.575591 0.64945) (drill 0.250001) (layers "*.Cu" "*.Mask") (roundrect_rratio 0.25))
        (pad "3" smd circle (at 1.804625 -0.010221 0) (size 0.892574 0.689385) (layers "F.Cu" "F.Mask"))))", {54231456, 34861519});
    // 104062543
    check(R"((footprint "fuzz:T64" (layer "F.Cu") (at 5 45 0)
        (net_tie_pad_groups "1" "2" "X,X")
        (fp_poly (pts (xy 1.86 -0.475094) (xy -0.160032 -0.1) (xy 1 -1.4) (xy -1.893091 1.3))
            (stroke (width 0.05)) (fill no) (layer "F.Cu"))
        (pad "1" thru_hole roundrect (at -1.637545 0.211603 0) (size 1.097031 0.945199) (drill 0.250001) (layers "*.Cu" "*.Mask") (roundrect_rratio 0.25))
        (pad "2" smd circle (at 0.015995 -0.334039 0) (size 0.608615 0.649974) (layers "F.Cu" "F.Mask"))
        (pad "3" smd roundrect (at 1.819121 0.14761 0) (size 0.827629 1.025194) (layers "F.Cu" "F.Mask") (roundrect_rratio 0.1))))", {4347318, 45108181}, true);
    // 104062579
    check(R"((footprint "fuzz:T69" (layer "F.Cu") (at 75 35 106.4)
        (net_tie_pad_groups "1,2" "X,X")
        (fp_poly (pts (xy 0.5 -1.81) (xy 0.1 0.1) (xy -1.05 -0.28) (xy 1 1.07) (xy 0.2 1.2) (xy 1.6 0.7) (xy -1.05 -1.5))
            (stroke (width 0.105282)) (fill no) (layer "F.Cu"))
        (fp_rect (start -1.1 -1.8) (end -0.5 -0.545732)
            (stroke (width 0.3)) (fill yes) (layer "F.Cu"))
        (pad "1" thru_hole oval (at -1.688126 -0.32858 106.4) (size 0.544258 0.625949) (drill 0.250001) (layers "*.Cu" "*.Mask"))
        (pad "2" smd rect (at 0.145843 0.099015 106.4) (size 0.590168 1.019998) (layers "F.Cu" "F.Mask"))
        (pad "3" thru_hole oval (at 1.785308 0.23206 106.4) (size 0.516869 1.006845) (drill 0.250001) (layers "*.Cu" "*.Mask"))))", {74843322, 34008515});
    // 104062984
    check(R"((footprint "fuzz:T63" (layer "B.Cu") (at 65 5 64.3)
        (net_tie_pad_groups "1" "2,3" "X,X")
        (fp_poly (pts (xy 1.27 -1.45) (xy -0.250966 0.8) (xy -0.62 1.36) (xy -1.7 -1) (xy -1.5 0.2) (xy 1.35 -1.7) (xy -0.9 -0.2))
            (stroke (width 0.05)) (fill no) (layer "F.Cu"))
        (fp_line (start 0.8 -0.78) (end 0.7 1.3)
            (stroke (width 0.2)) (layer "F.Cu"))
        (fp_line (start 1.46 -1.2) (end -1.1 -1.15)
            (stroke (width 0.2)) (layer "F.Cu"))
        (pad "1" smd rect (at -1.530718 -0.160069 64.3) (size 0.703131 0.998121) (layers "F.Cu" "F.Mask"))
        (pad "2" smd oval (at 0.065054 0.135284 64.3) (size 0.997986 1.098659) (layers "F.Cu" "F.Mask"))))", {64399864, 5693027});
    // 104063258
    check(R"((footprint "fuzz:T35" (layer "B.Cu") (at 35 55 30)
        (net_tie_pad_groups "1" "2,3" "X,X")
        (fp_line (start 1.3 0.85) (end -1.62 0.2)
            (stroke (width 0.05)) (layer "F.Cu"))
        (fp_poly (pts (xy 1.072554 0.8) (xy 1.3 0.3) (xy 0 0.079321) (xy -1.3 0.1))
            (stroke (width 0.1)) (fill no) (layer "B.Cu"))
        (fp_circle (center -0.5 -0.1) (end -0.13 -0.1)
            (stroke (width 0.041075)) (fill no) (layer "F.Cu"))
        (pad "1" smd roundrect (at -1.503983 -0.301128 30) (size 1.011692 1.029643) (layers "F.Cu" "F.Mask") (roundrect_rratio 0.1))
        (pad "2" smd oval (at 0.049789 -0.094801 30) (size 1.00655 0.777579) (layers "F.Cu" "F.Mask"))))", {34394015, 55396999});
}

TEST_CASE("padstack: half sizes of an odd slot round before rotation", "[padstack]") {
    const std::string body = "(roundrect_rratio 0.3544) (chamfer_ratio 0.5136) (chamfer bottom_right bottom_left top_right top_left)";
    const auto slot = pth("roundrect", "(drill oval 0.864403 1.1)", body, "0.864403 1.1");
    CHECK(found(slot) == one(kNoCopper));
    auto board = board_with(slot);
    auto& pad = board.pads.at(0);
    pad.angle = 90;
    const auto hole = effective_pad_hole(pad);
    CHECK(hole.radius == 432202);
    CHECK(hole.a.x == pad.at.x - 117798);
    CHECK(hole.b.x == pad.at.x + 117798);
}

TEST_CASE("custom pad arc bounding box follows EDA_SHAPE::computeArcBBox without origin leak", "[padstack]") {
    auto has_mask_warning = [](const std::string& prim, double margin) {
        hd::test::Pcb p;
        p.raw("(footprint \"t:p\" (layer \"F.Cu\") (at 10 10)"
              " (pad \"1\" connect custom (at 0 0) (size 0.8 0.9) (layers \"F.Cu\" \"F.Mask\")"
              " (solder_mask_margin " + std::to_string(margin) + ")"
              " (options (clearance outline) (anchor rect))"
              " (primitives " + prim + ")))");
        const Board b = read_board(p.str());
        REQUIRE(b.pads.size() == 1);
        const PadFaults r = check_pad(b.pads[0], 5000);
        return std::any_of(r.found.begin(), r.found.end(), [](const auto& f) {
            return std::string_view(f.type) == vt::kPadstack &&
                   std::string_view(f.message).find("negative solder mask clearance is larger than some shape primitives") !=
                       std::string_view::npos;
        });
    };
    // Seed 1576: short arc offset at y ~ 1.25 mm (true height ~0.057 mm < 0.2 mm).
    CHECK(has_mask_warning("(gr_arc (start -0.09 1.256852) (mid 0.8 1.21) (end -0.39 1.25) (width 0.05))", -0.2));
    // Seed 1264: narrow vertical arc at x ~ 0.7 mm (true width ~0.037 mm < 0.4 mm).
    CHECK(has_mask_warning("(gr_arc (start 0.7 0.052739) (mid 1.15 1.428236) (end 0.737321 -0.5) (width 0))", -0.400171));
    // Seed 1521: arc crossing 270 deg with t2 < t1 (true height ~0.43 mm < 0.5 mm).
    CHECK(has_mask_warning("(gr_arc (start 0.76 -0.4) (mid -0.5 -0.381407) (end -0.706854 -0.2) (width 0.05))", -0.5));
    // Arc crossing 90 deg and 180 deg with t2 > t1 (height > 0.5 mm -> no warning).
    CHECK_FALSE(has_mask_warning("(gr_arc (start 0.6 0.6) (mid -0.6 0.6) (end -0.6 -0.6) (width 0.05))", -0.5));
    // ends_arc populates mid so arc_box does not pull in (0, 0).
    const Arc ea = kicad_poly::ends_arc(drawn_arc({700000, 52739}, {1150000, 1428236}, {737321, -500000}));
    CHECK(ea.mid.x > 600000);
}

TEST_CASE("net-tie self-intersecting filled fp_poly inflates via ClipperOffset like KiCad", "[padstack][net_tie]") {
    auto count_shorts = [](const std::string& width) {
        hd::test::Pcb p;
        p.raw("(footprint \"fuzz:T68\" (layer \"F.Cu\") (at 25 45 30)"
              " (net_tie_pad_groups \"1\" \"2\")"
              " (fp_poly (pts (xy -1.421437 0) (xy 1.85 -0.6) (xy -1.8 -1.3) (xy 1.8 1.33))"
              "  (stroke (width " + width + ")) (fill yes) (layer \"B.Cu\"))"
              " (pad \"1\" smd circle (at -1.548288 0.338478 30) (size 0.819266 0.996293) (layers \"F.Cu\"))"
              " (pad \"2\" smd circle (at 0.022476 -0.07583 30) (size 0.719887 0.817961) (layers \"F.Cu\")))");
        const Board b = read_board(p.str());
        const Connectivity conn = compute_connectivity(b);
        const TieShorts r = check_net_tie(b, b.footprints[0], conn.pad, 5000);
        CHECK(r.complete);
        return r.found.size();
    };
    // Seed 502: ClipperOffset drops the reversed lobe when width > 0; width 0 keeps both lobes.
    CHECK(count_shorts("0.05") == 0);
    CHECK(count_shorts("0") == 1);
}
