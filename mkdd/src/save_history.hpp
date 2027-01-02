// Bounded save history, stored beside the memory cards' folders (card.cpp):
// <folder>/save-backups/card-a/<file>.history/<time>.bak.
#pragma once
#include <filesystem>
#include <string>
#include <vector>
namespace mkdd {
struct SaveBackup { std::filesystem::path file; std::string label; };
// Keep the five most recent pre-write copies per card file. `folder` is the
// user folder, `file` a file in its card-a or card-b.
bool backup_save(const std::filesystem::path& folder, const std::filesystem::path& file, std::string& error);
// A card file renamed from `from` to `to` (both in a card folder) takes its
// history with it, so a backup restores over the file under its new name
// rather than beside it as a second copy of the save.
bool move_save_history(const std::filesystem::path& folder, const std::filesystem::path& from, const std::filesystem::path& to,
                       std::string& error);
std::vector<SaveBackup> save_backups(const std::filesystem::path& folder);
// A restore is applied on the next start, before any guest file is opened; apply_save_restore also
// removes backup copies a crash cut short (<name>.bak.tmp untouched for ten minutes).
// Cancel any unfinished restore before choosing another backup.
bool request_save_restore(const std::filesystem::path& folder, const std::filesystem::path& backup, std::string& error);
// A failed restore can be set aside. set_aside reports this only when no request remains.
bool apply_save_restore(const std::filesystem::path& folder, std::string& error, bool* set_aside = nullptr);
// Pending selections live beside the save history (restore-save.txt). A
// restore already claimed by startup but not finished is kept separately
// (restore-save.applying.txt) and resumed on the next start; cancelling
// removes both, and the claimed one's staged copy with it.
bool save_restore_pending(const std::filesystem::path& folder);
bool cancel_save_restore(const std::filesystem::path& folder, std::string& error);
}  // namespace mkdd
