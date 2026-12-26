// The DSP and the audio interface, as registers (GameCube).
//
// DSP (0xCC005000, 16-bit registers; a 32-bit access is two of them, high
// half first):
//   00/02 mail to the DSP (writing the low half sends it; bit 15 of the high
//   half reads set until the DSP has taken it), 04/06 mail from the DSP (bit
//   15 set while unread; reading the low half takes it),
//   0A control: 0 reset, 1 interrupt the DSP, 2 halt, 3/4 AI DMA flag/enable,
//   5/6 ARAM flag/enable, 7/8 DSP flag/enable, 9 ARAM DMA busy, 10 init code,
//   11 init. Writing 1 to a flag clears it. The PI's DSP line is raised while
//   any flag is set with its enable.
//   12 ARAM size, 16 mode (bit 0 reads set: ready), 1A refresh,
//   20/22 ARAM DMA main-memory address, 24/26 its ARAM address, 28/2A its
//   length in bytes (bit 15 of 28: from ARAM); writing 2A starts a timed DMA,
//   30/32 audio DMA source, 36 bit 15 enable and bits 0-14 its length in
//   32-byte blocks, 3A blocks left.
//
// The DSP's program is run, not imitated: the game's microcode is lifted to
// C++ at build time (recomp/src/dsp) and runs on dsp_core.hpp's DSP each time
// the CPU gives it something to do (a mail sent or taken, the interrupt, the
// halt released) and until it can only wait again: inside the register access,
// on the game's thread, so the game's busy-waits end at once and a run is the
// same every time. MKDD_DSP_THREAD=1 runs it on a host thread of its own
// instead ("the DSP's thread", below): an experiment, off by default, because
// it only pays where a core is free for it (docs/audio.md has the numbers). The DSP's ROM
// isn't here: what its loader does for the CPU and for a switch of tasks is
// written below, from what libogc and the games' own code do with it.
//
// ARAM, the 16 MB behind the DSP, is here (aram_base): the microcode reads
// and writes it through the accelerator, the AR library through the DMA
// registers above or directly.
//
// The audio DMA plays 32-byte blocks (8 stereo samples, right then left,
// big-endian) at the AI's DMA rate; when the last block of a buffer has
// played it reloads from the source registers and raises the AI DMA flag.
// JAudio answers that flag by queueing the next buffer and asking the DSP
// for the next frame, so this clock drives all of the sound.
//
// AI (0xCC006C00, 32-bit): 00 control (0 counter run, 1 stream rate,
// 2 interrupt enable, 3 interrupt flag, 4 interrupt valid, 5 counter reset,
// 6 DMA rate: 1 32 kHz, 0 48 kHz), 04 volume, 08 sample counter, 0C
// interrupt timing.
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <memory>
#include <optional>
#include <mutex>
#include <numeric>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "audio.hpp"
#include "dsp_compare.hpp"
#include "dsp_core.hpp"
#include "hw.hpp"
#include "os.hpp"
#include "priority.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/flight.hpp"
#include "qilin/rt/pause.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/thread.hpp"

