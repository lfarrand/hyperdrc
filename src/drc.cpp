// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/drc.hpp"

#include "areas.hpp"
#include "core_shape.hpp"
#include "creepage_board.hpp"
#include "kicad_creep.hpp"
#include "track_checks.hpp"
#include "text.hpp"
#include "hd/creepage.hpp"
#include "hd/connectivity.hpp"
#include "hd/constraints.hpp"
#include "hd/dru.hpp"
#include "hd/polyset.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <numeric>
#include <optional>
#include <queue>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace hd {

const char* kind_name(ItemKind k) {
    switch (k) {
        case ItemKind::Track: return "track";
        case ItemKind::Via: return "via";
        case ItemKind::Edge: return "edge";
        case ItemKind::Pad: return "pad";
        case ItemKind::Zone: return "zone";
        case ItemKind::Footprint: return "footprint";
        case ItemKind::MaskGraphic:
        case ItemKind::Graphic: return "graphic";
        case ItemKind::Text: return "text";
    }
    return "?";
}

namespace {

// Board values are whole nanometres: sizes closer than half of one are equal, and centre
// lines closer than that touch.
constexpr double kEps = 0.5;
constexpr const char* kNetTieLabel = "net-tie pad groups";  // Violation::rule_label of net_tie_checks
constexpr double kTouch = 1e-6;  // nm: a gap this close to 0 is touching
// KiCad's Collide gives the actual gap in whole nm, truncated ((int) sqrt(d^2) less the radii),
// and calls copper with an actual gap of 0 a short: so does any gap under 1 nm.
constexpr double kShortGap = 1.0;

// Copper and holes are tested against each other; a probe is the copper KiCad tests against
// the board outline when that isn't one of the item's copper shapes (KiCad tests a via or pad
// against the outline with its shape on its first padstack layer only).
enum class SKind : std::uint8_t { Copper, Hole, Probe, Edge };

struct Shape : CoreShape {
    SKind kind = SKind::Copper;
    ItemKind src = ItemKind::Track;
    int src_index = 0;  // index into the board vector of `src`
    int item = 0;       // identity of the source item within `src` (outline pieces share one)
    std::uint64_t layers = 0;
    int net = 0;
    bool straight = false;  // a straight track (not an arc, via or outline)
    bool edge_test = true;  // copper: tested against the outline
    bool bare_hole = false; // copper: a via's or pad's hole where it has no pad
    bool unconnected = false;  // plain text or a footprint graphic: no net at all (not even "no net")
    int rkey = 0;           // what rule conditions see of its item (an interned RuleItem)
    BBox box;
};

std::uint64_t span_mask(int from, int to) {
    std::uint64_t m = 0;
    for (int l = std::max(from, 0); l <= to && l < 64; ++l) m |= std::uint64_t{1} << l;
    return m;
}

int lowest_layer(std::uint64_t m) { return m ? std::countr_zero(m) : -1; }

// A uuid as KiCad orders items by it (KIID): 16 bytes, of which a time stamp of KiCad 5 and older
// (up to 8 hex digits) fills the last 4.
std::array<std::uint8_t, 16> kiid(std::string_view s) {
    std::array<std::uint8_t, 16> out{};
    std::size_t at = 32;  // hex digits, the last first
    for (std::size_t i = s.size(); i-- > 0 && at > 0;) {
        const char c = s[i];
        int v;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        else continue;
        --at;
        out[at / 2] = static_cast<std::uint8_t>(out[at / 2] | (at % 2 ? v : v << 4));
    }
    return out;
}

ItemRef ref_of(const Shape& s, const std::vector<int>& first_edge) {
    if (s.src == ItemKind::Edge) return {ItemKind::Edge, first_edge[static_cast<std::size_t>(s.item)]};
    return {s.src, s.src_index};
}

// Exact distance between two shapes' cores, closest points in (p, q) order.
Closest closest(const Shape& p, const Shape& q) { return closest_cores(p, q); }

auto ref_key(const ItemRef& r) { return std::make_tuple(static_cast<int>(r.kind), r.index); }

class Grid {
public:
    template <class T>
    Grid(const std::vector<T>& shapes) {
        BBox all = shapes.front().box;
        double extent = 0;
        for (const auto& s : shapes) {
            all.minx = std::min(all.minx, s.box.minx);
            all.miny = std::min(all.miny, s.box.miny);
            all.maxx = std::max(all.maxx, s.box.maxx);
            all.maxy = std::max(all.maxy, s.box.maxy);
            extent += std::max(s.box.maxx - s.box.minx, s.box.maxy - s.box.miny);
        }
        // A cell about the size of a typical shape keeps both the cell count and the shapes
        // per cell small. Cap the cell count so huge sparse boards don't blow memory.
        cell_ = std::max(extent / static_cast<double>(shapes.size()), 50000.0);
        double w = all.maxx - all.minx, h = all.maxy - all.miny;
        const double max_cells = std::max(4096.0, 4.0 * static_cast<double>(shapes.size()));
        // Grow the cell until the grid fits (doubling also handles very long, thin boards).
        while ((std::floor(w / cell_) + 1) * (std::floor(h / cell_) + 1) > max_cells) cell_ *= 2;
        ox_ = all.minx;
        oy_ = all.miny;
        nx_ = static_cast<std::size_t>(std::floor(w / cell_)) + 1;
        ny_ = static_cast<std::size_t>(std::floor(h / cell_)) + 1;

        start_.assign(nx_ * ny_ + 1, 0);
        for (const auto& s : shapes) for_cells(s.box, [&](std::size_t c) { ++start_[c + 1]; });
        for (std::size_t c = 0; c < nx_ * ny_; ++c) start_[c + 1] += start_[c];
        entries_.resize(start_.back());
        std::vector<std::size_t> fill(start_.begin(), start_.end() - 1);
        for (std::size_t i = 0; i < shapes.size(); ++i)
            for_cells(shapes[i].box, [&](std::size_t c) { entries_[fill[c]++] = static_cast<std::uint32_t>(i); });
    }

    std::size_t cells() const { return nx_ * ny_; }
    template <class F>
    void each_cell(const BBox& b, F&& f) const { for_cells(b, f); }
    std::size_t cell_of(double x, double y) const { return iy(y) * nx_ + ix(x); }
    const std::uint32_t* begin(std::size_t c) const { return entries_.data() + start_[c]; }
    const std::uint32_t* end(std::size_t c) const { return entries_.data() + start_[c + 1]; }

private:
    double cell_ = 1, ox_ = 0, oy_ = 0;
    std::size_t nx_ = 1, ny_ = 1;
    std::vector<std::size_t> start_;
    std::vector<std::uint32_t> entries_;

    std::size_t ix(double x) const {
        double v = std::floor((x - ox_) / cell_);
        return static_cast<std::size_t>(std::clamp(v, 0.0, static_cast<double>(nx_ - 1)));
    }
    std::size_t iy(double y) const {
        double v = std::floor((y - oy_) / cell_);
        return static_cast<std::size_t>(std::clamp(v, 0.0, static_cast<double>(ny_ - 1)));
    }
    template <class F>
    void for_cells(const BBox& b, F&& f) const {
        std::size_t x0 = ix(b.minx), x1 = ix(b.maxx), y0 = iy(b.miny), y1 = iy(b.maxy);
        for (std::size_t y = y0; y <= y1; ++y)
            for (std::size_t x = x0; x <= x1; ++x) f(y * nx_ + x);
    }
};

// The checker's answers to the area and courtyard functions the custom rules call: for each
// kind of item (RuleItem::area_class), a layer mask per call, bit 63 for "no particular layer".
struct AreaTable {
    std::vector<std::pair<AreaFn, std::string>> calls;
    std::vector<std::vector<std::uint64_t>> classes;
    std::map<std::vector<std::uint64_t>, int> index;

    int call(AreaFn fn, std::string_view arg) const {
        for (std::size_t i = 0; i < calls.size(); ++i)
            if (calls[i].first == fn && calls[i].second == arg) return static_cast<int>(i);
        return -1;
    }
    int intern(std::vector<std::uint64_t> masks) {
        auto [pos, added] = index.emplace(std::move(masks), static_cast<int>(classes.size()));
        if (added) classes.push_back(pos->first);
        return pos->second;
    }
};

constexpr int kAnyLayerBit = 63;

// What custom rule conditions see of the board.
class BoardWorld : public RuleWorld {
public:
    BoardWorld(const Board& b, const Rules& r) : b_(b) {
        classes_.resize(std::max<std::size_t>(b.nets.size(), 1));
        for (std::size_t n = 1; n < b.nets.size(); ++n) {
            classes_[n] = r.classes_by_priority(b.nets[n]);
            if (classes_[n].size() == 1 && classes_[n][0] == "Default") classes_[n].clear();
            names_.emplace(b.nets[n], static_cast<int>(n));
        }
    }
    std::string_view net_name(int n) const override {
        return n >= 0 && static_cast<std::size_t>(n) < b_.nets.size() ? std::string_view(b_.nets[static_cast<std::size_t>(n)]) : std::string_view();
    }
    const std::vector<std::string>& net_classes(int n) const override {
        return n >= 0 && static_cast<std::size_t>(n) < classes_.size() ? classes_[static_cast<std::size_t>(n)] : classes_[0];
    }
    bool net_exists(std::string_view name) const override { return names_.count(std::string(name)) > 0; }
    int copper_layers() const override { return static_cast<int>(b_.copper_layers.size()); }
    bool enabled_layer_matches(std::string_view pattern) const override {
        for (std::size_t i = 0; i < b_.enabled_other_layers; ++i) {
            const auto& [name, alias] = b_.other_layers[i];
            if (kicad_matches(pattern, name) || (!alias.empty() && kicad_matches(pattern, alias))) return true;
        }
        return false;
    }
    std::vector<std::string_view> layer_names(int l) const override {
        std::vector<std::string_view> out;
        if (l < 0) return out;
        if (l >= copper_layers()) {
            const auto i = static_cast<std::size_t>(l - copper_layers());
            if (i < b_.other_layers.size()) {
                const auto& [name, alias] = b_.other_layers[i];
                out.emplace_back(name);
                if (!alias.empty()) out.emplace_back(alias);
            }
            return out;
        }
        out.emplace_back(b_.copper_layers[static_cast<std::size_t>(l)]);
        if (static_cast<std::size_t>(l) < b_.copper_user_names.size() && !b_.copper_user_names[static_cast<std::size_t>(l)].empty())
            out.emplace_back(b_.copper_user_names[static_cast<std::size_t>(l)]);
        return out;
    }
    std::string_view footprint_reference(int fp) const override {
        return fp >= 0 && static_cast<std::size_t>(fp) < b_.footprints.size() ? std::string_view(b_.footprints[static_cast<std::size_t>(fp)].reference)
                                                                             : std::string_view();
    }
    std::string_view footprint_lib_id(int fp) const override {
        return fp >= 0 && static_cast<std::size_t>(fp) < b_.footprints.size() ? std::string_view(b_.footprints[static_cast<std::size_t>(fp)].lib_id)
                                                                             : std::string_view();
    }
    std::string_view footprint_sheet(int fp) const override {
        return fp >= 0 && static_cast<std::size_t>(fp) < b_.footprints.size() ? std::string_view(b_.footprints[static_cast<std::size_t>(fp)].sheet)
                                                                             : std::string_view();
    }
    std::string_view group_name(int g) const override {
        return g >= 0 && static_cast<std::size_t>(g) < b_.groups.size() ? std::string_view(b_.groups[static_cast<std::size_t>(g)].name)
                                                                       : std::string_view();
    }
    int group_parent(int g) const override {
        return g >= 0 && static_cast<std::size_t>(g) < b_.groups.size() ? b_.groups[static_cast<std::size_t>(g)].parent : -1;
    }
    std::optional<bool> area(AreaFn fn, std::string_view arg, const RuleItem& item, int layer) const override {
        if (!areas_) return std::nullopt;
        const int c = areas_->call(fn, arg);
        if (c < 0) return std::nullopt;
        if (item.area_class < 0) return false;  // an outline graphic: in no area
        const std::uint64_t m = areas_->classes[static_cast<std::size_t>(item.area_class)][static_cast<std::size_t>(c)];
        const int bit = layer < 0 || layer >= kAnyLayerBit ? kAnyLayerBit : layer;
        return (m >> bit & 1u) != 0;
    }
    std::optional<bool> area_for(AreaFn fn, std::string_view arg, const RuleItem& item, int layer,
                                 Constraint c) const override {
        if (c == Constraint::SilkClearance && silk_area_) return silk_area_(fn, arg, item, layer);
        return area(fn, arg, item, layer);
    }
    void set_areas(const AreaTable* t) { areas_ = t; }
    void set_silk_area(std::function<std::optional<bool>(AreaFn, std::string_view, const RuleItem&, int)> fn) {
        silk_area_ = std::move(fn);
    }

private:
    const Board& b_;
    const AreaTable* areas_ = nullptr;
    std::function<std::optional<bool>(AreaFn, std::string_view, const RuleItem&, int)> silk_area_;
    std::vector<std::vector<std::string>> classes_;
    std::map<std::string, int> names_;
};

// Resolved constraints for one worker thread, by (constraint, layer, item, item).
using ResolveCache = std::unordered_map<std::uint64_t, Resolved>;

// The value a distance rule requires between two shapes, and the custom rule behind it.
struct Requirement {
    double value = 0;
    int layer = -1;              // the layer it was found on (when rules depend on the layer)
    const Resolved* res = nullptr;
    bool skip = false;           // a custom rule set the severity to ignore
};

// "error" is above "warning", and "warning" is above all others.
int severity_rank(const std::string& severity) { return severity == "error" ? 2 : severity == "warning" ? 1 : 0; }

struct Checker {
    const Board& board;
    const Rules& rules;
    std::vector<Shape> shapes;
    std::vector<double> net_clearance;
    std::vector<int> partner;                          // diff pair partner net id, or -1
    std::vector<std::optional<double>> pair_gap;       // diff pair clearance override
    std::vector<int> first_edge;
    BoardWorld world;
    ConstraintResolver resolver;
    std::vector<RuleItem> rule_items;            // interned: what conditions see of an item
    std::map<std::tuple<int, bool, int, int, std::uint64_t, int, double, double, double, int, int, int, std::string, double, int, int, bool, int>, int> rule_index;
    std::vector<int> track_key, via_key, pad_key, zone_key, graphic_key, text_key, edge_key;
    Connectivity flash;                          // propagated nets; where vias and pads have copper
    std::vector<std::vector<int>> graphic_pads;  // per graphic: the pads of its net-tie footprint it meets
    std::vector<std::vector<int>> graphic_ties;  // and the nets those tie it to
    std::vector<int> castellated;                // pads whose holes tracks may cross the edge in
    const bool test_shorts = rules.severity(vt::kShorting) != "ignore";
    const bool test_clearance = rules.severity(vt::kClearance) != "ignore";
    const bool test_tracks = test_clearance || rules.severity(vt::kHoleClearance) != "ignore";
    bool hole_to_hole_tested = rules.hole_to_hole_tested();  // KiCad's hole to hole test runs at all
    bool custom[static_cast<int>(Constraint::Other) + 1] = {};

    static Connectivity timed_connectivity(const Board& b, bool propagate, bool track_links, StageTimes* times) {
        StageTimer t(times, Stage::Connectivity);
        return compute_connectivity(b, propagate, track_links);
    }

    Checker(const Board& b, const Rules& r, bool propagate, StageTimes* times = nullptr)
        : board(b), rules(r), world(b, r), resolver(r, r.custom.get(), world),
          flash(timed_connectivity(b, propagate, resolver.has_custom(Constraint::TrackAngle), times)) {
        for (int c = 0; c <= static_cast<int>(Constraint::Other); ++c) custom[c] = resolver.has_custom(static_cast<Constraint>(c));
        resolver.cache_nets(static_cast<int>(b.nets.size()));
        make_rule_items();
        net_clearance.resize(std::max<std::size_t>(b.nets.size(), 1));
        net_clearance[0] = std::max(r.clearance, r.min_clearance);
        for (std::size_t n = 1; n < b.nets.size(); ++n) net_clearance[n] = r.clearance_for(b.nets[n]);
        partner.assign(net_clearance.size(), -1);
        pair_gap.assign(net_clearance.size(), std::nullopt);
        std::map<std::string, int> ids;
        for (std::size_t n = 1; n < b.nets.size(); ++n) ids.emplace(b.nets[n], static_cast<int>(n));
        for (std::size_t n = 1; n < b.nets.size(); ++n) {
            std::string other;
            if (!diff_pair_partner(b.nets[n], other)) continue;
            auto it = ids.find(other);
            if (it == ids.end()) continue;
            partner[n] = it->second;
            pair_gap[n] = r.diff_pair_gap_for(b.nets[n]);
        }
        build_shapes();
        StageTimer t(times, Stage::AreaClasses);
        prepare_areas();
    }

    // Items that look the same to every rule condition share one key, so resolved constraints
    // are cached per kind of item, not per item. Sizes only count when a condition asks.
    bool sizes_matter = true;
    bool footprints_matter = true;
    bool groups_matter = true;
    int intern(const RuleItem& it) {
        auto key = std::make_tuple(static_cast<int>(it.type), it.connected, it.net, it.layer, it.layers, it.via_type,
                                   sizes_matter ? it.width : 0.0, sizes_matter ? it.diameter : 0.0, sizes_matter ? it.hole : 0.0,
                                   footprints_matter ? it.footprint : -1, it.pad_type, it.pad_shape,
                                   footprints_matter ? std::string(it.pad_number) : std::string(), it.local_clearance, it.area_class,
                                   it.fab_property, it.net_props, groups_matter ? it.group : -1);
        auto [pos, added] = rule_index.emplace(key, static_cast<int>(rule_items.size()));
        if (added) rule_items.push_back(it);
        return pos->second;
    }

    // The group a condition sees an item in: its own, else its footprint's (KiCad's memberOfGroup).
    int group_of(int own, int footprint) const {
        return own >= 0 || footprint < 0 ? own : board.footprints[static_cast<std::size_t>(footprint)].group;
    }

    RuleItem text_item(const Text& t) const {
        RuleItem item;
        constexpr RuleItemType types[] = {RuleItemType::Text, RuleItemType::TextBox, RuleItemType::Dimension,
                                          RuleItemType::Leader, RuleItemType::TableCell};
        item.type = types[t.kind];
        item.text = &t;
        item.width = t.width;
        item.footprint = t.footprint;
        item.group = group_of(t.group, t.footprint);
        item.layer = t.layer;
        if (t.layer < nlayers()) item.layers = layer_bit(t.layer);
        item.net_props = t.kind == Text::Box;
        item.connected = item.net_props && t.footprint < 0;
        return item;
    }

    void make_rule_items() {
        sizes_matter = false;
        footprints_matter = false;
        groups_matter = false;
        if (rules.custom)
            for (const auto& r : rules.custom->rules) {
                if (r.condition && r.condition->uses_sizes) sizes_matter = true;
                if (r.condition && r.condition->uses_footprint) footprints_matter = true;
                if (r.condition && r.condition->uses_group) groups_matter = true;
            }
        const int nl = static_cast<int>(board.copper_layers.size());
        for (const Track& t : board.tracks) {
            RuleItem it;
            it.type = t.arc ? RuleItemType::Arc : RuleItemType::Track;
            it.connected = true;
            it.net = flash.track_net[track_key.size()];
            it.layer = t.layer;
            it.layers = span_mask(t.layer, t.layer);
            it.width = t.width;
            it.group = t.group;
            track_key.push_back(intern(it));
        }
        for (const Via& v : board.vias) {
            RuleItem it;
            it.type = RuleItemType::Via;
            it.connected = true;
            it.net = flash.via_net[via_key.size()];
            it.layers = span_mask(v.layer_from, v.layer_to);
            it.via_type = static_cast<int>(v.type);
            it.diameter = v.size;
            it.hole = v.drill;
            it.group = v.group;
            via_key.push_back(intern(it));
        }
        for (const Pad& p : board.pads) {
            RuleItem it;
            it.type = RuleItemType::Pad;
            it.connected = true;
            it.net = p.net;
            it.layers = p.layers;
            if (std::popcount(p.layers) == 1) it.layer = lowest_layer(p.layers);
            it.footprint = p.footprint;
            it.pad_type = static_cast<int>(p.attr);
            it.pad_shape = static_cast<int>(p.copper.empty() ? PadShapeKind::Circle : p.copper[0].kind);
            it.pad_number = p.number;
            it.fab_property = p.fab_property;
            it.group = group_of(p.group, p.footprint);
            pad_key.push_back(intern(it));
        }
        for (std::size_t i = 0; i < board.zones.size(); ++i) {
            const Zone& z = board.zones[i];
            RuleItem it;
            it.type = RuleItemType::Zone;
            it.connected = true;
            it.net = z.net;
            it.layers = z.layers;
            if (std::popcount(z.layers) == 1) it.layer = lowest_layer(z.layers);
            it.local_clearance = z.clearance.value_or(-1.0);
            it.footprint = z.footprint;
            it.group = group_of(z.group, z.footprint);
            zone_key.push_back(intern(it));
        }
        for (std::size_t i = 0; i < board.graphics.size(); ++i) {
            const CopperGraphic& g = board.graphics[i];
            RuleItem it;
            it.type = RuleItemType::Graphic;
            it.connected = g.footprint < 0;
            it.net_props = true;
            it.net = flash.graphic_net[i];
            it.layer = g.layer;
            it.layers = span_mask(g.layer, g.layer);
            it.footprint = g.footprint;
            it.group = group_of(g.group, g.footprint);
            if (g.geom.shape == GraphicShape::Rect) it.width = g.geom.pts[1].x - g.geom.pts[0].x;
            graphic_key.push_back(intern(it));
        }
        // Different text attributes can select different rules. Give each
        // copper text its own key so the cache keeps those decisions apart.
        text_key.assign(board.texts.size(), -1);
        for (std::size_t i = 0; i < board.texts.size(); ++i) {
            const Text& t = board.texts[i];
            if (t.layer >= nl || (t.kind != Text::Plain && t.kind != Text::Box)) continue;
            text_key[i] = static_cast<int>(rule_items.size());
            rule_items.push_back(text_item(t));
        }
        // A graphic is a BOARD_CONNECTED_ITEM in KiCad 10: Net, NetName and NetClass are defined
        // (net 0) for rule conditions even where it isn't connected (the board outline, a
        // footprint's graphics), so "A.Net != B.Net" holds between a track and the edge
        // (tools/parity_fuzz.py).
        for (const EdgeSeg& e : board.edges) {
            RuleItem it;
            it.type = RuleItemType::Graphic;
            it.net_props = true;
            it.footprint = e.footprint;
            it.group = group_of(e.group, e.footprint);
            edge_key.push_back(intern(it));
        }
        (void)nl;
    }

    const Resolved& resolved(Constraint c, int ka, int kb, int layer, ResolveCache& cache) const {
        std::uint64_t key = (static_cast<std::uint64_t>(c) << 59) | (static_cast<std::uint64_t>((layer + 1) & 0x7F) << 52) |
                            (static_cast<std::uint64_t>(ka & 0x3FFFFFF) << 26) | static_cast<std::uint64_t>((kb + 1) & 0x3FFFFFF);
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
        const RuleItem& a = rule_items[static_cast<std::size_t>(ka)];
        const RuleItem* b = kb >= 0 ? &rule_items[static_cast<std::size_t>(kb)] : nullptr;
        return cache.emplace(key, resolver.resolve(c, a, b, layer)).first->second;
    }

    // What constraint c requires between shapes a and b (b null for one item), from the custom
    // rules when there are any for it and from `implicit` otherwise. With rules that depend on
    // the layer, the layer requiring the most decides. `layers` are the copper layers to look at
    // (0: the check isn't about a layer).
    template <class F>
    Requirement requirement(Constraint c, const Shape& a, const Shape* b, std::uint64_t layers, ResolveCache& cache,
                            F implicit) const {
        Requirement q;
        // A pad's (or its footprint's) clearance override beats every rule but the board
        // minimum (DRC_ENGINE::EvalRules), for copper and hole clearances; 0 is no override.
        if (c == Constraint::Clearance || c == Constraint::HoleClearance) {
            std::optional<double> oa = override_of(a), ob = b ? override_of(*b) : std::nullopt;
            double v = oa.value_or(0.0);
            if (ob && *ob > v) v = *ob;
            if (v != 0) {
                q.value = std::max(v, c == Constraint::Clearance ? rules.min_clearance : rules.hole_clearance);
                q.layer = lowest_layer(layers);
                return q;
            }
        }
        if (!custom[static_cast<int>(c)]) {
            q.value = implicit();
            q.layer = lowest_layer(layers);
            return q;
        }
        auto take = [&](int layer) {
            const Resolved& r = resolved(c, a.rkey, b ? b->rkey : -1, layer, cache);
            if (r.severity == "ignore") return;
            double v = r.min.value_or(0.0);
            if (!q.res || v > q.value) {
                q.value = v;
                q.layer = layer;
                q.res = &r;
            }
        };
        if (layers == 0) {
            take(-1);
        } else if (!resolver.layer_dependent() && !area_varies(a.rkey) && !(b && area_varies(b->rkey))) {
            take(lowest_layer(layers));
        } else {
            for (std::uint64_t m = layers; m; m &= m - 1) take(std::countr_zero(m));
        }
        q.skip = !q.res;
        return q;
    }

    // KiCad tests a pair on each layer and reports a finding for each layer whose rule it breaks.
    // HyperDRC reports the pair once. `q`, the largest requirement, can be a warning while a
    // smaller one on a different layer is an error. Of the requirements that the pair breaks
    // (`breaks`, given the value), this gives the one with the highest severity, then the
    // largest value, then the lowest layer.
    template <class F>
    Requirement most_severe(Constraint c, const char* type, const Shape& a, const Shape& b, std::uint64_t layers,
                            const Requirement& q, ResolveCache& cache, F breaks) const {
        if (!q.res || std::popcount(layers) < 2) return q;
        const std::string board_severity = rules.severity(type);
        auto rank = [&](const Resolved& r) { return severity_rank(r.severity.empty() ? board_severity : r.severity); };
        Requirement best = q;
        for (std::uint64_t m = layers; m; m &= m - 1) {
            const int layer = std::countr_zero(m);
            const Resolved& r = resolved(c, a.rkey, b.rkey, layer, cache);
            const double v = r.min.value_or(0.0);
            if (r.severity == "ignore" || !breaks(v)) continue;
            const int more = rank(r) - rank(*best.res);
            if (more > 0 || (more == 0 && v > best.value)) best = {v, layer, &r, false};
        }
        return best;
    }

    static void tag(Violation& v, const Requirement& q) {
        if (q.res && q.res->rule >= 0) {
            v.rule = q.res->rule;
            v.rule_severity = q.res->severity;
        }
    }

    // A pad's own clearance override, or its footprint's (PAD::GetClearanceOverrides).
    std::optional<double> override_of(const Shape& s) const {
        if (s.src != ItemKind::Pad) return std::nullopt;
        const Pad& p = board.pads[static_cast<std::size_t>(s.src_index)];
        if (p.clearance) return p.clearance;
        return board.footprints[static_cast<std::size_t>(p.footprint)].clearance;
    }

    // The largest clearance a pad or footprint override can require.
    double max_override() const {
        double m = 0;
        for (const Pad& p : board.pads) m = std::max(m, p.clearance.value_or(0.0));
        for (const Footprint& f : board.footprints) m = std::max(m, f.clearance.value_or(0.0));
        return m;
    }

    void add_parts(const PadCopper& c, Shape base, std::vector<Shape>& out) {
        for (const auto& part : c.parts) {
            Shape s = base;
            static_cast<CoreShape&>(s) = core_of(c, part);
            out.push_back(s);
        }
    }

    double shape_margin = 0;  // how far every shape's box is grown for the broad phase

