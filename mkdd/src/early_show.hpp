// When a frame is shown at the game's own rate (main.cpp): as soon as it is drawn and what the
// game will copy to the frame buffer is certain (recorder.hpp's certain_frame), rather than at
// the retrace after which the game makes that copy. Arithmetic alone, so that it can be tested
// (mkdd/tests/early_show_test.cpp).
//
// A pass of the game starts at a retrace and its frame is ready some milliseconds later, one
// frame sooner than another. Shown the moment each is ready they would come unevenly, and on a
// display that shows one a refresh two could fall into one refresh, the second then waiting (and
// every one after it). So each is shown the same time after its pass's start: the longest it has
// taken lately. A frame later than that is shown when it is ready, and the ones after it keep its
// distance; the distance then shrinks slowly, by less than the retraces can be steered
// (steer_to_vblank), so no two frames come closer together than the game's own.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "gx.hpp"

namespace mkdd {

// Whether two copies make the same picture in the same frame buffer: all but what they clear in the EFB afterwards.
inline bool same_picture(const gx::Copy& a, const gx::Copy& b) {
    return std::memcmp(a.src, b.src, sizeof a.src) == 0 && a.dest == b.dest && a.dest_width == b.dest_width &&
           a.dest_height == b.dest_height && a.half_scale == b.half_scale && a.from_depth == b.from_depth && a.efb_alpha == b.efb_alpha &&
           a.gamma == b.gamma && std::memcmp(a.filter, b.filter, sizeof a.filter) == 0 && a.clamp_top == b.clamp_top && a.clamp_bottom == b.clamp_bottom;
}
// ... and clear the same.
inline bool same_copy(const gx::Copy& a, const gx::Copy& b) {
    return same_picture(a, b) && a.clear == b.clear && a.clear_color == b.clear_color && a.clear_alpha == b.clear_alpha &&
           a.clear_depth == b.clear_depth && std::memcmp(a.clear_rgba, b.clear_rgba, sizeof a.clear_rgba) == 0 && a.clear_z == b.clear_z;
}

inline bool use_newer_xfb(uint32_t requested, uint32_t newest, bool requested_cpu_written,
                          bool newest_cpu_written, bool newest_rendered) {
    return requested && newest && !requested_cpu_written && !newest_cpu_written && newest_rendered;
}

class EarlyShow {
public:
    // The distance's shrinking, a part of the time that passes: a millisecond in 0.7 s.
    static constexpr double kSlide = 0.0015;
    // After this many retraces without a picture the last one is shown again (for what is drawn
    // over it: the menu's notes, the readout): the display keeps it by itself until then.
    static constexpr unsigned kQuiet = 4;

    // When to show the frame of the pass that started at `start_ns`, ready now. `tick_ns`: the
    // time between two retraces. Never before `ready_ns`. `queued`: pictures wait in line for the
    // display (vsync), where two in one refresh would make every later one wait.
    uint64_t due(uint64_t start_ns, uint64_t ready_ns, uint64_t tick_ns, bool queued) {
        if (!start_ns || start_ns > ready_ns) start_ns = ready_ns;
        const double offset = double(ready_ns - start_ns), tick = double(tick_ns);
        const double since = start_ > 0 && start_ns > start_ ? double(start_ns - start_) : 0;
        const double before = since_;
        since_ = since;
        if (start_ == 0 || since > 3.5 * tick) {
            // The first, or after a stall: at once, but a tick after the last picture at least.
            distance_ = offset;
            if (shown_ && start_ns < shown_ + tick_ns) distance_ = std::max(distance_, double(shown_ + tick_ns - start_ns));
        } else {
            distance_ = std::max(distance_ - kSlide * since, offset);
        }
        // (A long frame doesn't hold back the ones after it past the next retrace, where they were
        // shown before; in line for the display, by no more than half a pass past it. The game's
        // rate is what two passes in a row took: after a single long one, as where a race begins,
        // the next frame waits for no more than its tick after the last picture.)
        const double room = queued ? 1.5 : 1.0, apart = double(shown_ + tick_ns) - double(start_ns);
        const double most = std::min(room * std::max(since, tick), std::max(room * std::max(std::min(since, before), tick), apart));
        distance_ = std::max(offset, std::min(distance_, most));
        start_ = start_ns;
        return start_ns + uint64_t(distance_);
    }
    // A picture was shown.
    void shown(uint64_t now_ns, uint64_t serial = 0) { shown_ = now_ns, serial_ = serial, quiet_ = 0; }
    bool already_shown(uint64_t serial) const { return serial && serial == serial_; }
    // Shown another way (at its retrace), or not at all: the next is measured from the start.
    void forget() { start_ = 0; }
    // A retrace whose newest frame has been shown already: whether to show it again.
    bool again() {
        if (++quiet_ < kQuiet) return false;
        quiet_ = 0;
        return true;
    }
    double distance_ns() const { return distance_; }

private:
    uint64_t start_ = 0, shown_ = 0, serial_ = 0;
    double distance_ = 0, since_ = 0;  // (since_: the last pass's length)
    unsigned quiet_ = 0;
};

}  // namespace mkdd
