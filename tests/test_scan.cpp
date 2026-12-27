// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// The wide scan and the parallel reader (src/scan.cpp, src/sexpr_parallel.hpp) against the byte
// at a time scan and the plain reader.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "fixtures.hpp"
#include "hd/sexpr.hpp"
#include "parallel.hpp"
#include "scan.hpp"
#include "scan_reference.hpp"
#include "sexpr_parallel.hpp"

using namespace hd;
using hd::test::reference_scan;
using hd::test::same_tree;
using Catch::Matchers::ContainsSubstring;

namespace {

std::vector<std::size_t> walk(std::string_view text, std::size_t pos) {
    std::vector<std::size_t> out;
    scan::Cursor c(text, pos);
    for (std::size_t at; (at = c.next()) != text.size();) out.push_back(at);
    if (c.next() != text.size()) out.push_back(text.size() + 1);  // the end stays the end
    return out;
}

std::vector<std::size_t> walk_bytes(std::string_view text, std::size_t pos) {
    std::vector<std::size_t> out;
    for (; pos < text.size(); ++pos)
        if (scan::is_structural(text[pos])) out.push_back(pos);
    return out;
}

// The reference and the scan agree on `text`, for any number of chunks.
void compare_scans(std::string_view text) {
    const auto want = reference_scan(text);
    for (unsigned chunks : {1u, 2u, 3u, 5u, 16u}) {
        const auto got = scan::top_level(text, chunks);
        if (!got) {
            // Only malformed text, or a word with a quote in it, is left to the plain reader.
            if (want.top && !want.quote_in_word) FAIL("not scanned in " << chunks << " chunks: " << text);
            continue;
        }
        if (!want.top || got->line != want.top->line || got->elements != want.top->elements)
            FAIL("scanned otherwise in " << chunks << " chunks: " << text);
    }
}

bool keep_some(std::string_view kw) { return kw != "zone" && kw != "b"; }
bool keep_nested(std::string_view, std::string_view kw, std::string_view raw) { return kw != "x" && raw.size() % 3 != 0; }

ParseFilter some_filter() {
    ParseFilter f;
    f.top = keep_some;
    f.parents[0] = "footprint";
    f.parents[1] = "a";
    f.nested = keep_nested;
    return f;
}

// What the parallel reader returns is the plain reader's tree; malformed text it leaves alone.
void compare_readers(std::string_view text, const ParseFilter& f, bool must_read) {
    std::optional<SNode> plain;
    try {
        plain = parse_sexpr(text, f);  // small: the plain reader
    } catch (const ParseError&) {
    }
    for (unsigned threads : {1u, 3u}) {
        const auto got = parse_in_parallel(text, f, threads, threads + 1, nullptr);
        if (got && (!plain || !same_tree(*got, *plain))) FAIL("read otherwise: " << text);
        if (must_read && !got) FAIL("not read: " << text);
    }
}

std::string slurp(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream s;
    s << f.rdbuf();
    return s.str();
}

}  // namespace

TEST_CASE("the wide scans find what the scalar one finds, at every alignment and length", "[scan]") {
    INFO("wide scan: " << scan::kWideName);
    std::mt19937 rng(5);
    // Bytes that differ from a structural one in one bit, or only in the sign, among them.
    static constexpr char values[] = "()\"\n\\ *!#\x08\x0b\x00\xa8\xa9\xa2\x8a\x01\x80\xff aZ09.-";
    constexpr std::string_view near(values, sizeof(values) - 1);
    std::vector<char> buffer(64 + 200);
    int wrong = 0;
    for (int round = 0; round < 60; ++round) {
        for (char& c : buffer) c = round % 3 == 0 ? static_cast<char>(rng() & 0xff) : near[rng() % near.size()];
        for (std::size_t align = 0; align < 64; ++align) {
            const char* p = buffer.data() + align;
            const std::uint64_t want = scan::mask_scalar(p);
            wrong += scan::mask_swar(p) != want;
            wrong += scan::mask_wide(p) != want;
        }
        for (std::size_t length = 0; length <= 130; ++length) {
            const std::size_t align = (static_cast<std::size_t>(round) * 131 + length) % 64;
            // In a buffer of its own size, so the address sanitizer sees a read past the end.
            const std::vector<char> own(buffer.begin() + static_cast<std::ptrdiff_t>(align),
                                        buffer.begin() + static_cast<std::ptrdiff_t>(align + length));
            const std::string_view text(own.data(), own.size());
            const std::size_t from = length ? rng() % (length + 1) : 0;
            wrong += walk(text, 0) != walk_bytes(text, 0);
            wrong += walk(text, from) != walk_bytes(text, from);
        }
    }
    CHECK(wrong == 0);
    // Every byte value, in every place of a block.
    for (int v = 0; v < 256; ++v) {
        char block[scan::kBlock];
        std::fill(std::begin(block), std::end(block), static_cast<char>(v));
        const std::uint64_t want = scan::is_structural(static_cast<char>(v)) ? ~std::uint64_t{0} : 0;
        wrong += scan::mask_scalar(block) != want || scan::mask_swar(block) != want || scan::mask_wide(block) != want;
    }
    CHECK(wrong == 0);
}

