// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/board.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <bitset>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iterator>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "board_number.hpp"
#include "courtyard.hpp"
#include "file_text.hpp"
#include "graphic_outline.hpp"
#include "hd/dru.hpp"
#include "hd/kicad_text.hpp"
#include "hd/rules.hpp"
#include "hd/sexpr.hpp"
#include "item_kinds.hpp"
#include "kicad_arc.hpp"
#include "kicad_poly.hpp"
#include "kicad_shapes.hpp"
#include "parallel.hpp"
#include "scan.hpp"
#include "sexpr_parallel.hpp"
#include "sliver.hpp"
#include "zone_outline.hpp"
#include "text.hpp"
#include "utf8.hpp"

namespace hd {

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

// An item id as KiCad compares them (KIID): 16 bytes, whatever the spelling.
using ItemId = std::array<unsigned char, 16>;

struct ItemIdHash {
    std::size_t operator()(const ItemId& id) const {
        std::uint64_t h = 14695981039346656037u;  // FNV-1a
        for (unsigned char b : id) h = (h ^ b) * 1099511628211u;
        return static_cast<std::size_t>(h);
    }
};

}  // namespace

std::optional<ItemId> parse_item_id(std::string_view s) {
    static constexpr auto hex = [] {
        std::array<unsigned char, 256> table{};
        table.fill(0xff);
        for (unsigned char i = 0; i < 10; ++i) table['0' + i] = i;
        for (unsigned char i = 0; i < 6; ++i) table['a' + i] = table['A' + i] = static_cast<unsigned char>(10 + i);
        return table;
    }();
    const auto digit = [&](std::size_t i) { return hex[static_cast<unsigned char>(s[i])]; };
    ItemId id{};
    if (!s.empty() && s.size() <= 8) {
        // KiCad 5 timestamps occupy the low bytes, including odd digit counts.
        std::size_t pos = 32 - s.size();
        for (std::size_t i = 0; i < s.size(); ++i, ++pos) {
            const auto v = digit(i);
            if (v == 0xff) return std::nullopt;
            id[pos / 2] = static_cast<unsigned char>(id[pos / 2] * 16 + v);
        }
        return id;
    }
    if (s.size() > 32 && s.front() == '{' && s.back() == '}') s = s.substr(1, s.size() - 2);
    // Validate the four separators once, then decode whole bytes. Group
    // membership can require looking up every UUID on a board.
    static constexpr unsigned char dashed[] = {0, 2, 4, 6, 9, 11, 14, 16, 19, 21, 24, 26, 28, 30, 32, 34};
    if (s.size() == 36) {
        if (s[8] != '-' || s[13] != '-' || s[18] != '-' || s[23] != '-') return std::nullopt;
    } else if (s.size() != 32) return std::nullopt;
    for (std::size_t i = 0; i < id.size(); ++i) {
        const auto pos = s.size() == 36 ? dashed[i] : 2 * i;
        const auto hi = digit(pos), lo = digit(pos + 1);
        if ((hi | lo) > 15) return std::nullopt;
        id[i] = static_cast<unsigned char>((hi << 4) | lo);
    }
    return id;
}

namespace {

std::optional<ItemId> item_id(std::string_view s) { return parse_item_id(s); }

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
    std::string_view value, number, shape, layer, net, pin, pin_name;
    MaskSides mask{};
    std::uint16_t tech_layers = 0;
    bool quoted_net = false, has_angle = false;
    unsigned layer_flags = 0;
    Vec at{}, size{};
    double angle = 0, ratio = 0.25;  // PAD constructor, F.Cu

    explicit SimpleFields(std::string_view raw) : text(raw) {}

    void space() {
        std::size_t n = 0;
        while (n < text.size() && scan::is_space(text[n])) ++n;
        text.remove_prefix(n);
    }

    // Keep the literal length visible to the compiler for short fields.
    template <std::size_t N>
    bool take(const char (&s)[N]) {
        if (!text.empty() && text.front() != s[0]) space();
        if (!text.starts_with(std::string_view(s, N - 1))) return false;
        text.remove_prefix(N - 1);
        return true;
    }

    bool quoted(std::string_view& out) {
        if (!take("\"")) return false;
        const auto end = text.find('"');
        if (end == text.npos) return false;
        out = text.substr(0, end);
        if (out.find('\\') != out.npos) return false;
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
        if (!take("(at ") || !position(at)) return false;
        has_angle = !take(")");
        return !has_angle || (numeric(angle) && take(")"));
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
        if (take("(pinfunction ") && (!quoted(pin_name) || !take(")"))) return false;
        if (take("(pintype ") && (!quoted(pin) || !take(")"))) return false;
        return take("(uuid ") && quoted(value) && take(")") && take(")") && text.empty();
    }

    bool header(std::string_view key) {
        if (key == "at") return placement() && text.empty();
        return (key == "uuid" ? take("(uuid ") : take("(layer ")) && quoted(value) && take(")") && text.empty();
    }
    // Standard hidden non-copper, non-Edge.Cuts footprint (property "Name" "Value" ...).
    // Fast single-pass scan: requires pure ASCII with no escapes, a single standard silk/fab
    // layer, (hide yes), and balanced simple sublists so invalid/special forms stay on the full parser.
    // When reject_vars is true, also rejects any '$' or '{' so callers need not rescan for ${ / {dollar}.
    bool hidden_property(bool reject_vars = false) {
        const char* const d = text.data();
        const std::size_t n = text.size();
        if (n < 28 || std::memcmp(d, "(property ", 10) != 0) return false;
        std::size_t p = 10;
        auto skip_ws = [&] {
            while (p < n && static_cast<unsigned char>(d[p]) <= ' ' && scan::is_space(d[p])) ++p;
        };
#if defined(HD_SCAN_SSE2)
        const __m128i kQuote = _mm_set1_epi8('"');
        const __m128i kSlash = _mm_set1_epi8('\\');
        const __m128i kDollar = _mm_set1_epi8('$');
        const __m128i kBrace = _mm_set1_epi8('{');
        const __m128i kMaskFE = _mm_set1_epi8(static_cast<char>(0xfe));
        const __m128i kLParen = _mm_set1_epi8('(');
#endif
        auto skip_quoted = [&]() -> bool {
            skip_ws();
            if (p >= n || d[p] != '"') return false;
            ++p;
#if defined(HD_SCAN_SSE2)
            while (p + 16 <= n) {
                const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(d + p));
                __m128i bad = _mm_or_si128(_mm_cmpeq_epi8(v, kQuote), _mm_cmpeq_epi8(v, kSlash));
                if (reject_vars)
                    bad = _mm_or_si128(bad, _mm_or_si128(_mm_cmpeq_epi8(v, kDollar), _mm_cmpeq_epi8(v, kBrace)));
                const unsigned m = static_cast<unsigned>(_mm_movemask_epi8(_mm_or_si128(bad, v)));
                if (m) {
                    p += static_cast<std::size_t>(std::countr_zero(m));
                    if (d[p] == '"') {
                        ++p;
                        return p >= n || scan::is_space(d[p]) || d[p] == '(' || d[p] == ')';
                    }
                    return false;
                }
                p += 16;
            }
            return false;
#else
            while (p < n) {
                const unsigned char ch = static_cast<unsigned char>(d[p++]);
                if (ch == '"') return p >= n || scan::is_space(d[p]) || d[p] == '(' || d[p] == ')';
                if (ch >= 0x80 || ch == '\\' || (reject_vars && (ch == '$' || ch == '{'))) return false;
            }
            return false;
#endif
        };
        skip_ws();
        const auto name = p;
        if (!skip_quoted()) return false;
        // KiCad 6 and 7 store the sheet name in this property.
        const auto key = text.substr(name, p - name);
        if (key == "\"Sheetname\"" || key == "\"Sheet name\"" || !skip_quoted()) return false;
        std::size_t string_end = p;
        bool saw_layer = false, saw_hide = false, effects = false;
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
#if defined(HD_SCAN_SSE2)
            while (p + 16 <= n) {
                const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(d + p));
                const __m128i paren = _mm_cmpeq_epi8(_mm_and_si128(v, kMaskFE), kLParen);
                __m128i hit = _mm_or_si128(paren, _mm_or_si128(_mm_cmpeq_epi8(v, kQuote), _mm_cmpeq_epi8(v, kSlash)));
                if (reject_vars)
                    hit = _mm_or_si128(hit, _mm_or_si128(_mm_cmpeq_epi8(v, kDollar), _mm_cmpeq_epi8(v, kBrace)));
                const unsigned m = static_cast<unsigned>(_mm_movemask_epi8(_mm_or_si128(hit, v)));
                if (m) {
                    p += static_cast<std::size_t>(std::countr_zero(m));
                    break;
                }
                p += 16;
            }
#endif
            while (p < n && kPropCls[static_cast<unsigned char>(d[p])] == 0 &&
                   !(reject_vars && (d[p] == '$' || d[p] == '{')))
                ++p;
            if (p >= n) break;
            const std::uint8_t cls = kPropCls[static_cast<unsigned char>(d[p])];
            if (cls == 4 || cls == 0) return false;
            if (cls == 1) {
                const std::size_t rem = n - p;
                if (depth == 1) {
                    effects = rem > 8 && std::memcmp(d + p, "(effects", 8) == 0 &&
                              (scan::is_space(d[p + 8]) || d[p + 8] == '(');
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
                    if ((depth == 1 || (depth == 2 && effects)) && rem >= 10 && std::memcmp(d + p, "(hide yes)", 10) == 0) {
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
                if (!scan::starts_string(d, p, string_end)) return false;
                ++p;
                bool closed = false;
#if defined(HD_SCAN_SSE2)
                while (p + 16 <= n) {
                    const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(d + p));
                    __m128i bad = _mm_or_si128(_mm_cmpeq_epi8(v, kQuote), _mm_cmpeq_epi8(v, kSlash));
                    if (reject_vars)
                        bad = _mm_or_si128(bad, _mm_or_si128(_mm_cmpeq_epi8(v, kDollar), _mm_cmpeq_epi8(v, kBrace)));
                    const unsigned m = static_cast<unsigned>(_mm_movemask_epi8(_mm_or_si128(bad, v)));
                    if (m) {
                        p += static_cast<std::size_t>(std::countr_zero(m));
                        if (d[p] == '"') {
                            ++p;
                            closed = true;
                            break;
                        }
                        return false;
                    }
                    p += 16;
                }
#endif
                while (!closed && p < n) {
                    const std::uint8_t qc = kPropCls[static_cast<unsigned char>(d[p])];
                    if (qc == 3) {
                        ++p;
                        closed = true;
                        break;
                    }
                    if (qc == 4 || (reject_vars && (d[p] == '$' || d[p] == '{'))) return false;
                    ++p;
                }
                if (!closed || (p < n && !scan::is_space(d[p]) && d[p] != '(' && d[p] != ')')) return false;
                string_end = p;
            }
        }
        return false;
    }
};

// A solid footprint line on a technical layer. Match the complete
// list so that extra fields, escapes and errors use the full parser.
struct SimpleLine : SimpleFields {
    using SimpleFields::SimpleFields;
    Vec start, end;
    double width = 0;

