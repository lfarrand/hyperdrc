// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// The byte at a time scan that src/scan.cpp replaced, kept as the reference that the tests and
// the fuzz target compare it with, and a comparison of trees.

#include <cstddef>
#include <optional>
#include <string_view>

#include "hd/sexpr.hpp"
#include "scan.hpp"

namespace hd::test {

struct Reference {
    std::optional<scan::TopLevel> top;
    bool quote_in_word = false;  // an unquoted word at the top level has a quote in it
};

inline Reference reference_scan(std::string_view d) {
    using scan::is_space;
    Reference r;
    scan::TopLevel top;
    const std::size_t n = d.size();
    std::size_t pos = 0;
    int line = 1;
    auto space = [&] {
        for (; pos < n && is_space(d[pos]); ++pos)
            if (d[pos] == '\n') ++line;
    };
    // Past a string whose opening quote is just before pos.
    auto string = [&] {
        for (;;) {
            if (pos >= n) return false;
            const char q = d[pos++];
            if (q == '"') return true;
            if (q == '\n') ++line;
            if (q == '\\' && pos < n && (d[pos] == '"' || d[pos] == '\\')) ++pos;
        }
    };
    space();
    if (pos >= n || d[pos] != '(') return r;
    top.line = line;
    ++pos;
    for (;;) {
        space();
        if (pos >= n) return r;
        if (d[pos] == ')') {
            ++pos;
            break;
        }
        scan::Element e{pos, 0, line};
        if (d[pos] == '(') {
            int depth = 0;
            std::size_t string_end = 0;
            do {
                if (pos >= n) return r;
                const char c = d[pos++];
                if (c == '(') ++depth;
                else if (c == ')') --depth;
                else if (c == '\n') ++line;
                else if (c == '"' && scan::starts_string(d.data(), pos - 1, string_end)) {
                    if (!string()) return r;
                    string_end = pos;
                }
            } while (depth > 0);
        } else if (d[pos] == '"') {
            ++pos;
            if (!string()) return r;
        } else {
            for (; pos < n && !is_space(d[pos]) && d[pos] != '(' && d[pos] != ')'; ++pos)
                if (d[pos] == '"') r.quote_in_word = true;
        }
        e.end = pos;
        top.elements.push_back(e);
    }
    space();
    if (pos == n) r.top = top;
    return r;
}

inline bool same_tree(const SNode& a, const SNode& b) {
    if (a.is_list != b.is_list || a.quoted != b.quoted || a.skipped != b.skipped || a.line != b.line || a.raw_begin != b.raw_begin ||
        a.raw_end != b.raw_end || a.atom != b.atom || a.items.size() != b.items.size())
        return false;
    for (std::size_t i = 0; i < a.items.size(); ++i)
        if (!same_tree(a.items[i], b.items[i])) return false;
    return true;
}

}  // namespace hd::test
