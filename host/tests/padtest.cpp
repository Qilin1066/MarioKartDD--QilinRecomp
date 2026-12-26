// A controller reaches the game: a virtual Xbox-layout gamepad (SDL's own
// virtual joystick), connected before the window opens as a player's usually
// is, and one connected later. Each press must show in Display::buttons(),
// and each controller at its own place (Display::pad_state).
// Needs a window: skips (exit 77) where there's no display or no Vulkan 1.3.
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "qilin/host/display.hpp"

namespace {
#include <memory>
int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

SDL_JoystickID attach_pad(const char* name, Uint16 vendor = 0x045e /* Microsoft */, Uint16 product = 0x0b12 /* Xbox Series */) {
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.vendor_id = vendor;
    desc.product_id = product;
    desc.name = name;
    const auto id = SDL_AttachVirtualJoystick(&desc);
    if (SDL_Joystick* joystick = SDL_OpenJoystick(id)) {
        SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -32768);
        SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -32768);
        SDL_CloseJoystick(joystick);
    }
    return id;
}

// Poll until the buttons are `want` (events take a pass or two to arrive).
bool reaches(qilin::host::Display& d, uint32_t want) {
    for (int i = 0; i < 50; ++i) {
        d.poll();
        if ((d.buttons() & ~uint32_t(qilin::host::kPadClick)) == want) return true;
        SDL_Delay(5);
    }
    return false;
}
// The same for one place's buttons as the settings menu reads them when binding by pressing.
bool menu_reaches(qilin::host::Display& d, int place, uint32_t want) {
    for (int i = 0; i < 50; ++i) {
        d.poll();
        if (d.pad_buttons_for_menu(place) == want) return true;
        SDL_Delay(5);
    }
    return false;
}

// A display made anew in another's place, as after a lost graphics device: the controllers stay open,
// each with its id, and the players keep them in the order they joined.
void another_display() {
    qilin::host::Display::Options o;
    o.width = 320, o.height = 180;
    auto d = std::make_unique<qilin::host::Display>(o);
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);  // (main's own start: only the display's is left, as in the game)
    const SDL_JoystickID one = attach_pad("Kept controller one", 0x1209, 0x7101), two = attach_pad("Kept controller two", 0x1209, 0x7102);
    if (!one || !two) return (void)SDL_InitSubSystem(SDL_INIT_GAMEPAD);  // (no virtual joysticks here: main says so)
    const auto has = [&](SDL_JoystickID id) {
        for (const auto& pad : d->controllers())
            if (pad.id == id) return true;
        return false;
    };
    SDL_Joystick *j1 = SDL_OpenJoystick(one), *j2 = SDL_OpenJoystick(two);
    SDL_RaiseWindow(static_cast<SDL_Window*>(d->sdl_window()));
    for (int i = 0; i < 100 && !d->focused(); ++i) {
        d->poll();
        SDL_Delay(10);
    }
    if (d->focused()) {
        for (SDL_Joystick* j : {j2, j1}) {  // the second joins first
            SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_EAST, true);
            check(reaches(*d, qilin::host::kPadB), "a controller joins");
            SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_EAST, false);
            check(reaches(*d, 0), "and lets go");
        }
        const auto same = [&](const char* when) {
            check(has(one) && has(two), when);
            check(d->player_controller_name(0) == "Kept controller two" && d->player_controller_name(1) == "Kept controller one", when);
            check(d->joined_pads() == 2, when);
        };
        same("two controllers, the second as player one");
        for (int k = 0; k < 2; ++k) {
            // The wait for a graphics card between the two: the window answers, and its close button ends the wait.
            if (k == 1) {
                SDL_Event close{};
                close.type = SDL_EVENT_QUIT;
                SDL_PushEvent(&close);
                check(d->wait_for_card([](unsigned) { return true; }) == qilin::host::Display::CardWait::Closed, "closed while waiting for a card");
            }
            d->leave_pads();
            d.reset();
            check(SDL_JoystickConnected(j1) && SDL_JoystickConnected(j2), "the controllers go on without a display");
            d = std::make_unique<qilin::host::Display>(o);
            d->poll();
            same("the next display has them with their ids and places");
        }
        SDL_RaiseWindow(static_cast<SDL_Window*>(d->sdl_window()));
        for (int i = 0; i < 100 && !d->focused(); ++i) {
            d->poll();
            SDL_Delay(10);
        }
        SDL_SetJoystickVirtualButton(j1, SDL_GAMEPAD_BUTTON_EAST, true);
        check(reaches(*d, qilin::host::kPadB) && d->pad_state(1).buttons == qilin::host::kPadB && d->pad_state(0).buttons == 0,
              "and a press is that of the same player");
        SDL_SetJoystickVirtualButton(j1, SDL_GAMEPAD_BUTTON_EAST, false);
    }
    check(SDL_InitSubSystem(SDL_INIT_GAMEPAD), "SDL's gamepads for the rest of the test");
    SDL_CloseJoystick(j1), SDL_CloseJoystick(j2);
    SDL_DetachVirtualJoystick(one), SDL_DetachVirtualJoystick(two);
    d->poll();
    check(!has(one) && !has(two), "unplugged after it, they are gone");
}
}  // namespace