namespace mkdd {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

constexpr uint16_t kReset = 1u << 0, kHalt = 1u << 2, kAid = 1u << 3, kAram = 1u << 5, kDspFlag = 1u << 7;
constexpr uint16_t kAramBusy = 1u << 9;
constexpr uint16_t kInitCode = 1u << 10, kInit = 1u << 11;
constexpr uint16_t kFlags = kAid | kAram | kDspFlag;
constexpr uint16_t kMicrocodeBits = 0x0C07;  // reset, assert, halt, init code, init: the DSP's side

AudioStats g_stats;
bool g_trace = false;  // MKDD_AUDIO_DUMP or MKDD_AUDIO_TRACE
AudioSink g_sink = nullptr;
void* g_sink_user = nullptr;

// The DSP's side.
enum class Microcode { Rom, Init, Lifted };
std::atomic<Microcode> g_ucode{Microcode::Rom};
dsp::Core g_core;
struct Free {
    void operator()(uint8_t* p) const { std::free(p); }
};
std::unique_ptr<uint8_t[], Free> g_aram;
uint16_t g_dsp_bits = kHalt | kInit;  // control as the DSP keeps it
uint16_t g_cpu_mail_high = 0;        // the CPU's mailbox, high half as written

// The boot and control part of the DSP (the CPU's side of it: libogc's dsp.c and system.c, and the
// games' own OS code, are what these follow).
constexpr uint32_t kRomGreeting = 0x8071FEEDu;   // the ROM's loader is ready (libogc's boot task checks for it)
constexpr uint32_t kInitGreeting = 0x80544348u;  // what the OS's 128-byte test program sends
uint32_t g_greeting = 0;  // the new program's first mail while the DSP hasn't run yet to send it; 0: none
// How long the init code bit reads set. The OS and libogc only wait for it to clear, with no bound
// either way, so any short time does: a microsecond, long enough for the set bit to be seen.
constexpr uint64_t kInitCodeTicks = kTimerHz / 1000000;
uint64_t g_init_code_end = 0;  // the time base at which it clears
// What the ROM's loader has been told of the image to boot.
struct Loader {
    uint32_t parameter = 0;  // the name mailed last, whose value comes next; 0: a name comes next
    uint32_t image = 0;      // in main memory
    uint32_t bytes = 0;
};
Loader g_loader;

// The CPU's side.
uint16_t g_control = 0;
bool g_line_posted = false;
uint16_t g_ar[13] = {0, 0, 1, 0, 156};  // info, mode ready, refresh at 156 MHz, DMA registers
uint64_t g_aram_end = 0;

// Audio DMA.
uint32_t g_dma_source = 0;
uint16_t g_dma_control = 0;  // bit 15 enable, bits 0-14 blocks
uint32_t g_dma_current = 0, g_dma_blocks = 0;
uint64_t g_dma_t0 = 0;       // time base when this buffer last started or changed rate
uint64_t g_dma_position = 0;  // frames already played, scaled by kTimerHz to retain partial frames
uint32_t g_dma_rate = 32000;
constexpr uint64_t kDmaLateLimit = kTimerHz / 10;
uint64_t g_dma_ticks = 0;     // ticks remaining when this buffer last started or changed rate

// AI.
constexpr uint32_t kAiPlay = 1, kAiIrqEnable = 4, kAiIrqFlag = 8, kAiIrqHold = 16;
constexpr uint32_t kAiIrq = 8;
constexpr uint32_t kAiOsMask = 0x80000000u >> kAiIrq;
uint32_t g_ai_control = 0, g_ai_volume = 0, g_ai_counter = 0, g_ai_timing = 0;
uint64_t g_ai_counter_t0 = 0;
uint64_t g_ai_compare_at = UINT64_MAX;
bool g_ai_line_posted = false;
// When the game last read the running sample counter. While it reads it
// (a loop waiting for its next step), that step is a timer deadline (deadline below).
std::optional<uint64_t> g_ai_counter_read;
constexpr uint64_t kAiCounterWatch = kTimerHz / 10000;  // 100 us: longer than a step, at 32 kHz 31 us

// Lateness, to tell a busy host from a fault of ours (time-base ticks; the worst since last asked):
// the longest stretch without the timers being polled at all (the game's thread not running, or
// running with no safe point), how late a finished DMA buffer was noticed, and how long JAudio
// took from the AI DMA interrupt to asking the DSP for the next frame.
uint64_t g_last_poll = 0, g_poll_gap_worst = 0, g_dma_late_worst = 0, g_aid_raised = 0, g_request_worst = 0;

uint64_t dma_buffer_end() { return uint64_t(g_dma_blocks) * 8 * kTimerHz; }
void update_dma_duration() { g_dma_ticks = (dma_buffer_end() - g_dma_position + g_dma_rate - 1) / g_dma_rate; }
uint64_t dma_end() { return g_dma_t0 + g_dma_ticks; }
uint64_t dma_position_at(uint64_t now) {
    const uint64_t elapsed = now <= g_dma_t0 ? 0 : now - g_dma_t0;
    if (elapsed >= g_dma_ticks) return dma_buffer_end();
    return g_dma_position + elapsed * g_dma_rate;
}

// --- interrupts ---

uint32_t os_interrupt_for(uint16_t flag) { return flag == kAid ? 5 : flag == kAram ? 6 : 7; }
uint16_t active() { return (g_control >> 1) & g_control & kFlags; }

void service(Cpu& c) {
    for (int round = 0; round < 64; ++round) {
        const uint16_t a = active();
        if (!a) break;
        bool ran = false;
        for (uint16_t flag : {kAid, kAram, kDspFlag})
            if ((a & flag) && call_interrupt_handler(c, os_interrupt_for(flag))) {
                ran = true;
                break;
            }
        if (!ran) break;  // masked by the OS: poll() posts it again when that changes
        if (round == 63) rt::fatal(&c, "the DSP interrupt (control %04X) is still raised after its handler ran 64 times", g_control);
    }
    g_line_posted = false;
}
void update_line() {
    if (g_line_posted || !active()) return;
    g_line_posted = true;
    post_interrupt(service);
}
void raise_flag(uint16_t flag) {
    g_control |= flag;
    update_line();
}

// --- the DSP's thread ---
//
// One worker runs the microcode whenever the game's side has kicked it, and parks when the
// microcode can only wait. What the game can see of the DSP stays exact where the game looks:
// a read of either mailbox's "waiting" bit first lets the DSP get as far as it can by itself
// (settle_until), so a busy-wait on a mail ends on its first poll, as when the microcode ran
// inside the register access. What changes is only when the DSP's interrupt arrives: when the
// work is done, at the game thread's next safe point, instead of at once.
// After working, the worker spins for a moment before it sleeps: the game's side sends its
// mails in bursts, and waking a sleeping thread for each would cost more than the work.

bool g_threaded = false;
// Never destroyed: the worker is detached and may be waiting on them at exit,
// where glibc's pthread_cond_destroy would block (see gpu.cpp).
std::mutex& g_dsp_mutex = *new std::mutex;
std::condition_variable& g_dsp_wake = *new std::condition_variable;
bool g_dsp_asleep = false;                // (under the mutex) the worker waits on g_dsp_wake
// The game's side counts its kicks; the worker, after each run, the kicks it had seen before it.
// Work is pending, or the worker inside the microcode, while the two differ: only the worker
// makes them equal, and only after a whole run begun after the last kick, so the game's thread
// never sees the DSP idle while the worker is about to run (as a flag cleared and set again by
// the worker could show it).
std::atomic<uint64_t> g_dsp_kicks{0}, g_dsp_done{0};
bool dsp_work() { return g_dsp_kicks.load() != g_dsp_done.load(); }
std::atomic<bool> g_dsp_irq{false};       // the microcode asked for the CPU's interrupt
std::atomic<uint64_t> g_dsp_ns{0}, g_dsp_runs{0}, g_dsp_mails_out{0};
uint64_t g_settle_ns = 0, g_settle_worst_ns = 0, g_wakes = 0;  // (the game's thread's)

// MKDD_DSP_COMPARE=1: every run of the DSP made twice, as lifted and with the native routines, the
// two compared, and the game stopped at the first difference with what it was. MKDD_DSP_RECORD=<file>:
// that, and what the game gives the DSP written down for mkdd_dsp_check --replay (game data: keep it
// out of the repository). For development; both slow the sound's work to more than twice the lifted one's.
struct Checked {
    dsp::Comparison comparison;
    dsp::Recorder recorder;
};
Checked* g_checked = nullptr;  // (never destroyed: the game's thread may still run at exit, when the C library closes the file)
constexpr uint64_t kMostRecorded = 512u << 20;

void start_comparison() {
#if defined(_WIN32)
    const wchar_t* const record = _wgetenv(L"MKDD_DSP_RECORD");
#else
    const char* const record = std::getenv("MKDD_DSP_RECORD");
#endif
    const char* const compare = std::getenv("MKDD_DSP_COMPARE");
    if (!(record && *record) && !(compare && compare[0] == '1')) return;
    if (g_threaded) {
        rt::log("dsp: MKDD_DSP_COMPARE and MKDD_DSP_RECORD need the DSP on the game's thread: without MKDD_DSP_THREAD");
        return;
    }
    g_checked = new Checked;
    if (record && *record) {
        const std::filesystem::path path(record);
        if (g_checked->recorder.start(rt::open_file(path, "wb"), kMostRecorded)) {
            g_checked->comparison.recorder = &g_checked->recorder;
            g_aram_written = [](uint32_t at, const uint8_t* data, uint32_t bytes) { g_checked->recorder.aram(at, data, bytes); };
        } else {
            rt::log("dsp: MKDD_DSP_RECORD: can't write %s", qilin::utf8_path(path).c_str());
        }
    }
    rt::log("dsp: every run compared with the lifted microcode%s", g_checked->recorder.on() ? ", and recorded" : "");
}
void run_compared() {
    const bool recording = g_checked->recorder.on();
    if (const std::string what = g_checked->comparison.run(g_core); !what.empty()) {
        g_checked->recorder.close();
        rt::fatal(nullptr, "MKDD_DSP_COMPARE: the native sound routines differ from the lifted microcode: %s", what.c_str());
    }
    if (recording && !g_checked->recorder.on()) rt::log("dsp: MKDD_DSP_RECORD: the recording ends here (the file is full, or can't be written)");
    if (const uint64_t runs = g_checked->comparison.runs(); runs == 1000 || runs % 100000 == 0)
        rt::log("dsp: %llu runs compared, native and lifted agree", static_cast<unsigned long long>(runs));
}

void run_core() {
    g_dsp_runs.fetch_add(1, std::memory_order_relaxed);
    if (g_checked) [[unlikely]] return run_compared();
    if (g_trace) {
        const auto t0 = std::chrono::steady_clock::now();
        g_core.run();
        g_dsp_ns.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()),
                           std::memory_order_relaxed);
    } else {
        g_core.run();
    }
}

