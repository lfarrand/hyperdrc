// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/connectivity.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <deque>
#include <exception>
#include <map>
#include <numeric>
#include <tuple>
#include <utility>

#include "core_shape.hpp"
#include "incremental.hpp"
#include "kicad_track_box.hpp"
#include "pad_outlines.hpp"
#include "track_checks.hpp"
#include "hd/dru.hpp"
#include "item_shape.hpp"
#include "parallel.hpp"

namespace hd {

std::string_view short_net_name(std::string_view net) {
    auto slash = net.rfind('/');
    return slash == std::string_view::npos ? net : net.substr(slash + 1);
}

namespace {

std::uint64_t span(int from, int to) {
    std::uint64_t m = 0;
    for (int l = std::max(from, 0); l <= to && l < 64; ++l) m |= std::uint64_t{1} << l;
    return m;
}

std::uint64_t bit(int l) { return l >= 0 && l < 64 ? std::uint64_t{1} << l : 0; }

using Kind = CopperKind;

// A track, via, pad or solid board rectangle.
struct Item {
    Kind kind;
    int index;
    BBox box;
    std::uint64_t layers;
    // The layers KiCad files the item under (CN_ITEM's start and end layer): two items meet only
    // where these ranges do. A plated pad has every layer. A pad of another type has only its
    // first copper layer, even when it is on more (CN_LIST::Add(PAD*)).
    std::uint64_t range;
};

// One filled polygon of a copper zone on one layer.
struct Island {
    int zone, fill;
    const Polygon* poly;
};

// A uniform grid over the items' boxes.
class BoxGrid {
public:
    BoxGrid() = default;
    explicit BoxGrid(const std::vector<Item>& items) : items_(&items) {
        if (items.empty()) return;
        all_ = items[0].box;
        double extent = 0;
        for (const auto& it : items) {
            all_.minx = std::min(all_.minx, it.box.minx);
            all_.miny = std::min(all_.miny, it.box.miny);
            all_.maxx = std::max(all_.maxx, it.box.maxx);
            all_.maxy = std::max(all_.maxy, it.box.maxy);
            extent += std::max(it.box.maxx - it.box.minx, it.box.maxy - it.box.miny);
        }
        cell_ = std::max(extent / static_cast<double>(items.size()), 50000.0);
        const double w = all_.maxx - all_.minx, h = all_.maxy - all_.miny;
        const double max_cells = std::max(4096.0, 4.0 * static_cast<double>(items.size()));
        while ((std::floor(w / cell_) + 1) * (std::floor(h / cell_) + 1) > max_cells) cell_ *= 2;
        nx_ = static_cast<std::size_t>(std::floor(w / cell_)) + 1;
        ny_ = static_cast<std::size_t>(std::floor(h / cell_)) + 1;
        start_.assign(nx_ * ny_ + 1, 0);
        for (const auto& it : items) each_cell(it.box, [&](std::size_t c) { ++start_[c + 1]; });
        for (std::size_t c = 0; c < nx_ * ny_; ++c) start_[c + 1] += start_[c];
        ids_.resize(start_.back());
        std::vector<std::size_t> fill(start_.begin(), start_.end() - 1);
        for (std::uint32_t i = 0; i < items.size(); ++i) each_cell(items[i].box, [&](std::size_t c) { ids_[fill[c]++] = i; });
    }

    std::size_t cells() const { return nx_ * ny_; }

    // Every pair of items whose boxes overlap, once.
    template <class F>
    void pairs(std::size_t begin, std::size_t end, F&& f) const {
        for (std::size_t c = begin; c < end; ++c)
            for (std::size_t a = start_[c]; a < start_[c + 1]; ++a)
                for (std::size_t b = a + 1; b < start_[c + 1]; ++b) {
                    const std::uint32_t i = ids_[a], j = ids_[b];
                    if (meet_in(c, (*items_)[i].box, (*items_)[j].box)) f(std::min(i, j), std::max(i, j));
                }
    }

    // Every item whose box overlaps `box`, once.
    template <class F>
    void near(const BBox& box, F&& f) const {
        if (ids_.empty() || !box.overlaps(all_)) return;
        each_cell(box, [&](std::size_t c) {
            for (std::size_t a = start_[c]; a < start_[c + 1]; ++a)
                if (meet_in(c, (*items_)[ids_[a]].box, box)) f(ids_[a]);
        });
    }

private:
    const std::vector<Item>* items_ = nullptr;
    BBox all_;
    double cell_ = 1;
    std::size_t nx_ = 0, ny_ = 0;
    std::vector<std::size_t> start_;
    std::vector<std::uint32_t> ids_;

    static std::size_t at(double v, double low, double cell, std::size_t n) {
        return static_cast<std::size_t>(std::clamp(std::floor((v - low) / cell), 0.0, static_cast<double>(n - 1)));
    }
    std::size_t ix(double x) const { return at(x, all_.minx, cell_, nx_); }
    std::size_t iy(double y) const { return at(y, all_.miny, cell_, ny_); }

    template <class F>
    void each_cell(const BBox& b, F&& f) const {
        const std::size_t x0 = ix(b.minx), x1 = ix(b.maxx), y1 = iy(b.maxy);
        for (std::size_t y = iy(b.miny); y <= y1; ++y)
            for (std::size_t x = x0; x <= x1; ++x) f(y * nx_ + x);
    }

    // The boxes overlap, and cell c holds the low corner of the overlap: the one cell a pair
    // that shares several is taken in.
    bool meet_in(std::size_t c, const BBox& p, const BBox& q) const {
        return p.overlaps(q) && iy(std::max(p.miny, q.miny)) * nx_ + ix(std::max(p.minx, q.minx)) == c;
    }
};

// KiCad's FlashLayer for an NPTH pad: no copper where the hole takes all of the pad.
bool npth_has_copper(const Pad& p, const PadCopper& c) {
    if (c.offset.x != 0 || c.offset.y != 0) return true;
    if (c.kind == PadShapeKind::Circle && !p.oblong) return !(p.drill.x >= c.size.x);
    if (c.kind == PadShapeKind::Oval && p.oblong) return !(p.drill.x >= c.size.x && p.drill.y >= c.size.y);
    return true;
}

bool removes_unused(UnusedLayers u) { return u == UnusedLayers::RemoveAll || u == UnusedLayers::RemoveExceptStartEnd; }

bool is_free_pad(const Board& b, const Pad& p) {
    return p.free && p.net != 0 && short_net_name(b.nets[static_cast<std::size_t>(p.net)]).starts_with("unconnected-(");
}

// A uniform grid over the items' boxes, supporting O(cells) insert/remove for incremental edits.
class DynamicBoxGrid {
public:
    void build(const std::vector<Item>& items) {
        entries_.clear();
        free_list_.clear();
        cell_head_.clear();
        item_head_.assign(items.size(), -1);
        nx_ = ny_ = 0;
        if (items.empty()) return;
        all_ = items[0].box;
        double extent = 0;
        for (const auto& it : items) {
            all_.minx = std::min(all_.minx, it.box.minx);
            all_.miny = std::min(all_.miny, it.box.miny);
            all_.maxx = std::max(all_.maxx, it.box.maxx);
            all_.maxy = std::max(all_.maxy, it.box.maxy);
            extent += std::max(it.box.maxx - it.box.minx, it.box.maxy - it.box.miny);
        }
        cell_ = std::max(extent / static_cast<double>(items.size()), 50000.0);
        const double w = all_.maxx - all_.minx, h = all_.maxy - all_.miny;
        const double max_cells = std::max(4096.0, 4.0 * static_cast<double>(items.size()));
        while ((std::floor(w / cell_) + 1) * (std::floor(h / cell_) + 1) > max_cells) cell_ *= 2;
        nx_ = static_cast<std::size_t>(std::floor(w / cell_)) + 1;
        ny_ = static_cast<std::size_t>(std::floor(h / cell_)) + 1;
        cell_head_.assign(nx_ * ny_, -1);
        entries_.reserve(items.size() * 2);
        for (std::uint32_t i = 0; i < items.size(); ++i) insert(i, items[i].box);
    }

    bool empty() const { return nx_ == 0 || ny_ == 0; }

    void insert(std::uint32_t item, const BBox& box) {
        if (empty()) return;
        if (item >= item_head_.size()) item_head_.resize(item + 1, -1);
        each_cell(box, [&](std::size_t c) {
            int idx;
            if (!free_list_.empty()) {
                idx = free_list_.back();
                free_list_.pop_back();
            } else {
                idx = static_cast<int>(entries_.size());
                entries_.emplace_back();
            }
            const int old_head = cell_head_[c];
            entries_[static_cast<std::size_t>(idx)] = {item, c, -1, old_head, item_head_[item]};
            if (old_head >= 0) entries_[static_cast<std::size_t>(old_head)].cell_prev = idx;
            cell_head_[c] = idx;
            item_head_[item] = idx;
        });
    }

    void remove(std::uint32_t item) {
        if (item >= item_head_.size()) return;
        for (int idx = item_head_[item]; idx >= 0;) {
            auto& e = entries_[static_cast<std::size_t>(idx)];
            const int next_item = e.item_next;
            if (e.cell_prev >= 0) entries_[static_cast<std::size_t>(e.cell_prev)].cell_next = e.cell_next;
            else cell_head_[e.cell] = e.cell_next;
            if (e.cell_next >= 0) entries_[static_cast<std::size_t>(e.cell_next)].cell_prev = e.cell_prev;
            e.cell = static_cast<std::size_t>(-1);
            e.cell_prev = e.cell_next = e.item_next = -1;
            free_list_.push_back(idx);
            idx = next_item;
        }
        item_head_[item] = -1;
    }

    void remap(const std::vector<int>& old_to_new, std::size_t new_n) {
        item_head_.assign(new_n, -1);
        for (std::size_t idx = 0; idx < entries_.size(); ++idx) {
            auto& e = entries_[idx];
            if (e.cell == static_cast<std::size_t>(-1)) continue;
            const auto mapped = static_cast<std::uint32_t>(old_to_new[e.item]);
            e.item = mapped;
            e.item_next = item_head_[mapped];
            item_head_[mapped] = static_cast<int>(idx);
        }
    }

