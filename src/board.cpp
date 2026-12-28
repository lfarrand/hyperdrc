// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/board.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "hd/rules.hpp"
#include "hd/sexpr.hpp"
#include "kicad_arc.hpp"
#include "item_kinds.hpp"
#include "text.hpp"

namespace hd {

double Pad::mask_expansion(int layer) const {
    if (!layers) return 0;  // A mask-only pad already gives the size of the opening.
    const Vec size = copper_on(layer).size;
    return std::max(mask_margin, -half_of(std::min(size.x, size.y)));
}

bool Footprint::has_attribute(std::string_view a) const {
    return std::find(attributes.begin(), attributes.end(), a) != attributes.end();
}

bool Footprint::is_net_tie() const {
    return std::any_of(net_tie_groups.begin(), net_tie_groups.end(), [](const auto& group) { return !group.empty(); });
}

int Footprint::net_tie_group(std::string_view number) const {
    if (number.empty()) return -1;  // An unnumbered pad never belongs to a group.
    int found = -1;
    for (std::size_t g = 0; g < net_tie_groups.size(); ++g)
        for (const auto& n : net_tie_groups[g])
            if (n == number) found = static_cast<int>(g);
    return found;
}

int Board::copper_index(std::string_view name) const {
    for (std::size_t i = 0; i < copper_layers.size(); ++i)
        if (copper_layers[i] == name) return static_cast<int>(i);
    return -1;
}

int Board::net_id(const std::string& name) {
    if (name.empty()) return 0;
    if (nets.empty()) nets.push_back("");
    auto it = net_index_.find(name);
    if (it != net_index_.end()) return it->second;
    int id = static_cast<int>(nets.size());
    nets.push_back(name);
    net_index_.emplace(name, id);
    return id;
}

bool copper_order_key(std::string_view name, int& key) {
    if (name == "F.Cu") {
        key = 0;
        return true;
    }
    if (name == "B.Cu") {
        key = 1 << 20;
        return true;
    }
    if (name.size() > 5 && name.substr(0, 2) == "In" && name.substr(name.size() - 3) == ".Cu") {
        std::string_view digits = name.substr(2, name.size() - 5);
        if (digits.empty() || digits.size() > 4) return false;
        int n = 0;
        for (char c : digits) {
            if (!std::isdigit(static_cast<unsigned char>(c))) return false;
            n = n * 10 + (c - '0');
        }
        if (n < 1) return false;
        key = n;
        return true;
    }
    return false;
}

namespace {

// Collects repeated notes as one line each with a count.
class Notes {
public:
    void add(const std::string& what, int line) {
        auto it = index_.find(what);
        if (it == index_.end()) {
            index_.emplace(what, entries_.size());
            entries_.push_back({what, line, 1});
        } else {
            ++entries_[it->second].count;
        }
    }
    void flush(std::vector<std::string>& out) const {
        for (const auto& e : entries_) {
            std::ostringstream s;
            s << e.what << " (";
            if (e.count > 1) s << e.count << " times, first ";
            s << "at line " << e.line << ")";
            out.push_back(s.str());
        }
    }

private:
    struct Entry {
        std::string what;
        int line;
        int count;
    };
    std::map<std::string, std::size_t> index_;
    std::vector<Entry> entries_;
};

const SNode& req(const SNode& n, std::string_view key) {
    const SNode* c = n.find(key);
    if (!c) throw ParseError("'" + n.head() + "' is missing (" + std::string(key) + ")", n.line);
    return *c;
}

// Board coordinates are within +-1 km: anything else is corrupt input, and rejecting it keeps
// every later computation finite.
constexpr double kMaxMm = 1e6;

double coord(const SNode& n, std::size_t i) {
    double v = n.number_at(i);
    if (std::abs(v) > kMaxMm) throw ParseError("'" + n.head() + "' value out of range", n.items[i].line);
    return to_nm(v);
}

double size_of(const SNode& n) {
    double v = coord(n, 1);
    if (v < 0) throw ParseError("'" + n.head() + "' must not be negative", n.items[1].line);
    return v;
}

Vec point(const SNode& n) { return {coord(n, 1), coord(n, 2)}; }

std::string uuid_of(const SNode& n) {
    const SNode* u = n.find("uuid");
    if (!u) u = n.find("tstamp");  // KiCad 6 and older
    return (u && u->size() > 1 && !u->items[1].is_list) ? u->items[1].atom : std::string();
}

// An item id as KiCad compares them (KIID): 16 bytes, whatever the spelling.
using ItemId = std::array<unsigned char, 16>;

struct ItemIdHash {
    std::size_t operator()(const ItemId& id) const {
        std::uint64_t h = 14695981039346656037u;  // FNV-1a
        for (unsigned char b : id) h = (h ^ b) * 1099511628211u;
        return static_cast<std::size_t>(h);
    }
};

// Reads an id: a uuid, or the up to 8 hexadecimal digits of KiCad 5, which are its last bytes.
// KiCad gives anything else a new random id, so such an id is equal to no other: nullopt.
std::optional<ItemId> item_id(std::string_view s) {
    std::size_t digit = 0;
    if (!s.empty() && s.size() <= 8) digit = 32 - s.size();
    else if (s.size() > 32 && s.front() == '{' && s.back() == '}') s = s.substr(1, s.size() - 2);
    const bool dashes = s.size() == 36;
    if (digit == 0 && !dashes && s.size() != 32) return std::nullopt;
    ItemId id{};
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (dashes && (i == 8 || i == 13 || i == 18 || i == 23)) {
            if (c != '-') return std::nullopt;
            continue;
        }
        if (!std::isxdigit(static_cast<unsigned char>(c))) return std::nullopt;
        const int v = c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10;
        id[digit / 2] = static_cast<unsigned char>(id[digit / 2] * 16 + v);
        ++digit;
    }
    return id;
}

bool is_unsigned_int(const std::string& s) {
    return !s.empty() && s.size() < 10 &&
           std::all_of(s.begin(), s.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); });
}

class Loader {
public:
    Loader(Board& b, std::string_view text, StageTimes* times = nullptr) : b_(b), text_(text), times_(times) {}

    void load(const SNode& root) {
        if (root.head() != "kicad_pcb") throw ParseError("not a KiCad board (expected 'kicad_pcb')", root.line);
        if (const SNode* v = root.find("version")) {
            b_.version = v->atom_at(1);
            double n = 0;
            if (parse_number(b_.version, n)) version_ = static_cast<long>(std::clamp(n, 0.0, 1e9));
        }
        read_layers(root);
        if (const auto* setup = root.find("setup")) {
            if (const auto* m = setup->find("pad_to_mask_clearance")) b_.mask_margin = coord(*m, 1);
            if (const auto* w = setup->find("solder_mask_min_width")) b_.mask_min_width = coord(*w, 1);
            b_.allow_mask_bridges_in_footprints = flag(setup->find("allow_soldermask_bridges_in_footprints"));
            if (const auto* t = setup->find("tenting")) tented_ = tenting(*t, {});
        }
        if (const SNode* g = root.find("general"))
            if (const SNode* t = g->find("thickness"); t && t->size() >= 2) b_.thickness = coord(*t, 1);
        for (const SNode* n : root.find_all("net")) {
            if (n->size() >= 3) net_table_[n->atom_at(1)] = n->atom_at(2);
        }
        b_.net_id("");
        for (const auto& c : root.items) {
            if (!c.is_list) continue;
            const std::string& h = c.head();
            if (!board_item_kind(h)) unknown_kind(c, "");
            else if (h == "segment") read_segment(c);
            else if (h == "arc") read_arc(c);
            else if (h == "via") read_via(c);
            else if (h == "gr_line" || h == "gr_arc" || h == "gr_circle" || h == "gr_rect" || h == "gr_poly" || h == "gr_curve") read_graphic(c);
            else if (h == "gr_text" || h == "gr_text_box") {
                read_text(c, -1, Placement{});
            } else if (unchecked_kind(h)) {
                read_unchecked(c, "");
                if (h == "dimension") {
                    read_dimension(c, -1, Placement{});
                } else if (h == "table") {
                    if (const auto* cells = c.find("cells"))
                        for (const auto* cell : cells->find_all("table_cell")) read_text(*cell, -1, Placement{}, &c);
                }
            } else if (h == "footprint" || h == "module") read_footprint(c);
            else if (h == "zone") read_zone(c, -1, Placement{});
            else if (h == "group" || h == "generated") read_group(c, -1);
        }
        resolve_groups();
        std::size_t unfilled = 0;
        for (const auto& z : b_.zones)
            if (!z.rule_area && !z.filled && z.layers) ++unfilled;
        if (unfilled)
            b_.notes.push_back(std::to_string(unfilled) + " zones not filled: not checked (fill them in KiCad, then check again)");
        notes_.flush(b_.notes);
    }

private:
    Board& b_;
    std::string_view text_;
    StageTimes* times_ = nullptr;  // fills are timed on their own
    Notes notes_;
    std::map<std::string, std::string> net_table_;
    int next_edge_item_ = 0;
    std::vector<std::pair<std::size_t, std::size_t>> edge_surface_links_;
    long version_ = 0;

    // A group as the file gives it. Its members can come after it.
    struct GroupInfo {
        Group group;
        std::optional<ItemId> id;
        std::vector<ItemId> members;
        bool generated = false;
    };
    std::vector<GroupInfo> group_infos_;

    // (group "name" (uuid ...) (members ...)), or a (generated ...) item: KiCad makes a group of
    // that too, a tuning pattern, and gives it that name whatever its (name ...) is.
    void read_group(const SNode& n, int footprint) {
        GroupInfo g;
        g.group.footprint = footprint;
        g.generated = n.head() == "generated";
        if (g.generated) g.group.name = "Tuning Pattern";
        // parseGROUP uses the last id or uuid. parseGENERATOR takes
        // the first field as its id. Both append every members list.
        for (std::size_t i = 1; i < n.size(); ++i) {
            const auto& field = n.items[i];
            if (!field.is_list) {
                if (!g.generated && field.quoted) g.group.name = field.atom;
            } else if (field.head() == "members") {
                for (std::size_t j = 1; j < field.size(); ++j) {
                    if (field.items[j].is_list) continue;
                    if (auto member = item_id(field.items[j].atom)) g.members.push_back(*member);
                }
            } else if ((!g.generated || i == 1) && (field.head() == "id" || field.head() == "uuid")) {
                if (field.size() > 1 && !field.items[1].is_list) g.id = item_id(field.items[1].atom);
            }
        }
        group_infos_.push_back(std::move(g));
    }

