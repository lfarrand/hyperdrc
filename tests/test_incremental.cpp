// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string_view>

#include "edit_sequence.hpp"
#include "hd/cli.hpp"
#include "hd/connectivity.hpp"
#include "hd/dru.hpp"
#include "hd/json.hpp"
#include "hd/netlist.hpp"
#include "hd/project.hpp"
#include "fixtures.hpp"

using namespace hd;

TEST_CASE("a copper zone keeps a new fill on a non-copper layer", "[incremental][zones]") {
    const std::string start = "(kicad_pcb (version 20250210) (zone (layer F.Cu) (uuid z) (fill yes)"
                              " (filled_polygon (layer F.Cu) (pts (xy 0 0) (xy 2 0) (xy 0 2)))";
    const auto original = start + "))";
    for (const auto* layer : {"F.Mask", "F.Silkscreen", "User.1"}) {
        CAPTURE(layer);
        BoardSession session;
        session.read(original);
        const auto edited = start + " (filled_polygon (layer " + layer + ") (pts (xy 1 0) (xy 3 0) (xy 1 2)))))";
        const auto fresh = read_board(edited);
        REQUIRE(fresh.zones.at(0).other_fills.size() == 1);
        const auto edits = session.read(edited);
        CHECK_FALSE(edits.local);
        const auto& zone = session.board.zones.at(0);
        REQUIRE(zone.fills.size() == 1);
        REQUIRE(zone.other_fills.size() == 1);
        CHECK(zone.other_fills[0].layer == fresh.zones[0].other_fills[0].layer);
        CHECK(zone.other_fills[0].poly.box().maxx == 3e6);
        session.read(original);
        CHECK(session.board.zones.at(0).other_fills.empty());
    }
}

TEST_CASE("a bad solder mask margin leaves the original track intact", "[incremental]") {
    BoardSession session;
    const std::string start = "(kicad_pcb (segment (uuid t) (layer F.Cu) (start 0 0) (end 2 0)";
    const auto original = start + " (width 0.2) (solder_mask_margin 0.1)))";
    session.read(original);
    const auto before = session.board.tracks.at(0);
    REQUIRE(before.mask_margin.has_value());
    CHECK_THROWS_AS(session.read(start + " (width 0.5) (locked yes) (solder_mask_margin bad)))"), ParseError);
    CHECK(session.text == original);
    const auto& after = session.board.tracks.at(0);
    CHECK(after.width == before.width);
    CHECK(after.locked == before.locked);
    CHECK(after.mask_margin == before.mask_margin);
}

TEST_CASE("a segment edit moves the note for an undeclared net number", "[incremental]") {
    test::EditSequence seq;
    const std::string start = "(kicad_pcb (layers (0 F.Cu signal) (2 B.Cu signal)) (net 1 A)\n"
                              "(segment (uuid t) (layer F.Cu) (start 0 0) (end 2 0) (width 0.2)";
    const auto original = start + " (net 7)\n))";
    const auto edited = start + GENERATE("\n (net 7)))", " (net\n 7)))");
    REQUIRE(seq.compare(original, seq.session.read(original)));
    REQUIRE(seq.session.board.notes.at(0).ends_with("at line 2)"));
    auto edits = seq.session.read(edited);
    REQUIRE(edits.parsed == 1);
    CHECK(seq.session.board.notes.at(0).ends_with("at line 3)"));
    CHECK(seq.compare(edited, std::move(edits)));
}

TEST_CASE("cached fills keep raw input and discard unsupported vertices", "[incremental][zone]") {
    for (unsigned threads : {1u, 4u}) {
        const auto board_text = [&](const std::string& comment, const std::string& vertex) {
            const std::string fill = "(filled_polygon (layer\n F.Cu  ) (pts (xy 0 0) (xy 2 0) (\n" +
                                     comment + vertex + ") (xy 0 2)))";
            return "(kicad_pcb (version 20250210)" + std::string(threads == 1 ? 0 : 4 << 20, ' ') +
                   "\n(zone (layer F.Cu) (fill yes) (uuid z) " + fill + fill + "))";
        };
        const std::string comment = " # (( (xy 4 7) \"\n";
        const auto clean = board_text("", "xy 2 2");
        const auto plain = board_text(comment, "xy 2 2");
        const auto moved = board_text(comment, "xy 3 2");
        const auto arc = board_text(comment, "arc (start 2 0) (mid 3 1) (end 2 2)");
        BoardSession session;
        auto read = [&](const std::string& text, bool incomplete) {
            const auto edits = session.read(text, nullptr, threads);
            CHECK(session.text == text);
            const auto fresh = read_board(text, nullptr, threads);
            CHECK(session.board.incomplete_geometry == incomplete);
            CHECK(fresh.incomplete_geometry == incomplete);
            CHECK(session.board.notes == fresh.notes);
            REQUIRE(session.board.zones.size() == 1);
            const auto& fills = session.board.zones[0].fills;
            REQUIRE(fills.size() == (incomplete ? 0 : 2));
            REQUIRE(fills.size() == fresh.zones[0].fills.size());
            for (const auto& fill : fills) {
                CHECK(fill.layer == session.board.copper_index("F.Cu"));
                const auto& ring = fill.poly.rings().at(0);
                REQUIRE(ring.size() == 4);
                CHECK(ring[2].x == (text == moved ? 3e6 : 2e6));
            }
            return edits;
        };
        CHECK_FALSE(read(plain, false).local);
        CHECK(read(plain, false).parsed == 0);
        CHECK(read(board_text(" # another comment\n", "xy 2 2"), false).parsed == 0);
        CHECK(read(moved, false).zones_changed);
        read(arc, true);
        CHECK(read(arc, true).parsed == 0);
        read(clean, false);
        read(plain, false);
    }
}

TEST_CASE("edits preserve the byte order of a full report", "[incremental]") {
    std::mt19937 random(16009);
    for (bool propagate : {false, true}) {
        test::EditSequence seq;
        seq.options.propagate_nets = propagate;
        seq.options.all_track_errors = !propagate;
        seq.options.threads = propagate ? 8 : 1;
        for (unsigned step = 0; step < 250; ++step) {
            if (step % 11 == 0) seq.change(random() % 256);
            const auto text = seq.change(random() % 256);
            INFO(step << " " << text);
            auto edits = seq.session.read(text);
            CAPTURE(edits.parsed, edits.local);
            REQUIRE(seq.compare(text, std::move(edits)));
        }
    }
}

TEST_CASE("incremental reader reuses unchanged elements and invalidates global edits", "[incremental]") {
    test::EditSequence seq;
    seq.change(1);
    seq.change(4);
    seq.change(6);
    seq.change(9);
    auto check = [&](const std::string& text, bool local, std::size_t parsed) {
        INFO(text);
        auto e = seq.session.read(text);
        CHECK(e.local == local);
        if (local) CHECK(e.parsed == parsed);
        REQUIRE(seq.compare(text, std::move(e)));
    };
    auto first = seq.change(2);
    check(first, false, 0);
    auto* tracks = seq.session.board.tracks.data();
    check(first, true, 0);
    CHECK(tracks == seq.session.board.tracks.data());
    // Whitespace outside elements on the same lines keeps the built board too.
    check(first + "  ", true, 0);
    CHECK(tracks == seq.session.board.tracks.data());
    check(seq.change(32), true, 1);
    CHECK(tracks == seq.session.board.tracks.data());
    check(seq.change(54), true, 1);
    check(seq.change(56), true, 1);
    check(seq.change(226), true, 0);
    check(seq.change(6), true, 1);
    check(seq.change(169), false, 0);
    check(seq.change(9), false, 0);
    check("\n" + seq.change(221), true, 0);
    check(seq.change(1), true, 1);
    auto stack = first;
    stack.insert(stack.find("(2 B.Cu"), "(1 In1.Cu signal) ");
    check(stack, false, 0);
    check("(kicad_pcb)", false, 0);
    check("(kicad_pcb (segment (start 1 1) (end 0 0) (width 0.2) (layer F.Cu)))", false, 0);
    CHECK_THROWS_AS(seq.session.read("(kicad_pcb ("), ParseError);
    // Balanced top-level parentheses that exceed the parser's depth cap fall back cleanly.
    std::string deep = "(kicad_pcb (segment ";
    deep.append(600, '(');
    deep.append(600, ')');
    deep += "))";
    CHECK_THROWS_AS(seq.session.read(deep), ParseError);
}

TEST_CASE("remove last shape and restore it under zone fills", "[incremental]") {
    test::EditSequence seq;
    for (unsigned byte : {9, 1, 221, 51, 221, 4, 224, 6, 226, 8, 228}) {
        auto text = seq.change(byte);
        auto e = seq.session.read(text);
        if (byte != 9) CHECK(e.local);
        REQUIRE(seq.compare(text, std::move(e)));
    }
}

TEST_CASE("persistent command line requires one input mode", "[incremental]") {
    for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{
             {"--serve", "--input", "x"}, {"--watch"}, {"--watch", "x", "--input", "y"},
             {"--input", "x", "--watch", "y"}, {"--watch", "x", "--serve"}, {"--serve", "--report", "-"}}) {
        std::ostringstream out, err;
        CHECK(run_cli(args, out, err) == kExitUsage);
        CHECK(out.str().empty());
    }
}

TEST_CASE("serve discards failed requests and flushes each reply", "[incremental]") {
    test::EditSequence seq;
    auto path = test::write_tmp("stream.kicad_pcb", seq.change(0));
    const auto hello = std::string("{\"op\":\"hello\",\"version\":1}\n");
    const auto request = "{\"op\":\"check\",\"input\":" + json_string(path.string()) + "}\n";
    const auto quit = std::string("{\"op\":\"quit\"}\n");
    const auto requests = test::write_tmp("serve-requests.bin", hello + "{\n{}\n" + request + request + quit);
    const auto close = [](std::FILE* f) { std::fclose(f); };
    std::unique_ptr<std::FILE, decltype(close)> input(std::fopen(requests.string().c_str(), "rb"), close);
    REQUIRE(input);
    std::ostringstream out, err;
    const int rc = run_cli({"--serve", "--threads", "1", "-v"}, input.get(), out, err);
    CHECK(rc == 0);
    CHECK(err.str().find("local check, 0 elements parsed") != std::string::npos);
    std::istringstream lines(out.str());
    std::string line;
    REQUIRE(std::getline(lines, line).good());
    auto first = parse_json(line);
    CHECK(first.get("ok")->boolean);
    CHECK(first.get("op")->string == "hello");
    for (int i = 0; i < 4; ++i) {
        REQUIRE(std::getline(lines, line).good());
        auto reply = parse_json(line);
        CHECK(reply.get("ok")->boolean == (i >= 2));
        CHECK(reply.get(i < 2 ? "error" : "report"));
    }
    REQUIRE(std::getline(lines, line).good());
    auto last = parse_json(line);
    CHECK(last.get("ok")->boolean);
    CHECK(last.get("op")->string == "quit");
    CHECK_FALSE(std::getline(lines, line));
}

TEST_CASE("local edits leave unchanged nets and thermal reports intact", "[incremental]") {
    for (const std::string name : {"zones", "keepouts", "pad_rules", "pad_shapes", "custom_rules"}) {
        const auto path = std::filesystem::path(HD_SOURCE_DIR) / "tests" / "kicad" / (name + ".kicad_pcb");
        const auto board = test::read_file(path);
        INFO(name);
        REQUIRE_FALSE(board.empty());
        test::EditSequence seq;
        REQUIRE(seq.compare(board, seq.session.read(board)));
        for (const auto* x : {"0", "15.8", "-9"}) {
            auto next = board;
            next.insert(next.rfind(')'), std::string("(segment (start ") + x +
                        " 0) (end 1 1) (layer F.Cu) (width 0.2) (uuid extra))");
            REQUIRE(seq.compare(next, seq.session.read(next)));
        }
        REQUIRE(seq.compare(board, seq.session.read(board)));
    }
}

TEST_CASE("large board uses parallel cold parse and parallel element hashing", "[incremental]") {
    std::string silk;
    for (int j = 0; j < 180; ++j)
        silk += " (fp_line (start 0 0) (end 1 1) (stroke (width 0.12)) (layer \"F.SilkS\"))";
    std::ostringstream s;
    s << "(kicad_pcb (layers (0 F.Cu signal) (2 B.Cu signal)) (net 1 A) (net 2 B)\n";
    for (int i = 0; i < 340; ++i)
        s << "(footprint \"Lib:R\" (layer \"F.Cu\") (at " << (i * 5) << " 10) (uuid \"f" << i << "\")" << silk << ")\n";
    for (int i = 0; i < 80; ++i)
        s << "(segment (start " << i << " 0) (end " << i + 0.5 << " 0) (width 0.2) (layer F.Cu) (net "
          << (1 + (i % 2)) << ") (uuid \"u" << i << "\"))\n";
    s << ")";
    const std::string base = s.str();
    REQUIRE(base.size() > (std::size_t{4} << 20));
    std::string moved = base;
    const auto pos = moved.find("(start 0 0) (end 0.5 0)");
    REQUIRE(pos != std::string::npos);
    moved.replace(pos, 23, "(start 0 0) (end 0.6 0)");

    test::EditSequence seq;
    seq.options.threads = 4;
    auto e0 = seq.session.read(base, nullptr, 4);
    CHECK_FALSE(e0.local);
    REQUIRE(seq.compare(base, std::move(e0)));

    auto e1 = seq.session.read(base, nullptr, 4);
    CHECK(e1.local);
    CHECK(e1.parsed == 0);
    REQUIRE(seq.compare(base, std::move(e1)));

    auto e2 = seq.session.read(moved, nullptr, 4);
    CHECK(e2.local);
    CHECK(e2.parsed == 1);
    REQUIRE(seq.compare(moved, std::move(e2)));
}

namespace {

std::set<std::string> checked_types_from_map() {
    const auto path = std::filesystem::path(HD_SOURCE_DIR) / "tools" / "kicad_types.json";
    const Json root = parse_json(test::read_file(path));
    const Json* types = root.get("types");
    REQUIRE(types != nullptr);
    REQUIRE(types->is_object());
    std::set<std::string> out;
    for (const auto& [name, entry] : types->object) {
        const Json* status = entry.get("status");
        if (status && status->is_string() && status->string == "checked") out.insert(name);
    }
    return out;
}

}  // namespace

TEST_CASE("every checked finding type declares a unique reach", "[incremental][reach]") {
    const auto checked = checked_types_from_map();
    REQUIRE_FALSE(checked.empty());

    std::set<std::string> declared;
    for (const FindingReach& entry : finding_reaches()) {
        INFO(entry.type);
        CHECK(declared.insert(entry.type).second);  // no duplicates
        CHECK(reach_of(entry.type) == entry.reach);
        CHECK(std::string_view(reach_name(entry.reach)) != "unknown");
    }
    CHECK(declared == checked);
    for (const std::string& type : checked) {
        INFO(type);
        CHECK(reach_of(type).has_value());
    }
    CHECK_FALSE(reach_of("unknown_finding_type").has_value());
    CHECK_FALSE(reach_of("").has_value());
    CHECK(std::string_view(reach_name(CheckReach::PairDistance)) == "pair_distance");
    CHECK(std::string_view(reach_name(CheckReach::Net)) == "net");
    CHECK(std::string_view(reach_name(CheckReach::FullBoard)) == "full_board");
    CHECK(std::string_view(reach_name(static_cast<CheckReach>(99))) == "unknown");
}

TEST_CASE("graphic properties and via count limits survive edits and repeated checks", "[incremental][reach]") {
    const auto dir = std::filesystem::path(HD_SOURCE_DIR) / "tests" / "kicad";
    for (const std::string name : {"rule_rect_properties", "rule_arc_properties", "via_count_limits"}) {
        CAPTURE(name);
        const bool graphics = name != "via_count_limits";
        const auto type = graphics ? vt::kNotAllowed : vt::kViaCount;
        CHECK(reach_of(type) == CheckReach::FullBoard);
        const auto original = test::read_file(dir / (name + ".kicad_pcb"));
        Rules rules;
        rules.custom = std::make_shared<RuleFile>(
            parse_board_rules(test::read_file(dir / (name + ".kicad_dru")), read_board(original)));
        REQUIRE(rules.custom->errors.empty());

        BoardSession session;
        auto check = [&](const std::string& text, std::size_t expected) {
            const Board fresh = read_board(text);
            const auto reference = test::canonical(fresh, rules, run_drc(fresh, rules, {1}));
            for (bool repeat : {false, true}) {
                auto edits = session.read(text);
                if (repeat) {
                    CHECK(edits.local);
                    CHECK(edits.parsed == 0);
                }
                const auto result = session.check(rules, {4}, std::move(edits));
                REQUIRE(test::canonical(session.board, rules, result) == reference);
                std::size_t hits = 0;
                for (const auto& v : result.violations) {
                    if (v.type != type) continue;
                    REQUIRE_FALSE(v.items.empty());
                    CHECK(v.items.front().kind == (graphics ? ItemKind::Graphic : ItemKind::Via));
                    ++hits;
                }
                CHECK(hits == expected);
            }
        };
        auto changed = original;
        auto replace_once = [&](std::string_view from, std::string_view to) {
            const auto pos = changed.find(from);
            REQUIRE(pos != std::string::npos);
            changed.replace(pos, from.size(), to);
        };
        if (name == "rule_rect_properties") {
            check(original, 5);
            // Change both signed widths from -1 nm to -2 nm and move the
            // local endpoint of the rectangle turned through 45 degrees.
            replace_once("(start 1.000001 1)", "(start 1.000002 1)");
            replace_once("(end 1.000001 3)", "(end 1.000002 3)");
            replace_once("(end 3 3)", "(end 4 3)");
            check(changed, 2);
            // Reduce the two radii below the clamp.
            replace_once("(radius 1.5)", "(radius 0.5)");
            replace_once("(radius 1.5)", "(radius 0.5)");
            check(changed, 0);
            check(original, 5);
        } else if (name == "rule_arc_properties") {
            check(original, 11);
            // Reverse the endpoint order for a board arc, then move the
            // centre of an arc on a rotated footprint.
            replace_once("(mid 15 3)", "(mid 15 7)");
            check(changed, 10);
            replace_once("(at 5 16 90)", "(at 5 17 90)");
            check(changed, 9);
            check(original, 11);
        } else {
            check(original, 4);
            // Leave the separate width and length checks on LINE in place.
            const auto begin = changed.find("(via ");
            const auto end = changed.find("(segment ");
            REQUIRE(begin < end);
            REQUIRE(end != std::string::npos);
            changed.erase(begin, end - begin);
            check(changed, 0);
            check(original, 4);
        }
    }
}

