// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/drc.hpp"

#include "areas.hpp"
#include "core_shape.hpp"
#include "creepage_board.hpp"
#include "kicad_creep.hpp"
#include "margins.hpp"
#include "resolve_cache.hpp"
#include "track_checks.hpp"
#include "via_centre.hpp"
#include "hd/creepage.hpp"
#include "hd/connectivity.hpp"
#include "hd/constraints.hpp"
#include "hd/dru.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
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
    }
    return "?";
}

namespace {

// Board values are whole nanometres: sizes closer than half of one are equal, and centre
// lines closer than that touch.
constexpr double kEps = 0.5;
constexpr double kTouch = 1e-6;  // nm: a gap this close to 0 is touching
// KiCad's Collide gives the actual gap in whole nm, truncated ((int) sqrt(d^2) less the radii),
// and calls copper with an actual gap of 0 a short: so does any gap under 1 nm.
constexpr double kShortGap = 1.0;
// What every box is grown by beside its margin. KiCad's integer arithmetic can decide a tie up
// to 2 nm above the required distance (kicad_tie), and one shape alone may have a margin of 0.
constexpr double kSlack = 2.0;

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
    // On the layers a backdrill, counterbore or countersink reaches, KiCad takes a circle of the
    // bore's size for the via or pad (`bored`). What the item has there without the bore is kept
    // too: `cut` where some of it is left outside the bore, which KiCad doesn't test, and
    // `gone` as well where none is.
    bool bored = false;
    bool cut = false;
    bool gone = false;
    int rkey = 0;           // what rule conditions see of its item (an interned RuleItem)
    std::optional<double> own;  // a pad's own clearance override, or its footprint's
    double margin = 0;      // how far `box` is grown beyond the shape
    BBox box;
};

// Whether two boxes, each grown already (by `grown` together), hold shapes that are more than
// `limit` apart. The gap between two shapes is never less than the gap between their boxes.
bool boxes_apart(const BBox& a, const BBox& b, double grown, double limit) {
    const double dx = std::max(0.0, std::max(a.minx - b.maxx, b.minx - a.maxx) + grown);
    const double dy = std::max(0.0, std::max(a.miny - b.maxy, b.miny - a.maxy) + grown);
    return dx * dx + dy * dy > limit * limit;
}

std::uint64_t span_mask(int from, int to) {
    std::uint64_t m = 0;
    for (int l = std::max(from, 0); l <= to && l < 64; ++l) m |= std::uint64_t{1} << l;
    return m;
}

int lowest_layer(std::uint64_t m) { return m ? std::countr_zero(m) : -1; }

// The mask of the lowest layer in m, 0 if m is empty. Not m & -m: MSVC warns about the minus of
// an unsigned value (C4146).
std::uint64_t lowest_bit(std::uint64_t m) { return m & (~m + 1); }

ItemRef ref_of(const Shape& s, const std::vector<int>& first_edge) {
    if (s.src == ItemKind::Edge) return {ItemKind::Edge, first_edge[static_cast<std::size_t>(s.item)]};
    return {s.src, s.src_index};
}

// Exact distance between two shapes' cores, closest points in (p, q) order.
Closest closest(const Shape& p, const Shape& q) { return closest_cores(p, q); }

auto ref_key(const ItemRef& r) { return std::make_tuple(static_cast<int>(r.kind), r.index); }

// A uniform grid over the shapes `ids` (in ascending order).
class Grid {
public:
    Grid(const std::vector<Shape>& shapes, const std::vector<std::uint32_t>& ids) : shapes_(shapes) {
        if (ids.empty()) return;
        BBox all = shapes[ids.front()].box;
        double extent = 0;
        for (std::uint32_t id : ids) {
            const Shape& s = shapes[id];
            all.minx = std::min(all.minx, s.box.minx);
            all.miny = std::min(all.miny, s.box.miny);
            all.maxx = std::max(all.maxx, s.box.maxx);
            all.maxy = std::max(all.maxy, s.box.maxy);
            extent += std::max(s.box.maxx - s.box.minx, s.box.maxy - s.box.miny);
        }
        // A cell about the size of a typical shape keeps both the cell count and the shapes
        // per cell small. Cap the cell count so huge sparse boards don't blow memory.
        cell_ = std::max(extent / static_cast<double>(ids.size()), 50000.0);
        double w = all.maxx - all.minx, h = all.maxy - all.miny;
        const double max_cells = std::max(4096.0, 4.0 * static_cast<double>(ids.size()));
        // Grow the cell until the grid fits (doubling also handles very long, thin boards).
        while ((std::floor(w / cell_) + 1) * (std::floor(h / cell_) + 1) > max_cells) cell_ *= 2;
        ox_ = all.minx;
        oy_ = all.miny;
        nx_ = static_cast<std::size_t>(std::floor(w / cell_)) + 1;
        ny_ = static_cast<std::size_t>(std::floor(h / cell_)) + 1;

        start_.assign(nx_ * ny_ + 1, 0);
        for (std::uint32_t id : ids) for_cells(shapes[id].box, [&](std::size_t c) { ++start_[c + 1]; });
        for (std::size_t c = 0; c < nx_ * ny_; ++c) start_[c + 1] += start_[c];
        entries_.resize(start_.back());
        std::vector<std::size_t> fill(start_.begin(), start_.end() - 1);
        for (std::uint32_t id : ids)
            for_cells(shapes[id].box, [&](std::size_t c) { entries_[fill[c]++] = id; });
    }

    std::size_t cells() const { return nx_ * ny_; }

    // Every pair of shapes in cell c whose boxes meet, the lower index first. A pair can share
    // several cells: it is given only in the one that holds the low corner of the overlap.
    template <class F>
    void pairs_in(std::size_t c, F&& f) const {
        const std::uint32_t *b = entries_.data() + start_[c], *e = entries_.data() + start_[c + 1];
        for (const std::uint32_t* i = b; i != e; ++i) {
            const BBox& bi = shapes_[*i].box;
            for (const std::uint32_t* j = i + 1; j != e; ++j)
                if (const BBox& bj = shapes_[*j].box; bi.overlaps(bj) && low_corner(bi, bj) == c) f(*i, *j);
        }
    }
    // Every shape whose box meets `b`, once each, by the same rule.
    template <class F>
    void each_near(const BBox& b, F&& f) const {
        if (entries_.empty()) return;
        for_cells(b, [&](std::size_t c) {
            for (std::size_t k = start_[c]; k < start_[c + 1]; ++k)
                if (const BBox& s = shapes_[entries_[k]].box; s.overlaps(b) && low_corner(s, b) == c) f(entries_[k]);
        });
    }

private:
    const std::vector<Shape>& shapes_;
    double cell_ = 1, ox_ = 0, oy_ = 0;
    std::size_t nx_ = 0, ny_ = 0;
    std::vector<std::size_t> start_;
    std::vector<std::uint32_t> entries_;

    std::size_t low_corner(const BBox& a, const BBox& b) const {
        return iy(std::max(a.miny, b.miny)) * nx_ + ix(std::max(a.minx, b.minx));
    }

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

// Two grids: one for the shapes with a wide margin, one for the rest. In a single grid the wide
// boxes would set the cell size, and each cell would hold a crowd of small shapes.
struct BroadPhase {
    std::vector<std::uint32_t> narrow, wide;  // shape indices, ascending
    Grid fine, coarse;

    explicit BroadPhase(const std::vector<Shape>& shapes)
        : narrow(select(shapes, false)), wide(select(shapes, true)), fine(shapes, narrow), coarse(shapes, wide) {}

private:
    // Wide: the margin is larger than the mean size of the shapes themselves, so that the box is
    // several times what the shape needs.
    static std::vector<std::uint32_t> select(const std::vector<Shape>& shapes, bool want_wide) {
        double extent = 0;
        for (const Shape& s : shapes) extent += std::max(s.box.maxx - s.box.minx, s.box.maxy - s.box.miny) - 2 * s.margin;
        const double limit = std::max(extent / static_cast<double>(shapes.size()), 50000.0);
        std::vector<std::uint32_t> out;
        for (std::size_t i = 0; i < shapes.size(); ++i)
            if ((shapes[i].margin > limit) == want_wide) out.push_back(static_cast<std::uint32_t>(i));
        return out;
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
    std::vector<std::string_view> layer_names(int l) const override {
        std::vector<std::string_view> out;
        if (l < 0 || static_cast<std::size_t>(l) >= b_.copper_layers.size()) return out;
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
    void set_areas(const AreaTable* t) { areas_ = t; }

private:
    const Board& b_;
    const AreaTable* areas_ = nullptr;
    std::vector<std::vector<std::string>> classes_;
    std::map<std::string, int> names_;
};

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
    std::map<std::tuple<int, bool, int, int, std::uint64_t, int, double, double, double, int, int, int, std::string, double, int, int, int>, int> rule_index;
    std::vector<int> track_key, via_key, pad_key, zone_key, edge_key;
    Connectivity flash;                          // propagated nets; where vias and pads have copper
    std::vector<int> castellated;                // pads whose holes tracks may cross the edge in
    const bool test_shorts = rules.severity(vt::kShorting) != "ignore";
    const bool test_clearance = rules.severity(vt::kClearance) != "ignore";
    const bool test_tracks = test_clearance || rules.severity(vt::kHoleClearance) != "ignore";
    bool hole_to_hole_tested = rules.hole_to_hole_tested();  // KiCad's hole to hole test runs at all
    bool custom[static_cast<int>(Constraint::Other) + 1] = {};

    static Connectivity timed_connectivity(const Board& b, bool propagate, bool track_links, bool track_vias, StageTimes* times) {
        StageTimer t(times, Stage::Connectivity);
        return compute_connectivity(b, propagate, track_links, track_vias);
    }

    Checker(const Board& b, const Rules& r, bool propagate, bool uniform, StageTimes* times = nullptr)
        : board(b), rules(r), world(b, r), resolver(r, r.custom.get(), world),
          flash(timed_connectivity(b, propagate, resolver.has_custom(Constraint::TrackAngle), r.severity(vt::kViaCentre) != "ignore", times)) {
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
        {
            StageTimer t(times, Stage::AreaClasses);
            prepare_areas();
        }
        resolver.cache_items(rule_items);
        set_margins(uniform);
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
                                   it.fab_property, groups_matter ? it.group : -1);
        auto [pos, added] = rule_index.emplace(key, static_cast<int>(rule_items.size()));
        if (added) rule_items.push_back(it);
        return pos->second;
    }