int main() {
    // It opens a real window, so it runs only where that is asked for: QILIN_WINDOW_TESTS=1, or
    // QILIN_REQUIRE_GRAPHICS=1 (CI under a virtual display). A plain ctest on somebody's desktop skips it.
    if (!std::getenv("QILIN_WINDOW_TESTS") && !std::getenv("QILIN_REQUIRE_GRAPHICS")) {
        std::printf("padtest: opens a window: skipped (set QILIN_WINDOW_TESTS=1 to run it)\n");
        return 77;
    }
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        std::printf("padtest: no display here (%s): skipped\n", SDL_GetError());
        return std::getenv("QILIN_REQUIRE_GRAPHICS") ? 1 : 77;
    }
    // The window is Vulkan: skip where there's no Vulkan loader (a macOS
    // runner without MoltenVK), as vktest does, rather than fail to open it.
    if (!SDL_Vulkan_LoadLibrary(nullptr)) {
        std::printf("padtest: no Vulkan here (%s): skipped\n", SDL_GetError());
        return std::getenv("QILIN_REQUIRE_GRAPHICS") ? 1 : 77;
    }
    SDL_Vulkan_UnloadLibrary();
    another_display();
    const SDL_JoystickID first = attach_pad("Virtual Xbox controller");
    if (!first) {
        std::printf("padtest: SDL has no virtual joysticks here: skipped\n");
        return std::getenv("QILIN_REQUIRE_GRAPHICS") ? 1 : 77;
    }
    SDL_Joystick* j = SDL_OpenJoystick(first);
    qilin::host::Display::Options o;
    o.width = 320, o.height = 180;
    qilin::host::Display d(o);  // SDL_Init again: counted, harmless
    // Controllers are read only while the window has the focus (display.cpp): wait for it, and
    // skip where this session can't give it (another program in front, no window manager), as
    // Punch-Out!!'s and Wii Play's tests do. QILIN_TEST_WAIT_FOCUS waits a minute rather than a second.
    SDL_RaiseWindow(static_cast<SDL_Window*>(d.sdl_window()));
    const int focus_steps = std::getenv("QILIN_TEST_WAIT_FOCUS") ? 6000 : 100;
    for (int i = 0; i < focus_steps && !d.focused(); ++i) {
        d.poll();
        SDL_Delay(10);
    }
    if (!d.focused()) {
        std::puts("padtest: the test window cannot receive focus here: skipped");
        return std::getenv("QILIN_REQUIRE_GRAPHICS") ? 1 : 77;
    }

    namespace h = qilin::host;
    check(reaches(d, 0), "connected before the window: nothing held");
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_SOUTH, true);
    check(reaches(d, h::kPadA), "A (south) reaches the game: the pad was opened at start-up");
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_SOUTH, false);
    check(reaches(d, 0) && d.pad_connected(0), "the automatic port remembers a released controller");
    d.reset_player_order();
    check(!d.pad_connected(0), "reset clears a previously cached automatic port");
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_EAST, true);
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, true);
    check(reaches(d, h::kPadB | h::kPadRB) && d.pad_state(0).buttons == (h::kPadB | h::kPadRB),
          "B and RB together rejoin the controller after reset");
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_EAST, false);
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, false);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, -32767);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767);
    check(reaches(d, h::kPadLSLeft | h::kPadRT), "the left stick's direction and the trigger as buttons");
    check(d.pad_state(0).lx < -0.99f && d.pad_state(0).rt > 0.99f && d.pad_state(0).ly == 0.0f, "and as they are: the stick and the trigger all the way");
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, 0);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -32768);
    check(reaches(d, 0), "let go");

    // Join a second controller while the first remains attached.
    const SDL_JoystickID second = attach_pad("Second virtual controller");
    SDL_Joystick* j2 = SDL_OpenJoystick(second);
    d.poll();
    d.set_event_hook([](const void*) { return true; });
    SDL_SetJoystickVirtualButton(j2, SDL_GAMEPAD_BUTTON_EAST, true);
    check(menu_reaches(d, 1, h::kPadB) && d.pad_state(1).buttons == 0,
          "a menu-owned press joins the second controller without reaching gameplay");
    SDL_SetJoystickVirtualButton(j2, SDL_GAMEPAD_BUTTON_EAST, false);
    check(menu_reaches(d, 1, 0), "the joined controller's release reaches the menu");
    d.set_event_hook(nullptr);
    SDL_SetJoystickVirtualButton(j2, SDL_GAMEPAD_BUTTON_EAST, true);
    check(reaches(d, h::kPadB), "the second controller's next press reaches the game");
    check(d.pad_state(0).buttons == 0 && d.pad_state(1).buttons == h::kPadB, "independent player inputs");
    const auto info = d.controllers();
    const auto key_for = [&](SDL_JoystickID id) { for (const auto& pad : info) if (pad.id == id) return pad.key; return std::string{}; };
    const auto key1 = key_for(first), key2 = key_for(second);
    check(!key1.empty() && !key2.empty() && key1 != key2, "distinct device identities");
    d.set_player_controllers({key2, key1, "", ""});
    check(d.pad_state(0).buttons == h::kPadB && d.pad_state(1).buttons == 0, "explicit assignments swap players");
    // An open settings menu takes the pad's presses from the game (the event hook says handled);
    // binding a control by pressing must still see them on the player's own controller.
    d.set_event_hook([](const void*) { return true; });
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_SOUTH, true);
    check(menu_reaches(d, 1, h::kPadA) && !(d.pad_state(1).buttons & h::kPadA),
          "a press the menu took: kept from the game, seen when binding by pressing");
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_SOUTH, false);
    check(menu_reaches(d, 1, 0), "and its release");
    SDL_Event trigger{};
    trigger.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
    trigger.gaxis.which = first;
    trigger.gaxis.axis = SDL_GAMEPAD_AXIS_LEFT_TRIGGER;
    trigger.gaxis.value = 30000;
    SDL_PushEvent(&trigger);
    trigger.gaxis.value = 0;
    SDL_PushEvent(&trigger);
    d.poll();
    check((d.pad_buttons_for_menu(1) & h::kPadLT) != 0 &&
          (d.pad_state(1).buttons & h::kPadLT) == 0 && d.pad_state(1).lt == 0,
          "a completed trigger tap is available for binding and owned by the menu");
    d.poll();
    check((d.pad_buttons_for_menu(1) & h::kPadLT) == 0, "the menu's trigger tap clears on the next poll");
    const auto stick_tap = [&] {
        SDL_Event stick{};
        stick.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
        stick.gaxis.which = first;
        stick.gaxis.axis = SDL_GAMEPAD_AXIS_RIGHTY;
        stick.gaxis.value = -32768;
        SDL_PushEvent(&stick);
        stick.gaxis.value = 0;
        SDL_PushEvent(&stick);
        d.poll();
    };
    stick_tap();
    check((d.pad_buttons_for_menu(1) & h::kPadRSUp) != 0 &&
          (d.pad_state(1).buttons & h::kPadRSUp) == 0 && d.pad_state(1).ry == 0,
          "a completed stick flick reaches the menu as a digital direction only");
    constexpr uint32_t menu_axes = h::kPadLT | h::kPadRSUp;
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 30000);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTY, -30000);
    const auto no_game_axes = [&] {
        const h::PadState pad = d.pad_state(1);
        return !(pad.buttons & menu_axes) && pad.lt == 0 && pad.ry == 0;
    };
    check(menu_reaches(d, 1, menu_axes) && no_game_axes(), "held trigger and stick movements stay with the menu");
    d.set_event_hook(nullptr);
    d.poll();
    check(d.pad_buttons_for_menu(1) == menu_axes && no_game_axes(), "a menu-owned axis stays out of gameplay until it releases");
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -32768);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTY, 0);
    check(menu_reaches(d, 1, 0) && no_game_axes(), "the menu's held axis ownership clears at release");
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 30000);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTY, -30000);
    check(menu_reaches(d, 1, menu_axes) && (d.pad_state(1).buttons & menu_axes) == menu_axes &&
          d.pad_state(1).lt > 0.9f && d.pad_state(1).ry > 0.9f, "fresh trigger and stick movements reach gameplay after release");
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -32768);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTY, 0);
    menu_reaches(d, 1, 0);
    stick_tap();
    check((d.pad_state(1).buttons & h::kPadRSUp) != 0 && d.pad_state(1).ry == 0,
          "a completed stick flick reaches gameplay bindings without moving the analogue stick");
    d.poll();
    check((d.pad_state(1).buttons & h::kPadRSUp) == 0, "the digital direction tap clears on the next poll");
    d.set_player_controllers({});
    SDL_CloseJoystick(j); SDL_DetachVirtualJoystick(first);
    check(reaches(d, h::kPadB) && !d.pad_connected(0) && d.pad_state(1).buttons == h::kPadB,
          "unplugging player one does not promote player two");
    const SDL_JoystickID returned = attach_pad("Virtual Xbox controller");
    j = SDL_OpenJoystick(returned);
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_SOUTH, true);
    check(reaches(d, h::kPadA | h::kPadB) && d.pad_state(0).buttons == h::kPadA && d.pad_state(1).buttons == h::kPadB,
          "reconnected controller reclaims its original slot");
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_SOUTH, false);
    SDL_SetJoystickVirtualButton(j2, SDL_GAMEPAD_BUTTON_EAST, false);
    d.set_input_thresholds(25, 25);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, 10000);
    check(reaches(d, h::kPadLSRight), "custom press threshold");
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, 7500);
    check(reaches(d, h::kPadLSRight), "hysteresis holds through jitter");
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, 0);
    check(reaches(d, 0), "hysteresis releases at centre");
    d.set_event_hook([](const void*) { return true; });
    SDL_SetJoystickVirtualButton(j2, SDL_GAMEPAD_BUTTON_EAST, true);
    check(menu_reaches(d, 1, h::kPadB), "an automatic controller is held in the menu before resetting order");
    d.reset_player_order();
    d.poll();
    check(d.joined_pads() == 0, "resetting the order waits for the menu-held button to be released");
    SDL_SetJoystickVirtualButton(j2, SDL_GAMEPAD_BUTTON_EAST, false);
    d.poll();
    SDL_SetJoystickVirtualButton(j2, SDL_GAMEPAD_BUTTON_EAST, true);
    check(menu_reaches(d, 0, h::kPadB), "a fresh press after reset joins as player one");
    d.set_event_hook(nullptr);
    SDL_SetJoystickVirtualButton(j2, SDL_GAMEPAD_BUTTON_EAST, false);
    reaches(d, 0);
    const auto button_down = [](SDL_JoystickID id, SDL_GamepadButton button) {
        SDL_Event event{};
        event.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        event.gbutton.which = id;
        event.gbutton.button = static_cast<Uint8>(button);
        SDL_PushEvent(&event);
    };
    d.reset_player_order();
    button_down(returned, SDL_GAMEPAD_BUTTON_SOUTH); // opened after `second`, but pressed first
    button_down(second, SDL_GAMEPAD_BUTTON_EAST);
    d.poll();
    check(d.pad_state(0).buttons == h::kPadA && d.pad_state(1).buttons == h::kPadB,
          "two controllers joining in one poll are assigned in button event order");
    reaches(d, 0);
    d.reset_player_order();
    d.set_event_hook([](const void* event) { return static_cast<const SDL_Event*>(event)->type == SDL_EVENT_GAMEPAD_AXIS_MOTION; });
    trigger.gaxis.which = returned;
    trigger.gaxis.value = 30000;
    SDL_PushEvent(&trigger);
    button_down(second, SDL_GAMEPAD_BUTTON_EAST);
    d.poll();
    check(d.pad_buttons_for_menu(0) == h::kPadLT && d.pad_state(0).buttons == 0 && d.pad_state(1).buttons == h::kPadB,
          "a menu-owned analog press also claims its place in event order");
    d.set_event_hook(nullptr);
    SDL_CloseJoystick(j); SDL_DetachVirtualJoystick(returned);
    SDL_CloseJoystick(j2); SDL_DetachVirtualJoystick(second);

    // A Switch Pro controller goes by its letters (pad.hpp, face_buttons): its A (east) is the
    // GameCube's A, its B (south) the GameCube's B (kPadX, an Xbox pad's left button).
    const SDL_JoystickID nintendo = attach_pad("Virtual Switch Pro controller", 0x057e, 0x2009);
    SDL_Joystick* jn = SDL_OpenJoystick(nintendo);
    SDL_Gamepad* gn = SDL_OpenGamepad(nintendo);
    if (gn && SDL_GetGamepadButtonLabel(gn, SDL_GAMEPAD_BUTTON_EAST) == SDL_GAMEPAD_BUTTON_LABEL_A) {
        SDL_SetJoystickVirtualButton(jn, SDL_GAMEPAD_BUTTON_EAST, true);
        check(reaches(d, h::kPadA), "a Switch pad's A (east) is A");
        SDL_SetJoystickVirtualButton(jn, SDL_GAMEPAD_BUTTON_EAST, false);
        SDL_SetJoystickVirtualButton(jn, SDL_GAMEPAD_BUTTON_SOUTH, true);
        check(reaches(d, h::kPadX), "a Switch pad's B (south) is the GameCube's B");
        SDL_SetJoystickVirtualButton(jn, SDL_GAMEPAD_BUTTON_SOUTH, false);
        check(reaches(d, 0), "and let go");
    } else {
        std::puts("padtest: SDL gives this virtual pad no Nintendo letters: its check skipped");
    }
    if (gn) SDL_CloseGamepad(gn);
    SDL_CloseJoystick(jn); SDL_DetachVirtualJoystick(nintendo);

    {
        // A phone's or tablet's app sent to the background and back: SDL tells only its event watches, which may be all the
        // app still runs. (Those calls are its own, on every system.)
        int kept = 0;
        d.set_background_step([&] { ++kept; });
        SDL_OnApplicationWillEnterBackground();
        SDL_OnApplicationDidEnterBackground();
        check(d.in_background() && kept == 1, "leaving the front: what is only in memory is kept at once, and once");
        d.poll();
        check(d.in_background(), "... and it is still away after the next poll");
        SDL_OnApplicationWillEnterForeground();
        SDL_OnApplicationDidEnterForeground();
        check(!d.in_background(), "in front again");
        d.poll();
        check(!d.in_background() && kept == 1, "... and after the next poll");
        d.set_background_step({});
    }

