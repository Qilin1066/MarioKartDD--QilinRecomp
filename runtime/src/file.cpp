#include "qilin/rt/file.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX  // MinGW defines it already
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#endif

namespace qilin::rt {

FILE* open_file_waiting(const std::filesystem::path& path, const char* mode, std::chrono::milliseconds limit) {
    FILE* file = open_file(path, mode);
#if defined(_WIN32)
    const auto until = std::chrono::steady_clock::now() + limit;
    while (!file && (_doserrno == ERROR_SHARING_VIOLATION || _doserrno == ERROR_LOCK_VIOLATION) &&
           std::chrono::steady_clock::now() < until) {
        Sleep(10);
        file = open_file(path, mode);
    }
#else
    (void)limit;
#endif
    return file;
}

bool held_for_now(const std::filesystem::path& path) {
#if defined(_WIN32)
    const auto passes = [](DWORD error) {
        switch (error) {
        case ERROR_SHARING_VIOLATION:
        case ERROR_LOCK_VIOLATION:
        case ERROR_TOO_MANY_OPEN_FILES:
        case 362:  // ERROR_CLOUD_FILE_PROVIDER_NOT_RUNNING (by number: not in every SDK's winerror.h)
        case 388:  // ERROR_CLOUD_FILE_NETWORK_UNAVAILABLE
        case 389:  // ERROR_CLOUD_FILE_UNSUCCESSFUL
        case 393:  // ERROR_CLOUD_FILE_REQUEST_ABORTED
        case 398:  // ERROR_CLOUD_FILE_REQUEST_CANCELED
        case 426:  // ERROR_CLOUD_FILE_REQUEST_TIMEOUT
            return true;
        default: return false;
        }
    };
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return passes(GetLastError());
    char byte = 0;
    DWORD got = 0;
    const bool now = ReadFile(file, &byte, 1, &got, nullptr) || passes(GetLastError());  // (readable again: let go since)
    CloseHandle(file);
    return now;
#else
    const auto passes = [](int error) {
        return error == EINTR || error == EAGAIN || error == EBUSY || error == EMFILE || error == ENFILE || error == ENOMEM;
    };
    const int file = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (file < 0) return passes(errno);
    char byte = 0;
    const bool now = ::read(file, &byte, 1) >= 0 || passes(errno);
    ::close(file);
    return now;
#endif
}

#if !defined(_WIN32)
static void sync_parent(const std::filesystem::path& path) {
    const auto folder = path.has_parent_path() ? path.parent_path() : std::filesystem::path(".");
    const int fd = open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        (void)sync_descriptor(fd);
        close(fd);
    }
}
#endif

