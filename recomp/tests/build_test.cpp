// The builds' descriptions (builds.hpp): GM4E01's are the values the runtime
// and the lifter kept as constants before them, GM4P01's are complete and
// consistent, main.dol chooses, and verify_build catches a description that
// disagrees with its code. With MKDD_MAIN_DOL=<GM4E01's main.dol> it also
// checks GM4E01's description against the real code (function discovery and
// witnesses), which is what verify_build does to GM4P01 before a PAL lift.
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "builds.hpp"
#include "cfg.hpp"
#include "dol.hpp"

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

using qilin::Build;

// ---- GM4E01: the constants of mkdd/src/build.hpp and the tables before the descriptions ----
void gm4e01_as_before() {
    const Build* b = qilin::build_named("GM4E01");
    check(b && b->checked() && b->revision == 0, "GM4E01 rev 0 is described and pinned");
    if (!b) return;
    const qilin::KnownBuild* known = qilin::known_build(b->sha256);
    check(known && known->disc_id == "GM4E01", "its SHA-256 is identify's known build (recomp/src/dol.cpp)");
    constexpr uint32_t kSdaBase = 0x803D1420u;
    const struct {
        std::string_view place;
        uint32_t was;
    } before[] = {
        {"_stack_addr", 0x803E22F8u}, {"_stack_end", 0x803D22F4u}, {"_SDA2_BASE_", 0x803D45A0u}, {"_SDA_BASE_", kSdaBase},
        {"__rom_copy_info", 0x80005544u}, {"__bss_init_info", 0x800055D4u}, {"DBInit", 0x800F0714u}, {"OSInit", 0x800E5B8Cu},
        {"__init_user", 0x800EC7B8u}, {"main", 0x801CC6A8u}, {"exit", 0x800FFE28u}, {"EXIInit", 0x800C4B00u},
        {"SIInit", 0x800EEFF4u}, {"DVDInit", 0x800ABE14u}, {"__OSInitAudioSystem", 0x800E6DD0u},
        {"__OSArenaLo", kSdaBase - 32080}, {"__OSArenaHi", kSdaBase - 24736}, {"BootInfo", kSdaBase - 24824},
        {"BI2DebugFlag", kSdaBase - 24820}, {"__OSStartTime", kSdaBase - 24768}, {"__PADSpec", kSdaBase - 24576},
        {"__OSFpscrEnableBits", kSdaBase - 32072}, {"__OSErrorTable", 0x803755B0u}, {"__ArenaLo", 0x803E4300u},
        {"DefaultThread", 0x80375A90u}, {"OSExitThread", 0x800EB968u}, {"Scb", 0x80375620u},
        {"OSGetTime", 0x800EC33Cu},                                     // card.cpp's kOSGetTime
        {"OSDisableScheduler", 0x800EB1B8u},                            // os.cpp's OSResetSystem
        {"scAspect__10SystemData", 0x803CBE08u}, {"scAspectDiv2__10SystemData", 0x803CBE0Cu},  // enhance.cpp
        {"mspDisplay__6System", 0x803CBD70u}, {"sRaceManager__7RaceMgr", 0x803CB7E8u}, {"mCtrl__8KartCtrl", 0x803CC588u},
        {"sRaceCourse__Q29GameAudio10Parameters", 0x803CB6A8u},  // pilot.cpp
        {"mIsPause__12PauseManager", 0x803CB6DCu},               // android_touch.cpp
        {"sManager__8JUTVideo", 0x803CAD40u}, {"sManager__6JUTXfb", 0x803CAD58u}, {"beginRender__10JFWDisplayFv", 0x8007A984u},
        {"endRender__10JFWDisplayFv", 0x8007AE78u}, {"calc__7LogoAppFv", 0x801CFB24u},  // vi.cpp
        {"j3dSys", 0x803ACF90u}, {"draw__10TFlareLineFv", 0x8026F5B0u},  // mtxtag.cpp
        {"getZValue__Q214ZCaptureScreen12ZCaptureNodeFv", 0x8029582Cu}, {"drawPlayerMark__6Race2DFv", 0x8014573Cu},
        {"drawAlarm__6Race2DFv", 0x80146CF0u}, {"drawBomb__6Race2DFv", 0x80147B1Cu},
        {"J3DFifoLoadPosMtxImm__FPA4_fUl", 0x80067A64u}, {"GXLoadPosMtxImm", 0x800C20D8u},
        {"jdsp", 0x80343680u},  // qilin-dsp's microcode
    };
    for (const auto& v : before) {
        const uint32_t now = b->address(v.place);
        char s[160];
        std::snprintf(s, sizeof s, "GM4E01 %s is %08X as before (%08X)", std::string(v.place).c_str(), unsigned(now), unsigned(v.was));
        check(now == v.was, s);
    }
    // Composite values: vi.cpp's gGamePad1P buttons, mtxtag.cpp's packet and call sites.
    check(b->address("gGamePad1P") + 0x18 == 0x803B4428u, "gGamePad1P's held buttons at 803B4428 as before");
    check(b->address("j3dSys") + 0x40 == 0x803ACFD0u, "j3dSys's shape packet at 803ACFD0 as before");
    const struct {
        std::string_view function;
        uint32_t offset, was;
    } sites[] = {
        {"JPADrawBillboard__FP18JPAEmitterWorkDataP15JPABaseParticle", 0x9C, 0x8007D3A0u},
        {"JPADrawRotBillboard__FP18JPAEmitterWorkDataP15JPABaseParticle", 0xD8, 0x8007D4C0u},
        {"JPADrawDirection__FP18JPAEmitterWorkDataP15JPABaseParticle", 0x31C, 0x8007DDA8u},
        {"JPADrawRotDirection__FP18JPAEmitterWorkDataP15JPABaseParticle", 0x390, 0x8007E1B4u},
        {"JPADrawDBillboard__FP18JPAEmitterWorkDataP15JPABaseParticle", 0x1C8, 0x8007E408u},
        {"drawParentBillBoard__14stParticleDrawFR29JSUListIterator<10stParticle>", 0xA0, 0x80200140u},
        {"drawParentDirectional__14stParticleDrawFR29JSUListIterator<10stParticle>", 0x648, 0x80200870u},
        {"simpleDraw__7ExModelFUlPA4_fUl", 0x468, 0x80183758u},
    };
    for (const auto& s : sites) check(b->address(s.function) + s.offset == s.was, "a matrix load's call site as before: " + std::string(s.function));
    check(b->memory_routines.size() >= 2 && b->memory_routines[0].address == 0x80003540u && b->memory_routines[1].address == 0x80003488u,
          "the lifter's fast paths as before (memcpy, __fill_mem)");
    check(b->video == qilin::Video::Ntsc && b->languages == 1u && b->default_language == 0, "GM4E01: NTSC, English only");
}

