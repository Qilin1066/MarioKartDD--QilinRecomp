// The memory card slots (card.cpp), for what else asks about them.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace mkdd {

// A card's size: the 251-block card (16 megabits in 8 KiB sectors, five of
// them the card's own).
inline constexpr uint32_t kCardMegabits = 16, kCardSectorSize = 8192, kCardBlocks = 251;

// Set as the program starts (main.cpp): the changes to a card's files are made on a thread of their
// own, the call ending once they are (a millisecond later at most); and a card's folder is looked for
// a few times a second, not at each of the game's probes. Off (the tests, whose clock is their own):
// both where they are asked for.
inline bool g_card_off_thread = false;
// Whether slot 0 (A) or 1 (B) holds a card.
bool card_present(uint32_t slot);
// The same for the game's thread, which mustn't wait for a disk: the answer of a look made on another
// thread, up to a quarter of a second old (card.cpp; with g_card_off_thread off, a look now).
bool card_in(uint32_t slot);
// Makes the changes of the card calls still under way now, whole, rather than when the card's time is
// up: before the program ends or starts again, or an app that may be ended rests. Only with the game
// parked (game_parked): the cards are its threads'. How many it made.
unsigned card_finish_now();
// Whether the game is in the middle of a save: a change to a card under way, or one that ended less
// than `quiet_ns` ago (a save is several calls). From any thread.
bool card_saving(uint64_t quiet_ns);
inline constexpr uint64_t kCardQuietNs = 500'000'000;
// What the player should know of the saves on the cards that the game can't say (a file another program holds, two
// copies of one save), once; empty when there is nothing new. From any thread (main.cpp shows it on screen).
std::string take_card_problem();
// The same in the player's language: `words` gives the text for an English one (menu_text.hpp's tr; nullptr: English).
void set_card_words(const char* (*words)(const char*), std::string (*reasons)(std::string_view) = nullptr);
// The folder that is the card in a slot: <user folder>/card-a, card-b.
std::filesystem::path card_folder(uint32_t slot);
// The host disk's free bytes where a card's folder is, or none when it can't be told:
// std::filesystem::space's unless a test sets its own (nullptr: the system's again).
using DiskSpaceQuery = std::optional<uint64_t> (*)(const std::filesystem::path& folder);
void set_disk_space_query(DiskSpaceQuery query);
// Whether a card is in the middle of a call (asked with the game parked).
bool card_busy();

// ---- the memory card manager in the settings menu (menu.cpp). Only while the game is parked (the
// menu open: its thread is stopped), and refused while a card is in a call (card_busy): what it
// changes on a card the game has mounted is in the card's directory at once, as if the card had
// been taken out and put back.
struct CardSave {
    std::filesystem::path file;  // its .gci in the card's folder
    std::string game;            // the game and maker codes: GM4E01
    std::string name;            // the card file's name, as the game gives it (a byte past ASCII as '?')
    std::string comment;         // its comment's first line, where it has one
    uint32_t blocks = 0;
    uint32_t time = 0;           // when last written: seconds since 2000-01-01 on the console's calendar
    bool this_game = false;      // Double Dash's (any region's)
    // Where the card's folder has several files of this one save: the one the game uses, or one left as it is.
    enum class Copy { only, used, left_out } copy = Copy::only;
};
// The saves on the card in a slot, by name; `problems` (if given) gets a line for each file in
// its folder the card doesn't read, and why.
std::vector<CardSave> card_saves(uint32_t slot, std::vector<std::string>* problems = nullptr);
// A card's saves' blocks in use, and the files it can still take.
uint32_t card_blocks_used(uint32_t slot);
// Where the menu offers to export saves to: <user folder>/exported-saves.
std::filesystem::path card_export_folder();
// A copy of the save `file` as a .gci in `folder` (made if missing), under a name no file there
// has; `written` is the copy. False, and why in `error`, if it couldn't be.
bool card_export(const std::filesystem::path& file, const std::filesystem::path& folder, std::filesystem::path& written,
                 std::string& error);
// A save in a .gci, or another card manager's .gcs or .sav, put on the card in `slot` as a .gci
// (the source is left as it is). A save of the same name for the same game already there is
// refused, or with `replace` kept in the save history and replaced. `said`: what was done, for the
// player; false and why in `error` if nothing was.
bool card_import(uint32_t slot, const std::filesystem::path& from, bool replace, std::string& said, std::string& error);
// The save `file` off the card in `slot`, kept first in the save history (save_history.hpp).
bool card_delete(uint32_t slot, const std::filesystem::path& file, std::string& error);
// Slot B's card in or out: out, its folder is renamed card-b.removed (nothing in it is lost), and
// back in is that folder renamed back (or a new, empty card).
bool set_card_inserted(uint32_t slot, bool in, std::string& error);

}  // namespace mkdd
