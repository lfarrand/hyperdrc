// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/exclusions.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <tuple>

#include "hd/json.hpp"

namespace hd {

namespace {

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// PCB_MARKER::DeserializeFromString searches LayerName() for all 128
// board layer IDs, including disabled layers. These are the display names,
// not the board file aliases. Unassigned even IDs through 126 give In31.Cu
// through In62.Cu. A name outside this list defaults to F.Cu.
bool marker_layer(std::string_view name) {
    static constexpr std::string_view fixed[] = {
        "F.Cu", "B.Cu", "F.Adhesive", "B.Adhesive", "F.Paste", "B.Paste", "F.Silkscreen", "B.Silkscreen",
        "F.Mask", "B.Mask", "User.Drawings", "User.Comments", "User.Eco1", "User.Eco2", "Edge.Cuts",
        "Margin", "F.Courtyard", "B.Courtyard", "F.Fab", "B.Fab", "Rescue"};
    for (auto layer : fixed)
        if (name == layer) return true;
    auto numbered = [](std::string_view digits, int limit) {
        if (digits.empty() || digits.size() > 2 || digits.front() == '0') return false;
        int n = 0;
        for (char c : digits) {
            if (c < '0' || c > '9') return false;
            n = n * 10 + (c - '0');
        }
        return n <= limit;
    };
    if (name.starts_with("User.")) return numbered(name.substr(5), 45);
    return name.starts_with("In") && name.ends_with(".Cu") && numbered(name.substr(2, name.size() - 5), 62);
}

// A whole number that fits KiCad's 32-bit coordinates.
std::optional<std::int64_t> coordinate(std::string_view s) {
    const bool negative = !s.empty() && s[0] == '-';
    if (negative) s.remove_prefix(1);
    if (s.empty() || s.size() > 10) return std::nullopt;
    std::int64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return std::nullopt;
        v = v * 10 + (c - '0');
    }
    if (negative) v = -v;
    if (v < std::numeric_limits<std::int32_t>::min() || v > std::numeric_limits<std::int32_t>::max()) return std::nullopt;
    return v;
}

}  // namespace

std::string canonical_uuid(std::string_view text) {
    std::string digits;
    if (!text.empty() && text.size() <= 8 && std::all_of(text.begin(), text.end(), [](char c) { return hex_digit(c) >= 0; })) {
        digits.assign(32 - text.size(), '0');
        digits += text;
    } else {
        // With its four dashes or with none.
        if (text.size() == 36) {
            for (std::size_t i = 0; i < text.size(); ++i) {
                if (i == 8 || i == 13 || i == 18 || i == 23) {
                    if (text[i] != '-') return "";
                } else {
                    digits += text[i];
                }
            }
        } else if (text.size() == 32) {
            digits = text;
        } else {
            return "";
        }
    }
    std::string out;
    out.reserve(36);
    for (std::size_t i = 0; i < digits.size(); ++i) {
        const int d = hex_digit(digits[i]);
        if (d < 0) return "";
        if (i == 8 || i == 12 || i == 16 || i == 20) out += '-';
        out += "0123456789abcdef"[d];
    }
    return out;
}

std::optional<Exclusion> parse_exclusion(std::string_view text) {
    std::vector<std::string_view> f;
    for (std::size_t at = 0;;) {
        const std::size_t bar = text.find('|', at);
        f.push_back(text.substr(at, bar == std::string_view::npos ? bar : bar - at));
        if (bar == std::string_view::npos) break;
        at = bar + 1;
    }
    if (f.size() < 5 || f[0].empty()) return std::nullopt;
    const auto x = coordinate(f[1]), y = coordinate(f[2]);
    if (!x || !y) return std::nullopt;
    Exclusion e;
    e.type = f[0];
    e.x = *x;
    e.y = *y;
    // Not in KiCad's list of finding types (DRC_ITEM::allItemTypes), so it drops these on load.
    if (e.type == "via_diameter") return std::nullopt;
    std::string_view main = f[3], aux = f[4];
    if (e.type == "starved_thermal") {
        // PCB_MARKER::DeserializeFromString reads a pre-7 marker on the front.
        e.layer = f.size() == 6 && marker_layer(f[5]) ? f[5] : "F.Cu";
    } else if (e.type == "unconnected_items" && f.size() >= 7) {
        main = f[5];  // after a layer name and the kind of marker, from KiCad 9.0.4
        aux = f[6];
    } else if (e.type == "copper_sliver" || e.type == "generic_warning" || e.type == "generic_error") {
        // PCB_MARKER::DeserializeFromString reads field 4 as a layer name (defaulting to F.Cu).
        e.layer = marker_layer(f[4]) ? std::string(f[4]) : "F.Cu";
        aux = kNilUuid;
    }
    e.main = canonical_uuid(main);
    e.aux = canonical_uuid(aux);
    if (e.main.empty() || e.aux.empty()) return std::nullopt;
    return e;
}

std::vector<Exclusion> read_exclusions(const Json& list, std::size_t* skipped) {
    std::vector<Exclusion> out;
    if (!list.is_array()) return out;
    using Key = std::tuple<std::string, std::int64_t, std::int64_t, std::string, std::string, std::string>;
    std::map<Key, std::string> all;
    for (const Json& j : list.array) {
        const Json* text = &j;
        const Json* comment = nullptr;
        if (j.is_array()) {
            text = j.array.empty() ? nullptr : &j.array[0];
            if (j.array.size() > 1 && j.array[1].is_string()) comment = &j.array[1];
        }
        std::optional<Exclusion> e;
        if (text && text->is_string()) e = parse_exclusion(text->string);
        if (!e) {
            if (skipped) ++*skipped;
            continue;
        }
        std::string& kept = all[Key{std::move(e->type), e->x, e->y, std::move(e->main), std::move(e->aux), std::move(e->layer)}];
        if (comment) kept = comment->string;
    }
    out.reserve(all.size());
    for (auto& [k, comment] : all) {
        const auto& [type, x, y, main, aux, layer] = k;
        out.push_back({type, x, y, main, aux, std::move(comment), layer});
    }
    return out;
}

}  // namespace hd
