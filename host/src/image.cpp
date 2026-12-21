// PNG files of RGBA8 pictures (image.hpp).
#include "qilin/host/image.hpp"
#include "qilin/host/capture.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "storage_path.hpp"

#include <SDL3/SDL.h>

#include <cstdint>
#include <cstring>
#include <new>
#include <memory>
#include <optional>
#include <limits>
#include <string>

namespace qilin::host {

namespace {

constexpr uint32_t kLargest = 16384;

// Keep the native filename when opening the stream, including Windows names
// that cannot be represented in UTF-8.
Sint64 SDLCALL seek_png(void* context, Sint64 offset, SDL_IOWhence whence) {
    auto* file = static_cast<std::FILE*>(context);
    const int origin = whence == SDL_IO_SEEK_SET ? SEEK_SET : whence == SDL_IO_SEEK_CUR ? SEEK_CUR : SEEK_END;
    if (!rt::seek_file(file, offset, origin)) {
        SDL_SetError("Could not seek in PNG file");
        return -1;
    }
    return rt::tell_file(file);
}

size_t SDLCALL read_png(void* context, void* data, size_t size, SDL_IOStatus* status) {
    auto* file = static_cast<std::FILE*>(context);
    const size_t read = std::fread(data, 1, size, file);
    if (read != size) {
        if (std::ferror(file)) {
            *status = SDL_IO_STATUS_ERROR;
            SDL_SetError("Could not read PNG data");
        } else {
            *status = SDL_IO_STATUS_EOF;
        }
    }
    return read;
}

size_t SDLCALL write_staged_png(void* context, const void* data, size_t size, SDL_IOStatus* status) {
    const auto written = std::fwrite(data, 1, size, static_cast<std::FILE*>(context));
    if (written != size) {
        *status = SDL_IO_STATUS_ERROR;
        SDL_SetError("Could not write complete PNG data");
    }
    return written;
}

bool save_png_impl(const std::filesystem::path& file, uint32_t width, uint32_t height, const uint8_t* rgba, std::string& error, bool create) {
    if (!rt::valid_file_path(file)) return error = "Invalid PNG destination path", false;
    if (width == 0 || height == 0 || width > kLargest || height > kLargest) return error = "an empty or too large picture", false;
    if (!rgba) return error = "missing picture pixels", false;
    const std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> s(SDL_CreateSurfaceFrom(static_cast<int>(width), static_cast<int>(height), SDL_PIXELFORMAT_RGBA32,
                                           const_cast<uint8_t*>(rgba), static_cast<int>(width * 4)), SDL_DestroySurface);
    if (!s) return error = SDL_GetError(), false;
    error.clear();
    const auto encode = [&](std::FILE* staged) {
        SDL_IOStreamInterface writer;
        SDL_INIT_INTERFACE(&writer);
        writer.write = write_staged_png;
        auto* stream = SDL_OpenIO(&writer, staged);
        const bool encoded = stream && SDL_SavePNG_IO(s.get(), stream, true) && std::ferror(staged) == 0;
        if (!encoded) error = SDL_GetError();
        return encoded;
    };
    const bool ok = create ? write_new_capture(file, encode) : replace_capture(file, encode);
    if (!ok && error.empty()) error = "Could not publish PNG: " + utf8_path(file);
    return ok;
}

}  // namespace

bool save_png(const std::filesystem::path& file, uint32_t width, uint32_t height, const uint8_t* rgba, std::string& error) {
    return save_png_impl(file, width, height, rgba, error, false);
}

NewPng save_new_png(const std::filesystem::path& file, uint32_t width, uint32_t height, const uint8_t* rgba, std::string& error) {
    if (!rt::valid_file_path(file)) return error = "Invalid PNG destination path", NewPng::failed;
    const auto path = detail::storage_path(file);
    const auto existing = [&]() -> std::optional<NewPng> {
        std::error_code ec;
        const auto status = std::filesystem::symlink_status(path, ec);
        if (status.type() == std::filesystem::file_type::not_found) return std::nullopt;
        if (std::filesystem::is_regular_file(status) ||
            (std::filesystem::is_symlink(status) && std::filesystem::is_regular_file(path, ec))) {
            error.clear();
            return NewPng::kept;
        }
        error = "PNG destination is not a regular file: " + utf8_path(file);
        return NewPng::failed;
    };
    if (const auto result = existing()) return *result;
    if (save_png_impl(path, width, height, rgba, error, true)) return NewPng::written;
    if (const auto result = existing()) return *result;
    return NewPng::failed;
}

bool load_png(const std::filesystem::path& file, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba, std::string& error) {
    if (!rt::valid_file_path(file)) return error = "Invalid PNG source path", false;
    const auto path = detail::storage_path(file);
    std::error_code file_error;
    if (!std::filesystem::is_regular_file(path, file_error))
        return error = "Cannot read PNG file: " + utf8_path(file), false;
    const auto close_file = [](std::FILE* stream) { std::fclose(stream); };
    const std::unique_ptr<std::FILE, decltype(close_file)> input(rt::open_file(path, "rb"), close_file);
    if (!input) return error = "Cannot open PNG file: " + utf8_path(file), false;
    SDL_IOStreamInterface reader;
    SDL_INIT_INTERFACE(&reader);
    reader.seek = seek_png;
    reader.read = read_png;
    const std::unique_ptr<SDL_IOStream, decltype(&SDL_CloseIO)> stream(SDL_OpenIO(&reader, input.get()), SDL_CloseIO);
    if (!stream) return error = SDL_GetError(), false;
    const auto size = SDL_GetIOSize(stream.get());
    if (size < 24) return error = "invalid PNG file", false;
    uint8_t header[24];
    constexpr uint8_t signature[] = {137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    if (SDL_ReadIO(stream.get(), header, sizeof header) != sizeof header || std::memcmp(header, signature, sizeof signature))
        return error = "invalid PNG header", false;
    const auto be32 = [&](size_t i) {
        return uint32_t{header[i]} << 24 | uint32_t{header[i + 1]} << 16 | uint32_t{header[i + 2]} << 8 | header[i + 3];
    };
    const auto w = be32(16), h = be32(20);
    if (!w || !h || w > kLargest || h > kLargest) {
        error = "an empty or too large picture (" + std::to_string(w) + "x" + std::to_string(h) +
                "; at most " + std::to_string(kLargest) + " pixels each way)";
        return false;
    }
    if (w > static_cast<uint32_t>(std::numeric_limits<int>::max() / 4) ||
        h > static_cast<uint32_t>(std::numeric_limits<int>::max()) || uint64_t{w} * h * 4 > rgba.max_size())
        return error = "PNG dimensions exceed the pixel buffer limits", false;
    if (SDL_SeekIO(stream.get(), 0, SDL_IO_SEEK_SET) != 0) return error = SDL_GetError(), false;
    using Surface = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>;
    Surface loaded(SDL_LoadPNG_IO(stream.get(), false), SDL_DestroySurface);
    if (!loaded) return error = SDL_GetError(), false;
    if (loaded->w != static_cast<int>(w) || loaded->h != static_cast<int>(h))
        return error = "PNG dimensions differ from header", false;
    // SDL_ConvertSurface makes a copy even if the format already matches.
    if (loaded->format != SDL_PIXELFORMAT_RGBA32 || SDL_SurfaceHasColorKey(loaded.get())) {
        Surface converted(SDL_ConvertSurface(loaded.get(), SDL_PIXELFORMAT_RGBA32), SDL_DestroySurface);
        if (!converted) return error = SDL_GetError(), false;
        loaded = std::move(converted);
    }
    if (!SDL_LockSurface(loaded.get())) return error = SDL_GetError(), false;
    const std::unique_ptr<SDL_Surface, decltype(&SDL_UnlockSurface)> locked(loaded.get(), SDL_UnlockSurface);
    const size_t row_bytes = size_t{w} * sizeof(uint32_t);
    if (!loaded->pixels || loaded->pitch < static_cast<int>(row_bytes))
        return error = "PNG decoder returned an invalid pixel buffer", false;
    try {
        rgba.resize(row_bytes * h);
    } catch (const std::bad_alloc&) {
        return error = "Cannot allocate PNG pixels", false;
    }
    const auto* row = static_cast<const uint8_t*>(loaded->pixels);
    for (uint32_t y = 0; y < h; ++y)
        std::memcpy(rgba.data() + size_t{y} * row_bytes, row + size_t{y} * static_cast<size_t>(loaded->pitch), row_bytes);
    width = w;
    height = h;
    error.clear();
    return true;
}


}  // namespace qilin::host