    // Puts the items in their groups, as KiCad does once it has read the board (resolveGroups).
    void resolve_groups() {
        if (group_infos_.empty()) return;
        // KiCad makes the plain groups first, then the generated ones.
        std::stable_partition(group_infos_.begin(), group_infos_.end(), [](const GroupInfo& g) { return !g.generated; });

        // The item of each id that a group names. An id that two items have means the last one in
        // the file, and a group before any other item.
        struct Target {
            int* group = nullptr;   // where the item keeps its group
            int footprint = -1;     // the footprint that the item is in
            int line = -1;
            int as_group = -1;      // the item is a group: its index
            int edge = -1;          // the item is an outline graphic: its last piece in Board::edges
        };
        std::unordered_map<ItemId, Target, ItemIdHash> targets;
        for (const GroupInfo& g : group_infos_)
            for (const ItemId& m : g.members) targets.emplace(m, Target{});
        auto offer = [&](const std::string& uuid, int* group, int footprint, int line, int edge = -1) {
            const std::optional<ItemId> id = item_id(uuid);
            if (!id) return;
            auto it = targets.find(*id);
            if (it != targets.end() && line >= it->second.line) it->second = {group, footprint, line, -1, edge};
        };
        for (Footprint& f : b_.footprints) offer(f.uuid, &f.group, -1, f.line);
        for (Track& t : b_.tracks) offer(t.uuid, &t.group, -1, t.line);
        for (Via& v : b_.vias) offer(v.uuid, &v.group, -1, v.line);
        for (Pad& p : b_.pads) offer(p.uuid, &p.group, p.footprint, p.line);
        for (Zone& z : b_.zones) offer(z.uuid, &z.group, z.footprint, z.line);
        for (Text& t : b_.texts) offer(t.uuid, &t.group, t.footprint, t.line);
        for (CopperGraphic& g : b_.surface) offer(g.uuid, &g.group, g.footprint, g.line);
        for (CopperGraphic& g : b_.mask_graphics) offer(g.uuid, &g.group, g.footprint, g.line);
        for (CopperGraphic& g : b_.graphics) offer(g.uuid, &g.group, g.footprint, g.line);
        for (std::size_t i = 0; i < b_.edges.size(); ++i) {
            EdgeSeg& e = b_.edges[i];
            offer(e.uuid, &e.group, e.footprint, e.line, static_cast<int>(i));
        }

        b_.groups.reserve(group_infos_.size());  // the targets point into it
        std::unordered_map<ItemId, int, ItemIdHash> group_index;
        for (const GroupInfo& g : group_infos_) {
            const int index = static_cast<int>(b_.groups.size());
            b_.groups.push_back(g.group);
            if (!g.id) continue;
            group_index[*g.id] = index;
            if (auto it = targets.find(*g.id); it != targets.end())
                it->second = {&b_.groups.back().parent, g.group.footprint, -1, index, -1};
        }
        for (std::size_t i = 0; i < group_infos_.size(); ++i) {
            const GroupInfo& g = group_infos_[i];
            const int into = g.id ? group_index[*g.id] : static_cast<int>(i);
            for (const ItemId& m : g.members) {
                const Target& t = targets[m];
                // Only an item with the same owner: the board, or the same footprint.
                if (!t.group || t.footprint != b_.groups[static_cast<std::size_t>(into)].footprint) continue;
                // Not a group into itself, nor into a group that is in it.
                bool loop = false;
                for (int up = into; up >= 0 && !loop; up = b_.groups[static_cast<std::size_t>(up)].parent) loop = up == t.as_group;
                if (loop) continue;
                *t.group = into;  // the last group to name an item has it
                // An outline graphic of several pieces has them one after the other.
                for (int piece = t.edge; piece >= 0; --piece) {
                    EdgeSeg& e = b_.edges[static_cast<std::size_t>(piece)];
                    if (e.item != b_.edges[static_cast<std::size_t>(t.edge)].item) break;
                    e.group = into;
                }
            }
        }
        for (const auto& [si, ei] : edge_surface_links_) b_.surface[si].group = b_.edges[ei].group;
    }

    void read_layers(const SNode& root) {
        std::vector<std::tuple<int, std::string, std::string>> cu;
        if (const SNode* layers = root.find("layers")) {
            for (const auto& l : layers->items) {
                if (!l.is_list || l.size() < 2) continue;
                const std::string& name = l.atom_at(1);
                int key = 0;
                std::string user = l.size() > 3 && !l.items[3].is_list ? l.items[3].atom : std::string();
                if (copper_order_key(name, key)) cu.emplace_back(key, name, user);
                else b_.other_layers.emplace_back(name, user);
            }
        }
        // BOARD_DESIGN_SETTINGS::SetEnabledLayers always enables these four.
        for (const char* mandatory : {"Edge.Cuts", "Margin", "F.CrtYd", "B.CrtYd"})
            if (std::none_of(b_.other_layers.begin(), b_.other_layers.end(), [&](const auto& l) { return l.first == mandatory; }))
                b_.other_layers.emplace_back(mandatory, "");
        b_.enabled_other_layers = b_.other_layers.size();
        if (cu.empty()) {
            notes_.add("no copper layers declared; assuming F.Cu and B.Cu", root.line);
            cu = {{0, "F.Cu", ""}, {1 << 20, "B.Cu", ""}};
        }
        std::sort(cu.begin(), cu.end());
        cu.erase(std::unique(cu.begin(), cu.end(), [](const auto& x, const auto& y) { return std::get<0>(x) == std::get<0>(y); }),
                 cu.end());
        for (auto& [k, n, u] : cu) {
            b_.copper_layers.push_back(n);
            b_.copper_user_names.push_back(u);
        }
    }

    int net_of(const SNode& n) {
        const SNode* net = n.find("net");
        if (!net || net->size() < 2) return 0;
        const SNode& a = net->items[1];
        if (a.is_list) throw ParseError("'net' item 1 should be an atom", a.line);
        if (!a.quoted && !net_table_.empty()) {
            auto it = net_table_.find(a.atom);
            if (it != net_table_.end()) return b_.net_id(it->second);
            if (is_unsigned_int(a.atom)) notes_.add("net number not in the net table, treated as its own net", a.line);
        }
        if (!a.quoted && a.atom == "0") return 0;  // KiCad's "no net" code
        return b_.net_id(a.atom);
    }

    static unsigned sides(const SNode* layers, std::string_view suffix) {
        unsigned bits = 0;
        if (layers)
            for (const auto& c : layers->items) {
                std::string_view name = c.atom;
                if (name.size() == suffix.size() + 1 && name.substr(1) == suffix)
                    bits |= name[0] == '*' ? 3u : name[0] == 'F' ? 1u : name[0] == 'B' ? 2u : 0u;
            }
        return bits;
    }

    int copper_layer(const SNode& n, std::string_view what) {
        const std::string name = n.find("layers") ? std::string(graphic_layer(n)) : req(n, "layer").atom_at(1);
        int l = b_.copper_index(name);
        if (l < 0) notes_.add(std::string(what) + " on a layer that is not copper (" + name + ") skipped", n.line);
        return l;
    }

    MaskSides tented_{true, true};

    static MaskSides tenting(const SNode& t, MaskSides defaults) {
        MaskSides result = defaults;
        for (const auto& v : t.items) {
            if (!v.is_list) {
                if (v.atom == "none") result = defaults;
                if (v.atom == "front" || v.atom == "back") result[v.atom == "back"] = true;
            } else if (v.head() == "front" || v.head() == "back") {
                const bool back = v.head() == "back";
                result[back] = v.atom_at(1) == "yes" || (v.atom_at(1) != "no" && defaults[back]);
            }
        }
        return result;
    }

    static MaskSides mask_layers(const SNode* layers) {
        MaskSides sides{};
        if (layers) {
            for (const auto& l : layers->items) {
                if (l.atom == "*.Mask" || l.atom == "F.Mask") sides[0] = true;
                if (l.atom == "*.Mask" || l.atom == "B.Mask") sides[1] = true;
            }
        }
        return sides;
    }

    static std::uint16_t surface_layer_mask(const SNode* layers) {
        std::uint16_t mask = 0;
        if (!layers) return mask;
        for (std::size_t i = 1; i < layers->size(); ++i) {
            if (layers->items[i].is_list) continue;
            const std::string_view a = layers->items[i].atom;
            if (const std::uint16_t bit = surface_layer_bit(a)) {
                mask |= bit;
            } else if (a == "*.SilkS" || a == "F&B.SilkS") {
                mask |= surface_bit::kSilkF | surface_bit::kSilkB;
            } else if (a == "*.Mask" || a == "F&B.Mask") {
                mask |= surface_bit::kMaskF | surface_bit::kMaskB;
            } else if (a == "*.Adhes" || a == "F&B.Adhes") {
                mask |= surface_bit::kAdhesF | surface_bit::kAdhesB;
            } else if (a == "*.Paste" || a == "F&B.Paste") {
                mask |= surface_bit::kPasteF | surface_bit::kPasteB;
            } else if (a == "*.CrtYd" || a == "F&B.CrtYd") {
                mask |= surface_bit::kCrtYdF | surface_bit::kCrtYdB;
            } else if (a == "*.Fab" || a == "F&B.Fab") {
                mask |= surface_bit::kFabF | surface_bit::kFabB;
            } else if (a == "*") {
                mask |= surface_bit::kFront | surface_bit::kBack | surface_bit::kEdgeCuts | surface_bit::kMargin;
            }
        }
        return mask;
    }

    std::optional<double> mask_margin(const SNode& n, bool inherit_zero = false) const {
        if (const auto* m = n.find("solder_mask_margin")) {
            const double v = coord(*m, 1);
            if (!inherit_zero || version_ > 20240201 || v != 0) return v;
        }
        return {};
    }

    void read_segment(const SNode& n) {
        Track t;
        t.a = point(req(n, "start"));
        t.b = point(req(n, "end"));
        add_track(n, t, "track");
    }

    void check_arc_ends(const SNode& n, Vec start, Vec mid, Vec end) {
        // A circle given by three points with equal ends falls back to a point in make_arc.
        if (start.x == end.x && start.y == end.y && (mid.x != start.x || mid.y != start.y)) {
            b_.incomplete_geometry = true;
            notes_.add("full-circle arc not fully checked: the start and end coincide", n.line);
        }
    }

    void read_arc(const SNode& n) {
        Track t;
        t.a = point(req(n, "start"));
        Vec m = point(req(n, "mid"));
        t.mid = m;
        t.b = point(req(n, "end"));
        check_arc_ends(n, t.a, m, t.b);
        bool large = false;
        t.arc = !kicad_straight_arc(t.a, m, t.b);
        t.curved = t.arc && make_kicad_arc(t.a, m, t.b, t.geom, &large);
        if (large) note_large_arc(n);
        add_track(n, t, "arc track");
    }

    void add_track(const SNode& n, Track& t, std::string_view what) {
        t.width = size_of(req(n, "width"));
        if (const auto* layers = n.find("layers")) {
            // parseLayersForCuItemWithSoldermask requires one copper layer.
            const auto cu = layer_mask(layers);
            if (!std::has_single_bit(cu)) throw ParseError("track needs one copper layer", n.line);
            t.layer = std::countr_zero(cu);
            const auto sides = mask_layers(layers);
            if ((sides[0] && t.layer != 0) || (sides[1] && t.layer + 1 != static_cast<int>(b_.copper_layers.size())))
                throw ParseError("track and mask must be on the same face", n.line);
            t.mask = sides[0] || sides[1];
            t.mask_margin = std::max(mask_margin(n).value_or(b_.mask_margin), -half_of(t.width));
        } else {
            t.layer = copper_layer(n, what);
        }
        if (t.layer < 0) return;
        t.net = net_of(n);
        t.uuid = uuid_of(n);
        t.line = n.line;
        b_.tracks.push_back(std::move(t));
    }