TEST_CASE("reuse_cached_violation follows only declared reach and fails closed", "[incremental][reach]") {
    Board board;
    board.nets = {"", "A", "B"};
    board.tracks.resize(2);
    board.vias.resize(1);
    board.pads.resize(1);
    board.pads[0].net = 1;
    board.zones.resize(1);
    board.zones[0].net = 2;

    Connectivity flash;
    flash.track_net = {1, 2};
    flash.via_net = {1};

    Edits edits;
    edits.tracks.next = {0, -1};
    edits.tracks.prev = {0, -1};
    edits.vias.next = {0};
    edits.vias.prev = {0};
    edits.pads.next = {0};
    edits.pads.prev = {0};
    edits.zones.next = {0};
    edits.zones.prev = {0};

    std::vector<char> dirty = {0, 0, 1};  // net 1 clean, net 2 dirty
    Violation remapped;

    // PairDistance: kept iff all witness items map forward cleanly and stage matches.
    Violation pair_ok;
    pair_ok.type = vt::kClearance;
    pair_ok.items = {{ItemKind::Track, 0}, {ItemKind::Via, 0}};
    CHECK(reuse_cached_violation(pair_ok, CheckReach::PairDistance, edits, dirty, flash, board, remapped));
    CHECK_FALSE(reuse_cached_violation(pair_ok, CheckReach::Net, edits, dirty, flash, board, remapped));

    Violation pair_dirty = pair_ok;
    pair_dirty.items = {{ItemKind::Track, 0}, {ItemKind::Track, 1}};
    CHECK_FALSE(reuse_cached_violation(pair_dirty, CheckReach::PairDistance, edits, dirty, flash, board, remapped));

    // Net: kept iff net is clean (from v.nets, Track, Via, Zone, or Pad) and items map forward.
    Violation net_unconn;
    net_unconn.type = "net_demo_unconnected";
    net_unconn.nets = {1, 1};
    net_unconn.items = {{ItemKind::Track, 0}, {ItemKind::Via, 0}};
    CHECK(reuse_with_reach(net_unconn, CheckReach::Net, CheckReach::Net, edits, dirty, flash, board, remapped));
    CHECK_FALSE(reuse_with_reach(net_unconn, CheckReach::Net, CheckReach::Net, edits, {}, flash, board, remapped));

    Violation net_track;
    net_track.type = "net_demo_track";
    net_track.items = {{ItemKind::Track, 0}};
    CHECK(reuse_with_reach(net_track, CheckReach::Net, CheckReach::Net, edits, dirty, flash, board, remapped));

    Violation net_via;
    net_via.type = "net_demo_via";
    net_via.items = {{ItemKind::Via, 0}};
    CHECK(reuse_with_reach(net_via, CheckReach::Net, CheckReach::Net, edits, dirty, flash, board, remapped));

    Violation net_zone_dirty;
    net_zone_dirty.type = "net_demo_zone";
    net_zone_dirty.items = {{ItemKind::Zone, 0}};
    CHECK_FALSE(reuse_with_reach(net_zone_dirty, CheckReach::Net, CheckReach::Net, edits, dirty, flash, board, remapped));

    Violation net_pad_clean;
    net_pad_clean.type = "net_demo_pad";
    net_pad_clean.items = {{ItemKind::Pad, 0}};
    CHECK(reuse_with_reach(net_pad_clean, CheckReach::Net, CheckReach::Net, edits, dirty, flash, board, remapped));

    Violation net_empty;
    net_empty.type = "net_demo_zone";
    CHECK_FALSE(reuse_with_reach(net_empty, CheckReach::Net, CheckReach::Net, edits, dirty, flash, board, remapped));

    Violation net_neg = net_track;
    net_neg.nets = {-1};
    CHECK(reuse_with_reach(net_neg, CheckReach::Net, CheckReach::Net, edits, dirty, flash, board, remapped));

    Violation net_oob = net_unconn;
    net_oob.nets = {99};
    CHECK_FALSE(reuse_with_reach(net_oob, CheckReach::Net, CheckReach::Net, edits, dirty, flash, board, remapped));

    Violation net_edge;
    net_edge.type = "net_demo_zone";
    net_edge.items = {{ItemKind::Edge, 0}};
    CHECK_FALSE(reuse_with_reach(net_edge, CheckReach::Net, CheckReach::Net, edits, dirty, flash, board, remapped));

    // Out-of-range item indices fail closed (no net -> never reused).
    Board empty_board;
    Connectivity empty_flash;
    CHECK_FALSE(reuse_with_reach(net_track, CheckReach::Net, CheckReach::Net, edits, dirty, empty_flash, empty_board, remapped));
    CHECK_FALSE(reuse_with_reach(net_via, CheckReach::Net, CheckReach::Net, edits, dirty, empty_flash, empty_board, remapped));
    CHECK_FALSE(reuse_with_reach(net_zone_dirty, CheckReach::Net, CheckReach::Net, edits, dirty, empty_flash, empty_board, remapped));
    CHECK_FALSE(reuse_with_reach(net_pad_clean, CheckReach::Net, CheckReach::Net, edits, dirty, empty_flash, empty_board, remapped));

    // FullBoard and unknown types are never reused (fail closed).
    for (const char* t : {vt::kTrackAngle, vt::kNotAllowed, vt::kCreepage, "unknown_future_type"}) {
        Violation v;
        v.type = t;
        v.items = {{ItemKind::Track, 0}};
        CHECK_FALSE(reuse_cached_violation(v, CheckReach::PairDistance, edits, dirty, flash, board, remapped));
        CHECK_FALSE(reuse_cached_violation(v, CheckReach::Net, edits, dirty, flash, board, remapped));
        CHECK_FALSE(reuse_cached_violation(v, CheckReach::FullBoard, edits, dirty, flash, board, remapped));
    }

    // group_reusable queries only the single check table and fails closed.
    CHECK(group_reusable(CheckGroup::Pairs, CheckReach::PairDistance));
    CHECK(group_reusable(CheckGroup::SingleItem, CheckReach::PairDistance));
    CHECK_FALSE(group_reusable(CheckGroup::Connectivity, CheckReach::Net));
    CHECK_FALSE(group_reusable(CheckGroup::Dangling, CheckReach::Net));
    CHECK_FALSE(group_reusable(CheckGroup::Connectivity, CheckReach::PairDistance));
    CHECK_FALSE(group_reusable(CheckGroup::Pairs, CheckReach::Net));
    CHECK_FALSE(group_reusable(CheckGroup::TrackAngle, CheckReach::FullBoard));
    CHECK_FALSE(group_reusable(CheckGroup::Keepouts, CheckReach::PairDistance));
    CHECK_FALSE(group_reusable(CheckGroup::Creepage, CheckReach::Net));
    CHECK_FALSE(group_reusable(CheckGroup::Text, CheckReach::PairDistance));
    CHECK_FALSE(group_reusable(CheckGroup::Routing, CheckReach::PairDistance));
    for (const auto* type : {vt::kLength, vt::kSkew, vt::kViaCount, vt::kDiffPairGap,
                             vt::kDiffPairUncoupled, vt::kMissingProfile})
        CHECK(reach_of(type) == CheckReach::FullBoard);
    CHECK_FALSE(group_reusable(static_cast<CheckGroup>(99), CheckReach::Net));

    // save_by_reach saves only findings matching stage_reach and never saves FullBoard.
    std::vector<Violation> mixed = {pair_ok, net_track};
    Violation fb;
    fb.type = vt::kCreepage;
    mixed.push_back(fb);
    Violation unk;
    unk.type = "unknown_future_type";
    mixed.push_back(unk);

    std::vector<Violation> saved;
    save_by_reach(mixed, 0, CheckReach::PairDistance, saved);
    REQUIRE(saved.size() == 1);
    CHECK(saved[0].type == vt::kClearance);

    save_by_reach(mixed, 0, CheckReach::Net, saved);
    CHECK(saved.empty());

    save_by_reach(mixed, 0, CheckReach::FullBoard, saved);
    CHECK(saved.empty());
}