    template <class F>
    void near(const BBox& box, const std::vector<Item>& items, F&& f) const {
        if (empty()) return;
        each_cell(box, [&](std::size_t c) {
            for (int a = cell_head_[c]; a >= 0; a = entries_[static_cast<std::size_t>(a)].cell_next) {
                const std::uint32_t id = entries_[static_cast<std::size_t>(a)].item;
                if (meet_in(c, items[id].box, box)) f(id);
            }
        });
    }

private:
    struct Entry {
        std::uint32_t item = 0;
        std::size_t cell = static_cast<std::size_t>(-1);
        int cell_prev = -1;
        int cell_next = -1;
        int item_next = -1;
    };
    BBox all_;
    double cell_ = 1;
    std::size_t nx_ = 0, ny_ = 0;
    std::vector<int> cell_head_;
    std::vector<int> item_head_;
    std::vector<Entry> entries_;
    std::vector<int> free_list_;

    static std::size_t at(double v, double low, double cell, std::size_t n) {
        return static_cast<std::size_t>(std::clamp(std::floor((v - low) / cell), 0.0, static_cast<double>(n - 1)));
    }
    std::size_t ix(double x) const { return at(x, all_.minx, cell_, nx_); }
    std::size_t iy(double y) const { return at(y, all_.miny, cell_, ny_); }

    template <class F>
    void each_cell(const BBox& b, F&& f) const {
        const std::size_t x0 = ix(b.minx), x1 = ix(b.maxx), y1 = iy(b.maxy);
        for (std::size_t y = iy(b.miny); y <= y1; ++y)
            for (std::size_t x = x0; x <= x1; ++x) f(y * nx_ + x);
    }

    bool meet_in(std::size_t c, const BBox& p, const BBox& q) const {
        return p.overlaps(q) && iy(std::max(p.miny, q.miny)) * nx_ + ix(std::max(p.minx, q.minx)) == c;
    }
};

}  // namespace

// Keep the same graph that the full checks use, including graphics and islands.
// Its node numbers belong to the previous board until the next pass finishes.
struct ConnectivityCache {
    DynamicBoxGrid grid;
    Connectivity previous;
    std::size_t layers = 0, nets = 0, zones = 0, graphics = 0;
    bool propagate = false, track_links = false;
    std::vector<char> fixed_pads;

    bool eligible(const Board& b, const Edits& e, bool change_nets, bool links) const {
        const CopperGraph& g = previous.graph;
        if (!e.local || e.zones_changed || grid.empty() || previous.ambiguous || propagate != change_nets ||
            (links && !track_links) || layers != b.copper_layers.size() || nets != b.nets.size() ||
            zones != b.zones.size() ||
            e.tracks.next.size() != g.tracks || e.vias.next.size() != g.vias || e.pads.next.size() != g.pads ||
            e.tracks.prev.size() != b.tracks.size() || e.vias.prev.size() != b.vias.size() ||
            e.pads.prev.size() != b.pads.size()) return false;
        // A fill can move in the file even when all its vertices stay the same.
        for (const auto& fills : e.fills)
            for (std::size_t i = 0; i < fills.prev.size(); ++i)
                if (fills.prev[i] != static_cast<int>(i)) return false;
        for (std::size_t i = 0; i < g.pads; ++i)
            if (e.pads.next[i] < 0 && fixed_pads[i]) return false;
        for (std::size_t i = 0; i < b.pads.size(); ++i)
            if (e.pads.prev[i] < 0 && (!b.pads[i].net || is_free_pad(b, b.pads[i]))) return false;
        return true;
    }
};

namespace {

class Pass {
public:
    Pass(const Board& b, bool propagate, const PadOutlines& outlines) : b_(b), outlines_(outlines), propagate_(propagate) {}

    Connectivity run(bool track_links, bool track_vias, unsigned threads,
                     ConnectivityCache* cache = nullptr, const Edits* edits = nullptr,
                     ConnectivityStats* stats = nullptr) {
        if (cache && edits && cache->eligible(b_, *edits, propagate_, track_links)) reuse_ = cache;
        Connectivity out;
        const int nl = static_cast<int>(b_.copper_layers.size());
        board_ = span(0, nl - 1);
        last_ = nl - 1;
        index();
        if (reuse_ && reuse_->graphics != graphic_id_.size()) reuse_ = nullptr;
        if (reuse_ && reuse_->previous.graph.nodes.size() !=
            reuse_->previous.graph.tracks + reuse_->previous.graph.vias + reuse_->previous.graph.pads +
            reuse_->graphics + islands_.size()) reuse_ = nullptr;
        // Keep small boards on the calling thread.
        const auto workers = static_cast<unsigned>(std::min<std::size_t>(threads, items_.size() / 1024));
        if (reuse_) reconnect(*edits);
        else connect(workers);
        if (track_links) links(out);
        connect_zones(workers);
        if (reuse_) {
            // Propagation never crosses an island. Revisit the components on
            // either side of a new or removed contact, even if a bridge split.
            for (std::size_t i = 0; i < changed_.size(); ++i)
                for (auto j : adj_[changed_[i]]) mark_item(j);
            for (std::uint32_t i = 0; i < items_.size(); ++i) {
                if (dirty_[i]) {
                    mark_net(net_[i]);
                    continue;
                }
                const int old_net = previous(i).net;
                if (old_net != net_[i]) ++out.renetted;
                net_[i] = old_net;
            }
        }
        zone_nets(out);
        propagate(out);
        if (reuse_ && out.ambiguous)
            return Pass(b_, propagate_, outlines_).run(track_links, track_vias, threads, cache, nullptr, stats);
        for (auto i : changed_) mark_net(net_[i]);
        flash(out);
        free_pads(out);
        if (bored_layers_) bored_ends(out);
        if (track_vias) list_track_vias(out);
        graph(out.graph);
        if (cache) {
            if (!reuse_ || items_.empty()) cache->grid.build(items_);
            cache->previous = out;
            cache->propagate = propagate_;
            cache->track_links = track_links;
            cache->layers = b_.copper_layers.size();
            cache->nets = b_.nets.size();
            cache->zones = b_.zones.size();
            cache->graphics = graphic_id_.size();
            cache->fixed_pads.resize(b_.pads.size());
            for (std::size_t i = 0; i < b_.pads.size(); ++i)
                cache->fixed_pads[i] = !b_.pads[i].net || is_free_pad(b_, b_.pads[i]);
        }
        if (stats) *stats = {reuse_ != nullptr, static_cast<std::size_t>(std::count(dirty_net_.begin(), dirty_net_.end(), 1))};
        return out;
    }

private:
    const Board& b_;
    const PadOutlines& outlines_;
    bool propagate_ = true;
    std::uint64_t board_ = 0;
    std::uint64_t bored_layers_ = 0;
    int last_ = 0;
    BoxGrid grid_;
    ConnectivityCache* reuse_ = nullptr;
    std::vector<int> old_id_;
    std::vector<char> dirty_, dirty_net_;
    std::vector<std::uint32_t> changed_;

    const CopperNode& previous(std::size_t i) const {
        return reuse_->previous.graph.nodes[static_cast<std::size_t>(old_id_[i])];
    }

    void mark_net(int n) {
        if (n > 0) dirty_net_[static_cast<std::size_t>(n)] = 1;
    }

    void mark_item(std::uint32_t i) {
        if (dirty_[i]) return;
        dirty_[i] = 1;
        changed_.push_back(i);
        if (old_id_[i] >= 0) mark_net(previous(i).net);
    }
    std::vector<Item> items_;
    std::vector<int> net_;                         // per item, propagated
    std::vector<std::vector<std::uint32_t>> adj_;  // connections
    std::vector<std::uint32_t> via_id_, pad_id_;   // item ids
    std::vector<Island> islands_;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> on_island_;   // (item, island) connections
    std::vector<std::pair<std::uint32_t, std::uint32_t>> island_pair_;  // connected islands
    std::vector<std::pair<std::uint32_t, std::size_t>> graphic_id_;  // (item id, index into Board::graphics)

    std::uint32_t add(Kind k, int i, BBox box, std::uint64_t layers, std::uint64_t range, int net) {
        // KiCad extends the right and bottom edges of a via by one unit.
        if (k == Kind::Via) {
            box.maxx += 1;
            box.maxy += 1;
        }
        auto id = static_cast<std::uint32_t>(items_.size());
        items_.push_back({k, i, box, layers & board_, range & board_});
        net_.push_back(net);
        return id;
    }

    // CN_ITEM::BBox uses the board item box on both sides, without a clearance.
    static BBox track_box(const Track& t) {
        if (!t.curved || t.geom.line || chord_track(t)) return chord_track_box(t, true);
        // For other arcs KiCad rounds the radius before it tests the extrema.
        Arc arc = t.geom;
        arc.r = std::round(arc.r);
        const double grow = t.width > 0 ? 2 * std::ceil(t.width / 2) + 1 : 0;
        const BBox box = arc_box(arc, grow);
        return {std::round(box.minx), std::round(box.miny), std::round(box.maxx) + 1, std::round(box.maxy) + 1};
    }

