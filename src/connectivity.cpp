// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/connectivity.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <map>

#include "core_shape.hpp"
#include "incremental.hpp"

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

enum class Kind : std::uint8_t { Track, Via, Pad };

struct Item {
    Kind kind;
    int index;
    BBox box;
    std::uint64_t layers;
};

void insert_sorted(std::vector<std::uint32_t>& v, std::uint32_t x) {
    auto it = std::lower_bound(v.begin(), v.end(), x);
    if (it == v.end() || *it != x) v.insert(it, x);
}

void erase_sorted(std::vector<std::uint32_t>& v, std::uint32_t x) {
    auto it = std::lower_bound(v.begin(), v.end(), x);
    if (it != v.end() && *it == x) v.erase(it);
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

    // Every item whose box overlaps `box`, once.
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

    // The boxes overlap, and cell c holds the low corner of the overlap: the one cell a pair
    // that shares several is taken in.
    bool meet_in(std::size_t c, const BBox& p, const BBox& q) const {
        return p.overlaps(q) && iy(std::max(p.miny, q.miny)) * nx_ + ix(std::max(p.minx, q.minx)) == c;
    }
};

// A compact static uniform grid over the items' boxes for cold passes.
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

    // Every pair of items whose boxes overlap, once.
    template <class F>
    void pairs(F&& f) const {
        for (std::size_t c = 0; c < nx_ * ny_; ++c)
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
    return p.free && p.net != 0 && short_net_name(b.nets[static_cast<std::size_t>(p.net)]).rfind("unconnected-(", 0) == 0;
}

Item make_track_item(const Board& b, std::size_t i, std::uint64_t board) {
    const Track& t = b.tracks[i];
    const BBox box = t.curved ? arc_box(t.geom, t.width / 2) : segment_box(t.a, t.b, t.width / 2);
    return {Kind::Track, static_cast<int>(i), box, bit(t.layer) & board};
}

Item make_via_item(const Board& b, std::size_t i, std::uint64_t board) {
    const Via& v = b.vias[i];
    const BBox box = segment_box(v.at, v.at, std::max(v.size, v.drill) / 2);
    return {Kind::Via, static_cast<int>(i), box, span(v.layer_from, v.layer_to) & board};
}

Item make_pad_item(const Board& b, std::size_t i, std::uint64_t board) {
    const Pad& p = b.pads[i];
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
    return {Kind::Pad, static_cast<int>(i), box, layers & board};
}

bool can_change_net_of(const Board& b, const Item& it) {
    if (it.kind == Kind::Track) return true;
    if (it.kind == Kind::Via) return !b.vias[static_cast<std::size_t>(it.index)].free;
    return false;
}

// KiCad's ConditionallyFlashed: may this item lose its pad on layer l?
bool conditional_of(const Board& b, int last, const Item& it, int l) {
    if (it.kind == Kind::Track) return false;
    UnusedLayers u;
    int start = 0, end = last;
    if (it.kind == Kind::Via) {
        const Via& v = b.vias[static_cast<std::size_t>(it.index)];
        u = v.unused;
        start = v.drill_start;
        end = v.drill_end;
    } else {
        u = b.pads[static_cast<std::size_t>(it.index)].unused;
    }
    switch (u) {
        case UnusedLayers::KeepAll: return false;
        case UnusedLayers::RemoveAll: return true;
        default: return l != start && l != end;
    }
}

// Which of an item's shapes is on layer l: -1 its bare hole, else its copper (for pads, the
// index of the shape).
int variant_of(const Board& b, const Item& it, int l, bool hole) {
    if (it.kind == Kind::Pad) {
        const Pad& p = b.pads[static_cast<std::size_t>(it.index)];
        if (hole && p.attr == PadAttr::PTH) return -1;
        return p.layer_shape.empty() || static_cast<std::size_t>(l) >= p.layer_shape.size() ? 0 : p.layer_shape[static_cast<std::size_t>(l)];
    }
    return hole ? -1 : 0;
}

void shapes_of(const Board& b, const Item& it, int v, std::vector<CoreShape>& out) {
    out.clear();
    if (it.kind == Kind::Track) {
        const Track& t = b.tracks[static_cast<std::size_t>(it.index)];
        CoreShape s;
        s.a = t.a;
        s.b = t.b;
        s.curved = t.curved;
        s.arc = t.geom;
        s.r = t.width / 2;
        out.push_back(s);
    } else if (it.kind == Kind::Via) {
        const Via& via = b.vias[static_cast<std::size_t>(it.index)];
        CoreShape s;
        s.a = s.b = via.at;
        s.r = (v < 0 ? via.drill : via.size) / 2;
        s.circle = true;  // KiCad's via shape, flashed or not, is a SHAPE_CIRCLE
        out.push_back(s);
    } else {
        const Pad& p = b.pads[static_cast<std::size_t>(it.index)];
        if (v < 0) {
            CoreShape s;
            s.a = p.hole.a;
            s.b = p.hole.b;
            s.r = p.hole.radius;
            out.push_back(s);
            return;
        }
        const PadCopper& c = p.copper[static_cast<std::size_t>(v)];
        for (const auto& part : c.parts) out.push_back(core_of(c, part));
    }
}

