// The controller ports (input.hpp) and the bindings that fill them (input_map.hpp).
#include "input.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <utility>

#include "input_map.hpp"
#include "qilin/host/analog.hpp"
#include "qilin/host/script_timing.hpp"
#include "qilin/rt/options.hpp"

namespace mkdd {
namespace host = qilin::host;

namespace {

// A port's pad in one word, so a reader never sees half of one: buttons (bit
// 15, which the SDK doesn't use, is "connected"), then the six analogue bytes.
struct PadPort {
    std::atomic<uint64_t> state{0};
    // The presses since the last PADRead: buttons, then how far L and R went (16 and 24 bits up).
    // No lock: the game's thread never waits for a main thread that was put aside holding one. A
    // press is noted before the pad it belongs to, so a reader between the two only has it sooner.
    std::atomic<uint32_t> pressed{0};
    std::atomic<uint32_t> early{0};  // presses PADRead's own look gave the game before the main thread saw them
    uint16_t live_buttons = 0;       // the main thread's
};
PadPort g_ports[kGcPorts];
std::atomic<LateLook> g_late_look{nullptr};
constexpr uint32_t presses(uint16_t buttons, uint8_t l, uint8_t r) { return uint32_t(buttons) | uint32_t(l) << 16 | uint32_t(r) << 24; }
constexpr uint8_t kMotorOn = 1, kMotorUnseen = 2;  // (the second until the main loop has looked: gc_rumble_wanted)
std::atomic<uint8_t> g_motor[kGcPorts];
std::atomic<bool> g_wheel[kGcPorts];
std::atomic<uint64_t> g_wheel_axes[kGcPorts];  // a GcWheel in one word (bit 32: real; 33, 34: the paddles)
std::atomic<int> g_wheel_force[kGcPorts];

uint64_t pack(const GcPad& p) {
    return uint64_t((p.buttons & 0x7FFFu) | (p.connected ? 0x8000u : 0u)) | uint64_t(uint8_t(p.stick_x)) << 16 |
           uint64_t(uint8_t(p.stick_y)) << 24 | uint64_t(uint8_t(p.c_x)) << 32 | uint64_t(uint8_t(p.c_y)) << 40 |
           uint64_t(p.l) << 48 | uint64_t(p.r) << 56;
}
GcPad unpack(uint64_t v) {
    GcPad p{};
    p.connected = (v & 0x8000u) != 0;
    p.buttons = uint16_t(v & 0x7FFFu);
    p.stick_x = int8_t(uint8_t(v >> 16)), p.stick_y = int8_t(uint8_t(v >> 24));
    p.c_x = int8_t(uint8_t(v >> 32)), p.c_y = int8_t(uint8_t(v >> 40));
    p.l = uint8_t(v >> 48), p.r = uint8_t(v >> 56);
    return p;
}

constexpr struct {
    Control control;
    uint16_t bit;
} kButtons[] = {{kCtlA, kGcA}, {kCtlB, kGcB}, {kCtlX, kGcX}, {kCtlY, kGcY}, {kCtlZ, kGcZ}, {kCtlStart, kGcStart},
                {kCtlUp, kGcUp}, {kCtlDown, kGcDown}, {kCtlLeft, kGcLeft}, {kCtlRight, kGcRight}};

// How far a pad's input is pressed, 0 to 1: a trigger or a stick's direction by its travel
// (the sticks with their dead zone gone), a button all or nothing.
float pad_amount(uint32_t bit, const host::PadState& pad, float lx, float ly, float rx, float ry) {
    switch (bit) {
        case host::kPadLT: return pad.lt;
        case host::kPadRT: return pad.rt;
        case host::kPadLSUp: return std::max(ly, 0.0f);
        case host::kPadLSDown: return std::max(-ly, 0.0f);
        case host::kPadLSLeft: return std::max(-lx, 0.0f);
        case host::kPadLSRight: return std::max(lx, 0.0f);
        case host::kPadRSUp: return std::max(ry, 0.0f);
        case host::kPadRSDown: return std::max(-ry, 0.0f);
        case host::kPadRSLeft: return std::max(-rx, 0.0f);
        case host::kPadRSRight: return std::max(rx, 0.0f);
        default: return (pad.buttons & bit) ? 1.0f : 0.0f;
    }
}

// A stick's two axes for the console, from how far each direction is pressed.
void gc_stick(float right, float up, int8_t& x, int8_t& y) {
    if (right == 0.0f && up == 0.0f) {
        x = y = 0;
        return;
    }
    const float m = std::sqrt(right * right + up * up);
    if (m <= 0.0f) {
        x = y = 0;
        return;
    }
    // (Two keys held make a diagonal of length 1.4: the corner, at the edge's distance.)
    const float reach = float(kGcStickDead) + std::min(m, 1.0f) * float(kGcStickFull - kGcStickDead);
    x = int8_t(std::clamp(std::lround(right / m * reach), -128L, 127L));
    y = int8_t(std::clamp(std::lround(up / m * reach), -128L, 127L));
}

}  // namespace

GcPad gc_pad(int port) {
    if (port < 0 || port >= kGcPorts) return GcPad{};
    return unpack(g_ports[port].state.load(std::memory_order_relaxed));
}
GcPad consume_gc_pad(int port) {
    if (port < 0 || port >= kGcPorts) return GcPad{};
    PadPort& input = g_ports[port];
    GcPad pad = unpack(input.state.load(std::memory_order_acquire));
    if (const LateLook look = g_late_look.load(std::memory_order_acquire)) {
        const uint16_t before = pad.buttons;
        // (What the main thread will find pressed at its next look the game has by now: not twice.)
        if (look(port, pad))
            if (const uint32_t fresh = pad.buttons & ~uint32_t(before) & 0x7FFFu) input.early.fetch_or(fresh, std::memory_order_acq_rel);
    }
    if (input.pressed.load(std::memory_order_acquire) == 0) return pad;
    const uint32_t word = input.pressed.exchange(0, std::memory_order_acq_rel);
    const auto pressed = uint16_t(word & 0x7FFFu);
    const auto left = uint8_t(word >> 16), right = uint8_t(word >> 24);
    if ((pressed & kGcL) && !(pad.buttons & kGcL)) pad.l = std::max(pad.l, left);
    if ((pressed & kGcR) && !(pad.buttons & kGcR)) pad.r = std::max(pad.r, right);
    pad.buttons |= pressed;
    return pad;
}
void gc_rumble(int port, bool on) {
    if (port < 0 || port >= kGcPorts) return;
    if (on) g_motor[port].store(kMotorOn | kMotorUnseen, std::memory_order_relaxed);
    else g_motor[port].fetch_and(uint8_t(~kMotorOn), std::memory_order_relaxed);  // (an unseen one stays to be felt)
}
void set_gc_pad(int port, const GcPad& pad, const GcPad* live) {
    if (port < 0 || port >= kGcPorts) return;
    PadPort& input = g_ports[port];
    if (pad.connected && live && live->connected) {
        const uint16_t buttons = static_cast<uint16_t>(live->buttons & 0x7FFFu);
        uint16_t fresh = static_cast<uint16_t>(buttons & ~input.live_buttons);
        input.live_buttons = buttons;
        // (All of them are over with this look: one it doesn't find was a tap already let go, and must
        // not swallow the next press of that button.)
        if (input.early.load(std::memory_order_acquire))
            fresh = static_cast<uint16_t>(fresh & ~input.early.exchange(0, std::memory_order_acq_rel));
        if (fresh) {
            uint32_t was = input.pressed.load(std::memory_order_relaxed), now = 0;
            do {
                now = presses(static_cast<uint16_t>(was | fresh),
                              std::max(uint8_t(was >> 16), (fresh & kGcL) ? live->l : uint8_t{0}),
                              std::max(uint8_t(was >> 24), (fresh & kGcR) ? live->r : uint8_t{0}));
            } while (!input.pressed.compare_exchange_weak(was, now, std::memory_order_acq_rel, std::memory_order_relaxed));
        }
    } else {
        input.live_buttons = 0;
        input.early.store(0, std::memory_order_relaxed);
        input.pressed.store(0, std::memory_order_relaxed);
    }
    input.state.store(pack(pad), std::memory_order_release);
}
void set_late_look(LateLook look) { g_late_look.store(look, std::memory_order_release); }
bool gc_rumble_wanted(int port) {
    if (port < 0 || port >= kGcPorts) return false;
    using clock = std::chrono::steady_clock;
    static clock::time_point until[kGcPorts];
    const uint8_t motor = g_motor[port].fetch_and(uint8_t(~kMotorUnseen), std::memory_order_relaxed);
    if (motor & kMotorOn) return until[port] = {}, true;
    if (motor & kMotorUnseen) return until[port] = clock::now() + std::chrono::milliseconds(17), true;
    return until[port] != clock::time_point{} && clock::now() < until[port];
}
bool gc_wheel(int port) { return port >= 0 && port < kGcPorts && g_wheel[port].load(std::memory_order_relaxed); }
void set_gc_wheel(int port, bool wheel) {
    if (port >= 0 && port < kGcPorts) g_wheel[port].store(wheel, std::memory_order_relaxed);
}
void set_gc_wheel_axes(int port, const GcWheel& w) {
    if (port < 0 || port >= kGcPorts) return;
    const uint64_t v = !w.real ? 0
                               : uint64_t(uint8_t(w.steer)) | uint64_t(w.gas) << 8 | uint64_t(w.brake) << 16 | uint64_t(1) << 32 |
                                     uint64_t(w.paddle_l) << 33 | uint64_t(w.paddle_r) << 34;
    g_wheel_axes[port].store(v, std::memory_order_relaxed);
}
GcWheel gc_wheel_axes(int port) {
    GcWheel w;
    if (port < 0 || port >= kGcPorts) return w;
    const uint64_t v = g_wheel_axes[port].load(std::memory_order_relaxed);
    w.real = (v >> 32 & 1) != 0;
    w.steer = int8_t(uint8_t(v)), w.gas = uint8_t(v >> 8), w.brake = uint8_t(v >> 16);
    w.paddle_l = (v >> 33 & 1) != 0, w.paddle_r = (v >> 34 & 1) != 0;
    return w;
}
void set_gc_wheel_force(int port, int level) {
    if (port >= 0 && port < kGcPorts) g_wheel_force[port].store(std::clamp(level, -128, 127), std::memory_order_relaxed);
}
int gc_wheel_force(int port) { return port >= 0 && port < kGcPorts ? g_wheel_force[port].load(std::memory_order_relaxed) : 0; }

void fit_controls(BoundControls& bound, const PadShape& shape, bool dpad_steers) {
    // An input at its default place goes to another control.
    const auto move = [&](Control from, uint32_t bit, Control to) {
        const auto same = [bit](const BoundInput& in) { return in.kind == Binding::kPad && in.pad == bit; };
        if (std::erase_if(bound.controls[from], same)) bound.controls[to].push_back({Binding::kPad, bit, -1});
    };
    if (dpad_steers || !shape.stick) {
        move(kCtlUp, host::kPadUp, kCtlStickUp);
        move(kCtlDown, host::kPadDown, kCtlStickDown);
        move(kCtlLeft, host::kPadLeft, kCtlStickLeft);
        move(kCtlRight, host::kPadRight, kCtlStickRight);
    }
    if (shape.wheel) {
        bound.no_dead_zone = true;
        move(kCtlR, host::kPadRT, kCtlA);
        move(kCtlL, host::kPadLT, kCtlB);
    }
    if (shape.wheel || !shape.triggers) move(kCtlZ, host::kPadRB, kCtlR);
}

GcPad map_gc_pad(const BoundControls& bound, const host::PadState& pad, const KeySource& keys, StickFeel feel,
                 unsigned trigger_threshold, uint8_t& clicks) {
    if (!pad.connected && !keys.down && !keys.mouse) {
        clicks &= 0xFCu;
        return {};
    }
    float lx = pad.lx, ly = pad.ly, rx = pad.rx, ry = pad.ry;
    if (pad.connected) {
        if (lx != 0.0f || ly != 0.0f) {
            // (A wheel turns as far as it is turned: its own range and no dead zone.)
            host::stick_deadzone(lx, ly, bound.no_dead_zone ? 0 : std::min(feel.deadzone + bound.more_dead_zone, 90u), bound.no_dead_zone ? 100 : feel.range);
            host::stick_curve(lx, ly, feel.curve);
        }
        if (rx != 0.0f || ry != 0.0f) {
            host::stick_deadzone(rx, ry, std::min(feel.deadzone + bound.more_dead_zone, 90u), feel.range);
            host::stick_curve(rx, ry, feel.curve);
        }
    }
    // How far a control is pressed: the furthest of its inputs.
    const auto amount = [&](Control c) {
        float most = 0.0f;
        for (const BoundInput& in : bound.controls[c]) {
            const float a = in.kind == Binding::kPad     ? (pad.connected ? pad_amount(in.pad, pad, lx, ly, rx, ry) : 0.0f)
                            : in.kind == Binding::kMouse ? (keys.mouse ? 1.0f : 0.0f)
                                                         : (keys.held(in.key) ? 1.0f : 0.0f);
            most = std::max(most, a);
        }
        return std::min(most, 1.0f);
    };
    GcPad out{};
    // A button: a stick's direction or a trigger bound to one presses it where the display says it's
    // pressed (its threshold and hysteresis), which is what pad.buttons holds.
    for (const auto& b : kButtons)
        for (const BoundInput& in : bound.controls[b.control]) {
            const bool on = in.kind == Binding::kPad     ? pad.connected && (pad.buttons & in.pad) != 0
                            : in.kind == Binding::kMouse ? keys.mouse
                                                         : keys.held(in.key);
            if (on) out.buttons |= b.bit;
        }
    const float reach = amount(kCtlGentle) > 0.5f ? 0.5f : 1.0f;
    gc_stick(reach * (amount(kCtlStickRight) - amount(kCtlStickLeft)), reach * (amount(kCtlStickUp) - amount(kCtlStickDown)), out.stick_x, out.stick_y);
    gc_stick(amount(kCtlCRight) - amount(kCtlCLeft), amount(kCtlCUp) - amount(kCtlCDown), out.c_x, out.c_y);
    const float press = float(std::clamp(trigger_threshold, 5u, 95u)) / 100.0f;
    const auto trigger = [&](Control c, uint8_t held, uint16_t bit, uint8_t& value) {
        const float t = amount(c);
        value = t < 0.02f ? uint8_t(0) : uint8_t(std::lround(float(kGcTriggerDead) + t * float(kGcTriggerFull - kGcTriggerDead)));
        const float click_at = (clicks & held) ? host::axis_release_threshold(press, 1.0f) : press;
        if (t > click_at || t >= 1.0f) clicks |= held, out.buttons |= bit;
        else clicks &= uint8_t(~held);
    };
    trigger(kCtlL, 1, kGcL, out.l);
    trigger(kCtlR, 2, kGcR, out.r);
    return out;
}

bool parse_input_script(const std::string& text, std::vector<ScriptStep>& out, std::string& error) {
    static constexpr struct {
        const char* name;
        uint16_t bit;
    } kNames[] = {{"A", kGcA}, {"B", kGcB}, {"X", kGcX}, {"Y", kGcY}, {"Z", kGcZ}, {"L", kGcL}, {"R", kGcR}, {"Start", kGcStart},
                  {"Up", kGcUp}, {"Down", kGcDown}, {"Left", kGcLeft}, {"Right", kGcRight}};
    if (text.contains('\0')) {
        error = "input script contains an embedded NUL";
        return false;
    }
    std::string source = text.starts_with("\xEF\xBB\xBF") ? text.substr(3) : text;
    for (size_t comment = source.find('#'); comment != source.npos;) {
        const auto end = std::min(source.find_first_of("\r\n", comment), source.size());
        std::fill(source.begin() + static_cast<std::ptrdiff_t>(comment), source.begin() + static_cast<std::ptrdiff_t>(end), ' ');
        comment = source.find('#', end);
    }
    const auto trim = [](std::string_view value) {
        const auto first = value.find_first_not_of(" \t");
        if (first == value.npos) return std::string_view{};
        return value.substr(first, value.find_last_not_of(" \t") - first + 1);
    };
    std::vector<ScriptStep> parsed;
    size_t at = 0;
    while (at < source.size()) {
        const size_t end = std::min(source.find_first_of(",\r\n", at), source.size());
        const std::string item(trim(std::string_view(source).substr(at, end - at)));
        at = end + 1;
        if (item.empty()) continue;
        const auto fail = [&](const char* why) {
            error = "\"" + item + "\": " + why;
            return false;
        };
        const size_t sep = item.find('@');
        if (sep == std::string::npos || sep == 0) return fail("expected what@seconds");
        ScriptStep step;
        char* rest = nullptr;
        step.at = qilin::rt::strtod_classic(item.c_str() + sep + 1, &rest);
        if (rest == item.c_str() + sep + 1 || !std::isfinite(step.at) || step.at < 0) return fail("expected a time in seconds after @");
        if (*rest == '+') {
            const char* from = rest + 1;
            step.duration = qilin::rt::strtod_classic(from, &rest);
            if (rest == from || !std::isfinite(step.duration) || step.duration <= 0) return fail("expected a duration in seconds after +");
        }
        if (*rest) return fail("unexpected text after the time");
        if (!qilin::input::valid_press_interval(step.at, step.duration))
            return fail("the press must end at a finite time after it starts");
        const std::string what(trim(std::string_view(item).substr(0, sep)));
        // A whole number in a range, from `from` up to a ':' or the end.
        const auto number = [&](size_t from, long lo, long hi, long& value, size_t& next) {
            char* stop = nullptr;
            if (from >= what.size()) return false;
            value = std::strtol(what.c_str() + from, &stop, 10);
            next = size_t(stop - what.c_str());
            return stop != what.c_str() + from && value >= lo && value <= hi;
        };
        const size_t colon = what.find(':');
        const std::string head = what.substr(0, colon);
        if (what == "Reset") {
            step.reset = true;
        } else if (colon == std::string::npos) {
            auto chord = std::string_view(what);
            for (;;) {
                const size_t plus = chord.find('+');
                const auto part = trim(chord.substr(0, plus));
                const auto binding = std::find_if(std::begin(kNames), std::end(kNames), [&](const auto& entry) { return part == entry.name; });
                if (binding == std::end(kNames)) return fail("isn't a button or chord (for example A+R), Stick:x:y, C:x:y, LT:n, RT:n or Reset");
                step.buttons |= binding->bit;
                if (plus == chord.npos) break;
                chord.remove_prefix(plus + 1);
            }
        } else if (head == "Stick" || head == "C") {
            long x = 0, y = 0;
            size_t next = 0;
            if (!number(colon + 1, -128, 127, x, next) || next >= what.size() || what[next] != ':' ||
                !number(next + 1, -128, 127, y, next) || next != what.size())
                return fail("a stick is Stick:x:y or C:x:y, each from -128 to 127");
            (head == "C" ? step.c : step.stick) = true;
            step.x = int8_t(x), step.y = int8_t(y);
        } else if (head == "LT" || head == "RT") {
            long n = 0;
            size_t next = 0;
            if (!number(colon + 1, 0, 255, n, next) || next != what.size()) return fail("a trigger is LT:n or RT:n, from 0 to 255");
            (head == "LT" ? step.lt : step.rt) = true;
            step.trigger = uint8_t(n);
        } else {
            return fail("isn't a button (A B X Y Z L R Start Up Down Left Right), Stick:x:y, C:x:y, LT:n, RT:n or Reset");
        }
        parsed.push_back(step);
    }
    out = std::move(parsed);
    error.clear();
    return true;
}

void apply_input_script(const std::vector<ScriptStep>& script, double now, GcPad& pad) {
    uint16_t scripted_buttons = 0;
    for (const ScriptStep& s : script) {
        if (!(now >= s.at && now < s.at + s.duration)) continue;
        scripted_buttons |= s.buttons;
        if (s.stick) pad.stick_x = s.x, pad.stick_y = s.y;
        if (s.c) pad.c_x = s.x, pad.c_y = s.y;
        if (s.lt) pad.l = s.trigger;
        if (s.rt) pad.r = s.trigger;
    }
    pad.buttons |= scripted_buttons;
    // A scripted trigger click uses full travel even when a partial pull overlaps it.
    if (scripted_buttons & kGcL) pad.l = 255;
    if (scripted_buttons & kGcR) pad.r = 255;
}

bool script_reset(const std::vector<ScriptStep>& script, double now) {
    for (const ScriptStep& s : script)
        if (s.reset && now >= s.at && now < s.at + s.duration) return true;
    return false;
}

bool reset_held(const std::vector<BoundInput>& bound, const host::PadState* pads, unsigned count, const KeySource& keys) {
    for (const BoundInput& in : bound) {
        if (in.kind == Binding::kMouse && keys.mouse) return true;
        if (in.kind == Binding::kKey && keys.held(in.key)) return true;
        if (in.kind == Binding::kPad)
            for (unsigned p = 0; p < count; ++p)
                if (pads[p].connected && (pads[p].buttons & in.pad)) return true;
    }
    return false;
}

}  // namespace mkdd