    void index() {
        for (std::size_t i = 0; i < b_.tracks.size(); ++i) {
            const Track& t = b_.tracks[i];
            add(Kind::Track, static_cast<int>(i), track_box(t), bit(t.layer), bit(t.layer), t.net);
        }
        for (std::size_t i = 0; i < b_.vias.size(); ++i) {
            const Via& v = b_.vias[i];
            bored_layers_ |= v.bores.layers;
            via_id_.push_back(add(Kind::Via, static_cast<int>(i), segment_box(v.at, v.at, std::ceil(std::max(v.widest(), v.drill) / 2)),
                                  v.layers & v.span, v.span, v.net));
        }
        for (std::size_t i = 0; i < b_.pads.size(); ++i) {
            const Pad& p = b_.pads[i];
            bored_layers_ |= p.bores.layers;
            BBox box = p.has_hole() ? segment_box(p.hole.a, p.hole.b, p.hole.radius) : p.copper[0].box;
            for (const auto& c : p.copper) {
                box.minx = std::min(box.minx, c.box.minx);
                box.miny = std::min(box.miny, c.box.miny);
                box.maxx = std::max(box.maxx, c.box.maxx);
                box.maxy = std::max(box.maxy, c.box.maxy);
            }
            // An NPTH pad whose hole takes all of its pad has no copper there to connect with
            // (KiCad leaves tracks ending in such a hole unconnected).
            std::uint64_t layers = p.layers;
            if (p.attr == PadAttr::NPTH)
                for (std::uint64_t r = layers; r; r &= r - 1) {
                    const int l = std::countr_zero(r);
                    if (!npth_has_copper(p, p.copper_on(l))) layers &= ~bit(l);
                }
            const std::uint64_t range = p.attr == PadAttr::PTH ? board_ : bit(p.layers ? std::countr_zero(p.layers) : -1);
            pad_id_.push_back(add(Kind::Pad, static_cast<int>(i), box, layers, range, p.net));
        }
        // Graphics on the board's copper layers are connected like tracks; those of a footprint
        // have no net and take no part.
        for (std::size_t i = 0; i < b_.graphics.size(); ++i) {
            const CopperGraphic& g = b_.graphics[i];
            if (g.footprint >= 0 || g.copper.parts.empty()) continue;
            // EDA_SHAPE::getBoundingBox uses the rectangle corners inflated by half the stroke
            // width, before CalcArcCenter shifts a rounded corner arc.
            const BBox box = g.geom.shape == GraphicShape::Rect && g.geom.corner_radius > 0 && g.geom.pts.size() >= 2
                                 ? segment_box(g.geom.pts[0], g.geom.pts[1], half_of(std::max(0.0, g.geom.width)))
                                 : g.copper.box;
            graphic_id_.emplace_back(add(Kind::Graphic, static_cast<int>(i), box, bit(g.layer), bit(g.layer), g.net), i);
        }
        adj_.resize(items_.size());
        grid_ = BoxGrid(items_);
        for (std::size_t z = 0; z < b_.zones.size(); ++z) {
            const Zone& zone = b_.zones[z];
            // KiCad's graph has the board's own zones only, not those of footprints
            // (CN_CONNECTIVITY_ALGO::Build).
            if (zone.rule_area || zone.footprint >= 0) continue;
            for (std::size_t f = 0; f < zone.fills.size(); ++f)
                if ((bit(zone.fills[f].layer) & board_) && !zone.fills[f].poly.empty())
                    islands_.push_back({static_cast<int>(z), static_cast<int>(f), &zone.fills[f].poly});
        }
    }

    bool can_change_net(const Item& it) const {
        if (it.kind == Kind::Track || it.kind == Kind::Graphic) return true;
        if (it.kind == Kind::Via) return !b_.vias[static_cast<std::size_t>(it.index)].free;
        return false;
    }

    // KiCad's ConditionallyFlashed: may this item lose its pad on layer l?
    bool conditional(const Item& it, int l) const {
        if (it.kind == Kind::Track || it.kind == Kind::Graphic) return false;
        UnusedLayers u;
        int start = 0, end = last_;
        if (it.kind == Kind::Via) {
            const Via& v = b_.vias[static_cast<std::size_t>(it.index)];
            u = v.unused;
            start = v.layer_from;
            end = v.layer_to;
        } else {
            u = b_.pads[static_cast<std::size_t>(it.index)].unused;
        }
        switch (u) {
            case UnusedLayers::KeepAll: return false;
            case UnusedLayers::RemoveAll: return true;
            default: return l != start && l != end;
        }
    }

    static constexpr int kBore = -2;

    const Bores* bores(const Item& it) const {
        if (it.kind == Kind::Via) return &b_.vias[static_cast<std::size_t>(it.index)].bores;
        if (it.kind == Kind::Pad) return &b_.pads[static_cast<std::size_t>(it.index)].bores;
        return nullptr;
    }

    // Which of an item's shapes is on layer l: -1 its bare hole, else its copper (for pads, the
    // index of the shape).
    int variant(const Item& it, int l, bool hole) const {
        if (const Bores* bored = bores(it); bored && bored->on(l)) return kBore;
        if (it.kind == Kind::Pad) {
            const Pad& p = b_.pads[static_cast<std::size_t>(it.index)];
            if (hole && p.attr == PadAttr::PTH) return -1;
            return p.layer_shape.empty() || static_cast<std::size_t>(l) >= p.layer_shape.size() ? 0 : p.layer_shape[static_cast<std::size_t>(l)];
        }
        // A different layer can give a different diameter for a via.
        if (!hole && it.kind == Kind::Via && b_.vias[static_cast<std::size_t>(it.index)].stack) return l;
        return hole ? -1 : 0;
    }

    void shapes(const Item& it, int v, std::vector<CoreShape>& out) const {
        const auto i = static_cast<std::size_t>(it.index);
        out.clear();
        if (v == kBore) out.push_back(it.kind == Kind::Via ? bore_core(b_.vias[i]) : bore_core(b_.pads[i]));
        else if (it.kind == Kind::Track) out.push_back(track_shape(b_.tracks[i]));
        else if (it.kind == Kind::Via) out.push_back(via_shape(b_.vias[i], v < 0, v));
        else if (it.kind == Kind::Graphic) graphic_shapes(b_.graphics[i], out);
        else {
            const Pad& p = b_.pads[i];
            if (v >= 0) {
                const PadCopper& c = p.copper[static_cast<std::size_t>(v)];
                if (auto found = outlines_.find(&c); found != outlines_.end()) {
                    CoreShape shape;
                    shape.poly = &found->second;
                    out.push_back(shape);
                    return;
                }
            }
            pad_shapes(p, v, out);
        }
    }

    static bool touch(const std::vector<CoreShape>& x, const std::vector<CoreShape>& y) {
        for (const auto& p : x)
            for (const auto& q : y)
                if (overlap(p, q)) return true;
        return false;
    }

    // Do x and y touch on a copper layer both are on? Each is its copper, or its bare hole
    // where `hole` says so (KiCad's connectivity: where it may lose its pad; at check time:
    // where it has none).
    template <class Hole>
    bool touching(std::uint32_t x, std::uint32_t y, std::uint64_t common, Hole hole) const {
        const Item& ix = items_[x];
        const Item& iy = items_[y];
        std::vector<std::pair<int, int>> tried;
        std::vector<CoreShape> sx, sy;
        for (std::uint64_t m = common; m; m &= m - 1) {
            int l = std::countr_zero(m);
            int vx = variant(ix, l, hole(x, l));
            int vy = variant(iy, l, hole(y, l));
            if (std::find(tried.begin(), tried.end(), std::make_pair(vx, vy)) != tried.end()) continue;
            tried.emplace_back(vx, vy);
            shapes(ix, vx, sx);
            shapes(iy, vy, sy);
            if (touch(sx, sy)) return true;
        }
        return false;
    }

    // Contact tests only read the board and the index. Save the hits for
    // each range separately, then apply them in the original grid order.
    // Net propagation can depend on the order of a node's neighbours.
    template <class Search, class Add>
    static void contacts(unsigned workers, std::size_t count, const Search& search, const Add& add) {
        if (workers < 2 || count < 2) {
            search(0, count, add);
            return;
        }
        workers = static_cast<unsigned>(std::min<std::size_t>(workers, count));
        const auto size = 1 + (count - 1) / (16 * workers);
        struct Full {};
        using Hits = std::vector<std::pair<std::uint32_t, std::uint32_t>>;
        struct Range {
            bool replay = false;
            Hits hits;
            std::exception_ptr error;
        };
        std::vector<Range> ranges(1 + (count - 1) / size);
        // A dense cell can have quadratically many contacts. Limit the
        // temporary lists to a million pairs in total. If one fills up,
        // repeat that range directly into the graph after the join.
        const auto limit = (1u << 20) / ranges.size();
        std::atomic<std::size_t> next{0};
        run_parallel(workers, [&](unsigned) {
            for (;;) {
                const auto i = next.fetch_add(1, std::memory_order_relaxed);
                if (i >= ranges.size()) break;
                auto& range = ranges[i];
                try {
                    // Discard a partial list as soon as the range overflows.
                    Hits hits;
                    search(i * size, std::min(count, (i + 1) * size), [&](std::uint32_t a, std::uint32_t b) {
                        if (hits.size() == limit) throw Full{};
                        // Do not double the last allocation past the range's share.
                        if (hits.size() == hits.capacity() && hits.size() > limit / 2) hits.reserve(limit);
                        hits.emplace_back(a, b);
                    });
                    range.hits = std::move(hits);
                } catch (Full) {
                    range.replay = true;
                } catch (...) {
                    range.error = std::current_exception();
                    break;
                }
            }
        });
        for (std::size_t i = 0; i < ranges.size(); ++i) {
            // Release each list before adding the next range to the graph.
            auto range = std::move(ranges[i]);
            if (range.error) std::rethrow_exception(range.error);
            if (range.replay)
                search(i * size, std::min(count, (i + 1) * size), add);
            else
                for (auto [a, b] : range.hits) add(a, b);
        }
    }

    void connect_pair(std::uint32_t x, std::uint32_t y) {
        auto cond = [&](std::uint32_t id, int l) { return conditional(items_[id], l); };
        const Item& ix = items_[x];
        const Item& iy = items_[y];
        if (!can_change_net(ix) && !can_change_net(iy) && net_[x] != net_[y]) return;
        const std::uint64_t common = ix.layers & iy.layers;
        if (!common || !(ix.range & iy.range)) return;
        if (ix.kind == Kind::Track && iy.kind == Kind::Track) {  // the common case, quickly
            if (!overlap(track_shape(b_.tracks[static_cast<std::size_t>(iy.index)]),
                         track_shape(b_.tracks[static_cast<std::size_t>(ix.index)])))
                return;
        } else if (!touching(x, y, common, cond)) {
            return;
        }
        adj_[x].push_back(y);
        adj_[y].push_back(x);
    }

    void connect(unsigned workers) {
        auto cond = [&](std::uint32_t id, int l) { return conditional(items_[id], l); };
        auto search = [&](std::size_t begin, std::size_t end, const auto& hit) {
            grid_.pairs(begin, end, [&](std::uint32_t x, std::uint32_t y) {
                const Item& ix = items_[x];
                const Item& iy = items_[y];
                if (!can_change_net(ix) && !can_change_net(iy) && net_[x] != net_[y]) return;
                const std::uint64_t common = ix.layers & iy.layers;
                if (!common || !(ix.range & iy.range)) return;
                if (ix.kind == Kind::Track && iy.kind == Kind::Track) {  // the common case, quickly
                    if (!overlap(track_shape(b_.tracks[static_cast<std::size_t>(iy.index)]),
                                 track_shape(b_.tracks[static_cast<std::size_t>(ix.index)])))
                        return;
                } else if (!touching(x, y, common, cond)) {
                    return;
                }
                hit(x, y);
            });
        };
        contacts(workers, grid_.cells(), search, [&](std::uint32_t x, std::uint32_t y) {
            adj_[x].push_back(y);
            adj_[y].push_back(x);
        });
    }

