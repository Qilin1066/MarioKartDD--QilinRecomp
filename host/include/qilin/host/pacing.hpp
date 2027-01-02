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

// Of a display's modes at the desktop's size (their refresh rates; `count` of them), the one fullscreen takes for even
// frames: the highest that shows the console's evenly. -1: none does, or the desktop's own (`desk_hz`) does already.
inline int pick_even_mode(double desk_hz, const double* modes_hz, int count, double field_hz = 59.94) {
    if (even_refresh(desk_hz, field_hz)) return -1;
    int best = -1;
    for (int i = 0; i < count; ++i)
        if (even_refresh(modes_hz[i], field_hz) && (best < 0 || modes_hz[i] > modes_hz[best])) best = i;
    return best;
}

// The field rate fullscreen's mode is chosen for. The European game runs at 50 Hz or 60, and asks which at its start: a
// new rate counts once it has stood for three seconds, so that the display isn't switched to and fro meanwhile. With
// pictures drawn between the game's frames every refresh has one of its own, and the choice stays 60 Hz's.
class ModeRate {
public:
    double look(double field_hz, bool between, uint64_t now_ms) {
        const double wanted = between || field_hz > 55 ? 59.94 : 50.0;
        if (wanted != asked_) asked_ = wanted, since_ = now_ms;
        if (now_ms - since_ >= 3000) taken_ = asked_;
        return taken_;
    }

private:
    double asked_ = 59.94, taken_ = 59.94;
    uint64_t since_ = 0;
};

// The feedback target is at least `least_ns` (VblankMargin's) where the refresh has room for it.
// Beyond half a refresh the phase error would wrap to the opposite direction.
inline double vblank_target_slack(double period_ns, double jitter_ns, double least_ns = 3.0e6) {
    return std::min(period_ns / 2, std::max(least_ns, 1.0e6 + 4 * jitter_ns));
}

// The least time a picture is ready before its vblank, by what this machine and display need of
// it: 2 ms, half a millisecond more for each vblank just missed (4 at most), and back by a quarter
// after a minute without one.
class VblankMargin {
public:
    static constexpr double kLeast = 2.0e6, kMost = 4.0e6;
    void shown(bool just_missed) {
        if (just_missed) least_ = std::min(kMost, least_ + 0.5e6), well_ = 0;
        else if (++well_ >= 3600) least_ = std::max(kLeast, least_ - 0.25e6), well_ = 0;
    }
    double least_ns() const { return least_; }

private:
    double least_ = kLeast;
    unsigned well_ = 0;
};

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

// The display's vblanks, worked out from when pictures were seen to reach the screen: for the systems that
// don't say when one is (all but Windows). Each sighting comes at its vblank or up to a millisecond later (the
// thread that waited for it wakes when it can), so an early one moves the clock more than a late one; the period
// is the display mode's, corrected by the sightings over the time between them.
class VblankClock {
public:
    void forget() { count_ = 0; }
    // A picture was seen at `seen_ns` on a display that refreshes every `refresh_ns` by its mode.
    void saw(uint64_t seen_ns, double refresh_ns) {
        if (!(refresh_ns > 1e6 && refresh_ns < 1e8)) return;
        if (count_ == 0 || std::fabs(refresh_ns - nominal_) > refresh_ns * 1e-3 ||
            (seen_ns > last_ && seen_ns - last_ > 5'000'000'000)) {
            nominal_ = period_ = refresh_ns, at_ = last_ = seen_ns, count_ = 1, off_ = 0;
            return;
        }
        if (seen_ns <= last_) return;  // repeated or older presentation history isn't a new sighting
        const double since = double(int64_t(seen_ns - at_)), refreshes = std::round(since / period_);
        const double error = since - refreshes * period_;  // how much later than expected
        last_ = seen_ns;
        off_ += (std::fabs(error) - off_) / 8;
        if (refreshes >= 1) {
            // (Half a percent at most: a mode's rate is right to far less.)
            period_ = std::clamp(period_ + error / refreshes / 16, nominal_ * 0.995, nominal_ * 1.005);
            at_ = uint64_t(int64_t(at_) + std::llround(refreshes * period_));
        }
        at_ = uint64_t(int64_t(at_) + std::llround(error * (error < 0 ? 0.5 : count_ < 8 ? 0.25 : 0.0625)));
        if (count_ < 1000) ++count_;
    }
    // Whether the sightings agree (within a tenth of a refresh, a millisecond at most) and are recent.
    bool steady(uint64_t now_ns) const {
        return count_ >= 8 && off_ < std::min(1e6, period_ / 10) && (now_ns < last_ || now_ns - last_ < 5'000'000'000);
    }
    uint64_t vblank_ns() const { return at_; }  // one of them
    uint64_t period_ns() const { return uint64_t(period_); }
    uint64_t last_seen_ns() const { return last_; }
    unsigned sightings() const { return count_; }

private:
    double nominal_ = 0, period_ = 0, off_ = 0;  // off_: the usual error
    uint64_t at_ = 0, last_ = 0;
    unsigned count_ = 0;
};

}  // namespace qilin::host
