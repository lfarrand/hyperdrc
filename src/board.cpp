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
#include <cstring>
#include <exception>
#include <iterator>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "board_items.hpp"
#include "board_number.hpp"
#include "courtyard.hpp"
#include "file_text.hpp"
#include "graphic_outline.hpp"
#include "hd/dru.hpp"
#include "hd/kicad_text.hpp"
#include "hd/rules.hpp"
#include "hd/sexpr.hpp"
#include "incremental.hpp"
#include "item_kinds.hpp"
#include "kicad_arc.hpp"
#include "kicad_poly.hpp"
#include "kicad_shapes.hpp" 
#include "parallel.hpp"
#include "scan.hpp"
#include "sexpr_parallel.hpp"
#include "text.hpp"
#include "sliver.hpp"
#include "zone_outline.hpp"

namespace hd {

// Keep the input owned by the board, in bounded batches so even a footprint
// with hundreds of thousands of lines needs only a small temporary parse tree.
struct CopperGraphic::DeferredLines {
    Vec at;
    double angle;
    std::vector<std::string> batches;
};

std::string_view Footprint::field(std::string_view name) const {
    for (const FootprintField& f : fields)
        if (f.name == name) return f.text;
    return {};
}

const FootprintField* Footprint::find_field(std::string_view name) const {
    for (const FootprintField& f : fields)
        if (f.name == name) return &f;
    return nullptr;
}

double Pad::mask_expansion(int layer) const {
    if (!names_copper()) return 0;  // A mask-only pad already gives the size of the opening.
    const auto i = static_cast<std::size_t>(layer);
    const Vec size = copper.at(i < layer_shape.size() ? layer_shape[i] : 0).size;
    return std::max(effective_mask_margin, -half_of(std::min(size.x, size.y)));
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

int non_copper_layer_index(std::string_view name) {
    struct Alias {
        std::string_view a, b;
    };
    static constexpr Alias kLayers[18] = {
        {"B.Adhes", "B.Adhesive"}, {"F.Adhes", "F.Adhesive"},   {"B.Paste", ""},
        {"F.Paste", ""},           {"B.SilkS", "B.Silkscreen"}, {"F.SilkS", "F.Silkscreen"},
        {"B.Mask", ""},            {"F.Mask", ""},              {"Dwgs.User", "User.Drawings"},
        {"Cmts.User", "User.Comments"}, {"Eco1.User", "User.Eco1"}, {"Eco2.User", "User.Eco2"},
        {"Edge.Cuts", ""},         {"Margin", ""},              {"B.CrtYd", "B.Courtyard"},
        {"F.CrtYd", "F.Courtyard"}, {"B.Fab", ""},              {"F.Fab", ""},
    };
    for (int i = 0; i < 18; ++i)
        if (name == kLayers[i].a || (!kLayers[i].b.empty() && name == kLayers[i].b)) return i;
    if (name.size() > 5 && name.substr(0, 5) == "User.") {
        std::string_view digits = name.substr(5);
        if (digits.size() <= 2) {
            int n = 0;
            bool ok = !digits.empty();
            for (char c : digits) {
                if (!std::isdigit(static_cast<unsigned char>(c))) ok = false;
                else n = n * 10 + (c - '0');
            }
            if (ok && n >= 1 && n <= 45) return 17 + n;
        }
    }
    return -1;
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
    MaskSides mask{};
    std::uint16_t tech_layers = 0;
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
            tech_layers |= surface_layer_bit(other) & surface_bit::kExtraTargets;
            if (other == "F.Mask") mask[0] = true;
            if (other == "B.Mask") mask[1] = true;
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

    // Standard hidden non-copper, non-Edge.Cuts footprint (property "Name" "Value" ...).
    // Fast single-pass scan: requires pure ASCII with no escapes, a single standard silk/fab
    // layer, (hide yes), and balanced simple sublists so invalid/special forms stay on the full parser.
    bool hidden_property() {
        const char* const d = text.data();
        const std::size_t n = text.size();
        if (n < 28 || std::memcmp(d, "(property ", 10) != 0) return false;
        std::size_t p = 10;
        auto skip_ws = [&] {
            while (p < n && static_cast<unsigned char>(d[p]) <= ' ' && scan::is_space(d[p])) ++p;
        };
        auto skip_quoted = [&]() -> bool {
            skip_ws();
            if (p >= n || d[p] != '"') return false;
            ++p;
            while (p < n) {
                const unsigned char ch = static_cast<unsigned char>(d[p++]);
                if (ch == '"') return true;
                if (ch >= 0x80 || ch == '\\') return false;
            }
            return false;
        };
        if (!skip_quoted() || !skip_quoted()) return false;
        bool saw_layer = false, saw_hide = false;
        int depth = 1;
        static constexpr auto kPropCls = [] {
            std::array<std::uint8_t, 256> t{};
            for (int i = 0x80; i < 256; ++i) t[static_cast<std::size_t>(i)] = 4;
            t['\\'] = 4;
            t['('] = 1;
            t[')'] = 2;
            t['"'] = 3;
            return t;
        }();
        while (p < n) {
            while (p < n && kPropCls[static_cast<unsigned char>(d[p])] == 0) ++p;
            if (p >= n) break;
            const std::uint8_t cls = kPropCls[static_cast<unsigned char>(d[p])];
            if (cls == 4) return false;
            if (cls == 1) {
                const std::size_t rem = n - p;
                if (depth == 1) {
                    if (rem >= 14 && std::memcmp(d + p, "(layer \"", 8) == 0) {
                        if (saw_layer) return false;
                        const std::size_t ls = p + 8;
                        if (rem >= 15 && (std::memcmp(d + ls, "F.Fab\")", 7) == 0 || std::memcmp(d + ls, "B.Fab\")", 7) == 0)) {
                            p = ls + 7;
                            saw_layer = true;
                            continue;
                        }
                        if (rem >= 17 && (std::memcmp(d + ls, "F.SilkS\")", 9) == 0 || std::memcmp(d + ls, "B.SilkS\")", 9) == 0)) {
                            p = ls + 9;
                            saw_layer = true;
                            continue;
                        }
                        return false;
                    }
                    if (rem >= 7 && std::memcmp(d + p, "(layers", 7) == 0) return false;
                }
                if (rem >= 5 && std::memcmp(d + p, "(hide", 5) == 0) {
                    if ((depth == 1 || depth == 2) && rem >= 10 && std::memcmp(d + p, "(hide yes)", 10) == 0) {
                        p += 10;
                        saw_hide = true;
                        continue;
                    }
                    return false;
                }
                if (rem >= 6 && std::memcmp(d + p, "(layer", 6) == 0) return false;
                if (rem >= 2 && scan::is_space(d[p + 1])) return false;
                ++depth;
                ++p;
            } else if (cls == 2) {
                ++p;
                if (--depth == 0) return saw_layer && saw_hide && p == n;
            } else {  // cls == 3 ('"')
                ++p;
                while (p < n) {
                    const std::uint8_t qc = kPropCls[static_cast<unsigned char>(d[p++])];
                    if (qc == 3) break;
                    if (qc == 4) return false;
                }
            }
        }
        return false;
    }
};

// Store indices because zones and their fills can move as the board grows.
// Each job owns its points. It needs neither the file nor the node tree.
struct PolygonJob {
    std::size_t zone, fill;
    std::vector<Vec> points;
    bool other = false;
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

std::uint64_t mix64(std::uint64_t h, std::uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h;
}

std::uint64_t hash_rings(int layer, const std::vector<std::vector<Vec>>& rings) {
    std::uint64_t h = mix64(0x517cc1b727220a95ull, static_cast<std::uint64_t>(static_cast<std::uint32_t>(layer)));
    h = mix64(h, rings.size());
    for (const auto& ring : rings) {
        h = mix64(h, ring.size());
        for (const Vec& p : ring) {
            const double x = p.x == 0.0 ? 0.0 : p.x;
            const double y = p.y == 0.0 ? 0.0 : p.y;
            std::uint64_t bx = 0, by = 0;
            std::memcpy(&bx, &x, sizeof bx);
            std::memcpy(&by, &y, sizeof by);
            h = mix64(h, bx);
            h = mix64(h, by);
        }
    }
    return h;
}

std::uint64_t hash_single_ring(int layer, const std::vector<Vec>& ring) {
    std::uint64_t h = mix64(0x517cc1b727220a95ull, static_cast<std::uint64_t>(static_cast<std::uint32_t>(layer)));
    h = mix64(h, 1);
    h = mix64(h, ring.size());
    for (const Vec& p : ring) {
        const double x = p.x == 0.0 ? 0.0 : p.x;
        const double y = p.y == 0.0 ? 0.0 : p.y;
        std::uint64_t bx = 0, by = 0;
        std::memcpy(&bx, &x, sizeof bx);
        std::memcpy(&by, &y, sizeof by);
        h = mix64(h, bx);
        h = mix64(h, by);
    }
    return h;
}

std::uint64_t hash_fill(const ZoneFill& f) { return hash_rings(f.layer, f.poly.rings()); }

bool same_rings(const std::vector<std::vector<Vec>>& a, const std::vector<std::vector<Vec>>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t r = 0; r < a.size(); ++r) {
        if (a[r].size() != b[r].size()) return false;
        for (std::size_t i = 0; i < a[r].size(); ++i)
            if (a[r][i].x != b[r][i].x || a[r][i].y != b[r][i].y) return false;
    }
    return true;
}

bool same_single_ring(int layer, const std::vector<Vec>& ring, const ZoneFill& f) {
    if (layer != f.layer || f.poly.rings().size() != 1) return false;
    const auto& other = f.poly.rings()[0];
    if (ring.size() != other.size()) return false;
    for (std::size_t i = 0; i < ring.size(); ++i)
        if (ring[i].x != other[i].x || ring[i].y != other[i].y) return false;
    return true;
}

bool same_fill(const ZoneFill& a, const ZoneFill& b) {
    return a.layer == b.layer && same_rings(a.poly.rings(), b.poly.rings());
}

std::vector<std::vector<std::uint64_t>> compute_fill_hashes(const Board& b) {
    std::vector<std::vector<std::uint64_t>> out(b.zones.size());
    for (std::size_t zi = 0; zi < b.zones.size(); ++zi) {
        const auto& fills = b.zones[zi].fills;
        out[zi].reserve(fills.size());
        for (const auto& f : fills) out[zi].push_back(hash_fill(f));
    }
    return out;
}

bool same_zone_drc_props(const Zone& a, const Zone& b, bool ignore_filled = false) {
    return a.net == b.net && a.layers == b.layers && a.other_layers == b.other_layers &&
           a.absent_inner == b.absent_inner && a.tech_layers == b.tech_layers &&
           a.name == b.name && a.uuid == b.uuid && a.priority == b.priority &&
           a.locked == b.locked && a.hatch == b.hatch && a.placement == b.placement &&
           a.source_type == b.source_type && a.source_name == b.source_name && a.remove_islands == b.remove_islands &&
           a.min_width == b.min_width && a.thermal_width == b.thermal_width &&
           a.hatch_width == b.hatch_width && a.hatch_gap == b.hatch_gap && a.hatch_min == b.hatch_min &&
           a.smoothing_effort == b.smoothing_effort && a.smoothing_amount == b.smoothing_amount &&
           a.zone_connect == b.zone_connect && a.thermal_gap == b.thermal_gap &&
           a.clearance == b.clearance && a.rule_area == b.rule_area && a.teardrop == b.teardrop &&
           (ignore_filled || a.filled == b.filled) && a.thick_outline == b.thick_outline &&
           a.no_tracks == b.no_tracks && a.no_vias == b.no_vias && a.no_pads == b.no_pads &&
           a.no_pours == b.no_pours && a.no_footprints == b.no_footprints && a.footprint == b.footprint &&
           a.group == b.group && a.other_fills.size() == b.other_fills.size() && same_rings(a.outline, b.outline);
}

bool raw_points_into(std::string_view raw, int line, std::vector<Vec>& out) {
    std::size_t at = raw.find("(pts");
    if (at == std::string_view::npos) return false;
    at += 4;
    std::size_t count = 0;
    for (auto p = at; (p = raw.find('(', p)) != std::string_view::npos; p += 3) {
        if (raw.size() - p < 4 || raw[p + 1] != 'x' || raw[p + 2] != 'y' || !scan::is_space(raw[p + 3]))
            return false;
        ++count;
    }
    out.reserve(count);
    for (;;) {
        at = raw.find('(', at);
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
    return true;
}

std::optional<int> raw_layer_of(const Board& board, std::string_view raw) {
    constexpr std::string_view space = " \t\r\n";
    const auto at = raw.find("(layer");
    if (at == std::string_view::npos) return std::nullopt;
    const auto start = raw.find_first_not_of(space, at + 6);
    if (start == std::string_view::npos) return std::nullopt;
    const bool quoted = raw[start] == '"';
    if (!quoted && start == at + 6) return std::nullopt;
    const auto first = start + (quoted ? 1 : 0);
    const auto end = quoted ? raw.find('"', first) : raw.find_first_of(" \t\r\n()", first);
    if (end == std::string_view::npos || end == first) return std::nullopt;
    const auto name = raw.substr(first, end - first);
    if (name.find('\\') != std::string_view::npos) return std::nullopt;
    return board.copper_index(name);
}

bool parse_fill_ring(const Board& b, std::string_view text, const SNode& c, int& layer, std::vector<Vec>& ring,
                     int default_layer = -1) {
    layer = -1;
    ring.clear();
    const SNode* fill = &c;
    SNode parsed;
    if (c.skipped) {
        const auto raw = text.substr(c.raw_begin, c.raw_end - c.raw_begin);
        if (const auto l = raw_layer_of(b, raw); l && raw_points_into(raw, c.line, ring)) {
            layer = *l;
            return true;
        }
        parsed = parse_sexpr(raw);
        fill = &parsed;
    }
    if (const SNode* l = fill->find("layer")) layer = l->size() > 1 ? b.copper_index(l->atom_at(1)) : -1;
    else layer = default_layer;
    try {
        if (const SNode* pts = fill->find("pts")) {
            ring.reserve(pts->size());
            for (const auto& p : pts->items) {
                if (!p.is_list) continue;
                if (p.head() != "xy") {
                    ring.clear();
                    return false;
                }
                ring.push_back(point(p));
            }
        }
    } catch (const ParseError&) {
        if (fill == &c) throw;
        throw ParseError("filled_polygon: bad coordinate", c.line);
    }
    return true;
}

ZoneFill make_fill_from_ring(int layer, std::vector<Vec> ring) {
    if (layer < 0 || ring.size() < 3) return {-1, {}};
    std::vector<std::vector<Vec>> rings;
    rings.push_back(std::move(ring));
    return {layer, Polygon(std::move(rings))};
}

class Loader {
public:
    Loader(Board& b, std::string_view text, StageTimes* times,
           const Board* prev_board = nullptr,
           const std::vector<std::vector<std::uint64_t>>* prev_hashes = nullptr)
        : b_(b), text_(text), times_(times), prev_board_(prev_board), prev_hashes_(prev_hashes) {}

    std::map<std::string, std::string> net_table() const {
        std::map<std::string, std::string> out;
        for (const auto& [k, idx] : net_table_)
            if (idx < b_.declared_nets.size()) out.emplace(k, b_.declared_nets[idx]);
        return out;
    }

    std::vector<PolygonJob> load(const SNode& root, unsigned threads) {
        if (root.head() != "kicad_pcb") throw ParseError("not a KiCad board (expected 'kicad_pcb')", root.line);
        if (const SNode* v = root.find("version")) {
            b_.version = v->atom_at(1);
            double n = 0;
            if (parse_number(b_.version, n)) version_ = static_cast<long>(std::clamp(n, 0.0, 1e9));
        }
        read_layers(root);
        find_legacy_rules(root);
        if (const auto* setup = root.find("setup")) {
            if (const auto* m = setup->find("pad_to_mask_clearance")) b_.mask_margin = coord(*m, 1);
            if (const auto* w = setup->find("solder_mask_min_width")) b_.mask_min_width = coord(*w, 1);
            b_.allow_mask_bridges_in_footprints = flag(setup->find("allow_soldermask_bridges_in_footprints"));
            if (const auto* t = setup->find("tenting")) tented_ = tenting(*t, {});
        }
        if (const SNode* g = root.find("general"))
            if (const SNode* t = g->find("thickness"); t && t->size() >= 2) b_.thickness = coord(*t, 1);
        if (const SNode* setup = root.find("setup"))
            if (const SNode* stack = setup->find("stackup")) read_foil_stack(*stack);
        read_stackup(root);
        // Count the large arrays while reading the net table. Growing a vector
        // during loading would keep its old and new storage alive together.
        b_.net_id("");
        std::size_t tracks = 0, vias = 0;
        for (const auto& n : root.items) {
            if (!n.is_list) continue;
            const auto& h = n.head();
            if (h == "segment" || h == "arc") ++tracks;
            else if (h == "via") ++vias;
            else if (h == "net" && n.size() >= 3) {
                net_table_[n.atom_at(1)] = b_.declared_nets.size();
                b_.declared_nets.push_back(version_ < 20210606 ? new_overbar(n.atom_at(2)) : n.atom_at(2));
                b_.net_id(b_.declared_nets.back());  // the nets in the table's order, as KiCad numbers them
            }
        }
        b_.tracks.reserve(tracks);
        b_.vias.reserve(vias);
        if (threads > 1) prepare_fills(root, threads);
        for (const auto& c : root.items) {
            if (!c.is_list) continue;
            const std::string& h = c.head();
            if (!board_item_kind(h)) unknown_kind(c, "");
            else if (c.skipped) {
                if (h == "segment" && (b_.read & reads::kTracks)) read_segment(c);
                continue;  // skipped: a kind that was not asked for (or fast-parsed segment)
            } else if (h == "segment") read_segment(c);
            else if (h == "arc") read_arc(c);
            else if (h == "via") read_via(c);
            else if (h == "gr_line" || h == "gr_arc" || h == "gr_circle" || h == "gr_rect" || h == "gr_poly" || h == "gr_curve") read_graphic(c);
            else if (h == "gr_text" || h == "gr_text_box") {
                read_text_layer(c);
                if (b_.read & reads::kText) read_text(c, -1, Placement{});
            } else if (unchecked_kind(h)) {
                read_text_layer(c);
                if (b_.read & reads::kText) read_unchecked(c, "");
                if (b_.read & reads::kText) {
                    if (h == "dimension") {
                        read_dimension(c, -1, Placement{});
                    } else if (h == "table") {
                        if (const auto* cells = c.find("cells"))
                            for (const auto* cell : cells->find_all("table_cell")) read_text(*cell, -1, Placement{}, &c);
                    }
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
        // KiCad's order: every footprint's graphics, then the board's.
        b_.outline.insert(b_.outline.end(), std::make_move_iterator(board_outline_.begin()), std::make_move_iterator(board_outline_.end()));
        notes_.flush(b_.notes);
        return std::move(polygons_);
    }

private:
    Board& b_;
    std::string_view text_;
    StageTimes* times_ = nullptr;  // fills are timed on their own
    const Board* prev_board_ = nullptr;
    const std::vector<std::vector<std::uint64_t>>* prev_hashes_ = nullptr;
    std::unordered_map<std::string_view, std::size_t> prev_zone_index_;
    Notes notes_;
    std::map<std::string, std::size_t> net_table_;
    std::set<std::string> layer_names_;  // every layer the board has, copper or not
    Stackup stackup_;                    // for the depth of counterbores and countersinks
    int next_edge_item_ = 0;
    std::vector<int> place_;       // each copper layer's place in the stack (copper_order_key)
    std::map<int, int> at_place_;  // the inverse
    std::vector<std::pair<std::size_t, std::size_t>> edge_surface_links_;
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
        g.group.locked = locked(n);
        g.generated = n.head() == "generated";
        if (g.generated) {
            g.group.name = "Tuning Pattern";
            const auto* type = n.find("type");
            g.group.tuning = type && type->size() > 1 && type->atom_at(1) == "tuning_pattern";
        }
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
        for (CopperGraphic& g : b_.graphics) offer(g.uuid, &g.group, g.footprint, g.line);
        for (CopperGraphic& g : b_.mask_graphics) offer(g.uuid, &g.group, g.footprint, g.line);
        for (CopperGraphic& g : b_.other_graphics) offer(g.uuid, &g.group, g.footprint, g.line);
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
                layer_names_.insert(name);
                int key = 0;
                std::string user = l.size() > 3 && !l.items[3].is_list ? l.items[3].atom : std::string();
                if (name == "F.Mask" || name == "B.Mask") ++b_.mask_layers;
                if (copper_order_key(name, key)) {
                    cu.emplace_back(key, name, user);
                } else {
                    if (name == "Edge.Cuts") b_.edge_user_name = user;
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
        // BOARD_DESIGN_SETTINGS::SetEnabledLayers always enables these four.
        for (const char* mandatory : {"Edge.Cuts", "Margin", "F.CrtYd", "B.CrtYd"})
            b_.tech_index(mandatory);
        b_.enabled_other_layers = b_.tech_layers.size();
        // Pads can name these silk targets and vias can open either mask
        // even if the file omits their layer rows. Keep them disabled.
        for (const char* name : {"F.Mask", "B.Mask", "F.Paste", "B.Paste", "F.Adhes", "B.Adhes", "F.Fab", "B.Fab"})
            b_.tech_index(name);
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

    void read_foil_stack(const SNode& stack) {
        std::int64_t above = 0;
        for (const SNode* layer : stack.find_all("layer")) {
            const auto& name = layer->atom_at(1);
            const int i = b_.copper_index(name);
            // KiCad treats any other layer name as a dielectric.
            if (name == "F.Mask" || name == "B.Mask" || name == "F.SilkS" || name == "B.SilkS" ||
                name == "F.Paste" || name == "B.Paste") continue;
            // Each addsublayer has another thickness in the same layer record.
            std::int64_t thickness = 0;
            for (const SNode* t : layer->find_all("thickness")) thickness += std::llround(size_of(*t));
            if (i < 0) {
                above += thickness;
                continue;
            }
            // KiCad stops at a repeated layer in old boards with two copies of the stack.
            if (static_cast<std::size_t>(i) != b_.stackup.size()) break;
            b_.stackup.push_back({layer->find("thickness") ? thickness : 35000, above});
            above = 0;
        }
        // A partial stack cannot supply a reliable distance between layers.
        if (b_.stackup.empty()) b_.stackup.push_back({0, 0});
    }

    // The copper layers a list names: (zone_layer_connections "F.Cu" "In1.Cu").
    std::uint64_t copper_mask(const SNode& n) const {
        std::uint64_t m = 0;
        for (std::size_t i = 1; i < n.size(); ++i) {
            if (n.items[i].is_list) continue;
            const int l = b_.copper_index(n.items[i].atom);
            if (l >= 0 && l < 64) m |= std::uint64_t{1} << l;
        }
        return m;
    }

    static std::int64_t whole(double nm) { return std::llround(nm); }

    // (setup (stackup (layer "F.Cu" (type "copper") (thickness 0.035)) ...)), read as KiCad's
    // parseBoardStackup does: a name that is no layer of the board is a dielectric, and once a
    // layer of the board comes again the rest is a duplicate and is left out.
    void read_stackup(const SNode& root) {
        const int nl = static_cast<int>(b_.copper_layers.size());
        const SNode* setup = root.find("setup");
        const SNode* stack = setup ? setup->find("stackup") : nullptr;
        if (!stack) {
            const int masks = static_cast<int>(layer_names_.count("F.Mask") + layer_names_.count("B.Mask"));
            stackup_ = Stackup::standard(nl, masks, whole(b_.thickness));
            return;
        }
        constexpr std::size_t kMaxItems = 128;  // KiCad keeps no more, whatever their kind
        std::set<std::string> seen;
        std::size_t kept = 0;
        for (const SNode* l : stack->find_all("layer")) {
            const std::string& name = l->atom_at(1);
            const bool on_board = layer_names_.count(name) > 0;
            if ((on_board && !seen.insert(name).second) || kept == kMaxItems) break;
            ++kept;
            Stackup::Item item;
            item.copper = b_.copper_index(name);
            if (on_board && item.copper < 0) continue;  // silkscreen, solder mask or paste
            item.sublayers.push_back(item.copper >= 0 ? 35000 : 0);
            for (std::size_t i = 2; i < l->size(); ++i) {
                const SNode& c = l->items[i];
                if (!c.is_list && c.atom == "addsublayer") item.sublayers.push_back(0);
                else if (c.is_list && c.head() == "thickness") item.sublayers.back() = whole(coord(c, 1));
            }
            stackup_.items.push_back(std::move(item));
        }
    }

    // The end of a second drill: a copper layer of this board, or -1.
    int drill_layer(const SNode& layers, std::size_t i) {
        const std::string& name = layers.atom_at(i);
        const int l = b_.copper_index(name);
        if (int key = 0; l < 0 && !copper_order_key(name, key)) {
            b_.incomplete_geometry = true;
            notes_.add("backdrill not fully checked: it starts or ends on a layer that is not copper (" + name + ")", layers.line);
        }
        return l;
    }

    // KiCad updates the existing drill. A later entry can give only the
    // size or only the layers. The last value of each field wins.
    void second_drill(const SNode& n, SecondDrill& d) {
        for (const auto& field : n.items) {
            if (field.head() == "size") d.size = whole(coord(field, 1));
            else if (field.head() == "layers") {
                d.given = true;
                d.start = drill_layer(field, 1);
                d.end = drill_layer(field, 2);
            }
        }
    }

    static void surface_bore(const SNode& n, SurfaceBore& s) {
        const std::string& mode = n.atom_at(1);
        if (mode == "counterbore") s.mode = SurfaceBore::Mode::Counterbore;
        else if (mode == "countersink") s.mode = SurfaceBore::Mode::Countersink;
        else throw ParseError("'" + n.head() + "' should be a counterbore or a countersink, not '" + mode + "'", n.line);
        for (const auto& field : n.items) {
            if (field.head() == "size") s.size = whole(coord(field, 1));
            else if (field.head() == "depth") s.depth = whole(coord(field, 1));
            else if (field.head() == "angle") {
                constexpr double kMaxMm = 1e6;
                const double a = field.number_at(1);
                if (!(std::abs(a) <= kMaxMm)) throw ParseError("'angle' value out of range", field.line);
                s.angle = std::llround(a * 10.0);
            }
        }
    }

    // The backdrills, counterbores and countersinks of a via or pad.
    Bores read_bores(const SNode& n) {
        Machining m;
        bool any = false;
        const bool via = n.head() == "via";
        for (const auto& c : n.items) {
            const auto& h = c.head();
            if (h == "backdrill") second_drill(c, m.secondary);
            else if (h == "tertiary_drill") second_drill(c, m.tertiary);
            else if (h == "front_post_machining") surface_bore(c, m.front);
            else if (h == "back_post_machining") surface_bore(c, m.back);
            else if (any && via && (h == "layers" || (!c.is_list && !c.quoted &&
                     (c.atom == "blind" || c.atom == "buried" || c.atom == "micro")))) {
                // SetLayerPair and SetViaType sanitize only the drills already read.
                for (auto* d : {&m.secondary, &m.tertiary}) {
                    if (d->start < 0 || d->end < 0) d->given = false;
                    if (d->end < 0) d->size = 0;
                }
            } else continue;
            any = true;
        }
        return any ? bores_of(m, stackup_, static_cast<int>(b_.copper_layers.size())) : Bores{};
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
            if (it != net_table_.end()) return b_.net_id(b_.declared_nets[it->second]);
            if (is_unsigned_int(name)) notes_.add("net number not in the net table, treated as its own net", line);
        }
        if (!quoted && name == "0") return 0;  // KiCad's "no net" code
        return b_.net_id(name);
    }

    static bool locked(const SNode& n) {
        if (const auto* lock = n.find("locked")) return flag(lock);
        // The legacy token can follow a footprint name or via type.
        for (const auto& word : n.items)
            if (!word.is_list && !word.quoted && word.atom == "locked") return true;
        return false;
    }

    static bool has_mask(const SNode& n) {
        if (const auto* layers = n.find("layers"))
            for (const auto& l : layers->items)
                if (l.atom == "F.Mask" || l.atom == "B.Mask") return true;
        return false;
    }

    // The pad and footprint overrides before version 9 used zero for inheritance.
    std::optional<double> margin(const SNode* field, bool ratio = false) const {
        if (!field) return {};
        const double value = ratio ? field->number_at(1) : coord(*field, 1);
        if (version_ <= 20240201 && value == 0) return {};
        return value;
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
            ++b_.items_not_checked;
        }
        return l;
    }

    // Where a finding for an item is shown: its position, start or centre, else its first point.
    static Vec place_of(const SNode& n) {
        if (n.head() == "gr_arc" || n.head() == "fp_arc") {
            const SNode *sn = n.find("start"), *mn = n.find("mid"), *en = n.find("end");
            if (sn && mn && en && sn->size() > 2 && mn->size() > 2 && en->size() > 2) {
                const Vec s = point(*sn), m = point(*mn), e = point(*en);
                return is_straight_arc(s, m, e) ? s : drawn_arc(s, m, e).centre;
            }
        }
        for (std::string_view key : {"at", "start", "center"})
            if (const SNode* p = n.find(key); p && p->size() > 2) return point(*p);
        if (const SNode* pts = n.find("pts"))
            if (const SNode* xy = pts->find("xy"); xy && xy->size() > 2) return point(*xy);
        return {};
    }

    static std::pair<std::string, std::string> item_text_and_field(const SNode& n) {
        const std::string& h = n.head();
        if (h == "gr_text" || h == "gr_text_box" || h == "fp_text_box")
            return {n.size() > 1 && !n.items[1].is_list ? n.items[1].atom : std::string{}, {}};
        if (h == "property")
            return {n.size() > 2 && !n.items[2].is_list ? n.items[2].atom : std::string{},
                    n.size() > 1 && !n.items[1].is_list ? n.items[1].atom : std::string{}};
        if (h == "fp_text")
            return {n.size() > 2 && !n.items[2].is_list ? n.items[2].atom : std::string{},
                    n.size() > 1 && !n.items[1].is_list ? n.items[1].atom : std::string{}};
        if (h == "barcode") {
            const SNode* t = n.find("text");
            return {t && t->size() > 1 && !t->items[1].is_list ? t->items[1].atom : std::string{}, {}};
        }
        if (h == "table") {
            const SNode* c = n.find("column_count");
            return {{}, c && c->size() > 1 && !c->items[1].is_list ? c->items[1].atom : std::string("0")};
        }
        if (h == "dimension") {
            if (const SNode* pts = n.find("pts")) {
                std::vector<Vec> xy;
                for (const SNode& p : pts->items)
                    if (p.is_list && p.head() == "xy" && p.size() > 2) xy.push_back(point(p));
                if (xy.size() >= 2) {
                    int prec = 4;
                    if (const SNode* fmt = n.find("format"))
                        if (const SNode* pr = fmt->find("precision"); pr && pr->size() > 1) {
                            const double raw = pr->number_at(1);
                            if (std::isfinite(raw)) prec = static_cast<int>(std::clamp(raw, 0.0, 6.0));
                        }
                    char buf[64];
                    std::snprintf(buf, sizeof buf, "%.*f mm", prec, length(xy[1] - xy[0]) / 1e6);
                    return {buf, {}};
                }
            }
            if (const SNode* gt = n.find("gr_text"); gt && gt->size() > 1 && !gt->items[1].is_list)
                return {gt->items[1].atom, {}};
        }
        return {};
    }

    void add_disabled(const SNode& n, int layer, Vec at, std::string uuid, std::string label, int footprint = -1) {
        // BOARD::FillItemMap knows Reference, Value and visible graphical text.
        const auto field = n.size() > 1 && !n.items[1].is_list ? std::string_view(n.items[1].atom) : std::string_view{};
        const bool unnamed = n.head() == "table_cell" ||
            (n.head() == "property" && !field.empty() && field != "Reference" && field != "Value") ||
            (n.head() == "fp_text" && field == "user" && hidden(n));
        auto [text, fld] = item_text_and_field(n);
        int net = 0;
        if (footprint < 0 && n.head().rfind("gr_", 0) == 0 && n.find("net")) net = net_of(n);
        b_.disabled_items.push_back({n.head(), std::move(label), layer, at, std::move(uuid), n.line, unnamed, footprint, net, std::move(text), std::move(fld)});
    }

    static void shift_lines(SNode& node, int delta) {
        if (delta == 0) return;
        node.line += delta;
        for (auto& c : node.items) shift_lines(c, delta);
    }

    static inline CoordStatus parse_coord_ptr(const char*& cur, const char* end, double& nm) {
        while (cur < end && static_cast<unsigned char>(*cur) <= ' ' &&
               (*cur == ' ' || *cur == '\t' || *cur == '\n' || *cur == '\r'))
            ++cur;
        const char* const s0 = cur;
        if (cur >= end) return CoordStatus::Invalid;
        const bool neg = *cur == '-';
        if (neg || *cur == '+') ++cur;
        const char* const d0 = cur;
        std::uint64_t val = 0;
        while (cur < end) {
            const unsigned dig = static_cast<unsigned>(*cur - '0');
            if (dig > 9u) break;
            if (val > 1000000u) goto fallback;
            val = val * 10u + dig;
            ++cur;
        }
        {
            const bool whole = cur != d0;
            std::size_t dec = 0;
            if (cur < end && *cur == '.') {
                ++cur;
                while (cur < end) {
                    const unsigned dig = static_cast<unsigned>(*cur - '0');
                    if (dig > 9u) break;
                    if (dec == 6) goto fallback;
                    val = val * 10u + dig;
                    ++dec;
                    ++cur;
                }
            }
            if ((cur == end || *cur == ' ' || *cur == ')' || *cur == '\t' || *cur == '\n' || *cur == '\r') && (whole || dec)) {
                static constexpr unsigned scale[] = {1000000, 100000, 10000, 1000, 100, 10, 1};
                val *= scale[dec];
                if (val > 1000000000000ull) return CoordStatus::OutOfRange;
                nm = (neg && val) ? -static_cast<double>(val) : static_cast<double>(val);
                return CoordStatus::Ok;
            }
        }
    fallback:
        while (cur < end && static_cast<unsigned char>(*cur) > ' ' && *cur != ')') ++cur;
        return parse_coord({s0, static_cast<std::size_t>(cur - s0)}, nm);
    }

    static inline CoordStatus parse_coord_stream(const char* d, std::size_t n, std::size_t& p, double& nm) {
        const char* cur = d + p;
        const CoordStatus st = parse_coord_ptr(cur, d + n, nm);
        p = static_cast<std::size_t>(cur - d);
        return st;
    }

    bool read_raw_segment(std::string_view raw, int line) {
        const char* const d = raw.data();
        const std::size_t n = raw.size();
        if (n < 12 || std::memcmp(d, "(segment", 8) != 0 || !scan::is_space(d[8])) return false;
        std::size_t p = 9;
        auto skip_ws = [&] {
            while (p < n && static_cast<unsigned char>(d[p]) <= ' ' && scan::is_space(d[p])) ++p;
        };
        auto read_quoted = [&](std::string_view& out) -> bool {
            skip_ws();
            if (p >= n || d[p] != '"') return false;
            const std::size_t s0 = ++p;
            while (p < n) {
                const unsigned char ch = static_cast<unsigned char>(d[p]);
                if (ch == '"') {
                    out = {d + s0, p - s0};
                    ++p;
                    return true;
                }
                if (ch >= 0x80 || ch == '\\') return false;
                ++p;
            }
            return false;
        };
        Track t;
        bool has_start = false, has_end = false, has_width = false, has_layer = false, has_net = false,
             has_uuid = false, from_tstamp = false;
        std::string_view layer_name, net_tok, uuid_tok;
        for (;;) {
            skip_ws();
            if (p >= n) return false;
            if (d[p] == ')') {
                ++p;
                break;
            }
            if (d[p] != '(') return false;
            ++p;
            const std::size_t k0 = p;
            while (p < n && static_cast<unsigned char>(d[p]) > ' ' && d[p] != '(' && d[p] != ')' && d[p] != '"') ++p;
            const std::string_view kw{d + k0, p - k0};
            if (kw == "start") {
                if (has_start || parse_coord_stream(d, n, p, t.a.x) != CoordStatus::Ok ||
                    parse_coord_stream(d, n, p, t.a.y) != CoordStatus::Ok)
                    return false;
                skip_ws();
                if (p >= n || d[p++] != ')') return false;
                has_start = true;
            } else if (kw == "end") {
                if (has_end || parse_coord_stream(d, n, p, t.b.x) != CoordStatus::Ok ||
                    parse_coord_stream(d, n, p, t.b.y) != CoordStatus::Ok)
                    return false;
                skip_ws();
                if (p >= n || d[p++] != ')') return false;
                has_end = true;
            } else if (kw == "width") {
                if (has_width || parse_coord_stream(d, n, p, t.width) != CoordStatus::Ok || t.width < 0) return false;
                skip_ws();
                if (p >= n || d[p++] != ')') return false;
                has_width = true;
            } else if (kw == "layer") {
                if (has_layer || !read_quoted(layer_name)) return false;
                skip_ws();
                if (p >= n || d[p++] != ')') return false;
                has_layer = true;
            } else if (kw == "net") {
                if (has_net) return false;
                skip_ws();
                if (p >= n || d[p] == '"') return false;
                const std::size_t n0 = p;
                while (p < n && static_cast<unsigned>(d[p] - '0') <= 9u) ++p;
                if (p == n0) return false;
                net_tok = {d + n0, p - n0};
                skip_ws();
                if (p >= n || d[p++] != ')') return false;
                has_net = true;
            } else if (kw == "uuid" || kw == "tstamp") {
                if (has_uuid) return false;
                from_tstamp = (kw == "tstamp");
                skip_ws();
                if (p < n && d[p] == '"') {
                    if (!read_quoted(uuid_tok)) return false;
                } else {
                    const std::size_t u0 = p;
                    while (p < n && static_cast<unsigned char>(d[p]) > ' ' && d[p] != '(' && d[p] != ')' && d[p] != '"') {
                        if (static_cast<unsigned char>(d[p]) >= 0x80 || d[p] == '\\') return false;
                        ++p;
                    }
                    if (p == u0) return false;
                    uuid_tok = {d + u0, p - u0};
                }
                skip_ws();
                if (p >= n || d[p++] != ')') return false;
                has_uuid = true;
            } else {
                return false;
            }
        }
        if (p != n || !has_start || !has_end || !has_width || !has_layer) return false;
        const int l = b_.layer_index(layer_name);
        if (l < 0) return false;
        int net_id = 0;
        if (has_net) {
            if (!net_table_.empty()) {
                auto it = net_table_.find(std::string(net_tok));
                if (it == net_table_.end()) return false;
                net_id = b_.net_id(b_.declared_nets[it->second]);
            } else if (net_tok != "0") {
                return false;
            }
        }
        t.layer = l;
        t.mask_margin = std::max(b_.mask_margin, -half_of(t.width));
        t.net = net_id;
        if (from_tstamp && !uuid_tok.empty() && uuid_tok.size() <= 8 &&
            std::all_of(uuid_tok.begin(), uuid_tok.end(), [](unsigned char c) { return std::isxdigit(c); })) {
            t.uuid = "00000000-0000-0000-0000-000000000000";
            std::transform(uuid_tok.begin(), uuid_tok.end(),
                           t.uuid.end() - static_cast<std::ptrdiff_t>(uuid_tok.size()),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        } else {
            t.uuid.assign(uuid_tok);
        }
        t.line = line;
        b_.tracks.push_back(std::move(t));
        return true;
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
        if (n.skipped) {
            const auto raw = text_.substr(n.raw_begin, n.raw_end - n.raw_begin);
            if (read_raw_segment(raw, n.line)) return;
            SNode parsed = parse_sexpr(raw);
            shift_lines(parsed, n.line - 1);
            Track t;
            t.a = point(req(parsed, "start"));
            t.b = point(req(parsed, "end"));
            add_track(parsed, t, "track");
            return;
        }
        Track t;
        t.a = point(req(n, "start"));
        t.b = point(req(n, "end"));
        add_track(n, t, "track");
    }

    void read_arc(const SNode& n) {
        Track t;
        t.a = point(req(n, "start"));
        Vec m = point(req(n, "mid"));
        t.mid = m;
        t.b = point(req(n, "end"));
        t.arc = !kicad_straight_arc(t.a, m, t.b);
        t.curved = t.arc && make_kicad_arc(t.a, m, t.b, t.geom);
        add_track(n, t, "arc track");
    }

    public:
    static void track_properties(const SNode& n, Track& t) {
        t.width = size_of(req(n, "width"));
        t.locked = locked(n);
        t.mask = has_mask(n);
        t.local_mask_margin.reset();
        if (const auto* m = n.find("solder_mask_margin")) t.local_mask_margin = coord(*m, 1);
    }

    private:
    void add_track(const SNode& n, Track& t, std::string_view what) {
        track_properties(n, t);
        if (const auto* layers = n.find("layers")) {
            // parseLayersForCuItemWithSoldermask requires one copper layer.
            std::uint64_t disabled = 0;
            const auto enabled = layer_mask(layers, disabled);
            const auto cu = enabled | disabled;
            if (!std::has_single_bit(cu)) throw ParseError("track needs one copper layer", n.line);
            t.layer = std::countr_zero(cu);
            const auto sides = mask_layers(layers);
            if ((sides[0] && t.layer != 0) || (sides[1] && t.layer + 1 != static_cast<int>(b_.copper_layers.size())))
                throw ParseError("track and mask must be on the same face", n.line);
            t.mask = sides[0] || sides[1];
        } else {
            t.layer = copper_layer(n, what);
        }
        if (t.layer < 0) return;
        t.local_mask_margin = mask_margin(n);
        t.mask_margin = std::max(t.local_mask_margin.value_or(b_.mask_margin), -half_of(t.width));
        t.net = net_of(n);
        t.uuid = uuid_of(n);
        t.line = n.line;
        b_.tracks.push_back(std::move(t));
    }

    // A yes/no flag item: (keyword) or (keyword yes) is set, (keyword no) is not.
    static bool flag(const SNode* f) {
        if (!f) return false;
        return f->size() < 2 || f->items[1].is_list || (f->items[1].atom != "no" && f->items[1].atom != "false");
    }

    // parseTEARDROP_PARAMETERS changes two defaults when a block is present.
    static void read_teardrops(const SNode& n, Teardrops& t) {
        t.enabled = flag(n.find("enabled"));
        t.two_tracks = flag(n.find("allow_two_segments"));
        t.prefer_zones = flag(n.find("prefer_zone_connections"));
        if (const auto* length = n.find("max_length")) t.max_length = coord(*length, 1);
        if (const auto* width = n.find("max_width")) t.max_width = coord(*width, 1);
        if (const auto* length = n.find("best_length_ratio")) t.length_ratio = length->number_at(1);
        if (const auto* width = n.find("best_width_ratio")) t.width_ratio = width->number_at(1);
        if (const auto* filter = n.find("filter_ratio")) t.filter_ratio = filter->number_at(1);
        for (const auto& field : n.items) {
            if (!field.is_list) continue;
            if (field.head() == "curve_points") t.curved = field.number_at(1) > 0;
            if (field.head() == "curved_edges") t.curved = flag(&field);
        }
    }

    // parsePCB_VIA and parseViastack set the same F.Cu entry. Each write
    // uses the mode at that point in the file, even before the first mode.
    void read_via_stack(const SNode& via, Via& v) {
        enum class Mode { Normal, Grouped, Custom };
        Mode mode = Mode::Normal;
        std::map<std::string, double> widths;
        for (const auto& part : via.items) {
            if (part.head() == "size") widths["F.Cu"] = size_of(part);
            if (part.head() != "padstack") continue;
            for (const auto& field : part.items) {
                if (field.head() == "mode") {
                    if (field.atom_at(1) == "front_inner_back") mode = Mode::Grouped;
                    else if (field.atom_at(1) == "custom") mode = Mode::Custom;
                    else {
                        b_.incomplete_geometry = true;
                        notes_.add("via padstack mode not checked", field.line);
                        return;
                    }
                } else if (field.head() == "layer") {
                    std::string name = field.atom_at(1);
                    int key = 0;
                    if (mode == Mode::Grouped && name == "Inner") name = "In1.Cu";
                    if (!copper_order_key(name, key))
                        throw ParseError("invalid via padstack layer '" + name + "'", field.line);
                    if (mode == Mode::Normal) name = "F.Cu";
                    if (mode == Mode::Grouped && name != "F.Cu" && name != "B.Cu") name = "In1.Cu";
                    for (const SNode* size : field.find_all("size")) widths[name] = size_of(*size);
                }
            }
        }
        v.size = widths.at("F.Cu");
        if (mode == Mode::Normal) return;
        auto stack = std::make_shared<ViaPadstack>();
        const auto count = std::min<std::size_t>(64, b_.copper_layers.size());
        stack->sizes.assign(count, v.size);
        if (mode == Mode::Grouped) {
            // Only these three entries are visible. B.Cu falls back to In1.Cu.
            const double inner = widths.try_emplace("In1.Cu", v.size).first->second;
            widths.try_emplace("B.Cu", inner);
            for (std::size_t i = 1; i + 1 < count; ++i) stack->sizes[i] = inner;
        }
        for (const auto& [name, size] : widths) {
            if (mode == Mode::Grouped && name != "F.Cu" && name != "In1.Cu" && name != "B.Cu") continue;
            // HitTest includes even the sizes of layers outside the via's span.
            stack->widest = std::max(stack->widest, size);
            // ForEachUniqueLayer also visits saved entries on disabled
            // copper layers. They affect size rules but do not add copper.
            const int layer = b_.layer_index(name);
            if (layer < 0 || layer >= 64) {
                b_.incomplete_geometry = true;
                notes_.add("via padstack rules on a disabled layer not checked", via.line);
                continue;
            }
            const auto i = static_cast<std::size_t>(layer);
            if (i >= stack->sizes.size()) stack->sizes.resize(i + 1, v.size);
            stack->sizes[i] = size;
            stack->rule_layers |= std::uint64_t{1} << layer;
        }
        v.stack = std::move(stack);
    }

    void read_via(const SNode& n) {
        Via v;
        const auto* tent = n.find("tenting");
        v.tented = tent ? tenting(*tent, tented_) : tented_;
        v.at = point(req(n, "at"));
        const SNode *size = nullptr, *drill = nullptr, *layers = nullptr;
        bool has_stack = false, through_pair = true;
        for (const auto& a : n.items) {
            if (a.is_list) {
                const auto& h = a.head();
                if (h == "size") size = &a;
                else if (h == "drill") drill = &a;
                else if (h == "layers") {
                    layers = &a;
                    through_pair = v.type == ViaType::Through;
                } else if (h == "padstack") has_stack = true;
                if (h == "padstack" || h == "backdrill" || h == "tertiary_drill" ||
                    h == "front_post_machining" || h == "back_post_machining") v.complex_bore = true;
                continue;
            }
            if (a.quoted) continue;
            if (a.atom == "micro") v.type = ViaType::Micro;
            else if (a.atom == "blind") v.type = ViaType::Blind;
            else if (a.atom == "buried") v.type = ViaType::Buried;
        }
        v.size = size_of(size ? *size : req(n, "size"));
        v.drill = size_of(drill ? *drill : req(n, "drill"));
        if (has_stack) read_via_stack(n, v);
        v.micro = v.type == ViaType::Micro;
        v.layer_to = static_cast<int>(b_.copper_layers.size()) - 1;
        v.layers = v.span = b_.enabled_mask();
        if (layers && layers->size() >= 3) {
            const int l0 = b_.layer_index(layers->atom_at(1)), l1 = b_.layer_index(layers->atom_at(2));
            if (l0 < 0 || l1 < 0) {
                b_.incomplete_geometry = true;
                notes_.add("via with a layer that is not copper skipped", n.line);
                ++b_.skipped_items;
                return;
            }
            // SetLayerPair normalises a through via to F.Cu and B.Cu at
            // the time it reads the layers. A later type cannot undo this.
            if (!through_pair) via_layers(v, l0, l1);
        } else {
            notes_.add("via without two layers treated as through-hole", n.line);
        }
        v.drill_start = v.layer_from;
        v.drill_end = v.layer_to;
        if (flag(n.find("remove_unused_layers")))
            v.unused = flag(n.find("keep_end_layers")) ? UnusedLayers::RemoveExceptStartEnd : UnusedLayers::RemoveAll;
        if (flag(n.find("start_end_only"))) v.unused = UnusedLayers::StartEndOnly;
        if (const SNode* z = n.find("zone_layer_connections")) v.zone_connections = copper_mask(*z);
        v.bores = read_bores(n);
        v.net = net_of(n);
        v.free = flag(n.find("free"));
        v.locked = locked(n);
        if (const auto* td = n.find("teardrops")) read_teardrops(*td, v.teardrops);
        auto option = [](const SNode* f) -> std::optional<bool> {
            if (!f || f->size() < 2 || f->items[1].atom == "none") return {};
            return flag(f);
        };
        auto sides = [&](const SNode* field, std::optional<bool> (&values)[2]) {
            if (!field) return;
            values[0] = option(field->find("front"));
            values[1] = option(field->find("back"));
            // Legacy (tenting front back).
            for (const auto& word : field->items) {
                if (word.atom == "front") values[0] = true;
                if (word.atom == "back") values[1] = true;
                if (word.atom == "none") values[0] = values[1] = std::nullopt;
            }
        };
        // parsePCB_VIA treats absent protection as off before KiCad 10.
        // Only tenting could use the stackup in those files.
        if (version_ < 20250228) {
            v.covering[0] = v.covering[1] = false;
            v.plugging[0] = v.plugging[1] = false;
            v.capping = v.filling = false;
        }
        sides(n.find("tenting"), v.tenting);
        sides(n.find("covering"), v.covering);
        sides(n.find("plugging"), v.plugging);
        if (const auto* capping = n.find("capping")) v.capping = option(capping);
        if (const auto* filling = n.find("filling")) v.filling = option(filling);
        v.uuid = uuid_of(n);
        v.line = n.line;
        v.preceding_tracks = static_cast<int>(b_.tracks.size());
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

    void add_edge(const SNode& n, int item, Vec a, Vec b, const Arc* arc = nullptr, bool filled = false, int fill_poly = -1) {
        EdgeSeg e;
        e.footprint = edge_footprint_;
        e.a = a;
        e.b = b;
        if (arc) {
            e.curved = true;
            e.geom = *arc;
        }
        e.item = item;
        e.width = stroke_width(n);
        e.filled = filled;
        e.fill_poly = fill_poly;
        e.kind = n.head();
        e.uuid = uuid_of(n);
        e.line = n.line;
        b_.edges.push_back(std::move(e));
    }

    using FillMode = OutlineGraphic::Fill;

    static void set_drawn(EdgeSeg& e, Vec centre, Vec start, Vec end) {
        auto whole = [](Vec v) { return Vec{std::round(v.x), std::round(v.y)}; };
        e.drawn_centre = whole(centre);
        e.drawn_start = whole(start);
        e.drawn_end = whole(end);
    }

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
    void read_text_layer(const SNode& n) {
        if (n.head() != "target") {
            const auto [layer_name, edge_uuid] = layer_and_uuid(n);
            if (layer_name == "Edge.Cuts") {
                auto [text, fld] = item_text_and_field(n);
                b_.edge_texts.push_back({n.head(), text_position(n, nullptr), edge_uuid, -1, n.line, std::move(text), std::move(fld)});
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
    }

    // Footprint children are stored in the footprint's frame: rotated, then moved.
    struct Placement {
        Vec at;
        double angle = 0;
        Vec operator()(Vec p) const { return rotate_board(p, angle) + at; }
    };

    int other_layer(std::string_view name) { return kTechLayer + b_.tech_index(name); }

    static bool is_fp_shape(std::string_view h) {
        return h == "fp_line" || h == "fp_arc" || h == "fp_circle" || h == "fp_rect" || h == "fp_poly" || h == "fp_curve";
    }

    void add_other_graphic(const SNode& n, std::string_view layer, int fp, const Placement& place, std::optional<double> local) {
        if (local) {
            b_.local_shape_mask_margin = std::max(b_.local_shape_mask_margin, *local);
            return;
        }
        CopperGraphic g;
        g.layer = other_layer(layer);
        g.footprint = fp;
        g.line = n.line;
        g.uuid = uuid_of(n);
        g.kind = n.head();
        g.geom = graphic_shape(n, fp, place, false);
        b_.other_graphics.push_back(std::move(g));
    }

    using LineGroups = std::vector<std::pair<int, std::shared_ptr<CopperGraphic::DeferredLines>>>;

    void add_skipped_other_graphic(const SNode& c, int fp, const Placement& place, bool grouped, LineGroups& groups) {
        // Only fast_skip_fp_graphic skips User.N lines during a full graphics read.
        if (!(b_.read & reads::kCopperGraphics) || c.head() != "fp_line") return;
        const std::string_view raw = text_.substr(c.raw_begin, c.raw_end - c.raw_begin);
        const auto at = raw.find("(layer \"User.");
        if (at == std::string_view::npos) return;
        const auto start = at + 8;
        const auto end = raw.find('"', start);
        if (end == std::string_view::npos) return;
        if (grouped) {
            // Individual UUIDs matter for group selection.
            const auto n = parse_sexpr(raw);
            add_other_graphic(n, graphic_layer(n), fp, place, {});
            b_.other_graphics.back().line = c.line;
            return;
        }
        const int layer = other_layer(raw.substr(start, end - start));
        auto it = std::find_if(groups.begin(), groups.end(), [&](const auto& pair) { return pair.first == layer; });
        if (it == groups.end()) {
            auto lines = std::make_shared<CopperGraphic::DeferredLines>();
            lines->at = place.at;
            lines->angle = place.angle;
            auto& g = b_.other_graphics.emplace_back();
            g.layer = layer;
            g.footprint = fp;
            g.line = c.line;
            g.kind = c.head();
            g.geom.shape = GraphicShape::Line;
            g.deferred_lines = lines;
            groups.emplace_back(layer, std::move(lines));
            it = std::prev(groups.end());
        }
        auto& batches = it->second->batches;
        if (batches.empty() || batches.back().size() >= 65536) batches.emplace_back();
        batches.back().append(raw);
    }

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
                    const double a = req(n, "angle").number_at(1);
                    if (!std::isfinite(a) || std::abs(a) > 720) throw ParseError("arc angle out of range", n.line);
                    g.sweep = a;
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

    // An arc of the outline as KiCad places it: the centre is found in the footprint's own frame,
    // then turned.
    void add_drawn_arc(const SNode& n, int item, Vec s, Vec m, Vec e, const Placement& place) {
        Arc a;
        bool curved = false;
        DrawnArc placed{};
        const bool straight = kicad_straight_arc(s, m, e);
        if (!straight && (make_arc(s, m, e, a) || (s.x == e.x && s.y == e.y))) {
            const DrawnArc d = drawn_arc(s, m, e);
            placed = {place(d.centre), place(d.start), place(d.end)};
            const ArcPoints q = shape_arc_points(placed);
            curved = make_kicad_arc(q.start, q.mid, q.end, a);
        }
        add_edge(n, item, place(s), place(e), curved ? &a : nullptr);
        b_.edges.back().straight_arc = straight;
        if (curved) {
            // KiCad can round an arc centre onto the diameter. For the physical
            // groove test, check the right angle at the original middle point.
            // A 1 nm offset along a large diameter can leave a dot product
            // of just 1 nm². Keep the product error as in kicad_straight_arc.
            const Vec u = m - s, v = m - e;
            const double y = u.y * v.y;
            const double d = std::fma(u.x, v.x, y) + std::fma(u.y, v.y, -y);
            b_.edges.back().off_semicircle = d != 0;
            set_drawn(b_.edges.back(), placed.centre, placed.start, placed.end);
        }
    }

    // EDA_SHAPE::SetCornerRadius: at most half of the shorter side, in whole nm.
    static double corner_radius(double r, Vec a, Vec b) {
        return std::clamp(r, 0.0, std::floor(std::min(std::abs(b.x - a.x), std::abs(b.y - a.y)) / 2));
    }

    // A rectangle with rounded corners (r > 0), as KiCad divides it (ROUNDRECT::TransformToPolygon):
    // sides and quarter circles, or two half circles when a side has no straight part. The pieces
    // go round in one direction, each from the end of the one before.
    void add_round_rect(const SNode& n, int item, Vec a, Vec b, double r, const Placement& place, bool solid) {
        // KiCad turns the two corners by a multiple of 90 degrees and divides the result. At
        // other angles it makes a polygon first, and then turns that. A filled rectangle is
        // measured as a polygon too.
        const bool square = std::fmod(place.angle, 90.0) == 0;
        const bool polygon = !square || fill_of(n, "rect", stroke_width(n), true);
        if (polygon) {
            b_.incomplete_geometry = true;
            notes_.add("rounded Edge.Cuts rectangle not fully checked: KiCad measures a polygon", n.line);
        }
        if (square) {
            a = place(a);
            b = place(b);
        }
        const Placement last = square ? Placement{} : place;
        const Vec lo{std::min(a.x, b.x), std::min(a.y, b.y)}, hi{std::max(a.x, b.x), std::max(a.y, b.y)};
        std::vector<Vec> ring;
        auto side = [&](Vec from, Vec to) {
            if (from.x == to.x && from.y == to.y) return;  // a circle has no sides
            add_edge(n, item, last(from), last(to));
        };
        auto arc = [&](Vec c, Vec from, Vec to, Vec out) {  // `out`: the direction of its middle
            const Vec mid{std::round(c.x + out.x * r), std::round(c.y + out.y * r)};
            add_drawn_arc(n, item, from, mid, to, last);
            if (solid) append_arc_points(ring, last(from), last(mid), last(to));
        };
        constexpr double h = 0.70710678118654752440;  // M_SQRT1_2
        const double x0 = lo.x + r, x1 = hi.x - r, y0 = lo.y + r, y1 = hi.y - r;  // the arcs' centres
        if (y0 == y1) {
            side({x0, lo.y}, {x1, lo.y});
            arc({x1, y0}, {x1, lo.y}, {x1, hi.y}, {1, 0});
            side({x1, hi.y}, {x0, hi.y});
            arc({x0, y0}, {x0, hi.y}, {x0, lo.y}, {-1, 0});
        } else if (x0 == x1) {
            arc({x0, y0}, {lo.x, y0}, {hi.x, y0}, {0, -1});
            side({hi.x, y0}, {hi.x, y1});
            arc({x0, y1}, {hi.x, y1}, {lo.x, y1}, {0, 1});
            side({lo.x, y1}, {lo.x, y0});
        } else {
            side({x0, lo.y}, {x1, lo.y});
            arc({x1, y0}, {x1, lo.y}, {hi.x, y0}, {h, -h});
            side({hi.x, y0}, {hi.x, y1});
            arc({x1, y1}, {hi.x, y1}, {x1, hi.y}, {h, h});
            side({x1, hi.y}, {x0, hi.y});
            arc({x0, y1}, {x0, hi.y}, {lo.x, y1}, {-h, h});
            side({lo.x, y1}, {lo.x, y0});
            arc({x0, y0}, {lo.x, y0}, {x0, lo.y}, {-h, -h});
        }
        if (solid) b_.edge_areas.push_back({item, Polygon({std::move(ring)}), {}, 0});
    }

    void read_graphic(const SNode& n) {
        const auto local = mask_margin(n);
        b_.shape_mask_margin = std::max(b_.shape_mask_margin, local.value_or(b_.mask_margin));
        const auto layer = graphic_layer(n);
        if (layer == "Edge.Cuts") {
            if (b_.read & reads::kOutline) {
                board_outline_.push_back(outline_graphic(n));
                add_outline(n, Placement{}, board_outline_.back());
            }
        } else if (const int l = b_.copper_index(layer); l >= 0) {
            if (b_.read & reads::kCopperGraphics) {
                add_graphic(n, l, -1, Placement{});
                add_sliver_graphic(n, Placement{}, l, -1);
            }
        } else if (surface_layer(layer)) {
            add_graphic(n, other_layer(layer), -1, Placement{});
        } else {
            // A layer mask can select a disabled copper layer (e.g. *In.Cu on a two-layer
            // board). KiCad keeps each graphic as a separate node with no common layer.
            int key;
            if (copper_order_key(layer, key)) {
                if (b_.read & reads::kCopperGraphics) add_graphic(n, -1, -1, Placement{});
                const int disabled = b_.layer_index(layer);
                if (b_.disabled(disabled)) add_disabled(n, disabled, place_of(n), uuid_of(n), n.head());
            } else add_other_graphic(n, layer, -1, Placement{}, local);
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
        GraphicOutline out;
        for (const auto& p : pts.items) {
            if (!p.is_list) continue;
            if (p.head() == "xy") append_outline_point(out.points, point(p));
            else if (p.head() == "arc") out.arc(point(req(p, "start")), point(req(p, "mid")), point(req(p, "end")));
        }
        return std::move(out.points);
    }

    static bool surface_layer(std::string_view layer) {
        return surface_layer_bit(layer) != 0 && layer != "Edge.Cuts";
    }

    // Keep the original shape for rule properties, even when the edge check splits it.
    static GraphicGeom graphic_shape(const SNode& n, int footprint, const Placement& place, bool edge) {
        GraphicGeom s;
        const std::string h = n.head().substr(3);
        if (h == "line") {
            s.shape = GraphicShape::Line;
            s.pts = {point(req(n, "start")), point(req(n, "end"))};
        } else if (h == "arc") {
            s.shape = GraphicShape::Arc;
            if (const SNode* angle = n.find("angle"); angle && !n.find("mid")) {
                // Before KiCad 6: the centre, the start and the angle.
                const Vec c = point(req(n, "start")), from = point(req(n, "end")) - c;
                const double a = angle->number_at(1);
                if (!std::isfinite(a) || std::abs(a) > 720) throw ParseError("arc angle out of range", n.line);
                // SetArcAngleAndEnd uses the angle only to find the end.
                // rotate_board reduces the turn. A negative angle exchanges the ends.
                DrawnArc arc{place(c), place(from + c), place(rotate_board(from, -a) + c)};
                if (a < 0) std::swap(arc.start, arc.end);
                const auto points = shape_arc_points(arc);
                s.pts = {arc.start, points.mid, arc.end};
                s.arc_centre = arc.centre;
                s.legacy_arc = true;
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
            if (const SNode* r = n.find("radius")) {
                // EDA_SHAPE::SetCornerRadius limits the property before footprint rotation.
                const double side = std::min(std::abs(b.x - a.x), std::abs(b.y - a.y));
                s.corner_radius = std::clamp(coord(*r, 1), 0.0, std::trunc(side / 2));
            }
        } else if (h == "poly") {
            s.shape = GraphicShape::Poly;
            s.pts = outline_points(req(n, "pts"));
        } else {  // curve
            s.shape = GraphicShape::Curve;
            for (const auto& p : req(n, "pts").items)
                if (p.is_list && p.head() == "xy") s.pts.push_back(point(p));
            if (s.pts.size() != 4) throw ParseError("'" + n.head() + "' needs four points", n.line);
        }
        s.width = stroke_width(n, !edge);
        s.filled = fill_of(n, h, s.width, edge);
        s.locked = locked(n);
        s.soldermask = has_mask(n);
        if (const auto* m = n.find("solder_mask_margin")) s.mask_margin = coord(*m, 1);
        if (const auto* stroke = n.find("stroke")) {
            if (const auto* style = stroke->find("type")) {
                const auto& name = style->atom_at(1);
                if (name == "dash") s.style = "Dashed";
                if (name == "dot") s.style = "Dotted";
                if (name == "dash_dot") s.style = "Dash-Dot";
                if (name == "dash_dot_dot") s.style = "Dash-Dot-Dot";
            }
        }
        if (s.filled) s.fill = "Solid";
        if (const auto* fill = n.find("fill"))
            for (const auto& word : fill->items) {
                const auto& name = word.is_list ? word.head() : word.atom;
                if (name == "hatch") s.fill = "Hatch";
                if (name == "reverse_hatch") s.fill = "Reverse Hatch";
                if (name == "cross_hatch") s.fill = "Cross-hatch";
            }
        if (s.width <= 0 && !s.filled) s.width = to_nm(0.1);  // KiCad: only a filled shape may have no width
        if (!s.legacy_arc) place_graphic(s, place.at, place.angle);
        return s;
    }

    void add_graphic(const SNode& n, int layer, int footprint, const Placement& place) {
        if (const auto* fill = n.find("fill"); fill && (fill->size() < 2 || fill->items[1].is_list)) {
            if (footprint < 0) b_.unread_connections = true;
            unread("graphic with an unsupported fill", n.line);
            return;
        }
        CopperGraphic g;
        g.kind = n.head();
        g.geom = graphic_shape(n, footprint, place, false);
        g.copper = build_graphic_copper(g.geom);
        if (g.copper.parts.empty()) {
            if (footprint < 0) b_.unread_connections = true;
            unread("graphic without copper geometry", n.line);
            return;
        }
        g.layer = layer;
        if (layer < 0) g.disabled_layer = graphic_layer(n);
        g.footprint = footprint;
        if (footprint < 0) {
            g.net = net_of(n);
            g.has_net = n.find("net") != nullptr;
        }
        g.uuid = uuid_of(n);
        g.line = n.line;
        const bool non_copper = layer >= kTechLayer;
        const bool mask_only = non_copper &&
                               b_.tech_layers[static_cast<std::size_t>(layer - kTechLayer)].first.ends_with(".Mask");
        const auto m_sides = mask_layers(n.find("layers"));
        g.mask = mask_only || m_sides[0] || m_sides[1];
        g.local_mask_margin = mask_margin(n);
        g.mask_margin = g.local_mask_margin.value_or(b_.mask_margin);
        if (!g.geom.filled) g.mask_margin = std::max(g.mask_margin, -half_of(g.geom.width));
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
        if (where.empty()) b_.unread_connections = true;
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
            skip_slivers_of(n, n.head() == "table");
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

    // In 10.0.9 parsePCB_TEXT clears the cache by setting visibility on
    // board text and angle on footprint text. A board text box keeps it.
    // LinebreakText can insert breaks at spaces. Without font metrics we can
    // verify the shown text only for literal lines with no spaces.
    static PolySet box_glyphs(const SNode& n, const Text& t) {
        if (t.value.empty() || t.value.find_first_of(" \t\r{}\\") != std::string::npos ||
            t.value.find("<<<ESC_DOLLAR:") != std::string::npos || t.value.find("<<<ESC_AT:") != std::string::npos)
            return {};
        const SNode* cache = n.find("render_cache");
        if (!cache || cache != &n.items.back() || cache->size() < 4 || cache->atom_at(1) != t.value ||
            cache->number_at(2) != t.angle)
            return {};
        PolySet glyphs;
        for (std::size_t i = 3; i < cache->size(); ++i) {
            const SNode& polygon = cache->items[i];
            if (polygon.head() != "polygon" || polygon.size() < 2) return {};
            auto& glyph = glyphs.emplace_back();
            for (std::size_t j = 1; j < polygon.size(); ++j) {
                const SNode& pts = polygon.items[j];
                if (pts.head() != "pts") return {};
                auto& ring = j == 1 ? glyph.outline : glyph.holes.emplace_back();
                for (std::size_t k = 1; k < pts.size(); ++k) {
                    const SNode& xy = pts.items[k];
                    if (xy.head() != "xy" || xy.size() != 3) return {};
                    const Vec p = point(xy);
                    if (p.x < INT32_MIN || p.x > INT32_MAX || p.y < INT32_MIN || p.y > INT32_MAX) return {};
                    const polyset::Point q{static_cast<std::int32_t>(p.x), static_cast<std::int32_t>(p.y)};
                    if (ring.empty() || ring.back() != q) ring.push_back(q);
                }
                if (ring.size() > 1 && ring.back() == ring.front()) ring.pop_back();
                if (ring.size() < 3) return {};
            }
        }
        return glyphs;
    }

    // parseEDA_TEXT stores height first. GetEffectiveTextPenWidth uses width
    // for the automatic pen, then limits every pen to a quarter of the short side.
    void read_text(const SNode& n, int fp, const Placement& place, const SNode* parent = nullptr, bool back = false) {
        const bool field = n.head() == "property";
        const std::string_view key = field && n.size() > 1 ? std::string_view(n.items[1].atom) : std::string_view{};
        if (key == "ki_fp_filters" || key == "Footprint") return;
        const bool user_field = field && key != "Reference" && key != "Value" && key != "Datasheet" && key != "Description";
        Text t;
        t.locked = locked(parent ? *parent : n);
        t.keep_upright = fp >= 0 && !flag(n.find("unlocked"));
        if (field) t.field = key;
        if (n.head() == "fp_text" && n.size() > 1) {
            if (n.items[1].atom == "value") t.field = "Value";
            if (n.items[1].atom == "reference") t.field = "Reference";
        }
        const std::size_t content = field || n.head() == "fp_text" ? 2 : 1;
        if (n.size() > content && !n.items[content].is_list) t.value = n.items[content].atom;
        t.hidden = n.head() != "gr_text" && hidden(n);
        const bool box = n.head().ends_with("_box");
        // DRC_TEST_PROVIDER_DISALLOW visits hidden copper fields.
        // DRC_TEST_PROVIDER_SOLDER_MASK visits hidden mask text items when healing the mask.
        // DRC_RTREE::Insert skips only hidden PCB_FIELD items (property / fp_text),
        // keeping copper, silkscreen and solder-mask geometry for hidden PCB_TEXTBOX items
        // (fp_text_box / gr_text_box).
        if (t.hidden && (parent || (!box && !own_layer_is_copper(n, false) && !sides(n.find("layer"), ".Mask")))) return;
        t.footprint = fp;
        t.line = n.line;
        t.uuid = uuid_of(n);
        const SNode* layer = n.find("layer");
        const SNode* at = n.find("at");
        if (parent && parent->head() == "dimension") {
            t.kind = Text::Dimension;
            if (const auto* type = parent->find("type"); type && type->atom_at(1) == "leader") t.kind = Text::Leader;
            if (t.uuid.empty()) t.uuid = uuid_of(*parent);
            if (const auto* pts = parent->find("pts")) {
                at = pts->find("xy");
                // PCB_DIM_ALIGNED measures between the two points, even when the saved
                // label has fewer decimal places. The report uses the displayed label.
                const auto* type = parent->find("type");
                const auto* format = parent->find("format");
                if (type && type->atom_at(1) == "aligned" && format && format->find("units") &&
                    format->find("units")->atom_at(1) == "2" && !format->find("override_value")) {
                    const auto ends = pts->find_all("xy");
                    const auto* digits = format->find("precision");
                    const auto places = digits ? digits->number_at(1) : 4;
                    if (ends.size() == 2 && places >= 0 && places <= 5) {
                        std::ostringstream label;
                        label.precision(static_cast<int>(places));
                        label << std::fixed << std::round(length(point(*ends[1]) - point(*ends[0]))) / 1e6;
                        t.value = label.str();
                        if (flag(format->find("suppress_zeroes")) && places > 0) {
                            while (t.value.back() == '0') t.value.pop_back();
                            if (t.value.back() == '.') t.value.pop_back();
                        }
                        const auto* suffix = format->find("units_format");
                        if (!suffix || suffix->atom_at(1) == "1") t.value += " mm";
                        else if (suffix->atom_at(1) == "2") t.value += " (mm)";
                        if (const auto* prefix = format->find("prefix")) t.value = prefix->atom_at(1) + t.value;
                        if (const auto* end = format->find("suffix")) t.value += end->atom_at(1);
                    }
                }
            }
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
        t.layer = b_.layer_index(name);
        if (t.hidden && box && t.layer < 0 && name != "F.SilkS" && name != "B.SilkS" && name != "F.Mask" && name != "B.Mask") return;
        if (t.layer < 0) t.layer = other_layer(name);
        if (at && at->size() > 3 && !at->items[3].is_list && at->items[3].atom != "unlocked")
            t.angle = at->number_at(3);
        if (at && !at->items.empty() && at->items.back().atom == "unlocked") t.keep_upright = false;
        if (const auto* angle = n.find("angle")) t.angle = angle->number_at(1);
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
                for (const auto& word : justify->items) {
                    if (word.atom == "mirror") t.mirrored = true;
                    if (word.atom == "left") t.horizontal = "Left";
                    if (word.atom == "right") t.horizontal = "Right";
                    if (word.atom == "top") t.vertical = "Top";
                    if (word.atom == "bottom") t.vertical = "Bottom";
                }
            if (const auto* font = effects->find("font")) {
                if (const auto* size = font->find("size")) {
                    t.height = std::clamp(size_of(*size), 1000.0, 250000000.0);
                    width = coord(*size, 2);
                    if (width < 0) throw ParseError("negative text width", size->line);
                    width = std::clamp(width, 1000.0, 250000000.0);
                }
                if (const auto* pen = font->find("thickness")) t.thickness = size_of(*pen);
                if (const auto* face = font->find("face"); face && !face->atom_at(1).empty()) {
                    t.font = face->atom_at(1);
                    t.outline = !t.font.starts_with("KiCad Font");
                }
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
        if (t.outline && fp < 0 && n.head() == "gr_text_box") t.glyphs = box_glyphs(n, t);
        // Match DRC_RTREE::Insert: skip hidden PCB_FIELD items, not hidden PCB_TEXTBOX items.
        const bool invisible_field = t.hidden && t.kind != Text::Box;
        if (!parent && !invisible_field && n.find("layers") && own_layer_is_copper(n, false)) {
            unread("text with a layer list", n.line);
        } else if (!parent && (name == "F.SilkS" || name == "B.SilkS") && !invisible_field) {
            const auto reason = read_strokes(n, t, place, true);
            if (!reason.empty()) {
                ++b_.items_not_checked;
                notes_.add(std::string(reason) + " on " + name + ": silkscreen clearance not fully checked", n.line);
            }
        } else if (!parent && (name == "F.Mask" || name == "B.Mask")) {
            if (t.kind == Text::Box) {
                if (const auto* pts = n.find("pts")) {
                    bool ok = true;
                    std::vector<Vec> poly;
                    for (const auto& p : pts->items) {
                        if (!p.is_list) continue;
                        if (p.head() == "xy") poly.push_back(place(point(p)));
                        else ok = false;
                    }
                    if (ok && poly.size() >= 3) t.mask_box = std::move(poly);
                } else if (const auto* start = n.find("start"); start && n.find("end")) {
                    Vec a = point(*start), b = point(*n.find("end"));
                    if (a.x > b.x) std::swap(a.x, b.x);
                    if (a.y > b.y) std::swap(a.y, b.y);
                    t.mask_box = {place(a), place({b.x, a.y}), place(b), place({a.x, b.y})};
                }
                if (!t.mask_box.empty()) {
                    t.mask_box_border = -1;
                    double bw = -1;
                    if (const auto* stroke = n.find("stroke"))
                        if (const auto* w = stroke->find("width")) bw = coord(*w, 1);
                    const auto* border = n.find("border");
                    const bool enabled = border ? flag(border) : (version_ && version_ < 20230825 && bw >= 0);
                    if (enabled) t.mask_box_border = bw;
                }
            }
            const auto reason = read_strokes(n, t, place, false);
            if (!reason.empty() && (!invisible_field || b_.mask_min_width > 0)) {
                ++b_.items_not_checked;
                const char* check = invisible_field ? ": silkscreen clearance not fully checked"
                                                    : ": silkscreen clearance and solder mask bridges not fully checked";
                notes_.add(std::string(reason) + " on " + name + check, n.line);
            }
        } else if (!parent && !invisible_field) {
            if (b_.disabled(t.layer)) {
                // IsOnCopperLayer includes disabled layers in the edge provider.
                const auto reason = read_strokes(n, t, place);
                if (!reason.empty()) unread(reason, n.line);
            } else if (static_cast<std::size_t>(t.layer) < b_.copper_layers.size() && !n.find("layers")) {
                const auto reason = read_strokes(n, t, place);
                if (!reason.empty()) {
                    skip_slivers(t.layer);
                    unread(reason, n.line);
                } else {
                    if (!t.strokes.empty()) ++b_.copper_texts;
                    if (box) {
                        // PCB_TEXTBOX fills the box and strokes its enabled border.
                        PadPrimitive body;
                        body.kind = PadPrimitive::Kind::Rect;
                        body.a = t.at;
                        body.b = place(point(req(n, "end")));
                        body.filled = true;
                        const auto* border = n.find("border");
                        if (border ? flag(border) : version_ && version_ < 20230825)
                            body.width = std::max(0.0, stroke_width(n));
                        b_.sliver_graphics.push_back({t.layer, fp, std::move(body), false});
                    } else if (!t.strokes.empty()) {
                        auto hull = sliver_text_hull(t);
                        if (hull) b_.sliver_graphics.push_back({t.layer, fp, std::move(*hull), false});
                        else skip_slivers(t.layer);
                    }
                }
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
        if ((silk || b_.disabled(t.layer)) && t.knockout && !box && std::fmod(style.angle, 90) == 0) {
            // Keep the strokes as holes. The edge check subtracts them at
            // the project's max_error. Silk only supports the outer frame.
            t.knockout = false;
            const auto reason = stroke_text(t, value, style);
            t.knockout = true;
            if (!reason.empty() || !silk) return reason;
            return "knockout text interior";
        }
        return stroke_text(t, value, style);
    }

    // An outline graphic (gr_* or fp_* on Edge.Cuts), placed.
    void add_outline(const SNode& n, const Placement& place, OutlineGraphic& graphic) {
        const std::size_t before = b_.edges.size();
        const std::string h = n.head().substr(3);  // gr_ or fp_
        const FillMode fill = fill_mode(n, h, stroke_width(n), true);
        int item = next_edge_item_;
        const std::size_t first_piece = b_.edges.size();
        std::optional<Vec> rect_position;
        const bool solid = fill == FillMode::Solid;
        if (h == "line") {
            add_edge(n, item, place(point(req(n, "start"))), place(point(req(n, "end"))));
        } else if (h == "arc") {
            if (!n.find("mid")) {
                b_.incomplete_geometry = true;
                notes_.add("outline arc in the pre-KiCad-6 format (no mid point) skipped: checks against the board outline are not complete", n.line);
                ++b_.skipped_items;
                return;
            }
            const Vec s = point(req(n, "start")), m = point(req(n, "mid")), e = point(req(n, "end"));
            add_drawn_arc(n, item, s, m, e, place);
        } else if (h == "circle") {
            Vec c = place(point(req(n, "center")));
            const Vec end = place(point(req(n, "end")));
            Arc a = full_circle(c, length(end - c));
            a.s = a.e = end;
            a.mid = c * 2 - end;
            a.a0 = std::atan2(end.y - c.y, end.x - c.x);
            // A solid or hatched circle is a disc in KiCad's edge clearance test.
            add_edge(n, item, a.s, a.e, &a, fill != FillMode::None);
            set_drawn(b_.edges.back(), c, end, end);
        } else if (h == "curve") {
            add_edge(n, item, place(graphic.a), place(graphic.b));
            b_.edges.back().controls = std::pair{place(graphic.c1), place(graphic.c2)};
        } else if (h == "rect") {
            const Vec a = point(req(n, "start")), b = point(req(n, "end"));
            const SNode* radius = n.find("radius");
            const double r = radius ? corner_radius(coord(*radius, 1), a, b) : 0;
            // EDA_SHAPE::getPosition returns the start of a rectangle. Rotation
            // by a non-cardinal angle makes a polygon, which uses its first vertex.
            if (std::fmod(place.angle, 90.0) == 0) rect_position = place(a);
            else if (r == 0) rect_position = place({std::min(a.x, b.x), std::min(a.y, b.y)});
            if (r > 0) {
                add_round_rect(n, item, a, b, r, place, solid);
                for (std::size_t i = first_piece; i < b_.edges.size(); ++i) b_.edges[i].corner_radius = r;
            } else {
                const Vec pts[] = {place(a), place({b.x, a.y}), place(b), place({a.x, b.y}), place(a)};
                // KiCad converts non-solid-fill Edge.Cuts rectangles (none and hatch) to segments;
                // solid-fill rectangles stay filled SHAPE_SIMPLE polygons in copper_edge_clearance.
                int poly_idx = -1;
                if (solid) {
                    poly_idx = static_cast<int>(b_.edge_polys.size());
                    b_.edge_polys.emplace_back(std::vector<std::vector<Vec>>{{pts[0], pts[1], pts[2], pts[3]}});
                }
                for (int i = 0; i < 4; ++i) add_edge(n, item, pts[i], pts[i + 1], nullptr, solid, poly_idx);
            }
        } else if (h == "poly") {  // straight runs between points, arcs where given; closed
            Vec first{}, last{};
            bool any = false;
            int pieces = 0;
            const std::size_t edge_start = b_.edges.size();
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
                    // Build the polygon in the footprint frame, then place its vertices.
                    const auto pts = polygon_arc_points(point(req(p, "start")), point(req(p, "mid")), point(req(p, "end")));
                    const Vec s = place(pts.front()), e = place(pts.back());
                    if (!any) first = s;
                    else if (last.x != s.x || last.y != s.y) add_edge(n, item, last, s);
                    for (std::size_t i = 1; i < pts.size(); ++i) add_edge(n, item, place(pts[i - 1]), place(pts[i]));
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
            if (solid && b_.edges.size() - edge_start >= 3) {
                // Use the same placed chords for the fill and the outline.
                std::vector<Vec> fill_ring;
                fill_ring.reserve(b_.edges.size() - edge_start);
                for (std::size_t i = edge_start; i < b_.edges.size(); ++i) fill_ring.push_back(b_.edges[i].a);
                const int poly_idx = static_cast<int>(b_.edge_polys.size());
                b_.edge_polys.emplace_back(std::vector<std::vector<Vec>>{std::move(fill_ring)});
                for (std::size_t ei = edge_start; ei < b_.edges.size(); ++ei) {
                    b_.edges[ei].filled = true;
                    b_.edges[ei].fill_poly = poly_idx;
                }
            }
        } else {
            // Without this piece, no check against the outline can show that the board is clean.
            b_.incomplete_geometry = true;
            notes_.add("outline graphic '" + n.head() + "' skipped: checks against the board outline are not complete", n.line);
            ++b_.skipped_items;
            return;
        }
        // Only add a silk target after the outline reader accepts the shape.
        // A skipped curve must keep its incomplete note and must not be parsed again.
        const auto previous = b_.surface.size();
        add_graphic(n, other_layer("Edge.Cuts"), edge_footprint_, place);
        if (b_.edges.size() > before && b_.surface.size() > previous) edge_surface_links_.emplace_back(b_.surface.size() - 1, before);
        b_.edge_shapes.push_back(graphic_shape(n, edge_footprint_, place, true));
        if (first_piece < b_.edges.size()) {
            Vec at = b_.edges[first_piece].a;
            if (h == "circle") at = b_.edges[first_piece].geom.c;
            else if (h == "arc" && !b_.edges[first_piece].straight_arc) {
                if (const SNode* mid = n.find("mid"))
                    at = place(drawn_arc(point(req(n, "start")), point(*mid), point(req(n, "end"))).centre);
                else
                    at = place(point(req(n, "start")));
            } else if (rect_position) at = *rect_position;
            else if (h == "rect") at = graphic_position(b_.edge_shapes.back());
            for (std::size_t i = first_piece; i < b_.edges.size(); ++i) b_.edges[i].at = at;
            graphic.report_pos = at;
        } else {
            graphic.report_pos = graphic_position(b_.edge_shapes.back());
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

    // KiCad's fill mode, with its legacy defaults for graphics that don't give one.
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
    static FillMode fill_mode(const SNode& n, std::string_view shape, double width, bool edge_cuts) {
        return fill_kind(n, shape, width, edge_cuts);
    }
    static bool fill_of(const SNode& n, std::string_view shape, double width, bool edge_cuts) {
        return fill_kind(n, shape, width, edge_cuts) != OutlineGraphic::Fill::None;
    }

    void skip_slivers(int layer) {
        if (layer >= 0 && layer < 64) b_.sliver_unread |= std::uint64_t{1} << layer;
    }

    void skip_slivers_of(const SNode& n, bool default_fcu) {
        bool named = false;
        auto mark = [&](auto& self, const SNode& node) -> void {
            for (const auto& c : node.items) {
                if (!c.is_list) continue;
                if (c.head() == "layer" || c.head() == "layers") {
                    named = true;
                    for (std::size_t i = 1; i < c.size(); ++i) {
                        if (c.items[i].is_list) continue;
                        const std::string& name = c.items[i].atom;
                        if (name == "*.Cu") {
                            for (std::size_t l = 0; l < b_.copper_layers.size(); ++l) skip_slivers(static_cast<int>(l));
                        } else if (name == "F&B.Cu") {
                            skip_slivers(0);
                            if (!b_.copper_layers.empty()) skip_slivers(static_cast<int>(b_.copper_layers.size()) - 1);
                        } else {
                            skip_slivers(b_.copper_index(name));
                        }
                    }
                } else {
                    self(self, c);
                }
            }
        };
        mark(mark, n);
        if (!named && default_fcu) skip_slivers(0);
    }

    static bool unsupported_drawing(const SNode& n) {
        const SNode* fill = n.find("fill");
        const SNode* radius = n.find("radius");
        return (radius && size_of(*radius) > 0) ||
               (fill && fill->size() > 1 && (fill->items[1].is_list || fill->atom_at(1).find("hatch") != std::string::npos));
    }

    void add_sliver_graphic(const SNode& n, const Placement& place, int layer, int footprint = -1) {
        if (unsupported_drawing(n)) {
            skip_slivers(layer);
            return;
        }
        const std::string kind = n.head().size() > 3 ? n.head().substr(3) : n.head();
        if (kind == "curve") {
            PadPrimitive p;
            p.width = stroke_width(n);
            if (p.width <= 0) p.width = to_nm(0.1);
            for (const auto& pt : req(n, "pts").items)
                if (pt.is_list && pt.head() == "xy") p.pts.push_back(place(point(pt)));
            if (p.pts.size() != 4) {
                skip_slivers(layer);
                return;
            }
            b_.sliver_graphics.push_back({layer, footprint, std::move(p), true});
            return;
        }
        if (kind == "arc" && !n.find("mid")) {
            if (const SNode* angle = n.find("angle")) {
                const Vec c = point(req(n, "start")), from = point(req(n, "end")) - c;
                const double a = angle->number_at(1);
                if (std::isfinite(a) && std::abs(a) <= 720) {
                    DrawnArc arc{place(c), place(from + c), place(rotate_board(from, -a) + c)};
                    if (a < 0) std::swap(arc.start, arc.end);
                    const auto points = shape_arc_points(arc);
                    PadPrimitive p;
                    p.kind = PadPrimitive::Kind::Arc;
                    p.width = stroke_width(n);
                    if (p.width <= 0) p.width = to_nm(0.1);
                    p.a = arc.start;
                    p.mid = points.mid;
                    p.b = arc.end;
                    b_.sliver_graphics.push_back({layer, footprint, std::move(p), false});
                    return;
                }
            }
            skip_slivers(layer);
            return;
        }
        FpGraphic g = fp_graphic(n, place, true);
        if (g.kind.empty()) {
            skip_slivers(layer);
            return;
        }
        PadPrimitive p;
        p.width = g.width;
        p.filled = g.filled;
        if (p.width <= 0 && !p.filled) p.width = to_nm(0.1);
        p.a = g.a;
        p.b = g.b;
        if (kind == "arc") {
            p.kind = PadPrimitive::Kind::Arc;
            p.mid = place(point(req(n, "mid")));
        } else if (kind == "circle") {
            p.kind = PadPrimitive::Kind::Circle;
            p.a = g.geom.c;
            p.b = place(point(req(n, "end")));
        } else if (kind == "rect" || kind == "poly") {
            p.kind = kind == "rect" ? PadPrimitive::Kind::Rect : PadPrimitive::Kind::Poly;
            p.pts = std::move(g.pts);
        }
        b_.sliver_graphics.push_back({layer, footprint, std::move(p), false});
    }

    // A graphic in board coordinates (courtyards and copper).
    FpGraphic fp_graphic(const SNode& n, const Placement& place, bool copper = false) {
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
            const Vec s = point(req(n, "start")), m = point(req(n, "mid")), e = point(req(n, "end"));
            g.a = place(s);
            g.b = place(e);
            g.mid = place(m);
            g.curved = !kicad_straight_arc(s, m, e) && make_arc(g.a, *g.mid, g.b, g.geom);
        } else if (h == "circle") {
            Vec c = place(point(req(n, "center")));
            g.mid = place(point(req(n, "end")));
            g.geom = full_circle(c, length(*g.mid - c));
            g.curved = true;
            g.a = g.geom.s;
            g.b = g.geom.e;
        } else if (h == "rect") {
            Vec a = point(req(n, "start")), b = point(req(n, "end"));
            g.pts = {place(a), place({b.x, a.y}), place(b), place({a.x, b.y})};
            // KiCad makes a polygon of a rectangle that is turned by other than a quarter turn,
            // and does not move its two corners with it (EDA_SHAPE::rotate).
            const bool upright = std::fmod(place.angle, 90) == 0;
            g.a = upright ? place(a) : a;
            g.b = upright ? place(b) : b;
        } else if (h == "poly") {
            const auto& pts = req(n, "pts").items;
            g.pts.reserve(pts.size());
            for (const auto& p : pts) {
                if (!p.is_list) continue;
                if (p.head() == "xy") {
                    g.pts.push_back(place(point(p)));
                } else if (p.head() == "arc") {
                    if (copper) {
                        std::vector<Vec> points;
                        if (!append_polygon_arc(points, point(req(p, "start")), point(req(p, "mid")), point(req(p, "end"))))
                            g.kind.clear();
                        for (Vec v : points) g.pts.push_back(place(v));
                    } else {
                        // KiCad makes the arc's points as it reads the file, before it places the
                        // footprint, with a fifth of its usual error (parseOutlinePoints).
                        std::vector<kicad_int::P> arc;
                        bool far = false;
                        for (const char* name : {"start", "mid", "end"}) {
                            const Vec v = point(req(p, name));
                            far |= std::abs(v.x) > kMaxCoordinate || std::abs(v.y) > kMaxCoordinate;
                            arc.push_back({std::llround(v.x), std::llround(v.y)});
                        }
                        if (!far) arc = arc_polyline(arc[0], arc[1], arc[2], kCourtyardShrink / 5);
                        for (const kicad_int::P& v : arc) g.pts.push_back(place({static_cast<double>(v.x), static_cast<double>(v.y)}));
                    }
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

    // The non-copper layers a (layer ...) or (layers ...) list names, as a bit mask over
    // non_copper_layer_index().
    static std::uint64_t other_layer_mask(const SNode* layers) {
        std::uint64_t m = 0;
        if (!layers) return m;
        for (std::size_t i = 1; i < layers->size(); ++i) {
            if (layers->items[i].is_list) continue;
            const std::string_view name = layers->items[i].atom;
            auto pair_bits = [&](std::string_view s) -> std::uint64_t {
                if (s == "Adhes" || s == "Adhesive") return (std::uint64_t{1} << 0) | (std::uint64_t{1} << 1);
                if (s == "Paste") return (std::uint64_t{1} << 2) | (std::uint64_t{1} << 3);
                if (s == "SilkS" || s == "Silkscreen") return (std::uint64_t{1} << 4) | (std::uint64_t{1} << 5);
                if (s == "Mask") return (std::uint64_t{1} << 6) | (std::uint64_t{1} << 7);
                if (s == "CrtYd" || s == "Courtyard") return (std::uint64_t{1} << 14) | (std::uint64_t{1} << 15);
                if (s == "Fab") return (std::uint64_t{1} << 16) | (std::uint64_t{1} << 17);
                return 0;
            };
            if (name.size() > 2 && name.substr(0, 2) == "*.") {
                m |= pair_bits(name.substr(2));
            } else if (name.size() > 4 && name.substr(0, 4) == "F&B.") {
                m |= pair_bits(name.substr(4));
            } else {
                int l = non_copper_layer_index(name);
                if (l >= 0 && l < 64) m |= std::uint64_t{1} << l;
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

    // KiCad's ZONE_CONNECTION (0 none .. 2 full, 3 PTH thermal); anything else reads as unset.
    static int zone_connection(const SNode& n) {
        double v = n.number_at(1);
        return v >= 0 && v <= 3 && v == std::floor(v) ? static_cast<int>(v) : -1;
    }

    static double ratio_of(const SNode& n) {
        double v = n.number_at(1);
        return std::clamp(v, 0.0, 0.5);
    }

    // One graphic as a pad primitive, in the frame of the file. False: not read, or read as
    // several (`chain`: the segments of a curve). `where` starts the notes.
    bool read_graphic(const SNode& c, const std::string& where, PadPrimitive& p, std::vector<PadPrimitive>& chain,
                      bool* sliver_incomplete = nullptr) {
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
                if (sliver_incomplete) *sliver_incomplete = true;
                notes_.add(where + " arc in the pre-KiCad-6 format skipped", c.line);
                return false;
            }
            p.kind = PadPrimitive::Kind::Arc;
            p.a = point(req(c, "start"));
            p.mid = point(req(c, "mid"));
            p.b = point(req(c, "end"));
            if (kicad_straight_arc(p.a, p.mid, p.b)) p.kind = PadPrimitive::Kind::Line;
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
            const SNode& pts = req(c, "pts");
            bool arcs = false;
            const bool track_sliver = sliver_incomplete && pts.find("arc") != nullptr;
            for (const auto& q : pts.items) {
                if (!q.is_list) continue;
                if (q.head() == "xy") {
                    p.pts.push_back(point(q));
                    p.chords.push_back(p.pts.back());
                    if (track_sliver) p.sliver_pts.push_back(p.pts.back());
                } else if (q.head() == "arc") {
                    const Vec s = point(req(q, "start")), m = point(req(q, "mid")), e = point(req(q, "end"));
                    const auto first = p.pts.size();
                    append_arc_points(p.pts, s, m, e);
                    p.arcs.push_back({first, p.pts.size(), s, m, e});
                    kicad_poly::append_arc(p.chords, s, m, e);
                    if (track_sliver && !append_polygon_arc(p.sliver_pts, s, m, e)) *sliver_incomplete = true;
                    arcs = true;
                    notes_.add("arc in a " + where + " polygon read as short chords", q.line);
                }
            }
            if (!arcs) p.chords.clear();
            if (shape == "curve") {
                if (sliver_incomplete) *sliver_incomplete = true;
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
            if (sliver_incomplete) *sliver_incomplete = true;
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
            if (c.head() == "gr_vector") ++g.custom_spokes;
            PadPrimitive p;
            p.proxy = c.head() == "gr_bbox" || c.head() == "gr_vector";  // not copper
            if (!p.proxy && unsupported_drawing(c)) g.sliver_incomplete = true;
            if (c.head() == "gr_arc" && !c.find("mid")) b_.incomplete_geometry = true;
            const auto begin = g.primitives.size();
            if (read_graphic(c, "custom pad", p, g.primitives, p.proxy ? nullptr : &g.sliver_incomplete)) {
                if (p.approximate) g.incomplete_primitives = true;
                g.primitives.push_back(std::move(p));
            } else if (c.head() == "gr_curve" && p.pts.size() == 4) {
                // Keep the control points for the mask union. Copper pair checks
                // still use the three chords and retain the incomplete verdict.
                g.primitives[begin].controls = std::move(p.pts);
                b_.incomplete_geometry = true;
            } else {
                g.incomplete_primitives = true;
            }
        }
    }

    // Copper drawn in a net-tie footprint: kept for the net-tie check, in board coordinates.
    // False: not read exactly.
    bool read_net_tie_copper(const SNode& c, std::uint64_t layers, const Placement& place) {
        NetTieCopper t;
        t.graphic = static_cast<int>(b_.graphics.size()) - 1;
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
            // KiCad's EDA_SHAPE::rotate rounds each turned point to whole nm before Move.
            auto place_int = [&](Vec v) { return kicad_rotate(v, place.angle) + place.at; };
            p.a = place_int(p.a);
            p.b = place_int(p.b);
            p.mid = place_int(p.mid);
            for (Vec& v : p.pts) v = place_int(v);
            for (Vec& v : p.chords) v = place_int(v);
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
        pad.mask = fields.mask;
        pad.tech_layers = fields.tech_layers;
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
        finish_pad(n, fp, pad, std::move(g), false);
    }

    void read_pad(const SNode& n, Footprint& fp, const Placement& place, int fp_index, bool usable, bool expand_pth) {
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
                pad.mask = mask_layers(&c);
                pad.silk = sides(&c, ".SilkS");
                if (pad.silk & 1) b_.tech_index("F.SilkS");
                if (pad.silk & 2) b_.tech_index("B.SilkS");
                pad.tech_layers = surface_layer_mask(&c) & surface_bit::kExtraTargets;
            } else if (h == "net") {
                pad.net = net_of(n);
            } else if (h == "clearance") {
                double v = coord(c, 1);  // may be negative
                if (!(version_ <= 20240201 && v == 0)) pad.clearance = v;  // pre-9.0: 0 meant inherit
            } else if (h == "padstack") {
                read_padstack(c, g, pad, stack);
            } else if (h == "zone_connect") {
                pad.zone_connect = zone_connection(c);
            } else if (h == "thermal_gap") {
                pad.thermal_gap = size_of(c);
            } else if (h == "remove_unused_layers") {
                if (flag(&c)) pad.unused = flag(n.find("keep_end_layers")) ? UnusedLayers::RemoveExceptStartEnd : UnusedLayers::RemoveAll;
            } else if (h == "zone_layer_connections") {
                pad.zone_connections = copper_mask(c);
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
            } else if (h == "die_delay") {
                // Both the old distance scale and the KiCad 10 time scale are 1e6.
                pad.die_delay = std::llround(coord(c, 1));
            } else if (h == "die_length") {
                pad.die_length = std::llround(coord(c, 1));
            } else if (h == "teardrops") {
                read_teardrops(c, pad.teardrops);
            } else if (h == "pinfunction") {
                pad.pin_name = c.atom_at(1);
            } else if (h == "solder_mask_margin") {
                pad.mask_margin = margin(&c);
            } else if (h == "solder_paste_margin") {
                pad.paste_margin = margin(&c);
            } else if (h == "solder_paste_margin_ratio") {
                pad.paste_ratio = margin(&c, true);
            } else if (h == "thermal_bridge_width" || h == "thermal_width") {
                pad.thermal_width = coord(c, 1);
            } else if (h == "pintype") {
                if (c.size() > 1 && !c.items[1].is_list) pad.pin_type = c.items[1].atom;
                pad.free = c.size() > 1 && !c.items[1].is_list && c.items[1].atom == "free";
                pad.no_connect = c.size() > 1 && !c.items[1].is_list && c.items[1].atom.find("no_connect") != std::string::npos;
            } else {
                read_shape_field(c, g, &pad);
            }
        }
        // Without a layer list KiCad keeps the constructor mask. SetAttribute trims
        // the copper to B.Cu for SMD and connector pads but keeps both mask layers.
        if (!has_layers) {
            pad.mask = {true, true};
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
        // PAD starts with a radius of one quarter of the short side. A
        // chamfer leaves this radius on the other corners unless the file
        // gives a ratio (including zero).
        if (g.shape == PadShapeKind::ChamferedRect && !n.find("roundrect_rratio")) g.rratio = 0.25;
        pad.bores = read_bores(n);
        pad.local_mask_margin = mask_margin(n, true);
        pad.uuid = uuid_of(n);
        pad.line = n.line;
        if (!usable) return;

        finish_pad(n, fp, pad, std::move(g), expand_pth, &stack);
    }

    // A padstack's own shapes by layer: 1 is B.Cu, k + 1 is In<k>.Cu, in KiCad's layer order.
    // F.Cu's is the pad's own shape.
    struct PadStack {
        enum class Mode { Normal, FrontInnerBack, Custom } mode = Mode::Normal;
        std::map<int, PadGeom> entries;
    };
    static constexpr int kInnerEntry = 2;  // "Inner" is the same layer as In1.Cu, as in KiCad

    void finish_pad(const SNode& n, Footprint& fp, Pad& pad, PadGeom g, bool expand_pth, PadStack* stack = nullptr) {
        pad.effective_mask_margin = pad.local_mask_margin.value_or(fp.mask_margin.value_or(b_.mask_margin));
        // Copper: the main shape on every layer, or a padstack's per-layer shapes.
        pad.geoms.push_back(std::move(g));
        if (stack && stack->mode != PadStack::Mode::Normal) stack_layers(*stack, pad);
        pad.copper.reserve(pad.geoms.size());
        for (const auto& pg : pad.geoms) {
            pad.copper.push_back(build_pad_copper(pg, pad.at, pad.angle));
            if (pg.shape == PadShapeKind::Custom && pg.sliver_incomplete)
                b_.sliver_unread |= pad.has_hole() ? UINT64_MAX : pad.layers;
        }
        if (n.find("roundrect_rratio")) pad.corner_ratio = g.rratio;
        if (const auto* angle = n.find("thermal_bridge_angle")) pad.thermal_angle = angle->number_at(1);
        else if (g.shape == PadShapeKind::Circle || (g.shape == PadShapeKind::Custom &&
                 g.anchor == PadShapeKind::Circle && version_ > 20211014))
            pad.thermal_angle = 45;
        if (pad.has_hole()) pad.hole = build_pad_hole(pad.drill, pad.oblong, pad.at, pad.angle);
        // KiCad's FOOTPRINT::FixUpPadsForBoard: unless the footprint declares a custom (stackup ...),
        // every plated through-hole pad expands onto every copper layer of the board.
        if (expand_pth && pad.attr == PadAttr::PTH) {
            const std::size_t nl = std::min<std::size_t>(b_.copper_layers.size(), 64);
            for (std::size_t l = 0; l < nl; ++l) pad.layers |= std::uint64_t{1} << l;
        }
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
    static bool raw_points(std::string_view raw, int line, std::vector<Vec>& out) {
        std::size_t at = raw.find("(pts");
        if (at == std::string_view::npos) return false;
        const char* cur = raw.data() + at + 4;
        const char* const end = raw.data() + raw.size();
        out.reserve(static_cast<std::size_t>(end - cur) / 16);
        const bool has_sentinel = (cur < end && end[-1] == ')');
        static constexpr unsigned kScale[] = {1000000, 100000, 10000, 1000, 100, 10, 1};
        while (cur < end) {
            const char ch = *cur++;
            if (ch != '(') continue;
            if (cur + 3 > end || cur[0] != 'x' || cur[1] != 'y' || !scan::is_space(cur[2])) {
                out.clear();
                return false;
            }
            cur += 3;
            double v[2];
            for (double& nm : v) {
                if (!has_sentinel) {
                    if (parse_coord_ptr(cur, end, nm) != CoordStatus::Ok)
                        throw ParseError("filled_polygon: bad coordinate", line);
                    continue;
                }
                while (*cur == ' ' || *cur == '\t' || *cur == '\n' || *cur == '\r') ++cur;
                const char* const s0 = cur;
                const bool neg = *cur == '-';
                if (neg || *cur == '+') ++cur;
                const char* const d0 = cur;
                std::uint64_t val = 0;
                for (;;) {
                    const unsigned dig = static_cast<unsigned>(*cur - '0');
                    if (dig > 9u) break;
                    val = val * 10u + dig;
                    ++cur;
                }
                const std::size_t n_whole = static_cast<std::size_t>(cur - d0);
                std::size_t dec = 0;
                if (*cur == '.') {
                    ++cur;
                    const char* const f0 = cur;
                    for (;;) {
                        const unsigned dig = static_cast<unsigned>(*cur - '0');
                        if (dig > 9u) break;
                        val = val * 10u + dig;
                        ++cur;
                    }
                    dec = static_cast<std::size_t>(cur - f0);
                }
                if ((*cur == ' ' || *cur == ')' || *cur == '\t' || *cur == '\n' || *cur == '\r') &&
                    (n_whole || dec) && n_whole <= 7 && dec <= 6) {
                    val *= kScale[dec];
                    if (val <= 1000000000000ull) {
                        nm = (neg && val) ? -static_cast<double>(val) : static_cast<double>(val);
                        continue;
                    }
                }
                while (cur < end && static_cast<unsigned char>(*cur) > ' ' && *cur != ')') ++cur;
                if (parse_coord({s0, static_cast<std::size_t>(cur - s0)}, nm) != CoordStatus::Ok)
                    throw ParseError("filled_polygon: bad coordinate", line);
            }
            out.push_back({v[0], v[1]});
        }
        return true;
    }

    // Use the tree for escaped names and for all but plain layer fields.
    static std::optional<std::string_view> raw_layer_name(std::string_view raw) {
        constexpr std::string_view space = " \t\r\n";
        const auto at = raw.find("(layer");
        if (at == std::string_view::npos) return std::nullopt;
        const auto start = raw.find_first_not_of(space, at + 6);
        if (start == std::string_view::npos) return std::nullopt;
        const bool quoted = raw[start] == '"';
        if (!quoted && start == at + 6) return std::nullopt;  // a longer keyword
        const auto first = start + (quoted ? 1 : 0);
        const auto end = quoted ? raw.find('"', first) : raw.find_first_of(" \t\r\n()", first);
        if (end == std::string_view::npos || end == first) return std::nullopt;
        const auto name = raw.substr(first, end - first);
        if (name.find('\\') != std::string_view::npos) return std::nullopt;
        return name;
    }

    struct FillPoints {
        int layer = -1;
        bool other = false;
        std::vector<Vec> ring;
        std::optional<ZoneFill> reused;
        bool unsupported = false;
    };

    void init_prev_zones() {
        if (!prev_board_ || !prev_hashes_ || !prev_zone_index_.empty()) return;
        std::unordered_set<std::string_view> dup;
        for (std::size_t zi = 0; zi < prev_board_->zones.size(); ++zi) {
            const Zone& z = prev_board_->zones[zi];
            if (z.footprint >= 0 || z.uuid.empty()) continue;
            if (!prev_zone_index_.emplace(z.uuid, zi).second) dup.insert(z.uuid);
        }
        for (auto id : dup) prev_zone_index_.erase(id);
    }

    FillPoints read_fill(const SNode& c, int default_layer = -1, bool default_other = false, int old_zi = -1) const {
        FillPoints points;
        auto& [layer, other, ring, reused, unsupported] = points;
        auto set_layer = [&](std::string_view name) {
            layer = b_.layer_index(name);
            if (layer < 0) {
                layer = non_copper_layer_index(name);
                other = layer >= 0;
            }
        };
        auto try_reuse = [&]() {
            if (!other && layer >= 0 && ring.size() >= 3 && old_zi >= 0 && prev_board_ && prev_hashes_) {
                const auto h = hash_single_ring(layer, ring);
                const auto zi = static_cast<std::size_t>(old_zi);
                const auto& old_fills = prev_board_->zones[zi].fills;
                const auto& old_h = (*prev_hashes_)[zi];
                for (std::size_t fi = 0; fi < old_fills.size(); ++fi)
                    if (old_h[fi] == h && same_single_ring(layer, ring, old_fills[fi])) {
                        reused = old_fills[fi];
                        ring.clear();
                        return;
                    }
            }
        };
        const SNode* fill = &c;
        SNode parsed;
        if (c.skipped) {
            const auto raw = text_.substr(c.raw_begin, c.raw_end - c.raw_begin);
            if (const auto l = raw_layer_name(raw); l && raw_points(raw, c.line, ring)) {
                set_layer(*l);
                try_reuse();
                return points;
            }
            parsed = parse_sexpr(raw);
            fill = &parsed;
        }
        if (const SNode* l = fill->find("layer")) {
            if (l->size() > 1) set_layer(l->atom_at(1));
        } else {  // KiCad 5: the zone's layer
            layer = default_layer;
            other = default_other;
        }
        try {
            if (const SNode* pts = fill->find("pts")) {
                ring.reserve(pts->size());
                for (const auto& p : pts->items) {
                    if (!p.is_list) continue;
                    if (p.head() != "xy") {
                        unsupported = true;
                        break;
                    }
                    ring.push_back(point(p));
                }
            }
        } catch (const ParseError&) {
            if (fill == &c) throw;
            throw ParseError("filled_polygon: bad coordinate", c.line);
        }
        if (!unsupported) try_reuse();
        return points;
    }

    struct PendingFill {
        const SNode* node;
        int default_layer = -1;
        bool default_other = false;
        int old_zi = -1;
        FillPoints fill;
        std::exception_ptr error;
    };
    std::vector<PendingFill> fills_;
    std::size_t next_fill_ = 0;

    std::vector<PolygonJob> polygons_;

    // Parse the raw coordinates in parallel. Report errors in file order,
    // before we release the tree and build the polygon indexes.
    void prepare_fills(const SNode& root, unsigned threads) {
        if (!(b_.read & reads::kZoneFills)) return;
        StageTimer timer(times_, Stage::ReadFills);
        init_prev_zones();
        for (const auto& zone : root.items) {
            if (!zone.is_list || zone.head() != "zone") continue;
            std::uint64_t zl = 0, ol = 0;
            if (const SNode* l = zone.find("layer")) {
                zl = layer_mask(l);
                ol = other_layer_mask(l);
            }
            if (const SNode* l = zone.find("layers")) {
                zl |= layer_mask(l);
                ol |= other_layer_mask(l);
            }
            const bool fallback_other = !zl && ol != 0;
            const int fallback = zl ? static_cast<int>(std::countr_zero(zl))
                                    : (ol ? static_cast<int>(std::countr_zero(ol)) : -1);
            int old_zi = -1;
            if (!prev_zone_index_.empty()) {
                const auto id = uuid_of(zone);
                auto it = prev_zone_index_.find(id);
                if (it != prev_zone_index_.end()) old_zi = static_cast<int>(it->second);
            }
            for (const auto& c : zone.items)
                if (c.skipped && c.head() == "filled_polygon") fills_.push_back({&c, fallback, fallback_other, old_zi, {}, {}});
        }
        if (fills_.size() < 2) {
            fills_.clear();
            return;
        }
        for_fills(fills_.size(), threads, [&](std::size_t i) {
            auto& job = fills_[i];
            try {
                job.fill = read_fill(*job.node, job.default_layer, job.default_other, job.old_zi);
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
        if (const SNode* l = n.find("layer")) {
            z.surface_layers |= surface_layer_mask(l);
            z.layers = layer_mask(l, disabled);
            z.other_layers = other_layer_mask(l);
        }
        if (const SNode* l = n.find("layers")) {
            z.surface_layers |= surface_layer_mask(l);
            z.layers |= layer_mask(l, disabled);
            z.other_layers |= other_layer_mask(l);
        }
        for (const char* key : {"layer", "layers"})
            if (const SNode* l = n.find(key)) add_tech_layers(*l, z.tech_layers);
        // KiCad takes a board zone off its disabled layers, unless it has no other layers.
        if (footprint >= 0 || (!z.layers && z.tech_layers.empty())) z.layers |= disabled;
        if (const SNode* nm = n.find("name"); nm && nm->size() > 1 && !nm->items[1].is_list) z.name = nm->items[1].atom;
        if (const SNode* pr = n.find("priority"); pr && pr->size() > 1) z.priority = static_cast<int>(std::clamp(pr->number_at(1), -1e9, 1e9));
        z.locked = locked(n);
        if (const auto* cp = n.find("connect_pads")) {
            if (const auto* cl = cp->find("clearance")) z.clearance = size_of(*cl);
            for (const auto& word : cp->items) {
                if (word.atom == "yes") z.zone_connect = 2;
                if (word.atom == "no") z.zone_connect = 0;
                if (word.atom == "thru_hole_only") z.zone_connect = 3;
            }
        }
        if (const auto* m = n.find("min_thickness")) z.min_width = size_of(*m);
        if (const auto* f = n.find("fill")) {
            if (const auto* mode = f->find("mode")) z.hatch = mode->atom_at(1) == "hatch";
            if (const auto* width = f->find("hatch_thickness")) z.hatch_width = coord(*width, 1);
            if (const auto* gap = f->find("hatch_gap")) z.hatch_gap = coord(*gap, 1);
            if (const auto* area = f->find("hatch_min_hole_area")) z.hatch_min = area->number_at(1);
            if (const auto* effort = f->find("hatch_smoothing_level")) z.smoothing_effort = std::trunc(effort->number_at(1));
            if (const auto* amount = f->find("hatch_smoothing_value")) z.smoothing_amount = amount->number_at(1);
            if (const auto* gap = f->find("thermal_gap")) z.thermal_gap = size_of(*gap);
            if (const auto* width = f->find("thermal_bridge_width")) z.thermal_width = coord(*width, 1);
            if (const auto* removal = f->find("island_removal_mode")) {
                const double mode = removal->number_at(1);
                if (mode >= 0 && mode <= 2) z.remove_islands = static_cast<int>(mode);
            }
        }
        if (const auto* placement = n.find("placement")) {
            z.rule_area = true;
            z.placement = flag(placement->find("enabled"));
            for (const auto& source : placement->items) {
                if (!source.is_list) continue;
                if (source.head() == "sheetname") z.source_type = "Sheet Name";
                else if (source.head() == "component_class") z.source_type = "Component Class";
                else if (source.head() == "group") z.source_type = "Group";
                else continue;
                z.source_name = source.atom_at(1);
            }
        }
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
        // KiCad 5 drew a fill with a line of the minimum width around it. Before 20250210, KiCad
        // makes each fill larger by half that width, unless the file has (filled_areas_thickness no).
        const SNode* thickness = n.find("filled_areas_thickness");
        const SNode* min_width = n.find("min_thickness");
        z.thick_outline = version_ < 20250210 && !z.rule_area && !(thickness && !flag(thickness)) && !(min_width && size_of(*min_width) == 0);
        bool arcs = false;
        for (const auto& poly : n.items) {
            if (!poly.is_list || poly.head() != "polygon") continue;
            std::vector<Vec> ring, kicad_ring;
            if (const SNode* pts = poly.find("pts")) {
                ring.reserve(pts->size());
                kicad_ring.reserve(pts->size());
                for (const auto& p : pts->items) {
                    if (!p.is_list) continue;
                    if (p.head() == "xy") {
                        ring.push_back(place(point(p)));
                        kicad_ring.push_back(ring.back());
                    } else if (p.head() == "arc") {  // an outline with arcs (KiCad 7+): as chords
                        const SNode* st = p.find("start");
                        const SNode* m = p.find("mid");
                        const SNode* e = p.find("end");
                        if (st && m && e) {
                            append_arc_points(ring, place(point(*st)), place(point(*m)), place(point(*e)));
                            append_kicad_arc(kicad_ring, place(point(*st)), place(point(*m)), place(point(*e)));
                            arcs = true;
                        }
                    }
                }
            }
            if (!ring.empty()) z.outline.push_back(std::move(ring));
            if (!kicad_ring.empty()) z.kicad_outline.push_back(std::move(kicad_ring));
        }
        if (!arcs) z.kicad_outline.clear();
        StageTimer fill_timer(times_, Stage::ReadFills);
        // Fills: built nodes (footprint zones), or skipped ones read from the raw text. A
        // footprint's zone fill is in board coordinates already, like its outline in files
        // before KiCad 11.
        for (const auto& c : n.items) {
            if (!(b_.read & reads::kZoneFills)) break;
            if (!c.is_list || c.head() != "filled_polygon") continue;
            FillPoints points;
            if (next_fill_ < fills_.size() && fills_[next_fill_].node == &c) {
                auto& job = fills_[next_fill_++];
                if (job.error) std::rethrow_exception(job.error);
                points = std::move(job.fill);
            } else {
                const bool fallback_other = !z.layers && z.other_layers != 0;
                const int fallback = z.layers ? static_cast<int>(std::countr_zero(z.layers))
                                              : (z.other_layers ? static_cast<int>(std::countr_zero(z.other_layers)) : -1);
                points = read_fill(c, fallback, fallback_other);
            }
            if (points.unsupported) {
                b_.incomplete_geometry = true;
                notes_.add("zone fill with a vertex other than xy not checked", c.line);
                continue;
            }
            if (points.reused) {
                if (!points.other && b_.disabled(points.reused->layer) && !(z.layers >> points.reused->layer & 1u)) continue;
                z.fills.push_back(std::move(*points.reused));
                continue;
            }
            if (points.layer < 0 || points.ring.size() < 3) continue;
            if (!points.other && b_.disabled(points.layer) && !(z.layers >> points.layer & 1u)) continue;
            auto& dst = points.other ? z.other_fills : z.fills;
            polygons_.push_back({b_.zones.size(), dst.size(), std::move(points.ring), points.other});
            dst.push_back({points.layer, {}});
        }
        fill_timer.stop();
        if (n.find("fill_segments")) {
            b_.incomplete_geometry = true;
            notes_.add("zone filled with segments (pre-KiCad-6) not checked", n.line);
            if (!z.rule_area) b_.sliver_unread |= z.layers;
        }
        if (z.thick_outline && !z.fills.empty()) {
            b_.incomplete_geometry = true;
            notes_.add("zone fill drawn with a thick outline (pre-KiCad-6) read without it", n.line);
        }
        b_.zones.push_back(std::move(z));
    }

    public:
    // Return false if a net is missing or the zone uses features outside the fast in-place path.
    static bool read_zone_meta(const SNode& n, const Board& b, const std::map<std::string, std::string>& net_table,
                               const std::unordered_map<std::string_view, int>& net_ids, Zone& z) {
        if (n.find("fill_segments")) return false;
        z = {};
        z.footprint = -1;
        z.line = n.line;
        z.uuid = uuid_of(n);
        if (const SNode* net = n.find("net"); net && net->size() >= 2) {
            const SNode& a = net->items[1];
            if (a.is_list) throw ParseError("'net' item 1 should be an atom", a.line);
            if (!a.quoted && !net_table.empty()) {
                auto it = net_table.find(a.atom);
                if (it != net_table.end()) {
                    if (it->second.empty()) z.net = 0;
                    else {
                        auto id = net_ids.find(it->second);
                        if (id == net_ids.end()) return false;
                        z.net = id->second;
                    }
                } else {
                    if (is_unsigned_int(a.atom)) return false;
                    if (a.atom == "0") z.net = 0;
                    else {
                        auto id = net_ids.find(a.atom);
                        if (id == net_ids.end()) return false;
                        z.net = id->second;
                    }
                }
            } else if (!a.quoted && a.atom == "0") {
                z.net = 0;
            } else if (!a.atom.empty()) {
                auto id = net_ids.find(a.atom);
                if (id == net_ids.end()) return false;
                z.net = id->second;
            }
        }
        if (const SNode* nn = n.find("net_name"); nn && nn->size() > 1 && !nn->items[1].is_list && !nn->items[1].atom.empty()) {
            auto id = net_ids.find(nn->items[1].atom);
            if (id == net_ids.end()) return false;
            z.net = id->second;
        }
        auto mask_strict = [&](const SNode* layers) -> std::optional<std::uint64_t> {
            std::uint64_t m = 0;
            if (!layers) return m;
            const std::size_t nc = std::min<std::size_t>(b.copper_layers.size(), 64);
            for (std::size_t i = 1; i < layers->size(); ++i) {
                if (layers->items[i].is_list) continue;
                const std::string& name = layers->items[i].atom;
                if (name == "*.Cu") {
                    for (std::size_t l = 0; l < nc; ++l) m |= std::uint64_t{1} << l;
                } else if (name == "*In.Cu") {
                    for (std::size_t l = 1; l + 1 < nc; ++l) m |= std::uint64_t{1} << l;
                } else if (name == "F&B.Cu") {
                    m |= 1u;
                    if (nc > 1) m |= std::uint64_t{1} << (nc - 1);
                } else {
                    const int l = b.copper_index(name);
                    if (l < 0 || l >= 64) return std::nullopt;
                    m |= std::uint64_t{1} << l;
                }
            }
            return m;
        };
        if (const SNode* l = n.find("layer")) {
            auto m = mask_strict(l);
            if (!m) return false;
            z.layers = *m;
        }
        if (const SNode* l = n.find("layers")) {
            auto m = mask_strict(l);
            if (!m) return false;
            z.layers |= *m;
        }
        if (const SNode* nm = n.find("name"); nm && nm->size() > 1 && !nm->items[1].is_list) z.name = nm->items[1].atom;
        if (const SNode* pr = n.find("priority"); pr && pr->size() > 1)
            z.priority = static_cast<int>(std::clamp(pr->number_at(1), -1e9, 1e9));
        z.locked = locked(n);
        if (const auto* cp = n.find("connect_pads")) {
            if (const auto* cl = cp->find("clearance")) z.clearance = size_of(*cl);
            for (const auto& word : cp->items) {
                if (word.atom == "yes") z.zone_connect = 2;
                if (word.atom == "no") z.zone_connect = 0;
                if (word.atom == "thru_hole_only") z.zone_connect = 3;
            }
        }
        if (const auto* m = n.find("min_thickness")) z.min_width = size_of(*m);
        if (const auto* f = n.find("fill")) {
            if (const auto* mode = f->find("mode")) z.hatch = mode->atom_at(1) == "hatch";
            if (const auto* width = f->find("hatch_thickness")) z.hatch_width = coord(*width, 1);
            if (const auto* gap = f->find("hatch_gap")) z.hatch_gap = coord(*gap, 1);
            if (const auto* area = f->find("hatch_min_hole_area")) z.hatch_min = area->number_at(1);
            if (const auto* effort = f->find("hatch_smoothing_level")) z.smoothing_effort = std::trunc(effort->number_at(1));
            if (const auto* amount = f->find("hatch_smoothing_value")) z.smoothing_amount = amount->number_at(1);
            if (const auto* gap = f->find("thermal_gap")) z.thermal_gap = size_of(*gap);
            if (const auto* width = f->find("thermal_bridge_width")) z.thermal_width = coord(*width, 1);
            if (const auto* removal = f->find("island_removal_mode")) {
                const double mode = removal->number_at(1);
                if (mode >= 0 && mode <= 2) z.remove_islands = static_cast<int>(mode);
            }
        }
        if (const auto* placement = n.find("placement")) {
            z.rule_area = true;
            z.placement = flag(placement->find("enabled"));
            for (const auto& source : placement->items) {
                if (!source.is_list) continue;
                if (source.head() == "sheetname") z.source_type = "Sheet Name";
                else if (source.head() == "component_class") z.source_type = "Component Class";
                else if (source.head() == "group") z.source_type = "Group";
                else continue;
                z.source_name = source.atom_at(1);
            }
        }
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
        long ver = 0;
        if (!b.version.empty()) {
            double dv = 0;
            if (parse_number(b.version, dv)) ver = static_cast<long>(std::clamp(dv, 0.0, 1e9));
        }
        const SNode* thickness = n.find("filled_areas_thickness");
        const SNode* min_width = n.find("min_thickness");
        z.thick_outline = ver < 20250210 && !z.rule_area && !(thickness && !flag(thickness)) && !(min_width && size_of(*min_width) == 0);
        for (const auto& poly : n.items) {
            if (!poly.is_list || poly.head() != "polygon") continue;
            std::vector<Vec> ring;
            if (const SNode* pts = poly.find("pts")) {
                ring.reserve(pts->size());
                for (const auto& p : pts->items) {
                    if (!p.is_list) continue;
                    if (p.head() == "xy") {
                        ring.push_back(point(p));
                    } else if (p.head() == "arc") {
                        const SNode* st = p.find("start");
                        const SNode* m = p.find("mid");
                        const SNode* e = p.find("end");
                        if (st && m && e) append_arc_points(ring, point(*st), point(*m), point(*e));
                    }
                }
            }
            if (!ring.empty()) z.outline.push_back(std::move(ring));
        }
        return true;
    }

    private:
    // A footprint's (property NAME TEXT ...) or (fp_text KIND TEXT ...), put in its fields as
    // KiCad 10.0.9 does (pcb_io_kicad_sexpr_parser.cpp). `own` counts the fields it added.
    void read_field(const SNode& n, Footprint& fp, int& own) {
        const bool property = n.head() == "property";
        std::string name, text;
        std::string_view raw;
        if (n.skipped) {
            raw = text_.substr(n.raw_begin, n.raw_end - n.raw_begin);
            SimpleFields sf(raw);
            if (property && sf.take("(property ") && sf.quoted(sf.number) && sf.quoted(sf.value)) {
                name.assign(sf.number);
                text.assign(sf.value);
            } else {
                SNode raw_atoms[4];
                std::span<const SNode> atoms{raw_atoms, leading_atoms(raw, raw_atoms)};
                std::size_t at = 2;
                if (!property && atoms.size() > 2 && !atoms[2].is_list && !atoms[2].quoted && atoms[2].atom == "locked") at = 3;
                if (atoms.size() <= at || atoms[1].is_list || atoms[at].is_list) return;
                name = std::move(raw_atoms[1].atom);
                text = std::move(raw_atoms[at].atom);
            }
        } else {
            const auto& atoms = n.items;
            std::size_t at = 2;
            // KiCad 7 and older: (fp_text user locked "text" ...).
            if (!property && atoms.size() > 2 && !atoms[2].is_list && !atoms[2].quoted && atoms[2].atom == "locked") at = 3;
            if (atoms.size() <= at || atoms[1].is_list || atoms[at].is_list) return;
            name = atoms[1].atom;
            text = atoms[at].atom;
        }
        if (version_ < 20210606 && (n.skipped ? raw.find("(effects") != std::string_view::npos : n.find("effects") != nullptr))
            text = new_overbar_notation(text);
        auto set = [&](std::string_view field) {
            for (FootprintField& f : fp.fields)
                if (f.name == field) {
                    f.text = std::move(text);
                    return true;
                }
            return false;
        };
        if (property) {
            if (version_ < 20230620) {  // before fields, properties held other things too
                if (name == "ki_keywords" || name == "ki_locked" || name == "Sheetfile" || name == "Sheet file") return;
                if (name == "Sheetname" || name == "Sheet name") {
                    fp.sheet = std::move(text);
                    return;
                }
                if (name == "ki_description") {
                    set("Description");
                    return;
                }
            }
            if (name == "ki_fp_filters" || name == "Footprint" || set(name)) return;
            // Its ordinal, which names a field that has no name: from 42 up.
            const int ordinal = 42 + own++;
            if (name.empty()) name = "Field" + std::to_string(ordinal);
            fp.fields.push_back({std::move(name), std::move(text)});
            return;
        }
        for (const auto& [code, variable] : {std::pair{"%V", "${VALUE}"}, std::pair{"%R", "${REFERENCE}"}})
            for (std::size_t p = text.find(code); p != std::string::npos; p = text.find(code, p)) text.replace(p, 2, variable);
        if (name == "reference") set("Reference");
        else if (name == "value") set("Value");
        // Hidden text is a field to KiCad 10, named by how many there are already. A field with
        // that name can be there: the first one counts.
        else if (name == "user" && (n.skipped ? raw.find("hide") != std::string_view::npos && hidden(parse_sexpr(raw)) : hidden(n)))
            fp.fields.push_back({"Field" + std::to_string(fp.fields.size()), std::move(text)});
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
        fp.fields.reserve(16);
        for (const char* always : {"Reference", "Value", "Datasheet", "Description"}) fp.fields.push_back({always, ""});
        fp.line = n.line;
        fp.locked = locked(n);
        if (const auto* d = n.find("descr")) fp.description = d->atom_at(1);
        if (const auto* tags = n.find("tags"); tags && tags->size() > 1) fp.keywords = tags->atom_at(1);
        fp.paste_margin = margin(n.find("solder_paste_margin"));
        const auto* ratio = n.find("solder_paste_margin_ratio");
        fp.paste_ratio = margin(ratio ? ratio : n.find("solder_paste_ratio"), true);
        fp.mask_margin = mask_margin(n, true);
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
            b_.sliver_unread = UINT64_MAX;
            fp.courtyard_unread[0] = fp.courtyard_unread[1] = true;
            ++b_.scaled_footprints;
            ++b_.items_not_checked;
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
        if (const SNode* cc = n.find("component_classes"))
            for (const SNode* c : cc->find_all("class"))
                if (c->size() > 1 && !c->items[1].is_list) fp.component_classes.push_back(c->items[1].atom);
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
        for (const auto& c : n.items) {
            if (c.head() == "attr")
                for (std::size_t i = 1; i < c.size(); ++i)
                    if (!c.items[i].is_list) fp.attributes.push_back(c.items[i].atom);
            if (c.head() == "tags")
                legacy_tie = c.size() > 1 && !c.items[1].is_list && c.items[1].atom.starts_with("net tie");
            if (c.head() != "net_tie_pad_groups") continue;
            for (std::size_t i = 1; i < c.size(); ++i)
                if (!c.items[i].is_list) add_group(c.items[i].atom);
        }
        fp.net_tie = fp.is_net_tie();
        // KiCad's legacy default applies only when no attribute bit is set.
        if (version_ < 20200826 && std::all_of(fp.attributes.begin(), fp.attributes.end(), [](const auto& a) {
                return a == "allow_missing_courtyard" || a == "allow_soldermask_bridges";
            }))
            fp.attributes.emplace_back("through_hole");
        Placement place{fp.at, fp.angle};
        const bool expand_pth = !n.find("stackup");
        const int index = static_cast<int>(b_.footprints.size());
        fp.own_stackup = n.find("stackup") != nullptr;
        // Before KiCad 7, a net tie was a footprint whose keywords began "net tie": all its pads.
        const bool old_net_tie = version_ <= 20220815 && legacy_tie;
        fp.first_pad = static_cast<int>(b_.pads.size());
        fp.pads_read = usable;
        fp.first_zone = static_cast<int>(b_.zones.size());
        fp.first_tie_copper = static_cast<int>(b_.net_tie_copper.size());
        int own_fields = 0;
        std::size_t copper_graphics = 0, copper_text = 0;
        const std::size_t first_disabled = b_.disabled_items.size();
        auto disabled_here = [&](const SNode& c, int layer, std::string uuid = {}) {
            std::string label = c.head();
            if ((label == "property" || label == "fp_text") && c.size() > 1 && !c.items[1].is_list) label += " " + c.items[1].atom;
            // A footprint's dimension is in board coordinates, its other items in the footprint's.
            const Vec at = label == "dimension" ? place_of(c) : place(place_of(c));
            add_disabled(c, layer, at, uuid.empty() ? uuid_of(c) : std::move(uuid), std::move(label), index);
        };
        const bool fp_has_group = n.find("group") != nullptr;
        LineGroups line_groups;
        for (const auto& c : n.items) {
            if (!c.is_list) continue;
            const std::string& h = c.head();
            if (h != "scale" && !footprint_item_kind(h)) {
                unknown_kind(c, " in a footprint");
                continue;
            }
            if (c.skipped) {
                if (is_fp_shape(h)) {
                    b_.shape_mask_margin = std::max(b_.shape_mask_margin, b_.mask_margin);
                    if (usable) add_skipped_other_graphic(c, index, place, fp_has_group, line_groups);
                }

                if (h == "property") {
                    read_field(c, fp, own_fields);
                    continue;
                }
                if (h != "pad" || !(b_.read & reads::kPads)) continue;
            }
            if (h == "property" || h == "fp_text") {
                read_field(c, fp, own_fields);
                if (usable && (b_.read & reads::kText)) read_text(c, index, place, nullptr, fp.back);
                // Before KiCad 8 the sheet of a footprint was a property.
                if (version_ < 20230620 && h == "property" && c.size() > 2 && !c.items[1].is_list && !c.items[2].is_list &&
                    (c.items[1].atom == "Sheetname" || c.items[1].atom == "Sheet name"))
                    fp.sheet = c.items[2].atom;
                const int copper = item_layer(c);
                if (b_.disabled(copper)) {
                    if (h == "fp_text" || is_field(c)) disabled_here(c, copper);
                } else if ((b_.read & reads::kText) && own_layer_is_copper(c, false)) {
                    if (!usable && !hidden(c)) {
                        ++copper_text;
                        skip_slivers_of(c, false);
                    }
                    if (fp.net_tie || old_net_tie) fp.tie_unread = true;
                }
                const SNode* l = c.find("layer");
                // KiCad makes no field of these two properties.
                if (l && l->size() > 1 && l->atom_at(1) == "Edge.Cuts" && usable &&
                    !(h == "property" && (c.atom_at(1) == "ki_fp_filters" || c.atom_at(1) == "Footprint"))) {
                    auto [text, fld] = item_text_and_field(c);
                    b_.edge_texts.push_back({h, text_position(c, &place), uuid_of(c), index, c.line, std::move(text), std::move(fld)});
                }
            } else if (h == "sheetname") {
                if (c.size() > 1 && !c.items[1].is_list) fp.sheet = c.items[1].atom;
            } else if (h == "group") {
                read_group(c, index);
            } else if (h == "pad") {
                if (b_.read & reads::kPads) read_pad(c, fp, place, index, usable, expand_pth);
            } else if (h == "zone") {
                // Files before KiCad 11 keep a footprint's zone in board coordinates.
                if (usable && (b_.read & (reads::kZones | reads::kZoneFills)))
                    read_zone(c, index, version_ < 20260616 ? Placement{} : place);
            } else if (h == "dimension") {
                if (usable && (b_.read & reads::kText)) read_dimension(c, index, place);
                if (const auto [layer_name, edge_uuid] = layer_and_uuid(c); layer_name == "Edge.Cuts" && usable) {
                    auto [text, fld] = item_text_and_field(c);
                    b_.edge_texts.push_back({h, text_position(c, &place), edge_uuid, index, c.line, std::move(text), std::move(fld)});
                } else {
                    std::string uuid;
                    const int copper = dimension_layer(c, uuid);
                    if (b_.disabled(copper)) disabled_here(c, copper, std::move(uuid));
                    else if (b_.read & reads::kText) read_unchecked(c, "footprint ");
                }
            } else if (h == "table" || h == "barcode") {
                // KiCad's check for disabled layers does not look at a footprint's tables and barcodes.
                if (b_.read & reads::kText) read_unchecked(c, "footprint ");
            } else if (h == "fp_text_box") {
                if (usable && (b_.read & reads::kText)) read_text(c, index, place);
                const int copper = item_layer(c);
                if (b_.disabled(copper)) disabled_here(c, copper);
                else if (!usable && (b_.read & reads::kText) && own_layer_is_copper(c, true)) {
                    ++copper_text;
                    if (!hidden(c)) skip_slivers_of(c, true);
                } else if (usable && graphic_layer(c) == "Edge.Cuts") {
                    auto [text, fld] = item_text_and_field(c);
                    b_.edge_texts.push_back({h, text_position(c, &place), uuid_of(c), index, c.line, std::move(text), std::move(fld)});
                }
            } else if (h.rfind("fp_", 0) == 0) {
                const auto local = is_fp_shape(h) ? mask_margin(c) : std::nullopt;
                if (is_fp_shape(h)) b_.shape_mask_margin = std::max(b_.shape_mask_margin, local.value_or(b_.mask_margin));
                const auto layer = graphic_layer(c);
                const int copper = b_.layer_index(layer);
                if (b_.disabled(copper)) {
                    disabled_here(c, copper);
                } else if (!usable) {
                    if ((b_.read & reads::kCopperGraphics) && copper >= 0) ++copper_graphics;
                } else if (copper >= 0) {
                    if (b_.read & reads::kCopperGraphics) {
                        const auto before = b_.graphics.size();
                        add_graphic(c, copper, index, place);
                        add_sliver_graphic(c, place, copper, index);
                        if ((fp.net_tie || old_net_tie) &&
                            (before == b_.graphics.size() || !read_net_tie_copper(c, std::uint64_t{1} << copper, place)))
                            fp.tie_unread = true;
                    }
                } else if (layer == "Edge.Cuts") {
                    if (b_.read & reads::kOutline) {
                        edge_footprint_ = index;
                        OutlineGraphic g = outline_graphic(c);
                        add_outline(c, place, g);
                        edge_footprint_ = -1;
                        g.footprint = index;
                        g.at = fp.at;
                        g.angle = fp.angle;
                        b_.outline.push_back(std::move(g));
                    }
                } else if (layer == "F.CrtYd" || layer == "B.CrtYd") {
                    add_graphic(c, other_layer(layer), index, place);
                    if (b_.read & reads::kCourtyards) {
                        const int side = layer == "B.CrtYd" ? 1 : 0;
                        FpGraphic g = fp_graphic(c, place);
                        // Text on the layer is no part of the courtyard; what else is skipped is.
                        if (g.kind.empty()) fp.courtyard_unread[side] |= h.rfind("fp_text", 0) != 0;
                        else fp.courtyard[side].push_back(std::move(g));
                        if (const SNode* r = c.find("radius"); h == "fp_rect" && r && r->number_at(1) > 0) {
                            fp.courtyard_unread[side] = true;
                            notes_.add("rounded corners of a courtyard rectangle read as square corners", c.line);
                        }
                    }
                } else if (surface_layer(layer)) {
                    add_graphic(c, other_layer(layer), index, place);
                } else if (is_fp_shape(h)) {
                    add_other_graphic(c, layer, index, place, local);
                }
            }
        }
        fp.reference = fp.fields[0].text;
        // For legacy files KiCad appends one group after all explicit
        // groups. It joins the numbers before parsing them, so an empty
        // number is not assigned and a comma can separate two numbers.
        if (old_net_tie) {
            std::string text;
            for (int i = fp.first_pad; i < fp.first_pad + fp.pad_count; ++i) {
                if (!text.empty()) text += ", ";
                text += b_.pads[static_cast<std::size_t>(i)].number;
            }
            if (!text.empty()) add_group(text);
        }
        fp.net_tie = fp.is_net_tie();
        fp.zone_count = static_cast<int>(b_.zones.size()) - fp.first_zone;
        fp.tie_copper_count = static_cast<int>(b_.net_tie_copper.size()) - fp.first_tie_copper;
        for (std::size_t i = first_disabled; i < b_.disabled_items.size(); ++i)
            b_.disabled_items[i].label += " of " + (fp.reference.empty() ? std::string("?") : fp.reference);
        b_.unread_copper += copper_graphics + copper_text;
        b_.items_not_checked += copper_graphics + copper_text;
        if (copper_graphics) notes_.add("footprint graphics on copper layers not checked yet", n.line);
        if (copper_text) notes_.add("footprint text on copper layers not checked yet", n.line);
        b_.footprints.push_back(std::move(fp));
    }

public:
    static void visit_lines(const CopperGraphic& group, const std::function<void(const CopperGraphic&)>& visit) {
        const auto& lines = *group.deferred_lines;
        CopperGraphic line = group;
        line.deferred_lines.reset();
        for (const auto& batch : lines.batches) {
            const auto list = parse_sexpr("(" + batch + ")");
            for (const auto& node : list.items) {
                line.geom = graphic_shape(node, group.footprint, {lines.at, lines.angle}, false);
                visit(line);
            }
        }
    }
};

}  // namespace

void visit_deferred_lines(const CopperGraphic& group, const std::function<void(const CopperGraphic&)>& visit) {
    Loader::visit_lines(group, visit);
}

namespace {
// Top-level items the loader reads, each filtered by `what`. Unknown item kinds are skipped by
// the parser (with their keyword kept) so the loader records their note without parsing their body.
bool keep_item(std::string_view kw, Reads what) {
    const FileItemKind* kind = board_item_kind(kw);
    if (!kind || kind->status == KindStatus::NotCopper) return false;
    if (what == reads::kAll) return true;
    using namespace reads;
    if (kw == "version" || kw == "general" || kw == "layers" || kw == "net" ||
        kw == "setup" || kw == "group" || kw == "generated")
        return true;
    static constexpr Reads kGraphic = kOutline | kCopperGraphics;
    static constexpr std::pair<std::string_view, Reads> kKeep[] = {
        {"segment", kTracks},    {"arc", kTracks},      {"via", kVias},
        {"footprint", kAll & ~(kTracks | kVias)},       {"module", kAll & ~(kTracks | kVias)},
        {"zone", kZones | kZoneFills},
        {"gr_line", kGraphic},   {"gr_arc", kGraphic},  {"gr_circle", kGraphic}, {"gr_rect", kGraphic},
        {"gr_poly", kGraphic},   {"gr_curve", kGraphic},
        {"gr_text", kText | kOutline | kCopperGraphics}, {"gr_text_box", kText | kOutline | kCopperGraphics},
        {"dimension", kText | kOutline | kCopperGraphics}, {"table", kText | kOutline | kCopperGraphics}};
    for (const auto& [k, holds] : kKeep)
        if (kw == k) return (holds & what) != 0;
    return true;
}

// Inside a footprint: skip 3D models and graphics outside the requested layers.
// Properties and footprint text are always kept for the loader to inspect.
bool keep_in_footprint(std::string_view kw, std::string_view raw, Reads what) {
    // Fast path for footprint graphics (hundreds of thousands of fp_line on large boards).
    if (kw.size() >= 3 && kw[0] == 'f' && kw[1] == 'p' && kw[2] == '_' && kw != "fp_text" && kw != "fp_text_box") {
        if (!(what & (reads::kCourtyards | reads::kOutline | reads::kCopperGraphics))) return false;
        if (raw.find("layer") == std::string_view::npos) return true;
        // Find direct-child (depth 2) (layer ...) inside `raw`, ignoring nested lists such as
        // (stroke (layer "Edge.Cuts")) and quoted strings. A direct (layers ...) or escaped
        // layer name keeps the item for the full loader.
        std::string_view last_layer;
        bool found_layer = false;
        int depth = 0;
        for (std::size_t i = 0; i < raw.size();) {
            const char ch = raw[i];
            if (ch == '"') {
                for (++i; i < raw.size() && raw[i] != '"'; ++i)
                    if (raw[i] == '\\' && i + 1 < raw.size()) ++i;
                if (i < raw.size()) ++i;
                continue;
            }
            if (ch == '(') {
                ++depth;
                ++i;
                if (depth == 2) {
                    while (i < raw.size() && std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
                    const std::size_t kw0 = i;
                    while (i < raw.size() && !std::isspace(static_cast<unsigned char>(raw[i])) &&
                           raw[i] != '(' && raw[i] != ')' && raw[i] != '"')
                        ++i;
                    const std::string_view child_kw = raw.substr(kw0, i - kw0);
                    if (child_kw == "layers") return true;
                    if (child_kw == "layer") {
                        while (i < raw.size() && std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
                        if (i < raw.size() && raw[i] == '"') {
                            const std::size_t s0 = ++i;
                            bool esc = false;
                            while (i < raw.size() && raw[i] != '"') {
                                if (raw[i] == '\\') {
                                    esc = true;
                                    if (i + 1 < raw.size()) ++i;
                                }
                                ++i;
                            }
                            if (esc) return true;
                            last_layer = raw.substr(s0, i - s0);
                            found_layer = true;
                            if (i < raw.size()) ++i;
                        } else if (i < raw.size() && raw[i] != '(' && raw[i] != ')') {
                            const std::size_t s0 = i;
                            while (i < raw.size() && !std::isspace(static_cast<unsigned char>(raw[i])) &&
                                   raw[i] != '(' && raw[i] != ')' && raw[i] != '"')
                                ++i;
                            if (raw.substr(s0, i - s0).find('\\') != std::string_view::npos) return true;
                            last_layer = raw.substr(s0, i - s0);
                            found_layer = true;
                        } else {
                            last_layer = {};
                            found_layer = true;
                        }
                    }
                }
                continue;
            }
            if (ch == ')') --depth;
            ++i;
        }
        if (!found_layer) return true;
        // Noncanonical User.N lines must reach the full reader. Only the
        // fast scanner guarantees a single, directly quoted layer field.
        if (what != reads::kAll) {
            auto ends = [&](std::string_view e) {
                return last_layer.size() >= e.size() && last_layer.substr(last_layer.size() - e.size()) == e;
            };
            if (ends("CrtYd")) return (what & reads::kCourtyards) != 0;
            if (last_layer == "Edge.Cuts") return (what & reads::kOutline) != 0;
            return (what & reads::kCopperGraphics) != 0;
        }
        return true;
    }
    const FileItemKind* kind = footprint_item_kind(kw);
    if (!kind) return true;
    if (kind->status == KindStatus::NotCopper) return false;
    if (kw == "pad") return (what & reads::kPads) != 0;
    if (kw == "zone") return (what & (reads::kZones | reads::kZoneFills)) != 0;
    if (kw == "property" || kw == "fp_text") return true;
    if (kw == "fp_text_box" || kw == "dimension" || kw == "table")
        return (what & (reads::kText | reads::kOutline | reads::kCopperGraphics)) != 0;
    return true;
}

#if defined(__GNUC__) || defined(__clang__)
#define HD_FAST_INLINE __attribute__((always_inline))
#else
#define HD_FAST_INLINE
#endif

// Single-pass fast skip for standard non-copper/non-courtyard/non-outline (fp_line ...)
// children inside a footprint. Returns true only when the child is verified balanced, has
// exactly one (layer "User.N"). Keep the span for solder mask rules.
bool fast_skip_fp_graphic(std::string_view /*parent*/, std::string_view kw, std::string_view text,
                          std::size_t& pos, int& line) {
    if (kw.size() != 7 || kw[0] != 'f' || kw[3] != 'l' || kw != "fp_line") return false;
    const char* const d = text.data();
    const std::size_t n = text.size();
    const char* cur = d + pos;
    const char* const end = d + n;
    int ln = line;
    auto skip_ws = [&]() HD_FAST_INLINE {
        if (end - cur >= 6 && cur[0] == '\n' && cur[1] == '\t' && cur[2] == '\t') {
            ++ln;
            cur += 3;
            if (*cur == '\t') ++cur;
            if (*cur == '\t') ++cur;
            if (static_cast<unsigned char>(*cur) > ' ') return;
        }
        while (cur < end && static_cast<unsigned char>(*cur) <= ' ') {
            const char c = *cur;
            if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') ++cur;
            else if (c == '\n') {
                ++ln;
                ++cur;
            } else break;
        }
    };
    static constexpr auto kPlain = [] {
        std::array<std::uint8_t, 256> t{};
        t[')'] = 1;
        t['('] = 2;
        t['"'] = 2;
        t['\n'] = 2;
        return t;
    }();
    static constexpr auto kQuoted = [] {
        std::array<std::uint8_t, 256> t{};
        t['"'] = 1;
        t['\\'] = 2;
        t['\n'] = 2;
        return t;
    }();
#if defined(HD_SCAN_SSE2)
    const __m128i kMaskFE = _mm_set1_epi8(static_cast<char>(0xfe));
    const __m128i kLParen = _mm_set1_epi8('(');
    const __m128i kQuote = _mm_set1_epi8('"');
    const __m128i kBSlash = _mm_set1_epi8('\\');
    const __m128i kNewline = _mm_set1_epi8('\n');
#endif
    auto skip_plain_tail = [&]() HD_FAST_INLINE -> bool {
#if defined(HD_SCAN_SSE2)
        while (end - cur >= 16) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(cur));
            const __m128i paren = _mm_cmpeq_epi8(_mm_and_si128(v, kMaskFE), kLParen);
            const __m128i qn = _mm_or_si128(_mm_cmpeq_epi8(v, kQuote), _mm_cmpeq_epi8(v, kNewline));
            const std::uint32_t m = static_cast<std::uint32_t>(_mm_movemask_epi8(_mm_or_si128(paren, qn)));
            if (m != 0) {
                const unsigned bit = static_cast<unsigned>(std::countr_zero(m));
                if (cur[bit] != ')') return false;
                cur += bit + 1;
                return true;
            }
            cur += 16;
        }
#endif
        while (cur < end && kPlain[static_cast<unsigned char>(*cur)] == 0) ++cur;
        if (cur >= end || *cur != ')') return false;
        ++cur;
        return true;
    };
    bool saw_layer = false;
    for (;;) {
        skip_ws();
        if (cur >= end) return false;
        if (*cur == ')') {
            if (!saw_layer) return false;
            pos = static_cast<std::size_t>(cur + 1 - d);
            line = ln;
            return true;
        }
        if (*cur != '(') return false;
        const std::size_t rem = static_cast<std::size_t>(end - cur);
        if (rem < 6) return false;
        const char c1 = cur[1];
        if (c1 == 's') {
            if (rem >= 7 && cur[2] == 't' && cur[3] == 'a' && cur[4] == 'r' && cur[5] == 't' && cur[6] == ' ') {
                cur += 7;
                if (!skip_plain_tail()) return false;
            } else if (rem >= 8 && cur[2] == 't' && cur[3] == 'r' && cur[4] == 'o' && cur[5] == 'k' && cur[6] == 'e' &&
                       scan::is_space(cur[7])) {
                cur += 7;
                for (;;) {
                    skip_ws();
                    if (cur >= end) return false;
                    if (*cur == ')') {
                        ++cur;
                        break;
                    }
                    if (*cur != '(') return false;
                    const std::size_t srem = static_cast<std::size_t>(end - cur);
                    if (srem >= 7 && cur[1] == 'w' && cur[2] == 'i' && cur[3] == 'd' && cur[4] == 't' &&
                        cur[5] == 'h' && cur[6] == ' ') {
                        cur += 7;
                        if (!skip_plain_tail()) return false;
                    } else if (srem >= 6 && cur[1] == 't' && cur[2] == 'y' && cur[3] == 'p' && cur[4] == 'e' &&
                               cur[5] == ' ') {
                        cur += 6;
                        if (!skip_plain_tail()) return false;
                    } else {
                        return false;
                    }
                }
            } else {
                return false;
            }
        } else if (c1 == 'e' && cur[2] == 'n' && cur[3] == 'd' && cur[4] == ' ') {
            cur += 5;
            if (!skip_plain_tail()) return false;
        } else if (c1 == 'l' && rem >= 15 && cur[2] == 'a' && cur[3] == 'y' && cur[4] == 'e' && cur[5] == 'r' &&
                   cur[6] == ' ' && cur[7] == '"') {
            if (saw_layer) return false;
            const char* const ls = cur + 8;
            const std::size_t lrem = rem - 8;
            if (ls[0] == 'U' && lrem >= 8 && ls[1] == 's' && ls[2] == 'e' && ls[3] == 'r' && ls[4] == '.') {
                std::size_t k = 5;
                while (k < lrem && static_cast<unsigned>(ls[k] - '0') <= 9u) ++k;
                if (k == 5 || k + 1 >= lrem || ls[k] != '"' || ls[k + 1] != ')') return false;
                cur = ls + k + 2;
            } else return false;
            saw_layer = true;
        } else if (c1 == 'u' && rem >= 9 && cur[2] == 'u' && cur[3] == 'i' && cur[4] == 'd' && cur[5] == ' ' &&
                   cur[6] == '"') {
#if defined(HD_SCAN_SSE2)
            if (rem >= 45 && cur[43] == '"' && cur[44] == ')') {
                auto has_bad = [&](const char* q) {
                    const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(q));
                    const __m128i bad = _mm_or_si128(_mm_cmpeq_epi8(v, kQuote),
                                                     _mm_or_si128(_mm_cmpeq_epi8(v, kBSlash), _mm_cmpeq_epi8(v, kNewline)));
                    return _mm_movemask_epi8(bad) != 0;
                };
                if (has_bad(cur + 7) || has_bad(cur + 23) || has_bad(cur + 27)) return false;
                cur += 45;
                continue;
            }
#endif
            cur += 7;
            while (cur < end && kQuoted[static_cast<unsigned char>(*cur)] == 0) ++cur;
            if (end - cur < 2 || cur[0] != '"' || cur[1] != ')') return false;
            cur += 2;
        } else if (c1 == 'w' && rem >= 7 && cur[2] == 'i' && cur[3] == 'd' && cur[4] == 't' && cur[5] == 'h' &&
                   cur[6] == ' ') {
            cur += 7;
            if (!skip_plain_tail()) return false;
        } else if (c1 == 't' && rem >= 8 && cur[2] == 's' && cur[3] == 't' && cur[4] == 'a' && cur[5] == 'm' &&
                   cur[6] == 'p' && cur[7] == ' ') {
            cur += 8;
            if (!skip_plain_tail()) return false;
        } else {
            return false;
        }
    }
}

int keep_nested_kw(std::string_view parent, std::string_view kw, Reads what) {
    if (parent == "zone") return (kw == "filled_polygon" || kw == "fill_segments") ? -1 : 1;
    if (kw.size() >= 3 && kw[0] == 'f' && kw[1] == 'p' && kw[2] == '_') return kw == "fp_text" ? 1 : 0;
    if (kw == "model" || kw == "path" || kw == "embedded_fonts") return -1;
    if (kw == "tstamp" || kw == "attr" || kw == "tags" || kw == "sheetname" ||
        kw == "group" || kw == "net_tie_pad_groups" || kw == "component_classes" || kw == "stackup")
        return 1;
    if (kw == "zone") return (what & (reads::kZones | reads::kZoneFills)) != 0 ? 1 : -1;
    return 0;
}

bool keep_nested(std::string_view parent, std::string_view kw, std::string_view raw, Reads what) {
    if (parent == "zone") return kw != "filled_polygon" && kw != "fill_segments";  // fills: read from the text
    if (kw == "pad") return (what & reads::kPads) != 0 && !SimpleFields(raw).pad();
    if (kw == "property") return !SimpleFields(raw).hidden_property();
    if (kw == "at" || kw == "layer" || kw == "uuid") return !SimpleFields(raw).header(kw);
    return keep_in_footprint(kw, raw, what);
}
// As keep_nested, with the footprints' fields.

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

// DSNLEXER skips a line if its first non-blank character is '#'. Remove these lines
// before the scan. Their parentheses, quotes and layer fields are not board data.
// Keep the newlines for diagnostics. A board without comments needs no copy.
std::string remove_board_comments(std::string_view text) {
    std::string out;
    std::size_t copied = 0;
    for (auto mark = text.find('#'); mark != std::string_view::npos; mark = text.find('#', mark + 1)) {
        const auto prev = mark == 0 ? std::string_view::npos : text.find_last_not_of(" \t\r", mark - 1);
        if (prev != std::string_view::npos && text[prev] != '\n') continue;
        out.append(text.substr(copied, mark - copied));
        mark = text.find('\n', mark);
        if (mark == std::string_view::npos) return out;
        copied = mark;
    }
    if (copied) out.append(text.substr(copied));
    return out;
}

Board read_impl(std::string_view text, StageTimes* times, unsigned threads, Reads what, std::optional<FileText>* file) {
    StageTimer comments(times, Stage::Parse);
    const std::string uncommented = remove_board_comments(text);
    if (!uncommented.empty()) text = uncommented;
    comments.stop();
    ParseFilter filter;
    filter.top = [what](std::string_view kw) { return kw != "segment" && keep_item(kw, what); };
    filter.parents[0] = "footprint";
    filter.parents[1] = "zone";
    filter.nested = [what](std::string_view parent, std::string_view kw, std::string_view raw) { return keep_nested(parent, kw, raw, what); };
    filter.nested_kw = [what](std::string_view parent, std::string_view kw) { return keep_nested_kw(parent, kw, what); };
    filter.fast_skip = fast_skip_fp_graphic;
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
    b.read = what;
    // Building the board: its whole time, less the fills timed inside it.
    const double fills_before = times ? (*times)[Stage::ReadFills] : 0;
    StageTimer build(times, Stage::BuildBoard);
    auto polygons = Loader(b, text, times).load(*root, workers);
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
        auto& dst = job.other ? b.zones[job.zone].other_fills : b.zones[job.zone].fills;
        dst[job.fill].poly = Polygon(std::move(rings));
    });
    return b;
}
}  // namespace

void set_max_error(Board& b, double max_error) {
    for (auto* graphics : {&b.graphics, &b.surface, &b.mask_graphics})
        for (CopperGraphic& g : *graphics)
            if (uses_max_error(g.geom)) g.copper = build_graphic_copper(g.geom, max_error);
}

Board read_board(std::string_view text, StageTimes* times, unsigned threads, Reads what) {
    return read_impl(text, times, threads, what, nullptr);
}

namespace {

ParseFilter full_board_filter() {
    ParseFilter filter;
    filter.top = [](std::string_view kw) { return keep_item(kw, reads::kAll); };
    filter.parents[0] = "footprint";
    filter.parents[1] = "zone";
    filter.nested = [](std::string_view parent, std::string_view kw, std::string_view raw) {
        return keep_nested(parent, kw, raw, reads::kAll);
    };
    filter.nested_kw = [](std::string_view parent, std::string_view kw) { return keep_nested_kw(parent, kw, reads::kAll); };
    filter.fast_skip = fast_skip_fp_graphic;
    return filter;
}

void relocate(SNode& node, const scan::Element& from, const scan::Element& to) {
    if (from.line == to.line && from.begin == to.begin) return;
    node.line = to.line + (node.line - from.line);
    if (node.skipped) {
        node.raw_begin = to.begin + (node.raw_begin - from.begin);
        node.raw_end = to.begin + (node.raw_end - from.begin);
    }
    for (auto& child : node.items) relocate(child, from, to);
}

using Changed = std::unordered_set<std::string>;

template <class Items, class Dirty>
bool map_items(IndexMap& map, const Items& before, const Items& after, Dirty dirty) {
    std::unordered_map<std::string_view, std::size_t> ids;
    map.next.assign(before.size(), -1);
    map.prev.assign(after.size(), -1);
    for (std::size_t i = 0; i < before.size(); ++i)
        if (!ids.emplace(before[i].uuid, i).second) return false;
    int last = -1;
    for (std::size_t i = 0; i < after.size(); ++i) {
        if (dirty(after[i])) continue;
        auto it = ids.find(after[i].uuid);
        if (it == ids.end() || static_cast<int>(it->second) <= last) return false;
        last = static_cast<int>(it->second);
        map.link(it->second, i);
    }
    return true;
}

bool global_footprints(const Board& b) {
    for (const auto& g : b.graphics) if (g.footprint >= 0) return true;
    for (const auto& f : b.footprints)
        if (!f.courtyard[0].empty() || !f.courtyard[1].empty()) return true;
    for (const auto& p : b.pads) if (p.castellated) return true;
    for (const auto& e : b.edges) if (e.footprint >= 0) return true;
    for (const auto& z : b.zones) if (z.footprint >= 0) return true;
    return false;
}

IndexMap identity(std::size_t n) {
    IndexMap map;
    map.next.resize(n);
    std::iota(map.next.begin(), map.next.end(), 0);
    map.prev = map.next;
    return map;
}

void identity_zones(const Board& b, Edits& edits) {
    edits.zones = identity(b.zones.size());
    edits.fills.clear();
    edits.fills.reserve(b.zones.size());
    for (const auto& z : b.zones) edits.fills.push_back(identity(z.fills.size()));
    edits.zones_changed = false;
}

IndexMap match_fills(const std::vector<ZoneFill>& old_fills, const std::vector<std::uint64_t>& old_hashes,
                     const std::vector<ZoneFill>& new_fills, const std::vector<std::uint64_t>& new_hashes,
                     bool& any_changed) {
    IndexMap map;
    map.next.assign(old_fills.size(), -1);
    map.prev.assign(new_fills.size(), -1);
    std::unordered_multimap<std::uint64_t, std::size_t> by_hash;
    by_hash.reserve(old_fills.size());
    for (std::size_t i = 0; i < old_fills.size(); ++i) by_hash.emplace(old_hashes[i], i);
    std::size_t matched = 0;
    for (std::size_t j = 0; j < new_fills.size(); ++j) {
        auto [a, b] = by_hash.equal_range(new_hashes[j]);
        for (auto it = a; it != b; ++it) {
            const std::size_t i = it->second;
            if (map.next[i] < 0 && same_fill(old_fills[i], new_fills[j])) {
                map.link(i, j);
                ++matched;
                break;
            }
        }
    }
    if (matched != old_fills.size() || matched != new_fills.size()) any_changed = true;
    return map;
}

bool map_zones_and_fills(Edits& edits, const Board& before, const std::vector<std::vector<std::uint64_t>>& old_hashes,
                         const Board& after, const std::vector<std::vector<std::uint64_t>>& new_hashes,
                         const Changed& changed_zones) {
    if (before.zones.size() != after.zones.size()) return false;
    if (changed_zones.empty()) {
        identity_zones(after, edits);
        return true;
    }
    std::unordered_set<std::string_view> seen_uuids;
    for (const auto& z : before.zones) {
        if (z.footprint >= 0) continue;
        if (!z.uuid.empty() && !seen_uuids.insert(z.uuid).second && changed_zones.count(z.uuid)) return false;
    }
    edits.zones.next.assign(before.zones.size(), -1);
    edits.zones.prev.assign(after.zones.size(), -1);
    edits.fills.assign(after.zones.size(), {});
    edits.zones_changed = false;
    for (std::size_t zi = 0; zi < after.zones.size(); ++zi) {
        const Zone& old_z = before.zones[zi];
        const Zone& new_z = after.zones[zi];
        if (old_z.uuid != new_z.uuid || old_z.footprint != new_z.footprint) return false;
        if (old_z.footprint >= 0 || !changed_zones.count(new_z.uuid)) {
            if (!same_zone_drc_props(old_z, new_z) || old_z.fills.size() != new_z.fills.size()) return false;
            edits.zones.link(zi, zi);
            edits.fills[zi] = identity(new_z.fills.size());
            continue;
        }
        if (old_z.uuid.empty() || !old_z.other_fills.empty() || !new_z.other_fills.empty()) return false;
        if (old_z.rule_area || new_z.rule_area) {
            if (!same_zone_drc_props(old_z, new_z) || !old_z.fills.empty() || !new_z.fills.empty()) return false;
            edits.zones.link(zi, zi);
            edits.fills[zi] = identity(0);
            continue;
        }
        const bool ignore_filled = old_z.fills.empty() || new_z.fills.empty();
        if (!same_zone_drc_props(old_z, new_z, ignore_filled)) return false;
        edits.zones.link(zi, zi);
        edits.fills[zi] = match_fills(old_z.fills, old_hashes[zi], new_z.fills, new_hashes[zi], edits.zones_changed);
    }
    return true;
}

bool notes_affected_by_shift(const Board& b, int first_shifted_line) {
    if (first_shifted_line == std::numeric_limits<int>::max()) return false;
    for (const auto& note : b.notes) {
        if (note.find(" zones not filled: ") != std::string::npos) continue;
        const auto at = note.rfind("at line ");
        if (at == std::string::npos) return true;
        int line = 0;
        std::size_t p = at + 8;
        bool any = false;
        while (p < note.size() && std::isdigit(static_cast<unsigned char>(note[p]))) {
            line = line * 10 + (note[p] - '0');
            ++p;
            any = true;
        }
        if (!any || line >= first_shifted_line) return true;
    }
    return false;
}

bool try_update_zones_in_place(Board& board, std::vector<std::vector<std::uint64_t>>& fill_hashes,
                               const std::map<std::string, std::string>& net_table, const SNode& old_root,
                               const SNode& new_root, std::string_view old_text, std::string_view new_text,
                               const std::vector<scan::Element>& old_elems, const std::vector<scan::Element>& new_elems,
                               const std::vector<std::size_t>& changed_slots, unsigned threads, StageTimes* times,
                               Edits& edits) {
    int first_shifted_line = std::numeric_limits<int>::max();
    std::size_t first_shifted_idx = old_elems.size();
    for (std::size_t i = 0; i < old_elems.size(); ++i) {
        if (old_elems[i].line != new_elems[i].line) {
            first_shifted_line = old_elems[i].line;
            first_shifted_idx = i;
            break;
        }
    }
    if (first_shifted_idx < old_elems.size()) {
        if (notes_affected_by_shift(board, first_shifted_line)) return false;
        for (std::size_t k = first_shifted_idx; k < old_elems.size(); ++k) {
            if (k == 0) continue;
            if (old_elems[k].line <= old_elems[k - 1].line) return false;
            const auto gap = old_text.substr(old_elems[k - 1].end, old_elems[k].begin - old_elems[k - 1].end);
            if (gap.find('\n') == std::string_view::npos) return false;
        }
    }

    std::unordered_map<std::string_view, int> net_ids;
    std::unordered_map<std::string_view, std::size_t> zone_by_uuid;
    std::unordered_set<std::string_view> dup_uuids;
    if (!changed_slots.empty()) {
        net_ids.reserve(board.nets.size());
        for (std::size_t i = 1; i < board.nets.size(); ++i) net_ids.emplace(board.nets[i], static_cast<int>(i));
        zone_by_uuid.reserve(board.zones.size());
        for (std::size_t zi = 0; zi < board.zones.size(); ++zi) {
            const Zone& z = board.zones[zi];
            if (z.footprint >= 0 || z.uuid.empty()) continue;
            if (!zone_by_uuid.emplace(z.uuid, zi).second) dup_uuids.insert(z.uuid);
        }
        for (auto id : dup_uuids) zone_by_uuid.erase(id);
    }

    struct ZoneWork {
        std::size_t slot = 0;
        std::size_t zi = 0;
        Zone meta;
        std::vector<const SNode*> new_fill_nodes;
        std::vector<int> raw_match;
        std::vector<char> old_used;
        std::vector<ZoneFill> fills;
        std::vector<std::uint64_t> hashes;
        IndexMap fill_map;
    };
    std::vector<ZoneWork> jobs;
    jobs.reserve(changed_slots.size());
    std::unordered_set<std::size_t> touched_zones;

    for (std::size_t slot : changed_slots) {
        const SNode& from = old_root.items[slot];
        const SNode& to = new_root.items[slot];
        if (from.head() != "zone" || to.head() != "zone") return false;
        const std::string id = uuid_of(to);
        if (id.empty() || id != uuid_of(from)) return false;
        auto it = zone_by_uuid.find(id);
        if (it == zone_by_uuid.end()) return false;
        const std::size_t zi = it->second;
        const Zone& old_z = board.zones[zi];
        if (old_z.line != from.line || !touched_zones.insert(zi).second) return false;
        if (from.find("fill_segments") || !old_z.other_fills.empty() || !old_z.tech_layers.empty() ||
            old_z.other_layers != 0 || old_z.absent_inner != 0) return false;
        if (board.incomplete_geometry) {
            std::size_t saved = 0;
            for (const auto& c : from.items)
                if (c.is_list && c.head() == "filled_polygon") ++saved;
            if (saved != old_z.fills.size()) return false;
        }

        ZoneWork job;
        job.slot = slot;
        job.zi = zi;
        if (!Loader::read_zone_meta(to, board, net_table, net_ids, job.meta)) return false;
        if (old_z.thick_outline != job.meta.thick_outline) return false;
        if (old_z.thick_outline && old_z.line != job.meta.line) return false;
        job.meta.group = old_z.group;
        if (old_z.rule_area || job.meta.rule_area) {
            if (!same_zone_drc_props(old_z, job.meta) || !old_z.fills.empty()) return false;
            for (const auto& c : to.items)
                if (c.is_list && c.head() == "filled_polygon") return false;
            job.fill_map = identity(0);
            jobs.push_back(std::move(job));
            continue;
        }
        if (!same_zone_drc_props(old_z, job.meta, /*ignore_filled=*/true)) return false;
        for (const auto& c : to.items)
            if (c.is_list && c.head() == "filled_polygon") job.new_fill_nodes.push_back(&c);
        if (old_z.thick_outline && old_z.fills.empty() != job.new_fill_nodes.empty()) return false;
        job.raw_match.assign(job.new_fill_nodes.size(), -1);
        job.old_used.assign(old_z.fills.size(), 0);
        jobs.push_back(std::move(job));
    }

    struct PendingRing {
        std::size_t job_idx = 0;
        std::size_t fill_pos = 0;
        const SNode* node = nullptr;
        int layer = -1;
        std::vector<Vec> ring;
        std::exception_ptr error;
        bool supported = true;
    };
    auto default_layer = [&](const PendingRing& p) {
        const auto layers = jobs[p.job_idx].meta.layers;
        return layers ? static_cast<int>(std::countr_zero(layers)) : -1;
    };
    std::vector<PendingRing> pending;
    {
        StageTimer fill_timer(times, Stage::ReadFills);
        for (std::size_t ji = 0; ji < jobs.size(); ++ji) {
            auto& job = jobs[ji];
            if (job.new_fill_nodes.empty()) continue;
            const SNode& from = old_root.items[job.slot];
            const Zone& old_z = board.zones[job.zi];
            std::vector<std::string_view> old_raw;
            for (const auto& c : from.items)
                if (c.is_list && c.skipped && c.head() == "filled_polygon")
                    old_raw.push_back(old_text.substr(c.raw_begin, c.raw_end - c.raw_begin));
            std::unordered_multimap<std::size_t, std::size_t> by_raw;
            const bool can_raw = old_raw.size() == old_z.fills.size() && !old_raw.empty();
            if (can_raw) {
                by_raw.reserve(old_raw.size());
                for (std::size_t fi = 0; fi < old_raw.size(); ++fi)
                    by_raw.emplace(std::hash<std::string_view>{}(old_raw[fi]), fi);
            }
            for (std::size_t pos = 0; pos < job.new_fill_nodes.size(); ++pos) {
                const SNode* c = job.new_fill_nodes[pos];
                bool matched = false;
                if (can_raw && c->skipped) {
                    const auto raw = new_text.substr(c->raw_begin, c->raw_end - c->raw_begin);
                    const auto key = std::hash<std::string_view>{}(raw);
                    auto [a, b] = by_raw.equal_range(key);
                    for (auto it = a; it != b; ++it) {
                        const std::size_t fi = it->second;
                        if (!job.old_used[fi] && old_raw[fi] == raw) {
                            job.old_used[fi] = 1;
                            job.raw_match[pos] = static_cast<int>(fi);
                            matched = true;
                            break;
                        }
                    }
                }
                if (!matched) pending.push_back({ji, pos, c, -1, {}, {}, true});
            }
        }

        if (pending.size() >= 2 && threads > 1) {
            std::atomic<std::size_t> next_p{0};
            run_parallel(static_cast<unsigned>(std::min<std::size_t>(threads, pending.size())), [&](unsigned) {
                for (;;) {
                    const auto idx = next_p.fetch_add(1, std::memory_order_relaxed);
                    if (idx >= pending.size()) break;
                    auto& p = pending[idx];
                    try {
                        p.supported = parse_fill_ring(board, new_text, *p.node, p.layer, p.ring, default_layer(p));
                    } catch (const ParseError&) {
                        p.error = std::current_exception();
                    }
                }
            });
        } else {
            for (auto& p : pending)
                p.supported = parse_fill_ring(board, new_text, *p.node, p.layer, p.ring, default_layer(p));
        }
        for (const auto& p : pending) {
            if (p.error) std::rethrow_exception(p.error);
            if (!p.supported) return false;
        }

        struct NewPoly {
            std::size_t job_idx = 0;
            std::size_t out_idx = 0;
            int layer = -1;
            std::vector<Vec> ring;
            ZoneFill built;
        };
        std::vector<NewPoly> to_build;
        std::vector<std::vector<std::size_t>> job_pending(jobs.size());
        for (std::size_t pi = 0; pi < pending.size(); ++pi) job_pending[pending[pi].job_idx].push_back(pi);

        for (std::size_t ji = 0; ji < jobs.size(); ++ji) {
            auto& job = jobs[ji];
            const Zone& old_z = board.zones[job.zi];
            const auto& old_h = fill_hashes[job.zi];
            std::unordered_multimap<std::uint64_t, std::size_t> by_geom;
            for (std::size_t fi = 0; fi < old_z.fills.size(); ++fi)
                if (!job.old_used[fi]) by_geom.emplace(old_h[fi], fi);

            std::size_t p_cursor = 0;
            job.fills.reserve(job.new_fill_nodes.size());
            job.hashes.reserve(job.new_fill_nodes.size());
            std::vector<int> out_old_fi;
            out_old_fi.reserve(job.new_fill_nodes.size());

            for (std::size_t pos = 0; pos < job.new_fill_nodes.size(); ++pos) {
                if (job.raw_match[pos] >= 0) {
                    const auto fi = static_cast<std::size_t>(job.raw_match[pos]);
                    job.fills.push_back(old_z.fills[fi]);
                    job.hashes.push_back(old_h[fi]);
                    out_old_fi.push_back(static_cast<int>(fi));
                    continue;
                }
                auto& p = pending[job_pending[ji][p_cursor++]];
                if (p.layer < 0 || p.ring.size() < 3) continue;
                const auto h = hash_single_ring(p.layer, p.ring);
                int matched_fi = -1;
                auto [a, b] = by_geom.equal_range(h);
                for (auto it = a; it != b; ++it) {
                    const std::size_t fi = it->second;
                    if (!job.old_used[fi] && same_single_ring(p.layer, p.ring, old_z.fills[fi])) {
                        job.old_used[fi] = 1;
                        matched_fi = static_cast<int>(fi);
                        break;
                    }
                }
                if (matched_fi >= 0) {
                    const auto fi = static_cast<std::size_t>(matched_fi);
                    job.fills.push_back(old_z.fills[fi]);
                    job.hashes.push_back(old_h[fi]);
                    out_old_fi.push_back(matched_fi);
                } else {
                    const std::size_t out_idx = job.fills.size();
                    job.fills.push_back({});
                    job.hashes.push_back(h);
                    out_old_fi.push_back(-1);
                    to_build.push_back({ji, out_idx, p.layer, std::move(p.ring), {}});
                }
            }

            if (old_z.filled != job.meta.filled && !old_z.fills.empty() && !job.fills.empty()) return false;

            job.fill_map.next.assign(old_z.fills.size(), -1);
            job.fill_map.prev.assign(job.fills.size(), -1);
            for (std::size_t nf = 0; nf < out_old_fi.size(); ++nf)
                if (out_old_fi[nf] >= 0) job.fill_map.link(static_cast<std::size_t>(out_old_fi[nf]), nf);
        }

        if (to_build.size() >= 2 && threads > 1) {
            std::atomic<std::size_t> next_b{0};
            run_parallel(static_cast<unsigned>(std::min<std::size_t>(threads, to_build.size())), [&](unsigned) {
                for (;;) {
                    const auto idx = next_b.fetch_add(1, std::memory_order_relaxed);
                    if (idx >= to_build.size()) break;
                    auto& b = to_build[idx];
                    b.built = make_fill_from_ring(b.layer, std::move(b.ring));
                }
            });
        } else {
            for (auto& b : to_build) b.built = make_fill_from_ring(b.layer, std::move(b.ring));
        }
        for (auto& b : to_build) jobs[b.job_idx].fills[b.out_idx] = std::move(b.built);
    }

    std::size_t old_unfilled = 0, new_unfilled = 0;
    for (const auto& z : board.zones)
        if (!z.rule_area && !z.filled && z.layers) ++old_unfilled;
    new_unfilled = old_unfilled;
    for (const auto& job : jobs) {
        const Zone& old_z = board.zones[job.zi];
        if (old_z.rule_area || !old_z.layers) continue;
        if (!old_z.filled) --new_unfilled;
        if (!job.meta.filled) ++new_unfilled;
    }
    if (old_unfilled != new_unfilled && old_unfilled > 0 &&
        (board.notes.empty() || board.notes[0].find(" zones not filled: ") == std::string::npos))
        return false;

    if (first_shifted_idx < old_elems.size()) {
        auto shift_line = [&](int& line) {
            if (line < first_shifted_line) return;
            auto it = std::upper_bound(old_elems.begin(), old_elems.end(), line,
                                       [](int l, const scan::Element& e) { return l < e.line; });
            if (it != old_elems.begin()) {
                const std::size_t k = static_cast<std::size_t>((it - 1) - old_elems.begin());
                line += new_elems[k].line - old_elems[k].line;
            }
        };
        for (auto& t : board.tracks) shift_line(t.line);
        for (auto& v : board.vias) shift_line(v.line);
        for (auto& f : board.footprints) shift_line(f.line);
        for (auto& p : board.pads) shift_line(p.line);
        for (auto& e : board.edges) shift_line(e.line);
        for (auto& g : board.graphics) shift_line(g.line);
        for (auto& t : board.texts) shift_line(t.line);
        for (auto& z : board.zones) shift_line(z.line);
        for (auto& d : board.disabled_items) shift_line(d.line);
        for (auto& o : board.outline) shift_line(o.line);
        for (auto& et : board.edge_texts) shift_line(et.line);
    }

    edits.tracks = identity(board.tracks.size());
    edits.vias = identity(board.vias.size());
    edits.pads = identity(board.pads.size());
    identity_zones(board, edits);
    for (auto& job : jobs) {
        Zone& z = board.zones[job.zi];
        const std::size_t old_count = z.fills.size();
        const std::size_t new_count = job.fills.size();
        z.filled = job.meta.filled;
        z.line = job.meta.line;
        z.fills = std::move(job.fills);
        fill_hashes[job.zi] = std::move(job.hashes);
        std::size_t matched = 0;
        for (int p : job.fill_map.prev)
            if (p >= 0) ++matched;
        if (matched != old_count || matched != new_count) edits.zones_changed = true;
        edits.fills[job.zi] = std::move(job.fill_map);
    }
    if (old_unfilled != new_unfilled) {
        const auto note = std::to_string(new_unfilled) + " zones not filled: not checked (fill them in KiCad, then check again)";
        if (old_unfilled > 0 && new_unfilled > 0) board.notes[0] = note;
        else if (old_unfilled > 0) board.notes.erase(board.notes.begin());
        else board.notes.insert(board.notes.begin(), note);
    }
    return true;
}

bool replace_segment(Board& board, const SNode& from, const SNode& to, Edits& edits) {
    if (from.head() != "segment" || to.head() != "segment") return false;
    auto net = [](const SNode& n) {
        const auto* field = n.find("net");
        return field && field->size() > 1 ? std::pair{field->atom_at(1), field->items[1].quoted}
                                          : std::pair{std::string(), false};
    };
    const auto id = uuid_of(from);
    if (id.empty() || id != uuid_of(to) || net(from) != net(to)) return false;
    auto& tracks = board.tracks;
    auto t = std::find_if(tracks.begin(), tracks.end(), [&](const Track& x) { return x.uuid == id; });
    if (t == tracks.end() || t->line != from.line || t->arc ||
        std::any_of(t + 1, tracks.end(), [&](const Track& x) { return x.uuid == id; })) return false;
    if (from.find("layers") || to.find("layers")) return false;
    const int layer = board.copper_index(req(to, "layer").atom_at(1));
    if (layer < 0 || board.copper_index(req(from, "layer").atom_at(1)) < 0) return false;
    const Vec a = point(req(to, "start"));
    const Vec b = point(req(to, "end"));
    Loader::track_properties(to, *t);
    t->mask_margin = std::max(t->local_mask_margin.value_or(board.mask_margin), -half_of(t->width));
    t->a = a;
    t->b = b;
    t->layer = layer;
    edits.tracks = identity(tracks.size());
    edits.tracks.invalidate(static_cast<std::size_t>(t - tracks.begin()));
    edits.vias = identity(board.vias.size());
    edits.pads = identity(board.pads.size());
    identity_zones(board, edits);
    return true;
}

}  // namespace

Edits BoardSession::read(std::string_view input, StageTimes* times, unsigned threads, Reads what) {
    Edits edits;
    if (what == reads::kAll && last_reads == reads::kAll && !elements.empty() && input == text) {
        edits.tracks = identity(board.tracks.size());
        edits.vias = identity(board.vias.size());
        edits.pads = identity(board.pads.size());
        identity_zones(board, edits);
        edits.local = true;
        return edits;
    }
    if (what != reads::kAll) {
        if (last_reads == what && !text.empty() && input == text) {
            edits.tracks = identity(board.tracks.size());
            edits.vias = identity(board.vias.size());
            edits.pads = identity(board.pads.size());
            identity_zones(board, edits);
            edits.local = true;
            return edits;
        }
        root = {};
        elements.clear();
        hashes.clear();
        net_table.clear();
        fill_hashes.clear();
        text.clear();
        uncommented.clear();
        cache.reset();
        board = read_board(input, times, threads, what);
        text.assign(input);
        last_reads = what;
        return Edits{};
    }
    if (last_reads != reads::kAll) {
        root = {};
        elements.clear();
        hashes.clear();
        net_table.clear();
        fill_hashes.clear();
        text.clear();
        uncommented.clear();
        cache.reset();
        last_reads = reads::kAll;
    }
    StageTimer comments(times, Stage::Parse);
    const auto original = input;
    std::string clean = remove_board_comments(input);
    if (!clean.empty()) input = clean;
    const std::string_view previous = uncommented.empty() ? text : uncommented;
    comments.stop();
    const unsigned n = reader_threads(input.size(), threads, std::thread::hardware_concurrency());
    StageTimer scan_time(times, Stage::Scan);
    auto top = scan::top_level(input, n);
    scan_time.stop();
    auto plain = [&] {
        root = {};
        elements.clear();
        hashes.clear();
        net_table.clear();
        fill_hashes.clear();
        text.clear();
        board = read_board(input, times, threads);
        text.assign(original);
        uncommented.clear();
        last_reads = reads::kAll;
        return Edits{};
    };
    if (!top) return plain();
    StageTimer parse_time(times, Stage::Parse);
    auto slice = [](std::string_view s, const scan::Element& e) { return s.substr(e.begin, e.end - e.begin); };
    auto& parts = top->elements;
    const auto filter = full_board_filter();
    SNode next;
    next.is_list = true;
    next.line = top->line;
    next.items.reserve(parts.size());
    std::vector<std::size_t> keys(parts.size());
    std::vector<char> same_slot(parts.size(), 0);
    if (n > 1 && parts.size() >= 2) {
        std::vector<std::size_t> cut{0};
        for (unsigned t = 1; t < n; ++t) {
            const std::size_t target = input.size() / n * t;
            auto it = std::lower_bound(parts.begin(), parts.end(), target,
                                       [](const scan::Element& e, std::size_t at) { return e.begin < at; });
            cut.push_back(static_cast<std::size_t>(it - parts.begin()));
        }
        cut.push_back(parts.size());
        run_parallel(n, [&](unsigned t) {
            for (std::size_t i = cut[t]; i < cut[t + 1]; ++i) {
                const auto raw = slice(input, parts[i]);
                const auto key = keys[i] = std::hash<std::string_view>{}(raw);
                if (i < elements.size() && hashes[i] == key && slice(previous, elements[i]) == raw) same_slot[i] = 1;
            }
        });
    } else {
        for (std::size_t i = 0; i < parts.size(); ++i) {
            const auto raw = slice(input, parts[i]);
            const auto key = keys[i] = std::hash<std::string_view>{}(raw);
            if (i < elements.size() && hashes[i] == key && slice(previous, elements[i]) == raw) same_slot[i] = 1;
        }
    }
    std::vector<char> used(elements.size());
    std::unordered_multimap<std::size_t, std::size_t> positions;
    Changed changed, footprints, changed_zones;
    bool local = !elements.empty();
    bool aligned = local && root.line == next.line && parts.size() == elements.size();
    bool same_order = aligned;
    std::size_t last = 0, modified = 0, removed = 0;
    std::size_t non_zone_parsed = 0, non_zone_removed = 0;
    std::vector<std::size_t> to_parse;
    auto mark = [&](const SNode& node, std::string_view raw, bool is_removed) {
        const auto& h = node.head();
        if (h == "segment" || h == "arc" || h == "via") {
            changed.insert(uuid_of(node));
            ++(is_removed ? non_zone_removed : non_zone_parsed);
        } else if (h == "footprint" || h == "module") {
            const auto* id = node.find("uuid");
            if (id && id->skipped) {
                SimpleFields fields(raw.substr(id->raw_begin, id->raw_end - id->raw_begin));
                if (!fields.header("uuid")) local = false;
                footprints.emplace(fields.value);
            } else footprints.insert(uuid_of(node));
            ++(is_removed ? non_zone_removed : non_zone_parsed);
        } else if (h == "gr_text" || h == "gr_text_box") {
            ++(is_removed ? non_zone_removed : non_zone_parsed);
        } else if (h == "zone") {
            changed_zones.insert(uuid_of(node));
        } else {
            local = false;
            ++(is_removed ? non_zone_removed : non_zone_parsed);
        }
    };
    try {
        if (elements.empty()) {
            parse_elements(input, filter, parts, n, next);
            edits.parsed = parts.size();
        } else {
            for (std::size_t i = 0; i < parts.size(); ++i) {
                const auto raw = slice(input, parts[i]);
                const auto key = keys[i];
                auto matches = [&](std::size_t k) {
                    return k < elements.size() && !used[k] && hashes[k] == key && slice(previous, elements[k]) == raw;
                };
                std::size_t old = i;
                if (aligned && parts[i].line != elements[i].line) aligned = false;
                if (!(same_slot[i] && !used[i])) {
                    if (positions.empty())
                        for (std::size_t j = 0; j < hashes.size(); ++j) positions.emplace(hashes[j], j);
                    auto [a, b] = positions.equal_range(key);
                    while (a != b && !matches(a->second)) ++a;
                    if (a == b) {
                        next.items.emplace_back();
                        to_parse.push_back(i);
                        ++edits.parsed;
                        modified = i;
                        continue;
                    }
                    old = a->second;
                }
                if (old < last) local = false;
                last = old;
                if (i != old) {
                    aligned = false;
                    same_order = false;
                }
                used[old] = 1;
                next.items.push_back(std::move(root.items[old]));
                relocate(next.items.back(), elements[old], parts[i]);
            }
            if (to_parse.size() >= 4 && n > 1) {
                std::vector<SNode> parsed_nodes(to_parse.size());
                std::vector<std::exception_ptr> errors(to_parse.size());
                std::atomic<std::size_t> cursor{0};
                run_parallel(static_cast<unsigned>(std::min<std::size_t>(n, to_parse.size())), [&](unsigned) {
                    for (;;) {
                        const auto k = cursor.fetch_add(1, std::memory_order_relaxed);
                        if (k >= to_parse.size()) break;
                        try {
                            SNode holder;
                            append_element(input, filter, parts, to_parse[k], holder);
                            if (!holder.items.empty()) parsed_nodes[k] = std::move(holder.items[0]);
                        } catch (const ParseError&) {
                            errors[k] = std::current_exception();
                        }
                    }
                });
                for (const auto& err : errors)
                    if (err) std::rethrow_exception(err);
                for (std::size_t k = 0; k < to_parse.size(); ++k) {
                    next.items[to_parse[k]] = std::move(parsed_nodes[k]);
                    if (local) mark(next.items[to_parse[k]], input, false);
                }
            } else {
                for (std::size_t idx : to_parse) {
                    SNode holder;
                    append_element(input, filter, parts, idx, holder);
                    if (!holder.items.empty()) next.items[idx] = std::move(holder.items[0]);
                    if (local) mark(next.items[idx], input, false);
                }
            }
        }
    } catch (const ParseError&) {
        parse_time.stop();
        return plain();
    }
    for (std::size_t i = 0; i < used.size(); ++i)
        if (!used[i]) {
            if (local) mark(root.items[i], previous, true);
            ++removed;
        }
    local = local && !changed.count("") && !footprints.count("") && !changed_zones.count("") &&
            std::max(non_zone_removed, non_zone_parsed) <= std::max<std::size_t>(4, parts.size() / 5);
    parse_time.stop();
    const double fills = times ? (*times)[Stage::ReadFills] : 0;
    StageTimer build(times, Stage::BuildBoard);
    if (local && aligned && edits.parsed == 0 && removed == 0) {
        edits.tracks = identity(board.tracks.size());
        edits.vias = identity(board.vias.size());
        edits.pads = identity(board.pads.size());
        identity_zones(board, edits);
        edits.local = true;
    } else if (local && aligned && edits.parsed == 1 && replace_segment(board, root.items[modified], next.items[modified], edits)) {
        edits.local = true;
    } else if (local && same_order && non_zone_parsed == 0 && non_zone_removed == 0 &&
               try_update_zones_in_place(board, fill_hashes, net_table, root, next, previous, input, elements, parts, to_parse,
                                         n, times, edits)) {
        edits.local = true;
    } else {
        Board fresh;
        Loader loader(fresh, input, times, elements.empty() ? nullptr : &board, elements.empty() ? nullptr : &fill_hashes);
        auto polygons = loader.load(next, n);
        {
            StageTimer indexes(times, Stage::ReadFills);
            for_fills(polygons.size(), n, [&](std::size_t i) {
                auto& job = polygons[i];
                std::vector<std::vector<Vec>> rings;
                rings.push_back(std::move(job.points));
                auto& dst = job.other ? fresh.zones[job.zone].other_fills : fresh.zones[job.zone].fills;
                dst[job.fill].poly = Polygon(std::move(rings));
            });
        }
        auto fresh_hashes = compute_fill_hashes(fresh);
        auto dirty = [&](const auto& item) { return changed.count(item.uuid); };
        edits.local = local && board.nets == fresh.nets && board.groups.empty() && fresh.groups.empty() &&
                      (footprints.empty() || (!global_footprints(board) && !global_footprints(fresh))) &&
                      map_items(edits.tracks, board.tracks, fresh.tracks, dirty) &&
                      map_items(edits.vias, board.vias, fresh.vias, dirty) &&
                      map_items(edits.pads, board.pads, fresh.pads, [&](const Pad& pad) {
                          return footprints.count(fresh.footprints[static_cast<std::size_t>(pad.footprint)].uuid);
                      }) &&
                      map_zones_and_fills(edits, board, fill_hashes, fresh, fresh_hashes, changed_zones);
        net_table = loader.net_table();
        fill_hashes = std::move(fresh_hashes);
        board = std::move(fresh);
    }
    root = std::move(next);
    if (original.size() > text.capacity()) text.reserve(original.size() + 4096);
    text.assign(original);
    uncommented = std::move(clean);
    elements = std::move(parts);
    hashes = std::move(keys);
    build.stop();
    if (times) (*times)[Stage::BuildBoard] -= (*times)[Stage::ReadFills] - fills;
    return edits;
}

Board load_board(const std::filesystem::path& path, StageTimes* times, unsigned threads, Reads what) {
    StageTimer map(times, Stage::MapFile);
    std::optional<FileText> file(std::in_place, path);
    map.stop();
    return read_impl(file->view(), times, threads, what, &file);
}

}  // namespace hd
