// A sleep that ends when asked: within some tens of microseconds, and never before.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace qilin::host {

// std::this_thread's sleeps end up to a millisecond or two late on Windows (whole ticks of the system's
// timer), and later still on macOS, which lets an ordinary thread's timers slip to save power: a
// clocked present then jumped about by that much from picture to picture.
void sleep_until(std::chrono::steady_clock::time_point until);
inline void sleep_for(std::chrono::nanoseconds time) { sleep_until(std::chrono::steady_clock::now() + time); }

// Whether the system has such timers whatever its clock's tick is. (False: Windows before 10 1803, where a program that
// needs them asks for a tick of 1 ms instead of 15.6.)
bool has_precise_timers();

// How much sooner to ask for a time, for a wait that isn't to stay awake for it. Windows' precise timer goes off on a
// grid of half a millisecond: 0 to 0.5 ms late, 0.28 on average, so a clocked picture came that much after its moment.
// Asked for sooner by what it was late lately, it comes about as often before the time as after, 0.25 ms at most.
// (That is all it can do: how far one is from the next stays as the grid has it.)
class TimerLead {
public:
    uint64_t ns() const { return static_cast<uint64_t>(late_); }
    // The wait ended `late_ns` after the time asked for (the time wanted less ns()).
    void woke(uint64_t late_ns) {
        if (late_ns > 1'000'000) return;  // (not the timer: this thread wasn't run)
        late_ = std::min(late_ + (static_cast<double>(late_ns) - late_) / 32, 500e3);
    }

private:
    double late_ = 0;
};

}  // namespace qilin::host
