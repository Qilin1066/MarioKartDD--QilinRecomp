// When pictures between two of the game's frames are seen, and which moment of the game each shows
// (main.cpp's loop; the drawing is interp.hpp's). Pure arithmetic: tested against made-up clocks
// (mkdd/tests/interp_test.cpp).
//
// A picture seen at time s should show the game as it was at s less a constant. The game's frames are a tick
// apart, but they are finished early or late by how much there was to compute, and the main loop finds them
// when it next looks, up to a refresh later. Phases counted from that moment made the shown time jump at each
// frame by the difference: at 144 Hz, with 2.4 pictures a tick, steps of 0.17 to 0.58 of a tick instead of
// 0.42 each. Counted from the frames' own steady beat, the steps are even.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace mkdd::interp {

class BetweenClock {
public:
    void forget() { *this = BetweenClock{}; }

    // The game finished a frame at `ended_ns`; its ticks are `tick_ns` apart.
    void frame(uint64_t ended_ns, double tick_ns) {
        if (!(tick_ns > 0)) return;
        looked_new_ = true;
        const double since = known_ ? double(int64_t(ended_ns - beat_)) : 0;
        const double ticks = std::round(since / tick_ns);
        // The first, one after a stop, or one that came with another (the queue after a stall): the beat starts here.
        if (!known_ || ticks < 1 || ticks > 8) {
            beat_ = ended_ns, known_ = true, alike_ = 0, last_ticks_ = 0, stepped_ = false;
            span(1);
            return;
        }
        // A machine that manages every second or third tick: once eight frames in a row came so, the pictures move
        // over all of the time to the next. They moved in the first tick and stood still for the rest.
        alike_ = ticks == last_ticks_ ? alike_ + 1 : 0, last_ticks_ = ticks;
        if (ticks < span_) span(unsigned(ticks));
        else if (alike_ >= 7 && ticks <= 4) span(unsigned(ticks));
        // Later than the beat (a heavier frame) moves it more than earlier, and never leaves it far behind (a game
        // slower than its rate): a beat too early has nothing to show when its tick is over.
        const double error = since - ticks * tick_ns;
        const double left = error > 0 ? std::min(error * (1 - 1.0 / 8), tick_ns / 10) : error * (1 - 1.0 / 16);
        beat_ += uint64_t(int64_t(std::llround(since - left)));
    }

