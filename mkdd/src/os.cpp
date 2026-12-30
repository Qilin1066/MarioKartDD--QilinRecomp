// The OS library's replacements (dolphin/os, base, db, and the debug UART of
// exi): start-up, arenas, interrupts, caches, time, SRAM, reset. Arguments
// arrive in r3..., results go in r3 (and r4 for 64-bit values), as the EABI
// passes them.
#include "os.hpp"
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#if defined(__linux__)
#include <sys/prctl.h>
#endif
#include "audio.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <thread>
#include <cstring>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <string>
#include <vector>

#include "boot.hpp"
#include "build.hpp"
#include "cpu_rest.hpp"
#include "guest_clock.hpp"
#include "poll_alarm.hpp"
#include "priority.hpp"
#include "qilin/rt/flight.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/thread.hpp"
#include "threads.hpp"

namespace mkdd {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

// ---- low memory the OS keeps, found in the code named.
constexpr uint32_t kCurrentContextPhysical = 0x800000C0u, kCurrentContext = 0x800000D4u;  // OSSetCurrentContext, 800E7930
constexpr uint32_t kFpuContext = 0x800000D8u;                                             // OSClearContext, 800E7AF8
constexpr uint32_t kUserMask = 0x800000C4u, kOsMask = 0x800000C8u;                        // __OSMaskInterrupts, 800E8B44
constexpr uint32_t kInterruptTable = 0x80003040u;                                         // __OSInterruptInit, 800E87F8: 32 handlers
constexpr uint32_t kSystemTimeOffset = 0x800030D8u;                                       // __OSGetSystemTime, 800EC35C: 64 bits

void nothing(Cpu&) {}
void returns_zero(Cpu& c) { c.r[3] = 0; }
void returns_one(Cpu& c) { c.r[3] = 1; }

// ---- SRAM (OSRtc.c): the console's settings, kept where the SDK keeps its
// copy (the build's Scb), so a lock hands out the pointer it always did.
// The copy is filled from the port's settings instead of the clock chip's SRAM
// over EXI. Layout (the code at 800EA764 and the accessors after it): checksum
// +0, its inverse +2, counter bias +0xC, NTD +0x11 (bit 6 EuRGB60), language +0x12, flags
// +0x13 (video mode, stereo and progressive). The extended part at +0x14 includes wireless
// pad IDs at +0x30 and Game Boy Player mode at +0x3C.
unsigned g_language = 0;
bool g_stereo = true, g_progressive = false, g_eurgb60 = false;
// Scb's place in the running build (OSRtc.c's static: 64 bytes of SRAM, then
// offset +0x40, enabled +0x44, locked +0x48, sync +0x4C).
uint32_t g_sram = 0;
uint8_t g_sram_committed_flags = 0, g_sram_committed_ntd = 0;
uint32_t sram_at(uint32_t offset) {
    if (!g_sram) g_sram = build::at("Scb");
    return g_sram + offset;
}
#define kSram sram_at(0)
#define kSramNtd sram_at(0x11)
#define kSramFlags sram_at(0x13)
#define kSramGbs sram_at(0x3C)
#define kSramEnabled sram_at(0x44)
#define kSramLocked sram_at(0x48)
#define kSramSync sram_at(0x4C)

void sram_checksum() {  // over the four 16-bit words from +0xC, as UnlockSram does
    uint16_t sum = 0, inverse = 0;
    for (uint32_t a = kSram + 0x0C; a < kSram + 0x14; a += 2) {
        sum = static_cast<uint16_t>(sum + rt::peek16(a));
        inverse = static_cast<uint16_t>(inverse + static_cast<uint16_t>(~rt::peek16(a)));
    }
    rt::poke16(kSram, sum);
    rt::poke16(kSram + 2, inverse);
}
void init_sram() {  // __OSInitSram
    std::memset(rt::guest_ptr(kSram), 0, 0x50);
    const bool pal = build::current().video == qilin::Video::Pal;
    g_sram_committed_flags = static_cast<uint8_t>((pal ? 1 : 0) | (g_stereo ? 0x04 : 0) | (g_progressive ? 0x80 : 0));
    g_sram_committed_ntd = g_eurgb60 ? 0x40 : 0;
    rt::poke8(kSramNtd, g_sram_committed_ntd);
    rt::poke8(kSram + 0x12, static_cast<uint8_t>(g_language));
    rt::poke8(kSramFlags, g_sram_committed_flags);
    sram_checksum();
    rt::poke32(kSram + 0x40, 64);  // offset: nothing waits to be written
    rt::poke32(kSramSync, 1);
}
uint16_t normalize_gbs_mode(uint16_t mode) {
    return (mode & 0x7C00) == 0x5000 || (mode & 0xC0) == 0xC0 ? 0 : mode;
}
void commit_sram(uint32_t part) {
    if (part == 0) {
        uint8_t flags = *rt::guest_ptr(kSramFlags);
        if ((flags & 3) == 3) {
            flags &= 0xFCu;
            rt::poke8(kSramFlags, flags);
        }
        sram_checksum();
        const uint8_t ntd = *rt::guest_ptr(kSramNtd);
        const uint8_t changed = flags ^ g_sram_committed_flags;
        const bool pal = build::current().video == qilin::Video::Pal;
        if (changed & 0x04) g_game_set_stereo.store((flags >> 2) & 1, std::memory_order_relaxed);
        if (!pal && (changed & 0x80)) g_game_set_progressive.store(flags >> 7, std::memory_order_relaxed);
        if (pal && ((ntd ^ g_sram_committed_ntd) & 0x40)) g_game_set_eurgb60.store((ntd >> 6) & 1, std::memory_order_relaxed);
        g_sram_committed_flags = flags;
        g_sram_committed_ntd = ntd;
    }
    const uint16_t mode = rt::peek16(kSramGbs);
    const uint16_t normalized = normalize_gbs_mode(mode);
    if (mode != normalized) rt::poke16(kSramGbs, normalized);
}
void lock_sram(Cpu& c, uint32_t part) {  // -> the SRAM, or NULL while it's locked; interrupts stay off until the unlock
    if (rt::peek32(kSramLocked)) {
        c.r[3] = 0;
        return;
    }
    rt::poke32(kSramEnabled, interrupts_enabled());
    set_interrupts_enabled(false);
    rt::poke32(kSramLocked, 1);
    c.r[3] = kSram + part;
}
void unlock_sram(Cpu& c, bool commit, uint32_t part) {  // -> written (always: there's no chip to wait for)
    if (commit) commit_sram(part);
    rt::poke32(kSramLocked, 0);
    set_interrupts_enabled(rt::peek32(kSramEnabled) != 0);
    deliver_interrupts(c);
    c.r[3] = 1;
}
void __OSLockSram(Cpu& c) { lock_sram(c, 0); }
void __OSLockSramEx(Cpu& c) { lock_sram(c, 0x14); }
void __OSUnlockSram(Cpu& c) { unlock_sram(c, c.r[3] != 0, 0); }
void __OSUnlockSramEx(Cpu& c) { unlock_sram(c, c.r[3] != 0, 0x14); }
void __OSSyncSram(Cpu& c) { c.r[3] = 1; }
uint8_t sram_flags() { return *rt::guest_ptr(kSramFlags); }
void set_sram_flag(uint32_t address, uint8_t bit, bool on) {
    const uint8_t before = *rt::guest_ptr(address);
    const uint8_t after = static_cast<uint8_t>((before & ~bit) | (on ? bit : 0));
    if (after == before) return;
    rt::poke8(address, after);
    commit_sram(0);
}
void OSGetSoundMode(Cpu& c) { c.r[3] = (sram_flags() & 0x04) ? 1 : 0; }  // 0 mono, 1 stereo
void OSSetSoundMode(Cpu& c) { set_sram_flag(kSramFlags, 0x04, c.r[3] & 1); }
// (PAL's SDK: OS_LANG_*, 0 English to 4 Italian, one the disc has: set_console.)
void OSGetLanguage(Cpu& c) { c.r[3] = *rt::guest_ptr(kSram + 0x12); }
void OSGetProgressiveMode(Cpu& c) { c.r[3] = sram_flags() >> 7; }  // (NTSC's SDK)
void OSSetProgressiveMode(Cpu& c) { set_sram_flag(kSramFlags, 0x80, c.r[3] & 1); }
void OSGetEuRgb60Mode(Cpu& c) { c.r[3] = sram_eurgb60(); }
void OSSetEuRgb60Mode(Cpu& c) { set_sram_flag(kSramNtd, 0x40, c.r[3] & 1); }
void OSGetWirelessID(Cpu& c) { c.r[3] = rt::peek16(kSram + 0x30 + 2 * (c.r[3] & 3)); }  // (channel)
void OSSetWirelessID(Cpu& c) { rt::poke16(kSram + 0x30 + 2 * (c.r[3] & 3), static_cast<uint16_t>(c.r[4])); }
void OSGetGbsMode(Cpu& c) { c.r[3] = rt::peek16(kSramGbs); }
void OSSetGbsMode(Cpu& c) { rt::poke16(kSramGbs, normalize_gbs_mode(static_cast<uint16_t>(c.r[3]))); }

// ---- start-up
void DBInit(Cpu&) {}  // no debugger

bool g_enabled = false;         // interrupts: one flag, as MSR[EE] is (os.hpp)
uint32_t g_mask = 0xFFFFFFFFu;  // the OS's interrupt mask (the two words in low memory, ORed): all masked until OSInit
void set_mask(uint32_t user) {
    constexpr uint32_t ai_mask = 0x80000000u >> 8;
    const uint32_t before = g_mask;
    rt::poke32(kUserMask, user);
    g_mask = user | rt::peek32(kOsMask);
    dsp_interrupt_enables(g_mask);
    if ((before ^ g_mask) & ai_mask) ai_interrupt_enable(!(g_mask & ai_mask));
}

// OSInit (800E5B8C), in its order, less what only the hardware needs: the
// performance counters, exception vectors, caches and memory protection.
void OSInit(Cpu& c) {  // once: the game calls it again
    static bool done = false;
    if (done) return;
    done = true;
    const uint32_t start_time = build::at("__OSStartTime"), arena_lo = build::at("__OSArenaLo"), arena_hi = build::at("__OSArenaHi");
    const uint64_t start = time_base();  // __OSStartTime (system time: the offset is 0)
    rt::poke32(start_time, static_cast<uint32_t>(start >> 32));
    rt::poke32(start_time + 4, static_cast<uint32_t>(start));
    set_interrupts_enabled(false);
    rt::poke32(build::at("BootInfo"), 0x80000000u);
    // BI2, where the apploader left it: the debug flag and the pad specification.
    const uint32_t bi2 = rt::peek32(0x800000F4u);
    if (!bi2) rt::fatal(&c, "OSInit: no BI2 in low memory (boot.cpp places it)");
    rt::poke32(build::at("BI2DebugFlag"), bi2 + 0x0C);
    rt::poke32(build::at("__PADSpec"), rt::peek32(bi2 + 0x24));
    rt::poke8(0x800030E8u, static_cast<uint8_t>(rt::peek32(bi2 + 0x0C)));
    rt::poke8(0x800030E9u, static_cast<uint8_t>(rt::peek32(bi2 + 0x24)));
    // The arena: from low memory, or the linker's bounds where it gives none.
    const uint32_t lo = rt::peek32(0x80000030u), hi = rt::peek32(0x80000034u);
    rt::poke32(arena_lo, lo ? lo : build::at("__ArenaLo"));
    rt::poke32(arena_hi, hi ? hi : 0x81700000u);
    // __OSInterruptInit: no handlers, everything masked.
    std::memset(rt::guest_ptr(kInterruptTable), 0, 32 * 4);
    rt::poke32(kUserMask, 0);
    rt::poke32(kOsMask, 0);
    set_mask(0xFFFFFFE0u);
    rt::call(c, build::at("EXIInit"));
    rt::call(c, build::at("SIInit"));
    init_sram();
    // __OSThreadInit is init_threads (threads.cpp), done before the game starts.
    rt::call(c, build::at("__OSInitAudioSystem"));  // lifted: it runs a stub program on the DSP (dsp.cpp) and resets it
    rt::log("OSInit: Dolphin OS, console type %08X, %u MB, arena %08X-%08X", rt::peek32(0x8000002Cu), rt::peek32(0x80000028u) >> 20,
            rt::peek32(arena_lo), rt::peek32(arena_hi));
    // ClearArena: after a cold boot, the arena is zeroed.
    std::memset(rt::guest_ptr(rt::peek32(arena_lo)), 0, rt::peek32(arena_hi) - rt::peek32(arena_lo));
    set_interrupts_enabled(true);  // as OSInit does before DVDInit (800E5EF4)
    rt::call(c, build::at("DVDInit"));
    // DVDInquiryAsync's callback stores the drive's device code (the inquiry's
    // word at +2) in low memory, with the top bit: a retail drive answers 0.
    rt::poke16(0x800030E6u, 0x8000);
}

void OSGetConsoleType(Cpu& c) {  // 800E5A00
    const uint32_t type = rt::peek32(0x8000002Cu);
    c.r[3] = type ? type : 0x10000002u;
}

// The debug serial port (EXI's UART), where the C library's console output
// (OSReport, printf) goes. A retail console has none and the output is lost;
// here it's the game's own log, kept as lines with a prefix.
std::string g_console;
void InitializeUART(Cpu& c) { c.r[3] = 0; }  // (baud) -> 0: ready
void WriteUARTN(Cpu& c) {                    // (buffer, count) -> 0
    g_console.append(reinterpret_cast<const char*>(rt::guest_ptr(c.r[3])), c.r[4]);
    if (g_console.size() > 4096 && g_console.find('\n') == std::string::npos) g_console += '\n';  // (output with no line ends: a line every 4 KiB)
    for (size_t nl; (nl = g_console.find('\n')) != std::string::npos; g_console.erase(0, nl + 1)) {
        std::string line = g_console.substr(0, nl);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        rt::log("game: %s", line.c_str());
    }
    c.r[3] = 0;
}

void OSRegisterVersion(Cpu& c) { rt::log("%s", reinterpret_cast<const char*>(rt::guest_ptr(c.r[3]))); }

void OSPanic(Cpu& c) {  // OSPanic(file, line, format, ...): the format isn't expanded
    rt::fatal(&c, "OSPanic in %s:%u: %s", reinterpret_cast<const char*>(rt::guest_ptr(c.r[3])), c.r[4],
              reinterpret_cast<const char*>(rt::guest_ptr(c.r[5])));
}

void OSGetPhysicalMemSize(Cpu& c) { c.r[3] = rt::peek32(0x80000028u); }
// Memory protection (the MI's four ranges) traps nothing here: a stray access
// isn't caught by it, on the console or in this port.
void OSProtectRange(Cpu&) {}
void OSGetFontEncode(Cpu& c) { c.r[3] = 0; }  // OS_FONT_ENCODE_ANSI: a console that isn't Japanese, NTSC or PAL (800E8724)

// ---- error handlers (crash screens for CPU exceptions): kept in the OS's
// own table, never called; a fault in the guest stops the runtime with its
// own report. A handler for floating-point exceptions (16) makes the OS turn
// them on in every thread's context: lifted code raises none, so that's only said.
void OSSetErrorHandler(Cpu& c) {  // (error, handler) -> the previous handler
    const uint32_t e = c.r[3] & 0xFFFFu;
    if (e >= 17) rt::fatal(&c, "OSSetErrorHandler for error %u", e);
    const uint32_t table = build::at("__OSErrorTable");
    const uint32_t was = rt::peek32(table + 4 * e);
    rt::poke32(table + 4 * e, c.r[4]);
    if (e == 16 && c.r[4] && !was)
        rt::log("the game installs a handler for floating-point exceptions (enable bits %02X): none are raised here",
                rt::peek32(build::at("__OSFpscrEnableBits")) & 0xF8u);
    c.r[3] = was;
}

// ---- CPU registers (base)
uint32_t g_hid2 = 0xA0000000u;  // load/store quantised and paired singles on (__OSPSInit)
uint32_t g_msr = 0x00002032u;   // FP available, the rest as the OS runs; EE is g_enabled
void PPCMfmsr(Cpu& c) { c.r[3] = g_msr | (g_enabled ? 0x8000u : 0); }
void PPCMtmsr(Cpu& c) {
    g_msr = c.r[3] & ~0x8000u;
    g_enabled = (c.r[3] & 0x8000u) != 0;
    deliver_interrupts(c);
}
void PPCSync(Cpu&) {}
void PPCHalt(Cpu&) {  // where exit() ends
    rt::log("the game exited");
    before_exit();
    rt::flush_log();
    std::fflush(nullptr);
    std::_Exit(0);  // the other threads are still at work: no static destructors
}
void PPCMfhid2(Cpu& c) { c.r[3] = g_hid2; }
void PPCMthid2(Cpu& c) { g_hid2 = c.r[3]; }

// ---- interrupts
std::deque<std::function<void(Cpu&)>> g_pending;
struct Timer {
    std::function<void()> poll;
    std::function<uint64_t()> deadline;
    bool exact;
};
std::vector<Timer> g_timers;
bool g_in_interrupt = false;
uint64_t g_polled_at = 0;  // when every timer source was last asked (time base; 0: ask now)
void OSDisableInterrupts(Cpu& c) {
    c.r[3] = g_enabled;
    g_enabled = false;
}
void OSEnableInterrupts(Cpu& c) {
    const bool was = g_enabled;
    g_enabled = true;
    deliver_restored(c);
    c.r[3] = was;
}
void OSRestoreInterrupts(Cpu& c) {
    const bool was = g_enabled;
    g_enabled = c.r[3] != 0;
    deliver_restored(c);
    c.r[3] = was;
}

// ---- interrupt handlers, by the OS's numbering (__OSDispatchInterrupt,
// 800E8C54): 0-4 memory protection, 5 audio DMA, 6 ARAM, 7 DSP, 8 audio
// streaming, 9-16 EXI (three for each of channels 0 and 1, two for channel
// 2), 17 CP, 18 PE token, 19 PE finish, 20 SI, 21 DVD, 22 the reset switch, 23
// PI error, 24 VI, 25 debugger, 26 high-speed port. The table is the OS's own,
// in low memory; a mask bit per interrupt, bit 31 for interrupt 0.
void __OSSetInterruptHandler(Cpu& c) {  // (interrupt, handler) -> the previous handler
    const uint32_t n = c.r[3] & 0xFFFFu;
    if (n >= 32) rt::fatal(&c, "__OSSetInterruptHandler(%u)", n);
    const uint32_t was = rt::peek32(kInterruptTable + 4 * n);
    rt::poke32(kInterruptTable + 4 * n, c.r[4]);
    c.r[3] = was;
}
void __OSGetInterruptHandler(Cpu& c) {
    const uint32_t n = c.r[3] & 0xFFFFu;
    c.r[3] = n < 32 ? rt::peek32(kInterruptTable + 4 * n) : 0;
}
// The OS keeps the devices' own enables in step with its mask: for the DSP
// group (5 audio DMA, 6 ARAM, 7 DSP) those are bits of the DSP control register.
void __OSMaskInterrupts(Cpu& c) {  // (mask) -> the mask before
    const uint32_t was = rt::peek32(kUserMask);
    set_mask(was | c.r[3]);
    c.r[3] = was;
}
uint32_t g_held = 0;  // lines held by the OS mask
std::array<uint64_t, 32> g_interrupt_generation{};  // invalidates queued deliveries when a line falls
void __OSUnmaskInterrupts(Cpu& c) {
    const uint32_t was = rt::peek32(kUserMask);
    set_mask(was & ~c.r[3]);
    for (uint32_t due = g_held & ~g_mask, n = 0; due; ++n)
        if (due & (0x80000000u >> n)) {
            due &= ~(0x80000000u >> n), g_held &= ~(0x80000000u >> n);
            raise_interrupt(n);
        }
    c.r[3] = was;
}

// ---- contexts: the guest's thread switching is native, so only the words in
// low memory are left, which lifted interrupt handlers set around their callbacks.
void OSSetCurrentContext(Cpu& c) {
    rt::poke32(kCurrentContext, c.r[3]);
    rt::poke32(kCurrentContextPhysical, c.r[3] & 0x3FFFFFFFu);
}
void OSGetCurrentContext(Cpu& c) { c.r[3] = rt::peek32(kCurrentContext); }
void OSClearContext(Cpu& c) {  // mode and state (+0x1A0, +0x1A2); it no longer owns the FPU
    rt::poke16(c.r[3] + 0x1A0, 0);
    rt::poke16(c.r[3] + 0x1A2, 0);
    if (rt::peek32(kFpuContext) == c.r[3]) rt::poke32(kFpuContext, 0);
}
void OSGetStackPointer(Cpu& c) { c.r[3] = c.r[1]; }
// The running thread's floating-point registers into a context: FPRs +0x90,
// FPSCR +0x194, the paired singles' second halves +0x1C8 (the crash screen's use).
void OSFillFPUContext(Cpu& c) {
    const uint32_t context = c.r[3];
    for (uint32_t i = 0; i < 32; ++i) {
        const uint64_t a = std::bit_cast<uint64_t>(c.ps0[i]), b = std::bit_cast<uint64_t>(c.ps1[i]);
        rt::poke32(context + 0x90 + 8 * i, static_cast<uint32_t>(a >> 32)), rt::poke32(context + 0x94 + 8 * i, static_cast<uint32_t>(a));
        rt::poke32(context + 0x1C8 + 8 * i, static_cast<uint32_t>(b >> 32)), rt::poke32(context + 0x1CC + 8 * i, static_cast<uint32_t>(b));
    }
    rt::poke32(context + 0x194, c.fpscr);
}

// The write-gather pipe's address register: writing it resets the pipe, as on
// the hardware (Dolphin: GPFifo::ResetGatherPipe).
void (*g_wpar_reset)() = nullptr;
void PPCMtwpar(Cpu&) {
    if (g_wpar_reset) g_wpar_reset();
}

// ---- caches: the host's are coherent, so only dcbz's zeroing is left to do.
void DCZeroRange(Cpu& c) {
    const uint32_t start = c.r[3] & ~31u, end = (c.r[3] + c.r[4] + 31) & ~31u;
    if (c.r[4]) std::memset(rt::guest_ptr(start), 0, end - start);
}

// ---- the locked cache: 16 KB at 0xE0000000 (the runtime backs it). Its DMA
// is a copy, done at once, so there's never a queue to wait for. Enabling it
// sets HID2's LCE bit, which code reads to know it's there: the movie decoder
// (THPVideoDecode, 800F0848) refuses to decode without it.
constexpr uint32_t kHid2Lce = 0x10000000u;
void LCEnable(Cpu&) { g_hid2 |= kHid2Lce; }
void LCDisable(Cpu&) { g_hid2 &= ~kHid2Lce; }
uint32_t blocks(uint32_t n) { return n == 0 ? 128 : n; }  // 0 means 128 blocks of 32 bytes
void store_locked_cache(Cpu& c, uint32_t block_count) {
    constexpr uint32_t kRam = 0x80000000u, kRamSize = 24u << 20;
    constexpr uint32_t kLockedCache = 0xE0000000u, kLockedCacheSize = 16u << 10;
    if (block_count == 0) return;
    // DMA uses the physical MEM1 address, regardless of which alias the caller uses.
    const uint32_t dest = c.r[3] & 0x3FFFFFFFu;
    const uint32_t src = c.r[4] - kLockedCache;
    const uint64_t bytes = uint64_t{block_count} * 32;
    if (dest + bytes > kRamSize || src + bytes > kLockedCacheSize)
        rt::fatal(&c, "locked cache store out of range (dest=%08X src=%08X blocks=%u)", c.r[3], c.r[4], block_count);
    std::memmove(rt::guest_ptr(kRam + dest), rt::guest_ptr(kLockedCache + src), static_cast<size_t>(bytes));
}
void LCStoreBlocks(Cpu& c) { store_locked_cache(c, blocks(c.r[5])); }
void LCStoreData(Cpu& c) {  // (dest, srcLC, bytes) -> DMA transactions issued
    const uint32_t n = static_cast<uint32_t>((uint64_t{c.r[5]} + 31) / 32);
    store_locked_cache(c, n);
    c.r[3] = (n + 127) / 128;
}

// ---- time: the time base counts at a quarter of the bus clock, from 1 January 2000 (time_base).
void OSGetTime(Cpu& c) {
    const uint64_t t = time_base();
    c.r[3] = static_cast<uint32_t>(t >> 32);
    c.r[4] = static_cast<uint32_t>(t);
}
void OSGetTick(Cpu& c) { c.r[3] = static_cast<uint32_t>(time_base()); }
void __OSGetSystemTime(Cpu& c) {  // the time base plus the offset in low memory (0 since boot)
    const uint64_t t = time_base() + (uint64_t{rt::peek32(kSystemTimeOffset)} << 32 | rt::peek32(kSystemTimeOffset + 4));
    c.r[3] = static_cast<uint32_t>(t >> 32);
    c.r[4] = static_cast<uint32_t>(t);
}

// OSTicksToCalendarTime(ticks (r3:r4), OSCalendarTime* (r5)): the time base
// (from 1 January 2000) as a date. OSCalendarTime is ten words: sec, min,
// hour, mday (1-31), mon (0-11), year, wday (0 = Sunday), yday (0-365), msec,
// usec.
void OSTicksToCalendarTime(Cpu& c) {
    const int64_t ticks = static_cast<int64_t>(uint64_t(c.r[3]) << 32 | c.r[4]);
    const uint32_t td = c.r[5];
    constexpr int64_t kPerSecond = int64_t(kTimerHz), kPerDay = kPerSecond * 86400;
    int64_t days = ticks / kPerDay, rest = ticks % kPerDay;
    if (rest < 0) rest += kPerDay, --days;
    const int64_t secs = rest / kPerSecond, sub = rest % kPerSecond;
    const int64_t z = days + days_from_civil(2000, 1, 1);
    int64_t year;
    unsigned mon, mday;
    civil_from_days(z, year, mon, mday);
    const auto put = [&](unsigned field, int64_t v) { rt::write32(c, td + 4 * field, static_cast<uint32_t>(v)); };
    put(0, secs % 60);
    put(1, secs / 60 % 60);
    put(2, secs / 3600);
    put(3, mday);
    put(4, mon - 1);
    put(5, year);
    put(6, ((z % 7) + 11) % 7);  // 1970-01-01 was a Thursday
    put(7, z - days_from_civil(year, 1, 1));
    put(8, sub * 1000 / kPerSecond);
    put(9, sub * 1000000 / kPerSecond % 1000);
}

// ---- reset. The game registers functions to run before a reset
// (OSRegisterResetFunction: an OSResetFunctionInfo is the function at +0 and
// its priority at +4); OSResetSystem (800E9D64) calls each with FALSE until
// all return TRUE, then each with TRUE, and resets. Here a hot reset or a
// restart starts the program again; a reset to the console's menu closes it.
std::vector<uint32_t> g_reset_functions;  // guest OSResetFunctionInfo, by priority
void OSRegisterResetFunction(Cpu& c) {
    const uint32_t info = c.r[3], priority = rt::peek32(info + 4);
    if (std::ranges::find(g_reset_functions, info) != g_reset_functions.end()) return;
    auto at = g_reset_functions.begin();
    while (at != g_reset_functions.end() && rt::peek32(*at + 4) <= priority) ++at;
    g_reset_functions.insert(at, info);
}
bool call_reset_functions(Cpu& c, bool final) {
    bool all = true;
    for (const uint32_t info : std::vector(g_reset_functions)) {
        c.r[3] = final;
        rt::call(c, rt::peek32(info));
        if (!c.r[3]) all = false;
    }
    return all;
}
[[noreturn]] void leave(const char* why) {
    rt::log("the game chose %s: closing", why);
    before_exit();
    rt::flush_log();
    std::fflush(nullptr);
    std::_Exit(0);  // the other threads are still at work: no static destructors
}
void OSResetSystem(Cpu& c) {  // (reset: 0 restart, 1 hot reset, 2 shutdown; resetCode; forceMenu)
    const uint32_t reset = c.r[3], code = c.r[4], menu = c.r[5];
    if (reset > 2) rt::fatal(&c, "OSResetSystem(%u, %08X, %u): unknown reset type", reset, code, menu);
    const Cpu saved = c;
    // As the OS's first call: no other thread runs while the reset functions
    // do, though interrupts come (what they wait for), at a lifted loop too.
    rt::call(c, build::at("OSDisableScheduler"));
    // Given ten seconds of the game's time, not a count of waits: each wait ends at the next
    // timer's deadline, which can be microseconds away (the audio counter's steps), so ten
    // thousand of them could pass in a fraction of a second on one machine and not on another.
    const uint64_t give_up = time_base() + 10 * kTimerHz;
    while (!call_reset_functions(c, false)) {
        if (time_base() >= give_up) {
            // The player's reset goes ahead all the same, as a console's switch would have it.
            for (const uint32_t info : g_reset_functions)
                rt::log("OSResetSystem: the reset function at %08X (priority %d) may not be ready after 10 s: resetting all the same",
                        rt::peek32(info), static_cast<int32_t>(rt::peek32(info + 4)));
            break;
        }
        poll_loop(c);  // what it waits for arrives as an interrupt
    }
    // A memory card write still under way (committed when its time is up, card.cpp) is let
    // finish, as the SDK's own card reset function (CARDInit's, which card.cpp replaces) would
    // have it: a reset during "Saving..." lost the save. (A write takes a second or so.)
    if (g_reset_waits_for)
        for (const uint64_t card_give_up = time_base() + 10 * kTimerHz; g_reset_waits_for() && time_base() < card_give_up;) poll_loop(c);
    set_interrupts_enabled(false);
    call_reset_functions(c, true);
    c = saved;
    if (reset == 2) leave("shutdown");
    if (reset == 1 && menu) leave("the console's menu");
    rt::log("the game chose to reset (code %08X): starting again", code);
    // The program started next reads the reset's code (OSGetResetCode): a hot reset's through the
    // reset register as given, a restart's from the reboot parameters with bit 31 set.
    char value[16];
    std::snprintf(value, sizeof value, "%08X", reset == 1 ? code : 0x80000000u | code);
#if defined(_WIN32)
    _putenv_s("MKDD_RESET_CODE", value);
#else
    setenv("MKDD_RESET_CODE", value, 1);
#endif
    rt::flush_log();
    std::fflush(nullptr);
    restart_program();
}
// 0 after a cold boot; after the game's own reset, the code it gave (OSResetSystem, above).
void OSGetResetCode(Cpu& c) {
    static const uint32_t code = [] {
        const char* given = std::getenv("MKDD_RESET_CODE");
        return given && *given ? static_cast<uint32_t>(std::strtoul(given, nullptr, 16)) : 0u;
    }();
    c.r[3] = code;
}
// The reset switch: the host says when it's held (os.hpp's g_reset_button).
void OSGetResetButtonState(Cpu& c) { c.r[3] = g_reset_button.load(std::memory_order_relaxed) ? 1 : 0; }
// OSGetResetSwitchState, as the SDK's: the switch reads pressed while held, and for 40 ms after it
// is let go (its own debounce, which the game's JUTGamePad::checkResetSwitch counts on to see a
// press from one frame to the next). A press the host saw that came and went between two looks
// is reported too, so a short tap resets as on the console.
uint32_t g_reset_presses_seen = 0;
uint64_t g_reset_held_until = 0;
void OSGetResetSwitchState(Cpu& c) {
    const uint32_t presses = g_reset_presses.load(std::memory_order_relaxed);
    const bool pressed = g_reset_button.load(std::memory_order_relaxed) || presses != g_reset_presses_seen;
    g_reset_presses_seen = presses;
    const uint64_t now = time_base();
    if (pressed) g_reset_held_until = now + kTimerHz / 25;  // 40 ms
    c.r[3] = pressed || now < g_reset_held_until ? 1 : 0;
}

const build::Native kReplacements[] = {
    // db.c
    {"DBInit", DBInit},
    {"DBPrintf", nothing},
    // OS.c
    {"OSInit", OSInit},
    {"OSGetConsoleType", OSGetConsoleType},
    {"OSRegisterVersion", OSRegisterVersion},
    // EXIUart.c and the debugger's console behind MSL's __write_console
    {"InitializeUART", InitializeUART},
    {"WriteUARTN", WriteUARTN},
    {"__TRK_write_console", returns_zero, "__TRK_write_console (no debugger)"},
    {"__read_console", returns_one, "__read_console (no debugger: an I/O error)"},  // stdin's read procedure, in MSL's FILE tables
    // OSError.c, OSFont.c, OSMemory.c
    {"OSPanic", OSPanic},
    {"OSSetErrorHandler", OSSetErrorHandler},
    {"OSGetFontEncode", OSGetFontEncode},
    {"OSGetPhysicalMemSize", OSGetPhysicalMemSize},
    {"OSProtectRange", OSProtectRange},
    // PPCArch.c
    {"PPCMfmsr", PPCMfmsr},
    {"PPCMtmsr", PPCMtmsr},
    {"PPCSync", PPCSync},
    {"PPCHalt", PPCHalt},
    {"PPCMfhid2", PPCMfhid2},
    {"PPCMthid2", PPCMthid2},
    {"PPCMtwpar", PPCMtwpar},
    // OSInterrupt.c
    {"OSDisableInterrupts", OSDisableInterrupts},
    {"OSEnableInterrupts", OSEnableInterrupts},
    {"OSRestoreInterrupts", OSRestoreInterrupts},
    {"__OSSetInterruptHandler", __OSSetInterruptHandler},
    {"__OSGetInterruptHandler", __OSGetInterruptHandler},
    {"__OSMaskInterrupts", __OSMaskInterrupts},
    {"__OSUnmaskInterrupts", __OSUnmaskInterrupts},
    // OSCache.c
    {"DCEnable", nothing},
    {"DCInvalidateRange", nothing},
    {"DCFlushRange", nothing},
    {"DCStoreRange", nothing},
    {"DCFlushRangeNoSync", nothing},
    {"DCStoreRangeNoSync", nothing},
    {"DCZeroRange", DCZeroRange},
    {"ICInvalidateRange", nothing},
    {"ICFlashInvalidate", nothing},
    {"ICEnable", nothing},
    {"LCEnable", LCEnable},
    {"LCDisable", LCDisable},
    {"LCStoreBlocks", LCStoreBlocks},
    {"LCStoreData", LCStoreData},
    {"LCQueueWait", nothing},
    // OSContext.c
    {"OSSetCurrentContext", OSSetCurrentContext},
    {"OSGetCurrentContext", OSGetCurrentContext},
    {"OSGetStackPointer", OSGetStackPointer},
    {"OSClearContext", OSClearContext},
    {"OSFillFPUContext", OSFillFPUContext},
    // OSReset.c, OSResetSW.c
    {"OSRegisterResetFunction", OSRegisterResetFunction},
    {"OSResetSystem", OSResetSystem},
    {"OSGetResetCode", OSGetResetCode},
    {"OSGetResetButtonState", OSGetResetButtonState},
    {"OSGetResetSwitchState", OSGetResetSwitchState},
    // OSRtc.c
    {"__OSLockSram", __OSLockSram},
    {"__OSLockSramEx", __OSLockSramEx},
    {"__OSUnlockSram", __OSUnlockSram},
    {"__OSUnlockSramEx", __OSUnlockSramEx},
    {"__OSSyncSram", __OSSyncSram},
    {"OSGetSoundMode", OSGetSoundMode},
    {"OSSetSoundMode", OSSetSoundMode},
    {"OSGetProgressiveMode", OSGetProgressiveMode, nullptr, true},  // NTSC's SDK
    {"OSSetProgressiveMode", OSSetProgressiveMode, nullptr, true},
    {"OSGetLanguage", OSGetLanguage, nullptr, true},  // PAL's
    {"OSGetEuRgb60Mode", OSGetEuRgb60Mode, nullptr, true},  // PAL's, where NTSC's SDK has the progressive mode's
    {"OSSetEuRgb60Mode", OSSetEuRgb60Mode, nullptr, true},
    {"OSGetWirelessID", OSGetWirelessID},
    {"OSSetWirelessID", OSSetWirelessID},
    {"OSGetGbsMode", OSGetGbsMode},
    {"OSSetGbsMode", OSSetGbsMode},
    // OSTime.c
    {"OSGetTime", OSGetTime},
    {"OSGetTick", OSGetTick},
    {"__OSGetSystemTime", __OSGetSystemTime},
    {"OSTicksToCalendarTime", OSTicksToCalendarTime},
};

}  // namespace

