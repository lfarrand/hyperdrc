// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// The broad phase's per-item margins and the flat constraint cache. The reference for both is
// the slow way: one margin for every item (DrcOptions::uniform_margins), and a plain resolve().
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/constraints.hpp"
#include "hd/drc.hpp"
#include "hd/dru.hpp"
#include "hd/report.hpp"
#include "margins.hpp"
#include "resolve_cache.hpp"

using namespace hd;
using hd::test::Pcb;

namespace {

const std::vector<std::string> kNets = {"", "HV1", "HV2", "LV1", "LV2", "GND", "USB_DP", "USB_DN"};

std::shared_ptr<const RuleFile> rule_file(const std::string& body) {
    auto f = std::make_shared<RuleFile>(parse_rule_file("(version 1)\n" + body, {{"F.Cu"}, {"In1.Cu"}, {"B.Cu"}}));
    INFO(body);
    REQUIRE(f->errors.empty());
    for (const auto& r : f->rules) REQUIRE(r.applied());
    return f;
}

std::string rule(const std::string& condition, const std::string& constraint, double min_mm, const std::string& extra = "") {
    std::ostringstream s;
    s << "(rule \"r\" " << extra;
    if (!condition.empty()) s << " (condition \"" << condition << "\")";
    s << " (constraint " << constraint << " (min " << min_mm << "mm)))\n";
    return s.str();
}

// Everything random comes from here: the standard distributions differ between libraries.
class Random {
public:
    explicit Random(std::uint32_t seed) : rng_(seed) {}
    std::size_t below(std::size_t n) { return rng_() % n; }
    double real(double lo, double hi) { return lo + (hi - lo) * (static_cast<double>(rng_() % 100001) / 100000.0); }
    bool chance(int percent) { return below(100) < static_cast<std::size_t>(percent); }
    template <class T>
    const T& pick(const std::vector<T>& v) { return v[below(v.size())]; }

private:
    std::mt19937 rng_;
};

const std::vector<std::string> kConditions = {
    "",
    "A.NetClass == 'HV'",
    "A.NetClass == 'HV' && B.NetClass != 'HV'",
    "A.NetClass == 'HV' && B.NetClass == 'LV'",
    "A.NetName == 'HV1' || B.NetName == 'HV2'",
    "A.NetName == 'HV*' && !(B.NetName == 'HV*')",
    "B.NetName == 'GND'",
    "A.Type == 'Via' && B.Type == 'Pad'",
    "A.Type == 'Zone'",
    "A.NetClass == 'HV' && B.Type == 'Zone' && A.Layer == B.Layer",
    "A.Net != B.Net",
    "AB.isCoupledDiffPair()",
    "A.inDiffPair('*') && !AB.isCoupledDiffPair()",
    "A.Width > 0.25mm",
    "L.Layer == 'In1.Cu' && A.NetClass == 'LV'",
    "A.existsOnLayer('B.Cu') && B.NetClass == 'HV'",
    "A.memberOfFootprint('U1')",
    "A.intersectsArea('zone_a')",
    "A.enclosedByArea('zone_a') && B.NetClass == 'HV'",
    "A.Pad_Type == 'SMD' || A.Via_Type == 'Micro'",
};

// Groups and sheets: the random boards have none, so only the tests with a `World` use these.
const std::vector<std::string> kMemberConditions = {
    "A.memberOfGroup('outer')",
    "A.memberOfGroup('inner') && !B.memberOfGroup('inner')",
    "B.memberOfSheet('/power/')",
    "A.memberOfSheetOrChildren('/logic') && B.NetClass == 'HV'",
};

std::string xy(double x, double y) {
    std::ostringstream s;
    s << "(xy " << x << " " << y << ")";
    return s.str();
}

std::string rect(double x, double y, double w, double h) {
    return "(pts " + xy(x, y) + " " + xy(x + w, y) + " " + xy(x + w, y + h) + " " + xy(x, y + h) + ")";
}

struct Generated {
    Board board;
    Rules rules;
    std::string text, dru;
};

// A crowded board with every kind of shape, in net classes and with custom rules of very
// different distances.
Generated generate(std::uint32_t seed) {
    Random r(seed);
    Generated g;
    Pcb p(false, 1);
    const double size = 24;
    p.edge_rect(0, 0, size, size);
    p.raw("(gr_circle (center 12 12) (end 13 12) (layer \"Edge.Cuts\"))");
    const std::vector<std::string> layers = {"F.Cu", "In1.Cu", "B.Cu"};
    const std::vector<double> widths = {0.1, 0.2, 0.3, 1.0};
    auto at = [&] { return std::round(r.real(-0.5, size + 0.5) * 1e4) / 1e4; };
    for (int i = 0; i < 70; ++i) {
        const double x = at(), y = at(), dx = r.real(-2, 2), dy = r.chance(40) ? 0 : r.real(-2, 2);
        const std::string &l = r.pick(layers), &n = r.pick(kNets);
        const double w = r.pick(widths);
        if (r.chance(20)) p.arc(x, y, x + 0.5, y + r.real(0.1, 0.8), x + 1, y, w, l, n);
        else p.segment(x, y, x + dx, y + dy, w, l, n);
    }
    for (int i = 0; i < 25; ++i) {
        const double x = at(), y = at();
        const std::string& n = r.pick(kNets);
        if (r.chance(20)) p.via(x, y, 0.3, 0.1, n, "F.Cu", "In1.Cu", "micro");
        else if (r.chance(20)) p.via(x, y, 0.5, 0.25, n, "In1.Cu", "B.Cu", "blind");
        else p.via(x, y, 0.6, 0.3, n);
    }
    const std::vector<std::string> shapes = {"rect", "circle", "oval", "roundrect"};
    for (int f = 0; f < 8; ++f) {
        std::ostringstream s;
        s << "(footprint \"L:F\" (layer \"F.Cu\") (at " << at() << " " << at() << " " << 15 * r.below(24) << ") (property \"Reference\" \"U" << f
          << "\")";
        if (r.chance(20)) s << " (clearance " << r.real(0.05, 2.5) << ")";
        for (int k = 0; k < 4; ++k) {
            const int type = static_cast<int>(r.below(4));  // SMD, SMD, plated, not plated
            // Sometimes a number again: one logical pad, on two nets at times.
            s << " (pad \"" << (r.chance(25) ? 1 : k + 1) << "\" " << (type < 2 ? "smd" : type == 2 ? "thru_hole" : "np_thru_hole") << " "
              << r.pick(shapes) << " (at " << 1.4 * k << " 0) (size 1 0.8)";
            if (type >= 2) s << (r.chance(30) ? " (drill oval 0.7 0.4)" : " (drill 0.5)");
            s << (type < 2 ? " (layers \"F.Cu\")" : " (layers \"*.Cu\")") << " (roundrect_rratio 0.25)";
            if (type != 3) s << " (net \"" << r.pick(kNets) << "\")";
            if (r.chance(15)) s << " (clearance " << r.real(0.05, 3) << ")";
            s << ")";
        }
        p.raw(s.str() + ")");
    }
    for (int z = 0; z < 6; ++z) {
        const double x = r.real(0, size - 4), y = r.real(0, size - 4), w = r.real(0.5, 4), h = r.real(0.5, 4);
        const std::string &l = r.pick(layers), &n = r.pick(kNets);
        std::ostringstream s;
        s << "(zone (net \"" << n << "\") (net_name \"" << n << "\") (layer \"" << l << "\")"
          << (r.chance(35) ? " (attr (teardrop (type padvia)))" : "") << " (connect_pads (clearance " << (r.chance(30) ? r.real(0.5, 4) : 0.2)
          << ")) (fill yes) (polygon " << rect(x, y, w, h) << ") (filled_polygon (layer \"" << l << "\") " << rect(x, y, w, h) << "))";
        p.raw(s.str());
    }
    p.raw("(zone (net 0) (net_name \"\") (layers \"F.Cu\" \"B.Cu\") (name \"zone_a\") (keepout (tracks allowed) (vias allowed) (pads allowed)"
          " (copperpour allowed) (footprints allowed)) (polygon " + rect(4, 4, 9, 9) + "))");
    g.text = p.str();
    g.board = read_board(g.text);

    auto distance = [&] { return std::round(r.real(0.02, r.chance(50) ? 0.5 : 5) * 100) / 100; };
    auto nm = [&](int off) { return r.chance(off) ? 0.0 : to_nm(distance()); };
    g.rules.clearance = nm(5);
    g.rules.min_clearance = r.chance(70) ? 0 : to_nm(0.15);
    g.rules.hole_clearance = nm(20);
    g.rules.hole_to_hole = nm(20);
    g.rules.edge_clearance = nm(20);
    if (r.chance(10)) g.rules.epsilon = 0;
    g.rules.set_class_clearance("HV", to_nm(distance()));
    g.rules.set_class_clearance("LV", to_nm(distance()));
    g.rules.set_class_clearance("USB", to_nm(0.4));
    g.rules.classes["USB"].diff_pair_gap = to_nm(0.1);
    g.rules.add_pattern("HV*", "HV");
    g.rules.add_pattern("LV*", "LV");
    g.rules.add_pattern("USB*", "USB");
    const std::vector<std::string> kinds = {"clearance", "clearance", "clearance", "hole_clearance", "edge_clearance", "hole_to_hole"};
    for (std::size_t i = 0, n = r.below(7); i < n; ++i) {
        const std::string extra = r.chance(15) ? "(layer outer)" : r.chance(10) ? "(layer \"In1.Cu\")" : r.chance(8) ? "(severity ignore)" : "";
        g.dru += rule(r.pick(kConditions), r.pick(kinds), distance(), extra);
    }
    if (!g.dru.empty()) g.rules.custom = rule_file(g.dru);
    return g;
}

// The whole JSON report but for what describes the run, and the number of pairs tested.
std::string report_of(const Board& b, const Rules& rules, DrcResult r, bool keep_pairs = false) {
    r.seconds = 0;
    r.threads_used = 1;
    if (!keep_pairs) r.pairs_tested = 0;
    std::ostringstream s;
    write_json(s, b, rules, r, "board");
    return s.str();
}

DrcResult run(const Generated& g, bool uniform, int threads, bool propagate) {
    DrcOptions o;
    o.threads = threads;
    o.uniform_margins = uniform;
    o.propagate_nets = propagate;
    o.all_track_errors = true;
    return run_drc(g.board, g.rules, o);
}

// A copper layer that the board does not use: its index is after those of the enabled layers.
constexpr int kDisabledLayer = 3;

// Nets by number (kNets), HV and LV by class.
class World : public RuleWorld {
public:
    std::string_view net_name(int n) const override { return kNets[static_cast<std::size_t>(n)]; }
    const std::vector<std::string>& net_classes(int n) const override {
        static const std::vector<std::string> kHv = {"HV"}, kLv = {"LV"}, kNone;
        return n == 1 || n == 2 ? kHv : n == 3 || n == 4 ? kLv : kNone;
    }
    bool net_exists(std::string_view name) const override { return !name.empty() && std::find(kNets.begin(), kNets.end(), name) != kNets.end(); }
    int copper_layers() const override { return 3; }
    std::vector<std::string_view> layer_names(int l) const override {
        static const char* const kNames[] = {"F.Cu", "In1.Cu", "B.Cu", "In5.Cu"};
        return l >= 0 && l <= kDisabledLayer ? std::vector<std::string_view>{kNames[l]} : std::vector<std::string_view>{};
    }
    std::string_view footprint_reference(int fp) const override { return fp == 0 ? "U1" : "U2"; }
    std::string_view footprint_lib_id(int) const override { return "L:F"; }
    std::string_view footprint_sheet(int fp) const override { return fp == 0 ? "/power/" : "/logic/"; }
    std::string_view group_name(int g) const override { return g == 0 ? "outer" : "inner"; }
    int group_parent(int g) const override { return g == 1 ? 0 : -1; }
    std::string_view footprint_field(int, std::string_view) const override { return {}; }
    const std::vector<std::string>& footprint_classes(int) const override {
        static const std::vector<std::string> kNone;
        return kNone;
    }
    double footprint_angle(int) const override { return 0; }
    std::optional<bool> area(AreaFn, std::string_view, const RuleItem& item, int layer) const override {
        return item.area_class == 1 && layer != 2;  // in it on two of the three layers
    }
    std::optional<bool> area_of(AreaFn, const RuleItem& target, const RuleItem& item, int layer) const override {
        return item.area_class == 1 && target.type == RuleItemType::Zone && layer != 2;
    }
};

std::vector<RuleItem> some_items() {
    std::vector<RuleItem> out;
    for (int net = 0; net < static_cast<int>(kNets.size()); ++net)
        for (int kind = 0; kind < 6; ++kind) {
            RuleItem it;
            it.connected = true;
            it.net = net;
            it.area_class = (net + kind) % 3 - 1;
            it.group = (net + 2 * kind) % 3 - 1;
            if (kind < 2) {
                it.type = RuleItemType::Track;
                it.layer = kind;
                it.layers = std::uint64_t{1} << kind;
                it.width = kind ? 200000 : 300000;
            } else if (kind < 4) {
                it.type = RuleItemType::Via;
                it.layers = kind == 2 ? 7 : 3;
                it.via_type = kind == 2 ? 0 : 3;
            } else if (kind == 4) {
                it.type = RuleItemType::Pad;
                it.layers = 1;
                it.layer = 0;
                it.pad_type = 1;
                it.footprint = net % 2;
            } else {
                it.type = RuleItemType::Zone;
                it.layers = 4;
                it.layer = 2;
                it.local_clearance = net == 3 ? 900000 : -1;
            }
            out.push_back(it);
        }
    return out;
}

// The same, and for each net a track and a via that are on the disabled layer.
std::vector<RuleItem> some_items_and_disabled() {
    std::vector<RuleItem> out = some_items();
    for (int net = 0; net < static_cast<int>(kNets.size()); ++net) {
        RuleItem it;
        it.connected = true;
        it.net = net;
        it.type = RuleItemType::Track;
        it.layer = kDisabledLayer;
        it.layers = std::uint64_t{1} << kDisabledLayer;
        it.width = 200000;
        out.push_back(it);
        it.type = RuleItemType::Via;
        it.layer = -1;
        it.layers |= 1;
        it.width = 0;
        out.push_back(it);
    }
    return out;
}

}  // namespace

