// The data folder when its name has characters outside the system's code
// page, as %LOCALAPPDATA% has for a Japanese or accented Windows user name:
// MKDD_SAVE_DIR set to such a folder is the one used, created, and a file in
// it is written and read back. This test has no UTF-8 manifest (as on Windows
// before 10 version 1903, which ignores it): a narrow getenv would give the
// name in the ANSI code page, with '?' for what it lacks.
#include "qilin/host/paths.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>

#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"

// With "launcher": the folder named by QILIN_SAVE_DIR alone, as the player kit's launcher passes
// it; without, MKDD_SAVE_DIR's, which wins over QILIN_SAVE_DIR when both are set.
int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    using qilin::host::file_url;
#if defined(_WIN32)
    if (file_url(L"C:\\Saves #1%") != "file:///C:/Saves%20%231%25" ||
        file_url(L"\\\\server\\Game Saves\\MKDD") != "file://server/Game%20Saves/MKDD" ||
        file_url(L"\\\\?\\UNC\\server\\Game Saves\\MKDD") != "file://server/Game%20Saves/MKDD" ||
        file_url(L"\\\\?\\C:\\Game Saves\\MKDD") != "file:///C:/Game%20Saves/MKDD") {
        std::puts("FAIL file URLs for drive paths and network shares");
        return 1;
    }
#else
    if (file_url(u8"/tmp/50% déjà #1") != "file:///tmp/50%25%20d%C3%A9j%C3%A0%20%231") {
        std::puts("FAIL file URLs encode UTF-8 names and special characters");
        return 1;
    }
#endif
    if (argc > 1 && std::string(argv[1]) == "--frame-dump") {
        const auto original = fs::current_path();
        const auto root = fs::canonical(fs::temp_directory_path()) / ("qilin-frame-dir-" + std::to_string(std::random_device{}()));
        const auto initial = root / "initial";
        const auto later = root / "later";
        fs::create_directories(initial);
        fs::create_directories(later);
        fs::current_path(initial);
        std::error_code ec, bad_ec;
        const auto first = qilin::rt::open_frame_dump("frames", ec);
        const auto second = qilin::rt::open_frame_dump("frames", ec);
        auto invalid = fs::path("invalid").native();
        invalid.push_back(fs::path::value_type{});
        invalid += fs::path("suffix").native();
        const auto rejected = qilin::rt::open_frame_dump(fs::path(invalid), bad_ec);
        fs::current_path(later);
        const bool anchored = first == initial / "frames" && second == first / "run-2" && !ec &&
                              fs::is_regular_file(first / "frames.csv") && fs::is_regular_file(second / "frames.csv");
        const bool checked = rejected.empty() && bad_ec == std::errc::invalid_argument &&
                             !fs::exists(initial / "invalid");
        fs::current_path(original);
        fs::remove_all(root);
        std::printf("%s frame dump paths stay anchored to their reservation\n", anchored ? "ok" : "FAIL");
        std::printf("%s invalid dump paths create no directory\n", checked ? "ok" : "FAIL");
        return anchored && checked ? 0 : 1;
    }
    if (argc > 1 && std::string(argv[1]) == "--relative") {
        const auto original = fs::current_path();
        const auto root = fs::canonical(fs::temp_directory_path()) / ("qilin-relative-save-" + std::to_string(std::random_device{}()));
        const auto initial = root / "initial";
        const auto later = root / "later";
        fs::create_directories(initial);
        fs::create_directories(later);
#if defined(_WIN32)
        if (_wputenv_s(L"MKDD_SAVE_DIR", L"relative-saves") != 0) return 2;
#else
        if (setenv("MKDD_SAVE_DIR", "relative-saves", 1) != 0) return 2;
#endif
        fs::current_path(initial);
        const auto first = qilin::host::user_folder();
        fs::current_path(later);
        const auto second = qilin::host::user_folder();
        const bool ok = first == initial / "relative-saves" && second == first &&
                        fs::is_directory(second) && !fs::exists(later / "relative-saves");
        fs::current_path(original);
        fs::remove_all(root);
        std::printf("%s relative save overrides stay anchored after a working-directory change\n", ok ? "ok" : "FAIL");
        return ok ? 0 : 1;
    }
