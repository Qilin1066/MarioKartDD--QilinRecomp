// PNG and tar, the little of each a capture needs (capture.hpp).
#include "qilin/host/capture.hpp"
#include "png_write.hpp"
#include "storage_path.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <ctime>
#include <fstream>
#include <new>
#include <initializer_list>
#include <string_view>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#endif

#include "../../tools/player-kit/launcher/profile_redaction.hpp"

namespace qilin::host {

namespace {

constexpr uint64_t kMaxTarMemberSize = (uint64_t{1} << 33) - 1;  // eleven octal digits

bool capture_destination_vacant(const std::filesystem::path& path) {
    std::error_code ec;
    // A dangling symlink still occupies the destination.
    return std::filesystem::symlink_status(path, ec).type() == std::filesystem::file_type::not_found;
}

bool portable_member_component(std::string_view component) {
    if (component.empty() || component.back() == '.' || component.back() == ' ') return false;
    auto base = component.substr(0, component.find('.'));
    while (!base.empty() && base.back() == ' ') base.remove_suffix(1);
    if (base.size() != 3 && base.size() != 4) return true;
    const auto upper = [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - ('a' - 'A')) : c; };
    const std::array<char, 3> first{upper(base[0]), upper(base[1]), upper(base[2])};
    const std::string_view prefix(first.data(), first.size());
    if (base.size() == 3) return prefix != "CON" && prefix != "PRN" && prefix != "AUX" && prefix != "NUL";
    return base[3] < '1' || base[3] > '9' || (prefix != "COM" && prefix != "LPT");
}

std::string folded_member_path(std::string path) {
    for (char& c : path)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return path;
}

constexpr std::size_t kTarNameBytes = 100, kTarPrefixBytes = 155;
std::FILE* open_staged_tar(const std::filesystem::path& file, std::filesystem::path& stage) {
    static std::atomic<uint64_t> next{0};
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int attempt = 0; attempt < 64; ++attempt) {
        stage = file.parent_path() /
                (".qilin-capture-" + std::to_string(tick) + "-" + std::to_string(next.fetch_add(1, std::memory_order_relaxed)) + ".part");
        auto* out = rt::open_file(stage, "wbx");
        if (out || errno != EEXIST) return out;
    }
    return nullptr;
}

#if defined(_WIN32)
bool publish_capture_windows(const std::filesystem::path& stage, const std::filesystem::path& destination, bool replace) {
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
    for (int attempt = 0;; ++attempt) {
        if (MoveFileExW(stage.c_str(), destination.c_str(), flags)) return true;
        const DWORD error = GetLastError();
        if (attempt == 50 ||
            (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION))
            return false;
        const DWORD attributes = GetFileAttributesW(destination.c_str());
        const bool can_retry = attributes == INVALID_FILE_ATTRIBUTES
            ? GetLastError() == ERROR_FILE_NOT_FOUND
            : replace && !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY));
        if (!can_retry) return false;
        Sleep(10);
    }
}
#endif

void remove_staging_file(const std::filesystem::path& path) {
#if defined(_WIN32)
    for (int attempt = 0;; ++attempt) {
        if (DeleteFileW(path.c_str())) return;
        const DWORD error = GetLastError();
        if (attempt == 50 || (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION))
            return;
        Sleep(10);
    }
#else
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
#endif
}

bool publish_tar(const std::filesystem::path& stage, const std::filesystem::path& destination) {
#if defined(_WIN32)
    return publish_capture_windows(stage, destination, false);
#else
#if defined(__linux__) && defined(SYS_renameat2)
    constexpr unsigned dont_replace = 1;
    if (syscall(SYS_renameat2, AT_FDCWD, stage.c_str(), AT_FDCWD, destination.c_str(), dont_replace) == 0)
        return true;
    if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP) return false;
#elif defined(__APPLE__) && defined(RENAME_EXCL)
    if (renamex_np(stage.c_str(), destination.c_str(), RENAME_EXCL) == 0) return true;
    if (errno != EINVAL && errno != EOPNOTSUPP && errno != ENOTSUP) return false;
#endif
    // Older systems can publish a new name with a hard link. The caller
    // removes the staging name after publication.
    return link(stage.c_str(), destination.c_str()) == 0;