TEST_CASE("may_hold never refuses an item of a pair the condition accepts", "[margins][dru]") {
    const World w;
    const std::vector<RuleItem> items = some_items();
    std::vector<std::string> conditions = kConditions;
    conditions.insert(conditions.end(), kMemberConditions.begin(), kMemberConditions.end());
    // Undefined values, arithmetic on answers, and nested unknowns.
    for (const char* c : {"!(A.Width > B.Width)", "(A.NetClass == 'HV') + (B.NetClass == 'HV') == 1", "A.Layer != B.Layer",
                          "!(A.NetName == 'HV1' && B.NetName == 'LV1')", "!(!(A.Type == 'Via') || !(B.Type == 'Track'))",
                          "A.NetClass == B.NetClass && A.Type == 'Track'", "!AB.isCoupledDiffPair() && A.Type == 'Via'"})
        conditions.push_back(c);
    std::size_t accepted = 0, refused = 0;
    for (const std::string& text : conditions) {
        if (text.empty()) continue;
        const Condition c = compile_condition(text);
        INFO(text);
        REQUIRE(c.root);
        REQUIRE(c.unsupported.empty());
        for (int layer = -1; layer < 3; ++layer) {
            std::vector<char> side[2];
            for (int s = 0; s < 2; ++s)
                for (const RuleItem& it : items) {
                    side[s].push_back(may_hold(c, w, it, s, layer, Constraint::Clearance));
                    if (!side[s].back()) ++refused;
                }
            bool safe = true;
            for (std::size_t a = 0; a < items.size(); ++a)
                for (std::size_t b = 0; b < items.size(); ++b)
                    if (evaluate(c, w, items[a], &items[b], layer, Constraint::Clearance)) {
                        ++accepted;
                        safe = safe && ((side[0][a] && side[1][b]) || (side[0][b] && side[1][a]));
                    }
            CHECK(safe);
        }
    }
    CHECK(accepted > 1000);
    CHECK(refused > 1000);
}