// KiCad's Collide with no clearance: overlapping, not just touching (or cores meeting).
bool overlap(const CoreShape& p, const CoreShape& q) {
    const double d = closest_cores(p, q, p.r + q.r + 1).dist;
    // At a tie within a nanometre, KiCad's integer arithmetic decides (kicad_int.hpp).
    if (const auto t = kicad_tie(p, q, d - p.r - q.r)) return kicad_int::collides(*t, 0, kicad_half(p.r), kicad_half(q.r));
    return d == 0 || d - p.r - q.r < 0;
}

bool touch_shapes(const std::vector<CoreShape>& x, const std::vector<CoreShape>& y) {
    for (const auto& p : x)
        for (const auto& q : y)
            if (overlap(p, q)) return true;
    return false;
}

// Do x and y touch on a copper layer both are on? Each is its copper, or its bare hole
// where `hole` says so (KiCad's connectivity: where it may lose its pad; at check time:
// where it has none).
template <class Hole>
bool items_touch(const Board& b, const Item& ix, const Item& iy, std::uint32_t x, std::uint32_t y,
                 std::uint64_t common, Hole hole) {
    std::vector<std::pair<int, int>> tried;
    std::vector<CoreShape> sx, sy;
    for (std::uint64_t m = common; m; m &= m - 1) {
        const int l = std::countr_zero(m);
        const int vx = variant_of(b, ix, l, hole(x, l));
        const int vy = variant_of(b, iy, l, hole(y, l));
        if (std::find(tried.begin(), tried.end(), std::make_pair(vx, vy)) != tried.end()) continue;
        tried.emplace_back(vx, vy);
        shapes_of(b, ix, vx, sx);
        shapes_of(b, iy, vy, sy);
        if (touch_shapes(sx, sy)) return true;
    }
    return false;
}

bool pair_connects(const Board& b, int last, const std::vector<Item>& items, const std::vector<int>& raw_net,
                   std::uint32_t x, std::uint32_t y) {
    const Item& ix = items[x];
    const Item& iy = items[y];
    if (!can_change_net_of(b, ix) && !can_change_net_of(b, iy) && raw_net[x] != raw_net[y]) return false;
    const std::uint64_t common = ix.layers & iy.layers;
    if (!common) return false;
    if (ix.kind == Kind::Track && iy.kind == Kind::Track) {  // the common case, quickly
        const Track& a = b.tracks[static_cast<std::size_t>(ix.index)];
        const Track& c = b.tracks[static_cast<std::size_t>(iy.index)];
        CoreShape p, q;
        p.a = a.a; p.b = a.b; p.curved = a.curved; p.arc = a.geom; p.r = a.width / 2;
        q.a = c.a; q.b = c.b; q.curved = c.curved; q.arc = c.geom; q.r = c.width / 2;
        return overlap(p, q);
    }
    auto cond = [&](std::uint32_t id, int l) { return conditional_of(b, last, items[id], l); };
    return items_touch(b, ix, iy, x, y, common, cond);
}

int line_of_item(const Board& b, const Item& it) {
    switch (it.kind) {
        case Kind::Track: return b.tracks[static_cast<std::size_t>(it.index)].line;
        case Kind::Via: return b.vias[static_cast<std::size_t>(it.index)].line;
        case Kind::Pad: return b.pads[static_cast<std::size_t>(it.index)].line;
    }
    return 0;
}

bool free_pad_item(const Board& b, const Item& it) {
    return it.kind == Kind::Pad && is_free_pad(b, b.pads[static_cast<std::size_t>(it.index)]);
}

// Layers reached by items of the same net connected to x (IsConnectedOnLayer).
std::uint64_t connected_layers(const Board& b, const std::vector<Item>& items, const std::vector<int>& net,
                               const std::vector<std::uint32_t>& neighbours, std::uint32_t x) {
    const Item& ix = items[x];
    const Pad* pad = ix.kind == Kind::Pad ? &b.pads[static_cast<std::size_t>(ix.index)] : nullptr;
    std::uint64_t m = 0;
    for (std::uint32_t y : neighbours) {
        if (net[y] != net[x]) continue;
        const Item& iy = items[y];
        if (pad && iy.kind == Kind::Pad) {
            const Pad& q = b.pads[static_cast<std::size_t>(iy.index)];
            if (q.footprint == pad->footprint) continue;
            if (removes_unused(pad->unused) && removes_unused(q.unused)) continue;
        }
        if (iy.layers) m |= span(std::countr_zero(iy.layers), 63 - std::countl_zero(iy.layers));
    }
    return m;
}

std::uint64_t flash_via(const Board& b, const Item& it, std::uint64_t conn) {
    const Via& v = b.vias[static_cast<std::size_t>(it.index)];
    const std::uint64_t on = it.layers;
    const std::uint64_t ends = bit(v.drill_start) | bit(v.drill_end);
    switch (v.unused) {
        case UnusedLayers::KeepAll: return on;
        case UnusedLayers::StartEndOnly: return on & ends;
        case UnusedLayers::RemoveExceptStartEnd: return on & (ends | v.zone_layers | conn);
        case UnusedLayers::RemoveAll: return on & (v.zone_layers | conn);
    }
    return on;
}