    void build_shapes() {
        const double margin = std::max(rules.max_distance(), max_override()) / 2 + kEps;
        shape_margin = margin;
        const int nl = static_cast<int>(board.copper_layers.size());
        const std::uint64_t all_layers = span_mask(0, nl - 1);
        for (std::size_t i = 0; i < board.tracks.size(); ++i) {
            const Track& t = board.tracks[i];
            Shape s;
            s.kind = SKind::Copper;
            s.src = ItemKind::Track;
            s.src_index = static_cast<int>(i);
            s.item = static_cast<int>(i);
            s.a = t.a;
            s.b = t.b;
            s.curved = t.curved;
            s.arc = t.geom;
            s.r = t.width / 2;
            s.layers = span_mask(t.layer, t.layer);
            s.net = flash.track_net[i];
            s.straight = !t.arc;
            s.rkey = track_key[i];
            shapes.push_back(s);
        }
        for (std::size_t i = 0; i < board.vias.size(); ++i) {
            const Via& v = board.vias[i];
            Shape s;
            s.src = ItemKind::Via;
            s.src_index = static_cast<int>(i);
            s.item = static_cast<int>(i);
            s.a = s.b = v.at;
            s.circle = true;  // KiCad's via copper (and bare hole) is a SHAPE_CIRCLE
            const std::uint64_t on = span_mask(v.layer_from, v.layer_to) & all_layers;
            const std::uint64_t pad = flash.via[i];
            s.net = flash.via_net[i];
            s.rkey = via_key[i];
            s.kind = SKind::Copper;
            // KiCad tests a via against the outline with its shape on F.Cu: its pad if it has
            // one there, else its bare hole (also when it doesn't reach F.Cu).
            const bool edge_pad = pad & 1u;
            if (pad) {
                s.layers = pad;
                s.r = v.size / 2;
                s.edge_test = edge_pad;
                shapes.push_back(s);
            }
            if (on & ~pad) {  // no pad there: the bare hole is its copper
                s.layers = on & ~pad;
                s.r = v.drill / 2;
                s.bare_hole = true;
                s.edge_test = !edge_pad;
                shapes.push_back(s);
                s.bare_hole = false;
            } else if (!edge_pad) {
                s.kind = SKind::Probe;
                s.layers = on;
                s.r = v.drill / 2;
                shapes.push_back(s);
            }
            s.kind = SKind::Hole;
            s.circle = false;  // its hole a SHAPE_SEGMENT (GetEffectiveHoleShape)
            s.layers = on;
            s.r = v.drill / 2;
            shapes.push_back(s);
        }
        for (std::size_t i = 0; i < board.edges.size(); ++i) {
            const EdgeSeg& e = board.edges[i];
            if (static_cast<std::size_t>(e.item) >= first_edge.size()) first_edge.resize(static_cast<std::size_t>(e.item) + 1, -1);
            if (first_edge[static_cast<std::size_t>(e.item)] < 0) first_edge[static_cast<std::size_t>(e.item)] = static_cast<int>(i);
            Shape s;
            s.kind = SKind::Edge;
            s.src = ItemKind::Edge;
            s.src_index = static_cast<int>(i);
            s.item = e.item;
            s.a = e.a;
            s.b = e.b;
            s.curved = e.curved;
            s.arc = e.geom;
            s.layers = all_layers;
            s.rkey = edge_key[i];
            shapes.push_back(s);
        }
        for (std::size_t i = 0; i < board.pads.size(); ++i) {
            const Pad& p = board.pads[i];
            if (p.castellated) castellated.push_back(static_cast<int>(i));
            Shape base;
            base.src = ItemKind::Pad;
            base.src_index = static_cast<int>(i);
            base.item = static_cast<int>(i);
            base.net = p.net;
            base.rkey = pad_key[i];
            const std::uint64_t on = p.layers & all_layers;
            const std::uint64_t cu = flash.pad[i];
            // Copper by variant: each distinct shape where it has copper (-1: the bare hole of a
            // plated pad where it has no pad).
            std::map<int, std::uint64_t> variants;
            for (std::uint64_t m = on; m; m &= m - 1) {
                int l = std::countr_zero(m);
                if (cu >> l & 1u) {
                    int v = p.layer_shape.empty() || static_cast<std::size_t>(l) >= p.layer_shape.size() ? 0 : p.layer_shape[static_cast<std::size_t>(l)];
                    variants[v] |= std::uint64_t{1} << l;
                } else if (p.attr == PadAttr::PTH) {
                    variants[-1] |= std::uint64_t{1} << l;
                }
            }
            // KiCad tests a pad against the outline with its shape on F.Cu (the bare hole for a
            // plated pad without a pad there), except connector and castellated pads.
            int edge_variant = -2;
            if (on && p.attr != PadAttr::Connector && !p.castellated) {
                if (p.attr == PadAttr::PTH && !(cu & 1u)) edge_variant = -1;
                else edge_variant = p.layer_shape.empty() ? 0 : p.layer_shape[0];
            }
            auto hole_core = [&](Shape& s) {
                s.a = p.hole.a;
                s.b = p.hole.b;
                s.curved = false;
                s.poly = nullptr;
                s.r = p.hole.radius;
            };
            for (const auto& [v, mask] : variants) {
                Shape s = base;
                s.kind = SKind::Copper;
                s.layers = mask;
                s.edge_test = v == edge_variant;
                if (v < 0) {
                    s.bare_hole = true;
                    hole_core(s);
                    shapes.push_back(s);
                } else {
                    add_parts(p.copper[static_cast<std::size_t>(v)], s, shapes);
                }
            }
            if (edge_variant != -2 && !variants.count(edge_variant)) {
                Shape s = base;
                s.kind = SKind::Probe;
                s.layers = on;
                if (edge_variant < 0) {
                    hole_core(s);
                    shapes.push_back(s);
                } else {
                    add_parts(p.copper[static_cast<std::size_t>(edge_variant)], s, shapes);
                }
            }
            // The drill goes through the board, whatever copper layers the pad names.
            if (p.has_hole()) {
                Shape s = base;
                s.kind = SKind::Hole;
                s.layers = all_layers;
                hole_core(s);
                shapes.push_back(s);
            }
            // KiCad counts a non-plated slot as board outline (it is milled). To a rule it is
            // still the pad.
            if (p.attr == PadAttr::NPTH && p.has_hole() && p.drill.x != p.drill.y) {
                Shape s = base;
                s.kind = SKind::Edge;
                s.layers = all_layers;
                hole_core(s);
                shapes.push_back(s);
            }
        }
        // Last: a track's shape has the track's index (cores_on, keepout_checks).
        for (std::size_t i = 0; i < board.graphics.size(); ++i) {
            const CopperGraphic& g = board.graphics[i];
            Shape s;
            s.src = ItemKind::Graphic;
            s.src_index = static_cast<int>(i);
            s.item = static_cast<int>(i);
            s.layers = span_mask(g.layer, g.layer);
            s.net = flash.graphic_net[i];
            s.unconnected = g.footprint >= 0;
            s.rkey = graphic_key[i];
            add_parts(g.copper, s, shapes);
        }
        for (std::size_t i = 0; i < board.texts.size(); ++i) {
            const Text& t = board.texts[i];
            if (t.layer >= nl || t.strokes.empty()) continue;
            Shape s;
            s.src = ItemKind::Text;
            s.src_index = s.item = static_cast<int>(i);
            s.layers = layer_bit(t.layer);
            s.unconnected = t.kind != Text::Box || t.footprint >= 0;
            s.rkey = text_key[i];
            for (const auto& stroke : t.strokes) {
                s.a = stroke.a;
                s.b = stroke.b;
                s.r = stroke.radius;
                shapes.push_back(s);
            }
        }
        for (auto& s : shapes) s.box = core_box(s, margin);
        find_ties();
    }

    // f(core) for each part of pad p on layer l as KiCad's GetEffectiveShape gives it: a plated
    // pad's hole where it has no copper; any other pad's shape, on its layers or not.
    template <class F>
    void pad_cores(int p, int l, F f) const {
        const Pad& pad = board.pads[static_cast<std::size_t>(p)];
        if (pad.attr == PadAttr::PTH && !(flash.pad[static_cast<std::size_t>(p)] & layer_bit(l))) {
            CoreShape hole;
            hole.a = pad.hole.a;
            hole.b = pad.hole.b;
            hole.r = pad.hole.radius;
            f(hole);
            return;
        }
        const PadCopper& c = pad.copper_on(l);
        for (const auto& part : c.parts) f(core_of(c, part));
    }

    // A net-tie footprint's graphics: the pads each one meets, and the nets they tie it to
    // (FOOTPRINT::BuildNetTieCache): those of a tie pad and of the others in its group.
    void find_ties() {
        graphic_pads.assign(board.graphics.size(), {});
        graphic_ties.assign(board.graphics.size(), {});
        for (std::size_t i = 0; i < board.graphics.size(); ++i) {
            const CopperGraphic& g = board.graphics[i];
            if (g.footprint < 0) continue;
            const Footprint& f = board.footprints[static_cast<std::size_t>(g.footprint)];
            if (!f.is_net_tie()) continue;
            for (int p = f.first_pad; p < f.first_pad + f.pad_count; ++p) {
                bool meets = false;
                pad_cores(p, g.layer, [&](const CoreShape& core) {
                    Shape a;
                    static_cast<CoreShape&>(a) = core;
                    for (const auto& part : g.copper.parts) {
                        Shape b;
                        static_cast<CoreShape&>(b) = core_of(g.copper, part);
                        const auto ring = kicad_ring_gap(a, b, 0);
                        meets = meets || (ring ? ring->gap < 0 : collides(closest(a, b).dist - a.r - b.r, 0, a, b));
                    }
                });
                if (!meets) continue;
                graphic_pads[i].push_back(p);
                const int group = f.net_tie_group(board.pads[static_cast<std::size_t>(p)].number);
                if (group < 0) continue;
                std::vector<int> nets;
                for (int q = f.first_pad; q < f.first_pad + f.pad_count; ++q)
                    if (f.net_tie_group(board.pads[static_cast<std::size_t>(q)].number) == group)
                        nets.push_back(board.pads[static_cast<std::size_t>(q)].net);
                if (nets.size() > 1) graphic_ties[i].insert(graphic_ties[i].end(), nets.begin(), nets.end());
            }
        }
    }

    // Whether p is inside a graphic's closed centre line (a ring, an unfilled rectangle or polygon).
    static bool encloses(const CopperGraphic& g, Vec p) {
        const auto& pts = g.geom.pts;
        switch (g.geom.shape) {
            case GraphicShape::Circle: return length(p - pts[0]) < length(pts[1] - pts[0]);
            case GraphicShape::Rect: return Polygon({{pts[0], {pts[1].x, pts[0].y}, pts[1], {pts[0].x, pts[1].y}}}).contains(p);
            case GraphicShape::Poly: return pts.size() > 2 && Polygon({pts}).contains(p);
            default: return false;
        }
    }

    // The graphics of one footprint have consecutive board indices.
    // Build a corrected polygon once per line and reuse it for each pair.
    struct TieOutlines {
        std::size_t first;
        std::vector<Polygon> polygons;
        const Polygon& operator[](std::size_t g) const { return polygons[g - first]; }
    };

    // The largest correction for a round end is the one for eight
    // segments. Test a box outside this correction against the convex
    // polygon. All four corners must be inside to omit the drawing.
    static bool enclosed_drawing(const GraphicGeom& geom, const Polygon& container) {
        if (container.empty() || (geom.shape != GraphicShape::Rect && geom.shape != GraphicShape::Circle)) return false;
        const Vec a = geom.pts[0], b = geom.pts[1];
        const bool circle = geom.shape == GraphicShape::Circle;
        const double radius = geom.width / 2 + (circle ? length(b - a) : geom.corner_radius);
        const BBox box = segment_box(a, circle ? a : b, std::ceil(1.1 * radius) + 4);
        return container.contains({box.minx, box.miny}) && container.contains({box.minx, box.maxy}) &&
               container.contains({box.maxx, box.miny}) && container.contains({box.maxx, box.maxy});
    }

    // FOOTPRINT::CheckNetTies: in a net-tie footprint, pads that one piece of the footprint's
    // copper graphics joins must all be in one group. KiCad looks on the front, the first inner
    // and the back layer, whatever the pads' nets and layers are. Returns the number of
    // footprints that need a polygon union or hole removal to decide the groups.
    // KiCad names the graphic at the point of the outline nearest to the middle of the two pads,
    // and only the pads where its polygon misses the graphic there (inside an arc's curve).
    std::size_t net_tie_checks(std::vector<Violation>& out) const {
        std::size_t unchecked = 0;
        const int back = static_cast<int>(board.copper_layers.size()) - 1;
        std::size_t next = 0;  // the footprints' graphics are in the footprints' order
        for (std::size_t fi = 0; fi < board.footprints.size(); ++fi) {
            const Footprint& f = board.footprints[fi];
            std::vector<std::size_t> own;
            for (; next < board.graphics.size() && board.graphics[next].footprint <= static_cast<int>(fi); ++next)
                if (board.graphics[next].footprint == static_cast<int>(fi)) own.push_back(next);
            if (f.pad_count < 2 || !f.is_net_tie()) continue;
            // If every pad belongs to the same declared group, no
            // outline can join incompatible pads (TinyTapeout jumpers).
            const auto group_of = [&](int p) {
                return f.net_tie_group(board.pads[static_cast<std::size_t>(p)].number);
            };
            const int first_group = group_of(f.first_pad);
            bool one_group = first_group >= 0;
            for (int p = f.first_pad + 1; one_group && p < f.first_pad + f.pad_count; ++p)
                one_group = group_of(p) == first_group;
            if (one_group) continue;
            bool unsure = false;
            TieOutlines outlines{own.empty() ? 0 : own.front(), std::vector<Polygon>(own.size())};
            for (int layer : std::set<int>{0, std::min(1, back), back}) {
                std::vector<std::size_t> drawings;
                for (std::size_t g : own) {
                    if (board.graphics[g].layer != layer) continue;
                    const auto& geom = board.graphics[g].geom;
                    auto& outline = outlines.polygons[g - outlines.first];
                    if (geom.shape == GraphicShape::Line) {
                        outline = line_outline(geom, rules.max_error);
                        if (outline.empty()) {
                            unsure = true;
                            continue;
                        }
                    } else if (geom.shape == GraphicShape::Rect && geom.filled && geom.width == 0 && geom.corner_radius == 0) {
                        // A filled rectangle with no stroke needs no expansion.
                        const auto box = segment_box(geom.pts[0], geom.pts[1], 0);
                        if (box.minx == box.maxx || box.miny == box.maxy) {
                            unsure = true;
                            continue;
                        }
                        outline = Polygon({{{box.minx, box.miny}, {box.minx, box.maxy}, {box.maxx, box.maxy}, {box.maxx, box.miny}}});
                    }
                    drawings.push_back(g);
                }
                // A completely enclosed drawing cannot add a connection.
                // Keep it in own for the final hit test. A general union
                // with an unsupported shape cannot certify a clean board.
                std::vector<std::vector<std::size_t>> pieces;
                for (std::size_t g : drawings) {
                    if (drawings.size() > 1 && outlines[g].empty()) {
                        if (std::any_of(drawings.begin(), drawings.end(), [&](std::size_t other) {
                                return enclosed_drawing(board.graphics[g].geom, outlines[other]);
                            })) continue;
                        unsure = true;
                    }
                    std::vector<std::size_t> piece{g};
                    std::erase_if(pieces, [&](const std::vector<std::size_t>& other) {
                        const bool meets = std::any_of(other.begin(), other.end(), [&](std::size_t o) { return graphics_meet(g, o, outlines); });
                        if (meets) piece.insert(piece.end(), other.begin(), other.end());
                        return meets;
                    });
                    std::sort(piece.begin(), piece.end());  // file order
                    pieces.push_back(std::move(piece));
                }
                // ZONE::TransformShapeToPolygon appends the fill at zero clearance.
                // A single fill with the same boundary as the zone needs no union.
                const ZoneFill* fill = nullptr;
                int zone = -1;
                bool combined = false;
                for (std::size_t i = 0; i < board.zones.size(); ++i) {
                    const Zone& z = board.zones[i];
                    if (z.footprint != static_cast<int>(fi) || z.rule_area || !(z.layers & layer_bit(layer))) continue;
                    for (const auto& part : z.fills) {
                        if (part.layer != layer) continue;
                        combined = combined || fill || !pieces.empty();
                        fill = &part;
                        zone = static_cast<int>(i);
                    }
                }
                if (fill) {
                    const Zone& z = board.zones[static_cast<std::size_t>(zone)];
                    // The saved copper can prove a connection, but KiCad
                    // inflates legacy fills and can join additional pads.
                    if (z.thick_outline) unsure = true;
                    if (combined || !same_zone_boundary(z, fill->poly))
                        unsure = true;
                    else
                        net_tie_zone(f, layer, zone, fill->poly, own, unsure, out);
                    continue;
                }
                for (const auto& piece : pieces) net_tie_piece(f, layer, piece, own, outlines, unsure, out);
            }
            unchecked += unsure;
        }
        return unchecked;
    }

    // When the outline and the fill coincide, ZONE::HitTest succeeds at
    // every point on the boundary. A fractured hole repeats a vertex.
    static bool same_zone_boundary(const Zone& z, const Polygon& poly) {
        if (z.outline.size() != 1 || poly.rings().size() != 1) return false;
        const auto& ring = poly.rings()[0];
        const auto& outline = z.outline[0];
        if (ring.size() != outline.size() || ring.size() < 3) return false;
        const auto same = [](Vec a, Vec b) { return a.x == b.x && a.y == b.y; };
        const auto start = std::find_if(outline.begin(), outline.end(), [&](Vec v) { return same(v, ring[0]); });
        if (start == outline.end()) return false;
        const auto offset = static_cast<std::size_t>(start - outline.begin());
        std::set<std::pair<double, double>> seen;
        bool forward = true, reverse = true;
        for (std::size_t i = 0; i < ring.size(); ++i) {
            const Vec v = ring[i];
            if (!seen.emplace(v.x, v.y).second) return false;
            forward = forward && same(v, outline[(offset + i) % ring.size()]);
            reverse = reverse && same(v, outline[(offset + ring.size() - i) % ring.size()]);
        }
        return forward || reverse;
    }

    void net_tie_zone(const Footprint& f, int layer, int zone, const Polygon& poly, const std::vector<std::size_t>& graphics,
                      bool& unsure, std::vector<Violation>& out) const {
        CoreShape fill;
        fill.poly = &poly;
        int first = -1, group = -1;
        for (int p = f.first_pad; p < f.first_pad + f.pad_count; ++p) {
            bool joined = false;
            pad_cores(p, layer, [&](const CoreShape& core) {
                const double gap = closest_cores(core, fill).dist - core.r;
                joined = joined || gap < -kTouch || (gap <= kTouch && !adds_radius(core));
            });
            if (!joined) continue;
            const Pad& pad = board.pads[static_cast<std::size_t>(p)];
            const int own = f.net_tie_group(pad.number);
            if (first < 0) {
                first = p;
                group = own;
            } else if (own < 0 || own != group) {
                const Vec mid = (board.pads[static_cast<std::size_t>(first)].at + pad.at) * 0.5;
                Violation v;
                v.type = vt::kShorting;
                v.layer = layer;
                v.rule_label = kNetTieLabel;
                const auto points = outline_witnesses(poly.rings()[0], mid);
                const auto witness = select_witness(graphics, points, {ItemKind::Zone, zone});
                if (!witness) {
                    unsure = true;
                    continue;
                }
                v.pos = points.front();
                v.items = {{ItemKind::Pad, first}, *witness};
                out.push_back(std::move(v));
            }
        }
    }

    bool graphics_meet(std::size_t x, std::size_t y, const TieOutlines& outlines) const {
        if (!outlines[x].empty() && !outlines[y].empty()) return convex_outlines_meet(outlines[x], outlines[y]);
        const PadCopper& a = board.graphics[x].copper;
        const PadCopper& b = board.graphics[y].copper;
        for (const auto& p : a.parts)
            for (const auto& q : b.parts) {
                const CoreShape s = core_of(a, p), t = core_of(b, q);
                if (closest_cores(s, t).dist - s.r - t.r <= kTouch) return true;
            }
        return std::any_of(b.parts.begin(), b.parts.end(), [&](const PadPart& q) { return encloses(board.graphics[x], q.a); }) ||
               std::any_of(a.parts.begin(), a.parts.end(), [&](const PadPart& q) { return encloses(board.graphics[y], q.a); });
    }

    // The gap between graphic g and point p.
    double graphic_gap(std::size_t g, Vec p) const {
        const PadCopper& c = board.graphics[g].copper;
        CoreShape at;
        at.a = at.b = p;
        double best = kNoLimit;
        for (const auto& part : c.parts) {
            const CoreShape s = core_of(c, part);
            best = std::min(best, closest_cores(at, s).dist - s.r);
        }
        return best;
    }

    // FOOTPRINT::CheckNetTies tries the drawings before the zones.
    // HitTest uses the position only, even for a drawing on another layer.
    ItemRef net_tie_witness(const std::vector<std::size_t>& own, Vec pos, ItemRef fallback) const {
        auto ip = [](Vec p) { return kicad_int::P{std::llround(p.x), std::llround(p.y)}; };
        for (std::size_t g : own) {
            const auto& geom = board.graphics[g].geom;
            if (geom.shape == GraphicShape::Line) {
                // EDA_SHAPE::hitTest and TestSegmentHit with 1 nm accuracy.
                const double limit = std::trunc(geom.width / 2) + 2;
                const Vec a = geom.pts[0], b = geom.pts[1];
                // As in kicad_tie, keep products within signed 64-bit range.
                const auto safe = [](Vec v) { return std::abs(v.x) <= 1e9 && std::abs(v.y) <= 1e9; };
                if (safe(a) && safe(b) && safe(pos)) {
                    const auto sq = kicad_int::squared_distance(ip(a), ip(b), ip(pos));
                    if (static_cast<double>(sq) >= limit * limit) continue;
                } else if (closest_point_segment(pos, a, b).dist >= limit) {
                    continue;
                }
            } else if (graphic_gap(g, pos) > 1) {
                continue;
            }
            return {ItemKind::Graphic, static_cast<int>(g)};
        }
        return fallback;
    }

    // When the order of equally close edges is unknown, the finding
    // is certain only if each point selects the same item.
    std::optional<ItemRef> select_witness(const std::vector<std::size_t>& graphics, const std::vector<Vec>& points, ItemRef fallback) const {
        std::optional<ItemRef> selected;
        for (Vec pos : points) {
            const auto item = net_tie_witness(graphics, pos, fallback);
            if (selected && (item.kind != selected->kind || item.index != selected->index)) return std::nullopt;
            selected = item;
        }
        return selected;
    }

    // A polygon inside another convex polygon does not change the boundary.
    // Keep the first copy of coincident strokes. All drawings still take
    // part in the final hit test, including the enclosed ones.
    static std::vector<std::size_t> outer_graphics(const std::vector<std::size_t>& piece, const TieOutlines& outlines) {
        std::vector<std::size_t> outer;
        for (auto g : piece) {
            const auto& line = outlines[g];
            const auto inside = [&](std::size_t other) {
                if (g == other) return false;
                const auto& container = outlines[other];
                const auto covered = [](const Polygon& a, const Polygon& b) {
                    const auto& ring = a.rings()[0];
                    return std::all_of(ring.begin(), ring.end(), [&](Vec v) { return b.contains(v); });
                };
                return covered(line, container) && (other < g || !covered(container, line));
            };
            if (!std::any_of(piece.begin(), piece.end(), inside)) outer.push_back(g);
            if (outer.size() > 2) break;
        }
        return outer;
    }

    void net_tie_piece(const Footprint& f, int layer, const std::vector<std::size_t>& piece, const std::vector<std::size_t>& graphics,
                       const TieOutlines& outlines, bool& unsure, std::vector<Violation>& out) const {
        BBox box = board.graphics[piece[0]].copper.box;
        for (std::size_t g : piece) {
            const BBox& b = board.graphics[g].copper.box;
            box = {std::min(box.minx, b.minx), std::min(box.miny, b.miny), std::max(box.maxx, b.maxx), std::max(box.maxy, b.maxy)};
        }
        const bool all_convex = std::all_of(piece.begin(), piece.end(), [&](std::size_t g) { return !outlines[g].empty(); });
        auto boundary = piece;
        std::erase_if(boundary, [&](std::size_t g) { return outlines[g].empty(); });
        if (boundary.size() > 2) boundary = outer_graphics(boundary, outlines);
        int first = -1, group = -1;
        for (int p = f.first_pad; p < f.first_pad + f.pad_count; ++p) {
            bool joined = false, surrounded = false;
            pad_cores(p, layer, [&](const CoreShape& core) {
                Shape a;
                static_cast<CoreShape&>(a) = core;
                const Vec at = core.a;  // a polygon's first point
                for (std::size_t g : piece) {
                    const CopperGraphic& graphic = board.graphics[g];
                    if (!outlines[g].empty()) {
                        // FOOTPRINT::CheckNetTies tests pads against the same
                        // corrected polygons that determine the pieces.
                        if (!core_box(core, 0).overlaps(outlines[g].box())) continue;
                        CoreShape stroke;
                        stroke.poly = &outlines[g];
                        const double gap = closest_cores(core, stroke).dist - core.r;
                        joined = joined || gap < -kTouch || (gap <= kTouch && !adds_radius(core));
                        continue;
                    }
                    joined = joined || encloses(graphic, at);
                    for (const auto& part : graphic.copper.parts) {
                        Shape b;
                        static_cast<CoreShape&>(b) = core_of(graphic.copper, part);
                        // The outline is a polygon: it adds no radius of its own.
                        const double gap = closest(a, b).dist - a.r - b.r;
                        joined = joined || gap < -kTouch || (gap <= kTouch && !adds_radius(a));
                    }
                }
                surrounded = surrounded || (at.x > box.minx && at.x < box.maxx && at.y > box.miny && at.y < box.maxy);
            });
            const Pad& pad = board.pads[static_cast<std::size_t>(p)];
            const int own = f.net_tie_group(pad.number);
            if (!joined) {
                unsure = unsure || (surrounded && piece.size() > 1);
                continue;
            }
            if (first < 0) {
                first = p;
                group = own;
                continue;
            }
            if (own >= 0 && own == group) continue;
            const Vec middle = (board.pads[static_cast<std::size_t>(first)].at + pad.at) * 0.5;
            std::size_t named = piece[0];
            double least = kNoLimit;
            for (std::size_t g : piece)
                if (const double gap = graphic_gap(g, middle); gap < least - 1) {
                    least = gap;
                    named = g;
                }
            const CopperGraphic& graphic = board.graphics[named];
            const bool in_curve = graphic.geom.shape == GraphicShape::Arc && graphic.copper.parts[0].curved &&
                                  length(middle - graphic.copper.parts[0].geom.c) <= graphic.copper.parts[0].geom.r - graphic.copper.parts[0].radius;
            Violation v;
            v.type = vt::kShorting;
            v.layer = layer;
            v.pos = middle;
            v.rule_label = kNetTieLabel;
            ItemRef witness = in_curve ? ItemRef{ItemKind::Pad, p} : ItemRef{ItemKind::Graphic, static_cast<int>(named)};
            // An unsupported drawing keeps the check incomplete. If it
            // lies beyond the nearest exposed edge of two joined strokes,
            // it cannot change the point that identifies the short.
            if (all_convex || (boundary.size() == 2 && convex_outlines_meet(outlines[boundary[0]], outlines[boundary[1]]))) {
                std::vector<Vec> points;
                if (boundary.size() == 1) {
                    points = outline_witnesses(outlines[boundary.front()].rings()[0], middle);
                } else if (boundary.size() == 2) {
                    const auto x = boundary[0], y = boundary[1];
                    points = union_witnesses(board.graphics[x].geom, board.graphics[y].geom, middle, outlines[x], outlines[y]);
                }
                if (!all_convex && !points.empty()) {
                    const double reach = length(points.front() - middle) + rules.max_error + 4;
                    const BBox near = segment_box(middle, middle, reach);
                    for (auto g : piece)
                        if (outlines[g].empty() && near.overlaps(board.graphics[g].copper.box)) points.clear();
                }
                const auto chosen = select_witness(graphics, points, {ItemKind::Pad, p});
                if (!chosen) {
                    unsure = true;
                    continue;
                }
                v.pos = points.front();
                witness = *chosen;
            }
            v.items = {{ItemKind::Pad, first}, witness};
            out.push_back(std::move(v));
        }
    }

    // Whether a footprint's graphic is a net tie to the net: KiCad asks no clearance of it then
    // (DRC_ENGINE::EvalRules).
    bool tied(const Shape& graphic, int net) const {
        const auto& nets = graphic_ties[static_cast<std::size_t>(graphic.src_index)];
        return std::find(nets.begin(), nets.end(), net) != nets.end();
    }

    // KiCad's testItemAgainstZone passes over a net-tie footprint's graphic that meets a pad of
    // the zone's net, or one in that pad's group, on the zone's layer.
    bool tied_to_zone(const Shape& graphic, int net) const {
        const CopperGraphic& g = board.graphics[static_cast<std::size_t>(graphic.src_index)];
        if (net == 0) return false;
        for (int p : graphic_pads[static_cast<std::size_t>(graphic.src_index)]) {
            const Pad& pad = board.pads[static_cast<std::size_t>(p)];
            if (!pad.on_layer(g.layer)) continue;
            if (pad.net == net) return true;
            const Footprint& f = board.footprints[static_cast<std::size_t>(g.footprint)];
            const int group = f.net_tie_group(pad.number);
            if (group < 0) continue;
            for (int q = f.first_pad; q < f.first_pad + f.pad_count; ++q) {
                const Pad& other = board.pads[static_cast<std::size_t>(q)];
                if (other.net == net && f.net_tie_group(other.number) == group) return true;
            }
        }
        return false;
    }

    double copper_clearance(int na, int nb) const {
        auto ua = static_cast<std::size_t>(na), ub = static_cast<std::size_t>(nb);
        // Within a diff pair, a class's smaller pair gap replaces the clearance.
        std::optional<double> g;
        if (partner[ua] == nb && pair_gap[ua]) g = pair_gap[ua];
        if (partner[ub] == na && pair_gap[ub]) g = std::max(g.value_or(0.0), *pair_gap[ub]);
        if (g) return *g;
        return std::max(net_clearance[ua], net_clearance[ub]);
    }

    // The implicit clearance between two shapes: only a connected item has a net class.
    double pair_clearance(const Shape& a, const Shape& b) const {
        if (a.unconnected) return net_clearance[static_cast<std::size_t>(b.net)];
        if (b.unconnected) return net_clearance[static_cast<std::size_t>(a.net)];
        return copper_clearance(a.net, b.net);
    }

    const std::string& uuid_of(const Shape& s) const {
        const std::size_t i = static_cast<std::size_t>(s.src_index);
        switch (s.src) {
            case ItemKind::Track: return board.tracks[i].uuid;
            case ItemKind::Via: return board.vias[i].uuid;
            case ItemKind::Pad: return board.pads[i].uuid;
            case ItemKind::Zone: return board.zones[i].uuid;
            case ItemKind::Footprint: return board.footprints[i].uuid;
            case ItemKind::Text: return board.texts[i].uuid;
            case ItemKind::Graphic: return board.graphic(i).uuid;
            case ItemKind::MaskGraphic: return board.mask_graphics[i].uuid;
            case ItemKind::Edge: break;
        }
        return board.edges[i].uuid;
    }

    const Pad* pad_of(const Shape& s) const {
        return s.src == ItemKind::Pad ? &board.pads[static_cast<std::size_t>(s.src_index)] : nullptr;
    }

    // KiCad's Collide (libs/kimath shape_collisions.cpp, 10.0.8) reports two shapes when the
    // distance D between them is 0 or below a threshold T. Segments (tracks, oval pads,
    // holes) and circles (vias, round pads) add their radius to T and measure D from their
    // centre line or centre; rectangles, polygons, zone fills and arcs measure D from their
    // outline (an arc against a circle too: SHAPE_ARC::NearestPoints). So copper exactly
    // touching another shape at a required distance of 0 collides only when neither side adds
    // a radius to T; below the required distance anything collides
    // (tools/parity_fuzz.py found the difference; tests/kicad/touching pins it).
    static bool adds_radius(const CoreShape& s) { return s.r > 0 && !s.curved && !s.poly; }
    static bool is_point(const Shape& s) { return !s.curved && !s.poly && s.a.x == s.b.x && s.a.y == s.b.y; }
    static bool touching_collides(const Shape& a, const Shape& b) {
        if (!adds_radius(a) && !adds_radius(b)) return true;
        return (a.curved && is_point(b)) || (b.curved && is_point(a));
    }
    // Whether a gap (core distance minus the radii) collides against a limit (the required
    // distance less the epsilon, never below 0), as KiCad's Collide decides it.
    static bool collides(double gap, double lim, const Shape& a, const Shape& b) {
        // At a tie within a nanometre, KiCad's integer arithmetic decides (kicad_int.hpp).
        if (const auto d = tie(a, b, gap, lim)) return kicad_int::collides(*d, std::llround(lim), kicad_half(a.r), kicad_half(b.r));
        if (std::abs(gap) <= kTouch) return lim > 0 || touching_collides(a, b);
        return gap < lim;
    }
    // KiCad's squared distance near a tie, for copper and holes (not the outline).
    static std::optional<std::int64_t> tie(const Shape& a, const Shape& b, double gap, double at) {
        auto ours = [](const Shape& s) { return s.kind == SKind::Copper || s.kind == SKind::Hole; };
        if (!ours(a) || !ours(b)) return std::nullopt;
        return kicad_tie(a, b, gap, at);
    }
    // KiCad's actual distance is 0: a short where the nets differ.
    static bool shorts(double gap, const Shape& a, const Shape& b) {
        if (const auto d = tie(a, b, gap, 0)) return kicad_int::touching(*d, kicad_half(a.r), kicad_half(b.r));
        return gap < kShortGap;
    }
    // Connected, as KiCad's connectivity decides it: Collide with no clearance, so overlapping,
    // not merely touching.
    static bool overlapping(double gap, const Shape& a, const Shape& b) {
        if (const auto d = tie(a, b, gap, 0)) return kicad_int::collides(*d, 0, kicad_half(a.r), kicad_half(b.r));
        return gap < 0;
    }

    // Pads of one footprint with the same number are one logical pad (PAD::SameLogicalPadAs).
    static bool same_logical_pad(const Pad& x, const Pad& y) {
        return x.footprint == y.footprint && !x.number.empty() && x.number == y.number;
    }

