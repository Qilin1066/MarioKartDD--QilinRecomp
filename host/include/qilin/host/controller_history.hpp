#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "qilin/rt/file.hpp"

namespace qilin::host {

using ControllerPaths = std::map<std::string, std::string>;

inline std::string controller_fingerprint(std::string_view text, bool fold_case = false) {
    uint64_t value = 14695981039346656037ull;
    for (unsigned char c : text) {
        if (fold_case && c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c - 'A' + 'a');
        value = (value ^ c) * 1099511628211ull;
    }
    constexpr char hex[] = "0123456789abcdef";
    std::string result(16, '0');
    for (auto it = result.rbegin(); it != result.rend(); ++it, value >>= 4) *it = hex[value & 15];
    return result;
}

inline std::string controller_path_fingerprint(std::string_view path) {
#if defined(_WIN32)
    return controller_fingerprint(path, true);
#else
    return controller_fingerprint(path);
#endif
}

namespace controller_history_detail {
inline constexpr std::size_t max_key_size = 768;

inline bool valid_key(std::string_view key) {
    return !key.empty() && key.size() <= max_key_size &&
        key.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ:") == std::string_view::npos;
}

inline bool valid_fingerprint(std::string_view token) {
    return token.size() == 16 && token.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

inline std::optional<std::pair<std::string, std::string>> read_entry(const std::filesystem::path& file) {
    namespace fs = std::filesystem;
    const fs::path on_disk = rt::storage_path(file);
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(on_disk, ec)) || ec) return std::nullopt;
    std::ifstream input(on_disk, std::ios::binary);
    char bytes[max_key_size + 19];
    input.read(bytes, sizeof bytes);
    if (input.bad() || !input.eof()) return std::nullopt;
    const std::string_view text(bytes, static_cast<std::size_t>(input.gcount()));
    const auto newline = text.find('\n');
    if (!text.ends_with('\n') || newline == text.size() - 1) return std::nullopt;
    const auto key = text.substr(0, newline);
    const auto token = text.substr(newline + 1, text.size() - newline - 2);
    if (!valid_key(key) || !valid_fingerprint(token) || file.stem() != controller_fingerprint(key)) return std::nullopt;
    return std::pair{std::string(key), std::string(token)};
}

} // namespace controller_history_detail

// One record per explicitly assigned controller. Independent records let
// two windows remember different controllers without replacing each other's entries.
inline ControllerPaths load_controller_paths(const std::filesystem::path& directory) {
    ControllerPaths paths;
    if (!rt::valid_file_path(directory)) return paths;
    std::error_code ec;
    // Leftover staging files and invalid records do not occupy history slots.
    for (std::filesystem::directory_iterator it(rt::storage_path(directory), ec), end;
         !ec && it != end && paths.size() < 1024; it.increment(ec)) {
        if (it->path().extension() != ".txt") continue;
        if (auto entry = controller_history_detail::read_entry(it->path()))
            paths.insert(std::move(*entry));
    }
    return paths;
}

inline bool remember_controller_path(const std::filesystem::path& directory, const std::string& key, const std::string& token) {
    using namespace controller_history_detail;
    if (!rt::valid_file_path(directory) || !valid_key(key) || !valid_fingerprint(token)) return false;
    std::error_code ec;
    std::filesystem::create_directories(rt::storage_path(directory), ec);
    if (ec) return false;
    const auto file = rt::storage_path(directory / (controller_fingerprint(key) + ".txt"));
    if (auto old = read_entry(file)) {
        if (old->first != key) return false;
        if (old->second == token) return true;
    }
    return rt::write_file_atomically(file, key + "\n" + token + "\n");
}

} // namespace qilin::host
