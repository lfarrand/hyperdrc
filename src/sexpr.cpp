// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/sexpr.hpp"
#include "utf8.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <limits>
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

// A quote in a bare atom is data. Only whitespace and parentheses end it.
constexpr auto atom_end = [] {
    std::array<bool, 256> ends{};
    for (unsigned i = 0; i < ends.size(); ++i)
        ends[i] = is_space(static_cast<char>(i)) || i == '(' || i == ')';
    return ends;
}();

class Reader {
public:
    Reader(std::string_view t, const KeepFn& keep) : text_(t), keep_(keep) {}
    Reader(std::string_view t, const ParseFilter& f, std::pmr::memory_resource* arena = nullptr)
        : text_(t), keep_(f.top), nested_(f.nested), nested_kw_(f.nested_kw), fast_skip_(f.fast_skip), direct_(f.direct),
          keep_drawing_ids_(f.keep_drawing_ids), arena_(arena) {
        for (int i = 0; i < 4; ++i) parents_[i] = f.parents[i];
    }

    SNode read_top(int line = 1, int start_depth = 0) {
        line_ = line;
        depth_ = start_depth;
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
            if (text_[pos_] == '(') into.items.push_back(read_list());
            else read_atom(into.items.emplace_back());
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
            out[n] = SNode{};
            read_atom(out[n]);
        }
        return n;
    }

