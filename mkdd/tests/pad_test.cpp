// The controller replacements (pad.cpp) over synthetic guest memory: ports
// coming and going through the SDK's reset protocol, the status PADRead
// assembles from the host's GcPad, rumble, and the wheel calls saying "none".
#include <cstring>

#include "builds.hpp"
#include "boot.hpp"
#include "input.hpp"
#include "device_harness.hpp"

namespace rt = qilin::rt;
using namespace harness;

namespace {
mkdd::GcPad pads[4] = {};
bool rumble[4] = {};
bool wheel[4] = {};
mkdd::GcWheel real[4] = {};
int force[4] = {};
bool pal50 = false;
}
namespace mkdd {
GcPad gc_pad(int port) { return pads[port]; }
GcPad consume_gc_pad(int port) { return gc_pad(port); }
void gc_rumble(int port, bool on) { rumble[port] = on; }
bool gc_wheel(int port) { return wheel[port]; }
GcWheel gc_wheel_axes(int port) { return real[port]; }
void set_gc_wheel_force(int port, int level) { force[port] = level; }
void pilot_frame() {}  // (pilot.hpp: no pilot here)
bool pilot_pad(GcPad&) { return false; }
void pilot_status(uint32_t) {}
bool vi_pal50() { return pal50; }
}

