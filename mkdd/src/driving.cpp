#include "driving.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>

#include "touch.hpp"

namespace mkdd::driving {
namespace {
// One word a port, so the guest reads a whole one: bit 0 accelerates, 1 by keys, 8-23 the ramp, 32-63 the tilt.
std::atomic<uint64_t> g_help[kGcPorts];
struct Port {
    KeyRamp ramp;
    uint32_t frame = 0;
    bool driven = false;
};
Port g_ports[kGcPorts];  // the guest thread's
std::atomic<bool> g_skip_opening{false};
}  // namespace

void set_skip_opening(bool skip) { g_skip_opening.store(skip, std::memory_order_relaxed); }
bool skips_opening() { return g_skip_opening.load(std::memory_order_relaxed); }

void set_help(int port, const Help& h) {
    if (port < 0 || port >= kGcPorts) return;
    g_help[port].store(uint64_t(h.accelerates) | uint64_t(h.by_keys) << 1 | uint64_t(std::min(h.key_ramp_ms, 0xFFFFu)) << 8 |
                           uint64_t(std::bit_cast<uint32_t>(h.tilt)) << 32,
                       std::memory_order_relaxed);
}

void apply(int port, GcPad& pad, bool race_driven, uint32_t frame) {
    if (port < 0 || port >= kGcPorts) return;
    Port& p = g_ports[port];
    const uint64_t v = g_help[port].load(std::memory_order_relaxed);
    if (!race_driven || !v) {
        p.driven = false;
        return;
    }
    if (!p.driven) p = {KeyRamp{}, frame, true};
    const double ms = double(std::min(frame - p.frame, 6u)) * (1000.0 / 60.0);
    p.frame = frame;
    if (const unsigned ramp = unsigned(v >> 8 & 0xFFFF); ramp && (v & 2)) pad.stick_x = int8_t(p.ramp.step(pad.stick_x, ms, ramp));
    else p.ramp = {};
    if (const float tilt = std::bit_cast<float>(uint32_t(v >> 32)); tilt != 0) {
        // (From where the SDK's dead zone ends, as a stick; the stick itself, turned further, goes before.)
        const float far = float(kGcStickDead) + std::min(std::abs(tilt), 1.0f) * float(kGcStickFull - kGcStickDead);
        const int steer = int(std::lround(std::copysign(far, tilt)));
        if (std::abs(steer) > std::abs(int(pad.stick_x))) pad.stick_x = int8_t(steer);
    }
    if (v & 1) pad = compose_touch(pad, GcPad{}, true);  // (B goes before A)
}

bool steered_by_keys(const BoundControls& bound, const qilin::host::PadState& pad, const KeySource& keys) {
    namespace host = qilin::host;
    constexpr uint32_t kAnalogue = host::kPadLT | host::kPadRT | host::kPadLSUp | host::kPadLSDown | host::kPadLSLeft | host::kPadLSRight |
                                   host::kPadRSUp | host::kPadRSDown | host::kPadRSLeft | host::kPadRSRight;
    bool pressed = false;
    for (const Control c : {kCtlStickLeft, kCtlStickRight})
        for (const BoundInput& in : bound.controls[c]) {
            const bool analogue = in.kind == Binding::kPad && (in.pad & kAnalogue);
            if (analogue && pad.connected && (pad.buttons & in.pad)) return false;
            if (!analogue)
                pressed = pressed || (in.kind == Binding::kKey ? keys.held(in.key) : in.kind == Binding::kMouse ? keys.mouse : pad.connected && (pad.buttons & in.pad));
        }
    return pressed;
}

int KeyRamp::step(int wanted, double ms, unsigned ramp_ms) {
    if (ramp_ms == 0) return at_ = wanted, wanted;
    const double by = ms * double(kGcStickFull) / double(ramp_ms);
    if (wanted == 0 || (at_ > 0) != (wanted > 0)) at_ = 0;
    if (wanted != 0) {
        const double start = double(kGcStickDead);  // (nothing under it steers: the ramp begins where it does)
        if (std::abs(at_) < start) at_ = std::copysign(std::min(start, std::abs(double(wanted))), double(wanted));
        at_ = wanted > 0 ? std::min(at_ + by, double(wanted)) : std::max(at_ - by, double(wanted));
    }
    return int(std::lround(at_));
}

float tilt_of(float x, float y, float z, unsigned full_degrees) {
    const float whole = std::sqrt(x * x + y * y + z * z);
    // (Shaken or falling it says nothing of up and down: gravity is 9.8.)
    if (!(whole > 4.0f && whole < 20.0f)) return 0;
    constexpr float kDegrees = 57.29578f, kMiddle = 2.0f;
    const float degrees = -std::asin(std::clamp(x / whole, -1.0f, 1.0f)) * kDegrees;  // the left side down: x reads up
    const float past = std::abs(degrees) - kMiddle;
    if (past <= 0) return 0;
    return std::copysign(std::min(past / std::max(float(full_degrees) - kMiddle, 1.0f), 1.0f), degrees);
}

float settled(float at, float read, uint64_t ns) {
    const float now = at + (read - at) * (1.0f - std::exp(-float(double(ns) / 30e6)));
    return read == 0 && std::abs(now) < 0.02f ? 0.0f : now;
}

bool OpeningSkip::press(bool wanted, uint32_t application, uint32_t frame) {
    if (application == kLogoApplication) done_ = seen_ = false;  // (started, or the console's reset)
    if (done_ || !wanted) return false;
    if (application != kMovieApplication) {
        if (seen_) done_ = true;
        return false;
    }
    if (!seen_) seen_ = true, since_ = frame;
    const uint32_t shown = frame - since_;
    if (shown > 1200) return done_ = true, false;  // (it doesn't take it: left alone after twenty seconds)
    return shown >= 30 && shown % 30 < 4;
}

}  // namespace mkdd::driving