#if defined(_WIN32)
    if (argc > 1 && std::string(argv[1]) == "--long-files") {
        const auto base = fs::temp_directory_path() / ("qilin-long-files-" + std::to_string(std::random_device{}()));
        const auto folder = base / std::string(130, 'a') / std::string(130, 'b');
        const auto native_base = fs::path(L"\\\\?\\" + base.native());
        fs::create_directory(base);
        std::error_code ec;
        const auto first = qilin::rt::open_frame_dump(folder, ec);
        const bool created = first == folder && !ec && !first.empty();
        const auto second = qilin::rt::open_frame_dump(folder, ec);
        std::string bytes;
        const auto index_path = second / "frames.csv";
        std::ofstream index(qilin::rt::storage_path(index_path), std::ios::app | std::ios::binary);
        index << "frame00001.ppm,60\n";
        index.close();
        const bool indexed = created && second == folder / "run-2" && !ec && index &&
                             qilin::rt::read_file(index_path, bytes) && bytes == "file,vi_retrace\nframe00001.ppm,60\n";
        const auto fresh = folder / "new.txt";
        const bool exclusive = qilin::rt::write_new_file_atomically(fresh, "first", &ec) &&
                               !qilin::rt::write_new_file_atomically(fresh, "second", &ec) && ec == std::errc::file_exists &&
                               qilin::rt::read_file(fresh, bytes) && bytes == "first";
        const auto linkless = folder / "linkless.txt";
        qilin::rt::g_no_links_for_test = true;  // (as on exFAT: Linux, Android, macOS)
        const bool new_there = qilin::rt::write_new_file_atomically(linkless, "first", &ec) &&
                               !qilin::rt::write_new_file_atomically(linkless, "second", &ec) && ec == std::errc::file_exists &&
                               qilin::rt::read_file(linkless, bytes) && bytes == "first";
        qilin::rt::g_no_links_for_test = false;
        const auto file = folder / u8"検査.txt";
        const bool wrote = created && qilin::rt::write_file_atomically(file, "original", &ec) &&
                           qilin::rt::write_file_atomically(file, "updated", &ec) &&
                           qilin::rt::read_file(file, bytes) && bytes == "updated";
        const auto moved = folder / "renamed.txt";
        qilin::rt::rename_file(file, moved, ec);
        const bool renamed = !ec && qilin::rt::read_file(moved, bytes) && bytes == "updated" &&
                             !qilin::rt::read_file(file, bytes);
        fs::remove_all(native_base);
        std::printf("%s long frame dump directories and their index\n", indexed ? "ok" : "FAIL");
        std::printf("%s long files are replaced atomically and read\n", wrote ? "ok" : "FAIL");
        std::printf("%s long files can be directly renamed\n", renamed ? "ok" : "FAIL");
        std::printf("%s long files are created without overwriting an occupied name\n", exclusive ? "ok" : "FAIL");
        std::printf("%s new files are made on a drive without links\n", new_there ? "ok" : "FAIL");
        return indexed && wrote && renamed && exclusive && new_there ? 0 : 1;
    }
    // --profile: an environment without LOCALAPPDATA (a program that starts the game with one of its
    // own): the profile's AppData\Local, from USERPROFILE, rather than stopping at once.
    if (argc > 1 && std::string(argv[1]) == "--profile") {
        fs::path profile = fs::temp_directory_path() / u8"qilin-profile-プロファイル-";
        profile += std::to_string(std::random_device{}());
        if (_wputenv_s(L"MKDD_SAVE_DIR", L"") != 0 || _wputenv_s(L"QILIN_SAVE_DIR", L"") != 0 ||
            _wputenv_s(L"LOCALAPPDATA", L"") != 0 || _wputenv_s(L"USERPROFILE", profile.c_str()) != 0)
            return 2;
        const fs::path got = qilin::host::user_folder();
        const bool ok = got == profile / "AppData" / "Local" / "qilin" / "mkdd" && fs::is_directory(got);
        std::printf("%s the data folder is USERPROFILE's AppData\\Local without LOCALAPPDATA\n", ok ? "ok" : "FAIL");
        std::error_code ec;
        fs::remove_all(profile, ec);
        return ok ? 0 : 1;
    }
