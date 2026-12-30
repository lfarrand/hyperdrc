// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/sexpr.hpp"
#include "utf8.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "incremental.hpp"
#include "parallel.hpp"
#include "scan.hpp"
#include "sexpr_parallel.hpp"

namespace hd {

namespace {
const std::string kEmpty;

using scan::is_space;

class Reader {
public:
    Reader(std::string_view t, const KeepFn& keep) : text_(t), keep_(keep) {}
    Reader(std::string_view t, const ParseFilter& f, std::pmr::memory_resource* arena = nullptr)
        : text_(t), keep_(f.top), nested_(f.nested), arena_(arena) {
        for (int i = 0; i < 4; ++i) parents_[i] = f.parents[i];
    }

    SNode read_top() {
        skip_space();
        if (pos_ >= text_.size()) throw ParseError("empty input", line_);
        if (text_[pos_] != '(') throw ParseError("expected '('", line_);
        SNode root = read_list();
        skip_space();
        if (pos_ < text_.size()) throw ParseError("unexpected data after top-level list", line_);
        return root;
    }

    // Adds elements `from` to `to` of the top-level list, whose extents the scan has found, to
    // `into`, as read_list would: for parsing parts of a file on several threads. An element
    // that isn't kept is not walked again.
    void read_elements(const std::vector<scan::Element>& elements, std::size_t from, std::size_t to, SNode& into) {
        into.items.reserve(to - from);
        for (std::size_t k = from; k < to; ++k) {
            const scan::Element& e = elements[k];
            depth_ = 1;
            pos_ = e.begin;
            line_ = e.line;
            if (keep_ && text_[pos_] == '(') {
                std::string_view kw = peek_keyword();
                if (!keep_(kw)) {
                    into.items.push_back(skipped_list(kw, e.line, e.begin, e.end));
                    continue;
                }
                pos_ = e.begin;
                line_ = e.line;
            }
            into.items.push_back(text_[pos_] == '(' ? read_list() : read_atom());
            // An unquoted word with a quote in it (KiCad writes none): the scan took the rest for
            // a string, so the elements may not be the ones the plain reader finds.
            if (pos_ != e.end) throw ParseError("a quote inside an unquoted word", e.line);
        }
    }

    std::size_t read_leading(std::span<SNode> out) {
        std::size_t n = 0;
        for (++pos_; n < out.size(); ++n) {
            skip_space();
            if (pos_ >= text_.size() || text_[pos_] == '(' || text_[pos_] == ')') break;
            out[n] = read_atom();
        }
        return n;
    }

private:
    std::string_view text_;
    KeepFn keep_;
    std::string_view parents_[4];
    NestedKeepFn nested_;

    std::pmr::memory_resource* arena_ = nullptr;
    // Reuse the growing list at each depth. Only its final contents go in the
    // arena. Otherwise a doubling vector would leave all its old buffers there.
    std::deque<SNode> scratch_;

    bool filtered_parent(const std::string& head) const {
        for (const auto& p : parents_)
            if (!p.empty() && head == p) return true;
        return false;
    }
    std::size_t pos_ = 0;
    int line_ = 1;
    int depth_ = 0;
    // Real board files nest < 20 deep. The reader recurses per level, so keep the cap well
    // inside a 1 MB default stack (Windows) to reject hostile input instead of crashing.
    static constexpr int kMaxDepth = 512;

    void skip_space() {
        while (pos_ < text_.size() && is_space(text_[pos_])) {
            if (text_[pos_] == '\n') ++line_;
            ++pos_;
        }
    }

    SNode read_list() {
        // precondition: text_[pos_] == '('
        if (++depth_ > kMaxDepth) throw ParseError("nesting too deep", line_);
        if (arena_ && depth_ > 1) {
            const auto level = static_cast<std::size_t>(depth_ - 2);
            if (level == scratch_.size()) scratch_.emplace_back();
            SNode& temp = scratch_[level];
            read_contents(temp);
            SNode node{.is_list = true, .line = temp.line, .atom = {}, .items = std::pmr::vector<SNode>(arena_)};
            node.items.assign(std::make_move_iterator(temp.items.begin()), std::make_move_iterator(temp.items.end()));
            temp.items.clear();
            return node;
        }
        SNode node;
        read_contents(node);
        return node;
    }

