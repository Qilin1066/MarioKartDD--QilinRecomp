// The video interface's replacements (vi.cpp): which frame buffer they answer
// for, with the rest of the runtime stood in for below.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <utility>

#include "builds.hpp"
#include "audio.hpp"
#include "boot.hpp"
#include "gpu.hpp"
#include "os.hpp"
#include "profile.hpp"
#include "recorder.hpp"
#include "texture.hpp"
#include "threads.hpp"
#include "video.hpp"
#include "qilin/rt/report.hpp"

namespace rt = qilin::rt;

namespace {
uint64_t now = 1000;
std::function<void()> poll;
std::function<uint64_t()> deadline;
std::function<void(rt::Cpu&)> interrupt;
unsigned thread_reports = 0;
uint32_t shown_width = 0, shown_height = 0;
uint64_t noted_deadline = 0;
uint32_t certain_dest = 0;
}

namespace mkdd {
void set_pal50(bool on);
namespace gx {
RecorderStats& recorder_stats() {
    static RecorderStats s{};
    return s;
}
void request_frame_end(int) {}
bool copy_certain(uint32_t dest, uint64_t) {
    certain_dest = dest;
    return true;
}
PackStats texture_pack_stats() { return {}; }
}  // namespace gx
namespace enhance {
float frame_drawn() { return 1.0f; }
}  // namespace enhance
const AudioStats& audio_stats() {
    static const AudioStats s{};
    return s;
}
Stats gpu_stats() { return {}; }
uint64_t fifo_wait_ns() { return 0; }
void sync_decoder() {}
ProcessMemory process_memory() { return {}; }
void show_frame(uint32_t, uint32_t width, uint32_t height) {
    shown_width = width;
    shown_height = height;
}
void note_deadline(uint64_t ticks) { noted_deadline = ticks; }
void post_interrupt(std::function<void(rt::Cpu&)> work) { interrupt = std::move(work); }
void add_timer_source(std::function<void()> device_poll, std::function<uint64_t()> device_deadline, bool) {
    poll = std::move(device_poll);
    deadline = std::move(device_deadline);
}
uint64_t idle_time_ns() { return 0; }
uint64_t idle_spin_ns() { return 0; }
uint64_t time_base() { return now; }
uint64_t steady_ns_at(uint64_t ticks) { return ticks * 2000 / 81; }
void park_if_requested() {}
uint64_t poll_point_count() { return 0; }
uint64_t poll_clock_count() { return 0; }
uint64_t poll_clock_wakes() { return 0; }
uint64_t idle_spins() { return 0; }
void guest_callback(rt::Cpu&, uint32_t, uint32_t, uint32_t) {}
void wait_on(rt::Cpu&, uint32_t) {}
void wake_all(rt::Cpu&, uint32_t) {}
void log_threads() { ++thread_reports; }
void log_dvd_state() {}
bool sram_eurgb60() { return false; }  // (os.cpp's: a console saved at 50 Hz)
const char* thread_cpu_unit() { return "ticks"; }
}  // namespace mkdd

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}
bool set_option(const char* name, const char* value) {
#if defined(_WIN32)
    return _putenv_s(name, value) == 0;
#else
    return setenv(name, value, 1) == 0;
#endif
}
}  // namespace

namespace {
// The game's JFWDisplay::beginRender as far as vi.cpp's wrapper looks: the copy to the buffer to
// draw to, if the one drawn last is displayed.
constexpr uint32_t kDisplay = 0x80102000u, kVideo = 0x80103000u, kBuffers = 0x80104000u, kMode = 0x80105000u;
void begin_render(rt::Cpu&) {
    rt::poke16(kBuffers + 0x18, rt::peek16(kBuffers + 0x16));  // (the retrace it waits for)
    if (rt::peek16(kBuffers + 0x16) != rt::peek16(kBuffers + 0x18)) return;
    rt::poke16(kBuffers + 0x16, rt::peek16(kBuffers + 0x14));
    rt::poke16(kBuffers + 0x14, uint16_t(rt::peek16(kBuffers + 0x14) ^ 1));
}
void end_render(rt::Cpu&) {}
// LogoApp::calc at its start-up state: the question is to be shown (mShowDialog, +0x10), or not.
constexpr uint32_t kLogo = 0x80106000u;
uint32_t logo_dialog = 1;
void logo_calc(rt::Cpu& c) { rt::poke32(c.r[3] + 0x10, logo_dialog); }
}  // namespace