TEST_CASE("incremental edit sequences create and clear every checked finding type", "[incremental][reach]") {
    const auto checked = checked_types_from_map();

    Rules rules;
    rules.clearance = 200000;
    rules.min_clearance = 200000;
    rules.hole_clearance = 250000;
    rules.hole_to_hole = 250000;
    rules.edge_clearance = 500000;
    rules.min_text_height = 750000;
    rules.min_text_thickness = 90000;
    rules.min_track_width = 250000;
    rules.min_via_diameter = 600000;
    rules.min_drill = 300000;
    rules.min_microvia_drill = 150000;
    rules.min_annular = 150000;
    rules.custom = std::make_shared<RuleFile>(parse_rule_file(
        "(version 1)\n"
        "(rule ang (condition \"A.NetName == 'ANG'\") (constraint track_angle (min 90)))\n"
        "(rule seg (condition \"A.NetName == 'SEG'\") (constraint track_segment_length (max 2mm)))\n"
        "(rule crp (condition \"A.NetName == 'CRP1' && B.NetName == 'CRP2'\") (constraint creepage (min 3mm)))\n",
        {{"F.Cu"}, {"In1.Cu"}, {"In2.Cu"}, {"B.Cu"}}));
    REQUIRE(rules.custom->errors.empty());

    const std::string header =
        "(kicad_pcb\n"
        "  (layers (0 \"F.Cu\" signal) (1 \"In1.Cu\" signal) (2 \"In2.Cu\" signal) (31 \"B.Cu\" signal)"
        " (5 F.SilkS user) (7 B.SilkS user) (44 \"Edge.Cuts\" user))\n"
        "  (net 0 \"\") (net 1 \"A\") (net 2 \"B\") (net 3 \"ISO\") (net 4 \"TH\")\n"
        "  (net 5 \"ANG\") (net 6 \"SEG\") (net 7 \"CRP1\") (net 8 \"CRP2\")\n"
        "  (gr_rect (start 0 0) (end 100 100) (stroke (width 0.05)) (fill no) (layer \"Edge.Cuts\") (uuid \"e0\"))\n"
        "  (zone (net 0) (net_name \"\") (layers \"F.Cu\") (uuid \"ko0\") (hatch edge 0.5) (connect_pads (clearance 0))\n"
        "    (min_thickness 0.25) (filled_areas_thickness no)\n"
        "    (keepout (tracks not_allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))\n"
        "    (fill (thermal_gap 0.5) (thermal_bridge_width 0.5))\n"
        "    (polygon (pts (xy 40 40) (xy 50 40) (xy 50 50) (xy 40 50))))\n"
        "  (zone (net 3) (net_name \"ISO\") (layer \"F.Cu\") (uuid \"ziso\") (hatch edge 0.5) (connect_pads yes (clearance 0.2))\n"
        "    (min_thickness 0.25) (filled_areas_thickness no) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))\n"
        "    (polygon (pts (xy 60 10) (xy 70 10) (xy 70 20) (xy 60 20)))\n"
        "    (filled_polygon (layer \"F.Cu\") (pts (xy 60 10) (xy 66 10) (xy 66 16) (xy 60 16))))\n"
        "  (zone (net 4) (net_name \"TH\") (layer \"F.Cu\") (uuid \"zth\") (hatch edge 0.5) (connect_pads (clearance 0.2))\n"
        "    (min_thickness 0.25) (filled_areas_thickness no) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))\n"
        "    (polygon (pts (xy 76 11) (xy 84 11) (xy 84 19) (xy 76 19)))\n"
        "    (filled_polygon (layer \"F.Cu\") (pts (xy 80.7 14.8) (xy 83 14.8) (xy 83 15.2) (xy 80.7 15.2))))\n"
        "  (footprint \"Lib:THEND\" (layer \"F.Cu\") (at 82.5 15) (uuid \"f_thend\")\n"
        "    (pad \"1\" smd rect (at 0 0) (size 0.5 0.5) (layers \"F.Cu\") (zone_connect 2) (net 4 \"TH\") (uuid \"p_thend\")))\n"
        "  (footprint \"Lib:PA\" (layer \"F.Cu\") (at 10 10) (uuid \"f_pa\")\n"
        "    (pad \"1\" smd rect (at 0 0) (size 0.5 0.5) (layers \"F.Cu\") (net 1 \"A\") (uuid \"p_a\")))\n"
        "  (footprint \"Lib:PB\" (layer \"F.Cu\") (at 12 8) (uuid \"f_pb\")\n"
        "    (pad \"1\" smd rect (at 0 0) (size 0.5 0.5) (layers \"F.Cu\") (net 2 \"B\") (uuid \"p_b\")))\n";

    // Mutable slots edited locally step by step.
    const std::string iso_pad_on =
        "  (footprint \"Lib:ISO\" (layer \"F.Cu\") (at 63 13) (uuid \"f_iso\")\n"
        "    (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (zone_connect 2) (net 3 \"ISO\") (uuid \"p_iso\")))\n";
    const std::string th_pad_solid =
        "  (footprint \"Lib:TH\" (layer \"F.Cu\") (at 80 15) (uuid \"f_th\")\n"
        "    (pad \"1\" smd rect (at 0 0) (size 2 2) (layers \"F.Cu\") (zone_connect 2) (net 4 \"TH\") (uuid \"p_th\")))\n";
    const std::string th_pad_thermal =
        "  (footprint \"Lib:TH\" (layer \"F.Cu\") (at 80 15) (uuid \"f_th\")\n"
        "    (pad \"1\" smd rect (at 0 0) (size 2 2) (layers \"F.Cu\") (zone_connect 1) (net 4 \"TH\") (uuid \"p_th\")))\n";

    auto make_board = [&](const std::string& iso_slot, const std::string& th_slot, const std::string& extra) {
        return header + iso_slot + th_slot + extra + ")\n";
    };

    const std::vector<std::string> steps = {
        // 0: Clean baseline (0 findings).
        make_board(iso_pad_on, th_pad_solid, ""),
        // 1: clearance + track_dangling (two parallel tracks on A and B, gap 0.1 mm < 0.2 mm).
        make_board(iso_pad_on, th_pad_solid,
                   "  (segment (start 10 10) (end 14 10) (width 0.3) (layer \"F.Cu\") (net 1) (uuid \"t1\"))\n"
                   "  (segment (start 10 10.4) (end 14 10.4) (width 0.3) (layer \"F.Cu\") (net 2) (uuid \"t2\"))\n"),
        // 2: shorting_items (anchored tracks on A and B whose copper overlaps without crossing centre lines).
        make_board(iso_pad_on, th_pad_solid,
                   "  (segment (start 10 10) (end 14 10) (width 0.3) (layer \"F.Cu\") (net 1) (uuid \"t1\"))\n"
                   "  (segment (start 12 8) (end 12 9.8) (width 0.3) (layer \"F.Cu\") (net 2) (uuid \"t2\"))\n"),
        // 3: tracks_crossing (anchored tracks on A and B whose centre lines cross).
        make_board(iso_pad_on, th_pad_solid,
                   "  (segment (start 10 10) (end 14 10) (width 0.3) (layer \"F.Cu\") (net 1) (uuid \"t1\"))\n"
                   "  (segment (start 12 8) (end 12 12) (width 0.3) (layer \"F.Cu\") (net 2) (uuid \"t2\"))\n"),
        // 4: hole_clearance (via on B.Cu bare hole within 0.25 mm of B track, copper clear).
        make_board(iso_pad_on, th_pad_solid,
                   "  (via (at 22 10) (size 0.8) (drill 0.4) (layers \"F.Cu\" \"B.Cu\") (remove_unused_layers yes) (net 1) (uuid \"v1\"))\n"
                   "  (segment (start 20 10.57) (end 24 10.57) (width 0.3) (layer \"B.Cu\") (net 2) (uuid \"t2\"))\n"),
        // 5: hole_to_hole + via_dangling + unconnected_items (two vias on A far from p_a at (10,10)).
        make_board(iso_pad_on, th_pad_solid,
                   "  (via (at 22 10) (size 0.8) (drill 0.4) (layers \"F.Cu\" \"B.Cu\") (net 1) (uuid \"v1\"))\n"
                   "  (via (at 22.45 10) (size 0.8) (drill 0.4) (layers \"F.Cu\" \"B.Cu\") (net 1) (uuid \"v2\"))\n"),
        // 6: holes_co_located (both vias at exact same position).
        make_board(iso_pad_on, th_pad_solid,
                   "  (via (at 22 10) (size 0.8) (drill 0.4) (layers \"F.Cu\" \"B.Cu\") (net 1) (uuid \"v1\"))\n"
                   "  (via (at 22 10) (size 0.8) (drill 0.4) (layers \"F.Cu\" \"B.Cu\") (net 1) (uuid \"v2\"))\n"),
        // 7: copper_edge_clearance + track_width (narrow track near x=0 edge).
        make_board(iso_pad_on, th_pad_solid,
                   "  (segment (start 0.2 10) (end 0.2 12) (width 0.15) (layer \"F.Cu\") (net 1) (uuid \"t1\"))\n"),
        // 8: via_diameter + drill_out_of_range + annular_width (small via, small drill, thin ring).
        make_board(iso_pad_on, th_pad_solid,
                   "  (via (at 12 10) (size 0.45) (drill 0.25) (layers \"F.Cu\" \"B.Cu\") (net 1) (uuid \"v1\"))\n"),
        // 9: microvia_drill_out_of_range (microvia F.Cu-In1.Cu with drill 0.1 < 0.15 mm).
        make_board(iso_pad_on, th_pad_solid,
                   "  (via micro (at 12 10) (size 0.6) (drill 0.1) (layers \"F.Cu\" \"In1.Cu\") (net 1) (uuid \"vm1\"))\n"),
        // 10: items_not_allowed (track inside keepout at 40..50, 40..50).
        make_board(iso_pad_on, th_pad_solid,
                   "  (segment (start 42 45) (end 48 45) (width 0.3) (layer \"F.Cu\") (net 1) (uuid \"tko\"))\n"),
        // 11: creepage (CRP1 and CRP2 tracks 1.5 mm apart < 3 mm).
        make_board(iso_pad_on, th_pad_solid,
                   "  (segment (start 10 25) (end 14 25) (width 0.3) (layer \"F.Cu\") (net 7) (uuid \"tc1\"))\n"
                   "  (segment (start 10 26.8) (end 14 26.8) (width 0.3) (layer \"F.Cu\") (net 8) (uuid \"tc2\"))\n"),
        // 12: track_angle (two connected tracks on ANG at 45 deg < 90 deg).
        make_board(iso_pad_on, th_pad_solid,
                   "  (segment (start 10 30) (end 14 30) (width 0.3) (layer \"F.Cu\") (net 5) (uuid \"ta1\"))\n"
                   "  (segment (start 14 30) (end 12 32) (width 0.3) (layer \"F.Cu\") (net 5) (uuid \"ta2\"))\n"),
        // 13: track_segment_length (track on SEG of length 4 mm > 2 mm).
        make_board(iso_pad_on, th_pad_solid,
                   "  (segment (start 10 35) (end 14 35) (width 0.3) (layer \"F.Cu\") (net 6) (uuid \"ts1\"))\n"),
        // 14: isolated_copper (remove pad touching Z_ISO) + starved_thermal (switch TH pad to thermal relief).
        make_board("", th_pad_thermal, ""),
        // 15: Text checks run again even when the copper is unchanged.
        make_board(iso_pad_on, th_pad_solid,
                   "  (gr_text front (layer F.SilkS) (uuid f) (effects (font (size 0.4 0.4) (thickness 0.04)) (justify mirror)))\n"
                   "  (gr_text back (layer B.SilkS) (uuid b) (effects (font (size 1 1) (thickness 0.1))))\n"),
        // 16: Clear all four text findings.
        make_board(iso_pad_on, th_pad_solid, ""),
    };

    for (int threads : {1, 4}) {
        BoardSession session;
        DrcOptions opts;
        opts.threads = threads;
        opts.creepage = true;
        opts.creepage_kicad = false;
        std::set<std::string> prev_present, appeared, cleared;

        for (std::size_t step = 0; step < steps.size(); ++step) {
            INFO("threads=" << threads << " step=" << step);
            auto edits = session.read(steps[step], nullptr, static_cast<unsigned>(threads));
            if (step > 0) CHECK(edits.local);
            auto inc = session.check(rules, opts, std::move(edits));
            const auto full_board = read_board(steps[step]);
            DrcOptions ref_opts = opts;
            ref_opts.threads = 1;
            auto fresh = run_drc(full_board, rules, ref_opts);

            // Every emitted finding must have a declared reach.
            for (const auto& v : inc.violations) {
                INFO(v.type);
                CHECK(reach_of(v.type).has_value());
            }

            // Incremental and fresh reports must be byte-identical.
            REQUIRE(test::canonical(session.board, rules, inc) == test::canonical(full_board, rules, fresh));

            std::set<std::string> now_present;
            for (const auto& v : inc.violations) now_present.insert(v.type);
            for (const auto& t : now_present)
                if (!prev_present.count(t)) appeared.insert(t);
            for (const auto& t : prev_present)
                if (!now_present.count(t)) cleared.insert(t);
            prev_present = std::move(now_present);
        }

        // A local change to one side can change findings on the other side.
        // A change to a project profile resets the rule cache, even on the
        // same board. Repeat every request to catch stale or doubled findings.
        Rules routing;
        routing.custom = std::make_shared<RuleFile>(parse_rule_file(R"dru((version 1)
(rule pair (condition "A.inDiffPair('DP')") (constraint length (max 7mm))
      (constraint skew (max 1mm) (within_diff_pairs)))
(rule vias (condition "A.NetName == 'V'") (constraint via_count (max 0)))
(rule gap (constraint diff_pair_gap (min 0.4mm) (max 0.6mm)))
(rule tails (constraint diff_pair_uncoupled (max 1mm)))
)dru", {{"F.Cu"}, {"B.Cu"}}));
        REQUIRE(routing.custom->errors.empty());
        BoardSession route;
        const std::string start =
            "(kicad_pcb (layers (0 F.Cu signal) (2 B.Cu signal)) (net 1 DP+) (net 2 DP-) (net 3 V)\n"
            "(segment (start 10 10) (end 16 10) (width 0.2) (layer F.Cu) (net 1) (uuid pos))\n";
        const std::string aligned = "(segment (start 10 10.7) (end 16 10.7) (width 0.2) (layer F.Cu) (net 2) (uuid neg))\n";
        const std::string longer = "(segment (start 10 10.7) (end 20 10.7) (width 0.2) (layer F.Cu) (net 2) (uuid neg))\n";
        const std::string wide = "(segment (start 10 11.4) (end 16 11.4) (width 0.2) (layer F.Cu) (net 2) (uuid neg))\n";
        const std::string via = "(via (at 25 20) (size 0.8) (drill 0.4) (layers F.Cu B.Cu) (net 3) (uuid v))\n";
        const std::string blocker = "(segment (start 10 10.7) (end 16 10.7) (width 0.2) (layer F.Cu) (net 3) (uuid block))\n";
        auto check_route = [&](const std::string& tail, bool project_changed = false) {
            const auto board_text = start + tail + ")";
            const auto b = read_board(board_text);
            DrcOptions one = opts;
            one.threads = 1;
            const auto expected = test::canonical(b, routing, run_drc(b, routing, one));
            std::set<std::string> types;
            for (bool repeat : {false, true}) {
                CAPTURE(tail, project_changed, repeat);
                const bool cold = route.text.empty() || (project_changed && !repeat);
                auto edits = route.read(board_text);
                if (cold) edits.local = false;
                else REQUIRE(edits.local);
                if (repeat) REQUIRE(edits.parsed == 0);
                auto inc = route.check(routing, opts, std::move(edits));
                REQUIRE(test::canonical(route.board, routing, inc) == expected);
                REQUIRE(route.last_connectivity_stats().incremental == !cold);
                for (const auto& v : inc.violations) types.insert(v.type);
            }
            appeared.insert(types.begin(), types.end());
            for (const auto& type : prev_present)
                if (!types.count(type)) cleared.insert(type);
            prev_present = types;
            return types;
        };
        check_route(aligned);
        const auto long_pair = check_route(longer);
        CHECK(long_pair.count(vt::kLength));
        CHECK(long_pair.count(vt::kSkew));
        CHECK(long_pair.count(vt::kDiffPairUncoupled));
        CHECK(check_route(longer + via).count(vt::kViaCount));
        CHECK(check_route(wide).count(vt::kDiffPairGap));
        CHECK_FALSE(check_route(wide + blocker).count(vt::kDiffPairGap));
        CHECK(check_route(wide).count(vt::kDiffPairGap));
        routing.tuning_by_class["Unused"] = "Absent";
        CHECK(check_route(wide, true).count(vt::kMissingProfile));
        CHECK(check_route(aligned).count(vt::kMissingProfile));
        routing.tuning_by_class.clear();
        CHECK_FALSE(check_route(aligned, true).count(vt::kMissingProfile));

        // Group L & Batch 5 checks: assertions, outline, disabled layers, machining, via centre,
        // padstacks, footprints, and courtyards.
        {
            Rules rx;
            rx.severities[vt::kMissingCourtyard] = "warning";
            rx.severities[vt::kViaCentre] = "error";
            rx.severities[vt::kFootprintTypeMismatch] = "warning";
            rx.custom = std::make_shared<RuleFile>(parse_rule_file(
                "(version 1)\n"
                "(rule asrt (condition \"A.NetName == 'A'\") (constraint assertion \"A.Width >= 0.3mm\"))\n",
                {{"F.Cu"}, {"In1.Cu"}, {"In2.Cu"}, {"B.Cu"}}));
            REQUIRE(rx.custom->errors.empty());
            const std::string base_hdr =
                "(kicad_pcb (version 20260206)\n"
                "  (layers (0 \"F.Cu\" signal) (1 \"In1.Cu\" signal) (2 \"In2.Cu\" signal) (31 \"B.Cu\" signal)"
                " (44 \"Edge.Cuts\" user) (46 \"F.CrtYd\" user))\n"
                "  (net 0 \"\") (net 1 \"A\")\n";
            const std::string edge =
                "  (gr_rect (start 0 0) (end 100 100) (stroke (width 0.05)) (fill no) (layer \"Edge.Cuts\") (uuid \"e0\"))\n";
            const std::string dirty =
                "  (segment (start 10 10) (end 14 10) (width 0.2) (layer \"F.Cu\") (net 1) (uuid \"ta\"))\n"
                "  (gr_text \"X\" (at 5 5) (layer \"Edge.Cuts\") (uuid \"et1\") (effects (font (size 1 1) (thickness 0.15))))\n"
                "  (segment (start 20 10) (end 24 10) (width 0.3) (layer \"In3.Cu\") (net 1) (uuid \"td1\"))\n"
                "  (via (at 30 10) (size 0.6) (drill 0.3) (backdrill (size 0.7) (layers \"B.Cu\" \"In2.Cu\"))"
                " (layers \"F.Cu\" \"B.Cu\") (net 1) (uuid \"vm\"))\n"
                "  (segment (start 30 10) (end 34 10) (width 0.3) (layer \"B.Cu\") (net 1) (uuid \"tbm\"))\n"
                "  (via (at 40 10) (size 0.8) (drill 0.3) (layers \"F.Cu\" \"B.Cu\") (net 1) (uuid \"vc\"))\n"
                "  (segment (start 40.15 10) (end 44 10) (width 0.3) (layer \"F.Cu\") (net 1) (uuid \"tvc\"))\n"
                "  (footprint \"Lib:Bad\" (layer \"F.Cu\") (at 50 10) (uuid \"fbad\") (attr smd) (net_tie_pad_groups \"X\")\n"
                "    (pad \"1\" thru_hole circle (at 0 0) (size 1 1) (drill 0) (layers \"*.Cu\") (clearance -0.1) (uuid \"pb1\"))\n"
                "    (pad \"2\" smd roundrect (at 3 0) (size 1 1) (layers \"F.Cu\") (chamfer_ratio 60) (uuid \"pb2\")))\n"
                "  (footprint \"Lib:C1\" (layer \"F.Cu\") (at 20 50) (uuid \"fc1\")\n"
                "    (fp_rect (start -2 -2) (end 2 2) (layer \"F.CrtYd\") (uuid \"cr1\")))\n"
                "  (footprint \"Lib:C2\" (layer \"F.Cu\") (at 21 50) (uuid \"fc2\")\n"
                "    (fp_rect (start -2 -2) (end 2 2) (layer \"F.CrtYd\") (uuid \"cr2\"))\n"
                "    (pad \"1\" thru_hole circle (at -1 0) (size 0.8 0.8) (drill 0.4) (layers \"*.Cu\") (uuid \"cp1\"))\n"
                "    (pad \"\" np_thru_hole circle (at 0 1) (size 0.6 0.6) (drill 0.6) (layers \"*.Cu\") (uuid \"cp2\")))\n"
                "  (footprint \"Lib:CM\" (layer \"F.Cu\") (at 40 50) (uuid \"fcm\")\n"
                "    (fp_line (start 0 0) (end 2 0) (layer \"F.CrtYd\") (uuid \"crm\")))\n";
            BoardSession extra_sess;
            std::set<std::string> prev_ex;
            for (const std::string& text : {base_hdr + edge + ")\n",
                                            base_hdr + edge + dirty + ")\n",
                                            base_hdr + edge + ")\n",
                                            base_hdr + ")\n",
                                            base_hdr + edge + ")\n"}) {
                const auto fresh_b = read_board(text);
                DrcOptions one = opts;
                one.threads = 1;
                const auto expected = test::canonical(fresh_b, rx, run_drc(fresh_b, rx, one));
                std::set<std::string> now;
                for (int rep = 0; rep < 2; ++rep) {
                    auto edits = extra_sess.read(text, nullptr, static_cast<unsigned>(threads));
                    auto inc = extra_sess.check(rx, opts, std::move(edits));
                    REQUIRE(test::canonical(extra_sess.board, rx, inc) == expected);
                    for (const auto& v : inc.violations) now.insert(v.type);
                }
                for (const auto& t : now)
                    if (!prev_ex.count(t)) appeared.insert(t);
                for (const auto& t : prev_ex)
                    if (!now.count(t)) cleared.insert(t);
                prev_ex = std::move(now);
            }
        }

        // Schematic parity checks (all 7 types) create and clear incrementally.
        {
            Rules rp;
            rp.severities[vt::kFiltersMismatch] = "warning";
            const Netlist nl = read_netlist(
                "(export (version \"E\")"
                " (components"
                "  (comp (ref \"R1\") (value \"10k\") (footprint \"Lib:R_0402\") (fields (field (name \"MPN\") \"ABC\")) (libsource (lib \"L\") (part \"R1\")))"
                "  (comp (ref \"R2\") (value \"10k\") (footprint \"Lib:R_0402\") (libsource (lib \"L\") (part \"R2\"))))"
                " (libparts"
                "  (libpart (lib \"L\") (part \"R1\") (footprints (fp \"R_*\")))"
                "  (libpart (lib \"L\") (part \"R2\") (footprints (fp \"R_*\"))))"
                " (nets"
                "  (net (code \"1\") (name \"/A\") (node (ref \"R1\") (pin \"1\")) (node (ref \"R2\") (pin \"1\")))))");
            DrcOptions popts = opts;
            popts.netlist = &nl;
            DrcOptions pone = popts;
            pone.threads = 1;
            const std::string phdr =
                "(kicad_pcb (version 20260206) (layers (0 \"F.Cu\" signal) (2 \"B.Cu\" signal) (44 \"Edge.Cuts\" user))\n"
                "  (net 0 \"\") (net 1 \"/A\") (net 2 \"/B\")\n"
                "  (gr_rect (start -20 -20) (end 100 100) (fill no) (layer \"Edge.Cuts\") (uuid \"pe0\"))\n";
            const std::string bad_fps =
                "  (footprint \"Other:C\" (layer \"F.Cu\") (at 10 10) (uuid \"pf1\")\n"
                "    (property \"Reference\" \"R1\" (at 0 0) (layer \"F.SilkS\"))\n"
                "    (property \"Value\" \"22k\" (at 0 0) (layer \"F.Fab\"))\n"
                "    (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net 2 \"/B\") (uuid \"pp1\")))\n"
                "  (footprint \"Other:C\" (layer \"F.Cu\") (at 20 10) (uuid \"pf2\")\n"
                "    (property \"Reference\" \"R1\" (at 0 0) (layer \"F.SilkS\"))\n"
                "    (property \"Value\" \"22k\" (at 0 0) (layer \"F.Fab\"))\n"
                "    (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net 2 \"/B\") (uuid \"pp2\")))\n"
                "  (footprint \"Lib:R\" (layer \"F.Cu\") (at 30 10) (uuid \"pf3\")\n"
                "    (property \"Reference\" \"R9\" (at 0 0) (layer \"F.SilkS\"))\n"
                "    (property \"Value\" \"10k\" (at 0 0) (layer \"F.Fab\"))\n"
                "    (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net 1 \"/A\") (uuid \"pp3\")))\n";
            const std::string good_fps =
                "  (footprint \"Lib:R_0402\" (layer \"F.Cu\") (at 10 10) (uuid \"pf1\")\n"
                "    (property \"Reference\" \"R1\" (at 0 0) (layer \"F.SilkS\"))\n"
                "    (property \"Value\" \"10k\" (at 0 0) (layer \"F.Fab\"))\n"
                "    (property \"MPN\" \"ABC\" (at 0 0) (layer \"F.Fab\"))\n"
                "    (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net 1 \"/A\") (uuid \"pp1\")))\n"
                "  (footprint \"Lib:R_0402\" (layer \"F.Cu\") (at 20 10) (uuid \"pf2\")\n"
                "    (property \"Reference\" \"R2\" (at 0 0) (layer \"F.SilkS\"))\n"
                "    (property \"Value\" \"10k\" (at 0 0) (layer \"F.Fab\"))\n"
                "    (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net 1 \"/A\") (uuid \"pp2\")))\n";
            BoardSession psess;
            std::set<std::string> prev_p;
            for (const std::string& text : {phdr + good_fps + ")\n", phdr + bad_fps + ")\n", phdr + good_fps + ")\n"}) {
                const auto fresh_b = read_board(text, nullptr, ReadFields::Yes);
                const auto expected = test::canonical(fresh_b, rp, run_drc(fresh_b, rp, pone));
                std::set<std::string> now;
                for (int rep = 0; rep < 2; ++rep) {
                    auto edits = psess.read(text, nullptr, static_cast<unsigned>(threads));
                    auto inc = psess.check(rp, popts, std::move(edits));
                    REQUIRE(test::canonical(psess.board, rp, inc) == expected);
                    for (const auto& v : inc.violations) now.insert(v.type);
                }
                for (const auto& t : now)
                    if (!prev_p.count(t)) appeared.insert(t);
                for (const auto& t : prev_p)
                    if (!now.count(t)) cleared.insert(t);
                prev_p = std::move(now);
            }
        }

        CHECK(appeared == checked);
        CHECK(cleared == checked);
    }
}

TEST_CASE("a refill can change a keepout query without changing the zone outline", "[incremental][zones][reach]") {
    const auto dir = std::filesystem::path(HD_SOURCE_DIR) / "tests" / "kicad";
    const auto both = test::read_file(dir / "zone_query_both.kicad_pcb");
    Rules rules;
    rules.custom = std::make_shared<RuleFile>(
        parse_board_rules(test::read_file(dir / "zone_query_both.kicad_dru"), read_board(both)));
    REQUIRE(custom_rules_complete(rules));
    CHECK(reach_of(vt::kNotAllowed) == CheckReach::FullBoard);

    // Only the combined box of the two islands reaches the other pour.
    // Remove the second island, then restore it. Keep the first island.
    auto one = both;
    const std::string island = R"((filled_polygon (layer "In1.Cu") (pts (xy 10 13) (xy 20 13) (xy 20 16) (xy 10 16))))";
    const auto pos = one.find(island);
    REQUIRE(pos != std::string::npos);
    one.erase(pos, island.size());

    BoardSession session;
    for (const bool split : {true, false, true}) {
        const auto& text = split ? both : one;
        const auto fresh = read_board(text);
        const auto expected = test::canonical(fresh, rules, run_drc(fresh, rules, {1}));
        for (const bool repeat : {false, true}) {
            const bool first = !session.cache;
            auto edits = session.read(text);
            if (!first) {
                REQUIRE(edits.local);
                CHECK(edits.zones_changed == !repeat);
                CHECK(edits.old_fill(1, 0) == 0);
            }
            const auto result = session.check(rules, {4}, std::move(edits));
            REQUIRE(test::canonical(session.board, rules, result) == expected);
            int hits = 0;
            for (const auto& v : result.violations) {
                if (v.type != vt::kNotAllowed) continue;
                REQUIRE(v.items.size() == 1);
                CHECK(v.items.front().kind == ItemKind::Zone);
                CHECK(v.items.front().index == 1);
                ++hits;
            }
            CHECK(hits == (split ? 1 : 0));
        }
    }
}

TEST_CASE("moving a pad changes the first zone query for unchanged items", "[incremental][zones]") {
    const auto dir = std::filesystem::path(HD_SOURCE_DIR) / "tests" / "kicad";
    auto near = test::read_file(dir / "zone_query_paths.kicad_pcb");
    near.insert(near.rfind(')'), R"((segment (start 9.5 10.4205) (end 10.5 10.4205)
        (width 0.2) (layer "F.Cu") (net 0) (uuid probe)))");
    auto text = test::read_file(dir / "zone_query_paths.kicad_dru");
    text += R"rule((rule probe (condition "A.intersectsKeepout('spoke0')") (constraint clearance (min 0.12mm)))
(rule deny (condition "A.intersectsKeepout('path0')") (constraint disallow zone)))rule";
    Rules rules;
    rules.custom = std::make_shared<RuleFile>(parse_board_rules(text, read_board(near)));
    REQUIRE(custom_rules_complete(rules));
    DrcOptions options;
    options.creepage_kicad = true;
    BoardSession session;
    auto step = [&](const std::string& board, int clearance, int path) {
        const auto fresh = read_board(board);
        options.threads = 1;
        const auto full = run_drc(fresh, rules, options);
        options.threads = 4;
        for (int i = 0; i < 2; ++i) {
            const bool first = !session.cache;
            auto edits = session.read(board);
            if (!first) {
                REQUIRE(edits.local);
                CHECK(edits.old_fill(0, 0) == 0);
                CHECK(edits.tracks.prev.at(0) == 0);
            }
            const auto result = session.check(rules, options, std::move(edits));
            CHECK(test::canonical(session.board, rules, result) == test::canonical(fresh, rules, full));
            auto count = [&](std::string_view type) {
                return std::count_if(result.violations.begin(), result.violations.end(),
                                     [&](const auto& v) { return v.type == type; });
            };
            CHECK(count(vt::kClearance) == clearance);
            CHECK(count(vt::kCreepage) == path);
            CHECK(count(vt::kNotAllowed) == path);
        }
    };
    step(near, 0, 1);
    // The thermal rule no longer asks about the outline before the clearance rule.
    auto moved = near;
    auto move_pad = [&](std::string_view from, std::string_view to) {
        const auto pos = moved.find(from);
        REQUIRE(pos != std::string::npos);
        moved.replace(pos, from.size(), to);
    };
    move_pad("(at 8 10 0)", "(at 18 10 0)");
    step(moved, 1, 1);
    // Without a path the disallow rule asks about the fill first.
    move_pad("(at 63 10 0)", "(at 73 10 0)");
    step(moved, 1, 0);
    step(near, 0, 1);
}

TEST_CASE("an island changes the shared zone answer for an unchanged pair", "[incremental][zones][reach]") {
    const auto dir = std::filesystem::path(HD_SOURCE_DIR) / "tests" / "kicad";
    const auto original = test::read_file(dir / "zone_query_mixed.kicad_pcb");
    Rules rules;
    rules.custom = std::make_shared<RuleFile>(
        parse_board_rules(test::read_file(dir / "zone_query_mixed.kicad_dru"), read_board(original)));
    REQUIRE(custom_rules_complete(rules));

    // The 'either' rule asks about the fill first. A second island inside
    // the area changes the answer for the track beside the first island.
    auto extra = original;
    constexpr std::string_view last_point = "(xy 34 16)))";
    const auto end = extra.find(last_point);
    REQUIRE(end != std::string::npos);
    extra.insert(end + last_point.size(),
                 R"( (filled_polygon (layer "In1.Cu") (pts (xy 33.2 9) (xy 33.8 9) (xy 33.8 11) (xy 33.2 11))))");

    BoardSession session;
    for (bool added : {false, true, false}) {
        const auto& text = added ? extra : original;
        const auto fresh = read_board(text);
        const auto expected = test::canonical(fresh, rules, run_drc(fresh, rules, {1}));
        for (bool repeat : {false, true}) {
            const bool first = !session.cache;
            auto edits = session.read(text);
            if (!first) {
                REQUIRE(edits.local);
                CHECK(edits.zones_changed == !repeat);
                CHECK(edits.old_fill(2, 0) == 0);
                CHECK(edits.tracks.prev.at(1) == 1);
            }
            const auto result = session.check(rules, {4}, std::move(edits));
            CHECK(test::canonical(session.board, rules, result) == expected);
            std::set<int> tracks;
            for (const auto& v : result.violations)
                if (v.type == vt::kClearance)
                    for (const auto& item : v.items)
                        if (item.kind == ItemKind::Track) tracks.insert(item.index);
            CHECK(tracks == (added ? std::set<int>{2, 3} : std::set<int>{1, 2, 3}));
        }
    }
}