    void reconnect(const Edits& edits) {
        const CopperGraph& old = reuse_->previous.graph;
        const auto n = static_cast<std::uint32_t>(items_.size());
        const auto before = static_cast<std::uint32_t>(old.tracks + old.vias + old.pads + reuse_->graphics);
        dirty_net_.resize(b_.nets.size());
        dirty_.resize(n);
        old_id_.assign(n + islands_.size(), -1);
        std::vector<int> next(before, -1);
        std::size_t from = 0, to = 0;
        for (const auto* map : {&edits.tracks, &edits.vias, &edits.pads}) {
            for (std::size_t i = 0; i < map->next.size(); ++i)
                if (map->next[i] >= 0) next[from + i] = static_cast<int>(to) + map->next[i];
            from += map->next.size();
            to += map->prev.size();
        }
        // Board graphics and islands keep their order on a local item edit.
        for (std::size_t i = 0; i < reuse_->graphics; ++i) next[from + i] = static_cast<int>(to + i);
        for (std::size_t i = 0; i < islands_.size(); ++i) old_id_[n + i] = static_cast<int>(before + i);
        bool shifted = n != before;
        auto& grid = reuse_->grid;
        for (std::uint32_t i = 0; i < before; ++i) {
            if (next[i] < 0) {
                grid.remove(i);
                mark_net(old.nodes[i].net);
            } else {
                old_id_[static_cast<std::size_t>(next[i])] = static_cast<int>(i);
                if (next[i] != static_cast<int>(i)) shifted = true;
            }
        }
        if (shifted) grid.remap(next, n);
        for (std::uint32_t i = 0; i < n; ++i) {
            if (old_id_[i] < 0) {
                mark_item(i);
                grid.insert(i, items_[i].box);
                continue;
            }
            for (auto j : old.neighbours(static_cast<std::uint32_t>(old_id_[i]))) {
                if (j >= before) on_island_.emplace_back(i, j - before);
                else if (next[j] < 0) mark_item(i);
                else adj_[i].push_back(static_cast<std::uint32_t>(next[j]));
            }
        }
        for (std::uint32_t i = before; i < old.nodes.size(); ++i)
            for (auto j : old.neighbours(i))
                if (j > i) island_pair_.emplace_back(i - before, j - before);
        for (std::uint32_t i = 0; i < n; ++i) {
            if (old_id_[i] >= 0) continue;
            grid.near(items_[i].box, items_, [&](std::uint32_t j) {
                if (i == j || (old_id_[j] < 0 && j < i)) return;
                connect_pair(std::min(i, j), std::max(i, j));
            });
        }
    }

    // Tracks are the first items, so an item's id is its track's index.
    void links(Connectivity& out) const {
        for (std::uint32_t x = 0; x < b_.tracks.size(); ++x)
            for (std::uint32_t y : adj_[x])
                if (y > x && y < b_.tracks.size()) out.track_links.emplace_back(static_cast<int>(x), static_cast<int>(y));
        std::sort(out.track_links.begin(), out.track_links.end());
    }

    // Is an item on this island (CN_VISITOR::checkZoneItemConnection)? Its full copper counts,
    // even where it may lose its pad. KiCad excludes machined layers and layers
    // where the file says that no zone connects to the item.
    bool touches_island(const Item& it, const Island& is, int layer) const {
        const auto i = static_cast<std::size_t>(it.index);
        const Polygon& poly = *is.poly;
        if (const Bores* bored = bores(it); bored && bored->on(layer)) return false;
        if (it.kind != Kind::Track && conditional(it, layer)) {
            const auto& on = it.kind == Kind::Via ? b_.vias[i].zone_connections : b_.pads[i].zone_connections;
            if (on && !(*on & bit(layer))) return false;
        }
        CoreShape fill;
        fill.poly = &poly;
        if (it.kind == Kind::Track) return overlap(track_shape(b_.tracks[i]), fill);
        if (it.kind == Kind::Graphic) {
            // KiCad tries every anchor before the effective shape. The centre of a
            // solid concave polygon can be outside the polygon.
            for (Vec p : graphic_anchors(b_.graphics[i].geom))
                if (poly.contains(p)) return true;
            const auto& c = b_.graphics[i].copper;
            for (const auto& part : c.parts)
                if (overlap(core_of(c, part), fill)) return true;
            return false;
        }
        if (it.kind == Kind::Via) return overlap(via_shape(b_.vias[i], false, layer), fill);
        const Pad& p = b_.pads[i];
        // KiCad's anchors are the centres of the pad's shapes on every layer: with a shape per
        // layer, the centre of another layer's shape in the fill connects it too.
        if (p.copper.size() > 1)
            for (const auto& c : p.copper)
                if (poly.contains(p.at + rotate_board(c.offset, p.angle))) return true;
        for (const auto& part : p.copper_on(layer).parts)
            if (overlap(core_of(p.copper_on(layer), part), fill)) return true;
        return false;
    }

    // Two islands of one net touch when a corner of one is in the other (checkZoneZoneConnection).
    bool islands_touch(const Island& p, const Island& q) const {
        auto corner_in = [](const Polygon& a, const Polygon& b) {
            for (const auto& ring : a.rings())
                for (Vec v : ring)
                    if (b.box().overlaps({v.x, v.y, v.x, v.y}) && b.contains(v)) return true;
            return false;
        };
        const bool p_small = p.poly->edge_count() <= q.poly->edge_count();
        const Polygon& small = p_small ? *p.poly : *q.poly;
        const Polygon& large = p_small ? *q.poly : *p.poly;
        return corner_in(small, large) || corner_in(large, small);
    }

    const Zone& zone_of(const Island& is) const { return b_.zones[static_cast<std::size_t>(is.zone)]; }
    int layer_of(const Island& is) const { return zone_of(is).fills[static_cast<std::size_t>(is.fill)].layer; }

    void connect_zones(unsigned workers) {
        // KiCad looks an island up by the box of the zone's outline, which its fill lies in.
        std::vector<BBox> outline(b_.zones.size());
        for (const Island& is : islands_) {
            const Zone& z = zone_of(is);
            BBox& box = outline[static_cast<std::size_t>(is.zone)];
            box = is.poly->box();
            bool first = true;
            for (const auto& ring : z.outline)
                for (Vec v : ring) {
                    box = first ? BBox{v.x, v.y, v.x, v.y}
                                : BBox{std::min(box.minx, v.x), std::min(box.miny, v.y), std::max(box.maxx, v.x), std::max(box.maxy, v.y)};
                    first = false;
                }
        }
        if (reuse_) {
            for (std::uint32_t k = 0; k < islands_.size(); ++k) {
                const Island& is = islands_[k];
                const Zone& z = zone_of(is);
                const int layer = layer_of(is);
                for (auto id : changed_) {
                    if (old_id_[id] >= 0 || !items_[id].box.overlaps(is.poly->box())) continue;
                    const Item& it = items_[id];
                    if (!(it.layers & it.range & bit(layer))) continue;
                    if (!can_change_net(it) && net_[id] != z.net) continue;
                    if (!it.box.overlaps(outline[static_cast<std::size_t>(is.zone)]) || !touches_island(it, is, layer)) continue;
                    on_island_.emplace_back(id, k);
                }
            }
            std::sort(on_island_.begin(), on_island_.end());
            return;
        }
        auto search = [&](std::size_t begin, std::size_t end, const auto& hit) {
            for (std::size_t k = begin; k < end; ++k) {
                const Island& is = islands_[k];
                const Zone& z = zone_of(is);
                const int layer = layer_of(is);
                grid_.near(is.poly->box(), [&](std::uint32_t id) {
                    const Item& it = items_[id];
                    if (!(it.layers & it.range & bit(layer))) return;
                    if (!can_change_net(it) && net_[id] != z.net) return;
                    if (!it.box.overlaps(outline[static_cast<std::size_t>(is.zone)]) || !touches_island(it, is, layer)) return;
                    hit(id, static_cast<std::uint32_t>(k));
                });
            }
        };
        contacts(workers, islands_.size(), search,
                 [&](std::uint32_t id, std::uint32_t k) { on_island_.emplace_back(id, k); });
        std::sort(on_island_.begin(), on_island_.end());

        // Islands against islands: by layer and net, then from left to right.
        std::vector<std::uint32_t> order(islands_.size());
        for (std::uint32_t k = 0; k < order.size(); ++k) order[k] = k;
        auto group = [&](std::uint32_t k) { return std::make_pair(layer_of(islands_[k]), zone_of(islands_[k]).net); };
        std::sort(order.begin(), order.end(), [&](std::uint32_t x, std::uint32_t y) {
            return std::make_tuple(group(x), islands_[x].poly->box().minx, x) < std::make_tuple(group(y), islands_[y].poly->box().minx, y);
        });
        for (std::size_t i = 0; i < order.size(); ++i)
            for (std::size_t j = i + 1; j < order.size() && group(order[i]) == group(order[j]); ++j) {
                const Island& p = islands_[order[i]];
                const Island& q = islands_[order[j]];
                if (q.poly->box().minx > p.poly->box().maxx) break;
                if (p.zone != q.zone && p.poly->box().overlaps(q.poly->box()) && islands_touch(p, q))
                    island_pair_.emplace_back(std::min(order[i], order[j]), std::max(order[i], order[j]));
            }
        std::sort(island_pair_.begin(), island_pair_.end());
    }

    // A via that touches zones and nothing else takes a net from them, unless one of them has
    // its own: the first net in the board's list (CN_CONNECTIVITY_ALGO::searchConnections).
    void zone_nets(Connectivity& out) {
        if (!propagate_) return;
        for (std::size_t a = 0, e = 0; a < on_island_.size(); a = e) {
            const std::uint32_t id = on_island_[a].first;
            bool own = false;
            int lowest = zone_of(islands_[on_island_[a].second]).net;
            for (e = a; e < on_island_.size() && on_island_[e].first == id; ++e) {
                const int n = zone_of(islands_[on_island_[e].second]).net;
                own = own || n == net_[id];
                lowest = std::min(lowest, n);
            }
            if (own || items_[id].kind != Kind::Via || !can_change_net(items_[id]) || !adj_[id].empty()) continue;
            net_[id] = lowest;
            ++out.renetted;
        }
    }

