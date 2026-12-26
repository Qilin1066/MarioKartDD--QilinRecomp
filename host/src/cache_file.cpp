#include "qilin/host/cache_file.hpp"
#include "storage_path.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#include <process.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#endif

namespace qilin::host::cache_file {

namespace {
#if !defined(_WIN32)
bool sync_descriptor(int fd) {
    int result;
    do {
        result = fsync(fd);
    } while (result == -1 && errno == EINTR);
    return result == 0;
}
#endif

bool valid_path(const std::filesystem::path& path) {
    return !path.empty() && path.native().find(std::filesystem::path::value_type{}) == std::filesystem::path::string_type::npos;
}

constexpr std::string_view kTemporary = ".qilin.tmp.cache.";

// "<kTemporary><digits>.<digits>", as replace() names them.
bool is_temporary(const std::filesystem::path& path) {
    static const std::filesystem::path::string_type start = std::filesystem::path(kTemporary).native();
    const std::filesystem::path::string_type name = path.filename().native();
    if (!name.starts_with(start)) return false;
    size_t at = start.size();
    const auto digits = [&] {
        const size_t from = at;
        while (at < name.size() && name[at] >= '0' && name[at] <= '9') ++at;
        return at > from;
    };
    return digits() && at < name.size() && name[at++] == '.' && digits() && at == name.size();
}

// Whether the process of that number runs still (or another has its number now).
bool process_running(unsigned long id) {
#ifdef _WIN32
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
    if (!process) return GetLastError() == ERROR_ACCESS_DENIED;
    DWORD code = 0;
    const bool runs = !GetExitCodeProcess(process, &code) || code == STILL_ACTIVE;
    CloseHandle(process);
    return runs;
#else
    return kill(static_cast<pid_t>(id), 0) == 0 || errno == EPERM;
#endif
}

// The process that wrote a cache's temporary as the versions before 14 December 2026 named it,
// "pipelines<...>.tmp.<process>.<number>", or 0: another file. (Compared as the system has the name:
// u8string() throws at half a UTF-16 pair, which Windows allows in one.)
unsigned long old_temporary(const std::filesystem::path& path) {
    const std::filesystem::path file = path.filename(), begins("pipelines"), mark(".tmp.");
    const auto& name = file.native();
    const size_t at = name.find(mark.native());
    if (!name.starts_with(begins.native()) || at == name.npos) return 0;
    size_t k = at + mark.native().size();
    unsigned long process = 0;
    const size_t first = k;
    for (; k < name.size() && name[k] >= '0' && name[k] <= '9'; ++k) {
        if (k - first == 9) return 0;  // (no process's number)
        process = process * 10 + static_cast<unsigned long>(name[k] - '0');
    }
    if (k == name.size() || name[k] != '.' || ++k == name.size()) return 0;
    for (; k < name.size(); ++k)
        if (name[k] < '0' || name[k] > '9') return 0;
    return process;
}

// Those of programs that ended while they wrote one: nothing has taken them away since the name changed
// (249 MB of them were found in one data folder). Once a day old, and that program not running.
void remove_old_temporaries(const std::filesystem::path& folder) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto now = fs::file_time_type::clock::now();
    for (fs::directory_iterator it(folder.empty() ? fs::path(".") : folder, ec), end; !ec && it != end; it.increment(ec)) {
        const unsigned long process = old_temporary(it->path());
        std::error_code each;
        if (!process || !fs::is_regular_file(it->symlink_status(each)) || each) continue;
        const auto written = fs::last_write_time(it->path(), each);
        if (!each && now - written > std::chrono::hours(24) && !process_running(process)) fs::remove(it->path(), each);
    }
}

// The temporaries of programs that ended while writing (a crash, a closed console): nothing else
// would ever remove them, and a cache's is tens of megabytes. Only those older than an hour: a younger
// one may be another running game's.
void remove_abandoned(const std::filesystem::path& folder) {
    remove_old_temporaries(folder);
    std::error_code ec;
    const auto now = std::filesystem::file_time_type::clock::now();
    for (std::filesystem::directory_iterator it(folder.empty() ? std::filesystem::path(".") : folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code each;
        if (!is_temporary(it->path())) continue;
        if (!std::filesystem::is_regular_file(it->symlink_status(each)) || each) continue;
        const auto written = std::filesystem::last_write_time(it->path(), each);
        if (!each && now - written > std::chrono::hours(1)) std::filesystem::remove(it->path(), each);
    }
}

// Road Rage's checked replacement: a unique sibling temporary, synced and
// closed before replacing the last complete cache. No game data belongs here.
std::atomic<unsigned> serial{0};
std::mutex cache_updates;
template <typename Write>
bool replace(const std::filesystem::path& link, Write write_contents) {
    if (!valid_path(link)) return false;
    // A file that is a symbolic link (a cache kept on another drive) is replaced where it points: renaming
    // over the link itself made it a plain file on the drive it was moved off.
    std::filesystem::path path = link;
    if (std::error_code ec; std::filesystem::is_symlink(std::filesystem::symlink_status(link, ec))) {
        auto target = std::filesystem::weakly_canonical(link, ec);
        if (!ec && !target.empty()) path = std::move(target);
    }
    remove_abandoned(path.parent_path());
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = static_cast<int>(getpid());
#endif
    std::filesystem::path temporary;
    std::FILE* file = nullptr;
    for (unsigned attempt = 0; attempt < 32 && !file; ++attempt) {
        temporary = path.parent_path() / (std::string(kTemporary) + std::to_string(pid) + "." + std::to_string(serial.fetch_add(1)));
#ifdef _WIN32
        file = _wfopen(temporary.c_str(), L"wbx");
#else
        file = std::fopen(temporary.c_str(), "wbx");
#endif
        if (!file && errno != EEXIST) break;
    }
    if (!file) return false;
    bool ok = write_contents(file) && std::fflush(file) == 0;
#ifdef _WIN32
    if (ok) ok = _commit(_fileno(file)) == 0;
#else
    if (ok) ok = sync_descriptor(fileno(file));
#endif
    if (std::fclose(file) != 0) ok = false;
    if (ok) {
#ifdef _WIN32
        // A replacement fails for a moment with ACCESS_DENIED or SHARING_VIOLATION while the file it
        // replaces is held: by another writer's rename to the same name (two at once fail this way on
        // some volumes every time), a virus scanner or the search indexer reading the new file. Tried
        // again for up to a second, not for a folder in its place. (One such moment failed the write.)
        for (int tries = 0;; ++tries) {
            ok = MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
            if (ok || tries == 100) break;
            const DWORD error = GetLastError();
            const DWORD attributes = GetFileAttributesW(path.c_str());
            if ((error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION) ||
                (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)))
                break;
            Sleep(10);
        }
#else
        std::error_code ec;
        std::filesystem::rename(temporary, path, ec);
        ok = !ec;
        if (ok) {
            const auto parent = path.has_parent_path() ? path.parent_path() : std::filesystem::path(".");
            const int directory = open(parent.c_str(), O_RDONLY | O_DIRECTORY);
            if (directory >= 0) { (void)sync_descriptor(directory); close(directory); }
        }
#endif
    }
    if (!ok) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
    }
    return ok;
}