TEST_CASE("the scan finds the same bytes at all 64 offsets and lengths up to 130", "[scan][scan-boundaries]") {
    std::mt19937 rng(30);
    alignas(64) char bytes[64 + 130];
    for (char& c : bytes) c = static_cast<char>(rng() & 255);
    for (std::size_t i = 0; i < sizeof(bytes); i += 11) bytes[i] = "()\"\n"[i % 4];
    for (std::size_t at = 0; at < 64; ++at) {
        for (std::size_t len = 0; len <= 130; ++len) {
            const std::string_view text(bytes + at, len);
            CAPTURE(at, len);
            CHECK(walk(text, 0) == walk_bytes(text, 0));
            for (std::size_t start = 0; start + 64 <= len; start += 64) {
                const char* block = text.data() + start;
                const auto expected = scan::mask_scalar(block);
                CHECK(scan::mask_swar(block) == expected);
                CHECK(scan::mask_wide(block) == expected);
            }
        }
    }
}

TEST_CASE("each 64-byte window in the fuzz corpus gives the scalar mask", "[scan][scan-boundaries]") {
    std::size_t windows = 0;
    for (const auto& entry : std::filesystem::directory_iterator(std::string(HD_SOURCE_DIR) + "/fuzz/corpus")) {
        if (!entry.is_regular_file()) continue;
        INFO(entry.path().string());
        const auto bytes = slurp(entry.path());
        REQUIRE_FALSE(bytes.empty());
        for (std::size_t i = 0; i + scan::kBlock <= bytes.size(); ++i) {
            const char* block = bytes.data() + i;
            const auto expected = scan::mask_scalar(block);
            CAPTURE(i);
            CHECK(scan::mask_swar(block) == expected);
            CHECK(scan::mask_wide(block) == expected);
            ++windows;
        }
    }
    CHECK(windows > 0);
}

TEST_CASE("escaped quotes and parentheses across blocks keep the same tree and line numbers", "[scan][scan-boundaries]") {
    // The first byte after the outer '(' starts the scan. Move each quote across
    // two block boundaries. An odd run of backslashes escapes the next quote.
    for (std::size_t pad = 0; pad <= 130; ++pad) {
        for (int run : {0, 1, 2, 3, 63, 64, 65, 128, 129}) {
            CAPTURE(pad, run);
            std::string text = "(k (a (x \"" + std::string(pad, 'x') + std::string(run, '\\');
            if (run % 2) text += "\" ) ( \\\"";
            text += "\")\n(b \"; # (\\\"inner\\\")\n)\"))\n(tail))";
            const auto want = reference_scan(text);
            REQUIRE(want.top);
            const auto got = scan::top_level(text, 1);
            REQUIRE(got);
            CHECK(got->elements == want.top->elements);
            if (pad == 0 || pad == 63 || pad == 64 || pad == 127 || pad == 128) {
                const auto multi = scan::top_level(text, 3);
                REQUIRE(multi);
                CHECK(multi->elements == want.top->elements);
            }
            const auto tree = parse_in_parallel(text, ParseFilter{}, 1, 1, nullptr);
            REQUIRE(tree);
            REQUIRE(same_tree(*tree, parse_sexpr(text)));
            REQUIRE_FALSE(tree->items.empty());
            CHECK(tree->items.back().line == 4);
        }
    }
}