bool sram_eurgb60() { return (*rt::guest_ptr(kSramNtd) & 0x40) != 0; }

void set_console(unsigned language, bool stereo, bool progressive, bool eurgb60) {
    // The settings file is shared by every release: a language this disc hasn't (German on
    // the USA one) reads as its default, and each region's video flag only on its own.
    const qilin::Build& b = build::current();
    g_language = b.offers_language(language) ? language : b.default_language;
    g_stereo = stereo;
    g_progressive = b.video == qilin::Video::Ntsc && progressive;
    g_eurgb60 = b.video == qilin::Video::Pal && eurgb60;
}

std::span<const rt::Provided> os_replacements() {
    static std::vector<rt::Provided> at;  // (the running build's addresses)
    return build::resolve(kReplacements, at);
}

void post_interrupt(std::function<void(Cpu&)> work) { g_pending.push_back(std::move(work)); }

bool call_interrupt_handler(Cpu& c, uint32_t n) {
    if (g_mask & (0x80000000u >> n)) return false;
    const uint32_t h = rt::peek32(kInterruptTable + 4 * n);
    if (!h) {
        // The SDK's dispatcher returns to what was interrupted when nothing handles it: dropped,
        // said once a source.
        static uint32_t said = 0;
        if (!(said & (1u << n))) rt::log("interrupt %u has no handler: dropped, as the console's OS does", n);
        said |= 1u << n;
        return true;
    }
    guest_callback(c, h, n, rt::peek32(kCurrentContext));
    return true;
}
void raise_interrupt(uint32_t n) {
    const uint64_t generation = g_interrupt_generation[n];
    post_interrupt([n, generation](Cpu& c) {
        if (g_interrupt_generation[n] != generation) return;
        if (!call_interrupt_handler(c, n)) g_held |= 0x80000000u >> n;  // masked: held until it's unmasked
    });
}
void clear_interrupt(uint32_t n) {
    g_held &= ~(0x80000000u >> n);
    ++g_interrupt_generation[n];
}
bool interrupts_enabled() { return g_enabled; }
uint32_t interrupt_mask() { return g_mask; }

