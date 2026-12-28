// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Changes to a board's text that keep it a well-formed S-expression: a full list is deleted,
// copied or exchanged with another. fuzz_board.cpp uses them as its libFuzzer mutator: random bytes
// seldom get past the first token. The header does not need libFuzzer, so the unit tests can use it
// (tests/test_sexpr_mutator.cpp).

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hd::fuzz {

// A full list in a text, from its '(' to after its ')'.
struct ListSpan {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::size_t size() const { return end - begin; }
    bool operator==(const ListSpan&) const = default;
};

// The lists that are in another list, in the order in which they start. The outermost list is not
// one of them: without it nothing is left, and a file can have only one. Quoted text is as the
// reader has it (src/sexpr.cpp), so a parenthesis in it does not count. In a text that is not well
// formed, a list without its ')' is not full and is left out.
inline std::vector<ListSpan> nested_lists(std::string_view text) {
    std::vector<ListSpan> out;
    std::vector<std::size_t> open;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '(') {
            open.push_back(i);
        } else if (c == ')' && !open.empty()) {
            if (open.size() > 1) out.push_back({open.back(), i + 1});
            open.pop_back();
        } else if (c == '"') {
            for (++i; i < text.size() && text[i] != '"'; ++i)
                if (text[i] == '\\' && i + 1 < text.size() && (text[i + 1] == '"' || text[i + 1] == '\\')) ++i;
        }
    }
    std::sort(out.begin(), out.end(), [](const ListSpan& a, const ListSpan& b) { return a.begin < b.begin; });
    return out;
}

inline std::string delete_list(std::string_view text, ListSpan a) {
    std::string out(text.substr(0, a.begin));
    return out.append(text.substr(a.end));
}

// A copy of list `a` directly after list `after`, which can be `a` itself or a list in it.
inline std::string copy_list(std::string_view text, ListSpan a, ListSpan after) {
    std::string out(text.substr(0, after.end));
    return out.append(text.substr(a.begin, a.size())).append(text.substr(after.end));
}

// Lists `a` and `b`, neither of which is in the other, each in the place of the other.
inline std::string exchange_lists(std::string_view text, ListSpan a, ListSpan b) {
    if (b.begin < a.begin) std::swap(a, b);
    std::string out(text.substr(0, a.begin));
    return out.append(text.substr(b.begin, b.size()))
        .append(text.substr(a.end, b.begin - a.end))
        .append(text.substr(a.begin, a.size()))
        .append(text.substr(b.end));
}

// One of the three changes, chosen by `seed`: the same seed gives the same change. Empty if none
// gives a different text of 1 to max_size bytes, for example in a text without nested lists.
inline std::string mutate_sexpr(std::string_view text, std::size_t max_size, std::uint32_t seed) {
    const std::vector<ListSpan> lists = nested_lists(text);
    if (lists.empty()) return {};
    std::minstd_rand rng(seed);
    rng.discard(1);  // Nearby seeds give similar first values.
    auto pick = [&] { return lists[rng() % lists.size()]; };
    // Some choices change nothing (two equal lists) or are not possible (a list and one in it).
    for (int attempt = 0; attempt < 16; ++attempt) {
        const ListSpan a = pick();
        std::string out;
        switch (rng() % 3) {
            case 0: out = delete_list(text, a); break;
            case 1:
                if (text.size() < max_size && a.size() <= max_size - text.size()) out = copy_list(text, a, pick());
                break;
            default: {
                const ListSpan b = pick();
                if (a.end <= b.begin || b.end <= a.begin) out = exchange_lists(text, a, b);
            }
        }
        if (!out.empty() && out.size() <= max_size && out != text) return out;
    }
    return {};
}

}  // namespace hd::fuzz