    int line_of(const Item& it) const {
        switch (it.kind) {
            case Kind::Track: return b_.tracks[static_cast<std::size_t>(it.index)].line;
            case Kind::Via: return b_.vias[static_cast<std::size_t>(it.index)].line;
            case Kind::Pad: return b_.pads[static_cast<std::size_t>(it.index)].line;
            case Kind::Graphic: return b_.graphics[static_cast<std::size_t>(it.index)].line;
            case Kind::Island: break;  // never an item here
        }
        return 0;
    }

    bool free_pad(const Item& it) const {
        if (it.kind != Kind::Pad) return false;
        const Pad& p = b_.pads[static_cast<std::size_t>(it.index)];
        return is_free_pad(b_, p);
    }

    void propagate(Connectivity& out) {
        std::vector<char> seen(items_.size(), 0);
        std::vector<std::uint32_t> members;
        for (std::uint32_t root = 0; root < items_.size(); ++root) {
            if (seen[root] || (reuse_ && !dirty_[root])) continue;
            members.clear();
            members.push_back(root);
            seen[root] = 1;
            for (std::size_t k = 0; k < members.size(); ++k)
                for (std::uint32_t n : adj_[members[k]])
                    if (!seen[n]) {
                        seen[n] = 1;
                        members.push_back(n);
                    }
            if (members.size() < 2 || !propagate_) continue;
            // The pads' net decides, unless they disagree.
            int pad_net = 0;
            bool conflict = false;
            std::map<int, int> votes;
            for (std::uint32_t m : members) {
                const int n = net_[m];
                if (n <= 0) continue;
                ++votes[n];
                if (items_[m].kind == Kind::Pad && !free_pad(items_[m])) {
                    if (pad_net && pad_net != n) conflict = true;
                    pad_net = n;
                }
            }
            if (conflict || votes.empty()) continue;
            int origin = pad_net;
            if (!origin && votes.size() > 1) ++out.ambiguous;
            if (!origin) {
                // No pad decides: KiCad takes the net of the first item with one in its cluster
                // search (CN_CLUSTER::Add), which starts from the item it built first: tracks
                // and vias in file order, then pads and graphics (CN_CONNECTIVITY_ALGO::Build; the
                // lowest CN_ITEM address in a std::set, which follows that order).
                std::pair<int, int> first{3, 0};
                for (std::uint32_t m : members) {
                    if (net_[m] <= 0) continue;
                    const int order = items_[m].kind == Kind::Graphic ? 2 : items_[m].kind == Kind::Pad ? 1 : 0;
                    const std::pair<int, int> key{order, line_of(items_[m])};
                    if (key < first) {
                        first = key;
                        origin = net_[m];
                    }
                }
            }
            for (std::uint32_t m : members)
                if (can_change_net(items_[m]) && net_[m] != origin) {
                    net_[m] = origin;
                    ++out.renetted;
                }
        }
        out.track_net.assign(net_.begin(), net_.begin() + static_cast<std::ptrdiff_t>(b_.tracks.size()));
        out.via_net.resize(b_.vias.size());
        for (std::size_t i = 0; i < b_.vias.size(); ++i) out.via_net[i] = net_[via_id_[i]];
        out.graphic_net.assign(b_.graphics.size(), 0);
        for (const auto& [id, i] : graphic_id_) out.graphic_net[i] = net_[id];
    }

    // Layers on which something of the item's net connected to it reaches (IsConnectedOnLayer,
    // which FlashLayer asks about tracks, vias and pads only: zones don't count).
    std::uint64_t connected(std::uint32_t x) const {
        const Item& ix = items_[x];
        const Pad* pad = ix.kind == Kind::Pad ? &b_.pads[static_cast<std::size_t>(ix.index)] : nullptr;
        std::uint64_t m = 0;
        for (std::uint32_t y : adj_[x]) {
            if (net_[y] != net_[x] || items_[y].kind == Kind::Graphic) continue;
            const Item& iy = items_[y];
            if (pad && iy.kind == Kind::Pad) {
                const Pad& q = b_.pads[static_cast<std::size_t>(iy.index)];
                if (q.footprint == pad->footprint) continue;
                if (removes_unused(pad->unused) && removes_unused(q.unused)) continue;
            }
            m |= iy.range;
        }
        return m;
    }

    void flash(Connectivity& out) {
        out.via.resize(b_.vias.size());
        for (std::size_t i = 0; i < b_.vias.size(); ++i) {
            const Via& v = b_.vias[i];
            if (reuse_ && !dirty_[via_id_[i]]) {
                out.via[i] = reuse_->previous.via[static_cast<std::size_t>(previous(via_id_[i]).index)];
                continue;
            }
            const std::uint64_t on = items_[via_id_[i]].layers;
            const std::uint64_t ends = bit(v.layer_from) | bit(v.layer_to);
            std::uint64_t keep = on;
            switch (v.unused) {
                case UnusedLayers::KeepAll: break;
                case UnusedLayers::StartEndOnly: keep = on & ends; break;
                case UnusedLayers::RemoveExceptStartEnd: keep = on & (ends | v.zone_connections.value_or(0) | connected(via_id_[i])); break;
                case UnusedLayers::RemoveAll: keep = on & (v.zone_connections.value_or(0) | connected(via_id_[i])); break;
            }
            out.via[i] = keep;
        }
        out.pad.resize(b_.pads.size());
        for (std::size_t i = 0; i < b_.pads.size(); ++i) {
            const Pad& p = b_.pads[i];
            if (reuse_ && !dirty_[pad_id_[i]]) {
                out.pad[i] = reuse_->previous.pad[static_cast<std::size_t>(previous(pad_id_[i]).index)];
                continue;
            }
            const std::uint64_t on = items_[pad_id_[i]].layers;
            if (p.attr == PadAttr::NPTH) {
                std::uint64_t m = 0;
                for (std::uint64_t r = on; r; r &= r - 1) {
                    int l = std::countr_zero(r);
                    if (npth_has_copper(p, p.copper_on(l))) m |= bit(l);
                }
                out.pad[i] = m;
            } else if (p.attr != PadAttr::PTH || p.unused == UnusedLayers::KeepAll) {
                out.pad[i] = on;
            } else {
                std::uint64_t keep = p.zone_connections.value_or(0) | connected(pad_id_[i]);
                if (p.unused == UnusedLayers::RemoveExceptStartEnd) keep |= bit(0) | bit(last_);
                out.pad[i] = on & keep;
            }
        }
    }

    // Each track's connections to bored copper.
    void bored_ends(Connectivity& out) const {
        for (std::size_t t = 0; t < b_.tracks.size(); ++t) {
            if (!(bored_layers_ & bit(b_.tracks[t].layer))) continue;
            std::vector<std::uint32_t> ends;
            for (std::uint32_t y : adj_[t])  // tracks are the first items
                if (const Bores* bored = bores(items_[y]); bored && bored->on(b_.tracks[t].layer)) ends.push_back(y);
            std::sort(ends.begin(), ends.end());
            for (std::uint32_t y : ends) out.bored_ends.push_back({static_cast<int>(t), items_[y].kind == Kind::Pad, items_[y].index});
        }
    }

    void list_track_vias(Connectivity& out) const {
        for (std::size_t i = 0; i < b_.vias.size(); ++i)
            for (std::uint32_t y : adj_[via_id_[i]])
                if (items_[y].kind == Kind::Track) out.track_vias.emplace_back(items_[y].index, static_cast<int>(i));
        std::sort(out.track_vias.begin(), out.track_vias.end());
    }

    // A free pad takes the net of the tracks and vias touching it: that net if there is one.
    void free_pads(Connectivity& out) {
        out.free_pad_net.assign(b_.pads.size(), -1);
        std::vector<std::uint64_t> bare(items_.size(), 0);  // layers where an item is its bare hole
        for (std::size_t i = 0; i < b_.vias.size(); ++i) bare[via_id_[i]] = items_[via_id_[i]].layers & ~out.via[i];
        for (std::size_t i = 0; i < b_.pads.size(); ++i)
            if (b_.pads[i].attr == PadAttr::PTH) bare[pad_id_[i]] = items_[pad_id_[i]].layers & ~out.pad[i];
        auto hole = [&](std::uint32_t id, int l) { return (bare[id] >> l & 1u) != 0; };
        for (std::size_t i = 0; i < b_.pads.size(); ++i) {
            const std::uint32_t pid = pad_id_[i];
            const Item& ip = items_[pid];
            if (!free_pad(ip)) continue;
            int found = -1;
            bool several = false;
            auto check = [&](std::uint32_t y) {
                const Item& iy = items_[y];
                if (iy.kind == Kind::Pad || iy.kind == Kind::Graphic) return;
                const std::uint64_t common = ip.layers & iy.layers;
                if (!common || !touching(pid, y, common, hole)) return;
                if (found >= 0 && found != net_[y]) several = true;
                found = net_[y];
            };
            if (reuse_) reuse_->grid.near(ip.box, items_, check);
            else grid_.near(ip.box, check);
            out.free_pad_net[i] = several ? -1 : found;
        }
    }

