// mkdd_dsp_check: the game's lifted DSP microcode driven without the game.
//
//   mkdd_dsp_check <main.dol> [--wav out.wav] [--frames n] [--voices n] [--pitch hex]
//                  [--osc n | --aw <file> --offset n --bytes n --format 0-3 --samples n [--loop start end]]
//                  [--effects] [--auto] [--lifted]
//   mkdd_dsp_check <main.dol> --compare [--frames n] [--seed n]
//   mkdd_dsp_check <main.dol> [...] --record <file>, then --replay <file>
//
// Built only with the player's DOL (the microcode's C++ is generated from it).
// It plays the CPU's part as JAudio's dsptask.c/dspproc.c play it: the boot
// handshake, DsetupTable with the DOL's own filter tables, then one DsyncFrame
// a frame, releasing the channels sixteen at a time, with `voices` channel
// blocks set up as JASDsp::TChannel::playStart/setWaveInfo/setOscInfo set them
// (layout: doldecomp/mkdd's JASDsp.h, CC0). The sound is a built-in oscillator
// (--osc, the default) or a wave from the disc's archives put in ARAM (the
// numbers come from tools/analysis/dsp_waves.py). It writes the mix as a WAV,
// prints its level and how long the DSP took, and fails on a silent or
// clipped result. The output is game data: keep it out of the repository.
// --effects turns the four effect lines on as in the game, --auto lets the DSP
// work out the volumes (the "auto mixer"), --lifted leaves the native routines
// (dsp_fast.cpp) out.
//
// --compare runs two DSPs side by side, one with the native routines and one
// as lifted, on random voices, waves, filters and effect lines, and after every
// sub-frame compares the mails, main memory and the DSP's data memory.
//
// --replay runs what the game itself gave the DSP (recorded with MKDD_DSP_RECORD, dsp.cpp; --record
// makes the same of a run here): each run
// compared as MKDD_DSP_COMPARE does in the game, then all of it again as lifted and again with the
// native routines, for the time each takes.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <time.h>
#endif

#include "dol.hpp"
#include "dsp_compare.hpp"
#include "dsp_core.hpp"