    // A yes/no flag item: (keyword) or (keyword yes) is set, (keyword no) is not.
    static bool flag(const SNode* f) {
        if (!f) return false;
        return f->size() < 2 || f->items[1].is_list || f->items[1].atom != "no";
    }

    void read_via(const SNode& n) {
        Via v;
        const auto* tent = n.find("tenting");
        v.tented = tent ? tenting(*tent, tented_) : tented_;
        v.at = point(req(n, "at"));
        v.size = size_of(req(n, "size"));
        v.drill = size_of(req(n, "drill"));
        if (n.find("padstack")) notes_.add("via padstack per-layer sizes ignored; the main size is used", n.line);
        for (const auto& a : n.items) {
            if (a.is_list || a.quoted) continue;
            if (a.atom == "micro") v.type = ViaType::Micro;
            else if (a.atom == "blind") v.type = ViaType::Blind;
            else if (a.atom == "buried") v.type = ViaType::Buried;
        }
        v.micro = v.type == ViaType::Micro;
        const SNode* layers = n.find("layers");
        const int last = static_cast<int>(b_.copper_layers.size()) - 1;
        int from = 0, to = last;
        if (layers && layers->size() >= 3) {
            int l0 = b_.copper_index(layers->atom_at(1)), l1 = b_.copper_index(layers->atom_at(2));
            if (l0 < 0 || l1 < 0) {
                notes_.add("via with a layer that is not copper skipped", n.line);
                return;
            }
            from = std::min(l0, l1);
            to = std::max(l0, l1);
        } else {
            notes_.add("via without two layers treated as through-hole", n.line);
        }
        v.drill_start = from;
        v.drill_end = to;
        // KiCad: a through via is on every copper layer, whatever its layer pair says.
        v.layer_from = v.type == ViaType::Through ? 0 : from;
        v.layer_to = v.type == ViaType::Through ? last : to;
        if (flag(n.find("remove_unused_layers")))
            v.unused = flag(n.find("keep_end_layers")) ? UnusedLayers::RemoveExceptStartEnd : UnusedLayers::RemoveAll;
        if (flag(n.find("start_end_only"))) v.unused = UnusedLayers::StartEndOnly;
        if (const SNode* z = n.find("zone_layer_connections")) {
            for (std::size_t i = 1; i < z->size(); ++i) {
                if (z->items[i].is_list) continue;
                int l = b_.copper_index(z->items[i].atom);
                if (l >= 0 && l < 64) v.zone_layers |= std::uint64_t{1} << l;
            }
        }
        v.net = net_of(n);
        v.free = flag(n.find("free"));
        v.uuid = uuid_of(n);
        v.line = n.line;
        b_.vias.push_back(std::move(v));
    }

    int edge_footprint_ = -1;  // the footprint being read, for its outline graphics

    void add_edge(const SNode& n, int item, Vec a, Vec b, const Arc* arc = nullptr) {
        EdgeSeg e;
        e.footprint = edge_footprint_;
        e.a = a;
        e.b = b;
        if (arc) {
            e.curved = true;
            e.geom = *arc;
        }
        e.item = item;
        e.kind = n.head();
        e.uuid = uuid_of(n);
        e.line = n.line;
        b_.edges.push_back(std::move(e));
    }

    void note_large_arc(const SNode& n) {
        b_.incomplete_geometry = true;
        notes_.add("large-radius arc not fully checked: KiCad can measure two chords instead of the arc", n.line);
    }

    // KiCad checks the segments of the polygon's SHAPE_LINE_CHAIN. Keep the arc for the
    // other checks, but do not certify the clearance to this edge.
    void add_edge_arc(const SNode& n, int item, Vec s, Vec m, Vec e) {
        check_arc_ends(n, s, m, e);
        Arc a;
        if (make_arc(s, m, e, a)) {
            b_.incomplete_geometry = true;
            notes_.add("arc in an Edge.Cuts polygon not fully checked: KiCad measures the polygon chords", n.line);
            add_edge(n, item, s, e, &a);
        } else {
            add_edge(n, item, s, e);
        }
    }

    // Footprint children are stored in the footprint's frame: rotated, then moved.
    struct Placement {
        Vec at;
        double angle = 0;
        Vec operator()(Vec p) const { return rotate_board(p, angle) + at; }
    };

    int other_layer(std::string_view name) {
        auto& layers = b_.other_layers;
        auto it = std::find_if(layers.begin(), layers.end(), [&](const auto& l) { return l.first == name; });
        const int index = static_cast<int>(b_.copper_layers.size() + (it - layers.begin()));
        if (it == layers.end()) layers.emplace_back(name, "");
        return index;
    }

    void read_graphic(const SNode& n) {
        const auto layer = graphic_layer(n);
        if (layer == "Edge.Cuts") {
            const std::size_t before = b_.edges.size();
            add_outline(n, Placement{});
            add_graphic(n, other_layer("Edge.Cuts"), -1, Placement{});
            if (b_.edges.size() > before) edge_surface_links_.emplace_back(b_.surface.size() - 1, before);
        } else if (const int l = b_.copper_index(layer); l >= 0) {
            add_graphic(n, l, -1, Placement{});
        } else if (surface_layer(layer)) {
            add_graphic(n, other_layer(layer), -1, Placement{});
        }
    }

    // KiCad's layer masks include the original 14 inner layers, numbered
    // from the back. These names apply to lists, not single layer fields.
    static std::string_view graphic_mask_layer(std::string_view name) {
        if (name == "*.Cu" || name == "*In.Cu") return "In30.Cu";
        if (name == "F&B.Cu") return "B.Cu";
        if (name.starts_with("Inner")) {
            static constexpr std::pair<std::string_view, std::string_view> aliases[] = {
                {"Inner1.Cu", "In14.Cu"}, {"Inner2.Cu", "In13.Cu"}, {"Inner3.Cu", "In12.Cu"},
                {"Inner4.Cu", "In11.Cu"}, {"Inner5.Cu", "In10.Cu"}, {"Inner6.Cu", "In9.Cu"},
                {"Inner7.Cu", "In8.Cu"},  {"Inner8.Cu", "In7.Cu"},  {"Inner9.Cu", "In6.Cu"},
                {"Inner10.Cu", "In5.Cu"}, {"Inner11.Cu", "In4.Cu"}, {"Inner12.Cu", "In3.Cu"},
                {"Inner13.Cu", "In2.Cu"}, {"Inner14.Cu", "In1.Cu"}};
            for (const auto& [old_name, current] : aliases)
                if (name == old_name) return current;
        }
        return name;
    }

    // parsePCB_SHAPE applies layer and layers in file order. SetLayerSet changes
    // the current layer only for copper, in KiCad order (front, back, inner).
    std::string_view graphic_layer(const SNode& n) const {
        std::string_view layer = "F.Cu";
        for (const SNode& field : n.items) {
            if (!field.is_list) continue;
            if (field.head() == "layer") {
                layer = field.size() > 1 && !field.items[1].is_list ? std::string_view(field.items[1].atom) : std::string_view{};
            } else if (field.head() == "layers") {
                // SetLayerSet uses the full mask, even on a two-layer board.
                // Check whether the selected layer is enabled only after this step.
                int last = -1;
                for (std::size_t i = 1; i < field.size(); ++i) {
                    if (field.items[i].is_list) continue;
                    const auto name = graphic_mask_layer(field.items[i].atom);
                    int key = 0;
                    if (!copper_order_key(name, key)) continue;
                    const int order = name == "B.Cu" ? 1 : key == 0 ? 0 : key + 1;
                    if (order > last) {
                        last = order;
                        layer = name;
                    }
                }
            }
        }
        return layer;
    }

    // Points of a (pts ...) list as KiCad reads an outline: arcs as the points it makes of them.
    static std::vector<Vec> outline_points(const SNode& pts) {
        std::vector<Vec> out;
        for (const auto& p : pts.items) {
            if (!p.is_list) continue;
            if (p.head() == "xy") append_outline_point(out, point(p));
            else if (p.head() == "arc") append_outline_arc(out, point(req(p, "start")), point(req(p, "mid")), point(req(p, "end")));
        }
        return out;
    }

    static bool surface_layer(std::string_view layer) {
        return surface_layer_bit(layer) != 0 && layer != "Edge.Cuts";
    }

    // PCB_IO_KICAD_SEXPR_PARSER::parsePCB_SHAPE.
    void add_graphic(const SNode& n, int layer, int footprint, const Placement& place) {
        CopperGraphic g;
        g.kind = n.head();
        const std::string h = g.kind.substr(3);  // gr_ or fp_
        GraphicGeom& s = g.geom;
        if (h == "line") {
            s.shape = GraphicShape::Line;
            s.pts = {point(req(n, "start")), point(req(n, "end"))};
        } else if (h == "arc") {
            s.shape = GraphicShape::Arc;
            if (const SNode* angle = n.find("angle"); angle && !n.find("mid")) {
                // Before KiCad 6: the centre, the start and the angle.
                const Vec c = point(req(n, "start")), from = point(req(n, "end")) - c;
                const double a = angle->number_at(1);
                if (std::abs(a) > 720) throw ParseError("arc angle out of range", n.line);
                s.pts = {from + c, rotate_board(from, -a / 2) + c, rotate_board(from, -a) + c};
            } else {
                s.pts = {point(req(n, "start")), point(req(n, "mid")), point(req(n, "end"))};
            }
        } else if (h == "circle") {
            s.shape = GraphicShape::Circle;
            s.pts = {point(req(n, "center")), point(req(n, "end"))};
        } else if (h == "rect") {
            s.shape = GraphicShape::Rect;
            const Vec a = point(req(n, "start")), b = point(req(n, "end"));
            s.pts = {a, b};
            // KiCad normalises a rectangle on the board (its first corner becomes the top left).
            if (footprint < 0) s.pts = {{std::min(a.x, b.x), std::min(a.y, b.y)}, {std::max(a.x, b.x), std::max(a.y, b.y)}};
            if (const SNode* r = n.find("radius")) s.corner_radius = std::max(0.0, coord(*r, 1));
        } else if (h == "poly") {
            s.shape = GraphicShape::Poly;
            s.pts = outline_points(req(n, "pts"));
        } else {  // curve
            s.shape = GraphicShape::Curve;
            for (const auto& p : req(n, "pts").items)
                if (p.is_list && p.head() == "xy") s.pts.push_back(point(p));
            if (s.pts.size() != 4) throw ParseError("'" + g.kind + "' needs four points", n.line);
        }
        // KiCad uses -1 nm for a filled shape with no stroke.
        s.width = stroke_width(n, true);
        s.filled = fill_of(n, h, s.width, false);
        if (s.width <= 0 && !s.filled) s.width = to_nm(0.1);  // KiCad: only a filled shape may have no width
        place_graphic(s, place.at, place.angle);
        g.copper = build_graphic_copper(s);
        g.layer = layer;
        g.footprint = footprint;
        if (footprint < 0) g.net = net_of(n);
        g.uuid = uuid_of(n);
        g.line = n.line;
        const bool non_copper = static_cast<std::size_t>(layer) >= b_.copper_layers.size();
        const bool mask_only = non_copper &&
                               b_.other_layers[static_cast<std::size_t>(layer) - b_.copper_layers.size()].first.ends_with(".Mask");
        const auto m_sides = mask_layers(n.find("layers"));
        g.mask = mask_only || m_sides[0] || m_sides[1];
        g.mask_margin = mask_margin(n).value_or(b_.mask_margin);
        if (!s.filled) g.mask_margin = std::max(g.mask_margin, -half_of(s.width));
        auto& drawings = !non_copper ? b_.graphics : mask_only ? b_.mask_graphics : b_.surface;
        drawings.push_back(std::move(g));
    }