TEST_CASE("comment markers and control bytes keep their meaning at chunk boundaries", "[scan][scan-boundaries]") {
    // The board reader has no line comments. NUL is part of an atom.
    std::string text = "(k\t;#\f(a\v#\r\"(x)\n;#\")\n(b foo";
    text.push_back('\0');
    text += "bar)\n(c))";
    const auto plain = parse_sexpr(text);
    CHECK(plain.atom_at(1) == ";#");
    REQUIRE(plain.find("b"));
    CHECK(plain.find("b")->atom_at(1) == std::string("foo\0bar", 7));
    compare_scans(text);
    compare_readers(text, ParseFilter{}, true);
    compare_readers(text, some_filter(), true);
}

TEST_CASE("the parallel reader reports the plain reader's error on truncated input", "[scan][scan-boundaries]") {
    auto error = [](std::string_view text, unsigned threads) {
        std::pair<int, std::string> result;
        try {
            parse_sexpr(text, ParseFilter{}, nullptr, threads);
        } catch (const ParseError& e) {
            result = {e.line(), e.what()};
        }
        return result;
    };
    // The public entry point must retry on one thread to give the diagnostic.
    const std::string prefix = "(k\n" + std::string(std::size_t{4} << 20, ' ') + "\n";
    for (const char* suffix : {"(a \"open\n(b))", "(a \"escaped\\\"))", "(a (b)", "(a)) (b)", "(a)))"}) {
        CAPTURE(suffix);
        const std::string text = prefix + suffix;
        const auto plain = error(text, 1);
        REQUIRE(plain.first > 0);
        CHECK(plain == error(text, 3));
    }
}