TEST_CASE("zone refill edits preserve the byte order of a full report", "[incremental][zones]") {
    std::mt19937 random(45001);
    for (bool propagate : {false, true}) {
        test::ZoneEditSequence seq;
        seq.options.propagate_nets = propagate;
        seq.options.all_track_errors = !propagate;
        seq.options.threads = propagate ? 4 : 1;
        auto first = seq.render();
        REQUIRE(seq.compare(first, seq.session.read(first)));
        for (unsigned step = 0; step < 300; ++step) {
            const auto text = seq.change(random() % 256);
            INFO(step << " " << text);
            auto edits = seq.session.read(text);
            CAPTURE(edits.parsed, edits.local, edits.zones_changed);
            REQUIRE(seq.compare(text, std::move(edits)));
        }
    }
}

TEST_CASE("zone refill diffs islands, reuses unchanged fills, and falls back on metadata edits", "[incremental][zones]") {
    test::ZoneEditSequence seq;
    const auto base = seq.render();
    auto e0 = seq.session.read(base);
    CHECK_FALSE(e0.local);
    REQUIRE(seq.compare(base, std::move(e0)));
    const auto* tracks_ptr = seq.session.board.tracks.data();

    // Unchanged refill: reformat indentation and decimal precision across both zones.
    seq.z0.indent = 2;
    seq.z1.indent = 2;
    const auto reformatted = seq.render();
    auto e1 = seq.session.read(reformatted);
    CHECK(e1.local);
    CHECK_FALSE(e1.zones_changed);
    CHECK(e1.parsed == 2);
    CHECK(seq.session.board.tracks.data() == tracks_ptr);
    REQUIRE(seq.compare(reformatted, std::move(e1)));

    // Reorder islands inside z0: both islands still match by geometry hash.
    seq.z0.reversed_order = true;
    const auto reordered = seq.render();
    auto e2 = seq.session.read(reordered);
    CHECK(e2.local);
    CHECK_FALSE(e2.zones_changed);
    CHECK(e2.old_fill(0, 0) == 1);
    CHECK(e2.old_fill(0, 1) == 0);
    REQUIRE(seq.compare(reordered, std::move(e2)));

    // Change only island 0 (introduce a keyhole hole) while island 1 stays unchanged.
    seq.z0.reversed_order = false;
    seq.z0.island0_mode = 2;
    const auto holed = seq.render();
    auto e3 = seq.session.read(holed);
    CHECK(e3.local);
    CHECK(e3.zones_changed);
    CHECK(e3.old_fill(0, 0) == -1);
    CHECK(e3.old_fill(0, 1) == 0);  // island 1 was at index 0 before un-reversing
    REQUIRE(seq.compare(holed, std::move(e3)));

    // Resize the hole inside island 0: island 0 dirty, island 1 unchanged.
    seq.z0.island0_mode = 3;
    const auto holed2 = seq.render();
    auto e4 = seq.session.read(holed2);
    CHECK(e4.local);
    CHECK(e4.zones_changed);
    CHECK(e4.old_fill(0, 0) == -1);
    CHECK(e4.old_fill(0, 1) == 1);
    REQUIRE(seq.compare(holed2, std::move(e4)));

    // Remove island 1 from z0 while keeping island 0.
    seq.z0.island1_mode = 3;
    const auto removed_island = seq.render();
    auto e5 = seq.session.read(removed_island);
    CHECK(e5.local);
    CHECK(e5.zones_changed);
    CHECK(e5.old_fill(0, 0) == 0);
    CHECK(e5.new_fill(0, 1).first == -1);
    REQUIRE(seq.compare(removed_island, std::move(e5)));

    // Add island 1 back with shifted coordinates (lines shift for z1, track, via).
    seq.z0.island1_mode = 1;
    const auto added_island = seq.render();
    auto e6 = seq.session.read(added_island);
    CHECK(e6.local);
    CHECK(e6.zones_changed);
    CHECK(e6.old_fill(0, 0) == 0);
    CHECK(e6.old_fill(0, 1) == -1);
    REQUIRE(seq.compare(added_island, std::move(e6)));

    // Toggle filled flag (unfill then refill): updates "zones not filled" note in place.
    seq.z0.filled = false;
    const auto unfilled = seq.render();
    auto e7 = seq.session.read(unfilled);
    CHECK(e7.local);
    CHECK(e7.zones_changed);
    REQUIRE(seq.compare(unfilled, std::move(e7)));
    seq.z0.filled = true;
    const auto refilled = seq.render();
    auto e8 = seq.session.read(refilled);
    CHECK(e8.local);
    CHECK(e8.zones_changed);
    REQUIRE(seq.compare(refilled, std::move(e8)));

    // Combined track move + zone refill: uses Loader path with island-by-island diffing.
    seq.track_x = 3.2;
    seq.z1.island1_mode = 2;
    const auto combined = seq.render();
    auto e9 = seq.session.read(combined);
    CHECK(e9.local);
    CHECK(e9.zones_changed);
    CHECK(e9.tracks.prev[0] == -1);
    CHECK(e9.old_fill(1, 0) == 0);
    CHECK(e9.old_fill(1, 1) == -1);
    REQUIRE(seq.compare(combined, std::move(e9)));

    // Zone net change and zone layer change fall back cleanly to a full check.
    seq.z0.net = 2;
    const auto net_changed = seq.render();
    auto e10 = seq.session.read(net_changed);
    CHECK_FALSE(e10.local);
    REQUIRE(seq.compare(net_changed, std::move(e10)));

    seq.z0.back = true;
    const auto layer_changed = seq.render();
    auto e11 = seq.session.read(layer_changed);
    CHECK_FALSE(e11.local);
    REQUIRE(seq.compare(layer_changed, std::move(e11)));
}

TEST_CASE("zone refill handles keepout custom rules, groups, teardrops, and parallel dirty fills", "[incremental][zones]") {
    // 1. Custom rule with intersectsKeepout: changing one island into a keepout changes the
    //    zone's area class and must invalidate the zone's other (unchanged) island too.
    {
        auto make_board = [](double x2) {
            std::ostringstream s;
            s << "(kicad_pcb (layers (0 F.Cu signal) (2 B.Cu signal)) (net 1 A) (net 2 B)\n"
              << "(zone (net 0) (layer F.Cu) (name \"K1\") (uuid \"k1\") "
                 "(keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed)) "
                 "(polygon (pts (xy 10 0) (xy 14 0) (xy 14 4) (xy 10 4))))\n"
              << "(zone (net 1) (layer F.Cu) (uuid \"z1\") (fill yes) "
                 "(polygon (pts (xy 0 0) (xy 15 0) (xy 15 4) (xy 0 4)))\n"
              << "  (filled_polygon (layer F.Cu) (pts (xy 0 0) (xy 2 0) (xy 2 2) (xy 0 2)))\n"
              << "  (filled_polygon (layer F.Cu) (pts (xy 6 0) (xy " << x2 << " 0) (xy " << x2 << " 2) (xy 6 2))))\n"
              << "(segment (start 2.4 0) (end 2.4 2) (width 0.2) (layer F.Cu) (net 2) (uuid \"t0\"))\n"
              << ")";
            return s.str();
        };
        test::EditSequence seq;
        seq.rules.clearance = 200000;
        seq.rules.custom = std::make_shared<RuleFile>(parse_rule_file(
            "(version 1)\n"
            "(rule wide_in_keepout\n"
            "  (condition \"A.intersectsKeepout('K1')\")\n"
            "  (constraint clearance (min 0.8mm)))\n",
            {{"F.Cu"}, {"B.Cu"}}));
        const auto b0 = make_board(8.0);
        REQUIRE(seq.compare(b0, seq.session.read(b0)));
        // Extend island 1 into K1 (x2 = 11.0): island 0 stays at [0,2] but now inherits the 0.8 mm
        // rule against track t0 at x=2.4!
        const auto b1 = make_board(11.0);
        auto e1 = seq.session.read(b1);
        CHECK(e1.local);
        REQUIRE(seq.compare(b1, std::move(e1)));
        // Shrink island 1 back out of K1: violation against island 0 must disappear.
        auto e2 = seq.session.read(b0);
        CHECK(e2.local);
        REQUIRE(seq.compare(b0, std::move(e2)));
    }

    // 2. Board with a (group ...), a teardrop zone, duplicate identical islands, and a formatting-
    //    only edit on a keepout zone: stays local and matches fresh run byte-for-byte.
    {
        auto make_board = [](bool dup_island, bool shift_td, bool fmt_keepout) {
            std::ostringstream s;
            s << "(kicad_pcb (version 20250210) (layers (0 F.Cu signal) (2 B.Cu signal)) (net 0 \"\") (net 1 A) (net 2 B)\n"
              << "(zone (net 0) (layer F.Cu) (name \"K\") (uuid \"k0\") "
              << (fmt_keepout ? "  " : "")
              << "(keepout (tracks not_allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed)) "
                 "(polygon (pts (xy 20 0) (xy 22 0) (xy 22 2) (xy 20 2))))\n"
              << "(zone (net 1) (layer F.Cu) (uuid \"z0\") (fill yes) "
                 "(polygon (pts (xy 0 0) (xy 6 0) (xy 6 4) (xy 0 4)))\n"
              << "  (filled_polygon (layer F.Cu) (pts (xy 0 0) (xy 2 0) (xy 2 2) (xy 0 2)))";
            if (dup_island) s << "\n  (filled_polygon (layer F.Cu) (pts (xy 0 0) (xy 2 0) (xy 2 2) (xy 0 2)))";
            s << "\n)\n"
              << "(zone (net 2) (layer F.Cu) (uuid \"td0\") (attr (teardrop (type padvia))) (fill yes) "
                 "(polygon (pts (xy 1 0) (xy 5 0) (xy 5 4) (xy 1 4)))\n"
              << "  (filled_polygon (layer F.Cu) (pts (xy " << (shift_td ? 2.1 : 2.5) << " 0) (xy 4 0) (xy 4 2) (xy "
              << (shift_td ? 2.1 : 2.5) << " 2)))\n)\n"
              << "(segment (start 0.5 0.5) (end 1.5 0.5) (width 0.2) (layer F.Cu) (net 1) (uuid \"u0\"))\n"
              << "(group \"G1\" (uuid \"g0\") (members \"u0\"))\n"
              << ")";
            return s.str();
        };
        test::EditSequence seq;
        seq.rules.clearance = 300000;
        const auto b0 = make_board(false, false, false);
        REQUIRE(seq.compare(b0, seq.session.read(b0)));
        const auto b1 = make_board(true, true, true);
        auto e1 = seq.session.read(b1);
        CHECK(e1.local);
        CHECK(e1.zones_changed);
        REQUIRE(seq.compare(b1, std::move(e1)));
        auto e2 = seq.session.read(b0);
        CHECK(e2.local);
        CHECK(e2.zones_changed);
        REQUIRE(seq.compare(b0, std::move(e2)));
    }

    // 3. Large multi-zone board (>4 MiB) with many changed zones and dirty fills on 4 threads:
    //    exercises parallel changed-element parsing, parallel ring parsing, parallel polygon
    //    building, and parallel dirty-fill checking.
    {
        std::string filler;
        for (int j = 0; j < 180; ++j)
            filler += " (fp_line (start 0 0) (end 1 1) (stroke (width 0.12)) (layer \"F.SilkS\"))";
        auto make_large = [&](bool refill) {
            std::ostringstream s;
            s << "(kicad_pcb (layers (0 F.Cu signal) (2 B.Cu signal)) (net 1 A) (net 2 B)\n";
            for (int i = 0; i < 340; ++i)
                s << "(footprint \"Lib:R\" (layer \"F.Cu\") (at " << (i * 5) << " 20) (uuid \"f" << i << "\")" << filler
                  << ")\n";
            for (int i = 0; i < 12; ++i)
                s << "(segment (start " << (i * 10 + 2.15) << " 0) (end " << (i * 10 + 2.15)
                  << " 2) (width 0.2) (layer F.Cu) (net 2) (uuid \"t" << i << "\"))\n";
            for (int i = 0; i < 6; ++i) {
                const double x0 = i * 10.0;
                const double x1 = x0 + (refill && i < 3 ? 2.1 : 1.5);
                s << "(zone (net 1) (layer F.Cu) (uuid \"z" << i << "\") (fill yes) "
                  << "(polygon (pts (xy " << x0 << " 0) (xy " << (x0 + 5) << " 0) (xy " << (x0 + 5) << " 4) (xy " << x0
                  << " 4)))\n"
                  << (refill ? "  " : " ")
                  << "(filled_polygon (layer F.Cu) (pts (xy " << x0 << " 0) (xy " << x1 << " 0) (xy " << x1
                  << " 2) (xy " << x0 << " 2)))\n"
                  << (refill ? "  " : " ")
                  << "(filled_polygon (layer F.Cu) (pts (xy " << (x0 + 3) << " 0) (xy " << (x0 + 4) << " 0) (xy "
                  << (x0 + 4) << " 2) (xy " << (x0 + 3) << " 2)))\n"
                  << ")\n";
            }
            s << ")";
            return s.str();
        };
        const auto b0 = make_large(false);
        const auto b1 = make_large(true);
        REQUIRE(b0.size() > (std::size_t{4} << 20));
        test::EditSequence seq;
        seq.rules.clearance = 200000;
        seq.options.threads = 4;
        REQUIRE(seq.compare(b0, seq.session.read(b0, nullptr, 4)));
        auto e1 = seq.session.read(b1, nullptr, 4);
        CHECK(e1.local);
        CHECK(e1.zones_changed);
        CHECK(e1.parsed == 6);
        CHECK(e1.old_fill(0, 0) == -1);
        CHECK(e1.old_fill(0, 1) == 1);
        CHECK(e1.old_fill(4, 0) == 0);
        CHECK(e1.old_fill(4, 1) == 1);
        REQUIRE(seq.compare(b1, std::move(e1)));
    }
}

TEST_CASE("zone refill handles zone-only boards, via re-netting, dangling, notes, and metadata fallbacks", "[incremental][zones]") {
    // 1. Zone-only board (zero shapes): incremental zone_pairs without a broad-phase grid.
    {
        auto make_board = [](double x1) {
            std::ostringstream s;
            s << "(kicad_pcb (version 20250210) (layers (0 F.Cu signal) (2 B.Cu signal)) (net 0 \"\") (net 1 A) (net 2 B)\n"
              << "(zone (net 1) (layer F.Cu) (uuid \"za\") (fill yes) "
                 "(polygon (pts (xy 0 0) (xy 5 0) (xy 5 4) (xy 0 4)))\n"
              << "  (filled_polygon (layer F.Cu) (pts (xy 0 0) (xy " << x1 << " 0) (xy " << x1 << " 2) (xy 0 2))))\n"
              << "(zone (net 2) (layer F.Cu) (uuid \"zb\") (fill yes) "
                 "(polygon (pts (xy 2 0) (xy 8 0) (xy 8 4) (xy 2 4)))\n"
              << "  (filled_polygon (layer F.Cu) (pts (xy 2.5 0) (xy 6 0) (xy 6 2) (xy 2.5 2))))\n"
              << ")";
            return s.str();
        };
        test::EditSequence seq;
        seq.rules.clearance = 300000;
        const auto b0 = make_board(2.0);
        REQUIRE(seq.compare(b0, seq.session.read(b0)));
        const auto b1 = make_board(2.6);
        auto e1 = seq.session.read(b1);
        CHECK(e1.local);
        CHECK(e1.zones_changed);
        REQUIRE(seq.compare(b1, std::move(e1)));
        auto e2 = seq.session.read(b0);
        CHECK(e2.local);
        CHECK(e2.zones_changed);
        REQUIRE(seq.compare(b0, std::move(e2)));
    }

    // 2. Via re-netting from a zone fill and dangling check across a zone's islands on a
    //    shorting track of another net.
    {
        auto make_board = [](bool island1_covers_end, bool touch_via) {
            std::ostringstream s;
            s << "(kicad_pcb (version 20250210) (layers (0 F.Cu signal) (2 B.Cu signal)) (net 0 \"\") (net 1 A) (net 2 B)\n"
              << "(zone (net 1) (layer F.Cu) (uuid \"z1\") (fill yes) "
                 "(polygon (pts (xy 0 0) (xy 15 0) (xy 15 5) (xy 0 5)))\n"
              << "  (filled_polygon (layer F.Cu) (pts (xy 0 0) (xy 2 0) (xy 2 2) (xy 0 2)))\n"
              << "  (filled_polygon (layer F.Cu) (pts (xy 3.5 0) (xy " << (island1_covers_end ? 5.5 : 4.2)
              << " 0) (xy " << (island1_covers_end ? 5.5 : 4.2) << " 2) (xy 3.5 2)))";
            if (touch_via) s << "\n  (filled_polygon (layer F.Cu) (pts (xy 9 0) (xy 11 0) (xy 11 2) (xy 9 2)))";
            s << "\n)\n"
              << "(segment (start 1 1) (end 5 1) (width 0.2) (layer F.Cu) (net 2) (uuid \"t0\"))\n"
              << "(via (at 10 1) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (net 2) (uuid \"v0\"))\n"
              << ")";
            return s.str();
        };
        test::EditSequence seq;
        seq.options.propagate_nets = true;
        const auto b0 = make_board(false, false);
        REQUIRE(seq.compare(b0, seq.session.read(b0)));
        const auto b1 = make_board(true, true);
        auto e1 = seq.session.read(b1);
        CHECK(e1.local);
        CHECK(e1.zones_changed);
        REQUIRE(seq.compare(b1, std::move(e1)));
        auto e2 = seq.session.read(b0);
        CHECK(e2.local);
        CHECK(e2.zones_changed);
        REQUIRE(seq.compare(b0, std::move(e2)));
    }

    // 3. Note after a line-shifted zone falls back cleanly to Loader so note line numbers stay
    //    exact, and zone metadata edits + malformed fill coordinates behave identically to fresh.
    {
        auto make_board = [](const std::string& zone_extra, bool extra_line, bool drop_zone) {
            std::ostringstream s;
            s << "(kicad_pcb (version 20250210) (layers (0 F.Cu signal) (2 B.Cu signal)) (net 0 \"\") (net 1 A) (net 2 B)\n";
            if (!drop_zone) {
                s << "(zone (net 1) (layer F.Cu) (uuid \"z1\") " << zone_extra
                  << "(polygon (pts (xy 0 0) (xy 4 0) (xy 4 4) (xy 0 4)))\n";
                if (extra_line) s << "\n";
                s << "  (filled_polygon (layer F.Cu) (pts (xy 0 0) (xy 2 0) (xy 2 2) (xy 0 2))))\n";
            }
            // Text on copper layer after the zone produces a note carrying its line number.
            s << "(gr_text \"X\" (at 8 8) (layer F.Cu))\n"
              << "(segment (start 0 5) (end 2 5) (width 0.2) (layer F.Cu) (net 2) (uuid \"t0\"))\n"
              << ")";
            return s.str();
        };
        test::EditSequence seq;
        const auto b0 = make_board("(fill yes) ", false, false);
        REQUIRE(seq.compare(b0, seq.session.read(b0)));
        // Line shift before a note-emitting item: Loader rebuilds notes cleanly while staying local.
        const auto b_shift = make_board("(fill yes) ", true, false);
        auto e_shift = seq.session.read(b_shift);
        CHECK(e_shift.local);
        REQUIRE(seq.compare(b_shift, std::move(e_shift)));
        // Zone clearance / priority / name / filled-with-fills / zone-removed all fall back cleanly.
        for (const std::string& extra : {"(connect_pads (clearance 0.4)) (fill yes) ", "(priority 2) (fill yes) ",
                                         "(locked yes) (fill yes) ", "(fill yes (hatch_gap 1.7)) ",
                                         "(placement (enabled yes) (group X)) (fill yes) ",
                                         "(connect_pads yes) (fill yes) ", "(fill yes (thermal_gap 0.7)) ",
                                         "(name \"Z2\") (fill yes) ", "(fill no) "}) {
            const auto b = make_board(extra, false, false);
            auto e = seq.session.read(b);
            CHECK_FALSE(e.local);
            REQUIRE(seq.compare(b, std::move(e)));
            REQUIRE(seq.compare(b0, seq.session.read(b0)));
        }
        const auto b_drop = make_board("(fill yes) ", false, true);
        auto e_drop = seq.session.read(b_drop);
        CHECK_FALSE(e_drop.local);
        REQUIRE(seq.compare(b_drop, std::move(e_drop)));
        REQUIRE(seq.compare(b0, seq.session.read(b0)));
        // Bad coordinate inside a filled_polygon throws ParseError cleanly.
        std::string bad = b0;
        const auto pos = bad.find("(xy 2 2)");
        REQUIRE(pos != std::string::npos);
        bad.replace(pos, 8, "(xy bad 2)");
        CHECK_THROWS_AS(seq.session.read(bad), ParseError);
    }
}