#if defined(QILIN_ANDROID)
    const auto key_tap = [&](SDL_Scancode code, SDL_Keycode key) {
        SDL_Event event{};
        event.type = SDL_EVENT_KEY_DOWN;
        event.key.windowID = SDL_GetWindowID(static_cast<SDL_Window*>(d.sdl_window()));
        event.key.scancode = code;
        event.key.key = key;
        SDL_PushEvent(&event);
        event.type = SDL_EVENT_KEY_UP;
        SDL_PushEvent(&event);
    };
    SDL_OnApplicationWillEnterBackground();
    SDL_OnApplicationDidEnterBackground();
    key_tap(SDL_SCANCODE_LEFT, SDLK_LEFT);
    SDL_OnApplicationWillEnterForeground();
    SDL_OnApplicationDidEnterForeground();
    key_tap(SDL_SCANCODE_RIGHT, SDLK_RIGHT);
    d.poll();
    check(!d.key_down(SDL_SCANCODE_LEFT) && d.key_down(SDL_SCANCODE_RIGHT),
          "the same poll drops a background key tap and accepts a tap after foregrounding");
    d.poll();
    check(!d.key_down(SDL_SCANCODE_RIGHT), "the first foreground tap clears on the next poll");
#endif

    std::printf("padtest: %s\n", g_failures ? "FAILED" : "passed");
    return g_failures ? 1 : 0;
}