bool put(std::FILE* file, std::string_view bytes) {
    return bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
}
}  // namespace

namespace {
// The seal: the mark, the length, the hash and eight zero bytes (the bytes after it as aligned as the
// file's own), in this computer's byte order: the file is only ever this computer's.
constexpr std::string_view kSeal = "QILSEAL1";
constexpr size_t kSealBytes = 32;

// Eight bytes at a time (a cache can be 80 MB), each step undoable, so no one changed byte goes unseen.
uint64_t hash_of(std::string_view bytes) {
    uint64_t h = 0x9E3779B97F4A7C15u ^ bytes.size();
    for (size_t at = 0; at < bytes.size(); at += 8) {
        uint64_t word = 0;
        std::memcpy(&word, bytes.data() + at, bytes.size() - at < 8 ? bytes.size() - at : 8);
        h = (h ^ word) * 0x9FB21C651E98DF25u;
        h ^= h >> 32;
    }
    return h;
}
// Whether the file is `seal` and `bytes` already, byte for byte. (A changed cache mostly differs in the seal.)
bool holds(const std::filesystem::path& path, std::string_view seal, std::string_view bytes) {
    std::error_code ec;
    if (std::filesystem::file_size(path, ec) != seal.size() + bytes.size() || ec) return false;
    std::ifstream file(path, std::ios::binary);
    std::array<char, 65536> block;
    for (std::string_view part : {seal, bytes})
        while (!part.empty()) {
            const size_t n = std::min(part.size(), block.size());
            if (!file.read(block.data(), static_cast<std::streamsize>(n)) || std::memcmp(block.data(), part.data(), n) != 0) return false;
            part.remove_prefix(n);
        }
    return true;
}
}  // namespace