namespace {

bool connectivity_equal(const Connectivity& a, const Connectivity& b) {
    const auto& x = a.graph;
    const auto& y = b.graph;
    if (x.tracks != y.tracks || x.vias != y.vias || x.pads != y.pads || x.clusters != y.clusters ||
        x.start != y.start || x.links != y.links || x.nodes.size() != y.nodes.size()) return false;
    for (std::size_t i = 0; i < x.nodes.size(); ++i) {
        const auto& u = x.nodes[i];
        const auto& v = y.nodes[i];
        if (u.kind != v.kind || u.index != v.index || u.fill != v.fill || u.layers != v.layers ||
            u.first_layer != v.first_layer || u.net != v.net || u.cluster != v.cluster) return false;
    }
    return a.track_net == b.track_net && a.via_net == b.via_net && a.graphic_net == b.graphic_net &&
           a.via == b.via && a.pad == b.pad &&
           a.free_pad_net == b.free_pad_net && a.renetted == b.renetted && a.ambiguous == b.ambiguous &&
           a.track_links == b.track_links;
}

}  // namespace

TEST_CASE("incremental checks keep path warnings after unrelated edits", "[incremental][connectivity]") {
    DrcOptions opts;
    opts.threads = GENERATE(1, 8);
    const std::string prefix = R"pcb((kicad_pcb (version 20241229) (layers (0 F.Cu signal) (2 B.Cu signal))
(net 1 GND) (net 2 VCC)
(footprint P (layer F.Cu) (at 0 0) (uuid fp) (property "Reference" "J1")
 (pad "1" smd circle (at 0 0) (size 2 2) (layers F.Cu) (net 1) (uuid a))
 (pad "2" smd circle (at 10 0) (size 2 2) (layers F.Cu) (net 1) (uuid b)))
(segment (start 0 -0.5) (end 10 -0.5) (width 0.4) (layer F.Cu) (net 1) (uuid first))
)pcb";
    const std::string other = "(segment (start 0 0.5) (end 10 0.5) (width 0.2) (layer F.Cu) (net 1) (uuid second))";
    const std::string near = "(segment (start 4 1.3) (end 6 1.3) (width 0.2) (layer F.Cu) (net 2) (uuid near))";
    const std::string far = "(segment (start 40 30) (end 60 30) (width 0.2) (layer F.Cu) (net 2) (uuid far))";
    for (bool pair : {false, true}) {
        Rules rules;
        const std::string check = pair ? "clearance (min 0.8mm)" : "track_width (min 0.1mm)";
        rules.custom = std::make_shared<RuleFile>(parse_rule_file(
            "(version 1) (rule route (condition \"A.Width == 0.2mm && A.fromTo('J1-1','J1-2')\") (constraint " +
            check + "))", {{"F.Cu"}, {"B.Cu"}}));
        REQUIRE(rules.custom->errors.empty());
        BoardSession session;
        bool initial = true;
        auto step = [&](const std::string& items, bool warn) {
            const auto text = prefix + items + ")";
            const auto fresh = read_board(text);
            const auto full = run_drc(fresh, rules, opts);
            REQUIRE(full.ambiguous_paths == warn);
            for (int i = 0; i < 2; ++i) {
                CAPTURE(pair, items, i);
                auto edits = session.read(text);
                REQUIRE(edits.local == !initial);
                initial = false;
                const auto result = session.check(rules, opts, std::move(edits));
                CHECK(result.ambiguous_paths == warn);
                CHECK(test::canonical(session.board, rules, result) == test::canonical(fresh, rules, full));
            }
        };
        step(other + near, true);
        step(other + near + far, true);
        step(other + far, !pair);
        step(near + far, false);
        step(other + near, true);
    }
}

TEST_CASE("incremental connectivity and routing survive mixed edits in one session", "[incremental][connectivity][reach]") {
    const int threads = GENERATE(1, 8);
    DrcOptions opts;
    opts.threads = threads;
    Rules rules;
    rules.custom = std::make_shared<RuleFile>(parse_rule_file(R"dru((version 1)
(rule pair (condition "A.inDiffPair('DP')") (constraint length (max 7mm))
  (constraint skew (max 1mm) (within_diff_pairs)))
(rule gap (constraint diff_pair_gap (max 0.6mm)))
(rule tails (constraint diff_pair_uncoupled (max 1mm)))
(rule path (condition "A.fromTo('J1','J2')") (constraint track_width (min 0.3mm))
  (constraint via_diameter (min 0.8mm)) (constraint via_count (max 0)))
)dru", {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(rules.custom->errors.empty());
    std::string text = R"pcb((kicad_pcb (version 20241229) (layers (0 F.Cu signal) (2 B.Cu signal))
(net 1 DP+) (net 2 DP-) (net 3 SIG) (net 4 AUX)
(segment (start 10 10) (end 16 10) (width 0.2) (layer F.Cu) (net 1) (uuid pos))
(segment (start 10 11) (end 16 11) (width 0.2) (layer F.Cu) (net 2) (uuid neg))
(segment (start 100 100) (end 104 100) (width 0.2) (layer F.Cu) (net 4) (uuid far))
(footprint P (layer F.Cu) (at 0 0) (uuid a) (property "Reference" "J1")
  (pad "1" smd circle (at 0 0) (size 1 1) (layers F.Cu) (net 3) (uuid start)))
(footprint P (layer B.Cu) (at 20 0) (uuid b) (property "Reference" "J2")
  (pad "1" smd circle (at 0 0) (size 1 1) (layers B.Cu) (net 3) (uuid end)))
(segment (start 0 0) (end 10 0) (width 0.2) (layer F.Cu) (net 3) (uuid first))
(via (at 10 0) (size 0.6) (drill 0.3) (layers F.Cu B.Cu) (net 3) (uuid via))
(segment (start 10 0) (end 20 0) (width 0.4) (layer B.Cu) (net 3) (uuid last))
(footprint NT (layer F.Cu) (at 50 50) (uuid nt) (net_tie_pad_groups "1,2")
  (pad "1" smd rect (at 0 0) (size 1 1) (layers F.Cu) (net 3) (uuid s))
  (pad "2" smd rect (at 0.8 0) (size 1 1) (layers F.Cu) (net 4) (uuid t)))))pcb";
    BoardSession session;
    std::shared_ptr<ConnectivityCache> cache;
    // A full pass has no count of incrementally rebuilt nets.
    auto step = [&](std::string_view before, std::string_view after, std::optional<std::size_t> rebuilt = 2) {
        CAPTURE(threads, before, after);
        const auto pos = text.find(before);
        REQUIRE(pos != std::string::npos);
        text.replace(pos, before.size(), after);
        const auto fresh = read_board(text);
        const auto graph = compute_connectivity(fresh, true, false);
        auto one = opts;
        one.threads = 1;
        const auto expected = test::canonical(fresh, rules, run_drc(fresh, rules, one));
        std::map<std::string, int> first;
        for (bool repeat : {false, true}) {
            CAPTURE(repeat);
            auto edits = session.read(text);
            REQUIRE(edits.local == (rebuilt.has_value() || repeat));
            if (repeat) REQUIRE(edits.parsed == 0);
            ConnectivityStats stats;
            auto actual = update_connectivity(session.board, true, false, cache, &edits, &stats);
            REQUIRE(connectivity_equal(actual, graph));
            REQUIRE(stats.incremental == edits.local);
            auto result = session.check(rules, opts, std::move(edits));
            REQUIRE(test::canonical(session.board, rules, result) == expected);
            CHECK(session.last_connectivity_stats().incremental == stats.incremental);
            CHECK(session.last_connectivity_stats().rebuilt_nets == stats.rebuilt_nets);
            if (repeat) CHECK(stats.rebuilt_nets == 0);
            else if (rebuilt) CHECK(stats.rebuilt_nets == *rebuilt);
            for (const auto& v : result.violations)
                if (!v.items.empty()) first.emplace(v.type, v.items.front().index);
        }
        return first;
    };
    const auto initial = step("", "", std::nullopt);
    CHECK(initial.count(vt::kDiffPairGap));
    CHECK_FALSE(initial.count(vt::kSkew));
    CHECK_FALSE(initial.count(vt::kShorting));
    CHECK(initial.count(vt::kViaCount));
    // Change only the assigned net of a remote track. Neither member of
    // the parallel pair moves. Skew points at the shorter side each time.
    const auto neg = step("(net 4) (uuid far)", "(net 2) (uuid far)");
    CHECK(neg.at(vt::kLength) == 1);
    CHECK(neg.at(vt::kSkew) == 0);
    CHECK(neg.count(vt::kDiffPairUncoupled));
    CHECK(step("(net_tie_pad_groups \"1,2\")", "").count(vt::kShorting));
    const auto pos = step("(net 2) (uuid far)", "(net 1) (uuid far)");
    CHECK(pos.at(vt::kLength) == 0);
    CHECK(pos.at(vt::kSkew) == 1);
    CHECK_FALSE(step("(uuid nt)", "(uuid nt) (net_tie_pad_groups \"1,2\")").count(vt::kShorting));
    // A layer change at J2 disconnects an unchanged via and the first
    // segment from the selected path. Renaming the endpoint does the same.
    const std::string back = "(layer B.Cu) (net 3) (uuid last)";
    const std::string front = "(layer F.Cu) (net 3) (uuid last)";
    const auto broken = step(back, front, 1);
    CHECK_FALSE(broken.count(vt::kViaCount));
    CHECK_FALSE(broken.count(vt::kViaDiameter));
    CHECK_FALSE(broken.count(vt::kTrackWidth));
    CHECK(step(front, back, 1).count(vt::kViaDiameter));
    CHECK_FALSE(step("\"J2\"", "\"J3\"", 1).count(vt::kTrackWidth));
    CHECK(step("\"J3\"", "\"J2\"", 1).count(vt::kTrackWidth));
    const auto renamed = step("(net 2 DP-)", "(net 2 OTHER)", std::nullopt);
    CHECK_FALSE(renamed.count(vt::kSkew));
    CHECK_FALSE(renamed.count(vt::kDiffPairGap));
    CHECK(step("(net 2 OTHER)", "(net 2 DP-)", std::nullopt).count(vt::kDiffPairGap));
    CHECK_FALSE(step("(net 1) (uuid far)", "(net 4) (uuid far)").count(vt::kLength));
}

TEST_CASE("a local edit crosses the large arc box by one nm", "[incremental][connectivity]") {
    for (bool reverse : {false, true}) {
        BoardSession session;
        std::shared_ptr<ConnectivityCache> cache;
        for (const std::string y : {"9.699997", "9.699998", "9.699997"}) {
            CAPTURE(reverse, y);
            const std::string arc = "(arc (start 10 10) (mid 30 10.1) (end 50 10) (width 0.2) (layer F.Cu) (net 1) (uuid a))\n";
            const std::string track = "(segment (start 19.99 " + y + ") (end 20.01 " + y +
                                      ") (width 0.2) (layer F.Cu) (net 1) (uuid b))\n";
            const auto text = "(kicad_pcb (layers (0 F.Cu signal) (2 B.Cu signal)) (net 1 A)\n" +
                              (reverse ? track + arc : arc + track) + ")";
            const bool warm = cache != nullptr;
            const auto edits = session.read(text);
            ConnectivityStats stats;
            const auto result = update_connectivity(session.board, true, true, cache, &edits, &stats);
            CHECK(stats.incremental == warm);
            CHECK(result.track_links.size() == (y == "9.699998" ? 1u : 0u));
            REQUIRE(connectivity_equal(result, compute_connectivity(read_board(text), true, true)));
        }
    }
}

TEST_CASE("incremental connectivity matches fresh pass on random edit sequences", "[incremental][connectivity]") {
    // Keep the original seeded sequences and repeat them with a graphic
    // and a zone. The graphic can join two nets with no pad to decide.
    const bool extended = GENERATE(false, true);
    for (bool propagate : {false, true}) {
        for (bool track_links : {false, true}) {
            std::mt19937 rng(43001u + (propagate ? 10u : 0u) + (track_links ? 1u : 0u));
            BoardSession session;
            std::shared_ptr<ConnectivityCache> cache;
            Rules rules;
            if (track_links) {
                rules.custom = std::make_shared<RuleFile>(
                    parse_rule_file("(version 1)(rule min_ang (constraint track_angle (min 45deg)))", {}));
            }
            DrcOptions opts;
            opts.propagate_nets = propagate;
            opts.threads = 1;

            std::array<std::string, 14> items;
            std::string header =
                "(kicad_pcb (layers (0 F.Cu signal) (1 In1.Cu signal) (2 B.Cu signal)) "
                "(net 0 \"\") (net 1 A) (net 2 B) (net 3 C) (net 4 D)\n";
            if (extended) header +=
                "(gr_rect (start 2 1) (end 3 2) (stroke (width 0.2) (type solid)) (fill yes) (layer F.Cu) (net 2) (uuid rect))\n"
                "(zone (net 1) (layer F.Cu) (uuid island) (fill yes) (connect_pads yes) "
                "(polygon (pts (xy -1 -1) (xy 2 -1) (xy 2 2) (xy -1 2))) "
                "(filled_polygon (layer F.Cu) (pts (xy -1 -1) (xy 2 -1) (xy 2 2) (xy -1 2))))\n";
            header +=
                "(footprint \"Lib:Anchor\" (layer \"F.Cu\") (at 0 0) (uuid \"fa0\") "
                "(pad \"1\" thru_hole circle (at 0 0) (size 0.8 0.8) (drill 0.4) (layers *.Cu) "
                "(remove_unused_layers yes) (net 1 A) (uuid \"pa0\")))\n"
                "(footprint \"Lib:Anchor\" (layer \"F.Cu\") (at 2 0) (uuid \"fa1\") "
                "(pad \"1\" smd rect (at 0 0) (size 0.6 0.6) (layers \"F.Cu\") (net 2 B) (uuid \"pa1\")))\n"
                "(footprint \"Lib:Anchor\" (layer \"F.Cu\") (at 4 0) (uuid \"fa2\") "
                "(pad \"1\" smd rect (at 0 0) (size 0.6 0.6) (layers \"F.Cu\") (net 3 C) (uuid \"pa2\")))\n"
                "(footprint \"Lib:Anchor\" (layer \"F.Cu\") (at 5 0) (uuid \"fa3\") "
                "(pad \"1\" smd rect (at 0 0) (size 0.6 0.6) (layers \"F.Cu\") (net 4 D) (uuid \"pa3\")))\n";

            auto make_item = [&](std::size_t slot, unsigned code) -> std::string {
                if (code % 7 == 0) return {};  // delete
                const int net = static_cast<int>(code % 5);
                const int x = (code / 5 % 11 == 10) ? 50 + static_cast<int>(code % 3) : static_cast<int>(code / 5 % 10);
                const int y = static_cast<int>(code / 55 % 4);
                const char* layer = (code / 220 % 3 == 0) ? "F.Cu" : (code / 220 % 3 == 1 ? "In1.Cu" : "B.Cu");
                std::ostringstream s;
                if (slot < 6) {
                    s << "(segment (start " << x << " " << y << ") (end " << (x + 1) << " " << ((y + 1) % 3)
                      << ") (width 0.3) (layer " << layer << ") (net " << net << ") (uuid \"s" << slot << "\"))";
                } else if (slot < 8) {
                    s << "(arc (start " << x << " " << y << ") (mid " << (x + 1) << " " << (y + 1)
                      << ") (end " << (x + 2) << " " << y << ") (width 0.3) (layer " << layer
                      << ") (net " << net << ") (uuid \"a" << slot << "\"))";
                } else if (slot < 11) {
                    s << "(via (at " << x << " " << y << ") (size 0.6) (drill 0.3) (layers F.Cu B.Cu) "
                      << "(remove_unused_layers yes) (net " << net << ") (uuid \"v" << slot << "\"))";
                } else {
                    const int pnet = 1 + static_cast<int>(code % 4);
                    s << "(footprint \"Lib:P\" (layer \"F.Cu\") (at " << x << " " << y << ") (uuid \"fp" << slot
                      << "\") (pad \"1\" smd rect (at 0 0) (size 0.5 0.5) (layers \"F.Cu\") (net " << pnet
                      << ") (uuid \"pd" << slot << "\")))";
                }
                return s.str();
            };

            bool previous_ambiguous = false;
            auto compare = [&](const std::string& text) {
                auto edits = session.read(text);
                ConnectivityStats stats;
                const auto inc = update_connectivity(session.board, propagate, track_links, cache,
                                                     edits.local ? &edits : nullptr, &stats);
                const auto fresh_board = read_board(text);
                const auto fresh = compute_connectivity(fresh_board, propagate, track_links);
                CAPTURE(extended, propagate, track_links, edits.local, previous_ambiguous, fresh.ambiguous);
                REQUIRE(connectivity_equal(inc, fresh));
                // These sequences have fixed fills and options, and change
                // only tracks, vias and pads with assigned nets. A local
                // step must reuse the graph unless one end is ambiguous.
                const bool eligible = edits.local && !previous_ambiguous && !fresh.ambiguous;
                REQUIRE(stats.incremental == eligible);
                previous_ambiguous = fresh.ambiguous != 0;

                auto inc_res = session.check(rules, opts, std::move(edits));
                auto fresh_res = run_drc(fresh_board, rules, opts);
                REQUIRE(test::canonical(session.board, rules, std::move(inc_res)) ==
                        test::canonical(fresh_board, rules, std::move(fresh_res)));
                REQUIRE(session.last_connectivity_stats().incremental == eligible);
                return stats.incremental;
            };

            std::size_t inc_steps = 0;
            for (unsigned step = 0; step < 200; ++step) {
                const std::size_t slot = rng() % items.size();
                items[slot] = make_item(slot, rng());
                if (step % 17 == 10) std::swap(items[0], items[1]);
                std::string text = header;
                for (const auto& it : items)
                    if (!it.empty()) text += it + "\n";
                text += ")";

                CAPTURE(step);
                if (compare(text)) ++inc_steps;
            }
            if (extended) {
                // Exercise known warm edits even if random contacts were
                // ambiguous. The pad at the origin fixes the track's net
                // when the track reaches the rectangle across the fill.
                const std::array<const char*, 3> positions{
                    "(start 4 3) (end 5 3)", "(start 0 0) (end 1 1)", "(start 0 0) (end 2.5 1.5)"};
                for (unsigned i = 0; i <= 48; ++i) {
                    CAPTURE(i);
                    const bool warm = compare(header + "(segment " + positions[i % positions.size()] +
                                              " (width 0.2) (layer F.Cu) (net 1) (uuid warm)))");
                    if (i != 0) REQUIRE(warm);
                    if (warm) ++inc_steps;
                }
            }
            CHECK(inc_steps >= 40);
        }
    }
}