#endif
}
#if !defined(_WIN32)
void sync_capture_parent(const std::filesystem::path& published) {
    // Persist the directory entry after handing off the staged file.
    // Some filesystems cannot sync directories. Publication still succeeded.
    const int dir = open(published.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir >= 0) {
        (void)rt::sync_descriptor(dir);
        ::close(dir);
    }
}
#endif

}  // namespace

std::string capture_archive_name() {
    static std::atomic<uint64_t> serial{0};
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    const bool converted = localtime_s(&local, &now) == 0;
    const auto process = GetCurrentProcessId();
#else
    const bool converted = localtime_r(&now, &local) != nullptr;
    const auto process = getpid();
#endif
    char date[32]{};
    const char* stamp = converted && std::strftime(date, sizeof date, "%Y%m%d-%H%M%S", &local) ? date : "unknown";
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::string("capture-") + stamp + "-" + std::to_string(process) + "-" +
           std::to_string(tick) + "-" + std::to_string(serial.fetch_add(1, std::memory_order_relaxed));
}

std::vector<uint8_t> png_rgb(std::span<const uint8_t> rgba, uint32_t width, uint32_t height) try {
    if (width == 0 || height == 0 || width > 16384 || height > 16384 || size_t{width} * height * 4 != rgba.size()) return {};
    return png_file(rgba.data(), width, height, false);
} catch (const std::bad_alloc&) {
    return {};
}

static bool write_capture(const std::filesystem::path& file, const std::function<bool(std::FILE*)>& emit, bool replace) {
    if (!rt::valid_file_path(file) || !emit) return false;
    std::error_code ec;
    auto destination = std::filesystem::absolute(file, ec);
    if (ec) return false;
    destination = detail::storage_path(destination);
    if (replace) {
        std::error_code status_error;
        if (std::filesystem::is_symlink(std::filesystem::symlink_status(destination, status_error))) {
            destination = std::filesystem::canonical(destination, ec);
            if (ec) return false;
            destination = detail::storage_path(destination);
        }
    } else if (!capture_destination_vacant(destination)) {
        return false;
    }
    std::filesystem::path stage;
    std::FILE* out = open_staged_tar(destination, stage);
    if (!out) return false;
    bool ok;
    try {
        ok = emit(out) && !std::ferror(out) && rt::sync_file(out);
    } catch (...) {
        std::fclose(out);
        remove_staging_file(stage);
        throw;
    }
    ok = std::fclose(out) == 0 && ok;
    if (ok && replace) {
#if defined(_WIN32)
        ok = publish_capture_windows(stage, destination, true);
#else
        std::filesystem::rename(stage, destination, ec);
        ok = !ec;
#endif
    } else if (ok) {
        ok = publish_tar(stage, destination);
    }
    remove_staging_file(stage);
#if !defined(_WIN32)
    if (ok) sync_capture_parent(destination);
#endif
    return ok;
}

bool write_new_capture(const std::filesystem::path& file, const std::function<bool(std::FILE*)>& emit) {
    return write_capture(file, emit, false);
}

bool replace_capture(const std::filesystem::path& file, const std::function<bool(std::FILE*)>& emit) {
    return write_capture(file, emit, true);
}

TarWriter::TarWriter(const std::filesystem::path& file) {
    if (!rt::valid_file_path(file)) return;
    std::error_code ec;
    file_ = std::filesystem::absolute(file, ec);
    if (ec) return;
    file_ = detail::storage_path(file_);
    if (!capture_destination_vacant(file_)) return;
    out_ = open_staged_tar(file_, temporary_);
    ok_ = out_ != nullptr;
}

TarWriter::~TarWriter() {
    if (!out_) return;
    std::fclose(out_);
    remove_staging_file(temporary_);
}

bool TarWriter::member_paths(const std::string& name, std::vector<Member>& paths) const {
    if (name.empty() || name.size() > kTarPrefixBytes + 1 + kTarNameBytes) return false;
    for (const unsigned char c : name)
        if (c < 0x20 || c == 0x7f || std::string_view("\\:\"<>|?*").find(static_cast<char>(c)) != std::string_view::npos)
            return false;
    std::string_view path(name);
    for (size_t start = 0;;) {
        const auto slash = path.find('/', start);
        const bool file = slash == path.npos;
        const size_t end = file ? path.size() : slash;
        if (!portable_member_component(path.substr(start, end - start))) return false;
        const std::string prefix(path.substr(0, end));
        const auto existing = members_.find(folded_member_path(prefix));
        if (existing != members_.end()) {
            if (file || existing->second.file || existing->second.path != prefix) return false;
        } else {
            paths.push_back({prefix, file});
        }
        if (file) return true;
        start = slash + 1;
    }
}

