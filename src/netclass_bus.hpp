// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <algorithm>
#include <charconv>
#include <string>
#include <string_view>
#include <vector>

#include "hd/rules.hpp"

namespace hd::netclass_bus {

// NET_SETTINGS::ForEachBusMember in KiCad 10.0.9 expands vectors both on
// their own and inside groups. Bound the work before allocating a range.
constexpr std::size_t kMaxMembers = 4096;
enum class Kind { Plain, Bus, Unsupported };

inline bool marker(char ch) { return ch == '~' || ch == '^' || ch == '_'; }

inline bool quote(std::string_view text, std::size_t i) {
    if (text[i] != '"') return false;
    std::size_t j = i;
    while (j && text[j - 1] == '\\') --j;
    return (i - j) % 2 == 0;
}

inline Kind range(std::string prefix, std::string_view tail, int braces, std::vector<std::string>& out) {
    const auto dots = tail.find("..");
    const auto end = tail.find(']');
    if (dots == tail.npos || end < dots) return Kind::Plain;
    if (!dots || end == tail.npos || end == dots + 2) return Kind::Unsupported;
    auto number = [](std::string_view digits, unsigned& n) {
        const auto r = std::from_chars(digits.data(), digits.data() + digits.size(), n);
        return r.ec == std::errc{} && r.ptr == digits.data() + digits.size() && n <= 2147483647u;
    };
    unsigned lo = 0, hi = 0;
    if (!number(tail.substr(0, dots), lo) || !number(tail.substr(dots + 2, end - dots - 2), hi))
        return Kind::Unsupported;
    if (lo == hi) return Kind::Plain;
    if (lo > hi) std::swap(lo, hi);
    if (hi - lo >= kMaxMembers - out.size()) return Kind::Unsupported;

    // D_{[1..2]} gives D1 and D2. ~{BE[1..2]} keeps the overbar.
    bool wrap = false;
    if (braces > 0) {
        const auto pos = prefix.rfind('{');
        if (pos == prefix.npos || !pos || !marker(prefix[pos - 1])) return Kind::Unsupported;
        if (pos + 1 == prefix.size()) prefix.resize(pos - 1);
        else wrap = true;
    }
    std::string suffix;
    for (char c : tail.substr(end + 1)) {
        if (c == '}') {
            --braces;
            if (!wrap) continue;
        } else if (c != '+' && c != '-' && c != 'P' && c != 'N') return Kind::Plain;
        suffix += c;
    }
    if (braces) return Kind::Plain;
    for (unsigned i = lo; i <= hi; ++i) out.push_back(prefix + std::to_string(i) + suffix);
    return Kind::Bus;
}

// A group prefix does not become part of the net name. Spaces in a
// group member are escaped again before KiCad parses that member.
inline Kind expand(std::string_view text, std::vector<std::string>& out, int depth = 0) {
    if (text.find_first_of("[{") == text.npos) return Kind::Plain;
    if (depth > 8 || text.size() > 1024) return Kind::Unsupported;
    bool quoted = false, group = false;
    int braces = 0;
    std::string word;
    const auto start = out.size();
    auto append = [&](char c) {
        if (group && c == '/') word += "{slash}";
        else if (!group || (c != '\n' && c != '\r')) {
            if (group && c == ' ') word += '\\';
            word += c;
        }
    };
    auto flush = [&]() {
        if (word.empty()) return true;
        if (out.size() >= kMaxMembers) return false;
        const auto kind = expand(word, out, depth + 1);
        if (kind == Kind::Unsupported) return false;
        if (kind == Kind::Plain) out.push_back(word);
        word.clear();
        return true;
    };
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quote(text, i)) {
            quoted = !quoted;
        } else if (c == '\\' && i + 1 < text.size() && (quoted || text[i + 1] == ' ')) {
            append(text[++i]);
        } else if (quoted) {
            append(c);
        } else if (c == '{' && i && marker(text[i - 1])) {
            ++braces;
            append(c);
        } else if (c == '{') {
            if (group || braces) break;
            group = true;
            word.clear();
        } else if (c == '}' && group && !braces) {
            return flush() ? Kind::Bus : Kind::Unsupported;
        } else if (c == '}') {
            --braces;
            append(c);
        } else if (group && (c == ' ' || c == ',')) {
            if (!flush()) return Kind::Unsupported;
        } else if (!group && c == '[') {
            return range(word, text.substr(i + 1), braces, out);
        } else if (!group && (c == ' ' || c == ']')) {
            return Kind::Plain;
        } else {
            append(c);
        }
    }
    out.resize(start);
    return Kind::Plain;
}

// A member can exceed the regex limit or use unsupported wxRE_ADVANCED syntax
// even when expansion succeeds.
struct Issues {
    bool unsupported = false;
    bool regex_limit = false;
    bool regex_syntax = false;
    bool any() const { return unsupported || regex_limit || regex_syntax; }
};

inline Issues check(const Rules& rules, const std::string& net) {
    Issues out;
    if (rules.bus_patterns_unchecked) out.unsupported = true;
    if (net.find_first_of("[{") == net.npos || (rules.patterns.empty() && rules.assignments.empty()))
        return out;
    std::vector<std::string> members;
    if (expand(net, members) == Kind::Unsupported) {
        out.unsupported = true;
        return out;
    }
    for (const auto& member : members) {
        if (rules.regex_unchecked(member)) out.regex_limit = true;
        if (rules.regex_syntax_unchecked(member)) out.regex_syntax = true;
        if (out.regex_limit && out.regex_syntax) break;
    }
    return out;
}

}  // namespace hd::netclass_bus
