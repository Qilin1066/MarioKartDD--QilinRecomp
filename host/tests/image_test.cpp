#include <array>
#include <cstdio>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

#include "qilin/host/image.hpp"

int main() {
    namespace fs = std::filesystem;
    using namespace qilin::host;
    auto root = fs::temp_directory_path() / ("qilin-image-test-" + std::to_string(std::random_device{}()));
    fs::create_directory(root);
    const std::array<uint8_t, 8> original{1, 2, 3, 4, 5, 6, 7, 8}, replacement{8, 7, 6, 5, 4, 3, 2, 1};
    const auto png = root / "sample.png";
    std::string error;
    unsigned failures = 0;
    const auto check = [&](bool ok, const char* message) {
        std::printf("%s %s\n", ok ? "ok" : "FAIL", message);
        if (!ok) {
            std::fprintf(stderr, "%s\n", error.c_str());
            ++failures;
        }
    };
    const auto matches = [&](const fs::path& file, const auto& expected) {
        uint32_t w = 0, h = 0;
        std::vector<uint8_t> pixels;
        return load_png(file, w, h, pixels, error) && w == 2 && h == 1 &&
               pixels == std::vector<uint8_t>(expected.begin(), expected.end());
    };

    check(save_png(png, 2, 1, original.data(), error) && matches(png, original), "RGBA PNG round trip");
    auto malformed = png.native();
    malformed.push_back(fs::path::value_type{});
    malformed += fs::path(".bad").native();
    uint32_t w = 6, h = 7;
    std::vector<uint8_t> pixels{8};
    const bool rejected = !load_png(malformed, w, h, pixels, error) && w == 6 && h == 7 && pixels == std::vector<uint8_t>{8};
    check(rejected, "an embedded NUL cannot make PNG loading use another file");
    check(save_new_png(malformed, 2, 1, replacement.data(), error) == NewPng::failed,
          "an embedded NUL cannot make dump publication report an unrelated file");
    check(matches(png, original), "the original PNG is unchanged");

#ifdef _WIN32
    auto unpaired = root / fs::path(std::wstring(1, wchar_t{0xD800}) + L".png");
    check(save_png(unpaired, 2, 1, original.data(), error) && matches(unpaired, original),
          "native UTF-16 filenames are used directly for both writing and reading");

    const fs::path native_root(L"\\\\?\\" + root.native());
    const auto deep_relative = fs::path(std::string(140, 'a')) / std::string(140, 'b');
    fs::create_directories(native_root / deep_relative);
    const auto deep = root / deep_relative / "texture.png";
    check(save_new_png(deep, 2, 1, original.data(), error) == NewPng::written && matches(deep, original),
          "a long texture path can be created and read");
    check(save_new_png(deep, 2, 1, replacement.data(), error) == NewPng::kept && matches(deep, original),
          "a long existing texture path is kept");
    fs::remove_all(native_root);
#else
    fs::remove_all(root);
#endif
    return failures != 0;
}