    bool read() {
        std::string_view w;
        return take("(fp_line") && take("(start ") && position(start) && take(")") &&
               take("(end ") && position(end) && take(")") && take("(stroke") &&
               take("(width ") && word(w) && parse_coord(w, width) == CoordStatus::Ok && width > 0 &&
               take(")") && take("(type solid)") && take(")") && take("(layer ") && quoted(layer) && take(")") &&
               (layer == "F.Fab" || layer == "B.Fab" || layer == "F.SilkS" || layer == "B.SilkS" ||
                layer == "F.CrtYd" || layer == "B.CrtYd" || layer == "Cmts.User" || layer == "Dwgs.User") &&
               take("(uuid ") && quoted(value) && valid_utf8(value) && take(")") && take(")") && text.empty();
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

// These tests only select lists to parse. A quoted keyword never gives a note.
bool may_have_kicad11_fields(std::string_view raw) {
    for (const auto key : {"custom_property", "thieving", "non_component", "ellipse", "start_shape",
                           "end_shape", "scale", "transform", "primitives"})
        if (raw.find(key) != raw.npos) return true;
    return false;
}

bool thieving_zone(const SNode& n) {
    for (const auto& fill : n.items) {
        if (!fill.is_list || fill.head() != "fill") continue;
        for (const auto& f : fill.items) {
            if (!f.is_list) continue;
            if (f.head() == "thieving" || (f.head() == "mode" && f.size() > 1 && f.items[1].atom == "thieving"))
                return true;
        }
    }
    return false;
}

int keep_nested_kw(std::string_view parent, std::string_view kw, Reads what);
bool keep_nested(std::string_view parent, std::string_view kw, std::string_view raw, Reads what, bool may_have_properties,
                 std::atomic<bool>* user_line);

class Loader {
public:
    Loader(Board& b, std::string_view text, StageTimes* times, bool may_have_properties)
        : b_(b), text_(text), times_(times), may_have_properties_(may_have_properties) {}

    std::vector<PolygonJob> load(const SNode& root, unsigned threads) {
        if (root.head() != "kicad_pcb") throw ParseError("not a KiCad board (expected 'kicad_pcb')", root.line);
        if (const SNode* v = root.find("version")) {
            b_.version = v->atom_at(1);
            double n = 0;
            if (parse_number(b_.version, n)) version_ = static_cast<long>(std::clamp(n, 0.0, 1e9));
        }
        read_layers(root);
        find_legacy_rules(root);
        if (const auto* block = root.find("title_block")) {
            for (const auto& row : block->items) {
                if (!row.is_list || row.size() < 2) continue;
                const auto& name = row.head();
                if (name == "comment" && row.size() >= 3)
                    b_.title_block.emplace_back("COMMENT" + row.atom_at(1), row.atom_at(2));
                else if (name == "title" || name == "date" || name == "rev" || name == "company")
                    b_.title_block.emplace_back(name == "title" ? "TITLE" : name == "date" ? "ISSUE_DATE" :
                                                name == "rev" ? "REVISION" : "COMPANY", row.atom_at(1));
            }
        }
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
                b_.declared_nets.push_back(version_ < 20210606 ? new_overbar_notation(n.atom_at(2)) : n.atom_at(2));
                b_.net_id(b_.declared_nets.back());  // the nets in the table's order, as KiCad numbers them
            }
        }
        b_.tracks.reserve(tracks);
        b_.vias.reserve(vias);
        if (threads > 1) prepare_fills(root, threads);
        for (const auto& c : root.items) {
            if (!c.is_list) continue;
            const std::string_view h = c.head();
            if (!board_item_kind(h)) {
                unknown_kind(c, "");
                continue;
            }
            if (c.skipped) {
                if (h == "segment" && (b_.read & reads::kTracks)) read_segment(c);
                else {
                    if (drawings_ && (h == "image" || h == "point")) add_raw_uuid(text_.substr(c.raw_begin, c.raw_end - c.raw_begin));
                    inspect_skipped(c);
                }
                continue;
            }
            inspect_item(c, h, false);
            if (h == "segment") read_segment(c);
            else if (h == "arc") read_arc(c);
            else if (h == "via") read_via(c);
            else if (h == "gr_line" || h == "gr_arc" || h == "gr_circle" || h == "gr_rect" || h == "gr_poly" || h == "gr_curve") read_graphic(c);
            else if (h == "net_chains") {
                for (const auto& chain : c.items)
                    if (chain.is_list) unchecked("net chains not checked yet", chain.line);
            } else if (h == "drill_chart" || h == "stackup_table") {
                unread_physical(c);
                if (on_copper(c) || !c.find("layer")) {
                    skip_slivers_of(c, true);
                    unread(h == "drill_chart" ? "drill charts" : "stackup tables", c.line, reads::kText);
                } else if (const auto layer = unsupported_table_layer(c); !layer.empty()) {
                    unchecked(c.head() + " on " + layer + " not checked yet", c.line);
                } else {
                    if (const auto surface = unsupported_table_layer(c, true); !surface.empty()) unread_surface(c, surface);
                    if (b_.read & reads::kText) read_table(c, true);
                }
            } else if (h == "gr_text" || h == "gr_text_box") {
                unread_physical(c);
                read_text_layer(c);
                if (b_.read & reads::kText) read_text(c, -1, Placement{});
            } else if (unchecked_kind(h)) {
                read_text_layer(c);
                if (b_.read & reads::kText) read_unchecked(c, "");
                if (b_.read & reads::kText) {
                    if (h == "dimension") {
                        read_dimension(c, -1, Placement{});
                    } else if (h == "barcode" && drawings_) {
                        Drawing g;
                        g.kind = h;
                        g.uuid = uuid_of(c);
                        g.line = c.line;
                        g.layer = drawing_layer(c, "Dwgs.User");
                        g.barcode_text = item_text_and_field(c).first;
                        if (const auto* at = c.find("at")) g.geom.pts.push_back(point(*at));
                        b_.drawings.push_back(std::move(g));
                    } else if (h == "table") {
                        read_table(c, false);
                    }
                }
            } else if (h == "footprint" || h == "module") read_footprint(c);
            else if (h == "zone") read_zone(c, -1, Placement{});
            else if (h == "group" || h == "generated") read_group(c, -1);
            else if (h == "property") {
                if (c.size() != 3) throw ParseError("board property needs a name and a value", c.line);
                // KiCad inserts each pair into a map. The first value wins.
                b_.cached_properties.try_emplace(c.atom_at(1), c.atom_at(2));
            }
        }
        resolve_groups();
        std::size_t unfilled = 0;
        for (const auto& z : b_.zones)
            if (!z.rule_area && !z.filled && z.layers) ++unfilled;
        if (unfilled)
            b_.notes.push_back(std::to_string(unfilled) + " zones not filled: not checked (fill them in KiCad, then check again)");
        // KiCad's order: every footprint's graphics, then the board's.
        b_.outline.insert(b_.outline.end(), std::make_move_iterator(board_outline_.begin()), std::make_move_iterator(board_outline_.end()));
        if ((b_.read & reads::kOutline) && b_.outline.empty()) read_drawing_bounds(root);
        notes_.flush(b_.notes);
        return std::move(polygons_);
    }

private:
    Board& b_;
    std::string_view text_;
    StageTimes* times_ = nullptr;  // fills are timed on their own
    const bool may_have_properties_;
    Notes notes_;
    std::map<std::string, std::size_t> net_table_;
    std::set<std::string> layer_names_;  // every layer the board has, copper or not
    Stackup stackup_;                    // for the depth of counterbores and countersinks
    bool drawings_ = (b_.read & reads::kDrawings) != 0;
    int next_edge_item_ = 0;
    std::vector<int> place_;       // each copper layer's place in the stack (copper_order_key)
    std::map<int, int> at_place_;  // the inverse
    std::vector<std::pair<std::size_t, std::size_t>> edge_surface_links_;
    long version_ = 0;
    std::vector<OutlineGraphic> board_outline_;

    void add_other_uuid(std::string_view s) {
        if (!drawings_) return;
        if (auto id = item_id(s); id && *id != ItemId{}) b_.other_uuids.push_back(*id);
    }

    // Read the UUID from a skipped graphic item without building an S-expression tree.
    void add_raw_uuid(std::string_view raw) {
        for (std::string_view tag : {"(uuid", "(tstamp"}) {
            for (std::size_t pos = raw.find(tag); pos != std::string_view::npos; pos = raw.find(tag, pos + tag.size())) {
                std::size_t i = pos + tag.size();
                if (i >= raw.size() || !std::isspace(static_cast<unsigned char>(raw[i]))) continue;
                while (i < raw.size() && std::isspace(static_cast<unsigned char>(raw[i]))) ++i;
                const bool quoted = i < raw.size() && raw[i] == '"';
                if (quoted) ++i;
                std::size_t end = i;
                while (end < raw.size() &&
                       (quoted ? raw[end] != '"' : (raw[end] != ')' && !std::isspace(static_cast<unsigned char>(raw[end])))))
                    ++end;
                add_other_uuid(raw.substr(i, end - i));
                return;
            }
        }
    }

    // A group as the file gives it. Its members can come after it.
    struct GroupInfo {
        Group group;
        std::optional<ItemId> id;
        std::vector<ItemId> members;
        bool generated = false;
    };
    std::vector<GroupInfo> group_infos_;

