// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/drc.hpp"

#include "hd/constraints.hpp"
#include "hd/dru.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <map>
#include <mutex>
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
    }
    return "?";
}

namespace {

// Board values are whole nanometres: sizes closer than half of one are equal, and centre
// lines closer than that touch.
constexpr double kEps = 0.5;

enum class SKind : std::uint8_t { Copper, Hole, Edge };

struct Shape {
    SKind kind = SKind::Copper;
    ItemKind src = ItemKind::Track;
    int src_index = 0;  // index into the board vector of `src`
    int item = 0;       // identity of the source item within `src` (outline pieces share one)
    Vec a, b;
    bool curved = false;
    Arc arc;            // when curved
    double r = 0;
    std::uint64_t layers = 0;
    int net = 0;
    bool straight = false;  // a straight track (not an arc, via or outline)
    int rkey = 0;           // what rule conditions see of its item (an interned RuleItem)
    BBox box;
};

std::uint64_t span_mask(int from, int to) {
    std::uint64_t m = 0;
    for (int l = from; l <= to && l < 64; ++l) m |= std::uint64_t{1} << l;
    return m;
}

int lowest_layer(std::uint64_t m) { return m ? std::countr_zero(m) : -1; }

ItemRef ref_of(const Shape& s, const std::vector<int>& first_edge) {
    if (s.src == ItemKind::Edge) return {ItemKind::Edge, first_edge[static_cast<std::size_t>(s.item)]};
    return {s.src, s.src_index};
}

// Exact distance between two shapes' centre lines, closest points in (p, q) order.
Closest closest(const Shape& p, const Shape& q) {
    if (!p.curved && !q.curved) return closest_segments(p.a, p.b, q.a, q.b);
    if (p.curved && q.curved) return closest_arcs(p.arc, q.arc);
    if (q.curved) return closest_segment_arc(p.a, p.b, q.arc);
    Closest c = closest_segment_arc(q.a, q.b, p.arc);
    return {c.dist, c.pb, c.pa};
}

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
    std::string_view footprint_reference(int) const override { return {}; }
    std::string_view footprint_lib_id(int) const override { return {}; }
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
    std::map<std::tuple<int, bool, int, int, std::uint64_t, int, double, double, double, int>, int> rule_index;
    std::vector<int> track_key, via_key;
    int edge_key = 0;
    bool custom[static_cast<int>(Constraint::Other) + 1] = {};