int main() {
    qilin::set_running_build(*qilin::build_named("GM4E01"));  // the natives' places: the supported build's (builds.hpp)
    rt::init({{}, {}});
    auto cpu = rt::new_cpu();
    constexpr uint32_t status = 0x80100000, steering = 0x80100100;
    constexpr uint32_t uncached = 0x40000000u;
    const auto call = [&](const char* name, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0) {
        cpu.r[3] = a, cpu.r[4] = b, cpu.r[5] = c;
        for (const auto& r : mkdd::pad_replacements())
            if (std::strcmp(name, r.name) == 0) { r.fn(cpu); return cpu.r[3]; }
        std::fprintf(stderr, "unknown replacement: %s\n", name);
        ++failures;
        return 0xDEADBEEFu;
    };
    const auto err = [&](uint32_t port) { return static_cast<int8_t>(*rt::guest_ptr(status + port * 12 + 10)); };
    const auto read = [&](uint32_t alias = 0) { std::memset(rt::guest_ptr(status), 0xAA, 48); return call("PADRead", status | alias); };

    pads[0] = {true, 0xFFFF, -128, 127, -37, 90, 0x7B, 0xFF};
    check(read() == 0 && err(0) == -1 && err(3) == -1, "before PADInit every port reads as no controller");
    check(*rt::guest_ptr(status + 11) == 0xAA && *rt::guest_ptr(status + 47) == 0xAA,
          "a disconnected port leaves the status padding unchanged");
    call("PADSetSpec", 5);
    check(call("PADInit") == 1, "PADInit succeeds");
    check(read() == 0 && err(0) == -2 && err(1) == -2 && err(2) == -2 && err(3) == -2, "ports are not ready while they reset");
    check(rt::peek16(status) == 0 && *rt::guest_ptr(status + 2) == 0, "a port that isn't ready reads as zeros");
    check(*rt::guest_ptr(status + 11) == 0xAA, "a resetting port leaves the status padding unchanged");
    advance(cpu, ms(1));
    check(read() == 0x80000000u && err(0) == 0 && err(1) == -2, "ports finish their resets one after the other");
    advance(cpu, ms(5));
    check(read() == 0x80000000u && err(0) == 0 && err(1) == -1 && err(2) == -1 && err(3) == -1,
          "the port with a controller is enabled and can rumble; the others are empty");
    check(rt::peek16(status) == 0x1F7F, "only a controller's own buttons are reported");
    check(static_cast<int8_t>(*rt::guest_ptr(status + 2)) == -128 && static_cast<int8_t>(*rt::guest_ptr(status + 3)) == 127 &&
          static_cast<int8_t>(*rt::guest_ptr(status + 4)) == -37 && static_cast<int8_t>(*rt::guest_ptr(status + 5)) == 90,
          "sticks pass through signed");
    check(*rt::guest_ptr(status + 6) == 0x7B && *rt::guest_ptr(status + 7) == 0xFF && *rt::guest_ptr(status + 8) == 0 && *rt::guest_ptr(status + 9) == 0,
          "default analogue mode 3 gives eight-bit triggers and zero pressure on A and B");
    check(*rt::guest_ptr(status + 11) == 0xAA, "a status is twelve bytes with one of padding, left alone");
    check(read(uncached) == 0x80000000u && rt::peek16(status) == 0x1F7F && err(0) == 0 && err(1) == -1 &&
              *rt::guest_ptr(status + 23) == 0xAA,
          "PADRead writes connected and disconnected statuses through the uncached MEM1 mirror");

    call("PADControlMotor", 0, 1);
    check(rumble[0], "rumble starts on an enabled port");
    call("PADControlMotor", 0, 2);
    check(!rumble[0], "stop hard stops it");
    call("PADControlMotor", 1, 1);
    check(!rumble[1], "an empty port has no motor to start");

    // A second controller is plugged in: found by the reset the game issues on "no controller".
    pads[1] = {true, 0x0100, 5, -5, 0, 0, 0, 0};
    check(read() == 0x80000000u && err(1) == -1, "a new controller isn't seen until its port is reset");
    check(call("PADReset", 0x40000000u) == 1 && (read(), err(1)) == -2 && err(0) == 0, "PADReset makes only that port not ready");
    advance(cpu, ms(1));
    check(read() == 0xC0000000u && err(1) == 0 && rt::peek16(status + 12) == 0x0100, "the new controller reads after its reset");

    // The first is pulled out while it rumbles.
    call("PADControlMotor", 0, 1);
    pads[0].connected = false;
    check(read() == 0x40000000u && err(0) == -1 && !rumble[0], "a controller that goes reads as none, and its rumble stops");
    pads[0].connected = true;
    check((read(), err(0)) == -1, "and stays disabled until reset");
    call("PADRecalibrate", 0x80000000u);
    advance(cpu, ms(1));
    check((read(), err(0)) == 0, "PADRecalibrate brings it back like a reset");

    // The other analogue modes send some fields with four bits.
    call("PADSetAnalogMode", 0);
    check(read() == 0 && err(0) == -1 && err(1) == -1, "changing the analogue mode disables every port, as the SDK does");
    call("PADReset", 0xC0000000u);
    advance(cpu, ms(2));
    check((read(), err(0)) == 0 && *rt::guest_ptr(status + 6) == 0x70 && *rt::guest_ptr(status + 7) == 0xF0 &&
          static_cast<int8_t>(*rt::guest_ptr(status + 4)) == -37, "mode 0: triggers at four bits, the C stick at eight");
    call("PADSetAnalogMode", 1);
    call("PADReset", 0x80000000u);
    advance(cpu, ms(1));
    check((read(), err(0)) == 0 && *rt::guest_ptr(status + 6) == 0x7B && static_cast<int8_t>(*rt::guest_ptr(status + 4)) == -48 &&
          static_cast<int8_t>(*rt::guest_ptr(status + 5)) == 80, "mode 1: the C stick at four bits, triggers at eight");
    call("PADSetAnalogMode", 4);
    call("PADReset", 0x80000000u);
    advance(cpu, ms(1));
    check((read(), err(0)) == 0 && *rt::guest_ptr(status + 6) == 0 && *rt::guest_ptr(status + 7) == 0, "mode 4: no triggers");

    check(call("SIProbe", 0) == 0x09000000u && call("SIProbe", 2) == 0x00000008u, "SIProbe: a standard controller, or no response");

    // The wheel library's calls: no wheel anywhere.
    callbacks.clear();
    check(call("SIResetSteeringAsync", 2, 0x80200000u) == 0 && callbacks.empty(), "a wheel reset is accepted and answers later");
    check(static_cast<int32_t>(call("SIResetSteeringAsync", 2, 0x80200000u)) == -2, "a second reset of the port meanwhile is refused");
    advance(cpu, ms(2));
    check(callbacks.size() == 1 && callbacks[0].fn == 0x80200000u && callbacks[0].a0 == 2 && callbacks[0].a1 == 0xFFFFFFFFu,
          "the reset's callback says: no controller");
    std::memset(rt::guest_ptr(steering), 0, 16);
    check(static_cast<int32_t>(call("SIReadSteering", 1, steering)) == -1 && *rt::guest_ptr(steering + 8) == 0xFF && *rt::guest_ptr(steering) == 0,
          "reading a wheel gives the error and nothing else");
    *rt::guest_ptr(steering + 8) = 0;
    check(static_cast<int32_t>(call("SIReadSteering", 1, steering | uncached)) == -1 && *rt::guest_ptr(steering + 8) == 0xFF,
          "the steering status error is written through the uncached MEM1 mirror");
    callbacks.clear();
    check(call("SISetSteeringSamplingCallback", 0x80200040u) == 0, "the sampling callback is set (none before)");
    check(last_noted_deadline == now + mkdd::kTimerHz * 1001 / 120000,
          "registering the first callback immediately publishes the SI sampling deadline");
    advance(cpu, ms(100));
    check(callbacks.size() >= 11 && callbacks.size() <= 13 && callbacks[0].fn == 0x80200040u, "it runs twice a field while a port is polled");
    callbacks.clear();
    const uint64_t unmask = now + ms(100);
    while (now < unmask) {
        now = std::min(unmask, next_deadline());
        for (auto& source : sources) source.first();  // hardware runs while interrupt delivery is masked
    }
    check(callbacks.empty() && pending.size() == 1, "SI polling keeps a single pending interrupt while delivery is masked");
    deliver(cpu);
    check(callbacks.size() == 1 && callbacks[0].at == unmask, "restoring interrupt delivery runs the pending sample once");
    advance(cpu, ms(25));
    check(callbacks.size() >= 3 && callbacks.size() <= 4, "sampling resumes at the normal rate without a burst");
    check(call("SISetSteeringSamplingCallback", 0) == 0x80200040u, "and is returned when replaced");
    callbacks.clear();
    advance(cpu, ms(100));
    check(callbacks.empty(), "no sampling without a callback");

    call("SISetSamplingRate", 2);
    call("SISetSteeringSamplingCallback", 0x80200040u);
    constexpr auto ntsc_period = mkdd::kTimerHz * 1001 / (60000 * 9);
    check(next_deadline() == now + ntsc_period && last_noted_deadline == now + ntsc_period,
          "the two-millisecond choice uses nine SI polls per NTSC field");
    advance(cpu, ntsc_period * 9);
    check(callbacks.size() == 9, "the changed rate drives actual steering callbacks");
    callbacks.clear();

    pal50 = true;
    call("SIRefreshSamplingRate");
    constexpr auto pal_period = mkdd::kTimerHz / (50 * 11);
    check(next_deadline() == now + pal_period && last_noted_deadline == now + pal_period,
          "refreshing for PAL keeps the requested rate and uses eleven polls per 50 Hz field");
    advance(cpu, pal_period * 11);
    check(callbacks.size() == 11, "PAL steering callbacks follow the PAL cadence");
    callbacks.clear();

    pal50 = false;
    deliver(cpu);
    check(next_deadline() == now + ntsc_period, "an active PAL to EuRGB60 mode change retimes sampling automatically");
    call("SISetSamplingRate", UINT32_MAX);
    check(next_deadline() == now + mkdd::kTimerHz * 1001 / 120000, "rates above eleven milliseconds use the last SDK setting");

    call("PADSetAnalogMode", 4);
    advance(cpu, ms(100));
    check(callbacks.empty() && next_deadline() == UINT64_MAX, "sampling waits when all PAD ports are disabled");
    call("PADReset", 0x80000000u);
    advance(cpu, ms(1));
    check(callbacks.empty() && last_noted_deadline == now + mkdd::kTimerHz * 1001 / 120000,
          "the first reenabled port publishes a fresh poll instead of dispatching a stale one");
    advance(cpu, mkdd::kTimerHz * 1001 / 120000);
    check(callbacks.size() == 1 && callbacks[0].at == now, "the resumed callback arrives at the new deadline");

    constexpr uint32_t replacement = 0x80200060u;
    const uint64_t scheduled_poll = next_deadline();
    callbacks.clear();
    advance(cpu, (scheduled_poll - now) / 2);
    check(call("SISetSteeringSamplingCallback", replacement) == 0x80200040u && next_deadline() == scheduled_poll,
          "replacing the steering callback preserves the active poll deadline");
    advance(cpu, scheduled_poll - now);
    check(callbacks.size() == 1 && callbacks[0].fn == replacement && callbacks[0].at == scheduled_poll,
          "the new callback runs at the original poll time");

    const auto poll_while_masked = [&] {
        now = next_deadline();
        for (const auto& source : sources) source.first();
    };
    callbacks.clear();
    poll_while_masked();
    call("SISetSteeringSamplingCallback", 0);
    call("SISetSteeringSamplingCallback", replacement);
    deliver(cpu);
    check(callbacks.empty(), "unregistering cancels an undelivered sample even if a callback is then reinstalled");
    callbacks.clear();
    advance(cpu, next_deadline() - now);
    check(callbacks.size() == 1 && callbacks[0].fn == replacement, "a fresh sample still reaches the reinstalled callback");

    callbacks.clear();
    poll_while_masked();
    call("SISetSteeringSamplingCallback", 0);
    call("SISetSteeringSamplingCallback", replacement);
    poll_while_masked();
    check(pending.size() == 1, "a fresh poll can reuse the pending interrupt delivery");
    deliver(cpu);
    check(callbacks.size() == 1 && callbacks[0].fn == replacement, "the fresh poll survives the cancelled sample's queued delivery");

    callbacks.clear();
    poll_while_masked();
    call("PADSetAnalogMode", 4);
    deliver(cpu);
    check(callbacks.empty(), "disabling the last port drops the pending steering sample");

    // A port made the wheel (device = wheel): SIProbe names it, the PAD library sees no controller,
    // the wheel library's reset opens it, and its reads are the wheel's report from the controls.
    pads[3] = {true, 0x0100 | 0x0040 | 0x1000, -100, 0, 0, 0, 200, 30};
    wheel[3] = true;
    check(call("SIProbe", 3) == 0x08000000u, "SIProbe names the wheel on its port");
    call("PADReset", 0x80000000u >> 3);
    advance(cpu, ms(2));
    check((read(), err(3)) == -1, "the PAD library finds no controller where the wheel is");
    callbacks.clear();
    call("SIResetSteeringAsync", 3, 0x80200000u);
    advance(cpu, ms(2));
    check(callbacks.size() == 1 && callbacks[0].a0 == 3 && callbacks[0].a1 == 0, "the wheel's reset succeeds");
    callbacks.clear();
    std::memset(rt::guest_ptr(steering), 0xAA, 16);
    check(call("SIReadSteering", 3, steering) == 0 && *rt::guest_ptr(steering + 8) == 0, "the open wheel reads");
    check(rt::peek16(steering) == (0x0100 | 0x0040 | 0x1000) && *rt::guest_ptr(steering + 2) == 0x08,
          "its buttons in the controller's layout, the pedals plugged in");
    check(static_cast<int8_t>(*rt::guest_ptr(steering + 3)) == -127 && *rt::guest_ptr(steering + 4) == 0xFF && *rt::guest_ptr(steering + 5) == 0,
          "the stick all the way left steers all the way; A is the gas pedal down, B's brake up");
    check(*rt::guest_ptr(steering + 6) == 200 && *rt::guest_ptr(steering + 7) == 30, "L and R are the paddles");
    advance(cpu, ms(50));
    check(!callbacks.empty(), "the steering sampling runs while only the wheel is polled");
    // A PC wheel on the port: its own steering, its pedals by their travel, its paddles.
    real[3] = {true, 64, 0x80, 0x20, true, false};
    call("SIReadSteering", 3, steering);
    check(static_cast<int8_t>(*rt::guest_ptr(steering + 3)) == 64 && *rt::guest_ptr(steering + 4) == 0xFF && *rt::guest_ptr(steering + 5) == 0x20,
          "a real wheel steers itself; A still presses the gas all the way, the brake pedal by its travel");
    check(*rt::guest_ptr(steering + 6) == 0xFF && *rt::guest_ptr(steering + 7) == 0, "a real wheel's paddles are its own");
    real[3] = {};
    call("SIControlSteering", 3, 0x600, static_cast<uint32_t>(-90));
    check(rumble[3] && force[3] == -90, "a strong constant force is the rumble, and the force's level for a real wheel");
    call("SIControlSteering", 3, 0x600, 10);
    check(!rumble[3], "a faint one isn't felt");
    call("SIControlSteering", 3, 0x600, 100);
    call("SIControlSteering", 3, 0x400, 0);
    check(!rumble[3] && force[3] == 0, "the motor stopped stops it");
    wheel[3] = false;
    check(static_cast<int32_t>(call("SIReadSteering", 3, steering)) == -1, "made a controller again, the port has no wheel");
    check(call("SIProbe", 3) == 0x09000000u, "and SIProbe names the controller");
    return failures ? 1 : 0;
}
