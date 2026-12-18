#pragma once
// UTF-8/native filesystem conversion, with no platform API headers.
#include <exception>
#include <filesystem>
#include <string>
#include <string_view>

namespace qilin {
inline std::filesystem::path native_path(std::string_view text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}
// Never throws: a Windows name can hold a lone UTF-16 surrogate (NTFS allows it), which
// u8string() refuses with an exception (MSVC: "No mapping for the Unicode character"); such a
// unit is written as U+FFFD. (A file named so in a folder the game reads ended it unexplained.)
inline std::string utf8_path(const std::filesystem::path& path) {
    try {
        const auto text = path.u8string();
        return {text.begin(), text.end()};
    } catch (const std::exception&) {
        std::string out;
        if constexpr (sizeof(std::filesystem::path::value_type) == 2) {
            const auto& w = path.native();
            for (size_t i = 0; i < w.size(); ++i) {
                char32_t c = static_cast<char16_t>(w[i]);
                if (c >= 0xD800 && c <= 0xDBFF && i + 1 < w.size() && static_cast<char16_t>(w[i + 1]) >= 0xDC00 &&
                    static_cast<char16_t>(w[i + 1]) <= 0xDFFF)
                    c = 0x10000 + ((c - 0xD800) << 10) + (static_cast<char16_t>(w[++i]) - 0xDC00);
                else if (c >= 0xD800 && c <= 0xDFFF)
                    c = 0xFFFD;
                if (c < 0x80) {
                    out += static_cast<char>(c);
                } else if (c < 0x800) {
                    out += static_cast<char>(0xC0 | (c >> 6)), out += static_cast<char>(0x80 | (c & 0x3F));
                } else if (c < 0x10000) {
                    out += static_cast<char>(0xE0 | (c >> 12)), out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (c & 0x3F));
                } else {
                    out += static_cast<char>(0xF0 | (c >> 18)), out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
                    out += static_cast<char>(0x80 | ((c >> 6) & 0x3F)), out += static_cast<char>(0x80 | (c & 0x3F));
                }
            }
        } else {
            for (const auto ch : path.native()) out += static_cast<char>(ch);
        }
        return out;
    }
}

} // namespace qilin