    Checker(const Board& b, const Rules& r)
        : board(b), rules(r), world(b, r), resolver(r, r.custom.get(), world) {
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
    int intern(const RuleItem& it) {
        auto key = std::make_tuple(static_cast<int>(it.type), it.connected, it.net, it.layer, it.layers, it.via_type,
                                   sizes_matter ? it.width : 0.0, sizes_matter ? it.diameter : 0.0, sizes_matter ? it.hole : 0.0,
                                   it.footprint);
        auto [pos, added] = rule_index.emplace(key, static_cast<int>(rule_items.size()));
        if (added) rule_items.push_back(it);
        return pos->second;
    }

    void make_rule_items() {
        sizes_matter = false;
        if (rules.custom)
            for (const auto& r : rules.custom->rules)
                if (r.condition && r.condition->uses_sizes) sizes_matter = true;
        const int nl = static_cast<int>(board.copper_layers.size());
        for (const Track& t : board.tracks) {
            RuleItem it;
            it.type = t.arc ? RuleItemType::Arc : RuleItemType::Track;
            it.connected = true;
            it.net = t.net;
            it.layer = t.layer;
            it.layers = span_mask(t.layer, t.layer);
            it.width = t.width;
            track_key.push_back(intern(it));
        }
        for (const Via& v : board.vias) {
            RuleItem it;
            it.type = RuleItemType::Via;
            it.connected = true;
            it.net = v.net;
            it.layers = span_mask(v.layer_from, v.layer_to);
            it.via_type = static_cast<int>(v.type);
            it.diameter = v.size;
            it.hole = v.drill;
            via_key.push_back(intern(it));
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

    void build_shapes() {
        const double margin = rules.max_distance() / 2 + kEps;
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
            s.net = t.net;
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
            s.layers = span_mask(v.layer_from, v.layer_to);
            s.net = v.net;
            s.rkey = via_key[i];
            s.kind = SKind::Copper;
            s.r = v.size / 2;
            shapes.push_back(s);
            s.kind = SKind::Hole;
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
        for (auto& s : shapes) s.box = s.curved ? arc_box(s.arc, s.r + margin) : segment_box(s.a, s.b, s.r + margin);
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

    // Narrow phase for one pair; appends at most one violation. Follows KiCad's DRC: distance
    // rules are relaxed by the DRC epsilon, items of the same net (no net included) never
    // conflict, and overlapping copper is a short (or, for two straight tracks whose centre
    // lines meet, a crossing) rather than a clearance violation.
    void test(const Shape& p, const Shape& q, std::vector<Violation>& out, ResolveCache& cache) const {
        const Shape* a = &p;
        const Shape* b = &q;
        if (a->kind > b->kind) std::swap(a, b);
        if (a->src == b->src && a->item == b->item) return;  // same source item
        std::uint64_t common = a->layers & b->layers;
        if (!common) return;
        auto limit = [&](double required) { return std::max(0.0, required - rules.epsilon); };
        const char* type = nullptr;
        Requirement req;
        Closest c;
        double gap = 0;
        auto measure = [&] {
            c = closest(*a, *b);
            gap = c.dist - a->r - b->r;
        };
        if (a->kind == SKind::Copper && b->kind == SKind::Copper) {
            if (a->net == b->net) return;
            req = requirement(Constraint::Clearance, *a, b, common, cache, [&] { return copper_clearance(a->net, b->net); });
            if (req.skip || req.value <= 0) return;
            measure();
            if (gap >= limit(req.value)) return;
            if (a->straight && b->straight && c.dist < kEps) type = vt::kTracksCrossing;
            else if (gap <= 0) type = vt::kShorting;
            else type = vt::kClearance;
        } else if (a->kind == SKind::Copper && b->kind == SKind::Hole) {
            if (a->net == b->net) return;
            req = requirement(Constraint::HoleClearance, *a, b, common, cache, [&] { return rules.hole_clearance; });
            if (req.skip) return;
            measure();
            if (gap >= limit(req.value)) return;
            type = vt::kHoleClearance;
        } else if (a->kind == SKind::Copper && b->kind == SKind::Edge) {
            req = requirement(Constraint::EdgeClearance, *a, b, a->layers, cache, [&] { return rules.edge_clearance; });
            if (req.skip) return;
            measure();
            if (gap >= limit(req.value)) return;
            type = vt::kEdgeClearance;
            common = a->layers;
        } else if (a->kind == SKind::Hole && b->kind == SKind::Hole) {
            measure();
            if (c.dist < rules.epsilon) {
                type = vt::kHolesColocated;
            } else {
                req = requirement(Constraint::HoleToHole, *a, b, 0, cache, [&] { return rules.hole_to_hole; });
                if (req.skip || req.value <= 0 || std::max(0.0, gap) >= limit(req.value)) return;
                type = vt::kHoleToHole;
            }
        } else {
            return;  // hole-edge and edge-edge are not checked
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
std::string type_group(const std::string& t) {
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
    Checker ck(board, rules);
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
    // violation: one finding per pair (unless all track errors are wanted).
    std::set<std::pair<std::tuple<int, int>, std::tuple<int, int>>> copper_pairs;
    for (const auto& v : res.violations)
        if (v.items.size() == 2 && (v.type == std::string(vt::kClearance) || v.type == std::string(vt::kShorting) ||
                                    v.type == std::string(vt::kTracksCrossing)))
            copper_pairs.insert({ref_key(v.items[0]), ref_key(v.items[1])});
    if (!copper_pairs.empty() && !opt.all_track_errors)
        res.violations.erase(std::remove_if(res.violations.begin(), res.violations.end(),
                                            [&](const Violation& v) {
                                                return v.type == std::string(vt::kHoleClearance) &&
                                                       copper_pairs.count({ref_key(v.items[0]), ref_key(v.items[1])});
                                            }),
                             res.violations.end());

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