void rename_file(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code& ec) {
    if (!valid_file_path(from) || !valid_file_path(to)) {
        ec = std::make_error_code(std::errc::invalid_argument);
        return;
    }
#if defined(_WIN32)
    ec.clear();
    const auto source = storage_path(from), destination = storage_path(to);
    // A replacement fails for a moment with ACCESS_DENIED or SHARING_VIOLATION while the file it
    // replaces is held: by a virus scanner or the search indexer reading the save just written, a
    // sync client, or another program's rename to the same name. Tried again for up to a second, as
    // cache_file's, not for a folder in its place, which no wait undoes. (One such moment failed the save.)
    // A read-only file in the way (a save copied from a disc, an archive or another PC keeps the
    // attribute) is replaced as elsewhere, where a rename doesn't ask the file it replaces: here it was
    // refused for good, and every later save of that file failed. Its attribute is put back if the
    // replacement still fails.
    DWORD cleared = 0;
    for (int tries = 0;; ++tries) {
        if (MoveFileExW(source.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return;
        const DWORD error = GetLastError();
        const DWORD attributes = GetFileAttributesW(destination.c_str());
        if (!cleared && error == ERROR_ACCESS_DENIED && attributes != INVALID_FILE_ATTRIBUTES &&
            (attributes & FILE_ATTRIBUTE_READONLY) && !(attributes & FILE_ATTRIBUTE_DIRECTORY) &&
            SetFileAttributesW(destination.c_str(), attributes & ~DWORD{FILE_ATTRIBUTE_READONLY})) {
            cleared = attributes;
            continue;
        }
        if (tries == 100 || (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION) ||
            (attributes != INVALID_FILE_ATTRIBUTES && (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY)))) {
            if (cleared) (void)SetFileAttributesW(destination.c_str(), cleared);
            ec.assign(static_cast<int>(error), std::system_category());
            return;
        }
        Sleep(10);
    }
#else
    std::filesystem::rename(from, to, ec);
    // The new name is an entry in the folder: on the disk once the folder is.
    if (!ec) sync_parent(to);
#endif
}

bool g_no_links_for_test = false;

void rename_file_exclusive(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code& ec) {
    if (!valid_file_path(from) || !valid_file_path(to)) {
        ec = std::make_error_code(std::errc::invalid_argument);
        return;
    }
    ec.clear();
#if defined(_WIN32)
    const auto source = storage_path(from), destination = storage_path(to);
    for (int tries = 0;; ++tries) {
        if (MoveFileExW(source.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH)) return;
        const DWORD error = GetLastError();
        if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS ||
            GetFileAttributesW(destination.c_str()) != INVALID_FILE_ATTRIBUTES) {
            ec = std::make_error_code(std::errc::file_exists);
            return;
        }
        if (tries == 100 || (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION)) {
            ec.assign(static_cast<int>(error), std::system_category());
            return;
        }
        Sleep(10);
    }
#else
    bool moved = false;
#if defined(__linux__) && defined(SYS_renameat2)
    constexpr unsigned rename_noreplace = 1;
    errno = EINVAL;
    moved = !g_no_links_for_test && syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), rename_noreplace) == 0;
    if (!moved && errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP) {
        ec.assign(errno, std::generic_category());
        return;
    }
#elif defined(__APPLE__) && defined(RENAME_EXCL)
    errno = EINVAL;
    moved = !g_no_links_for_test && renamex_np(from.c_str(), to.c_str(), RENAME_EXCL) == 0;
    if (!moved && errno != EINVAL && errno != EOPNOTSUPP && errno != ENOTSUP) {
        ec.assign(errno, std::generic_category());
        return;
    }
#endif
    if (!moved && !g_no_links_for_test && link(from.c_str(), to.c_str()) == 0) {
        if (unlink(from.c_str()) != 0) {
            ec.assign(errno, std::generic_category());
            return;
        }
        moved = true;
    } else if (!moved && !g_no_links_for_test && errno != EPERM && errno != EOPNOTSUPP && errno != ENOTSUP && errno != ENOSYS && errno != EINVAL &&
               errno != EACCES && errno != EMLINK) {
        ec.assign(errno, std::generic_category());
        return;
    }
    // A drive with neither (exFAT, some network and FUSE folders): no new save, settings file or save history could be
    // written there. The name is taken by an empty file first, which the rename then replaces.
    if (!moved) {
        const int held = open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (held < 0) {
            ec.assign(errno, std::generic_category());
            return;
        }
        close(held);
        if (rename(from.c_str(), to.c_str()) != 0) {
            const int why = errno;
            (void)unlink(to.c_str());
            ec.assign(why, std::generic_category());
            return;
        }
    }
    sync_parent(to);
#endif
}

bool remove_file(const std::filesystem::path& path, std::error_code& ec) {
    ec.clear();
    if (!valid_file_path(path)) {
        ec = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
#if defined(_WIN32)
    const auto target = storage_path(path);
    DWORD cleared = 0;  // (a read-only file is deleted too, as elsewhere)
    for (int tries = 0;; ++tries) {
        if (DeleteFileW(target.c_str())) return true;
        const DWORD error = GetLastError();
        if (tries == 100 || (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION)) {
            if (cleared) (void)SetFileAttributesW(target.c_str(), cleared);
            ec = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
                     ? std::make_error_code(std::errc::no_such_file_or_directory)
                     : std::error_code(static_cast<int>(error), std::system_category());
            return false;
        }
        const DWORD attributes = GetFileAttributesW(target.c_str());
        if (!cleared && attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_READONLY) &&
            !(attributes & FILE_ATTRIBUTE_DIRECTORY) && SetFileAttributesW(target.c_str(), attributes & ~DWORD{FILE_ATTRIBUTE_READONLY})) {
            cleared = attributes;
            continue;
        }
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY))) {
            ec.assign(static_cast<int>(error), std::system_category());
            return false;
        }
        Sleep(10);
    }
