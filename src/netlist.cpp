// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/netlist.hpp"

#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <unordered_map>

#include "hd/sexpr.hpp"

namespace hd {

namespace {

bool keep_section(std::string_view kw) { return kw == "components" || kw == "libparts" || kw == "nets"; }

// The text of the last child list `key`, as KiCad's parser keeps the last one it reads.
const std::string* text_of(const SNode& n, std::string_view key) {
    const std::string* out = nullptr;
    for (const auto& c : n.items)
        if (c.is_list && c.head() == key) out = &c.atom_at(1);
    return out;
}

const std::string& need(const SNode& n, std::string_view key) {
    const std::string* s = text_of(n, key);
    if (!s) throw ParseError("'" + n.head() + "' is missing (" + std::string(key) + ")", n.line);
    return *s;
}

// Reads the sections in file order, as KICAD_NETLIST_PARSER does: a symbol's footprint filters
// and a net's pins go to the components read before them.
class Reader {
public:
    Netlist read(const SNode& root) {
        if (root.head() != "export") throw ParseError("not a KiCad netlist (expected 'export')", root.line);
        bool components = false, nets = false;
        for (const auto& c : root.items) {
            if (!c.is_list) continue;
            if (c.head() == "components") {
                components = true;
                for (const SNode* n : c.find_all("comp")) read_component(*n);
            } else if (c.head() == "libparts") {
                for (const SNode* n : c.find_all("libpart")) read_libpart(*n);
            } else if (c.head() == "nets") {
                nets = true;
                for (const SNode* n : c.find_all("net")) read_net(*n);
            }
        }
        if (!components) throw ParseError("the netlist has no (components)", root.line);
        if (!nets) throw ParseError("the netlist has no (nets)", root.line);
        return std::move(out_);
    }

private:
    Netlist out_;
    std::unordered_map<std::string, std::size_t> by_reference_;  // the first component of each
    std::map<std::pair<std::string, std::string>, std::vector<std::size_t>> by_symbol_;

    void read_component(const SNode& n) {
        NetlistComponent c;
        c.reference = need(n, "ref");
        if (const auto* v = text_of(n, "value")) c.value = *v;
        if (const auto* f = text_of(n, "footprint"); f && !parse_lib_id(*f, c.footprint))
            throw ParseError("invalid footprint id '" + *f + "'", n.line);
        for (const auto& s : n.items) {
            if (!s.is_list) continue;
            if (s.head() == "libsource") {
                if (const auto* v = text_of(s, "lib")) c.library = *v;
                if (const auto* v = text_of(s, "part")) c.part = *v;
            } else if (s.head() == "property") {
                const std::string& name = need(s, "name");
                if (name == "dnp") c.dnp = true;
                if (name == "exclude_from_bom") c.exclude_from_bom = true;
            } else if (s.head() == "fields") {
                read_fields(s, c);
            }
        }
        by_reference_.emplace(c.reference, out_.components.size());
        by_symbol_[{c.library, c.part}].push_back(out_.components.size());
        out_.components.push_back(std::move(c));
    }

    // (fields (field (name "MPN") "text") ...): a field without a text is empty.
    static void read_fields(const SNode& fields, NetlistComponent& c) {
        std::unordered_map<std::string, std::size_t> index;
        for (std::size_t i = 0; i < c.fields.size(); ++i) index.emplace(c.fields[i].first, i);
        for (const SNode* f : fields.find_all("field")) {
            const std::string& name = need(*f, "name");
            if (name.empty()) continue;
            std::string text;
            for (const auto& a : f->items)
                if (!a.is_list && a.quoted) text = a.atom;
            // KiCad's ordered map: a name keeps its first place and gets its last text.
            const auto [it, added] = index.emplace(name, c.fields.size());
            if (added) c.fields.emplace_back(name, std::move(text));
            else c.fields[it->second].second = std::move(text);
        }
    }

    void read_libpart(const SNode& n) {
        std::string library, part;
        if (const auto* v = text_of(n, "lib")) library = *v;
        if (const auto* v = text_of(n, "part")) part = *v;
        std::vector<std::string> filters, names{part};
        for (const auto& s : n.items) {
            if (!s.is_list) continue;
            if (s.head() == "footprints") {
                for (const SNode* fp : s.find_all("fp"))
                    if (fp->size() > 1) filters.push_back(fp->atom_at(1));  // KiCad writes an empty (fp) too
            } else if (s.head() == "aliases") {
                for (const SNode* a : s.find_all("alias")) names.push_back(a->atom_at(1));
            }
        }
        for (const auto& name : names) {
            const auto it = by_symbol_.find({library, name});
            if (it == by_symbol_.end()) continue;
            for (std::size_t i : it->second) out_.components[i].filters = filters;
        }
    }

    void read_net(const SNode& n) {
        const std::string& code = need(n, "code");
        const long number = std::strtol(code.c_str(), nullptr, 10);
        std::string name;
        if (const auto* v = text_of(n, "name")) name = *v;
        if (name.empty()) name = "N-00000" + code;
        for (const SNode* node : n.find_all("node")) {
            const std::string& ref = need(*node, "ref");
            const std::string& pin = need(*node, "pin");
            const auto it = by_reference_.find(ref);
            // A symbol that is not on the board has pins here and no component. KiCad ignores
            // the pins of net 0.
            if (it != by_reference_.end() && number >= 1) out_.components[it->second].pins.push_back({pin, name});
        }
    }
};

}  // namespace

Netlist read_netlist(std::string_view text) { return Reader().read(parse_sexpr(text, keep_section)); }

Netlist load_netlist(const std::filesystem::path& path) {
    std::error_code ec;
    std::ifstream f(path, std::ios::binary);
    if (!f || !std::filesystem::is_regular_file(path, ec)) throw std::runtime_error("cannot read " + path.string());
    std::ostringstream text;
    text << f.rdbuf();
    if (!f || !text) throw std::runtime_error("cannot read " + path.string());
    return read_netlist(text.str());
}

}  // namespace hd
