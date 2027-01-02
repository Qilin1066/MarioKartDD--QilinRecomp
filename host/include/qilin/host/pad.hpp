// A player's pad, as the host layer reports it (display.hpp).
#pragma once

#include <array>
#include <cstdint>

namespace qilin::host {

// The pad's inputs as buttons, by an Xbox pad's names (any SDL gamepad maps
// onto them). The triggers and each stick's four directions count as buttons
// too, past a threshold (display.hpp, set_input_thresholds), so the settings
// can bind them like any other. The keyboard is read key by key (key_down).
enum PadButton : uint32_t {
    kPadUp = 1u << 0, kPadDown = 1u << 1, kPadLeft = 1u << 2, kPadRight = 1u << 3,  // the D-pad
    kPadA = 1u << 4, kPadB = 1u << 5, kPadX = 1u << 6, kPadY = 1u << 7,  // by position: south, east, west, north (face_buttons)
    kPadStart = 1u << 8, kPadBack = 1u << 9, kPadGuide = 1u << 10,
    kPadClick = 1u << 11,  // the mouse's left button
    kPadLB = 1u << 12, kPadRB = 1u << 13,  // the shoulder buttons
    kPadLT = 1u << 14, kPadRT = 1u << 15,  // the triggers
    kPadL3 = 1u << 16, kPadR3 = 1u << 17,  // the sticks, pressed in
    kPadLSUp = 1u << 18, kPadLSDown = 1u << 19, kPadLSLeft = 1u << 20, kPadLSRight = 1u << 21,  // the left stick
    kPadRSUp = 1u << 22, kPadRSDown = 1u << 23, kPadRSLeft = 1u << 24, kPadRSRight = 1u << 25,  // the right stick
    // What some controllers have besides: the extra button in the middle (an Xbox Series pad's Share,
    // a Switch controller's Capture, a PlayStation pad's microphone), the paddles at the back (an
    // Elite pad's, a DualSense Edge's, a Steam Deck's back buttons: P1 and P3 on the right, P2 and P4
    // on the left) and a PlayStation pad's touchpad, pressed.
    kPadMisc = 1u << 26, kPadP1 = 1u << 27, kPadP2 = 1u << 28, kPadP3 = 1u << 29, kPadP4 = 1u << 30, kPadTouchpad = 1u << 31,
};

// The letter printed on a face button, as SDL reports it (SDL_GetGamepadButtonLabel); SDL's
// gamepad buttons themselves are by position (south, east, west, north).
enum class FaceLabel : uint8_t { unknown, a, b, x, y, other };

// The bits a pad's four face buttons give, south, east, west, north, from their letters. The
// names A B X Y are an Xbox pad's, by position, and the GameCube controller's buttons sit at those
// places by default (settings.cpp default_controls: its A south, B west, X east, Y north). An
// Xbox-lettered pad, a PlayStation pad (shapes) or one SDL can't say goes by position. A pad with
// the four letters in another order (a Switch Pro controller or Joy-Cons, B A Y X; a GameCube-style
// pad, A X B Y) goes by its letters, read as the GameCube controller's: its A is the GameCube's A
// (kPadA), its B the GameCube's B (kPadX), its X the GameCube's X (kPadB), its Y the Y (kPadY), so
// the button marked A plays A. A GameCube-style pad comes out by position, as before.
inline std::array<uint32_t, 4> face_buttons(const std::array<FaceLabel, 4>& labels) {
    constexpr std::array<uint32_t, 4> by_position{kPadA, kPadB, kPadX, kPadY};
    constexpr std::array<FaceLabel, 4> xbox{FaceLabel::a, FaceLabel::b, FaceLabel::x, FaceLabel::y};
    if (labels == xbox) return by_position;
    std::array<uint32_t, 4> out{};
    uint32_t seen = 0;
    for (unsigned i = 0; i < 4; ++i) {
        switch (labels[i]) {
        case FaceLabel::a: out[i] = kPadA; break;
        case FaceLabel::b: out[i] = kPadX; break;
        case FaceLabel::x: out[i] = kPadB; break;
        case FaceLabel::y: out[i] = kPadY; break;
        case FaceLabel::unknown:
        case FaceLabel::other: return by_position;
        }
        if (seen & out[i]) return by_position;  // a letter twice: not a layout to trust
        seen |= out[i];
    }
    return out;
}

// One controller, as of the last poll: the buttons above, and the analogue
// inputs as the device gives them (no dead zone): sticks -1 to 1 (y up),
// triggers 0 to 1.
struct PadState {
    bool connected = false;
    uint32_t buttons = 0;
    float lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0;
    // A steering wheel (wheel.hpp): lx is the wheel, the whole way; rt and lt its gas and brake
    // pedals; LB and RB its paddles.
    bool wheel = false;
    uint32_t id = 0;  // SDL's, while it is connected (pad_state)
    // What its accelerometer reads, in m/s^2 (SDL's axes: x to the right, y up from its face, z to the player; at rest
    // the pull upwards), while want_tilt asked for it and it has one.
    bool has_pull = false;
    std::array<float, 3> pull{};
    uint32_t mapping_revision = 0;
};

}  // namespace qilin::host