namespace {
const auto g_boot = std::chrono::steady_clock::now();
// On the console the time base counts from 1 January 2000, 00:00 local time
// (the boot ROM sets it from the clock chip and SRAM's counter bias), so
// OSGetTime is the date.
// Here: the PC's local time at start-up, then a steady clock.
const uint64_t g_epoch = [] {
    const std::time_t now = std::time(nullptr);
    // (Null for a time it can't convert: a clock that failed (time_t -1, which MSVC's localtime
    // refuses) or one set far outside its range. The console's clock starts at 2000 then.)
    const std::tm* const converted = now == std::time_t(-1) ? nullptr : std::localtime(&now);  // before any other thread
    if (!converted) return uint64_t{0};
    const std::tm local = *converted;
    const int64_t days = days_from_civil(local.tm_year + 1900, unsigned(local.tm_mon + 1), unsigned(local.tm_mday)) -
                         days_from_civil(2000, 1, 1);
    const int64_t seconds = days * 86400 + local.tm_hour * 3600 + local.tm_min * 60 + std::min(local.tm_sec, 59);
    return static_cast<uint64_t>(std::max<int64_t>(seconds, 0)) * kTimerHz;
}();
}  // namespace

// Days since 1970-01-01 of a date in the proleptic Gregorian calendar, and back
// (Howard Hinnant's algorithms: exact for every date, no tables).
int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}
void civil_from_days(int64_t z, int64_t& y, unsigned& m, unsigned& d) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = static_cast<int64_t>(yoe) + era * 400 + (m <= 2);
}

