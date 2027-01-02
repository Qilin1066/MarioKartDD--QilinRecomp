// What the GPU can't keep up with, given up a step at a time and taken back when there is room
// (with a window; MKDD_GPU_LOAD=0: never, 1: always, early: as below).
//
// Once a second report_timing (main.cpp) says how many of the game's frames were drawn and how long
// the GPU took for each. A GPU at work nearly all the time, while the game shows fewer frames than it
// should, for ten seconds in all, first loses the pictures between the game's
// frames (they are extra work and nothing of the game's): one at every second refresh, every third or so, by what
// they cost, or none; the same after four seconds in which the game is on time and they aren't (not with the rate
// unlimited, where the GPU is always at work: only a late game says that it is too much). Then, with render_resolution = auto, as much
// of the resolution as its time says is too much (the pixels' work goes with its square: a small GPU on
// a large screen was left at 3x and half speed), then the doubled columns of a picture
// wider than 4:3 (request_widening: half the pixels). Neither touches the player's settings: the
// caller only applies the second with render_resolution = auto, the menu says when one is in effect,
// and choosing a setting there starts afresh (reset).
//
// Early (asked for, not the default): after three seconds, and from the moment the GPU works through
// nearly all of a frame's time, before frames are late, so that the player needn't sit through the slow ones.
//
// Taken back in the opposite order after thirty seconds in which the GPU, by its times now, would do
// the fuller picture with a quarter to spare. Once each: a scene at the edge mustn't switch
// to and fro (each switch makes the EFB again).
//
// A GPU taken for a low-end one starts with both given up (start_given_up): without timestamps
// (gpu_ms 0) nothing here could ever see that it is slow.
#pragma once

#include <algorithm>
#include <cstdint>

namespace mkdd {

class GpuLoad {
public:
    struct Second {
        unsigned frames = 0;     // the game's frames in it, drawn or left out
        unsigned left_out = 0;   // ... of them, those whose picture was left out
        double gpu_ms = 0;       // the GPU's time for one, with the pictures after it (0: not timed)
        double field_hz = 60;    // the game's own rate
        double picture_hz = 60;  // pictures shown a second with those between frames
        bool between = false;    // pictures between frames are asked for (and not already given up)
        unsigned pictures = 0;   // pictures shown in it, those between frames too (0: not known)
        double picture_ms = 0;   // the GPU's time for one picture between (0: not known: all of them go at once)
        double draw_ms = 0;          // the drawing thread's time for a frame, its waits for the GPU not counted (0: not known)
        double picture_draw_ms = 0;  // ... and for one picture between
        bool wide = false;       // the current picture would use extra columns at full quality
        bool unlimited = false;  // as many pictures as the GPU can draw: it is always at work, and none are missing
        bool early = false;      // give up before frames are late
        unsigned scale = 0;      // the render resolution the window's size asks for, on auto (0: the player's own)
        bool can_leave_out = false;  // the game's own pictures may be left out (Settings::keep_speed)
    };
    enum class Change { none, fewer_between, more_between, drop_between, lower_scale, drop_columns, restore_columns, raise_scale, restore_between, leave_out };