    // Copper that no check reads: it is counted and noted, and the board is not proven clean.
    void unread(std::string_view what, int line) {
        ++b_.unread_copper;
        ++b_.items_not_checked;
        notes_.add(std::string(what) + " on copper layers not checked yet", line);
    }

    // Does a (layer "F.Cu") or (layers "F.Cu" "F.Mask") node name a copper layer? KiCad writes
    // the second form for copper with a solder mask opening.
    bool names_copper(const SNode& n) const {
        if (n.head() != "layer" && n.head() != "layers") return false;
        for (std::size_t i = 1; i < n.size(); ++i) {
            if (n.items[i].is_list) continue;
            const std::string& name = n.items[i].atom;
            if (b_.copper_index(name) >= 0 || name == "*.Cu" || name == "F&B.Cu") return true;
        }
        return false;
    }

    // Is the item itself on a copper layer? `without`: the answer for an item that names no
    // layer. KiCad 10.0.9 puts graphics and board text without a layer on F.Cu.
    bool own_layer_is_copper(const SNode& n, bool without) const {
        bool named = false;
        for (const auto& c : n.items) {
            if (!c.is_list) continue;
            if (names_copper(c)) return true;
            named = named || c.head() == "layer" || c.head() == "layers";
        }
        return !named && without;
    }

    // parsePCB_TEXT_effects and parseEDA_TEXT update visibility in file order.
    // Legacy fields start hidden. A later (hide no) makes the field visible.
    bool hidden(const SNode& n) const {
        bool hide = n.head() == "property" && version_ && version_ < 20230620;
        auto apply = [&](const SNode& c) {
            if (!c.is_list && !c.quoted && c.atom == "hide") hide = true;
            if (c.is_list && c.head() == "hide") hide = flag(&c);
        };
        for (const auto& c : n.items) {
            if (c.is_list && c.head() == "effects") {
                for (const auto& effect : c.items) apply(effect);
            } else {
                apply(c);
            }
        }
        return hide;
    }

    // A kind that is not in the lists of item_kinds.cpp. It can be copper or not: the board is
    // not proven clean.
    void unknown_kind(const SNode& n, std::string_view where) {
        ++b_.items_not_checked;
        notes_.add("unknown item kind '" + n.head() + "'" + std::string(where) + " not checked", n.line);
    }

    // Copper geometry that the checker cannot evaluate.
    static bool unchecked_kind(std::string_view kind) {
        return kind == "barcode" || kind == "table" || kind == "dimension" || kind == "target";
    }

    // Is the item, or a part of it (a table's cell, a dimension's text), on a copper layer?
    bool on_copper(const SNode& n) const {
        for (const auto& c : n.items) {
            if (c.is_list && (names_copper(c) || on_copper(c))) return true;
        }
        return false;
    }

    // An item of an unchecked_kind. `hide` does not matter: in a barcode it hides only the text
    // below the symbol. KiCad puts a table without a layer on F.Cu, and the others not.
    void read_unchecked(const SNode& n, std::string_view owner) {
        if (on_copper(n) || (n.head() == "table" && !n.find("layer"))) {
            unread(std::string(owner) + n.head() + "s", n.line);
        } else if (const auto* l = n.find("layer"); sides(l, ".SilkS") || sides(l, ".Mask")) {
            ++b_.items_not_checked;
            if (sides(l, ".Mask")) notes_.add(std::string(owner) + n.head() + " on solder mask not checked", n.line);
            else notes_.add(std::string(owner) + n.head() + ": silkscreen clearance not fully checked", n.line);
        }
    }

    // A dimension is a PCB_TEXT even if the file gives no text style.
    void read_dimension(const SNode& n, int fp, const Placement& place) {
        const auto* text = n.find("gr_text");
        read_text(text ? *text : n, fp, place, &n);
    }

    // parseEDA_TEXT stores height first. GetEffectiveTextPenWidth uses width
    // for the automatic pen, then limits every pen to a quarter of the short side.
    void read_text(const SNode& n, int fp, const Placement& place, const SNode* parent = nullptr, bool back = false) {
        const bool field = n.head() == "property";
        const std::string_view key = field && n.size() > 1 ? std::string_view(n.items[1].atom) : std::string_view{};
        if (key == "ki_fp_filters" || key == "Footprint") return;
        const bool user_field = field && key != "Reference" && key != "Value" && key != "Datasheet" && key != "Description";
        Text t;
        t.hidden = n.head() != "gr_text" && hidden(n);
        // DRC_TEST_PROVIDER_DISALLOW visits hidden copper text items.
        // DRC_TEST_PROVIDER_SOLDER_MASK visits hidden mask text items.
        // Copper pair, size and mirroring tests skip hidden items.
        if (t.hidden && (parent || (!own_layer_is_copper(n, n.head().ends_with("_box")) &&
                                    !sides(n.find("layer"), ".Mask")))) return;
        t.footprint = fp;
        t.line = n.line;
        t.uuid = uuid_of(n);
        const SNode* layer = n.find("layer");
        const SNode* at = n.find("at");
        if (parent && parent->head() == "dimension") {
            t.kind = Text::Dimension;
            if (const auto* type = parent->find("type"); type && type->atom_at(1) == "leader") t.kind = Text::Leader;
            if (t.uuid.empty()) t.uuid = uuid_of(*parent);
            if (const auto* pts = parent->find("pts")) at = pts->find("xy");
        } else if (parent) {
            t.kind = Text::Cell;
            layer = parent->find("layer");
        } else if (n.head().ends_with("_box")) {
            t.kind = Text::Box;
        }
        if (!layer && parent) layer = parent->find("layer");
        std::string name = parent && parent->head() == "dimension" ? "Dwgs.User" : "F.Cu";
        if (n.head() == "fp_text") name = back ? "B.SilkS" : "F.SilkS";
        if (field) {
            if (key == "Reference") name = "F.SilkS";
            else name = user_field && back ? "B.Fab" : "F.Fab";
        }
        if (layer && layer->size() > 1 && !layer->items[1].is_list) name = layer->items[1].atom;
        t.layer = b_.copper_index(name);
        if (t.layer < 0) t.layer = other_layer(name);
        if (!at) at = n.find("start");
        if (!at)
            if (const auto* pts = n.find("pts")) at = pts->find("xy");
        t.at = place(at ? point(*at) : Vec{});
        t.knockout = flag(n.find("knockout")) || (layer && layer->size() > 2 && layer->items[2].atom == "knockout");
        double width = 1270000;
        t.height = width;
        if (const auto* effects = n.find("effects")) {
            width = t.height = 1524000;
            if (const auto* justify = effects->find("justify"))
                for (const auto& word : justify->items)
                    if (word.atom == "mirror") t.mirrored = true;
            if (const auto* font = effects->find("font")) {
                if (const auto* size = font->find("size")) {
                    t.height = std::clamp(size_of(*size), 1000.0, 250000000.0);
                    width = coord(*size, 2);
                    if (width < 0) throw ParseError("negative text width", size->line);
                    width = std::clamp(width, 1000.0, 250000000.0);
                }
                if (const auto* pen = font->find("thickness")) t.thickness = size_of(*pen);
                if (const auto* face = font->find("face")) t.outline = !face->atom_at(1).empty() && !face->atom_at(1).starts_with("KiCad Font");
                t.bold = flag(font->find("bold"));
                t.italic = flag(font->find("italic"));
                for (const auto& word : font->items) {
                    if (word.atom == "bold") t.bold = true;
                    if (word.atom == "italic") t.italic = true;
                }
            }
        } else if (user_field) {
            // parseFOOTPRINT calls StyleFromSettings only for a new field without
            // effects. At load time KiCad still has the initial board settings.
            const bool copper = static_cast<std::size_t>(t.layer) < b_.copper_layers.size();
            const bool silk = name == "F.SilkS" || name == "B.SilkS";
            width = t.height = copper ? 1500000 : 1000000;
            t.thickness = copper ? 300000 : silk ? 100000 : 150000;
            t.mirrored = name.starts_with("B.");
        }
        t.width = width;
        t.pen = t.thickness;
        if (t.thickness <= 1) t.thickness = std::round(width / (t.bold ? 5 : 8));
        t.thickness = std::min(t.thickness, std::round(std::min(t.height, width) / 4));
        if (!parent && !t.hidden && n.find("layers") && own_layer_is_copper(n, false)) {
            unread("text with a layer list", n.line);
        } else if (!parent && (name == "F.SilkS" || name == "B.SilkS") && !t.hidden) {
            const auto reason = read_strokes(n, t, place, true);
            if (!reason.empty()) {
                ++b_.items_not_checked;
                notes_.add(std::string(reason) + " on " + name + ": silkscreen clearance not fully checked", n.line);
            }
        } else if (!parent && (name == "F.Mask" || name == "B.Mask")) {
            if (t.kind == Text::Box) {
                const auto* start = n.find("start");
                const auto* end = n.find("end");
                if (start && end && std::fmod(place.angle, 90) == 0) {
                    Vec a = place(point(*start)), b = place(point(*end));
                    if (a.x > b.x) std::swap(a.x, b.x);
                    if (a.y > b.y) std::swap(a.y, b.y);
                    t.mask_box = {a, {b.x, a.y}, b, {a.x, b.y}};
                    t.mask_box_border = -1;
                    if (flag(n.find("border"))) {
                        double bw = t.thickness;
                        if (const auto* stroke = n.find("stroke"))
                            if (const auto* w = stroke->find("width")) bw = coord(*w, 1);
                        t.mask_box_border = std::max(0.0, bw);
                    }
                }
            }
            const auto reason = read_strokes(n, t, place, false);
            if (!reason.empty() && (!t.hidden || t.kind == Text::Box || b_.mask_min_width > 0)) {
                ++b_.items_not_checked;
                notes_.add(std::string(reason) + " on " + name + ": silkscreen clearance not fully checked", n.line);
            }
        } else if (!parent && !t.hidden) {
            if (static_cast<std::size_t>(t.layer) < b_.copper_layers.size() && !n.find("layers")) {
                const auto reason = read_strokes(n, t, place);
                if (!reason.empty()) unread(reason, n.line);
                else if (!t.strokes.empty()) ++b_.copper_texts;
            } else if (surface_layer_bit(name) & (surface_bit::kExtraTargets | surface_bit::kMargin | surface_bit::kEdgeCuts)) {
                const auto reason = read_strokes(n, t, place, false);
                if (!reason.empty()) t.unsupported_silk_target = true;
            }
        }
        b_.texts.push_back(std::move(t));
    }

