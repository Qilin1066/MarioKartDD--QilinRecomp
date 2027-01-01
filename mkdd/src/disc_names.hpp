// Which files of a folder may be the disc, by their names alone: the app's folder on an iPad or iPhone, where nobody
// names the file to open. What the disc reader opens (disc.hpp), and of an image in parts its first one only.
#pragma once

#include <algorithm>
#include <string>
#include <string_view>

namespace mkdd {

enum class DiscName : unsigned char { none, packed, image };  // packed: an archive, which may hold anything else too

inline DiscName disc_name(std::string_view file) {
    std::string name(file);
    for (char& ch : name)
        if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
    if (name.empty() || name[0] == '.') return DiscName::none;  // ("._" files: the Mac's resource forks, made by some copies)
    const auto ends = [&](std::initializer_list<std::string_view> list) {
        return std::any_of(list.begin(), list.end(), [&](std::string_view e) { return name.size() > e.size() && name.ends_with(e); });
    };
    bool part = false;
    for (const std::string_view first : {".001", ".01", ".part1", ".part01", ".part001"})
        if (!part && name.size() > first.size() && name.ends_with(first)) name.resize(name.size() - first.size()), part = true;
    if (ends({".iso", ".gcm", ".ciso", ".gcz", ".wia", ".rvz", ".tgc"})) return DiscName::image;
    if (ends({".zip", ".7z", ".gz", ".xz", ".zst", ".bz2"})) return DiscName::packed;
    return DiscName::none;
}

}  // namespace mkdd
