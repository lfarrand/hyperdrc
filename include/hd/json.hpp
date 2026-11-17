// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// Minimal JSON reader, enough for KiCad project files (.kicad_pro).

#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace hd {

class JsonError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    double number = 0;
    std::string string;
    std::vector<Json> array;
    std::map<std::string, Json> object;

    bool is_null() const { return type == Type::Null; }
    bool is_number() const { return type == Type::Number; }
    bool is_string() const { return type == Type::String; }
    bool is_array() const { return type == Type::Array; }
    bool is_object() const { return type == Type::Object; }
    // Member of an object, or nullptr if this isn't an object or has no such member.
    const Json* get(const std::string& key) const;
};

// Parse a whole document. Throws JsonError (with the byte offset) on malformed input.
Json parse_json(std::string_view text);

}  // namespace hd