    // The group a condition sees an item in: its own, else its footprint's (KiCad's memberOfGroup).
    int group_of(int own, int footprint) const {
        return own >= 0 || footprint < 0 ? own : board.footprints[static_cast<std::size_t>(footprint)].group;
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
        // A board outline graphic is a PCB_SHAPE, which in KiCad 10 is a connected item: its
        // Net, NetName and NetClass are defined (net 0) for rule conditions, so
        // "A.Net != B.Net" holds between a track and the edge (tools/parity_fuzz.py).
        for (const EdgeSeg& e : board.edges) {
            RuleItem it;
            it.type = RuleItemType::Graphic;
            it.connected = true;
            it.net = 0;
            it.footprint = e.footprint;
            it.group = group_of(e.group, e.footprint);
            edge_key.push_back(intern(it));
        }
        (void)nl;
    }

    const Resolved& resolved(Constraint c, int ka, int kb, int layer, ResolveCache& cache) const {
        return cache.get(c, ka, kb, layer, [&] {
            const RuleItem* b = kb >= 0 ? &rule_items[static_cast<std::size_t>(kb)] : nullptr;
            return resolver.resolve(c, rule_items[static_cast<std::size_t>(ka)], b, layer);
        });
    }
    // One for each worker thread.
    ResolveCache make_cache() const { return ResolveCache(rule_items.size(), static_cast<int>(board.copper_layers.size())); }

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
            const std::optional<double> oa = a.own, ob = b ? b->own : std::nullopt;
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
                            const Requirement& q, ResolveCache& cache, F breaks, std::uint64_t* hit_layers = nullptr) const {
        if (!q.res || std::popcount(layers) < 2) return q;
        const std::string board_severity = rules.severity(type);
        auto rank = [&](const Resolved& r) { return severity_rank(r.severity.empty() ? board_severity : r.severity); };
        Requirement best = q;
        std::uint64_t hits = 0;
        for (std::uint64_t m = layers; m; m &= m - 1) {
            const int layer = std::countr_zero(m);
            const Resolved& r = resolved(c, a.rkey, b.rkey, layer, cache);
            const double v = r.min.value_or(0.0);
            if (r.severity == "ignore" || !breaks(v)) continue;
            hits |= std::uint64_t{1} << layer;
            const int more = rank(r) - rank(*best.res);
            if (more > 0 || (more == 0 && v > best.value)) best = {v, layer, &r, false};
        }
        if (hit_layers && hits) *hit_layers = hits;
        return best;
    }

    static void tag(Violation& v, const Requirement& q) {
        if (q.res && q.res->rule >= 0) {
            v.rule = q.res->rule;
            v.rule_severity = q.res->severity;
        }
    }

