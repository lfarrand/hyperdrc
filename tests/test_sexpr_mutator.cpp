// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
// The mutator of the reader's fuzz target (fuzz/sexpr_mutator.hpp), on small inputs.
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "fixtures.hpp"
#include "hd/board.hpp"
#include "hd/sexpr.hpp"
#include "sexpr_mutator.hpp"

using namespace hd;
using namespace hd::fuzz;

namespace {
std::vector<std::string> texts(std::string_view text) {
    std::vector<std::string> out;
    for (const ListSpan& s : nested_lists(text)) out.emplace_back(text.substr(s.begin, s.size()));
    return out;
}
using Texts = std::vector<std::string>;

// Every text that mutate_sexpr makes from this one, over many seeds.
std::set<std::string> all(std::string_view text, std::size_t max_size = 1000) {
    std::set<std::string> out;
    for (std::uint32_t seed = 0; seed < 2000; ++seed) out.insert(mutate_sexpr(text, max_size, seed));
    return out;
}
using Set = std::set<std::string>;
}  // namespace

TEST_CASE("the full lists of a text", "[fuzz][mutator]") {
    CHECK(texts("(a (b 1) (c (d) e))") == Texts{"(b 1)", "(c (d) e)", "(d)"});
    CHECK(texts("(a)").empty());  // the outermost list is not one of them
    CHECK(texts("").empty());
    CHECK(texts("a b").empty());
    // parentheses in quoted text do not count; \" and \\ are the only escapes that matter
    CHECK(texts(R"X((a (b ")(") (c "\")") (d "\\") (e "\n)")))X") == Texts{R"X((b ")("))X", R"X((c "\")"))X", R"X((d "\\"))X", R"X((e "\n)"))X"});
    // not well formed: only what is full
    CHECK(texts("(a (b) (c (d)") == Texts{"(b)", "(d)"});
    CHECK(texts(")) (a (b)) )") == Texts{"(b)"});
    CHECK(texts("(a (b) (c \"x))") == Texts{"(b)"});
    CHECK(texts("(a (b) \"\\") == Texts{"(b)"});
}

TEST_CASE("a list is deleted, copied or exchanged", "[fuzz][mutator]") {
    const std::string t = "(a (b 1) x (c (d)))";
    const std::vector<ListSpan> l = nested_lists(t);  // b, c, d
    REQUIRE(l.size() == 3);
    CHECK(delete_list(t, l[0]) == "(a  x (c (d)))");
    CHECK(delete_list(t, l[2]) == "(a (b 1) x (c ))");
    CHECK(copy_list(t, l[0], l[0]) == "(a (b 1)(b 1) x (c (d)))");
    CHECK(copy_list(t, l[0], l[2]) == "(a (b 1) x (c (d)(b 1)))");
    CHECK(copy_list(t, l[1], l[2]) == "(a (b 1) x (c (d)(c (d))))");  // into itself
    CHECK(exchange_lists(t, l[0], l[1]) == "(a (c (d)) x (b 1))");
    CHECK(exchange_lists(t, l[2], l[0]) == "(a (d) x (c (b 1)))");    // in either order
    CHECK(exchange_lists("(a (b)(c))", {3, 6}, {6, 9}) == "(a (c)(b))");  // nothing between them
}

TEST_CASE("the mutator makes each change of a small input", "[fuzz][mutator]") {
    CHECK(all("(a (b)(c))") == Set{"(a (c))", "(a (b))",                               // deleted
                                   "(a (b)(b)(c))", "(a (b)(c)(b))", "(a (b)(c)(c))",  // copied
                                   "(a (c)(b))"});                                     // exchanged
    CHECK(all("(a (b (c)))") == Set{"(a )", "(a (b ))", "(a (b (c))(b (c)))", "(a (b (c)(b (c))))", "(a (b (c)(c)))", "(a (b (c))(c))"});
    // two equal lists: to exchange them changes nothing
    CHECK(all("(a (b)(b))") == Set{"(a (b))", "(a (b)(b)(b))"});
}

TEST_CASE("the mutator keeps to the size, and says when it can do nothing", "[fuzz][mutator]") {
    const std::string t = "(a (b)(c))";
    CHECK(all(t, t.size()) == Set{"(a (c))", "(a (b))", "(a (c)(b))"});  // no room for a copy
    CHECK(all(t, t.size() + 2) == all(t, t.size()));
    CHECK(all(t, t.size() + 3) == all(t));
    CHECK(all(t, t.size() - 1) == Set{"(a (c))", "(a (b))"});
    CHECK(all(t, 3) == Set{""});
    CHECK(all(t, 0) == Set{""});
    for (const char* none : {"", "(", "(a)", "(a", "x", "{\"board\": 1}", "\"(a (b))\""}) CHECK(all(none) == Set{""});
}

TEST_CASE("a changed board is still a well-formed S-expression", "[fuzz][mutator]") {
    hd::test::Pcb p(true, 1);
    p.edge_rect(0, 0, 30, 30).segment(1, 1, 20, 1, 0.25, "F.Cu", "GND").via(10, 10, 0.6, 0.3, "+5V");
    p.raw("(footprint \"L:X \\\" (\" (layer \"F.Cu\") (at 5 5) (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\")))");
    std::string text = p.str();
    const std::size_t limit = 2 * text.size();
    REQUIRE_NOTHROW(read_board(text));
    std::size_t read = 0, refused = 0;
    for (std::uint32_t seed = 0; seed < 2000; ++seed) {
        const std::string next = mutate_sexpr(text, limit, seed);
        CHECK(next == mutate_sexpr(text, limit, seed));  // the seed decides
        REQUIRE_FALSE(next.empty());
        REQUIRE(next.size() <= limit);
        REQUIRE_NOTHROW(parse_sexpr(next));
        try {
            read_board(next);
            ++read;
            if (seed % 4 == 0) text = next;  // some changes on top of others
        } catch (const ParseError&) {
            ++refused;                       // for example a track without its width
        }
        if (nested_lists(text).size() < 20) text = p.str();
    }
    CHECK(read > 100);
    CHECK(refused > 100);
}
