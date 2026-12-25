// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/board.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <exception>
#include <iterator>
#include <map>
#include <numbers>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "board_number.hpp"
#include "file_text.hpp"
#include "hd/kicad_text.hpp"
#include "hd/rules.hpp"
#include "hd/sexpr.hpp"
#include "kicad_arc.hpp"
#include "kicad_poly.hpp"
#include "kicad_shapes.hpp"
#include "parallel.hpp"
#include "scan.hpp"
#include "sexpr_parallel.hpp"

namespace hd {

bool Footprint::has_attribute(std::string_view a) const {
    return std::find(attributes.begin(), attributes.end(), a) != attributes.end();
}

int Footprint::net_tie_group(std::string_view number) const {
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

int Board::tech_index(std::string_view name) {
    for (std::size_t i = 0; i < tech_layers.size(); ++i)
        if (tech_layers[i].first == name) return static_cast<int>(i);
    // KiCad's standard names, where they aren't the canonical ones (LayerName()).
    static constexpr std::pair<std::string_view, std::string_view> kStandard[] = {
        {"F.Adhes", "F.Adhesive"}, {"B.Adhes", "B.Adhesive"}, {"F.SilkS", "F.Silkscreen"}, {"B.SilkS", "B.Silkscreen"},
        {"F.CrtYd", "F.Courtyard"}, {"B.CrtYd", "B.Courtyard"}, {"Dwgs.User", "User.Drawings"}, {"Cmts.User", "User.Comments"},
        {"Eco1.User", "User.Eco1"}, {"Eco2.User", "User.Eco2"}};
    std::string shown;
    for (const auto& [canonical, standard] : kStandard)
        if (canonical == name) shown = standard;
    tech_layers.emplace_back(std::string(name), shown);
    return static_cast<int>(tech_layers.size()) - 1;
}

int Board::layer_index(std::string_view name) const {
    if (const int l = copper_index(name); l >= 0) return l;
    for (std::size_t i = 0; i < disabled_layers.size(); ++i)
        if (disabled_layers[i] == name) return static_cast<int>(copper_layers.size() + i);
    return -1;
}

std::string_view Board::layer_name(int layer) const {
    if (layer < 0) return {};
    const auto l = static_cast<std::size_t>(layer);
    if (l < copper_layers.size()) return copper_layers[l];
    return l - copper_layers.size() < disabled_layers.size() ? std::string_view(disabled_layers[l - copper_layers.size()]) : std::string_view();
}

std::uint64_t Board::enabled_mask() const {
    return copper_layers.size() >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << copper_layers.size()) - 1;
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

CoordStatus parse_coord(std::string_view text, double& nm) {
    // Reject coordinates outside the board reader's limit of 1 km before rounding.
    constexpr std::uint64_t kMaxMm = 1000000;
    if (text.empty() || text.size() > 64) return CoordStatus::Invalid;
    const bool negative = text.front() == '-';
    std::size_t i = negative || text.front() == '+' ? 1 : 0;
    const std::size_t start = i;
    std::uint64_t value = 0;
    // Stop at the first excess digit. An exponent can still bring the value into range.
    while (i < text.size() && text[i] >= '0' && text[i] <= '9' && value <= kMaxMm)
        value = value * 10 + (text[i++] - '0');
    const bool whole = i != start;
    std::size_t decimals = 0;
    if (i < text.size() && text[i] == '.') {
        ++i;
        while (i < text.size() && text[i] >= '0' && text[i] <= '9' && decimals < 6) {
            value = value * 10 + (text[i++] - '0');
            ++decimals;
        }
    }
    if (i == text.size() && (whole || decimals)) {
        // At most 10,000,009 mm and six fractional digits fit on this path.
        static constexpr unsigned scale[] = {1000000, 100000, 10000, 1000, 100, 10, 1};
        value *= scale[decimals];
        if (value > kMaxMm * 1000000) return CoordStatus::OutOfRange;
        nm = negative ? -static_cast<double>(value) : static_cast<double>(value);
        return CoordStatus::Ok;
    }

    // Exponents and sub-nm values need the same double rounding as the old reader.
    double mm;
    if (!parse_number(text, mm)) return CoordStatus::Invalid;
    if (std::abs(mm) > kMaxMm) return CoordStatus::OutOfRange;
    nm = to_nm(mm);
    return CoordStatus::Ok;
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

double coord(const SNode& n, std::size_t i) {
    const std::string& text = n.atom_at(i);
    double nm;
    const auto status = parse_coord(text, nm);
    if (status == CoordStatus::Invalid)
        throw ParseError("'" + n.head() + "' expected a number, got '" + text + "'", n.items[i].line);
    if (status == CoordStatus::OutOfRange) throw ParseError("'" + n.head() + "' value out of range", n.items[i].line);
    return nm;
}

double size_of(const SNode& n) {
    double v = coord(n, 1);
    if (v < 0) throw ParseError("'" + n.head() + "' must not be negative", n.items[1].line);
    return v;
}

Vec point(const SNode& n) { return {coord(n, 1), coord(n, 2)}; }

std::string uuid_of(const SNode& n) {
    if (const SNode* u = n.find("uuid")) return u->size() > 1 && !u->items[1].is_list ? u->items[1].atom : std::string();
    const SNode* u = n.find("tstamp");  // KiCad 7 and older
    if (!u || u->size() < 2 || u->items[1].is_list) return {};
    const std::string& id = u->items[1].atom;
    // KiCad 5 wrote a time in hexadecimal. KiCad puts it in the last 4 octets (KIID::KIID).
    if (id.empty() || id.size() > 8 || !std::all_of(id.begin(), id.end(), [](unsigned char c) { return std::isxdigit(c); })) return id;
    std::string out = "00000000-0000-0000-0000-000000000000";
    std::transform(id.begin(), id.end(), out.end() - static_cast<std::ptrdiff_t>(id.size()),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// Files before 20210606 mark an overbar as ~NAME~, later files as ~{NAME}. KiCad converts the
// names of the nets, thus rules and reports have the new form (ConvertToNewOverbarNotation).
std::string new_overbar(const std::string& old) {
    if (old == "~") return old;
    std::string out;
    bool bar = false;
    for (std::size_t i = 0; i < old.size(); ++i) {
        const char c = old[i], next = i + 1 < old.size() ? old[i + 1] : '\0';
        if (c == '~' && next == '{') {
            return old;  // the new form already
        } else if (c == '~' && next == '~') {
            if (i + 2 < old.size() && old[i + 2] == '{') return old;
            out += '~';  // two of them are the character itself
            ++i;
        } else if (c == '~') {
            out += bar ? "}" : "~{";
            bar = !bar;
        } else {
            if (bar && (c == ' ' || c == '}' || c == ')')) {
                out += '}';
                bar = false;
            }
            out += c;
        }
    }
    if (bar) out += '}';
    return out;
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

// The common footprint fields and surface-mount pads that KiCad writes.
// Match the whole list before omitting its nodes. An escape, a different order,
// an extra field or a bad number leaves the list to the full reader, with all
// its line numbers and checks. The views live only while we read the board.
struct SimpleFields {
    std::string_view text;
    std::string_view value, number, shape, layer, net, pin;
    bool quoted_net = false;
    unsigned layer_flags = 0;
    Vec at{}, size{};
    double angle = 0, ratio = 0;

    explicit SimpleFields(std::string_view raw) : text(raw) {}

    void space() {
        while (!text.empty() && scan::is_space(text.front())) text.remove_prefix(1);
    }

    bool take(std::string_view s) {
        space();
        if (!text.starts_with(s)) return false;
        text.remove_prefix(s.size());
        return true;
    }

    bool quoted(std::string_view& out) {
        if (!take("\"")) return false;
        const auto end = text.find_first_of("\"\\");
        if (end == text.npos || text[end] != '"') return false;
        out = text.substr(0, end);
        text.remove_prefix(end + 1);
        return true;
    }

    bool word(std::string_view& out) {
        space();
        std::size_t n = 0;
        while (n < text.size() && !scan::is_space(text[n]) && text[n] != ')' && text[n] != '(' && text[n] != '"') ++n;
        out = text.substr(0, n);
        text.remove_prefix(n);
        return n != 0 && (text.empty() || text.front() != '"');
    }

    bool numeric(double& v) {
        std::string_view s;
        return word(s) && parse_number(s, v);
    }

    bool position(Vec& v) {
        std::string_view sx, sy;
        return word(sx) && word(sy) && parse_coord(sx, v.x) == CoordStatus::Ok &&
               parse_coord(sy, v.y) == CoordStatus::Ok;
    }

    bool placement() {
        return take("(at ") && position(at) && (take(")") || (numeric(angle) && take(")")));
    }

    bool pad() {
        if (!take("(pad ") || !quoted(number) || !take("smd ") || !word(shape)) return false;
        if (shape != "roundrect" && shape != "rect" && shape != "circle" && shape != "oval") return false;
        if (!placement() || !take("(size ") || !position(size) || size.x < 0 || size.y < 0 || !take(")")) return false;
        if (!take("(layers ") || !quoted(layer) || (layer != "F.Cu" && layer != "B.Cu")) return false;
        layer_flags = layer == "F.Cu" ? Pad::kFrontCu : Pad::kBackCu;
        std::string_view other;
        while (!take(")")) {
            if (!quoted(other)) return false;
            if (other == "F.Mask") layer_flags |= Pad::kFrontMask;
            else if (other == "F.Paste") layer_flags |= Pad::kFrontPaste;
            else if (other == "B.Mask") layer_flags |= Pad::kBackMask;
            else if (other == "B.Paste") layer_flags |= Pad::kBackPaste;
            else return false;
        }
        if (take("(roundrect_rratio ") && (!numeric(ratio) || !take(")"))) return false;
        if (take("(net ")) {
            space();
            quoted_net = text.starts_with('"');
            if (quoted_net ? !quoted(net) : !word(net)) return false;
            if (!take(")") && (!quoted(other) || !take(")"))) return false;
        }
        if (take("(pinfunction ") && (!quoted(other) || !take(")"))) return false;
        if (take("(pintype ") && (!quoted(pin) || !take(")"))) return false;
        return take("(uuid ") && quoted(value) && take(")") && take(")") && text.empty();
    }

    bool header(std::string_view key) {
        if (key == "at") return placement() && text.empty();
        return take(key == "uuid" ? "(uuid " : "(layer ") && quoted(value) && take(")") && text.empty();
    }
};

// Store indices because zones and their fills can move as the board grows.
// Each job owns its points. It needs neither the file nor the node tree.
struct PolygonJob {
    std::size_t zone, fill;
    std::vector<Vec> points;
};

template <class Work>
void for_fills(std::size_t count, unsigned threads, const Work& work) {
    if (threads == 1 || count < 2) {
        for (std::size_t i = 0; i < count; ++i) work(i);
        return;
    }
    std::atomic<std::size_t> next{0};
    run_parallel(static_cast<unsigned>(std::min<std::size_t>(threads, count)), [&](unsigned) {
        for (;;) {
            const auto i = next.fetch_add(1, std::memory_order_relaxed);
            if (i >= count) break;
            work(i);
        }
    });
}

class Loader {
public:
    Loader(Board& b, std::string_view text, StageTimes* times, ReadFields fields)
        : b_(b), text_(text), times_(times), fields_(fields == ReadFields::Yes) {}

    std::vector<PolygonJob> load(const SNode& root, unsigned threads) {
        if (root.head() != "kicad_pcb") throw ParseError("not a KiCad board (expected 'kicad_pcb')", root.line);
        if (const SNode* v = root.find("version")) {
            b_.version = v->atom_at(1);
            double n = 0;
            if (parse_number(b_.version, n)) version_ = static_cast<long>(std::clamp(n, 0.0, 1e9));
        }
        read_layers(root);
        find_legacy_rules(root);
        if (const SNode* g = root.find("general"))
            if (const SNode* t = g->find("thickness"); t && t->size() >= 2) b_.thickness = coord(*t, 1);
        // Count the large arrays while reading the net table. Growing a vector
        // during loading would keep its old and new storage alive together.
        std::size_t tracks = 0, vias = 0;
        for (const auto& n : root.items) {
            if (!n.is_list) continue;
            const auto& h = n.head();
            if (h == "segment" || h == "arc") ++tracks;
            else if (h == "via") ++vias;
            else if (h == "net" && n.size() >= 3)
                net_table_[n.atom_at(1)] = version_ < 20210606 ? new_overbar(n.atom_at(2)) : n.atom_at(2);
        }
        b_.tracks.reserve(tracks);
        b_.vias.reserve(vias);
        if (threads > 1) prepare_fills(root, threads);
        b_.net_id("");
        for (const auto& c : root.items) {
            if (!c.is_list) continue;
            const std::string& h = c.head();
            if (h == "segment") read_segment(c);
            else if (h == "arc") read_arc(c);
            else if (h == "via") read_via(c);
            else if (h == "gr_line" || h == "gr_arc" || h == "gr_circle" || h == "gr_rect" || h == "gr_poly" || h == "gr_curve") read_graphic(c);
            else if (h == "gr_text" || h == "gr_text_box" || h == "dimension" || h == "target" || h == "table" || h == "barcode") read_text(c);
            else if (h == "footprint" || h == "module") read_footprint(c);
            else if (h == "zone") read_zone(c, -1, Placement{});
            else if (h == "group" || h == "generated") read_group(c, -1);
        }
        resolve_groups();
        std::size_t unfilled = 0;
        for (const auto& z : b_.zones)
            if (!z.rule_area && !z.filled && z.layers) ++unfilled;
        if (unfilled)
            b_.notes.push_back(std::to_string(unfilled) + " zones not filled: not checked (fill them in KiCad, then check again)");
        // KiCad's order: every footprint's graphics, then the board's.
        b_.outline.insert(b_.outline.end(), std::make_move_iterator(board_outline_.begin()), std::make_move_iterator(board_outline_.end()));
        notes_.flush(b_.notes);
        return std::move(polygons_);
    }

private:
    Board& b_;
    std::string_view text_;
    StageTimes* times_ = nullptr;  // fills are timed on their own
    bool fields_ = false;          // read the footprints' values and fields
    Notes notes_;
    std::map<std::string, std::string> net_table_;
    int next_edge_item_ = 0;
    std::vector<int> place_;       // each copper layer's place in the stack (copper_order_key)
    std::map<int, int> at_place_;  // the inverse
    long version_ = 0;
    std::vector<OutlineGraphic> board_outline_;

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
    }

    void read_layers(const SNode& root) {
        std::vector<std::tuple<int, std::string, std::string>> cu;
        if (const SNode* layers = root.find("layers")) {
            for (const auto& l : layers->items) {
                if (!l.is_list || l.size() < 2) continue;
                const std::string& name = l.atom_at(1);
                int key = 0;
                std::string user = l.size() > 3 && !l.items[3].is_list ? l.items[3].atom : std::string();
                if (copper_order_key(name, key)) {
                    cu.emplace_back(key, name, user);
                } else {
                    if (version_ < 20200922 && l.size() > 2 && !l.items[2].is_list) {
                        // KiCad 5 let the user rename a copper layer, and wrote only the new name.
                        const std::string& type = l.items[2].atom;
                        if (type == "signal" || type == "power" || type == "mixed" || type == "jumper") {
                            b_.incomplete_geometry = true;
                            notes_.add("copper layer '" + name + "' with a KiCad 5 name not read: upgrade the board in KiCad", l.line);
                        }
                    }
                    const std::size_t i = static_cast<std::size_t>(b_.tech_index(name));
                    if (!user.empty()) b_.tech_layers[i].second = user;
                }
            }
        }
        b_.edge_layer = b_.tech_index("Edge.Cuts");
        if (cu.empty()) {
            notes_.add("no copper layers declared; assuming F.Cu and B.Cu", root.line);
            cu = {{0, "F.Cu", ""}, {1 << 20, "B.Cu", ""}};
        }
        std::sort(cu.begin(), cu.end());
        cu.erase(std::unique(cu.begin(), cu.end(), [](const auto& x, const auto& y) { return std::get<0>(x) == std::get<0>(y); }),
                 cu.end());
        for (auto& [k, n, u] : cu) {
            if (k <= 30) board_inner_ |= 1u << k;
            b_.copper_layers.push_back(n);
            b_.copper_user_names.push_back(u);
        }
        // The bits above kMaxLayers are the checker's own (constraints.hpp).
        for (int k = 1; k <= kInnerLayers && b_.copper_layers.size() + b_.disabled_layers.size() < kMaxLayers; ++k) {
            std::string name = "In" + std::to_string(k) + ".Cu";
            if (b_.copper_index(name) < 0) b_.disabled_layers.push_back(std::move(name));
        }
        for (int l = 0; !b_.layer_name(l).empty(); ++l) {
            int key = 0;
            copper_order_key(b_.layer_name(l), key);
            place_.push_back(key);
            at_place_.emplace(key, l);
        }
    }
    static constexpr int kInnerLayers = 30;         // KiCad's inner copper layers
    static constexpr std::size_t kMaxLayers = 61;

    // KiCad 5 kept the board's rules in the board file. KiCad uses these and not the rules of
    // the project (BOARD::SetProject). They are not read here.
    void find_legacy_rules(const SNode& root) {
        static constexpr std::string_view kRules[] = {
            "user_trace_width", "trace_clearance", "zone_clearance", "zone_45_only", "clearance_min", "trace_min", "via_size",
            "via_drill", "via_min_annulus", "via_min_size", "through_hole_min", "via_min_drill", "hole_to_hole_min", "user_via",
            "uvia_size", "uvia_drill", "uvias_allowed", "blind_buried_vias_allowed", "uvia_min_size", "uvia_min_drill",
            "user_diff_pair", "segment_width", "edge_width", "mod_edge_width", "pcb_text_width", "mod_text_width",
            "pcb_text_size", "mod_text_size", "defaults", "pad_size", "pad_drill", "max_error"};
        const SNode* found = root.find("net_class");
        if (const SNode* setup = root.find("setup"))
            for (const auto& c : setup->items)
                if (!found && std::find(std::begin(kRules), std::end(kRules), c.head()) != std::end(kRules)) found = &c;
        if (!found) return;
        b_.unread_rules = true;
        notes_.add("rules in the board file (KiCad 5) not read, KiCad uses them: upgrade the board in KiCad", found->line);
    }

    int net_of(const SNode& n) {
        const SNode* net = n.find("net");
        if (!net || net->size() < 2) return 0;
        const SNode& a = net->items[1];
        if (a.is_list) throw ParseError("'net' item 1 should be an atom", a.line);
        return net_value(a.atom, a.quoted, a.line);
    }

    int net_value(const std::string& name, bool quoted, int line) {
        if (!quoted && !net_table_.empty()) {
            auto it = net_table_.find(name);
            if (it != net_table_.end()) return b_.net_id(it->second);
            if (is_unsigned_int(name)) notes_.add("net number not in the net table, treated as its own net", line);
        }
        if (!quoted && name == "0") return 0;  // KiCad's "no net" code
        return b_.net_id(name);
    }

    // The copper layer an item is on, from (layer X) or from (layers X Y), which KiCad writes for
    // copper with a solder mask opening. A disabled layer decides, the first one in stack order.
    // -1: no copper layer; `name` gets the first layer named.
    int item_layer(const SNode& n, std::string* name = nullptr) const {
        int found = -1;
        for (const auto& c : n.items) {
            if (!c.is_list || (c.head() != "layer" && c.head() != "layers")) continue;
            const std::size_t end = c.head() == "layer" ? std::min<std::size_t>(c.size(), 2) : c.size();
            for (std::size_t i = 1; i < end; ++i) {
                if (c.items[i].is_list) continue;
                if (name && name->empty()) *name = c.items[i].atom;
                const int l = b_.layer_index(c.items[i].atom);
                if (l >= 0 && (found < 0 || (b_.disabled(l) && (!b_.disabled(found) || l < found)))) found = l;
            }
        }
        return found;
    }

    int copper_layer(const SNode& n, std::string_view what) {
        if (!n.find("layers")) req(n, "layer");
        std::string name;
        int l = item_layer(n, &name);
        if (l < 0) {
            notes_.add(std::string(what) + " on a layer that is not copper (" + name + ") skipped", n.line);
            ++b_.skipped_items;
        }
        return l;
    }

    // Where a finding for an item is shown: its position, start or centre, else its first point.
    static Vec place_of(const SNode& n) {
        for (std::string_view key : {"at", "start", "center"})
            if (const SNode* p = n.find(key); p && p->size() > 2) return point(*p);
        if (const SNode* pts = n.find("pts"))
            if (const SNode* xy = pts->find("xy"); xy && xy->size() > 2) return point(*xy);
        return {};
    }

    void add_disabled(const SNode& n, int layer, Vec at, std::string uuid, std::string label) {
        // BOARD::FillItemMap knows Reference, Value and visible graphical text.
        const auto field = n.size() > 1 && !n.items[1].is_list ? std::string_view(n.items[1].atom) : std::string_view{};
        const bool unnamed = n.head() == "table_cell" ||
            (n.head() == "property" && !field.empty() && field != "Reference" && field != "Value") ||
            (n.head() == "fp_text" && field == "user" && hidden(n));
        b_.disabled_items.push_back({n.head(), std::move(label), layer, at, std::move(uuid), n.line, unnamed});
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
        t.layer = copper_layer(n, what);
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
        v.layer_to = static_cast<int>(b_.copper_layers.size()) - 1;
        v.layers = v.span = b_.enabled_mask();
        if (layers && layers->size() >= 3) {
            const int l0 = b_.layer_index(layers->atom_at(1)), l1 = b_.layer_index(layers->atom_at(2));
            if (l0 < 0 || l1 < 0) {
                notes_.add("via with a layer that is not copper skipped", n.line);
                ++b_.skipped_items;
                return;
            }
            // KiCad: a through via is on every copper layer, whatever its layer pair says.
            if (v.type != ViaType::Through) via_layers(v, l0, l1);
        } else {
            notes_.add("via without two layers treated as through-hole", n.line);
        }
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

    // The layers of a via between l0 and l1 that isn't a through via (see Via).
    void via_layers(Via& v, int l0, int l1) const {
        int first = place_[static_cast<std::size_t>(l0)], end = place_[static_cast<std::size_t>(l1)];
        if (first > end) {
            std::swap(l0, l1);
            std::swap(first, end);
        }
        v.layer_from = l0;
        v.layer_to = l1;
        v.span = 0;
        for (const auto& [place, l] : at_place_)
            if (place >= first && place <= end && l < 64) v.span |= std::uint64_t{1} << l;
        // KiCad's LAYER_RANGE: down the stack from the first layer. It takes the board's inner
        // layers to be In1 to In(n-2), goes from the last of them to B.Cu, and ends at the last
        // layer of the via or after n layers.
        const int n = static_cast<int>(b_.copper_layers.size());
        int bottom = 0;
        copper_order_key("B.Cu", bottom);
        v.layers = 0;
        for (int k = first, left = n; left > 0; --left) {
            if (auto it = at_place_.find(k); it != at_place_.end() && it->second < 64) v.layers |= std::uint64_t{1} << it->second;
            if (k == end) break;
            if (k == n - 2) k = bottom;
            else k = k == bottom ? 1 : k + 1;  // it can go round to In1
        }
    }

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

    void read_graphic(const SNode& n) {
        const SNode* layer = n.find("layer");
        const int copper = item_layer(n);
        if (layer && layer->size() > 1 && layer->atom_at(1) == "Edge.Cuts") {
            add_outline(n, Placement{});  // a curve is noted there as skipped for edge distances
            board_outline_.push_back(outline_graphic(n));
        } else if (b_.disabled(copper)) {
            add_disabled(n, copper, place_of(n), uuid_of(n), n.head());
        } else if (copper >= 0) {
            ++b_.unread_copper;
            notes_.add("graphics on copper layers not checked yet", n.line);
        }
    }

    // Text is hidden by a bare `hide` or (hide yes), on the item or in its (effects ...).
    static bool hidden(const SNode& n) {
        for (const SNode* at : {&n, n.find("effects")}) {
            if (!at) continue;
            for (const auto& c : at->items) {
                if (!c.is_list && !c.quoted && c.atom == "hide") return true;  // not a text that says "hide"
                if (c.is_list && c.head() == "hide" && !(c.size() > 1 && c.atom_at(1) == "no")) return true;
            }
        }
        return false;
    }

    // The layer and the uuid of a text item. A dimension is its own text for KiCad: what its
    // gr_text gives replaces what the dimension gave before it, and the other way round.
    static std::pair<std::string, std::string> layer_and_uuid(const SNode& n) {
        std::pair<std::string, std::string> out;
        const auto read = [&out](const SNode& from, const auto& self) -> void {
            for (const auto& c : from.items) {
                if (!c.is_list || c.size() == 0) continue;
                const std::string& h = c.head();
                if (h == "gr_text") {
                    self(c, self);
                } else if (c.size() > 1 && !c.items[1].is_list) {
                    if (h == "layer") out.first = c.items[1].atom;
                    if (h == "uuid" || h == "tstamp") out.second = c.items[1].atom;
                }
            }
        };
        if (n.head() == "dimension") {
            read(n, read);
        } else {
            const SNode* l = n.find("layer");
            if (l && l->size() > 1 && !l->items[1].is_list) out.first = l->items[1].atom;
            out.second = uuid_of(n);
        }
        return out;
    }

    // A dimension's layer and uuid. KiCad reads the text inside it into the dimension itself, so
    // the last (layer ...) and the last (uuid ...) of the two decide.
    int dimension_layer(const SNode& n, std::string& uuid) const {
        int layer = item_layer(n);
        uuid = uuid_of(n);
        bool text = false;  // a (gr_text ...) was seen: what follows it is later
        for (const auto& c : n.items) {
            if (!c.is_list) continue;
            if (c.head() == "gr_text") {
                text = true;
                if (c.find("layer")) layer = item_layer(c);
                if (std::string u = uuid_of(c); !u.empty()) uuid = std::move(u);
            } else if (text && c.head() == "layer" && c.size() > 1) {
                layer = b_.layer_index(c.atom_at(1));
            } else if (text && (c.head() == "uuid" || c.head() == "tstamp") && c.size() > 1) {
                uuid = c.atom_at(1);
            }
        }
        return layer;
    }

    // Board text, dimensions, tables, barcodes and targets on a copper layer: copper that is not
    // read yet. On Edge.Cuts it is kept for text_on_edge_cuts, hidden or not. On a disabled layer,
    // a hidden text counts too.
    void read_text(const SNode& n) {
        if (n.head() != "target") {
            const auto [layer_name, edge_uuid] = layer_and_uuid(n);
            if (layer_name == "Edge.Cuts") {
                b_.edge_texts.push_back({n.head(), text_position(n, nullptr), edge_uuid, -1, n.line});
                return;
            }
        }
        std::string uuid;
        const int layer = dimension_layer(n, uuid);
        if (b_.disabled(layer)) {
            const bool table = n.head() == "table";
            const SNode* cells = table ? n.find("cells") : nullptr;
            const std::vector<const SNode*> list = cells ? cells->find_all("table_cell") : std::vector<const SNode*>{};
            add_disabled(n, layer, list.empty() ? place_of(n) : place_of(*list.front()), std::move(uuid), n.head());
            // KiCad: a cell is on its table's layer, whatever layer it names itself.
            for (const SNode* c : list) add_disabled(*c, layer, place_of(*c), uuid_of(*c), "table_cell");
            return;
        }
        // A barcode's (hide yes) hides only the text below it.
        if (layer < 0 || (n.head() != "barcode" && hidden(n))) return;
        ++b_.unread_copper;
        notes_.add("text on copper layers not checked yet", n.line);
    }

    // Footprint children are stored in the footprint's frame: rotated, then moved.
    struct Placement {
        Vec at;
        double angle = 0;
        Vec operator()(Vec p) const { return rotate_board(p, angle) + at; }
    };

    // ---- what the outline check reads (outline.cpp), as KiCad holds it ----

    static kicad_int::P whole(Vec v) { return {std::llround(v.x), std::llround(v.y)}; }
    static Vec vec(kicad_int::P p) { return {static_cast<double>(p.x), static_cast<double>(p.y)}; }

    // An item's position for KiCad (GetPosition). `place`: its footprint's, or null.
    static Vec text_position(const SNode& n, const Placement* place) {
        const std::string& h = n.head();
        if (h == "gr_text_box" || h == "fp_text_box") return text_box_position(n, place);
        Vec p;
        if (h == "table") {  // its first cell's
            const SNode* cells = n.find("cells");
            const SNode* cell = cells ? cells->find("table_cell") : nullptr;
            return cell ? text_box_position(*cell, nullptr) : p;
        }
        if (h == "dimension") {  // its first point; before KiCad 6, its first feature line's
            const SNode* from = n.find("pts") ? &n : n.find("feature1");
            const SNode* pts = from ? from->find("pts") : nullptr;
            if (const SNode* xy = pts ? pts->find("xy") : nullptr) p = point(*xy);
        } else if (const SNode* at = n.find("at")) {
            p = point(*at);
        } else if (place) {
            // KiCad starts a text at its footprint, and turns that point about the origin.
            return vec(kicad_shapes::rotate(whole(place->at), place->angle));
        }
        return place ? vec(kicad_shapes::rotate(whole(p), place->angle)) + place->at : p;
    }

    // PCB_TEXTBOX: a rectangle, or four corners when it is turned. Turning it with its footprint
    // makes a rectangle four corners, and those are taken as a rectangle again when the text
    // comes out level.
    static Vec text_box_position(const SNode& n, const Placement* place) {
        std::vector<kicad_int::P> pts;
        const SNode* corners = n.find("pts");
        if (corners) {
            for (const SNode* xy : corners->find_all("xy")) pts.push_back(whole(point(*xy)));
            if (pts.empty()) throw ParseError("'" + n.head() + "' has no corners", n.line);
        } else {
            pts.push_back(whole(point(req(n, "start"))));
        }
        if (!place) return vec(pts[0]);
        if (!corners && !kicad_shapes::is_cardinal(place->angle)) {
            const kicad_int::P a = pts[0], b = whole(point(req(n, "end")));
            const auto [x0, x1] = std::minmax(a.x, b.x);
            const auto [y0, y1] = std::minmax(a.y, b.y);
            pts = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
        }
        for (auto& p : pts) p = kicad_shapes::rotate(p, place->angle);
        kicad_int::P at = pts[0];
        const SNode* angle = n.find("angle");
        const double turn = kicad_shapes::normalized((angle ? angle->number_at(1) : 0.0) + place->angle);
        if (pts.size() > 1 && kicad_shapes::is_cardinal(turn)) {
            kicad_shapes::Box box;
            for (const auto& p : pts) box.add(p);
            at = {turn == 0 || turn == 90 ? box.lo.x : box.hi.x, turn == 0 || turn == 270 ? box.lo.y : box.hi.y};
        }
        return vec(at) + place->at;
    }

    // A graphic on Edge.Cuts, for the board or (then not placed) for a footprint.
    static OutlineGraphic outline_graphic(const SNode& n) {
        using K = OutlineGraphic::Kind;
        OutlineGraphic g;
        g.kind_name = n.head();
        g.uuid = uuid_of(n);
        g.line = n.line;
        const std::string h = n.head().substr(3);  // gr_ or fp_
        const SNode* stroke = n.find("stroke");
        const SNode* width = stroke ? stroke->find("width") : n.find("width");
        g.width = width ? std::max(0.0, coord(*width, 1)) : 0;  // KiCad takes a negative width as none
        g.fill = fill_kind(n, h, g.width, true);
        if (g.width == 0 && g.fill == OutlineGraphic::Fill::None) g.width = 100000;  // DEFAULT_LINE_WIDTH
        if (h == "line" || h == "rect" || h == "arc") {
            g.kind = h == "line" ? K::Segment : h == "rect" ? K::Rect : K::Arc;
            g.a = point(req(n, "start"));
            g.b = point(req(n, "end"));
            if (const SNode* r = n.find("radius")) g.corner_radius = coord(*r, 1);
            if (h == "arc") {
                if (const SNode* mid = n.find("mid")) {
                    g.c1 = point(*mid);
                } else {  // before KiCad 6: centre, start and angle
                    g.kind = K::LegacyArc;
                    g.sweep = req(n, "angle").number_at(1);
                }
            }
        } else if (h == "circle") {
            g.kind = K::Circle;
            g.a = point(req(n, "center"));
            g.b = point(req(n, "end"));
        } else if (h == "curve") {
            g.kind = K::Bezier;
            const auto pts = req(n, "pts").find_all("xy");
            if (pts.size() != 4) throw ParseError("'" + n.head() + "' needs 4 points", n.line);
            g.a = point(*pts[0]);
            g.c1 = point(*pts[1]);
            g.c2 = point(*pts[2]);
            g.b = point(*pts[3]);
        } else {
            g.kind = K::Poly;
            for (const auto& p : req(n, "pts").items) {
                if (!p.is_list) continue;
                if (p.head() == "xy") g.nodes.push_back({false, point(p), {}, {}});
                else if (p.head() == "arc") g.nodes.push_back({true, point(req(p, "start")), point(req(p, "mid")), point(req(p, "end"))});
            }
        }
        return g;
    }

    // A rectangle with rounded corners: its sides and corner arcs, and where it is as high or as
    // wide as two radii a half circle at each end.
    void add_round_rect(const SNode& n, int item, Vec lo, Vec hi, double r, const Placement& place, bool solid) {
        std::vector<Vec> ring;
        const auto side = [&](Vec s, Vec e) {
            if (s.x != e.x || s.y != e.y) add_edge(n, item, place(s), place(e));
        };
        const auto arc = [&](Vec s, Vec m, Vec e) {
            const Vec ps = place(s), pm = place(m), pe = place(e);
            Arc a;
            bool large = false;
            if (make_kicad_arc(ps, pm, pe, a, &large)) add_edge(n, item, ps, pe, &a);
            else add_edge(n, item, ps, pe);
            if (large) note_large_arc(n);
            append_arc_points(ring, ps, pm, pe);
        };
        const double k = r * (1 - std::numbers::sqrt2 / 2);  // from a corner to the middle of its arc
        const Vec top_l{lo.x + r, lo.y}, top_r{hi.x - r, lo.y}, right_t{hi.x, lo.y + r}, right_b{hi.x, hi.y - r};
        const Vec bottom_r{hi.x - r, hi.y}, bottom_l{lo.x + r, hi.y}, left_b{lo.x, hi.y - r}, left_t{lo.x, lo.y + r};
        side(top_l, top_r);
        if (hi.y - lo.y == 2 * r) {
            arc(top_r, right_t, bottom_r);
            side(bottom_r, bottom_l);
            arc(bottom_l, left_t, top_l);
        } else if (hi.x - lo.x == 2 * r) {
            side(right_t, right_b);
            arc(right_b, bottom_r, left_b);
            side(left_b, left_t);
            arc(left_t, top_l, right_t);
        } else {
            arc(top_r, {hi.x - k, lo.y + k}, right_t);
            side(right_t, right_b);
            arc(right_b, {hi.x - k, hi.y - k}, bottom_r);
            side(bottom_r, bottom_l);
            arc(bottom_l, {lo.x + k, hi.y - k}, left_b);
            side(left_b, left_t);
            arc(left_t, {lo.x + k, lo.y + k}, top_l);
        }
        if (solid) b_.edge_areas.push_back({item, Polygon({std::move(ring)}), {}, 0});
    }

    // An outline graphic (gr_* or fp_* on Edge.Cuts), placed.
    void add_outline(const SNode& n, const Placement& place) {
        const std::string h = n.head().substr(3);  // gr_ or fp_
        int item = next_edge_item_;
        const bool solid = fill_kind(n, h, stroke_width(n), true) == OutlineGraphic::Fill::Solid;
        const auto add_area = [&](std::vector<Vec> ring) {
            if (solid && ring.size() > 2) b_.edge_areas.push_back({item, Polygon({std::move(ring)}), {}, 0});
        };
        if (h == "line") {
            add_edge(n, item, place(point(req(n, "start"))), place(point(req(n, "end"))));
        } else if (h == "arc") {
            if (!n.find("mid")) {
                b_.incomplete_geometry = true;
                notes_.add("outline arc in the pre-KiCad-6 format (no mid point) skipped: checks against the board outline are not complete", n.line);
                ++b_.skipped_items;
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
            if (solid) b_.edge_areas.push_back({item, {}, a.c, a.r});
        } else if (h == "rect") {
            const Vec a = point(req(n, "start")), b = point(req(n, "end"));
            const Vec lo{std::min(a.x, b.x), std::min(a.y, b.y)}, hi{std::max(a.x, b.x), std::max(a.y, b.y)};
            const SNode* radius = n.find("radius");
            // KiCad limits the radius to half the short side.
            const double r = radius ? std::clamp(coord(*radius, 1), 0.0, std::floor(std::min(hi.x - lo.x, hi.y - lo.y) / 2)) : 0;
            if (r > 0) {
                add_round_rect(n, item, lo, hi, r, place, solid);
            } else {
                const Vec pts[] = {place(a), place({b.x, a.y}), place(b), place({a.x, b.y}), place(a)};
                for (int i = 0; i < 4; ++i) add_edge(n, item, pts[i], pts[i + 1]);
                add_area({pts[0], pts[1], pts[2], pts[3]});
            }
        } else if (h == "poly") {  // straight runs between points, arcs where given; closed
            Vec first{}, last{};
            std::vector<Vec> ring;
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
                    ring.push_back(v);
                    last = v;
                    any = true;
                } else if (p.head() == "arc") {
                    Vec s = place(point(req(p, "start"))), m = place(point(req(p, "mid"))), e = place(point(req(p, "end")));
                    if (!any) first = s;
                    else if (last.x != s.x || last.y != s.y) add_edge(n, item, last, s);
                    add_edge_arc(n, item, s, m, e);
                    append_arc_points(ring, s, m, e);
                    ++pieces;
                    last = e;
                    any = true;
                }
            }
            if (pieces == 0) {
                notes_.add("outline polygon with fewer than two points skipped", n.line);
                ++b_.skipped_items;
            }
            if (pieces > 0 && (last.x != first.x || last.y != first.y)) add_edge(n, item, last, first);
            add_area(std::move(ring));
        } else {
            // Without this piece, no check against the outline can show that the board is clean.
            b_.incomplete_geometry = true;
            notes_.add("outline graphic '" + n.head() + "' skipped: checks against the board outline are not complete", n.line);
            ++b_.skipped_items;
            return;
        }
        ++next_edge_item_;
        ++b_.edge_items;
    }

    // ---- footprints ----

    // Width of a graphic: (width w) or (stroke (width w) ...).
    static double stroke_width(const SNode& n) {
        if (const SNode* w = n.find("width")) return size_of(*w);
        if (const SNode* st = n.find("stroke"))
            if (const SNode* w = st->find("width")) return size_of(*w);
        return 0;
    }

    // KiCad's fill flag, with its legacy defaults for graphics that don't give one.
    static OutlineGraphic::Fill fill_kind(const SNode& n, std::string_view shape, double width, bool edge_cuts) {
        using F = OutlineGraphic::Fill;
        if (const SNode* f = n.find("fill")) {
            for (std::size_t i = 1; i < f->size(); ++i) {
                const SNode& a = f->items[i];
                const std::string& v = a.is_list ? a.head() : a.atom;
                if (v == "yes" || v == "solid") return F::Solid;
                if (v == "hatch" || v == "reverse_hatch" || v == "cross_hatch") return F::Hatch;
                if (v == "no" || v == "none") return F::None;
            }
            return F::None;
        }
        if (width == 0 && (shape == "rect" || shape == "circle")) return F::Solid;
        return shape == "poly" && !edge_cuts ? F::Solid : F::None;
    }
    static bool fill_of(const SNode& n, std::string_view shape, double width, bool edge_cuts) {
        return fill_kind(n, shape, width, edge_cuts) != OutlineGraphic::Fill::None;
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
                b_.incomplete_geometry = true;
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
            const auto& pts = req(n, "pts").items;
            g.pts.reserve(pts.size());
            for (const auto& p : pts) {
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

    // The copper layers a (layers ...) list names, as a bit mask of layer indices. Those of
    // disabled layers go to `disabled`.
    std::uint64_t layer_mask(const SNode* layers, std::uint64_t& disabled) const {
        std::uint64_t m = 0;
        if (!layers) return m;
        const std::size_t n = std::min<std::size_t>(b_.copper_layers.size(), 64);
        const std::uint64_t all_disabled = ((std::uint64_t{1} << b_.disabled_layers.size()) - 1) << (n & 63);
        for (std::size_t i = 1; i < layers->size(); ++i) {
            if (layers->items[i].is_list) continue;
            const std::string& name = layers->items[i].atom;
            if (name == "*.Cu") {
                for (std::size_t l = 0; l < n; ++l) m |= std::uint64_t{1} << l;
                disabled |= all_disabled;
            } else if (name == "*In.Cu") {
                disabled |= all_disabled;
                for (std::size_t l = 1; l + 1 < n; ++l) m |= std::uint64_t{1} << l;
            } else if (name == "F&B.Cu") {
                m |= 1u;
                if (n > 1) m |= std::uint64_t{1} << (n - 1);
            } else {
                int l = b_.layer_index(name);
                if (l >= 0 && l < 64) (b_.disabled(l) ? disabled : m) |= std::uint64_t{1} << l;
            }
        }
        return m;
    }

    std::uint64_t layer_mask(const SNode* layers) const {
        std::uint64_t ignored = 0;
        return layer_mask(layers, ignored);
    }

    // The inner layers a (layers ...) list names that this board doesn't have (Zone::absent_inner).
    static constexpr std::uint32_t kInnerLayerBits = 0x7FFFFFFEu;  // In1.Cu to In30.Cu: bits 1 to 30
    std::uint32_t board_inner_ = 0;  // those that the board has (and bit 0, F.Cu)
    std::uint32_t absent_inner(const SNode* layers) const {
        std::uint32_t m = 0;
        if (!layers) return m;
        for (std::size_t i = 1; i < layers->size(); ++i) {
            if (layers->items[i].is_list) continue;
            const std::string& name = layers->items[i].atom;
            int key = 0;
            if (name == "*.Cu" || name == "*In.Cu") m |= ~board_inner_ & kInnerLayerBits;
            else if (copper_order_key(name, key) && key <= 30) m |= (1u << key) & ~board_inner_ & kInnerLayerBits;
        }
        return m;
    }

    // The layers of a (layers ...) list that aren't copper. KiCad writes some in groups: "*.Mask",
    // "F&B.SilkS".
    void add_tech_layers(const SNode& layers, std::vector<int>& out) {
        auto add = [&](const std::string& name) {
            const int l = b_.tech_index(name);
            if (std::find(out.begin(), out.end(), l) == out.end()) out.push_back(l);
        };
        for (std::size_t i = 1; i < layers.size(); ++i) {
            if (layers.items[i].is_list) continue;
            const std::string& name = layers.items[i].atom;
            int key = 0;
            if (copper_order_key(name, key) || (name.size() > 3 && name.compare(name.size() - 3, 3, ".Cu") == 0)) continue;
            const std::size_t group = name.rfind("*.", 0) == 0 ? 1 : name.rfind("F&B.", 0) == 0 ? 3 : 0;
            if (group) {
                add("F" + name.substr(group));
                add("B" + name.substr(group));
            } else {
                add(name);
            }
        }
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

    // One graphic as a pad primitive, in the frame of the file. False: not read, or read as
    // several (`chain`: the segments of a curve). `where` starts the notes.
    bool read_graphic(const SNode& c, const std::string& where, PadPrimitive& p, std::vector<PadPrimitive>& chain) {
        const std::string& h = c.head();
        const std::string shape = h.size() > 3 ? h.substr(3) : h;
        p.width = stroke_width(c);
        p.filled = fill_of(c, shape, p.width, false);
        if (shape == "line" || shape == "vector") {
            p.kind = PadPrimitive::Kind::Line;
            p.a = point(req(c, "start"));
            p.b = point(req(c, "end"));
        } else if (shape == "arc") {
            if (!c.find("mid")) {
                notes_.add(where + " arc in the pre-KiCad-6 format skipped", c.line);
                return false;
            }
            p.kind = PadPrimitive::Kind::Arc;
            p.a = point(req(c, "start"));
            p.mid = point(req(c, "mid"));
            p.b = point(req(c, "end"));
            check_arc_ends(c, p.a, p.mid, p.b);
        } else if (shape == "circle") {
            p.kind = PadPrimitive::Kind::Circle;
            p.a = point(req(c, "center"));
            p.b = point(req(c, "end"));
        } else if (shape == "rect" || shape == "bbox") {
            p.kind = PadPrimitive::Kind::Rect;
            p.a = point(req(c, "start"));
            p.b = point(req(c, "end"));
            if (const SNode* r = c.find("radius"); r && r->size() > 1 && size_of(*r) > 0) {
                p.approximate = true;
                notes_.add(where + " rectangle with rounded corners read with square corners", c.line);
            }
        } else if (shape == "poly" || shape == "curve") {
            p.kind = PadPrimitive::Kind::Poly;
            bool arcs = false;
            for (const auto& q : req(c, "pts").items) {
                if (!q.is_list) continue;
                if (q.head() == "xy") {
                    p.pts.push_back(point(q));
                    p.chords.push_back(p.pts.back());
                } else if (q.head() == "arc") {
                    const Vec s = point(req(q, "start")), m = point(req(q, "mid")), e = point(req(q, "end"));
                    append_arc_points(p.pts, s, m, e);
                    kicad_poly::append_arc(p.chords, s, m, e);
                    arcs = true;
                    notes_.add("arc in a " + where + " polygon read as short chords", q.line);
                }
            }
            if (!arcs) p.chords.clear();
            if (shape == "curve") {
                // A Bezier: KiCad's DRC uses it as a chain of segments; read as its control polygon's chords.
                notes_.add(where + " Bezier curve read as its control points", c.line);
                for (std::size_t i = 0; i + 1 < p.pts.size(); ++i) {
                    PadPrimitive l;
                    l.kind = PadPrimitive::Kind::Line;
                    l.a = p.pts[i];
                    l.b = p.pts[i + 1];
                    l.width = p.width;
                    l.approximate = true;
                    chain.push_back(l);
                }
                return false;
            }
        } else {
            notes_.add(where + (where == "custom pad" ? " primitive '" : " graphic '") + h + "' skipped", c.line);
            return false;
        }
        // KiCad: only filled shapes may have no width.
        if (p.width <= 0 && !p.filled) p.width = to_nm(0.1);
        return true;
    }

    // Adds to the primitives there are: a padstack's F.Cu entry can add to the pad's own.
    void read_primitives(const SNode& prims, PadGeom& g) {
        for (const auto& c : prims.items) {
            if (!c.is_list) continue;
            PadPrimitive p;
            p.proxy = c.head() == "gr_bbox" || c.head() == "gr_vector";  // not copper
            if (c.head() == "gr_arc" && !c.find("mid")) b_.incomplete_geometry = true;
            if (read_graphic(c, "custom pad", p, g.primitives)) g.primitives.push_back(std::move(p));
        }
    }

    // Copper drawn in a net-tie footprint: kept for the net-tie check, in board coordinates.
    // False: not read exactly.
    bool read_net_tie_copper(const SNode& c, std::uint64_t layers, const Placement& place) {
        NetTieCopper t;
        std::vector<PadPrimitive> chain;
        const bool whole = read_graphic(c, "net-tie copper", t.shape, chain);
        if (!whole && chain.empty()) return false;
        t.kind = c.head();
        t.layers = layers;
        t.net = net_of(c);
        t.uuid = uuid_of(c);
        t.line = c.line;
        const bool exact = whole && !t.shape.approximate;
        if (chain.empty()) chain.push_back(std::move(t.shape));
        for (PadPrimitive& p : chain) {
            if (p.kind == PadPrimitive::Kind::Arc && !kicad_poly::shape_arc(p.a, p.mid, p.b)) p.kind = PadPrimitive::Kind::Line;
            if (p.kind == PadPrimitive::Kind::Rect && std::fmod(place.angle, 90.0) != 0) {  // KiCad does this too
                p.kind = PadPrimitive::Kind::Poly;
                p.pts = {p.a, {p.b.x, p.a.y}, p.b, {p.a.x, p.b.y}};
            }
            p.a = place(p.a);
            p.b = place(p.b);
            p.mid = place(p.mid);
            for (Vec& v : p.pts) v = place(v);
            for (Vec& v : p.chords) v = place(v);
            t.shape = std::move(p);
            b_.net_tie_copper.push_back(t);
        }
        return exact;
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
        if (h == "size") g.size = {std::max(0.0, coord(c, 1)), std::max(0.0, coord(c, c.size() > 2 ? 2 : 1))};  // KiCad: negative is 0
        else if (h == "rect_delta") g.delta = point(c);
        else if (h == "roundrect_rratio") g.rratio = ratio_of(c);
        else if (h == "chamfer_ratio") {
            g.chamfer_ratio = c.number_at(1);  // KiCad doesn't limit this one
            if (g.chamfer_ratio > 0) g.shape = PadShapeKind::ChamferedRect;
        } else if (h == "chamfer") {
            g.chamfers = chamfer_flags(c);
            if (g.chamfers) g.shape = PadShapeKind::ChamferedRect;
        } else if (h == "options") read_pad_options(c, g, pad);
        else if (h == "primitives") read_primitives(c, g);
    }

    SimpleFields direct(const SNode& n) const {
        SimpleFields fields(text_.substr(n.raw_begin, n.raw_end - n.raw_begin));
        const bool valid = n.head() == "pad" ? fields.pad() : fields.header(n.head());
        if (!valid) throw ParseError("invalid footprint field", n.line);
        return fields;
    }

    void read_simple_pad(const SNode& n, Footprint& fp, const Placement& place, int fp_index, bool usable) {
        const auto fields = direct(n);
        Pad pad;
        pad.footprint = fp_index;
        pad.number = fields.number;
        pad.at = place(fields.at);
        pad.angle = fields.angle;
        const int layer = b_.copper_index(fields.layer);
        if (layer >= 0 && layer < 64) pad.layers = std::uint64_t{1} << layer;
        pad.layer_flags = fields.layer_flags;
        pad.can_have_number = true;
        if (!fields.net.empty()) {
            const auto start = text_.data() + n.raw_begin;
            const int line = n.line + static_cast<int>(std::count(start, fields.net.data(), '\n'));
            pad.net = net_value(std::string(fields.net), fields.quoted_net, line);
        }
        pad.free = fields.pin == "free";
        pad.no_connect = fields.pin.find("no_connect") != std::string_view::npos;
        pad.uuid = fields.value;
        pad.line = n.line;
        if (!usable) return;
        PadGeom g;
        g.shape = shape_kind(std::string(fields.shape), n.line);
        g.size = fields.size;
        if (g.size.x <= 0 || g.size.y <= 0) g.size = {1000, 1000};  // KiCad makes such a pad 1 um
        g.rratio = std::clamp(fields.ratio, 0.0, 0.5);
        finish_pad(n, fp, pad, std::move(g));
    }

    void read_pad(const SNode& n, Footprint& fp, const Placement& place, int fp_index, bool usable) {
        if (n.skipped) return read_simple_pad(n, fp, place, fp_index, usable);
        Pad pad;
        pad.footprint = fp_index;
        if (n.size() > 1 && !n.items[1].is_list) pad.number = n.items[1].atom;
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
        // KiCad: a pad without a drill keeps one of 1 nm when plated, of 30 mil when not.
        if (pad.attr == PadAttr::PTH) pad.drill = {1, 1};
        else if (pad.attr == PadAttr::NPTH) pad.drill = {762000, 762000};
        PadStack stack;
        bool has_layers = false;
        for (const auto& c : n.items) {
            if (!c.is_list) continue;
            const std::string& h = c.head();
            if (h == "drill") {
                Vec d = pad.drill;  // (drill oval) or (drill (offset ...)) alone doesn't change the size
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
                        d.x = d.y = coord(c, i);  // may be 0 or negative: no hole
                        have_w = true;
                    } else {
                        d.y = coord(c, i);
                    }
                }
                pad.drill = (pad.attr == PadAttr::SMD || pad.attr == PadAttr::Connector) ? Vec{} : d;
            } else if (h == "layers") {
                has_layers = true;
                pad.disabled = 0;
                pad.layers = layer_mask(&c, pad.disabled);
                pad.absent_inner = absent_inner(&c);
                pad.layer_flags = layer_flags(c);
            } else if (h == "net") {
                pad.net = net_of(n);
            } else if (h == "clearance") {
                double v = coord(c, 1);  // may be negative
                if (!(version_ <= 20240201 && v == 0)) pad.clearance = v;  // pre-9.0: 0 meant inherit
            } else if (h == "solder_mask_margin") {
                pad.mask_margin = coord(c, 1);
            } else if (h == "solder_paste_margin") {
                pad.paste_margin = coord(c, 1);
            } else if (h == "solder_paste_margin_ratio") {
                pad.paste_ratio = c.number_at(1);
            } else if (h == "padstack") {
                read_padstack(c, g, pad, stack);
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
                    if (c.items[i].atom == "none") pad.fab_property = 0;
                    pad.castellated = pad.fab_property == 6;
                }
            } else if (h == "pintype") {
                pad.free = c.size() > 1 && !c.items[1].is_list && c.items[1].atom == "free";
                pad.no_connect = c.size() > 1 && !c.items[1].is_list && c.items[1].atom.find("no_connect") != std::string::npos;
            } else if (h == "backdrill" || h == "tertiary_drill" || h == "front_post_machining" || h == "back_post_machining") {
                notes_.add("pad " + h + " ignored", c.line);
            } else {
                read_shape_field(c, g, &pad);
            }
        }
        // Without a layer list KiCad keeps the constructor mask. SetAttribute trims
        // the copper to B.Cu for SMD and connector pads but keeps both mask layers.
        if (!has_layers) {
            pad.layer_flags = Pad::kFrontMask | Pad::kBackMask | Pad::kBackCu;
            if (pad.attr == PadAttr::SMD || pad.attr == PadAttr::Connector) {
                const int back = b_.copper_index("B.Cu");
                if (back >= 0 && back < 64) pad.layers = std::uint64_t{1} << back;
            } else {
                pad.layer_flags |= Pad::kFrontCu | Pad::kInnerCu;
                for (std::size_t l = 0; l < std::min<std::size_t>(b_.copper_layers.size(), 64); ++l) pad.layers |= std::uint64_t{1} << l;
            }
        }
        // PAD::CanHaveNumber runs before KiCad adds the board's copper layers to a plated pad.
        if (pad.attr == PadAttr::NPTH || !pad.has_copper_layer()) pad.number.clear();
        pad.can_have_number = pad.attr == PadAttr::PTH || (pad.has_copper_layer() && pad.attr != PadAttr::NPTH);
        // KiCad (FixUpPadsForBoard): a plated hole's pad is on every copper layer of the board,
        // unless the footprint has its own layer list.
        if (pad.attr == PadAttr::PTH && !fp.own_stackup) {
            for (std::size_t l = 0; l < std::min<std::size_t>(b_.copper_layers.size(), 64); ++l) pad.layers |= std::uint64_t{1} << l;
            pad.layer_flags |= Pad::kFrontCu | Pad::kBackCu;
        }
        if (g.size.x <= 0 || g.size.y <= 0) g.size = {1000, 1000};  // KiCad makes such a pad 1 um
        pad.uuid = uuid_of(n);
        pad.line = n.line;
        if (!usable) return;

        finish_pad(n, fp, pad, std::move(g), &stack);
    }

    // A padstack's own shapes by layer: 1 is B.Cu, k + 1 is In<k>.Cu, in KiCad's layer order.
    // F.Cu's is the pad's own shape.
    struct PadStack {
        enum class Mode { Normal, FrontInnerBack, Custom } mode = Mode::Normal;
        std::map<int, PadGeom> entries;
    };
    static constexpr int kInnerEntry = 2;  // "Inner" is the same layer as In1.Cu, as in KiCad

    void finish_pad(const SNode& n, Footprint& fp, Pad& pad, PadGeom g, PadStack* stack = nullptr) {
        // Copper: the main shape on every layer, or a padstack's per-layer shapes.
        pad.geoms.push_back(std::move(g));
        if (stack && stack->mode != PadStack::Mode::Normal) stack_layers(*stack, pad);
        pad.copper.reserve(pad.geoms.size());
        for (const auto& pg : pad.geoms) {
            pad.copper.push_back(build_pad_copper(pg, pad.at, pad.angle));
            if (pad.copper.back().large_arc) note_large_arc(n);
        }
        if (pad.has_hole()) pad.hole = build_pad_hole(pad.drill, pad.oblong, pad.at, pad.angle);
        if (pad.layers == 0 && pad.attr != PadAttr::NPTH)
            notes_.add("pad on no copper layer of this board", n.line);
        ++fp.pad_count;
        b_.pads.push_back(std::move(pad));
    }

    static bool names_copper(std::string_view layer) { return layer.size() >= 3 && layer.substr(layer.size() - 3) == ".Cu"; }

    // The layers a pad's (layers ...) list names that KiCad's pad checks ask about. An inner
    // layer counts even when the board doesn't have it.
    unsigned layer_flags(const SNode& layers) const {
        static constexpr std::pair<std::string_view, unsigned> kNames[] = {
            {"*.Cu", Pad::kFrontCu | Pad::kBackCu | Pad::kInnerCu}, {"F&B.Cu", Pad::kFrontCu | Pad::kBackCu}, {"*In.Cu", Pad::kInnerCu},
            {"F.Cu", Pad::kFrontCu}, {"B.Cu", Pad::kBackCu},
            {"*.Mask", Pad::kFrontMask | Pad::kBackMask}, {"F.Mask", Pad::kFrontMask}, {"B.Mask", Pad::kBackMask},
            {"*.Paste", Pad::kFrontPaste | Pad::kBackPaste}, {"F.Paste", Pad::kFrontPaste}, {"B.Paste", Pad::kBackPaste}};
        unsigned f = 0;
        for (std::size_t i = 1; i < layers.size(); ++i) {
            if (layers.items[i].is_list) continue;
            const std::string& name = layers.items[i].atom;
            const auto* known = std::find_if(std::begin(kNames), std::end(kNames), [&](const auto& k) { return k.first == name; });
            if (known != std::end(kNames)) {
                f |= known->second;
            } else if (stack_key(name) > 0) {
                f |= Pad::kInnerCu;
            }
        }
        return f;
    }

    // The entry of a copper layer: 0 for F.Cu, -1 for a name that is no copper layer.
    static int stack_key(std::string_view name) {
        int key = 0;
        if (name == "F.Cu") return 0;
        if (name == "B.Cu") return 1;
        return copper_order_key(name, key) ? key + 1 : -1;
    }

    // (padstack (mode front_inner_back|custom) (layer "Inner"|name ...)...). A layer starts from
    // KiCad's defaults (a round pad of size 0 with a rectangular anchor), not from the pad's own
    // shape; "F.Cu" changes the pad's own shape.
    void read_padstack(const SNode& ps, PadGeom& own, Pad& pad, PadStack& out) {
        if (const SNode* mode = ps.find("mode"); mode && mode->size() > 1)
            out.mode = mode->atom_at(1) == "front_inner_back" ? PadStack::Mode::FrontInnerBack : PadStack::Mode::Custom;
        for (const SNode* l : ps.find_all("layer")) {
            if (l->size() < 2) continue;
            const std::string& name = l->atom_at(1);
            int key = name == "Inner" ? kInnerEntry : stack_key(name);
            if (key < 0) {  // KiCad doesn't open such a file
                notes_.add("padstack layer '" + name + "' is not a copper layer: skipped", l->line);
                continue;
            }
            if (out.mode == PadStack::Mode::Normal) key = 0;
            else if (out.mode == PadStack::Mode::FrontInnerBack && key > 1) key = kInnerEntry;
            if (key > 0 && !out.entries.count(key)) out.entries[key].anchor = PadShapeKind::Rect;
            PadGeom& g = key == 0 ? own : out.entries[key];
            g.offset = {};
            g.delta = {};
            for (const auto& c : l->items) {
                if (!c.is_list) continue;
                if (c.head() == "shape" && c.size() > 1) {
                    g.shape = shape_kind(c.atom_at(1), c.line);
                } else if (c.head() == "offset") {
                    g.offset = point(c);
                } else if (c.head() == "clearance") {
                    if (key == 0) pad.clearance = coord(c, 1);  // KiCad doesn't use the other layers'
                } else {
                    read_shape_field(c, g, nullptr);
                }
            }
        }
        if (out.entries.size() > 254) throw ParseError("padstack with too many layers", ps.line);
    }

    // Gives the pad its padstack's shapes: which one each copper layer has, and those that
    // KiCad's pad checks look at.
    void stack_layers(PadStack& stack, Pad& pad) {
        const int n = static_cast<int>(b_.copper_layers.size());
        const bool fib = stack.mode == PadStack::Mode::FrontInnerBack;
        std::map<int, std::uint8_t> index;  // entry key -> index into geoms
        for (auto& [key, g] : stack.entries) {
            index[key] = static_cast<std::uint8_t>(pad.geoms.size());
            pad.geoms.push_back(std::move(g));
        }
        auto shape_of = [&](int key) -> std::uint8_t {
            if (key == 0) return 0;  // F.Cu: the pad's own shape
            if (auto it = index.find(key); it != index.end()) return it->second;
            // Front, inner and back: a missing back is the inner shape, a missing inner the front.
            if (auto it = index.find(kInnerEntry); fib && it != index.end()) return it->second;
            return 0;
        };
        pad.layer_shape.assign(static_cast<std::size_t>(n), 0);
        for (int l = 1; l < n; ++l) {
            const int key = stack_key(b_.copper_layers[static_cast<std::size_t>(l)]);
            pad.layer_shape[static_cast<std::size_t>(l)] = shape_of(fib && key > 1 ? kInnerEntry : key);
        }
        auto check = [&](int key) {
            int layer = Pad::kNotOnBoard;
            for (int l = 0; l < n; ++l)
                if (stack_key(b_.copper_layers[static_cast<std::size_t>(l)]) == key) layer = l;
            pad.checked_shapes.push_back(shape_of(key));
            pad.checked_layers.push_back(layer);
        };
        check(0);
        if (fib) {
            check(kInnerEntry);
            check(1);
        } else {
            for (const auto& entry : index) check(entry.first);
        }
    }

    // ---- zones ----

    // The points of a (pts (xy x y) ...) list in the raw text, quickly: fills are most of the
    // coordinates in a large board.
    static void raw_points(std::string_view raw, int line, std::vector<Vec>& out) {
        std::size_t at = raw.find("(pts");
        if (at == std::string_view::npos) return;
        std::size_t count = 0;
        for (auto p = at; (p = raw.find("(xy", p)) != std::string_view::npos; p += 3) ++count;
        out.reserve(count);
        for (;;) {
            at = raw.find("(xy", at);
            if (at == std::string_view::npos) break;
            at += 3;
            double v[2];
            for (double& d : v) {
                while (at < raw.size() && (raw[at] == ' ' || raw[at] == '\t' || raw[at] == '\n' || raw[at] == '\r')) ++at;
                std::size_t end = at;
                while (end < raw.size() && raw[end] != ' ' && raw[end] != ')' && raw[end] != '\t' && raw[end] != '\n' && raw[end] != '\r') ++end;
                if (parse_coord(raw.substr(at, end - at), d) != CoordStatus::Ok)
                    throw ParseError("filled_polygon: bad coordinate", line);
                at = end;
            }
            out.push_back({v[0], v[1]});
        }
    }

    // The layer of a filled_polygon in the raw text, or -1.
    int raw_layer(std::string_view raw) const {
        std::size_t at = raw.find("(layer");
        if (at == std::string_view::npos) return -1;
        std::size_t q = raw.find('"', at);
        std::size_t close = raw.find(')', at);
        if (q == std::string_view::npos || q > close) {  // unquoted
            std::size_t b = at + 6;
            while (b < raw.size() && raw[b] == ' ') ++b;
            return b_.layer_index(raw.substr(b, close - b));
        }
        std::size_t e = raw.find('"', q + 1);
        if (e == std::string_view::npos) return -1;
        return b_.layer_index(raw.substr(q + 1, e - q - 1));
    }

    // True if a filled_polygon names its layer, known or not.
    bool has_layer(const SNode& fill) const {
        return fill.skipped ? text_.substr(fill.raw_begin, fill.raw_end - fill.raw_begin).find("(layer") != std::string_view::npos
                            : fill.find("layer") != nullptr;
    }

    struct FillPoints {
        int layer = -1;
        std::vector<Vec> ring;
    };

    FillPoints read_fill(const SNode& c, int default_layer = -1) const {
        FillPoints points;
        auto& [layer, ring] = points;
        if (c.skipped) {
            const auto raw = text_.substr(c.raw_begin, c.raw_end - c.raw_begin);
            layer = raw_layer(raw);
            raw_points(raw, c.line, ring);
        } else {
            if (const SNode* l = c.find("layer"); l && l->size() > 1) layer = b_.layer_index(l->atom_at(1));
            if (const SNode* pts = c.find("pts")) {
                ring.reserve(pts->size());
                for (const auto& p : pts->items)
                    if (p.is_list && p.head() == "xy") ring.push_back(point(p));
            }
        }
        if (layer < 0 && default_layer >= 0 && !has_layer(c)) layer = default_layer;  // KiCad 5: the zone's layer
        return points;
    }

    struct PendingFill {
        const SNode* node;
        int default_layer = -1;
        FillPoints fill;
        std::exception_ptr error;
    };
    std::vector<PendingFill> fills_;
    std::size_t next_fill_ = 0;

    std::vector<PolygonJob> polygons_;

    // Parse the raw coordinates in parallel. Report errors in file order,
    // before we release the tree and build the polygon indexes.
    void prepare_fills(const SNode& root, unsigned threads) {
        StageTimer timer(times_, Stage::ReadFills);
        for (const auto& zone : root.items) {
            if (!zone.is_list || zone.head() != "zone") continue;
            std::uint64_t zl = 0;
            if (const SNode* l = zone.find("layer")) zl = layer_mask(l);
            if (const SNode* l = zone.find("layers")) zl |= layer_mask(l);
            const int fallback = zl ? static_cast<int>(std::countr_zero(zl)) : -1;
            for (const auto& c : zone.items)
                if (c.skipped && c.head() == "filled_polygon") fills_.push_back({&c, fallback, {}, {}});
        }
        if (fills_.size() < 2) {
            fills_.clear();
            return;
        }
        for_fills(fills_.size(), threads, [&](std::size_t i) {
            auto& job = fills_[i];
            try {
                job.fill = read_fill(*job.node, job.default_layer);
            } catch (const ParseError&) {
                job.error = std::current_exception();
            }
        });
    }

    void read_zone(const SNode& n, int footprint, const Placement& place) {
        Zone z;
        z.footprint = footprint;
        z.line = n.line;
        z.uuid = uuid_of(n);
        z.net = net_of(n);
        // KiCad: when the name and the number are different, the name is correct. KiCad 10.0.9 does
        // not convert an old overbar here (T_net_name in parseZONE), as it does in the net table.
        // Thus a zone on "~A~" has a net of its own, and not "~{A}". Do not use new_overbar.
        if (const SNode* nn = n.find("net_name"); nn && nn->size() > 1 && !nn->items[1].is_list && !nn->items[1].atom.empty())
            z.net = b_.net_id(nn->items[1].atom);
        std::uint64_t disabled = 0;
        if (const SNode* l = n.find("layer")) z.layers = layer_mask(l, disabled);
        if (const SNode* l = n.find("layers")) z.layers |= layer_mask(l, disabled);
        for (const char* key : {"layer", "layers"})
            if (const SNode* l = n.find(key)) add_tech_layers(*l, z.tech_layers);
        // KiCad takes a board zone off its disabled layers, unless it has no other layers.
        if (footprint >= 0 || (!z.layers && z.tech_layers.empty())) z.layers |= disabled;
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
        if (const SNode* a = n.find("attr"); a && a->find("teardrop")) z.teardrop = true;
        if (const SNode* f = n.find("fill"))
            for (std::size_t i = 1; i < f->size(); ++i)
                if (!f->items[i].is_list && f->items[i].atom == "yes") z.filled = true;
        // KiCad 5 drew a fill with a line of the minimum width around it. Before 20250210, KiCad
        // makes each fill larger by half that width, unless the file has (filled_areas_thickness no).
        const SNode* thickness = n.find("filled_areas_thickness");
        const SNode* min_width = n.find("min_thickness");
        z.thick_outline = version_ < 20250210 && !z.rule_area && !(thickness && !flag(thickness)) && !(min_width && size_of(*min_width) == 0);
        for (const auto& poly : n.items) {
            if (!poly.is_list || poly.head() != "polygon") continue;
            std::vector<Vec> ring;
            if (const SNode* pts = poly.find("pts")) {
                ring.reserve(pts->size());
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
            }
            if (!ring.empty()) z.outline.push_back(std::move(ring));
        }
        StageTimer fill_timer(times_, Stage::ReadFills);
        // Fills: built nodes (footprint zones), or skipped ones read from the raw text. A
        // footprint's zone fill is in board coordinates already, like its outline in files
        // before KiCad 11.
        for (const auto& c : n.items) {
            if (!c.is_list || c.head() != "filled_polygon") continue;
            FillPoints points;
            if (next_fill_ < fills_.size() && fills_[next_fill_].node == &c) {
                auto& job = fills_[next_fill_++];
                if (job.error) std::rethrow_exception(job.error);
                points = std::move(job.fill);
            } else {
                const int fallback = z.layers ? static_cast<int>(std::countr_zero(z.layers)) : -1;
                points = read_fill(c, fallback);
            }
            if (points.layer < 0 || points.ring.size() < 3 || (b_.disabled(points.layer) && !(z.layers >> points.layer & 1u))) continue;
            polygons_.push_back({b_.zones.size(), z.fills.size(), std::move(points.ring)});
            z.fills.push_back({points.layer, {}});
        }
        fill_timer.stop();
        if (n.find("fill_segments")) {
            b_.incomplete_geometry = true;
            notes_.add("zone filled with segments (pre-KiCad-6) not checked", n.line);
        }
        if (z.thick_outline && !z.fills.empty()) {
            b_.incomplete_geometry = true;
            notes_.add("zone fill drawn with a thick outline (pre-KiCad-6) read without it", n.line);
        }
        b_.zones.push_back(std::move(z));
    }

    // Where the text is in a (property name "text" ...) or (fp_text kind [locked] "text" ...).
    static std::size_t text_index(const SNode& c) {
        const bool locked = c.head() == "fp_text" && c.size() > 3 && !c.items[2].is_list && !c.items[2].quoted &&
                            c.items[2].atom == "locked" && !c.items[3].is_list;
        return locked ? 3 : 2;
    }

    // A footprint's (property "name" "text" ...) or (fp_text kind "text" ...), as KiCad makes
    // fields of them. `count`: how many fields the footprint has.
    void read_field(const SNode& c, Footprint& fp, std::size_t& count) {
        const std::string& kind = c.atom_at(1);
        const bool legacy = c.head() == "fp_text";
        std::string text = c.atom_at(text_index(c));
        if (legacy) {
            replace_all(text, "%V", "${VALUE}");
            replace_all(text, "%R", "${REFERENCE}");
        }
        if (version_ < 20210606 && c.find("effects")) text = new_overbar_notation(text);
        auto set = [&](const std::string& name) {
            if (fp.fields.insert_or_assign(name, std::move(text)).second) ++count;
        };
        if (legacy) {
            if (kind == "reference") fp.reference = std::move(text);
            else if (kind == "value") fp.value = std::move(text);
            else if (hidden(c)) set("Field" + std::to_string(count));  // KiCad has no hidden text now: a field
            return;
        }
        if (version_ < 20230620) {  // properties that were not fields
            if (kind == "ki_keywords" || kind == "ki_locked" || kind == "Sheetfile" || kind == "Sheet file" ||
                kind == "Sheetname" || kind == "Sheet name")
                return;
            if (kind == "ki_description") {
                fp.fields["Description"] = std::move(text);
                return;
            }
        }
        if (kind == "ki_fp_filters" || kind == "Footprint") return;
        if (kind == "Reference") fp.reference = std::move(text);
        else if (kind == "Value") fp.value = std::move(text);
        else set(kind);
    }

    static void replace_all(std::string& s, std::string_view from, std::string_view to) {
        for (std::size_t p = s.find(from); p != std::string::npos; p = s.find(from, p + to.size())) s.replace(p, from.size(), to);
    }

    // Whether KiCad makes a (property ...) an item of the footprint: some names only carry data.
    bool is_field(const SNode& c) const {
        const std::string name = c.size() > 1 && !c.items[1].is_list ? c.items[1].atom : std::string();
        if (name == "Footprint" || name == "ki_fp_filters") return false;
        if (version_ >= 20230620) return true;
        for (std::string_view old : {"ki_keywords", "ki_locked", "ki_description", "Sheetfile", "Sheet file", "Sheetname", "Sheet name"})
            if (name == old) return false;
        return true;
    }

    void read_footprint(const SNode& n) {
        Footprint fp;
        fp.line = n.line;
        if (n.size() > 1 && !n.items[1].is_list) fp.lib_id = n.items[1].atom;
        if (const auto* id = n.find("uuid"); id && id->skipped) fp.uuid = direct(*id).value;
        else fp.uuid = uuid_of(n);
        bool usable = true;
        if (const SNode* at = n.find("at")) {
            if (at->skipped) {
                const auto fields = direct(*at);
                fp.at = fields.at;
                fp.angle = fields.angle;
            } else {
                fp.at = point(*at);
                if (at->size() > 3 && !at->items[3].is_list) fp.angle = at->number_at(3);
            }
        }
        // A model's scale is independent of the copper. Inspect only direct
        // footprint children and the scale inside a single placement transform.
        const SNode* transform = nullptr;
        for (const auto& field : n.items) {
            if (!field.is_list) continue;
            if (field.head() == "scale") usable = false;
            if (field.head() != "transform") continue;
            if (transform) usable = false;
            transform = &field;
        }
        if (usable && transform) {
            if (const SNode* t = transform->find("translate")) fp.at = point(*t);
            if (const SNode* r = transform->find("rotate")) fp.angle = r->number_at(1);
            bool has_scale = false;
            for (const auto& sc : transform->items) {
                if (!sc.is_list || sc.head() != "scale") continue;
                if (has_scale || sc.size() != 3 || sc.number_at(1) != 1 || sc.number_at(2) != 1) {
                    usable = false;
                    break;
                }
                has_scale = true;
            }
        }
        if (!usable) {
            ++b_.scaled_footprints;
            ++b_.skipped_items;
            fp.pads_unread = true;
            b_.incomplete_geometry = true;
            notes_.add("scaled footprint not read (its pads and graphics are not checked)", n.line);
        }
        if (version_ >= 20260616) notes_.add("footprints in a board file newer than KiCad 10 read as KiCad 10 writes them", n.line);
        if (const SNode* l = n.find("layer")) {
            if (l->skipped) fp.back = direct(*l).value == "B.Cu";
            else if (l->size() > 1) fp.back = l->atom_at(1) == "B.Cu";
        }
        if (const SNode* c = n.find("clearance")) {
            double v = coord(*c, 1);  // may be negative
            if (!(version_ <= 20240201 && v == 0)) fp.clearance = v;
        }
        if (const SNode* z = n.find("zone_connect")) fp.zone_connect = zone_connection(*z);
        for (const auto& c : n.items) {
            if (!c.is_list || c.skipped) continue;
            if (c.head() == "attr")
                for (std::size_t i = 1; i < c.size(); ++i)
                    if (!c.items[i].is_list) fp.attributes.push_back(c.items[i].atom);
            if (c.head() != "net_tie_pad_groups") continue;
            // KiCad: comma-separated pad numbers, backslash escapes, whitespace trimmed.
            for (std::size_t i = 1; i < c.size(); ++i) {
                if (c.items[i].is_list) continue;
                fp.net_tie = fp.net_tie || !c.items[i].atom.empty();
                std::vector<std::string> group;
                std::string cur;
                auto flush = [&] {
                    auto b = cur.find_first_not_of(" \t\r\n"), e = cur.find_last_not_of(" \t\r\n");
                    if (b != std::string::npos) group.push_back(cur.substr(b, e - b + 1));
                    cur.clear();
                };
                bool esc = false;
                for (char ch : c.items[i].atom) {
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
                fp.net_tie_groups.push_back(std::move(group));  // empty groups keep KiCad's numbering
            }
        }
        // KiCad's legacy default applies only when no attribute bit is set.
        if (version_ < 20200826 && std::all_of(fp.attributes.begin(), fp.attributes.end(), [](const auto& a) {
                return a == "allow_missing_courtyard" || a == "allow_soldermask_bridges";
            }))
            fp.attributes.emplace_back("through_hole");
        Placement place{fp.at, fp.angle};
        const int index = static_cast<int>(b_.footprints.size());
        fp.own_stackup = n.find("stackup") != nullptr;
        // Before KiCad 7, a net tie was a footprint whose keywords began "net tie": all its pads.
        const SNode* tags = n.find("tags");
        const bool old_net_tie = version_ <= 20220815 && fp.net_tie_groups.empty() && tags && tags->size() > 1 &&
                                 !tags->items[1].is_list && tags->items[1].atom.rfind("net tie", 0) == 0;
        fp.first_pad = static_cast<int>(b_.pads.size());
        fp.pads_read = usable;
        fp.first_zone = static_cast<int>(b_.zones.size());
        fp.first_tie_copper = static_cast<int>(b_.net_tie_copper.size());
        if (fields_) fp.fields = {{"Datasheet", ""}, {"Description", ""}};
        std::size_t field_count = 4;  // with the reference and the value
        int copper_graphics = 0, copper_text = 0;
        const std::size_t first_disabled = b_.disabled_items.size();
        auto disabled_here = [&](const SNode& c, int layer, std::string uuid = {}) {
            std::string label = c.head();
            if ((label == "property" || label == "fp_text") && c.size() > 1 && !c.items[1].is_list) label += " " + c.items[1].atom;
            // A footprint's dimension is in board coordinates, its other items in the footprint's.
            const Vec at = label == "dimension" ? place_of(c) : place(place_of(c));
            add_disabled(c, layer, at, uuid.empty() ? uuid_of(c) : std::move(uuid), std::move(label));
        };
        for (const auto& c : n.items) {
            if (!c.is_list || (c.skipped && c.head() != "pad")) continue;
            const std::string& h = c.head();
            if (h == "property" || h == "fp_text") {
                const std::size_t at = text_index(c);
                bool ref = c.size() > at && !c.items[1].is_list &&
                           ((h == "property" && c.items[1].atom == "Reference") || (h == "fp_text" && c.items[1].atom == "reference"));
                if (fields_) read_field(c, fp, field_count);
                else if (ref && !c.items[at].is_list) fp.reference = c.items[at].atom;
                // Before KiCad 8 the sheet of a footprint was a property.
                if (version_ < 20230620 && h == "property" && c.size() > 2 && !c.items[1].is_list && !c.items[2].is_list &&
                    (c.items[1].atom == "Sheetname" || c.items[1].atom == "Sheet name"))
                    fp.sheet = c.items[2].atom;
                const int copper = item_layer(c);
                if (b_.disabled(copper)) {
                    if (h == "fp_text" || is_field(c)) disabled_here(c, copper);
                } else if (copper >= 0) {
                    ++copper_text;
                    if (fp.net_tie || old_net_tie) fp.tie_unread = true;
                    if (!hidden(c)) ++b_.unread_copper;
                }
                const SNode* l = c.find("layer");
                // KiCad makes no field of these two properties.
                if (l && l->size() > 1 && l->atom_at(1) == "Edge.Cuts" && usable &&
                    !(h == "property" && (c.atom_at(1) == "ki_fp_filters" || c.atom_at(1) == "Footprint")))
                    b_.edge_texts.push_back({h, text_position(c, &place), uuid_of(c), index, c.line});
            } else if (h == "sheetname") {
                if (c.size() > 1 && !c.items[1].is_list) fp.sheet = c.items[1].atom;
            } else if (h == "group") {
                read_group(c, index);
            } else if (h == "pad") {
                read_pad(c, fp, place, index, usable);
            } else if (h == "zone") {
                // Files before KiCad 11 keep a footprint's zone in board coordinates.
                if (usable) read_zone(c, index, version_ < 20260616 ? Placement{} : place);
            } else if (h == "dimension") {
                if (const auto [layer_name, edge_uuid] = layer_and_uuid(c); layer_name == "Edge.Cuts" && usable) {
                    b_.edge_texts.push_back({h, text_position(c, &place), edge_uuid, index, c.line});
                } else {
                    std::string uuid;
                    const int copper = dimension_layer(c, uuid);
                    if (b_.disabled(copper)) disabled_here(c, copper, std::move(uuid));
                    else if (copper >= 0) ++copper_graphics;
                }
            } else if (h == "table" || h == "barcode") {
                // KiCad's check for disabled layers does not look at a footprint's tables and barcodes.
                if (const int copper = item_layer(c); copper >= 0 && !b_.disabled(copper)) ++copper_graphics;
            } else if (h.rfind("fp_", 0) == 0) {
                const SNode* l = c.find("layer");
                const std::string_view layer = l && l->size() > 1 ? std::string_view(l->atom_at(1)) : std::string_view();
                const int copper = item_layer(c);
                if (b_.disabled(copper)) {
                    disabled_here(c, copper);
                } else if (!usable) {
                    continue;
                } else if (layer == "Edge.Cuts" && h == "fp_text_box") {
                    b_.edge_texts.push_back({h, text_position(c, &place), uuid_of(c), index, c.line});
                } else if (layer == "Edge.Cuts") {
                    edge_footprint_ = index;
                    add_outline(c, place);
                    edge_footprint_ = -1;
                    OutlineGraphic g = outline_graphic(c);
                    g.footprint = index;
                    g.at = fp.at;
                    g.angle = fp.angle;
                    b_.outline.push_back(std::move(g));
                } else if (layer == "F.CrtYd" || layer == "B.CrtYd") {
                    FpGraphic g = fp_graphic(c, place);
                    if (!g.kind.empty()) fp.courtyard[layer == "B.CrtYd" ? 1 : 0].push_back(std::move(g));
                } else if (const std::uint64_t on = layer_mask(l) | layer_mask(c.find("layers"))) {
                    ++copper_graphics;
                    if ((fp.net_tie || old_net_tie) && !read_net_tie_copper(c, on, place)) fp.tie_unread = true;
                }
            }
        }
        if (old_net_tie) {
            std::vector<std::string> group;
            for (int i = fp.first_pad; i < fp.first_pad + fp.pad_count; ++i) group.push_back(b_.pads[static_cast<std::size_t>(i)].number);
            if (!group.empty()) fp.net_tie_groups.push_back(std::move(group));
            fp.net_tie = !fp.net_tie_groups.empty();
        }
        fp.zone_count = static_cast<int>(b_.zones.size()) - fp.first_zone;
        fp.tie_copper_count = static_cast<int>(b_.net_tie_copper.size()) - fp.first_tie_copper;
        for (std::size_t i = first_disabled; i < b_.disabled_items.size(); ++i)
            b_.disabled_items[i].label += " of " + (fp.reference.empty() ? std::string("?") : fp.reference);
        b_.unread_copper += static_cast<std::size_t>(copper_graphics);
        if (copper_graphics) notes_.add("footprint graphics on copper layers not checked yet", n.line);
        if (copper_text) notes_.add("footprint text on copper layers not checked yet", n.line);
        b_.footprints.push_back(std::move(fp));
    }
};

}  // namespace

namespace {
// Top-level items the loader reads (text, dimensions, tables and barcodes only to know of those
// on copper layers and Edge.Cuts); everything else is only scanned past.
bool keep_item(std::string_view kw) {
    static constexpr std::string_view kKeep[] = {"version", "general", "layers",  "net",     "segment",   "arc",    "via",
                                                 "gr_line", "gr_arc",  "gr_circle", "gr_rect", "gr_poly", "footprint", "module", "zone",
                                                 "gr_curve", "gr_text", "gr_text_box", "dimension", "target", "table", "barcode",
                                                 "group", "generated", "setup"};
    for (auto k : kKeep)
        if (kw == k) return true;
    return false;
}

bool contains(std::string_view raw, std::string_view what) { return raw.find(what) != std::string_view::npos; }

// Inside a footprint: what the loader reads. Silkscreen and fab graphics (most of a large
// board file), 3D models and text are only scanned past; graphics are kept when they are on
// a layer that matters (courtyard, outline, copper), text when it is the reference or on copper
// or Edge.Cuts.
bool keep_in_footprint(std::string_view kw, std::string_view raw) {
    static constexpr std::string_view kKeep[] = {"at",    "transform",  "scale", "layer", "uuid", "tstamp", "attr", "pad",
                                                 "clearance", "zone_connect", "net_tie_pad_groups", "tags", "zone", "group", "sheetname", "stackup"};
    for (auto k : kKeep)
        if (kw == k) return true;
    if (kw.substr(0, 3) == "fp_" && kw != "fp_text") {
        // The graphic's own (layer "name"): the last one, as the points come first.
        std::size_t at = raw.rfind("(layer ");
        if (at == std::string_view::npos) return true;  // unusual: let the loader decide
        std::string_view rest = raw.substr(at + 7);
        if (!rest.empty() && rest[0] == '"') rest.remove_prefix(1);
        std::string_view name = rest.substr(0, rest.find_first_of("\") "));
        auto ends = [&](std::string_view e) { return name.size() >= e.size() && name.substr(name.size() - e.size()) == e; };
        return ends("CrtYd") || name == "Edge.Cuts" || ends(".Cu");
    }
    if (kw == "dimension") return contains(raw, ".Cu\"") || contains(raw, "Edge.Cuts");
    if (kw == "table" || kw == "barcode") return contains(raw, ".Cu\"");
    if (kw == "property" || kw == "fp_text")
        return contains(raw.substr(0, 40), "\"Reference\"") || contains(raw.substr(0, 40), "reference") || contains(raw, ".Cu\"") ||
               contains(raw, "Edge.Cuts") || contains(raw.substr(0, 40), "\"Sheetname\"") ||
               contains(raw.substr(0, 40), "\"Sheet name\"");
    return false;
}

bool keep_nested(std::string_view parent, std::string_view kw, std::string_view raw) {
    if (parent == "zone") return kw != "filled_polygon" && kw != "fill_segments";  // fills: read from the text
    if (kw == "pad") return !SimpleFields(raw).pad();
    if (kw == "at" || kw == "layer" || kw == "uuid") return !SimpleFields(raw).header(kw);
    return keep_in_footprint(kw, raw);
}
// As keep_nested, with the footprints' fields.
bool keep_nested_fields(std::string_view parent, std::string_view kw, std::string_view raw) {
    return kw == "property" || kw == "fp_text" || keep_nested(parent, kw, raw);
}

// KiCad 9 wrote some teardrop values without their '(' : "(curved_edges no)filter_ratio 0.9)".
// KiCad reads them all the same (parseTEARDROP_PARAMETERS). Returns the text with each '(' put
// back, on the same lines, or an empty string if none is missing.
std::string repair_teardrops(std::string_view text) {
    static constexpr std::string_view kValues[] = {"best_length_ratio", "max_length", "best_width_ratio",
                                                   "max_width", "curve_points", "filter_ratio"};
    std::string out;
    std::size_t copied = 0, i = 0;
    bool after_list = false;  // the last thing read was a ')'
    while (i < text.size()) {
        const char c = text[i];
        if (std::isspace(static_cast<unsigned char>(c))) {
            ++i;
        } else if (c == '(' || c == ')') {
            after_list = c == ')';
            ++i;
        } else if (c == '"') {
            for (++i; i < text.size() && text[i] != '"'; ++i)
                if (text[i] == '\\') ++i;
            ++i;
            after_list = false;
        } else {
            const std::size_t end = std::min(text.find_first_of(" \t\r\n\f\v()", i), text.size());
            if (after_list && std::find(std::begin(kValues), std::end(kValues), text.substr(i, end - i)) != std::end(kValues)) {
                out.append(text.substr(copied, i - copied)).append("(");
                copied = i;
            }
            after_list = false;
            i = end;
        }
    }
    if (copied) out.append(text.substr(copied));
    return out;
}

Board read_impl(std::string_view text, StageTimes* times, unsigned threads, ReadFields fields, std::optional<FileText>* file) {
    ParseFilter filter;
    filter.top = keep_item;
    filter.parents[0] = "footprint";
    filter.parents[1] = "zone";
    filter.nested = fields == ReadFields::Yes ? keep_nested_fields : keep_nested;
    NodeArenas arenas;
    std::optional<SNode> root;
    std::string repaired;  // must outlive the loader, which reads the fills from the text
    try {
        root.emplace(parse_board_tree(text, filter, times, threads, arenas));
    } catch (const ParseError&) {
        repaired = repair_teardrops(text);
        if (repaired.empty()) throw;
        text = repaired;
        arenas.clear();
        root.emplace(parse_board_tree(text, filter, times, threads, arenas));
    }
    const unsigned workers = reader_threads(text.size(), threads, std::thread::hardware_concurrency());
    Board b;
    // Building the board: its whole time, less the fills timed inside it.
    const double fills_before = times ? (*times)[Stage::ReadFills] : 0;
    StageTimer build(times, Stage::BuildBoard);
    auto polygons = Loader(b, text, times, fields).load(*root, workers);
    build.stop();
    if (times) (*times)[Stage::BuildBoard] -= (*times)[Stage::ReadFills] - fills_before;
    {
        // Freeing the tree is part of parsing it (tens of ms on the largest boards).
        StageTimer free_tree(times, Stage::Parse);
        root.reset();
        arenas.clear();
    }
    if (file) {
        StageTimer unmap(times, Stage::MapFile);
        file->reset();
    }
    // Only the board and the point lists are needed from here on. Each
    // worker writes one distinct slot. No vector on the board grows here.
    StageTimer indexes(times, Stage::ReadFills);
    for_fills(polygons.size(), workers, [&](std::size_t i) {
        auto& job = polygons[i];
        std::vector<std::vector<Vec>> rings;
        rings.push_back(std::move(job.points));
        b.zones[job.zone].fills[job.fill].poly = Polygon(std::move(rings));
    });
    return b;
}
}  // namespace

Board read_board(std::string_view text, StageTimes* times, unsigned threads, ReadFields fields) {
    return read_impl(text, times, threads, fields, nullptr);
}

Board load_board(const std::filesystem::path& path, StageTimes* times, unsigned threads, ReadFields fields) {
    StageTimer map(times, Stage::MapFile);
    std::optional<FileText> file(std::in_place, path);
    map.stop();
    return read_impl(file->view(), times, threads, fields, &file);
}

}  // namespace hd