TEST_CASE("may_hold tells the sides of a condition apart", "[margins][dru]") {
    const World w;
    auto item = [](RuleItemType t, int net) {
        RuleItem it;
        it.type = t;
        it.connected = true;
        it.net = net;
        return it;
    };
    const RuleItem hv = item(RuleItemType::Track, 1), lv = item(RuleItemType::Track, 3), gnd = item(RuleItemType::Via, 5);
    const RuleItem dp = item(RuleItemType::Track, 6);
    auto sides = [&](const char* text, const RuleItem& it) {
        const Condition c = compile_condition(text);
        return std::make_pair(may_hold(c, w, it, 0, 0), may_hold(c, w, it, 1, 0));
    };
    using P = std::pair<bool, bool>;
    CHECK(sides("A.NetClass == 'HV' && B.NetClass == 'LV'", hv) == P{true, false});
    CHECK(sides("A.NetClass == 'HV' && B.NetClass == 'LV'", lv) == P{false, true});
    CHECK(sides("A.NetClass == 'HV' && B.NetClass == 'LV'", gnd) == P{false, false});
    CHECK(sides("A.NetClass == 'HV' || B.NetClass == 'LV'", gnd) == P{true, true});
    CHECK(sides("!(A.NetClass == 'HV' || B.NetClass == 'LV')", hv) == P{false, true});
    CHECK(sides("A.NetClass == 'HV'", gnd) == P{false, true});
    CHECK(sides("AB.isCoupledDiffPair()", gnd) == P{false, true});
    CHECK(sides("AB.isCoupledDiffPair()", dp) == P{true, true});
    CHECK(sides("L.Layer == 'B.Cu'", hv) == P{false, false});  // asked for F.Cu
    CHECK_FALSE(may_hold(compile_condition("A.NetName =="), w, hv, 0, 0));  // no condition to hold
}

