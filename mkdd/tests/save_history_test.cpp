#include "save_history.hpp"
#include "qilin/rt/file.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iterator>
#include <cstdio>
#include <memory>
#include <random>
#include <thread>
#include <vector>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif
namespace fs = std::filesystem;
int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    fs::path folder = fs::temp_directory_path() / u8"mkdd-history-セーブ-é-";  // a name outside the code page
    folder += std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(std::random_device{}());
    folder = qilin::rt::storage_path(folder, 120);
    const fs::path save = folder / "card-a" / "GM4E01-save.gci";
    fs::create_directories(save.parent_path());
    int failures = 0;
    const auto check = [&](bool ok, const char* what) { std::printf("%s %s\n", ok ? "ok" : "FAIL", what); if (!ok) ++failures; };
    const auto write = [&](const std::string& text) { std::ofstream out(save, std::ios::binary); out << text; };
    const auto read = [&](const fs::path& path) { std::ifstream in(path, std::ios::binary); return std::string(std::istreambuf_iterator<char>(in), {}); };
    std::string error;
    for (int i = 0; i < 8; ++i) {
        write("version " + std::to_string(i));
        check(mkdd::backup_save(folder, save, error), "backup succeeds");
    }
#if defined(_WIN32)
    {
        // An old copy that can't be removed (held open by another program: an editor, a virus
        // scanner) doesn't refuse the save: the new copy is kept, and the old one goes at a later save.
        const fs::path history = folder / "save-backups" / "card-a" / "GM4E01-save.gci.history";
        std::vector<fs::path> kept;
        for (const auto& e : fs::directory_iterator(history)) kept.push_back(e.path());
        std::sort(kept.begin(), kept.end());
        {
            std::ifstream held(kept.front(), std::ios::binary);  // (shared for reading and writing, not for deleting)
            write("while the oldest is held");
            check(held && mkdd::backup_save(folder, save, error), "a backup is made while the oldest copy can't be removed");
            check(fs::exists(kept.front()), "the held copy stays meanwhile");
        }
        write("after it is let go");
        check(mkdd::backup_save(folder, save, error) && !fs::exists(kept.front()) &&
                  std::distance(fs::directory_iterator(history), fs::directory_iterator()) == 5,
              "and goes at the next save");
    }
#else
    {   // A drive with no hard links and no rename that refuses to replace: the history is kept there as well.
        write("where there are no links");
        qilin::rt::g_no_links_for_test = true;
        const bool kept_there = mkdd::backup_save(folder, save, error);
        qilin::rt::g_no_links_for_test = false;
        const auto now = mkdd::save_backups(folder);
        std::string newest;
        if (!now.empty()) std::getline(std::ifstream(now.front().file) >> std::ws, newest);
        check(kept_there && now.size() == 5 && newest == "where there are no links", "a save's history is kept on a drive without links");
    }