    Change second(const Second& s) {
        const double period = 1000.0 / (s.field_hz > 0 ? s.field_hz : 60.0);
        const unsigned drawn_frames = s.frames - std::min(s.left_out, s.frames);
        const bool timed = s.gpu_ms > 0 && drawn_frames > 0;
        const bool late = double(s.frames) < 0.95 * s.field_hz;
        // (By how busy it is, not by one frame's time: races of three and four players run at 30.)
        const double busy = s.gpu_ms * drawn_frames;
        // The frame itself, less the pictures drawn beside it.
        const double drawn = std::max(0.0, double(s.pictures) / double(std::max(drawn_frames, 1u)) - 1), own = std::max(0.0, s.gpu_ms - drawn * s.picture_ms);
        // (Unlimited, busy says nothing: a race at 30 is late by the GPU only if a frame and a picture don't fit its time.)
        const bool room = s.unlimited && s.picture_ms > 0 && s.pictures > 0 && own + s.picture_ms < period;
        const bool over = timed && !room && (late ? busy > kBusyMs : s.early && !s.unlimited && busy > kFullMs);
        // (A second or two of loading in between only takes a little off the count.)
        slow_ = over ? slow_ + 1 : slow_ > 2 ? slow_ - 2 : 0;
        // The game on time, its GPU always at work, and still a tenth of the pictures between missing: they come
        // when they are done, not when they are due. Fewer, each at its refresh, move more evenly.
        const bool ragged = s.between && !s.unlimited && timed && !late && s.picture_ms > 0 && s.pictures > 0 && s.gpu_ms * s.frames > kBusyMs &&
                            s.pictures < 0.9 * s.picture_hz / share_;
        ragged_ = ragged ? ragged_ + 1 : 0;
        // The processor, not the GPU: the thread that draws both is always at work with the pictures between, and the
        // game is late. They come from it alone, so fewer or none of them, and not tried again until a rate is chosen.
        const double between_pictures = s.pictures > drawn_frames ? double(s.pictures - drawn_frames) : 0.0;
        const bool thread_over = late && s.between && !between_off_ && drawn_frames > 0 && between_pictures > 0 && s.picture_draw_ms > 0 &&
                                 s.draw_ms * drawn_frames + s.picture_draw_ms * between_pictures > kBusyMs;
        thread_ = thread_over ? thread_ + 1 : thread_ > 2 ? thread_ - 2 : 0;
        if (thread_ >= kSlowSeconds) {
            slow_ = roomy_ = ragged_ = thread_ = 0;
            kept_share_ = between_back_ = true;
            return give_up_between(s, s.draw_ms, s.picture_draw_ms, period);
        }
        if (slow_ >= (s.early ? kEarlySeconds : kSlowSeconds) || ragged_ >= kRaggedSeconds) {
            slow_ = roomy_ = ragged_ = 0;
            if (s.between && !between_off_) {
                if (share_ == raised_share_) kept_share_ = true;  // (tried again and too much again)
                return give_up_between(s, own, s.picture_ms, period);
            }
            const unsigned now = scale_for(s.scale);
            if (now > 1) {
                // The largest that fits a frame's time with some to spare, one step lower at the least.
                unsigned fits = now - 1;
                while (fits > 1 && s.gpu_ms * double(fits * fits) / double(now * now) > 0.8 * period) --fits;
                if (now == raised_) never_ = now;  // (tried again and too much again: given up for good)
                return most_ = fits, Change::lower_scale;
            }
            if (s.wide && !columns_off_) return columns_off_ = true, Change::drop_columns;
            // Nothing else left: the game's own pictures, as many as the GPU has no time for (picture_skip.hpp), so
            // that the game keeps its speed.
            if (s.can_leave_out && !leaving_out_) return leaving_out_ = true, Change::leave_out;
        }
        // The fuller picture's time: twice the columns are at most twice the work; a picture between
        // frames is at most another frame.
        const bool columns_next = s.wide && columns_off_ && !columns_back_;
        const unsigned scale = scale_for(s.scale);
        const bool scale_next = !columns_next && scale && scale < s.scale && scale + 1 < never_;
        const bool between_next = !columns_next && !scale_next && between_off_ && !between_back_;
        const bool share_next = !columns_next && !scale_next && !between_off_ && s.between && share_ > 1 && !kept_share_ && s.picture_ms > 0;
        const double times = columns_next ? 2.0 : scale_next ? double((scale + 1) * (scale + 1)) / double(scale * scale)
                             : between_next ? (s.picture_hz > s.field_hz ? s.picture_hz / share_ / s.field_hz : 1.0)
                             : share_next && s.gpu_ms > 0 ? 1.0 + (s.picture_hz / double(std::max(share_ - 1, 1u)) - s.picture_hz / share_) / s.field_hz * s.picture_ms / s.gpu_ms : 0.0;
        const Change recovery = columns_next ? Change::restore_columns : scale_next ? Change::raise_scale
                                : between_next ? Change::restore_between : share_next ? Change::more_between : Change::none;
        if (recovery != roomy_change_) roomy_ = 0;
        roomy_change_ = recovery;
        roomy_ = times > 0 && timed && !late && s.gpu_ms * times < 0.75 * period ? roomy_ + 1 : 0;
        if (roomy_ < kRoomySeconds) return Change::none;
        roomy_ = slow_ = 0;
        if (columns_next) return columns_off_ = false, columns_back_ = true, Change::restore_columns;
        if (share_next) return raised_share_ = --share_, Change::more_between;
        if (scale_next) return most_ = raised_ = scale + 1, Change::raise_scale;
        return between_off_ = false, between_back_ = true, Change::restore_between;
    }
    void reset() { *this = GpuLoad{}; }
    // The render resolution to draw at, of the one the window's size asks for.
    unsigned scale_for(unsigned wanted) const { return wanted < most_ ? wanted : most_; }
    // A device known to be a small one starts low instead of ten seconds too slow, and is raised if it can.
    void start_at(unsigned scale) { most_ = scale ? scale : 1; }
    // A low-end GPU (phone.hpp's low_end_gpu, or the player's setting): both given up from the start,
    // each taken back as above once its times show room. (A GPU that can't be timed keeps them so.)
    // `columns`: the columns too (only with render_resolution = auto, as for drop_columns). What start_at
    // said stays: a choice in the menu starts afresh by reset, first.
    void start_given_up(bool columns) { between_off_ = true, columns_off_ = columns, leaving_out_ = true; }
    // Whether the game's own pictures may be left out while the GPU is behind. Once allowed it stays so: none is
    // left out while the GPU keeps up.
    bool leaving_out() const { return leaving_out_; }
    bool between_off() const { return between_off_; }
    // Pictures between frames come at every so many-th of the refreshes (or of the player's own number).
    unsigned share() const { return share_; }
    bool columns_off() const { return columns_off_; }