std::uint64_t flash_pad(const Board& b, int last, const Item& it, std::uint64_t conn) {
    const Pad& p = b.pads[static_cast<std::size_t>(it.index)];
    const std::uint64_t on = it.layers;
    if (p.attr == PadAttr::NPTH) {
        std::uint64_t m = 0;
        for (std::uint64_t r = on; r; r &= r - 1) {
            const int l = std::countr_zero(r);
            if (npth_has_copper(p, p.copper_on(l))) m |= bit(l);
        }
        return m;
    }
    if (p.attr != PadAttr::PTH || p.unused == UnusedLayers::KeepAll) return on;
    std::uint64_t keep = p.zone_layers | conn;
    if (p.unused == UnusedLayers::RemoveExceptStartEnd) keep |= bit(0) | bit(last);
    return on & keep;
}

bool propagate_component(const Board& b, const std::vector<Item>& items, const std::vector<std::uint32_t>& members,
                         std::vector<int>& net, std::vector<char>* was_renetted, std::size_t& renetted,
                         std::size_t& ambiguous) {
    if (members.size() < 2) return false;
    // The pads' net decides, unless they disagree.
    int pad_net = 0;
    bool conflict = false;
    std::map<int, int> votes;
    for (std::uint32_t m : members) {
        const int n = net[m];
        if (n <= 0) continue;
        ++votes[n];
        if (items[m].kind == Kind::Pad && !free_pad_item(b, items[m])) {
            if (pad_net && pad_net != n) conflict = true;
            pad_net = n;
        }
    }
    if (conflict || votes.empty()) return false;
    int origin = pad_net;
    bool is_ambiguous = false;
    if (!origin && votes.size() > 1) {
        ++ambiguous;
        is_ambiguous = true;
    }
    if (!origin) {
        // No pad decides: KiCad takes the net of the first item with one in its cluster
        // search (CN_CLUSTER::Add), which starts from the item it built first: tracks
        // and vias in file order, then pads (CN_CONNECTIVITY_ALGO::Build; strictly the
        // lowest CN_ITEM address in a std::set, which follows that order).
        std::pair<int, int> first{2, 0};
        for (std::uint32_t m : members) {
            if (net[m] <= 0) continue;
            const std::pair<int, int> key{items[m].kind == Kind::Pad ? 1 : 0, line_of_item(b, items[m])};
            if (key < first) {
                first = key;
                origin = net[m];
            }
        }
    }
    for (std::uint32_t m : members)
        if (can_change_net_of(b, items[m]) && net[m] != origin) {
            net[m] = origin;
            if (was_renetted) (*was_renetted)[m] = 1;
            ++renetted;
        }
    return is_ambiguous;
}

class Pass {
public:
    Pass(const Board& b, bool propagate) : b_(b), propagate_(propagate) {}

    Connectivity run(bool track_links, ConnectivityCache* out_cache = nullptr) {
        Connectivity out;
        const int nl = static_cast<int>(b_.copper_layers.size());
        board_ = span(0, nl - 1);
        last_ = nl - 1;
        index();
        connect();
        if (track_links) links(out);
        if (out_cache) raw_net_ = net_;
        if (out_cache) was_renetted_.assign(items_.size(), 0);
        propagate(out);
        flash(out);
        free_pads(out);
        if (out_cache) fill_cache(*out_cache, out, track_links);
        return out;
    }

private:
    const Board& b_;
    bool propagate_ = true;
    std::uint64_t board_ = 0;
    int last_ = 0;
    BoxGrid grid_;
    std::vector<Item> items_;
    std::vector<int> net_;                         // per item, propagated
    std::vector<int> raw_net_;                     // saved only when populating cache
    std::vector<char> was_renetted_;               // saved only when populating cache
    std::vector<std::vector<std::uint32_t>> adj_;  // connections
    std::vector<std::uint32_t> via_id_, pad_id_;   // item ids

    std::uint32_t add(Item it, int net) {
        auto id = static_cast<std::uint32_t>(items_.size());
        items_.push_back(it);
        net_.push_back(net);
        return id;
    }

    void index() {
        items_.reserve(b_.tracks.size() + b_.vias.size() + b_.pads.size());
        net_.reserve(items_.capacity());
        for (std::size_t i = 0; i < b_.tracks.size(); ++i) add(make_track_item(b_, i, board_), b_.tracks[i].net);
        via_id_.reserve(b_.vias.size());
        for (std::size_t i = 0; i < b_.vias.size(); ++i) via_id_.push_back(add(make_via_item(b_, i, board_), b_.vias[i].net));
        pad_id_.reserve(b_.pads.size());
        for (std::size_t i = 0; i < b_.pads.size(); ++i) pad_id_.push_back(add(make_pad_item(b_, i, board_), b_.pads[i].net));
        adj_.resize(items_.size());
        grid_ = BoxGrid(items_);
    }

    void connect() {
        grid_.pairs([&](std::uint32_t x, std::uint32_t y) {
            if (!pair_connects(b_, last_, items_, net_, x, y)) return;
            adj_[x].push_back(y);
            adj_[y].push_back(x);
        });
    }

