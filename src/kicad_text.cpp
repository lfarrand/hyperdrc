// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/kicad_text.hpp"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <limits>

namespace hd {

namespace {

// Unicode 17 simple lowercase mappings above ASCII: every `step`-th code point from `first` to
// `last` maps to itself plus `delta`.
struct LowerRange {
    std::uint32_t first, last;
    std::uint32_t step;
    std::int32_t delta;
};
constexpr LowerRange kLower[] = {
    {0xC0, 0xD6, 1, 32}, {0xD8, 0xDE, 1, 32}, {0x100, 0x12E, 2, 1}, {0x130, 0x130, 1, -199}, {0x132, 0x136, 2, 1},
    {0x139, 0x147, 2, 1}, {0x14A, 0x176, 2, 1}, {0x178, 0x178, 1, -121}, {0x179, 0x17D, 2, 1},
    {0x181, 0x181, 1, 210}, {0x182, 0x184, 2, 1}, {0x186, 0x186, 1, 206}, {0x187, 0x187, 1, 1},
    {0x189, 0x18A, 1, 205}, {0x18B, 0x18B, 1, 1}, {0x18E, 0x18E, 1, 79}, {0x18F, 0x18F, 1, 202},
    {0x190, 0x190, 1, 203}, {0x191, 0x191, 1, 1}, {0x193, 0x193, 1, 205}, {0x194, 0x194, 1, 207},
    {0x196, 0x196, 1, 211}, {0x197, 0x197, 1, 209}, {0x198, 0x198, 1, 1}, {0x19C, 0x19C, 1, 211},
    {0x19D, 0x19D, 1, 213}, {0x19F, 0x19F, 1, 214}, {0x1A0, 0x1A4, 2, 1}, {0x1A6, 0x1A6, 1, 218},
    {0x1A7, 0x1A7, 1, 1}, {0x1A9, 0x1A9, 1, 218}, {0x1AC, 0x1AC, 1, 1}, {0x1AE, 0x1AE, 1, 218},
    {0x1AF, 0x1AF, 1, 1}, {0x1B1, 0x1B2, 1, 217}, {0x1B3, 0x1B5, 2, 1}, {0x1B7, 0x1B7, 1, 219},
    {0x1B8, 0x1B8, 1, 1}, {0x1BC, 0x1BC, 1, 1}, {0x1C4, 0x1C4, 1, 2}, {0x1C5, 0x1C5, 1, 1}, {0x1C7, 0x1C7, 1, 2},
    {0x1C8, 0x1C8, 1, 1}, {0x1CA, 0x1CA, 1, 2}, {0x1CB, 0x1DB, 2, 1}, {0x1DE, 0x1EE, 2, 1}, {0x1F1, 0x1F1, 1, 2},
    {0x1F2, 0x1F4, 2, 1}, {0x1F6, 0x1F6, 1, -97}, {0x1F7, 0x1F7, 1, -56}, {0x1F8, 0x21E, 2, 1},
    {0x220, 0x220, 1, -130}, {0x222, 0x232, 2, 1}, {0x23A, 0x23A, 1, 10795}, {0x23B, 0x23B, 1, 1},
    {0x23D, 0x23D, 1, -163}, {0x23E, 0x23E, 1, 10792}, {0x241, 0x241, 1, 1}, {0x243, 0x243, 1, -195},
    {0x244, 0x244, 1, 69}, {0x245, 0x245, 1, 71}, {0x246, 0x24E, 2, 1}, {0x370, 0x372, 2, 1}, {0x376, 0x376, 1, 1},
    {0x37F, 0x37F, 1, 116}, {0x386, 0x386, 1, 38}, {0x388, 0x38A, 1, 37}, {0x38C, 0x38C, 1, 64},
    {0x38E, 0x38F, 1, 63}, {0x391, 0x3A1, 1, 32}, {0x3A3, 0x3AB, 1, 32}, {0x3CF, 0x3CF, 1, 8}, {0x3D8, 0x3EE, 2, 1},
    {0x3F4, 0x3F4, 1, -60}, {0x3F7, 0x3F7, 1, 1}, {0x3F9, 0x3F9, 1, -7}, {0x3FA, 0x3FA, 1, 1},
    {0x3FD, 0x3FF, 1, -130}, {0x400, 0x40F, 1, 80}, {0x410, 0x42F, 1, 32}, {0x460, 0x480, 2, 1},
    {0x48A, 0x4BE, 2, 1}, {0x4C0, 0x4C0, 1, 15}, {0x4C1, 0x4CD, 2, 1}, {0x4D0, 0x52E, 2, 1}, {0x531, 0x556, 1, 48},
    {0x10A0, 0x10C5, 1, 7264}, {0x10C7, 0x10C7, 1, 7264}, {0x10CD, 0x10CD, 1, 7264}, {0x13A0, 0x13EF, 1, 38864},
    {0x13F0, 0x13F5, 1, 8}, {0x1C89, 0x1C89, 1, 1}, {0x1C90, 0x1CBA, 1, -3008}, {0x1CBD, 0x1CBF, 1, -3008},
    {0x1E00, 0x1E94, 2, 1}, {0x1E9E, 0x1E9E, 1, -7615}, {0x1EA0, 0x1EFE, 2, 1}, {0x1F08, 0x1F0F, 1, -8},
    {0x1F18, 0x1F1D, 1, -8}, {0x1F28, 0x1F2F, 1, -8}, {0x1F38, 0x1F3F, 1, -8}, {0x1F48, 0x1F4D, 1, -8},
    {0x1F59, 0x1F5F, 2, -8}, {0x1F68, 0x1F6F, 1, -8}, {0x1F88, 0x1F8F, 1, -8}, {0x1F98, 0x1F9F, 1, -8},
    {0x1FA8, 0x1FAF, 1, -8}, {0x1FB8, 0x1FB9, 1, -8}, {0x1FBA, 0x1FBB, 1, -74}, {0x1FBC, 0x1FBC, 1, -9},
    {0x1FC8, 0x1FCB, 1, -86}, {0x1FCC, 0x1FCC, 1, -9}, {0x1FD8, 0x1FD9, 1, -8}, {0x1FDA, 0x1FDB, 1, -100},
    {0x1FE8, 0x1FE9, 1, -8}, {0x1FEA, 0x1FEB, 1, -112}, {0x1FEC, 0x1FEC, 1, -7}, {0x1FF8, 0x1FF9, 1, -128},
    {0x1FFA, 0x1FFB, 1, -126}, {0x1FFC, 0x1FFC, 1, -9}, {0x2126, 0x2126, 1, -7517}, {0x212A, 0x212A, 1, -8383},
    {0x212B, 0x212B, 1, -8262}, {0x2132, 0x2132, 1, 28}, {0x2160, 0x216F, 1, 16}, {0x2183, 0x2183, 1, 1},
    {0x24B6, 0x24CF, 1, 26}, {0x2C00, 0x2C2F, 1, 48}, {0x2C60, 0x2C60, 1, 1}, {0x2C62, 0x2C62, 1, -10743},
    {0x2C63, 0x2C63, 1, -3814}, {0x2C64, 0x2C64, 1, -10727}, {0x2C67, 0x2C6B, 2, 1}, {0x2C6D, 0x2C6D, 1, -10780},
    {0x2C6E, 0x2C6E, 1, -10749}, {0x2C6F, 0x2C6F, 1, -10783}, {0x2C70, 0x2C70, 1, -10782}, {0x2C72, 0x2C72, 1, 1},
    {0x2C75, 0x2C75, 1, 1}, {0x2C7E, 0x2C7F, 1, -10815}, {0x2C80, 0x2CE2, 2, 1}, {0x2CEB, 0x2CED, 2, 1},
    {0x2CF2, 0x2CF2, 1, 1}, {0xA640, 0xA66C, 2, 1}, {0xA680, 0xA69A, 2, 1}, {0xA722, 0xA72E, 2, 1},
    {0xA732, 0xA76E, 2, 1}, {0xA779, 0xA77B, 2, 1}, {0xA77D, 0xA77D, 1, -35332}, {0xA77E, 0xA786, 2, 1},
    {0xA78B, 0xA78B, 1, 1}, {0xA78D, 0xA78D, 1, -42280}, {0xA790, 0xA792, 2, 1}, {0xA796, 0xA7A8, 2, 1},
    {0xA7AA, 0xA7AA, 1, -42308}, {0xA7AB, 0xA7AB, 1, -42319}, {0xA7AC, 0xA7AC, 1, -42315},
    {0xA7AD, 0xA7AD, 1, -42305}, {0xA7AE, 0xA7AE, 1, -42308}, {0xA7B0, 0xA7B0, 1, -42258},
    {0xA7B1, 0xA7B1, 1, -42282}, {0xA7B2, 0xA7B2, 1, -42261}, {0xA7B3, 0xA7B3, 1, 928}, {0xA7B4, 0xA7C2, 2, 1},
    {0xA7C4, 0xA7C4, 1, -48}, {0xA7C5, 0xA7C5, 1, -42307}, {0xA7C6, 0xA7C6, 1, -35384}, {0xA7C7, 0xA7C9, 2, 1},
    {0xA7CB, 0xA7CB, 1, -42343}, {0xA7CC, 0xA7DA, 2, 1}, {0xA7DC, 0xA7DC, 1, -42561}, {0xA7F5, 0xA7F5, 1, 1},
    {0xFF21, 0xFF3A, 1, 32}, {0x10400, 0x10427, 1, 40}, {0x104B0, 0x104D3, 1, 40}, {0x10570, 0x1057A, 1, 39},
    {0x1057C, 0x1058A, 1, 39}, {0x1058C, 0x10592, 1, 39}, {0x10594, 0x10595, 1, 39}, {0x10C80, 0x10CB2, 1, 64},
    {0x10D50, 0x10D65, 1, 32}, {0x118A0, 0x118BF, 1, 32}, {0x16E40, 0x16E5F, 1, 32}, {0x16EA0, 0x16EB8, 1, 27},
    {0x1E900, 0x1E921, 1, 34},
};

char32_t lower_code_point(char32_t c) {
    if (c < 0x80) return c >= U'A' && c <= U'Z' ? c + 32 : c;
    const auto* it = std::upper_bound(std::begin(kLower), std::end(kLower), c,
                                      [](char32_t v, const LowerRange& r) { return v < r.first; });
    if (it == std::begin(kLower)) return c;
    --it;
    if (c > it->last || (c - it->first) % it->step != 0) return c;
    return static_cast<char32_t>(static_cast<std::int64_t>(c) + it->delta);
}

bool is_digit(char c) { return c >= '0' && c <= '9'; }

std::string_view trim(std::string_view s) {
    constexpr std::string_view kSpace = " \t\n\v\f\r";
    const std::size_t b = s.find_first_not_of(kSpace);
    if (b == std::string_view::npos) return {};
    return s.substr(b, s.find_last_not_of(kSpace) - b + 1);
}

// ParseAlphaNumericPin: the text before the last digits, and their value (-1: none).
long long split_pin(std::string_view s, std::string_view& prefix) {
    std::size_t n = s.size();
    while (n > 0 && is_digit(s[n - 1])) --n;
    prefix = {};
    if (n == s.size()) return -1;
    prefix = s.substr(0, n);
    long long v = 0;
    for (char c : s.substr(n)) {
        const int d = c - '0';
        if (v > (std::numeric_limits<long long>::max() - d) / 10) return -1;
        v = v * 10 + d;
    }
    return v;
}

}  // namespace

std::u32string decode_utf8(std::string_view s) {
    std::u32string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size();) {
        const auto b = static_cast<unsigned char>(s[i]);
        const std::size_t len = b < 0x80 ? 1 : b >= 0xC2 && b < 0xE0 ? 2 : b >= 0xE0 && b < 0xF0 ? 3 : b >= 0xF0 && b < 0xF5 ? 4 : 0;
        char32_t c = len == 1 ? b : len == 2 ? b & 0x1Fu : len == 3 ? b & 0x0Fu : b & 0x07u;
        bool ok = len > 0 && i + len <= s.size();
        for (std::size_t k = 1; ok && k < len; ++k) {
            const auto t = static_cast<unsigned char>(s[i + k]);
            ok = (t & 0xC0u) == 0x80u;
            c = (c << 6) | (t & 0x3Fu);
        }
        // Overlong forms, surrogates and values above the last code point are not valid.
        if (ok && ((len == 3 && c < 0x800) || (len == 4 && (c < 0x10000 || c > 0x10FFFF)) || (c >= 0xD800 && c < 0xE000))) ok = false;
        out.push_back(ok ? c : static_cast<char32_t>(0xDC00u + b));
        i += ok ? len : 1;
    }
    return out;
}