    // The generator's templates are not board items. Its members are stored separately.
    void read_group(const SNode& n, int footprint) {
        GroupInfo g;
        g.group.footprint = footprint;
        g.group.locked = locked(n);
        g.generated = n.head() == "generated";
        if (g.generated) {
            auto value = [&](const char* key) -> std::string {
                const auto* f = n.find(key);
                return f && f->size() > 1 ? f->items[1].atom : "";
            };
            // parseGENERATOR replaces genType on each type field, but inserts
            // guarded_net_name into a map that keeps its first value.
            std::string type;
            for (const auto& field : n.items)
                if (field.head() == "type") type = field.atom_at(1);
            g.group.tuning = type == "tuning_pattern";
            if (g.group.tuning) {
                g.group.name = "Tuning Pattern";
            } else if (type.empty()) {
                unchecked("generated item without a type not checked yet", n.line);
            } else {
                g.group.name = value("name");
                if (type == "via_stitch") {
                    if (g.group.name.empty()) g.group.name = "Via Stitch";
                    unchecked(value("guarded_net_name").empty() ? "via stitching not checked yet" : "guard zones not checked yet", n.line);
                } else if (type == "via_stack") {
                    if (g.group.name.empty()) g.group.name = "Via Stack";
                    unchecked("microvia stacks not checked yet", n.line);
                } else {
                    if (g.group.name.empty()) g.group.name = type;
                    unchecked("generated item type '" + type + "' not checked yet", n.line);
                }
            }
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
        if (g.id && *g.id != ItemId{}) b_.other_uuids.push_back(*g.id);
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
        // Most drawing UUIDs are not group members. Test the first two
        // bytes before decoding the rest and looking up the complete id.
        std::bitset<65536> prefixes;
        for (const GroupInfo& g : group_infos_)
            for (const ItemId& m : g.members) {
                prefixes.set(256u * m[0] + m[1]);
                targets.emplace(m, Target{});
            }
        auto offer = [&](const std::string& uuid, int* group, int footprint, int line, int edge = -1) {
            if (uuid.size() == 36 && uuid.front() != '{') {
                unsigned prefix = 0;
                const auto end = uuid.data() + 4;
                if (std::from_chars(uuid.data(), end, prefix, 16).ptr == end && !prefixes[prefix]) return;
            }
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
        for (CopperGraphic& g : b_.physical_graphics)
            if (technical_name(g.layer) != "Edge.Cuts") offer(g.uuid, &g.group, g.footprint, g.line);
        for (Drawing& g : b_.drawings) offer(g.uuid, &g.group, g.footprint, g.line);
        for (CopperGraphic& g : b_.mask_graphics) offer(g.uuid, &g.group, g.footprint, g.line);
        for (CopperGraphic& g : b_.other_graphics) offer(g.uuid, &g.group, g.footprint, g.line);
        for (std::size_t i = 0; i < b_.edges.size(); ++i) {
            EdgeSeg& e = b_.edges[i];
            offer(e.uuid, &e.group, e.footprint, e.line, static_cast<int>(i));
        }

        for (Text& t : b_.extra_texts) offer(t.uuid, &t.group, t.footprint, t.line);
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
        // Copy resolved group membership to physical_graphics and drawings mirrors of the same item.
        for (auto& g : b_.physical_graphics) {
            if (auto id = item_id(g.uuid)) {
                const auto it = targets.find(*id);
                if (it != targets.end() && it->second.group && it->second.line == g.line)
                    g.group = *it->second.group;
            }
        }
        for (Drawing& g : b_.drawings) {
            if (auto id = item_id(g.uuid)) {
                const auto it = targets.find(*id);
                if (it != targets.end() && it->second.group && it->second.line == g.line)
                    g.group = *it->second.group;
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

    static std::optional<std::string> aligned_dimension_label(const SNode& dim, const SNode& pts) {
        // PCB_DIM_ALIGNED measures between the two points, even when the saved
        // label has fewer decimal places. The report uses the displayed label.
        const auto* type = dim.find("type");
        const auto* format = dim.find("format");
        if (!type || type->atom_at(1) != "aligned" || !format || !format->find("units") ||
            (format->find("units")->atom_at(1) != "2" && format->find("units")->atom_at(1) != "3") ||
            format->find("override_value")) return std::nullopt;
        const auto ends = pts.find_all("xy");
        const auto* digits = format->find("precision");
        const auto places = digits ? digits->number_at(1) : 4;
        if (ends.size() != 2 || !(places >= 0 && places <= 5)) return std::nullopt;
        std::ostringstream label;
        label.precision(static_cast<int>(places));
        label << std::fixed << std::round(length(point(*ends[1]) - point(*ends[0]))) / 1e6;
        auto value = label.str();
        if (flag(format->find("suppress_zeroes")) && label.precision() > 0) {
            while (value.back() == '0') value.pop_back();
            if (value.back() == '.') value.pop_back();
        }
        const auto* suffix = format->find("units_format");
        if (!suffix || suffix->atom_at(1) == "1") value += " mm";
        else if (suffix->atom_at(1) == "2") value += " (mm)";
        if (const auto* prefix = format->find("prefix")) value = prefix->atom_at(1) + value;
        if (const auto* end = format->find("suffix")) value += end->atom_at(1);
        return value;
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
                if (auto label = aligned_dimension_label(n, *pts)) return {std::move(*label), {}};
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
            SNode parsed = parse_sexpr_at(raw, n.line);
            if (may_have_properties_) inspect_properties(parsed);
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

    void add_track(const SNode& n, Track& t, std::string_view what) {
        t.width = size_of(req(n, "width"));
        t.locked = locked(n);
        t.mask = has_mask(n);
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
        if (b_.physical_geometry && mask_open(n, t.layer)) t.mask_width = std::max(0.0, t.width + 2 * t.mask_margin);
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

    bool mask_open(const SNode& n, int layer) const {
        const auto* layers = n.find("layers");
        if (!layers || (layer != 0 && layer != static_cast<int>(b_.copper_layers.size()) - 1)) return false;
        return (technical_mask(*layers) & (layer == 0 ? 1u : 2u)) != 0;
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

    int drawing_layer(std::string_view name) {
        const int l = b_.layer_index(name);
        return l < 0 ? kTechLayer + b_.tech_index(name) : l;
    }

    int drawing_layer(const SNode& n, std::string_view fallback) {
        const auto* layer = n.find("layer");
        if (layer && layer->size() > 1 && !layer->items[1].is_list) return drawing_layer(layer->items[1].atom);
        return drawing_layer(fallback);
    }

    int other_layer(std::string_view name) { return kTechLayer + b_.tech_index(name); }

    static bool is_fp_shape(std::string_view h) {
        return h == "fp_line" || h == "fp_arc" || h == "fp_circle" || h == "fp_rect" || h == "fp_poly" || h == "fp_curve";
    }

    void add_other_graphic(const SNode& n, std::string_view layer, int fp, const Placement& place, std::optional<double> local) {
        // Assertions need the layer name even when a local margin overrides the mask rule.
        const int id = (b_.read & reads::kMaskRuleGraphics) ? other_layer(layer) : -1;
        if (local) {
            b_.local_shape_mask_margin = std::max(b_.local_shape_mask_margin, *local);
            return;
        }
        if (id < 0) return;
        CopperGraphic g;
        g.layer = id;
        g.footprint = fp;
        g.line = n.line;
        g.uuid = uuid_of(n);
        g.kind = n.head();
        g.geom = graphic_shape(n, fp, place, false);
        b_.other_graphics.push_back(std::move(g));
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
    OutlineGraphic outline_graphic(const SNode& n) const {
        using K = OutlineGraphic::Kind;
        OutlineGraphic g;
        g.kind_name = n.head();
        g.uuid = uuid_of(n);
        g.line = n.line;
        const std::string h = n.head().substr(3);  // gr_ or fp_
        g.width = stroke_width(n);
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
                    if (!std::isfinite(a)) throw ParseError("arc angle out of range", n.line);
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

    // Only a missing outline needs the extents of silkscreen, fabrication and
    // other drawings. Some footprint graphics normally skip parsing altogether.
    void read_drawing_bounds(const SNode& root) {
        auto graphic = [](std::string_view h) {
            if (!h.starts_with("gr_") && !h.starts_with("fp_")) return false;
            const auto shape = h.substr(3);
            return shape == "line" || shape == "rect" || shape == "circle" || shape == "arc" || shape == "poly" || shape == "curve";
        };
        auto grow = [&](const BBox& box) {
            auto& bounds = b_.drawing_bounds;
            if (!bounds) bounds = box;
            else bounds = BBox{std::min(bounds->minx, box.minx), std::min(bounds->miny, box.miny),
                               std::max(bounds->maxx, box.maxx), std::max(bounds->maxy, box.maxy)};
        };
        auto add = [&](const SNode& n, int fp, const Placement& place) {
            if (b_.layer_index(graphic_layer(n)) >= 0) return;  // already in graphics
            const auto drawing = build_graphic_copper(graphic_shape(n, fp, place, false));
            if (!drawing.parts.empty()) grow(drawing.box);
        };
        for (const auto& n : root.items)
            if (n.is_list && !n.skipped && graphic(n.head())) add(n, -1, {});
        if (b_.footprints.empty()) return;
        // The fast parser omits even the placeholder for a skipped footprint
        // drawing. Revisit the drawings and check for an explicit Value field.
        ParseFilter filter;
        filter.top = [](std::string_view h) { return h == "footprint" || h == "module"; };
        filter.parents[0] = "footprint";
        filter.parents[1] = "module";
        filter.nested = [&](std::string_view, std::string_view h, std::string_view) {
            return graphic(h) || h == "property" || h == "fp_text";
        };
        const auto drawings = parse_sexpr(text_, filter);
        int index = 0;
        for (const auto& n : drawings.items) {
            if (!n.is_list || n.skipped || (n.head() != "footprint" && n.head() != "module")) continue;
            const auto& fp = b_.footprints.at(static_cast<std::size_t>(index));
            bool has_value = false;
            for (const auto& c : n.items) {
                if (!c.is_list || c.skipped) continue;
                if (graphic(c.head())) add(c, index, {fp.at, fp.angle});
                else if (c.size() > 1 && !c.items[1].is_list &&
                         ((c.head() == "property" && c.items[1].atom == "Value") ||
                          (c.head() == "fp_text" && c.items[1].atom == "value"))) has_value = true;
            }
            // KiCad creates a visible empty Value at the footprint origin.
            // Its default 1.27 mm font has a 158750 nm pen. The empty box
            // is three pen widths wide and 17% taller, rounded to whole nm.
            if (!has_value) {
                for (double x : {-238125., 238125.})
                    for (double y : {-278606., 278607.}) {
                        const Vec p = fp.at + kicad_rotate({x, y}, fp.angle);
                        grow({p.x, p.y, p.x, p.y});
                    }
            }
            ++index;
        }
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
            if (b_.read & reads::kCopperGraphics) add_graphic(n, l, -1, Placement{});
        } else {
            // A layer mask can select a disabled copper layer (e.g. *In.Cu on a two-layer
            // board). KiCad keeps each graphic as a separate node with no common layer.
            int key;
            if (copper_order_key(layer, key)) {
                if (b_.read & reads::kCopperGraphics) add_graphic(n, -1, -1, Placement{});
                const int disabled = b_.layer_index(layer);
                if (b_.disabled(disabled)) add_disabled(n, disabled, place_of(n), uuid_of(n), n.head());
            } else {
                if (layer == "Margin" && (b_.read & reads::kOutline)) add_margin(n, Placement{});
                if (b_.physical_geometry && technical_layer(layer) >= 0) add_graphic(n, technical_layer(layer), -1, Placement{});
                if (surface_layer(layer)) add_graphic(n, other_layer(layer), -1, Placement{}, true);
                else add_other_graphic(n, layer, -1, Placement{}, local);
                if (drawings_) add_graphic(n, drawing_layer(layer), -1, Placement{});
            }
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
    static GraphicOutline outline_points(const SNode& pts) {
        GraphicOutline out;
        for (const auto& p : pts.items) {
            if (!p.is_list) continue;
            if (p.head() == "xy") append_outline_point(out.points, point(p));
            else if (p.head() == "arc") out.arc(point(req(p, "start")), point(req(p, "mid")), point(req(p, "end")));
        }
        return out;
    }

    // Before KiCad 6: centre, start and angle (EDA_SHAPE::SetArcAngleAndEnd).
    static DrawnArc legacy_arc(const SNode& n, const Placement& place) {
        const Vec c = point(req(n, "start")), from = point(req(n, "end")) - c;
        const double a = req(n, "angle").number_at(1);
        if (!std::isfinite(a)) throw ParseError("arc angle out of range", n.line);
        // SetArcAngleAndEnd uses the angle only to find the end.
        // rotate_board reduces the turn with std::fmod. A negative angle exchanges the ends.
        DrawnArc arc{place(c), place(from + c), place(rotate_board(from, -a) + c)};
        if (a < 0) std::swap(arc.start, arc.end);
        return arc;
    }

    static bool surface_layer(std::string_view layer) {
        return surface_layer_bit(layer) != 0 && layer != "Edge.Cuts";
    }

    // Keep the original shape for rule properties, even when the edge check splits it.
    GraphicGeom graphic_shape(const SNode& n, int footprint, const Placement& place, bool edge) {
        GraphicGeom s;
        const std::string h = n.head().substr(3);
        if (h == "line") {
            s.shape = GraphicShape::Line;
            s.pts = {point(req(n, "start")), point(req(n, "end"))};
        } else if (h == "arc") {
            s.shape = GraphicShape::Arc;
            if (n.find("angle") && !n.find("mid")) {
                const DrawnArc arc = legacy_arc(n, place);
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
            auto outline = outline_points(req(n, "pts"));
            s.pts = std::move(outline.points);
            s.outline_arcs = std::move(outline.arcs);
            s.outline_overflow = outline.overflow;
        } else {  // curve
            s.shape = GraphicShape::Curve;
            for (const auto& p : req(n, "pts").items)
                if (p.is_list && p.head() == "xy") s.pts.push_back(point(p));
            if (s.pts.size() != 4) throw ParseError("'" + n.head() + "' needs four points", n.line);
        }
        s.width = stroke_width(n);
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

    void read_simple_line(const SNode& n, Footprint& fp, int index, const Placement& place) {
        SimpleLine line(text_.substr(n.raw_begin, n.raw_end - n.raw_begin));
        if (!line.read()) throw ParseError("invalid footprint line", n.line);
        const bool surface = surface_layer(line.layer);
        auto& g = (surface ? b_.surface : b_.other_graphics).emplace_back();
        g.layer = other_layer(line.layer);
        g.kind = n.head();
        g.footprint = index;
        g.line = n.line;
        g.uuid = line.value;
        g.geom.pts = {line.start, line.end};
        g.geom.width = line.width;
        place_graphic(g.geom, place.at, place.angle);
        if (surface) {
            g.copper = build_graphic_copper(g.geom);
            g.mask_margin = std::max(b_.mask_margin, -half_of(line.width));
        }
        if (line.layer.ends_with(".CrtYd")) {
            auto& c = fp.courtyard[line.layer == "B.CrtYd" ? 1 : 0].emplace_back();
            c.kind = g.kind;
            c.line = g.line;
            c.uuid = g.uuid;
            c.width = line.width;
            c.a = place(line.start);
            c.b = place(line.end);
        }
    }

    enum class GraphicStatus { Added, Empty, Unread };

    // PCB_IO_KICAD_SEXPR_PARSER::parsePCB_SHAPE.
    GraphicStatus add_graphic(const SNode& n, int layer, int footprint, const Placement& place, bool surface = false) {
        const bool copper = layer < static_cast<int>(b_.copper_layers.size());
        const std::string_view name = surface ? b_.tech_layers[static_cast<std::size_t>(layer - kTechLayer)].first
                                                 : std::string_view{};
        const bool mask_only = name.ends_with(".Mask");
        auto unsupported = [&](std::string_view reason) {
            if (copper) {
                if (footprint < 0) b_.unread_connections = true;
                skip_slivers(layer);
                unread(reason, n.line, reads::kCopperGraphics);
            } else if (mask_only || name.ends_with(".SilkS")) {
                ++b_.items_not_checked;
                notes_.add(std::string(reason) + " on " + std::string(name) + " not checked", n.line);
            } else {
                b_.unsupported_silk_targets |= surface_layer_bit(name);
            }
        };
        if (const auto* fill = n.find("fill"); fill && (fill->size() < 2 || fill->items[1].is_list)) {
            unsupported("graphic with an unsupported fill");
            return GraphicStatus::Unread;
        }
        CopperGraphic g;
        g.kind = n.head();
        g.geom = graphic_shape(n, footprint, place, false);
        g.layer = layer;
        g.mask_open = b_.physical_geometry && mask_open(n, layer);
        g.footprint = footprint;
        g.uuid = uuid_of(n);
        g.line = n.line;
        if (layer >= kTechnicalBase) {
            g.copper = build_graphic_copper(g.geom);
            b_.physical_graphics.push_back(std::move(g));
            return GraphicStatus::Added;
        }
        if (!copper && !surface) {
            b_.drawings.push_back(std::move(g));
            return GraphicStatus::Added;
        }
        if (footprint < 0) {
            g.net = net_of(n);
            g.has_net = n.find("net") != nullptr;
        }
        g.copper = build_graphic_copper(g.geom);
        if (g.copper.parts.empty()) {
            // EDA_SHAPE::rotate converts a non-cardinally rotated rectangle via ROUNDRECT::TransformToPolygon,
            // which returns an empty polygon when width or height is 0 (no copper geometry in KiCad).
            if ((g.kind == "fp_rect" || g.kind == "gr_rect") && g.geom.shape == GraphicShape::Poly && g.geom.pts.empty())
                return GraphicStatus::Empty;
            if (surface) {
                unsupported("graphic without geometry");
                return GraphicStatus::Unread;
            }
            if (footprint < 0) b_.unread_connections = true;
            skip_slivers(layer);
            unread("graphic without copper geometry", n.line, reads::kCopperGraphics);
            return GraphicStatus::Unread;
        }
        if (layer < 0) g.disabled_layer = graphic_layer(n);
        const auto& copper_name = copper && layer >= 0 ? b_.copper_layers[static_cast<std::size_t>(layer)] : g.disabled_layer;
        if (drawings_ && (copper_name == "F.Cu" || copper_name == "B.Cu"))
            for (const auto* list : n.find_all("layers"))
                for (const auto& token : list->items)
                    if (token.atom == "F.Mask" || token.atom == "B.Mask" || token.atom == "*.Mask")
                        g.mask_layer = drawing_layer(copper_name == "F.Cu" ? "F.Mask" : "B.Mask");
        const auto m_sides = mask_layers(n.find("layers"));
        g.mask = mask_only || m_sides[0] || m_sides[1];
        g.local_mask_margin = mask_margin(n);
        g.mask_margin = g.local_mask_margin.value_or(b_.mask_margin);
        if (!g.geom.filled) g.mask_margin = std::max(g.mask_margin, -half_of(g.geom.width));
        auto& drawings = copper ? b_.graphics : mask_only ? b_.mask_graphics : b_.surface;
        drawings.push_back(std::move(g));

        return GraphicStatus::Added;
    }

    void unchecked(const std::string& message, int line) {
        ++b_.items_not_checked;
        notes_.add(message, line);
    }

    static bool line_ending(const SNode& n) {
        for (const auto& field : n.items) {
            const std::string_view key = field.head();
            if ((key == "start_shape" || key == "end_shape") && (field.size() < 2 || field.items[1].atom != "none"))
                return true;
        }
        return false;
    }

    void inspect_properties(const SNode& n) {
        for (const auto& field : n.items) {
            if (!field.is_list) continue;
            const std::string_view key = field.head();
            if (key == "custom_property") unchecked("custom properties not checked yet", field.line);
            // Nested objects with their own properties. A template via is not a board via.
            if (key == "cells" || key == "table_cell" || key == "gr_text" ||
                key == "templates" || key == "template" || key == "via")
                inspect_properties(field);
        }
    }

    void inspect_primitives(const SNode& n) {
        for (const auto& field : n.items) {
            if (!field.is_list) continue;
            const std::string_view key = field.head();
            if (key == "padstack" || key == "layer") {
                inspect_primitives(field);
            } else if (key == "primitives") {
                for (const auto& shape : field.items) {
                    if (!shape.is_list) continue;
                    if (may_have_properties_) inspect_properties(shape);
                    const auto& h = shape.head();
                    if (h != "gr_line" && h != "gr_arc" && h != "gr_circle" && h != "gr_rect" &&
                        h != "gr_poly" && h != "gr_curve" && h != "gr_bbox" && h != "gr_vector") {
                        unchecked("custom pad primitive '" + h + "' skipped", shape.line);
                    } else if (line_ending(shape)) {
                        unchecked("custom pad primitive line endings not checked yet", shape.line);
                    } else continue;
                    b_.incomplete_geometry = true;
                }
            }
        }
    }

    // A filtered read must give the same warnings even when the selected checks
    // do not need this item's geometry. Parse only candidates from skipped lists,
    // staying monotonic with a full read so skipped non-copper items and skipped
    // children inside footprints/zones are never parsed more strictly than full reads.
    void inspect_skipped(const SNode& c) {
        const auto raw = text_.substr(c.raw_begin, c.raw_end - c.raw_begin);
        const FileItemKind* kind = board_item_kind(c.head());
        const bool kept_in_full = kind && kind->status != KindStatus::NotCopper && c.head() != "segment";
        if (!kept_in_full || (b_.read & reads::kAll) == reads::kAll) {
            if (!may_have_properties_ || raw.find("custom_property") == raw.npos) return;
        } else if (!may_have_kicad11_fields(raw)) {
            return;
        }
        const std::string_view head = c.head();
        SNode parsed;
        if (head == "footprint" || head == "zone") {
            const Reads full_what = b_.read | reads::kAll;
            ParseFilter filter;
            filter.parents[0] = "footprint";
            filter.parents[1] = "zone";
            filter.nested_kw = [full_what](std::string_view parent, std::string_view kw) {
                if (parent == "footprint" && kw == "at") return 1;
                return keep_nested_kw(parent, kw, full_what);
            };
            filter.nested = [full_what, may = may_have_properties_](std::string_view parent, std::string_view kw,
                                                                    std::string_view child_raw) {
                if (parent == "footprint" && kw == "at") return true;
                return keep_nested(parent, kw, child_raw, full_what, may, nullptr);
            };
            parsed = parse_sexpr_at(raw, filter, c.line);
        } else {
            parsed = parse_sexpr_at(raw, c.line);
        }
        if (parsed.head() == "footprint" || parsed.head() == "module") {
            Footprint fp;
            if (!read_transform(parsed, fp)) {
                ++b_.scaled_footprints;
                b_.incomplete_geometry = true;
                unchecked("scaled footprint not read (its pads and graphics are not checked)", parsed.line);
            }
            for (const auto& child : parsed.items) {
                if (!child.is_list || child.skipped || child.head() == "scale") continue;
                if (footprint_item_kind(child.head())) inspect_item(child, child.head(), true);
                else unknown_kind(child, " in a footprint");
            }
        } else {
            inspect_item(parsed, parsed.head(), false);
        }
    }

    // KiCad 11 fields of existing kinds. Do not count an ellipse as a
    // supported graphic or put its missing outline into the geometry.
    void inspect_item(const SNode& n, std::string_view h, bool footprint) {
        if (h == "footprint" || h == "module") return;  // inspected one child at a time
        if (h == "custom_property") unchecked("custom properties not checked yet", n.line);
        if (may_have_properties_) inspect_properties(n);
        if (h == "zone" && thieving_zone(n)) unchecked("copper thieving zones not checked yet", n.line);
        if (h == "pad") {
            if (n.size() > 2 && n.items[2].atom == "non_component")
                unchecked("non-component pad read as an SMD pad", n.line);
            inspect_primitives(n);
        }
        if (!h.starts_with("gr_") && !h.starts_with("fp_")) return;
        const bool ellipse = h == "gr_ellipse" || h == "fp_ellipse" || h == "gr_ellipse_arc" || h == "fp_ellipse_arc";
        if (!ellipse && !line_ending(n)) return;
        const auto layer = graphic_layer(n);
        unread_physical(n);
        if (b_.disabled(b_.layer_index(layer))) {
            unchecked(n.head() + " on a disabled copper layer not checked yet", n.line);
        } else if (const int copper = b_.copper_index(layer); copper >= 0) {
            skip_slivers(copper);
            if (ellipse)
                unread(std::string(footprint ? "footprint " : "") + (h.ends_with("_arc") ? "elliptical arcs" : "ellipses"), n.line, reads::kCopperGraphics);
            else
                unread("graphic line endings", n.line, reads::kCopperGraphics);
            if (!footprint) b_.unread_connections = true;
        } else if (layer == "Edge.Cuts" || layer == "Margin") {
            b_.incomplete_geometry = true;
            unchecked(ellipse ? "outline graphic '" + n.head() + "' skipped" : "outline graphic line endings not checked yet", n.line);
        } else if (footprint && (layer == "F.CrtYd" || layer == "B.CrtYd")) {
            b_.incomplete_geometry = true;
            unchecked(ellipse ? "footprint graphic '" + n.head() + "' skipped" : "courtyard graphic line endings not checked yet", n.line);
        } else if (layer.ends_with(".SilkS") || layer.ends_with(".Mask")) {
            unread_surface(n, layer);
        } else if (drawings_) {
            unchecked(ellipse ? "drawing '" + n.head() + "' skipped" : "drawing line endings not checked yet", n.line);
        }
    }

    // Copper that no check reads: it is counted and noted, and the board is not proven clean.
    void unread(std::string_view what, int line, Reads kind) {
        b_.copper_graphics_not_checked += kind == reads::kCopperGraphics;
        ++b_.unread_copper;
        ++b_.items_not_checked;
        notes_.add(std::string(what) + " on copper layers not checked yet", line);
    }

    // Does a (layer "F.Cu") or (layers "F.Cu" "F.Mask") node name a copper layer? KiCad writes
    // the second form for copper with a solder mask opening.
    static bool layer_field(const SNode& n) {
        const auto& key = n.head();
        return key == "layer" || key == "layers";
    }

    bool layer_names_copper(const SNode& n) const {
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
            if (!c.is_list || !layer_field(c)) continue;
            if (layer_names_copper(c)) return true;
            named = true;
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
            if (c.is_list && ((layer_field(c) && layer_names_copper(c)) || on_copper(c))) return true;
        }
        return false;
    }

    std::uint64_t technical_mask(const SNode& n, bool for_report = false) const {
        if (!b_.physical_geometry && !for_report) return 0;
        std::uint64_t mask = 0;
        for (std::size_t j = 1; j < n.size(); ++j) {
            const std::string& name = n.items[j].atom;
            if (name.ends_with(".Cu")) continue;
            for (int l = kTechnicalBase; !technical_name(l).empty(); ++l)
                if (name == technical_name(l) || (n.head() == "layers" && name.starts_with("*.") &&
                                                  kicad_matches(name, technical_name(l))))
                    mask |= std::uint64_t{1} << (l - kTechnicalBase);
        }
        return mask;
    }

    void unread_physical(const SNode& n) {
        if (const auto* layer = n.find("layer")) b_.unread_technical |= technical_mask(*layer);
    }

    void unread_surface(const SNode& n, std::string_view layer) {
        unchecked(n.head() + " on " + std::string(layer) + (layer.ends_with(".Mask")
                      ? ": silkscreen clearance and solder mask bridges not fully checked"
                      : ": silkscreen clearance not fully checked"), n.line);
    }

    // Check the cells even when the table names a documentation layer.
    // A missing surface check does not prevent checking the cell text.
    std::string unsupported_table_layer(const SNode& n, bool surface = false) const {
        for (const auto& field : n.items) {
            if (!field.is_list) continue;
            if (field.head() == "layer" || field.head() == "layers") {
                for (std::size_t i = 1; i < field.size(); ++i) {
                    const auto& name = field.items[i].atom;
                    if (surface ? name.ends_with(".SilkS") || name.ends_with(".Mask")
                                : name == "Edge.Cuts" || b_.disabled(b_.layer_index(name))) return name;
                }
            } else if (auto layer = unsupported_table_layer(field, surface); !layer.empty()) return layer;
        }
        return {};
    }

    // An item of an unchecked_kind. `hide` does not matter: in a barcode it hides only the text
    // below the symbol. KiCad puts a table (and its generated subclasses drill_chart and
    // stackup_table) without a layer on F.Cu, and the others not.
    void read_unchecked(const SNode& n, std::string_view owner) {
        if (drawings_ && (n.head() == "target" || n.head() == "barcode" || n.head() == "table"))
            add_other_uuid(uuid_of(n));
        unread_physical(n);
        if (on_copper(n) || (n.head() == "table" && !n.find("layer"))) {
            unread(std::string(owner) + n.head() + "s", n.line, reads::kText);
        } else if (const auto* l = n.find("layer"); sides(l, ".SilkS") || sides(l, ".Mask")) {
            ++b_.items_not_checked;
            if (sides(l, ".Mask")) notes_.add(std::string(owner) + n.head() + " on solder mask not checked", n.line);
            else notes_.add(std::string(owner) + n.head() + ": silkscreen clearance not fully checked", n.line);
        }
        if (on_copper(n) || (n.head() == "table" && !n.find("layer"))) skip_slivers_of(n, n.head() == "table");
    }

    void read_table(const SNode& c, bool record_uuid) {
        if (record_uuid) add_other_uuid(uuid_of(c));
        const auto first = b_.texts.size();
        if (const auto* cells = c.find("cells"))
            for (const auto* cell : cells->find_all("table_cell")) read_text(*cell, -1, Placement{}, &c);
        if (drawings_) {
            Text table;
            table.kind = Text::Table;
            table.value = item_text_and_field(c).second;
            table.line = c.line;
            table.uuid = uuid_of(c);
            table.layer = drawing_layer(c, "F.Cu");
            if (first < b_.texts.size()) table.at = b_.texts[first].at;
            b_.extra_texts.push_back(std::move(table));
        }
    }

    void mark_fp_unread(Footprint& fp, std::string_view layer) const {
        if (layer == "F.CrtYd" || layer == "B.CrtYd") fp.courtyard_unread[layer == "B.CrtYd"] = true;
        if (b_.layer_index(layer) >= 0) fp.tie_unread = true;
    }

    // A dimension is a PCB_TEXT even if the file gives no text style.
    void read_dimension(const SNode& n, int fp, const Placement& place) {
        const auto* text = n.find("gr_text");
        read_text(text ? *text : n, fp, place, &n);
    }

    // PCB_DIM_ALIGNED::updateGeometry and updateText, for a horizontal
    // measurement with outside text and outward arrows. Keep t.at at the
    // first witness point for the text_on_edge_cuts finding.
    static bool dimension_bounds(Text& t, const SNode& dim) {
        const auto* style = dim.find("style");
        if (!style || !dim.find("height") || !style->find("text_position_mode") ||
            style->find("text_position_mode")->atom_at(1) != "0" || !flag(style->find("keep_text_aligned")) ||
            (style->find("arrow_direction") && style->find("arrow_direction")->atom_at(1) != "outward") ||
            !style->find("extension_height") || !style->find("extension_offset") || !style->find("arrow_length") ||
            !style->find("thickness") || t.footprint >= 0 || t.italic || t.bold || t.mirrored ||
            t.horizontal != "Center" || t.vertical != "Center") return false;
        const Vec end = point(*dim.find("pts")->find_all("xy")[1]);
        if (end.x <= t.at.x || end.y != t.at.y) return false;
        const double height = coord(*dim.find("height"), 1);
        const double extension = coord(*style->find("extension_height"), 1);
        const double offset = coord(*style->find("extension_offset"), 1);
        const double arrow = coord(*style->find("arrow_length"), 1);
        const double half = std::trunc(coord(*style->find("thickness"), 1) / 2);
        if (height == 0 || extension < 0 || offset < 0 || arrow < 0 || half < 0) return false;
        const double bar = t.at.y + height;
        const double sign = height > 0 ? 1 : -1;
        const Vec tip = kicad_rotate({arrow, 0}, 27.5);
        const double first = t.at.y + sign * offset, last = bar + sign * extension;
        const double overhang = std::max(0.0, tip.x - (end.x - t.at.x));
        t.box = BBox{t.at.x - overhang - half, std::min({first, last, bar - std::abs(tip.y)}) - half,
                     end.x + overhang + half, std::max({first, last, bar + std::abs(tip.y)}) + half};
        t.dimension_label = Vec{t.at.x + std::round((end.x - t.at.x) / 2), bar - t.height - t.thickness};
        t.angle = 0;
        return true;
    }

    // Parse a trailing (render_cache text angle (polygon ...) ...) node into
    // glyphs, returning false if absent, not the last child, or malformed.
    static bool parse_render_cache_node(const SNode& n, std::string& text, double& angle, PolySet& glyphs) {
        const SNode* cache = n.find("render_cache");
        if (!cache || cache != &n.items.back() || cache->size() < 4 || cache->items[1].is_list || cache->items[2].is_list)
            return false;
        text = cache->atom_at(1);
        angle = cache->number_at(2);
        glyphs.clear();
        for (std::size_t i = 3; i < cache->size(); ++i) {
            const SNode& polygon = cache->items[i];
            if (polygon.head() != "polygon" || polygon.size() < 2) return false;
            auto& glyph = glyphs.emplace_back();
            for (std::size_t j = 1; j < polygon.size(); ++j) {
                const SNode& pts = polygon.items[j];
                if (pts.head() != "pts") return false;
                auto& ring = j == 1 ? glyph.outline : glyph.holes.emplace_back();
                for (std::size_t k = 1; k < pts.size(); ++k) {
                    const SNode& xy = pts.items[k];
                    if (xy.head() != "xy" || xy.size() != 3) return false;
                    const Vec p = point(xy);
                    if (p.x < INT32_MIN || p.x > INT32_MAX || p.y < INT32_MIN || p.y > INT32_MAX) return false;
                    const polyset::Point q{static_cast<std::int32_t>(p.x), static_cast<std::int32_t>(p.y)};
                    if (ring.empty() || ring.back() != q) ring.push_back(q);
                }
                if (ring.size() > 1 && ring.back() == ring.front()) ring.pop_back();
                if (ring.size() < 3) return false;
            }
        }
        return !glyphs.empty();
    }

    // In 10.0.9 parsePCB_TEXT clears the cache by setting visibility on
    // board text and angle on footprint text. A board text box keeps it.
    // LinebreakText can insert breaks at spaces. Without font metrics we can
    // verify the shown text only for literal lines with no spaces.
    static void read_box_render_cache(const SNode& n, Text& t) {
        std::string cache_text;
        double cache_angle = 0;
        PolySet glyphs;
        if (!parse_render_cache_node(n, cache_text, cache_angle, glyphs)) return;
        const bool literal_no_break =
            !t.value.empty() && t.value.find_first_of(" \t\r{}\\") == std::string::npos &&
            t.value.find("<<<ESC_DOLLAR:") == std::string::npos && t.value.find("<<<ESC_AT:") == std::string::npos;
        if (literal_no_break && cache_text == t.value && cache_angle == t.angle) {
            t.glyphs = std::move(glyphs);
        } else {
            t.unverified_cache = Text::RenderCache{std::move(cache_text), cache_angle, std::move(glyphs)};
        }
    }

    // parsePCB_TEXT replaces these codes before properties and variables use the text.
    static void expand_legacy_text(std::string& text) {
        if (text.find('%') == std::string::npos) return;
        for (const auto& [code, variable] : {std::pair{"%V", "${VALUE}"}, std::pair{"%R", "${REFERENCE}"}})
            for (std::size_t p = text.find(code); p != std::string::npos; p = text.find(code, p)) text.replace(p, 2, variable);
    }

    // parseEDA_TEXT stores height first. GetEffectiveTextPenWidth uses width
    // for the automatic pen, then limits every pen to a quarter of the short side.
    void read_text(const SNode& n, int fp, const Placement& place, const SNode* parent = nullptr, bool back = false) {
        const bool field = n.head() == "property";
        const std::string_view key = field && n.size() > 1 ? std::string_view(n.items[1].atom) : std::string_view{};
        if (key == "ki_fp_filters" || key == "Footprint") {
            if (drawings_ && key == "Footprint") add_other_uuid(uuid_of(n));
            return;
        }
        const bool user_field = field && key != "Reference" && key != "Value" && key != "Datasheet" && key != "Description";
        const bool hide = n.head() != "gr_text" && hidden(n);
        Text t;
        t.hidden = hide;
        t.locked = locked(parent ? *parent : n);
        t.keep_upright = fp >= 0 && !flag(n.find("unlocked"));
        const bool fp_text = n.head() == "fp_text";
        if (field) t.field = key;
        if (fp_text && n.size() > 1) {
            if (n.items[1].atom == "reference") t.field = "Reference";
            if (n.items[1].atom == "value") t.field = "Value";
        }
        const std::size_t content = field || fp_text ? 2 : 1;
        if (n.size() > content && !n.items[content].is_list) {
            t.value = n.items[content].atom;
            if (fp_text || n.head() == "gr_text") expand_legacy_text(t.value);
            t.content = t.value;
        }
        const bool has_var = t.content.find("${") != std::string::npos || t.content.find("{dollar}") != std::string::npos;
        const bool box = n.head().ends_with("_box");
        const bool keep_hidden = !parent && (own_layer_is_copper(n, box) || sides(n.find("layer"), ".Mask") ||
                                              (box && sides(n.find("layer"), ".SilkS")));
        if (hide && !keep_hidden && (!drawings_ || parent) && !has_var) {
            if (drawings_) add_other_uuid(uuid_of(n));
            return;
        }
        t.footprint = fp;
        t.line = n.line;
        t.uuid = uuid_of(n);
        const SNode* layer = n.find("layer");
        const SNode* at = n.find("at");
        bool aligned_label = false;
        if (parent && parent->head() == "dimension") {
            t.kind = Text::Dimension;
            if (const auto* type = parent->find("type"); type && type->atom_at(1) == "leader") t.kind = Text::Leader;
            // PCB_DIMENSION_BASE builds its text from the format. The gr_text
            // string is a saved display value and can be stale.
            t.content.clear();
            if (const auto* format = parent->find("format")) {
                for (const char* part : {"prefix", "override_value", "suffix"})
                    if (const auto* s = format->find(part)) t.content += s->atom_at(1);
            }
            if (t.uuid.empty()) t.uuid = uuid_of(*parent);
            if (const auto* pts = parent->find("pts")) {
                at = pts->find("xy");
                if (auto label = aligned_dimension_label(*parent, *pts)) {
                    t.value = std::move(*label);
                    aligned_label = true;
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
        if (t.layer < 0) t.layer = other_layer(name);
        if (at && at->size() > 3 && !at->items[3].is_list && at->items[3].atom != "unlocked")
            t.angle = at->number_at(3);
        if (at && !at->items.empty() && at->items.back().atom == "unlocked") t.keep_upright = false;
        if (const auto* angle = n.find("angle")) t.angle = angle->number_at(1);
        // PCB_TEXTBOX stores the box angle in the footprint frame, unlike fp_text.
        if (n.head() == "fp_text_box") t.angle = kicad_shapes::normalized(t.angle + place.angle);
        if (!at) at = n.find("start");
        if (!at)
            if (const auto* pts = n.find("pts")) at = pts->find("xy");
        t.at = place(at ? point(*at) : Vec{});
        t.knockout = flag(n.find("knockout")) || (layer && layer->size() > 2 && layer->items[2].atom == "knockout");
        double width = 1270000;
        t.height = width;
        if (const auto* effects = n.find("effects")) {
            apply_legacy_overbars(n, t.value);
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
                if (const auto* ls = font->find("line_spacing"); ls && ls->size() > 1 && !ls->items[1].is_list)
                    t.line_spacing = ls->number_at(1);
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
        // RC1 EDA_TEXT::GetEffectiveTextPenWidth applies bold to the stored
        // base width of a stroke font before the usual size limit.
        else if (version_ >= 20260826 && t.bold && !t.outline) t.thickness = std::round(t.thickness * 1.6);
        t.thickness = std::min(t.thickness, std::round(std::min(t.height, width) / 4));
        if (fp < 0 && n.head() == "gr_text_box" && !n.find("layers") && std::fmod(t.angle, 90) == 0) {
            if (n.find("start") && n.find("end") && !n.find("pts") && !t.knockout) {
                t.stroke_box_end = point(*n.find("end"));
                if (const auto* stroke = n.find("stroke"))
                    if (const auto* w = stroke->find("width")) t.border = coord(*w, 1);
            }
        }
        if (t.kind == Text::Box || t.kind == Text::Cell) {
            constexpr double kFar = std::numeric_limits<double>::infinity();
            BBox bx{kFar, kFar, -kFar, -kFar};
            auto merge = [&](Vec p) {
                bx = {std::min(bx.minx, p.x), std::min(bx.miny, p.y), std::max(bx.maxx, p.x), std::max(bx.maxy, p.y)};
            };
            if (const auto* pts = n.find("pts")) {
                for (const auto* xy : pts->find_all("xy")) merge(place(point(*xy)));
            } else if (const auto* s = n.find("start"); s) {
                if (const auto* e = n.find("end"); e) {
                    const Vec p0 = point(*s), p1 = point(*e);
                    for (Vec c : {p0, Vec{p1.x, p0.y}, p1, Vec{p0.x, p1.y}}) merge(place(c));
                }
            }
            if (bx.minx <= bx.maxx) {
                const SNode* stroke = n.find("stroke");
                if (!stroke && parent)
                    if (const auto* border = parent->find("border")) stroke = border->find("stroke");
                const double half = stroke && stroke->find("width") ? std::trunc(std::max(0.0, coord(*stroke->find("width"), 1)) / 2) : 0;
                t.box = BBox{bx.minx - half, bx.miny - half, bx.maxx + half, bx.maxy + half};
            }
        } else if (t.kind == Text::Dimension && !t.outline && parent && !(aligned_label && dimension_bounds(t, *parent))) {
            constexpr double kFar = std::numeric_limits<double>::infinity();
            BBox bx{kFar, kFar, -kFar, -kFar};
            auto merge = [&](Vec p) {
                bx = {std::min(bx.minx, p.x), std::min(bx.miny, p.y), std::max(bx.maxx, p.x), std::max(bx.maxy, p.y)};
            };
            merge(t.at);
            if (const auto* pts = parent->find("pts"))
                for (const auto* xy : pts->find_all("xy")) merge(place(point(*xy)));
            double pad = 0;
            if (const auto* h = parent->find("height")) pad += std::abs(coord(*h, 1));
            if (const auto* st = parent->find("style")) {
                for (const char* k : {"extension_height", "extension_offset", "arrow_length", "thickness"})
                    if (const auto* f = st->find(k)) pad += std::abs(coord(*f, 1));
            }
            t.box = BBox{bx.minx - pad, bx.miny - pad, bx.maxx + pad, bx.maxy + pad};
        }
        if (t.kind == Text::Box || t.kind == Text::Cell) {
            auto norm360 = [](double a) {
                a = std::fmod(a, 360.0);
                if (a < 0) a += 360.0;
                return a == 360.0 ? 0.0 : a;
            };
            t.box_angle = norm360(t.angle);  // fp_text_box already has its board angle
            if (const auto* pts = n.find("pts")) {
                t.box_is_poly = true;
                for (const auto& xy : pts->items)
                    if (xy.head() == "xy" && xy.size() == 3) t.box_pts.push_back(place(point(xy)));
                t.has_box_geom = !t.box_pts.empty();
            } else if (const auto* start = n.find("start"); start && n.find("end")) {
                const Vec s = point(*start), e = point(*n.find("end"));
                const double rot = norm360(place.angle);
                const bool cardinal = rot == 0.0 || rot == 90.0 || rot == 180.0 || rot == 270.0;
                if (cardinal) {
                    t.box_start = place(s);
                    t.box_end = place(e);
                } else {
                    t.box_is_poly = true;
                    t.box_pts = {place({s.x, s.y}), place({e.x, s.y}), place({e.x, e.y}), place({s.x, e.y})};
                }
                t.has_box_geom = true;
            }
            if (const auto* margins = n.find("margins"); margins && margins->size() >= 5) {
                t.margin_left = coord(*margins, 1);
                t.margin_top = coord(*margins, 2);
                t.margin_right = coord(*margins, 3);
                t.margin_bottom = coord(*margins, 4);
            } else {
                double stroke_w = -1;
                if (const auto* stroke = n.find("stroke"))
                    if (const auto* w = stroke->find("width")) stroke_w = coord(*w, 1);
                const double legacy = std::round(stroke_w / 2.0) + std::round(t.height * 0.75);
                t.margin_left = t.margin_top = t.margin_right = t.margin_bottom = legacy;
            }
        }
        if (t.outline && fp < 0 && n.head() == "gr_text_box") read_box_render_cache(n, t);
        // Match DRC_RTREE::Insert: skip hidden PCB_FIELD items, not hidden PCB_TEXTBOX items.
        const bool invisible_field = t.hidden && t.kind != Text::Box;
        if (!parent && !invisible_field && n.find("layers") && own_layer_is_copper(n, false)) {
            skip_slivers_of(n, true);
            unread("text with a layer list", n.line, reads::kText);
        } else if (!parent && (name == "F.SilkS" || name == "B.SilkS") && !invisible_field) {
            const auto reason = read_strokes(n, t, place, true);
            if ((b_.read & reads::kProjectText) && t.kind == Text::Plain && !t.knockout &&
                (reason == "outline font text" || reason == "text with variables")) {
                t.pending_silk = true;
            } else if (!reason.empty()) {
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
                if (!reason.empty()) unread(reason, n.line, reads::kText);
            } else if (static_cast<std::size_t>(t.layer) < b_.copper_layers.size() && !n.find("layers")) {
                const auto reason = read_strokes(n, t, place);
                if (!reason.empty()) {
                    skip_slivers(t.layer);
                    unread(reason, n.line, reads::kText);
                } else if (!t.strokes.empty()) ++b_.copper_texts;
            } else if ((b_.read & reads::kMaskRuleGraphics) &&
                       (surface_layer_bit(name) & (surface_bit::kExtraTargets | surface_bit::kMargin | surface_bit::kEdgeCuts))) {
                const auto reason = read_strokes(n, t, place, false);
                if (!reason.empty()) t.unsupported_silk_target = true;
            }
        }
        (hide && !keep_hidden ? b_.extra_texts : b_.texts).push_back(std::move(t));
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
            if (t.box_is_poly) {
                // Only edge clearance uses these strokes on disabled copper.
                // Enabled copper also needs the filled box for sliver checks.
                const auto* pts = n.find("pts");
                if (!b_.disabled(t.layer) || t.box_pts.size() != 4 || (pts && pts->size() != 5) ||
                    std::fmod(t.box_angle, 90) == 0)
                    return "rotated or incomplete text box";
            } else {
                if (!end || !n.find("start")) return "rotated or incomplete text box";
                style.end = place(point(*end));
            }
            style.angle = t.box_angle;
            if (const auto* stroke = n.find("stroke"))
                if (const auto* w = stroke->find("width")) style.border = coord(*w, 1);
            const auto* border = n.find("border");
            if (border ? flag(border) : version_ && version_ < 20230825) t.sliver_border = style.border;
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
            // the project's max_error, as do the silkscreen checks.
            t.knockout = false;
            const auto reason = stroke_text(t, value, style);
            t.knockout = true;
            return reason;
        }
        return stroke_text(t, value, style);
    }

    // The edge provider also tests Margin. These graphics never close an
    // outline or bound the board surface, and retain their stroke width.
    void add_margin(const SNode& n, const Placement& place) {
        OutlineGraphic g = outline_graphic(n);
        add_outline(n, place, g, true);
    }

    void add_outline(const SNode& n, const Placement& place, OutlineGraphic& graphic, bool margin = false) {
        const std::string h = n.head().substr(3);  // gr_ or fp_
        const FillMode fill = fill_mode(n, h, stroke_width(n), !margin);
        int item = next_edge_item_;
        const std::size_t first_piece = b_.edges.size();
        std::optional<Vec> rect_position;
        const bool solid = fill == FillMode::Solid;
        if (h == "line") {
            add_edge(n, item, place(point(req(n, "start"))), place(point(req(n, "end"))));
        } else if (h == "arc") {
            if (const SNode* mid = n.find("mid")) {
                add_drawn_arc(n, item, point(req(n, "start")), point(*mid), point(req(n, "end")), place);
            } else {
                const DrawnArc d = legacy_arc(n, place);
                const ArcPoints q = shape_arc_points(d);
                Arc a;
                bool curved = make_kicad_arc(q.start, q.mid, q.end, a);
                if (q.start.x == q.end.x && q.start.y == q.end.y && q.mid.x == q.start.x && q.mid.y == q.start.y) {
                    a = full_circle(d.centre, 0);
                    a.s = a.e = a.mid = q.start;
                    curved = true;
                }
                add_edge(n, item, q.start, q.end, curved ? &a : nullptr);
                if (curved) set_drawn(b_.edges.back(), d.centre, d.start, d.end);
            }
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
            if (drawings_) add_other_uuid(uuid_of(n));
            notes_.add("outline graphic '" + n.head() + "' skipped: checks against the board outline are not complete", n.line);
            ++b_.skipped_items;
            return;
        }
        // Only add a silk target after the outline reader accepts the shape.
        // A skipped curve must keep its incomplete note and must not be parsed again.
        if (!margin) {
            const auto previous = b_.surface.size();
            add_graphic(n, other_layer("Edge.Cuts"), edge_footprint_, place, true);
            if (b_.edges.size() > first_piece && b_.surface.size() > previous)
                edge_surface_links_.emplace_back(b_.surface.size() - 1, first_piece);
        }
        b_.edge_shapes.push_back(graphic_shape(n, edge_footprint_, place, !margin));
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
        if (margin) {
            const int layer = b_.tech_index("Margin");
            for (std::size_t i = first_piece; i < b_.edges.size(); ++i) {
                b_.edges[i].margin_layer = layer;
                b_.edges[i].width = b_.edge_shapes.back().width;
            }
            return;
        }
        ++b_.edge_items;
        // Only copy an outline that passed the checks above. An invalid
        // curve has no geometry for the physical or drawing checks.
        if (b_.physical_geometry) add_graphic(n, technical_layer("Edge.Cuts"), edge_footprint_, place);
        if (drawings_) add_graphic(n, drawing_layer("Edge.Cuts"), edge_footprint_, place);
    }

    // ---- footprints ----

    // parsePCB_SHAPE updates one stroke in file order. A type-only stroke
    // leaves the preceding width in place, including a legacy (width w).
    double stroke_width(const SNode& n) const {
        const SNode* w = nullptr;
        for (const auto& child : n.items) {
            const auto& key = child.head();
            if (key == "width") w = &child;
            else if (key == "stroke") {
                if (const auto* width = child.find("width")) w = width;
            }
        }
        if (!w) return 0;
        const double width = coord(*w, 1);
        if (width >= 0) return width;
        // parsePCB_SHAPE decides the legacy fill before replacing an invalid
        // stroke. A negative width, unlike zero, does not imply a solid rect.
        const auto& head = n.head();
        const auto shape = std::string_view(head).substr(head.size() > 3 ? 3 : 0);
        return fill_of(n, shape, width, graphic_layer(n) == "Edge.Cuts") ? 0 : to_nm(0.1);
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

    // A courtyard graphic in board coordinates.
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
            if (group && layers.head() == "layers") {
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
                if (sliver_incomplete) *sliver_incomplete = true;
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
            if (where != "custom pad") notes_.add(where + " graphic '" + h + "' skipped", c.line);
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
            if (const auto* fill = c.find("fill"); !p.proxy && fill && fill->size() > 1 && fill->items[1].is_list)
                g.sliver_incomplete = true;
            if (c.head() == "gr_arc" && !c.find("mid")) b_.incomplete_geometry = true;
            const auto begin = g.primitives.size();
            if (read_graphic(c, "custom pad", p, g.primitives, p.proxy ? nullptr : &g.sliver_incomplete)) {
                // parsePCB_SHAPE(nullptr) normalizes pad rectangles before
                // stroking. Side order changes which collinear vertices survive
                // the union, and thus the corners after a non-cardinal turn.
                if (p.kind == PadPrimitive::Kind::Rect) {
                    if (p.a.x > p.b.x) std::swap(p.a.x, p.b.x);
                    if (p.a.y > p.b.y) std::swap(p.a.y, p.b.y);
                }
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
        pad.pin_name = fields.pin_name;
        pad.pin_type = fields.pin;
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
        else if (attr == "smd" || attr == "non_component") pad.attr = PadAttr::SMD;
        else if (attr == "connect") pad.attr = PadAttr::Connector;
        else if (attr == "np_thru_hole") pad.attr = PadAttr::NPTH;
        else {
            throw ParseError("unknown pad type '" + attr + "'", n.line);
        }
        PadGeom g;
        // PAD sets the front radius before parsing. Either the pad or
        // its F.Cu padstack entry can override it, including with zero.
        g.rratio = pad.corner_ratio;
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
                pad.technical = technical_mask(c, pad.layers == 0);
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
        const auto& main_shape = pad.geoms.front();
        pad.corner_ratio = main_shape.rratio;
        if (const auto* angle = n.find("thermal_bridge_angle")) pad.thermal_angle = angle->number_at(1);
        else if (main_shape.shape == PadShapeKind::Circle || (main_shape.shape == PadShapeKind::Custom &&
                 main_shape.anchor == PadShapeKind::Circle && version_ > 20211014))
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
        // ForEachUniqueLayer checks named inner layers even on boards that
        // disable them. Keep their indices for rules and same-number pads.
        const int n = static_cast<int>(b_.copper_layers.size() + b_.disabled_layers.size());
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
            const int key = stack_key(b_.layer_name(l));
            pad.layer_shape[static_cast<std::size_t>(l)] = shape_of(fib && key > 1 ? kInnerEntry : key);
        }
        auto check = [&](int key) {
            int layer = Pad::kNotOnBoard;
            for (int l = 0; l < n; ++l)
                if (stack_key(b_.layer_name(l)) == key) layer = l;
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

    // KiCad writes most filled vertices as dd.dddddd or ddd.dddddd.
    // Remove the point, then check and combine eight digits in parallel.
    // Leave all other formats, signs and error handling to the scalar reader.
    static inline bool fill_decimal_fast(const char*& cur, double& nm) {
        if constexpr (std::endian::native != std::endian::little) return false;
        const char* p = cur + (cur[2] != '.');
        if (p[2] != '.' || (p[9] != ' ' && p[9] != ')')) return false;
        const unsigned hundreds = p == cur ? 0u : static_cast<unsigned>(cur[0] - '0');
        if (hundreds > 9) return false;
        std::uint64_t digits;
        std::memcpy(&digits, p + 1, 8);  // d.dddddd
        std::memcpy(&digits, p, 2);      // dddddddd
        // In the lowest non-digit byte, subtracting '0' or adding 0x7f - '9'
        // sets the high bit. Lower digit bytes cannot borrow or carry.
        constexpr auto zeros = 0x3030303030303030ULL;
        if (((digits - zeros) | (digits + 0x4646464646464646ULL)) & 0x8080808080808080ULL) return false;
        digits -= zeros;
        const auto pairs = ((digits * 2561ULL) >> 8) & 0x00ff00ff00ff00ffULL;
        const auto groups = ((pairs * 6553601ULL) >> 16) & 0x0000ffff0000ffffULL;
        nm = static_cast<double>(hundreds * 100000000u + static_cast<unsigned>(groups) * 10000u +
                                 static_cast<unsigned>(groups >> 32));
        cur = p + 9;
        return true;
    }

    // The points of a (pts (xy x y) ...) list in the raw text, quickly: fills are most of the
    // coordinates in a large board.
    static bool raw_points(std::string_view raw, int line, std::vector<Vec>& out) {
        std::size_t at = raw.find("(pts");
        if (at == std::string_view::npos) return false;
        const char* cur = raw.data() + at + 4;
        const char* const end = raw.data() + raw.size();
        out.reserve(static_cast<std::size_t>(end - cur) / 16);
        if (cur >= end || end[-1] != ')') return false;
        static constexpr unsigned kScale[] = {1000000, 100000, 10000, 1000, 100, 10, 1};
        const char* const safe_end = (end - cur >= 16) ? (end - 16) : cur;
        while (cur < end) {
            if (cur[0] == ')' && cur + 6 <= end && cur[1] == ' ' && cur[2] == '(' && cur[3] == 'x' &&
                cur[4] == 'y' && cur[5] == ' ') {
                cur += 6;
            } else {
                const char ch = *cur++;
                if (ch != '(') continue;
                if (end - cur < 3 || cur[0] != 'x' || cur[1] != 'y' || !scan::is_space(cur[2])) {
                    out.clear();
                    return false;
                }
                cur += 3;
            }
            double v[2];
            for (double& nm : v) {
                if (static_cast<unsigned char>(*cur) <= ' ') {
                    while (*cur == ' ' || *cur == '\t' || *cur == '\n' || *cur == '\r') ++cur;
                }
                if (cur < safe_end && fill_decimal_fast(cur, nm)) continue;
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
        bool unsupported = false;
    };

    FillPoints read_fill(const SNode& c, int default_layer = -1, bool default_other = false) const {
        FillPoints points;
        auto& [layer, other, ring, unsupported] = points;
        auto set_layer = [&](std::string_view name) {
            layer = b_.layer_index(name);
            if (layer < 0) {
                layer = non_copper_layer_index(name);
                other = layer >= 0;
            }
        };
        const SNode* fill = &c;
        SNode parsed;
        if (c.skipped) {
            const auto raw = text_.substr(c.raw_begin, c.raw_end - c.raw_begin);
            if (const auto l = raw_layer_name(raw); l && raw_points(raw, c.line, ring)) {
                set_layer(*l);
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
        return points;
    }

    struct PendingFill {
        const SNode* node;
        int default_layer = -1;
        bool default_other = false;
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
            for (const auto& c : zone.items)
                if (c.skipped && c.head() == "filled_polygon") fills_.push_back({&c, fallback, fallback_other, {}, {}});
        }
        if (fills_.size() < 2) {
            fills_.clear();
            return;
        }
        for_fills(fills_.size(), threads, [&](std::size_t i) {
            auto& job = fills_[i];
            try {
                job.fill = read_fill(*job.node, job.default_layer, job.default_other);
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
        for (const auto& field : n.items)
            if (field.head() == "layer" || field.head() == "layers") z.technical |= technical_mask(field);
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
        const bool mask_zone = sides(surface, ".Mask");
        if (!z.rule_area)
            b_.unsupported_silk_targets |= z.surface_layers & (surface_bit::kExtraTargets | surface_bit::kMargin | surface_bit::kEdgeCuts);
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
        if (!z.rule_area && (sides(surface, ".SilkS") ||
                             (mask_zone && (z.other_fills.empty() || z.thick_outline || b_.mask_min_width > 0)))) {
            ++b_.items_not_checked;
            notes_.add("zone on silk or mask: silkscreen clearance not fully checked", n.line);
        }
        if (z.thick_outline && !z.fills.empty()) {
            b_.incomplete_geometry = true;
            notes_.add("zone fill drawn with a thick outline (pre-KiCad-6) read without it", n.line);
        }
        b_.zones.push_back(std::move(z));
    }

    // KiCad converts ~...~ to ~{...} inside parseEDA_TEXT when parsing (effects ...)
    // on files before 20210606 (pcb_io_kicad_sexpr_parser.cpp:750).
    void apply_legacy_overbars(const SNode& n, std::string& text) const {
        if (version_ >= 20210606) return;
        if (n.skipped) {
            const std::string_view raw = text_.substr(n.raw_begin, n.raw_end - n.raw_begin);
            if (raw.find("(effects") == std::string_view::npos) return;
            apply_legacy_overbars(parse_sexpr(raw), text);
            return;
        }
        for (const auto& c : n.items)
            if (c.is_list && c.head() == "effects") text = new_overbar_notation(text);
    }

    static std::uint64_t field_bloom_bit(std::string_view s) {
        std::uint64_t h = 14695981039346656037ULL;
        for (unsigned char c : s) h = (h ^ c) * 1099511628211ULL;
        return (std::uint64_t{1} << (h & 63)) | (std::uint64_t{1} << ((h >> 6) & 63));
    }

    // A footprint's (property NAME TEXT ...) or (fp_text KIND TEXT ...), put in its fields as
    // KiCad 10.0.9 does (pcb_io_kicad_sexpr_parser.cpp). `own` counts the fields it added.
    void read_field(const SNode& n, Footprint& fp, int& own, std::uint64_t& field_mask) {
        const bool property = n.head() == "property";
        std::string_view name_sv, text_sv;
        std::string_view raw;
        if (n.skipped) {
            raw = text_.substr(n.raw_begin, n.raw_end - n.raw_begin);
            SimpleFields sf(raw);
            if (!property || !sf.take("(property ") || !sf.quoted(sf.number) || !sf.quoted(sf.value)) return read_field(parse_sexpr_at(raw, n.line), fp, own, field_mask);
            name_sv = sf.number;
            text_sv = sf.value;
        } else {
            const auto& atoms = n.items;
            std::size_t at = 2;
            // KiCad 7 and older: (fp_text user locked "text" ...).
            if (!property && atoms.size() > 2 && !atoms[2].is_list && !atoms[2].quoted && atoms[2].atom == "locked") at = 3;
            if (atoms.size() <= at || atoms[1].is_list || atoms[at].is_list) return;
            name_sv = atoms[1].atom;
            text_sv = atoms[at].atom;
        }
        auto take_text = [&]() -> std::string { return std::string(text_sv); };
        auto set = [&](std::string_view field, std::string&& val) {
            const std::uint64_t bit = field_bloom_bit(field);
            if ((field_mask & bit) != bit) return false;
            for (FootprintField& f : fp.fields)
                if (f.name == field) {
                    f.text = std::move(val);
                    return true;
                }
            return false;
        };
        if (property) {
            if (version_ < 20230620) {  // before fields, properties held other things too
                if (name_sv == "ki_keywords" || name_sv == "ki_locked" || name_sv == "Sheetfile" || name_sv == "Sheet file") return;
                if (name_sv == "Sheetname" || name_sv == "Sheet name") {
                    fp.sheet = take_text();
                    return;
                }
                if (name_sv == "ki_description") {
                    set("Description", take_text());
                    return;
                }
            }
            if (name_sv == "ki_fp_filters" || name_sv == "Footprint") return;
            std::string val = take_text();
            apply_legacy_overbars(n, val);
            if (set(name_sv, std::move(val))) return;
            // Its ordinal, which names a field that has no name: from 42 up.
            const int ordinal = 42 + own++;
            std::string fname = name_sv.empty() ? ("Field" + std::to_string(ordinal))
                                                : std::string(name_sv);
            field_mask |= field_bloom_bit(fname);
            fp.fields.push_back({std::move(fname), std::move(val)});
            return;
        }
        std::string val = take_text();
        expand_legacy_text(val);
        apply_legacy_overbars(n, val);
        if (name_sv == "reference") set("Reference", std::move(val));
        else if (name_sv == "value") set("Value", std::move(val));
        // Hidden text is a field to KiCad 10, named by how many there are already. A field with
        // that name can be there: the first one counts.
        else if (name_sv == "user" && (n.skipped ? raw.find("hide") != std::string_view::npos && hidden(parse_sexpr(raw)) : hidden(n))) {
            std::string fname = "Field" + std::to_string(fp.fields.size());
            field_mask |= field_bloom_bit(fname);
            fp.fields.push_back({std::move(fname), std::move(val)});
        }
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

    bool read_transform(const SNode& n, Footprint& fp) const {
        // parseFOOTPRINT applies placements in file order. An at without an
        // angle keeps the current rotation. A transform starts from zero.
        bool has_transform = false;
        for (const auto& field : n.items) {
            if (!field.is_list) continue;
            const std::string_view key = field.head();
            if (key == "at") {
                if (field.skipped) {
                    const auto fields = direct(field);
                    fp.at = fields.at;
                    if (fields.has_angle) fp.angle = fields.angle;
                } else {
                    fp.at = point(field);
                    if (field.size() > 3 && !field.items[3].is_list) fp.angle = field.number_at(3);
                }
                continue;
            }
            if (key == "scale") return false;
            if (key != "transform") continue;
            if (has_transform) return false;
            has_transform = true;
            fp.at = {};
            fp.angle = 0;
            bool has_scale = false;
            for (const auto& part : field.items) {
                if (part.head() == "translate") fp.at = point(part);
                else if (part.head() == "rotate") fp.angle = part.number_at(1);
                else if (part.head() == "scale") {
                    if (has_scale || part.size() != 3 || part.number_at(1) != 1 || part.number_at(2) != 1) return false;
                    has_scale = true;
                }
            }
        }
        return true;
    }

    void read_footprint(const SNode& n) {
        Footprint fp;
        fp.fields.reserve(std::clamp<std::size_t>(n.items.size(), 16, 64));
        std::uint64_t field_mask = 0;
        for (const char* always : {"Reference", "Value", "Datasheet", "Description"}) {
            field_mask |= field_bloom_bit(always);
            fp.fields.push_back({always, ""});
        }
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
        const bool usable = read_transform(n, fp);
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
        if (version_ > 20261031) notes_.add("footprints in a board file newer than KiCad 11 read as KiCad 11 writes them", n.line);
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
        const auto first_text = b_.texts.size(), first_extra = b_.extra_texts.size();
        bool legacy_tie = false;
        for (const auto& c : n.items) {
            const std::string_view key = c.head();
            if (key == "attr")
                for (std::size_t i = 1; i < c.size(); ++i)
                    if (!c.items[i].is_list) fp.attributes.push_back(c.items[i].atom);
            if (key == "tags")
                legacy_tie = c.size() > 1 && !c.items[1].is_list && c.items[1].atom.starts_with("net tie");
            if (key != "net_tie_pad_groups") continue;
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
        for (const auto& c : n.items) {
            if (!c.is_list) continue;
            const std::string_view h = c.head();
            if (h != "scale" && !footprint_item_kind(h)) {
                unknown_kind(c, " in a footprint");
                continue;
            }
            if (c.direct && h == "fp_line") {
                b_.shape_mask_margin = std::max(b_.shape_mask_margin, b_.mask_margin);
                if (usable) read_simple_line(c, fp, index, place);
                continue;
            }
            if (c.skipped) {
                if (h == "property") {
                    read_field(c, fp, own_fields, field_mask);
                    continue;
                }
                if (drawings_ && (h == "image" || h == "point")) add_raw_uuid(text_.substr(c.raw_begin, c.raw_end - c.raw_begin));
                if (h != "pad" || !(b_.read & reads::kPads)) continue;
            } else inspect_item(c, h, true);
            if (h == "property" || h == "fp_text") {
                read_field(c, fp, own_fields, field_mask);
                if (!hidden(c)) unread_physical(c);
                if (usable && (b_.read & reads::kText)) read_text(c, index, place, nullptr, fp.back);
                // Before KiCad 8 the sheet of a footprint was a property.
                if (version_ < 20230620 && h == "property" && c.size() > 2 && !c.items[1].is_list && !c.items[2].is_list &&
                    (c.items[1].atom == "Sheetname" || c.items[1].atom == "Sheet name"))
                    fp.sheet = c.items[2].atom;
                const int copper = item_layer(c);
                if (b_.disabled(copper)) {
                    if (h == "fp_text" || is_field(c)) disabled_here(c, copper);
                } else if ((b_.read & reads::kText) && own_layer_is_copper(c, false)) {
                    if (!hidden(c) && !usable) {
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
                    b_.edge_texts.push_back({c.head(), text_position(c, &place), uuid_of(c), index, c.line, std::move(text), std::move(fld)});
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
                    b_.edge_texts.push_back({c.head(), text_position(c, &place), edge_uuid, index, c.line, std::move(text), std::move(fld)});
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
                if (!hidden(c)) unread_physical(c);
                if (usable && (b_.read & reads::kText)) read_text(c, index, place);
                const int copper = item_layer(c);
                if (b_.disabled(copper)) disabled_here(c, copper);
                else if ((b_.read & reads::kText) && own_layer_is_copper(c, true)) {
                    if (!usable) ++copper_text;
                    if (!usable) skip_slivers_of(c, true);
                } else if (usable && graphic_layer(c) == "Edge.Cuts") {
                    auto [text, fld] = item_text_and_field(c);
                    b_.edge_texts.push_back({c.head(), text_position(c, &place), uuid_of(c), index, c.line, std::move(text), std::move(fld)});
                }
            } else if (h == "fp_ellipse" || h == "fp_ellipse_arc") {
                mark_fp_unread(fp, graphic_layer(c));
            } else if (h.starts_with("fp_")) {
                const auto local = is_fp_shape(h) ? mask_margin(c) : std::nullopt;
                if (is_fp_shape(h)) b_.shape_mask_margin = std::max(b_.shape_mask_margin, local.value_or(b_.mask_margin));
                const auto layer = graphic_layer(c);
                const int copper = b_.layer_index(layer);
                const bool ended = line_ending(c);
                if (ended) mark_fp_unread(fp, layer);
                if (usable && copper < 0 && layer != "Edge.Cuts") {
                    if (layer == "Margin" && (b_.read & reads::kOutline)) {
                        edge_footprint_ = index;
                        add_margin(c, place);
                        edge_footprint_ = -1;
                    }
                    if (b_.physical_geometry && technical_layer(layer) >= 0) add_graphic(c, technical_layer(layer), index, place);
                    if (drawings_) add_graphic(c, drawing_layer(layer), index, place);
                }
                if (b_.disabled(copper)) disabled_here(c, copper);
                if (!usable) {
                    if ((b_.read & reads::kCopperGraphics) && copper >= 0) ++copper_graphics;
                } else if (copper >= 0) {
                    if (b_.read & reads::kCopperGraphics) {
                        // Assertions and CheckNetTies still see disabled drawings. Keep
                        // them out of ordinary copper checks, like disabled board graphics.
                        const GraphicStatus status = add_graphic(c, b_.disabled(copper) ? -1 : copper, index, place);
                        if ((fp.net_tie || old_net_tie) && status != GraphicStatus::Empty &&
                            (status == GraphicStatus::Unread || !read_net_tie_copper(c, std::uint64_t{1} << copper, place)))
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
                    add_graphic(c, other_layer(layer), index, place, true);
                    if ((b_.read & reads::kCourtyards) && !ended) {
                        const int side = layer == "B.CrtYd" ? 1 : 0;
                        FpGraphic g = fp_graphic(c, place);
                        // Text on the layer is no part of the courtyard; what else is skipped is.
                        if (g.kind.empty()) fp.courtyard_unread[side] |= !h.starts_with("fp_text");
                        else fp.courtyard[side].push_back(std::move(g));
                        if (const SNode* r = c.find("radius"); h == "fp_rect" && r && r->number_at(1) > 0) {
                            fp.courtyard_unread[side] = true;
                            notes_.add("rounded corners of a courtyard rectangle read as square corners", c.line);
                        }
                    }
                } else if (surface_layer(layer)) {
                    add_graphic(c, other_layer(layer), index, place, true);
                } else if (is_fp_shape(h)) {
                    add_other_graphic(c, layer, index, place, local);
                }
            }
        }
        fp.reference = fp.fields[0].text;
        // FOOTPRINT constructs four fields before the parser reads the file.
        // Even the hidden ones participate in disallow.
        if (drawings_ && usable) {
            for (std::string_view key : {"Reference", "Value", "Datasheet", "Description"}) {
                auto has = [&](const std::vector<Text>& items, std::size_t start) {
                    for (std::size_t i = start; i < items.size(); ++i)
                        if (items[i].field == key) return true;
                    return false;
                };
                if (has(b_.texts, first_text) || has(b_.extra_texts, first_extra)) continue;
                Text t;
                t.implicit = true;
                t.hidden = key == "Datasheet" || key == "Description";
                t.field = key;
                t.footprint = index;
                t.at = fp.at;
                t.line = n.line;
                t.layer = drawing_layer(key == "Reference" ? "F.SilkS" : "F.Fab");
                t.width = t.height = 1270000;
                t.thickness = 158750;
                b_.extra_texts.push_back(std::move(t));
            }
        }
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
        b_.copper_graphics_not_checked += copper_graphics;
        b_.unread_copper += copper_graphics + copper_text;
        b_.items_not_checked += copper_graphics + copper_text;
        if (copper_graphics) notes_.add("footprint graphics on copper layers not checked yet", n.line);
        if (copper_text) notes_.add("footprint text on copper layers not checked yet", n.line);
        b_.footprints.push_back(std::move(fp));
    }

};

// Top-level items the loader reads, each filtered by `what`. Unknown item kinds are skipped by
// the parser (with their keyword kept) so the loader records their note without parsing their body.
bool keep_item(std::string_view kw, Reads what) {
    const FileItemKind* kind = board_item_kind(kw);
    if (!kind || kind->status == KindStatus::NotCopper) return false;
    if ((what & ~(reads::kProjectText | reads::kMaskRuleGraphics)) == (reads::kAll & ~reads::kMaskRuleGraphics)) return true;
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
bool keep_in_footprint(std::string_view kw, std::string_view raw, Reads what, std::atomic<bool>* user_line) {
    if ((what & (reads::kPhysical | reads::kDrawings)) && kw.starts_with("fp_")) return true;
    // Fast path for footprint graphics (hundreds of thousands of fp_line on large boards).
    if (kw.size() >= 3 && kw[0] == 'f' && kw[1] == 'p' && kw[2] == '_' && kw != "fp_text" && kw != "fp_text_box") {
        if (!(what & (reads::kCourtyards | reads::kOutline | reads::kCopperGraphics))) return false;
        // Find direct-child (depth 2) (layer ...) inside `raw`, ignoring nested lists such as
        // (stroke (layer "Edge.Cuts")) and quoted strings. A direct (layers ...) or escaped
        // layer name keeps the item for the full loader.
        std::string_view last_layer;
        bool found_layer = false;
        int depth = 0;
        std::size_t string_end = 0;
        for (std::size_t i = 0; i < raw.size();) {
            const char ch = raw[i];
            if (ch == '"' && scan::starts_string(raw.data(), i, string_end)) {
                for (++i; i < raw.size() && raw[i] != '"'; ++i)
                    if (raw[i] == '\\' && i + 1 < raw.size()) ++i;
                if (i < raw.size()) ++i;
                string_end = i;
                continue;
            }
            if (ch == '(') {
                ++depth;
                ++i;
                if (depth == 2) {
                    while (i < raw.size() && scan::is_space(raw[i])) ++i;
                    if (i < raw.size() && raw[i] == '"') return true;
                    const std::size_t kw0 = i;
                    while (i < raw.size() && !scan::is_space(raw[i]) && raw[i] != '(' && raw[i] != ')') ++i;
                    const std::string_view child_kw = raw.substr(kw0, i - kw0);
                    if (child_kw == "layers") return true;
                    if (child_kw == "layer") {
                        if (found_layer) return true;
                        while (i < raw.size() && scan::is_space(raw[i])) ++i;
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
                            string_end = i;
                        } else if (i < raw.size() && raw[i] != '(' && raw[i] != ')') {
                            const std::size_t s0 = i;
                            while (i < raw.size() && !scan::is_space(raw[i]) && raw[i] != '(' && raw[i] != ')') ++i;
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
        // A large drawing can have hundreds of thousands of User.N lines.
        // Keep local margins and any item whose layer could be ambiguous.
        if (!(what & reads::kMaskRuleGraphics) && kw == "fp_line" &&
            (last_layer.starts_with("User.") || last_layer == "Dwgs.User" || last_layer == "Cmts.User" ||
             last_layer == "Eco1.User" || last_layer == "Eco2.User" || last_layer == "F.Fab" || last_layer == "B.Fab") &&
            raw.find("solder_mask_margin") == std::string_view::npos && raw.find('\\') == std::string_view::npos) {
            if (user_line) user_line->store(true, std::memory_order_relaxed);
            return false;
        }
        if (what != reads::kAll) {
            auto ends = [&](std::string_view e) {
                return last_layer.size() >= e.size() && last_layer.substr(last_layer.size() - e.size()) == e;
            };
            if (ends("CrtYd")) return (what & reads::kCourtyards) != 0;
            if (last_layer == "Edge.Cuts" || last_layer == "Margin") return (what & reads::kOutline) != 0;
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

// Skip the standard KiCad spelling of a hidden footprint property in one pass.
// Matches the exact criteria of SimpleFields::hidden_property(RejectVars) and
// leaves pos/line at the byte just after the closing ')'.
template <bool RejectVars>
bool fast_skip_fp_property(std::string_view text, std::size_t& pos, int& line) {
    const char* cur = text.data() + pos;
    const char* const end = text.data() + text.size();
    auto take = [&]<std::size_t N>(const char (&literal)[N]) {
        if (static_cast<std::size_t>(end - cur) < N - 1 || std::memcmp(cur, literal, N - 1) != 0) return false;
        cur += N - 1;
        return true;
    };
#if defined(HD_SCAN_SSE2)
    const __m128i kQuote = _mm_set1_epi8('"');
    const __m128i kSlash = _mm_set1_epi8('\\');
    const __m128i kNl = _mm_set1_epi8('\n');
    const __m128i kDollar = _mm_set1_epi8('$');
    const __m128i kBrace = _mm_set1_epi8('{');
    const __m128i kMaskFE = _mm_set1_epi8(static_cast<char>(0xfe));
    const __m128i kLParen = _mm_set1_epi8('(');
#endif
    auto scan_quoted = [&]() -> std::string_view {
        if (cur >= end || *cur != '"') return {};
        const char* const q0 = cur++;
#if defined(HD_SCAN_SSE2)
        while (end - cur >= 16) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(cur));
            __m128i bad = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, kQuote), _mm_cmpeq_epi8(v, kSlash)),
                                       _mm_cmpeq_epi8(v, kNl));
            if constexpr (RejectVars)
                bad = _mm_or_si128(bad, _mm_or_si128(_mm_cmpeq_epi8(v, kDollar), _mm_cmpeq_epi8(v, kBrace)));
            const unsigned m = static_cast<unsigned>(_mm_movemask_epi8(_mm_or_si128(bad, v)));
            if (m) {
                cur += std::countr_zero(m);
                if (*cur == '"') {
                    ++cur;
                    return {q0, static_cast<std::size_t>(cur - q0)};
                }
                return {};
            }
                cur += 16;
            }
            return {};
#else
        while (cur < end) {
            const unsigned char c = static_cast<unsigned char>(*cur++);
            if (c == '"') return {q0, static_cast<std::size_t>(cur - q0)};
            if (c >= 0x80 || c == '\\' || c == '\n' || (RejectVars && (c == '$' || c == '{'))) return {};
        }
        return {};
#endif
    };
    auto scan_field = [&]() -> bool {
#if defined(HD_SCAN_SSE2)
        while (end - cur >= 16) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(cur));
            const __m128i paren = _mm_cmpeq_epi8(_mm_and_si128(v, kMaskFE), kLParen);
            __m128i bad = _mm_or_si128(
                _mm_or_si128(paren, _mm_or_si128(_mm_cmpeq_epi8(v, kQuote), _mm_cmpeq_epi8(v, kSlash))),
                _mm_cmpeq_epi8(v, kNl));
            if constexpr (RejectVars)
                bad = _mm_or_si128(bad, _mm_or_si128(_mm_cmpeq_epi8(v, kDollar), _mm_cmpeq_epi8(v, kBrace)));
            const unsigned m = static_cast<unsigned>(_mm_movemask_epi8(_mm_or_si128(bad, v)));
            if (m) {
                cur += std::countr_zero(m);
                return *cur++ == ')';
            }
            cur += 16;
        }
        return false;
#else
        while (cur < end) {
            const unsigned char c = static_cast<unsigned char>(*cur++);
            if (c == ')') return true;
            if (c >= 0x80 || c == '(' || c == '"' || c == '\\' || c == '\n' ||
                (RejectVars && (c == '$' || c == '{')))
                return false;
        }
        return false;
#endif
    };
    if (!take(" ")) return false;
    const std::string_view key = scan_quoted();
    if (key.empty() || key == "\"Sheetname\"" || key == "\"Sheet name\"") return false;
    if (!take(" ")) return false;
    if (scan_quoted().empty()) return false;
    int nl = 0;
    if (!take("\n\t\t\t(at ") || !scan_field()) return false;
    ++nl;
    if (take("\n\t\t\t(unlocked yes)")) ++nl;
    if (!take("\n\t\t\t(layer \"")) return false;
    if (!(take("F.Fab\")") || take("B.Fab\")") || take("F.SilkS\")") || take("B.SilkS\")"))) return false;
    ++nl;
    if (!take("\n\t\t\t(hide yes)")) return false;
    ++nl;
    if (!take("\n\t\t\t(uuid \"") || end - cur < 36) return false;
    {
#if defined(HD_SCAN_SSE2)
        auto special = [&](const char* p) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
            __m128i bad = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, kQuote), _mm_cmpeq_epi8(v, kSlash)),
                                       _mm_cmpeq_epi8(v, kNl));
            if constexpr (RejectVars)
                bad = _mm_or_si128(bad, _mm_or_si128(_mm_cmpeq_epi8(v, kDollar), _mm_cmpeq_epi8(v, kBrace)));
            return _mm_movemask_epi8(_mm_or_si128(bad, v));
        };
        if (special(cur) || special(cur + 16) || special(cur + 20)) return false;
#else
        for (int i = 0; i < 36; ++i) {
            const unsigned char c = static_cast<unsigned char>(cur[i]);
            if (c >= 0x80 || c == '"' || c == '\\' || c == '\n' || (RejectVars && (c == '$' || c == '{')))
                return false;
        }
#endif
        cur += 36;
    }
    if (!take("\")\n\t\t\t(effects\n\t\t\t\t(font\n\t\t\t\t\t(size ") || !scan_field() ||
        !take("\n\t\t\t\t\t(thickness ") || !scan_field() || !take("\n\t\t\t\t)"))
        return false;
    nl += 6;
    if (take("\n\t\t\t\t(justify ")) {
        if (!scan_field()) return false;
        ++nl;
    }
    if (!take("\n\t\t\t)\n\t\t)")) return false;
    nl += 2;
    line += nl;
    pos = static_cast<std::size_t>(cur - text.data());
    return true;
}

// Skip the standard KiCad spelling of a footprint line on a drawing layer.
// On any other spelling, let the ordinary list scanner handle the entire line.
// Check all variable fields for syntax that could change nesting or line counts.
bool fast_skip_fp_graphic(std::string_view kw, std::string_view text, std::size_t& pos, int& line) {
    if (kw != "fp_line") return false;
    const char* cur = text.data() + pos;
    const char* const end = text.data() + text.size();
    auto take = [&]<std::size_t N>(const char (&literal)[N]) {
        if (static_cast<std::size_t>(end - cur) < N - 1 || std::memcmp(cur, literal, N - 1) != 0) return false;
        cur += N - 1;
        return true;
    };
    auto field = [&]() {
#if defined(HD_SCAN_SSE2)
        while (end - cur >= 16) {
            const auto v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(cur));
            const auto paren = _mm_cmpeq_epi8(_mm_and_si128(v, _mm_set1_epi8(-2)), _mm_set1_epi8('('));
            const auto other = _mm_or_si128(_mm_cmpeq_epi8(v, _mm_set1_epi8('"')), _mm_cmpeq_epi8(v, _mm_set1_epi8('\n')));
            const auto mask = static_cast<unsigned>(_mm_movemask_epi8(_mm_or_si128(paren, other)));
            if (mask) {
                cur += std::countr_zero(mask);
                return *cur++ == ')';
            }
            cur += 16;
        }
#endif
        while (cur < end) {
            const char c = *cur++;
            if (c == ')') return true;
            if (c == '(' || c == '"' || c == '\n') return false;
        }
        return false;
    };
    auto one_line = [&] {
        if (!take("\n\t\t\t(start ") || !field() || !take("\n\t\t\t(end ") || !field() ||
            !take("\n\t\t\t(stroke\n\t\t\t\t(width ") || !field() ||
            !take("\n\t\t\t\t(type solid)\n\t\t\t)\n\t\t\t(layer \"")) return false;
        if (take("User.")) {
            const auto first = cur;
            while (cur < end && *cur >= '0' && *cur <= '9') ++cur;
            if (cur == first) return false;
        } else if (!(take("F.") || take("B.")) || !take("Fab")) {
            return false;
        }
        if (!take("\")\n\t\t\t(uuid \"") || end - cur < 36) return false;
#if defined(HD_SCAN_SSE2)
        auto special = [](const char* p) {
            const auto v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
            const auto escapes = _mm_or_si128(_mm_cmpeq_epi8(v, _mm_set1_epi8('"')), _mm_cmpeq_epi8(v, _mm_set1_epi8('\\')));
            return _mm_movemask_epi8(_mm_or_si128(escapes, _mm_cmpeq_epi8(v, _mm_set1_epi8('\n'))));
        };
        if (special(cur) || special(cur + 16) || special(cur + 20)) return false;
#else
        if (std::string_view(cur, 36).find_first_of("\"\\\n") != std::string_view::npos) return false;
#endif
        cur += 36;
        if (!take("\")\n\t\t)")) return false;
        return true;
    };
    if (!one_line()) return false;
    // A run of drawing lines has the same parent and indentation. Leave
    // the first non-standard line for the normal scanner.
    line += 9;
    pos = static_cast<std::size_t>(cur - text.data());
    while (take("\n\t\t(fp_line") && one_line()) {
        line += 10;
        pos = static_cast<std::size_t>(cur - text.data());
    }
    return true;
}

template <bool SkipGraphics, bool SkipProps, bool RejectVars>
int fast_skip_fp_child(std::string_view, std::string_view kw, std::string_view text, std::size_t& pos, int& line) {
    if constexpr (SkipProps) {
        if (kw == "property" && fast_skip_fp_property<RejectVars>(text, pos, line)) return 2;
    }
    if constexpr (SkipGraphics) {
        if (fast_skip_fp_graphic(kw, text, pos, line)) return 1;
    }
    return 0;
}

int keep_nested_kw(std::string_view parent, std::string_view kw, Reads what) {
    if (parent == "zone") return (kw == "filled_polygon" || kw == "fill_segments") ? -1 : 1;
    if (kw.size() >= 3 && kw[0] == 'f' && kw[1] == 'p' && kw[2] == '_') return kw == "fp_text" ? 1 : 0;
    if (kw == "model" || kw == "path" || kw == "embedded_fonts") return -1;
    if (kw == "tstamp" || kw == "attr" || kw == "tags" || kw == "sheetname" ||
        kw == "group" || kw == "net_tie_pad_groups" || kw == "component_classes" || kw == "stackup")
        return 1;
    if (kw == "zone") return (what & (reads::kZones | reads::kZoneFills)) != 0 ? 1 : 0;
    return 0;
}

bool keep_nested(std::string_view parent, std::string_view kw, std::string_view raw, Reads what, bool may_have_properties,
                 std::atomic<bool>* user_line) {
    if (parent == "zone") return kw != "filled_polygon" && kw != "fill_segments";  // fills: read from the text
    if (kw == "property")
        return (what & reads::kDrawings) || !SimpleFields(raw).hidden_property((what & reads::kText) != 0) ||
               (may_have_properties && raw.find("custom_property") != raw.npos);
    if (kw == "at" || kw == "layer" || kw == "uuid") return !SimpleFields(raw).header(kw);
    if (kw == "pad") return ((what & reads::kPads) || may_have_kicad11_fields(raw)) && !SimpleFields(raw).pad();
    if (may_have_properties && raw.find("custom_property") != raw.npos) return true;
    if (keep_in_footprint(kw, raw, what, user_line)) return true;
    return (what & reads::kAll) != reads::kAll && may_have_kicad11_fields(raw) && keep_in_footprint(kw, raw, reads::kAll, user_line);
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

// A UUID reference can name an item that is normally skipped. KiCad only
// tries a reference designator if the UUID does not belong to any item.
Reads cross_reference_reads(std::string_view text, Reads what) {
    if (!(what & reads::kText) || (what & reads::kDrawings)) return what;
    // A project value or a nested variable can supply the entire UUID.
    // Model paths are not displayed text. A footprint reference and a
    // title-block revision normally have their source in this same file.
    // A self-referencing revision and the legacy codes can use project values.
    // Search once per marker character. Most of a board is coordinates.
    for (auto pos = text.find('%'); pos != text.npos; pos = text.find('%', pos + 1))
        if (pos + 1 < text.size() && (text[pos + 1] == 'V' || text[pos + 1] == 'R'))
            return what | reads::kOutline | reads::kDrawings;
    std::size_t begin = 0;
    for (auto brace = text.find('{'); brace != text.npos; brace = text.find('{', brace + 1)) {
        if (text.substr(brace).starts_with("{dollar}")) return what | reads::kOutline | reads::kDrawings;
        if (!brace || text[brace - 1] != '$') continue;
        const auto pos = brace - 1;
        // A model path can have a directory before its variable. Limit the
        // search for its opening quote to text not scanned on a previous pass.
        const auto before = text.substr(begin, pos - begin);
        begin = pos + 2;
        const auto quote = before.rfind('"');
        const auto key = text.substr(begin);
        const auto prefix = before.substr(0, quote);
        if ((quote != before.npos && prefix.ends_with("(model ")) ||
            (key.starts_with("REVISION}") && !(quote != before.npos && prefix.ends_with("(rev "))) ||
            (key.starts_with("REFERENCE}") && before.ends_with("(fp_text user \"")))
            continue;
        return what | reads::kOutline | reads::kDrawings;
    }
    return what;
}

Board read_impl(std::string_view text, StageTimes* times, unsigned threads, Reads what, std::optional<FileText>* file) {
    what = cross_reference_reads(text, what);
    StageTimer comments(times, Stage::Parse);
    const std::string uncommented = remove_board_comments(text);
    if (!uncommented.empty()) text = uncommented;
    // Search for a suffix of custom_property once, regardless of file version.
    // The m is rare in UUIDs and coordinates. Include it to skip fp_property_popups.
    // Quoted text can only enable inspection. The parser decides what counts.
    const bool may_have_properties = text.find("m_property") != text.npos;
    comments.stop();
    ParseFilter filter;
    filter.keep_drawing_ids = (what & reads::kDrawings) != 0;
    filter.top = [what](std::string_view kw) { return kw != "segment" && keep_item(kw, what); };
    filter.parents[0] = "footprint";
    filter.parents[1] = "zone";
    filter.nested_kw = [what](std::string_view parent, std::string_view kw) { return keep_nested_kw(parent, kw, what); };
    const bool skip_graphics = !(what & (reads::kPhysical | reads::kDrawings | reads::kMaskRuleGraphics));
    const bool skip_props = !(what & reads::kDrawings) && !may_have_properties;
    const bool reject_vars = (what & reads::kText) != 0;
    static constexpr FastSkipFn kFastSkip[2][2][2] = {
        {{nullptr, nullptr}, {&fast_skip_fp_child<false, true, false>, &fast_skip_fp_child<false, true, true>}},
        {{&fast_skip_fp_child<true, false, false>, &fast_skip_fp_child<true, false, false>},
         {&fast_skip_fp_child<true, true, false>, &fast_skip_fp_child<true, true, true>}},
    };
    filter.fast_skip = kFastSkip[skip_graphics ? 1 : 0][skip_props ? 1 : 0][reject_vars ? 1 : 0];
    if (!(what & (reads::kPhysical | reads::kDrawings)) && (what & reads::kCourtyards) && (what & reads::kCopperGraphics))
        filter.direct = [what](std::string_view parent, std::string_view kw, std::string_view raw) {
            if (kw != "fp_line" || parent != "footprint" || raw.find("User.") != raw.npos) return false;
            // Let the layer filter discard unused drawings before we decode coordinates.
            if (!(what & reads::kMaskRuleGraphics) && (raw.find(".Fab") != raw.npos || raw.find(".User") != raw.npos)) return false;
            return SimpleLine(raw).read();
        };
    std::atomic<bool> user_line{false};
    filter.nested = [what, may_have_properties, &user_line](std::string_view parent, std::string_view kw, std::string_view raw) {
        return keep_nested(parent, kw, raw, what, may_have_properties, &user_line);
    };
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
        user_line = false;
        root.emplace(parse_board_tree(text, filter, times, threads, arenas));
    }
    const unsigned workers = reader_threads(text.size(), threads, std::thread::hardware_concurrency());
    Board b;
    b.read = what;
    // Building the board: its whole time, less the fills timed inside it.
    const double fills_before = times ? (*times)[Stage::ReadFills] : 0;
    StageTimer build(times, Stage::BuildBoard);
    b.physical_geometry = (what & reads::kPhysical) != 0;
    auto polygons = Loader(b, text, times, may_have_properties).load(*root, workers);
    if (user_line) b.shape_mask_margin = std::max(b.shape_mask_margin, b.mask_margin);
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
    for (auto* graphics : {&b.physical_graphics, &b.graphics, &b.surface, &b.mask_graphics})
        for (CopperGraphic& g : *graphics)
            if (uses_max_error(g.geom)) g.copper = build_graphic_copper(g.geom, max_error);
}

Board read_board(std::string_view text, StageTimes* times, unsigned threads, Reads what) {
    return read_impl(text, times, threads, what, nullptr);
}

Board load_board(const std::filesystem::path& path, StageTimes* times, unsigned threads, Reads what) {
    StageTimer map(times, Stage::MapFile);
    std::optional<FileText> file(std::in_place, path);
    map.stop();
    Board board = read_impl(file->view(), times, threads, what, &file);
    board.file_path = std::filesystem::absolute(path);
    return board;
}

}  // namespace hd