    std::string_view read_strokes(const SNode& n, Text& t, const Placement& place, bool silk = false) const {
        TextLayout style;
        const bool box = t.kind == Text::Box;
        if (const auto* effects = n.find("effects")) {
            if (const auto* justify = effects->find("justify")) {
                for (const auto& word : justify->items) {
                    if (word.atom == "left") style.horizontal = -1;
                    if (word.atom == "right") style.horizontal = 1;
                    if (word.atom == "top") style.vertical = -1;
                    if (word.atom == "bottom") style.vertical = 1;
                }
            }
            if (const auto* font = effects->find("font"))
                if (const auto* spacing = font->find("line_spacing")) style.spacing = spacing->number_at(1);
        } else if (box) {
            style.horizontal = -1;
        }
        if (box) {
            const auto* end = n.find("end");
            if (!end || !n.find("start") || std::fmod(place.angle, 90) != 0) return "rotated or incomplete text box";
            style.end = place(point(*end));
            if (const auto* angle = n.find("angle")) style.angle = angle->number_at(1);
            style.angle += place.angle;
            if (const auto* stroke = n.find("stroke"))
                if (const auto* w = stroke->find("width")) style.border = coord(*w, 1);
            style.margins.fill(std::round(style.border / 2) + std::round(t.height * 0.75));
            if (const auto* margins = n.find("margins"))
                for (std::size_t i = 0; i < 4; ++i) style.margins[i] = coord(*margins, i + 1);
        } else if (const auto* at = n.find("at"); at && at->size() > 3) {
            // KiCad stores an absolute text angle even on a rotated footprint.
            bool unlocked = flag(n.find("unlocked"));
            for (std::size_t i = 3; i < at->size(); ++i) {
                if (at->items[i].atom == "unlocked") unlocked = true;
                else style.angle = at->number_at(i);
            }
            if (t.footprint >= 0 && !unlocked) {
                style.angle = std::fmod(style.angle, 180.0);
                if (style.angle > 90) style.angle -= 180;
                if (style.angle <= -90) style.angle += 180;
            }
        }
        std::size_t index = n.head() == "fp_text" || n.head() == "property" ? 2 : 1;
        if (index < n.size() && !n.items[index].quoted && n.items[index].atom == "locked") ++index;
        if (index >= n.size() || n.items[index].is_list) return "text without a string";
        const auto& value = n.items[index].atom;
        if (version_ < 20210606 && value.find('~') != value.npos) return "legacy overbar text";
        if (silk && t.knockout && !box && std::fmod(style.angle, 90) == 0) {
            // The outer frame is supported. Subtraction of the glyphs
            // from its interior still needs a polygon operation.
            t.knockout = false;
            const auto reason = stroke_text(t, value, style);
            t.knockout = true;
            if (!reason.empty()) return reason;
            return "knockout text interior";
        }
        return stroke_text(t, value, style);
    }

    // An outline graphic (gr_* or fp_* on Edge.Cuts), placed.
    void add_outline(const SNode& n, const Placement& place) {
        const std::string h = n.head().substr(3);  // gr_ or fp_
        int item = next_edge_item_;
        if (h == "line") {
            add_edge(n, item, place(point(req(n, "start"))), place(point(req(n, "end"))));
        } else if (h == "arc") {
            if (!n.find("mid")) {
                b_.incomplete_geometry = true;
                notes_.add("outline arc in the pre-KiCad-6 format (no mid point) skipped: checks against the board outline are not complete", n.line);
                return;
            }
            // As KiCad places it: the centre is found in the footprint's own frame, then turned.
            const Vec s = point(req(n, "start")), m = point(req(n, "mid")), e = point(req(n, "end"));
            check_arc_ends(n, s, m, e);
            const DrawnArc d = drawn_arc(s, m, e);
            const ArcPoints q = shape_arc_points({place(d.centre), place(d.start), place(d.end)});
            Arc a;
            bool large = false;
            if (make_arc(s, m, e, a) && make_kicad_arc(q.start, q.mid, q.end, a, &large)) add_edge(n, item, place(s), place(e), &a);
            else add_edge(n, item, place(s), place(e));
            if (large) note_large_arc(n);
        } else if (h == "circle") {
            Vec c = place(point(req(n, "center")));
            Arc a = full_circle(c, length(place(point(req(n, "end"))) - c));
            add_edge(n, item, a.s, a.e, &a);
            if (kicad_large_circle(a.r)) note_large_arc(n);
        } else if (h == "rect") {
            Vec a = point(req(n, "start")), b = point(req(n, "end"));
            Vec pts[] = {place(a), place({b.x, a.y}), place(b), place({a.x, b.y}), place(a)};
            for (int i = 0; i < 4; ++i) add_edge(n, item, pts[i], pts[i + 1]);
        } else if (h == "poly") {  // straight runs between points, arcs where given; closed
            Vec first{}, last{};
            bool any = false;
            int pieces = 0;
            for (const auto& p : req(n, "pts").items) {
                if (!p.is_list) continue;
                if (p.head() == "xy") {
                    Vec v = place(point(p));
                    if (any) {
                        add_edge(n, item, last, v);
                        ++pieces;
                    } else {
                        first = v;
                    }
                    last = v;
                    any = true;
                } else if (p.head() == "arc") {
                    Vec s = place(point(req(p, "start"))), m = place(point(req(p, "mid"))), e = place(point(req(p, "end")));
                    if (!any) first = s;
                    else if (last.x != s.x || last.y != s.y) add_edge(n, item, last, s);
                    add_edge_arc(n, item, s, m, e);
                    ++pieces;
                    last = e;
                    any = true;
                }
            }
            if (pieces > 0 && (last.x != first.x || last.y != first.y)) add_edge(n, item, last, first);
        } else {
            // Without this piece, no check against the outline can show that the board is clean.
            b_.incomplete_geometry = true;
            notes_.add("outline graphic '" + n.head() + "' skipped: checks against the board outline are not complete", n.line);
            return;
        }
        ++next_edge_item_;
        ++b_.edge_items;
    }

    // ---- footprints ----

    // Width of a graphic: (width w) or (stroke (width w) ...).
    static double stroke_width(const SNode& n, bool allow_none = false) {
        if (const SNode* w = n.find("width")) return size_of(*w);
        if (const SNode* st = n.find("stroke"))
            if (const SNode* w = st->find("width")) return allow_none && coord(*w, 1) == -1 ? 0 : size_of(*w);
        return 0;
    }

    // KiCad's fill flag, with its legacy defaults for graphics that don't give one.
    static bool fill_of(const SNode& n, std::string_view shape, double width, bool edge_cuts) {
        if (const SNode* f = n.find("fill")) {
            for (std::size_t i = 1; i < f->size(); ++i) {
                const SNode& a = f->items[i];
                const std::string& v = a.is_list ? a.head() : a.atom;
                if (v == "yes" || v == "solid" || v == "hatch" || v == "reverse_hatch" || v == "cross_hatch") return true;
                if (v == "no" || v == "none") return false;
            }
            return false;
        }
        if (width == 0 && (shape == "rect" || shape == "circle")) return true;
        return shape == "poly" && !edge_cuts;
    }

    // A graphic in board coordinates (courtyards).
    FpGraphic fp_graphic(const SNode& n, const Placement& place) {
        FpGraphic g;
        g.kind = n.head();
        g.uuid = uuid_of(n);
        g.line = n.line;
        g.width = stroke_width(n);
        const std::string h = n.head().substr(3);
        g.filled = fill_of(n, h, g.width, false);
        if (h == "line") {
            g.a = place(point(req(n, "start")));
            g.b = place(point(req(n, "end")));
        } else if (h == "arc") {
            if (!n.find("mid")) {
                notes_.add("footprint arc in the pre-KiCad-6 format (no mid point) skipped", n.line);
                g.kind.clear();
                return g;
            }
            g.a = place(point(req(n, "start")));
            g.b = place(point(req(n, "end")));
            g.curved = make_arc(g.a, place(point(req(n, "mid"))), g.b, g.geom);
        } else if (h == "circle") {
            Vec c = place(point(req(n, "center")));
            g.geom = full_circle(c, length(place(point(req(n, "end"))) - c));
            g.curved = true;
            g.a = g.geom.s;
            g.b = g.geom.e;
        } else if (h == "rect") {
            Vec a = point(req(n, "start")), b = point(req(n, "end"));
            g.pts = {place(a), place({b.x, a.y}), place(b), place({a.x, b.y})};
        } else if (h == "poly") {
            for (const auto& p : req(n, "pts").items) {
                if (!p.is_list) continue;
                if (p.head() == "xy") {
                    g.pts.push_back(place(point(p)));
                } else if (p.head() == "arc") {
                    Vec st = place(point(req(p, "start"))), m = place(point(req(p, "mid"))), e = place(point(req(p, "end")));
                    append_arc_points(g.pts, st, m, e);
                    notes_.add("arc in a footprint polygon read as short chords", p.line);
                }
            }
        } else {
            notes_.add("footprint graphic '" + n.head() + "' skipped", n.line);
            g.kind.clear();
        }
        return g;
    }

    // Points along the arc start-mid-end, at most 10 nm from it (chords inside), end included.
    static void append_arc_points(std::vector<Vec>& out, Vec s, Vec m, Vec e) {
        Arc a;
        if (!make_arc(s, m, e, a)) {
            out.push_back(s);
            out.push_back(e);
            return;
        }
        double step = 2 * std::acos(std::max(-1.0, 1 - 10.0 / std::max(a.r, 10.0)));
        int n = std::clamp(static_cast<int>(std::ceil(a.sweep / std::max(step, 1e-6))), 1, 4096);
        // make_arc stores the arc counter-clockwise, from `e` when the input runs clockwise:
        // sample it in the input's direction, from s to e.
        const bool backwards = a.s.x != s.x || a.s.y != s.y;
        out.push_back(s);
        for (int i = 1; i < n; ++i) {
            double t = a.a0 + a.sweep * (backwards ? n - i : i) / n;
            out.push_back({a.c.x + a.r * std::cos(t), a.c.y + a.r * std::sin(t)});
        }
        out.push_back(e);
    }

