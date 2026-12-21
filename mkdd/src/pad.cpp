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
// The Logitech wheel library (linked into the SDK and used by JUTGamePad
// when SIProbe names a wheel) sits on the SI steering calls: no port ever
// holds a wheel, and they say so.
#include <algorithm>
#include <cstring>
#include <utility>

#include "boot.hpp"
#include "build.hpp"
#include "input.hpp"
#include "later.hpp"
#include "latency.hpp"
#include "os.hpp"
#include "pilot.hpp"
#include "video.hpp"
#if defined(QILIN_ANDROID)
#include "android_touch.hpp"
#endif

namespace mkdd {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

constexpr uint32_t kPorts = 4;
// PAD_ERR_* (pad.h).
constexpr int8_t kErrNone = 0, kErrNoController = -1, kErrNotReady = -2;
// What SIProbe says of a port (si.h): a standard controller, or no answer.
constexpr uint32_t kTypeController = 0x09000000u, kTypeNoResponse = 0x00000008u;
// The buttons a standard controller has: the D-pad, Z, R, L, A, B, X, Y, START.
constexpr uint16_t kButtons = 0x1F7F;
constexpr uint32_t kStatusSize = 12;  // PADStatus has one trailing byte of padding
constexpr uint32_t kStatusError = 10;  // after buttons, four stick bytes, two triggers, and analogue A and B

constexpr uint32_t bit(uint32_t port) { return 0x80000000u >> port; }  // PAD_CHANn_BIT

uint32_t g_enabled = 0, g_resetting = 0;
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
    if (!g_enabled) g_sampling_pending = false;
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
            if (gc_pad(static_cast<int>(port)).connected) {
                if (devices_log()) rt::log("pad: port %u has a controller", port);
                const bool first_port = g_enabled == 0;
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
    watch_guest_values();
    pilot_frame();
    const uint32_t cached = rt::plain_memory(c.r[3], kPorts * kStatusSize);
    const uint32_t status = cached ? cached : c.r[3];
    uint32_t motor = 0;
    for (uint32_t port = 0; port < kPorts; ++port) {
        const uint32_t s = status + port * kStatusSize;
        GcPad p = consume_gc_pad(static_cast<int>(port));
        if (g_resetting & bit(port)) {
            write_error(s, kErrNotReady);
        } else if (!(g_enabled & bit(port))) {
            write_error(s, kErrNoController);
        } else if (!p.connected) {
            disable(port);
            write_error(s, kErrNoController);
        } else {
#if defined(QILIN_ANDROID)
            if (port == 0) android_touch::apply(p);
#endif
            if (port == 0 && pilot_pad(p)) latency::probe_apply(p);  // (MKDD_LATENCY's press, through the pilot's)
            if (port == 0) latency::pad_read(p);
            write_status(s, p);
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
    c.r[3] = gc_pad(static_cast<int>(port)).connected ? kTypeController : kTypeNoResponse;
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
    if (g_enabled) note_deadline(g_next_sampling);
}

void SISetSamplingRate(Cpu& c) {
    g_sample_rate = std::min(c.r[3], 11u);
    update_sampling_period(false);
}
void SIRefreshSamplingRate(Cpu&) { update_sampling_period(false); }

void poll_sampling() {
    if (!g_steering_sampling || !g_enabled) return;
    update_sampling_period(false);
    const uint64_t now = time_base();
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
uint64_t sampling_deadline() { return g_steering_sampling && g_enabled ? g_next_sampling : UINT64_MAX; }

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
            guest_callback(cc, fn, port, static_cast<uint32_t>(kErrNoController));
        });
    }
    c.r[3] = 0;
}
void SIReadSteering(Cpu& c) {  // (port, status*) -> err; the status's err is its ninth byte
    port_of(c, "SIReadSteering");
    if (c.r[4]) rt::write8(c, c.r[4] + 8, static_cast<uint8_t>(kErrNoController));
    c.r[3] = static_cast<uint32_t>(kErrNoController);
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
void SIControlSteering(Cpu& c) { port_of(c, "SIControlSteering"); }  // (port, command, force): nothing to command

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