void dsp_thread() {
    rt::prepare_crash_stack();  // (a crash here: a report, as on the game's threads)
    run_on_any_core();
    set_this_thread_priority(Priority::high);
    rt::set_thread_role("the DSP worker (the sound microcode)");
    static constexpr rt::flight::Stage kSound{"the sound's microcode", rt::flight::Kind::work}, kAsleep{"no sound to make", rt::flight::Kind::idle};
    for (;;) {
        if (const uint64_t kicks = g_dsp_kicks.load(); kicks != g_dsp_done.load()) {
            run_core();
            g_dsp_done.store(kicks);  // (a kick during the run leaves them different: run again)
            continue;
        }
        // Nothing to do: stay awake for a quarter of a millisecond, then sleep.
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(250);
        bool found = false;
        while (std::chrono::steady_clock::now() < until) {
            for (int i = 0; i < 64 && !found; ++i) found = dsp_work();
            if (found) break;
            rt::cpu_pause();  // (a yield gave the core away for milliseconds on a busy computer, and the game then waited for the sound: pause.hpp)
        }
        if (found) continue;
        std::unique_lock lock(g_dsp_mutex);
        g_dsp_asleep = true;
        rt::flight::begin(kAsleep);
        g_dsp_wake.wait(lock, [] { return dsp_work(); });
        rt::flight::begin(kSound);
        g_dsp_asleep = false;
    }
}
// The game's side changed something the microcode may be waiting for.
void kick() {
    g_dsp_kicks.fetch_add(1);
    bool asleep;
    {
        std::lock_guard lock(g_dsp_mutex);
        asleep = g_dsp_asleep;
    }
    if (asleep) {
        ++g_wakes;
        g_dsp_wake.notify_one();
    }
}
// Wait until `done()` or the DSP can do no more by itself.
template <class Done>
void settle_until(Done done) {
    if (!g_threaded || done() || !dsp_work()) return;
    const auto t0 = g_trace ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    static constexpr rt::flight::Stage kSettle{"the sound's thread, to finish what the game asks about", rt::flight::Kind::wait};
    for (unsigned spins = 0; !done() && dsp_work(); ++spins)
        if (spins > 200) {
            const rt::flight::Scope held(kSettle);
            // The worker is of this thread's priority and takes a core of a lesser one's by itself: this one
            // is kept for a while, then offered (one processor, or every one of them with such a thread).
            const auto kept = std::chrono::steady_clock::now() + std::chrono::microseconds(500);
            while (!done() && dsp_work()) {
                if (std::chrono::steady_clock::now() < kept) rt::cpu_pause();
                else std::this_thread::yield();
            }
            break;
        }
    if (g_trace) {
        const uint64_t ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        g_settle_ns += ns;
        g_settle_worst_ns = std::max(g_settle_worst_ns, ns);
    }
}
// Stop the worker inside the microcode, wherever it is, for a change it must not run across (reset).
void settle_stopped() {
    if (!g_threaded) return;
    g_core.stop = true;
    settle_until([] { return false; });
    g_core.stop = false;
}

// --- the DSP's side ---

constexpr uint16_t kAssert = 1u << 1;

void mail_from_dsp(uint32_t mail) {
    g_dsp_mails_out.fetch_add(1, std::memory_order_relaxed);
    g_core.dsp_mail = mail | 0x80000000u;
}

// The ROM's loader or the OS's test program takes over: nothing of the program before stays, its
// mails neither (the OS checks that none waits after a reset). The new one's greeting waits until
// the DSP runs: a halted DSP sends nothing, and the OS checks that too.
void set_microcode(Microcode m) {
    g_ucode = m;
    g_core.program = nullptr;
    g_core.ext_int = false;
    g_core.cpu_mail = 0;
    g_core.dsp_mail = 0;
    g_loader = {};
    g_greeting = m == Microcode::Rom ? kRomGreeting : kInitGreeting;
    if (g_checked) g_checked->comparison.resync();
}

const dsp::Program* find_program(Cpu* c, uint32_t address, uint32_t length, uint32_t* hash) {
    *hash = dsp::ector_hash(dsp::physical(c, address, length), length);
    for (size_t i = 0; i < dsp::g_program_count; ++i)
        if (dsp::g_programs[i].hash == *hash && dsp::g_programs[i].bytes == length) return &dsp::g_programs[i];
    return nullptr;
}
void load_image(Cpu* c, const dsp::Program* p, uint32_t address) {
    const uint8_t* image = dsp::physical(c, address, p->bytes);
    std::memset(g_core.iram, 0, sizeof g_core.iram);
    for (uint32_t i = 0; i < p->bytes / 2; ++i) g_core.iram[i] = static_cast<uint16_t>((image[2 * i] << 8) | image[2 * i + 1]);
}

// Have the microcode run until it can only wait for the CPU (or halts): on its thread, or here.
void run_dsp() {
    if (g_core.halted) return;
    if (g_greeting) mail_from_dsp(std::exchange(g_greeting, 0));  // (no interrupt: the CPU polls for it)
    if (g_ucode != Microcode::Lifted) return;
    if (g_threaded) kick();
    else run_core();
}

