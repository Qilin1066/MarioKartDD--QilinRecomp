// mkdd: the recompiled game.
//
//   mkdd [--headless | --offscreen] <the disc: an image (.iso, .gcm, .ciso, .gcz, .wia, .rvz) or an extracted folder (sys/, files/)>
//
// The guest runs on threads of its own (threads.cpp); this thread owns the
// window and the GPU: it handles the window's events, draws the frames the
// guest records (renderer.cpp) and shows the frame buffer VI names.
// --headless runs without a window, GPU or sound; --offscreen draws without a
// window (with MKDD_DUMP=<folder>, every 60th frame shown is saved there as
// PPM; MKDD_DUMP_EVERY=n changes the 60).
// mkdd.ini in the game's data folder holds the settings (settings.hpp),
// which the settings menu (F1 or Esc, menu.hpp) changes; MKDD_SCALE
// overrides the render resolution.
// MKDD_INPUT plays the first controller port on a schedule, for runs without
// a player (MKDD_INPUT2 to MKDD_INPUT4 the others; a port with a script is
// connected from the start): "Start@12,A@14.5,Stick:-100:0@20+3" holds each
// for a fifth of a second, or for the seconds after a +, from that many
// seconds of game time (the game's frames over 60, so a slow GPU doesn't
// shift them); input_map.hpp has the whole of it.
#include <algorithm>
#include <atomic>
#include <cerrno>
#if defined(__ANDROID__)
#include <malloc.h>
#endif
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <functional>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <thread>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "boot.hpp"
#include "qilin/disc/disc.hpp"
#include "audio.hpp"
#include "background.hpp"
#include "card.hpp"
#include "hw.hpp"
#include "gx.hpp"
#include "gpu.hpp"
#include "gpu_load.hpp"
#include "pad_battery.hpp"
#include "picture_rate.hpp"
#include "picture_skip.hpp"
#include "disc_names.hpp"
#include "driving.hpp"
#include "enhance.hpp"
#include "eth.hpp"
#include "fiber.hpp"
#include "lan.hpp"
#include "hud.hpp"
#include "sound_mix.hpp"
#include "start_care.hpp"
#include "stop_words.hpp"
#include "interp.hpp"
#include "input.hpp"
#include "input_map.hpp"
#include "lap_book.hpp"
#include "late_input.hpp"
#include "latency.hpp"
#include "hotkeys.hpp"
#include "menu.hpp"
#include "menu_text.hpp"
#include "os.hpp"
#include "phone.hpp"
#include "priority.hpp"
#include "profile.hpp"
#include "settings.hpp"
#include "save_history.hpp"
#include "qilin/host/settings_storage.hpp"
#include "menu_text.hpp"
#include "build.hpp"
#include "qilin/host/cache_file.hpp"
#include "qilin/host/file_worker.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/host/player_language.hpp"
#include "qilin/host/session_end.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/thread.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/flight.hpp"
#include "qilin/rt/options.hpp"
#include "qilin/rt/program_image.hpp"
#include "qilin/rt/report.hpp"
#include "device_loss.hpp"
#include "renderer.hpp"
#include "texture.hpp"
#include "tuning.hpp"
#include "recorder.hpp"
#include "qilin/host/audio.hpp"
#include "qilin/host/display.hpp"
#include "qilin/host/pacing.hpp"
#include "qilin/host/precise_sleep.hpp"
#include "qilin/host/refresh_rate.hpp"
#include <SDL3/SDL_cpuinfo.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_messagebox.h>
#include <SDL3/SDL_platform.h>
#include <SDL3/SDL_power.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>
#if defined(QILIN_ANDROID)
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <pthread.h>
#endif
#include "android_touch.hpp"
#include "between_clock.hpp"
#include "clock_tick.hpp"
#include "early_show.hpp"
#include "threads.hpp"
#include "video.hpp"
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <timeapi.h>
#else
#include <unistd.h>
#endif
#if defined(QILIN_IOS)
// iPadOS and iOS: SDL's own main starts UIKit and calls this file's main
// (renamed SDL_main) on the main thread.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <cctype>
#include <exception>
#include "qilin/host/ios.hpp"
#include "qilin/rt/memory.hpp"
#endif

#ifndef MKDD_VERSION  // (CMake's project version)
#define MKDD_VERSION "?"
#endif

// The lifted code's tables (qilin lift's table.cpp and replaced.cpp), declared
// here rather than through its functions.hpp, so this file builds without the
// lifted code (the Windows download's prebuilt part, tools/player-kit).
namespace qilin::gen {
extern const ::qilin::rt::FunctionEntry kFunctions[];
extern const unsigned kFunctionCount;
extern const ::qilin::rt::ReplacedEntry kReplaced[];
extern const unsigned kReplacedCount;
extern const ::qilin::rt::FunctionEntry kWrapped[];
extern const unsigned kWrappedCount;
}  // namespace qilin::gen

namespace {
bool g_display_locked = false;  // the retraces run at the display's refresh (or a whole fraction of it)

// Vblank steering (Beat the Beat's, Windows): with the retraces locked to the
// display, nudge their speed (within 0.2%) so each frame is presented a few
// ms before a vblank, every frame alike: shown as soon after it's drawn as the
// display allows, without the slow drift between the two clocks bringing
// spells where a frame waits most of a refresh. A PI loop on the time from
// the present to the next vblank (the slack), against a target of 1 ms plus
// four standard deviations of its spread, at least what vblanks just missed have
// asked for (host/pacing.hpp's VblankMargin), bounded by half a refresh. A picture whose
// frame the GPU is still drawing counts from when it will have finished, by the time
// its last frames took: with a slow GPU the present alone said nothing about that.
// The display's vblanks: the system's own word (Windows), or what the pictures shown tell.
qilin::host::Display* g_vblank_display = nullptr;
bool vblank_times(uint64_t& vblank, uint64_t& period) {
    return mkdd::display_vblank(vblank, period) || (g_vblank_display && g_vblank_display->seen_vblank(vblank, period));
}
struct VblankSteer {
    double mean = 0, var = 0, integral = 0, delta = 0;
    uint64_t last = 0, frames = 0, late = 0, slack_count = 0;
    double slack_sum = 0, target = 0;
    qilin::host::VblankMargin margin;
} g_vbl;
// The GPU's own time on one of the game's frames lately (ns; 0 until timed).
uint64_t gpu_frame_ns() {
    static uint64_t ns = 0, timed = 0, average = 0;
    const auto& r = mkdd::gx::recorder_stats();
    const uint64_t t = r.gpu_timed.load(std::memory_order_relaxed);
    if (t >= timed + 30) {
        const uint64_t n = r.gpu_ns.load(std::memory_order_relaxed);
        average = (n - ns) / (t - timed), ns = n, timed = t;
    }
    return average;
}
// `ended_ns`, with pictures between frames: the end of the game's frame is what is held to its place before a vblank,
// not the present. That waits for the display, so it stands still however the game's clock runs, and steered by it
// the game ran 0.2% fast or slow and passed the vblank every few seconds.
void steer_to_vblank(uint64_t drawn_ns = 0, uint64_t ended_ns = 0) {
    uint64_t vblank = 0, period = 0;
    if (!g_display_locked || !vblank_times(vblank, period)) return;
    const uint64_t gpu = drawn_ns ? gpu_frame_ns() : 0;
    const uint64_t now = ended_ns ? ended_ns : std::max(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()),
        drawn_ns + gpu);
    const double dt = g_vbl.last ? double(now - g_vbl.last) : 0;
    g_vbl.last = now;
    if (dt <= 0 || dt > 4.0 * 1e9 / 59.0) {  // a long gap (loading, the menu): start the averages again
        g_vbl.frames = 0;
        return;
    }
    const double p = double(period);
    double since = std::fmod(double(int64_t(now - vblank)), p);
    if (since < 0) since += p;
    const double slack = p - since;  // to the next vblank
    g_vbl.target = qilin::host::vblank_target_slack(p, std::sqrt(g_vbl.var), g_vbl.margin.least_ns());
    double e = slack - g_vbl.target;
    if (e > p / 2) e -= p;
    if (e < -p / 2) e += p;
    const bool missed = g_vbl.frames >= 16 && std::abs(g_vbl.mean) < 0.5e6 && slack > p - 0.5e6;  // just missed one
    if (missed) ++g_vbl.late;
    g_vbl.margin.shown(missed);
    ++g_vbl.frames;
    constexpr double a = 1.0 / 16;  // about a quarter of a second
    if (g_vbl.frames == 1) g_vbl.mean = e, g_vbl.var = 0;
    const double d = e - g_vbl.mean;
    g_vbl.mean += a * d;
    g_vbl.var = (1 - a) * (g_vbl.var + a * d * d);
    if (g_vbl.frames < 16) return;
    g_vbl.slack_sum += slack, ++g_vbl.slack_count;
    // Presenting early (slack above the target) slows the game a little. Kp 1/s, Ki 0.25/s^2.
    const double es = g_vbl.mean / 1e9, dts = dt / 1e9;
    g_vbl.integral = std::clamp(g_vbl.integral + 0.25 * es * dts, -0.001, 0.001);
    g_vbl.delta = std::clamp(-(1.0 * es + g_vbl.integral), -0.002, 0.002);
    if (g_vbl.frames % 4 == 0) mkdd::set_retrace_speed(1.0 + g_vbl.delta);
}

// The retrace rate for the display the window is on (video.hpp's
// set_retrace_rate), as host/pacing.hpp chooses it: the display's refresh, or
// a whole fraction of it, when that is the console's 59.94 Hz to within half
// a percent; otherwise, without vsync and on a variable-refresh display
// (which follows the game on its own), the console's own 59.94 Hz by the
// clock. Logged when it changes.
void match_retrace_to_display(qilin::host::Display& display) {
    namespace rt = qilin::rt;
    static uint64_t chosen = 0;  // num << 32 | den
    uint32_t n = 0, d = 0;
    const double field_hz = mkdd::vi_field_hz();
    auto* window = static_cast<SDL_Window*>(display.sdl_window());
    if (const SDL_DisplayMode* m = window ? SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window)) : nullptr) {
        const auto refresh = qilin::host::display_refresh(m->refresh_rate_numerator, m->refresh_rate_denominator, m->refresh_rate);
        n = refresh.num, d = refresh.den;
    }
#if defined(QILIN_ANDROID)
    // What Android's display listener said (GameActivity.java): SDL's mode keeps the refresh the
    // screen had as it opened, not the one asked for since (GameActivity's askRefresh).
    if (const float hz = mkdd::display_refresh_hz(); hz > 0) {
        static float said = 0;
        if (hz != said) rt::log("the display refreshes at %.2f Hz (Android)", double(said = hz));
        n = uint32_t(std::lround(double(hz) * 1000.0)), d = 1000;
    }
#endif
    const double display_hz = n && d ? double(n) / double(d) : 0;
    const qilin::host::RetraceRate r = qilin::host::retrace_rate(n, d, display.picture().vsync, display.picture().variable_refresh, field_hz);
    g_display_locked = r.locked;
    mkdd::g_display_hz.store(display_hz, std::memory_order_relaxed);
    const uint64_t key = uint64_t(r.num) << 32 | r.den;
    if (key == chosen) return;
    chosen = key;
    mkdd::set_retrace_rate(r.num, r.den);
    if (r.locked)
        rt::log("retraces at %.3f Hz, matching the display's %.3f Hz refresh (a frame every %u)", r.hz(), display_hz, r.every);
    else
        rt::log("retraces at %.3f Hz, the console's own%s", field_hz,
                !display.picture().vsync              ? " (no vsync)"
                : display.picture().variable_refresh ? " (variable refresh)"
                : display_hz > 0                     ? " (the display's refresh isn't near a multiple of it: frames are uneven)"
                                                     : "");
}
}  // namespace

#if defined(_WIN32)
// Windows' tick of a millisecond, asked for or given back as the power is now. True: changed.
static bool look_at_clock_tick() {
    static mkdd::ClockTick tick(std::getenv("MKDD_TIMER_TICK"), qilin::host::has_precise_timers());
    SYSTEM_POWER_STATUS power{};
    std::optional<bool> on_battery;
    if (GetSystemPowerStatus(&power) && power.ACLineStatus <= 1) on_battery = power.ACLineStatus == 0;  // (255: not known)
    return tick.look(on_battery, [](bool on) { return (on ? timeBeginPeriod(1) : timeEndPeriod(1)) == TIMERR_NOERROR; });
}
#endif

// Passes of the main loop, for the watchdog, and what the loop is doing (a phrase that lives
// for the program), for its report of a loop that has stopped.
static std::atomic<uint64_t> g_main_passes{0};
static std::atomic<const char*> g_main_doing{"starting"};
static void main_doing(const char* what) { g_main_doing.store(what, std::memory_order_relaxed); }
// The same for the flight recorder, and the main loop's development work, which no player has.
namespace stage {
using qilin::rt::flight::Kind;
constexpr qilin::rt::flight::Stage input{"the window's events, input and settings", Kind::work}, draw{"drawing a frame of the game", Kind::work},
    show{"showing the picture", Kind::work}, renew{"making everything again on a new graphics device", Kind::wait}, clock{"the picture's time", Kind::idle},
    dump{"a picture read back and written (MKDD_DUMP, MKDD_DFF)", Kind::test};
}  // namespace stage
static qilin::rt::flight::Pictures g_shown_pictures{"the pictures shown"};

// A thread that only watches: says in the log when the game draws no new
// frame for 10 s while not paused (stuck, or a long load), and when the main
// loop (input, drawing, presenting) stops for 5 s, and when each goes again.
// It changes nothing: the log is for working out what happened.
static void start_watchdog() {
    try { qilin::rt::start_thread([] {
        namespace rt = qilin::rt;
        mkdd::set_this_thread_priority(mkdd::Priority::background);
        rt::set_thread_role("the watchdog");
        uint32_t frames = mkdd::frame_count();
        uint64_t passes = g_main_passes.load(std::memory_order_relaxed);
        unsigned game_still = 0, main_still = 0;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            const uint32_t f = mkdd::frame_count();
            if (f != frames || mkdd::game_parked()) {
                if (game_still >= 10) rt::log("watchdog: the game draws again, after %u s without a new frame", game_still);
                frames = f, game_still = 0;
            } else if (++game_still == 10 || game_still == 60) {
                // With what the game was doing: its threads and the drive at the next retrace
                // (vi.cpp), the last file it opened, and the main loop's state.
                rt::log("watchdog: the game has drawn no new frame for %u s (stuck, or a long load); %s; the main loop: %s", game_still,
                        mkdd::dvd_last_open().c_str(), g_main_doing.load(std::memory_order_relaxed));
                mkdd::request_stuck_report();
                mkdd::request_masked_poll_report();  // (a loop with interrupts off, where no retrace comes)
            }
            const uint64_t p = g_main_passes.load(std::memory_order_relaxed);
            if (p != passes) {
                if (main_still >= 5) rt::log("watchdog: the main loop runs again, after %u s stopped", main_still);
                passes = p, main_still = 0;
            } else if (++main_still == 5) {
                rt::log("watchdog: the main loop (input, drawing, presenting) has been stopped for 5 s, at: %s",
                        g_main_doing.load(std::memory_order_relaxed));
            }
        }
    }).detach();
    } catch (const std::system_error&) {}  // (it only watches)
}

// MKDD_PACE_LOG=<file> (development): when each of the game's frames was finished and drawn, and for each picture
// between them when the loop last looked for a frame, when the picture is seen, and its moment (the frame's number
// less one, and the phase), in nanoseconds. Its steps against the seen times' are how even the motion is.
struct PaceLog {
    std::FILE* out = [] {
        const std::filesystem::path path = qilin::rt::environment_path("MKDD_PACE_LOG");
        return path.empty() ? nullptr : qilin::rt::open_file(path, "w");
    }();
    void frame(uint64_t ended, uint64_t drawn) const {
        if (out) std::fprintf(out, "frame,%llu,%llu\n", static_cast<unsigned long long>(ended), static_cast<unsigned long long>(drawn));
    }
    void picture(uint64_t looked, uint64_t seen, uint64_t serial, double phase) const {
        if (out) std::fprintf(out, "picture,%llu,%llu,%llu,%.4f\n", static_cast<unsigned long long>(looked), static_cast<unsigned long long>(seen), static_cast<unsigned long long>(serial), phase);
    }
};

// Pictures presented (the game's frames, and those between them), for the readout.
static uint64_t g_pictures_shown = 0;  // counted and reported on the render thread

