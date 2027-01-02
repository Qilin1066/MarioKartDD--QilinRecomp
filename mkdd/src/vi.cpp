// The video interface's replacements (dolphin/vi): the retrace, as a timed
// interrupt from the host clock, and the frame buffer the game hands over each
// frame, which the renderer presents.
//
// The console is the build's (builds.hpp). NTSC: 59.94 fields a second,
// interlaced (480i), or the same number of whole frames with progressive scan
// (480p), which the game offers when a component cable is there (the
// settings' component_cable) and SRAM's progressive flag or the player says
// so. PAL: 50 fields a second (PAL 576i, TV format 1), or EuRGB60's 59.94
// (TV format 5), which the PAL game asks about at every start, offering what
// SRAM's EuRGB60 flag (the settings' pal60) says.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>
#include <atomic>

#include "boot.hpp"
#include "recorder.hpp"
#include "texture.hpp"
#include "audio.hpp"
#include "build.hpp"
#include "gpu.hpp"
#include "video.hpp"
#include "os.hpp"
#include "profile.hpp"
#include "threads.hpp"
#include "qilin/rt/flight.hpp"
#include "qilin/rt/options.hpp"

namespace mkdd {
namespace rt = qilin::rt;
using rt::Cpu;

void set_pal50(bool on);  // (below: the field rate of a PAL console showing PAL)

namespace enhance {
float frame_drawn();  // enhance.hpp's (not included: it brings the host layer's headers, which vi_test has not)
}

namespace {
std::atomic<bool> g_stuck_report{false};  // request_stuck_report: at the next retrace

constexpr uint64_t kRetraceTicks = kTimerHz * 1001 / 60000;  // 59.94 Hz until the main thread matches it to the display
// The retrace period in time-base ticks: set by the main thread, read by the game's.
std::atomic<uint64_t> g_period{kRetraceTicks};
constexpr uint32_t kRetraceQueue = 0x00000100u;  // threads in VIWaitForRetrace (a key of our own)

uint32_t g_pre_cb = 0, g_post_cb = 0;
uint32_t g_retraces = 0;       // VIGetRetraceCount
uint64_t g_next_retrace = 0;   // time base of the next retrace
bool g_retrace_pending = false;
std::atomic<uint64_t> g_next_retrace_seen{0};  // the same, for the main thread (next_retrace_ns)
// What the game has set, what VIFlush has passed on for the next retrace, and
// what is on the screen: the hardware's registers change only at a retrace,
// and only after a flush.
struct Picture {
    uint32_t fb = 0;      // the frame buffer (VISetNextFrameBuffer)
    bool black = true;    // VISetBlack
    uint32_t width = 0, height = 0;  // the frame buffer's size (VIConfigure)
    bool progressive = false;
    uint32_t tv = 0;      // the TV format: 0 NTSC, 1 PAL (50 Hz), 5 EuRGB60
};
Picture g_set, g_flushed, g_shown;
bool g_flush_pending = false;
uint32_t g_frames = 0;  // frame buffers handed over
std::atomic<uint32_t> g_frames_seen{0};  // the same, for other threads

// The longest stretch without a new picture since the last report, and what the time went into: a change
// of scene, where the console waits for its drive too, or work and waits of this computer's.
struct Stretch {
    std::chrono::steady_clock::time_point at{};
    uint64_t idle = 0, gpu_thread = 0, main_thread = 0, drive = 0, drive_late = 0;
};
Stretch g_picture_at, g_longest_from, g_longest_to;
rt::flight::Pictures g_pictures{"the game's pictures"};
void note_picture() {
    g_pictures.came(g_period.load(std::memory_order_relaxed) * 2000 / 81);
    const auto of = [](const std::atomic<uint64_t>& v) { return v.load(std::memory_order_relaxed); };
    const Stretch now{std::chrono::steady_clock::now(), idle_time_ns(), fifo_wait_ns(), of(gx::recorder_stats().wait_ns), of(g_drive_ticks),
                      of(g_drive_late_ticks)};
    if (g_picture_at.at.time_since_epoch().count() && now.at - g_picture_at.at > g_longest_to.at - g_longest_from.at)
        g_longest_from = g_picture_at, g_longest_to = now;
    g_picture_at = now;
}
void report_stretch() {
    const Stretch from = std::exchange(g_longest_from, {}), to = std::exchange(g_longest_to, {});
    const double wall = std::chrono::duration<double, std::milli>(to.at - from.at).count();
    if (wall < 50.0) return;
    const auto ms = [](uint64_t later, uint64_t earlier) { return double(later - earlier) / 1e6; };
    const auto ticks_ms = [](uint64_t later, uint64_t earlier) { return double(later - earlier) * 1e3 / double(kTimerHz); };
    rt::log("  longest without a new picture: %.0f ms, in which the game's threads worked %.0f ms (waiting for the GPU thread %.0f ms of "
            "it) and the recorder waited for the main thread %.0f ms; disc reads ended that take the console's drive %.0f ms, this "
            "computer's disc image %.0f ms late with them",
            wall, std::max(0.0, wall - ms(to.idle, from.idle)), ms(to.gpu_thread, from.gpu_thread), ms(to.main_thread, from.main_thread),
            ticks_ms(to.drive, from.drive), ticks_ms(to.drive_late, from.drive_late));
}

// How on time the retraces are (the host's timers and the guest's load decide):
// for the five-second report, and the frame-time overlay.
struct Lateness {
    uint64_t retraces = 0, late_1ms = 0, late_4ms = 0, resyncs = 0;
    uint64_t worst_us = 0, total_us = 0;
};
Lateness g_late;

// The game's threads' work since the last report (the first: since VIInit).
struct Work {
    std::chrono::steady_clock::time_point at{};
    uint64_t idle = 0, fifo = 0, polls = 0, sets = 0, spin = 0, spins = 0, wakes = 0;
    uint32_t retraces = 0;
};
Work g_work_last;
Work work_now() {
    return {std::chrono::steady_clock::now(), idle_time_ns(), fifo_wait_ns(), poll_point_count(), poll_clock_count(), idle_spin_ns(), idle_spins(),
            poll_clock_wakes(), g_retraces};
}

// Every five seconds: what the GPU's front end has seen.
void report() {
    static Stats last;
    static uint32_t last_frames = 0;
    const Stats& s = gpu_stats();
    rt::log("%u retraces: %u frame buffers shown, %llu draws, %llu vertices, %llu display lists (%llu copied as called), %llu XFB and %llu texture copies, %llu KB of commands (last 5 s)",
            g_retraces, g_frames - last_frames, static_cast<unsigned long long>(s.draws - last.draws),
            static_cast<unsigned long long>(s.vertices - last.vertices), static_cast<unsigned long long>(s.display_lists - last.display_lists),
            static_cast<unsigned long long>(s.display_lists_copied - last.display_lists_copied),
            static_cast<unsigned long long>(s.xfb_copies - last.xfb_copies), static_cast<unsigned long long>(s.texture_copies - last.texture_copies),
            static_cast<unsigned long long>((s.fifo_bytes - last.fifo_bytes) / 1024));
    if (s.pages_watched || s.pages_opened != last.pages_opened)
        rt::log("  memory: %llu pages watched for writes, %llu opened by one", static_cast<unsigned long long>(s.pages_watched),
                static_cast<unsigned long long>(s.pages_opened - last.pages_opened));
    last = s;
    last_frames = g_frames;
    static AudioStats a_last;
    const AudioStats& a = audio_stats();
    rt::log("  sound: %llu DMA buffers (%llu started again after a stall), %llu command lists, %llu voice-frames, %llu mails in and %llu out",
            static_cast<unsigned long long>(a.dma_periods - a_last.dma_periods), static_cast<unsigned long long>(a.dma_restarts - a_last.dma_restarts), static_cast<unsigned long long>(a.command_lists - a_last.command_lists),
            static_cast<unsigned long long>(a.voices - a_last.voices), static_cast<unsigned long long>(a.mails_in - a_last.mails_in),
            static_cast<unsigned long long>(a.mails_out - a_last.mails_out));
    a_last = a;
    if (const auto device = g_device_report.load(std::memory_order_acquire)) device();
    if (g_late.retraces) {
        rt::log("  retraces on time: average %.2f ms late, worst %.2f ms; %llu over 1 ms late, %llu over 4 ms; %llu a frame behind (restarted)",
                double(g_late.total_us) / 1000.0 / double(g_late.retraces), double(g_late.worst_us) / 1000.0,
                static_cast<unsigned long long>(g_late.late_1ms), static_cast<unsigned long long>(g_late.late_4ms),
                static_cast<unsigned long long>(g_late.resyncs));
        g_late = {};
    }
    report_stretch();
    static uint64_t last_faults = 0;
    const ProcessMemory memory = process_memory();
    const auto kb = [](const std::atomic<uint64_t>& v) { return static_cast<unsigned long long>(v.load(std::memory_order_relaxed) >> 10); };
    const gx::RecorderStats& kept = gx::recorder_stats();
    static uint64_t last_own = 0, last_own_frames = 0;
    const uint64_t own = kept.own_geometry.load(std::memory_order_relaxed), own_frames = kept.own_frames.load(std::memory_order_relaxed);
    const double own_kb = double(own - std::exchange(last_own, own)) / 1024.0 / double(std::max<uint64_t>(1, own_frames - std::exchange(last_own_frames, own_frames)));
    rt::log("  memory: %llu MB, %llu page faults (last 5 s); kept geometry %llu KB (%llu used), %llu KB of its lists' own, %.1f KB a frame not kept",
            static_cast<unsigned long long>(memory.bytes >> 20),
            static_cast<unsigned long long>(memory.faults - std::exchange(last_faults, memory.faults)), kb(kept.kept_room), kb(kept.kept_used),
            kb(kept.kept_beside), own_kb);
    // The game's own work a retrace: all the time its threads weren't idle. Near a
    // retrace's 16.7 ms, the game can't keep up and retraces come late.
    {
        const Work now = work_now(), was = std::exchange(g_work_last, now);
        const double n = double(std::max<uint32_t>(1, now.retraces - was.retraces));
        const double wall = std::max(1e-3, std::chrono::duration<double, std::milli>(now.at - was.at).count());
        const double busy = std::max(0.0, wall - double(now.idle - was.idle) / 1e6);
        rt::log("  the game's threads: %.2f ms of work a retrace (%.0f%% of one), of which waiting for the GPU thread %.2f ms; "
                "%.1f safe points taken inside loops a retrace, the poll clock raising the flag %.1f times (woken %.1f); idle, %.2f ms "
                "resting awake before %.1f deadlines a retrace",
                busy / n, busy / wall * 100.0, double(now.fifo - was.fifo) / 1e6 / n, double(now.polls - was.polls) / n,
                double(now.sets - was.sets) / n, double(now.wakes - was.wakes) / n, double(now.spin - was.spin) / 1e6 / n,
                double(now.spins - was.spins) / n);
    }
    // Drawing: per frame, the guest thread's recording and the main thread's drawing.
    struct Drawing {
        uint64_t frames, record, wait, lookups, hash, decoded, bytes, decode, rendered, render, gpu, made, gpu_ns, gpu_timed, render_ticks;
    };
    const gx::RecorderStats& g = gx::recorder_stats();
    const auto rd = [](const std::atomic<uint64_t>& v) { return v.load(std::memory_order_relaxed); };
    const Drawing now{rd(g.frames),   rd(g.record_ns), rd(g.wait_ns), rd(g.texture_lookups), rd(g.hash_ns),
                      rd(g.textures_decoded), rd(g.texture_bytes), rd(g.decode_ns), rd(g.rendered) - rd(g.confirmed), rd(g.render_ns), rd(g.gpu_wait_ns), rd(g.images_made),
                      rd(g.gpu_ns), rd(g.gpu_timed), rd(g.render_ticks)};
    static Drawing d_last{};
    if (now.frames != d_last.frames) {
        const double frames = double(now.frames - d_last.frames), rendered = double(std::max<uint64_t>(1, now.rendered - d_last.rendered));
        const auto ms = [&](uint64_t later, uint64_t earlier, double n) { return double(later - earlier) / 1e6 / n; };
        rt::log("  drawing, per frame: recording %.2f ms (checking %.0f textures %.2f ms, decoding %.1f %.2f ms), "
                "waiting for the main thread %.2f ms; the main thread drawing %.2f ms (%.2f million %s of its own), of which waiting for the GPU %.2f ms; "
                "%llu KB of textures decoded; %llu textures on the GPU, %llu spare, %llu images made",
                ms(now.record, d_last.record, frames), double(now.lookups - d_last.lookups) / frames, ms(now.hash, d_last.hash, frames),
                double(now.decoded - d_last.decoded) / frames, ms(now.decode, d_last.decode, frames), ms(now.wait, d_last.wait, frames),
                ms(now.render, d_last.render, rendered), ms(now.render_ticks, d_last.render_ticks, rendered), thread_cpu_unit(), ms(now.gpu, d_last.gpu, rendered), static_cast<unsigned long long>((now.bytes - d_last.bytes) / 1024),
                static_cast<unsigned long long>(rd(g.gpu_textures)), static_cast<unsigned long long>(rd(g.gpu_spares)),
                static_cast<unsigned long long>(now.made - d_last.made));
        if (now.gpu_timed != d_last.gpu_timed)
            rt::log("  the GPU's own time per frame: %.2f ms",
                    ms(now.gpu_ns, d_last.gpu_ns, double(now.gpu_timed - d_last.gpu_timed)));
        static gx::PackStats p_last{};
        if (const gx::PackStats p = gx::texture_pack_stats(); p.hashed != p_last.hashed || p.dumped != p_last.dumped) {
            const auto n = [](uint64_t later, uint64_t earlier) { return static_cast<unsigned long long>(later - earlier); };
            rt::log("  texture packs: %llu replacements; %.1f textures hashed a frame, %.3f ms a frame; %llu drawn replaced, %llu dumped "
                    "(%llu there already, %llu skipped as changing, %llu dropped)",
                    static_cast<unsigned long long>(p.files), double(p.hashed - p_last.hashed) / frames, ms(p.hash_ns, p_last.hash_ns, frames),
                    n(p.replaced, p_last.replaced), n(p.dumped, p_last.dumped), n(p.kept, p_last.kept), n(p.skipped, p_last.skipped),
                    n(p.dropped, p_last.dropped));
            p_last = p;
        }
    }
    d_last = now;
}

std::vector<double> thread_report_times() {
    std::vector<double> times;
    if (const char* option = std::getenv("MKDD_THREADS")) {
        std::string_view text(option);
        while (!text.empty()) {
            const auto comma = text.find(',');
            const auto part = text.substr(0, comma);
            const auto parsed = rt::parse_finite_real(part);
            if (parsed && *parsed >= 0 && *parsed <= double(UINT32_MAX) / 60.0)
                times.push_back(*parsed);
            else
                rt::log("MKDD_THREADS: ignoring invalid time [%s]", std::string(part).c_str());
            if (comma == text.npos) break;
            text.remove_prefix(comma + 1);
        }
    }
    std::ranges::sort(times);
    times.erase(std::unique(times.begin(), times.end()), times.end());
    return times;
}

void log_guest_words() {
    const char* option = std::getenv("MKDD_PEEK");
    if (!option) return;
    const std::string_view text(option);
    const auto colon = text.find(':');
    const auto address = rt::parse_integer<uint32_t>(text.substr(0, colon), 16);
    const auto words = colon == text.npos ? std::nullopt : rt::parse_integer<uint32_t>(text.substr(colon + 1), 16);
    constexpr uint32_t first = 0x80000000u, end = 0x81800000u;
    if (!address || !words || *address < first || *address > end - 4) {
        rt::log("MKDD_PEEK: expected a guest RAM address and a word count in hexadecimal");
        return;
    }
    const uint32_t count = std::min(*words, (end - *address) / 4);
    for (uint32_t i = 0; i < count;) {
        char line[46];
        auto size = std::snprintf(line, sizeof line, "%08X:", *address + 4 * i);
        const uint32_t last = std::min(i + 4, count);
        for (; i < last; ++i)
            size += std::snprintf(line + size, sizeof line - size, " %08X", rt::peek32(*address + 4 * i));
        rt::log("%s", line);
    }
}

// Post the retrace once the host clock reaches it. One at a time: after a
// stall of more than a frame the schedule starts again from now instead of
// posting the missed ones back to back, which would run several game frames
// at once and then stall (one hitch becoming a stagger). The game then runs
// a little behind the wall clock; its frames stay evenly spaced.
void poll_retrace() {
    if (g_next_retrace == 0) return;  // before VIInit
    const uint64_t now = poll_now();
    if (now >= g_next_retrace) {
        const uint64_t period = g_period.load(std::memory_order_relaxed);
        const uint64_t late = now - g_next_retrace;
        const uint64_t late_us = late * 1000000 / kTimerHz;
        ++g_late.retraces, g_late.total_us += late_us;
        g_late.worst_us = std::max(g_late.worst_us, late_us);
        if (late_us >= 1000) ++g_late.late_1ms;
        if (late_us >= 4000) ++g_late.late_4ms;
        if (late >= period) {  // a whole frame behind: start again from now
            ++g_late.resyncs;
            g_next_retrace = now + period;
        } else {
            g_next_retrace += period;
        }
        g_next_retrace_seen.store(g_next_retrace, std::memory_order_relaxed);
        // Keep counting deadlines while a masked retrace waits for delivery: one waits at most,
        // as the VI's interrupt is one bit, however many retraces pass meanwhile.
        if (g_retrace_pending) return;
        g_retrace_pending = true;
        post_interrupt([](Cpu& c) {
            // Taken: acknowledged first, as the SDK's __VIRetraceHandler clears the VI's interrupt
            // before its callbacks (and a periodic alarm is rearmed before its handler, threads.cpp).
            // A retrace due while the callbacks run is then delivered after them, as on the console,
            // and the retrace never depends on this handler reaching its end.
            g_retrace_pending = false;
            const auto before_pause = std::chrono::steady_clock::now();
            park_if_requested();  // the settings menu's pause: here, between frames
            if (std::chrono::steady_clock::now() - before_pause > std::chrono::milliseconds(20)) g_picture_at = {}, g_pictures.restart();  // (not a picture late)
            ++g_retraces;
            static const std::vector<double> threads_at = thread_report_times();
            // The watchdog's report of a game that stands still (request_stuck_report): what each
            // guest thread waits on, and the drive, from here, where the guest's state can be read.
            if (g_stuck_report.exchange(false, std::memory_order_acq_rel)) {
                rt::log("the game's threads, %u retraces in (what a game that stands still waits for):", g_retraces);
                log_threads();
                log_dvd_state();
            }
            static size_t threads_said = 0;
            if (threads_said < threads_at.size() && g_frames >= threads_at[threads_said] * 60) {
                ++threads_said;
                rt::log("guest threads at %.3f s of game time:", double(g_frames) / 60.0);
                log_threads();
                log_guest_words();
            }
            if (g_retraces % 300 == 0) report();
            if (g_pre_cb) guest_callback(c, g_pre_cb, g_retraces, 0);
            if (g_flush_pending) {
                const bool was_pal50 = vi_pal50();
                g_shown = g_flushed, g_flush_pending = false;
                const bool pal50 = vi_pal50();
                if (pal50 != was_pal50) {
                    set_pal50(pal50);
                    // The field beginning at the flush uses the new period.
                    g_next_retrace = time_base() + g_period.load(std::memory_order_relaxed);
                    g_next_retrace_seen.store(g_next_retrace, std::memory_order_relaxed);
                    note_deadline(g_next_retrace);
                }
            }
            show_frame(g_shown.black ? 0 : g_shown.fb, g_shown.width, g_shown.height);
            if (g_post_cb) guest_callback(c, g_post_cb, g_retraces, 0);
            wake_all(c, kRetraceQueue);
        });
    }
}

void VIInit(Cpu&) {
    if (g_next_retrace) return;
    g_work_last = work_now();
    set_pal50(vi_pal50());
    g_next_retrace = time_base() + g_period.load(std::memory_order_relaxed);
    g_next_retrace_seen.store(g_next_retrace, std::memory_order_relaxed);
    add_timer_source(poll_retrace, [] { return g_next_retrace; }, true);  // it paces the frames
}

void VISetPreRetraceCallback(Cpu& c) {
    const uint32_t was = g_pre_cb;
    g_pre_cb = c.r[3];
    c.r[3] = was;
}
void VISetPostRetraceCallback(Cpu& c) {
    const uint32_t was = g_post_cb;
    g_post_cb = c.r[3];
    c.r[3] = was;
}

// Until the retrace count changes: the thread sleeps, others run, and the
// retrace interrupt wakes it.
void VIWaitForRetrace(Cpu& c) {
    const uint32_t start = g_retraces;
    while (g_retraces == start) wait_on(c, kRetraceQueue);
}

// The TV format a console shows one of the SDK's six as: NTSC 0; PAL 1 (50 Hz) for the two PAL ones (4: the debug
// one), EuRGB60 5 for those of 60 Hz (NTSC, MPAL, the debug NTSC one).
uint32_t console_tv(uint32_t format, bool pal) { return !pal ? 0 : format == 1 || format == 4 ? 1 : 5; }

// VIConfigure(GXRenderModeObj*): the TV mode at +0 (format in the bits above
// the two of the scan mode: 0 interlaced, 1 double-strike, 2 progressive), the
// frame buffer's width at +4 and height at +8. An NTSC console takes format 0;
// a PAL one 1 (PAL, 50 Hz) and 5 (EuRGB60).
void VIConfigure(Cpu& c) {
    const uint32_t mode = c.r[3], tv = rt::read32(c, mode), format = tv >> 2;
    const uint32_t taken = console_tv(format, build::current().video == qilin::Video::Pal);
    if (taken != format) {  // (the picture is the same; only the field rate is the console's: no reason to end the game)
        static std::atomic<bool> said{false};
        if (!said.exchange(true, std::memory_order_relaxed))
            rt::log("VIConfigure for TV format %u on %s console: shown as format %u (said once)", format,
                    build::current().video == qilin::Video::Pal ? "a PAL" : "an NTSC", taken);
    }
    g_set.width = rt::read16(c, mode + 4);
    g_set.height = rt::read16(c, mode + 8);
    g_set.progressive = (tv & 3) == 2;
    g_set.tv = taken;
}
void VIFlush(Cpu&) {
    g_flushed = g_set;
    g_flush_pending = true;
}
void VISetNextFrameBuffer(Cpu& c) {
    g_set.fb = c.r[3];
    ++g_frames;
    g_frames_seen.store(g_frames, std::memory_order_relaxed);
    g_first_picture.store(true, std::memory_order_relaxed);
    note_picture();
}
// The buffer VIFlush passed on (the SDK's NextBufAddr, stored at 800B0480 in VIFlush), not the
// one set since: the frame buffer the next retrace shows.
void VIGetNextFrameBuffer(Cpu& c) { c.r[3] = g_flushed.fb; }
void VIGetCurrentFrameBuffer(Cpu& c) { c.r[3] = g_shown.fb; }
void VISetBlack(Cpu& c) { g_set.black = c.r[3] != 0; }
void VIGetRetraceCount(Cpu& c) { c.r[3] = g_retraces; }
// The field after the one being shown: they alternate with the retraces. With
// progressive scan too: the hardware's line counter still runs through two
// "fields" (each then a whole picture; the progressive timing's 1050 half
// lines are one of them, VIGetNextField 800B064C with the table at 80345AA0),
// and the movie player counts on it, taking a frame of its 59.94-a-second
// movie only when the next field is the one it expects, which it flips after
// each (THPPlayer's PlayControl, 801B4400).
void VIGetNextField(Cpu& c) { c.r[3] = (g_retraces & 1) ^ 1; }
// The line the beam is on within its field: the time since the last retrace
// over the period, in the mode's lines (262 a field interlaced, 525 a picture
// progressive: half the timing tables' 525 and 1050 half lines, 800B06E8).
void VIGetCurrentLine(Cpu& c) {
    const uint64_t period = g_period.load(std::memory_order_relaxed), now = time_base();
    const uint64_t since = g_next_retrace > now ? period - std::min(period, g_next_retrace - now) : period - 1;
    const uint64_t half_lines = g_shown.progressive ? 1050 : vi_pal50() ? 625 : 525;  // (PAL: 625 lines, 312.5 a field)
    c.r[3] = static_cast<uint32_t>(since * half_lines / period / 2);
}
// VI_NTSC 0, VI_PAL 1, VI_EURGB60 5: the mode last configured, else the console's own.
void VIGetTvFormat(Cpu& c) {
    c.r[3] = g_set.width ? g_set.tv : build::current().video == qilin::Video::Pal ? 1u : 0u;
}
void VIGetDTVStatus(Cpu& c) { c.r[3] = g_component_cable.load(std::memory_order_relaxed); }

// What decides the picture beginRender's copy to the frame buffer makes, besides the EFB:
// JUTVideo's render mode (the source, the scaling, the copy filter: GXRenderModeObj, 0x3C
// bytes), and the display's gamma (+0x14) and clamp (+0x26).
struct CopyLook {
    uint32_t mode = 0;
    uint8_t words[0x3C] = {};
    uint16_t gamma = 0, clamp = 0;
    bool operator==(const CopyLook& o) const {
        return mode == o.mode && std::memcmp(words, o.words, sizeof words) == 0 && gamma == o.gamma && clamp == o.clamp;
    }
};
bool copy_look(uint32_t display, CopyLook& look) {
    const uint32_t video = rt::peek32(build::at("sManager__8JUTVideo"));
    if (!display || !video) return false;
    look.mode = rt::peek32(video + 4);
    if (!look.mode) return false;
    std::memcpy(look.words, rt::guest_ptr(look.mode), sizeof look.words);
    look.gamma = rt::peek16(display + 0x14), look.clamp = rt::peek16(display + 0x26);
    return true;
}
CopyLook g_end_look;           // at the last endRender
bool g_end_look_ok = false;

// Why a frame's copy wasn't certain at beginRender's entry, counted (the log, every 3600 passes).
enum Uncertain : unsigned { kCertain, kNotSet, kNotCopying, kBlack, kNoWait, kSettings, kSent, kUncertainKinds };
uint64_t g_certainty[kUncertainKinds], g_certainty_total = 0;

// JFWDisplay::beginRender (8007A984, the plan's wrap) waits for the retrace, then copies the
// picture the pass before drew to the frame buffer. All that decides that copy is settled as
// it is entered: only the wait stands before it, and what runs meanwhile (the retrace's own
// callbacks) changes none of it but by turning the picture black, which JUTVideo's flag
// (+0x2C) or VISetBlack says beforehand. Its double-buffered branch (8007AB58):
//   copies if the buffer drawn last (JUTXfb +0x16) is the one displayed (+0x18), to buffer
//   +0x14; else it clears, a picture dropped.
// preRetraceProc (80023BF4) makes the one drawn the one displayed at each retrace, unless
// sDrawWaiting; and waitForTick (8007B3C4) waits for a retrace if none has come since the
// last pass's: its message queue (JUTVideo +0x38) is then empty, and the display counts
// retraces, not ticks (+0x20 zero).
Uncertain copy_ahead(uint32_t display, uint32_t video, uint32_t buffers) {
    if (!display || !video || !buffers || !*rt::guest_ptr(display + 0x40)) return kNotSet;
    // Two buffers; no callback before the copy, which might draw; the copy waited for there.
    if (rt::peek32(buffers + 0x10) != 2 || rt::peek32(display + 0x44) || rt::peek32(display + 0x18)) return kNotSet;
    if (rt::peek16(buffers + 0x14) > 2) return kNotCopying;  // (negative: none to draw to)
    if (*rt::guest_ptr(video + 0x2C) || g_set.black || g_flushed.black || g_shown.black) return kBlack;
    if (rt::peek16(buffers + 0x16) != rt::peek16(buffers + 0x18) &&
        (*rt::guest_ptr(build::at("sManager__8JUTVideo") + 0xC) || rt::peek32(display + 0x20) || rt::peek32(video + 0x38 + 0x1C)))
        return kNoWait;
    return kCertain;
}
void JFWDisplay_beginRender(Cpu& c) {
    static const uint32_t video_at = build::at("sManager__8JUTVideo"), buffers_at = build::at_if_sure("sManager__6JUTXfb");
    static CopyLook last;           // as the last copy was made with
    static bool last_ok = false;    // ... and it was made
    static uint64_t pass_start = 0;  // the retrace the pass now ending began at
    static uint64_t dropped = 0;
    const uint32_t display = c.r[3], video = rt::peek32(video_at), buffers = buffers_at ? rt::peek32(buffers_at) : 0;  // (0: no copy is made ahead)
    CopyLook look;
    const bool looked = copy_look(display, look);
    Uncertain why = looked ? copy_ahead(display, video, buffers) : kNotSet;
    if (why == kCertain && !(last_ok && g_end_look_ok && look == last && look == g_end_look)) why = kSettings;
    const uint32_t before = buffers ? rt::peek16(buffers + 0x14) : 0;
    if (why == kCertain) {
        sync_decoder();  // (the early end's draw done was waited for: nothing is left, or a few words)
        if (!gx::copy_certain(rt::peek32(buffers + 4 * before), pass_start)) why = kSent;
    }
    if (++g_certainty[why], ++g_certainty_total == 1200 || g_certainty_total % 3600 == 0)
        rt::log("frames whose copy is certain before the retrace: %llu of %llu (not: %llu not set up, %llu no buffer, %llu black, %llu no "
                "retrace to wait for, %llu other settings, %llu drawn or sent since; %llu certain and not made)",
                static_cast<unsigned long long>(g_certainty[kCertain]), static_cast<unsigned long long>(g_certainty_total),
                static_cast<unsigned long long>(g_certainty[kNotSet]), static_cast<unsigned long long>(g_certainty[kNotCopying]),
                static_cast<unsigned long long>(g_certainty[kBlack]), static_cast<unsigned long long>(g_certainty[kNoWait]),
                static_cast<unsigned long long>(g_certainty[kSettings]), static_cast<unsigned long long>(g_certainty[kSent]),
                static_cast<unsigned long long>(dropped));
    rt::wrapped(build::at("beginRender__10JFWDisplayFv"))(c);
    // Made: the buffer to draw to has moved on.
    const bool made = buffers && rt::peek32(buffers + 0x10) == 2 && rt::peek16(buffers + 0x14) != before;
    if (why == kCertain && !made && ++dropped <= 5) rt::log("a frame shown before its retrace was not copied by the game after it");
    last = look, last_ok = looked && made;
    const uint64_t next = next_retrace_ns(), period = retrace_period_ns();
    pass_start = next > period ? next - period : 0;
}

// JFWDisplay::endRender (8007AE78, the plan's wrap): the pass's drawing ends in it, with
// a draw done; the recorder ends its frame there (recorder.hpp's request_frame_end).
void JFWDisplay_endRender(Cpu& c) {
    g_end_look_ok = copy_look(c.r[3], g_end_look);
    // The copy filter the next beginRender will set: GXSetCopyFilter(rmode->aa,
    // rmode->sample_pattern, GX_TRUE, rmode->vfilter) at 8007AC0C, the render mode being
    // JUTVideo::sManager's (GM4E01: 803CAD40, +4); its seven vertical taps at +0x32.
    int vfilter = -1;
    if (const uint32_t video = rt::peek32(build::at("sManager__8JUTVideo")))
        if (const uint32_t mode = rt::peek32(video + 4)) {
            const uint8_t* t = rt::guest_ptr(mode + 0x32);
            vfilter = (t[0] + t[1]) | ((t[2] + t[3] + t[4]) << 8) | ((t[5] + t[6]) << 16);
        }
    enhance::frame_drawn();  // the frame's shape, before the frame ends (the cameras: on this thread)
    gx::request_frame_end(vfilter);
    rt::wrapped(build::at("endRender__10JFWDisplayFv"))(c);
}

// LogoApp::calc (801CFB24, the plan's wrap): progressive scan without the question. At
// its start-up state the game sets mShowDialog (+0x10) to 1 when a component cable is
// in and SRAM's progressive flag is on or B is held (801CFBE0 on), and that brings up
// "display in progressive scan mode?" after the logos. The game's own value 3 (read
// at 801CFF54: mcDialogApplyOption) applies progressive scan without asking, and with
// the flag already on goes straight on to the movie. So a 1 that comes from the
// saved flag alone becomes 3; holding B at start-up still asks (the way to say no).
// mShowDialog is first read in mcDolbyFadeIn, seconds later; restart() comes back
// through the start-up state, which this sees again.
// On PAL, leave the original 50/60 Hz prompt to the lifted code. Its calculation
// does not use the USA progressive-scan shortcut's gGamePad1P witness (#14).
void LogoApp_calc(Cpu& c) {
    const uint32_t self = c.r[3];
    rt::wrapped(build::at("calc__7LogoAppFv"))(c);
    if (build::current().video != qilin::Video::Ntsc) return;
    constexpr uint32_t kShowDialog = 0x10, kHeldButtons = 0x18, kButtonB = 0x200;  // gGamePad1P's held buttons (801CFBF4)
    if (rt::peek32(self + kShowDialog) != 1 || (rt::peek32(build::at("gGamePad1P") + kHeldButtons) & kButtonB)) return;
    rt::poke32(self + kShowDialog, 3);
}

const build::Native kReplacements[] = {
    {"beginRender__10JFWDisplayFv", JFWDisplay_beginRender, "JFWDisplay::beginRender (wrapped: whether its copy is certain)"},
    {"endRender__10JFWDisplayFv", JFWDisplay_endRender, "JFWDisplay::endRender (wrapped: the early frame end)"},
    {"VISetPreRetraceCallback", VISetPreRetraceCallback},
    {"VISetPostRetraceCallback", VISetPostRetraceCallback},
    {"VIInit", VIInit},
    {"VIWaitForRetrace", VIWaitForRetrace},
    {"VIConfigure", VIConfigure},
    {"VIFlush", VIFlush},
    {"VISetNextFrameBuffer", VISetNextFrameBuffer},
    {"VIGetNextFrameBuffer", VIGetNextFrameBuffer},
    {"VIGetCurrentFrameBuffer", VIGetCurrentFrameBuffer},
    {"VISetBlack", VISetBlack},
    {"VIGetRetraceCount", VIGetRetraceCount},
    {"VIGetNextField", VIGetNextField},
    {"VIGetCurrentLine", VIGetCurrentLine},
    {"VIGetTvFormat", VIGetTvFormat},
    {"VIGetDTVStatus", VIGetDTVStatus, nullptr, true},  // NTSC's SDK only
    {"calc__7LogoAppFv", LogoApp_calc, "LogoApp::calc (wrapped: progressive scan without the question)"},
};

}  // namespace

std::span<const rt::Provided> vi_replacements() {
    static std::vector<rt::Provided> at;  // (the running build's addresses)
    return build::resolve(kReplacements, at);
}

uint32_t frame_count() { return g_frames_seen.load(std::memory_order_relaxed); }
bool vi_pal50() { return g_shown.width ? g_shown.tv == 1 : build::current().video == qilin::Video::Pal; }
void request_stuck_report() { g_stuck_report.store(true, std::memory_order_release); }

namespace {
std::mutex g_period_lock;  // the UI's rate and the guest's mode change independently
double g_base_period = double(kRetraceTicks);
double g_speed = 1.0;
std::atomic<bool> g_pal50{false};  // a PAL console showing PAL (50 Hz) follows its own rate
void apply_period() {  // with g_period_lock held
    // A PAL console showing PAL keeps its own 50 Hz, unless the display was matched to it (a 50 or
    // 100 Hz display's own refresh: within 1%).
    const double pal = double(kTimerHz) / 50.0;
    const bool matched_pal = std::abs(g_base_period - pal) < pal * 0.01;
    const bool pal50 = g_pal50.load(std::memory_order_relaxed);
    // The display's next sample can still refer to the mode just left.
    const double base = pal50 ? (matched_pal ? g_base_period : pal) : (matched_pal ? double(kRetraceTicks) : g_base_period);
    const auto rounded = static_cast<uint64_t>(base / g_speed + 0.5);
    g_period.store(rounded ? rounded : kRetraceTicks, std::memory_order_relaxed);
}
}  // namespace

double vi_field_hz() { return g_pal50.load(std::memory_order_relaxed) ? 50.0 : 60000.0 / 1001.0; }

void set_retrace_rate(uint32_t num, uint32_t den) {
    if (num == 0 || den == 0) num = 60000, den = 1001;  // the console's own
    const std::lock_guard lock(g_period_lock);
    g_base_period = double(kTimerHz) * double(den) / double(num);
    apply_period();
}
uint64_t next_retrace_ns() {
    const uint64_t t = g_next_retrace_seen.load(std::memory_order_relaxed);
    return t ? steady_ns_at(t) : 0;
}
uint64_t retrace_period_ns() {
    return static_cast<uint64_t>(double(g_period.load(std::memory_order_relaxed)) * 1e9 / double(kTimerHz));
}
void set_pal50(bool on) {
    {
        const std::lock_guard lock(g_period_lock);
        if (g_pal50.load(std::memory_order_relaxed) == on) return;
        g_pal50.store(on, std::memory_order_relaxed);
        apply_period();
    }
    rt::log("VI: %s", on ? "PAL, 50 fields a second" : "60 fields a second (59.94)");
}
void set_retrace_speed(double speed) {
    const std::lock_guard lock(g_period_lock);
    g_speed = std::isfinite(speed) ? std::clamp(speed, 0.99, 1.01) : 1.0;
    apply_period();
}

}  // namespace mkdd