// The microcode in main memory, by its hash and length; one there is no program for stops the game.
const dsp::Program* need_program(Cpu* c, uint32_t address, uint32_t bytes) {
    uint32_t hash = 0;
    const dsp::Program* p = find_program(c, address, bytes, &hash);
    if (!p) rt::fatal(c, "the game starts DSP microcode %08X (%u bytes at %08X), which this build has no program for", hash, bytes, address);
    g_stats.ucode_crc = hash;
    return p;
}

// A mail to the ROM's loader. They come in pairs, a parameter's name and then its value (libogc's
// dsp.c sends these five, the start address last); the loader takes each at once.
void rom_mail(Cpu& c, uint32_t mail) {
    if (!g_loader.parameter) {
        if ((mail & 0xFFFF0000u) != 0x80F30000u) rt::fatal(&c, "the DSP's loader was sent mail %08X: not the name of a parameter", mail);
        g_loader.parameter = mail;
        return;
    }
    switch (const uint32_t name = std::exchange(g_loader.parameter, 0)) {
        case 0x80F3A001u: g_loader.image = mail; return;
        case 0x80F3A002u: g_loader.bytes = mail & 0xFFFF; return;
        case 0x80F3C002u:  // (the OS and libogc always send 0 for these two)
            if (mail) rt::fatal(&c, "the DSP's loader was told to put a microcode at %08X in instruction memory: only 0 is handled", mail);
            return;
        case 0x80F3B002u:
            if (mail) rt::fatal(&c, "the DSP's loader was told to load %08X bytes of data memory: only 0 is handled", mail);
            return;
        case 0x80F3D001u: break;
        default: rt::fatal(&c, "the DSP's loader was sent parameter %08X (value %08X): not known", name, mail);
    }
    const Loader image = std::exchange(g_loader, {});
    const auto start = static_cast<uint16_t>(mail);
    const dsp::Program* p = need_program(&c, image.image, image.bytes);
    rt::log("dsp: microcode %08X (%s) starts at %04X", p->hash, p->name, start);
    settle_stopped();  // (its thread may still be leaving the last run)
    g_greeting = 0;
    g_core.boot(p, start);
    load_image(&c, p, image.image);  // (after boot, as a new program's memory)
    if (g_checked) g_checked->comparison.resync();
    g_ucode = Microcode::Lifted;
    run_dsp();  // (now: the CPU waits for its first mail and for nothing before that)
}

// The microcode jumped into the ROM (on the DSP's thread, if it has one). False: the run ends here;
// true: the core goes on at its new place.
bool rom_entry(void*, dsp::Core& core, uint16_t address) {
    if (address == 0x8000) {
        // The ROM's start, where the microcode goes when the CPU ends its task: the loader again. The
        // DSP is running, so it greets at once; the CPU waits for that before it boots another.
        set_microcode(Microcode::Rom);
        run_dsp();
        return false;
    }
    if (address != 0x80B5) rt::fatal(nullptr, "the DSP's microcode jumped into the DSP's ROM at %04X: nothing is known there", address);
    // The loader's entry for a switch of tasks. The microcode has put there what the CPU mailed it:
    //   ix0:ix1 the image in main memory, ix3 its bytes, ix2 its place in instruction memory, ar0 its start;
    //   axh0:axl0 data to load in main memory, axl1 its bytes, axh1 its place in data memory (in words).
    // (Each one's meaning is from the order in which libogc's task switch mails them.)
    const dsp::Regs& r = core.r;
    if (r.ix2) rt::fatal(nullptr, "a DSP task switch puts its microcode at %04X in instruction memory: only 0 is handled", r.ix2);
    const uint32_t image = (uint32_t{r.ix0} << 16) | r.ix1, data = (uint32_t{r.axh0} << 16) | r.axl0;
    const unsigned words = r.axl1 / 2u, at = r.axh1;
    if (words) {
        if (at + words > std::size(core.dram)) rt::fatal(nullptr, "a DSP task switch loads %u words of data memory at %04X: past its end", words, at);
        const uint8_t* p = dsp::physical(nullptr, data, words * 2);
        for (unsigned i = 0; i < words; ++i) core.dram[at + i] = static_cast<uint16_t>((p[2 * i] << 8) | p[2 * i + 1]);
    }
    const dsp::Program* p = need_program(nullptr, image, r.ix3);
    load_image(nullptr, p, image);
    core.program = p;
    core.pc = r.ar0;
    core.progress = true;  // (a new program: not the old one's idle loop again)
    return true;
}

void mail_to_dsp(Cpu& c, uint32_t mail) {
    ++g_stats.mails_in;
    if (g_trace) dsp::trace::mail_to_dsp(mail, g_ucode == Microcode::Lifted);
    switch (g_ucode) {
        case Microcode::Rom: rom_mail(c, mail); break;
        case Microcode::Init: break;
        case Microcode::Lifted:
            g_core.cpu_mail = mail | 0x80000000u;
            run_dsp();
            break;
    }
}

uint16_t read_mail_low() {
    const uint32_t mail = g_core.dsp_mail.load();
    if (mail & 0x80000000u) {
        if (g_trace) dsp::trace::mail_from_dsp(mail);
        g_core.dsp_mail.fetch_and(0x7FFFFFFFu);
        run_dsp();  // it may have been waiting for exactly this
    }
    return static_cast<uint16_t>(mail);
}

// The DSP's own bits of the control register (reset, interrupt, halt, init code, init) as they read now.
uint16_t microcode_control_read() {
    if ((g_dsp_bits & kInitCode) && time_base() >= g_init_code_end) g_dsp_bits &= static_cast<uint16_t>(~kInitCode);
    uint16_t bits = g_dsp_bits & (kInitCode | kInit);
    if (g_core.halted) bits |= kHalt;      // (a microcode can halt itself)
    if (g_core.ext_int) bits |= kAssert;   // (until the microcode takes the interrupt)
    return bits;                           // (reset reads 0: it is over at once)
}
// A write of them; what they read after it. The DSP runs last, so the CPU's next read finds the mail
// of a DSP that this write let go.
uint16_t microcode_control_write(uint16_t v) {
    const bool init_falls = (g_dsp_bits & kInit) && !(v & kInit);
    if (init_falls || (v & (kReset | kHalt))) settle_stopped();  // (the DSP's thread leaves the program first)
    if (v & kReset) set_microcode(Microcode::Rom);
    g_dsp_bits = v & (kInitCode | kInit);
    if (init_falls) {
        // The 128 bytes the OS has put at the start of ARAM become the program: its test program,
        // always the same one, of which only the greeting matters.
        set_microcode(Microcode::Init);
        g_dsp_bits |= kInitCode;
    }
    if (g_dsp_bits & kInitCode) g_init_code_end = time_base() + kInitCodeTicks;
    g_core.halted = (v & kHalt) != 0;
    if ((v & kAssert) && g_ucode == Microcode::Lifted) {
        if (g_trace) dsp::trace::interrupt_dsp(g_core.cpu_mail);
        // JAudio's request for the next frame, unless the mail with it is empty: a release of channels.
        ++g_stats.command_lists;
        if (g_aid_raised && (g_core.cpu_mail & 0xFFFF)) {
            g_request_worst = std::max(g_request_worst, time_base() - g_aid_raised);
            g_aid_raised = 0;
        }
        g_core.ext_int = true;
    }
    run_dsp();
    return microcode_control_read();
}

