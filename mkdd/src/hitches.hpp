// A late picture's cause, for the log (main.cpp's note_hitch).
#pragma once

#include <cstdint>
#include <utility>

namespace mkdd {

// A picture of the game's that came late, and what the time went on, for the log: a player says "it stutters", and the
// averages of five seconds show nothing of one long frame.
class Hitches {
public:
    static constexpr uint64_t kLate = 60'000'000, kLateRacing = 45'000'000, kPause = 2'000'000'000, kBetween = 2'000'000'000;  // ns: three frames and more
    // (in a race, where nothing loads, the third is a late one); a pause; a line's distance
    enum Cause { none, card, drawing, textures, commands, computer, game };
    struct Work {  // totals so far, ns
        uint64_t gpu_wait, render, decode, record;
    };
    struct Hitch {
        Cause cause = none;
        unsigned ms = 0, its_ms = 0, unsaid = 0;
    };
    // The main loop runs (every pass of it).
    void pass(uint64_t now) {
        if (passed_ && now - passed_ > stopped_) stopped_ = now - passed_;
        passed_ = now;
    }
    // The game stands still on purpose (the menu, another window, a sleep): what comes next isn't late.
    void parked() { last_ = passed_ = stopped_ = 0; }
    // A new picture of the game's is there, drawn. A cause has to account for half of the time; else it is the game's own,
    // which is said in a race only: elsewhere it loads.
    Hitch picture(uint64_t now, const Work& w, bool racing = false) {
        const uint64_t gap = last_ ? now - last_ : 0, stopped = stopped_;
        const Work was = work_;
        last_ = now, work_ = w, stopped_ = 0;
        if (gap < (racing ? kLateRacing : kLate) || gap > kPause) return {};
        const uint64_t wait = w.gpu_wait - was.gpu_wait, render = w.render - was.render, drew = render > wait ? render - wait : 0;
        const uint64_t decode = w.decode - was.decode, record = w.record - was.record, other = record > decode ? record - decode : 0;
        const uint64_t away = stopped > render ? stopped - render : 0;
        Cause cause = none;
        uint64_t most = gap / 2;
        for (const auto& [c, ns] : {std::pair{card, wait}, {drawing, drew}, {textures, decode}, {commands, other}, {computer, away}})
            if (ns >= most) cause = c, most = ns;
        if (cause == none && !racing) return {};
        if (cause == none) cause = game, most = gap;
        if (said_ && now - said_ < kBetween) return ++unsaid_, Hitch{};
        said_ = now;
        return {cause, unsigned(gap / 1'000'000), unsigned(most / 1'000'000), std::exchange(unsaid_, 0u)};
    }
    static const char* words(Cause c) {
        return c == card       ? "waiting for the graphics card"
               : c == drawing  ? "drawing it (the processor)"
               : c == textures ? "new textures"
               : c == commands ? "reading the game's drawing commands"
               : c == computer ? "the program didn't run (another program, the system or the display)"
                               : "the game had none to draw (its own work, or the disc)";
    }

private:
    uint64_t last_ = 0, passed_ = 0, stopped_ = 0, said_ = 0;
    unsigned unsaid_ = 0;
    Work work_{};
};

}  // namespace mkdd
