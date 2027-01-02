// A PC steering wheel's layout (qilin/host/wheel.hpp).
#include "qilin/host/wheel.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#if defined(QILIN_TEST_SDL)
#include <SDL3/SDL.h>

static bool pedals_reach_sdl(const std::vector<int16_t>& rest) {
    if (!SDL_Init(SDL_INIT_GAMEPAD)) return false;
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_WHEEL;
    desc.naxes = Uint16(rest.size());
    desc.nbuttons = 10;
    desc.name = "Qilin wheel test";
    const auto id = SDL_AttachVirtualJoystick(&desc);
    char guid[33]{};
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof guid);
    const std::string mapping = qilin::host::wheel_mapping(guid, desc.name, desc.naxes, desc.nbuttons, 0, rest);
    SDL_Gamepad* pad = id && SDL_AddGamepadMapping(mapping.c_str()) >= 0 ? SDL_OpenGamepad(id) : nullptr;
    bool ok = false;
    if (pad) {
        SDL_Joystick* joystick = SDL_GetGamepadJoystick(pad);
        const auto check_state = [&](int16_t gas, int16_t brake, int expected_gas, int expected_brake) {
            if (!SDL_SetJoystickVirtualAxis(joystick, 1, gas) || !SDL_SetJoystickVirtualAxis(joystick, 2, brake)) return false;
            SDL_UpdateJoysticks();
            return SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) == expected_gas &&
                   SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) == expected_brake;
        };
        ok = check_state(32767, 32767, 0, 0) && check_state(-32768, 32767, 32767, 0) &&
             check_state(32767, -32768, 0, 32767);
        SDL_CloseGamepad(pad);
    }
    if (id) SDL_DetachVirtualJoystick(id);
    SDL_Quit();
    return ok;
}
#endif

int main() {
    using qilin::host::wheel_mapping;
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
        if (!ok) ++failures;
    };
    const auto has = [](const std::string& line, const char* part) { return line.find(part) != std::string::npos; };
    const std::string guid = "030000006d0400004fc2000000000000";

    // Wheel, gas resting at the top, brake at the top, clutch at the top; 25 buttons, a hat.
    const std::vector<int16_t> up{0, 32767, 32767, 32767};
    std::string m = wheel_mapping(guid, "G29 Driving Force Racing Wheel", 4, 25, 1, up);
    check(m.rfind(guid + ",G29 Driving Force Racing Wheel,", 0) == 0, "the line starts with the GUID and the name");
    check(has(m, "leftx:a0,"), "the wheel steers the left stick");
    check(has(m, "righttrigger:a1~,") && has(m, "lefttrigger:a2~,"), "pedals resting at the top are read the other way up");
#if defined(QILIN_TEST_SDL)
    check(pedals_reach_sdl(up), "SDL sees each inverted pedal at rest and when pressed");
#endif
    check(!has(m, "a3"), "a third pedal (the clutch) is left out");
    check(has(m, "a:b0,") && has(m, "b:b1,") && has(m, "x:b2,") && has(m, "y:b3,"), "the four face buttons");
    check(has(m, "rightshoulder:b4,") && has(m, "leftshoulder:b5,"), "the paddles are the shoulders");
    check(has(m, "back:b8,") && has(m, "start:b9,") && !has(m, ":b6,") && !has(m, ":b7,"), "back and start; 6 and 7 left free");
    check(has(m, "dpup:h0.1,") && has(m, "dpleft:h0.8,"), "the hat is the D-pad");

    // Pedals resting at the bottom are read as they are.
    const std::vector<int16_t> down{-3, -32768, -32768};
    m = wheel_mapping(guid, "Wheel", 3, 8, 0, down);
    check(has(m, "righttrigger:a1,") && has(m, "lefttrigger:a2,"), "pedals resting at the bottom are read as they are");
    check(!has(m, "dpup"), "no hat, no D-pad");
    check(!has(m, "start:"), "only buttons it has");

    // One combined pedal axis, resting in the middle: its two halves.
    const std::vector<int16_t> middle{0, 0};
    m = wheel_mapping(guid, "Momo, combined", 2, 6, 1, middle);
    check(has(m, "righttrigger:-a1,") && has(m, "lefttrigger:+a1,"), "a combined pedal axis gives both halves");
    check(has(m, ",Momo  combined,"), "a comma in the name doesn't end it");

    // The steering axis at an end isn't taken for a pedal; a centred axis between pedals is passed over.
    const std::vector<int16_t> mixed{-32768, 0, 32767, -32768};
    m = wheel_mapping(guid, "", 4, 0, 0, mixed);
    check(has(m, ",Steering wheel,") && has(m, "righttrigger:a2~,") && has(m, "lefttrigger:a3,"), "pedals found past a centred axis");

    // Missing rest values count as the middle: a two-axis wheel without them has the combined axis.
    m = wheel_mapping(guid, "Wheel", 2, 0, 0, {});
    check(has(m, "righttrigger:-a1,"), "missing rest values count as the middle");

    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
