// What is chosen for a weak phone: the steps its GPU's load takes back and gives again
// (gpu_load.hpp), which cores the game's threads and the background ones run on (priority.hpp), and
// which GPUs start as low-end ones and the refresh asked of a phone's display (phone.hpp).
#include "gpu_load.hpp"
#include "pad_battery.hpp"
#include "phone.hpp"
#include "picture_rate.hpp"
#include "picture_skip.hpp"
#include "priority.hpp"
#include "start_care.hpp"
#include "qilin/host/rumble.hpp"

#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++g_failures;
}
using mkdd::GpuLoad;
using Change = GpuLoad::Change;
// `n` seconds alike: the first change, and how many seconds it took.
Change run(GpuLoad& g, unsigned n, unsigned frames, double gpu_ms, bool between, bool wide, unsigned* took = nullptr, double hz = 60) {
    for (unsigned i = 1; i <= n; ++i) {
        GpuLoad::Second s;
        s.frames = frames, s.gpu_ms = gpu_ms, s.field_hz = 60, s.picture_hz = hz;
        s.between = between && !g.between_off(), s.wide = wide;
        if (const Change c = g.second(s); c != Change::none) {
            if (took) *took = i;
            return c;
        }
    }
    return Change::none;
}
}  // namespace

// Starts that showed no picture: the next goes without what a driver may fail with, and the count begins anew with another
// version, a start that worked, or a file that can't be read.
static void start_care_test() {
    using mkdd::StartCare;
    const StartCare fresh("", "1.0");
    check(!fresh.careful() && !StartCare(fresh.shown(), "1.0").careful() && !StartCare(fresh.left(), "1.0").careful(), "starts: one that worked, or was left, changes nothing");
    const StartCare second(fresh.begun(), "1.0");
    check(second.careful() && second.failed() == 1, "starts: after one without a picture, with care");
    check(!StartCare(fresh.begun(), "1.1").careful(), "starts: another version begins anew");
    const StartCare again(second.shown(), "1.0");
    check(!again.careful(), "starts: helped once, all is tried again");
    const StartCare helped(StartCare(again.begun(), "1.0").shown(), "1.0");
    check(helped.careful() && StartCare(helped.shown(), "1.0").careful() && helped.failed() == 0, "starts: helped twice, it stays with care");
    std::string kept;
    int careful = 0;
    for (int i = 0; i < 7; ++i) {
        const StartCare s(kept, "1.0");
        careful += s.careful() ? 1 << i : 0, kept = s.begun();
    }
    check(careful == 0b0110110, "starts: none works: each third has everything again");
    bool sound = true;
    for (const char* text : {"1.0", "1.0\n", "1.0\nx", "1.0\n3", "1.0\n3 ", "1.0\n-1 2\n", "\n9 9\n", "1.0\n99999999999 1\n"}) sound = sound && !StartCare(text, "1.0").careful();
    check(sound, "starts: a file that can't be read counts for nothing");
}