    static constexpr unsigned kSlowSeconds = 10, kEarlySeconds = 3, kRoomySeconds = 30, kRaggedSeconds = 4;
    static constexpr double kBusyMs = 850;  // of a second (the rest: waits for the processor's side between frames)
    static constexpr double kFullMs = 930;  // every frame in time still, and the next heavier scene's not

private:
    // As many pictures between as fit beside a frame of `own` ms at `each` ms, or none.
    Change give_up_between(const Second& s, double own, double each, double period) {
        unsigned share = share_ + 1;
        const auto rate = [&s](unsigned n) { return s.picture_hz / double(std::max(n, 1u)); };
        while (share < 16 && rate(share) > 1.2 * s.field_hz && own + (rate(share) / s.field_hz - 1) * each > 0.8 * period) ++share;
        if (each > 0 && rate(share) > 1.2 * s.field_hz) return share_ = share, Change::fewer_between;
        return between_off_ = true, Change::drop_between;
    }
    unsigned slow_ = 0, roomy_ = 0, ragged_ = 0, thread_ = 0;
    Change roomy_change_ = Change::none;
    unsigned share_ = 1, raised_share_ = 0;  // the pictures between: one in so many, and that last tried again
    bool kept_share_ = false;                // it was too much again: not tried any more
    unsigned most_ = 8, raised_ = 0, never_ = 9;  // the resolution's limit now, the last size tried again, the least that never fits
    bool between_off_ = false, columns_off_ = false, leaving_out_ = false;
    bool between_back_ = false, columns_back_ = false;  // taken back once already: not again
};

// The game reads a few pixels of depth of the picture before (is a player's mark, or the sun, behind something?) and
// stands still until the GPU has drawn them (texture.hpp's await_cpu_copy). With a slow GPU that puts the game's work
// and the GPU's one after the other instead of side by side. Where the game is late and a tenth of its time goes
// there, for two seconds running, it takes the last answer there is instead: a mark comes or goes a picture later.
// Waited for again after a minute in which the game is on time and the GPU has half of its own to spare; once.
class CopyPatience {
public:
    // Each second: whether the game was late, how long it waited for those pixels, and how long the GPU worked
    // (0: not timed). True when `waiting` has changed.
    bool second(bool late, double waited_ms, double gpu_busy_ms) {
        if (waiting_) {
            // (A race of three or four players runs at 30: late by this count, on a GPU that has time to spare.)
            costly_ = late && waited_ms >= kCostlyMs && (gpu_busy_ms <= 0 || gpu_busy_ms >= 500) ? costly_ + 1 : 0;
            if (costly_ < 2) return false;
            return waiting_ = false, costly_ = roomy_ = 0, true;
        }
        roomy_ = !late && gpu_busy_ms > 0 && gpu_busy_ms < 500 && !again_ ? roomy_ + 1 : 0;
        if (roomy_ < 60) return false;
        return waiting_ = again_ = true, roomy_ = 0, true;
    }
    bool waiting() const { return waiting_; }
    void reset() { *this = CopyPatience{}; }
    static constexpr double kCostlyMs = 100;

private:
    bool waiting_ = true, again_ = false;
    unsigned costly_ = 0, roomy_ = 0;
};

// Whether the GPU is what limits this machine, or near it: at work for half of the time, two seconds running. The
// renderer then makes the pipelines that only save the GPU work (its output_pipeline); others needn't compile them.
// Once so, it stays so: they are made then.
class GpuBusy {
public:
    // Each frame: the GPU's work since the start, and the time now. True once, at the moment it is.
    bool add(uint64_t gpu_ns, uint64_t now_ns) {
        if (busy_) return false;
        if (!since_) return since_ = now_ns, before_ = gpu_ns, false;
        const uint64_t time = now_ns - since_;
        if (time < 1'000'000'000u) return false;
        // (A gap, as when a course loads or the program was stopped, says nothing.)
        seconds_ = time < 2'000'000'000u && (gpu_ns - before_) * 2 >= time ? seconds_ + 1 : 0;
        since_ = now_ns, before_ = gpu_ns;
        return busy_ = seconds_ >= 2;
    }
    bool busy() const { return busy_; }

private:
    uint64_t since_ = 0, before_ = 0;
    unsigned seconds_ = 0;
    bool busy_ = false;
};

}  // namespace mkdd
