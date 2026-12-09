#pragma once

#include <string_view>

namespace txing::agent {
// The AWS JSON wrapper uses C strings for values and object keys. Reject
// encoded NULs before parsing so a value cannot be silently shortened. A
// literal "\\u0000" with an escaped backslash is not an encoded NUL.
inline bool json_contains_nul(std::string_view text) noexcept {
    bool quoted = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (ch == '\0') return true;
        if (!quoted) {
            if (ch == '"') quoted = true;
        } else if (ch == '"') {
            quoted = false;
        } else if (ch == '\\' && i + 1 < text.size()) {
            const char escaped = text[++i];
            if (escaped == '\0') return true;
            if (escaped == 'u' && text.substr(i + 1, 4) == "0000") return true;
        }
    }
    return false;
}
}