// --- ARAM DMA ---

void poll_aram_dma() {
    if ((g_control & kAramBusy) && poll_now() >= g_aram_end) {
        g_control &= ~kAramBusy;
        raise_flag(kAram);
    }
}

void aram_dma(Cpu& c) {
    poll_aram_dma();
    const uint32_t main_address = (uint32_t(g_ar[7]) << 16) | g_ar[8], aram_address = (uint32_t(g_ar[9]) << 16) | g_ar[10];
    const uint32_t count = ((uint32_t(g_ar[11]) << 16) | g_ar[12]) & kAramDmaMask;
    const bool from_aram = (g_ar[11] & 0x8000) != 0;
    if (count) copy_aram_dma({dsp::physical(&c, main_address, count), count}, aram_address, from_aram);
    const uint32_t m2 = main_address + count, a2 = aram_address + count;
    g_ar[7] = static_cast<uint16_t>(m2 >> 16), g_ar[8] = static_cast<uint16_t>(m2);
    g_ar[9] = static_cast<uint16_t>(a2 >> 16), g_ar[10] = static_cast<uint16_t>(a2);
    g_ar[11] &= 0x8000, g_ar[12] = 0;
    g_control |= kAramBusy;
    g_aram_end = time_base() + aram_dma_ticks(count, kTimerHz);
    note_deadline(g_aram_end);
}

// --- audio DMA ---

void play_dma_until(uint64_t position) {
    const auto first = static_cast<uint32_t>(g_dma_position / kTimerHz);
    const auto frames = static_cast<uint32_t>(position / kTimerHz) - first;
    if (!frames) return;
    g_stats.frames += frames;
    if (!g_sink && !g_trace) return;
    const uint8_t* p = dsp::physical(nullptr, g_dma_current + first * 4, frames * 4);
    static thread_local std::vector<int16_t> out;
    if (out.size() < size_t(frames) * 2) out.resize(size_t(frames) * 2);
    if constexpr (std::endian::native == std::endian::little) {
        // Reversing each four-byte pair swaps both the byte order and the channels.
        for (uint32_t i = 0; i < frames; ++i) {
            uint32_t sample;
            std::memcpy(&sample, p + 4 * i, sizeof sample);
            sample = std::byteswap(sample);
            std::memcpy(out.data() + 2 * i, &sample, sizeof sample);
        }
    } else {
        for (uint32_t i = 0; i < frames; ++i) {
            const uint8_t* pair = p + 4 * i;
            out[2 * i] = static_cast<int16_t>((pair[2] << 8) | pair[3]);
            out[2 * i + 1] = static_cast<int16_t>((pair[0] << 8) | pair[1]);
        }
    }
    if (g_trace) dsp::trace::samples(out.data(), frames, g_dma_rate);
    if (g_sink) g_sink(out.data(), frames, g_dma_rate, g_sink_user);
}

constexpr uint16_t kDmaEnable = 0x8000;
bool dma_on() { return (g_dma_control & kDmaEnable) != 0; }

void finish_dma_output() {
    if (!dma_on()) return;
    // Samples already played up to a stop still belong in the output.
    // Skip stale buffers after a host stall, as for normal completions.
    const uint64_t now = time_base(), end = dma_end();
    if (now < end || now - end < kDmaLateLimit) play_dma_until(dma_position_at(now));
}

void poll_aid(uint64_t now) {
    const uint64_t gap = g_last_poll ? now - g_last_poll : 0;
    g_last_poll = now;
    g_poll_gap_worst = std::max(g_poll_gap_worst, gap);
    const uint64_t end = dma_end();
    if (now < end) return;
    const bool stalled = now - end >= kDmaLateLimit;
    if (stalled) {  // discard old sound, but still reload and ask JAudio for a fresh buffer
        rt::log("audio: %llu ms behind, skipping ahead (the timers were last polled %llu ms before this: %s)",
                static_cast<unsigned long long>((now - end) * 1000 / kTimerHz), static_cast<unsigned long long>(gap * 1000 / kTimerHz),
                gap >= kTimerHz / 20 ? "the game's thread did not run, or ran without a safe point" : "the DMA fell behind while the timers were polled");
    }
    g_dma_late_worst = std::max(g_dma_late_worst, now - end);
    g_aid_raised = now;
    if (!stalled) {
        ++g_stats.dma_periods;
        play_dma_until(dma_buffer_end());
    }
    // A whole buffer or more behind (the host held the game's thread up): start again from now, as the
    // retraces do (vi.cpp, poll_retrace), instead of asking for the missed buffers back to back. The
    // console's audio and video run off one clock, and the game relies on it: the movie player hands
    // out a frame's sound as it decodes the frame's picture, once a retrace, so with the retraces
    // starting again and the sound catching up, the sound ran out and the opening movie had a silent
    // gap after each stall (15-70 ms; 18 of them after fifteen forced 50 ms stalls). JAudio, asked for several
    // buffers at once, missed frames too.
    if (now - end >= g_dma_ticks) ++g_stats.dma_restarts;
    g_dma_t0 = stalled || now - end >= g_dma_ticks ? now : end;
    const uint32_t next_blocks = g_dma_control & 0x7FFF;
    const bool duration_changed = g_dma_position || next_blocks != g_dma_blocks;
    g_dma_position = 0;
    g_dma_current = g_dma_source;
    g_dma_blocks = next_blocks;
    if (!g_dma_blocks) rt::fatal(nullptr, "the audio DMA reloaded a buffer of 0 blocks");
    if (duration_changed) update_dma_duration();
    raise_flag(kAid);
}