// What the GPU can't keep up with (gpu_load.hpp), with a window (what is drawn offscreen is compared: MKDD_GPU_LOAD=1
// turns it on there too). On the render thread.
static mkdd::GpuLoad g_gpu_load;
static mkdd::CopyPatience g_copy_patience;
// Whether the game's own pictures may be left out now (picture_skip.hpp). MKDD_LEAVE_OUT=1: always, 0: never (tests).
static bool may_leave_out(const mkdd::Settings& s) {
    static const int asked = [] { const char* e = std::getenv("MKDD_LEAVE_OUT"); return !e || !*e ? -1 : *e != '0'; }();
    return asked >= 0 ? asked == 1 : s.keep_speed && g_gpu_load.leaving_out();
}
static unsigned g_window_scale = 0;  // the render resolution the window's size asks for, on auto (0: the player's own)
// Whether this device's GPU is taken for a low-end one (phone.hpp; Android only), for low_end_gpu = auto.
// Development (MKDD_HIDDEN_WINDOW=1): the whole program, window, menu and all, with the window never shown;
// MKDD_SHOTS=<folder>: every MKDD_DUMP_EVERY-th picture of it as the player would see it, what lies over the game too.
static bool hidden_window() { return std::getenv("MKDD_HIDDEN_WINDOW") != nullptr; }
static bool g_low_end_auto = false;
static bool gpu_load_watched(bool window) {
    static const bool on = [] { const char* e = std::getenv("MKDD_GPU_LOAD"); return !e || std::strcmp(e, "0") != 0; }();
    static const bool always = [] { const char* e = std::getenv("MKDD_GPU_LOAD"); return e && std::strcmp(e, "1") == 0; }();
    return on && (window || always);
}
// The frame rate asked for, less what the load has taken.
// The PC's own battery saver is on (Windows; a phone's is phone.hpp's): no pictures between frames, as there.
static bool battery_saver() {
#if defined(_WIN32)
    static auto next = std::chrono::steady_clock::time_point{};
    static bool on = false;
    if (const auto t = std::chrono::steady_clock::now(); t >= next) {
        next = t + std::chrono::seconds(1);
        SYSTEM_POWER_STATUS power{};
        const bool now = mkdd::battery_saver_on(GetSystemPowerStatus(&power) != 0, power.SystemStatusFlag);
        if (now != on) qilin::rt::log("the battery saver is %s", now ? "on: no pictures between the game's frames" : "off");
        on = now;
    }
    return on;
#else
    return false;
#endif
}
static bool g_window_hidden = false;  // minimised: pictures between frames are drawn for nobody
static mkdd::FrameRate frame_rate_now(const mkdd::Settings& s) {
    return mkdd::rate_drawn(s.frame_rate, double(s.frame_rate_hz), mkdd::g_display_hz.load(std::memory_order_relaxed), mkdd::vi_field_hz(),
                            {g_window_hidden, battery_saver(), g_gpu_load.between_off(), mkdd::phone::hot(), mkdd::phone::saving(), unsigned(g_gpu_load.share())});
}
static void set_gpu_load_policy(const mkdd::Settings& s, bool low_end, bool watched) {
    // A setting chosen starts afresh, with the low-end GPU limits where applicable.
    const auto now = std::tuple{s.frame_rate, s.frame_rate_hz, s.scale, low_end, s.keep_speed};
    static std::optional<std::tuple<mkdd::FrameRate, unsigned, unsigned, bool, bool>> chosen;
    if (now == chosen) return;
    const bool first = !chosen;
    chosen = now;
    if (!first) g_gpu_load.reset(), g_copy_patience.reset(), mkdd::gx::set_copies_awaited(true);
    if (low_end) g_gpu_load.start_given_up(s.scale == 0);
    if (low_end && (first || !watched))
        qilin::rt::log("low-end GPU (low_end_gpu = %s): %sno pictures between frames, from the start%s",
                       s.low_end_gpu == mkdd::LowEndGpu::on ? "on" : "auto", s.scale == 0 ? "half the wide picture's columns and " : "",
                       watched ? "; each back when the GPU has room" : "");
}
static void watch_gpu_load(const mkdd::Settings& s, double display_hz, unsigned frames, unsigned left_out, double gpu_ms, unsigned pictures, double picture_ms,
                           double draw_ms, double picture_draw_ms, mkdd::Menu* menu, bool window) {
    using Change = mkdd::GpuLoad::Change;
    const bool low_end = mkdd::low_end_in_effect(s, g_low_end_auto), watched = gpu_load_watched(window);
    set_gpu_load_policy(s, low_end, watched);
    const bool wide = s.scale == 0 && mkdd::enhance::widening() > 1.01f;
    const auto given_up = [&] {
        if (menu)
            menu->set_given_up(g_gpu_load.between_off(), wide && g_gpu_load.columns_off(), g_gpu_load.scale_for(g_window_scale) < g_window_scale, low_end);
    };
    if (!watched) { given_up(); return; }
    const double field_hz = mkdd::vi_field_hz();
    mkdd::GpuLoad::Second second;
    second.left_out = left_out, second.can_leave_out = s.keep_speed;
    second.frames = frames, second.gpu_ms = gpu_ms, second.field_hz = field_hz, second.pictures = pictures, second.picture_ms = picture_ms;
    second.draw_ms = draw_ms, second.picture_draw_ms = picture_draw_ms;
    // (Unlimited is as many as the GPU can draw: there is no telling how many it would be; taken as twice, and none
    // counted as missing. `display_hz` is the rate shown at, the player's own number too: with vsync no more than
    // the display's, so that a number above it has no pictures missing either.)
    second.unlimited = s.frame_rate == mkdd::FrameRate::unlimited;
    second.picture_hz = second.unlimited ? 2 * field_hz : std::max(display_hz * g_gpu_load.share(), field_hz);
    second.between = !g_gpu_load.between_off() && mkdd::interp::between_frames(field_hz);
    second.wide = wide;
    second.scale = g_window_scale;
    static const bool early = [] { const char* e = std::getenv("MKDD_GPU_LOAD"); return e && std::strcmp(e, "early") == 0; }();
    second.early = early;
    {   // The game's waits for a few pixels of the picture before (CopyPatience).
        static uint64_t waited_before = 0;
        uint64_t waits = 0, waited = 0;
        mkdd::gx::cpu_copy_waits(waits, waited);
        const double ms = double(waited - std::exchange(waited_before, waited)) / 1e6;
        if (s.keep_speed && g_copy_patience.second(double(frames) < 0.95 * field_hz, ms, gpu_ms * double(frames - std::min(left_out, frames)))) {
            mkdd::gx::set_copies_awaited(g_copy_patience.waiting());
            qilin::rt::log("GPU load: %u frames in the last second, %.0f ms of it waiting for the depth the game reads back: %s", frames, ms,
                           g_copy_patience.waiting() ? "waited for again" : "the last answer is taken instead, for now");
        }
    }
    const Change c = g_gpu_load.second(second);
    given_up();
    if (c == Change::none) return;
    if (c == Change::fewer_between || c == Change::more_between) {
        qilin::rt::log("GPU load: %u frames and %u pictures in the last second, %.1f ms of GPU a frame, %.1f of them a picture between (the drawing thread: %.1f and %.1f): %s, at 1 in %u, for now; mkdd.ini is not changed",
                       frames, pictures, gpu_ms, picture_ms, draw_ms, picture_draw_ms, c == Change::fewer_between ? "fewer pictures between frames" : "more pictures between frames again", g_gpu_load.share());
        return;
    }
    const char* const what = c == Change::drop_between      ? "pictures between frames off (frame_rate)"
                             : c == Change::drop_columns    ? "half the columns for the wide picture (render_resolution = auto)"
                             : c == Change::leave_out       ? "some of the game's own pictures are left out while it is behind, so that the game keeps its speed (keep_speed)"
                             : c == Change::lower_scale     ? "a lower render resolution (render_resolution = auto)"
                             : c == Change::raise_scale     ? "a higher render resolution again"
                             : c == Change::restore_columns ? "all the wide picture's columns again"
                                                            : "pictures between frames on again";
    qilin::rt::log("GPU load: %u frames in the last second, %.1f ms of GPU and %.1f of the drawing thread each: %s, for now; mkdd.ini is not changed", frames, gpu_ms, draw_ms, what);
}

// The F3 readout's details (each second) and the timing log (each 5 s).
static void report_timing(qilin::host::Display* display, mkdd::Menu* menu, qilin::host::AudioOut* audio, mkdd::Renderer* renderer = nullptr,
                          const mkdd::Settings* settings = nullptr, double display_hz = 0) {
    namespace rt = qilin::rt;
    using clock = std::chrono::steady_clock;
    static auto next = clock::now() + std::chrono::seconds(1);
    static unsigned seconds = 0;
    const auto t = clock::now();
    if (t < next) return;
    next = t + std::chrono::seconds(1);
    // Per frame over the last second: the game's recording, the main thread's
    // drawing, the GPU's own time, and waiting to present.
    struct Totals {
        uint64_t frames, record, rendered, render, gpu_ns, gpu_timed, between_ns, between_timed, shown, left_out, gpu_wait, between_draw, between_drawn;
    };
    const mkdd::gx::RecorderStats& g = mkdd::gx::recorder_stats();
    const auto rd = [](const std::atomic<uint64_t>& v) { return v.load(std::memory_order_relaxed); };
    const Totals now{rd(g.frames), rd(g.record_ns), rd(g.rendered) - rd(g.confirmed), rd(g.render_ns), rd(g.gpu_ns), rd(g.gpu_timed),
                     renderer ? renderer->between_gpu_ns() : 0, renderer ? renderer->between_timed() : 0, g_pictures_shown, rd(g.left_out),
                     rd(g.gpu_wait_ns), renderer ? renderer->between_draw_ns() : 0, renderer ? renderer->between_drawn() : 0};
    static Totals last = now;
    const auto per = [](uint64_t a, uint64_t b, uint64_t n) { return n ? double(a - b) / 1e6 / double(n) : 0.0; };
    const double record = per(now.record, last.record, now.frames - last.frames);
    const double draw = per(now.render, last.render, now.rendered - last.rendered);
    const double gpu_ms = per(now.gpu_ns, last.gpu_ns, now.gpu_timed - last.gpu_timed);
    const unsigned left_out = unsigned(now.left_out - last.left_out);  // the game's frames not drawn in this second,
    const unsigned logic_fps = unsigned(now.rendered - last.rendered) + left_out;  // and all of them
    if (settings && renderer) watch_gpu_load(*settings, display_hz, logic_fps, left_out, gpu_ms + per(now.between_ns, last.between_ns, logic_fps),
                                              unsigned(now.shown - last.shown), per(now.between_ns, last.between_ns, now.between_timed - last.between_timed),
                                              std::max(0.0, draw - per(now.gpu_wait, last.gpu_wait, now.rendered - last.rendered)),
                                              per(now.between_draw, last.between_draw, now.between_drawn - last.between_drawn), menu,
                                              display && display->sdl_window());
    const auto between_before = last.between_ns;
    last = now;
    // Pictures between frames: how many were shown, and what the newest frame's matrices paired with.
    static uint64_t shown_last = 0;
    const uint64_t shown_now = g_pictures_shown;
    const unsigned shown_fps = unsigned(shown_now - shown_last);
    shown_last = shown_now;
    const bool between = renderer && mkdd::interp::between_frames(mkdd::vi_field_hz());
    const mkdd::interp::Blender::Counts pairs = between ? renderer->pairing() : mkdd::interp::Blender::Counts{};
    double present_wait = 0.0;
    if (display) {
        const auto ps = display->take_present_stats();
        present_wait = ps.presents ? ps.wait_ms / ps.presents : 0.0;
    }
    // Sound: kept over the 5 s for the log.
    static qilin::host::AudioOut::Stats sound{};
    static uint64_t sound_pushes = 0;
    static double sound_sum = 0;
    double sound_now = 0;
    if (audio) {
        const auto a = audio->take_stats();
        sound_now = a.average_ms;
        sound_sum += a.average_ms * a.pushes, sound_pushes += a.pushes;
        sound.max_ms = std::max(sound.max_ms, a.max_ms);
        sound.empty += a.empty, sound.dropped += a.dropped, sound.dropped_ms += a.dropped_ms, sound.ratio = a.ratio;
    }
    if (menu && menu->frame_times_shown()) {
        char a[96], b[96];
        std::snprintf(a, sizeof a, "game %.1f ms  draw %.1f ms  GPU %.1f ms", record, draw, gpu_ms);
        std::snprintf(b, sizeof b, "present wait %.1f ms  sound %.0f ms queued", present_wait, sound_now);
        char c[128];
        if (between)
            std::snprintf(c, sizeof c, "logic %u fps  shown %u fps  matrices: %u of %u paired, %u alone, %u jumped; %u cuts", logic_fps,
                          shown_fps, pairs.paired, pairs.loads, pairs.alone, pairs.jumped, pairs.cuts);
        else
            std::snprintf(c, sizeof c, "logic %u fps  shown %u fps", logic_fps, shown_fps);
        std::vector<std::string> lines{a, b, c};
        if (left_out) {
            std::snprintf(c, sizeof c, "left out %u of %u pictures (the GPU is behind)", left_out, logic_fps);
            lines.emplace_back(c);
        }
        if (const auto l = mkdd::what_limits(logic_fps, mkdd::vi_field_hz(), gpu_ms + per(now.between_ns, between_before, logic_fps), record, draw);
            l != mkdd::Limit::none)
            lines.emplace_back(mkdd::limit_text(l));
        menu->set_frame_details(std::move(lines));
    }
    static unsigned logic_sum = 0, shown_sum = 0, left_sum = 0;
    logic_sum += logic_fps, shown_sum += shown_fps, left_sum += left_out;
    if (++seconds % 5) return;
    const auto ft = display ? display->frame_times().summary() : qilin::host::FrameTimes::Summary{};
    if (ft.frames)
        rt::log("  frame times (last %.0f s): %.1f fps (%.2f ms), 1%% low %.1f fps, 0.1%% low %.1f fps, worst %.1f ms; waiting to present %.2f ms a frame",
                ft.average_ms * double(ft.frames) / 1000.0, ft.fps, ft.average_ms, ft.low1_fps, ft.low01_fps, ft.worst_ms, present_wait);
    if (between)
        rt::log("  pictures between frames: logic %.1f fps, shown %.1f fps; the newest frame's matrices: %u of %u paired, %u alone, %u jumped; "
                "%u views, %u cuts; %.2f ms of GPU a picture",
                logic_sum / 5.0, shown_sum / 5.0, pairs.paired, pairs.loads, pairs.alone, pairs.jumped, pairs.views, pairs.cuts,
                renderer->between_gpu_ms());
    if (left_sum) rt::log("  pictures left out: %u of the game's %u frames (the GPU is behind; keep_speed)", left_sum, logic_sum);
    logic_sum = shown_sum = left_sum = 0;
    {  // The game's thread stopped for a copy it reads back (texture.hpp): a stall the frame times show without the cause.
        static uint64_t waits_last = 0, wait_ns_last = 0;
        uint64_t waits = 0, wait_ns = 0;
        mkdd::gx::cpu_copy_waits(waits, wait_ns);
        if (waits > waits_last)
            rt::log("  copies the game reads back: waited for the GPU %llu times, %.2f ms in all", static_cast<unsigned long long>(waits - waits_last),
                    double(wait_ns - wait_ns_last) / 1e6);
        waits_last = waits, wait_ns_last = wait_ns;
    }
    if (g_vbl.slack_count) {
        rt::log("  vblank steering: presented %.2f ms before the vblank on average (target %.2f), %llu just missed; game clock %+.3f%%",
                g_vbl.slack_sum / double(g_vbl.slack_count) / 1e6, g_vbl.target / 1e6, static_cast<unsigned long long>(g_vbl.late),
                g_vbl.delta * 100.0);
        g_vbl.slack_sum = 0, g_vbl.slack_count = 0, g_vbl.late = 0;
    }
    // (Said whenever the device ran dry, pushes or not: a game stalled for the whole 5 s too.)
    if (audio && (sound_pushes || sound.empty || sound.dropped)) {
        const double queued = sound_pushes ? sound_sum / double(sound_pushes) : 0.0;
        rt::log("  sound: %.1f ms queued on average (aiming for %.0f), %.1f at most, then the device's %.1f ms: about %.0f ms behind the game; "
                "played at %.4fx; ran dry %u times, dropped %.0f ms in %u times%s",
                queued, audio->target_ms(), sound.max_ms, audio->device_period_ms(), queued + audio->device_period_ms(), sound.ratio,
                sound.empty, sound.dropped_ms, sound.dropped, sound.empty ? " (ran dry: a gap heard each time; a larger [sound] latency avoids them)" : "");
        sound = {}, sound_sum = 0, sound_pushes = 0;
    }
}