std::u32string wx_lower(std::string_view s) {
    std::u32string out = decode_utf8(s);
    for (char32_t& c : out) c = lower_code_point(c);
    return out;
}

bool wx_matches(std::u32string_view text, std::u32string_view mask) {
    std::size_t t = 0, m = 0;
    std::size_t star_text = 0, star_mask = 0;  // where the last * was met
    bool star = false;
    for (;;) {
        for (; m < mask.size(); ++m, ++t) {
            if (mask[m] == U'?') {
                if (t >= text.size()) return false;
            } else if (mask[m] == U'*') {
                star = true;
                star_text = t;
                star_mask = m;
                m = mask.find_first_not_of(U"*?", m);
                if (m == std::u32string_view::npos) return true;
                const std::size_t end = std::min(mask.find_first_of(U"*?", m), mask.size());
                const std::size_t at = text.find(mask.substr(m, end - m), t);
                if (at == std::u32string_view::npos) return false;
                t = at + (end - m) - 1;
                m = end - 1;
            } else if (t >= text.size() || mask[m] != text[t]) {
                return false;
            }
        }
        if (t == text.size()) return true;
        if (!star) return false;
        // The mask is used up and text is left: look for the last literal further on.
        t = star_text + 1;
        m = star_mask;
        star = false;
    }
}