private:
    std::string_view text_;
    KeepFn keep_;
    std::string_view parents_[4];
    NestedKeepFn nested_;
    NestedKwFn nested_kw_;
    FastSkipFn fast_skip_ = nullptr;
    NestedKeepFn direct_;
    bool keep_drawing_ids_ = false;

    std::pmr::memory_resource* arena_ = nullptr;
    // Reuse the growing list at each depth. Only its final contents go in the
    // arena. Otherwise a doubling vector would leave all its old buffers there.
    std::deque<SNode> scratch_;

    std::size_t pos_ = 0;
    int line_ = 1;
    int depth_ = 0;
    // Real board files nest < 20 deep. The reader recurses per level, so keep the cap well
    // inside a 1 MB default stack (Windows) to reject hostile input instead of crashing.
    static constexpr int kMaxDepth = 512;

    void skip_space() {
        const char* d = text_.data();
        const std::size_t n = text_.size();
        std::size_t p = pos_;
        while (p < n && static_cast<unsigned char>(d[p]) <= ' ') {
            const char c = d[p];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
                ++p;
            } else if (c == '\n') {
                ++line_;
                ++p;
            } else {
                break;
            }
        }
        pos_ = p;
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
        bool filter_children = false;
        bool parent_is_fp = false;
        std::string_view parent_kw;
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
            read_item(node, filter_children, parent_is_fp, parent_kw);
            if (node.items.size() == 1 && nested_ && depth_ == 2 && !node.items[0].is_list) {
                for (const auto& p : parents_)
                    if (!p.empty() && node.items[0].atom == p) {
                        parent_kw = p;  // points into parents_ (stable across node.items reallocations)
                        filter_children = true;
                        parent_is_fp = (p == "footprint");
                        break;
                    }
            }
        }
    }

    // One element of `node` at pos_ (not its closing ')'), with the filters applied.
    void read_item(SNode& node, bool filter_children, bool parent_is_fp, std::string_view parent_kw) {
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
            } else if (filter_children) {
                std::size_t save = pos_;
                int save_line = line_;
                std::string_view kw = peek_keyword();
                if (fast_skip_ && arena_ && parent_is_fp && node.size() >= 2 && pos_ == save + 1 + kw.size()) {
                    const int fast = fast_skip_(parent_kw, kw, text_, pos_, line_);
                    if (fast == 1) return;
                    if (fast == 2) {
                        node.items.push_back(skipped_list(kw, save_line, save, pos_));
                        return;
                    }
                }
                const int quick = nested_kw_ ? nested_kw_(parent_kw, kw) : 0;
                if (quick > 0) {
                    pos_ = save;
                    line_ = save_line;
                } else {
                    skip_list(save_line);
                    if (!quick && direct_ && direct_(parent_kw, kw, text_.substr(save, pos_ - save))) {
                        node.items.push_back(skipped_list(kw, save_line, save, pos_));
                        node.items.back().direct = true;
                        return;
                    }
                    if (quick < 0 || !nested_(parent_kw, kw, text_.substr(save, pos_ - save))) {
                        // The board loader needs no placeholder for ignored graphics.
                        // Keep position 1 for the library name even on malformed input.
                        const bool keep_placeholder =
                            !arena_ || !parent_is_fp || node.size() < 2 ||
                            (keep_drawing_ids_ && (kw == "image" || kw == "point")) ||
                            (!kw.empty() &&
                             ((kw[0] == 'p' && (kw == "pad" || kw == "property")) ||
                              (kw[0] == 'a' && kw == "at") ||
                              (kw[0] == 'l' && kw == "layer") ||
                              (kw[0] == 'u' && kw == "uuid") ||
                              (kw[0] == 'f' && kw.size() == 7 && kw[3] == 't' && kw == "fp_text")));
                        if (keep_placeholder)
                            node.items.push_back(skipped_list(kw, save_line, save, pos_));
                        return;
                    }
                    pos_ = save;
                    line_ = save_line;
                }
            }
            node.items.push_back(read_list());
            return;
        }
        read_atom(node.items.emplace_back());
    }

    // At '(': the unquoted keyword that follows (possibly empty). Moves past it.
    std::string_view peek_keyword() {
        ++pos_;
        skip_space();
        const char* const d = text_.data();
        const std::size_t n = text_.size();
        const std::size_t start = pos_;
        // As in read_atom, a quote starts a string only at the start of the word.
        if (start < n && d[start] == '"') return {};
        std::size_t p = start;
        while (p < n && static_cast<unsigned char>(d[p]) > ')') ++p;
        while (p < n && !is_space(d[p]) && d[p] != '(' && d[p] != ')') ++p;
        pos_ = p;
        return {d + start, p - start};
    }

    // A list that isn't built: its keyword, and where it is in the text.
    SNode skipped_list(std::string_view kw, int line, std::size_t begin, std::size_t end) const {
        SNode node{.is_list = true,
                   .skipped = true,
                   .line = line,
                   .raw_begin = begin,
                   .raw_end = end,
                   .atom = {},
                   .items = arena_ ? std::pmr::vector<SNode>(arena_) : std::pmr::vector<SNode>()};
        node.items.reserve(1);
        SNode& head = node.items.emplace_back();
        head.line = line;
        head.atom.assign(kw);
        return node;
    }

    static inline int count_bits(std::uint64_t m) {
        int c = 0;
        while (m) {
            ++c;
            m &= m - 1;
        }
        return c;
    }

    // Past the end of the list (opened on `line`) whose keyword has just been read, counting
    // lines; strings may hold parentheses and escaped quotes.
    void skip_list(int line) {
        const char* const d = text_.data();
        const std::size_t n = text_.size();
        std::size_t base = pos_;
        std::size_t string_end = 0;
        int depth = 1;
        int ln = line_;
        constexpr std::size_t kChunk = scan::kBlock;
#if defined(HD_SCAN_SSE2)
        const __m128i kLParen = _mm_set1_epi8('(');
        const __m128i kRParen = _mm_set1_epi8(')');
        const __m128i kQuote = _mm_set1_epi8('"');
        const __m128i kNewline = _mm_set1_epi8('\n');
#endif
        auto load_masks = [&](std::size_t b, std::uint64_t& m_lp, std::uint64_t& m_rp, std::uint64_t& m_q,
                              std::uint64_t& m_nl) {
            const std::size_t left = n - b;
            char tail[kChunk];
            const char* p = d + b;
            if (left < kChunk) {
                std::memset(tail, 0, kChunk);
                std::memcpy(tail, p, left);
                p = tail;
            }
#if defined(HD_SCAN_SSE2)
            m_lp = m_rp = m_q = m_nl = 0;
            for (int k = 0; k < 4; ++k) {
                const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 16 * k));
                const __m128i lp = _mm_cmpeq_epi8(v, kLParen);
                const __m128i rp = _mm_cmpeq_epi8(v, kRParen);
                const __m128i q = _mm_cmpeq_epi8(v, kQuote);
                const __m128i nl = _mm_cmpeq_epi8(v, kNewline);
                m_lp |= std::uint64_t{static_cast<std::uint32_t>(_mm_movemask_epi8(lp))} << (16 * k);
                m_rp |= std::uint64_t{static_cast<std::uint32_t>(_mm_movemask_epi8(rp))} << (16 * k);
                m_q |= std::uint64_t{static_cast<std::uint32_t>(_mm_movemask_epi8(q))} << (16 * k);
                m_nl |= std::uint64_t{static_cast<std::uint32_t>(_mm_movemask_epi8(nl))} << (16 * k);
            }