TEST_CASE("reaches: which rules, and on which layers", "[margins][constraints]") {
    const World w;
    Rules rules;
    rules.custom = rule_file(rule("A.NetClass == 'HV'", "clearance", 8) + rule("", "clearance", 0.1) + rule("", "hole_clearance", 3) +
                             rule("L.Layer == 'In1.Cu'", "clearance", 2, "(layer outer)") +
                             rule("L.Layer == 'In1.Cu'", "clearance", 4) + rule("", "clearance", 5, "(layer \"F.SilkS\")") +
                             "(rule \"max\" (constraint clearance (max 9mm)))");
    // Not 0.1 mm, not the hole rule, not the max. F.SilkS is no copper layer: a rule there still
    // counts where the test is on no particular layer.
    const ConstraintResolver resolver(rules, rules.custom.get(), w);
    const std::vector<RuleItem> items = some_items();
    const auto r = resolver.reaches(Constraint::Clearance, items, 200000);
    REQUIRE(r.size() == 4);
    CHECK(r[0].distance == 8e6);
    for (std::size_t i = 0; i < items.size(); ++i) {
        CHECK((r[0].side[0][i] != 0) == (items[i].net == 1 || items[i].net == 2));
        CHECK(r[0].side[1][i]);
        CHECK_FALSE(r[1].side[0][i]);  // 2 mm: an outer layer that is In1.Cu
        CHECK(r[2].side[0][i]);
        CHECK(r[3].side[0][i]);
    }
    CHECK(resolver.reaches(Constraint::Clearance, items, 8e6).empty());
    CHECK(resolver.reaches(Constraint::HoleClearance, items, 0).size() == 1);
}