// ---- Every build: complete and consistent ----
void descriptions_consistent() {
    std::set<std::string_view> ids;
    for (const Build& b : qilin::builds()) {
        const std::string id(b.disc_id);
        check(ids.insert(b.disc_id).second, id + ": one description");
        check(b.checked() || b.sha1.size() == 40, id + ": pinned, or recognised by a SHA-1");
        std::set<std::string_view> names;
        bool unique = true, witnesses = true, nonzero = true;
        for (const qilin::Place& p : b.places) {
            unique = names.insert(p.name).second && unique;
            nonzero = nonzero && p.address >= 0x80003000u && p.address < 0x81800000u;
            if (!p.witness.empty()) {
                const qilin::Place* w = b.place(p.witness);
                witnesses = witnesses && !p.code && w && w->code;
            }
        }
        check(unique, id + ": each place once");
        check(nonzero, id + ": every place in MEM1");
        check(witnesses, id + ": every witness is a function of the description");
        check(b.default_language < 8 && b.offers_language(b.default_language), id + ": its default language is one it has");
        const uint8_t gm4e[] = {'G', 'M', '4', 'E', '0', '1'}, gm4p[] = {'G', 'M', '4', 'P', '0', '1'}, gm4j[] = {'G', 'M', '4', 'J', '0', '1'},
                      other[] = {'G', 'A', 'L', 'E', '0', '1'}, maker[] = {'G', 'M', '4', 'E', '0', '8'};
        check(b.shares_card_file(gm4e, "01") && b.shares_card_file(gm4p, "01") && b.shares_card_file(gm4j, "01"),
              id + ": every region's card file is this game's");
        check(!b.shares_card_file(other, "01") && !b.shares_card_file(maker, "01"), id + ": another game's, or another maker's, isn't");
    }
    const Build* usa = qilin::build_named("GM4E01");
    const Build* pal = qilin::build_named("GM4P01");
    check(pal && !pal->checked() && pal->sha1 == "f3bf225dd81cd9eb094fa9f8415f95f6bbcb9d10", "GM4P01: unchecked, by the decomp's SHA-1");
    if (!usa || !pal) return;
    // Keep the common places and witnesses, with the PAL SDK's own names for its video mode.
    bool all = true;
    for (const qilin::Place& p : usa->places) {
        std::string_view name = p.name;
        if (name == "VIGetDTVStatus" || name == "gGamePad1P") continue;
        if (name == "OSGetProgressiveMode") name = "OSGetEuRgb60Mode";
        if (name == "OSSetProgressiveMode") name = "OSSetEuRgb60Mode";
        const qilin::Place* q = pal->place(name);
        if (!q || q->code != p.code || q->witness != p.witness) {
            all = false;
            std::printf("  GM4P01 lacks %s as GM4E01 has it\n", std::string(name).c_str());
        }
    }
    check(all && pal->places.size() == usa->places.size() - 1, "GM4P01 retains the common places, and has one of its own");
    check(pal->address("OSGetLanguage") == 0x800EABE0u && !usa->place("OSGetLanguage"), "OSGetLanguage: the PAL SDK's only (#14)");
    check(!pal->place("VIGetDTVStatus") && !pal->place("OSGetProgressiveMode"), "GM4P01 hasn't NTSC's VIGetDTVStatus and OSGetProgressiveMode");
    check(!pal->place("gGamePad1P") && pal->place("calc__7LogoAppFv"),
          "GM4P01 retains its logo calculation without the USA controller witness (#14)");
    check(pal->address("_SDA_BASE_") == 0x803DB240u && pal->address("_SDA2_BASE_") == 0x803DE3E0u, "GM4P01's r13 and r2: the decomp's dol.yml");
    check(pal->address("OSInit") == 0x800E5B50u && pal->address("main") == 0x801CC5BCu, "GM4P01's OSInit and main: the decomp's symbols.yml");
    check(pal->video == qilin::Video::Pal && pal->languages == 0x1Fu, "GM4P01: PAL, five languages (English, German, French, Spanish, Italian)");
    check(pal->offers_language(4) && !pal->offers_language(5) && !usa->offers_language(1), "Italian on the European disc, Dutch on none, German not on the USA one");
}