#else
    if (::unlink(path.c_str()) != 0) {
        ec.assign(errno, std::generic_category());
        return false;
    }
    const std::filesystem::path folder = path.has_parent_path() ? path.parent_path() : std::filesystem::path(".");
    const int fd = open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        (void)sync_descriptor(fd);
        close(fd);
    }
    return true;
#endif
}

std::filesystem::path open_frame_dump(const std::filesystem::path& path, std::error_code& ec) {
    namespace fs = std::filesystem;
    if (!valid_file_path(path)) {
        ec = std::make_error_code(std::errc::invalid_argument);
        return {};
    }
    // The caller stores this directory and writes frames over successive polls.
    const auto root = fs::absolute(path, ec);
    if (ec) return {};
    const auto on_disk = storage_path(root);
    fs::create_directories(on_disk, ec);
    if (ec) return {};
    const auto open_index = [&](const fs::path& folder) {
        std::FILE* index = open_file(folder / "frames.csv", "wbx");
        if (!index) {
            ec = std::error_code(errno ? errno : EIO, std::generic_category());
            return false;
        }
        const bool header = std::fputs("file,vi_retrace\n", index) >= 0 && std::fflush(index) == 0;
        const bool closed = std::fclose(index) == 0;
        if (!header || !closed) {
            std::error_code ignored;
            remove_file(folder / "frames.csv", ignored);
            ec = std::make_error_code(std::errc::io_error);
        }
        return header && closed;
    };
    // An empty root keeps the traditional layout. Reserve its index exclusively, since
    // two runs can observe the directory before either has produced its first file.
    if (fs::is_empty(on_disk, ec)) {
        if (open_index(root)) return root;
        if (ec != std::errc::file_exists) return {};
    } else if (ec) {
        return {};
    }
    for (uint64_t run = 2; run != 0; ++run) {
        const auto folder = root / ("run-" + std::to_string(run));
        if (fs::create_directory(storage_path(folder), ec)) {
            if (open_index(folder)) return folder;
            std::error_code ignored;
            fs::remove(storage_path(folder), ignored);
            return {};
        }
        if (ec && ec != std::errc::file_exists) return {};
    }
    ec = std::make_error_code(std::errc::file_exists);
    return {};
}

std::filesystem::path environment_path(const char* name) {
#if defined(_WIN32)
    const std::wstring wide_name(name, name + std::char_traits<char>::length(name));
    if (const wchar_t* value = _wgetenv(wide_name.c_str())) return std::filesystem::path(value);
#else
    if (const char* value = std::getenv(name)) return std::filesystem::path(value);
#endif
    return {};
}

static bool write_stream(const std::filesystem::path& path, const std::function<bool(std::FILE*)>& write,
                         std::error_code* error, bool replace);

static bool write_ppm_pixels(const std::filesystem::path& path, std::span<const uint8_t> rgba, uint32_t source_width,
                             uint32_t source_height, uint32_t width, uint32_t height, bool replace) try {
    if (!width || !height || width > source_width || height > source_height) return false;
    if (source_width > rgba.size() / 4 / source_height || rgba.size() != size_t{source_width} * source_height * 4)
        return false;

    const uint32_t left = (source_width - width) / 2, top = (source_height - height) / 2;
    std::vector<uint8_t> rgb(size_t{width} * 3);
    return write_stream(path, [&](std::FILE* out) {
        if (std::fprintf(out, "P6\n%u %u\n255\n", width, height) < 0) return false;
        for (uint32_t y = 0; y < height; ++y) {
            const uint8_t* row = rgba.data() + (size_t{top + y} * source_width + left) * 4;
            for (uint32_t x = 0; x < width; ++x) std::memcpy(rgb.data() + size_t{x} * 3, row + size_t{x} * 4, 3);
            if (std::fwrite(rgb.data(), 1, rgb.size(), out) != rgb.size()) return false;
        }
        return true;
    }, nullptr, replace);
} catch (const std::bad_alloc&) {
    return false;
}