TEST_CASE("reaches: a rule for a layer that the board does not use", "[margins][constraints]") {
    const World w;
    Rules rules;
    rules.custom = rule_file(rule("L.Layer == 'In5.Cu' && A.NetClass == 'HV'", "hole_to_hole", 4));
    const ConstraintResolver resolver(rules, rules.custom.get(), w);
    // Two items on that layer can be tested there, and the rule then applies.
    const std::vector<RuleItem> items = some_items_and_disabled();
    const auto r = resolver.reaches(Constraint::HoleToHole, items, 0);
    REQUIRE(r.size() == 1);
    CHECK(r[0].distance == 4e6);
    for (std::size_t i = 0; i < items.size(); ++i) {
        CHECK((r[0].side[0][i] != 0) == (items[i].net == 1 || items[i].net == 2));
        CHECK(r[0].side[1][i]);
    }
    // With no item on it, no pair is tested there: the rule widens nothing.
    const std::vector<RuleItem> enabled = some_items();
    for (const auto& x : resolver.reaches(Constraint::HoleToHole, enabled, 0))
        CHECK(std::count(x.side[0].begin(), x.side[0].end(), 0) == static_cast<std::ptrdiff_t>(enabled.size()));
    // The highest index that a layer mask has, and a board with all 64 layers enabled.
    RuleItem last = items.back();
    last.layers = std::uint64_t{1} << 63;
    rules.custom = rule_file(rule("", "hole_to_hole", 4));
    class Full : public World {
    public:
        int copper_layers() const override { return 64; }
    } full;
    CHECK(ConstraintResolver(rules, rules.custom.get(), w).reaches(Constraint::HoleToHole, {last}, 0).size() == 1);
    CHECK(ConstraintResolver(rules, rules.custom.get(), full).reaches(Constraint::HoleToHole, {last}, 0).size() == 1);
}