    void graph(CopperGraph& g) const {
        auto first = [](std::uint64_t m) { return m ? std::countr_zero(m) : -1; };
        for (std::uint32_t i = 0; i < items_.size(); ++i)
            g.nodes.push_back({items_[i].kind, items_[i].index, -1, items_[i].layers, first(items_[i].range), net_[i], -1});
        for (const Island& is : islands_)
            g.nodes.push_back({Kind::Island, is.zone, is.fill, bit(layer_of(is)), layer_of(is), zone_of(is).net, -1});
        g.tracks = b_.tracks.size();
        g.vias = b_.vias.size();
        g.pads = b_.pads.size();

        const auto n = static_cast<std::uint32_t>(items_.size());
        auto links = [&](auto&& f) {  // both ways
            for (std::uint32_t i = 0; i < n; ++i)
                for (std::uint32_t j : adj_[i]) f(i, j);
            for (const auto& [i, k] : on_island_) {
                f(i, n + k);
                f(n + k, i);
            }
            for (const auto& [j, k] : island_pair_) {
                f(n + j, n + k);
                f(n + k, n + j);
            }
        };
        g.start.assign(g.nodes.size() + 1, 0);
        links([&](std::uint32_t i, std::uint32_t) { ++g.start[i + 1]; });
        for (std::size_t i = 0; i < g.nodes.size(); ++i) g.start[i + 1] += g.start[i];
        g.links.resize(g.start.back());
        std::vector<std::size_t> fill(g.start.begin(), g.start.end() - 1);
        links([&](std::uint32_t i, std::uint32_t j) { g.links[fill[i]++] = j; });
        for (std::size_t i = 0; i < g.nodes.size(); ++i)
            std::sort(g.links.begin() + static_cast<std::ptrdiff_t>(g.start[i]), g.links.begin() + static_cast<std::ptrdiff_t>(g.start[i + 1]));

        std::vector<std::uint32_t> members;
        // Assign cluster IDs in board order, also when an insertion or deletion
        // renumbers clean clusters. Only affected nets need a new traversal.
        std::vector<int> mapped(reuse_ ? static_cast<std::size_t>(reuse_->previous.graph.clusters) : 0, -1);
        for (std::uint32_t root = 0; root < g.nodes.size(); ++root) {
            if (g.nodes[root].net <= 0 || g.nodes[root].cluster >= 0) continue;
            if (reuse_ && !dirty_net_[static_cast<std::size_t>(g.nodes[root].net)]) {
                int& cluster = mapped[static_cast<std::size_t>(previous(root).cluster)];
                if (cluster < 0) cluster = g.clusters++;
                g.nodes[root].cluster = cluster;
                continue;
            }
            members.assign(1, root);
            g.nodes[root].cluster = g.clusters;
            for (std::size_t k = 0; k < members.size(); ++k)
                for (std::uint32_t m : g.neighbours(members[k]))
                    if (g.nodes[m].net == g.nodes[root].net && g.nodes[m].cluster < 0) {
                        g.nodes[m].cluster = g.clusters;
                        members.push_back(m);
                    }
            ++g.clusters;
        }
    }
};

// CN_CONNECTIVITY_ALGO::Build inserts zone islands directly. They join copper, but
// unlike CN_LIST::Add(zone, layer) this does not add anchors. A cluster that has
// only islands therefore has no ratsnest edge.
struct Anchor {
    Vec pos;
    std::uint32_t node;
    std::size_t group;
};

struct Link {
    double weight = kNoLimit;
    std::size_t a = 0, b = 0;
};

// RN_NET::compute uses Kruskal on a triangulation plus zero-cost board edges.
// Contract the board edges first. Boruvka's algorithm gives the same minimum
// weight without a triangulation library. A k-d tree finds the cheapest edge out
// of each component. Equal weights use a stable order, never a pointer address.
class Ratsnest {
public:
    std::vector<Anchor> points;

    template <class Emit>
    void connect(std::size_t count, Emit emit) {
        build(0, points.size(), false);
        std::vector<std::size_t> parent(count);
        std::iota(parent.begin(), parent.end(), 0);
        auto root = [&](std::size_t i) {
            while (parent[i] != i) {
                parent[i] = parent[parent[i]];
                i = parent[i];
            }
            return i;
        };
        std::vector<Link> best(count);
        uniform_.resize(points.size());
        while (count > 1) {
            mark(0, points.size());
            std::fill(best.begin(), best.end(), Link{});
            for (std::size_t i = 0; i < points.size(); ++i)
                nearest(i, 0, points.size(), false, best[points[i].group]);
            for (const auto& edge : best) {
                if (edge.weight == kNoLimit) continue;
                const Anchor& a = points[edge.a];
                const Anchor& b = points[edge.b];
                const auto x = root(a.group), y = root(b.group);
                if (x == y) continue;
                parent[y] = x;
                --count;
                emit(a, b);
            }
            for (auto& a : points) a.group = root(a.group);
        }
    }

private:
    static constexpr std::size_t mixed = static_cast<std::size_t>(-1);
    std::vector<std::size_t> uniform_;

    void build(std::size_t lo, std::size_t hi, bool y) {
        if (hi - lo < 2) return;
        const auto m = (lo + hi) / 2;
        std::nth_element(points.begin() + lo, points.begin() + m, points.begin() + hi,
                         [y](const Anchor& a, const Anchor& b) {
                             if (y && a.pos.y != b.pos.y) return a.pos.y < b.pos.y;
                             return std::tie(a.pos.x, a.pos.y, a.node) < std::tie(b.pos.x, b.pos.y, b.node);
                         });
        build(lo, m, !y);
        build(m + 1, hi, !y);
    }

    // Skip whole subtrees of the query component, especially on a split ground plane.
    std::size_t mark(std::size_t lo, std::size_t hi) {
        const auto m = (lo + hi) / 2;
        auto group = points[m].group;
        if (lo < m && mark(lo, m) != group) group = mixed;
        if (m + 1 < hi && mark(m + 1, hi) != group) group = mixed;
        return uniform_[m] = group;
    }