void TarWriter::remember_paths(const std::vector<Member>& paths) {
    for (const auto& path : paths) members_.emplace(folded_member_path(path.path), path);
}

bool TarWriter::header(const std::string& name, uint64_t size) {
    if (size > kMaxTarMemberSize) return false;
    char h[512] = {};
    std::string_view member(name);
    if (member.size() > kTarNameBytes) {
        const auto split = member.rfind('/', kTarPrefixBytes);
        if (split == member.npos || member.size() - split - 1 > kTarNameBytes) return false;
        std::memcpy(h + 345, member.data(), split);
        member.remove_prefix(split + 1);
    }
    std::memcpy(h, member.data(), member.size());
    std::snprintf(h + 100, 8, "%07o", 0644u);
    std::snprintf(h + 108, 8, "%07o", 0u);
    std::snprintf(h + 116, 8, "%07o", 0u);
    std::snprintf(h + 124, 12, "%011llo", static_cast<unsigned long long>(size));
    const auto utc = std::time(nullptr);
    const auto stamp = utc > 0 ? std::min(static_cast<uint64_t>(utc), kMaxTarMemberSize) : 0;
    std::snprintf(h + 136, 12, "%011llo", static_cast<unsigned long long>(stamp));
    std::memset(h + 148, 0x20, 8);  // the checksum's own field counts as spaces
    h[156] = 0x30;                  // "0": a file
    std::memcpy(h + 257, "ustar", 6);
    h[263] = h[264] = 0x30;
    unsigned sum = 0;
    for (const char c : h) sum += static_cast<unsigned char>(c);
    std::snprintf(h + 148, 7, "%06o", sum);
    h[155] = 0x20;
    return std::fwrite(h, 1, sizeof h, out_) == sizeof h;
}

bool TarWriter::pad(uint64_t size) {
    static const char zeros[512] = {};
    const size_t bytes = static_cast<size_t>((512 - size % 512) % 512);
    return bytes == 0 || std::fwrite(zeros, 1, bytes, out_) == bytes;
}

void TarWriter::add(const std::string& name, const void* data, size_t size) {
    if (!out_) return;
    std::vector<Member> paths;
    ok_ = ok_ && (!size || data) && member_paths(name, paths) && header(name, size) &&
          (!size || std::fwrite(data, 1, size, out_) == size) && pad(size);
    if (ok_) remember_paths(paths);
}

void TarWriter::add_text(const std::string& name, std::string text) {
    const qilin::ProfileRedaction privacy;
    privacy.redact(text);
    add(name, text.data(), text.size());
}

bool TarWriter::add_text_file(const std::string& name, const std::filesystem::path& file) {
    const qilin::ProfileRedaction privacy;
    if (!out_ || !ok_ || !rt::valid_file_path(file)) return false;
    std::error_code ec;
    const auto source = detail::storage_path(file);  // (a long path on Windows, as add_file reads it)
    if (!std::filesystem::is_regular_file(source, ec)) return false;
    std::ifstream in(source, std::ios::binary | std::ios::ate);
    const auto size = static_cast<std::streamoff>(in.tellg());
    if (size < 0) return false;
    constexpr std::streamoff limit = 16 << 20;
    const auto count = std::min(size, limit + static_cast<std::streamoff>(privacy.lookbehind()));
    std::string tail(static_cast<std::size_t>(count), '\0');
    if (!in.seekg(size - count) || !in.read(tail.data(), count)) return false;
    privacy.redact(tail);
    if (tail.size() > static_cast<std::size_t>(limit)) tail.erase(0, tail.size() - static_cast<std::size_t>(limit));
    add(name, tail.data(), tail.size());
    return ok_;
}