    // Tracks are the first items, so an item's id is its track's index.
    void links(Connectivity& out) const {
        for (std::uint32_t x = 0; x < b_.tracks.size(); ++x)
            for (std::uint32_t y : adj_[x])
                if (y > x && y < b_.tracks.size()) out.track_links.emplace_back(static_cast<int>(x), static_cast<int>(y));
        std::sort(out.track_links.begin(), out.track_links.end());
    }

    void propagate(Connectivity& out) {
        std::vector<char> seen(items_.size(), 0);
        std::vector<std::uint32_t> members;
        for (std::uint32_t root = 0; root < items_.size(); ++root) {
            if (seen[root]) continue;
            members.clear();
            members.push_back(root);
            seen[root] = 1;
            for (std::size_t k = 0; k < members.size(); ++k)
                for (std::uint32_t n : adj_[members[k]])
                    if (!seen[n]) {
                        seen[n] = 1;
                        members.push_back(n);
                    }
            if (propagate_)
                propagate_component(b_, items_, members, net_, was_renetted_.empty() ? nullptr : &was_renetted_,
                                    out.renetted, out.ambiguous);
        }
        out.track_net.assign(net_.begin(), net_.begin() + static_cast<std::ptrdiff_t>(b_.tracks.size()));
        out.via_net.resize(b_.vias.size());
        for (std::size_t i = 0; i < b_.vias.size(); ++i) out.via_net[i] = net_[via_id_[i]];
    }

    void flash(Connectivity& out) {
        out.via.resize(b_.vias.size());
        for (std::size_t i = 0; i < b_.vias.size(); ++i) {
            const std::uint32_t vid = via_id_[i];
            out.via[i] = flash_via(b_, items_[vid], connected_layers(b_, items_, net_, adj_[vid], vid));
        }
        out.pad.resize(b_.pads.size());
        for (std::size_t i = 0; i < b_.pads.size(); ++i) {
            const std::uint32_t pid = pad_id_[i];
            out.pad[i] = flash_pad(b_, last_, items_[pid], connected_layers(b_, items_, net_, adj_[pid], pid));
        }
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
            if (!free_pad_item(b_, ip)) continue;
            int found = -1;
            bool several = false;
            grid_.near(ip.box, [&](std::uint32_t y) {
                const Item& iy = items_[y];
                if (iy.kind == Kind::Pad) return;
                const std::uint64_t common = ip.layers & iy.layers;
                if (!common || !items_touch(b_, ip, iy, pid, y, common, hole)) return;
                if (found >= 0 && found != net_[y]) several = true;
                found = net_[y];
            });
            out.free_pad_net[i] = several ? -1 : found;
        }
    }

    void fill_cache(ConnectivityCache& c, const Connectivity& out, bool track_links);
};

}  // namespace

struct ConnectivityCache {
    bool propagate = true;
    bool has_track_links = false;
    std::uint64_t board_layers = 0;
    int last_layer = 0;
    std::size_t board_nets = 0;
    std::size_t tracks_count = 0, vias_count = 0, pads_count = 0, zones_count = 0;

    std::vector<Item> items;
    std::vector<int> raw_net;
    std::vector<int> prop_net;
    std::vector<char> was_renetted;
    std::vector<int> pad_raw_net;
    std::vector<char> pad_is_free;
    std::vector<std::uint32_t> free_pads;
    std::size_t renetted = 0;
    std::size_t ambiguous = 0;

    DynamicBoxGrid grid;
    std::vector<std::vector<std::uint32_t>> item_adj;

    std::vector<std::uint64_t> via_flash;
    std::vector<std::uint64_t> pad_flash;
    std::vector<int> free_pad_net;
    std::vector<std::pair<int, int>> track_links;

    std::vector<std::vector<std::uint32_t>> net_nodes;
    std::vector<std::vector<int>> net_clusters;
    std::vector<std::vector<std::uint32_t>> cluster_members;
    std::vector<int> cluster_net;
    std::vector<int> node_cluster;
    int cluster_count = 0;

    bool eligible(const Board& b, bool want_propagate, bool want_track_links, const Edits& edits) const {
        if (!edits.local || edits.zones_changed) return false;
        const int nl = static_cast<int>(b.copper_layers.size());
        if (propagate != want_propagate || (want_track_links && !has_track_links)) return false;
        if (board_layers != span(0, nl - 1) || board_nets != b.nets.size() || b.zones.size() != zones_count) return false;
        if (items.empty() || ambiguous > 0) return false;
        if (edits.tracks.next.size() != tracks_count || edits.vias.next.size() != vias_count ||
            edits.pads.next.size() != pads_count || edits.tracks.prev.size() != b.tracks.size() ||
            edits.vias.prev.size() != b.vias.size() || edits.pads.prev.size() != b.pads.size())
            return false;
        // Full pass when any pad with no net or free pad changes.
        for (std::size_t i = 0; i < pads_count; ++i)
            if (edits.pads.next[i] < 0 && (pad_raw_net[i] == 0 || pad_is_free[i])) return false;
        for (std::size_t i = 0; i < b.pads.size(); ++i)
            if (edits.pads.prev[i] < 0 && (b.pads[i].net == 0 || is_free_pad(b, b.pads[i]))) return false;
        return true;
    }