    // KiCad's DRC_ENGINE::IsNetTieExclusion: a collision at `pos` with an item of a net-tie
    // footprint is allowed where a tie pad of `net` covers it.
    bool net_tie_exempt(int net, std::uint64_t layers, Vec pos, const Shape& colliding) const {
        int parent = -1;
        if (const Pad* cp = pad_of(colliding)) parent = cp->footprint;
        else if (colliding.src == ItemKind::Graphic) parent = board.graphics[static_cast<std::size_t>(colliding.src_index)].footprint;
        else if (colliding.src == ItemKind::Text) parent = board.texts[static_cast<std::size_t>(colliding.src_index)].footprint;
        if (parent < 0) return false;
        const Footprint& f = board.footprints[static_cast<std::size_t>(parent)];
        if (!f.is_net_tie()) return false;
        for (int i = f.first_pad; i < f.first_pad + f.pad_count; ++i) {
            const Pad& p = board.pads[static_cast<std::size_t>(i)];
            if (p.net != net || f.net_tie_group(p.number) < 0) continue;
            for (std::uint64_t m = layers & p.layers; m; m &= m - 1) {
                const PadCopper& c = p.copper_on(std::countr_zero(m));
                CoreShape pt;
                pt.a = pt.b = pos;
                for (const auto& part : c.parts) {
                    CoreShape cs = core_of(c, part);
                    if (closest_cores(pt, cs).dist - cs.r <= rules.epsilon) return true;
                }
            }
        }
        return false;
    }

    // Narrow phase for one pair; appends at most one violation. Follows KiCad's DRC
    // (drc_test_provider_copper_clearance.cpp): distance rules are relaxed by the DRC epsilon;
    // tracks and vias never conflict with items of their own net (no net included), pads only
    // with pads of the same real net; touching copper is a short (two pads: when both have a
    // net), or for two straight tracks whose centre lines meet a crossing, else a clearance
    // violation. A footprint's graphic has no net, so it conflicts with every item that has one
    // (its own footprint's pads too), but not with another without: neither's net is known.
    void test(const Shape& p, const Shape& q, std::vector<Violation>& out, ResolveCache& cache) const {
        const Shape* a = &p;
        const Shape* b = &q;
        if (a->kind > b->kind) std::swap(a, b);
        if (a->src == b->src && a->item == b->item) return;  // same source item
        std::uint64_t common = a->layers & b->layers;
        const bool pad_holes = a->kind == SKind::Hole && b->kind == SKind::Hole && (a->src == ItemKind::Pad || b->src == ItemKind::Pad);
        if (!common && !pad_holes) return;  // a pad's hole goes through every layer
        auto limit = [&](double required) { return std::max(0.0, required - rules.epsilon); };
        const Pad* pa = pad_of(*a);
        const Pad* pb = pad_of(*b);
        // Graphics: `lone`, a footprint's, without a net; `other`, what it is tested against.
        const Shape* text = a->src == ItemKind::Text ? a : b->src == ItemKind::Text ? b : nullptr;
        const bool graphics = text || a->src == ItemKind::Graphic || b->src == ItemKind::Graphic;
        // KiCad visits text from tracks, pads and graphics. It never initiates
        // a pair from text. Pads skip text boxes, as does a later-UUID graphic.
        const bool text_pad = text && (pa || pb);
        if (text) {
            const Shape* peer = text == a ? b : a;
            if (peer->src == ItemKind::Text) return;
            if (board.texts[static_cast<std::size_t>(text->src_index)].kind == Text::Box) {
                if (text_pad && peer->kind == SKind::Copper) return;
                if (peer->src == ItemKind::Graphic && kiid(uuid_of(*peer)) > kiid(uuid_of(*text))) return;
            }
        }
        const Shape* lone = a->unconnected ? a : b->unconnected ? b : nullptr;
        const Shape* other = lone == a ? b : a;
        const char* type = nullptr;
        bool exempt = false;
        Requirement req;
        Closest c;
        double gap = 0;
        // `within`: the distance that the gap is then compared with (KiCad's way with rings needs it).
        auto measure = [&](double within) {
            if (const auto ring = b->kind == SKind::Edge && !a->curved ? std::nullopt : kicad_ring_gap(*a, *b, within)) {
                c = ring->c;
                gap = ring->gap;
                return;
            }
            c = closest(*a, *b);
            gap = c.dist - a->r - b->r;
        };
        bool both_pads = pa && pb;
        if (a->kind == SKind::Copper && b->kind == SKind::Copper) {
            if (lone) {
                if (other->unconnected || (lone->src == ItemKind::Graphic && tied(*lone, other->net))) return;
            } else if (a->net == b->net && (a->net != 0 || !both_pads)) {
                return;
            }
            // KiCad runs testTrackClearances for copper or hole clearance. Inside
            // that test, crossings need either clearance or shorts to be enabled.
            if (!test_clearance && !test_shorts) return;
            if (!both_pads && !text_pad && !test_tracks) return;
            if (both_pads && pa->footprint == pb->footprint) {
                const Footprint& f = board.footprints[static_cast<std::size_t>(pa->footprint)];
                if (same_logical_pad(*pa, *pb)) {
                    // One logical pad: its copper must be on one net (it is reported wherever
                    // KiCad looks, within the largest clearance).
                    if (!test_shorts || pa->net == 0 || pb->net == 0 || pa->net == pb->net) return;
                    auto unconnected = [&](int n) {
                        return short_net_name(board.nets[static_cast<std::size_t>(n)]).rfind("unconnected-(", 0) == 0;
                    };
                    if (unconnected(pa->net) && unconnected(pb->net)) return;
                    const double most = std::max(rules.max_distance(), max_override());
                    measure(most);
                    if (gap >= most) return;
                    type = vt::kShorting;
                } else {
                    int g = f.net_tie_group(pa->number);
                    if (g >= 0 && g == f.net_tie_group(pb->number)) return;  // a net tie
                }
            }
            if (!type) {
                req = requirement(Constraint::Clearance, *a, b, common, cache, [&] { return pair_clearance(*a, *b); });
                if (req.skip || req.value <= 0) return;
                measure(limit(req.value));
                if (!collides(gap, limit(req.value), *a, *b)) return;
                // A free pad takes the net of the track or via overlapping it: only there is it
                // exempt. Copper merely touching it (a gap of 0), or within a nanometre, is not
                // connected in KiCad and is a short (kicad-cli, KiCad 10.0.8; pad_rules P15).
                if (!graphics && overlapping(gap, *a, *b)) {
                    if (pa && !pb && flash.free_pad_net[static_cast<std::size_t>(a->src_index)] == b->net) return;
                    if (pb && !pa && flash.free_pad_net[static_cast<std::size_t>(b->src_index)] == a->net) return;
                }
                Vec pos = (c.pa + c.pb) * 0.5;
                // Where KiCad's Collide puts a disc against anything else: on the other shape.
                if (graphics && a->circle != b->circle) pos = a->circle ? c.pb : c.pa;
                // SHAPE_RECT::Collide reports the point on the rectangle
                // for a segment. A midpoint can lie outside the tie pad.
                if (lone && other->rect && !lone->poly && !lone->curved && !lone->circle)
                    pos = other == a ? c.pa : c.pb;
                exempt = ((a->net || (graphics && !a->unconnected)) && net_tie_exempt(a->net, common, pos, *b)) ||
                         ((b->net || (graphics && !b->unconnected)) && net_tie_exempt(b->net, common, pos, *a));
                if (a->straight && b->straight && c.dist < kEps) {
                    type = vt::kTracksCrossing;
                } else if (!text_pad && test_shorts && (!both_pads || (a->net && b->net)) && shorts(gap, *a, *b)) {
                    // Two pads short only when both have a net (KiCad's pad test compares net
                    // codes). Any other pair is a track, arc or via against something: KiCad's
                    // track test reports it first, and there "no net" is a net of its own (a
                    // connected item's net is never null), so touching copper is a short
                    // whichever side has no net (tools/parity_fuzz.py, KiCad 10.0.8).
                    // A footprint's graphic has no net at all: KiCad takes the two items in the
                    // order of their uuids, and reports a short only when the second has a net.
                    const bool known = lone ? kiid(uuid_of(*lone)) < kiid(uuid_of(*other)) : !both_pads || (a->net && b->net);
                    if (!known && !test_clearance) return;
                    type = known ? vt::kShorting : vt::kClearance;
                } else {
                    // With shorts disabled, KiCad still checks the clearance of touching copper.
                    if (!test_clearance) return;
                    type = vt::kClearance;
                    req = most_severe(Constraint::Clearance, type, *a, *b, common, req, cache,
                                      [&](double v) { return v > 0 && collides(gap, limit(v), *a, *b); });
                }
            }
        } else if (a->kind == SKind::Copper && b->kind == SKind::Hole) {
            // Copper of one item against the hole of another.
            // KiCad tests a graphic against a pad with its graphics, where no net is not a net,
            // and against a via with its tracks, where it is.
            if (!lone && a->net == b->net && (a->net != 0 || !(pa || (graphics && pb)))) return;
            // KiCad's pad test: a pad's copper against another pad's hole only where it has a
            // pad, never within one logical pad.
            if (both_pads && (same_logical_pad(*pa, *pb) || a->bare_hole)) return;
            // A free pad's hole and a track or via of the net the pad takes.
            if (pb && !pa && !graphics && flash.free_pad_net[static_cast<std::size_t>(b->src_index)] == a->net) return;
            req = requirement(Constraint::HoleClearance, *a, b, common, cache, [&] { return rules.hole_clearance; });
            if (req.skip) return;
            // KiCad's pad test (a pad's copper against a pad's hole, or a via's hole of the
            // same no net) only runs with a clearance to keep.
            if (pa && (both_pads || a->net == b->net) && req.value <= 0) return;
            measure(limit(req.value));
            if (!collides(gap, limit(req.value), *a, *b)) return;
            if (b->net && net_tie_exempt(b->net, common, (b->a + b->b) * 0.5, *a)) return;
            type = vt::kHoleClearance;
            req = most_severe(Constraint::HoleClearance, type, *a, *b, common, req, cache, [&](double v) {
                return (v > 0 || !(pa && (both_pads || a->net == b->net))) && collides(gap, limit(v), *a, *b);
            });
        } else if ((a->kind == SKind::Copper && a->edge_test) || a->kind == SKind::Probe) {
            if (b->kind != SKind::Edge) return;
            // KiCad evaluates edge clearance rules on no particular layer (UNDEFINED_LAYER), so
            // a rule's (layer ...) clause doesn't limit it (DRC_ENGINE::EvalRules).
            req = requirement(Constraint::EdgeClearance, *a, b, 0, cache, [&] { return rules.edge_clearance; });
            if (req.skip) return;
            measure(limit(req.value));
            if (!collides(gap, limit(req.value), *a, *b)) return;
            // Tracks may run off the board inside the holes of castellated pads.
            if (a->src == ItemKind::Track)
                for (int ci : castellated) {
                    const Pad& cp = board.pads[static_cast<std::size_t>(ci)];
                    if (cp.has_hole() && closest_point_segment(c.pa, cp.hole.a, cp.hole.b).dist <= cp.hole.radius) return;
                }
            type = vt::kEdgeClearance;
            common = a->layers;
        } else if (a->kind == SKind::Hole && b->kind == SKind::Hole) {
            // KiCad's hole to hole test: only when a hole to hole constraint above 0 exists;
            // drilled holes only (round pad holes; slots are milled later), and not two
            // laser-drilled microvias.
            if (!hole_to_hole_tested) return;
            if ((pa && pa->drill.x != pa->drill.y) || (pb && pb->drill.x != pb->drill.y)) return;
            if (!pa && !pb && board.vias[static_cast<std::size_t>(a->src_index)].micro &&
                board.vias[static_cast<std::size_t>(b->src_index)].micro)
                return;
            measure(0);
            if (c.dist < rules.epsilon) {
                type = vt::kHolesColocated;
            } else {
                req = requirement(Constraint::HoleToHole, *a, b, 0, cache, [&] { return rules.hole_to_hole; });
                if (req.skip || req.value <= 0 || std::max(0.0, gap) >= limit(req.value)) return;
                type = vt::kHoleToHole;
            }
        } else {
            return;  // hole-edge, edge-edge, and probes against anything but the outline
        }
        Violation v;
        v.type = type;
        v.actual = std::max(0.0, gap);
        v.gap = gap;
        v.required = req.value;
        v.layer = std::popcount(common) == 1 ? lowest_layer(common) : -1;
        v.pos = (c.pa + c.pb) * 0.5;
        ItemRef ra = ref_of(*a, first_edge), rb = ref_of(*b, first_edge);
        const bool swapped = ref_key(rb) < ref_key(ra);
        if (swapped) std::swap(ra, rb);
        v.items = {ra, rb};
        if (b->kind == SKind::Edge) v.outline = swapped ? 0 : 1;
        v.exempt = exempt;
        // KiCad 10.0.9 tests the clearance rule before it reports a short, but
        // only attaches that rule to clearance and track crossing findings.
        if (v.type != vt::kShorting) tag(v, req);
        out.push_back(std::move(v));
    }

    // The value of a single-item constraint for an item: min and max, or nothing (ignored).
    std::optional<std::pair<std::optional<double>, std::optional<double>>> limits(Constraint c, int key, int layer,
                                                                                   ResolveCache& cache, Requirement& q) const {
        if (custom[static_cast<int>(c)]) {
            const Resolved& r = resolved(c, key, -1, layer, cache);
            if (r.severity == "ignore") return std::nullopt;
            q.res = &r;
            return std::make_pair(r.min, r.max);
        }
        const Resolved r = resolver.resolve(c, rule_items[static_cast<std::size_t>(key)], nullptr, layer);
        return std::make_pair(r.min, r.max);
    }

    // How deep p is inside copper made of `parts` (negative: outside).
    static double depth_in(const PadCopper& c, Vec p) {
        double best = -std::numeric_limits<double>::infinity();
        CoreShape pt;
        pt.a = pt.b = p;
        for (const auto& part : c.parts) {
            CoreShape cs = core_of(c, part);
            double d;
            if (cs.poly && cs.poly->contains(p)) {
                double edge = std::numeric_limits<double>::infinity();
                for (std::size_t e = 0; e < cs.poly->edge_count(); ++e)
                    edge = std::min(edge, closest_point_segment(p, cs.poly->edge_a(e), cs.poly->edge_b(e)).dist);
                d = edge + cs.r;
            } else {
                d = solid_radius(c, part) - closest_cores(pt, cs).dist;
            }
            best = std::max(best, d);
        }
        return best;
    }

    // KiCad's general annular width (the slow path of drc_test_provider_annular_width.cpp): the
    // narrowest copper between the hole and the edge of the pad's copper, and of the copper of
    // the other pads with its number (less their holes); 0 when the pad's position isn't in it.
    // Measured at points around the hole, with the copper of overlapping shapes taken one shape
    // at a time.
    double general_annulus(const Pad& p, int layer, const std::vector<const Pad*>& same) const {
        auto inside_other_hole = [&](Vec q) {
            for (const Pad* o : same)
                if (o->has_hole() && closest_point_segment(q, o->hole.a, o->hole.b).dist < o->hole.radius) return true;
            return false;
        };
        auto depth = [&](Vec q) {
            double d = depth_in(p.copper_on(layer), q);
            for (const Pad* o : same)
                if (o->on_layer(layer) || layer == 0) d = std::max(d, depth_in(o->copper_on(layer), q));
            for (const Pad* o : same)
                if (o->has_hole()) d = std::min(d, closest_point_segment(q, o->hole.a, o->hole.b).dist - o->hole.radius);
            return d;
        };
        if (depth(p.at) <= 0 || inside_other_hole(p.at)) return 0;
        const HoleShape& h = p.hole;
        const Vec dir = h.b - h.a;
        const double len = length(dir);
        const Vec u = len > 0 ? dir * (1 / len) : Vec{1, 0};
        const Vec n{-u.y, u.x};
        double w = std::numeric_limits<double>::infinity();
        constexpr int kSteps = 720;
        for (int k = 0; k < kSteps; ++k) {
            const double t = 2 * std::numbers::pi * k / kSteps;
            const double cx = std::cos(t), sy = std::sin(t);
            const Vec end = cx >= 0 ? h.b : h.a;  // the half-circle at each end of a slot
            w = std::min(w, depth(end + (u * cx + n * sy) * h.radius));
        }
        for (int k = 0; k <= 64 && len > 0; ++k)  // the straight sides of a slot
            for (int side : {-1, 1}) w = std::min(w, depth(h.a + dir * (k / 64.0) + n * (side * h.radius)));
        return std::max(0.0, w);
    }

    // A pad's hole size and annular ring, as KiCad checks them.
    void pad_checks(std::size_t i, std::vector<Violation>& out, ResolveCache& cache) const {
        const Pad& p = board.pads[i];
        if (!p.has_hole()) return;
        const ItemRef ref{ItemKind::Pad, static_cast<int>(i)};
        auto report = [&](const char* type, double actual, double required, int layer, const Requirement& q) {
            Violation v;
            v.type = type;
            v.actual = actual;
            v.gap = actual;
            v.required = required;
            v.layer = layer;
            v.pos = p.at;
            v.items = {ref};
            tag(v, q);
            out.push_back(std::move(v));
        };
        // Hole size: the narrow side against the min, the long side against the max.
        {
            Requirement q;
            if (auto lim = limits(Constraint::HoleSize, pad_key[i], -1, cache, q)) {
                const double minor = std::min(p.drill.x, p.drill.y), major = std::max(p.drill.x, p.drill.y);
                if (lim->first && *lim->first > 0 && minor < *lim->first) report(vt::kDrill, minor, *lim->first, -1, q);
                else if (lim->second && major > *lim->second) report(vt::kDrill, major, *lim->second, -1, q);
            }
        }
        if (p.attr != PadAttr::PTH) return;
        // Annular ring, on each distinct copper shape of the pad.
        std::vector<const Pad*> same;
        const Footprint& f = board.footprints[static_cast<std::size_t>(p.footprint)];
        for (int k = f.first_pad; k < f.first_pad + f.pad_count; ++k)
            if (static_cast<std::size_t>(k) != i && board.pads[static_cast<std::size_t>(k)].number == p.number)
                same.push_back(&board.pads[static_cast<std::size_t>(k)]);
        auto box_of = [](const Pad& x) {
            BBox b = x.has_hole() ? segment_box(x.hole.a, x.hole.b, x.hole.radius) : x.copper[0].box;
            for (const auto& c : x.copper) {
                b.minx = std::min(b.minx, c.box.minx);
                b.miny = std::min(b.miny, c.box.miny);
                b.maxx = std::max(b.maxx, c.box.maxx);
                b.maxy = std::max(b.maxy, c.box.maxy);
            }
            return b;
        };
        const BBox mine = box_of(p);
        std::vector<int> seen;
        const int nl = static_cast<int>(board.copper_layers.size());
        for (int layer = 0; layer < nl; ++layer) {
            int variant = p.layer_shape.empty() || static_cast<std::size_t>(layer) >= p.layer_shape.size() ? 0 : p.layer_shape[static_cast<std::size_t>(layer)];
            if (std::find(seen.begin(), seen.end(), variant) != seen.end()) continue;
            seen.push_back(variant);
            Requirement q;
            auto lim = limits(Constraint::AnnularWidth, pad_key[i], layer, cache, q);
            if (!lim) continue;
            const bool has_min = lim->first && *lim->first > 0, has_max = lim->second.has_value();
            const double mn = has_min ? *lim->first : 0, mx = has_max ? *lim->second : 0;
            if (!has_min && !has_max) continue;
            const PadCopper& c = p.copper[static_cast<std::size_t>(variant)];
            const PadCopper& front = p.copper[0];
            bool handled = false;
            double width = 0;
            if (c.offset.x == 0 && c.offset.y == 0) {
                const double xdist = std::round((front.size.x - p.drill.x) / 2), ydist = std::round((front.size.y - p.drill.y) / 2);
                // Measured as KiCad does: between the hole's and the pad's edge on one axis,
                // both points turned with the pad and rounded to whole nm.
                width = ydist < xdist ? kicad_rotated_distance({0, -half_of(p.drill.y)}, {0, -half_of(front.size.y)}, p.angle)
                                      : kicad_rotated_distance({-half_of(p.drill.x), 0}, {-half_of(front.size.x), 0}, p.angle);
                switch (c.kind) {
                    case PadShapeKind::Circle:
                    case PadShapeKind::Oval:
                    case PadShapeKind::Rect:
                    case PadShapeKind::RoundRect: handled = true; break;
                    case PadShapeKind::ChamferedRect: handled = c.chamfer_ratio <= 0.30; break;
                    default: break;
                }
            }
            std::vector<const Pad*> overlapping;
            bool covers = false, cuts = false;
            for (const Pad* o : same) {
                const BBox ob = box_of(*o);
                if (!o->on_layer(layer) && layer != 0) continue;
                if (!ob.overlaps(mine)) continue;
                overlapping.push_back(o);
                if (ob.minx <= mine.minx && ob.miny <= mine.miny && ob.maxx >= mine.maxx && ob.maxy >= mine.maxy) covers = true;
                if (o->has_hole() && segment_box(o->hole.a, o->hole.b, o->hole.radius).overlaps(mine)) cuts = true;
            }
            if (handled && !overlapping.empty() && !cuts && !covers && has_min && !has_max) {
                if (c.kind == PadShapeKind::Circle || width >= mn) continue;
            }
            if (!handled || !overlapping.empty()) {
                if (same.empty()) width = general_annulus(p, layer, {});
                else if (has_min) width = general_annulus(p, layer, same);
            }
            if (has_min && width < mn) report(vt::kAnnular, width, mn, -1, q);
            else if (has_max && width > mx) report(vt::kAnnular, width, mx, -1, q);
        }
    }

    // ---- areas: rule areas (keepouts), courtyards and the custom-rule area functions ----

    // A courtyard is shrunk by KiCad's 5 um polygon error before it is tested.
    static constexpr double kCourtyardError = 5000;
    // Zone fills are made against KiCad's own polygons of a keepout's arcs: a fill vertex a few
    // um inside the outline as HyperDRC draws it isn't copper in the keepout.
    static constexpr double kFillSlack = 10000;

    AreaTable areas;
    std::vector<std::vector<int>> call_targets;   // per area call: zone or footprint indices
    std::vector<std::vector<std::uint32_t>> via_shapes, pad_shapes, graphic_shapes, text_shapes;  // copper and hole shapes
    bool shapes_indexed = false;
    std::vector<std::unique_ptr<Polygon>> outline_cache;
    std::vector<std::unique_ptr<Courtyard>> courtyard_cache[2];

    int nlayers() const { return static_cast<int>(board.copper_layers.size()); }
    std::uint64_t layer_bit(int l) const { return l >= 0 && l < 64 ? std::uint64_t{1} << l : 0; }
    std::uint64_t all_layers() const { return span_mask(0, nlayers() - 1); }

    const Polygon& outline(std::size_t zi) {
        if (outline_cache.size() != board.zones.size()) outline_cache.resize(board.zones.size());
        auto& p = outline_cache[zi];
        if (!p) p = std::make_unique<Polygon>(board.zones[zi].outline);
        return *p;
    }

    const Courtyard& courtyard(std::size_t fp, int side) {
        auto& cache = courtyard_cache[side];
        if (cache.size() != board.footprints.size()) cache.resize(board.footprints.size());
        auto& c = cache[fp];
        if (!c) c = std::make_unique<Courtyard>(build_courtyard(board.footprints[fp].courtyard[side], kCourtyardError));
        return *c;
    }

    void index_item_shapes() {
        if (shapes_indexed) return;
        shapes_indexed = true;
        via_shapes.assign(board.vias.size(), {});
        pad_shapes.assign(board.pads.size(), {});
        graphic_shapes.assign(board.graphics.size(), {});
        text_shapes.assign(board.texts.size(), {});
        for (std::uint32_t i = 0; i < shapes.size(); ++i) {
            const Shape& s = shapes[i];
            if (s.kind != SKind::Copper && s.kind != SKind::Hole) continue;
            if (s.src == ItemKind::Via) via_shapes[static_cast<std::size_t>(s.src_index)].push_back(i);
            else if (s.src == ItemKind::Pad) pad_shapes[static_cast<std::size_t>(s.src_index)].push_back(i);
            else if (s.src == ItemKind::Text) text_shapes[static_cast<std::size_t>(s.src_index)].push_back(i);
            else if (s.src == ItemKind::Graphic) graphic_shapes[static_cast<std::size_t>(s.src_index)].push_back(i);
        }
    }

    // The item's shape on copper layer l (KiCad's GetEffectiveShape): its copper there, else
    // its hole; `hole`: the hole only. f(shape) returns true to stop.
    template <class F>
    void cores_on(ItemKind k, int idx, int l, bool hole, F f) const {
        const std::uint64_t bit = layer_bit(l);
        if (k == ItemKind::Track) {
            const Shape& s = shapes[static_cast<std::size_t>(idx)];
            if (!hole && (l < 0 || (s.layers & bit))) f(s);
            return;
        }
        if (k != ItemKind::Via && k != ItemKind::Pad && k != ItemKind::Graphic && k != ItemKind::Text) return;
        const auto& list = (k == ItemKind::Via ? via_shapes : k == ItemKind::Pad ? pad_shapes : k == ItemKind::Text ? text_shapes : graphic_shapes)[static_cast<std::size_t>(idx)];
        bool any = false;
        if (!hole)
            for (std::uint32_t i : list) {
                const Shape& s = shapes[i];
                if (s.kind != SKind::Copper || !(l < 0 || (s.layers & bit))) continue;
                any = true;
                if (f(s)) return;
            }
        if (any) return;
        for (std::uint32_t i : list)
            if (shapes[i].kind == SKind::Hole) {
                f(shapes[i]);
                return;
            }
    }

    // The copper layers of an item (KiCad's GetLayerSet; a footprint is on its side's layer).
    std::uint64_t item_layers(ItemKind k, int idx) const {
        const std::size_t i = static_cast<std::size_t>(idx);
        switch (k) {
            case ItemKind::Track: return layer_bit(board.tracks[i].layer);
            case ItemKind::Via: return span_mask(board.vias[i].layer_from, board.vias[i].layer_to) & all_layers();
            case ItemKind::Pad: return board.pads[i].layers & all_layers();
            case ItemKind::Zone: return board.zones[i].layers & all_layers();
            case ItemKind::Footprint: return board.footprints[i].back ? layer_bit(nlayers() - 1) : layer_bit(0);
            case ItemKind::Graphic: return layer_bit(board.graphics[i].layer);
            case ItemKind::Text: return layer_bit(board.texts[i].layer);
            case ItemKind::MaskGraphic:
            case ItemKind::Edge: return 0;
        }
        return 0;
    }

    BBox item_box(ItemKind k, int idx) {
        const std::size_t i = static_cast<std::size_t>(idx);
        BBox b{std::numeric_limits<double>::max(), std::numeric_limits<double>::max(), std::numeric_limits<double>::lowest(),
               std::numeric_limits<double>::lowest()};
        auto add = [&](const BBox& o) {
            b.minx = std::min(b.minx, o.minx);
            b.miny = std::min(b.miny, o.miny);
            b.maxx = std::max(b.maxx, o.maxx);
            b.maxy = std::max(b.maxy, o.maxy);
        };
        switch (k) {
            case ItemKind::Track: add(shapes[i].box); break;
            case ItemKind::Via:
                for (std::uint32_t s : via_shapes[i]) add(shapes[s].box);
                break;
            case ItemKind::Pad:
                for (std::uint32_t s : pad_shapes[i]) add(shapes[s].box);
                break;
            case ItemKind::Graphic:
                for (std::uint32_t s : graphic_shapes[i]) add(shapes[s].box);
                break;
            case ItemKind::Zone:
                if (!outline(i).empty()) add(outline(i).box());
                for (const auto& f : board.zones[i].fills) add(f.poly.box());
                break;
            case ItemKind::Footprint: {
                const Footprint& f = board.footprints[i];
                for (int side = 0; side < 2; ++side)
                    if (!courtyard(i, side).empty()) add(courtyard(i, side).poly.box());
                for (int p = f.first_pad; p < f.first_pad + f.pad_count; ++p)
                    for (std::uint32_t s : pad_shapes[static_cast<std::size_t>(p)]) add(shapes[s].box);
                break;
            }
            case ItemKind::Text:
                for (std::uint32_t s : text_shapes[i]) add(shapes[s].box);
                break;
            case ItemKind::MaskGraphic:
            case ItemKind::Edge: break;
        }
        return b;
    }

    // KiCad's collidesWithArea: the item on layer l against rule area (or zone) za, whose
    // outline is shrunk by the DRC epsilon. `keepout`: a zone is tested by its fill (as
    // intersectsKeepout does), else by its outline. A footprint is tested by its courtyard.
    bool collides_area(ItemKind k, int idx, int l, std::size_t za, bool keepout) {
        const Zone& a = board.zones[za];
        const Polygon& A = outline(za);
        const double eps = rules.epsilon;
        switch (k) {
            case ItemKind::Footprint: {
                const int nl = nlayers();
                const bool sides[2] = {(a.layers & 1u) != 0, nl > 1 && (a.layers & layer_bit(nl - 1)) != 0};
                for (int side = 0; side < 2; ++side) {
                    if (!sides[side]) continue;
                    const Courtyard& c = courtyard(static_cast<std::size_t>(idx), side);
                    if (!c.malformed && penetrates(c.first, A, eps + kCourtyardError)) return true;
                }
                return false;
            }
            case ItemKind::Zone: {
                const Zone& z = board.zones[static_cast<std::size_t>(idx)];
                if (!keepout) return penetrates(outline(static_cast<std::size_t>(idx)), A, eps);
                if (!z.filled) return false;
                for (const auto& f : z.fills)
                    if (f.layer == l && penetrates(f.poly, A, std::max(eps, kFillSlack))) return true;
                return false;
            }
            default: {
                if (!(a.layers & layer_bit(l))) return false;
                bool hit = false;
                cores_on(k, idx, l, false, [&](const Shape& s) { return hit = penetrates(s, A, eps); });
                return hit;
            }
        }
    }

    // KiCad's enclosedByArea on layer l: all of the item inside the area's outline.
    bool enclosed_by(ItemKind k, int idx, int l, std::size_t za) {
        const Polygon& A = outline(za);
        switch (k) {
            case ItemKind::Zone: return enclosed(outline(static_cast<std::size_t>(idx)), A);
            case ItemKind::Footprint: {
                const Footprint& f = board.footprints[static_cast<std::size_t>(idx)];
                bool any = false, all = true;
                for (int p = f.first_pad; p < f.first_pad + f.pad_count && all; ++p)
                    for (std::uint64_t m = board.zones[za].layers & all_layers(); m && all; m &= m - 1)
                        cores_on(ItemKind::Pad, p, std::countr_zero(m), false, [&](const Shape& s) {
                            any = true;
                            if (!enclosed(s, A)) all = false;
                            return !all;
                        });
                return any && all;
            }
            default: {
                bool any = false, all = true;
                cores_on(k, idx, l, false, [&](const Shape& s) {
                    any = true;
                    if (!enclosed(s, A)) all = false;
                    return !all;
                });
                return any && all;
            }
        }
    }

