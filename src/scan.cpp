// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "scan.hpp"

#include <algorithm>

#include "parallel.hpp"

namespace hd::scan {

namespace {

// A list at the lowest level that a chunk reaches. Lines are counted from the chunk's start.
struct Span {
    std::size_t begin = 0, end = 0;
    int line = 0, end_line = 0;
};

// What a chunk holds, without knowing how deep in the text it begins: levels are relative to
// its start. Only the lowest level it reaches can be the inside of the top-level list, as every
// chunk that has a part of that level reaches it and none goes below it. So only the lists
// opened at the lowest level are kept, and they are dropped when a lower one is reached.
struct Chunk {
    int depth = 0;           // at the end
    int lowest = 0;
    int lines = 0;           // newlines in it
    bool in_string = false;  // it ends inside a quoted string
    bool closes = false;     // it goes below its start: the end of a list from an earlier chunk
    std::size_t close_end = 0;
    int close_line = 0;
    std::vector<Span> lists;  // begun and ended here
    Span open;                // begun here and not ended, when depth > lowest
};

Chunk scan_chunk(std::string_view text, std::size_t begin, std::size_t end) {
    Chunk c;
    const std::string_view part = text.substr(0, end);
    Cursor cursor(part, begin);
    std::size_t string_end = 0;
    for (;;) {
        const std::size_t at = cursor.next();
        if (at == end) return c;
        switch (part[at]) {
            case '\n':
                ++c.lines;
                break;
            case '(':
                if (c.depth == c.lowest) c.open = {at, 0, c.lines, 0};
                ++c.depth;
                break;
            case ')':
                --c.depth;
                if (c.depth < c.lowest) {
                    c.lowest = c.depth;
                    c.lists.clear();
                    c.closes = true;
                    c.close_end = at + 1;
                    c.close_line = c.lines;
                } else if (c.depth == c.lowest) {
                    c.open.end = at + 1;
                    c.open.end_line = c.lines;
                    c.lists.push_back(c.open);
                }
                break;
            default:  // a quote
                if (starts_string(part.data(), at, string_end)) {
                    const std::size_t close = cursor.close_quote(at, c.lines);
                    if (close == end) {
                        c.in_string = true;
                        return c;
                    }
                    string_end = close + 1;
                }
                break;
        }
    }
}

// Puts the chunks together into the elements of the top-level list.
class Join {
public:
    Join(std::string_view text, std::size_t begin, int line, std::vector<Element>& out)
        : text_(text), pos_(begin), line_(line), out_(out) {}

    // The next chunk, whose first line is `line`. False: not one well-formed list.
    bool add(const Chunk& c, int line) {
        const int lowest = depth_ + c.lowest;
        if (lowest < 1) return false;  // the top-level list ends before the text does
        if (lowest == 1) {
            if (c.closes) {
                open_.end = c.close_end;
                open_.end_line = line + c.close_line;
                if (!list(open_)) return false;
            }
            for (Span s : c.lists) {
                s.line += line;
                s.end_line += line;
                if (!list(s)) return false;
            }
            if (c.depth > c.lowest) {
                open_ = c.open;
                open_.line += line;
            }
        }
        depth_ += c.depth;
        return true;
    }

    bool finish(std::size_t end) { return depth_ == 1 && words(end); }

private:
    std::string_view text_;
    std::size_t pos_;  // after the last element
    int line_;
    std::vector<Element>& out_;
    int depth_ = 1;
    Span open_;  // the list that the last chunk left open

    bool list(const Span& s) {
        if (!words(s.begin)) return false;
        out_.push_back({s.begin, s.end, s.line});
        pos_ = s.end;
        line_ = s.end_line;
        return true;
    }

    // The words and quoted strings between two lists, up to `end`. False if they don't fill it
    // exactly: an unquoted word with a quote in it, which the chunks took for a string.
    bool words(std::size_t end) {
        for (;;) {
            while (pos_ < end && is_space(text_[pos_])) line_ += text_[pos_++] == '\n';
            if (pos_ == end) return true;
            Element e{pos_, 0, line_};
            if (text_[pos_] == '"') {
                const std::string_view part = text_.substr(0, end);
                Cursor cursor(part, pos_ + 1);
                const std::size_t close = cursor.close_quote(pos_, line_);
                if (close == end) return false;
                pos_ = close + 1;
            } else {
                while (pos_ < end && !is_space(text_[pos_]) && text_[pos_] != '(' && text_[pos_] != ')') ++pos_;
                if (pos_ == e.begin) return false;  // a parenthesis
            }
            e.end = pos_;
            out_.push_back(e);
        }
    }
};

}  // namespace

std::optional<TopLevel> top_level(std::string_view text, unsigned chunks) {
    TopLevel top;
    std::size_t first = 0, last = text.size();
    while (first < last && is_space(text[first])) top.line += text[first++] == '\n';
    while (last > first && is_space(text[last - 1])) --last;
    if (last - first < 2 || text[first] != '(' || text[last - 1] != ')') return std::nullopt;
    ++first;
    --last;

    // Cut at line starts: KiCad writes a newline in a string as \n, so a line hardly ever
    // begins inside one.
    std::vector<std::size_t> cut{first};
    for (unsigned k = 1; k < chunks; ++k) {
        const std::size_t at = text.find('\n', first + (last - first) / chunks * k);
        if (at >= last) break;
        if (at + 1 > cut.back()) cut.push_back(at + 1);
    }
    cut.push_back(last);
    const std::size_t parts = cut.size() - 1;
    std::vector<Chunk> scanned(parts);
    run_parallel(static_cast<unsigned>(parts), [&](unsigned k) { scanned[k] = scan_chunk(text, cut[k], cut[k + 1]); });

    std::size_t lists = 0;
    for (const Chunk& c : scanned) lists += c.lists.size() + 1;
    top.elements.reserve(lists + 8);
    Join join(text, first, top.line, top.elements);
    int line = top.line;
    for (std::size_t k = 0; k < parts; ++k) {
        if (!join.add(scanned[k], line)) return std::nullopt;
        // The next chunk begins inside a string, so what it found is wrong.
        if (scanned[k].in_string) return k + 1 < parts ? top_level(text, 1) : std::nullopt;
        line += scanned[k].lines;
    }
    if (!join.finish(last)) return std::nullopt;
    return top;
}

}  // namespace hd::scan
