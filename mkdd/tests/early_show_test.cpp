// When a frame of the game's own rate is shown (early_show.hpp).
#include <algorithm>
#include <cstdint>
#include <cstdio>

#include "early_show.hpp"

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}
constexpr uint64_t kTick = 16'683'333, kMs = 1'000'000;
}  // namespace

int main() {
    using mkdd::EarlyShow;
    {
        EarlyShow e;
        check(!e.already_shown(7), "a frame that hasn't reached the display can still be presented");
        e.due(100 * kMs, 105 * kMs, kTick, true);
        check(!e.already_shown(7), "scheduling a frame does not count as displaying it");
        e.shown(105 * kMs, 7);
        check(e.already_shown(7) && !e.already_shown(8), "only the presented frame can suppress its next retrace");
        e.shown(122 * kMs);
        check(!e.already_shown(7), "a CPU-drawn screen invalidates the last GPU frame identity");
        check(mkdd::use_newer_xfb(1, 2, false, false, true) &&
                  !mkdd::use_newer_xfb(1, 2, true, false, true) && !mkdd::use_newer_xfb(1, 2, false, true, true) &&
                  !mkdd::use_newer_xfb(1, 2, false, false, false) && !mkdd::use_newer_xfb(0, 2, false, false, true),
              "VI's black screen or CPU copy is never replaced with a stale or missing GPU picture");
    }
    {
        EarlyShow e;
        const uint64_t at = e.due(100 * kMs, 105 * kMs, kTick, true);
        check(at == 105 * kMs, "the first frame is shown when it is ready");
    }
    {  // frames ready 4 to 7 ms into their passes
        EarlyShow e;
        uint64_t start = 100 * kMs, last = 0, closest = ~0ull, furthest = 0;
        bool before_ready = false;
        for (unsigned i = 0; i < 600; ++i, start += kTick) {
            const uint64_t ready = start + 4 * kMs + (i * 7919 % 31) * 100'000;
            const uint64_t at = e.due(start, ready, kTick, true);
            before_ready = before_ready || at < ready;
            if (i > 60) closest = std::min(closest, at - last), furthest = std::max(furthest, at - last);
            e.shown(at), last = at;
        }
        check(!before_ready, "no frame is shown before it is ready");
        check(closest > kTick - 1 * kMs && furthest < kTick + 1 * kMs, "uneven frames are shown evenly");
        check(e.distance_ns() < 7.5e6, "and no later than the slowest of them");
    }
    {  // one frame 5 ms over its pass, then as before
        EarlyShow e;
        uint64_t start = 100 * kMs, last = 0, closest = ~0ull;
        double after = 0;
        for (unsigned i = 0; i < 1200; ++i, start += kTick) {
            const uint64_t ready = start + (i == 100 ? kTick + 5 * kMs : 5 * kMs);
            const uint64_t at = e.due(start, ready, kTick, true);
            if (last) closest = std::min(closest, at - last);
            if (i == 101) after = e.distance_ns();
            e.shown(at), last = at;
        }
        check(closest >= uint64_t(double(kTick) * (1 - EarlyShow::kSlide)) - 1, "no two frames come closer together than the slide allows");
        check(after > 21e6 && e.distance_ns() < 5.1e6, "a late frame's distance is kept, then wears off");
    }
    {  // the same without vsync: no frame after it is held past its retrace
        EarlyShow e;
        uint64_t start = 100 * kMs, worst = 0;
        for (unsigned i = 0; i < 200; ++i, start += kTick) {
            const uint64_t at = e.due(start, start + (i == 100 ? kTick + 5 * kMs : 5 * kMs), kTick, false);
            if (i > 100) worst = std::max(worst, at - start);
            e.shown(at);
        }
        check(worst <= kTick, "without vsync a late frame holds none after it past its retrace");
    }
    for (const bool queued : {false, true}) {  // one pass of three retraces, its frame late (a race begins), then as before
        EarlyShow e;
        uint64_t start = 100 * kMs, last = 0, closest = ~0ull, wait = 0;
        for (unsigned i = 0; i < 200; ++i, start += i == 101 ? 3 * kTick : kTick) {
            const uint64_t ready = start + (i == 100 ? 45 : 5) * kMs, at = e.due(start, ready, kTick, queued);
            if (last) closest = std::min(closest, at - last);
            if (i == 101) wait = at - last;
            e.shown(at), last = at;
        }
        check(wait < 2 * kTick && closest >= uint64_t(double(kTick) * (1 - EarlyShow::kSlide)) - 1,
              queued ? "after one long pass the next frame isn't held for as long again" : "nor without vsync");
    }
    {  // a stall, with the last picture shown again near its end
        EarlyShow e;
        e.shown(e.due(100 * kMs, 105 * kMs, kTick, true));
        e.shown(400 * kMs);
        check(e.due(390 * kMs, 402 * kMs, kTick, true) >= 400 * kMs + kTick - 1, "after a repeated picture the next waits its tick");
        check(e.due(900 * kMs, 915 * kMs, kTick, true) == 915 * kMs, "after a stall the next is shown at once");
    }
    {  // half the rate (four players)
        EarlyShow e;
        uint64_t start = 100 * kMs, at = 0;
        for (unsigned i = 0; i < 400; ++i, start += 2 * kTick) e.shown(at = e.due(start, start + 18 * kMs, kTick, true));
        check(at == start - 2 * kTick + 18 * kMs, "frames that take two retraces are shown when they are ready too");
    }
    {
        EarlyShow e;
        check(!e.again() && !e.again() && !e.again() && e.again() && !e.again(), "the last picture is shown again every fourth retrace without a new one");
        e.shown(1);
        check(!e.again() && !e.again() && !e.again() && e.again(), "counted from the last picture");
    }
    {  // the copy foretold and the one that came
        mkdd::gx::Copy told{};
        told.src[2] = 640, told.src[3] = 448, told.dest = 0x00F84580, told.dest_width = 640, told.dest_height = 448;
        told.gamma = 1.0f, told.filter[1] = 64, told.clear = told.clear_color = told.clear_alpha = told.clear_depth = true;
        mkdd::gx::Copy came = told;
        check(mkdd::same_picture(came, told) && mkdd::same_copy(came, told), "a copy as foretold");
        came.clear_rgba[0] = 231, came.clear_z = 5, came.clear_depth = false;
        check(mkdd::same_picture(came, told) && !mkdd::same_copy(came, told), "another clear colour is the same picture: not shown again");
        unsigned seen = 0;
        const auto other = [&](auto change) {
            mkdd::gx::Copy c = told;
            change(c);
            seen += !mkdd::same_picture(c, told) && !mkdd::same_copy(c, told);
        };
        other([](auto& c) { c.src[1] = 2; }), other([](auto& c) { c.dest = 0x010095A0; }), other([](auto& c) { c.dest_width = 608; });
        other([](auto& c) { c.dest_height = 480; }), other([](auto& c) { c.half_scale = true; }), other([](auto& c) { c.from_depth = true; });
        other([](auto& c) { c.efb_alpha = true; }), other([](auto& c) { c.gamma = 1.7f; }), other([](auto& c) { c.filter[2] = 4; });
        other([](auto& c) { c.clamp_top = true; }), other([](auto& c) { c.clamp_bottom = true; });
        check(seen == 11, "any other difference is another picture: shown again");
    }
    return failures ? 1 : 0;
}