bool parse_lib_id(std::string_view text, LibId& out) {
    out = {};
    const std::size_t colon = text.find(':');
    if (colon != std::string_view::npos) {
        const std::string_view lib = text.substr(0, colon);
        for (char c : lib)
            if (static_cast<unsigned char>(c) < 0x20 || c == '\\') return false;
        out.library = lib;
        text.remove_prefix(colon + 1);
    }
    out.item = text;
    for (char& c : out.item)
        if (std::string_view(":\t\n\r\\<>\"").find(c) != std::string_view::npos) c = '_';
    return true;
}

PinNumbers::PinNumbers(std::string_view pin) : pin_(pin) {
    if (pin.size() < 2 || pin.front() != '[' || pin.back() != ']') return;
    std::string_view rest = pin.substr(1, pin.size() - 2);
    while (!rest.empty()) {
        const std::size_t comma = rest.find(',');
        const std::string_view part = trim(rest.substr(0, comma));
        rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
        if (part.empty()) continue;
        const std::size_t dash = part.find('-');
        if (dash == std::string_view::npos) {
            parts_.push_back({std::string(part), 0, 0, false});
            continue;
        }
        std::string_view a, b;
        const long long first = split_pin(trim(part.substr(0, dash)), a);
        const long long last = split_pin(trim(part.substr(dash + 1)), b);
        if (a != b || first < 0 || last < 0 || first > last) {  // KiCad then drops the notation
            parts_.clear();
            return;
        }
        parts_.push_back({std::string(a), first, last, true});
    }
}

