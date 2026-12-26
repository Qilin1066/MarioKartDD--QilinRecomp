// The look at the input at PADRead (late_input.hpp).
#include "late_input.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <mutex>
#include <string_view>

#include "input.hpp"
#include "late_merge.hpp"
#include "latency.hpp"
#include "video.hpp"
#include "qilin/host/gamepad_map.hpp"
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace mkdd::late_input {
namespace host = qilin::host;

namespace {

struct Watched {
    Port port;
    std::array<uint32_t, 4> faces{};
    RawPad raw;             // the controller as SDL had it when `port.pad` was published
    uint32_t sdl_wanted = 0;  // the SDL buttons bound to something (a bit each)
};
struct Shared {
    std::mutex lock;  // held by the main thread for its copy, by the game's for a look; the game's only tries
    bool active = false;
    Watched ports[kGcPorts];
    unsigned stick_deadzone = 0, stick_threshold = 0, trigger_threshold = 0;
    KeySource keys;                               // the published keys (`down` points at `published`)
    std::array<bool, SDL_SCANCODE_COUNT> published{}, system{};  // held for the game; held by the system's word then
};
Shared g;
std::atomic<uint8_t> g_vk[SDL_SCANCODE_COUNT];  // a Windows virtual key for a scancode, once it was pressed

// Whether the system says a key is down now; false for one it can't be asked about.
bool system_key(int code) {
#if defined(_WIN32)
    const int vk = g_vk[code].load(std::memory_order_relaxed);
    return vk != 0 && (GetAsyncKeyState(vk) & 0x8000) != 0;
#else
    (void)code;
    return false;
#endif
}
bool askable(int code) { return code >= 0 && code < SDL_SCANCODE_COUNT && g_vk[code].load(std::memory_order_relaxed) != 0; }

RawPad read_pad(SDL_Gamepad* pad, const Watched& w) {
    RawPad raw;
    for (const auto& m : host::kGamepadButtons)
        if ((w.sdl_wanted >> m.sdl & 1u) && SDL_GetGamepadButton(pad, m.sdl)) raw.buttons |= host::bit_for(w.faces, m.sdl);
    for (int a = 0; a < 6; ++a) raw.axes[size_t(a)] = SDL_GetGamepadAxis(pad, static_cast<SDL_GamepadAxis>(a));
    return raw;
}

// Every key bound on a port, once each time it is bound.
template <class F>
void each_key(const BoundControls& bound, F&& f) {
    if (!bound.has_keys) return;
    for (const auto& control : bound.controls)
        for (const BoundInput& in : control)
            if (in.kind == Binding::kKey && in.key >= 0 && in.key < SDL_SCANCODE_COUNT) f(in.key);
}

[[maybe_unused]] bool look(int port, GcPad& pad) {  // (not asked for on Apple: start)
    const std::unique_lock lock(g.lock, std::try_to_lock);
    if (!lock.owns_lock() || !g.active) return false;
    bool looked = false;
    const Watched& w = g.ports[port];
    if (w.port.bound) {
        const BoundControls& bound = *w.port.bound;
        host::PadState now = w.port.pad;
        if (now.connected && now.id != 0) {
            // (One update for the four ports: PADRead asks for them in order.)
            // Not on Android: there Java's thread puts each event into SDL's state as it comes, and SDL's
            // update calls Java, which can't be done from a guest thread's own stack (fiber.cpp).
#if !defined(QILIN_ANDROID)
            static uint64_t updated = 0;
            if (const uint64_t t = SDL_GetTicksNS(); t - updated > 500'000) SDL_UpdateGamepads(), updated = SDL_GetTicksNS();
#endif
            if (SDL_Gamepad* sdl = SDL_GetGamepadFromID(now.id); sdl && SDL_GamepadConnected(sdl)) {
                merge_pad(now, w.raw, read_pad(sdl, w), g.stick_threshold, g.trigger_threshold);
                looked = true;
            }
        }
        std::array<bool, SDL_SCANCODE_COUNT> down;
        KeySource keys = g.keys;
        if (bound.has_keys && keys.down) {
            down = g.published;
            each_key(bound, [&](int code) {
                if (!askable(code)) return;
                down[size_t(code)] = merge_key(g.published[size_t(code)], g.system[size_t(code)], system_key(code));
                looked = true;
            });
            keys.down = down.data();
        }
        if (looked) {
            uint8_t clicks = w.port.clicks;
            const bool connected = pad.connected;
            pad = map_gc_pad(bound, now, keys, g.stick_deadzone, g.trigger_threshold, clicks);
            pad.connected = connected;
        }
    }
    if (port == 0 && latency::enabled()) {  // the probe's press comes at any moment too, as a thumb's
        latency::sample(pad, double(frame_count()) / 60.0);
        looked = true;
    }
    return looked;
}

}  // namespace

void start() {
#if !defined(__APPLE__)  // (there a controller's state comes through the main thread's run loop)
    const char* option = std::getenv("MKDD_LATE_INPUT");
    if (!option || std::string_view(option) != "0") set_late_look(look);
#endif
}

void hold() {
    const std::lock_guard lock(g.lock);
    g.active = false;
}

void publish(const Port* ports, const KeySource& keys, unsigned stick_deadzone, unsigned stick_threshold, unsigned trigger_threshold) {
    const std::lock_guard lock(g.lock);
    g.stick_deadzone = stick_deadzone, g.stick_threshold = stick_threshold, g.trigger_threshold = trigger_threshold;
    g.keys = keys;
    const bool have_keys = keys.down != nullptr;
    g.keys.down = have_keys ? g.published.data() : nullptr;
    g.keys.count = have_keys ? SDL_SCANCODE_COUNT : 0;
    if (have_keys) {
        const size_t n = size_t(std::clamp(keys.count, 0, int(SDL_SCANCODE_COUNT)));
        std::fill(std::copy_n(keys.down, n, g.published.begin()), g.published.end(), false);
    }
    for (int p = 0; p < kGcPorts; ++p) {
        Watched& w = g.ports[p];
        w.port = ports[p];
        if (!w.port.bound) continue;
        const BoundControls& bound = *w.port.bound;
        if (have_keys) each_key(bound, [&](int code) { g.system[size_t(code)] = system_key(code); });
        if (!w.port.pad.connected || w.port.pad.id == 0) continue;
        SDL_Gamepad* const sdl = SDL_GetGamepadFromID(w.port.pad.id);
        if (!sdl) {
            w.port.pad.id = 0;
            continue;
        }
        uint32_t bits = 0;
        for (const auto& control : bound.controls)
            for (const BoundInput& in : control)
                if (in.kind == Binding::kPad) bits |= in.pad;
        w.faces = host::pad_faces(sdl);  // (the letters may have changed with a new mapping)
        w.sdl_wanted = 0;
        for (const auto& m : host::kGamepadButtons)
            if (host::bit_for(w.faces, m.sdl) & bits) w.sdl_wanted |= 1u << m.sdl;
        w.raw = read_pad(sdl, w);
    }
    g.active = true;
}

PadShape pad_shape(uint32_t id) {
    PadShape shape;
    SDL_Gamepad* const pad = id ? SDL_GetGamepadFromID(id) : nullptr;
    if (!pad) return shape;
    const SDL_JoystickType type = SDL_GetJoystickTypeForID(id);
    shape.wheel = type == SDL_JOYSTICK_TYPE_WHEEL;
    // (An arcade stick for a console reports a stick at rest that isn't there.)
    shape.stick = type != SDL_JOYSTICK_TYPE_ARCADE_STICK && SDL_GamepadHasAxis(pad, SDL_GAMEPAD_AXIS_LEFTX);
    shape.triggers = SDL_GamepadHasAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) || SDL_GamepadHasAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
    return shape;
}

void learn_key(int scancode, uint16_t raw) {
#if defined(_WIN32)
    if (scancode <= 0 || scancode >= SDL_SCANCODE_COUNT || g_vk[scancode].load(std::memory_order_relaxed)) return;
    // The number pad's keys change their virtual key with Num Lock and share it with the arrows': not asked for.
    if (raw == 0 || (raw >= 0x47 && raw <= 0x53)) return;
    const UINT vk = MapVirtualKeyW(raw, MAPVK_VSC_TO_VK_EX);
    if (vk > 0 && vk < 256) g_vk[scancode].store(uint8_t(vk), std::memory_order_relaxed);
#else
    (void)scancode, (void)raw;
#endif
}

}  // namespace mkdd::late_input
