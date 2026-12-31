// Booting the game: main.dol into MEM1, the boot information the console's
// boot ROM and the disc's apploader leave in low memory, then what __start
// does, natively (the plan replaces the start-up code).
#include "qilin/rt/report.hpp"
#include "boot.hpp"

#include <algorithm>
#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "build.hpp"
#include "dol.hpp"
#include "qilin/disc/disc.hpp"
#include "qilin/path.hpp"
#include "os.hpp"
#include "threads.hpp"
#include "qilin/rt/system.hpp"

namespace qilin::gen {
extern const char kDolSha256[];
}

namespace mkdd {
namespace rt = qilin::rt;

namespace {

uint32_t be32(std::span<const uint8_t> d, size_t at) {
    return uint32_t{d[at]} << 24 | uint32_t{d[at + 1]} << 16 | uint32_t{d[at + 2]} << 8 | d[at + 3];
}

constexpr uint32_t kMemSize = 0x01800000u, kMemEnd = 0x80000000u + kMemSize;

// Low memory as a retail GameCube's boot ROM (the IPL) and the disc's
// apploader leave it, an NTSC or a PAL console's as the build is for.
//  - The apploader's part is from its own code (the disc's apploader, the routine
//    at 81200778): the debug monitor's size and address and the simulated
//    memory size from BI2's first words; the file table at the top of memory,
//    32-byte aligned, with BI2's 0x2000 bytes straight below it; the boot
//    magic, arena and file-table words (the routine at 81200728). Arena high
//    is the file table's address, so BI2 lies inside the arena: OSInit and
//    __start read what they need from it before anything is allocated.
//  - The IPL's part (memory size, console type, clocks, video mode, ARAM
//    size) is the hardware's, as Dolphin documents it (facts only).
void write_boot_info(std::span<const uint8_t> header, std::span<const uint8_t> bi2, std::span<const uint8_t> fst) {
    std::memcpy(rt::guest_ptr(0x80000000u), header.data(), 0x20);  // the disc ID, to its magic (C2339F3D at +0x1C)
    rt::poke32(0x80000028u, kMemSize);     // physical memory
    rt::poke32(0x8000002Cu, 0x00000003u);  // console type: retail, HW2 (OSGetConsoleType, 800E5A00, returns it)
    // Video mode: NTSC 0, PAL 1 (the IPL's; a PAL game switches to EuRGB60 itself, by its settings).
    rt::poke32(0x800000CCu, build::current().video == qilin::Video::Pal ? 1u : 0u);
    rt::poke32(0x800000D0u, 0x01000000u);  // ARAM: 16 MB
    rt::poke32(0x800000F8u, 162000000u);   // bus clock
    rt::poke32(0x800000FCu, 486000000u);   // CPU clock

    const uint32_t fst_max = be32(header, 0x42C);  // the disc header's FSTMaxLength
    if (fst.size() > fst_max || fst_max > 0x00400000u)
        rt::fatal(nullptr, "the disc's file table (%zu bytes) doesn't fit its header's limit (%u)", fst.size(), fst_max);
    rt::poke32(0x800000E8u, be32(bi2, 0));                     // debug monitor size (0)
    rt::poke32(0x800000ECu, (kMemEnd - be32(bi2, 0)) & ~31u);  // debug monitor address
    const uint32_t simulated = be32(bi2, 4) ? be32(bi2, 4) : kMemSize;
    if (simulated != kMemSize)
        rt::fatal(nullptr, "BI2 asks for %08X bytes of simulated memory: only a retail console's %08X is modelled", simulated, kMemSize);
    rt::poke32(0x800000F0u, simulated);
    const uint32_t fst_at = (kMemEnd - fst_max) & ~31u, bi2_at = fst_at - 0x2000u;
    std::memcpy(rt::guest_ptr(fst_at), fst.data(), fst.size());
    std::memcpy(rt::guest_ptr(bi2_at), bi2.data(), 0x2000);
    rt::poke32(0x800000F4u, bi2_at);
    rt::poke32(0x80000020u, 0x0D15EA5Eu);  // booted from a disc by the apploader
    rt::poke32(0x80000024u, 1);
    rt::poke32(0x80000030u, 0);        // arena low: none, so OSInit uses the linker's
    rt::poke32(0x80000034u, fst_at);   // arena high
    rt::poke32(0x80000038u, fst_at);   // the file table
    rt::poke32(0x8000003Cu, fst_max);
    rt::poke32(0x800030D8u, 0);  // system time's offset from the time base (64 bits)
    rt::poke32(0x800030DCu, 0);
    rt::poke16(0x800030E4u, 0);  // controller 4's buttons at boot (__check_pad3): none held
}

// The disc in the drive, replaced whole by reopen_game_disc (the reader's thread or the game's, never
// both at once) while other threads look into it.
std::atomic<const qilin::disc::Disc*> g_disc{nullptr};
// Every disc opened, the first few replaced ones too: another thread (the watchdog's report, the game
// looking a file up) may still hold one of their entries' names.
std::vector<std::unique_ptr<const qilin::disc::Disc>> g_discs;
constexpr size_t kDiscsKept = 8;
void put_in_drive(qilin::disc::Disc disc) {
    g_discs.push_back(std::make_unique<const qilin::disc::Disc>(std::move(disc)));
    g_disc.store(g_discs.back().get(), std::memory_order_release);
    if (g_discs.size() > kDiscsKept + 1) g_discs.erase(g_discs.begin());
}

}  // namespace

const qilin::disc::Disc& game_disc() {
    const auto* const disc = g_disc.load(std::memory_order_acquire);
    if (!disc) rt::fatal(nullptr, "the disc is read before it's opened");
    return *disc;
}

bool reopen_game_disc(std::string* why, bool* another) {
    if (another) *another = false;
    const auto* const old = g_disc.load(std::memory_order_acquire);
    if (!old) return false;
    auto disc = qilin::disc::Disc::open(old->path());
    if (!disc) {
        if (why) *why = disc.error();
        return false;
    }
    // The same game, revision and file table: a disc whose files moved would have the game read
    // the wrong bytes at the offsets it already holds.
    const qilin::disc::Header &was = old->header(), &now = disc->header();
    if (now.game_id != was.game_id || now.revision != was.revision || disc->fst().size() != old->fst().size() ||
        !std::equal(disc->fst().begin(), disc->fst().end(), old->fst().begin())) {
        if (why) *why = "it is now another disc, or another revision of it";
        if (another) *another = true;
        return false;
    }
    put_in_drive(std::move(*disc));
    return true;
}

void load_game(const std::filesystem::path& path) {
    qilin::disc::OpenOptions options;  // (an archive that can't be read in place is unpacked, once: container.hpp)
    options.progress = [last = -1](uint64_t done, uint64_t all) mutable {
        const int tenth = all ? static_cast<int>(done * 10 / all) : 0;
        if (tenth != last) rt::log("disc: the image is unpacked from its archive, this once: %d%%", 10 * (last = tenth));
    };
    auto opened = qilin::disc::Disc::open(path, options);
    if (!opened) rt::fatal(nullptr, "%s", opened.error().c_str());
    put_in_drive(std::move(*opened));
    const qilin::disc::Disc& disc = game_disc();
    const qilin::disc::Header& header = disc.header();
    const auto file = disc.dol();
    if (!file) rt::fatal(nullptr, "%s", file.error().c_str());
    auto dol = qilin::Dol::parse(*file);
    if (!dol) rt::fatal(nullptr, "%s: main.dol: %s", qilin::utf8_path(path).c_str(), dol.error().c_str());
    // main.dol chooses the description, never the disc ID alone.
    const qilin::Build* chosen = qilin::build_for(*dol);
    if (!chosen || chosen->disc_id != header.game_id)
        rt::fatal(nullptr, "%s: %s revision %u has no matching build description (main.dol SHA-256 %s)",
                  qilin::utf8_path(path).c_str(), header.game_id.c_str(), unsigned(header.revision), dol->sha256.c_str());
    if (dol->sha256 != qilin::gen::kDolSha256)
        rt::fatal(nullptr, "%s: main.dol (SHA-256 %s) differs from the one used to build this executable. Rebuild with this disc.",
                  qilin::utf8_path(path).c_str(), dol->sha256.c_str());
    if (chosen->revision != header.revision)
        rt::log("disc: %s revision %u has the same main.dol as revision %u", header.game_id.c_str(),
                unsigned(header.revision), chosen->revision);
    if (!chosen->checked()) {
        // Unchecked (builds.hpp): what its own code can confirm of its description, before anything runs.
        const std::string problems = qilin::verify_build(
            *chosen, *dol, [](uint32_t a) { return a != 0 && rt::function_containing(a) == a; }, &build::left_out());
        for (const std::string_view place : build::left_out())
            rt::log("%s isn't where the description has it: the game runs without it", std::string(place).c_str());
        if (!problems.empty())
            rt::fatal(nullptr, "%s: %s (%s) is %s, and its description disagrees with its code:\n%s", qilin::utf8_path(path).c_str(),
                      std::string(chosen->title).c_str(), std::string(chosen->disc_id).c_str(), std::string(chosen->source).c_str(),
                      problems.c_str());
        rt::log("%s (%s) is %s: its start-up and places agree with its code; anything else it gets wrong stops with a message",
                std::string(chosen->title).c_str(), std::string(chosen->disc_id).c_str(), std::string(chosen->source).c_str());
    }
    qilin::set_running_build(*chosen);
    // The image covers every section and the BSS; bytes outside the sections are zero.
    std::memcpy(rt::guest_ptr(dol->base()), dol->image().data(), dol->image().size());
    write_boot_info(disc.boot_bin(), disc.bi2_bin(), disc.fst());
}

[[noreturn]] void start_game() {
    rt::Cpu c = rt::new_cpu();
    rt::set_thread_cpu(&c);  // for a crash report's call stack
    init_threads(c);
    // __init_registers: the stack and the two small-data bases.
    c.r[1] = build::at("_stack_addr");
    c.r[2] = build::at("_SDA2_BASE_");
    c.r[13] = build::at("_SDA_BASE_");
    // __init_hardware (FP on, paired singles on, FPRs and caches cleared) has
    // nothing left to do: the Cpu starts zeroed, with both on.
    // The outermost frame: a back chain and LR of -1 end the stack.
    c.r[1] -= 8;
    rt::poke32(c.r[1], 0xFFFFFFFFu);
    rt::poke32(c.r[1] + 4, 0xFFFFFFFFu);
    // __init_data: copy each ROM section to its address (none moves in a DOL),
    // zero each BSS range.
    for (uint32_t e = build::at("__rom_copy_info"); rt::peek32(e + 8) != 0; e += 12) {
        const uint32_t rom = rt::peek32(e), to = rt::peek32(e + 4), size = rt::peek32(e + 8);
        if (rom != to) std::memmove(rt::guest_ptr(to), rt::guest_ptr(rom), size);
    }
    for (uint32_t e = build::at("__bss_init_info"); rt::peek32(e + 4) != 0; e += 8)
        std::memset(rt::guest_ptr(rt::peek32(e)), 0, rt::peek32(e + 4));
    rt::poke32(0x80000044u, 0);  // the debugger's exception mask
    // BI2's debug flag is 0 on a retail disc (no MetroTRK) and it gives no
    // arguments: checked, since the rest of __start is skipped on that account.
    const uint32_t bi2 = rt::peek32(0x800000F4u);
    if (rt::peek32(bi2 + 0x0C) != 0 || rt::peek32(bi2 + 8) != 0)
        rt::fatal(&c, "BI2 asks for a debugger (%u) or passes arguments (at %u): not a retail disc", rt::peek32(bi2 + 0x0C),
                  rt::peek32(bi2 + 8));
    rt::call(c, build::at("DBInit"));
    rt::call(c, build::at("OSInit"));
    // __check_pad3 resets the console when controller 4 holds a button
    // combination at boot (0x800030E4): none is held.
    rt::call(c, build::at("__init_user"));  // static constructors
    c.r[3] = 0;                 // argc
    c.r[4] = 0;                 // argv
    rt::call(c, build::at("main"));
    rt::call(c, build::at("exit"));  // exit(main's result)
    rt::fatal(&c, "exit returned");
}

}  // namespace mkdd