namespace {
// The time base's clock: the host's, less the menu's pauses and the stretches
// the host didn't run us (guest_clock.hpp).
GuestClock g_clock;
[[maybe_unused]] const bool g_clock_logged = (g_clock.on_gap = [](int64_t gap_ns) {
    rt::log("the host's clock moved %.1f s with nothing of the game running (the PC asleep, or the program stopped): "
            "the game's clock goes on from where it was", double(gap_ns) / 1e9);
}, true);
int64_t host_ns() noexcept { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - g_boot).count(); }
std::atomic<bool> g_pause_asked{false};  // for any reason below
bool g_menu_pause = false, g_background_pause = false, g_focus_pause = false, g_start_pause = false;  // under g_pause_lock
// Never destroyed: a guest thread parked on them at exit (the window closed
// from the menu) would block glibc's pthread_cond_destroy (see gpu.cpp).
std::mutex& g_pause_lock = *new std::mutex;
std::condition_variable& g_pause_cv = *new std::condition_variable;
bool g_parked = false;  // under g_pause_lock
}  // namespace

uint64_t time_base() {
    return g_epoch + static_cast<uint64_t>(g_clock.read(host_ns)) * 81u / 2000u;  // 40.5 MHz
}

uint64_t steady_ns_at(uint64_t t) {
    const int64_t since_boot = g_clock.host_at(static_cast<int64_t>((t - g_epoch) * 2000u / 81u));
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(g_boot.time_since_epoch()).count() + since_boot);
}

