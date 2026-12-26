// Whether to have Windows' clock tick every millisecond (main.cpp): a thousand interrupts a second for as long as it is
// asked for, paused or not. On the mains it is; on battery only where the system has no timers that end on time without
// it (before Windows 10 1803). Looked at again as the game goes on: a laptop is unplugged and plugged in while it runs.
#pragma once

#include <optional>

namespace mkdd {

class ClockTick {
public:
    // `asked`: MKDD_TIMER_TICK, "1" or "0": always, or never.
    ClockTick(const char* asked, bool precise_timers) : precise_(precise_timers) {
        if (asked && (*asked == '0' || *asked == '1')) asked_ = *asked == '1';
    }
    // The power as it is now (none: the system can't tell; then as it was). `set(on)` asks the system for the tick or
    // gives it back, each request once: they are counted there. True: it is another now.
    template <class Set>
    bool look(std::optional<bool> on_battery, Set set) {
        if (on_battery) battery_ = *on_battery;
        const bool want = asked_ ? *asked_ : !battery_ || !precise_;
        if (want == on_ || !set(want)) return false;
        on_ = want;
        return true;
    }
    bool on() const { return on_; }

private:
    std::optional<bool> asked_;
    bool precise_, battery_ = false, on_ = false;
};

}  // namespace mkdd
