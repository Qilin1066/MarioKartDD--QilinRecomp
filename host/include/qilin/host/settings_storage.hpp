#pragma once

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "qilin/rt/file.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdlib.h>  // (_doserrno)
#endif

namespace qilin::settings_io {

// Settings are small text files. Refuse oversized files before parsing, and
// enforce the same limit while reading in case the file is still growing.
inline constexpr size_t max_settings_bytes = 1024 * 1024;

inline bool read_text(const std::filesystem::path& path, std::string& bytes, bool& missing) {
    namespace fs = std::filesystem;
    missing = false;
    if (path.empty() || path.native().find(fs::path::value_type{}) != fs::path::string_type::npos) return false;
    const auto file = rt::storage_path(path);
    std::error_code ec;
    const auto entry = fs::symlink_status(file, ec);
    if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory ||
        (!ec && entry.type() == fs::file_type::not_found)) {
        missing = true;
        return false;
    }
    if (ec || !fs::is_regular_file(file, ec) || ec || fs::file_size(file, ec) > max_settings_bytes || ec)
        return false;
    std::ifstream input(file, std::ios::binary);
#if defined(_WIN32)
    // Held by another program just now (a sync client, a backup, a virus scanner): waited for up to half a second. Read
    // once at the start, a failure left out the player's settings, and the saving of any change, for the whole run.
    for (int tries = 0; !input && tries < 50 && (_doserrno == ERROR_SHARING_VIOLATION || _doserrno == ERROR_LOCK_VIOLATION); ++tries) {
        Sleep(10);
        input.open(file, std::ios::binary);
    }
#endif
    if (!input) return false;
    std::string candidate;
    char chunk[4096];
    while (input.read(chunk, sizeof chunk) || input.gcount() != 0) {
        const auto count = static_cast<size_t>(input.gcount());
        if (count > max_settings_bytes - candidate.size()) return false;
        candidate.append(chunk, count);
    }
    if (input.bad() || !input.eof()) return false;
    input.clear();
    input.close();
    if (input.fail()) return false;
    bytes.swap(candidate);
    return true;
}

// Each edit or damaged file gets a free name. If a retry already has an
// identical regular backup, it can use that one without filling the folder.
inline std::filesystem::path keep_copy(const std::filesystem::path& base, std::string_view bytes) {
    namespace fs = std::filesystem;
    if (!rt::valid_file_path(base)) return {};
    for (unsigned version = 0; version < 10000; ++version) {
        auto backup = base;
        if (version) backup += "." + std::to_string(version);
        std::error_code ec;
        const auto status = fs::symlink_status(rt::storage_path(backup), ec);
        if (status.type() == fs::file_type::not_found) {
            if (rt::write_new_file_atomically(backup, bytes, &ec)) return backup;
            if (ec != std::errc::file_exists) return {};
        } else if (ec) {
            return {};
        } else if (fs::is_regular_file(status)) {
            std::string before;
            bool missing = false;
            if (read_text(backup, before, missing) && before == bytes) return backup;
        }
    }
    return {};
}

}  // namespace qilin::settings_io