bool ai_line_active() {
    constexpr uint32_t active_bits = kAiIrqFlag | kAiIrqEnable;
    return (g_ai_control & active_bits) == active_bits && !(interrupt_mask() & kAiOsMask);
}

void update_ai_line() {
    if (g_ai_line_posted || !ai_line_active()) return;
    g_ai_line_posted = true;
    post_interrupt([](Cpu& c) {
        if (ai_line_active()) call_interrupt_handler(c, kAiIrq);
        g_ai_line_posted = false;
    });
}

void latch_ai_compare(uint64_t now) {
    if (g_ai_compare_at == UINT64_MAX || now < g_ai_compare_at) return;
    g_ai_control |= kAiIrqFlag;
    g_ai_compare_at = UINT64_MAX;
}

void poll() {
    poll_aram_dma();
    if (g_ai_compare_at != UINT64_MAX) latch_ai_compare(poll_now());
    update_ai_line();
    if (g_dsp_irq.load(std::memory_order_relaxed) && g_dsp_irq.exchange(false)) raise_flag(kDspFlag);
    if (active() && !g_line_posted) {  // raised while the OS had it masked
        const uint32_t mask = interrupt_mask();
        for (uint16_t flag : {kAid, kAram, kDspFlag})
            if ((active() & flag) && !(mask & (0x80000000u >> os_interrupt_for(flag)))) {
                update_line();
                break;
            }
    }
    if (dma_on()) poll_aid(poll_now());
}
uint64_t ai_counter_next_step(uint64_t now);
bool ai_counter_watched(uint64_t now) {
    return (g_ai_control & kAiPlay) && g_ai_counter_read && now - *g_ai_counter_read <= kAiCounterWatch;
}
uint64_t deadline() {
    uint64_t t = g_ai_compare_at;
    if (g_control & kAramBusy) t = std::min(t, g_aram_end);
    if (dma_on()) t = std::min(t, dma_end());
    // The sample counter's next step, while the game polls the running counter. The SDK's AI
    // initialisation (__AI_SRC_INIT, in AIInit and AISetDSPSampleRate, interrupts off) times one
    // step after a rate change with OSGetTime and tries again until it took 20.8 us at 48 kHz (or
    // 31.25 at 32 kHz), to within a few microseconds. Its wait for the step is a poll loop, which
    // sleeps until the next deadline (a millisecond at most): with the step no deadline, the
    // measurement came out right only when another timer happened to fall due within it, and on
    // a busy PC the game stood still after the Nintendo logo for half a minute (on a phone,
    // with coarser wake-ups, longer). As a deadline, the loop wakes at the step itself.
    if (g_ai_counter_read) {
        const uint64_t now = time_base();
        if (ai_counter_watched(now)) t = std::min(t, ai_counter_next_step(now));
        else g_ai_counter_read.reset();
    }
    return t;
}

// --- registers ---

uint16_t dsp_read16(Cpu& c, uint32_t off) {
    switch (off) {
        // The "waiting" bits are what the game busy-waits on: first let the DSP get as far as it can.
        case 0x00:
            settle_until([] { return !(g_core.cpu_mail.load(std::memory_order_relaxed) & 0x80000000u); });
            return static_cast<uint16_t>(g_core.cpu_mail.load() >> 16);
        case 0x02: return static_cast<uint16_t>(g_core.cpu_mail.load());
        case 0x04:
            settle_until([] { return (g_core.dsp_mail.load(std::memory_order_relaxed) & 0x80000000u) != 0; });
            return static_cast<uint16_t>(g_core.dsp_mail.load() >> 16);
        case 0x06: return read_mail_low();
        case 0x0A:
            poll_aram_dma();
            return (g_control & ~kMicrocodeBits) | (microcode_control_read() & kMicrocodeBits);
        case 0x30: return static_cast<uint16_t>(g_dma_source >> 16);
        case 0x32: return static_cast<uint16_t>(g_dma_source);
        case 0x36: return g_dma_control;
        case 0x3A: {
            if (!dma_on()) return 0;
            const uint64_t played = dma_position_at(time_base()) / (8 * kTimerHz);
            const uint64_t left = g_dma_blocks - played;
            return static_cast<uint16_t>(left > 0 ? left - 1 : 0);
        }
        default:
            if (off >= 0x12 && off < 0x2C) return g_ar[(off - 0x12) / 2];
            rt::fatal(&c, "load from DSP register %04X: not handled", off);
    }
}
void dsp_write16(Cpu& c, uint32_t off, uint16_t v) {
    switch (off) {
        case 0x00: g_cpu_mail_high = v; return;
        case 0x02: mail_to_dsp(c, (uint32_t(g_cpu_mail_high) << 16) | v); return;
        case 0x04: case 0x06: {
            // The mailbox from the DSP is the DSP's to write: on the console the CPU's stores to it go
            // nowhere and the mail waiting stays as it is (this stopped the game). Said once.
            static bool said = false;
            if (!std::exchange(said, true)) rt::log("dsp: the CPU wrote %04X to the DSP's outgoing mailbox (%02X): ignored", v, off);
            return;
        }
        case 0x0A: {
            // Bits 12-15 have nothing behind them: a write to them does nothing (it stopped the game). Said once.
            static bool said_top = false;
            if ((v & 0xF000) && !std::exchange(said_top, true)) rt::log("dsp: DSP control written with %04X: its top four bits do nothing", v);
            v &= 0x0FFF;
            poll_aram_dma();
            // Flags first (a 1 clears one; ARAM busy kept; the enables from the write): the DSP may run
            // on this write and raise its interrupt anew.
            g_control = static_cast<uint16_t>((g_control & kAramBusy) | (v & 0x0150) | (g_control & kFlags & ~v));
            if (v & kReset) {
                finish_dma_output();
                g_dma_control = 0;
            }
            const uint16_t ucode = microcode_control_write(v) & kMicrocodeBits;
            g_control = static_cast<uint16_t>((g_control & ~kMicrocodeBits) | ucode);
            update_line();
            return;
        }
        case 0x30: g_dma_source = (g_dma_source & 0xFFFF) | (uint32_t(v & 0x03FF) << 16); return;
        case 0x32: g_dma_source = (g_dma_source & 0xFFFF0000u) | (v & 0xFFE0); return;
        case 0x36: {
            const bool was = dma_on();
            if (!(v & kDmaEnable)) finish_dma_output();
            g_dma_control = v;
            if (!was && dma_on()) {  // starts with the source as it is now; asks for the next at once
                g_dma_current = g_dma_source;
                g_dma_blocks = v & 0x7FFF;
                if (!g_dma_blocks) rt::fatal(&c, "the audio DMA was started with 0 blocks");
                g_dma_t0 = time_base();
                g_dma_position = 0;
                update_dma_duration();
                g_last_poll = g_dma_t0;
                note_deadline(dma_end());  // the poll clock: set by the game's code, not an interrupt
                if (g_trace) dsp::trace::event("audio DMA started: source", g_dma_source), dsp::trace::event("audio DMA started: blocks", g_dma_blocks);
                raise_flag(kAid);
            } else if (g_trace && was != dma_on()) {
                dsp::trace::event("audio DMA control written", v);
            }
            return;
        }
        default:
            if (off >= 0x12 && off < 0x2C) {
                if (off == 0x12) v &= 0x007F;
                if (off == 0x16) return;  // read-only mode
                if (off == 0x1A) v &= 0x07FF;
                if (off >= 0x20) {
                    constexpr uint16_t hi = kAramDmaMask >> 16, lo = kAramDmaMask & 0xFFFF;
                    constexpr uint16_t masks[] = {hi, lo, hi, lo, static_cast<uint16_t>(hi | 0x8000), lo};
                    v &= masks[(off - 0x20) / 2];
                }
                g_ar[(off - 0x12) / 2] = v;
                if (off == 0x2A) aram_dma(c);
                return;
            }
            rt::fatal(&c, "store of %04X to DSP register %04X: not handled", v, off);
    }
}
uint32_t dsp_read(Cpu& c, uint32_t a, unsigned size) {
    const uint32_t off = a & 0x1FF;
    if (size == 2) return dsp_read16(c, off);
    if (size == 4) {
        const uint32_t hi = dsp_read16(c, off);
        return (hi << 16) | dsp_read16(c, off + 2);
    }
    rt::fatal(&c, "load of %u bytes from DSP register %04X", size, off);
}
void dsp_write(Cpu& c, uint32_t a, uint32_t v, unsigned size) {
    const uint32_t off = a & 0x1FF;
    if (size == 2) return dsp_write16(c, off, static_cast<uint16_t>(v));
    if (size == 4) {
        dsp_write16(c, off, static_cast<uint16_t>(v >> 16));
        return dsp_write16(c, off + 2, static_cast<uint16_t>(v));
    }
    rt::fatal(&c, "store of %u bytes to DSP register %04X", size, off);
}