namespace {
void ask_pause(bool& reason, bool on) {
    {
        std::lock_guard l(g_pause_lock);
        reason = on;
        g_pause_asked.store(g_menu_pause || g_background_pause || g_focus_pause || g_start_pause, std::memory_order_relaxed);
    }
    g_pause_cv.notify_all();
}
}  // namespace

void request_pause(bool on) { ask_pause(g_menu_pause, on); }
void request_background_pause(bool on) { ask_pause(g_background_pause, on); }
void request_focus_pause(bool on) { ask_pause(g_focus_pause, on); }

bool game_parked() {
    std::lock_guard l(g_pause_lock);
    return g_parked;
}

void graphics_ready() {
    {
        const std::lock_guard l(g_pause_lock);
        g_graphics_ready.store(true, std::memory_order_relaxed);
    }
    ask_pause(g_start_pause, false);
}

void park_if_requested() {
    if (!g_graphics_ready.load(std::memory_order_relaxed) && g_first_picture.load(std::memory_order_relaxed)) {
        const std::lock_guard l(g_pause_lock);
        if (!g_graphics_ready.load(std::memory_order_relaxed)) g_start_pause = true, g_pause_asked.store(true, std::memory_order_relaxed);
    }
    if (!g_pause_asked.load(std::memory_order_relaxed)) return;
    std::unique_lock l(g_pause_lock);
    const bool froze = g_clock.freeze(host_ns);  // the time base stands still meanwhile
    g_parked = true;
    g_pause_cv.wait(l, [] { return !g_pause_asked.load(std::memory_order_relaxed); });
    g_parked = false;
    if (froze) g_clock.thaw(host_ns());
    l.unlock();
    g_pause_cv.notify_all();  // (the poll clock, which stood still as well)
}
// While the game is parked no deadline comes nearer: the poll clock waits for the pause's end, where it
// woke a few hundred times a second for nothing, for as long as a menu stood open or an app was away.
static void wait_while_parked() {
    if (!g_pause_asked.load(std::memory_order_relaxed)) return;
    std::unique_lock l(g_pause_lock);
    g_pause_cv.wait(l, [] { return !g_parked; });
}