    // KiCad's collidesWithCourtyard: the item (its shape on layer l; a zone by its outline)
    // against a footprint's courtyard on one side.
    bool hits_courtyard(ItemKind k, int idx, int l, std::size_t fp, int side) {
        const Courtyard& c = courtyard(fp, side);
        if (c.empty()) return false;
        switch (k) {
            case ItemKind::Zone: return penetrates(outline(static_cast<std::size_t>(idx)), c.poly, kCourtyardError);
            case ItemKind::Footprint: {
                const Footprint& f = board.footprints[static_cast<std::size_t>(idx)];
                bool hit = false;
                for (int p = f.first_pad; p < f.first_pad + f.pad_count && !hit; ++p)
                    cores_on(ItemKind::Pad, p, -1, false, [&](const Shape& s) { return hit = penetrates(s, c.poly, kCourtyardError); });
                return hit;
            }
            default: {
                bool hit = false;
                cores_on(k, idx, l, false, [&](const Shape& s) { return hit = penetrates(s, c.poly, kCourtyardError); });
                return hit;
            }
        }
    }

    static bool looks_like_uuid(std::string_view s) {
        if (s.size() != 36) return false;
        for (std::size_t i = 0; i < s.size(); ++i) {
            const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
            if (dash != (s[i] == '-')) return false;
            if (!dash && !std::isxdigit(static_cast<unsigned char>(s[i]))) return false;
        }
        return true;
    }

    // The areas (board zones first, then footprints' zones) or footprints each call names.
    void resolve_targets() {
        call_targets.assign(areas.calls.size(), {});
        std::vector<int> zone_order;
        for (int pass = 0; pass < 2; ++pass)
            for (std::size_t z = 0; z < board.zones.size(); ++z)
                if ((board.zones[z].footprint >= 0) == (pass == 1)) zone_order.push_back(static_cast<int>(z));
        for (std::size_t c = 0; c < areas.calls.size(); ++c) {
            const auto& [fn, arg] = areas.calls[c];
            auto& out = call_targets[c];
            if (fn >= AreaFn::IntersectsCourtyard) {
                for (std::size_t f = 0; f < board.footprints.size(); ++f) {
                    const Footprint& fp = board.footprints[f];
                    if (kicad_matches(arg, fp.reference) || (arg.find(':') != std::string::npos && kicad_matches(arg, fp.lib_id)))
                        out.push_back(static_cast<int>(f));
                }
            } else if (looks_like_uuid(arg)) {
                for (int z : zone_order)
                    if (board.zones[static_cast<std::size_t>(z)].uuid == arg) {
                        out.push_back(z);
                        break;
                    }
            } else {
                for (int z : zone_order)
                    if (kicad_matches(arg, board.zones[static_cast<std::size_t>(z)].name)) out.push_back(z);
            }
        }
    }

    // Layer mask of where `call` holds for the item (bit 63: with no particular layer).
    std::uint64_t membership(std::size_t call, ItemKind k, int idx) {
        const AreaFn fn = areas.calls[call].first;
        const std::uint64_t any = std::uint64_t{1} << kAnyLayerBit;
        const std::uint64_t mine = item_layers(k, idx);
        const bool layerless = k == ItemKind::Zone || k == ItemKind::Footprint;
        const BBox box = item_box(k, idx);
        if (box.minx > box.maxx) return 0;
        std::uint64_t m = 0;
        if (fn >= AreaFn::IntersectsCourtyard) {
            for (int fp : call_targets[call])
                for (int side = 0; side < 2; ++side) {
                    if ((fn == AreaFn::IntersectsFrontCourtyard && side == 1) || (fn == AreaFn::IntersectsBackCourtyard && side == 0)) continue;
                    const Courtyard& c = courtyard(static_cast<std::size_t>(fp), side);
                    if (c.empty() || !c.poly.box().overlaps(box)) continue;
                    if (layerless) {
                        if (hits_courtyard(k, idx, -1, static_cast<std::size_t>(fp), side)) return all_layers() | any;
                        continue;
                    }
                    for (std::uint64_t r = mine & ~m; r; r &= r - 1)
                        if (hits_courtyard(k, idx, std::countr_zero(r), static_cast<std::size_t>(fp), side)) m |= r & -r;
                }
            return m ? m | any : 0;
        }
        for (int zt : call_targets[call]) {
            const std::size_t za = static_cast<std::size_t>(zt);
            const Zone& a = board.zones[za];
            if (k == ItemKind::Zone && za == static_cast<std::size_t>(idx)) continue;
            if (k == ItemKind::Footprint && a.footprint == idx) continue;
            const std::uint64_t common = a.layers & mine;
            if (k != ItemKind::Footprint || fn != AreaFn::EnclosedByArea)
                if (!common) continue;
            if (outline(za).empty() || !outline(za).box().overlaps(box)) continue;
            if (fn == AreaFn::EnclosedByArea) {
                if (layerless) {
                    if (enclosed_by(k, idx, -1, za)) m |= all_layers() | any;
                    continue;
                }
                // KiCad asks only that the area share a layer with the item; then the item's
                // shape on the layer under test must lie inside the outline, on whatever layer.
                bool every = true;
                for (std::uint64_t r = mine; r; r &= r - 1) {
                    if (enclosed_by(k, idx, std::countr_zero(r), za)) m |= r & -r;
                    else every = false;
                }
                if (every) m |= any;
                continue;
            }
            const bool keepout = fn == AreaFn::IntersectsKeepout;
            if (k == ItemKind::Footprint || (k == ItemKind::Zone && !keepout)) {
                if (collides_area(k, idx, -1, za, keepout)) m |= all_layers() | any;
                continue;
            }
            for (std::uint64_t r = common; r; r &= r - 1)
                if (!(m & (r & -r)) && collides_area(k, idx, std::countr_zero(r), za, keepout)) m |= (r & -r) | any;
        }
        return m;
    }

    // Rule keys whose area answers differ from layer to layer of the item: rules must then be
    // resolved on each layer of a pair, not just the first.
    std::vector<char> key_varies;
    bool area_varies(int key) const { return key >= 0 && static_cast<std::size_t>(key) < key_varies.size() && key_varies[static_cast<std::size_t>(key)]; }

    int area_class_of(ItemKind k, int idx) {
        std::vector<std::uint64_t> masks(areas.calls.size());
        for (std::size_t c = 0; c < masks.size(); ++c) masks[c] = membership(c, k, idx);
        return areas.intern(std::move(masks));
    }

    // Custom rules calling area or courtyard functions: answer them for every item, once, and
    // fold the answers into the items' rule keys.
    void prepare_areas() {
        if (rules.custom && rules.custom->errors.empty())
            for (const auto& r : rules.custom->rules)
                if (r.applied() && r.condition)
                    for (const auto& c : r.condition->area_calls)
                        if (std::find(areas.calls.begin(), areas.calls.end(), c) == areas.calls.end()) areas.calls.push_back(c);
        if (areas.calls.empty()) return;
        index_item_shapes();
        resolve_targets();
        world.set_areas(&areas);
        auto reclass = [&](ItemKind k, std::size_t i, int& key) {
            RuleItem it = rule_items[static_cast<std::size_t>(key)];
            it.area_class = area_class_of(k, static_cast<int>(i));
            key = intern(it);
        };
        for (std::size_t i = 0; i < track_key.size(); ++i) reclass(ItemKind::Track, i, track_key[i]);
        for (std::size_t i = 0; i < via_key.size(); ++i) reclass(ItemKind::Via, i, via_key[i]);
        for (std::size_t i = 0; i < pad_key.size(); ++i) reclass(ItemKind::Pad, i, pad_key[i]);
        for (std::size_t i = 0; i < zone_key.size(); ++i) reclass(ItemKind::Zone, i, zone_key[i]);
        for (std::size_t i = 0; i < graphic_key.size(); ++i) reclass(ItemKind::Graphic, i, graphic_key[i]);
        for (std::size_t i = 0; i < text_key.size(); ++i)
            if (text_key[i] >= 0)
                rule_items[static_cast<std::size_t>(text_key[i])].area_class = area_class_of(ItemKind::Text, static_cast<int>(i));
        key_varies.assign(rule_items.size(), 0);
        for (std::size_t k = 0; k < rule_items.size(); ++k) {
            const RuleItem& it = rule_items[k];
            if (it.area_class < 0) continue;
            for (std::uint64_t m : areas.classes[static_cast<std::size_t>(it.area_class)]) {
                const std::uint64_t on = m & it.layers;
                if (on != 0 && on != it.layers) key_varies[k] = 1;
            }
        }
        for (auto& s : shapes) {
            const std::size_t i = static_cast<std::size_t>(s.src_index);
            switch (s.src) {
                case ItemKind::Track: s.rkey = track_key[i]; break;
                case ItemKind::Via: s.rkey = via_key[i]; break;
                case ItemKind::Pad: s.rkey = pad_key[i]; break;
                case ItemKind::Zone: s.rkey = zone_key[i]; break;
                case ItemKind::Graphic: s.rkey = graphic_key[i]; break;
                case ItemKind::Text: s.rkey = text_key[i]; break;
                case ItemKind::Edge:
                case ItemKind::MaskGraphic:
                case ItemKind::Footprint: break;
            }
        }
    }

    // DRC_TEST_PROVIDER_SOLDER_MASK::testMaskBridges uses the effective shapes
    // of individual items. The union of openings is only for the silk check.
    struct MaskPart : Shape {
        double expansion = 0;
        int footprint = -1;
        bool simple = false;  // An opening with no copper of its own, or a free pad.
        ItemRef ref() const { return {src, src_index}; }
    };

    static bool bare_npth(const Pad& p) {
        if (p.attr != PadAttr::NPTH) return false;
        for (const auto& c : p.copper) {
            if (c.kind != PadShapeKind::Circle && c.kind != PadShapeKind::Oval) return false;
            if (c.size.x > p.drill.x || (c.kind == PadShapeKind::Oval && c.size.y > p.drill.y)) return false;
        }
        return true;
    }

    bool mask_allowed(int fp) const {
        return fp >= 0 && board.footprints[static_cast<std::size_t>(fp)].has_attribute("allow_soldermask_bridges");
    }

    bool mask_tie(const MaskPart& a, const MaskPart& b) const {
        if (a.footprint < 0) return false;
        const auto& fp = board.footprints[static_cast<std::size_t>(a.footprint)];
        if (!fp.is_net_tie()) return false;
        if (b.unconnected || b.src == ItemKind::MaskGraphic) return true;
        if (a.src == ItemKind::Graphic) return tied(a, b.net);
        const Pad* pad = pad_of(a);
        if (!pad) return false;
        const int group = fp.net_tie_group(pad->number);
        if (group < 0) return false;
        for (int i = fp.first_pad; i < fp.first_pad + fp.pad_count; ++i) {
            const auto& p = board.pads[static_cast<std::size_t>(i)];
            if (p.net == b.net && fp.net_tie_group(p.number) == group) return true;
        }
        return false;
    }

    bool mask_exempt(const MaskPart& a, const MaskPart& b) const {
        if (a.footprint >= 0 && a.footprint == b.footprint) {
            if (board.allow_mask_bridges_in_footprints || mask_allowed(a.footprint)) return true;
            const Pad* x = pad_of(a);
            const Pad* y = pad_of(b);
            if (x && y && same_logical_pad(*x, *y)) return true;
        }
        return mask_tie(a, b) || mask_tie(b, a);
    }

    // The aperture can expose several strokes of the same item. Keep one
    // entry per item, separately on each face.
    struct Exposed {
        int net;
        Vec pos;
        bool in_opening_footprint;
    };
    using Exposures = std::map<std::pair<ItemKind, int>, std::map<std::pair<ItemKind, int>, Exposed>>;

    void mask_triplets(const Exposures& exposed, int layer, int copper_layer, bool all_tracks, std::vector<Violation>& out) const {
        for (const auto& [opening, items] : exposed) {
            for (auto it = items.begin(); it != items.end(); ++it) {
                bool track = false;
                for (auto prev = items.begin(); prev != it; ++prev) {
                    const auto& [a, x] = *prev;
                    const auto& [b, y] = *it;
                    if (x.net == y.net) continue;
                    // KiCad reports a zone immediately against the first
                    // exposed net. Only item tests generate pending collisions.
                    if (b.first == ItemKind::Zone && prev != items.begin() &&
                        (a.first == ItemKind::Zone || x.net == items.begin()->second.net)) continue;
                    if (x.in_opening_footprint && y.in_opening_footprint && a.first == ItemKind::Pad && b.first == ItemKind::Pad) {
                        const auto& p = board.pads[static_cast<std::size_t>(a.second)];
                        const auto& q = board.pads[static_cast<std::size_t>(b.second)];
                        const auto& fp = board.footprints[static_cast<std::size_t>(p.footprint)];
                        const int group = fp.net_tie_group(p.number);
                        if (same_logical_pad(p, q) || (group >= 0 && group == fp.net_tie_group(q.number))) continue;
                    }
                    if (a.first == ItemKind::Track && !all_tracks && std::exchange(track, true)) continue;
                    Violation v;
                    v.type = vt::kMaskBridge;
                    v.layer = b.first == ItemKind::Zone && prev == items.begin() ? copper_layer : layer;
                    v.pos = y.pos;
                    v.items = {{opening.first, opening.second}, {a.first, a.second}, {b.first, b.second}};
                    out.push_back(std::move(v));
                }
            }
        }
    }

    // Shrunk bounding box for a negative solder-mask clearance, as KiCad's BOX2::Inflate(delta)
    // computes it (libs/kimath/include/math/box2.h): each axis shrinks by |delta| on both sides,
    // collapsing to its midpoint with size 0 when |2 * delta| exceeds its extent.
    static BBox shrink_box(const BBox& b, double delta) {
        const double w = b.maxx - b.minx, h = b.maxy - b.miny;
        const double dx = w < -2 * delta ? w * 0.5 : -delta;
        const double dy = h < -2 * delta ? h * 0.5 : -delta;
        return {b.minx + dx, b.miny + dy, b.maxx - dx, b.maxy - dy};
    }

    static bool box_hits_polygon(const BBox& box, const Polygon& poly) {
        if (!box.overlaps(poly.box())) return false;
        if (box.minx == box.maxx || box.miny == box.maxy) {
            return closest_segment_polygon({box.minx, box.miny}, {box.maxx, box.maxy}, poly, 1).dist <= kTouch;
        }
        const Polygon rect({{{box.minx, box.miny}, {box.maxx, box.miny}, {box.maxx, box.maxy}, {box.minx, box.maxy}}});
        return closest_polygons(rect, poly, 1).dist <= kTouch;
    }

    // KiCad's SHAPE_LINE_CHAIN_BASE::PointInside (libs/kimath/src/geometry/shape_line_chain.cpp):
    // ray in +x; on an upright rectangle the left and bottom edges are inside, top and right are
    // outside. Coordinates are rounded to whole nanometres.
    static bool kicad_point_inside(const Polygon& poly, Vec pt) {
        if (!poly.box().overlaps({pt.x - 1, pt.y - 1, pt.x + 1, pt.y + 1})) return false;
        const kicad_int::P p{std::llround(pt.x), std::llround(pt.y)};
        std::vector<std::uint32_t> near;
        poly.edges_near({pt.x - 1, pt.y - 1, poly.box().maxx + 1, pt.y + 1}, near);
        bool inside = false;
        for (std::uint32_t ei : near) {
            const Vec ea = poly.edge_a(ei), eb = poly.edge_b(ei);
            const kicad_int::P v0{std::llround(ea.x), std::llround(ea.y)};
            const kicad_int::P v1{std::llround(eb.x), std::llround(eb.y)};
            if ((v0.y >= p.y) == (v1.y >= p.y)) continue;
            if (p.x - v0.x < kicad_int::rescale(v1.x - v0.x, p.y - v0.y, v1.y - v0.y)) inside = !inside;
        }
        return inside;
    }

    // Vertex 0 that KiCad tests in Collide(SHAPE_LINE_CHAIN_BASE, SHAPE_LINE_CHAIN_BASE):
    // SHAPE_RECT::Outline() starts at its top-left corner (minx, miny); SHAPE_SIMPLE starts at
    // rings()[0][0].
    static std::optional<Vec> kicad_first_vertex(const CoreShape& s) {
        if (!s.poly || s.poly->rings().empty() || s.poly->rings()[0].empty()) return std::nullopt;
        if (s.rect) return Vec{s.poly->box().minx, s.poly->box().miny};
        return s.poly->rings()[0][0];
    }

    // KiCad 10.0.9's SHAPE::Collide for a negative solder-mask clearance (limit < 0).
    // Non-negative clearances use `collides` and stay untouched.
    static bool mask_collides_negative(const MaskPart& a, const MaskPart& b, double limit, double gap, const Closest& c) {
        // Straight cores (circles and segments, no polygons, no arcs): KiCad compares
        // dist_sq == 0 || dist_sq < (limit + r_a + r_b)^2.
        if (!a.poly && !b.poly && !a.curved && !b.curved) {
            const double m = limit + a.r + b.r;
            if (const auto d = tie(a, b, gap, std::abs(m) - a.r - b.r))
                return kicad_int::collides(*d, std::llround(limit), kicad_half(a.r), kicad_half(b.r));
            return c.dist <= kTouch || c.dist < std::abs(m);
        }
        // Plain polygons (r == 0 on both sides):
        // - SHAPE_RECT vs SHAPE_LINE_CHAIN_BASE (a.rect != b.rect): Collide returns true iff
        //   closest_dist == 0 (touching or overlapping).
        // - SHAPE_RECT vs SHAPE_RECT or SHAPE_LINE_CHAIN_BASE vs SHAPE_LINE_CHAIN_BASE:
        //   SEG::Collide returns false for negative clearance, so only PointInside(vertex 0) hits.
        if (a.poly && b.poly && a.r == 0 && b.r == 0) {
            if (a.rect != b.rect) return c.dist <= kTouch;
            const auto va = kicad_first_vertex(a), vb = kicad_first_vertex(b);
            if (va && kicad_point_inside(*b.poly, *va)) return true;
            if (vb && kicad_point_inside(*a.poly, *vb)) return true;
            // Zone fills are triangulated into SHAPE_POLY_SET_TRIANGLEs whose vertices are the
            // fill's vertices; any fill vertex inside the other polygon hits tri.GetPoint(0).
            if (a.src == ItemKind::Zone) {
                std::vector<std::uint32_t> near;
                a.poly->edges_near(b.poly->box(), near);
                for (std::uint32_t ei : near)
                    if (kicad_point_inside(*b.poly, a.poly->edge_a(ei))) return true;
            }
            return false;
        }
        // One plain polygon (r == 0) vs one circle or segment (no poly, no arc):
        if ((a.poly && a.r == 0 && !b.poly && !b.curved) || (b.poly && b.r == 0 && !a.poly && !a.curved)) {
            const MaskPart& p = a.poly ? a : b;
            const MaskPart& q = a.poly ? b : a;
            // Collide(SHAPE_CIRCLE, SHAPE_LINE_CHAIN_BASE) needs closest_dist == 0 (dist <= r)
            // when clearance < 0, since closest_dist >= 0 is never < clearance.
            if (!p.rect && q.circle && c.dist > q.r + kTouch) return false;
            return c.dist <= kTouch || c.dist < std::abs(limit + q.r);
        }
        // Rounded polygon (poly && r > 0: inner rect/poly plus boundary SHAPE_SEGMENTs of half
        // width r) against another non-arc shape:
        if ((a.poly || b.poly) && !a.curved && !b.curved) {
            if (c.dist <= kTouch) return true;
            if (a.poly && b.poly) {
                double thresh = 0;
                if (a.r > 0 && b.r > 0)
                    thresh = std::max({std::abs(limit + a.r + b.r), std::abs(limit + a.r), std::abs(limit + b.r)});
                else
                    thresh = std::abs(limit + (a.r > 0 ? a.r : b.r));
                return c.dist < thresh;
            }
            const MaskPart& p = a.poly ? a : b;
            const MaskPart& q = a.poly ? b : a;
            const double seg_thresh = std::abs(limit + p.r + q.r);
            const double inner_thresh = (!p.rect && q.circle && c.dist > q.r + kTouch) ? 0.0 : std::abs(limit + q.r);
            return c.dist < std::max(seg_thresh, inner_thresh);
        }
        // Curved shapes (arcs) with negative clearance: KiCad's SHAPE_ARC::Collide returns true on
        // touching or overlapping shapes (dist_sq == 0) and squares negative clearance against
        // circles, upright rectangles and arcs.
        const MaskPart& other = a.curved ? b : a;
        if (gap <= kTouch) return true;
        return (other.circle || other.rect || other.curved) && gap < std::abs(limit);
    }

    void mask_checks(bool back, bool all_tracks, std::vector<Violation>& out) const {
        if (!nlayers() || rules.severity(vt::kMaskBridge) == "ignore") return;
        const int layer = back ? nlayers() - 1 : 0;
        const auto bit = layer_bit(layer);
        const std::string_view name = back ? "B.Mask" : "F.Mask";
        int mask_layer = -1;
        for (std::size_t i = 0; i < board.other_layers.size(); ++i)
            if (board.other_layers[i].first == name) mask_layer = static_cast<int>(board.copper_layers.size() + i);

        std::vector<MaskPart> openings;
        // Pads use their mask-side shape even on a layer with no flashed copper.
        auto add = [&](MaskPart s, const PadCopper& c) {
            for (const auto& part : c.parts) {
                static_cast<CoreShape&>(s) = core_of(c, part);
                openings.push_back(s);
            }
        };
        auto set_pad = [&](MaskPart& s, const Pad& p) {
            s.footprint = p.footprint;
            s.expansion = p.mask_expansion(layer);
            s.simple = !p.layers || (p.free && p.net > 0 &&
                                     short_net_name(board.nets[static_cast<std::size_t>(p.net)]).starts_with("unconnected-("));
        };
        for (std::size_t i = 0; i < board.pads.size(); ++i) {
            const Pad& p = board.pads[i];
            if (!p.mask[back] || bare_npth(p)) continue;
            MaskPart s;
            s.src = ItemKind::Pad;
            s.src_index = static_cast<int>(i);
            s.net = p.net;
            s.layers = p.layers;
            set_pad(s, p);
            add(s, p.copper_on(layer));
        }
        for (std::size_t i = 0; i < board.mask_graphics.size(); ++i) {
            const auto& g = board.mask_graphics[i];
            if (g.layer != mask_layer) continue;
            MaskPart s;
            s.src = ItemKind::MaskGraphic;
            s.src_index = static_cast<int>(i);
            s.simple = true;
            s.expansion = g.mask_margin;
            s.footprint = g.footprint;
            add(s, g.copper);
        }
        for (std::size_t i = 0; i < board.texts.size(); ++i) {
            const auto& t = board.texts[i];
            if (t.layer != mask_layer) continue;
            MaskPart s;
            s.src = ItemKind::Text;
            s.src_index = static_cast<int>(i);
            s.simple = true;
            s.unconnected = true;
            s.footprint = t.footprint;
            for (const auto& stroke : t.strokes) {
                s.a = stroke.a;
                s.b = stroke.b;
                s.r = stroke.radius;
                openings.push_back(s);
            }
        }

        // A track grows its effective width. A via adds the margin to the
        // clearance only on an open face. Graphics add it on either test.
        auto open = [&](const Shape& s) {
            const auto i = static_cast<std::size_t>(s.src_index);
            if (s.src == ItemKind::Via) return !board.vias[i].tented[back];
            if (s.src == ItemKind::Track) return board.tracks[i].mask;
            if (s.src == ItemKind::Graphic) return board.graphics[i].mask;
            return s.src == ItemKind::Pad && board.pads[i].mask[back] && !bare_npth(board.pads[i]);
        };
        auto copper = [&](const Shape& shape) {
            MaskPart s;
            static_cast<Shape&>(s) = shape;
            const auto i = static_cast<std::size_t>(s.src_index);
            if (s.src == ItemKind::Pad) set_pad(s, board.pads[i]);
            if (s.src == ItemKind::Graphic) {
                s.footprint = board.graphics[i].footprint;
                s.expansion = board.graphics[i].mask_margin;
            }
            if (s.src == ItemKind::Text) s.footprint = board.texts[i].footprint;
            return s;
        };
        for (const Shape& shape : shapes) {
            if (shape.kind != SKind::Copper || !(shape.layers & bit) || shape.src == ItemKind::Pad || !open(shape)) continue;
            MaskPart s = copper(shape);
            const auto i = static_cast<std::size_t>(s.src_index);
            if (s.src == ItemKind::Via) {
                s.r = half_of(board.vias[i].size);
                s.expansion = std::max(board.mask_margin, -s.r);
            }
            if (s.src == ItemKind::Track) s.r += board.tracks[i].mask_margin;
            openings.push_back(s);
        }
        if (openings.empty()) return;
        for (auto& s : openings) s.box = core_box(s, std::max(0.0, s.expansion) + kEps);
        Grid grid(openings);
        Exposures exposed;
        auto query = [&](const MaskPart& a, bool aperture) {
            const double width = aperture ? board.mask_min_width : rules.mask_to_copper;
            const auto box = core_box(a, std::max(0.0, a.expansion + width) + kEps);
            grid.each_cell(box, [&](std::size_t cell) {
                for (auto i = grid.begin(cell); i != grid.end(cell); ++i) {
                    const auto& b = openings[*i];
                    if (!box.overlaps(b.box) || (a.net > 0 && a.net == b.net)) continue;
                    if (aperture && ref_key(a.ref()) >= ref_key(b.ref())) continue;
                    if (grid.cell_of(std::max(box.minx, b.box.minx), std::max(box.miny, b.box.miny)) != cell) continue;
                    if (a.src != ItemKind::Zone && mask_exempt(a, b)) continue;
                    const double limit = width + a.expansion + b.expansion;
                    if (a.src == ItemKind::Zone && limit < 0 && !box_hits_polygon(shrink_box(core_box(b, 0), limit), *a.poly)) continue;
                    const auto ring = kicad_ring_gap(a, b, limit);
                    const double reach = (limit < 0 ? std::abs(limit) : limit) + a.r + b.r + 2;
                    const auto c = ring ? ring->c : closest_cores(a, b, reach);
                    const double gap = ring ? ring->gap : c.dist - a.r - b.r;
                    // Only a tie at the limit needs integer arithmetic.
                    // A large margin can exceed the range of a squared distance.
                    if (limit < 0) {
                        if (!mask_collides_negative(a, b, limit, gap, c)) continue;
                    } else if (gap >= limit - 2 && !collides(gap, limit, a, b)) {
                        continue;
                    }
                    const Vec pos = (c.pa + c.pb) * 0.5;
                    if (a.simple || b.simple) {
                        const auto& hole = a.simple ? a : b;
                        const auto& item = a.simple ? b : a;
                        if (item.net > 0 && (item.layers & bit) && !mask_allowed(hole.footprint)) {
                            const bool own = hole.footprint >= 0 && hole.footprint == item.footprint;
                            exposed[{hole.src, hole.src_index}].try_emplace({item.src, item.src_index}, Exposed{item.net, pos, own});
                        }
                        continue;
                    }
                    if (a.src != ItemKind::Zone && mask_allowed(b.footprint)) continue;
                    Violation v;
                    v.type = vt::kMaskBridge;
                    v.pos = pos;
                    v.layer = a.src == ItemKind::Zone ? layer : mask_layer;
                    v.actual = std::max(0.0, gap);
                    v.gap = gap;
                    v.required = limit;
                    v.items = {a.ref(), b.ref()};
                    if (ref_key(v.items[1]) < ref_key(v.items[0])) std::swap(v.items[0], v.items[1]);
                    out.push_back(std::move(v));
                }
            });
        };
        for (const auto& s : openings) query(s, true);
        for (const Shape& s : shapes)
            if (s.kind == SKind::Copper && (s.layers & bit) && !open(s)) query(copper(s), false);
        // KiCad skips a bare NPTH as an aperture but still tests its pad
        // shape against other apertures on the copper layers it names.
        for (std::size_t i = 0; i < board.pads.size(); ++i) {
            const auto& p = board.pads[i];
            if (!(p.layers & bit) || (flash.pad[i] & bit) || !bare_npth(p)) continue;
            MaskPart s;
            s.src = ItemKind::Pad;
            s.src_index = static_cast<int>(i);
            s.layers = p.layers;
            set_pad(s, p);
            const auto& c = p.copper_on(layer);
            for (const auto& part : c.parts) {
                static_cast<CoreShape&>(s) = core_of(c, part);
                query(s, false);
            }
        }
        for (std::size_t i = 0; i < board.zones.size(); ++i) {
            const auto& z = board.zones[i];
            if (z.rule_area || !(z.layers & bit)) continue;
            MaskPart s;
            s.src = ItemKind::Zone;
            s.src_index = static_cast<int>(i);
            s.net = z.net;
            s.layers = bit;
            for (const auto& fill : z.fills) {
                if (fill.layer != layer || fill.poly.empty()) continue;
                s.poly = &fill.poly;
                query(s, false);
            }
        }
        mask_triplets(exposed, mask_layer, layer, all_tracks, out);
    }

    // ---- keepouts and disallow rules (DRC_TEST_PROVIDER_DISALLOW) ----

    std::string keepout_name(std::size_t zi) const {
        const Zone& z = board.zones[zi];
        std::string s = z.name.empty() ? "keepout area" : "keepout area '" + z.name + "'";
        if (z.footprint >= 0) {
            const std::string& ref = board.footprints[static_cast<std::size_t>(z.footprint)].reference;
            s += " of " + (ref.empty() ? std::string("?") : ref);
        }
        return s;
    }

    Vec item_pos(ItemKind k, int idx) const {
        const std::size_t i = static_cast<std::size_t>(idx);
        switch (k) {
            case ItemKind::Track: return (board.tracks[i].a + board.tracks[i].b) * 0.5;
            case ItemKind::Via: return board.vias[i].at;
            case ItemKind::Pad: return board.pads[i].at;
            case ItemKind::Footprint: return board.footprints[i].at;
            case ItemKind::Text: return board.texts[i].at;
            case ItemKind::Graphic: return graphic_position(board.graphics[i].geom);
            case ItemKind::MaskGraphic: return graphic_position(board.mask_graphics[i].geom);
            case ItemKind::Zone:
                if (!board.zones[i].outline.empty() && !board.zones[i].outline[0].empty()) return board.zones[i].outline[0][0];
                if (!board.zones[i].fills.empty()) return board.zones[i].fills[0].poly.rings()[0][0];
                return {};
            case ItemKind::Edge: return {};
        }
        return {};
    }

    // The disallow flag of a via's kind. KiCad has no file token for buried vias: a blind or
    // buried one is blind when exactly one end is an outer layer, buried when neither is, and
    // a through via (for these rules) when both are.
    std::uint32_t via_kind(const Via& v) const {
        if (v.micro || v.type == ViaType::Micro) return disallow::kMicroVias;
        if (v.type == ViaType::Through) return disallow::kThroughVias;
        const int last = nlayers() - 1;
        const bool a = v.layer_from == 0 || v.layer_from == last, b = v.layer_to == 0 || v.layer_to == last;
        if (a != b) return disallow::kBlindVias;
        return a ? disallow::kThroughVias : disallow::kBuriedVias;
    }

    std::string rule_label(int rule) const {
        if (!rules.custom || rule < 0 || static_cast<std::size_t>(rule) >= rules.custom->rules.size()) return "";
        return "rule '" + rules.custom->rules[static_cast<std::size_t>(rule)].name + "'";
    }