namespace {
// The host asking the program to end other than at the window's close button: Ctrl+C, Ctrl+Break, the
// console window closed, the session ending (Windows), or SIGINT, SIGTERM or SIGHUP where SDL doesn't
// turn them into its quit event (elsewhere). They ended the process on the spot: no pipeline cache
// saved, a memory card write cut off, a pad left rumbling.
// Counted here, and taken by the main loop as the window's close is (a save under way first; a
// second request: at once). `g_host_quit_soon`: the system ends the process itself in about 5 s.
std::atomic<int> g_host_quit{0};
std::atomic<bool> g_host_quit_soon{false};
#if defined(_WIN32)
BOOL WINAPI on_console_event(DWORD event) {
    if (event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT) {
        g_host_quit.fetch_add(1);
        return TRUE;  // (handled: the main loop ends the program)
    }
    g_host_quit_soon.store(true);
    g_host_quit.fetch_add(1);
    // Windows ends the process as soon as this returns: wait for the main loop to end it (it doesn't
    // return from that), within the 5 s the system gives.
    Sleep(4800);
    return TRUE;
}
// Signing out and shutting down don't come that way to a program with a window (session_end.hpp).
void on_session_end() {
    g_host_quit_soon.store(true);
    g_host_quit.fetch_add(1);
}
#elif !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
void on_quit_signal(int) {
    if (g_host_quit.fetch_add(1) >= 2) _exit(130);  // a third: the main loop isn't answering
}
void catch_quit_signal(int number) {
    struct sigaction action {};
    action.sa_handler = on_quit_signal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_RESTART;  // (a read or write under way goes on)
    struct sigaction before {};
    // (nohup's, or a shell's for a program in the background: left ignored)
    if (sigaction(number, nullptr, &before) == 0 && before.sa_handler == SIG_IGN) return;
    sigaction(number, &action, nullptr);
}
#endif

#if defined(_WIN32)
// The reason the game stopped, in a box waiting for its OK, where nobody sees the log go by: the
// game started without the launcher, in a console of its own, which closes with it (from The
// Simpsons: Road Rage QilinRecomp). None where stderr goes to a file or a pipe (the launcher's, a
// test's) or to a console shared with the shell the game was typed in.
bool stderr_seen() {
    const HANDLE out = GetStdHandle(STD_ERROR_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) return false;
    DWORD mode = 0;
    if (!GetConsoleMode(out, &mode)) return true;  // a file, a pipe, or thrown away on purpose
    DWORD processes[2] = {};
    return GetConsoleProcessList(processes, 2) > 1;
}
std::atomic<bool> g_box_up{false};
char g_stop_reason[1400];
DWORD WINAPI stop_box(void*) {
    g_box_up = true;
    wchar_t wide[1400] = L"";
    MultiByteToWideChar(CP_UTF8, 0, g_stop_reason, -1, wide, 1399);
    // (Not owned by the game's window, whose thread may be the one that stopped; above it, as it may fill the screen.)
    MessageBoxW(nullptr, wide, L"Mario Kart: Double Dash!! has stopped", MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
    return 0;
}
void show_stop_reason(const char* why) {
    if (stderr_seen()) return;
    static std::atomic<bool> shown{false};
    if (shown.exchange(true)) Sleep(INFINITE);  // (the first ends the process, after its box)
    const char* const build = qilin::rt::build();
    std::snprintf(g_stop_reason, sizeof g_stop_reason, "%.900s\n\nThis version: %.200s\nThe log, mkdd.log beside the settings, says more.",
                  why, build ? build : "");
    // On a thread of its own: a box on the window's thread would run the window's messages, and with
    // them the renderer that has perhaps just failed. (None can start while the one that failed holds
    // the system's loader lock: then there's no box, and the game ends without it.)
    if (const HANDLE box = CreateThread(nullptr, 0, stop_box, nullptr, 0, nullptr)) {
        if (WaitForSingleObject(box, 5000) == WAIT_TIMEOUT && g_box_up) WaitForSingleObject(box, INFINITE);
        CloseHandle(box);
    }
}
#endif

// The file a start leaves in the data folder until the game's first picture (main).
std::filesystem::path starting_file(const std::filesystem::path& folder) { return folder / "mkdd.starting"; }
bool g_starting = false;  // made by this run, and still there
#if defined(QILIN_ANDROID)
// What the last starts came to (start_care.hpp), until this one's first picture.
std::optional<mkdd::StartCare> g_start_care;
void keep_start_care(const std::string& text) {
    if (!qilin::host::cache_file::write(qilin::host::user_folder() / "mkdd.starts", text)) qilin::rt::log("mkdd.starts can't be written");
}
#endif
// Where a start's time goes, for the log's one line about it, at the first picture (ms since run()).
struct StartTimes {
    std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
    double disc = 0, device = 0, renderer = 0, sound = 0;
    bool said = false;
    double now() const { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count(); }
} g_start;
void start_done() {
    if (!std::exchange(g_start.said, true))
        qilin::rt::log("start: the disc and main.dol read by %.0f ms, the window and the graphics device made by %.0f, the renderer by %.0f, "
                       "the sound device by %.0f; the first picture at %.0f ms",
                       g_start.disc, g_start.device, g_start.renderer, g_start.sound, g_start.now());
#if defined(QILIN_ANDROID)
    if (g_start_care) keep_start_care(g_start_care->shown()), g_start_care.reset();
#endif
    if (!std::exchange(g_starting, false)) return;
    std::error_code ec;
    std::filesystem::remove(starting_file(qilin::host::user_folder()), ec);
}
}  // namespace

#if defined(QILIN_IOS)
static std::filesystem::path g_ios_log;  // mkdd.log, where ios::start put stderr (empty: kept on stderr)
#endif

// (On iPadOS main is at the end: the disc from Documents, on a big stack.)
static int run(int argc, char** argv) {
    namespace rt = qilin::rt;
    // The build (rt::build: the game, its version and the platform), first in the log and named in a
    // fatal error's or a crash's report from here on (which may be sent on its own, or be all that is
    // left of a log past its 64 MiB), and above a usage error's message.
    rt::set_build("Mario Kart: Double Dash!! QilinRecomp " MKDD_VERSION);
    const auto usage = [](int code) {
        std::FILE* out = code ? stderr : stdout;
        std::fprintf(out, "%s\n", rt::build());
        std::fputs("usage: mkdd [--headless | --offscreen] [--] <disc image or extracted folder>\n"
                   "       an image: .iso, .gcm, .ciso, .gcz, .wia, .rvz or .tgc, alone, in parts (.001) or in an archive (.zip, .7z, .gz, .xz, .zst, .bz2)\n"
                   "       mkdd --bench-record <file.dff> [times] | --render-dff <file.dff> <out.ppm> [loops]\n", out);
        return code;
    };
    const std::string_view first = argc >= 2 ? argv[1] : "";
    if (argc == 2 && (first == "--help" || first == "-h")) return usage(0);
    bool headless = false, offscreen = false;
    const auto scale_override = rt::env_integer<int>("MKDD_SCALE");
    const char* folder = nullptr;
    // --bench-record <file.dff> [times]: time the recorder on a captured frame (gpu.hpp).
    const char* bench_dff = nullptr;
    unsigned bench_times = 200;
    if (first == "--bench-record") {
        if (argc < 3 || argc > 4 || !*argv[2]) return usage(2);
        bench_dff = argv[2];
        if (argc >= 4) {
            const auto times = rt::parse_integer<int>(argv[3]);
            if (!times) {
                std::fprintf(stderr, "%s\n--bench-record: invalid count: %s\n", rt::build(), argv[3]);
                return 2;
            }
            bench_times = static_cast<unsigned>(std::max(1, *times));
        }
        folder = argv[2];
    }
    // --render-dff <file.dff> <out.ppm> [loops]: draw a captured frame with our renderer (below).
    const char* render_dff = nullptr;
    const char* render_out = nullptr;
    unsigned render_loops = 1;
    if (first == "--render-dff") {
        if (argc < 4 || argc > 5 || !*argv[2] || !*argv[3]) return usage(2);
        render_dff = argv[2], render_out = argv[3];
        if (argc >= 5) {
            const auto loops = rt::parse_integer<int>(argv[4]);
            if (!loops) {
                std::fprintf(stderr, "%s\n--render-dff: invalid count: %s\n", rt::build(), argv[4]);
                return 2;
            }
            render_loops = static_cast<unsigned>(std::max(1, *loops));
        }
        folder = argv[2];
    }
    bool options = true;
    for (int i = (bench_dff || render_dff) ? argc : 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (options && arg == "--") options = false;
        else if (options && arg == "--headless") headless = true;
        else if (options && arg == "--offscreen") offscreen = true;
        else if (options && arg.starts_with('-')) {
            std::fprintf(stderr, "unknown option: %s\n", argv[i]);
            return usage(2);
        } else if (!folder && !arg.empty()) folder = argv[i];
        else return usage(2);
    }
    if (!folder) return usage(2);
    if (headless && offscreen) {
        std::fputs("--headless and --offscreen cannot be used together\n", stderr);
        return usage(2);
    }
    rt::fetch_program_image();           // (a page of it first needed in a race stood the picture still)
    mkdd::set_command_line(argc, argv);  // for the game's reset
    mkdd::start_profiler();              // MKDD_PROFILE, for development
    rt::flight::count_faults([] { return mkdd::process_memory().faults; });
    rt::flight::count("textures decoded", mkdd::gx::recorder_stats().textures_decoded);
    rt::flight::count("ms of disc reads (the console's drive)", mkdd::g_drive_ticks, mkdd::kTimerHz / 1000);
    rt::flight::start();                 // (why a picture came late: MKDD_FLIGHT)
#if defined(_WIN32)
    // Windows' clock ticks every 15.6 ms unless a program asks for finer: a thousand interrupts a second, for as long as
    // it runs, paused or not. The waits that need it (to a retrace, to a frame) have timers of their own that end as
    // well without, so it isn't asked for on battery where the system has those (Windows 10 1803 and later). On the
    // mains it is, for the waits of the system, the driver and SDL as well. MKDD_TIMER_TICK=1 or 0: always, or never.
    // (Looked at again in the main loop: clock_tick.hpp.)
    (void)look_at_clock_tick();
#endif
    mkdd::tune_process();  // Windows: above-normal priority; no throttling when the window is hidden or covered
    // The main loop presents frames: ahead of shader compiles and cache saves.
    mkdd::set_this_thread_priority(mkdd::Priority::high);
#if !defined(QILIN_IOS)  // (an app runs once, in a container of its own)
    // One copy of the game to a data folder (paths.hpp), taken before the log is turned over. A
    // copy started again by the game's reset (restart.cpp) waits for the old one to let go.
    // (Side-by-side test runs give each its own folder: MKDD_SAVE_DIR.)
    if (!bench_dff && !render_dff && !qilin::host::lock_user_folder(3000)) {
        const std::string text = "Mario Kart: Double Dash!! is already running with the data folder " + qilin::utf8_path(qilin::host::user_folder()) +
                                 ". Close it first: two copies would overwrite each other's saves and settings.";
        std::fprintf(stderr, "%s\nmkdd: %s\n", rt::build(), text.c_str());
        if (!headless && !offscreen) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Mario Kart: Double Dash!!", text.c_str(), nullptr);
        return 3;
    }
    mkdd::g_before_restart = [] { qilin::host::unlock_user_folder(); };
#endif
    // The log, beside the settings: mkdd.log for this run, mkdd.old.log
    // the run before. On Windows the console closes with the game, so after
    // a crash the file is what's left to read (or send).
    g_start.began = std::chrono::steady_clock::now();
    rt::install_crash_handler();
    rt::set_thread_role("the main thread (the window, drawing, presenting)");
#if defined(_WIN32)
    if (!headless && !offscreen && !hidden_window() && !bench_dff && !render_dff) rt::on_crash(show_stop_reason), rt::on_fatal(show_stop_reason);
#endif
    // The host layer's fatal errors (Vulkan, SDL, the sound device) go through rt::fatal: into the log too.
    qilin::host::set_fatal_handler([](const char* message) { rt::fatal(nullptr, "%s", message); });
    qilin::host::set_note_handler([](const char* message) { rt::log("%s", message); });
    std::filesystem::path log_for_report;
#if defined(QILIN_IOS)
    // iPadOS: stderr is the log already (ios::start: mkdd.log in the data
    // folder, the one before kept as mkdd.old.log).
    static const std::string ios_log_path = qilin::utf8_path(g_ios_log);
    if (!ios_log_path.empty()) {
        rt::set_log_path(ios_log_path.c_str());
        log_for_report = g_ios_log;
    }
#else
    if (!bench_dff && !render_dff) {  // (a benchmark or a replay leaves the game's log alone)
        const std::filesystem::path dir = qilin::host::user_folder(), log = dir / "mkdd.log";
        std::error_code ec;
        // A reset can start this copy before the previous run closes its log.
        // Rename waits for the file to be released, and opening exclusively
        // keeps the previous log intact if it still occupies this name.
        qilin::rt::rename_file(log, dir / "mkdd.old.log", ec);
        const std::string log_path = qilin::utf8_path(log);
        if (ec && ec != std::errc::no_such_file_or_directory) {
            std::fprintf(stderr, "mkdd: the previous log %s was preserved because it could not be moved (%s)\n",
                         log_path.c_str(), ec.message().c_str());
        } else {
            errno = 0;
            if (std::FILE* f = qilin::rt::open_file(log, "wx")) {
                rt::set_log_file(f);  // open until the process ends
                rt::set_log_path(log_path.c_str());
                log_for_report = log;
            } else {
                const std::string why = std::generic_category().message(errno ? errno : EIO);
                std::fprintf(stderr, "mkdd: the log %s can't be written (%s): only here\n", log_path.c_str(), why.c_str());
            }
        }
    }
#endif
    rt::log("%s", rt::build());  // (the build, first in the log)
    rt::init({std::span(qilin::gen::kFunctions, qilin::gen::kFunctionCount),
              std::span(qilin::gen::kReplaced, qilin::gen::kReplacedCount),
              std::span(qilin::gen::kWrapped, qilin::gen::kWrappedCount)});
    mkdd::hud::set_follows_world(mkdd::mtxtag::follows_world);
    mkdd::init_hardware();
    // A recording replayed with no game (--bench-dff, --render-dff) is read with GM4E01's places
    // (its matrix tags name them); a game's build is chosen by its main.dol (load_game).
    if (bench_dff || render_dff) qilin::set_running_build(*qilin::build_named("GM4E01"));
    if (bench_dff) {  // then out at once: the GPU thread is waiting, and exit's destructors would wait for it
        const int code = mkdd::bench_recording(bench_dff, bench_times);
        rt::flush_log();
        std::fflush(nullptr);
        std::_Exit(code);
    }
    if (render_dff) {
        // The read back's size: the largest frame buffer a GameCube has (640x528, PAL's; this game
        // draws 608x448), so any picture fits at its own size.
        constexpr uint32_t kReadW = 640, kReadH = 528;
        // A frame captured with MKDD_DFF, replayed through the recorder and drawn by the
        // renderer with no game running: our picture of the very commands Dolphin's FIFO player
        // draws from the same file (tools/check/picture_check.py compares the two), starting as
        // the player starts and looping as it loops (replay_dff).
        qilin::host::Display::Options o;
        o.title = "Mario Kart: Double Dash!!";
        o.headless = true;
        o.width = kReadW, o.height = kReadH;
        o.picture.scaling = qilin::host::Scaling::integer;  // a pixel for a pixel
        o.picture.smooth = false;
        qilin::host::Display display(o);
        unsigned scale = 1;
        if (scale_override) scale = static_cast<unsigned>(std::clamp(*scale_override, 1, 8));
        mkdd::Renderer renderer(display.gpu(), scale, 1);
        renderer.set_true_color(std::getenv("MKDD_TRUE_COLOR") != nullptr);  // (the console's 18 bits unless asked)
        // Shown at its own size, a pixel for a pixel (this game's 608x448, in the middle of the
        // read back), and written so: Dolphin dumps the same pixels at its raw resolution, and the
        // two compare without either being resampled.
        uint32_t shown_w = 0, shown_h = 0;
        mkdd::replay_dff(render_dff, render_loops, [&](mkdd::gx::Frame& f) {
            f.captured = true;  // (MKDD_PROBE follows a pixel through a replayed frame too)
            renderer.render(f);
            for (const auto& c : f.copies)
                if (const qilin::host::Image* x = c.to_xfb ? renderer.xfb(c.dest) : nullptr) {
                    shown_w = x->width / scale, shown_h = x->height / scale;
                    display.present_image(x->image, x->view, x->width, x->height, float(shown_w) / float(shown_h), shown_h);
                }
        });
        if (!shown_w) rt::fatal(nullptr, "--render-dff: %s has no copy to the screen", render_dff);
        if (shown_w > kReadW || shown_h > kReadH)
            rt::fatal(nullptr, "--render-dff: a %ux%u picture doesn't fit the %ux%u read back", shown_w, shown_h, kReadW, kReadH);
        const std::vector<uint8_t> px = display.read_back();
        if (!rt::write_ppm(qilin::native_path(render_out), px, kReadW, kReadH, shown_w, shown_h))
            rt::fatal(nullptr, "--render-dff: %s can't be written", render_out);
        rt::flush_log();
        std::fflush(nullptr);
        std::_Exit(0);
    }
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
    // Other programs' Vulkan overlays (Steam's, OBS's, RivaTuner's...) load into the game unasked, and
    // one that misbehaves can keep the window black. A start leaves mkdd.starting in the data folder
    // until its first picture: the start after one that never got there leaves them out, as
    // QILIN_VULKAN_LAYERS=off always does (=on: never). (From Ridge Racer 7 QilinRecomp.)
    std::string layers_note;
    if (!headless) {
        const char* asked = std::getenv("QILIN_VULKAN_LAYERS");
        if (asked && std::strcmp(asked, "on") != 0 && std::strcmp(asked, "off") != 0)
            rt::fatal(nullptr, "QILIN_VULKAN_LAYERS is on or off, not \"%s\"", asked);
        std::error_code ec;
        if (asked && std::strcmp(asked, "off") == 0) layers_note = "QILIN_VULKAN_LAYERS=off";
        else if (!asked && !offscreen && std::filesystem::exists(starting_file(qilin::host::user_folder()), ec))
            layers_note = "the last start didn't get as far as the game's first picture";
        if (!layers_note.empty()) qilin::host::Gpu::leave_out_overlays();
    }
#endif
    // While the disc is opened and checked: the graphics driver found and read in, a fifth of a second or more.
    // (After leave_out_overlays: that writes the environment, which the driver reads.)
#if !defined(QILIN_IOS)
    if (!headless) qilin::host::Gpu::start_early();
#endif
    // Validate the disc before applying a pending save change.
    mkdd::load_game(folder);
    g_start.disc = g_start.now();
    std::string restore_error;
    bool restore_set_aside = false;
    if (!mkdd::apply_save_restore(qilin::host::user_folder(), restore_error, &restore_set_aside)) {
        if (!restore_set_aside) {
            // A request still waiting is retried at every startup. Say how to start without it.
            std::error_code ec;
            const std::filesystem::path waiting = qilin::host::user_folder() / "restore-save.applying.txt";
            if (std::filesystem::exists(rt::storage_path(waiting), ec))
                rt::fatal(nullptr, "save recovery: %s. Close any program that may be using the save (a cloud sync, an antivirus) and "
                                   "start again, or delete %s to start without restoring", restore_error.c_str(), qilin::utf8_path(waiting).c_str());
            rt::fatal(nullptr, "save recovery: %s", restore_error.c_str());
        }
        rt::log("save recovery: %s", restore_error.c_str());
    }
    // The natives, at the places of the build main.dol has chosen (load_game; build.hpp).
    rt::provide(mkdd::os_replacements());
    rt::provide(mkdd::dvd_replacements());
    rt::provide(mkdd::vi_replacements());
    rt::provide(mkdd::thread_replacements());
    rt::provide(mkdd::pad_replacements());
    mkdd::g_card_off_thread = true;
    mkdd::set_card_words([](const char* text) { return mkdd::tr(text); }, mkdd::reason);
    rt::provide(mkdd::card_replacements());
    rt::provide(mkdd::exi_replacements());
    rt::provide(mkdd::ar_replacements());
    rt::provide(mkdd::enhance::replacements());
    rt::provide(mkdd::sound_mix::wrappers());  // the music's, the effects' and the voices' own volumes
    rt::provide(mkdd::enhance::wrappers());  // the iris wipe, round on a widened picture
    rt::provide(mkdd::mtxtag::wrappers());  // Race2D's marks over karts, flagged for the HUD's placing
    rt::provide(mkdd::mtxtag::replacements());  // the tagged matrix loaders: pictures between frames (interp.hpp)

    const std::filesystem::path data = qilin::host::user_folder();
    std::vector<std::string> settings_problems;
    mkdd::Settings settings = mkdd::load_settings(data, &settings_problems);
#if defined(QILIN_ANDROID)
    mkdd::speak_for(settings.menu_language);
#endif
    // What a report needs of the computer, and what the player has changed.
    rt::log("computer: %s, %d threads, %d MB of memory%s", SDL_GetPlatform(), SDL_GetNumLogicalCPUCores(), SDL_GetSystemRAM(),
            SDL_GetPowerInfo(nullptr, nullptr) == SDL_POWERSTATE_ON_BATTERY ? ", on battery" : "");
    rt::log("settings changed from the defaults: %s", mkdd::changed_settings(settings).c_str());
    const bool lan_on = settings.lan;  // (from the next start: this run's; its other players go on, so nothing pauses by itself)
    // The files written in play on the file thread (the settings, F9 captures) are waited for at every way out.
    mkdd::g_before_exit_files = [] { (void)qilin::host::file_writes().wait(std::chrono::seconds(10)); };
    rt::on_fatal_exit([] { (void)qilin::host::file_writes().wait(std::chrono::seconds(5)); });
    mkdd::enhance::set_draw_distance(settings.draw_distance);
    // No settings yet: the game in the computer's own language, if this disc has it.
    if (settings.first_start && !headless && !offscreen) {
        const int own = qilin::host::players_language({"en", "de", "fr", "es", "it"}, [](unsigned code) { return mkdd::build::current().offers_language(code); });
        if (own >= 0 && unsigned(own) != settings.language) {
            settings.language = unsigned(own);
            mkdd::save_settings(data, settings);
            rt::log("settings: the first start, in this computer's language (%d)", own);
        }
    }
    if (std::error_code ec; settings.mods && std::filesystem::is_directory(data / "mods", ec)) {
        const mkdd::OwnFiles own = mkdd::use_own_files(data / "mods");
        rt::log("mods: %zu files in place of the disc's, %zu left out", own.used, own.left_out);
        mkdd::g_own_files_used = own.used, mkdd::g_own_files_left_out = own.left_out;
    }
    // SRAM's language, sound mode and progressive flag; the component cable is the console's hardware (VIGetDTVStatus).
    mkdd::set_console(settings.language, settings.sound != 0, settings.progressive, settings.eu_rgb60);
    mkdd::g_component_cable.store(settings.component_cable, std::memory_order_relaxed);
    mkdd::g_disc_speed.store(float(settings.disc_speed), std::memory_order_relaxed);
    {  // LAN play: the Broadband Adapter in serial port 1, for this run, as the settings say (eth.hpp)
        mkdd::LanSettings lan;
        lan.on = settings.lan;
        lan.port = static_cast<uint16_t>(settings.lan_port);
        lan.multicast = settings.lan_multicast;
        if (lan.on) lan.files = mkdd::own_files_mark();
        std::string why;
        if (!mkdd::lan::parse_peers(settings.lan_peers, lan.peers, why)) rt::log("LAN: the peers are left out: %s", why.c_str());
        mkdd::set_lan(lan);
        rt::provide(mkdd::eth_replacements());
    }
    // Which ports hold the steering wheel rather than a controller (pad.cpp), as the settings say.
    for (unsigned p = 0; p < mkdd::kPlayers; ++p) mkdd::set_gc_wheel(int(p), settings.players[p].wheel);
    // The picture's shape in races (enhance.hpp); everything else is shown 4:3.
    float aspect = 4.0f / 3.0f;
    std::unique_ptr<qilin::host::Display> display;
    std::unique_ptr<mkdd::Renderer> renderer;
    // A renderer on the display's device, and where that is lost meanwhile (a driver that can't take the start of it: it ended
    // the game), twice more on another, a plain one.
    const auto make_renderer = [&](unsigned at_scale) {
        namespace host = qilin::host;
        for (unsigned lost = 0;; ++lost) {
            const bool was = host::throw_lost(lost < 2);
            const char* call = nullptr;
            try {
                const bool plain = display->gpu().plain;
                renderer = std::make_unique<mkdd::Renderer>(display->gpu(), at_scale, settings.anisotropy, plain ? 1 : settings.msaa);
            } catch (const host::DeviceLost& why) {
                call = why.call;
            }
            host::throw_lost(was);
            if (!call) return;
            rt::log("the graphics device was lost (%s) as the renderer was made: once more, without the driver's optional extensions", call);
            host::Gpu::set_plain(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            display->renew_device();
        }
    };
    std::function<void()> renewed = [] {};  // (another renderer: what is saved at the exit is its)
    std::unique_ptr<mkdd::Menu> menu;
    // Texture packs (texture.hpp): textures/load and textures/dump in the data folder, as the settings
    // say; told again only when they change or `again` (the menu's Reload): telling reads the load folder again.
    auto apply_texture_packs = [&, told = -1](bool again = false) mutable {
        const int now = (settings.texture_load ? 1 : 0) | (settings.texture_dump ? 2 : 0);
        if (!renderer || (now == told && !again)) return;
        told = now;
        mkdd::gx::set_texture_packs(settings.texture_load ? data / "textures" / "load" : std::filesystem::path{},
                                    settings.texture_dump ? data / "textures" / "dump" : std::filesystem::path{});
    };
    unsigned renderer_scale = 1;
    auto begin_game = [begun = false]() mutable {
        if (!std::exchange(begun, true)) mkdd::run_on_host_thread([](void*) { mkdd::start_game(); }, nullptr);
    };
    // The game starts while the sound device opens (the system can take a good part of a second over
    // that, Bluetooth longer); what it plays before, at its start, is silence.
    // (MKDD_AUDIO=1: sound without a window too, to test its queue; SDL_AUDIO_DRIVER=dummy plays to nowhere.)
    const bool with_sound = (!headless && !offscreen) || std::getenv("MKDD_AUDIO");
    static std::atomic<qilin::host::AudioOut*> sounding{nullptr};
    if (with_sound)
        mkdd::set_audio_sink([](const int16_t* lr, size_t frames, unsigned rate, void*) {
            if (auto* const out = sounding.load(std::memory_order_acquire)) out->push(lr, frames, rate);
        }, nullptr);
    if (!headless) {
        qilin::host::Gpu::prefer(settings.gpu);
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
        if (!offscreen)  // (looked for before the disc was opened, above)
            if (std::FILE* f = qilin::rt::open_file(starting_file(data), "wb")) {
                std::fputs("The game started and hasn't shown its first picture yet (or it never did: then the next start leaves other "
                           "programs' Vulkan overlays out of the game). The game deletes this file at its first picture.\n", f);
                std::fclose(f);
                g_starting = true;
            }
#endif
#if defined(QILIN_ANDROID)
        {
            std::string kept;
            (void)rt::read_file(data / "mkdd.starts", kept);
            g_start_care.emplace(kept, rt::build());
            keep_start_care(g_start_care->begun());
            if (g_start_care->careful()) {
                qilin::host::Gpu::set_plain(true);
                rt::log("this start goes without the graphics driver's optional extensions, the saved pipelines and those made ahead: %s (%u in a row)",
                        g_start_care->failed() ? "the last didn't get as far as the first picture" : "only so did the last starts get that far", g_start_care->failed());
            }
        }
#endif
        qilin::host::Display::Options o;
        o.title = "Mario Kart: Double Dash!!";
        o.headless = offscreen;
        if (!offscreen) o.controller_history = data / "controller-paths";
        if (offscreen) o.width = 1280, o.height = 960;  // what MKDD_DUMP saves: the picture as shown (4:3, the game's 608x448 EFB filling it), 960 lines
        if (!offscreen && settings.window_width && settings.window_height)
            o.width = settings.window_width, o.height = settings.window_height, o.size_kept = true;
        o.x = settings.window_x == mkdd::kWindowCentered ? o.kCentered : settings.window_x;
        o.y = settings.window_y == mkdd::kWindowCentered ? o.kCentered : settings.window_y;
        o.maximized = settings.window_maximized;
        o.fullscreen = settings.fullscreen;
        o.monitor = settings.monitor;
        o.never_shown = !offscreen && hidden_window();
        o.picture = mkdd::picture_of(settings);
        // The game starts now, beside the window and the graphics device: it sets itself up and reads its
        // first files, and stops at the retrace after its first picture until there is something to draw
        // it with, its own time standing still meanwhile.
        mkdd::set_gc_pad(0, mkdd::GcPad{true, 0, 0, 0, 0, 0, 0, 0});  // (as the main loop has it from its first pass: never unplugged)
        mkdd::gx::set_rendering(true);
        mkdd::g_graphics_ready.store(false, std::memory_order_relaxed);
        begin_game();
        display = std::make_unique<qilin::host::Display>(o);
        g_start.device = g_start.now();
        {
            const qilin::host::Gpu& gpu = display->gpu();
            rt::log("graphics driver: %s, %s", gpu.name.c_str(), gpu.driver.c_str());
            for (const std::string& line : gpu.described()) rt::log("graphics driver: %s", line.c_str());
            std::string offered;
            for (const std::string& layer : gpu.layers) offered += (offered.empty() ? "" : "; ") + layer;
            rt::log("Vulkan layers the loader offers (another program's implicit ones load into the game unasked): %s", offered.empty() ? "none" : offered.c_str());
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
            if (!layers_note.empty()) {
                rt::log("Vulkan: other programs' overlay layers (Steam's, OBS's, RivaTuner's...) are left out of this run: %s", layers_note.c_str());
                if (layers_note != "QILIN_VULKAN_LAYERS=off")
                    settings_problems.push_back("The last start didn't get as far as the game's first picture, so this one leaves other programs' "
                                                "overlays (Steam's, OBS's, RivaTuner's...) out of the game. If it works now, one of those was the cause.");
            }
#endif
        }
        if (!display->mode_note().empty()) rt::log("%s", display->mode_note().c_str());
        if (auto* w = static_cast<SDL_Window*>(display->sdl_window()))
            if (const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(w)))
                rt::log("display: %dx%d at %.2f Hz%s", m->w, m->h, double(m->refresh_rate), settings.variable_refresh ? " (variable refresh)" : "");
#if defined(QILIN_ANDROID)
        {
            const uint64_t memory = mkdd::physical_memory_bytes();
            g_low_end_auto = mkdd::low_end_gpu(display->device_name(), memory);
            rt::log("this phone's GPU and %.1f GB of memory: %s (low_end_gpu = auto)", double(memory) / double(uint64_t{1} << 30),
                    g_low_end_auto ? "a low-end one" : "not a low-end one");
        }
#endif
        const bool watched = gpu_load_watched(display->sdl_window() != nullptr);
        set_gpu_load_policy(settings, mkdd::low_end_in_effect(settings, g_low_end_auto), watched);
        // Auto uses 1x on Android. Elsewhere it asks for enough 480-line pictures to fill the window.
        int window_w = 0, window_h = 0;
        if (auto* w = static_cast<SDL_Window*>(display->sdl_window())) SDL_GetWindowSizeInPixels(w, &window_w, &window_h);
        unsigned scale = mkdd::render_scale(settings, window_h);
        if (settings.scale == 0) {
            // A software driver and a Raspberry Pi's GPU start at the console's own resolution, and are
            // given more if they can (gpu_load.hpp); from the window's they were slow for the first ten seconds.
            const qilin::host::Gpu& gpu = display->gpu();
            g_window_scale = scale;
            if (watched &&
                (gpu.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU || gpu.name.find("V3D") != std::string::npos))
                g_gpu_load.start_at(1);
            scale = g_gpu_load.scale_for(scale);
        }
        if (settings.scale == 0) rt::log("render resolution auto: %ux for a window %d pixels high", scale, window_h);
        if (mkdd::enhance::aspect_supported()) {
            aspect = mkdd::aspect_ratio(settings, window_h > 0 ? float(window_w) / float(window_h) : 4.0f / 3.0f);
            mkdd::enhance::set_aspect(aspect, settings.hud);
        }
        {  // the HUD moved in from the screen's edges (a custom placement)
            float across = 0, down = 0;
            mkdd::hud_insets(settings, across, down);
            mkdd::hud::set_insets(across, down);
        }
        if (mkdd::enhance::frame_rate_supported()) mkdd::enhance::set_frame_rate(frame_rate_now(settings), 0);
        else rt::log("frame rate: the game's own (pictures between frames aren't in this build)");
        if (scale_override) scale = static_cast<unsigned>(std::clamp(*scale_override, 1, 8));
        make_renderer(scale);
        if (renderer) renderer->set_lod_bias(float(settings.lod_bias) / 4.0f);
        g_vblank_display = display.get();
        display->set_pipeline_cache(renderer->pipeline_cache());  // (the window's own pipelines kept with the game's)
        static mkdd::Renderer* saving = nullptr;  // what was compiled since the last save, kept for next time
        saving = renderer.get();
        mkdd::g_before_exit = [] {
            if (saving) saving->save_now();
        };
        renewed = [&] { saving = renderer.get(); };
        rt::log("drawing with %s, the EFB at %ux%s%s", display->device_name().c_str(), scale,
                display->gpu().dynamic_blend ? "; blend state set per draw (no pipeline to build for a new one)" : "",
                display->gpu().present_wait ? "; waits for each frame to reach the screen" : "");
        renderer_scale = scale;
        if (!offscreen) {
            menu = std::make_unique<mkdd::Menu>(*display, settings, data, log_for_report);
            menu->set_running_scale(scale);
            menu->set_low_end_auto(g_low_end_auto);
            std::string startup_notice;
            if (restore_set_aside) startup_notice = mkdd::filled("The previous save couldn't be restored. {0}", mkdd::reason(restore_error));
            for (const std::string& line : settings_problems) {
                if (!startup_notice.empty()) startup_notice += '\n';
                startup_notice += mkdd::reason(line);
            }
            if (!startup_notice.empty()) menu->notify(startup_notice);
        }
        apply_texture_packs();
        mkdd::graphics_ready();
        g_start.renderer = g_start.now();
    }
    std::unique_ptr<qilin::host::AudioOut> audio;
    qilin::host::AudioOut::Options sound_wanted{settings.sound_device, settings.sound_output, settings.sound_latency_ms};
    std::chrono::steady_clock::time_point sound_wanted_since{};
    if (with_sound) {
        // (With no window nothing reads SDL's events, so SDL mustn't turn Ctrl+C or a kill into one.)
        if (headless) SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
        qilin::host::AudioOut::Options ao;
        ao.device = settings.sound_device, ao.output = settings.sound_output, ao.latency_ms = settings.sound_latency_ms;
        begin_game();
        audio = std::make_unique<qilin::host::AudioOut>(ao);
        rt::log("sound: %s, %s; %.0f ms queued ahead of a %.1f ms device period%s", audio->device_name().c_str(),
                audio->surround() ? "5.1 from the game's Dolby Surround" : "stereo", audio->target_ms(), audio->device_period_ms(),
                audio->latency_raised() ? " (the latency asked for is less than this device can be kept fed with: raised)" : "");
        sounding.store(audio.get(), std::memory_order_release);
        g_start.sound = g_start.now();
    }
    // The host's other ways of asking the program to end (g_host_quit): from now, the main loop takes them.
#if defined(_WIN32)
    SetConsoleCtrlHandler(on_console_event, TRUE);
    qilin::host::watch_session_end(on_session_end);  // (the window is made by now)
#elif !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
    // With a window SDL makes SIGINT and SIGTERM its quit event, the window's close; without one, here.
    if (headless || offscreen) catch_quit_signal(SIGINT), catch_quit_signal(SIGTERM);
    catch_quit_signal(SIGHUP);  // (the terminal it was started from closing)
#endif
    if (!headless) mkdd::late_input::start();
    begin_game();

    // Each port's controls, with each key's name looked up once (again when the menu changes them).
    mkdd::BoundControls bound[mkdd::kPlayers];
    uint32_t bound_for[mkdd::kPlayers] = {};  // the controller each is fitted to (fit_controls), by its id
    uint32_t bound_mapping[mkdd::kPlayers] = {};
    std::vector<mkdd::BoundInput> bound_reset, bound_mute;  // the console's reset button; the sound off and on
    std::vector<mkdd::BoundInput> bound_hot[mkdd::kHotkeyCount];
    bool mute_was_held = false;
    mkdd::HotkeyPresses hot_presses;
    mkdd::driving::Help helps[mkdd::kPlayers];  // with the driving (driving.hpp)
    float tilts[mkdd::kPlayers] = {};
    uint64_t tilt_ns = 0;  // when they were last read
    std::vector<std::string> keys_missed;  // (each said on screen once: a control that does nothing otherwise has no reason to be seen)
    const auto no_such_key = [&](const std::string& key) {
        if (!menu || std::find(keys_missed.begin(), keys_missed.end(), key) != keys_missed.end()) return;
        keys_missed.push_back(key);
        menu->notify(mkdd::filled("This keyboard has no key called {0}: what it was set for is left out (Controls).", key));
    };
    const auto look_up_controls = [&] {
        const auto look_up = [&](const char* name, const std::vector<mkdd::Binding>& list, std::vector<mkdd::BoundInput>& into) {
            into.clear();
            for (const mkdd::Binding& b : list) {
                int key = -1;
                if (b.kind == mkdd::Binding::kKey && display && display->sdl_window() && (key = display->key_code(b.key.c_str())) < 0) {
                    // (A key this keyboard layout or SDL version doesn't name: left out, not a reason to stop.)
                    rt::log("mkdd.ini: [controls] %s = key:%s, but there's no key called '%s' here: left out", name, b.key.c_str(), b.key.c_str());
                    no_such_key(b.key);
                    continue;
                }
                into.push_back({b.kind, b.pad, key});
            }
        };
        look_up("reset", settings.reset, bound_reset);
        look_up("mute", settings.mute, bound_mute);
        for (unsigned h = 0; h < mkdd::kHotkeyCount; ++h) look_up(mkdd::hotkey_name(h), settings.hotkeys[h], bound_hot[h]);
        for (unsigned p = 0; p < mkdd::kPlayers; ++p) {
            bound[p] = {};
            for (unsigned c = 0; c < mkdd::kControlCount; ++c)
                for (const mkdd::Binding& b : settings.players[p].controls[c]) {
                    int key = -1;
                    if (b.kind == mkdd::Binding::kKey && display && display->sdl_window() && (key = display->key_code(b.key.c_str())) < 0) {
                        rt::log("mkdd.ini: [player%u] %s = key:%s, but there's no key called '%s' here: left out", p + 1,
                                mkdd::control_name(static_cast<mkdd::Control>(c)), b.key.c_str(), b.key.c_str());
                        no_such_key(b.key);
                        continue;
                    }
                    if (b.kind != mkdd::Binding::kPad) bound[p].has_keys = true;
                    bound[p].controls[c].push_back({b.kind, b.pad, key});
                }
            mkdd::PadShape shape = mkdd::late_input::pad_shape(bound_for[p]);
            shape.wheel = shape.wheel && !settings.players[p].wheel;
            mkdd::fit_controls(bound[p], shape, settings.players[p].dpad_steers);
            bound[p].more_dead_zone = settings.players[p].more_dead_zone;
        }
    };
    look_up_controls();
    // MKDD_INPUT, MKDD_INPUT2 ... MKDD_INPUT4: a script for each port (input_map.hpp).
    std::vector<mkdd::ScriptStep> scripts[mkdd::kPlayers];
    bool scripted[mkdd::kPlayers] = {};
    for (unsigned p = 0; p < mkdd::kPlayers; ++p) {
        const std::string variable = p ? "MKDD_INPUT" + std::to_string(p + 1) : std::string("MKDD_INPUT");
        const char* text = std::getenv(variable.c_str());
        const std::string file_variable = variable + "_FILE";
        const auto file = rt::environment_path(file_variable.c_str());
        std::string error;
        std::string input;
        if (!file.empty()) {
            if (text && *text) rt::fatal(nullptr, "Set either %s or %s for this controller port", variable.c_str(), file_variable.c_str());
            bool missing = false;
            if (!qilin::settings_io::read_text(file, input, missing))
                rt::fatal(nullptr, "%s couldn't be read as an input script of at most 1 MiB: %s", file_variable.c_str(), qilin::utf8_path(file).c_str());
        } else if (text) {
            input = text;
        }
        if (!mkdd::parse_input_script(input, scripts[p], error))
            rt::fatal(nullptr, "%s: %s", file.empty() ? variable.c_str() : file_variable.c_str(), error.c_str());
        scripted[p] = !scripts[p].empty();
    }

    const auto dump_root = offscreen ? rt::environment_path("MKDD_DUMP") : std::filesystem::path{};
    std::filesystem::path dump;
    const auto shots = hidden_window() && !offscreen ? rt::environment_path("MKDD_SHOTS") : std::filesystem::path{};
    if (!shots.empty()) {
        std::error_code error;
        std::filesystem::create_directories(shots, error);
    }
    std::ofstream dump_index;
    if (!dump_root.empty()) {
        std::error_code error;
        dump = rt::open_frame_dump(dump_root, error);
        if (error) rt::fatal(nullptr, "cannot prepare capture folder %s: %s", qilin::utf8_path(dump_root).c_str(),
                             error.message().c_str());
        const auto index = dump / "frames.csv";
        dump_index.open(rt::storage_path(index), std::ios::app | std::ios::binary);
        if (!dump_index) rt::fatal(nullptr, "cannot open capture frame index %s", qilin::utf8_path(index).c_str());
        rt::log("writing frame dumps to %s", qilin::utf8_path(dump).c_str());
    }
    const uint64_t every = std::max<uint64_t>(1, rt::env_integer<uint64_t>("MKDD_DUMP_EVERY").value_or(60));
    const uint32_t dump_w = 1280, dump_h = 960;  // the offscreen target's size (above)
    const uint32_t dump_burst = [] {  // MKDD_DUMP_BURST=n: see the dump, at the end of the loop
        return static_cast<uint32_t>(std::clamp(rt::env_integer<int>("MKDD_DUMP_BURST").value_or(1), 1, 16));
    }();
    // Pictures between frames (interp.hpp): when the newest frame came, what VI shows, and the
    // clock for presents that nothing else paces. MKDD_PRESENT_HZ stands in for a display's
    // refresh where there is none (--offscreen), for tests.
    const double present_hz_override = [] {
        const auto hz = rt::env_finite_real("MKDD_PRESENT_HZ");
        return hz ? std::clamp(*hz, 1.0, 1000.0) : 0.0;
    }();
    const auto clock_ns = [] {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    };
    mkdd::interp::BetweenClock beat;   // the moment of the game each picture between shows
    mkdd::interp::SeenAt seen_at;
    const PaceLog pace_log;
    uint64_t looked_ns = 0, next_present_ns = 0;  // looked_ns: the last look for a new frame that found none
    qilin::host::TimerLead timer_lead;                 // (a clocked present's wait)
    uint64_t own_shown = 0;  // the last picture presented, if it was a held frame's own: that frame's serial and 1, else 0
    uint64_t own_shown_ns = 0;  // ... and when
    const auto tick_ns = [] { return 1e9 / mkdd::vi_field_hz(); };
    uint32_t vi_xfb = 0, vi_h = 0;
    bool was_between = false, was_unlimited = false;
    double shown_phase = 1.0;
    uint8_t trigger_clicks[mkdd::kPlayers] = {};
    mkdd::LetGo let_go;
    uint64_t sequence = 0, shown = 0;
    // The wait for a frame to draw ends at VI's next retrace too, which is then shown at once: a
    // retrace while the main thread waited showed its picture only when a frame came or the wait
    // ran out (4 ms, or the input's time before the next retrace), as Punch-Out!! Wii
    // QilinRecomp's did before the same change.
    static const uint64_t* vi_seen = nullptr;
    vi_seen = &sequence;
    // ... and when the frame drawn becomes certain (early_show.hpp).
    static uint64_t certain_seen = 0;
    const auto vi_ahead = +[] {
        return mkdd::xfb_sequence() != *vi_seen || mkdd::gx::g_certain_serial.load(std::memory_order_relaxed) != certain_seen;
    };
    uint64_t taken = 0;                                // frames taken from the recorder, numbered as it hands them over
    std::unordered_map<uint32_t, uint64_t> xfb_frame;  // the frame that last copied to each XFB (MKDD_LATENCY)
    std::unordered_map<uint32_t, float> xfb_aspects;  // each buffer keeps the shape of its recorded picture
    const auto aspect_for = [&](uint32_t at) {
        const auto it = xfb_aspects.find(at & 0x1FFFFFFFu);
        return it == xfb_aspects.end() ? 4.0f / 3.0f : it->second;
    };
    uint32_t newest_xfb = 0;                           // the frame buffer the newest frame copied to
    std::unique_ptr<mkdd::gx::Frame> waiting_frame;    // taken while waiting to present, drawn next pass
    bool newest_foretold = false;                      // the newest frame's copy is foretold, its real one not yet come
    bool vi_pending = false;                           // a retrace waiting for that real copy, until confirm_by
    uint32_t pending_xfb = 0, pending_w = 0, pending_h = 0;
    uint64_t confirm_by = 0;
    // The game's own rate: each frame shown once it is drawn and its copy certain, without the wait
    // for the retrace and the real copy (MKDD_EARLY_SHOW=0: at the retrace, as before it).
    static const bool early_show_on = [] { const char* e = std::getenv("MKDD_EARLY_SHOW"); return !e || *e != '0'; }();
    mkdd::EarlyShow early_show;
    mkdd::PictureSkip picture_skip;
    uint64_t left_out_serial = 0;                      // the frame left out whose real copy is still to come
    uint64_t newest_serial = 0;                        // the newest frame drawn (Frame::serial)
    uint64_t shown_early = 0, shown_at_retrace = 0;
    uint64_t frame_drawn_ns = 0;                       // when the newest frame was given to the GPU
    bool window_closed = false;                        // (seen by a look at the input between passes)
    mkdd::SoundPause sound_pause;
    const auto sync_sound_pause = [&] {
        sound_pause.sync([&](bool paused) { if (audio) audio->set_paused(paused); });
    };
    const auto pause_sound = [&](mkdd::SoundPause::Reason reason, bool paused) {
        sound_pause.set(reason, paused);
        sync_sound_pause();
    };
    // Quitting (the window closed, the menu's Quit) while the game writes to a memory card: the
    // write is made when the card's time is up, in game time, which stands still while the game is
    // parked or once the program has ended, so leaving at once dropped the save. The game runs on
    // (the menu closed, frames shown) until the card has been quiet a moment, a few seconds at most.
    std::optional<std::chrono::steady_clock::time_point> quit_by;
    // The window as it's left (its size, place and whether maximized), for the next start: looked at once
    // a second, written with the settings (the menu's, or as the game closes).
    const auto follow_window = [&] {
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
        return false;  // (the whole screen, always)
#else
        int x = settings.window_x, y = settings.window_y;
        uint32_t w = settings.window_width, h = settings.window_height;
        bool maximized = settings.window_maximized;
        if (!display || !display->window_geometry(x, y, w, h, maximized)) return false;
        if (!maximized) {
            x = std::clamp(x, -32767, 32767);
            y = std::clamp(y, -32767, 32767);
        }
        if (w) w = std::clamp(w, 320u, 9999u), h = std::clamp(h, 240u, 9999u);  // (0: maximized before a size was kept)
        if (x == settings.window_x && y == settings.window_y && w == settings.window_width && h == settings.window_height &&
            maximized == settings.window_maximized)
            return false;
        settings.window_x = x, settings.window_y = y, settings.window_maximized = maximized;
        settings.window_width = w, settings.window_height = h;
        return true;
#endif
    };
    const mkdd::Settings settings_at_start = settings;
    const auto leave = [&](const char* why) {
        const auto now = std::chrono::steady_clock::now();
        // An app swiped away while it is in the background (Android) is given some five seconds, as a session that ends.
        // Its game is parked there by then, and runs no more: what it had under way is made whole at once.
        const bool put_away = display && display->in_background(), still = put_away && mkdd::game_parked();
        const bool soon = g_host_quit_soon.load() || put_away;
        if (still) (void)mkdd::card_finish_now();
        if (!still && !quit_by && mkdd::card_saving(mkdd::kCardQuietNs)) {
            rt::log("%s while the game is saving: it finishes first", why);
            quit_by = now + (soon ? std::chrono::milliseconds(2500) : std::chrono::milliseconds(5000));
            if (menu) menu->close_now();
            return;
        }
        if (!still && quit_by && mkdd::card_saving(mkdd::kCardQuietNs)) {
            if (now < *quit_by) {
                if (menu) menu->close_now();  // (opened again meanwhile: the save would stand still)
                return;
            }
            // A change to the card still under way is made whole with the game parked.
            mkdd::request_background_pause(true);
            if (!mkdd::game_parked() && now < *quit_by + std::chrono::milliseconds(soon ? 500 : 2000)) return;
            const unsigned made = mkdd::game_parked() ? mkdd::card_finish_now() : 0;
            rt::log("the save didn't finish in time: leaving anyway (%u memory card change%s under way made first)", made, made == 1 ? "" : "s");
        } else if (quit_by) {
            rt::log("the save is done");
        } else {
            rt::log("%s", why);
        }
        // The menu's changes saved, as its own Close saves them: the window closed with the menu open lost them.
        if (menu) menu->close_now(), menu->finish_pending_capture();
        if (display) display->rumble_off(), mkdd::phone::rumble(false, 0);  // (a motor told to run outlives the program on some pads)
        follow_window();
        if (settings.window_x != settings_at_start.window_x || settings.window_y != settings_at_start.window_y ||
            settings.window_width != settings_at_start.window_width || settings.window_height != settings_at_start.window_height ||
            settings.window_maximized != settings_at_start.window_maximized)
            mkdd::save_settings_later(data, settings);
        g_start.said = true;
#if defined(QILIN_ANDROID)
        if (g_start_care) keep_start_care(g_start_care->left()), g_start_care.reset();
#endif
        start_done();  // (closed by the player before the first picture: nothing went wrong)
        // Closed for the player now: the pipelines' last save, up to a second and a half, went on under a window that
        // stood still.
        pause_sound(mkdd::SoundPause::shutdown, true);
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
        if (display && display->sdl_window()) SDL_HideWindow(static_cast<SDL_Window*>(display->sdl_window()));
#endif
        mkdd::before_exit();
        rt::flush_log();
        std::fflush(nullptr);
        qilin::host::quit_done();  // (a session that is ending: the system may go on)
        std::_Exit(0);  // the other threads are still at work: no static destructors
    };
    const uint64_t input_lead_ns = [] {
        return uint64_t(std::max(0, rt::env_integer<int>("MKDD_INPUT_LEAD_US").value_or(2000))) * 1000;
    }();
    std::vector<uint8_t> rgba;
    std::array<std::string, qilin::host::kPlayerPlaces> chosen_controllers;
    mkdd::Hud applied_hud = settings.hud;
    float applied_hud_across = -1.0f, applied_hud_down = -1.0f;
    unsigned audio_volume = std::numeric_limits<unsigned>::max();
    bool audio_muted = false;
    if (display) start_watchdog();
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
    mkdd::Background background;  // the app in the background: the game's sound paused, and the game parked
#endif
    // Nothing is held for the game, every controller still plugged in (it mustn't see them go).
    const auto let_go_controls = [&] {
        mkdd::g_reset_button.store(false, std::memory_order_relaxed);
        for (unsigned p = 0; p < mkdd::kPlayers; ++p) {
            mkdd::GcPad rest = mkdd::gc_pad(int(p));
            rest = mkdd::GcPad{rest.connected, 0, 0, 0, 0, 0, 0, 0};
            mkdd::set_gc_pad(int(p), rest);
            mkdd::GcWheel wheel = mkdd::gc_wheel_axes(int(p));  // a real wheel centred, its pedals up
            wheel.steer = 0, wheel.gas = wheel.brake = 0, wheel.paddle_l = wheel.paddle_r = false;
            mkdd::set_gc_wheel_axes(int(p), wheel);
        }
    };
    std::deque<std::unique_ptr<mkdd::gx::Frame>> away_frames;  // the frames of a save finished in the background, to be drawn first
    const auto take_away = [&] {
        auto f = std::move(away_frames.front());
        away_frames.pop_front();
        return f;
    };
    // MKDD_EXIT_AFTER=<seconds> (test runs): the program ends itself that long after the game starts, as a
    // closed window does, so what went through C's streams (a Vulkan layer's messages among it) is flushed;
    // a run stopped from outside lost it.
    std::optional<qilin::host::DeviceLost> lost_while_held;
    std::optional<std::chrono::steady_clock::time_point> await_textures;
    const auto textures_ready = [&] {
        return !await_textures || std::chrono::steady_clock::now() >= *await_textures;
    };
    // While the window is moved or resized (Display::set_live_resize: Windows holds poll meanwhile), the
    // frames the game sends are drawn in order and what VI shows is presented, as a pass would: the game,
    // its pictures and its sound stood still for as long as the window was held.
    if (display && renderer && display->sdl_window())
        display->set_live_resize([&] {
            if (lost_while_held || !renderer) return;  // (no renderer: the wait for the driver, in draw_again)
            try {
            g_main_passes.fetch_add(1, std::memory_order_relaxed);
            if (quit_by || display->in_background()) return;
            if (menu && menu->is_open()) {
                display->present_again();
                return;
            }
            bool came = false;
            for (int i = 0; i < 2; ++i) {
                std::unique_ptr<mkdd::gx::Frame> f = waiting_frame ? std::move(waiting_frame) : mkdd::gx::next_frame(0);
                if (!f) break;
                came = true;
                if (!f->confirming) ++taken;
                if (await_textures && f->serial >= mkdd::gx::textures_whole_from()) await_textures.reset();
                for (const auto& c : f->copies)
                    if (c.to_xfb) {
                        xfb_frame[c.dest & 0x1FFFFFFFu] = taken;
                        xfb_aspects[c.dest & 0x1FFFFFFFu] = f->aspect();
                        newest_xfb = c.dest, newest_foretold = f->foretold;
                        if (!f->confirming) newest_serial = f->serial;
                    }
                renderer->set_racing(mkdd::enhance::frame_in_race());
                early_show.forget();
                if (was_between) {
                    renderer->render_held(std::move(f));
                    if (const mkdd::gx::Frame* h = renderer->held()) beat.frame(h->ended_ns, tick_ns());
                    own_shown = 0;
                } else {
                    renderer->render(*f);
                    renderer->keep_for_motion(std::move(f));
                }
            }
            uint32_t xfb = 0, w = 0, h = 0;
            if (mkdd::take_xfb(&sequence, 0, xfb, w, h)) vi_xfb = xfb, vi_h = h, vi_pending = false;
            else if (!came) return;
            if (!textures_ready()) return;
            if (const qilin::host::Image* x = vi_xfb && !renderer->cpu_wrote_xfb(vi_xfb) ? renderer->xfb(vi_xfb) : nullptr) {
                renderer->set_shown(x);
                if (display->present_image(x->image, x->view, x->width, x->height, aspect_for(vi_xfb), vi_h ? vi_h : x->height / renderer_scale)) {
                    ++g_pictures_shown;
                    early_show.shown(clock_ns(), vi_xfb == newest_xfb ? newest_serial : 0);
                }
            }
            } catch (const qilin::host::DeviceLost& lost) {
                lost_while_held = lost;  // (nothing may be thrown through the window's own procedure: the next pass has it)
            }
        });
    // Put away, the app may be ended without another word (iPadOS, Android): the menu's changes and the log's last lines
    // are written before the system hears that it is ready for it, and iPadOS is asked for the time a save under way needs.
    if (display)
        display->set_background_step([&] {
#if defined(QILIN_IOS)
            qilin::host::ios::background_time(true);
#endif
            if (menu) menu->save_now();
            (void)qilin::host::file_writes().wait(std::chrono::seconds(1));
            rt::flush_log();
        });
    [[maybe_unused]] double slept = mkdd::slept_seconds();
    if (menu) mkdd::watch_screen_dark();
    [[maybe_unused]] bool focus_paused = false;  // pause_unfocused: the game parked while the window hasn't the focus
    const double exit_after = rt::env_finite_real("MKDD_EXIT_AFTER").value_or(0.0);
    const auto loop_start = std::chrono::steady_clock::now();
    uint64_t main_pass = 0;
    auto looked_over = std::chrono::steady_clock::time_point{};
    // The graphics device lost, and everything made again on a new one (device_loss.hpp), rather than the game ended.
    mkdd::DeviceLosses losses;
    bool card_away = false;  // no card at the first look: the sound rests
    const auto draw_again = [&](const char* call) {
        namespace host = qilin::host;
        host::throw_lost(false);  // (lost again meanwhile: the end, with the reason)
        const auto began = std::chrono::steady_clock::now();
        const auto rest = losses.another(began);
        rt::log("the graphics device was lost (%s): %s", call, rest ? "making everything again on a new one" : "for the fourth time in two minutes");
        if (!rest) host::check(VK_ERROR_DEVICE_LOST, call);
        const bool careful = losses.lately() > 1 && !host::Gpu::plain_wanted();
        if (careful) {
            rt::log("the second loss in two minutes: the next device goes without the driver's optional extensions, multisampling and the saved pipelines");
            host::Gpu::set_plain(true);
        }
        main_doing("waiting for the graphics driver, and making everything again after it stopped");
        rt::flight::begin(stage::renew);
        lost_while_held.reset();
        display->rumble_off(), mkdd::phone::rumble(false, 0);
        if (menu) menu->device_lost();
        // (The game may end on another thread meanwhile: what it saves then mustn't be the renderer going away.)
        if (const auto old = std::move(renderer)) renewed();
        mkdd::gx::send_textures_again();
        std::this_thread::sleep_for(*rest);
        // The driver may be away for longer (being updated): the window waits for it, and can be closed. The game stands
        // still meanwhile, as nobody takes its frames.
        const auto waited = display->wait_for_card([&](unsigned none_yet) {
            g_main_passes.store(++main_pass, std::memory_order_relaxed);
            if (none_yet == 1 && !std::exchange(card_away, true)) {
                rt::log("no graphics card can be drawn with just now: the game waits until one can");
                pause_sound(mkdd::SoundPause::graphics, true);
            }
            return g_host_quit.load(std::memory_order_relaxed) == 0;
        });
        if (waited == host::Display::CardWait::Closed) {
            rt::log("closed, or asked to end, while waiting for the graphics driver");
            for (;; SDL_Delay(5)) {  // (the game goes on undrawn, so that a save under way finishes: leave waits for that)
                waiting_frame.reset(), away_frames.clear();
                while (auto f = mkdd::gx::next_frame(0)) mkdd::gx::frame_dropped(*f), mkdd::gx::recycle_frame(std::move(f));
                g_main_passes.store(++main_pass, std::memory_order_relaxed);
                leave("the game ends here (saves are kept)");
            }
        }
        if (waited == host::Display::CardWait::None) rt::log("no graphics card in 90 seconds");
        display->renew_device();
        if (std::exchange(card_away, false)) pause_sound(mkdd::SoundPause::graphics, false);
        make_renderer(renderer_scale);
        renderer->after_device_loss();
        renderer->set_lod_bias(float(settings.lod_bias) / 4.0f);
        display->set_pipeline_cache(renderer->pipeline_cache());
        renewed();
        if (menu) {
            menu->device_renewed();
            if (careful) menu->notify("The graphics driver stopped again: the game goes on in a simpler way of drawing, without anti-aliasing (MSAA), until you start it again.");
            else menu->notify("The graphics driver stopped and was started again: the game goes on.");
        }
        beat.forget(), seen_at.forget(), next_present_ns = 0, own_shown = 0;
        await_textures = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        early_show = {};
        newest_xfb = 0;
        newest_serial = frame_drawn_ns = 0;
        newest_foretold = vi_pending = false;
        rt::log("drawing again with %s after %.1f s", display->device_name().c_str(),
                std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
        host::throw_lost(true);
    };
    if (renderer) qilin::host::throw_lost(true);
    // MKDD_TEST_DEVICE_LOST=<seconds>: the device made out to be lost that long after the start (tests).
    // MKDD_TEST_SLOW_DRAW=<ms>: each picture of the game's takes so much longer, as on a GPU that can't keep up (tests).
    const double slow_draw = std::clamp(rt::env_finite_real("MKDD_TEST_SLOW_DRAW").value_or(0.0), 0.0, 1000.0);
    double lose_after = rt::env_finite_real("MKDD_TEST_DEVICE_LOST").value_or(0.0);
    for (;;) try {
        g_main_passes.store(++main_pass, std::memory_order_relaxed);
        if (lost_while_held) throw qilin::host::DeviceLost(*lost_while_held);
        // A frame takes six to ten passes (the waits for it, for its real copy, for the input before the
        // retrace, for the retrace), each woken into cold caches. What only the player or the system
        // changes (settings, the sound device, the screen, sleep) is looked over every 8 ms, not in each.
        const auto pass_began = std::chrono::steady_clock::now();
        const bool look_over = pass_began - looked_over >= std::chrono::milliseconds(8) || (menu && menu->is_active());
        if (look_over) looked_over = pass_began;
        if (exit_after > 0 && pass_began - loop_start >= std::chrono::duration<double>(exit_after)) {
            if (!quit_by) leave("MKDD_EXIT_AFTER: the time is up, closing");
        }
        if (lose_after > 0 && renderer && pass_began - loop_start >= std::chrono::duration<double>(lose_after)) {
            lose_after = 0;
            qilin::host::lose_submit_for_test();
        }
        main_doing("the window's events, input and settings");
        rt::flight::begin(stage::input);
        if (look_over) {  // What the game itself set in SRAM (os.hpp) goes into the settings file, as the console keeps it.
            const auto take_change = [](std::atomic<int>& setting) {
                if (setting.load(std::memory_order_relaxed) < 0) return -1;
                return setting.exchange(-1, std::memory_order_relaxed);
            };
            const int stereo = take_change(mkdd::g_game_set_stereo);
            const int progressive = take_change(mkdd::g_game_set_progressive);
            const int pal60 = take_change(mkdd::g_game_set_eurgb60);
            const bool sound_changed = stereo >= 0 && settings.sound != unsigned(stereo);
            const bool progressive_changed = progressive >= 0 && settings.progressive != (progressive != 0);
            const bool pal60_changed = pal60 >= 0 && settings.eu_rgb60 != (pal60 != 0);
            if (sound_changed) settings.sound = unsigned(stereo);
            if (progressive_changed) settings.progressive = progressive != 0;
            if (pal60_changed) settings.eu_rgb60 = pal60 != 0;
            if (sound_changed || progressive_changed || pal60_changed) {
                rt::log("the game changed the console's settings: sound %s, progressive scan %s, PAL 60 Hz %s (saved)",
                        settings.sound ? "stereo" : "mono", settings.progressive ? "on" : "off", settings.eu_rgb60 ? "on" : "off");
                mkdd::save_settings_later(data, settings);  // (on the file thread: this one presents)
            }
        }
        if (look_over)
            for (unsigned p = 0; p < mkdd::kPlayers; ++p) mkdd::set_gc_wheel(int(p), settings.players[p].wheel);  // (the menu's choice, live)
        if (look_over) mkdd::g_disc_speed.store(float(settings.disc_speed), std::memory_order_relaxed);
        if (display && look_over) {
            for (unsigned p = 0; p < mkdd::kPlayers; ++p) {
                const std::string& selected = settings.players[p].controller;
                if (chosen_controllers[p] != selected) chosen_controllers[p] = selected;
            }
            display->set_player_controllers(chosen_controllers);
            display->set_input_thresholds(settings.stick_threshold, settings.trigger_threshold);
            display->set_rumble_strength(settings.rumble_strength);
        }
        if (audio && look_over) {
            audio->set_shape({settings.mono, settings.night, settings.balance});
            const bool muted = settings.muted || (settings.mute_unfocused && display && display->sdl_window() && !display->focused());
            if (audio_volume != settings.volume || audio_muted != muted) {
                audio_volume = settings.volume;
                audio_muted = muted;
                audio->set_volume(audio_volume, audio_muted);
            }
            mkdd::sound_mix::set_volumes(settings.music_volume, settings.effects_volume, settings.voices_volume);
        }
        if (audio && look_over) {  // a sound device unplugged: on to the default one
            if (const std::string note = audio->keep_playing(); !note.empty()) rt::log("%s", note.c_str());
            // The menu's device, output and latency, once they have stood for half a second (a slider on its way).
            const qilin::host::AudioOut::Options wanted{settings.sound_device, settings.sound_output, settings.sound_latency_ms};
            if (wanted != sound_wanted) sound_wanted = wanted, sound_wanted_since = pass_began;
            if (pass_began - sound_wanted_since >= std::chrono::milliseconds(500)) (void)audio->change(wanted);
            if (menu && menu->is_active())
                menu->set_sound_from(audio->silent() ? mkdd::Menu::SoundFrom::none : audio->on_default() ? mkdd::Menu::SoundFrom::standing_in : mkdd::Menu::SoundFrom::chosen);
        }
        mkdd::phone::frame_work();
        mkdd::late_input::hold();
        if (display && (window_closed || !display->poll())) {
            window_closed = false;
            if (!quit_by) leave("window closed");
        }
        if (const int asked = g_host_quit.load(std::memory_order_relaxed)) {
            if (!quit_by) leave("asked to end (Ctrl+C, the console closed, the session ending)");
            else if (asked > 1) quit_by = std::min(*quit_by, std::chrono::steady_clock::now());  // (asked again: no more waiting)
        }
        if (quit_by) leave("");  // (gone once the save is)
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
        // (Android asks at each way into the background too, where the apps that keep the most are ended first.)
        if (display && display->take_low_memory()) {
            if (renderer) renderer->give_back_memory();
#if defined(QILIN_ANDROID)
            (void)mallopt(M_PURGE, 0);  // (what the game's own allocations left free)
#endif
        }
        // The app in the background (the display saw it at its poll): its sound
        // pauses, nothing is drawn (the system allows no GPU work there), and the
        // game parks at its next retrace with its time stopped (os.hpp), once a
        // save under way is done (background.hpp). In front again, it goes on
        // where it was (the display makes its images again at the next present).
        // The settings menu, if open, keeps its own pause.
        if (display) {
            const mkdd::Background::Act act =
                background.look({display->in_background(), mkdd::card_saving(mkdd::kCardQuietNs), mkdd::game_parked(), SDL_GetTicks()});
            if (act.enter) {  // (the menu's changes are saved already: set_background_step)
                if (renderer) renderer->save_soon();
                pause_sound(mkdd::SoundPause::background, true);
                display->rumble_off(), mkdd::phone::rumble(false, 0);
            }
            if (act.go_on) {
                rt::log("the app is in the background while the game is saving: it finishes first");
                let_go_controls();  // (what was held as the app was left would be held till the save's end)
            }
            if (act.park) mkdd::request_background_pause(true);
            if (act.finish) {
                if (const unsigned made = mkdd::card_finish_now())
                    rt::log("in the background: %u memory card change%s under way made", made, made == 1 ? "" : "s");
                if (renderer) renderer->save_now();  // (the pipelines made since the cache was last written)
                rt::flush_log();
            }
#if defined(QILIN_IOS)
            // (Also with the app gone and back within one poll, which nothing here saw.)
            if (act.over || !display->in_background()) qilin::host::ios::background_time(false);
#endif
            if (act.back) {
                mkdd::request_background_pause(false);
                sound_pause.set(mkdd::SoundPause::background, false);
            }
            if (display->in_background()) {
                // The save's frames are taken, as the game waits once two are queued, and drawn on the
                // way back: textures and copies later frames use come with them.
                if (!away_frames.empty() || background.going_on())
                    while (auto f = mkdd::gx::next_frame(0)) away_frames.push_back(std::move(f));
                SDL_Delay(background.going_on() ? 5 : 50);  // the system suspends the app meanwhile: this only runs on the way in and out
                continue;
            }
        }
#endif
        // [controls] pause_on_disconnect: a controller being played with goes (its battery, a cable): the
        // settings menu opens over the paused game. [display] pause_asleep: the same once the computer
        // has slept. (From Punch-Out!! Wii and Grabbed by the Ghoulies QilinRecomp.)
        if (display && menu && look_over) {
            if (display->take_player_disconnect() && settings.pause_on_disconnect && !lan_on && !menu->is_active()) {
                rt::log("a controller that was playing was disconnected: the settings menu opens (pause_on_disconnect)");
                menu->request_toggle();
                menu->notify("A controller was disconnected: the game is paused. Connect it again, then close this menu (Esc).");
            }
            static auto next_batteries = std::chrono::steady_clock::time_point{};
            if (const auto t = std::chrono::steady_clock::now(); t >= next_batteries) {
                next_batteries = t + std::chrono::seconds(10);
                static mkdd::PadBattery batteries[mkdd::kPlayers];
                for (unsigned p = 0; p < mkdd::kPlayers; ++p) {
                    const uint32_t id = display->pad_state(int(p)).id;
                    int percent = -1;
                    SDL_Gamepad* const pad = id ? SDL_GetGamepadFromID(id) : nullptr;
                    const bool draining = pad && SDL_GetGamepadPowerInfo(pad, &percent) == SDL_POWERSTATE_ON_BATTERY;
                    if (batteries[p].look(id, percent, draining)) menu->notify_battery(p, percent);
                }
            }
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
            // (A phone or tablet: the app's way into the background does this, above.) The screen gone
            // dark counts too: on many laptops it comes long before the sleep, and nobody plays then.
            const double now = mkdd::slept_seconds();
            const bool woke = now > slept + 2.0, dark = mkdd::take_screen_dark();
            if (woke) rt::log("the computer slept for %.0f s", now - slept), slept = now;
            if (dark) rt::log("the screen was turned off");
            if ((woke || dark) && settings.pause_asleep && !lan_on && !menu->is_active()) {
                menu->request_toggle();
                menu->notify(woke ? "Paused: the computer slept." : "Paused: the screen was turned off.");
            }
#endif
        }
#if defined(_WIN32)
        if (look_over) {  // (a laptop unplugged, or plugged in)
            static auto next_power = pass_began + std::chrono::seconds(2);
            if (pass_began >= next_power) {
                next_power = pass_began + std::chrono::seconds(2);
                if (look_at_clock_tick()) rt::log("the power has changed: Windows' clock tick of a millisecond asked for or given back");
            }
        }
#endif
        if (look_over) {
            static auto next_look = std::chrono::steady_clock::time_point{};
            if (display && pass_began >= next_look) {
                next_look = pass_began + std::chrono::seconds(1);
                follow_window();
            }
        }
        // Full screen as last left (F11, Alt+Enter), kept for the next start.
        if (display && display->take_fullscreen_changed() && display->fullscreen() != settings.fullscreen) {
            settings.fullscreen = display->fullscreen();
            mkdd::save_settings_later(data, settings);  // (on the file thread: this one presents)
        }
        if (menu) {
            if (mkdd::android_touch::take_menu_request()) menu->request_toggle();
            menu->tick();
            mkdd::android_touch::update_ui(menu->is_active(), menu->is_active() || let_go.waiting());
            if (menu->quit_requested() && !quit_by) leave("quit from the settings menu");
            if (menu->take_controls_changed()) look_up_controls();
            if (menu->take_reload_textures()) apply_texture_packs(true);  // (read now; drawn from once the menu closes)
            // (The device asked for silence a hundred times a second for as long as the menu stood open, and kept
            // the sound chip awake. The first touch starts it again, before the menu can be closed.)
            sound_pause.set(mkdd::SoundPause::menu, menu->left_alone());
        }
#if !defined(QILIN_IOS)  // (iPadOS: out of the front is the background, above)
        // [display] pause_unfocused: another window (Android: another app) has the focus, the game parks (its time stopped, its
        // sound paused) as for the menu, the last picture kept on screen; back when it has the focus again.
        if (display && display->sdl_window()) {
            // (Not before the first picture: it would stand on a black screen, with nothing to say why.)
            const bool away = settings.pause_unfocused && !lan_on && !quit_by && !display->focused() && (focus_paused || g_pictures_shown);
            if (away != focus_paused) {
                focus_paused = away;
                mkdd::request_focus_pause(away);
                sound_pause.set(mkdd::SoundPause::focus, away);
#if defined(QILIN_ANDROID)
                if (menu) menu->pause_note(away ? "Paused: another app is in front. Touch the picture to go on." : "");
#else
                if (menu) menu->pause_note(away ? "Paused: another window is in front." : "");
#endif
                rt::log(away ? "the window lost the focus: the game is paused (pause_unfocused)" : "the window has the focus: the game goes on");
            }
        }
#endif
        sync_sound_pause();
        if (menu && menu->is_open()) {  // the game is parked: the last picture, with the menu over it
            let_go.ask();
            let_go_controls();
            display->rumble_off(true), mkdd::phone::rumble(false, 0);
            if (menu->resting()) {  // nothing to show anew: until the next input, or its next look
                display->rest(100);
                continue;
            }
            display->present_again();
            if (!settings.vsync) SDL_Delay(8);  // without vsync the menu needn't spin
            continue;
        }
#if !defined(QILIN_IOS)
        if (display && focus_paused && mkdd::game_parked()) {  // (until then its frames are taken, below)
            let_go.ask();
            let_go_controls();
            display->rumble_off(), mkdd::phone::rumble(false, 0);
            display->present_again();
            display->rest(500);  // (a still picture: twice a second, and at once when something comes)
            continue;
        }
#endif
        // A save the card couldn't be given, or two copies of one (card.cpp): on screen, as the game can't say it.
        if (menu && look_over) {
            for (const mkdd::laps::Event& lap : mkdd::laps::take()) menu->lap(lap);
            if (const std::string note = mkdd::take_card_problem(); !note.empty()) menu->notify(note);
            if (lan_on)
                if (const std::string why = mkdd::take_lan_problem(); !why.empty()) menu->notify(mkdd::filled("LAN play: {0}. It is looked for again every few seconds.", mkdd::reason(why)));
            if (mkdd::LanConsole other; lan_on && mkdd::take_lan_mismatch(other))
                menu->notify(mkdd::filled(mkdd::lan_mismatch_text(other.match), other.address), 40000);
        }
        if (renderer && look_over) {
            if (menu)
                if (const std::string note = renderer->take_notice(); !note.empty()) menu->notify(mkdd::tr(note.c_str()));
            renderer->set_texture_filtering(settings.anisotropy, float(settings.lod_bias) / 4.0f);
            renderer->set_true_color(settings.true_color);
        }
        if (look_over) {
            apply_texture_packs();
            mkdd::enhance::set_draw_distance(settings.draw_distance);
            mkdd::hud::set_size(float(settings.hud_size) / 100.0f);
            mkdd::hud::set_hidden(settings.hud_hidden);
            mkdd::enhance::set_camera_view(settings.camera_view);
            mkdd::enhance::set_whole_karts(settings.whole_karts);
            mkdd::driving::set_skip_opening(settings.skip_opening);
        }
        if (display && look_over && mkdd::enhance::aspect_supported()) {  // the picture's shape and the HUD's place, as they are now
            int ww = 0, wh = 0;
            if (!settings.aspect_w || !settings.aspect_h)
                if (auto* w = static_cast<SDL_Window*>(display->sdl_window())) SDL_GetWindowSizeInPixels(w, &ww, &wh);
            const float next_aspect = mkdd::aspect_ratio(settings, wh > 0 ? float(ww) / float(wh) : 4.0f / 3.0f);
            if (aspect != next_aspect || applied_hud != settings.hud) {
                aspect = next_aspect;
                applied_hud = settings.hud;
                mkdd::enhance::set_aspect(aspect, applied_hud);
            }
        }
        if (look_over) {
            float across = 0, down = 0;
            mkdd::hud_insets(settings, across, down);
            if (across != applied_hud_across || down != applied_hud_down) {
                applied_hud_across = across;
                applied_hud_down = down;
                mkdd::hud::set_insets(across, down);
            }
        }
        const auto sample_input = [&] {  // (without a display, --headless: the scripts alone)
            // The four controller ports (input.hpp), each from its player's bindings: the controller
            // at its place (display.hpp: by name, or in the order the controllers joined), and the
            // keyboard and mouse where the player has keys. The first port is always connected, as a
            // console with a controller in it; the others while their controller is, or with keys or
            // a script.
            mkdd::KeySource keys;
            if (display && display->sdl_window()) {
                // (The keyboard looked at once a pass: each key asked of the display asks SDL
                // for the window's focus again.)
                int count = 0;
                const bool* down = display->keys_down(count);
                keys.down = down, keys.count = down ? count : 0;
                keys.mouse = (display->buttons() & qilin::host::kPadClick) != 0;
            }
            const double now = mkdd::frame_count() / 60.0;  // game time: see the top
            mkdd::GcPad pads[mkdd::kPlayers];
            mkdd::GcWheel wheels[mkdd::kPlayers];
            qilin::host::PadState states[mkdd::kPlayers];
            bool any = false;
            bool refit = false;
            for (unsigned p = 0; p < mkdd::kPlayers; ++p) {
                qilin::host::PadState pad = display ? display->pad_state(int(p)) : qilin::host::PadState{};
                if (menu && pad.connected) pad.buttons = menu->game_pad_buttons(pad.id, pad.buttons);  // (Back and Start: the menu's shortcut)
                states[p] = pad;
                const uint32_t controller = pad.connected ? pad.id : 0;
                if (controller != bound_for[p] || pad.mapping_revision != bound_mapping[p]) {
                    bound_for[p] = controller;
                    bound_mapping[p] = pad.mapping_revision;
                    trigger_clicks[p] = 0;
                    refit = true;
                }
            }
            if (refit) look_up_controls();
            for (unsigned p = 0; p < mkdd::kPlayers; ++p) {
                const auto& pad = states[p];
                pads[p] = mkdd::map_gc_pad(bound[p], pad, keys, {settings.stick_deadzone, settings.stick_range, settings.stick_curve}, settings.trigger_threshold, trigger_clicks[p]);
                pads[p].connected = p == 0 || pad.connected || bound[p].has_keys || scripted[p];
                mkdd::driving::Help help;
                help.accelerates = settings.players[p].accelerates, help.key_ramp_ms = settings.key_ramp_ms;
                help.by_keys = help.key_ramp_ms && mkdd::driving::steered_by_keys(bound[p], pad, keys);
                if (display) display->want_tilt(int(p), settings.players[p].tilt_steers);
                help.tilt = tilts[p] = settings.players[p].tilt_steers && pad.has_pull
                                           ? mkdd::driving::settled(tilts[p], mkdd::driving::tilt_of(pad.pull[0], pad.pull[1], pad.pull[2], settings.tilt_full), SDL_GetTicksNS() - tilt_ns)
                                           : 0.0f;
                helps[p] = help;
                // A PC wheel on a wheel port is the game's wheel itself: its steering the whole way,
                // its pedals by their travel (input.hpp's GcWheel).
                auto& wheel = wheels[p];
                if (pad.connected && pad.wheel && settings.players[p].wheel) {
                    wheel.real = true;
                    wheel.steer = static_cast<int8_t>(std::clamp(std::lround(pad.lx * 127.0f), -128L, 127L));
                    wheel.gas = static_cast<uint8_t>(std::clamp(std::lround(pad.rt * 255.0f), 0L, 255L));
                    wheel.brake = static_cast<uint8_t>(std::clamp(std::lround(pad.lt * 255.0f), 0L, 255L));
                    wheel.paddle_l = (pad.buttons & qilin::host::kPadLB) != 0;
                    wheel.paddle_r = (pad.buttons & qilin::host::kPadRB) != 0;
                }
                any = any || pads[p].buttons || pads[p].stick_x || pads[p].stick_y || pads[p].c_x || pads[p].c_y ||
                      pads[p].l > 25 || pads[p].r > 25 || mkdd::wheel_held(wheel);
            }
            tilt_ns = SDL_GetTicksNS();
            any = any || mkdd::android_touch::manual_held();
            // The reset button, held while its input is; the game's own reset (ResetAgent) does the rest.
            // Reset is bound by pressing on any controller (the menu reads them all), so it is held from
            // any too: one on no player's port included.
            qilin::host::PadState reset_sources[mkdd::kPlayers + 1];
            std::copy(std::begin(states), std::end(states), reset_sources);
            if (display) {
                const uint32_t buttons = menu ? display->gamepad_buttons([&](uint32_t id, uint32_t held) {
                    return menu->game_pad_buttons(id, held);
                }) : display->buttons() & ~uint32_t(qilin::host::kPadClick);
                reset_sources[mkdd::kPlayers] = {true, buttons, 0, 0, 0, 0, 0, 0};
            }
            bool reset = mkdd::reset_held(bound_reset, reset_sources, mkdd::kPlayers + 1, keys);
            for (unsigned p = 0; p < mkdd::kPlayers; ++p) reset = reset || mkdd::script_reset(scripts[p], now);
            const bool mute_held = mkdd::reset_held(bound_mute, reset_sources, mkdd::kPlayers + 1, keys);
            bool hot_held[mkdd::kHotkeyCount];
            for (unsigned h = 0; h < mkdd::kHotkeyCount; ++h)
                any = (hot_held[h] = mkdd::reset_held(bound_hot[h], reset_sources, mkdd::kPlayers + 1, keys)) || any;
            any = any || reset || mute_held;
            // After the menu: nothing reaches the game until everything is let go (the press that closed it).
            const bool focused = !display || display->focused();
            if (!focused) let_go.ask();
            const bool block_controls = let_go.look(any || !focused, SDL_GetTicks());
            if (block_controls) reset = false;
            if (mute_held && !std::exchange(mute_was_held, mute_held) && !block_controls) {
                settings.muted = !settings.muted;
                if (menu) menu->notify(settings.muted ? "Sound off" : "Sound on");
                mkdd::save_settings_later(data, settings);
            }
            mute_was_held = mute_held;
            if (const uint32_t pressed = hot_presses.look(hot_held, block_controls); pressed && menu)
                for (unsigned h = 0; h < mkdd::kHotkeyCount; ++h)
                    if (pressed >> h & 1) menu->hotkey(h);
            if (mkdd::g_reset_button.load(std::memory_order_relaxed) != reset) {
                if (reset) mkdd::g_reset_presses.fetch_add(1, std::memory_order_relaxed);
                mkdd::g_reset_button.store(reset, std::memory_order_relaxed);
                rt::log("the reset button %s", reset ? "pressed" : "let go");
            }
            mkdd::late_input::Port late[mkdd::kPlayers];  // what PADRead may look at again itself
            for (unsigned p = 0; p < mkdd::kPlayers; ++p) {
                if (!block_controls && !scripted[p] && !settings.players[p].wheel) late[p] = {&bound[p], states[p], trigger_clicks[p]};
                if (block_controls) {
                    pads[p] = mkdd::GcPad{pads[p].connected, 0, 0, 0, 0, 0, 0, 0};
                    wheels[p] = mkdd::GcWheel{wheels[p].real};
                }
                mkdd::set_gc_wheel_axes(int(p), wheels[p]);
                const mkdd::GcPad live = pads[p];
                mkdd::apply_input_script(scripts[p], now, pads[p]);
                if (p == 0) mkdd::latency::sample(pads[p], now);  // MKDD_LATENCY: the probe's press
                mkdd::set_gc_pad(int(p), pads[p], block_controls ? nullptr : &live);
                mkdd::driving::set_help(int(p), block_controls ? mkdd::driving::Help{} : helps[p]);
                if (display) {
                    // A wheel's motor turns the wheel itself where it can; otherwise it rumbles.
                    const bool asked = mkdd::gc_rumble_wanted(int(p));  // (asked once a look: it forgets a short knock then)
                    const bool felt = !block_controls && settings.players[p].rumble;
                    const bool as_wheel = settings.players[p].wheel && states[p].wheel;
                    const float force = as_wheel && felt ? float(mkdd::gc_wheel_force(int(p))) / 127.0f : 0.0f;
                    const bool turned = states[p].wheel && display->wheel_force(int(p), force) && as_wheel;  // (0: let go)
                    display->rumble_pad(int(p), !turned && felt && asked, settings.players[p].rumble_strength);
                    if (p == 0) mkdd::phone::rumble(settings.phone_rumble && felt && !states[0].connected && mkdd::android_touch::configured() && asked, settings.rumble_strength);
                }
            }
            mkdd::late_input::publish(late, keys, {settings.stick_deadzone, settings.stick_range, settings.stick_curve}, settings.stick_threshold, settings.trigger_threshold);
        };
        sample_input();
        // The input again just before the next retrace, after which the game's pass reads the
        // pads (PADRead): what it reads is then at most about this old, rather than as old as
        // the main loop's last pass (MKDD_INPUT_LEAD_US, 0: not). Waits below end there.
        const uint64_t input_due = input_lead_ns && renderer ? [&]() -> uint64_t {
            const uint64_t r = mkdd::next_retrace_ns();
            return r > input_lead_ns ? r - input_lead_ns : 0;
        }() : 0;
        const auto sample_late = [&] {
            mkdd::late_input::hold();
            if (display && !display->poll()) window_closed = true;
            sample_input();
        };
        if (!renderer) {  // headless: nothing shows the frames, so they're only waited for, not converted
            if (audio) report_timing(nullptr, nullptr, audio.get());  // (MKDD_AUDIO: the sound queue's numbers)
            uint32_t xfb, w, h;
            mkdd::take_xfb(&sequence, 10, xfb, w, h);
            continue;
        }
        // MKDD_SPECIALIZE_FROM=<seconds of game time>: the ubershader until
        // then (for comparing the two on the same scene).
        static const double specialize_from = [] {
            return rt::env_finite_real("MKDD_SPECIALIZE_FROM").value_or(-1.0);
        }();
        if (specialize_from >= 0) renderer->set_specialization(mkdd::frame_count() / 60.0 >= specialize_from);
        // The frame rate (enhance.hpp): the game's own, or pictures between its frames at the
        // display's rate (or as fast as they draw, without vsync). The display's refresh as last
        // looked at (below), or the stand-in.
        const double display_hz = present_hz_override > 0 ? present_hz_override : mkdd::g_display_hz.load(std::memory_order_relaxed);
        // (A number of the player's own; with vsync no more than the display's refresh, which it waits for.)
        // (Less what the GPU can't do: one in so many of them, gpu_load.hpp.)
        const double present_hz = (settings.frame_rate != mkdd::FrameRate::custom ? display_hz
                                   : display_hz > 0 && settings.vsync && display->sdl_window() ? std::min(double(settings.frame_rate_hz), display_hz)
                                                                                                 : double(settings.frame_rate_hz)) / g_gpu_load.share();
        g_window_hidden = display && display->hidden();
        if (mkdd::enhance::frame_rate_supported()) mkdd::enhance::set_frame_rate(frame_rate_now(settings), present_hz);
        // (At the display's rate on a display no faster than the game there is nothing to put
        // between: the frames as they come, with no tick of latency added.)
        const double field_hz = mkdd::vi_field_hz();
        const bool between = mkdd::interp::between_frames(field_hz);
        renderer->set_field_rate(field_hz);
        if (look_over && display->sdl_window())
            if (static qilin::host::ModeRate mode_rate; display->set_field_rate(mode_rate.look(field_hz, between, SDL_GetTicks())) && !display->mode_note().empty())
                rt::log("%s", display->mode_note().c_str());
#if defined(QILIN_ANDROID)
        mkdd::android_touch::set_wishes(frame_rate_now(settings) != mkdd::FrameRate::original, mkdd::quick_screen(settings, g_low_end_auto), mkdd::phone::hot(), lan_on,
                                        mkdd::vi_field_hz() < 55, settings.frame_rate == mkdd::FrameRate::custom ? settings.frame_rate_hz : 0u);
#endif
        bool frames_made = false;  // (FSR 3's frame generation runs)
        {
            // AMD FSR 3 (renderer.hpp): at the game's own frame rate and a render resolution high
            // enough for its mode (settings.hpp's fsr3_in_effect), in MSAA's place; frame generation
            // with a display of twice the game's rate or more.
            const mkdd::Fsr3 fsr3 = between ? mkdd::Fsr3::off : mkdd::fsr3_in_effect(settings, renderer->scale(), renderer->fsr3_refused());
            frames_made = fsr3 != mkdd::Fsr3::off && settings.fsr3_frame_generation && present_hz > 90.0 && !renderer->fsr3_frames_refused();
            renderer->set_fsr3(mkdd::fsr3_ratio(fsr3), settings.fsr3_frame_generation && present_hz > 90.0, float(settings.sharpness) / 100.0f);
            renderer->set_msaa(fsr3 != mkdd::Fsr3::off || display->gpu().plain ? 1 : settings.msaa);  // (applied between two frames, when changed)
        }
        if (between != was_between) {
            renderer->discard_held();
            beat.forget(), seen_at.forget(), next_present_ns = 0, own_shown = 0;
            vi_pending = false;
            early_show.forget();
            rt::log(between ? "frame rate: pictures between the game's frames (%s)" : "frame rate: the game's own%s",
                    !between ? "" : mkdd::interp::unlimited() ? "unlimited, no vsync" : mkdd::interp::custom() ? "a number of the player's own" : "the display's refresh rate");
            was_between = between;
        }
        if (mkdd::interp::unlimited() && display->picture().vsync) {  // unlimited presents without waiting for the retrace
            qilin::host::Picture p = display->picture();
            p.vsync = false;
            display->set_picture(p);
            was_unlimited = true;
        } else if (!mkdd::interp::unlimited() && was_unlimited) {  // and back to the settings' own
            display->set_picture(mkdd::picture_of(settings));
            was_unlimited = false;
        }
        bool frame_came = false;
        // Pictures left out while the GPU is behind (picture_skip.hpp): not where others are made from them.
        const bool leaving = may_leave_out(settings) && !between && renderer->leaves_out() && mkdd::gx::early_frame_end();
        mkdd::gx::set_frames_ahead(leaving ? mkdd::PictureSkip::kFramesAhead : 2);
        mkdd::gx::set_copy_kept(!between);  // (the game's own rate: the picture shown is always the real copy's)
        // Draw what the guest recorded, then show what VI shows.
        for (int i = 0; i < 2; ++i)  // what's queued (two at most), then on to showing
            if (auto f = waiting_frame ? std::move(waiting_frame) : !away_frames.empty() ? take_away() : mkdd::gx::next_frame_us(between ? 0 : i == 0 ? [&]() -> uint64_t {
                    // Until a frame, a certain copy or a retrace comes (each wakes it), 16 ms at most, ending at the
                    // input's time before the retrace if that comes first (it woke every 4 ms, for nothing);
                    // at a retrace waiting for a foretold copy's real one, until that wait ends.
                    const uint64_t now = clock_ns();
                    if (vi_pending) return confirm_by > now ? (confirm_by - now) / 1000 : 0;
                    return input_due > now && input_due - now < 16'000'000 ? (input_due - now) / 1000 : 16'000;
                }() : 0, vi_ahead)) {
                if (!f->confirming) ++taken;  // (MKDD_LATENCY numbers the passes' frames)
                if (f->confirming && left_out_serial && f->serial == left_out_serial + 1) {  // (the real copy of one left out: its clearing)
                    renderer->render(*f);
                    mkdd::gx::recycle_frame(std::move(f));
                    left_out_serial = 0, --i;
                    continue;
                }
                if (!f->confirming && !await_textures && picture_skip.leave_out(leaving, mkdd::gx::pictures_waiting()) && renderer->leave_out(*f)) {
                    picture_skip.left_out();
                    left_out_serial = f->foretold ? f->serial : 0;
                    mkdd::gx::recycle_frame(std::move(f));
                    --i;
                    continue;
                }
                if (!f->confirming) picture_skip.drawn(), left_out_serial = 0;
                if (await_textures && f->serial >= mkdd::gx::textures_whole_from()) await_textures.reset();
                for (const auto& c : f->copies)
                    if (c.to_xfb) {
                        xfb_frame[c.dest & 0x1FFFFFFFu] = taken;
                        xfb_aspects[c.dest & 0x1FFFFFFFu] = f->aspect();
                        newest_xfb = c.dest, newest_foretold = f->foretold;
                        if (!f->confirming) newest_serial = f->serial;
                        else if (!f->as_foretold && early_show.already_shown(newest_serial)) {
                            static unsigned said = 0;  // (not seen yet but for the clearing, which is no other picture: same_picture)
                            if (++said <= 5) rt::log("a frame shown before its retrace was copied otherwise than foretold: shown again");
                            newest_serial = f->serial;
                        }
                    }
                main_doing("drawing a frame of the game (the GPU, compiling a pipeline new to this run)");
                rt::flight::begin(stage::draw);
                renderer->set_racing(mkdd::enhance::frame_in_race());
                if (between) {  // drawn as ever, and kept: the pictures until the next one are blended towards it
                    mkdd::gx::Frame* kept = f.get();
                    renderer->render_held(std::move(f));
                    mkdd::latency::frame_drawn(taken);
                    beat.frame(kept->ended_ns, tick_ns()), frame_came = true;
                    pace_log.frame(kept->ended_ns, clock_ns());
                    if (kept->captured) rt::log("MKDD_DFF: no picture of the captured frame while pictures between frames are on (frame_rate)");
                    continue;
                }
                renderer->render(*f);
                if (slow_draw > 0 && !f->confirming) qilin::host::sleep_for(std::chrono::microseconds(int64_t(slow_draw * 1000)));
                if (!f->confirming) frame_drawn_ns = clock_ns();
                mkdd::latency::frame_drawn(taken);
                if (mkdd::latency::hashing_frames() && display && !display->sdl_window())  // MKDD_PICTURE_HASHES: each frame's own picture
                    for (const auto& c : f->copies)
                        if (const qilin::host::Image* x = c.to_xfb && &c == &f->copies.back() ? renderer->xfb(c.dest) : nullptr) {
                            renderer->set_shown(x);
                            if (!display->present_image(x->image, x->view, x->width, x->height, f->aspect(), x->height / renderer_scale)) continue;
                            mkdd::latency::hash_picture(display->read_back(), mkdd::frame_count() / 60.0,
                                                        f->foretold ? "foretold" : f->confirming ? "real" : "frame");
                        }
                if (f->captured && display) {  // MKDD_DFF: write a companion PPM for offscreen captures
                    const rt::flight::Scope dumping(stage::dump);
                    if (display->sdl_window()) {
                        rt::log("MKDD_DFF: the companion PPM requires --offscreen");
                    } else {
                        for (auto it = f->copies.rbegin(); it != f->copies.rend(); ++it) {
                            const auto* x = it->to_xfb ? renderer->xfb(it->dest) : nullptr;
                            if (!x) continue;
                            renderer->set_shown(x);
                            if (!display->present_image(x->image, x->view, x->width, x->height, f->aspect(), x->height / renderer_scale)) {
                                rt::log("MKDD_DFF: the captured frame could not be presented for readback");
                                break;
                            }
                            const auto px = display->read_back();
                            std::string name = qilin::utf8_path(rt::environment_path("MKDD_DFF"));
                            name = name.substr(0, name.rfind('@')) + ".ppm";
                            if (rt::write_ppm(qilin::native_path(name), px, dump_w, dump_h, dump_w, dump_h))
                                rt::log("MKDD_DFF: our picture of the frame: %s", name.c_str());
                            else
                                rt::log("MKDD_DFF: can't write %s", name.c_str());
                            break;
                        }
                    }
                }
                renderer->keep_for_motion(std::move(f));  // (FSR 3 pairs the next frame's matrices with its; else recycled)
            }
            else {
                looked_ns = clock_ns();
                break;
            }
        // Every second: the retrace rate follows the display (it may have moved, or changed mode).
        if (display) {
            static auto next_match = std::chrono::steady_clock::time_point{};
            if (const auto t = std::chrono::steady_clock::now(); t >= next_match) {
                next_match = t + std::chrono::seconds(1);
                match_retrace_to_display(*display);
                if (mkdd::phone::look()) {  // (a phone or tablet)
                    const bool hot = mkdd::phone::hot();
                    rt::log("the device %s", hot ? "is hot: fewer pictures between the game's frames, for now" : "has cooled down");
                    if (menu && hot && settings.frame_rate != mkdd::FrameRate::original)
                        menu->notify("The device is hot: fewer pictures between the game's frames until it has cooled down.");
                }
                // And the render resolution follows the settings and, on auto, the window (looked at
                // once a second, so a window being dragged to a new size settles first).
                renderer->request_widening(g_gpu_load.columns_off() ? 1.0f : mkdd::enhance::widening());  // (the EFB's columns follow the picture's shape)
                if (!scale_override) {
                    int ww = 0, wh = 0;
                    if (auto* w = static_cast<SDL_Window*>(display->sdl_window())) SDL_GetWindowSizeInPixels(w, &ww, &wh);
                    g_window_scale = settings.scale ? 0 : wh > 0 ? mkdd::render_scale(settings, wh) : g_window_scale;
                    const unsigned want = settings.scale ? mkdd::render_scale(settings, wh)
                                          : g_window_scale ? g_gpu_load.scale_for(g_window_scale) : renderer->requested_scale();
                    if (want != renderer->requested_scale()) {
                        rt::log("render resolution: %ux (was %ux)", want, renderer->scale());
                        renderer->request_scale(want);
                        renderer_scale = want;
                        if (menu) menu->set_running_scale(want);
                    }
                }
            }
        }
        // Every second: where a frame's time goes, for the F3 readout; every
        // 5 s, the log has it with how evenly frames reached the screen.
        if (display) report_timing(display.get(), menu.get(), audio.get(), renderer.get(), &settings, present_hz);
        uint32_t xfb, w, h;
        bool vi_new = mkdd::take_xfb(&sequence, 0, xfb, w, h);
        if (vi_new) vi_xfb = xfb, vi_h = h;
        bool early_now = false;
        // (here, not at the wait: one that came after the look below ends the next wait at once)
        certain_seen = mkdd::gx::g_certain_serial.load(std::memory_order_acquire);
        if (!between && early_show_on) {
            // The newest frame, its real copy not yet made but certain: shown at its time. Not while VI shows
            // black, nor where the frame made between two (FSR 3) is shown at the retrace before it.
            const bool usable = vi_xfb && newest_xfb && textures_ready() && !frames_made &&
                                renderer->xfb(newest_xfb) && !renderer->cpu_wrote_xfb(newest_xfb) && !renderer->cpu_wrote_xfb(vi_xfb);
            const uint64_t now = clock_ns();
            uint64_t early_due = 0;
            if (!usable) {
                early_show.forget();
            } else if (newest_foretold && !early_show.already_shown(newest_serial)) {
                if (const mkdd::gx::CertainFrame certain = mkdd::gx::certain_frame(); certain.serial == newest_serial)
                    early_due = early_show.due(certain.start_ns, now, mkdd::retrace_period_ns(), display->sdl_window() && display->picture().vsync);
            }
            if (early_due) {
                vi_new = vi_pending = false;  // (a retrace meanwhile: this frame is the one it would show)
                if (now < early_due) {
                    const rt::flight::Scope waits(stage::clock);  // (not the drawing before it, whose stage it was)
                    if (input_due > now && input_due < early_due) {
                        qilin::host::sleep_until(std::chrono::steady_clock::now() + std::chrono::nanoseconds(input_due - now));
                        sample_late();
                    }
                    const uint64_t then = clock_ns();
                    if (then < early_due) qilin::host::sleep_until(std::chrono::steady_clock::now() + std::chrono::nanoseconds(early_due - then));
                }
                early_now = true;
                vi_new = true, xfb = newest_xfb, h = vi_h;
            } else if (usable && vi_new && early_show.already_shown(newest_serial) && !early_show.again()) {
                vi_new = false;  // the retrace's frame is on the screen already
            }
        }
        if (!between && !early_now) {
            // The game's own rate with the early frame end: a retrace whose newest frame's copy
            // was foretold waits (3 ms at most) for the real copy, whose picture is the one shown;
            // without it in time, VI's picture (what the console would show).
            if (vi_new) vi_pending = true, pending_xfb = xfb, pending_w = w, pending_h = h, confirm_by = clock_ns() + 3'000'000;
            if (vi_pending && newest_foretold && clock_ns() < confirm_by) continue;
            if (vi_pending) {
                static uint64_t waited = 0, late = 0;
                if (++waited % 3600 == 0 || newest_foretold)
                    if ((newest_foretold && ++late <= 5) || waited % 3600 == 0)
                        rt::log("frame end: %llu retraces, %llu without the real copy in time%s", static_cast<unsigned long long>(waited),
                                static_cast<unsigned long long>(late), newest_foretold ? " (now)" : "");
                vi_new = true, xfb = pending_xfb, w = pending_w, h = pending_h, vi_pending = false;
            }
        }
        // Pictures between frames: one a pass, each at the phase of the moment it will be seen,
        // from the frame before (just above 0) to the newest (1, a tick after it came). Not while
        // VI shows black or before a frame is held: then, and with the game's own rate, the path
        // below, which shows each frame as VI shows it and nothing else.
        if (!textures_ready()) {  // after a lost device: frames drawn, but their textures not all there yet
            if (between) qilin::host::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        const mkdd::gx::Frame* newest = between ? renderer->held() : nullptr;
        if (newest && renderer->take_real_copy()) own_shown = 0;  // (a wrong foretold copy's real one, once it has come)
        bool presented = false;
        main_doing("showing the picture (presenting to the display)");
        rt::flight::begin(stage::show);
        if (newest && vi_xfb && !renderer->cpu_wrote_xfb(vi_xfb)) {
            const bool vsynced = display->sdl_window() && display->picture().vsync;
            uint64_t now = clock_ns(), seen = now;
            const mkdd::interp::SeenAt seen_before = seen_at;  // (a pass that shows nothing takes no vblank)
            // A rate of the player's own below the display's is paced by the clock below, vsync or not.
            const bool clocked = mkdd::interp::custom() && (display_hz <= 0 || present_hz < display_hz - 0.5);
            if (mkdd::interp::unlimited()) {
                // as fast as they draw
            } else if (vsynced && !clocked) {
                // The present itself waits for the display; the picture is seen at the next vblank.
                uint64_t vblank = 0, period = 0;
                if (display->picture().variable_refresh && display_hz > 0) seen = seen_at.at_once(now, uint64_t(1e9 / display_hz));
                else if (vblank_times(vblank, period)) seen = seen_at(qilin::host::next_vblank(now, vblank, period), period);
            } else {
                // No vsync, or no window, or a rate of the player's own: a clock at the display's rate (the
                // game's if that isn't known) or the player's.
                const uint64_t period = static_cast<uint64_t>(1e9 / (present_hz > 0 ? present_hz : field_hz));
                if (next_present_ns == 0 || now > next_present_ns + 4 * period) next_present_ns = now;  // the start, or after a stall
                // Until the present: a frame that comes meanwhile is drawn at once (the pass again,
                // the present still at its time), and the input is looked at before the retrace.
                if (input_due > now && input_due < next_present_ns) {
                    if ((waiting_frame = mkdd::gx::next_frame_us((input_due - now) / 1000))) continue;
                    sample_late();
                    now = clock_ns();
                }
                // (Asked to end sooner by as much as the timers have lately come late: precise_sleep.hpp.)
                const uint64_t aim = next_present_ns - timer_lead.ns();
                const bool waited = now < aim;
                if (waited && (waiting_frame = mkdd::gx::next_frame_us((aim - now) / 1000))) continue;
                looked_ns = now = clock_ns();
                const rt::flight::Scope waits(stage::clock);
                if (now < aim) qilin::host::sleep_until(std::chrono::steady_clock::now() + std::chrono::nanoseconds(aim - now));
                if (waited) timer_lead.woke(clock_ns() - aim);
                seen = next_present_ns;
                next_present_ns += period;
                uint64_t vblank = 0, refresh = 0;  // (with vsync, a clocked present is seen at the vblank after it)
                if (vsynced && !display->picture().variable_refresh && vblank_times(vblank, refresh)) {
                    seen = qilin::host::next_vblank(seen, vblank, refresh);
                    if (mkdd::interp::whole_refreshes(display_hz, present_hz)) next_present_ns = mkdd::interp::off_the_vblank(next_present_ns, vblank, refresh);
                }
            }
            const double phase = beat.phase(std::min(looked_ns, seen), seen, tick_ns(), mkdd::interp::steps(field_hz));
            float picture_aspect = newest->aspect();
            const qilin::host::Image* x = phase <= 0 ? renderer->before_held() : nullptr;  // (the frame before itself: drawn already)
            if (!x && phase < 1.0) x = renderer->render_between(float(phase));
            pace_log.picture(looked_ns, seen, newest->serial, x ? phase : 1.0);
            if (!x) {  // the newest frame itself (its phase has come, or it can't be blended): its own picture
                uint32_t at = vi_xfb;
                for (const auto& c : newest->copies)
                    if (c.to_xfb) at = c.dest;
                x = renderer->xfb(at);
                if (!x) x = renderer->xfb(vi_xfb), picture_aspect = aspect_for(vi_xfb);
                shown_phase = 1.0;
                // Shown already, and nothing newer has come (a menu, a movie or a pause, where nothing is drawn
                // between frames; a late frame): the display keeps it. It was given again at every refresh, all the
                // window's work on the picture with it, and as fast as the GPU could with the rate unlimited.
                // (But every four ticks: for what is drawn over it, the menu's notes and the readout, and for a window
                // whose images were made anew: early_show.hpp's kQuiet.)
                if (x && own_shown == newest->serial + 1 && !frame_came && double(clock_ns() - own_shown_ns) < mkdd::EarlyShow::kQuiet * tick_ns()) {
                    seen_at = seen_before;
                    if (clocked || !(vsynced || mkdd::interp::unlimited())) continue;  // (the next pass waits for its time)
                    now = clock_ns();
                    waiting_frame = mkdd::gx::next_frame_us(input_due > now && input_due - now < 4'000'000 ? (input_due - now) / 1000 : 4000);
                    continue;
                }
            } else {
                shown_phase = phase;
            }
            if (!x) {  // (no picture of it yet)
                seen_at = seen_before;
                continue;
            }
            renderer->set_shown(x);  // (kept for the menu and a capture: renderer.hpp)
            presented = display->present_image(x->image, x->view, x->width, x->height, picture_aspect,
                                   vi_h ? vi_h : x->height / renderer->scale());
            if (!presented) seen_at = seen_before;
            if (presented) mkdd::latency::presented(taken);  // (blended or whole, the newest frame is in it)
            if (presented && (mkdd::latency::checking() || mkdd::latency::hashing()) && !display->sdl_window()) {
                const std::vector<uint8_t> px = display->read_back();
                if (mkdd::latency::checking()) mkdd::latency::check_picture(px, dump_w, dump_h);
                if (mkdd::latency::hashing()) mkdd::latency::hash_picture(px, mkdd::frame_count() / 60.0, "shown");
            }
            own_shown = presented && shown_phase == 1.0 ? newest->serial + 1 : 0, own_shown_ns = clock_ns();
            if (presented) ++g_pictures_shown;
            if (presented && frame_came) steer_to_vblank(0, newest->ended_ns);
            if (menu && presented) menu->frame_shown();  // (F9: a capture takes it)
        } else {
            own_shown = 0;
            if (!vi_new) {
                if (between) qilin::host::sleep_for(std::chrono::milliseconds(1));  // (frames aren't waited for above)
                continue;
            }
            shown_phase = 1.0;
            // The newest frame's picture: its copy to the frame buffer, made just after this
            // retrace, which VI would show at the next one: a tick sooner, the frame itself drawn
            // already (the early frame end, recorder.hpp). With that off, VI's own.
            const bool cpu_wrote = xfb && renderer->cpu_wrote_xfb(xfb);
            // (While pictures are left out, always the newest drawn: VI's may be one of those, its frame buffer's picture older
            // than the one on the screen.)
            if (!cpu_wrote && xfb != newest_xfb && newest_xfb && (!newest_foretold || leaving) && mkdd::gx::early_frame_end()) {
                const bool latest_cpu_wrote = renderer->cpu_wrote_xfb(newest_xfb);
                if (mkdd::use_newer_xfb(xfb, newest_xfb, cpu_wrote, latest_cpu_wrote, renderer->xfb(newest_xfb) != nullptr))
                    xfb = newest_xfb;
            }
            if (!early_now) early_show.forget();
            if (const qilin::host::Image* x = xfb && !cpu_wrote ? renderer->xfb(xfb) : nullptr) {
                // FSR 3's frame generation: the frame made between the last one and this, a refresh before it.
                if (const qilin::host::Image* m = renderer->take_made(xfb)) {
                    renderer->set_shown(m);
                    if (display->present_image(m->image, m->view, m->width, m->height, aspect_for(xfb), h)) {
                        ++g_pictures_shown;
                        if (menu) menu->frame_shown();
                    }
                }
                renderer->set_shown(x);
                presented = display->present_image(x->image, x->view, x->width, x->height, aspect_for(xfb), h);
                if (const auto it = xfb_frame.find(xfb & 0x1FFFFFFFu); presented && it != xfb_frame.end()) mkdd::latency::presented(it->second);
                if (presented && (mkdd::latency::checking() || mkdd::latency::hashing()) && !display->sdl_window()) {
                    const std::vector<uint8_t> px = display->read_back();
                    if (mkdd::latency::checking()) mkdd::latency::check_picture(px, dump_w, dump_h);
                    if (mkdd::latency::hashing()) mkdd::latency::hash_picture(px, mkdd::frame_count() / 60.0, "shown");
                }
                if (presented) {
                    ++g_pictures_shown;
                    const uint64_t serial = xfb == newest_xfb ? newest_serial : 0;
                    if (!between && early_show_on && serial && !early_show.already_shown(serial)) {
                        ++(early_now ? shown_early : shown_at_retrace);
                        if (const uint64_t n = shown_early + shown_at_retrace; n == 1200 || n % 3600 == 0)
                            rt::log("frames shown as soon as they were certain: %llu, at the retrace: %llu; %.1f ms after their passes' starts now",
                                    static_cast<unsigned long long>(shown_early), static_cast<unsigned long long>(shown_at_retrace),
                                    early_show.distance_ns() / 1e6);
                    }
                    early_show.shown(clock_ns(), serial);
                }
                if (presented) steer_to_vblank(frame_drawn_ns);
                if (menu && presented) menu->frame_shown();  // (F9: a capture takes it)
            } else {
                uint64_t s2 = sequence - 1;
                if (mkdd::take_frame(&s2, 0, rgba, w, h)) {
                    renderer->set_shown(nullptr);
                    presented = display->present(w, h, rgba.data(), 4.0f / 3.0f, h);  // CPU-drawn console screens
                    if (presented) {
                        ++g_pictures_shown;
                        early_show.shown(clock_ns());
                    }
                    if (menu && presented) menu->frame_shown();
                }
            }
        }
        if (presented) start_done();
        if (presented) g_shown_pictures.came(static_cast<uint64_t>(1e9 / std::max(1.0, field_hz)));
        if (presented && !shots.empty() && ++shown % every == 0) {
            uint32_t sw = 0, sh = 0;
            const std::vector<uint8_t> px = display->capture(sw, sh, 0, true);
            char name[32];
            std::snprintf(name, sizeof name, "shot%05llu.ppm", static_cast<unsigned long long>(shown / every));
            if (!px.empty() && rt::write_ppm(shots / name, px, sw, sh, sw, sh)) rt::log("shot %s at %.1f s of game time", name, mkdd::frame_count() / 60.0);
        }
        if (presented && !dump.empty() && ++shown % every == 0) {
            const rt::flight::Scope dumping(stage::dump);
            // On the file thread: made here, each stopped the picture for some 70 ms, and the game with it,
            // which then counted as the worst frames of the very runs that measure them.
            const auto write = [&](const char* name, std::vector<uint8_t> px, double phase) {
                auto& writer = qilin::host::file_writes();
                if (writer.waiting() >= 8 && !writer.wait(std::chrono::seconds(10)) && writer.waiting() >= 8)
                    rt::fatal(nullptr, "capture frame queue is full: writes to %s have stalled", qilin::utf8_path(dump).c_str());
                writer.post([&dump_index, path = dump / name, file = std::string(name), px = std::move(px), at = sequence,
                                                 when = mkdd::frame_count() / 60.0, phase] {
                    if (!rt::write_new_ppm(path, px, dump_w, dump_h, dump_w, dump_h))
                        rt::fatal(nullptr, "cannot write capture frame %s", qilin::utf8_path(path).c_str());
                    dump_index << file << ',' << at << '\n';
                    dump_index.flush();
                    if (!dump_index) rt::fatal(nullptr, "capture frame index write failed");
                    rt::log("dumped %s at %.1f s of game time (phase %.3f)", file.c_str(), when, phase);
                    return std::string{};
                });
            };
            char name[80];
            std::snprintf(name, sizeof name, "frame%05llu.ppm", static_cast<unsigned long long>(shown / every));
            write(name, display->read_back(), shown_phase);
            // MKDD_DUMP_BURST=n, with pictures between frames: the same two frames at phases 1/n to
            // n/n as well (whatever the clock says), for comparing a picture between with its
            // neighbours: frame00012_1of4.ppm ... The last is the newest frame itself.
            if (const mkdd::gx::Frame* held = between && dump_burst > 1 && vi_xfb ? renderer->held() : nullptr) {
                for (uint32_t k = 1; k <= dump_burst; ++k) {
                    const double phase = double(k) / double(dump_burst);
                    const qilin::host::Image* x = k < dump_burst ? renderer->render_between(float(phase)) : nullptr;
                    const bool blended = x != nullptr;
                    if (!x) {
                        uint32_t at = vi_xfb;
                        for (const auto& c : held->copies)
                            if (c.to_xfb) at = c.dest;
                        x = renderer->xfb(at);
                    }
                    if (!x) break;
                    renderer->set_shown(x);
                    if (!display->present_image(x->image, x->view, x->width, x->height, held->aspect(),
                                                vi_h ? vi_h : x->height / renderer->scale())) continue;
                    std::snprintf(name, sizeof name, "frame%05llu_%uof%u%s.ppm", static_cast<unsigned long long>(shown / every), k,
                                  dump_burst, blended || k == dump_burst ? "" : "_unblended");
                    write(name, display->read_back(), phase);
                }
            }
        }
    } catch (const qilin::host::DeviceLost& lost) {
        draw_again(lost.call);
    }
}

#if !defined(QILIN_IOS)
int main(int argc, char** argv) {
#if defined(QILIN_ANDROID)
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE, "0");  // our background loop parks the game and sound
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "1");  // tap/drag the F1 menu through ImGui's mouse input
    qilin::rt::on_fatal([](const char* message) {
        static std::string said;  // (in plain words and the player's language, and the log's line last)
        said = mkdd::stop_text(message);
        // (A call into Java, which looks at the stack it is made on: not on a guest thread's own.)
        mkdd::on_thread_stack([](void* text) {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Double Dash", static_cast<const char*>(text), nullptr);
        }, said.data());
    });
    // Android's Java-created SDL thread has a small stack. The lifted code
    // gets the same 16 MB as the guest's other host threads.
    struct Start { int argc; char** argv; int result = 1; } start{argc, argv};
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) qilin::rt::fatal(nullptr, "can't initialise the game's thread attributes");
    const int sized = pthread_attr_setstacksize(&attr, 16u << 20);
    pthread_t thread;
    const int created = sized == 0 ? pthread_create(&thread, &attr, [](void* arg) -> void* {
        auto& s = *static_cast<Start*>(arg);
        try {
            // Initialise video here: SDL's video, events and all Vulkan
            // window operations must stay on this same thread.
            if (!SDL_Init(SDL_INIT_VIDEO)) qilin::rt::fatal(nullptr, "SDL can't start: %s", SDL_GetError());
            mkdd::speak_for("auto");  // (what stops the start is said in the phone's language; the settings' is the menu's)
            s.result = run(s.argc, s.argv);
        }
        catch (const std::exception& e) { qilin::rt::fatal(nullptr, "%s", e.what()); }
        catch (...) { qilin::rt::fatal(nullptr, "an exception nobody caught"); }
        return nullptr;
    }, &start) : sized;
    pthread_attr_destroy(&attr);
    if (created != 0) qilin::rt::fatal(nullptr, "can't start the game's thread (error %d)", created);
    if (pthread_join(thread, nullptr) != 0) qilin::rt::fatal(nullptr, "can't wait for the game's thread");
    return start.result;
#else
    return run(argc, argv);
#endif
}
#else
namespace {

// The iPadOS build finds the disc image or extracted folder in Documents, where the Mac
// app's "Play on iPad" copies it and the Files app shows it (On My iPad,
// Double Dash). None, or more than one: a message saying what to do, and
// "Check again". Empty in the self test.
std::string disc_in_documents() {
    const std::filesystem::path folder = qilin::host::ios::documents();
    for (;;) {
        std::vector<std::filesystem::path> found, packed;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = qilin::utf8_path(it->path().filename());
            // (Not "._" files: the Mac's resource forks, made by some copies.)
            if (name.empty() || name[0] == '.') continue;
            std::error_code entry_ec;
            const mkdd::DiscName kind = it->is_regular_file(entry_ec) ? mkdd::disc_name(name) : mkdd::DiscName::none;
            if (kind == mkdd::DiscName::packed) packed.push_back(it->path());
            bool extracted = false;
            if (it->is_directory(entry_ec)) {
                if (const auto boot = qilin::disc::extracted_boot_path(it->path()))
                    extracted = std::filesystem::is_regular_file(*boot, entry_ec);
            }
            if (kind == mkdd::DiscName::image || extracted) found.push_back(it->path());
        }
        if (found.empty()) found.swap(packed);  // (an archive beside an image is something else, or the same disc again)
        std::sort(found.begin(), found.end());
        if (found.size() == 1) return qilin::utf8_path(found[0]);
        std::string text;
        if (found.empty()) {
            text = "No disc here yet. Put your Double Dash disc image or extracted folder (sys and files) in this app's folder. "
                   "The Mac app's \"Play on iPad\" copies it there; or use the Files app "
                   "(On My iPad, Double Dash). Then press Check again.";
        } else {
            text = "There's more than one disc in this app's folder:";
            for (const auto& f : found) text += " " + qilin::utf8_path(f.filename()) + ",";
            text.back() = '.';
            text += " Leave only one there (the Files app: On My iPad, Double Dash), then press Check again.";
        }
        if (qilin::host::ios::self_test()) {
            std::fprintf(stderr, "QILIN_IOS_SELFTEST: no disc: %s\n", text.c_str());
            return {};
        }
        if (!qilin::host::ios::ask(found.empty() ? "No disc" : "More than one disc", text.c_str(), "Check again", "Quit")) {
            qilin::rt::flush_log();
            std::fflush(nullptr);
            std::_Exit(0);
        }
    }
}