#else
            const std::uint64_t all = scan::mask_wide(p);
            m_lp = m_rp = m_q = m_nl = 0;
            for (std::uint64_t m = all; m; m &= m - 1) {
                const unsigned bit = static_cast<unsigned>(std::countr_zero(m));
                const std::uint64_t b1 = std::uint64_t{1} << bit;
                if (p[bit] == '\n') m_nl |= b1;
                else if (p[bit] == '(') m_lp |= b1;
                else if (p[bit] == ')') m_rp |= b1;
                else m_q |= b1;
            }
#endif
        };
        std::uint64_t m_lp = 0, m_rp = 0, m_q = 0, m_nl = 0, m_tok = 0;
        if (base < n) {
            load_masks(base, m_lp, m_rp, m_q, m_nl);
            m_tok = m_lp | m_rp | m_q;
        }
        while (depth > 0) {
            while (m_tok == 0) {
                ln += count_bits(m_nl);
                if (n - base <= kChunk) {
                    line_ = ln;
                    throw ParseError("unterminated list (opened on line " + std::to_string(line) + ")", line_);
                }
                base += kChunk;
                load_masks(base, m_lp, m_rp, m_q, m_nl);
                // Fast path for quote-free deep chunks (e.g., filled_polygon (xy ...) lists):
                // if depth stays >= 1 across all ')' in this 64-byte chunk, update depth & line count in bulk.
                while (m_q == 0 && depth >= 2 && n - base > kChunk) {
                    if (m_rp == 0) {
                        depth += count_bits(m_lp);
                        ln += count_bits(m_nl);
                        base += kChunk;
                        load_masks(base, m_lp, m_rp, m_q, m_nl);
                        continue;
                    }
                    const std::uint64_t b0 = m_rp & (~m_rp + 1);
                    const std::uint64_t r1 = m_rp ^ b0;
                    if (r1 == 0) {
                        depth += count_bits(m_lp) - 1;
                        ln += count_bits(m_nl);
                        base += kChunk;
                        load_masks(base, m_lp, m_rp, m_q, m_nl);
                        continue;
                    }
                    const std::uint64_t b1 = r1 & (~r1 + 1);
                    const std::uint64_t r2 = r1 ^ b1;
                    if (r2 == 0) {
                        if (depth >= 3 || (m_lp & (b1 - 1)) != 0) {
                            depth += count_bits(m_lp) - 2;
                            ln += count_bits(m_nl);
                            base += kChunk;
                            load_masks(base, m_lp, m_rp, m_q, m_nl);
                            continue;
                        }
                        break;
                    }
                    const std::uint64_t b2 = r2 & (~r2 + 1);
                    if ((r2 ^ b2) == 0) {
                        const bool ok = depth >= 4 || (depth == 3 && (m_lp & (b2 - 1)) != 0) ||
                                        ((m_lp & (b1 - 1)) != 0 &&
                                         (((m_lp & (b2 - 1)) & ((m_lp & (b2 - 1)) - 1)) != 0));
                        if (ok) {
                            depth += count_bits(m_lp) - 3;
                            ln += count_bits(m_nl);
                            base += kChunk;
                            load_masks(base, m_lp, m_rp, m_q, m_nl);
                            continue;
                        }
                    }
                    break;
                }
                m_tok = m_lp | m_rp | m_q;
            }
            const unsigned bit = static_cast<unsigned>(std::countr_zero(m_tok));
            const std::uint64_t bmask = std::uint64_t{1} << bit;
            m_tok &= m_tok - 1;
            if (m_lp & bmask) {
                ++depth;
            } else if (m_rp & bmask) {
                if (--depth == 0) {
                    const std::uint64_t before = bmask - 1;
                    line_ = ln + count_bits(m_nl & before);
                    pos_ = base + bit + 1;
                    return;
                }
            } else {
                const std::size_t at = base + bit;
                if (at == 0 || d[at - 1] == ' ' || scan::starts_string(d, at, string_end)) {
                    const std::size_t open = at;
                    const int open_ln = ln;
                    const std::uint64_t open_nl = m_nl;
                    const unsigned open_bit = bit;
                    // Inside a quoted string only '"' matters; drop paren bits in this chunk.
                    std::uint64_t mq = m_q & ~((bmask << 1) - 1);
                    for (;;) {
                        while (mq == 0) {
                            ln += count_bits(m_nl);
                            if (n - base <= kChunk) {
                                const std::uint64_t before = open_bit ? ((std::uint64_t{1} << open_bit) - 1) : 0;
                                line_ = ln;
                                throw ParseError("unterminated quoted string", open_ln + count_bits(open_nl & before));
                            }
                            base += kChunk;
                            load_masks(base, m_lp, m_rp, m_q, m_nl);
                            mq = m_q;
                        }
                        const unsigned qbit = static_cast<unsigned>(std::countr_zero(mq));
                        mq &= mq - 1;
                        const std::size_t qat = base + qbit;
                        bool end_str = (qat == open + 1 || d[qat - 1] != '\\');
                        if (!end_str) {
                            std::size_t k = qat;
                            while (k > open + 1 && d[k - 1] == '\\') --k;
                            end_str = (qat - k) % 2 == 0;
                        }
                        if (end_str) {
                            string_end = qat + 1;
                            m_tok = qbit == 63 ? 0 : ((m_lp | m_rp | m_q) & (~std::uint64_t{0} << (qbit + 1)));
                            break;
                        }
                    }
                }
            }
        }
    }

    // Fill a fresh node in place. Most atoms fit in the string itself.
    void read_atom(SNode& a) {
        a.line = line_;
        const char* d = text_.data();
        const std::size_t n = text_.size();
        if (d[pos_] == '"') {
            ++pos_;
            a.quoted = true;
            // Most strings are layer names or UUIDs. Copy the whole span
            // once. Leave escapes and line counts to the decoder below.
            const auto start = pos_;
            auto end = start;
#if defined(HD_SCAN_SSE2)
            const __m128i kQuote = _mm_set1_epi8('"');
            const __m128i kSlash = _mm_set1_epi8('\\');
            const __m128i kNl = _mm_set1_epi8('\n');
            while (end + 16 <= n) {
                const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(d + end));
                const __m128i bad = _mm_or_si128(
                    _mm_or_si128(_mm_cmpeq_epi8(v, kQuote), _mm_cmpeq_epi8(v, kSlash)),
                    _mm_cmpeq_epi8(v, kNl));
                const unsigned mask = static_cast<unsigned>(_mm_movemask_epi8(_mm_or_si128(bad, v)));
                if (mask) {
                    end += static_cast<std::size_t>(std::countr_zero(mask));
                    break;
                }
                end += 16;
            }
#endif
            while (end < n) {
                const auto c = static_cast<unsigned char>(d[end]);
                if (c == '"' || c == '\\' || c == '\n' || c >= 0x80) break;
                ++end;
            }
            auto& s = a.atom;
            s.assign(text_.substr(start, end - start));
            pos_ = end;
            if (pos_ < text_.size() && text_[pos_] == '"') {
                ++pos_;
                return;
            }
            bool ascii = true;
            for (;;) {
                if (pos_ >= n) throw ParseError("unterminated quoted string", a.line);
                char c = d[pos_++];
                if (c == '"') break;
                if (c == '\n') ++line_;
                if (c == '\\' && pos_ < n) {
                    char e = d[pos_];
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
                                const char* first = d + pos_;
                                const auto remaining = n - pos_;
                                const auto count = std::min<std::size_t>(remaining, hex ? 2 : 3);
                                unsigned value = 0;
                                const auto escape_end = std::from_chars(first, first + count, value, hex ? 16 : 8).ptr;
                                pos_ += static_cast<std::size_t>(escape_end - first);
                                s += escape_end == first ? 'x' : static_cast<char>(value & 255u);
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
            return;
        }
        auto end = pos_;
        unsigned char bits = 0;
        while (end < text_.size()) {
            const auto c = static_cast<unsigned char>(text_[end]);
            if (atom_end[c]) break;
            bits |= c;
            ++end;
        }
        a.atom.assign(text_.substr(pos_, end - pos_));
        pos_ = end;
        if (bits >= 0x80 && !valid_utf8(a.atom)) throw ParseError("invalid UTF-8 in a string", a.line);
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

SNode parse_sexpr_at(std::string_view text, int line) { return Reader(text, nullptr).read_top(line); }

SNode parse_sexpr_at(std::string_view text, const ParseFilter& filter, int line) {
    return Reader(text, filter).read_top(line, 1);
}

SNode parse_sexpr(std::string_view text) { return parse_sexpr_at(text, 1); }

SNode parse_sexpr(std::string_view text, KeepFn keep) { return Reader(text, keep).read_top(); }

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