bool PinNumbers::contains(std::string_view number) const {
    if (number == pin_) return true;
    std::string_view prefix;
    const long long v = split_pin(number, prefix);
    // KiCad writes the numbers of a range without leading zeros.
    const std::string_view digits = v < 0 ? std::string_view{} : number.substr(prefix.size());
    const bool plain = v >= 0 && (digits.size() == 1 || digits.front() != '0');
    for (const Part& p : parts_) {
        if (p.range ? plain && prefix == p.prefix && v >= p.first && v <= p.last : number == p.prefix) return true;
    }
    return false;
}

std::string new_overbar_notation(std::string_view old) {
    if (old == "~") return std::string(old);  // the old empty text
    std::string out;
    out.reserve(old.size() + 2);
    bool bar = false;
    for (std::size_t i = 0; i < old.size(); ++i) {
        const char c = old[i];
        if (c == '~') {
            const char next = i + 1 < old.size() ? old[i + 1] : '\0';
            if (next == '~') {
                if (i + 2 < old.size() && old[i + 2] == '{') {
                    out += "~~{}";  // KiCad reads the second tilde again
                } else {
                    out += '~';
                    ++i;
                }
            } else if (next == '{') {
                return std::string(old);  // already the new notation
            } else {
                out += bar ? "}" : "~{";
                bar = !bar;
            }
            continue;
        }
        if (bar && (c == ' ' || c == '}' || c == ')')) {
            out += '}';
            bar = false;
        }
        out += c;
    }
    if (bar) out += '}';
    return out;
}

}  // namespace hd