    // The copper layers a (layers ...) list names, as a bit mask over Board::copper_layers.
    std::uint64_t layer_mask(const SNode* layers) const {
        std::uint64_t m = 0;
        if (!layers) return m;
        const std::size_t n = std::min<std::size_t>(b_.copper_layers.size(), 64);
        for (std::size_t i = 1; i < layers->size(); ++i) {
            if (layers->items[i].is_list) continue;
            const std::string& name = layers->items[i].atom;
            if (name == "*.Cu") {
                for (std::size_t l = 0; l < n; ++l) m |= std::uint64_t{1} << l;
            } else if (name == "*In.Cu") {
                for (std::size_t l = 1; l + 1 < n; ++l) m |= std::uint64_t{1} << l;
            } else if (name == "F&B.Cu") {
                m |= 1u;
                if (n > 1) m |= std::uint64_t{1} << (n - 1);
            } else {
                int l = b_.copper_index(name);
                if (l >= 0 && l < 64) m |= std::uint64_t{1} << l;
            }
        }
        return m;
    }

    static PadShapeKind shape_kind(const std::string& s, int line) {
        if (s == "circle") return PadShapeKind::Circle;
        if (s == "rect") return PadShapeKind::Rect;
        if (s == "oval") return PadShapeKind::Oval;
        if (s == "trapezoid") return PadShapeKind::Trapezoid;
        if (s == "roundrect") return PadShapeKind::RoundRect;
        if (s == "custom") return PadShapeKind::Custom;
        throw ParseError("unknown pad shape '" + s + "'", line);
    }

    // KiCad's ZONE_CONNECTION (0 none .. 3 full, 4 PTH thermal); anything else reads as unset.
    static int zone_connection(const SNode& n) {
        double v = n.number_at(1);
        return v >= 0 && v <= 4 && v == std::floor(v) ? static_cast<int>(v) : -1;
    }

    static double ratio_of(const SNode& n) {
        double v = n.number_at(1);
        return std::clamp(v, 0.0, 0.5);
    }

    void read_primitives(const SNode& prims, PadGeom& g) {
        g.primitives.clear();
        for (const auto& c : prims.items) {
            if (!c.is_list) continue;
            const std::string& h = c.head();
            if (h == "gr_bbox" || h == "gr_vector") continue;  // proxies: not copper
            PadPrimitive p;
            p.width = stroke_width(c);
            const std::string shape = h.size() > 3 ? h.substr(3) : h;
            p.filled = fill_of(c, shape, p.width, false);
            if (h == "gr_line") {
                p.kind = PadPrimitive::Kind::Line;
                p.a = point(req(c, "start"));
                p.b = point(req(c, "end"));
            } else if (h == "gr_arc") {
                if (!c.find("mid")) {
                    notes_.add("custom pad arc in the pre-KiCad-6 format skipped", c.line);
                    continue;
                }
                p.kind = PadPrimitive::Kind::Arc;
                p.a = point(req(c, "start"));
                p.mid = point(req(c, "mid"));
                p.b = point(req(c, "end"));
                check_arc_ends(c, p.a, p.mid, p.b);
            } else if (h == "gr_circle") {
                p.kind = PadPrimitive::Kind::Circle;
                p.a = point(req(c, "center"));
                p.b = point(req(c, "end"));
            } else if (h == "gr_rect") {
                p.kind = PadPrimitive::Kind::Rect;
                p.a = point(req(c, "start"));
                p.b = point(req(c, "end"));
                if (const SNode* r = c.find("radius"); r && r->size() > 1 && size_of(*r) > 0)
                    notes_.add("custom pad rectangle with rounded corners read with square corners", c.line);
            } else if (h == "gr_poly" || h == "gr_curve") {
                p.kind = PadPrimitive::Kind::Poly;
                for (const auto& q : req(c, "pts").items) {
                    if (!q.is_list) continue;
                    if (q.head() == "xy") {
                        p.pts.push_back(point(q));
                    } else if (q.head() == "arc") {
                        append_arc_points(p.pts, point(req(q, "start")), point(req(q, "mid")), point(req(q, "end")));
                        notes_.add("arc in a custom pad polygon read as short chords", q.line);
                    }
                }
                if (h == "gr_curve") {
                    // A Bezier: KiCad's DRC uses it as a chain of segments; read as its control polygon's chords.
                    p.filled = false;
                    notes_.add("custom pad Bezier curve read as its control points", c.line);
                    PadPrimitive chain = p;
                    for (std::size_t i = 0; i + 1 < chain.pts.size(); ++i) {
                        PadPrimitive l;
                        l.kind = PadPrimitive::Kind::Line;
                        l.a = chain.pts[i];
                        l.b = chain.pts[i + 1];
                        l.width = chain.width;
                        g.primitives.push_back(l);
                    }
                    continue;
                }
            } else {
                notes_.add("custom pad primitive '" + h + "' skipped", c.line);
                continue;
            }
            // KiCad: only filled shapes may have no width.
            if (p.width <= 0 && !p.filled) p.width = to_nm(0.1);
            g.primitives.push_back(std::move(p));
        }
    }

    void read_pad_options(const SNode& o, PadGeom& g, Pad* pad) {
        if (const SNode* a = o.find("anchor"); a && a->size() > 1)
            g.anchor = a->atom_at(1) == "rect" ? PadShapeKind::Rect : PadShapeKind::Circle;
        if (pad)
            if (const SNode* c = o.find("clearance"); c && c->size() > 1) pad->convex_hull_clearance = c->atom_at(1) == "convexhull";
    }

    static unsigned chamfer_flags(const SNode& c) {
        unsigned f = 0;
        for (std::size_t i = 1; i < c.size(); ++i) {
            if (c.items[i].is_list) continue;
            const std::string& v = c.items[i].atom;
            if (v == "top_left") f |= 1u;
            else if (v == "top_right") f |= 2u;
            else if (v == "bottom_left") f |= 4u;
            else if (v == "bottom_right") f |= 8u;
        }
        return f;
    }

    // Shape fields shared by a pad and its padstack layers.
    void read_shape_field(const SNode& c, PadGeom& g, Pad* pad) {
        const std::string& h = c.head();
        if (h == "size") g.size = {size_of(c), c.size() > 2 ? coord(c, 2) : size_of(c)};
        else if (h == "rect_delta") g.delta = point(c);
        else if (h == "roundrect_rratio") g.rratio = ratio_of(c);
        else if (h == "chamfer_ratio") {
            g.chamfer_ratio = ratio_of(c);
            if (g.chamfer_ratio > 0) g.shape = PadShapeKind::ChamferedRect;
        } else if (h == "chamfer") {
            g.chamfers = chamfer_flags(c);
            if (g.chamfers) g.shape = PadShapeKind::ChamferedRect;
        } else if (h == "options") read_pad_options(c, g, pad);
        else if (h == "primitives") read_primitives(c, g);
    }

    void read_pad(const SNode& n, Footprint& fp, const Placement& place, int fp_index, bool usable) {
        Pad pad;
        pad.footprint = fp_index;
        pad.number = n.size() > 1 && !n.items[1].is_list ? n.items[1].atom : std::string();
        const std::string& attr = n.atom_at(2);
        if (attr == "thru_hole") pad.attr = PadAttr::PTH;
        else if (attr == "smd") pad.attr = PadAttr::SMD;
        else if (attr == "connect") pad.attr = PadAttr::Connector;
        else if (attr == "np_thru_hole") pad.attr = PadAttr::NPTH;
        else if (attr == "non_component") {
            pad.attr = PadAttr::SMD;
            notes_.add("non-component pad read as an SMD pad", n.line);
        } else {
            throw ParseError("unknown pad type '" + attr + "'", n.line);
        }
        PadGeom g;
        g.shape = shape_kind(n.atom_at(3), n.line);
        if (const SNode* at = n.find("at")) {  // KiCad: no (at) puts the pad on the footprint's anchor
            pad.at = place(point(*at));
            pad.angle = at->size() > 3 && !at->items[3].is_list ? at->number_at(3) : 0.0;
        } else {
            pad.at = place({});
        }
        if (pad.attr == PadAttr::PTH) pad.drill = {1, 1};  // KiCad: a through-hole pad without a drill has a 1 nm one
        for (const auto& c : n.items) {
            if (!c.is_list) continue;
            const std::string& h = c.head();
            if (h == "drill") {
                Vec d{};
                bool have_w = false;
                for (std::size_t i = 1; i < c.size(); ++i) {
                    const SNode& a = c.items[i];
                    if (a.is_list) {
                        if (a.head() == "offset") g.offset = point(a);
                        continue;
                    }
                    if (a.atom == "oval") {
                        pad.oblong = true;
                    } else if (!have_w) {
                        d.x = d.y = size_of_atom(c, i);
                        have_w = true;
                    } else {
                        d.y = size_of_atom(c, i);
                    }
                }
                pad.drill = (pad.attr == PadAttr::SMD || pad.attr == PadAttr::Connector) ? Vec{} : d;
            } else if (h == "layers") {
                pad.layers = layer_mask(&c);
                pad.mask = mask_layers(&c);
                pad.silk = sides(&c, ".SilkS");
                pad.tech_layers = surface_layer_mask(&c) & surface_bit::kExtraTargets;
            } else if (h == "net") {
                pad.net = net_of(n);
            } else if (h == "clearance") {
                double v = size_of(c);
                if (!(version_ <= 20240201 && v == 0)) pad.clearance = v;  // pre-9.0: 0 meant inherit
            } else if (h == "zone_connect") {
                pad.zone_connect = zone_connection(c);
            } else if (h == "remove_unused_layers") {
                if (flag(&c)) pad.unused = flag(n.find("keep_end_layers")) ? UnusedLayers::RemoveExceptStartEnd : UnusedLayers::RemoveAll;
            } else if (h == "zone_layer_connections") {
                for (std::size_t i = 1; i < c.size(); ++i) {
                    if (c.items[i].is_list) continue;
                    int l = b_.copper_index(c.items[i].atom);
                    if (l >= 0 && l < 64) pad.zone_layers |= std::uint64_t{1} << l;
                }
            } else if (h == "property") {
                static const char* const kFab[] = {"pad_prop_bga", "pad_prop_fiducial_glob", "pad_prop_fiducial_loc",
                                                   "pad_prop_testpoint", "pad_prop_heatsink", "pad_prop_castellated",
                                                   "pad_prop_mechanical", "pad_prop_pressfit"};
                for (std::size_t i = 1; i < c.size(); ++i) {
                    if (c.items[i].is_list) continue;
                    for (int k = 0; k < 8; ++k)
                        if (c.items[i].atom == kFab[k]) pad.fab_property = k + 1;
                    if (c.items[i].atom == "pad_prop_castellated") pad.castellated = true;
                }
            } else if (h == "pintype") {
                pad.free = c.size() > 1 && !c.items[1].is_list && c.items[1].atom == "free";
            } else if (h == "backdrill" || h == "tertiary_drill" || h == "front_post_machining" || h == "back_post_machining") {
                notes_.add("pad " + h + " ignored", c.line);
            } else {
                read_shape_field(c, g, &pad);
            }
        }
        if (pad.attr == PadAttr::NPTH) pad.number.clear();  // KiCad: a mechanical hole has no number
        pad.mask_margin = mask_margin(n, true).value_or(fp.mask_margin.value_or(b_.mask_margin));
        pad.uuid = uuid_of(n);
        pad.line = n.line;
        if (!usable) return;

        // Copper: the main shape on every layer, or a padstack's per-layer shapes.
        std::vector<PadGeom> geoms{g};
        if (const SNode* ps = n.find("padstack")) read_padstack(*ps, g, geoms, pad);
        for (const auto& pg : geoms) {
            pad.copper.push_back(build_pad_copper(pg, pad.at, pad.angle));
            if (pad.copper.back().large_arc) note_large_arc(n);
        }
        if (pad.has_hole()) pad.hole = build_pad_hole(pad.drill, pad.oblong, pad.at, pad.angle);
        if (pad.layers == 0 && pad.attr != PadAttr::NPTH)
            notes_.add("pad on no copper layer of this board", n.line);
        ++fp.pad_count;
        b_.pads.push_back(std::move(pad));
    }