// Reduce each sample-clock ratio at compile time. Breaking out whole periods
// keeps long runs exact without multiplying the full elapsed tick count.
template<unsigned Rate>
struct CounterClock {
    static constexpr uint64_t divisor = std::gcd(kTimerHz, uint64_t{Rate});
    static constexpr uint64_t ticks_per_period = kTimerHz / divisor;
    static constexpr uint64_t samples_per_period = Rate / divisor;

    static uint64_t samples(uint64_t ticks) {
        const uint64_t periods = ticks / ticks_per_period;
        const uint64_t phase = ticks % ticks_per_period;
        return periods * samples_per_period + phase * samples_per_period / ticks_per_period;
    }
    static uint64_t ticks_until(uint64_t ticks, uint64_t frames) {
        const uint64_t fraction = (ticks % ticks_per_period * samples_per_period) % ticks_per_period;
        return (frames * ticks_per_period - fraction + samples_per_period - 1) / samples_per_period;
    }
};

uint32_t ai_counter(uint64_t now) {
    if (!(g_ai_control & kAiPlay)) return g_ai_counter;
    const uint64_t elapsed = now - g_ai_counter_t0;
    const uint64_t frames = g_ai_control & 2 ? CounterClock<48000>::samples(elapsed) : CounterClock<32000>::samples(elapsed);
    return g_ai_counter + static_cast<uint32_t>(frames);
}
// The time base when the counter has advanced `frames` more whole samples.
uint64_t ai_counter_deadline(uint64_t now, uint64_t frames) {
    const uint64_t elapsed = now - g_ai_counter_t0;
    const uint64_t ticks = g_ai_control & 2 ? CounterClock<48000>::ticks_until(elapsed, frames) : CounterClock<32000>::ticks_until(elapsed, frames);
    return ticks < UINT64_MAX - now ? now + ticks : UINT64_MAX;
}
uint64_t ai_counter_next_step(uint64_t now) { return ai_counter_deadline(now, 1); }

void schedule_ai_compare(uint64_t now) {
    g_ai_compare_at = UINT64_MAX;
    if (!(g_ai_control & kAiPlay) || (g_ai_control & (kAiIrqHold | kAiIrqFlag))) return;
    // Comparison happens as samples arrive, so equality now next recurs after one wrap.
    const uint32_t distance = g_ai_timing - ai_counter(now);
    g_ai_compare_at = ai_counter_deadline(now, distance ? distance : uint64_t{1} << 32);
    if (g_ai_compare_at != UINT64_MAX) note_deadline(g_ai_compare_at);
}
void ai_counter_restart(uint32_t value, uint64_t now) {
    g_ai_counter = value;
    g_ai_counter_t0 = now;
}
uint32_t ai_read(Cpu& c, uint32_t a, unsigned size) {
    if (size != 4) rt::fatal(&c, "load of %u bytes from AI register %08X", size, a);
    switch (a & 0x1F) {
        case 0x00:
            if (g_ai_compare_at != UINT64_MAX) latch_ai_compare(time_base());
            update_ai_line();
            return g_ai_control;
        case 0x04: return g_ai_volume;
        case 0x08: {
            const uint64_t now = time_base();
            if (g_ai_control & kAiPlay) {
                const bool already_watched = ai_counter_watched(now);
                g_ai_counter_read = now;
                if (!already_watched) note_deadline(ai_counter_next_step(now));
            }
            return ai_counter(now);
        }
        case 0x0C: return g_ai_timing;
        default: rt::fatal(&c, "load from AI register %08X: not handled", a);
    }
}
void ai_write(Cpu& c, uint32_t a, uint32_t v, unsigned size) {
    if (size != 4) rt::fatal(&c, "store of %u bytes to AI register %08X", size, a);
    switch (a & 0x1F) {
        case 0x00: {
            if (g_trace && ((v ^ g_ai_control) & 0x42)) dsp::trace::event("AI control written (rates changed)", v);
            const uint64_t now = time_base();
            latch_ai_compare(now);
            const bool counter_changed = ((v ^ g_ai_control) & 3) || (v & 0x20);
            const bool compare_changed = counter_changed || ((v ^ g_ai_control) & kAiIrqHold) || (v & kAiIrqFlag);
            if (counter_changed) ai_counter_restart((v & 0x20) ? 0 : ai_counter(now), now);
            g_ai_control = (v & 0x57) | (g_ai_control & kAiIrqFlag & ~v);
            if (compare_changed) schedule_ai_compare(now);
            update_ai_line();
            if (!(g_ai_control & kAiPlay)) g_ai_counter_read.reset();
            else if (counter_changed && ai_counter_watched(now)) note_deadline(ai_counter_next_step(now));
            const unsigned rate = (v & 0x40) ? 32000 : 48000;
            if (rate != g_dma_rate) {
                if (dma_on()) {
                    if (now >= dma_end()) poll_aid(now);
                    // Deliver the prefix at the old rate, then preserve its phase while
                    // the rest of the buffer and later buffers use the new rate.
                    const uint64_t position = dma_position_at(now);
                    play_dma_until(position);
                    g_dma_position = position;
                    g_dma_t0 = now;
                }
                g_dma_rate = rate;
                if (dma_on()) {
                    update_dma_duration();
                    note_deadline(dma_end());
                }
                rt::log("audio: DMA rate %u Hz", rate);
            }
            return;
        }
        case 0x04:
            if (g_trace) dsp::trace::event("AI volume written", v);
            g_ai_volume = v & 0xFFFF;
            return;
        case 0x08: {
            const uint64_t now = time_base();
            latch_ai_compare(now);
            ai_counter_restart(v, now);
            schedule_ai_compare(now);
            update_ai_line();
            if (ai_counter_watched(now)) note_deadline(ai_counter_next_step(now));
            return;
        }
        case 0x0C: {
            const uint64_t now = time_base();
            latch_ai_compare(now);
            g_ai_timing = v;
            schedule_ai_compare(now);
            update_ai_line();
            return;
        }
        default: rt::fatal(&c, "store of %08X to AI register %08X: not handled", v, a);
    }
}

}  // namespace

