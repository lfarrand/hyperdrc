// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "schematic_parity.hpp"

#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "hd/sexpr.hpp"

namespace hd {

namespace {

bool starts_with(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

// wxJoin with a space: a space inside an entry, and a backslash at its end, get a backslash.
std::string join_filters(const std::vector<std::string>& filters) {
    std::string out;
    for (std::size_t i = 0; i < filters.size(); ++i) {
        if (i) {
            if (!out.empty() && out.back() == '\\') out += '\\';
            out += ' ';
        }
        for (char c : filters[i]) {
            if (c == ' ') out += '\\';
            out += c;
        }
    }
    return out;
}

// The pin of a component that a pad number belongs to (COMPONENT::GetNet): the first one with
// that number, or with a stacked pin number that includes it.
class PinIndex {
public:
    explicit PinIndex(const NetlistComponent& c) : c_(c) {
        for (std::size_t i = 0; i < c.pins.size(); ++i) {
            exact_.emplace(c.pins[i].number, i);
            if (PinNumbers p(c.pins[i].number); p.stacked()) stacked_.emplace_back(i, std::move(p));
        }
    }
    const NetlistPin* find(const std::string& number) const {
        const auto it = exact_.find(number);
        const std::size_t exact = it == exact_.end() ? c_.pins.size() : it->second;
        for (const auto& [i, p] : stacked_) {
            if (i >= exact) break;
            if (p.contains(number)) return &c_.pins[i];
        }
        return exact < c_.pins.size() ? &c_.pins[exact] : nullptr;
    }

private:
    const NetlistComponent& c_;
    std::unordered_map<std::string_view, std::size_t> exact_;
    std::vector<std::pair<std::size_t, PinNumbers>> stacked_;
};

class Parity {
public:
    Parity(const Board& b, const Netlist& n, std::vector<Violation>& out) : b_(b), n_(n), out_(out) {
        // Files before 2021-06-06 have the old notation for overbars, which KiCad converts.
        double version = 0;
        old_overbars_ = !parse_number(b.version, version) || version < 20210606;
    }

    std::size_t run() {
        duplicates();
        std::unordered_map<std::string_view, std::size_t> by_reference;
        for (std::size_t i = 0; i < b_.footprints.size(); ++i) by_reference.emplace(b_.footprints[i].reference, i);
        std::unordered_set<std::string_view> in_schematic;
        for (const auto& c : n_.components) {
            in_schematic.insert(c.reference);
            const auto it = by_reference.find(c.reference);
            if (it == by_reference.end()) {
                Violation v;
                v.type = vt::kMissingFootprint;
                v.message = "Missing footprint " + c.reference + " (" + c.value + ")";
                out_.push_back(std::move(v));
                continue;
            }
            symbol(it->second, c);
            fields(it->second, c);
            nets(it->second, c);
        }
        for (std::size_t i = 0; i < b_.footprints.size(); ++i) {
            const Footprint& f = b_.footprints[i];
            if (!f.has_attribute("board_only") && !in_schematic.count(f.reference)) add(vt::kExtraFootprint, i, "Extra footprint");
        }
        return unchecked_;
    }

private:
    const Board& b_;
    const Netlist& n_;
    std::vector<Violation>& out_;
    bool old_overbars_ = false;
    std::size_t unchecked_ = 0;

    Violation& add(const char* type, std::size_t footprint, std::string message) {
        Violation v;
        v.type = type;
        v.message = std::move(message);
        v.pos = b_.footprints[footprint].at;
        v.items = {{ItemKind::Footprint, static_cast<int>(footprint)}};
        out_.push_back(std::move(v));
        return out_.back();
    }

    // Two footprints with one reference, upper and lower case alike. A footprint that is only on
    // the board is never the second one, but it can be the first.
    void duplicates() {
        std::map<std::u32string, std::size_t> first;
        for (std::size_t i = 0; i < b_.footprints.size(); ++i) {
            const auto [it, added] = first.emplace(wx_lower(b_.footprints[i].reference), i);
            if (added || b_.footprints[i].has_attribute("board_only")) continue;
            add(vt::kDuplicateFootprints, i, "Duplicate footprints").items.push_back({ItemKind::Footprint, static_cast<int>(it->second)});
        }
    }

    // The value, the footprint, its filters and the attributes against the symbol.
    void symbol(std::size_t index, const NetlistComponent& c) {
        const Footprint& f = b_.footprints[index];
        // KiCad gives this message three texts for two places: it shows the reference and the
        // footprint's value, not the two values.
        const std::string value(f.field("Value"));
        if (c.value != value)
            add(vt::kSymbolMismatch, index, "Value (" + f.reference + ") doesn't match symbol value (" + value + ")");

        LibId id;
        parse_lib_id(f.lib_id, id);  // KiCad doesn't open a board with an id it rejects
        const std::string name = id.format();
        if (const std::string want = c.footprint.format(); want != name)
            add(vt::kSymbolMismatch, index, name + " doesn't match footprint given by symbol (" + want + ")");

        if (!c.filters.empty()) {
            const std::u32string full = wx_lower(name), item = wx_lower(id.item);
            bool found = false;
            for (const auto& filter : c.filters) {
                const std::u32string mask = wx_lower(filter);
                found = found || wx_matches(mask.find(U':') == std::u32string::npos ? item : full, mask);
            }
            if (!found) add(vt::kFiltersMismatch, index, name + " doesn't match symbol's footprint filters (" + join_filters(c.filters) + ")");
        }

        const std::string attributes = "Footprint attributes don't match symbol: ";
        if (c.dnp != f.has_attribute("dnp")) add(vt::kSymbolMismatch, index, attributes + "'Do not populate' settings differ");
        // "virtual" is what files before 2020-08-26 say for a footprint that is not in the BOM.
        if (c.exclude_from_bom != (f.has_attribute("exclude_from_bom") || f.has_attribute("virtual")))
            add(vt::kSymbolMismatch, index, attributes + "'Exclude from bill of materials' settings differ");
    }

    // The symbol's own fields: the first that the footprint doesn't have, or has another text for.
    void fields(std::size_t index, const NetlistComponent& c) {
        const Footprint& f = b_.footprints[index];
        auto blank = [](const std::string& s) { return s.empty() || s == "~"; };
        for (const auto& [name, text] : c.fields) {
            if (name == "Reference" || name == "Value" || name == "Footprint" || name == "Component Class") continue;
            const FootprintField* field = f.find_field(name);
            if (!field) {
                add(vt::kFieldMismatch, index, "Missing symbol field '" + name + "' in footprint");
                return;
            }
            if (field->text == text || (name == "Datasheet" && blank(field->text) && blank(text))) continue;
            add(vt::kFieldMismatch, index, "Field '" + name + "' differs (PCB: '" + field->text + "', Schematic: '" + text + "')");
            return;
        }
    }

    void nets(std::size_t index, const NetlistComponent& c) {
        const Footprint& f = b_.footprints[index];
        if (!f.pads_read) {
            ++unchecked_;
            return;
        }
        const PinIndex pins(c);
        std::unordered_set<std::string_view> numbers;
        for (int k = f.first_pad; k < f.first_pad + f.pad_count; ++k) {
            const Pad& p = b_.pads[static_cast<std::size_t>(k)];
            numbers.insert(p.number);
            if (!p.can_have_number) continue;
            // Board::nets is empty when nothing on the board has a net.
            const std::string file_net = p.net > 0 ? b_.nets[static_cast<std::size_t>(p.net)] : std::string();
            const std::string net = old_overbars_ ? new_overbar_notation(file_net) : file_net;
            const NetlistPin* pin = pins.find(p.number);
            const std::string want = pin ? pin->net : std::string();
            std::string message;
            if (!net.empty() && (!pin || pin->number.empty())) {
                message = "No corresponding pin found in schematic";
            } else if (net.empty()) {
                if (!want.empty()) message = "Pad missing net given by schematic (" + want + ")";
            } else if (net != want && !(starts_with(net, "unconnected-") && starts_with(net, want)) &&
                       !(p.no_connect && starts_with(net, want + "_"))) {
                message = "Pad net (" + net + ") doesn't match net given by schematic (" + want + ")";
            }
            if (!message.empty()) add(vt::kNetConflict, index, std::move(message)).items = {{ItemKind::Pad, k}};
        }
        for (const auto& pin : c.pins) {
            if (numbers.count(pin.number)) continue;
            const std::string shown = starts_with(pin.net, "unconnected-") ? pin.number : pin.number + " (" + pin.net + ")";
            add(vt::kNetConflict, index, "No pad found for pin " + shown + " in schematic");
        }
    }
};

}  // namespace

std::size_t schematic_parity(const Board& board, const Netlist& netlist, std::vector<Violation>& out) {
    return Parity(board, netlist, out).run();
}

}  // namespace hd
