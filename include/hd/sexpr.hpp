// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Minimal S-expression reader for KiCad board files (.kicad_pcb).
//
// KiCad specifics handled:
//  * atoms may contain any character except whitespace and parentheses;
//  * quoted strings use '"' and KiCad's escapes: \" and \\ (also \n, \t, \r); any other
//    backslash is kept literally, as KiCad's own lexer does.

#include <cstddef>
#include <functional>
#include <memory_resource>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "hd/timing.hpp"

namespace hd {

class ParseError : public std::runtime_error {
public:
    ParseError(const std::string& msg, int line)
        : std::runtime_error("line " + std::to_string(line) + ": " + msg), line_(line) {}
    int line() const { return line_; }

private:
    int line_;
};

struct SNode {
    bool is_list = false;
    bool quoted = false;          // atom came from a quoted string
    bool skipped = false;         // a list whose contents were skipped: items holds its keyword only
    bool direct = false;          // the loader requested the raw list, even if the nested filter would omit it
    int line = 0;
    std::size_t raw_begin = 0;    // skipped lists: where the list is in the parsed text, '(' to ')'
    std::size_t raw_end = 0;
    std::string atom;             // valid when !is_list
    std::pmr::vector<SNode> items;  // valid when is_list

    // Keyword of a list, i.e. its first atom ("" if none).
    const std::string& head() const;
    // First child list whose keyword is `key`, or nullptr.
    const SNode* find(std::string_view key) const;
    // All child lists whose keyword is `key`.
    std::vector<const SNode*> find_all(std::string_view key) const;
    // Atom at index i (throws ParseError if missing or a list).
    const std::string& atom_at(std::size_t i) const;
    // Numeric atom at index i (throws ParseError if not a number).
    double number_at(std::size_t i) const;
    std::size_t size() const { return items.size(); }
};

// Parse exactly one top-level list. Throws ParseError on malformed input.
SNode parse_sexpr(std::string_view text);
struct ParseFilter;
// Keep the file line numbers in nodes and errors when reading a saved list.
SNode parse_sexpr_at(std::string_view text, int line);
// As parse_sexpr_at, applying `filter`'s nested rules to children of the top-level list.
SNode parse_sexpr_at(std::string_view text, const ParseFilter& filter, int line);

// As parse_sexpr, but children of the top-level list whose keyword `keep` rejects are only
// scanned for balance, not built: they come back as skipped lists holding just their keyword.
// Much faster on boards whose bulk (footprints, zones) isn't needed.
using KeepFn = std::function<bool(std::string_view keyword)>;
SNode parse_sexpr(std::string_view text, KeepFn keep);

// A finer filter: `top` as above for the children of the top-level list; and for the
// children of each kept top-level list whose keyword is one of `parents`, `nested` is given
// that keyword, the child's keyword and its raw text (from '(' to ')') and decides whether it
// is built. Used to read footprints without their silkscreen, 3D models and text, and zones
// without building their fills (read later from the raw text).
using NestedKeepFn = std::function<bool(std::string_view parent, std::string_view keyword, std::string_view raw)>;
// Optional fast keyword-only precheck for `nested`: >0 keep without skipping/reading raw,
// <0 skip without calling `nested`, 0 fall back to skipping and calling `nested(parent, kw, raw)`.
using NestedKwFn = std::function<int(std::string_view parent, std::string_view keyword)>;
// Optional single-pass fast skip for ignored depth-2 children.
// Called at the byte just after the child's keyword only when the keyword immediately follows '('
// with no intervening whitespace; returns:
//   0 = not matched (caller falls back to normal skip_list/nested)
//   1 = matched and dropped without placeholder (pos and line advanced past closing ')')
//   2 = matched and kept as a skipped_list placeholder (pos and line advanced past closing ')')
using FastSkipFn = int (*)(std::string_view parent, std::string_view keyword, std::string_view text,
                           std::size_t& pos, int& line);
struct ParseFilter {
    KeepFn top;
    bool keep_drawing_ids = false;  // Keep raw image and point lists for UUID references.
    std::string_view parents[4];
    NestedKeepFn nested;  // both are called from several threads on large files
    NestedKwFn nested_kw;
    FastSkipFn fast_skip = nullptr;
    NestedKeepFn direct{};
};
SNode parse_sexpr(std::string_view text, const ParseFilter& filter);
// As above, on up to `threads` threads (0: one for each core, up to 8; texts under 4 MiB are
// always read on one), adding the time of the scan for top-level items (0 on one thread) and
// of the rest of the parse to `times` (may be null). The filter's functions are called on
// those threads. The tree is the same for any number of them.
SNode parse_sexpr(std::string_view text, const ParseFilter& filter, StageTimes* times, unsigned threads = 0);

// The atoms that a list starts with (its text from '(' on): the keyword, then what follows it, up
// to the first list or the end. Fills `out` and returns how many there are. For skipped lists,
// whose names and values are read later from the raw text.
std::size_t leading_atoms(std::string_view list, std::span<SNode> out);

// True if `s` parses completely as a finite floating point number.
bool parse_number(std::string_view s, double& out);

}  // namespace hd