bool TarWriter::add_file(const std::string& name, const std::filesystem::path& file) {
    if (!rt::valid_file_path(file)) return false;
    if (!out_ || !ok_) return false;
    std::error_code ec;
    const auto source = detail::storage_path(file);
    if (!std::filesystem::is_regular_file(source, ec)) return false;
    std::ifstream in(source, std::ios::binary | std::ios::ate);
    const auto length = in.tellg();
    if (length < 0) return false;
    const auto size = static_cast<uint64_t>(length);
    // An optional log that cannot fit in ustar must not invalidate the capture.
    if (size > kMaxTarMemberSize || !in.seekg(0)) return false;
#if defined(_WIN32)
    const auto member_start = _ftelli64(out_);
#else
    const auto member_start = ftello(out_);
#endif
    std::vector<Member> paths;
    if (member_start < 0 || !member_paths(name, paths) || !header(name, size)) return ok_ = false;
    char block[65536];
    for (uint64_t remaining = size; remaining;) {
        const size_t bytes = static_cast<size_t>(std::min<uint64_t>(remaining, sizeof block));
        if (!in.read(block, static_cast<std::streamsize>(bytes))) {
            // The optional source changed or became unreadable after its
            // header was written. Discard the whole member, including any
            // blocks already copied. An output error still fails the archive.
            ok_ = std::fflush(out_) == 0;
#if defined(_WIN32)
            ok_ = ok_ && _chsize_s(_fileno(out_), member_start) == 0 &&
                  _fseeki64(out_, member_start, SEEK_SET) == 0;
#else
            ok_ = ok_ && ftruncate(fileno(out_), member_start) == 0 &&
                  fseeko(out_, member_start, SEEK_SET) == 0;
#endif
            return false;
        }
        if (std::fwrite(block, 1, bytes, out_) != bytes) return ok_ = false;
        remaining -= bytes;
    }
    ok_ = pad(size);
    if (ok_) remember_paths(paths);
    return ok_;
}

bool TarWriter::close() {
    if (!out_) return ok_;
    static const char zeros[1024] = {};
    ok_ = ok_ && std::fwrite(zeros, 1, sizeof zeros, out_) == sizeof zeros;
    ok_ = ok_ && rt::sync_file(out_);
    ok_ = std::fclose(out_) == 0 && ok_;
    out_ = nullptr;
    ok_ = ok_ && publish_tar(temporary_, file_);
    remove_staging_file(temporary_);
#if !defined(_WIN32)
    if (ok_) sync_capture_parent(file_);
#endif
    return ok_;
}

namespace {
std::vector<uint8_t> png_or_empty(std::span<const uint8_t> rgba, uint32_t width, uint32_t height) {
    try {
        return png_rgb(rgba, width, height);
    } catch (const std::bad_alloc&) {
        return {};
    }
}
}  // namespace

CaptureFrames::Kept CaptureFrames::add(std::vector<uint8_t>&& rgba, uint32_t width, uint32_t height) {
    // (What png_rgb refuses is refused here, so a picture kept raw is never one left out later.)
    if (width == 0 || height == 0 || width > 16384 || height > 16384 || size_t{width} * height * 4 != rgba.size()) return Kept::none;
    try {
        Frame frame;
        frame.width = width, frame.height = height;
        Kept kept = Kept::raw;
        if (rgba.capacity() > raw_limit_ - raw_bytes_) {
            frame.png = png_or_empty(rgba, width, height);
            if (frame.png.empty()) return Kept::none;
            kept = over_limit_ ? Kept::encoded : Kept::first_encoded;
            over_limit_ = true;
        } else {
            frame.rgba = std::move(rgba);
        }
        const size_t raw = frame.rgba.capacity();
        frames_.push_back(std::move(frame));
        raw_bytes_ += raw;
        return kept;
    } catch (const std::bad_alloc&) {
        return Kept::none;
    }
}

size_t CaptureFrames::write_pngs(TarWriter& tar, const std::string& folder) {
    size_t kept = 0;
    for (size_t i = 0; i < frames_.size() && tar.ok(); ++i) {
        Frame frame = std::move(frames_[i]);
        if (!frame.rgba.empty()) {
            frame.png = png_or_empty(frame.rgba, frame.width, frame.height);
            std::vector<uint8_t>().swap(frame.rgba);
        }
        if (frame.png.empty()) continue;
        tar.add(folder + "/frame_" + std::to_string(i + 1) + ".png", frame.png.data(), frame.png.size());
        if (tar.ok()) ++kept;
    }
    clear();
    return kept;
}

void CaptureFrames::clear() {
    frames_.clear();
    raw_bytes_ = 0;
    over_limit_ = false;
}

}  // namespace qilin::host