namespace dsp {
uint8_t* physical(Cpu* c, uint32_t address, uint32_t size) {
    const uint32_t a = address & 0x1FFFFFFFu;  // the DSP's DMA ignores the cached/uncached segment bits
    constexpr uint32_t main_size = 0x01800000u;
    if (a < main_size && size <= main_size - a) return rt::guest_ptr(0x80000000u | a);
    rt::fatal(c, "the DSP reached %u bytes at %08X: outside main memory", size, address);
}
}  // namespace dsp

namespace dsp::trace {
Lateness take_lateness() {
    const auto us = [](uint64_t ticks) {
        constexpr uint64_t max_ticks = uint64_t{UINT32_MAX} * kTimerHz / 1'000'000;
        if (ticks > max_ticks) return UINT32_MAX;
        return static_cast<uint32_t>(ticks * 1'000'000 / kTimerHz);
    };
    return {us(std::exchange(g_poll_gap_worst, 0)), us(std::exchange(g_dma_late_worst, 0)), us(std::exchange(g_request_worst, 0))};
}
}  // namespace dsp::trace

uint8_t* aram_base() {
    // (calloc: so large a block comes from the system as zeros, and what the game never writes takes no memory.)
    if (!g_aram) g_aram.reset(static_cast<uint8_t*>(std::calloc(kAramSize, 1)));
    if (!g_aram) rt::fatal(nullptr, "no memory for the console's %zu MB of audio memory", size_t{kAramSize} >> 20);
    return g_aram.get();
}

void init_audio() {
    map_mmio({0xCC005000u, 0xCC005200u, "the DSP", dsp_read, dsp_write});
    map_mmio({0xCC006C00u, 0xCC006C20u, "the audio interface", ai_read, ai_write});
    add_timer_source(poll, deadline);
    g_core.aram = aram_base();
    g_core.memory = [](void*, uint32_t address, uint32_t bytes) { return dsp::physical(nullptr, address, bytes); };
    static bool started = false;  // (once: a restart of the game comes here again)
    if (!started) {
        started = true;
        const char* threaded = std::getenv("MKDD_DSP_THREAD");
        g_threaded = threaded && threaded[0] == '1';
        if (g_threaded) try {
                rt::start_thread(dsp_thread).detach();
            } catch (const std::system_error&) {
                g_threaded = false;  // (the game's thread runs it, as without the setting)
            }
        start_comparison();
    }
    settle_stopped();
    if (g_threaded) {
        g_core.irq = [](void*) {  // (on the DSP's thread: the game's thread raises it at its next safe point)
            g_dsp_irq.store(true);
            wake_idle();
        };
    } else {
        g_core.irq = [](void*) { raise_flag(kDspFlag); };
    }
    g_core.rom = rom_entry;
    g_trace = dsp::trace::init();
    if (g_trace) g_core.dma_hook = [](void*, unsigned control, unsigned at, unsigned words, const uint8_t* p) { dsp::trace::dma(control, at, words, p); };
    g_core.fatal = [](void*, const char* message) { rt::fatal(nullptr, "%s", message); };
    set_microcode(Microcode::Rom);
}
void dsp_interrupt_enables(uint32_t os_mask) {
    uint16_t enables = 0;
    if (!(os_mask & (0x80000000u >> 5))) enables |= kAid << 1;
    if (!(os_mask & (0x80000000u >> 6))) enables |= kAram << 1;
    if (!(os_mask & (0x80000000u >> 7))) enables |= kDspFlag << 1;
    g_control = static_cast<uint16_t>((g_control & ~0x0150u) | enables);
    update_line();
}
void ai_interrupt_enable(bool enabled) {
    if (enabled) g_ai_control |= kAiIrqEnable;
    else g_ai_control &= ~kAiIrqEnable;
    update_ai_line();
}
void set_audio_sink(AudioSink sink, void* user) {
    g_sink = sink;
    g_sink_user = user;
}
const AudioStats& audio_stats() {
    g_stats.dsp_runs = g_dsp_runs.load(std::memory_order_relaxed);
    g_stats.dsp_ns = g_dsp_ns.load(std::memory_order_relaxed);
    g_stats.mails_out = g_dsp_mails_out.load(std::memory_order_relaxed);
    g_stats.settle_ns = g_settle_ns;
    g_stats.wakes = g_wakes;
    g_stats.settle_worst_ns = std::exchange(g_settle_worst_ns, 0);
    return g_stats;
}

}  // namespace mkdd