    Connectivity emit(bool want_track_links) const {
        Connectivity out;
        out.track_net.assign(prop_net.begin(), prop_net.begin() + static_cast<std::ptrdiff_t>(tracks_count));
        out.via_net.assign(prop_net.begin() + static_cast<std::ptrdiff_t>(tracks_count),
                           prop_net.begin() + static_cast<std::ptrdiff_t>(tracks_count + vias_count));
        out.via = via_flash;
        out.pad = pad_flash;
        out.free_pad_net = free_pad_net;
        out.renetted = renetted;
        out.ambiguous = ambiguous;
        if (want_track_links) out.track_links = track_links;
        return out;
    }

    // Returns false if selective propagation encountered an ambiguous cluster and requires a full pass.
    bool apply_edits(const Board& b, bool want_track_links, const Edits& edits, ConnectivityStats* stats) {
        const std::size_t n_old = items.size();
        const std::size_t n_new = b.tracks.size() + b.vias.size() + b.pads.size();

        std::vector<int> old_to_new(n_old, -1);
        std::vector<std::uint32_t> dirty_old, dirty_new;
        bool in_place = (n_old == n_new && tracks_count == b.tracks.size() &&
                         vias_count == b.vias.size() && pads_count == b.pads.size());
        bool reordered = false;

        std::size_t old_base = 0, new_base = 0;
        for (const auto* map : {&edits.tracks, &edits.vias, &edits.pads}) {
            int prev_j = -1;
            for (std::size_t i = 0; i < map->next.size(); ++i) {
                const int j = map->next[i];
                if (j >= 0) {
                    if (j < prev_j) reordered = true;
                    prev_j = j;
                    old_to_new[old_base + i] = static_cast<int>(new_base) + j;
                    if (old_base + i != new_base + static_cast<std::size_t>(j)) in_place = false;
                } else {
                    dirty_old.push_back(static_cast<std::uint32_t>(old_base + i));
                }
            }
            for (std::size_t j = 0; j < map->prev.size(); ++j)
                if (map->prev[j] < 0) dirty_new.push_back(static_cast<std::uint32_t>(new_base + j));
            old_base += map->next.size();
            new_base += map->prev.size();
        }

        std::vector<char> dirty_net(std::max<std::size_t>(board_nets, 1), 0);
        auto mark_net = [&](int net) {
            if (net > 0) dirty_net[static_cast<std::size_t>(net)] = 1;
        };

        std::vector<std::uint32_t> boundary;
        std::vector<char> is_dirty_old_track(tracks_count, 0);

        // 1. Remove old dirty items from adjacency, spatial grid, and net_nodes.
        for (std::uint32_t u : dirty_old) {
            if (u < tracks_count) is_dirty_old_track[u] = 1;
            mark_net(raw_net[u]);
            mark_net(prop_net[u]);
            for (std::uint32_t w : item_adj[u]) {
                mark_net(prop_net[w]);
                if (old_to_new[w] >= 0) {
                    erase_sorted(item_adj[w], u);
                    boundary.push_back(static_cast<std::uint32_t>(old_to_new[w]));
                }
            }
            grid.remove(u);
            if (prop_net[u] > 0) erase_sorted(net_nodes[static_cast<std::size_t>(prop_net[u])], u);
            if (was_renetted[u]) {
                --renetted;
                was_renetted[u] = 0;
            }
            item_adj[u].clear();
        }

        // 2. Update cached track_links for removed/shifted tracks.
        if (want_track_links) {
            std::vector<std::pair<int, int>> kept;
            kept.reserve(track_links.size());
            for (const auto& [a, c] : track_links) {
                if (is_dirty_old_track[static_cast<std::size_t>(a)] ||
                    is_dirty_old_track[static_cast<std::size_t>(c)])
                    continue;
                if (in_place) kept.emplace_back(a, c);
                else {
                    const int na = edits.tracks.next[static_cast<std::size_t>(a)];
                    const int nc = edits.tracks.next[static_cast<std::size_t>(c)];
                    if (na >= 0 && nc >= 0) kept.emplace_back(std::min(na, nc), std::max(na, nc));
                }
            }
            track_links = std::move(kept);
        } else {
            has_track_links = false;
            track_links.clear();
        }

        // 3. Remap surviving indices when counts or positions shifted.
        if (!in_place) {
            std::vector<Item> new_items(n_new);
            std::vector<int> new_raw(n_new, 0), new_prop(n_new, 0);
            std::vector<char> new_renetted(n_new, 0);
            std::vector<std::vector<std::uint32_t>> new_adj(n_new);
            std::vector<int> new_node_cluster(n_new, -1);

            for (std::size_t u = 0; u < n_old; ++u) {
                const int v = old_to_new[u];
                if (v < 0) continue;
                const auto vu = static_cast<std::size_t>(v);
                new_items[vu] = items[u];
                if (new_items[vu].kind == Kind::Track) new_items[vu].index = static_cast<int>(vu);
                else if (new_items[vu].kind == Kind::Via) new_items[vu].index = static_cast<int>(vu - b.tracks.size());
                else new_items[vu].index = static_cast<int>(vu - b.tracks.size() - b.vias.size());
                new_raw[vu] = raw_net[u];
                new_prop[vu] = prop_net[u];
                new_renetted[vu] = was_renetted[u];
                auto& adj = new_adj[vu];
                adj = std::move(item_adj[u]);
                for (std::uint32_t& y : adj) y = static_cast<std::uint32_t>(old_to_new[y]);
                if (reordered) std::sort(adj.begin(), adj.end());
                new_node_cluster[vu] = node_cluster[u];
            }
            auto remap_node_list = [&](std::vector<std::uint32_t>& list, bool sort_if_reordered) {
                std::size_t w = 0;
                for (std::uint32_t u : list) {
                    const int v = old_to_new[u];
                    if (v >= 0) list[w++] = static_cast<std::uint32_t>(v);
                }
                list.resize(w);
                if (sort_if_reordered && reordered) std::sort(list.begin(), list.end());
            };
            for (auto& list : net_nodes) remap_node_list(list, true);
            for (int cid = 0; cid < cluster_count; ++cid)
                if (!dirty_net[static_cast<std::size_t>(cluster_net[static_cast<std::size_t>(cid)])])
                    remap_node_list(cluster_members[static_cast<std::size_t>(cid)], false);

            grid.remap(old_to_new, n_new);

            std::vector<std::uint64_t> new_via_flash(b.vias.size(), 0);
            for (std::size_t i = 0; i < edits.vias.next.size(); ++i)
                if (edits.vias.next[i] >= 0) new_via_flash[static_cast<std::size_t>(edits.vias.next[i])] = via_flash[i];
            via_flash = std::move(new_via_flash);

            std::vector<std::uint64_t> new_pad_flash(b.pads.size(), 0);
            std::vector<int> new_pad_raw(b.pads.size(), 0), new_free_net(b.pads.size(), -1);
            std::vector<char> new_pad_free(b.pads.size(), 0);
            free_pads.clear();
            for (std::size_t i = 0; i < edits.pads.next.size(); ++i) {
                const int j = edits.pads.next[i];
                if (j < 0) continue;
                const auto ju = static_cast<std::size_t>(j);
                new_pad_flash[ju] = pad_flash[i];
                new_pad_raw[ju] = pad_raw_net[i];
                new_pad_free[ju] = pad_is_free[i];
                new_free_net[ju] = free_pad_net[i];
                if (new_pad_free[ju]) free_pads.push_back(static_cast<std::uint32_t>(ju));
            }
            pad_flash = std::move(new_pad_flash);
            pad_raw_net = std::move(new_pad_raw);
            pad_is_free = std::move(new_pad_free);
            free_pad_net = std::move(new_free_net);

            items = std::move(new_items);
            raw_net = std::move(new_raw);
            prop_net = std::move(new_prop);
            was_renetted = std::move(new_renetted);
            item_adj = std::move(new_adj);
            node_cluster = std::move(new_node_cluster);
            tracks_count = b.tracks.size();
            vias_count = b.vias.size();
            pads_count = b.pads.size();
        }

        // 4. Populate newly added or modified items and insert them into the spatial grid.
        std::vector<char> is_dirty_new(n_new, 0);
        const std::size_t via_base = tracks_count;
        const std::size_t pad_base = tracks_count + vias_count;
        for (std::uint32_t x : dirty_new) {
            is_dirty_new[x] = 1;
            if (x < via_base) {
                items[x] = make_track_item(b, x, board_layers);
                raw_net[x] = b.tracks[x].net;
            } else if (x < pad_base) {
                const std::size_t vi = x - via_base;
                items[x] = make_via_item(b, vi, board_layers);
                raw_net[x] = b.vias[vi].net;
            } else {
                const std::size_t pi = x - pad_base;
                items[x] = make_pad_item(b, pi, board_layers);
                raw_net[x] = b.pads[pi].net;
                pad_raw_net[pi] = b.pads[pi].net;
                pad_is_free[pi] = 0;
                free_pad_net[pi] = -1;
            }
            prop_net[x] = raw_net[x];
            was_renetted[x] = 0;
            node_cluster[x] = -1;
            grid.insert(x, items[x].box);
            mark_net(raw_net[x]);
        }

        // 5. Connect dirty items to nearby items.
        for (std::uint32_t x : dirty_new) {
            grid.near(items[x].box, items, [&](std::uint32_t y) {
                if (x == y) return;
                if (is_dirty_new[y] && x > y) return;
                const std::uint32_t lo = std::min(x, y), hi = std::max(x, y);
                if (!pair_connects(b, last_layer, items, raw_net, lo, hi)) return;
                insert_sorted(item_adj[lo], hi);
                insert_sorted(item_adj[hi], lo);
                mark_net(raw_net[y]);
                mark_net(prop_net[y]);
                if (!is_dirty_new[y]) boundary.push_back(y);
                if (want_track_links && lo < tracks_count && hi < tracks_count)
                    track_links.emplace_back(static_cast<int>(lo), static_cast<int>(hi));
            });
        }
        if (want_track_links) {
            std::sort(track_links.begin(), track_links.end());
            track_links.erase(std::unique(track_links.begin(), track_links.end()), track_links.end());
        }

        // 6. Selective propagate ONLY on item_adj components touching dirty_new or boundary.
        std::vector<char> comp_seen(n_new, 0);
        std::vector<std::vector<std::uint32_t>> dirty_comps;
        auto collect_comp = [&](std::uint32_t seed) {
            if (comp_seen[seed]) return;
            std::vector<std::uint32_t> comp{seed};
            comp_seen[seed] = 1;
            for (std::size_t k = 0; k < comp.size(); ++k)
                for (std::uint32_t nb : item_adj[comp[k]])
                    if (!comp_seen[nb]) {
                        comp_seen[nb] = 1;
                        comp.push_back(nb);
                    }
            dirty_comps.push_back(std::move(comp));
        };
        for (std::uint32_t x : dirty_new) collect_comp(x);
        for (std::uint32_t w : boundary) collect_comp(w);

        for (const auto& comp : dirty_comps) {
            std::vector<int> prev_net(comp.size());
            for (std::size_t k = 0; k < comp.size(); ++k) {
                const std::uint32_t u = comp[k];
                prev_net[k] = is_dirty_new[u] ? 0 : prop_net[u];
                prop_net[u] = raw_net[u];
                if (was_renetted[u]) {
                    --renetted;
                    was_renetted[u] = 0;
                }
            }
            if (propagate && comp.size() >= 2) {
                if (propagate_component(b, items, comp, prop_net, &was_renetted, renetted, ambiguous))
                    return false;
            }
            for (std::size_t k = 0; k < comp.size(); ++k) {
                const std::uint32_t u = comp[k];
                const int old_n = prev_net[k];
                const int new_n = prop_net[u];
                if (is_dirty_new[u]) {
                    if (new_n > 0) {
                        insert_sorted(net_nodes[static_cast<std::size_t>(new_n)], u);
                        mark_net(new_n);
                    } else {
                        node_cluster[u] = -1;
                    }
                } else if (old_n != new_n) {
                    if (old_n > 0) {
                        erase_sorted(net_nodes[static_cast<std::size_t>(old_n)], u);
                        mark_net(old_n);
                    }
                    if (new_n > 0) {
                        insert_sorted(net_nodes[static_cast<std::size_t>(new_n)], u);
                        mark_net(new_n);
                    } else {
                        node_cluster[u] = -1;
                    }
                }
            }
            // 7. Selective flash ONLY for vias and pads in dirty components.
            for (std::uint32_t u : comp) {
                if (items[u].kind == Kind::Via) {
                    const auto vi = static_cast<std::size_t>(items[u].index);
                    via_flash[vi] = flash_via(b, items[u], connected_layers(b, items, prop_net, item_adj[u], u));
                } else if (items[u].kind == Kind::Pad) {
                    const auto pi = static_cast<std::size_t>(items[u].index);
                    pad_flash[pi] = flash_pad(b, last_layer, items[u], connected_layers(b, items, prop_net, item_adj[u], u));
                }
            }
        }

        // 8. Selective free-pad net check (zero cost when the board has no free pads).
        if (!free_pads.empty()) {
            auto hole = [&](std::uint32_t id, int l) {
                const Item& it = items[id];
                std::uint64_t bare = 0;
                if (it.kind == Kind::Via) bare = it.layers & ~via_flash[static_cast<std::size_t>(it.index)];
                else if (it.kind == Kind::Pad && b.pads[static_cast<std::size_t>(it.index)].attr == PadAttr::PTH)
                    bare = it.layers & ~pad_flash[static_cast<std::size_t>(it.index)];
                return (bare >> l & 1u) != 0;
            };
            for (std::uint32_t pi : free_pads) {
                const auto pid = static_cast<std::uint32_t>(pad_base + pi);
                const Item& ip = items[pid];
                int found = -1;
                bool several = false;
                grid.near(ip.box, items, [&](std::uint32_t y) {
                    const Item& iy = items[y];
                    if (iy.kind == Kind::Pad) return;
                    const std::uint64_t common = ip.layers & iy.layers;
                    if (!common || !items_touch(b, ip, iy, pid, y, common, hole)) return;
                    if (found >= 0 && found != prop_net[y]) several = true;
                    found = prop_net[y];
                });
                free_pad_net[pi] = several ? -1 : found;
            }
        }

        // 9. Selective per-net cluster rebuild ONLY for dirty nets.
        std::vector<int> pool;
        std::vector<std::pair<int, std::vector<std::uint32_t>>> built;
        std::size_t rebuilt = 0;
        for (std::size_t net = 1; net < dirty_net.size(); ++net) {
            if (!dirty_net[net]) continue;
            ++rebuilt;
            for (int cid : net_clusters[net]) pool.push_back(cid);
            net_clusters[net].clear();
            const auto& nodes = net_nodes[net];
            for (std::uint32_t u : nodes) node_cluster[u] = -1;
            for (std::uint32_t root : nodes) {
                if (node_cluster[root] >= 0) continue;
                std::vector<std::uint32_t> members{root};
                node_cluster[root] = 0;
                for (std::size_t k = 0; k < members.size(); ++k) {
                    const std::uint32_t cur = members[k];
                    for (std::uint32_t nb : item_adj[cur]) {
                        if (prop_net[nb] == static_cast<int>(net) && node_cluster[nb] < 0) {
                            node_cluster[nb] = 0;
                            members.push_back(nb);
                        }
                    }
                }
                built.emplace_back(static_cast<int>(net), std::move(members));
            }
        }
        for (auto& [net, members] : built) {
            int cid;
            if (!pool.empty()) {
                cid = pool.back();
                pool.pop_back();
            } else {
                cid = cluster_count++;
                cluster_members.emplace_back();
                cluster_net.push_back(0);
            }
            const auto cidx = static_cast<std::size_t>(cid);
            cluster_members[cidx] = std::move(members);
            cluster_net[cidx] = net;
            net_clusters[static_cast<std::size_t>(net)].push_back(cid);
            for (std::uint32_t u : cluster_members[cidx]) node_cluster[u] = cid;
        }
        if (!pool.empty()) {
            std::vector<char> dead(static_cast<std::size_t>(cluster_count), 0);
            for (int c : pool) dead[static_cast<std::size_t>(c)] = 1;
            std::sort(pool.begin(), pool.end());
            auto shrink = [&] {
                while (cluster_count > 0 && dead[static_cast<std::size_t>(cluster_count - 1)]) {
                    --cluster_count;
                    cluster_members.pop_back();
                    cluster_net.pop_back();
                }
            };
            for (int dst : pool) {
                shrink();
                if (dst >= cluster_count) break;
                const int src = --cluster_count;
                const auto di = static_cast<std::size_t>(dst);
                const auto si = static_cast<std::size_t>(src);
                const int moved_net = cluster_net[si];
                cluster_members[di] = std::move(cluster_members[si]);
                cluster_net[di] = moved_net;
                dead[di] = 0;
                cluster_members.pop_back();
                cluster_net.pop_back();
                for (std::uint32_t u : cluster_members[di]) node_cluster[u] = dst;
                for (int& id : net_clusters[static_cast<std::size_t>(moved_net)])
                    if (id == src) {
                        id = dst;
                        break;
                    }
            }
            shrink();
        }

        if (stats) *stats = {true, rebuilt};
        return true;
    }
};