void add_timer_source(std::function<void()> poll, std::function<uint64_t()> deadline, bool exact) {
    g_timers.push_back({std::move(poll), std::move(deadline), exact});
    g_polled_at = 0;  // (its first deadline isn't known yet: asked at the next safe point)
}
void on_wpar_write(void (*reset)()) { g_wpar_reset = reset; }

namespace {
// The last stretch before an exact deadline, awake, timed for the report (idle_spin_ns).
std::atomic<uint64_t> g_spin_ns{0}, g_spins{0};
struct Spin {
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    ~Spin() {
        g_spins.fetch_add(1, std::memory_order_relaxed);
        g_spin_ns.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()),
                            std::memory_order_relaxed);
    }
};
// How long before an exact deadline the OS's sleep is asked to end, the rest being spent awake: as
// much as its sleeps have lately come late on this machine, and a little. A fixed half millisecond
// (a quarter elsewhere than Windows) of a core was yielded away before each, sixty times a second
// and more, where most systems wake within a tenth. A later wake than allowed for raises it at once;
// it comes down slowly.
class SleepMargin {
public:
    explicit constexpr SleepMargin(int64_t most) : ns_(most), most_(most) {}
    std::chrono::nanoseconds get() const { return std::chrono::nanoseconds(ns_); }
    void woke(std::chrono::nanoseconds late) {
        const int64_t need = std::clamp<int64_t>(late.count() + kSpare, kLeast, most_);
        ns_ = need > ns_ ? need : ns_ - (ns_ - need) / 64;
    }
private:
#if defined(QILIN_ANDROID) || defined(QILIN_IOS)
    // (A phone's display shows what comes at its own refreshes: some hundredths of a millisecond late now and then
    // are nothing there, and the stretch awake, on a fast core, costs its battery.)
    static constexpr int64_t kSpare = 25'000, kLeast = 40'000;
#else
    static constexpr int64_t kSpare = 50'000, kLeast = 80'000;
#endif
    int64_t ns_, most_;
};
}  // namespace
uint64_t idle_spins() { return g_spins.load(std::memory_order_relaxed); }
uint64_t idle_spin_ns() { return g_spin_ns.load(std::memory_order_relaxed); }