#endif
    const bool launcher = argc > 1 && std::string(argv[1]) == "launcher";
    fs::path want = fs::temp_directory_path() / u8"qilin-paths-データ-Ærøskøbing-";
    want += std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(std::random_device{}());
    fs::path other = want;
    other += "-not-this-one";
#if defined(_WIN32)
    if (_wputenv_s(L"MKDD_SAVE_DIR", launcher ? L"" : want.c_str()) != 0) return 2;
    if (_wputenv_s(L"QILIN_SAVE_DIR", launcher ? want.c_str() : other.c_str()) != 0) return 2;
#else
    if ((launcher ? unsetenv("MKDD_SAVE_DIR") : setenv("MKDD_SAVE_DIR", want.c_str(), 1)) != 0) return 2;
    if (setenv("QILIN_SAVE_DIR", launcher ? want.c_str() : other.c_str(), 1) != 0) return 2;
#endif
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
        if (!ok) ++failures;
    };
    const fs::path got = qilin::host::user_folder();
    check(got == want, launcher ? "the data folder is the one QILIN_SAVE_DIR names, MKDD_SAVE_DIR unset"
                                : "the data folder is the one MKDD_SAVE_DIR names, over QILIN_SAVE_DIR");
    std::error_code ec;
    check(!fs::exists(other, ec), "the other folder isn't made");
    check(fs::is_directory(want, ec), "and it is created");
    const fs::path file = got / u8"セーブ.gci";
    if (FILE* f = qilin::rt::open_file(file, "wb")) {
#if !defined(_WIN32)
        check((fcntl(fileno(f), F_GETFD) & FD_CLOEXEC) != 0, "a file opened isn't kept across an exec (a reset)");
#endif
        std::fputs("saved", f);
        check(std::fclose(f) == 0, "a file in it is written");
    } else {
        check(false, "a file in it is written");
    }
    std::ifstream in(want / u8"セーブ.gci", std::ios::binary);
    check(std::string(std::istreambuf_iterator<char>(in), {}) == "saved", "and read back");
    in.close();
    std::string contents;
    const bool rejected = !qilin::rt::write_stream_atomically(file, [](std::FILE* out) {
        std::fputs("partial write", out);
        return false;
    }, &ec);
    check(rejected && ec == std::errc::io_error && qilin::rt::read_file(file, contents) && contents == "saved",
          "a failed streaming write preserves the previous file");
    bool caught = false;
    try {
        qilin::rt::write_stream_atomically(file, [](std::FILE* out) -> bool {
            std::fputs("incomplete write", out);
            throw std::runtime_error("fixture writer failed");
        });
    } catch (const std::runtime_error&) {
        caught = true;
    }
    check(caught && std::distance(fs::directory_iterator(want), fs::directory_iterator{}) == 1 &&
              qilin::rt::read_file(file, contents) && contents == "saved",
          "a throwing streaming writer leaves no temporary and preserves the previous file");
#if defined(_WIN32)
    check(qilin::utf8_path(fs::path(L"odd\xD83D.sav")) == "odd\xEF\xBF\xBD.sav", "half a UTF-16 pair in a name (Windows allows it) is shown, not an exception");
    check(qilin::utf8_path(fs::path(L"\xD83D\xDE00 \x4FDD")) == "\xF0\x9F\x98\x80 \xE4\xBF\x9D", "and every other name as it is");
#endif
    std::printf("data folder: %s\n", qilin::utf8_path(got).c_str());
    fs::remove_all(want, ec);
    return failures ? 1 : 0;
}
