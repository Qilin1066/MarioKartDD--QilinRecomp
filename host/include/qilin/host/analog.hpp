// Analogue inputs without SDL: shared by the host and regression tests.
#pragma once
#include <algorithm>
#include <cmath>

namespace qilin::host {
// Allow five points of hysteresis, limited to half of a low press threshold
// so a slightly drifting stick or trigger can still return to neutral.
template <class T>
constexpr T axis_release_threshold(T press, T full_scale) {
    return std::max(press / 2, press - full_scale / 20);
}

// Separate press and release thresholds prevent a noisy axis repeatedly
// pressing a button at the threshold. Percentages of full travel.
inline bool axis_pressed(int value, unsigned threshold, bool held) {
    const int press = static_cast<int>(std::clamp(threshold, 5u, 95u)) * 32767 / 100;
    return value > (held ? axis_release_threshold(press, 32767) : press);
}
// Preserve a pull that completed between polls even if the trigger idles above zero.
// A trigger still held uses its current pressure.
inline int sampled_trigger(int current, int peak, unsigned threshold) {
    if (current <= 0 || (!axis_pressed(current, threshold, true) && axis_pressed(peak, threshold, false)))
        return peak;
    return current;
}
// A stick with its dead zone removed: inside `deadzone` percent of its travel
// from the centre it reads as the centre, and from there to the edge it runs
// from 0 to 1 again, in the same direction (a round dead zone, not one per
// axis: a diagonal isn't pulled towards an axis). Past the edge: the edge.
// `range`: the percent of its travel where the edge is taken to be (a worn stick's).
inline void stick_deadzone(float& x, float& y, unsigned deadzone, unsigned range = 100) {
    if (!std::isfinite(x) || !std::isfinite(y)) {
        x = y = 0.0f;
        return;
    }
    const float zone = float(std::min(deadzone, 95u)) / 100.0f;
    // Widen before squaring so even oversized coordinates preserve direction.
    const double r = std::sqrt(double(x) * x + double(y) * y);
    if (r <= zone || r <= 0.0) {
        x = y = 0.0f;
        return;
    }
    const double edge = std::max(double(std::clamp(range, 1u, 100u)) / 100.0, zone + 0.05);
    const double k = std::min((r - zone) / (edge - zone), 1.0) / r;
    x = static_cast<float>(x * k);
    y = static_cast<float>(y * k);
}
// A stick made gentler near its middle: `curve` 0 leaves it even, 100 is the cube of its travel, between them a share
// of each. Its direction, the middle and the edge stay.
inline void stick_curve(float& x, float& y, unsigned curve) {
    const double r = std::min(std::sqrt(double(x) * x + double(y) * y), 1.0), c = double(std::min(curve, 100u)) / 100.0;
    const double k = 1.0 - c + c * r * r;
    x = static_cast<float>(x * k);
    y = static_cast<float>(y * k);
}
}  // namespace qilin::host