    double size_of_atom(const SNode& n, std::size_t i) {
        double v = coord(n, i);
        if (v < 0) throw ParseError("'" + n.head() + "' must not be negative", n.items[i].line);
        return v;
    }

    // (padstack (mode front_inner_back|custom) (layer "Inner"|name ...)...): per-layer shapes,
    // each starting from the pad's own shape with no offset and no trapezoid delta, as KiCad
    // reads them. Layers the padstack doesn't name use the pad's own shape.
    void read_padstack(const SNode& ps, const PadGeom& base, std::vector<PadGeom>& geoms, Pad& pad) {
        const SNode* mode = ps.find("mode");
        const bool fib = mode && mode->size() > 1 && mode->atom_at(1) == "front_inner_back";
        const int n = static_cast<int>(b_.copper_layers.size());
        std::vector<int> entry(static_cast<std::size_t>(n), 0);  // geoms index per copper layer
        int inner = -1, back = -1;
        for (const SNode* l : ps.find_all("layer")) {
            if (l->size() < 2) continue;
            const std::string& name = l->atom_at(1);
            PadGeom g = base;
            g.offset = {};
            g.delta = {};
            for (const auto& c : l->items) {
                if (!c.is_list) continue;
                if (c.head() == "shape" && c.size() > 1) {
                    g.shape = shape_kind(c.atom_at(1), c.line);
                } else if (c.head() == "offset") {
                    g.offset = point(c);
                } else {
                    read_shape_field(c, g, nullptr);
                }
            }
            if (name == "F.Cu") {  // the pad's own shape is the front layer's
                geoms[0] = g;
                continue;
            }
            geoms.push_back(std::move(g));
            const int idx = static_cast<int>(geoms.size()) - 1;
            if (name == "Inner") {
                inner = idx;
            } else if (name == "B.Cu") {
                back = idx;
            } else if (!fib) {
                int cl = b_.copper_index(name);
                if (cl >= 0) entry[static_cast<std::size_t>(cl)] = idx;
            }
        }
        if (geoms.size() > 255) throw ParseError("padstack with too many layers", ps.line);
        for (int l = 1; l < n; ++l) {
            int& e = entry[static_cast<std::size_t>(l)];
            if (l == n - 1 && back >= 0) e = back;
            else if (fib && l < n - 1 && inner >= 0) e = inner;
            else if (fib && l == n - 1 && inner >= 0) e = inner;
        }
        pad.layer_shape.assign(entry.begin(), entry.end());
    }

    // ---- zones ----

    // The points of a (pts (xy x y) ...) list in the raw text, quickly: fills are most of the
    // coordinates in a large board.
    void raw_points(std::string_view raw, int line, std::vector<Vec>& out) {
        std::size_t at = raw.find("(pts");
        if (at == std::string_view::npos) return;
        for (;;) {
            at = raw.find("(xy", at);
            if (at == std::string_view::npos) break;
            at += 3;
            double v[2];
            for (double& d : v) {
                while (at < raw.size() && (raw[at] == ' ' || raw[at] == '\t' || raw[at] == '\n' || raw[at] == '\r')) ++at;
                std::size_t end = at;
                while (end < raw.size() && raw[end] != ' ' && raw[end] != ')' && raw[end] != '\t' && raw[end] != '\n' && raw[end] != '\r') ++end;
                if (!parse_number(raw.substr(at, end - at), d) || std::abs(d) > kMaxMm)
                    throw ParseError("filled_polygon: bad coordinate", line);
                at = end;
            }
            out.push_back({to_nm(v[0]), to_nm(v[1])});
        }
    }

    // The layer of a filled_polygon in the raw text, or -1 when it is not a copper layer of the
    // board. nullopt: the text needs a full parse (an escape in the name, which KiCad decodes
    // before it looks the layer up, or no plain layer field).
    std::optional<int> raw_layer(std::string_view raw) const {
        std::size_t at = raw.find("(layer");
        if (at == std::string_view::npos) return std::nullopt;
        std::size_t q = raw.find('"', at);
        std::size_t close = raw.find(')', at);
        if (q == std::string_view::npos || q > close) {  // unquoted
            std::size_t b = at + 6;
            while (b < raw.size() && raw[b] == ' ') ++b;
            return b_.copper_index(raw.substr(b, close - b));
        }
        std::size_t e = raw.find('"', q + 1);
        if (e == std::string_view::npos) return std::nullopt;
        const std::string_view name = raw.substr(q + 1, e - q - 1);
        if (name.find('\\') != std::string_view::npos) return std::nullopt;
        return b_.copper_index(name);
    }

    void read_zone(const SNode& n, int footprint, const Placement& place) {
        Zone z;
        z.footprint = footprint;
        z.line = n.line;
        z.uuid = uuid_of(n);
        z.net = net_of(n);
        if (z.net == 0)
            if (const SNode* nn = n.find("net_name"); nn && nn->size() > 1 && !nn->items[1].is_list && !nn->items[1].atom.empty())
                z.net = b_.net_id(nn->items[1].atom);
        if (const SNode* l = n.find("layer")) {
            z.layers = layer_mask(l);
            z.surface_layers |= surface_layer_mask(l);
        }
        if (const SNode* l = n.find("layers")) {
            z.layers |= layer_mask(l);
            z.surface_layers |= surface_layer_mask(l);
        }
        if (const SNode* nm = n.find("name"); nm && nm->size() > 1 && !nm->items[1].is_list) z.name = nm->items[1].atom;
        if (const SNode* pr = n.find("priority"); pr && pr->size() > 1) z.priority = static_cast<int>(std::clamp(pr->number_at(1), -1e9, 1e9));
        if (const SNode* cp = n.find("connect_pads"))
            if (const SNode* cl = cp->find("clearance")) z.clearance = size_of(*cl);
        if (const SNode* k = n.find("keepout")) {
            z.rule_area = true;
            auto barred = [&](std::string_view what) {
                const SNode* c = k->find(what);
                return c && c->size() > 1 && !c->items[1].is_list && c->items[1].atom == "not_allowed";
            };
            z.no_tracks = barred("tracks");
            z.no_vias = barred("vias");
            z.no_pads = barred("pads");
            z.no_pours = barred("copperpour");
            z.no_footprints = barred("footprints");
        }
        const auto* surface = n.find("layers") ? n.find("layers") : n.find("layer");
        if (!z.rule_area && (sides(surface, ".SilkS") || sides(surface, ".Mask"))) {
            ++b_.items_not_checked;
            notes_.add("zone on silk or mask: silkscreen clearance not fully checked", n.line);
        }
        if (!z.rule_area)
            b_.unsupported_target_zones |= z.surface_layers & (surface_bit::kExtraTargets | surface_bit::kMargin | surface_bit::kEdgeCuts);
        if (const SNode* a = n.find("attr"); a && a->find("teardrop")) z.teardrop = true;
        if (const SNode* f = n.find("fill"))
            for (std::size_t i = 1; i < f->size(); ++i)
                if (!f->items[i].is_list && f->items[i].atom == "yes") z.filled = true;
        // KiCad 10.0.9 parseZONE: older files default to a stroked fill.
        // For a footprint zone this can also change the net-tie groups.
        const auto* thickness = n.find("filled_areas_thickness");
        z.thick_outline = footprint < 0 ? flag(thickness) : version_ < 20250210 && (!thickness || flag(thickness));
        for (const SNode* poly : n.find_all("polygon")) {
            std::vector<Vec> ring;
            if (const SNode* pts = poly->find("pts"))
                for (const auto& p : pts->items) {
                    if (!p.is_list) continue;
                    if (p.head() == "xy") {
                        ring.push_back(place(point(p)));
                    } else if (p.head() == "arc") {  // an outline with arcs (KiCad 7+): as chords
                        const SNode* st = p.find("start");
                        const SNode* m = p.find("mid");
                        const SNode* e = p.find("end");
                        if (st && m && e) append_arc_points(ring, place(point(*st)), place(point(*m)), place(point(*e)));
                    }
                }
            if (!ring.empty()) z.outline.push_back(std::move(ring));
        }
        StageTimer fill_timer(times_, Stage::ReadFills);
        // Fills: built nodes (footprint zones), or skipped ones read from the raw text. A
        // footprint's zone fill is in board coordinates already, like its outline in files
        // before KiCad 11.
        for (const auto& c : n.items) {
            if (!c.is_list || c.head() != "filled_polygon") continue;
            std::vector<Vec> ring;
            std::optional<int> layer;
            const SNode* fill = &c;
            SNode parsed;
            if (c.skipped) {
                std::string_view raw = text_.substr(c.raw_begin, c.raw_end - c.raw_begin);
                layer = raw_layer(raw);
                if (layer) {
                    raw_points(raw, c.line, ring);
                } else {
                    parsed = parse_sexpr(raw);
                    fill = &parsed;
                }
            }
            if (!layer) {
                if (const SNode* l = fill->find("layer")) layer = l->size() > 1 ? b_.copper_index(l->atom_at(1)) : -1;
                else layer = z.layers ? std::countr_zero(z.layers) : -1;  // KiCad 5: the zone's first layer
                try {
                    if (const SNode* pts = fill->find("pts"))
                        for (const auto& p : pts->items)
                            if (p.is_list && p.head() == "xy") ring.push_back(point(p));
                } catch (const ParseError&) {
                    if (fill == &c) throw;
                    throw ParseError("filled_polygon: bad coordinate", c.line);  // the line in the file
                }
            }
            if (*layer < 0 || ring.size() < 3) continue;
            z.fills.push_back({*layer, Polygon({std::move(ring)})});
        }
        fill_timer.stop();
        if (n.find("fill_segments")) notes_.add("zone filled with segments (pre-KiCad-6) not checked", n.line);
        if (z.thick_outline && !z.fills.empty()) notes_.add("zone fill drawn with a thick outline (pre-KiCad-6) read without it", n.line);
        b_.zones.push_back(std::move(z));
    }

