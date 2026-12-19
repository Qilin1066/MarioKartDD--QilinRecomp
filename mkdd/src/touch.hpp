// Touch pad composition, checked without Android or game data.
#pragma once
#include <cstdlib>
#include "input.hpp"
namespace mkdd {
struct TouchRace {
    unsigned phase = 0, mode = 0;
    bool paused = false, replay = false, demo = false, finished = false;
};
inline constexpr unsigned kDrivingRacePhase = 17;
inline bool touch_can_accelerate(const TouchRace& r) {
    return r.phase == kDrivingRacePhase && r.mode >= 1 && r.mode <= 7 && !r.paused && !r.replay && !r.demo && !r.finished;
}
inline GcPad compose_touch(GcPad physical, const GcPad& touch, bool driving) {
    physical.connected = true;
    physical.buttons |= touch.buttons;
    if (std::abs(int(touch.stick_x)) > std::abs(int(physical.stick_x))) physical.stick_x = touch.stick_x;
    if (std::abs(int(touch.stick_y)) > std::abs(int(physical.stick_y))) physical.stick_y = touch.stick_y;
    if (touch.buttons & kGcL) physical.l = 255;
    if (touch.buttons & kGcR) physical.r = 255;
    if (driving) {
        // B overrides the accelerator. Releasing B presses A, including
        // during the countdown; the player still chooses the boost timing.
        if (physical.buttons & kGcB) physical.buttons &= uint16_t(~kGcA);
        else physical.buttons |= kGcA;
    }
    return physical;
}
}
