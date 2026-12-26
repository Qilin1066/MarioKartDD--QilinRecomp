// An SDL gamepad's buttons and sticks as the bits of pad.hpp: for the display's poll (display.cpp) and
// for a look at a controller from another thread (mkdd/src/late_input.cpp).
#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstdint>

#include "qilin/host/pad.hpp"

namespace qilin::host {

struct GamepadButton {
    SDL_GamepadButton sdl;
    uint32_t bit;
};
inline constexpr GamepadButton kGamepadButtons[] = {
    {SDL_GAMEPAD_BUTTON_DPAD_UP, kPadUp},         {SDL_GAMEPAD_BUTTON_DPAD_DOWN, kPadDown},
    {SDL_GAMEPAD_BUTTON_DPAD_LEFT, kPadLeft},     {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, kPadRight},
    {SDL_GAMEPAD_BUTTON_SOUTH, kPadA},            {SDL_GAMEPAD_BUTTON_EAST, kPadB},
    {SDL_GAMEPAD_BUTTON_WEST, kPadX},             {SDL_GAMEPAD_BUTTON_NORTH, kPadY},
    {SDL_GAMEPAD_BUTTON_START, kPadStart},        {SDL_GAMEPAD_BUTTON_BACK, kPadBack},
    {SDL_GAMEPAD_BUTTON_GUIDE, kPadGuide},        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, kPadLB},
    {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, kPadRB},  {SDL_GAMEPAD_BUTTON_LEFT_STICK, kPadL3},
    {SDL_GAMEPAD_BUTTON_RIGHT_STICK, kPadR3},
    {SDL_GAMEPAD_BUTTON_MISC1, kPadMisc},         {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, kPadP1},
    {SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, kPadP2},    {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2, kPadP3},
    {SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, kPadP4},    {SDL_GAMEPAD_BUTTON_TOUCHPAD, kPadTouchpad},
};
inline constexpr auto kButtonBits = [] {
    std::array<uint32_t, SDL_GAMEPAD_BUTTON_COUNT> bits{};
    for (const auto& mapping : kGamepadButtons) bits[mapping.sdl] = mapping.bit;
    return bits;
}();

// The face buttons by the letters printed on them (pad.hpp, face_buttons): SDL's are by position,
// so a Switch Pro controller's A (east) would otherwise play the GameCube's X.
inline FaceLabel face_label(SDL_Gamepad* pad, SDL_GamepadButton button) {
    switch (SDL_GetGamepadButtonLabel(pad, button)) {
    case SDL_GAMEPAD_BUTTON_LABEL_A: return FaceLabel::a;
    case SDL_GAMEPAD_BUTTON_LABEL_B: return FaceLabel::b;
    case SDL_GAMEPAD_BUTTON_LABEL_X: return FaceLabel::x;
    case SDL_GAMEPAD_BUTTON_LABEL_Y: return FaceLabel::y;
    case SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN: return FaceLabel::unknown;
    default: return FaceLabel::other;
    }
}
inline std::array<uint32_t, 4> pad_faces(SDL_Gamepad* pad) {
    return face_buttons({face_label(pad, SDL_GAMEPAD_BUTTON_SOUTH), face_label(pad, SDL_GAMEPAD_BUTTON_EAST),
                         face_label(pad, SDL_GAMEPAD_BUTTON_WEST), face_label(pad, SDL_GAMEPAD_BUTTON_NORTH)});
}
// The bit a button gives on a pad whose face buttons give `faces`.
inline uint32_t bit_for(const std::array<uint32_t, 4>& faces, SDL_GamepadButton button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return faces[0];
    case SDL_GAMEPAD_BUTTON_EAST: return faces[1];
    case SDL_GAMEPAD_BUTTON_WEST: return faces[2];
    case SDL_GAMEPAD_BUTTON_NORTH: return faces[3];
    default: break;
    }
    const auto index = static_cast<unsigned>(button);
    return index < kButtonBits.size() ? kButtonBits[index] : 0;
}

static_assert(SDL_GAMEPAD_AXIS_LEFTX == 0 && SDL_GAMEPAD_AXIS_LEFTY == 1 &&
              SDL_GAMEPAD_AXIS_RIGHTX == 2 && SDL_GAMEPAD_AXIS_RIGHTY == 3);
struct StickButtons {
    uint32_t negative, positive;
};
inline constexpr std::array<StickButtons, 4> kStickButtons{{
    {kPadLSLeft, kPadLSRight}, {kPadLSUp, kPadLSDown},
    {kPadRSLeft, kPadRSRight}, {kPadRSUp, kPadRSDown},
}};

}  // namespace qilin::host
