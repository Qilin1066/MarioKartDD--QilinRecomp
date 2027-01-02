// Booting the game (boot.cpp).
#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "qilin/rt/system.hpp"

namespace qilin::disc {
class Disc;  // qilin/disc/disc.hpp
}

namespace mkdd {

// Open the game's disc (an image: .iso, .gcm, .ciso, .gcz, .wia or .rvz; or an extracted folder
// with sys/ and files/), put its main.dol (checked against the supported
// build) into MEM1, and the boot information in low memory.
void load_game(const std::filesystem::path& disc);
// The disc load_game opened: everything the drive reads comes from it (dvd.cpp).
const qilin::disc::Disc& game_disc();
// Open the same image or folder again (after its drive went away and came back, or the disc
// cover was closed): only if it is still the same game with the same file table. The guest's
// running thread. False, and why, if not; `another` says it opened but is another disc (or
// another revision): the drive then holds the wrong disc.
bool reopen_game_disc(std::string* why, bool* another = nullptr);

// Files of the player's own in place of the disc's (the data folder's mods, for changed courses, music and the like):
// before the game starts, every file under `folder` named as one of the disc's is used for it, of whatever size. The
// names are the disc's, right there (mods/Course/...) or in a folder for each mod (mods/<name>/Course/..., or
// mods/<name>/files/Course/...); the later name wins, and one that begins with _ is put aside.
struct OwnFiles {
    size_t used = 0, left_out = 0;
    std::vector<std::string> unknown;  // names the disc doesn't have, the first of them
};
OwnFiles use_own_files(const std::filesystem::path& folder);
// A number for those of them a race is computed from (the courses, the karts, the items: not the music, the films or the
// staff's ghosts), by their names and every byte: 0 for none. Two consoles of a LAN race need the same.
uint64_t own_files_mark();
inline size_t g_own_files_used = 0, g_own_files_left_out = 0;  // for the settings menu: set before the game starts

// __start, natively: registers, data, DBInit, OSInit, constructors, main, exit.
[[noreturn]] void start_game();

// Each library's replacements (os.cpp, ...).
std::span<const qilin::rt::Provided> os_replacements();
std::span<const qilin::rt::Provided> dvd_replacements();
// For the log of a game that stands still (dvd.cpp): the last file it opened and how long ago
// (any thread), and the drive's state (the guest's running thread).
std::string dvd_last_open();
void log_dvd_state();
std::span<const qilin::rt::Provided> vi_replacements();
// The console settings the game reads from SRAM (os.cpp), from the settings
// file; after main.dol has chosen the build, before the game starts. `language`
// is SRAM's: 0 English, 1 German, 2 French, 3 Spanish, 4 Italian, 5 Dutch (one
// the disc hasn't reads as its default); `progressive` counts on an NTSC
// build, `eurgb60` (60 Hz) on a PAL one.
void set_console(unsigned language, bool stereo, bool progressive, bool eurgb60);
std::span<const qilin::rt::Provided> pad_replacements();
std::span<const qilin::rt::Provided> card_replacements();
std::span<const qilin::rt::Provided> exi_replacements();
std::span<const qilin::rt::Provided> ar_replacements();

}  // namespace mkdd
