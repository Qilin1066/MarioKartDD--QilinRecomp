// The controller library's replacements (dolphin/pad, and the serial
// interface below it, dolphin/si): four controller ports, each a standard
// GameCube controller while the host has one for it (input.hpp: the player's
// pad or keyboard through the host's bindings), empty otherwise.
//
// Replaced at the library's API, so there is no serial hardware: the game's
// JUTGamePad (lifted) calls PADRead once a frame and does the rest itself,
// including the SDK's clamps (PADClamp, PADClampCircle: pure, lifted).
//
// A port follows the SDK's states. It starts disabled; PADInit, PADReset and
// PADRecalibrate reset the ports named, one after the other, and a port with
// a controller is enabled when its reset ends. Until then PADRead reports it
// as not ready; a disabled port reads as "no controller", which is what makes
// the game reset it again, so a controller plugged in later is found on the
// game's next try. One that goes away is disabled by the read that misses it.
//
// The Logitech Speed Force wheel: the wheel library (linked into the SDK,
// allsrc.c's LG*, lifted) opens a wheel on a port where SIProbe names one
// (JUTGamePad::read, 8001DD10; Wheels::ReadAll, 80024120), through the SI
// steering calls below. A port the settings make a wheel (input.hpp's
// gc_wheel) answers as one: it isn't a controller to the PAD library, and
// SIReadSteering reports it from the port's controls, as the wheel's own
// report: the buttons in the controller's bit layout (CButton::update for
// LGPosition, 8001E764, takes them as such), a misc byte whose 0x08 says the
// pedals are plugged in (HandlePedals, 800F82BC), the steering -128..127, the
// gas and brake pedals and the two paddles 0..255. The library calibrates
// each from the range it has seen (CookValues, 800F8708), as for a real wheel.
// Its force feedback (SIControlSteering: 0x600 with a level, 0x400 off) is the
// controller's rumble.
#include <algorithm>
#include <cstring>
#include <utility>

#include "android_touch.hpp"
#include "boot.hpp"
#include "build.hpp"
#include "driving.hpp"
#include "hud.hpp"
#include "input.hpp"
#include "later.hpp"
#include "latency.hpp"
#include "os.hpp"
#include "lap_book.hpp"
#include "phone.hpp"
#include "race_readouts.hpp"
#include "pilot.hpp"
#include "video.hpp"