TEST_CASE("two margins add up to what any rule requires of the pair", "[margins]") {
    const World w;
    const std::vector<RuleItem> items = some_items_and_disabled();
    std::vector<std::string> conditions = kConditions;
    conditions.insert(conditions.end(), kMemberConditions.begin(), kMemberConditions.end());
    conditions.push_back("L.Layer == 'In5.Cu'");
    conditions.push_back("L.Layer == 'In5.Cu' && A.NetClass == 'HV'");
    Random r(20261223);
    const std::vector<std::string> kinds = {"clearance", "clearance", "hole_clearance", "edge_clearance", "hole_to_hole"};
    std::size_t tight = 0;
    for (int round = 0; round < 60; ++round) {
        std::string dru;
        for (std::size_t i = 0, n = 1 + r.below(6); i < n; ++i)
            dru += rule(r.pick(conditions), r.pick(kinds), std::round(r.real(0, 8) * 100) / 100, r.chance(20) ? "(layer outer)" : "");
        Rules rules;
        rules.clearance = r.chance(10) ? 0 : to_nm(0.2);
        rules.hole_clearance = r.chance(20) ? 0 : to_nm(0.25);
        rules.hole_to_hole = r.chance(20) ? 0 : to_nm(0.25);
        rules.edge_clearance = r.chance(20) ? 0 : to_nm(0.5);
        rules.set_class_clearance("HV", to_nm(r.real(0, 3)));
        rules.add_pattern("HV*", "HV");
        rules.custom = rule_file(dru);
        ConstraintResolver resolver(rules, rules.custom.get(), w);
        resolver.cache_nets(static_cast<int>(kNets.size()));
        MarginItems in{items, {}, {}, {}};
        for (const RuleItem& it : items) {
            in.clearance.push_back(std::max(rules.values_for(kNets[static_cast<std::size_t>(it.net)]).clearance, it.local_clearance));
            in.copper.push_back(1 + r.below(50));
            in.holes.push_back(it.type == RuleItemType::Via ? 5 : 0);
        }
        const Margins m = item_margins(rules, resolver, in);
        bool enough = true;
        for (std::size_t a = 0; a < items.size(); ++a) {
            enough = enough && m.copper[a] >= m.copper_rest && m.hole[a] >= m.hole_rest;
            for (std::size_t b = 0; b < items.size(); ++b)
                for (int layer = -1; layer <= kDisabledLayer; ++layer) {
                    auto need = [&](Constraint c) { return resolver.resolve(c, items[a], &items[b], layer).min.value_or(0.0); };
                    const double clearance = need(Constraint::Clearance);
                    enough = enough && m.copper[a] + m.copper[b] >= clearance - 1e-6;
                    if (m.copper[a] + m.copper[b] < clearance + 1) ++tight;
                    enough = enough && m.copper[a] + m.hole[b] >= need(Constraint::HoleClearance) - 1e-6;
                    enough = enough && m.hole[a] + m.hole[b] >= need(Constraint::HoleToHole) - 1e-6;
                    enough = enough && m.edge >= need(Constraint::EdgeClearance);
                }
            // A pad's own clearance: against anything, whatever the rules give the other.
            for (double own : {50000.0, 3e6})
                for (std::size_t b = 0; b < items.size(); ++b) {
                    enough = enough && m.pad_copper(a, own) + m.copper[b] >= own - 1e-6 && m.pad_copper(a, own) + m.hole[b] >= own - 1e-6;
                    enough = enough && m.pad_hole(a, own) + m.copper[b] >= own - 1e-6;
                }
        }
        INFO(dru);
        CHECK(enough);
    }
    CHECK(tight > 1000);  // and not by far too much
}

TEST_CASE("a wide rule widens one side only", "[margins]") {
    const World w;
    const std::vector<RuleItem> items = some_items();
    Rules rules;  // 0.2 mm clearance
    auto margins = [&](const std::string& dru, std::size_t hv_shapes) {
        rules.custom = rule_file(dru);
        const ConstraintResolver resolver(rules, rules.custom.get(), w);
        MarginItems in{items, std::vector<double>(items.size(), 200000), {}, std::vector<std::size_t>(items.size(), 0)};
        for (const RuleItem& it : items) in.copper.push_back(it.net == 1 || it.net == 2 ? hv_shapes : 100);
        return item_margins(rules, resolver, in);
    };
    const Margins m = margins(rule("A.NetClass == 'HV'", "clearance", 8), 1);
    for (std::size_t i = 0; i < items.size(); ++i) {
        const bool hv = items[i].net == 1 || items[i].net == 2;
        CHECK(m.copper[i] == (hv ? 7.9e6 : 100000));  // the others have 0.1 mm in any case
    }
    // Most of the board is HV: then half each is less.
    for (double c : margins(rule("A.NetClass == 'HV'", "clearance", 8), 100000).copper) CHECK(c == 4e6);
    // The outline takes edge rules, the holes take hole rules.
    const Margins e = margins(rule("A.NetClass == 'HV'", "edge_clearance", 5) + rule("", "hole_clearance", 3), 1);
    CHECK(e.edge == 5e6);
    for (double c : e.copper) CHECK(c == 100000);
    for (double h : e.hole) CHECK(h == 3e6);
    // Nothing to check: no margins, and no infinity from an empty minimum.
    rules.custom = nullptr;
    const ConstraintResolver none(rules, nullptr, w);
    const std::vector<RuleItem> no_items;
    const Margins z = item_margins(rules, none, MarginItems{no_items, {}, {}, {}});
    CHECK(z.copper.empty());
    CHECK(z.copper_rest == 0);
}

