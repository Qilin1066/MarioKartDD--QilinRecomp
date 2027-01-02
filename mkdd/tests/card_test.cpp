// The memory card replacements (card.cpp) over synthetic guest memory and a
// temporary user folder: the card's file system as the SDK presents it
// (results, free blocks, permissions), the time calls take, the order
// asynchronous calls finish in, safe writes and the save history.
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "builds.hpp"
#include "boot.hpp"
#include "card.hpp"
#include "save_history.hpp"
#include "device_harness.hpp"
#include "held_card_cases.hpp"
#include "later.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"

namespace rt = qilin::rt;
namespace fs = std::filesystem;
using namespace harness;

namespace {
fs::path folder;
constexpr uint64_t kSeconds = 123456;
void os_get_time(rt::Cpu& c) {  // the OS's clock, where card.cpp calls it
    const uint64_t t = kSeconds * mkdd::kTimerHz + 17;
    c.r[3] = static_cast<uint32_t>(t >> 32);
    c.r[4] = static_cast<uint32_t>(t);
}
const rt::FunctionEntry kFunctions[] = {{0x800EC33Cu, os_get_time}};
}  // namespace
namespace qilin::host {
fs::path user_folder() { return folder; }
}
namespace mkdd {
bool game_parked() { return true; }  // (vi.cpp's: the menu looks at the cards with the game stopped)
}

