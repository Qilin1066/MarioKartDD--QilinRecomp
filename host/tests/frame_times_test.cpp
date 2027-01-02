// FrameTimes (averages, lows, the rolling window), the sound queue's steering,
// the surround decoder, and the retrace rate chosen for a display.
#include "qilin/host/frame_times.hpp"
#include "qilin/host/audio.hpp"
#include "qilin/host/pause_rest.hpp"
#include "qilin/host/pacing.hpp"
#include "qilin/host/precise_sleep.hpp"
#include "qilin/host/viewport.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <array>
#include <limits>
#include <cstdio>
#include <cstdlib>
#include <vector>

using qilin::host::FrameTimes;

static int failures = 0;
static void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}
static bool near(double a, double b) { return std::fabs(a - b) < 1e-3; }

int main() {
    {
        using namespace qilin::host;
        const auto centre = picture_viewport(8, 8, 0.55f, 0);
        check(centre.x == 2 && centre.y == 0 && centre.w == 4 && centre.h == 8,
              "the rounded picture is centered on whole pixels");
        const auto scaled = picture_viewport(1920, 1080, 4.0f / 3, 240);
        check(scaled.x == 320 && scaled.y == 60 && scaled.w == 1280 && scaled.h == 960,
              "whole-number scale uses the largest console picture that fits");
        const auto tiny = picture_viewport(1, 400, std::numeric_limits<float>::max(), UINT32_MAX);
        check(tiny.w == 1 && tiny.h == 1 && tiny.y == 199, "a narrow target gets a nonempty bounded viewport");
        const auto unknown = picture_aspect(std::numeric_limits<float>::quiet_NaN(), 400, 300);
        check(near(unknown, 4.0 / 3) && picture_aspect(-1, 0, 0) == 1,
              "an invalid picture aspect falls back to the source dimensions");
        check(picture_size_fits(640, 480, 4096) && !picture_size_fits(0, 480, 4096) &&
              !picture_size_fits(4097, 480, 4096), "uploads must fit the device and have pixels in both dimensions");
        check(near(vblank_target_slack(1e9 / 60, 0), 3e6) &&
                  near(vblank_target_slack(1e9 / 60, 1e6), 5e6),
              "60 Hz vblank steering keeps its minimum and grows the lead with jitter");
        {
            VblankMargin m;
            check(near(vblank_target_slack(1e9 / 60, 0, m.least_ns()), 2e6), "a display never missed is steered 2 ms ahead of");
            for (int i = 0; i < 9; ++i) m.shown(true);
            check(near(m.least_ns(), 4e6), "missed vblanks widen the margin, to 4 ms at most");
            for (int i = 0; i < 3599; ++i) m.shown(false);
            const bool kept = near(m.least_ns(), 4e6);
            m.shown(false);
            check(kept && near(m.least_ns(), 3.75e6), "and a minute without one narrows it again");
        }
        check(near(vblank_target_slack(1e9 / 180, 0), 0.5e9 / 180) &&
                  near(vblank_target_slack(1e9 / 480, 0), 0.5e9 / 480),
              "high-refresh vblank steering never targets outside half a refresh, even with low jitter");
        check(near(vblank_target_slack(1e9 / 240, 2e6), 0.5e9 / 240),
              "a jittery high-refresh display still caps the target at half a refresh");
        check(next_vblank(100, 400, 100) == 200, "a future vblank reference cannot return the current boundary");
        check(next_vblank(101, 400, 100) == 200 && next_vblank(99, 400, 100) == 100,
              "a future reference preserves the refresh phase on either side of a boundary");
        constexpr auto maximum = std::numeric_limits<uint64_t>::max();
        check(next_vblank(maximum - 1, maximum - 51, 10) == maximum,
              "a scheduled vblank cannot wrap the clock");
        // Vblanks told by pictures: a 59.951 Hz display whose mode says 60, seen up to 0.4 ms late, one look in 30.
        VblankClock clock;
        const double period = 1e9 / 59.951;
        uint64_t vblank = 0, now = 0;
        unsigned seed = 7;
        double worst = 0;
        for (int i = 0; i < 200; ++i) {
            vblank = 1'000'000'000 + uint64_t(period * (i < 10 ? i * 5 : 50 + i * 30));
            seed = seed * 1103515245 + 12345;
            now = vblank + (seed >> 16) % 400'000;
            clock.saw(now, 1e9 / 60);
            if (i < 60) continue;
            double off = std::fmod(double(int64_t(vblank - clock.vblank_ns())), double(clock.period_ns()));
            if (off > period / 2) off -= period;
            if (off < -period / 2) off += period;
            worst = std::max(worst, std::fabs(off));
        }
        check(clock.steady(now) && worst < 6e5, "vblanks are known to 0.6 ms from pictures seen half a second apart");
        check(std::fabs(double(clock.period_ns()) - period) < 3000, "... and the display's true period");
        check(!clock.steady(now + 6'000'000'000), "... until nothing is seen for five seconds");
        const auto sightings = clock.sightings();
        clock.saw(now, 1e9 / 60);
        clock.saw(now - 16'000'000, 1e9 / 60);
        check(clock.sightings() == sightings && clock.last_seen_ns() == now,
              "duplicate and older presentations cannot move the display clock");
        clock.forget();
        clock.saw(now + 1, 1e9 / 144);
        check(clock.sightings() == 1 && !clock.steady(now + 1), "a display change needs fresh vblank sightings");
        VblankClock lost;
        for (int i = 0; i < 100; ++i) seed = seed * 1103515245 + 12345, lost.saw(uint64_t(i) * 20'000'000 + (seed >> 8) % 16'000'000, 1e9 / 60);
        check(!lost.steady(2'000'000'000), "sightings that don't agree give no clock");
    }

    FrameTimes t;
    check(t.summary().frames == 0 && t.summary().fps == 0, "empty");
    t.add(std::nan(""));
    t.add(0);
    t.add(-1);
    t.add(std::numeric_limits<double>::denorm_min());
    t.add(std::numeric_limits<double>::infinity());
    t.add(std::numeric_limits<double>::max());
    check(t.size() == 0, "invalid frame times cannot poison the summary");

    // 990 frames at 16 ms and 10 at 50 ms: the 1% low is exactly the 50 ms frames.
    for (int i = 0; i < 990; ++i) t.add(16.0);
    for (int i = 0; i < 10; ++i) t.add(50.0);
    auto s = t.summary();
    check(s.frames == 1000, "count");
    check(near(s.average_ms, (990 * 16.0 + 500.0) / 1000.0), "average");
    check(near(s.low1_fps, 20.0), "1% low");
    check(near(s.low01_fps, 20.0), "0.1% low");
    check(near(s.worst_ms, 50.0), "worst");

    // Histories at both ends of the refresh-rate range cover the same playing time.
    t.clear();
    for (int i = 0; i < 800; ++i) t.add(32.0);
    check(t.summary().frames == 625 && near(t.summary().fps, 31.25), "a slow run expires old samples at twenty seconds");
    t.clear();
    t.add(150.0);
    for (int i = 0; i < 4999; ++i) t.add(4.0);
    check(t.summary().frames == 5000 && near(t.summary().worst_ms, 150.0),
          "a fast run keeps every sample ending in the last twenty seconds");
    t.add(4.0);
    s = t.summary();
    check(s.frames == 5000 && near(s.fps, 250.0) && near(s.low01_fps, 250.0) && near(s.worst_ms, 4.0),
          "the stall expires at the same twenty-second boundary at high refresh");
    check(t.recent(3) == std::vector<float>(3, 4.0f), "recent reads the duration-trimmed ring");

    t.clear();
    for (size_t i = 0; i < FrameTimes::kWindow + 4; ++i) t.add(0.5);
    check(t.summary().frames == FrameTimes::kWindow && near(t.summary().fps, 2000.0),
          "unlimited rendering still has a fixed sample cap");
    t.add(0.25);
    t.add(0.75);
    check(t.recent(8) == std::vector<float>{0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.25f, 0.75f},
          "a recent range crossing the ring's end joins both spans in chronological order");

    // One bad frame in a few: the 0.1% low takes at least one frame.
    t.clear();
    for (int i = 0; i < 9; ++i) t.add(10.0);
    t.add(40.0);
    s = t.summary();
    check(near(s.low01_fps, 25.0) && near(s.low1_fps, 25.0), "small sample lows");

    const auto r = t.recent(3);
    check(r.size() == 3 && r[0] == 10.0f && r[2] == 40.0f, "recent, oldest first");
    check(t.recent(100).size() == 10, "recent clamps");
    std::array<float, 3> graph;
    const auto graph_samples = t.recent(graph);
    check(graph_samples.data() == graph.data() && graph_samples.size() == 3 && graph[0] == 10.0f && graph[2] == 40.0f,
          "the graph fills caller-owned storage, oldest first");
    t.clear();
    check(t.recent(graph).empty(), "an empty timing window leaves the graph empty");

    // The sound queue's steering: on target plays at 1x; over plays faster,
    // under slower; never beyond 0.5%.
    using qilin::host::audio_rate_ratio;
    check(near(audio_rate_ratio(40, 40), 1.0), "sound on target");
    check(audio_rate_ratio(80, 40) > 1.0 && near(audio_rate_ratio(80, 40), 1.004), "sound over target");
    check(audio_rate_ratio(0, 40) < 1.0 && near(audio_rate_ratio(0, 40), 0.996), "sound under target");
    check(near(audio_rate_ratio(1000, 40), 1.005) && near(audio_rate_ratio(-1000, 40), 0.995), "sound speed bounded");

    // The sound queue itself (frames of left and right; 40 aimed for, 80 the cap).
    {
        using qilin::host::AudioQueue;
        AudioQueue restart(40, 80);
        std::vector<int16_t> block(140, 7), result(240, -1);
        bool missed = false;
        restart.push(block.data(), 45);
        check(restart.pull(result.data(), 60, missed) == 0 && !missed && restart.size() == 45,
              "audio restarts only once it can fill a normal device request");
        restart.push(block.data(), 15);
        check(restart.pull(result.data(), 60, missed) == 60 && !missed && result[119] == 7,
              "the next complete request plays without underrunning");
        restart.clear();
        restart.push(block.data(), 45);
        check(restart.pull(result.data(), 120, missed) == 45 && missed,
              "a request larger than the cap still plays the available frames");

        AudioQueue wrap(4, 8);
        const int16_t distinct[] = {1,-1,2,-2,3,-3,4,-4,5,-5,6,-6,7,-7,8,-8,9,-9,10,-10,11,-11,12,-12};
        wrap.push(distinct, 8);
        wrap.pull(result.data(), 6, missed);
        wrap.push(distinct + 16, 4);
        check(wrap.pull(result.data(), 6, missed) == 6 &&
              std::equal(result.begin(), result.begin() + 12, distinct + 12),
              "wrapped audio keeps both channels and FIFO order");
        AudioQueue q(40, 80);
        std::vector<int16_t> in(400), out(400);
        for (size_t i = 0; i < in.size(); ++i) in[i] = static_cast<int16_t>(i);
        bool dry = false;
        // Nothing plays until the target's worth has gathered.
        check(q.push(in.data(), 30) == 0 && q.pull(out.data(), 10, dry) == 0 && !dry && !q.playing(), "sound waits for its cushion");
        check(q.push(in.data() + 60, 10) == 0 && q.pull(out.data(), 10, dry) == 10 && !dry && q.playing(), "sound starts at the target");
        check(out[0] == 0 && out[1] == 1 && out[19] == 19 && q.size() == 30, "sound comes out oldest first");
        // Steady: 5 in, 5 out, nothing lost and nothing dry.
        size_t dropped = 0, dries = 0;
        for (int i = 0; i < 1000; ++i) {
            dropped += q.push(in.data(), 5);
            q.pull(out.data(), 5, dry);
            dries += dry;
        }
        check(dropped == 0 && dries == 0 && q.size() == 30, "a steady sound queue keeps its length");
        // The device stops for a while (a dropout): the queue passes the cap once and comes back
        // to the target, instead of staying that much longer.
        dropped = 0;
        for (int i = 0; i < 20; ++i) dropped += q.push(in.data(), 5);
        check(dropped == 90 && q.size() == 40, "sound over the cap is dropped to the target");
        // The game stops for a while: the queue runs dry once, plays nothing until the cushion is
        // back, and a burst that catches up is cut to the target.
        size_t got = 0;
        dries = 0;
        for (int i = 0; i < 20; ++i) got += q.pull(out.data(), 5, dry), dries += dry;
        check(dries == 1 && !q.playing() && q.size() == 0, "the sound queue runs dry once");
        check(q.push(in.data(), 20) == 0 && q.pull(out.data(), 5, dry) == 0 && !dry, "after a gap, the cushion first");
        dropped = 0;
        for (int i = 0; i < 20; ++i) dropped += q.push(in.data(), 5);
        check(q.size() <= 80 && dropped > 0 && q.pull(out.data(), 5, dry) == 5, "a catching-up burst is cut to the target");
        (void)got;
    }

    // The retrace rate for a display (pacing.hpp): the console's own 59.94 Hz unless the display's
    // refresh is a whole multiple of it to within half a percent, when the display's is followed.
    {
        using qilin::host::retrace_rate;
        const auto free_running = [](const qilin::host::RetraceRate& x) { return !x.locked && x.num == 60000 && x.den == 1001; };
        check(near(retrace_rate(0, 0, true, false).hz(), 59.94005994), "no display known: 59.94 Hz by the clock");
        check(free_running(retrace_rate(0, 0, true, false)), "and not locked");
        auto rr = retrace_rate(60000, 1001, true, false);
        check(rr.locked && rr.every == 1 && rr.num == 60000 && rr.den == 1001, "a 59.94 Hz display: one frame a refresh");
        rr = retrace_rate(60, 1, true, false);
        check(rr.locked && rr.every == 1 && near(rr.hz(), 60.0), "a 60 Hz display: followed, a thousandth fast");
        rr = retrace_rate(59951, 1000, true, false);
        check(rr.locked && rr.every == 1 && near(rr.hz(), 59.951), "a display a little off its nominal rate is followed exactly");
        rr = retrace_rate(120000, 1001, true, false);
        check(rr.locked && rr.every == 2 && near(rr.hz(), 59.94005994), "119.88 Hz: every second refresh");
        rr = retrace_rate(120, 1, true, false);
        check(rr.locked && rr.every == 2 && near(rr.hz(), 60.0), "120 Hz: every second refresh");
        rr = retrace_rate(180, 1, true, false);
        check(rr.locked && rr.every == 3, "180 Hz: every third");
        rr = retrace_rate(240, 1, true, false);
        check(rr.locked && rr.every == 4 && near(rr.hz(), 60.0), "240 Hz: every fourth");
        rr = retrace_rate(239760, 1000, true, false);
        check(rr.locked && rr.every == 4 && near(rr.hz(), 59.94), "239.76 Hz: every fourth");
        check(retrace_rate(360, 1, true, false).every == 6 && retrace_rate(480, 1, true, false).every == 8, "360 and 480 Hz");
        // Not multiples: the game keeps its own rate (frames land unevenly; fullscreen looks for a mode that is one).
        for (uint32_t hz : {50u, 72u, 75u, 85u, 90u, 100u, 144u, 165u, 170u, 200u, 250u, 500u})
            check(free_running(retrace_rate(hz, 1, true, false)), "a refresh that isn't a multiple of 59.94 Hz: the console's own rate");
        check(free_running(retrace_rate(59500, 1000, true, false)) && free_running(retrace_rate(60400, 1000, true, false)),
              "more than half a percent off isn't followed (the game's speed would show)");
        check(retrace_rate(59700, 1000, true, false).locked && retrace_rate(60250, 1000, true, false).locked, "within it is");
        check(free_running(retrace_rate(60, 1, false, false)) && free_running(retrace_rate(120, 1, false, false)), "without vsync: the console's own rate");
        check(free_running(retrace_rate(144, 1, true, true)) && free_running(retrace_rate(60, 1, true, true)),
              "a variable-refresh display follows the game: the console's own rate");
        check(free_running(retrace_rate(60, 0, true, false)), "a refresh with no denominator is no refresh");
        using qilin::host::even_refresh;
        check(even_refresh(59.94) && even_refresh(60.0) && even_refresh(119.88) && even_refresh(120.0) && even_refresh(240.0) &&
                  !even_refresh(144.0) && !even_refresh(165.0) && !even_refresh(75.0) && !even_refresh(50.0) && !even_refresh(30.0),
              "the modes fullscreen counts as even");
        using qilin::host::pick_even_mode;
        const double modes[] = {60.0, 50.0, 119.88, 100.0, 144.0};
        check(pick_even_mode(144.0, modes, 5) == 2 && pick_even_mode(60.0, modes, 5) == -1, "fullscreen takes the highest even mode, or stays at the desktop's");
        check(pick_even_mode(60.0, modes, 5, 50.0) == 3 && pick_even_mode(100.0, modes, 5, 50.0) == -1 && pick_even_mode(144.0, modes, 1, 50.0) == -1,
              "a game at 50 Hz: 100 Hz of a display that has it, and none where there is none");
        qilin::host::ModeRate rate;
        check(rate.look(50, false, 1000) > 59 && rate.look(50, false, 3900) > 59 && rate.look(50, false, 4000) == 50, "a 50 Hz game's own rate counts after three seconds");
        check(rate.look(59.94, false, 5000) == 50 && rate.look(50, false, 6000) == 50 && rate.look(50, false, 9000) == 50, "the question at its start switches nothing");
        check(rate.look(50, true, 10000) == 50 && rate.look(50, true, 13000) > 59, "with pictures between the frames: as at 60 Hz");
        check(even_refresh(50.0, 50.0) && even_refresh(100.0, 50.0) && even_refresh(200.0, 50.0) &&
                  !even_refresh(60.0, 50.0) && !even_refresh(120.0, 50.0),
              "PAL fullscreen matches multiples of 50 Hz rather than NTSC modes");
    }

    // When a picture drawn now is seen (pacing.hpp): the first vblank after it.
    {
        using qilin::host::next_vblank;
        const uint64_t p = 8333333;  // 120 Hz
        check(next_vblank(1000, 0, p) == p && next_vblank(p - 1, 0, p) == p && next_vblank(p, 0, p) == 2 * p,
              "the next vblank after now (one at this instant has gone)");
        check(next_vblank(10 * p + 5, 3 * p, p) == 11 * p && next_vblank(100, 3 * p, p) == p, "from any one vblank's time, later or earlier than now");
        check(next_vblank(12345, 999, 0) == 12345, "no period known: now");
    }

    // The surround decoder (audio.hpp): what is alike in both channels is the centre's, what is
    // opposite the rear's (late and band-limited), and left and right pass as they are.
    {
        qilin::host::SurroundDecoder dec;
        dec.set_rate(32000);
        const size_t n = 3200;  // a tenth of a second
        std::vector<int16_t> in(n * 2), out(n * 6);
        const auto tone = [](size_t i) { return static_cast<int16_t>(std::lround(8000.0 * std::sin(2.0 * 3.14159265358979 * 400.0 * double(i) / 32000.0))); };
        const auto peak = [&](size_t channel, size_t from) {
            int most = 0;
            for (size_t i = from; i < n; ++i) most = std::max(most, std::abs(int(out[i * 6 + channel])));
            return most;
        };
        for (size_t i = 0; i < n; ++i) in[2 * i] = in[2 * i + 1] = tone(i);  // the same in both
        dec.decode(in.data(), n, out.data());
        check(out[6 * 100] == in[2 * 100] && out[6 * 100 + 1] == in[2 * 100 + 1], "surround: left and right pass unchanged");
        check(std::abs(peak(2, 0) - 11314) < 40 && peak(4, 0) == 0 && peak(5, 0) == 0 && peak(3, 0) == 0,
              "surround: a sound alike in both is the centre's alone, 3 dB up on either");
        dec.set_rate(32000);
        for (size_t i = 0; i < n; ++i) in[2 * i] = tone(i), in[2 * i + 1] = static_cast<int16_t>(-tone(i));  // opposite
        dec.decode(in.data(), n, out.data());
        check(peak(2, 0) == 0 && peak(4, 640) > 7000 && peak(4, 640) < 8100 && peak(4, 640) == peak(5, 640),
              "surround: a sound opposite in the two is the rear's, in both rear speakers");
        bool silent = true;
        for (size_t i = 0; i < 320; ++i) silent = silent && out[i * 6 + 4] == 0;
        check(silent && out[(320 + 40) * 6 + 4] != 0, "surround: the rear is 10 ms late");
        for (size_t i = 0; i < n; ++i) in[2 * i] = tone(i), in[2 * i + 1] = 0;  // left only
        dec.set_rate(48000);
        dec.decode(in.data(), n, out.data());
        check(peak(0, 0) == 8000 && peak(1, 0) == 0 && peak(2, 0) > 5000 && peak(4, 960) > 3000, "surround: one side alone leaks to centre and rear, as the matrix does");
    }

    {   // A clocked present's wait on a timer that goes off every half millisecond only.
        qilin::host::TimerLead lead;
        double sum = 0, worst = 0;
        int n = 0;
        const auto wait = [](uint64_t until) { return (until + 499'999) / 500'000 * 500'000; };
        for (uint64_t k = 1; k <= 1200; ++k) {
            const uint64_t time = 1'000'000'000 + k * 6'944'444, aim = time - lead.ns(), woke = wait(aim);
            lead.woke(woke - aim);
            if (k > 200) sum += double(woke) - double(time), worst = std::max(worst, std::fabs(double(woke) - double(time))), ++n;
        }
        check(std::fabs(sum / n) < 20e3 && worst < 330e3, "the timer's lateness is learnt and taken off");
        const uint64_t before = lead.ns();
        lead.woke(20'000'000);
        check(lead.ns() == before, "a thread held up says nothing about the timer");
    }

    // When the screen may go off while the game waits (pause_rest.hpp).
    {
        using qilin::host::PauseRest;
        constexpr uint64_t kSecond = 1'000'000'000;
        PauseRest rest;
        check(!rest.may(500 * kSecond, 0, false), "never while the game runs");
        check(!rest.may(600 * kSecond, 0, true) && !rest.may(659 * kSecond, 0, true) && rest.may(660 * kSecond, 0, true), "a minute after the pause began");
        check(!rest.may(661 * kSecond, 661 * kSecond, true) && !rest.may(720 * kSecond, 661 * kSecond, true) && rest.may(721 * kSecond, 661 * kSecond, true),
              "touched: a minute after that");
        check(!rest.may(722 * kSecond, 661 * kSecond, false) && !rest.may(723 * kSecond, 661 * kSecond, true), "a new pause begins a new minute");
    }
    if (failures) return EXIT_FAILURE;
    std::puts("frame_times_test: ok");
    return EXIT_SUCCESS;
}