TEST_CASE("the constraint cache gives each question its own answer, in the table or in the map", "[margins][cache]") {
    constexpr std::size_t kItems = 9;
    constexpr int kLayers = 3;
    // Room for everything, for the index and some of the rows, and too little for the index.
    constexpr std::size_t kConstraints = static_cast<std::size_t>(Constraint::Other) + 1;
    const std::size_t index = kConstraints * (kLayers + 1) * kItems;
    for (std::size_t room : {ResolveCache::kMaxCells, index, index - 1}) {
        ResolveCache cache(kItems, kLayers, room);
        Random r(7);
        std::size_t made = 0;
        std::vector<const Resolved*> kept;
        std::vector<double> values;
        bool right = true;
        for (int k = 0; k < 20000; ++k) {
            const int c = static_cast<int>(r.below(kConstraints));
            const int a = static_cast<int>(r.below(kItems)), b = static_cast<int>(r.below(kItems + 1)) - 1;
            const int layer = static_cast<int>(r.below(kLayers + 1)) - 1;
            const double want = c * 1000 + a * 100 + (b + 1) * 10 + layer + 1;
            const Resolved& got = cache.get(static_cast<Constraint>(c), a, b, layer, [&] {
                ++made;
                Resolved x;
                x.min = want;
                return x;
            });
            right = right && got.min == want;
            kept.push_back(&got);
            values.push_back(want);
        }
        for (std::size_t k = 0; k < kept.size(); ++k) right = right && kept[k]->min == values[k];  // still where they were
        CHECK(right);
        CHECK(made == cache.size());
        CHECK(made <= index * (kItems + 1));
        if (room == ResolveCache::kMaxCells) CHECK(cache.in_map() == 0);
        if (room == index) CHECK((cache.in_map() > 0 && cache.in_map() < cache.size()));
        if (room == index - 1) CHECK(cache.in_map() == cache.size());
    }
}

TEST_CASE("a layer without a place in the constraint cache has its own answers", "[margins][cache]") {
    // Each layer is asked for each constraint and pair, so that an index outside the table meets
    // each question whose place it could take: the next constraint, the next item, the end.
    constexpr int kItems = 3, kLayers = 2, kConstraints = static_cast<int>(Constraint::Other) + 1;
    constexpr std::size_t kIndex = static_cast<std::size_t>(kConstraints * (kLayers + 1) * kItems);
    const std::vector<int> layers = {-1, 0, 1, 2, 3, 4, 5, 62, 63, 64, 1000, -2, -3, std::numeric_limits<int>::max(), std::numeric_limits<int>::min()};
    for (std::size_t room : {ResolveCache::kMaxCells, kIndex, std::size_t{0}}) {
        ResolveCache cache(kItems, kLayers, room);
        std::size_t made = 0;
        for (int pass = 0; pass < 2; ++pass) {
            bool right = true;
            double want = 0;
            for (int c = 0; c < kConstraints; ++c)
                for (int layer : layers)
                    for (int a = 0; a < kItems; ++a)
                        for (int b = -1; b < kItems; ++b) {
                            ++want;
                            right = right && cache.get(static_cast<Constraint>(c), a, b, layer, [&] {
                                                      ++made;
                                                      Resolved x;
                                                      x.min = want;
                                                      return x;
                                                  }).min == want;
                        }
            CHECK(right);
            CHECK(made == static_cast<std::size_t>(want));  // each once, in the first pass
            CHECK(cache.size() == made);
        }
        // The enabled layers, and only they, are in the table.
        if (room == ResolveCache::kMaxCells) CHECK(cache.size() - cache.in_map() == kIndex * (kItems + 1));
        if (room == 0) CHECK(cache.in_map() == cache.size());
    }
    // The pair of the report: track width on layer 2 of 2 had the place of via diameter.
    ResolveCache cache(1, 2);
    auto ask = [&](Constraint c, int layer, double value) {
        return cache.get(c, 0, -1, layer, [&] {
                        Resolved x;
                        x.min = value;
                        return x;
                    }).min;
    };
    CHECK(ask(Constraint::TrackWidth, 2, 17) == 17);
    CHECK(ask(Constraint::ViaDiameter, -1, 41) == 41);
    CHECK(ask(Constraint::TrackWidth, 2, 0) == 17);
    // An item without a place: the next item, or the next layer, must not answer for it.
    CHECK(cache.get(Constraint::Clearance, 0, 0, 0, [] { return Resolved{}; }).min == std::nullopt);
    auto pair = [&](int a, int b, double value) {
        return cache.get(Constraint::Clearance, a, b, -1, [&] {
                        Resolved x;
                        x.min = value;
                        return x;
                    }).min;
    };
    CHECK(pair(1, 0, 5) == 5);
    CHECK(pair(0, 1, 6) == 6);
    CHECK(pair(-1, 0, 7) == 7);
    CHECK(pair(0, -2, 8) == 8);
    CHECK(pair(1, 0, 0) == 5);
    CHECK(cache.in_map() == 5);
}

TEST_CASE("per-item margins find what one margin for all finds", "[margins][differential]") {
    std::size_t findings = 0, pairs = 0, reference_pairs = 0;
    for (std::uint32_t seed = 0; seed < 300; ++seed) {
        const Generated g = generate(seed);
        const bool propagate = seed % 2 == 1;
        const DrcResult reference = run(g, true, 1, propagate);
        const DrcResult one = run(g, false, 1, propagate);
        const DrcResult four = run(g, false, 4, propagate);
        INFO("seed " << seed << "\n" << g.dru);
        CHECK(report_of(g.board, g.rules, one) == report_of(g.board, g.rules, reference));
        CHECK(report_of(g.board, g.rules, four, true) == report_of(g.board, g.rules, one, true));
        findings += one.violations.size();
        pairs += one.pairs_tested;
        reference_pairs += reference.pairs_tested;
    }
    CHECK(findings > 12000);
    CHECK(pairs < reference_pairs);
}

