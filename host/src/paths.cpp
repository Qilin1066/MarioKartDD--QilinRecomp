// Where this port keeps what it writes (paths.hpp).
#include "qilin/host/paths.hpp"
#include "storage_path.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <system_error>
#include <algorithm>
#include <mutex>
#include <string_view>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include "qilin/host/vulkan.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#if defined(QILIN_ANDROID)
#include <SDL3/SDL_system.h>
#endif
#if defined(QILIN_IOS)
#include "qilin/host/ios.hpp"
#endif

namespace qilin::host {

namespace {
std::filesystem::path user_data_base() {
#if defined(_WIN32)
    // Wide: a narrow getenv gives it in the ANSI code page, which can't hold every
    // user name (Japanese on an English Windows, say) where the UTF-8 manifest
    // isn't in effect (Windows before 10 version 1903, a build without it).
    if (const wchar_t* p = _wgetenv(L"LOCALAPPDATA"); p && *p) return p;
    // (A program that starts the game with an environment of its own may leave LOCALAPPDATA out:
    // the profile's own AppData\Local is the same folder. Before, the game stopped at once.)
    if (const wchar_t* p = _wgetenv(L"USERPROFILE"); p && *p) return std::filesystem::path(p) / L"AppData" / L"Local";
#elif defined(QILIN_ANDROID)
    if (const char* p = SDL_GetAndroidInternalStoragePath(); p && *p) return p;
#elif defined(QILIN_IOS)
    // The app's Documents, which the Files app shows (UIFileSharingEnabled):
    // the player can copy saves (the memory cards) in and out.
    return ios::documents();
#elif defined(__APPLE__)
    if (const char* p = std::getenv("HOME"); p && *p) return std::filesystem::path(p) / "Library" / "Application Support";
#else
    // Only an absolute XDG_DATA_HOME counts (the XDG Base Directory spec: a relative one is ignored);
    // one relative to wherever the game was started from would put the saves somewhere else each time.
    if (const char* p = std::getenv("XDG_DATA_HOME"); p && *p == '/') return p;
    if (const char* p = std::getenv("HOME"); p && *p) return std::filesystem::path(p) / ".local" / "share";
#endif
    return {};
}
}  // namespace

std::string file_url(const std::filesystem::path& path) {
    if (!rt::valid_file_path(path)) return {};
    std::error_code error;
    const auto absolute = path.is_absolute() ? path : std::filesystem::absolute(path, error);
    if (error) return {};
    const auto utf8 = absolute.generic_u8string();
    std::string_view location(reinterpret_cast<const char*>(utf8.data()), utf8.size());
    std::string url = "file://";
#if defined(_WIN32)
    if (location.starts_with("//?/UNC/")) {
        location.remove_prefix(8);
    } else {
        if (location.starts_with("//?/")) location.remove_prefix(4);
        if (location.starts_with("//")) location.remove_prefix(2);
        else url += '/';
    }
#endif
    constexpr char hex[] = "0123456789ABCDEF";
    for (unsigned char ch : location) {
        if ((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            ch == '/' || ch == ':' || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            url += static_cast<char>(ch);
        } else {
            url += '%';
            url += hex[ch >> 4];
            url += hex[ch & 15];
        }
    }
    return url;
}

std::filesystem::path user_folder() {
    static const std::filesystem::path folder = [] {
        std::filesystem::path p;
        std::error_code ec;
        // MKDD_SAVE_DIR, or QILIN_SAVE_DIR, which the player kit's launcher takes for the same folder
        // (tools/player-kit/launcher/kit.hpp) and passes to the game with data_folder = beside: its disc
        // choice and build cache stay beside the saves. (As Billy Hatcher QilinRecomp's.)
#if defined(_WIN32)
        const wchar_t* env = _wgetenv(L"MKDD_SAVE_DIR");  // (wide, as LOCALAPPDATA above)
        if (!env || !*env) env = _wgetenv(L"QILIN_SAVE_DIR");
#else
        const char* env = std::getenv("MKDD_SAVE_DIR");
        if (!env || !*env) env = std::getenv("QILIN_SAVE_DIR");
#endif
        if (env && *env) {
            p = env;
        } else {
            const std::filesystem::path base = user_data_base();
#if defined(_WIN32)
            if (base.empty()) die("can't find a folder for saves: no LOCALAPPDATA or USERPROFILE in the environment (or set MKDD_SAVE_DIR)");
#else
            if (base.empty()) die("can't find a folder for saves: no HOME or XDG_DATA_HOME in the environment (or set MKDD_SAVE_DIR)");
#endif
            p = base / "qilin" / "mkdd";
        }
        // Keep a relative override anchored where the game first resolved it.
        p = std::filesystem::absolute(p, ec);
        if (ec) die("can't resolve the folder for saves: %s", ec.message().c_str());
        std::filesystem::create_directories(detail::storage_path(p), ec);
        if (ec) die("can't create %s: %s", utf8_path(p).c_str(), ec.message().c_str());
        return p;
    }();
    return folder;
}

namespace {
#if defined(_WIN32)
HANDLE g_lock = INVALID_HANDLE_VALUE;  // mkdd.lock, opened unshared
#else
int g_lock = -1;  // mkdd.lock, under flock (closed on exec: restart.cpp's execvp takes it again)
#endif
std::mutex g_lock_mutex;
}  // namespace

bool lock_user_folder(unsigned wait_ms) {
    const auto path = detail::storage_path(user_folder() / "mkdd.lock");
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    for (;;) {
        std::unique_lock lock(g_lock_mutex);
#if defined(_WIN32)
        // No sharing: a second open fails with a sharing violation while this handle lives.
        // Deleted when the handle closes (on unlock, or by Windows when the process ends, however it ends), so
        // no .lock is left in the folder after the game for a player to take as a sign it didn't close properly.
        const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS,
                                     FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            g_lock = h;
            return true;
        }
        const DWORD error = GetLastError();
        // (Access denied, or delete pending, is also the last copy's lock still being deleted, held a
        // moment by a virus scanner or the indexer as that copy closed: tried again within the wait,
        // not taken at once for a folder that can't be locked, the game then running unlocked.)
        const bool retry = (error == ERROR_ACCESS_DENIED || error == ERROR_DELETE_PENDING) && std::chrono::steady_clock::now() < until;
        if (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION && !retry) {
            std::fprintf(stderr, "mkdd: %s can't be opened (error %lu): another copy of the game on this folder won't be noticed\n",
                         utf8_path(path).c_str(), static_cast<unsigned long>(error));
            return true;
        }
#else
        int fd;
        do { fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644); } while (fd < 0 && errno == EINTR);
        if (fd < 0) {
            std::fprintf(stderr, "mkdd: %s can't be opened (%s): another copy of the game on this folder won't be noticed\n",
                         path.c_str(), std::strerror(errno));
            return true;
        }
        int result;
        do { result = flock(fd, LOCK_EX | LOCK_NB); } while (result != 0 && errno == EINTR);
        if (result == 0) {
            g_lock = fd;
            return true;
        }
        const int error = errno;
        close(fd);
        if (error != EWOULDBLOCK && error != EAGAIN) {
            std::fprintf(stderr, "mkdd: %s can't be locked (%s): another copy of the game on this folder won't be noticed\n",
                         path.c_str(), std::strerror(error));
            return true;
        }
#endif
        lock.unlock();
        const auto now = std::chrono::steady_clock::now();
        if (now >= until) return false;
        std::this_thread::sleep_until(std::min(until, now + std::chrono::milliseconds(50)));
    }
}

void unlock_user_folder() {
    const std::lock_guard lock(g_lock_mutex);
#if defined(_WIN32)
    if (g_lock != INVALID_HANDLE_VALUE) CloseHandle(g_lock), g_lock = INVALID_HANDLE_VALUE;
#else
    if (g_lock >= 0) close(g_lock), g_lock = -1;
#endif
}

}  // namespace qilin::host