    void nearest(std::size_t i, std::size_t lo, std::size_t hi, bool y, Link& best) const {
        if (lo == hi) return;
        const auto m = (lo + hi) / 2;
        if (uniform_[m] == points[i].group) return;
        const Vec d = points[i].pos - points[m].pos;
        if (points[i].group != points[m].group) {
            // CN_ANCHOR::Dist rounds to whole nm. Coincident anchors on separate
            // layers have weight one so that Kruskal reports the edge.
            const double w = std::max(1.0, std::round(std::hypot(d.x, d.y)));
            auto [a, b] = std::minmax(i, m);
            if (std::tie(w, a, b) < std::tie(best.weight, best.a, best.b)) best = {w, a, b};
        }
        const double delta = y ? d.y : d.x;
        const bool left = delta < 0;
        nearest(i, left ? lo : m + 1, left ? m : hi, !y, best);
        if (std::abs(delta) <= best.weight)
            nearest(i, left ? m + 1 : lo, left ? hi : m, !y, best);
    }
};

// RN_NET::OptimizeRNEdges changes the witnesses after it builds the tree.
// Keep the net and both clusters of the original edge. A zone of a different
// net can be a KiCad display witness, but it cannot join these clusters.
void zone_witnesses(const Board& board, const CopperGraph& g, Anchor& a, Anchor& b) {
    auto polygon = [&](std::uint32_t id) -> const Polygon& {
        const auto& n = g.nodes[id];
        return board.zones[n.index].fills[n.fill].poly;
    };
    auto zones = [&](const Anchor& p) {
        std::vector<std::uint32_t> result;
        for (auto id : g.neighbours(p.node))
            if (g.nodes[id].kind == Kind::Island && g.nodes[id].net == g.nodes[p.node].net) result.push_back(id);
        return result;
    };
    const auto left = zones(a), right = zones(b);
    if (left.empty() && right.empty()) return;
    auto connected = [&](const Anchor& p) {
        CoreShape point;
        point.a = point.b = p.pos;
        std::vector<CoreShape> shapes;
        for (auto id : g.neighbours(p.node)) {
            const auto& n = g.nodes[id];
            if (n.kind == Kind::Island) {
                if (polygon(id).contains(p.pos)) return true;
            } else if (n.kind == Kind::Via) {
                const auto& via = board.vias[n.index];
                if (length(via.at - p.pos) <= std::floor(via.widest() / 2)) return true;
            } else if (n.kind == Kind::Graphic) {
                shapes.clear();
                graphic_shapes(board.graphics[n.index], shapes);
                for (const auto& s : shapes)
                    if (closest_cores(point, s).dist <= s.r) return true;
            } else if (n.kind == Kind::Track) {
                const auto t = track_shape(board.tracks[n.index]);
                if (closest_cores(point, t).dist <= t.r) return true;
            } else {
                const auto& pad = board.pads[n.index];
                shapes.clear();
                for (std::size_t i = 0; i < pad.copper.size(); ++i) pad_shapes(pad, static_cast<int>(i), shapes);
                for (const auto& s : shapes)
                    if (closest_cores(point, s).dist <= s.r) return true;
            }
        }
        return false;
    };
    auto nearer = [&](const Anchor& p, Anchor& q, const auto& candidates) {
        double best = dot(p.pos - q.pos, p.pos - q.pos);
        for (auto id : candidates) {
            if (!(g.nodes[id].layers & g.nodes[p.node].layers)) continue;
            for (Vec v : polygon(id).rings().front()) {
                const double d = dot(v - p.pos, v - p.pos);
                if (d < best) {
                    best = d;
                    q = {v, id, q.group};
                }
            }
        }
    };
    if (!connected(a)) nearer(a, b, right);
    else if (!connected(b)) nearer(b, a, left);
    else if (!left.empty() && !right.empty()) {
        auto center = [&](std::uint32_t id) {
            const auto& box = polygon(id).box();
            return Vec{std::floor((box.minx + box.maxx) / 2), std::floor((box.miny + box.maxy) / 2)};
        };
        // KiCad considers up to three pairs by centre distance. Each successful
        // pair replaces the previous one. The last pair supplies the witnesses.
        std::vector<std::tuple<double, std::uint32_t, std::uint32_t>> pairs;
        for (auto i : left)
            for (auto j : right) {
                const Vec d = center(i) - center(j);
                pairs.emplace_back(dot(d, d), i, j);
            }
        std::sort(pairs.begin(), pairs.end());
        const auto [dist, i, j] = pairs[std::min<std::size_t>(pairs.size(), 3) - 1];
        const auto hit = closest_polygons(polygon(i), polygon(j));
        a = {hit.pa, i, a.group};
        b = {hit.pb, j, b.group};
    }
}

}  // namespace

PadOutlines pad_outlines(const Board& board, double max_error) {
    PadOutlines outlines;
    for (const Pad& p : board.pads) {
        for (const PadCopper& c : p.copper) {
            if (c.kind != PadShapeKind::ChamferedRect || !c.rratio) continue;
            std::vector<Vec> ring;
            for (auto v : pad_polygon(c, p.at, p.angle, max_error)) ring.push_back({double(v.x), double(v.y)});
            if (!ring.empty()) outlines.emplace(&c, Polygon({std::move(ring)}));
        }
    }
    return outlines;
}

Connectivity update_connectivity(const Board& b, bool propagate, bool track_links,
                                 std::shared_ptr<ConnectivityCache>& cache, const Edits* edits,
                                 ConnectivityStats* stats, const PadOutlines* outlines,
                                 bool track_vias, unsigned threads) {
    if (!cache) cache = std::make_shared<ConnectivityCache>();
    if (outlines) return Pass(b, propagate, *outlines).run(track_links, track_vias, threads, cache.get(), edits, stats);
    return Pass(b, propagate, pad_outlines(b, 5000)).run(track_links, track_vias, threads, cache.get(), edits, stats);
}

Connectivity compute_connectivity(const Board& b, bool propagate, bool track_links, const PadOutlines& outlines,
                                  bool track_vias, unsigned threads) {
    return Pass(b, propagate, outlines).run(track_links, track_vias, threads);
}

Connectivity compute_connectivity(const Board& b, bool propagate, bool track_links, bool track_vias) {
    return compute_connectivity(b, propagate, track_links, pad_outlines(b, 5000), track_vias);
}

// FillIsolatedIslandsMap uses the origin pad of the whole same-net cluster.
// A via alone cannot supply one. HasSingleConnection counts all neighbours.
std::vector<std::vector<IslandState>> island_states(const Board& b, const CopperGraph& graph) {
    std::vector<std::vector<IslandState>> states;
    // FillIsolatedIslandsMap reports each copper island outside the graph.
    // Build omits disabled layers. Footprint zones have no entry in the map.
    for (const auto& z : b.zones) {
        auto& state = states.emplace_back(z.fills.size(), IslandState::Connected);
        if (z.footprint < 0 && !z.rule_area && !z.teardrop)
            for (std::size_t i = 0; i < z.fills.size(); ++i)
                if (b.disabled(z.fills[i].layer) && !z.fills[i].poly.empty()) state[i] = IslandState::Isolated;
    }
    std::vector<bool> has_pad(graph.clusters);
    for (const auto& node : graph.nodes)
        if (node.kind == CopperKind::Pad && node.cluster >= 0 && !is_free_pad(b, b.pads[node.index]))
            has_pad[node.cluster] = true;
    for (std::uint32_t i = 0; i < graph.nodes.size(); ++i) {
        const auto& node = graph.nodes[i];
        if (node.kind != CopperKind::Island || b.zones[node.index].teardrop) continue;
        auto& state = states[node.index][node.fill];
        if (node.cluster < 0 || !has_pad[node.cluster]) state = IslandState::Isolated;
        else if (graph.neighbours(i).size() == 1) state = IslandState::Single;
    }
    return states;
}

RatsnestResult find_unconnected(const Board& b, const CopperGraph& g) {
    RatsnestResult out;
    std::vector<std::vector<std::uint32_t>> members(g.clusters);
    std::map<int, std::vector<int>> nets;
    auto pad_on_copper = [&](int idx) {
        const Pad& p = b.pads[static_cast<std::size_t>(idx)];
        if (!p.layers && !p.disabled) return false;
        if (p.attr == PadAttr::NPTH)
            for (const PadCopper& c : p.copper)
                if (!npth_has_copper(p, c)) return false;
        return true;
    };
    for (std::uint32_t i = 0; i < g.nodes.size(); ++i) {
        const auto& n = g.nodes[i];
        // CN_LIST keeps track and via anchors even on disabled layers. The enabled
        // mask limits which items can touch, not which nets have missing connections.
        if (n.cluster < 0 || n.kind == Kind::Island) continue;
        if (!n.layers && n.kind != Kind::Graphic && n.kind != Kind::Track && n.kind != Kind::Via &&
            !(n.kind == Kind::Pad && pad_on_copper(n.index))) continue;
        auto& c = members[n.cluster];
        if (c.empty()) nets[n.net].push_back(n.cluster);
        c.push_back(i);
    }
    for (std::uint32_t i = 0; i < g.nodes.size(); ++i) {
        const auto& n = g.nodes[i];
        if (n.kind == Kind::Island && n.cluster >= 0 && !members[n.cluster].empty())
            members[n.cluster].push_back(i);
    }
    for (const auto& [net, groups] : nets) {
        if (groups.size() < 2) continue;
        Ratsnest tree;
        for (std::size_t k = 0; k < groups.size(); ++k) {
            auto& cluster = members[groups[k]];
            for (auto id : cluster) {
                const auto& n = g.nodes[id];
                auto add = [&](Vec pos) { tree.points.push_back({pos, id, k}); };
                if (n.kind == Kind::Track) {
                    add(b.tracks[n.index].a);
                    add(b.tracks[n.index].b);
                } else if (n.kind == Kind::Via) {
                    add(b.vias[n.index].at);
                } else if (n.kind == Kind::Graphic) {
                    for (Vec p : graphic_anchors(b.graphics[n.index].geom)) add(p);
                } else if (n.kind == Kind::Pad) {
                    const auto& pad = b.pads[n.index];
                    for (const auto& shape : pad.copper) add(pad.at + rotate_board(shape.offset, pad.angle));
                }
            }
            out.clusters.push_back(std::move(cluster));
        }
        tree.connect(groups.size(), [&](Anchor a, Anchor z) {
            zone_witnesses(b, g, a, z);
            out.edges.push_back({a.node, z.node, a.pos});
        });
    }
    return out;
}

namespace {

// KiCad 10.0.9, uniquePathBetweenNodes in from_to_cache.cpp. The queue holds paths.
// A node is busy only while it is on the current path or a queued path. Keep the
// shared prefixes as a tree so a long chain does not need a copy at each step.
struct PathNode {
    std::uint32_t parent = 0;
    std::size_t children = 0;
    bool busy = false;
    bool past_end = false;
    std::uint32_t siblings = 0;
};

// Bounded live-queue order search (ported from local/item64-live-queue 797f0484).
// Only siblings that can still expand the queue compete for priority. Keep a
// single partial order across all visits and pad pairs in one connected component.
struct PathOrder {
    using Id = std::uint32_t;
    static constexpr unsigned limit = 8;
    static constexpr unsigned trials = 24;
    // Each decision fixes at least one previously unordered pair.
    static constexpr unsigned decisions = limit * (limit - 1) / 2;
    struct Trial {
        std::array<std::uint8_t, decisions> winners{};
        unsigned length = 0;
    };
    std::array<Trial, trials> pending;
    unsigned trials_used = 1, current = 0, depth = 0;
    bool forked = false;
    bool overflow = false;
    bool capped = false;
    std::array<Id, limit> items{};
    std::array<unsigned, limit> after{};
    unsigned used = 0;

    void replay(unsigned trial) {
        current = trial;
        depth = used = 0;
        after.fill(0);
        overflow = false;
    }

    unsigned index(Id id) {
        unsigned i = 0;
        while (i < used && items[i] != id) ++i;
        if (i == used && used < limit) items[used++] = id;
        return i;
    }

    unsigned choose(unsigned choices, Id end) {
        // Alternate between the first and last eligible IDs. This gives
        // both ends a turn before the trial limit stops a wide search.
        const bool last = (current + depth) % 2 != 0;
        unsigned winner = last ? std::bit_width(choices) - 1 : std::countr_zero(choices);
        if (!std::has_single_bit(choices)) {
            auto& trial = pending[current];
            if (depth < trial.length) {
                winner = trial.winners[depth];
            } else {
                // While space remains for more trials, try another sibling
                // first so the first path stays busy and queue the
                // destination for a later trial. Once the trial list is
                // full, take the destination first so later trials can
                // release that path instead of repeating the same choice.
                if (trials_used < trials) {
                    if (items[winner] == end) {
                        const unsigned other = choices & ~(1u << winner);
                        winner = last ? std::bit_width(other) - 1 : std::countr_zero(other);
                    }
                    unsigned rest = choices & ~(1u << winner);
                    while (rest && trials_used < trials) {
                        auto& next = pending[trials_used++];
                        std::copy_n(trial.winners.begin(), depth, next.winners.begin());
                        next.winners[depth] = static_cast<std::uint8_t>(std::countr_zero(rest));
                        next.length = depth + 1;
                        rest &= rest - 1;
                    }
                    if (rest) capped = true;
                } else {
                    capped = true;
                    for (unsigned i = 0; i < used; ++i) {
                        if (items[i] == end && (choices & (1u << i))) {
                            winner = i;
                            break;
                        }
                    }
                }
                trial.winners[depth] = static_cast<std::uint8_t>(winner);
            }
            ++depth;
        }
        return winner;
    }