void choosing() {
    const Build* usa = qilin::build_named("GM4E01");
    const Build* pal = qilin::build_named("GM4P01");
    check(qilin::build_for(usa->sha256, "") == usa, "GM4E01 by its SHA-256");
    check(qilin::build_for("0000", pal->sha1) == pal, "GM4P01 by its SHA-1");
    check(qilin::build_for("0000", "1111") == nullptr, "anything else: no build");
    check(qilin::build_for("", "") == nullptr, "an empty hash matches nothing");
    check(qilin::build_for(pal->sha1, usa->sha256) == nullptr, "each hash only as what it is");
    check(qilin::build_named("GM4J01") == nullptr, "no Japanese description");
}

// ---- verify_build on a stand-in main.dol laid out as a build's description says ----
struct StandIn {
    std::vector<uint8_t> file;
    uint32_t text_at = 0x80003100u, text_end = 0x80300000u;
    void put(uint32_t a, uint32_t w) {
        const size_t at = 0x100 + (a - text_at);
        for (unsigned i = 0; i < 4; ++i) file[at + i] = static_cast<uint8_t>(w >> (24 - 8 * i));
    }
};
StandIn stand_in(const Build& b) {
    StandIn d;
    d.file.assign(0x100 + (d.text_end - d.text_at), 0);
    const auto header = [&](size_t at, uint32_t v) {
        for (unsigned i = 0; i < 4; ++i) d.file[at + i] = static_cast<uint8_t>(v >> (24 - 8 * i));
    };
    header(0, 0x100), header(0x48, d.text_at), header(0x90, d.text_end - d.text_at), header(0xE0, d.text_at);
    // __init_registers: lis/ori for r1, r2, r13.
    uint32_t at = b.address("__init_registers");
    for (const auto& [reg, place] : {std::pair{1u, "_stack_addr"}, {2u, "_SDA2_BASE_"}, {13u, "_SDA_BASE_"}}) {
        const uint32_t v = b.address(place);
        d.put(at, 15u << 26 | reg << 21 | v >> 16), d.put(at + 4, 24u << 26 | reg << 21 | reg << 16 | (v & 0xFFFFu));
        at += 8;
    }
    // __start: a bl to each of its calls.
    at = b.address("__start");
    for (const char* callee : {"DBInit", "OSInit", "__init_user", "main", "exit"}) {
        d.put(at, 18u << 26 | ((b.address(callee) - at) & 0x03FFFFFCu) | 1u);
        at += 4;
    }
    // Each witness: lis r3 / addi r3 for each datum it vouches for (__init_registers' are its pairs).
    std::vector<std::pair<std::string_view, uint32_t>> cursor;
    for (const qilin::Place& p : b.places) {
        if (p.witness.empty() || p.witness == "__init_registers") continue;
        uint32_t* next = nullptr;
        for (auto& [w, a] : cursor)
            if (w == p.witness) next = &a;
        if (!next) next = &cursor.emplace_back(p.witness, b.address(p.witness)).second;
        const uint32_t hi = (p.address + 0x8000u) >> 16, lo = p.address & 0xFFFFu;
        d.put(*next, 15u << 26 | 3u << 21 | hi), d.put(*next + 4, 14u << 26 | 3u << 21 | 3u << 16 | lo);
        *next += 8;
    }
    return d;
}

