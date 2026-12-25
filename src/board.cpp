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
#include <numeric>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "board_number.hpp"
#include "file_text.hpp"
#include "incremental.hpp"
#include "hd/rules.hpp"
#include "hd/sexpr.hpp"
#include "kicad_arc.hpp"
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
        if (!placement() || !take("(size ") || !position(size) || size.x < 0 || !take(")")) return false;
        if (!take("(layers ") || !quoted(layer) || (layer != "F.Cu" && layer != "B.Cu")) return false;
        std::string_view other;
        while (!take(")")) {
            if (!quoted(other) || (other != "F.Mask" && other != "F.Paste" && other != "B.Mask" && other != "B.Paste"))
                return false;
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
    return a.net == b.net && a.layers == b.layers && a.name == b.name && a.uuid == b.uuid && a.priority == b.priority &&
           a.clearance == b.clearance && a.rule_area == b.rule_area && a.teardrop == b.teardrop &&
           (ignore_filled || a.filled == b.filled) && a.thick_outline == b.thick_outline &&
           a.no_tracks == b.no_tracks && a.no_vias == b.no_vias && a.no_pads == b.no_pads &&
           a.no_pours == b.no_pours && a.no_footprints == b.no_footprints && a.footprint == b.footprint &&
           a.group == b.group && same_rings(a.outline, b.outline);
}

// The points of a (pts (xy x y) ...) list in the raw text, quickly: fills are most of the
// coordinates in a large board.
void raw_points_into(std::string_view raw, int line, std::vector<Vec>& out) {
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

int raw_layer_of(const Board& b, std::string_view raw) {
    std::size_t at = raw.find("(layer");
    if (at == std::string_view::npos) return -1;
    std::size_t q = raw.find('"', at);
    std::size_t close = raw.find(')', at);
    if (q == std::string_view::npos || q > close) {  // unquoted
        std::size_t s = at + 6;
        while (s < raw.size() && raw[s] == ' ') ++s;
        return b.copper_index(raw.substr(s, close - s));
    }
    std::size_t e = raw.find('"', q + 1);
    if (e == std::string_view::npos) return -1;
    return b.copper_index(raw.substr(q + 1, e - q - 1));
}

bool fill_has_layer(std::string_view text, const SNode& fill) {
    return fill.skipped ? text.substr(fill.raw_begin, fill.raw_end - fill.raw_begin).find("(layer") != std::string_view::npos
                        : fill.find("layer") != nullptr;
}

void parse_fill_ring(const Board& b, std::string_view text, const SNode& c, int& layer, std::vector<Vec>& ring,
                     int default_layer = -1) {
    layer = -1;
    ring.clear();
    if (c.skipped) {
        const auto raw = text.substr(c.raw_begin, c.raw_end - c.raw_begin);
        layer = raw_layer_of(b, raw);
        raw_points_into(raw, c.line, ring);
    } else {
        if (const SNode* l = c.find("layer"); l && l->size() > 1) layer = b.copper_index(l->atom_at(1));
        if (const SNode* pts = c.find("pts")) {
            ring.reserve(pts->size());
            for (const auto& p : pts->items)
                if (p.is_list && p.head() == "xy") ring.push_back(point(p));
        }
    }
    if (layer < 0 && default_layer >= 0 && !fill_has_layer(text, c)) layer = default_layer;  // KiCad 5: the zone's layer
}

ZoneFill make_fill_from_ring(int layer, std::vector<Vec> ring) {
    if (layer < 0 || ring.size() < 3) return {-1, {}};
    // An initializer list would copy the whole ring.
    std::vector<std::vector<Vec>> rings;
    rings.push_back(std::move(ring));
    return {layer, Polygon(std::move(rings))};
}

std::uint64_t layer_mask_of(const Board& b, const SNode* layers) {
    std::uint64_t m = 0;
    if (!layers) return m;
    const std::size_t n = std::min<std::size_t>(b.copper_layers.size(), 64);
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
            int l = b.copper_index(name);
            if (l >= 0 && l < 64) m |= std::uint64_t{1} << l;
        }
    }
    return m;
}

