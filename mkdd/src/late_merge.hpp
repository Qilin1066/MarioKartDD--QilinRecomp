// How a later look at a controller or key joins the one the main thread published (late_input.cpp).
// Without SDL: input_test.cpp.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include "qilin/host/analog.hpp"
#include "qilin/host/pad.hpp"

namespace mkdd::late_input {

// A controller as SDL has it: its buttons by the display's bits, and SDL's six axes in their order
// (left x, y, right x, y, left trigger, right trigger; y down).
struct RawPad {
    uint32_t buttons = 0;
    std::array<int, 6> axes{};
};

// Keep buffered taps from the main thread as well as presses since that sample.
// A key held then but withheld from the game still belongs to the menu.
constexpr bool merge_key(bool published, bool then, bool now) {
    return then ? published && now : published || now;
}

inline void merge_pad(qilin::host::PadState& pad, const RawPad& then, const RawPad& now, unsigned stick_threshold,
                      unsigned trigger_threshold) {
    using namespace qilin::host;
    constexpr uint32_t kept = kPadBack | kPadStart | kPadGuide | kPadClick;
    constexpr uint32_t analog = kPadLT | kPadRT | kPadLSUp | kPadLSDown | kPadLSLeft | kPadLSRight | kPadRSUp | kPadRSDown | kPadRSLeft | kPadRSRight;
    const uint32_t before = pad.buttons;
    const uint32_t digital = (before & ~then.buttons) | (now.buttons & (before | ~then.buttons));
    uint32_t held = (before & (kept | analog)) | (digital & ~(kept | analog));
    const auto unit = [](int v) { return std::clamp(float(v) / 32767.0f, -1.0f, 1.0f); };
    // An axis goes on only where the published value is the axis's own: not one the menu holds, nor a
    // trigger's peak between two polls.
    const auto axis = [&](size_t i, float sign, float& value, unsigned threshold, uint32_t negative, uint32_t positive) {
        const bool trigger = i >= 4;
        const auto of = [&](int raw) { return trigger ? std::max(unit(raw), 0.0f) : sign * unit(raw); };
        if (value != of(then.axes[i])) return;
        value = of(now.axes[i]);
        held &= ~(negative | positive);
        // A direction tapped between main-thread polls need not be held in
        // either raw sample. A held direction below the release threshold is
        // different and should be allowed to release immediately.
        if ((before & negative) && !axis_pressed(-then.axes[i], threshold, true)) held |= negative;
        if ((before & positive) && !axis_pressed(then.axes[i], threshold, true)) held |= positive;
        if (!trigger && axis_pressed(-now.axes[i], threshold, (before & negative) != 0)) held |= negative;
        if (axis_pressed(now.axes[i], threshold, (before & positive) != 0)) held |= positive;
    };
    axis(0, 1.0f, pad.lx, stick_threshold, kPadLSLeft, kPadLSRight);
    axis(1, -1.0f, pad.ly, stick_threshold, kPadLSUp, kPadLSDown);
    axis(2, 1.0f, pad.rx, stick_threshold, kPadRSLeft, kPadRSRight);
    axis(3, -1.0f, pad.ry, stick_threshold, kPadRSUp, kPadRSDown);
    axis(4, 1.0f, pad.lt, trigger_threshold, 0, kPadLT);
    axis(5, 1.0f, pad.rt, trigger_threshold, 0, kPadRT);
    pad.buttons = held;
}

}  // namespace mkdd::late_input