TEST_CASE("the end of a quoted string is found past escapes, newlines and block ends", "[scan]") {
    for (std::size_t pad = 0; pad < 70; ++pad) {
        const std::string before(pad, 'x');
        auto close = [&](const std::string& string, int newlines) {
            const std::string text = before + string + " (tail \"y\")";
            scan::Cursor c(text, 0);
            REQUIRE(c.next() == pad);
            int line = 7;
            const std::size_t at = c.close_quote(pad, line);
            CHECK(line == 7 + newlines);
            CHECK(text[c.next()] == '(');
            return at - pad + 1 == string.size();
        };
        CHECK(close(R"("")", 0));
        CHECK(close(R"("a (b) c")", 0));
        CHECK(close(R"("\"")", 0));
        CHECK(close(R"("\\")", 0));
        CHECK(close(R"("\\\" )\\")", 0));
        CHECK(close(R"("\n\x\" ")", 0));
        CHECK(close("\"a\n\n)b\"", 2));
        CHECK(close("\"" + std::string(100, '\\') + "\"", 0));
        // Never closed: the end of the text.
        for (const char* open : {"\"", "\"abc", "\"\\\"", "\"\\\\\\\""}) {
            const std::string text = before + open;
            scan::Cursor c(text, pad);
            REQUIRE(c.next() == pad);
            int line = 0;
            CHECK(c.close_quote(pad, line) == text.size());
        }
    }
}

TEST_CASE("the scan gives each top-level element its extent and line", "[scan]") {
    const std::string text = " \n (a \"s (\n\" word\n (b (c)\n (d \")\"))(e)\n\n f ) \n";
    for (unsigned chunks : {1u, 2u, 4u, 9u}) {
        const auto top = scan::top_level(text, chunks);
        REQUIRE(top);
        CHECK(top->line == 2);
        REQUIRE(top->elements.size() == 6);
        std::vector<std::string> parts;
        std::vector<int> lines;
        for (const auto& e : top->elements) {
            parts.push_back(text.substr(e.begin, e.end - e.begin));
            lines.push_back(e.line);
        }
        CHECK(parts == std::vector<std::string>{"a", "\"s (\n\"", "word", "(b (c)\n (d \")\"))", "(e)", "f"});
        CHECK(lines == std::vector<int>{2, 2, 3, 4, 5, 7});
    }
    for (const char* bad : {"", " ", "(", ")", "a", "(a", "a)", "()(", "(a))", "(a) (b)", "((a)", "(a \"b)", "(a (b \"c))", "(a)) ((b)", "x (a)"})
        for (unsigned chunks : {1u, 3u}) CHECK_FALSE(scan::top_level(bad, chunks));
    CHECK(scan::top_level("()", 4)->elements.empty());
    // A chunk that begins inside a string: scanned again as one.
    std::string strings = "(a";
    for (int i = 0; i < 40; ++i) strings += " (b \"\n)\n(\n\")\n";
    strings += ")";
    compare_scans(strings);
    CHECK(scan::top_level(strings, 16)->elements.size() == 41);
}

TEST_CASE("the scan in chunks and the parallel reader agree with the plain ones on random text", "[scan][fuzz]") {
    std::mt19937 rng(20261223);
    const std::string alphabet = "(())\"\"\n\n\\ abx";
    const ParseFilter f = some_filter(), none;
    int scanned = 0;
    // Each round starts many threads, so there are few rounds: fuzz_scan makes the volume.
    for (int iter = 0; iter < 2000; ++iter) {
        std::string text = "(";
        for (std::size_t n = rng() % 40; n > 0; --n) text += alphabet[rng() % alphabet.size()];
        text += ")";
        compare_scans(text);
        compare_readers(text, f, false);
        compare_readers(text, none, false);
        scanned += scan::top_level(text, 1).has_value();
    }
    CHECK(scanned > 20);
    // Well-formed text: always read, with the same tree.
    auto list = [&](auto& self, int depth) -> std::string {
        static const char* const heads[] = {"footprint", "zone", "a", "b", "x", "segment"};
        std::string s = std::string("(") + heads[rng() % 6];
        for (std::size_t n = rng() % 5; n > 0; --n) {
            s += rng() % 3 ? " " : "\n\t";
            switch (rng() % (depth < 5 ? 4 : 2)) {
                case 0: s += "1.25"; break;
                case 1: s += rng() % 2 ? "\"q \\\" ( \\\\\"" : "\"l\nl)\""; break;
                default: s += self(self, depth + 1);
            }
        }
        return s + (rng() % 2 ? ")" : "\n)");
    };
    for (int iter = 0; iter < 400; ++iter) {
        const std::string text = "\n" + list(list, 0) + "\n";
        compare_scans(text);
        compare_readers(text, f, true);
        compare_readers(text, none, true);
    }
}

TEST_CASE("the scan and the parallel reader agree with the plain ones on the fuzz corpus and the fixture boards", "[scan]") {
    int files = 0;
    const ParseFilter f = some_filter();
    for (const char* folder : {"/fuzz/corpus", "/tests/kicad"})
        for (const auto& entry : std::filesystem::directory_iterator(std::string(HD_SOURCE_DIR) + folder)) {
            if (entry.path().extension() != ".kicad_pcb") continue;
            INFO(entry.path().string());
            std::string text = slurp(entry.path());
            if (entry.path().filename() == "legacy_teardrop.kicad_pcb") {
                // Scan both the malformed KiCad 9 file and the balanced form the board reader retries.
                compare_scans(text);
                CHECK_THROWS_AS(parse_sexpr(text), ParseError);
                CHECK_FALSE(parse_in_parallel(text, ParseFilter{}, 2, 3, nullptr));
                const auto at = text.find(")filter_ratio ");
                REQUIRE(at != std::string::npos);
                text.insert(at + 1, "(");
            }
            compare_scans(text);
            const SNode plain = parse_sexpr(text, KeepFn{nullptr});
            const auto got = parse_in_parallel(text, ParseFilter{}, 2, 3, nullptr);
            REQUIRE(got);
            CHECK(same_tree(*got, plain));
            compare_readers(text, f, true);
            ++files;
        }
    CHECK(files > 20);
}

TEST_CASE("a word with a quote in it is read the same on one or more threads", "[scan]") {
    const ParseFilter f = some_filter();
    for (const char* text : {"(k a\"b (c \"d\"))", "(k (c a\"b) (d \"e\"))", "(k (c a\"b))", "(k (b a\"b) (c) (b \"d\"))"}) {
        const SNode plain = parse_sexpr(text);
        compare_scans(text);
        compare_readers(text, ParseFilter{}, true);
        compare_readers(text, f, true);
        // The same in a large file, through the reader's own choice.
        std::string big = "(k";
        while (big.size() < (std::size_t{4} << 20)) big += " (x \"" + std::string(4000, 'y') + "\")\n";
        big += std::string(text).substr(2);
        const SNode got = parse_sexpr(big, ParseFilter{}, nullptr, 4);
        CHECK(same_tree(got, parse_sexpr(big)));
        CHECK(got.items.back().items.size() == plain.items.back().items.size());
    }
    compare_readers("(k a\"b c\"d (e))", ParseFilter{}, true);
}

namespace {
std::mutex g_seen_lock;
std::set<std::thread::id> g_seen;
bool note_thread(std::string_view) {
    std::lock_guard<std::mutex> hold(g_seen_lock);
    g_seen.insert(std::this_thread::get_id());
    return true;
}
}  // namespace

TEST_CASE("the number of threads governs the reader: with one, the caller's thread reads alone", "[scan]") {
    std::string big = "(kicad_pcb";
    while (big.size() < (std::size_t{5} << 20)) big += " (gr_line (start 0 0) (end 1 1) (layer \"F.SilkS\"))\n";
    big += ")";
    ParseFilter f;
    f.top = note_thread;
    auto threads_used = [&](unsigned threads) {
        g_seen.clear();
        StageTimes t;
        const SNode n = parse_sexpr(big, f, &t, threads);
        CHECK(n.items.size() > 1000);
        CHECK((t[Stage::Scan] > 0) == (threads > 1));
        return g_seen.size();
    };
    CHECK(threads_used(1) == 1);
    CHECK(*g_seen.begin() == std::this_thread::get_id());
    CHECK(threads_used(2) == 2);
    // A thread that ends before the next one starts can pass its id on, so fewer may be seen.
    const std::size_t five = threads_used(5);
    CHECK(five >= 2);
    CHECK(five <= 5);

    constexpr std::size_t mib = std::size_t{1} << 20;
    CHECK(reader_threads(4 * mib - 1, 16, 16) == 1);  // small: always one
    CHECK(reader_threads(4 * mib, 0, 16) == 8);       // the default: the cores, up to 8
    CHECK(reader_threads(80 * mib, 0, 16) == 8);
    CHECK(reader_threads(80 * mib, 0, 2) == 2);
    CHECK(reader_threads(80 * mib, 0, 0) == 1);  // the number of cores isn't known
    CHECK(reader_threads(80 * mib, 1, 16) == 1);
    CHECK(reader_threads(80 * mib, 12, 2) == 12);
    CHECK(reader_threads(80 * mib, 1024, 2) == 160);
    CHECK(reader_threads(5 * mib, 1024, 2) == 10);
}

// Not run by ctest. How the time of the scan depends on the number of chunks, on a real board:
//   HD_SCAN_BOARD=board.kicad_pcb hd_tests "[scan-benchmark]"
TEST_CASE("time of the scan", "[.][scan-benchmark]") {
    const char* board = std::getenv("HD_SCAN_BOARD");
    if (!board) SKIP("HD_SCAN_BOARD not set");
    const std::string text = slurp(board);
    auto best = [&](auto&& work) {
        double ms = 1e30;
        for (int i = 0; i < 25; ++i) {
            const auto t0 = std::chrono::steady_clock::now();
            work();
            ms = std::min(ms, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        }
        return ms;
    };
    std::ostringstream out;
    out << "best of 25, ms: byte at a time " << best([&] { REQUIRE(reference_scan(text).top); });
    for (unsigned chunks : {1u, 2u, 3u, 4u, 8u, 16u})
        out << ", " << scan::kWideName << " in " << chunks << ": " << best([&] { REQUIRE(scan::top_level(text, chunks)); });
    WARN(out.str());
}

TEST_CASE("run_parallel runs each piece once and throws the first one's error", "[scan]") {
    std::vector<std::atomic<int>> runs(7);
    run_parallel(7, [&](unsigned i) { ++runs[i]; });
    for (auto& r : runs) CHECK(r == 1);
    run_parallel(0, [](unsigned) { FAIL("nothing to run"); });
    std::atomic<int> done{0};
    CHECK_THROWS_WITH(run_parallel(5,
                                   [&](unsigned i) {
                                       ++done;
                                       if (i == 1 || i == 3) throw std::runtime_error("piece " + std::to_string(i));
                                   }),
                      ContainsSubstring("piece 1"));
    CHECK(done == 5);
}