#if defined(_WIN32)
// Windows: an event for wakes and, per thread, a high-resolution waitable
// timer (Windows 10 1803 and later) for the deadline: it ends within about
// half a millisecond of the time asked, where a condition variable's wait
// ends on the 1 ms timer tick, up to 2 ms late. So the yielding before a
// retrace is 0.5 ms of a core instead of 1.5.
namespace {
std::atomic<bool> g_idle_woken{false};
HANDLE idle_event() {
    static const HANDLE e = CreateEventW(nullptr, FALSE, FALSE, nullptr);  // auto-reset
    return e;
}
struct IdleTimer {
    HANDLE h = nullptr;
    bool fine = false;
    IdleTimer() {
        h = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        fine = h != nullptr;
        if (!h) h = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);  // older Windows: the 1 ms tick's
    }
    // (thread_local: closed as its thread ends. Before, every guest thread that ended left its
    // timers' handles behind for the rest of the run.)
    ~IdleTimer() {
        if (h) CloseHandle(h);
    }
    IdleTimer(const IdleTimer&) = delete;
    IdleTimer& operator=(const IdleTimer&) = delete;
};
// Whether a sleep ends within about half a millisecond of its time (else at a tick of the system's clock).
bool fine_idle_timer() {
    static const bool fine = IdleTimer().fine;
    return fine;
}
}  // namespace
static void idle_sleep_for(uint64_t ns, bool on_time) {
    using clock = std::chrono::steady_clock;
    const auto end = clock::now() + std::chrono::nanoseconds(ns);
    if (g_idle_woken.exchange(false, std::memory_order_acq_rel)) return;
    thread_local IdleTimer timer;
    static SleepMargin fine_margin(500'000);  // (the guest's threads only, one at a time)
    const auto slack = timer.fine ? fine_margin.get() : std::chrono::nanoseconds(1'500'000);
    const auto os_end = on_time ? end - std::chrono::duration_cast<clock::duration>(slack) : end;
    const HANDLE event = idle_event();
    for (auto now = clock::now(); now < os_end; now = clock::now()) {
        DWORD r = WAIT_FAILED;
        if (timer.h && event) {
            LARGE_INTEGER due;
            due.QuadPart = -std::max<int64_t>(1, std::chrono::duration_cast<std::chrono::nanoseconds>(os_end - now).count() / 100);
            if (SetWaitableTimer(timer.h, &due, 0, nullptr, nullptr, FALSE)) {
                const HANDLE both[2] = {event, timer.h};
                r = WaitForMultipleObjects(2, both, FALSE, INFINITE);
            }
        }
        if (r == WAIT_FAILED && event) {
            // A coarse wait still sleeps and responds to a wake if the precise timer is unavailable.
            const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(os_end - clock::now()).count();
            const auto ms = static_cast<DWORD>(std::clamp<int64_t>(remaining, 0, INFINITE - 1));
            r = WaitForSingleObject(event, ms);
        }
        if (r == WAIT_FAILED) {
            std::this_thread::sleep_until(os_end);
            break;
        }
        if (g_idle_woken.exchange(false, std::memory_order_acq_rel)) return;
        if (r == WAIT_OBJECT_0 + 1 && timer.fine && on_time) fine_margin.woke(clock::now() - os_end);
        if (r != WAIT_OBJECT_0) break;  // the timer or timeout: on to the last stretch
        // The event without the flag: a wake already taken. Wait on.
    }
    if (!on_time) return;
    const Spin spin;
    if (rest_until(g_idle_woken, end)) g_idle_woken.exchange(false, std::memory_order_acq_rel);  // the last stretch, as below
}
void wake_idle() {
    rt::g_poll_due.store(true, std::memory_order_release);  // (a guest thread busy in a loop sees it at its next back edge, and with it what it is raised for)
    g_idle_woken.store(true, std::memory_order_release);
    if (const HANDLE e = idle_event()) SetEvent(e);
}
#else
namespace {
// Never destroyed: a guest thread idling at exit waits on them (see gpu.cpp).
std::mutex& g_idle_lock = *new std::mutex;
std::condition_variable& g_idle_cv = *new std::condition_variable;
std::atomic<bool> g_idle_woken{false};  // written under g_idle_lock; read without it while yielding
// How early an OS sleep may end up late: within ~100 us.
constexpr auto kSleepSlack = std::chrono::nanoseconds(250'000);
constexpr bool fine_idle_timer() { return true; }
}  // namespace
static void idle_sleep_for(uint64_t ns, bool on_time) {
    using clock = std::chrono::steady_clock;
    const auto end = clock::now() + std::chrono::nanoseconds(ns);
#if defined(__linux__)
    // The kernel may end a sleep 50 us late to spare a wake: a microsecond for this thread, whose
    // lateness is yielded away instead.
    thread_local const bool fine = prctl(PR_SET_TIMERSLACK, 1000UL, 0UL, 0UL, 0UL) == 0;
    (void)fine;
#endif
    static SleepMargin margin(kSleepSlack.count());  // (the guest's threads only, one at a time)
    {
        std::unique_lock l(g_idle_lock);
        const auto os_end = on_time ? end - std::chrono::duration_cast<clock::duration>(margin.get()) : end;
        if (clock::now() < os_end &&
            !g_idle_cv.wait_until(l, os_end, [] { return g_idle_woken.load(std::memory_order_relaxed); }) && on_time)
            margin.woke(clock::now() - os_end);
        if (g_idle_woken.exchange(false, std::memory_order_relaxed) || !on_time) return;
    }
    // The last stretch: awake (cpu_rest.hpp) until the deadline or a wake. A retrace posted
    // a millisecond late is a frame paced a millisecond late; this costs at
    // most kSleepSlack of a core per deadline.
    const Spin spin;
    if (rest_until(g_idle_woken, end)) {
        std::lock_guard l(g_idle_lock);
        g_idle_woken.store(false, std::memory_order_relaxed);
    }
}
void wake_idle() {
    rt::g_poll_due.store(true, std::memory_order_release);  // (a guest thread busy in a loop sees it at its next back edge, and with it what it is raised for)
    {
        std::lock_guard l(g_idle_lock);
        g_idle_woken.store(true, std::memory_order_relaxed);
    }
    g_idle_cv.notify_all();
}
#endif

namespace {
std::atomic<uint64_t> g_idle_ns{0};
constexpr rt::flight::Stage kGameWork{"the game's code, and what the system's part of it asks of us", rt::flight::Kind::work};
constexpr rt::flight::Stage kGameIdle{"the game with nothing to run", rt::flight::Kind::idle};
constexpr rt::flight::Stage kClockIdle{"waiting for the next deadline", rt::flight::Kind::idle};
}
// ---- the poll clock (start_poll_clock): its thread sets rt::g_poll_due for
// lifted loops when the next deadline comes. The guest's thread publishes the
// deadline wherever it works it out, and sets the clock's alarm for it itself, so that
// the clock's thread is woken by the time alone. While every guest thread waits
// (idle_sleep) the alarm is off: the guest's own sleep ends at the same deadline, and
// there is no loop to tell. (The clock woke some 650 times a second, for five deadlines
// a retrace: at each, a millisecond after, at each sooner one published, and four
// milliseconds after the last.)
namespace {
std::atomic<uint64_t> g_poll_points{0}, g_clock_sets{0}, g_clock_wakes{0};
std::atomic<uint64_t> g_due_at{UINT64_MAX};  // the next deadline, as the guest's thread last published it
std::atomic<uint64_t> g_published_at{0};     // when (time base)
std::atomic<bool> g_clock_running{false};
constexpr uint64_t kClockRetry = kTimerHz / 1000, kClockStale = kTimerHz / 250;  // 1 ms, 4 ms
// Never destroyed: the clock thread is detached and may be waiting on it at exit.
PollAlarm& clock_alarm() {
    static PollAlarm& alarm = *new PollAlarm;
    return alarm;
}
std::mutex& g_alarm_lock = *new std::mutex;  // whoever sets the alarm last has seen the newest deadline
bool g_guest_idle = false;                   // (under g_alarm_lock)
std::atomic<uint64_t> g_alarm_for{0};        // the deadline the guest's thread last set it for; 0: none
std::atomic<uint64_t> g_alarm_due_ns{0};      // when it goes off, on the steady clock; 0: off, or no flight recorder
int64_t ticks_to_ns(uint64_t ticks) { return static_cast<int64_t>(std::min<uint64_t>(ticks, kTimerHz) * 2000 / 81); }

void set_alarm(uint64_t ticks) {
    const int64_t ns = ticks_to_ns(ticks);
    clock_alarm().set(ns);
    if (rt::flight::on()) {
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        g_alarm_due_ns.store(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count() + ns), std::memory_order_relaxed);
    }
}
void set_clock_alarm(uint64_t due, uint64_t now) {
    const std::lock_guard l(g_alarm_lock);
    // (4 ms from now at most: a timer may be set later without a word, see clock_main.)
    set_alarm(due > now ? std::min(due - now, kClockStale) : kClockRetry);
    g_alarm_for.store(due, std::memory_order_relaxed);
}
// `idling`: the guest's thread is about to sleep until it (or to look again): no loop runs meanwhile.
void publish_deadline(uint64_t t, uint64_t now, bool idling = false) {
    if (g_due_at.load(std::memory_order_relaxed) != t) g_due_at.store(t, std::memory_order_relaxed);
    g_published_at.store(now, std::memory_order_relaxed);
    if (idling || g_alarm_for.load(std::memory_order_relaxed) == t || !g_clock_running.load(std::memory_order_relaxed)) return;
    set_clock_alarm(t, now);
}
}  // namespace

void idle_sleep(uint64_t ns, bool on_time) {
    const bool clocked = g_clock_running.load(std::memory_order_relaxed);
    if (clocked) {
        const std::lock_guard l(g_alarm_lock);
        g_guest_idle = true;
        clock_alarm().clear();
        g_alarm_due_ns.store(0, std::memory_order_relaxed);
        g_alarm_for.store(0, std::memory_order_relaxed);
    }
    rt::flight::begin(kGameIdle);
    const auto t0 = std::chrono::steady_clock::now();
    idle_sleep_for(ns, on_time);
    rt::flight::woke(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t0.time_since_epoch()).count()) + ns);
    rt::flight::begin(kGameWork);
    g_idle_ns.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()),
                        std::memory_order_relaxed);
    if (clocked) {
        {
            const std::lock_guard l(g_alarm_lock);
            g_guest_idle = false;
        }
        set_clock_alarm(g_due_at.load(std::memory_order_relaxed), time_base());
    }
}
uint64_t idle_time_ns() { return g_idle_ns.load(std::memory_order_relaxed); }

void note_deadline(uint64_t t) {
    if (t < g_due_at.load(std::memory_order_relaxed)) publish_deadline(t, time_base());
}

namespace {
// Exact deadlines apart by less than kNear from an earlier one that isn't: that one is met on time too, as a sleep that
// ends late (half a millisecond, a clock's tick where there is only that) would make the exact one late with it. Closer
// than kTogether, one sleep and one last stretch do for both: the first is no later than its own sleep may end.
constexpr uint64_t kTogether = kTimerHz / 2000, kNear = kTimerHz / 1000, kNearCoarse = kTimerHz / 500;
uint64_t find_timer_deadline(bool idling, bool* exact) {
    uint64_t t = UINT64_MAX, t_exact = UINT64_MAX;
    for (const auto& timer : g_timers) {
        const uint64_t d = timer.deadline();
        t = std::min(t, d);
        if (timer.exact) t_exact = std::min(t_exact, d);
    }
    const uint64_t now = time_base();
    publish_deadline(t, now, idling);
    if (!idling) return t;
    const bool fine = fine_idle_timer();
    *exact = t_exact != UINT64_MAX && t_exact - t <= (fine ? kNear : kNearCoarse);
    return *exact && fine && t > now && t_exact - t <= kTogether ? t_exact : t;
}
}  // namespace
uint64_t next_timer_deadline(bool& exact) { return find_timer_deadline(true, &exact); }
uint64_t next_timer_deadline() { return find_timer_deadline(false, nullptr); }
bool has_pending_interrupts() { return !g_pending.empty(); }
void set_interrupts_enabled(bool on) { g_enabled = on; }
bool in_interrupt() { return g_in_interrupt; }

namespace {
void poll_timers(uint64_t now) {
    g_poll_now = now;
    for (const auto& timer : g_timers) timer.poll();
    g_poll_now = 0;
}

// The guest turns interrupts on after every few instructions of its libraries' locks, thousands of
// times a frame, and nothing is due at nearly all of them. The soonest deadline is known (g_due_at,
// kept by whoever sets a timer), and a device with something new raises g_poll_due: so one look at
// the clock answers for all the sources, which were each called, most reading the clock again. A
// source whose deadline moved without a word is still asked every tenth of a millisecond.
constexpr uint64_t kPollTrusted = kTimerHz / 10000;
bool nothing_due() {
    if (!g_pending.empty() || rt::g_poll_due.load(std::memory_order_relaxed)) return false;
    const uint64_t now = time_base();
    return now < g_due_at.load(std::memory_order_relaxed) && now - g_polled_at < kPollTrusted;
}

bool run_pending(Cpu& c) {
    // (Lowered before the sources are asked: what is raised meanwhile stays for the next time.)
    if (rt::g_poll_due.load(std::memory_order_relaxed)) rt::g_poll_due.exchange(false);
    g_polled_at = time_base();
    poll_timers(g_polled_at);
    bool ran = false;
    while (!g_pending.empty()) {
        auto work = std::move(g_pending.front());
        g_pending.pop_front();
        g_enabled = false;  // handlers run with interrupts off
        g_in_interrupt = true;
        work(c);
        g_in_interrupt = false;
        g_enabled = true;
        ran = true;
    }
    // Handlers set timers (the next audio DMA): published for the poll clock. A deadline that has
    // passed is over too: the next one takes its place.
    if (ran || g_due_at.load(std::memory_order_relaxed) <= g_polled_at) next_timer_deadline();
    return ran;
}
}  // namespace