int main(int argc, char** argv) {
    const bool pal_boot = argc == 2 && std::strcmp(argv[1], "--pal-boot") == 0;
    const bool uncached_mode = argc == 2 && std::strcmp(argv[1], "--uncached-configure") == 0;
    qilin::set_running_build(*qilin::build_named(pal_boot ? "GM4P01" : "GM4E01"));
    const rt::FunctionEntry wrapped[] = {{0x8007A984u, begin_render}, {0x8007AE78u, end_render},  // (GM4E01's and GM4P01's)
                                         {qilin::running_build()->address("calc__7LogoAppFv"), logo_calc}};
    rt::init({{}, {}, wrapped});
    auto cpu = rt::new_cpu();
    const auto vi = [&](const char* name, uint32_t a = 0) {
        cpu.r[3] = a;
        const qilin::Place* const place = qilin::running_build()->place(name);  // (a wrapped one's name there says what it does)
        for (const auto& r : mkdd::vi_replacements())
            if (std::strcmp(name, r.name) == 0 || (place && place->address == r.address)) {
                r.fn(cpu);
                return cpu.r[3];
            }
        std::fprintf(stderr, "unknown replacement: %s\n", name);
        ++failures;
        return 0xDEADBEEFu;
    };
    constexpr uint32_t a = 0x80400000u, b = 0x80500000u;

    // The question at start-up: the European game's 50 or 60 Hz is the player's to answer, whatever is held (#14); the USA
    // game's progressive scan is answered from the saved flag (3), unless B is held.
    const auto asked = [&](uint32_t dialog) {
        logo_dialog = dialog;
        vi("calc__7LogoAppFv", kLogo);
        return rt::peek32(kLogo + 0x10);
    };
    if (pal_boot) {
        check(asked(1) == 1, "the European game's question of 50 or 60 Hz is left to the player");
    } else {
        const uint32_t held = qilin::running_build()->address("gGamePad1P") + 0x18;
        rt::poke32(held, 0);
        check(asked(1) == 3, "progressive scan saved on is applied without the question");
        check(asked(0) == 0, "no question of the game's own, none answered");
        rt::poke32(held, 0x200);
        check(asked(1) == 1, "B held at start-up keeps the question");
        rt::poke32(held, 0);
    }

    // The SDK's VIGetNextFrameBuffer (800B0514) reads NextBufAddr, which only VIFlush
    // (800B0480) sets from the buffer VISetNextFrameBuffer (800B04CC) noted.
    vi("VISetNextFrameBuffer", a);
    check(vi("VIGetNextFrameBuffer") == 0, "a buffer set but not flushed isn't the next one");
    vi("VIFlush");
    check(vi("VIGetNextFrameBuffer") == a, "the flush makes it the next one");
    vi("VISetNextFrameBuffer", b);
    check(vi("VIGetNextFrameBuffer") == a, "a new buffer set waits for its flush");
    vi("VIFlush");
    check(vi("VIGetNextFrameBuffer") == b, "and is the next one after it");
    check(vi("VIGetCurrentFrameBuffer") == 0, "nothing is shown before a retrace");

    check(mkdd::next_retrace_ns() == 0, "no retrace was scheduled before VIInit");
    vi("VIInit");
    check(deadline && mkdd::next_retrace_ns() == mkdd::steady_ns_at(deadline()),
          "the first deadline is visible from VIInit");
    if (!deadline || !poll) return 1;
    const auto tick = [&] {
        now = deadline();
        poll();
        if (auto work = std::exchange(interrupt, {})) work(cpu);
    };
    constexpr uint32_t render_mode = 0x80101000u;
    if (pal_boot) {
        constexpr uint64_t pal_period = mkdd::kTimerHz / 50;
        check(mkdd::vi_pal50() && mkdd::vi_field_hz() == 50.0 && deadline() - now == pal_period,
              "PAL boots with a 50 Hz first retrace before its first configured field");
        now += pal_period / 2;
        check(vi("VIGetCurrentLine") == 156, "the PAL boot field has the PAL scanline count");
        rt::poke32(render_mode, 4);  // PAL interlaced
        rt::poke16(render_mode + 4, 640);
        rt::poke16(render_mode + 8, 480);
        vi("VIConfigure", render_mode);
        vi("VIFlush");
        tick();
        check(mkdd::vi_pal50() && deadline() - now == pal_period, "the first configured PAL field stays at 50 Hz");

        mkdd::set_retrace_rate(60, 1);
        rt::poke32(render_mode, 20);  // EuRGB60 interlaced
        vi("VIConfigure", render_mode);
        check(mkdd::vi_pal50() && mkdd::vi_field_hz() == 50.0, "the active mode stays PAL until the requested mode takes effect");
        vi("VIFlush");
        tick();
        check(!mkdd::vi_pal50() && mkdd::vi_field_hz() == 60000.0 / 1001.0 &&
                  deadline() - now == mkdd::kTimerHz / 60 && noted_deadline == deadline(),
              "the first EuRGB60 field immediately starts with the host's 60 Hz timing");
        const auto shown_as = [&](uint32_t format) {  // the tick after VIConfigure and VIFlush
            rt::poke32(render_mode, format << 2);
            vi("VIConfigure", render_mode), vi("VIFlush"), tick();
            return vi("VIGetTvFormat");
        };
        check(shown_as(4) == 1 && mkdd::vi_pal50(), "the SDK's other PAL format runs at 50 Hz");
        check(shown_as(0) == 5 && !mkdd::vi_pal50() && shown_as(1) == 1 && mkdd::vi_pal50(), "an NTSC mode on a PAL console is shown at its 60 Hz, and the game goes on");
        return failures ? 1 : 0;
    }
    if (uncached_mode) {
        rt::poke32(render_mode, 2);  // NTSC progressive
        rt::poke16(render_mode + 4, 608);
        rt::poke16(render_mode + 8, 448);
        vi("VIConfigure", render_mode | 0x40000000u);
        vi("VIFlush");
        tick();
        check(shown_width == 608 && shown_height == 448, "VIConfigure accepts a descriptor in the uncached MEM1 mirror");
        now = (now + deadline()) / 2;
        check(vi("VIGetCurrentLine") == 262, "the uncached descriptor selects progressive scan");
        rt::poke32(render_mode, 1u << 2);
        vi("VIConfigure", render_mode), vi("VIFlush"), tick();
        check(vi("VIGetTvFormat") == 0 && !mkdd::vi_pal50() && shown_width == 608, "a PAL mode on an NTSC console is shown as its own, and the game goes on");
        return failures ? 1 : 0;
    }
    const auto show_frames = [&](uint32_t frames) {
        while (mkdd::frame_count() < frames) vi("VISetNextFrameBuffer", a);
        tick();
    };

    if (!set_option("MKDD_THREADS", "2,bad,0.5,0.5,1,-1,nan") ||
        !set_option("MKDD_PEEK", "817FFFF8:3")) return 2;
    rt::poke32(0x817FFFF8u, 0x11223344u);
    rt::poke32(0x817FFFFCu, 0x55667788u);
    rt::poke32(0x80100000u, 0xAABBCCDDu);
    rt::poke32(0x80100004u, 0xEEFF0011u);

    std::FILE* log = std::tmpfile();
    if (!log) return 2;
    rt::set_log_file(log);
    show_frames(30);
    check(thread_reports == 1, "an out-of-order diagnostic fires at its requested fractional time");
    show_frames(31);
    check(thread_reports == 1, "duplicate times do not report again on the next frame");
    if (!set_option("MKDD_PEEK", "80100000:1")) return 2;
    show_frames(60);
    check(thread_reports == 2, "a malformed time did not discard the rest of the schedule");
    if (!set_option("MKDD_PEEK", "80100000:1junk")) return 2;
    show_frames(120);
    check(thread_reports == 3, "each distinct valid time fires once");
    rt::set_log_file(nullptr);
    std::rewind(log);
    std::string recorded;
    char bytes[512];
    for (std::size_t count; (count = std::fread(bytes, 1, sizeof bytes, log)) != 0;)
        recorded.append(bytes, count);
    std::fclose(log);
    check(recorded.contains("guest threads at 0.500 s"), "the diagnostic preserves fractional times in the log");
    check(recorded.contains("817FFFF8: 11223344 55667788\n"), "the dump includes the last complete words of guest RAM");
    check(recorded.contains("80100000: AABBCCDD\n") && !recorded.contains("EEFF0011"),
          "a one-word request does not dump three additional words");
    check(recorded.contains("MKDD_PEEK: expected a guest RAM address"), "a malformed memory range is reported");

    mkdd::set_retrace_rate(std::numeric_limits<uint32_t>::max(), 1);
    tick();
    check(deadline() > now && deadline() - now == mkdd::kTimerHz * 1001 / 60000,
          "a rate too high for one tick falls back to the nominal period");
    mkdd::set_retrace_rate(60000, 1001);
    mkdd::set_retrace_speed(std::numeric_limits<double>::quiet_NaN());
    tick();
    check(deadline() > now && deadline() - now == mkdd::kTimerHz * 1001 / 60000,
          "an invalid speed falls back to the nominal rate");
    mkdd::set_pal50(true);
    mkdd::set_retrace_rate(60, 1);
    tick();
    check(deadline() - now == mkdd::kTimerHz / 50, "the PAL mode keeps its own rate through a host refresh change");
    mkdd::set_pal50(false);
    tick();
    check(deadline() - now == mkdd::kTimerHz / 60, "leaving PAL mode restores the latest host refresh rate");
    mkdd::set_pal50(true);
    mkdd::set_retrace_rate(50, 1);
    mkdd::set_pal50(false);
    tick();
    check(deadline() - now == mkdd::kTimerHz * 1001 / 60000,
          "leaving PAL mode returns to 59.94 Hz immediately even with a stale 50 Hz display sample");

    // beginRender's wrapper: which passes' copies are certain before the retrace.
    rt::poke32(qilin::running_build()->address("sManager__8JUTVideo"), kVideo);
    rt::poke32(qilin::running_build()->address("sManager__6JUTXfb"), kBuffers);
    rt::poke32(kVideo + 4, kMode);
    rt::poke16(kMode + 4, 608), rt::poke16(kMode + 6, 448), rt::poke16(kMode + 8, 448);
    rt::poke32(kBuffers, 0x80600000u), rt::poke32(kBuffers + 4, 0x80700000u), rt::poke32(kBuffers + 0x10, 2);
    rt::poke16(kBuffers + 0x14, 0), rt::poke16(kBuffers + 0x16, 1), rt::poke16(kBuffers + 0x18, 0);
    rt::poke32(kDisplay + 0x40, 0x01000000u);
    vi("VISetBlack", 0), vi("VIFlush"), tick();
    const auto pass = [&] {
        certain_dest = 0;
        vi("JFWDisplay::endRender (wrapped: the early frame end)", kDisplay);
        vi("JFWDisplay::beginRender (wrapped: whether its copy is certain)", kDisplay);
        return certain_dest;
    };
    check(pass() == 0, "the first pass's copy isn't certain: there is none before it to go by");
    check(pass() == 0x80700000u && pass() == 0x80600000u, "the next ones' are, each to the buffer in turn");
    rt::poke16(kDisplay + 0x14, 1);
    check(pass() == 0 && pass() != 0, "a copy with another gamma isn't, and the one after it is");
    rt::poke32(kMode + 0x32, 0x08080A0Cu);
    check(pass() == 0 && pass() != 0, "nor one with another copy filter");
    rt::poke32(kVideo + 0x2C, 0x01000000u);
    check(pass() == 0, "nor one with a black retrace coming (JUTVideo's flag)");
    rt::poke32(kVideo + 0x2C, 0);
    vi("VISetBlack", 1);
    check(pass() == 0, "nor with VISetBlack");
    vi("VISetBlack", 0);
    rt::poke32(kVideo + 0x38 + 0x1C, 1);
    check(pass() == 0, "nor where a retrace is waiting already, so that no other is waited for");
    rt::poke32(kVideo + 0x38 + 0x1C, 0);
    rt::poke32(kDisplay + 0x44, 0x80003100u);
    check(pass() == 0, "nor with a callback before the copy");
    rt::poke32(kDisplay + 0x44, 0);
    check(pass() != 0, "and with all that gone it is again");

    return failures ? 1 : 0;
}
