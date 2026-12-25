// The video interface's replacements (dolphin/vi): the retrace, as a timed
// interrupt from the host clock, and the frame buffer the game hands over each
// frame, which the renderer presents.
//
// The console is the build's (builds.hpp). NTSC: 59.94 fields a second,
// interlaced (480i), or the same number of whole frames with progressive scan
// (480p), which the game offers when a component cable is there (the
// settings' component_cable) and SRAM's progressive flag or the player says
// so. PAL: 50 fields a second (PAL 576i, TV format 1), or EuRGB60's 59.94
// (TV format 5), which the PAL game asks about at every start and SRAM's
// EuRGB60 flag (the settings' pal60) answers here.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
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
#include "threads.hpp"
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

// How on time the retraces are (the host's timers and the guest's load decide):
// for the five-second report, and the frame-time overlay.
struct Lateness {
    uint64_t retraces = 0, late_1ms = 0, late_4ms = 0, resyncs = 0;
    uint64_t worst_us = 0, total_us = 0;
};
Lateness g_late;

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
    // The game's own work a retrace: all the time its threads weren't idle. Near a
    // retrace's 16.7 ms, the game can't keep up and retraces come late.
    {
        static auto t_last = std::chrono::steady_clock::now();
        static uint64_t idle_last = 0, fifo_last = 0, polls_last = 0, sets_last = 0, spin_last = 0;
        static uint32_t retraces_last = 0;
        const auto t = std::chrono::steady_clock::now();
        const uint64_t idle = idle_time_ns(), fifo = fifo_wait_ns(), polls = poll_point_count(), sets = poll_clock_count(), spin = idle_spin_ns();
        const double n = double(std::max<uint32_t>(1, g_retraces - retraces_last));
        const double wall = std::chrono::duration<double, std::milli>(t - t_last).count();
        const double busy = std::max(0.0, wall - double(idle - idle_last) / 1e6);
        rt::log("  the game's threads: %.2f ms of work a retrace (%.0f%% of one), of which waiting for the GPU thread %.2f ms; "
                "%.1f safe points taken inside loops a retrace, the poll clock raising the flag %.1f times; idle, %.2f ms yielding "
                "before deadlines a retrace",
                busy / n, busy / wall * 100.0, double(fifo - fifo_last) / 1e6 / n, double(polls - polls_last) / n, double(sets - sets_last) / n,
                double(spin - spin_last) / 1e6 / n);
        t_last = t, idle_last = idle, fifo_last = fifo, polls_last = polls, sets_last = sets, spin_last = spin, retraces_last = g_retraces;
    }
    // Drawing: per frame, the guest thread's recording and the main thread's drawing.
    struct Drawing {
        uint64_t frames, record, wait, lookups, hash, decoded, bytes, decode, rendered, render, gpu, made, gpu_ns, gpu_timed;
    };
    const gx::RecorderStats& g = gx::recorder_stats();
    const auto rd = [](const std::atomic<uint64_t>& v) { return v.load(std::memory_order_relaxed); };
    const Drawing now{rd(g.frames),   rd(g.record_ns), rd(g.wait_ns), rd(g.texture_lookups), rd(g.hash_ns),
                      rd(g.textures_decoded), rd(g.texture_bytes), rd(g.decode_ns), rd(g.rendered) - rd(g.confirmed), rd(g.render_ns), rd(g.gpu_wait_ns), rd(g.images_made),
                      rd(g.gpu_ns), rd(g.gpu_timed)};
    static Drawing d_last{};
    if (now.frames != d_last.frames) {
        const double frames = double(now.frames - d_last.frames), rendered = double(std::max<uint64_t>(1, now.rendered - d_last.rendered));
        const auto ms = [&](uint64_t later, uint64_t earlier, double n) { return double(later - earlier) / 1e6 / n; };
        rt::log("  drawing, per frame: recording %.2f ms (checking %.0f textures %.2f ms, decoding %.1f %.2f ms), "
                "waiting for the main thread %.2f ms; the main thread drawing %.2f ms, of which waiting for the GPU %.2f ms; "
                "%llu KB of textures decoded; %llu textures on the GPU, %llu spare, %llu images made",
                ms(now.record, d_last.record, frames), double(now.lookups - d_last.lookups) / frames, ms(now.hash, d_last.hash, frames),
                double(now.decoded - d_last.decoded) / frames, ms(now.decode, d_last.decode, frames), ms(now.wait, d_last.wait, frames),
                ms(now.render, d_last.render, rendered), ms(now.gpu, d_last.gpu, rendered), static_cast<unsigned long long>((now.bytes - d_last.bytes) / 1024),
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
    const uint64_t now = time_base();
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
            park_if_requested();  // the settings menu's pause: here, between frames
            ++g_retraces;
            if (const auto hook = g_retrace_hook.load(std::memory_order_acquire)) hook();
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

// VIConfigure(GXRenderModeObj*): the TV mode at +0 (format in the bits above
// the two of the scan mode: 0 interlaced, 1 double-strike, 2 progressive), the
// frame buffer's width at +4 and height at +8. An NTSC console takes format 0;
// a PAL one 1 (PAL, 50 Hz) and 5 (EuRGB60).
void VIConfigure(Cpu& c) {
    const uint32_t mode = c.r[3], tv = rt::read32(c, mode), format = tv >> 2;
    if (build::current().video == qilin::Video::Ntsc) {
        if (format != 0) rt::fatal(&c, "VIConfigure for TV format %u: this is an NTSC console (0)", format);
    } else if (format != 1 && format != 5) {
        rt::fatal(&c, "VIConfigure for TV format %u: this is a PAL console (1, or 5 for EuRGB60)", format);
    }
    g_set.width = rt::read16(c, mode + 4);
    g_set.height = rt::read16(c, mode + 8);
    g_set.progressive = (tv & 3) == 2;
    g_set.tv = format;
}
void VIFlush(Cpu&) {
    g_flushed = g_set;
    g_flush_pending = true;
}
void VISetNextFrameBuffer(Cpu& c) {
    g_set.fb = c.r[3];
    ++g_frames;
    g_frames_seen.store(g_frames, std::memory_order_relaxed);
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

// JFWDisplay::endRender (8007AE78, the plan's wrap): the pass's drawing ends in it, with
// a draw done; the recorder ends its frame there (recorder.hpp's request_frame_end).
void JFWDisplay_endRender(Cpu& c) {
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
// The PAL build (the decomp's REGION_EU) sets mShowDialog to 1 at every start and asks
// "60 Hz?" with SRAM's EuRGB60 flag as the answer offered: here the flag answers it, 3
// (switch to EuRGB60 without asking) or 0 (stay at 50 Hz), and B held still asks.
// (UNCHECKED on a PAL disc: mShowDialog's offset is taken to be the USA build's.)
void LogoApp_calc(Cpu& c) {
    const uint32_t self = c.r[3];
    rt::wrapped(build::at("calc__7LogoAppFv"))(c);
    constexpr uint32_t kShowDialog = 0x10, kHeldButtons = 0x18, kButtonB = 0x200;  // gGamePad1P's held buttons (801CFBF4)
    if (rt::peek32(self + kShowDialog) != 1 || (rt::peek32(build::at("gGamePad1P") + kHeldButtons) & kButtonB)) return;
    if (build::current().video == qilin::Video::Ntsc) rt::poke32(self + kShowDialog, 3);
    else rt::poke32(self + kShowDialog, sram_eurgb60() ? 3 : 0);
}

const build::Native kReplacements[] = {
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
    const double base = !g_pal50.load(std::memory_order_relaxed) ? g_base_period : std::abs(g_base_period - pal) < pal * 0.01 ? g_base_period : pal;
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