bool write_ppm(const std::filesystem::path& path, std::span<const uint8_t> rgba,
               uint32_t source_width, uint32_t source_height, uint32_t width, uint32_t height) {
    return write_ppm_pixels(path, rgba, source_width, source_height, width, height, true);
}

bool write_new_ppm(const std::filesystem::path& path, std::span<const uint8_t> rgba,
                   uint32_t source_width, uint32_t source_height, uint32_t width, uint32_t height) {
    return write_ppm_pixels(path, rgba, source_width, source_height, width, height, false);
}

bool read_file(const std::filesystem::path& path, std::string& bytes) {
    const auto close_file = [](std::FILE* file) { std::fclose(file); };
    std::unique_ptr<std::FILE, decltype(close_file)> in(open_file(path, "rb"), close_file);
    if (!in) return false;
    std::string text;
    char buffer[4096];
    std::size_t count = 0;
    do {
        count = std::fread(buffer, 1, sizeof buffer, in.get());
        text.append(buffer, count);
    } while (count == sizeof buffer);
    if (std::ferror(in.get()) || !std::feof(in.get())) return false;
    if (std::fclose(in.release()) != 0) return false;
    bytes.swap(text);
    return true;
}

static bool write_stream(const std::filesystem::path& path, const std::function<bool(std::FILE*)>& write,
                         std::error_code* error, bool replace) {
    const auto finish = [error](std::error_code ec) {
        if (error) *error = ec;
        return !ec;
    };
    if (!valid_file_path(path) || !write) return finish(std::make_error_code(std::errc::invalid_argument));
    std::error_code ec;
    auto destination = std::filesystem::absolute(path, ec);
    if (ec) return finish(ec);
    static std::atomic<unsigned> serial{0};
#if defined(_WIN32)
    const auto pid = _getpid();
    destination = storage_path(destination);
#else
    const auto pid = getpid();
#endif
    std::filesystem::path tmp;
    std::FILE* out = nullptr;
    for (int attempt = 0; attempt < 32 && !out; ++attempt) {
        tmp = destination.parent_path() /
              (".qilin.tmp.write." + std::to_string(pid) + "." +
               std::to_string(serial.fetch_add(1, std::memory_order_relaxed)));
        out = open_file(tmp, "wbx");
        if (!out && errno != EEXIST) break;
    }
    if (!out) return finish(std::error_code(errno ? errno : EIO, std::generic_category()));
    const auto remove_temporary = [&] {
        std::error_code ignored;
        std::filesystem::remove(storage_path(tmp), ignored);
    };
#if !defined(_WIN32)
    // The file it replaces keeps its permissions: the copy was made with the process's default, so a
    // file the player had kept to themselves (0600) was opened to every user of the machine.
    if (struct stat before; replace && stat(destination.c_str(), &before) == 0 && S_ISREG(before.st_mode) &&
                            fchmod(fileno(out), before.st_mode & 07777) != 0) {
        // (Kept as made: the write itself goes on.)
    }
#endif
    errno = 0;
    try {
        if (!write(out) || !sync_file(out))
            ec = std::error_code(errno ? errno : EIO, std::generic_category());
    } catch (...) {
        std::fclose(out);
        remove_temporary();
        throw;
    }
    errno = 0;
    if (std::fclose(out) != 0 && !ec) ec = std::error_code(errno ? errno : EIO, std::generic_category());
    if (!ec) {
        if (replace) rename_file(tmp, destination, ec);
        else rename_file_exclusive(tmp, destination, ec);
    }
    if (ec) remove_temporary();
    return finish(ec);
}

bool write_stream_atomically(const std::filesystem::path& path, const std::function<bool(std::FILE*)>& write,
                             std::error_code* error) {
    return write_stream(path, write, error, true);
}

static bool write_bytes(const std::filesystem::path& path, std::string_view bytes, std::error_code* error, bool replace) {
    return write_stream(path, [bytes](std::FILE* out) {
        return bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), out) == bytes.size();
    }, error, replace);
}

bool write_file_atomically(const std::filesystem::path& path, std::string_view bytes, std::error_code* error) {
    return write_bytes(path, bytes, error, true);
}

bool write_new_file_atomically(const std::filesystem::path& path, std::string_view bytes, std::error_code* error) {
    return write_bytes(path, bytes, error, false);
}

}  // namespace qilin::rt
