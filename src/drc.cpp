// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/drc.hpp"

#include "core_shape.hpp"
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
#include <limits>
#include <map>
#include <mutex>
#include <numbers>
#include <optional>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>

namespace hd {

const char* kind_name(ItemKind k) {
    switch (k) {
        case ItemKind::Track: return "track";
        case ItemKind::Via: return "via";
        case ItemKind::Edge: return "edge";
        case ItemKind::Pad: return "pad";
        case ItemKind::Zone: return "zone";
    }
    return "?";
}

namespace {

// Board values are whole nanometres: sizes closer than half of one are equal, and centre
// lines closer than that touch.
constexpr double kEps = 0.5;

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
    int rkey = 0;           // what rule conditions see of its item (an interned RuleItem)
    BBox box;
};

std::uint64_t span_mask(int from, int to) {
    std::uint64_t m = 0;
    for (int l = std::max(from, 0); l <= to && l < 64; ++l) m |= std::uint64_t{1} << l;
    return m;
}

int lowest_layer(std::uint64_t m) { return m ? std::countr_zero(m) : -1; }

ItemRef ref_of(const Shape& s, const std::vector<int>& first_edge) {
    if (s.src == ItemKind::Edge) return {ItemKind::Edge, first_edge[static_cast<std::size_t>(s.item)]};
    return {s.src, s.src_index};
}

// Exact distance between two shapes' cores, closest points in (p, q) order.
Closest closest(const Shape& p, const Shape& q) { return closest_cores(p, q); }

auto ref_key(const ItemRef& r) { return std::make_tuple(static_cast<int>(r.kind), r.index); }

class Grid {
public:
    Grid(const std::vector<Shape>& shapes) {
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
    std::optional<bool> area(AreaFn, std::string_view, const RuleItem&, int) const override { return std::nullopt; }

private:
    const Board& b_;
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
    std::map<std::tuple<int, bool, int, int, std::uint64_t, int, double, double, double, int, int, int, std::string, double>, int> rule_index;
    std::vector<int> track_key, via_key, pad_key, zone_key;
    Connectivity flash;                          // propagated nets; where vias and pads have copper
    std::vector<int> castellated;                // pads whose holes tracks may cross the edge in
    int edge_key = 0;
    bool custom[static_cast<int>(Constraint::Other) + 1] = {};

    Checker(const Board& b, const Rules& r, bool propagate)
        : board(b), rules(r), world(b, r), resolver(r, r.custom.get(), world), flash(compute_connectivity(b, propagate)) {
        for (int c = 0; c <= static_cast<int>(Constraint::Other); ++c) custom[c] = resolver.has_custom(static_cast<Constraint>(c));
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
    }

    // Items that look the same to every rule condition share one key, so resolved constraints
    // are cached per kind of item, not per item. Sizes only count when a condition asks.
    bool sizes_matter = true;
    bool footprints_matter = true;
    int intern(const RuleItem& it) {
        auto key = std::make_tuple(static_cast<int>(it.type), it.connected, it.net, it.layer, it.layers, it.via_type,
                                   sizes_matter ? it.width : 0.0, sizes_matter ? it.diameter : 0.0, sizes_matter ? it.hole : 0.0,
                                   footprints_matter ? it.footprint : -1, it.pad_type, it.pad_shape,
                                   footprints_matter ? std::string(it.pad_number) : std::string(), it.local_clearance);
        auto [pos, added] = rule_index.emplace(key, static_cast<int>(rule_items.size()));
        if (added) rule_items.push_back(it);
        return pos->second;
    }

    void make_rule_items() {
        sizes_matter = false;
        footprints_matter = false;
        if (rules.custom)
            for (const auto& r : rules.custom->rules) {
                if (r.condition && r.condition->uses_sizes) sizes_matter = true;
                if (r.condition && r.condition->uses_footprint) footprints_matter = true;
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
            zone_key.push_back(intern(it));
        }
        RuleItem edge;
        edge.type = RuleItemType::Graphic;
        edge_key = intern(edge);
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
        } else if (!resolver.layer_dependent()) {
            take(lowest_layer(layers));
        } else {
            for (std::uint64_t m = layers; m; m &= m - 1) take(std::countr_zero(m));
        }
        q.skip = !q.res;
        return q;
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

    void build_shapes() {
        const double margin = std::max(rules.max_distance(), max_override()) / 2 + kEps;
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
            s.rkey = edge_key;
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
            if (p.has_hole() && on) {
                Shape s = base;
                s.kind = SKind::Hole;
                s.layers = on;
                hole_core(s);
                shapes.push_back(s);
            }
            // KiCad counts a non-plated slot as board outline (it is milled).
            if (p.attr == PadAttr::NPTH && p.has_hole() && p.drill.x != p.drill.y) {
                Shape s = base;
                s.kind = SKind::Edge;
                s.layers = all_layers;
                s.rkey = edge_key;
                hole_core(s);
                shapes.push_back(s);
            }
        }
        for (auto& s : shapes) s.box = core_box(s, margin);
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

    const std::string& uuid_of(const Shape& s) const {
        static const std::string none;
        switch (s.src) {
            case ItemKind::Track: return board.tracks[static_cast<std::size_t>(s.src_index)].uuid;
            case ItemKind::Via: return board.vias[static_cast<std::size_t>(s.src_index)].uuid;
            case ItemKind::Pad: return board.pads[static_cast<std::size_t>(s.src_index)].uuid;
            case ItemKind::Edge: return board.edges[static_cast<std::size_t>(s.src_index)].uuid;
            case ItemKind::Zone: return board.zones[static_cast<std::size_t>(s.src_index)].uuid;
        }
        return none;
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
    // with pads of the same real net; overlapping copper is a short when the right item has
    // a net (or, for two straight tracks whose centre lines meet, a crossing), else a
    // clearance violation.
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
        const char* type = nullptr;
        Requirement req;
        Closest c;
        double gap = 0;
        auto measure = [&] {
            c = closest(*a, *b);
            gap = c.dist - a->r - b->r;
        };
        bool both_pads = pa && pb;
        if (a->kind == SKind::Copper && b->kind == SKind::Copper) {
            if (a->net == b->net && (a->net != 0 || !both_pads)) return;
            if (both_pads && pa->footprint == pb->footprint) {
                const Footprint& f = board.footprints[static_cast<std::size_t>(pa->footprint)];
                if (same_logical_pad(*pa, *pb)) {
                    // One logical pad: its copper must be on one net (it is reported wherever
                    // KiCad looks, within the largest clearance).
                    if (pa->net == 0 || pb->net == 0 || pa->net == pb->net) return;
                    auto unconnected = [&](int n) {
                        return short_net_name(board.nets[static_cast<std::size_t>(n)]).rfind("unconnected-(", 0) == 0;
                    };
                    if (unconnected(pa->net) && unconnected(pb->net)) return;
                    measure();
                    if (gap >= std::max(rules.max_distance(), max_override())) return;
                    type = vt::kShorting;
                } else {
                    int g = f.net_tie_group(pa->number);
                    if (g >= 0 && g == f.net_tie_group(pb->number)) return;  // a net tie
                }
            }
            if (!type) {
                req = requirement(Constraint::Clearance, *a, b, common, cache, [&] { return copper_clearance(a->net, b->net); });
                if (req.skip || req.value <= 0) return;
                measure();
                if (gap >= limit(req.value)) return;
                // A free pad takes the net of the track or via touching it.
                if (gap <= 0) {
                    if (pa && !pb && flash.free_pad_net[static_cast<std::size_t>(a->src_index)] == b->net) return;
                    if (pb && !pa && flash.free_pad_net[static_cast<std::size_t>(b->src_index)] == a->net) return;
                }
                Vec pos = (c.pa + c.pb) * 0.5;
                if ((a->net && net_tie_exempt(a->net, common, pos, *b)) || (b->net && net_tie_exempt(b->net, common, pos, *a))) return;
                if (a->straight && b->straight && c.dist < kEps) {
                    type = vt::kTracksCrossing;
                } else if (gap <= 0) {
                    // A short needs a net on the item KiCad tests second: for two pads both,
                    // otherwise the one with the larger uuid.
                    bool shorting;
                    if (both_pads) shorting = a->net && b->net;
                    else shorting = (uuid_of(*a) > uuid_of(*b) ? a->net : b->net) != 0;
                    type = shorting ? vt::kShorting : vt::kClearance;
                } else {
                    type = vt::kClearance;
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
            measure();
            if (gap >= limit(req.value) && gap > 0) return;  // KiCad's Collide: touching counts
            if (b->net && net_tie_exempt(b->net, common, (b->a + b->b) * 0.5, *a)) return;
            type = vt::kHoleClearance;
        } else if ((a->kind == SKind::Copper && a->edge_test) || a->kind == SKind::Probe) {
            if (b->kind != SKind::Edge) return;
            req = requirement(Constraint::EdgeClearance, *a, b, a->layers, cache, [&] { return rules.edge_clearance; });
            if (req.skip) return;
            measure();
            if (gap >= limit(req.value) && gap > 0) return;  // KiCad's Collide: touching counts
            // Tracks may run off the board inside the holes of castellated pads.
            if (a->src == ItemKind::Track)
                for (int ci : castellated) {
                    const Pad& cp = board.pads[static_cast<std::size_t>(ci)];
                    if (cp.has_hole() && closest_point_segment(c.pa, cp.hole.a, cp.hole.b).dist <= cp.hole.radius) return;
                }
            type = vt::kEdgeClearance;
            common = a->layers;
        } else if (a->kind == SKind::Hole && b->kind == SKind::Hole) {
            // KiCad's hole to hole test: drilled holes only (round pad holes; slots are milled
            // later), and not two laser-drilled microvias.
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
        if (ref_key(rb) < ref_key(ra)) std::swap(ra, rb);
        v.items = {ra, rb};
        tag(v, req);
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
                width = ydist < xdist ? std::abs(half_of(p.drill.y) - half_of(front.size.y))
                                      : std::abs(half_of(p.drill.x) - half_of(front.size.x));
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
        if (ref_key(rb) < ref_key(ra)) std::swap(ra, rb);
        v.items = {ra, rb};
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
            req = requirement(Constraint::EdgeClearance, zs, &s, on, cache, [&] { return rules.edge_clearance; });
            if (req.skip) return;
            type = vt::kEdgeClearance;
        } else if (s.kind == SKind::Copper || s.kind == SKind::Hole) {
            if (!(s.layers & on)) return;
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
        const double lim = limit(req.value);
        Closest c = closest_cores(s, fill, lim + s.r + 1);
        const double gap = c.dist - s.r;
        if (gap >= lim && gap > 0) return;  // KiCad's Collide: touching counts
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

    // Track width, via diameter, via drill and annular ring, as KiCad checks them: against the
    // min and the max of the constraint that applies, with no epsilon (sizes are whole nm).
    // Microvias get the board's microvia minimums, and their drill its own violation type.
    void single_item_checks(std::vector<Violation>& out, ResolveCache& cache) const {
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
            } else {
                const Resolved r = resolver.resolve(c, rule_items[static_cast<std::size_t>(key)], nullptr, layer);
                minimum = r.min.value_or(0.0);
            }
            double required = 0;
            if (minimum > 0 && actual < minimum) required = minimum;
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
    return std::make_tuple(type_group(v.type), ref_key(a), ref_key(b));
}

}  // namespace

DrcResult run_drc(const Board& board, const Rules& rules, const DrcOptions& opt) {
    auto t0 = std::chrono::steady_clock::now();
    DrcResult res;
    Checker ck(board, rules, opt.propagate_nets);
    {
        ResolveCache cache;
        ck.single_item_checks(res.violations, cache);
    }
    res.shapes = ck.shapes.size();

    if (!ck.shapes.empty()) {
        Grid grid(ck.shapes);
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

        // Zone fills against everything near them: each fill looks at the grid cells under it.
        std::vector<std::pair<std::size_t, const ZoneFill*>> fills_todo;
        for (std::size_t zi = 0; zi < board.zones.size(); ++zi)
            if (!board.zones[zi].rule_area)
                for (const auto& f : board.zones[zi].fills) fills_todo.emplace_back(zi, &f);
        const double zm = ck.zone_margin() / 2;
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
        ResolveCache cache;
        ck.zone_pairs(res.violations, cache);
    }

    // One violation per item pair and type (an outline is several pieces): keep the worst,
    // then sort so the output doesn't depend on the thread count.
    std::sort(res.violations.begin(), res.violations.end(), [](const Violation& x, const Violation& y) {
        auto kx = violation_key(x), ky = violation_key(y);
        if (kx != ky) return kx < ky;
        if (x.actual != y.actual) return x.actual < y.actual;
        return std::tie(x.pos.x, x.pos.y) < std::tie(y.pos.x, y.pos.y);
    });
    res.violations.erase(std::unique(res.violations.begin(), res.violations.end(),
                                     [](const Violation& x, const Violation& y) { return violation_key(x) == violation_key(y); }),
                         res.violations.end());
    std::stable_sort(res.violations.begin(), res.violations.end(),
                     [](const Violation& x, const Violation& y) { return x.type < y.type; });

    // Like KiCad, report a hole clearance only when the same two items have no copper
    // violation: one finding per pair (unless all track errors are wanted, which KiCad's pad
    // to pad test ignores).
    std::set<std::pair<std::tuple<int, int>, std::tuple<int, int>>> copper_pairs;
    for (const auto& v : res.violations)
        if (v.items.size() == 2 && (v.type == std::string(vt::kClearance) || v.type == std::string(vt::kShorting) ||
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
        auto edge_of = [](const Violation& v) { return v.items[0].kind == ItemKind::Edge ? v.items[0] : v.items[1]; };
        auto item_of = [](const Violation& v) { return v.items[0].kind == ItemKind::Edge ? v.items[1] : v.items[0]; };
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

    res.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return res;
}

}  // namespace hd