void deliver_interrupts(Cpu& c) {
    if (!g_enabled || g_in_interrupt || nothing_due()) return;
    if (run_pending(c)) preempt(c);
}

// The timer sources publish when the next of them is due, and whatever comes from another thread
// sets g_poll_due (wake_idle). Before the one and without the other there is nothing to ask them,
// but for something set without a word: hence once in a quarter of a millisecond all the same.
// (Asking them reads the host's clock several times, a fifth of the sound thread's work in Wii Sports Resort.)
// Until set_between_polls they are asked every time: the GPU's source also sends the pipe's last
// bursts on, and something has to do that in between.
namespace {
void (*g_between_polls)() = nullptr;
uint64_t g_sources_asked = 0;  // when deliver_restored last asked them (the guest's threads run one at a time)
}  // namespace
void set_between_polls(void (*work)()) { g_between_polls = work; }
void deliver_restored(Cpu& c) {
    if (!g_enabled || g_in_interrupt) return;
    if (!g_between_polls || rt::g_poll_due.load(std::memory_order_relaxed) || has_pending_interrupts()) return deliver_interrupts(c);
    const uint64_t now = time_base();
    if (now < g_due_at.load(std::memory_order_relaxed) && now - g_sources_asked < kTimerHz / 4000) {
        g_between_polls();
        return;
    }
    g_sources_asked = now;
    if (run_pending(c)) preempt(c);
    else next_timer_deadline();  // (published anew: the next calls go by it)
}

namespace {
std::atomic<bool> g_masked_poll_report{false};
}
void request_masked_poll_report() { g_masked_poll_report.store(true, std::memory_order_release); }

void poll_loop(Cpu& c) {
    if (g_enabled && !g_in_interrupt) {
        if (run_pending(c)) {
            preempt(c);
            return;
        }
    } else {
        poll_timers(time_base());  // the hardware's state moves on; delivery waits
        // A game standing still in a loop with interrupts off (the AI library's timing of the
        // sample counter, issue #7) never takes the retrace that would report it: said here.
        if (g_masked_poll_report.load(std::memory_order_relaxed) && g_masked_poll_report.exchange(false, std::memory_order_acq_rel)) {
            rt::log("the game's thread is in a loop polling the hardware with interrupts %s (lr %08X); its threads:",
                    g_in_interrupt ? "being handled" : "off", c.lr);
            log_threads();
        }
    }
    // Nothing came: wait for the next timed event, a millisecond at most, rather than spin.
    // Only a timer's own deadline needs meeting on time; the millisecond is a bound. Every
    // timer's, exact or not: a loop polling the hardware may be timing it (the SDK's AI
    // initialisation measures the sample counter's steps, and retries for seconds while
    // they come late).
    const uint64_t now = time_base(), timer = next_timer_deadline(), next = std::min(timer, now + kTimerHz / 1000);
    if (next > now) idle_sleep((next - now) * 2000 / 81, next == timer);
}

uint64_t poll_point_count() { return g_poll_points.load(std::memory_order_relaxed); }
uint64_t poll_clock_wakes() { return g_clock_wakes.load(std::memory_order_relaxed); }
uint64_t poll_clock_count() { return g_clock_sets.load(std::memory_order_relaxed); }

void poll_point(Cpu& c) {
    rt::g_poll_due.exchange(false);  // (before the sources are asked, as in run_pending)
    g_poll_points.fetch_add(1, std::memory_order_relaxed);
    if (!g_enabled || g_in_interrupt) poll_timers(time_base());
    else if (run_pending(c)) preempt(c);
    next_timer_deadline();  // published: the clock's next wait
}

namespace {
void clock_main() {
    rt::prepare_crash_stack();  // (a crash here: a report, as on the game's threads)
    run_on_any_core();
    set_this_thread_priority(Priority::high);  // late, it makes a deadline late
    rt::set_thread_role("the poll clock");
    const auto set = [] {
        rt::g_poll_due.store(true, std::memory_order_relaxed);
        g_clock_sets.fetch_add(1, std::memory_order_relaxed);
    };
    for (uint64_t flagged_stale = UINT64_MAX;;) {
        // For the flight recorder it is the witness of whether the system runs us on time: it does next to nothing itself.
        rt::flight::begin(kClockIdle);
        clock_alarm().wait();
        if (const uint64_t due_ns = g_alarm_due_ns.load(std::memory_order_relaxed)) rt::flight::woke(due_ns);
        g_clock_wakes.fetch_add(1, std::memory_order_relaxed);
        wait_while_parked();
        const std::lock_guard l(g_alarm_lock);
        if (g_guest_idle) continue;  // (the alarm is off until the guest's thread wakes)
        const uint64_t now = time_base(), due = g_due_at.load(std::memory_order_relaxed);
        const uint64_t published = g_published_at.load(std::memory_order_relaxed);
        uint64_t until;
        if (now >= due) {
            // Due: the flag, and again a millisecond after the guest takes it
            // while it stays undelivered (the guest has interrupts off). Not
            // taken: the guest's thread is asleep or parked, and wakes itself.
            if (rt::g_poll_due.load(std::memory_order_relaxed)) {
                until = now + kClockStale;
            } else {
                set();
                until = now + kClockRetry;
            }
        } else if (now >= published + kClockStale && flagged_stale != published) {
            // Nothing published for 4 ms: a timer may have been set since
            // without a word (an audio DMA started by the game's own code).
            set();
            flagged_stale = published;
            until = due;
        } else {
            until = flagged_stale == published ? due : std::min(due, published + kClockStale);
        }
        set_alarm(until - now);
    }
}
}  // namespace

void start_poll_clock() {
    // MKDD_POLL=0: no safe points in loops, as before them; MKDD_POLL=ms: the
    // flag every millisecond, deadline or not (development: to measure against).
    const char* mode = std::getenv("MKDD_POLL");
    if (mode && std::strcmp(mode, "0") == 0) return;
    if (mode && *mode && std::strcmp(mode, "ms") != 0) rt::log("MKDD_POLL=%s: expected 0 or ms; the poll clock as normal", mode);
    if (mode && std::strcmp(mode, "ms") == 0) {
        std::thread([] {
            rt::prepare_crash_stack();
            for (;;) {
                clock_alarm().set(1'000'000);
                clock_alarm().wait();
                rt::g_poll_due.store(true, std::memory_order_relaxed);
                g_clock_sets.fetch_add(1, std::memory_order_relaxed);
            }
        }).detach();
        return;
    }
    clock_alarm().set(0);  // (its first look)
    g_clock_running.store(true, std::memory_order_relaxed);
    rt::needed_thread("the game's clock", clock_main).detach();
}

bool deliver_interrupts_idle(Cpu& c) {
    const bool was = g_enabled;
    g_enabled = true;
    const bool ran = run_pending(c);
    g_enabled = was;
    return ran;
}

void guest_callback(Cpu& c, uint32_t fn, uint32_t a0, uint32_t a1) {
    const Cpu saved = c;
    // A frame of its own below the interrupted code's, chained to it for backtraces.
    c.r[1] = (saved.r[1] - 0x100u) & ~15u;
    rt::poke32(c.r[1], saved.r[1]);
    c.r[3] = a0;
    c.r[4] = a1;
    c.lr = 0;
    rt::call(c, fn);
    c = saved;
}

uint32_t guest_call(Cpu& c, uint32_t fn, uint32_t a0, uint32_t a1) {
    const Cpu saved = c;
    c.r[1] = (saved.r[1] - 0x100u) & ~15u;
    rt::poke32(c.r[1], saved.r[1]);
    c.r[3] = a0;
    c.r[4] = a1;
    c.lr = 0;
    rt::call(c, fn);
    const uint32_t result = c.r[3];
    c = saved;
    return result;
}

}  // namespace mkdd
