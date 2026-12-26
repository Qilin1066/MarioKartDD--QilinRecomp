// The controllers and keys looked at once more at the very moment the game reads its pads.
//
// The main thread reads the host's input once a pass and hands it over (input.hpp, set_gc_pad);
// while it waits in a present or for the GPU, what the game then reads is as old as that pass, up
// to a refresh of the display and more on a slow GPU. So the guest's PADRead looks again itself
// (consume_gc_pad, through set_late_look): SDL's controllers may be read from any thread, and
// Windows says of a key whether it is down now. Only what the main thread's last look left to the
// game: what the menu took, a tap already over, Back and Start (the menu's shortcut) and a steering
// wheel stay as it published them, and between hold() and publish() nothing is looked at.
// MKDD_LATE_INPUT=0 turns it off, to compare.
#pragma once

#include <cstdint>

#include "input_map.hpp"

namespace mkdd::late_input {

// The main thread, once, before the game starts.
void start();
// The main thread is about to poll, or the game isn't to get input: from now until publish()
// PADRead takes what was last published. Waits for a look under way (some microseconds).
void hold();

struct Port {
    const BoundControls* bound = nullptr;  // null: this port isn't looked at (scripted, blocked, a wheel)
    qilin::host::PadState pad;             // as the game's: after the menu's shortcut
    uint8_t clicks = 0;                    // map_gc_pad's
};
// What sample_input made its pads from; `ports` is kGcPorts long. `bound` must stay until the next hold().
void publish(const Port* ports, const KeySource& keys, unsigned stick_deadzone, unsigned stick_threshold, unsigned trigger_threshold);

// What the controller of that id (PadState::id) has and is (fit_controls). Main thread.
PadShape pad_shape(uint32_t id);

// A key's own code as the system gave it with a press (SDL_KeyboardEvent.raw): how its state is
// asked for later. Main thread.
void learn_key(int scancode, uint16_t raw);

}  // namespace mkdd::late_input