TEST_CASE("restoring a via drill keeps tracks disconnected after a class drill edit", "[incremental][connectivity]") {
    BoardSession session;
    Rules rules;
    rules.via_drills["Default"].via = 300000;
    DrcOptions opts;
    opts.threads = 1;
    auto check = [&](const char* drill, int start, int missing) {
        CAPTURE(drill, start);
        std::ostringstream text;
        text << "(kicad_pcb (net 1 A) (net 2 B)\n"
             << "(segment (start 0 0) (end 2 0) (width 0.2) (layer F.Cu) (net 1) (uuid a))\n"
             << "(segment (start " << start << " 0) (end 4 0) (width 0.2) (layer F.Cu) (net 1) (uuid b))\n"
             << "(via (at 8 0) (size 0.8) (drill " << drill << ") (layers F.Cu B.Cu) (net 2) (uuid v)))";
        auto edits = session.read(text.str());
        auto result = session.check(rules, opts, std::move(edits));
        CHECK(std::count_if(result.violations.begin(), result.violations.end(),
                            [](const Violation& v) { return v.type == vt::kUnconnected; }) == missing);
        const auto fresh = read_board(text.str());
        CHECK(test::canonical(session.board, rules, std::move(result)) ==
              test::canonical(fresh, rules, run_drc(fresh, rules, opts)));
    };
    check("0.3", 2, 0);
    check("0", 2, 0);
    check("0", 3, 1);
    check("0.3", 3, 1);
}

TEST_CASE("incremental connectivity rebuilds only affected nets on a single-track edit", "[incremental][connectivity]") {
    std::ostringstream s;
    s << "(kicad_pcb (layers (0 F.Cu signal) (2 B.Cu signal)) (net 0 \"\")";
    for (int n = 1; n <= 12; ++n) s << " (net " << n << " N" << n << ")";
    s << "\n";
    for (int n = 1; n <= 12; ++n) {
        const double y = n * 5.0;
        s << "(footprint \"Lib:P\" (layer \"F.Cu\") (at 0 " << y << ") (uuid \"f" << n
          << "\") (pad \"1\" smd rect (at 0 0) (size 0.5 0.5) (layers \"F.Cu\") (net " << n
          << ") (uuid \"p" << n << "\")))\n";
        s << "(segment (start 0 " << y << ") (end 2 " << y << ") (width 0.25) (layer F.Cu) (net " << n
          << ") (uuid \"t" << n << "\"))\n";
    }
    s << ")";
    const std::string base = s.str();
    std::string moved = base;
    const auto pos = moved.find("(start 0 5) (end 2 5)");
    REQUIRE(pos != std::string::npos);
    moved.replace(pos, 21, "(start 0 5) (end 3 5)");

    BoardSession session;
    Rules rules;
    DrcOptions opts;
    opts.threads = 1;

    CHECK(session.last_connectivity_stats().incremental == false);
    auto e0 = session.read(base);
    REQUIRE_FALSE(e0.local);
    auto r0 = session.check(rules, opts, std::move(e0));
    CHECK_FALSE(session.last_connectivity_stats().incremental);

    auto e1 = session.read(moved);
    REQUIRE(e1.local);
    REQUIRE(e1.parsed == 1);
    auto r1 = session.check(rules, opts, std::move(e1));
    const auto st = session.last_connectivity_stats();
    CHECK(st.incremental);
    CHECK(st.rebuilt_nets == 1);
    const auto fresh = read_board(moved);
    REQUIRE(test::canonical(session.board, rules, std::move(r1)) ==
            test::canonical(fresh, rules, run_drc(fresh, rules, opts)));

    // Move net 1 track so it crosses net 2: rebuilds only nets 1 and 2.
    std::string crossed = base;
    crossed.replace(pos, 21, "(start 0 5) (end 1 10)");
    auto e2 = session.read(crossed);
    REQUIRE(e2.local);
    auto r2 = session.check(rules, opts, std::move(e2));
    const auto st2 = session.last_connectivity_stats();
    CHECK(st2.incremental);
    CHECK(st2.rebuilt_nets == 2);
    const auto fresh2 = read_board(crossed);
    REQUIRE(test::canonical(session.board, rules, std::move(r2)) ==
            test::canonical(fresh2, rules, run_drc(fresh2, rules, opts)));
}

TEST_CASE("incremental connectivity falls back safely on zone fill, no-net pad, free pad, and ambiguity",
          "[incremental][connectivity]") {
    Rules rules;
    DrcOptions opts;
    opts.threads = 1;

    auto run_step = [&](BoardSession& session, const std::string& text) {
        auto e = session.read(text);
        auto res = session.check(rules, opts, std::move(e));
        const auto fresh = read_board(text);
        REQUIRE(test::canonical(session.board, rules, std::move(res)) ==
                test::canonical(fresh, rules, run_drc(fresh, rules, opts)));
        return session.last_connectivity_stats();
    };

    const std::string hdr =
        "(kicad_pcb (layers (0 F.Cu signal) (2 B.Cu signal)) "
        "(net 0 \"\") (net 1 A) (net 2 B) (net 3 \"unconnected-(U1-Pad1)\")\n";

    // 1. Zone fill change sets edits.zones_changed and forces a full connectivity pass.
    {
        BoardSession session;
        const std::string b1 = hdr +
            "(segment (start 0 0) (end 1 0) (width 0.2) (layer F.Cu) (net 1) (uuid \"t1\"))\n"
            "(zone (net 1) (layer F.Cu) (uuid \"z1\") (fill yes) (polygon (pts (xy -1 -1) (xy 5 -1) (xy 5 5) (xy -1 5))) "
            "(filled_polygon (layer F.Cu) (pts (xy -1 -1) (xy 2 -1) (xy 2 2) (xy -1 2))))\n)";
        const std::string b2 = hdr +
            "(segment (start 0 0) (end 1 0) (width 0.2) (layer F.Cu) (net 1) (uuid \"t1\"))\n"
            "(zone (net 1) (layer F.Cu) (uuid \"z1\") (fill yes) (polygon (pts (xy -1 -1) (xy 5 -1) (xy 5 5) (xy -1 5))) "
            "(filled_polygon (layer F.Cu) (pts (xy -1 -1) (xy 4 -1) (xy 4 2) (xy -1 2))))\n)";
        CHECK_FALSE(run_step(session, b1).incremental);
        auto e2 = session.read(b2);
        CHECK(e2.local);
        CHECK(e2.zones_changed);
        auto r2 = session.check(rules, opts, std::move(e2));
        CHECK_FALSE(session.last_connectivity_stats().incremental);
        const auto fresh2 = read_board(b2);
        REQUIRE(test::canonical(session.board, rules, std::move(r2)) ==
                test::canonical(fresh2, rules, run_drc(fresh2, rules, opts)));

        // Direct update_connectivity call also rejects zones_changed.
        std::shared_ptr<ConnectivityCache> cache;
        ConnectivityStats st;
        const auto board1 = read_board(b1);
        const auto board2 = read_board(b2);
        (void)update_connectivity(board1, true, false, cache, nullptr, &st);
        CHECK_FALSE(st.incremental);
        Edits fake;
        fake.local = true;
        fake.zones_changed = true;
        fake.tracks.next = {0};
        fake.tracks.prev = {0};
        const auto c2 = update_connectivity(board2, true, false, cache, &fake, &st);
        CHECK_FALSE(st.incremental);
        CHECK(connectivity_equal(c2, compute_connectivity(board2, true, false)));

        // A stale edit map can miss a new island. Once the node count
        // rejects reuse, the full pass still needs its grid for contacts.
        auto empty = read_board(b1);
        empty.zones.at(0).fills.clear();
        (void)update_connectivity(empty, true, false, cache, nullptr, &st);
        fake.zones_changed = false;
        const auto rebuilt = update_connectivity(board2, true, false, cache, &fake, &st);
        CHECK_FALSE(st.incremental);
        CHECK(connectivity_equal(rebuilt, compute_connectivity(board2, true, false)));
    }

    // 2. Pad with no net added, moved, and removed forces full pass.
    {
        BoardSession session;
        const std::string base = hdr +
            "(segment (start 0 0) (end 1 0) (width 0.2) (layer F.Cu) (net 1) (uuid \"t1\"))\n";
        const std::string with_nonet_a = base +
            "(footprint \"Lib:P\" (layer \"F.Cu\") (at 0 0) (uuid \"f0\") "
            "(pad \"1\" smd rect (at 0 0) (size 0.5 0.5) (layers \"F.Cu\") (net 0 \"\") (uuid \"p0\")))\n)";
        const std::string with_nonet_b = base +
            "(footprint \"Lib:P\" (layer \"F.Cu\") (at 1 0) (uuid \"f0\") "
            "(pad \"1\" smd rect (at 0 0) (size 0.5 0.5) (layers \"F.Cu\") (net 0 \"\") (uuid \"p0\")))\n)";
        CHECK_FALSE(run_step(session, base + ")").incremental);
        CHECK_FALSE(run_step(session, with_nonet_a).incremental);
        CHECK_FALSE(run_step(session, with_nonet_b).incremental);
        CHECK_FALSE(run_step(session, base + ")").incremental);
    }

    // 3. Free pad changed forces full pass; untouched free pad updates incrementally when tracks move.
    {
        BoardSession session;
        const std::string anchors =
            "(footprint \"Lib:P1\" (layer \"F.Cu\") (at 4 0) (uuid \"fa1\") "
            "(pad \"1\" smd rect (at 0 0) (size 0.5 0.5) (layers \"F.Cu\") (net 1 A) (uuid \"pa1\")))\n"
            "(footprint \"Lib:P2\" (layer \"F.Cu\") (at 6 0) (uuid \"fa2\") "
            "(pad \"1\" smd rect (at 0 0) (size 0.5 0.5) (layers \"F.Cu\") (net 2 B) (uuid \"pa2\")))\n";
        const std::string free_fp =
            "(footprint \"Lib:U1\" (layer \"F.Cu\") (at 5 0) (uuid \"fu\") "
            "(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (pintype free) "
            "(net 3 \"unconnected-(U1-Pad1)\") (uuid \"pu\")))\n";
        const std::string free_fp_moved =
            "(footprint \"Lib:U1\" (layer \"F.Cu\") (at 5 1) (uuid \"fu\") "
            "(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (pintype free) "
            "(net 3 \"unconnected-(U1-Pad1)\") (uuid \"pu\")))\n";
        const std::string t1_far = "(segment (start 0 0) (end 1 0) (width 0.2) (layer F.Cu) (net 1) (uuid \"t1\"))\n";
        const std::string t1_on = "(segment (start 4 0) (end 5 0) (width 0.2) (layer F.Cu) (net 1) (uuid \"t1\"))\n";
        const std::string t2_on = "(segment (start 5 0) (end 6 0) (width 0.2) (layer F.Cu) (net 2) (uuid \"t2\"))\n";
        CHECK_FALSE(run_step(session, hdr + anchors + free_fp + t1_far + ")").incremental);
        CHECK(run_step(session, hdr + anchors + free_fp + t1_on + ")").incremental);
        CHECK(run_step(session, hdr + anchors + free_fp + t1_on + t2_on + ")").incremental);
        CHECK_FALSE(run_step(session, hdr + anchors + free_fp_moved + t1_on + t2_on + ")").incremental);
    }

    // 4. Ambiguous cluster without pads falls back and recovers once ambiguity clears.
    {
        BoardSession session;
        const std::string apart = hdr +
            "(segment (start 0 0) (end 1 0) (width 0.2) (layer F.Cu) (net 1) (uuid \"t1\"))\n"
            "(segment (start 3 0) (end 4 0) (width 0.2) (layer F.Cu) (net 2) (uuid \"t2\"))\n)";
        const std::string touching = hdr +
            "(segment (start 0 0) (end 1 0) (width 0.2) (layer F.Cu) (net 1) (uuid \"t1\"))\n"
            "(segment (start 1 0) (end 2 0) (width 0.2) (layer F.Cu) (net 2) (uuid \"t2\"))\n)";
        const std::string apart2 = hdr +
            "(segment (start 0 0) (end 1 0) (width 0.2) (layer F.Cu) (net 1) (uuid \"t1\"))\n"
            "(segment (start 4 0) (end 5 0) (width 0.2) (layer F.Cu) (net 2) (uuid \"t2\"))\n)";
        CHECK_FALSE(run_step(session, apart).incremental);
        CHECK_FALSE(run_step(session, touching).incremental);
        CHECK_FALSE(run_step(session, apart).incremental);
        CHECK(run_step(session, apart2).incremental);
    }

    // 5. Option changes (propagate toggle, track_links toggle, mismatched sizes, reordered map) behave cleanly.
    {
        const std::string b = hdr +
            "(segment (start 0 0) (end 1 0) (width 0.2) (layer F.Cu) (net 1) (uuid \"t1\"))\n"
            "(segment (start 1 0) (end 2 1) (width 0.2) (layer F.Cu) (net 1) (uuid \"t2\"))\n)";
        const auto board = read_board(b);
        std::shared_ptr<ConnectivityCache> cache;
        ConnectivityStats st;
        (void)update_connectivity(board, true, false, cache, nullptr, &st);
        Edits id;
        id.local = true;
        id.tracks.next = {0, 1};
        id.tracks.prev = {0, 1};
        const auto c1 = update_connectivity(board, false, false, cache, &id, &st);
        CHECK_FALSE(st.incremental);
        CHECK(connectivity_equal(c1, compute_connectivity(board, false, false)));
        const auto c2 = update_connectivity(board, false, true, cache, &id, &st);
        CHECK_FALSE(st.incremental);
        CHECK(connectivity_equal(c2, compute_connectivity(board, false, true)));
        const auto c3 = update_connectivity(board, false, true, cache, &id, &st);
        CHECK(st.incremental);
        CHECK(connectivity_equal(c3, compute_connectivity(board, false, true)));
        // Drop track_links -> still incremental, next request for track_links falls back.
        const auto c4 = update_connectivity(board, false, false, cache, &id, &st);
        CHECK(st.incremental);
        CHECK(connectivity_equal(c4, compute_connectivity(board, false, false)));
        const auto c5 = update_connectivity(board, false, true, cache, &id, &st);
        CHECK_FALSE(st.incremental);
        CHECK(connectivity_equal(c5, compute_connectivity(board, false, true)));
        // Mismatched prev map size -> fallback.
        Edits bad = id;
        bad.tracks.prev.pop_back();
        const auto c6 = update_connectivity(board, false, true, cache, &bad, &st);
        CHECK_FALSE(st.incremental);
        CHECK(connectivity_equal(c6, compute_connectivity(board, false, true)));
    }

    // 6. Deleting all items on a net compacts the cluster numbers.
    {
        BoardSession session;
        const std::string four = hdr +
            "(segment (start 0 0) (end 1 0) (width 0.2) (layer F.Cu) (net 1) (uuid \"t1\"))\n"
            "(segment (start 5 0) (end 6 0) (width 0.2) (layer F.Cu) (net 2) (uuid \"t2\"))\n"
            "(footprint \"Lib:P1\" (layer \"F.Cu\") (at 0 0) (uuid \"f1\") (pad \"1\" smd rect (at 0 0) (size 0.5 0.5) (layers \"F.Cu\") (net 1 A) (uuid \"p1\")))\n"
            "(footprint \"Lib:P2\" (layer \"F.Cu\") (at 5 0) (uuid \"f2\") (pad \"1\" smd rect (at 0 0) (size 0.5 0.5) (layers \"F.Cu\") (net 2 B) (uuid \"p2\")))\n)";
        const std::string only_net2 = hdr +
            "(segment (start 5 0) (end 6 0) (width 0.2) (layer F.Cu) (net 2) (uuid \"t2\"))\n"
            "(footprint \"Lib:P2\" (layer \"F.Cu\") (at 5 0) (uuid \"f2\") (pad \"1\" smd rect (at 0 0) (size 0.5 0.5) (layers \"F.Cu\") (net 2 B) (uuid \"p2\")))\n)";
        CHECK_FALSE(run_step(session, four).incremental);
        CHECK(run_step(session, only_net2).incremental);
        CHECK(run_step(session, hdr + ")").incremental);
        CHECK_FALSE(run_step(session, four).incremental);
    }
}

TEST_CASE("BoardSession selective Reads matches fresh read_board and switches cleanly", "[incremental]") {
    const std::string base =
        "(kicad_pcb (version 20241229)\n"
        "(layers (0 \"F.Cu\" signal) (44 \"Edge.Cuts\" user))\n"
        "(net 1 \"A\")\n"
        "(gr_rect (start 0 0) (end 10 10) (stroke (width 0.1)) (layer \"Edge.Cuts\") (uuid \"e1\"))\n"
        "(gr_text \"T\" (at 5 5) (layer \"F.SilkS\") (effects (font (size 1 1) (thickness 0.15))) (uuid \"txt1\"))\n"
        "(segment (start 1 1) (end 5 1) (width 0.1) (layer \"F.Cu\") (net 1) (uuid \"s1\"))\n)\n";
    const std::string edited =
        "(kicad_pcb (version 20241229)\n"
        "(layers (0 \"F.Cu\" signal) (44 \"Edge.Cuts\" user))\n"
        "(net 1 \"A\")\n"
        "(gr_rect (start 0 0) (end 10 10) (stroke (width 0.1)) (layer \"Edge.Cuts\") (uuid \"e1\"))\n"
        "(gr_text \"T\" (at 5 5) (layer \"F.SilkS\") (effects (font (size 1 1) (thickness 0.15))) (uuid \"txt1\"))\n"
        "(segment (start 1 1) (end 6 1) (width 0.1) (layer \"F.Cu\") (net 1) (uuid \"s1\"))\n)\n";
    BoardSession session;
    CheckSet only_set = CheckSet::none();
    REQUIRE(only_set.add(vt::kTrackWidth));
    const Reads only_tracks = only_set.reads();
    REQUIRE(only_tracks != reads::kAll);

    // 1. Selective read skips outline and text just like read_board(..., only_tracks).
    const Board fresh1 = read_board(base, nullptr, 1, only_tracks);
    Edits e1 = session.read(base, nullptr, 1, only_tracks);
    CHECK_FALSE(e1.local);
    CHECK(session.board.edge_items == fresh1.edge_items);
    CHECK(session.board.texts.size() == fresh1.texts.size());
    CHECK(session.board.tracks.size() == fresh1.tracks.size());
    CHECK(session.board.edge_items == 0);
    CHECK(session.board.texts.empty());

    // 2. Repeating the same bytes with the same selective mask reuses the board locally.
    Edits e2 = session.read(base, nullptr, 1, only_tracks);
    CHECK(e2.local);
    CHECK(session.board.edge_items == 0);

    // 3. Editing the board under a selective mask re-reads with that mask.
    Edits e3 = session.read(edited, nullptr, 1, only_tracks);
    CHECK_FALSE(e3.local);
    CHECK(session.board.edge_items == 0);
    CHECK(session.board.texts.empty());
    CHECK(session.board.tracks.size() == 1);
    CHECK(session.board.tracks[0].b.x == 6'000'000.0);

    // 4. Switching back to reads::kAll resets and reads outline and text cleanly.
    Edits e4 = session.read(edited, nullptr, 1, reads::kAll);
    CHECK_FALSE(e4.local);
    CHECK(session.board.edge_items == 1);
    CHECK(session.board.texts.size() == 1);

    // 5. Subsequent full edit is incremental again.
    Edits e5 = session.read(base, nullptr, 1, reads::kAll);
    CHECK(e5.local);
    CHECK(session.board.edge_items == 1);
}

