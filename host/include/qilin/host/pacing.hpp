// The retrace rate for a display: pure arithmetic, apart from the window so
// it can be tested (host/tests/frame_times_test.cpp).
//
// The console draws 59.94 fields a second (NTSC: 60000/1001). A display
// refreshes at its own rate, by its own crystal: left alone, the two drift,
// and every few seconds a frame is shown twice or not at all. So where the
// display's refresh is a whole multiple of the console's, near enough that
// nobody could tell the speed apart (0.3 Hz in 60: half a percent), the
// retraces are run from the display instead: one frame per refresh, or every
// second, third ... one. Otherwise (75, 144, 165 Hz in a window; no vsync; a
// variable-refresh display, which follows the game by itself) they run free
// at the console's own rate.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace qilin::host {

inline constexpr uint32_t kNtscNum = 60000, kNtscDen = 1001;  // 59.94 Hz

struct RetraceRate {
    uint32_t num = kNtscNum, den = kNtscDen;  // retraces a second
    bool locked = false;                      // run from the display's refresh
    uint32_t every = 0;                       // locked: one frame per this many refreshes
    double hz() const { return double(num) / double(den); }
};

// `refresh_num / refresh_den`: the display's refresh (0: unknown). Locks to
// refreshes of 59.64 to 60.3 Hz and their multiples up to eight (480 Hz).
// `field_hz`: the console's own field rate, 59.94 (NTSC, PAL60) or 50 (a PAL console showing PAL,
// which locks to a 50, 100 or 200 Hz display and is never steered to a 60 Hz one).
inline bool near_field_rate(double each, double field_hz) { return each >= field_hz - 0.3 && each <= field_hz + 0.36; }
inline RetraceRate retrace_rate(uint32_t refresh_num, uint32_t refresh_den, bool vsync, bool variable_refresh, double field_hz = 59.94) {
    RetraceRate r;
    if (!vsync || variable_refresh || refresh_num == 0 || refresh_den == 0) return r;
    const double hz = double(refresh_num) / double(refresh_den);
    for (uint32_t k = 1; k <= 8; ++k) {
        const double each = hz / k;
        if (near_field_rate(each, field_hz)) {
            r.num = refresh_num, r.den = refresh_den * k, r.locked = true, r.every = k;
            return r;
        }
    }
    return r;
}

// Whether a mode's refresh shows the console's frames evenly (fullscreen
// picks such a mode where the desktop's isn't one).
inline bool even_refresh(double hz, double field_hz = 59.94) {
    for (int k = 1; k <= 8; ++k)
        if (near_field_rate(hz / k, field_hz)) return true;
    return false;
}

// The feedback target is at least 3 ms where the refresh has room for it.
// Beyond half a refresh the phase error would wrap to the opposite direction.
inline double vblank_target_slack(double period_ns, double jitter_ns) {
    return std::min(period_ns / 2, std::max(3.0e6, 1.0e6 + 4 * jitter_ns));
}

// When a picture drawn at `now_ns` reaches the screen with vsync: the first
// vblank after it, from the time of any one vblank and the refresh period (the
// display's own clock; main.cpp gives the pictures between two frames their
// phase by it). A period of 0 (not known): now.
inline uint64_t next_vblank(uint64_t now_ns, uint64_t vblank_ns, uint64_t period_ns) {
    if (!period_ns) return now_ns;
    const uint64_t phase = now_ns < vblank_ns ? (vblank_ns - now_ns) % period_ns
                                             : period_ns - (now_ns - vblank_ns) % period_ns;
    const uint64_t wait = phase ? phase : period_ns;
    return now_ns + (wait <= std::numeric_limits<uint64_t>::max() - now_ns
                         ? wait : std::numeric_limits<uint64_t>::max() - now_ns);
}

}  // namespace qilin::host
