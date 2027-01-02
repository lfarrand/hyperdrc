// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/drc.hpp"

#include "areas.hpp"
#include "assertions.hpp"
#include "connection_width.hpp"
#include "disallow.hpp"
#include "core_shape.hpp"
#include "creepage_board.hpp"
#include "kicad_creep.hpp"
#include "kicad_arc.hpp"
#include "kicad_marker.hpp"
#include "kicad_track_box.hpp"
#include "margins.hpp"
#include "outline.hpp"
#include "mask_curves.hpp"
#include "kicad_edge_order.hpp"
#include "curve_utils.hpp"
#include "resolve_cache.hpp"
#include "rule_program.hpp"
#include "schematic_parity.hpp"
#include "sliver.hpp"
#include "track_checks.hpp"
#include "text_vars.hpp"
#include "text_strokes.hpp"
#include "pad_outlines.hpp"
#include "thermal.hpp"
#include "via_centre.hpp"
#include "zone_outline.hpp"
#include "text.hpp"
#include "hd/creepage.hpp"
#include "hd/connectivity.hpp"
#include "hd/dangling.hpp"
#include "hd/diffpair.hpp"
#include "item_shape.hpp"
#include "hd/constraints.hpp"
#include "hd/dru.hpp"
#include "padstack.hpp"
#include "hd/length.hpp"
#include "hd/polyset.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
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
#include <ranges>
#include <set>
#include <stdexcept>
#include <string>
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
        case ItemKind::Disabled: return "disabled";
        case ItemKind::Outline: return "edge";
        case ItemKind::EdgeText: return "text";
        case ItemKind::Board: return "board";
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
// What every box is grown by beside its margin. KiCad's integer arithmetic can decide a tie up
// to 2 nm above the required distance (kicad_tie), and one shape alone may have a margin of 0.
constexpr double kSlack = 2.0;

// Copper and holes are tested against each other; a probe is the copper KiCad tests against
// the board outline when that isn't one of the item's copper shapes (KiCad tests a via or pad
// against the outline with its shape on its first padstack layer only).
// An unflashed NPTH pad still has a shape for the pad-to-via hole test only.
enum class SKind : std::uint8_t { Copper, ViaHoleProbe, Hole, Probe, Edge };

struct Shape : CoreShape {
    SKind kind = SKind::Copper;
    ItemKind src = ItemKind::Track;
    int src_index = 0;  // index into the board vector of `src`
    int item = 0;       // identity of the source item within `src` (outline pieces share one)
    std::uint64_t layers = 0;
    int net = 0;
    bool chord = false;     // an arc that KiCad tests as two chords
    bool straight = false;  // a straight track (not an arc, via or outline)
    bool edge_test = true;  // copper: tested against the outline
    bool bare_hole = false; // copper: a via's or pad's hole where it has no pad
    bool on_copper = true;  // KiCad's IsOnCopperLayer (false for an NPTH pad with no annular ring)
    bool unconnected = false;  // a footprint's graphic: no net at all (not even "no net")
    bool orphaned = false;     // a board gr_* with net 0 and no explicit (net ...): KiCad keeps ORPHANED_ITEM
    // On the layers a backdrill, counterbore or countersink reaches, KiCad takes a circle of the
    // bore's size for the via or pad (`bored`). What the item has there without the bore is kept
    // too: `cut` where some of it is left outside the bore, which KiCad doesn't test, and
    // `gone` as well where none is.
    bool bored = false;
    bool cut = false;
    bool gone = false;
    int sub_order = 0;      // part index within PadCopper::parts (SHAPE_COMPOUND sub-shape order)
    int rkey = 0;           // what rule conditions see of its item (an interned RuleItem)
    std::optional<double> own;  // a pad's own clearance override, or its footprint's
    double margin = 0;      // how far `box` is grown beyond the shape
    BBox box;

    // Only Margin keeps the stroke on a curved edge. Edge.Cuts has zero width.
    bool stroked_edge() const { return kind == SKind::Edge && curved && r > 0; }
};

// Whether two boxes, each grown already (by `grown` together), hold shapes that are more than
// `limit` apart. The gap between two shapes is never less than the gap between their boxes.
bool boxes_apart(const BBox& a, const BBox& b, double grown, double limit) {
    const double dx = std::max(0.0, std::max(a.minx - b.maxx, b.minx - a.maxx) + grown);
    const double dy = std::max(0.0, std::max(a.miny - b.maxy, b.miny - a.maxy) + grown);
    return dx * dx + dy * dy > limit * limit;
}

std::uint64_t span_mask(int from, int to) {
    const int lo = std::max(from, 0);
    const int hi = std::min(to, 63);
    if (lo > hi) return 0;
    const int len = hi - lo + 1;
    const std::uint64_t bits = len == 64 ? ~std::uint64_t{0} : ((std::uint64_t{1} << len) - 1);
    return bits << lo;
}

int lowest_layer(std::uint64_t m) { return m ? std::countr_zero(m) : -1; }

// The mask of the lowest layer in m, 0 if m is empty. Not m & -m: MSVC warns about the minus of
// an unsigned value (C4146).
std::uint64_t lowest_bit(std::uint64_t m) { return m & (~m + 1); }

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
Closest closest(const Shape& p, const Shape& q) {
    // Use the same chords for the gap and position as for the collision.
    if (p.curved != q.curved) {
        const Arc& arc = p.curved ? p.arc : q.arc;
        const Shape& line = p.curved ? q : p;
        if (!line.circle && !line.poly && (arc.line || kicad_large_circle(arc.r))) {
            Closest c = closest_segments(arc.s, arc.line ? arc.e : arc.mid, line.a, line.b);
            if (!arc.line) {
                const Closest d = closest_segments(arc.mid, arc.e, line.a, line.b);
                if (d.dist < c.dist) c = d;
            }
            if (q.curved) std::swap(c.pa, c.pb);
            return c;
        }
    }
    return closest_cores(p, q);
}

auto ref_key(const ItemRef& r) { return std::make_tuple(static_cast<int>(r.kind), r.index); }

// A uniform grid over the shapes `ids` (in ascending order).
template <typename T>
class Grid {
public:
    explicit Grid(const std::vector<T>& shapes)
        : Grid(shapes, std::views::iota(std::uint32_t{0}, static_cast<std::uint32_t>(shapes.size()))) {}

    template <typename Indices>
    Grid(const std::vector<T>& shapes, const Indices& ids) : shapes_(shapes) {
        if (ids.empty()) return;
        BBox all = shapes[ids.front()].box;
        double extent = 0;
        for (std::uint32_t id : ids) {
            const T& s = shapes[id];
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

        // The grid has at most four cells per 32-bit shape ID or 4096
        // cells. Each clamped index fits in a signed 64-bit integer.
        last_x_ = static_cast<double>(nx_ - 1);
        last_y_ = static_cast<double>(ny_ - 1);
        start_.assign(nx_ * ny_ + 1, 0);
        for (std::uint32_t id : ids) for_cells(shapes[id].box, [&](std::size_t c) { ++start_[c + 1]; });
        for (std::size_t c = 0; c < nx_ * ny_; ++c) start_[c + 1] += start_[c];
        entries_.resize(start_.back());
        std::vector<std::size_t> fill(start_.begin(), start_.end() - 1);
        for (std::uint32_t id : ids)
            for_cells(shapes[id].box, [&](std::size_t c) { entries_[fill[c]++] = id; });
    }

    std::size_t cells() const { return nx_ * ny_; }
    std::size_t cell_count(const BBox& b) const {
        if (entries_.empty()) return 0;
        return (ix(b.maxx) - ix(b.minx) + 1) * (iy(b.maxy) - iy(b.miny) + 1);
    }

    template <class F>
    void each_cell(const BBox& b, F&& f) const { for_cells(b, f); }
    std::size_t cell_of(double x, double y) const { return iy(y) * nx_ + ix(x); }
    const std::uint32_t* begin(std::size_t c) const { return entries_.data() + start_[c]; }
    const std::uint32_t* end(std::size_t c) const { return entries_.data() + start_[c + 1]; }

    // Every pair of shapes in cell c whose boxes meet, the lower index first. A pair can share
    // several cells: it is given only in the one that holds the low corner of the overlap.
    template <class F>
    void pairs_in(std::size_t c, F&& f) const {
        const std::uint32_t *b = entries_.data() + start_[c], *e = entries_.data() + start_[c + 1];
        if (e - b < 2) return;
        const std::size_t cy = c / nx_, cx = c - cy * nx_;
        const double cx_lo = ox_ + static_cast<double>(cx) * cell_;
        const double cy_lo = oy_ + static_cast<double>(cy) * cell_;
        const double eps = cell_ * 1e-12 + 1.0;
        for (const std::uint32_t* i = b; i != e; ++i) {
            const BBox& bi = shapes_[*i].box;
            for (const std::uint32_t* j = i + 1; j != e; ++j)
                if (const BBox& bj = shapes_[*j].box;
                    bi.overlaps(bj) && low_corner_is(bi, bj, cx, cy, cx_lo, cy_lo, eps))
                    f(*i, *j);
        }
    }
    // Every shape whose box meets `b`, once each, by the same rule.
    template <class F>
    void each_near(const BBox& b, F&& f) const {
        if (entries_.empty()) return;
        const std::size_t x0 = ix(b.minx), x1 = ix(b.maxx), y0 = iy(b.miny), y1 = iy(b.maxy);
        const double eps = cell_ * 1e-12 + 1.0;
        for (std::size_t cy = y0; cy <= y1; ++cy) {
            const double cy_lo = oy_ + static_cast<double>(cy) * cell_;
            const std::size_t row = cy * nx_;
            for (std::size_t cx = x0; cx <= x1; ++cx) {
                const std::size_t c = row + cx;
                const std::size_t s0 = start_[c], s1 = start_[c + 1];
                if (s0 == s1) continue;
                const double cx_lo = ox_ + static_cast<double>(cx) * cell_;
                for (std::size_t k = s0; k < s1; ++k)
                    if (const BBox& s = shapes_[entries_[k]].box;
                        s.overlaps(b) && low_corner_is(s, b, cx, cy, cx_lo, cy_lo, eps))
                        f(entries_[k]);
            }
        }
    }

private:
    const std::vector<T>& shapes_;
    double cell_ = 1, ox_ = 0, oy_ = 0, last_x_ = 0, last_y_ = 0;
    std::size_t nx_ = 0, ny_ = 0;
    std::vector<std::size_t> start_;
    std::vector<std::uint32_t> entries_;

    bool low_corner_is(const BBox& a, const BBox& b, std::size_t cx, std::size_t cy, double cx_lo, double cy_lo,
                       double eps) const {
        // Both boxes lie in cell (cx, cy), so ix(max(minx)) <= cx and iy(max(miny)) <= cy.
        if (cx > 0) {
            const double mx = std::max(a.minx, b.minx);
            if (mx < cx_lo - eps) return false;
            if (mx <= cx_lo + eps && ix(mx) != cx) return false;
        }
        if (cy > 0) {
            const double my = std::max(a.miny, b.miny);
            if (my < cy_lo - eps) return false;
            if (my <= cy_lo + eps && iy(my) != cy) return false;
        }
        return true;
    }

    std::size_t ix(double x) const {
        const double v = (x - ox_) / cell_;
        return static_cast<std::size_t>(static_cast<std::int64_t>(std::clamp(v, 0.0, last_x_)));
    }
    std::size_t iy(double y) const {
        const double v = (y - oy_) / cell_;
        return static_cast<std::size_t>(static_cast<std::int64_t>(std::clamp(v, 0.0, last_y_)));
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
    Grid<Shape> fine, coarse;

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
// After them come the answers to the functions called with 'A' or 'B', against one zone or
// footprint each: a key (item_key) and a mask, for the targets the item is in only (an item is
// in few of a board's zones, so a mask for each would be nearly all zeros).
struct AreaTable {
    std::vector<std::pair<AreaFn, std::string>> calls;
    std::vector<AreaFn> item_calls;
    std::vector<std::vector<std::uint64_t>> classes;
    std::vector<std::vector<std::uint64_t>> unknowns;
    std::map<std::pair<std::vector<std::uint64_t>, std::vector<std::uint64_t>>, int> index;
    std::vector<char> tech;  // per call: it names an area on a layer that isn't copper

    int call(AreaFn fn, std::string_view arg) const {
        for (std::size_t i = 0; i < calls.size(); ++i)
            if (calls[i].first == fn && calls[i].second == arg) return static_cast<int>(i);
        return -1;
    }
    bool empty() const { return calls.empty() && item_calls.empty(); }
    static std::uint64_t item_key(AreaFn fn, int target) {
        return static_cast<std::uint64_t>(fn) << 32 | static_cast<std::uint32_t>(target);
    }
    std::uint64_t unk_call(std::size_t cls, std::size_t c) const {
        return c < unknowns[cls].size() ? unknowns[cls][c] : 0;
    }
    std::uint64_t lookup_item(const std::vector<std::uint64_t>& c, AreaFn fn, int target) const {
        const std::uint64_t key = item_key(fn, target);
        for (std::size_t i = calls.size(); i + 1 < c.size(); i += 2)
            if (c[i] == key) return c[i + 1];
        return 0;
    }
    std::uint64_t item_mask(int cls, AreaFn fn, int target) const {
        return lookup_item(classes[static_cast<std::size_t>(cls)], fn, target);
    }
    std::uint64_t item_unk_mask(int cls, AreaFn fn, int target) const {
        return lookup_item(unknowns[static_cast<std::size_t>(cls)], fn, target);
    }
    template <class F>
    void each_mask(int cls, F f) const {
        auto visit = [&](const std::vector<std::uint64_t>& c) {
            for (std::size_t i = 0; i < calls.size() && i < c.size(); ++i) f(c[i]);
            for (std::size_t i = calls.size() + 1; i < c.size(); i += 2) f(c[i]);
        };
        visit(classes[static_cast<std::size_t>(cls)]);
        visit(unknowns[static_cast<std::size_t>(cls)]);
    }
    int intern(std::vector<std::uint64_t> masks, std::vector<std::uint64_t> unk = {}) {
        if (std::all_of(unk.begin(), unk.end(), [](std::uint64_t m) { return m == 0; })) unk.clear();
        auto [pos, added] = index.emplace(std::pair{std::move(masks), std::move(unk)}, static_cast<int>(classes.size()));
        if (added) {
            classes.push_back(pos->first.first);
            unknowns.push_back(pos->first.second);
        }
        return pos->second;
    }
};

constexpr int kAnyLayerBit = 63;

// What custom rule conditions see of the board.
class BoardWorld : public RuleWorld {
public:
    BoardWorld(const Board& b, const Rules& r) : b_(b) {
        classes_.resize(std::max<std::size_t>(b.nets.size(), 1));
        only_default_.resize(classes_.size(), false);
        for (std::size_t n = 1; n < b.nets.size(); ++n) {
            classes_[n] = r.classes_by_priority(b.nets[n]);
            only_default_[n] = classes_[n].size() == 1 && classes_[n][0] == "Default";
            if (only_default_[n]) classes_[n].clear();
            names_.emplace(b.nets[n], static_cast<int>(n));
        }
        set_footprint_classes(r);
    }
    std::string_view net_name(int n) const override {
        return n >= 0 && static_cast<std::size_t>(n) < b_.nets.size() ? std::string_view(b_.nets[static_cast<std::size_t>(n)]) : std::string_view();
    }
    const std::vector<std::string>& net_classes(int n) const override {
        return n >= 0 && static_cast<std::size_t>(n) < classes_.size() ? classes_[static_cast<std::size_t>(n)] : classes_[0];
    }
    bool only_default_class(int n) const override {
        return n >= 0 && static_cast<std::size_t>(n) < only_default_.size() && only_default_[static_cast<std::size_t>(n)];
    }
    bool net_exists(std::string_view name) const override { return names_.count(std::string(name)) > 0; }
    int copper_layers() const override { return static_cast<int>(b_.copper_layers.size()); }
    bool enabled_layer_matches(std::string_view pattern) const override {
        for (std::size_t i = 0; i < b_.enabled_other_layers; ++i) {
            const auto& [name, alias] = b_.tech_layers[i];
            if (kicad_matches(pattern, name) || (!alias.empty() && kicad_matches(pattern, alias))) return true;
        }
        return false;
    }
    std::vector<std::string_view> layer_names(int l) const override {
        if (l >= kTechnicalBase) {
            const auto name = technical_name(l);
            for (const auto& [canonical, alias] : b_.tech_layers)
                if (canonical == name && !alias.empty()) return {name, alias};
            return {name};
        }
        std::vector<std::string_view> out;
        if (l >= kTechLayer && static_cast<std::size_t>(l - kTechLayer) < b_.tech_layers.size()) {
            const auto& [canonical, shown] = b_.tech_layers[static_cast<std::size_t>(l - kTechLayer)];
            out.emplace_back(canonical);
            if (!shown.empty()) out.emplace_back(shown);
            return out;
        }
        const std::string_view name = b_.layer_name(l);
        if (name.empty()) return out;
        out.push_back(name);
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
    std::string_view footprint_field(int fp, std::string_view name) const override {
        return fp >= 0 && static_cast<std::size_t>(fp) < b_.footprints.size() ? b_.footprints[static_cast<std::size_t>(fp)].field(name)
                                                                             : std::string_view();
    }
    const std::vector<std::string>& footprint_classes(int fp) const override {
        return fp >= 0 && static_cast<std::size_t>(fp) < footprint_classes_.size() ? footprint_classes_[static_cast<std::size_t>(fp)] : none_;
    }
    // KiCad's EDA_ANGLE::Normalize180.
    double footprint_angle(int fp) const override {
        if (fp < 0 || static_cast<std::size_t>(fp) >= b_.footprints.size()) return 0;
        double a = std::fmod(b_.footprints[static_cast<std::size_t>(fp)].angle, 360.0);
        if (a <= -180.0) a += 360.0;
        if (a > 180.0) a -= 360.0;
        return a;
    }
    std::optional<bool> area(AreaFn fn, std::string_view arg, const RuleItem& item, int layer) const override {
        if (!areas_) return std::nullopt;
        const int c = areas_->call(fn, arg);
        if (c < 0) return std::nullopt;
        if (item.drawing_areas) return (*item.drawing_areas)[static_cast<std::size_t>(c)];
        const bool tech = areas_->tech[static_cast<std::size_t>(c)] != 0;
        if (item.area_class < 0) {  // a graphic or text, which has no shape here
            // An area on copper layers shares no layer with an item that is on none.
            if (item.layer >= kTechLayer && fn < AreaFn::IntersectsCourtyard && !tech) return false;
            return std::nullopt;
        }
        const auto cls = static_cast<std::size_t>(item.area_class);
        if (on_layer(areas_->classes[cls][static_cast<std::size_t>(c)], layer)) return true;
        if (on_layer(areas_->unk_call(cls, static_cast<std::size_t>(c)), layer)) return std::nullopt;
        if (tech) return std::nullopt;  // the item and the area can share a layer that isn't read
        return false;
    }
    std::optional<bool> area_of(AreaFn fn, const RuleItem& target, const RuleItem& item, int layer) const override {
        if (!areas_) return std::nullopt;
        if (item.area_class < 0) return false;
        const int t = target.type == RuleItemType::Zone ? target.zone : target.footprint;
        if (on_layer(areas_->item_mask(item.area_class, fn, t), layer)) return true;
        if (on_layer(areas_->item_unk_mask(item.area_class, fn, t), layer)) return std::nullopt;
        return false;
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
    static bool on_layer(std::uint64_t mask, int layer) {
        const int bit = layer < 0 || layer >= kAnyLayerBit ? kAnyLayerBit : layer;
        return (mask >> bit & 1u) != 0;
    }

    const Board& b_;
    const AreaTable* areas_ = nullptr;
    std::function<std::optional<bool>(AreaFn, std::string_view, const RuleItem&, int)> silk_area_;
    std::vector<std::vector<std::string>> classes_;
    std::vector<std::vector<std::string>> footprint_classes_;  // empty when no rule asks
    const std::vector<std::string> none_;
    std::vector<bool> only_default_;
    std::map<std::string, int> names_;

    void set_footprint_classes(const Rules& r) {
        auto uses_classes = [](const DruRule& d) {
            if (d.condition && d.condition->uses_component_class) return true;
            for (const auto& k : d.constraints)
                if (k.test && k.test->uses_component_class) return true;
            return false;
        };
        if (!r.custom || std::none_of(r.custom->rules.begin(), r.custom->rules.end(), uses_classes)) return;
        footprint_classes_.reserve(b_.footprints.size());
        const int back = b_.copper_index("B.Cu");
        for (std::size_t f = 0; f < b_.footprints.size(); ++f) {
            RuleItem it;
            it.type = RuleItemType::Footprint;
            it.board = &b_;
            it.index = f;
            it.footprint = static_cast<int>(f);
            it.layer = b_.footprints[f].back ? back : 0;
            it.group = b_.footprints[f].group;
            footprint_classes_.push_back(component_classes_of(b_.footprints[f].component_classes, r.class_assignments.get(), *this, it));
        }
    }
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

// The parts of the checker that a selection of checks needs. Findings are filtered by type at
// the end, so a part may find types that were not asked for, but a selected type must never
// lose a part that can change its findings.
struct Parts {
    bool copper;          // copper against copper
    bool hole_clearance;  // copper against holes
    bool edge;            // copper against the outline
    bool holes;           // holes against holes
    bool zone_copper;     // zone fills against copper, and against each other
    bool connection_width, slivers, zones_intersect;
    bool track_width, track_length, track_angle, via_sizes, pad_holes, annular;
    bool keepouts, creepage, silk, mask;
    bool unconnected, zone_conn, missing_profile, text, length, bored, via_centre;
    bool dangling, courtyards, diff_pair, net_ties;
    bool disabled_layer, assertions, footprints, outline, parity;

    explicit Parts(const CheckSet& c)
        // A pair's worst copper finding decides its type, so the three types are found together.
        // A hole clearance finding is dropped for a pair that has a copper finding.
        : copper(c.any({vt::kClearance, vt::kShorting, vt::kTracksCrossing, vt::kHoleClearance})),
          hole_clearance(c.has(vt::kHoleClearance)),
          edge(c.has(vt::kEdgeClearance)),
          holes(c.any({vt::kHoleToHole, vt::kHolesColocated})),
          zone_copper(c.has(vt::kClearance)),
          connection_width(c.has(vt::kConnectionWidth)),
          slivers(c.has(vt::kCopperSliver)),
          zones_intersect(c.has(vt::kZonesIntersect)),
          track_width(c.has(vt::kTrackWidth)),
          track_length(c.has(vt::kTrackSegmentLength)),
          track_angle(c.has(vt::kTrackAngle)),
          via_sizes(c.any({vt::kViaDiameter, vt::kDrill, vt::kMicroviaDrill, vt::kAnnular})),
          pad_holes(c.has(vt::kDrill)),
          annular(c.has(vt::kAnnular)),
          keepouts(c.has(vt::kNotAllowed)),
          creepage(c.has(vt::kCreepage)),
          silk(c.any({vt::kSilkOverlap, vt::kSilkMask, vt::kSilkEdge})),
          mask(c.has(vt::kMaskBridge)),
          unconnected(c.has(vt::kUnconnected)),
          zone_conn(c.any({vt::kIsolated, vt::kStarved})),
          missing_profile(c.has(vt::kMissingProfile)),
          text(c.any({vt::kTextHeight, vt::kTextThickness, vt::kMirroredFront, vt::kNonmirroredBack})),
          length(c.any({vt::kLength, vt::kSkew, vt::kViaCount})),
          bored(c.has(vt::kPostMachined)),
          via_centre(c.has(vt::kViaCentre)),
          dangling(c.any({vt::kTrackDangling, vt::kViaDangling})),
          courtyards(c.any({vt::kCourtyardsOverlap, vt::kPthInCourtyard, vt::kNpthInCourtyard, vt::kMalformedCourtyard, vt::kMissingCourtyard})),
          diff_pair(c.any({vt::kDiffPairGap, vt::kDiffPairUncoupled})),
          net_ties(c.has(vt::kShorting)),
          disabled_layer(c.has(vt::kDisabledLayer)),
          assertions(c.has(vt::kAssertion)),
          footprints(c.any({vt::kPadstack, vt::kPadstackInvalid, vt::kPadWithoutHole, vt::kFootprint,
                            vt::kFootprintTypeMismatch, vt::kShorting, vt::kDrill, vt::kAnnular})),
          outline(c.any({vt::kInvalidOutline, vt::kTextOnEdge})),
          parity(c.any({vt::kDuplicateFootprints, vt::kMissingFootprint, vt::kExtraFootprint, vt::kNetConflict,
                        vt::kSymbolMismatch, vt::kFieldMismatch, vt::kFiltersMismatch})) {}
    bool pairs() const { return copper || hole_clearance || edge || holes; }       // shape against shape
    bool zones() const { return zone_copper || hole_clearance || edge; }           // fill against shape
};

std::optional<double> class_drill(const Board& b, const Rules& rules, int net, bool micro) {
    if (net == 0) return rules.via_drill_for("", micro);
    if (net < 0 || static_cast<std::size_t>(net) >= b.nets.size()) return {};
    return rules.via_drill_for(b.nets[static_cast<std::size_t>(net)], micro);
}

// The same board can be checked with different projects. Only boards with
// a class drill need a copy. Connectivity can see bare holes before propagation.
std::unique_ptr<Board> with_class_drills(const Board& b, const Rules& rules,
                                         std::vector<std::optional<double>>& values) {
    std::unique_ptr<Board> copy;
    for (std::size_t i = 0; i < b.vias.size(); ++i) {
        const Via& v = b.vias[i];
        if (v.drill != 0) continue;
        if (!copy) {
            copy = std::make_unique<Board>(b);
            values.resize(b.vias.size());
        }
        values[i] = class_drill(b, rules, v.net, v.micro);
        // KiCad checks the signed value. For the shape it divides the
        // integer by two, so both -1 nm and 0 nm give a zero radius.
        copy->vias[i].drill = std::max(0.0, values[i].value_or(0));
    }
    return copy;
}

// KiCad 10.0.9 tests tracks in parallel. Each conflicting (zone, layer)
// records the track prefixes that produce distinct cached intersection maps.
struct TrackOrder {
    using ZoneLayer = std::pair<std::size_t, int>;
    static constexpr std::size_t kMaxActive = 5;
    static constexpr std::size_t kMaxStates = 16;
    bool replay = false;
    bool too_many = false;
    std::map<ZoneLayer, std::vector<std::vector<int>>> candidates;
    std::map<ZoneLayer, std::vector<int>> forced;
};

// A board can use the same plane on several layers. Compare the inputs
// to both unions in file order. A different start point or ring order can
// change the fracture and the first neck that KiCad reports.
std::vector<std::size_t> plane_sources(const Board& board, const Connectivity& flash) {
    std::vector<std::size_t> source(board.copper_layers.size());
    std::iota(source.begin(), source.end(), std::size_t{0});
    const auto count = std::min<std::size_t>(source.size(), 64);
    std::uint64_t planes = span_mask(0, static_cast<int>(count) - 1);
    const auto exclude = [&](int layer) {
        if (layer >= 0 && layer < 64) planes &= ~(std::uint64_t{1} << layer);
    };
    for (const auto& track : board.tracks) exclude(track.layer);
    for (const auto& graphic : board.graphics) exclude(graphic.layer);
    if (std::popcount(planes) < 2) return source;

    const auto same_fill = [](const ZoneFill& a, const ZoneFill& b) {
        return std::ranges::equal(a.poly.rings(), b.poly.rings(), [](const auto& r, const auto& s) {
            return std::ranges::equal(r, s, [](Vec p, Vec q) { return p.x == q.x && p.y == q.y; });
        });
    };
    const auto same = [&](int a, int b) {
        const auto both = (std::uint64_t{1} << a) | (std::uint64_t{1} << b);
        const auto differs = [both](std::uint64_t layers) { return (layers & both) && (layers & both) != both; };
        if (differs(board.sliver_unread)) return false;
        for (const auto& z : board.zones) {
            if (z.rule_area) continue;
            if (differs(z.layers)) return false;
            const auto on = [&](int layer) {
                return z.fills | std::views::filter([layer](const ZoneFill& f) { return f.layer == layer; });
            };
            if (!std::ranges::equal(on(a), on(b), same_fill)) return false;
        }
        // Width uses flashed copper. Slivers use the physical via span
        // and include through-hole pads. Keep layers with padstacks separate.
        for (std::size_t i = 0; i < board.vias.size(); ++i) {
            const auto& v = board.vias[i];
            if (differs(flash.via[i]) || v.stack ||
                (v.layer_from <= a && a <= v.layer_to) != (v.layer_from <= b && b <= v.layer_to))
                return false;
        }
        for (std::size_t i = 0; i < board.pads.size(); ++i) {
            const auto& p = board.pads[i];
            if (differs(flash.pad[i]) || differs(p.layers) || !p.layer_shape.empty()) return false;
        }
        return true;
    };
    while (planes) {
        const int a = std::countr_zero(planes);
        planes &= planes - 1;
        for (auto rest = planes; rest; rest &= rest - 1) {
            const int b = std::countr_zero(rest);
            if (same(a, b)) {
                source[static_cast<std::size_t>(b)] = static_cast<std::size_t>(a);
                exclude(b);
            }
        }
    }
    return source;
}

std::optional<BBox> drawing_text_box(const Text& t, const Board& board, const Rules& rules, bool local = false);

struct Checker {
    TrackOrder& order;
    const Board& input;
    std::vector<std::optional<double>> class_drills;
    std::unique_ptr<Board> drilled;

    std::optional<double> drill_value(std::size_t i) const {
        if (drilled && input.vias[i].drill == 0) return class_drills[i];
        return board.vias[i].drill;
    }
    std::size_t via_drills_unchecked = 0;
    const Board& board;
    const Rules& rules;
    const Parts parts;
    std::vector<Shape> shapes;
    std::deque<Polygon> knockout_polygons;  // shapes keep pointers into these
    bool knockout_unchecked = false;
    std::vector<double> net_clearance;
    std::vector<int> partner;                          // diff pair partner net id, or -1
    std::vector<std::optional<double>> pair_gap;       // diff pair clearance override
    std::vector<int> first_edge;
    BoardWorld world;
    ConstraintResolver resolver;
    std::vector<RuleItem> rule_items;            // interned: what conditions see of an item
    std::map<std::tuple<int, bool, int, int, std::uint64_t, int, double, double, double, int, int, int, std::string, double, int, int, bool, int, int, std::string_view, std::uint32_t, std::vector<FromTo>, const PathChanges*>, int> rule_index;
    std::vector<int> track_key, via_key, pad_key, zone_key, graphic_key, mask_graphic_key, surface_graphic_key, other_graphic_key, text_key, edge_key;
    PadOutlines outlines;
    Connectivity flash;                          // propagated nets; where vias and pads have copper
    std::vector<std::vector<int>> graphic_pads;  // per graphic: the pads of its net-tie footprint it meets
    std::vector<std::vector<int>> graphic_ties;  // and the nets those tie it to
    std::vector<int> castellated;                // pads whose holes tracks may cross the edge in
    const bool test_shorts = rules.severity(vt::kShorting) != "ignore";
    const bool test_clearance = rules.severity(vt::kClearance) != "ignore";
    const bool test_tracks = test_clearance || rules.severity(vt::kHoleClearance) != "ignore";
    bool hole_to_hole_tested = rules.hole_to_hole_tested();  // KiCad's hole to hole test runs at all
    bool custom[static_cast<int>(Constraint::Other) + 1] = {};
    // KiCad selects the reported items of a connection in pointer order.
    // An exclusion can name a different member from the one in our report.
    std::set<std::pair<std::string_view, std::string_view>> route_markers;

    bool names_route_item(std::string_view type, ItemRef item) const {
        return !route_markers.empty() && route_markers.contains({type, item_uuid(board, item)});
    }

    Connectivity timed_connectivity(bool propagate, bool track_links, unsigned threads, StageTimes* times) const {
        StageTimer t(times, Stage::Connectivity);
        return compute_connectivity(board, propagate, track_links, outlines, rules.severity(vt::kViaCentre) != "ignore", threads);
    }

    Checker(const Board& b, const Rules& r, const Parts& p, const DrcOptions& opt, unsigned threads, TrackOrder& track_order, StageTimes* times = nullptr)
        : order(track_order), input(b), drilled(with_class_drills(b, r, class_drills)), board(drilled ? *drilled : b), rules(r), parts(p),
          world(board, r), resolver(r, r.custom.get(), world), outlines(pad_outlines(board, r.max_error)),
          flash(timed_connectivity(opt.propagate_nets, p.track_angle && resolver.has_custom(Constraint::TrackAngle), threads, times)) {
        if (drilled) {
            // A pad can give a via a new net. Recheck connectivity if that changes a hole.
            bool changed = false;
            for (std::size_t i = 0; i < b.vias.size(); ++i) {
                const Via& v = b.vias[i];
                if (v.drill != 0 || flash.via_net[i] == v.net) continue;
                double& hole = drilled->vias[i].drill;
                class_drills[i] = class_drill(b, r, flash.via_net[i], v.micro);
                const double next = std::max(0.0, class_drills[i].value_or(0));
                if (hole != next) {
                    hole = next;
                    changed = true;
                }
            }
            if (changed) flash = timed_connectivity(opt.propagate_nets, p.track_angle && resolver.has_custom(Constraint::TrackAngle), threads, times);
            for (std::size_t i = 0; i < b.vias.size(); ++i) {
                if (b.vias[i].drill != 0) continue;
                const Via& v = board.vias[i];
                if (changed && class_drills[i] != class_drill(b, r, flash.via_net[i], v.micro))
                    class_drills[i].reset();
                if (!class_drills[i]) ++via_drills_unchecked;
            }
        }
        for (int c = 0; c <= static_cast<int>(Constraint::Other); ++c) custom[c] = resolver.has_custom(static_cast<Constraint>(c));
        for (const auto& e : r.exclusions) {
            if (e.type != vt::kLength && e.type != vt::kSkew && e.type != vt::kViaCount && e.type != vt::kDiffPairUncoupled) continue;
            route_markers.emplace(e.type, e.main);
            if (e.aux != kNilUuid) route_markers.emplace(e.type, e.aux);
        }
        if (!r.profiles.empty()) {
            custom[static_cast<int>(Constraint::TrackWidth)] = true;
            custom[static_cast<int>(Constraint::Clearance)] = true;
        }
        resolver.cache_nets(static_cast<int>(b.nets.size()));
        make_rule_items();
        net_clearance.resize(std::max<std::size_t>(b.nets.size(), 1));
        net_clearance[0] = std::max(r.clearance, r.min_clearance);
        partner.assign(net_clearance.size(), -1);
        pair_gap.assign(net_clearance.size(), std::nullopt);
        std::map<std::string, int> ids;
        for (std::size_t n = 1; n < b.nets.size(); ++n) ids.emplace(b.nets[n], static_cast<int>(n));
        for (std::size_t n = 1; n < b.nets.size(); ++n) {
            const ClassValues values = r.values_for(b.nets[n]);
            net_clearance[n] = values.clearance;
            std::string other;
            if (!diff_pair_partner(b.nets[n], other)) continue;
            auto it = ids.find(other);
            if (it == ids.end()) continue;
            partner[n] = it->second;
            pair_gap[n] = values.diff_pair_gap;
        }
        build_shapes();
        {
            StageTimer t(times, Stage::AreaClasses);
            prepare_areas(opt);
        }
        resolver.cache_items(rule_items);
        set_margins(opt.uniform_margins);
    }

    // Items that look the same to every rule condition share one key, so resolved constraints
    // are cached per kind of item, not per item. Sizes only count when a condition asks.
    bool sizes_matter = true;
    bool footprints_matter = true;
    bool groups_matter = true;
    bool source_matters = false;
    bool zones_matter = false;   // a condition asks about the zone of the pair itself
    int intern(const RuleItem& it) {
        if (source_matters) {
            rule_items.push_back(it);
            rule_items.back().board = &board;
            return static_cast<int>(rule_items.size() - 1);
        }
        auto key = std::make_tuple(static_cast<int>(it.type), it.connected, it.net, it.layer, it.layers, it.via_type,
                                   sizes_matter ? it.width : 0.0, sizes_matter ? it.diameter : 0.0, sizes_matter ? it.hole : 0.0,
                                   footprints_matter ? it.footprint : -1, it.pad_type, it.pad_shape,
                                   footprints_matter ? std::string(it.pad_number) : std::string(), it.local_clearance, it.area_class,
                                   it.fab_property, it.net_props, groups_matter ? it.group : -1, zones_matter ? it.zone : -1, it.type_name,
                                   it.absent_inner, it.paths, it.path_changes);
        auto [pos, added] = rule_index.emplace(key, static_cast<int>(rule_items.size()));
        if (added) rule_items.push_back(it);
        return pos->second;
    }

    // The group a condition sees an item in: its own, else its footprint's (KiCad's memberOfGroup).
    int group_of(int own, int footprint) const {
        if (own >= 0) return own;
        const auto* fp = board.footprint_at(footprint);
        return fp ? fp->group : own;
    }

    RuleItem graphic_rule(const CopperGraphic& g) const {
        RuleItem r;
        r.type = RuleItemType::Graphic;
        r.drawing = &g;
        r.board = &board;
        r.net_props = true;
        r.layer = g.layer;
        r.footprint = board.footprint_at(g.footprint) ? g.footprint : -1;
        r.group = group_of(g.group, r.footprint);
        r.width = g.geom.shape == GraphicShape::Rect ? g.geom.pts.at(1).x - g.geom.pts.at(0).x : 0;
        return r;
    }

    RuleItem text_item(const Text& t) const {
        RuleItem item;
        constexpr RuleItemType types[] = {RuleItemType::Text, RuleItemType::TextBox, RuleItemType::Dimension,
                                          RuleItemType::Leader, RuleItemType::TableCell, RuleItemType::Table};
        item.type = types[t.kind];
        item.board = &board;
        if (t.kind != Text::Table) {
            item.text = &t;
            item.width = t.width;
        }
        item.footprint = board.footprint_at(t.footprint) ? t.footprint : -1;
        item.group = group_of(t.group, item.footprint);
        item.net_props = t.kind == Text::Box;
        item.connected = item.net_props && item.footprint < 0;
        item.layer = t.layer;
        if (t.layer >= 0 && t.layer < nlayers()) item.layers = layer_bit(t.layer);
        return item;
    }

    // Only the board-wide result needs the flag. Equal lists of order-sensitive
    // calls share a record so otherwise identical items can share a rule key.
    std::map<std::vector<FromTo>, PathChanges> path_changes;

    void make_rule_items() {
        // Track, via, pad, zone, graphic and edge rule items.
        sizes_matter = false;
        footprints_matter = false;
        groups_matter = false;
        std::set<FromTo> calls;
        if (rules.custom && rules.custom->errors.empty())
            for (const auto& r : rules.custom->rules) {
                const bool evaluate = r.not_applied.empty() && (r.checked() || r.physical_area_query());
                if (evaluate) {
                    const auto collect = [&](const Condition& c) { calls.insert(c.path_calls.begin(), c.path_calls.end()); };
                    if (r.condition) collect(*r.condition);
                    for (const auto& c : r.constraints)
                        if (c.test) collect(*c.test);
                }
                if (r.only_assertions()) continue;  // assertion_checks() looks at each item
                if (evaluate && r.condition && r.condition->uses_source) {
                    // Text items bypass this cache.
                    for (const auto& c : r.constraints) {
                        if (c.type != Constraint::TextHeight && c.type != Constraint::TextThickness) source_matters = true;
                    }
                }
                if (r.condition && r.condition->uses_sizes) sizes_matter = true;
                if (r.condition && r.condition->uses_footprint) footprints_matter = true;
                if (r.condition && r.condition->uses_group) groups_matter = true;
                if (r.condition && !r.condition->area_item_calls.empty()) zones_matter = true;
            }
        // Build the cache before workers start. All islands of a zone have the same parent.
        const auto& graph = flash.graph;
        auto item_id = [&](std::uint32_t id) -> std::size_t {
            const auto& node = graph.nodes[id];
            if (node.kind == CopperKind::Island) return graph.nodes.size() + node.index;
            if (node.kind == CopperKind::Graphic) return graph.nodes.size() + board.zones.size() + node.index;
            return id;
        };
        std::map<std::size_t, std::vector<FromTo>> paths, changes;
        std::vector<std::uint32_t> changed, uncertain;
        for (const auto& call : calls) {
            for (auto id : from_to(board, graph, call.first, call.second, &changed, &uncertain)) {
                auto& list = paths[item_id(id)];
                if (list.empty() || list.back() != call) list.push_back(call);
            }
            changed.insert(changed.end(), uncertain.begin(), uncertain.end());
            for (auto id : changed) {
                auto& list = changes[item_id(id)];
                if (list.empty() || list.back() != call) list.push_back(call);
            }
        }
        auto key = [&](RuleItem it, std::size_t id) {
            if (!paths.empty()) {
                auto pos = paths.find(id);
                if (pos != paths.end()) it.paths = std::move(pos->second);
            }
            if (!changes.empty()) {
                auto pos = changes.find(id);
                if (pos != changes.end()) {
                    auto [record, added] = path_changes.try_emplace(pos->second);
                    if (added) record->second.calls = std::move(pos->second);
                    it.path_changes = &record->second;
                }
            }
            return intern(it);
        };
        for (std::size_t i = 0; i < board.tracks.size(); ++i) track_key.push_back(key(track_item(i), graph.track(i)));
        for (std::size_t i = 0; i < board.vias.size(); ++i) via_key.push_back(key(via_item(i), graph.via(i)));
        for (std::size_t i = 0; i < board.pads.size(); ++i) pad_key.push_back(key(pad_item(i), graph.pad(i)));
        for (std::size_t i = 0; i < board.zones.size(); ++i) zone_key.push_back(key(zone_item(i), graph.nodes.size() + i));
        for (std::size_t i = 0; i < board.graphics.size(); ++i)
            graphic_key.push_back(key(graphic_item(i), graph.nodes.size() + board.zones.size() + i));
        for (const auto& g : board.mask_graphics) mask_graphic_key.push_back(intern(graphic_rule(g)));
        if (custom[static_cast<int>(Constraint::SolderMaskExpansion)]) {
            for (const auto& g : board.surface) surface_graphic_key.push_back(intern(graphic_rule(g)));
            for (const auto& g : board.other_graphics)
                other_graphic_key.push_back(intern(graphic_rule(g)));
        }
        const int nl = nlayers();
        // Mask expansion does not support area selectors. Keep these keys
        // separate from the footprint keys built after courtyard indexing.
        if (custom[static_cast<int>(Constraint::SolderMaskExpansion)])
            for (std::size_t f = 0; f < board.footprints.size(); ++f) mask_fp_key.push_back(intern(footprint_item(f)));
        // Different text attributes can select different rules. Give each
        // copper text its own key so the cache keeps those decisions apart.
        text_key.assign(board.texts.size(), -1);
        for (std::size_t i = 0; i < board.texts.size(); ++i) {
            const Text& t = board.texts[i];
            if (t.layer < 0 || (t.layer >= nl && !board.disabled(t.layer)) || (t.kind != Text::Plain && t.kind != Text::Box)) continue;
            text_key[i] = static_cast<int>(rule_items.size());
            rule_items.push_back(text_item(t));
        }
        for (std::size_t i = 0; i < board.edges.size(); ++i) edge_key.push_back(intern(edge_item(i)));
    }

    // What rule conditions see of each item. The area answers (area_class) come later, with
    // prepare_areas().
    RuleItem graphic_item(std::size_t i) const {
        const CopperGraphic& g = board.graphics[i];
        auto it = graphic_rule(g);
        it.index = i;
        it.connected = it.footprint < 0;
        it.net = flash.graphic_net[i];
        if (g.layer < 0) it.layer = board.layer_index(g.disabled_layer);
        it.layers = span_mask(it.layer, it.layer);
        return it;
    }

    RuleItem track_item(std::size_t i) const {
        const Track& t = board.tracks[i];
        RuleItem it;
        it.board = &board;
        it.index = i;
        it.type = t.arc ? RuleItemType::Arc : RuleItemType::Track;
        it.connected = true;
        it.net = flash.track_net[i];
        it.layer = t.layer;
        it.layers = span_mask(t.layer, t.layer);
        it.width = t.width;
        it.group = t.group;
        return it;
    }

    RuleItem via_item(std::size_t i) const {
        const Via& v = board.vias[i];
        RuleItem it;
        it.board = &board;
        it.index = i;
        it.type = RuleItemType::Via;
        it.connected = true;
        it.net = flash.via_net[i];
        it.layers = v.layers;
        it.via_type = static_cast<int>(v.type);
        it.diameter = v.size;
        it.hole = drill_value(i).value_or(0);
        it.group = v.group;
        return it;
    }

    // The copper layer of a footprint's side.
    int side_layer(int footprint) const {
        const auto* fp = board.footprint_at(footprint);
        return fp && fp->back ? static_cast<int>(board.copper_layers.size()) - 1 : 0;
    }

    RuleItem pad_item(std::size_t i) const {
        const Pad& p = board.pads[i];
        RuleItem it;
        it.board = &board;
        it.index = i;
        it.type = RuleItemType::Pad;
        it.connected = true;
        it.net = p.net;
        it.layers = p.layers | p.disabled;
        it.absent_inner = p.absent_inner;
        // KiCad's pads have no Layer of their own: A.Layer finds their footprint's.
        if (const auto* fp = board.footprint_at(p.footprint)) it.layer = fp->back ? static_cast<int>(board.copper_layers.size()) - 1 : 0;
        else if (std::popcount(p.layers) == 1) it.layer = lowest_layer(p.layers);
        it.footprint = p.footprint;
        it.pad_type = static_cast<int>(p.attr);
        it.pad_shape = static_cast<int>(p.copper.empty() ? PadShapeKind::Circle : p.copper[0].kind);
        it.pad_number = p.number;
        it.fab_property = p.fab_property;
        it.group = group_of(p.group, p.footprint);
        return it;
    }

    RuleItem zone_item(std::size_t i) const {
        const Zone& z = board.zones[i];
        RuleItem it;
        it.board = &board;
        it.index = i;
        it.type = RuleItemType::Zone;
        if (z.teardrop) it.type_name = "Track";  // DRC_RULE_CONDITION::EvaluateFor
        it.connected = true;
        it.net = z.layers || z.absent_inner ? z.net : 0;  // KiCad: a zone on no copper layer has no net
        it.layers = z.layers;
        it.absent_inner = z.absent_inner;
        it.layer = kManyLayers;
        if (std::popcount(z.layers) == 1 && z.tech_layers.empty() && !z.absent_inner) it.layer = lowest_layer(z.layers);
        else if (!z.layers && z.tech_layers.size() == 1 && !z.absent_inner) it.layer = kTechLayer + z.tech_layers[0];
        it.local_clearance = z.clearance.value_or(-1.0);
        it.footprint = board.footprint_at(z.footprint) ? z.footprint : -1;
        it.group = group_of(z.group, it.footprint);
        it.zone = static_cast<int>(i);
        return it;
    }

    RuleItem footprint_item(std::size_t i) const {
        RuleItem it;
        it.board = &board;
        it.index = i;
        it.type = RuleItemType::Footprint;
        it.footprint = static_cast<int>(i);
        it.group = board.footprints[i].group;
        it.layer = side_layer(it.footprint);
        it.layers = item_layers(ItemKind::Footprint, it.footprint);
        return it;
    }

    RuleItem edge_item(std::size_t i, bool original = false) const {
        // A board outline graphic is a PCB_SHAPE, which in KiCad 10 is a connected item: its
        // Net, NetName and NetClass are defined (net 0) for rule conditions, so
        // "A.Net != B.Net" holds between a track and the edge (tools/parity_fuzz.py).
        const EdgeSeg& e = board.edges[i];
        RuleItem it;
        it.board = &board;
        it.index = i;
        it.type = RuleItemType::Graphic;
        it.connected = true;
        it.net_props = true;
        it.net = 0;
        it.layer = kTechLayer + (e.margin_layer >= 0 ? e.margin_layer : board.edge_layer);
        it.footprint = e.footprint;
        it.group = group_of(e.group, e.footprint);
        it.edge = true;
        const auto source = static_cast<std::size_t>(e.item);
        if (source < board.edge_shapes.size()) {
            const auto& g = board.edge_shapes[source];
            it.width = g.shape == GraphicShape::Rect && (original || g.fill == "Solid") ? g.pts.at(1).x - g.pts.at(0).x : 0;
        } else {
            it.unknown |= unknown::kWidth;
        }
        return it;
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
        // minimum (DRC_ENGINE::EvalRules), for copper and hole clearances, when the other
        // item is on a copper layer; 0 is no override. A negative one is an override too: only
        // the board minimum is left.
        if (c == Constraint::Clearance || c == Constraint::HoleClearance) {
            const std::optional<double> oa = (!b || b->on_copper) ? a.own : std::nullopt;
            const std::optional<double> ob = (b && a.on_copper) ? b->own : std::nullopt;
            const double v = oa && ob ? std::max(*oa, *ob) : oa ? *oa : ob.value_or(0.0);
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
        if (q.res && q.res->profile) {
            v.rule_label = "tuning profile '" + q.res->profile->name + "'";
            v.rule_severity = q.res->severity;
        } else if (q.res && q.res->rule >= 0) {
            v.rule = q.res->rule;
            v.rule_severity = q.res->severity;
        }
    }

    // A pad's own clearance override, or its footprint's (PAD::GetClearanceOverrides).
    std::optional<double> override_of(const Pad& p) const {
        if (p.clearance) return p.clearance;
        const auto* fp = board.footprint_at(p.footprint);
        return fp ? fp->clearance : std::nullopt;
    }

    // The largest clearance a pad or footprint override can require.
    double max_override() const {
        double m = 0;
        for (const Pad& p : board.pads) m = std::max(m, p.clearance.value_or(0.0));
        for (const Footprint& f : board.footprints) m = std::max(m, f.clearance.value_or(0.0));
        return m;
    }

    void add_parts(const PadCopper& c, Shape base, std::vector<Shape>& out) {
        if (c.kind == PadShapeKind::ChamferedRect) {
            if (auto it = outlines.find(&c); it != outlines.end()) {
                base.poly = &it->second;
                out.push_back(base);
                return;
            }
        }
        for (std::size_t idx = 0; idx < c.parts.size(); ++idx) {
            Shape s = base;
            static_cast<CoreShape&>(s) = core_of(c, c.parts[idx]);
            s.sub_order = static_cast<int>(idx);
            out.push_back(s);
        }
    }

    // The largest distance any rule or override can require. KiCad looks for the pads of one
    // logical pad within it.
    double largest = 0;
    // KiCad 10.0.9 m_DRCMaxClearance (BOARD::GetMaxClearanceValue + DRC_ENGINE implicit
    // barcode rule of 1.0 mm physical_clearance): gates QueryColliding before trackSeg.Intersect
    // and DRC_RTREE::QueryColliding.
    double drc_max_clearance = 0;
    std::vector<double> zone_margin;  // per zone: how far its fills' boxes are grown
    bool uniform_margins = false;     // DrcOptions::uniform_margins

    // BOARD_DESIGN_SETTINGS::GetBiggestClearanceValue includes the implicit
    // 1 mm barcode physical clearance even without a barcode. BOARD then adds
    // the local zone and pad overrides. DRC_CACHE_GENERATOR caps the result.
    double copper_tree_clearance() const {
        double worst = std::max(1e6, rules.max_distance());
        if (rules.custom && rules.custom->errors.empty())
            for (const auto& rule : rules.custom->rules)
                for (const auto& c : rule.constraints)
                    if (c.type == Constraint::PhysicalClearance || c.type == Constraint::PhysicalHoleClearance)
                        worst = std::max(worst, c.min.value_or(0.0));
        worst = std::min(worst, 500e6);
        for (const auto& z : board.zones) worst = std::max(worst, z.clearance.value_or(0.0));
        for (const auto& pad : board.pads) worst = std::max(worst, override_of(pad).value_or(0.0));
        return std::min(worst, static_cast<double>(std::numeric_limits<int>::max() / 3));
    }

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
            if (s.kind == SKind::Copper || s.kind == SKind::ViaHoleProbe) ++in.copper[static_cast<std::size_t>(s.rkey)];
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
            else if (s.kind == SKind::Copper || s.kind == SKind::ViaHoleProbe) g = s.own ? m.pad_copper(k, *s.own) : m.copper[k];
            if (s.kind == SKind::Copper && s.src == ItemKind::Pad && split[static_cast<std::size_t>(s.src_index)]) g = std::max(g, largest / 2);
            grow_box(s, g);
        }
    }
    void grow_box(Shape& s, double by) {
        if (s.chord || (s.src == ItemKind::Track && s.curved && s.arc.line)) {
            // Cover both R-tree expansions and the extra half width of the
            // arc query. test() checks the precise boxes in UUID order.
            by = std::max(by, 2 * drc_max_clearance + std::ceil(s.r) + 2);
        }
        s.margin += by;
        s.box = {s.box.minx - by, s.box.miny - by, s.box.maxx + by, s.box.maxy + by};
    }

    // KiCad's PAD::IsOnCopperLayer (pcbnew/pad.cpp): an NPTH pad has no plated barrel;
    // if any unique shape is a circle or oval with zero offset whose size does not exceed
    // the drill, it has no annular ring and is not on a copper layer.
    static bool pad_on_copper(const Pad& p, std::uint64_t layers) {
        if (!layers || p.copper.empty()) return false;
        if (p.attr == PadAttr::NPTH) {
            for (const PadCopper& c : p.copper) {
                if (c.kind == PadShapeKind::Circle && c.offset.x == 0 && c.offset.y == 0 && c.size.x <= p.drill.x)
                    return false;
                if (c.kind == PadShapeKind::Oval && c.offset.x == 0 && c.offset.y == 0 && c.size.x <= p.drill.x && c.size.y <= p.drill.y)
                    return false;
            }
        }
        return true;
    }

    void build_shapes() {
        largest = std::max(rules.max_distance(), max_override());
        drc_max_clearance = copper_tree_clearance();
        logical_reach = max_clearance_value();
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
            if (t.curved) s.mid = &t.mid;  // Arc collision markers need the original three points.
            s.r = t.width / 2;
            s.layers = span_mask(t.layer, t.layer) & all_layers;  // none: only the outline test sees it
            s.net = flash.track_net[i];
            s.chord = chord_track(t);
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
            const std::uint64_t on = v.layers & all_layers;
            // The copper index only visits GetLayerSet. Connection width
            // asks FlashLayer directly on each board layer (seed 2027019612).
            const std::uint64_t pad = flash.via[i] & on;
            const bool edge_bored = v.bores.on(0);
            s.net = flash.via_net[i];
            s.rkey = via_key[i];
            s.kind = SKind::Copper;
            // KiCad tests a via against the outline with its shape on F.Cu: its pad if it has
            // one there, else its bare hole (also when it doesn't reach F.Cu).
            const bool edge_pad = pad & 1u;
            if (pad && v.stack) {
                std::map<double, std::uint64_t> layers;
                for (auto m = pad; m; m &= m - 1) {
                    const int l = std::countr_zero(m);
                    layers[v.size_on(l)] |= layer_bit(l);
                }
                for (const auto& [size, mask] : layers) {
                    s.layers = mask;
                    s.r = size / 2;
                    s.edge_test = (mask & 1u) && !edge_bored;
                    add_copper(s, v.bores, s.r, edge_bored);
                }
            } else if (pad) {
                s.layers = pad;
                s.r = v.size / 2;
                s.edge_test = edge_pad && !edge_bored;
                add_copper(s, v.bores, s.r, edge_bored);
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
            if (v.bores.layers) add_bores(s, bore_core(v), v.bores, on & pad, on & ~pad, edge_bored ? on : 0);
            s.kind = SKind::Hole;
            s.circle = false;  // its hole a SHAPE_SEGMENT (GetEffectiveHoleShape)
            s.layers = v.layers;  // two holes can meet on a disabled layer alone
            s.r = v.drill / 2;
            shapes.push_back(s);
        }
        for (std::size_t i = 0; i < board.edges.size(); ++i) {
            const EdgeSeg& e = board.edges[i];
            if (e.item < 0 || static_cast<std::size_t>(e.item) >= std::max(board.edges.size(), board.edge_shapes.size()))
                throw std::invalid_argument("invalid outline item index");
            if (static_cast<std::size_t>(e.item) >= first_edge.size()) first_edge.resize(static_cast<std::size_t>(e.item) + 1, -1);
            const bool is_first = first_edge[static_cast<std::size_t>(e.item)] < 0;
            if (is_first) first_edge[static_cast<std::size_t>(e.item)] = static_cast<int>(i);
            if (e.filled) {
                if (e.fill_poly >= 0) {
                    if (static_cast<std::size_t>(e.fill_poly) >= board.edge_polys.size())
                        throw std::invalid_argument("invalid outline fill index");
                    if (!is_first && e.margin_layer < 0) continue;
                    Shape s;
                    s.kind = SKind::Edge;
                    s.src = ItemKind::Edge;
                    s.src_index = static_cast<int>(i);
                    s.item = e.item;
                    s.poly = &board.edge_polys[static_cast<std::size_t>(e.fill_poly)];
                    s.layers = all_layers;
                    s.rkey = edge_key[i];
                    if (is_first) shapes.push_back(s);
                } else if (e.curved) {
                    // Solid or hatched Edge.Cuts circle: KiCad tests it as a filled SHAPE_CIRCLE.
                    Shape s;
                    s.kind = SKind::Edge;
                    s.src = ItemKind::Edge;
                    s.src_index = static_cast<int>(i);
                    s.item = e.item;
                    s.a = s.b = e.geom.c;
                    s.r = e.geom.r;
                    s.circle = true;
                    s.layers = all_layers;
                    s.rkey = edge_key[i];
                    shapes.push_back(s);
                }
                // A filled Margin graphic can also have an outer stroke.
                if (e.margin_layer < 0 || e.width == 0) continue;
            }
            Shape s;
            s.kind = SKind::Edge;
            if (e.margin_layer >= 0) s.r = e.width / 2;
            s.src = ItemKind::Edge;
            s.src_index = static_cast<int>(i);
            s.item = e.item;
            s.a = e.a;
            s.b = e.b;
            s.curved = e.curved;
            s.arc = e.geom;
            s.layers = all_layers;
            s.rkey = edge_key[i];
            if (e.controls) {
                const auto pts = bezier_points(e.a, e.controls->first, e.controls->second, e.b, rules.max_error);
                for (std::size_t j = 1; j < pts.size(); ++j) {
                    s.a = pts[j - 1];
                    s.b = pts[j];
                    shapes.push_back(s);
                }
            } else shapes.push_back(s);
        }
        // KiCad measures to the lines of an outline graphic, but to the whole of a solid one.
        for (const EdgeArea& area : board.edge_areas) {
            if (area.item < 0 || static_cast<std::size_t>(area.item) >= first_edge.size() ||
                first_edge[static_cast<std::size_t>(area.item)] < 0)
                throw std::invalid_argument("invalid outline area index");
            Shape s;
            s.kind = SKind::Edge;
            s.src = ItemKind::Edge;
            s.src_index = first_edge[static_cast<std::size_t>(area.item)];
            s.item = area.item;
            if (area.poly.edge_count() > 0) {
                s.poly = &area.poly;
            } else {
                s.a = s.b = area.centre;
                s.r = area.radius;
                s.circle = true;
            }
            s.layers = all_layers;
            s.rkey = edge_key[static_cast<std::size_t>(s.src_index)];
            shapes.push_back(s);
        }
        for (std::size_t i = 0; i < board.pads.size(); ++i) {
            const Pad& p = board.pads[i];
            if (p.castellated) castellated.push_back(static_cast<int>(i));
            const bool on_cu = pad_on_copper(p, p.layers & all_layers);
            Shape base;
            base.src = ItemKind::Pad;
            base.src_index = static_cast<int>(i);
            base.item = static_cast<int>(i);
            base.net = p.net;
            base.rkey = pad_key[i];
            base.own = override_of(p);
            base.on_copper = on_cu;
            const std::uint64_t on = p.layers & all_layers;
            const std::uint64_t cu = flash.pad[i];
            // Copper by variant: each distinct shape where it has copper (-1: the bare hole of a
            // plated pad where it has no pad).
            // testPadAgainstItem also tests the via drill against an unflashed
            // NPTH pad. GetEffectiveShape uses its padstack shape except on
            // bored layers, which add_bores handles below.
            const bool probe = p.attr == PadAttr::NPTH && parts.hole_clearance && !board.vias.empty();
            std::map<int, std::uint64_t> variants;
            for (std::uint64_t m = on; m; m &= m - 1) {
                int l = std::countr_zero(m);
                if ((cu >> l & 1u) || (probe && !p.bores.on(l))) {
                    int v = p.layer_shape.empty() || static_cast<std::size_t>(l) >= p.layer_shape.size() ? 0 : p.layer_shape[static_cast<std::size_t>(l)];
                    variants[v] |= std::uint64_t{1} << l;
                } else if (p.attr == PadAttr::PTH) {
                    variants[-1] |= std::uint64_t{1} << l;
                }
            }
            // KiCad tests a pad against the outline with its shape on F.Cu (the bare hole for a
            // plated pad without a pad there), except non-copper NPTH (PAD::IsOnCopperLayer is
            // false regardless of drill shape), connector and castellated pads.
            int edge_variant = -2;
            if (on_cu && p.attr != PadAttr::Connector && !p.castellated) {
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
                    // NPTH flashing depends only on this padstack variant.
                    if (!(mask & cu)) s.kind = SKind::ViaHoleProbe;
                    if (!(mask & p.bores.layers)) {
                        add_parts(c, s, shapes);
                        continue;
                    }
                    std::vector<Shape> pad_parts;
                    add_parts(c, s, pad_parts);
                    const double reach = far_reach(c, p.at);
                    for (const Shape& part : pad_parts) add_copper(part, p.bores, reach, edge_bored);
                }
            }
            if (p.bores.layers) {
                const bool has_hole = p.attr == PadAttr::PTH || p.attr == PadAttr::NPTH;
                add_bores(base, bore_core(p), p.bores, on & cu, has_hole ? on & ~cu : 0, edge_bored ? on : 0);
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
                hole_core(s);  // a custom rule sees the pad (its key stays the pad's)
                shapes.push_back(s);
            }
        }
        // Last: a track's shape has the track's index (cores_on, keepout_checks).
        for (std::size_t i = 0; i < board.graphics.size(); ++i) {
            const CopperGraphic& g = board.graphics[i];
            if (g.layer < 0) continue;
            Shape s;
            s.src = ItemKind::Graphic;
            s.src_index = static_cast<int>(i);
            s.item = static_cast<int>(i);
            s.layers = span_mask(g.layer, g.layer);
            s.net = flash.graphic_net[i];
            s.unconnected = board.footprint_at(g.footprint) != nullptr;
            s.orphaned = !s.unconnected && s.net == 0 && !g.has_net;
            s.rkey = graphic_key[i];
            add_parts(g.copper, s, shapes);
        }
        for (std::size_t i = 0; i < board.texts.size(); ++i) {
            const Text& t = board.texts[i];
            if (t.strokes.empty() || text_key[i] < 0) continue;
            Shape s;
            s.src = ItemKind::Text;
            s.src_index = s.item = static_cast<int>(i);
            s.layers = layer_bit(t.layer) & all_layers;  // only edge checks see disabled copper
            s.rkey = text_key[i];
            s.unconnected = !rule_items[static_cast<std::size_t>(s.rkey)].connected;
            if (t.knockout && board.disabled(t.layer)) {
                if (parts.edge) {
                    try {
                        auto polygons = knockout_material(t);
                        if (polygons.empty()) knockout_unchecked = true;
                        for (auto& polygon : polygons) {
                            s.poly = &knockout_polygons.emplace_back(std::move(polygon));
                            shapes.push_back(s);
                        }
                    } catch (const std::runtime_error&) {
                        knockout_unchecked = true;
                    }
                }
                continue;
            }
            for (const auto& stroke : t.strokes) {
                s.a = stroke.a;
                s.b = stroke.b;
                s.r = stroke.radius;
                shapes.push_back(s);
            }
        }
        bool has_chords = false;
        for (auto& s : shapes) {  // set_margins() grows them for the broad phase
            if (s.src == ItemKind::Graphic && s.curved && !s.arc.line) s.chord = kicad_large_circle(s.arc.r);
            has_chords = has_chords || s.chord;
            s.margin = kSlack;
            s.box = core_box(s, kSlack);
            // A rounded fill can stop short of the rectangle between chord
            // ends. The segment test uses the arcs. Include the corners that
            // EDA_SHAPE::getBoundingBox uses for the search (seed 2470).
            if (s.poly && is_round_rect_graphic(s)) {
                const auto& g = board.graphics[static_cast<std::size_t>(s.src_index)].geom;
                grow(s.box, segment_box(g.pts[0], g.pts[1], kSlack));
            }
            if (s.bored) {
                any_bored = true;
                if (s.bare_hole) grow(s.box, core_box(hole_of(s), kSlack));  // tested as either
            }
        }
        // The tree admits the whole pad if a chord reaches any part of it.
        // Keep the drill in the broad phase even when only its copper is near.
        if (has_chords) {
            for (Shape& s : shapes) {
                if (s.kind != SKind::Hole || s.src != ItemKind::Pad) continue;
                for (const PadCopper& copper : pad_of(s)->copper)
                    if (!copper.parts.empty()) grow(s.box, copper.box);
            }
        }
        edge_look_margin = std::max(rules.edge_clearance, resolver.worst(Constraint::EdgeClearance));
        find_ties();
    }

    // f(core) for each part of pad p on layer l as KiCad's GetEffectiveShape gives it: a plated
    // pad's hole where it has no copper; any other pad's shape, on its layers or not.
    template <class F>
    void pad_cores(int p, int l, F f) const {
        const Pad& pad = board.pads[static_cast<std::size_t>(p)];
        if (pad.bores.on(l)) {
            f(bore_core(pad));
            return;
        }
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
            if (g.layer < 0) continue;
            const auto* fp = board.footprint_at(g.footprint);
            if (!fp || !fp->is_net_tie()) continue;
            const Footprint& f = *fp;
            for (int p = f.first_pad; p < f.first_pad + f.pad_count; ++p) {
                bool meets = false;
                pad_cores(p, g.layer, [&](const CoreShape& core) {
                    Shape a;
                    static_cast<CoreShape&>(a) = core;
                    for (const auto& part : g.copper.parts) {
                        Shape b;
                        static_cast<CoreShape&>(b) = core_of(g.copper, part);
                        const auto ring = kicad_ring_gap(a, b, 0);
                        const double gap = ring ? ring->gap : closest(a, b).dist - a.r - b.r;
                        if (collides(gap, 0, a, b)) {
                            meets = true;
                            break;
                        }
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
            // Parsed ties have the source strokes for the polygon union in footprint_checks.
            // A caller can also add groups to a footprint after reading the board.
            if (f.net_tie || !test_shorts || f.pad_count < 2 || !f.is_net_tie()) continue;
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
            TieOutlines tie_outlines{own.empty() ? 0 : own.front(), std::vector<Polygon>(own.size())};
            for (int layer : std::set<int>{0, std::min(1, back), back}) {
                std::vector<std::size_t> drawings;
                for (std::size_t g : own) {
                    if (board.graphics[g].layer != layer) continue;
                    const auto& geom = board.graphics[g].geom;
                    auto& outline = tie_outlines.polygons[g - tie_outlines.first];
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
                    if (drawings.size() > 1 && tie_outlines[g].empty()) {
                        if (std::any_of(drawings.begin(), drawings.end(), [&](std::size_t other) {
                                return enclosed_drawing(board.graphics[g].geom, tie_outlines[other]);
                            })) continue;
                        unsure = true;
                    }
                    std::vector<std::size_t> piece{g};
                    std::erase_if(pieces, [&](const std::vector<std::size_t>& other) {
                        const bool meets = std::any_of(other.begin(), other.end(), [&](std::size_t o) { return graphics_meet(g, o, tie_outlines); });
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
                for (const auto& piece : pieces) net_tie_piece(f, layer, piece, own, tie_outlines, unsure, out);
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

    bool graphics_meet(std::size_t x, std::size_t y, const TieOutlines& tie_outlines) const {
        if (!tie_outlines[x].empty() && !tie_outlines[y].empty()) return convex_outlines_meet(tie_outlines[x], tie_outlines[y]);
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
    static std::vector<std::size_t> outer_graphics(const std::vector<std::size_t>& piece, const TieOutlines& tie_outlines) {
        std::vector<std::size_t> outer;
        for (auto g : piece) {
            const auto& line = tie_outlines[g];
            const auto inside = [&](std::size_t other) {
                if (g == other) return false;
                const auto& container = tie_outlines[other];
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
                       const TieOutlines& tie_outlines, bool& unsure, std::vector<Violation>& out) const {
        BBox box = board.graphics[piece[0]].copper.box;
        for (std::size_t g : piece) {
            const BBox& b = board.graphics[g].copper.box;
            box = {std::min(box.minx, b.minx), std::min(box.miny, b.miny), std::max(box.maxx, b.maxx), std::max(box.maxy, b.maxy)};
        }
        const bool all_convex = std::all_of(piece.begin(), piece.end(), [&](std::size_t g) { return !tie_outlines[g].empty(); });
        auto boundary = piece;
        std::erase_if(boundary, [&](std::size_t g) { return tie_outlines[g].empty(); });
        if (boundary.size() > 2) boundary = outer_graphics(boundary, tie_outlines);
        int first = -1, group = -1;
        for (int p = f.first_pad; p < f.first_pad + f.pad_count; ++p) {
            bool joined = false, surrounded = false;
            pad_cores(p, layer, [&](const CoreShape& core) {
                Shape a;
                static_cast<CoreShape&>(a) = core;
                const Vec at = core.a;  // a polygon's first point
                for (std::size_t g : piece) {
                    const CopperGraphic& graphic = board.graphics[g];
                    if (!tie_outlines[g].empty()) {
                        // FOOTPRINT::CheckNetTies tests pads against the same
                        // corrected polygons that determine the pieces.
                        if (!core_box(core, 0).overlaps(tie_outlines[g].box())) continue;
                        CoreShape stroke;
                        stroke.poly = &tie_outlines[g];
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
            if (all_convex || (boundary.size() == 2 && convex_outlines_meet(tie_outlines[boundary[0]], tie_outlines[boundary[1]]))) {
                std::vector<Vec> points;
                if (boundary.size() == 1) {
                    points = outline_witnesses(tie_outlines[boundary.front()].rings()[0], middle);
                } else if (boundary.size() == 2) {
                    const auto x = boundary[0], y = boundary[1];
                    points = union_witnesses(board.graphics[x].geom, board.graphics[y].geom, middle, tie_outlines[x], tie_outlines[y]);
                }
                if (!all_convex && !points.empty()) {
                    const double reach = length(points.front() - middle) + rules.max_error + 4;
                    const BBox near = segment_box(middle, middle, reach);
                    for (auto g : piece)
                        if (tie_outlines[g].empty() && near.overlaps(board.graphics[g].copper.box)) points.clear();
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
            const Footprint& f = board.footprints.at(g.footprint);
            const int group = f.net_tie_group(pad.number);
            if (group < 0) continue;
            for (int q = f.first_pad; q < f.first_pad + f.pad_count; ++q) {
                const Pad& other = board.pads[static_cast<std::size_t>(q)];
                if (other.net == net && f.net_tie_group(other.number) == group) return true;
            }
        }
        return false;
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

    // A via queries a graphic. A graphic queries a pad. Only two tracks or vias, or two
    // pads, use UUID order to select the query item.
    bool queries_first(const Shape& a, const Shape& b) const {
        if (a.src != b.src) {
            if (a.src == ItemKind::Pad) return false;
            if (b.src == ItemKind::Pad) return true;
            if (a.src == ItemKind::Graphic) return false;
            if (b.src == ItemKind::Graphic) return true;
        }
        return kiid(uuid_of(a)) < kiid(uuid_of(b));
    }

    // On a layer without a pad, testSingleLayerItemAgainstItem uses the bore for the
    // query item and the original hole for the item that it finds.
    bool found_as_hole(const Shape& s, const Shape& other) const {
        if (!s.bored || !s.bare_hole || other.src == ItemKind::Pad || other.kind == SKind::Edge) return false;
        return queries_first(other, s);
    }

    // The box of a via, pad or rounded rectangle graphic as KiCad has it (GetBoundingBox):
    // vias and pads know nothing of their bores, and a rounded rectangle uses its rectangle
    // corners inflated by half its stroke width before CalcArcCenter shifts corner arcs.
    BBox via_box(const Via& v) const { return segment_box(v.at, v.at, std::ceil(v.widest() / 2)); }
    static BBox round_rect_graphic_box(const GraphicGeom& g) {
        return segment_box(g.pts[0], g.pts[1], half_of(std::max(0.0, g.width)));
    }
    bool is_round_rect_graphic(const Shape& s) const {
        if (s.src != ItemKind::Graphic) return false;
        const GraphicGeom& g = board.graphic_item(static_cast<std::size_t>(s.src_index)).geom;
        return g.shape == GraphicShape::Rect && g.corner_radius > 0 && g.pts.size() >= 2;
    }
    BBox kicad_box(const Shape& s) const {
        const std::size_t i = static_cast<std::size_t>(s.src_index);
        if (s.src == ItemKind::Via) return via_box(board.vias[i]);
        if (s.src == ItemKind::Pad) return pad_box(board.pads[i]);
        if (is_round_rect_graphic(s)) return round_rect_graphic_box(board.graphic_item(i).geom);
        return core_box(s, 0);
    }

    // Does KiCad look at this pair at all? It searches from one item's box, grown by the largest
    // clearance, for the other's shape, grown as much: a bore much wider than its pad, or a
    // rounded rectangle whose corner arc shifted outside its rectangle box, can be within the
    // clearance and out of that reach.
    bool kicad_looks(const Shape& a, const Shape& b) const {
        if (!a.bored && !b.bored && !is_round_rect_graphic(a) && !is_round_rect_graphic(b)) return true;
        auto reaches = [&](const Shape& from, const Shape& to, double margin) {
            BBox f = kicad_box(from), t = core_box(to, margin);
            if (to.src != ItemKind::Edge) grow(t, kicad_box(to));
            f = {f.minx - margin, f.miny - margin, f.maxx + margin, f.maxy + margin};
            return f.overlaps(t);
        };
        if (b.kind == SKind::Edge) return reaches(a, b, edge_look_margin);
        const bool pa = a.src == ItemKind::Pad, pb = b.src == ItemKind::Pad;
        if (pa == pb) return queries_first(a, b) ? reaches(a, b, look_margin) : reaches(b, a, look_margin);
        const Shape& pad = pa ? a : b;
        const Shape& other = pa ? b : a;
        return reaches(other, pad, look_margin) || (other.kind == SKind::Hole && reaches(pad, other, look_margin));
    }

    // PAD::HasCopperRemoved: does KiCad count all of the pad as gone on this layer? Nothing: it
    // depends on the polygon KiCad draws round a pad that isn't round.
    std::optional<bool> pad_removed(const Pad& p, int layer) const {
        if (!p.bores.on(layer)) return false;
        const std::int64_t bore = p.bores.cut[static_cast<std::size_t>(layer)];
        // The integer outer polygon decides an exact tie for circles, rectangles
        // and trapezoids. Bound the reach only for the other pad shapes.
        if (auto diameter = pad_bounding_diameter(p, rules.max_error)) return static_cast<double>(bore) >= *diameter;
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
        if (!e.pad) return length(p - board.vias[i].at) <= std::floor(board.vias[i].widest() / 2);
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
            case ItemKind::Text: return board.text_item(i).uuid;
            case ItemKind::Graphic: return board.graphic_item(i).uuid;
            case ItemKind::MaskGraphic: return board.mask_graphics[i].uuid;
            case ItemKind::Disabled:
            case ItemKind::Outline:
            case ItemKind::EdgeText:
            case ItemKind::Board:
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
    bool collides(double gap, double lim, const Shape& a, const Shape& b, std::optional<double>* actual = nullptr) const {
        if (a.curved || b.curved || a.poly || b.poly) {
            std::optional<kicad_int::Hit> hit;
            const Shape& poly = a.poly ? a : b;
            if (poly.poly && poly.src == ItemKind::Graphic)
                hit = kicad_int::graphic_chain_hit(board.graphic_item(static_cast<std::size_t>(poly.src_index)).geom,
                                                   poly, a.poly ? b : a, lim, true);
            if (!hit) hit = kicad_int::collision(a, b, gap, lim);
            if (hit) {
                if (actual) *actual = static_cast<double>(hit->actual);
                return hit->hit;
            }
        }
        // At a tie within a nanometre, KiCad's integer arithmetic decides (kicad_int.hpp).
        if (const auto d = tie(a, b, gap, lim)) return kicad_int::collides(*d, std::llround(lim), kicad_half(a.r), kicad_half(b.r));
        if (std::abs(gap) <= kTouch) return lim > 0 || touching_collides(a, b);
        return gap < lim;
    }
    // Include the segments KiCad uses for polygon and Bezier edges.
    static std::optional<std::int64_t> tie(const Shape& a, const Shape& b, double gap, double at) {
        auto ours = [](const Shape& s) {
            return s.kind == SKind::Copper || s.kind == SKind::ViaHoleProbe || s.kind == SKind::Hole || s.src == ItemKind::Edge;
        };
        if (!ours(a) || !ours(b)) return std::nullopt;
        return kicad_tie(a, b, gap, at);
    }
    // KiCad's actual distance is 0: a short where the nets differ.
    static bool shorts(double gap, const Shape& a, const Shape& b) {
        if (const auto d = tie(a, b, gap, 0)) return kicad_int::touching(*d, kicad_half(a.r), kicad_half(b.r));
        return gap < kShortGap;
    }
    // KiCad 10.0.9 Collide(SHAPE_RECT, SHAPE_CIRCLE) (shape_collisions.cpp): when a circle's
    // centre lies inside an axis-aligned SHAPE_RECT (m_radius == 0), Collide returns true with
    // actual = max(0, dist_to_nearest_side - r_circle) instead of 0. When actual > 0, KiCad
    // reports clearance instead of shorting_items, even if actual exceeds the required
    // clearance. For an axis-aligned round-rect pad, KiCad's SHAPE_COMPOUND also holds four
    // border SHAPE_SEGMENTs of half-width r: if the circle overlaps a border segment (or touches
    // it with lim > 0), actual is 0 (shorting_items); else actual is the smaller of the inner-rect
    // distance and any colliding border segment's distance.
    static std::optional<double> kicad_rect_circle_actual(const Shape& a, const Shape& b, double lim) {
        const Shape* rect = nullptr;
        const Shape* circ = nullptr;
        if (a.rect && b.circle) {
            rect = &a;
            circ = &b;
        } else if (b.rect && a.circle) {
            rect = &b;
            circ = &a;
        } else {
            return std::nullopt;
        }
        if (!rect->poly) return std::nullopt;
        const BBox& box = rect->poly->box();
        const std::int64_t cx = std::llround(circ->a.x), cy = std::llround(circ->a.y);
        const std::int64_t x0 = std::llround(box.minx), x1 = std::llround(box.maxx);
        const std::int64_t y0 = std::llround(box.miny), y1 = std::llround(box.maxy);
        if (cx < x0 || cx > x1 || cy < y0 || cy > y1) return std::nullopt;
        const std::int64_t d_edge = std::min({cx - x0, x1 - cx, cy - y0, y1 - cy});
        const std::int64_t r_circ = kicad_half(circ->r);
        const std::int64_t r_pad = kicad_half(rect->r);
        if (r_pad > 0) {
            if (d_edge < r_pad + r_circ || (d_edge == r_pad + r_circ && lim > 0)) return 0.0;
            const std::int64_t seg_actual = d_edge - r_pad - r_circ;
            if (static_cast<double>(seg_actual) < lim) return static_cast<double>(seg_actual);
        }
        return static_cast<double>(std::max<std::int64_t>(0, d_edge - r_circ));
    }
    // Connected, as KiCad's connectivity decides it: Collide with no clearance, so overlapping,
    // not merely touching.
    static bool overlapping(double gap, const Shape& a, const Shape& b) {
        if (a.curved || b.curved || a.poly || b.poly)
            if (auto hit = kicad_int::collision(a, b, gap, 0)) return hit->hit;
        if (const auto d = tie(a, b, gap, 0)) return kicad_int::collides(*d, 0, kicad_half(a.r), kicad_half(b.r));
        return gap < 0;
    }

    // Pads of one footprint with the same number are one logical pad (PAD::SameLogicalPadAs).
    static bool same_logical_pad(const Pad& x, const Pad& y) {
        return x.footprint == y.footprint && !x.number.empty() && x.number == y.number;
    }

    std::string_view shape_uuid(const Shape& s) const {
        const std::size_t i = static_cast<std::size_t>(s.src_index);
        switch (s.src) {
            case ItemKind::Track: return board.tracks[i].uuid;
            case ItemKind::Via: return board.vias[i].uuid;
            case ItemKind::Pad: return board.pads[i].uuid;
            default: return {};
        }
    }

    bool is_in_net_tie(const Shape& s) const {
        int parent = -1;
        if (const Pad* cp = pad_of(s)) parent = cp->footprint;
        else if (s.src == ItemKind::Graphic) parent = board.graphics[static_cast<std::size_t>(s.src_index)].footprint;
        const auto* fp = board.footprint_at(parent);
        return fp && fp->is_net_tie();
    }

    // KiCad's aLocation from shape_collisions.cpp for IsNetTieExclusion.
    Vec kicad_collision_pos(const Shape& a, const Shape& b, const Closest& c, double lim) const {
        enum class KKind { Circle, Rect, Poly, Arc, Seg };
        auto kind_of = [&](const Shape& s, const Shape& o) -> KKind {
            // PAD_SHAPE::ROUNDRECT builds inner SHAPE_RECT/SHAPE_SIMPLE + 4 SHAPE_SEGMENT strokes
            // of width 2*r (pad.cpp:1138). When the other shape misses the inner body, a stroke wins.
            // Against a SHAPE_ARC, SHAPE_ARC::NearestPoints(SHAPE_RECT) recomputes distSq after
            // shifting ptA by arc.r, so any non-zero overshoot gives actual > 0 and the stroke
            // segments (with actual == 0) win instead (shape_arc.cpp:648).
            const bool arc_overshoot =
                o.curved && !o.arc.line && s.rect && c.dist > 0 && std::round(std::abs(c.dist - o.r)) > 0;
            if (s.poly && s.r > 0 && (c.dist > o.r || arc_overshoot)) return KKind::Seg;
            if (s.circle) return KKind::Circle;
            if (s.curved && !s.arc.line) return KKind::Arc;
            if (s.rect) return KKind::Rect;
            if (s.poly) return KKind::Poly;
            return KKind::Seg;
        };
        auto pt_of = [&](const Shape& s) { return &s == &a ? c.pa : c.pb; };
        auto in_box = [](const BBox& box, Vec p) {
            return p.x >= box.minx && p.x <= box.maxx && p.y >= box.miny && p.y <= box.maxy;
        };
        KKind ka = kind_of(a, b), kb = kind_of(b, a);
        const Shape* x = &a;
        const Shape* y = &b;
        // Handle Arc vs anything first.
        if (ka == KKind::Arc || kb == KKind::Arc) {
            if (kb == KKind::Arc && ka != KKind::Arc) {
                std::swap(x, y);
                std::swap(ka, kb);
            }
            const bool ring = x->arc.s.x == x->arc.e.x && x->arc.s.y == x->arc.e.y;
            if (kb == KKind::Arc) return (c.pa + c.pb) * 0.5;
            if (ring && kb != KKind::Circle && kb != KKind::Rect) return pt_of(*y);
            if (!ring && x->mid && kicad_effective_line(x->a, *x->mid, x->b)) {
                ka = KKind::Seg;  // Collide(SHAPE_ARC, ...) delegates effective lines to SHAPE_SEGMENT
            } else if (kb == KKind::Circle) {
                if (x->mid) {
                    const kicad_arc::ArcShape as(x->a, *x->mid, x->b, 2 * x->r);
                    if (!as.large()) return as.circle_collision_point(y->a, y->r);
                }
                return (c.pa + c.pb) * 0.5;
            } else if (kb == KKind::Rect) {
                if (x->mid) {
                    const kicad_arc::ArcShape as(x->a, *x->mid, x->b, 2 * x->r);
                    if (!as.large()) return as.rect_collision_point(y->poly->box());
                }
                return (c.pa + c.pb) * 0.5;
            } else {
                if (auto point = kicad_int::arc_pad_position(*x, *y, lim))
                    return {static_cast<double>(point->x), static_cast<double>(point->y)};
                return (c.pa + c.pb) * 0.5;
            }
        }
        // Circle vs non-Arc: SHAPE_CIRCLE::Collide puts aLocation on the other shape.
        if (ka == KKind::Circle || kb == KKind::Circle) {
            if (ka == kb) return (c.pa + c.pb) * 0.5;
            return ka == KKind::Circle ? pt_of(*y) : pt_of(*x);
        }
        // Unrounded SHAPE_RECT vs Seg or Poly.
        if ((ka == KKind::Rect) != (kb == KKind::Rect)) {
            if (kb == KKind::Rect) {
                std::swap(x, y);
                std::swap(ka, kb);
            }
            const BBox& box = x->poly->box();
            if (kb == KKind::Seg) {
                if (!y->poly && in_box(box, y->a)) return y->a;
                if (!y->poly && in_box(box, y->b)) return y->b;
                return pt_of(*x);
            }
            // SHAPE_RECT vs SHAPE_LINE_CHAIN_BASE (shape_collisions.cpp:430)
            const Vec centre{std::trunc((box.minx + box.maxx) / 2), std::trunc((box.miny + box.maxy) / 2)};
            if (y->poly->contains(centre)) return centre;
            return pt_of(*x);
        }
        // SHAPE_LINE_CHAIN_BASE vs SHAPE_SEGMENT (shape_line_chain.cpp:768).
        if ((ka == KKind::Poly && kb == KKind::Seg) || (kb == KKind::Poly && ka == KKind::Seg)) {
            if (kb == KKind::Poly) {
                std::swap(x, y);
                std::swap(ka, kb);
            }
            if (!y->poly && x->poly->contains(y->a)) return y->a;
            return pt_of(*x);
        }
        // Symmetric pairs: Poly/Poly, Rect/Rect (delegates to Outline/Outline), Seg/Seg.
        // KiCad orders items by KIID and places aLocation on the first operand.
        const Shape* first = kiid(uuid_of(*x)) < kiid(uuid_of(*y)) ? x : y;
        const Shape* second = first == x ? y : x;
        if (ka != KKind::Seg) {
            if (!first->poly->rings().empty() && !first->poly->rings()[0].empty() &&
                second->poly->contains(first->poly->rings()[0][0]))
                return first->poly->rings()[0][0];
            if (!second->poly->rings().empty() && !second->poly->rings()[0].empty() &&
                first->poly->contains(second->poly->rings()[0][0]))
                return second->poly->rings()[0][0];
        }
        return pt_of(*first);
    }

    // KiCad's DRC_ENGINE::IsNetTieExclusion: a collision at `pos` with an item of a net-tie
    // footprint is allowed where a tie pad of `net` covers it.
    bool net_tie_exempt(int net, std::uint64_t layers, Vec pos, const Shape& colliding) const {
        int parent = -1;
        if (const Pad* cp = pad_of(colliding)) parent = cp->footprint;
        else if (colliding.src == ItemKind::Graphic) parent = board.graphics[static_cast<std::size_t>(colliding.src_index)].footprint;
        else if (colliding.src == ItemKind::Text) parent = board.texts[static_cast<std::size_t>(colliding.src_index)].footprint;
        const auto* fp = board.footprint_at(parent);
        if (!fp || !fp->is_net_tie()) return false;
        const Footprint& f = *fp;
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

    // KiCad's collideShapes + IsNetTieExclusion for a whole graphic-involved item pair on a
    // net-tie footprint: expands compound shapes (including round-rect pads) in KiCad's order,
    // selects the winning subshape collision point (stopping at the first actual == 0), and tests
    // IsNetTieExclusion in both directions.
    bool kicad_net_tie_exempt_pair(const Shape& a, const Shape& b, std::uint64_t common, double clearance) const {
        if (!is_in_net_tie(a) && !is_in_net_tie(b)) return false;

        const bool flip = kiid(uuid_of(a)) > kiid(uuid_of(b));
        const Shape& first = flip ? b : a;
        const Shape& second = flip ? a : b;

        auto expand = [&](const Shape& s, int layer, std::vector<CoreShape>& out) {
            out.clear();
            item_subshapes(s, layer, [&](const CoreShape& part) { out.push_back(part); });
        };

        auto single_hit = [&](const CoreShape& ea, const CoreShape& eb, double& actual_out, Vec& pos_out) -> bool {
            Shape sa = first;
            Shape sb = second;
            static_cast<CoreShape&>(sa) = ea;
            static_cast<CoreShape&>(sb) = eb;
            Closest c;
            double gap = 0;
            if (const auto ring = kicad_ring_gap(sa, sb, clearance)) {
                c = ring->c;
                gap = ring->gap;
            } else {
                c = closest(sa, sb);
                gap = c.dist - sa.r - sb.r;
            }
            std::optional<double> int_actual;
            if (!collides(gap, clearance, sa, sb, &int_actual)) return false;
            const auto rc = kicad_rect_circle_actual(sa, sb, clearance);
            actual_out = rc ? *rc : int_actual ? *int_actual : std::max(0.0, gap);

            const bool arc_a = ea.curved && !ea.arc.line;
            const bool arc_b = eb.curved && !eb.arc.line;
            if (arc_a || arc_b) {
                const CoreShape& arc = arc_a ? ea : eb;
                const CoreShape& other = arc_a ? eb : ea;
                const Vec p_arc = arc_a ? c.pa : c.pb;
                const Vec p_oth = arc_a ? c.pb : c.pa;
                if (other.circle) {
                    if (c.dist <= other.r) {
                        pos_out = p_arc;
                    } else {
                        const Vec u = (p_oth - p_arc) * (1.0 / c.dist);
                        const Vec pt_b = p_oth - u * other.r;
                        const Vec pt_a = p_arc + u * arc.r;
                        pos_out = (pt_a + pt_b) * 0.5;
                    }
                } else if (other.rect) {
                    if (auto pt = kicad_int::arc_pad_position(arc, other, clearance)) {
                        pos_out = {static_cast<double>(pt->x), static_cast<double>(pt->y)};
                    } else if (c.dist == 0) {
                        pos_out = p_arc;
                    } else {
                        // SHAPE_ARC::NearestPoints(SEG) swaps aPtA/aPtB when the segment interior
                        // nearest the arc centre wins (shape_arc.cpp:620), shifting aPtA away from
                        // the rect before Collide averages (aPtA + aPtB) / 2.
                        const BBox& bx = other.poly->box();
                        const bool edge_int = (p_oth.x > bx.minx && p_oth.x < bx.maxx) || (p_oth.y > bx.miny && p_oth.y < bx.maxy);
                        const bool arc_int = length(p_arc - arc.arc.s) > 1 && length(p_arc - arc.arc.e) > 1;
                        const Vec u = (p_oth - p_arc) * (1.0 / c.dist);
                        pos_out = edge_int && arc_int ? ((p_oth - u * arc.r) + p_arc) * 0.5 : ((p_arc + u * arc.r) + p_oth) * 0.5;
                    }
                } else if (!other.curved) {
                    const bool ring_mode =
                        (arc.arc.s.x == arc.arc.e.x && arc.arc.s.y == arc.arc.e.y) ||
                        (kicad_ring_sweep(arc.arc) && length(arc.arc.s - arc.arc.e) < clearance + other.r);
                    if (ring_mode) {
                        pos_out = (other.poly && other.poly->contains(arc.arc.c)) ? arc.arc.c : p_oth;
                    } else if (auto pt = kicad_int::arc_pad_position(arc, other, clearance)) {
                        pos_out = {static_cast<double>(pt->x), static_cast<double>(pt->y)};
                    } else {
                        pos_out = p_arc;
                    }
                } else {
                    pos_out = (c.pa + c.pb) * 0.5;
                }
                return true;
            }

            auto rect_pos = [](const CoreShape& r, const CoreShape& o, Vec pr) {
                if (!o.poly) return r.poly->contains(o.a) ? o.a : r.poly->contains(o.b) ? o.b : pr;
                const BBox& bx = r.poly->box();
                const Vec centre{(bx.minx + bx.maxx) * 0.5, (bx.miny + bx.maxy) * 0.5};
                return o.poly->contains(centre) ? centre : pr;
            };
            auto poly_seg_pos = [](const CoreShape& poly, const CoreShape& seg, Vec pp) {
                return poly.poly->contains(seg.a) ? seg.a : pp;
            };
            if (ea.circle && eb.circle) {
                pos_out = (ea.a + eb.a) * 0.5;
            } else if (ea.circle || eb.circle) {
                const CoreShape& cir = ea.circle ? ea : eb;
                const CoreShape& oth = ea.circle ? eb : ea;
                pos_out = (oth.poly && !oth.rect && oth.poly->contains(cir.a)) ? cir.a : (ea.circle ? c.pb : c.pa);
            } else if (ea.rect || eb.rect) {
                pos_out = ea.rect ? rect_pos(ea, eb, c.pa) : rect_pos(eb, ea, c.pb);
            } else if (static_cast<bool>(ea.poly) != static_cast<bool>(eb.poly)) {
                pos_out = ea.poly ? poly_seg_pos(ea, eb, c.pa) : poly_seg_pos(eb, ea, c.pb);
            } else if (ea.poly) {
                if (!ea.poly->rings().empty() && !ea.poly->rings()[0].empty() && eb.poly->contains(ea.poly->rings()[0][0]))
                    pos_out = ea.poly->rings()[0][0];
                else if (!eb.poly->rings().empty() && !eb.poly->rings()[0].empty() && ea.poly->contains(eb.poly->rings()[0][0]))
                    pos_out = eb.poly->rings()[0][0];
                else
                    pos_out = c.pa;
            } else {
                pos_out = c.pa;
            }
            return true;
        };

        std::vector<CoreShape> sub_a, sub_b;
        for (std::uint64_t m = common; m; m &= m - 1) {
            const int l = std::countr_zero(m);
            expand(first, l, sub_a);
            expand(second, l, sub_b);
            double best_actual = kNoLimit;
            Vec best_pos{};
            bool hit = false;
            for (const CoreShape& ea : sub_a) {
                for (const CoreShape& eb : sub_b) {
                    double act = 0;
                    Vec pos{};
                    if (single_hit(ea, eb, act, pos)) {
                        hit = true;
                        if (act < best_actual) {
                            best_actual = act;
                            best_pos = pos;
                        }
                        if (best_actual == 0) break;
                    }
                }
                if (hit && best_actual == 0) break;
            }
            if (!hit) continue;
            const std::uint64_t lbit = layer_bit(l);
            if (((first.net || !first.unconnected) && net_tie_exempt(first.net, lbit, best_pos, second)) ||
                ((second.net || !second.unconnected) && net_tie_exempt(second.net, lbit, best_pos, first)))
                return true;
        }
        return false;
    }

    // Visit every copper core of item `s` on layer `layer` (as stored in KiCad's
    // m_CopperItemRTreeCache).
    template <class F>
    void item_copper_cores(const Shape& s, int layer, F&& f) const {
        if (s.src == ItemKind::Graphic) {
            const PadCopper& c = board.graphics[static_cast<std::size_t>(s.src_index)].copper;
            for (const auto& part : c.parts) f(core_of(c, part));
        } else if (s.src == ItemKind::Pad) {
            pad_cores(s.src_index, layer, f);
        } else if (s.src == ItemKind::Via) {
            const Via& v = board.vias[static_cast<std::size_t>(s.src_index)];
            if (v.bores.on(layer)) {
                f(bore_core(v));
                return;
            }
            CoreShape c;
            c.a = c.b = v.at;
            const bool flashed = (flash.via[static_cast<std::size_t>(s.src_index)] & layer_bit(layer)) != 0;
            c.r = (flashed ? v.size_on(layer) : v.drill) / 2;
            c.circle = true;
            f(c);
        } else {
            f(s);
        }
    }

    // KiCad stores the inner polygon and each rounded stroke separately.
    template <class F>
    void item_subshapes(const Shape& s, int layer, F&& visit) const {
        item_copper_cores(s, layer, [&](CoreShape core) {
            if (!core.poly || core.r == 0) {
                visit(core);
                return;
            }
            CoreShape stroke;
            stroke.r = core.r;
            core.r = 0;
            visit(core);
            for (std::size_t i = 0; i < core.poly->edge_count(); ++i) {
                stroke.a = core.poly->edge_a(i);
                stroke.b = core.poly->edge_b(i);
                visit(stroke);
            }
        });
    }

    // DRC_RTREE::Insert also indexes a pad's drill, even on a flashed layer.
    template <class F>
    void tree_shapes(const Shape& s, int layer, F&& visit) const {
        item_subshapes(s, layer, visit);
        if (const Pad* pad = pad_of(s); pad && pad->has_hole()) {
            const HoleShape h = effective_pad_hole(*pad);
            CoreShape drill;
            drill.a = h.a;
            drill.b = h.b;
            drill.r = h.radius;
            visit(drill);
        }
    }

    // Whether KiCad's DRC_RTREE::QueryColliding drops the pair (a, b) on every layer in `common`
    // because SHAPE_ARC::Collide(SEG, m_DRCMaxClearance) rejects the ring sub-shape and no other
    // sub-shape pair of the two items collides at drc_max_clearance.
    bool rtree_rejects_pair(const Shape& a, const Shape& b, std::uint64_t common) const {
        if (!kicad_ring_rtree_misses(a, b, drc_max_clearance)) return false;
        auto pair_hits = [&](const CoreShape& x, const CoreShape& y) {
            if (kicad_ring_rtree_misses(x, y, drc_max_clearance)) return false;
            if (const auto rg = kicad_ring_gap(x, y, drc_max_clearance)) return rg->gap < drc_max_clearance;
            return closest_cores(x, y, x.r + y.r + drc_max_clearance + 1).dist - x.r - y.r < drc_max_clearance;
        };
        for (std::uint64_t m = common; m; m &= m - 1) {
            const int l = std::countr_zero(m);
            bool hit = false;
            tree_shapes(a, l, [&](const CoreShape& x) {
                if (hit) return;
                tree_shapes(b, l, [&](const CoreShape& y) {
                    if (!hit && pair_hits(x, y)) hit = true;
                });
            });
            if (hit) return false;
        }
        return true;
    }

    // Same DRC_RTREE::QueryColliding rejection for DRC_TEST_PROVIDER_EDGE_CLEARANCE,
    // which queries m_edgesTree at m_largestEdgeClearance (edge_look_margin).
    bool edge_rtree_rejects(const Shape& a, const Shape& b) const {
        if (!kicad_ring_rtree_misses(a, b, edge_look_margin)) return false;
        auto pair_hits = [&](const CoreShape& x) {
            if (kicad_ring_rtree_misses(x, b, edge_look_margin)) return false;
            if (const auto rg = kicad_ring_gap(x, b, edge_look_margin)) return rg->gap < edge_look_margin;
            return closest_cores(x, b, x.r + b.r + edge_look_margin + 1).dist - x.r - b.r < edge_look_margin;
        };
        if (a.src == ItemKind::Graphic) {
            bool hit = false;
            item_copper_cores(a, 0, [&](const CoreShape& x) {
                if (!hit && pair_hits(x)) hit = true;
            });
            return !hit;
        }
        if (a.src != ItemKind::Pad) return true;
        for (std::uint64_t m = a.layers; m; m &= m - 1) {
            const int l = std::countr_zero(m);
            bool hit = false;
            item_copper_cores(a, l, [&](const CoreShape& x) {
                if (!hit && pair_hits(x)) hit = true;
            });
            if (hit) return false;
        }
        return true;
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
        // testTrackClearances uses the lower UUID for the R-tree query and
        // for the first operand of NearestPoints.
        auto segment = [](const Shape& s) { return s.src == ItemKind::Track && (!s.curved || s.arc.line); };
        const bool chords = (a->chord && a->src == ItemKind::Track && segment(*b)) ||
                            (b->chord && b->src == ItemKind::Track && segment(*a));
        if ((a->curved && b->curved && b->kind == SKind::Copper) || chords) {
            if (kiid(uuid_of(*b)) < kiid(uuid_of(*a))) std::swap(a, b);
        }
        if (a->gone || b->gone) return;
        std::optional<Shape> hole_a, hole_b;
        if (any_bored) {
            const bool ha = found_as_hole(*a, *b), hb = found_as_hole(*b, *a);
            if (ha) a = &hole_a.emplace(hole_of(*a));
            if (hb) b = &hole_b.emplace(hole_of(*b));
        }
        std::uint64_t common = a->layers & b->layers;
        const bool pad_holes = a->kind == SKind::Hole && b->kind == SKind::Hole && (a->src == ItemKind::Pad || b->src == ItemKind::Pad);
        // A pad's hole goes through every layer. The outline is tested whatever the layer is, for
        // copper on a disabled layer too.
        if (!common && !pad_holes && b->kind != SKind::Edge) return;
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
        std::optional<double> rc_actual;
        // The margins cover the most any rule can ask of the pair on any layer; what this
        // requirement asks can be much less, and then the boxes often answer.
        auto out_of_reach = [&] {
            if (chords) {
                const Track& query = board.tracks[static_cast<std::size_t>(a->src_index)];
                const Track& stored = board.tracks[static_cast<std::size_t>(b->src_index)];
                return !chord_track_box(query, true, drc_max_clearance).overlaps(chord_track_box(stored, false, drc_max_clearance));
            }
            // A projection onto a large arc's own chord may hit even when
            // the other segment is far away. Both tree boxes are inflated.
            if ((a->chord || b->chord) && b->kind != SKind::Edge) {
                const Shape& other_shape = a->chord ? *b : *a;
                if (!other_shape.curved && !other_shape.circle && !(other_shape.rect && other_shape.r == 0)) {
                    const Shape& arc = a->chord ? *a : *b;
                    const BBox query = core_box(arc, 2 * drc_max_clearance);
                    if (query.overlaps(core_box(other_shape, 0))) return false;
                    if (other_shape.kind == SKind::Hole && other_shape.src == ItemKind::Pad) {
                        // QueryColliding visits the item's drill too when its
                        // copper is in range (pad_chords P2).
                        for (std::uint64_t mask = common; mask; mask &= mask - 1) {
                            bool found = false;
                            item_subshapes(other_shape, std::countr_zero(mask), [&](const CoreShape& part) {
                                if (query.overlaps(core_box(part, 0))) found = true;
                            });
                            if (found) return false;
                        }
                    }
                    return true;
                }
            }
            return (!uniform_margins || a->chord || b->chord) &&
                   boxes_apart(a->box, b->box, a->margin + b->margin, std::max(req.value, 0.0) + 2 * kSlack);
        };
        std::optional<double> integer_actual;
        // `within`: the distance that the gap is then compared with (KiCad's way with rings needs it).
        auto measure = [&](double within) {
            const bool test_ring = b->kind != SKind::Edge || a->curved || b->stroked_edge();
            if (const auto ring = test_ring ? kicad_ring_gap(*a, *b, within) : std::nullopt) {
                c = ring->c;
                gap = ring->gap;
                return;
            }
            c = closest(*a, *b);
            gap = c.dist - a->r - b->r;
        };
        bool both_pads = pa && pb;
        if (a->kind == SKind::Copper && b->kind == SKind::Copper) {
            if (!parts.copper) return;
            if ((pa && pa->attr == PadAttr::NPTH && a->bare_hole) || (pb && pb->attr == PadAttr::NPTH && b->bare_hole)) return;
            const bool track_or_via = a->src == ItemKind::Track || b->src == ItemKind::Track ||
                                      a->src == ItemKind::Via || b->src == ItemKind::Via;
            if (lone) {
                if (other->unconnected || (lone->src == ItemKind::Graphic && tied(*lone, other->net))) return;
            } else if (a->net == b->net &&
                       (a->net != 0 || (!both_pads && !(graphics && !track_or_via && a->orphaned != b->orphaned)))) {
                return;
            }
            if (rtree_rejects_pair(*a, *b, common)) return;
            // KiCad runs testTrackClearances for copper or hole clearance. Inside
            // that test, crossings need either clearance or shorts to be enabled.
            if (!test_clearance && !test_shorts) return;
            if (!both_pads && !text_pad && !test_tracks) return;
            if (both_pads && pa->footprint == pb->footprint) {
                if (const auto* fp = board.footprint_at(pa->footprint)) {
                    const int g = fp->net_tie_group(pa->number);
                    if (g >= 0 && g == fp->net_tie_group(pb->number)) return;  // a net tie
                }
                if (same_logical_pad(*pa, *pb)) {
                    // One logical pad: its copper must be on one net (it is reported wherever
                    // KiCad looks: logical_reach; see logical_pads). KiCad tests a pair from
                    // the pad with the lower uuid: with no net there it reports nothing, but
                    // the other pad can have no net (kicad-cli 10.0.9; tools/parity_fuzz.py
                    // seed 9).
                    if (!test_shorts || pa->net == pb->net || (pa->uuid < pb->uuid ? pa : pb)->net == 0) return;
                    auto unconnected = [&](int n) {
                        return short_net_name(board.nets[static_cast<std::size_t>(n)]).rfind("unconnected-(", 0) == 0;
                    };
                    if (unconnected(pa->net) && unconnected(pb->net)) return;
                    measure(logical_reach);
                    if (gap >= logical_reach) return;
                    type = vt::kShorting;
                }
            }
            if (!type) {
                req = requirement(Constraint::Clearance, *a, b, common, cache, [&] { return pair_clearance(*a, *b); });
                if (req.skip || req.value <= 0) return;
                // KiCad tests straight track intersections before Collide, in UUID order
                // (drc_test_provider_copper_clearance.cpp), only after QueryColliding against
                // m_DRCMaxClearance (drc_rtree.h:320) finds the pair. A zero-length track inside
                // another track's bounding box intersects in SEG::intersects when it has the lower
                // UUID and lies within m_DRCMaxClearance.
                bool tracks_checked_int = false;
                bool measured = false;
                if (a->straight && b->straight &&
                    std::max(a->a.x, a->b.x) + 1 >= std::min(b->a.x, b->b.x) &&
                    std::max(b->a.x, b->b.x) + 1 >= std::min(a->a.x, a->b.x) &&
                    std::max(a->a.y, a->b.y) + 1 >= std::min(b->a.y, b->b.y) &&
                    std::max(b->a.y, b->b.y) + 1 >= std::min(a->a.y, a->b.y)) {
                    measure(limit(req.value));
                    measured = true;
                    if (collides(gap, drc_max_clearance, *a, *b)) {
                        const bool flip = shape_uuid(*a) > shape_uuid(*b);
                        const Shape& first = flip ? *b : *a;
                        const Shape& second = flip ? *a : *b;
                        constexpr double kReach = 1e9;
                        bool in_reach = true;
                        for (Vec v : {first.a, first.b, second.a, second.b})
                            if (!(std::abs(v.x) <= kReach && std::abs(v.y) <= kReach)) in_reach = false;
                        if (in_reach) {
                            tracks_checked_int = true;
                            auto ip = [](Vec v) { return kicad_int::P{std::llround(v.x), std::llround(v.y)}; };
                            if (const auto hit = kicad_int::intersection(ip(first.a), ip(first.b), ip(second.a), ip(second.b))) {
                                c.pa = c.pb = {static_cast<double>(hit->x), static_cast<double>(hit->y)};
                                gap = 0;
                                type = vt::kTracksCrossing;
                            }
                        }
                    }
                }
                if (!type) {
                    if (!measured) {
                        if (out_of_reach()) return;
                        measure(limit(req.value));
                    }
                    if (!collides(gap, limit(req.value), *a, *b, &integer_actual)) return;
                    // A free pad takes the net of the track or via overlapping it: only there is it
                    // exempt. Copper merely touching it (a gap of 0), or within a nanometre, is not
                    // connected in KiCad and is a short (kicad-cli, KiCad 10.0.8; pad_rules P15).
                    if (!graphics && overlapping(gap, *a, *b)) {
                        if (pa && !pb && flash.free_pad_net[static_cast<std::size_t>(a->src_index)] == b->net) return;
                        if (pb && !pa && flash.free_pad_net[static_cast<std::size_t>(b->src_index)] == a->net) return;
                    }
                    // KiCad tests IsNetTieExclusion with the collision point from SHAPE::Collide,
                    // in UUID order: both directions in testSingleLayerItemAgainstItem, and only
                    // the lower-UUID pad against the higher-UUID pad in testPadAgainstItem.
                    if (graphics) {
                        exempt = kicad_net_tie_exempt_pair(*a, *b, common, limit(req.value));
                    } else if (is_in_net_tie(*a) || is_in_net_tie(*b)) {
                        const Vec pos = kicad_collision_pos(*a, *b, c, limit(req.value));
                        const bool flip = shape_uuid(*a) > shape_uuid(*b);
                        const Shape* first = flip ? b : a;
                        const Shape* second = flip ? a : b;
                        // Connected items have a net even when its code is zero.
                        exempt = net_tie_exempt(first->net, common, pos, *second) ||
                                 (!both_pads && net_tie_exempt(second->net, common, pos, *first));
                    }
                    rc_actual = kicad_rect_circle_actual(*a, *b, limit(req.value));
                    if (a->straight && b->straight && !tracks_checked_int && c.dist < kEps) {
                        type = vt::kTracksCrossing;
                    } else if (!text_pad && test_shorts && (!both_pads || (a->net && b->net)) &&
                               (rc_actual ? *rc_actual == 0.0
                                          : integer_actual ? *integer_actual == 0.0
                                                           : shorts(gap, *a, *b) && kicad_arc_seg_shorts(*a, *b, limit(req.value)))) {
                        // The integer arc test already selected KiCad's last colliding candidate.
                        // For large arcs its chord projections can differ from the circle test.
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
                                          [&](double v) { return v > 0 && collides(gap, limit(v), *a, *b); }, &common);
                        if (rc_actual) rc_actual = kicad_rect_circle_actual(*a, *b, limit(req.value));
                    }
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
        } else if ((a->kind == SKind::Copper || (a->kind == SKind::ViaHoleProbe && b->src == ItemKind::Via)) && b->kind == SKind::Hole) {
            // Copper of one item against the hole of another.
            if (!parts.hole_clearance) return;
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
            const bool pad_test_only = pa && (both_pads || a->net == b->net || a->kind == SKind::ViaHoleProbe);
            if (pad_test_only && req.value <= 0) return;
            if (out_of_reach()) return;
            // KiCad's pad test also looks from a pad at a via's hole, and there the pad is its bore.
            if (pa && !pb && a->bored && a->bare_hole && req.value > 0) {
                measure(limit(req.value));
                if (!collides(gap, limit(req.value), *a, *b) && hole_a) static_cast<CoreShape&>(*hole_a) = bore_core(*pa);
            }
            measure(limit(req.value));
            if (!collides(gap, limit(req.value), *a, *b, &integer_actual)) return;
            if (rtree_rejects_pair(*a, *b, common)) return;
            if (!both_pads && b->net && net_tie_exempt(b->net, common, (b->a + b->b) * 0.5, *a)) return;
            type = vt::kHoleClearance;
            req = most_severe(Constraint::HoleClearance, type, *a, *b, common, req, cache, [&](double v) {
                return (v > 0 || !pad_test_only) && collides(gap, limit(v), *a, *b);
            }, &common);
        } else if ((a->kind == SKind::Copper && a->edge_test) || a->kind == SKind::Probe) {
            if (b->kind != SKind::Edge || !parts.edge) return;
            // KiCad evaluates edge clearance rules on no particular layer (UNDEFINED_LAYER), so
            // a rule's (layer ...) clause doesn't limit it (DRC_ENGINE::EvalRules).
            req = requirement(Constraint::EdgeClearance, *a, b, 0, cache, [&] { return rules.edge_clearance; });
            if (req.skip || out_of_reach()) return;
            if (edge_rtree_rejects(*a, *b)) return;
            measure(limit(req.value));
            if (!collides(gap, limit(req.value), *a, *b, &integer_actual)) return;
            // QueryColliding uses the largest edge rule before EvalRules.
            // At a positive search distance a full circle against a segment
            // switches to the disc test, which drops the stroke width.
            if (a->curved && !b->curved && edge_look_margin > 0 && kicad_ring_sweep(a->arc) &&
                length(a->arc.s - a->arc.e) < edge_look_margin + b->r) {
                // The query admits the entire item if any part reaches the edge,
                // including the anchor of a custom pad (graphic_chain_limits).
                bool found = false;
                item_copper_cores(*a, 0, [&](const CoreShape& core) {
                    if (found) return;
                    Shape part = *a;
                    static_cast<CoreShape&>(part) = core;
                    const double distance = closest(part, *b).dist - part.r - b->r;
                    found = collides(distance, edge_look_margin, part, *b);
                });
                if (!found) return;
            }
            // Tracks may run off the board inside the holes of castellated pads.
            if (a->src == ItemKind::Track)
                for (int ci : castellated) {
                    const Pad& cp = board.pads[static_cast<std::size_t>(ci)];
                    if (cp.has_hole() && closest_point_segment(c.pa, cp.hole.a, cp.hole.b).dist <= cp.hole.radius) return;
                }
            type = vt::kEdgeClearance;
            common = a->src == ItemKind::Track ? layer_bit(board.tracks[static_cast<std::size_t>(a->src_index)].layer) : a->layers;
        } else if (a->kind == SKind::Hole && b->kind == SKind::Hole) {
            // KiCad's hole to hole test: only when a hole to hole constraint above 0 exists;
            // drilled holes only (round pad holes; slots are milled later), and not two
            // laser-drilled microvias.
            if (!parts.holes || !hole_to_hole_tested) return;
            if ((pa && pa->drill.x != pa->drill.y) || (pb && pb->drill.x != pb->drill.y)) return;
            if (!pa && !pb && board.vias[static_cast<std::size_t>(a->src_index)].micro &&
                board.vias[static_cast<std::size_t>(b->src_index)].micro)
                return;
            measure(0);
            // KiCad tests co-location before it rounds the distance.
            const Vec delta = a->a - b->a;
            if (dot(delta, delta) < rules.epsilon * rules.epsilon) {
                type = vt::kHolesColocated;
            } else {
                req = requirement(Constraint::HoleToHole, *a, b, 0, cache, [&] { return rules.hole_to_hole; });
                if (req.skip || req.value <= 0) return;
                integer_actual = static_cast<double>(kicad_int::hole_gap(*a, *b));
                if (*integer_actual >= limit(req.value)) return;
                type = vt::kHoleToHole;
            }
        } else {
            return;  // hole-edge, edge-edge, and probes outside their specific test
        }
        Violation v;
        v.type = type;
        v.actual = rc_actual ? *rc_actual : integer_actual.value_or(std::max(0.0, gap));
        v.gap = gap;
        v.required = req.value;
        v.layer = std::popcount(common) == 1
                      ? lowest_layer(common)
                      : (b->kind == SKind::Edge && a->src == ItemKind::Track ? board.tracks[static_cast<std::size_t>(a->src_index)].layer : -1);
        v.layer_mask = common;
        v.pos = (c.pa + c.pb) * 0.5;
        ItemRef ra = ref_of(*a, first_edge), rb = ref_of(*b, first_edge);
        const bool swapped = ref_key(rb) < ref_key(ra);
        if (swapped) std::swap(ra, rb);
        v.items = {ra, rb};
        if (v.type == vt::kHoleClearance) v.hole_first = swapped;
        if (b->kind == SKind::Edge) v.outline = swapped ? 0 : 1;
        v.exempt = exempt;
        if ((a->sub_order || b->sub_order) && (is_in_net_tie(*a) || is_in_net_tie(*b))) {
            const bool a_first = kiid(uuid_of(*a)) < kiid(uuid_of(*b));
            v.tie_ord1 = a_first ? a->sub_order : b->sub_order;
            v.tie_ord2 = a_first ? b->sub_order : a->sub_order;
        }
        // KiCad 10.0.9 tests the clearance rule before it reports a short, but
        // only attaches that rule to clearance and track crossing findings.
        if (v.type != vt::kShorting) tag(v, req);
        const bool looks = kicad_looks(*a, *b);
        if (!a->bored && !b->bored && !looks) return;
        v.unreported = a->cut || b->cut || !looks;
        v.layers = common;
        out.push_back(std::move(v));
    }

    // KiCad looks for the other pads of a logical pad within the board's largest clearance
    // (BOARD::GetMaxClearanceValue). That is 1 mm or more: its barcode rule counts, on every
    // board, and so do the physical clearances of custom rules.
    double logical_reach = 0;
    double max_clearance_value() const {
        double m = std::max(1e6, largest);
        if (rules.custom && rules.custom->errors.empty())
            for (const auto& r : rules.custom->rules)
                if (r.not_applied.empty())
                    for (const auto& c : r.constraints)
                        if (c.min && (c.type == Constraint::PhysicalClearance || c.type == Constraint::PhysicalHoleClearance))
                            m = std::max(m, *c.min);
        return m;
    }

    // Tests the copper of each logical pad with more than one net. The shapes' boxes in the grid
    // are grown by the rules' distances only, so it does not give all of these pairs; a pair that
    // it does give has the same finding, and only one stays.
    void logical_pads(std::vector<Violation>& out, ResolveCache& cache) const {
        std::map<std::pair<int, std::string_view>, std::pair<int, bool>> nets;  // logical pad -> a net, more than one
        bool any = false;
        for (const Pad& p : board.pads) {
            if (p.number.empty()) continue;
            const auto [it, first] = nets.try_emplace({p.footprint, p.number}, p.net, false);
            if (!first && it->second.first != p.net) it->second.second = any = true;
        }
        if (!any || !test_shorts) return;
        std::map<std::pair<int, std::string_view>, std::vector<const Shape*>> groups;
        for (const Shape& s : shapes) {
            const Pad* p = s.kind == SKind::Copper ? pad_of(s) : nullptr;
            if (!p || p->number.empty()) continue;
            const std::pair<int, std::string_view> key{p->footprint, p->number};
            if (nets.at(key).second) groups[key].push_back(&s);
        }
        for (auto& [key, group] : groups) {
            std::sort(group.begin(), group.end(), [](const Shape* x, const Shape* y) {
                return std::pair{x->box.minx + x->margin, x} < std::pair{y->box.minx + y->margin, y};
            });
            for (std::size_t i = 0; i < group.size(); ++i) {
                const double limit = group[i]->box.maxx - group[i]->margin + logical_reach + kSlack;
                for (std::size_t j = i + 1; j < group.size() && group[j]->box.minx + group[j]->margin <= limit; ++j)
                    test(*std::min(group[i], group[j]), *std::max(group[i], group[j]), out, cache);
            }
        }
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

    static BBox pad_box(const Pad& x) {
        BBox b = x.has_hole() ? segment_box(x.hole.a, x.hole.b, x.hole.radius) : x.copper[0].box;
        for (const auto& c : x.copper) {
            b.minx = std::min(b.minx, c.box.minx);
            b.miny = std::min(b.miny, c.box.miny);
            b.maxx = std::max(b.maxx, c.box.maxx);
            b.maxy = std::max(b.maxy, c.box.maxy);
        }
        return b;
    }

    // Return false if a pad's annular width could not be checked on a layer.
    bool pad_checks(std::size_t i, std::vector<Violation>& out, ResolveCache& cache, std::size_t& unchecked_rings) const {
        const Pad& p = board.pads[i];
        if (!p.has_hole()) return true;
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
        if (parts.pad_holes) {
            Requirement q;
            if (auto lim = limits(Constraint::HoleSize, pad_key[i], -1, cache, q)) {
                const double minor = std::min(p.drill.x, p.drill.y), major = std::max(p.drill.x, p.drill.y);
                if (lim->first && *lim->first > 0 && minor < *lim->first) report(vt::kDrill, minor, *lim->first, -1, q);
                else if (lim->second && major > *lim->second) report(vt::kDrill, major, *lim->second, -1, q);
            }
        }
        if (!parts.annular || p.attr != PadAttr::PTH || rules.severity(vt::kAnnular) == "ignore") return true;
        bool complete = true;
        // Annular ring, on each distinct copper shape of the pad.
        std::vector<const Pad*> same;
        if (const auto* fp = board.footprint_at(p.footprint)) {
            for (int k = fp->first_pad; k < fp->first_pad + fp->pad_count; ++k)
                if (static_cast<std::size_t>(k) != i && board.pads[static_cast<std::size_t>(k)].number == p.number)
                    same.push_back(&board.pads[static_cast<std::size_t>(k)]);
        }
        const BBox mine = pad_box(p);
        // The layers KiCad looks at (ForEachUniqueLayer): a padstack's layer that this board
        // doesn't have is one of them.
        for (std::size_t k = 0; k < std::max<std::size_t>(1, p.checked_shapes.size()); ++k) {
            const int layer = p.checked_shapes.empty() ? 0 : p.checked_layers[k];
            const std::size_t variant = p.checked_shapes.empty() ? 0 : p.checked_shapes[k];
            Requirement q;
            auto lim = limits(Constraint::AnnularWidth, pad_key[i], layer, cache, q);
            if (!lim) continue;
            const bool has_min = lim->first && *lim->first > 0, has_max = lim->second.has_value();
            const double mn = has_min ? *lim->first : 0, mx = has_max ? *lim->second : 0;
            if (!has_min && !has_max) continue;
            const PadCopper& c = p.copper[variant];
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
            // For a normal padstack KiCad checks overlap on F.Cu (layer 0).
            bool overlaps = false, covers = false, cuts = false;
            for (const Pad* o : same) {
                const BBox ob = pad_box(*o);
                if (!o->on_layer(layer)) continue;
                if (!ob.overlaps(mine)) continue;
                overlaps = true;
                if (ob.minx <= mine.minx && ob.miny <= mine.miny && ob.maxx >= mine.maxx && ob.maxy >= mine.maxy) covers = true;
                if (o->has_hole() && segment_box(o->hole.a, o->hole.b, o->hole.radius).overlaps(mine)) cuts = true;
            }
            // KiCad returns from the measurement here. It still tests the width.
            const bool keep_width = handled && !cuts && !covers && has_min && !has_max &&
                                    (c.kind == PadShapeKind::Circle || width >= mn);
            if (!handled || (overlaps && !keep_width)) {
                // KiCad's implicit board minimum is present even when it is zero.
                // A maximum alone still needs the width, also for same-number pads.
                // The slow path includes every pad with this number, even
                // one on another layer or outside this pad's bounding box.
                if (same.empty()) {
                    const auto ring = pad_annulus(p, p.geoms[variant], rules.max_error);
                    if (!ring) {
                        complete = false;
                        continue;
                    }
                    width = *ring;
                } else if (const auto ring = combined_pad_annulus(p, layer, same, rules.max_error)) {
                    width = *ring;
                } else {
                    ++unchecked_rings;
                    continue;
                }
            }
            if (has_min && width < mn) report(vt::kAnnular, width, mn, -1, q);
            else if (has_max && width > mx) report(vt::kAnnular, width, mx, -1, q);
        }
        return complete;
    }

    // ---- areas: rule areas (keepouts), courtyards and the custom-rule area functions ----

    // A courtyard is shrunk by KiCad's 5 um polygon error before it is tested.
    static constexpr double kCourtyardError = kCourtyardShrink;
    // Zone fills are made against KiCad's own polygons of a keepout's arcs: a fill vertex a few
    // um inside the outline as HyperDRC draws it isn't copper in the keepout.
    static constexpr double kFillSlack = 10000;

    AreaTable areas;
    // A pour whose outline hit an area before the implicit keepout asked
    // about the fill. Keep the concrete area, not the selector that found it.
    std::set<std::tuple<std::size_t, std::size_t, int>> zone_overlaps;

    std::vector<std::vector<int>> call_targets;   // per area call: zone or footprint indices
    std::vector<std::vector<std::uint32_t>> via_shapes, pad_shapes, graphic_shapes, text_shapes;  // copper and hole shapes
    bool shapes_indexed = false;
    std::vector<std::unique_ptr<Polygon>> outline_cache;
    std::vector<std::unique_ptr<Courtyard>> courtyard_cache[2];
    std::vector<std::unique_ptr<CourtyardRegion>> courtyard_region_cache[2];
    std::vector<char> area_courtyards_unchecked;
    void mark_area_courtyard_unchecked(std::size_t fp) {
        if (area_courtyards_unchecked.size() < board.footprints.size()) area_courtyards_unchecked.resize(board.footprints.size(), 0);
        area_courtyards_unchecked[fp] = 1;
    }
    std::size_t unchecked_area_courtyards() const {
        return static_cast<std::size_t>(std::count(area_courtyards_unchecked.begin(), area_courtyards_unchecked.end(), 1));
    }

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

    const CourtyardRegion& courtyard_region(std::size_t fp, int side) {
        auto& cache = courtyard_region_cache[side];
        if (cache.size() != board.footprints.size()) cache.resize(board.footprints.size());
        auto& r = cache[fp];
        if (!r) r = std::make_unique<CourtyardRegion>(courtyard(fp, side).contours);
        return *r;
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
            if ((s.kind != SKind::Copper && s.kind != SKind::Hole) || s.bored) continue;  // cores_on adds the bore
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
            if (!hole && (l < 0 || l == board.tracks[static_cast<std::size_t>(idx)].layer)) f(s);
            return;
        }
        if (k != ItemKind::Via && k != ItemKind::Pad && k != ItemKind::Graphic && k != ItemKind::Text) return;
        if (!hole && k != ItemKind::Text && k != ItemKind::Graphic &&
            (k == ItemKind::Via ? board.vias[static_cast<std::size_t>(idx)].bores : board.pads[static_cast<std::size_t>(idx)].bores).on(l)) {
            Shape s;
            static_cast<CoreShape&>(s) = k == ItemKind::Via ? bore_core(board.vias[static_cast<std::size_t>(idx)])
                                                            : bore_core(board.pads[static_cast<std::size_t>(idx)]);
            s.bored = true;
            f(s);
            return;
        }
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
        if (k == ItemKind::Via && !hole && board.disabled(l)) {
            // On a disabled layer, a via has its pad between its ends, as on the others.
            const Via& v = board.vias[static_cast<std::size_t>(idx)];
            if ((v.span & bit) && (v.unused == UnusedLayers::KeepAll || (v.unused != UnusedLayers::RemoveAll && (l == v.layer_from || l == v.layer_to)))) {
                Shape s = shapes[list.front()];
                s.circle = true;
                s.r = v.size / 2;
                f(s);
                return;
            }
        }
        for (std::uint32_t i : list)
            if (shapes[i].kind == SKind::Hole) {
                f(shapes[i]);
                return;
            }
    }

    // The copper layers of an item (KiCad's GetLayerSet, which has disabled layers too; a
    // footprint is on its side's layer).
    std::uint64_t item_layers(ItemKind k, int idx) const {
        const std::size_t i = static_cast<std::size_t>(idx);
        switch (k) {
            case ItemKind::Track: return layer_bit(board.tracks[i].layer);
            case ItemKind::Via: return board.vias[i].layers;
            case ItemKind::Pad: return board.pads[i].layers & all_layers();
            case ItemKind::Zone: return board.zones[i].layers;
            case ItemKind::Footprint: return board.footprints[i].back ? layer_bit(nlayers() - 1) : layer_bit(0);
            case ItemKind::Edge:
            case ItemKind::Disabled:
            case ItemKind::Outline:
            case ItemKind::EdgeText:
            case ItemKind::Board:
            case ItemKind::MaskGraphic: return 0;
            case ItemKind::Graphic: return layer_bit(board.graphics[i].layer);
            case ItemKind::Text: return layer_bit(board.texts[i].layer);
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
            // KiCad searches by the pad's original box, even for a wider bore.
            case ItemKind::Via: add(via_box(board.vias[i])); break;
            case ItemKind::Pad: add(pad_box(board.pads[i])); break;
            case ItemKind::Graphic:
                for (std::uint32_t s : graphic_shapes[i]) add(shapes[s].box);
                break;
            case ItemKind::Zone:
                if (!outline(i).empty()) add(outline(i).box());
                for (const auto& f : board.zones[i].fills) add(f.poly.box());
                for (const auto& f : board.zones[i].other_fills) add(f.poly.box());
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
            case ItemKind::Edge:
            case ItemKind::Disabled:
            case ItemKind::Outline:
            case ItemKind::EdgeText:
            case ItemKind::Board: break;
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
                    if (!c.contours.unknown && courtyard_region(static_cast<std::size_t>(idx), side).empty()) continue;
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

    static polyset::Region polygon_region(const Polygon& poly) {
        polyset::Region reg;
        for (const Vec& v : poly.rings()[0]) reg.outline.push_back(to_ps_pt(v));
        for (std::size_t r = 1; r < poly.rings().size(); ++r) {
            polyset::Ring hole;
            for (const Vec& v : poly.rings()[r]) hole.push_back(to_ps_pt(v));
            if (hole.size() >= 3) reg.holes.push_back(std::move(hole));
        }
        return reg;
    }

    // KiCad's enclosedByArea on layer l: all of the item inside the area's outline.
    bool enclosed_by(ItemKind k, int idx, int l, std::size_t za) {
        const Polygon& A = outline(za);
        switch (k) {
            case ItemKind::Zone: return enclosed(outline(static_cast<std::size_t>(idx)), A);
            case ItemKind::Via: {
                // PCB_TRACK::TransformShapeToPolygon uses the via width on this
                // layer. A corner of the outside polygon can cross the boundary
                // even when the entire circle lies inside the area.
                const Via& via = board.vias[static_cast<std::size_t>(idx)];
                const int radius = mask_nm(via.size_on(l)) / 2;
                if (radius <= 0) return false;
                const polyset::CurveOptions opts{static_cast<int>(rules.max_error), polyset::ErrorSide::Outside};
                const auto ring = polyset::circle(to_ps_pt(via.at), radius, opts);
                return polyset::combine(polyset::Op::Difference, {{ring, {}}}, {polygon_region(A)}).empty();
            }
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
                    // TransformOvalToPolygon clips a straight track to its integer half-width.
                    // Below 2 nm the polygon is empty, so KiCad's enclosedByArea returns false.
                    if (s.straight && s.r < 1) return false;
                    any = true;
                    if (!enclosed(s, A)) all = false;
                    return !all;
                });
                return any && all;
            }
        }
    }

    // KiCad's collidesWithCourtyard: the item (its shape on layer l; a zone by its outline)
    // against a footprint's courtyard on one side. Returns nullopt when triangulation is unknown
    // (fail closed without testing the untriangulated outline).
    std::optional<bool> hits_courtyard(ItemKind k, int idx, int l, std::size_t fp, int side) {
        const Courtyard& c = courtyard(fp, side);
        if (c.empty()) return false;
        const CourtyardRegion* reg = c.contours.unknown ? nullptr : &courtyard_region(fp, side);
        if (reg && reg->empty()) return false;
        bool unknown = false;
        auto hit_shape = [&](const CoreShape& s, bool tri) {
            if (tri && reg && reg->triangulation_unknown()) {
                if (core_box(s, 0).overlaps(reg->box())) unknown = true;
                return false;
            }
            return reg ? reg->collides(s, tri) : penetrates(s, c.poly, kCourtyardError);
        };
        switch (k) {
            case ItemKind::Zone:
                if (reg && reg->triangulation_unknown()) {
                    if (outline(static_cast<std::size_t>(idx)).box().overlaps(reg->box())) return std::nullopt;
                    return false;
                }
                return reg ? reg->collides(outline(static_cast<std::size_t>(idx)), true)
                           : penetrates(outline(static_cast<std::size_t>(idx)), c.poly, kCourtyardError);
            case ItemKind::Footprint: {
                if (reg && reg->triangulation_unknown()) return std::nullopt;
                if (reg && reg->triangulated_empty()) return false;
                // SHAPE_POLY_SET::Collide uses triangles for the footprint's
                // compound shape. A very narrow courtyard can lose them all.
                if (CourtyardRegion(c.contours).triangulated_empty()) return false;
                const Footprint& f = board.footprints[static_cast<std::size_t>(idx)];
                bool hit = false;
                for (int p = f.first_pad; p < f.first_pad + f.pad_count && !hit; ++p)
                    cores_on(ItemKind::Pad, p, -1, false, [&](const Shape& s) { return hit = hit_shape(s, true); });
                // KiCad's shape of a footprint has its graphics too, on any layer; the lines of
                // its courtyards are the ones HyperDRC reads.
                for (const auto& graphics : f.courtyard)
                    for (const FpGraphic& g : graphics)
                        hit = hit || graphic_hits(g, [&](const CoreShape& s) { return hit_shape(s, true); });
                return hit;
            }
            default: {
                bool hit = false;
                // SHAPE_POLY_SET::Collide uses triangulation for every shape except SH_SEGMENT
                // (straight PCB_TRACK) and SH_CIRCLE (PCB_VIA). PAD::GetEffectiveShape always
                // returns SHAPE_COMPOUND, so circular and oval pads also require triangles.
                const bool needs_tri = k != ItemKind::Via && k != ItemKind::Track;
                cores_on(k, idx, l, false, [&](const Shape& s) {
                    return hit = hit_shape(s, needs_tri || s.curved);
                });
                if (hit) return true;
                if (unknown) return std::nullopt;
                return false;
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
        areas.tech.assign(areas.calls.size(), 0);
        std::vector<int> zone_order;
        for (int pass = 0; pass < 2; ++pass)
            for (std::size_t z = 0; z < board.zones.size(); ++z)
                if ((board.zones[z].footprint >= 0) == (pass == 1)) zone_order.push_back(static_cast<int>(z));
        for (std::size_t c = 0; c < areas.calls.size(); ++c) {
            const auto& [fn, arg] = areas.calls[c];
            auto& out = call_targets[c];
            if (fn >= AreaFn::IntersectsCourtyard) {
                for (std::size_t f = 0; f < board.footprints.size(); ++f)
                    if (footprint_selected(world, static_cast<int>(f), arg)) out.push_back(static_cast<int>(f));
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
            if (fn < AreaFn::IntersectsCourtyard)
                for (int z : out)
                    if (!board.zones[static_cast<std::size_t>(z)].tech_layers.empty()) areas.tech[c] = 1;
        }
    }

    // An item as the area functions test it.
    struct AreaItem {
        ItemKind kind;
        int index;
        std::uint64_t layers;
        BBox box;
        bool layerless() const { return kind == ItemKind::Zone || kind == ItemKind::Footprint; }
        bool nowhere() const { return box.minx > box.maxx; }
    };
    static constexpr std::uint64_t kAnyLayer = std::uint64_t{1} << kAnyLayerBit;

    // Adds to m/u the layers (and bit 63: no particular layer) on which the item meets (or
    // cannot be decided against) the courtyard of footprint fp, or its front or back one.
    void add_courtyard(AreaFn fn, const AreaItem& it, std::size_t fp, std::uint64_t& m, std::uint64_t& u,
                       std::vector<std::size_t>& unk_fps) {
        const int front = board.footprints[fp].back ? 1 : 0;
        std::uint64_t fp_u = 0;
        for (int side = 0; side < 2; ++side) {
            if ((fn == AreaFn::IntersectsFrontCourtyard && side != front) || (fn == AreaFn::IntersectsBackCourtyard && side == front)) continue;
            const Courtyard& c = courtyard(fp, side);
            if (c.empty() || !c.poly.box().overlaps(it.box)) continue;
            if (it.layerless()) {
                const auto h = hits_courtyard(it.kind, it.index, -1, fp, side);
                if (!h) fp_u |= all_layers() | kAnyLayer;
                else if (*h) m |= all_layers() | kAnyLayer;
                continue;
            }
            for (std::uint64_t r = it.layers & ~m; r; r &= r - 1) {
                const auto h = hits_courtyard(it.kind, it.index, std::countr_zero(r), fp, side);
                if (!h) fp_u |= lowest_bit(r) | kAnyLayer;
                else if (*h) m |= lowest_bit(r) | kAnyLayer;
            }
            // PAD::GetLayer() is F.Cu for every pad: on its own, a pad that isn't on F.Cu is tested as
            // if it were (it keeps its shape there).
            if (it.kind == ItemKind::Pad && !(it.layers & 1u) && !(m & 1u)) {
                const auto h = hits_courtyard(it.kind, it.index, it.layers ? lowest_layer(it.layers) : -1, fp, side);
                if (!h) fp_u |= 1u | kAnyLayer;
                else if (*h) m |= 1u | kAnyLayer;
            }
        }
        if (fp_u & ~m) {
            u |= fp_u;
            unk_fps.push_back(fp);
        }
    }

    // The same for the area of zone za: intersectsArea, intersectsKeepout or enclosedByArea.
    void add_area(AreaFn fn, const AreaItem& it, std::size_t za, std::uint64_t& m) {
        const Zone& a = board.zones[za];
        if (it.kind == ItemKind::Zone && za == static_cast<std::size_t>(it.index)) return;
        if (it.kind == ItemKind::Footprint && a.footprint == it.index) return;
        const std::uint64_t common = a.layers & it.layers;
        if (!common && (it.kind != ItemKind::Footprint || fn != AreaFn::EnclosedByArea)) return;
        if (outline(za).empty() || !outline(za).box().overlaps(it.box)) return;
        if (fn == AreaFn::EnclosedByArea) {
            if (it.layerless()) {
                if (enclosed_by(it.kind, it.index, -1, za)) m |= all_layers() | kAnyLayer;
                return;
            }
            // KiCad asks only that the area share a layer with the item; then the item's
            // shape on the layer under test must lie inside the outline, on whatever layer.
            bool every = true;
            for (std::uint64_t r = it.layers; r; r &= r - 1) {
                if (enclosed_by(it.kind, it.index, std::countr_zero(r), za)) m |= lowest_bit(r);
                else every = false;
            }
            if (every) m |= kAnyLayer;
            if (it.kind == ItemKind::Pad && !(it.layers & 1u)) {
                bool parts_seen = false, all = true;
                cores_on(it.kind, it.index, it.layers ? lowest_layer(it.layers) : -1, false, [&](const Shape& s) {
                    parts_seen = true;
                    all = enclosed(s, outline(za));
                    return !all;
                });
                if (parts_seen && all) m |= 1u;
            }
            return;
        }
        const bool keepout = fn == AreaFn::IntersectsKeepout;
        if (it.kind == ItemKind::Footprint || (it.kind == ItemKind::Zone && !keepout)) {
            if (collides_area(it.kind, it.index, -1, za, keepout)) m |= all_layers() | kAnyLayer;
            return;
        }
        const std::uint64_t check = it.kind == ItemKind::Zone ? it.layers : common;
        for (std::uint64_t r = check; r; r &= r - 1) {
            const std::uint64_t bit = lowest_bit(r);
            const bool on_common = (bit & common) != 0;
            if ((!(m & bit) || (on_common && !(m & kAnyLayer))) && collides_area(it.kind, it.index, std::countr_zero(r), za, keepout))
                m |= bit | (on_common ? kAnyLayer : 0);
        }
        if (it.kind == ItemKind::Pad && !(it.layers & 1u) && (a.layers & 1u)) {
            cores_on(it.kind, it.index, it.layers ? lowest_layer(it.layers) : -1, false, [&](const Shape& s) {
                const bool hit = penetrates(s, outline(za), rules.epsilon);
                if (hit) m |= 1u;
                return hit;
            });
        }
    }

    // Layer mask of where `call` holds (or is unknown) for the item (bit 63: no particular layer).
    std::pair<std::uint64_t, std::uint64_t> membership(std::size_t call, const AreaItem& it) {
        const AreaFn fn = areas.calls[call].first;
        std::uint64_t m = 0, u = 0;
        if (it.nowhere()) return {m, u};
        std::vector<std::size_t> unk_fps;
        for (int t : call_targets[call]) {
            if (fn >= AreaFn::IntersectsCourtyard) add_courtyard(fn, it, static_cast<std::size_t>(t), m, u, unk_fps);
            else add_area(fn, it, static_cast<std::size_t>(t), m);
        }
        u &= ~m;
        if (u)
            for (std::size_t fp : unk_fps) mark_area_courtyard_unchecked(fp);
        return {m, u};
    }

    // The zones that can be the other item of a pair (not rule areas), by where they are.
    std::vector<Shape> item_zones;
    std::optional<Grid<Shape>> item_zone_grid;

    void index_item_zones() {
        std::vector<std::uint32_t> ids;
        for (std::size_t z = 0; z < board.zones.size(); ++z) {
            if (board.zones[z].rule_area || !(board.zones[z].layers & all_layers()) || outline(z).empty()) continue;
            Shape s;
            s.src_index = static_cast<int>(z);
            s.box = outline(z).box();
            ids.push_back(static_cast<std::uint32_t>(item_zones.size()));
            item_zones.push_back(s);
        }
        if (!item_zones.empty()) item_zone_grid.emplace(item_zones, ids);
    }

    // The answers to the functions called with 'A' or 'B', as AreaTable keeps them. A pair is
    // two copper items, one of them the zone; a footprint is only ever tested alone, so the
    // one courtyard it can be asked about is its own.
    void add_item_answers(const AreaItem& it, std::vector<std::uint64_t>& out, std::vector<std::uint64_t>& unk) {
        if (it.nowhere()) return;
        std::vector<int> zones;
        if (item_zone_grid && it.kind != ItemKind::Footprint) {
            item_zone_grid->each_near(it.box, [&](std::uint32_t idx) { zones.push_back(item_zones[idx].src_index); });
            std::sort(zones.begin(), zones.end());
        }
        for (AreaFn fn : areas.item_calls) {
            auto add = [](std::vector<std::uint64_t>& dst, AreaFn f, int target, std::uint64_t mask) {
                if (mask) dst.insert(dst.end(), {AreaTable::item_key(f, target), mask});
            };
            std::uint64_t m = 0, u = 0;
            if (fn >= AreaFn::IntersectsCourtyard) {
                if (it.kind != ItemKind::Footprint) continue;
                std::vector<std::size_t> unk_fps;
                add_courtyard(fn, it, static_cast<std::size_t>(it.index), m, u, unk_fps);
                u &= ~m;
                if (u)
                    for (std::size_t fp : unk_fps) mark_area_courtyard_unchecked(fp);
                add(out, fn, it.index, m);
                add(unk, fn, it.index, u);
                continue;
            }
            for (int z : zones) {
                m = 0;
                add_area(fn, it, static_cast<std::size_t>(z), m);
                add(out, fn, z, m);
            }
        }
    }

    // Rule keys whose area answers differ from layer to layer of the item: rules must then be
    // resolved on each layer of a pair, not just the first.
    std::vector<char> key_varies;
    bool area_varies(int key) const { return key >= 0 && static_cast<std::size_t>(key) < key_varies.size() && key_varies[static_cast<std::size_t>(key)]; }

    int area_class_of(ItemKind k, int idx) {
        std::vector<std::uint64_t> masks(areas.calls.size()), unk(areas.calls.size());
        const AreaItem it{k, idx, item_layers(k, idx), item_box(k, idx)};
        for (std::size_t c = 0; c < masks.size(); ++c) std::tie(masks[c], unk[c]) = membership(c, it);
        add_item_answers(it, masks, unk);
        return areas.intern(std::move(masks), std::move(unk));
    }

    // Custom rules calling area or courtyard functions: answer them for every item, once, and
    // fold the answers into the items' rule keys.
    void prepare_areas(const DrcOptions& opt) {
        auto add_calls = [&](const Condition& cond) {
            for (const auto& c : cond.area_calls)
                if (std::find(areas.calls.begin(), areas.calls.end(), c) == areas.calls.end()) areas.calls.push_back(c);
            for (AreaFn fn : cond.area_item_calls)
                if (std::find(areas.item_calls.begin(), areas.item_calls.end(), fn) == areas.item_calls.end()) areas.item_calls.push_back(fn);
        };
        if (rules.custom && rules.custom->errors.empty())
            for (const auto& r : rules.custom->rules) {
                if (!(r.not_applied.empty() && (r.checked() || r.physical_area_query()))) continue;
                if (r.condition) add_calls(*r.condition);
                for (const auto& k : r.constraints)
                    if (k.test) add_calls(*k.test);
            }
        if (areas.empty()) return;
        index_item_shapes();
        resolve_targets();
        if (!areas.item_calls.empty()) index_item_zones();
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
        auto update_key_varies = [&] {
            key_varies.assign(rule_items.size(), 0);
            for (std::size_t k = 0; k < rule_items.size(); ++k) {
                const RuleItem& it = rule_items[k];
                if (it.area_class < 0) continue;
                const std::uint64_t mine = it.layers & all_layers();  // pairs meet on these only
                areas.each_mask(it.area_class, [&](std::uint64_t m) {
                    const std::uint64_t on = m & mine;
                    if (on != 0 && on != mine) key_varies[k] = 1;
                });
            }
        };
        update_key_varies();
        for (auto& s : shapes) {
            const std::size_t i = static_cast<std::size_t>(s.src_index);
            switch (s.src) {
                case ItemKind::Track: s.rkey = track_key[i]; break;
                case ItemKind::Via: s.rkey = via_key[i]; break;
                case ItemKind::Pad: s.rkey = pad_key[i]; break;
                case ItemKind::Zone: s.rkey = zone_key[i]; break;
                case ItemKind::Outline:
                case ItemKind::EdgeText:
                case ItemKind::Board:
                case ItemKind::Graphic: s.rkey = graphic_key[i]; break;
                case ItemKind::Text: s.rkey = text_key[i]; break;
                case ItemKind::Edge:
                case ItemKind::MaskGraphic:
                case ItemKind::Footprint:
                case ItemKind::Disabled: break;
            }
        }
        share_zone_intersections(opt);
        update_key_varies();
    }

    // ---- keepouts and disallow rules (DRC_TEST_PROVIDER_DISALLOW) ----

    std::string keepout_name(std::size_t zi) const {
        const Zone& z = board.zones[zi];
        std::string s = z.name.empty() ? "keepout area" : "keepout area '" + z.name + "'";
        if (const auto* fp = board.footprint_at(z.footprint)) {
            const std::string& ref = fp->reference;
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
            case ItemKind::Text: return board.text_item(i).at;
            case ItemKind::Graphic: return graphic_position(board.graphic_item(i).geom);
            case ItemKind::MaskGraphic: return graphic_position(board.mask_graphics[i].geom);
            case ItemKind::Zone:
                if (!board.zones[i].outline.empty() && !board.zones[i].outline[0].empty()) return board.zones[i].outline[0][0];
                if (!board.zones[i].fills.empty()) {
                    const auto& rings = board.zones[i].fills.front().poly.rings();
                    if (!rings.empty() && !rings.front().empty()) return rings.front().front();
                }
                return {};
            case ItemKind::Outline:
            case ItemKind::EdgeText:
            case ItemKind::Board:
            case ItemKind::Edge:
                return {};
            case ItemKind::Disabled: return board.disabled_items[i].at;
        }
        return {};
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
    // A single-face sheet always uses face 0. Use its board layer so that a piece
    // has the same key there and on the sheet that joins both faces.
    auto float_key(const CreepSheet& sheet, const CreepCopper& c) const {
        const bool unplated = c.ref.kind == ItemKind::Pad && board.pads[static_cast<std::size_t>(c.ref.index)].attr == PadAttr::NPTH;
        const int layer = unplated ? sheet.layers[static_cast<std::size_t>(c.piece.face)] : -1;
        return std::make_tuple(static_cast<int>(c.ref.kind), c.ref.index, layer);
    }

    struct CreepStats {
        std::size_t pairs = 0;     // net pairs within the largest creepage of each other
        std::size_t searches = 0;  // engine runs
        std::size_t arcs_unreached = 0;  // KiCad's model: arcs near a curved wall (Network::kicad_unreached)
        std::size_t groove_unsettled = 0;    // DrcResult::creepage_groove_unsettled
        std::string groove_unchecked;        // DrcResult::creepage_groove_unchecked
        std::size_t outlines_unchecked = 0;  // Malformed outlines or cutout overlaps that the model cannot represent.
        std::size_t removed = 0;         // findings beyond the number to keep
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
            // pad.cpp has already cycled the distinct corners to draw four
            // strokes. A core of zero width gives A B A B. Zero height gives
            // A B A A. Neither has an inner area. Keep each distinct stroke
            // once, including the point at A only in the second case.
            const bool collapsed = same(ring[0].x, ring[2].x) && same(ring[0].y, ring[2].y);
            if (collapsed) {
                // add_pieces emits 3-0, 0-1, 1-2 and 2-3 after the polygon.
                const bool point = same(ring[0].x, ring[3].x) && same(ring[0].y, ring[3].y);
                const auto first = ps.begin() + static_cast<std::ptrdiff_t>(i) + 1;
                ps.erase(first + (point ? 3 : 2), first + 4);
            }
            if (rect || collapsed) {
                ps.erase(ps.begin() + static_cast<std::ptrdiff_t>(i));
                --i;
            }
        }
    }

    // The sheets: KiCad's model has one per copper layer. The physical model has the two outer
    // faces joined, then (with `faces_alone`) each outer face by itself, then each inner layer.
    std::vector<CreepSheet> creep_sheets(bool kicad_mode, bool faces_alone, std::vector<BBox>& net_box) const {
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
        // A curve or polygon can have many pieces. KiCad filters all of them
        // with the same drawing box, including its stroke.
        std::vector<BBox> drawings;
        if (kicad_mode && !board.graphics.empty()) {
            drawings.resize(board.graphics.size(), empty_box());
            for (const Shape& s : shapes)
                if (s.src == ItemKind::Graphic && !s.unconnected)
                    grow(drawings[static_cast<std::size_t>(s.src_index)], kicad_box(s));
        }
        auto creep_parent_box = [&](const ItemRef& ref) -> BBox {
            const std::size_t idx = static_cast<std::size_t>(ref.index);
            switch (ref.kind) {
                case ItemKind::Graphic: return drawings[idx];
                case ItemKind::Text: {
                    const Text& t = board.texts[idx];
                    return segment_box(t.at, *t.stroke_box_end, std::floor(std::max(0.0, t.border) / 2));
                }
                case ItemKind::Pad: return pad_box(board.pads[idx]);
                case ItemKind::Via: {
                    BBox b = via_box(board.vias[idx]);
                    b.maxx += 1;
                    b.maxy += 1;
                    return b;
                }
                case ItemKind::Track: {
                    const Track& t = board.tracks[idx];
                    if (t.arc && t.curved && !t.geom.line) {
                        Arc arc = t.geom;
                        arc.r = std::round(arc.r);
                        const double grow = t.width > 0 ? 2 * std::ceil(t.width / 2) + 1 : 0;
                        const BBox box = arc_box(arc, grow);
                        return {std::round(box.minx), std::round(box.miny), std::round(box.maxx) + 1, std::round(box.maxy) + 1};
                    }
                    BBox b = segment_box(t.a, t.b, std::ceil(t.width / 2));
                    b.maxx += 1;
                    b.maxy += 1;
                    return b;
                }
                case ItemKind::Zone: {
                    const Zone& z = board.zones[idx];
                    BBox b = empty_box();
                    for (const auto& ring : z.outline)
                        for (Vec pt : ring) {
                            b.minx = std::min(b.minx, pt.x);
                            b.miny = std::min(b.miny, pt.y);
                            b.maxx = std::max(b.maxx, pt.x);
                            b.maxy = std::max(b.maxy, pt.y);
                        }
                    for (const auto& f : z.fills)
                        if (!f.poly.empty()) {
                            const BBox& fb = f.poly.box();
                            b.minx = std::min(b.minx, fb.minx);
                            b.miny = std::min(b.miny, fb.miny);
                            b.maxx = std::max(b.maxx, fb.maxx);
                            b.maxy = std::max(b.maxy, fb.maxy);
                        }
                    return b;
                }
                default: return empty_box();
            }
        };
        // NETINFO_ITEM::GetBoundingBox uses connectivity before AddNetElements selects a
        // layer. Copper on a disabled layer can extend a net's box (seeds 32 and 112).
        // Keep these items off the sheets. Footprint graphics never enter connectivity.
        if (kicad_mode) {
            for (std::size_t i = 0; i < board.graphics.size(); ++i) {
                const CopperGraphic& g = board.graphics[i];
                if (g.layer >= 0 || g.footprint >= 0) continue;
                const bool rounded = g.geom.shape == GraphicShape::Rect && g.geom.corner_radius > 0 && g.geom.pts.size() >= 2;
                grow(net_box[static_cast<std::size_t>(flash.graphic_net[i])], rounded ? round_rect_graphic_box(g.geom) : g.copper.box);
            }
            // A bore can remove all the flashed copper of a pad. Connectivity
            // still uses its original box if the pad has an annular ring.
            for (const Pad& p : board.pads)
                if ((!p.layers || p.bores.layers) && pad_on_copper(p, p.layers | p.disabled))
                    grow(net_box[static_cast<std::size_t>(p.net)], pad_box(p));
            for (std::size_t i = 0; i < board.tracks.size(); ++i)
                if (board.disabled(board.tracks[i].layer))
                    grow(net_box[static_cast<std::size_t>(flash.track_net[i])], creep_parent_box({ItemKind::Track, static_cast<int>(i)}));
            // Connectivity retains the nominal via box even when a bore
            // removes the copper on every layer of its span.
            for (std::size_t i = 0; i < board.vias.size(); ++i)
                grow(net_box[static_cast<std::size_t>(flash.via_net[i])], creep_parent_box({ItemKind::Via, static_cast<int>(i)}));
        }
        auto put = [&](int layer, const CoreShape& core, ItemRef ref, int net, int rkey, bool in_box = true, bool bare_hole = false) {
            const BBox pbox = kicad_mode ? creep_parent_box(ref) : empty_box();
            const bool has_pbox = kicad_mode && pbox.minx <= pbox.maxx;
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
                // PAD::GetEffectiveHoleShape also returns a segment for a round
                // drill. A zero-length segment and a circle give different paths.
                const bool strokes = kicad_mode && (bare_hole || ref.kind == ItemKind::Track || ref.kind == ItemKind::Text ||
                                                    (ref.kind == ItemKind::Graphic && !core.circle) || (core.poly && core.r > 0));
                for (auto& p : ps) {
                    p.stroke = strokes;
                    if (has_pbox) {
                        p.has_parent_box = true;
                        p.parent_box = pbox;
                    }
                    list.push_back({std::move(p), ref, rkey, in_box});
                }
            }
        };
        for (const Shape& s : shapes) {
            if (s.kind != SKind::Copper || (kicad_mode && s.unconnected)) continue;
            if (s.src == ItemKind::Text && kicad_mode && !board.texts[s.src_index].stroke_box_end) continue;
            // The layer set may wrap past a disabled end. Creepage follows the physical span.
            const std::uint64_t layers = s.src == ItemKind::Via ? s.layers & board.vias[s.src_index].span : s.layers;
            if (s.bare_hole && s.src == ItemKind::Pad && board.pads[static_cast<std::size_t>(s.src_index)].attr == PadAttr::NPTH) continue;
            // The physical model has the copper a bore leaves. KiCad's has a bored pad as the
            // bore's circle, if any of the pad is left, and a via as below.
            if (kicad_mode ? (s.cut || s.src == ItemKind::Via) : (s.bored || s.gone)) continue;
            // KiCad can flash a shape on this layer even when another padstack shape
            // excludes the entire pad from connectivity (seed 5053). Keep the endpoint.
            const bool in_box = !kicad_mode || (s.on_copper && s.src != ItemKind::Text);
            if (s.bored) {
                const Pad& p = board.pads[static_cast<std::size_t>(s.src_index)];
                for (std::uint64_t m = s.layers; m; m &= m - 1)
                    if (const int l = std::countr_zero(m); !pad_removed(p, l).value_or(false)) put(l, s, ref_of(s, first_edge), s.net, s.rkey, in_box);
                continue;
            }
            // Keep each arc, including a graphic ring, as one SHAPE_ARC.
            if (kicad_mode && s.curved && !s.poly) {
                const ItemRef aref = ref_of(s, first_edge);
                creep::Piece p = kicad_arc_piece(board, aref, s);
                const BBox pbox = creep_parent_box(aref);
                if (pbox.minx <= pbox.maxx) {
                    p.has_parent_box = true;
                    p.parent_box = pbox;
                }
                for (std::uint64_t m = layers; m; m &= m - 1) {
                    const int l = std::countr_zero(m);
                    if (l >= nl) continue;
                    for (const auto& [si, face] : where[static_cast<std::size_t>(l)]) {
                        p.face = face;
                        sheets[static_cast<std::size_t>(si)].nets[static_cast<std::size_t>(s.net)].push_back({p, aref, s.rkey, in_box});
                    }
                }
                continue;
            }
            for (std::uint64_t m = layers; m; m &= m - 1) {
                const int l = std::countr_zero(m);
                if (l < nl) put(l, s, ref_of(s, first_edge), s.net, s.rkey, in_box, s.bare_hole);
            }
        }
        // KiCad asks a via for its shape on no layer in particular (AddNetElements): its whole pad
        // on every layer it spans, also where it has only its hole, unless a bore takes it all.
        for (std::size_t i = 0; i < board.vias.size(); ++i) {
            const Via& v = board.vias[i];
            // Physical shapes above cover the layers in GetLayerSet. A disabled via end
            // can also leave a layer in its span that GetLayerSet does not list.
            const auto on = v.span & all_layers() & (kicad_mode ? all_layers() : ~v.layers);
            if (!on) continue;
            CoreShape core;
            core.a = core.b = v.at;
            core.r = half_of(v.widest());
            core.circle = true;
            for (std::uint64_t m = on; m; m &= m - 1) {
                const int l = std::countr_zero(m);
                if (v.bores.on(l) && static_cast<double>(v.bores.cut[static_cast<std::size_t>(l)]) >= v.size_on(l)) continue;
                put(l, core, {ItemKind::Via, static_cast<int>(i)}, flash.via_net[i], via_key[i], !kicad_mode);
            }
        }
        // An unplated pad that is all hole has no copper, but KiCad takes its shape (or its
        // bore's) as if it did. It isn't in KiCad's connectivity, so not in the box round its net
        // that KiCad looks at first (NETINFO_ITEM::GetBoundingBox).
        for (std::size_t i = 0; kicad_mode && i < board.pads.size(); ++i) {
            const Pad& p = board.pads[i];
            if (p.attr != PadAttr::NPTH) continue;
            for (std::uint64_t m = p.layers & ~flash.pad[i]; m; m &= m - 1) {
                const int l = std::countr_zero(m);
                if (l >= nl || pad_removed(p, l).value_or(false)) continue;
                const ItemRef ref{ItemKind::Pad, static_cast<int>(i)};
                if (p.bores.on(l)) {
                    put(l, bore_core(p), ref, p.net, pad_key[i], false);
                    continue;
                }
                const PadCopper& c = p.copper_on(l);
                for (const auto& part : c.parts) put(l, core_of(c, part), ref, p.net, pad_key[i], false);
            }
        }
        // PCB_TEXTBOX is connected but NETINFO_ITEM::GetBoundingBox skips it.
        // Its border can be known even if the font is unread. Keep the run
        // incomplete in that case. Plain text is not a connected drawing.
        for (std::size_t i = 0; i < board.texts.size(); ++i) {
            const Text& t = board.texts[i];
            if (!t.stroke_box_end || !t.strokes.empty() || t.layer < 0 || t.layer >= nl) continue;
            const int key = text_key[i];
            const ItemRef ref{ItemKind::Text, static_cast<int>(i)};
            for (const auto& glyph : t.glyphs) {
                if (!glyph.holes.empty()) continue;
                std::vector<Vec> outline;
                for (const auto& v : glyph.outline) outline.push_back({double(v.x), double(v.y)});
                const Polygon poly({std::move(outline)});
                CoreShape core;
                core.poly = &poly;
                put(t.layer, core, ref, 0, key, !kicad_mode);
            }
            if (t.border < 0) continue;
            const Vec a = t.at, b = *t.stroke_box_end;
            CoreShape side;
            side.r = half_of(t.border);
            side.a = a;
            for (Vec end : {Vec{b.x, a.y}, b, Vec{a.x, b.y}, a}) {
                side.b = end;
                put(t.layer, side, ref, 0, key, !kicad_mode);
                side.a = end;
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
                case ItemKind::Graphic: return board.graphics[static_cast<std::size_t>(r.index)].uuid;
                case ItemKind::Text: return board.texts[static_cast<std::size_t>(r.index)].uuid;
                default: return board.edges[static_cast<std::size_t>(std::max(r.index, 0))].uuid;
            }
        };
        for (auto& s : sheets) {
            for (auto& list : s.nets)
                std::stable_sort(list.begin(), list.end(), [&](const CreepCopper& x, const CreepCopper& y) {
                    const std::string &ux = uuid_of(x.ref), &uy = uuid_of(y.ref);
                    if (ux != uy) return ux < uy;
                    if (!kicad_mode && &list == &s.nets[0]) return float_key(s, x) < float_key(s, y);
                    return ref_key(x.ref) < ref_key(y.ref);
                });
            if (kicad_mode) continue;
            const auto& none = s.nets[0];
            for (std::size_t i = 0; i < none.size();) {
                std::size_t j = i + 1;
                // Separate glyphs and border strokes conduct only where they touch.
                if (none[i].ref.kind != ItemKind::Text)
                    while (j < none.size() && float_key(s, none[j]) == float_key(s, none[i])) ++j;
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

    struct CreepQuery {
        int other_key;
        bool zone_first;
    };
    using CreepQueries = std::map<std::pair<std::size_t, int>, std::vector<CreepQuery>>;

    // `keep`: how many findings the caller wants (DrcOptions::max_per_type), the first ones by
    // item pair, as run_drc sorts them; stats.removed counts the rest.
    CreepStats creepage_checks(std::vector<Violation>& out, bool kicad_mode, bool kicad_groove,
                               std::optional<std::size_t> keep = std::nullopt,
                               CreepQueries* queries = nullptr, std::vector<CreepageRow>* table = nullptr) {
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
        if (table && (queries || rules.severity(vt::kCreepage) == "ignore")) table = nullptr;
        const bool conditional = resolver.has_conditional(Constraint::Creepage);
        // The rules can ask different amounts on the two outer faces when one names layers or
        // looks at the items; then each face is also searched by itself.
        const bool by_face = !kicad_mode && (conditional || resolver.has_layered(Constraint::Creepage));
        // KiCad's model with a minimum groove width: another graph (kicad_groove.hpp).
        bool groove = kicad_mode && kicad_groove && rules.min_groove_width > 0;
        const double physical_width = kicad_mode ? 0 : rules.min_groove_width;
        CreepBody body = creep_body(board, rules.max_error, {.kicad_loops = groove, .physical_grooves = physical_width > 0});
        stats.outlines_unchecked += static_cast<std::size_t>(std::max(0, body.malformed_outlines));
        if (!kicad_mode) stats.outlines_unchecked += merge_physical_cutouts(body);
        if (physical_width > 0) stats.groove_unchecked = body.groove_unchecked;
        if (groove && (body.outlines.empty() || body.open_pieces > 0)) {
            groove = false;
            stats.groove_unchecked = "the board outline is not closed, and the minimum groove width is not used";
        }
        if ((groove || physical_width > 0) && std::any_of(board.edges.begin(), board.edges.end(), [](const EdgeSeg& e) { return e.margin_layer < 0 && e.corner_radius > 0; }))
            stats.groove_unchecked = "the groove width check does not support rectangles with round corners on Edge.Cuts";
        const std::size_t nn = std::max<std::size_t>(board.nets.size(), 1);
        // Each net's box over every sheet (KiCad: NETINFO_ITEM::GetBoundingBox).
        std::vector<BBox> net_box(nn, empty_box());
        const std::vector<CreepSheet> sheets = creep_sheets(kicad_mode, by_face, net_box);
        std::vector<bool> has(nn, false);
        for (const auto& s : sheets)
            for (std::size_t n = 0; n < nn; ++n)
                for (const auto& c : s.nets[n]) {
                    if (kicad_mode && c.ref.kind == ItemKind::Graphic) grow(net_box[n], c.piece.parent_box);
                    else if (c.in_box) grow(net_box[n], c.piece);
                    has[n] = true;
                }
        // KiCad's box of a net with no items is a point at the origin.
        for (std::size_t n = 0; n < nn; ++n)
            if (has[n] && net_box[n].minx > net_box[n].maxx) net_box[n] = {0, 0, 0, 0};
        // The physical model: floating items (no net) are conductors of their own, numbered
        // after the nets. Copper on opposite faces of an unplated drill is separate.
        std::map<std::tuple<int, int, int>, std::size_t> float_id;
        std::vector<BBox> float_box;
        std::vector<std::vector<std::size_t>> sheet_floats(sheets.size());  // per sheet, its floats' ids
        for (std::size_t si = 0; si < sheets.size(); ++si)
            for (const auto& [i, j] : sheets[si].floats) {
                const auto [it, fresh] = float_id.try_emplace(float_key(sheets[si], sheets[si].nets[0][i]), float_box.size());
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
            return outline_around(body, probe);
        };
        // On a panel: per sheet and net, the outline of each piece, and those the net is in.
        const bool panel = no > 1 && !groove;  // the groove graph has all the outlines in it, as KiCad's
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
        // Net numbers follow the order of items in the file. In the physical model a
        // change of search direction or graph node order can pick another face for a
        // tied shortest path. Use net names for both orders. Net zero stays first.
        std::vector<std::size_t> net_order(nn);
        std::iota(net_order.begin(), net_order.end(), 0);
        if (!kicad_mode)
            std::sort(net_order.begin() + 1, net_order.end(), [&](auto a, auto b) { return board.nets[a] < board.nets[b]; });
        std::vector<std::size_t> node(nn);
        for (std::size_t i = 0; i < nn; ++i) node[net_order[i]] = i;
        for (std::size_t i = 0; i < nn; ++i) {
            const std::size_t na = net_order[i];
            if (!has[na]) continue;
            for (std::size_t j = i + 1; j < nn; ++j) {
                const std::size_t nb = net_order[j];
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
                    if (kicad_mode && !conditional && box_gap(net_box[na], net_box[nb]) > target) continue;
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
            std::unique_ptr<creep::kicad::GrooveNetwork> grooves;  // in place of `engine`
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
        std::shared_ptr<const creep::kicad::GrooveEdge> groove_edge;
        if (groove && !jobs.empty())
            groove_edge = std::make_shared<creep::kicad::GrooveEdge>(groove_board(board, body, rules.max_error, rules.min_groove_width, worst));
        auto network = [&](std::size_t ni) -> const Net& {
            Net& net = networks[ni];
            if (!net.engine && !net.grooves) {
                const std::size_t si = ni / per_sheet, oi = ni % per_sheet;
                const CreepSheet& sheet = sheets[si];
                creep::Surface b;
                if (oi < no) {
                    b.outline = body.outlines[oi];
                    if (kicad_mode) b.outline_beziers = body.outline_beziers[oi];
                    if (!kicad_mode) b.outline_runs = body.outline_runs[oi];
                }
                b.obstacles = body.holes[oi];
                b.thickness = thickness;
                b.barriers = sheet.barriers;
                b.kicad = kicad_mode;
                b.min_groove_width = physical_width;
                std::vector<char> keep_net(nn, 0);
                for (std::size_t n : wanted[ni]) keep_net[n] = 1;
                std::set<std::size_t> groups;
                if (!kicad_mode) {
                    for (std::size_t n : wanted[ni]) groups.insert(comp[n]);
                    for (std::size_t n = 1; n < nn; ++n)
                        if (has[n] && groups.count(comp[n])) keep_net[n] = 1;
                    keep_net[0] = 0;
                }
                net.members.assign(nn + sheet.floats.size(), {});
                auto here = [&](std::size_t n, std::size_t i) { return !panel || piece_outline[si][n][i] == oi; };
                for (std::size_t n = 0; n < nn; ++n)
                    if (keep_net[n])
                        for (std::size_t i = 0; i < sheet.nets[n].size(); ++i)
                            if (here(n, i)) net.members[n].push_back(&sheet.nets[n][i]);
                for (std::size_t k = 0; k < sheet.floats.size(); ++k)
                    if (groups.count(comp[nn + sheet_floats[si][k]]))
                        for (std::size_t i = sheet.floats[k].first; i < sheet.floats[k].second; ++i)
                            if (here(0, i)) net.members[nn + k].push_back(&sheet.nets[0][i]);
                std::vector<std::vector<creep::Piece>> conductors(net.members.size());
                for (std::size_t c = 0; c < conductors.size(); ++c)
                    for (const CreepCopper* m : net.members[c]) conductors[c < nn ? node[c] : c].push_back(m->piece);
                if (groove) {
                    net.grooves = std::make_unique<creep::kicad::GrooveNetwork>(groove_edge, sheet.barriers, std::move(conductors), net_limit[ni], conditional);
                    return net;
                }
                net.engine = std::make_unique<creep::Network>(b, std::move(conductors), net_limit[ni], std::move(pairs[ni]));
                stats.arcs_unreached += net.engine->kicad_unreached();
                if (net.engine->grooves_unchecked() && stats.groove_unchecked.empty())
                    stats.groove_unchecked = "the minimum groove width cannot be checked on a complex cutout or notch";
                stats.outlines_unchecked += net.engine->overlap_walls_unchecked();
            }
            return net;
        };
        // One search from each net on each network to all its partners there (the same answers
        // as one search per pair). Each answer is judged as it comes and its path is dropped
        // unless it is a finding: on a dense board the paths of all the searches are most of
        // the memory of the run.
        struct Found {
            creep::Result r;
            const CreepCopper *a = nullptr, *b = nullptr;  // the witnesses, of nets na and nb
        };
        // The searches run network by network, not in the jobs' order. That changes nothing
        // here: both sets only relate jobs of one pair of nets, and those come in the same
        // order either way (by sheet, then outline).
        std::set<std::pair<std::tuple<int, int>, std::tuple<int, int>>> reported;
        std::set<std::tuple<std::size_t, std::size_t, int>> on_layer;  // pairs with a finding from the joined faces, by layer
        const std::size_t before = out.size();  // this check's findings come after these
        // Drops all but the first `keep` findings. The item pairs are all different, so which
        // ones stay does not depend on when this runs.
        auto trim = [&] {
            if (!keep || out.size() - before <= *keep) return;
            const auto first = out.begin() + static_cast<std::ptrdiff_t>(before);
            const auto cut = first + static_cast<std::ptrdiff_t>(*keep);
            std::nth_element(first, cut, out.end(), [](const Violation& x, const Violation& y) {
                return std::make_pair(ref_key(x.items[0]), ref_key(x.items[1])) < std::make_pair(ref_key(y.items[0]), ref_key(y.items[1]));
            });
            stats.removed += static_cast<std::size_t>(out.end() - cut);
            out.erase(cut, out.end());
        };
        stats.searches = jobs.size();
        std::map<std::tuple<int, int, int>, CreepageRow> rows;  // (rule, net_a, net_b) -> tightest searched result
        auto net_name_of = [&](int n) -> const std::string& {
            static const std::string empty;
            return n >= 0 && static_cast<std::size_t>(n) < board.nets.size() ? board.nets[static_cast<std::size_t>(n)] : empty;
        };
        auto layer_name_of = [&](int l) -> const std::string& {
            static const std::string empty;
            return l >= 0 && static_cast<std::size_t>(l) < board.copper_layers.size()
                       ? board.copper_layers[static_cast<std::size_t>(l)]
                       : empty;
        };
        auto record_row = [&](int rule_idx, std::size_t na, std::size_t nb, double required, bool found, double distance, double limit,
                              int layer) {
            if (!table || rule_idx < 0 || !rules.custom || static_cast<std::size_t>(rule_idx) >= rules.custom->rules.size() ||
                required <= 0)
                return;
            int a = static_cast<int>(na), b = static_cast<int>(nb);
            const std::string &sa = net_name_of(a), &sb = net_name_of(b);
            if (sa > sb || (sa == sb && a > b)) std::swap(a, b);
            CreepageRow cand;
            cand.rule = rule_idx;
            cand.rule_name = rules.custom->rules[static_cast<std::size_t>(rule_idx)].name;
            cand.net_a = a;
            cand.net_b = b;
            cand.required = required;
            cand.found = found;
            cand.distance = distance;
            cand.limit = limit;
            cand.layer = layer;
            const auto key = std::make_tuple(rule_idx, a, b);
            auto [it, fresh] = rows.emplace(key, cand);
            if (fresh) return;
            const CreepageRow& cur = it->second;
            bool better = false;
            if (cand.found != cur.found) {
                better = cand.found;
            } else if (cand.found) {
                better = std::make_tuple(cand.distance - cand.required, cand.distance, layer_name_of(cand.layer), cand.layer) <
                         std::make_tuple(cur.distance - cur.required, cur.distance, layer_name_of(cur.layer), cur.layer);
            } else {
                better = std::make_tuple(cand.limit - cand.required, cand.limit, layer_name_of(cand.layer), cand.layer) <
                         std::make_tuple(cur.limit - cur.required, cur.limit, layer_name_of(cur.layer), cur.layer);
            }
            if (better) it->second = std::move(cand);
        };
        auto judge = [&](const Job& job, const Found& found, const Net& net) {
            const CreepSheet& sheet = sheets[job.sheet];
            const creep::Result& r = found.r;
            if (!r.found || !found.a || !found.b) {
                if (table) {
                    const int faces = static_cast<int>(sheet.layers.size());
                    Resolved res;
                    int layer = -1;
                    double value = 0;
                    auto consider = [&](const Resolved& q, int l) {
                        if (q.severity == "ignore") return;
                        const double v = q.min.value_or(0.0);
                        if (!(v > 0)) return;
                        if (v > value || (v == value && std::make_tuple(layer_name_of(l), l, q.rule) <
                                                            std::make_tuple(layer_name_of(layer), layer, res.rule))) {
                            value = v;
                            res = q;
                            layer = l;
                        }
                    };
                    if (!conditional) {
                        std::uint32_t face_mask = 0;
                        if (faces > 1) {
                            auto mark_members = [&](std::size_t c) {
                                for (const CreepCopper* m : net.members[c]) face_mask |= 1u << std::clamp(m->piece.face, 0, faces - 1);
                            };
                            if (job.floats) {
                                for (std::size_t g = 0; g < sheet.floats.size(); ++g)
                                    if (comp[nn + sheet_floats[job.sheet][g]] == comp[job.nb]) mark_members(nn + g);
                            } else {
                                mark_members(job.na);
                            }
                            mark_members(job.nb);
                        }
                        for (int f = 0; f < faces; ++f) {
                            if (faces > 1 && face_mask && !(face_mask & (1u << f))) continue;
                            const int l = sheet.layers[static_cast<std::size_t>(f)];
                            consider(creep_placeholder(static_cast<int>(job.na), static_cast<int>(job.nb), l), l);
                        }
                    } else {
                        // Resolve against the actual item rule keys present on this network, so
                        // inapplicable per-item rules (e.g. via-only rules on a track-only board)
                        // never appear in the design-review table.
                        std::vector<std::pair<int, int>> keys_a, keys_b;  // (rkey, face)
                        auto collect = [&](std::size_t c, std::vector<std::pair<int, int>>& dst) {
                            for (const CreepCopper* m : net.members[c])
                                dst.emplace_back(m->rkey, std::clamp(m->piece.face, 0, faces - 1));
                        };
                        if (job.floats) {
                            for (std::size_t g = 0; g < sheet.floats.size(); ++g)
                                if (comp[nn + sheet_floats[job.sheet][g]] == comp[job.nb]) collect(nn + g, keys_a);
                        } else {
                            collect(job.na, keys_a);
                        }
                        collect(job.nb, keys_b);
                        for (auto* ks : {&keys_a, &keys_b}) {
                            std::sort(ks->begin(), ks->end());
                            ks->erase(std::unique(ks->begin(), ks->end()), ks->end());
                        }
                        for (const auto& [ka, fa] : keys_a) {
                            for (const auto& [kb, fb] : keys_b) {
                                const int la = sheet.layers[static_cast<std::size_t>(fa)];
                                consider(creep_resolve(ka, kb, la), la);
                                const int lb = sheet.layers[static_cast<std::size_t>(fb)];
                                if (lb != la) consider(creep_resolve(ka, kb, lb), lb);
                            }
                        }
                    }
                    if (value > 0) record_row(res.rule, job.na, job.nb, value, false, 0.0, job.target, layer);
                }
                return;
            }
            const CreepCopper& wa = *found.a;
            const CreepCopper& wb = *found.b;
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
                if (queries) {
                    // Only a path that was actually found asks the conditional
                    // rule. Its two faces can have different zone answers.
                    if (wa.ref.kind == ItemKind::Zone)
                        (*queries)[{static_cast<std::size_t>(wa.ref.index), l}].push_back({wb.rkey, true});
                    if (wb.ref.kind == ItemKind::Zone)
                        (*queries)[{static_cast<std::size_t>(wb.ref.index), l}].push_back({wa.rkey, false});
                    layer = l;
                    continue;
                }
                const Resolved q = conditional ? creep_resolve(wa.rkey, wb.rkey, l)
                                               : creep_placeholder(static_cast<int>(job.na), static_cast<int>(job.nb), l);
                if (q.severity == "ignore") continue;
                if (const double v = q.min.value_or(0.0); v > value) {
                    value = v;
                    res = q;
                    layer = l;
                }
            }
            if (table && value > 0) record_row(res.rule, job.na, job.nb, value, true, r.distance, job.target, layer);
            if (value <= 0 || r.distance >= value) return;
            if (sheet.alone && on_layer.count({job.na, job.nb, layer})) return;  // already told, from the joined faces
            if (!reported.insert({ref_key(wa.ref), ref_key(wb.ref)}).second) return;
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
            if (!r.path.empty()) v.path.reserve(r.path.size() + 1);
            for (const auto& st : r.path) {
                if (v.path.empty()) v.path.push_back(st.from);
                v.path.push_back(st.to);
            }
            out.push_back(std::move(v));
            // Twice the limit and some, so that trimming costs little per finding.
            if (keep && (out.size() - before) / 2 > *keep + 32) trim();
        };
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
                        targets.emplace_back(node[jobs[k].nb], jobs[k].target);
                        which.push_back(k);
                    }
                if (!targets.empty()) {
                    std::vector<creep::Result> rs;
                    if (net.grooves) {
                        const std::size_t unsettled_before = net.grooves->unsettled();
                        for (const auto& [to, limit] : targets) rs.push_back(net.grooves->shortest(node[key.second], to, limit));
                        stats.groove_unsettled += net.grooves->unsettled() - unsettled_before;
                    } else {
                        rs = net.engine->shortest(node[key.second], targets, !kicad_mode);
                    }
                    for (std::size_t i = 0; i < which.size(); ++i) {
                        Found f;
                        f.a = witness(net, key.second, rs[i].source_piece);
                        f.b = witness(net, jobs[which[i]].nb, rs[i].target_piece);
                        f.r = std::move(rs[i]);
                        judge(jobs[which[i]], f, net);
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
                    if (floats.empty()) {
                        if (table) judge(jobs[k], Found{}, net);
                        continue;
                    }
                    std::vector<creep::Result> rs = net.engine->shortest(node[key.second], floats, true);
                    std::size_t best = rs.size();
                    for (std::size_t i = 0; i < rs.size(); ++i)
                        if (rs[i].found && (best == rs.size() || rs[i].distance < rs[best].distance)) best = i;
                    if (best == rs.size()) {
                        if (table) judge(jobs[k], Found{}, net);
                        continue;
                    }
                    Found f;
                    f.a = witness(net, floats[best].first, rs[best].target_piece);
                    f.b = witness(net, key.second, rs[best].source_piece);
                    f.r = std::move(rs[best]);
                    std::reverse(f.r.path.begin(), f.r.path.end());
                    for (auto& st : f.r.path) std::swap(st.from, st.to);
                    judge(jobs[k], f, net);
                }
            }
        }
        trim();
        if (table) {
            table->clear();
            table->reserve(rows.size());
            for (auto& [k, row] : rows) table->push_back(std::move(row));
            std::sort(table->begin(), table->end(), [&](const CreepageRow& x, const CreepageRow& y) {
                return std::make_tuple(x.rule_name, net_name_of(x.net_a), net_name_of(x.net_b), layer_name_of(x.layer), x.required,
                                       x.found, x.distance, x.limit, x.rule) <
                       std::make_tuple(y.rule_name, net_name_of(y.net_a), net_name_of(y.net_b), layer_name_of(y.layer), y.required,
                                       y.found, y.distance, y.limit, y.rule);
            });
        }
        return stats;
    }

    // Every items_not_allowed finding: the item and the keepout area, or -1 for a custom rule. KiCad
    // makes a marker for each one; the report has one finding for the item. For the exclusions.
    std::vector<std::pair<ItemRef, int>> barred;

    // The one enabled layer of a zone (or the one disabled layer, when it has no enabled one),
    // else -1.
    int zone_layer(int idx) const {
        const std::uint64_t all = board.zones[static_cast<std::size_t>(idx)].layers;
        const std::uint64_t m = all & all_layers() ? all & all_layers() : all;
        return std::popcount(m) == 1 ? lowest_layer(m) : -1;
    }

    int footprint_key(int f) {
        RuleItem it = footprint_item(static_cast<std::size_t>(f));
        if (!areas.empty()) it.area_class = area_class_of(ItemKind::Footprint, f);
        return intern(it);
    }
    // SHAPE_POLY_SET::BBoxFromCaches merges all islands on the layer.
    static BBox zone_fill_box(const Zone& zone, int layer) {
        BBox box = empty_box();
        for (const auto& f : zone.fills) {
            if (f.layer != layer || f.poly.empty()) continue;
            const auto& b = f.poly.box();
            box.minx = std::min(box.minx, b.minx);
            box.miny = std::min(box.miny, b.miny);
            box.maxx = std::max(box.maxx, b.maxx);
            box.maxy = std::max(box.maxy, b.maxy);
        }
        return box;
    }

    // KiCad 10.0.9 caches the first answer for (area, item, layer), even
    // when it is false. The other function and other selectors for the same
    // area see that answer. Observe actual calls, including short circuits
    // and operand swaps. A copy of the pour distinguishes shared rule keys.
    struct ZoneIntersections : BoardWorld {
        Checker& checker;
        std::size_t zi;
        int layer;
        RuleItem pour;
        mutable std::map<std::size_t, bool> answers;

        ZoneIntersections(Checker& c, std::size_t z, int l)
            : BoardWorld(c.world), checker(c), zi(z), layer(l),
              pour(c.rule_items.at(static_cast<std::size_t>(c.zone_key.at(z)))) {}

        bool hit(std::size_t z, bool keepout, bool remember) const {
            if (auto found = answers.find(z); found != answers.end()) return found->second;
            // Disallow has no specific layer. KiCad combines all common
            // layers for each area before it evaluates the next operand.
            const auto collides = [&](int l) { return checker.collides_area(ItemKind::Zone, static_cast<int>(zi), l, z, keepout); };
            bool result = false;
            if (layer >= 0) {
                result = collides(layer);
            } else {
                for (auto common = checker.board.zones[z].layers & pour.layers; common && !result; common &= common - 1)
                    result = collides(std::countr_zero(common));
            }
            if (remember) answers.emplace(z, result);
            return result;
        }

        bool lookup(std::size_t call, bool remember, bool on_layer = false) const {
            const bool keepout = checker.areas.calls[call].first == AreaFn::IntersectsKeepout;
            const std::uint64_t mask = (on_layer && layer >= 0) ? checker.layer_bit(layer) : pour.layers;
            for (int target : checker.call_targets[call]) {
                const auto z = static_cast<std::size_t>(target);
                if (z == zi || !(checker.board.zones[z].layers & mask)) continue;
                if (hit(z, keepout, remember)) return true;  // stop at the first matching area
            }
            return false;
        }

        std::optional<bool> area(AreaFn fn, std::string_view arg, const RuleItem& item, int l) const override {
            if (&item == &pour && (fn == AreaFn::IntersectsArea || fn == AreaFn::IntersectsKeepout)) {
                const int call = checker.areas.call(fn, arg);
                if (call >= 0) return lookup(static_cast<std::size_t>(call), true, l < 0);
            }
            return BoardWorld::area(fn, arg, item, l);
        }
    };

    // Resolve mixed calls before binding the rules. Parallel workers must
    // never race to set the first answer. Only a target shared by both
    // functions can change the precomputed layer masks.
    void share_zone_intersections(const DrcOptions& opt) {
        if (areas.calls.empty()) return;
        const bool keepouts = rules.severity(vt::kNotAllowed) != "ignore";
        std::vector<unsigned char> targets(board.zones.size());
        for (std::size_t c = 0; c < areas.calls.size(); ++c) {
            const AreaFn fn = areas.calls[c].first;
            if (fn != AreaFn::IntersectsArea && fn != AreaFn::IntersectsKeepout) continue;
            for (int z : call_targets[c]) {
                const auto i = static_cast<std::size_t>(z);
                if (fn == AreaFn::IntersectsArea) targets[i] |= 1;
                if (fn == AreaFn::IntersectsKeepout || (keepouts && board.zones[i].no_pours)) targets[i] |= 2;
            }
        }
        std::vector<std::size_t> shared;
        for (std::size_t i = 0; i < targets.size(); ++i)
            if (targets[i] == 3) shared.push_back(i);
        if (shared.empty()) return;
        const auto assertions = assertion_rules(rules, true);

        // Only replay providers that can ask one of the shared questions.
        bool thermal = false, creep = false;
        for (const auto& rule : rules.custom->rules) {
            if (!rule.not_applied.empty() || !rule.condition) continue;
            for (const auto& [fn, arg] : rule.condition->area_calls) {
                if (fn != AreaFn::IntersectsArea && fn != AreaFn::IntersectsKeepout) continue;
                const int c = areas.call(fn, arg);
                if (c < 0) continue;
                const auto& zones = call_targets[static_cast<std::size_t>(c)];
                if (std::none_of(zones.begin(), zones.end(), [&](int z) { return targets[static_cast<std::size_t>(z)] == 3; })) continue;
                for (const auto& k : rule.constraints) {
                    thermal |= k.type == Constraint::ZoneConnection || k.type == Constraint::MinSpokes || k.type == Constraint::ThermalGap;
                    creep |= k.type == Constraint::Creepage;
                }
            }
        }
        thermal &= rules.severity(vt::kStarved) != "ignore";
        creep &= opt.creepage && rules.severity(vt::kCreepage) != "ignore";
        CreepQueries paths;
        for (std::size_t zi = 0; zi < zone_key.size(); ++zi) {
            const Zone& zone = board.zones[zi];
            if (zone.rule_area || !zone.filled) continue;
            RuleItem it = rule_items.at(static_cast<std::size_t>(zone_key[zi]));
            auto masks = areas.classes.at(static_cast<std::size_t>(it.area_class));
            std::vector<std::uint64_t> any_layers;
            auto init_any_layers = [&] {
                if (!any_layers.empty()) return;
                any_layers.assign(areas.calls.size(), 0);
                const int idx = static_cast<int>(zi);
                for (std::size_t c = 0; c < areas.calls.size(); ++c) {
                    const AreaFn fn = areas.calls[c].first;
                    if (fn != AreaFn::IntersectsArea && fn != AreaFn::IntersectsKeepout) continue;
                    const bool keepout = fn == AreaFn::IntersectsKeepout;
                    for (int target : call_targets[c]) {
                        const auto z = static_cast<std::size_t>(target);
                        if (z == zi) continue;
                        const std::uint64_t common = board.zones[z].layers & zone.layers;
                        if (!common) continue;
                        if (!keepout) {
                            if (collides_area(ItemKind::Zone, idx, -1, z, false)) any_layers[c] |= common;
                        } else {
                            for (std::uint64_t r = common & ~any_layers[c]; r; r &= r - 1)
                                if (collides_area(ItemKind::Zone, idx, std::countr_zero(r), z, true))
                                    any_layers[c] |= lowest_bit(r);
                        }
                    }
                }
            };
            for (auto layers = zone.layers & all_layers(); layers; layers &= layers - 1) {
                const int layer = std::countr_zero(layers);
                const auto differs = [&](std::size_t z) {
                    if (z == zi || !(board.zones[z].layers & zone.layers)) return false;
                    const int idx = static_cast<int>(zi);
                    return collides_area(ItemKind::Zone, idx, layer, z, false) != collides_area(ItemKind::Zone, idx, layer, z, true);
                };
                if (std::none_of(shared.begin(), shared.end(), differs)) continue;
                // Ubuntu 10.0.9 asks thermal rules, assertions, clearances,
                // creepage and disallow in this order. Locate real witnesses
                // once, before binding any area classes to the resolver.
                if (creep) {
                    std::vector<Violation> discarded;
                    creepage_checks(discarded, opt.creepage_kicad, opt.creepage_kicad_groove, 0, &paths);
                    creep = false;
                }
                ZoneIntersections query(*this, zi, layer);
                if (thermal) query_thermals(query);
                if (!assertions.empty()) {
                    // ProcessAssertions evaluates the condition and, if selected,
                    // the test on the original zone. The interned key may belong
                    // to another zone with the same clearance rule inputs.
                    auto item = zone_item(zi);
                    item.area_class = it.area_class;
                    item.paths = it.paths;
                    query.pour = item;
                    const int own = item.layer == kManyLayers ? -1 : item.layer;
                    for (const auto& rule : assertions) check_assertion(rule, query, query.pour, own);
                }
                query_clearances(query);
                if (const auto path_it = paths.find({zi, layer}); path_it != paths.end()) {
                    for (const auto& call : path_it->second) {
                        const auto& other = rule_items.at(static_cast<std::size_t>(call.other_key));
                        if (call.zone_first) query_rules(query, Constraint::Creepage, query.pour, &other);
                        else query_rules(query, Constraint::Creepage, other, &query.pour);
                    }
                }
                if (keepouts) {
                    // Implicit keepout rules precede custom disallow rules.
                    for (std::size_t z : shared)
                        if (board.zones[z].no_pours && (board.zones[z].layers & layer_bit(layer)) && query.hit(z, true, true))
                            zone_overlaps.emplace(zi, z, layer);
                    if (resolver.has_disallow()) query_rules(query, Constraint::Disallow, query.pour, nullptr);
                }
                if (query.answers.empty()) continue;
                init_any_layers();
                const auto bit = layer_bit(layer);
                const auto any = std::uint64_t{1} << kAnyLayerBit;
                for (std::size_t c = 0; c < areas.calls.size(); ++c) {
                    const AreaFn fn = areas.calls[c].first;
                    if (fn != AreaFn::IntersectsArea && fn != AreaFn::IntersectsKeepout) continue;
                    auto& m = masks[c];
                    m &= ~bit;
                    if (query.lookup(c, false)) m |= bit;
                    any_layers[c] &= ~bit;
                    if (query.lookup(c, false, true)) any_layers[c] |= bit;
                    m = (m & ~any) | (any_layers[c] ? any : 0);
                }
            }
            if (masks == areas.classes[static_cast<std::size_t>(it.area_class)]) continue;
            auto unk = areas.unknowns[static_cast<std::size_t>(it.area_class)];
            it.area_class = areas.intern(std::move(masks), std::move(unk));
            zone_key[zi] = intern(it);
        }
    }

    void query_thermals(ZoneIntersections& query) {
        const auto& z = board.zones[query.zi];
        if (z.teardrop || z.net <= 0 || std::none_of(z.fills.begin(), z.fills.end(),
                [&](const auto& fill) { return fill.layer == query.layer; })) return;
        // A connection override can skip the minimum and a zero minimum
        // skips the gap. Evaluate with this pour's live cache, not the
        // independent outline and fill masks that are being replaced.
        ConstraintResolver early(rules, rules.custom.get(), query);
        for (std::size_t pi = 0; pi < board.pads.size(); ++pi) {
            if (board.pads[pi].net != z.net || !(flash.pad[pi] & layer_bit(query.layer)) ||
                !pad_box(board.pads[pi]).overlaps(outline(query.zi).box())) continue;
            thermal_rules(query.zi, pi, [&](Constraint c, int key) {
                return early.resolve(c, rule_items.at(static_cast<std::size_t>(key)), &query.pour, query.layer);
            });
        }
    }

    void query_rules(ZoneIntersections& query, Constraint type, const RuleItem& a, const RuleItem* b) {
        const bool edge = type == Constraint::EdgeClearance;
        const bool is_disallow = type == Constraint::Disallow;
        for (const auto& rule : rules.custom->rules) {
            if (!rule.not_applied.empty() || !rule.condition || !rule.condition->geometry ||
                (!rule.layers.any && (edge ? !rule.layers.copper && !rule.layers.non_copper
                                           : !(rule.layers.copper & layer_bit(query.layer))))) continue;
            for (const auto& constraint : rule.constraints) {
                if (constraint.type != type || (is_disallow && !(constraint.disallow & disallow::kZones))) continue;
                evaluate(*rule.condition, query, a, b, edge || is_disallow ? -1 : query.layer, type);
                break;
            }
        }
    }

    void query_tracks(ZoneIntersections& query, std::vector<int>& tracks) {
        if (tracks.empty()) return;
        const auto ask = [&](int i) {
            const auto key = track_key[static_cast<std::size_t>(i)];
            query_rules(query, Constraint::Clearance, rule_items.at(static_cast<std::size_t>(key)), &query.pour);
        };
        const TrackOrder::ZoneLayer zl{query.zi, query.layer};
        if (order.replay) {
            if (const auto it = order.forced.find(zl); it != order.forced.end() && !it->second.empty()) {
                const auto& prefix = it->second;
                for (int i : prefix) ask(i);
                for (int i : tracks)
                    if (std::find(prefix.begin(), prefix.end(), i) == prefix.end()) ask(i);
                return;
            }
            for (int i : tracks) ask(i);
            return;
        }

        // Try each distinct condition input from earlier provider answers.
        // Any track that writes a new cache entry can participate in races;
        // deduplicate permutations by their resulting cached answer map, and
        // fail closed if more active tracks or states exist than the bound.
        const auto earlier = query.answers;
        for (int i : tracks) ask(i);
        if (tracks.size() == 1 || query.answers == earlier) return;
        auto normal = std::move(query.answers);
        bool conflict = false;
        std::vector<int> active;
        std::map<std::size_t, bool> seen_vals;
        std::set<int> seen_keys;
        for (int i : tracks) {
            if (!seen_keys.insert(track_key[static_cast<std::size_t>(i)]).second) continue;
            query.answers = earlier;
            ask(i);
            if (query.answers == earlier) continue;
            active.push_back(i);
            for (const auto& [area, hit] : query.answers) {
                if (earlier.count(area)) continue;
                auto [it, added] = seen_vals.emplace(area, hit);
                if (!added && it->second != hit) conflict = true;
                if (const auto nit = normal.find(area); nit != normal.end() && nit->second != hit) conflict = true;
            }
        }
        if (!conflict) {
            query.answers = std::move(normal);
            return;
        }
        if (active.size() > TrackOrder::kMaxActive) {
            order.too_many = true;
            query.answers = std::move(normal);
            return;
        }
        std::sort(active.begin(), active.end());
        std::set<decltype(query.answers)> seen_states;
        seen_states.insert(normal);
        auto& list = order.candidates[zl];
        do {
            query.answers = earlier;
            for (int i : active) ask(i);
            if (!seen_states.insert(query.answers).second) continue;
            if (list.size() >= TrackOrder::kMaxStates) {
                order.too_many = true;
                break;
            }
            list.push_back(active);
        } while (std::next_permutation(active.begin(), active.end()));
        if (list.empty()) order.candidates.erase(zl);
        query.answers = std::move(normal);
    }

    void query_clearances(ZoneIntersections& query) {
        const auto zi = query.zi;
        const auto layer = query.layer;
        const auto& zone = board.zones[zi];
        const auto& pour = query.pour;
        const auto bit = layer_bit(layer);
        // The edge provider first collides the saved fill with the edge at
        // the largest clearance, then asks the rule without a layer.
        if (custom[static_cast<int>(Constraint::EdgeClearance)] && rules.severity(vt::kEdgeClearance) != "ignore") {
            const double distance = std::max(rules.edge_clearance, resolver.worst(Constraint::EdgeClearance));
            for (const auto& edge : shapes) {
                if (edge.kind != SKind::Edge) continue;
                for (const auto& f : zone.fills) {
                    if (f.poly.empty() || boxes_apart(edge.box, f.poly.box(), edge.margin, distance + 2 * kSlack)) continue;
                    CoreShape fill;
                    fill.poly = &f.poly;
                    const auto gap = closest_cores(edge, fill, distance + edge.r + 4).dist - edge.r;
                    const auto hit = kicad_int::collision(fill, edge, gap, distance);
                    if (hit ? !hit->hit : gap >= distance) continue;
                    query_rules(query, Constraint::EdgeClearance, rule_items.at(static_cast<std::size_t>(edge.rkey)), &pour);
                    break;
                }
            }
        }

        // The physical provider also tests each zone by itself, then every
        // item against the zone, before the copper clearance provider runs.
        query_rules(query, Constraint::PhysicalClearance, pour, nullptr);
        const bool holes = rules.severity(vt::kHoleClearance) != "ignore";
        const BBox& box = outline(zi).box();
        const double radius = copper_tree_clearance();
        const auto near = [&](const Shape& shape) {
            if ((shape.kind != SKind::Copper && shape.kind != SKind::Hole) || !(shape.layers & bit)) return false;
            const double pad = radius - shape.margin;
            if (!shape.box.overlaps({box.minx - pad, box.miny - pad, box.maxx + pad, box.maxy + pad})) return false;
            // A through hole can span more layers than the pad itself. Both
            // providers visit only the layers of the item.
            return (item_layers(shape.src, shape.src_index) & bit) != 0;
        };
        // testItemAgainstZones (physical) has no same-net exclusion.
        for (const auto& shape : shapes) {
            if (!near(shape)) continue;
            const auto& item = rule_items.at(static_cast<std::size_t>(shape.rkey));
            const bool bore = shape.src == ItemKind::Via ||
                              (shape.src == ItemKind::Pad && board.pads[static_cast<std::size_t>(shape.src_index)].has_hole());
            if (test_clearance) query_rules(query, Constraint::PhysicalClearance, item, &pour);
            if (holes && bore) query_rules(query, Constraint::PhysicalHoleClearance, item, &pour);
        }
        // testItemAgainstZone (copper clearance) skips both copper and hole
        // clearance for same-net or tied items. Track shapes come first, one
        // per track; test alternative track orders for shared zone queries.
        std::vector<int> tracks;
        for (std::size_t i = 0; test_clearance && i < board.tracks.size(); ++i) {
            const auto& shape = shapes[i];
            if (!near(shape)) continue;
            if (zone.net && shape.net == zone.net) continue;
            if (shape.unconnected && (tied(shape, zone.net) || tied_to_zone(shape, zone.net))) continue;
            tracks.push_back(shape.src_index);
        }
        query_tracks(query, tracks);
        for (std::size_t i = board.tracks.size(); i < shapes.size(); ++i) {
            const auto& shape = shapes[i];
            if (!near(shape)) continue;
            if (zone.net && shape.net == zone.net) continue;
            if (shape.unconnected && (tied(shape, zone.net) || tied_to_zone(shape, zone.net))) continue;
            const auto& item = rule_items.at(static_cast<std::size_t>(shape.rkey));
            const bool bore = shape.src == ItemKind::Via ||
                              (shape.src == ItemKind::Pad && board.pads[static_cast<std::size_t>(shape.src_index)].has_hole());
            if (test_clearance && shape.kind == SKind::Copper) query_rules(query, Constraint::Clearance, item, &pour);
            if (holes && bore) query_rules(query, Constraint::HoleClearance, item, &pour);
        }

        // testZonesToZones evaluates only copper clearance, before measuring
        // the gap. Board zones precede footprint zones.
        if (!test_clearance || zone.teardrop) return;
        const BBox fill = zone_fill_box(zone, layer);
        for (std::size_t i = 0; i < board.zones.size(); ++i) {
            const Zone& other = board.zones[i];
            if (other.rule_area || other.teardrop || other.net == zone.net || !(other.layers & bit)) continue;
            if (!fill.overlaps(zone_fill_box(other, layer))) continue;
            const auto& item = rule_items.at(static_cast<std::size_t>(zone_key.at(i)));
            const bool first = std::pair{zone.footprint, zi} < std::pair{other.footprint, i};
            if (first) query_rules(query, Constraint::Clearance, pour, &item);
            else query_rules(query, Constraint::Clearance, item, &pour);
        }
    }

    // Rule keys of the footprints, for the rules that test footprints.
    std::vector<int> fp_key, mask_fp_key;
    void make_footprint_keys() {
        if (fp_key.size() == board.footprints.size()) return;
        index_item_shapes();
        fp_key.resize(board.footprints.size());
        for (std::size_t f = 0; f < board.footprints.size(); ++f) fp_key[f] = footprint_key(static_cast<int>(f));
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
        if (nf == 0 || !(malformed || missing || overlap || pth || npth)) return unchecked_area_courtyards();

        std::vector<char> unchecked = area_courtyards_unchecked;
        unchecked.resize(nf, 0);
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
            if (board.footprint_at(pad.footprint) && !clearance(f, pad.footprint, side, q)) return false;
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

    // Ubuntu KiCad 10.0.9 checks copper before disallow. On macOS the
    // implicit keepouts can cache the fill result first. A custom rule
    // marks the zone origin, but a keepout marks the collision instead.
    bool zone_origin_confirmed(const Violation& v) {
        const auto& condition = rules.custom->rules.at(static_cast<std::size_t>(v.rule)).condition;
        const bool project = v.exclusion >= 0;
        if (areas.calls.empty() || (project && (!condition || !condition->geometry))) return true;
        const auto zi = static_cast<std::size_t>(v.items.front().index);
        const auto& zone = board.zones[zi];
        const auto mask = zone.teardrop ? disallow::kTracks : disallow::kZones;
        ZoneIntersections query(*this, zi, -1);
        for (std::size_t z = 0; z < board.zones.size(); ++z) {
            const auto& area = board.zones[z];
            if (area.rule_area && (zone.teardrop ? area.no_tracks : area.no_pours) && (area.layers & zone.layers))
                query.hit(z, true, true);
        }
        // Evaluate the rules without the bindings from the copper pass.
        ConstraintResolver early(rules, rules.custom.get(), query);
        const auto other = early.disallowed(query.pour, mask, zone.layers, nlayers());
        if (!other || other->severity == "ignore") return false;
        // With no matching project marker, the rule itself must exclude the finding in both orders.
        return project || other->severity == "exclusion";
    }


    // Drawings can be on layers outside the copper mask. Use their actual
    // shapes, including the strokes of a character, for area conditions.
    std::optional<bool> drawing_area(AreaFn fn, std::span<const int> targets, const RuleItem& item, const PadCopper* shape) {
        auto hits = [&](const Polygon& poly, double eps) {
            for (const auto& part : shape->parts)
                if (penetrates(core_of(*shape, part), poly, eps)) return true;
            return false;
        };
        for (int target : targets) {
            const auto i = static_cast<std::size_t>(target);
            if (fn >= AreaFn::IntersectsCourtyard) {
                const int front = board.footprints[i].back ? 1 : 0;
                for (int side = 0; side < 2; ++side) {
                    if ((fn == AreaFn::IntersectsFrontCourtyard && side != front) || (fn == AreaFn::IntersectsBackCourtyard && side == front)) continue;
                    const Courtyard& c = courtyard(i, side);
                    if (c.empty()) continue;
                    if (!shape) return std::nullopt;
                    if (hits(c.poly, kCourtyardError)) return true;
                }
                continue;
            }
            const auto& z = board.zones[i];
            if (item.layer >= kTechnicalBase) {
                if (!(z.technical & layer_bit(item.layer - kTechnicalBase))) continue;
            } else if (!(z.layers & item.layers) && std::none_of(z.tech_layers.begin(), z.tech_layers.end(),
                    [&](int l) { return kTechLayer + l == item.layer || kTechLayer + l == item.mask_layer; })) continue;
            const Polygon& area = outline(i);
            if (area.empty()) continue;
            if (!shape) return std::nullopt;
            if (fn == AreaFn::EnclosedByArea) {
                if (!shape->parts.empty() && std::all_of(shape->parts.begin(), shape->parts.end(),
                        [&](const auto& part) { return enclosed(core_of(*shape, part), area); })) return true;
            } else if (hits(area, rules.epsilon)) return true;
        }
        return false;
    }

    void keepout_checks(DrcResult& result) {
        auto& out = result.violations;
        std::vector<std::size_t> keepouts;  // board rule areas first, then footprints', as KiCad
        for (int pass = 0; pass < 2; ++pass)
            for (std::size_t z = 0; z < board.zones.size(); ++z) {
                const Zone& k = board.zones[z];
                if (!k.rule_area || (!k.layers && !k.other_layers) || (k.footprint >= 0) != (pass == 1)) continue;
                if (k.no_tracks || k.no_vias || k.no_pads || k.no_pours || k.no_footprints) keepouts.push_back(z);
            }
        const bool custom_rules = resolver.has_disallow();
        if (keepouts.empty() && !custom_rules) return;
        index_item_shapes();
        const int nl = nlayers();

        auto report = [&](ItemKind k, int idx, Vec pos, int rule, const std::string& severity, std::string label, int zone = -1) {
            if (!rules.exclusions.empty()) barred.push_back({{k, idx}, zone});
            Violation v;
            v.type = vt::kNotAllowed;
            v.layer = -1;
            if (k == ItemKind::Track) v.layer = board.tracks[static_cast<std::size_t>(idx)].layer;
            else if (k == ItemKind::Zone) v.layer = zone_layer(idx);
            else if (k == ItemKind::Footprint) v.layer = lowest_layer(item_layers(k, idx));
            else if (k == ItemKind::Graphic) v.layer = board.graphic_item(static_cast<std::size_t>(idx)).layer;
            else if (k == ItemKind::Text) v.layer = board.text_item(static_cast<std::size_t>(idx)).layer;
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
                if (!(k.layers & layer_bit(board.tracks[i].layer)) || !s.box.overlaps(A.box())) continue;
                Closest where;
                if (track_overlaps(s, A, &where)) report(ItemKind::Track, static_cast<int>(i), where.pa, -1, "", keepout_name(kz), static_cast<int>(kz));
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
                case ItemKind::Text: return text_key[i];
                case ItemKind::MaskGraphic: return mask_graphic_key[i];
                case ItemKind::Edge: return edge_key[i];
                case ItemKind::Disabled:
                case ItemKind::Outline:
                case ItemKind::EdgeText:
                case ItemKind::Board:
                    break;
                case ItemKind::Graphic: return graphic_key[i];
            }
            return 0;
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
                auto has_courtyard = [&](int side) {
                    const Courtyard& c = courtyard(static_cast<std::size_t>(idx), side);
                    return !c.empty() && (c.contours.unknown || !courtyard_region(static_cast<std::size_t>(idx), side).empty());
                };
                if (has_courtyard(0)) {
                    rule_layers |= layer_bit(0);
                    custom_layers |= ConstraintResolver::kFront;
                }
                if (has_courtyard(1)) {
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
                // KiCad makes a rule of each keepout, and skips a rule that names no enabled layer
                // (unless the keepout and target zone share a non-copper layer).
                const bool copper_ok = (z.layers & rule_layers) && (z.layers & all_layers());
                if (!copper_ok && !(k == ItemKind::Zone && z.other_layers)) continue;
                const std::uint64_t common = z.layers & layers;
                const std::uint64_t other_common =
                    k == ItemKind::Zone ? (z.other_layers & board.zones[static_cast<std::size_t>(idx)].other_layers) : 0u;
                if (!((z.layers & rule_layers) && common) && !other_common) continue;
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
                    for (std::uint64_t r = common; r && !hit; r &= r - 1) {
                        const int layer = std::countr_zero(r);
                        hit = collides_area(k, idx, layer, *kz, true) ||
                              (k == ItemKind::Zone && zone_overlaps.contains({static_cast<std::size_t>(idx), *kz, layer}));
                    }
                    if (!hit && other_common) {
                        const Zone& zn = board.zones[static_cast<std::size_t>(idx)];
                        if (zn.filled) {
                            const double eps = std::max(rules.epsilon, kFillSlack);
                            for (const auto& f : zn.other_fills)
                                if (((other_common >> f.layer) & 1u) && penetrates(f.poly, A, eps)) {
                                    hit = true;
                                    break;
                                }
                        }
                    }
                }
                missed = missed || (hit && !seen) || (!hit && ring_in_area(k, idx, common, A));
                if (hit && seen) {
                    report(k, idx, item_pos(k, idx), -1, "", keepout_name(*kz), static_cast<int>(*kz));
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
        for (std::size_t i = 0; i < board.vias.size(); ++i)
            check(ItemKind::Via, static_cast<int>(i), disallow::via_kind(board, board.vias[i]));
        for (std::size_t i = 0; i < board.pads.size(); ++i) check(ItemKind::Pad, static_cast<int>(i), disallow::kPads);
        for (std::size_t i = 0; i < board.zones.size(); ++i) {
            const Zone& z = board.zones[i];
            if (z.rule_area || (!z.layers && !z.other_layers)) continue;
            check(ItemKind::Zone, static_cast<int>(i), z.teardrop ? disallow::kTracks : disallow::kZones);
        }
        for (std::size_t i = 0; i < board.footprints.size(); ++i) check(ItemKind::Footprint, static_cast<int>(i), disallow::kFootprints);
        // Graphics and holes: only custom rules disallow them (keepouts never do).
        if (custom_rules) {
            std::uint32_t kinds = 0;
            for (const auto& rule : rules.custom->rules)
                if (rule.applied() && rule.severity != "ignore")
                    for (const auto& c : rule.constraints) kinds |= c.disallow;
            if ((kinds & (disallow::kTexts | disallow::kGraphics)) && !(board.read & reads::kDrawings) &&
                rules.severity(vt::kNotAllowed) != "ignore")
                ++result.disallow_unchecked;
            std::vector<std::optional<bool>> answers(areas.calls.size());
            auto drawing = [&](ItemKind k, int idx, RuleItem item, const PadCopper* shape) {
                bool unknown = false;
                for (std::size_t c = 0; c < answers.size(); ++c)
                    answers[c] = drawing_area(areas.calls[c].first, call_targets[c], item, shape);
                item.drawing_areas = &answers;
                item.unknown_area = &unknown;
                const auto mask = k == ItemKind::Text ? disallow::kTexts : disallow::kGraphics;
                auto r = resolver.disallowed(item, mask, item.layers, nl);
                if (unknown) ++result.disallow_unchecked;
                else if (r && r->severity != "ignore") report(k, idx, item_pos(k, idx), r->rule, r->severity, rule_label(r->rule));
            };
            if (kinds & disallow::kGraphics) {
                for (std::size_t i = 0; i < board.graphics.size(); ++i) {
                    const auto& g = board.graphics[i];
                    if (g.layer < 0) continue;
                    auto item = rule_items[static_cast<std::size_t>(graphic_key[i])];
                    item.mask_layer = g.mask_layer;
                    drawing(ItemKind::Graphic, static_cast<int>(i), item, &g.copper);
                }
                for (std::size_t i = 0; i < board.drawings.size(); ++i) {
                    const auto& g = board.drawings[i];
                    const bool barcode = g.kind == "barcode";
                    const std::size_t report_idx = board.graphics.size() + board.physical_graphics.size() + i;
                    RuleItem item;
                    item.board = &board;
                    item.index = report_idx;
                    item.type = barcode ? RuleItemType::Barcode : RuleItemType::Graphic;
                    item.net_props = !barcode;
                    item.layer = g.layer;
                    if (g.layer < nl) item.layers = layer_bit(g.layer);
                    item.footprint = g.footprint;
                    item.group = group_of(g.group, g.footprint);
                    if (!barcode) item.width = g.geom.shape == GraphicShape::Rect ? g.geom.pts[1].x - g.geom.pts[0].x : 0;
                    std::optional<PadCopper> shape;
                    if (!barcode && !answers.empty()) shape = build_graphic_copper(g.geom, rules.max_error);
                    drawing(ItemKind::Graphic, static_cast<int>(report_idx), item, shape ? &*shape : nullptr);
                }
            }
            if (kinds & disallow::kTexts) {
                for (std::size_t i = 0; i < board.texts.size() + board.extra_texts.size(); ++i) {
                    const auto& t = board.text_item(i);
                    if (t.kind == Text::Dimension || t.kind == Text::Leader || t.kind == Text::Cell) continue;
                    std::optional<PadCopper> shape;
                    if (!answers.empty()) shape = text_strokes(t);
                    drawing(ItemKind::Text, static_cast<int>(i), text_item(t), shape ? &*shape : nullptr);
                }
            }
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

    // KiCad's physical provider also looks for narrow gaps inside one outline.
    // Ignore neighbours until the change of direction reaches 160 degrees.
    void internal_clearance(const std::vector<Vec>& points, bool closed, double width, ItemRef item,
                            const Requirement& req, DrcResult& result) const {
        if (points.size() < 3 || req.value <= rules.epsilon) return;
        const std::size_t count = points.size() - (closed ? 0 : 1);
        std::vector<Shape> segments(count);
        std::vector<double> angles(count);
        std::size_t first = count;
        for (std::size_t i = 0; i < count; ++i) {
            Shape& s = segments[i];
            s.a = points[i];
            s.b = points[(i + 1) % points.size()];
            Vec d = s.b - s.a;
            if (length(d) > 2 * rules.epsilon) {
                angles[i] = std::atan2(d.y, d.x);
                first = std::min(i, first);
            } else if (i) angles[i] = angles[i - 1];
        }
        if (first == count) return;
        std::fill_n(angles.begin(), first, angles[first]);
        const double limit = req.value + width - rules.epsilon;
        auto& out = result.violations;
        const auto start = out.size();
        for (std::size_t i = 0; i < count; ++i) {
            auto near_angle = [&](std::size_t j) {
                return std::abs(std::remainder(angles[i] - angles[j], 2 * std::numbers::pi)) < 160 * std::numbers::pi / 180;
            };
            std::size_t lo = i + 1, hi = count - 1;
            while (lo < count && near_angle(lo)) ++lo;
            if (closed && lo < count) {
                if (i) hi = i - 1;
                while (hi != lo && near_angle(hi)) hi = hi ? hi - 1 : count - 1;
                if (hi < i) hi = count - 1;
            }
            for (std::size_t j = lo; j <= hi; ++j) {
                const Closest c = closest(segments[i], segments[j]);
                if (!collides(c.dist, limit, segments[i], segments[j])) continue;
                Vec pos = (c.pa + c.pb) * 0.5;
                if (out.size() > start && length(out.back().pos - pos) < 2 * req.value) {
                    if (out.back().actual <= c.dist) continue;
                    out.pop_back();
                }
                zone_violation(vt::kClearance, c.dist, req, req.layer, c, item, item, out);
                out.back().items.resize(1);
                out.back().internal_clearance = true;
            }
        }
    }

    // KiCad simplifies the whole layer first. The resulting outline order
    // decides which island supplies the segments for each pair.
    void physical_fill(const Zone& zone, ItemRef item, const Requirement& req, DrcResult& result) const {
        const double limit = req.value - rules.epsilon;
        if (limit <= 0) return;
        PolySet paths;
        for (const auto& fill : zone.fills) {
            if (fill.layer != req.layer || fill.poly.empty()) continue;
            auto& ring = paths.emplace_back().outline;
            for (Vec p : fill.poly.rings().front()) {
                if (std::abs(p.x) > kMaxCoordinate || std::abs(p.y) > kMaxCoordinate) {
                    result.physical_unchecked = true;
                    return;
                }
                ring.push_back({static_cast<std::int32_t>(p.x), static_cast<std::int32_t>(p.y)});
            }
        }
        auto points = [](const polyset::Ring& ring) {
            std::vector<Vec> out;
            out.reserve(ring.size());
            for (auto p : ring) out.push_back({static_cast<double>(p.x), static_cast<double>(p.y)});
            return out;
        };
        PolySet regions;
        try {
            regions = polyset::simplify(std::move(paths));
        } catch (const std::runtime_error&) {
            result.physical_unchecked = true;
            return;
        }
        std::vector<Polygon> island_outlines;
        for (const auto& region : regions)
            island_outlines.emplace_back(std::vector<std::vector<Vec>>{points(region.outline)});
        std::vector<std::uint32_t> near;
        for (std::size_t i = 0; i < island_outlines.size(); ++i) {
            const auto& a = island_outlines[i];
            const auto& box = a.box();
            const BBox search{box.minx - limit, box.miny - limit, box.maxx + limit, box.maxy + limit};
            for (std::size_t j = i + 1; j < island_outlines.size(); ++j) {
                const auto& b = island_outlines[j];
                if (!search.overlaps(b.box())) continue;
                for (std::size_t k = 0; k < b.edge_count(); ++k) {
                    const Vec start = b.edge_a(k), end = b.edge_b(k);
                    near.clear();
                    a.edges_near(segment_box(start, end, limit), near);
                    Closest best{};
                    best.dist = limit;
                    for (auto e : near) {
                        const auto c = closest_segments(start, end, a.edge_a(e), a.edge_b(e));
                        if (c.dist < best.dist) best = c;
                    }
                    if (best.dist >= limit) continue;
                    zone_violation(vt::kClearance, best.dist, req, req.layer, best, item, item, result.violations);
                    result.violations.back().items.resize(1);
                }
            }
            for (const auto& hole : regions[i].holes)
                internal_clearance(points(hole), true, 0, item, req, result);
        }
    }

    // zone_violation stores the lower ref_key first. Only a native shape
    // can initiate a query. For two native shapes, follow forEachGeometryItem:
    // tracks and vias in file order, board drawings, then each footprint's
    // pads, graphics and courtyard. Only pairs with a drill reach here.
    bool reverse_physical_pair(const Shape& first, const Shape& second) const {
        if (!first.layers || !second.layers) return !first.layers;
        const auto j = static_cast<std::size_t>(second.src_index);
        if (first.src == ItemKind::Track && second.src == ItemKind::Via)
            return board.vias[j].preceding_tracks <= first.src_index;
        if (first.src != ItemKind::Pad) return false;
        const int fp = board.pads[static_cast<std::size_t>(first.src_index)].footprint;
        if (second.src == ItemKind::Graphic) return board.graphic_item(j).footprint < fp;
        return second.src == ItemKind::Footprint && second.src_index < fp;
    }

    // KiCad's collidesWithArea requires the area on the tested layer for
    // ordinary items, even for a plated hole that also reaches other layers.
    // Either operand can match. Footprints and zones have separate tests.
    bool physical_area_possible(const DruRule& rule, int layer) const {
        if (!rule.condition || !rule.condition->is_named_intersection() || technical_name(layer).ends_with(".CrtYd"))
            return true;
        const auto& [fn, arg] = rule.condition->area_calls.front();
        const int call = areas.call(fn, arg);
        if (call < 0) return true;
        const auto bit = layer_bit(layer - kTechnicalBase);
        for (int z : call_targets[static_cast<std::size_t>(call)])
            if (board.zones[static_cast<std::size_t>(z)].technical & bit) return true;
        return std::ranges::any_of(board.zones, [bit](const Zone& z) { return !z.rule_area && (z.technical & bit); });
    }

    // Physical clearances apply on one layer at a time, including to items on
    // the same net. Neither the electrical minimum nor local overrides apply.
    void physical_checks(DrcResult& result) {
        constexpr auto body = Constraint::PhysicalClearance, hole = Constraint::PhysicalHoleClearance;
        if (!custom[static_cast<int>(body)] && !custom[static_cast<int>(hole)]) return;
        const int nl = static_cast<int>(board.copper_layers.size());
        // DRC_CACHE_GENERATOR uses the largest unconditional physical
        // minimum. Only if there is none does it include conditions and
        // the implicit 1 mm barcode rule.
        const bool test_body = rules.severity(vt::kClearance) != "ignore";
        const bool test_drill = rules.severity(vt::kHoleClearance) != "ignore";
        double search = 0, conditional = 1e6;
        std::map<int, double> limits;
        for (const DruRule& rule : rules.custom->rules) {
            if (!rule.applied() || !rule.physical()) continue;
            double worst = 0;
            for (const auto& k : rule.constraints)
                if (k.type == body || k.type == hole) worst = std::max(worst, k.min.value_or(0));
            if (worst <= 0) continue;
            if (rule.condition) conditional = std::max(conditional, worst);
            else search = std::max(search, worst);
            if (!board.physical_geometry) result.physical_unchecked = true;
            for (int l = 0; l < nl; ++l)
                if (rule.layers.any || ((rule.layers.copper >> l) & 1u)) limits[l] = std::max(limits[l], worst);
            if (rule.layers.any || rule.layers.non_copper)
                for (int l = kTechnicalBase; !technical_name(l).empty(); ++l) {
                    if (!rule.layers.any && std::ranges::none_of(world.layer_names(l), [&](auto name) {
                            return kicad_matches(rule.layers.source, name);
                        })) continue;
                    if (!physical_area_possible(rule, l)) continue;
                    limits[l] = std::max(limits[l], worst);
                    if ((board.unread_technical >> (l - kTechnicalBase)) & 1u) result.physical_unchecked = true;
                }
        }
        search = std::min(search > 0 ? search : conditional, static_cast<double>(std::numeric_limits<int>::max() / 3));
        std::vector<int> keys;
        for (const auto& g : board.physical_graphics) {
            RuleItem it;
            it.board = &board;
            it.index = board.graphics.size() + keys.size();
            it.type = RuleItemType::Graphic;
            it.net_props = true;
            it.layer = g.layer;
            it.footprint = g.footprint;
            it.group = group_of(g.group, g.footprint);
            it.width = g.geom.shape == GraphicShape::Rect ? g.geom.pts[1].x - g.geom.pts[0].x : 0;
            // These shapes are absent from the copper area index. Give each
            // distinct set of area answers its own constraint cache key.
            if (!areas.empty()) {
                std::vector<std::uint64_t> masks(areas.calls.size());
                for (std::size_t c = 0; c < masks.size(); ++c)
                    if (drawing_area(areas.calls[c].first, call_targets[c], it, &g.copper).value())
                        masks[c] = all_layers() | kAnyLayer;
                // A/B selectors address the zone or footprint of this pair.
                for (AreaFn fn : areas.item_calls) {
                    const bool court = fn >= AreaFn::IntersectsCourtyard;
                    const auto count = court ? board.footprints.size() : board.zones.size();
                    for (std::size_t i = 0; i < count; ++i) {
                        if (!court && board.zones[i].rule_area) continue;
                        const int target = static_cast<int>(i);
                        if (drawing_area(fn, {&target, 1}, it, &g.copper).value())
                            masks.insert(masks.end(), {AreaTable::item_key(fn, target), all_layers() | kAnyLayer});
                    }
                }
                it.area_class = areas.intern(std::move(masks));
            }
            keys.push_back(intern(it));
        }

        auto cache = make_cache();
        using Key = decltype(ref_key(ItemRef{}));
        std::set<std::pair<Key, Key>> done;
        // PCB_LAYER_ID order: F.Cu, F.Mask, B.Cu, B.Mask, In1.Cu, F.SilkS, ...
        auto layer_order = [nl](int l) {
            if (l >= kTechnicalBase) return (l - kTechnicalBase) * 2 + 1;
            return l == 0 ? 0 : l == nl - 1 ? 2 : 2 * l + 2;
        };
        std::vector<int> layers;
        for (const auto& [l, worst] : limits) layers.push_back(l);
        std::sort(layers.begin(), layers.end(), [&](int a, int b) { return layer_order(a) < layer_order(b); });
        for (int l : layers) {
            const auto name = technical_name(l);
            const bool copper = l < kTechnicalBase;
            const bool mask = name.ends_with(".Mask");
            const bool court = name.ends_with(".CrtYd");
            const bool pierced = court || mask || name.ends_with(".Paste") ||
                                 name.ends_with(".Adhes") || name.ends_with(".SilkS");
            const int side = name.starts_with("B.") ? 1 : 0;
            const auto bit = std::uint64_t{1} << (copper ? l : l - kTechnicalBase);
            const auto front = layer_bit(0), back = layer_bit(nl - 1);
            const auto outer = front | back;
            const auto face = side ? back : front;
            std::vector<Shape> physical_shapes;
            // On this grid layers == 0 means a hole or an edge that extends
            // into this layer. At least one item must be native to the layer.
            // Unflashed vias and native unflashed PTH pads already have bare-hole
            // SKind::Copper shapes in `shapes` from build_shapes().
            for (const Shape& s : shapes) {
                if (s.kind == SKind::Probe || s.kind == SKind::Edge) continue;
                const auto i = static_cast<std::size_t>(s.src_index);
                if (copper) {
                    if (s.kind == SKind::Hole && s.src == ItemKind::Pad) {
                        const Pad& pad = board.pads[i];
                        const bool native = (pad.layers & bit) != 0;
                        const bool pierces = !native && (pad.layers & outer) == outer;
                        if (!native && !pierces) continue;
                        Shape h = s;
                        h.layers = native;
                        physical_shapes.push_back(h);
                        if (pierces && pad.attr == PadAttr::PTH) {
                            h.kind = SKind::Copper;
                            physical_shapes.push_back(h);
                        }
                    } else {
                        if (!(s.layers & bit)) continue;
                        physical_shapes.push_back(s);
                    }
                } else if (pierced || (s.kind == SKind::Hole && s.src == ItemKind::Pad &&
                                        (board.pads[i].technical & bit))) {
                    // A pad can explicitly name a layer outside the board technology masks.
                    if (s.kind == SKind::Hole) {
                        const bool open_via = mask && s.src == ItemKind::Via && !board.vias[i].tented[side];
                        const bool open_pad = s.src == ItemKind::Pad && (board.pads[i].technical & bit);
                        const bool reaches = s.src == ItemKind::Pad ? ((board.pads[i].layers & face) || open_pad)
                                                                    : ((s.layers & face) != 0);
                        if (!reaches) continue;
                        Shape h = s;
                        h.layers = open_pad || open_via;
                        physical_shapes.push_back(h);
                        if (open_pad) continue;  // add its padstack shape below
                        h.kind = SKind::Copper;
                        if (s.src == ItemKind::Via) {
                            h.circle = true;
                            if (open_via) h.r = board.vias[i].size / 2;
                        }
                        physical_shapes.push_back(h);
                    } else if (s.layers & face) {
                        if (mask && s.src == ItemKind::Track && board.tracks[i].mask_width >= 0) {
                            physical_shapes.push_back(s);
                            physical_shapes.back().r = board.tracks[i].mask_width / 2;
                        } else if (mask && s.src == ItemKind::Graphic && board.graphics[i].mask_open) {
                            physical_shapes.push_back(s);
                        }
                    }
                }
            }
            for (std::size_t i = 0; i < board.pads.size(); ++i) {
                const Pad& pad = board.pads[i];
                const bool native = ((copper ? pad.layers : pad.technical) & bit) != 0;
                const bool pierces = copper && !native && pad.attr == PadAttr::NPTH && pad.has_hole() &&
                                     (pad.layers & outer) == outer;
                if (copper ? (pad.attr != PadAttr::NPTH || (!pierces && !(pad.layers & ~flash.pad[i] & bit))) : !native) continue;
                Shape s;
                s.src = ItemKind::Pad;
                s.src_index = static_cast<int>(i);
                s.rkey = pad_key[i];
                s.layers = native;
                add_parts(pad.copper_on(copper ? l : (side ? nl - 1 : 0)), s, physical_shapes);
            }
            for (std::size_t i = 0; i < keys.size(); ++i) {
                const auto& g = board.physical_graphics[i];
                if (g.layer != l && !((copper || pierced) && technical_name(g.layer) == "Edge.Cuts")) continue;
                Shape s;
                s.src = ItemKind::Graphic;
                s.src_index = static_cast<int>(board.graphics.size() + i);
                s.rkey = keys[i];
                s.layers = g.layer == l;
                add_parts(g.copper, s, physical_shapes);
            }
            if (court) {
                for (std::size_t i = 0; i < board.footprints.size(); ++i) {
                    const auto& c = courtyard(i, side);
                    if (c.first.empty()) continue;
                    RuleItem it;
                    it.type = RuleItemType::Footprint;
                    it.footprint = static_cast<int>(i);
                    it.group = board.footprints[i].group;
                    it.layers = item_layers(ItemKind::Footprint, it.footprint);
                    it.layer = lowest_layer(it.layers);
                    Shape s;
                    s.src = ItemKind::Footprint;
                    s.src_index = it.footprint;
                    s.rkey = intern(it);
                    s.layers = 1;
                    s.poly = &c.first;
                    physical_shapes.push_back(s);
                }
            }
            if (copper) {
                for (std::size_t i = 0; i < board.graphics.size(); ++i) {
                    const auto& g = board.graphics[i];
                    if (g.layer != l) continue;
                    const auto& r = resolved(body, graphic_key[i], -1, l, cache);
                    if (r.severity == "ignore" || r.min.value_or(0) <= rules.epsilon) continue;
                    const auto& p = g.geom.pts;
                    std::vector<Vec> chain;
                    if (g.geom.shape == GraphicShape::Poly) chain = p;
                    else if (g.geom.shape == GraphicShape::Curve) chain = flatten_bezier(p[0], p[1], p[2], p[3], rules.max_error);
                    else if (g.geom.shape == GraphicShape::Arc) append_outline_arc(chain, p[0], p[1], p[2], rules.max_error);
                    else continue;
                    internal_clearance(chain, g.geom.shape == GraphicShape::Poly, g.geom.width, {ItemKind::Graphic, static_cast<int>(i)},
                                       {*r.min, l, &r}, result);
                }
            }
            for (std::size_t i = 0; i < board.zones.size(); ++i) {
                const Zone& z = board.zones[i];
                if (z.rule_area || !((copper ? z.layers : z.technical) & bit)) continue;
                Shape s = zone_shape(i);
                s.layers = 1;
                if (!copper) {
                    s.poly = &outline(i);
                    if (!s.poly->empty()) physical_shapes.push_back(s);
                    continue;
                }
                const auto& r = resolved(body, s.rkey, -1, l, cache);
                if (r.severity != "ignore")
                    physical_fill(z, {ItemKind::Zone, s.src_index}, {r.min.value_or(0), l, &r}, result);
                for (const auto& f : z.fills) {
                    if (f.layer != l || f.poly.empty()) continue;
                    s.poly = &f.poly;
                    physical_shapes.push_back(s);
                }
            }
            if (physical_shapes.size() < 2) continue;
            const double margin = limits[l] / 2 + kEps;
            for (auto& s : physical_shapes) {
                // Include both tree expansions in the grid. Test the exact
                // query and stored boxes below, including their 1 nm ends.
                const double reach = copper && s.chord ? 2 * search + std::ceil(s.r) + 2 : 0;
                s.box = core_box(s, std::max(margin, reach));
            }
            std::vector<std::uint32_t> ids(physical_shapes.size());
            std::iota(ids.begin(), ids.end(), 0u);
            Grid grid(physical_shapes, ids);
            std::map<std::tuple<Key, Key, int>, std::size_t> best;
            // DRC_RTREE::QueryColliding tests the effective shapes at the
            // search distance before the provider evaluates either rule.
            // One hit admits the whole item pair, including both drill tests.
            // Zones use a separate search at the resolved distance.
            const bool filter = limits[l] > search;
            std::set<std::pair<Key, Key>> candidates;
            auto pair = [&](const Shape& a, const Shape& b, bool searching) {
                if ((!a.layers && !b.layers) || (a.kind == SKind::Hole && b.kind == SKind::Hole)) return;
                if (copper && (a.chord || b.chord)) {
                    const Shape& line = a.chord ? b : a;
                    if (line.src == ItemKind::Track && (!line.curved || line.arc.line)) {
                        // The physical provider queries from both items. It sorts
                        // by UUID only after the search finds a candidate.
                        const Track& x = board.tracks[static_cast<std::size_t>(a.src_index)];
                        const Track& y = board.tracks[static_cast<std::size_t>(b.src_index)];
                        auto reaches = [&](const Track& from, const Track& to) {
                            return chord_track_box(from, true, search).overlaps(chord_track_box(to, false, search));
                        };
                        if (!reaches(x, y) && !reaches(y, x)) return;
                    } else if (!core_box(a, margin).overlaps(core_box(b, margin))) return;
                }
                const bool zone = b.src == ItemKind::Zone;
                if (zone && !a.layers) return;
                auto ra = ref_of(a, first_edge), rb = ref_of(b, first_edge);
                auto ka = ref_key(ra), kb = ref_key(rb);
                if (kb < ka) std::swap(ka, kb);
                if (ka == kb || a.src == ItemKind::Zone) return;
                if (!zone && done.contains({ka, kb})) return;
                if (searching) {
                    if (zone || candidates.contains({ka, kb})) return;
                    // KiCad also inserts pad drills into the tree. A via
                    // contributes only its effective shape on this layer.
                    if (a.kind == SKind::Hole && (a.src != ItemKind::Pad || !b.layers)) return;
                    if (b.kind == SKind::Hole && (b.src != ItemKind::Pad || !a.layers)) return;
                    const auto ring = kicad_ring_gap(a, b, search);
                    const double gap = ring ? ring->gap : closest(a, b).dist - a.r - b.r;
                    if (collides(gap, search, a, b)) candidates.emplace(ka, kb);
                    return;
                }
                if (filter && !zone && !candidates.contains({ka, kb})) return;
                const bool drill = a.kind == SKind::Hole || b.kind == SKind::Hole;
                // Only an active check can reserve this pair for the current layer.
                if (drill ? !test_drill : !test_body) return;
                const auto& r = resolved(drill ? hole : body, a.rkey, b.rkey, l, cache);
                const double minimum = r.min.value_or(0);
                if (minimum <= 0 || r.severity == "ignore") return;
                const auto ring = kicad_ring_gap(a, b, minimum);
                const Closest c = ring ? ring->c : closest(a, b);
                double gap = ring ? ring->gap : c.dist - a.r - b.r;
                // BuildCourtyardCaches shrinks the outline by its chord error.
                if (gap > 0) {
                    if (a.src == ItemKind::Footprint) gap += kCourtyardError;
                    if (b.src == ItemKind::Footprint) gap += kCourtyardError;
                }
                std::optional<double> actual;
                if (!collides(gap, minimum, a, b, &actual)) return;
                // Both drill directions can fail as well as the body check.
                int direction = drill ? (ref_key(a.kind == SKind::Hole ? ra : rb) == ka ? 1 : 2) : 0;
                auto& out = result.violations;
                auto [it, added] = best.try_emplace({ka, kb, direction}, out.size());
                if (!added && gap >= out[it->second].gap) return;
                zone_violation(drill ? vt::kHoleClearance : vt::kClearance, gap, {minimum, l, &r}, l, c, ra, rb, out);
                if (actual) out.back().actual = *actual;
                if (drill && !zone) {
                    const bool swapped = ref_key(rb) < ref_key(ra);
                    // A positive body check orders both drill checks by UUID.
                    const auto* clearance = test_body ? &resolved(body, a.rkey, b.rkey, l, cache) : nullptr;
                    if (clearance && clearance->min.value_or(0) > 0 && clearance->severity != "ignore")
                        out.back().hole_first = (kiid(uuid_of(b)) < kiid(uuid_of(a))) != swapped;
                    else
                        out.back().hole_first = swapped ? reverse_physical_pair(b, a) : reverse_physical_pair(a, b);
                }
                if (!added) {
                    out[it->second] = std::move(out.back());
                    out.pop_back();
                }
            };
            auto visit = [&](bool searching) {
                for (std::size_t cell = 0; cell < grid.cells(); ++cell)
                    grid.pairs_in(cell, [&](auto i, auto j) { pair(physical_shapes[i], physical_shapes[j], searching); });
            };
            if (filter) visit(true);
            visit(false);
            for (const auto& [key, index] : best) done.emplace(std::get<0>(key), std::get<1>(key));
        }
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
        // None on a disabled layer, where a via's hole can be: only the outline meets that fill.
        const std::uint64_t on = (std::uint64_t{1} << f.layer) & all_layers();
        auto limit = [&](double required) { return std::max(0.0, required - rules.epsilon); };
        Requirement req;
        const char* type = nullptr;
        if (s.kind == SKind::Edge) {
            if (!parts.edge) return;
            req = requirement(Constraint::EdgeClearance, zs, &s, 0, cache, [&] { return rules.edge_clearance; });  // no layer, as above
            if (req.skip) return;
            type = vt::kEdgeClearance;
        } else if (s.kind == SKind::Copper || s.kind == SKind::Hole) {
            if (!(s.kind == SKind::Copper ? parts.zone_copper : parts.hole_clearance)) return;
            if (!(s.layers & on) || s.gone) return;
            // KiCad skips zone copper clearance for an unflashed NPTH pad (testItemAgainstZone).
            if (s.kind == SKind::Copper && s.src == ItemKind::Pad && board.pads[static_cast<std::size_t>(s.src_index)].attr == PadAttr::NPTH && s.bare_hole)
                return;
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
        if (!uniform_margins && boxes_apart(s.box, f.poly.box(), s.margin, std::max(req.value, 0.0) + 2 * kSlack)) return;
        const double lim = limit(req.value);
        Closest c;
        double gap = 0;
        const bool test_ring = s.kind == SKind::Copper || s.stroked_edge();
        if (const auto ring = test_ring ? kicad_ring_gap(s, fill, lim) : std::nullopt) {
            c = ring->c;
            gap = ring->gap;
        } else {
            c = closest_cores(s, fill, lim + s.r + (s.curved ? 4 : 2));
            gap = c.dist - s.r;
        }
        // The zone tree tests the item against the triangles of the fill.
        const auto hit = kicad_int::collision(fill, s, gap, lim);
        if (hit ? !hit->hit : gap >= lim) return;
        // KiCad only looks as far as this clearance from the item's own box, so it misses copper
        // near a bore that is wider than the pad. (It tests that box against the box of each
        // triangle of the fill, which can reach further than the triangle; one box round the
        // whole fill is used here, so a pair KiCad misses can be reported.)
        bool unreported = s.cut;
        if (!s.bored && is_round_rect_graphic(s) && !unreported) {
            const BBox k = kicad_box(s);
            if (!BBox{k.minx - lim, k.miny - lim, k.maxx + lim, k.maxy + lim}.overlaps(f.poly.box())) return;
        }
        if (s.bored && !unreported) {
            const BBox k = kicad_box(s);
            unreported = !BBox{k.minx - lim, k.miny - lim, k.maxx + lim, k.maxy + lim}.overlaps(f.poly.box());
        }
        zone_violation(type, gap, req, f.layer, c, ref_of(s, first_edge), {ItemKind::Zone, static_cast<int>(zi)}, out, unreported);
        if (hit) out.back().actual = static_cast<double>(hit->actual);
    }

    // Pours compare edges only. KiCad rounds the distance between the two
    // nearest integer points before it tests the full clearance.
    static Closest edge_distance(const Polygon& a, const Polygon& b, double limit) {
        Closest best{limit, {}, {}};
        std::vector<std::uint32_t> near;
        const BBox& bb = b.box();
        for (std::size_t i = 0; i < a.edge_count(); ++i) {
            BBox e = segment_box(a.edge_a(i), a.edge_b(i), best.dist + 2);
            if (!e.overlaps(bb)) continue;
            near.clear();
            b.edges_near(e, near);
            for (std::uint32_t j : near) {
                CoreShape x, y;
                x.a = a.edge_a(i);
                x.b = a.edge_b(i);
                y.a = b.edge_a(j);
                y.b = b.edge_b(j);
                Closest c = closest_segments(x.a, x.b, y.a, y.b);
                if (const auto d = kicad_tie(x, y, c.dist, limit)) c.dist = std::round(std::sqrt(*d));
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
                        continue;  // the same net: they may overlap (zones_intersect is its own test)
                    }
                    const Shape sa = zone_shape(za), sb = zone_shape(zb);
                    Requirement req = requirement(Constraint::Clearance, sa, &sb, on, cache, [&] {
                        return std::max({copper_clearance(a.net, b.net), a.clearance.value_or(0.0), b.clearance.value_or(0.0)});
                    });
                    if (req.skip || req.value <= 0) continue;
                    if (teardrop) {
                        // A teardrop is tested like a track: overlap counts, with the epsilon.
                        const double lim = std::max(0.0, req.value - rules.epsilon);
                        CoreShape x, y;
                        x.poly = &fills[i].second->poly;
                        y.poly = &fills[j].second->poly;
                        Closest c = closest_polygons(*x.poly, *y.poly, lim + 2);
                        const auto hit = kicad_int::collision(x, y, c.dist, lim);
                        if (hit ? !hit->hit : c.dist >= lim) continue;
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
                v.under_min = joint->angle > required && r.min && joint->angle < *r.min;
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

    // Items on copper layers that the board does not use (testDisabledLayers in KiCad's
    // drc_test_provider_misc.cpp): tracks, vias with such an end, and what the reader found
    // (Board::disabled_items). A through via, a pad and a zone never count.
    void disabled_layer_checks(std::vector<Violation>& out) const {
        auto report = [&](ItemKind k, std::size_t i, int layer, Vec pos) {
            Violation v;
            v.type = vt::kDisabledLayer;
            v.layer = layer;
            v.pos = pos;
            v.items = {{k, static_cast<int>(i)}};
            out.push_back(std::move(v));
        };
        for (std::size_t i = 0; i < board.tracks.size(); ++i)
            if (const Track& t = board.tracks[i]; board.disabled(t.layer))
                report(ItemKind::Track, i, t.layer, t.arc ? kicad_arc_center(t.a, t.mid, t.b) : t.a);
        for (std::size_t i = 0; i < board.vias.size(); ++i) {
            const Via& v = board.vias[i];
            if (v.type == ViaType::Through) continue;
            if (board.disabled(v.layer_from)) report(ItemKind::Via, i, v.layer_from, v.at);
            else if (board.disabled(v.layer_to)) report(ItemKind::Via, i, v.layer_to, v.at);
        }
        for (std::size_t i = 0; i < board.disabled_items.size(); ++i)
            report(ItemKind::Disabled, i, board.disabled_items[i].layer, board.disabled_items[i].at);
    }

    // FOOTPRINT::GetLikelyAttribute and CheckFootprintAttributes in KiCad 10.0.9.
    // A plated hole takes priority over any number of surface-mount pads.
    std::string footprint_mismatch(const Footprint& fp) const {
        const bool smd = fp.has_attribute("smd"), tht = fp.has_attribute("through_hole");
        if (!smd && !tht) return {};
        bool surface = false;
        for (int i = 0; i < fp.pad_count; ++i) {
            const Pad& p = board.pads[static_cast<std::size_t>(fp.first_pad + i)];
            // Skip fiducials, heat sinks, castellated pads and mechanical pads.
            if (p.fab_property == 2 || p.fab_property == 3 || (p.fab_property >= 5 && p.fab_property <= 7)) continue;
            if (p.attr == PadAttr::PTH) return smd ? "(expected 'Through hole'; actual 'SMD')" : "";
            if (p.attr == PadAttr::SMD && p.has_copper_layer()) surface = true;
        }
        if (!surface || !tht) return {};
        // With both bits set, KiCad reports a mismatch but GetTypeName gives SMD.
        return smd ? "(expected 'SMD'; actual 'SMD')" : "(expected 'SMD'; actual 'Through hole')";
    }

    // KiCad's drc_test_provider_footprint_checks.cpp.
    void footprint_checks(DrcResult& res, ResolveCache& cache) const {
        auto report = [&](const char* type, std::string message, Vec pos, int layer, std::vector<ItemRef> items, int part) {
            Violation v;
            v.type = type;
            v.message = std::move(message);
            v.pos = pos;
            v.layer = layer;
            v.items = std::move(items);
            v.part = part;
            res.violations.push_back(std::move(v));
        };
        // KiCad gates CheckPads on its two editable types, even for padstack_invalid.
        auto wanted = [&](const char* type) { return rules.severity(type) != "ignore"; };
        const bool pads = wanted(vt::kPadstack) || wanted(vt::kPadWithoutHole);
        for (std::size_t i = 0; i < board.pads.size(); ++i) {
            const Pad& p = board.pads[i];
            const PadFaults f = pads ? check_pad(p, rules.max_error) : PadFaults{};
            if (!pad_checks(i, res.violations, cache, res.annular_widths_unchecked) || !f.complete) ++res.pads_unchecked;
            int part = 0;
            for (const PadFault& x : f.found) report(x.type, x.message, p.at, -1, {{ItemKind::Pad, static_cast<int>(i)}}, ++part);
        }
        const bool types = wanted(vt::kFootprintTypeMismatch), groups = wanted(vt::kFootprint);
        for (std::size_t i = 0; i < board.footprints.size(); ++i) {
            const Footprint& fp = board.footprints[i];
            if (fp.pads_unread) continue;
            const ItemRef ref{ItemKind::Footprint, static_cast<int>(i)};
            const int layer = fp.back ? nlayers() - 1 : 0;
            if (types) {
                std::string msg = footprint_mismatch(fp);
                if (!msg.empty()) report(vt::kFootprintTypeMismatch, std::move(msg), fp.at, layer, {ref}, 1);
            }
            if (!fp.is_net_tie()) continue;
            if (groups) {
                // MapPadNumbersToNetTieGroups has one key per number. Repeated entries
                // cannot reach the duplicate branch in CheckNetTiePadGroups.
                std::set<std::string_view> unknown;
                for (const auto& group : fp.net_tie_groups) unknown.insert(group.begin(), group.end());
                unknown.erase("");  // a separator alone enables the check but names no pad
                for (int j = 0; j < fp.pad_count; ++j)
                    unknown.erase(board.pads[static_cast<std::size_t>(fp.first_pad + j)].number);
                int part = 0;
                for (auto number : unknown)
                    report(vt::kFootprint, "(net-tie pad group contains unknown pad number " + std::string(number) + ")",
                           fp.at, layer, {ref}, ++part);
            }
            if (!test_shorts || !fp.net_tie) continue;
            const TieShorts t = check_net_tie(board, fp, flash.pad, rules.max_error);
            if (!t.complete || fp.tie_unread) ++res.net_ties_unchecked;
            int part = 0;
            for (const TieShort& s : t.found) {
                std::vector<ItemRef> items;
                if (s.copper) {
                    ItemRef source = *s.copper;
                    if (source.kind == ItemKind::Graphic)
                        source.index = board.net_tie_copper[static_cast<std::size_t>(source.index)].graphic;
                    items.push_back(source);
                }
                items.push_back({ItemKind::Pad, s.first_pad});
                items.push_back({ItemKind::Pad, s.pad});
                report(vt::kShorting, "net-tie copper joins pads that no net-tie group allows", s.pos, s.layer, std::move(items), ++part);
            }
        }
    }

    // DRC_RTREE::CheckColliding uses the cross section at the nearest points
    // of straight tracks and at the midpoints of clipped arcs. Zones are absent
    // from this tree. A pad that either track exits does not block the pair.
    bool gap_blocked(int pi, int ni, const Coupling& part, const BroadPhase& bp, DrcResult& result) const {
        const auto& p = board.tracks[pi];
        const auto& n = board.tracks[ni];
        CoreShape probe;
        probe.a = part.n;
        probe.b = part.p;
        const BBox box = segment_box(probe.a, probe.b, 0);
        bool blocked = false, unsure = false;
        auto check_shape = [&](std::uint32_t idx) {
            if (blocked) return;
            const Shape& s = shapes[idx];
            if (s.kind != SKind::Copper || !(s.layers & span_mask(p.layer, p.layer))) return;
            const int id = s.src_index;
            if (s.src == ItemKind::Track && (id == pi || id == ni)) return;
            if (s.src == ItemKind::Track || s.src == ItemKind::Via) {
                if (p.arc) {
                    if (s.net == flash.track_net[pi] || s.net == flash.track_net[ni]) return;
                } else if (std::any_of(part.ends.begin(), part.ends.end(), [&](Vec at) {
                    return s.src == ItemKind::Via ? length(board.vias[id].at - at) <= std::trunc(board.vias[id].widest() / 2)
                                                  : track_hits(board.tracks[id], at);
                })) return;
            }
            if (!overlap(probe, s.src == ItemKind::Track ? track_shape(board.tracks[id]) : static_cast<const CoreShape&>(s))) return;
            if (s.src == ItemKind::Pad) {
                auto hit = [&](Vec at) {
                    const auto answer = pad_hit(board.pads[id], {std::llround(at.x), std::llround(at.y)}, rules.max_error);
                    if (answer == PadHit::Unsure) unsure = true;
                    return answer == PadHit::Yes;
                };
                if (hit(p.a) != hit(p.b) || hit(n.a) != hit(n.b)) return;
            }
            blocked = true;
        };
        bp.fine.each_near(box, check_shape);
        if (!blocked) bp.coarse.each_near(box, check_shape);
        if (unsure) ++result.pair_gaps_unchecked;
        return blocked || unsure;
    }

    void diff_pair_checks(const BroadPhase& bp, DrcResult& result) const {
        const bool check_gap = rules.severity(vt::kDiffPairGap) != "ignore";
        const bool check_length = resolver.has_custom(Constraint::DiffPairUncoupled) &&
                                  (check_gap || rules.severity(vt::kDiffPairUncoupled) != "ignore");
        if (!check_gap && !check_length) return;
        ResolveCache cache = make_cache();
        struct Side {
            std::vector<int> tracks;
            std::vector<ItemRef> witnesses;
            bool named = false;
        };
        struct Set {
            Resolved gap, uncoupled;
            int first_net = 0;
            Side positive, negative;
        };
        // KiCad inserts an item after each applicable constraint. With a
        // named gap rule, DIFF_PAIR_KEY groups by the uncoupled rule name.
        // With an empty gap name, it groups all rules for the pair. Keep
        // the first rule even when it has no maximum.
        std::map<std::tuple<int, bool, std::string>, Set> sets;
        const int nl = nlayers();
        auto collect = [&](int net, int item, int layer, ItemRef ref) {
            if (net <= 0 || partner[net] < 0 || layer < 0 || layer >= nl) return;
            std::string other, base;
            const bool positive = match_dp_suffix(board.nets[net], other, base) > 0;
            const auto& gap = resolved(Constraint::DiffPairGap, item, -1, layer, cache);
            const bool has_gap = gap.severity != "ignore";
            const bool named_gap = has_gap && (gap.rule < 0
                ? (gap.profile || rules.has_diff_pair_gap_rule(board.nets[net]) || rules.min_clearance > 0)
                : !rules.custom->rules[gap.rule].name.empty());
            auto add = [&](const std::string& name, const Resolved& limit) {
                const int key = positive ? net : partner[net];
                auto [it, fresh] = sets.try_emplace(std::make_tuple(key, named_gap, name));
                auto& set = it->second;
                if (fresh) {
                    if (has_gap) set.gap = gap;
                    set.first_net = net;
                    set.uncoupled = limit;
                }
                Side& side = positive ? set.positive : set.negative;
                // Vias and tuning patterns can select a rule and serve as
                // witnesses. Only other tracks and arcs add to the length.
                if (set.uncoupled.max) {
                    if (side.witnesses.size() < 2) side.witnesses.push_back(ref);
                    side.named |= names_route_item(vt::kDiffPairUncoupled, ref);
                }
                if (ref.kind == ItemKind::Track) {
                    const int group = board.tracks[ref.index].group;
                    if (static_cast<std::size_t>(group) >= board.groups.size() || !board.groups[group].tuning) side.tracks.push_back(ref.index);
                }
            };
            if (has_gap && (check_gap || !named_gap)) add("", {});
            // An unnamed gap already put this item in the only set for
            // the pair. KiCad's set of pointers cannot contain it twice.
            if (!check_length || (has_gap && !named_gap)) return;
            const auto& limit = resolved(Constraint::DiffPairUncoupled, item, -1, layer, cache);
            if (limit.rule < 0 || limit.severity == "ignore") return;
            const auto& name = rules.custom->rules[limit.rule].name;
            if (!has_gap || !name.empty()) add(has_gap ? name : "", limit);
        };
        std::size_t via = 0;
        for (std::size_t i = 0; i <= board.tracks.size(); ++i) {
            while (via < board.vias.size() && board.vias[via].preceding_tracks <= static_cast<int>(i)) {
                collect(flash.via_net[via], via_key[via], board.vias[via].layer_from, {ItemKind::Via, static_cast<int>(via)});
                ++via;
            }
            if (i < board.tracks.size())
                collect(flash.track_net[i], track_key[i], board.tracks[i].layer, {ItemKind::Track, static_cast<int>(i)});
        }

        for (const auto& entry : sets) {
            const Set& set = entry.second;
            const auto& limit = set.uncoupled;
            if (limit.rule >= 0 && (!limit.max || *limit.max < 0)) continue;
            const auto unchecked = result.pair_gaps_unchecked;
            const auto before = result.violations.size();
            double coupled = 0;
            for (int pi : set.positive.tracks) {
                const auto& p = board.tracks[pi];
                for (int ni : set.negative.tracks) {
                    const auto& n = board.tracks[ni];
                    if (p.layer != n.layer || p.arc != n.arc) continue;
                    if (!joint_in_reach(p) || !joint_in_reach(n)) {
                        ++result.pair_gaps_unchecked;
                        continue;
                    }
                    const auto part = coupled_tracks(p, n);
                    if (!part) continue;
                    const double gap = part->gap;
                    const bool low = set.gap.min && *set.gap.min >= 0 && gap < *set.gap.min - rules.epsilon;
                    const bool high = set.gap.max && *set.gap.max >= 0 && gap > *set.gap.max + rules.epsilon;
                    if (!low && !high) {
                        if (limit.max && !gap_blocked(pi, ni, *part, bp, result)) coupled += part->length;
                        continue;
                    }
                    if (!check_gap) continue;
                    // Recheck the two actual items. This comparison has no
                    // epsilon. The first rule still names and rates the finding.
                    const auto& pair = resolved(Constraint::DiffPairGap, track_key[pi], track_key[ni], p.layer, cache);
                    const bool below = low && pair.min && *pair.min >= 0 && gap < *pair.min;
                    const bool above = high && pair.max && *pair.max >= 0 && gap > *pair.max;
                    if ((!below && !above) || gap_blocked(pi, ni, *part, bp, result)) continue;
                    Violation v;
                    v.type = vt::kDiffPairGap;
                    v.gap = v.actual = gap;
                    v.required = below ? *pair.min : *pair.max;
                    v.layer = p.layer;
                    v.pos = n.arc ? n.mid : Vec{std::trunc((n.a.x + n.b.x) / 2), std::trunc((n.a.y + n.b.y) / 2)};
                    v.items = {{ItemKind::Track, pi}, {ItemKind::Track, ni}};
                    v.rule = set.gap.rule;
                    v.rule_severity = set.gap.severity;
                    if (set.gap.profile) {
                        v.rule_label = "tuning profile '" + set.gap.profile->name + "'";
                    } else if (v.rule < 0 && rules.has_diff_pair_gap_rule(board.nets[set.first_net])) {
                        std::string source = "Default";
                        for (const auto& name : world.net_classes(set.first_net)) {
                            auto it = rules.classes.find(name);
                            if (it != rules.classes.end() && it->second.diff_pair_gap) {
                                source = name;
                                break;
                            }
                        }
                        v.rule_label = "netclass '" + source + "' (diff pair)";
                    }
                    result.violations.push_back(std::move(v));
                }
            }
            if (!limit.max) continue;
            const auto actual = uncoupled_length(board, set.positive.tracks, set.negative.tracks, coupled);
            if (!actual || unchecked != result.pair_gaps_unchecked) {
                ++result.pair_lengths_unchecked;
                result.violations.resize(before);
                continue;
            }
            // Unread copper can only reduce the coupled length. Keep any
            // proven violation and mark the measurement incomplete.
            if (coupled > 0 && board.unread_copper > 0) ++result.pair_lengths_unchecked;
            // The length test has no epsilon. KiCad repeats the gap reports
            // for this set only when the uncoupled length exceeds the limit.
            if (*actual <= *limit.max) {
                result.violations.resize(before);
                continue;
            }
            Violation v;
            v.type = vt::kDiffPairUncoupled;
            v.actual = v.gap = *actual;
            v.required = *limit.max;
            v.rule = limit.rule;
            v.rule_severity = limit.severity;
            // KiCad shows the first item of each polarity in pointer order.
            // Use file order for a stable choice. If only one side has items,
            // show up to two on that side and put the marker on the first.
            const auto& p = set.positive.witnesses;
            const auto& n = set.negative.witnesses;
            if (p.empty() || n.empty()) v.items = p.empty() ? n : p;
            else v.items = {p.front(), n.front()};
            if ((p.size() > 1 || n.size() > 1) && (set.positive.named || set.negative.named))
                v.exclusion = Violation::kUnconfirmed;
            const ItemRef marker = n.empty() ? p.front() : n.front();
            if (marker.kind == ItemKind::Via) {
                v.pos = board.vias[marker.index].at;
                v.layer = board.vias[marker.index].layer_from;
            } else {
                const auto& track = board.tracks[marker.index];
                v.pos = track.arc ? track.geom.c : track.a;
                v.layer = track.layer;
            }
            result.violations.push_back(std::move(v));
        }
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

    // Clipper can store larger coordinates than KiCad. Do not move an
    // opening to a different place if its outline is outside KiCad's range.
    static std::int32_t mask_nm(double v) {
        const double n = std::round(v);
        if (!(n >= std::numeric_limits<std::int32_t>::min() && n <= std::numeric_limits<std::int32_t>::max()))
            throw std::overflow_error("mask geometry outside the KiCad range");
        return static_cast<std::int32_t>(n);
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
        const auto* parent = board.footprint_at(fp);
        return parent && parent->has_attribute("allow_soldermask_bridges");
    }

    bool mask_tie(const MaskPart& a, const MaskPart& b) const {
        const auto* fp = board.footprint_at(a.footprint);
        if (!fp || !fp->is_net_tie()) return false;
        if (b.unconnected || b.src == ItemKind::MaskGraphic) return true;
        if (a.src == ItemKind::Graphic) return tied(a, b.net);
        const Pad* pad = pad_of(a);
        if (!pad) return false;
        const int group = fp->net_tie_group(pad->number);
        if (group < 0) return false;
        for (int i = fp->first_pad; i < fp->first_pad + fp->pad_count; ++i) {
            const auto& p = board.pads[static_cast<std::size_t>(i)];
            if (p.net == b.net && fp->net_tie_group(p.number) == group) return true;
        }
        return false;
    }

    bool mask_exempt(const MaskPart& a, const MaskPart& b) const {
        if (a.footprint == b.footprint && board.footprint_at(a.footprint)) {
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
        if (other.rect)
            if (const auto hit = kicad_int::collision(a, b, gap, limit)) return hit->hit;
        if (gap <= kTouch) return true;
        return (other.circle || other.rect || other.curved) && gap < std::abs(limit);
    }

    // KiCad 10.0.9's GetSolderMaskExpansion() for pads, vias, tracks and graphics:
    // local item override beats footprint override, which beats custom rules, which beat board
    // setup. A custom rule matching a pad (or its footprint) without (opt ...) yields 0; a via,
    // track or graphic rule without (opt ...) falls back to the board default.
    double pad_mask_expansion(std::size_t idx, int cu_layer, int eval_mask_layer, ResolveCache& cache) const {
        const Pad& p = board.pads[idx];
        if (!p.names_copper()) return 0;
        const auto* parent = board.footprint_at(p.footprint);
        double val = parent ? p.effective_mask_margin : p.local_mask_margin.value_or(board.mask_margin);
        if (custom[static_cast<int>(Constraint::SolderMaskExpansion)] && !p.local_mask_margin && !(parent && parent->mask_margin)) {
            const Resolved& r = resolved(Constraint::SolderMaskExpansion, pad_key[idx], -1, eval_mask_layer, cache);
            if (r.rule >= 0) {
                val = r.opt.value_or(0.0);
            } else if (parent) {
                const Resolved& fr = resolved(Constraint::SolderMaskExpansion, mask_fp_key[static_cast<std::size_t>(p.footprint)], -1,
                                              eval_mask_layer, cache);
                if (fr.rule >= 0) val = fr.opt.value_or(0.0);
            }
        }
        const Vec size = p.copper_on(cu_layer).size;
        return std::max(val, -half_of(std::min(size.x, size.y)));
    }

    // KiCad 10.0.9's m_largestClearance in DRC_TEST_PROVIDER_SOLDER_MASK::Run():
    // pads are polled with PADSTACK::ALL_LAYERS (F_Cu -> F_Mask), so a B.Mask-only
    // solder_mask_expansion rule does not widen the R-tree search box.
    double mask_largest_clearance(int front_eval_mask_layer, ResolveCache& cache) const {
        const bool has_sme = custom[static_cast<int>(Constraint::SolderMaskExpansion)];
        double best = std::max(0.0, has_sme ? board.local_shape_mask_margin : board.shape_mask_margin);
        for (std::size_t i = 0; i < board.pads.size(); ++i)
            best = std::max(best, pad_mask_expansion(i, 0, front_eval_mask_layer, cache));
        for (std::size_t i = 0; i < board.graphics.size(); ++i)
            best = std::max(best, graphic_mask_expansion(board.graphics[i], graphic_key[i], cache));
        for (std::size_t i = 0; i < board.mask_graphics.size(); ++i)
            best = std::max(best, graphic_mask_expansion(board.mask_graphics[i], mask_graphic_key[i], cache));
        if (has_sme) {
            for (std::size_t i = 0; i < board.surface.size(); ++i)
                best = std::max(best, graphic_mask_expansion(board.surface[i], surface_graphic_key[i], cache));
            for (std::size_t i = 0; i < board.other_graphics.size(); ++i) {
                const auto& g = board.other_graphics[i];
                const auto& r = resolved(Constraint::SolderMaskExpansion, other_graphic_key[i], -1, g.layer, cache);
                best = std::max(best, r.opt.value_or(board.mask_margin));
            }
        }
        for (std::size_t i = 0; i < board.tracks.size(); ++i)
            best = std::max(best, track_mask_expansion(i, cache));
        for (std::size_t i = 0; i < board.vias.size(); ++i)
            best = std::max(best, via_mask_expansion(i, cache));
        best = 2 * best + board.mask_min_width;
        best = std::max(best, rules.mask_to_copper);
        // KiCad folds QueryWorstConstraint(SILK_CLEARANCE_CONSTRAINT) across board
        // settings and all custom rules (including ignore), without EvalRules clamping.
        double silk = rules.silk_clearance;
        if (rules.custom && rules.custom->errors.empty()) {
            for (const auto& r : rules.custom->rules)
                for (const auto& k : r.constraints)
                    if (k.type == Constraint::SilkClearance && k.min) silk = std::max(silk, *k.min);
        }
        return std::max({0.0, best, silk});
    }

    double via_mask_expansion(std::size_t idx, ResolveCache& cache) const {
        const Via& v = board.vias[idx];
        double val = board.mask_margin;
        if (custom[static_cast<int>(Constraint::SolderMaskExpansion)]) {
            const Resolved& r = resolved(Constraint::SolderMaskExpansion, via_key[idx], -1, v.layer_from, cache);
            if (r.opt) val = *r.opt;
        }
        return std::max(val, -half_of(v.size));
    }

    double track_mask_expansion(std::size_t idx, ResolveCache& cache) const {
        const Track& t = board.tracks[idx];
        double val = t.local_mask_margin.value_or(board.mask_margin);
        if (custom[static_cast<int>(Constraint::SolderMaskExpansion)] && !t.local_mask_margin) {
            const Resolved& r = resolved(Constraint::SolderMaskExpansion, track_key[idx], -1, t.layer, cache);
            if (r.opt) val = *r.opt;
        }
        return std::max(val, -half_of(t.width));
    }

    double graphic_mask_expansion(const CopperGraphic& g, int rkey, ResolveCache& cache) const {
        double val = g.local_mask_margin.value_or(board.mask_margin);
        if (custom[static_cast<int>(Constraint::SolderMaskExpansion)] && !g.local_mask_margin) {
            const Resolved& r = resolved(Constraint::SolderMaskExpansion, rkey, -1, g.layer, cache);
            if (r.opt) val = *r.opt;
        }
        return g.geom.filled ? val : std::max(val, -half_of(g.geom.width));
    }

    bool bridged_mask_ignored(const MaskPart& part, int eval_layer, ResolveCache& cache) const {
        const auto idx = static_cast<std::size_t>(part.src_index);
        int key = -1;
        switch (part.src) {
            case ItemKind::Track: key = track_key[idx]; break;
            case ItemKind::Via: key = via_key[idx]; break;
            case ItemKind::Pad: key = pad_key[idx]; break;
            case ItemKind::Graphic: key = graphic_key[idx]; break;
            case ItemKind::MaskGraphic: key = mask_graphic_key[idx]; break;
            case ItemKind::Text:
                if (text_key[idx] >= 0) {
                    key = text_key[idx];
                    break;
                }
                return resolver.resolve(Constraint::BridgedMask, text_item(board.texts[idx]), nullptr, eval_layer).severity == "ignore";
            case ItemKind::Zone:
            case ItemKind::Edge:
            case ItemKind::Disabled:
            case ItemKind::Outline:
            case ItemKind::EdgeText:
            case ItemKind::Board:
            case ItemKind::Footprint: return false;
        }
        return resolved(Constraint::BridgedMask, key, -1, eval_layer, cache).severity == "ignore";
    }

    void mask_checks(bool back, bool all_tracks, std::vector<Violation>& out, ResolveCache& cache) const {
        if (!nlayers() || rules.severity(vt::kMaskBridge) == "ignore") return;
        const int layer = back ? nlayers() - 1 : 0;
        const auto bit = layer_bit(layer);
        const std::string_view name = back ? "B.Mask" : "F.Mask";
        int mask_layer = -1;
        for (std::size_t i = 0; i < board.tech_layers.size(); ++i)
            if (board.tech_layers[i].first == name) mask_layer = kTechLayer + static_cast<int>(i);
        const int eval_mask_layer = mask_layer >= 0 ? mask_layer : kTechLayer + static_cast<int>(board.tech_layers.size());

        std::vector<MaskPart> openings;
        openings.reserve(board.pads.size());
        // Pads use their mask-side shape even on a layer with no flashed copper.
        auto add = [&](MaskPart s, const PadCopper& c) {
            for (const auto& part : c.parts) {
                static_cast<CoreShape&>(s) = core_of(c, part);
                openings.push_back(s);
            }
        };
        auto set_pad = [&](MaskPart& s, std::size_t idx) {
            const Pad& p = board.pads[idx];
            s.footprint = board.footprint_at(p.footprint) ? p.footprint : -1;
            s.expansion = pad_mask_expansion(idx, layer, eval_mask_layer, cache);
            s.simple = !p.names_copper() || (p.free && p.net > 0 &&
                    short_net_name(world.net_name(p.net)).starts_with("unconnected-("));
        };
        for (std::size_t i = 0; i < board.pads.size(); ++i) {
            const Pad& p = board.pads[i];
            if (!p.mask[back] || bare_npth(p)) continue;
            MaskPart s;
            s.src = ItemKind::Pad;
            s.src_index = static_cast<int>(i);
            s.net = p.net;
            s.layers = p.layers;
            set_pad(s, i);
            add(s, p.copper_on(layer));
        }
        for (std::size_t i = 0; i < board.mask_graphics.size(); ++i) {
            const auto& g = board.mask_graphics[i];
            if (g.layer != mask_layer) continue;
            MaskPart s;
            s.src = ItemKind::MaskGraphic;
            s.src_index = static_cast<int>(i);
            s.simple = true;
            s.expansion = graphic_mask_expansion(g, mask_graphic_key[i], cache);
            s.footprint = g.footprint;
            add(s, g.copper);
        }
        for (std::size_t i = 0; i < board.texts.size(); ++i) {
            const auto& t = board.texts[i];
            // KiCad's DRC_RTREE::Insert (drc_rtree.h:115) skips invisible PCB_FIELD_T
            // (hidden property and fp_text), but includes PCB_TEXTBOX_T and PCB_TEXT_T.
            if (t.layer != mask_layer || (t.hidden && t.kind != Text::Box)) continue;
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

        // testMaskBridges uses IsOnLayer for both openings and bare copper.
        // With a disabled inner end, GetLayerSet can also put the via's
        // hole on B.Cu even though its drill span stops before that face.
        auto on_face = [&](const Shape& s) {
            return s.kind == SKind::Copper && (s.layers & bit) &&
                   (s.src != ItemKind::Via || (board.vias[static_cast<std::size_t>(s.src_index)].span & bit));
        };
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
            if (s.src == ItemKind::Pad) set_pad(s, i);
            if (s.src == ItemKind::Graphic) {
                s.footprint = board.graphics[i].footprint;
                s.expansion = graphic_mask_expansion(board.graphics[i], graphic_key[i], cache);
            }
            if (s.src == ItemKind::Text) s.footprint = board.texts[i].footprint;
            return s;
        };
        for (const Shape& shape : shapes) {
            if (!on_face(shape) || shape.src == ItemKind::Pad || !open(shape)) continue;
            MaskPart s = copper(shape);
            const auto i = static_cast<std::size_t>(s.src_index);
            if (s.src == ItemKind::Via) {
                s.r = half_of(board.vias[i].size);
                s.expansion = via_mask_expansion(i, cache);
            }
            if (s.src == ItemKind::Track) s.r += track_mask_expansion(i, cache);
            openings.push_back(s);
        }
        if (openings.empty()) return;
        int front_mask = back ? -1 : mask_layer;
        if (back) {
            for (std::size_t i = 0; i < board.tech_layers.size(); ++i)
                if (board.tech_layers[i].first == "F.Mask") front_mask = kTechLayer + static_cast<int>(i);
        }
        const int front_eval = front_mask >= 0 ? front_mask : kTechLayer + static_cast<int>(board.tech_layers.size());
        const double mask_reach = mask_largest_clearance(front_eval, cache);

        for (auto& s : openings) s.box = core_box(s, std::max(0.0, s.expansion) + kEps);
        Grid grid(openings);
        Exposures exposed;
        auto query = [&](const MaskPart& a, bool aperture) {
            const double width = aperture ? board.mask_min_width : rules.mask_to_copper;
            const double search = a.src == ItemKind::Zone ? std::max(0.0, a.expansion + width) : mask_reach;
            auto box = core_box(a, search + kEps);
            if (!aperture && a.bored) {
                // QueryColliding grows both the item's nominal box and the indexed
                // opening. Only the subsequent copper collision uses the bore.
                const auto v = kicad_box(a);
                const double grow = 2 * search;
                // PCB_VIA::GetBoundingBox adds 1 nm to each dimension.
                // PAD::GetBoundingBox merges the shape and hole boxes as they are.
                const double end = grow + (a.src == ItemKind::Via ? 1 : 0);
                box = {v.minx - grow, v.miny - grow, v.maxx + end, v.maxy + end};
            }
            grid.each_cell(box, [&](std::size_t cell) {
                for (auto i = grid.begin(cell); i != grid.end(cell); ++i) {
                    const auto& b = openings[*i];
                    if (!box.overlaps(b.box) || (a.net > 0 && a.net == b.net)) continue;
                    if (aperture && ref_key(a.ref()) >= ref_key(b.ref())) continue;
                    if (grid.cell_of(std::max(box.minx, b.box.minx), std::max(box.miny, b.box.miny)) != cell) continue;
                    if (a.src != ItemKind::Zone && mask_exempt(a, b)) continue;
                    if (a.src != ItemKind::Zone && !box.overlaps(core_box(b, 0))) continue;
                    const double limit = width + a.expansion + b.expansion;
                    if (a.src == ItemKind::Zone && limit < 0 && !box_hits_polygon(shrink_box(core_box(b, 0), limit), *a.poly)) continue;
                    const auto ring = kicad_ring_gap(a, b, limit);
                    const double reach =
                        std::max(limit < 0 ? std::abs(limit) : limit, a.src != ItemKind::Zone ? mask_reach : 0.0) + a.r + b.r + 2;
                    const auto c = ring ? ring->c : closest_cores(a, b, reach);
                    const double gap = ring ? ring->gap : c.dist - a.r - b.r;
                    // DRC_RTREE::QueryColliding tests refShape->Collide(otherShape, m_largestClearance)
                    // before the visitor checks the per-pair clearance (positive or negative).
                    // An arc stroke can pass a rectangle side. KiCad measures
                    // the distance back to that side even for a negative gap.
                    const bool arc_rect = (a.curved && b.rect && !b.r) || (b.curved && a.rect && !a.r);
                    if (a.src != ItemKind::Zone) {
                        const auto qring = kicad_ring_gap(a, b, mask_reach);
                        const double qgap = qring ? qring->gap
                                                  : (ring ? closest_cores(a, b, mask_reach + a.r + b.r + 2).dist - a.r - b.r : gap);
                        if ((arc_rect || qgap >= mask_reach - 2) && !collides(qgap, mask_reach, a, b)) continue;
                    }
                    // A large margin can exceed the range of a squared distance.
                    if (limit < 0) {
                        if (!mask_collides_negative(a, b, limit, gap, c)) continue;
                    } else if ((arc_rect || gap >= limit - 2) && !collides(gap, limit, a, b)) {
                        continue;
                    }
                    if (a.src != ItemKind::Zone && custom[static_cast<int>(Constraint::BridgedMask)]) {
                        const bool a_ign = bridged_mask_ignored(a, aperture ? eval_mask_layer : layer, cache);
                        const bool b_ign = bridged_mask_ignored(b, eval_mask_layer, cache);
                        if ((a.simple && a_ign) || (b.simple && b_ign) || (a_ign && b_ign)) continue;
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
                    // KiCad visits each pair once. Either aperture can be the
                    // target. For bare copper only b is the aperture.
                    if (a.src != ItemKind::Zone && (mask_allowed(b.footprint) || (aperture && mask_allowed(a.footprint)))) continue;
                    Violation v;
                    v.type = vt::kMaskBridge;
                    v.pos = pos;
                    v.layer = a.src == ItemKind::Zone ? layer : mask_layer;
                    v.actual = std::max(0.0, gap);
                    v.gap = gap;
                    v.required = limit;
                    v.items = {a.ref(), b.ref()};
                    // A bare copper item always starts the search. Its ID comes first in an exclusion.
                    if (aperture && ref_key(v.items[1]) < ref_key(v.items[0])) std::swap(v.items[0], v.items[1]);
                    out.push_back(std::move(v));
                }
            });
        };
        for (const auto& s : openings) query(s, true);
        // GetEffectiveShape on the copper layer returns the bore alone.
        // The nominal shape (cut) still supplies the mask opening above.
        for (const Shape& s : shapes)
            if (on_face(s) && !s.cut && !open(s)) query(copper(s), false);
        // KiCad skips a bare NPTH as an aperture but still tests its pad
        // shape against other apertures on the copper layers it names.
        for (std::size_t i = 0; i < board.pads.size(); ++i) {
            const auto& p = board.pads[i];
            if (!(p.layers & bit) || (flash.pad[i] & bit) || p.bores.on(layer) || !bare_npth(p)) continue;
            MaskPart s;
            s.src = ItemKind::Pad;
            s.src_index = static_cast<int>(i);
            s.layers = p.layers;
            set_pad(s, i);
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

    static polyset::Point to_ps_pt(Vec v) {
        return {mask_nm(v.x), mask_nm(v.y)};
    }

    // DRC_TEST_PROVIDER_SOLDER_MASK uses the project tolerance and ERROR_OUTSIDE.
    static polyset::CurveOptions mask_options(int error) { return {error, polyset::ErrorSide::Outside}; }

    static void append_mask_circle(PolySet& out, Vec centre, int radius, int error,
                                   int minimum = 8, bool allow_negative = false) {
        if (!radius || (radius < 0 && !allow_negative)) return;
        auto opt = mask_options(error);
        if (radius < 0) {
            // KiCad adds the positive outside correction even to a negative radius.
            // Its eight vertices rotate by half a turn, which leaves the ring unchanged.
            radius = mask_nm(-double(radius) - polyset::curve::correction(radius, 8));
            opt = {radius, polyset::ErrorSide::Inside};
        }
        out.push_back({polyset::circle(to_ps_pt(centre), radius, opt, minimum), {}});
    }

    static void append_mask_oval(PolySet& out, Vec a, Vec b, int half_width, int error, int minimum = 8) {
        if (half_width <= 0) return;
        if (a.x == b.x && a.y == b.y) return append_mask_circle(out, a, half_width, error, minimum);
        for (auto& part : polyset::oval(to_ps_pt(a), to_ps_pt(b), mask_nm(2.0 * half_width), mask_options(error), minimum))
            out.push_back(std::move(part));
    }

    static void append_mask_arc(PolySet& out, const Arc& arc, int half_width, int error, bool& sampled) {
        if (half_width <= 0) return;
        if (arc.sweep >= 2 * std::numbers::pi - 1e-9) {
            const int radius = mask_nm(arc.r);
            append_mask_circle(out, arc.c, mask_nm(arc.r + half_width), error);
            if (radius > half_width)
                out.back().holes.push_back(polyset::circle(to_ps_pt(arc.c), radius - half_width,
                                                           {error, polyset::ErrorSide::Inside}));
            return;
        }
        // With only a placed arc the original midpoint is unavailable.
        sampled = true;
        const double angle = arc.a0 + arc.sweep / 2;
        const Vec mid = arc.c + Vec{std::cos(angle), std::sin(angle)} * arc.r;
        for (auto& part : polyset::stroke_arc(to_ps_pt(arc.s), to_ps_pt(mid), to_ps_pt(arc.e),
                                              mask_nm(2.0 * half_width), mask_options(error)))
            out.push_back(std::move(part));
    }

    static void append_mask_pad_copper(polyset::PolySet& out, const PadCopper& pc, std::int32_t clr,
                                       std::int32_t max_err, bool& sampled, int min_segs = 8) {
        auto add_part = [&](polyset::PolySet& dst, const PadPart& p, std::int32_t c) {
            const std::int32_t total = mask_nm(std::round(p.radius) + c);
            if (p.poly >= 0) {
                const auto& poly = pc.polys[static_cast<std::size_t>(p.poly)];
                if (poly.rings().empty()) return;
                auto reg = polygon_region(poly);
                if (reg.outline.size() < 3) return;
                if (total == 0) {
                    dst.push_back(std::move(reg));
                } else {
                    for (auto& g : polyset::offset({std::move(reg)}, total, polyset::Join::Round, max_err))
                        dst.push_back(std::move(g));
                }
            } else if (p.curved) {
                append_mask_arc(dst, p.geom, total, max_err, sampled);
            } else if (p.a.x == p.b.x && p.a.y == p.b.y) {
                append_mask_circle(dst, p.a, total, max_err, min_segs);
            } else {
                append_mask_oval(dst, p.a, p.b, total, max_err, min_segs);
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
                                    std::int32_t max_err, bool& sampled) {
        const GraphicGeom& s = g.geom;
        if (s.outline_overflow) throw std::overflow_error("mask polygon arc outside KiCad range");
        const double width = std::round(s.width) + 2.0 * clr;
        const std::int32_t half_w = mask_nm(std::trunc(width / 2));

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
                const std::int32_t inflate = mask_nm(static_cast<double>(half_w) + max_err);
                for (auto& p : polyset::offset({std::move(reg)}, inflate, polyset::Join::Round, max_err))
                    out.push_back(std::move(p));
            } else {
                out.push_back(std::move(reg));
            }
            return;
        }
        if (s.filled && s.shape == GraphicShape::Circle && s.pts.size() >= 2) {
            const std::int32_t rad = mask_nm(std::round(length(s.pts[1] - s.pts[0])) + half_w);
            append_mask_circle(out, s.pts[0], rad, max_err, 8, true);
            return;
        }
        if (s.filled && s.shape == GraphicShape::Rect && s.corner_radius > 0 && s.pts.size() >= 2) {
            const Vec a = s.pts[0], b = s.pts[1];
            const auto size = to_ps_pt({std::abs(b.x - a.x), std::abs(b.y - a.y)});
            const auto radius = std::min(mask_nm(s.corner_radius), std::min(size.x, size.y) / 2);
            out.push_back({polyset::round_rect(to_ps_pt((a + b) * 0.5), size, radius, 0, mask_options(max_err), half_w), {}});
            return;
        }
        if (s.shape == GraphicShape::Curve && s.pts.size() == 4 && width > 0) {
            for (auto& part : polyset::stroke_bezier(to_ps_pt(s.pts[0]), to_ps_pt(s.pts[1]), to_ps_pt(s.pts[2]),
                                                     to_ps_pt(s.pts[3]), mask_nm(width), mask_options(max_err)))
                out.push_back(std::move(part));
            return;
        }
        if (s.shape == GraphicShape::Arc && s.pts.size() == 3 && width > 0) {
            Vec a = s.pts[0], mid = s.pts[1], b = s.pts[2];
            if (s.arc_reversed) std::swap(a, b);
            if (s.arc_centre && (s.arc_reversed || s.legacy_arc)) mid = shape_arc_points({*s.arc_centre, a, b}).mid;
            for (auto& part : polyset::stroke_arc(to_ps_pt(a), to_ps_pt(mid), to_ps_pt(b), mask_nm(width), mask_options(max_err)))
                out.push_back(std::move(part));
            return;
        }
        // Unfilled graphics (lines, arcs, curves, unfilled circles/rects/polys): each part is
        // a stroke or arc of half-width s.width / 2, expanded or shrunk directly to half_w.
        for (const PadPart& p : g.copper.parts) {
            if (p.curved && s.shape == GraphicShape::Rect && width > 0) {
                // ROUNDRECT::TransformToPolygon keeps each corner arc
                // unless the finer chain reduces it to a single chord.
                const auto a = to_ps_pt(p.a), mid = to_ps_pt(p.mid), b = to_ps_pt(p.b);
                if (polyset::arc_chain(a, mid, b, 0, max_err / 5).size() <= 2) {
                    append_mask_oval(out, p.a, p.b, half_w, max_err);
                } else {
                    for (auto& part : polyset::stroke_arc(a, mid, b, mask_nm(width), mask_options(max_err)))
                        out.push_back(std::move(part));
                }
            } else if (p.curved) append_mask_arc(out, p.geom, half_w, max_err, sampled);
            else if (p.a.x == p.b.x && p.a.y == p.b.y) append_mask_circle(out, p.a, half_w, max_err, 8);
            else append_mask_oval(out, p.a, p.b, half_w, max_err, 8);
        }
    }

    // Build KiCad's healed solder mask polygon for one face when solder_mask_min_width > 0
    // (DRC_TEST_PROVIDER_SOLDER_MASK::buildRTrees).
    std::vector<Polygon> healed_mask_polygons(bool back, ResolveCache& cache, bool& sampled) const {
        if (board.mask_min_width <= 0 || !nlayers()) return {};
        const std::int32_t half_web = mask_nm(board.mask_min_width) / 2;
        const auto grown = [half_web](double value) { return mask_nm(std::round(value) + half_web); };
        const int mask = layer_index(back ? "B.Mask" : "F.Mask");
        if (mask < 0) return {};
        const int copper = back ? nlayers() - 1 : 0;
        const int last_cu = nlayers() - 1;
        const std::int32_t max_err = std::max<std::int32_t>(1, mask_nm(rules.max_error));
        polyset::PolySet raw;

        for (std::size_t i = 0; i < board.pads.size(); ++i) {
            const Pad& p = board.pads[i];
            if (!p.mask[back] || p.copper.empty()) continue;
            const double exp = pad_mask_expansion(i, copper, mask, cache);
            const std::int32_t clr = grown(exp);
            const auto& pc = p.copper_on(copper);
            if (pc.kind == PadShapeKind::RoundRect) {
                const Vec at = p.at + kicad_rotate(pc.offset, p.angle);
                const auto radius = mask_nm(std::min(pc.size.x, pc.size.y) * pc.rratio);
                raw.push_back({polyset::round_rect(to_ps_pt(at), to_ps_pt(pc.size), radius, p.angle, mask_options(max_err), clr), {}});
                continue;
            }
            if (pc.custom) {
                // The two KiCad builds can differ after the second split.
                // Keep the warning even when we can draw the x86-64 curve.
                if (std::any_of(pc.custom->primitives.begin(), pc.custom->primitives.end(),
                                [](const PadPrimitive& part) { return !part.controls.empty(); }))
                    sampled = true;
                if (auto opening = custom_mask_opening(*pc.custom, p.at, p.angle, clr, max_err)) {
                    for (auto& part : *opening) raw.push_back(std::move(part));
                    continue;
                }
                sampled = true;
            }
            append_mask_pad_copper(raw, pc, clr, max_err, sampled, 16);
        }
        for (std::size_t i = 0; i < board.vias.size(); ++i) {
            const Via& v = board.vias[i];
            if (v.tented[back] || (back ? v.layer_to != last_cu : v.layer_from != 0)) continue;
            const std::int32_t vs = mask_nm(v.size);
            const double exp = std::round(via_mask_expansion(i, cache));
            append_mask_circle(raw, v.at, grown(vs / 2 + exp), max_err, 8);
        }
        for (std::size_t i = 0; i < board.tracks.size(); ++i) {
            const Track& t = board.tracks[i];
            if (t.layer != copper || !t.mask) continue;
            const std::int32_t clr = grown(track_mask_expansion(i, cache));
            const std::int32_t hw = mask_nm(std::round(half_of(t.width)) + clr);
            if (t.curved && hw > 0) {
                for (auto& part : polyset::stroke_arc(to_ps_pt(t.a), to_ps_pt(t.mid), to_ps_pt(t.b),
                                                      mask_nm(2.0 * hw), mask_options(max_err)))
                    raw.push_back(std::move(part));
            }
            else append_mask_oval(raw, t.a, t.b, hw, max_err, 8);
        }
        for (std::size_t i = 0; i < board.mask_graphics.size(); ++i) {
            const CopperGraphic& g = board.mask_graphics[i];
            if (g.layer != mask) continue;
            const std::int32_t clr = grown(graphic_mask_expansion(g, mask_graphic_key[i], cache));
            append_mask_graphic(raw, g, clr, max_err, sampled);
        }
        for (std::size_t i = 0; i < board.graphics.size(); ++i) {
            const CopperGraphic& g = board.graphics[i];
            if (g.layer != copper || !g.mask) continue;
            const std::int32_t clr = grown(graphic_mask_expansion(g, graphic_key[i], cache));
            append_mask_graphic(raw, g, clr, max_err, sampled);
        }
        for (const Text& t : board.texts) {
            if (t.layer != mask) continue;
            if (t.kind == Text::Box && !t.mask_box.empty()) {
                polyset::Ring ring;
                for (const Vec& v : t.mask_box) ring.push_back(to_ps_pt(v));
                raw.push_back({std::move(ring), {}});
                if (t.mask_box_border >= 0) {
                    const std::int32_t hw = grown(half_of(t.mask_box_border));
                    for (std::size_t k = 0; k < t.mask_box.size(); ++k)
                        append_mask_oval(raw, t.mask_box[k], t.mask_box[(k + 1) % t.mask_box.size()], hw, max_err, 8);
                }
            } else if (!t.strokes.empty()) {
                // PCB_TEXT::TransformTextToPolySet joins the unexpanded strokes
                // first. ERROR_OUTSIDE adds the board tolerance to the clearance.
                polyset::PolySet label;
                for (const TextStroke& st : t.strokes)
                    append_mask_oval(label, st.a, st.b, mask_nm(st.radius), max_err, 8);
                label = polyset::simplify(std::move(label));
                for (auto& region : polyset::offset(label, grown(max_err), polyset::Join::Round, max_err))
                    raw.push_back(std::move(region));
            }
        }
        if (raw.empty()) return {};
        polyset::PolySet united = polyset::simplify(std::move(raw));
        polyset::PolySet healed =
            half_web > 0 ? polyset::offset(united, -half_web, polyset::Join::Square, max_err) : std::move(united);
        return polygons_of(healed);
    }

    // PCB_TEXT::TransformTextToPolySet builds its bounding hull after
    // simplifying the stroke polygons. For quarter turns the hull is
    // axis-aligned. Subtract the glyphs so even a cut inside a letter
    // sees the remaining material on silk or disabled copper.
    std::vector<Polygon> knockout_material(const Text& t) const {
        using namespace polyset;
        if (t.thickness <= 0) return {};
        const CurveOptions options{curve::integer(rules.max_error), ErrorSide::Inside};
        PolySet ink;
        for (const auto& stroke : t.strokes)
            for (auto& part : oval(curve::point(stroke.a), curve::point(stroke.b), curve::integer(t.thickness), options))
                ink.push_back(std::move(part));
        ink = simplify(std::move(ink));
        if (ink.empty()) return {};
        Vec lo = curve::vec(ink.front().outline.front()), hi = lo;
        for (const auto& region : ink)
            for (Point p : region.outline) {
                lo.x = std::min(lo.x, double(p.x));
                lo.y = std::min(lo.y, double(p.y));
                hi.x = std::max(hi.x, double(p.x));
                hi.y = std::max(hi.y, double(p.y));
            }
        const double m = std::max(std::round(t.thickness / 2), std::round(t.height / 9));
        const auto a = curve::point(lo - Vec{m, m}), b = curve::point(hi + Vec{m, m});
        PolySet hull{{{a, {b.x, a.y}, b, {a.x, b.y}}, {}}};
        return polygons_of(combine(Op::Difference, hull, ink));
    }

    static std::vector<Polygon> polygons_of(const PolySet& regions) {
        std::vector<Polygon> out;
        out.reserve(regions.size());
        auto to_ring = [](const polyset::Ring& r) {
            std::vector<Vec> v;
            v.reserve(r.size());
            for (polyset::Point p : r) v.push_back({static_cast<double>(p.x), static_cast<double>(p.y)});
            return v;
        };
        for (const auto& reg : regions) {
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
        for (std::size_t i = 0; i < board.tech_layers.size(); ++i)
            if (board.tech_layers[i].first == name) return kTechLayer + static_cast<int>(i);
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
    // Only tracks and arcs add the mask expansion here. KiCad uses expanded
    // pad, via, track and graphic polygons in its separate positive mask web width test.
    void silk_face(unsigned side, const Polygon& outline, const std::vector<std::size_t>& cutout_owners,
                   DrcResult& result, ResolveCache& cache) {
        auto& out = result.violations;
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
        // The pair check rejects a project-ignored mask before it resolves
        // any rule. Only custom silk rules can use that geometry elsewhere.
        const bool check_mask = rules.severity(vt::kSilkMask) != "ignore";
        const bool check_edge = rules.severity(vt::kSilkEdge) != "ignore";
        const bool check_overlap = rules.severity(vt::kSilkOverlap) != "ignore";
        const bool mask_targets = custom_silk || check_mask;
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
        std::deque<Polygon> frames;  // pointers in elements must remain valid
        std::vector<SurfaceItem> items;
        std::vector<Shape> elements;
        std::size_t estimate = board.pads.size() + board.surface.size();
        items.reserve(estimate + board.texts.size());
        for (const auto& t : board.texts)
            if (t.layer == silk || t.layer == mask) estimate += t.strokes.size();
        elements.reserve(estimate);
        auto start = [&](ItemRef ref, RuleItem rule, Role role, int layer, bool graphic = false, int target_rank = 0) {
            Shape s;
            s.item = static_cast<int>(items.size());
            s.src = ref.kind;
            s.src_index = ref.index;
            rule.id = s.item;
            items.push_back({ref, rule, role, layer, graphic, target_rank});
            return s;
        };
        auto add_text = [&](std::size_t i, Role role, int target_rank) {
            const Text& t = board.texts[i];
            Shape s = start({ItemKind::Text, static_cast<int>(i)}, text_item(t), role, t.layer, false, target_rank);
            if (role == Role::Silk && t.kind == Text::Plain && t.outline) {
                for (const auto& region : t.glyphs) {
                    std::vector<std::vector<Vec>> rings;
                    auto append = [&](const auto& ring) {
                        auto& points = rings.emplace_back();
                        for (const auto& p : ring) points.push_back({double(p.x), double(p.y)});
                    };
                    append(region.outline);
                    for (const auto& hole : region.holes) append(hole);
                    frames.emplace_back(std::move(rings));
                    s.poly = &frames.back();
                    elements.push_back(s);
                }
                return;
            }
            if (t.knockout) {
                try {
                    auto material = knockout_material(t);
                    if (material.empty()) result.silk_knockout_unchecked = true;
                    for (auto& polygon : material) {
                        s.poly = &frames.emplace_back(std::move(polygon));
                        elements.push_back(s);
                    }
                } catch (const std::runtime_error&) {
                    result.silk_knockout_unchecked = true;
                }
                return;
            }
            for (const auto& stroke : t.strokes) {
                s.a = stroke.a;
                s.b = stroke.b;
                s.r = stroke.radius;
                elements.push_back(s);
            }
        };
        for (std::size_t i = 0; i < board.texts.size(); ++i) {
            const Text& t = board.texts[i];
            // KiCad's isInvisibleText skips only hidden PCB_FIELD items (property/fp_text),
            // not PCB_TEXTBOX (fp_text_box/gr_text_box).
            if (t.hidden && t.kind != Text::Box) continue;
            if (t.strokes.empty() && !(t.layer == silk && t.kind == Text::Plain && !t.glyphs.empty())) continue;
            if (t.layer == silk) {
                add_text(i, Role::Silk, 0);
            } else if (mask_targets && t.layer == mask) {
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
        for (std::size_t i = 0; i < board.surface.size(); ++i) {
            const auto& g = board.surface[i];
            const ItemRef ref{ItemKind::Graphic, static_cast<int>(board.surface_begin() + i)};
            if (g.layer == silk) {
                add_parts(g.copper, start(ref, graphic_rule(g), Role::Silk, g.layer, true, 0), elements);
            } else if (g.layer == margin) {
                const RuleItem r = graphic_rule(g);
                add_parts(g.copper, start(ref, r, Role::Edge, g.layer, true, -1), elements);
                if (custom_silk) add_parts(g.copper, start(ref, r, Role::Target, g.layer, true, 8), elements);
            } else if (custom_silk) {
                const int ord = target_order_for(g.layer);
                if (ord >= 2 && ord != 6) add_parts(g.copper, start(ref, graphic_rule(g), Role::Target, g.layer, true, ord), elements);
            }
        }
        for (std::size_t i = 0; mask_targets && i < board.mask_graphics.size(); ++i) {
            const auto& g = board.mask_graphics[i];
            if (g.layer != mask) continue;
            add_parts(g.copper, start({ItemKind::MaskGraphic, static_cast<int>(i)}, graphic_rule(g), Role::Mask, g.layer, true, 1), elements);
        }
        for (std::size_t i = 0; i < board.pads.size(); ++i) {
            const Pad& p = board.pads[i];
            if (!(p.silk & side) || p.copper.empty()) continue;
            add_parts(p.copper_on(copper), start({ItemKind::Pad, static_cast<int>(i)}, rule_items[static_cast<std::size_t>(pad_key[i])], Role::Silk, silk, false, 0), elements);
        }
        if (mask_targets && mask >= 0) {
            const int layer = non_copper_layer_index(back ? "B.Mask" : "F.Mask");
            for (std::size_t i = 0; i < board.zones.size(); ++i) {
                const auto& z = board.zones[i];
                if (z.rule_area || z.other_fills.empty()) continue;
                for (const auto& fill : z.other_fills) {
                    if (fill.layer != layer || fill.poly.empty()) continue;
                    Shape s = start({ItemKind::Zone, static_cast<int>(i)}, rule_items[static_cast<std::size_t>(zone_key[i])],
                                    Role::Mask, mask, false, 1);
                    s.poly = &fill.poly;
                    elements.push_back(s);
                }
            }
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
            auto add_pad_target = [&](Role role, int target_layer, int target_rank) {
                Shape s = start(ref, rule_items[static_cast<std::size_t>(pad_key[i])], role, target_layer, false, target_rank);
                add_parts(p.copper_on(copper), s, elements);
                // DRC_RTREE::Insert indexes the drill as another part.
                if (p.has_hole()) {
                    s.a = p.hole.a;
                    s.b = p.hole.b;
                    s.r = p.hole.radius;
                    elements.push_back(s);
                }
            };
            if (mask_targets && p.mask[back] && !p.copper.empty()) add_pad_target(Role::Mask, mask, 1);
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
                elements.push_back(s);
            }
        }
        for (std::size_t i = 0; mask_targets && i < board.vias.size(); ++i) {
            const Via& v = board.vias[i];
            if (!via_untented(v)) continue;
            Shape s = start({ItemKind::Via, static_cast<int>(i)}, rule_items[static_cast<std::size_t>(via_key[i])], Role::Mask, mask, false, 1);
            s.a = s.b = v.at;
            s.circle = true;
            s.r = half_of(v.size);
            elements.push_back(s);
        }
        for (std::size_t i = 0; mask_targets && i < board.tracks.size(); ++i) {
            const Track& t = board.tracks[i];
            if (t.layer != copper || !t.mask) continue;
            Shape s = start({ItemKind::Track, static_cast<int>(i)}, rule_items[static_cast<std::size_t>(track_key[i])], Role::Mask, mask, false, 1);
            s.a = t.a;
            s.b = t.b;
            s.curved = t.curved;
            s.arc = t.geom;
            s.r = std::max(0.0, half_of(t.width) + track_mask_expansion(i, cache));
            elements.push_back(s);
        }
        for (std::size_t i = 0; mask_targets && i < board.graphics.size(); ++i) {
            const auto& g = board.graphics[i];
            if (g.layer != copper || !g.mask) continue;
            RuleItem r = rule_items[static_cast<std::size_t>(graphic_key[i])];
            r.footprint = g.footprint;
            add_parts(g.copper, start({ItemKind::Graphic, static_cast<int>(i)}, r, Role::Mask, mask, true, 1), elements);
        }
        // A custom silk_clearance can name another target layer. Reuse
        // the copper shapes, but keep their identities across all elements.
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
                elements.push_back(target);
            }
            for (std::size_t i = 0; i < board.zones.size(); ++i) {
                const auto& z = board.zones[i];
                if (z.rule_area || !(z.layers & bit)) continue;
                Shape s = start({ItemKind::Zone, static_cast<int>(i)}, rule_items[static_cast<std::size_t>(zone_key[i])], Role::Target, copper, false, 6);
                for (const auto& f : z.fills) {
                    if (f.layer != copper) continue;
                    s.poly = &f.poly;
                    elements.push_back(s);
                }
            }
        }
        for (const auto& edge : shapes) {
            if (edge.src != ItemKind::Edge) continue;
            RuleItem r = rule_items[static_cast<std::size_t>(edge.rkey)];
            if (r.layer == margin) continue;  // The surface list already includes Margin.
            const auto& e = board.edges[static_cast<std::size_t>(edge.src_index)];
            // Interned rule items can share a key across board and footprint drawings.
            r.footprint = e.footprint;
            r.layer = cuts;
            Shape s = start(ref_of(edge, first_edge), r, Role::Edge, -1, false, -1);
            static_cast<CoreShape&>(s) = edge;
            elements.push_back(s);
            // KiCad starts a plain rectangle on the left. A rounded
            // rectangle starts with its closing arc, if there is one.
            if (e.kind == "gr_rect" && !e.filled) {
                const int first = first_edge[static_cast<std::size_t>(e.item)];
                const auto next = static_cast<std::size_t>(edge.src_index + 1);
                const bool last = next == board.edges.size() || board.edges[next].item != e.item;
                const int edge_count = edge.src_index - first + 1;
                if (last && (!e.corner_radius || e.curved) && edge_count > 1 && static_cast<std::size_t>(edge_count) <= elements.size())
                    std::rotate(elements.end() - edge_count, elements.end() - 1, elements.end());
            }
        }

        // Index elements per SurfaceItem for area conditions and healed-mask checks.
        std::vector<std::vector<std::size_t>> item_parts;
        if (!areas.calls.empty() || (board.mask_min_width > 0 && mask >= 0 && check_mask)) {
            item_parts.resize(items.size());
            for (std::size_t p = 0; p < elements.size(); ++p)
                item_parts[static_cast<std::size_t>(elements[p].item)].push_back(p);
        }

        // Evaluate area and courtyard functions for silk_clearance rules on non-copper layers.
        struct SilkAreaGuard {
            BoardWorld& w;
            ~SilkAreaGuard() { w.set_silk_area({}); }
        } silk_area_guard{world};
        std::map<std::tuple<int, int, int>, bool> silk_area_cache;
        auto layer_surf_bit = [&](int l) -> std::uint16_t {
            if (l < kTechLayer) return 0;
            const auto idx = static_cast<std::size_t>(l - kTechLayer);
            return idx < board.tech_layers.size() ? surface_layer_bit(board.tech_layers[idx].first) : 0;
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
                    return {0, layer_surf_bit(board.surface[idx - board.surface_begin()].layer)};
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
                case ItemKind::Disabled:
                case ItemKind::Outline:
                case ItemKind::EdgeText:
                case ItemKind::Board:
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
                const auto ckey = std::tuple{ri.id, call, layer};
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
                                    if (penetrates(elements[pi], ct.poly, kCourtyardError)) {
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
                                    if (!enclosed(elements[pi], A)) {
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
                                if (penetrates(elements[pi], A, rules.epsilon)) {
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

        // Positive minimum solder mask web width: KiCad tests each silk item
        // against the healed whole-board solder mask polygon (1-item finding).
        if (board.mask_min_width > 0 && mask >= 0 && check_mask) {
            std::vector<Polygon> healed;
            try {
                bool sampled = false;
                healed = healed_mask_polygons(back, cache, sampled);
                if (sampled) {
                    ++result.mask_faces_sampled;
                    ++result.mask_faces_unchecked;
                }
            } catch (const std::runtime_error&) {
                ++result.mask_faces_unchecked;
            }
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
                        const Shape& a = elements[pi];
                        const BBox qbox = core_box(a, need + kEps);
                        mask_grid.each_cell(qbox, [&](std::size_t cell) {
                            if (hit) return;
                            for (auto j = mask_grid.begin(cell); j != mask_grid.end(cell); ++j) {
                                const Shape& m = mask_shapes[*j];
                                if (!qbox.overlaps(m.box)) continue;
                                const Closest c = closest_cores(a, m, need + a.r + kEps);
                                const double gap = c.dist - a.r;
                                if (!collides(gap, need, a, m)) continue;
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

        if (elements.empty() || !has_silk_items) return;

        const double reach = std::max(rules.silk_clearance, resolver.worst(Constraint::SilkClearance));
        const double edge_search = std::max(rules.edge_clearance, resolver.worst(Constraint::EdgeClearance));
        auto curve_edge = [&](const Shape& s) {
            return s.src == ItemKind::Edge && board.edges[static_cast<std::size_t>(s.src_index)].controls.has_value();
        };
        for (Shape& s : elements) {
            // The first chord in the copper search can precede the
            // first chord within the narrower silk clearance.
            const double extra = curve_edge(s) ? std::max(0.0, edge_search - reach) : 0;
            s.box = core_box(s, reach / 2 + kEps + extra);
        }
        Grid grid(elements);
        // The edge provider reports the first edge on each edge layer.
        // The silk provider stops after one collision per pair of parents.
        std::set<std::pair<int, int>> found;
        // The same target item may exist on multiple layers (mask, adhes, paste,
        // crtyd, fab, copper). KiCad visits layerPairs in target_rank and stops on the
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
            const char* const vtype = edge ? vt::kSilkEdge : aperture ? vt::kSilkMask : vt::kSilkOverlap;
            // KiCad checks IsErrorLimitExceeded(errorCode) before colliding or
            // marking collidingCompounds (drc_test_provider_silk_clearance.cpp:265).
            if (!(edge ? check_edge : aperture ? check_mask : check_overlap)) return;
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
            const bool ignored = r.severity == "ignore";
            double need = ignored ? -1.0 : (r.min ? *r.min : (r.rule >= 0 ? 0.0 : -1.0));
            if (aperture && board.mask_min_width <= 0) need = std::max(0.0, need);
            if (need < 0) return;
            // QueryColliding uses the largest copper edge rule before
            // testAgainstEdge applies the silk rule and the DRC epsilon.
            const double limit = edge ? std::min(edge_search, std::max(0.0, need - rules.epsilon)) : need;
            const auto [c, gap] = crossing ? RingGap{{0, *crossing, *crossing}, 0} : silk_gap(a, b, edge, limit);
            if (!crossing && !collides(gap, limit, a, b)) return;
            // Only the target must touch the board. For silk/silk KiCad
            // visits both directions. The edge provider has no such filter.
            // Only distances through the stroke radius matter. Keep a
            // margin so contact at exactly that radius stays in the search.
            if (!edge && !outline.empty() && closest_cores(b, body, b.r + kEps).dist > b.r &&
                (y.role != Role::Silk || closest_cores(a, body, a.r + kEps).dist > a.r)) return;
            found.insert(key);
            if (aperture || y.role == Role::Target) reported_targets.emplace(a.item, y.ref.kind, y.ref.index);
            if (ignored) return;
            Violation v;
            v.type = vtype;
            v.items = {x.ref, y.ref};
            if (edge || (y.role == Role::Silk && kiid(uuid_of(a)) > kiid(uuid_of(b)))) std::swap(v.items[0], v.items[1]);
            v.layer = edge ? silk : y.layer;
            v.pos = (c.pa + c.pb) * 0.5;
            v.gap = gap;
            v.actual = std::max(0.0, gap);
            if (!edge) v.actual = kicad_rect_circle_actual(a, b, limit).value_or(v.actual);
            v.required = need;
            v.rule = r.rule;
            v.rule_severity = r.severity;
            out.push_back(std::move(v));
        };
        // Visit edges in tree order and extra target layers in layerPairs order.
        std::vector<std::pair<const Shape*, const Shape*>> deferred_edges;
        std::vector<std::pair<const Shape*, const Shape*>> deferred_targets;
        for (const Shape& a : elements) {
            if (items[static_cast<std::size_t>(a.item)].role != Role::Silk) continue;
            grid.each_cell(a.box, [&](std::size_t cell) {
                for (auto j = grid.begin(cell); j != grid.end(cell); ++j) {
                    const Shape& b = elements[*j];
                    if (a.item == b.item || !a.box.overlaps(b.box)) continue;
                    if (grid.cell_of(std::max(a.box.minx, b.box.minx), std::max(a.box.miny, b.box.miny)) != cell) continue;
                    const auto role = items[static_cast<std::size_t>(b.item)].role;
                    if (role == Role::Edge) {
                        if (check_edge) deferred_edges.emplace_back(&a, &b);
                    } else if (role == Role::Target)
                        deferred_targets.emplace_back(&a, &b);
                    else
                        check(a, b);
                }
            });
        }
        if (deferred_edges.size() > 1) {
            // Edge.Cuts and Margin have separate trees. KiCad inserts the
            // board drawings, footprint drawings and slots in that order.
            EdgeOrder cuts_order, margin_order;
            std::vector<std::size_t> rank(elements.size(), std::numeric_limits<std::size_t>::max());
            for (int pass = 0; pass < 3; ++pass) {
                for (std::size_t i = 0; i < elements.size(); ++i) {
                    const Shape& s = elements[i];
                    const auto& item = items[static_cast<std::size_t>(s.item)];
                    if (item.role != Role::Edge) continue;
                    const bool slot = item.ref.kind == ItemKind::Pad;
                    if ((slot ? 2 : item.rule.footprint >= 0 ? 1 : 0) != pass) continue;
                    auto& tree = item.layer == margin ? margin_order : cuts_order;
                    const double grow = std::ceil(s.r) + edge_search;
                    const auto box = s.curved ? arc_box(s.arc, grow) : core_box(s, grow - s.r);
                    const BBox rounded{std::round(box.minx), std::round(box.miny), std::round(box.maxx), std::round(box.maxy)};
                    tree.add(rounded, i);
                    // A pad on Edge.Cuts contributes its effective shape
                    // and the same hole again in DRC_RTREE::Insert.
                    if (slot) tree.add(rounded, i);
                }
            }
            cuts_order.rank(rank);
            margin_order.rank(rank);
            auto target_rank = [&](const Shape* s) { return rank[static_cast<std::size_t>(s - elements.data())]; };
            std::stable_sort(deferred_edges.begin(), deferred_edges.end(), [&](const auto& p, const auto& q) {
                return target_rank(p.second) < target_rank(q.second);
            });
            // QueryColliding indexes each Bezier chord separately. At the first
            // hit it passes the whole curve to testAgainstEdge, which measures
            // the closest pair of strokes. Keep that pair at the first hit.
            struct CurveHit {
                std::size_t first;
                double gap;
            };
            std::map<std::pair<int, int>, CurveHit> curves;
            for (std::size_t i = 0; i < deferred_edges.size(); ++i) {
                const auto [a, b] = deferred_edges[i];
                if (!curve_edge(*b)) continue;
                const auto [c, gap] = silk_gap(*a, *b, true, edge_search);
                if (!collides(gap, edge_search, *a, *b)) continue;
                auto [it, added] = curves.try_emplace({a->item, b->src_index}, CurveHit{i, gap});
                if (!added && gap < it->second.gap) {
                    std::swap(deferred_edges[it->second.first], deferred_edges[i]);
                    it->second.gap = gap;
                }
            }
        }
        for (auto [a, b] : deferred_edges) check(*a, *b);
        std::stable_sort(deferred_targets.begin(), deferred_targets.end(), [&](const auto& p, const auto& q) {
            return items[static_cast<std::size_t>(p.second->item)].target_order <
                   items[static_cast<std::size_t>(q.second->item)].target_order;
        });
        for (auto [a, b] : deferred_targets) check(*a, *b);

        // A label can straddle an edge between letters. KiCad checks
        // the centres of compound elements even when no stroke hits an edge.
        if (outline.empty() || !check_edge) return;
        std::optional<std::vector<polyset::Ring>> edge_chains;
        for (std::size_t i = 0; i < elements.size();) {
            const Shape& first = elements[i++];
            const auto& x = items[static_cast<std::size_t>(first.item)];
            if (x.role != Role::Silk || i == elements.size() || elements[i].item != first.item) continue;
            if ((x.rule.text && x.rule.text->knockout) || found.count({first.item, -1}) || found.count({first.item, -2})) continue;
            auto centre = [](BBox box) { return Vec{(box.minx + box.maxx) / 2, (box.miny + box.maxy) / 2}; };
            const bool inside = outline.contains(centre(first.box));
            bool crosses = false;
            BBox box = first.box;
            for (; i < elements.size() && elements[i].item == first.item; ++i) {
                const BBox& next = elements[i].box;
                box.minx = std::min(box.minx, next.minx);
                box.maxx = std::max(box.maxx, next.maxx);
                box.miny = std::min(box.miny, next.miny);
                box.maxy = std::max(box.maxy, next.maxy);
                if (outline.contains(centre(next)) != inside) crosses = true;
            }
            if (!crosses) continue;
            const Vec pos = x.ref.kind == ItemKind::Text ? board.texts[static_cast<std::size_t>(x.ref.index)].at : centre(box);
            Closest nearest{kNoLimit, {}, {}};
            auto consider = [&](Vec a, Vec b) {
                const auto c = closest_point_segment(pos, a, b);
                if (c.dist < nearest.dist) nearest = c;
            };
            if (cutout_owners.empty()) {
                for (std::size_t k = 0; k < outline.edge_count(); ++k) consider(outline.edge_a(k), outline.edge_b(k));
            } else {
                // BOARD::UpdateBoardOutline fractures the cutouts. A bridge
                // can be nearest to the label, but only a real edge at that
                // point passes HitTest. Build the chains only for this case.
                if (!edge_chains) {
                    const auto built = check_outline(board, static_cast<int>(rules.max_error), true);
                    if (!built.not_checked.empty()) {
                        result.outline_not_checked = built.not_checked;
                        return;
                    }
                    try {
                        const auto& rings = outline.rings();
                        const auto count = rings.size() - cutout_owners.size();
                        // UpdateBoardOutline only calls Fracture on success.
                        // Otherwise Contains still sees the holes, but the
                        // nearest-point search only visits outer contours.
                        if (built.build_failed) {
                            edge_chains.emplace();
                            for (std::size_t j = 0; j < count; ++j) edge_chains->push_back(copper_ring(rings[j]));
                        } else {
                            PolySet regions;
                            for (std::size_t j = 0; j < count; ++j) regions.push_back({copper_ring(rings[j]), {}});
                            for (std::size_t j = 0; j < cutout_owners.size(); ++j)
                                regions[cutout_owners[j]].holes.push_back(copper_ring(rings[count + j]));
                            edge_chains = polyset::fracture(std::move(regions));
                        }
                    } catch (const std::runtime_error&) {
                        result.outline_not_checked.emplace_back("silk edge clearance at a cutout that could not be joined");
                        return;
                    }
                }
                for (const auto& ring : *edge_chains) {
                    for (std::size_t k = 0; k < ring.size(); ++k) {
                        const auto a = ring[k], b = ring[(k + 1) % ring.size()];
                        consider({double(a.x), double(a.y)}, {double(b.x), double(b.y)});
                    }
                }
            }
            if (nearest.dist == kNoLimit) continue;
            Shape point;
            point.item = first.item;
            point.a = point.b = nearest.pb;
            for (const auto& s : elements) {
                const auto& y = items[static_cast<std::size_t>(s.item)];
                if (y.role == Role::Edge && y.ref.kind == ItemKind::Edge && closest(point, s).dist <= rules.epsilon) {
                    check(first, s, &nearest.pb);
                    break;
                }
            }
        }
    }

    void silk_checks(DrcResult& result, ResolveCache& cache) {
        if (layer_index("F.SilkS") < 0 && layer_index("B.SilkS") < 0) return;
        Board edges;
        for (const auto& edge : board.edges)
            if (edge.margin_layer < 0) edges.edges.push_back(edge);
        auto body = creep_body(edges, rules.max_error, {.silk = true});
        std::vector<std::size_t> cutout_owners;
        const bool footprint_edges = std::any_of(board.outline.begin(), board.outline.end(),
            [](const auto& edge) { return edge.footprint >= 0; });
        if (body.open_pieces || body.wide_join || footprint_edges) {
            // A placed arc can end a few nm from the point the outline
            // builder uses. At the 10 um limit, let that builder decide
            // whether a gap leaves the whole board open.
            auto joined = check_outline(board, static_cast<int>(rules.max_error), true);
            if (!joined.not_checked.empty()) result.outline_not_checked = std::move(joined.not_checked);
            // GetBoardPolygonOutlines simplifies away a chain of only two
            // points, for example the single chord of a very small arc.
            std::erase_if(joined.rings, [](const auto& ring) { return ring.size() < 3; });
            if (joined.clipped) {
                body.outlines.clear();
                body.holes.clear();
                auto add = [&](const polyset::Ring& ring) {
                    auto& points = body.outlines.emplace_back();
                    for (auto p : ring) points.push_back({double(p.x), double(p.y)});
                };
                for (const auto& region : *joined.clipped) add(region.outline);
                for (std::size_t i = 0; i < joined.clipped->size(); ++i)
                    for (const auto& hole : (*joined.clipped)[i].holes) {
                        cutout_owners.push_back(i);
                        add(hole);
                    }
            } else if (body.open_pieces || joined.rings.empty()) {
                body.outlines = std::move(joined.rings);
                body.holes.clear();
            }
        }
        if (!body.holes.empty()) {
            const auto count = body.outlines.size();
            for (std::size_t i = 0; i < count; ++i) {
                for (auto& h : body.holes[i]) {
                    cutout_owners.push_back(i);
                    body.outlines.push_back(h.poly.empty() ? std::move(h.kicad_poly) : std::move(h.poly));
                }
            }
        }
        const Polygon outline(std::move(body.outlines));
        silk_face(1, outline, cutout_owners, result, cache);
        silk_face(2, outline, cutout_owners, result, cache);
    }

    // DRC_TEST_PROVIDER_TEXT_DIMS and DRC_TEST_PROVIDER_TEXT_MIRRORING
    // visit the same visible items. Only mirroring requires an enabled layer.
    void text_checks(DrcResult& result, const FontOptions& fonts) const {
        std::unique_ptr<OutlineFontRenderer> font_renderer;
        if (fonts.enabled()) font_renderer = std::make_unique<OutlineFontRenderer>(fonts);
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
                if (!result.checks.has(type)) continue;
                const Resolved rule = resolver.resolve(c, item, nullptr, t.layer);
                if (rule.severity == "ignore" || rules.severity(type) == "ignore") continue;
                if (c == Constraint::TextThickness && t.outline) {
                    const double minimum = rule.min.value_or(0);
                    if (minimum <= 0) continue;
                    auto unchecked = [&] {
                        ++result.text_thickness_unchecked;
                        if (font_renderer) result.text_thickness_unchecked_uuids.push_back(t.uuid);
                    };
                    if (!std::isfinite(minimum) || minimum > INT32_MAX) {
                        unchecked();
                        continue;
                    }
                    const auto min_nm = static_cast<std::int32_t>(minimum);
                    if (!t.glyphs.empty()) {
                        try {
                            for (const auto& glyph : t.glyphs) {
                                if (polyset::thin_glyph(glyph, min_nm)) {
                                    report(type, 0, minimum, rule);
                                    break;
                                }
                            }
                        } catch (const std::runtime_error&) {
                            unchecked();
                        }
                        continue;
                    }
                    if (!font_renderer) {
                        unchecked();
                        continue;
                    }
                    try {
                        bool use_saved_cache = false;
                        const auto rendered = font_renderer->render_text(t, &use_saved_cache);
                        if (use_saved_cache && t.unverified_cache) {
                            for (const auto& glyph : t.unverified_cache->glyphs) {
                                if (polyset::thin_glyph(glyph, min_nm)) {
                                    report(type, 0, minimum, rule);
                                    break;
                                }
                            }
                        } else if (rendered) {
                            for (const auto& glyph : *rendered) {
                                if (polyset::thin_glyph(glyph, min_nm)) {
                                    report(type, 0, minimum, rule);
                                    break;
                                }
                            }
                        } else {
                            unchecked();
                        }
                    } catch (const std::runtime_error&) {
                        unchecked();
                    }
                    continue;
                }
                const double actual = c == Constraint::TextHeight ? t.height : t.thickness;
                if (rule.min && actual < *rule.min) report(type, actual, *rule.min, rule);
                if (rule.max && actual > *rule.max) report(type, actual, *rule.max, rule);
            }
            if (static_cast<std::size_t>(t.layer) >= kTechLayer + board.enabled_other_layers) continue;
            const auto names = world.layer_names(t.layer);
            const auto name = names.front();
            if (t.mirrored && (name == "F.Cu" || name == "F.SilkS" || name == "F.Mask" || name == "F.Fab"))
                report(vt::kMirroredFront, 0, 0, {});
            if (!t.mirrored && (name == "B.Cu" || name == "B.SilkS" || name == "B.Mask" || name == "B.Fab"))
                report(vt::kNonmirroredBack, 0, 0, {});
        }
    }

    // SHAPE_LINE_CHAIN_BASE::PointInside with positive accuracy also
    // accepts edges at a squared distance of (accuracy + 1 nm)^2.
    static bool near_fill(const Polygon& poly, Vec p, double minimum) {
        if (poly.contains(p)) return true;
        const double threshold = minimum + 1;
        std::vector<std::uint32_t> edges;
        poly.edges_near(segment_box(p, p, threshold), edges);
        for (auto i : edges)
            if (point_distance2(poly.edge_a(i), poly.edge_b(i), p) <= threshold * threshold) return true;
        return false;
    }

    static std::int64_t point_distance2_i64(Vec a, Vec b, Vec p) {
        const auto coord = [](Vec q) { return kicad_int::P{std::llround(q.x), std::llround(q.y)}; };
        for (Vec d : {b - a, p - a, p - b})
            if (std::abs(d.x) > INT32_MAX || std::abs(d.y) > INT32_MAX)
                throw std::overflow_error("connection width outside the KiCad coordinate range");
        return kicad_int::squared_distance(coord(a), coord(b), coord(p));
    }

    static double point_distance2(Vec a, Vec b, Vec p) { return static_cast<double>(point_distance2_i64(a, b, p)); }

    // KiCad 10.0.9 TestSegmentHit (libs/kimath/src/trigo.cpp:176): bbox test, exact axis-aligned
    // interior check (<= aDist), and squared-distance < (aDist + 1)^2 otherwise.
    static bool test_segment_hit(Vec p, Vec a, Vec b, double dist) {
        const auto coord = [](Vec q) { return kicad_int::P{std::llround(q.x), std::llround(q.y)}; };
        const kicad_int::P rp = coord(p), s = coord(a), e = coord(b);
        const std::int64_t aDist = static_cast<std::int64_t>(std::trunc(dist));
        if (aDist < 0) return false;
        const std::int64_t xmin = std::min(s.x, e.x), xmax = std::max(s.x, e.x);
        const std::int64_t ymin = std::min(s.y, e.y), ymax = std::max(s.y, e.y);
        if ((ymin - rp.y > aDist) || (rp.y - ymax > aDist)) return false;
        if ((xmin - rp.x > aDist) || (rp.x - xmax > aDist)) return false;
        if (s.x == e.x && rp.y > ymin && rp.y < ymax) return std::abs(s.x - rp.x) <= aDist;
        if (s.y == e.y && rp.x > xmin && rp.x < xmax) return std::abs(s.y - rp.y) <= aDist;
        const std::int64_t limit = std::min<std::int64_t>(aDist, INT32_MAX) + 1;
        return point_distance2_i64(a, b, p) < limit * limit;
    }

    // KiCad 10.0.9 SHAPE_POLY_SET::Collide(const VECTOR2I& aP, int aClearance):
    // dist_sq == 0 || dist_sq < aClearance^2 (no +1 nm padding).
    static bool poly_collide(const Polygon& poly, Vec p, double clearance) {
        if (poly.contains(p)) return true;
        const std::int64_t c = static_cast<std::int64_t>(std::trunc(clearance));
        if (c < 0) return false;
        const std::int64_t cc = std::min<std::int64_t>(c, INT32_MAX);
        const std::int64_t c2 = cc * cc;
        std::vector<std::uint32_t> edges;
        poly.edges_near(segment_box(p, p, static_cast<double>(cc) + 1.0), edges);
        for (auto i : edges) {
            const std::int64_t d2 = point_distance2_i64(poly.edge_a(i), poly.edge_b(i), p);
            if (d2 == 0 || d2 < c2) return true;
        }
        return false;
    }

    // KiCad 10.0.9 SHAPE_POLY_SET::CollideEdge(aPoint, nullptr, aClearance):
    // dist_sq <= aClearance^2 (no +1 nm padding).
    static bool poly_collide_edge(const std::vector<Vec>& pts, Vec p, double clearance) {
        const std::int64_t c = static_cast<std::int64_t>(std::trunc(clearance));
        if (c < 0) return false;
        const std::int64_t cc = std::min<std::int64_t>(c, INT32_MAX);
        const std::int64_t c2 = cc * cc;
        for (std::size_t k = 0; k < pts.size(); ++k)
            if (point_distance2_i64(pts[k], pts[k + 1 == pts.size() ? 0 : k + 1], p) <= c2) return true;
        return false;
    }

    struct HitIndex {
        struct Entry {
            BBox box;
            double max_before = 0;
            std::uint32_t index = 0;
        };
        std::vector<std::vector<Entry>> tracks;
        std::vector<std::vector<std::size_t>> curved_tracks;
        std::vector<Entry> vias;
        std::vector<Entry> pads;
        std::vector<std::vector<Entry>> graphics;
        std::vector<std::vector<Entry>> texts;

        static void finish(std::vector<Entry>& list) {
            std::sort(list.begin(), list.end(),
                      [](const Entry& a, const Entry& b) { return a.box.minx < b.box.minx; });
            double best = -std::numeric_limits<double>::infinity();
            for (Entry& e : list) {
                best = std::max(best, e.box.maxx);
                e.max_before = best;
            }
        }

        static void query(const std::vector<Entry>& list, const BBox& q, std::vector<std::size_t>& out) {
            out.clear();
            auto it = std::upper_bound(list.begin(), list.end(), q.maxx,
                                       [](double x, const Entry& e) { return x < e.box.minx; });
            while (it != list.begin()) {
                --it;
                if (it->max_before < q.minx) break;
                if (it->box.overlaps(q)) out.push_back(it->index);
            }
            std::sort(out.begin(), out.end());
        }

        HitIndex(const Board& board, double clearance)
            : tracks(board.copper_layers.size()),
              curved_tracks(board.copper_layers.size()),
              graphics(board.copper_layers.size()) {
            for (std::size_t i = 0; i < board.tracks.size(); ++i) {
                const Track& t = board.tracks[i];
                if (t.layer < 0 || static_cast<std::size_t>(t.layer) >= tracks.size()) continue;
                const auto l = static_cast<std::size_t>(t.layer);
                if (t.curved) {
                    curved_tracks[l].push_back(i);
                } else {
                    tracks[l].push_back({segment_box(t.a, t.b, half_of(t.width)), 0, static_cast<std::uint32_t>(i)});
                }
            }
            for (auto& list : tracks) finish(list);
            vias.reserve(board.vias.size());
            for (std::size_t i = 0; i < board.vias.size(); ++i) {
                const Via& via = board.vias[i];
                vias.push_back({segment_box(via.at, via.at, half_of(via.widest())), 0, static_cast<std::uint32_t>(i)});
            }
            finish(vias);
            pads.reserve(board.pads.size());
            for (std::size_t i = 0; i < board.pads.size(); ++i) {
                const Pad& pad = board.pads[i];
                BBox b = pad.has_hole() ? segment_box(pad.hole.a, pad.hole.b, pad.hole.radius)
                                        : segment_box(pad.at, pad.at, 0);
                for (const auto& c : pad.copper) {
                    const double grow = c.custom ? clearance : 0;
                    b.minx = std::min(b.minx, c.box.minx - grow);
                    b.miny = std::min(b.miny, c.box.miny - grow);
                    b.maxx = std::max(b.maxx, c.box.maxx + grow);
                    b.maxy = std::max(b.maxy, c.box.maxy + grow);
                }
                pads.push_back({b, 0, static_cast<std::uint32_t>(i)});
            }
            finish(pads);
            for (std::size_t i = 0; i < board.graphics.size(); ++i) {
                const CopperGraphic& g = board.graphics[i];
                if (g.layer < 0 || static_cast<std::size_t>(g.layer) >= graphics.size()) continue;
                BBox b = g.copper.box;
                const double half = g.geom.width > 0 ? g.geom.width * 0.5 : 0.0;
                if (g.geom.shape == GraphicShape::Circle && g.geom.pts.size() >= 2) {
                    const double r = length(g.geom.pts[1] - g.geom.pts[0]) + half;
                    const BBox cb = segment_box(g.geom.pts[0], g.geom.pts[0], r);
                    b.minx = std::min(b.minx, cb.minx);
                    b.miny = std::min(b.miny, cb.miny);
                    b.maxx = std::max(b.maxx, cb.maxx);
                    b.maxy = std::max(b.maxy, cb.maxy);
                } else {
                    for (Vec q : g.geom.pts) {
                        b.minx = std::min(b.minx, q.x - half);
                        b.miny = std::min(b.miny, q.y - half);
                        b.maxx = std::max(b.maxx, q.x + half);
                        b.maxy = std::max(b.maxy, q.y + half);
                    }
                }
                graphics[static_cast<std::size_t>(g.layer)].push_back({b, 0, static_cast<std::uint32_t>(i)});
            }
            for (auto& list : graphics) finish(list);
            for (std::size_t i = 0; i < board.texts.size(); ++i) {
                const auto& t = board.texts[i];
                if (t.strokes.empty() || t.layer < 0 || static_cast<std::size_t>(t.layer) >= tracks.size()) continue;
                if (texts.empty()) texts.resize(tracks.size());
                BBox b = empty_box();
                for (const auto& s : t.strokes) grow(b, segment_box(s.a, s.b, s.radius + clearance));
                texts[static_cast<std::size_t>(t.layer)].push_back({b, 0, static_cast<std::uint32_t>(i)});
            }
            for (auto& list : texts) finish(list);
        }
    };

    // KiCad 10.0.9 EDA_SHAPE::hitTest(p, accuracy) for copper graphics.
    bool graphic_hit(const CopperGraphic& g, Vec p, double minimum) const {
        const GraphicGeom& gm = g.geom;
        const double maxdist = minimum + (gm.width > 0 ? gm.width * 0.5 : 0.0);
        auto kicad_radius = [](Vec d) {
            return std::max(1.0, std::round(std::min(kicad_norm(d), 2147483647.0 / 2.0)));
        };
        switch (gm.shape) {
            case GraphicShape::Line:
                return gm.pts.size() >= 2 && test_segment_hit(p, gm.pts[0], gm.pts[1], maxdist);
            case GraphicShape::Circle: {
                if (gm.pts.size() < 2) return false;
                const double r = kicad_radius(gm.pts[1] - gm.pts[0]);
                const double d = kicad_norm(p - gm.pts[0]);
                return gm.filled ? d <= r + maxdist : std::abs(r - d) <= maxdist;
            }
            case GraphicShape::Arc: {
                if (gm.pts.size() < 3) return false;
                const DrawnArc da = gm.arc_centre
                                        ? DrawnArc{*gm.arc_centre, gm.arc_reversed ? gm.pts[2] : gm.pts[0],
                                                   gm.arc_reversed ? gm.pts[0] : gm.pts[2]}
                                        : drawn_arc(gm.pts[0], gm.pts[1], gm.pts[2]);
                if (kicad_norm(p - da.start) <= maxdist || kicad_norm(p - da.end) <= maxdist) return true;
                const double r = kicad_radius(da.start - da.centre);
                const Vec rel = p - da.centre;
                const double d = kicad_norm(rel);
                if (gm.filled) {
                    if (d > r + maxdist) return false;
                } else if (std::abs(r - d) > maxdist) {
                    return false;
                }
                auto norm_deg = [](double deg) {
                    while (deg < 0.0) deg += 360.0;
                    while (deg >= 360.0) deg -= 360.0;
                    return deg;
                };
                const double sa = norm_deg(kicad_angle_deg(da.start - da.centre));
                const double ea = norm_deg(kicad_angle_deg(da.end - da.centre));
                const double pa = norm_deg(kicad_angle_deg(rel));
                return ea > sa ? (pa >= sa && pa <= ea) : (pa >= sa || pa <= ea);
            }
            case GraphicShape::Rect: {
                if (gm.pts.size() < 2) return false;
                const std::vector<Vec> corners = {
                    gm.pts[0], {gm.pts[1].x, gm.pts[0].y}, gm.pts[1], {gm.pts[0].x, gm.pts[1].y}};
                if (gm.filled) return poly_collide(Polygon({corners}), p, maxdist);
                if (gm.corner_radius > 0) {
                    const auto outline = round_rect_outline(gm.pts[0], gm.pts[1], gm.corner_radius, rules.max_error);
                    return !outline.empty() && poly_collide_edge(outline, p, maxdist);
                }
                for (std::size_t k = 0; k < 4; ++k)
                    if (test_segment_hit(p, corners[k], corners[(k + 1) % 4], maxdist)) return true;
                return false;
            }
            case GraphicShape::Poly:
                if (gm.pts.size() < 3) return false;
                return gm.filled ? poly_collide(Polygon({gm.pts}), p, maxdist)
                                 : poly_collide_edge(gm.pts, p, maxdist);
            case GraphicShape::Curve: {
                if (gm.pts.size() < 4) return false;
                const auto pts = flatten_bezier(gm.pts[0], gm.pts[1], gm.pts[2], gm.pts[3], rules.max_error);
                for (std::size_t k = 1; k < pts.size(); ++k)
                    if (test_segment_hit(p, pts[k - 1], pts[k], maxdist)) return true;
                return false;
            }
        }
        return false;
    }

    // KiCad hit-tests all nets at the centre of a neck. The radius here is
    // the full rule minimum. A via can be a witness even on an unflashed layer.
    void connection_hit(Neck span, int layer, double minimum, DrcResult& result, ResolveCache& cache,
                        const HitIndex& index) const {
        Violation v;
        v.type = vt::kConnectionWidth;
        v.layer = layer;
        v.required = minimum;
        v.actual = v.gap = std::round(kicad_norm(span.a - span.b));
        const Vec mid = (span.a + span.b) * 0.5;
        const Vec p{std::trunc(mid.x), std::trunc(mid.y)};
        v.pos = p;
        v.path = {span.a, span.b};
        std::vector<int> keys;
        auto add = [&](ItemKind kind, std::size_t i, int key) {
            keys.push_back(key);
            v.items.push_back({kind, static_cast<int>(i)});
        };
        const auto mask = std::uint64_t{1} << layer;
        const auto box = segment_box(p, p, minimum + 1);
        std::vector<std::size_t> cand;
        if (layer >= 0 && static_cast<std::size_t>(layer) < index.tracks.size()) {
            const auto l = static_cast<std::size_t>(layer);
            HitIndex::query(index.tracks[l], box, cand);
            const auto& curved = index.curved_tracks[l];
            if (!curved.empty()) {
                cand.insert(cand.end(), curved.begin(), curved.end());
                std::sort(cand.begin(), cand.end());
            }
            for (std::size_t i : cand) {
                const Track& t = board.tracks[i];
                const double reach = minimum + half_of(t.width);
                if (t.curved) {
                    // PCB_ARC::HitTest uses GetWidth() / 2.0, even for an odd width.
                    if (!kicad_arc_hit(t.a, t.mid, t.b, p, minimum + t.width / 2.0)) continue;
                } else {
                    if (!test_segment_hit(p, t.a, t.b, reach)) continue;
                }
                add(ItemKind::Track, i, track_key[i]);
            }
        }
        HitIndex::query(index.vias, box, cand);
        for (std::size_t i : cand) {
            const Via& via = board.vias[i];
            if (!(via.layers & mask)) continue;
            const double reach = minimum + half_of(via.widest());
            if (dot(p - via.at, p - via.at) <= reach * reach) add(ItemKind::Via, i, via_key[i]);
        }
        HitIndex::query(index.pads, box, cand);
        for (std::size_t i : cand) {
            const Pad& pad = board.pads[i];
            if (!(pad.layers & mask) && !pad.has_hole()) continue;
            const double hole = minimum + pad.hole.radius;
            bool hit = pad.has_hole() ? segment_box(pad.hole.a, pad.hole.b, hole).overlaps(segment_box(p, p, 0)) &&
                                            point_distance2(pad.hole.a, pad.hole.b, p) < hole * hole
                                      : dot(p - pad.at, p - pad.at) < minimum * minimum;
            for (const auto& c : pad.copper) {
                if (hit) break;
                // A custom arc's polygon uses its height above the chord and can
                // extend outside the effective shape. GetObjectsAt first queries
                // each subshape box grown by the copper tree clearance.
                if (c.custom) {
                    if (std::none_of(c.parts.begin(), c.parts.end(), [&](const PadPart& part) {
                            return core_box(core_of(c, part), drc_max_clearance + minimum).overlaps(segment_box(p, p, 0));
                        })) continue;
                    for (const auto& outline : custom_outlines(*c.custom, pad.at, pad.angle, rules.max_error, false)) {
                        std::vector<Vec> ring;
                        for (auto q : outline) ring.push_back({static_cast<double>(q.x), static_cast<double>(q.y)});
                        if (near_fill(Polygon({std::move(ring)}), p, minimum)) hit = true;
                    }
                } else if (c.box.overlaps(box)) {
                    std::vector<Vec> ring;
                    for (auto q : pad_polygon(c, pad.at, pad.angle, rules.max_error))
                        ring.push_back({static_cast<double>(q.x), static_cast<double>(q.y)});
                    hit = near_fill(Polygon({std::move(ring)}), p, minimum);
                }
            }
            if (hit) add(ItemKind::Pad, i, pad_key[i]);
        }
        if (layer >= 0 && static_cast<std::size_t>(layer) < index.graphics.size()) {
            HitIndex::query(index.graphics[static_cast<std::size_t>(layer)], box, cand);
            for (std::size_t i : cand) {
                if (graphic_hit(board.graphics[i], p, minimum)) add(ItemKind::Graphic, i, graphic_key[i]);
            }
        }
        // Copper text can identify a neck even though it contributes no
        // polygon to the union. Query the strokes, then apply TextHitTest
        // to the inverse-rotated point in the unrotated text box.
        if (!index.texts.empty()) {
            HitIndex::query(index.texts[static_cast<std::size_t>(layer)], box, cand);
            for (std::size_t i : cand) {
                const auto& t = board.texts[i];
                if (text_key[i] < 0 || std::none_of(t.strokes.begin(), t.strokes.end(), [&](const TextStroke& s) {
                        return segment_box(s.a, s.b, s.radius + drc_max_clearance + minimum).overlaps(segment_box(p, p, 0));
                    })) continue;
                const bool plain = t.kind == Text::Plain;
                const auto bounds = plain ? drawing_text_box(t, board, rules, true) : t.box;
                if (!bounds) {
                    result.connection_width_unchecked = true;
                    continue;
                }
                const Vec q = plain ? kicad_rotate(p - t.at, -text_draw_angle(t)) : p;
                if (bounds->overlaps(segment_box(q, q, minimum))) add(ItemKind::Text, i, text_key[i]);
            }
        }
        const auto nonzones = keys.size();
        for (std::size_t i = 0; i < board.zones.size(); ++i) {
            const Zone& z = board.zones[i];
            if (z.rule_area || !(z.layers & mask)) continue;
            for (const auto& fill : z.fills) {
                if (fill.layer == layer && fill.poly.box().overlaps(box) &&
                    near_fill(fill.poly, p, minimum)) {
                    add(ItemKind::Zone, i, zone_key[i]);
                    break;
                }
            }
        }
        if (keys.empty()) return;
        const auto& rule = resolved(Constraint::ConnectionWidth, keys.front(), keys.size() > 1 ? keys[1] : -1, layer, cache);
        // KiCad visits an unordered set of items, then an unordered set of
        // zones. Only a rule with this search minimum can report this cut.
        // Two different rules can both suppress it. A reported finding
        // includes the rule index, even for equal widths and severities.
        const auto reports = [minimum](const Resolved& r) { return r.min == minimum && r.severity != "ignore"; };
        if (keys.size() > 2 && resolver.has_conditional(Constraint::ConnectionWidth)) {
            const auto end = nonzones >= 2 ? nonzones : keys.size();
            for (std::size_t i = 0; i < (nonzones == 1 ? 1 : end); ++i)
                for (std::size_t j = i + 1; j < end; ++j) {
                    const auto& other = resolved(Constraint::ConnectionWidth, keys[i], keys[j], layer, cache);
                    if (reports(other) != reports(rule) || (reports(rule) && other.rule != rule.rule)) {
                        result.connection_width_unchecked = true;
                        return;
                    }
                }
        }
        if (!reports(rule)) return;
        v.rule = rule.rule;
        v.rule_severity = rule.severity;
        if (rule.rule < 0) v.rule_label = "board setup constraints";
        result.violations.push_back(std::move(v));
    }

    void connection_width(DrcResult& result, ResolveCache& cache, const std::vector<std::size_t>& source,
                          ZonePlaneIndex* planes = nullptr) const {
        if (rules.severity(vt::kConnectionWidth) == "ignore") return;
        const double allowance = 2 * (rules.epsilon + rules.max_error + 500);
        std::set<double> widths;
        if (rules.min_connection > allowance) widths.insert(rules.min_connection);
        if (rules.custom && rules.custom->errors.empty())
            for (const auto& r : rules.custom->rules)
                if (r.applied())
                    for (const auto& c : r.constraints)
                        if (c.type == Constraint::ConnectionWidth && c.min && *c.min > allowance) widths.insert(*c.min);
        if (widths.empty()) return;
        const auto count = std::min<std::size_t>(source.size(), 64);
        // A net can have identical flashed pads and vias on several
        // otherwise different layers. Match the presence and absence of
        // every item, in board order. Exclude tracks, zones and padstacks.
        struct NetCopper {
            PolySet shapes;
            std::vector<std::size_t> cache_ids;
            std::uint64_t same = UINT64_MAX;
            std::uint64_t clear = 0;

            bool add(std::uint64_t layers, std::uint64_t mask, bool stack) {
                if (!(layers & mask)) {
                    same &= ~layers;
                    return false;
                }
                same &= stack ? 0 : layers;
                return !same || !(clear & mask);
            }
        };
        std::map<int, NetCopper> copper;
        // The map keeps the net order and stable addresses across layers.
        std::vector<NetCopper*> vias, pads;
        vias.reserve(board.vias.size());
        pads.reserve(board.pads.size());
        for (int net : flash.via_net) vias.push_back(&copper[net]);
        for (const Pad& pad : board.pads) pads.push_back(&copper[pad.net]);
        OutlineCache layer_outlines;
        std::optional<HitIndex> hit_index;
        for (std::size_t plane = 0; plane < count; ++plane) {
            if (source[plane] != plane) continue;
            const int layer = static_cast<int>(plane);
            const auto mask = std::uint64_t{1} << layer;
            for (auto& [net, c] : copper) {
                c.shapes.clear();
                c.cache_ids.clear();
                c.same = UINT64_MAX;
            }
            try {
                for (std::size_t zi = 0; zi < board.zones.size(); ++zi) {
                    const auto& z = board.zones[zi];
                    if (z.rule_area || !(z.layers & mask)) continue;
                    auto& c = copper[z.net];
                    c.same = 0;
                    for (std::size_t fi = 0; fi < z.fills.size(); ++fi) {
                        const auto& f = z.fills[fi];
                        if (f.layer != layer) continue;
                        const auto& rings = f.poly.rings();
                        for (std::size_t ri = 0; ri < rings.size(); ++ri) {
                            const std::size_t cid = planes ? planes->base[zi][fi] + ri : SIZE_MAX;
                            if (cid != SIZE_MAX) {
                                c.cache_ids.resize(c.shapes.size(), SIZE_MAX);
                                c.cache_ids.push_back(cid);
                            }
                            if (cid != SIZE_MAX && planes->cache.slots[cid].plane) {
                                c.shapes.push_back({});
                            } else {
                                c.shapes.push_back({copper_ring(rings[ri]), {}});
                            }
                        }
                    }
                }
                for (std::size_t i = 0; i < board.tracks.size(); ++i) {
                    const Track& t = board.tracks[i];
                    if (t.layer != layer) continue;
                    auto& c = copper[flash.track_net[i]];
                    c.same = 0;
                    c.shapes.push_back({track_outline(t, &layer_outlines), {}});
                }
                for (std::size_t i = 0; i < board.vias.size(); ++i) {
                    const Via& via = board.vias[i];
                    auto& c = *vias[i];
                    if (c.add(flash.via[i], mask, via.stack != nullptr))
                        c.shapes.push_back({via_outline(via, layer, &layer_outlines), {}});
                }
                for (std::size_t i = 0; i < board.pads.size(); ++i) {
                    const Pad& pad = board.pads[i];
                    auto& c = *pads[i];
                    if (c.add(flash.pad[i], mask, !pad.layer_shape.empty()))
                        for (auto& r : pad_outlines(pad, layer, rules.max_error)) c.shapes.push_back({std::move(r), {}});
                }
                // Resolve the witnesses and rule independently on each layer.
                const auto report = [&](Neck span, double minimum) {
                    if (!hit_index) hit_index.emplace(board, drc_max_clearance);
                    for (auto l = plane; l < count; ++l)
                        if (source[l] == plane) connection_hit(span, static_cast<int>(l), minimum, result, cache, *hit_index);
                };
                for (auto& [net, c] : copper) {
                    if (c.shapes.empty()) continue;
                    auto rings = planes && !c.cache_ids.empty()
                                     ? polyset::fracture_cached(std::move(c.shapes), &planes->cache, c.cache_ids)
                                     : polyset::fracture(std::move(c.shapes));
                    for (const auto& ring : rings)
                        for (double minimum : widths)
                            for (auto span : copper_necks(ring, minimum - allowance)) {
                                c.same = 0;
                                report(span, minimum);
                            }
                    // Save only a completed search with no geometric candidate.
                    // A rule that hides a neck on this layer may allow it on another.
                    c.clear |= c.same;
                }
            } catch (const std::runtime_error&) {
                result.connection_width_unchecked = true;
            }
        }
    }

    // Copper zones of one net and one priority whose outlines overlap or touch on a layer both are
    // on (testZonesToZones): KiCad can't tell which of them to fill first. No net is a net here,
    // and the outlines count, so zones that are not filled are tested too. A teardrop is not a
    // zone here. Check each shared copper layer enabled on the board.
    void zones_intersect(DrcResult& result) const {
        if (rules.severity(vt::kZonesIntersect) == "ignore") return;
        std::map<std::pair<int, int>, std::vector<std::size_t>> groups;  // by net and priority
        for (std::size_t i = 0; i < board.zones.size(); ++i) {
            const Zone& z = board.zones[i];
            if (!z.rule_area && !z.teardrop && z.layers && !z.outline.empty()) groups[{z.net, z.priority}].push_back(i);
        }
        for (auto& [key, group] : groups) {
            if (group.size() < 2) continue;
            // KiCad's m_DRCCopperZones lists board zones before footprint zones (by footprint order).
            std::stable_sort(group.begin(), group.end(), [&](std::size_t a, std::size_t b) {
                const int fa = board.zones[a].footprint, fb = board.zones[b].footprint;
                if ((fa < 0) != (fb < 0)) return fa < 0;
                return fa < fb;
            });
            std::vector<ZoneOutline> zone_outlines;
            zone_outlines.reserve(group.size());
            for (std::size_t i : group) {
                const Zone& z = board.zones[i];
                zone_outlines.emplace_back(z.kicad_outline.empty() ? z.outline : z.kicad_outline);
            }
            for (std::size_t i = 0; i < group.size(); ++i)
                for (std::size_t j = i + 1; j < group.size(); ++j) {
                    const std::uint64_t shared = board.zones[group[i]].layers & board.zones[group[j]].layers & all_layers();
                    if (!shared || !zone_outlines[i].box().overlaps(zone_outlines[j].box())) continue;
                    const std::optional<Vec> at = outlines_meet(zone_outlines[i], zone_outlines[j]);
                    const Zone& za = board.zones[group[i]];
                    const Zone& zb = board.zones[group[j]];
                    // A hit between KiCad's triangles also confirms an overlap
                    // when another part of either outline has a small detail.
                    const auto exact = at ? kicad_zones_intersect_pos(za.kicad_outline.empty() ? za.outline : za.kicad_outline,
                                                                      zb.kicad_outline.empty() ? zb.outline : zb.kicad_outline)
                                          : std::nullopt;
                    if (!exact && !same_in_kicad(zone_outlines[i], zone_outlines[j], at.has_value())) {
                        ++result.zone_pairs_unchecked;
                        continue;
                    }
                    if (!at) continue;
                    const Vec pos = exact ? Vec{static_cast<double>(exact->x), static_cast<double>(exact->y)} : *at;
                    for (auto layers = shared; layers; layers &= layers - 1)
                        zone_violation(vt::kZonesIntersect, 0, Requirement{}, std::countr_zero(layers), {0, pos, pos},
                                       {ItemKind::Zone, static_cast<int>(group[i])}, {ItemKind::Zone, static_cast<int>(group[j])},
                                       result.violations);
                }
        }
    }

    // Track width, via diameter, via drill and annular ring, as KiCad checks them: against the
    // min and the max of the constraint that applies, with no epsilon (sizes are whole nm). And the
    // length of each track and arc, when a custom rule asks for it.
    // Microvias get their net class's diameter and the board's microvia drill minimum, and their
    // drill its own violation type.
    void single_item_checks(std::vector<Violation>& out, ResolveCache& cache, std::size_t& unchecked_lengths) const {
        auto check = [&](Constraint c, double actual, int key, int layer, const char* type, int vlayer, Vec pos, ItemRef ref) {
            Requirement q;
            std::optional<double> minimum, maximum;
            if (custom[static_cast<int>(c)]) {
                const Resolved& r = resolved(c, key, -1, layer, cache);
                if (r.severity == "ignore") return;
                q.res = &r;
                minimum = r.min;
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
                minimum = r.min;
            }
            double required = 0;
            // KiCad tests both bounds. The second test replaces the displayed limit.
            if ((c == Constraint::TrackSegmentLength || c == Constraint::TrackWidth) && maximum && actual > *maximum)
                required = *maximum;
            else if (minimum && actual < *minimum && (*minimum > 0 || c == Constraint::HoleSize)) required = *minimum;
            else if (maximum && actual > *maximum) required = *maximum;
            else return;
            Violation v;
            v.type = type;
            v.actual = actual;
            v.gap = actual;
            v.required = required;
            v.under_min = actual > required && minimum && *minimum > 0 && actual < *minimum;
            v.layer = vlayer;
            v.pos = pos;
            v.items = {ref};
            tag(v, q);
            out.push_back(std::move(v));
        };
        for (std::size_t i = 0; (parts.track_width || parts.track_length) && i < board.tracks.size(); ++i) {
            const Track& t = board.tracks[i];
            Vec pos = t.arc ? t.a : (t.a + t.b) * 0.5;  // KiCad marks an arc at its start
            if (parts.track_width)
                check(Constraint::TrackWidth, t.width, track_key[i], t.layer, vt::kTrackWidth, t.layer, pos,
                      {ItemKind::Track, static_cast<int>(i)});
            if (parts.track_length && custom[static_cast<int>(Constraint::TrackSegmentLength)])
                check(Constraint::TrackSegmentLength, track_length(t), track_key[i], t.layer, vt::kTrackSegmentLength, t.layer, pos,
                      {ItemKind::Track, static_cast<int>(i)});
        }
        for (std::size_t i = 0; parts.via_sizes && i < board.vias.size(); ++i) {
            const Via& v = board.vias[i];
            ItemRef r{ItemKind::Via, static_cast<int>(i)};
            const auto drill = drill_value(i);
            // KiCad checks each unique padstack layer once, and the drill once per via.
            for (std::uint64_t m = v.stack ? v.stack->rule_layers : 1; m; m &= m - 1) {
                const int l = std::countr_zero(m);
                const int reported = v.stack ? l : -1;
                const double size = v.size_on(l);
                check(Constraint::ViaDiameter, size, via_key[i], l, vt::kViaDiameter, reported, v.at, r);
                if (!drill) continue;
                const double ring = std::abs(std::floor(size / 2) - std::floor(v.drill / 2));
                check(Constraint::AnnularWidth, ring, via_key[i], l, vt::kAnnular, reported, v.at, r);
            }
            if (drill) check(Constraint::HoleSize, *drill, via_key[i], -1, v.micro ? vt::kMicroviaDrill : vt::kDrill, -1, v.at, r);
        }
    }

    // A pad override wins over rules on the pad and its parent. The minimum
    // applies only to the pad. The gap rule supplies the marker's severity.
    template <class Resolve>
    std::optional<std::pair<double, Resolved>> thermal_rules(std::size_t zi, std::size_t pi, Resolve resolve) {
        const auto& z = board.zones[zi];
        const auto& p = board.pads[pi];
        const auto* parent = board.footprint_at(p.footprint);
        auto inherited = [&](Constraint c) -> Resolved {
            if (!custom[static_cast<int>(c)]) return {};
            auto r = resolve(c, pad_key[pi]);
            if (r.rule < 0 && parent) {
                const int fp = footprint_key(p.footprint);
                r = resolve(c, fp);
            }
            return r;
        };
        double mode = p.zone_connect;
        if (mode < 0) {
            const int fp = parent ? parent->zone_connect : -1;
            mode = inherited(Constraint::ZoneConnection).min.value_or(fp < 0 ? z.zone_connect : fp);
        }
        if (mode != 1 && !(mode == 3 && p.attr == PadAttr::PTH)) return std::nullopt;
        const auto& minimum = resolve(Constraint::MinSpokes, pad_key[pi]);
        if (minimum.severity == "ignore" || minimum.min.value_or(0) <= 0) return std::nullopt;
        Resolved gap;
        if (p.thermal_gap.value_or(0) > 0) gap.min = p.thermal_gap;
        else gap = inherited(Constraint::ThermalGap);
        if (gap.severity == "ignore") return std::nullopt;
        return std::pair{*minimum.min, std::move(gap)};
    }

    void thermal_check(DrcResult& res, std::size_t zi, std::size_t pi, int layer,
                       const std::vector<IslandState>& states, ResolveCache& cache) {
        const auto& z = board.zones[zi];
        const auto& p = board.pads[pi];
        const auto settings = thermal_rules(zi, pi, [&](Constraint c, int key) -> const Resolved& {
            return resolved(c, key, zone_key[zi], layer, cache);
        });
        if (!settings) return;
        const auto& [minimum, gap] = *settings;
        const auto spokes = count_spokes(board, flash.graph, pi, z, states, layer, gap.min.value_or(z.thermal_gap),
                                         minimum, rules.max_error);
        res.thermals_unchecked |= spokes.unchecked;
        const int proxies = p.copper_on(layer).custom_spokes;
        const double required = proxies ? proxies : minimum;
        if ((!spokes.count && !spokes.ignored) || spokes.count >= required) return;
        Violation v;
        v.type = vt::kStarved;
        v.layer = layer;
        v.items = {{ItemKind::Zone, static_cast<int>(zi)}, {ItemKind::Pad, static_cast<int>(pi)}};
        v.pos = spokes.pos;
        v.actual = v.gap = spokes.count;
        v.required = required;
        v.ignored_spokes = spokes.ignored;
        v.rule = gap.rule;
        v.rule_severity = gap.severity;
        res.violations.push_back(std::move(v));
    }

    void zone_connections(DrcResult& res) {
        const bool isolated = res.checks.has(vt::kIsolated) && rules.severity(vt::kIsolated) != "ignore";
        const bool thermal = res.checks.has(vt::kStarved) && rules.severity(vt::kStarved) != "ignore";
        if (board.zones.empty() || (!isolated && !thermal)) return;
        const auto states = island_states(board, flash.graph);
        ResolveCache cache = make_cache();
        std::vector<std::vector<std::size_t>> pads(board.nets.size());
        if (thermal)
            for (std::size_t i = 0; i < board.pads.size(); ++i)
                if (board.pads[i].net > 0) pads[board.pads[i].net].push_back(i);
        for (std::size_t zi = 0; zi < board.zones.size(); ++zi) {
            const auto& z = board.zones[zi];
            if (z.rule_area || z.teardrop || z.fills.empty()) continue;
            std::uint64_t filled = 0;
            for (std::size_t f = 0; f < z.fills.size(); ++f) {
                const auto& fill = z.fills[f];
                filled |= layer_bit(fill.layer);
                if (!isolated || states[zi][f] != IslandState::Isolated) continue;
                Violation v;
                v.type = vt::kIsolated;
                v.layer = fill.layer;
                v.pos = fill.poly.edge_a(0);
                v.items = {{ItemKind::Zone, static_cast<int>(zi)}};
                res.violations.push_back(std::move(v));
            }
            if (!thermal || z.net <= 0) continue;
            for (auto pi : pads[z.net]) {
                auto layers = filled & flash.pad[pi] & z.layers;
                if (!layers || !pad_box(board.pads[pi]).overlaps(outline(zi).box())) continue;
                for (; layers; layers &= layers - 1) thermal_check(res, zi, pi, lowest_layer(layers), states[zi], cache);
            }
        }
    }

    // KiCad selects items before it measures them. Two rules can select
    // different parts of the same net. Each part uses its own rule's limits.
    // A rule can hold length, skew and via_count constraints; all three share
    // the union of items selected for that parent rule.
    void length_checks(DrcResult& res) {
        const bool any_len = custom[static_cast<int>(Constraint::Length)];
        const bool any_skew = custom[static_cast<int>(Constraint::Skew)];
        const bool any_via = custom[static_cast<int>(Constraint::ViaCount)];
        if ((!any_len || rules.severity(vt::kLength) == "ignore") &&
            (!any_skew || rules.severity(vt::kSkew) == "ignore") &&
            (!any_via || rules.severity(vt::kViaCount) == "ignore"))
            return;
        ResolveCache cache = make_cache();
        const auto& graph = flash.graph;
        std::map<int, std::map<int, std::vector<std::uint32_t>>> groups;
        auto layer = [&](const CopperNode& n) {
            if (n.kind == CopperKind::Track) return board.tracks[n.index].layer;
            if (n.kind == CopperKind::Via) return board.vias[n.index].drill_start;
            return 0;  // PAD::GetLayer() on load, independent of the pad's layer set
        };
        auto node_ref = [&](const CopperNode& n) -> ItemRef {
            return {n.kind == CopperKind::Track ? ItemKind::Track :
                    n.kind == CopperKind::Via ? ItemKind::Via : ItemKind::Pad, n.index};
        };
        auto check_marker = [&](Violation& v, const std::vector<std::uint32_t>& ids) {
            if (ids.size() < 2 || route_markers.empty()) return;
            for (const auto id : ids)
                if (names_route_item(v.type, node_ref(graph.nodes[id]))) {
                    v.exclusion = Violation::kUnconfirmed;
                    return;
                }
        };
        auto node_pos = [&](const CopperNode& n) -> Vec {
            return n.kind == CopperKind::Track ? board.tracks[n.index].a :
                   n.kind == CopperKind::Via ? board.vias[n.index].at : board.pads[n.index].at;
        };
        for (std::uint32_t id = 0; id < graph.tracks + graph.vias + graph.pads; ++id) {
            const auto& n = graph.nodes[id];
            if (!n.layers) continue;
            const int key = n.kind == CopperKind::Track ? track_key[n.index] :
                            n.kind == CopperKind::Via ? via_key[n.index] : pad_key[n.index];
            const int l = layer(n);
            std::array<int, 3> matched{-1, -1, -1};
            int nmatch = 0;
            auto pick = [&](Constraint c) {
                const auto& match = resolved(c, key, -1, l, cache);
                if (match.rule < 0 || match.severity == "ignore") return;
                for (int j = 0; j < nmatch; ++j)
                    if (matched[static_cast<std::size_t>(j)] == match.rule) return;
                matched[static_cast<std::size_t>(nmatch++)] = match.rule;
                groups[match.rule][n.net].push_back(id);
            };
            if (any_len) pick(Constraint::Length);
            if (any_skew) pick(Constraint::Skew);
            if (any_via) pick(Constraint::ViaCount);
        }
        struct Measured {
            int net = 0;
            std::string_view name;
            const std::vector<std::uint32_t>* ids = nullptr;
            std::optional<NetLength> length;
        };
        for (const auto& [rule_idx, by_net] : groups) {
            const auto& rule = rules.custom->rules[rule_idx];
            const RuleConstraint* len_c = nullptr;
            const RuleConstraint* skew_c = nullptr;
            const RuleConstraint* via_c = nullptr;
            for (const auto& k : rule.constraints) {
                if (k.type == Constraint::Length) len_c = &k;
                else if (k.type == Constraint::Skew) skew_c = &k;
                else if (k.type == Constraint::ViaCount) via_c = &k;
            }
            const bool want_len = res.checks.has(vt::kLength) && len_c && rules.severity(vt::kLength) != "ignore" && (len_c->min || len_c->max);
            const bool want_skew = res.checks.has(vt::kSkew) && skew_c && rules.severity(vt::kSkew) != "ignore" && (skew_c->min || skew_c->max);
            const bool want_via = res.checks.has(vt::kViaCount) && via_c && rules.severity(vt::kViaCount) != "ignore" && (via_c->min || via_c->max);
            if (!want_len && !want_skew && !want_via) continue;
            if (want_via) {
                for (const auto& [net, ids] : by_net) {
                    int count = 0;
                    for (auto id : ids)
                        if (graph.nodes[id].kind == CopperKind::Via && rules.use_height_for_length_calcs) ++count;
                    Violation v;
                    if (via_c->max && count > *via_c->max) v.required = *via_c->max;
                    else if (via_c->min && count < *via_c->min) v.required = *via_c->min;
                    else continue;
                    v.type = vt::kViaCount;
                    check_marker(v, ids);
                    v.actual = v.gap = count;
                    v.rule = rule_idx;
                    v.rule_severity = rule.severity;
                    const auto& first = graph.nodes[ids.front()];
                    v.layer = layer(first);
                    if (first.kind == CopperKind::Track) {
                        const auto& track = board.tracks[first.index];
                        v.pos = track.curved ? track.geom.c : track.a;
                    } else {
                        v.pos = node_pos(first);
                    }
                    v.items.reserve(ids.size());
                    for (auto id : ids) v.items.push_back(node_ref(graph.nodes[id]));
                    res.violations.push_back(std::move(v));
                }
            }
            if (!want_len && !want_skew) continue;
            std::vector<Measured> measured;
            measured.reserve(by_net.size());
            for (const auto& [net, ids] : by_net) {
                auto length = measure_length(board, flash, rules, ids);
                if (!length) ++res.net_lengths_unchecked;
                measured.push_back({net, world.net_name(net), &ids, length});
            }
            if (want_len) {
                for (const auto& m : measured) {
                    if (!m.length) continue;
                    Violation v;
                    v.actual = v.gap = static_cast<double>(m.length->total());
                    if (len_c->min && v.actual < *len_c->min) v.required = *len_c->min;
                    else if (len_c->max && v.actual > *len_c->max) v.required = *len_c->max;
                    else continue;
                    v.type = vt::kLength;
                    check_marker(v, *m.ids);
                    v.rule = rule_idx;
                    v.rule_severity = rule.severity;
                    // RC_ITEM writes the first two IDs from a set of pointers.
                    // Use graph order so that repeated runs give the same witnesses.
                    const auto& first = graph.nodes[m.ids->front()];
                    v.layer = layer(first);
                    v.pos = node_pos(first);
                    for (auto id : *m.ids) {
                        v.items.push_back(node_ref(graph.nodes[id]));
                        if (v.items.size() == 2) break;
                    }
                    res.violations.push_back(std::move(v));
                }
            }
            if (want_skew) {
                auto check_group = [&](const std::vector<const Measured*>& entries) {
                    if (entries.empty()) return;
                    const Measured* ref = nullptr;
                    std::int64_t max_len = 0;
                    for (const Measured* e : entries) {
                        if (!e->length) return;  // already counted in net_lengths_unchecked
                        const std::int64_t total = e->length->total();
                        if (!ref || total > max_len) {
                            max_len = total;
                            ref = e;
                        }
                    }
                    for (const Measured* e : entries) {
                        const std::int64_t diff = e->length->total() - max_len;
                        // KiCad converts (ent.total - maxLength) to signed 32-bit int and calls abs().
                        if (diff < -2147483647LL) {
                            ++res.net_lengths_unchecked;
                            continue;
                        }
                        const double abs_skew = static_cast<double>(-diff);
                        std::optional<double> req;
                        if (skew_c->max && abs_skew > *skew_c->max) req = *skew_c->max;
                        else if (skew_c->min && e != ref && abs_skew < *skew_c->min) req = *skew_c->min;
                        if (!req) continue;
                        Violation v;
                        v.type = vt::kSkew;
                        v.nets = {e->net};
                        res.skew_targets[{rule_idx, e->net}] = {ref->net, max_len};
                        check_marker(v, *e->ids);
                        v.actual = v.gap = static_cast<double>(diff);
                        v.required = *req;
                        v.rule = rule_idx;
                        v.rule_severity = rule.severity;
                        // KiCad's checkSkews calls SetItems() in a loop, keeping one witness item.
                        // Use the first item in graph order for repeatable output.
                        const auto& first = graph.nodes[e->ids->front()];
                        v.layer = layer(first);
                        v.pos = node_pos(first);
                        v.items.push_back(node_ref(first));
                        res.violations.push_back(std::move(v));
                    }
                };
                if (skew_c->within_diff_pairs) {
                    // KiCad puts matched connections in std::map<int, CONNECTION> keyed by netcode,
                    // pairs each net with its DpCoupledNet, and erases the partner so each pair is
                    // tested once with the lower-netcode net first.
                    std::map<int, const Measured*> by_code;
                    for (const auto& m : measured) by_code.emplace(m.net, &m);
                    std::set<int> consumed;
                    for (const auto& [code, m] : by_code) {
                        if (consumed.count(code)) continue;
                        const int other = code > 0 && static_cast<std::size_t>(code) < partner.size() ? partner[code] : -1;
                        if (other <= 0 || consumed.count(other)) continue;
                        auto it = by_code.find(other);
                        if (it == by_code.end()) continue;
                        consumed.insert(other);
                        check_group({m, it->second});
                    }
                } else {
                    std::vector<const Measured*> sorted;
                    sorted.reserve(measured.size());
                    for (const auto& m : measured) sorted.push_back(&m);
                    std::sort(sorted.begin(), sorted.end(), [](const Measured* a, const Measured* b) { return a->name < b->name; });
                    check_group(sorted);
                }
            }
        }
    }

    void unconnected_checks(DrcResult& res) const {
        if (rules.severity(vt::kUnconnected) == "ignore") return;
        const auto& graph = flash.graph;
        const auto tree = find_unconnected(board, graph);
        auto ref = [&](std::uint32_t id) {
            const auto& n = graph.nodes[id];
            const auto kind = n.kind == CopperKind::Track ? ItemKind::Track :
                              n.kind == CopperKind::Via ? ItemKind::Via :
                              n.kind == CopperKind::Graphic ? ItemKind::Graphic :
                              n.kind == CopperKind::Pad ? ItemKind::Pad : ItemKind::Zone;
            return ItemRef{kind, n.index};
        };
        for (const auto& nodes : tree.clusters) {
            auto& cluster = res.split_clusters.emplace_back(SplitCluster{graph.nodes[nodes.front()].net, {}, {}});
            for (auto id : nodes) {
                cluster.items.push_back(ref(id));
                if (graph.nodes[id].kind == CopperKind::Island) continue;
                for (auto j : graph.neighbours(id))
                    if (graph.nodes[j].kind == CopperKind::Island) cluster.zone_links.push_back(graph.nodes[j].index);
            }
            auto& links = cluster.zone_links;
            std::sort(links.begin(), links.end());
            links.erase(std::unique(links.begin(), links.end()), links.end());
        }
        for (const auto& edge : tree.edges) {
            Violation v;
            v.type = vt::kUnconnected;
            v.pos = edge.pos;
            v.items = {ref(edge.source), ref(edge.target)};
            v.nets = {graph.nodes[edge.source].net, graph.nodes[edge.target].net};
            res.violations.push_back(std::move(v));
        }
    }

    // Tracks and vias that end in nothing (hd/dangling.hpp). A via_dangling rule can change a
    // via's severity or, with "ignore", drop its finding; tracks have no such rule.
    void dangling_checks(std::vector<Violation>& out, ResolveCache& cache) const {
        if (rules.severity(vt::kTrackDangling) == "ignore" && rules.severity(vt::kViaDangling) == "ignore") return;
        for (const Dangling& d : find_dangling(board, flash, rules.max_error)) {
            const auto i = static_cast<std::size_t>(d.index);
            Violation v;
            v.type = d.via ? vt::kViaDangling : vt::kTrackDangling;
            v.layer = d.via ? board.vias[i].layer_from : board.tracks[i].layer;
            v.pos = d.pos;
            v.items = {{d.via ? ItemKind::Via : ItemKind::Track, d.index}};
            if (d.via && custom[static_cast<int>(Constraint::ViaDangling)]) {
                Requirement q;
                q.res = &resolved(Constraint::ViaDangling, via_key[i], -1, v.layer, cache);
                if (q.res->severity == "ignore") continue;
                tag(v, q);
            }
            out.push_back(std::move(v));
        }
    }

    // Assertion rules: every rule against every item (assertions.hpp). `partial` gets the rules
    // that can fail on something HyperDRC does not know.
    void assertion_checks(std::vector<Violation>& out, std::vector<std::pair<int, std::string>>& partial) {
        const std::vector<AssertionRule> list = assertion_rules(rules);
        if (list.empty()) return;
        std::vector<std::vector<std::string>> unknown_kinds(list.size());
        auto unsure = [&](std::size_t r, const RuleItem& it) {
            auto& kinds = unknown_kinds[r];
            const std::string kind(item_type_name(it));
            if (std::find(kinds.begin(), kinds.end(), kind) == kinds.end()) kinds.push_back(kind);
        };
        // `layer`: KiCad's GetLayer() for the item; `shown`: the copper layer to report.
        auto check = [&](const RuleItem& it, int layer, ItemRef ref, Vec pos, int shown) {
            for (std::size_t r = 0; r < list.size(); ++r) {
                const Asserted a = check_assertion(list[r], world, it, layer);
                if (a == Asserted::Pass) continue;
                if (a == Asserted::Unknown) {
                    unsure(r, it);
                    continue;
                }
                Violation v;
                v.type = vt::kAssertion;
                v.layer = shown;
                v.pos = pos;
                v.items = {ref};
                v.rule = list[r].index;
                v.rule_severity = list[r].rule->severity;
                v.rule_label = rule_label(v.rule) + " asserts " + list[r].test->text;
                out.push_back(std::move(v));
            }
        };
        auto classed = [&](RuleItem it, int key) {
            const auto& cached = rule_items[static_cast<std::size_t>(key)];
            it.area_class = cached.area_class;
            it.paths = cached.paths;
            it.path_changes = cached.path_changes;
            return it;
        };
        for (std::size_t i = 0; i < board.tracks.size(); ++i) {
            const Track& t = board.tracks[i];
            check(classed(track_item(i), track_key[i]), t.layer, {ItemKind::Track, static_cast<int>(i)},
                  t.arc ? kicad_arc_center(t.a, t.mid, t.b) : t.a, t.layer);
        }
        for (std::size_t i = 0; i < board.vias.size(); ++i) {
            const Via& v = board.vias[i];
            check(classed(via_item(i), via_key[i]), v.layer_from, {ItemKind::Via, static_cast<int>(i)}, v.at, -1);
        }
        for (std::size_t i = 0; i < board.pads.size(); ++i) {
            const Pad& p = board.pads[i];
            RuleItem it = classed(pad_item(i), pad_key[i]);
            if (!p.layers && !p.has_hole()) it.unknown |= unknown::kCourtyards;  // no copper: its shape isn't kept
            check(it, 0, {ItemKind::Pad, static_cast<int>(i)}, p.at, -1);
        }
        for (std::size_t i = 0; i < board.zones.size(); ++i) {
            const RuleItem it = classed(zone_item(i), zone_key[i]);
            const int own = it.layer == kManyLayers ? -1 : it.layer;
            check(it, own, {ItemKind::Zone, static_cast<int>(i)}, item_pos(ItemKind::Zone, static_cast<int>(i)), own < kTechLayer ? own : -1);
        }
        for (std::size_t i = 0; i < board.footprints.size(); ++i) {
            RuleItem it = footprint_item(i);
            if (!areas.calls.empty()) it.area_class = area_class_of(ItemKind::Footprint, it.footprint);
            // KiCad's shape of a footprint has its graphics too, on every layer for a courtyard.
            it.unknown = unknown::kCourtyards | (board.unread_copper || !board.graphics.empty() ? unknown::kEnclosed : 0u);
            check(it, it.layer, {ItemKind::Footprint, it.footprint}, board.footprints[i].at, it.layer);
        }
        for (std::size_t i = 0; i < board.graphics.size(); ++i) {
            const RuleItem it = classed(graphic_item(i), graphic_key[i]);
            check(it, it.layer, {ItemKind::Graphic, static_cast<int>(i)}, graphic_position(board.graphics[i].geom), it.layer);
        }
        for (int e : first_edge) {  // one item each, whatever its number of pieces
            if (e < 0) continue;
            const EdgeSeg& g = board.edges[static_cast<std::size_t>(e)];
            RuleItem it = edge_item(static_cast<std::size_t>(e), true);
            it.unknown |= unknown::kCourtyards;
            // KiCad places the marker at the original graphic's position. The
            // first clearance segment can start elsewhere on the outline.
            const auto source = static_cast<std::size_t>(g.item);
            const Vec pos = source < board.edge_shapes.size() ? graphic_position(board.edge_shapes[source])
                            : g.curved && g.kind != "gr_poly" && g.kind != "fp_poly" ? g.geom.c : g.a;
            check(it, it.layer, {ItemKind::Edge, e}, pos, -1);
        }
        const std::vector<RuleItem> unread = unread_items(board);
        for (std::size_t r = 0; r < list.size(); ++r) {
            for (const RuleItem& it : unread)
                if (check_assertion(list[r], world, it, it.layer) != Asserted::Pass) unsure(r, it);
            const std::string why = partial_reason(unknown_kinds[r], board.skipped_items > 0);
            if (!why.empty()) partial.emplace_back(list[r].index, why);
        }
    }
};

// Slivers belong to the layer, with no item IDs. Keep every tip, including
// two tips on the same layer. Collect layers in stack order after the workers finish.
std::vector<Violation> copper_slivers(const Board& board, const Rules& rules, DrcResult& res,
                                      const std::vector<std::size_t>& source, ZonePlaneIndex* planes = nullptr) {
    if (rules.severity(vt::kCopperSliver) == "ignore") return {};
    const auto count = board.copper_layers.size();
    // Text contributes to slivers only. Keep the common planes for the
    // width check. Split off layers with text before we compare tips.
    std::vector<bool> has_text(count);
    for (const auto& text : board.texts)
        if (static_cast<std::size_t>(text.layer) < count && (!text.hidden || text.kind == Text::Box))
            has_text[static_cast<std::size_t>(text.layer)] = true;
    std::vector<std::size_t> first(count, count), tip_layer(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto& layer = first[source[i]];
        if (!has_text[i] && layer == count) layer = i;
        tip_layer[i] = has_text[i] ? i : layer;
    }
    std::vector<std::optional<std::vector<polyset::Sliver>>> layers(count);
    std::vector<std::exception_ptr> errors(count);
    std::atomic<std::size_t> next{0};
    const auto check = [&] {
        // One worker owns each group of identical fills. Text can change
        // the union and its scan lines, but cannot change the input planes.
        for (auto group = next.fetch_add(1); group < count; group = next.fetch_add(1)) {
            if (source[group] != group) continue;
            for (auto i = group; i < count; ++i) {
                if (source[i] != group || tip_layer[i] != i) continue;
                try {
                    const int layer = static_cast<int>(i);
                    auto copper = layer_copper(board, layer, rules.max_error, planes, static_cast<int>(group));
                    if (!copper) continue;
                    auto tips = polyset::slivers(*copper);
                    // Separate components can change the order of the
                    // contours. Only the full union gives KiCad's order.
                    if (planes && tips.size() > 1 && copper->size() > 1) {
                        copper = layer_copper(board, layer, rules.max_error);
                        if (!copper) continue;
                        tips = polyset::slivers(*copper);
                    }
                    layers[i] = std::move(tips);
                } catch (const std::overflow_error&) {
                    // A union can span more than the range even when each input fits.
                } catch (...) {
                    errors[i] = std::current_exception();
                }
            }
        }
    };
    {
        std::vector<std::thread> pool;
        for (int i = 1; i < res.threads_used && static_cast<std::size_t>(i) < count; ++i) pool.emplace_back(check);
        check();
        for (auto& t : pool) t.join();
    }
    std::vector<Violation> out;
    for (std::size_t i = 0; i < count; ++i) {
        if (errors[i]) std::rethrow_exception(errors[i]);
        const auto& tips = layers[tip_layer[i]];
        if (!tips) {
            ++res.sliver_layers_unchecked;
            continue;
        }
        for (const auto& tip : *tips) {
            Violation v;
            v.type = vt::kCopperSliver;
            v.actual = v.gap = tip.angle;
            v.required = polyset::sliver_angle;
            v.pos = {static_cast<double>(tip.tip.x), static_cast<double>(tip.tip.y)};
            v.layer = static_cast<int>(i);
            out.push_back(std::move(v));
        }
    }
    return out;
}

// Group copper violations for one pair before checking which layers each covers.
std::string_view type_group(const std::string& t) {
    if (t == vt::kClearance || t == vt::kShorting || t == vt::kTracksCrossing) return vt::kClearance;
    return t;
}

auto violation_key(const Violation& v) {
    ItemRef none{ItemKind::Track, -1};
    const ItemRef& a = v.items.empty() ? none : v.items[0];
    const ItemRef& b = v.items.size() < 2 ? none : v.items[1];
    // One item can fail the assertions of several rules, or emit numbered padstack/net-tie findings.
    const bool text_max = a.kind == ItemKind::Text && v.actual > v.required;
    // A simple mask opening can expose several pairs with the same first item.
    const ItemRef& third = v.type == vt::kMaskBridge && v.items.size() == 3 ? v.items[2] : none;
    return std::make_tuple(type_group(v.type), ref_key(a), ref_key(b), ref_key(third), text_max,
                           v.layer < -1 || v.type == vt::kZonesIntersect ? v.layer : 0, v.unreported,
                           v.type == vt::kAssertion ? v.rule : -1, v.part);
}

// KiCad stroke text (STROKE_FONT::GetTextAsGlyphs,
// FONT::StringBoundaryLimits and EDA_TEXT::GetTextBox). Advances in
// 1/21 of the character width, measured with KiCad 10.0.9.
std::optional<BBox> drawing_text_box(const Text& t, const Board& board, const Rules& rules, bool local) {
    static constexpr int advance[] = {
        16, 10, 16, 21, 20, 24, 26, 10, 14, 14, 16, 26, 10, 26, 10, 22,
        20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 10, 10, 26, 26, 26, 18,
        27, 18, 21, 21, 21, 19, 18, 21, 22, 10, 16, 21, 17, 24, 22, 22,
        21, 22, 21, 20, 16, 22, 18, 24, 20, 18, 20, 14, 14, 14, 12, 16,
        8, 19, 19, 18, 19, 18, 12, 19, 19, 10, 10, 17, 11, 28, 19, 19,
        19, 19, 13, 17, 12, 19, 16, 22, 17, 16, 17, 14, 20, 14, 15};
    if ((t.kind != Text::Plain && t.kind != Text::Dimension) || t.outline) return std::nullopt;
    const auto shown = measured_text(t, board, rules);
    if (!shown) return std::nullopt;
    if (shown->find("@{") != std::string::npos) return std::nullopt;
    // FONT::drawMarkup merges one box per run. A script changes the
    // glyph size and baseline, but returns to the original baseline.
    const double pen = 2 * std::round(1.5 * t.thickness);
    double width = 0, height = 0, extra = 0;
    std::string_view text = *shown;
    if (text.ends_with('\n')) text.remove_suffix(1);
    const auto breaks = std::count(text.begin(), text.end(), '\n');
    for (int i = 0; i <= breaks; ++i) {
        const auto end = text.find('\n');
        auto line = text.substr(0, end);
        const bool overbar = line.find("~{") != line.npos;
        double cursor = 0, right = 0, extent = 0;
        while (!line.empty()) {
            const char mark = line.front();
            const bool markup = line.size() >= 2 && line[1] == '{' && (mark == '~' || mark == '_' || mark == '^');
            const bool script = markup && mark != '~';
            const double size = t.width * (script ? 0.8 : 1.0);
            if (markup) line.remove_prefix(2);
            const auto start = cursor;
            while (!line.empty()) {
                const char c = line.front();
                if (c < ' ' || c > '~') return std::nullopt;
                if (markup && c == '}') break;
                if (line.size() >= 2 && line[1] == '{' && (c == '~' || c == '_' || c == '^')) {
                    if (markup) return std::nullopt;
                    break;
                }
                cursor += std::round(size * advance[c - ' '] / 21);
                line.remove_prefix(1);
            }
            if (markup) {
                if (line.empty()) return std::nullopt;
                line.remove_prefix(1);
            }
            if (cursor == start) continue;
            right = std::max(right, cursor - std::round(0.2 * size));
            const double glyph = t.height * (script ? 0.8 : 1.0);
            const double baseline = script ? std::trunc(glyph * (mark == '_' ? 0.15 : -0.35)) : 0;
            extent = std::max(extent, std::trunc(glyph - baseline));
        }
        width = std::max(width, right + pen);
        if (i == 0) {
            extent += pen;
            extra = std::round(extent * 0.17);
            height = extent + extra + (overbar ? std::trunc(extent / 6) : 0);
        }
        if (end != text.npos) text.remove_prefix(end + 1);
    }
    // GetTextBox takes the height of the first line and the widest
    // line's width. It rounds the total interline distance only once.
    height += std::round(static_cast<double>(breaks) * (t.height * 1.68 * 0.9583));
    const double aligned = width - (t.italic ? std::round(t.height / 8) : 0);
    const double x = t.horizontal == "Center" ? -std::trunc(aligned / 2) : (t.horizontal == "Right") != t.mirrored ? -aligned : 0;
    const double y = t.vertical == "Center" ? -std::floor(height / 2) : t.vertical == "Top" ? -extra : extra - height;
    if (local) return BBox{x, y, x + width, y + height};
    BBox box = Checker::empty_box();
    for (Vec corner : {Vec{x, y}, Vec{x + width, y}, Vec{x, y + height}, Vec{x + width, y + height}}) {
        const Vec p = t.dimension_label.value_or(t.at) + kicad_rotate(corner, text_draw_angle(t));
        Checker::grow(box, segment_box(p, p, 0));
    }
    return box;
}

// BOARD::ComputeBoundingBox(false, false) with the CLI's default visible layers.
Vec board_centre(const Board& board, const Rules& rules, std::vector<std::string>& not_checked) {
    BBox box = board.drawing_bounds.value_or(Checker::empty_box());
    for (const auto& g : board.graphics) Checker::grow(box, g.copper.box);
    for (const auto& t : board.tracks) Checker::grow(box, board_track_box(t));
    for (const auto& v : board.vias) {
        BBox b = segment_box(v.at, v.at, std::ceil(v.widest() / 2));
        ++b.maxx;
        ++b.maxy;
        Checker::grow(box, b);
    }
    for (const auto& f : board.footprints) Checker::grow(box, segment_box(f.at, f.at, 250000));
    for (const auto& p : board.pads)
        if (!p.copper.empty()) Checker::grow(box, Checker::pad_box(p));
    for (const auto& z : board.zones)
        for (const auto& ring : z.outline)
            for (Vec p : ring) Checker::grow(box, segment_box(p, p, 0));
    std::vector<const Text*> deferred;
    for (const auto& t : board.texts) {
        if ((t.kind == Text::Box || t.kind == Text::Cell) && t.box) {
            Checker::grow(box, *t.box);
        } else if (t.dimension_label && t.box) {
            if (auto bounds = drawing_text_box(t, board, rules)) {
                // PCB_DIMENSION_BASE::GetBoundingBox includes the last nm.
                Checker::grow(*bounds, *t.box);
                ++bounds->maxx;
                ++bounds->maxy;
                Checker::grow(box, *bounds);
            } else {
                deferred.push_back(&t);
            }
        } else if (t.kind == Text::Plain) {
            if (const auto bounds = drawing_text_box(t, board, rules)) Checker::grow(box, *bounds);
            else deferred.push_back(&t);
        } else {
            deferred.push_back(&t);
        }
    }
    bool uncertain = false;
    auto fits_in = [&](const BBox& b) {
        return box.minx <= box.maxx && b.minx >= box.minx && b.maxx <= box.maxx && b.miny >= box.miny && b.maxy <= box.maxy;
    };
    for (const Text* t : deferred) {
        const auto text_box = t->kind == Text::Dimension ? drawing_text_box(*t, board, rules) : std::nullopt;
        const bool inside = t->box && text_box && fits_in(*t->box) && fits_in(*text_box);
        if (!inside) uncertain = true;
        Checker::grow(box, segment_box(t->at, t->at, 0));
    }
    if (uncertain) not_checked.push_back("missing outline marker: some text bounds could not be determined");
    if (box.minx > box.maxx) return {};
    return {box.minx + std::floor((box.maxx - box.minx) / 2), box.miny + std::floor((box.maxy - box.miny) / 2)};
}

// invalid_outline and text_on_edge_cuts. Apart from the other findings until those are sorted:
// KiCad can report two graphics more than once, and all of its findings are kept.
void outline_checks(const Board& board, const Rules& rules, std::vector<Violation>& out, std::vector<std::string>& not_checked) {
    const auto add = [&](const char* type, std::string detail, Vec pos, std::vector<ItemRef> items) {
        Violation v;
        v.type = type;
        v.detail = std::move(detail);
        v.pos = pos;
        v.items = std::move(items);
        out.push_back(std::move(v));
    };
    if (rules.severity(vt::kInvalidOutline) != "ignore") {
        OutlineResult r = check_outline(board, static_cast<int>(rules.max_error));
        for (const auto& note : r.not_checked)
            if (std::find(not_checked.begin(), not_checked.end(), note) == not_checked.end()) not_checked.push_back(note);
        for (OutlineFault& f : r.faults) {
            if (f.gap >= 0) {
                char gap[48];
                std::snprintf(gap, sizeof gap, " (gap %.4f mm)", f.gap / 1e6);
                f.what += gap;
            }
            std::vector<ItemRef> items;
            for (const int i : {f.a, f.b})
                if (i >= 0) items.push_back({ItemKind::Outline, i});
            add(vt::kInvalidOutline, std::move(f.what), f.pos, std::move(items));
        }
        if (r.no_outline) {
            const Vec at = board_centre(board, rules, not_checked);
            add(vt::kInvalidOutline, "(no edges found on Edge.Cuts layer)", at, {{ItemKind::Board, 0}});
        }
    }
    if (rules.severity(vt::kTextOnEdge) != "ignore")
        for (std::size_t i = 0; i < board.edge_texts.size(); ++i)
            add(vt::kTextOnEdge, "text on Edge.Cuts", board.edge_texts[i].at, {{ItemKind::EdgeText, static_cast<int>(i)}});
}

// Moves what each thread found to the end of `to`, and frees each thread's list as it goes.
void append_found(std::vector<Violation>& to, std::vector<std::vector<Violation>>& found) {
    std::size_t n = to.size();
    for (const auto& f : found) n += f.size();
    to.reserve(n);
    for (auto& f : found) {
        std::move(f.begin(), f.end(), std::back_inserter(to));
        std::vector<Violation>().swap(f);
    }
}

// The checker's rules, for the markers of KiCad's own tests.
class CheckerRules : public MarkerRules {
public:
    CheckerRules(const Checker& ck, bool all_errors) : ck_(ck), cache_(ck.make_cache()) {
        epsilon = std::llround(ck.rules.epsilon);
        max_error = ck.rules.max_error;
        shorts = ck.test_shorts;
        clearances = ck.test_clearance;
        holes = ck.rules.severity(vt::kHoleClearance) != "ignore";
        all_track_errors = all_errors;
    }
    std::optional<std::int64_t> clearance(ItemRef a, ItemRef b, int layer) const override {
        const Shape sa = shape_of(a), sb = shape_of(b);
        return value(ck_.requirement(Constraint::Clearance, sa, &sb, std::uint64_t{1} << layer, cache_,
                                     [&] { return ck_.copper_clearance(sa.net, sb.net); }));
    }
    std::optional<std::int64_t> hole_clearance(ItemRef a, ItemRef b, int layer) const override {
        const Shape sa = shape_of(a), sb = shape_of(b);
        return value(ck_.requirement(Constraint::HoleClearance, sa, &sb, std::uint64_t{1} << layer, cache_, [&] { return ck_.rules.hole_clearance; }));
    }
    std::optional<std::int64_t> edge_clearance(ItemRef item, ItemRef edge) const override {
        const Shape sa = shape_of(item), sb = shape_of(edge);
        return value(ck_.requirement(Constraint::EdgeClearance, sa, &sb, 0, cache_, [&] { return ck_.rules.edge_clearance; }));
    }
    bool net_tie(int net, int layer, kicad_int::P at, ItemRef colliding) const override {
        return ck_.net_tie_exempt(net, std::uint64_t{1} << layer, {static_cast<double>(at.x), static_cast<double>(at.y)}, shape_of(colliding));
    }

private:
    const Checker& ck_;
    mutable ResolveCache cache_;

    static std::optional<std::int64_t> value(const Requirement& q) {
        return q.skip ? std::nullopt : std::optional<std::int64_t>(std::llround(q.value));
    }
    // What the rules see of an item: its kind, its net and its rule key.
    Shape shape_of(ItemRef r) const {
        const auto i = static_cast<std::size_t>(r.index);
        Shape s;
        s.src = r.kind;
        s.src_index = r.index;
        if (r.kind == ItemKind::Track) s.net = ck_.flash.track_net[i], s.rkey = ck_.track_key[i];
        else if (r.kind == ItemKind::Via) s.net = ck_.flash.via_net[i], s.rkey = ck_.via_key[i];
        else if (r.kind == ItemKind::Pad) s.net = ck_.board.pads[i].net, s.rkey = ck_.pad_key[i];
        else if (r.kind == ItemKind::Graphic) s.net = ck_.flash.graphic_net[i], s.rkey = ck_.graphic_key[i];
        else s.rkey = ck_.edge_key[i];
        return s;
    }
};

// KiCad always reports both for zones. Only the pad-to-pad test ignores --all-track-errors.
bool separate_copper_and_hole(const Violation& v, bool all_track_errors) {
    const auto a = v.items[0].kind, b = v.items[1].kind;
    return a == ItemKind::Zone || b == ItemKind::Zone || (all_track_errors && !(a == ItemKind::Pad && b == ItemKind::Pad));
}

// Compares the findings with the project's exclusions, as BOARD::ResolveDRCExclusions does: a
// marker is excluded when its type, position and items are those of an exclusion. A finding here can
// stand for more than one marker of KiCad; it is excluded when each of them is.
class ExclusionPass {
public:
    ExclusionPass(const Checker& ck, bool all_track_errors, const std::vector<SplitCluster>& clusters)
        : board_(ck.board), list_(ck.rules.exclusions), barred_(ck.barred), rules_(ck, all_track_errors), find_(ck.board, ck.flash, rules_), flash_(ck.flash) {
        for (std::size_t i = 0; i < list_.size(); ++i) {
            if (list_[i].type == vt::kUnconnected) {
                const auto pos = std::pair{list_[i].x, list_[i].y};
                if (!open_positions_.emplace(pos, static_cast<int>(i)).second) open_positions_[pos] = Violation::kUnconfirmed;
            }
            by_item_[list_[i].main].push_back(static_cast<int>(i));
            if (list_[i].aux != list_[i].main && list_[i].aux != kNilUuid) by_item_[list_[i].aux].push_back(static_cast<int>(i));
        }
        if (!open_positions_.empty()) index_connections(clusters);
        if (std::any_of(list_.begin(), list_.end(), [](const Exclusion& e) { return e.type == vt::kCreepage; })) index_pad_paths();
        for (std::size_t i = 0; i < barred_.size(); ++i) barred_by_[ref_key(barred_[i].first)].push_back(i);
    }

    // An index into the exclusions, Violation::kNotExcluded or Violation::kUnconfirmed.
    int match(const Violation& v) {
        if (v.exclusion == Violation::kUnconfirmed) return v.exclusion;
        if (v.items.empty()) {
            // DRC_TEST_PROVIDER_MISC marks every missing profile, and
            // DRC_TEST_PROVIDER_SCHEMATIC_PARITY marks every missing footprint,
            // at the origin with two nil IDs. One such marker covers every finding of that type.
            if (v.type == vt::kMissingProfile || v.type == vt::kMissingFootprint) {
                const auto it = by_item_.find(std::string(kNilUuid));
                if (it != by_item_.end())
                    for (int i : it->second) {
                        const auto& e = list_[static_cast<std::size_t>(i)];
                        if (e.type == v.type && e.x == 0 && e.y == 0 && e.main == kNilUuid && e.aux == kNilUuid) return i;
                    }
            }
            // DRC_TEST_PROVIDER_SLIVER_CHECKER marks each sliver with no items and its copper layer.
            if (v.type == vt::kCopperSliver && v.layer >= 0 &&
                static_cast<std::size_t>(v.layer) < board_.copper_layers.size()) {
                const auto it = by_item_.find(std::string(kNilUuid));
                if (it != by_item_.end()) {
                    const auto pos = whole(v.pos);
                    const std::string& layer = board_.copper_layers[static_cast<std::size_t>(v.layer)];
                    int best = Violation::kNotExcluded;
                    for (int i : it->second) {
                        const auto& e = list_[static_cast<std::size_t>(i)];
                        if (e.type == vt::kCopperSliver && e.x == pos.x && e.y == pos.y &&
                            e.main == kNilUuid && e.layer == layer)
                            best = better(best, i);
                    }
                    return best;
                }
            }
            return Violation::kNotExcluded;
        }
        if (v.type == vt::kEdgeClearance) return match_edge(v);
        const std::string a = item_uuid(board_, v.items[0]);
        const std::string b = v.items.size() > 1 ? item_uuid(board_, v.items[1]) : std::string(kNilUuid);
        std::vector<int> named;  // the exclusions for these items that can be for this finding
        if (const auto it = by_item_.find(a); it != by_item_.end() && !b.empty())
            for (int i : it->second) {
                const Exclusion& e = list_[static_cast<std::size_t>(i)];
                if (v.type == vt::kStarved && e.layer != board_.copper_layers.at(static_cast<std::size_t>(v.layer))) continue;
                if (((e.main == a && e.aux == b) || (e.main == b && e.aux == a)) && covers(v, e.type)) named.push_back(i);
            }
        // CONNECTIVITY stops at the first qualifying neighbour in memory order.
        // An exclusion may name a different neighbour from the one we report.
        if (v.type == vt::kViaCentre || v.type == vt::kPostMachined) {
            const auto it = by_item_.find(a);
            if (it == by_item_.end()) return Violation::kNotExcluded;
            auto candidate = [&](ItemRef item) {
                const auto id = item_uuid(board_, item);
                for (int i : it->second) {
                    const auto& e = list_[static_cast<std::size_t>(i)];
                    if (e.type == v.type && e.main == a && e.aux == id) return true;
                }
                return false;
            };
            if (v.type == vt::kViaCentre) {
                const int track = v.items[0].index;
                const auto& links = flash_.track_vias;
                auto first = std::lower_bound(links.begin(), links.end(), std::pair{track, 0});
                for (; first != links.end() && first->first == track; ++first)
                    if (first->second != v.items[1].index && (candidate(v.items[1]) || candidate({ItemKind::Via, first->second})))
                        return Violation::kUnconfirmed;
            } else if (v.items.size() > 2) {
                return std::any_of(v.items.begin() + 1, v.items.end(), candidate) ? Violation::kUnconfirmed : Violation::kNotExcluded;
            }
        }
        if (v.type == vt::kUnconnected) {
            // BOARD::ResolveDRCExclusions consumes one marker at the source
            // position, regardless of the IDs. A different tree or direction
            // can change that position and which edge consumes the marker.
            const auto known = sources_.find(v.nets.front());
            if (known != sources_.end()) {
                const auto it = open_positions_.find(known->second);
                return it == open_positions_.end() ? Violation::kNotExcluded : it->second;
            }
            const auto pos = whole(v.pos);
            return !named.empty() || open_positions_.contains({pos.x, pos.y}) ? Violation::kUnconfirmed : Violation::kNotExcluded;
        }
        if (!named.empty()) {
            // The electrical marker search assumes two copper items. Physical
            // rules can also report one outline or two technical drawings.
            if (v.physical) return Violation::kUnconfirmed;
            if (v.items.size() > 2) return Violation::kUnconfirmed;
            if (v.type == vt::kCourtyardsOverlap) {
                if (v.required != 0 || a == b || a.empty() || b.empty() || a == kNilUuid || b == kNilUuid)
                    return Violation::kUnconfirmed;
                ItemRef first = v.items[0], second = v.items[1];
                if (a > b) std::swap(first, second);
                const auto pos = courtyard_marker(board_.footprints[static_cast<std::size_t>(first.index)],
                                                  board_.footprints[static_cast<std::size_t>(second.index)],
                                                  v.layer == kBackCourtyard ? 1 : 0);
                if (!pos) return Violation::kUnconfirmed;
                return exact({vt::kCourtyardsOverlap, *pos, first, second}, named);
            }
            if (v.type == vt::kClearance) {
                if (const auto marker = find_.arc_clearance(v)) return exact(*marker, named);
            }
            // EDA_SHAPE::getPosition gives the arc centre, first polygon vertex
            // or start (including the centre of a circle). Collisions use the
            // effective copper instead. Text and dimensions already have the
            // GetPosition() of the item, including a table cell's box anchor.
            if (v.type == vt::kNotAllowed && v.items[0].kind == ItemKind::Graphic &&
                board_.graphic_item(static_cast<std::size_t>(v.items[0].index)).geom.position_uncertain)
                return Violation::kUnconfirmed;
            if (v.type == vt::kMalformedCourtyard) {
                const auto& fp = board_.footprints[static_cast<std::size_t>(v.items[0].index)];
                const auto& shapes = fp.courtyard[v.layer == kBackCourtyard ? 1 : 0];
                if (std::fmod(fp.angle, 90.0) != 0 || !std::all_of(shapes.begin(), shapes.end(), courtyard_marker_line))
                    return Violation::kUnconfirmed;
            }
            return decide(markers(v), named);
        }
        // KiCad can select the other pair at a tie. Never exclude a different pair of items.
        if (v.type == vt::kCreepage && !pad_paths_.empty()) {
            const auto path = find_.pad_path(v);
            if (path && pad_paths_.contains(path_key(*path))) return Violation::kUnconfirmed;
        }
        return Violation::kNotExcluded;
    }

private:
    const Board& board_;
    const std::vector<Exclusion>& list_;
    const std::vector<std::pair<ItemRef, int>>& barred_;
    CheckerRules rules_;
    MarkerFinder find_;
    const Connectivity& flash_;
    std::unordered_map<std::string, std::vector<int>> by_item_;
    std::map<std::tuple<int, int>, std::vector<std::size_t>> barred_by_;
    std::vector<ItemRef> outline_;
    using PathKey = std::tuple<int, int, std::uint64_t, double>;  // nets in KiCad order, layer mask, distance
    std::set<PathKey> pad_paths_;
    using Position = std::pair<std::int64_t, std::int64_t>;
    std::map<Position, int> open_positions_;
    std::map<int, Position> sources_;

    // RN_NET::compute takes the first node in CN_PTR_CMP order for a
    // two-anchor net. No other edge may consume that position first.
    void index_connections(const std::vector<SplitCluster>& clusters) {
        std::map<int, std::vector<Position>> anchors;
        std::map<Position, int> counts;
        for (const auto& c : clusters) {
            if (c.items.size() != 1) return;
            const auto r = c.items.front();
            if (r.kind == ItemKind::Pad) {
                const auto& pad = board_.pads[static_cast<std::size_t>(r.index)];
                if (pad.copper.size() != 1 || pad.copper[0].offset.x || pad.copper[0].offset.y) return;
            } else if (r.kind != ItemKind::Via) {
                return;
            }
            const auto p = find_.position(r);
            anchors[c.net].emplace_back(p.x, p.y);
            ++counts[{p.x, p.y}];
        }
        for (const auto& [net, points] : anchors) {
            if (points.size() != 2) continue;
            const auto source = std::min(points[0], points[1]);
            if (counts[source] == 1) sources_.emplace(net, source);
        }
    }

    PathKey path_key(const MarkerFinder::PadPath& path) const {
        const Pad& x = board_.pads[static_cast<std::size_t>(path.marker.main.index)];
        const Pad& y = board_.pads[static_cast<std::size_t>(path.marker.aux.index)];
        return {x.net, y.net, x.layers, path.distance};
    }

    // Index only direct paths whose marker has the position and item order in the project.
    void index_pad_paths() {
        std::unordered_map<std::string, ItemRef> pads;
        for (std::size_t i = 0; i < board_.pads.size(); ++i) {
            const ItemRef ref{ItemKind::Pad, static_cast<int>(i)};
            const auto id = item_uuid(board_, ref);
            if (by_item_.contains(id)) pads.emplace(id, ref);
        }
        for (const Exclusion& e : list_) {
            if (e.type != vt::kCreepage) continue;
            const auto a = pads.find(e.main), b = pads.find(e.aux);
            if (a == pads.end() || b == pads.end()) continue;
            const auto path = find_.pad_path(a->second, b->second);
            if (!path || path->marker.main.index != a->second.index || path->marker.at != kicad_int::P{e.x, e.y}) continue;
            pad_paths_.insert(path_key(*path));
        }
    }

    static bool is(const Violation& v, ItemKind k) { return v.items[0].kind == k || v.items[1].kind == k; }
    static bool hole_type(std::string_view t) { return t == vt::kHoleClearance; }
    static bool copper_type(std::string_view t) { return t == vt::kClearance || t == vt::kShorting || t == vt::kTracksCrossing; }
    bool covers(const Violation& v, std::string_view type) const {
        const bool copper = copper_type(v.type), hole = hole_type(v.type);
        if (!copper && !hole) return v.type == type;
        if (separate_copper_and_hole(v, rules_.all_track_errors)) return copper ? copper_type(type) : hole_type(type);
        return copper_type(type) || hole_type(type);
    }

    // The exclusion whose text is this marker's, or -1.
    int exact(const Marker& m, const std::vector<int>& named) const {
        const std::string main = item_uuid(board_, m.main);
        const std::string aux = m.aux.index < 0 ? std::string(kNilUuid) : item_uuid(board_, m.aux);
        for (int i : named) {
            const Exclusion& e = list_[static_cast<std::size_t>(i)];
            if (e.type == m.type && e.x == m.at.x && e.y == m.at.y && e.main == main && e.aux == aux) return i;
        }
        return -1;
    }
    // The one to name in the report: the first with a comment, else the first.
    int better(int a, int b) const { return a < 0 || (list_[static_cast<std::size_t>(a)].comment.empty() && !list_[static_cast<std::size_t>(b)].comment.empty()) ? b : a; }

    int decide(const Markers& m, const std::vector<int>& named) const {
        int best = Violation::kNotExcluded;
        for (const Marker& k : m.list) {
            const int i = exact(k, named);
            if (i < 0) return Violation::kNotExcluded;  // a marker with no exclusion: a new finding
            best = better(best, i);
        }
        return m.complete && !m.list.empty() ? best : Violation::kUnconfirmed;
    }

    static kicad_int::P whole(Vec p) { return {std::llround(p.x), std::llround(p.y)}; }

    Markers markers(const Violation& v) const {
        Markers m;
        if (copper_type(v.type) || hole_type(v.type)) {
            if (is(v, ItemKind::Zone)) return find_.zone(v);
            m = find_.copper(v.items[0], v.items[1]);
            if (separate_copper_and_hole(v, rules_.all_track_errors))
                std::erase_if(m.list, [&](const Marker& k) { return hole_type(k.type) != hole_type(v.type); });
        } else if (v.type == vt::kHoleToHole) {
            m = find_.holes(v.items[0], v.items[1], vt::kHoleToHole);
        } else if (v.type == vt::kHolesColocated) {
            m = find_.holes(v.items[0], v.items[1], vt::kHolesColocated);
        } else if (v.type == vt::kNotAllowed) {
            const auto it = barred_by_.find(ref_key(v.items[0]));
            if (it != barred_by_.end())
                for (std::size_t i : it->second) {
                    if (barred_[i].second < 0) {
                        m.list.push_back({vt::kNotAllowed, find_.position(v.items[0]), v.items[0], kNoItem});
                        continue;
                    }
                    const Markers k = find_.keepout(v.items[0], static_cast<std::size_t>(barred_[i].second));
                    m.list.insert(m.list.end(), k.list.begin(), k.list.end());
                    m.complete = m.complete && k.complete && !k.list.empty();
                }
        } else if (v.type == vt::kZonesIntersect) {
            if (v.items.size() == 2 && v.items[0].kind == ItemKind::Zone && v.items[1].kind == ItemKind::Zone) {
                const Zone& za = board_.zones[static_cast<std::size_t>(v.items[0].index)];
                const Zone& zb = board_.zones[static_cast<std::size_t>(v.items[1].index)];
                const auto exact = kicad_zones_intersect_pos(za.kicad_outline.empty() ? za.outline : za.kicad_outline,
                                                             zb.kicad_outline.empty() ? zb.outline : zb.kicad_outline);
                if (exact) m.list.push_back({vt::kZonesIntersect, *exact, v.items[0], v.items[1]});
                else m.complete = false;
            } else {
                m.complete = false;
            }
        } else if (v.type == vt::kCreepage) {
            m = find_.creepage(v);
        } else if (v.type == vt::kPostMachined) {
            m = find_.post_machined(v);
        } else if (v.type == vt::kInvalidOutline || v.type == vt::kTextOnEdge || v.type == vt::kDisabledLayer ||
                   v.type == vt::kAssertion || v.type == vt::kPadstack || v.type == vt::kPadstackInvalid ||
                   v.type == vt::kPadWithoutHole || v.type == vt::kFootprint ||
                   v.type == vt::kFootprintTypeMismatch || v.type == vt::kDuplicateFootprints ||
                   v.type == vt::kExtraFootprint ||
                   v.type == vt::kNetConflict || v.type == vt::kSymbolMismatch ||
                   v.type == vt::kFieldMismatch || v.type == vt::kFiltersMismatch) {
            // Marker positions for outline, disabled-layer, assertion, padstack, footprint and
            // parity findings are not yet confirmed.
            m.complete = false;
        } else if (v.type == vt::kLength || v.type == vt::kSkew || v.type == vt::kViaCount || v.type == vt::kDiffPairUncoupled) {
            // A unique connection uses GetPosition(), the centre for an arc.
            // For a differential pair KiCad marks the negative side if present.
            const auto item = v.type == vt::kDiffPairUncoupled ? v.items.back() : v.items.front();
            m.list.push_back({v.type.c_str(), find_.position(item), v.items[0], v.items.size() == 2 ? v.items[1] : kNoItem});
        } else {
            // One item at a position that the check gives, or two tracks at their joint.
            m.list.push_back({v.type.c_str(), whole(v.pos), v.items[0], v.items.size() > 1 ? v.items[1] : kNoItem});
        }
        return m;
    }

    // KiCad stops at the first outline piece that it finds near an item; which one depends on its
    // search tree. The report has the nearest one for a via, a pad or a zone, and one for each graphic
    // for a track. So the finding is excluded only if every piece that is too near is. (With
    // --all-track-errors KiCad does not stop for a track: then only the finding's own graphic counts.)
    int match_edge(const Violation& v) {
        const std::size_t o = v.outline >= 0 ? static_cast<std::size_t>(v.outline) : (v.items[0].kind == ItemKind::Edge ? 0 : 1);
        const ItemRef own = v.items[o], item = v.items[1 - o];
        const bool track = item.kind == ItemKind::Track;
        const std::string item_id = item_uuid(board_, item), own_id = item_uuid(board_, own);
        const auto it = by_item_.find(item_id);
        if (it == by_item_.end()) return Violation::kNotExcluded;
        std::vector<int> named, for_own;
        for (int i : it->second) {
            const Exclusion& e = list_[static_cast<std::size_t>(i)];
            if (e.type != vt::kEdgeClearance || e.aux != item_id) continue;
            named.push_back(i);
            if (e.main == own_id) for_own.push_back(i);
        }
        if (track ? for_own.empty() : named.empty()) return Violation::kNotExcluded;
        if (item.kind == ItemKind::Zone || item.kind == ItemKind::Text) return Violation::kUnconfirmed;
        const Markers mine = find_.edge(item, own);
        if (track && rules_.all_track_errors) return decide(mine, for_own);
        int best = Violation::kNotExcluded;
        bool all = mine.complete && !mine.list.empty();
        const auto margin = [&](ItemRef e) {
            return e.kind == ItemKind::Edge && board_.edges[static_cast<std::size_t>(e.index)].margin_layer >= 0;
        };
        for (const ItemRef& edge : outline()) {
            if (margin(edge) != margin(own)) continue;
            const Markers m = find_.edge(item, edge);
            all = all && m.complete;
            for (const Marker& k : m.list) {
                if (const int i = exact(k, named); i >= 0) best = better(best, i);
                else all = false;
            }
        }
        if (best >= 0) return all ? best : Violation::kUnconfirmed;
        return mine.complete && !mine.list.empty() ? Violation::kNotExcluded : Violation::kUnconfirmed;
    }

    // The outline graphics (the first piece of each) and the NPTH slots, which KiCad tests as edges.
    const std::vector<ItemRef>& outline() {
        if (outline_.empty()) {
            for (std::size_t i = 0; i < board_.edges.size(); ++i)
                if (i == 0 || board_.edges[i].item != board_.edges[i - 1].item) outline_.push_back({ItemKind::Edge, static_cast<int>(i)});
            for (std::size_t i = 0; i < board_.pads.size(); ++i) {
                const Pad& p = board_.pads[i];
                if (p.attr == PadAttr::NPTH && p.has_hole() && p.drill.x != p.drill.y) outline_.push_back({ItemKind::Pad, static_cast<int>(i)});
            }
        }
        return outline_;
    }
};

}  // namespace

// Keeps the first `n` findings of each type (they are sorted by type) and counts the others.
void limit_per_type(DrcResult& res, std::size_t n) {
    res.max_per_type = n;
    std::string type;
    std::size_t seen = 0, o = 0;
    for (auto& v : res.violations) {
        if (v.type != type) {
            type = v.type;
            seen = 0;
        }
        if (seen++ >= n) {
            ++res.removed[type];
            if (!v.excluded() || (res.severities.value_or(0) & sev::kExclusion))
                ++(v.known ? res.removed_known : res.removed_new)[type];
            continue;
        }
        if (&v != &res.violations[o]) res.violations[o] = std::move(v);
        ++o;
    }
    res.violations.resize(o);
}

unsigned severity_bit(const std::string& severity) {
    if (severity == "warning") return sev::kWarning;
    if (severity == "exclusion") return sev::kExclusion;
    return sev::kError;
}

unsigned severity_bit(const Violation& v) { return v.excluded() ? sev::kExclusion : severity_bit(v.severity); }

void select_severities(DrcResult& r, unsigned severities) {
    r.severities = severities;
    std::erase_if(r.violations, [&](const Violation& v) { return !(severity_bit(v) & severities); });
}

std::size_t count_severities(const DrcResult& r, unsigned severities) {
    std::size_t n = 0;
    for (const auto& [severity, k] : r.by_severity)
        if (severity_bit(severity) & severities) n += k;
    return n;
}

namespace {

DrcResult check_order(const Board& input, const Rules& rules, const DrcOptions& opt, TrackOrder& order) {
    auto t0 = std::chrono::steady_clock::now();
    DrcResult res;
    res.max_per_type = opt.max_per_type;
    res.checks = opt.checks;
    if (!opt.creepage) res.checks.remove(vt::kCreepage);
    const Parts parts(res.checks);
    const Reads needed = (res.checks.reads() & ~reads::kMaskRuleGraphics) | (rules.custom ? rule_reads(*rules.custom) : 0);
    // Missing drawing data is reported by keepout_checks, like missing physical geometry.
    if (needed & ~input.read & ~reads::kDrawings) throw std::logic_error("the board was read without items that the selected checks need");
    StageTimes* times = &res.times;
    // Building the checker: its whole time, less connectivity and area classes timed inside.
    StageTimer build(times, Stage::BuildShapes);
    const unsigned threads = opt.threads > 0 ? static_cast<unsigned>(opt.threads) : std::max(1u, std::thread::hardware_concurrency());
    Checker ck(input, rules, parts, opt, threads, order, times);
    const Board& board = ck.board;
    res.via_drills_unchecked = ck.via_drills_unchecked;
    build.stop();
    res.times[Stage::BuildShapes] -= res.times[Stage::Connectivity] + res.times[Stage::AreaClasses];
    res.ambiguous_nets = ck.flash.ambiguous;
    {
        StageTimer t(times, Stage::Connectivity);
        if (parts.unconnected) ck.unconnected_checks(res);
        if (parts.zone_conn) ck.zone_connections(res);
        // DRC_TEST_PROVIDER_MISC checks all named classes, even unused
        // classes. Its report has no board item and excludes Default.
        if (parts.missing_profile) {
            for (const auto& [name, profile] : rules.tuning_by_class) {
                if (name == "Default" || rules.profile_for({name})) continue;
                Violation v;
                v.type = vt::kMissingProfile;
                v.missing_profile = res.missing_profiles.size();
                res.missing_profiles.push_back({name, profile});
                v.rule_label = "Missing tuning profile (Net Class: " + name + ", Tuning Profile: " + profile + ")";
                res.violations.push_back(std::move(v));
            }
        }
    }
    {
        StageTimer t(times, Stage::SingleItemChecks);
        ResolveCache cache = ck.make_cache();
        if (parts.text) ck.text_checks(res, opt.fonts);
        if (parts.silk) ck.silk_checks(res, cache);
        if (parts.mask) for (bool back : {false, true}) ck.mask_checks(back, opt.all_track_errors, res.violations, cache);
        ck.single_item_checks(res.violations, cache, res.track_lengths_unchecked);
        if (parts.disabled_layer) ck.disabled_layer_checks(res.violations);
        if (parts.track_angle) res.track_joints_unchecked = ck.track_angle_checks(res.violations, cache);
        if (parts.assertions) ck.assertion_checks(res.violations, res.partial_rules);
        if (parts.footprints) ck.footprint_checks(res, cache);
        if (parts.copper) ck.logical_pads(res.violations, cache);
        if (parts.length) ck.length_checks(res);
        if (parts.bored) ck.bored_tracks(res.violations);
        if (parts.via_centre) via_centre_checks(board, ck.flash.track_vias, res.violations);  // no pairs: the type is ignored
    }
    if (parts.dangling) {
        StageTimer t(times, Stage::Dangling);
        ResolveCache cache = ck.make_cache();
        ck.dangling_checks(res.violations, cache);
    }
    std::vector<Violation> board_findings;
    if (parts.outline) {
        StageTimer t(times, Stage::SingleItemChecks);
        outline_checks(board, rules, board_findings, res.outline_not_checked);
    }
    if (ck.knockout_unchecked)
        res.outline_not_checked.emplace_back("copper_edge_clearance for knockout text on a disabled layer");
    if (parts.courtyards) {
        StageTimer t(times, Stage::Courtyards);
        res.courtyards_unchecked = ck.courtyard_checks(res.violations);
    } else {
        res.courtyards_unchecked = ck.unchecked_area_courtyards();
    }
    if (parts.creepage) {
        StageTimer t(times, Stage::Creepage);
        // Early trimming needs one severity for every retained and discarded path.
        auto keep = opt.max_per_type;
        if (keep && (opt.severities || !rules.exclusions.empty() ||
                     (rules.custom && std::any_of(rules.custom->rules.begin(), rules.custom->rules.end(),
                                                  [](const DruRule& r) { return !r.severity.empty(); }))))
            keep.reset();
        const auto st = ck.creepage_checks(res.violations, opt.creepage_kicad, opt.creepage_kicad_groove, keep, nullptr,
                                           opt.creepage_table ? &res.creepage_table : nullptr);
        // An ignored type is never reported, so nothing of it is removed by the limit.
        if (st.removed && rules.severity(vt::kCreepage) != "ignore") {
            res.removed[vt::kCreepage] = res.removed_new[vt::kCreepage] = st.removed;
            res.by_severity[rules.severity(vt::kCreepage)] += st.removed;
        }
        res.creepage_pairs = st.pairs;
        res.creepage_searches = st.searches;
        res.creepage_arcs_unchecked = st.arcs_unreached;
        res.creepage_bores_unchecked = st.bores_unchecked;
        res.creepage_groove_unsettled = st.groove_unsettled;
        res.creepage_groove_unchecked = st.groove_unchecked;
        res.creepage_outlines_unchecked = st.outlines_unchecked;
    }
    if (parts.keepouts) {
        StageTimer t(times, Stage::Keepouts);
        ck.keepout_checks(res);
    }
    res.shapes = ck.shapes.size();

    if ((parts.pairs() || parts.zones() || parts.diff_pair) && !ck.shapes.empty()) {
        StageTimer broad(times, Stage::BroadPhase);
        const BroadPhase bp(ck.shapes);
        broad.stop();
        if (parts.diff_pair) {
            StageTimer t(times, Stage::SingleItemChecks);
            ck.diff_pair_checks(bp, res);
        }
        if (parts.pairs() || parts.zones()) {
        StageTimer narrow(times, Stage::NarrowPhase);
        const std::size_t want = threads;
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
        for (std::size_t n : tested) res.pairs_tested += n;
        append_found(res.violations, found);
        narrow.stop();

        StageTimer zones(times, Stage::Zones);
        // Zone fills against everything near them: each fill looks at the cells under it in both
        // grids, or directly over the layer's relevant shapes when the fill spans many cells.
        std::vector<std::pair<std::size_t, const ZoneFill*>> fills_todo;
        for (std::size_t zi = 0; parts.zones() && zi < board.zones.size(); ++zi)
            if (!board.zones[zi].rule_area)
                for (const auto& f : board.zones[zi].fills) fills_todo.emplace_back(zi, &f);
        std::array<std::vector<std::uint32_t>, 64> layer_shapes;
        std::vector<std::uint32_t> edge_shapes;
        if (!fills_todo.empty()) {
            const std::uint64_t enabled = ck.all_layers();
            for (std::uint32_t i = 0; i < ck.shapes.size(); ++i) {
                const Shape& s = ck.shapes[i];
                if (s.kind == SKind::Edge) {
                    if (parts.edge) edge_shapes.push_back(i);
                } else if ((s.kind == SKind::Copper && parts.zone_copper) ||
                           (s.kind == SKind::Hole && parts.hole_clearance)) {
                    if (s.gone) continue;
                    for (std::uint64_t m = s.layers & enabled; m; m &= m - 1)
                        layer_shapes[static_cast<std::size_t>(std::countr_zero(m))].push_back(i);
                }
            }
        }
        std::atomic<std::size_t> next_fill{0};
        std::vector<std::vector<Violation>> zfound(static_cast<std::size_t>(nthreads));
        auto zone_work = [&](int w) {
            try {
                ResolveCache cache = ck.make_cache();
                auto& out = zfound[static_cast<std::size_t>(w)];
                const std::uint64_t enabled = ck.all_layers();
                for (;;) {
                    std::size_t k = next_fill.fetch_add(1);
                    if (k >= fills_todo.size()) break;
                    const std::size_t zi = fills_todo[k].first;
                    const ZoneFill* f = fills_todo[k].second;
                    const Shape zs = ck.zone_shape(zi);
                    const BBox& pb = f->poly.box();
                    const double zm = ck.zone_margin[zi];
                    const BBox fb{pb.minx - zm, pb.miny - zm, pb.maxx + zm, pb.maxy + zm};
                    const bool on_enabled =
                        f->layer >= 0 && f->layer < 64 && ((std::uint64_t{1} << f->layer) & enabled) != 0;
                    const std::size_t cand =
                        (on_enabled ? layer_shapes[static_cast<std::size_t>(f->layer)].size() : 0) +
                        edge_shapes.size();
                    const std::size_t grid_cells = bp.fine.cell_count(fb) + bp.coarse.cell_count(fb);
                    if (grid_cells * 2 >= cand) {
                        const int znet = board.zones[zi].net;
                        if (on_enabled) {
                            for (std::uint32_t i : layer_shapes[static_cast<std::size_t>(f->layer)]) {
                                const Shape& s = ck.shapes[i];
                                if ((znet != 0 && s.net == znet) || !s.box.overlaps(fb)) continue;
                                ck.test_zone(s, zi, zs, *f, out, cache);
                            }
                        }
                        for (std::uint32_t i : edge_shapes) {
                            const Shape& s = ck.shapes[i];
                            if (!s.box.overlaps(fb)) continue;
                            ck.test_zone(s, zi, zs, *f, out, cache);
                        }
                    } else {
                        auto near = [&, zone_i = zi, fill = f](std::uint32_t i) {
                            ck.test_zone(ck.shapes[i], zone_i, zs, *fill, out, cache);
                        };
                        bp.fine.each_near(fb, near);
                        bp.coarse.each_near(fb, near);
                    }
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
        append_found(res.violations, zfound);
        }
    }
    if (parts.zone_copper) {
        StageTimer t(times, Stage::Zones);
        ResolveCache cache = ck.make_cache();
        ck.zone_pairs(res.violations, cache);
    }
    std::vector<Violation> slivers;
    if (parts.slivers || parts.zones_intersect || parts.connection_width) {
        StageTimer t(times, Stage::Zones);
        if (parts.zones_intersect) ck.zones_intersect(res);
        if (parts.slivers || parts.connection_width) {
            const auto source = plane_sources(board, ck.flash);
            ZonePlaneIndex zone_planes(board);
            if (parts.slivers) slivers = copper_slivers(board, rules, res, source, &zone_planes);
            if (parts.connection_width) {
                ResolveCache cache = ck.make_cache();
                ck.connection_width(res, cache, source, &zone_planes);
            }
        }
    }
    StageTimer sort_timer(times, Stage::Sort);

    // Where a net tie allows the closest parts of a pair to meet, KiCad's SHAPE_COMPOUND::Collide
    // keeps the earliest sub-shape pair at the minimum integer distance; the pair's other parts on
    // that layer are not reported.
    {
        auto layer_key = [](const Violation& v) { return std::make_pair(violation_key(v), v.layer); };
        struct BestPart {
            double actual;
            int ord1;
            int ord2;
            bool exempt;
        };
        std::map<decltype(layer_key(Violation{})), BestPart> best;
        for (const Violation& v : res.violations) {
            if (!v.exempt) continue;
            best.try_emplace(layer_key(v), BestPart{std::trunc(v.actual), v.tie_ord1, v.tie_ord2, true});
        }
        if (!best.empty()) {
            for (const Violation& v : res.violations) {
                const auto it = best.find(layer_key(v));
                if (it == best.end()) continue;
                const auto cur = std::make_tuple(std::trunc(v.actual), v.tie_ord1, v.tie_ord2);
                const auto win = std::make_tuple(it->second.actual, it->second.ord1, it->second.ord2);
                if (cur < win || (cur == win && v.exempt))
                    it->second = {std::trunc(v.actual), v.tie_ord1, v.tie_ord2, v.exempt};
            }
            // The keys hold views of the violation types. Finish the lookups
            // before erase_if moves the strings that those views refer to.
            for (Violation& v : res.violations) {
                if (v.exempt) continue;
                const auto it = best.find(layer_key(v));
                if (it != best.end() && it->second.exempt) v.exempt = true;
            }
            std::erase_if(res.violations, [](const Violation& v) { return v.exempt; });
        }
    }

    // On a single layer, a short or track crossing suppresses a clearance violation for the same
    // item pair (a custom pad or zone has several pieces on one layer, which KiCad tests as one
    // compound shape). Across different layers, KiCad tests each layer independently, so a pair
    // that shorts on one layer and violates clearance on another (e.g. a via's bare hole) keeps
    // both findings.
    {
        std::map<std::pair<std::tuple<int, int>, std::tuple<int, int>>, std::uint64_t> short_layers;
        for (const auto& v : res.violations)
            if (!v.unreported && v.items.size() == 2 && v.part == 0 && v.layers != 0 &&
                (v.type == vt::kShorting || v.type == vt::kTracksCrossing))
                short_layers[std::minmax(ref_key(v.items[0]), ref_key(v.items[1]))] |= v.layers;
        if (!short_layers.empty()) {
            std::size_t kept = 0;
            for (auto& v : res.violations) {
                if (!v.unreported && v.type == vt::kClearance && v.items.size() == 2 && v.part == 0 && v.layers) {
                    const auto it = short_layers.find(std::minmax(ref_key(v.items[0]), ref_key(v.items[1])));
                    if (it != short_layers.end()) {
                        v.layers &= ~it->second;
                        if (!v.layers) continue;
                        v.layer = std::popcount(v.layers) == 1 ? lowest_layer(v.layers) : -1;
                    }
                }
                if (&res.violations[kept] != &v) res.violations[kept] = std::move(v);
                ++kept;
            }
            res.violations.resize(kept);
        }
    }

    // Like KiCad, report a hole clearance on a layer only when the same two items have no copper
    // violation on that layer (unless all track errors are wanted, which KiCad's pad to pad test
    // ignores). Run before deduplication so every copper-violating layer of a pair is seen even
    // when deduplication keeps a single finding per type.
    {
        std::map<std::pair<std::tuple<int, int>, std::tuple<int, int>>, std::uint64_t> copper_layers;
        for (const auto& v : res.violations)
            if (!v.unreported && v.part == 0 && v.items.size() == 2 &&
                (v.type == std::string(vt::kClearance) || v.type == std::string(vt::kShorting) || v.type == std::string(vt::kTracksCrossing)))
                copper_layers[std::minmax(ref_key(v.items[0]), ref_key(v.items[1]))] |= v.layers;
        if (!copper_layers.empty())
            res.violations.erase(std::remove_if(res.violations.begin(), res.violations.end(),
                                                [&](Violation& v) {
                                                    if (v.unreported || v.type != std::string(vt::kHoleClearance)) return false;
                                                    if (separate_copper_and_hole(v, opt.all_track_errors)) return false;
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
        // The two names can contain the separator in the displayed label.
        // Break such ties by the net class order in tuning_by_class.
        if (x.type == vt::kMissingProfile)
            return std::tie(x.rule_label, x.missing_profile) < std::tie(y.rule_label, y.missing_profile);
        if (x.type == vt::kConnectionWidth && x.layer != y.layer) return x.layer < y.layer;
        if (x.actual != y.actual) return x.actual < y.actual;
        // Two that overlap both have 0 there (the hole of each via in the copper of the other).
        if (x.gap != y.gap) return x.gap < y.gap;
        // A bored pair has a shape per set of layers, often at the same distance and place: the
        // largest requirement first. A keepout and a custom rule can both bar the same track;
        // choose the rule before the position so turning the board does not change it.
        const Vec ax = !x.path.empty() ? x.path[0] : Vec{}, bx = x.path.size() > 1 ? x.path[1] : Vec{};
        const Vec ay = !y.path.empty() ? y.path[0] : Vec{}, by = y.path.size() > 1 ? y.path[1] : Vec{};
        return std::tie(y.required, x.type, x.layer, x.layers, x.rule, x.rule_label, x.rule_severity, x.detail,
                        x.pos.x, x.pos.y, x.hole_first, ax.x, ax.y, bx.x, bx.y) <
               std::tie(x.required, y.type, y.layer, y.layers, y.rule, y.rule_label, y.rule_severity, y.detail,
                        y.pos.x, y.pos.y, y.hole_first, ay.x, ay.y, by.x, by.y);
    });
    // KiCad looks at each layer, so a pair that is a short on one layer is a clearance finding too
    // where it is only too close on another (a bore, a padstack or an unused pad makes the copper
    // of one differ between layers). For the same type, keep an error before a warning.
    {
        auto rank = [&](const Violation& v) { return severity_rank(v.rule_severity.empty() ? rules.severity(v.type) : v.rule_severity); };
        std::vector<Violation> kept;
        for (std::size_t k = 0, end = 0; k < res.violations.size(); k = end) {
            const auto& type = res.violations[k].type;
            // Separate edges, fill polygons, matched-length rules, missing profiles, diff pair gaps, necks and layers can share item UUIDs.
            const bool repeated = type == vt::kUnconnected || type == vt::kIsolated || type == vt::kStarved ||
                                  type == vt::kViaCount || type == vt::kMissingProfile || type == vt::kDiffPairGap ||
                                  type == vt::kDiffPairUncoupled || type == vt::kLength || type == vt::kSkew ||
                                  type == vt::kConnectionWidth;
            // KiCad reports the same fault on each padstack entry of a via.
            const bool via_layer = (type == vt::kViaDiameter || type == vt::kAnnular) &&
                                   res.violations[k].items.front().kind == ItemKind::Via;
            if (repeated || via_layer || type == vt::kMalformedCourtyard) {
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

    for (auto& v : slivers) res.violations.push_back(std::move(v));

    // Keep every occurrence, including identical messages on the same item.
    if (res.checks.any({vt::kGenericWarning, vt::kGenericError, vt::kUnresolved})) check_text_variables(board, rules, res);

    // Net-tie footprints: a check of its own, next to the pair's own finding.
    if (parts.net_ties) {
        std::vector<Violation> ties;
        res.net_ties_unchecked += ck.net_tie_checks(ties);
        // As in KiCad, each stays: a pair can have a short of its own too, and one pad can be
        // joined to several others by the same graphic.
        res.violations.insert(res.violations.end(), std::make_move_iterator(ties.begin()), std::make_move_iterator(ties.end()));
        if (!ties.empty())
            std::stable_sort(res.violations.begin(), res.violations.end(),
                             [](const Violation& x, const Violation& y) { return violation_key(x) < violation_key(y); });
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
    // outline piece it finds. KiCad inserts a footprint's graphics in drawing order.
    // Within one R-tree leaf it visits them in that order, even if the next is closer.
    // For unrelated edges keep the nearest, preferring contact away from a corner.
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
            if (seg.filled) return false;
            return length(v.pos - seg.a) < 1 || length(v.pos - seg.b) < 1;
        };
        // KiCad stops after the first hit in each of two independent
        // QueryColliding calls, one for Edge.Cuts and one for Margin.
        std::map<std::tuple<int, int, int, bool>, std::size_t> best;
        std::vector<char> drop(res.violations.size(), 0);
        for (std::size_t k = 0; k < res.violations.size(); ++k) {
            const Violation& v = res.violations[k];
            if (v.type != std::string(vt::kEdgeClearance) || v.items.size() != 2) continue;
            ItemRef it = item_of(v);
            if (it.kind == ItemKind::Track) continue;
            const ItemRef edge = edge_of(v);
            const bool margin = edge.kind == ItemKind::Edge && board.edges[static_cast<std::size_t>(edge.index)].margin_layer >= 0;
            auto key = std::make_tuple(static_cast<int>(it.kind), it.index, v.layer, margin);
            auto [pos, added] = best.emplace(key, k);
            if (added) continue;
            const Violation& w = res.violations[pos->second];
            bool better = v.gap < w.gap || (v.gap == w.gap && !at_end(v) && at_end(w));
            const ItemRef a = edge_of(v), b = edge_of(w);
            if (a.kind == ItemKind::Edge && b.kind == ItemKind::Edge) {
                const EdgeSeg& first = board.edges[static_cast<std::size_t>(a.index)];
                const EdgeSeg& second = board.edges[static_cast<std::size_t>(b.index)];
                if (first.footprint >= 0 && first.footprint == second.footprint)
                    better = first.item < second.item;
            }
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

    // A short or an electrical clearance does not suppress a physical finding.
    const auto physical_start = res.violations.size();
    if (res.checks.any({vt::kClearance, vt::kHoleClearance})) ck.physical_checks(res);
    for (auto i = physical_start; i < res.violations.size(); ++i) res.violations[i].physical = true;
    sort_timer.stop();
    if (!board_findings.empty()) {
        res.violations.insert(res.violations.end(), std::make_move_iterator(board_findings.begin()), std::make_move_iterator(board_findings.end()));
    }
    if (opt.netlist && parts.parity) {
        // After the steps above, which keep one finding per item and type: parity findings differ
        // in what they say, not only in their items.
        StageTimer t(times, Stage::SchematicParity);
        res.parity_unchecked = schematic_parity(board, *opt.netlist, res.violations);
    }
    StageTimer severity_timer(times, Stage::Sort);
    if (opt.netlist || !board_findings.empty() || res.violations.size() > physical_start)
        std::stable_sort(res.violations.begin(), res.violations.end(),
                         [](const Violation& x, const Violation& y) { return x.type < y.type; });

    // Severities: a type the board ignores is never reported (KiCad doesn't run it); otherwise
    // the custom rule's severity wins over the board's, as on KiCad's markers. Types that were
    // not selected go here too: until now they could decide what a selected type reports.
    std::map<std::string, bool> reported;
    for (const Check& c : all_checks()) reported[c.type] = res.checks.has(c.type) && rules.severity(c.type) != "ignore";
    res.violations.erase(std::remove_if(res.violations.begin(), res.violations.end(),
                                        [&](const Violation& v) {
                                            const auto it = reported.find(v.type);
                                            if (it == reported.end())
                                                throw std::logic_error("finding type '" + v.type + "' has no row in the table of checks (src/checks.cpp)");
                                            return !it->second;
                                        }),
                         res.violations.end());
    if (!rules.exclusions.empty()) {
        ExclusionPass pass(ck, opt.all_track_errors, res.split_clusters);
        for (auto& v : res.violations) {
            v.exclusion = pass.match(v);
            if (v.exclusion == Violation::kUnconfirmed && v.excluded()) v.exclusion = Violation::kNotExcluded;  // by its rule
        }
    }
    // KiCad lists copper before the hole. When both items have a hole it tests the
    // smaller UUID's copper first and stops at the first hit, even if the other gap is
    // smaller. Keep the native item order and the measured direction as a fallback.
    const auto drilled = [&](ItemRef r) {
        return r.kind == ItemKind::Via || (r.kind == ItemKind::Pad && board.pads[static_cast<std::size_t>(r.index)].has_hole());
    };
    const CheckerRules marker_rules(ck, opt.all_track_errors);
    const MarkerFinder markers(board, ck.flash, marker_rules);
    for (auto& v : res.violations) {
        if (v.type != vt::kHoleClearance || v.physical || !drilled(v.items[0]) || !drilled(v.items[1])) continue;
        for (const Marker& m : markers.copper(v.items[0], v.items[1]).list) {
            if (v.type != m.type) continue;
            v.hole_first = ref_key(m.aux) == ref_key(v.items[0]);
            break;
        }
    }
    // An excluded finding has the board's severity, not its rule's (DRC_REPORT::WriteJsonReport).
    for (auto& v : res.violations) {
        if (v.type == vt::kNotAllowed && v.rule >= 0 && v.excluded() &&
            v.items.front().kind == ItemKind::Zone && !ck.zone_origin_confirmed(v)) {
            if (v.rule_severity == "exclusion") v.rule_severity.clear();
            v.exclusion = Violation::kUnconfirmed;
        }
        if (v.exclusion == Violation::kUnconfirmed) ++res.exclusions_unconfirmed;
        v.severity = v.rule_severity.empty() || v.excluded() ? rules.severity(v.type) : v.rule_severity;
        res.excluded += v.excluded();
    }

    // Count every finding, then leave out the severities that are not wanted.
    for (const auto& v : res.violations) ++res.by_severity[v.excluded() ? "exclusion" : v.severity];
    if (opt.severities) select_severities(res, *opt.severities);

    if (opt.max_per_type) limit_per_type(res, *opt.max_per_type);

    // Each item's net as checked: tracks and vias after propagation, as KiCad names them in its
    // findings ("Blind via [N1]" for a via the file puts on HV2 that touches N1's copper). The
    // creepage comparison pairs findings by these names.
    for (auto& v : res.violations) {
        if (v.type == vt::kUnconnected) continue;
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

    res.ambiguous_paths = std::any_of(ck.path_changes.begin(), ck.path_changes.end(), [](const auto& entry) {
        return entry.second.evaluated.load(std::memory_order_relaxed);
    });
    severity_timer.stop();
    res.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return res;
}

bool same_double(double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); }
bool same_vec(Vec a, Vec b) { return same_double(a.x, b.x) && same_double(a.y, b.y); }

// The same board and geometry are checked both times. Compare the sorted
// findings after severity, deduplication and rule selection. A different
// cache value alone need not change any reported finding.
bool same_finding(const Violation& a, const Violation& b) {
    return violation_key(a) == violation_key(b) &&
           a.items.size() == b.items.size() && a.nets == b.nets &&
           std::equal(a.items.begin(), a.items.end(), b.items.begin(),
                      [](ItemRef x, ItemRef y) { return ref_key(x) == ref_key(y); }) &&
           std::equal(a.path.begin(), a.path.end(), b.path.begin(), b.path.end(), same_vec) &&
           std::tie(a.type, a.layer, a.rule, a.rule_label, a.severity, a.rule_severity, a.exclusion, a.under_min, a.internal_clearance, a.hole_first, a.detail, a.ignored_spokes) ==
           std::tie(b.type, b.layer, b.rule, b.rule_label, b.severity, b.rule_severity, b.exclusion, b.under_min, b.internal_clearance, b.hole_first, b.detail, b.ignored_spokes) &&
           same_double(a.actual, b.actual) && same_double(a.gap, b.gap) &&
           same_double(a.required, b.required) && same_vec(a.pos, b.pos);
}

bool same_result(const DrcResult& a, const DrcResult& b) {
    return a.thermals_unchecked == b.thermals_unchecked &&
           a.creepage_arcs_unchecked == b.creepage_arcs_unchecked &&
           a.ambiguous_paths == b.ambiguous_paths &&
           a.text_variables_unchecked == b.text_variables_unchecked &&
           a.disallow_unchecked == b.disallow_unchecked &&
           a.physical_unchecked == b.physical_unchecked &&
           a.text_thickness_unchecked == b.text_thickness_unchecked &&
           a.text_thickness_unchecked_uuids == b.text_thickness_unchecked_uuids &&
           a.silk_knockout_unchecked == b.silk_knockout_unchecked &&
           a.mask_faces_unchecked == b.mask_faces_unchecked && a.mask_faces_sampled == b.mask_faces_sampled &&
           a.net_ties_unchecked == b.net_ties_unchecked &&
           a.net_lengths_unchecked == b.net_lengths_unchecked &&
           a.pair_gaps_unchecked == b.pair_gaps_unchecked &&
           a.pair_lengths_unchecked == b.pair_lengths_unchecked &&
           a.via_drills_unchecked == b.via_drills_unchecked &&
           a.annular_widths_unchecked == b.annular_widths_unchecked &&
           a.track_lengths_unchecked == b.track_lengths_unchecked &&
           a.track_joints_unchecked == b.track_joints_unchecked &&
           a.courtyards_unchecked == b.courtyards_unchecked &&
           a.bores_unreported == b.bores_unreported &&
           a.creepage_bores_unchecked == b.creepage_bores_unchecked &&
           a.excluded == b.excluded &&
           a.exclusions_unconfirmed == b.exclusions_unconfirmed &&
           a.by_severity == b.by_severity &&
           std::equal(a.violations.begin(), a.violations.end(),
                      b.violations.begin(), b.violations.end(), same_finding);
}

}  // namespace

DrcResult run_drc(const Board& input, const Rules& rules, const DrcOptions& opt) {
    // These indices also address derived tables in the pair and zone checks.
    // Check them once, before propagation or a replay can obscure their source.
    auto check_nets = [&](const auto& items) {
        for (const auto& item : items)
            if (item.net != 0 && static_cast<std::size_t>(item.net) >= input.nets.size())
                throw std::invalid_argument("board item has an invalid net index");
    };
    check_nets(input.tracks);
    check_nets(input.vias);
    check_nets(input.pads);
    check_nets(input.graphics);
    check_nets(input.zones);
    for (const Footprint& fp : input.footprints) {
        if (fp.first_pad < 0 || fp.pad_count < 0 || fp.pad_count > std::numeric_limits<int>::max() - fp.first_pad ||
            static_cast<std::size_t>(fp.first_pad + fp.pad_count) > input.pads.size())
            throw std::invalid_argument("footprint has an invalid pad range");
    }
    if (input.enabled_other_layers > input.tech_layers.size())
        throw std::invalid_argument("invalid number of enabled board layers");

    for (std::size_t i = 0; i < input.pads.size(); ++i) {
        const auto& p = input.pads[i];
        const auto* fp = input.footprint_at(p.footprint);
        // Detached pads keep their geometry but cannot inherit footprint rules.
        if (fp && (i < static_cast<std::size_t>(fp->first_pad) || i >= static_cast<std::size_t>(fp->first_pad + fp->pad_count)))
            throw std::invalid_argument("pad outside its footprint");
        // A per-layer copper override need not be a pad-definition variant.
        if (p.copper.empty() || p.geoms.empty() || p.checked_shapes.size() != p.checked_layers.size() ||
            std::any_of(p.layer_shape.begin(), p.layer_shape.end(), [&](auto shape) { return shape >= p.copper.size(); }) ||
            std::any_of(p.checked_shapes.begin(), p.checked_shapes.end(),
                        [&](auto shape) { return shape >= p.copper.size() || shape >= p.geoms.size(); }))
            throw std::invalid_argument("invalid padstack shape");
    }
    TrackOrder order;
    auto result = check_order(input, rules, opt, order);
    if (order.too_many) {
        result.ambiguous_zone_queries = true;
        return result;
    }
    if (order.candidates.empty()) return result;

    // Count non-board combinations across all conflicting (zone, layer) entries.
    // Fail closed if the Cartesian product exceeds the bounded replay limit.
    std::vector<TrackOrder::ZoneLayer> keys;
    keys.reserve(order.candidates.size());
    std::size_t total = 1;
    for (const auto& [zl, list] : order.candidates) {
        keys.push_back(zl);
        const std::size_t choices = list.size() + 1;
        if (choices > (TrackOrder::kMaxStates + 1) / total) {
            result.ambiguous_zone_queries = true;
            return result;
        }
        total *= choices;
    }
    if (total - 1 > TrackOrder::kMaxStates) {
        result.ambiguous_zone_queries = true;
        return result;
    }

    order.replay = true;
    auto differs = [&]() {
        const auto other = check_order(input, rules, opt, order);
        result.seconds += other.seconds;
        result.times.merge(other.times);
        if (same_result(result, other)) return false;
        result.ambiguous_zone_queries = true;
        return true;
    };
    for (std::size_t combo = 1; combo < total; ++combo) {
        std::size_t rem = combo;
        order.forced.clear();
        for (std::size_t k = 0; k < keys.size(); ++k) {
            const auto& list = order.candidates[keys[k]];
            const std::size_t c = rem % (list.size() + 1);
            rem /= (list.size() + 1);
            if (c > 0) order.forced[keys[k]] = list[c - 1];
        }
        if (differs()) return result;
    }
    return result;
}

}  // namespace hd
