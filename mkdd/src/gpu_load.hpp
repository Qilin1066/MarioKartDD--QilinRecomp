// What a phone's GPU can't keep up with, given up a step at a time and taken back when there is
// room (Android; elsewhere MKDD_GPU_LOAD=1 turns it on, for tests).
//
// Once a second report_timing (main.cpp) says how many of the game's frames were drawn and how long
// the GPU took for each. A GPU at work nearly all the time, while the game shows fewer frames than it
// should, for ten seconds in all, first loses the pictures between the game's
// frames (they are extra work and nothing of the game's), then the doubled columns of a picture
// wider than 4:3 (request_widening: half the pixels). Neither touches the player's settings: the
// caller only applies the second with render_resolution = auto, the menu says when one is in effect,
// and choosing a setting there starts afresh (reset).
//
// Taken back in the opposite order after thirty seconds in which the GPU, by its times now, would do
// the fuller picture with a quarter to spare. Once each: a scene at the edge mustn't switch
// to and fro (each switch makes the EFB again).
//
// A GPU taken for a low-end one starts with both given up (start_given_up): without timestamps
// (gpu_ms 0) nothing here could ever see that it is slow.
#pragma once

namespace mkdd {

class GpuLoad {
public:
    struct Second {
        unsigned frames = 0;     // the game's frames drawn in it
        double gpu_ms = 0;       // the GPU's time for one, with the pictures after it (0: not timed)
        double field_hz = 60;    // the game's own rate
        double picture_hz = 60;  // pictures shown a second with those between frames
        bool between = false;    // pictures between frames are asked for (and not already given up)
        bool wide = false;       // the EFB has columns to give up (and hasn't yet)
    };
    enum class Change { none, drop_between, drop_columns, restore_columns, restore_between };

    Change second(const Second& s) {
        const double period = 1000.0 / (s.field_hz > 0 ? s.field_hz : 60.0);
        const bool timed = s.gpu_ms > 0 && s.frames > 0;
        const bool late = double(s.frames) < 0.95 * s.field_hz;
        // (By how busy it is, not by one frame's time: races of three and four players run at 30.)
        const bool over = timed && late && s.gpu_ms * s.frames > kBusyMs;
        // (A second or two of loading in between only takes a little off the count.)
        slow_ = over ? slow_ + 1 : slow_ > 2 ? slow_ - 2 : 0;
        if (slow_ >= kSlowSeconds) {
            slow_ = roomy_ = 0;
            if (s.between && !between_off_) return between_off_ = true, Change::drop_between;
            if (s.wide && !columns_off_) return columns_off_ = true, Change::drop_columns;
        }
        // The fuller picture's time: twice the columns are at most twice the work; a picture between
        // frames is at most another frame.
        const bool columns_next = columns_off_ && !columns_back_;
        const bool between_next = !columns_off_ && between_off_ && !between_back_;
        const double times = columns_next ? 2.0 : between_next ? (s.picture_hz > s.field_hz ? s.picture_hz / s.field_hz : 1.0) : 0.0;
        roomy_ = times > 0 && timed && !late && s.gpu_ms * times < 0.75 * period ? roomy_ + 1 : 0;
        if (roomy_ < kRoomySeconds) return Change::none;
        roomy_ = slow_ = 0;
        if (columns_next) return columns_off_ = false, columns_back_ = true, Change::restore_columns;
        return between_off_ = false, between_back_ = true, Change::restore_between;
    }
    void reset() { *this = GpuLoad{}; }
    // A low-end GPU (phone.hpp's low_end_gpu, or the player's setting): both given up from the start,
    // each taken back as above once its times show room. (A GPU that can't be timed keeps them so.)
    // `columns`: the columns too (only with render_resolution = auto, as for drop_columns).
    void start_given_up(bool columns) { *this = GpuLoad{}, between_off_ = true, columns_off_ = columns; }
    bool between_off() const { return between_off_; }
    bool columns_off() const { return columns_off_; }

    static constexpr unsigned kSlowSeconds = 10, kRoomySeconds = 30;
    static constexpr double kBusyMs = 850;  // of a second (the rest: waits for the processor's side between frames)

private:
    unsigned slow_ = 0, roomy_ = 0;
    bool between_off_ = false, columns_off_ = false;
    bool between_back_ = false, columns_back_ = false;  // taken back once already: not again
};

}  // namespace mkdd