namespace {
void Pass::fill_cache(ConnectivityCache& c, const Connectivity& out, bool track_links) {
    c = {};
    c.propagate = propagate_;
    c.has_track_links = track_links;
    c.board_layers = board_;
    c.last_layer = last_;
    c.board_nets = b_.nets.size();
    c.tracks_count = b_.tracks.size();
    c.vias_count = b_.vias.size();
    c.pads_count = b_.pads.size();
    c.zones_count = b_.zones.size();

    c.items = items_;
    c.raw_net = raw_net_;
    c.prop_net = net_;
    c.was_renetted = was_renetted_;
    c.renetted = out.renetted;
    c.ambiguous = out.ambiguous;

    c.pad_raw_net.resize(b_.pads.size());
    c.pad_is_free.assign(b_.pads.size(), 0);
    for (std::size_t i = 0; i < b_.pads.size(); ++i) {
        c.pad_raw_net[i] = b_.pads[i].net;
        if (is_free_pad(b_, b_.pads[i])) {
            c.pad_is_free[i] = 1;
            c.free_pads.push_back(static_cast<std::uint32_t>(i));
        }
    }

    c.grid.build(c.items);

    const std::size_t n = items_.size();
    c.item_adj = adj_;
    for (auto& v : c.item_adj) std::sort(v.begin(), v.end());

    c.via_flash = out.via;
    c.pad_flash = out.pad;
    c.free_pad_net = out.free_pad_net;
    c.track_links = out.track_links;

    c.net_nodes.resize(std::max<std::size_t>(b_.nets.size(), 1));
    c.net_clusters.resize(std::max<std::size_t>(b_.nets.size(), 1));
    c.node_cluster.assign(n, -1);
    for (std::uint32_t u = 0; u < n; ++u)
        if (net_[u] > 0) c.net_nodes[static_cast<std::size_t>(net_[u])].push_back(u);

    std::vector<std::uint32_t> members;
    for (std::uint32_t root = 0; root < n; ++root) {
        if (net_[root] <= 0 || c.node_cluster[root] >= 0) continue;
        const int cid = c.cluster_count++;
        const int net = net_[root];
        members.assign(1, root);
        c.node_cluster[root] = cid;
        for (std::size_t k = 0; k < members.size(); ++k)
            for (std::uint32_t m : c.item_adj[members[k]])
                if (net_[m] == net && c.node_cluster[m] < 0) {
                    c.node_cluster[m] = cid;
                    members.push_back(m);
                }
        c.cluster_net.push_back(net);
        c.net_clusters[static_cast<std::size_t>(net)].push_back(cid);
        c.cluster_members.push_back(members);
    }
}
}  // namespace

Connectivity update_connectivity(const Board& b, bool propagate, bool track_links,
                                 std::shared_ptr<ConnectivityCache>& cache, const Edits* edits,
                                 ConnectivityStats* stats) {
    if (stats) *stats = {};
    if (cache && edits && cache->eligible(b, propagate, track_links, *edits)) {
        if (cache->apply_edits(b, track_links, *edits, stats))
            return cache->emit(track_links);
    }
    if (!cache) cache = std::make_shared<ConnectivityCache>();
    return Pass(b, propagate).run(track_links, cache.get());
}

Connectivity compute_connectivity(const Board& b, bool propagate, bool track_links) { return Pass(b, propagate).run(track_links); }

}  // namespace hd