    void read_contents(SNode& node) {
        node.is_list = true;
        node.line = line_;
        ++pos_;
        for (;;) {
            skip_space();
            if (pos_ >= text_.size())
                throw ParseError("unterminated list (opened on line " + std::to_string(node.line) + ")", line_);
            char c = text_[pos_];
            if (c == ')') {
                ++pos_;
                --depth_;
                return;
            }
            read_item(node);
        }
    }

    // One element of `node` at pos_ (not its closing ')'), with the filters applied.
    void read_item(SNode& node) {
        char c = text_[pos_];
        if (c == '(') {
            if (keep_ && depth_ == 1) {
                std::size_t save = pos_;
                int save_line = line_;
                std::string_view kw = peek_keyword();
                if (!keep_(kw)) {
                    skip_list(save_line);
                    node.items.push_back(skipped_list(kw, save_line, save, pos_));
                    return;
                }
                pos_ = save;
                line_ = save_line;
            } else if (nested_ && depth_ == 2 && filtered_parent(node.head())) {
                std::size_t save = pos_;
                int save_line = line_;
                std::string_view kw = peek_keyword();
                skip_list(save_line);
                if (!nested_(node.head(), kw, text_.substr(save, pos_ - save))) {
                    // The board loader needs no placeholder for ignored graphics.
                    // Keep position 1 for the library name even on malformed input.
                    if (!arena_ || node.head() != "footprint" || node.size() < 2 || kw == "pad" ||
                        kw == "at" || kw == "layer" || kw == "uuid" || kw == "property" || kw == "fp_text")
                        node.items.push_back(skipped_list(kw, save_line, save, pos_));
                    return;
                }
                pos_ = save;
                line_ = save_line;
            }
            node.items.push_back(read_list());
            return;
        }
        node.items.push_back(read_atom());
    }

    // At '(': the unquoted keyword that follows (possibly empty). Moves past it.
    std::string_view peek_keyword() {
        ++pos_;
        skip_space();
        std::size_t start = pos_;
        while (pos_ < text_.size() && !is_space(text_[pos_]) && text_[pos_] != '(' && text_[pos_] != ')' && text_[pos_] != '"')
            ++pos_;
        return text_.substr(start, pos_ - start);
    }

    // A list that isn't built: its keyword, and where it is in the text.
    static SNode skipped_list(std::string_view kw, int line, std::size_t begin, std::size_t end) {
        SNode node;
        node.is_list = true;
        node.skipped = true;
        node.line = line;
        node.raw_begin = begin;
        node.raw_end = end;
        SNode head;
        head.line = line;
        head.atom = std::string(kw);
        node.items.push_back(std::move(head));
        return node;
    }

    // Past the end of the list (opened on `line`) whose keyword has just been read, counting
    // lines; strings may hold parentheses and escaped quotes.
    void skip_list(int line) {
        scan::Cursor cursor(text_, pos_);
        std::size_t string_end = 0;
        for (int depth = 1; depth > 0;) {
            const std::size_t at = cursor.next();
            if (at == text_.size()) throw ParseError("unterminated list (opened on line " + std::to_string(line) + ")", line_);
            pos_ = at + 1;
            switch (text_[at]) {
                case '(': ++depth; break;
                case ')': --depth; break;
                case '\n': ++line_; break;
                default:  // a quote
                    if (scan::starts_string(text_.data(), at, string_end)) {
                        const int opened = line_;
                        const std::size_t close = cursor.close_quote(at, line_);
                        if (close == text_.size()) throw ParseError("unterminated quoted string", opened);
                        pos_ = close + 1;
                        string_end = pos_;
                    }
                    break;
            }
        }
    }

