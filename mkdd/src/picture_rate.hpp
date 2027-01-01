// The frame rate drawn now: the one the player asked for, less what would be drawn for nobody or costs more than there
// is. Apart from main.cpp, so that each reason is tested by itself (weak_device_test.cpp).
#pragma once

#include <cstdint>

#include "phone.hpp"
#include "settings.hpp"

namespace mkdd {

// Windows' battery saver, from GetSystemPowerStatus: its SystemStatusFlag is 1 while it is on. (Its ACLineStatus and the
// battery's percentage say nothing of it: a laptop on battery draws as the player asked.)
constexpr bool battery_saver_on(bool answered, unsigned system_status_flag) { return answered && system_status_flag == 1; }

struct RateLimits {
    bool hidden = false;       // the window is minimised
    bool saver = false;        // the computer's battery saver is on
    bool between_off = false;  // the GPU's load took the pictures between frames away (gpu_load.hpp)
    bool hot = false, saving = false;  // a phone's heat and battery mode (phone.hpp)
    unsigned share = 1;        // one in so many of the display's refreshes (gpu_load.hpp)
};
constexpr FrameRate rate_drawn(FrameRate asked, double asked_hz, double display_hz, double field_hz, const RateLimits& l) {
    if (l.hidden || l.saver || l.between_off) return FrameRate::original;
    if (phone::fewer_pictures(l.hot, l.saving, asked == FrameRate::custom ? asked_hz : display_hz, field_hz)) return FrameRate::original;
    // (At a part of the display's refresh: a number like the player's own, by the clock.)
    return asked == FrameRate::display && l.share > 1 ? FrameRate::custom : asked;
}

}  // namespace mkdd
