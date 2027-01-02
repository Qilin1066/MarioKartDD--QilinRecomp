// Help with the driving, for the controllers' ports: accelerating by itself, steering by tilting the controller, and
// keys that turn the stick over a moment instead of at once. Only while a race is being driven: in a menu, a replay,
// the countdown or a paused race every input is the player's own. On the guest's thread as PADRead takes a port's input
// (pad.cpp); the settings and the controllers' tilt come from the main thread. Also the opening skipped once.
#pragma once

#include <cstdint>

#include "input.hpp"
#include "input_map.hpp"

namespace mkdd::driving {

struct Help {
    bool accelerates = false;    // A held by itself; B brakes as ever
    unsigned key_ramp_ms = 0;    // from the middle to all the way with a key or the D-pad; 0: at once
    bool by_keys = false;        // what steers now is a key or a button, not a stick
    float tilt = 0;              // the controller's tilt as a stick, -1 (left) to 1; 0: not steered by it
};
// The main thread's, each look at the controllers.
void set_help(int port, const Help& help);
// The guest's: the help given to `pad`, `frame` the game's count of fields.
void apply(int port, GcPad& pad, bool race_driven, uint32_t frame);

// Whether the main stick's left and right come from a key, the mouse or a button now.
bool steered_by_keys(const BoundControls& bound, const qilin::host::PadState& pad, const KeySource& keys);

// The stick's place after `ms` more on its way to `wanted`: all the way in `ramp_ms` from the middle; let go, or from
// one side to the other, it is in the middle at once.
class KeyRamp {
public:
    int step(int wanted, double ms, unsigned ramp_ms);

private:
    double at_ = 0;
};

// The controller's tilt to the sides as a stick from what its accelerometer reads (SDL's axes: x to its right, y up
// from its face, z to the player; at rest the upward pull). Turned as a wheel or rolled while flat: the same. `full`:
// the degrees that steer all the way; the first two are the middle.
float tilt_of(float x, float y, float z, unsigned full_degrees);
// `at` on its way to `read` after `ns`: a hand's tremble and the sensor's own are evened out over a few hundredths of a second.
float settled(float at, float read, uint64_t ns);

// Whether Start is pressed for the player in this field, to get past the opening film: its first showing since the
// program started or was reset, and nothing else.
class OpeningSkip {
public:
    bool press(bool wanted, uint32_t application, uint32_t frame);

private:
    bool done_ = false, seen_ = false;
    uint32_t since_ = 0;
};
void set_skip_opening(bool skip);  // the setting (the main thread's)
bool skips_opening();
inline constexpr uint32_t kLogoApplication = 4, kMovieApplication = 0xC;  // AppMgr::KartAppEnum's (createApp, 801D1DF0)

}  // namespace mkdd::driving