void verifying() {
    for (const Build& b : qilin::builds()) {
        const std::string id(b.disc_id);
        std::set<uint32_t> starts;
        for (const qilin::Place& p : b.places)
            if (p.code) starts.insert(p.address);
        const auto is_function = [&](uint32_t a) { return starts.contains(a); };
        StandIn d = stand_in(b);
        auto good = qilin::Dol::parse(d.file);
        check(good.has_value(), id + ": the stand-in main.dol parses");
        if (!good) continue;
        const std::string none = qilin::verify_build(b, *good, is_function);
        if (!none.empty()) std::printf("%s", none.c_str());
        check(none.empty(), id + ": a main.dol laid out as described agrees with its description");
        // r13 set to something else.
        StandIn bad = d;
        bad.put(b.address("__init_registers") + 20, 24u << 26 | 13u << 21 | 13u << 16 | 0x1234u);
        const std::string r13 = qilin::verify_build(b, *qilin::Dol::parse(bad.file), is_function);
        check(r13.find("r13 is ") != std::string::npos && r13.find("_SDA_BASE_") != std::string::npos, id + ": a wrong r13 is named");
        // __start without its bl to main.
        bad = d;
        bad.put(b.address("__start") + 12, 0x60000000u);
        check(qilin::verify_build(b, *qilin::Dol::parse(bad.file), is_function).find("no bl to main") != std::string::npos,
              id + ": a missing call from __start is named");
        // A function the discovery doesn't find, and a witness that doesn't refer to its datum.
        std::set<uint32_t> fewer = starts;
        fewer.erase(b.address("CARDOpen"));
        check(qilin::verify_build(b, *good, [&](uint32_t a) { return fewer.contains(a); }).find("CARDOpen (") != std::string::npos,
              id + ": a place that isn't a function is named");
        bad = d;
        bad.put(b.address("OSGetArenaHi"), 0x60000000u);
        check(qilin::verify_build(b, *qilin::Dol::parse(bad.file), is_function).find("__OSArenaHi (") != std::string::npos,
              id + ": a datum its witness doesn't refer to is named");
        // A place the game runs without: left out by name, and no reason to stop (issue #14 was such a stop).
        bad = d;
        bad.put(b.address("beginRender__10JFWDisplayFv"), 0x60000000u);
        const auto broken = qilin::Dol::parse(bad.file);
        std::vector<std::string_view> left_out;
        check(qilin::verify_build(b, *broken, is_function).find("sManager__6JUTXfb (") != std::string::npos, id + ": unasked, it is a disagreement");
        check(qilin::verify_build(b, *broken, is_function, &left_out).empty() && left_out == std::vector<std::string_view>{"sManager__6JUTXfb"},
              id + ": a place the game runs without is left out");
        left_out.clear();
        StandIn longer = d;  // (System::init differs between the builds)
        longer.put(b.address("init__6SystemFv"), 0x60000000u);
        check(qilin::verify_build(b, *qilin::Dol::parse(longer.file), is_function, &left_out).empty() &&
                  left_out == std::vector<std::string_view>{"mspDisplay__6System"},
              id + ": the display LAN play's frame skipping is undone in is left out too");
        left_out.clear();
        bad.put(b.address("OSGetArenaHi"), 0x60000000u);
        check(qilin::verify_build(b, *qilin::Dol::parse(bad.file), is_function, &left_out).find("__OSArenaHi (") != std::string::npos,
              id + ": one it needs still stops it");
    }
}

// ---- GM4E01's description against the real main.dol (MKDD_MAIN_DOL) ----
void real_main_dol() {
    const char* path = std::getenv("MKDD_MAIN_DOL");
    if (!path || !*path) {
        std::printf("skip GM4E01 against its main.dol (MKDD_MAIN_DOL not set)\n");
        return;
    }
    auto dol = qilin::Dol::load(path);
    check(dol.has_value(), "MKDD_MAIN_DOL loads");
    if (!dol) return;
    const Build* b = qilin::build_for(*dol);
    check(b && b->disc_id == "GM4E01", "it is GM4E01, by its SHA-256");
    if (!b) return;
    qilin::Cfg cfg(*dol);
    cfg.run();
    const std::string problems = qilin::verify_build(*b, *dol, [&](uint32_t a) { return cfg.functions().contains(a); });
    if (!problems.empty()) std::printf("%s", problems.c_str());
    check(problems.empty(), "GM4E01's description agrees with its own code: start-up, every function, every witness");
}

}  // namespace

int main() {
    gm4e01_as_before();
    descriptions_consistent();
    choosing();
    verifying();
    real_main_dol();
    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