bool write(const std::filesystem::path& path, std::string_view bytes) {
    if (!valid_path(path)) return false;
    const std::lock_guard lock(cache_updates);
    return replace(detail::storage_path(path), [&](std::FILE* file) { return put(file, bytes); });
}

void clear_abandoned(const std::filesystem::path& path) {
    if (!valid_path(path)) return;
    const std::lock_guard lock(cache_updates);
    remove_abandoned(detail::storage_path(path).parent_path());
}

bool write_sealed(const std::filesystem::path& path, std::string_view bytes) {
    char seal[kSealBytes] = {};
    const uint64_t numbers[2] = {bytes.size(), hash_of(bytes)};
    std::memcpy(seal, kSeal.data(), kSeal.size());
    std::memcpy(seal + kSeal.size(), numbers, sizeof numbers);
    if (!valid_path(path)) return false;
    const std::lock_guard lock(cache_updates);
    const auto destination = detail::storage_path(path);
    // The same again (every pipeline came out of the cache: most runs of a game played before): tens of
    // megabytes were written and synced for nothing, at each save. (All of it compared: one damaged on the
    // disk, whose seal is still right, has to be written.)
    if (holds(destination, {seal, sizeof seal}, bytes)) {
        remove_abandoned(destination.parent_path());
        return true;
    }
    return replace(destination, [&](std::FILE* file) { return put(file, {seal, sizeof seal}) && put(file, bytes); });
}

std::optional<std::string_view> unsealed(std::string_view file) {
    if (!file.starts_with(kSeal)) return file;
    if (file.size() < kSealBytes) return std::nullopt;
    uint64_t numbers[2];
    std::memcpy(numbers, file.data() + kSeal.size(), sizeof numbers);
    const std::string_view bytes = file.substr(kSealBytes);
    if (numbers[0] != bytes.size() || numbers[1] != hash_of(bytes)) return std::nullopt;
    return bytes;
}

Contents read_sealed(const std::filesystem::path& path) {
    Contents out;
    std::error_code ec;
    const auto size = std::filesystem::file_size(detail::storage_path(path), ec);
    if (ec || size == 0 || size > SIZE_MAX / 2) return out;
    std::FILE* f = rt::open_file(path, "rb");
    if (!f) return out;
    out.size = static_cast<size_t>(size);
    out.file.reset(new (std::nothrow) char[out.size]);  // (not cleared first: it can be hundreds of megabytes)
    std::setvbuf(f, nullptr, _IONBF, 0);                // (straight into it)
    size_t got = 0;
    while (out.file && got < out.size) {
        const size_t n = std::fread(out.file.get() + got, 1, out.size - got, f);
        if (n == 0) break;
        got += n;
    }
    std::fclose(f);
    if (out.file && got == out.size)
        if (const auto bytes = unsealed({out.file.get(), got})) {
            out.bytes = *bytes;
            return out;
        }
    out.file.reset();
    return out;
}

// Keep a key journal whole on failure, so the producer can retry every byte
// without appending a duplicate prefix or a second header after a short write.
bool append(const std::filesystem::path& path, std::string_view bytes) {
    if (!valid_path(path)) return false;
    if (bytes.empty()) return true;
    // Serialize the read and publication with other updates in this process.
    const std::lock_guard lock(cache_updates);
    const auto destination = detail::storage_path(path);
    std::error_code ec;
    const bool exists = std::filesystem::exists(destination, ec);
    if (ec) return false;
    if (exists && (!std::filesystem::is_regular_file(destination, ec) || ec)) return false;
    return replace(destination, [&](std::FILE* file) {
        if (!exists) return put(file, bytes);
        std::ifstream input(destination, std::ios::binary);
        if (!input) return false;
        std::array<char, 65536> block;
        for (;;) {
            input.read(block.data(), static_cast<std::streamsize>(block.size()));
            if (input.bad() || (input.fail() && !input.eof()) ||
                !put(file, {block.data(), static_cast<size_t>(input.gcount())})) return false;
            if (input.eof()) break;
        }
        // Close the original before replacing it on Windows.
        input.clear();
        input.close();
        return !input.fail() && put(file, bytes);
    });
}

}  // namespace qilin::host::cache_file