    // ---- Creepage (docs/PLAN.md, item 15) ----
    //
    // Every pair of nets (no net included, as in KiCad) on every sheet, with the creepage
    // that the custom rules ask for. KiCad's model (kicad_mode): each copper layer alone, only
    // the two nets' copper, track centre lines on the layer as barriers. The default is the
    // physical surface: the two outer faces together, joined by the board's walls, with other
    // copper crossed for free; inner layers each alone, other copper free too. The default is
    // never longer than KiCad's for the same pair (it allows more and blocks less).
    struct CreepCopper {
        creep::Piece piece;
        ItemRef ref;
        int rkey = 0;
    };
    struct CreepSheet {
        std::vector<int> layers;  // by face: [front] or [front, back]
        std::vector<std::vector<CreepCopper>> nets;  // per net
        std::vector<std::pair<Vec, Vec>> barriers;
        // The physical model only. One outer face by itself, beside the sheet that joins both:
        // searched when the rules can ask different amounts on the two faces.
        bool alone = false;
        // Copper with no net, item by item, as ranges of nets[0]: floating copper is a bridge
        // where it is, not one conductor across the board.
        std::vector<std::pair<std::size_t, std::size_t>> floats;
    };
    struct CreepStats {
        std::size_t pairs = 0;     // net pairs within the largest creepage of each other
        std::size_t searches = 0;  // engine runs
        std::size_t arcs_unreached = 0;  // KiCad's model: arcs near a curved wall (Network::kicad_unreached)
    };

    static double box_gap(const BBox& a, const BBox& b) {
        const double dx = std::max({0.0, b.minx - a.maxx, a.minx - b.maxx}), dy = std::max({0.0, b.miny - a.maxy, a.miny - b.maxy});
        return std::hypot(dx, dy);
    }
    static void grow(BBox& b, const creep::Piece& p) {
        auto add = [&](Vec v, double r) {
            b.minx = std::min(b.minx, v.x - r);
            b.miny = std::min(b.miny, v.y - r);
            b.maxx = std::max(b.maxx, v.x + r);
            b.maxy = std::max(b.maxy, v.y + r);
        };
        if (p.poly.size() >= 3) {
            for (Vec v : p.poly) add(v, 0);
        } else {
            add(p.a, p.r);
            add(p.b, p.r);
        }
    }
    static BBox empty_box() {
        const double inf = std::numeric_limits<double>::infinity();
        return {inf, inf, -inf, -inf};
    }

    // Whether four corners are an axis-aligned rectangle, which KiCad holds as a SHAPE_RECT.
    static bool kicad_rect(const std::vector<Vec>& ring) {
        auto same = [](double a, double b) { return std::round(a) == std::round(b); };
        return ring.size() == 4 && ((same(ring[0].y, ring[1].y) && same(ring[1].x, ring[2].x) && same(ring[2].y, ring[3].y) && same(ring[3].x, ring[0].x)) ||
                                    (same(ring[0].x, ring[1].x) && same(ring[1].y, ring[2].y) && same(ring[2].x, ring[3].x) && same(ring[3].y, ring[0].y)));
    }

    // CREEPAGE_GRAPH::Addshape gives the edges of a SHAPE_RECT from its lowest corner, first along
    // x. The direction of an edge counts: KiCad truncates the nearest point on it.
    static void kicad_rect_edges(std::vector<Vec>& ring) {
        if (!kicad_rect(ring)) return;
        const auto [x0, x1] = std::minmax(ring[0].x, ring[2].x);
        const auto [y0, y1] = std::minmax(ring[0].y, ring[2].y);
        ring = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
    }

    // A rounded polygon (a round-rect pad) as KiCad's creepage check holds it (PAD's effective
    // shape, then CREEPAGE_GRAPH::Addshape): its edges' strokes, plus the inner polygon's edges
    // unless that is an axis-aligned rectangle (SHAPE_RECT, which KiCad leaves out of a round
    // rectangle) or has no width or height (no edges in KiCad). A round rect that is nearly a
    // circle is already one (pad.cpp, kMinLen).
    static void kicad_rounded(std::vector<creep::Piece>& ps) {
        for (std::size_t i = 0; i < ps.size(); ++i) {
            const auto& ring = ps[i].poly;
            if (ring.size() != 4) continue;
            auto same = [](double a, double b) { return std::round(a) == std::round(b); };
            const bool rect = kicad_rect(ring);
            // A rectangle of no width or height (a round rect whose corners meet along a side, ratio
            // 0.5): KiCad's corner chain drops a corner equal to the one before it, so none of its
            // edges is left (kicad-cli 10.0.9, parity_fuzz seed 103888923, tests/kicad
            // creep_kicad_arcs P8), and the strokes, which run between that chain's points, have
            // no length of their own at an end: at neither where the width is 0 (seed 103948442,
            // creep_round_rects), only at the first corner's where the height is.
            const bool flat = same(ring[0].x, ring[1].x) && same(ring[0].y, ring[1].y);
            const bool thin = same(ring[1].x, ring[2].x) && same(ring[1].y, ring[2].y);
            if (flat || thin) {
                // add_pieces: the ring, then its strokes 3-0, 0-1, 1-2 and 2-3.
                const auto stroke = [&](int k) { return ps.begin() + static_cast<std::ptrdiff_t>(i) + k; };
                if (flat) {
                    ps.erase(stroke(4));
                    ps.erase(stroke(2));
                } else {
                    ps.erase(stroke(3));
                }
            }
            if (rect || flat || thin) {
                ps.erase(ps.begin() + static_cast<std::ptrdiff_t>(i));
                --i;
            }
        }
    }

    // The sheets: KiCad's model has one per copper layer. The physical model has the two outer
    // faces joined, then (with `faces_alone`) each outer face by itself, then each inner layer.
    std::vector<CreepSheet> creep_sheets(bool kicad_mode, bool faces_alone) const {
        const int nl = static_cast<int>(board.copper_layers.size());
        std::vector<CreepSheet> sheets;
        std::vector<std::vector<std::pair<int, int>>> where(static_cast<std::size_t>(std::max(nl, 1)));  // layer -> (sheet, face)s
        auto single = [&](int l, bool alone) {
            where[static_cast<std::size_t>(l)].emplace_back(static_cast<int>(sheets.size()), 0);
            sheets.push_back({{l}, {}, {}, alone, {}});
        };
        if (kicad_mode || nl < 2) {
            for (int l = 0; l < nl; ++l) single(l, false);
        } else {
            sheets.push_back({{0, nl - 1}, {}, {}, false, {}});
            where[0].emplace_back(0, 0);
            where[static_cast<std::size_t>(nl - 1)].emplace_back(0, 1);
            if (faces_alone) {
                single(0, true);
                single(nl - 1, true);
            }
            for (int l = 1; l < nl - 1; ++l) single(l, false);
        }
        for (auto& s : sheets) s.nets.resize(std::max<std::size_t>(board.nets.size(), 1));
        auto put = [&](int layer, const CoreShape& core, ItemRef ref, int net, int rkey) {
            for (const auto& [si, face] : where[static_cast<std::size_t>(layer)]) {
                auto& list = sheets[static_cast<std::size_t>(si)].nets[static_cast<std::size_t>(net)];
                std::vector<creep::Piece> ps;
                add_pieces(core, face, ps);
                // A pad's rectangle, or a custom pad's anchor; not a chamfered pad or a primitive.
                if (kicad_mode && core.poly && core.r == 0 && ref.kind == ItemKind::Pad) {
                    const PadCopper& pad = board.pads[static_cast<std::size_t>(ref.index)].copper_on(layer);
                    if (pad.kind != PadShapeKind::ChamferedRect && pad.parts[0].poly == 0 && core.poly == &pad.polys[0])
                        for (auto& p : ps) kicad_rect_edges(p.poly);
                }
                // Only a round-rect pad's own outline: a custom pad's stroked rectangle is a
                // SHAPE_SIMPLE in KiCad, which keeps its inner polygon.
                if (kicad_mode && core.poly && core.r > 0 && ref.kind == ItemKind::Pad &&
                    board.pads[static_cast<std::size_t>(ref.index)].copper_on(layer).kind == PadShapeKind::RoundRect)
                    kicad_rounded(ps);
                // KiCad holds these as segments even where they have no length.
                const bool strokes = kicad_mode && (ref.kind == ItemKind::Track || (core.poly && core.r > 0));
                for (auto& p : ps) {
                    p.stroke = strokes;
                    list.push_back({std::move(p), ref, rkey});
                }
            }
        };
        for (const Shape& s : shapes) {
            // Copper graphics aren't in the creepage search yet (docs/PLAN.md, item 102): the
            // command line says so, and the check isn't complete.
            if (s.kind != SKind::Copper || s.src == ItemKind::Graphic || s.src == ItemKind::Text) continue;
            // KiCad's model: copper arcs (arc tracks, a custom pad's stroked arcs: SHAPE_ARC) are
            // held as KiCad holds them, and reached only the ways KiCad reaches one
            // (kicad_creep.hpp).
            if (kicad_mode && s.curved && !s.poly) {
                const Arc& g = s.arc;
                const double am = g.a0 + g.sweep / 2;
                Vec mid{g.c.x + g.r * std::cos(am), g.c.y + g.r * std::sin(am)};
                Vec start = g.s, end = g.e;
                if (s.src == ItemKind::Track) {
                    const Track& t = board.tracks[static_cast<std::size_t>(s.src_index)];
                    if (t.arc) {
                        start = t.a;
                        mid = t.mid;
                        end = t.b;
                    }
                }
                // KiCad's coordinates are whole nanometres.
                for (Vec* v : {&start, &mid, &end}) *v = {std::round(v->x), std::round(v->y)};
                creep::Piece p;
                p.kicad_arc = true;
                p.arc = creep::kicad::arc_of_track(start, mid, end, 2 * s.r);
                // A capsule round the whole arc, for boxes and witnesses.
                const double half = g.sweep / 2;
                p.a = start;
                p.b = end;
                p.r = s.r + (half <= std::numbers::pi / 2 ? g.r * (1 - std::cos(half)) : 2 * g.r);
                for (std::uint64_t m = s.layers; m; m &= m - 1) {
                    const int l = std::countr_zero(m);
                    if (l >= nl) continue;
                    for (const auto& [si, face] : where[static_cast<std::size_t>(l)]) {
                        p.face = face;
                        sheets[static_cast<std::size_t>(si)].nets[static_cast<std::size_t>(s.net)].push_back({p, ref_of(s, first_edge), s.rkey});
                    }
                }
                continue;
            }
            for (std::uint64_t m = s.layers; m; m &= m - 1) {
                const int l = std::countr_zero(m);
                if (l < nl) put(l, s, ref_of(s, first_edge), s.net, s.rkey);
            }
        }
        for (std::size_t zi = 0; zi < board.zones.size(); ++zi) {
            const Zone& z = board.zones[zi];
            if (z.rule_area) continue;
            for (const auto& f : z.fills) {
                if (f.layer < 0 || f.layer >= nl) continue;
                CoreShape core;
                core.poly = &f.poly;
                put(f.layer, core, {ItemKind::Zone, static_cast<int>(zi)}, z.net, zone_key[zi]);
            }
        }
        if (kicad_mode)
            for (const Track& t : board.tracks)
                if (!t.arc && t.layer >= 0 && t.layer < nl)
                    for (const auto& [si, face] : where[static_cast<std::size_t>(t.layer)]) {
                        (void)face;
                        sheets[static_cast<std::size_t>(si)].barriers.emplace_back(t.a, t.b);
                    }
        // Lowest uuid first, so the witness of equal paths is the lowest uuid (the engine takes
        // the lowest index of equally near pieces).
        auto uuid_of = [&](const ItemRef& r) -> const std::string& {
            switch (r.kind) {
                case ItemKind::Track: return board.tracks[static_cast<std::size_t>(r.index)].uuid;
                case ItemKind::Via: return board.vias[static_cast<std::size_t>(r.index)].uuid;
                case ItemKind::Pad: return board.pads[static_cast<std::size_t>(r.index)].uuid;
                case ItemKind::Zone: return board.zones[static_cast<std::size_t>(r.index)].uuid;
                default: return board.edges[static_cast<std::size_t>(std::max(r.index, 0))].uuid;
            }
        };
        for (auto& s : sheets) {
            for (auto& list : s.nets)
                std::stable_sort(list.begin(), list.end(), [&](const CreepCopper& x, const CreepCopper& y) {
                    const std::string &ux = uuid_of(x.ref), &uy = uuid_of(y.ref);
                    return ux != uy ? ux < uy : ref_key(x.ref) < ref_key(y.ref);  // an item's pieces together
                });
            if (kicad_mode) continue;
            const auto& none = s.nets[0];
            for (std::size_t i = 0; i < none.size();) {
                std::size_t j = i + 1;
                while (j < none.size() && ref_key(none[j].ref) == ref_key(none[i].ref)) ++j;
                s.floats.emplace_back(i, j);
                i = j;
            }
        }
        return sheets;
    }

    // What the rules ask between items x and y on `layer` (KiCad's EvalRules); severity
    // "ignore" asks nothing.
    Resolved creep_resolve(int kx, int ky, int layer) const {
        return resolver.resolve(Constraint::Creepage, rule_items[static_cast<std::size_t>(kx)], &rule_items[static_cast<std::size_t>(ky)], layer);
    }
    Resolved creep_placeholder(int na, int nb, int layer) const {
        RuleItem a, b;
        a.type = b.type = RuleItemType::Track;
        a.connected = b.connected = true;
        a.net = na;
        b.net = nb;
        a.layer = b.layer = layer;
        a.layers = b.layers = span_mask(layer, layer);
        return resolver.resolve(Constraint::Creepage, a, &b, layer);
    }

    CreepStats creepage_checks(std::vector<Violation>& out, bool kicad_mode) const {
        CreepStats stats;
        if (!custom[static_cast<int>(Constraint::Creepage)]) return stats;
        const double worst = resolver.worst(Constraint::Creepage);
        if (worst <= 0) return stats;
        const bool conditional = resolver.has_conditional(Constraint::Creepage);
        // The rules can ask different amounts on the two outer faces when one names layers or
        // looks at the items; then each face is also searched by itself.
        const bool by_face = !kicad_mode && (conditional || resolver.has_layered(Constraint::Creepage));
        const CreepBody body = creep_body(board, rules.max_error);
        const std::vector<CreepSheet> sheets = creep_sheets(kicad_mode, by_face);
        const std::size_t nn = std::max<std::size_t>(board.nets.size(), 1);
        // Each net's box over every sheet (KiCad: NETINFO_ITEM::GetBoundingBox).
        std::vector<BBox> net_box(nn, empty_box());
        std::vector<bool> has(nn, false);
        for (const auto& s : sheets)
            for (std::size_t n = 0; n < nn; ++n)
                for (const auto& c : s.nets[n]) {
                    grow(net_box[n], c.piece);
                    has[n] = true;
                }
        // The physical model: floating items (no net) are conductors of their own, numbered
        // after the nets, the same item the same number on every sheet.
        std::map<std::tuple<int, int>, std::size_t> float_id;
        std::vector<BBox> float_box;
        std::vector<std::vector<std::size_t>> sheet_floats(sheets.size());  // per sheet, its floats' ids
        for (std::size_t si = 0; si < sheets.size(); ++si)
            for (const auto& [i, j] : sheets[si].floats) {
                const auto [it, fresh] = float_id.try_emplace(ref_key(sheets[si].nets[0][i].ref), float_box.size());
                if (fresh) float_box.push_back(empty_box());
                for (std::size_t k = i; k < j; ++k) grow(float_box[it->second], sheets[si].nets[0][k].piece);
                sheet_floats[si].push_back(it->second);
            }
        // Which conductors a path no longer than the worst creepage can run between. In KiCad's
        // model that is the two nets' own gap. In the physical model other copper is crossed
        // for free, so the direct gap bounds nothing: there, two conductors can only be joined
        // by a path through conductors each within `worst` of the next, that is, in the same
        // group of the conductors chained by gaps of at most `worst`.
        const std::size_t nodes = nn + float_box.size();
        auto node_box = [&](std::size_t v) -> const BBox& { return v < nn ? net_box[v] : float_box[v - nn]; };
        auto node_has = [&](std::size_t v) { return v < nn ? (v != 0 && has[v]) : true; };
        std::vector<std::size_t> comp(nodes);
        std::iota(comp.begin(), comp.end(), std::size_t{0});
        if (!kicad_mode) {
            auto find = [&](std::size_t v) {
                while (comp[v] != v) v = comp[v] = comp[comp[v]];
                return v;
            };
            for (std::size_t a = 0; a < nodes; ++a) {
                if (!node_has(a)) continue;
                for (std::size_t b = a + 1; b < nodes; ++b)
                    if (node_has(b) && box_gap(node_box(a), node_box(b)) <= worst) {
                        const std::size_t ra = find(a), rb = find(b);
                        if (ra != rb) comp[std::max(ra, rb)] = std::min(ra, rb);
                    }
            }
            for (std::size_t v = 0; v < nodes; ++v) comp[v] = find(v);
        }

        // A pair is searched on each sheet, within each board outline that holds copper of both
        // (on a panel, each board apart), or unbounded where no outline holds it.
        const std::size_t no = body.outlines.size();
        auto outline_of = [&](const creep::Piece& p) -> std::size_t {
            if (no == 1) return 0;
            const Vec probe = p.poly.size() >= 3 ? p.poly[0] : p.a;
            const auto* o = outline_around(body, probe);
            return o ? static_cast<std::size_t>(o - body.outlines.data()) : no;
        };
        // On a panel: per sheet and net, the outline of each piece, and those the net is in.
        const bool panel = no > 1;
        std::vector<std::vector<std::vector<std::uint32_t>>> piece_outline(panel ? sheets.size() : 0);
        std::vector<std::vector<std::vector<std::uint32_t>>> net_outlines(panel ? sheets.size() : 0);
        if (panel)
            for (std::size_t si = 0; si < sheets.size(); ++si) {
                piece_outline[si].resize(nn);
                net_outlines[si].resize(nn);
                for (std::size_t n = 0; n < nn; ++n) {
                    for (const auto& c : sheets[si].nets[n]) piece_outline[si][n].push_back(static_cast<std::uint32_t>(outline_of(c.piece)));
                    auto& u = net_outlines[si][n];
                    u = piece_outline[si][n];
                    std::sort(u.begin(), u.end());
                    u.erase(std::unique(u.begin(), u.end()), u.end());
                }
            }
        const std::vector<std::uint32_t> whole{static_cast<std::uint32_t>(no == 1 ? 0 : no)};
        auto outlines_of = [&](std::size_t si, std::size_t n) -> const std::vector<std::uint32_t>& { return panel ? net_outlines[si][n] : whole; };

        // The searches, pair by pair (in KiCad's order: by net, then layer), each with the most
        // any rule can ask of it.
        struct Job {
            std::size_t na, nb, sheet, net;  // net: the network, sheet-major by outline
            double target;
            bool floats;  // physical model, na == 0: from net nb to each floating item near it
        };
        std::vector<Job> jobs;
        const std::size_t per_sheet = no + 1;
        std::vector<double> net_limit(sheets.size() * per_sheet, 0);
        auto target_of = [&](const CreepSheet& sheet, std::size_t na, std::size_t nb) {
            double target = 0;
            for (int l : sheet.layers)
                target = std::max(target, conditional ? resolver.bound(Constraint::Creepage, static_cast<int>(na), static_cast<int>(nb), l)
                                                      : creep_placeholder(static_cast<int>(na), static_cast<int>(nb), l).min.value_or(0.0));
            return target;
        };
        auto add_jobs = [&](std::size_t na, std::size_t nb, std::size_t si, double target, bool floats, const std::vector<std::uint32_t>& where) {
            for (std::uint32_t oi : where) {
                const std::size_t ni = si * per_sheet + oi;
                jobs.push_back({na, nb, si, ni, target, floats});
                // KiCad's limit, where a rule has a condition, is the largest creepage any rule
                // asks for, whatever the nets and the layer (testCreepage). The connections KiCad
                // draws between two shapes depend on it (GeneratePaths sifts the shapes by it, and
                // leaves an arc's half width out of that sum), so the network is built with it;
                // a search still stops at what its own pair can be asked.
                net_limit[ni] = kicad_mode && conditional ? worst : std::max(net_limit[ni], target);
            }
        };
        for (std::size_t na = 0; na < nn; ++na) {
            if (!has[na]) continue;
            for (std::size_t nb = na + 1; nb < nn; ++nb) {
                if (!has[nb]) continue;
                if (kicad_mode) {
                    if (box_gap(net_box[na], net_box[nb]) > worst) continue;
                } else if (na == 0) {
                    bool near = false;
                    for (std::size_t g = 0; g < float_box.size() && !near; ++g) near = comp[nn + g] == comp[nb];
                    if (!near) continue;
                } else if (comp[na] != comp[nb]) {
                    continue;
                }
                ++stats.pairs;
                for (std::size_t si = 0; si < sheets.size(); ++si) {
                    const CreepSheet& sheet = sheets[si];
                    if (sheet.nets[na].empty() || sheet.nets[nb].empty()) continue;
                    const double target = target_of(sheet, na, nb);
                    if (target <= 0) continue;
                    if (kicad_mode && box_gap(net_box[na], net_box[nb]) > target) continue;
                    if (!kicad_mode && na == 0) {
                        // The outlines holding both net nb and a floating item it can reach.
                        std::vector<std::uint32_t> where;
                        for (std::size_t k = 0; k < sheet.floats.size(); ++k) {
                            if (comp[nn + sheet_floats[si][k]] != comp[nb]) continue;
                            const std::uint32_t oi = panel ? piece_outline[si][0][sheet.floats[k].first] : whole[0];
                            const auto& mine = outlines_of(si, nb);
                            if (std::find(mine.begin(), mine.end(), oi) != mine.end() && std::find(where.begin(), where.end(), oi) == where.end())
                                where.push_back(oi);
                        }
                        std::sort(where.begin(), where.end());
                        add_jobs(na, nb, si, target, true, where);
                        continue;
                    }
                    std::vector<std::uint32_t> where;
                    const auto &oa = outlines_of(si, na), &ob = outlines_of(si, nb);
                    std::set_intersection(oa.begin(), oa.end(), ob.begin(), ob.end(), std::back_inserter(where));
                    add_jobs(na, nb, si, target, false, where);
                }
            }
        }
        const double thickness = std::max(0.0, board.thickness);
        // One network per sheet and outline, built once at the largest target it serves. Its
        // conductors: each net's copper there (in KiCad's model no net is one more net), and in
        // the physical model each floating item after them.
        // Only the copper a search can use goes in. KiCad's model passes other nets by (and has
        // the layer's track centre lines as barriers), so only the nets searched from or to. The
        // physical one crosses other copper for free, so every conductor chained to those.
        struct Net {
            std::unique_ptr<creep::Network> engine;
            std::vector<std::vector<const CreepCopper*>> members;  // per conductor, its pieces as given
        };
        std::vector<std::vector<std::size_t>> wanted(net_limit.size());
        std::vector<std::vector<std::pair<std::size_t, std::size_t>>> pairs(net_limit.size());  // KiCad's: searched pairs
        for (const Job& j : jobs) {
            if (!j.floats) wanted[j.net].push_back(j.na);
            wanted[j.net].push_back(j.nb);
            if (kicad_mode) pairs[j.net].emplace_back(j.na, j.nb);
        }
        for (auto& w : wanted) {
            std::sort(w.begin(), w.end());
            w.erase(std::unique(w.begin(), w.end()), w.end());
        }
        std::vector<Net> networks(net_limit.size());
        auto network = [&](std::size_t ni) -> const Net& {
            Net& net = networks[ni];
            if (!net.engine) {
                const std::size_t si = ni / per_sheet, oi = ni % per_sheet;
                const CreepSheet& sheet = sheets[si];
                creep::Surface b;
                if (oi < no) b.outline = body.outlines[oi];
                b.obstacles = body.holes;
                b.thickness = thickness;
                b.barriers = sheet.barriers;
                b.kicad = kicad_mode;
                std::vector<char> keep(nn, 0);
                for (std::size_t n : wanted[ni]) keep[n] = 1;
                std::set<std::size_t> groups;
                if (!kicad_mode) {
                    for (std::size_t n : wanted[ni]) groups.insert(comp[n]);
                    for (std::size_t n = 1; n < nn; ++n)
                        if (has[n] && groups.count(comp[n])) keep[n] = 1;
                    keep[0] = 0;
                }
                net.members.assign(nn + sheet.floats.size(), {});
                auto here = [&](std::size_t n, std::size_t i) { return !panel || piece_outline[si][n][i] == oi; };
                for (std::size_t n = 0; n < nn; ++n)
                    if (keep[n])
                        for (std::size_t i = 0; i < sheet.nets[n].size(); ++i)
                            if (here(n, i)) net.members[n].push_back(&sheet.nets[n][i]);
                for (std::size_t k = 0; k < sheet.floats.size(); ++k)
                    if (groups.count(comp[nn + sheet_floats[si][k]]))
                        for (std::size_t i = sheet.floats[k].first; i < sheet.floats[k].second; ++i)
                            if (here(0, i)) net.members[nn + k].push_back(&sheet.nets[0][i]);
                std::vector<std::vector<creep::Piece>> conductors(net.members.size());
                for (std::size_t c = 0; c < conductors.size(); ++c)
                    for (const CreepCopper* m : net.members[c]) conductors[c].push_back(m->piece);
                net.engine = std::make_unique<creep::Network>(b, std::move(conductors), net_limit[ni], std::move(pairs[ni]));
                stats.arcs_unreached += net.engine->kicad_unreached();
            }
            return net;
        };
        // One search from each net on each network to all its partners there (the same answers
        // as one search per pair), then the findings in the jobs' order.
        struct Found {
            creep::Result r;
            const CreepCopper *a = nullptr, *b = nullptr;  // the witnesses, of nets na and nb
        };
        std::vector<Found> results(jobs.size());
        auto witness = [](const Net& net, std::size_t c, int piece) -> const CreepCopper* {
            return piece >= 0 && static_cast<std::size_t>(piece) < net.members[c].size() ? net.members[c][static_cast<std::size_t>(piece)] : nullptr;
        };
        {
            std::map<std::pair<std::size_t, std::size_t>, std::vector<std::size_t>> from;  // (network, net searched from) -> jobs
            for (std::size_t k = 0; k < jobs.size(); ++k) from[{jobs[k].net, jobs[k].floats ? jobs[k].nb : jobs[k].na}].push_back(k);
            std::size_t last = 0;
            for (const auto& [key, ks] : from) {
                if (key.first != last) networks[last] = {};  // done with it: the map is network-major
                last = key.first;
                const Net& net = network(key.first);
                std::vector<std::pair<std::size_t, double>> targets;
                std::vector<std::size_t> which;
                for (std::size_t k : ks)
                    if (!jobs[k].floats) {
                        targets.emplace_back(jobs[k].nb, jobs[k].target);
                        which.push_back(k);
                    }
                if (!targets.empty()) {
                    std::vector<creep::Result> rs = net.engine->shortest(key.second, targets, !kicad_mode);
                    for (std::size_t i = 0; i < which.size(); ++i) {
                        Found& f = results[which[i]];
                        f.a = witness(net, key.second, rs[i].source_piece);
                        f.b = witness(net, targets[i].first, rs[i].target_piece);
                        f.r = std::move(rs[i]);
                    }
                }
                for (std::size_t k : ks) {
                    if (!jobs[k].floats) continue;
                    // From the net to every floating item it can reach: the nearest is the
                    // pair's answer (of equally near ones, the lowest uuid), told from the
                    // floating item's end like every pair with no net.
                    const std::size_t si = key.first / per_sheet;
                    std::vector<std::pair<std::size_t, double>> floats;
                    for (std::size_t g = 0; g < sheets[si].floats.size(); ++g)
                        if (!net.members[nn + g].empty() && comp[nn + sheet_floats[si][g]] == comp[key.second]) floats.emplace_back(nn + g, jobs[k].target);
                    if (floats.empty()) continue;
                    std::vector<creep::Result> rs = net.engine->shortest(key.second, floats, true);
                    std::size_t best = rs.size();
                    for (std::size_t i = 0; i < rs.size(); ++i)
                        if (rs[i].found && (best == rs.size() || rs[i].distance < rs[best].distance)) best = i;
                    if (best == rs.size()) continue;
                    Found& f = results[k];
                    f.a = witness(net, floats[best].first, rs[best].target_piece);
                    f.b = witness(net, key.second, rs[best].source_piece);
                    f.r = std::move(rs[best]);
                    std::reverse(f.r.path.begin(), f.r.path.end());
                    for (auto& st : f.r.path) std::swap(st.from, st.to);
                }
            }
        }
        std::set<std::pair<std::tuple<int, int>, std::tuple<int, int>>> reported;
        std::set<std::tuple<std::size_t, std::size_t, int>> on_layer;  // pairs with a finding from the joined faces, by layer
        for (std::size_t k = 0; k < jobs.size(); ++k) {
            const Job& job = jobs[k];
            const CreepSheet& sheet = sheets[job.sheet];
            ++stats.searches;
            const creep::Result& r = results[k].r;
            if (!r.found || !results[k].a || !results[k].b) continue;
            const CreepCopper& wa = *results[k].a;
            const CreepCopper& wb = *results[k].b;
            // The layer whose rules are asked: the one the path starts and ends on. A path from
            // one outer face to the other is asked what either face asks, whichever is more.
            const int faces = static_cast<int>(sheet.layers.size());
            const int fa = std::clamp(wa.piece.face, 0, faces - 1), fb = std::clamp(wb.piece.face, 0, faces - 1);
            Resolved res;
            int layer = -1;
            double value = 0;
            for (int f : {fa, fb}) {
                const int l = sheet.layers[static_cast<std::size_t>(f)];
                if (l == layer) continue;
                const Resolved q = conditional ? creep_resolve(wa.rkey, wb.rkey, l)
                                               : creep_placeholder(static_cast<int>(job.na), static_cast<int>(job.nb), l);
                if (q.severity == "ignore") continue;
                if (const double v = q.min.value_or(0.0); v > value) {
                    value = v;
                    res = q;
                    layer = l;
                }
            }
            if (value <= 0 || r.distance >= value) continue;
            if (sheet.alone && on_layer.count({job.na, job.nb, layer})) continue;  // already told, from the joined faces
            if (!reported.insert({ref_key(wa.ref), ref_key(wb.ref)}).second) continue;
            if (faces > 1 && fa == fb) on_layer.insert({job.na, job.nb, layer});
            Violation v;
            v.type = vt::kCreepage;
            v.actual = v.gap = r.distance;
            v.required = value;
            v.layer = layer;
            v.pos = r.path.empty() ? Vec{} : r.path.front().from;
            v.items = {wa.ref, wb.ref};
            if (res.rule >= 0) {
                v.rule = res.rule;
                v.rule_severity = res.severity;
            }
            for (const auto& st : r.path) {
                if (v.path.empty()) v.path.push_back(st.from);
                v.path.push_back(st.to);
            }
            out.push_back(std::move(v));
        }
        return stats;
    }