std::string g_program, g_disc;
char* g_args[3];

}  // namespace

int main(int argc, char** argv) {
    g_ios_log = qilin::host::ios::start();
    qilin::rt::on_fatal(qilin::host::ios::show_fatal);  // nobody sees the log: the message is shown too
    // (Before run() sets the same: a stop on the way to it is shown too.)
    qilin::host::set_fatal_handler([](const char* message) { qilin::rt::fatal(nullptr, "%s", message); });
    g_disc = disc_in_documents();
    if (qilin::host::ios::self_test()) {
        // What the game needs of the system before its window: the guest's
        // 4 GB of address space (rt::init's), MEM1 backed in it.
        qilin::rt::GuestMemory memory;
        if (memory.reserve() && memory.commit(0x80000000u, 24u << 20))
            std::fprintf(stderr, "QILIN_IOS_SELFTEST: guest memory: 4 GB reserved, MEM1 backed\n");
        else
            std::fprintf(stderr, "QILIN_IOS_SELFTEST: guest memory: can't reserve 4 GB of address space\n");
        qilin::host::ios::self_test_display();
    }
    g_program = argc > 0 && argv[0] ? argv[0] : "mkdd";
    g_args[0] = g_program.data(), g_args[1] = g_disc.data(), g_args[2] = nullptr;
    // On a stack as large as Windows gives the desktop game (iOS gives the
    // main thread 1 MB).
    return qilin::host::ios::run_on_big_stack([](void*) {
        try {
            return run(2, g_args);
        } catch (const std::exception& e) {  // nothing may be thrown past the stack's switch
            qilin::rt::fatal(nullptr, "%s", e.what());
        } catch (...) {
            qilin::rt::fatal(nullptr, "an exception nobody caught");
        }
    }, nullptr, 16u << 20);
}
#endif