TEST_CASE("incremental creepage reuses unaffected pairs and handles barriers, bridges and fallbacks", "[incremental][creepage]") {
    auto make_board = [](double hv1_y, double lv_x, double lv_y, double bridge_x, double float_x,
                         double hole_x, bool include_arc, bool keep_hv3_close) {
        std::ostringstream s;
        s << "(kicad_pcb (general (thickness 1.6))\n"
          << " (layers (0 F.Cu signal) (1 In1.Cu signal) (2 B.Cu signal) (25 Edge.Cuts user))\n"
          << " (net 0 \"\") (net 1 HV1) (net 2 HV2) (net 3 HV3) (net 4 HV4) (net 5 LV) (net 6 BRIDGE)\n"
          << " (gr_rect (start 0 0) (end 100 40) (stroke (width 0.05)) (fill no) (layer Edge.Cuts) (uuid e0))\n"
          // Left HV pair (HV1/HV2, ~4 mm apart; via + pad + zone witnesses too).
          << " (segment (start 5 " << hv1_y << ") (end 15 " << hv1_y << ") (width 0.3) (layer F.Cu) (net 1) (uuid t_hv1))\n"
          << " (segment (start 5 14) (end 15 14) (width 0.3) (layer F.Cu) (net 2) (uuid t_hv2))\n"
          << " (via (at 7 14) (size 0.8) (drill 0.4) (layers F.Cu B.Cu) (net 2) (uuid v_hv2))\n"
          // Right HV pair (HV3/HV4, far away at x=75..85, with pad and zone witnesses).
          << " (footprint \"Lib:R\" (layer \"F.Cu\") (at 75 10) (uuid \"fp_hv3\")"
          << "  (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net 3) (uuid \"pad_hv3\")))\n"
          << " (zone (net 4) (layer F.Cu) (uuid \"z_hv4\") (polygon (pts (xy 74 " << (keep_hv3_close ? 12 : 30)
          << ") (xy 76 " << (keep_hv3_close ? 12 : 30) << ") (xy 76 " << (keep_hv3_close ? 14 : 32)
          << ") (xy 74 " << (keep_hv3_close ? 14 : 32) << ")))"
          << "  (filled_polygon (layer F.Cu) (pts (xy 74 " << (keep_hv3_close ? 12 : 30)
          << ") (xy 76 " << (keep_hv3_close ? 12 : 30) << ") (xy 76 " << (keep_hv3_close ? 14 : 32)
          << ") (xy 74 " << (keep_hv3_close ? 14 : 32) << "))))\n"
          // Movable LV track (starts far away at x=45; can move to block HV1/HV2 in KiCad mode).
          << " (segment (start " << lv_x << " " << lv_y << ") (end " << (lv_x + 12) << " " << lv_y
          << ") (width 0.25) (layer F.Cu) (net 5) (uuid t_lv))\n"
          // Movable other-net bridge track (can bridge HV1/HV2 in physical mode).
          << " (segment (start " << bridge_x << " 11.5) (end " << (bridge_x + 4) << " 12.5) (width 0.3) (layer F.Cu) (net 6) (uuid t_bridge))\n"
          // Movable floating track (net 0).
          << " (segment (start " << float_x << " 25) (end " << (float_x + 3) << " 25) (width 0.3) (layer F.Cu) (net 0) (uuid t_float))\n"
          // Inner-layer track (unchanged on F.Cu/B.Cu edits).
          << " (segment (start 5 10) (end 15 10) (width 0.25) (layer In1.Cu) (net 1) (uuid t_in1))\n"
          << " (segment (start 5 12) (end 15 12) (width 0.25) (layer In1.Cu) (net 2) (uuid t_in2))\n"
          // NPTH hole near x=hole_x.
          << " (footprint \"Lib:H\" (layer \"F.Cu\") (at " << hole_x << " 30) (uuid \"fp_hole\")"
          << "  (pad \"\" np_thru_hole circle (at 0 0) (size 2 2) (drill 2) (layers \"*.Cu\") (uuid \"pad_hole\")))\n";
        if (include_arc)
            s << " (arc (start 46 28) (mid 48 27) (end 50 28) (width 0.3) (layer F.Cu) (net 5) (uuid a_lv))\n";
        s << ")";
        return s.str();
    };

    const std::string dru_plain =
        "(version 1)\n"
        "(rule hv_all (condition \"A.NetName == 'HV*' && B.NetName == 'HV*'\") (constraint creepage (min 6mm)))\n";
    const auto rules_plain = std::make_shared<RuleFile>(parse_rule_file(dru_plain, {{"F.Cu"}, {"In1.Cu"}, {"B.Cu"}}));
    const auto rules_wider = std::make_shared<RuleFile>(
        parse_rule_file("(version 1)\n(rule all (constraint creepage (min 7mm)))\n", {{"F.Cu"}, {"In1.Cu"}, {"B.Cu"}}));

    for (bool kicad_mode : {false, true}) {
        INFO("kicad_mode=" << kicad_mode);
        test::EditSequence seq;
        seq.options.creepage = true;
        seq.options.creepage_kicad = kicad_mode;
        seq.rules.custom = rules_plain;

        // 1. Cold run.
        const std::string b0 = make_board(10, 45, 20, 45, 55, 50, true, true);
        REQUIRE(seq.compare(b0, seq.session.read(b0)));
        auto st = creep_cache_stats(seq.session);
        CHECK(st.full);
        CHECK(st.reused == 0);
        CHECK(st.searched >= 2);

        // 2. Move far-away LV track: all HV pairs reused, 0 searched!
        const std::string b_far = make_board(10, 46, 21, 45, 55, 50, true, true);
        auto e_far = seq.session.read(b_far);
        CHECK(e_far.local);
        REQUIRE(seq.compare(b_far, std::move(e_far)));
        st = creep_cache_stats(seq.session);
        CHECK_FALSE(st.full);
        CHECK(st.reused >= 2);
        CHECK(st.searched == 0);

        // 3. Move HV1 slightly: HV1/HV2 re-searched, HV3/HV4 (and In1.Cu) reused!
        const std::string b_hv1 = make_board(10.5, 46, 21, 45, 55, 50, true, true);
        auto e_hv1 = seq.session.read(b_hv1);
        CHECK(e_hv1.local);
        REQUIRE(seq.compare(b_hv1, std::move(e_hv1)));
        st = creep_cache_stats(seq.session);
        CHECK_FALSE(st.full);
        CHECK(st.reused >= 1);
        CHECK(st.searched >= 1);

        // 4. Move LV track into the gap between HV1 and HV2 (blocks path in KiCad mode, bridges in physical mode).
        const std::string b_block = make_board(10.5, 4, 12.0, 45, 55, 50, true, true);
        auto e_block = seq.session.read(b_block);
        CHECK(e_block.local);
        REQUIRE(seq.compare(b_block, std::move(e_block)));
        st = creep_cache_stats(seq.session);
        CHECK_FALSE(st.full);
        CHECK(st.reused >= 1);
        CHECK(st.searched >= 1);

        // 5. Move LV track back out (unblocks in KiCad mode, unbridges in physical mode).
        const std::string b_unblock = make_board(10.5, 46, 21, 45, 55, 50, true, true);
        auto e_unblock = seq.session.read(b_unblock);
        CHECK(e_unblock.local);
        REQUIRE(seq.compare(b_unblock, std::move(e_unblock)));
        st = creep_cache_stats(seq.session);
        CHECK_FALSE(st.full);
        CHECK(st.reused >= 1);
        CHECK(st.searched >= 1);

        // 6. Move other-net bridge track near HV1/HV2, then back away (tests physical bridging chain).
        const std::string b_bridge = make_board(10.5, 46, 21, 8, 55, 50, true, true);
        REQUIRE(seq.compare(b_bridge, seq.session.read(b_bridge)));
        const std::string b_unbridge = make_board(10.5, 46, 21, 45, 55, 50, true, true);
        REQUIRE(seq.compare(b_unbridge, seq.session.read(b_unbridge)));

        // 7. Move NPTH hole: must fall back to full creepage check!
        const std::string b_hole = make_board(10.5, 46, 21, 45, 55, 48, true, true);
        REQUIRE(seq.compare(b_hole, seq.session.read(b_hole)));
        CHECK(creep_cache_stats(seq.session).full);

        // 8. Switch creepage model: must fall back to full creepage check!
        seq.options.creepage_kicad = !kicad_mode;
        REQUIRE(seq.compare(b_hole, seq.session.read(b_hole)));
        CHECK(creep_cache_stats(seq.session).full);
        seq.options.creepage_kicad = kicad_mode;

        // 9. Switch custom rules (including all-net creepage with unreached arc near curved hole!).
        seq.rules.custom = rules_wider;
        REQUIRE(seq.compare(b_hole, seq.session.read(b_hole)));
        CHECK(creep_cache_stats(seq.session).full);

        // 10. Remove the arc near the curved hole while HV3/HV4 stays clean (tests unreached-arc recompute).
        const std::string b_noarc = make_board(10.5, 46, 21, 45, 55, 48, false, true);
        REQUIRE(seq.compare(b_noarc, seq.session.read(b_noarc)));
        CHECK_FALSE(creep_cache_stats(seq.session).full);

        // 11. Disable creepage, then re-enable it.
        seq.options.creepage = false;
        REQUIRE(seq.compare(b_noarc, seq.session.read(b_noarc)));
        CHECK(creep_cache_stats(seq.session).full);
        seq.options.creepage = true;
        REQUIRE(seq.compare(b_noarc, seq.session.read(b_noarc)));
        CHECK(creep_cache_stats(seq.session).full);
    }
}

TEST_CASE("randomized edit sequences with creepage rules match fresh runs byte-for-byte", "[incremental][creepage]") {
    for (bool kicad_mode : {false, true}) {
        for (bool conditional : {false, true}) {
            INFO("kicad_mode=" << kicad_mode << " conditional=" << conditional);
            std::mt19937 rng(44001u + (kicad_mode ? 10u : 0u) + (conditional ? 1u : 0u));
            test::CreepEditSequence seq(kicad_mode, conditional);
            seq.options.threads = 8;
            // Seed initial board with several items.
            for (unsigned init : {1, 14, 27, 40, 53, 66, 79, 92, 105, 118}) seq.change(init);
            std::size_t total_reused = 0;
            for (unsigned step = 0; step < 120; ++step) {
                const unsigned b = (step % 29 == 0) ? (254u + (step / 29u) % 2u) : static_cast<unsigned>(rng() % 250u);
                const auto text = seq.change(b);
                INFO("step=" << step << " byte=" << b);
                auto edits = seq.session.read(text);
                REQUIRE(seq.compare(text, std::move(edits)));
                total_reused += creep_cache_stats(seq.session).reused;
            }
            CHECK(total_reused > 0);
        }
    }
}

TEST_CASE("serve reuses creepage across re-parsed rule files and matches fresh cli runs", "[incremental][creepage]") {
    auto board_text = [](double lv_x) {
        std::ostringstream s;
        s << "(kicad_pcb (general (thickness 1.6))\n"
          << " (layers (0 F.Cu signal) (2 B.Cu signal) (25 Edge.Cuts user))\n"
          << " (net 0 \"\") (net 1 HV1) (net 2 HV2) (net 3 LV)\n"
          << " (gr_rect (start 0 0) (end 80 30) (stroke (width 0.05)) (fill no) (layer Edge.Cuts) (uuid e0))\n"
          << " (segment (start 5 10) (end 15 10) (width 0.3) (layer F.Cu) (net 1) (uuid hv1))\n"
          << " (segment (start 5 13) (end 15 13) (width 0.3) (layer F.Cu) (net 2) (uuid hv2))\n"
          << " (segment (start " << lv_x << " 10) (end " << (lv_x + 5) << " 10) (width 0.25) (layer F.Cu) (net 3) (uuid lv))\n"
          << ")";
        return s.str();
    };
    const auto path = test::write_tmp("serve_creep.kicad_pcb", board_text(50.0));
    test::write_tmp("serve_creep.kicad_dru",
                    "(version 1)\n(rule hv (condition \"A.NetName == 'HV*' && B.NetName == 'HV*'\") (constraint creepage (min 6mm)))\n");
    for (const bool kicad_mode : {false, true}) {
        test::write_tmp("serve_creep.kicad_pcb", board_text(50.0));
        std::vector<std::string> base_args = {"--no-project", "--threads", "1"};
        if (kicad_mode) base_args.push_back("--creepage-kicad");
        std::vector<std::string> serve_args = base_args;
        serve_args.push_back("--serve");
        const std::string hello = "{\"op\":\"hello\",\"version\":1}\n";
        const std::string req = "{\"op\":\"check\",\"input\":" + json_string(path.string()) + "}\n";
        const std::string quit = "{\"op\":\"quit\"}\n";
        const auto requests = test::write_tmp("serve_creep.requests", hello + req + req + quit);
        const auto close = [](std::FILE* f) { std::fclose(f); };
        std::unique_ptr<std::FILE, decltype(close)> input(std::fopen(requests.string().c_str(), "rb"), close);
        REQUIRE(input);
        std::ostringstream out, err;
        CHECK(run_cli(serve_args, input.get(), out, err) == 0);

        std::vector<std::string> fresh_args = base_args;
        fresh_args.insert(fresh_args.end(), {"--input", path.string(), "--report", "-"});
        std::ostringstream fresh_out, fresh_err;
        CHECK(run_cli(fresh_args, fresh_out, fresh_err) == kExitViolations);
        auto counts = [](const std::string& json_line) {
            auto j = parse_json(json_line);
            const auto* rep = j.get("report") ? j.get("report") : &j;
            REQUIRE(rep->get("violations"));
            return std::make_pair(rep->get("violations")->array.size(), rep->get("stats")->get("creepage_searches")->number);
        };
        std::istringstream lines(out.str());
        std::string l_hello, l1, l2;
        REQUIRE(std::getline(lines, l_hello).good());
        REQUIRE(std::getline(lines, l1).good());
        REQUIRE(std::getline(lines, l2).good());
        CHECK(counts(l1) == counts(fresh_out.str()));
        CHECK(counts(l2) == counts(fresh_out.str()));
    }
}

TEST_CASE("incremental kicad creepage preserves kicad_unreached when non-arc copper activates a round hole",
          "[incremental][creepage]") {
    // Round NPTH hole (r = 0.5 mm) at (15, 15), creepage min 5.0 mm:
    // - Net 1 arc has d_arc ~= 3.6 mm -> d_arc - r <= 5.0 mm, but 2*d_arc - 2*r > 5.0 mm.
    // - Net 2 non-arc segment at x = 14.0 has d ~= 1.0 mm -> 2*d - 2*r <= 5.0 mm, so the hole
    //   enters circles_ ONLY because Net 2's non-arc copper is in the network.
    // Both partial-dirty edits (Net 3 y: 25 -> 26) and clean-probe edits (Net 3 x: 35 -> 60,
    // shrinking all_wanted) must keep kicad_unreached == 1 and complete == false, byte-identical
    // to fresh runs.
    auto make_board = [](double n3_x, double n3_y) {
        std::ostringstream s;
        s << "(kicad_pcb (version 20241229) (general (thickness 1.6))\n"
          << " (layers (0 F.Cu signal) (2 B.Cu signal) (25 Edge.Cuts user))\n"
          << " (net 0 \"\") (net 1 N1) (net 2 N2) (net 3 N3) (net 4 N4)\n"
          << " (gr_rect (start 0 0) (end 50 40) (stroke (width 0.05)) (fill no) (layer Edge.Cuts) (uuid e0))\n"
          << " (footprint H (layer F.Cu) (at 15 15) (uuid fp-h)\n"
          << "   (pad \"\" np_thru_hole circle (at 0 0) (size 1 1) (drill 1) (layers *.Cu *.Mask) (uuid hole-1)))\n"
          << " (arc (start 19 14) (mid 18.6 15) (end 19 16) (width 0.4) (layer F.Cu) (net 1) (uuid n1-arc))\n"
          << " (segment (start 14 14.5) (end 14 15.5) (width 0.4) (layer F.Cu) (net 2) (uuid n2-seg))\n"
          << " (segment (start " << n3_x << " " << n3_y << ") (end " << (n3_x + 4) << " " << n3_y
          << ") (width 0.4) (layer F.Cu) (net 3) (uuid n3-seg))\n"
          << " (segment (start 35 28) (end 39 28) (width 0.4) (layer F.Cu) (net 4) (uuid n4-seg))\n"
          << ")";
        return s.str();
    };
    const std::string dru = "(version 1)\n(rule cr (constraint creepage (min 5mm)))\n";
    Rules rules;
    rules.custom = std::make_shared<RuleFile>(parse_rule_file(dru, {{"F.Cu"}, {"B.Cu"}}));
    REQUIRE(rules.custom->errors.empty());
    DrcOptions opt;
    opt.threads = 1;
    opt.creepage_kicad = true;

    const std::string b0 = make_board(35.0, 25.0);
    const std::string b_partial = make_board(35.0, 26.0);  // Reproducer A: partial dirty
    const std::string b_clean = make_board(60.0, 25.0);    // Reproducer B: clean probe (all_wanted shrinks)

    // 1. Direct BoardSession differential check for both reproducers.
    for (const auto& [label, edited] : std::vector<std::pair<const char*, std::string>>{
             {"partial-dirty", b_partial}, {"clean-probe", b_clean}}) {
        INFO("reproducer=" << label);
        BoardSession sess;
        auto e0 = sess.read(b0);
        const DrcResult r0 = sess.check(rules, opt, e0);
        REQUIRE(r0.creepage_arcs_unchecked == 1);

        auto e1 = sess.read(edited);
        REQUIRE(e1.local);
        const DrcResult inc = sess.check(rules, opt, e1);
        const DrcResult fresh = run_drc(read_board(edited), rules, opt);
        CHECK(inc.creepage_arcs_unchecked == 1);
        CHECK(fresh.creepage_arcs_unchecked == 1);
        CHECK(creep_cache_stats(sess).reused > 0);
        CHECK(test::canonical(sess.board, rules, inc) == test::canonical(read_board(edited), rules, fresh));
    }

    // 2. End-to-end CLI --serve --creepage-kicad vs fresh CLI (byte-identical complete: false).
    auto normalize_cli = [](const std::string& json_text) {
        auto j = parse_json(json_text);
        const Json* rep = j.get("report") ? j.get("report") : &j;
        REQUIRE(rep->get("complete"));
        REQUIRE(rep->get("violations"));
        REQUIRE(rep->get("notes"));
        REQUIRE(rep->get("stats"));
        std::ostringstream s;
        s << "complete=" << (rep->get("complete")->boolean ? "true" : "false")
          << ";viols=" << rep->get("violations")->array.size()
          << ";searches=" << rep->get("stats")->get("creepage_searches")->number
          << ";notes=" << rep->get("notes")->array.size();
        for (const auto& n : rep->get("notes")->array) s << "|" << n.string;
        return s.str();
    };
    const auto path = test::write_tmp("serve_unreached.kicad_pcb", b0);
    const auto dru_path = test::write_tmp("serve_unreached.kicad_dru", dru);
    const auto pro_path = test::write_tmp(
        "serve_unreached.kicad_pro",
        "{\"board\":{\"design_settings\":{\"rule_severities\":{\"track_dangling\":\"ignore\"}}}}");
    const auto close = [](std::FILE* f) { std::fclose(f); };
    for (const auto& [label, edited] : std::vector<std::pair<const char*, std::string>>{
             {"partial-dirty", b_partial}, {"clean-probe", b_clean}}) {
        INFO("cli-serve=" << label);
        auto make_req = [&](const std::string& body) {
            return "{\"op\":\"check_text\",\"bytes\":" + std::to_string(body.size()) +
                   ",\"project\":" + json_string(pro_path.string()) +
                   ",\"rules\":" + json_string(dru_path.string()) + "}\n" + body + "\n";
        };
        const auto requests = test::write_tmp(
            "serve_unreached.requests",
            "{\"op\":\"hello\",\"version\":1}\n" + make_req(b0) + make_req(edited) + "{\"op\":\"quit\"}\n");
        std::unique_ptr<std::FILE, decltype(close)> input(std::fopen(requests.string().c_str(), "rb"), close);
        REQUIRE(input);
        std::ostringstream out, err;
        CHECK(run_cli({"--threads", "1", "--creepage-kicad", "--serve"}, input.get(), out, err) == 0);

        test::write_tmp("serve_unreached.kicad_pcb", edited);
        std::ostringstream fresh_out, fresh_err;
        const int fresh_rc = run_cli({"--project", pro_path.string(), "--threads", "1", "--creepage-kicad",
                                      "--input", path.string(), "--report", "-"},
                                     fresh_out, fresh_err);
        CHECK(fresh_rc == (std::string(label) == "partial-dirty" ? kExitViolations : kExitIncomplete));

        std::istringstream lines(out.str());
        std::string l_hello, l_ready1, l1, l_ready2, l2;
        REQUIRE(std::getline(lines, l_hello).good());
        REQUIRE(std::getline(lines, l_ready1).good());
        REQUIRE(std::getline(lines, l1).good());
        REQUIRE(std::getline(lines, l_ready2).good());
        REQUIRE(std::getline(lines, l2).good());
        const auto j2 = parse_json(l2);
        REQUIRE(j2.get("exit_code"));
        CHECK(j2.get("exit_code")->number == fresh_rc);
        REQUIRE(j2.get("report"));
        CHECK(j2.get("report")->get("complete")->boolean == false);
        CHECK(normalize_cli(l2) == normalize_cli(fresh_out.str()));
    }
}