    void arrange(const CopperGraph& g, std::deque<Id>& queue, std::vector<PathNode>& tree, Id end) {
        const auto front = tree[queue.front()];
        tree[queue.front()].siblings = 0;
        unsigned n = 0;
        for (unsigned i = 0; i < front.siblings; ++i) {
            const Id v = queue[i];
            // The siblings are now at the front of the queue. Other busy
            // nodes stay busy until this group drains. A node with
            // only such neighbours cannot add children or affect a sibling.
            const auto live = [&](Id u) {
                return !tree[u].busy || (u != front.parent && tree[u].parent == front.parent && !tree[u].children);
            };
            const auto links = g.neighbours(v);
            if (std::none_of(links.begin(), links.end(), live)) continue;
            if (n == limit) {
                overflow = true;
                return;
            }
            std::swap(queue[n++], queue[i]);
        }
        if (n < 2) return;
        // A candidate can go first if no other sibling must precede
        // it. Do not order the rest. The next visit may rule some out.
        std::array<unsigned, limit> ids;
        unsigned siblings = 0, successors = 0;
        for (unsigned i = 0; i < n; ++i) {
            ids[i] = index(queue[i]);
            if (ids[i] == limit) {
                overflow = true;
                return;
            }
            siblings |= 1u << ids[i];
            successors |= after[ids[i]];
        }
        const unsigned choices = siblings & ~successors;
        const unsigned winner = choose(choices, end);
        // The winner and its predecessors now precede every other
        // sibling and all their successors. Keep this order across pairs.
        const unsigned later = (siblings | successors) & ~(1u << winner);
        for (unsigned i = 0; i < used; ++i)
            if (i == winner || (after[i] & (1u << winner))) after[i] |= later;
        const auto first = std::find(ids.begin(), ids.begin() + n, winner) - ids.begin();
        std::swap(queue[0], queue[first]);
        if (n > 2) tree[queue[1]].siblings = n - 1;
    }
};

std::vector<std::uint32_t> copper_path(const CopperGraph& g, std::uint32_t start, std::uint32_t end,
                                       std::vector<PathNode>& tree, bool reverse, PathOrder* order,
                                       bool explore = false, bool same_net = false) {
    std::vector<std::uint32_t> path;
    std::deque<std::uint32_t> queue{start};
    tree[start] = {start, 0, true};
    std::size_t open = 1;
    bool done = false;
    while (!queue.empty()) {
        if (!done && explore && tree[queue.front()].siblings) {
            order->arrange(g, queue, tree, end);
            if (order->overflow) done = true;
        }
        auto u = queue.front();
        queue.pop_front();
        if (!done) {
            if (!tree[u].past_end) --open;
            const auto neighbours = g.neighbours(u);
            for (std::size_t i = 0; i < neighbours.size(); ++i) {
                const auto v = neighbours[reverse ? neighbours.size() - 1 - i : i];
                if (tree[v].busy || (same_net && g.nodes[v].net != g.nodes[start].net)) continue;
                // KiCad keeps the second path if it finds two. Once an
                // arrival enters the queue its path cannot change. After
                // the second arrival, only drain the tree for reuse.
                if (v == end) {
                    done = !path.empty();
                    path.assign(1, end);
                    for (auto w = u; w != start; w = tree[w].parent) path.push_back(w);
                    path.push_back(start);
                    if (done) break;
                }
                tree[v] = {u, 0, true, tree[u].past_end || v == end};
                if (!tree[v].past_end) ++open;
                ++tree[u].children;
                queue.push_back(v);
            }
            // If every path left in the queue already contains the
            // destination, the search cannot reach it a second time.
            if (!open) done = true;
            const auto count = tree[u].children;
            if (order && count > 1) {
                order->forked = true;
                if (explore) tree[queue[queue.size() - count]].siblings = static_cast<std::uint32_t>(count);
            }
        }
        while (!tree[u].children) {
            tree[u].busy = false;
            if (u == start) break;
            u = tree[u].parent;
            --tree[u].children;
        }
    }
    return path;
}

using PadPairs = std::vector<std::pair<std::uint32_t, std::uint32_t>>;

// A wildcard can name several independent routes. Only pairs in the same
// connected component need a shared order. Follow every edge copper_path
// can take, including zone islands and contacts between different nets.
std::vector<PadPairs> path_groups(const CopperGraph& g, const PadPairs& pairs) {
    if (pairs.size() == 1) return {pairs};
    std::vector<PadPairs> groups;
    std::vector<std::size_t> group(g.nodes.size(), pairs.size());
    std::vector<std::uint32_t> queue;
    for (const auto& pair : pairs) {
        const auto root = pair.first;
        if (group[root] == pairs.size()) {
            group[root] = groups.size();
            groups.emplace_back();
            queue.assign(1, root);
            for (std::size_t i = 0; i < queue.size(); ++i) {
                for (auto v : g.neighbours(queue[i])) {
                    if (group[v] != pairs.size()) continue;
                    group[v] = group[root];
                    queue.push_back(v);
                }
            }
        }
        groups[group[root]].push_back(pair);
    }
    return groups;
}

void compare_paths(const Board& b, const CopperGraph& g, const PadPairs& pairs, std::vector<PathNode>& tree,
                   std::vector<bool>& selected, std::vector<std::uint32_t>& changed,
                   std::vector<std::uint32_t>* uncertain) {
    // KiCad tests membership by parent item. Represent a zone by its
    // first island, but keep the original nodes in the graph-order path.
    std::vector<std::uint32_t> first(b.zones.size());
    for (std::size_t i = g.nodes.size(); i-- > 0;)
        if (g.nodes[i].kind == Kind::Island) first[g.nodes[i].index] = static_cast<std::uint32_t>(i);
    std::vector<bool> present(g.nodes.size()), possible(g.nodes.size()), required(g.nodes.size());
    std::vector<bool> uncertain_seen, endpoint;
    std::vector<bool> fixed_zone(b.zones.size());
    std::vector<std::uint32_t> items, common, comp_queue;
    for (const auto& group : path_groups(g, pairs)) {
        PathOrder order;
        bool group_capped = false;
        enum class Visit { Initial, Reverse, Trial };
        auto collect = [&](Visit visit) {
            const bool initial = visit == Visit::Initial;
            const bool reverse = visit == Visit::Reverse;
            const bool explore = visit == Visit::Trial;
            bool aborted = false;
            for (const auto& [start, end] : group) {
                for (auto v : copper_path(g, start, end, tree, reverse, &order, explore)) {
                    if (initial) selected[v] = true;
                    const auto& node = g.nodes[v];
                    if (node.kind == Kind::Island) v = first[node.index];
                    if (!present[v]) items.push_back(v);
                    present[v] = true;
                }
                if (order.overflow) {
                    aborted = true;
                    break;
                }
            }
            if (order.overflow || order.capped) group_capped = true;
            // Discard an overflowed trial so partial paths never cause false changes.
            if (!aborted) {
                for (auto v : items) possible[v] = true;
                if (initial) common = items;
                else std::erase_if(common, [&](auto v) { return !present[v]; });
            }
            for (auto v : items) present[v] = false;
            items.clear();
        };
        collect(Visit::Initial);
        if (order.forked) {
            collect(Visit::Reverse);
            for (unsigned trial = 0; trial < order.trials_used; ++trial) {
                order.replay(trial);
                collect(Visit::Trial);
            }
        }
        // Islands of a zone can occur in disconnected components.
        // If any component always selects it, the whole call does too.
        for (auto v : common) {
            required[v] = true;
            if (!group_capped && g.nodes[v].kind == Kind::Island) fixed_zone[g.nodes[v].index] = true;
        }
        if (group_capped && uncertain) {
            if (uncertain_seen.empty()) {
                uncertain_seen.assign(g.nodes.size(), false);
                endpoint.assign(g.nodes.size(), false);
            }
            for (const auto& [start, end] : group) {
                // The candidate search proved connectivity without zones.
                // Every route includes both pads, even in an untested order.
                endpoint[start] = endpoint[end] = true;
                if (uncertain_seen[start]) continue;
                uncertain_seen[start] = true;
                comp_queue.assign(1, start);
                for (std::size_t i = 0; i < comp_queue.size(); ++i) {
                    const auto u = comp_queue[i];
                    const auto rep = g.nodes[u].kind == Kind::Island ? first[g.nodes[u].index] : u;
                    uncertain->push_back(rep);
                    for (auto v : g.neighbours(u)) {
                        if (uncertain_seen[v]) continue;
                        uncertain_seen[v] = true;
                        comp_queue.push_back(v);
                    }
                }
            }
        }
    }
    for (std::uint32_t v = 0; v < g.nodes.size(); ++v)
        if (possible[v] && !required[v]) changed.push_back(v);
    if (uncertain && !uncertain->empty()) {
        // Another component may always select this zone through a different island.
        std::erase_if(*uncertain, [&](auto v) {
            const auto& node = g.nodes[v];
            return endpoint[v] || (node.kind == Kind::Island && fixed_zone[node.index]);
        });
        std::sort(uncertain->begin(), uncertain->end());
        uncertain->erase(std::unique(uncertain->begin(), uncertain->end()), uncertain->end());
    }
}

}  // namespace

std::vector<std::uint32_t> from_to(const Board& b, const CopperGraph& g, std::string_view from, std::string_view to,
                                   std::vector<std::uint32_t>* changed,
                                   std::vector<std::uint32_t>* uncertain) {
    PadPairs pairs;
    std::vector<bool> seen(g.nodes.size()), selected(g.nodes.size());
    std::vector<PathNode> tree(g.nodes.size());
    std::vector<std::uint32_t> component, starts, ends;
    for (std::size_t i = 0; i < g.pads; ++i) {
        const auto root = g.pad(i);
        const int net = g.nodes[root].net;
        if (seen[root] || net <= 0) continue;
        // GetConnectedItems(EXCLUDE_ZONES) selects candidates on the same net.
        component.assign(1, root);
        seen[root] = true;
        starts.clear();
        ends.clear();
        for (std::size_t j = 0; j < component.size(); ++j) {
            auto u = component[j];
            for (auto v : g.neighbours(u)) {
                if (seen[v] || g.nodes[v].net != net || g.nodes[v].kind == Kind::Island) continue;
                seen[v] = true;
                component.push_back(v);
            }
            if (g.nodes[u].kind != Kind::Pad) continue;
            const auto& pad = b.pads[g.nodes[u].index];
            if (pad.footprint < 0 || static_cast<std::size_t>(pad.footprint) >= b.footprints.size()) continue;
            const auto& ref = b.footprints[pad.footprint].reference;
            const auto name = ref + "-" + pad.number;
            if (kicad_matches(from, ref, false) || kicad_matches(from, name, false)) starts.push_back(u);
            // KiCad counts both names if the pattern matches both.
            if (kicad_matches(to, ref, false)) ends.push_back(u);
            if (kicad_matches(to, name, false)) ends.push_back(u);
        }
        for (auto start : starts) {
            // Omit the start pad itself. Exactly one other name must match.
            auto end = start;
            for (auto v : ends) {
                if (v == start) continue;
                if (end != start) {
                    end = start;
                    break;
                }
                end = v;
            }
            if (end == start) continue;
            if (changed || uncertain) pairs.emplace_back(start, end);
            else
                for (auto v : copper_path(g, start, end, tree, false, nullptr)) selected[v] = true;
        }
    }
    if (uncertain) uncertain->clear();
    if (changed) changed->clear();
    if (!pairs.empty()) {
        std::vector<std::uint32_t> ignored;
        compare_paths(b, g, pairs, tree, selected, changed ? *changed : ignored, uncertain);
    }
    std::vector<std::uint32_t> result;
    for (std::uint32_t u = 0; u < selected.size(); ++u)
        if (selected[u]) result.push_back(u);
    return result;
}

std::vector<std::uint32_t> copper_path(const CopperGraph& g, std::uint32_t start, std::uint32_t end) {
    std::vector<PathNode> tree(g.nodes.size());
    return copper_path(g, start, end, tree, false, nullptr, false, true);
}

}  // namespace hd
