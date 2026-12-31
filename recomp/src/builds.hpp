// The builds of the game this port knows: one description per main.dol,
// holding every value that belongs to one build rather than to the game
// (docs/runtime.md, "Builds and regions"). The lifter and the runtime take
// the game's addresses only from here, never from constants of their own.
//
//  - Pinned (checked): its main.dol's SHA-256 is recorded, and the port is
//    known to play it. GM4E01 rev 0, USA.
//  - Unchecked: derived from the decompilation (doldecomp/mkdd's
//    config/Release_eu, marked "doesn't work yet" there) and from GM4E01, and
//    recognised by the decomp's SHA-1 of main.dol, but never run here.
//    verify_build checks what it can of the description against the build's
//    own code, and the lifter and the runtime stop with a message on
//    anything that doesn't agree. GM4P01, Europe.
//
// The description is chosen by main.dol (build_for), never by the disc ID
// alone. Runtime code: no std::format.
#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace qilin {

class Dol;

// A place in the build: a function (its first instruction) or a datum, by its
// name in the decomp's symbols (C++ names mangled as there).
struct Place {
    std::string_view name;
    uint32_t address;
    bool code;
    // Data: a function (another place) whose instructions refer to it, or to
    // a field within 256 bytes after it, for verify_build. Empty: none checked.
    std::string_view witness = {};
};

// A routine lifted with a native fast path (native_memory.hpp and its neighbours): found at
// its address in the build, and used only if its bytes are the ones recorded
// (otherwise it is lifted plainly).
struct MemoryRoutine {
    uint32_t address, size;
    std::string_view digest;  // SHA-256 of its bytes
    const char* helper;       // the try_native_ function the lifter calls, or that call spelled out ("name<>": told which FPRs it must leave)
    const char* header = "qilin/rt/native_memory.hpp";
};
// The same for routines that hold no address of their own build (no call out, no address made or
// loaded relative to anything but r2, whose offsets are among the bytes): found by their bytes
// wherever they are, in every build (natives.cpp).
struct NativeRoutine {
    uint32_t size;
    std::string_view digest;
    const char* helper;
    const char* header;
};
std::span<const NativeRoutine> native_routines();

// The console the build is for: what VI and the boot ROM report (vi.cpp, boot.cpp).
enum class Video { Ntsc, Pal };

// The OS's language codes (OSGetLanguage, SRAM +0x12): 0 English, 1 German,
// 2 French, 3 Spanish, 4 Italian, 5 Dutch.
inline constexpr unsigned kLanguageCount = 6;

struct Build {
    std::string_view disc_id;  // "GM4E01"
    unsigned revision;
    std::string_view title;
    std::string_view sha256;  // of main.dol; empty: not pinned (unchecked)
    std::string_view sha1;    // of main.dol, as the decomp records it; may be empty for a pinned build
    std::string_view source;  // where the description comes from, for messages
    std::span<const Place> places;
    std::span<const MemoryRoutine> memory_routines;
    Video video;
    uint8_t languages;         // the languages the disc has, one bit each (1 << code)
    uint8_t default_language;  // when the settings' language is one it hasn't
    // The game codes (4 characters each, space-separated) whose memory-card
    // files are this game's: every region's, so a save carries over from one
    // release to another (card.cpp; docs/runtime.md).
    std::string_view card_game_codes;

    bool checked() const { return !sha256.empty(); }
    bool offers_language(unsigned code) const { return code < 8 && (languages >> code & 1u) != 0; }
    const Place* place(std::string_view name) const;
    // The address of a place; 0 when the description has none.
    uint32_t address(std::string_view name) const;
    // Whether a card file with this game code (4 bytes) and maker code (2)
    // belongs to this game, in any region.
    bool shares_card_file(const uint8_t* game_and_maker, std::string_view own_maker) const;
};

// Every build described, the pinned ones first.
std::span<const Build> builds();
// The description of main.dol by its hashes (lower-case hex): the pinned
// build with this SHA-256, else the unchecked one with this SHA-1; nullptr
// if neither.
const Build* build_for(std::string_view sha256_hex, std::string_view sha1_hex);
const Build* build_for(const Dol& dol);
// By disc ID ("GM4P01"), for a developer's choice; nullptr if none.
const Build* build_named(std::string_view disc_id);

// The build the runtime is running, once main.dol has chosen it (boot.cpp);
// nullptr before.
const Build* running_build();
void set_running_build(const Build& build);

// Checks the parts of a description that the build's own code can confirm:
//  - __init_registers' lis/ori pairs set r1, r2 and r13 to _stack_addr,
//    _SDA2_BASE_ and _SDA_BASE_;
//  - __start has a bl to each of DBInit, OSInit, __init_user, main and exit;
//  - every code place is a function's first instruction (is_function: the
//    lifter's function discovery, or the lifted program's table);
//  - every data place with a witness is referred to by the witness's code
//    (a lis/addi, lis/ori or lis/load-store pair, or an r13/r2-relative one).
// Empty if all agree, else what doesn't, one line each. A place the game runs
// without, a little slower (does_without), stops nothing: with `left_out` it
// goes there instead, by name, and the runtime leaves it alone.
std::string verify_build(const Build& build, const Dol& dol, const std::function<bool(uint32_t)>& is_function,
                         std::vector<std::string_view>* left_out = nullptr);
bool does_without(std::string_view place);

}  // namespace qilin
