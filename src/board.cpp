// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/board.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <utility>

#include "hd/rules.hpp"
#include "hd/sexpr.hpp"

namespace hd {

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

bool is_unsigned_int(const std::string& s) {
    return !s.empty() && s.size() < 10 &&
           std::all_of(s.begin(), s.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); });
}

class Loader {
public:
    explicit Loader(Board& b) : b_(b) {}

    void load(const SNode& root) {
        if (root.head() != "kicad_pcb") throw ParseError("not a KiCad board (expected 'kicad_pcb')", root.line);
        if (const SNode* v = root.find("version")) b_.version = v->atom_at(1);
        read_layers(root);
        for (const SNode* n : root.find_all("net")) {
            if (n->size() >= 3) net_table_[n->atom_at(1)] = n->atom_at(2);
        }
        b_.net_id("");
        for (const auto& c : root.items) {
            if (!c.is_list) continue;
            const std::string& h = c.head();
            if (h == "segment") read_segment(c);
            else if (h == "arc") read_arc(c);
            else if (h == "via") read_via(c);
            else if (h == "gr_line" || h == "gr_arc" || h == "gr_circle" || h == "gr_rect" || h == "gr_poly") read_graphic(c);
            else if (h == "footprint" || h == "module") read_footprint(c);
            else if (h == "zone") ++b_.zones;
        }
        if (b_.footprints)
            b_.notes.push_back(std::to_string(b_.footprints) + " footprints not checked yet (pads, footprint copper and outline graphics)");
        if (b_.zones) b_.notes.push_back(std::to_string(b_.zones) + " zones not checked yet (copper pours and rule areas)");
        notes_.flush(b_.notes);
    }

private:
    Board& b_;
    Notes notes_;
    std::map<std::string, std::string> net_table_;
    int next_edge_item_ = 0;

    void read_layers(const SNode& root) {
        std::vector<std::tuple<int, std::string, std::string>> cu;
        if (const SNode* layers = root.find("layers")) {
            for (const auto& l : layers->items) {
                if (!l.is_list || l.size() < 2) continue;
                const std::string& name = l.atom_at(1);
                int key = 0;
                std::string user = l.size() > 3 && !l.items[3].is_list ? l.items[3].atom : std::string();
                if (copper_order_key(name, key)) cu.emplace_back(key, name, user);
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

    void read_arc(const SNode& n) {
        Track t;
        t.arc = true;
        t.a = point(req(n, "start"));
        Vec m = point(req(n, "mid"));
        t.b = point(req(n, "end"));
        t.curved = make_arc(t.a, m, t.b, t.geom);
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
        v.uuid = uuid_of(n);
        v.line = n.line;
        b_.vias.push_back(std::move(v));
    }

    void add_edge(const SNode& n, int item, Vec a, Vec b, const Arc* arc = nullptr) {
        EdgeSeg e;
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

    // An outline arc, or the straight segment start-end if its points are collinear.
    void add_edge_arc(const SNode& n, int item, Vec s, Vec m, Vec e) {
        Arc a;
        if (make_arc(s, m, e, a)) add_edge(n, item, s, e, &a);
        else add_edge(n, item, s, e);
    }

    void read_graphic(const SNode& n) {
        const SNode* layer = n.find("layer");
        if (!layer || layer->atom_at(1) != "Edge.Cuts") return;
        const std::string& h = n.head();
        int item = next_edge_item_;
        if (h == "gr_line") {
            add_edge(n, item, point(req(n, "start")), point(req(n, "end")));
        } else if (h == "gr_arc") {
            if (!n.find("mid")) {
                notes_.add("outline arc in the pre-KiCad-6 format (no mid point) skipped", n.line);
                return;
            }
            add_edge_arc(n, item, point(req(n, "start")), point(req(n, "mid")), point(req(n, "end")));
        } else if (h == "gr_circle") {
            Vec c = point(req(n, "center"));
            Arc a = full_circle(c, length(point(req(n, "end")) - c));
            add_edge(n, item, a.s, a.e, &a);
        } else if (h == "gr_rect") {
            Vec a = point(req(n, "start")), b = point(req(n, "end"));
            Vec pts[] = {a, {b.x, a.y}, b, {a.x, b.y}, a};
            for (int i = 0; i < 4; ++i) add_edge(n, item, pts[i], pts[i + 1]);
        } else {  // gr_poly: straight runs between points, arcs where given; closed
            Vec first{}, last{};
            bool any = false;
            int pieces = 0;
            for (const auto& p : req(n, "pts").items) {
                if (!p.is_list) continue;
                if (p.head() == "xy") {
                    Vec v = point(p);
                    if (any) {
                        add_edge(n, item, last, v);
                        ++pieces;
                    } else {
                        first = v;
                    }
                    last = v;
                    any = true;
                } else if (p.head() == "arc") {
                    Vec s = point(req(p, "start")), m = point(req(p, "mid")), e = point(req(p, "end"));
                    if (!any) first = s;
                    else if (last.x != s.x || last.y != s.y) add_edge(n, item, last, s);
                    add_edge_arc(n, item, s, m, e);
                    ++pieces;
                    last = e;
                    any = true;
                }
            }
            if (pieces > 0 && (last.x != first.x || last.y != first.y)) add_edge(n, item, last, first);
        }
        ++next_edge_item_;
        ++b_.edge_items;
    }

    void read_footprint(const SNode&) { ++b_.footprints; }
};

}  // namespace

namespace {
// Top-level items the loader reads; everything else (footprints, zones, text, ...) is only
// scanned past, which is most of a large board file.
bool keep_item(std::string_view kw) {
    static constexpr std::string_view kKeep[] = {"version", "layers", "net", "segment", "arc", "via",
                                                 "gr_line", "gr_arc", "gr_circle", "gr_rect", "gr_poly"};
    for (auto k : kKeep)
        if (kw == k) return true;
    return false;
}
}  // namespace

Board read_board(std::string_view text) {
    SNode root = parse_sexpr(text, keep_item);
    Board b;
    Loader(b).load(root);
    return b;
}

Board load_board(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) throw std::runtime_error("cannot open " + path.string());
    std::string text(static_cast<std::size_t>(std::max<std::streamoff>(f.tellg(), 0)), '\0');
    f.seekg(0);
    if (!f.read(text.data(), static_cast<std::streamsize>(text.size()))) throw std::runtime_error("cannot read " + path.string());
    return read_board(text);
}

}  // namespace hd