    // The phase (interp.hpp) of the picture seen at `seen_ns`, the loop having last looked for a new frame at
    // `looked_ns`. `steps`: the pictures a tick where the display's rate is a whole multiple of the game's
    // (0: it isn't): then the phases are the even steps k / steps.
    double phase(uint64_t looked_ns, uint64_t seen_ns, double tick_ns, unsigned steps) {
        if (!known_ || !(tick_ns > 0)) return 1.0;
        tick_ns *= span_, steps *= span_;
        // From the look to the screen: a frame finished just before a look is first seen this much later, one
        // finished just after it a picture later. So its tick starts at its beat and this.
        const double lead = std::clamp(double(int64_t(seen_ns - looked_ns)), 0.0, 2 * tick_ns);
        lead_ = lead_known_ ? lead_ + (lead - lead_) / 32 : lead;
        lead_known_ = true;
        double p = (double(int64_t(seen_ns - beat_)) - lead_) / tick_ns;
        if (steps) {
            // The first picture of a tick is a step on and the last is the frame itself, which is drawn already.
            // Where in a refresh the beat lies is anything, but always the same: followed slowly, so that one
            // near an edge doesn't fall to either side in turn.
            const double at = p * steps;
            if (!stepped_) offset_ = at - (std::floor(at) + 1), stepped_ = true, first_step_ = last_step_ = 1, from_ = 0, missed_ = {};
            double step = std::round(at - offset_);
            offset_ += (at - step - offset_) / 16;
            if (offset_ > 0.25 || offset_ < -1.25) {  // (gone round: the steps are counted from the next edge)
                const int by = offset_ > 0 ? 1 : -1;
                offset_ -= by, step += by, first_step_ += by, last_step_ += by, from_ = std::clamp(from_ + by, -1, int(missed_.size()) - 2);
                if (by > 0) std::shift_right(missed_.begin(), missed_.end(), 1);
                else std::shift_left(missed_.begin(), missed_.end(), 1);
            }
            // Frames finished about as the loop looks are found now at this look, now at the next: a tick of n
            // pictures, then of n + 1. The steps shown are 0 (the frame before) to n: which of the loop's steps is
            // 0 is chosen by how many ticks would have had one below or above of late, the earliest where it's equal.
            if (looked_new_) {
                looked_new_ = false;
                if (last_step_ - first_step_ <= steps + 1) {  // (more: a stop)
                    size_t best = 0;
                    for (size_t k = 0; k < missed_.size(); ++k) {
                        const double from = double(k) - 1;
                        missed_[k] += (last_step_ - from > steps) + (first_step_ < from) - missed_[k] / 48;
                        if (missed_[k] < missed_[best] - 1e-3) best = k;
                    }
                    if (missed_[best] + 2 < missed_[size_t(from_ + 1)]) from_ = int(best) - 1;
                }
                first_step_ = step;
            }
            last_step_ = step;
            // (At the frame before, or before that, its own picture will do.)
            return std::clamp((step - from_) / steps, 0.0, 1.0);
        }
        return std::clamp(p, 1.0 / 64.0, 1.0);
    }

private:
    void span(unsigned ticks) {
        if (ticks != span_) span_ = ticks, stepped_ = false;
    }
    unsigned span_ = 1, alike_ = 0;    // ticks from a frame to the next, and how many frames in a row came the same
    double last_ticks_ = 0;
    uint64_t beat_ = 0;  // when the newest frame was due to be finished
    double lead_ = 0, offset_ = 0;
    double first_step_ = 0, last_step_ = 0;  // of the tick so far
    std::array<double, 5> missed_{};         // ticks of late with a step not shown, were the first shown -1 to 3
    int from_ = 0;                           // ... and which it is
    bool known_ = false, lead_known_ = false, stepped_ = false, looked_new_ = false;
};

// When a picture presented now is seen, each taking a refresh of its own (vsync): the next vblank (`next_ns`,
// host/pacing.hpp's next_vblank), or the one after the picture before. The loop comes round twice between two
// vblanks now and then, or not at all: both pictures had the first one's phase, or the second was a step short.
class SeenAt {
public:
    uint64_t operator()(uint64_t next_ns, uint64_t period_ns) {
        // (Within half a refresh the two are the same vblank: neither clock is exact. More than two queued: not so.)
        const uint64_t after = last_ + period_ns;
        if (last_ && period_ns && after > next_ns + period_ns / 2 && after < next_ns + period_ns * 5 / 2) next_ns = after;
        return last_ = next_ns;
    }
    // A display that follows the game: at once, or a (shortest) refresh after the one before.
    uint64_t at_once(uint64_t now_ns, uint64_t period_ns) {
        const uint64_t after = last_ + period_ns;
        return last_ = last_ && after > now_ns && after < now_ns + period_ns * 5 / 2 ? after : now_ns;
    }
    void forget() { last_ = 0; }

private:
    uint64_t last_ = 0;
};

// How many of the display's refreshes a picture is shown for, at `present_hz` on one of `display_hz`: 0 where
// that isn't a whole number.
inline unsigned whole_refreshes(double display_hz, double present_hz) {
    if (!(display_hz > 0 && present_hz > 0)) return 0;
    const double n = std::round(display_hz / present_hz);
    return n >= 1 && n <= 16 && std::fabs(display_hz / present_hz - n) < 0.005 * n ? unsigned(n) : 0;
}
// A present by the clock, every few whole refreshes of a display with vsync: moved a little towards a quarter of
// a refresh after a vblank. The two clocks drift apart; where a present falls on a vblank, pictures are shown for
// one refresh too few and one too many in turn.
inline uint64_t off_the_vblank(uint64_t present_ns, uint64_t vblank_ns, uint64_t period_ns) {
    if (!period_ns) return present_ns;
    const auto period = int64_t(period_ns);
    int64_t after = (int64_t(present_ns - vblank_ns) % period + period) % period - period / 4;
    if (after > period / 2) after -= period;
    return uint64_t(int64_t(present_ns) - after / 16);
}

}  // namespace mkdd::interp