TEST_CASE("a pair at the limit of a rule that only one side matches", "[margins]") {
    // Two tracks end to end, 8 mm less `under_nm` apart: the gap is along one axis, so the boxes
    // are exact. The second starts near 0, where six digits are enough for a nanometre.
    auto found = [](const std::string& dru, int under_nm, const std::string& left, const std::string& right) {
        Pcb p(false, 1);
        p.segment(-9.2, 0, -8.2, 0, 0.2, "F.Cu", left).segment(-under_nm * 1e-6, 0, 1, 0, 0.2, "F.Cu", right);
        // Small copper of the same kinds far away, so that the wide side is the smaller one.
        for (int i = 0; i < 40; ++i) p.segment(100 + i, 50, 100.1 + i, 50, 0.1, "F.Cu", "LV2");
        const Board b = read_board(p.str());
        Rules rules;
        rules.add_pattern("HV*", "HV");
        rules.add_pattern("LV*", "LV");
        rules.set_class_clearance("HV", 200000);
        rules.set_class_clearance("LV", 200000);
        rules.custom = rule_file(dru);
        DrcOptions o;
        o.threads = 1;
        const DrcResult r = run_drc(b, rules, o);
        o.uniform_margins = true;
        CHECK(run_drc(b, rules, o).violations.size() == r.violations.size());
        return static_cast<std::size_t>(std::count_if(r.violations.begin(), r.violations.end(),
                                                      [](const Violation& v) { return v.type == vt::kClearance; }));
    };
    const std::string wide = rule("A.NetClass == 'HV'", "clearance", 8), one_way = rule("A.NetClass == 'HV' && B.NetClass == 'LV'", "clearance", 8);
    for (const std::string& dru : {wide, one_way}) {
        // Reported below 8 mm less the 0.5 um epsilon, whichever comes first in the file.
        CHECK(found(dru, 501, "HV1", "LV1") == 1);
        CHECK(found(dru, 501, "LV1", "HV1") == 1);
        CHECK(found(dru, 499, "HV1", "LV1") == 0);
    }
    CHECK(found(wide, 501, "HV1", "GND") == 1);
    CHECK(found(one_way, 501, "HV1", "GND") == 0);
}

TEST_CASE("one logical pad on two nets is a short as far as the widest rule reaches", "[margins][pads]") {
    // The 5 mm are asked of holes only, but KiCad looks for the pads within the worst of all.
    auto shorts = [](double x, bool uniform) {
        std::ostringstream s;
        s << "(footprint \"L:U\" (layer \"F.Cu\") (at 0 0) (pad \"5\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net \"GND\"))"
          << " (pad \"5\" smd rect (at " << x << " 0) (size 1 1) (layers \"F.Cu\") (net \"HV1\"))"
          << " (pad \"6\" smd rect (at 0 3) (size 1 1) (layers \"F.Cu\") (net \"LV1\")) (pad \"\" smd rect (at 0 6) (size 1 1) (layers \"F.Cu\")))";
        const Board b = read_board(Pcb(false).raw(s.str()).str());
        Rules rules;
        rules.custom = rule_file(rule("", "hole_clearance", 5));
        DrcOptions o;
        o.uniform_margins = uniform;
        return run_drc(b, rules, o).violations.size();
    };
    for (bool uniform : {false, true}) {
        CHECK(shorts(5.99, uniform) == 1);
        CHECK(shorts(6.01, uniform) == 0);
    }
}

TEST_CASE("far fewer pairs on a board where one net is far from the rest", "[margins]") {
    Pcb p(false, 1);
    for (int x = 0; x < 40; ++x)
        for (int y = 0; y < 40; ++y) {
            const std::string net = x == 0 ? "HV1" : (x + y) % 2 ? "LV1" : "GND";
            p.segment(x * 0.5 + (x ? 9 : 0), y * 0.5, x * 0.5 + (x ? 9.1 : 0.1), y * 0.5, 0.1, "F.Cu", net);
        }
    Generated g;
    g.board = read_board(p.str());
    g.rules.custom = rule_file(rule("A.NetName == 'HV*' && B.NetName != 'HV*'", "clearance", 8));
    const DrcResult reference = run(g, true, 1, false), r = run(g, false, 1, false);
    CHECK(report_of(g.board, g.rules, r) == report_of(g.board, g.rules, reference));
    CHECK(r.pairs_tested * 20 < reference.pairs_tested);
}
