// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#include "hd/json.hpp"

#include <cstdint>

#include "hd/sexpr.hpp"
#include "utf8.hpp"

namespace hd {

const Json* Json::get(const std::string& key) const {
    if (type != Type::Object) return nullptr;
    auto it = object.find(key);
    return it == object.end() ? nullptr : &it->second;
}

namespace {

class Parser {
public:
    explicit Parser(std::string_view t) : t_(t) {}

    Json document() {
        Json v = value();
        ws();
        if (p_ != t_.size()) fail("unexpected data after the document");
        return v;
    }

private:
    std::string_view t_;
    std::size_t p_ = 0;
    int depth_ = 0;
    static constexpr int kMaxDepth = 256;

    [[noreturn]] void fail(const std::string& msg) const {
        throw JsonError("JSON offset " + std::to_string(p_) + ": " + msg);
    }
    void ws() {
        while (p_ < t_.size() && (t_[p_] == ' ' || t_[p_] == '\t' || t_[p_] == '\n' || t_[p_] == '\r')) ++p_;
    }
    bool eat(char c) {
        ws();
        if (p_ < t_.size() && t_[p_] == c) {
            ++p_;
            return true;
        }
        return false;
    }
    void expect(char c) {
        if (!eat(c)) fail(std::string("expected '") + c + "'");
    }
    bool literal(std::string_view w) {
        if (t_.substr(p_, w.size()) != w) return false;
        p_ += w.size();
        return true;
    }

    void digits() {
        const auto start = p_;
        while (p_ < t_.size() && t_[p_] >= '0' && t_[p_] <= '9') ++p_;
        if (p_ == start) fail("invalid value: expected a digit");
    }

    double number() {
        // RFC 8259 section 6. Unlike S-expressions, JSON requires an integer
        // part, forbids leading + and zero padding, and requires digits after
        // a decimal point. The enclosing value must end at a delimiter or EOF.
        const auto start = p_;
        literal("-");
        if (!literal("0")) digits();
        if (literal(".")) digits();
        if (literal("e") || literal("E")) {
            if (!literal("+")) literal("-");
            digits();
        }
        double result;
        if (!parse_number(t_.substr(start, p_ - start), result)) fail("invalid value: number out of range");
        return result;
    }

    Json value() {
        ws();
        if (p_ >= t_.size()) fail("unexpected end of input");
        Json v;
        char c = t_[p_];
        if (c == '{' || c == '[') {
            if (++depth_ > kMaxDepth) fail("nesting too deep");
            if (c == '{') {
                v.type = Json::Type::Object;
                ++p_;
                if (!eat('}')) {
                    do {
                        ws();
                        if (p_ >= t_.size() || t_[p_] != '"') fail("expected a member name");
                        std::string k = str();
                        expect(':');
                        v.object[k] = value();
                    } while (eat(','));
                    expect('}');
                }
            } else {
                v.type = Json::Type::Array;
                ++p_;
                if (!eat(']')) {
                    do v.array.push_back(value());
                    while (eat(','));
                    expect(']');
                }
            }
            --depth_;
        } else if (c == '"') {
            v.type = Json::Type::String;
            v.string = str();
        } else if (literal("true")) {
            v.type = Json::Type::Bool;
            v.boolean = true;
        } else if (literal("false")) {
            v.type = Json::Type::Bool;
        } else if (literal("null")) {
        } else {
            v.type = Json::Type::Number;
            v.number = number();
        }
        return v;
    }

    static void utf8(std::string& o, std::uint32_t cp) {
        if (cp < 0x80) {
            o += static_cast<char>(cp);
        } else if (cp < 0x800) {
            o += static_cast<char>(0xC0 | (cp >> 6));
            o += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            o += static_cast<char>(0xE0 | (cp >> 12));
            o += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            o += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            o += static_cast<char>(0xF0 | (cp >> 18));
            o += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            o += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            o += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }

    std::uint32_t hex4() {
        if (p_ + 4 > t_.size()) fail("short \\u escape");
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char h = t_[p_++];
            v <<= 4;
            if (h >= '0' && h <= '9') v |= static_cast<std::uint32_t>(h - '0');
            else if (h >= 'a' && h <= 'f') v |= static_cast<std::uint32_t>(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') v |= static_cast<std::uint32_t>(h - 'A' + 10);
            else fail("bad \\u escape");
        }
        return v;
    }

    std::string str() {
        ++p_;  // opening quote
        std::string o;
        for (;;) {
            if (p_ >= t_.size()) fail("unterminated string");
            char c = t_[p_++];
            if (c == '"') {
                // Raw bytes, or half of a surrogate pair. KiCad's JSON reader rejects both.
                if (!valid_utf8(o)) fail("invalid UTF-8 in a string");
                return o;
            }
            if (c != '\\') {
                o += c;
                continue;
            }
            if (p_ >= t_.size()) fail("unterminated string");
            char e = t_[p_++];
            switch (e) {
                case '"': o += '"'; break;
                case '\\': o += '\\'; break;
                case '/': o += '/'; break;
                case 'b': o += '\b'; break;
                case 'f': o += '\f'; break;
                case 'n': o += '\n'; break;
                case 'r': o += '\r'; break;
                case 't': o += '\t'; break;
                case 'u': {
                    std::uint32_t cp = hex4();
                    if (cp >= 0xD800 && cp < 0xDC00 && p_ + 1 < t_.size() && t_[p_] == '\\' && t_[p_ + 1] == 'u') {
                        p_ += 2;
                        std::uint32_t lo = hex4();
                        if (lo >= 0xDC00 && lo < 0xE000) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        else fail("bad surrogate pair");
                    }
                    utf8(o, cp);
                    break;
                }
                default: fail("bad escape");
            }
        }
    }
};

}  // namespace

Json parse_json(std::string_view text) { return Parser(text).document(); }

}  // namespace hd
