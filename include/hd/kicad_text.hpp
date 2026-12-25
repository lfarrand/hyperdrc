// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once
// KiCad's text rules for names: case folding, footprint filters, library ids, stacked pin
// numbers and old overbars. Each function follows KiCad 10.0.9 (or the wxWidgets function that
// it calls), because the schematic parity check compares names in the same way.

#include <string>
#include <string_view>
#include <vector>

namespace hd {

// The code points of a UTF-8 text. A byte that is not part of valid UTF-8 becomes U+DC00 plus
// the byte, so two different texts never decode to the same result.
std::u32string decode_utf8(std::string_view s);

// wxString::Lower: the lowercase form of each code point (Unicode's simple mapping).
std::u32string wx_lower(std::string_view s);

// wxString::Matches: a mask with * and ?. It is not a full wildcard search: a literal after a *
// is only looked for at its first position, and the match goes back to a later one only when the
// mask ends before the text. "a*bc?e" does not match "abcd-bcde" here, as in KiCad.
bool wx_matches(std::u32string_view text, std::u32string_view mask);

// LIB_ID: "library:item". Characters that KiCad does not allow in an item name become '_'.
struct LibId {
    std::string library;  // "" when the text has none
    std::string item;
    std::string format() const { return library.empty() ? item : library + ":" + item; }
};
// LIB_ID::Parse. False when the library name has a character that KiCad rejects.
bool parse_lib_id(std::string_view text, LibId& out);

// The pad numbers that a pin number stands for: itself, or the parts of KiCad's stacked pin
// notation, "[1,3-5,A1-A2]" (ExpandStackedPinNotation). A range is kept as a range.
class PinNumbers {
public:
    explicit PinNumbers(std::string_view pin);
    // Whether the pin uses the stacked notation, and KiCad accepts it.
    bool stacked() const { return !parts_.empty(); }
    // Whether `number` is one of the pad numbers.
    bool contains(std::string_view number) const;

private:
    struct Part {
        std::string prefix;  // the whole number for a single one
        long long first = 0, last = 0;
        bool range = false;
    };
    std::string pin_;
    std::vector<Part> parts_;
};

// ConvertToNewOverbarNotation: files before 2021-06-06 wrote an overbar as ~RESET~, now ~{RESET}.
std::string new_overbar_notation(std::string_view old);

}  // namespace hd