int main() {
    start_care_test();
    {   // Which frame rate is drawn, by each reason not to draw what was asked.
        using mkdd::FrameRate;
        using mkdd::rate_drawn;
        check(rate_drawn(FrameRate::display, 120, 144, 59.94, {}) == FrameRate::display && rate_drawn(FrameRate::unlimited, 120, 60, 59.94, {}) == FrameRate::unlimited &&
                  rate_drawn(FrameRate::custom, 90, 144, 59.94, {}) == FrameRate::custom, "with no reason against it the rate asked for is drawn");
        mkdd::RateLimits hidden, saver, load, saving, hot, half;
        hidden.hidden = saver.saver = load.between_off = saving.saving = hot.hot = true, half.share = 2;
        bool none_between = true;
        for (const auto* l : {&hidden, &saver, &load, &saving})
            for (const FrameRate r : {FrameRate::display, FrameRate::unlimited, FrameRate::custom}) none_between = none_between && rate_drawn(r, 120, 144, 59.94, *l) == FrameRate::original;
        check(none_between, "minimised, on the battery saver, on a GPU that can't or in a phone's battery mode: the game's own pictures only");
        check(rate_drawn(FrameRate::display, 120, 120, 59.94, hot) == FrameRate::original && rate_drawn(FrameRate::custom, 90, 120, 59.94, hot) == FrameRate::custom, "a hot phone gives up many pictures, not few");
        check(rate_drawn(FrameRate::display, 120, 240, 59.94, half) == FrameRate::custom && rate_drawn(FrameRate::original, 120, 240, 59.94, half) == FrameRate::original, "half the display's refreshes: by the clock");
        check(mkdd::battery_saver_on(true, 1) && !mkdd::battery_saver_on(true, 0) && !mkdd::battery_saver_on(false, 1), "the battery saver is Windows' own flag, and nothing else");
    }
    {   // The rumble's strength: everybody's and the player's own.
        using qilin::host::rumble_level;
        check(rumble_level(true, 100, 100) == 65535 && rumble_level(true, 100, 50) == 32767 && rumble_level(true, 50, 50) == 16383, "a player's own rumble is a part of everybody's");
        check(rumble_level(true, 100, 0) == 0 && rumble_level(true, 0, 100) == 0 && rumble_level(false, 100, 100) == 0 && rumble_level(true, 300, 100) == 65535, "none of either is none, and no more than all");
    }
    {   // The game's own pictures, when nothing else is left to give up.
        GpuLoad g;
        const auto second = [&](unsigned frames, unsigned left_out, double gpu_ms, bool may) {
            GpuLoad::Second s;
            s.frames = frames, s.left_out = left_out, s.gpu_ms = gpu_ms, s.can_leave_out = may;
            return g.second(s);
        };
        Change c = Change::none;
        for (int i = 0; i < 60; ++i) c = second(35, 0, 28.0, false);
        check(c == Change::none && !g.leaving_out(), "pictures aren't left out where the player wants each drawn");
        unsigned took = 0;
        while ((c = second(35, 0, 28.0, true)) == Change::none && ++took < 60) {}
        check(c == Change::leave_out && g.leaving_out() && took <= 10, "with nothing else to give up, pictures are left out");
        for (int i = 0; i < 600; ++i) c = second(60, 25, 28.0, true);
        check(c == Change::none && g.leaving_out(), "the game on time so, nothing changes");
        g.reset();
        check(!g.leaving_out(), "a setting chosen starts afresh there too");
        g.start_given_up(false);
        check(g.leaving_out(), "a low-end GPU starts so");
    }
    {
        mkdd::PadBattery b;
        check(!b.look(0, 5, true) && !b.look(7, -1, true) && !b.look(7, 40, true) && !b.look(7, 8, false), "no word of a controller that is gone, doesn't say, has enough or is charging");
        check(b.look(7, 10, true) && !b.look(7, 9, true) && !b.look(7, 11, true), "a battery nearly empty is said once");
        check(!b.look(7, 30, true) && b.look(7, 10, true) && b.look(8, 5, true), "again after charging, and for another controller");
    }
    {
        mkdd::PictureSkip s;
        check(!s.leave_out(false, 3) && !s.leave_out(true, 0) && s.leave_out(true, 1), "a picture is left out only where allowed, and with a newer one waiting");
        for (unsigned i = 0; i < mkdd::PictureSkip::kMostInRow; ++i) s.left_out();
        check(!s.leave_out(true, 3), "no more than so many in a row");
        s.drawn();
        check(s.leave_out(true, 1), "after one drawn, again");
    }
    {
        mkdd::CopyPatience p;
        check(!p.second(false, 500, 900) && !p.second(true, 50, 900) && !p.second(true, 300, 900) && p.waiting(), "waits that cost nothing are kept");
        check(p.second(true, 300, 900) && !p.waiting(), "a late game that waits for the GPU two seconds running takes the last answer");
        bool changed = false;
        for (int i = 0; i < 59; ++i) changed = p.second(false, 0, 400) || changed;
        check(!changed && p.second(false, 0, 400) && p.waiting(), "a minute with room: waited for again");
        p.second(true, 300, 900), p.second(true, 300, 900);
        for (int i = 0; i < 600; ++i) p.second(false, 0, 400);
        check(!p.waiting(), "once only");
        p.reset();
        for (int i = 0; i < 60; ++i) p.second(true, 300, 300);
        check(p.waiting(), "a race that runs at 30 on a GPU with time to spare goes on waiting");
    }
    {
        GpuLoad g;
        check(run(g, 600, 60, 15.0, true, true) == Change::none, "a GPU that keeps up loses nothing");
        check(run(g, 600, 40, 9.0, true, true) == Change::none, "a game slowed by the processor loses no picture");
        check(run(g, 600, 30, 20.0, true, true) == Change::none, "a race of four, which runs at 30, loses nothing on a GPU that manages 30");
        check(run(g, 600, 0, 0.0, true, true) == Change::none, "a second without a frame (a load, a pause) counts for nothing");
        check(run(g, 9, 35, 25.0, true, true) == Change::none, "a short slow stretch changes nothing");
    }
    {
        GpuLoad g;
        unsigned took = 0;
        check(run(g, 60, 35, 25.0, true, true, &took) == Change::drop_between && took == 10 && !g.columns_off(), "first the pictures between frames, after ten seconds");
        check(run(g, 60, 35, 25.0, true, true, &took) == Change::drop_columns && took == 10, "then the doubled columns");
        check(run(g, 600, 35, 25.0, true, true) == Change::none, "then there is nothing more to give up");
        check(run(g, 600, 60, 8.0, true, true) == Change::none, "no taking back what would only just fit");
        check(run(g, 60, 60, 5.0, true, true, &took, 120) == Change::restore_columns && took == 30, "with room, the columns first");
        check(run(g, 60, 60, 5.0, true, true, &took, 120) == Change::restore_between && !g.between_off(), "then the pictures between frames");
        run(g, 60, 35, 25.0, true, true), run(g, 60, 35, 25.0, true, true);
        check(g.between_off() && g.columns_off() && run(g, 600, 60, 3.0, true, true) == Change::none, "given up again, they stay so: no switching to and fro");
        g.reset();
        check(!g.between_off() && !g.columns_off(), "a setting chosen starts afresh");
    }
    {
        GpuLoad g;
        g.start_given_up(true);
        unsigned took = 0;
        check(run(g, 60, 60, 8.0, true, false, &took, 80) == Change::restore_between &&
                  took == 30 && g.columns_off() && !g.between_off(),
              "a 4:3 picture can take back interpolation without reserving time for wide columns");
        g.reset();
        g.start_given_up(true);
        check(run(g, 29, 60, 6.0, true, false, nullptr, 80) == Change::none &&
                  run(g, 60, 60, 6.0, true, true, &took, 80) == Change::restore_columns && took == 30,
              "time with room for interpolation does not count toward restoring widescreen columns");
    }
    {   // Pictures between by their cost: a frame of 8 ms and pictures of 4 ms on a 240 Hz display (20 ms for a tick of 16.7).
        GpuLoad g;
        double own = 8;
        const auto play = [&](unsigned n, unsigned* took = nullptr) {
            for (unsigned i = 1; i <= n; ++i) {
                GpuLoad::Second s;
                const double asked = 240.0 / g.share() / 60 - 1, fit = std::min(asked, (16.6 - own) / 4);
                s.frames = 60, s.picture_hz = 240, s.between = !g.between_off(), s.picture_ms = 4;
                s.gpu_ms = s.between ? own + fit * 4 : own, s.pictures = s.between ? unsigned(60 * (1 + fit)) : 60;
                if (const Change c = g.second(s); c != Change::none) {
                    if (took) *took = i;
                    return c;
                }
            }
            return Change::none;
        };
        unsigned took = 0;
        check(play(60, &took) == Change::fewer_between && took == GpuLoad::kRaggedSeconds && g.share() == 2, "pictures that come when they are done: every second refresh, evenly");
        check(play(600) == Change::none && !g.between_off(), "which fits, and stays");
        own = 1;
        check(play(60) == Change::none, "all of them are not tried where they wouldn't fit with room to spare");
        own = 0.3;
        check(play(60, &took) == Change::more_between && took == 30 && g.share() == 1, "with that room, all again");
        own = 8;
        check(play(60) == Change::fewer_between && g.share() == 2, "too much again");
        own = 0.3;
        check(play(600) == Change::none, "it stays so");
        own = 14;
        check(play(60) == Change::drop_between && g.between_off(), "a frame that leaves no room for any: none");
        g.reset();
        check(g.share() == 1, "a setting chosen starts afresh here too");
    }
    {   // A weak processor: the thread that draws has 9 ms for a frame and 6 for a picture between, on a 120 Hz display.
        const auto play = [](GpuLoad& g, unsigned n, unsigned frames, double draw, double picture, double hz, unsigned* took = nullptr) {
            for (unsigned i = 1; i <= n; ++i) {
                GpuLoad::Second s;
                s.frames = frames, s.gpu_ms = 3, s.picture_hz = hz, s.picture_ms = 1, s.draw_ms = draw, s.picture_draw_ms = picture;
                s.between = !g.between_off(), s.pictures = s.between ? unsigned(hz / g.share()) : frames;
                if (const Change c = g.second(s); c != Change::none) {
                    if (took) *took = i;
                    return c;
                }
            }
            return Change::none;
        };
        GpuLoad g, quick, on_time, four;
        unsigned took = 0;
        check(play(g, 60, 52, 9.0, 6.0, 120, &took) == Change::drop_between && took == GpuLoad::kSlowSeconds && g.between_off(), "a processor too slow for both: the game's own pictures, after ten seconds");
        check(play(g, 600, 60, 9.0, 6.0, 120) == Change::none && g.between_off(), "and not to and fro");
        check(play(quick, 60, 45, 5.0, 3.5, 240) == Change::fewer_between && quick.share() == 2, "as many as it has time for");
        check(play(on_time, 600, 60, 9.0, 6.0, 120) == Change::none, "none given up while the game is on time");
        check(play(four, 600, 30, 9.0, 6.0, 120) == Change::none, "nor in a race that runs at 30, where there is time for them");
        check(play(four, 600, 40, 20.0, 1.0, 60) == Change::none, "nor where they cost next to nothing");
    }
    {   // Unlimited: the GPU always at work, 90 pictures a second from it.
        const auto play = [](GpuLoad& g, unsigned n, unsigned frames, double gpu_ms, unsigned pictures, bool unlimited, bool early) {
            for (unsigned i = 1; i <= n; ++i) {
                GpuLoad::Second s;
                s.frames = frames, s.gpu_ms = gpu_ms, s.picture_hz = 120, s.picture_ms = 5, s.pictures = pictures;
                s.between = !g.between_off(), s.unlimited = unlimited, s.early = early;
                if (const Change c = g.second(s); c != Change::none) return c;
            }
            return Change::none;
        };
        GpuLoad g, early, asked;
        check(play(g, 600, 60, 16.5, 90, true, false) == Change::none && !g.between_off(), "unlimited pictures on a GPU always at work are kept while the game is on time");
        check(play(early, 600, 60, 16.5, 90, true, true) == Change::none, "early too");
        check(play(asked, 60, 60, 16.5, 90, false, false) == Change::drop_between, "as many missing of a rate asked for are not");
        check(play(g, 600, 30, 33.0, 180, true, false) == Change::none, "nor in a race of four, which runs at 30, where a frame of 8 ms leaves room for them");
        check(play(g, 60, 40, 24.0, 60, true, false) == Change::drop_between, "unlimited ones are given up when the game is late");
    }
    {
        GpuLoad g;
        check(run(g, 60, 35, 25.0, false, false) == Change::none, "a 4:3 picture at the game's rate has nothing to give up");
    }
    {   // The resolution, on auto: a GPU that takes 30 ms for 4x.
        GpuLoad g;
        const auto play = [&g](unsigned n, double at_4x, unsigned* took = nullptr) {
            for (unsigned i = 1; i <= n; ++i) {
                const unsigned k = g.scale_for(4);
                GpuLoad::Second s;
                s.gpu_ms = at_4x * k * k / 16, s.scale = 4;
                s.frames = s.gpu_ms > 16.6 ? unsigned(1000 / s.gpu_ms) : 60;
                if (const Change c = g.second(s); c != Change::none) {
                    if (took) *took = i;
                    return c;
                }
            }
            return Change::none;
        };
        unsigned took = 0;
        check(play(60, 30, &took) == Change::lower_scale && took == 10 && g.scale_for(4) == 2 && g.scale_for(1) == 1, "too much at 4x: at once the size that fits (2x), not a step at a time");
        check(play(600, 30) == Change::none, "and it stays: 3x would only just fit");
        check(play(60, 12) == Change::raise_scale && g.scale_for(4) == 3 && play(60, 12) == Change::raise_scale && g.scale_for(4) == 4, "a lighter load: back up, a step at a time");
        check(play(60, 24) == Change::lower_scale && g.scale_for(4) == 2, "too much again");
        check(play(600, 12) == Change::raise_scale && g.scale_for(4) == 3 && play(600, 12) == Change::none, "a size that was too much twice stays given up");
        g.reset();
        g.start_at(1);
        check(g.scale_for(4) == 1 && play(60, 30) == Change::raise_scale && g.scale_for(4) == 2 && play(600, 30) == Change::none, "a small device starts low, and is raised to what fits and no further");
    }
    {   // Early, asked for: before frames are late, and in three seconds once they are.
        const auto play = [](GpuLoad& g, unsigned n, double at_3x, bool early, unsigned& took) {
            for (unsigned i = 1; i <= n; ++i) {
                const unsigned k = g.scale_for(3);
                GpuLoad::Second s;
                s.gpu_ms = at_3x * k * k / 9, s.scale = 3, s.early = early;
                s.frames = s.gpu_ms > 16.6 ? unsigned(1000 / s.gpu_ms) : 60;
                if (const Change c = g.second(s); c != Change::none) return took = i, c;
            }
            return Change::none;
        };
        GpuLoad g, h, full, late;
        unsigned took = 0;
        check(play(full, 600, 16.0, false, took) == Change::none, "a GPU full but in time: left alone by default");
        check(play(g, 60, 16.0, true, took) == Change::lower_scale && took == 3 && g.scale_for(3) == 2, "early: lowered before a frame is late");
        check(play(h, 60, 14.0, true, took) == Change::none, "early: a GPU with a tenth to spare keeps its resolution");
        check(play(late, 60, 25.0, true, took) == Change::lower_scale && took == 3, "early: three seconds of late frames, not ten");
        check(play(g, 600, 16.0, true, took) == Change::none, "early: and not raised again to what was too much");
    }
    {   // Shaders that only save the GPU work: compiled where it has much to do, once, and not for one busy second.
        const auto after = [](std::initializer_list<unsigned> ms, unsigned& told) {  // the GPU's ms in each second, sixty frames
            mkdd::GpuBusy b;
            uint64_t gpu = 5'000'000, now = 1'000'000;
            for (const unsigned m : ms)
                for (unsigned i = 0; i < 60; ++i) told += b.add(gpu += m * 1'000'000ull / 60, now += 16'700'000);
            return b.busy();
        };
        unsigned told = 0;
        check(!after({50, 60, 400, 450, 400, 50, 60, 70}, told) && !told, "a GPU with room: no shorter shaders");
        check(!after({50, 950, 50, 50, 950, 50, 50}, told) && !told, "nor for a busy second here and there");
        check(after({50, 700, 700, 700, 700, 50, 50}, told) && told == 1, "a GPU with much to do: asked for, once");
    }
    {
        GpuLoad g;
        g.start_given_up(false);
        check(g.between_off() && !g.columns_off(), "a low-end GPU at a render resolution of its own keeps its columns");
        g.start_given_up(true);
        check(g.between_off() && g.columns_off(), "a low-end GPU starts with both given up");
        check(run(g, 600, 60, 0.0, true, true) == Change::none && g.columns_off(), "and keeps them so where its GPU can't be timed");
        unsigned took = 0;
        check(run(g, 60, 60, 5.0, true, true, &took, 120) == Change::restore_columns && took == 30, "but takes the columns back when its times show room");
        g.reset();
        check(!g.between_off() && !g.columns_off(), "a setting chosen starts afresh");
    }
    constexpr uint64_t kGiB = uint64_t{1} << 30;
    static_assert(mkdd::low_end_gpu("Mali-G52", 8 * kGiB), "Redmi 14C's GPU (Vulkan's name)");
    static_assert(mkdd::low_end_gpu("Mali-G52 MC2", 0) && mkdd::low_end_gpu("Mali-G57 MC2", 0) && mkdd::low_end_gpu("Mali-G31 MP2", 0), "Bifrost's small Malis");
    static_assert(mkdd::low_end_gpu("ARM Mali G52", 0) && mkdd::low_end_gpu("Mali T860", 0), "driver names with a space identify the same models");
    static_assert(!mkdd::low_end_gpu("Mali-G510 MC6", 0) && !mkdd::low_end_gpu("Mali-G520 MC6", 0), "a longer model number is not a Bifrost model prefix");
    static_assert(mkdd::low_end_gpu("Mali-G68 MP2", 0) && !mkdd::low_end_gpu("Mali-G68 MP4", 0), "the MP suffix also gives a Mali's core count");
    static_assert(mkdd::low_end_gpu("Mali-G68 MC2", 0) && !mkdd::low_end_gpu("Mali-G68 MC4", 0) && !mkdd::low_end_gpu("Mali-G76 MC10", 0), "a Mali by its cores");
    static_assert(!mkdd::low_end_gpu("Mali-G710", 0) && !mkdd::low_end_gpu("Mali-G615 MC6", 0) && !mkdd::low_end_gpu("Immortalis-G720", 0), "the faster Malis");
    static_assert(mkdd::low_end_gpu("Adreno (TM) 610", 0) && mkdd::low_end_gpu("Adreno (TM) 506", 0) && mkdd::low_end_gpu("Adreno (TM) 702", 0), "small Adrenos");
    static_assert(!mkdd::low_end_gpu("Adreno (TM) 618", 0) && !mkdd::low_end_gpu("Adreno (TM) 740", 0) && !mkdd::low_end_gpu("Adreno (TM) 710", 0), "the others");
    static_assert(mkdd::low_end_gpu("PowerVR Rogue GE8320", 0) && mkdd::low_end_gpu("PowerVR B-Series BXM-8-256", 0), "PowerVR");
    static_assert(mkdd::low_end_gpu("Adreno (TM) 740", 4 * kGiB) && !mkdd::low_end_gpu("Adreno (TM) 740", 6 * kGiB), "a phone with 4 GB of memory");
    static_assert(!mkdd::low_end_gpu("NVIDIA GeForce RTX 4070", 0) && !mkdd::low_end_gpu("AMD Radeon RX 6600", 0) &&
                  !mkdd::low_end_gpu("Intel(R) UHD Graphics 620", 0) && !mkdd::low_end_gpu("Samsung Xclipse 940", 0), "no desktop GPU, nor Samsung's");
    check(true, "low-end GPUs (checked as the test compiled)");
    const std::vector<unsigned long> redmi{1700000, 1700000, 1700000, 1700000, 1700000, 1700000, 2000000, 2000000};
    check(mkdd::faster_cores(redmi) == 0xC0 && mkdd::slower_cores(redmi) == 0x3F, "six slow cores and two fast (Helio G81)");
    const std::vector<unsigned long> three{1800000, 1800000, 1800000, 1800000, 2400000, 2400000, 2400000, 3000000};
    check(mkdd::faster_cores(three) == 0xF0 && mkdd::slower_cores(three) == 0x7F, "three kinds of core: the game on all but the slowest");
    const std::vector<unsigned long> alike(4, 1500000), one{1500000, 1500000, 1500000, 2000000}, unknown{0, 0, 2000000, 2000000};
    check(mkdd::faster_cores(alike) == 0 && mkdd::slower_cores(alike) == 0, "cores all alike: left alone");
    check(mkdd::faster_cores(one) == 0, "a single fast core isn't made to hold the game's threads");
    check(mkdd::faster_cores(unknown) == 0 && mkdd::faster_cores({}) == 0, "clocks that can't be read: left alone");
    std::puts(g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