    void keepout_checks(std::vector<Violation>& out) {
        std::vector<std::size_t> keepouts;  // board rule areas first, then footprints', as KiCad
        for (int pass = 0; pass < 2; ++pass)
            for (std::size_t z = 0; z < board.zones.size(); ++z) {
                const Zone& k = board.zones[z];
                if (!k.rule_area || !(k.layers & all_layers()) || (k.footprint >= 0) != (pass == 1)) continue;
                if (k.no_tracks || k.no_vias || k.no_pads || k.no_pours || k.no_footprints) keepouts.push_back(z);
            }
        const bool custom_rules = resolver.has_disallow();
        if (keepouts.empty() && !custom_rules) return;
        index_item_shapes();
        const int nl = nlayers();

        auto report = [&](ItemKind k, int idx, Vec pos, int rule, const std::string& severity, std::string label) {
            Violation v;
            v.type = vt::kNotAllowed;
            v.layer = -1;
            if (k == ItemKind::Track) v.layer = board.tracks[static_cast<std::size_t>(idx)].layer;
            else if (k == ItemKind::Zone && std::popcount(item_layers(k, idx)) == 1) v.layer = lowest_layer(item_layers(k, idx));
            else if (k == ItemKind::Footprint || k == ItemKind::Graphic || k == ItemKind::Text) v.layer = lowest_layer(item_layers(k, idx));
            v.pos = pos;
            v.items = {{k, idx}};
            v.rule = rule;
            v.rule_severity = severity;
            v.rule_label = std::move(label);
            out.push_back(std::move(v));
        };

        // Tracks against keepouts that bar them: every one they cross, as drawn.
        for (std::size_t kz : keepouts) {
            const Zone& k = board.zones[kz];
            if (!k.no_tracks) continue;
            const Polygon& A = outline(kz);
            if (A.empty()) continue;
            for (std::size_t i = 0; i < board.tracks.size(); ++i) {
                const Shape& s = shapes[i];
                if (!(k.layers & s.layers) || !s.box.overlaps(A.box())) continue;
                Closest where;
                if (track_overlaps(s, A, &where)) report(ItemKind::Track, static_cast<int>(i), where.pa, -1, "", keepout_name(kz));
            }
        }

        // The disallow constraint that applies to each item: the last keepout (or custom rule)
        // that bars its kind, shares a layer with it and that it intersects.
        std::map<std::tuple<int, std::uint32_t, std::uint64_t>, std::optional<Resolved>> custom_cache;
        std::vector<int> fp_key;
        if (custom_rules) {
            fp_key.resize(board.footprints.size());
            for (std::size_t f = 0; f < board.footprints.size(); ++f) {
                RuleItem it;
                it.type = RuleItemType::Footprint;
                it.footprint = static_cast<int>(f);
                it.group = board.footprints[f].group;
                it.layers = item_layers(ItemKind::Footprint, static_cast<int>(f));
                it.layer = lowest_layer(it.layers);
                if (!areas.calls.empty()) it.area_class = area_class_of(ItemKind::Footprint, static_cast<int>(f));
                fp_key[f] = intern(it);
            }
        }
        auto key_of = [&](ItemKind k, int idx) {
            const std::size_t i = static_cast<std::size_t>(idx);
            switch (k) {
                case ItemKind::Track: return track_key[i];
                case ItemKind::Via: return via_key[i];
                case ItemKind::Pad: return pad_key[i];
                case ItemKind::Zone: return zone_key[i];
                case ItemKind::Footprint: return fp_key[i];
                case ItemKind::Text: return text_key[i];
                case ItemKind::Graphic: return graphic_key[i];
                case ItemKind::MaskGraphic:
                case ItemKind::Edge: break;
            }
            return edge_key[i];
        };
        auto custom_rule = [&](ItemKind k, int idx, std::uint32_t mask, std::uint64_t layers) -> std::optional<Resolved> {
            if (!custom_rules) return std::nullopt;
            const int key = key_of(k, idx);
            auto ck = std::make_tuple(key, mask, layers);
            auto it = custom_cache.find(ck);
            if (it == custom_cache.end())
                it = custom_cache.emplace(ck, resolver.disallowed(rule_items[static_cast<std::size_t>(key)], mask, layers, nl)).first;
            return it->second;
        };
        auto check = [&](ItemKind k, int idx, std::uint32_t mask) {
            std::uint64_t layers = item_layers(k, idx);
            std::uint64_t rule_layers = layers;  // a footprint's courtyards put it on their side
            std::uint64_t custom_layers = layers;
            if (k == ItemKind::Footprint) {
                if (!courtyard(static_cast<std::size_t>(idx), 0).empty()) {
                    rule_layers |= layer_bit(0);
                    custom_layers |= ConstraintResolver::kFront;
                }
                if (!courtyard(static_cast<std::size_t>(idx), 1).empty()) {
                    rule_layers |= layer_bit(nl - 1);
                    custom_layers |= ConstraintResolver::kBack;
                }
            }
            if (std::optional<Resolved> r = custom_rule(k, idx, mask, custom_layers)) {
                if (r->severity != "ignore") report(k, idx, item_pos(k, idx), r->rule, r->severity, rule_label(r->rule));
                return;
            }
            if (k == ItemKind::Track) return;  // tracks against keepouts: above
            BBox box{};
            bool boxed = false;
            for (auto kz = keepouts.rbegin(); kz != keepouts.rend(); ++kz) {
                const Zone& z = board.zones[*kz];
                const std::uint32_t flags = (z.no_tracks ? disallow::kTracks : 0u) | (z.no_vias ? disallow::kVias : 0u) |
                                            (z.no_pads ? disallow::kPads : 0u) | (z.no_pours ? disallow::kZones : 0u) |
                                            (z.no_footprints ? disallow::kFootprints : 0u);
                if (!(flags & mask)) continue;
                if (k == ItemKind::Footprint && z.footprint == idx) continue;  // its own keepout
                if (!(z.layers & rule_layers)) continue;
                const std::uint64_t common = z.layers & layers;
                if (!common) continue;
                if (!boxed) {
                    box = item_box(k, idx);
                    boxed = true;
                }
                const Polygon& A = outline(*kz);
                if (A.empty() || box.minx > box.maxx || !A.box().overlaps(box)) continue;
                bool hit = false;
                if (k == ItemKind::Footprint) {
                    hit = collides_area(k, idx, -1, *kz, true);
                } else {
                    for (std::uint64_t r = common; r && !hit; r &= r - 1) hit = collides_area(k, idx, std::countr_zero(r), *kz, true);
                }
                if (hit) {
                    report(k, idx, item_pos(k, idx), -1, "", keepout_name(*kz));
                    return;
                }
            }
        };
        if (custom_rules)
            for (std::size_t i = 0; i < board.tracks.size(); ++i) check(ItemKind::Track, static_cast<int>(i), disallow::kTracks);
        for (std::size_t i = 0; i < board.vias.size(); ++i) check(ItemKind::Via, static_cast<int>(i), via_kind(board.vias[i]));
        for (std::size_t i = 0; i < board.pads.size(); ++i) check(ItemKind::Pad, static_cast<int>(i), disallow::kPads);
        for (std::size_t i = 0; i < board.zones.size(); ++i) {
            const Zone& z = board.zones[i];
            if (z.rule_area || !(z.layers & all_layers())) continue;
            check(ItemKind::Zone, static_cast<int>(i), z.teardrop ? disallow::kTracks : disallow::kZones);
        }
        for (std::size_t i = 0; i < board.footprints.size(); ++i) check(ItemKind::Footprint, static_cast<int>(i), disallow::kFootprints);
        // Graphics and holes: only custom rules disallow them (keepouts never do).
        if (custom_rules) {
            for (std::size_t i = 0; i < text_key.size(); ++i)
                if (text_key[i] >= 0) check(ItemKind::Text, static_cast<int>(i), disallow::kTexts);
            for (std::size_t i = 0; i < board.graphics.size(); ++i) check(ItemKind::Graphic, static_cast<int>(i), disallow::kGraphics);
            for (std::size_t i = 0; i < board.vias.size(); ++i)
                if (auto r = custom_rule(ItemKind::Via, static_cast<int>(i), disallow::kHoles, item_layers(ItemKind::Via, static_cast<int>(i))))
                    if (r->severity != "ignore") report(ItemKind::Via, static_cast<int>(i), board.vias[i].at, r->rule, r->severity, rule_label(r->rule));
            for (std::size_t i = 0; i < board.pads.size(); ++i) {
                if (!board.pads[i].has_hole()) continue;
                if (auto r = custom_rule(ItemKind::Pad, static_cast<int>(i), disallow::kHoles, item_layers(ItemKind::Pad, static_cast<int>(i))))
                    if (r->severity != "ignore") report(ItemKind::Pad, static_cast<int>(i), board.pads[i].at, r->rule, r->severity, rule_label(r->rule));
            }
        }
    }

    // ---- zones ----

    Shape zone_shape(std::size_t zi) const {
        const Zone& z = board.zones[zi];
        Shape s;
        s.src = ItemKind::Zone;
        s.src_index = static_cast<int>(zi);
        s.item = static_cast<int>(zi);
        s.net = z.net;
        s.layers = z.layers;
        s.rkey = zone_key[zi];
        return s;
    }

    // How far beyond a zone fill the zone tests must look.
    double zone_margin() const {
        double m = std::max(rules.max_distance(), max_override());
        for (const auto& z : board.zones) m = std::max(m, z.clearance.value_or(0.0));
        return m + kEps;
    }

    void zone_violation(const char* type, double gap, const Requirement& req, int layer, const Closest& c, ItemRef ra, ItemRef rb,
                        std::vector<Violation>& out) const {
        Violation v;
        v.type = type;
        v.actual = std::max(0.0, gap);
        v.gap = gap;
        v.required = req.value;
        v.layer = layer;
        v.pos = (c.pa + c.pb) * 0.5;
        const bool swapped = ref_key(rb) < ref_key(ra);
        if (swapped) std::swap(ra, rb);
        v.items = {ra, rb};
        if (std::string_view(type) == vt::kEdgeClearance) v.outline = swapped ? 1 : 0;  // ra was the outline piece
        tag(v, req);
        out.push_back(std::move(v));
    }

    // An item (or an outline piece) against one filled polygon of a zone, as KiCad's
    // testItemAgainstZone and its edge clearance test do: clearance only (an item over a pour
    // is a clearance violation with nothing to spare), never against the zone's own net.
    void test_zone(const Shape& s, std::size_t zi, const ZoneFill& f, std::vector<Violation>& out, ResolveCache& cache) const {
        const Zone& z = board.zones[zi];
        const Shape zs = zone_shape(zi);
        CoreShape fill;
        fill.poly = &f.poly;
        const std::uint64_t on = std::uint64_t{1} << f.layer;
        auto limit = [&](double required) { return std::max(0.0, required - rules.epsilon); };
        Requirement req;
        const char* type = nullptr;
        if (s.kind == SKind::Edge) {
            req = requirement(Constraint::EdgeClearance, zs, &s, 0, cache, [&] { return rules.edge_clearance; });  // no layer, as above
            if (req.skip) return;
            type = vt::kEdgeClearance;
        } else if (s.kind == SKind::Copper || s.kind == SKind::Hole) {
            if (!(s.layers & on)) return;
            // A pad's hole goes through the board, but KiCad tests it against zones only on
            // the pad's own layers.
            if (s.kind == SKind::Hole && s.src == ItemKind::Pad && !(board.pads[static_cast<std::size_t>(s.src_index)].layers & on)) return;
            if (z.net != 0 && s.net == z.net) return;
            if (s.src == ItemKind::Graphic && s.unconnected && (tied(s, z.net) || tied_to_zone(s, z.net))) return;
            if (s.kind == SKind::Copper) {
                req = requirement(Constraint::Clearance, s, &zs, on, cache,
                                  [&] { return std::max(pair_clearance(s, zs), z.clearance.value_or(0.0)); });
                type = vt::kClearance;
            } else {
                req = requirement(Constraint::HoleClearance, s, &zs, on, cache, [&] { return rules.hole_clearance; });
                type = vt::kHoleClearance;
            }
            if (req.skip || req.value <= 0) return;
        } else {
            return;
        }
        const double lim = limit(req.value);
        Closest c;
        double gap = 0;
        if (const auto ring = s.kind == SKind::Copper ? kicad_ring_gap(s, fill, lim) : std::nullopt) {
            c = ring->c;
            gap = ring->gap;
        } else {
            c = closest_cores(s, fill, lim + s.r + 1);
            gap = c.dist - s.r;
        }
        // A zone's fill measures from its outline (see collides()).
        if (std::abs(gap) <= kTouch ? !(lim > 0 || !adds_radius(s)) : gap >= lim) return;
        zone_violation(type, gap, req, f.layer, c, ref_of(s, first_edge), {ItemKind::Zone, static_cast<int>(zi)}, out);
    }

    // The smallest distance between the edges of two polygons (not counting one inside the
    // other), or at least `limit`.
    static Closest edge_distance(const Polygon& a, const Polygon& b, double limit) {
        Closest best{limit, {}, {}};
        std::vector<std::uint32_t> near;
        const BBox& bb = b.box();
        for (std::size_t i = 0; i < a.edge_count(); ++i) {
            BBox e = segment_box(a.edge_a(i), a.edge_b(i), best.dist);
            if (!e.overlaps(bb)) continue;
            near.clear();
            b.edges_near(e, near);
            for (std::uint32_t j : near) {
                Closest c = closest_segments(a.edge_a(i), a.edge_b(i), b.edge_a(j), b.edge_b(j));
                if (c.dist < best.dist) best = c;
            }
        }
        return best;
    }

    // Zones against zones (testZonesToZones, testTeardropClearances).
    void zone_pairs(std::vector<Violation>& out, ResolveCache& cache) const {
        const int nl = static_cast<int>(board.copper_layers.size());
        for (int layer = 0; layer < nl && layer < 64; ++layer) {
            const std::uint64_t on = std::uint64_t{1} << layer;
            std::vector<std::pair<std::size_t, const ZoneFill*>> fills;
            for (std::size_t zi = 0; zi < board.zones.size(); ++zi) {
                const Zone& z = board.zones[zi];
                if (z.rule_area || !(z.layers & on)) continue;
                for (const auto& f : z.fills)
                    if (f.layer == layer) fills.emplace_back(zi, &f);
            }
            const double margin = zone_margin();
            for (std::size_t i = 0; i < fills.size(); ++i)
                for (std::size_t j = i + 1; j < fills.size(); ++j) {
                    const std::size_t za = fills[i].first, zb = fills[j].first;
                    if (za == zb) continue;
                    const Zone& a = board.zones[za];
                    const Zone& b = board.zones[zb];
                    const BBox& ba = fills[i].second->poly.box();
                    const BBox& bb = fills[j].second->poly.box();
                    const bool teardrop = a.teardrop || b.teardrop;
                    // KiCad compares two pours only when their fills' boxes meet (no margin); a
                    // teardrop like an item, within the largest clearance.
                    const double grow = teardrop ? margin : 0;
                    if (!BBox{ba.minx - grow, ba.miny - grow, ba.maxx + grow, ba.maxy + grow}.overlaps(bb)) continue;
                    if (teardrop) {
                        if (a.net != 0 && b.net != 0 && a.net == b.net) continue;
                        if (!a.teardrop && a.net != 0 && b.net == a.net) continue;
                        if (!b.teardrop && b.net != 0 && a.net == b.net) continue;
                    } else if (a.net == b.net) {
                        continue;  // the same net: they may overlap (KiCad's "zones intersect" is its own test)
                    }
                    const Shape sa = zone_shape(za), sb = zone_shape(zb);
                    Requirement req = requirement(Constraint::Clearance, sa, &sb, on, cache, [&] {
                        return std::max({copper_clearance(a.net, b.net), a.clearance.value_or(0.0), b.clearance.value_or(0.0)});
                    });
                    if (req.skip || req.value <= 0) continue;
                    if (teardrop) {
                        // A teardrop is tested like a track: overlap counts, with the epsilon.
                        const double lim = std::max(0.0, req.value - rules.epsilon);
                        Closest c = closest_polygons(fills[i].second->poly, fills[j].second->poly, lim + 1);
                        if (c.dist >= lim) continue;
                        zone_violation(vt::kClearance, c.dist, req, layer, c, {ItemKind::Zone, static_cast<int>(za)},
                                       {ItemKind::Zone, static_cast<int>(zb)}, out);
                    } else {
                        // Pours: only their edges are compared, against the full clearance.
                        Closest c = edge_distance(fills[i].second->poly, fills[j].second->poly, req.value);
                        if (c.dist >= req.value) continue;
                        zone_violation(vt::kClearance, c.dist, req, layer, c, {ItemKind::Zone, static_cast<int>(za)},
                                       {ItemKind::Zone, static_cast<int>(zb)}, out);
                    }
                }
        }
    }

    // KiCad evaluates both orders. Rounding the intersection can give a different
    // angle for each order. Keep the order of the tracks in each finding.
    std::size_t track_angle_checks(std::vector<Violation>& out, ResolveCache& cache) const {
        if (rules.severity(vt::kTrackAngle) == "ignore") return 0;  // KiCad doesn't run it
        std::size_t undecided = 0;
        std::optional<PadFinder> pads;  // made for the first joint at a wrong angle
        for (const auto& [i, j] : flash.track_links) {
            const Track& a = board.tracks[static_cast<std::size_t>(i)];
            const Track& b = board.tracks[static_cast<std::size_t>(j)];
            if (a.arc || b.arc) continue;
            bool unsure = false;
            for (int turn = 0; turn < 2; ++turn) {
                const int first = turn ? j : i, second = turn ? i : j;
                const Resolved& r = resolved(Constraint::TrackAngle, track_key[static_cast<std::size_t>(first)],
                                             track_key[static_cast<std::size_t>(second)], a.layer, cache);
                if (r.severity == "ignore" || (!r.min && !r.max)) continue;
                if (!joint_in_reach(a) || !joint_in_reach(b)) {
                    unsure = true;
                    continue;
                }
                const std::optional<TrackJoint> joint = turn ? track_joint(b, a) : track_joint(a, b);
                if (!joint) continue;
                double required = 0;
                // When both bounds fail, KiCad records the maximum last.
                if (r.max && joint->angle > *r.max) required = *r.max;
                else if (r.min && joint->angle < *r.min) required = *r.min;
                else continue;
                if (!pads) pads.emplace(board, rules.max_error);
                const PadHit hit = pads->at(joint->at, a.layer);
                if (hit == PadHit::Yes) continue;
                if (hit == PadHit::Unsure) {
                    unsure = true;
                    continue;
                }
                Violation v;
                v.type = vt::kTrackAngle;
                v.actual = v.gap = joint->angle;
                v.required = required;
                v.layer = a.layer;
                v.pos = {static_cast<double>(joint->at.x), static_cast<double>(joint->at.y)};
                v.items = {{ItemKind::Track, first}, {ItemKind::Track, second}};
                Requirement q;
                q.res = &r;
                tag(v, q);
                out.push_back(std::move(v));
            }
            if (unsure) ++undecided;
        }
        return undecided;
    }

    // KiCad 10.0.9 uses a separate index per face. A silk item can meet
    // another silk item, a mask aperture, or an edge. It has no copper net.
    enum class SurfaceRole { Silk, Mask, Edge, Target };
    struct SurfaceItem {
        ItemRef ref;
        RuleItem rule;
        SurfaceRole role;
        int layer;
        bool graphic;
        int target_order = 0;  // KiCad layerPairs order: 0 silk, 1 mask, 2..8 extra targets
    };

    static std::int32_t clamp_nm(double v) {
        if (!std::isfinite(v)) return 0;
        const double clamped = std::clamp(std::round(v), -2000000000.0, 2000000000.0);
        return static_cast<std::int32_t>(clamped);
    }

    static polyset::Point to_ps_pt(Vec v) {
        return {clamp_nm(v.x), clamp_nm(v.y)};
    }

    static int mask_circle_segs(std::int32_t radius, std::int32_t max_err, int min_segs) {
        const double r = std::max(1.0, static_cast<double>(radius));
        const double e = std::max(1.0, static_cast<double>(max_err));
        double step = 180.0 / std::numbers::pi * std::acos(std::max(0.0, 1.0 - e / r)) * 2.0;
        step = std::isnan(step) ? 45.0 : std::min(45.0, step);
        const int n = std::max(min_segs, static_cast<int>(std::round(360.0 / step)));
        return ((n + 7) / 8) * 8;
    }

    static std::int32_t circle_outside_corr(std::int32_t radius, int segs) {
        const double alpha = std::numbers::pi / segs;
        return static_cast<std::int32_t>(std::llround(std::abs(radius * (1.0 - 1.0 / std::cos(alpha)))));
    }

    // KiCad's TransformCircleToPolygon(..., ERROR_OUTSIDE). When allow_negative is set,
    // a negative radius keeps KiCad's rotated-vector polygon with positive outside correction.
    static void append_mask_circle(polyset::PolySet& out, Vec centre, std::int32_t radius, std::int32_t max_err,
                                   int min_segs = 8, bool allow_negative = false) {
        if (radius == 0 || (!allow_negative && radius < 0)) return;
        const int segs = mask_circle_segs(radius, max_err, min_segs);
        const std::int32_t eff = radius + circle_outside_corr(radius, segs);
        const double r = static_cast<double>(eff);
        const double delta = 360.0 / segs;
        polyset::Ring ring;
        ring.reserve(static_cast<std::size_t>(segs));
        for (int k = 0; k < segs; ++k) {
            const Vec p = rotate_board({r, 0}, (k + 0.5) * delta) + centre;
            ring.push_back(to_ps_pt(p));
        }
        out.push_back({std::move(ring), {}});
    }

    // KiCad's TransformOvalToPolygon(..., ERROR_OUTSIDE).
    static void append_mask_oval(polyset::PolySet& out, Vec a, Vec b, std::int32_t half_w, std::int32_t max_err,
                                 int min_segs = 8) {
        if (half_w <= 0) return;
        Vec startp = a, endp = b - a;
        if (endp.x < 0) {
            startp = b;
            endp = a - b;
        }
        const double seg_len = std::round(length(endp));
        if (seg_len <= 0) {
            append_mask_circle(out, startp, half_w, max_err, min_segs);
            return;
        }
        const int segs = mask_circle_segs(half_w, max_err, min_segs);
        const double r = static_cast<double>(half_w + circle_outside_corr(half_w, segs));
        const double delta = 360.0 / segs;
        polyset::Ring cap;
        cap.push_back(to_ps_pt({seg_len, r}));
        for (double ang = delta / 2; ang < 180.0 - 1e-9; ang += delta) {
            Vec p = rotate_board({0, r}, ang);
            p.x += seg_len;
            cap.push_back(to_ps_pt(p));
        }
        cap.push_back(to_ps_pt({seg_len, -r}));
        cap.push_back(to_ps_pt({0, -r}));
        for (double ang = delta / 2; ang < 180.0 - 1e-9; ang += delta) cap.push_back(to_ps_pt(rotate_board({0, -r}, ang)));
        cap.push_back(to_ps_pt({0, r}));
        const std::int32_t lim = static_cast<std::int32_t>(std::llround(r)) + 2;
        const std::int32_t len_i = static_cast<std::int32_t>(std::llround(seg_len));
        polyset::Ring bbox{{-lim, half_w}, {-lim, -half_w}, {len_i + lim, -half_w}, {len_i + lim, half_w}};
        polyset::PolySet clipped = polyset::combine(polyset::Op::Intersection, {{std::move(cap), {}}}, {{std::move(bbox), {}}});
        const double rad = std::atan2(endp.y, endp.x);
        const double cs = std::cos(rad), sn = std::sin(rad);
        for (auto& reg : clipped) {
            for (auto& pt : reg.outline) {
                const double rx = pt.x * cs - pt.y * sn + startp.x;
                const double ry = pt.x * sn + pt.y * cs + startp.y;
                pt = to_ps_pt({rx, ry});
            }
            if (reg.outline.size() >= 3) out.push_back(std::move(reg));
        }
    }

    static void append_mask_arc(polyset::PolySet& out, const Arc& arc, std::int32_t half_w, std::int32_t max_err) {
        if (half_w <= 0) return;
        const bool is_full = arc.sweep >= 2 * std::numbers::pi - 1e-9;
        const double span = is_full ? 2 * std::numbers::pi : arc.sweep;
        const double deg = span * 180.0 / std::numbers::pi;
        const double r = std::max(1.0, arc.r);
        const double e = std::max(1.0, static_cast<double>(max_err));
        double step = 180.0 / std::numbers::pi * std::acos(std::max(0.0, 1.0 - e / r)) * 2.0;
        step = std::isnan(step) ? 45.0 : std::min(45.0, step);
        const int segs = std::max(2, static_cast<int>(std::round(std::abs(deg) / step)));
        Vec prev = is_full ? Vec{arc.c.x + arc.r, arc.c.y} : arc.s;
        for (int k = 1; k <= segs; ++k) {
            Vec next;
            if (k == segs && !is_full) {
                next = arc.e;
            } else {
                const double a = (is_full ? 0.0 : arc.a0) + span * (static_cast<double>(k) / segs);
                next = {arc.c.x + arc.r * std::cos(a), arc.c.y + arc.r * std::sin(a)};
            }
            append_mask_oval(out, prev, next, half_w, max_err, 8);
            prev = next;
        }
    }

    static void append_mask_pad_copper(polyset::PolySet& out, const PadCopper& pc, std::int32_t clr,
                                       std::int32_t max_err, int min_segs = 8) {
        auto add_part = [&](polyset::PolySet& dst, const PadPart& p, std::int32_t c) {
            const std::int32_t pr = static_cast<std::int32_t>(std::llround(p.radius));
            if (p.poly >= 0) {
                const auto& poly = pc.polys[static_cast<std::size_t>(p.poly)];
                if (poly.rings().empty()) return;
                polyset::Region reg;
                for (const Vec& v : poly.rings()[0]) reg.outline.push_back(to_ps_pt(v));
                for (std::size_t r = 1; r < poly.rings().size(); ++r) {
                    polyset::Ring hole;
                    for (const Vec& v : poly.rings()[r]) hole.push_back(to_ps_pt(v));
                    if (hole.size() >= 3) reg.holes.push_back(std::move(hole));
                }
                if (reg.outline.size() < 3) return;
                const std::int32_t total = pr + c;
                if (total == 0) {
                    dst.push_back(std::move(reg));
                } else {
                    for (auto& g : polyset::offset({std::move(reg)}, total, polyset::Join::Round, max_err))
                        dst.push_back(std::move(g));
                }
            } else if (p.curved) {
                append_mask_arc(dst, p.geom, pr + c, max_err);
            } else if (p.a.x == p.b.x && p.a.y == p.b.y) {
                append_mask_circle(dst, p.a, pr + c, max_err, min_segs);
            } else {
                append_mask_oval(dst, p.a, p.b, pr + c, max_err, min_segs);
            }
        };
        if (clr >= 0 || pc.parts.size() <= 1) {
            for (const PadPart& p : pc.parts) add_part(out, p, clr);
            return;
        }
        polyset::PolySet base;
        for (const PadPart& p : pc.parts) add_part(base, p, 0);
        if (base.empty()) return;
        base = polyset::unite(base);
        for (auto& g : polyset::offset(base, clr, polyset::Join::Round, max_err)) out.push_back(std::move(g));
    }

    // Mirror EDA_SHAPE::TransformShapeToPolygon(aBuffer, clr, max_err, ERROR_OUTSIDE)
    // (common/eda_shape.cpp:2525-2665). Filled sharp rectangles and polygons keep their
    // unshrunk interior when width <= 0; filled circles and rounded rectangles shrink.
    static void append_mask_graphic(polyset::PolySet& out, const CopperGraphic& g, std::int32_t clr,
                                    std::int32_t max_err) {
        const GraphicGeom& s = g.geom;
        const std::int64_t stroke_w = std::llround(s.width);
        const std::int64_t width = stroke_w + 2LL * clr;
        const std::int32_t half_w =
            static_cast<std::int32_t>(std::clamp<std::int64_t>(width / 2, -500000000LL, 500000000LL));

        if (s.filled && s.shape == GraphicShape::Rect && s.corner_radius <= 0 && s.pts.size() >= 2) {
            const Vec& a = s.pts[0];
            const Vec& b = s.pts[1];
            const std::array<Vec, 4> pts = {a, {b.x, a.y}, b, {a.x, b.y}};
            polyset::Ring ring;
            for (const Vec& v : pts) ring.push_back(to_ps_pt(v));
            out.push_back({std::move(ring), {}});
            if (width > 0) {
                for (std::size_t k = 0; k < 4; ++k)
                    append_mask_oval(out, pts[k], pts[(k + 1) % 4], half_w, max_err, 8);
            }
            return;
        }
        if (s.filled && s.shape == GraphicShape::Poly && s.pts.size() >= 3) {
            polyset::Ring ring;
            ring.reserve(s.pts.size());
            for (const Vec& v : s.pts) ring.push_back(to_ps_pt(v));
            polyset::Region reg{std::move(ring), {}};
            if (width > 0) {
                const std::int32_t inflate =
                    static_cast<std::int32_t>(std::min<std::int64_t>(width / 2 + max_err, 500000000LL));
                for (auto& p : polyset::offset({std::move(reg)}, inflate, polyset::Join::Round, max_err))
                    out.push_back(std::move(p));
            } else {
                out.push_back(std::move(reg));
            }
            return;
        }
        if (s.filled && s.shape == GraphicShape::Circle && s.pts.size() >= 2) {
            const std::int64_t r = std::llround(length(s.pts[1] - s.pts[0]));
            const std::int32_t rad = static_cast<std::int32_t>(std::clamp<std::int64_t>(r + half_w, -500000000LL, 500000000LL));
            append_mask_circle(out, s.pts[0], rad, max_err, 8, true);
            return;
        }
        if (s.filled && s.shape == GraphicShape::Rect && s.corner_radius > 0 && s.pts.size() >= 2) {
            const Vec a = s.pts[0], b = s.pts[1];
            const double most = std::trunc(std::min(std::abs(b.x - a.x), std::abs(b.y - a.y)) / 2.0);
            if (half_w < 0) {
                const Vec c = (a + b) * 0.5;
                const double sx = std::max(1.0, std::abs(b.x - a.x) * 0.5 + static_cast<double>(half_w));
                const double sy = std::max(1.0, std::abs(b.y - a.y) * 0.5 + static_cast<double>(half_w));
                const double cr =
                    std::clamp(std::min(s.corner_radius, most) + static_cast<double>(half_w), 0.0, std::min(sx, sy));
                const Vec p0{c.x - sx, c.y - sy}, p1{c.x + sx, c.y + sy};
                const auto pts = cr > 0 ? round_rect_outline(p0, p1, cr, static_cast<double>(max_err))
                                        : std::vector<Vec>{p0, {p1.x, p0.y}, p1, {p0.x, p1.y}};
                polyset::Ring ring;
                ring.reserve(pts.size());
                for (const Vec& v : pts) ring.push_back(to_ps_pt(v));
                if (ring.size() >= 3) out.push_back({std::move(ring), {}});
                return;
            }
            const double cr = std::clamp(s.corner_radius, 0.0, most);
            const auto pts = round_rect_outline(a, b, cr, static_cast<double>(max_err));
            polyset::Ring ring;
            ring.reserve(pts.size());
            for (const Vec& v : pts) ring.push_back(to_ps_pt(v));
            if (ring.size() >= 3) {
                if (half_w == 0) {
                    out.push_back({std::move(ring), {}});
                } else {
                    for (auto& p : polyset::offset({{std::move(ring), {}}}, half_w, polyset::Join::Round, max_err))
                        out.push_back(std::move(p));
                }
            }
            return;
        }
        // Unfilled graphics (lines, arcs, curves, unfilled circles/rects/polys): each part is
        // a stroke or arc of half-width s.width / 2, expanded or shrunk directly to half_w.
        for (const PadPart& p : g.copper.parts) {
            if (p.curved) append_mask_arc(out, p.geom, half_w, max_err);
            else if (p.a.x == p.b.x && p.a.y == p.b.y) append_mask_circle(out, p.a, half_w, max_err, 8);
            else append_mask_oval(out, p.a, p.b, half_w, max_err, 8);
        }
    }

