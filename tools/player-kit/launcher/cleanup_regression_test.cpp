#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include "crash_report.hpp"
#include "kit.hpp"
#include "platform.hpp"
#include "process.hpp"
#include "tidy.hpp"
#include "update.hpp"

using namespace qilin::launcher;
namespace fs = std::filesystem;
int main(int argc, char** argv) {
#if defined(_WIN32)
    if (argc == 2 && std::string_view(argv[1]) == "--write-both") {
        std::cout << "stdout" << std::endl;
        std::cerr << "stderr" << std::endl;
        return 0;
    }
#endif
    if (argc != 2 && argc != 3) return 2;
    const auto root = fs::absolute(argv[1]).lexically_normal();
    if (root.parent_path() != fs::current_path() || !root.filename().string().starts_with("cleanup")) return 2;
    if (argc == 3) {
        if (std::string_view(argv[2]) != "--existing-junction") return 2;
        Kit kit; kit.top = root / "download"; kit.kit = kit.top / "kit"; kit.work = kit.top / "work";
        kit.user = root / "data"; kit.old_files = {"legacy/keep.txt"};
        const auto sentinel = root / "outside" / "keep.txt";
        if (!fs::is_regular_file(sentinel)) return 2;
        (void)tidy_folder(kit);
        return fs::is_regular_file(sentinel) ? 0 : 1;
    }
    std::error_code ec;
    fs::remove_all(root, ec);
    struct Cleanup { fs::path path; ~Cleanup() { std::error_code e; fs::remove_all(path, e); } } cleanup{root};
    Kit kit;
    kit.top = root / "download"; kit.kit = kit.top / "kit"; kit.work = kit.top / "work";
    kit.user = kit.top / "data"; kit.game = "test"; kit.exe = "Test.exe";
    fs::create_directories(kit.work); fs::create_directories(kit.kit);
    int failures = 0;
    const auto check = [&](bool ok, const char* message) { if (!ok) { ++failures; std::cerr << message << '\n'; } };
    const auto write = [](const fs::path& p, const char* value) { std::ofstream(p, std::ios::binary) << value; };
    const auto sample = kit.top / "sample.txt";
    write(sample, "first\r\nsecond\r\nthird\r\n");
    try {
        check(tail(sample, 0).empty(), "zero-line tail should be empty");
        check(tail(sample, -1).empty(), "negative-line tail should be empty");
    } catch (const std::out_of_range&) {
        check(false, "a nonpositive line count threw an exception");
    }
    check(tail(sample, 2) == "second\nthird", "tail changed the requested lines");
    check(!read_file(sample, 3), "small metadata size limits are enforced");
    check(write_file(sample, std::string(512 * 1024, 'x') + "\n  detail\n  error \n").has_value(), "large log fixture");
    check(tail(sample, 2) == "  detail\n  error ", "log tail keeps meaningful whitespace and reads from the end");
    check(!read_file(kit.top), "a directory is not a readable text file");
    check(!sha256_file(kit.top), "a directory is not a hashable file");
#if defined(_WIN32)
    const auto output = kit.top / "combined.txt";
    Command child;
    child.exe = fs::path(argv[0]);
    child.out = output;
    child.err = output;
    child.build_tool = false;
    child.args = {"--write-both"};
    const auto ran = run(child);
    check(ran && *ran == 0, "child writing both streams failed");
    const auto combined = read_file(output);
    check(combined && *combined == "stdout\r\nstderr\r\n", "concurrent stream offsets overwrote output");
    child.args = {std::string("abc\0def", 7)};
    check(!run(child), "an embedded NUL truncated a child argument");
    check(read_file(output) == combined, "invalid child command truncated an existing log");
#endif
    const auto record = kit.top / "concurrent.txt";
    const auto legacy_temp = kit.top / "concurrent.txt.tmp";
    write(legacy_temp, "separate file");
    const std::string first(32768, 'a'), second(32768, 'b');
    std::atomic<unsigned> bad_writes{0};
    std::array<std::thread, 4> writers;
    for (std::size_t i = 0; i < writers.size(); ++i) {
        writers[i] = std::thread([&, i] {
            for (int attempt = 0; attempt < 4; ++attempt) {
                if (!write_file(record, i % 2 ? first : second)) ++bad_writes;
            }
        });
    }
    for (auto& writer : writers) writer.join();
    const auto published = read_file(record);
    check(bad_writes == 0 && published && (*published == first || *published == second),
          "concurrent writes should publish one complete record");
    check(read_file(legacy_temp).value_or("") == "separate file", "write clobbered an existing sibling file");

    // Package manifests are literal paths, with an optional BOM and CRLF.
    const auto manifest = kit.kit / "files.txt";
    const auto current = kit.kit / " shipped.txt";
    const auto obsolete = kit.kit / "obsolete.txt";
    write(kit.kit / "game.txt", "");
    const auto recompiler = from_utf8("qilin" + std::string(executable_suffix()));
    write(kit.kit / recompiler, "");
    const std::string entries = "\xEF\xBB\xBF" "kit/game.txt\r\nkit/files.txt\r\nkit/" +
                                show(recompiler) + "\r\nkit/ shipped.txt\r\n";
    write(current, "keep");
    write(obsolete, "remove");
    check(write_file(manifest, entries + "../outside.txt\n").has_value(), "invalid manifest fixture");
    (void)tidy_folder(kit);
    check(fs::exists(obsolete), "malformed manifest allowed partial cleanup");
    check(write_file(manifest, entries + std::string(16 * 1024 * 1024, '\n')).has_value(), "oversized manifest fixture");
    (void)tidy_folder(kit);
    check(fs::exists(obsolete), "oversized manifest allowed cleanup");
    check(write_file(manifest, entries).has_value(), "manifest fixture");
    (void)tidy_folder(kit);
    check(fs::exists(current) && !fs::exists(obsolete), "cleanup changed a literal manifest path or ignored its BOM");
    fs::remove(manifest);

    // A blocked destination must not destroy the only remembered disc path.
    write(kit.user, "not a directory");
    write(kit.work / "disc.txt", "D:/disc.iso\ntrailing text\n");
    write(kit.top / "old.txt", "D:/disc.iso\n"); kit.old_input_files = {"old.txt"};
    const auto blocked = tidy_folder(kit);
#if defined(_WIN32)
    check(fs::exists(kit.work / "disc.txt"), "lost built-in remembered path after failed migration");
#endif
    check(fs::exists(kit.top / "old.txt"), "lost configured remembered path after failed migration");
    check(!blocked.problems.empty(), "failed migration was not reported");
    fs::remove(kit.user); fs::create_directories(kit.user);
    (void)tidy_folder(kit);
    const auto remembered = read_file(kit.disc_file());
    check(remembered && *remembered == "D:/disc.iso", "remembered path includes trailing lines");
    // An empty destination contains no remembered path; recover the old one.
    write(kit.disc_file(), ""); write(kit.top / "old.txt", "D:/recovered.iso");
    (void)tidy_folder(kit);
    const auto recovered = read_file(kit.disc_file());
    check(recovered && *recovered == "D:/recovered.iso", "empty destination discarded the legacy record");
    Kit first_run = kit;
    first_run.user = root / "new profile" / "game data";
    write(kit.top / "old.txt", "D:/first-run.iso\n");
    const auto first_migration = tidy_folder(first_run);
    check(first_migration.problems.empty() && read_file(first_run.disc_file()) == "D:/first-run.iso" && !fs::exists(kit.top / "old.txt"),
          "first-run migration did not create the profile and save the old choice");
    check(write_file(kit.disc_file(), "\xEF\xBB\xBF\r\n").has_value(), "BOM-only fixture");
    write(kit.top / "old.txt", "D:/from-bom.iso");
    (void)tidy_folder(kit);
    check(read_file(kit.disc_file()).value_or("") == "D:/from-bom.iso", "BOM-only destination discarded the legacy record");
    check(write_file(kit.disc_file(), std::string("broken\0record", 13)).has_value(), "malformed destination fixture");
    write(kit.top / "old.txt", "  name with spaces.iso  \nignored legacy line\n");
    (void)tidy_folder(kit);
    check(read_file(kit.disc_file()) == "  name with spaces.iso  ", "migration lost whitespace or did not replace a malformed destination");
    fs::remove(kit.disc_file());
    check(write_file(kit.top / "old.txt", std::string("invalid\0disc.iso", 16)).has_value(), "malformed legacy record fixture");
    const auto invalid_migration = tidy_folder(kit);
    check(fs::exists(kit.top / "old.txt") && !fs::exists(kit.disc_file()) && !invalid_migration.problems.empty(),
          "migration published an invalid remembered path or discarded its source");
    fs::remove(kit.top / "old.txt");
    write(kit.disc_file(), "D:/disc.iso");

    kit.old_input_files.clear();
    kit.old_files = {fs::relative(kit.disc_file(), kit.top).generic_string()};
    (void)tidy_folder(kit);
    check(fs::exists(kit.disc_file()), "legacy cleanup removed the current disc record");
    kit.old_files.clear();

    const auto shipped = kit.top / "shipped.txt";
    write(shipped, "current release");
    write(kit.kit / "game.txt", "");
    const auto tool = from_utf8("qilin" + std::string(executable_suffix()));
    write(kit.kit / tool, "");
    check(write_file(kit.kit / "files.txt", "kit/game.txt\nkit/files.txt\nkit/" + show(tool) + "\nshipped.txt\n").has_value(),
          "current release manifest fixture");
    kit.old_files = {"shipped.txt"};
    (void)tidy_folder(kit);
    check(fs::exists(shipped), "a legacy rule removed a file listed in the current release");
    kit.old_files.clear();
    fs::remove(kit.kit / "files.txt");
    kit.old_input_files = {"old.txt"};

#if defined(_WIN32)
    const auto deep_root = kit.top / "long legacy fixture";
    auto deep = deep_root;
    while (deep.native().size() < 280) deep /= "subdirectory of a download";
    fs::create_directories(long_path(deep));
    const auto old_deep = deep / "obsolete.txt";
    write(long_path(old_deep), "old");
    kit.old_files = {show(old_deep.lexically_relative(kit.top))};
    (void)tidy_folder(kit);
    check(!fs::exists(long_path(old_deep)), "cleanup missed an obsolete file on a long Windows path");
    Kit old_build = kit;
    old_build.work = deep / "work";
    const auto objects = old_build.work / "obj";
    fs::create_directories(long_path(objects));
    write(long_path(objects / "old.d"), "obsolete dependency");
    write(long_path(objects / "current.o"), "current object");
    (void)tidy_folder(old_build);
    check(!fs::exists(long_path(objects / "old.d")) && fs::exists(long_path(objects / "current.o")),
          "cleanup missed a long Windows dependency file or removed a current object");
    fs::remove_all(long_path(deep_root));
    kit.old_files.clear();
#endif

    // A destination directory is not a valid remembered path.
    fs::remove(kit.disc_file()); fs::create_directory(kit.disc_file());
    write(kit.top / "old.txt", "D:/other.iso");
    (void)tidy_folder(kit);
    check(fs::exists(kit.top / "old.txt"), "directory mistaken for migrated record");
    fs::remove(kit.disc_file()); write(kit.disc_file(), "D:/disc.iso");
    kit.old_input_files = {fs::relative(kit.disc_file(), kit.top).generic_string()};
    (void)tidy_folder(kit);
    check(fs::exists(kit.disc_file()), "cleanup removed its current remembered path");
    // Configured cleanup never leaves the download, including parent links.
    fs::create_directories(root / "outside"); write(root / "outside" / "keep.txt", "keep");
    kit.old_input_files.clear(); kit.old_files = {"../outside/keep.txt"};
    (void)tidy_folder(kit);
    check(fs::exists(root / "outside" / "keep.txt"), "cleanup escaped download root");
    fs::create_directory_symlink(root / "outside", kit.top / "legacy", ec);
    if (!ec) {
        kit.old_files = {"legacy/keep.txt"};
        (void)tidy_folder(kit);
        check(fs::exists(root / "outside" / "keep.txt"), "cleanup followed a parent directory link");
    } else std::cout << "Directory-link case unavailable: " << ec.message() << '\n';

    {
        kit.crash_captures = "captures";
        const auto captures = kit.user / kit.crash_captures;
        fs::create_directories(captures);
        const auto older = captures / "capture-20261205-032109-9-100-0.tar";
        const auto newer = captures / "capture-20261205-032109-10-102-0.tar";
        const auto contents = root / "capture-contents";
        fs::create_directory(contents);
        write(contents / "trace.txt", "earlier capture");
        check(pack_staged(older, contents).has_value(), "could not pack the earlier fixture capture");
        write(contents / "trace.txt", "latest capture");
        check(pack_staged(newer, contents).has_value(), "could not pack the latest fixture capture");
        const auto now = fs::file_time_type::clock::now();
        fs::last_write_time(older, now - std::chrono::seconds(2));
        fs::last_write_time(newer, now);
        const auto report = save_crash_report(kit, 1);
        check(report.has_value(), "same-second capture report could not be saved");
        if (report) {
            const auto unpacked = root / "unpacked-report";
            fs::create_directory(unpacked);
            check(unpack(*report, unpacked, root / "crash-unpack.log").has_value(), "same-second capture report could not be unpacked");
            check(fs::is_regular_file(unpacked / newer.filename()) && !fs::exists(unpacked / older.filename()),
                  "crash report picked the lexically greater process ID instead of the newest capture");
            const auto decoded = root / "unpacked-capture";
            fs::create_directory(decoded);
            check(unpack(unpacked / newer.filename(), decoded, root / "capture-unpack.log").has_value(),
                  "same-second fixture capture could not be unpacked");
            check(read_file(decoded / "trace.txt") == "latest capture", "crash report changed the selected capture's contents");
        }
    }

    // What updates left behind is removed at the next start: an earlier launcher's
    // kit.old, LICENSES.old, staged launcher and download folder, and this one's
    // download folders without a kept-file. A kept one stays.
    {
        kit.launcher = kit.top / from_utf8("Play Test" + std::string(executable_suffix()));
        write(kit.launcher, "launcher");
        const auto staging = [&](const char* name) {
            const fs::path p = root / (show(kit.top.filename()) + name);
            fs::create_directories(p / "previous-kit");
            write(p / "previous-kit" / "game.txt", "old");
            return p;
        };
        const fs::path stale = staging(".qilin-update-1-0"), legacy = staging(".qilin-update"), kept = staging(".qilin-update-2-0");
        const fs::path notes = staging(".qilin-update-notes"), named_backup = staging(".qilin-update-2-0-backup");
        write(kept / "KEPT.txt", "the only copy");
        const fs::path other = root / "other download.qilin-update-3-0";
        fs::create_directories(other);
        fs::create_directories(kit.top / "kit.old" / "lib");
        fs::create_directories(kit.top / "LICENSES.old");
        const fs::path staged_launcher = kit.top / from_utf8(show(kit.launcher.filename()) + ".qilin-new");
        write(staged_launcher, "new");
        const fs::path retired_launcher = kit.top / from_utf8(show(kit.launcher.filename()) + ".123.old");
        write(retired_launcher, "previous launcher");
        const fs::path unrelated_folder = kit.top / from_utf8("Play Notes" + std::string(executable_suffix()) + ".old");
        fs::create_directory(unrelated_folder);
#if defined(_WIN32)
        const fs::path unrelated_file = kit.top / "Play notes.old";
        write(unrelated_file, "player's notes");
#endif
        clean_after_update(kit);
        const auto gone = [&] {
            return !fs::exists(stale) && !fs::exists(legacy) && !fs::exists(kit.top / "kit.old") && !fs::exists(kit.top / "LICENSES.old") &&
                   !fs::exists(staged_launcher) && !fs::exists(retired_launcher);
        };
        for (int wait = 0; wait < 100 && !gone(); ++wait) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        check(gone(), "an update's leftovers were not removed at start-up");
        check(fs::exists(kept / "previous-kit" / "game.txt") && fs::exists(other) && fs::exists(kit.launcher) && fs::exists(kit.kit),
              "start-up cleanup removed a kept download, another download's folder or the live files");
        check(fs::exists(notes) && fs::exists(named_backup), "start-up cleanup removed a directory with an unrelated suffix");
        check(fs::is_directory(unrelated_folder), "start-up cleanup mistook a directory for a retired launcher");
#if defined(_WIN32)
        check(read_file(unrelated_file) == "player's notes", "start-up cleanup mistook a document for a retired launcher");
#endif
        fs::remove_all(kept, ec);
        fs::remove_all(other, ec);
    }
    {
        kit.version = "1.0.0";
        kit.package = "Fixture-Package";
        write(kit.kit / "VERSION", "2.0.0\n");
        Release release;
        release.asset_name = "fixture.zip";
        release.version = Version{1, 5, 0};
        UpdateProgress progress;
        const std::atomic<bool> stop{true};
        const auto stopped = install_update(kit, release, progress, stop);
        check(!stopped && progress.stopped && stopped.error().find("stopped") != std::string::npos,
              "cancelled update did not report that it acted on the stop request");
        const std::atomic<bool> cancel{false};
        const auto older = install_update(kit, release, progress, cancel);
        check(!older && older.error().find("already installed or has been superseded") != std::string::npos,
              "update ignored the newer version installed after launch");
        check(!progress.stopped, "a later update inherited an earlier cancellation");
        release.version = Version{2, 0, 0};
        const auto same = install_update(kit, release, progress, cancel);
        check(!same && !older && same.error() == older.error(), "update tried to install the current version again");
        Kit incomplete = kit;
        incomplete.launcher = kit.top / "missing launcher";
        release.version = Version{2, 0, 1};
        const auto missing = install_update(incomplete, release, progress, cancel);
        check(!missing && missing.error().find("installation is incomplete") != std::string::npos,
              "update tried to download into an incomplete installation");
    }
    {
        const std::string prior = environment("RECOMPLAUNCHER");
#if defined(_WIN32)
        SetEnvironmentVariableW(L"RECOMPLAUNCHER", nullptr);
        SetEnvironmentVariableW(L"recomplauncher", L"1");
        check(updates_managed(), "frontend updates were not recognized with a differently cased Windows variable");
        SetEnvironmentVariableW(L"recomplauncher", L"0");
        check(!updates_managed(), "frontend updates were enabled by a zero setting");
        SetEnvironmentVariableW(L"recomplauncher", nullptr);
        if (!prior.empty()) SetEnvironmentVariableW(L"RECOMPLAUNCHER", widen(prior).c_str());
#else
        setenv("RECOMPLAUNCHER", "1", 1);
        check(updates_managed(), "frontend updates were not recognized");
        setenv("RECOMPLAUNCHER", "0", 1);
        check(!updates_managed(), "frontend updates were enabled by a zero setting");
        if (prior.empty()) unsetenv("RECOMPLAUNCHER");
        else setenv("RECOMPLAUNCHER", prior.c_str(), 1);
#endif
    }
#if defined(_WIN32)
    {
        Kit deep_update;
        deep_update.top = root / "long update fixture";
        while (deep_update.top.native().size() < 275) deep_update.top /= "a longer folder name";
        deep_update.kit = deep_update.top / "kit";
        deep_update.launcher = deep_update.top / "Play Deep.exe";
        const auto retired = deep_update.top / "Play Deep.exe.1.old";
        fs::create_directories(long_path(deep_update.kit));
        write(long_path(deep_update.launcher), "live launcher");
        write(long_path(retired), "previous launcher");
        clean_after_update(deep_update);
        for (int wait = 0; wait < 40 && fs::exists(long_path(retired)); ++wait)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        check(!fs::exists(long_path(retired)) && fs::exists(long_path(deep_update.launcher)),
              "start-up cleanup missed a retired launcher under a long path");
        fs::remove_all(long_path(root / "long update fixture"), ec);
    }
    // A launcher started by a \\?\ path works with plain paths (RidgeRacer7 #13).
    check(plain_path(L"\\\\?\\C:\\Games\\kit") == fs::path(L"C:\\Games\\kit"), "plain_path kept a drive path's prefix");
    check(plain_path(L"\\\\?\\UNC\\server\\share\\kit") == fs::path(L"\\\\server\\share\\kit"), "plain_path kept a UNC prefix");
    check(plain_path(L"\\\\?\\Volume{1}\\kit") == fs::path(L"\\\\?\\Volume{1}\\kit"), "plain_path changed a volume path");
    check(plain_path(L"C:\\Games") == fs::path(L"C:\\Games"), "plain_path changed a plain path");
#endif
    return failures ? 1 : 0;
}