namespace {

using mkdd::dsp::Core;

constexpr uint32_t kMemSize = 4u << 20;
std::vector<uint8_t> g_aram(mkdd::dsp::kAramSize);
// A DSP with its own main memory; the functions below play the CPU of the one that is current.
struct Machine {
    std::vector<uint8_t> mem = std::vector<uint8_t>(kMemSize);
    Core core;
    bool irq = false;
};
Machine g_machines[2];
Machine* g_now = &g_machines[0];
#define g_mem (g_now->mem)
#define g_core (g_now->core)
#define g_irq (g_now->irq)

[[noreturn]] void fail(const std::string& m) {
    std::fprintf(stderr, "mkdd_dsp_check: %s\n", m.c_str());
    std::exit(1);
}

// This thread's time on the processor: other programs' load doesn't count. Cycles on Windows
// (its thread times tick 64 times a second), nanoseconds elsewhere.
uint64_t thread_time() {
#if defined(_WIN32)
    ULONG64 cycles = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cycles);
    return cycles;
#else
    timespec t{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return static_cast<uint64_t>(t.tv_sec) * 1000000000u + static_cast<uint64_t>(t.tv_nsec);
#endif
}

// Main memory as the DSP's DMA sees it.
uint8_t* memory(void* machine, uint32_t address, uint32_t bytes) {
    const uint32_t a = address & 0x1FFFFFFFu;
    if (a + bytes > kMemSize) fail("the DSP reached main memory at " + std::to_string(address));
    return static_cast<Machine*>(machine)->mem.data() + a;
}
void put16(uint32_t a, uint16_t v) { g_mem[a] = uint8_t(v >> 8), g_mem[a + 1] = uint8_t(v); }
void put32(uint32_t a, uint32_t v) { put16(a, uint16_t(v >> 16)), put16(a + 2, uint16_t(v)); }
uint16_t get_u16(uint32_t a) { return static_cast<uint16_t>((g_mem[a] << 8) | g_mem[a + 1]); }
int16_t get16(uint32_t a) { return static_cast<int16_t>((g_mem[a] << 8) | g_mem[a + 1]); }

// --record: the runs go through the game's own comparison and recorder (dsp_compare.hpp).
mkdd::dsp::Comparison g_comparison;
mkdd::dsp::Recorder g_recorder;
void run_core() {
    if (!g_recorder.on()) return g_core.run();
    if (const std::string what = g_comparison.run(g_core); !what.empty()) fail("native and lifted differ: " + what);
}

// The CPU's side of the mailboxes.
void send_mail(uint32_t m) {
    if (g_core.cpu_mail & 0x80000000u) fail("the DSP did not take the last mail");
    g_core.cpu_mail = m | 0x80000000u;
    run_core();
}
bool mail_waiting() { return (g_core.dsp_mail & 0x80000000u) != 0; }
uint32_t read_mail() {
    if (!mail_waiting()) fail("no mail from the DSP where one was due");
    const uint32_t m = g_core.dsp_mail;
    g_core.dsp_mail &= 0x7FFFFFFFu;
    run_core();
    return m;
}
// DSPSendCommands2: the count with the external interrupt, then the words.
void send_command(const std::vector<uint32_t>& words, bool release = false) {
    send_mail(release ? 0 : static_cast<uint32_t>(words.size()));
    g_core.ext_int = true;
    run_core();
    for (uint32_t w : words) {
        send_mail(w);
        if (g_core.cpu_mail & 0x80000000u) fail("the DSP left a command word unread");
    }
}

constexpr uint32_t kChannels = 0x100000, kFx = 0x110000, kRes = 0x120000, kAdpcm = 0x121000, kLeft = 0x130000, kRight = 0x140000, kFxBuffers = 0x150000;
constexpr unsigned kChannelCount = 64, kChannelBytes = 0x180;

struct Wave {
    int osc = 0;  // or a wave:
    bool wave = false;
    unsigned format = 0, samples = 0, loop_start = 0, loop_end = 0;
    bool loop = false;
    uint32_t aram = 0;
};

// JASDsp::TChannel::init, playStart, setWaveInfo or setOscInfo, two mixers to the main buses.
void start_channel(unsigned i, const Wave& w, uint16_t pitch, int16_t volume) {
    const uint32_t c = kChannels + i * kChannelBytes;
    std::memset(g_mem.data() + c, 0, kChannelBytes);
    put16(c + 0x120, 0x7FFF);  // FIR and IIR filters: pass
    put16(c + 0x148, 0x7FFF);
    static const uint8_t block_samples[8] = {16, 16, 1, 1, 1, 16, 16, 1}, block_bytes[8] = {9, 5, 8, 16, 1, 1, 1, 1};
    if (w.wave) {
        put32(c + 0x118, w.aram);
        put16(c + 0x64, block_samples[w.format]);
        put16(c + 0x100, block_bytes[w.format]);
        put32(c + 0x11C, w.samples);
        put16(c + 0x102, w.loop ? 0xFFFF : 0);
        if (w.loop) put32(c + 0x110, w.loop_start), put32(c + 0x114, w.loop_end);
        else put32(c + 0x114, w.samples);
    } else {
        put16(c + 0x64, 16);
        put16(c + 0x100, static_cast<uint16_t>(w.osc));
    }
    put16(c + 0x04, pitch);
    put16(c + 0x08, 1);
    // Mixers: bus address in the DSP, target volume, volume now.
    put16(c + 0x10, 0x0D00), put16(c + 0x12, static_cast<uint16_t>(volume)), put16(c + 0x14, static_cast<uint16_t>(volume));
    put16(c + 0x18, 0x0D60), put16(c + 0x1A, static_cast<uint16_t>(volume)), put16(c + 0x1C, static_cast<uint16_t>(volume));
    put16(c + 0x00, 1);
}
bool channel_active(unsigned i) { return get16(kChannels + i * kChannelBytes) != 0; }
bool channel_finished(unsigned i) { return get16(kChannels + i * kChannelBytes + 2) != 0; }

uint16_t active_map(unsigned group) {
    uint16_t map = 0;
    for (unsigned i = 0; i < 16; ++i) map = static_cast<uint16_t>((map << 1) | (channel_active(group * 16 + i) ? 1 : 0));
    return map;
}
void release_all() {
    for (unsigned g = 0; g < kChannelCount / 16; ++g) send_command({(g << 16) | active_map(g)}, true);
}

// The microcode's image out of the DOL into instruction memory; its address there.
uint32_t load_microcode(const qilin::Dol& dol, Core& c) {
    if (mkdd::dsp::g_program_count == 0) fail("no microcode was lifted into this build");
    const mkdd::dsp::Program* program = &mkdd::dsp::g_programs[0];
    for (const auto& s : dol.sections) {
        if (s.text) continue;
        for (uint32_t a = s.address; a + program->bytes <= s.end(); a += 0x20) {
            const uint8_t* p = dol.image().data() + (a - dol.base());
            if (mkdd::dsp::ector_hash(p, program->bytes) != program->hash) continue;
            for (unsigned i = 0; i < program->bytes / 2; ++i) c.iram[i] = static_cast<uint16_t>((p[2 * i] << 8) | p[2 * i + 1]);
            return a;
        }
    }
    fail("the lifted microcode's image is not in this DOL");
}

// The microcode started and told where everything is, on the current machine.
void boot(const qilin::Dol& dol) {
    // JASDSPInterface.cpp's tables in the supported build (GM4E01 rev 0).
    constexpr uint32_t kDolAdpcm = 0x80328E60, kDolRes = 0x80328EA0;
    if (!dol.mapped(kDolAdpcm, 0x540)) fail("this DOL has no data at the filter tables' address: not the supported build");
    std::memcpy(g_mem.data() + kAdpcm, dol.image().data() + (kDolAdpcm - dol.base()), 0x40);
    std::memcpy(g_mem.data() + kRes, dol.image().data() + (kDolRes - dol.base()), 0x500);

    g_core.aram = g_aram.data();
    g_core.memory = memory;
    g_core.user = g_now;
    g_core.fatal = [](void* machine, const char* message) { fail(std::string(static_cast<Machine*>(machine)->core.fast ? "native: " : "lifted: ") + message); };
    g_core.irq = [](void* machine) { static_cast<Machine*>(machine)->irq = true; };
    // The microcode: the one program generated, as the boot ROM would start it.
    const uint32_t image = load_microcode(dol, g_core);
    const mkdd::dsp::Program* const program = &mkdd::dsp::g_programs[0];
    if (g_now == &g_machines[0]) std::printf("microcode %08X (%s) at %08X\n", program->hash, program->name, image);
    g_core.boot(program, 0);
    g_core.halted = false;
    run_core();

    // The handshake: DSP_INIT with the interrupt, then JAudio's own greeting.
    if (!g_irq) fail("the microcode did not interrupt after booting");
    g_irq = false;
    uint32_t m = read_mail();
    if (m != 0xDCD10000u) fail("the first mail is not DSP_INIT");
    m = read_mail();
    if (m != 0xF3551111u) fail("the second mail is not F3551111");

    for (unsigned i = 0; i < kChannelCount; ++i) std::memset(g_mem.data() + kChannels + i * kChannelBytes, 0, kChannelBytes);
    // DsetupTable(channels, CH_BUF, DSPRES_FILTER, DSPADPCM_FILTER, FX_BUF)
    send_command({0x81000000u | kChannelCount, 0x80000000u | kChannels, 0x80000000u | kRes, 0x80000000u | kAdpcm, 0x80000000u | kFx});
    if (!g_irq) fail("DsetupTable was not answered");
    g_irq = false;
    m = read_mail();
    const uint32_t ack = read_mail();
    if (m != 0xDCD10004u || ack != 0xF3558100u) fail("DsetupTable's answer is not DCD10004, F3558100");
    if (g_now == &g_machines[0]) std::printf("booted: DCD10000, F3551111; DsetupTable acknowledged\n");
}

// One frame's sub-frame: the channels released, the DSP's two mails taken.
void run_subframe(unsigned sub) {
    release_all();
    if (!g_irq) fail("no interrupt after a sub-frame's channels were released");
    g_irq = false;
    const uint32_t m = read_mail(), sync = read_mail();
    if (m != 0xDCD10004u || sync != (0xF355FF00u | sub)) {
        char text[96];
        std::snprintf(text, sizeof text, "after sub-frame %u: %08X, %08X instead of DCD10004, F355FF%02X", sub, m, sync, sub);
        fail(text);
    }
}
void end_frame() {
    if (!g_irq) fail("no interrupt at the end of the frame");
    g_irq = false;
    if (read_mail() != 0xDCD10005u) fail("the frame did not end with DCD10005");
    send_mail(0xCDD10003u);  // carry on
}

// ---- --compare ----

struct Random {
    uint64_t state;
    uint32_t next() {  // (splitmix64)
        uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return static_cast<uint32_t>((z ^ (z >> 31)) >> 16);
    }
    uint32_t below(uint32_t n) { return next() % n; }
    bool one_in(uint32_t n) { return below(n) == 0; }
    uint16_t word() { return one_in(8) ? static_cast<uint16_t>(one_in(2) ? 0x8000 : 0x7FFF) : static_cast<uint16_t>(next()); }
};
constexpr uint16_t kBuses[] = {0x0D00, 0x0D60, 0x0DC0, 0x0E20, 0x0E80, 0x0EE0, 0x0CA0, 0x0F40, 0x0FA0, 0x0B00, 0x09A0, 0x0C00};
uint16_t random_bus(Random& r) { return r.one_in(4) ? uint16_t{0} : kBuses[r.below(static_cast<uint32_t>(std::size(kBuses)))]; }

void random_channel(Random& r, unsigned i) {
    const uint32_t c = kChannels + i * kChannelBytes;
    std::memset(g_mem.data() + c, 0, kChannelBytes);
    if (r.one_in(5)) return;
    put16(c, 1), put16(c + 8, 1);
    const uint32_t kind = r.below(4);
    put16(c + 0x04, static_cast<uint16_t>(kind == 0 ? 0x1000 : kind == 1 ? r.below(0x8000) : 0x200 + r.below(0x2000)));
    put16(c + 0x0C, r.one_in(20));
    const unsigned delay = r.one_in(6) ? 1 + r.below(8) : 0;
    put16(c + 0x0E, static_cast<uint16_t>(delay));
    for (unsigned m = 0; m < 6; ++m) {
        put16(c + 0x10 + 8 * m, random_bus(r));
        put16(c + 0x12 + 8 * m, r.word()), put16(c + 0x14 + 8 * m, r.one_in(3) ? get_u16(c + 0x12 + 8 * m) : r.word());
        put16(c + 0x16 + 8 * m, static_cast<uint16_t>((r.below(delay + 1) << 8) | r.below(delay + 1)));
    }
    if (r.one_in(2)) {
        put16(c + 0x50, static_cast<uint16_t>((r.below(128) << 8) | r.below(128))), put16(c + 0x52, static_cast<uint16_t>(r.below(0x8000)));
        put16(c + 0x54, static_cast<uint16_t>(r.below(0x8000))), put16(c + 0x56, static_cast<uint16_t>(r.below(0x8000))), put16(c + 0x58, 1);
    }
    put16(c + 0x60, static_cast<uint16_t>(r.below(0x1000)));
    static constexpr uint16_t formats[] = {9, 9, 9, 9, 5, 8, 16};
    const uint16_t format = r.one_in(10) ? static_cast<uint16_t>(r.below(16) == 5 ? 0 : r.below(5)) : formats[r.below(7)];
    put16(c + 0x100, format);
    const uint32_t length = 1200 + r.below(r.one_in(2) ? 400 : 20000), start = r.below(length - 1100);  // (a loop is longer than a sub-frame reads)
    put16(c + 0x102, r.one_in(2) ? 0xFFFF : 0);
    put16(c + 0x104, r.word()), put16(c + 0x106, r.word());
    if (r.one_in(12)) put16(c + 0x108, static_cast<uint16_t>((2 + r.below(7)) | (r.one_in(2) ? 0x20 : 0)));  // (more taps than eight overwrite the surround delay's state)
    put16(c + 0x10A, r.one_in(30));
    put32(c + 0x110, start), put32(c + 0x114, length);
    put32(c + 0x118, (r.next() & 0xFFFFFE) / (format == 16 ? 2 : 1)), put32(c + 0x11C, length);
    for (unsigned k = 0; k < 24; ++k) put16(c + 0x120 + 2 * k, static_cast<uint16_t>(static_cast<int>(r.below(0x3000)) - 0x1000));
    if (!r.one_in(12)) put16(c + 0x150, 0);
}
void random_effects(Random& r) {
    for (unsigned i = 0; i < 4; ++i) {
        const uint32_t l = kFx + i * 0x20;
        put16(l, r.one_in(5) ? uint16_t{0} : static_cast<uint16_t>(1 + r.below(3)));
        put16(l + 2, static_cast<uint16_t>(1 + r.below(30))), put32(l + 4, 0x80000000u | (kFxBuffers + i * 0x4000));
        put16(l + 8, random_bus(r)), put16(l + 10, r.word()), put16(l + 12, random_bus(r)), put16(l + 14, r.word());
        for (unsigned t = 0; t < 8; ++t) put16(l + 16 + 2 * t, r.word());
    }
}

int run_compare(const qilin::Dol& dol, unsigned frames, uint64_t seed, bool lifted) {
    Random r{seed};
    for (uint8_t& b : g_aram) b = static_cast<uint8_t>(r.next());
    for (Machine& m : g_machines) g_now = &m, boot(dol), m.core.fast = !lifted && &m == &g_machines[0];
    unsigned subframes = 0;
    for (unsigned frame = 0; frame < frames; ++frame) {
        const Random before = r;
        const uint32_t level = r.one_in(3) ? 0x1000 : r.next() & 0xFFFF;
        const unsigned subs = 1 + r.below(8);
        for (Machine& m : g_machines) {
            g_now = &m;
            r = before;
            (void)r.next(), (void)r.next(), (void)r.next();
            if (r.one_in(4)) random_effects(r);
            send_command({0x82000000u | (subs << 16) | level, 0x80000000u | kLeft, 0x80000000u | kRight});
        }
        for (unsigned sub = 1; sub <= subs; ++sub, ++subframes) {
            const Random now = r;
            for (Machine& m : g_machines) {
                g_now = &m;
                r = now;
                for (unsigned i = 0; i < kChannelCount; ++i) {
                    if (r.one_in(12) || (frame == 0 && sub == 1)) random_channel(r, i);
                    else if (r.one_in(4)) put16(kChannels + i * kChannelBytes + 0x12, r.word()), put16(kChannels + i * kChannelBytes + 0x56, static_cast<uint16_t>(r.below(0x8000)));
                }
                run_subframe(sub);
            }
            const auto differ = [&](const char* what, unsigned at, unsigned a, unsigned b) {
                char text[200];
                std::snprintf(text, sizeof text, "seed %llu, frame %u, sub-frame %u: %s at %04X is %04X natively, %04X as lifted",
                              static_cast<unsigned long long>(seed), frame, sub, what, at, a, b);
                fail(text);
            };
            const Machine &a = g_machines[0], &b = g_machines[1];
            if (a.mem != b.mem)
                for (unsigned i = 0; i < kMemSize; ++i)
                    if (a.mem[i] != b.mem[i]) differ("main memory", i, a.mem[i], b.mem[i]);
            for (unsigned i = 0; i < 0x1000; ++i)
                if (a.core.dram[i] != b.core.dram[i] && !mkdd::dsp::scratch_word(i)) differ("data memory", i, a.core.dram[i], b.core.dram[i]);
            if (a.core.aram_reads != b.core.aram_reads) fail("the native routines read another amount of ARAM");
        }
        for (Machine& m : g_machines) g_now = &m, end_frame();
    }
    std::printf("%u sub-frames of %u random voices: native and lifted agree\n", subframes, kChannelCount);
    return 0;
}

// ---- --replay ----

struct Replay {
    std::vector<uint8_t> main = std::vector<uint8_t>(24u << 20);
    Core core;
    uint64_t runs = 0, work = 0;  // (thread_time)
};
// The whole recording once: with `comparison`, compared; otherwise timed.
void replay_once(const std::string& path, const qilin::Dol& dol, Replay& r, bool fast, mkdd::dsp::Comparison* comparison) {
    std::FILE* const f = std::fopen(path.c_str(), "rb");
    if (!f || !mkdd::dsp::read_recording_header(f)) fail("not a recording of the DSP: " + path);
    std::fill(g_aram.begin(), g_aram.end(), uint8_t{0});
    Core& c = r.core;
    c.aram = g_aram.data(), c.user = &r, c.fast = fast;
    c.memory = [](void* self, uint32_t address, uint32_t bytes) {
        const uint32_t a = address & 0x1FFFFFFFu;
        std::vector<uint8_t>& main = static_cast<Replay*>(self)->main;
        if (a > main.size() || bytes > main.size() - a) fail("the recording's DSP reached main memory at " + std::to_string(address));
        return main.data() + a;
    };
    c.fatal = [](void*, const char* message) { fail(message); };
    mkdd::dsp::RecordedEvent e;
    for (;;) {
        if (!mkdd::dsp::read_event(f, e)) {  // (a game that was killed leaves its last event cut short)
            std::printf("the recording breaks off after %llu runs\n", static_cast<unsigned long long>(r.runs));
            break;
        }
        if (!e.tag) break;
        if (e.tag == 'A') std::copy(e.data.begin(), e.data.end(), g_aram.begin() + e.field[0]);
        else if (e.tag == 'M') std::copy(e.data.begin(), e.data.end(), r.main.begin() + e.field[0]);
        else if (e.tag == 'B') {
            if (mkdd::dsp::g_program_count == 0 || mkdd::dsp::g_programs[0].hash != e.field[0]) fail("the recording is of another microcode");
            load_microcode(dol, c);
            c.boot(&mkdd::dsp::g_programs[0], static_cast<uint16_t>(e.field[1]));
            c.halted = false;
            if (comparison) comparison->resync();
        } else {
            c.cpu_mail = e.field[0], c.dsp_mail = e.field[1], c.ext_int = (e.field[2] & 1) != 0;
            ++r.runs;
            if (comparison) {
                if (const std::string what = comparison->run(c); !what.empty()) fail("native and lifted differ: " + what);
            } else {
                const uint64_t t0 = thread_time();
                c.run();
                r.work += thread_time() - t0;
            }
        }
    }
    std::fclose(f);
}
int run_replay(const qilin::Dol& dol, const std::string& path) {
    const auto once = [&](bool fast, mkdd::dsp::Comparison* comparison) {
        const auto r = std::make_unique<Replay>();
        replay_once(path, dol, *r, fast, comparison);
        return std::pair{r->runs, r->work};
    };
    mkdd::dsp::Comparison comparison;
    std::printf("%llu runs of the game's: native and lifted agree\n", static_cast<unsigned long long>(once(true, &comparison).first));
    for (const bool fast : {false, true}) {
        const auto [runs, work] = once(fast, nullptr);
        std::printf("%s: %llu a run (cycles on Windows, nanoseconds elsewhere)\n", fast ? "with the native routines" : "as lifted",
                    static_cast<unsigned long long>(work / std::max<uint64_t>(runs, 1)));
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::string dol_path, wav_path, aw_path, replay_path, record_path;
    unsigned frames = 200, voices = 1, subframes = 7;
    uint32_t aw_offset = 0, aw_bytes = 0, pitch = 0x1000, mixer_level = 0x1000;
    int volume = 0x3000;
    bool compare = false, effects = false, automatic = false, lifted = false;
    uint64_t seed = 1;
    Wave wave;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> unsigned long {
            if (i + 1 >= argc) fail(a + " needs a value");
            return std::strtoul(argv[++i], nullptr, 0);
        };
        if (a == "--wav" && i + 1 < argc) wav_path = argv[++i];
        else if (a == "--record" && i + 1 < argc) record_path = argv[++i];
        else if (a == "--replay" && i + 1 < argc) replay_path = argv[++i];
        else if (a == "--aw" && i + 1 < argc) aw_path = argv[++i], wave.wave = true;
        else if (a == "--frames") frames = static_cast<unsigned>(value());
        else if (a == "--voices") voices = static_cast<unsigned>(value());
        else if (a == "--subframes") subframes = static_cast<unsigned>(value());
        else if (a == "--pitch") pitch = static_cast<uint32_t>(value());
        else if (a == "--volume") volume = static_cast<int>(value());
        else if (a == "--level") mixer_level = static_cast<uint32_t>(value());
        else if (a == "--compare") compare = true;
        else if (a == "--effects") effects = true;
        else if (a == "--auto") automatic = true;
        else if (a == "--lifted") lifted = true;
        else if (a == "--seed") seed = value();
        else if (a == "--osc") wave.osc = static_cast<int>(value());
        else if (a == "--offset") aw_offset = static_cast<uint32_t>(value());
        else if (a == "--bytes") aw_bytes = static_cast<uint32_t>(value());
        else if (a == "--format") wave.format = static_cast<unsigned>(value());
        else if (a == "--samples") wave.samples = static_cast<unsigned>(value());
        else if (a == "--loop") wave.loop = true, wave.loop_start = static_cast<unsigned>(value()), wave.loop_end = static_cast<unsigned>(value());
        else if (dol_path.empty()) dol_path = a;
        else fail("unexpected argument " + a);
    }
    if (dol_path.empty()) fail("usage: mkdd_dsp_check <main.dol> [--wav out.wav] [--frames n] [--voices n] [--osc n | --aw ...]");
    if (voices > kChannelCount || wave.format > 3) fail("at most 64 voices; formats 0-3");

    auto dol = qilin::Dol::load(dol_path);
    if (!dol) fail(dol.error());
    if (wave.wave) {
        FILE* f = std::fopen(aw_path.c_str(), "rb");
        if (!f) fail("can't read " + aw_path);
        wave.aram = 0x10000;
        std::fseek(f, static_cast<long>(aw_offset), SEEK_SET);
        if (aw_bytes == 0 || wave.aram + aw_bytes > g_aram.size() || std::fread(g_aram.data() + wave.aram, 1, aw_bytes, f) != aw_bytes)
            fail("can't read the wave's bytes (--offset, --bytes)");
        std::fclose(f);
    }

    if (!replay_path.empty()) return run_replay(*dol, replay_path);
    if (compare) return run_compare(*dol, frames, seed, lifted);
    if (!record_path.empty()) {
        if (!g_recorder.start(std::fopen(record_path.c_str(), "wb"), 512u << 20)) fail("can't write " + record_path);
        g_comparison.recorder = &g_recorder;
        if (wave.wave) g_recorder.aram(wave.aram, g_aram.data() + wave.aram, aw_bytes);
    }
    boot(*dol);
    g_core.fast = !lifted;
    if (effects)
        for (unsigned i = 0; i < 4; ++i) {
            const uint32_t l = kFx + i * 0x20;
            put16(l, 1), put16(l + 2, static_cast<uint16_t>(8 + 3 * i)), put32(l + 4, kFxBuffers + i * 0x4000);
            put16(l + 8, 0x0D00), put16(l + 10, 0x3000), put16(l + 12, 0x0D60), put16(l + 14, 0x3000);
            for (unsigned t = 0; t < 8; ++t) put16(l + 16 + 2 * t, 0x0C00);
        }

    for (unsigned v = 0; v < voices; ++v) {
        // Spread the voices' pitches a little so they don't just add up.
        start_channel(v, wave, static_cast<uint16_t>(pitch + v * (pitch / 64)), static_cast<int16_t>(volume / static_cast<int>(voices > 4 ? voices / 4 : 1)));
        if (automatic) {
            const uint32_t c = kChannels + v * kChannelBytes;
            const auto level = static_cast<uint16_t>(volume / static_cast<int>(voices > 4 ? voices / 4 : 1));
            put16(c + 0x50, static_cast<uint16_t>((v % 128) << 8)), put16(c + 0x52, 0x2000), put16(c + 0x54, level), put16(c + 0x56, level), put16(c + 0x58, 1);
        }
    }

    std::vector<int16_t> out;
    out.reserve(size_t(frames) * subframes * 160);
    const uint64_t jumps0 = g_core.back_jumps;
    const auto t0 = std::chrono::steady_clock::now();
    const uint64_t cpu0 = thread_time();
    unsigned finished_at = 0;
    for (unsigned frame = 0; frame < frames; ++frame) {
        // DsyncFrame(subframes, left, right): mixer level in the low half.
        send_command({0x82000000u | (subframes << 16) | mixer_level, 0x80000000u | kLeft, 0x80000000u | kRight});
        for (unsigned sub = 1; sub <= subframes; ++sub) {
            run_subframe(sub);
            // The CPU's part between sub-frames: a finished channel is acknowledged and freed.
            for (unsigned i = 0; i < kChannelCount; ++i)
                if (channel_active(i) && channel_finished(i)) {
                    put16(kChannels + i * kChannelBytes + 2, 0);
                    put16(kChannels + i * kChannelBytes, 0);
                    if (!finished_at) finished_at = frame + 1;
                }
        }
        end_frame();
        for (unsigned i = 0; i < subframes * 80; ++i) {
            out.push_back(get16(kLeft + 2 * i));
            out.push_back(get16(kRight + 2 * i));
        }
    }
    const uint64_t cpu = thread_time() - cpu0;
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const double sound = double(frames) * subframes * 80 / 32000.0;

    double energy = 0;
    int peak = 0;
    size_t clipped = 0;
    for (int16_t v : out) {
        energy += double(v) * v;
        peak = std::max(peak, std::abs(int(v)));
        if (v == 32767 || v == -32768) ++clipped;
    }
    const double rms = out.empty() ? 0 : std::sqrt(energy / double(out.size()));
    std::printf("%u frames of %u sub-frames (%.2f s of sound at 32 kHz), %u voices: rms %.1f, peak %d, %zu clipped samples\n", frames,
                subframes, sound, voices, rms, peak, clipped);
    if (finished_at) std::printf("a voice finished in frame %u\n", finished_at);
    std::printf("DSP time %.1f ms: %.2f%% of real time on this machine, %llu %s a sub-frame; %llu backward jumps, %llu ARAM reads\n", seconds * 1000,
                100 * seconds / sound, static_cast<unsigned long long>(cpu / std::max(1u, frames * subframes)),
#if defined(_WIN32)
                "cycles",
#else
                "ns",
#endif
                static_cast<unsigned long long>(g_core.back_jumps - jumps0),
                static_cast<unsigned long long>(g_core.aram_reads));

    if (!wav_path.empty()) {
        FILE* f = std::fopen(wav_path.c_str(), "wb");
        if (!f) fail("can't write " + wav_path);
        const uint32_t bytes = static_cast<uint32_t>(out.size() * 2);
        auto le32 = [&](uint32_t v) { std::fputc(v & 255, f), std::fputc((v >> 8) & 255, f), std::fputc((v >> 16) & 255, f), std::fputc(v >> 24, f); };
        auto le16 = [&](unsigned v) { std::fputc(v & 255, f), std::fputc((v >> 8) & 255, f); };
        std::fwrite("RIFF", 1, 4, f), le32(36 + bytes), std::fwrite("WAVEfmt ", 1, 8, f), le32(16), le16(1), le16(2), le32(32000);
        le32(32000 * 4), le16(4), le16(16), std::fwrite("data", 1, 4, f), le32(bytes);
        for (int16_t v : out) le16(static_cast<uint16_t>(v));
        std::fclose(f);
        std::printf("wrote %s\n", wav_path.c_str());
    }
    if (rms < 1.0) fail("the mix is silent");
    if (clipped > out.size() / 100) fail("more than 1% of the mix is clipped");
    return 0;
}
