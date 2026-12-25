// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/sexpr.hpp"
#include "utf8.hpp"

#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <exception>
#include <string>
#include <thread>
#include <vector>

namespace hd {

namespace {
const std::string kEmpty;

// The characters skip_list must look at.
struct SpecialChars {
    bool t[256] = {};
    constexpr SpecialChars() { t['('] = t[')'] = t['"'] = t['\n'] = true; }
    constexpr bool operator[](unsigned char c) const { return t[c]; }
};
constexpr SpecialChars kSpecial;

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; }

class Reader {
public:
    friend SNode parallel_parse(std::string_view, const ParseFilter&, unsigned, double&);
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
                    node.items.push_back(skip_list(kw, save_line));
                    node.items.back().raw_begin = save;
                    node.items.back().raw_end = pos_;
                    return;
                }
                pos_ = save;
                line_ = save_line;
            } else if (nested_ && depth_ == 2 && filtered_parent(node.head())) {
                std::size_t save = pos_;
                int save_line = line_;
                std::string_view kw = peek_keyword();
                SNode skipped = skip_list(kw, save_line);
                skipped.raw_begin = save;
                skipped.raw_end = pos_;
                if (!nested_(node.head(), kw, text_.substr(save, pos_ - save))) {
                    node.items.push_back(std::move(skipped));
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

    // Reads the elements of the top-level list that start at `starts` (positions and their
    // lines), as read_list would: for parsing parts of a file on several threads.
    void read_children(const std::vector<std::pair<std::size_t, int>>& starts, std::size_t from, std::size_t to, SNode& into) {
        depth_ = 1;
        for (std::size_t k = from; k < to; ++k) {
            pos_ = starts[k].first;
            line_ = starts[k].second;
            read_item(into);
        }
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

    // Past the end of the list whose keyword has just been read, counting lines; strings may
    // hold parentheses and escaped quotes.
    SNode skip_list(std::string_view kw, int line) {
        SNode node;
        node.is_list = true;
        node.skipped = true;
        node.line = line;
        SNode head;
        head.line = line;
        head.atom = std::string(kw);
        node.items.push_back(std::move(head));
        int depth = 1;
        const char* const data = text_.data();
        const std::size_t size = text_.size();
        while (depth > 0) {
            while (pos_ < size && !kSpecial[static_cast<unsigned char>(data[pos_])]) ++pos_;  // the bulk, quickly
            if (pos_ >= text_.size()) throw ParseError("unterminated list (opened on line " + std::to_string(line) + ")", line_);
            char c = text_[pos_++];
            if (c == '(') {
                ++depth;
            } else if (c == ')') {
                --depth;
            } else if (c == '\n') {
                ++line_;
            } else if (c == '"') {
                int sline = line_;
                for (;;) {
                    if (pos_ >= text_.size()) throw ParseError("unterminated quoted string", sline);
                    char q = text_[pos_++];
                    if (q == '"') break;
                    if (q == '\n') ++line_;
                    if (q == '\\' && pos_ < text_.size() && (text_[pos_] == '"' || text_[pos_] == '\\')) ++pos_;
                }
            }
        }
        return node;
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

namespace {

// Large files are parsed on several threads: a quick scan finds where each element of the
// top-level list starts (and on which line), and runs of them are read in parallel.
SNode parallel_parse(std::string_view text, const ParseFilter& filter, unsigned threads, double& scan_seconds) {
    const auto t0 = std::chrono::steady_clock::now();
    const char* d = text.data();
    const std::size_t n = text.size();
    std::size_t pos = 0;
    int line = 1;
    auto space = [&] {
        while (pos < n && is_space(d[pos])) {
            if (d[pos] == '\n') ++line;
            ++pos;
        }
    };
    space();
    if (pos >= n || d[pos] != '(') throw ParseError("expected '('", line);
    SNode root;
    root.is_list = true;
    root.line = line;
    ++pos;
    std::vector<std::pair<std::size_t, int>> starts;
    for (;;) {
        space();
        if (pos >= n) throw ParseError("unterminated list", line);
        if (d[pos] == ')') {
            ++pos;
            break;
        }
        starts.emplace_back(pos, line);
        if (d[pos] == '(') {
            int depth = 0;
            do {
                while (pos < n && !kSpecial[static_cast<unsigned char>(d[pos])]) ++pos;
                if (pos >= n) throw ParseError("unterminated list", line);
                char c = d[pos++];
                if (c == '(') ++depth;
                else if (c == ')') --depth;
                else if (c == '\n') ++line;
                else if (c == '"') {
                    for (;;) {
                        if (pos >= n) throw ParseError("unterminated quoted string", line);
                        char q = d[pos++];
                        if (q == '"') break;
                        if (q == '\n') ++line;
                        if (q == '\\' && pos < n && (d[pos] == '"' || d[pos] == '\\')) ++pos;
                    }
                }
            } while (depth > 0);
        } else if (d[pos] == '"') {
            ++pos;
            for (;;) {
                if (pos >= n) throw ParseError("unterminated quoted string", line);
                char q = d[pos++];
                if (q == '"') break;
                if (q == '\n') ++line;
                if (q == '\\' && pos < n && (d[pos] == '"' || d[pos] == '\\')) ++pos;
            }
        } else {
            while (pos < n && !is_space(d[pos]) && d[pos] != '(' && d[pos] != ')') ++pos;
        }
    }
    space();
    if (pos < n) throw ParseError("unexpected data after top-level list", line);
    scan_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    // Runs of about equal size in bytes, one per thread.
    std::vector<std::size_t> cut{0};
    for (unsigned t = 1; t < threads; ++t) {
        std::size_t target = n * t / threads;
        auto it = std::lower_bound(starts.begin(), starts.end(), std::make_pair(target, 0));
        std::size_t k = static_cast<std::size_t>(it - starts.begin());
        cut.push_back(std::max(k, cut.back()));
    }
    cut.push_back(starts.size());
    std::vector<SNode> parts(threads);
    std::vector<std::exception_ptr> errors(threads);
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t)
        pool.emplace_back([&, t] {
            try {
                parts[t].is_list = true;
                Reader(text, filter).read_children(starts, cut[t], cut[t + 1], parts[t]);
            } catch (...) {
                errors[t] = std::current_exception();
            }
        });
    for (auto& th : pool) th.join();
    for (auto& e : errors)
        if (e) std::rethrow_exception(e);
    root.items.reserve(starts.size());
    for (auto& p : parts)
        for (auto& c : p.items) root.items.push_back(std::move(c));
    return root;
}

}  // namespace

SNode parse_sexpr(std::string_view text, const ParseFilter& filter) { return parse_sexpr(text, filter, nullptr); }

SNode parse_sexpr(std::string_view text, const ParseFilter& filter, StageTimes* times) {
    const auto t0 = std::chrono::steady_clock::now();
    double scan = 0;
    // The scan is its own stage; the rest of the time (building the tree) is parsing.
    auto account = [&] {
        if (!times) return;
        const double total = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        (*times)[Stage::Scan] += scan;
        (*times)[Stage::Parse] += std::max(0.0, total - scan);
    };
    unsigned hw = std::thread::hardware_concurrency();
    if (text.size() >= (std::size_t{4} << 20) && hw > 1) {
        try {
            SNode root = parallel_parse(text, filter, std::min(hw, 8u), scan);
            account();
            return root;
        } catch (const ParseError&) {
            // fall through: the plain reader reports the error precisely
        }
    }
    SNode root = Reader(text, filter).read_top();
    account();
    return root;
}

}  // namespace hd
