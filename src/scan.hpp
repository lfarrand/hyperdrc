// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Finds the structure of an S-expression text quickly: '(' , ')' , '"' and newline, 64 bytes
// at a time (SSE2 on x86-64, NEON on 64-bit ARM, 8-byte words elsewhere), and from it the
// extent of each element of the top-level list, on one or more threads.

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string_view>
#include <vector>

#if !defined(HD_NO_SIMD) && (defined(__SSE2__) || defined(_M_X64))
#define HD_SCAN_SSE2 1
#include <emmintrin.h>
#elif !defined(HD_NO_SIMD) && ((defined(__aarch64__) && !defined(__AARCH64EB__)) || defined(_M_ARM64))
#define HD_SCAN_NEON 1
#include <arm_neon.h>
#endif

namespace hd::scan {

inline constexpr bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; }

// Is the '"' at `at` the start of a quoted string? Only at the start of a token, as in KiCad's
// lexer: in ab"c it is a part of the atom. `string_end` is the position after the last string.
// The scans that skip text must agree with read_atom, or they lose their place in the file.
inline bool starts_string(const char* d, std::size_t at, std::size_t string_end) {
    return at == 0 || at == string_end || is_space(d[at - 1]) || d[at - 1] == '(' || d[at - 1] == ')';
}

// The bytes the scan must look at. Everything else is passed over.
inline bool is_structural(char c) { return c == '(' || c == ')' || c == '"' || c == '\n'; }

constexpr std::size_t kBlock = 64;

// Which of the 64 bytes at `p` are structural: bit i is byte i. Three ways to the same answer;
// the tests compare them.
inline std::uint64_t mask_scalar(const char* p) {
    std::uint64_t m = 0;
    for (std::size_t i = 0; i < kBlock; ++i) m |= std::uint64_t{is_structural(p[i])} << i;
    return m;
}

inline std::uint64_t mask_swar(const char* p) {
    constexpr std::uint64_t kOnes = 0x0101010101010101u, kLow = 0x7f7f7f7f7f7f7f7fu;
    // 0x80 in each byte of `v` that is 0, and 0 in the others. No carry passes between bytes,
    // so this is exact (the shorter `(v - ones) & ~v & high` is right only up to the first).
    auto zeros = [](std::uint64_t v) { return ~(((v & kLow) + kLow) | v | kLow); };
    std::uint64_t m = 0;
    for (std::size_t k = 0; k < kBlock / 8; ++k) {
        std::uint64_t w = 0;  // little-endian on every machine; compilers make this one load
        for (std::size_t i = 0; i < 8; ++i) w |= std::uint64_t{static_cast<unsigned char>(p[8 * k + i])} << (8 * i);
        const std::uint64_t hit = zeros((w & (kOnes * 0xfe)) ^ (kOnes * '('))  // '(' and ')' differ in bit 0
                                  | zeros(w ^ (kOnes * '"')) | zeros(w ^ (kOnes * '\n'));
        m |= (((hit >> 7) * 0x0102040810204080u) >> 56) << (8 * k);  // one bit for each byte
    }
    return m;
}