    // Build KiCad's healed solder mask polygon for one face when solder_mask_min_width > 0
    // (DRC_TEST_PROVIDER_SOLDER_MASK::buildRTrees).
    std::vector<Polygon> healed_mask_polygons(bool back) const {
        if (!std::isfinite(board.mask_min_width) || board.mask_min_width <= 0 || !nlayers()) return {};
        const std::int32_t half_web =
            static_cast<std::int32_t>(std::clamp<long long>(std::llround(board.mask_min_width) / 2, 0LL, 500000000LL));
        const int mask = layer_index(back ? "B.Mask" : "F.Mask");
        if (mask < 0) return {};
        const int copper = back ? nlayers() - 1 : 0;
        const int last_cu = nlayers() - 1;
        const std::int32_t max_err = static_cast<std::int32_t>(std::max<long long>(1, std::llround(rules.max_error)));
        polyset::PolySet raw;

        for (const Pad& p : board.pads) {
            if (!p.mask[back] || p.copper.empty()) continue;
            const double exp = p.mask_expansion(copper);
            const std::int32_t clr = half_web + static_cast<std::int32_t>(std::llround(exp));
            append_mask_pad_copper(raw, p.copper_on(copper), clr, max_err, 16);
        }
        for (const Via& v : board.vias) {
            if (v.tented[back] || (back ? v.layer_to != last_cu : v.layer_from != 0)) continue;
            const std::int32_t vs = static_cast<std::int32_t>(std::llround(v.size));
            const std::int32_t exp = std::max(static_cast<std::int32_t>(std::llround(board.mask_margin)), -vs / 2);
            append_mask_circle(raw, v.at, vs / 2 + half_web + exp, max_err, 8);
        }
        for (const Track& t : board.tracks) {
            if (t.layer != copper || !t.mask) continue;
            const std::int32_t clr = half_web + static_cast<std::int32_t>(std::llround(t.mask_margin));
            const std::int32_t hw = static_cast<std::int32_t>(std::llround(half_of(t.width))) + clr;
            if (t.curved) append_mask_arc(raw, t.geom, hw, max_err);
            else append_mask_oval(raw, t.a, t.b, hw, max_err, 8);
        }
        for (const CopperGraphic& g : board.mask_graphics) {
            if (g.layer != mask) continue;
            const std::int32_t clr = half_web + static_cast<std::int32_t>(std::llround(g.mask_margin));
            append_mask_graphic(raw, g, clr, max_err);
        }
        for (const CopperGraphic& g : board.graphics) {
            if (g.layer != copper || !g.mask) continue;
            const std::int32_t clr = half_web + static_cast<std::int32_t>(std::llround(g.mask_margin));
            append_mask_graphic(raw, g, clr, max_err);
        }
        for (const Text& t : board.texts) {
            if (t.layer != mask) continue;
            if (t.kind == Text::Box && !t.mask_box.empty()) {
                polyset::Ring ring;
                for (const Vec& v : t.mask_box) ring.push_back(to_ps_pt(v));
                raw.push_back({std::move(ring), {}});
                if (t.mask_box_border >= 0) {
                    const std::int32_t hw = static_cast<std::int32_t>(std::llround(half_of(t.mask_box_border))) + half_web;
                    for (std::size_t k = 0; k < t.mask_box.size(); ++k)
                        append_mask_oval(raw, t.mask_box[k], t.mask_box[(k + 1) % t.mask_box.size()], hw, max_err, 8);
                }
            } else {
                for (const TextStroke& st : t.strokes)
                    append_mask_oval(raw, st.a, st.b, static_cast<std::int32_t>(std::llround(st.radius)) + half_web, max_err, 8);
            }
        }
        if (raw.empty()) return {};
        polyset::PolySet united = polyset::simplify(std::move(raw));
        polyset::PolySet healed =
            half_web > 0 ? polyset::offset(united, -half_web, polyset::Join::Square, max_err) : std::move(united);
        std::vector<Polygon> out;
        out.reserve(healed.size());
        auto to_ring = [](const polyset::Ring& r) {
            std::vector<Vec> v;
            v.reserve(r.size());
            for (polyset::Point p : r) v.push_back({static_cast<double>(p.x), static_cast<double>(p.y)});
            return v;
        };
        for (const auto& reg : healed) {
            if (reg.outline.size() < 3) continue;
            std::vector<std::vector<Vec>> rings;
            rings.reserve(1 + reg.holes.size());
            rings.push_back(to_ring(reg.outline));
            for (const auto& h : reg.holes)
                if (h.size() >= 3) rings.push_back(to_ring(h));
            out.emplace_back(std::move(rings));
        }
        return out;
    }

    int layer_index(std::string_view name) const {
        for (std::size_t i = 0; i < board.other_layers.size(); ++i)
            if (board.other_layers[i].first == name) return nlayers() + static_cast<int>(i);
        return -1;
    }

    // SHAPE_ARC::NearestPoints. A projection inside the other arc's
    // sweep replaces the previous pair even when it is farther away.
    // After these projections KiCad compares circle intersections and
    // the points on the line through the centres.
    static Closest silk_arcs(const Arc& a, const Arc& b) {
        Closest best{kNoLimit, {}, {}};
        auto take = [&](Vec p, Vec q) {
            const double d = length(p - q);
            if (d < best.dist) best = {d, p, q};
        };
        for (Vec p : {a.s, a.e})
            for (Vec q : {b.s, b.e}) take(p, q);
        const Vec centres = b.c - a.c;
        const double d = length(centres);
        const bool same = d == 0 || d < std::round(std::min(a.r, b.r) / 1000);
        if (best.dist == 0) return best;
        for (Vec p : {a.s, a.e}) {
            if (!angle_in(b, p)) continue;
            best = closest_point_arc(p, b);
            if (same || best.dist == 0) return best;
        }
        for (Vec q : {b.s, b.e}) {
            if (!angle_in(a, q)) continue;
            best = closest_point_arc(q, a);
            std::swap(best.pa, best.pb);
            if (same || best.dist == 0) return best;
        }
        if (same) return best;
        if (const Closest c = closest_arcs(a, b); c.dist == 0) return c;

        const bool inside = d < std::abs(a.r - b.r);
        const Vec p = a.c + centres * ((inside && a.r < b.r ? -a.r : a.r) / d);
        const Vec q = b.c + centres * ((inside && b.r < a.r ? b.r : -b.r) / d);
        const bool on_a = angle_in(a, p), on_b = angle_in(b, q);
        if (on_a && on_b) take(p, q);
        else if (on_b) {
            for (Vec end : {a.s, a.e}) take(end, q);
        } else if (on_a) {
            for (Vec end : {b.s, b.e}) take(p, end);
        }
        return best;
    }

    static RingGap silk_gap(const Shape& a, const Shape& b, bool edge, double limit) {
        if (a.curved && b.curved) {
            const Closest c = silk_arcs(a.arc, b.arc);
            return {c, c.dist - a.r - b.r};
        }
        if (!edge || a.curved) {
            if (const auto ring = kicad_ring_gap(a, b, limit)) {
                // SHAPE_ARC::NearestPoints(SHAPE_RECT) measures the two
                // returned points again after moving one by half the
                // stroke. Only a centre-line crossing returns equal points.
                if ((a.rect || b.rect) && ring->c.dist > 0) return {ring->c, std::abs(ring->gap)};
                return *ring;
            }
        }
        const Closest c = closest(a, b);
        return {c, c.dist - a.r - b.r};
    }

    // GetEffectiveShape on a mask layer uses the padstack's outer shape.
    // Only tracks and arcs add the mask margin here. KiCad uses expanded
    // pad and via polygons in its separate positive mask web width test.
    void silk_face(unsigned side, const Polygon& outline, std::size_t outer_count, std::vector<Violation>& out) {
        using Role = SurfaceRole;
        const bool back = side == 2;
        const int silk = layer_index(back ? "B.SilkS" : "F.SilkS");
        const int mask = layer_index(back ? "B.Mask" : "F.Mask");
        const int copper = back ? nlayers() - 1 : 0;
        const int margin = layer_index("Margin");
        const int cuts = layer_index("Edge.Cuts");
        const int adhes = layer_index(back ? "B.Adhes" : "F.Adhes");
        const int paste = layer_index(back ? "B.Paste" : "F.Paste");
        const int crtyd = layer_index(back ? "B.CrtYd" : "F.CrtYd");
        const int fab = layer_index(back ? "B.Fab" : "F.Fab");
        if (silk < 0) return;
        const bool custom_silk = resolver.has_custom(Constraint::SilkClearance);
        auto target_order_for = [&](int l) {
            if (l == silk) return 0;
            if (l == mask) return 1;
            if (l == adhes) return 2;
            if (l == paste) return 3;
            if (l == crtyd) return 4;
            if (l == fab) return 5;
            if (l == copper) return 6;
            if (l == cuts) return 7;
            if (l == margin) return 8;
            return -1;
        };
        std::deque<Polygon> frames;  // pointers in parts must remain valid
        std::vector<SurfaceItem> items;
        std::vector<Shape> parts;
        auto start = [&](ItemRef ref, RuleItem rule, Role role, int layer, bool graphic = false, int order = 0) {
            Shape s;
            s.item = static_cast<int>(items.size());
            s.src = ref.kind;
            s.src_index = ref.index;
            rule.id = s.item;
            items.push_back({ref, rule, role, layer, graphic, order});
            return s;
        };
        auto add_text = [&](std::size_t i, Role role, int order) {
            const Text& t = board.texts[i];
            Shape s = start({ItemKind::Text, static_cast<int>(i)}, text_item(t), role, t.layer, false, order);
            const auto frame = t.knockout ? knockout_frame(t, rules.max_error) : std::vector<TextStroke>{};
            if (!frame.empty()) {
                frames.emplace_back(std::vector<std::vector<Vec>>{{frame[0].a, frame[1].a, frame[2].a, frame[3].a}});
                Shape interior = s;
                interior.poly = &frames.back();
                parts.push_back(interior);
            }
            for (const auto& stroke : t.knockout ? frame : t.strokes) {
                s.a = stroke.a;
                s.b = stroke.b;
                s.r = stroke.radius;
                parts.push_back(s);
            }
        };
        for (std::size_t i = 0; i < board.texts.size(); ++i) {
            const Text& t = board.texts[i];
            // KiCad's isInvisibleText skips only hidden PCB_FIELD items (property/fp_text),
            // not PCB_TEXTBOX (fp_text_box/gr_text_box).
            if ((t.hidden && t.kind != Text::Box) || t.strokes.empty()) continue;
            if (t.layer == silk) {
                add_text(i, Role::Silk, 0);
            } else if (t.layer == mask) {
                add_text(i, Role::Mask, 1);
            } else if (custom_silk && t.kind != Text::Dimension && t.kind != Text::Leader && t.kind != Text::Cell) {
                const int ord = target_order_for(t.layer);
                if (ord >= 2 && ord != 6) add_text(i, Role::Target, ord);
            }
        }
        const int last_cu = nlayers() - 1;
        auto via_untented = [&](const Via& v) {
            return !v.tented[back] && (back ? v.layer_to == last_cu : v.layer_from == 0);
        };
        auto graphic_rule = [&](const CopperGraphic& g) {
            RuleItem r;
            r.type = RuleItemType::Graphic;
            r.net_props = true;
            r.layer = g.layer;
            r.footprint = g.footprint;
            r.group = group_of(g.group, g.footprint);
            if (g.geom.shape == GraphicShape::Rect) r.width = g.geom.pts[1].x - g.geom.pts[0].x;
            return r;
        };
        for (std::size_t i = 0; i < board.surface.size(); ++i) {
            const auto& g = board.surface[i];
            const ItemRef ref{ItemKind::Graphic, static_cast<int>(board.graphics.size() + i)};
            if (g.layer == silk) {
                add_parts(g.copper, start(ref, graphic_rule(g), Role::Silk, g.layer, true, 0), parts);
            } else if (g.layer == margin) {
                const RuleItem r = graphic_rule(g);
                add_parts(g.copper, start(ref, r, Role::Edge, g.layer, true, -1), parts);
                if (custom_silk) add_parts(g.copper, start(ref, r, Role::Target, g.layer, true, 8), parts);
            } else if (custom_silk) {
                const int ord = target_order_for(g.layer);
                if (ord >= 2 && ord != 6) add_parts(g.copper, start(ref, graphic_rule(g), Role::Target, g.layer, true, ord), parts);
            }
        }
        for (std::size_t i = 0; i < board.mask_graphics.size(); ++i) {
            const auto& g = board.mask_graphics[i];
            if (g.layer != mask) continue;
            add_parts(g.copper, start({ItemKind::MaskGraphic, static_cast<int>(i)}, graphic_rule(g), Role::Mask, g.layer, true, 1), parts);
        }
        for (std::size_t i = 0; i < board.pads.size(); ++i) {
            const Pad& p = board.pads[i];
            if (!(p.silk & side) || p.copper.empty()) continue;
            add_parts(p.copper_on(copper), start({ItemKind::Pad, static_cast<int>(i)}, rule_items[static_cast<std::size_t>(pad_key[i])], Role::Silk, silk, false, 0), parts);
        }
        const std::uint16_t silk_bit = back ? surface_bit::kSilkB : surface_bit::kSilkF;
        std::vector<int> silk_rule_areas;
        if (board.mask_min_width > 0) {
            for (std::size_t i = 0; i < board.zones.size(); ++i)
                if (board.zones[i].rule_area && (board.zones[i].surface_layers & silk_bit) && !board.zones[i].outline.empty())
                    silk_rule_areas.push_back(static_cast<int>(i));
        }
        const bool has_silk_items = std::any_of(items.begin(), items.end(), [](const auto& it) { return it.role == Role::Silk; });
        if (!has_silk_items && silk_rule_areas.empty()) return;

        for (std::size_t i = 0; i < board.pads.size(); ++i) {
            const Pad& p = board.pads[i];
            const ItemRef ref{ItemKind::Pad, static_cast<int>(i)};
            auto add_pad_target = [&](Role role, int target_layer, int order) {
                Shape s = start(ref, rule_items[static_cast<std::size_t>(pad_key[i])], role, target_layer, false, order);
                add_parts(p.copper_on(copper), s, parts);
                // DRC_RTREE::Insert indexes the drill as another part.
                if (p.has_hole()) {
                    s.a = p.hole.a;
                    s.b = p.hole.b;
                    s.r = p.hole.radius;
                    parts.push_back(s);
                }
            };
            if (p.mask[back] && !p.copper.empty()) add_pad_target(Role::Mask, mask, 1);
            if (custom_silk && !p.copper.empty()) {
                const std::tuple<std::uint16_t, int, int> extras[] = {
                    {back ? surface_bit::kAdhesB : surface_bit::kAdhesF, adhes, 2},
                    {back ? surface_bit::kPasteB : surface_bit::kPasteF, paste, 3},
                    {back ? surface_bit::kCrtYdB : surface_bit::kCrtYdF, crtyd, 4},
                    {back ? surface_bit::kFabB : surface_bit::kFabF, fab, 5},
                };
                for (auto [bit, tl, ord] : extras)
                    if ((p.tech_layers & bit) && tl >= 0) add_pad_target(Role::Target, tl, ord);
            }
            // Only a milled, non-plated slot is an edge.
            if (p.attr == PadAttr::NPTH && p.has_hole() && p.drill.x != p.drill.y) {
                Shape s = start(ref, rule_items[static_cast<std::size_t>(pad_key[i])], Role::Edge, -1, false, -1);
                s.a = p.hole.a;
                s.b = p.hole.b;
                s.r = p.hole.radius;
                parts.push_back(s);
            }
        }
        for (std::size_t i = 0; i < board.vias.size(); ++i) {
            const Via& v = board.vias[i];
            if (!via_untented(v)) continue;
            Shape s = start({ItemKind::Via, static_cast<int>(i)}, rule_items[static_cast<std::size_t>(via_key[i])], Role::Mask, mask, false, 1);
            s.a = s.b = v.at;
            s.circle = true;
            s.r = half_of(v.size);
            parts.push_back(s);
        }
        for (std::size_t i = 0; i < board.tracks.size(); ++i) {
            const Track& t = board.tracks[i];
            if (t.layer != copper || !t.mask) continue;
            Shape s = start({ItemKind::Track, static_cast<int>(i)}, rule_items[static_cast<std::size_t>(track_key[i])], Role::Mask, mask, false, 1);
            s.a = t.a;
            s.b = t.b;
            s.curved = t.curved;
            s.arc = t.geom;
            s.r = std::max(0.0, half_of(t.width) + t.mask_margin);
            parts.push_back(s);
        }
        for (std::size_t i = 0; i < board.graphics.size(); ++i) {
            const auto& g = board.graphics[i];
            if (g.layer != copper || !g.mask) continue;
            RuleItem r = rule_items[static_cast<std::size_t>(graphic_key[i])];
            r.footprint = g.footprint;
            add_parts(g.copper, start({ItemKind::Graphic, static_cast<int>(i)}, r, Role::Mask, mask, true, 1), parts);
        }
        // A custom silk_clearance can name another target layer. Reuse
        // the copper shapes, but keep their identities across all parts.
        if (custom_silk) {
            const auto bit = layer_bit(copper);
            int last = -1;
            for (const Shape& s : shapes) {
                if (s.kind != SKind::Copper || !(s.layers & bit)) continue;
                const ItemRef ref = ref_of(s, first_edge);
                Shape target = s;
                if (ref.kind == ItemKind::Via) {
                    const Via& v = board.vias[static_cast<std::size_t>(ref.index)];
                    if (!via_untented(v)) {
                        if (v.drill <= 0) continue;
                        target.r = half_of(v.drill);
                        target.circle = false;
                    }
                }
                if (last < 0 || ref_key(items[static_cast<std::size_t>(last)].ref) != ref_key(ref)) {
                    RuleItem r = rule_items[static_cast<std::size_t>(s.rkey)];
                    if (ref.kind == ItemKind::Graphic) r.footprint = board.graphics[static_cast<std::size_t>(ref.index)].footprint;
                    last = start(ref, r, Role::Target, copper, ref.kind == ItemKind::Graphic, 6).item;
                }
                target.item = last;
                parts.push_back(target);
            }
            for (std::size_t i = 0; i < board.zones.size(); ++i) {
                const auto& z = board.zones[i];
                if (z.rule_area || !(z.layers & bit)) continue;
                Shape s = start({ItemKind::Zone, static_cast<int>(i)}, rule_items[static_cast<std::size_t>(zone_key[i])], Role::Target, copper, false, 6);
                for (const auto& f : z.fills) {
                    if (f.layer != copper) continue;
                    s.poly = &f.poly;
                    parts.push_back(s);
                }
            }
        }
        for (const auto& edge : shapes) {
            if (edge.src != ItemKind::Edge) continue;
            RuleItem r = rule_items[static_cast<std::size_t>(edge.rkey)];
            r.layer = cuts;
            Shape s = start(ref_of(edge, first_edge), r, Role::Edge, -1, false, -1);
            static_cast<CoreShape&>(s) = edge;
            parts.push_back(s);
        }

        // Index parts per SurfaceItem for area conditions and healed-mask checks.
        std::vector<std::vector<std::size_t>> item_parts(items.size());
        for (std::size_t p = 0; p < parts.size(); ++p)
            item_parts[static_cast<std::size_t>(parts[p].item)].push_back(p);

        // Evaluate area and courtyard functions for silk_clearance rules on non-copper layers.
        struct SilkAreaGuard {
            BoardWorld& w;
            ~SilkAreaGuard() { w.set_silk_area({}); }
        } silk_area_guard{world};
        std::unordered_map<std::uint64_t, bool> silk_area_cache;
        auto layer_surf_bit = [&](int l) -> std::uint16_t {
            if (l < nlayers()) return 0;
            const auto idx = static_cast<std::size_t>(l - nlayers());
            return idx < board.other_layers.size() ? surface_layer_bit(board.other_layers[idx].first) : 0;
        };
        auto item_all_layers = [&](const ItemRef& ref) -> std::pair<std::uint64_t, std::uint16_t> {
            const auto idx = static_cast<std::size_t>(ref.index);
            switch (ref.kind) {
                case ItemKind::Pad: {
                    const Pad& p = board.pads[idx];
                    std::uint16_t s = p.tech_layers;
                    if (p.silk & 1) s |= surface_bit::kSilkF;
                    if (p.silk & 2) s |= surface_bit::kSilkB;
                    if (p.mask[0]) s |= surface_bit::kMaskF;
                    if (p.mask[1]) s |= surface_bit::kMaskB;
                    return {p.layers & all_layers(), s};
                }
                case ItemKind::Via: {
                    const Via& v = board.vias[idx];
                    std::uint16_t s = 0;
                    if (!v.tented[0] && v.layer_from == 0) s |= surface_bit::kMaskF;
                    if (!v.tented[1] && v.layer_to == last_cu) s |= surface_bit::kMaskB;
                    return {span_mask(v.layer_from, v.layer_to) & all_layers(), s};
                }
                case ItemKind::Track: {
                    const Track& t = board.tracks[idx];
                    std::uint16_t s = 0;
                    if (t.mask) {
                        if (t.layer == 0) s |= surface_bit::kMaskF;
                        if (t.layer == last_cu) s |= surface_bit::kMaskB;
                    }
                    return {layer_bit(t.layer), s};
                }
                case ItemKind::Zone:
                    return {board.zones[idx].layers & all_layers(), board.zones[idx].surface_layers};
                case ItemKind::Graphic: {
                    if (idx < board.graphics.size()) {
                        const CopperGraphic& g = board.graphics[idx];
                        std::uint16_t s = 0;
                        if (g.mask) {
                            if (g.layer == 0) s |= surface_bit::kMaskF;
                            if (g.layer == last_cu) s |= surface_bit::kMaskB;
                        }
                        return {layer_bit(g.layer), s};
                    }
                    return {0, layer_surf_bit(board.surface[idx - board.graphics.size()].layer)};
                }
                case ItemKind::MaskGraphic:
                    return {0, layer_surf_bit(board.mask_graphics[idx].layer)};
                case ItemKind::Text: {
                    const int tl = board.texts[idx].layer;
                    return tl < nlayers() ? std::pair{layer_bit(tl), std::uint16_t{0}}
                                          : std::pair{std::uint64_t{0}, layer_surf_bit(tl)};
                }
                case ItemKind::Edge:
                    return {0, surface_bit::kEdgeCuts};
                case ItemKind::Footprint:
                    return {0, 0};
            }
            return {0, 0};
        };
        if (!areas.calls.empty()) {
            world.set_silk_area([&](AreaFn fn, std::string_view arg, const RuleItem& ri, int layer) -> std::optional<bool> {
                const int call = areas.call(fn, arg);
                if (call < 0) return std::nullopt;
                if (ri.id < 0) return false;
                const std::uint64_t ckey = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(ri.id)) << 24) |
                                           (static_cast<std::uint64_t>(static_cast<std::uint16_t>(call)) << 8) |
                                           static_cast<std::uint64_t>(static_cast<std::uint8_t>(layer + 1));
                if (auto it = silk_area_cache.find(ckey); it != silk_area_cache.end()) return it->second;

                static const std::vector<std::size_t> kEmptyParts;
                const bool is_ra_zone = ri.id >= static_cast<int>(items.size());
                const ItemRef ref = is_ra_zone ? ItemRef{ItemKind::Zone, ri.id - static_cast<int>(items.size())}
                                               : items[static_cast<std::size_t>(ri.id)].ref;
                const auto& pids = is_ra_zone ? kEmptyParts : item_parts[static_cast<std::size_t>(ri.id)];
                bool res = false;
                if (fn >= AreaFn::IntersectsCourtyard) {
                    for (int fp : call_targets[static_cast<std::size_t>(call)]) {
                        const bool fp_back = board.footprints[static_cast<std::size_t>(fp)].back;
                        for (int sside = 0; sside < 2 && !res; ++sside) {
                            if (fn == AreaFn::IntersectsFrontCourtyard && sside != (fp_back ? 1 : 0)) continue;
                            if (fn == AreaFn::IntersectsBackCourtyard && sside != (fp_back ? 0 : 1)) continue;
                            const Courtyard& ct = courtyard(static_cast<std::size_t>(fp), sside);
                            if (ct.empty()) continue;
                            if (ref.kind == ItemKind::Zone) {
                                res = penetrates(this->outline(static_cast<std::size_t>(ref.index)), ct.poly, kCourtyardError);
                            } else {
                                for (std::size_t pi : pids)
                                    if (penetrates(parts[pi], ct.poly, kCourtyardError)) {
                                        res = true;
                                        break;
                                    }
                            }
                        }
                        if (res) break;
                    }
                } else {
                    const auto [item_cu, item_surf] = item_all_layers(ref);
                    const std::uint16_t l_surf = layer >= 0 ? layer_surf_bit(layer) : 0;
                    const bool l_front = layer == 0 || (l_surf & surface_bit::kFront) != 0;
                    const bool l_back = (nlayers() > 1 && layer == last_cu) || (l_surf & surface_bit::kBack) != 0;
                    const bool keepout = fn == AreaFn::IntersectsKeepout;
                    for (int zt : call_targets[static_cast<std::size_t>(call)]) {
                        const auto za = static_cast<std::size_t>(zt);
                        if (ref.kind == ItemKind::Zone && static_cast<std::size_t>(ref.index) == za) continue;
                        const Zone& a = board.zones[za];
                        std::uint64_t a_cu = a.layers & all_layers();
                        std::uint16_t a_surf = a.surface_layers;
                        if (fn != AreaFn::EnclosedByArea && layer >= 0) {
                            if (((a_surf & surface_bit::kSilkF) && l_front) || ((a_surf & surface_bit::kSilkB) && l_back)) {
                                if (layer < nlayers()) a_cu |= layer_bit(layer);
                                else a_surf |= l_surf;
                            }
                        }
                        if ((a_cu & item_cu) == 0 && (a_surf & item_surf) == 0) continue;
                        const Polygon& A = this->outline(za);
                        if (A.empty()) continue;
                        if (fn == AreaFn::EnclosedByArea) {
                            if (ref.kind == ItemKind::Zone) {
                                if (enclosed(this->outline(static_cast<std::size_t>(ref.index)), A)) {
                                    res = true;
                                    break;
                                }
                            } else if (!pids.empty()) {
                                bool all_in = true;
                                for (std::size_t pi : pids)
                                    if (!enclosed(parts[pi], A)) {
                                        all_in = false;
                                        break;
                                    }
                                if (all_in) {
                                    res = true;
                                    break;
                                }
                            }
                            continue;
                        }
                        if (layer >= 0) {
                            const bool a_has_l = layer < nlayers() ? ((a_cu & layer_bit(layer)) != 0) : ((a_surf & l_surf) != 0);
                            if (!a_has_l) continue;
                        }
                        if (ref.kind == ItemKind::Zone) {
                            const Zone& z = board.zones[static_cast<std::size_t>(ref.index)];
                            if (!keepout) {
                                res = penetrates(this->outline(static_cast<std::size_t>(ref.index)), A, rules.epsilon);
                            } else if (z.filled) {
                                for (const auto& f : z.fills)
                                    if ((layer < 0 || f.layer == layer) && penetrates(f.poly, A, std::max(rules.epsilon, kFillSlack))) {
                                        res = true;
                                        break;
                                    }
                            }
                        } else {
                            for (std::size_t pi : pids)
                                if (penetrates(parts[pi], A, rules.epsilon)) {
                                    res = true;
                                    break;
                                }
                        }
                        if (res) break;
                    }
                }
                silk_area_cache.emplace(ckey, res);
                return res;
            });
        }

        // A knockout frame also surrounds some items completely. A
        // witness outside every stroke is in the remaining material.
        // Allow for integer rounding of the end caps. When this cannot
        // prove contact, the reader's incomplete note stays in force.
        auto in_ink = [](const SurfaceItem& item, const Shape& part, Vec witness) {
            const Text* t = item.rule.text;
            if (!t || !t->knockout || !part.poly) return false;
            return std::any_of(t->strokes.begin(), t->strokes.end(), [&](const auto& stroke) {
                return closest_point_segment(witness, stroke.a, stroke.b).dist <= stroke.radius + 2;
            });
        };

        // Positive minimum solder mask web width: KiCad tests each silk item
        // against the healed whole-board solder mask polygon (1-item finding).
        if (board.mask_min_width > 0 && mask >= 0 && rules.severity(vt::kSilkMask) != "ignore") {
            const std::vector<Polygon> healed = healed_mask_polygons(back);
            if (!healed.empty()) {
                const double worst_mask = std::max(0.0, resolver.worst(Constraint::SilkClearance));
                std::vector<Shape> mask_shapes;
                mask_shapes.reserve(healed.size());
                for (std::size_t j = 0; j < healed.size(); ++j) {
                    Shape ms;
                    ms.poly = &healed[j];
                    ms.box = core_box(ms, worst_mask + kEps);
                    mask_shapes.push_back(ms);
                }
                Grid mask_grid(mask_shapes);
                for (std::size_t i = 0; i < items.size(); ++i) {
                    const auto& x = items[i];
                    if (x.role != Role::Silk) continue;
                    const Resolved r = resolver.resolve(Constraint::SilkClearance, x.rule, nullptr, mask);
                    if (r.severity == "ignore") continue;
                    const double need = r.min.value_or(0.0);
                    if (need < 0) continue;
                    bool hit = false;
                    Closest best_c{};
                    double best_gap = 0;
                    for (std::size_t pi : item_parts[i]) {
                        const Shape& a = parts[pi];
                        const BBox qbox = core_box(a, need + kEps);
                        mask_grid.each_cell(qbox, [&](std::size_t cell) {
                            if (hit) return;
                            for (auto j = mask_grid.begin(cell); j != mask_grid.end(cell); ++j) {
                                const Shape& m = mask_shapes[*j];
                                if (!qbox.overlaps(m.box)) continue;
                                const Closest c = closest_cores(a, m, need + a.r + kEps);
                                const double gap = c.dist - a.r;
                                if (!collides(gap, need, a, m)) continue;
                                if (in_ink(x, a, c.pa)) continue;
                                hit = true;
                                best_c = c;
                                best_gap = gap;
                                return;
                            }
                        });
                        if (hit) break;
                    }
                    if (hit) {
                        Violation v;
                        v.type = vt::kSilkMask;
                        v.items = {x.ref};
                        v.layer = silk;
                        v.pos = (best_c.pa + best_c.pb) * 0.5;
                        v.gap = best_gap;
                        v.actual = std::max(0.0, best_gap);
                        v.required = need;
                        v.rule = r.rule;
                        v.rule_severity = r.severity;
                        out.push_back(std::move(v));
                    }
                }
                for (int zi : silk_rule_areas) {
                    RuleItem zr = rule_items[static_cast<std::size_t>(zone_key[static_cast<std::size_t>(zi)])];
                    zr.id = static_cast<int>(items.size()) + zi;
                    const Resolved r = resolver.resolve(Constraint::SilkClearance, zr, nullptr, mask);
                    if (r.severity == "ignore") continue;
                    const double need = r.min.value_or(0.0);
                    if (need < 0) continue;
                    const Polygon& zpoly = this->outline(static_cast<std::size_t>(zi));
                    if (zpoly.empty()) continue;
                    Shape za;
                    za.poly = &zpoly;
                    const BBox qbox = core_box(za, need + kEps);
                    bool hit = false;
                    Closest best_c{};
                    double best_gap = 0;
                    mask_grid.each_cell(qbox, [&](std::size_t cell) {
                        if (hit) return;
                        for (auto j = mask_grid.begin(cell); j != mask_grid.end(cell); ++j) {
                            const Shape& m = mask_shapes[*j];
                            if (!qbox.overlaps(m.box)) continue;
                            const Closest c = closest_cores(za, m, need + kEps);
                            if (!collides(c.dist, need, za, m)) continue;
                            hit = true;
                            best_c = c;
                            best_gap = c.dist;
                            return;
                        }
                    });
                    if (hit) {
                        Violation v;
                        v.type = vt::kSilkMask;
                        v.items = {{ItemKind::Zone, zi}};
                        v.layer = silk;
                        v.pos = (best_c.pa + best_c.pb) * 0.5;
                        v.gap = best_gap;
                        v.actual = std::max(0.0, best_gap);
                        v.required = need;
                        v.rule = r.rule;
                        v.rule_severity = r.severity;
                        out.push_back(std::move(v));
                    }
                }
            }
        }