TEST_CASE("incremental creepage invalidates refilled zones while reusing unaffected pairs", "[incremental][creepage]") {
    auto make_board = [](double z1_y1, double z2_y1) {
        std::ostringstream s;
        s << "(kicad_pcb (version 20241229) (general (thickness 1.6))\n"
          << " (layers (0 F.Cu signal) (2 B.Cu signal) (25 Edge.Cuts user))\n"
          << " (net 0 \"\") (net 1 HV1) (net 2 HV2) (net 3 HV3) (net 4 HV4)\n"
          << " (gr_rect (start 0 0) (end 100 40) (stroke (width 0.05)) (fill no) (layer Edge.Cuts) (uuid e0))\n"
          // Left HV pair: track HV1 + filled zone HV2 (refill moves z1_y1).
          << " (segment (start 5 10) (end 15 10) (width 0.3) (layer F.Cu) (net 1) (uuid t_hv1))\n"
          << " (zone (net 2) (net_name \"HV2\") (layer \"F.Cu\") (uuid \"z_hv2\")\n"
          << "  (polygon (pts (xy 5 11) (xy 15 11) (xy 15 20) (xy 5 20)))\n"
          << "  (filled_polygon (layer \"F.Cu\") (pts (xy 5 " << z1_y1 << ") (xy 15 " << z1_y1
          << ") (xy 15 20) (xy 5 20))))\n"
          // Right HV pair far away: track HV3 + filled zone HV4 (untouched when z_hv2 refills).
          << " (segment (start 75 10) (end 85 10) (width 0.3) (layer F.Cu) (net 3) (uuid t_hv3))\n"
          << " (zone (net 4) (net_name \"HV4\") (layer \"F.Cu\") (uuid \"z_hv4\")\n"
          << "  (polygon (pts (xy 75 11) (xy 85 11) (xy 85 20) (xy 75 20)))\n"
          << "  (filled_polygon (layer \"F.Cu\") (pts (xy 75 " << z2_y1 << ") (xy 85 " << z2_y1
          << ") (xy 85 20) (xy 75 20))))\n"
          << ")";
        return s.str();
    };
    const auto rules_file = std::make_shared<RuleFile>(
        parse_rule_file("(version 1)\n(rule cr (constraint creepage (min 6mm)))\n", {{"F.Cu"}, {"B.Cu"}}));
    for (bool kicad_mode : {false, true}) {
        INFO("kicad_mode=" << kicad_mode);
        test::EditSequence seq;
        seq.options.creepage = true;
        seq.options.creepage_kicad = kicad_mode;
        seq.rules.custom = rules_file;

        const std::string b0 = make_board(14.0, 14.0);
        REQUIRE(seq.compare(b0, seq.session.read(b0)));
        CHECK(creep_cache_stats(seq.session).full);

        // Refill left zone HV2 closer to HV1: HV1/HV2 must re-search while HV3/HV4 reuses cache.
        const std::string b1 = make_board(12.0, 14.0);
        auto e1 = seq.session.read(b1);
        CHECK(e1.local);
        CHECK(e1.zones_changed);
        REQUIRE(seq.compare(b1, std::move(e1)));
        const auto st1 = creep_cache_stats(seq.session);
        CHECK_FALSE(st1.full);
        CHECK(st1.reused >= 1);
        CHECK(st1.searched >= 1);

        // Refill left zone HV2 back to 14.0 (distance increases again).
        auto e2 = seq.session.read(b0);
        CHECK(e2.local);
        CHECK(e2.zones_changed);
        REQUIRE(seq.compare(b0, std::move(e2)));
        const auto st2 = creep_cache_stats(seq.session);
        CHECK_FALSE(st2.full);
        CHECK(st2.reused >= 1);
        CHECK(st2.searched >= 1);
    }
}

TEST_CASE("incremental creepage invalidates on rule order, board edges, net renames and stays thread-deterministic",
          "[incremental][creepage]") {
    auto make_board = [](double lv_x, bool cutout, bool arc_edge, const std::string& net1_name) {
        std::ostringstream s;
        s << "(kicad_pcb (version 20241229) (general (thickness 1.6))\n"
          << " (layers (0 F.Cu signal) (2 B.Cu signal) (25 Edge.Cuts user))\n"
          << " (net 0 \"\") (net 1 \"" << net1_name << "\") (net 2 \"HV2\") (net 3 \"LV\")\n"
          << " (gr_rect (start 0 0) (end 80 30) (stroke (width 0.05)) (fill no) (layer Edge.Cuts) (uuid e0))\n";
        if (cutout)
            s << " (gr_rect (start 6 11.2) (end 14 11.8) (stroke (width 0.05)) (fill no) (layer Edge.Cuts) (uuid cut0))\n";
        if (arc_edge)
            s << " (gr_arc (start 40 2) (mid 42 4) (end 44 2) (stroke (width 0.05)) (layer Edge.Cuts) (uuid earc))\n";
        s << " (segment (start 5 10) (end 15 10) (width 0.3) (layer F.Cu) (net 1) (uuid t1))\n"
          << " (segment (start 5 13) (end 15 13) (width 0.3) (layer F.Cu) (net 2) (uuid t2))\n"
          << " (segment (start " << lv_x << " 10) (end " << (lv_x + 5) << " 10) (width 0.25) (layer F.Cu) (net 3) (uuid t3))\n"
          << ")";
        return s.str();
    };
    const auto make_rules = [](bool high_last) {
        std::ostringstream s;
        s << "(version 1)\n";
        if (high_last) {
            s << "(rule low (constraint creepage (min 2mm)))\n"
              << "(rule high (constraint creepage (min 5mm)))\n";
        } else {
            s << "(rule high (constraint creepage (min 5mm)))\n"
              << "(rule low (constraint creepage (min 2mm)))\n";
        }
        Rules r;
        r.custom = std::make_shared<RuleFile>(parse_rule_file(s.str(), {{"F.Cu"}, {"B.Cu"}}));
        return r;
    };

    for (bool kicad_mode : {false, true}) {
        INFO("kicad_mode=" << kicad_mode);
        // 1. Rule order change must invalidate CreepCache (even on identical board text).
        {
            BoardSession sess;
            DrcOptions opt;
            opt.threads = 1;
            opt.creepage = true;
            opt.creepage_kicad = kicad_mode;
            const std::string b = make_board(50.0, false, false, "HV1");
            const Rules r1 = make_rules(true);
            const Rules r2 = make_rules(false);
            const auto res1 = sess.check(r1, opt, sess.read(b));
            REQUIRE(creep_cache_stats(sess).full);
            CHECK(test::canonical(sess.board, r1, res1) == test::canonical(read_board(b), r1, run_drc(read_board(b), r1, opt)));

            auto e_same = sess.read(b);
            REQUIRE(e_same.local);
            const auto res2 = sess.check(r2, opt, std::move(e_same));
            CHECK(creep_cache_stats(sess).full);
            CHECK(test::canonical(sess.board, r2, res2) == test::canonical(read_board(b), r2, run_drc(read_board(b), r2, opt)));
        }

        // 2. Board edge cutout / arc addition and net rename must invalidate CreepCache.
        {
            BoardSession sess;
            DrcOptions opt;
            opt.threads = 1;
            opt.creepage = true;
            opt.creepage_kicad = kicad_mode;
            const Rules r = make_rules(true);
            const std::string b0 = make_board(50.0, false, false, "HV1");
            const std::string b_cut = make_board(50.0, true, false, "HV1");
            const std::string b_arc = make_board(50.0, true, true, "HV1");
            const std::string b_net = make_board(50.0, true, true, "SIG1");
            REQUIRE(test::canonical(sess.board, r, sess.check(r, opt, sess.read(b0))) ==
                    test::canonical(read_board(b0), r, run_drc(read_board(b0), r, opt)));
            REQUIRE(test::canonical(sess.board, r, sess.check(r, opt, sess.read(b_cut))) ==
                    test::canonical(read_board(b_cut), r, run_drc(read_board(b_cut), r, opt)));
            CHECK(creep_cache_stats(sess).full);
            REQUIRE(test::canonical(sess.board, r, sess.check(r, opt, sess.read(b_arc))) ==
                    test::canonical(read_board(b_arc), r, run_drc(read_board(b_arc), r, opt)));
            CHECK(creep_cache_stats(sess).full);
            // Also verify direct BoardSession::check with local=true and modified board.edges / nets falls back.
            Edits forced;
            forced.local = true;
            forced.tracks.next = forced.tracks.prev = {0, 1, 2};
            EdgeSeg bez;
            bez.a = {10e6, 2e6};
            bez.b = {14e6, 2e6};
            bez.controls = std::pair<Vec, Vec>{{11e6, 3e6}, {13e6, 3e6}};
            sess.board.edges.push_back(bez);
            const auto after_bez = sess.check(r, opt, forced);
            CHECK(creep_cache_stats(sess).full);
            CHECK(test::canonical(sess.board, r, after_bez) == test::canonical(sess.board, r, run_drc(sess.board, r, opt)));
            sess.board.edges.pop_back();
            const auto after_edge = sess.check(r, opt, forced);
            CHECK(creep_cache_stats(sess).full);
            CHECK(test::canonical(sess.board, r, after_edge) == test::canonical(sess.board, r, run_drc(sess.board, r, opt)));

            REQUIRE(test::canonical(sess.board, r, sess.check(r, opt, sess.read(b_net))) ==
                    test::canonical(read_board(b_net), r, run_drc(read_board(b_net), r, opt)));
            CHECK(creep_cache_stats(sess).full);
        }

        // 3. Multi-thread determinism: threads 1, 4, 8 produce byte-identical reports on cold and warm edits.
        {
            const Rules r = make_rules(true);
            const std::string b0 = make_board(50.0, true, false, "HV1");
            const std::string b1 = make_board(52.0, true, false, "HV1");
            std::string ref0, ref1;
            for (int t : {1, 4, 8}) {
                BoardSession sess;
                DrcOptions opt;
                opt.threads = t;
                opt.creepage = true;
                opt.creepage_kicad = kicad_mode;
                const auto r0 = test::canonical(sess.board, r, sess.check(r, opt, sess.read(b0)));
                auto e1 = sess.read(b1);
                REQUIRE(e1.local);
                const auto r1 = test::canonical(sess.board, r, sess.check(r, opt, std::move(e1)));
                CHECK_FALSE(creep_cache_stats(sess).full);
                CHECK(creep_cache_stats(sess).reused >= 1);
                if (t == 1) {
                    ref0 = r0;
                    ref1 = r1;
                } else {
                    CHECK(r0 == ref0);
                    CHECK(r1 == ref1);
                }
            }
        }

        // 4. An unrelated net adding a tangent node on a slot's end circle must not change a
        // cached pair's reported path (consecutive arc steps on the same circle are merged).
        {
            auto slot_board = [](bool with_third_net) {
                std::ostringstream s;
                s << "(kicad_pcb (general (thickness 1.6))\n"
                  << " (layers (0 F.Cu signal) (1 B.Cu signal) (25 Edge.Cuts user))\n"
                  << " (net 0 \"\") (net 1 HV1) (net 2 HV2) (net 3 LV1)\n"
                  << " (gr_rect (start 0 0) (end 45 20) (stroke (width 0.05)) (fill no) (layer Edge.Cuts) (uuid e0))\n"
                  << " (footprint \"Lib:H\" (layer \"F.Cu\") (at 10 8) (uuid \"fh0\")"
                  << "  (pad \"\" np_thru_hole oval (at 0 0) (size 1.2 3.0) (drill oval 1.2 3.0) (layers \"*.Cu\") (uuid \"ph0\")))\n"
                  << " (segment (start 9 4) (end 11 5) (width 0.25) (layer F.Cu) (net 1) (uuid \"cs1\"))\n"
                  << " (segment (start 9 6.5) (end 11 7.5) (width 0.25) (layer F.Cu) (net 0) (uuid \"cs3\"))\n";
                if (with_third_net)
                    s << " (segment (start 14 6.5) (end 16 7.5) (width 0.25) (layer F.Cu) (net 3) (uuid \"cs5\"))\n";
                s << ")";
                return s.str();
            };
            BoardSession sess;
            DrcOptions opt;
            opt.threads = 1;
            opt.creepage = true;
            opt.creepage_kicad = kicad_mode;
            const Rules r = make_rules(true);
            const std::string b0 = slot_board(false);
            const std::string b1 = slot_board(true);
            REQUIRE(test::canonical(sess.board, r, sess.check(r, opt, sess.read(b0))) ==
                    test::canonical(read_board(b0), r, run_drc(read_board(b0), r, opt)));
            auto e1 = sess.read(b1);
            REQUIRE(e1.local);
            CHECK(test::canonical(sess.board, r, sess.check(r, opt, std::move(e1))) ==
                  test::canonical(read_board(b1), r, run_drc(read_board(b1), r, opt)));
        }

        // 5. Repeating a check whose creepage path has no valid witnesses (r.found && !valid)
        // must preserve valid=false instead of fabricating a self-track violation.
        {
            const std::string min_board =
                "(kicad_pcb (general (thickness 1.6))\n"
                " (layers (0 F.Cu signal) (1 In1.Cu signal) (2 B.Cu signal) (25 Edge.Cuts user))\n"
                " (net 0 \"\") (net 1 HV1) (net 2 HV2) (net 3 LV1) (net 4 LV2)\n"
                " (footprint \"Lib:H\" (layer \"F.Cu\") (at 10 8) (uuid \"fh0\")"
                "  (pad \"\" np_thru_hole oval (at 0 0) (size 1.2 3.0) (drill oval 1.2 3.0) (layers \"*.Cu\") (uuid \"ph0\")))\n"
                " (segment (start 9 6.5) (end 11 7.5) (width 0.25) (layer B.Cu) (net 0) (uuid \"cs2\"))\n"
                " (segment (start 10 2) (end 10 14) (width 0.2) (layer F.Cu) (net 4) (uuid \"cb11\"))\n"
                ")";
            Rules r;
            r.custom = std::make_shared<RuleFile>(
                parse_rule_file("(version 1)\n(rule all (constraint creepage (min 5mm)))\n", {{"F.Cu"}, {"In1.Cu"}, {"B.Cu"}}));
            BoardSession sess;
            DrcOptions opt;
            opt.threads = 1;
            opt.creepage = true;
            opt.creepage_kicad = kicad_mode;
            const std::string expected = test::canonical(read_board(min_board), r, run_drc(read_board(min_board), r, opt));
            for (int pass = 0; pass < 3; ++pass) {
                auto e = sess.read(min_board);
                if (pass > 0) REQUIRE(e.local);
                const auto got = test::canonical(sess.board, r, sess.check(r, opt, std::move(e)));
                CHECK(got == expected);
                if (pass > 0) CHECK_FALSE(creep_cache_stats(sess).full);
            }
        }

        // 6. Reordering equal-distance zone fills must invalidate the zone's cached creepage
        // pairs so the marker position matches a fresh check.
        {
            auto order_board = [](bool flip) {
                std::ostringstream s;
                s << "(kicad_pcb (version 20241229) (general (thickness 1.6))\n"
                  << " (layers (0 F.Cu signal) (2 B.Cu signal) (25 Edge.Cuts user))\n"
                  << " (net 0 \"\") (net 1 HV1) (net 2 HV2)\n"
                  << " (gr_rect (start 0 0) (end 50 40) (stroke (width 0.05)) (fill no) (layer Edge.Cuts) (uuid e0))\n"
                  << " (segment (start 5 10) (end 25 10) (width 0.3) (layer F.Cu) (net 1) (uuid t_hv1))\n"
                  << " (zone (net 2) (net_name \"HV2\") (layer \"F.Cu\") (uuid \"z_hv2\")\n"
                  << "  (polygon (pts (xy 5 11) (xy 25 11) (xy 25 20) (xy 5 20)))\n";
                const int xs[2] = {flip ? 18 : 8, flip ? 8 : 18};
                for (int x : xs)
                    s << "  (filled_polygon (layer \"F.Cu\") (pts (xy " << x << " 12) (xy " << (x + 2)
                      << " 12) (xy " << (x + 2) << " 15) (xy " << x << " 15)))\n";
                s << "))";
                return s.str();
            };
            Rules r;
            r.custom = std::make_shared<RuleFile>(
                parse_rule_file("(version 1)\n(rule all (constraint creepage (min 5mm)))\n", {{"F.Cu"}, {"B.Cu"}}));
            BoardSession sess;
            DrcOptions opt;
            opt.threads = 1;
            opt.creepage = true;
            opt.creepage_kicad = kicad_mode;
            const std::string b0 = order_board(false);
            const std::string b1 = order_board(true);
            REQUIRE(test::canonical(sess.board, r, sess.check(r, opt, sess.read(b0))) ==
                    test::canonical(read_board(b0), r, run_drc(read_board(b0), r, opt)));
            auto e1 = sess.read(b1);
            REQUIRE(e1.local);
            const auto res1 = sess.check(r, opt, std::move(e1));
            CHECK_FALSE(creep_cache_stats(sess).full);
            CHECK(creep_cache_stats(sess).searched >= 1);
            CHECK(test::canonical(sess.board, r, res1) ==
                  test::canonical(read_board(b1), r, run_drc(read_board(b1), r, opt)));
            // Flipping back must also match the original marker position.
            auto e2 = sess.read(b0);
            REQUIRE(e2.local);
            CHECK(test::canonical(sess.board, r, sess.check(r, opt, std::move(e2))) ==
                  test::canonical(read_board(b0), r, run_drc(read_board(b0), r, opt)));
        }
    }
}

TEST_CASE("creepage invalidates both sides of a multi-track move and changes of model settings", "[incremental][creepage]") {
    for (const bool kicad : {false, true}) {
        test::CreepEditSequence seq(kicad, false);
        seq.options.threads = 8;
        seq.options.max_per_type = 1;
        for (unsigned code : {48u, 49u, 50u, 51u, 52u, 53u, 56u, 57u, 58u, 59u}) seq.change(code);
        const auto original = seq.change(255);
        auto compare = [&](const std::string& text, bool full) {
            auto edits = seq.session.read(text);
            REQUIRE(seq.compare(text, std::move(edits)));
            CHECK(creep_cache_stats(seq.session).full == full);
        };
        compare(original, true);
        compare(original, false);
        CHECK(creep_cache_stats(seq.session).reused > 0);
        seq.change(121);
        const auto moved = seq.change(123);
        compare(moved, false);
        CHECK(creep_cache_stats(seq.session).searched > 0);
        compare(original, false);
        seq.rules.max_error += 1;
        compare(original, true);
        auto layers = original;
        layers.replace(layers.find("In1.Cu"), 6, "In2.Cu");
        compare(layers, true);
        compare(original, true);
        seq.options.checks = CheckSet::none();
        REQUIRE(seq.options.checks.add(vt::kCreepage));
        auto what = seq.options.checks.reads() | rule_reads(*seq.rules.custom);
        for (const auto* text : {&original, &original, &moved}) {
            auto edits = seq.session.read(*text, nullptr, 8, what);
            const auto got = seq.session.check(seq.rules, seq.options, std::move(edits));
            const auto fresh = read_board(*text, nullptr, 1, what);
            REQUIRE(test::canonical(seq.session.board, seq.rules, got) ==
                    test::canonical(fresh, seq.rules, run_drc(fresh, seq.rules, seq.options)));
        }
    }
}