    void read_footprint(const SNode& n) {
        Footprint fp;
        fp.line = n.line;
        fp.mask_margin = mask_margin(n, true);
        if (n.size() > 1 && !n.items[1].is_list) fp.lib_id = n.items[1].atom;
        fp.uuid = uuid_of(n);
        bool usable = true;
        if (const SNode* at = n.find("at")) {
            fp.at = point(*at);
            if (at->size() > 3 && !at->items[3].is_list) fp.angle = at->number_at(3);
        }
        if (const SNode* tr = n.find("transform")) {
            if (const SNode* t = tr->find("translate")) fp.at = point(*t);
            if (const SNode* r = tr->find("rotate")) fp.angle = r->number_at(1);
            if (const SNode* sc = tr->find("scale"); sc && sc->size() > 2 && (sc->number_at(1) != 1 || sc->number_at(2) != 1)) {
                notes_.add("scaled footprint not read (its pads and graphics are not checked)", n.line);
                ++b_.items_not_checked;
                usable = false;
            }
        }
        if (version_ >= 20260616) notes_.add("footprints in a board file newer than KiCad 10 read as KiCad 10 writes them", n.line);
        if (const SNode* l = n.find("layer"); l && l->size() > 1) fp.back = l->atom_at(1) == "B.Cu";
        if (const SNode* c = n.find("clearance")) {
            double v = size_of(*c);
            if (!(version_ <= 20240201 && v == 0)) fp.clearance = v;
        }
        if (const SNode* z = n.find("zone_connect")) fp.zone_connect = zone_connection(*z);
        if (const SNode* a = n.find("attr"))
            for (std::size_t i = 1; i < a->size(); ++i)
                if (!a->items[i].is_list) fp.attributes.push_back(a->items[i].atom);
        // FOOTPRINT::MapPadNumbersToNetTieGroups. Empty entries keep
        // their index. The last group naming a pad sets its membership.
        auto add_group = [&](const std::string& text) {
            std::vector<std::string> group;
            std::string cur;
            auto flush = [&] {
                auto b = cur.find_first_not_of(" \t\r\n\v\f"), e = cur.find_last_not_of(" \t\r\n\v\f");
                if (b != std::string::npos) group.push_back(cur.substr(b, e - b + 1));
                cur.clear();
            };
            bool esc = false;
            for (char ch : text) {
                if (esc) {
                    cur += ch;
                    esc = false;
                } else if (ch == '\\') {
                    esc = true;
                } else if (ch == ',') {
                    flush();
                } else {
                    cur += ch;
                }
            }
            flush();
            // A comma or space alone activates IsNetTie. Keep one empty
            // field in that group so clearing the groups also clears it.
            if (!text.empty() && group.empty()) group.emplace_back();
            fp.net_tie_groups.push_back(std::move(group));  // empty groups keep KiCad's numbering
        };
        bool legacy_tie = false;
        Placement place{fp.at, fp.angle};
        const int index = static_cast<int>(b_.footprints.size());
        fp.first_pad = static_cast<int>(b_.pads.size());
        std::size_t copper_graphics = 0, copper_text = 0;
        for (const auto& c : n.items) {
            if (!c.is_list) continue;
            const std::string& h = c.head();
            if (!footprint_item_kind(h)) unknown_kind(c, " in a footprint");
            if (c.skipped) continue;
            if (h == "net_tie_pad_groups") {
                for (std::size_t i = 1; i < c.size(); ++i)
                    if (!c.items[i].is_list) add_group(c.items[i].atom);
            } else if (h == "tags") {
                legacy_tie = c.size() > 1 && !c.items[1].is_list && c.items[1].atom.starts_with("net tie");
            } else if (h == "property" || h == "fp_text") {
                bool ref = c.size() > 2 && !c.items[1].is_list &&
                           ((h == "property" && c.items[1].atom == "Reference") || (h == "fp_text" && c.items[1].atom == "reference"));
                if (ref && !c.items[2].is_list) fp.reference = c.items[2].atom;
                if (usable) read_text(c, index, place, nullptr, fp.back);
                else if (own_layer_is_copper(c, false) && !hidden(c)) ++copper_text;
                // Before KiCad 8 the sheet of a footprint was a property.
                if (version_ < 20230620 && h == "property" && c.size() > 2 && !c.items[1].is_list && !c.items[2].is_list &&
                    (c.items[1].atom == "Sheetname" || c.items[1].atom == "Sheet name"))
                    fp.sheet = c.items[2].atom;
            } else if (h == "sheetname") {
                if (c.size() > 1 && !c.items[1].is_list) fp.sheet = c.items[1].atom;
            } else if (h == "group") {
                read_group(c, index);
            } else if (h == "pad") {
                read_pad(c, fp, place, index, usable);
            } else if (h == "zone") {
                // Files before KiCad 11 keep a footprint's zone in board coordinates.
                if (usable) read_zone(c, index, version_ < 20260616 ? Placement{} : place);
            } else if (unchecked_kind(h)) {
                read_unchecked(c, "footprint ");
                if (usable && h == "dimension") read_dimension(c, index, place);
            } else if (h == "fp_text_box") {
                if (usable) read_text(c, index, place);
                else if (own_layer_is_copper(c, true)) ++copper_text;
            } else if (h.rfind("fp_", 0) == 0) {
                const auto layer = graphic_layer(c);
                if (const int cu = b_.copper_index(layer); cu >= 0) {
                    if (usable) add_graphic(c, cu, index, place);
                    else ++copper_graphics;
                } else if (!usable) {
                    continue;
                } else if (layer == "Edge.Cuts") {
                    const std::size_t before = b_.edges.size();
                    edge_footprint_ = index;
                    add_outline(c, place);
                    edge_footprint_ = -1;
                    add_graphic(c, other_layer("Edge.Cuts"), index, place);
                    if (b_.edges.size() > before) edge_surface_links_.emplace_back(b_.surface.size() - 1, before);
                } else if (surface_layer(layer)) {
                    add_graphic(c, other_layer(layer), index, place);
                    if (layer == "F.CrtYd" || layer == "B.CrtYd") {
                        FpGraphic g = fp_graphic(c, place);
                        if (!g.kind.empty()) fp.courtyard[layer == "B.CrtYd" ? 1 : 0].push_back(std::move(g));
                    }
                }
            }
        }
        // For legacy files KiCad appends one group after all explicit
        // groups. It joins the numbers before parsing them, so an empty
        // number is not assigned and a comma can separate two numbers.
        if (version_ <= 20220815 && legacy_tie) {
            std::string text;
            for (int i = fp.first_pad; i < fp.first_pad + fp.pad_count; ++i) {
                if (!text.empty()) text += ", ";
                text += b_.pads[static_cast<std::size_t>(i)].number;
            }
            if (!text.empty()) add_group(text);
        }
        b_.unread_copper += copper_graphics + copper_text;
        b_.items_not_checked += copper_graphics + copper_text;
        if (copper_graphics) notes_.add("footprint graphics on copper layers not checked yet", n.line);
        if (copper_text) notes_.add("footprint text on copper layers not checked yet", n.line);
        b_.footprints.push_back(std::move(fp));
    }
};

}  // namespace

namespace {
// Top-level items the loader reads (some only to know of those on copper layers); everything
// else is only scanned past. An unknown kind keeps its keyword and line, for its note.
bool keep_item(std::string_view kw) {
    const FileItemKind* kind = board_item_kind(kw);
    return kind && kind->status != KindStatus::NotCopper;
}

// Skip 3D models and graphics on fabrication and user layers.
bool keep_in_footprint(std::string_view kw, std::string_view raw) {
    const FileItemKind* kind = footprint_item_kind(kw);
    if (!kind || kind->status == KindStatus::NotCopper) return false;
    // Only skip a graphic when its single layer is unambiguous. Text boxes
    // can contain a literal layer expression. Tables can omit the layer.
    if (kw.substr(0, 3) == "fp_" && kw != "fp_text" && kw != "fp_text_box") {
        const auto at = raw.find("(layer");
        if (at == std::string_view::npos) return true;
        // A later layer or layers field overrides this one. Its keyword can
        // start after whitespace, including a line break.
        for (auto pos = raw.find('(', at + 1); pos != std::string_view::npos; pos = raw.find('(', pos + 1)) {
            const auto next = raw.substr(pos + 1);
            if (next.starts_with("layer") || (!next.empty() && std::isspace(static_cast<unsigned char>(next.front())))) return true;
        }
        const auto rest = raw.substr(at);
        // Large footprint drawings can have hundreds of thousands of User.N lines.
        constexpr std::string_view user = "(layer \"User.";
        if (rest.starts_with(user)) {
            const auto end = rest.find_first_not_of("0123456789", user.size());
            if (end != std::string_view::npos && end > user.size() && rest.substr(end).starts_with("\")")) return false;
        }
    }
    return true;
}

bool keep_nested(std::string_view parent, std::string_view kw, std::string_view raw) {
    if (parent == "zone") return kw != "filled_polygon" && kw != "fill_segments";  // fills: read from the text
    return keep_in_footprint(kw, raw);
}
}  // namespace

void set_max_error(Board& b, double max_error) {
    for (auto* graphics : {&b.graphics, &b.surface, &b.mask_graphics})
        for (CopperGraphic& g : *graphics)
            if (uses_max_error(g.geom)) g.copper = build_graphic_copper(g.geom, max_error);
}

Board read_board(std::string_view text, StageTimes* times) {
    ParseFilter filter;
    filter.top = keep_item;
    filter.parents[0] = "footprint";
    filter.parents[1] = "zone";
    filter.nested = keep_nested;
    SNode root = parse_sexpr(text, filter, times);
    Board b;
    // Building the board: its whole time, less the fills timed inside it.
    const double fills_before = times ? (*times)[Stage::ReadFills] : 0;
    StageTimer build(times, Stage::BuildBoard);
    Loader(b, text, times).load(root);
    build.stop();
    if (times) (*times)[Stage::BuildBoard] -= (*times)[Stage::ReadFills] - fills_before;
    {
        // Freeing the tree is part of parsing it (tens of ms on the largest boards).
        StageTimer free_tree(times, Stage::Parse);
        SNode gone = std::move(root);
    }
    return b;
}

Board load_board(const std::filesystem::path& path, StageTimes* times) {
    StageTimer map(times, Stage::MapFile);
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) throw std::runtime_error("cannot open " + path.string());
    std::string text(static_cast<std::size_t>(std::max<std::streamoff>(f.tellg(), 0)), '\0');
    f.seekg(0);
    if (!f.read(text.data(), static_cast<std::streamsize>(text.size()))) throw std::runtime_error("cannot read " + path.string());
    map.stop();
    Board b = read_board(text, times);
    StageTimer unmap(times, Stage::MapFile);  // releasing the file's text is part of reading it
    std::string().swap(text);
    return b;
}

}  // namespace hd