        if (parts.empty() || !has_silk_items) return;

        const double reach = std::max(rules.silk_clearance, resolver.worst(Constraint::SilkClearance));
        const double edge_search = std::max(rules.edge_clearance, resolver.worst(Constraint::EdgeClearance));
        for (Shape& s : parts) s.box = core_box(s, reach / 2 + kEps);
        Grid grid(parts);
        // The edge provider reports the first edge on each edge layer.
        // The silk provider stops after one collision per pair of parents.
        std::set<std::pair<int, int>> found;
        // The same target item may exist on multiple layers (mask, adhes, paste,
        // crtyd, fab, copper). KiCad visits layerPairs in order and stops on the
        // first hit per parent pair.
        std::set<std::tuple<int, ItemKind, int>> reported_targets;
        CoreShape body;
        body.poly = &outline;
        auto check = [&](const Shape& a, const Shape& b, const Vec* crossing = nullptr) {
            const auto& x = items[static_cast<std::size_t>(a.item)];
            const auto& y = items[static_cast<std::size_t>(b.item)];
            if (ref_key(x.ref) == ref_key(y.ref)) return;
            const bool edge = y.role == Role::Edge;
            const bool aperture = y.role == Role::Mask;
            if (edge && x.ref.kind == ItemKind::Pad) {
                const Pad& pad = board.pads[static_cast<std::size_t>(x.ref.index)];
                if (pad.attr == PadAttr::Connector || pad.castellated) return;
            }
            if (!edge && x.graphic && y.graphic && x.rule.footprint == y.rule.footprint) return;
            if (y.role == Role::Silk && a.item > b.item) return;
            const auto key = std::make_pair(a.item, edge ? (y.layer == margin ? -2 : -1) : b.item);
            if (found.count(key)) return;
            if (y.role == Role::Target && reported_targets.contains({a.item, y.ref.kind, y.ref.index})) return;
            const auto r = edge ? resolver.resolve(Constraint::SilkClearance, y.rule, &x.rule, -1)
                                : y.layer < 0 ? Resolved{} : resolver.resolve(Constraint::SilkClearance, x.rule, &y.rule, y.layer);
            if (r.severity == "ignore") return;
            double need = r.min ? *r.min : (r.rule >= 0 ? 0.0 : -1.0);
            if (aperture && board.mask_min_width <= 0) need = std::max(0.0, need);
            const char* vtype = edge ? vt::kSilkEdge : aperture ? vt::kSilkMask : vt::kSilkOverlap;
            if (need < 0 || rules.severity(vtype) == "ignore") return;
            // QueryColliding uses the largest copper edge rule before
            // testAgainstEdge applies the silk rule and the DRC epsilon.
            const double limit = edge ? std::min(edge_search, std::max(0.0, need - rules.epsilon)) : need;
            const auto [c, gap] = crossing ? RingGap{{0, *crossing, *crossing}, 0} : silk_gap(a, b, edge, limit);
            if (!crossing && !collides(gap, limit, a, b)) return;
            if (in_ink(x, a, c.pa) || in_ink(y, b, c.pb)) return;
            // Only the target must touch the board. For silk/silk KiCad
            // visits both directions. The edge provider has no such filter.
            if (!edge && !outline.empty() && closest_cores(b, body).dist > b.r &&
                (y.role != Role::Silk || closest_cores(a, body).dist > a.r)) return;
            found.insert(key);
            if (aperture || y.role == Role::Target) reported_targets.emplace(a.item, y.ref.kind, y.ref.index);
            Violation v;
            v.type = vtype;
            v.items = {x.ref, y.ref};
            if (edge || (y.role == Role::Silk && kiid(uuid_of(a)) > kiid(uuid_of(b)))) std::swap(v.items[0], v.items[1]);
            v.layer = edge ? silk : y.layer;
            v.pos = (c.pa + c.pb) * 0.5;
            v.gap = gap;
            v.actual = std::max(0.0, gap);
            v.required = need;
            v.rule = r.rule;
            v.rule_severity = r.severity;
            out.push_back(std::move(v));
        };
        // At a joint, check straight edges before their rounding arcs,
        // and check extra target layers in KiCad's layerPairs order.
        std::vector<std::pair<const Shape*, const Shape*>> deferred_edges;
        std::vector<std::pair<const Shape*, const Shape*>> deferred_targets;
        for (const Shape& a : parts) {
            if (items[static_cast<std::size_t>(a.item)].role != Role::Silk) continue;
            grid.each_cell(a.box, [&](std::size_t cell) {
                for (auto j = grid.begin(cell); j != grid.end(cell); ++j) {
                    const Shape& b = parts[*j];
                    if (a.item == b.item || !a.box.overlaps(b.box)) continue;
                    if (grid.cell_of(std::max(a.box.minx, b.box.minx), std::max(a.box.miny, b.box.miny)) != cell) continue;
                    const auto role = items[static_cast<std::size_t>(b.item)].role;
                    if (b.curved && role == Role::Edge)
                        deferred_edges.emplace_back(&a, &b);
                    else if (role == Role::Target)
                        deferred_targets.emplace_back(&a, &b);
                    else
                        check(a, b);
                }
            });
        }
        for (auto [a, b] : deferred_edges) check(*a, *b);
        std::stable_sort(deferred_targets.begin(), deferred_targets.end(), [&](const auto& p, const auto& q) {
            return items[static_cast<std::size_t>(p.second->item)].target_order <
                   items[static_cast<std::size_t>(q.second->item)].target_order;
        });
        for (auto [a, b] : deferred_targets) check(*a, *b);

        // A label can straddle an edge between letters. KiCad checks
        // the centres of compound parts even when no stroke hits an edge.
        if (outline.empty()) return;
        for (std::size_t i = 0; i < parts.size();) {
            const Shape& first = parts[i++];
            const auto& x = items[static_cast<std::size_t>(first.item)];
            if (x.role != Role::Silk || i == parts.size() || parts[i].item != first.item) continue;
            if ((x.rule.text && x.rule.text->knockout) || found.count({first.item, -1}) || found.count({first.item, -2})) continue;
            auto centre = [](BBox box) { return Vec{(box.minx + box.maxx) / 2, (box.miny + box.maxy) / 2}; };
            const bool inside = outline.contains(centre(first.box));
            bool crosses = false;
            BBox box = first.box;
            for (; i < parts.size() && parts[i].item == first.item; ++i) {
                const BBox& next = parts[i].box;
                box.minx = std::min(box.minx, next.minx);
                box.maxx = std::max(box.maxx, next.maxx);
                box.miny = std::min(box.miny, next.miny);
                box.maxy = std::max(box.maxy, next.maxy);
                if (outline.contains(centre(next)) != inside) crosses = true;
            }
            if (!crosses) continue;
            const Vec pos = x.ref.kind == ItemKind::Text ? board.texts[static_cast<std::size_t>(x.ref.index)].at : centre(box);
            Closest nearest{kNoLimit, {}, {}};
            for (std::size_t j = 0; j < outer_count; ++j) {
                const auto& ring = outline.rings()[j];
                for (std::size_t k = 0; k < ring.size(); ++k) {
                    const auto c = closest_point_segment(pos, ring[k], ring[(k + 1) % ring.size()]);
                    if (c.dist < nearest.dist) nearest = c;
                }
            }
            Shape point;
            point.item = first.item;
            point.a = point.b = nearest.pb;
            for (const auto& s : parts) {
                const auto& y = items[static_cast<std::size_t>(s.item)];
                if (y.role == Role::Edge && y.ref.kind == ItemKind::Edge && closest(point, s).dist <= rules.epsilon) {
                    check(first, s, &nearest.pb);
                    break;
                }
            }
        }
    }

    void silk_checks(std::vector<Violation>& out) {
        if (layer_index("F.SilkS") < 0 && layer_index("B.SilkS") < 0) return;
        Board edges;
        edges.edges = board.edges;
        auto body = creep_body(edges, rules.max_error);
        const auto outer_count = body.outlines.size();
        if (outer_count)
            for (auto& h : body.holes)
                body.outlines.push_back(h.poly.empty() ? std::move(h.kicad_poly) : std::move(h.poly));
        const Polygon outline(std::move(body.outlines));
        silk_face(1, outline, outer_count, out);
        silk_face(2, outline, outer_count, out);
    }

    // DRC_TEST_PROVIDER_TEXT_DIMS and DRC_TEST_PROVIDER_TEXT_MIRRORING
    // visit the same visible items. Only mirroring requires an enabled layer.
    void text_checks(DrcResult& result) const {
        for (std::size_t i = 0; i < board.texts.size(); ++i) {
            const Text& t = board.texts[i];
            if (t.hidden) continue;
            const RuleItem item = text_key[i] < 0 ? text_item(t) : rule_items[static_cast<std::size_t>(text_key[i])];
            auto report = [&](const char* type, double actual, double required, const Resolved& rule) {
                Violation v;
                v.items = {{ItemKind::Text, static_cast<int>(i)}};
                v.type = type;
                v.actual = v.gap = actual;
                v.required = required;
                v.pos = t.at;
                v.layer = t.layer;
                v.rule = rule.rule;
                v.rule_severity = rule.severity;
                result.violations.push_back(std::move(v));
            };
            for (auto c : {Constraint::TextHeight, Constraint::TextThickness}) {
                const char* type = constraint_name(c);
                const Resolved rule = resolver.resolve(c, item, nullptr, t.layer);
                if (rule.severity == "ignore" || rules.severity(type) == "ignore") continue;
                if (c == Constraint::TextThickness && t.outline) {
                    if (rule.min.value_or(0) > 0) ++result.text_thickness_unchecked;
                    continue;
                }
                const double actual = c == Constraint::TextHeight ? t.height : t.thickness;
                if (rule.min && actual < *rule.min) report(type, actual, *rule.min, rule);
                if (rule.max && actual > *rule.max) report(type, actual, *rule.max, rule);
            }
            if (static_cast<std::size_t>(t.layer) >= board.copper_layers.size() + board.enabled_other_layers) continue;
            const auto names = world.layer_names(t.layer);
            const auto name = names.front();
            if (t.mirrored && (name == "F.Cu" || name == "F.SilkS" || name == "F.Mask" || name == "F.Fab"))
                report(vt::kMirroredFront, 0, 0, {});
            if (!t.mirrored && (name == "B.Cu" || name == "B.SilkS" || name == "B.Mask" || name == "B.Fab"))
                report(vt::kNonmirroredBack, 0, 0, {});
        }
    }

    // Track width, via diameter, via drill and annular ring, as KiCad checks them: against the
    // min and the max of the constraint that applies, with no epsilon (sizes are whole nm). And the
    // length of each track and arc, when a custom rule asks for it.
    // Microvias get the board's microvia minimums, and their drill its own violation type.
    void single_item_checks(std::vector<Violation>& out, ResolveCache& cache, std::size_t& unchecked_lengths) const {
        auto check = [&](Constraint c, double actual, int key, int layer, const char* type, int vlayer, Vec pos, ItemRef ref) {
            Requirement q;
            double minimum = 0;
            std::optional<double> maximum;
            if (custom[static_cast<int>(c)]) {
                const Resolved& r = resolved(c, key, -1, layer, cache);
                if (r.severity == "ignore") return;
                q.res = &r;
                minimum = r.min.value_or(0.0);
                maximum = r.max;
                // KiCad stores the truncated length in a signed int. The conversion
                // outside its range has no portable result.
                if (c == Constraint::TrackSegmentLength && (r.min || r.max) &&
                    rules.severity(vt::kTrackSegmentLength) != "ignore" &&
                    !(actual >= 0 && actual <= std::numeric_limits<std::int32_t>::max())) {
                    ++unchecked_lengths;
                    return;
                }
            } else {
                const Resolved r = resolver.resolve(c, rule_items[static_cast<std::size_t>(key)], nullptr, layer);
                minimum = r.min.value_or(0.0);
            }
            double required = 0;
            if (c == Constraint::TrackSegmentLength && maximum && actual > *maximum) required = *maximum;
            else if (minimum > 0 && actual < minimum) required = minimum;
            else if (maximum && actual > *maximum) required = *maximum;
            else return;
            Violation v;
            v.type = type;
            v.actual = actual;
            v.gap = actual;
            v.required = required;
            v.layer = vlayer;
            v.pos = pos;
            v.items = {ref};
            tag(v, q);
            out.push_back(std::move(v));
        };
        for (std::size_t i = 0; i < board.tracks.size(); ++i) {
            const Track& t = board.tracks[i];
            Vec pos = t.arc ? t.a : (t.a + t.b) * 0.5;  // KiCad marks an arc at its start
            check(Constraint::TrackWidth, t.width, track_key[i], t.layer, vt::kTrackWidth, t.layer, pos,
                  {ItemKind::Track, static_cast<int>(i)});
            if (custom[static_cast<int>(Constraint::TrackSegmentLength)])
                check(Constraint::TrackSegmentLength, track_length(t), track_key[i], t.layer, vt::kTrackSegmentLength, t.layer, pos,
                      {ItemKind::Track, static_cast<int>(i)});
        }
        for (std::size_t i = 0; i < board.pads.size(); ++i) pad_checks(i, out, cache);
        for (std::size_t i = 0; i < board.vias.size(); ++i) {
            const Via& v = board.vias[i];
            ItemRef r{ItemKind::Via, static_cast<int>(i)};
            // KiCad checks a via's size and ring on its first padstack layer (F.Cu for a
            // plain via) and its hole on no layer in particular.
            check(Constraint::ViaDiameter, v.size, via_key[i], 0, vt::kViaDiameter, -1, v.at, r);
            check(Constraint::HoleSize, v.drill, via_key[i], -1, v.micro ? vt::kMicroviaDrill : vt::kDrill, -1, v.at, r);
            double annular = std::abs(std::floor(v.size / 2) - std::floor(v.drill / 2));
            check(Constraint::AnnularWidth, annular, via_key[i], 0, vt::kAnnular, -1, v.at, r);
        }
    }
};

// Clearance, short and crossing are one finding per item pair: group them so only the worst
// survives (an outline is several pieces, which may land in different ones).
std::string_view type_group(const std::string& t) {
    if (t == vt::kShorting || t == vt::kTracksCrossing) return vt::kClearance;
    return t;
}

auto violation_key(const Violation& v) {
    ItemRef none{ItemKind::Track, -1};
    const ItemRef& a = v.items.empty() ? none : v.items[0];
    const ItemRef& b = v.items.size() < 2 ? none : v.items[1];
    // KiCad checks the two bounds independently, even if they conflict.
    const bool text_max = a.kind == ItemKind::Text && v.actual > v.required;
    const ItemRef& c = v.items.size() < 3 ? none : v.items[2];
    return std::make_tuple(type_group(v.type), ref_key(a), ref_key(b), ref_key(c), text_max);
}

}  // namespace

DrcResult run_drc(const Board& board, const Rules& rules, const DrcOptions& opt) {
    auto t0 = std::chrono::steady_clock::now();
    DrcResult res;
    StageTimes* times = &res.times;
    // Building the checker: its whole time, less connectivity and area classes timed inside.
    StageTimer build(times, Stage::BuildShapes);
    Checker ck(board, rules, opt.propagate_nets, times);
    build.stop();
    res.times[Stage::BuildShapes] -= res.times[Stage::Connectivity] + res.times[Stage::AreaClasses];
    res.ambiguous_nets = ck.flash.ambiguous;
    {
        StageTimer t(times, Stage::SingleItemChecks);
        ResolveCache cache;
        ck.text_checks(res);
        ck.silk_checks(res.violations);
        for (bool back : {false, true}) ck.mask_checks(back, opt.all_track_errors, res.violations);
        ck.single_item_checks(res.violations, cache, res.track_lengths_unchecked);
        res.track_joints_unchecked = ck.track_angle_checks(res.violations, cache);
    }
    {
        StageTimer t(times, Stage::Keepouts);
        ck.keepout_checks(res.violations);
    }
    if (opt.creepage) {
        StageTimer t(times, Stage::Creepage);
        const auto st = ck.creepage_checks(res.violations, opt.creepage_kicad);
        res.creepage_pairs = st.pairs;
        res.creepage_searches = st.searches;
        res.creepage_arcs_unchecked = st.arcs_unreached;
    }
    res.shapes = ck.shapes.size();

    if (!ck.shapes.empty()) {
        StageTimer broad(times, Stage::BroadPhase);
        Grid grid(ck.shapes);
        broad.stop();
        StageTimer narrow(times, Stage::NarrowPhase);
        const std::size_t ncells = grid.cells();
        unsigned hw = std::max(1u, std::thread::hardware_concurrency());
        std::size_t want = opt.threads > 0 ? static_cast<std::size_t>(opt.threads) : hw;
        // About 8 chunks per thread for load balance, at most 256 cells each.
        const std::size_t kChunk = std::clamp<std::size_t>(ncells / (want * 8), 1, 256);
        const std::size_t nchunks = (ncells + kChunk - 1) / kChunk;
        int nthreads = static_cast<int>(std::clamp<std::size_t>(want, 1, nchunks));
        res.threads_used = nthreads;

        std::atomic<std::size_t> next{0};
        std::vector<std::vector<Violation>> found(static_cast<std::size_t>(nthreads));
        std::vector<std::size_t> tested(static_cast<std::size_t>(nthreads), 0);
        std::exception_ptr error;
        std::mutex error_mu;
        auto work = [&](int w) {
            try {
                auto& out = found[static_cast<std::size_t>(w)];
                ResolveCache cache;
                std::size_t n = 0;
                for (;;) {
                    std::size_t chunk = next.fetch_add(1);
                    if (chunk >= nchunks) break;
                    std::size_t c1 = std::min(ncells, (chunk + 1) * kChunk);
                    for (std::size_t c = chunk * kChunk; c < c1; ++c) {
                        const std::uint32_t* b = grid.begin(c);
                        const std::uint32_t* e = grid.end(c);
                        for (const std::uint32_t* i = b; i != e; ++i) {
                            const Shape& si = ck.shapes[*i];
                            for (const std::uint32_t* j = i + 1; j != e; ++j) {
                                const Shape& sj = ck.shapes[*j];
                                if (!si.box.overlaps(sj.box)) continue;
                                // Each overlapping pair shares several cells; test it only in
                                // the cell holding the low corner of the overlap.
                                if (grid.cell_of(std::max(si.box.minx, sj.box.minx), std::max(si.box.miny, sj.box.miny)) != c)
                                    continue;
                                ++n;
                                ck.test(si, sj, out, cache);
                            }
                        }
                    }
                }
                tested[static_cast<std::size_t>(w)] = n;
            } catch (...) {
                std::lock_guard<std::mutex> lock(error_mu);
                if (!error) error = std::current_exception();
            }
        };
        if (nthreads == 1) {
            work(0);
        } else {
            std::vector<std::thread> pool;
            pool.reserve(static_cast<std::size_t>(nthreads));
            for (int w = 0; w < nthreads; ++w) pool.emplace_back(work, w);
            for (auto& t : pool) t.join();
        }
        if (error) std::rethrow_exception(error);
        for (std::size_t w = 0; w < found.size(); ++w) {
            res.pairs_tested += tested[w];
            for (auto& v : found[w]) res.violations.push_back(std::move(v));
        }
        narrow.stop();

        StageTimer zones(times, Stage::Zones);
        // Zone fills against everything near them: each fill looks at the grid cells under it.
        std::vector<std::pair<std::size_t, const ZoneFill*>> fills_todo;
        for (std::size_t zi = 0; zi < board.zones.size(); ++zi)
            if (!board.zones[zi].rule_area)
                for (const auto& f : board.zones[zi].fills) fills_todo.emplace_back(zi, &f);
        // The shapes' boxes are grown by half the largest rule distance; a zone's own clearance
        // can be larger, so the fill's box makes up the rest.
        const double zm = std::max(ck.zone_margin() - ck.shape_margin, ck.shape_margin) + kEps;
        std::atomic<std::size_t> next_fill{0};
        std::vector<std::vector<Violation>> zfound(static_cast<std::size_t>(nthreads));
        auto zone_work = [&](int w) {
            try {
                ResolveCache cache;
                for (;;) {
                    std::size_t k = next_fill.fetch_add(1);
                    if (k >= fills_todo.size()) break;
                    const auto [zi, f] = fills_todo[k];
                    const BBox& pb = f->poly.box();
                    const BBox fb{pb.minx - zm, pb.miny - zm, pb.maxx + zm, pb.maxy + zm};
                    grid.each_cell(fb, [&](std::size_t cell) {
                        for (const std::uint32_t* i = grid.begin(cell); i != grid.end(cell); ++i) {
                            const Shape& sh = ck.shapes[*i];
                            if (!sh.box.overlaps(fb)) continue;
                            if (grid.cell_of(std::max(sh.box.minx, fb.minx), std::max(sh.box.miny, fb.miny)) != cell) continue;
                            ck.test_zone(sh, zi, *f, zfound[static_cast<std::size_t>(w)], cache);
                        }
                    });
                }
            } catch (...) {
                std::lock_guard<std::mutex> lock(error_mu);
                if (!error) error = std::current_exception();
            }
        };
        if (nthreads == 1 || fills_todo.size() < 2) {
            zone_work(0);
        } else {
            std::vector<std::thread> pool;
            for (int w = 0; w < nthreads; ++w) pool.emplace_back(zone_work, w);
            for (auto& t : pool) t.join();
        }
        if (error) std::rethrow_exception(error);
        for (auto& f : zfound)
            for (auto& v : f) res.violations.push_back(std::move(v));
    }
    {
        StageTimer t(times, Stage::Zones);
        ResolveCache cache;
        ck.zone_pairs(res.violations, cache);
    }
    StageTimer sort_timer(times, Stage::Sort);

    // Where a net tie allows the closest parts of a pair to meet, KiCad looks no further on that
    // layer: the pair's other parts are not reported.
    {
        auto layer_key = [](const Violation& v) { return std::make_pair(violation_key(v), v.layer); };
        std::map<decltype(layer_key(Violation{})), double> allowed;
        for (const Violation& v : res.violations) {
            if (!v.exempt) continue;
            auto [pos, added] = allowed.emplace(layer_key(v), std::trunc(v.actual));
            if (!added) pos->second = std::min(pos->second, std::trunc(v.actual));
        }
        if (!allowed.empty())
            std::erase_if(res.violations, [&](const Violation& v) {
                if (v.exempt) return true;
                const auto it = allowed.find(layer_key(v));
                return it != allowed.end() && std::trunc(v.actual) > it->second;
            });
    }

    // One violation per item pair and type (an outline is several pieces): keep the worst,
    // then sort so the output doesn't depend on the thread count. The worst gives the type.
    // KiCad reports each layer of a pair, and a rule can make one layer a warning and a
    // different layer an error: of the findings of that type, keep an error before a warning.
    std::sort(res.violations.begin(), res.violations.end(), [](const Violation& x, const Violation& y) {
        auto kx = violation_key(x), ky = violation_key(y);
        if (kx != ky) return kx < ky;
        if (x.actual != y.actual) return x.actual < y.actual;
        // Two that overlap both have 0 there (the hole of each via in the copper of the other).
        if (x.gap != y.gap) return x.gap < y.gap;
        return std::tie(x.pos.x, x.pos.y, x.layer, x.required, x.type, x.rule) <
               std::tie(y.pos.x, y.pos.y, y.layer, y.required, y.type, y.rule);
    });
    auto rank = [&](const Violation& v) { return severity_rank(v.rule_severity.empty() ? rules.severity(v.type) : v.rule_severity); };
    std::size_t kept = 0;
    for (std::size_t i = 0, end = 0; i < res.violations.size(); i = end) {
        std::size_t best = i;
        for (end = i + 1; end < res.violations.size() && violation_key(res.violations[end]) == violation_key(res.violations[i]); ++end)
            if (res.violations[end].type == res.violations[i].type && rank(res.violations[end]) > rank(res.violations[best])) best = end;
        if (kept != best) res.violations[kept] = std::move(res.violations[best]);
        ++kept;
    }
    res.violations.resize(kept);

    // Net-tie footprints: a check of its own, next to the pair's own finding.
    {
        std::vector<Violation> ties;
        res.net_ties_unchecked = ck.net_tie_checks(ties);
        // As in KiCad, each stays: a pair can have a short of its own too, and one pad can be
        // joined to several others by the same graphic.
        res.violations.insert(res.violations.end(), std::make_move_iterator(ties.begin()), std::make_move_iterator(ties.end()));
        if (!ties.empty())
            std::stable_sort(res.violations.begin(), res.violations.end(),
                             [](const Violation& x, const Violation& y) { return violation_key(x) < violation_key(y); });
    }
    std::stable_sort(res.violations.begin(), res.violations.end(),
                     [](const Violation& x, const Violation& y) { return x.type < y.type; });

    // Like KiCad, report a hole clearance only when the same two items have no copper
    // violation: one finding per pair (unless all track errors are wanted, which KiCad's pad
    // to pad test ignores).
    std::set<std::pair<std::tuple<int, int>, std::tuple<int, int>>> copper_pairs;
    for (const auto& v : res.violations)
        if (v.items.size() == 2 && v.rule_label != kNetTieLabel &&
            (v.type == std::string(vt::kClearance) || v.type == std::string(vt::kShorting) ||
                                    v.type == std::string(vt::kTracksCrossing)))
            copper_pairs.insert({ref_key(v.items[0]), ref_key(v.items[1])});
    if (!copper_pairs.empty())
        res.violations.erase(std::remove_if(res.violations.begin(), res.violations.end(),
                                            [&](const Violation& v) {
                                                if (v.type != std::string(vt::kHoleClearance)) return false;
                                                bool pads = v.items[0].kind == ItemKind::Pad && v.items[1].kind == ItemKind::Pad;
                                                // KiCad's zone test reports both, always.
                                                if (v.items[0].kind == ItemKind::Zone || v.items[1].kind == ItemKind::Zone) return false;
                                                if (opt.all_track_errors && !pads) return false;
                                                return copper_pairs.count({ref_key(v.items[0]), ref_key(v.items[1])}) > 0;
                                            }),
                             res.violations.end());

    // KiCad reports one outline finding per via, pad or zone (and layer): it stops at the first
    // outline piece it finds. Keep the closest one, preferring a piece the item meets along
    // its length to one it only meets at a corner.
    {
        // The outline piece and the item: as recorded (an NPTH slot is a pad, like the item).
        auto edge_of = [](const Violation& v) {
            if (v.outline >= 0) return v.items[static_cast<std::size_t>(v.outline)];
            return v.items[0].kind == ItemKind::Edge ? v.items[0] : v.items[1];
        };
        auto item_of = [](const Violation& v) {
            if (v.outline >= 0) return v.items[static_cast<std::size_t>(1 - v.outline)];
            return v.items[0].kind == ItemKind::Edge ? v.items[1] : v.items[0];
        };
        auto at_end = [&](const Violation& v) {
            ItemRef e = edge_of(v);
            if (e.kind != ItemKind::Edge) return false;
            const EdgeSeg& seg = board.edges[static_cast<std::size_t>(e.index)];
            return length(v.pos - seg.a) < 1 || length(v.pos - seg.b) < 1;
        };
        std::map<std::tuple<int, int, int>, std::size_t> best;
        std::vector<char> drop(res.violations.size(), 0);
        for (std::size_t k = 0; k < res.violations.size(); ++k) {
            const Violation& v = res.violations[k];
            if (v.type != std::string(vt::kEdgeClearance) || v.items.size() != 2) continue;
            ItemRef it = item_of(v);
            if (it.kind == ItemKind::Track) continue;
            auto key = std::make_tuple(static_cast<int>(it.kind), it.index, v.layer);
            auto [pos, added] = best.emplace(key, k);
            if (added) continue;
            const Violation& w = res.violations[pos->second];
            bool better = v.gap < w.gap || (v.gap == w.gap && !at_end(v) && at_end(w));
            if (better) {
                drop[pos->second] = 1;
                pos->second = k;
            } else {
                drop[k] = 1;
            }
        }
        std::size_t o = 0;
        for (std::size_t k = 0; k < res.violations.size(); ++k)
            if (!drop[k]) {
                if (o != k) res.violations[o] = std::move(res.violations[k]);
                ++o;
            }
        res.violations.resize(o);
    }

    // Severities: a type the board ignores is never reported (KiCad doesn't run it); otherwise
    // the custom rule's severity wins over the board's, as on KiCad's markers.
    res.violations.erase(std::remove_if(res.violations.begin(), res.violations.end(),
                                        [&](const Violation& v) { return rules.severity(v.type) == "ignore"; }),
                         res.violations.end());
    for (auto& v : res.violations) v.severity = v.rule_severity.empty() ? rules.severity(v.type) : v.rule_severity;

    // Each item's net as checked: tracks and vias after propagation, as KiCad names them in its
    // findings ("Blind via [N1]" for a via the file puts on HV2 that touches N1's copper). The
    // creepage comparison pairs findings by these names.
    for (auto& v : res.violations) {
        v.nets.clear();
        v.nets.reserve(v.items.size());
        for (const ItemRef& r : v.items) {
            const auto i = static_cast<std::size_t>(r.index);
            int n = -1;
            if (r.kind == ItemKind::Track && i < ck.flash.track_net.size()) n = ck.flash.track_net[i];
            else if (r.kind == ItemKind::Via && i < ck.flash.via_net.size()) n = ck.flash.via_net[i];
            else if (r.kind == ItemKind::Graphic && i < ck.flash.graphic_net.size()) n = ck.flash.graphic_net[i];
            v.nets.push_back(n);
        }
    }

    sort_timer.stop();
    res.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return res;
}

}  // namespace hd
