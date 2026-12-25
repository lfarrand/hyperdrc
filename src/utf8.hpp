// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <cstddef>
#include <string_view>

namespace hd {

// The readers reject a name that is not UTF-8, from raw bytes or from escapes. KiCad reads such
// a name as an empty one (wxString::FromUTF8), which can change nets, and a JSON report cannot
// hold it.
inline bool valid_utf8(std::string_view s) {
    std::size_t i = 0;
    while (i < s.size()) {
        const auto lead = static_cast<unsigned char>(s[i++]);
        if (lead < 0x80) continue;
        if (lead < 0xc2 || lead > 0xf4) return false;
        const unsigned count = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
        if (s.size() - i < count) return false;
        const auto second = static_cast<unsigned char>(s[i]);
        // Exclude overlong encodings, surrogates and values above U+10FFFF.
        if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
            (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90))
            return false;
        for (unsigned j = 0; j < count; ++j)
            if ((static_cast<unsigned char>(s[i++]) & 0xc0) != 0x80) return false;
    }
    return true;
}

}  // namespace hd
