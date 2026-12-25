// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/connectivity.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <map>
#include <unordered_map>

#include "core_shape.hpp"
#include "kicad_arc.hpp"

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
    std::uint64_t found_on;  // KiCad finds and counts it on these: StartLayer to EndLayer
};

// KiCad's FlashLayer for an NPTH pad: no copper where the hole takes all of the pad.
bool npth_has_copper(const Pad& p, const PadCopper& c) {
    if (c.offset.x != 0 || c.offset.y != 0) return true;
    if (c.kind == PadShapeKind::Circle && !p.oblong) return !(p.drill.x >= c.size.x);
    if (c.kind == PadShapeKind::Oval && p.oblong) return !(p.drill.x >= c.size.x && p.drill.y >= c.size.y);
    return true;
}

bool removes_unused(UnusedLayers u) { return u == UnusedLayers::RemoveAll || u == UnusedLayers::RemoveExceptStartEnd; }

class Pass {
public:
    Pass(const Board& b, bool propagate) : b_(b), propagate_(propagate) {}

    Connectivity run(bool track_links, bool track_vias) {
        Connectivity out;
        const int nl = static_cast<int>(b_.copper_layers.size());
        board_ = span(0, nl - 1);
        last_ = nl - 1;
        index();
        connect();
        if (track_links) links(out);
        propagate(out);
        flash(out);
        free_pads(out);
        bored_ends(out);
        if (track_vias) list_track_vias(out);
        return out;
    }

private:
    const Board& b_;
    bool propagate_ = true;
    std::uint64_t board_ = 0;
    int last_ = 0;
    double cell_ = 2e6;
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> grid_;
    std::vector<Item> items_;
    std::vector<int> net_;                         // per item, propagated
    std::vector<std::vector<std::uint32_t>> adj_;  // connections
    std::vector<std::uint32_t> via_id_, pad_id_;   // item ids