namespace mkdd {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

constexpr uint32_t kPorts = 4;
// PAD_ERR_* (pad.h).
constexpr int8_t kErrNone = 0, kErrNoController = -1, kErrNotReady = -2;
// What SIProbe says of a port (si.h): a standard controller, or no answer.
constexpr uint32_t kTypeController = 0x09000000u, kTypeNoResponse = 0x00000008u, kTypeSteering = 0x08000000u;  // SI_GC_STEERING
// The buttons a standard controller has: the D-pad, Z, R, L, A, B, X, Y, START.
constexpr uint16_t kButtons = 0x1F7F;
constexpr uint32_t kStatusSize = 12;  // PADStatus has one trailing byte of padding
constexpr uint32_t kStatusError = 10;  // after buttons, four stick bytes, two triggers, and analogue A and B

constexpr uint32_t bit(uint32_t port) { return 0x80000000u >> port; }  // PAD_CHANn_BIT

uint32_t g_enabled = 0, g_resetting = 0;
uint32_t g_steering_on = 0;  // ports whose wheel the library opened (a reset answered), polled by the sampling
bool wheel_at(uint32_t port) { return gc_wheel(static_cast<int>(port)) && gc_pad(static_cast<int>(port)).connected; }
bool any_polled() { return (g_enabled | g_steering_on) != 0; }
uint32_t g_analog_mode = 3;
uint64_t g_reset_free = 0;  // when the reset in flight ends: the next one starts then
bool g_sampling_pending = false;
void update_sampling_period(bool restart);

// A reset asks the port what is there and, of a controller, its origin: two
// short transfers, about a millisecond together (an estimate, not measured).
uint64_t reset_ticks() { return ticks_from_us(1000); }

void disable(uint32_t port) {
    if (devices_log() && (g_enabled & bit(port))) rt::log("pad: port %u disabled", port);
    g_enabled &= ~bit(port);
    if (!any_polled()) g_sampling_pending = false;
    gc_rumble(static_cast<int>(port), false);
}

void reset(uint32_t mask) {
    mask &= 0xF0000000u & ~g_resetting;
    for (uint32_t port = 0; port < kPorts; ++port) {
        if (!(mask & bit(port))) continue;
        g_resetting |= bit(port);
        disable(port);
        const uint64_t now = time_base();
        g_reset_free = std::max(g_reset_free, now) + reset_ticks();
        run_after(g_reset_free - now, [port](Cpu&) {
            g_resetting &= ~bit(port);
            // A wheel answers the PAD library's reset as a steering type: not a controller, so
            // the port stays disabled for it (the wheel library opens it instead).
            if (gc_pad(static_cast<int>(port)).connected && !gc_wheel(static_cast<int>(port))) {
                if (devices_log()) rt::log("pad: port %u has a controller", port);
                const bool first_port = !any_polled();
                g_enabled |= bit(port);
                if (first_port) update_sampling_period(true);
            }
        });
    }
}

// A stick or trigger the controller sends with four bits in this analogue mode.
uint8_t coarse(uint8_t v) { return v & 0xF0; }
int8_t coarse_stick(int8_t v) { return static_cast<int8_t>(coarse(static_cast<uint8_t>(v + 128)) - 128); }

// PADSetAnalogMode chooses what the controller's last four bytes carry: the C
// stick, the triggers and the pressure of A and B, at eight bits or four. A
// standard controller's A and B have no pressure sensors and read 0.
void write_status(uint32_t s, const GcPad& p) {
    int8_t cx = p.c_x, cy = p.c_y;
    uint8_t l = p.l, r = p.r;
    switch (g_analog_mode) {
    case 1: cx = coarse_stick(cx), cy = coarse_stick(cy); break;
    case 2: cx = coarse_stick(cx), cy = coarse_stick(cy), l = coarse(l), r = coarse(r); break;
    case 3: break;
    case 4: l = r = 0; break;
    default: l = coarse(l), r = coarse(r); break;  // 0, 5, 6, 7 (and what a controller makes of a mode it doesn't know)
    }
    rt::poke16(s, p.buttons & kButtons);
    rt::poke8(s + 2, static_cast<uint8_t>(p.stick_x));
    rt::poke8(s + 3, static_cast<uint8_t>(p.stick_y));
    rt::poke8(s + 4, static_cast<uint8_t>(cx));
    rt::poke8(s + 5, static_cast<uint8_t>(cy));
    rt::poke8(s + 6, l);
    rt::poke8(s + 7, r);
    rt::poke8(s + 8, 0);
    rt::poke8(s + 9, 0);
    rt::poke8(s + kStatusError, static_cast<uint8_t>(kErrNone));
}
void write_error(uint32_t s, int8_t err) {
    std::memset(rt::guest_ptr(s), 0, kStatusError);
    rt::poke8(s + kStatusError, static_cast<uint8_t>(err));
}

uint32_t port_of(Cpu& c, const char* who) {
    if (c.r[3] >= kPorts) rt::fatal(&c, "%s: there is no controller port %u", who, c.r[3]);
    return c.r[3];
}

// ---- PAD
void PADInit(Cpu& c) {  // -> TRUE; the first call resets every port
    static bool done = false;
    if (!done) reset(0xF0000000u);
    done = true;
    c.r[3] = 1;
}
void PADReset(Cpu& c) {  // (mask) -> TRUE
    reset(c.r[3]);
    c.r[3] = 1;
}
void PADRecalibrate(Cpu& c) {  // (mask) -> TRUE: a reset that also takes the sticks' rest position anew
    reset(c.r[3]);
    c.r[3] = 1;
}
void PADRead(Cpu& c) {  // (PADStatus[4]) -> the ports whose controllers can rumble
    phone::frame_work();
    watch_guest_values();
    pilot_frame();
    const uint32_t cached = rt::plain_memory(c.r[3], kPorts * kStatusSize);
    const uint32_t status = cached ? cached : c.r[3];
    uint32_t motor = 0;
    const TouchRace race = android_touch::race_now();
    const bool driven = touch_can_accelerate(race);
    hud::set_driven(driven);
    readouts::g_driving.store(race_display_up(race), std::memory_order_relaxed);
    laps::watch();
    static driving::OpeningSkip skips;
    static const uint32_t application = build::at_if_sure("msGameApp__6AppMgr");
    for (uint32_t port = 0; port < kPorts; ++port) {
        const uint32_t s = status + port * kStatusSize;
        GcPad p = consume_gc_pad(static_cast<int>(port));
        if (g_resetting & bit(port)) {
            write_error(s, kErrNotReady);
        } else if (!(g_enabled & bit(port))) {
            write_error(s, kErrNoController);
        } else if (!p.connected || gc_wheel(static_cast<int>(port))) {  // gone, or the port made a wheel since
            disable(port);
            write_error(s, kErrNoController);
        } else {
            if (port == 0) android_touch::apply(p);
            if (port == 0 && pilot_pad(p)) latency::probe_apply(p);  // (MKDD_LATENCY's press, through the pilot's)
            driving::apply(static_cast<int>(port), p, driven, frame_count());
            if (port == 0 && skips.press(driving::skips_opening(), application ? rt::peek32(application) : 0, frame_count())) p.buttons |= kGcStart;
            if (port == 0) latency::pad_read(p);
            write_status(s, p);
            readouts::g_pressed[port].store(readouts::packed(p), std::memory_order_relaxed);
            if (port == 0) pilot_status(s);
            motor |= bit(port);
        }
    }
    c.r[3] = motor;
}
void PADControlMotor(Cpu& c) {  // (port, command): 0 stop, 1 rumble, 2 stop hard
    const uint32_t port = port_of(c, "PADControlMotor");
    if (devices_log()) {
        static uint32_t last[kPorts] = {~0u, ~0u, ~0u, ~0u};
        if (last[port] != c.r[4]) rt::log("pad: port %u motor %u%s", port, c.r[4], g_enabled & bit(port) ? "" : " (no controller)");
        last[port] = c.r[4];
    }
    if (g_enabled & bit(port)) gc_rumble(static_cast<int>(port), c.r[4] == 1);
}
// (spec): how the SDK unpacks old controllers' reports. PADRead fills the status
// from the host's controllers in the final format whatever the spec, so it changes nothing.
void PADSetSpec(Cpu&) {}
void PADSetAnalogMode(Cpu& c) {  // (mode): as in the SDK, every port is disabled until its next reset
    g_analog_mode = c.r[3];
    for (uint32_t port = 0; port < kPorts; ++port)
        if (g_enabled & bit(port)) disable(port);
}

// ---- SI
void SIInit(Cpu&) {}
void SIProbe(Cpu& c) {  // (port) -> its device's type
    const uint32_t port = port_of(c, "SIProbe");
    c.r[3] = wheel_at(port) ? kTypeSteering : gc_pad(static_cast<int>(port)).connected ? kTypeController : kTypeNoResponse;
}
// ---- the steering wheel. Its sampling callback runs on the serial interface's
// polling interrupt, while any port is being polled.
uint32_t g_steering_sampling = 0, g_steering_reset[kPorts] = {};
uint32_t g_sample_rate = 0;
uint64_t g_next_sampling = 0, g_sampling_period = 0;
bool g_sampling_source = false, g_sampling_posted = false;

// The SDK translates its millisecond setting into a number of polls per field.
// Use uniform spacing across the nominal field.
void update_sampling_period(bool restart) {
    if (!g_steering_sampling) return;
    constexpr uint8_t ntsc_polls[] = {2, 19, 9, 6, 5, 4, 3, 3, 3, 2, 2, 2};
    constexpr uint8_t pal_polls[] = {2, 21, 11, 7, 6, 5, 4, 3, 3, 3, 3, 2};
    const uint64_t period = vi_pal50() ? kTimerHz / (50 * pal_polls[g_sample_rate]) : kTimerHz * 1001 / (60000 * ntsc_polls[g_sample_rate]);
    if (!restart && period == g_sampling_period) return;
    g_sampling_period = period;
    g_next_sampling = time_base() + period;
    if (any_polled()) note_deadline(g_next_sampling);
}

void SISetSamplingRate(Cpu& c) {
    g_sample_rate = std::min(c.r[3], 11u);
    update_sampling_period(false);
}
void SIRefreshSamplingRate(Cpu&) { update_sampling_period(false); }

void poll_sampling() {
    if (!g_steering_sampling || !any_polled()) return;
    update_sampling_period(false);
    const uint64_t now = poll_now();
    if (now < g_next_sampling) return;
    g_next_sampling += g_sampling_period;
    if (g_next_sampling <= now) g_next_sampling = now + g_sampling_period;  // skip polls missed while the host was stalled
    // SI's read-status interrupt stays asserted until delivered. Further polls while
    // interrupts are masked update the timing without queuing duplicate callbacks.
    g_sampling_pending = true;
    if (g_sampling_posted) return;
    g_sampling_posted = true;
    post_interrupt([](Cpu& c) {
        g_sampling_posted = false;
        if (std::exchange(g_sampling_pending, false))
            guest_callback(c, g_steering_sampling, 0, 0);
    });
}
uint64_t sampling_deadline() { return g_steering_sampling && any_polled() ? g_next_sampling : UINT64_MAX; }

void SIResetSteeringAsync(Cpu& c) {  // (port, callback(port, err)) -> 0, or -2 while one is in flight
    const uint32_t port = port_of(c, "SIResetSteeringAsync"), cb = c.r[4];
    if (devices_log()) rt::log("pad: wheel reset asked of port %u", port);
    if (g_steering_reset[port]) {
        c.r[3] = static_cast<uint32_t>(kErrNotReady);
        return;
    }
    if (cb) {
        g_steering_reset[port] = cb;
        run_after(reset_ticks(), [port](Cpu& cc) {
            const uint32_t fn = g_steering_reset[port];
            g_steering_reset[port] = 0;
            const bool wheel = wheel_at(port);
            if (wheel) {
                const bool first = !any_polled();
                g_steering_on |= bit(port);
                if (first) update_sampling_period(true);
            } else {
                g_steering_on &= ~bit(port);
            }
            if (devices_log()) rt::log("pad: port %u %s", port, wheel ? "has the steering wheel" : "has no wheel");
            guest_callback(cc, fn, port, static_cast<uint32_t>(wheel ? kErrNone : kErrNoController));
        });
    }
    c.r[3] = 0;
}
// The wheel's report from the port's controls (the settings' device = wheel): the stick's left and
// right steer, A and B are the gas and brake pedals (all the way), L and R the paddles, by their
// travel and their clicks.
constexpr int kStickFull = 100;  // a stick all the way, as input_map.hpp's kGcStickFull gives it
void SIReadSteering(Cpu& c) {  // (port, status*) -> err; the status's err is its ninth byte
    const uint32_t port = port_of(c, "SIReadSteering"), s = c.r[4];
    int8_t err = kErrNone;
    if (!(g_steering_on & bit(port))) {
        err = kErrNoController;  // not opened: the SDK's "not enabled" answer
    } else if (!wheel_at(port)) {
        g_steering_on &= ~bit(port);  // unplugged, or made a controller again
        if (!any_polled()) g_sampling_pending = false;
        gc_rumble(static_cast<int>(port), false);
        set_gc_wheel_force(static_cast<int>(port), 0);
        err = kErrNoController;
    } else if (s) {
        const GcPad p = gc_pad(static_cast<int>(port));
        // A real wheel (a PC wheel on the port) gives its own steering, pedals and paddles; a
        // controller's stick, A and B, and L and R stand in for them.
        const GcWheel w = gc_wheel_axes(static_cast<int>(port));
        const int steer = w.real ? w.steer : std::clamp(int(p.stick_x) * 127 / kStickFull, -128, 127);
        const uint8_t gas = std::max<uint8_t>(w.real ? w.gas : 0, (p.buttons & 0x0100) ? 0xFF : 0x00);    // A
        const uint8_t brake = std::max<uint8_t>(w.real ? w.brake : 0, (p.buttons & 0x0200) ? 0xFF : 0x00);  // B
        rt::write16(c, s, p.buttons & kButtons);
        rt::write8(c, s + 2, 0x08);  // the pedals plugged in
        rt::write8(c, s + 3, static_cast<uint8_t>(static_cast<int8_t>(steer)));
        rt::write8(c, s + 4, gas);
        rt::write8(c, s + 5, brake);
        rt::write8(c, s + 6, w.real ? (w.paddle_l ? 0xFF : 0x00) : p.l);  // the left paddle
        rt::write8(c, s + 7, w.real ? (w.paddle_r ? 0xFF : 0x00) : p.r);  // the right paddle
    }
    if (s) rt::write8(c, s + 8, static_cast<uint8_t>(err));
    c.r[3] = static_cast<uint32_t>(static_cast<int32_t>(err));
}
void SISetSteeringSamplingCallback(Cpu& c) {  // (callback) -> the one before
    const uint32_t was = g_steering_sampling;
    g_steering_sampling = c.r[3];
    if (g_steering_sampling && !g_sampling_source) {
        g_sampling_source = true;
        add_timer_source(poll_sampling, sampling_deadline);
    }
    if (g_steering_sampling) update_sampling_period(was == 0);
    else g_sampling_pending = false;
    c.r[3] = was;
}
// (port, control, level): the wheel's motor. 0x600 drives it at `level` (-128 to 127, a constant
// force one way or the other), 0x400 stops it (SimThread_Step, 800FA134). The force is the
// controller's rumble while it is strong enough to feel.
void SIControlSteering(Cpu& c) {
    const uint32_t port = port_of(c, "SIControlSteering"), control = c.r[4];
    const int32_t level = static_cast<int32_t>(c.r[5]);
    if (!(g_steering_on & bit(port))) return;
    const bool on = (control & 0x600u) == 0x600u && (level >= 24 || level <= -24);
    if (devices_log()) {
        static bool last[kPorts] = {};
        if (last[port] != on) rt::log("pad: port %u wheel force %s (level %d)", port, on ? "on" : "off", level);
        last[port] = on;
    }
    gc_rumble(static_cast<int>(port), on);
    set_gc_wheel_force(static_cast<int>(port), (control & 0x600u) == 0x600u ? level : 0);  // (a real wheel's motor: main.cpp)
}

const build::Native kReplacements[] = {
    {"PADReset", PADReset},
    {"PADRecalibrate", PADRecalibrate},
    {"PADInit", PADInit},
    {"PADRead", PADRead},
    {"PADControlMotor", PADControlMotor},
    {"PADSetSpec", PADSetSpec},
    {"PADSetAnalogMode", PADSetAnalogMode},
    {"SIInit", SIInit},
    {"SIProbe", SIProbe},
    {"SISetSamplingRate", SISetSamplingRate},
    {"SIRefreshSamplingRate", SIRefreshSamplingRate},
    {"SIResetSteeringAsync", SIResetSteeringAsync},
    {"SIReadSteering", SIReadSteering},
    {"SISetSteeringSamplingCallback", SISetSteeringSamplingCallback},
    {"SIControlSteering", SIControlSteering},
};

}  // namespace

std::span<const rt::Provided> pad_replacements() {
    static std::vector<rt::Provided> at;  // (the running build's addresses)
    return build::resolve(kReplacements, at);
}

}  // namespace mkdd