int main(int argc, char** argv) {
    qilin::set_running_build(*qilin::build_named("GM4E01"));  // the natives' places: the supported build's (builds.hpp)
    // A data folder named outside the system's code page (Japanese, accents), as
    // a player's own %LOCALAPPDATA% can be, and with no UTF-8 manifest in this
    // test: every card file and message goes through it.
    folder = fs::temp_directory_path() / u8"mkdd-card-メモリーカード-Ærø-";
    folder += std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(std::random_device{}());
    // --deep: only the cases of a data folder so deep in others that a card file's whole name is past Windows' usual limit.
    const bool deep = argc > 1 && std::string_view(argv[1]) == "--deep";
    const fs::path top = folder;
    if (deep) folder = folder / std::string(270 - std::min<size_t>(200, (folder / "").native().size()), 'd');
    fs::create_directories(rt::storage_path(folder));
    rt::init({kFunctions, {}});
    auto cpu = rt::new_cpu();
    std::memcpy(rt::guest_ptr(0x80000000u), "GM4E01", 6);
    constexpr uint32_t name = 0x80100000, name2 = 0x80100040, info = 0x80100100, info2 = 0x80100120, out = 0x80100200,
                       stat = 0x80100300, buffer = 0x80110000, buffer2 = 0x80120000, cb = 0x80200000, cb2 = 0x80200040,
                       detach_cb = 0x80200080, uncached = 0x40000000u;
    const auto call = [&](const char* fn, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0, uint32_t d = 0, uint32_t e = 0) {
        cpu.r[3] = a, cpu.r[4] = b, cpu.r[5] = c, cpu.r[6] = d, cpu.r[7] = e;
        for (const auto& r : mkdd::card_replacements())
            if (std::strcmp(fn, r.name) == 0) { r.fn(cpu); return static_cast<int32_t>(cpu.r[3]); }
        std::fprintf(stderr, "unknown replacement: %s\n", fn);
        ++failures;
        return -999;
    };
    const auto set = [&](uint32_t at, const char* text) { std::strcpy(reinterpret_cast<char*>(rt::guest_ptr(at)), text); };
    const auto tmp_of = [](fs::path p) { p += ".tmp"; return p; };  // (not through string(): the folder's name)
    const auto bytes = [&](const fs::path& p) { std::ifstream in(p, std::ios::binary); return std::string(std::istreambuf_iterator<char>(in), {}); };
    const auto free_bytes = [&] { return call("CARDFreeBlocks", 0, out, out + 4) == 0 ? static_cast<int32_t>(rt::peek32(out)) : -1; };
    const auto free_files = [&] { return rt::peek32(out + 4); };
    const fs::path save = folder / "card-a" / "GM4E01-MarioKart Double Dash!!.gci";

    // ---- a save another program holds, and the "~2" copy earlier versions made of one (held_card_cases.hpp)
    const auto held_saves = [&](const fs::path& card_folder, bool off_thread) {
        mkdd::g_card_off_thread = off_thread;
        set(name2, "Held.sav");
        held_cases::Card card;
        card.folder = card_folder;
        card.game = "GM4E01";
        card.unmount = [&] {
            call("CARDUnmount", 0);
            if (off_thread) std::this_thread::sleep_for(std::chrono::milliseconds(30));  // (a look at the slot under way: the folder is taken away next)
        };
        card.mount = [&] {
            int32_t r = call("CARDMount", 0, buffer, 0);
            for (int tries = 0; r == -3 && off_thread && tries < 2000; ++tries) {  // (put back, seen a moment later)
                advance(cpu, ms(1));
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                r = call("CARDMount", 0, buffer, 0);
            }
            return static_cast<int>(r);
        };
        card.open = [&] { return static_cast<int>(call("CARDOpen", 0, name2, info2)); };
        card.create = [&] { return static_cast<int>(call("CARDCreate", 0, name2, 0x2000, info2)); };
        card.first_byte = [&] { return call("CARDRead", info2, buffer2, 0x200, 0) == 0 ? static_cast<int>(*rt::guest_ptr(buffer2)) : -1; };
        card.said = mkdd::take_card_problem;
        card.import = [&](const fs::path& file, std::string& why) {
            std::string said;
            return mkdd::card_import(0, file, false, said, why);
        };
        card.listed = [&](const std::string& file) -> std::string {
            using Copy = mkdd::CardSave::Copy;
            for (const auto& s : mkdd::card_saves(0))
                if (s.file.filename() == file) return s.copy == Copy::only ? "only" : s.copy == Copy::used ? "used" : "left out";
            return "";
        };
        held_cases::run(card, [off_thread](bool ok, const char* what) {
            // (Said once a run for a file and reason: of these two the first round has heard.)
            const std::string_view text = what;
            const bool heard = off_thread && (text == "both files are named to the player" || text == "the player is told of a file that can't be read, and to move it away");
            check(ok != heard, (std::string(off_thread ? "off the game's thread: " : "") + (heard ? "not said again: " : "") + what).c_str());
        });
        mkdd::g_card_off_thread = false;
    };
#if defined(_WIN32)
    if (deep) {
        // (The test's own look at the files is by the long form, which has no limit; the card's folder is given as it is.)
        const fs::path card_folder = fs::path(L"\\\\?\\" + fs::path(folder).make_preferred().native()) / "card-a";
        check(folder.native().size() >= 260, "the data folder itself exceeds the ordinary path limit");
        call("CARDInit");
        for (const bool off_thread : {false, true}) held_saves(card_folder, off_thread);
        std::ofstream(card_folder / "GM4E01-Held.sav.gci", std::ios::binary) << std::string(100, 'x');
        check(call("CARDMount", 0, buffer, 0) == 0 && call("CARDCreate", 0, name2, 0x2000, info2) == 0, "a save is made there");
        call("CARDUnmount", 0);
        check(call("CARDMount", 0, buffer, 0) == 0 && call("CARDOpen", 0, name2, info2) == 0, "and found at the next start");
        std::string card_error;
        check(mkdd::set_card_inserted(1, true, card_error) && mkdd::card_present(1), "card B can be inserted in the deep profile");
        std::string said;
        const auto b = rt::storage_path(folder / "card-b");
        const auto a_saves = mkdd::card_saves(0);
        const auto source = a_saves.size() == 1 ? a_saves.front().file : fs::path{};
        check(!source.empty() && mkdd::card_import(1, source, false, said, card_error) && mkdd::card_saves(1).size() == 1,
              "card B in the deep profile can import and list a save");
        const auto imported = b / "GM4E01-Held.sav.gci";
        check(mkdd::set_card_inserted(1, false, card_error) && !mkdd::card_present(1) &&
                  mkdd::set_card_inserted(1, true, card_error) && bytes(imported) == bytes(source) && fs::exists(imported),
              "card B can be ejected and reinserted with the same save in the deep profile");
        check(mkdd::card_delete(1, imported, card_error) && !fs::exists(imported),
              "card B in the deep profile can back up and delete a save");
        fs::remove_all(fs::path(L"\\\\?\\" + fs::path(top).make_preferred().native()));
        return failures ? 1 : 0;
    }
#endif


    // ---- cards and slots
    call("CARDInit");
    check(fs::is_directory(folder / "card-a") && !fs::exists(folder / "card-b"), "slot A's card is made; slot B stays empty");
    check(call("CARDProbeEx", 0, out, out + 4) == 0 && rt::peek32(out) == 16 && rt::peek32(out + 4) == 8192,
          "slot A: a 16-megabit card with 8 KiB sectors");
    check(call("CARDProbeEx", 1, out, out + 4) == -3 && call("CARDProbeEx", 2, out, out + 4) == -128, "slot B: no card; slot 2: no such slot");
    check(call("CARDFreeBlocks", 0, out, out + 4) == -3 && call("CARDMount", 1, buffer, 0) == -3, "an unmounted card and an empty slot: no card");
    uint64_t t = now;
    check(call("CARDMount", 0, buffer, 0) == 0 && now - t == ms(300), "mounting takes the calling thread 300 ms");
    check(free_bytes() == 251 * 8192 && free_files() == 127 && call("CARDCheck", 0) == 0, "an empty card: 251 blocks, 127 files, sound");

    // ---- the game's save: 3 blocks
    set(name, "MarioKart Double Dash!!");
    check(call("CARDOpen", 0, name, info) == -4, "opening a file that isn't there");
    rt::poke32(out, 0x11223344);
    check(call("CARDProbeEx", 0, out, 0x817FFFFFu) == -128 && rt::peek32(out) == 0x11223344 &&
              call("CARDFreeBlocks", 0, out, 0xC17FFFFFu) == -128 && rt::peek32(out) == 0x11223344,
          "invalid card result pointers leave the other output untouched");
    rt::poke8(0x817FFFFFu, 'X');
    check(call("CARDOpen", 0, 0x817FFFFFu, info) == -128 && call("CARDOpen", 0, name, 0x817FFFF0u) == -128 &&
              call("CARDGetStatus", 0, 0, 0x817FFFDFu) == -128,
          "unterminated names and card structures crossing guest memory are refused");
    check(call("CARDCreate", 0, name, 100, info) == -128 && call("CARDCreate", 0, name, 252 * 8192, info) == -9,
          "a size that isn't whole sectors is refused outright; one past the card's room for lack of space");
    set(name2, "a name of thirty-three characters");
    check(call("CARDCreate", 0, name2, 8192, info) == -12, "a name over 32 characters is too long");
    bool visible_at_completion = false;
    mkdd::run_after(ms(1), [&](rt::Cpu&) {
        // Schedule behind the create interrupt, before the waiting caller runs.
        mkdd::run_after(next_deadline() - now, [&](rt::Cpu&) { visible_at_completion = fs::is_regular_file(save); });
    });
    t = now;
    check(call("CARDCreate", 0, name, 0x6000, info) == 0 && now - t == ms(300), "creating writes the block map and the directory");
    check(visible_at_completion, "other interrupt work sees the synchronous write committed before its caller resumes");
    check(rt::peek32(info) == 0 && rt::peek32(info + 4) == 0 && rt::peek32(info + 12) == 0x6000, "the new file is open: slot 0, file 0");
    check(free_bytes() == 248 * 8192 && free_files() == 126, "3 blocks and a directory entry are taken");
    check(call("CARDCreate", 0, name, 0x6000, info2) == -7, "a second file of the same name: exists");
    {
        set(name2, "Blocked");
        const auto blocked = folder / "card-a" / "GM4E01-Blocked.gci";
        std::string external = bytes(save);
        std::fill(external.begin() + 8, external.begin() + 40, '\0');
        external.replace(8, 7, "Blocked");
        std::ofstream(blocked, std::ios::binary) << external;
        auto* const info_bytes = rt::guest_ptr(info2);
        std::memset(info_bytes, 0xA5, 20);
        check(call("CARDCreate", 0, name2, 8192, info2) == -7 && bytes(blocked) == external &&
                  std::all_of(info_bytes, info_bytes + 20, [](uint8_t b) { return b == 0xA5; }),
              "a save copied in after mount prevents a duplicate create and leaves file info unchanged");
        fs::remove(blocked);
#if !defined(_WIN32)
        if (geteuid() != 0) {  // One that can't be made (a folder that can't be written): said, with the save's name.
            const fs::path card = blocked.parent_path();
            (void)mkdd::take_card_problem();
            fs::permissions(card, fs::perms::owner_read | fs::perms::owner_exec);
            const int refused = call("CARDCreate", 0, name2, 8192, info2);
            fs::permissions(card, fs::perms::owner_all);
            check(refused == -5 && mkdd::take_card_problem().contains("GM4E01-Blocked.gci"), "the player is told which save couldn't be made");
        }
#endif
    }
    // ---- a host disk nearly full: a full card to the game (free blocks, INSSPACE), not an I/O error
    // partway through a save. Each block needs room twice on the disk while it's written, and a sector more.
    static uint64_t disk_bytes = 0;
    mkdd::set_disk_space_query([](const fs::path&) -> std::optional<uint64_t> { return disk_bytes; });
    disk_bytes = 8192 + 2 * 2 * 8192;
    set(name2, "Second");
    check(free_bytes() == 2 * 8192, "a disk with room for 2 blocks: 2 blocks free on the card");
    check(call("CARDCreate", 0, name2, 0x6000, info2) == -9 && !fs::exists(folder / "card-a" / "GM4E01-Second.gci"),
          "a 3-block file is refused for lack of space (INSSPACE), and nothing is written");
    disk_bytes = 8191;
    check(free_bytes() == 0, "a full disk: no blocks free");
    mkdd::set_disk_space_query([](const fs::path&) -> std::optional<uint64_t> { return std::nullopt; });
    check(free_bytes() == 248 * 8192, "a disk that can't be asked: the card's own count");
    mkdd::set_disk_space_query(nullptr);
    check(free_bytes() == 248 * 8192 && free_files() == 126, "the system's disk, with room: the card's own count");
    std::string image = bytes(save);
    check(image.size() == 64 + 0x6000 && image.compare(0, 6, "GM4E01") == 0 && image.compare(8, 24, std::string("MarioKart Double Dash!!") + '\0') == 0 &&
          image[0x38] == 0 && image[0x39] == 3 && image[0x34] == 4 && static_cast<uint8_t>(image[64]) == 0xFF,
          "the host file is a .gci: the entry (game, name, 3 blocks, public), then erased blocks");
    for (uint32_t i = 0; i < 0x2000; ++i) rt::poke8(buffer + i, static_cast<uint8_t>(i * 3 + 1));
    check(call("CARDWrite", info, buffer, 0x2000, 0x1000) == -128 && call("CARDWrite", info, buffer, 0x2000, 0x6000) == -11 &&
          call("CARDWrite", info, buffer, 0x4000, 0x4000) == -11, "writes are whole sectors inside the file");
    t = now;
    check(call("CARDWrite", info, buffer, 0x2000, 0x2000) == 0 && now - t == ms(300), "writing a sector: the sector, then the directory");
    check(call("CARDRead", info, buffer2, 0x200, 0x2100) == -128 && call("CARDRead", info, buffer2, 0x200, 0x6000) == -11,
          "reads are whole 512-byte segments inside the file");
    check(call("CARDRead", info, buffer2, 0x400, 0x2200) == 0 && std::memcmp(rt::guest_ptr(buffer2), rt::guest_ptr(buffer + 0x200), 0x400) == 0,
          "what was written is read back");
    {
        const std::string intact = bytes(save);
        fs::resize_file(save, 64 + 0x2200 + 0x100);  // the host file changed after the card was mounted
        std::memset(rt::guest_ptr(buffer2), 0xCC, 0x400);
        const uint32_t previous_offset = rt::peek32(info + 8);
        const auto* const start = rt::guest_ptr(buffer2);
        check(call("CARDRead", info, buffer2, 0x400, 0x2200) == -5 && rt::peek32(info + 8) == previous_offset &&
                  std::all_of(start, start + 0x400, [](uint8_t b) { return b == 0xCC; }),
              "a short read fails without making the guest see a partial record");
        std::ofstream(save, std::ios::binary | std::ios::trunc).write(intact.data(), static_cast<std::streamsize>(intact.size()));
    }
    {
        const uint32_t previous_offset = rt::peek32(info + 8);
        std::memset(rt::guest_ptr(buffer2), 0xCC, 0x200);
        callbacks.clear();
        check(call("CARDReadAsync", info, buffer2, 0x200, 0, cb) == 0 && callbacks.empty() &&
                  rt::peek32(info + 8) == previous_offset && *rt::guest_ptr(buffer2) == 0xCC,
              "an asynchronous read leaves the buffer and offset alone until completion");
        advance(cpu, ms(2));
        check(callbacks.size() == 1 && callbacks[0].fn == cb && callbacks[0].a1 == 0 &&
                  rt::peek32(info + 8) == 0x200 && *rt::guest_ptr(buffer2) == 0xFF,
              "the read's successful completion publishes both data and offset");
    }
    check(call("CARDWrite", info, buffer | uncached, 0x2000, 0x2000) == 0,
          "CARDWrite reads the transfer source through the uncached mirror");
    std::memset(rt::guest_ptr(buffer2), 0xCC, 0x400);
    check(call("CARDRead", info, buffer2 | uncached, 0x400, 0x2200) == 0 &&
              std::memcmp(rt::guest_ptr(buffer2), rt::guest_ptr(buffer + 0x200), 0x400) == 0,
          "CARDRead writes the transfer destination through the uncached mirror");
    check(call("CARDRead", info, 0x817FFF00u, 0x200, 0) == -128 &&
              call("CARDWrite", info, 0xC17FF000u, 0x2000, 0x2000) == -128 &&
              rt::peek32(info + 8) == 0x2600,
          "a transfer crossing the end of either MEM1 view fails without advancing the file offset");
    check(mkdd::save_backups(folder).empty(), "a new file's first contents leave nothing to keep");

    // ---- status: the banner, icons and comment
    check(call("CARDGetStatus", 0, 0, stat) == 0 && rt::peek32(stat + 0x20) == 0x6000 && rt::peek32(stat + 0x24) == kSeconds &&
          std::memcmp(rt::guest_ptr(stat + 0x28), "GM4E01", 6) == 0 && rt::peek32(stat + 0x30) == 0xFFFFFFFFu &&
          rt::peek32(stat + 0x3C) == 0xFFFFFFFFu && rt::peek32(stat + 0x68) == 0,
          "a new file's status: its size, time and game, no banner or icons");
    rt::poke8(stat + 0x2E, 1);        // an 8-bit banner
    rt::poke32(stat + 0x30, 0x40);    // pictures from 0x40
    rt::poke16(stat + 0x34, 0x0015);  // three 8-bit icons
    rt::poke16(stat + 0x36, 0x002A);
    rt::poke32(stat + 0x38, 0);       // the comment at the start
    check(call("CARDSetStatus", 0, 0, stat) == 0 && call("CARDGetStatus", 0, 0, stat) == 0, "the status is set and read back");
    check(rt::peek32(stat + 0x3C) == 0x40 && rt::peek32(stat + 0x40) == 0x40 + 3072 && rt::peek32(stat + 0x44) == 0x40 + 3584 &&
          rt::peek32(stat + 0x4C) == 0x40 + 3584 + 2048 && rt::peek32(stat + 0x50) == 0xFFFFFFFFu &&
          rt::peek32(stat + 0x64) == 0x40 + 3584 + 3072 && rt::peek32(stat + 0x68) == 0x40 + 3584 + 3072 + 512,
          "the banner, its palette, the icons and theirs follow one another");
    image = bytes(save);
    check(image[7] == 1 && image[0x31] == 0x15 && image[0x33] == 0x2A && image[0x2F] == 0x40, "the .gci's entry holds the new status");
    rt::poke32(stat + 0x30, 512);
    check(call("CARDSetStatus", 0, 0, stat) == -128, "pictures must start in the first 512 bytes");
    rt::poke32(stat + 0x30, 0xFFFFFFFFu);  // no pictures: the formats read as none, the offsets still follow the entry's
    check(call("CARDSetStatus", 0, 0, stat) == 0 && *rt::guest_ptr(stat + 0x2E) == 0 && rt::peek16(stat + 0x34) == 0 &&
              rt::peek32(stat + 0x3C) == 0 && rt::peek32(stat + 0x40) == 3072 && rt::peek32(stat + 0x68) == 3584 + 3072 + 512,
          "with no icon address the offsets are laid out from the entry's formats, from 0");
    check(call("CARDGetStatus", 0, 0, stat) == 0 && *rt::guest_ptr(stat + 0x2E) == 0 && rt::peek32(stat + 0x3C) == 0 &&
              rt::peek32(stat + 0x44) == 3584 && (rt::peek16(stat + 0x36) == 0),
          "and read back the same way");
    rt::poke8(stat + 0x2E, 1);
    rt::poke32(stat + 0x30, 0x40);
    rt::poke16(stat + 0x34, 0x0015);
    rt::poke16(stat + 0x36, 0x002A);
    check(call("CARDSetStatus", 0, 0, stat) == 0, "the pictures are put back");
    check(call("CARDClose", info) == 0 && rt::peek32(info) == 0xFFFFFFFFu && call("CARDRead", info, buffer2, 0x200, 0) == -128,
          "a closed file's info names no card");
    check(call("CARDFastOpen", 0, 0, info) == 0 && call("CARDFastOpen", 0, 5, info2) == -4 && call("CARDFastOpen", 0, 127, info2) == -128,
          "opening by number: the file, an empty entry, no such entry");

    // ---- the program ending in a save: the change under way is made at once, whole and once
    {
        const std::string sound = bytes(save);
        check(!mkdd::card_saving(0), "between calls the game isn't saving");
        callbacks.clear();
        check(call("CARDReadAsync", info, buffer2, 0x200, 0, cb) == 0 && !mkdd::card_saving(0) && mkdd::card_finish_now() == 0,
              "a read is no save");
        advance(cpu, ms(2));
        callbacks.clear();
        check(call("CARDWriteAsync", info, buffer, 0x2000, 0x2000, cb) == 0 && mkdd::card_saving(0), "a write under way is a save");
        check(mkdd::card_finish_now() == 1 && !mkdd::card_saving(0) && callbacks.empty() && mkdd::card_saving(uint64_t{60} * 1'000'000'000),
              "finished now, its change is made, the game not yet told; the card counts as busy for a while after");
        const std::string made = bytes(save);
        check(made.size() == sound.size() && std::memcmp(made.data() + 64 + 0x2000, rt::guest_ptr(buffer), 0x2000) == 0 && mkdd::card_finish_now() == 0,
              "the file has it, and there is nothing more to finish");
        fs::last_write_time(save, fs::file_time_type::clock::now() - std::chrono::hours(1));
        const auto stamp = fs::last_write_time(save);
        advance(cpu, ms(300));
        check(callbacks.size() == 1 && callbacks[0].fn == cb && callbacks[0].a1 == 0 && fs::last_write_time(save) == stamp,
              "at the card's time the game gets its answer, and the change isn't made twice");
    }

    // ---- the save history: the file as it was before the first change since it was opened
    const std::string before = bytes(save);
    std::memset(rt::guest_ptr(buffer), 0x11, 0x2000);
    check(call("CARDWrite", info, buffer, 0x2000, 0) == 0 && mkdd::save_backups(folder).size() == 1 &&
          bytes(mkdd::save_backups(folder)[0].file) == before, "the first write after opening keeps the old file");
    check(call("CARDWrite", info, buffer, 0x2000, 0x4000) == 0 && call("CARDSetStatus", 0, 0, stat) == 0 &&
          mkdd::save_backups(folder).size() == 1, "the rest of that save adds nothing to the history");
    check(mkdd::save_backups(folder)[0].label.starts_with("Card A: MarioKart Double Dash!! / "), "the history names the card and the file");
    {
        const std::string standing = bytes(save);
        fs::create_directory(tmp_of(save));
        std::memset(rt::guest_ptr(buffer), 0x44, 0x2000);
        const uint32_t previous_offset = rt::peek32(info + 8);
        std::string replaced = standing;
        replaced[8] = 'X';
        std::ofstream(save, std::ios::binary) << replaced;
        std::memset(rt::guest_ptr(buffer2), 0xA5, 0x200);
        check(call("CARDRead", info, buffer2, 0x200, 0) == -5 && *rt::guest_ptr(buffer2) == 0xA5,
              "a mounted read rejects a valid save with a different header before touching guest memory");
        callbacks.clear();
        check(call("CARDWriteAsync", info, buffer, 0x2000, 0, cb) == 0 && mkdd::card_finish_now() == 0 &&
                  bytes(save) == replaced && rt::peek32(info + 8) == previous_offset,
              "a replaced save prevents a stale write and is not counted as a successful shutdown write");
        advance(cpu, ms(300));
        check(callbacks.size() == 1 && callbacks[0].a1 == 0xFFFFFFFBu && call("CARDDelete", 0, name) == -5 && bytes(save) == replaced,
              "the failed write reports I/O failure and a stale delete also leaves the replacement in place");
        std::ofstream(save, std::ios::binary) << standing;
        check(call("CARDWrite", info, buffer, 0x2000, 0) == 0 && bytes(save) != standing && fs::is_directory(tmp_of(save)),
              "a write succeeds without touching an occupied old staging name");
        fs::remove(tmp_of(save));
        fs::permissions(save, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
        std::memset(rt::guest_ptr(buffer), 0x45, 0x2000);
        const bool written = call("CARDWrite", info, buffer, 0x2000, 0) == 0;
        fs::permissions(save, fs::perms::owner_write, fs::perm_options::add);
        check(written && bytes(save).size() == standing.size() && bytes(save)[64] == '\x45',
              "a save made read-only on the computer is written over");
    }

    // ---- safe writes
    const std::string good = bytes(save);
    { std::ofstream cut(tmp_of(save), std::ios::binary); cut << "half a save"; }
    check(call("CARDUnmount", 0) == 0 && call("CARDFreeBlocks", 0, out, out + 4) == -3 && call("CARDUnmount", 0) == -3, "unmounting; then there is no card to ask");
    check(call("CARDMount", 0, buffer, 0) == 0 && bytes(tmp_of(save)) == "half a save" && bytes(save) == good && free_bytes() == 248 * 8192,
          "a legacy temporary file stays untouched and never becomes a playable save");
    fs::remove(tmp_of(save));
    check(call("CARDOpen", 0, name, info) == 0 && rt::peek32(info + 4) == 0, "the file keeps its number across a mount");
    fs::rename(folder / "save-backups", folder / "saved-history");
    { std::ofstream obstruction(folder / "save-backups"); obstruction << "blocked"; }
    std::memset(rt::guest_ptr(buffer), 0x22, 0x2000);
    check(call("CARDWrite", info, buffer, 0x2000, 0) == -5 && bytes(save) == good, "if the old save can't be kept, the write fails and the save stays");
    {
        const std::string said = mkdd::take_card_problem();
        check(said.contains("Not saved") && said.contains("save history") && mkdd::take_card_problem().empty(), "the player is told that nothing was saved, and why");
    }
    fs::remove(folder / "save-backups");
    fs::rename(folder / "saved-history", folder / "save-backups");

    // ---- other games' files
    {
        std::string other(64 + 2 * 8192, '\x33');
        std::memset(other.data(), 0, 64);
        std::memcpy(other.data(), "GZLE01", 6);
        std::memcpy(other.data() + 8, "gczelda", 7);
        other[0x34] = 4, other[0x39] = 2;
        std::ofstream(folder / "card-a" / "public.gci", std::ios::binary) << other;
        std::memcpy(other.data() + 8, "private", 7);
        other[0x34] = 0;
        std::ofstream(folder / "card-a" / "private.gci", std::ios::binary) << other;
        std::ofstream(folder / "card-a" / "broken.gci", std::ios::binary) << "not a card file";
    }
    call("CARDUnmount", 0);
    check(call("CARDMount", 0, buffer, 0) == 0 && free_bytes() == 244 * 8192 && free_files() == 124, "files dropped into the folder are on the card; a malformed one isn't");
    check(mkdd::take_card_problem().contains("broken.gci isn't on the card"), "and the player is told of that one");
    call("CARDUnmount", 0);
    check(call("CARDMount", 0, buffer, 0) == 0 && mkdd::take_card_problem().empty(), "once, not at every look at the card");
    // (new files take the free entries in the order of their host names: private.gci entry 1, public.gci entry 2)
    set(name2, "gczelda");
    check(call("CARDOpen", 0, name2, info2) == -4, "another game's file can't be opened by name");
    check(call("CARDFastOpen", 0, 2, info2) == 0 && call("CARDRead", info2, buffer2, 0x200, 0) == 0 && *rt::guest_ptr(buffer2) == 0x33 &&
          call("CARDGetStatus", 0, 2, stat) == 0, "a public one can be read by number");
    check(call("CARDWrite", info2, buffer, 0x2000, 0) == -10 && call("CARDFastDelete", 0, 2) == -10, "but not written or deleted");
    check(call("CARDFastOpen", 0, 1, info2) == -10 && call("CARDGetStatus", 0, 1, stat) == -10, "a private one can't even be read");

    // ---- renaming and deleting
    set(name2, "Other");
    const std::string renamed_before = bytes(save);
    check(call("CARDRename", 0, name2, name) == -4 && call("CARDRename", 0, name, name2) == 0 && call("CARDOpen", 0, name, info) == -4 &&
          call("CARDOpen", 0, name2, info) == 0 && fs::exists(folder / "card-a" / "GM4E01-Other.gci") && !fs::exists(save),
          "a renamed file answers to its new name, and its host file follows");
    {
        const auto renamed = mkdd::save_backups(folder);
        check(renamed.size() == 2 && std::all_of(renamed.begin(), renamed.end(), [](const auto& b) {
                  return b.label.starts_with("Card A: Other / ");
              }) && bytes(renamed[0].file) == renamed_before,
              "the rename keeps the file as it was, and the save's history goes with it: a restore replaces it, not a copy beside it");
    }
    check(call("CARDCreate", 0, name, 8192, info2) == 0 && call("CARDRename", 0, name2, name) == -7, "renaming onto an existing name: exists");
    check(call("CARDDelete", 0, name) == 0 && call("CARDDelete", 0, name) == -4 && !fs::exists(save), "deleting, once");
    const std::string other_save = bytes(folder / "card-a" / "GM4E01-Other.gci");
    const size_t history = mkdd::save_backups(folder).size();
    check(call("CARDFastDelete", 0, 0) == 0 && free_bytes() == 247 * 8192 && mkdd::save_backups(folder).size() == history + 1,
          "a deleted save goes to the history first");
    std::string error;
    check(mkdd::request_save_restore(folder, mkdd::save_backups(folder)[0].file, error) && mkdd::apply_save_restore(folder, error) &&
          bytes(folder / "card-a" / "GM4E01-Other.gci") == other_save, "and can be restored from it");
    call("CARDUnmount", 0);
    check(call("CARDMount", 0, buffer, 0) == 0 && call("CARDOpen", 0, name2, info) == 0, "the restored save is on the card at the next mount");

    // ---- asynchronous calls: back at once, the result by callback when the card is done
    callbacks.clear();
    t = now;
    check(call("CARDReadAsync", info, buffer2, 0x200, 0x100, cb) == -128 && callbacks.empty(), "a refused call returns its error and never calls back");
    check(call("CARDWriteAsync", info, buffer, 0x2000, 0, cb) == 0 && now == t && callbacks.empty(), "an accepted one returns READY at once");
    check(call("CARDFreeBlocks", 0, out, out + 4) == -1 && call("CARDReadAsync", info, buffer2, 0x200, 0, cb) == -1, "the card is busy meanwhile");
    fs::create_directories(folder / "card-b");
    check(call("CARDProbeEx", 1, out, out + 4) == 0 && call("CARDMountAsync", 1, buffer, detach_cb, cb2) == 0, "a card put in slot B mounts while A writes");
    check(call("CARDProbeEx", 1, out, out + 4) == -1, "a probe as the mount starts: BUSY");
    advance(cpu, ms(2));
    check(call("CARDProbeEx", 1, out, out + 4) == 0 && callbacks.empty(),
          "once the mount has read the card's ID, a probe answers READY while the mount goes on, as the SDK's");
    advance(cpu, ms(297));
    check(callbacks.empty(), "nothing is done before its time");
    advance(cpu, ms(2));
    check(callbacks.size() == 2 && callbacks[0] == Callback{cb, 0, 0, t + ms(300)} && callbacks[1] == Callback{cb2, 1, 0, t + ms(300)},
          "both finish at 300 ms, in the order they began");
    callbacks.clear();
    t = now;
    set(name, "ghost");
    check(call("CARDCreateAsync", 1, name, 5 * 8192, info2, cb2) == 0 && call("CARDReadAsync", info, buffer2, 0x2000, 0, cb) == 0, "a create on B, then a read on A");
    advance(cpu, ms(400));
    check(callbacks.size() == 2 && callbacks[0] == Callback{cb, 0, 0, t + ms(6)} && callbacks[1] == Callback{cb2, 1, 0, t + ms(300)},
          "the short read finishes first");
    check(*rt::guest_ptr(buffer2) == 0x22, "the read's data is there");
    callbacks.clear();
    check(call("CARDCheckExAsync", 1, out, cb) == 0 && callbacks.empty(), "a check with nothing to repair still answers by callback");
    advance(cpu, 1);
    check(callbacks.size() == 1 && callbacks[0].a0 == 1 && callbacks[0].a1 == 0 && rt::peek32(out) == 0, "at the next chance");

    {   // A save that can't be swapped in (a folder stands in its place): the old one stays, and the player is told.
        (void)mkdd::take_card_problem();
        const fs::path open_one = folder / "card-a" / "GM4E01-Other.gci";  // (what `info` has open)
        const std::string stood = bytes(open_one);
        const fs::path aside = folder / "aside.gci";
        fs::rename(open_one, aside);
        fs::create_directory(open_one);
        std::memset(rt::guest_ptr(buffer), 0x55, 0x2000);
        const int32_t r = call("CARDWrite", info, buffer, 0x2000, 0);
        fs::remove(open_one);
        fs::rename(aside, open_one);
        const std::string said = mkdd::take_card_problem();
        check(r == -5 && !stood.empty() && bytes(open_one) == stood && said.contains("Not saved") && said.contains("GM4E01-Other.gci"),
              "a save that can't be written is said with its name, the one before it kept");
        std::memset(rt::guest_ptr(buffer), 0x22, 0x2000);
        check(call("CARDWrite", info, buffer, 0x2000, 0) == 0 && mkdd::take_card_problem().empty(), "and with the way free again the game saves without a word");
        // One cut short under the game (a sync program, a bad disk): not written over as if it were whole.
        const std::string whole = bytes(open_one);
        fs::resize_file(open_one, 64 + 4096);
        const int32_t cut = call("CARDWrite", info, buffer, 0x2000, 0);
        check(cut == -5 && fs::file_size(open_one) == 64 + 4096 && mkdd::take_card_problem().contains("isn't whole any more"), "a save cut short meanwhile is said, and left as it is");
        mkdd::set_card_words([](const char* text) { return std::strncmp(text, "Not saved", 9) ? text : "Nicht gespeichert: {0} {2}"; });
        (void)call("CARDWrite", info, buffer, 0x2000, 0);
        check(mkdd::take_card_problem() == "Nicht gespeichert: GM4E01-Other.gci " + qilin::utf8_path(mkdd::card_folder(0)), "and in the player's language");
        mkdd::set_card_words(nullptr);
        std::ofstream(open_one, std::ios::binary) << whole;
    }

    // ---- a card pulled out while it writes: NOCARD, and the file as it was
    const fs::path ghost = folder / "card-b" / "GM4E01-ghost.gci", ghost_out = folder / "card-b-out" / "GM4E01-ghost.gci";
    const std::string ghost_before = bytes(ghost);
    const size_t history_before = mkdd::save_backups(folder).size();
    std::memset(rt::guest_ptr(buffer), 0x44, 0x2000);
    callbacks.clear();
    t = now;
    check(call("CARDWriteAsync", info2, buffer, 0x2000, 0, cb) == 0, "a write to card B begins");
    advance(cpu, ms(100));
    fs::rename(folder / "card-b", folder / "card-b-out");
    advance(cpu, ms(300));
    check(callbacks.size() == 2 && callbacks[0] == Callback{cb, 1, 0xFFFFFFFDu, t + ms(300)} &&
              callbacks[1] == Callback{detach_cb, 1, 0xFFFFFFFDu, t + ms(300)},
          "pulled out 100 ms into it: the write's callback says NOCARD, then the detach callback");
    check(bytes(ghost_out) == ghost_before && !fs::exists(tmp_of(ghost_out)) && mkdd::save_backups(folder).size() == history_before,
          "the card holds the file as it was, and the history has nothing new");
    fs::rename(folder / "card-b-out", folder / "card-b");
    check(call("CARDFreeBlocks", 1, out, out + 4) == -3 && call("CARDMount", 1, buffer, detach_cb) == 0 && call("CARDFastOpen", 1, 0, info2) == 0 &&
              call("CARDRead", info2, buffer2, 0x200, 0) == 0 && *rt::guest_ptr(buffer2) == 0xFF,
          "put back, the card must be mounted again; the file reads as before the write");
    {
        callbacks.clear();
        uint8_t* const output = rt::guest_ptr(buffer2);
        std::memset(output, 0xCC, 0x200);
        const uint32_t previous_offset = rt::peek32(info2 + 8);
        check(call("CARDReadAsync", info2, buffer2, 0x200, 0x200, cb) == 0,
              "an asynchronous read of the inserted card starts");
        fs::rename(folder / "card-b", folder / "card-b-out");
        advance(cpu, ms(2));
        check(callbacks.size() == 2 && callbacks[0].fn == cb && callbacks[0].a1 == 0xFFFFFFFDu &&
                  callbacks[1].fn == detach_cb && rt::peek32(info2 + 8) == previous_offset &&
                  std::all_of(output, output + 0x200, [](uint8_t value) { return value == 0xCC; }),
              "pulling a card mid-read reports NOCARD without publishing data or advancing the offset");
        fs::rename(folder / "card-b-out", folder / "card-b");
        check(call("CARDMount", 1, buffer, detach_cb) == 0, "the card can mount again after an interrupted read");
    }
#if defined(_WIN32)
    _putenv_s("MKDD_CARD_PULL_AT", "1");
#else
    setenv("MKDD_CARD_PULL_AT", "1", 1);
#endif
    call("CARDInit");  // (the hook counts the writes from here)
    const fs::path other = folder / "card-a" / "GM4E01-Other.gci", other_out = folder / "card-a.pulled" / "GM4E01-Other.gci";
    const std::string other_before = bytes(other);
    std::memset(rt::guest_ptr(buffer), 0x55, 0x2000);
    callbacks.clear();
    t = now;
    check(call("CARDWrite", info, buffer, 0x2000, 0x2000) == -3 && now - t == ms(300),
          "MKDD_CARD_PULL_AT=1: card A pulled out halfway through a synchronous write, which says NOCARD when its time is over");
    check(bytes(other_out) == other_before && !fs::exists(tmp_of(other_out)) && callbacks.empty() &&
              call("CARDProbeEx", 0, out, out + 4) == -3,
          "the file is as it was; no detach callback (none was given); the slot is empty");
    fs::rename(folder / "card-a.pulled", folder / "card-a");
    check(call("CARDMount", 0, buffer, 0) == 0 && call("CARDOpen", 0, name2, info) == 0 && call("CARDRead", info, buffer2, 0x2000, 0x2000) == 0 &&
              std::memcmp(rt::guest_ptr(buffer2), other_before.data() + 64 + 0x2000, 0x2000) == 0,
          "put back and mounted: the old contents");
    const size_t kept = mkdd::save_backups(folder).size();
    fs::create_directory(other_out.parent_path());
    std::ofstream(other_out, std::ios::binary) << "previously pulled save";
    call("CARDInit");
    check(call("CARDWrite", info, buffer2, 0x2000, 0x2000) == 0 && bytes(other_out) == "previously pulled save" &&
              bytes(other) == other_before,
          "the simulated pull preserves an earlier pulled card when its parking path is occupied");
    fs::remove(other_out);
    fs::remove(other_out.parent_path());
#if defined(_WIN32)
    _putenv_s("MKDD_CARD_PULL_AT", "1:1");
#else
    setenv("MKDD_CARD_PULL_AT", "1:1", 1);
#endif
    call("CARDInit");
    const auto live_a = other.parent_path();
    check(call("CARDWrite", info, buffer2, 0x2000, 0x2000) == -3 && bytes(other_out) == other_before,
          "the delayed reinsert fixture parks the original card");
    fs::create_directory(live_a);
    advance(cpu, ms(1100));
    check(fs::is_empty(live_a) && bytes(other_out) == other_before,
          "a scheduled reinsert leaves a newly inserted card and the pulled save intact");
    fs::remove(live_a);
    fs::rename(other_out.parent_path(), live_a);
    check(call("CARDMount", 0, buffer, 0) == 0, "the parked original card can still be reinserted");

    // ---- a card pulled out; a card formatted
    callbacks.clear();
    fs::remove_all(folder / "card-b");
    t = now;
    check(call("CARDFreeBlocks", 1, out, out + 4) == -3, "a card pulled out is gone for the next call");
    advance(cpu, 1);
    check(callbacks.size() == 1 && callbacks[0] == Callback{detach_cb, 1, 0xFFFFFFFDu, t}, "and its detach callback says so");
    // A second copy of a save, which the scan leaves out: formatting removes it too (into the history).
    const auto format_duplicate = folder / "card-a" / "GM4E01-Other copy.gci";
    fs::copy_file(other, format_duplicate);
#if defined(_WIN32)
    const HANDLE held_duplicate = CreateFileW(format_duplicate.c_str(), GENERIC_READ, 0,
                                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(held_duplicate != INVALID_HANDLE_VALUE, "lock an unmounted save before formatting");
    if (held_duplicate != INVALID_HANDLE_VALUE) {
        check(call("CARDFormat", 0) == -5 && bytes(other) == other_before &&
                  fs::exists(folder / "card-a" / "public.gci"),
              "format leaves mounted saves intact while an unmounted save is unreadable");
        CloseHandle(held_duplicate);
    }
#endif
    const auto blocked_history = folder / "save-backups" / "card-a" / "GM4E01-Other copy.gci.history";
    std::ofstream(blocked_history) << "blocked backup";
    check(call("CARDFormat", 0) == -5 && bytes(format_duplicate) == other_before && bytes(other) == other_before &&
              fs::exists(folder / "card-a" / "public.gci") && call("CARDOpen", 0, name2, info) == 0,
          "format refuses to erase any save when a backup cannot be made");
    fs::remove(blocked_history);
    t = now;
    check(call("CARDFormat", 0) == 0 && now - t == ms(750) && free_bytes() == 251 * 8192 && free_files() == 127 &&
          !fs::exists(folder / "card-a" / "public.gci"), "formatting empties the card");
    check(mkdd::save_backups(folder).size() == kept + 4 && fs::exists(folder / "card-a" / "broken.gci"),
          "each file it held is in the history; what wasn't a card file is left alone");
    check(!fs::exists(folder / "card-a" / "GM4E01-Other copy.gci"), "a copy the scan left out is formatted away too, not back at the next mount");

    // ---- two copies of one save (a download beside the game's own): the game's is the one on the card
    {
        std::string save_file(64 + 8192, '\x11');
        std::memset(save_file.data(), 0, 64);
        std::memcpy(save_file.data(), "GM4E01", 6);
        std::memcpy(save_file.data() + 8, "Copied", 6);
        save_file[0x34] = 4, save_file[0x39] = 1;
        std::ofstream(folder / "card-a" / "GM4E01-Copied.gci", std::ios::binary) << save_file;
        save_file[64] = '\x22';
        std::ofstream(folder / "card-a" / "Copied (download).gci", std::ios::binary) << save_file;
    }
    call("CARDUnmount", 0);
    set(name2, "Copied");
    check(call("CARDMount", 0, buffer, 0) == 0 && free_bytes() == 250 * 8192 && free_files() == 126 && call("CARDOpen", 0, name2, info) == 0 &&
              call("CARDRead", info, buffer2, 0x200, 0) == 0 && *rt::guest_ptr(buffer2) == 0x11,
          "a second file of the same name is left out, and the one under the game's own name is kept");
    check(call("CARDDelete", 0, name2) == 0 && call("CARDOpen", 0, name2, info) == -4 && fs::exists(folder / "card-a" / "Copied (download).gci"),
          "deleting the save deletes it once; the copy left out stays in the folder");

    // ---- one save for every region (builds.hpp's card_game_codes): another region's release's
    // file is this game's when the disc's own region has none; the disc's own is preferred.
    {
        const auto put = [&](const char* game, const char* file, const char* host, char fill) {
            std::string save_file(64 + 8192, fill);
            std::memset(save_file.data(), 0, 64);
            std::memcpy(save_file.data(), game, 6);
            std::memcpy(save_file.data() + 8, file, std::strlen(file));
            save_file[0x34] = 4, save_file[0x39] = 1;
            std::ofstream(folder / "card-a" / host, std::ios::binary) << save_file;
        };
        put("GM4P01", "Region", "GM4P01-Region.gci", '\x33');
        put("GALE01", "Foreign", "GALE01-Foreign.gci", '\x55');
        call("CARDUnmount", 0);
        set(name2, "Region");
        check(call("CARDMount", 0, buffer, 0) == 0 && call("CARDOpen", 0, name2, info) == 0 && call("CARDRead", info, buffer2, 0x200, 0) == 0 &&
                  *rt::guest_ptr(buffer2) == 0x33,
              "the European release's save opens on the USA release");
        const uint32_t no = rt::peek32(info + 4);
        check(call("CARDGetStatus", 0, no, stat) == 0 && std::memcmp(rt::guest_ptr(stat + 0x28), "GM4E01", 6) == 0,
              "and reads as the running disc's own");
        set(name2, "Foreign");
        check(call("CARDOpen", 0, name2, info) == -4, "another game's file isn't this game's");
        put("GM4E01", "Region", "GM4E01-Region.gci", '\x44');
        call("CARDUnmount", 0);
        set(name2, "Region");
        check(call("CARDMount", 0, buffer, 0) == 0 && call("CARDOpen", 0, name2, info) == 0 && call("CARDRead", info, buffer2, 0x200, 0) == 0 &&
                  *rt::guest_ptr(buffer2) == 0x44,
              "with both regions' saves on the card, the disc's own region's is the one opened");
        check(call("CARDDelete", 0, name2) == 0 && call("CARDOpen", 0, name2, info) == 0 && call("CARDRead", info, buffer2, 0x200, 0) == 0 &&
                  *rt::guest_ptr(buffer2) == 0x33 && call("CARDDelete", 0, name2) == 0,
              "deleting it leaves the other region's, deleted in turn");
        set(name2, "Copied");
    }

    {
        const auto put = [&](const fs::path& path, std::string_view label, uint8_t blocks, char fill, char padding = 0) {
            std::string gci_image(64 + blocks * 8192, fill);
            std::memset(gci_image.data(), 0, 64);
            std::memcpy(gci_image.data(), "GM4E01", 6);
            std::memcpy(gci_image.data() + 8, label.data(), label.size());
            if (label.size() < 31) gci_image[9 + label.size()] = padding;  // byte after the terminator
            gci_image[0x34] = 4;
            gci_image[0x39] = blocks;
            std::ofstream output(path, std::ios::binary);
            output.write(gci_image.data(), static_cast<std::streamsize>(gci_image.size()));
            output.close();
            return output.good();
        };
        const fs::path padded = folder / "card-a" / "GM4E01-Loose.gci";
        const fs::path duplicate = folder / "card-a" / "Loose archive.gci";
        call("CARDUnmount", 0);
        check(put(padded, "Loose", 1, '\x36', '\x7E'), "the fixture writes a GCI with a nonzero filename padding byte");
        call("CARDMount", 0, buffer, 0);
        set(name, "Loose");
        check(call("CARDOpen", 0, name, info) == 0 && call("CARDRead", info, buffer2, 0x200, 0) == 0 &&
                  *rt::guest_ptr(buffer2) == 0x36, "CARDOpen ignores bytes after the card filename terminator");
        const auto before_duplicate = free_bytes();
        call("CARDUnmount", 0);
        check(put(duplicate, "Loose", 1, '\x72'), "the fixture writes a second copy with different filename padding");
        call("CARDMount", 0, buffer, 0);
        check(free_bytes() == before_duplicate, "copies of the same card filename occupy one entry despite different padding");

        const fs::path replaced = folder / "card-a" / "Restored.gci";
        call("CARDUnmount", 0);
        check(put(replaced, "Before", 1, '\x42'), "the pre-restore GCI is written");
        call("CARDMount", 0, buffer, 0);
        set(name, "Before");
        check(call("CARDOpen", 0, name, info) == 0, "the card opens the original file before restore");
        const auto file_no = rt::peek32(info + 4);
        const auto before_restore = free_bytes();
        call("CARDUnmount", 0);
        check(put(replaced, "After", 2, '\x61'), "the restored GCI is written at the same host path");
        call("CARDMount", 0, buffer, 0);
        check(free_bytes() == before_restore - 8192, "remounting an externally restored file refreshes its block count");
        check(call("CARDOpen", 0, name, info) == -4, "remounting forgets the old card filename at the restored path");
        set(name, "After");
        check(call("CARDOpen", 0, name, info) == 0 && rt::peek32(info + 4) == file_no && rt::peek32(info + 12) == 16384 &&
                  call("CARDRead", info, buffer2, 0x200, 8192) == 0 && *rt::guest_ptr(buffer2) == 0x61,
              "the restored header and new data are visible with the same directory number");

        check(call("CARDFastOpen", 0, file_no, info) == 0 && call("CARDFastOpen", 0, 126, info) == -4 &&
                  rt::peek32(info) == 0xFFFFFFFFu, "a failed CARDFastOpen clears a previously open handle");
        set(name, "Missing");
        check(call("CARDFastOpen", 0, file_no, info) == 0 && call("CARDOpen", 0, name, info) == -4 &&
                  rt::peek32(info) == 0xFFFFFFFFu, "a failed CARDOpen clears a previously open handle");
        call("CARDUnmount", 0);
        std::ofstream(replaced, std::ios::binary) << "truncated header";
        call("CARDMount", 0, buffer, 0);
        check(call("CARDFastOpen", 0, file_no, info) == -4 && fs::exists(replaced),
              "a damaged replacement is left on disk and no longer presented as a valid card file");

        const std::string max_name(32, 'X');
        set(name, max_name.c_str());
        check(call("CARDCreate", 0, name, 8192, info) == 0, "a full 32-byte card filename can be created");
        set(name, (max_name + 'Y').c_str());
        check(call("CARDOpen", 0, name, info) == -4, "a 33-byte lookup cannot open an existing 32-byte filename");
        check(call("CARDDelete", 0, name) == -4, "a 33-byte delete cannot remove an existing 32-byte filename");
        set(name, max_name.c_str());
        check(call("CARDOpen", 0, name, info) == 0 && call("CARDDelete", 0, name) == 0,
              "the exact 32-byte filename remains accessible after a longer lookup");
    }

    // ---- other card managers' saves dropped into the folder: a .gcs (a 0x110-byte header) and a
    // MaxDrive .sav (a 0x80-byte header, its entry's two-byte fields swapped) are made .gci files as the
    // card is mounted, the originals kept; one whose size doesn't add up is left as it is, and said.
    {
        const auto gci_of = [](const char* save_name, char fill) {
            std::string file(64 + 8192, fill);
            std::memset(file.data(), 0, 64);
            std::memcpy(file.data(), "GM4E01", 6);
            file[0x06] = '\xFF', file[0x07] = 2;  // (a 16-bit banner: where a .sav's swap shows)
            std::memcpy(file.data() + 8, save_name, std::strlen(save_name));
            file[0x2C] = 0, file[0x2D] = 0, file[0x2E] = 0x12, file[0x2F] = 0x34;  // icon address 0x1234
            file[0x34] = 4, file[0x39] = 1;
            std::memset(file.data() + 0x3C, 0xFF, 4);
            return file;
        };
        const fs::path card = folder / "card-a";
        const std::string gcs_save = gci_of("FromGcs", '\x31'), sav_save = gci_of("FromSav", '\x32');
        std::string sav_entry = sav_save.substr(0, 64);
        std::swap(sav_entry[0x06], sav_entry[0x07]);
        for (size_t at = 0x2C; at < 64; at += 2) std::swap(sav_entry[at], sav_entry[at + 1]);
        std::ofstream(card / "dropped.gcs", std::ios::binary) << std::string(0x110, 'G') << gcs_save;
        std::ofstream(card / "dropped.SAV", std::ios::binary) << "DATELGC_SAVE" << std::string(0x80 - 12, '\0') << sav_entry << sav_save.substr(64);
        std::ofstream(card / "short.gcs", std::ios::binary) << std::string(0x110, 'G') << gcs_save.substr(0, 64 + 4096);
        call("CARDUnmount", 0);
        (void)mkdd::take_card_problem();
        set(name2, "FromGcs");
        check(call("CARDMount", 0, buffer, 0) == 0 && call("CARDOpen", 0, name2, info2) == 0 && call("CARDRead", info2, buffer2, 0x200, 0) == 0 && *rt::guest_ptr(buffer2) == 0x31,
              "a .gcs dropped into the folder is on the card at the next mount");
        check(bytes(card / "GM4E01-FromGcs.gci") == gcs_save && fs::exists(card / "dropped.gcs.imported") && !fs::exists(card / "dropped.gcs"),
              "as the .gci it holds, the original kept under another name");
        set(name2, "FromSav");
        check(call("CARDOpen", 0, name2, info2) == 0 && call("CARDRead", info2, buffer2, 0x200, 0) == 0 && *rt::guest_ptr(buffer2) == 0x32 &&
                  bytes(card / "GM4E01-FromSav.gci") == sav_save && fs::exists(card / "dropped.SAV.imported"),
              "a .sav's entry is put back in the card's byte order");
        check(fs::exists(card / "short.gcs"), "one cut short is left as it is");
        const std::string told = mkdd::take_card_problem();
        check(told.contains("dropped.gcs is now on the card") && told.contains("dropped.SAV is now on the card") && told.contains("short.gcs isn't on the card"),
              "and the player is told which are on the card and which isn't");
        fs::remove(card / "short.gcs");
        {   // One more save than the card has room for.
            std::string big = gci_of("TooBig", '\x34');
            big.resize(64 + 250 * 8192, '\x34');
            big[0x39] = '\xFA';
            std::ofstream(card / "zz-too-big.gci", std::ios::binary) << big;
            call("CARDUnmount", 0);
            check(call("CARDMount", 0, buffer, 0) == 0 && mkdd::take_card_problem().contains("zz-too-big.gci isn't on the card: the card is full"),
                  "a save that doesn't fit on the card is said, with what to do");
            fs::remove(card / "zz-too-big.gci");
            call("CARDUnmount", 0);
            check(call("CARDMount", 0, buffer, 0) == 0, "and the card is as it was without it");
        }

        const auto dropped = card / "crowded.gcs";
        const std::string crowded = std::string(0x110, 'G') + gci_of("Crowded", '\x25');
        std::ofstream(dropped, std::ios::binary) << crowded;
        const auto archived = [&](unsigned n) {
            return card / (n == 1 ? std::string("crowded.gcs.imported") : "crowded.gcs.imported-" + std::to_string(n));
        };
        for (unsigned n = 1; n < 1000; ++n) std::ofstream(archived(n), std::ios::binary) << "previous import";
        call("CARDUnmount", 0);
        check(call("CARDMount", 0, buffer, 0) == 0 && bytes(dropped) == crowded &&
                  bytes(archived(999)) == "previous import" && bytes(card / "GM4E01-Crowded.gci") == gci_of("Crowded", '\x25'),
              "a dropped save remains playable even when all archive names are taken");
        fs::remove(archived(999));
        call("CARDUnmount", 0);
        check(call("CARDMount", 0, buffer, 0) == 0 && !fs::exists(dropped) && bytes(archived(999)) == crowded &&
                  bytes(card / "GM4E01-Crowded.gci") == gci_of("Crowded", '\x25'),
              "the dropped save imports once an archive name becomes free");
        for (unsigned n = 1; n < 1000; ++n) fs::remove(archived(n));
        fs::remove(card / "GM4E01-Crowded.gci");

        // ---- the settings menu's card manager: the saves listed, exported, imported back, deleted
        const std::vector<mkdd::CardSave> saves = mkdd::card_saves(0);
        const auto listed = std::find_if(saves.begin(), saves.end(), [](const mkdd::CardSave& s) { return s.name == "FromGcs"; });
        check(listed != saves.end() && listed->blocks == 1 && listed->this_game && listed->game == "GM4E01",
              "the manager lists a save with its blocks and game");
        fs::path exported;
        std::string said;
        check(mkdd::card_export(card / "GM4E01-FromGcs.gci", folder / "exports", exported, error) && bytes(exported) == gcs_save,
              "a save is exported as its .gci");
        fs::path again;
        check(mkdd::card_export(card / "GM4E01-FromGcs.gci", folder / "exports", again, error) && again != exported && bytes(exported) == gcs_save,
              "a second export takes a name of its own, not the first's");
        const auto too_large = folder / "large.gci";
        std::string large = gci_of("Large", '\x23');
        large[0x39] = char(mkdd::kCardBlocks + 1);
        large.resize(64 + size_t(mkdd::kCardBlocks + 1) * mkdd::kCardSectorSize);
        std::ofstream(too_large, std::ios::binary) << large;
        check(!mkdd::card_export(too_large, folder / "exports", again, error) &&
                  !fs::exists(folder / "exports" / "large.gci"),
              "an oversized GCI cannot produce an unusable export");
        set(name2, "FromGcs");
        check(!mkdd::card_import(0, exported, false, said, error) && error.find("already") != std::string::npos,
              "importing a save of a name the card has is refused");
        mkdd::set_card_words([](const char* text) { return std::strstr(text, "of that name already") ? "gibt es schon: {0}" : text; });
        check(!mkdd::card_import(0, exported, false, said, error) && error == "gibt es schon: GM4E01-FromGcs.gci", "and said in the player's language");
        mkdd::set_card_words(nullptr);
        std::string newer = gcs_save;
        newer[64] = '\x41';
        std::ofstream(exported, std::ios::binary | std::ios::trunc) << newer;
        check(mkdd::card_import(0, exported, true, said, error) && bytes(card / "GM4E01-FromGcs.gci") == newer &&
                  call("CARDOpen", 0, name2, info2) == 0,
              "with replace it is written over, the card mounted seeing the change at once");
        bool kept_copy = false;
        for (const auto& b : mkdd::save_backups(folder)) kept_copy = kept_copy || bytes(b.file) == gcs_save;
        check(kept_copy, "and the save it replaced is in the history");
        check(mkdd::card_delete(0, card / "GM4E01-FromSav.gci", error) && !fs::exists(card / "GM4E01-FromSav.gci"), "a save is deleted");
        set(name2, "FromSav");
        kept_copy = false;
        for (const auto& b : mkdd::save_backups(folder)) kept_copy = kept_copy || (bytes(b.file) == sav_save && b.label.find("no longer on the card") != std::string::npos);
        check(call("CARDOpen", 0, name2, info2) == -4 && kept_copy, "gone from the mounted card, kept in the history, which says so");
        check(!mkdd::card_import(0, folder / "exports" / "nothing.txt", false, said, error), "only .gci, .gcs and .sav are imported");

        const auto verify_occupied = [&](const fs::path& path, const auto& operation) {
            std::error_code ec;
            fs::create_symlink(folder / "missing.gci", path, ec);
            const bool link = !ec;
            if (!link) std::ofstream(path, std::ios::binary) << "existing file";
            const bool saved = operation();
            const bool path_preserved = link ? fs::is_symlink(fs::symlink_status(path)) : bytes(path) == "existing file";
            fs::remove(path);
            return saved && path_preserved;
        };
        const auto created = card / "GM4E01-NameTaken.gci";
        set(name2, "NameTaken");
        check(verify_occupied(created, [&] {
                  return call("CARDCreate", 0, name2, 8192, info2) == 0 && fs::exists(card / "GM4E01-NameTaken~2.gci");
              }), "a gameplay save uses a new name without replacing an occupied path");
        const auto imported = card / "GM4E01-ImportTaken.gci";
        const auto extra = folder / "import-me.gci";
        const std::string import_data = gci_of("ImportTaken", '\x27');
        std::ofstream(extra, std::ios::binary) << import_data;
        check(verify_occupied(imported, [&] {
                  return mkdd::card_import(0, extra, false, said, error) && bytes(card / "GM4E01-ImportTaken~2.gci") == import_data;
              }), "an imported save uses a new name without replacing an occupied path");
        set(name2, "NameTaken");
        set(name, "RenameTaken");
        const auto renamed_path = card / "GM4E01-RenameTaken.gci";
        check(verify_occupied(renamed_path, [&] {
                  return call("CARDRename", 0, name2, name) == 0 && call("CARDOpen", 0, name, info2) == 0 &&
                         fs::is_regular_file(card / "GM4E01-NameTaken~2.gci");
              }), "a rename preserves an occupied host path while the save takes its new in-game name");

        // ---- card B out and in from the menu: its folder kept aside meanwhile
        fs::create_directories(folder / "card-b");
        std::ofstream(folder / "card-b" / "GM4E01-OnB.gci", std::ios::binary) << gci_of("OnB", '\x33');
        std::ofstream(folder / "card-b" / "GM4E01-Gone.gci", std::ios::binary) << gci_of("Gone", '\x34');
        check(mkdd::card_delete(1, folder / "card-b" / "GM4E01-Gone.gci", error), "a save on card B is deleted");
        fs::path b_backup;
        for (const auto& b : mkdd::save_backups(folder))
            if (b.label.starts_with("Card B: Gone")) b_backup = b.file;
        check(mkdd::set_card_inserted(1, false, error) && !mkdd::card_present(1) && fs::exists(folder / "card-b.removed" / "GM4E01-OnB.gci"),
              "card B taken out: its folder is set aside");
        check(!b_backup.empty() && !mkdd::request_save_restore(folder, b_backup, error) && error.find("isn't in") != std::string::npos &&
                  !fs::exists(folder / "card-b"),
              "a card B save isn't restored onto a new, empty card B while it is out");
        check(mkdd::set_card_inserted(1, true, error) && mkdd::card_present(1) && mkdd::card_saves(1).size() == 1, "and back in with its save");
        check(mkdd::request_save_restore(folder, b_backup, error), "then it can be restored");
        check(!mkdd::set_card_inserted(0, false, error), "slot A always holds a card");
        fs::remove(folder / "restore-save.txt");
        fs::rename(folder / "card-b", folder / "card-b-away");
        std::ofstream(folder / "card-b.removed", std::ios::binary) << "not a card directory";
        check(!mkdd::set_card_inserted(1, true, error) && !fs::exists(folder / "card-b") &&
                  bytes(folder / "card-b.removed") == "not a card directory",
              "an unusable ejected-card path never creates an empty card in its place");
        fs::remove(folder / "card-b.removed");
        std::error_code insert_link_error;
        fs::create_directory_symlink(folder / "card-b-away", folder / "card-b.removed", insert_link_error);
        if (!insert_link_error) {
            check(!mkdd::set_card_inserted(1, true, error) && !fs::exists(folder / "card-b") &&
                      fs::is_symlink(fs::symlink_status(folder / "card-b.removed")),
                  "inserting card B refuses a linked ejection marker even when its target is a directory");
            fs::remove(folder / "card-b.removed");
        }
        check(mkdd::set_card_inserted(1, true, error) && mkdd::card_saves(1).empty(),
              "putting in a new blank card still works with no ejected card");
        const auto live_b = folder / "card-b";
        std::error_code link_error;
        fs::create_directory_symlink(folder / "missing-card", folder / "card-b.removed", link_error);
        if (!link_error) {
            check(!mkdd::set_card_inserted(1, false, error) && mkdd::card_present(1) &&
                      fs::is_symlink(fs::symlink_status(folder / "card-b.removed")),
                  "ejecting a card preserves a dangling entry already using the ejected card name");
            fs::remove(folder / "card-b.removed");
        }
        std::string big = gci_of("Big", '\x41');
        big[0x39] = char(mkdd::kCardBlocks - 1);
        big.resize(64 + size_t(mkdd::kCardBlocks - 1) * mkdd::kCardSectorSize);
        std::ofstream(live_b / "GM4E01-Big.gci", std::ios::binary) << big;
        std::ofstream(live_b / "copy-of-big.gci", std::ios::binary) << big;
        std::ofstream(live_b / "oversized.gci", std::ios::binary) << large;
        std::vector<std::string> b_problems;
        check(mkdd::card_saves(1, &b_problems).size() == 2 && b_problems.size() == 1 &&
                  b_problems.front().find("more than a whole card") != std::string::npos,
              "the manager reports a save bigger than a card without treating it as usable");
        set(name2, "ImportTaken");
        check(mkdd::card_blocks_used(1) == mkdd::kCardBlocks - 1 &&
                  mkdd::card_import(1, extra, false, said, error) &&
                  call("CARDMount", 1, buffer, 0) == 0 && call("CARDOpen", 1, name2, info2) == 0,
              "a duplicate does not fill the last available block or prevent a new import");
    }

#if !defined(_WIN32)
    // ---- a card folder that can't be listed (its permissions changed, a network share's hiccup): the
    // saves stay as last seen, rather than the card reading as empty and the game offering a new save.
    // (Not as root, whom permissions don't stop.)
    if (geteuid() != 0) {
        set(name2, "Copied");
        call("CARDUnmount", 0);
        check(call("CARDMount", 0, buffer, 0) == 0 && call("CARDOpen", 0, name2, info) == 0, "mounted again: the copy left out is now the save");
        call("CARDUnmount", 0);
        fs::permissions(folder / "card-a", fs::perms::none);
        const bool mounted = call("CARDMount", 0, buffer, 0) == 0, opened = call("CARDOpen", 0, name2, info) == 0;
        fs::permissions(folder / "card-a", fs::perms::owner_all);
        check(mounted && opened, "a card folder that can't be listed keeps the saves it was last seen with");
    }
#endif

    // ---- the changes made on a thread of their own, as in play (card.hpp's g_card_off_thread)
    {
        mkdd::g_card_off_thread = true;
        set(name2, "OffThread");
        call("CARDUnmount", 0);
        const bool mounted = call("CARDMount", 0, buffer, 0) == 0;
        const uint64_t began = now;
        const int32_t made = call("CARDCreate", 0, name2, 8192, info);
        const fs::path file = folder / "card-a" / "GM4E01-OffThread.gci";
        check(mounted && made == 0 && now - began >= ms(300) && fs::exists(file), "off the game's thread: a call that waits ends once its file is there");
        std::memset(rt::guest_ptr(buffer), 0x5A, 8192);
        callbacks.clear();
        const int32_t started = call("CARDWriteAsync", info, buffer, 8192, 0, cb);
        advance(cpu, ms(300));
        const bool still_busy = !callbacks.empty() || call("CARDOpen", 0, name2, info2) == -1;
        for (int tries = 0; callbacks.empty() && tries < 4000; ++tries) {
            advance(cpu, ms(1));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const std::string written = bytes(file);
        check(started == 0 && still_busy && callbacks.size() == 1 && callbacks[0].fn == cb && callbacks[0].a1 == 0 && written.size() == 64 + 8192 &&
                  written.find_first_not_of('\x5A', 64) == std::string::npos,
              "an asynchronous one keeps the card busy until its file is written, then calls back");
        // A read and a mount look at the files there too: the bytes come, a card whose file has gone says so,
        // and one pulled out meanwhile is no card.
        std::memset(rt::guest_ptr(buffer2), 0, 0x400);
        const uint64_t read_began = now;
        const int32_t read = call("CARDRead", info, buffer2, 0x200, 0x200);
        check(read == 0 && now - read_began >= ms(1) && *rt::guest_ptr(buffer2) == 0x5A && *rt::guest_ptr(buffer2 + 0x1FF) == 0x5A &&
                  *rt::guest_ptr(buffer2 + 0x200) == 0,
              "a read off the game's thread fills the buffer, and only it");
        const fs::path aside = folder / "aside.gci";
        fs::rename(file, aside);
        check(call("CARDRead", info, buffer2, 0x200, 0) == -5, "a file that has gone: an I/O error");
        check(mkdd::take_card_problem().contains("A save can't be read"), "and the player is told");
        fs::rename(aside, file);
        const auto probed = [&](int32_t wanted) {
            int32_t r = 1;
            for (int tries = 0; tries < 2000 && r != wanted; ++tries) {
                r = call("CARDProbeEx", 0, out, out + 4);
                advance(cpu, ms(1));
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return r == wanted;
        };
        call("CARDUnmount", 0);
        fs::rename(folder / "card-a", folder / "card-gone");
        check(probed(-3) && call("CARDMount", 0, buffer, 0) == -3, "a card pulled out: the probe says so a moment later, and it can't be mounted");
        fs::rename(folder / "card-gone", folder / "card-a");
        check(probed(0) && call("CARDMount", 0, buffer, 0) == 0 && call("CARDOpen", 0, name2, info) == 0, "put back, it mounts with its save");
        call("CARDWriteAsync", info, buffer, 8192, 0, cb);
        check(mkdd::card_finish_now() == 1 && !mkdd::card_saving(0), "a change asked to be made now is made");
        callbacks.clear();
        advance(cpu, ms(400));
        check(callbacks.size() == 1 && callbacks[0].a1 == 0 && call("CARDDelete", 0, name2) == 0 && !fs::exists(file), "and its call ends in its own time");
        mkdd::g_card_off_thread = false;
    }

    // On the game's thread, then as in play: the card's files looked at on a thread of their own.
    for (const bool off_thread : {false, true}) held_saves(folder / "card-a", off_thread);

    fs::remove_all(folder);
    return failures ? 1 : 0;
}
