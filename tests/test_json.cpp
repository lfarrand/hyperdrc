// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <string>

#include "hd/json.hpp"

using namespace hd;
using Catch::Matchers::ContainsSubstring;

TEST_CASE("json parses every value type", "[json]") {
    Json j = parse_json(R"( {"a": 1.5, "b": [true, false, null, -2e3], "c": {"d": "x"}, "e": [], "f": {}} )");
    REQUIRE(j.is_object());
    CHECK(j.get("a")->is_number());
    CHECK(j.get("a")->number == 1.5);
    const Json* b = j.get("b");
    REQUIRE(b->is_array());
    REQUIRE(b->array.size() == 4);
    CHECK(b->array[0].boolean);
    CHECK(b->array[0].type == Json::Type::Bool);
    CHECK_FALSE(b->array[1].boolean);
    CHECK(b->array[2].is_null());
    CHECK(b->array[3].number == -2000);
    CHECK(j.get("c")->get("d")->is_string());
    CHECK(j.get("c")->get("d")->string == "x");
    CHECK(j.get("e")->array.empty());
    CHECK(j.get("f")->object.empty());
    CHECK(j.get("missing") == nullptr);
    CHECK(b->get("x") == nullptr);  // not an object
}

TEST_CASE("json string escapes", "[json]") {
    Json j = parse_json(R"q(["a\"b\\c\/d\b\f\n\r\t", "\u00b5m", "\ud83d\ude00", "\u20AC"])q");
    CHECK(j.array[0].string == "a\"b\\c/d\b\f\n\r\t");
    CHECK(j.array[1].string == "\xC2\xB5m");
    CHECK(j.array[2].string == "\xF0\x9F\x98\x80");
    CHECK(j.array[3].string == "\xE2\x82\xAC");
    CHECK(parse_json("\"\\u0041\"").string == "A");
}

TEST_CASE("json rejects malformed input", "[json]") {
    auto bad = [](const std::string& s, const std::string& msg) { CHECK_THROWS_WITH(parse_json(s), ContainsSubstring(msg)); };
    bad("", "unexpected end of input");
    bad("{", "expected a member name");
    bad("{\"a\" 1}", "expected ':'");
    bad("{\"a\": 1", "expected '}'");
    bad("[1, 2", "expected ']'");
    bad("[1] x", "after the document");
    bad("tru", "invalid value");
    bad("-", "invalid value");
    bad("\"abc", "unterminated string");
    bad("\"abc\\", "unterminated string");
    bad("\"\\x\"", "bad escape");
    bad("\"\\u12zz\"", "bad \\u escape");
    bad("\"\\u12", "short \\u escape");
    bad("\"\\ud83d\\u0041\"", "bad surrogate pair");
    for (const auto* s : {"\"\xff\"", "\"A\xc3\"", "\"\xed\xa0\x80\"", "\"\\ud83d\"", "\"\\udc00\""}) bad(s, "invalid UTF-8");
    bad(std::string(300, '[') + std::string(300, ']'), "nesting too deep");
    CHECK_NOTHROW(parse_json(std::string(100, '[') + std::string(100, ']')));
}