#endif
    {
        // A read-only save is kept (its copy made writable to flush it), not refused, so the game can
        // still delete it and a backup of it can be restored.
        write("read-only save");
        fs::permissions(save, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
        check(mkdd::backup_save(folder, save, error), "a read-only save is kept");
        fs::permissions(save, fs::perms::owner_write, fs::perm_options::add);
    }
    auto backups = mkdd::save_backups(folder);
    check(backups.size() == 5, "history bounded to five per save");
    {
        const auto root = folder / "merged-retention";
        const auto live = root / "card-a" / "shared.gci";
        const auto history = root / "save-backups" / "card-a" / "shared.gci.history";
        fs::create_directories(live.parent_path());
        fs::create_directories(history);
        const std::string stem = "00000000000000000001-000000";
        std::ofstream(history / (stem + ".bak")) << "copy 0";
        for (int i = 1; i <= 12; ++i)
            std::ofstream(history / (stem + "-" + std::to_string(i) + ".bak")) << "copy " << i;
        auto merged = mkdd::save_backups(root);
        check(merged.size() == 13 && read(merged.front().file) == "copy 12",
              "merged backups sort by numerical collision suffix");
        std::ofstream(live) << "copy 12";
        check(mkdd::backup_save(root, live, error), "unchanged save rotates merged history");
        merged = mkdd::save_backups(root);
        check(merged.size() == 5 && read(merged.front().file) == "copy 12" &&
                  read(merged.back().file) == "copy 8" && merged.front().file.filename() == stem + "-12.bak",
              "retention keeps the newest numeric suffixes without duplicating the latest save");
    }
    const auto check_retention = [&](const char* fixture, bool restore) {
        const auto home = folder / fixture;
        const auto root = home;
        const auto live = root / "card-a" / "shared.gci";
        fs::create_directories(live.parent_path());
        const auto write_live = [&](const std::string& data) { std::ofstream(live, std::ios::binary) << data; };
        const std::string prefix(16401, 'a');
        bool saved = true;
        for (int i = 0; i < 5; ++i) {
            write_live(prefix + std::to_string(i));
            saved = mkdd::backup_save(root, live, error) && saved;
        }
        const auto original = mkdd::save_backups(home);
        check(saved && original.size() == 5 && read(original.back().file) == prefix + "0",
              "distinct saves spanning multiple comparison chunks fill the history");
        if (original.size() != 5) return;
        const auto selected = original.back().file;
        if (!restore) {
            for (int i = 0; i < 7; ++i)
                saved = mkdd::backup_save(root, live, error) && saved;
            const auto kept = mkdd::save_backups(home);
            check(saved && kept.size() == 5 && read(selected) == prefix + "0",
                  "identical writes preserve distinct restore points");
            return;
        }
#ifdef _WIN32
        write_live("current save before refused restore");
        fs::permissions(live, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
        check(mkdd::request_save_restore(home, selected, error), "queue the oldest backup before a refused restore");
        const HANDLE locked = CreateFileW(live.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(locked != INVALID_HANDLE_VALUE, "lock the restore destination without delete sharing");
        if (locked != INVALID_HANDLE_VALUE) {
            check(!mkdd::apply_save_restore(home, error) && error.find("cannot restore save") != std::string::npos,
                  "locked destination makes restore fail at replacement");
            CloseHandle(locked);
            check((fs::status(live).permissions() & fs::perms::owner_write) == fs::perms::none,
                  "a failed restore preserves the original save's read-only attribute");
            check(read(live) == "current save before refused restore" &&
                  read(selected) == prefix + "0" && mkdd::save_backups(home).size() == 5,
                  "a failed restore preserves the live save and all previous restore points");
            check(mkdd::save_restore_pending(home), "the interrupted restore remains pending");
            check(mkdd::apply_save_restore(home, error) && read(live) == prefix + "0" &&
                  !mkdd::save_restore_pending(home), "unlocking the live save lets the pending restore finish");
        }
#endif
    };
    check_retention("repeat-fixture", false);
#ifdef _WIN32
    check_retention("restore-fixture", true);
    {
        const auto home = folder / "locked-journal";
        const auto live = home / "card-a" / "shared.gci";
        fs::create_directories(live.parent_path());
        std::ofstream(live) << "backup";
        check(mkdd::backup_save(home, live, error), "make a backup before testing a locked journal");
        const auto copies = mkdd::save_backups(home);
        std::ofstream(live) << "new live save";
        const auto queued = home / "restore-save.txt", active = home / "restore-save.applying.txt";
        if (!copies.empty() && mkdd::request_save_restore(home, copies.front().file, error)) fs::rename(queued, active);
        const HANDLE locked = CreateFileW(active.c_str(), GENERIC_READ, FILE_SHARE_DELETE,
                                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(locked != INVALID_HANDLE_VALUE, "lock the restore journal while allowing it to be renamed");
        if (locked != INVALID_HANDLE_VALUE) {
            bool set_aside = true;
            check(!mkdd::apply_save_restore(home, error, &set_aside) && !set_aside &&
                      fs::exists(active) && read(live) == "new live save",
                  "a temporarily unreadable journal stays pending without changing the live save");
            CloseHandle(locked);
            check(mkdd::apply_save_restore(home, error) && read(live) == "backup",
                  "the same journal restores after it is unlocked");
        }
    }
#endif

    {
        const auto fixture = folder / "occupied-stages";
        const auto root = fixture;
        const auto live = root / "card-a" / "shared.gci";
        fs::create_directories(live.parent_path());
        std::ofstream(live, std::ios::binary) << "backup";
        const bool backed_up = mkdd::backup_save(root, live, error);
        const auto history = mkdd::save_backups(fixture);
        std::ofstream(live, std::ios::binary) << "current";
        auto old_stage = live;
        old_stage += ".restore.tmp";
        std::ofstream(old_stage, std::ios::binary) << "neighbor";
        for (int i = 0; i < 64; ++i) {
            auto occupied = live;
            occupied += ".stage" + std::to_string(i);
            fs::create_directory(occupied);
        }
        const bool restored = backed_up && history.size() == 1 &&
            mkdd::request_save_restore(fixture, history.front().file, error) &&
            mkdd::apply_save_restore(fixture, error);
        auto last_stage = live;
        last_stage += ".stage63";
        bool leaked = false;
        for (const auto& entry : fs::directory_iterator(live.parent_path()))
            leaked |= entry.path().filename().string().starts_with(".qilin-restore-");
        check(restored && read(live) == "backup" && read(old_stage) == "neighbor" &&
              fs::is_directory(last_stage) && !leaked,
              "restore reserves a fresh stage without touching old staging paths");
    }
    {
        const auto fixture = folder / "failure-records";
        const auto request = fixture / "restore-save.txt";
        const auto first = fixture / "restore-save.failed.txt";
        const auto second = fixture / "restore-save.failed.1.txt";
        fs::create_directories(fixture);
        std::ofstream(first, std::ios::binary) << "earlier failure";
        fs::create_directory(second);
        std::ofstream(second / "note", std::ios::binary) << "neighbor";
        std::ofstream(request, std::ios::binary) << "next invalid request";
        bool set_aside = false;
        const bool failed = !mkdd::apply_save_restore(fixture, error, &set_aside);
        check(failed && !fs::exists(request) && read(first) == "earlier failure" &&
              read(second / "note") == "neighbor" &&
              read(fixture / "restore-save.failed.2.txt") == "next invalid request",
              "quarantine preserves prior failed requests and occupied paths");
        check(set_aside, "startup can continue once the failed request is set aside and no older request remains");
        std::ofstream(fixture / "restore-save.applying.txt") << "invalid active request";
        std::ofstream(request) << "an older pending request";
        check(!mkdd::apply_save_restore(fixture, error, &set_aside) && set_aside && !fs::exists(request) &&
                  read(fixture / "restore-save.failed.3.txt") == "an older pending request" &&
                  read(fixture / "restore-save.failed.4.txt") == "invalid active request" &&
                  mkdd::apply_save_restore(fixture, error),
              "a failed active request archives the older queued request so the next start can't replay it");
        const auto active = fixture / "restore-save.applying.txt";
        std::ofstream(active) << "invalid active request";
        fs::create_directory(request);
        check(!mkdd::apply_save_restore(fixture, error, &set_aside) && !set_aside && fs::exists(active) && fs::is_directory(request),
              "startup stays blocked if an older request cannot be safely set aside");
    }
    const auto selected = backups.back().file; // oldest retained: exercises pruning during restore
    const std::string selected_data = read(selected);
    write("current save");
    const fs::path old_temporary = folder / "restore-save.txt.tmp";
    fs::create_directory(old_temporary);
    const auto pending_request_path = folder / "restore-save.txt";
    check(mkdd::request_save_restore(folder, backups.front().file, error), "queue a backup to supersede");
    const auto superseded_request = read(pending_request_path);
    check(mkdd::request_save_restore(folder, selected, error), "restore request queued");
    fs::rename(pending_request_path, folder / "restore-save.applying.txt");
    std::ofstream(pending_request_path, std::ios::binary) << superseded_request;
    check(read(save) == "current save", "queued restore leaves running game's save untouched");
    fs::path neighboring_save = save;
    neighboring_save += ".restore.tmp";
    std::ofstream(neighboring_save, std::ios::binary) << "another save";
    fs::path occupied_stage = save;
    occupied_stage += ".stage0";
    fs::create_directory(occupied_stage);
    std::ofstream(occupied_stage / "save", std::ios::binary) << "already there";
    fs::path occupied_file = save;
    occupied_file += ".stage1";
    std::ofstream(occupied_file, std::ios::binary) << "also there";
    check(mkdd::apply_save_restore(folder, error) && read(save) == selected_data, "restore applied before next boot");
    check(!fs::exists(pending_request_path), "a completed restore clears the superseded request");
    fs::remove(pending_request_path);
    fs::path owned_stage = save;
    owned_stage += ".stage2";
    check(read(neighboring_save) == "another save" && read(occupied_stage / "save") == "already there" &&
              read(occupied_file) == "also there" && !fs::exists(owned_stage),
          "restore preserves neighboring files and removes only its own stage");
    bool current_preserved = false;
    for (const auto& item : mkdd::save_backups(folder)) current_preserved |= read(item.file) == "current save";
    check(current_preserved, "pre-restore save can be recovered");
    check(!fs::exists(folder / "restore-save.txt"), "completed restore request removed");
    check(fs::is_directory(old_temporary), "queueing a restore leaves a pre-existing staging path alone");
    check(!mkdd::request_save_restore(folder, folder / ".." / "outside.bak", error), "outside path rejected");
    { std::ofstream invalid(folder / "restore-save.txt"); invalid << "../../outside.bak\n"; }
    check(!mkdd::apply_save_restore(folder, error) && read(save) == selected_data, "bad request cannot modify current save");
    check(!fs::exists(folder / "restore-save.txt") && fs::exists(folder / "restore-save.failed.txt") &&
              mkdd::apply_save_restore(folder, error),
          "a failed request is set aside: the next start isn't stopped by it again");
    // A request edited on Windows: a byte-order mark and CR LF.
    write("current again");
    const auto second = mkdd::save_backups(folder).front().file;
    const std::string second_data = read(second);
    check(mkdd::request_save_restore(folder, second, error), "second restore request queued");
    {
        const std::string line = read(folder / "restore-save.txt");
        std::ofstream edited(folder / "restore-save.txt", std::ios::binary);
        edited << "\xEF\xBB\xBF" << line.substr(0, line.size() - 1) << "\r\n";
    }
    check(mkdd::apply_save_restore(folder, error) && read(save) == second_data, "request with a byte-order mark and CR LF applied");
    { std::ofstream huge(folder / "restore-save.txt", std::ios::binary); huge << std::string(2000, 'a') << '\n'; }
    check(!mkdd::apply_save_restore(folder, error), "oversized request refused");
#if !defined(__APPLE__)
    {
        const fs::path long_root = qilin::rt::storage_path(folder / "long-restore", 1200);
        fs::path history = long_root / "save-backups" / "card-a";
        for (char part = 'a'; part < 'g'; ++part) history /= std::string(190, part);
        history /= "long.gci.history";
        fs::create_directories(history);
        const fs::path long_backup = history / "00000000000000000001-000000.bak";
        { std::ofstream(long_backup, std::ios::binary) << "save"; }
        check(!mkdd::request_save_restore(long_root, long_backup, error) &&
                  error == "the backup path cannot fit on one restore request line" && !fs::exists(long_root / "restore-save.txt"),
              "queueing refuses a backup path the startup reader cannot accept");
        fs::remove_all(long_root);
    }
#endif  // The path limit on macOS is shorter than a restore request line.
#if defined(_WIN32)
    { std::ofstream malformed(folder / "restore-save.txt", std::ios::binary); malformed << "\xC3\x28\n"; }
    check(!mkdd::apply_save_restore(folder, error) && !fs::exists(folder / "restore-save.txt"),
          "a restore request with an invalid UTF-8 path is set aside");
#endif
    fs::remove(folder / "restore-save.txt");
    // A stale staging file from an interrupted operation is never offered as a backup.
    { fs::path tmp = backups.front().file; tmp += ".tmp"; std::ofstream partial(tmp); partial << "partial"; }
    check(mkdd::save_backups(folder).size() == 5, "incomplete backups ignored");
    fs::create_directories(folder / "save-backups" / "card-a" / "blocked.gci.history");
    const fs::path blocked = folder / "card-a" / "blocked.gci";
    fs::create_directory(blocked);
    check(!mkdd::backup_save(folder, blocked, error), "non-file destination reports failure");
    // Only the memory cards' files have a history, and only they can be restored over.
    { std::ofstream settings(folder / "settings.ini"); settings << "x"; }
    check(!mkdd::backup_save(folder, folder / "settings.ini", error), "a file outside the cards is refused");
    fs::create_directories(folder / "save-backups" / "elsewhere" / "file.history");
    { std::ofstream stray(folder / "save-backups" / "elsewhere" / "file.history" / "00000000000000000001-000000.bak"); stray << "x"; }
    check(mkdd::save_backups(folder).size() == 5, "a backup that would restore outside the cards is not offered");
    check(!mkdd::request_save_restore(folder, folder / "save-backups" / "elsewhere" / "file.history" / "00000000000000000001-000000.bak", error),
          "nor accepted");
    check(mkdd::save_backups(folder).front().label.starts_with("Card A: save / "), "labels name the card and the card file (not its host name's game code)");
    {
        // Only regular backups count toward retention, even if a link's name looks like a backup.
        const auto saved = mkdd::save_backups(folder);
        const fs::path link = saved.front().file.parent_path() / "00007258118400001000-000000.bak";
        std::error_code ec;
        fs::create_symlink(saved.front().file, link, ec);
        if (!ec) {
            write("while a backup link exists");
            check(mkdd::backup_save(folder, save, error) && mkdd::save_backups(folder).size() == 5 && fs::is_symlink(link),
                  "links in the history do not count as real backups during retention");
            fs::remove(link);
        }
    }
    {
        // The clock set back: a new copy is named after the newest kept, so the pruning doesn't take it at once.
        for (int i = 0; i < 5; ++i)
            std::ofstream(folder / "save-backups" / "card-a" / "GM4E01-save.gci.history" /
                          ("00007258118400000000-00000" + std::to_string(i) + ".bak"), std::ios::binary) << "from 2200";
        write("after the clock went back");
        const auto backup_time = fs::file_time_type::clock::now();
        fs::last_write_time(save, backup_time - std::chrono::hours(24 * 365 * 10));
        check(mkdd::backup_save(folder, save, error), "a backup with the clock set back");
        bool kept = false;
        for (const auto& item : mkdd::save_backups(folder)) kept |= read(item.file) == "after the clock went back";
        check(kept, "is kept, not pruned at once as the oldest");
        const auto by_clock = mkdd::save_backups(folder);
        check(!by_clock.empty() && read(by_clock.front().file) == "after the clock went back" &&
                  fs::last_write_time(by_clock.front().file) >= backup_time - std::chrono::seconds(2) &&
                  by_clock.front().label.find("2200-") == std::string::npos,
              "is offered first, under the date it was made at and not the one it is named by");
        // A copy cut short by a crash left its .tmp under the name the set-back clock gives next.
        std::ofstream(folder / "save-backups" / "card-a" / "GM4E01-save.gci.history" / "00007258118400000002-000000.bak.tmp", std::ios::binary) << "cut short";
        write("after a copy was cut short");
        check(mkdd::backup_save(folder, save, error), "a backup where a crash left a copy under its name");
        check(fs::exists(folder / "save-backups" / "card-a" / "GM4E01-save.gci.history" / "00007258118400000002-000000.bak.tmp"), "a new snapshot leaves a recent legacy temporary alone");
    }
    {
        // A backup's staging directory left by a run that ended inside it goes at a later save once
        // it is an hour old; a newer one (a copy perhaps still being made) stays.
        const fs::path history = folder / "save-backups" / "card-a" / "GM4E01-save.gci.history";
        const fs::path stale = history / ".qilin-backup-1-0", fresh = history / ".qilin-backup-2-0";
        fs::create_directories(stale), fs::create_directories(fresh);
        std::ofstream(stale / "save", std::ios::binary) << "left by a crash";
        std::ofstream(fresh / "save", std::ios::binary) << "being made";
        std::error_code ec;
        fs::last_write_time(stale, fs::file_time_type::clock::now() - std::chrono::hours(3), ec);
        write("after a crash left a stage");
        check(!ec && mkdd::backup_save(folder, save, error), "a backup where a crash left a staging directory");
        check(!fs::exists(stale) && fs::exists(fresh / "save"), "the stale stage is swept, a recent one left alone");
        fs::remove_all(fresh, ec);
    }
    {
        const fs::path before = folder / "card-a" / "GM4E01-merge-before.gci";
        const fs::path after = folder / "card-a" / "GM4E01-merge-after.gci";
        const fs::path old_history = folder / "save-backups" / "card-a" / "GM4E01-merge-before.gci.history";
        const fs::path new_history = folder / "save-backups" / "card-a" / "GM4E01-merge-after.gci.history";
        const auto name = "00000000000000000001-000000.bak";
        fs::create_directories(old_history);
        fs::create_directories(new_history);
        std::ofstream(old_history / name, std::ios::binary) << "old name";
        std::ofstream(new_history / name, std::ios::binary) << "new name";
        check(mkdd::move_save_history(folder, before, before, error) && fs::exists(old_history / name),
              "moving history to itself leaves its copy in place");
        const bool merged = mkdd::move_save_history(folder, before, after, error);
        const std::string renamed = "00000000000000000001-000000-1.bak";
        check(merged && !fs::exists(old_history) && read(new_history / name) == "new name" &&
                  read(new_history / renamed) == "old name",
              "merging histories keeps both copies when their filenames match");
    }
#if defined(_WIN32)
    {
        // A renamed file's history moves with it while its newest copy, made just before, is held for
        // a moment (a virus scanner reading it): the move waits, and none is left under the old name.
        const fs::path before = folder / "card-a" / "GM4E01-before.gci", after = folder / "card-a" / "GM4E01-after.gci";
        std::ofstream(before, std::ios::binary) << "one";
        check(mkdd::backup_save(folder, before, error), "a copy of the save to be renamed");
        std::ofstream(before, std::ios::binary) << "two";
        check(mkdd::backup_save(folder, before, error), "and a second");
        const fs::path old_history = folder / "save-backups" / "card-a" / "GM4E01-before.gci.history";
        std::vector<fs::path> copies;
        for (const auto& e : fs::directory_iterator(old_history)) copies.push_back(e.path());
        std::sort(copies.begin(), copies.end());
        auto held = std::make_unique<std::ifstream>(copies.back(), std::ios::binary);  // (shared for reading and writing, not for renaming)
        std::thread release([&held] {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            held.reset();
        });
        const bool moved = mkdd::move_save_history(folder, before, after, error);
        release.join();
        check(copies.size() == 2 && moved && fs::exists(folder / "save-backups" / "card-a" / "GM4E01-after.gci.history" / copies.back().filename()) &&
                  !fs::exists(old_history),
              "a renamed save's history moves whole while its newest copy is held for a moment");
    }
#endif
    {
        // Copies cut short under names that never come round again go at the next start, unless recent.
        const fs::path history = folder / "save-backups" / "card-a" / "GM4E01-stale.gci.history";
        const fs::path stale = history / "00000000000000000001-000000.bak.tmp", recent = history / "00000000000000000002-000000.bak.tmp";
        const fs::path other = history / "notes.tmp";
        fs::create_directories(history);
        for (const fs::path& path : {stale, recent, other}) std::ofstream(path, std::ios::binary) << "cut short";
        fs::last_write_time(stale, fs::file_time_type::clock::now() - std::chrono::hours(1));
        fs::last_write_time(other, fs::file_time_type::clock::now() - std::chrono::hours(1));
        const size_t before = mkdd::save_backups(folder).size();
        check(mkdd::apply_save_restore(folder, error), "a start with no restore request");
        check(!fs::exists(stale), "an old copy cut short is removed at the start");
        check(fs::exists(recent), "a recent one stays (it may be being written)");
        check(fs::exists(other), "a file that isn't a backup copy stays");
        check(mkdd::save_backups(folder).size() == before, "the backups themselves stay");
    }
    {
        const auto home = folder / "restore-journal";
        const auto live = home / "card-a" / "file.gci";
        const auto history = home / "save-backups" / "card-a" / "file.gci.history";
        const auto backup = history / "00000000000000000001-000000.bak";
        const auto request = home / "restore-save.applying.txt";
        const auto stage = live.parent_path() / ".qilin-restore-7-1";
        fs::create_directories(history);
        fs::create_directories(stage);
        std::ofstream(backup, std::ios::binary) << "backup";
        std::ofstream(live, std::ios::binary) << "before restore";
        std::ofstream(stage / "save", std::ios::binary) << "backup";
        std::ofstream(stage / "expected", std::ios::binary) << "backup";
        std::ofstream(stage / "before", std::ios::binary) << "before restore";
        constexpr std::string_view selected_path = "card-a/file.gci.history/00000000000000000001-000000.bak";
        std::ofstream(request, std::ios::binary) << selected_path << "\r\nprepared .qilin-restore-7-1 1 image\r\n";
        const auto older = fs::file_time_type::clock::now() - std::chrono::hours(4);
        fs::last_write_time(stage / "save", older);
#if defined(_WIN32)
        const HANDLE locked = CreateFileW((stage / "expected").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        bool set_aside = false;
        check(locked != INVALID_HANDLE_VALUE && !mkdd::apply_save_restore(home, error, &set_aside) && !set_aside &&
                  read(live) == "before restore" && fs::exists(request) && fs::exists(stage / "save"),
              "an unreadable prepared image keeps the journal and the live save for the next attempt");
        if (locked != INVALID_HANDLE_VALUE) CloseHandle(locked);
#endif
        check(mkdd::apply_save_restore(home, error) && read(live) == "backup" && !fs::exists(stage) && fs::last_write_time(live) > older,
              "a prepared restore resumes with a fresh file timestamp and cleans up");

        std::ofstream(live, std::ios::binary) << "later save";
        std::ofstream(request, std::ios::binary) << selected_path << "\nprepared .qilin-restore-7-1 1 committed\n";
        fs::permissions(request, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
        check(mkdd::apply_save_restore(home, error) && read(live) == "later save" && !fs::exists(request),
              "a committed restore with a missing stage clears its journal without restoring again");
        fs::remove(live);
        std::ofstream(request, std::ios::binary) << selected_path << "\nprepared .qilin-restore-7-1 1 committed\n";
        check(mkdd::apply_save_restore(home, error) && !fs::exists(live) && !fs::exists(request),
              "a committed restore is cleared even if the player deleted the save afterward");
    }
#if defined(_WIN32)
    {
        const auto home = folder / "restore-locked-backup";
        const auto live = home / "card-a" / "file.gci";
        fs::create_directories(live.parent_path());
        std::ofstream(live, std::ios::binary) << "backup";
        check(mkdd::backup_save(home, live, error), "make a backup for a retryable restore");
        const auto copies = mkdd::save_backups(home);
        std::ofstream(live, std::ios::binary) << "current";
        if (!copies.empty()) {
            check(mkdd::request_save_restore(home, copies[0].file, error), "queue the restore while the backup is accessible");
            const HANDLE locked = CreateFileW(copies[0].file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            bool set_aside = false;
            check(locked != INVALID_HANDLE_VALUE && !mkdd::apply_save_restore(home, error, &set_aside) && !set_aside &&
                      mkdd::save_restore_pending(home) && read(live) == "current",
                  "a locked backup leaves the live save intact and the request pending");
            if (locked != INVALID_HANDLE_VALUE) CloseHandle(locked);
            check(mkdd::apply_save_restore(home, error) && read(live) == "backup" && !mkdd::save_restore_pending(home),
                  "the pending restore succeeds after the backup is released");
        } else check(false, "the backup is available to schedule");
    }
#endif
    {
        const auto home = folder / "stale-cleanup";
        const auto misc = home / "save-backups" / "notes" / "00000000000000000001-000000.bak.tmp";
        fs::create_directories(misc.parent_path());
        std::ofstream(misc, std::ios::binary) << "keep";
        fs::last_write_time(misc, fs::file_time_type::clock::now() - std::chrono::hours(1));
        check(mkdd::apply_save_restore(home, error) && read(misc) == "keep",
              "stale backup cleanup leaves matching filenames outside history directories alone");
    }
    {
        const fs::path request = folder / "restore-save.txt";
        const fs::path failed = folder / "restore-save.failed.txt";
        const std::string earlier_failure = "previous failure";
        std::ofstream(failed, std::ios::binary) << earlier_failure;
        fs::create_directory(request);
        std::ofstream(request / "notes", std::ios::binary) << "keep";
        check(!mkdd::apply_save_restore(folder, error) && error == "restore request is not a regular file" &&
                  read(request / "notes") == "keep" && read(failed) == earlier_failure,
              "a directory at the request path stays in place");
        fs::remove(request / "notes");
        fs::remove(request);
        fs::remove(failed);

        fs::create_directory(failed);
        std::ofstream(request, std::ios::binary) << "invalid request";
        check(!mkdd::apply_save_restore(folder, error) && fs::is_directory(failed) &&
                  (!fs::exists(request) || read(request) == "invalid request"),
              "a directory at the first failure-record path stays in place");
        fs::remove(request);
        fs::remove(failed);

        check(mkdd::apply_save_restore(folder, error) && error.empty(),
              "a start with no request clears earlier restore errors");
    }
    {
        const fs::path home = folder / "destination-types";
        const fs::path history = home / "save-backups";
        const fs::path backup = history / "card-a" / "file.gci.history" / "00000000000000000001-000000.bak";
        fs::create_directories(backup.parent_path());
        std::ofstream(backup, std::ios::binary) << "backup";
        const fs::path live = home / "card-a" / "file.gci";
        fs::create_directories(live);
        std::ofstream(live / "note") << "keep";
        check(mkdd::request_save_restore(home, backup, error) &&
                  !mkdd::apply_save_restore(home, error) &&
                  error.find("restore destination is not a regular file") != error.npos &&
                  read(live / "note") == "keep",
              "restore refuses a non-file destination before staging its data");

        const fs::path active = home / "restore-save.applying.txt";
        const fs::path stale = home / "card-a" / ".qilin-restore-8-1";
        fs::create_directory(stale);
        std::ofstream(stale / "save") << "staged";
        const auto old = fs::file_time_type::clock::now() - std::chrono::hours(1);
        fs::last_write_time(stale / "save", old);
        fs::last_write_time(stale, old);
        std::error_code link_error;
        fs::create_symlink(backup, active, link_error);
        if (!link_error) {
            check(!mkdd::apply_save_restore(home, error) &&
                      error == "active restore request is not a regular file" && fs::exists(stale / "save"),
                  "an active restore symlink leaves old recovery data alone");
        }
    }
    {
        const fs::path home = folder / "card-ejected-after-request";
        const fs::path card = home / "card-b", ejected = home / "card-b.removed";
        const fs::path live = card / "file.gci";
        fs::create_directories(card);
        std::ofstream(live, std::ios::binary) << "backup";
        check(mkdd::backup_save(home, live, error), "a copy on card B is kept");
        std::ofstream(live, std::ios::binary) << "current";
        const auto copies = mkdd::save_backups(home);
        check(copies.size() == 1 && mkdd::request_save_restore(home, copies[0].file, error), "restore is queued while card B is in");
        fs::rename(card, ejected);
        check(!mkdd::apply_save_restore(home, error) && error.find("card isn't in") != error.npos &&
                  !fs::exists(card) && read(ejected / "file.gci") == "current",
              "a card ejected after scheduling is not recreated by the restore");
        fs::rename(ejected, card);
        check(copies.size() == 1 && mkdd::request_save_restore(home, copies[0].file, error) &&
                  mkdd::apply_save_restore(home, error) && read(live) == "backup",
              "the saved copy is still available when card B is put back");
        if (copies.size() == 1 && mkdd::request_save_restore(home, copies[0].file, error)) {
            const auto parked = home / "card-b-parked";
            fs::rename(card, parked);
            std::ofstream(ejected, std::ios::binary) << "occupied removal marker";
            check(!mkdd::apply_save_restore(home, error) && error.find("card isn't in") != error.npos &&
                      !fs::exists(card) && read(ejected) == "occupied removal marker" &&
                      read(parked / live.filename()) == "backup",
                  "restore does not create a blank card in front of an unusable ejection marker");
        } else {
            check(false, "queue a restore before testing an unusable ejection marker");
        }
    }
    {
        // A read-only save (copied from read-only media, set so by a backup tool) is replaced by a restore too.
        const fs::path home = folder / "read-only";
        const fs::path backup = home / "save-backups" / "card-a" / "file.gci.history" / "00000000000000000001-000000.bak";
        fs::create_directories(backup.parent_path());
        std::ofstream(backup, std::ios::binary) << "earlier";
        const fs::path live = home / "card-a" / "file.gci";
        fs::create_directories(live.parent_path());
        std::ofstream(live, std::ios::binary) << "now";
        fs::permissions(live, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
        check(mkdd::request_save_restore(home, backup, error) && mkdd::apply_save_restore(home, error) && read(live) == "earlier" &&
                  !fs::exists(home / "restore-save.applying.txt"),
              "a restore replaces a read-only save");
        fs::permissions(live, fs::perms::owner_write, fs::perm_options::add);
    }
    {
        // A save with a long name in an ordinary folder: its copies' paths pass Windows' limit though the folder's doesn't.
        const fs::path home = folder / "long-name";
        const fs::path live = home / "card-a" / (std::string(150, 'n') + ".gci");
        const auto file = qilin::rt::storage_path(live, 120);
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << "earlier";
        check(mkdd::backup_save(home, live, error), "a save with a long name is copied");
        std::ofstream(file, std::ios::binary) << "now";
        const auto copies = mkdd::save_backups(home);
        check(copies.size() == 1 && mkdd::request_save_restore(home, copies.front().file, error), "its copy is listed and can be chosen");
        check(mkdd::save_restore_pending(home) && mkdd::cancel_save_restore(home, error) && !mkdd::save_restore_pending(home), "and the choice taken back");
        check(copies.size() == 1 && mkdd::request_save_restore(home, copies.front().file, error) && mkdd::apply_save_restore(home, error) &&
                  read(file) == "earlier",
              "and restored");
        fs::remove_all(qilin::rt::storage_path(home, 512));
    }
    {
        const fs::path test_folder = folder / "ordering";
        const fs::path history = test_folder / "save-backups" / "card-a";
        const fs::path a = history / "a.history" / "00000000000000000001-000000.bak";
        const fs::path z = history / "z.history" / a.filename();
        fs::create_directories(a.parent_path());
        fs::create_directories(z.parent_path());
        std::ofstream(a, std::ios::binary) << "first";
        std::ofstream(z, std::ios::binary) << "second";
        const auto sorted = mkdd::save_backups(test_folder);
        check(sorted.size() == 2 && sorted[0].file == z && sorted[1].file == a,
              "backups with matching timestamps have a stable path order");
    }
    {
        // Previous saves by the names the player knows: the game's file, and a ghost (its record uuencoded; docs/saves.md).
        const fs::path test_folder = folder / "labels" / std::string(110, 'a') / std::string(110, 'b');
        const fs::path history = test_folder / "save-backups" / "card-a";
        const fs::path game = history / "GM4E01-MarioKart Double Dash!!.gci.history" / "00000000000000000001-000000.bak";
        const fs::path ghost = history / "GM4E01-5%22QA!%2A%25&%2211!!!O)TG#`+'5%3E%2A2)M!aa.gci.history" / "00000000000000000002-000000.bak";
        for (const fs::path& p : {game, ghost}) {
            const auto file = qilin::rt::storage_path(p);
            fs::create_directories(file.parent_path());
            std::ofstream(file, std::ios::binary) << "x";
        }
        const auto labels = mkdd::save_backups(test_folder);
        check(labels.size() == 2 && labels[0].label.starts_with("Card A: Time trial ghost / ") &&
                  labels[1].label.starts_with("Card A: MarioKart Double Dash!! / "),
              "previous saves are named as the game's save and a time trial ghost, not by their host file names");
        const fs::path live = test_folder / "card-a" / "GM4E01-long-root.gci";
        const fs::path on_disk = qilin::rt::storage_path(live);
        fs::create_directories(on_disk.parent_path());
        std::ofstream(on_disk, std::ios::binary) << "previous";
        const bool backed_up = mkdd::backup_save(test_folder, live, error);
        std::ofstream(on_disk, std::ios::binary) << "current";
        const auto long_backups = mkdd::save_backups(test_folder);
        const auto picked = std::ranges::find_if(long_backups, [](const mkdd::SaveBackup& item) {
            return item.label.starts_with("Card A: long-root / ");
        });
        check(backed_up && picked != long_backups.end() && mkdd::request_save_restore(test_folder, picked->file, error) &&
                  mkdd::save_restore_pending(test_folder) && mkdd::apply_save_restore(test_folder, error) &&
                  !mkdd::save_restore_pending(test_folder) && read(on_disk) == "previous",
              "save history can back up and restore from a long folder");
        fs::remove_all(qilin::rt::storage_path(test_folder, 120));
    }
    fs::remove_all(folder);
    return failures ? 1 : 0;
}