    long cell(double v) const { return static_cast<long>(std::floor(v / cell_)); }
    static std::uint64_t key(long x, long y) {
        return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) | static_cast<std::uint32_t>(y);
    }

    // `box` is the item's copper and hole. KiCad looks for touching items by such boxes too, a
    // track's or via's one unit larger to the right and below (GetBoundingBox), and a bore isn't
    // in them: what touches a bore only outside its pad's box isn't connected to it.
    std::uint32_t add(Kind k, int i, BBox box, std::uint64_t layers, int net) {
        if (k != Kind::Pad) {
            box.maxx += 1;
            box.maxy += 1;
        }
        auto id = static_cast<std::uint32_t>(items_.size());
        layers &= board_;
        items_.push_back({k, i, box, layers, layers ? span(std::countr_zero(layers), 63 - std::countl_zero(layers)) : 0});
        net_.push_back(net);
        return id;
    }

    void index() {
        for (std::size_t i = 0; i < b_.tracks.size(); ++i) {
            const Track& t = b_.tracks[i];
            // KiCad adds an arc's half width twice, and one unit.
            add(Kind::Track, static_cast<int>(i), t.curved ? arc_box(t.geom, t.width + 1) : segment_box(t.a, t.b, t.width / 2),
                bit(t.layer), t.net);
        }
        for (std::size_t i = 0; i < b_.vias.size(); ++i) {
            const Via& v = b_.vias[i];
            via_id_.push_back(add(Kind::Via, static_cast<int>(i), segment_box(v.at, v.at, std::max(v.size, v.drill) / 2),
                                  span(v.layer_from, v.layer_to), v.net));
        }
        for (std::size_t i = 0; i < b_.pads.size(); ++i) {
            const Pad& p = b_.pads[i];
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
            pad_id_.push_back(add(Kind::Pad, static_cast<int>(i), box, layers, p.net));
            // KiCad looks for what touches a pad that isn't plated through on its first copper
            // layer only (CN_LIST::Add).
            if (p.attr != PadAttr::PTH && layers) items_.back().found_on = bit(std::countr_zero(p.layers & board_));
        }
        adj_.resize(items_.size());
    }

    // The hash grid for near(), built when first needed (only free pads ask).
    void hash_grid() {
        if (!grid_.empty() || items_.empty()) return;
        for (std::uint32_t id = 0; id < items_.size(); ++id) {
            const BBox& box = items_[id].box;
            for (long x = cell(box.minx); x <= cell(box.maxx); ++x)
                for (long y = cell(box.miny); y <= cell(box.maxy); ++y) grid_[key(x, y)].push_back(id);
        }
    }

    template <class F>
    void near(const BBox& box, F&& f) const {
        std::vector<std::uint32_t> seen;
        for (long x = cell(box.minx); x <= cell(box.maxx); ++x)
            for (long y = cell(box.miny); y <= cell(box.maxy); ++y) {
                auto it = grid_.find(key(x, y));
                if (it == grid_.end()) continue;
                seen.insert(seen.end(), it->second.begin(), it->second.end());
            }
        std::sort(seen.begin(), seen.end());
        seen.erase(std::unique(seen.begin(), seen.end()), seen.end());
        for (std::uint32_t id : seen)
            if (items_[id].box.overlaps(box)) f(id);
    }

    bool can_change_net(const Item& it) const {
        if (it.kind == Kind::Track) return true;
        if (it.kind == Kind::Via) return !b_.vias[static_cast<std::size_t>(it.index)].free;
        return false;
    }

    // KiCad's ConditionallyFlashed: may this item lose its pad on layer l?
    bool conditional(const Item& it, int l) const {
        if (it.kind == Kind::Track) return false;
        UnusedLayers u;
        int start = 0, end = last_;
        if (it.kind == Kind::Via) {
            const Via& v = b_.vias[static_cast<std::size_t>(it.index)];
            u = v.unused;
            start = v.drill_start;
            end = v.drill_end;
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
        if (it.kind == Kind::Track) return nullptr;
        return it.kind == Kind::Via ? &b_.vias[static_cast<std::size_t>(it.index)].bores : &b_.pads[static_cast<std::size_t>(it.index)].bores;
    }

    // Which of an item's shapes is on layer l: kBore the bore through it, -1 its bare hole, else
    // its copper (for pads, the index of the shape).
    int variant(const Item& it, int l, bool hole) const {
        if (const Bores* bored = bores(it); bored && bored->on(l)) return kBore;
        if (it.kind == Kind::Pad) {
            const Pad& p = b_.pads[static_cast<std::size_t>(it.index)];
            if (hole && p.attr == PadAttr::PTH) return -1;
            return p.layer_shape.empty() || static_cast<std::size_t>(l) >= p.layer_shape.size() ? 0 : p.layer_shape[static_cast<std::size_t>(l)];
        }
        return hole ? -1 : 0;
    }

    void shapes(const Item& it, int v, std::vector<CoreShape>& out) const {
        out.clear();
        if (it.kind == Kind::Track) {
            const Track& t = b_.tracks[static_cast<std::size_t>(it.index)];
            CoreShape s;
            s.a = t.a;
            s.b = t.b;
            s.curved = t.curved;
            s.arc = t.geom;
            s.r = t.width / 2;
            out.push_back(s);
        } else if (it.kind == Kind::Via) {
            const Via& via = b_.vias[static_cast<std::size_t>(it.index)];
            if (v == kBore) {
                out.push_back(bore_core(via));
                return;
            }
            CoreShape s;
            s.a = s.b = via.at;
            s.r = (v < 0 ? via.drill : via.size) / 2;
            s.circle = true;  // KiCad's via shape, flashed or not, is a SHAPE_CIRCLE
            out.push_back(s);
        } else {
            const Pad& p = b_.pads[static_cast<std::size_t>(it.index)];
            if (v == kBore) {
                out.push_back(bore_core(p));
                return;
            }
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
    static bool overlap(const CoreShape& p, const CoreShape& q) {
        const double d = closest_cores(p, q, p.r + q.r + 1).dist;
        // At a tie within a nanometre, KiCad's integer arithmetic decides (kicad_int.hpp).
        if (const auto t = kicad_tie(p, q, d - p.r - q.r)) return kicad_int::collides(*t, 0, kicad_half(p.r), kicad_half(q.r));
        return d == 0 || d - p.r - q.r < 0;
    }

    bool touch(const Item& ix, const std::vector<CoreShape>& x, const Item& iy, const std::vector<CoreShape>& y) const {
        const Track* arc_x = ix.kind == Kind::Track && b_.tracks[static_cast<std::size_t>(ix.index)].curved
                                 ? &b_.tracks[static_cast<std::size_t>(ix.index)]
                                 : nullptr;
        const Track* arc_y = iy.kind == Kind::Track && b_.tracks[static_cast<std::size_t>(iy.index)].curved
                                 ? &b_.tracks[static_cast<std::size_t>(iy.index)]
                                 : nullptr;
        for (const auto& p : x)
            for (const auto& q : y) {
                if (const CoreShape* circ = arc_x && q.circle ? &q : (arc_y && p.circle ? &p : nullptr)) {
                    const Track* arc = arc_x ? arc_x : arc_y;
                    if (const auto hit = kicad_arc_circle_collides(arc->a, arc->mid, arc->b, arc->width, circ->a, circ->r)) {
                        if (*hit) return true;
                        continue;
                    }
                }
                if (overlap(p, q)) return true;
            }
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
            if (touch(ix, sx, iy, sy)) return true;
        }
        return false;
    }

    // Every pair of items whose boxes overlap, once: a uniform grid, each pair taken in the
    // cell holding the low corner of the overlap of their boxes.
    template <class F>
    void pairs(F&& f) const {
        if (items_.empty()) return;
        BBox all = items_[0].box;
        double extent = 0;
        for (const auto& it : items_) {
            all.minx = std::min(all.minx, it.box.minx);
            all.miny = std::min(all.miny, it.box.miny);
            all.maxx = std::max(all.maxx, it.box.maxx);
            all.maxy = std::max(all.maxy, it.box.maxy);
            extent += std::max(it.box.maxx - it.box.minx, it.box.maxy - it.box.miny);
        }
        double cell = std::max(extent / static_cast<double>(items_.size()), 50000.0);
        const double w = all.maxx - all.minx, h = all.maxy - all.miny;
        const double max_cells = std::max(4096.0, 4.0 * static_cast<double>(items_.size()));
        while ((std::floor(w / cell) + 1) * (std::floor(h / cell) + 1) > max_cells) cell *= 2;
        const auto nx = static_cast<std::size_t>(std::floor(w / cell)) + 1;
        const auto ny = static_cast<std::size_t>(std::floor(h / cell)) + 1;
        auto ix = [&](double x) { return static_cast<std::size_t>(std::clamp(std::floor((x - all.minx) / cell), 0.0, static_cast<double>(nx - 1))); };
        auto iy = [&](double y) { return static_cast<std::size_t>(std::clamp(std::floor((y - all.miny) / cell), 0.0, static_cast<double>(ny - 1))); };
        std::vector<std::size_t> start(nx * ny + 1, 0);
        for (const auto& it : items_)
            for (std::size_t y = iy(it.box.miny); y <= iy(it.box.maxy); ++y)
                for (std::size_t x = ix(it.box.minx); x <= ix(it.box.maxx); ++x) ++start[y * nx + x + 1];
        for (std::size_t c = 0; c < nx * ny; ++c) start[c + 1] += start[c];
        std::vector<std::uint32_t> cells(start.back());
        std::vector<std::size_t> fill(start.begin(), start.end() - 1);
        for (std::uint32_t i = 0; i < items_.size(); ++i) {
            const BBox& b = items_[i].box;
            for (std::size_t y = iy(b.miny); y <= iy(b.maxy); ++y)
                for (std::size_t x = ix(b.minx); x <= ix(b.maxx); ++x) cells[fill[y * nx + x]++] = i;
        }
        for (std::size_t c = 0; c < nx * ny; ++c)
            for (std::size_t a = start[c]; a < start[c + 1]; ++a)
                for (std::size_t b = a + 1; b < start[c + 1]; ++b) {
                    const std::uint32_t i = cells[a], j = cells[b];
                    const BBox& bi = items_[i].box;
                    const BBox& bj = items_[j].box;
                    if (!bi.overlaps(bj)) continue;
                    if (iy(std::max(bi.miny, bj.miny)) * nx + ix(std::max(bi.minx, bj.minx)) != c) continue;
                    f(std::min(i, j), std::max(i, j));
                }
    }

    void connect() {
        auto cond = [&](std::uint32_t id, int l) { return conditional(items_[id], l); };
        pairs([&](std::uint32_t x, std::uint32_t y) {
            const Item& ix = items_[x];
            const Item& iy = items_[y];
            if (!can_change_net(ix) && !can_change_net(iy) && net_[x] != net_[y]) return;
            const std::uint64_t common = ix.layers & iy.layers;
            if (!common || !(ix.found_on & iy.found_on)) return;
            if (ix.kind == Kind::Track && iy.kind == Kind::Track) {  // the common case, quickly
                const Track& a = b_.tracks[static_cast<std::size_t>(ix.index)];
                const Track& b = b_.tracks[static_cast<std::size_t>(iy.index)];
                CoreShape p, q;
                p.a = a.a; p.b = a.b; p.curved = a.curved; p.arc = a.geom; p.r = a.width / 2;
                q.a = b.a; q.b = b.b; q.curved = b.curved; q.arc = b.geom; q.r = b.width / 2;
                if (!overlap(p, q)) return;
            } else if (!touching(x, y, common, cond)) {
                return;
            }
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

    void list_track_vias(Connectivity& out) const {
        for (std::size_t i = 0; i < b_.vias.size(); ++i)
            for (std::uint32_t y : adj_[via_id_[i]])
                if (items_[y].kind == Kind::Track) out.track_vias.emplace_back(items_[y].index, static_cast<int>(i));
        std::sort(out.track_vias.begin(), out.track_vias.end());
    }

    int line_of(const Item& it) const {
        switch (it.kind) {
            case Kind::Track: return b_.tracks[static_cast<std::size_t>(it.index)].line;
            case Kind::Via: return b_.vias[static_cast<std::size_t>(it.index)].line;
            case Kind::Pad: return b_.pads[static_cast<std::size_t>(it.index)].line;
        }
        return 0;
    }

    bool free_pad(const Item& it) const {
        if (it.kind != Kind::Pad) return false;
        const Pad& p = b_.pads[static_cast<std::size_t>(it.index)];
        return p.free && p.net != 0 && short_net_name(b_.nets[static_cast<std::size_t>(p.net)]).rfind("unconnected-(", 0) == 0;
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
                // and vias in file order, then pads (CN_CONNECTIVITY_ALGO::Build; strictly the
                // lowest CN_ITEM address in a std::set, which follows that order).
                std::pair<int, int> first{2, 0};
                for (std::uint32_t m : members) {
                    if (net_[m] <= 0) continue;
                    const std::pair<int, int> key{items_[m].kind == Kind::Pad ? 1 : 0, line_of(items_[m])};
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
    }

    // Layers on which something of the item's net connected to it reaches (IsConnectedOnLayer).
    std::uint64_t connected(std::uint32_t x) const {
        const Item& ix = items_[x];
        const Pad* pad = ix.kind == Kind::Pad ? &b_.pads[static_cast<std::size_t>(ix.index)] : nullptr;
        std::uint64_t m = 0;
        for (std::uint32_t y : adj_[x]) {
            if (net_[y] != net_[x]) continue;
            const Item& iy = items_[y];
            if (pad && iy.kind == Kind::Pad) {
                const Pad& q = b_.pads[static_cast<std::size_t>(iy.index)];
                if (q.footprint == pad->footprint) continue;
                if (removes_unused(pad->unused) && removes_unused(q.unused)) continue;
            }
            m |= iy.found_on;
        }
        return m;
    }

    void flash(Connectivity& out) {
        out.via.resize(b_.vias.size());
        for (std::size_t i = 0; i < b_.vias.size(); ++i) {
            const Via& v = b_.vias[i];
            const std::uint64_t on = items_[via_id_[i]].layers;
            const std::uint64_t ends = bit(v.drill_start) | bit(v.drill_end);
            std::uint64_t keep = on;
            switch (v.unused) {
                case UnusedLayers::KeepAll: break;
                case UnusedLayers::StartEndOnly: keep = on & ends; break;
                case UnusedLayers::RemoveExceptStartEnd: keep = on & (ends | v.zone_layers | connected(via_id_[i])); break;
                case UnusedLayers::RemoveAll: keep = on & (v.zone_layers | connected(via_id_[i])); break;
            }
            out.via[i] = keep;
        }
        out.pad.resize(b_.pads.size());
        for (std::size_t i = 0; i < b_.pads.size(); ++i) {
            const Pad& p = b_.pads[i];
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
                std::uint64_t keep = p.zone_layers | connected(pad_id_[i]);
                if (p.unused == UnusedLayers::RemoveExceptStartEnd) keep |= bit(0) | bit(last_);
                out.pad[i] = on & keep;
            }
        }
    }

    // Each track's connections to bored copper.
    void bored_ends(Connectivity& out) const {
        for (std::size_t t = 0; t < b_.tracks.size(); ++t) {
            std::vector<std::uint32_t> ends;
            for (std::uint32_t y : adj_[t])  // tracks are the first items
                if (const Bores* bored = bores(items_[y]); bored && bored->on(b_.tracks[t].layer)) ends.push_back(y);
            std::sort(ends.begin(), ends.end());
            for (std::uint32_t y : ends) out.bored_ends.push_back({static_cast<int>(t), items_[y].kind == Kind::Pad, items_[y].index});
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
            if (!free_pad(ip)) continue;
            hash_grid();
            int found = -1;
            bool several = false;
            near(ip.box, [&](std::uint32_t y) {
                const Item& iy = items_[y];
                if (iy.kind == Kind::Pad) return;
                const std::uint64_t common = ip.layers & iy.layers;
                if (!common || !touching(pid, y, common, hole)) return;
                if (found >= 0 && found != net_[y]) several = true;
                found = net_[y];
            });
            out.free_pad_net[i] = several ? -1 : found;
        }
    }
};

}  // namespace

Connectivity compute_connectivity(const Board& b, bool propagate, bool track_links, bool track_vias) {
    return Pass(b, propagate).run(track_links, track_vias);
}

}  // namespace hd
