// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/sexpr.hpp"

#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "parallel.hpp"
#include "scan.hpp"
#include "sexpr_parallel.hpp"

namespace hd {

namespace {
const std::string kEmpty;

using scan::is_space;

class Reader {
public:
    Reader(std::string_view t, KeepFn keep) : text_(t), keep_(keep) {}
    Reader(std::string_view t, const ParseFilter& f) : text_(t), keep_(f.top), nested_(f.nested) {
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

private:
    std::string_view text_;
    KeepFn keep_ = nullptr;
    std::string_view parents_[4];
    NestedKeepFn nested_ = nullptr;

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
        SNode node;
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
                return node;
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
        for (int depth = 1; depth > 0;) {
            const std::size_t at = cursor.next();
            if (at == text_.size()) throw ParseError("unterminated list (opened on line " + std::to_string(line) + ")", line_);
            pos_ = at + 1;
            switch (text_[at]) {
                case '(': ++depth; break;
                case ')': --depth; break;
                case '\n': ++line_; break;
                default: {  // a quote
                    const int opened = line_;
                    if (cursor.close_quote(at, line_) == text_.size()) throw ParseError("unterminated quoted string", opened);
                }
            }
        }
    }

    SNode read_atom() {
        SNode a;
        a.line = line_;
        if (text_[pos_] == '"') {
            ++pos_;
            std::string s;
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
                        case 'n': s += '\n'; ++pos_; continue;
                        case 't': s += '\t'; ++pos_; continue;
                        case 'r': s += '\r'; ++pos_; continue;
                        default: break;  // keep the backslash literally
                    }
                }
                s += c;
            }
            a.atom = std::move(s);
            a.quoted = true;
            return a;
        }
        std::size_t start = pos_;
        while (pos_ < text_.size() && !is_space(text_[pos_]) && text_[pos_] != '(' && text_[pos_] != ')') ++pos_;
        a.atom = std::string(text_.substr(start, pos_ - start));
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
    {
        // The common case, quickly: plain decimals (what KiCad writes).
        const char* b = s.data();
        const char* e = b + s.size();
        if (*b == '+') ++b;
        double v = 0;
        auto [ptr, ec] = std::from_chars(b, e, v, std::chars_format::fixed);
        if (ec == std::errc() && ptr == e && b != e && std::isfinite(v)) {
            out = v;
            return true;
        }
    }
    // reject inf/nan and hex spellings that strtod accepts
    for (char c : s)
        if (c == 'n' || c == 'N' || c == 'i' || c == 'I' || c == 'x' || c == 'X') return false;
    char buf[65];
    s.copy(buf, s.size());
    buf[s.size()] = '\0';
    char* end = nullptr;
    errno = 0;
    double v = std::strtod(buf, &end);
    if (end != buf + s.size() || errno == ERANGE || !std::isfinite(v)) return false;
    out = v;
    return true;
}

SNode parse_sexpr(std::string_view text) { return Reader(text, nullptr).read_top(); }

SNode parse_sexpr(std::string_view text, KeepFn keep) { return Reader(text, keep).read_top(); }

std::optional<SNode> parse_in_parallel(std::string_view text, const ParseFilter& filter, unsigned threads, unsigned scan_chunks,
                                       double* scan_seconds) {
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
        run_parallel(threads, [&](unsigned t) { Reader(text, filter).read_elements(elements, cut[t], cut[t + 1], parts[t]); });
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

SNode parse_sexpr(std::string_view text, const ParseFilter& filter, StageTimes* times, unsigned threads) {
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
        if (std::optional<SNode> root = parse_in_parallel(text, filter, n, n, &scan)) {
            account();
            return std::move(*root);
        }
        // Else the plain reader reads it, or reports the error precisely.
    }
    SNode root = Reader(text, filter).read_top();
    account();
    return root;
}

unsigned reader_threads(std::size_t bytes, unsigned wanted, unsigned cores) {
    constexpr std::size_t kLarge = std::size_t{4} << 20, kShare = std::size_t{1} << 19;
    if (bytes < kLarge) return 1;
    if (wanted == 0) wanted = std::clamp(cores, 1u, 8u);
    return static_cast<unsigned>(std::min<std::size_t>(wanted, bytes / kShare));
}

}  // namespace hd