#if defined(HD_SCAN_SSE2)
inline constexpr const char* kWideName = "sse2";
inline std::uint64_t mask_wide(const char* p) {
    std::uint64_t m = 0;
    for (int k = 0; k < 4; ++k) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 16 * k));
        const __m128i paren = _mm_cmpeq_epi8(_mm_and_si128(v, _mm_set1_epi8(static_cast<char>(0xfe))), _mm_set1_epi8('('));
        const __m128i other = _mm_or_si128(_mm_cmpeq_epi8(v, _mm_set1_epi8('"')), _mm_cmpeq_epi8(v, _mm_set1_epi8('\n')));
        m |= std::uint64_t{static_cast<std::uint32_t>(_mm_movemask_epi8(_mm_or_si128(paren, other)))} << (16 * k);
    }
    return m;
}
#elif defined(HD_SCAN_NEON)
inline constexpr const char* kWideName = "neon";
inline std::uint64_t mask_wide(const char* p) {
    alignas(16) static constexpr std::uint8_t kBit[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
    const uint8x16_t bit = vld1q_u8(kBit);
    auto hits = [&](int k) {
        const uint8x16_t v = vld1q_u8(reinterpret_cast<const std::uint8_t*>(p) + 16 * k);
        const uint8x16_t paren = vceqq_u8(vandq_u8(v, vdupq_n_u8(0xfe)), vdupq_n_u8('('));
        const uint8x16_t other = vorrq_u8(vceqq_u8(v, vdupq_n_u8('"')), vceqq_u8(v, vdupq_n_u8('\n')));
        return vandq_u8(vorrq_u8(paren, other), bit);
    };
    const uint8x16_t a = vpaddq_u8(hits(0), hits(1)), b = vpaddq_u8(hits(2), hits(3));
    const uint8x16_t c = vpaddq_u8(a, b);
    return vgetq_lane_u64(vreinterpretq_u64_u8(vpaddq_u8(c, c)), 0);
}
#else
inline constexpr const char* kWideName = "swar";
inline std::uint64_t mask_wide(const char* p) { return mask_swar(p); }
#endif

// Goes through the structural bytes of `text` in order. Reads nothing outside `text`.
class Cursor {
public:
    Cursor(std::string_view text, std::size_t pos) : d_(text.data()), n_(text.size()), base_(pos) { load(); }

    // The position of the next structural byte, and past it; the size of the text at the end.
    std::size_t next() {
        while (mask_ == 0) {
            if (n_ - base_ <= kBlock) return n_;
            base_ += kBlock;
            load();
        }
        const std::size_t at = base_ + static_cast<std::size_t>(std::countr_zero(mask_));
        mask_ &= mask_ - 1;
        return at;
    }

    // After next() gave the opening quote at `open`: the position of the closing one, and past
    // it; the size of the text when there is none. Adds the newlines inside to `line`. In a
    // string a backslash escapes a quote or a backslash after it, so a quote is escaped when
    // an odd number of backslashes comes before it.
    std::size_t close_quote(std::size_t open, int& line) {
        for (;;) {
            const std::size_t at = next();
            if (at == n_) return n_;
            if (d_[at] == '\n') {
                ++line;
            } else if (d_[at] == '"') {
                std::size_t k = at;
                while (k > open + 1 && d_[k - 1] == '\\') --k;
                if ((at - k) % 2 == 0) return at;
            }
        }
    }

private:
    const char* d_;
    std::size_t n_;
    std::size_t base_;  // where the block of mask_ starts
    std::uint64_t mask_ = 0;

    void load() {
        const std::size_t left = n_ - base_;
        if (left >= kBlock) {
            mask_ = mask_wide(d_ + base_);
        } else if (left > 0) {
            char tail[kBlock] = {};
            std::memcpy(tail, d_ + base_, left);
            mask_ = mask_wide(tail);
        }
    }
};

// One element of the top-level list: its text is [begin, end), and `line` is where it begins.
struct Element {
    std::size_t begin = 0;
    std::size_t end = 0;
    int line = 1;
    bool operator==(const Element&) const = default;
};

struct TopLevel {
    int line = 1;  // of the top-level list itself
    std::vector<Element> elements;
};

// The elements of the one list that `text` holds. The text is cut into `chunks` parts (at line
// starts), each scanned on its own thread as if no quoted string were open where it begins.
// Where the parts are joined that is checked, and if it was wrong the text is scanned again as
// one part. The answer is the same for any number of chunks. Nothing is returned for text that
// this simple scan can't take: malformed text, and unquoted words at the top level with a
// quote in them. The plain reader then reads the text, or reports its error.
std::optional<TopLevel> top_level(std::string_view text, unsigned chunks);

}  // namespace hd::scan