    SNode read_atom() {
        SNode a;
        a.line = line_;
        if (text_[pos_] == '"') {
            ++pos_;
            std::string s;
            bool ascii = true;
            for (;;) {
                if (pos_ >= text_.size()) throw ParseError("unterminated quoted string", a.line);
                char c = text_[pos_++];
                if (c == '"') break;
                if (c == '\n') ++line_;
                if (c == '\\' && pos_ < text_.size()) {
                    char e = text_[pos_];
                    switch (e) {
                        case '"': s += '"'; ++pos_; continue;
                        case '\\': s += '\\'; ++pos_; continue;
                        case 'a': s += '\a'; ++pos_; continue;
                        case 'b': s += '\b'; ++pos_; continue;
                        case 'f': s += '\f'; ++pos_; continue;
                        case 'v': s += '\v'; ++pos_; continue;
                        case 'n': s += '\n'; ++pos_; continue;
                        case 't': s += '\t'; ++pos_; continue;
                        case 'r': s += '\r'; ++pos_; continue;
                        default:
                            // DSNLEXER reads a byte from at most two hex
                            // digits or three octal digits. A bare \x is x.
                            if (e == 'x' || (e >= '0' && e <= '7')) {
                                const bool hex = e == 'x';
                                if (hex) ++pos_;
                                const char* first = text_.data() + pos_;
                                const auto remaining = text_.size() - pos_;
                                const auto count = std::min<std::size_t>(remaining, hex ? 2 : 3);
                                unsigned value = 0;
                                const auto end = std::from_chars(first, first + count, value, hex ? 16 : 8).ptr;
                                pos_ += static_cast<std::size_t>(end - first);
                                s += end == first ? 'x' : static_cast<char>(value & 255u);
                                ascii = ascii && value < 0x80;
                                continue;
                            }
                            break;  // unknown escape: keep the backslash literally
                    }
                }
                ascii = ascii && static_cast<unsigned char>(c) < 0x80;
                s += c;
            }
            if (!ascii && !valid_utf8(s)) throw ParseError("invalid UTF-8 in a string", a.line);
            a.atom = std::move(s);
            a.quoted = true;
            return a;
        }
        std::size_t start = pos_;
        unsigned char bits = 0;
        while (pos_ < text_.size() && !is_space(text_[pos_]) && text_[pos_] != '(' && text_[pos_] != ')') bits |= static_cast<unsigned char>(text_[pos_++]);
        a.atom = std::string(text_.substr(start, pos_ - start));
        if (bits >= 0x80 && !valid_utf8(a.atom)) throw ParseError("invalid UTF-8 in a string", a.line);
        return a;
    }
};
}  // namespace

const std::string& SNode::head() const {
    if (!is_list || items.empty() || items[0].is_list) return kEmpty;
    return items[0].atom;
}

const SNode* SNode::find(std::string_view key) const {
    for (const auto& c : items)
        if (c.is_list && c.head() == key) return &c;
    return nullptr;
}

std::vector<const SNode*> SNode::find_all(std::string_view key) const {
    std::vector<const SNode*> out;
    for (const auto& c : items)
        if (c.is_list && c.head() == key) out.push_back(&c);
    return out;
}

const std::string& SNode::atom_at(std::size_t i) const {
    if (i >= items.size()) throw ParseError("'" + head() + "' is missing item " + std::to_string(i), line);
    if (items[i].is_list)
        throw ParseError("'" + head() + "' item " + std::to_string(i) + " should be an atom", items[i].line);
    return items[i].atom;
}

double SNode::number_at(std::size_t i) const {
    const std::string& s = atom_at(i);
    double v = 0;
    if (!parse_number(s, v)) throw ParseError("'" + head() + "' expected a number, got '" + s + "'", items[i].line);
    return v;
}

bool parse_number(std::string_view s, double& out) {
    if (s.empty() || s.size() > 64) return false;
    // from_chars accepts a minus sign. Remove one plus sign only.
    if (s.front() == '+') {
        s.remove_prefix(1);
        if (s.empty() || s.front() == '-') return false;
    }
    double v = 0;
    const char* end = s.data() + s.size();
    const auto [ptr, ec] = std::from_chars(s.data(), end, v, std::chars_format::general);
    if (ec != std::errc() || ptr != end || !std::isfinite(v)) return false;
    // Keep the old range error for exponents that give a subnormal number.
    if (v != 0 && std::abs(v) < std::numeric_limits<double>::min()) return false;
    out = v;
    return true;
}

std::size_t leading_atoms(std::string_view list, std::span<SNode> out) { return Reader(list, nullptr).read_leading(out); }

SNode parse_sexpr(std::string_view text) { return Reader(text, nullptr).read_top(); }

SNode parse_sexpr(std::string_view text, KeepFn keep) { return Reader(text, keep).read_top(); }

void append_element(std::string_view text, const ParseFilter& filter, const std::vector<scan::Element>& elements,
                    std::size_t i, SNode& root) {
    Reader(text, filter).read_elements(elements, i, i + 1, root);
}

void parse_elements(std::string_view text, const ParseFilter& filter, const std::vector<scan::Element>& elements,
                    unsigned threads, SNode& root) {
    if (threads <= 1 || elements.size() < 2) {
        Reader(text, filter).read_elements(elements, 0, elements.size(), root);
        return;
    }
    std::vector<std::size_t> cut{0};
    for (unsigned t = 1; t < threads; ++t) {
        const std::size_t target = text.size() / threads * t;
        auto it = std::lower_bound(elements.begin(), elements.end(), target,
                                   [](const scan::Element& e, std::size_t at) { return e.begin < at; });
        cut.push_back(static_cast<std::size_t>(it - elements.begin()));
    }
    cut.push_back(elements.size());
    std::vector<SNode> parts(threads);
    run_parallel(threads, [&](unsigned t) { Reader(text, filter).read_elements(elements, cut[t], cut[t + 1], parts[t]); });
    for (auto& p : parts)
        for (auto& c : p.items) root.items.push_back(std::move(c));
}

std::optional<SNode> parse_in_parallel(std::string_view text, const ParseFilter& filter, unsigned threads, unsigned scan_chunks,
                                       double* scan_seconds, NodeArenas* arenas) {
    const auto t0 = std::chrono::steady_clock::now();
    const std::optional<scan::TopLevel> top = scan::top_level(text, scan_chunks);
    if (scan_seconds) *scan_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (!top) return std::nullopt;
    const auto& elements = top->elements;
    // Runs of about equal size in bytes, one per thread.
    std::vector<std::size_t> cut{0};
    for (unsigned t = 1; t < threads; ++t) {
        const std::size_t target = text.size() / threads * t;
        auto it = std::lower_bound(elements.begin(), elements.end(), target, [](const scan::Element& e, std::size_t at) { return e.begin < at; });
        cut.push_back(static_cast<std::size_t>(it - elements.begin()));
    }
    cut.push_back(elements.size());
    std::vector<SNode> parts(threads);
    try {
        if (arenas) arenas->resize(threads);
        run_parallel(threads, [&](unsigned t) {
            Reader(text, filter, arenas ? &(*arenas)[t] : nullptr).read_elements(elements, cut[t], cut[t + 1], parts[t]);
        });
    } catch (const ParseError&) {
        return std::nullopt;
    }
    SNode root;
    root.is_list = true;
    root.line = top->line;
    root.items.reserve(elements.size());
    for (auto& p : parts)
        for (auto& c : p.items) root.items.push_back(std::move(c));
    return root;
}

SNode parse_sexpr(std::string_view text, const ParseFilter& filter) { return parse_sexpr(text, filter, nullptr); }

static SNode parse_filtered(std::string_view text, const ParseFilter& filter, StageTimes* times, unsigned threads, NodeArenas* arenas) {
    const auto t0 = std::chrono::steady_clock::now();
    double scan = 0;
    // The scan is its own stage; the rest of the time (building the tree) is parsing.
    auto account = [&] {
        if (!times) return;
        const double total = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        (*times)[Stage::Scan] += scan;
        (*times)[Stage::Parse] += std::max(0.0, total - scan);
    };
    const unsigned n = reader_threads(text.size(), threads, std::thread::hardware_concurrency());
    if (n > 1) {
        if (std::optional<SNode> root = parse_in_parallel(text, filter, n, n, &scan, arenas)) {
            account();
            return std::move(*root);
        }
        // Else the plain reader reads it, or reports the error precisely.
    }
    if (arenas) {
        arenas->clear();
        arenas->emplace_back();
    }
    SNode root = Reader(text, filter, arenas ? &arenas->front() : nullptr).read_top();
    account();
    return root;
}

SNode parse_sexpr(std::string_view text, const ParseFilter& filter, StageTimes* times, unsigned threads) {
    return parse_filtered(text, filter, times, threads, nullptr);
}

SNode parse_board_tree(std::string_view text, const ParseFilter& filter, StageTimes* times, unsigned threads, NodeArenas& arenas) {
    return parse_filtered(text, filter, times, threads, &arenas);
}

unsigned reader_threads(std::size_t bytes, unsigned wanted, unsigned cores) {
    constexpr std::size_t kLarge = std::size_t{4} << 20, kShare = std::size_t{1} << 19;
    if (bytes < kLarge) return 1;
    if (wanted == 0) wanted = std::clamp(cores, 1u, 8u);
    return static_cast<unsigned>(std::min<std::size_t>(wanted, bytes / kShare));
}

}  // namespace hd