    // A pad's own clearance override, or its footprint's (PAD::GetClearanceOverrides).
    std::optional<double> override_of(const Pad& p) const {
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

    // The largest distance any rule or override can require. KiCad looks for the pads of one
    // logical pad within it.
    double largest = 0;
    std::vector<double> zone_margin;  // per zone: how far its fills' boxes are grown
    bool uniform_margins = false;     // DrcOptions::uniform_margins

    // Pads whose number is on two nets in one footprint. Copper of one logical pad on two nets
    // is a short at any distance under `largest` (test()), whatever the rules ask of the pads.
    std::vector<char> split_pads() const {
        std::vector<char> split(board.pads.size(), 0);
        std::unordered_map<std::string_view, int> net_of;  // pad number -> its net, -1: several
        for (const Footprint& f : board.footprints) {
            net_of.clear();
            bool any = false;
            for (int i = f.first_pad; i < f.first_pad + f.pad_count; ++i) {
                const Pad& p = board.pads[static_cast<std::size_t>(i)];
                if (p.number.empty() || p.net == 0) continue;
                const auto [it, added] = net_of.emplace(p.number, p.net);
                if (!added && it->second != p.net) {
                    it->second = -1;
                    any = true;
                }
            }
            if (!any) continue;
            for (int i = f.first_pad; i < f.first_pad + f.pad_count; ++i) {
                const auto it = net_of.find(board.pads[static_cast<std::size_t>(i)].number);
                split[static_cast<std::size_t>(i)] = it != net_of.end() && it->second == -1;
            }
        }
        return split;
    }

    // How far each shape's box is grown for the broad phase: margins.hpp has the argument that no
    // pair a rule can report is missed. `uniform`: every box by half of the largest distance.
    void set_margins(bool uniform) {
        uniform_margins = uniform;
        const std::size_t n = rule_items.size();
        MarginItems in{rule_items, std::vector<double>(n, 0), std::vector<std::size_t>(n, 0), std::vector<std::size_t>(n, 0)};
        for (std::size_t i = 0; i < n; ++i) {
            const RuleItem& it = rule_items[i];
            const std::size_t net = static_cast<std::size_t>(it.net);
            in.clearance[i] = std::max({net_clearance[net], pair_gap[net].value_or(0.0), it.local_clearance});
        }
        for (const Shape& s : shapes) {
            if (s.kind == SKind::Copper) ++in.copper[static_cast<std::size_t>(s.rkey)];
            else if (s.kind == SKind::Hole) ++in.holes[static_cast<std::size_t>(s.rkey)];
        }
        double widest = largest;
        for (std::size_t z = 0; z < board.zones.size(); ++z) {
            if (!board.zones[z].rule_area) in.copper[static_cast<std::size_t>(zone_key[z])] += board.zones[z].fills.size();
            widest = std::max(widest, board.zones[z].clearance.value_or(0.0));
        }
        zone_margin.assign(board.zones.size(), widest / 2 + kSlack);
        look_margin = std::max(widest, 1e6);  // KiCad's own barcode rule asks 1 mm on every board
        if (uniform) {
            for (Shape& s : shapes) grow_box(s, widest / 2);
            return;
        }
        const Margins m = item_margins(rules, resolver, in);
        for (std::size_t z = 0; z < board.zones.size(); ++z) zone_margin[z] = m.copper[static_cast<std::size_t>(zone_key[z])] + kSlack;
        const std::vector<char> split = split_pads();
        for (Shape& s : shapes) {
            const std::size_t k = static_cast<std::size_t>(s.rkey);
            double g = 0;  // a probe: the outline has all of it
            if (s.kind == SKind::Edge) g = m.edge;
            else if (s.kind == SKind::Hole) g = s.own ? m.pad_hole(k, *s.own) : m.hole[k];
            else if (s.kind == SKind::Copper) g = s.own ? m.pad_copper(k, *s.own) : m.copper[k];
            if (s.kind == SKind::Copper && s.src == ItemKind::Pad && split[static_cast<std::size_t>(s.src_index)]) g = std::max(g, largest / 2);
            grow_box(s, g);
        }
    }
    static void grow_box(Shape& s, double by) {
        s.margin += by;
        s.box = {s.box.minx - by, s.box.miny - by, s.box.maxx + by, s.box.maxy + by};
    }

    void build_shapes() {
        largest = std::max(rules.max_distance(), max_override());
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
            const bool edge_bored = v.bores.on(0);
            s.net = flash.via_net[i];
            s.rkey = via_key[i];
            s.kind = SKind::Copper;
            // KiCad tests a via against the outline with its shape on F.Cu: its pad if it has
            // one there, else its bare hole (also when it doesn't reach F.Cu).
            const bool edge_pad = pad & 1u;
            if (pad) {
                s.layers = pad;
                s.r = v.size / 2;
                s.edge_test = edge_pad && !edge_bored;
                add_copper(s, v.bores, v.size / 2, edge_bored);
            }
            if (on & ~pad) {  // no pad there: the bare hole is its copper
                s.layers = on & ~pad;
                s.r = v.drill / 2;
                s.bare_hole = true;
                s.edge_test = !edge_pad && !edge_bored;
                add_copper(s, v.bores, v.drill / 2, edge_bored);
                s.bare_hole = false;
            } else if (!edge_pad && !edge_bored) {
                s.kind = SKind::Probe;
                s.layers = on;
                s.r = v.drill / 2;
                shapes.push_back(s);
            }
            add_bores(s, bore_core(v), v.bores, on & pad, on & ~pad, edge_bored ? on : 0);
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
            base.own = override_of(p);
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
            const bool edge_bored = edge_variant != -2 && p.bores.on(0);
            if (edge_bored) edge_variant = -2;  // the bore on F.Cu instead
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
                    add_copper(s, p.bores, length(p.hole.b - p.at) + p.hole.radius, edge_bored);
                } else {
                    const PadCopper& c = p.copper[static_cast<std::size_t>(v)];
                    std::vector<Shape> parts;
                    add_parts(c, s, parts);
                    const double reach = p.bores.layers ? far_reach(c, p.at) : 0;
                    for (const Shape& part : parts) add_copper(part, p.bores, reach, edge_bored);
                }
            }
            add_bores(base, bore_core(p), p.bores, on & cu, (p.attr == PadAttr::PTH || p.attr == PadAttr::NPTH) ? on & ~cu : 0, edge_bored ? on : 0);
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
        for (auto& s : shapes) {  // set_margins() grows them for the broad phase
            s.margin = kSlack;
            s.box = core_box(s, kSlack);
            if (s.bored && s.bare_hole) grow(s.box, core_box(hole_of(s), kSlack));  // tested as either
        }
        for (const Shape& s : shapes) any_bored = any_bored || s.bored;
        edge_look_margin = std::max(rules.edge_clearance, resolver.worst(Constraint::EdgeClearance));
    }

    // ---- backdrilled and post-machined vias and pads ----

    bool any_bored = false;
    double look_margin = 0, edge_look_margin = 0;  // KiCad's m_DRCMaxClearance and m_largestEdgeClearance

    static void grow(BBox& b, const BBox& o) {
        b = {std::min(b.minx, o.minx), std::min(b.miny, o.miny), std::max(b.maxx, o.maxx), std::max(b.maxy, o.maxy)};
    }

    // The furthest a pad's copper reaches from its position, or a little more for an arc.
    static double far_reach(const PadCopper& c, Vec at) {
        double r = 0;
        for (const auto& part : c.parts) {
            const CoreShape s = core_of(c, part);
            if (s.poly) {
                for (std::size_t e = 0; e < s.poly->edge_count(); ++e) r = std::max(r, length(s.poly->edge_a(e) - at) + s.r);
            } else if (s.curved) {
                r = std::max(r, length(s.arc.c - at) + s.arc.r + s.r);
            } else {
                r = std::max({r, length(s.a - at) + s.r, length(s.b - at) + s.r});
            }
        }
        return r;
    }

    // A via's or pad's copper shape, reaching `reach` from its position: as it is where no bore
    // cuts it, else kept as `cut`, or `gone` where the bore takes all of it. `edge_bored`: the
    // bore on F.Cu is tested against the outline.
    void add_copper(Shape s, const Bores& bores, double reach, bool edge_bored) {
        std::uint64_t cut = 0, gone = 0;
        for (std::uint64_t m = s.layers & bores.layers; m; m &= m - 1) {
            const int l = std::countr_zero(m);
            (static_cast<double>(bores.cut[static_cast<std::size_t>(l)]) >= 2 * reach ? gone : cut) |= std::uint64_t{1} << l;
        }
        const std::uint64_t whole = s.layers & ~(cut | gone);
        if (whole) {
            s.layers = whole;
            shapes.push_back(s);
        }
        s.cut = true;
        if (cut) {
            s.layers = cut;
            s.edge_test = edge_bored && (cut & 1u);
            shapes.push_back(s);
        }
        if (gone) {
            s.layers = gone;
            s.edge_test = false;
            s.gone = true;
            shapes.push_back(s);
        }
    }

    // The bore's circle of a via or pad: on the bored layers where it has its pad (`flashed`) and
    // where only its hole is left (`bare`), and against the outline on layers `edge`.
    void add_bores(Shape s, const CoreShape& core, const Bores& bores, std::uint64_t flashed, std::uint64_t bare, std::uint64_t edge) {
        static_cast<CoreShape&>(s) = core;
        s.bored = true;
        s.bare_hole = false;
        if (edge) {
            s.kind = SKind::Probe;
            s.layers = edge;
            shapes.push_back(s);
        }
        s.kind = SKind::Copper;
        s.edge_test = false;
        if (flashed & bores.layers) {
            s.layers = flashed & bores.layers;
            shapes.push_back(s);
        }
        if (bare & bores.layers) {
            s.layers = bare & bores.layers;
            s.bare_hole = true;
            shapes.push_back(s);
        }
    }

    // The same shape as its item's drilled hole (GetEffectiveHoleShape).
    Shape hole_of(Shape s) const {
        CoreShape h;
        if (s.src == ItemKind::Via) {
            const Via& v = board.vias[static_cast<std::size_t>(s.src_index)];
            h.a = h.b = v.at;
            h.r = v.drill / 2;
        } else {
            const HoleShape& p = board.pads[static_cast<std::size_t>(s.src_index)].hole;
            h.a = p.a;
            h.b = p.b;
            h.r = p.radius;
        }
        static_cast<CoreShape&>(s) = h;
        return s;
    }

    const std::string& uuid_of(const Shape& s) const {
        static const std::string none;
        const std::size_t i = static_cast<std::size_t>(s.src_index);
        switch (s.src) {
            case ItemKind::Track: return board.tracks[i].uuid;
            case ItemKind::Via: return board.vias[i].uuid;
            case ItemKind::Pad: return board.pads[i].uuid;
            default: return none;
        }
    }

    // Where a bored via or pad has no pad, KiCad's track test (tracks, arcs and vias against
    // everything) takes the bore's circle for the item it looks from, but the drilled hole for
    // the one it finds (testSingleLayerItemAgainstItem: FlashLayer, then GetEffectiveHoleShape).
    // It looks from the item with the lower uuid, and never from a pad.
    bool found_as_hole(const Shape& s, const Shape& other) const {
        if (!s.bored || !s.bare_hole || other.src == ItemKind::Pad) return false;
        return s.src == ItemKind::Pad || uuid_of(s) > uuid_of(other);
    }

    // The box of a via or pad as KiCad has it, which knows nothing of its bores.
    BBox via_box(const Via& v) const { return segment_box(v.at, v.at, v.size / 2); }
    BBox pad_box(const Pad& p) const {
        BBox b = p.copper[0].box;
        for (const auto& c : p.copper) grow(b, c.box);
        if (p.has_hole()) grow(b, segment_box(p.hole.a, p.hole.b, p.hole.radius));
        return b;
    }
    BBox kicad_box(const Shape& s) const {
        const std::size_t i = static_cast<std::size_t>(s.src_index);
        return s.src == ItemKind::Via ? via_box(board.vias[i]) : s.src == ItemKind::Pad ? pad_box(board.pads[i]) : core_box(s, 0);
    }

    // Does KiCad look at this pair at all? It searches from one item's box, grown by the largest
    // clearance, for the other's shape, grown as much: a bore much wider than its pad can be
    // within the clearance and out of that reach.
    bool kicad_looks(const Shape& a, const Shape& b) const {
        if (!a.bored && !b.bored) return true;
        auto reaches = [&](const Shape& from, const Shape& to, double margin) {
            BBox f = kicad_box(from), t = core_box(to, margin);
            if (to.src != ItemKind::Edge) grow(t, kicad_box(to));
            f = {f.minx - margin, f.miny - margin, f.maxx + margin, f.maxy + margin};
            return f.overlaps(t);
        };
        if (b.kind == SKind::Edge) return reaches(a, b, edge_look_margin);
        const bool pa = a.src == ItemKind::Pad, pb = b.src == ItemKind::Pad;
        if (pa == pb) return uuid_of(a) < uuid_of(b) ? reaches(a, b, look_margin) : reaches(b, a, look_margin);
        const Shape& pad = pa ? a : b;
        const Shape& other = pa ? b : a;
        return reaches(other, pad, look_margin) || (other.kind == SKind::Hole && reaches(pad, other, look_margin));
    }

    // PAD::HasCopperRemoved: does KiCad count all of the pad as gone on this layer? Nothing: it
    // depends on the polygon KiCad draws round a pad that isn't round.
    std::optional<bool> pad_removed(const Pad& p, int layer) const {
        if (!p.bores.on(layer)) return false;
        const std::int64_t bore = p.bores.cut[static_cast<std::size_t>(layer)];
        const auto max_error = static_cast<std::int64_t>(std::llround(rules.max_error));
        double low = std::max(std::round(p.drill.x / 2), std::round(p.drill.y / 2)), high = low;
        for (const PadCopper& c : p.copper) {
            const bool round = c.kind == PadShapeKind::Circle || (c.kind == PadShapeKind::Oval && c.size.x == c.size.y);
            if (round && c.offset.x == 0 && c.offset.y == 0) {
                const double r = static_cast<double>(round_pad_reach(static_cast<std::int64_t>(half_of(c.size.x)), max_error));
                low = std::max(low, r);
                high = std::max(high, r);
                continue;
            }
            const double r = far_reach(c, p.at);
            const bool corners = c.kind == PadShapeKind::Rect || c.kind == PadShapeKind::Trapezoid;
            low = std::max(low, r - 1);
            high = std::max(high, r + 1 + (corners ? 0 : 3 * static_cast<double>(max_error)));
        }
        if (static_cast<double>(bore) >= 2 * high) return true;
        if (static_cast<double>(bore) < 2 * low) return false;
        return std::nullopt;
    }

    // Tracks and arcs that connect to a via or pad on a layer where that is backdrilled or
    // post-machined (DRC_TEST_PROVIDER_CONNECTIVITY). KiCad names one such via or pad, whichever
    // it holds first in memory; here all of them.
    void bored_tracks(std::vector<Violation>& out) const {
        for (std::size_t k = 0; k < flash.bored_ends.size();) {
            const int ti = flash.bored_ends[k].track;
            const Track& t = board.tracks[static_cast<std::size_t>(ti)];
            Violation v;
            v.type = vt::kPostMachined;
            v.layer = t.layer;
            v.items = {{ItemKind::Track, ti}};
            v.pos = item_pos(ItemKind::Track, ti);
            const BoredEnd& first = flash.bored_ends[k];
            for (Vec end : {t.a, t.b})
                if (on_item(first, end, t.layer)) {
                    v.pos = end;
                    break;
                }
            for (; k < flash.bored_ends.size() && flash.bored_ends[k].track == ti; ++k)
                v.items.push_back({flash.bored_ends[k].pad ? ItemKind::Pad : ItemKind::Via, flash.bored_ends[k].index});
            out.push_back(std::move(v));
        }
    }
    bool on_item(const BoredEnd& e, Vec p, int layer) const {
        const std::size_t i = static_cast<std::size_t>(e.index);
        if (!e.pad) return length(p - board.vias[i].at) <= board.vias[i].size / 2;
        const Pad& pad = board.pads[i];
        return depth_in(pad.copper_on(layer), p) >= 0 ||
               (pad.has_hole() && closest_point_segment(p, pad.hole.a, pad.hole.b).dist <= pad.hole.radius);
    }

    // The bored vias and pads whose removed copper has other copper within `reach` of the bore on
    // that layer (the two outer faces count as one, joined over the board's edge).
    std::size_t bores_near(double reach) const {
        const std::uint64_t faces = layer_bit(0) | layer_bit(nlayers() - 1);
        std::set<std::tuple<int, int>> found;
        for (const Shape& g : shapes) {
            if (!g.gone || found.count({static_cast<int>(g.src), g.src_index})) continue;
            const std::uint64_t on = g.layers & faces ? g.layers | faces : g.layers;
            const std::size_t i = static_cast<std::size_t>(g.src_index);
            const BBox bore = core_box(g.src == ItemKind::Via ? bore_core(board.vias[i]) : bore_core(board.pads[i]), reach);
            bool near = false;
            for (const Zone& z : board.zones)
                for (const auto& f : z.fills)
                    near = near || ((on & layer_bit(f.layer)) && (z.net == 0 || z.net != g.net) && f.poly.box().overlaps(bore));
            for (std::size_t k = 0; k < shapes.size() && !near; ++k) {
                const Shape& s = shapes[k];
                near = s.kind == SKind::Copper && !s.bored && !s.gone && (s.layers & on) && (s.net == 0 || s.net != g.net) &&
                       s.box.overlaps(bore) && core_box(s, 0).overlaps(bore);  // `box` is wider, and ready
            }
            if (near) found.insert({static_cast<int>(g.src), g.src_index});
        }
        return found.size();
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
    static bool adds_radius(const Shape& s) { return s.r > 0 && !s.curved && !s.poly; }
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
        const Pad* cp = pad_of(colliding);
        if (!cp) return false;
        const Footprint& f = board.footprints[static_cast<std::size_t>(cp->footprint)];
        bool tie = false;
        for (const auto& g : f.net_tie_groups) tie = tie || !g.empty();
        if (!tie) return false;
        for (int i = f.first_pad; i < f.first_pad + f.pad_count; ++i) {
            const Pad& p = board.pads[static_cast<std::size_t>(i)];
            if (p.net != net || f.net_tie_group(p.number) < 0) continue;
            for (std::uint64_t m = layers & p.layers; m; m &= m - 1) {
                const PadCopper& c = p.copper_on(std::countr_zero(m));
                CoreShape pt;
                pt.a = pt.b = pos;
                if (p.bores.on(std::countr_zero(m))) {  // KiCad takes the bore for the pad there
                    const CoreShape cs = bore_core(p);
                    if (closest_cores(pt, cs).dist - cs.r <= rules.epsilon) return true;
                    continue;
                }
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
    // violation.
    void test(const Shape& p, const Shape& q, std::vector<Violation>& out, ResolveCache& cache) const {
        const Shape* a = &p;
        const Shape* b = &q;
        if (a->kind > b->kind) std::swap(a, b);
        if (a->src == b->src && a->item == b->item) return;  // same source item
        if (a->gone || b->gone) return;
        Shape hole_a, hole_b;
        if (any_bored) {
            const bool ha = found_as_hole(*a, *b), hb = found_as_hole(*b, *a);
            if (ha) a = &(hole_a = hole_of(*a));
            if (hb) b = &(hole_b = hole_of(*b));
        }
        std::uint64_t common = a->layers & b->layers;
        const bool pad_holes = a->kind == SKind::Hole && b->kind == SKind::Hole && (a->src == ItemKind::Pad || b->src == ItemKind::Pad);
        if (!common && !pad_holes) return;  // a pad's hole goes through every layer
        auto limit = [&](double required) { return std::max(0.0, required - rules.epsilon); };
        const Pad* pa = pad_of(*a);
        const Pad* pb = pad_of(*b);
        const char* type = nullptr;
        Requirement req;
        Closest c;
        double gap = 0;
        // The margins cover the most any rule can ask of the pair on any layer; what this
        // requirement asks can be much less, and then the boxes often answer.
        auto out_of_reach = [&] {
            return !uniform_margins && boxes_apart(a->box, b->box, a->margin + b->margin, std::max(req.value, 0.0) + 2 * kSlack);
        };
        auto measure = [&] {
            c = closest(*a, *b);
            gap = c.dist - a->r - b->r;
        };
        bool both_pads = pa && pb;
        if (a->kind == SKind::Copper && b->kind == SKind::Copper) {
            if ((pa && pa->attr == PadAttr::NPTH && a->bare_hole) || (pb && pb->attr == PadAttr::NPTH && b->bare_hole)) return;
            if (a->net == b->net && (a->net != 0 || !both_pads)) return;
            // KiCad runs testTrackClearances for copper or hole clearance. Inside
            // that test, crossings need either clearance or shorts to be enabled.
            if (!test_clearance && !test_shorts) return;
            if (!both_pads && !test_tracks) return;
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
                    measure();
                    if (gap >= largest) return;
                    type = vt::kShorting;
                } else {
                    int g = f.net_tie_group(pa->number);
                    if (g >= 0 && g == f.net_tie_group(pb->number)) return;  // a net tie
                }
            }
            if (!type) {
                req = requirement(Constraint::Clearance, *a, b, common, cache, [&] { return copper_clearance(a->net, b->net); });
                if (req.skip || req.value <= 0 || out_of_reach()) return;
                measure();
                if (!collides(gap, limit(req.value), *a, *b)) return;
                // A free pad takes the net of the track or via overlapping it: only there is it
                // exempt. Copper merely touching it (a gap of 0), or within a nanometre, is not
                // connected in KiCad and is a short (kicad-cli, KiCad 10.0.8; pad_rules P15).
                if (overlapping(gap, *a, *b)) {
                    if (pa && !pb && flash.free_pad_net[static_cast<std::size_t>(a->src_index)] == b->net) return;
                    if (pb && !pa && flash.free_pad_net[static_cast<std::size_t>(b->src_index)] == a->net) return;
                }
                Vec pos = (c.pa + c.pb) * 0.5;
                if ((a->net && net_tie_exempt(a->net, common, pos, *b)) || (b->net && net_tie_exempt(b->net, common, pos, *a))) return;
                if (a->straight && b->straight && c.dist < kEps) {
                    type = vt::kTracksCrossing;
                } else if (test_shorts && (!both_pads || (a->net && b->net)) && shorts(gap, *a, *b)) {
                    // Two pads short only when both have a net (KiCad's pad test compares net
                    // codes). Any other pair is a track, arc or via against something: KiCad's
                    // track test reports it first, and there "no net" is a net of its own (a
                    // connected item's net is never null), so touching copper is a short
                    // whichever side has no net (tools/parity_fuzz.py, KiCad 10.0.8).
                    type = vt::kShorting;
                } else {
                    // With shorts disabled, KiCad still checks the clearance of touching copper.
                    if (!test_clearance) return;
                    type = vt::kClearance;
                    req = most_severe(Constraint::Clearance, type, *a, *b, common, req, cache,
                                      [&](double v) { return v > 0 && collides(gap, limit(v), *a, *b); }, &common);
                }
                if ((type == vt::kShorting || type == vt::kTracksCrossing) && req.res && std::popcount(common) >= 2 &&
                    (resolver.layer_dependent() || area_varies(a->rkey) || area_varies(b->rkey))) {
                    std::uint64_t hits = 0;
                    for (std::uint64_t m = common; m; m &= m - 1) {
                        const int layer = std::countr_zero(m);
                        const Resolved& r = resolved(Constraint::Clearance, a->rkey, b->rkey, layer, cache);
                        if (r.severity != "ignore" && r.min.value_or(0.0) > 0) hits |= std::uint64_t{1} << layer;
                    }
                    if (hits) common = hits;
                }
            }
        } else if (a->kind == SKind::Copper && b->kind == SKind::Hole) {
            // Copper of one item against the hole of another.
            if (a->net == b->net && (a->net != 0 || !pa)) return;
            // KiCad's pad test: a pad's copper against another pad's hole only where it has a
            // pad, never within one logical pad.
            if (both_pads && (same_logical_pad(*pa, *pb) || a->bare_hole)) return;
            // A free pad's hole and a track or via of the net the pad takes.
            if (pb && !pa && flash.free_pad_net[static_cast<std::size_t>(b->src_index)] == a->net) return;
            req = requirement(Constraint::HoleClearance, *a, b, common, cache, [&] { return rules.hole_clearance; });
            if (req.skip) return;
            // KiCad's pad test (a pad's copper against a pad's hole, or a via's hole of the
            // same no net) only runs with a clearance to keep.
            if (pa && (both_pads || a->net == b->net) && req.value <= 0) return;
            if (out_of_reach()) return;
            // KiCad's pad test also looks from a pad at a via's hole, and there the pad is its bore.
            if (pa && !pb && a->bored && a->bare_hole && req.value > 0) {
                measure();
                if (!collides(gap, limit(req.value), *a, *b)) static_cast<CoreShape&>(hole_a) = bore_core(*pa);
            }
            measure();
            if (!collides(gap, limit(req.value), *a, *b)) return;
            if (b->net && net_tie_exempt(b->net, common, (b->a + b->b) * 0.5, *a)) return;
            type = vt::kHoleClearance;
            req = most_severe(Constraint::HoleClearance, type, *a, *b, common, req, cache, [&](double v) {
                return (v > 0 || !(pa && (both_pads || a->net == b->net))) && collides(gap, limit(v), *a, *b);
            }, &common);
        } else if ((a->kind == SKind::Copper && a->edge_test) || a->kind == SKind::Probe) {
            if (b->kind != SKind::Edge) return;
            // KiCad evaluates edge clearance rules on no particular layer (UNDEFINED_LAYER), so
            // a rule's (layer ...) clause doesn't limit it (DRC_ENGINE::EvalRules).
            req = requirement(Constraint::EdgeClearance, *a, b, 0, cache, [&] { return rules.edge_clearance; });
            if (req.skip || out_of_reach()) return;
            measure();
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
            measure();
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
        // KiCad 10.0.9 tests the clearance rule before it reports a short, but
        // only attaches that rule to clearance and track crossing findings.
        if (v.type != vt::kShorting) tag(v, req);
        v.unreported = a->cut || b->cut || !kicad_looks(*a, *b);
        v.layers = common;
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
                d = cs.r - closest_cores(pt, cs).dist;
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
    static constexpr double kCourtyardError = kCourtyardShrink;
    // Zone fills are made against KiCad's own polygons of a keepout's arcs: a fill vertex a few
    // um inside the outline as HyperDRC draws it isn't copper in the keepout.
    static constexpr double kFillSlack = 10000;

    AreaTable areas;
    std::vector<std::vector<int>> call_targets;   // per area call: zone or footprint indices
    std::vector<std::vector<std::uint32_t>> via_shapes, pad_shapes;  // copper and hole shapes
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
        if (!c) c = std::make_unique<Courtyard>(build_courtyard(board.footprints[fp].courtyard[side]));
        return *c;
    }

    void index_item_shapes() {
        if (shapes_indexed) return;
        shapes_indexed = true;
        via_shapes.assign(board.vias.size(), {});
        pad_shapes.assign(board.pads.size(), {});
        for (std::uint32_t i = 0; i < shapes.size(); ++i) {
            const Shape& s = shapes[i];
            if ((s.kind != SKind::Copper && s.kind != SKind::Hole) || s.bored) continue;  // cores_on adds the bore
            if (s.src == ItemKind::Via) via_shapes[static_cast<std::size_t>(s.src_index)].push_back(i);
            else if (s.src == ItemKind::Pad) pad_shapes[static_cast<std::size_t>(s.src_index)].push_back(i);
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
        if (k != ItemKind::Via && k != ItemKind::Pad) return;
        if (!hole && (k == ItemKind::Via ? board.vias[static_cast<std::size_t>(idx)].bores : board.pads[static_cast<std::size_t>(idx)].bores).on(l)) {
            Shape s;
            static_cast<CoreShape&>(s) = k == ItemKind::Via ? bore_core(board.vias[static_cast<std::size_t>(idx)])
                                                            : bore_core(board.pads[static_cast<std::size_t>(idx)]);
            s.bored = true;
            f(s);
            return;
        }
        const auto& list = (k == ItemKind::Via ? via_shapes : pad_shapes)[static_cast<std::size_t>(idx)];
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
            case ItemKind::Edge: return 0;
        }
        return 0;
    }

    bool bored(ItemKind k, int idx) const {
        const std::size_t i = static_cast<std::size_t>(idx);
        return (k == ItemKind::Via && board.vias[i].bores.layers) || (k == ItemKind::Pad && board.pads[i].bores.layers);
    }

    // Does the copper left round a via's or pad's bore meet area A on any of these layers?
    bool ring_in_area(ItemKind k, int idx, std::uint64_t layers, const Polygon& A) const {
        if (!bored(k, idx)) return false;
        const auto& list = (k == ItemKind::Via ? via_shapes : pad_shapes)[static_cast<std::size_t>(idx)];
        return std::any_of(list.begin(), list.end(), [&](std::uint32_t i) {
            return shapes[i].cut && (shapes[i].layers & layers) && penetrates(shapes[i], A, rules.epsilon);
        });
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
            case ItemKind::Via: add(via_box(board.vias[i])); break;
            case ItemKind::Pad: add(pad_box(board.pads[i])); break;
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
                // KiCad: a footprint with a bad courtyard on either side is in no area.
                if (courtyard(static_cast<std::size_t>(idx), 0).malformed || courtyard(static_cast<std::size_t>(idx), 1).malformed) return false;
                const bool sides[2] = {(a.layers & 1u) != 0, nl > 1 && (a.layers & layer_bit(nl - 1)) != 0};
                for (int side = 0; side < 2; ++side) {
                    if (!sides[side]) continue;
                    const Courtyard& c = courtyard(static_cast<std::size_t>(idx), side);
                    if (penetrates(c.first, A, eps + kCourtyardError)) return true;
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
                        if (hits_courtyard(k, idx, std::countr_zero(r), static_cast<std::size_t>(fp), side)) m |= lowest_bit(r);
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
                    if (enclosed_by(k, idx, std::countr_zero(r), za)) m |= lowest_bit(r);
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
                if (!(m & lowest_bit(r)) && collides_area(k, idx, std::countr_zero(r), za, keepout)) m |= lowest_bit(r) | any;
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
                case ItemKind::Edge:
                case ItemKind::Footprint: break;
            }
        }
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
        bool in_box = true;  // KiCad's model: counts for the box round its net (see creep_sheets)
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
        std::size_t bores_unchecked = 0; // DrcResult::creepage_bores_unchecked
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
        bool in_box = true;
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
                    list.push_back({std::move(p), ref, rkey, in_box});
                }
            }
        };
        for (const Shape& s : shapes) {
            if (s.kind != SKind::Copper) continue;
            if (s.bare_hole && s.src == ItemKind::Pad && board.pads[static_cast<std::size_t>(s.src_index)].attr == PadAttr::NPTH) continue;
            // The physical model has the copper a bore leaves. KiCad's has a bored pad as the
            // bore's circle, if any of the pad is left, and a via as below.
            if (kicad_mode ? (s.cut || s.src == ItemKind::Via) : (s.bored || s.gone)) continue;
            if (s.bored) {
                const Pad& p = board.pads[static_cast<std::size_t>(s.src_index)];
                for (std::uint64_t m = s.layers; m; m &= m - 1)
                    if (const int l = std::countr_zero(m); !pad_removed(p, l).value_or(false)) put(l, s, ref_of(s, first_edge), s.net, s.rkey);
                continue;
            }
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
                        sheets[static_cast<std::size_t>(si)].nets[static_cast<std::size_t>(s.net)].push_back({p, ref_of(s, first_edge), s.rkey, true});
                    }
                }
                continue;
            }
            for (std::uint64_t m = s.layers; m; m &= m - 1) {
                const int l = std::countr_zero(m);
                if (l < nl) put(l, s, ref_of(s, first_edge), s.net, s.rkey);
            }
        }
        // KiCad asks a via for its shape on no layer in particular (AddNetElements): its whole pad
        // on every layer it spans, also where it has only its hole, unless a bore takes it all.
        for (std::size_t i = 0; kicad_mode && i < board.vias.size(); ++i) {
            const Via& v = board.vias[i];
            CoreShape core;
            core.a = core.b = v.at;
            core.r = half_of(v.size);
            core.circle = true;
            for (int l = std::max(v.layer_from, 0); l <= v.layer_to && l < nl; ++l) {
                if (v.bores.on(l) && static_cast<double>(v.bores.cut[static_cast<std::size_t>(l)]) >= v.size) continue;
                put(l, core, {ItemKind::Via, static_cast<int>(i)}, flash.via_net[i], via_key[i]);
            }
        }
        // An unplated pad that is all hole has no copper, but KiCad takes its shape (or its
        // bore's) as if it did. It isn't in KiCad's connectivity, so not in the box round its net
        // that KiCad looks at first (NETINFO_ITEM::GetBoundingBox).
        in_box = false;
        for (std::size_t i = 0; kicad_mode && i < board.pads.size(); ++i) {
            const Pad& p = board.pads[i];
            if (p.attr != PadAttr::NPTH) continue;
            for (std::uint64_t m = p.layers & ~flash.pad[i]; m; m &= m - 1) {
                const int l = std::countr_zero(m);
                if (l >= nl || pad_removed(p, l).value_or(false)) continue;
                const ItemRef ref{ItemKind::Pad, static_cast<int>(i)};
                if (p.bores.on(l)) {
                    put(l, bore_core(p), ref, p.net, pad_key[i]);
                    continue;
                }
                const PadCopper& c = p.copper_on(l);
                for (const auto& part : c.parts) put(l, core_of(c, part), ref, p.net, pad_key[i]);
            }
        }
        in_box = true;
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
        if (any_bored && !kicad_mode) {
            stats.bores_unchecked = bores_near(worst);
        } else if (any_bored) {
            for (const Pad& p : board.pads) {
                bool unsure = false;
                for (std::uint64_t m = p.bores.layers & p.layers & all_layers(); m; m &= m - 1) unsure = unsure || !pad_removed(p, std::countr_zero(m));
                if (unsure) ++stats.bores_unchecked;
            }
        }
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
                    if (c.in_box) grow(net_box[n], c.piece);
                    has[n] = true;
                }
        // KiCad's box of nothing is a point at the origin.
        for (std::size_t n = 0; n < nn; ++n)
            if (has[n] && net_box[n].minx > net_box[n].maxx) net_box[n] = {0, 0, 0, 0};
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

    // Rule keys of the footprints, for the rules that test footprints.
    std::vector<int> fp_key;
    void make_footprint_keys() {
        if (fp_key.size() == board.footprints.size()) return;
        index_item_shapes();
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

    // ---- courtyards (DRC_TEST_PROVIDER_COURTYARD_CLEARANCE) ----

    // Bad and missing courtyards, courtyards that overlap (or are nearer than a custom rule's
    // courtyard_clearance), and pad holes in another footprint's courtyard. Front courtyards
    // are compared with front ones and back with back; a hole goes through both. Returns how
    // many footprints have a courtyard that can't be checked.
    std::size_t courtyard_checks(std::vector<Violation>& out) {
        auto wanted = [&](const char* type) { return rules.severity(type) != "ignore"; };
        const bool malformed = wanted(vt::kMalformedCourtyard), missing = wanted(vt::kMissingCourtyard);
        const bool overlap = wanted(vt::kCourtyardsOverlap);
        const bool pth = wanted(vt::kPthInCourtyard), npth = wanted(vt::kNpthInCourtyard);
        const std::size_t nf = board.footprints.size();
        if (nf == 0 || !(malformed || missing || overlap || pth || npth)) return 0;

        std::vector<char> unchecked(nf, 0);
        std::vector<CourtyardRegion> region[2];
        for (int side = 0; side < 2; ++side) region[side].resize(nf);
        for (std::size_t f = 0; f < nf; ++f) {
            const Footprint& fp = board.footprints[f];
            bool unknown = false, bad = false;
            for (int side = 0; side < 2; ++side) {
                const CourtyardContours& c = courtyard(f, side).contours;
                if (fp.courtyard_unread[side] || c.unknown) {
                    unknown = true;
                    continue;
                }
                region[side][f] = CourtyardRegion(c);
                bad |= c.fault != CourtyardFault::None;
            }
            // One finding for each place. As in KiCad, a bad side also shows what was found on the
            // other one.
            for (int side = 0; side < 2 && bad && malformed; ++side)
                for (const CourtyardMessage& m : courtyard(f, side).contours.messages) {
                    Violation v;
                    v.type = vt::kMalformedCourtyard;
                    v.layer = side ? kBackCourtyard : kFrontCourtyard;
                    v.pos = {static_cast<double>(m.at.x), static_cast<double>(m.at.y)};
                    v.items = {{ItemKind::Footprint, static_cast<int>(f)}};
                    v.detail = m.fault == CourtyardFault::Open ? "not a closed shape" : "self-intersecting";
                    out.push_back(std::move(v));
                }
            if (unknown) unchecked[f] = 1;
            else if (missing && !bad && region[0][f].empty() && region[1][f].empty() && !fp.has_attribute("allow_missing_courtyard")) {
                Violation v;
                v.type = vt::kMissingCourtyard;
                v.pos = fp.at;
                v.items = {{ItemKind::Footprint, static_cast<int>(f)}};
                out.push_back(std::move(v));
            }
        }
        if (overlap || pth || npth) courtyard_pairs(region, overlap, pth, npth, out, unchecked);
        return static_cast<std::size_t>(std::count(unchecked.begin(), unchecked.end(), 1));
    }

    // `unchecked`: set for the footprints of a pair whose answer is not known.
    void courtyard_pairs(const std::vector<CourtyardRegion> (&region)[2], bool overlap, bool pth, bool npth, std::vector<Violation>& out,
                         std::vector<char>& unchecked) {
        const int c = static_cast<int>(Constraint::CourtyardClearance);
        if (custom[c]) make_footprint_keys();
        const double margin = custom[c] ? resolver.worst(Constraint::CourtyardClearance) / 2 + kEps : kEps;
        // The courtyards, then the holes: `item` is the side of a courtyard, `src_index` the
        // footprint or the pad.
        std::vector<Shape> boxes;
        auto add = [&](ItemKind kind, std::size_t i, int side, const BBox& b) {
            Shape s;
            s.src = kind;
            s.src_index = static_cast<int>(i);
            s.item = side;
            s.box = {b.minx - margin, b.miny - margin, b.maxx + margin, b.maxy + margin};
            boxes.push_back(std::move(s));
        };
        for (int side = 0; side < 2; ++side)
            for (std::size_t f = 0; f < region[side].size(); ++f)
                if (!region[side][f].empty()) add(ItemKind::Footprint, f, side, region[side][f].box());
        const std::size_t courtyards = boxes.size();
        if (courtyards == 0) return;
        constexpr int kHeatsink = 5;  // PAD_PROP::HEATSINK
        for (std::size_t p = 0; p < board.pads.size(); ++p) {
            const Pad& pad = board.pads[p];
            if (!pad.has_hole() || pad.fab_property == kHeatsink) continue;
            if ((pad.attr == PadAttr::PTH && pth) || (pad.attr == PadAttr::NPTH && npth))
                add(ItemKind::Pad, p, 0, segment_box(pad.hole.a, pad.hole.b, pad.hole.radius));
        }

        ResolveCache cache = make_cache();
        // The clearance between two footprints' courtyards on one side (0 with no rule), or
        // nullopt where a rule turns the test off: severity ignore, or a clearance below 0.
        auto clearance = [&](int f, int g, int side, Requirement& q) -> std::optional<std::int64_t> {
            if (!custom[c]) return 0;
            const int layer = side ? nlayers() - 1 : 0;
            const Resolved& r = resolved(Constraint::CourtyardClearance, fp_key[static_cast<std::size_t>(f)], fp_key[static_cast<std::size_t>(g)], layer, cache);
            q.value = r.min.value_or(0.0);
            q.res = &r;
            if (r.severity == "ignore" || q.value < 0) return std::nullopt;
            return std::llround(q.value);
        };
        auto hole_in = [&](const Pad& pad, int f, int side) {
            const CourtyardRegion& yard = region[side][static_cast<std::size_t>(f)];
            if (yard.empty()) return false;
            Requirement q;
            if (!clearance(f, pad.footprint, side, q)) return false;
            const kicad_int::P a{std::llround(pad.hole.a.x), std::llround(pad.hole.a.y)}, b{std::llround(pad.hole.b.x), std::llround(pad.hole.b.y)};
            return yard.squared_distance(a, b, std::llround(pad.hole.radius)).has_value();
        };
        auto test = [&](const Shape& x, const Shape& y) {
            const int f = x.src_index, side = x.item;
            const int layer = side ? kBackCourtyard : kFrontCourtyard;
            Violation v;
            if (y.src == ItemKind::Pad) {
                const Pad& pad = board.pads[static_cast<std::size_t>(y.src_index)];
                // One finding for each pad and footprint: the front courtyard's, if it has one.
                if (pad.footprint == f || !hole_in(pad, f, side) || (side == 1 && hole_in(pad, f, 0))) return;
                v.type = pad.attr == PadAttr::NPTH ? vt::kNpthInCourtyard : vt::kPthInCourtyard;
                v.pos = pad.at;
                v.items = {{ItemKind::Pad, y.src_index}, {ItemKind::Footprint, f}};
            } else {
                const int g = y.src_index;
                if (!overlap || y.item != side || f == g) return;
                Requirement q;
                const auto limit = clearance(f, g, side, q);
                if (!limit) return;
                const CourtyardOverlap found = overlap_of(region[side][static_cast<std::size_t>(f)], region[side][static_cast<std::size_t>(g)], *limit);
                if (!found.known) unchecked[static_cast<std::size_t>(f)] = unchecked[static_cast<std::size_t>(g)] = 1;
                if (!found.d2) return;
                v.type = vt::kCourtyardsOverlap;
                v.pos = found.at;
                v.actual = v.gap = static_cast<double>(kicad_int::isqrt(*found.d2));
                v.required = q.value;
                v.items = {{ItemKind::Footprint, std::min(f, g)}, {ItemKind::Footprint, std::max(f, g)}};
                tag(v, q);
            }
            v.layer = layer;
            out.push_back(std::move(v));
        };
        std::vector<std::uint32_t> ids(boxes.size());
        for (std::size_t k = 0; k < boxes.size(); ++k) ids[k] = static_cast<std::uint32_t>(k);
        const Grid grid(boxes, ids);
        for (std::size_t cell = 0; cell < grid.cells(); ++cell)
            grid.pairs_in(cell, [&](std::uint32_t i, std::uint32_t j) {
                if (i < courtyards) test(boxes[i], boxes[j]);
            });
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
            else if (k == ItemKind::Footprint) v.layer = lowest_layer(item_layers(k, idx));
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
        if (custom_rules) make_footprint_keys();
        auto key_of = [&](ItemKind k, int idx) {
            const std::size_t i = static_cast<std::size_t>(idx);
            switch (k) {
                case ItemKind::Track: return track_key[i];
                case ItemKind::Via: return via_key[i];
                case ItemKind::Pad: return pad_key[i];
                case ItemKind::Zone: return zone_key[i];
                case ItemKind::Footprint: return fp_key[i];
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
            bool boxed = false, missed = false;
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
                if (A.empty() || box.minx > box.maxx) continue;
                // KiCad doesn't see an area that only a bore wider than the item's box meets, nor
                // one that only the copper round a narrower bore meets: such an item is counted.
                const bool seen = A.box().overlaps(box);
                if (!seen && !bored(k, idx)) continue;
                bool hit = false;
                if (k == ItemKind::Footprint) {
                    hit = collides_area(k, idx, -1, *kz, true);
                } else {
                    for (std::uint64_t r = common; r && !hit; r &= r - 1) hit = collides_area(k, idx, std::countr_zero(r), *kz, true);
                }
                missed = missed || (hit && !seen) || (!hit && ring_in_area(k, idx, common, A));
                if (hit && seen) {
                    report(k, idx, item_pos(k, idx), -1, "", keepout_name(*kz));
                    return;
                }
            }
            if (missed) {
                report(k, idx, item_pos(k, idx), -1, "", "");
                out.back().unreported = true;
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
        // Holes: only custom rules disallow them (keepouts never do).
        if (custom_rules) {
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

    void zone_violation(const char* type, double gap, const Requirement& req, int layer, const Closest& c, ItemRef ra, ItemRef rb,
                        std::vector<Violation>& out, bool unreported = false) const {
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
        v.unreported = unreported;
        v.layers = layer_bit(layer);
        out.push_back(std::move(v));
    }

    // An item (or an outline piece) against one filled polygon of a zone, as KiCad's
    // testItemAgainstZone and its edge clearance test do: clearance only (an item over a pour
    // is a clearance violation with nothing to spare), never against the zone's own net. `zs` is
    // zone_shape(zi).
    void test_zone(const Shape& s, std::size_t zi, const Shape& zs, const ZoneFill& f, std::vector<Violation>& out,
                   ResolveCache& cache) const {
        const Zone& z = board.zones[zi];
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
            if (!(s.layers & on) || s.gone) return;
            // KiCad skips zone copper clearance for an unflashed NPTH pad (testItemAgainstZone).
            if (s.kind == SKind::Copper && s.src == ItemKind::Pad && board.pads[static_cast<std::size_t>(s.src_index)].attr == PadAttr::NPTH && s.bare_hole)
                return;
            // A pad's hole goes through the board, but KiCad tests it against zones only on
            // the pad's own layers.
            if (s.kind == SKind::Hole && s.src == ItemKind::Pad && !(board.pads[static_cast<std::size_t>(s.src_index)].layers & on)) return;
            if (z.net != 0 && s.net == z.net) return;
            if (s.kind == SKind::Copper) {
                req = requirement(Constraint::Clearance, s, &zs, on, cache,
                                  [&] { return std::max(copper_clearance(s.net, z.net), z.clearance.value_or(0.0)); });
                type = vt::kClearance;
            } else {
                req = requirement(Constraint::HoleClearance, s, &zs, on, cache, [&] { return rules.hole_clearance; });
                type = vt::kHoleClearance;
            }
            if (req.skip || req.value <= 0) return;
        } else {
            return;
        }
        if (!uniform_margins && boxes_apart(s.box, f.poly.box(), s.margin, std::max(req.value, 0.0) + 2 * kSlack)) return;
        const double lim = limit(req.value);
        Closest c = closest_cores(s, fill, lim + s.r + 1);
        const double gap = c.dist - s.r;
        // A zone's fill measures from its outline (see collides()).
        if (std::abs(gap) <= kTouch ? !(lim > 0 || !adds_radius(s)) : gap >= lim) return;
        // KiCad only looks as far as this clearance from the item's own box, so it misses copper
        // near a bore that is wider than the pad. (It tests that box against the box of each
        // triangle of the fill, which can reach further than the triangle; one box round the
        // whole fill is used here, so a pair KiCad misses can be reported.)
        bool unreported = s.cut;
        if (s.bored && !unreported) {
            const BBox k = kicad_box(s);
            unreported = !BBox{k.minx - lim, k.miny - lim, k.maxx + lim, k.maxy + lim}.overlaps(f.poly.box());
        }
        zone_violation(type, gap, req, f.layer, c, ref_of(s, first_edge), {ItemKind::Zone, static_cast<int>(zi)}, out, unreported);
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
                    // teardrop like an item, within the most the rules can ask of the two.
                    const double grow = teardrop ? zone_margin[za] + zone_margin[zb] : 0;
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
    // Two footprints can overlap on both sides of the board: a finding for each.
    return std::make_tuple(type_group(v.type), ref_key(a), ref_key(b), v.layer < -1 ? v.layer : 0, v.unreported);
}

}  // namespace

DrcResult run_drc(const Board& board, const Rules& rules, const DrcOptions& opt) {
    auto t0 = std::chrono::steady_clock::now();
    DrcResult res;
    StageTimes* times = &res.times;
    // Building the checker: its whole time, less connectivity and area classes timed inside.
    StageTimer build(times, Stage::BuildShapes);
    Checker ck(board, rules, opt.propagate_nets, opt.uniform_margins, times);
    build.stop();
    res.times[Stage::BuildShapes] -= res.times[Stage::Connectivity] + res.times[Stage::AreaClasses];
    res.ambiguous_nets = ck.flash.ambiguous;
    {
        StageTimer t(times, Stage::SingleItemChecks);
        ResolveCache cache = ck.make_cache();
        ck.single_item_checks(res.violations, cache, res.track_lengths_unchecked);
        res.track_joints_unchecked = ck.track_angle_checks(res.violations, cache);
        ck.bored_tracks(res.violations);
        via_centre_checks(board, ck.flash.track_vias, res.violations);  // no pairs: the type is ignored
    }
    {
        StageTimer t(times, Stage::Keepouts);
        ck.keepout_checks(res.violations);
    }
    {
        StageTimer t(times, Stage::Courtyards);
        res.courtyards_unchecked = ck.courtyard_checks(res.violations);
    }
    if (opt.creepage) {
        StageTimer t(times, Stage::Creepage);
        const auto st = ck.creepage_checks(res.violations, opt.creepage_kicad);
        res.creepage_pairs = st.pairs;
        res.creepage_searches = st.searches;
        res.creepage_arcs_unchecked = st.arcs_unreached;
        res.creepage_bores_unchecked = st.bores_unchecked;
    }
    res.shapes = ck.shapes.size();

    if (!ck.shapes.empty()) {
        StageTimer broad(times, Stage::BroadPhase);
        const BroadPhase bp(ck.shapes);
        broad.stop();
        StageTimer narrow(times, Stage::NarrowPhase);
        unsigned hw = std::max(1u, std::thread::hardware_concurrency());
        std::size_t want = opt.threads > 0 ? static_cast<std::size_t>(opt.threads) : hw;
        // The work: the pairs inside each grid, cell by cell, and each wide shape against the
        // narrow ones. About 8 chunks of each per thread for load balance, at most 256 cells (64
        // wide shapes, which are more work) each.
        enum class Part { Fine, Coarse, Across };
        struct Chunk {
            Part part;
            std::size_t begin, end;
        };
        std::vector<Chunk> chunks;
        auto split = [&](Part part, std::size_t n, std::size_t most) {
            const std::size_t size = std::clamp<std::size_t>(n / (want * 8), 1, most);
            for (std::size_t i = 0; i < n; i += size) chunks.push_back({part, i, std::min(n, i + size)});
        };
        split(Part::Fine, bp.fine.cells(), 256);
        split(Part::Coarse, bp.coarse.cells(), 256);
        if (!bp.narrow.empty()) split(Part::Across, bp.wide.size(), 64);
        int nthreads = static_cast<int>(std::clamp<std::size_t>(want, 1, chunks.size()));
        res.threads_used = nthreads;

        std::atomic<std::size_t> next{0};
        std::vector<std::vector<Violation>> found(static_cast<std::size_t>(nthreads));
        std::vector<std::size_t> tested(static_cast<std::size_t>(nthreads), 0);
        std::exception_ptr error;
        std::mutex error_mu;
        auto work = [&](int w) {
            try {
                auto& out = found[static_cast<std::size_t>(w)];
                ResolveCache cache = ck.make_cache();
                std::size_t n = 0;
                // Always the lower index first, so a pair's answer doesn't depend on its grid.
                auto pair = [&](std::uint32_t i, std::uint32_t j) {
                    ++n;
                    ck.test(ck.shapes[std::min(i, j)], ck.shapes[std::max(i, j)], out, cache);
                };
                for (std::size_t k; (k = next.fetch_add(1)) < chunks.size();) {
                    const Chunk& chunk = chunks[k];
                    for (std::size_t i = chunk.begin; i < chunk.end; ++i) {
                        if (chunk.part == Part::Across)
                            bp.fine.each_near(ck.shapes[bp.wide[i]].box, [&](std::uint32_t j) { pair(bp.wide[i], j); });
                        else
                            (chunk.part == Part::Fine ? bp.fine : bp.coarse).pairs_in(i, pair);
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
        // Zone fills against everything near them: each fill looks at the cells under it in both
        // grids.
        std::vector<std::pair<std::size_t, const ZoneFill*>> fills_todo;
        for (std::size_t zi = 0; zi < board.zones.size(); ++zi)
            if (!board.zones[zi].rule_area)
                for (const auto& f : board.zones[zi].fills) fills_todo.emplace_back(zi, &f);
        std::atomic<std::size_t> next_fill{0};
        std::vector<std::vector<Violation>> zfound(static_cast<std::size_t>(nthreads));
        auto zone_work = [&](int w) {
            try {
                ResolveCache cache = ck.make_cache();
                for (;;) {
                    std::size_t k = next_fill.fetch_add(1);
                    if (k >= fills_todo.size()) break;
                    const auto [zi, f] = fills_todo[k];
                    const Shape zs = ck.zone_shape(zi);
                    const BBox& pb = f->poly.box();
                    const double zm = ck.zone_margin[zi];
                    const BBox fb{pb.minx - zm, pb.miny - zm, pb.maxx + zm, pb.maxy + zm};
                    auto near = [&, zi = zi, f = f](std::uint32_t i) { ck.test_zone(ck.shapes[i], zi, zs, *f, zfound[static_cast<std::size_t>(w)], cache); };
                    bp.fine.each_near(fb, near);
                    bp.coarse.each_near(fb, near);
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
        ResolveCache cache = ck.make_cache();
        ck.zone_pairs(res.violations, cache);
    }
    StageTimer sort_timer(times, Stage::Sort);

    // Like KiCad, report a hole clearance on a layer only when the same two items have no copper
    // violation on that layer (unless all track errors are wanted, which KiCad's pad to pad test
    // ignores). Run before deduplication so every copper-violating layer of a pair is seen even
    // when deduplication keeps a single finding per type.
    {
        std::map<std::pair<std::tuple<int, int>, std::tuple<int, int>>, std::uint64_t> copper_layers;
        for (const auto& v : res.violations)
            if (!v.unreported && v.items.size() == 2 &&
                (v.type == std::string(vt::kClearance) || v.type == std::string(vt::kShorting) || v.type == std::string(vt::kTracksCrossing)))
                copper_layers[std::minmax(ref_key(v.items[0]), ref_key(v.items[1]))] |= v.layers;
        if (!copper_layers.empty())
            res.violations.erase(std::remove_if(res.violations.begin(), res.violations.end(),
                                                [&](Violation& v) {
                                                    if (v.unreported || v.type != std::string(vt::kHoleClearance)) return false;
                                                    bool pads = v.items[0].kind == ItemKind::Pad && v.items[1].kind == ItemKind::Pad;
                                                    // KiCad's zone test reports both, always.
                                                    if (v.items[0].kind == ItemKind::Zone || v.items[1].kind == ItemKind::Zone) return false;
                                                    if (opt.all_track_errors && !pads) return false;
                                                    auto it = copper_layers.find(std::minmax(ref_key(v.items[0]), ref_key(v.items[1])));
                                                    if (it == copper_layers.end()) return false;
                                                    const std::uint64_t remaining = v.layers & ~it->second;
                                                    if (remaining == 0) return true;
                                                    v.layers = remaining;
                                                    v.layer = std::popcount(remaining) == 1 ? lowest_layer(remaining) : -1;
                                                    return false;
                                                }),
                                 res.violations.end());
    }

    // One violation per item pair and type (an outline is several pieces): keep the worst,
    // then sort so the output doesn't depend on the thread count. The worst gives the type.
    // KiCad reports each layer of a pair, and a rule can make one layer a warning and a
    // different layer an error: of the findings of that type, keep an error before a warning.
    // Each fault of a malformed courtyard is a finding of its own.
    std::sort(res.violations.begin(), res.violations.end(), [](const Violation& x, const Violation& y) {
        auto kx = violation_key(x), ky = violation_key(y);
        if (kx != ky) return kx < ky;
        if (x.actual != y.actual) return x.actual < y.actual;
        // Two that overlap both have 0 there (the hole of each via in the copper of the other).
        if (x.gap != y.gap) return x.gap < y.gap;
        if (std::tie(x.pos.x, x.pos.y) != std::tie(y.pos.x, y.pos.y)) return std::tie(x.pos.x, x.pos.y) < std::tie(y.pos.x, y.pos.y);
        // A bored pair has a shape per set of layers, often at the same distance and place: the
        // largest requirement first, then deterministic tie-breakers.
        return std::tie(y.required, x.type, x.layer, x.layers, x.rule, x.detail) <
               std::tie(x.required, y.type, y.layer, y.layers, y.rule, y.detail);
    });
    // KiCad looks at each layer, so a pair that is a short on one layer is a clearance finding too
    // where it is only too close on another (a bore, a padstack or an unused pad makes the copper
    // of one differ between layers). For the same type, keep an error before a warning.
    {
        auto rank = [&](const Violation& v) { return severity_rank(v.rule_severity.empty() ? rules.severity(v.type) : v.rule_severity); };
        std::vector<Violation> kept;
        for (std::size_t k = 0, end = 0; k < res.violations.size(); k = end) {
            if (res.violations[k].type == vt::kMalformedCourtyard) {
                kept.push_back(std::move(res.violations[k]));
                end = k + 1;
                continue;
            }
            // The key refers to the violation's own type: the group's end comes before any move.
            for (end = k + 1; end < res.violations.size() && violation_key(res.violations[end]) == violation_key(res.violations[k]);) ++end;
            const std::size_t first = kept.size();
            std::uint64_t covered = res.violations[k].layers;
            kept.push_back(std::move(res.violations[k]));
            for (std::size_t n = k + 1; n < end; ++n) {
                Violation& v = res.violations[n];
                auto same = std::find_if(kept.begin() + static_cast<std::ptrdiff_t>(first), kept.end(),
                                         [&](const Violation& w) { return w.type == v.type; });
                if (same != kept.end()) {
                    covered |= v.layers;
                    if (rank(v) > rank(*same)) *same = std::move(v);
                    continue;
                }
                if (type_group(v.type) != vt::kClearance) continue;
                const bool elsewhere = (v.layers & ~covered) != 0;
                covered |= v.layers;
                if (elsewhere) kept.push_back(std::move(v));
            }
        }
        res.violations = std::move(kept);
    }
    std::stable_sort(res.violations.begin(), res.violations.end(),
                     [](const Violation& x, const Violation& y) { return x.type < y.type; });

    // Pairs too close at a bore that KiCad doesn't report: counted, unless the pair has a finding.
    // A bore in an area that bars its via or pad has one item, and counts as a pair with the area.
    if (ck.any_bored) {
        auto pair_of = [](const Violation& v) { return std::minmax({ref_key(v.items.front()), ref_key(v.items.back())}); };
        std::set<std::pair<decltype(ref_key(ItemRef{})), decltype(ref_key(ItemRef{}))>> reported, missed;
        for (const auto& v : res.violations)
            if (v.items.size() == 2 && !v.unreported && v.type != vt::kPostMachined) reported.insert(pair_of(v));
        for (const auto& v : res.violations)
            if (v.unreported && rules.severity(v.type) != "ignore" && !reported.count(pair_of(v))) missed.insert(pair_of(v));
        res.bores_unreported = missed.size();
        res.violations.erase(std::remove_if(res.violations.begin(), res.violations.end(), [](const Violation& v) { return v.unreported; }),
                             res.violations.end());
    }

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
            v.nets.push_back(n);
        }
    }

    sort_timer.stop();
    res.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return res;
}

}  // namespace hd
