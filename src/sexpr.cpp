// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/sexpr.hpp"

#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <string>

namespace hd {

namespace {
const std::string kEmpty;

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; }

class Reader {
public:
    Reader(std::string_view t, KeepFn keep) : text_(t), keep_(keep) {}
    Reader(std::string_view t, const ParseFilter& f) : text_(t), keep_(f.top), parent_(f.parent), nested_(f.nested) {}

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
    std::string_view parent_;
    NestedKeepFn nested_ = nullptr;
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
            if (c == '(') {
                if (keep_ && depth_ == 1) {
                    std::size_t save = pos_;
                    int save_line = line_;
                    std::string_view kw = peek_keyword();
                    if (!keep_(kw)) {
                        node.items.push_back(skip_list(kw, save_line));
                        continue;
                    }
                    pos_ = save;
                    line_ = save_line;
                } else if (nested_ && depth_ == 2 && node.head() == parent_) {
                    std::size_t save = pos_;
                    int save_line = line_;
                    std::string_view kw = peek_keyword();
                    SNode skipped = skip_list(kw, save_line);
                    if (!nested_(kw, text_.substr(save, pos_ - save))) {
                        node.items.push_back(std::move(skipped));
                        continue;
                    }
                    pos_ = save;
                    line_ = save_line;
                }
                node.items.push_back(read_list());
                continue;
            }
            node.items.push_back(read_atom());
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
        while (depth > 0) {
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

SNode parse_sexpr(std::string_view text, const ParseFilter& filter) { return Reader(text, filter).read_top(); }

}  // namespace hd