class Loader {
public:
    Loader(Board& b, std::string_view text, StageTimes* times = nullptr, const Board* prev_board = nullptr,
           const std::vector<std::vector<std::uint64_t>>* prev_hashes = nullptr)
        : b_(b), text_(text), times_(times), prev_board_(prev_board), prev_hashes_(prev_hashes) {}

    const std::map<std::string, std::string>& net_table() const { return net_table_; }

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
        b_.net_id("");
        std::size_t tracks = 0, vias = 0;
        for (const auto& n : root.items) {
            if (!n.is_list) continue;
            const auto& h = n.head();
            if (h == "segment" || h == "arc") ++tracks;
            else if (h == "via") ++vias;
            else if (h == "net" && n.size() >= 3) {
                const std::string name = version_ < 20210606 ? new_overbar(n.atom_at(2)) : n.atom_at(2);
                net_table_[n.atom_at(1)] = name;
                b_.net_id(name);
            }
        }
        b_.tracks.reserve(tracks);
        b_.vias.reserve(vias);
        if (threads > 1) prepare_fills(root, threads);
        for (const auto& c : root.items) {
            if (!c.is_list) continue;
            const std::string& h = c.head();
            if (h == "segment") read_segment(c);
            else if (h == "arc") read_arc(c);
            else if (h == "via") read_via(c);
            else if (h == "gr_line" || h == "gr_arc" || h == "gr_circle" || h == "gr_rect" || h == "gr_poly" || h == "gr_curve") read_graphic(c);
            else if (h == "gr_text" || h == "gr_text_box" || h == "dimension") read_text(c);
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
    std::map<std::string, std::string> net_table_;
    int next_edge_item_ = 0;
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
                } else if (version_ < 20200922 && l.size() > 2 && !l.items[2].is_list) {
                    // KiCad 5 let the user rename a copper layer, and wrote only the new name.
                    const std::string& type = l.items[2].atom;
                    if (type == "signal" || type == "power" || type == "mixed" || type == "jumper") {
                        b_.incomplete_geometry = true;
                        notes_.add("copper layer '" + name + "' with a KiCad 5 name not read: upgrade the board in KiCad", l.line);
                    }
                }
            }
        }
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

    int copper_layer(const SNode& n, std::string_view what) {
        const std::string& name = req(n, "layer").atom_at(1);
        int l = b_.copper_index(name);
        if (l < 0) notes_.add(std::string(what) + " on a layer that is not copper (" + name + ") skipped", n.line);
        return l;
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

    void read_graphic(const SNode& n) {
        const SNode* layer = n.find("layer");
        if (!layer || layer->size() < 2) return;
        if (layer->atom_at(1) == "Edge.Cuts") {
            add_outline(n, Placement{});  // a curve is noted there as skipped
        } else if (b_.copper_index(layer->atom_at(1)) >= 0) {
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

    // Board text (and dimensions) on a copper layer: copper that is not read yet.
    void read_text(const SNode& n) {
        const SNode* layer = n.find("layer");
        if (!layer || layer->size() < 2 || b_.copper_index(layer->atom_at(1)) < 0 || hidden(n)) return;
        ++b_.unread_copper;
        notes_.add("text on copper layers not checked yet", n.line);
    }

    // Footprint children are stored in the footprint's frame: rotated, then moved.
    struct Placement {
        Vec at;
        double angle = 0;
        Vec operator()(Vec p) const { return rotate_board(p, angle) + at; }
    };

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
    static double stroke_width(const SNode& n) {
        if (const SNode* w = n.find("width")) return size_of(*w);
        if (const SNode* st = n.find("stroke"))
            if (const SNode* w = st->find("width")) return size_of(*w);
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

    // A yes/no flag item: (keyword) or (keyword yes) is set, (keyword no) is not.
    static bool flag_value(const SNode* f) {
        if (!f) return false;
        return f->size() < 2 || f->items[1].is_list || f->items[1].atom != "no";
    }

public:
    // Read a top-level zone's non-fill properties against an existing board's net table and layers.
    // Returns false if a net is missing or would emit a loader note (caller falls back to Loader).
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
                    if (is_unsigned_int(a.atom)) return false;  // emits a note in Loader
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
        if (const SNode* l = n.find("layer")) z.layers = layer_mask_of(b, l);
        if (const SNode* l = n.find("layers")) z.layers |= layer_mask_of(b, l);
        if (const SNode* nm = n.find("name"); nm && nm->size() > 1 && !nm->items[1].is_list) z.name = nm->items[1].atom;
        if (const SNode* pr = n.find("priority"); pr && pr->size() > 1)
            z.priority = static_cast<int>(std::clamp(pr->number_at(1), -1e9, 1e9));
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
        long ver = 0;
        if (!b.version.empty()) {
            double v = 0;
            if (parse_number(b.version, v)) ver = static_cast<long>(std::clamp(v, 0.0, 1e9));
        }
        const SNode* thickness = n.find("filled_areas_thickness");
        const SNode* min_width = n.find("min_thickness");
        z.thick_outline = ver < 20250210 && !z.rule_area && !(thickness && !flag_value(thickness)) && !(min_width && size_of(*min_width) == 0);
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
    // The copper layers a (layers ...) list names, as a bit mask over Board::copper_layers.
    std::uint64_t layer_mask(const SNode* layers) const { return layer_mask_of(b_, layers); }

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
                    b_.incomplete_geometry = true;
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
                const auto& pts = req(c, "pts").items;
                p.pts.reserve(pts.size());
                for (const auto& q : pts) {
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
        if (!fields.net.empty()) {
            const auto start = text_.data() + n.raw_begin;
            const int line = n.line + static_cast<int>(std::count(start, fields.net.data(), '\n'));
            pad.net = net_value(std::string(fields.net), fields.quoted_net, line);
        }
        pad.free = fields.pin == "free";
        pad.uuid = fields.value;
        pad.line = n.line;
        if (!usable) return;
        PadGeom g;
        g.shape = shape_kind(std::string(fields.shape), n.line);
        g.size = fields.size;
        g.rratio = std::clamp(fields.ratio, 0.0, 0.5);
        finish_pad(n, fp, pad, g);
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
        pad.uuid = uuid_of(n);
        pad.line = n.line;
        if (!usable) return;

        finish_pad(n, fp, pad, g);
    }

    void finish_pad(const SNode& n, Footprint& fp, Pad& pad, const PadGeom& g) {
        // Copper: the main shape on every layer, or a padstack's per-layer shapes.
        auto add_copper = [&](const PadGeom& pg) {
            pad.copper.push_back(build_pad_copper(pg, pad.at, pad.angle));
            if (pad.copper.back().large_arc) note_large_arc(n);
        };
        if (const SNode* ps = n.find("padstack")) {
            std::vector<PadGeom> geoms{g};
            read_padstack(*ps, g, geoms, pad);
            pad.copper.reserve(geoms.size());
            for (const auto& pg : geoms) add_copper(pg);
        } else {
            add_copper(g);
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
        pad.layer_shape.resize(entry.size());
        // Each entry is an index into geoms, thus 0 to 254.
        std::transform(entry.begin(), entry.end(), pad.layer_shape.begin(), [](int e) { return static_cast<std::uint8_t>(e); });
    }

    // ---- zones ----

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

    struct FillPoints {
        int layer = -1;
        std::vector<Vec> ring;
        std::optional<ZoneFill> reused;
    };

    FillPoints read_fill(const SNode& c, int default_layer = -1, int old_zi = -1) const {
        FillPoints points;
        parse_fill_ring(b_, text_, c, points.layer, points.ring, default_layer);
        if (points.layer < 0 || points.ring.size() < 3) return points;
        if (old_zi >= 0 && prev_board_ && prev_hashes_) {
            const auto h = hash_single_ring(points.layer, points.ring);
            const auto zi = static_cast<std::size_t>(old_zi);
            const auto& old_fills = prev_board_->zones[zi].fills;
            const auto& old_h = (*prev_hashes_)[zi];
            for (std::size_t fi = 0; fi < old_fills.size(); ++fi)
                if (old_h[fi] == h && same_single_ring(points.layer, points.ring, old_fills[fi])) {
                    points.reused = old_fills[fi];
                    points.ring.clear();
                    return points;
                }
        }
        return points;
    }

    struct PendingFill {
        const SNode* node;
        int default_layer = -1;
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
        StageTimer timer(times_, Stage::ReadFills);
        init_prev_zones();
        for (const auto& zone : root.items) {
            if (!zone.is_list || zone.head() != "zone") continue;
            std::uint64_t zl = 0;
            if (const SNode* l = zone.find("layer")) zl = layer_mask(l);
            if (const SNode* l = zone.find("layers")) zl |= layer_mask(l);
            const int fallback = zl ? static_cast<int>(std::countr_zero(zl)) : -1;
            int old_zi = -1;
            if (!prev_zone_index_.empty()) {
                const auto id = uuid_of(zone);
                auto it = prev_zone_index_.find(id);
                if (it != prev_zone_index_.end()) old_zi = static_cast<int>(it->second);
            }
            for (const auto& c : zone.items)
                if (c.skipped && c.head() == "filled_polygon") fills_.push_back({&c, fallback, old_zi, {}, {}});
        }
        if (fills_.size() < 2) {
            fills_.clear();
            return;
        }
        for_fills(fills_.size(), threads, [&](std::size_t i) {
            auto& job = fills_[i];
            try {
                job.fill = read_fill(*job.node, job.default_layer, job.old_zi);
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
        if (const SNode* l = n.find("layer")) z.layers = layer_mask(l);
        if (const SNode* l = n.find("layers")) z.layers |= layer_mask(l);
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
        init_prev_zones();
        int old_zi = -1;
        if (footprint < 0 && !prev_zone_index_.empty()) {
            auto it = prev_zone_index_.find(z.uuid);
            if (it != prev_zone_index_.end()) old_zi = static_cast<int>(it->second);
        }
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
                points = read_fill(c, fallback, old_zi);
            }
            if (points.reused) {
                z.fills.push_back(std::move(*points.reused));
                continue;
            }
            if (points.layer < 0 || points.ring.size() < 3) continue;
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
        if (const SNode* tr = n.find("transform")) {
            if (const SNode* t = tr->find("translate")) fp.at = point(*t);
            if (const SNode* r = tr->find("rotate")) fp.angle = r->number_at(1);
            if (const SNode* sc = tr->find("scale"); sc && sc->size() > 2 && (sc->number_at(1) != 1 || sc->number_at(2) != 1)) {
                notes_.add("scaled footprint not read (its pads and graphics are not checked)", n.line);
                usable = false;
            }
        }
        if (version_ >= 20260616) notes_.add("footprints in a board file newer than KiCad 10 read as KiCad 10 writes them", n.line);
        if (const SNode* l = n.find("layer")) {
            if (l->skipped) fp.back = direct(*l).value == "B.Cu";
            else if (l->size() > 1) fp.back = l->atom_at(1) == "B.Cu";
        }
        if (const SNode* c = n.find("clearance")) {
            double v = size_of(*c);
            if (!(version_ <= 20240201 && v == 0)) fp.clearance = v;
        }
        if (const SNode* z = n.find("zone_connect")) fp.zone_connect = zone_connection(*z);
        if (const SNode* a = n.find("attr"))
            for (std::size_t i = 1; i < a->size(); ++i)
                if (!a->items[i].is_list) fp.attributes.push_back(a->items[i].atom);
        if (const SNode* g = n.find("net_tie_pad_groups")) {
            // KiCad: comma-separated pad numbers, backslash escapes, whitespace trimmed.
            for (std::size_t i = 1; i < g->size(); ++i) {
                if (g->items[i].is_list) continue;
                std::vector<std::string> group;
                std::string cur;
                auto flush = [&] {
                    auto b = cur.find_first_not_of(" \t\r\n"), e = cur.find_last_not_of(" \t\r\n");
                    if (b != std::string::npos) group.push_back(cur.substr(b, e - b + 1));
                    cur.clear();
                };
                bool esc = false;
                for (char ch : g->items[i].atom) {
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
        Placement place{fp.at, fp.angle};
        const int index = static_cast<int>(b_.footprints.size());
        fp.first_pad = static_cast<int>(b_.pads.size());
        int copper_graphics = 0, copper_text = 0;
        for (const auto& c : n.items) {
            if (!c.is_list || (c.skipped && c.head() != "pad")) continue;
            const std::string& h = c.head();
            if (h == "property" || h == "fp_text") {
                bool ref = c.size() > 2 && !c.items[1].is_list &&
                           ((h == "property" && c.items[1].atom == "Reference") || (h == "fp_text" && c.items[1].atom == "reference"));
                if (ref && !c.items[2].is_list) fp.reference = c.items[2].atom;
                // Before KiCad 8 the sheet of a footprint was a property.
                if (version_ < 20230620 && h == "property" && c.size() > 2 && !c.items[1].is_list && !c.items[2].is_list &&
                    (c.items[1].atom == "Sheetname" || c.items[1].atom == "Sheet name"))
                    fp.sheet = c.items[2].atom;
                if (const SNode* l = c.find("layer"); l && l->size() > 1 && b_.copper_index(l->atom_at(1)) >= 0) {
                    ++copper_text;
                    if (!hidden(c)) ++b_.unread_copper;
                }
            } else if (h == "sheetname") {
                if (c.size() > 1 && !c.items[1].is_list) fp.sheet = c.items[1].atom;
            } else if (h == "group") {
                read_group(c, index);
            } else if (h == "pad") {
                read_pad(c, fp, place, index, usable);
            } else if (h == "zone") {
                // Files before KiCad 11 keep a footprint's zone in board coordinates.
                if (usable) read_zone(c, index, version_ < 20260616 ? Placement{} : place);
            } else if (h.rfind("fp_", 0) == 0 && usable) {
                const SNode* l = c.find("layer");
                const std::string_view layer = l && l->size() > 1 ? std::string_view(l->atom_at(1)) : std::string_view();
                if (layer == "Edge.Cuts") {
                    edge_footprint_ = index;
                    add_outline(c, place);
                    edge_footprint_ = -1;
                } else if (layer == "F.CrtYd" || layer == "B.CrtYd") {
                    FpGraphic g = fp_graphic(c, place);
                    if (!g.kind.empty()) fp.courtyard[layer == "B.CrtYd" ? 1 : 0].push_back(std::move(g));
                } else if (b_.copper_index(layer) >= 0) {
                    ++copper_graphics;
                }
            }
        }
        // Before KiCad 7, a net tie was a footprint whose keywords began "net tie": all its pads.
        if (version_ <= 20220815 && fp.net_tie_groups.empty())
            if (const SNode* t = n.find("tags"); t && t->size() > 1 && !t->items[1].is_list && t->items[1].atom.rfind("net tie", 0) == 0) {
                std::vector<std::string> group;
                for (int i = fp.first_pad; i < fp.first_pad + fp.pad_count; ++i) group.push_back(b_.pads[static_cast<std::size_t>(i)].number);
                if (!group.empty()) fp.net_tie_groups.push_back(std::move(group));
            }
        b_.unread_copper += static_cast<std::size_t>(copper_graphics);
        if (copper_graphics) notes_.add("footprint graphics on copper layers not checked yet", n.line);
        if (copper_text) notes_.add("footprint text on copper layers not checked yet", n.line);
        b_.footprints.push_back(std::move(fp));
    }
};

}  // namespace

namespace {
// Top-level items the loader reads (text, dimensions and curves only to know of those on
// copper layers); everything else is only scanned past.
bool keep_item(std::string_view kw) {
    static constexpr std::string_view kKeep[] = {"version", "general", "layers",  "net",     "segment",   "arc",    "via",
                                                 "gr_line", "gr_arc",  "gr_circle", "gr_rect", "gr_poly", "footprint", "module", "zone",
                                                 "gr_curve", "gr_text", "gr_text_box", "dimension", "group", "generated", "setup"};
    for (auto k : kKeep)
        if (kw == k) return true;
    return false;
}

bool contains(std::string_view raw, std::string_view what) { return raw.find(what) != std::string_view::npos; }

// Inside a footprint: what the loader reads. Silkscreen and fab graphics (most of a large
// board file), 3D models and text are only scanned past; graphics are kept when they are on
// a layer that matters (courtyard, outline, copper), text when it is the reference or on copper.
bool keep_in_footprint(std::string_view kw, std::string_view raw) {
    static constexpr std::string_view kKeep[] = {"at",    "transform",  "layer", "uuid", "tstamp", "attr", "pad",
                                                 "clearance", "zone_connect", "net_tie_pad_groups", "tags", "zone", "group", "sheetname"};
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
    if (kw == "property" || kw == "fp_text")
        return contains(raw.substr(0, 40), "\"Reference\"") || contains(raw.substr(0, 40), "reference") || contains(raw, ".Cu\"") ||
               contains(raw.substr(0, 40), "\"Sheetname\"") || contains(raw.substr(0, 40), "\"Sheet name\"");
    return false;
}

bool keep_nested(std::string_view parent, std::string_view kw, std::string_view raw) {
    if (parent == "zone") return kw != "filled_polygon" && kw != "fill_segments";  // fills: read from the text
    if (kw == "pad") return !SimpleFields(raw).pad();
    if (kw == "at" || kw == "layer" || kw == "uuid") return !SimpleFields(raw).header(kw);
    return keep_in_footprint(kw, raw);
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

ParseFilter board_filter() {
    ParseFilter filter;
    filter.top = keep_item;
    filter.parents[0] = "footprint";
    filter.parents[1] = "zone";
    filter.nested = keep_nested;
    return filter;
}

Board read_impl(std::string_view text, StageTimes* times, unsigned threads, std::optional<FileText>* file) {
    const auto filter = board_filter();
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
        b.zones[job.zone].fills[job.fill].poly = Polygon(std::move(rings));
    });
    return b;
}
}  // namespace

Board read_board(std::string_view text, StageTimes* times, unsigned threads) {
    return read_impl(text, times, threads, nullptr);
}

namespace {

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

// A pad edit invalidates the whole footprint. Other pads in it can
// contribute to the same annular ring or net tie.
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
        if (old_z.uuid.empty()) return false;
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

// Update modified top-level zones in place on the existing Board (reusing unchanged island
// polygons and PolyIndex structures, and updating shifted item line numbers without rebuilding
// footprints, tracks, vias or groups). Returns false to fall back to Loader.
bool try_update_zones_in_place(Board& board, std::vector<std::vector<std::uint64_t>>& fill_hashes,
                               const std::map<std::string, std::string>& net_table, const SNode& old_root,
                               const SNode& new_root, std::string_view old_text, std::string_view new_text,
                               const std::vector<scan::Element>& old_elems, const std::vector<scan::Element>& new_elems,
                               const std::vector<std::size_t>& changed_slots, unsigned threads, StageTimes* times,
                               Edits& edits) {
    // Check whether line numbers shifted, and verify every shifted element begins on a fresh line.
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

    // Build lookup maps for net names and unique top-level zone UUIDs.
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
        std::vector<int> raw_match;  // old fill index matched by raw bytes, or -1
        std::vector<char> old_used;
        std::vector<ZoneFill> fills;
        std::vector<std::uint64_t> hashes;
        IndexMap fill_map;
    };
    std::vector<ZoneWork> jobs;
    jobs.reserve(changed_slots.size());
    std::unordered_set<std::size_t> touched_zones;

    // Validate every changed slot and read non-fill zone metadata before touching `board`.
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
        if (from.find("fill_segments")) return false;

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

    // Stage 1: match unchanged filled_polygon children by raw slice without parsing coordinates.
    struct PendingRing {
        std::size_t job_idx = 0;
        std::size_t fill_pos = 0;
        const SNode* node = nullptr;
        int layer = -1;
        std::vector<Vec> ring;
        std::exception_ptr error;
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
                if (!matched) pending.push_back({ji, pos, c, -1, {}, {}});
            }
        }

        // Stage 2: parse raw-mismatched filled_polygons to (layer, ring) in parallel.
        if (pending.size() >= 2 && threads > 1) {
            std::atomic<std::size_t> next_p{0};
            run_parallel(static_cast<unsigned>(std::min<std::size_t>(threads, pending.size())), [&](unsigned) {
                for (;;) {
                    const auto idx = next_p.fetch_add(1, std::memory_order_relaxed);
                    if (idx >= pending.size()) break;
                    auto& p = pending[idx];
                    try {
                        parse_fill_ring(board, new_text, *p.node, p.layer, p.ring);
                    } catch (const ParseError&) {
                        p.error = std::current_exception();
                    }
                }
            });
        } else {
            for (auto& p : pending) parse_fill_ring(board, new_text, *p.node, p.layer, p.ring);
        }
        for (const auto& p : pending)
            if (p.error) std::rethrow_exception(p.error);

        // Stage 3: match parsed rings against unused old islands by exact geometry hash, and
        // collect genuinely new/changed islands for Polygon construction.
        struct NewPoly {
            std::size_t job_idx = 0;
            std::size_t out_idx = 0;
            int layer = -1;
            std::vector<Vec> ring;
            ZoneFill built;
        };
        std::vector<NewPoly> to_build;
        // Group pending indices per job in file order.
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

            // If `filled` changed and both old and new have non-empty fills, fall back cleanly.
            if (old_z.filled != job.meta.filled && !old_z.fills.empty() && !job.fills.empty()) return false;

            job.fill_map.next.assign(old_z.fills.size(), -1);
            job.fill_map.prev.assign(job.fills.size(), -1);
            for (std::size_t nf = 0; nf < out_old_fi.size(); ++nf)
                if (out_old_fi[nf] >= 0) job.fill_map.link(static_cast<std::size_t>(out_old_fi[nf]), nf);
        }

        // Stage 4: construct Polygon (with PolyIndex) ONLY for genuinely changed/added islands.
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

    // Check unfilled note precondition before mutating `board`.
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

    // Commit in-place updates (no-throw from here).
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
        for (auto& z : board.zones) shift_line(z.line);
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

// A segment with the same UUID, net field and line cannot change the
// net table, groups or notes if it stays on copper. Keep the built board.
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
    const int layer = board.copper_index(req(to, "layer").atom_at(1));
    if (layer < 0 || board.copper_index(req(from, "layer").atom_at(1)) < 0) return false;
    const Vec a = point(req(to, "start"));
    const Vec b = point(req(to, "end"));
    const double width = size_of(req(to, "width"));
    t->a = a;
    t->b = b;
    t->width = width;
    t->layer = layer;
    edits.tracks = identity(tracks.size());
    edits.tracks.invalidate(static_cast<std::size_t>(t - tracks.begin()));
    edits.vias = identity(board.vias.size());
    edits.pads = identity(board.pads.size());
    identity_zones(board, edits);
    return true;
}

}  // namespace

Edits BoardSession::read(std::string_view input, StageTimes* times, unsigned threads) {
    Edits edits;
    if (!elements.empty() && input == text) {
        edits.tracks = identity(board.tracks.size());
        edits.vias = identity(board.vias.size());
        edits.pads = identity(board.pads.size());
        identity_zones(board, edits);
        edits.local = true;
        return edits;
    }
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
        text.assign(input);
        return Edits{};
    };
    if (!top) return plain();
    StageTimer parse_time(times, Stage::Parse);
    auto slice = [](std::string_view s, const scan::Element& e) { return s.substr(e.begin, e.end - e.begin); };
    auto& parts = top->elements;
    const auto filter = board_filter();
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
                if (i < elements.size() && hashes[i] == key && slice(text, elements[i]) == raw) same_slot[i] = 1;
            }
        });
    } else {
        for (std::size_t i = 0; i < parts.size(); ++i) {
            const auto raw = slice(input, parts[i]);
            const auto key = keys[i] = std::hash<std::string_view>{}(raw);
            if (i < elements.size() && hashes[i] == key && slice(text, elements[i]) == raw) same_slot[i] = 1;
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
                    return k < elements.size() && !used[k] && hashes[k] == key && slice(text, elements[k]) == raw;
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
            if (local) mark(root.items[i], text, true);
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
               try_update_zones_in_place(board, fill_hashes, net_table, root, next, text, input, elements, parts, to_parse,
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
                fresh.zones[job.zone].fills[job.fill].poly = Polygon(std::move(rings));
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
    if (input.size() > text.capacity()) text.reserve(input.size() + 4096);
    text.assign(input);
    elements = std::move(parts);
    hashes = std::move(keys);
    build.stop();
    if (times) (*times)[Stage::BuildBoard] -= (*times)[Stage::ReadFills] - fills;
    return edits;
}

Board load_board(const std::filesystem::path& path, StageTimes* times, unsigned threads) {
    StageTimer map(times, Stage::MapFile);
    std::optional<FileText> file(std::in_place, path);
    map.stop();
    return read_impl(file->view(), times, threads, &file);
}

}  // namespace hd
